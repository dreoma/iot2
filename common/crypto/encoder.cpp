#include "encoder.h"
#include "key_bytes.h"

#include <openssl/evp.h>
#include <openssl/rand.h>

#include <limits>
#include <memory>
#include <stdexcept>
#include <vector>

namespace
{
std::string toBase64(const std::vector<unsigned char> &value)
{
    // EVP_EncodeBlock writes a trailing NUL in addition to the encoded bytes.
    std::string result(4 * ((value.size() + 2) / 3) + 1, '\0');
    const auto size = EVP_EncodeBlock(reinterpret_cast<unsigned char *>(result.data()),
                                      value.data(), static_cast<int>(value.size()));
    if (size < 0)
        throw std::runtime_error("cannot encode payload");
    result.resize(static_cast<size_t>(size));
    return result;
}
}  // namespace

Encoder::Encoder(const std::string &keyHex) : key_(keyHex)
{
    crypto_detail::keyBytes(key_);  // проверяем ключ при запуске, а не при первом запросе
}

std::string Encoder::encrypt(const std::string &plainText) const
{
    // The Base64 output length must also fit OpenSSL's signed int result.
    constexpr size_t maxPacketSize =
        (static_cast<size_t>(std::numeric_limits<int>::max()) / 4) * 3;
    if (plainText.size() > maxPacketSize - 28)
        throw std::runtime_error("plaintext is too large");

    const auto key = crypto_detail::keyBytes(key_);
    std::vector<unsigned char> nonce(12);
    if (RAND_bytes(nonce.data(), static_cast<int>(nonce.size())) != 1)
        throw std::runtime_error("cannot generate encryption nonce");

    const std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>
        ctx(EVP_CIPHER_CTX_new(), &EVP_CIPHER_CTX_free);
    if (!ctx)
        throw std::runtime_error("cannot create encryption context");

    std::vector<unsigned char> cipherText(plainText.size() + 16);
    std::vector<unsigned char> tag(16);
    int encryptedSize = 0;
    int finalSize = 0;
    const bool ok = EVP_EncryptInit_ex(ctx.get(), EVP_aes_256_gcm(), nullptr, nullptr, nullptr) == 1 &&
                    EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_SET_IVLEN,
                                        static_cast<int>(nonce.size()), nullptr) == 1 &&
                    EVP_EncryptInit_ex(ctx.get(), nullptr, nullptr, key.data(), nonce.data()) == 1 &&
                    EVP_EncryptUpdate(ctx.get(), cipherText.data(), &encryptedSize,
                                      reinterpret_cast<const unsigned char *>(plainText.data()),
                                      static_cast<int>(plainText.size())) == 1 &&
                    EVP_EncryptFinal_ex(ctx.get(), cipherText.data() + encryptedSize, &finalSize) == 1 &&
                    EVP_CIPHER_CTX_ctrl(ctx.get(), EVP_CTRL_GCM_GET_TAG,
                                        static_cast<int>(tag.size()), tag.data()) == 1;
    if (!ok)
        throw std::runtime_error("cannot encrypt payload");

    cipherText.resize(encryptedSize + finalSize);
    std::vector<unsigned char> packet;
    packet.reserve(nonce.size() + tag.size() + cipherText.size());
    packet.insert(packet.end(), nonce.begin(), nonce.end());
    packet.insert(packet.end(), tag.begin(), tag.end());
    packet.insert(packet.end(), cipherText.begin(), cipherText.end());
    return toBase64(packet);
}
