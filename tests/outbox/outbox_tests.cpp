#include <gtest/gtest.h>
#include "repositories/notification_delivery_repository.h"
#include "repositories/rule_repository.h"
#include "services/NotificationService.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <future>
#include <sstream>
#include <thread>

using drogon::orm::Result;

namespace
{
class StubNotifier : public INotifier
{
  public:
    explicit StubNotifier(DeliveryOutcome result, const char *channel = "email")
        : result_(result), channel_(channel) {}
    bool send(const Notification &n) override { return deliver(n) == DeliveryOutcome::Sent; }
    DeliveryOutcome deliver(const Notification &n) override {
        ++calls;
        EXPECT_EQ(n.email, "outbox@example.com");
        EXPECT_EQ(n.deviceId, 1);
        return result_;
    }
    const char *name() const override { return channel_; }
    std::atomic<int> calls{0};
  private:
    DeliveryOutcome result_;
    const char *channel_;
};
}

class OutboxTest : public testing::Test
{
  protected:
    void SetUp() override {
        const auto *connection = std::getenv("IOT_TEST_PG_CONN");
        if (!connection) GTEST_SKIP() << "Set IOT_TEST_PG_CONN to isolated test PostgreSQL";
        admin_ = drogon::orm::DbClient::newPgClient(connection, 1);
        admin_->setTimeout(5);
        schema_ = "iot_outbox_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        admin_->execSqlSync("CREATE SCHEMA " + schema_);
        created_ = true;
        connection_ = std::string(connection) + " options='-c search_path=" + schema_ + ",public'";
        db_ = drogon::orm::DbClient::newPgClient(connection_, 2);
        db_->setTimeout(5);
        migrationDb_ = drogon::orm::DbClient::newPgClient(connection_, 1);
        migrationDb_->setTimeout(5);
        // These migrations contain only ordinary semicolon-delimited SQL.
        migrate("iot-core/db/rules.sql");
        migrate("iot-core/db/notification_context.sql");
        migrate("iot-core/db/notification_delivery.sql");
        migrate("iot-core/db/rule_notification_interval.sql");
        db_->execSqlSync("CREATE TABLE devices(id bigint PRIMARY KEY, notifications_enabled boolean)");
        db_->execSqlSync("CREATE TABLE user_devices(device_id bigint PRIMARY KEY, user_id bigint)");
        db_->execSqlSync("INSERT INTO devices VALUES(1,true)");
        db_->execSqlSync("INSERT INTO user_devices VALUES(1,1)");
    }
    void TearDown() override {
        // Drain callbacks while main-thread ownership is still held: a sync
        // result can wake its caller before the DB callback has unwound.
        if (migrationDb_) migrationDb_->closeAll();
        if (db_) db_->closeAll();
        migrationDb_.reset();
        db_.reset();
        if (created_) admin_->execSqlSync("DROP SCHEMA " + schema_ + " CASCADE");
        if (admin_) admin_->closeAll();
    }
    void migrate(const std::string &relative) {
        // Explicit BEGIN/COMMIT must stay on one physical connection.
        std::ifstream file(std::string(IOT_PROJECT_ROOT) + "/" + relative);
        if (!file) throw std::runtime_error("migration file missing");
        std::string sql;
        while (std::getline(file, sql, ';')) {
            if (sql.find_first_not_of(" \r\n\t") != std::string::npos)
                migrationDb_->execSqlSync(sql);
        }
    }
    template <class Start> Result await(Start start) {
        auto promise = std::make_shared<std::promise<Result>>();
        auto result = promise->get_future();
        start([promise](const Result &r) { promise->set_value(r); },
              [promise](const drogon::orm::DrogonDbException &) {
                  promise->set_exception(std::make_exception_ptr(std::runtime_error("query failed")));
              });
        if (result.wait_for(std::chrono::seconds(10)) != std::future_status::ready)
            throw std::runtime_error("query timed out");
        return result.get();
    }
    Result enqueue(long long telemetry = 1) {
        Json::Value n;
        n["rule_id"] = 1; n["telemetry_id"] = Json::Int64(telemetry);
        n["device_id"] = 1; n["user_id"] = 1; n["telegram_id"] = 1;
        n["message"] = "threshold"; n["previous_value"] = 10; n["current_value"] = 30;
        auto &c = n["context"];
        c["occurred_at"] = "2026-01-01T00:00:00Z";
        c["user"]["id"] = 1; c["user"]["mail"] = "outbox@example.com";
        c["user"]["telegram_id"] = 1;
        c["device"]["id"] = 1; c["device"]["name"] = "sensor";
        c["rule"]["id"] = 1; c["rule"]["field"] = "temperature";
        c["rule"]["operator"] = "gt"; c["rule"]["threshold"] = 20;
        c["rule"]["message"] = "threshold";
        c["telemetry"]["id"] = Json::Int64(telemetry);
        c["telemetry"]["data"]["temperature"] = 30;
        c["telemetry"]["previous_data"]["temperature"] = 10;
        Json::Value pending(Json::arrayValue); pending.append(n);
        return await([&](auto done, auto fail) { RuleRepository(db_).enqueue(pending, done, fail); });
    }
    std::string status(const std::string &channel = "email") {
        return db_->execSqlSync("SELECT status FROM notification_deliveries WHERE channel=$1", channel)
            [0]["status"].as<std::string>();
    }
    void ready() {
        db_->execSqlSync("UPDATE notification_deliveries SET next_attempt_at=now()-interval '1 second'");
    }
    drogon::orm::DbClientPtr admin_, db_, migrationDb_;
    std::string schema_, connection_;
    bool created_ = false;
};

