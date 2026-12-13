#include "api/http_client.h"
#include "test_support.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <iostream>

namespace
{
using namespace test;
using nlohmann::json;
using Id = std::int64_t;

std::string id(Id value) { return std::to_string(value); }
std::string text(const json& value) { return value.get<std::string>(); }

struct Client
{
    std::string url;
    std::string ca, resolve, token;

    json operator()(const std::string& method, const std::string& path, const json& body = {}, int status = 200) const
    {
        const auto response = HttpClient::request(method, url + path, body.is_null() ? "" : body.dump(), ca, resolve, token);
        require(response.status == status, method + " " + path + ": expected HTTP " + std::to_string(status) +
                ", received " + std::to_string(response.status));
        return response.body.empty() ? json{} : json::parse(response.body);
    }

    Client authenticated(std::string credential) const
    {
        auto client = *this;
        client.token = std::move(credential);
        return client;
    }
};

const Client core{"https://core-tls:18443", env("IOT_TEST_CA_FILE", std::string(IOT_PROJECT_ROOT) + "/certs/ca.crt"),
                  "core-tls:18443:127.0.0.1", {}};
const Client adapter{"http://127.0.0.1:18081", {}, {}, {}};
const Client telegram{"http://127.0.0.1:18085", {}, {}, {}};
const Client mailpit{"http://127.0.0.1:18025", {}, {}, {}};

std::string compose(std::vector<std::string> arguments)
{
    std::vector<std::string> command{"docker", "compose", "-p", env("COMPOSE_PROJECT_NAME", "iot2-test")};
    if (env("COMPOSE_FILE").empty())
        command.insert(command.end(), {"-f", "docker-compose.yml", "-f", "tests/compose.local.yml"});
    command.insert(command.end(), arguments.begin(), arguments.end());
    return trim(runCommand(std::move(command)));
}

std::string sql(const std::string& service, const std::string& user, const std::string& database, const std::string& query)
{
    return compose({"exec", "-T", service, "psql", "-U", user, "-d", database,
                    "-v", "ON_ERROR_STOP=1", "-At", "-c", query});
}

template <class Check>
void waitFor(Check check, std::string_view message, std::chrono::milliseconds timeout = 10s,
             std::chrono::milliseconds interval = 250ms)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    do
    {
        if (check()) return;
        std::this_thread::sleep_for(interval);
    } while (std::chrono::steady_clock::now() < deadline);
    throw std::runtime_error(std::string(message));
}

json registerUser(const std::string& mail, Id chat, const std::string& password, bool boundaries = false)
{
    const auto attempt = core("POST", "/auth/register/start", {{"mail", mail}}, 201);
    require(attempt.at("expires_in") == 600, "Registration lifetime differs");
    const auto token = text(attempt.at("registration_token"));
    const auto link = text(attempt.at("telegram_url"));
    constexpr std::string_view prefix = "https://t.me/iot2_test_bot?start=";
    require(link.starts_with(prefix), "Registration did not return the mock Telegram URL");
    const auto payload = link.substr(prefix.size());
    require(payload.size() == 64 && payload != token, "Telegram and browser credentials must differ");
    const auto registration = core.authenticated(token);
    if (boundaries)
    {
        core.authenticated(payload)("GET", "/auth/register/status", {}, 404);
        require(registration("GET", "/auth/register/status") == json{{"telegram_confirmed", false}},
                "Registration was already confirmed");
        registration("POST", "/users", {{"password", password}}, 409);
        telegram("POST", "/start", {{"user_id", chat + 2}, {"chat_type", "group"}, {"payload", payload}});
    }
    telegram("POST", "/start", {{"user_id", chat}, {"payload", payload}});
    const auto replies = [](Id user) { return telegram("GET", "/replies?chat_id=" + id(user)).at("result"); };
    waitFor([&] { return registration("GET", "/auth/register/status").at("telegram_confirmed") == true; },
            "Telegram bot did not confirm registration");
    waitFor([&] { return !replies(chat).empty(); }, "Telegram bot did not send a registration reply");
    if (boundaries)
    {
        telegram("POST", "/start", {{"user_id", chat + 2}, {"payload", payload}});
        json rejected;
        waitFor([&] { rejected = replies(chat + 2); return !rejected.empty(); }, "Reused link did not receive a reply");
        require(text(rejected.front()).find("недействительна") != std::string::npos, "Telegram accepted a reused link");
    }
    auto user = registration("POST", "/users", {{"password", password}}, 201);
    require(user.at("mail") == mail && user.at("telegram_id") == chat, "Registered user data differs");
    registration("GET", "/auth/register/status", {}, 404);
    return user;
}

