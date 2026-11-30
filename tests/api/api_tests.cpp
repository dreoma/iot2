#include <gtest/gtest.h>
#include <chrono>
#include <regex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <cstdlib>
#include <stdexcept>
#include "http_client.h"
#include "encoder.h"
#include <nlohmann/json.hpp>

namespace
{
std::string setting(const char *name, const char *fallback)
{
    const auto value = std::getenv(name);
    return value ? value : fallback;
}
const std::string ADAPTER_URL = setting("IOT_TEST_ADAPTER_URL", "http://127.0.0.1:18081");

const std::string CORE_URL = setting("IOT_TEST_CORE_URL", "https://core-tls:18443");

const std::string CA_FILE =
    setting("IOT_TEST_CA_FILE", "certs/ca.crt");

const std::string CORE_RESOLVE = setting("IOT_TEST_CORE_RESOLVE", "core-tls:18443:127.0.0.1");
const std::string TELEGRAM_URL = setting("IOT_TEST_TELEGRAM_URL", "http://127.0.0.1:18085");
using Json = nlohmann::json;
std::string activeToken;
struct TestUser { long long id; std::string token; };
std::vector<TestUser> testUsers;
std::string baselineToken;
std::unordered_map<long long, std::string> deviceTokens;

HttpResponse rawCore(const std::string &method, const std::string &path,
                     const std::string &body = "", const std::string &token = "")
{
    const auto response = HttpClient::request(method, CORE_URL + path, body, CA_FILE, CORE_RESOLVE, token);
    const auto route = path.starts_with("/api/v1/") ? path.substr(7) : path;
    const std::regex credentialsRoute(R"(/devices/([0-9]+)/credentials)");
    std::smatch match;
    if (method == "POST" &&
        ((route == "/devices" && response.status == 201) ||
         (std::regex_match(route, credentialsRoute) && response.status == 200)))
    {
        const auto created = Json::parse(response.body);
        const auto id = created.at(route == "/devices" ? "id" : "device_id").get<long long>();
        deviceTokens[id] = created.at("device_token").get<std::string>();
    }
    if (method == "DELETE" && response.status == 204 &&
        std::regex_match(route, match, credentialsRoute))
        deviceTokens.erase(std::stoll(match[1].str()));
    return response;
}

std::string deviceTokenFor(const Json &body)
{
    if (!body.is_object() || !body.contains("device_id") || !body.at("device_id").is_number_integer())
        return "";
    const auto found = deviceTokens.find(body.at("device_id").get<long long>());
    // A valid token shape lets an unknown device reach the 404 lookup branch.
    return found == deviceTokens.end() ? std::string(64, 'a') : found->second;
}

HttpResponse adapterPost(const std::string &body)
{
    const auto parsed = Json::parse(body, nullptr, false);
    return HttpClient::post(ADAPTER_URL + "/telemetry", body, "", "", deviceTokenFor(parsed));
}

HttpResponse registerUser(const std::string &body)
{
    const auto input = Json::parse(body);
    const std::string password = "API integration test password";
    auto started = rawCore("POST", "/auth/register/start", Json{{"mail", input.at("mail")}}.dump());
    if (started.status != 201) return started;
    const auto attempt = Json::parse(started.body);
    const std::string registrationToken = attempt.at("registration_token");
    const std::string link = attempt.at("telegram_url");
    const auto payload = link.substr(link.find("?start=") + 7);
    auto confirmed = HttpClient::post(TELEGRAM_URL + "/start",
        Json{{"user_id", input.at("telegram_id")}, {"payload", payload}}.dump());
    if (confirmed.status != 200) throw std::runtime_error(confirmed.body);
    bool ready = false;
    for (int i = 0; i < 60; ++i)
    {
        const auto status = rawCore("GET", "/auth/register/status", "", registrationToken);
        if (status.status == 200 && Json::parse(status.body).at("telegram_confirmed").get<bool>())
        { ready = true; break; }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (!ready) throw std::runtime_error("Telegram registration timed out");
    const auto created = rawCore("POST", "/users", Json{{"password", password}}.dump(), registrationToken);
    if (created.status != 201) return created;
    const auto login = rawCore("POST", "/auth/login",
        Json{{"mail", input.at("mail")}, {"password", password}}.dump());
    if (login.status != 200) throw std::runtime_error(login.body);
    activeToken = Json::parse(login.body).at("token");
    testUsers.push_back({Json::parse(created.body).at("id").get<long long>(), activeToken});
    return created;
}

void ensureSession()
{
    if (!activeToken.empty()) return;
    if (!baselineToken.empty()) { activeToken = baselineToken; return; }
    const auto stamp = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const auto user = registerUser(Json{{"mail", "api-baseline-" + std::to_string(stamp) + "@example.com"},
                                        {"telegram_id", stamp}}.dump());
    if (user.status != 201) throw std::runtime_error(user.body);
    baselineToken = activeToken;
}

HttpResponse corePost(const std::string &path, const std::string &body)
{
    if (path != "/users" && !path.starts_with("/telemetry")) ensureSession();
    return rawCore("POST", path, body, activeToken);
}
std::string encryptRawForCore(const std::string &plaintext)
{
    const char *key = std::getenv("TRAFFIC_KEY_HEX");
    if (!key) throw std::runtime_error("TRAFFIC_KEY_HEX environment variable is missing");
    return Encoder(key).encrypt(plaintext);
}
std::string encryptForCore(const std::string &plaintext)
{
    auto parsed = Json::parse(plaintext, nullptr, false);
    if (parsed.is_object() && parsed.contains("device_id") &&
        parsed.at("device_id").is_number_integer() && !parsed.contains("device_token"))
    {
        parsed["device_token"] = deviceTokenFor(parsed);
        return encryptRawForCore(parsed.dump());
    }
    // Preserve malformed plaintext and explicitly supplied credentials in negative tests.
    return encryptRawForCore(plaintext);
}
HttpResponse coreGet(const std::string &path)
{
    ensureSession();
    return rawCore("GET", path, "", activeToken);
}
HttpResponse corePut(const std::string &path, const std::string &body)
{
    ensureSession();
    return rawCore("PUT", path, body, activeToken);
}
HttpResponse coreDelete(const std::string &path)
{
    ensureSession();
    const auto response = rawCore("DELETE", path, "", activeToken);
    if (response.status == 204 && path.starts_with("/users/")) activeToken = baselineToken;
    return response;
}

long long extractId(const std::string& body)
{
    const std::regex pattern(R"("id"\s*:\s*(\d+))");
    std::smatch match;

    if (!std::regex_search(body, match, pattern))
        throw std::runtime_error(
            "Cannot find user id in response: " + body
        );

    return std::stoll(match[1].str());
}
}

// Device credentials are independent of the owner's management session.
class DeviceCredentialsApiTest : public testing::TestWithParam<std::string>
{
protected:
    std::string ownerToken;
    std::vector<long long> deviceIds;
    std::vector<std::string> issuedTokens;
    Json createdDevice;

    std::string devicePath() const
    {
        return GetParam() + "/devices/" + std::to_string(deviceIds.at(0));
    }

    Json telemetry() const
    {
        return Json{{"device_id", deviceIds.at(0)}, {"data", {{"temperature", 22.5}}}};
    }

    void SetUp() override
    {
        ensureSession();
        ownerToken = activeToken;
        for (int i = 0; i < 2; ++i)
        {
            const auto response = rawCore("POST", GetParam() + "/devices",
                Json{{"name", "device-auth-" + std::to_string(i)}, {"notifications_enabled", false}}.dump(),
                ownerToken);
            ASSERT_EQ(response.status, 201) << response.body;
            const auto device = Json::parse(response.body);
            deviceIds.push_back(device.at("id").get<long long>());
            issuedTokens.push_back(device.at("device_token").get<std::string>());
            EXPECT_TRUE(std::regex_match(issuedTokens.back(), std::regex("[0-9a-f]{64}")));
            if (i == 0) createdDevice = device;
        }
        EXPECT_NE(issuedTokens[0], issuedTokens[1]);
    }

    void TearDown() override
    {
        activeToken = ownerToken;
        for (const auto id : deviceIds)
        {
            try
            {
                const auto response = rawCore("DELETE", GetParam() + "/devices/" + std::to_string(id),
                                              "", ownerToken);
                EXPECT_EQ(response.status, 204) << response.body;
                deviceTokens.erase(id);
            }
            catch (const std::exception &error) { ADD_FAILURE() << error.what(); }
        }
    }

    HttpResponse postCore(const Json &plaintext, bool injectToken = true) const
    {
        const auto encrypted = injectToken ? encryptForCore(plaintext.dump())
                                           : encryptRawForCore(plaintext.dump());
        return rawCore("POST", GetParam().empty() ? "/telemetry/encrypted" : GetParam() + "/telemetry",
                       Json{{"payload", encrypted}}.dump());
    }

    void expectNoSecrets(const Json &value) const
    {
        if (value.is_object())
            for (const auto &item : value.items())
            {
                EXPECT_EQ(item.key().find("token"), std::string::npos) << item.key();
                EXPECT_EQ(item.key().find("hash"), std::string::npos) << item.key();
                EXPECT_EQ(item.key().find("digest"), std::string::npos) << item.key();
                expectNoSecrets(item.value());
            }
        else if (value.is_array())
            for (const auto &item : value) expectNoSecrets(item);
        else if (value.is_string())
        {
            const auto text = value.get<std::string>();
            for (const auto &token : issuedTokens)
                EXPECT_EQ(text.find(token), std::string::npos);
            EXPECT_EQ(text.find(ownerToken), std::string::npos);
        }
    }

