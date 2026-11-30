#include "device_repository.h"

#include <utility>

using namespace drogon::orm;

namespace
{
// Один запрос возвращает устройство, владельца и последние 100 измерений.
constexpr const char *kDevicesWithTelemetry = R"SQL(
SELECT d.id, d.name, d.notifications_enabled, ud.user_id,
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
                              Failure onFailure)
{
    // CTE создаёт устройство и связь с владельцем как одну атомарную операцию.
    db_->execSqlAsync(
        "WITH new_device AS ("
        "  INSERT INTO devices (name, notifications_enabled) VALUES ($1, $2) RETURNING id, name, notifications_enabled"
        "), owner AS ("
        "  INSERT INTO user_devices (user_id, device_id) SELECT $3, id FROM new_device RETURNING user_id, device_id"
        ") SELECT d.id, d.name, d.notifications_enabled, o.user_id, '[]'::json AS telemetry "
        "FROM new_device d JOIN owner o ON o.device_id = d.id",
        std::move(onSuccess), std::move(onFailure), name, notificationsEnabled, userId);
}

void DeviceRepository::findAll(Success onSuccess, Failure onFailure)
{
    db_->execSqlAsync(std::string(kDevicesWithTelemetry) +
                          " GROUP BY d.id, ud.user_id ORDER BY d.id",
                      std::move(onSuccess), std::move(onFailure));
}

void DeviceRepository::findById(long long deviceId, Success onSuccess, Failure onFailure)
{
    db_->execSqlAsync(std::string(kDevicesWithTelemetry) +
                          " WHERE d.id = $1 GROUP BY d.id, ud.user_id",
                      std::move(onSuccess), std::move(onFailure), deviceId);
}

void DeviceRepository::update(long long deviceId,
                              const std::string &name,
                              bool notificationsEnabled,
                              long long userId,
                              Success onSuccess,
                              Failure onFailure)
{
    db_->execSqlAsync(
        "WITH updated_device AS ("
        "  UPDATE devices SET name = $2, notifications_enabled = $3 WHERE id = $1 "
        "  RETURNING id, name, notifications_enabled"
        "), updated_owner AS ("
        "  UPDATE user_devices SET user_id = $4 WHERE device_id = $1 RETURNING user_id, device_id"
        ") SELECT d.id, d.name, d.notifications_enabled, o.user_id, '[]'::json AS telemetry "
        "FROM updated_device d JOIN updated_owner o ON o.device_id = d.id",
        std::move(onSuccess), std::move(onFailure), deviceId, name, notificationsEnabled, userId);
}

void DeviceRepository::remove(long long deviceId, Success onSuccess, Failure onFailure)
{
    db_->execSqlAsync("DELETE FROM devices WHERE id = $1 RETURNING id",
                      std::move(onSuccess), std::move(onFailure), deviceId);
}