void verifyRecovery(const Client& api, Id user, Id device, const Client& ingress, Id ruleId, json rule)
{
    require(compose({"port", "core-tls", "8443"}) == "127.0.0.1:18443",
            "CHECK_RESTART requires the Compose project on the test HTTPS port");
    const auto send = [&](int temperature) {
        return ingress("POST", "/ingest/telemetry", {{"device_id", device}, {"data", {{"temperature", temperature}}}}, 201);
    };
    const auto coreSql = [](const std::string& query) { return sql("db", "iot_user", "iot_core", query); };
    rule["enabled"] = true;
    api("PUT", "/rules/" + id(ruleId), rule);
    require(send(20).at("rules_evaluated") == true, "Initial telemetry was not evaluated");
    bool recovered = false;
    try
    {
        compose({"stop", "rules-db"});
        const auto saved = send(42);
        require(saved.at("rule_evaluation_pending") == true, "Telemetry was not acknowledged during rules outage");
        const auto measurement = saved.at("id").get<Id>();
        const auto readingsPath = "/devices/" + id(device) + "/telemetry";
        const auto before = api("GET", readingsPath);
        require(before.front().at("id") == measurement, "Committed measurement is absent");
        const auto jobQuery = "SELECT status FROM telemetry_rule_jobs WHERE telemetry_id=" + id(measurement);
        const auto status = coreSql(jobQuery);
        require(status == "processing" || status == "pending", "Rule job was not persisted");
        const std::string receiptsQuery = "SELECT count(*) FROM telemetry_replay_receipts";
        const auto receipts = coreSql(receiptsQuery);
        require(std::stoll(receipts) > 0, "Replay receipts were not persisted");

        compose({"stop", "--timeout", "25"});
        compose({"up", "--no-build", "--force-recreate", "-d", "--wait", "--wait-timeout", "75"});
        recovered = true;
        require(api("GET", readingsPath) == before && coreSql(receiptsQuery) == receipts, "State changed on recreation");
        waitFor([&] { return coreSql(jobQuery).empty(); }, "Rule evaluation job did not recover", 40s, 1s);
        const auto notifications = api("GET", "/users/" + id(user) + "/notifications");
        const auto match = [&](const json& item) { return item.at("telemetry_id") == measurement; };
        require(std::count_if(notifications.begin(), notifications.end(), match) == 1, "Recovered measurement must notify once");
        const auto notification = std::find_if(notifications.begin(), notifications.end(), match)->at("id").get<Id>();
        const auto deliveryQuery = "SELECT status FROM notification_deliveries WHERE notification_id=" + id(notification) + " ORDER BY channel";
        waitFor([&] { return sql("rules-db", "rules_user", "iot_rules", deliveryQuery) == "sent\nsent"; },
                "Recovered delivery did not reach both local channels", 15s, 1s);
        std::cout << "OK: committed telemetry and queued notifications recovered after outage and recreation\n";
    }
    catch (...)
    {
        if (!recovered) compose({"up", "--no-build", "-d", "--wait", "--wait-timeout", "75"});
        throw;
    }
}