    void expectPublicDevice(const Json &device, bool configured) const
    {
        ASSERT_TRUE(device.is_object());
        ASSERT_TRUE(device.contains("credentials_configured"));
        ASSERT_TRUE(device.at("credentials_configured").is_boolean());
        EXPECT_EQ(device.at("credentials_configured"), configured);
        expectNoSecrets(device);
    }

    void expectPublicViews(bool configured) const
    {
        const auto fetched = coreGet(devicePath());
        ASSERT_EQ(fetched.status, 200) << fetched.body;
        expectPublicDevice(Json::parse(fetched.body), configured);
        const auto updated = corePut(devicePath(),
            R"({"name":"device-auth-updated","notifications_enabled":false})");
        ASSERT_EQ(updated.status, 200) << updated.body;
        expectPublicDevice(Json::parse(updated.body), configured);
        const auto listed = coreGet(GetParam() + "/devices");
        ASSERT_EQ(listed.status, 200) << listed.body;
        const auto result = Json::parse(listed.body);
        const auto &rows = GetParam().empty() ? result : result.at("data");
        ASSERT_TRUE(rows.is_array());
        expectNoSecrets(result);
        bool found = false;
        for (const auto &device : rows)
        {
            ASSERT_TRUE(device.at("credentials_configured").is_boolean());
            if (device.at("id") == deviceIds.at(0))
            {
                found = true;
                expectPublicDevice(device, configured);
            }
        }
        EXPECT_TRUE(found);
    }

    void expectIngressAccepted() const
    {
        const auto adapter = adapterPost(telemetry().dump());
        EXPECT_EQ(adapter.status, 201) << adapter.body;
        const auto core = postCore(telemetry());
        EXPECT_EQ(core.status, 201) << core.body;
        if (adapter.status == 201) expectNoSecrets(Json::parse(adapter.body));
        if (core.status == 201) expectNoSecrets(Json::parse(core.body));
    }

