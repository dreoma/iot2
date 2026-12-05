#include <gtest/gtest.h>
#include "repositories/user_repository.h"

#include <chrono>
#include <cstdlib>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

using drogon::orm::DbClient;
using drogon::orm::DbClientPtr;
using drogon::orm::DrogonDbException;
using drogon::orm::Result;
using namespace std::chrono_literals;

namespace
{
class UserRepositoryTest : public testing::Test
{
  protected:
    void SetUp() override
    {
        const auto *connection = std::getenv("IOT_TEST_PG_CONN");
        if (!connection)
            GTEST_SKIP() << "Set IOT_TEST_PG_CONN to an isolated test PostgreSQL";
        connection_ = connection;
        admin_ = DbClient::newPgClient(connection_ + " connect_timeout=3", 1);
        admin_->setTimeout(10);
        schema_ = "iot_user_test_" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count());
        admin_->execSqlSync("CREATE SCHEMA " + schema_);
        db_ = connect();
        actor_ = connect();
        writer_ = connect();
        repository_ = std::make_unique<UserRepository>(db_);
        repositoryPid_ = pid(db_);
        actorPid_ = pid(actor_);
        writerPid_ = pid(writer_);

        // Самостоятельная схема: реальные направления FK из core, без TimescaleDB.
        db_->execSqlSync(R"SQL(
            CREATE TABLE users (
                id bigserial PRIMARY KEY, mail varchar(255) NOT NULL UNIQUE,
                telegram_id bigint NOT NULL UNIQUE, password_hash text,
                session_digest text UNIQUE, session_expires_at timestamptz
            )
        )SQL");
        db_->execSqlSync(R"SQL(
            CREATE TABLE devices (
                id bigserial PRIMARY KEY, name varchar(200) NOT NULL,
                notifications_enabled boolean NOT NULL DEFAULT true
            )
        )SQL");
        db_->execSqlSync(R"SQL(
            CREATE TABLE user_devices (
                user_id bigint NOT NULL REFERENCES users(id) ON DELETE CASCADE,
                device_id bigint NOT NULL UNIQUE REFERENCES devices(id) ON DELETE CASCADE,
                PRIMARY KEY(user_id, device_id)
            )
        )SQL");
        db_->execSqlSync(R"SQL(
            CREATE TABLE device_telemetry (
                id bigserial, device_id bigint NOT NULL REFERENCES devices(id) ON DELETE CASCADE,
                user_id bigint REFERENCES users(id) ON DELETE SET NULL,
                data jsonb NOT NULL DEFAULT '{}', received_at timestamptz NOT NULL DEFAULT now(),
                PRIMARY KEY(id, received_at)
            )
        )SQL");
        db_->execSqlSync("INSERT INTO users(id,mail,telegram_id,password_hash,session_digest,session_expires_at) "
                         "VALUES (1,'one@example.com',1,'hash1','digest1',now()+interval '1 hour'),"
                         "(2,'two@example.com',2,'hash2','digest2',now()+interval '1 hour')");
        db_->execSqlSync("INSERT INTO devices(id,name) VALUES (1,'one'),(2,'two'),(3,'other'),(4,'old orphan')");
        db_->execSqlSync("INSERT INTO user_devices VALUES (1,1),(1,2),(2,3)");
        db_->execSqlSync("INSERT INTO device_telemetry(id,device_id,user_id) "
                         "VALUES (1,1,1),(2,2,NULL),(3,3,2),(4,3,1),(5,4,NULL)");
    }

    void TearDown() override
    {
        // Освобождаем тестовые блокировки даже после ASSERT/исключения в тесте.
        if (actor_) actor_->execSqlSync("ROLLBACK");
        if (writer_) writer_->execSqlSync("ROLLBACK");
        if (db_) db_->execSqlSync("SELECT 1"); // Дождаться также автоматического rollback Drogon.
        // Drain DB callbacks before releasing main-thread ownership. A sync
        // result can arrive before its callback's final shared_ptr is released.
        if (db_) db_->closeAll();
        if (actor_) actor_->closeAll();
        if (writer_) writer_->closeAll();
        repository_.reset();
        db_.reset();
        actor_.reset();
        writer_.reset();
        if (admin_ && !schema_.empty())
            admin_->execSqlSync("DROP SCHEMA " + schema_ + " CASCADE");
        if (admin_) admin_->closeAll();
    }