void verifyEmail(const std::string& recipient, const std::string& message, Id device, Id user)
{
    json emails;
    waitFor([&] {
        emails = json::array();
        for (const auto& mail : mailpit("GET", "/api/v1/messages").at("messages").get<std::vector<json>>())
            if (std::any_of(mail.at("To").begin(), mail.at("To").end(), [&](const json& to) { return to.at("Address") == recipient; }))
                emails.push_back(mail);
        return emails.size() >= 4;
    }, "Mailpit did not receive four notifications");
    require(emails.size() == 4, "Mailpit received duplicate notifications");
    bool foundMessage = false;
    for (const auto& email : emails)
    {
        const auto full = mailpit("GET", "/api/v1/message/" + text(email.at("ID")));
        const auto plain = text(full.at("Text"));
        const auto html = text(full.at("HTML"));
        foundMessage |= plain.find(message) != std::string::npos && html.find(message) != std::string::npos;
        for (const auto* value : {"updated", "→", "Условие: ", "Время события: "})
            require(plain.find(value) != std::string::npos, "Mailpit text is missing notification context");
        for (const auto* value : {"Условие", "Предыдущее значение", "Время"})
            require(html.find(value) != std::string::npos, "Mailpit HTML is missing notification context");
        for (const auto* label : {"ID устройства", "ID измерения", "ID правила", "ID владельца"})
            require(html.find(label) == std::string::npos, "Mailpit HTML includes an internal ID");
        require(plain.find(" (ID ") == std::string::npos && plain.find("Измерение: #") == std::string::npos &&
                plain.find("Правило: #") == std::string::npos && plain.find("Владелец: #") == std::string::npos,
                "Mailpit text includes an internal ID");
    }
    require(foundMessage, "Mailpit message is missing the configured rule text");
    std::cout << "OK: 4 rule notifications delivered through SMTP; text + HTML verified in Mailpit\n";
}

