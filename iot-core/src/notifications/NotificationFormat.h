#pragma once
#include "INotifier.h"
#include <charconv>
#include <cmath>
#include <iomanip>
#include <locale>
#include <sstream>
#include <string_view>

namespace notification_format {

inline std::string displayValue(const std::string& value, bool round = true) {
    if (value == "true") return "да";
    if (value == "false") return "нет";
    if (value == "null") return "нет данных";
    if (value.find_first_of(".eE") == std::string::npos) return value;

    double number = 0;
    const auto end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, number);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !std::isfinite(number)) return value;
    if (!round) {
        char buffer[32];
        const auto written = std::to_chars(buffer, buffer + sizeof(buffer), number, std::chars_format::general);
        return written.ec == std::errc{} ? std::string(buffer, written.ptr) : value;
    }

    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(2) << number;
    auto formatted = out.str();
    formatted.erase(formatted.find_last_not_of('0') + 1);
    if (formatted.back() == '.') formatted.pop_back();
    return formatted == "-0" ? "0" : formatted;
}

inline std::string_view fieldLabel(std::string_view field) {
    if (field == "temperature") return "Температура";
    if (field == "humidity") return "Влажность";
    if (field == "pressure") return "Давление";
    if (field == "voltage") return "Напряжение";
    return field;
}

inline std::string displayCondition(const Notification& n) {
    const std::string field(fieldLabel(n.field));
    if (n.ruleOperator == "changed") return "Изменилось значение поля «" + field + "»";
    const auto threshold = displayValue(n.ruleThreshold, false);
    if (n.ruleOperator == "delta") return "Изменение «" + field + "» на " + threshold + " или больше";
    if (n.ruleOperator == "gt") return field + " выше " + threshold;
    if (n.ruleOperator == "gte") return field + " не ниже " + threshold;
    if (n.ruleOperator == "lt") return field + " ниже " + threshold;
    if (n.ruleOperator == "lte") return field + " не выше " + threshold;
    if (n.ruleOperator == "eq") return "Значение поля «" + field + "» равно " + threshold;
    if (n.ruleOperator == "ne") return "Значение поля «" + field + "» не равно " + threshold;
    return n.condition;
}

inline std::string displayTime(const std::string& time) {
    if (time.size() < 19 || time[4] != '-' || time[7] != '-' ||
        (time[10] != ' ' && time[10] != 'T') || time[13] != ':' || time[16] != ':') return time;
    return time.substr(11, 8) + " " + time.substr(8, 2) + "." + time.substr(5, 2) + "." + time.substr(0, 4);
}

}  // namespace notification_format
