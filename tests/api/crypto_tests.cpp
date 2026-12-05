#include <gtest/gtest.h>
#include "decoder.h"
#include "encoder.h"

#include <set>
#include <stdexcept>
#include <string>
#include <vector>

TEST(CryptoTest, RoundTripsJsonEmptyAndBinaryPayloads)
{
    const Encoder encoder(std::string(64, 'a'));
    const Decoder decoder(std::string(64, 'a'));
    const std::vector<std::string> payloads = {
        "", "x", "xy", "xyz", std::string("a\0b\xff", 4),
        R"({"temperature":23.5,"humidity":48.2})", std::string(4096, 'z'),
        std::string(1024 * 1024, 'z')
    };
    for (const auto &payload : payloads)
        EXPECT_EQ(decoder.decrypt(encoder.encrypt(payload)), payload);
}

TEST(CryptoTest, DecodesIndependentAes256GcmVector)
{
    // All-zero 256-bit key, 96-bit IV and 128-bit plaintext (NIST GCM vector).
    const Decoder decoder(std::string(64, '0'));
    EXPECT_EQ(decoder.decrypt(
        "AAAAAAAAAAAAAAAA0NHIp5mZa/AmW5i11Iq5Gc6nQD1NYGtuB07F07rznRg="),
        std::string(16, '\0'));
}

TEST(CryptoTest, RejectsMalformedKeysInBothDirections)
{
    std::vector<std::string> keys = {
        "", std::string(63, 'a'), std::string(65, 'a'), std::string(64, 'g')
    };
    for (const auto &pair : {"0g", "+1", "-1", " 1", "1\n", "0x"})
        keys.push_back(std::string(pair) + std::string(62, '0'));
    keys.push_back(std::string(63, '0') + '\0');
    for (const auto &key : keys)
    {
        EXPECT_THROW({ const Encoder encoder(key); }, std::runtime_error);
        EXPECT_THROW({ const Decoder decoder(key); }, std::runtime_error);
    }
}

TEST(CryptoTest, AcceptsMixedCaseHex)
{
    const Encoder encoder(std::string(64, 'A'));
    const Decoder decoder(std::string(64, 'a'));
    EXPECT_EQ(decoder.decrypt(encoder.encrypt("case")), "case");
}

TEST(CryptoTest, RejectsWrongKey)
{
    const Encoder encoder(std::string(64, 'b'));
    const Decoder decoder(std::string(64, 'c'));
    EXPECT_THROW(decoder.decrypt(encoder.encrypt("payload")), std::runtime_error);
}

TEST(CryptoTest, RejectsTamperedNonceTagAndCiphertext)
{
    const Encoder encoder(std::string(64, 'b'));
    const Decoder decoder(std::string(64, 'b'));
    const auto packet = encoder.encrypt("payload");
    // Base64 positions 0, 16 and 40 belong to nonce, tag and ciphertext.
    for (size_t position : {0u, 16u, 40u})
    {
        auto corrupted = packet;
        corrupted[position] = corrupted[position] == 'A' ? 'B' : 'A';
        EXPECT_THROW(decoder.decrypt(corrupted), std::runtime_error);
    }
}

TEST(CryptoTest, UsesDistinctNonces)
{
    const Encoder encoder(std::string(64, 'a'));
    std::set<std::string> nonces;
    for (int i = 0; i < 512; ++i)
        EXPECT_TRUE(nonces.insert(encoder.encrypt("same plaintext").substr(0, 16)).second);
}

TEST(CryptoTest, RejectsInvalidBase64AndShortPackets)
{
    const Decoder decoder(std::string(64, 'b'));
    for (const auto &value : {"", "a", "!!!!", "A===", "AA=A", "====", "AAAA\n", "AA A", "AAAA"})
        EXPECT_THROW(decoder.decrypt(value), std::runtime_error);
    const Encoder encoder(std::string(64, 'b'));
    const auto packet = encoder.encrypt("payload");
    EXPECT_THROW(decoder.decrypt(packet.substr(0, packet.size() - 4)), std::runtime_error);
}

TEST(CryptoTest, RejectsNonCanonicalBase64PaddingBits)
{
    const Encoder encoder(std::string(64, 'a'));
    const Decoder decoder(std::string(64, 'a'));
    auto packet = encoder.encrypt("");  // 28 bytes => two padding characters.
    ASSERT_EQ(packet.substr(packet.size() - 2), "==");
    const std::string alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const auto position = packet.size() - 3;
    const auto digit = alphabet.find(packet[position]);
    ASSERT_NE(digit, std::string::npos);
    packet[position] = alphabet[digit + 1];  // Changes only unused low-order bits.
    EXPECT_THROW(decoder.decrypt(packet), std::runtime_error);
}

TEST(CryptoTest, ReturnsStableFingerprintOnlyAfterAuthentication)
{
    const Encoder encoder(std::string(64, 'a'));
    const Decoder decoder(std::string(64, 'a'));
    const auto packet = encoder.encrypt("measurement");
    std::string first = "stale", second;
    EXPECT_EQ(decoder.decrypt(packet, first), "measurement");
    EXPECT_EQ(first.size(), 64u);
    EXPECT_EQ(decoder.decrypt(packet, second), "measurement");
    EXPECT_EQ(first, second);
    decoder.decrypt(encoder.encrypt("measurement"), second);
    EXPECT_NE(first, second);  // A new nonce makes this a distinct packet.
    auto corrupted = packet;
    corrupted[0] = corrupted[0] == 'A' ? 'B' : 'A';
    EXPECT_THROW(decoder.decrypt(corrupted, second), std::runtime_error);
    EXPECT_TRUE(second.empty());
    second = "stale";
    EXPECT_THROW(decoder.decrypt("invalid base64", second), std::runtime_error);
    EXPECT_TRUE(second.empty());
}
