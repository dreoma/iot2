#include "notification_delivery_repository.h"

#include <json/reader.h>
#include <json/writer.h>
#include <sstream>
#include <stdexcept>

namespace
{
Json::Value parseContext(const std::string &text)
{
    Json::Value value;
    Json::CharReaderBuilder reader;
    std::string error;
    std::istringstream input(text);
    if (!Json::parseFromStream(reader, input, &value, &error) || !value.isObject())
        throw std::runtime_error("invalid notification context");
    return value;
}

Notification messageFrom(const Json::Value &context)
{
    Notification n;
    const auto &rule = context["rule"];
    const auto &data = context["telemetry"]["data"];
    const auto &previous = context["telemetry"]["previous_data"];
    n.telemetrySilence = context["type"] == "telemetry_silence";
    n.userId = context["user"]["id"].asInt64();
    n.deviceId = context["device"]["id"].asInt64();
    n.telemetryId = context["telemetry"]["id"].asInt64();
    n.ruleId = rule["id"].asInt64();
    n.field = rule["field"].asString();
    n.message = rule["message"].asString();
    if (!n.telemetrySilence) {
        n.ruleOperator = rule["operator"].asString();
        n.condition = n.field + " " + n.ruleOperator;
        if (n.ruleOperator != "changed") {
            n.ruleThreshold = Json::writeString(Json::StreamWriterBuilder(), rule["threshold"]);
            n.condition += " " + n.ruleThreshold;
        }
        n.previousValue = Json::writeString(Json::StreamWriterBuilder(), previous[n.field]);
        n.currentValue = Json::writeString(Json::StreamWriterBuilder(), data[n.field]);
        if (data[n.field].isNumeric()) n.value = data[n.field].asDouble();
    }
    n.sensorId = std::to_string(n.deviceId);
    n.deviceName = context["device"]["name"].asString();
    n.time = context["occurred_at"].asString();
    n.email = context["user"]["mail"].asString();
    n.userName = n.email;
    if (!context["user"]["telegram_id"].isNull())
        n.telegramChatId = std::to_string(context["user"]["telegram_id"].asInt64());
    return n;
}
}

bool NotificationDeliveryRepository::deliverOne(INotifier &notifier)
{
    const std::string channel = notifier.name();
    if (channel != "telegram" && channel != "email")
        throw std::invalid_argument("unsupported delivery channel");

    rules_->execSqlSync(
        "UPDATE notification_deliveries SET status='failed', lease_until=NULL, "
        "last_error='worker_interrupted' WHERE channel=$1 AND status='sending' "
        "AND attempts=3 AND lease_until < clock_timestamp()", channel);
    const auto rows = rules_->execSqlSync(R"SQL(
        WITH candidate AS (
            SELECT notification_id, channel FROM notification_deliveries
            WHERE channel=$1 AND attempts<3 AND
                ((status='pending' AND next_attempt_at<=clock_timestamp()) OR
                 (status='sending' AND lease_until<clock_timestamp()))
            ORDER BY next_attempt_at, notification_id FOR UPDATE SKIP LOCKED LIMIT 1
        ), claimed AS (
            UPDATE notification_deliveries d SET status='sending', attempts=d.attempts+1,
                lease_until=clock_timestamp()+interval '60 seconds'
            FROM candidate c WHERE d.notification_id=c.notification_id AND d.channel=c.channel
            RETURNING d.notification_id, d.attempts
        ) SELECT c.notification_id, c.attempts, n.context, n.message FROM claimed c
          JOIN notifications n ON n.id=c.notification_id
    )SQL", channel);
    if (rows.empty()) return false;
    const auto id = rows[0]["notification_id"].as<long long>();
    const int attempt = rows[0]["attempts"].as<int>();
    DeliveryOutcome outcome = DeliveryOutcome::PermanentFailure;
    std::string reason = "invalid_context";
    bool eligible = false;
    Notification message;
    try {
        message = messageFrom(parseContext(rows[0]["context"].as<std::string>()));
        message.notificationId = id;
        if (message.telemetrySilence) message.message = rows[0]["message"].as<std::string>();
        eligible = message.userId > 0 && message.deviceId > 0 &&
                   (message.telemetrySilence ? !message.message.empty() && !message.time.empty() :
                    message.ruleId > 0 && message.telemetryId > 0 && !message.field.empty());
    } catch (...) {}  // Malformed snapshots are terminal, not an endless retry.
    if (eligible) {
        // Deleted/transferred devices and disabled notifications cancel queued delivery.
        const auto owner = owners_->execSqlSync(
            "SELECT d.notifications_enabled FROM devices d JOIN user_devices ud ON ud.device_id=d.id "
            "WHERE d.id=$1 AND ud.user_id=$2", message.deviceId, message.userId);
        if (owner.empty() || !owner[0]["notifications_enabled"].as<bool>()) {
            rules_->execSqlSync(
                "UPDATE notification_deliveries SET status='skipped', lease_until=NULL, "
                "last_error='owner_or_notifications_changed' WHERE notification_id=$1 AND channel=$2 "
                "AND status='sending' AND attempts=$3::integer", id, channel, attempt);
            return true;
        }
        try { outcome = notifier.deliver(message); }
        catch (...) { outcome = DeliveryOutcome::RetryableFailure; }
        reason = outcome == DeliveryOutcome::PermanentFailure ? "permanent_error" : "temporary_error";
    }
    if (outcome == DeliveryOutcome::Sent) {
        rules_->execSqlSync(
            "UPDATE notification_deliveries SET status='sent', sent_at=clock_timestamp(), "
            "lease_until=NULL, last_error=NULL WHERE notification_id=$1 AND channel=$2 "
            "AND status='sending' AND attempts=$3::integer", id, channel, attempt);
    } else {
        const bool retry = outcome == DeliveryOutcome::RetryableFailure && attempt < 3;
        rules_->execSqlSync(
            "UPDATE notification_deliveries SET status=$4, lease_until=NULL, last_error=$5, "
            "next_attempt_at=clock_timestamp()+make_interval(secs=>power(2,attempts)::integer) "
            "WHERE notification_id=$1 AND channel=$2 AND status='sending' AND attempts=$3::integer",
            id, channel, attempt, std::string(retry ? "pending" : "failed"), reason);
    }
    return true;
}
