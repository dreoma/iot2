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
    Json::StreamWriterBuilder builder;
    const auto dataJson = Json::writeString(builder, data);
    db_->execSqlAsync(
        // Предыдущее измерение читается в том же SQL snapshot, что и вставка.
        "WITH owner AS (SELECT user_id FROM user_devices WHERE device_id=$1), "
        "previous AS (SELECT data FROM device_telemetry WHERE device_id=$1 "
        "AND user_id=(SELECT user_id FROM owner) "
        "ORDER BY received_at DESC, id DESC LIMIT 1), saved AS ("
        // Владельца определяет БД по device_id; клиент не может подставить user_id.
        "INSERT INTO device_telemetry (device_id, user_id, data) "
        "SELECT $1, user_id, $2::jsonb FROM owner "
        "RETURNING id, device_id, user_id, data, received_at) "
        "SELECT s.*, COALESCE((SELECT data FROM previous), '{}'::jsonb) AS previous_data, "
        "d.notifications_enabled, d.name AS device_name, u.telegram_id, u.mail "
        "FROM saved s JOIN devices d ON d.id=s.device_id "
        "JOIN users u ON u.id=s.user_id",
        std::move(onSuccess), std::move(onFailure), deviceId, dataJson);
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
