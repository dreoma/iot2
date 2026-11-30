#include <gtest/gtest.h>
#include "repositories/telemetry_repository.h"

#include <chrono>
#include <cstdlib>
#include <future>
#include <stdexcept>

using drogon::orm::Result;

class TelemetryRepositoryTest : public testing::Test
{
  protected:
    void SetUp() override
    {
        const char *connection = std::getenv("IOT_TEST_PG_CONN");
        if (!connection) GTEST_SKIP() << "Set IOT_TEST_PG_CONN to an isolated test PostgreSQL";
        admin_ = drogon::orm::DbClient::newPgClient(connection, 1);
        admin_->setTimeout(5);
        schema_ = "iot_review_" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count());
        admin_->execSqlSync("CREATE SCHEMA " + schema_);
        db_ = drogon::orm::DbClient::newPgClient(
            std::string(connection) + " options='-c search_path=" + schema_ + ",public'", 1);
        db_->setTimeout(5);
        db_->execSqlSync("CREATE TABLE users(id bigint PRIMARY KEY, telegram_id bigint, mail text)");
        db_->execSqlSync("CREATE TABLE devices(id bigint PRIMARY KEY, name text, notifications_enabled boolean)");
        db_->execSqlSync("CREATE TABLE user_devices(device_id bigint PRIMARY KEY, user_id bigint)");
        db_->execSqlSync("CREATE TABLE device_telemetry(id bigserial, device_id bigint, user_id bigint, "
                         "data jsonb, received_at timestamptz DEFAULT now(), PRIMARY KEY(id,received_at))");
        db_->execSqlSync("INSERT INTO users VALUES(1,1,'one@example.com'),(2,2,'two@example.com')");
        db_->execSqlSync("INSERT INTO devices VALUES(1,'sensor',true)");
        db_->execSqlSync("INSERT INTO user_devices VALUES(1,1)");
    }

    void TearDown() override
    {
        if (admin_ && !schema_.empty())
            admin_->execSqlSync("DROP SCHEMA " + schema_ + " CASCADE");
    }

    template <typename Start>
    Result await(Start start)
    {
        auto promise = std::make_shared<std::promise<Result>>();
        auto future = promise->get_future();
        start([promise](const Result &rows) { promise->set_value(rows); },
              [promise](const drogon::orm::DrogonDbException &) {
                  promise->set_exception(std::make_exception_ptr(std::runtime_error("repository query failed")));
              });
        if (future.wait_for(std::chrono::seconds(10)) != std::future_status::ready)
            throw std::runtime_error("repository query timed out");
        return future.get();
    }

    drogon::orm::DbClientPtr admin_, db_;
    std::string schema_;
};

TEST_F(TelemetryRepositoryTest, InsertsReadsRangesAndIsolatesPreviousOwner)
{
    TelemetryRepository repository(db_);
    Json::Value data;
    data["temperature"] = 23.5;
    data["humidity"] = 48.2;
    const auto saved = await([&](auto done, auto fail) { repository.create(1, data, done, fail); });
    ASSERT_EQ(saved.size(), 1u);
    EXPECT_EQ(saved[0]["user_id"].as<long long>(), 1);
    const auto all = await([&](auto done, auto fail) { repository.list(1, 1, "", "", 100, 0, done, fail); });
    ASSERT_EQ(all.size(), 1u);

    db_->execSqlSync("INSERT INTO device_telemetry(device_id,user_id,data,received_at) VALUES "
                     "(1,1,'{\"temperature\":10}','2024-01-01T00:00:00Z'),"
                     "(1,1,'{\"temperature\":20}','2024-01-01T00:05:00Z')");
    const auto range = await([&](auto done, auto fail) {
        repository.list(1, 1, "2024-01-01T00:00:00Z", "2024-01-01T00:10:00Z", 1, 1, done, fail);
    });
    ASSERT_EQ(range.size(), 1u);
    EXPECT_NE(range[0]["data"].as<std::string>().find("10"), std::string::npos);

    db_->execSqlSync("UPDATE user_devices SET user_id=2 WHERE device_id=1");
    const auto formerOwner = await([&](auto done, auto fail) { repository.list(1, 1, "", "", 100, 0, done, fail); });
    EXPECT_TRUE(formerOwner.empty());
    const auto otherOwner = await([&](auto done, auto fail) { repository.list(1, 2, "", "", 100, 0, done, fail); });
    EXPECT_TRUE(otherOwner.empty());
    const auto missing = await([&](auto done, auto fail) { repository.create(999, data, done, fail); });
    EXPECT_TRUE(missing.empty());
}
