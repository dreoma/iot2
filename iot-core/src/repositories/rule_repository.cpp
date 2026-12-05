#include "rule_repository.h"

#include <optional>
#include <sstream>
#include <utility>

using namespace drogon;
using namespace drogon::orm;

Json::Value ruleJson(const Row &row)
{
    Json::Value result;
    Json::CharReaderBuilder reader;
    std::string errors;
    std::istringstream stream(row["body"].as<std::string>());
    if (!Json::parseFromStream(reader, stream, &result, &errors))
        throw std::runtime_error("invalid database JSON");
    return result;
}

void RuleRepository::save(long long id, long long userId, const Json::Value &rule,
                          Success done, Failure fail) const
{
    std::optional<int> interval;
    if (rule.isMember("notification_interval_seconds"))
        interval = rule["notification_interval_seconds"].asInt();

    // Старые клиенты могут обновлять правило без поля интервала.
    const std::string sql = id == 0
        ? "WITH saved AS (INSERT INTO rules(device_id,user_id,field,operator,threshold,message,enabled,notification_interval_seconds) "
          "VALUES($1,$2,$3,$4,$5,$6,$7,COALESCE($8::integer,0)) RETURNING *) "
          "SELECT to_jsonb(saved) - 'last_interval_notification_at' AS body FROM saved"
        : "WITH saved AS (UPDATE rules SET device_id=$1,field=$3,operator=$4,"
          "threshold=$5,message=$6,enabled=$7,"
          "notification_interval_seconds=COALESCE($8::integer,notification_interval_seconds),"
          "last_interval_notification_at=CASE WHEN device_id=$1 THEN last_interval_notification_at END "
          "WHERE id=$9 AND user_id=$2 RETURNING *) "
          "SELECT to_jsonb(saved) - 'last_interval_notification_at' AS body FROM saved";
    auto client = db();
    if (id == 0)
        client->execSqlAsync(sql, std::move(done), std::move(fail),
            rule["device_id"].asInt64(), userId, rule["field"].asString(),
            rule["operator"].asString(), rule.get("threshold", 0).asDouble(),
            rule["message"].asString(), rule.get("enabled", true).asBool(), interval);
    else
        client->execSqlAsync(sql, std::move(done), std::move(fail),
            rule["device_id"].asInt64(), userId, rule["field"].asString(),
            rule["operator"].asString(), rule.get("threshold", 0).asDouble(),
            rule["message"].asString(), rule.get("enabled", true).asBool(), interval, id);
}

void RuleRepository::list(long long deviceId, long long userId, Success done, Failure fail, int limit, int offset) const
{
    db()->execSqlAsync(
        "SELECT to_jsonb(r) - 'last_interval_notification_at' AS body FROM rules r "
        "WHERE device_id=$1 AND user_id=$2 ORDER BY id LIMIT $3 OFFSET $4",
        std::move(done), std::move(fail), deviceId, userId, static_cast<long long>(limit), static_cast<long long>(offset));
}

void RuleRepository::remove(long long id, long long userId, Success done, Failure fail) const
{
    db()->execSqlAsync("DELETE FROM rules WHERE id=$1 AND user_id=$2 RETURNING id",
        std::move(done), std::move(fail), id, userId);
}

void RuleRepository::active(long long deviceId, long long userId, Success done, Failure fail) const
{
    db()->execSqlAsync(
        "SELECT to_jsonb(r) - 'last_interval_notification_at' AS body FROM rules r "
        "WHERE device_id=$1 AND user_id=$2 AND enabled ORDER BY id",
        std::move(done), std::move(fail), deviceId, userId);
}

void RuleRepository::enqueue(const Json::Value &notifications, Success done, Failure fail) const
{
    // Проверка интервала, история и задания доставки фиксируются одной командой.
    // UPDATE сериализует параллельные срабатывания одного правила. Ограничение
    // по времени измерения не даёт старым заданиям повторно забрать интервал.
    const auto json = Json::writeString(Json::StreamWriterBuilder(), notifications);
    db()->execSqlAsync(R"SQL(
        WITH candidates AS (
            SELECT n.*, COALESCE((n.context #>> '{rule,notification_interval_seconds}')::integer, 0) AS interval_seconds
            FROM jsonb_to_recordset($1::jsonb) AS n(
                rule_id bigint,telemetry_id bigint,device_id bigint,user_id bigint,
                telegram_id bigint,message text,previous_value jsonb,current_value jsonb,context jsonb)
        ), claimed AS (
            UPDATE rules r SET last_interval_notification_at = statement_timestamp()
            FROM candidates c
            WHERE c.interval_seconds > 0 AND r.notification_interval_seconds = c.interval_seconds
              AND r.id = c.rule_id AND r.device_id = c.device_id AND r.user_id = c.user_id AND r.enabled
              AND (r.last_interval_notification_at IS NULL OR
                   r.last_interval_notification_at + make_interval(secs => r.notification_interval_seconds)
                   <= LEAST(statement_timestamp(), (c.context->>'occurred_at')::timestamptz))
              AND NOT EXISTS (
                  SELECT 1 FROM notifications n WHERE n.rule_id = c.rule_id AND n.telemetry_id = c.telemetry_id
              )
            RETURNING r.id
        ), inserted AS (
        INSERT INTO notifications(rule_id,telemetry_id,device_id,user_id,telegram_id,
                                  message,previous_value,current_value,context)
        SELECT rule_id,telemetry_id,device_id,user_id,telegram_id,
               message,previous_value,current_value,context
        FROM candidates c
        WHERE c.interval_seconds = 0 OR EXISTS (SELECT 1 FROM claimed WHERE id = c.rule_id)
        ON CONFLICT (rule_id,telemetry_id) DO NOTHING RETURNING id
        ), deliveries AS (
            INSERT INTO notification_deliveries(notification_id, channel)
            SELECT i.id, c.channel FROM inserted i
            CROSS JOIN (VALUES ('telegram'), ('email')) AS c(channel)
            RETURNING notification_id
        ) SELECT id FROM inserted
    )SQL", std::move(done), std::move(fail), json);
}

void RuleRepository::notifications(long long userId, Success done, Failure fail, int limit, int offset) const
{
    db()->execSqlAsync(
        "SELECT to_jsonb(n) || jsonb_build_object('deliveries', COALESCE(("
        "SELECT jsonb_agg(jsonb_build_object('channel',d.channel,'status',d.status,"
        "'attempts',d.attempts,'sent_at',d.sent_at,'last_error',d.last_error) ORDER BY d.channel) "
        "FROM notification_deliveries d WHERE d.notification_id=n.id), '[]'::jsonb)) AS body "
        "FROM notifications n WHERE user_id=$1 ORDER BY id DESC LIMIT $2 OFFSET $3",
        std::move(done), std::move(fail), userId, static_cast<long long>(limit), static_cast<long long>(offset));
}