class Integration
{
public:
    void run()
    {
        const auto mail = "integration-" + id(stamp_) + "@example.com";
        const auto renamedMail = "updated-" + id(stamp_) + "@example.com";
        core("GET", "/users", {}, 401);
        core("GET", "/devices", {}, 401);
        core("POST", "/users", {{"mail", mail}, {"telegram_id", stamp_}, {"password", password_}}, 400);
        const auto user = registerUser(mail, stamp_, password_, true);
        user_ = user.at("id");
        mail_ = mail;
        require(!user.contains("password") && !user.contains("password_hash"), "Registration exposed password data");
        auto credentials = json{{"mail", mail}, {"password", password_}};
        require(core("POST", "/auth/login", {{"mail", mail}, {"password", "wrong"}}, 401) ==
                core("POST", "/auth/login", {{"mail", "absent@example.com"}, {"password", password_}}, 401),
                "Login reveals whether an email exists");
        const auto session = core("POST", "/auth/login", credentials);
        require(session.at("user_id") == user_ && session.at("expires_in") == 86400, "Unexpected login response");
        api_ = core.authenticated(text(session.at("token")));
        const auto userPath = "/users/" + id(user_);
        require(api_("GET", userPath).at("telegram_id") == stamp_, "Incorrect linked Telegram account");
        api_("PUT", userPath, {{"mail", renamedMail}, {"telegram_id", stamp_ + 9}}, 400);
        require(api_("PUT", userPath, {{"mail", renamedMail}}).at("telegram_id") == stamp_, "Email change modified Telegram ID");
        mail_ = renamedMail;
        const auto device = api_("POST", "/devices", {{"name", "integration"}, {"notifications_enabled", true}}, 201);
        device_ = device.at("id");
        const auto devicePath = "/devices/" + id(device_);
        const auto deviceToken = text(device.at("device_token"));
        const auto ingress = core.authenticated(deviceToken);
        const auto adapterIngress = adapter.authenticated(deviceToken);
        api_("PUT", devicePath, {{"name", "updated"}, {"notifications_enabled", false}});
        require(api_("GET", userPath).at("users_devices").front().at("id") == device_, "User has no newly created device");
        const json data = {{"temperature", 22.5}, {"humidity", 48}};
        const json body = {{"device_id", device_}, {"data", data}};
        core("POST", "/ingest/telemetry", body, 401);
        const auto saved = ingress("POST", "/ingest/telemetry", body, 201);
        require(saved.at("data") == data && saved.at("user_id") == user_, "Ingress did not preserve data and ownership");
        const auto stored = api_("GET", devicePath);
        const auto& reading = stored.at("telemetry").front();
        require(reading.at("data") == data && reading.at("user_id") == user_ && stored.at("notifications_enabled") == false,
                "Device read did not return telemetry and saved notification settings");
        expectOnly(api_("GET", "/devices"), device_);
        expectOnly(api_("GET", "/users"), user_);
        core("POST", "/telemetry/encrypted", {{"payload", "AAAA"}}, 400);
        adapter("POST", "/telemetry", json::object(), 400);

        json rule = {{"device_id", device_}, {"field", "temperature"}, {"operator", "gt"}, {"threshold", 30},
                     {"message", "Температура выше 30"}, {"enabled", true}};
        rules_.push_back(api_("POST", "/rules", rule, 201).at("id"));
        require(api_("GET", devicePath + "/rules").size() == 1, "Device rule missing");
        const auto telemetry = [&](const json& value, int expected) {
            const auto response = adapterIngress("POST", "/telemetry", {{"device_id", device_}, {"data", value}}, 201);
            require(response.at("rules_evaluated") == true && response.at("notifications_created") == expected &&
                    response.at("device_id") == device_ && response.at("user_id") == user_, "Unexpected rule evaluation result");
        };
        telemetry({{"temperature", 35}}, 0);
        api_("PUT", devicePath, {{"name", "updated"}, {"notifications_enabled", true}});
        for (const auto [value, expected] : {std::pair{20, 0}, {35, 1}, {36, 0}, {25, 0}, {40, 1}})
            telemetry({{"temperature", value}}, expected);
        telemetry({{"humidity", 48}}, 0);
        telemetry({{"temperature", "hot"}}, 0);

        const auto notificationsPath = userPath + "/notifications";
        const auto notifications = api_("GET", notificationsPath);
        require(notifications.size() == 2, "Expected two threshold crossings");
        const auto& notification = notifications.front();
        require(notification.at("telegram_id") == stamp_ && notification.at("message") == rule.at("message") &&
                notification.at("previous_value") == 25 && notification.at("current_value") == 40, "Wrong threshold event");
        const auto context = notification.at("context");
        require(context.at("device") == json{{"id", device_}, {"name", "updated"}} &&
                context.at("user").at("id") == user_ && context.at("user").at("mail") == renamedMail &&
                context.at("user").at("telegram_id") == stamp_ && context.at("rule").at("id") == rules_.front() &&
                context.at("rule").at("operator") == "gt" && context.at("rule").at("threshold") == 30 &&
                context.at("telemetry").at("id") == notification.at("telemetry_id") &&
                context.at("telemetry").at("data") == json{{"temperature", 40}} &&
                context.at("telemetry").at("previous_data") == json{{"temperature", 25}} &&
                !text(context.at("occurred_at")).empty(), "Incomplete notification snapshot");
        const auto verifySnapshot = [&] {
            const auto history = api_("GET", notificationsPath);
            const auto found = std::find_if(history.begin(), history.end(), [&](const json& row) {
                return row.at("id") == notification.at("id");
            });
            require(found != history.end() && found->at("context") == context, "Notification snapshot changed");
        };
        rule["enabled"] = false;
        const auto rulePath = "/rules/" + id(rules_.front());
        api_("PUT", rulePath, rule);
        telemetry({{"temperature", 20}}, 0);
        telemetry({{"temperature", 35}}, 0);
        auto invalid = rule;
        invalid["operator"] = "invalid";
        api_("POST", "/rules", invalid, 400);
        for (const auto& [operation, field] : {std::pair{"changed", "door"}, {"delta", "pressure"}})
            rules_.push_back(api_("POST", "/rules", {{"device_id", device_}, {"field", field}, {"operator", operation},
                                                     {"threshold", 5}, {"message", operation}}, 201).at("id"));
        telemetry({{"door", false}, {"pressure", 10}}, 0);
        telemetry({{"door", true}, {"pressure", 16}}, 2);
        telemetry({{"door", true}, {"pressure", 17}}, 0);
        api_("PUT", devicePath, {{"name", "renamed-after-event"}, {"notifications_enabled", true}});
        verifySnapshot();
        if (env("CHECK_EMAIL") == "1") verifyEmail(renamedMail, text(rule.at("message")), device_, user_);

        verifyOwnership(userPath, devicePath, notificationsPath, rulePath, rule);
        verifySnapshot();
        if (env("CHECK_RESTART") == "1") verifyRecovery(api_, user_, device_, ingress, rules_.front(), rule);
        verifySessions();
        cleanup();
        std::cout << "OK: Telegram registration, password login, session revocation, access control, telemetry and rules\n";
    }

