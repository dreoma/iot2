#pragma once

#include <string>
#include <string_view>

namespace device_auth
{
inline bool validToken(std::string_view token)
{
    if (token.size() != 64) return false;
    for (const auto c : token)
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return true;
}

inline std::string bearer(std::string_view header)
{
    constexpr std::string_view scheme = "bearer ";
    if (header.size() != scheme.size() + 64) return {};
    for (std::size_t i = 0; i < scheme.size(); ++i)
    {
        auto c = header[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
        if (c != scheme[i]) return {};
    }
    const auto token = header.substr(scheme.size());
    return validToken(token) ? std::string(token) : std::string{};
}
}
