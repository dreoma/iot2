#include <gtest/gtest.h>
#include "telemetry_query.h"

TEST(TelemetryQueryTest, ValidatesPaginationWithoutPartialConversions)
{
    int value = -1;
    EXPECT_TRUE(parsePageNumber("", 100, 1, 500, value));
    EXPECT_EQ(value, 100);
    EXPECT_TRUE(parsePageNumber("500", 100, 1, 500, value));
    EXPECT_EQ(value, 500);
    for (const auto *text : {"0", "501", "-1", "+1", " 1", "1abc", "1.5", "2147483648"})
        EXPECT_FALSE(parsePageNumber(text, 100, 1, 500, value)) << text;
}

TEST(TelemetryQueryTest, ValidatesActualDatesAndSubsecondRanges)
{
    EXPECT_TRUE(validTelemetryRange("", ""));
    EXPECT_TRUE(validTelemetryRange("2024-02-29T00:00:00Z", ""));
    EXPECT_TRUE(validTelemetryRange("2024-02-29T00:00:00.000001Z", "2024-02-29T00:00:00.000002Z"));
    EXPECT_FALSE(validTelemetryRange("2023-02-29T00:00:00Z", ""));
    EXPECT_FALSE(validTelemetryRange("2024-02-29T24:00:00Z", ""));
    EXPECT_FALSE(validTelemetryRange("2024-02-29T00:60:00Z", ""));
    EXPECT_FALSE(validTelemetryRange("0000-01-01T00:00:00Z", ""));
    EXPECT_FALSE(validTelemetryRange("not a date", ""));
    EXPECT_FALSE(validTelemetryRange("2024-03-01T00:00:00Z", "2024-02-29T00:00:00Z"));
    EXPECT_FALSE(validTelemetryRange("2024-03-01T00:00:00Z", "2024-03-01T00:00:00Z"));
}