TEST_F(OutboxTest, EnqueuesHistoryAndJobsOnceAndReportsStatus) {
    ASSERT_EQ(enqueue().size(), 1u);
    EXPECT_TRUE(enqueue().empty());
    EXPECT_EQ(db_->execSqlSync("SELECT count(*) AS n FROM notification_deliveries")[0]["n"].as<int>(), 2);
    const auto rows = await([&](auto done, auto fail) { RuleRepository(db_).notifications(1, done, fail); });
    ASSERT_EQ(rows.size(), 1u);
    const auto json = ruleJson(rows[0]);
    ASSERT_EQ(json["deliveries"].size(), 2u);
    EXPECT_EQ(json["deliveries"][0]["status"], "pending");
}

TEST_F(OutboxTest, SendsEachChannelOnce) {
    enqueue();
    NotificationDeliveryRepository worker(db_, db_);
    StubNotifier email(DeliveryOutcome::Sent);
    EXPECT_TRUE(worker.deliverOne(email));
    EXPECT_FALSE(worker.deliverOne(email));
    EXPECT_EQ(email.calls.load(), 1);
    EXPECT_EQ(status(), "sent");
    EXPECT_EQ(status("telegram"), "pending");
}

TEST_F(OutboxTest, BoundsRetriesAndHonoursBackoff) {
    enqueue();
    NotificationDeliveryRepository worker(db_, db_);
    StubNotifier email(DeliveryOutcome::RetryableFailure);
    EXPECT_TRUE(worker.deliverOne(email));
    EXPECT_FALSE(worker.deliverOne(email));
    for (int i = 0; i < 2; ++i) { ready(); EXPECT_TRUE(worker.deliverOne(email)); }
    ready();
    EXPECT_FALSE(worker.deliverOne(email));
    EXPECT_EQ(email.calls.load(), 3);
    EXPECT_EQ(status(), "failed");
}

TEST_F(OutboxTest, StopsOnPermanentFailure) {
    enqueue();
    NotificationDeliveryRepository worker(db_, db_);
    StubNotifier email(DeliveryOutcome::PermanentFailure);
    EXPECT_TRUE(worker.deliverOne(email)); ready();
    EXPECT_FALSE(worker.deliverOne(email));
    EXPECT_EQ(email.calls.load(), 1);
    EXPECT_EQ(status(), "failed");
}

TEST_F(OutboxTest, RecoversExpiredLeaseAfterWorkerRestart) {
    enqueue();
    db_->execSqlSync("UPDATE notification_deliveries SET status='sending', attempts=1, "
        "lease_until=now()-interval '1 second' WHERE channel='email'");
    NotificationDeliveryRepository restarted(db_, db_);
    StubNotifier email(DeliveryOutcome::Sent);
    EXPECT_TRUE(restarted.deliverOne(email));
    EXPECT_EQ(status(), "sent");
    EXPECT_EQ(email.calls.load(), 1);
    EXPECT_EQ(db_->execSqlSync("SELECT attempts FROM notification_deliveries WHERE channel='email'")
        [0]["attempts"].as<int>(), 2);
}