    DbClientPtr connect()
    {
        auto client = DbClient::newPgClient(connection_ + " connect_timeout=3 options='-c search_path=" +
                                           schema_ + " -c statement_timeout=8000'", 1);
        client->setTimeout(10);
        return client;
    }

    int pid(const DbClientPtr &client)
    {
        return client->execSqlSync("SELECT pg_backend_pid() AS pid")[0]["pid"].as<int>();
    }

    template <typename Start>
    std::future<Result> start(Start operation)
    {
        auto promise = std::make_shared<std::promise<Result>>();
        auto future = promise->get_future();
        operation([promise](const Result &rows) { promise->set_value(rows); },
                  [promise](const DrogonDbException &error) {
                      promise->set_exception(std::make_exception_ptr(std::runtime_error(error.base().what())));
                  });
        return future;
    }

    Result finish(std::future<Result> &future)
    {
        if (future.wait_for(10s) != std::future_status::ready)
            throw std::runtime_error("Repository operation timed out");
        return future.get();
    }

    std::future<Result> remove(long long id = 1)
    {
        return start([&](auto done, auto fail) { repository_->remove(id, done, fail); });
    }

    bool blockedBy(int waiting, int blocking)
    {
        const auto deadline = std::chrono::steady_clock::now() + 4s;
        do
        {
            const auto rows = admin_->execSqlSync(
                "SELECT $2::integer=ANY(pg_blocking_pids($1::integer)) AS blocked", waiting, blocking);
            if (rows[0]["blocked"].as<bool>()) return true;
            std::this_thread::sleep_for(10ms);
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    }

    long long count(const std::string &table)
    {
        return db_->execSqlSync("SELECT count(*) AS n FROM " + table)[0]["n"].as<long long>();
    }

    void expectIntact()
    {
        EXPECT_EQ(count("users"), 2);
        EXPECT_EQ(count("devices"), 4);
        EXPECT_EQ(count("user_devices"), 3);
        EXPECT_EQ(count("device_telemetry"), 5);
        EXPECT_EQ(db_->execSqlSync("SELECT session_digest FROM users WHERE id=1")
                      [0]["session_digest"].as<std::string>(), "digest1");
    }

    // Останавливаем DELETE после захвата строки владения, внутри BEFORE DELETE.
    void gateDeviceDeletion()
    {
        actor_->execSqlSync("BEGIN");
        actor_->execSqlSync("SELECT pg_advisory_xact_lock($1::integer,1)", actorPid_);
        db_->execSqlSync("CREATE FUNCTION gate_delete() RETURNS trigger LANGUAGE plpgsql AS $$ BEGIN "
                         "IF OLD.id=1 THEN PERFORM pg_advisory_xact_lock(" + std::to_string(actorPid_) +
                         ",1); END IF; RETURN OLD; END $$");
        db_->execSqlSync("CREATE TRIGGER gate_delete BEFORE DELETE ON devices "
                         "FOR EACH ROW EXECUTE FUNCTION gate_delete()");
    }

    DbClientPtr admin_, db_, actor_, writer_;
    std::unique_ptr<UserRepository> repository_;
    std::string connection_, schema_;
    int repositoryPid_{}, actorPid_{}, writerPid_{};
};

TEST_F(UserRepositoryTest, DeletesOnlyCurrentDevicesAndCascadesAtomically)
{
    auto future = remove();
    const auto rows = finish(future);
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_EQ(rows[0]["id"].as<long long>(), 1);
    // Независимое соединение видит COMMIT уже к моменту success callback.
    EXPECT_EQ(actor_->execSqlSync("SELECT count(*) AS n FROM users WHERE id=1")[0]["n"].as<int>(), 0);
    EXPECT_EQ(count("users"), 1);
    EXPECT_EQ(count("devices"), 2); // Чужое устройство и старый orphan сохраняются.
    EXPECT_EQ(count("user_devices"), 1);
    EXPECT_EQ(count("device_telemetry"), 3);
    const auto history = db_->execSqlSync("SELECT user_id FROM device_telemetry WHERE id=4");
    ASSERT_EQ(history.size(), 1u);
    EXPECT_TRUE(history[0]["user_id"].isNull());
    EXPECT_EQ(db_->execSqlSync("SELECT user_id FROM user_devices WHERE device_id=3")[0]["user_id"].as<int>(), 2);
    auto session = start([&](auto done, auto fail) { repository_->sessionCredentials("digest1", done, fail); });
    EXPECT_TRUE(finish(session).empty());
    auto otherSession = start([&](auto done, auto fail) { repository_->sessionCredentials("digest2", done, fail); });
    ASSERT_EQ(finish(otherSession).size(), 1u);
    auto repeated = remove();
    EXPECT_TRUE(finish(repeated).empty());
}

TEST_F(UserRepositoryTest, MissingUserDoesNotCleanExistingOrphans)
{
    auto future = remove(999);
    EXPECT_TRUE(finish(future).empty());
    expectIntact();
}

TEST_F(UserRepositoryTest, UserWithoutDevicesCanBeDeleted)
{
    db_->execSqlSync("INSERT INTO users(id,mail,telegram_id) VALUES (3,'three@example.com',3)");
    auto future = remove(3);
    ASSERT_EQ(finish(future).size(), 1u);
    expectIntact();
}

TEST_F(UserRepositoryTest, DeviceCascadeFailureRollsBackUserAndAllDevices)
{
    db_->execSqlSync("CREATE TABLE retained_device(device_id bigint REFERENCES devices(id) ON DELETE RESTRICT)");
    db_->execSqlSync("INSERT INTO retained_device VALUES (2)");
    auto future = remove();
    EXPECT_THROW(finish(future), std::runtime_error);
    expectIntact();
}

TEST_F(UserRepositoryTest, UserDeleteFailureRestoresAlreadyDeletedDevicesAndTelemetry)
{
    db_->execSqlSync("CREATE FUNCTION reject_delete() RETURNS trigger LANGUAGE plpgsql AS $$ "
                     "BEGIN RAISE EXCEPTION 'test user delete failure'; END $$");
    db_->execSqlSync("CREATE TRIGGER reject_delete BEFORE DELETE ON users "
                     "FOR EACH ROW EXECUTE FUNCTION reject_delete()");
    auto future = remove();
    EXPECT_THROW(finish(future), std::runtime_error);
    expectIntact();
}

TEST_F(UserRepositoryTest, CommitFailureReportsFailureAndRestoresEverything)
{
    db_->execSqlSync("CREATE FUNCTION reject_commit() RETURNS trigger LANGUAGE plpgsql AS $$ "
                     "BEGIN RAISE EXCEPTION 'test deferred failure'; END $$");
    db_->execSqlSync("CREATE CONSTRAINT TRIGGER reject_commit AFTER DELETE ON users "
                     "DEFERRABLE INITIALLY DEFERRED FOR EACH ROW EXECUTE FUNCTION reject_commit()");
    auto future = remove();
    EXPECT_THROW(finish(future), std::runtime_error);
    expectIntact();
}

TEST_F(UserRepositoryTest, TransferAwayCommittedWhileDeletingPreservesNewOwnersDevice)
{
    actor_->execSqlSync("BEGIN");
    actor_->execSqlSync("UPDATE user_devices SET user_id=2 WHERE device_id=1");
    auto future = remove();
    ASSERT_TRUE(blockedBy(repositoryPid_, actorPid_));
    actor_->execSqlSync("COMMIT");
    ASSERT_EQ(finish(future).size(), 1u);
    EXPECT_EQ(count("devices"), 3);
    EXPECT_EQ(db_->execSqlSync("SELECT user_id FROM user_devices WHERE device_id=1")[0]["user_id"].as<int>(), 2);
    EXPECT_EQ(count("device_telemetry WHERE device_id=1"), 1);
}

TEST_F(UserRepositoryTest, CreateCommittedWhileWaitingForUserLockIsAlsoDeleted)
{
    // Проверяем свежий snapshot даже при другой изоляции по умолчанию.
    db_->execSqlSync("SET default_transaction_isolation='repeatable read'");
    actor_->execSqlSync("BEGIN");
    actor_->execSqlSync("INSERT INTO devices(id,name) VALUES (10,'concurrent')");
    actor_->execSqlSync("INSERT INTO user_devices VALUES (1,10)");
    auto future = remove();
    ASSERT_TRUE(blockedBy(repositoryPid_, actorPid_));
    actor_->execSqlSync("COMMIT");
    ASSERT_EQ(finish(future).size(), 1u);
    EXPECT_EQ(count("devices"), 2);
    EXPECT_EQ(count("user_devices"), 1);
}

TEST_F(UserRepositoryTest, TransferToUserCommittedWhileWaitingIsAlsoDeleted)
{
    actor_->execSqlSync("BEGIN");
    actor_->execSqlSync("UPDATE user_devices SET user_id=1 WHERE device_id=3");
    auto future = remove();
    ASSERT_TRUE(blockedBy(repositoryPid_, actorPid_));
    actor_->execSqlSync("COMMIT");
    ASSERT_EQ(finish(future).size(), 1u);
    EXPECT_EQ(count("devices"), 1); // Только исторический orphan.
    EXPECT_EQ(count("user_devices"), 0);
}

TEST_F(UserRepositoryTest, CreateAfterUserLockFailsWithoutLeavingOrphan)
{
    gateDeviceDeletion();
    auto future = remove();
    ASSERT_TRUE(blockedBy(repositoryPid_, actorPid_));
    auto creation = writer_->execSqlAsyncFuture(R"SQL(
        WITH created AS (INSERT INTO devices(id,name) VALUES (10,'late') RETURNING id)
        INSERT INTO user_devices SELECT 1,id FROM created
    )SQL");
    ASSERT_TRUE(blockedBy(writerPid_, repositoryPid_));
    actor_->execSqlSync("COMMIT");
    ASSERT_EQ(finish(future).size(), 1u);
    // PgBatch and non-batch Drogon versions expose different exception subtypes.
    EXPECT_THROW(finish(creation), drogon::orm::DrogonDbException);
    EXPECT_EQ(count("devices"), 2);
    EXPECT_EQ(count("user_devices"), 1);
}

TEST_F(UserRepositoryTest, TransferAfterOwnershipLockCannotRescueDeletedDevice)
{
    gateDeviceDeletion();
    auto future = remove();
    ASSERT_TRUE(blockedBy(repositoryPid_, actorPid_));
    auto transfer = writer_->execSqlAsyncFuture(
        "UPDATE user_devices SET user_id=2 WHERE device_id=1 RETURNING device_id");
    ASSERT_TRUE(blockedBy(writerPid_, repositoryPid_));
    actor_->execSqlSync("COMMIT");
    ASSERT_EQ(finish(future).size(), 1u);
    EXPECT_TRUE(finish(transfer).empty());
    EXPECT_EQ(count("devices"), 2);
    EXPECT_EQ(count("user_devices"), 1);
}

TEST_F(UserRepositoryTest, TransferToLockedUserFailsAndKeepsOtherOwnersDevice)
{
    gateDeviceDeletion();
    auto future = remove();
    ASSERT_TRUE(blockedBy(repositoryPid_, actorPid_));
    auto transfer = writer_->execSqlAsyncFuture("UPDATE user_devices SET user_id=1 WHERE device_id=3");
    ASSERT_TRUE(blockedBy(writerPid_, repositoryPid_));
    actor_->execSqlSync("COMMIT");
    ASSERT_EQ(finish(future).size(), 1u);
    EXPECT_THROW(finish(transfer), drogon::orm::DrogonDbException);
    EXPECT_EQ(count("devices"), 2);
    EXPECT_EQ(db_->execSqlSync("SELECT user_id FROM user_devices WHERE device_id=3")[0]["user_id"].as<int>(), 2);
}
} // namespace
