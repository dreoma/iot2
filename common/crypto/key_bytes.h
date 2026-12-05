#pragma once

#include <array>
#include <stdexcept>
#include <string>

namespace crypto_detail
{
inline unsigned char hexDigit(char digit)
{
    if (digit >= '0' && digit <= '9') return static_cast<unsigned char>(digit - '0');
    if (digit >= 'a' && digit <= 'f') return static_cast<unsigned char>(digit - 'a' + 10);
    if (digit >= 'A' && digit <= 'F') return static_cast<unsigned char>(digit - 'A' + 10);
    throw std::runtime_error("TRAFFIC_KEY_HEX is not hexadecimal");
}

inline std::array<unsigned char, 32> keyBytes(const std::string &hex)
{
    if (hex.size() != 64)
        throw std::runtime_error("TRAFFIC_KEY_HEX must contain 64 hex characters");

    std::array<unsigned char, 32> bytes{};
    for (size_t i = 0; i < bytes.size(); ++i)
        bytes[i] = static_cast<unsigned char>((hexDigit(hex[i * 2]) << 4) |
                                              hexDigit(hex[i * 2 + 1]));
    return bytes;
}
}  // namespace crypto_detail