TEST_F(OutboxTest, ExhaustedLeaseIsTerminalWithoutAnotherSend) {
    enqueue();
    db_->execSqlSync("UPDATE notification_deliveries SET status='sending', attempts=3, "
        "lease_until=now()-interval '1 second' WHERE channel='email'");
    NotificationDeliveryRepository worker(db_, db_);
    StubNotifier email(DeliveryOutcome::Sent);
    EXPECT_FALSE(worker.deliverOne(email));
    EXPECT_EQ(status(), "failed");
    EXPECT_EQ(email.calls.load(), 0);
}

TEST_F(OutboxTest, DoesNotSendAfterOwnershipOrSettingsChange) {
    enqueue();
    db_->execSqlSync("UPDATE user_devices SET user_id=2");
    NotificationDeliveryRepository worker(db_, db_);
    StubNotifier email(DeliveryOutcome::Sent);
    EXPECT_TRUE(worker.deliverOne(email));
    EXPECT_EQ(status(), "skipped");
    EXPECT_EQ(email.calls.load(), 0);
    db_->execSqlSync("UPDATE user_devices SET user_id=1");
    db_->execSqlSync("UPDATE devices SET notifications_enabled=false");
    StubNotifier telegram(DeliveryOutcome::Sent, "telegram");
    EXPECT_TRUE(worker.deliverOne(telegram));
    EXPECT_EQ(status("telegram"), "skipped");
    EXPECT_EQ(telegram.calls.load(), 0);
}

TEST_F(OutboxTest, ConcurrentWorkersDoNotClaimTheSameJob) {
    for (int i = 1; i <= 10; ++i) enqueue(i);
    StubNotifier email(DeliveryOutcome::Sent);
    auto drain = [&] {
        NotificationDeliveryRepository worker(db_, db_);
        while (worker.deliverOne(email)) {}
    };
    std::thread first(drain), second(drain);
    first.join(); second.join();
    EXPECT_EQ(email.calls.load(), 10);
    EXPECT_EQ(db_->execSqlSync("SELECT count(*) AS n FROM notification_deliveries "
        "WHERE channel='email' AND status='sent'")[0]["n"].as<int>(), 10);
}

TEST_F(OutboxTest, UpgradeDoesNotResendLegacyHistoryOrResetPendingJobs) {
    enqueue();
    db_->execSqlSync("INSERT INTO notifications(rule_id,telemetry_id,device_id,user_id,telegram_id,"
        "message,current_value) VALUES(2,2,1,1,1,'legacy','30')");
    migrate("iot-core/db/notification_delivery.sql");
    EXPECT_EQ(db_->execSqlSync("SELECT count(*) AS n FROM notification_deliveries "
        "WHERE status='pending'")[0]["n"].as<int>(), 2);
    EXPECT_EQ(db_->execSqlSync("SELECT count(*) AS n FROM notification_deliveries "
        "WHERE status='skipped' AND last_error='legacy_delivery_unknown'")[0]["n"].as<int>(), 2);
}

TEST_F(OutboxTest, FailedOutboxInsertRollsBackHistory) {
    db_->execSqlSync("ALTER TABLE notification_deliveries RENAME TO unavailable_deliveries");
    EXPECT_THROW(enqueue(), std::runtime_error);
    EXPECT_EQ(db_->execSqlSync("SELECT count(*) AS n FROM notifications")[0]["n"].as<int>(), 0);
}

TEST_F(OutboxTest, ServiceRestartDeliversPersistedPendingJobWithoutProducerWakeup) {
    {
        NotificationService pausedChannels({});
        pausedChannels.startPersistentDelivery(db_, db_);
        enqueue();
        pausedChannels.stop();
    }
    ASSERT_EQ(status(), "pending");
    auto channel = std::make_unique<StubNotifier>(DeliveryOutcome::Sent);
    auto *observed = channel.get();
    std::vector<std::unique_ptr<INotifier>> channels;
    channels.push_back(std::move(channel));
    NotificationService restarted(std::move(channels));
    restarted.startPersistentDelivery(db_, db_);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (status() != "sent" && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    restarted.stop();
    EXPECT_EQ(status(), "sent");
    EXPECT_EQ(observed->calls.load(), 1);
}