    void expectTokenRejected(const std::string &token) const
    {
        const auto adapter = HttpClient::post(ADAPTER_URL + "/telemetry", telemetry().dump(), "", "", token);
        EXPECT_EQ(adapter.status, 401) << adapter.body;
        auto plaintext = telemetry();
        plaintext["device_token"] = token;
        const auto core = postCore(plaintext);
        EXPECT_EQ(core.status, 401) << core.body;
    }
};

TEST_P(DeviceCredentialsApiTest, ReturnsOneTimeTokenWithUsualDeviceJson)
{
    auto publicFields = createdDevice;
    ASSERT_EQ(publicFields.erase("device_token"), 1);
    EXPECT_EQ(publicFields.at("id"), deviceIds[0]);
    EXPECT_EQ(publicFields.at("name"), "device-auth-0");
    EXPECT_TRUE(publicFields.at("user_id").is_number_integer());
    EXPECT_EQ(publicFields.at("notifications_enabled"), false);
    EXPECT_EQ(publicFields.at("api_protocol"), "http-json");
    EXPECT_TRUE(publicFields.at("telemetry_fields").is_array());
    EXPECT_TRUE(publicFields.at("telemetry").is_array());
    expectPublicDevice(publicFields, true);
    EXPECT_EQ(deviceTokens.at(deviceIds[0]), issuedTokens[0]);
    expectPublicViews(true);
    expectIngressAccepted();
}

TEST_P(DeviceCredentialsApiTest, RejectsMissingWrongAndOtherDeviceTokens)
{
    const auto missingAdapter = HttpClient::post(ADAPTER_URL + "/telemetry", telemetry().dump());
    EXPECT_EQ(missingAdapter.status, 401) << missingAdapter.body;
    // Bypass automatic injection to send an actually absent plaintext field.
    const auto missingCore = postCore(telemetry(), false);
    EXPECT_EQ(missingCore.status, 401) << missingCore.body;
    auto wrongToken = issuedTokens[0];
    wrongToken[0] = wrongToken[0] == 'a' ? 'b' : 'a';
    for (const auto &token : {std::string(), wrongToken, issuedTokens[1], ownerToken,
                              std::string(63, 'a'), std::string(65, 'a'), std::string(64, 'A')})
        expectTokenRejected(token);
    const auto listed = coreGet(devicePath() + "/telemetry");
    ASSERT_EQ(listed.status, 200) << listed.body;
    EXPECT_TRUE(Json::parse(listed.body).empty());
    expectIngressAccepted();
}

TEST_P(DeviceCredentialsApiTest, RotatesRevokesAndReissuesCredentials)
{
    expectIngressAccepted();
    const auto credentialsPath = devicePath() + "/credentials";
    const auto rotated = rawCore("POST", credentialsPath, "{}", ownerToken);
    ASSERT_EQ(rotated.status, 200) << rotated.body;
    const auto rotation = Json::parse(rotated.body);
    EXPECT_EQ(rotation.size(), 2);
    EXPECT_EQ(rotation.at("device_id"), deviceIds[0]);
    const auto newToken = rotation.at("device_token").get<std::string>();
    EXPECT_TRUE(std::regex_match(newToken, std::regex("[0-9a-f]{64}")));
    EXPECT_NE(newToken, issuedTokens[0]);
    issuedTokens.push_back(newToken);
    EXPECT_EQ(deviceTokens.at(deviceIds[0]), newToken);
    expectTokenRejected(issuedTokens[0]);
    expectIngressAccepted();
    expectPublicViews(true);

    const auto revoked = rawCore("DELETE", credentialsPath, "", ownerToken);
    ASSERT_EQ(revoked.status, 204) << revoked.body;
    EXPECT_TRUE(revoked.body.empty());
    EXPECT_EQ(deviceTokens.count(deviceIds[0]), 0);
    expectTokenRejected(newToken);
    expectTokenRejected(issuedTokens[0]);
    expectPublicViews(false);

    const auto reissued = rawCore("POST", credentialsPath, "{}", ownerToken);
    ASSERT_EQ(reissued.status, 200) << reissued.body;
    const auto reissue = Json::parse(reissued.body);
    EXPECT_EQ(reissue.size(), 2);
    EXPECT_EQ(reissue.at("device_id"), deviceIds[0]);
    const auto reissuedToken = reissue.at("device_token").get<std::string>();
    EXPECT_TRUE(std::regex_match(reissuedToken, std::regex("[0-9a-f]{64}")));
    EXPECT_NE(reissuedToken, newToken);
    EXPECT_NE(reissuedToken, issuedTokens[0]);
    issuedTokens.push_back(reissuedToken);
    EXPECT_EQ(deviceTokens.at(deviceIds[0]), reissuedToken);
    expectIngressAccepted();
    expectTokenRejected(newToken);
    expectTokenRejected(issuedTokens[0]);
    expectPublicViews(true);
}

TEST_P(DeviceCredentialsApiTest, RequiresOwnerSessionAndHidesForeignCredentials)
{
    const auto credentialsPath = devicePath() + "/credentials";
    for (const std::string method : {"POST", "DELETE"})
    {
        for (const auto &token : {std::string(), issuedTokens[0]})
        {
            const auto denied = rawCore(method, credentialsPath, "", token);
            EXPECT_EQ(denied.status, 401) << method << ": " << denied.body;
        }
        const auto unknown = rawCore(method, GetParam() + "/devices/9223372036854775807/credentials",
                                     "", ownerToken);
        EXPECT_EQ(unknown.status, 404) << method << ": " << unknown.body;
    }
    const auto stamp = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const auto other = registerUser(Json{{"mail", "foreign-device-auth-" + std::to_string(stamp) + "@example.com"},
                                         {"telegram_id", stamp}}.dump());
    ASSERT_EQ(other.status, 201) << other.body;
    const auto foreignToken = activeToken;
    activeToken = ownerToken;
    for (const std::string method : {"POST", "DELETE"})
    {
        const auto foreign = rawCore(method, credentialsPath, "", foreignToken);
        EXPECT_EQ(foreign.status, 404) << method << ": " << foreign.body;
    }
    EXPECT_EQ(deviceTokens.at(deviceIds[0]), issuedTokens[0]);
    expectIngressAccepted();
    expectPublicViews(true);
    EXPECT_EQ(rawCore("DELETE", "/users/" + std::to_string(extractId(other.body)), "", foreignToken).status, 204);
}

TEST_P(DeviceCredentialsApiTest, ValidatesMalformedJsonBeforeDeviceAuthentication)
{
    const auto truncated = "{\"device_id\":" + std::to_string(deviceIds[0]) + ",\"data\":";
    for (const auto &plaintext : {std::string("not json"), std::string("{"), truncated})
    {
        for (const auto &token : {std::string(), std::string(64, 'a')})
        {
            const auto adapter = HttpClient::post(ADAPTER_URL + "/telemetry", plaintext, "", "", token);
            EXPECT_EQ(adapter.status, 400) << adapter.body;
        }
        const auto path = GetParam().empty() ? "/telemetry/encrypted" : GetParam() + "/telemetry";
        const auto envelope = rawCore("POST", path, plaintext);
        EXPECT_EQ(envelope.status, 400) << envelope.body;
        const auto decrypted = rawCore("POST", path,
            Json{{"payload", encryptForCore(plaintext)}}.dump());
        EXPECT_EQ(decrypted.status, 400) << decrypted.body;
    }
}

INSTANTIATE_TEST_SUITE_P(ApiPrefixes, DeviceCredentialsApiTest,
                        testing::Values(std::string(""), std::string("/api/v1")));

// Проверяем защищённые запросы телеметрии с обоими префиксами API.

TEST(TelemetryQueryApiTest, RequiresSession)
{
    for (const std::string prefix : {"", "/api/v1"})
        for (const std::string suffix : {"/telemetry", "/telemetry/temperature"})
        {
            const auto response = rawCore("GET", prefix + "/devices/0" + suffix);
            ASSERT_EQ(response.status, 401) << response.body;
            EXPECT_EQ(Json::parse(response.body).at("error").at("code"), "UNAUTHORIZED");
        }
}

TEST(TelemetryQueryApiTest, RejectsMalformedPaginationAndDates)
{
    for (const std::string prefix : {"", "/api/v1"})
        for (const std::string suffix : {"/telemetry", "/telemetry/temperature"})
        {
            const auto path = prefix + "/devices/0" + suffix;
            for (const auto *query : {"limit=10abc", "limit=0", "limit=501", "offset=-1",
                                      "offset=100001", "from=2023-02-29T00:00:00Z",
                                      "from=2024-02-01T00:00:00Z&to=2024-01-01T00:00:00Z"})
            {
                const auto response = coreGet(path + "?" + query);
                EXPECT_EQ(response.status, 400) << path << "?" << query << ": " << response.body;
            }
            if (suffix == "/telemetry/temperature")
            {
                EXPECT_EQ(coreGet(path + "?offset=1").status, 400);
            }
        }
}

TEST(TelemetryQueryApiTest, ReturnsNotFoundForMissingDevice)
{
    for (const std::string prefix : {"", "/api/v1"})
        for (const std::string suffix : {"/telemetry", "/telemetry/temperature"})
        {
            const auto path = prefix + "/devices/0" + suffix;
            const auto response = coreGet(path);
            EXPECT_EQ(response.status, 404) << path << ": " << response.body;
        }
}

TEST(TelemetryQueryApiTest, ReadsStoredMeasurementsWithRangeAndOffset)
{
    const auto stamp = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    struct Cleanup
    {
        long long user = 0;
        long long device = 0;
        ~Cleanup()
        {
            try
            {
                if (device) coreDelete("/api/v1/devices/" + std::to_string(device));
                if (user) coreDelete("/users/" + std::to_string(user));
            }
            catch (...) {}  // Cleanup must not terminate a failed test.
        }
    } cleanup;
    const auto user = registerUser(Json{{"mail", "query-" + std::to_string(stamp) + "@example.com"},
                                        {"telegram_id", stamp}}.dump());
    ASSERT_EQ(user.status, 201) << user.body;
    cleanup.user = extractId(user.body);
    const auto device = corePost("/api/v1/devices", Json{{"name", "query-test"}}.dump());
    ASSERT_EQ(device.status, 201) << device.body;
    cleanup.device = extractId(device.body);
    const auto deviceId = std::to_string(cleanup.device);
    std::vector<long long> ids;
    for (int value : {20, 25})
    {
        const auto encrypted = encryptForCore(Json{{"device_id", cleanup.device},
            {"data", {{"temperature", value}, {"humidity", 48.2}}}}.dump());
        const auto saved = corePost("/api/v1/telemetry", Json{{"payload", encrypted}}.dump());
        ASSERT_EQ(saved.status, 201) << saved.body;
        ids.push_back(extractId(saved.body));
    }
    for (const std::string prefix : {"", "/api/v1"})
    {
        const auto path = prefix + "/devices/" + deviceId + "/telemetry";
        const auto latest = coreGet(path + "?limit=1&offset=0");
        ASSERT_EQ(latest.status, 200) << latest.body;
        const auto latestRows = Json::parse(latest.body);
        ASSERT_TRUE(latestRows.is_array());
        ASSERT_EQ(latestRows.size(), 1);
        EXPECT_EQ(latestRows[0].at("id"), ids[1]);
        const auto older = coreGet(path + "?limit=1&offset=1&from=2000-01-01T00:00:00Z&to=9999-01-01T00:00:00Z");
        ASSERT_EQ(older.status, 200) << older.body;
        const auto olderRows = Json::parse(older.body);
        ASSERT_TRUE(olderRows.is_array());
        ASSERT_EQ(olderRows.size(), 1);
        EXPECT_EQ(olderRows[0].at("id"), ids[0]);
        EXPECT_EQ(olderRows[0].at("data").at("humidity"), 48.2);
        const auto exhausted = coreGet(path + "?offset=2");
        ASSERT_EQ(exhausted.status, 200) << exhausted.body;
        EXPECT_EQ(Json::parse(exhausted.body), Json::array());
        const auto outside = coreGet(path + "?to=2000-01-01T00:00:00Z");
        ASSERT_EQ(outside.status, 200) << outside.body;
        EXPECT_EQ(Json::parse(outside.body), Json::array());

        const auto aggregate = coreGet(path + "/temperature?limit=10");
        ASSERT_EQ(aggregate.status, 200) << aggregate.body;
        const auto buckets = Json::parse(aggregate.body);
        ASSERT_TRUE(buckets.is_array());
        ASSERT_FALSE(buckets.empty());
        long long samples = 0;
        double temperatureSum = 0;
        for (const auto &bucket : buckets)
        {
            EXPECT_EQ(bucket.at("device_id"), cleanup.device);
            const auto count = bucket.at("sample_count").get<long long>();
            samples += count;
            temperatureSum += bucket.at("temperature_avg").get<double>() * static_cast<double>(count);
            EXPECT_GE(bucket.at("temperature_min").get<double>(), 20);
            EXPECT_LE(bucket.at("temperature_max").get<double>(), 25);
        }
        EXPECT_EQ(samples, 2);
        EXPECT_DOUBLE_EQ(temperatureSum, 45);
        const auto outsideAggregate = coreGet(path + "/temperature?to=2000-01-01T00:00:00Z");
        ASSERT_EQ(outsideAggregate.status, 200) << outsideAggregate.body;
        EXPECT_EQ(Json::parse(outsideAggregate.body), Json::array());
    }
}

// Проверяем Adapter.

TEST(AdapterApiTest, RejectsTelemetryWithoutDeviceId)
{
    const auto response = adapterPost(R"({"data":{"temperature":22.5}})"
    );

    EXPECT_EQ(response.status, 400);
}

TEST(AdapterApiTest, ReturnsNotFoundForUnknownDeviceWithValidTokenShape)
{
    const auto response = adapterPost(
        R"({"device_id":9223372036854775807,"data":{"temperature":22.5}})");
    EXPECT_EQ(response.status, 404) << response.body;
}

// Проверяем Core: Devices.

TEST(DeviceApiTest, RejectsDeviceWithoutName)
{
    const auto response = corePost(
        "/devices",
        R"({"user_id":1})"
    );

    EXPECT_EQ(response.status, 400);
}

TEST(DeviceApiTest, UsesAuthenticatedOwnerWithoutUserId)
{
    const auto response = corePost("/devices", R"({"name":"API Test Device"})");
    ASSERT_EQ(response.status, 201) << response.body;
    EXPECT_EQ(coreDelete("/devices/" + std::to_string(extractId(response.body))).status, 204);
}

TEST(DeviceApiTest, ListsDevices)
{
    const auto response = coreGet("/devices");

    EXPECT_EQ(response.status, 200);
}

TEST(DeviceApiTest, ReturnsNotFoundForUnknownDevice)
{
    const auto response = coreGet("/devices/0");

    EXPECT_EQ(response.status, 404);
}

TEST(DeviceApiTest, RejectsUpdateWithoutRequiredFields)
{
    const auto response = corePut(
        "/devices/0",
        "{}"
    );

    EXPECT_EQ(response.status, 400);
}

TEST(DeviceApiTest, ReturnsNotFoundWhenDeletingUnknownDevice)
{
    const auto response = coreDelete("/devices/0");

    EXPECT_EQ(response.status, 404);
}

TEST(DeviceApiTest, SupportsDeviceCrud)
{
    const auto timestamp =
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::system_clock::now().time_since_epoch()
        ).count();

    // 1. Создаём пользователя — владельца устройства.

    const std::string telegramId = std::to_string(timestamp);
    const std::string mail =
        "device-test-" + telegramId + "@example.com";

    const std::string userBody =
        R"({"telegram_id":)" + telegramId +
        R"(,"mail":")" + mail + R"("})";

    const auto userResponse = registerUser(userBody);

    ASSERT_EQ(userResponse.status, 201)
        << userResponse.body;

    const long long userId = extractId(userResponse.body);

    const std::string userPath =
        "/users/" + std::to_string(userId);

    // 2. Создаём устройство.

    const std::string deviceName =
        "API Device " + telegramId;

    const std::string deviceBody =
        R"({"name":")" + deviceName +
        R"(","user_id":)" + std::to_string(userId) +
        R"(})";

    const auto createResponse = corePost(
        "/devices",
        deviceBody
    );

    ASSERT_EQ(createResponse.status, 201)
        << createResponse.body;

    const long long deviceId = extractId(createResponse.body);

    const std::string devicePath =
        "/devices/" + std::to_string(deviceId);

    // 3. Получаем устройство.

    const auto getResponse = coreGet(devicePath);

    ASSERT_EQ(getResponse.status, 200)
        << getResponse.body;

    EXPECT_NE(
        getResponse.body.find(deviceName),
        std::string::npos
    );

    // 4. Изменяем устройство.

    const std::string updatedName =
        "Updated API Device " + telegramId;

    const std::string updateBody =
        R"({"name":")" + updatedName +
        R"(","user_id":)" + std::to_string(userId) +
        R"(,"notifications_enabled":false})";

    const auto updateResponse = corePut(
        devicePath,
        updateBody
    );

    ASSERT_EQ(updateResponse.status, 200)
        << updateResponse.body;

    // 5. Проверяем изменения.

    const auto updatedGetResponse = coreGet(devicePath);

    ASSERT_EQ(updatedGetResponse.status, 200);

    EXPECT_NE(
        updatedGetResponse.body.find(updatedName),
        std::string::npos
    );

    // 6. Удаляем устройство.

    const auto deleteResponse = coreDelete(devicePath);

    ASSERT_EQ(deleteResponse.status, 204);

    // 7. Проверяем удаление устройства.

    const auto deletedGetResponse = coreGet(devicePath);

    EXPECT_EQ(deletedGetResponse.status, 404);

    // 8. Удаляем тестового пользователя.

    const auto deleteUserResponse = coreDelete(userPath);

    EXPECT_EQ(deleteUserResponse.status, 204);
}

