#include <drogon/drogon.h>
#include <curl/curl.h>
#include "notifications/TelegramNotifier.h"
#include "notifications/EmailNotifier.h"
#include "services/NotificationService.h"
#include "services/RuleEvaluationService.h"
#include "services/telemetry_watchdog.h"
#include "crypto/decoder.h"
#include "services/auth.h"
#include "repositories/user_repository.h"
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string_view>

#include "routes/user_routes.h"
#include "routes/device_routes.h"
#include "routes/rule_routes.h"

int main(int argc, char **argv)
{
    if (!auth::init())
    {
        std::cerr << "Cannot initialize password hashing. Set IOT_PASSWORD_PEPPER_HEX to 64 hex characters.\n";
        return 1;
    }
    if (argc == 2 && std::string_view(argv[1]) == "--hash-password")
    {
        std::string password;
        if (!std::getline(std::cin, password) || !auth::validNewPassword(Json::Value(password)))
        {
            std::cerr << "Password must contain at least 15 characters\n";
            return 1;
        }
        const auto hash = auth::hashPassword(password);
        if (hash.empty())
            return 1;
        std::cout << hash << '\n';
        return 0;
    }
    curl_global_init(CURL_GLOBAL_DEFAULT);
    auto env = [](const char *key, const char *fallback = "") -> std::string {
        const auto value = std::getenv(key);
        return value ? value : fallback;
    };
    [[maybe_unused]] const Decoder keyValidator{env("TRAFFIC_KEY_HEX")};
    std::vector<std::unique_ptr<INotifier>> notifiers;
    TelegramNotifier *telegram = nullptr;
    if (auto token = env("IOT_TELEGRAM_BOT_TOKEN"); !token.empty()) {
        auto notifier = std::make_unique<TelegramNotifier>(
            std::move(token), env("IOT_TELEGRAM_API_URL", "https://api.telegram.org"));
        telegram = notifier.get();
        notifiers.push_back(std::move(notifier));
    }
    if (auto url = env("IOT_SMTP_URL"); !url.empty())
        notifiers.push_back(std::make_unique<EmailNotifier>(SmtpConfig{
            url, env("IOT_SMTP_USER"), env("IOT_SMTP_PASSWORD"), env("IOT_SMTP_FROM", "iot@example.com")}));
    // Один сервис с обоими каналами — без дублирования бота из исходного main.cc.
    auto notifications = std::make_shared<NotificationService>(std::move(notifiers));
    auto evaluations = std::make_shared<RuleEvaluationService>(notifications);
    const auto configFile = env("IOT_CONFIG_FILE", "config.json");
    const auto coreDbPassword = std::getenv("IOT_CORE_DB_PASSWORD");
    const auto rulesDbPassword = std::getenv("IOT_RULES_DB_PASSWORD");
    if (coreDbPassword || rulesDbPassword)
    {
        std::ifstream input(configFile);
        Json::Value config;
        Json::CharReaderBuilder reader;
        if (!input || !Json::parseFromStream(reader, input, &config, nullptr) ||
            !config.isObject() || !config["db_clients"].isArray())
        {
            std::cerr << "Cannot load database clients from IOT_CONFIG_FILE\n";
            return 1;
        }
        for (auto &client : config["db_clients"])
        {
            const auto name = client["name"].asString();
            if (name == "postgres" && coreDbPassword)
                client["passwd"] = coreDbPassword;
            if (name == "rules" && rulesDbPassword)
                client["passwd"] = rulesDbPassword;
        }
        drogon::app().loadConfigJson(std::move(config));
    }
    else
    {
        drogon::app().loadConfigFile(configFile);
    }
    drogon::app().registerBeginningAdvice([notifications, evaluations] {
        evaluations->start(drogon::app().getDbClient("postgres"), drogon::app().getDbClient("rules"));
        notifications->startPersistentDelivery(drogon::app().getDbClient("rules"),
                                                drogon::app().getDbClient("postgres"));
        auto checkSilence = [notifications, mainDb = drogon::app().getDbClient("postgres"),
                             rulesDb = drogon::app().getDbClient("rules")] {
            checkTelemetrySilence(mainDb, rulesDb, notifications);
        };
        checkSilence();
        drogon::app().getLoop()->runEvery(30.0, std::move(checkSilence));
    });
    if (telegram)
        drogon::app().registerBeginningAdvice([telegram] {
            telegram->start(std::make_shared<UserRepository>(drogon::app().getDbClient("postgres")));
        });
    registerUserRoutes([telegram] { return telegram ? telegram->username() : std::string{}; });
    registerDeviceRoutes(evaluations);
    registerRuleRoutes();
    registerUserRoutes([telegram] { return telegram ? telegram->username() : std::string{}; }, "/api/v1");
    registerDeviceRoutes(evaluations, "/api/v1");
    registerRuleRoutes("/api/v1");
    drogon::app().registerHandler("/health", [](const drogon::HttpRequestPtr &,
        std::function<void(const drogon::HttpResponsePtr &)> &&done) {
        Json::Value status;
        status["status"] = "ok";
        done(drogon::HttpResponse::newHttpJsonResponse(status));
    }, {drogon::Get});
    drogon::app().run();
    evaluations->stop();
    notifications->stop();
    if (telegram)
        telegram->stop();
}
