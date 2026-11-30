#include <gtest/gtest.h>
#include <curl/curl.h>

void cleanupTestUsers();

int main(int argc, char** argv)
{
    curl_global_init(CURL_GLOBAL_DEFAULT);

    testing::InitGoogleTest(&argc, argv);

    const int result = RUN_ALL_TESTS();

    cleanupTestUsers();
    curl_global_cleanup();

    return result;
}
