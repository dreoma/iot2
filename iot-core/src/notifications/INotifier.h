
#pragma once
#include <string>
#include <cstdint>

struct Notification {
    int64_t userId = 0;
    int64_t deviceId = 0;
    int64_t telemetryId = 0;
    int64_t ruleId = 0;
    std::string condition;
    // Дополнительные данные сработавшего правила.
    std::string message;
    std::string field;
    std::string previousValue;
    std::string currentValue;
    // что произошло
    std::string sensorId;
    std::string deviceName;
    double value = 0;
    std::string unit;
    std::string time;          // строка с временем измерения
    // кому
    std::string userName;
    std::string email;
    std::string telegramChatId;
    bool telemetrySilence = false;
    int64_t notificationId = 0;
    std::string ruleOperator;
    std::string ruleThreshold;
};

enum class DeliveryOutcome { Sent, RetryableFailure, PermanentFailure };

class INotifier {
public:
    virtual ~INotifier() = default;
    virtual bool send(const Notification& n) = 0;
    // Existing custom channels remain compatible; transports can classify failures.
    virtual DeliveryOutcome deliver(const Notification& n) {
        return send(n) ? DeliveryOutcome::Sent : DeliveryOutcome::RetryableFailure;
    }
    virtual const char* name() const = 0;
};
