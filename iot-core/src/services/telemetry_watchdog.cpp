#include "telemetry_watchdog.h"
#include "NotificationService.h"
#include <trantor/utils/Logger.h>

using namespace drogon::orm;

void checkTelemetrySilence(const DbClientPtr &mainDb, const DbClientPtr &rulesDb,
                           const std::shared_ptr<NotificationService> &notifications)
{
    mainDb->execSqlAsync(R"SQL(
        SELECT COALESCE(jsonb_agg(jsonb_build_object(
            'device_id', d.id, 'user_id', u.id, 'telegram_id', u.telegram_id,
            'offline_since', COALESCE(latest.received_at, d.created_at),
            'context', jsonb_build_object(
                'type', 'telemetry_silence',
                'occurred_at', COALESCE(latest.received_at, d.created_at) + interval '10 minutes',
                'device', jsonb_build_object('id', d.id, 'name', d.name),
                'user', jsonb_build_object('id', u.id, 'mail', u.mail, 'telegram_id', u.telegram_id)
            )
        )), '[]'::jsonb) AS candidates
        FROM devices d
        JOIN user_devices ud ON ud.device_id = d.id
        JOIN users u ON u.id = ud.user_id
        LEFT JOIN LATERAL (
            SELECT received_at
            FROM device_telemetry
            WHERE device_id = d.id AND user_id = u.id
            ORDER BY received_at DESC LIMIT 1
        ) latest ON true
        WHERE d.notifications_enabled
          AND COALESCE(latest.received_at, d.created_at) <= statement_timestamp() - interval '10 minutes'
    )SQL", [rulesDb, notifications](const Result &rows) {
        const auto candidates = rows[0]["candidates"].as<std::string>();
        if (candidates == "[]") return;
        rulesDb->execSqlAsync(R"SQL(
            WITH inserted AS (
                INSERT INTO notifications(device_id, user_id, telegram_id, message,
                                          current_value, context, offline_since)
                SELECT device_id, user_id, telegram_id,
                       'Устройство не отправляет телеметрию уже 10 минут.',
                       'null'::jsonb, context, offline_since
                FROM jsonb_to_recordset($1::jsonb) AS candidates(
                    device_id bigint, user_id bigint, telegram_id bigint,
                    context jsonb, offline_since timestamptz)
                ON CONFLICT (device_id, user_id, offline_since) WHERE offline_since IS NOT NULL
                DO NOTHING RETURNING id
            )
            INSERT INTO notification_deliveries(notification_id, channel)
            SELECT i.id, c.channel FROM inserted i
                CROSS JOIN (VALUES ('telegram'), ('email')) AS c(channel)
            RETURNING notification_id
        )SQL", [notifications](const Result &deliveries) {
            if (!deliveries.empty()) notifications->wake();
        }, [](const DrogonDbException &) { LOG_WARN << "Could not enqueue telemetry silence alerts"; },
        candidates);
    }, [](const DrogonDbException &) { LOG_WARN << "Could not check for telemetry silence"; });
}
