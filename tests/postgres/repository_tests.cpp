#include <gtest/gtest.h>
#include "repositories/telemetry_repository.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <sstream>
#include <stdexcept>
#include <vector>
#include <map>
#include <json/reader.h>
#include <thread>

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
        connectionInfo_ = std::string(connection) + " options='-c search_path=" + schema_ + ",public'";
        db_ = drogon::orm::DbClient::newPgClient(connectionInfo_, 2);
        db_->setTimeout(5);
        db_->execSqlSync("CREATE TABLE users(id bigint PRIMARY KEY, telegram_id bigint, mail text)");
        db_->execSqlSync("CREATE TABLE devices(id bigint PRIMARY KEY, name text, notifications_enabled boolean)");
        db_->execSqlSync("CREATE TABLE user_devices(device_id bigint PRIMARY KEY, user_id bigint)");
        db_->execSqlSync("CREATE TABLE device_telemetry(id bigserial, device_id bigint, user_id bigint, "
                         "data jsonb, received_at timestamptz DEFAULT now(), PRIMARY KEY(id,received_at))");
        db_->execSqlSync("CREATE INDEX telemetry_owner_idx ON device_telemetry(device_id,user_id,id DESC)");
        std::ifstream migration(std::filesystem::path(__FILE__).parent_path() /
                                "../../iot-core/db/telemetry_replay.sql");
        ASSERT_TRUE(migration.is_open());
        std::ostringstream sql;
        sql << migration.rdbuf();
        migration_ = sql.str();
        db_->execSqlSync(migration_);
        auto migrationDb = drogon::orm::DbClient::newPgClient(connectionInfo_, 1);
        migrationDb->setTimeout(5);
        for (const auto name : {"device_credentials.sql", "telemetry_rule_jobs.sql"})
        {
            std::ifstream file(std::filesystem::path(__FILE__).parent_path() / "../../iot-core/db" / name);
            ASSERT_TRUE(file.is_open());
            std::ostringstream content;
            content << file.rdbuf();
            const auto script = content.str();
            bool dollarQuoted = false;
            std::size_t begin = 0;
            for (std::size_t i = 0; i < script.size(); ++i)
            {
                if (script.compare(i, 2, "$$") == 0) { dollarQuoted = !dollarQuoted; ++i; }
                else if (script[i] == ';' && !dollarQuoted)
                {
                    migrationDb->execSqlSync(script.substr(begin, i - begin));
                    begin = i + 1;
                }
            }
        }
        migrationDb->closeAll();
        db_->execSqlSync("INSERT INTO users VALUES(1,1,'one@example.com'),(2,2,'two@example.com')");
        db_->execSqlSync("INSERT INTO devices(id,name,notifications_enabled) VALUES(1,'sensor',true)");
        db_->execSqlSync("INSERT INTO user_devices VALUES(1,1)");
    }

    void TearDown() override
    {
        if (otherDb_) otherDb_->closeAll();
        if (db_) db_->closeAll();
        if (admin_ && !schema_.empty())
            admin_->execSqlSync("DROP SCHEMA " + schema_ + " CASCADE");
        if (admin_) admin_->closeAll();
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

    drogon::orm::DbClientPtr admin_, db_, otherDb_;
    std::string schema_, migration_, connectionInfo_;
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

TEST_F(TelemetryRepositoryTest, PersistsRuleSnapshotAtomicallyAndChecksCredentialAtCommit)
{
    TelemetryRepository repository(db_);
    Json::Value data;
    data["temperature"] = 23.5;
    const std::string digest(64, 'a');
    db_->execSqlSync("UPDATE devices SET ingress_token_digest=$1 WHERE id=1", digest);
    auto saved = await([&](auto done, auto fail) {
        repository.create(1, data, std::string(64, '1'), done, fail, digest);
    });
    ASSERT_EQ(saved.size(), 1u);
    EXPECT_FALSE(saved[0]["evaluation_lease"].isNull());
    auto jobs = db_->execSqlSync("SELECT context,lease_token::text AS lease FROM telemetry_rule_jobs");
    ASSERT_EQ(jobs.size(), 1u);
    EXPECT_EQ(jobs[0]["lease"].as<std::string>(), saved[0]["evaluation_lease"].as<std::string>());
    EXPECT_NE(jobs[0]["context"].as<std::string>().find("previous_data"), std::string::npos);
    EXPECT_EQ(jobs[0]["context"].as<std::string>().find("device_token"), std::string::npos);
    db_->execSqlSync("UPDATE devices SET ingress_token_digest=NULL WHERE id=1");
    const auto rejected = await([&](auto done, auto fail) {
        repository.create(1, data, std::string(64, '2'), done, fail, digest);
    });
    EXPECT_TRUE(rejected.empty());
    EXPECT_EQ(db_->execSqlSync("SELECT count(*) FROM device_telemetry")[0][0].as<int>(), 1);
    EXPECT_EQ(db_->execSqlSync("SELECT count(*) FROM telemetry_replay_receipts")[0][0].as<int>(), 1);
    db_->execSqlSync("UPDATE devices SET notifications_enabled=false WHERE id=1");
    saved = await([&](auto done, auto fail) { repository.create(1, data, done, fail); });
    EXPECT_TRUE(saved[0]["evaluation_lease"].isNull());
    EXPECT_EQ(db_->execSqlSync("SELECT count(*) FROM telemetry_rule_jobs")[0][0].as<int>(), 1);
}

TEST_F(TelemetryRepositoryTest, ReplaySurvivesMigrationRepositoryRecreationRetentionAndOwnerChange)
{
    Json::Value data;
    data["temperature"] = 23.5;
    const std::string fingerprint(64, 'a');
    {
        TelemetryRepository repository(db_);
        const auto saved = await([&](auto done, auto fail) {
            repository.create(1, data, fingerprint, done, fail);
        });
        ASSERT_EQ(saved.size(), 1u);
        EXPECT_FALSE(saved[0]["replayed"].as<bool>());
        EXPECT_EQ(saved[0]["user_id"].as<long long>(), 1);
    }
    db_->execSqlSync(migration_);  // Idempotent migration must preserve receipts.
    TelemetryRepository restarted(db_);
    const auto replay = await([&](auto done, auto fail) {
        restarted.create(1, data, fingerprint, done, fail);
    });
    ASSERT_EQ(replay.size(), 1u);
    EXPECT_TRUE(replay[0]["replayed"].as<bool>());
    EXPECT_EQ(db_->execSqlSync("SELECT count(*) FROM device_telemetry")[0][0].as<int>(), 1);
    EXPECT_EQ(db_->execSqlSync("SELECT count(*) FROM telemetry_replay_receipts")[0][0].as<int>(), 1);

    db_->execSqlSync("DELETE FROM device_telemetry");
    db_->execSqlSync("UPDATE user_devices SET user_id=2 WHERE device_id=1");
    const auto retained = await([&](auto done, auto fail) {
        restarted.create(1, data, fingerprint, done, fail);
    });
    ASSERT_EQ(retained.size(), 1u);
    EXPECT_TRUE(retained[0]["replayed"].as<bool>());
    EXPECT_EQ(db_->execSqlSync("SELECT count(*) FROM device_telemetry")[0][0].as<int>(), 0);
    db_->execSqlSync("DELETE FROM user_devices WHERE device_id=1");
    const auto missing = await([&](auto done, auto fail) {
        restarted.create(1, data, fingerprint, done, fail);
    });
    EXPECT_TRUE(missing.empty());
    db_->execSqlSync("INSERT INTO user_devices VALUES(1,2)");
    const auto fresh = await([&](auto done, auto fail) {
        restarted.create(1, data, std::string(64, 'b'), done, fail);
    });
    ASSERT_EQ(fresh.size(), 1u);
    EXPECT_FALSE(fresh[0]["replayed"].as<bool>());
    EXPECT_EQ(fresh[0]["user_id"].as<long long>(), 2);
}

TEST_F(TelemetryRepositoryTest, ConcurrentRotationRejectsPreviouslyCheckedCredential)
{
    const std::string oldDigest(64, 'a'), newDigest(64, 'b');
    db_->execSqlSync("UPDATE devices SET ingress_token_digest=$1 WHERE id=1", oldDigest);
    otherDb_ = drogon::orm::DbClient::newPgClient(connectionInfo_, 1);
    otherDb_->setTimeout(5);
    auto committed = std::make_shared<std::promise<bool>>();
    auto commit = committed->get_future();
    auto rotation = otherDb_->newTransaction([committed](bool ok) { committed->set_value(ok); });
    rotation->execSqlSync("UPDATE devices SET ingress_token_digest=$1 WHERE id=1", newDigest);
    TelemetryRepository repository(db_);
    Json::Value data;
    data["temperature"] = 23.5;
    auto request = std::async(std::launch::async, [&] {
        return await([&](auto done, auto fail) {
            repository.create(1, data, std::string(64, '9'), done, fail, oldDigest);
        });
    });
    EXPECT_EQ(request.wait_for(std::chrono::milliseconds(100)), std::future_status::timeout);
    rotation.reset();
    ASSERT_EQ(commit.wait_for(std::chrono::seconds(6)), std::future_status::ready);
    ASSERT_TRUE(commit.get());
    ASSERT_EQ(request.wait_for(std::chrono::seconds(6)), std::future_status::ready);
    EXPECT_TRUE(request.get().empty());
    EXPECT_EQ(db_->execSqlSync("SELECT count(*) FROM device_telemetry")[0][0].as<int>(), 0);
    EXPECT_EQ(db_->execSqlSync("SELECT count(*) FROM telemetry_replay_receipts")[0][0].as<int>(), 0);
    EXPECT_EQ(db_->execSqlSync("SELECT count(*) FROM telemetry_rule_jobs")[0][0].as<int>(), 0);
}

TEST_F(TelemetryRepositoryTest, MissingDeviceAndFailedInsertDoNotConsumeReceipt)
{
    TelemetryRepository repository(db_);
    Json::Value data;
    data["temperature"] = 23.5;
    const std::string fingerprint(64, 'c');
    const auto missing = await([&](auto done, auto fail) {
        repository.create(999, data, fingerprint, done, fail);
    });
    EXPECT_TRUE(missing.empty());
    EXPECT_EQ(db_->execSqlSync("SELECT count(*) FROM telemetry_replay_receipts")[0][0].as<int>(), 0);
    db_->execSqlSync("ALTER TABLE device_telemetry ADD CONSTRAINT reject_test_data "
                     "CHECK (NOT (data ? 'temperature'))");
    EXPECT_THROW(await([&](auto done, auto fail) {
        repository.create(1, data, fingerprint, done, fail);
    }), std::runtime_error);
    EXPECT_EQ(db_->execSqlSync("SELECT count(*) FROM telemetry_replay_receipts")[0][0].as<int>(), 0);
    EXPECT_EQ(db_->execSqlSync("SELECT count(*) FROM device_telemetry")[0][0].as<int>(), 0);
    db_->execSqlSync("ALTER TABLE device_telemetry DROP CONSTRAINT reject_test_data");
    const auto saved = await([&](auto done, auto fail) {
        repository.create(1, data, fingerprint, done, fail);
    });
    ASSERT_EQ(saved.size(), 1u);
    EXPECT_FALSE(saved[0]["replayed"].as<bool>());
}

TEST_F(TelemetryRepositoryTest, ConcurrentClaimsInsertOnlyOneMeasurement)
{
    TelemetryRepository repository(db_);
    Json::Value data;
    data["temperature"] = 23.5;
    std::vector<std::future<Result>> requests;
    for (int i = 0; i < 8; ++i)
    {
        auto promise = std::make_shared<std::promise<Result>>();
        requests.push_back(promise->get_future());
        repository.create(1, data, std::string(64, 'd'),
            [promise](const Result &rows) { promise->set_value(rows); },
            [promise](const drogon::orm::DrogonDbException &) {
                promise->set_exception(std::make_exception_ptr(std::runtime_error("claim failed")));
            });
    }
    int accepted = 0, replays = 0;
    for (auto &request : requests)
    {
        ASSERT_EQ(request.wait_for(std::chrono::seconds(10)), std::future_status::ready);
        const auto result = request.get();
        ASSERT_EQ(result.size(), 1u);
        if (result[0]["replayed"].as<bool>()) ++replays;
        else ++accepted;
    }
    EXPECT_EQ(accepted, 1);
    EXPECT_EQ(replays, 7);
    EXPECT_EQ(db_->execSqlSync("SELECT count(*) FROM device_telemetry")[0][0].as<int>(), 1);
    EXPECT_EQ(db_->execSqlSync("SELECT count(*) FROM telemetry_replay_receipts")[0][0].as<int>(), 1);
}

TEST_F(TelemetryRepositoryTest, ConcurrentMeasurementsHaveCommittedPredecessors)
{
    TelemetryRepository repository(db_);
    otherDb_ = drogon::orm::DbClient::newPgClient(connectionInfo_, 1);
    otherDb_->setTimeout(5);
    TelemetryRepository secondCore(otherDb_);
    Json::Value seed;
    seed["sequence"] = 0;
    ASSERT_EQ(await([&](auto done, auto fail) { repository.create(1, seed, done, fail); }).size(), 1u);
    // Force overlap in the old single-statement implementation: both snapshots
    // would read the seed before either slow INSERT commits.
    db_->execSqlSync("CREATE FUNCTION slow_sample() RETURNS trigger LANGUAGE plpgsql AS $$ "
                     "BEGIN PERFORM pg_sleep(0.02); RETURN NEW; END $$");
    db_->execSqlSync("CREATE TRIGGER slow_sample BEFORE INSERT ON device_telemetry "
                     "FOR EACH ROW EXECUTE FUNCTION slow_sample()");
    std::vector<std::future<Result>> requests;
    for (int i = 1; i <= 8; ++i)
    {
        Json::Value data; data["sequence"] = i;
        auto promise = std::make_shared<std::promise<Result>>();
        requests.push_back(promise->get_future());
        (i % 2 ? repository : secondCore).create(1, data,
            [promise](const Result &rows) { promise->set_value(rows); },
            [promise](const drogon::orm::DrogonDbException &) {
                promise->set_exception(std::make_exception_ptr(std::runtime_error("insert failed")));
            });
    }
    std::map<long long, std::pair<int, int>> chain;
    for (auto &request : requests)
    {
        ASSERT_EQ(request.wait_for(std::chrono::seconds(10)), std::future_status::ready);
        const auto rows = request.get();
        ASSERT_EQ(rows.size(), 1u);
        Json::CharReaderBuilder reader;
        Json::Value data, previous;
        std::string errors;
        std::istringstream currentJson(rows[0]["data"].as<std::string>());
        std::istringstream previousJson(rows[0]["previous_data"].as<std::string>());
        ASSERT_TRUE(Json::parseFromStream(reader, currentJson, &data, &errors));
        ASSERT_TRUE(Json::parseFromStream(reader, previousJson, &previous, &errors));
        chain.emplace(rows[0]["id"].as<long long>(),
                      std::make_pair(data["sequence"].asInt(), previous["sequence"].asInt()));
    }
    ASSERT_EQ(chain.size(), 8u);
    int last = 0;
    for (const auto &[id, values] : chain)
    {
        EXPECT_EQ(values.second, last) << "measurement " << id << " skipped its predecessor";
        last = values.first;
    }
}

TEST_F(TelemetryRepositoryTest, CommitFailureDoesNotReturnSuccessOrConsumeReceipt)
{
    db_->execSqlSync("CREATE FUNCTION reject_sample_commit() RETURNS trigger LANGUAGE plpgsql AS $$ "
                     "BEGIN RAISE EXCEPTION 'test deferred insert failure'; END $$");
    db_->execSqlSync("CREATE CONSTRAINT TRIGGER reject_sample_commit AFTER INSERT ON device_telemetry "
                     "DEFERRABLE INITIALLY DEFERRED FOR EACH ROW EXECUTE FUNCTION reject_sample_commit()");
    TelemetryRepository repository(db_);
    Json::Value data; data["temperature"] = 23.5;
    const std::string fingerprint(64, 'e');
    EXPECT_THROW(await([&](auto done, auto fail) {
        repository.create(1, data, fingerprint, done, fail);
    }), std::runtime_error);
    EXPECT_EQ(db_->execSqlSync("SELECT count(*) FROM device_telemetry")[0][0].as<int>(), 0);
    EXPECT_EQ(db_->execSqlSync("SELECT count(*) FROM telemetry_replay_receipts")[0][0].as<int>(), 0);
    db_->execSqlSync("DROP TRIGGER reject_sample_commit ON device_telemetry");
    const auto saved = await([&](auto done, auto fail) {
        repository.create(1, data, fingerprint, done, fail);
    });
    ASSERT_EQ(saved.size(), 1u);
    EXPECT_FALSE(saved[0]["replayed"].as<bool>());
}

TEST_F(TelemetryRepositoryTest, RefreshesSnapshotAfterLockAndDoesNotLockOtherDevices)
{
    db_->execSqlSync("INSERT INTO device_telemetry(device_id,user_id,data) VALUES(1,1,'{\"sequence\":0}')");
    db_->execSqlSync("INSERT INTO devices VALUES(2,'other sensor',true)");
    db_->execSqlSync("INSERT INTO user_devices VALUES(2,1)");
    auto blocker = db_->newTransaction();
    blocker->execSqlSync("SELECT pg_advisory_xact_lock(1229935666, hashint8(1::bigint))");
    otherDb_ = drogon::orm::DbClient::newPgClient(connectionInfo_, 1);
    otherDb_->setTimeout(5);
    otherDb_->execSqlSync("SET SESSION CHARACTERISTICS AS TRANSACTION ISOLATION LEVEL REPEATABLE READ");
    const int waitingPid = otherDb_->execSqlSync("SELECT pg_backend_pid()")[0][0].as<int>();
    TelemetryRepository waiting(otherDb_);
    auto promise = std::make_shared<std::promise<Result>>();
    auto future = promise->get_future();
    Json::Value next; next["sequence"] = 2;
    waiting.create(1, next,
        [promise](const Result &rows) { promise->set_value(rows); },
        [promise](const drogon::orm::DrogonDbException &) {
            promise->set_exception(std::make_exception_ptr(std::runtime_error("insert failed")));
        });
    bool blocked = false;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    do {
        blocked = db_->execSqlSync("SELECT cardinality(pg_blocking_pids($1::integer))>0", waitingPid)[0][0].as<bool>();
        if (!blocked) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    } while (!blocked && std::chrono::steady_clock::now() < deadline);
    ASSERT_TRUE(blocked);
    // Another device must remain writable while the first device's lock is held.
    TelemetryRepository independent(db_);
    const auto other = await([&](auto done, auto fail) { independent.create(2, next, done, fail); });
    ASSERT_EQ(other.size(), 1u);
    EXPECT_EQ(other[0]["device_id"].as<long long>(), 2);
    db_->execSqlSync("INSERT INTO device_telemetry(device_id,user_id,data) VALUES(1,1,'{\"sequence\":1}')");
    blocker.reset();  // Commit releases the lock, after the predecessor was committed.
    ASSERT_EQ(future.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    const auto rows = future.get();
    ASSERT_EQ(rows.size(), 1u);
    Json::Value previous;
    Json::CharReaderBuilder reader;
    std::string errors;
    std::istringstream json(rows[0]["previous_data"].as<std::string>());
    ASSERT_TRUE(Json::parseFromStream(reader, json, &previous, &errors));
    EXPECT_EQ(previous["sequence"].asInt(), 1);
}
