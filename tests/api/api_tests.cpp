#include <gtest/gtest.h>
#include <chrono>
#include <regex>
#include <string>
#include <thread>
#include <vector>
#include <cstdlib>
#include <stdexcept>
#include "http_client.h"
#include "encoder.h"

namespace
{
std::string testSetting(const char *name, const char *fallback)
{
    const char *value = std::getenv(name);
    return value ? value : fallback;
}

const std::string ADAPTER_URL =
    testSetting("IOT_TEST_ADAPTER_URL", "http://127.0.0.1:8081");

const std::string CORE_URL =
    testSetting("IOT_TEST_CORE_URL", "https://core-tls:8443");

const std::string CA_FILE =
    testSetting("IOT_TEST_CA_FILE", "certs/ca.crt");

const std::string CORE_RESOLVE =
    testSetting("IOT_TEST_CORE_RESOLVE", "core-tls:8443:127.0.0.1");

HttpResponse corePost(
    const std::string& path,
    const std::string& body
)
{
    return HttpClient::post(
        CORE_URL + path,
        body,
        CA_FILE,
        CORE_RESOLVE
    );
}

std::string encryptForCore(const std::string& plaintext)
{
    const char* key = std::getenv("TRAFFIC_KEY_HEX");

    if (key == nullptr)
        throw std::runtime_error(
            "TRAFFIC_KEY_HEX environment variable is missing"
        );

    const Encoder encoder(key);

    return encoder.encrypt(plaintext);
}
HttpResponse coreGet(const std::string& path)
{
    return HttpClient::get(
        CORE_URL + path,
        CA_FILE,
        CORE_RESOLVE
    );
}

HttpResponse corePut(
    const std::string& path,
    const std::string& body
)
{
    return HttpClient::put(
        CORE_URL + path,
        body,
        CA_FILE,
        CORE_RESOLVE
    );
}

HttpResponse coreDelete(const std::string& path)
{
    return HttpClient::del(
        CORE_URL + path,
        CA_FILE,
        CORE_RESOLVE
    );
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

// Проверяем Adapter.

TEST(TelemetryQueryApiTest, RejectsMalformedPaginationAndDates)
{
    for (const auto *query : {"limit=10abc", "limit=0", "limit=501", "offset=-1",
                              "offset=100001", "from=2023-02-29T00:00:00Z",
                              "from=2024-02-01T00:00:00Z&to=2024-01-01T00:00:00Z"})
    {
        const auto response = coreGet(std::string("/devices/0/telemetry?") + query);
        EXPECT_EQ(response.status, 400) << query << ": " << response.body;
    }
}

TEST(TelemetryQueryApiTest, ReturnsNotFoundForMissingDevice)
{
    EXPECT_EQ(coreGet("/devices/0/telemetry").status, 404);
    EXPECT_EQ(coreGet("/devices/0/telemetry/temperature").status, 404);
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
                if (device) coreDelete("/devices/" + std::to_string(device));
                if (user) coreDelete("/users/" + std::to_string(user));
            }
            catch (...) {}  // Cleanup must not terminate a failed test.
        }
    } cleanup;
    const auto user = corePost("/users", "{\"mail\":\"query-" + std::to_string(stamp) +
        "@example.com\",\"telegram_id\":" + std::to_string(stamp) + "}");
    ASSERT_EQ(user.status, 201) << user.body;
    cleanup.user = extractId(user.body);
    const auto device = corePost("/devices", "{\"name\":\"query-test\",\"user_id\":" +
        std::to_string(cleanup.user) + "}");
    ASSERT_EQ(device.status, 201) << device.body;
    cleanup.device = extractId(device.body);
    const auto deviceId = std::to_string(cleanup.device);
    std::vector<long long> ids;
    for (int value : {20, 25})
    {
        const auto encrypted = encryptForCore("{\"device_id\":" + deviceId +
            ",\"data\":{\"temperature\":" + std::to_string(value) + ",\"humidity\":48.2}}");
        const auto saved = corePost("/telemetry/encrypted", "{\"payload\":\"" + encrypted + "\"}");
        ASSERT_EQ(saved.status, 201) << saved.body;
        ids.push_back(extractId(saved.body));
    }
    const auto path = "/devices/" + deviceId + "/telemetry";
    const auto latest = coreGet(path + "?limit=1&offset=0");
    ASSERT_EQ(latest.status, 200) << latest.body;
    EXPECT_EQ(extractId(latest.body), ids[1]);
    const auto older = coreGet(path + "?limit=1&offset=1&from=2000-01-01T00:00:00Z&to=9999-01-01T00:00:00Z");
    ASSERT_EQ(older.status, 200) << older.body;
    EXPECT_EQ(extractId(older.body), ids[0]);
    EXPECT_NE(older.body.find("48.2"), std::string::npos);
    EXPECT_EQ(coreGet(path + "?offset=2").body, "[]");
    const auto outside = coreGet(path + "?to=2000-01-01T00:00:00Z");
    EXPECT_EQ(outside.status, 200);
    EXPECT_EQ(outside.body, "[]");
}