// Проверяем Core: Users.

TEST(UserApiTest, RejectsUserWithoutTelegramId)
{
    const auto response = corePost(
        "/users",
        R"({"mail":"test@example.com"})"
    );

    EXPECT_EQ(response.status, 400);
}

TEST(UserApiTest, RejectsUserWithoutMail)
{
    const auto response = corePost(
        "/users",
        R"({"telegram_id":123456})"
    );

    EXPECT_EQ(response.status, 400);
}

TEST(UserApiTest, ListsUsers)
{
    const auto response = coreGet("/users");

    EXPECT_EQ(response.status, 200);
}

TEST(UserApiTest, ReturnsNotFoundForUnknownUser)
{
    const auto response = coreGet("/users/0");

    EXPECT_EQ(response.status, 404);
}

TEST(UserApiTest, RejectsUpdateOfUnknownUser)
{
    const auto response = corePut("/users/0", "{}");

    EXPECT_EQ(response.status, 404);
}

TEST(UserApiTest, ReturnsNotFoundWhenDeletingUnknownUser)
{
    const auto response = coreDelete("/users/0");

    EXPECT_EQ(response.status, 404);
}

TEST(UserApiTest, SupportsUserCrud)
{
    const auto timestamp =
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::system_clock::now().time_since_epoch()
        ).count();

    // 1. Создаём пользователя.

    const std::string telegramId = std::to_string(timestamp);
    const std::string mail =
        "crud-test-" + telegramId + "@example.com";

    const std::string createBody =
        R"({"telegram_id":)" + telegramId +
        R"(,"mail":")" + mail + R"("})";

    const auto createResponse = registerUser(createBody);

    ASSERT_EQ(createResponse.status, 201)
        << createResponse.body;

    const long long userId = extractId(createResponse.body);

    const std::string userPath =
        "/users/" + std::to_string(userId);

    // 2. Получаем пользователя.

    const auto getResponse = coreGet(userPath);

    ASSERT_EQ(getResponse.status, 200)
        << getResponse.body;

    EXPECT_NE(
        getResponse.body.find(mail),
        std::string::npos
    );

    // 3. Изменяем пользователя.

    const std::string updatedMail =
        "updated-" + telegramId + "@example.com";

    const std::string updateBody =
        Json{{"mail", updatedMail}}.dump();

    const auto updateResponse = corePut(
        userPath,
        updateBody
    );

    ASSERT_EQ(updateResponse.status, 200)
        << updateResponse.body;

    // 4. Проверяем изменения.

    const auto updatedGetResponse = coreGet(userPath);

    ASSERT_EQ(updatedGetResponse.status, 200);

    EXPECT_NE(
        updatedGetResponse.body.find(updatedMail),
        std::string::npos
    );

    // 5. Удаляем пользователя.

    const auto deleteResponse = coreDelete(userPath);

    ASSERT_EQ(deleteResponse.status, 204);

    // 6. Проверяем, что пользователя больше нет.

    const auto deletedGetResponse = coreGet(userPath);

    EXPECT_EQ(deletedGetResponse.status, 404);
}

// Проверяем Core: Rules.

TEST(RuleApiTest, RejectsEmptyRule)
{
    const auto response = corePost(
        "/rules",
        "{}"
    );

    EXPECT_EQ(response.status, 400);
}

TEST(RuleApiTest, RejectsRuleWithEmptyField)
{
    const auto response = corePost(
        "/rules",
        R"({"device_id":1,"field":"","operator":"gt","threshold":30,"message":"Too hot"})"
    );

    EXPECT_EQ(response.status, 400);
}

TEST(RuleApiTest, RejectsRuleWithNonNumericThreshold)
{
    const auto response = corePost(
        "/rules",
        R"({"device_id":1,"field":"temperature","operator":"gt","threshold":"hot","message":"Too hot"})"
    );

    EXPECT_EQ(response.status, 400);
}

TEST(RuleApiTest, RejectsUpdateWithNonPositiveRuleId)
{
    const auto response = corePut(
        "/rules/0",
        R"({"device_id":1,"field":"temperature","operator":"gt","threshold":30,"message":"Too hot"})"
    );

    EXPECT_EQ(response.status, 400);
}

// Проверяем Adapter: Telemetry validation.

TEST(AdapterApiTest, RejectsTelemetryWithoutData)
{
    const auto response = adapterPost(R"({"device_id":1})"
    );

    EXPECT_EQ(response.status, 400);
}

TEST(AdapterApiTest, RejectsTelemetryWithStringDeviceId)
{
    const auto response = adapterPost(R"({"device_id":"1","data":{"temperature":22.5}})"
    );

    EXPECT_EQ(response.status, 400);
}

TEST(AdapterApiTest, RejectsTelemetryWhenDataIsNotObject)
{
    const auto response = adapterPost(R"({"device_id":1,"data":[22.5]})"
    );

    EXPECT_EQ(response.status, 400);
}

TEST(AdapterApiTest, ForwardsTelemetryToCore)
{
    const auto timestamp =
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::system_clock::now().time_since_epoch()
        ).count();

    // 1. Создаём пользователя.

    const std::string telegramId = std::to_string(timestamp);

    const std::string userBody =
        R"({"telegram_id":)" + telegramId +
        R"(,"mail":"telemetry-test-)" + telegramId +
        R"(@example.com"})";

    const auto userResponse = registerUser(userBody);

    ASSERT_EQ(userResponse.status, 201)
        << userResponse.body;

    const long long userId = extractId(userResponse.body);

    // 2. Создаём устройство.

    const std::string deviceBody =
        R"({"name":"Telemetry Test Device )" +
        telegramId +
        R"(","user_id":)" +
        std::to_string(userId) +
        R"(})";

    const auto deviceResponse = corePost(
        "/devices",
        deviceBody
    );

    ASSERT_EQ(deviceResponse.status, 201)
        << deviceResponse.body;

    const long long deviceId = extractId(deviceResponse.body);

    // 3. Отправляем телеметрию через Adapter.

    const std::string telemetryBody =
        R"({"device_id":)" +
        std::to_string(deviceId) +
        R"(,"data":{"temperature":22.5}})";

    const auto telemetryResponse = adapterPost(telemetryBody
    );

    EXPECT_GE(telemetryResponse.status, 200);
    EXPECT_LT(telemetryResponse.status, 300)
        << telemetryResponse.body;

    // 4. Удаляем тестовые данные.

    const auto deleteDeviceResponse = coreDelete(
        "/devices/" + std::to_string(deviceId)
    );

    EXPECT_EQ(deleteDeviceResponse.status, 204);

    const auto deleteUserResponse = coreDelete(
        "/users/" + std::to_string(userId)
    );

    EXPECT_EQ(deleteUserResponse.status, 204);
}

// Проверяем Core: Rules validation.

TEST(RuleApiTest, RejectsRuleWithInvalidOperator)
{
    const auto response = corePost(
        "/rules",
        R"({"device_id":1,"field":"temperature","operator":"invalid","threshold":30,"message":"Too hot"})"
    );

    EXPECT_EQ(response.status, 400);
}

TEST(RuleApiTest, RejectsRuleWithoutField)
{
    const auto response = corePost(
        "/rules",
        R"({"device_id":1,"operator":"gt","threshold":30,"message":"Too hot"})"
    );

    EXPECT_EQ(response.status, 400);
}

TEST(RuleApiTest, RejectsRuleWithoutMessage)
{
    const auto response = corePost(
        "/rules",
        R"({"device_id":1,"field":"temperature","operator":"gt","threshold":30})"
    );

    EXPECT_EQ(response.status, 400);
}

TEST(RuleApiTest, RejectsDeltaRuleWithZeroThreshold)
{
    const auto response = corePost(
        "/rules",
        R"({"device_id":1,"field":"temperature","operator":"delta","threshold":0,"message":"Temperature changed"})"
    );

    EXPECT_EQ(response.status, 400);
}

