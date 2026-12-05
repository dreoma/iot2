#include <gtest/gtest.h>
#include "bearer_token.h"

TEST(DeviceBearerTest, AcceptsOnlyExactHexCredential)
{
    const std::string token(64, 'a');
    EXPECT_EQ(device_auth::bearer("Bearer " + token), token);
    EXPECT_EQ(device_auth::bearer("bEaReR " + token), token);
    for (const auto &invalid : {std::string{}, "Basic " + token, "Bearer  " + token,
                                "Bearer " + token + " ", "Bearer " + token.substr(1),
                                "Bearer " + std::string(64, 'A'), "Bearer " + std::string(64, 'g'),
                                "Bearer " + token + "\r\n"})
        EXPECT_TRUE(device_auth::bearer(invalid).empty());
    auto nul = token;
    nul[31] = '\0';
    EXPECT_FALSE(device_auth::validToken(nul));
}
