#include "telemetry_repository.h"

#include <json/writer.h>

#include <utility>

TelemetryRepository::TelemetryRepository(drogon::orm::DbClientPtr db) : db_(std::move(db))
{
}

void TelemetryRepository::create(long long deviceId,
                                 const Json::Value &data,
                                 Success onSuccess,
                                 Failure onFailure)
{
    create(deviceId, data, "", std::move(onSuccess), std::move(onFailure));
}

void TelemetryRepository::create(long long deviceId, const Json::Value &data,
                                 const std::string &fingerprint, Success onSuccess,
                                 Failure onFailure, const std::string &credentialDigest)
{
    Json::StreamWriterBuilder builder;
    const auto dataJson = Json::writeString(builder, data);
    db_->newTransactionAsync([deviceId, dataJson, fingerprint, credentialDigest, onSuccess = std::move(onSuccess),
                              onFailure = std::move(onFailure)](
                                 const std::shared_ptr<drogon::orm::Transaction> &transaction) {
        if (!transaction)
        {
            onFailure(drogon::orm::TimeoutError("No connection available for telemetry"));
            return;
        }
        transaction->execSqlAsync(
            "SET TRANSACTION ISOLATION LEVEL READ COMMITTED",
            [transaction, deviceId, dataJson, fingerprint, credentialDigest, onSuccess,
             onFailure](const drogon::orm::Result &) {
                // A transaction-scoped lock serializes ingestion across Core processes.
                // 1229935666 is the dedicated 'IOT2' advisory-lock namespace.
                // Hash collisions only serialize unrelated devices; they cannot mix data.
                // The following statement gets a NEW snapshot after waiting for the lock.
                transaction->execSqlAsync(
                    "SELECT pg_advisory_xact_lock(1229935666, hashint8($1::bigint))",
                    [transaction, deviceId, dataJson, fingerprint, credentialDigest, onSuccess,
                     onFailure](const drogon::orm::Result &) {
                        transaction->execSqlAsync(
                            // Lock credentials and ownership until COMMIT, including against rotation.
                            "WITH owner AS (SELECT ud.user_id FROM user_devices ud JOIN devices d "
                            "ON d.id=ud.device_id WHERE ud.device_id=$1 "
                            "AND ($4 = '' OR d.ingress_token_digest=$4) FOR SHARE OF ud,d), "
                            // The unique receipt serializes concurrent retries, including across
                            // core processes. No owner means no receipt. A failed telemetry INSERT
                            // rolls back the receipt too.
                            "receipt AS (INSERT INTO telemetry_replay_receipts (fingerprint) "
                            "SELECT decode($3, 'hex') FROM owner WHERE $3 <> '' "
                            "ON CONFLICT (fingerprint) DO NOTHING RETURNING fingerprint), "
                            "previous AS (SELECT data FROM device_telemetry WHERE device_id=$1 "
                            "AND user_id=(SELECT user_id FROM owner) "
                            // Sequence order, not a transaction start timestamp, defines the
                            // predecessor.
                            "ORDER BY id DESC LIMIT 1), saved AS ("
                            // Владельца определяет БД по device_id; клиент не может подставить
                            // user_id.
                            "INSERT INTO device_telemetry (device_id, user_id, data, received_at) "
                            "SELECT $1, user_id, $2::jsonb, clock_timestamp() FROM owner "
                            "WHERE $3 = '' OR EXISTS (SELECT 1 FROM receipt) "
                            "RETURNING id, device_id, user_id, data, received_at), "
                            "evaluation AS (INSERT INTO telemetry_rule_jobs "
                            "(telemetry_id,device_id,user_id,context) "
                            "SELECT s.id,s.device_id,s.user_id,jsonb_build_object("
                            "'id',s.id,'device_id',s.device_id,'user_id',s.user_id,'data',s.data,"
                            "'received_at',s.received_at,'device_name',d.name,'mail',COALESCE(u.mail,''),"
                            "'telegram_id',u.telegram_id,'notifications_enabled',d.notifications_enabled,"
                            "'previous_data',COALESCE((SELECT data FROM previous),'{}'::jsonb)) "
                            "FROM saved s JOIN devices d ON d.id=s.device_id JOIN users u ON u.id=s.user_id "
                            "WHERE d.notifications_enabled RETURNING telemetry_id,lease_token) "
                            "SELECT s.*, COALESCE((SELECT data FROM previous), '{}'::jsonb) AS "
                            "previous_data, "
                            "d.notifications_enabled, d.name AS device_name, u.telegram_id, "
                            "u.mail, (SELECT lease_token::text FROM evaluation WHERE telemetry_id=s.id) AS evaluation_lease, "
                            "(s.id IS NULL) AS replayed "
                            "FROM owner o JOIN devices d ON d.id=$1 "
                            "JOIN users u ON u.id=o.user_id LEFT JOIN saved s ON TRUE",
                            [transaction, onSuccess, onFailure](const drogon::orm::Result &rows) {
                                transaction->setCommitCallback(
                                    [rows, onSuccess, onFailure](bool committed) {
                                        if (committed)
                                            onSuccess(rows);
                                        else
                                            onFailure(drogon::orm::TransactionRollback(
                                                "Telemetry commit failed"));
                                    });
                            },
                            onFailure, deviceId, dataJson, fingerprint, credentialDigest);
                    },
                    onFailure, deviceId);
            },
            onFailure);
    });
}

void TelemetryRepository::list(long long deviceId, long long userId, const std::string &from,
                               const std::string &to, int limit, int offset,
                               Success onSuccess, Failure onFailure)
{
    db_->execSqlAsync(
        "SELECT id, device_id, user_id, data, received_at "
        "FROM device_telemetry WHERE device_id=$1 "
        "AND user_id=$6 AND EXISTS (SELECT 1 FROM user_devices WHERE device_id=$1 AND user_id=$6) "
        "AND received_at >= COALESCE(NULLIF($2, '')::timestamptz, '-infinity'::timestamptz) "
        "AND received_at < COALESCE(NULLIF($3, '')::timestamptz, 'infinity'::timestamptz) "
        "ORDER BY received_at DESC, id DESC LIMIT $4::integer OFFSET $5::integer",
        std::move(onSuccess), std::move(onFailure), deviceId, from, to, limit, offset, userId);
}

void TelemetryRepository::aggregateTemperature(long long deviceId,
                                               long long userId,
                                               const std::string &from,
                                               const std::string &to, int limit,
                                               Success onSuccess, Failure onFailure)
{
    db_->execSqlAsync(
        "SELECT device_id, time_bucket('10 minutes', received_at) AS bucket, "
        "AVG((data->>'temperature')::double precision) AS temperature_avg, "
        "MIN((data->>'temperature')::double precision) AS temperature_min, "
        "MAX((data->>'temperature')::double precision) AS temperature_max, COUNT(*) AS sample_count "
        "FROM device_telemetry WHERE device_id=$1 "
        "AND user_id=$5 AND EXISTS (SELECT 1 FROM user_devices WHERE device_id=$1 AND user_id=$5) "
        "AND received_at >= COALESCE(NULLIF($2, '')::timestamptz, '-infinity'::timestamptz) "
        "AND received_at < COALESCE(NULLIF($3, '')::timestamptz, 'infinity'::timestamptz) "
        "AND jsonb_typeof(data->'temperature')='number' "
        "GROUP BY device_id, bucket "
        "ORDER BY bucket DESC LIMIT $4::integer",
        std::move(onSuccess), std::move(onFailure), deviceId, from, to, limit, userId);
}