TEST(RuleApiTest, SupportsRuleCrud)
{
    const auto timestamp =
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::system_clock::now().time_since_epoch()
        ).count();

    // 1. Создаём пользователя.

    const std::string telegramId = std::to_string(timestamp);

    const std::string userBody =
        R"({"telegram_id":)" + telegramId +
        R"(,"mail":"rule-test-)" + telegramId +
        R"(@example.com"})";

    const auto userResponse = registerUser(userBody);

    ASSERT_EQ(userResponse.status, 201)
        << userResponse.body;

    const long long userId = extractId(userResponse.body);

    // 2. Создаём устройство.

    const std::string deviceBody =
        R"({"name":"Rule Test Device","user_id":)" +
        std::to_string(userId) +
        R"(})";

    const auto deviceResponse = corePost(
        "/devices",
        deviceBody
    );

    ASSERT_EQ(deviceResponse.status, 201)
        << deviceResponse.body;

    const long long deviceId = extractId(deviceResponse.body);

    // 3. Создаём правило.

    const std::string ruleBody =
        R"({"device_id":)" + std::to_string(deviceId) +
        R"(,"field":"temperature","operator":"gt","threshold":30,"message":"Temperature is too high","enabled":true})";

    const auto createResponse = corePost(
        "/rules",
        ruleBody
    );

    ASSERT_EQ(createResponse.status, 201)
        << createResponse.body;

    const long long ruleId = extractId(createResponse.body);

    // 4. Получаем правила устройства.

    const std::string rulesPath =
        "/devices/" + std::to_string(deviceId) + "/rules";

    const auto getResponse = coreGet(rulesPath);

    ASSERT_EQ(getResponse.status, 200)
        << getResponse.body;

    // 5. Изменяем правило.

    const std::string updatedRuleBody =
        R"({"device_id":)" + std::to_string(deviceId) +
        R"(,"field":"temperature","operator":"gt","threshold":35,"message":"Updated temperature warning","enabled":true})";

    const std::string rulePath =
        "/rules/" + std::to_string(ruleId);

    const auto updateResponse = corePut(
        rulePath,
        updatedRuleBody
    );

    ASSERT_EQ(updateResponse.status, 200)
        << updateResponse.body;

    // 6. Удаляем правило.

    const auto deleteRuleResponse = coreDelete(rulePath);

    ASSERT_EQ(deleteRuleResponse.status, 204);

    // 7. Удаляем устройство.

    const auto deleteDeviceResponse = coreDelete(
        "/devices/" + std::to_string(deviceId)
    );

    EXPECT_EQ(deleteDeviceResponse.status, 204);

    // 8. Удаляем пользователя.

    const auto deleteUserResponse = coreDelete(
        "/users/" + std::to_string(userId)
    );

    EXPECT_EQ(deleteUserResponse.status, 204);
}

// Проверяем Core: Notifications.

TEST(NotificationApiTest, ListsNotificationsForExistingUser)
{
    const auto timestamp =
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::system_clock::now().time_since_epoch()
        ).count();

    // 1. Создаём пользователя.

    const std::string telegramId = std::to_string(timestamp);

    const std::string userBody =
        R"({"telegram_id":)" + telegramId +
        R"(,"mail":"notification-test-)" + telegramId +
        R"(@example.com"})";

    const auto createResponse = registerUser(userBody);

    ASSERT_EQ(createResponse.status, 201)
        << createResponse.body;

    const long long userId = extractId(createResponse.body);

    // 2. Получаем уведомления пользователя.

    const std::string notificationsPath =
        "/users/" + std::to_string(userId) + "/notifications";

    const auto notificationsResponse = coreGet(
        notificationsPath
    );

    EXPECT_EQ(notificationsResponse.status, 200)
        << notificationsResponse.body;

    // 3. Удаляем пользователя.

    const auto deleteResponse = coreDelete(
        "/users/" + std::to_string(userId)
    );

    EXPECT_EQ(deleteResponse.status, 204);
}

// Проверяем полную цепочку: Adapter -> Core -> RuleEngine -> Notifications.

TEST(IntegrationApiTest, TelemetryTriggersRuleNotification)
{
    const auto timestamp =
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::system_clock::now().time_since_epoch()
        ).count();

    // 1. Создаём пользователя.

    const std::string telegramId = std::to_string(timestamp);

    const std::string userBody =
        R"({"telegram_id":)" + telegramId +
        R"(,"mail":"integration-test-)" + telegramId +
        R"(@example.com"})";

    const auto userResponse = registerUser(userBody);

    ASSERT_EQ(userResponse.status, 201)
        << userResponse.body;

    const long long userId = extractId(userResponse.body);

    // 2. Создаём устройство.

    const std::string deviceBody =
        R"({"name":"Integration Device )" + telegramId +
        R"(","user_id":)" + std::to_string(userId) +
        R"(})";

    const auto deviceResponse = corePost(
        "/devices",
        deviceBody
    );

    if (deviceResponse.status != 201)
    {
        ADD_FAILURE() << deviceResponse.body;

        coreDelete("/users/" + std::to_string(userId));
        return;
    }

    const long long deviceId = extractId(deviceResponse.body);

    // 3. Создаём правило: температура > 30.

    const std::string ruleMessage =
        "Integration temperature alert " + telegramId;

    const std::string ruleBody =
        R"({"device_id":)" + std::to_string(deviceId) +
        R"(,"field":"temperature","operator":"gt","threshold":30,"message":")" +
        ruleMessage +
        R"(","enabled":true})";

    const auto ruleResponse = corePost("/rules", ruleBody);

    if (ruleResponse.status != 201)
    {
        ADD_FAILURE() << ruleResponse.body;

        coreDelete("/devices/" + std::to_string(deviceId));
        coreDelete("/users/" + std::to_string(userId));
        return;
    }

    const long long ruleId = extractId(ruleResponse.body);

    // 4. Отправляем температуру через Adapter.

    const std::string telemetryBody =
        R"({"device_id":)" + std::to_string(deviceId) +
        R"(,"data":{"temperature":35}})";

    const auto telemetryResponse = adapterPost(telemetryBody
    );

    EXPECT_GE(telemetryResponse.status, 200);
    EXPECT_LT(telemetryResponse.status, 300)
        << telemetryResponse.body;

    // 5. Ждём появления уведомления.

    const std::string notificationsPath =
        "/users/" + std::to_string(userId) + "/notifications";

    HttpResponse notificationsResponse{};

    const auto deadline =
        std::chrono::steady_clock::now() +
        std::chrono::seconds(5);

    do
    {
        notificationsResponse = coreGet(notificationsPath);

        if (notificationsResponse.status == 200 &&
            notificationsResponse.body.find(ruleMessage) !=
                std::string::npos)
        {
            break;
        }

        std::this_thread::sleep_for(
            std::chrono::milliseconds(100)
        );

    } while (std::chrono::steady_clock::now() < deadline);

    EXPECT_EQ(notificationsResponse.status, 200)
        << notificationsResponse.body;

    EXPECT_NE(
        notificationsResponse.body.find(ruleMessage),
        std::string::npos
    ) << "Notification was not created";

    // Opt-in on the isolated Telegram+Mailpit stack, never on real providers.
    if (setting("IOT_TEST_DELIVERY", "") == "1")
    {
        bool delivered = false;
        const auto deliveryDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(8);
        do {
            const auto response = coreGet(notificationsPath);
            if (response.status == 200) {
                for (const auto &event : Json::parse(response.body)) {
                    if (event.value("rule_id", 0LL) != ruleId) continue;
                    const auto &channels = event.at("deliveries");
                    delivered = channels.size() == 2;
                    for (const auto &channel : channels)
                        delivered = delivered && channel.at("status") == "sent";
                }
            }
            if (delivered) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        } while (std::chrono::steady_clock::now() < deliveryDeadline);
        EXPECT_TRUE(delivered) << "Both persistent channel jobs must reach sent";

        const auto telegram = HttpClient::post(TELEGRAM_URL + "/replies",
            Json{{"chat_id", timestamp}}.dump());
        EXPECT_EQ(telegram.status, 200);
        EXPECT_NE(telegram.body.find(ruleMessage), std::string::npos);
        const auto mailpit = setting("IOT_TEST_MAILPIT_URL", "");
        EXPECT_FALSE(mailpit.empty()) << "Isolated Mailpit API URL is required";
        if (!mailpit.empty()) {
            const auto list = HttpClient::get(mailpit + "/api/v1/messages");
            EXPECT_EQ(list.status, 200);
            std::string messageId;
            const auto recipient = "integration-test-" + telegramId + "@example.com";
            const auto messages = Json::parse(list.body);
            for (const auto &message : messages.at("messages"))
                for (const auto &to : message.at("To"))
                    if (to.at("Address") == recipient) messageId = message.at("ID");
            EXPECT_FALSE(messageId.empty());
            if (!messageId.empty()) {
                const auto message = HttpClient::get(mailpit + "/api/v1/message/" + messageId);
                EXPECT_EQ(message.status, 200);
                EXPECT_NE(Json::parse(message.body).at("Text").get<std::string>().find(ruleMessage),
                          std::string::npos);
            }
        }
    }

    // 6. Удаляем тестовые данные.

    const auto deleteRuleResponse = coreDelete(
        "/rules/" + std::to_string(ruleId)
    );

    EXPECT_EQ(deleteRuleResponse.status, 204);

    const auto deleteDeviceResponse = coreDelete(
        "/devices/" + std::to_string(deviceId)
    );

    EXPECT_EQ(deleteDeviceResponse.status, 204);

    const auto deleteUserResponse = coreDelete(
        "/users/" + std::to_string(userId)
    );

    EXPECT_EQ(deleteUserResponse.status, 204);
}

// Проверяем все операторы RuleEngine.