    void cleanup()
    {
        const auto originalUser = user_;
        if (user_)
        {
            if (api_.token.empty()) api_ = login(mail_, password_);
            for (const auto rule : rules_) api_("DELETE", "/rules/" + id(rule), {}, 204);
            rules_.clear();
            if (device_)
            {
                const auto path = "/devices/" + id(device_);
                api_("DELETE", path, {}, 204);
                api_("GET", path, {}, 404);
                device_ = 0;
            }
            api_("DELETE", "/users/" + id(user_), {}, 204);
            user_ = 0;
            api_("GET", "/devices", {}, 401);
        }
        if (otherUser_)
        {
            if (otherApi_.token.empty()) otherApi_ = login(otherMail_, initialPassword);
            otherApi_("DELETE", "/users/" + id(otherUser_), {}, 204);
            otherUser_ = 0;
        }
        if (originalUser) sql("rules-db", "rules_user", "iot_rules", "DELETE FROM notifications WHERE user_id=" + id(originalUser));
    }

private:
    static constexpr const char* initialPassword = "Integration password for API";

    static Client login(const std::string& mail, const std::string& password)
    {
        return core.authenticated(text(core("POST", "/auth/login", {{"mail", mail}, {"password", password}}).at("token")));
    }

    static void expectOnly(const json& list, Id expected)
    {
        require(list.is_array() && list.size() == 1 && list.front().at("id") == expected, "Owner list is not isolated");
    }

    void verifyOwnership(const std::string& userPath, const std::string& devicePath, const std::string& notificationsPath,
                         const std::string& rulePath, json rule)
    {
        otherMail_ = "other-" + id(stamp_) + "@example.com";
        otherUser_ = registerUser(otherMail_, stamp_ + 1, initialPassword).at("id");
        otherApi_ = login(otherMail_, initialPassword);
        require(otherApi_("GET", "/devices") == json::array(), "New user can see foreign devices");
        expectOnly(otherApi_("GET", "/users"), otherUser_);
        for (const auto& path : {userPath, notificationsPath, devicePath, devicePath + "/rules"})
            otherApi_("GET", path, {}, 404);
        otherApi_("PUT", devicePath, {{"name", "another-owner"}}, 404);
        otherApi_("DELETE", devicePath, {}, 404);
        otherApi_("POST", "/rules", rule, 404);
        otherApi_("DELETE", rulePath, {}, 404);
        const auto otherDevice = otherApi_("POST", "/devices", {{"name", "other"}, {"user_id", user_}}, 201);
        const auto otherDeviceId = otherDevice.at("id").get<Id>();
        require(otherDevice.at("user_id") == otherUser_, "Client assigned a foreign owner");
        rule["device_id"] = otherDeviceId;
        otherApi_("PUT", rulePath, rule, 404);
        otherApi_("DELETE", "/devices/" + id(otherDeviceId), {}, 204);
        require(api_("PUT", devicePath, {{"name", "renamed-after-event"}, {"user_id", otherUser_}}).at("user_id") == user_,
                "Client changed the device owner");
    }

    void verifySessions()
    {
        const std::string newPassword = "Different integration password";
        api_("PUT", "/auth/password", {{"current_password", "wrong"}, {"new_password", newPassword}}, 403);
        api_("PUT", "/auth/password", {{"current_password", password_}, {"new_password", newPassword}}, 204);
        password_ = newPassword;
        api_("GET", "/users", {}, 401);
        api_.token.clear();
        core("POST", "/auth/login", {{"mail", mail_}, {"password", initialPassword}}, 401);
        const auto oldSession = login(mail_, password_);
        api_ = login(mail_, password_);
        oldSession("GET", "/users", {}, 401);
        api_("POST", "/auth/logout", {}, 204);
        api_("GET", "/users", {}, 401);
        api_.token.clear();
        api_ = login(mail_, password_);
    }

    const Id stamp_ = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    std::string mail_, otherMail_, password_ = initialPassword;
    Id user_ = 0, device_ = 0, otherUser_ = 0;
    Client api_ = core, otherApi_ = core;
    std::vector<Id> rules_;
};
}

int main()
{
    Integration test;
    try
    {
        std::filesystem::current_path(IOT_PROJECT_ROOT);
        test.run();
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        try { test.cleanup(); }
        catch (const std::exception& cleanupError) { std::cerr << "Cleanup: " << cleanupError.what() << '\n'; }
        return 1;
    }
}