TEST(AdapterApiTest, RejectsTelemetryWithoutDeviceId)
{
    const auto response = HttpClient::post(
        ADAPTER_URL + "/telemetry",
        R"({"data":{"temperature":22.5}})"
    );

    EXPECT_EQ(response.status, 400);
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

TEST(DeviceApiTest, RejectsDeviceWithoutUserId)
{
    const auto response = corePost(
        "/devices",
        R"({"name":"API Test Device"})"
    );

    EXPECT_EQ(response.status, 400);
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

    const auto userResponse = corePost(
        "/users",
        userBody
    );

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

TEST(UserApiTest, RejectsUpdateWithoutRequiredFields)
{
    const auto response = corePut("/users/0", "{}");

    EXPECT_EQ(response.status, 400);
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

    const auto createResponse = corePost(
        "/users",
        createBody
    );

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

    const std::string updatedTelegramId =
        std::to_string(timestamp + 1);

    const std::string updatedMail =
        "updated-" + telegramId + "@example.com";

    const std::string updateBody =
        R"({"telegram_id":)" + updatedTelegramId +
        R"(,"mail":")" + updatedMail + R"("})";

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
    const auto response = HttpClient::post(
        ADAPTER_URL + "/telemetry",
        R"({"device_id":1})"
    );

    EXPECT_EQ(response.status, 400);
}

TEST(AdapterApiTest, RejectsTelemetryWithStringDeviceId)
{
    const auto response = HttpClient::post(
        ADAPTER_URL + "/telemetry",
        R"({"device_id":"1","data":{"temperature":22.5}})"
    );

    EXPECT_EQ(response.status, 400);
}

TEST(AdapterApiTest, RejectsTelemetryWhenDataIsNotObject)
{
    const auto response = HttpClient::post(
        ADAPTER_URL + "/telemetry",
        R"({"device_id":1,"data":[22.5]})"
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

    const auto userResponse = corePost(
        "/users",
        userBody
    );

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

    const auto telemetryResponse = HttpClient::post(
        ADAPTER_URL + "/telemetry",
        telemetryBody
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

    const auto userResponse = corePost(
        "/users",
        userBody
    );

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

    const auto createResponse = corePost(
        "/users",
        userBody
    );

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

    const auto userResponse = corePost("/users", userBody);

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

    const auto telemetryResponse = HttpClient::post(
        ADAPTER_URL + "/telemetry",
        telemetryBody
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

    const auto userResponse = corePost("/users", userBody);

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

    const auto firstResponse = HttpClient::post(
        ADAPTER_URL + "/telemetry",
        firstTelemetry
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

    const auto secondResponse = HttpClient::post(
        ADAPTER_URL + "/telemetry",
        secondTelemetry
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

    const auto userResponse = corePost("/users", userBody);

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

    const auto telemetryResponse = HttpClient::post(
        ADAPTER_URL + "/telemetry",
        telemetryBody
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

    const auto userResponse = corePost(
        "/users",
        userBody
    );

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

    const auto response = corePost(
        "/telemetry/encrypted",
        body
    );

    EXPECT_EQ(response.status, 404);
}