TEST(IntegrationApiTest, SupportsAllRuleOperators)
{
    const auto timestamp =
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::system_clock::now().time_since_epoch()
        ).count();

    // Описание тестовых правил.

    struct RuleCase
    {
        std::string field;
        std::string operation;
        int threshold;
        bool hasThreshold;
        int initialValue;
        int finalValue;
    };

    const std::vector<RuleCase> rules = {
        {"value_gt", "gt", 15, true, 10, 20},
        {"value_gte", "gte", 20, true, 10, 20},
        {"value_lt", "lt", 15, true, 30, 10},
        {"value_lte", "lte", 20, true, 30, 20},
        {"value_eq", "eq", 20, true, 10, 20},
        {"value_ne", "ne", 20, true, 20, 10},
        {"value_changed", "changed", 0, false, 10, 11},
        {"value_delta", "delta", 5, true, 10, 16}
    };

    // 1. Создаём пользователя.

    const std::string telegramId = std::to_string(timestamp);

    const std::string userBody =
        R"({"telegram_id":)" + telegramId +
        R"(,"mail":"operators-)" + telegramId +
        R"(@example.com"})";

    const auto userResponse = registerUser(userBody);

    ASSERT_EQ(userResponse.status, 201)
        << userResponse.body;

    const long long userId = extractId(userResponse.body);

    // 2. Создаём устройство.

    const std::string deviceBody =
        R"({"name":"Operator Test Device","user_id":)" +
        std::to_string(userId) + R"(})";

    const auto deviceResponse = corePost("/devices", deviceBody);

    ASSERT_EQ(deviceResponse.status, 201)
        << deviceResponse.body;

    const long long deviceId = extractId(deviceResponse.body);

    // 3. Создаём правила.

    std::vector<long long> ruleIds;
    std::vector<std::string> messages;

    for (const auto& rule : rules)
    {
        const std::string message =
            "Operator " + rule.operation + " " +
            std::to_string(timestamp);

        std::string ruleBody =
            R"({"device_id":)" + std::to_string(deviceId) +
            R"(,"field":")" + rule.field +
            R"(","operator":")" + rule.operation + R"(")";

        if (rule.hasThreshold)
        {
            ruleBody +=
                R"(,"threshold":)" +
                std::to_string(rule.threshold);
        }

        ruleBody +=
            R"(,"message":")" + message +
            R"(","enabled":true})";

        const auto response = corePost("/rules", ruleBody);

        ASSERT_EQ(response.status, 201)
            << rule.operation << ": " << response.body;

        ruleIds.push_back(extractId(response.body));
        messages.push_back(message);
    }

    // 4. Формируем телеметрию.

    auto makeData = [&](bool finalValues)
    {
        std::string data = "{";

        for (size_t i = 0; i < rules.size(); ++i)
        {
            if (i != 0)
                data += ",";

            const int value = finalValues
                ? rules[i].finalValue
                : rules[i].initialValue;

            data += "\"" + rules[i].field +
                    "\":" + std::to_string(value);
        }

        data += "}";

        return data;
    };

    // 5. Отправляем начальные значения через Adapter.

    const std::string firstTelemetry =
        R"({"device_id":)" + std::to_string(deviceId) +
        R"(,"data":)" + makeData(false) + "}";

    const auto firstResponse = adapterPost(firstTelemetry
    );

    ASSERT_GE(firstResponse.status, 200);
    ASSERT_LT(firstResponse.status, 300)
        << firstResponse.body;

    // Даём RuleEngine обработать первое измерение.

    std::this_thread::sleep_for(
        std::chrono::milliseconds(500)
    );

    const std::string notificationsPath =
        "/users/" + std::to_string(userId) + "/notifications";

    const auto initialNotifications = coreGet(notificationsPath);

    ASSERT_EQ(initialNotifications.status, 200);

    // На первом измерении ни одно правило не должно сработать.

    for (const auto& message : messages)
    {
        EXPECT_EQ(
            initialNotifications.body.find(message),
            std::string::npos
        ) << "Unexpected notification: " << message;
    }

    // 6. Отправляем новые значения.

    const std::string secondTelemetry =
        R"({"device_id":)" + std::to_string(deviceId) +
        R"(,"data":)" + makeData(true) + "}";

    const auto secondResponse = adapterPost(secondTelemetry
    );

    ASSERT_GE(secondResponse.status, 200);
    ASSERT_LT(secondResponse.status, 300)
        << secondResponse.body;

    // 7. Ожидаем срабатывания всех правил.

    const auto deadline =
        std::chrono::steady_clock::now() +
        std::chrono::seconds(8);

    HttpResponse notificationsResponse{};
    bool allFound = false;

    do
    {
        notificationsResponse = coreGet(notificationsPath);

        if (notificationsResponse.status == 200)
        {
            allFound = true;

            for (const auto& message : messages)
            {
                if (notificationsResponse.body.find(message) ==
                    std::string::npos)
                {
                    allFound = false;
                    break;
                }
            }
        }

        if (allFound)
            break;

        std::this_thread::sleep_for(
            std::chrono::milliseconds(100)
        );

    } while (std::chrono::steady_clock::now() < deadline);

    ASSERT_EQ(notificationsResponse.status, 200);

    for (const auto& message : messages)
    {
        EXPECT_NE(
            notificationsResponse.body.find(message),
            std::string::npos
        ) << "Notification not found: " << message;
    }

    // 8. Удаляем правила.

    for (const auto ruleId : ruleIds)
    {
        const auto response = coreDelete(
            "/rules/" + std::to_string(ruleId)
        );

        EXPECT_EQ(response.status, 204);
    }

    // 9. Удаляем устройство и пользователя.

    EXPECT_EQ(
        coreDelete("/devices/" + std::to_string(deviceId)).status,
        204
    );

    EXPECT_EQ(
        coreDelete("/users/" + std::to_string(userId)).status,
        204
    );
}

TEST(IntegrationApiTest, DoesNotNotifyForUnmatchedOrDisabledRules)
{
    const auto timestamp =
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::system_clock::now().time_since_epoch()
        ).count();

    // 1. Создаём пользователя.

    const std::string telegramId = std::to_string(timestamp);

    const std::string userBody =
        R"({"telegram_id":)" + telegramId +
        R"(,"mail":"negative-rule-)" + telegramId +
        R"(@example.com"})";

    const auto userResponse = registerUser(userBody);

    ASSERT_EQ(userResponse.status, 201);

    const long long userId = extractId(userResponse.body);

    // 2. Создаём устройство.

    const std::string deviceBody =
        R"({"name":"Negative Rule Test","user_id":)" +
        std::to_string(userId) + R"(})";

    const auto deviceResponse = corePost("/devices", deviceBody);

    ASSERT_EQ(deviceResponse.status, 201);

    const long long deviceId = extractId(deviceResponse.body);

    // 3. Создаём правило, условие которого не выполнится.

    const std::string unmatchedMessage =
        "Unmatched rule " + std::to_string(timestamp);

    const std::string unmatchedRule =
        R"({"device_id":)" + std::to_string(deviceId) +
        R"(,"field":"temperature","operator":"gt","threshold":30,"message":")" +
        unmatchedMessage + R"(","enabled":true})";

    const auto unmatchedResponse = corePost(
        "/rules",
        unmatchedRule
    );

    ASSERT_EQ(unmatchedResponse.status, 201);

    const long long unmatchedRuleId =
        extractId(unmatchedResponse.body);

    // 4. Создаём правило, которое отключено.

    const std::string disabledMessage =
        "Disabled rule " + std::to_string(timestamp);

    const std::string disabledRule =
        R"({"device_id":)" + std::to_string(deviceId) +
        R"(,"field":"humidity","operator":"gt","threshold":30,"message":")" +
        disabledMessage + R"(","enabled":false})";

    const auto disabledResponse = corePost(
        "/rules",
        disabledRule
    );

    ASSERT_EQ(disabledResponse.status, 201);

    const long long disabledRuleId =
        extractId(disabledResponse.body);

    // 5. Отправляем телеметрию.

    const std::string telemetryBody =
        R"({"device_id":)" + std::to_string(deviceId) +
        R"(,"data":{"temperature":25,"humidity":50}})";

    const auto telemetryResponse = adapterPost(telemetryBody
    );

    ASSERT_GE(telemetryResponse.status, 200);
    ASSERT_LT(telemetryResponse.status, 300);

    // 6. Проверяем, что уведомления не появились.

    const std::string notificationsPath =
        "/users/" + std::to_string(userId) + "/notifications";

    const auto deadline =
        std::chrono::steady_clock::now() +
        std::chrono::seconds(2);

    HttpResponse notificationsResponse{};

    do
    {
        notificationsResponse = coreGet(notificationsPath);

        ASSERT_EQ(notificationsResponse.status, 200);

        EXPECT_EQ(
            notificationsResponse.body.find(unmatchedMessage),
            std::string::npos
        );

        EXPECT_EQ(
            notificationsResponse.body.find(disabledMessage),
            std::string::npos
        );

        std::this_thread::sleep_for(
            std::chrono::milliseconds(100)
        );

    } while (std::chrono::steady_clock::now() < deadline);

    // 7. Удаляем тестовые данные.

    EXPECT_EQ(
        coreDelete("/rules/" + std::to_string(unmatchedRuleId)).status,
        204
    );

    EXPECT_EQ(
        coreDelete("/rules/" + std::to_string(disabledRuleId)).status,
        204
    );

    EXPECT_EQ(
        coreDelete("/devices/" + std::to_string(deviceId)).status,
        204
    );

    EXPECT_EQ(
        coreDelete("/users/" + std::to_string(userId)).status,
        204
    );
}

// Проверяем Core: Encrypted Telemetry.

TEST(TelemetryApiTest, RejectsEncryptedTelemetryWithoutPayload)
{
    const auto response = corePost(
        "/telemetry/encrypted",
        "{}"
    );

    EXPECT_EQ(response.status, 400);
}

TEST(TelemetryApiTest, RejectsEncryptedTelemetryWithNonStringPayload)
{
    const auto response = corePost(
        "/telemetry/encrypted",
        R"({"payload":12345})"
    );

    EXPECT_EQ(response.status, 400);
}

TEST(TelemetryApiTest, RejectsEmptyEncryptedPayload)
{
    const auto response = corePost(
        "/telemetry/encrypted",
        R"({"payload":""})"
    );

    EXPECT_EQ(response.status, 400);
}

