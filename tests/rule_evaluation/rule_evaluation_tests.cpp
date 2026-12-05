#include <gtest/gtest.h>
#include "repositories/rule_evaluation_repository.h"
#include "repositories/rule_repository.h"
#include "services/RuleEvaluationService.h"

#include <chrono>
#include <cstdlib>
#include <fstream>
#include <future>
#include <limits>
#include <set>
#include <sstream>
#include <thread>
#include <utility>

using namespace std::chrono_literals;
using drogon::orm::DbClient;
using drogon::orm::DbClientPtr;
using drogon::orm::Result;

class RuleEvaluationTest : public testing::Test
{
  protected:
    void SetUp() override {
        const char *connection = std::getenv("IOT_TEST_PG_CONN");
        if (!connection) GTEST_SKIP() << "Set IOT_TEST_PG_CONN to isolated test PostgreSQL";
        admin_ = DbClient::newPgClient(connection, 1);
        admin_->setTimeout(5);
        const auto suffix = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
        mainSchema_ = "iot_evaluation_main_" + suffix;
        rulesSchema_ = "iot_evaluation_rules_" + suffix;
        admin_->execSqlSync("CREATE SCHEMA " + mainSchema_);
        mainCreated_ = true;
        admin_->execSqlSync("CREATE SCHEMA " + rulesSchema_);
        rulesCreated_ = true;
        // Never fall back to a real public table when an outage test renames a
        // fixture table. Prepared statements otherwise keep that public OID even
        // after the fixture is restored, and may consume unrelated test jobs.
        const auto mainConnection = std::string(connection) + " options='-c search_path=" + mainSchema_ + "'";
        const auto rulesConnection = std::string(connection) + " options='-c search_path=" + rulesSchema_ + "'";
        main_ = DbClient::newPgClient(mainConnection, 3);
        rules_ = DbClient::newPgClient(rulesConnection, 3);
        mainMigration_ = DbClient::newPgClient(mainConnection, 1);
        rulesMigration_ = DbClient::newPgClient(rulesConnection, 1);
        for (const auto &client : {main_, rules_, mainMigration_, rulesMigration_}) client->setTimeout(5);
        main_->execSqlSync("CREATE TABLE users(id bigint PRIMARY KEY)");
        main_->execSqlSync("CREATE TABLE devices(id bigint PRIMARY KEY)");
        main_->execSqlSync("INSERT INTO users VALUES(1)");
        main_->execSqlSync("INSERT INTO devices VALUES(1)");
        main_->execSqlSync("CREATE TABLE device_telemetry(id bigint PRIMARY KEY)");
        main_->execSqlSync("INSERT INTO device_telemetry VALUES(999)");
        migrate(mainMigration_, "iot-core/db/telemetry_rule_jobs.sql");
        migrate(rulesMigration_, "iot-core/db/rules.sql");
        migrate(rulesMigration_, "iot-core/db/notification_context.sql");
        migrate(rulesMigration_, "iot-core/db/notification_delivery.sql");
        rules_->execSqlSync("INSERT INTO rules(device_id,user_id,field,operator,threshold,message) "
            "VALUES(1,1,'temperature','gt',20,'threshold')");
        migrate(rulesMigration_, "iot-core/db/rule_notification_interval.sql");
        notifications_ = std::make_shared<NotificationService>(std::vector<std::unique_ptr<INotifier>>{});
    }
    void TearDown() override {
        if (service_) service_->stop();
        service_.reset();
        if (notifications_) notifications_->stop();
        notifications_.reset();
        // Callbacks can unwind after a sync result wakes its caller. Drain DB
        // loops while the main thread still owns clients, avoiding self-join.
        for (const auto &client : {mainMigration_, rulesMigration_, main_, rules_})
            if (client) client->closeAll();
        mainMigration_.reset(); rulesMigration_.reset(); main_.reset(); rules_.reset();
        if (rulesCreated_) admin_->execSqlSync("DROP SCHEMA " + rulesSchema_ + " CASCADE");
        if (mainCreated_) admin_->execSqlSync("DROP SCHEMA " + mainSchema_ + " CASCADE");
        if (admin_) admin_->closeAll();
        admin_.reset();
    }
    void migrate(const DbClientPtr &client, const std::string &path) {
        std::ifstream file(std::string(IOT_PROJECT_ROOT) + "/" + path);
        if (!file) throw std::runtime_error("migration file missing");
        std::string statement;
        // The real migrations contain ordinary semicolon-delimited SQL. Use
        // one physical connection so explicit BEGIN/COMMIT stay together.
        while (std::getline(file, statement, ';'))
            if (statement.find_first_not_of(" \r\n\t") != std::string::npos)
                client->execSqlSync(statement);
    }
    Json::Value snapshot(long long id = 1) {
        Json::Value s;
        s["id"] = Json::Int64(id); s["device_id"] = 1; s["user_id"] = 1;
        s["device_name"] = "sensor"; s["mail"] = "evaluation@example.com";
        s["telegram_id"] = 1; s["notifications_enabled"] = true;
        s["received_at"] = "2026-01-01T00:00:00Z";
        s["data"]["temperature"] = 30; s["previous_data"]["temperature"] = 10;
        return s;
    }
    std::string insert(long long id = 1, Json::Value context = {}) {
        if (context.isNull()) context = snapshot(id);
        return main_->execSqlSync(
            "INSERT INTO telemetry_rule_jobs(telemetry_id,device_id,user_id,context) "
            "VALUES($1,1,1,$2::jsonb) RETURNING lease_token",
            id, Json::writeString(Json::StreamWriterBuilder(), context))[0]["lease_token"].as<std::string>();
    }
    void expire(long long id = 1) {
        main_->execSqlSync("UPDATE telemetry_rule_jobs SET lease_until=clock_timestamp()-interval '1 second' "
            "WHERE telemetry_id=$1", id);
    }
    std::string status(long long id = 1) {
        const auto rows = main_->execSqlSync("SELECT status FROM telemetry_rule_jobs WHERE telemetry_id=$1", id);
        return rows.empty() ? "deleted" : rows[0]["status"].as<std::string>();
    }
    template <class Start> std::pair<bool, int> await(Start start) {
        auto promise = std::make_shared<std::promise<std::pair<bool, int>>>();
        auto result = promise->get_future();
        start([promise](bool ok, int count) { promise->set_value({ok, count}); });
        if (result.wait_for(16s) != std::future_status::ready) throw std::runtime_error("evaluation timed out");
        return result.get();
    }
    void start() {
        service_ = std::make_unique<RuleEvaluationService>(notifications_);
        service_->start(main_, rules_);
    }
    bool waitStatus(const std::string &expected, long long id = 1) {
        const auto deadline = std::chrono::steady_clock::now() + 8s;
        do {
            if (status(id) == expected) return true;
            std::this_thread::sleep_for(20ms);
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    }
    void expectSingleNotification() {
        EXPECT_EQ(rules_->execSqlSync("SELECT count(*) AS n FROM notifications")[0]["n"].as<int>(), 1);
        EXPECT_EQ(rules_->execSqlSync("SELECT count(*) AS n FROM notification_deliveries")[0]["n"].as<int>(), 2);
    }
    DbClientPtr admin_, main_, rules_, mainMigration_, rulesMigration_;
    std::shared_ptr<NotificationService> notifications_;
    std::unique_ptr<RuleEvaluationService> service_;
    std::string mainSchema_, rulesSchema_;
    bool mainCreated_ = false, rulesCreated_ = false;
};

TEST_F(RuleEvaluationTest, RepeatsOnlyOnNewViolationsAfterTheInterval) {
    RuleEngine engine(notifications_, rules_);
    auto now = [&] { return rules_->execSqlSync("SELECT clock_timestamp()::text AS time")[0]["time"].as<std::string>(); };
    auto publish = [&](long long id, int value, const std::string &receivedAt) {
        auto reading = snapshot(id);
        reading["received_at"] = receivedAt;
        reading["previous_data"]["temperature"] = 25;
        reading["data"]["temperature"] = value;
        const auto [ok, count] = await([&](auto done) { engine.evaluate(reading, done); });
        EXPECT_TRUE(ok);
        return count;
    };

    EXPECT_EQ(publish(1, 30, now()), 0);
    rules_->execSqlSync("UPDATE rules SET notification_interval_seconds=60");
    EXPECT_EQ(publish(2, 30, now()), 1);
    EXPECT_EQ(publish(3, 31, now()), 0);
    expectSingleNotification();

    const auto old = rules_->execSqlSync(
        "SELECT (clock_timestamp()-interval '10 minutes')::text AS time")[0]["time"].as<std::string>();
    rules_->execSqlSync("UPDATE rules SET last_interval_notification_at=clock_timestamp()-interval '61 seconds'");
    EXPECT_EQ(publish(2, 30, now()), 0); // Replay cannot consume another interval.
    EXPECT_EQ(publish(4, 33, old), 0);
    EXPECT_EQ(publish(5, 19, now()), 0);
    EXPECT_EQ(publish(6, 32, now()), 1);
    EXPECT_EQ(rules_->execSqlSync("SELECT count(*) AS n FROM notifications")[0]["n"].as<int>(), 2);
    EXPECT_EQ(rules_->execSqlSync("SELECT count(*) AS n FROM notification_deliveries")[0]["n"].as<int>(), 4);
}

TEST_F(RuleEvaluationTest, ConcurrentViolationsShareOneInterval) {
    rules_->execSqlSync("UPDATE rules SET notification_interval_seconds=60");
    RuleEngine engine(notifications_, rules_);
    auto publish = [&](long long id) {
        return await([&](auto done) { engine.evaluate(snapshot(id), done); });
    };
    auto first = std::async(std::launch::async, publish, 10);
    auto second = std::async(std::launch::async, publish, 11);
    const auto [firstOk, firstCount] = first.get();
    const auto [secondOk, secondCount] = second.get();
    EXPECT_TRUE(firstOk);
    EXPECT_TRUE(secondOk);
    EXPECT_EQ(firstCount + secondCount, 1);
    expectSingleNotification();
}

TEST_F(RuleEvaluationTest, UpdatingRuleWithoutAnIntervalPreservesIt) {
    rules_->execSqlSync("UPDATE rules SET notification_interval_seconds=60");
    RuleRepository repository(rules_);
    Json::Value rule;
    rule["device_id"] = 1;
    rule["field"] = "temperature";
    rule["operator"] = "gt";
    rule["threshold"] = 20;
    rule["message"] = "updated";
    rule["enabled"] = false;
    auto save = [&](long long id) {
        const auto [ok, count] = await([&](auto done) {
            repository.save(id, 1, rule, [done](const Result &rows) {
                const auto saved = rows.empty() ? Json::Value() : ruleJson(rows[0]);
                done(saved.isMember("notification_interval_seconds"), saved["notification_interval_seconds"].asInt());
            }, [done](const drogon::orm::DrogonDbException &) { done(false, 0); });
        });
        EXPECT_TRUE(ok);
        return count;
    };
    EXPECT_EQ(save(1), 60);
    EXPECT_EQ(save(0), 0);
    rule["notification_interval_seconds"] = 0;
    EXPECT_EQ(save(1), 0);
}

TEST_F(RuleEvaluationTest, DefaultsOwnInlineLeaseFinishDeletesAndMigrationNeverBackfills) {
    RuleEvaluationRepository repository(main_);
    EXPECT_FALSE(repository.claimReady());
    const auto lease = insert();
    EXPECT_FALSE(repository.claimReady());
    const auto row = main_->execSqlSync("SELECT *, extract(epoch FROM lease_until-clock_timestamp()) AS seconds "
        "FROM telemetry_rule_jobs")[0];
    EXPECT_EQ(row["status"].as<std::string>(), "processing");
    EXPECT_EQ(row["attempts"].as<long long>(), 1);
    EXPECT_GT(row["seconds"].as<double>(), 25);
    EXPECT_LE(row["seconds"].as<double>(), 30);
    EXPECT_FALSE(lease.empty());
    migrate(mainMigration_, "iot-core/db/telemetry_rule_jobs.sql");
    EXPECT_EQ(main_->execSqlSync("SELECT count(*) AS n FROM telemetry_rule_jobs")[0]["n"].as<int>(), 1);
    EXPECT_TRUE(repository.finish(1, lease));
    EXPECT_EQ(status(), "deleted");
    EXPECT_FALSE(repository.finish(1, lease));
    EXPECT_EQ(main_->execSqlSync("SELECT count(*) AS n FROM device_telemetry")[0]["n"].as<int>(), 1);
}

TEST_F(RuleEvaluationTest, RecoversLeaseAndFencesAllOldOwnerMarks) {
    RuleEvaluationRepository repository(main_);
    const auto old = insert(); expire();
    EXPECT_FALSE(repository.finish(1, old)); // expired, even before replacement
    const auto job = repository.claimReady();
    ASSERT_TRUE(job);
    EXPECT_EQ(job->telemetryId, 1); EXPECT_EQ(job->deviceId, 1); EXPECT_EQ(job->userId, 1);
    EXPECT_EQ(job->attempts, 2); EXPECT_EQ(job->context, snapshot());
    EXPECT_NE(job->leaseToken, old);
    EXPECT_FALSE(repository.claimReady());
    EXPECT_FALSE(repository.finish(1, old));
    EXPECT_FALSE(repository.retry(1, old));
    EXPECT_FALSE(repository.fail(1, old));
    EXPECT_TRUE(repository.finish(1, job->leaseToken));
}

TEST_F(RuleEvaluationTest, RetryHonoursDueTimeAndCapsBackoffWithoutAttemptLimitOrOverflow) {
    RuleEvaluationRepository repository(main_);
    auto lease = insert();
    EXPECT_TRUE(repository.retry(1, lease));
    EXPECT_EQ(status(), "pending");
    EXPECT_FALSE(repository.claimReady());
    auto row = main_->execSqlSync("SELECT last_error,lease_token,lease_until, "
        "extract(epoch FROM next_attempt_at-clock_timestamp()) AS seconds FROM telemetry_rule_jobs")[0];
    EXPECT_EQ(row["last_error"].as<std::string>(), "rules_unavailable");
    EXPECT_TRUE(row["lease_token"].isNull()); EXPECT_TRUE(row["lease_until"].isNull());
    EXPECT_GT(row["seconds"].as<double>(), 0); EXPECT_LE(row["seconds"].as<double>(), 1);
    // A long outage must still be retryable, including at the BIGINT boundary.
    main_->execSqlSync("UPDATE telemetry_rule_jobs SET attempts=$1, next_attempt_at=clock_timestamp()-interval '1 second'",
        std::numeric_limits<long long>::max());
    auto job = repository.claimReady();
    ASSERT_TRUE(job);
    EXPECT_EQ(job->attempts, std::numeric_limits<long long>::max());
    EXPECT_TRUE(repository.retry(1, job->leaseToken));
    row = main_->execSqlSync("SELECT extract(epoch FROM next_attempt_at-clock_timestamp()) AS seconds "
        "FROM telemetry_rule_jobs")[0];
    EXPECT_GT(row["seconds"].as<double>(), 59); EXPECT_LE(row["seconds"].as<double>(), 60);
    main_->execSqlSync("UPDATE telemetry_rule_jobs SET next_attempt_at=clock_timestamp()-interval '1 second'");
    job = repository.claimReady();
    ASSERT_TRUE(job); EXPECT_TRUE(repository.finish(1, job->leaseToken));
}

TEST_F(RuleEvaluationTest, FailedIsDiagnosticAndNeverAutomaticallyRetried) {
    RuleEvaluationRepository repository(main_);
    const auto lease = insert();
    EXPECT_TRUE(repository.fail(1, lease));
    EXPECT_EQ(status(), "failed");
    EXPECT_FALSE(repository.claimReady()); EXPECT_FALSE(repository.retry(1, lease));
    const auto row = main_->execSqlSync("SELECT context,last_error FROM telemetry_rule_jobs")[0];
    EXPECT_EQ(row["last_error"].as<std::string>(), "invalid_context");
    EXPECT_FALSE(row["context"].as<std::string>().empty());
}

TEST_F(RuleEvaluationTest, ClaimSkipsLockedRowsAndConcurrentWorkersHaveDisjointClaims) {
    for (int id = 1; id <= 12; ++id) { insert(id); expire(id); }
    {
        auto committed = std::make_shared<std::promise<bool>>();
        auto commit = committed->get_future();
        auto transaction = main_->newTransaction([committed](bool ok) { committed->set_value(ok); });
        transaction->execSqlSync("SELECT telemetry_id FROM telemetry_rule_jobs WHERE telemetry_id=1 FOR UPDATE");
        const auto claimed = RuleEvaluationRepository(main_).claimReady();
        ASSERT_TRUE(claimed); EXPECT_NE(claimed->telemetryId, 1);
        EXPECT_TRUE(RuleEvaluationRepository(main_).finish(claimed->telemetryId, claimed->leaseToken));
        transaction.reset();
        ASSERT_EQ(commit.wait_for(6s), std::future_status::ready);
        ASSERT_TRUE(commit.get()); // release the row lock before concurrent drains
    }
    auto drain = [&] {
        std::set<long long> ids;
        RuleEvaluationRepository repository(main_);
        while (const auto job = repository.claimReady()) ids.insert(job->telemetryId);
        return ids;
    };
    auto first = std::async(std::launch::async, drain);
    auto second = std::async(std::launch::async, drain);
    auto ids = first.get(); const auto more = second.get();
    for (const auto id : more) EXPECT_TRUE(ids.insert(id).second);
    EXPECT_EQ(ids.size(), 11u);
}

TEST_F(RuleEvaluationTest, DeviceAndUserDeletionCascadeJobsAndDisabledSnapshotsCannotCreateJobs) {
    auto disabled = snapshot(); disabled["notifications_enabled"] = false;
    EXPECT_THROW(insert(1, disabled), drogon::orm::DrogonDbException);
    insert();
    main_->execSqlSync("DELETE FROM devices WHERE id=1");
    EXPECT_EQ(status(), "deleted");
    main_->execSqlSync("INSERT INTO devices VALUES(1)"); insert();
    main_->execSqlSync("DELETE FROM users WHERE id=1");
    EXPECT_EQ(status(), "deleted");
}

TEST_F(RuleEvaluationTest, TransactionRollbackDoesNotLeaveAnEvaluationJob) {
    auto transaction = main_->newTransaction();
    transaction->execSqlSync("INSERT INTO device_telemetry VALUES(1000)");
    transaction->execSqlSync("INSERT INTO telemetry_rule_jobs(telemetry_id,device_id,user_id,context) "
        "VALUES(1000,1,1,$1::jsonb)", Json::writeString(Json::StreamWriterBuilder(), snapshot(1000)));
    transaction->rollback(); transaction.reset();
    EXPECT_EQ(status(1000), "deleted");
    EXPECT_EQ(main_->execSqlSync("SELECT count(*) AS n FROM device_telemetry WHERE id=1000")[0]["n"].as<int>(), 0);
}

TEST_F(RuleEvaluationTest, JobInsertFailureRollsBackMeasurementInSameTransaction) {
    auto transaction = main_->newTransaction();
    transaction->execSqlSync("INSERT INTO device_telemetry VALUES(1000)");
    EXPECT_THROW(transaction->execSqlSync(
        "INSERT INTO telemetry_rule_jobs(telemetry_id,device_id,user_id,context) "
        "VALUES(1000,999,1,$1::jsonb)", Json::writeString(Json::StreamWriterBuilder(), snapshot(1000))),
        drogon::orm::DrogonDbException);
    transaction.reset();
    EXPECT_EQ(status(1000), "deleted");
    EXPECT_EQ(main_->execSqlSync("SELECT count(*) AS n FROM device_telemetry WHERE id=1000")[0]["n"].as<int>(), 0);
}

TEST_F(RuleEvaluationTest, StopDrainsEntireUserCallback) {
    const auto lease = insert(); start();
    auto entered = std::make_shared<std::promise<void>>();
    auto callbackEntered = entered->get_future();
    auto release = std::make_shared<std::promise<void>>();
    auto released = release->get_future().share();
    service_->evaluateNow(snapshot(), lease, [entered, released](bool, int) {
        entered->set_value();
        released.wait_for(6s); // bounded even if an assertion fails on main thread
    });
    ASSERT_EQ(callbackEntered.wait_for(6s), std::future_status::ready);
    auto stopping = std::async(std::launch::async, [&] { service_->stop(); });
    EXPECT_EQ(stopping.wait_for(100ms), std::future_status::timeout);
    release->set_value();
    ASSERT_EQ(stopping.wait_for(6s), std::future_status::ready);
    stopping.get();
    EXPECT_EQ(status(), "deleted");
}

TEST_F(RuleEvaluationTest, InlineSuccessReportsOnlyAfterDeleteAndDisabledNeedsNoJob) {
    start();
    auto disabled = snapshot(); disabled["notifications_enabled"] = false;
    auto result = await([&](auto done) { service_->evaluateNow(disabled, "", done); });
    EXPECT_TRUE(result.first); EXPECT_EQ(result.second, 0);
    result = await([&](auto done) { service_->evaluateNow(snapshot(), "", done); });
    EXPECT_FALSE(result.first); EXPECT_EQ(result.second, 0);
    const auto lease = insert();
    result = await([&](auto done) { service_->evaluateNow(snapshot(), lease, done); });
    EXPECT_TRUE(result.first); EXPECT_EQ(result.second, 1);
    EXPECT_EQ(status(), "deleted"); expectSingleNotification();
}

TEST_F(RuleEvaluationTest, UnavailableRulesTableRetriesThenWorkerAutomaticallyResumes) {
    const auto lease = insert(); start();
    rules_->execSqlSync("ALTER TABLE rules RENAME TO unavailable_rules");
    const auto result = await([&](auto done) { service_->evaluateNow(snapshot(), lease, done); });
    EXPECT_FALSE(result.first); EXPECT_EQ(result.second, 0);
    EXPECT_EQ(status(), "pending"); // callback follows the main DB mark
    rules_->execSqlSync("ALTER TABLE unavailable_rules RENAME TO rules");
    EXPECT_TRUE(waitStatus("deleted")); expectSingleNotification();
}

TEST_F(RuleEvaluationTest, MainMarkErrorLeavesLeaseAndRestartDeduplicatesCommittedOutbox) {
    const auto lease = insert(); start();
    main_->execSqlSync("ALTER TABLE telemetry_rule_jobs RENAME TO temporarily_unavailable_jobs");
    const auto result = await([&](auto done) { service_->evaluateNow(snapshot(), lease, done); });
    EXPECT_FALSE(result.first); EXPECT_EQ(result.second, 0);
    expectSingleNotification();
    service_->stop(); service_.reset();
    main_->execSqlSync("ALTER TABLE temporarily_unavailable_jobs RENAME TO telemetry_rule_jobs");
    EXPECT_EQ(status(), "processing");
    expire(); start();
    EXPECT_TRUE(waitStatus("deleted")); expectSingleNotification();
}

TEST_F(RuleEvaluationTest, InlineFencingFailureReportsZeroDespiteCommittedNotification) {
    const auto old = insert(); expire();
    const auto job = RuleEvaluationRepository(main_).claimReady();
    ASSERT_TRUE(job); start();
    const auto result = await([&](auto done) { service_->evaluateNow(snapshot(), old, done); });
    EXPECT_FALSE(result.first); EXPECT_EQ(result.second, 0);
    EXPECT_EQ(status(), "processing"); expectSingleNotification();
    EXPECT_TRUE(RuleEvaluationRepository(main_).finish(1, job->leaseToken));
}

TEST_F(RuleEvaluationTest, MalformedSnapshotsAndMismatchedIdentitiesAreTerminal) {
    auto malformed = snapshot(); malformed["data"] = Json::Value(Json::arrayValue);
    const auto lease = insert(1, malformed);
    auto wrongIdentity = snapshot(200); insert(2, wrongIdentity); expire(2);
    start();
    const auto result = await([&](auto done) { service_->evaluateNow(malformed, lease, done); });
    EXPECT_FALSE(result.first); EXPECT_EQ(result.second, 0);
    EXPECT_EQ(status(), "failed");
    EXPECT_TRUE(waitStatus("failed", 2));
    EXPECT_EQ(main_->execSqlSync("SELECT count(*) AS n FROM telemetry_rule_jobs "
        "WHERE last_error='invalid_context'")[0]["n"].as<int>(), 2);
    EXPECT_FALSE(RuleEvaluationRepository(main_).claimReady());
    EXPECT_EQ(rules_->execSqlSync("SELECT count(*) AS n FROM notifications")[0]["n"].as<int>(), 0);
}

TEST_F(RuleEvaluationTest, StopBoundsBlockedEvaluationAndRestartRecoversItsLease) {
    const auto lease = insert(); start();
    auto transaction = rules_->newTransaction();
    transaction->execSqlSync("LOCK TABLE rules IN ACCESS EXCLUSIVE MODE");
    auto promise = std::make_shared<std::promise<std::pair<bool, int>>>();
    auto future = promise->get_future();
    service_->evaluateNow(snapshot(), lease, [promise](bool ok, int count) { promise->set_value({ok, count}); });
    const auto before = std::chrono::steady_clock::now();
    service_->stop();
    EXPECT_LT(std::chrono::steady_clock::now()-before, 8s);
    service_.reset(); // callback state remains valid independently of this object
    ASSERT_EQ(future.wait_for(1s), std::future_status::ready);
    const auto result = future.get(); EXPECT_FALSE(result.first); EXPECT_EQ(result.second, 0);
    EXPECT_EQ(status(), "processing");
    transaction.reset();
    expire(); start();
    EXPECT_TRUE(waitStatus("deleted")); expectSingleNotification();
}
