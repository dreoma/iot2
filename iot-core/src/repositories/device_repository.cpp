#include "device_repository.h"

#include <utility>
#include <json/writer.h>

using namespace drogon::orm;

namespace
{
// Один запрос возвращает устройство, владельца и последние 100 измерений.
constexpr const char *kDevicesWithTelemetry = R"SQL(
SELECT d.id, d.name, d.notifications_enabled, d.api_protocol, d.telemetry_fields, ud.user_id,
       (d.ingress_token_digest IS NOT NULL) AS credentials_configured,
       COALESCE(
           json_agg(
               json_build_object('id', t.id, 'user_id', t.user_id, 'data', t.data, 'received_at', t.received_at)
               ORDER BY t.received_at DESC, t.id DESC
           ) FILTER (WHERE t.id IS NOT NULL),
           '[]'::json
       ) AS telemetry
FROM devices d
JOIN user_devices ud ON ud.device_id = d.id
LEFT JOIN LATERAL (
    SELECT id, user_id, data, received_at
    FROM device_telemetry
    WHERE device_id = d.id AND user_id = ud.user_id
    ORDER BY received_at DESC, id DESC
    LIMIT 100
) t ON TRUE
)SQL";
}  // namespace

DeviceRepository::DeviceRepository(DbClientPtr db) : db_(std::move(db))
{
}

void DeviceRepository::create(const std::string &name,
                              bool notificationsEnabled,
                              long long userId,
                              Success onSuccess,
                              Failure onFailure,
                              const std::string &apiProtocol, const Json::Value &fields,
                              const std::string &credentialDigest)
{
    // CTE создаёт устройство и связь с владельцем как одну атомарную операцию.
    db_->execSqlAsync(
        "WITH new_device AS ("
        "  INSERT INTO devices (name, notifications_enabled, api_protocol, telemetry_fields, ingress_token_digest) "
        "VALUES ($1, $2, $4, $5::jsonb, NULLIF($6,'')) RETURNING id, name, notifications_enabled, api_protocol, telemetry_fields, ingress_token_digest"
        "), owner AS ("
        "  INSERT INTO user_devices (user_id, device_id) SELECT $3, id FROM new_device RETURNING user_id, device_id"
        ") SELECT d.id, d.name, d.notifications_enabled, d.api_protocol, d.telemetry_fields, o.user_id, "
        "(d.ingress_token_digest IS NOT NULL) AS credentials_configured, '[]'::json AS telemetry "
        "FROM new_device d JOIN owner o ON o.device_id = d.id",
        std::move(onSuccess), std::move(onFailure), name, notificationsEnabled, userId,
        apiProtocol, Json::writeString(Json::StreamWriterBuilder(), fields), credentialDigest);
}

void DeviceRepository::findAll(long long userId, Success onSuccess, Failure onFailure, int limit, int offset)
{
    db_->execSqlAsync(std::string(kDevicesWithTelemetry) +
                          " WHERE ud.user_id = $1 GROUP BY d.id, ud.user_id ORDER BY d.id LIMIT $2 OFFSET $3",
                      std::move(onSuccess), std::move(onFailure), userId, static_cast<long long>(limit), static_cast<long long>(offset));
}

void DeviceRepository::findById(long long deviceId, long long userId, Success onSuccess, Failure onFailure)
{
    db_->execSqlAsync(std::string(kDevicesWithTelemetry) +
                          " WHERE d.id = $1 AND ud.user_id = $2 GROUP BY d.id, ud.user_id",
                      std::move(onSuccess), std::move(onFailure), deviceId, userId);
}

void DeviceRepository::update(long long deviceId,
                              const std::string &name,
                              bool notificationsEnabled,
                              long long userId,
                              Success onSuccess,
                              Failure onFailure, const Json::Value &configuration)
{
    db_->execSqlAsync(
        "UPDATE devices d SET name = $2, notifications_enabled = $3, "
        "api_protocol = COALESCE($5::jsonb->>'api_protocol', d.api_protocol), "
        "telemetry_fields = COALESCE($5::jsonb->'telemetry_fields', d.telemetry_fields) FROM user_devices ud "
        "WHERE d.id = $1 AND ud.device_id = d.id AND ud.user_id = $4 "
        "RETURNING d.id, d.name, d.notifications_enabled, d.api_protocol, d.telemetry_fields, ud.user_id, "
        "(d.ingress_token_digest IS NOT NULL) AS credentials_configured, '[]'::json AS telemetry",
        std::move(onSuccess), std::move(onFailure), deviceId, name, notificationsEnabled, userId,
        Json::writeString(Json::StreamWriterBuilder(), configuration));
}

void DeviceRepository::remove(long long deviceId, long long userId, Success onSuccess, Failure onFailure)
{
    db_->execSqlAsync("DELETE FROM devices d USING user_devices ud "
                      "WHERE d.id = $1 AND ud.device_id = d.id AND ud.user_id = $2 RETURNING d.id",
                      std::move(onSuccess), std::move(onFailure), deviceId, userId);
}

void DeviceRepository::findIngressConfig(long long deviceId, Success onSuccess, Failure onFailure)
{
    db_->execSqlAsync("SELECT telemetry_fields, ingress_token_digest FROM devices WHERE id=$1",
        std::move(onSuccess), std::move(onFailure), deviceId);
}

void DeviceRepository::setCredential(long long deviceId, long long userId,
                                     const std::string &digest, Success onSuccess, Failure onFailure)
{
    db_->execSqlAsync("UPDATE devices d SET ingress_token_digest=NULLIF($3,'') "
                      "FROM user_devices ud WHERE d.id=$1 AND ud.device_id=d.id AND ud.user_id=$2 "
                      "RETURNING d.id", std::move(onSuccess), std::move(onFailure), deviceId, userId, digest);
}