TEST(TelemetryApiTest, RejectsMalformedEncryptedPayload)
{
    const auto response = corePost(
        "/telemetry/encrypted",
        R"({"payload":"not-a-valid-encrypted-payload"})"
    );

    EXPECT_EQ(response.status, 400);
}

// Проверяем целостность AES-GCM.

TEST(TelemetryApiTest, RejectsTamperedEncryptedPayload)
{
    const std::string plaintext =
        R"({"device_id":1,"data":{"temperature":22.5}})";

    // Создаём корректный зашифрованный пакет.

    std::string encrypted = encryptForCore(plaintext);

    ASSERT_FALSE(encrypted.empty());

    // Изменяем первый символ Base64.

    encrypted[0] = encrypted[0] == 'A' ? 'B' : 'A';

    const std::string body =
        R"({"payload":")" + encrypted + R"("})";

    const auto response = corePost(
        "/telemetry/encrypted",
        body
    );

    EXPECT_EQ(response.status, 400);
}

TEST(TelemetryApiTest, RejectsEncryptedPayloadWithInvalidJson)
{
    // Строка успешно зашифрована, но не является JSON.

    const std::string encrypted =
        encryptForCore("this is not json");

    const std::string body =
        R"({"payload":")" + encrypted + R"("})";

    const auto response = corePost(
        "/telemetry/encrypted",
        body
    );

    EXPECT_EQ(response.status, 400);
}

TEST(TelemetryApiTest, SavesDecryptedTelemetryToPostgreSQL)
{
    const auto timestamp =
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::system_clock::now().time_since_epoch()
        ).count();

    // 1. Создаём пользователя.

    const std::string telegramId = std::to_string(timestamp);

    const std::string userBody =
        R"({"telegram_id":)" + telegramId +
        R"(,"mail":"encrypted-test-)" + telegramId +
        R"(@example.com"})";

    const auto userResponse = registerUser(userBody);

    ASSERT_EQ(userResponse.status, 201)
        << userResponse.body;

    const long long userId = extractId(userResponse.body);

    // 2. Создаём устройство.

    const std::string deviceBody =
        R"({"name":"Encrypted Test Device","user_id":)" +
        std::to_string(userId) +
        R"(})";

    const auto deviceResponse = corePost(
        "/devices",
        deviceBody
    );

    if (deviceResponse.status != 201)
    {
        ADD_FAILURE() << deviceResponse.body;
        coreDelete("/users/" + std::to_string(userId));
        return;
    }

    const long long deviceId = extractId(deviceResponse.body);

    // 3. Формируем исходную телеметрию.

    const std::string plaintext =
        R"({"device_id":)" + std::to_string(deviceId) +
        R"(,"data":{"temperature":22.5,"humidity":60}})";

    // 4. Шифруем её.

    const std::string encrypted = encryptForCore(plaintext);

    const std::string encryptedBody =
        R"({"payload":")" + encrypted + R"("})";

    // 5. Отправляем непосредственно в Core.

    const auto telemetryResponse = corePost(
        "/telemetry/encrypted",
        encryptedBody
    );

    ASSERT_EQ(telemetryResponse.status, 201)
        << telemetryResponse.body;

    // 6. Проверяем данные, возвращённые после записи в БД.

    EXPECT_NE(
        telemetryResponse.body.find(
            "\"device_id\":" + std::to_string(deviceId)
        ),
        std::string::npos
    );

    EXPECT_NE(
        telemetryResponse.body.find("\"temperature\":22.5"),
        std::string::npos
    );

    EXPECT_NE(
        telemetryResponse.body.find("\"humidity\":60"),
        std::string::npos
    );

    // 7. Удаляем тестовые данные.

    EXPECT_EQ(
        coreDelete("/devices/" + std::to_string(deviceId)).status,
        204
    );

    EXPECT_EQ(
        coreDelete("/users/" + std::to_string(userId)).status,
        204
    );
}

TEST(TelemetryApiTest, RejectsEncryptedTelemetryWithoutDeviceId)
{
    const std::string plaintext =
        R"({"data":{"temperature":22.5}})";

    const std::string body =
        R"({"payload":")" + encryptForCore(plaintext) + R"("})";

    const auto response = corePost(
        "/telemetry/encrypted",
        body
    );

    EXPECT_EQ(response.status, 400);
}

TEST(TelemetryApiTest, RejectsReplayAcrossPrefixesWithoutDuplicatingMeasurement)
{
    ensureSession();
    const auto created = corePost("/devices", R"({"name":"replay-sensor","notifications_enabled":false})");
    ASSERT_EQ(created.status, 201) << created.body;
    const auto device = Json::parse(created.body);
    const auto id = device.at("id").get<long long>();
    struct Cleanup
    {
        long long id;
        ~Cleanup() { try { coreDelete("/devices/" + std::to_string(id)); } catch (...) {} }
    } cleanup{id};
    const auto plaintext = Json{{"device_id", id}, {"user_id", 9223372036854775807LL},
                                {"data", {{"temperature", 22.5}}}}.dump();
    int accepted = 0;
    for (const std::string firstPath : {"/telemetry/encrypted", "/api/v1/telemetry"})
    {
        // A fresh nonce permits another measurement, even for identical plaintext.
        const auto body = Json{{"payload", encryptForCore(plaintext)}}.dump();
        const auto saved = rawCore("POST", firstPath, body);
        ASSERT_EQ(saved.status, 201) << saved.body;
        ++accepted;
        EXPECT_EQ(Json::parse(saved.body).at("user_id"), device.at("user_id"));
        for (const std::string replayPath : {"/telemetry/encrypted", "/api/v1/telemetry"})
        {
            const auto replay = rawCore("POST", replayPath, body);
            EXPECT_EQ(replay.status, 409) << replayPath << ": " << replay.body;
        }
        for (const std::string prefix : {"", "/api/v1"})
        {
            const auto listed = coreGet(prefix + "/devices/" + std::to_string(id) + "/telemetry");
            ASSERT_EQ(listed.status, 200) << listed.body;
            EXPECT_EQ(Json::parse(listed.body).size(), accepted);
        }
    }
}

TEST(TelemetryApiTest, RejectsEncryptedTelemetryWithStringDeviceId)
{
    const std::string plaintext =
        R"({"device_id":"1","data":{"temperature":22.5}})";

    const std::string body =
        R"({"payload":")" + encryptForCore(plaintext) + R"("})";

    const auto response = corePost(
        "/telemetry/encrypted",
        body
    );

    EXPECT_EQ(response.status, 400);
}

TEST(TelemetryApiTest, RejectsEncryptedTelemetryWithArrayData)
{
    const std::string plaintext =
        R"({"device_id":1,"data":[22.5]})";

    const std::string body =
        R"({"payload":")" + encryptForCore(plaintext) + R"("})";

    const auto response = corePost(
        "/telemetry/encrypted",
        body
    );

    EXPECT_EQ(response.status, 400);
}

TEST(TelemetryApiTest, RejectsTelemetryForUnknownDevice)
{
    const std::string plaintext =
        R"({"device_id":9223372036854775807,"data":{"temperature":22.5}})";

    const std::string body =
        R"({"payload":")" + encryptForCore(plaintext) + R"("})";

    for (const std::string path : {"/telemetry/encrypted", "/api/v1/telemetry"})
        for (int retry = 0; retry < 2; ++retry)
            EXPECT_EQ(rawCore("POST", path, body).status, 404);
}
void cleanupTestUsers()
{
    for (const auto &user : testUsers)
    {
        const auto devices = rawCore("GET", "/devices", "", user.token);
        if (devices.status != 200) continue;
        for (const auto &device : Json::parse(devices.body))
        {
            const auto id = device.at("id").get<long long>();
            const auto rules = rawCore("GET", "/devices/" + std::to_string(id) + "/rules", "", user.token);
            if (rules.status == 200)
                for (const auto &rule : Json::parse(rules.body))
                    rawCore("DELETE", "/rules/" + std::to_string(rule.at("id").get<long long>()), "", user.token);
            rawCore("DELETE", "/devices/" + std::to_string(id), "", user.token);
        }
        rawCore("DELETE", "/users/" + std::to_string(user.id), "", user.token);
    }
}

TEST(VersionedApiTest, RequiresSessionAndReturnsStructuredErrors)
{
    const auto response = rawCore("GET", "/api/v1/devices");
    ASSERT_EQ(response.status, 401);
    const auto error = Json::parse(response.body).at("error");
    EXPECT_EQ(error.at("code"), "UNAUTHORIZED");
    EXPECT_EQ(error.at("status"), 401);
    EXPECT_TRUE(error.at("message").is_string());
}

TEST(VersionedApiTest, PaginatesDevicesWithoutLosingTelemetry)
{
    ensureSession();
    std::vector<long long> ids;
    for (int i = 0; i < 3; ++i)
    {
        const auto created = corePost("/api/v1/devices", Json{{"name", "pagination-" + std::to_string(i)}}.dump());
        ASSERT_EQ(created.status, 201) << created.body;
        ids.push_back(Json::parse(created.body).at("id"));
    }
    const auto sent = adapterPost(Json{{"device_id", ids[1]}, {"data", {{"temperature", 23.5}}}}.dump());
    ASSERT_EQ(sent.status, 201) << sent.body;
    const auto first = coreGet("/api/v1/devices?page=1&limit=1");
    const auto second = coreGet("/api/v1/devices?page=2&limit=1");
    ASSERT_EQ(first.status, 200) << first.body;
    ASSERT_EQ(second.status, 200) << second.body;
    const auto a = Json::parse(first.body), b = Json::parse(second.body);
    EXPECT_EQ(a.at("meta").at("page"), 1);
    EXPECT_EQ(b.at("meta").at("limit"), 1);
    ASSERT_EQ(a.at("data").size(), 1);
    ASSERT_EQ(b.at("data").size(), 1);
    EXPECT_EQ(a.at("data")[0].at("id"), ids[0]);
    EXPECT_EQ(b.at("data")[0].at("id"), ids[1]);
    ASSERT_FALSE(b.at("data")[0].at("telemetry").empty());
    EXPECT_EQ(b.at("data")[0].at("telemetry")[0].at("data").at("temperature"), 23.5);
    for (auto id : ids) EXPECT_EQ(coreDelete("/api/v1/devices/" + std::to_string(id)).status, 204);
}

