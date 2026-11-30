#include "decoder.h"
#include "key_bytes.h"

#include <openssl/evp.h>

#include <limits>
#include <memory>
#include <stdexcept>
#include <vector>

namespace
{
std::vector<unsigned char> fromBase64(const std::string &value)
{
    if (value.empty() || value.size() % 4 != 0 ||
        value.size() > static_cast<size_t>(std::numeric_limits<int>::max()))
        throw std::runtime_error("invalid encrypted payload");

    const auto padding = value.size() >= 2 && value.back() == '='
        ? (value[value.size() - 2] == '=' ? 2 : 1) : 0;
    for (size_t i = 0; i < value.size(); ++i)
    {
        const char c = value[i];
        const bool alphabet = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                              (c >= '0' && c <= '9') || c == '+' || c == '/';
        if ((!alphabet && c != '=') || (c == '=' && i < value.size() - padding))
            throw std::runtime_error("invalid base64 payload");
    }

    std::vector<unsigned char> result(value.size() / 4 * 3);
    const auto size = EVP_DecodeBlock(result.data(),
                                      reinterpret_cast<const unsigned char *>(value.data()),
                                      static_cast<int>(value.size()));
    if (size < 0)
        throw std::runtime_error("invalid base64 payload");

    if (size < padding)
        throw std::runtime_error("invalid base64 payload");
    result.resize(static_cast<size_t>(size - padding));

    // Reject non-zero padding bits: one packet must have one Base64 spelling.
    std::string canonical(value.size() + 1, '\0');
    const auto encodedSize = EVP_EncodeBlock(
        reinterpret_cast<unsigned char *>(canonical.data()), result.data(),
        static_cast<int>(result.size()));
    if (encodedSize < 0)
        throw std::runtime_error("invalid base64 payload");
    canonical.resize(static_cast<size_t>(encodedSize));
    if (canonical != value)
        throw std::runtime_error("non-canonical base64 payload");
    return result;
}
}  // namespace

Decoder::Decoder(const std::string &keyHex) : key_(keyHex)
{
    crypto_detail::keyBytes(key_);
}

std::string Decoder::decrypt(const std::string &encrypted) const
{
    std::string fingerprint;
    return decrypt(encrypted, fingerprint);
}

std::string Decoder::decrypt(const std::string &encrypted, std::string &fingerprint) const
{
    fingerprint.clear();
    const auto key = crypto_detail::keyBytes(key_);
    const auto packet = fromBase64(encrypted);
    constexpr size_t nonceSize = 12;
    constexpr size_t tagSize = 16;
    if (packet.size() < nonceSize + tagSize)
        throw std::runtime_error("encrypted payload is too short");

    const std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>
        ctx(EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
    if (!ctx)
        throw std::runtime_error("cannot create decryption context");

    const auto *nonce = packet.data();
    const auto *tag = packet.data() + nonceSize;
    const auto *cipherText = packet.data() + nonceSize + tagSize;
    const auto cipherTextSize = packet.size() - nonceSize - tagSize;
    std::vector<unsigned char> plainText(cipherTextSize + 16);
    int plainSize = 0;
    int finalSize = 0;
    const bool initialized = EVP_DecryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
                             EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN, nonceSize, nullptr) == 1 &&
                             EVP_DecryptInit_ex(ctx.get(), nullptr, nullptr, key.data(), nonce) == 1 &&
                             EVP_DecryptUpdate(ctx.get(), plainText.data(), &plainSize, cipherText,
                                               static_cast<int>(cipherTextSize)) == 1 &&
                             EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_TAG, tagSize, const_cast<unsigned char *>(tag)) == 1;
    const bool authenticated = initialized &&
                               EVP_DecryptFinal_ex(ctx.get(), plainText.data() + plainSize, &finalSize) == 1;
    if (!authenticated)
        throw std::runtime_error("encrypted payload authentication failed");

    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int digestSize = 0;
    if (EVP_Digest(packet.data(), packet.size(), digest, &digestSize, EVP_sha256(), nullptr) != 1 ||
        digestSize != 32)
        throw std::runtime_error("cannot fingerprint encrypted payload");
    constexpr char hex[] = "0123456789abcdef";
    fingerprint.reserve(digestSize * 2);
    for (unsigned int i = 0; i < digestSize; ++i)
    {
        fingerprint.push_back(hex[digest[i] >> 4]);
        fingerprint.push_back(hex[digest[i] & 15]);
    }

    return std::string(reinterpret_cast<char *>(plainText.data()), plainSize + finalSize);
}
