#pragma once

#include <charconv>
#include <chrono>
#include <regex>
#include <string>

inline bool parsePageNumber(const std::string &text, int defaultValue,
                            int minimum, int maximum, int &value)
{
    value = defaultValue;
    if (text.empty()) return true;
    for (char c : text)
        if (c < '0' || c > '9') return false;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size() &&
           value >= minimum && value <= maximum;
}

// API query timestamps are UTC RFC3339 with optional microseconds.
inline bool parseTelemetryTime(const std::string &text,
                                std::chrono::sys_time<std::chrono::microseconds> &time)
{
    static const std::regex format(
        R"((\d{4})-(\d{2})-(\d{2})T(\d{2}):(\d{2}):(\d{2})(?:\.(\d{1,6}))?Z)");
    std::smatch match;
    if (text.size() > 27 || !std::regex_match(text, match, format)) return false;
    const int year = std::stoi(match[1]);
    const auto month = static_cast<unsigned>(std::stoi(match[2]));
    const auto day = static_cast<unsigned>(std::stoi(match[3]));
    const int hour = std::stoi(match[4]);
    const int minute = std::stoi(match[5]);
    const int second = std::stoi(match[6]);
    const std::chrono::year_month_day date{
        std::chrono::year{year}, std::chrono::month{month}, std::chrono::day{day}};
    if (year == 0 || !date.ok() || hour > 23 || minute > 59 || second > 59) return false;
    std::string fraction = match[7].str();
    fraction.append(6 - fraction.size(), '0');
    time = std::chrono::sys_days{date} + std::chrono::hours{hour} +
           std::chrono::minutes{minute} + std::chrono::seconds{second} +
           std::chrono::microseconds{std::stoi(fraction)};
    return true;
}

inline bool validTelemetryRange(const std::string &from, const std::string &to)
{
    std::chrono::sys_time<std::chrono::microseconds> start, end;
    if (!from.empty() && !parseTelemetryTime(from, start)) return false;
    if (!to.empty() && !parseTelemetryTime(to, end)) return false;
    return from.empty() || to.empty() || start < end;
}