TEST(VersionedApiTest, ValidatesPaginationWithoutServerErrors)
{
    for (const auto &query : {"page=0", "page=-1", "page=x", "page=2147483648", "page=2147483647&limit=100",
                              "limit=0", "limit=101", "limit=", "limit=-1", "limit=2x"})
    {
        const auto response = coreGet(std::string("/api/v1/devices?") + query);
        EXPECT_EQ(response.status, 400) << query << ": " << response.body;
        if (response.status == 400)
        {
            EXPECT_EQ(Json::parse(response.body).at("error").at("code"), "VALIDATION_ERROR");
        }
    }
}

TEST(VersionedApiTest, KeepsLegacyListsAndPaginatesCurrentUser)
{
    EXPECT_TRUE(Json::parse(coreGet("/users").body).is_array());
    const auto users = coreGet("/api/v1/users");
    ASSERT_EQ(users.status, 200) << users.body;
    EXPECT_EQ(Json::parse(users.body).at("data").size(), 1);
    EXPECT_TRUE(Json::parse(coreGet("/api/v1/users?page=2&limit=1").body).at("data").empty());
}

TEST(VersionedApiTest, DoesNotTrustUserIdFromQueryOrBody)
{
    ensureSession();
    const auto ownerToken = activeToken;
    const auto created = corePost("/api/v1/devices", R"({"name":"private-device"})");
    ASSERT_EQ(created.status, 201) << created.body;
    const auto device = Json::parse(created.body);
    const auto stamp = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const auto other = registerUser(Json{{"mail", "other-api-" + std::to_string(stamp) + "@example.com"},
                                         {"telegram_id", stamp}}.dump());
    ASSERT_EQ(other.status, 201) << other.body;
    const auto list = coreGet("/api/v1/devices?user_id=" + std::to_string(device.at("user_id").get<long long>()));
    ASSERT_EQ(list.status, 200) << list.body;
    EXPECT_TRUE(Json::parse(list.body).at("data").empty());
    EXPECT_EQ(coreGet("/api/v1/devices/" + std::to_string(device.at("id").get<long long>())).status, 404);
    const auto spoofed = corePost("/api/v1/devices", Json{{"name", "spoofed"}, {"user_id", device.at("user_id")}}.dump());
    ASSERT_EQ(spoofed.status, 201) << spoofed.body;
    EXPECT_EQ(Json::parse(spoofed.body).at("user_id"), Json::parse(other.body).at("id"));
    activeToken = ownerToken;
    EXPECT_EQ(coreDelete("/api/v1/devices/" + std::to_string(device.at("id").get<long long>())).status, 204);
}

TEST(DeviceConfigurationTest, PersistsSchemaAndKeepsItOnLegacyUpdates)
{
    ensureSession();
    const Json fields = Json::array({{{"name", "temperature"}, {"type", "number"}, {"unit", "C"}, {"required", true}},
                                     {{"name", "active"}, {"type", "boolean"}, {"required", false}}});
    const auto created = corePost("/api/v1/devices", Json{{"name", "configured-sensor"}, {"api_protocol", "https-encrypted"}, {"telemetry_fields", fields}}.dump());
    ASSERT_EQ(created.status, 201) << created.body;
    const auto device = Json::parse(created.body);
    const auto path = "/api/v1/devices/" + std::to_string(device.at("id").get<long long>());
    EXPECT_EQ(device.at("api_protocol"), "https-encrypted");
    EXPECT_EQ(device.at("telemetry_fields"), fields);
    const auto updated = corePut(path, R"({"name":"renamed-sensor","notifications_enabled":false})");
    ASSERT_EQ(updated.status, 200) << updated.body;
    EXPECT_EQ(Json::parse(updated.body).at("telemetry_fields"), fields);
    EXPECT_EQ(Json::parse(updated.body).at("api_protocol"), "https-encrypted");
    const auto fetched = coreGet(path);
    ASSERT_EQ(fetched.status, 200) << fetched.body;
    EXPECT_EQ(Json::parse(fetched.body).at("telemetry_fields"), fields);
    const auto reconfigured = corePut(path, R"({"name":"renamed-sensor","api_protocol":"http-json","telemetry_fields":[]})");
    ASSERT_EQ(reconfigured.status, 200) << reconfigured.body;
    EXPECT_TRUE(Json::parse(reconfigured.body).at("telemetry_fields").empty());
    EXPECT_EQ(Json::parse(reconfigured.body).at("api_protocol"), "http-json");
    EXPECT_EQ(coreDelete(path).status, 204);
}

TEST(DeviceConfigurationTest, RejectsInvalidAndDuplicateFieldDefinitions)
{
    for (const auto &body : {
        R"({"name":"bad","api_protocol":"mqtt"})",
        R"({"name":"bad","telemetry_fields":{}})",
        R"({"name":"bad","telemetry_fields":[{"name":"temp","type":"unknown"}]})",
        R"({"name":"bad","telemetry_fields":[{"name":"temp","type":"number"},{"name":"temp","type":"string"}]})",
        R"({"name":"bad","telemetry_fields":[{"name":"bad-name","type":"number"}]})",
        R"({"name":"bad","telemetry_fields":[{"name":"temp","type":"number","required":"yes"}]})"
    }) EXPECT_EQ(corePost("/api/v1/devices", body).status, 400) << body;
}

TEST(DeviceConfigurationTest, ValidatesIncomingTelemetryAndSupportsRules)
{
    const Json fields = Json::array({{{"name", "temperature"}, {"type", "number"}},
                                     {{"name", "active"}, {"type", "boolean"}, {"required", false}}});
    const auto created = corePost("/devices", Json{{"name", "schema-sensor"}, {"telemetry_fields", fields}}.dump());
    ASSERT_EQ(created.status, 201) << created.body;
    const auto id = Json::parse(created.body).at("id").get<long long>();
    const auto path = "/devices/" + std::to_string(id);
    for (const auto &data : {Json{{"temperature", "hot"}}, Json{{"active", true}}, Json{{"temperature", 20}, {"other", 1}}, Json{{"temperature", 20}, {"active", 1}}})
    {
        const auto response = adapterPost(Json{{"device_id", id}, {"data", data}}.dump());
        EXPECT_EQ(response.status, 400) << response.body;
    }
    EXPECT_TRUE(Json::parse(coreGet(path).body).at("telemetry").empty());
    const auto rule = corePost("/rules", Json{{"device_id", id}, {"field", "temperature"}, {"operator", "gt"}, {"threshold", 30}, {"message", "schema trigger"}}.dump());
    ASSERT_EQ(rule.status, 201) << rule.body;
    for (const int temperature : {20, 35})
    {
        const auto saved = adapterPost(Json{{"device_id", id}, {"data", {{"temperature", temperature}}}}.dump());
        ASSERT_EQ(saved.status, 201) << saved.body;
        EXPECT_EQ(Json::parse(saved.body).at("notifications_created"), temperature == 35 ? 1 : 0);
    }
    EXPECT_EQ(coreDelete("/rules/" + std::to_string(Json::parse(rule.body).at("id").get<long long>())).status, 204);
    EXPECT_EQ(coreDelete(path).status, 204);
}

TEST(RequestLimitsApiTest, RejectsOversizedRequests)
{
    const auto adapter = adapterPost(Json{{"device_id", 0}, {"data", {{"padding", std::string(1024 * 1024, 'x')}}}}.dump());
    EXPECT_EQ(adapter.status, 413);
    const auto encrypted = Json{{"payload", std::string(2 * 1024 * 1024, 'A')}}.dump();
    for (const auto *path : {"/telemetry/encrypted", "/api/v1/telemetry"})
        EXPECT_EQ(rawCore("POST", path, encrypted).status, 413) << path;
}

TEST(RequestLimitsApiTest, ForwardsNearLimitMeasurementThroughTls)
{
    const auto stamp = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    const auto user = registerUser(Json{{"mail", "body-limit-" + std::to_string(stamp) + "@example.com"},
                                        {"telegram_id", stamp}}.dump());
    ASSERT_EQ(user.status, 201) << user.body;
    const auto userId = extractId(user.body);
    const auto device = corePost("/api/v1/devices", R"({"name":"body-limit-sensor"})");
    ASSERT_EQ(device.status, 201) << device.body;
    const auto deviceId = extractId(device.body);
    const auto body = Json{{"device_id", deviceId},
        {"data", {{"temperature", 23.5}, {"padding", std::string(1024 * 1024 - 4096, 'x')}}}}.dump();
    ASSERT_LT(body.size(), 1024u * 1024u);
    const auto response = adapterPost(body);
    EXPECT_EQ(response.status, 201);  // Do not dump the 1 MiB body on failure.
    EXPECT_EQ(coreDelete("/devices/" + std::to_string(deviceId)).status, 204);
    EXPECT_EQ(coreDelete("/users/" + std::to_string(userId)).status, 204);
}
