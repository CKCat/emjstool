#include "time_utils.h"
#include <gtest/gtest.h>
#include <string>

using namespace TimeTools;

TEST(TimeTest, TimestampToDate) {
    // Test seconds detection
    std::string s10 = "1714131234";
    std::string d10 = TimestampToDate(s10);
    // Round trip
    EXPECT_EQ(DateToTimestamp(d10), s10);
    
    // Test milliseconds detection
    std::string s13 = "1714131234567";
    std::string d13 = TimestampToDate(s13);
    EXPECT_TRUE(d13.find(".567") != std::string::npos);
    // Round trip
    EXPECT_EQ(DateToTimestamp(d13), s13);
}

TEST(TimeTest, DateToTimestamp) {
    // Standard format
    std::string d = "2024-04-26 12:00:00";
    std::string ts = DateToTimestamp(d);
    // Round trip
    EXPECT_EQ(TimestampToDate(ts), d);
    
    // Milliseconds format
    std::string dm = "2024-04-26 12:00:00.123";
    std::string tsm = DateToTimestamp(dm);
    EXPECT_EQ(TimestampToDate(tsm), dm);
}

TEST(TimeTest, SmartConvert) {
    // Number -> Date -> Number
    std::string input = "1714131234";
    std::string date = SmartConvert(input);
    EXPECT_EQ(SmartConvert(date), input);
}

TEST(TimeTest, EdgeCases) {
    EXPECT_EQ(TimestampToDate("abc"), "Invalid Number");
    EXPECT_EQ(TimestampToDate("1714131234abc"), "Invalid Number");
    EXPECT_EQ(DateToTimestamp("not a date"), "Parse Error");
    EXPECT_EQ(SmartConvert(""), "");
    EXPECT_EQ(SmartConvert("   \t\r\n"), "");
    EXPECT_EQ(SmartConvert("\xE4\xBD\xA0\xE5\xA5\xBD"), "Parse Error");
}

TEST(TimeTest, FractionalMsAndDST) {
    std::string base = DateToTimestamp("2024-04-26 12:00:00");
    std::string half = DateToTimestamp("2024-04-26 12:00:00.5");
    std::string zeroFive = DateToTimestamp("2024-04-26 12:00:00.05");
    std::string zeroMs = DateToTimestamp("2024-04-26 12:00:00.000");
    EXPECT_EQ(half, base + "500");
    EXPECT_EQ(zeroFive, base + "050");
    EXPECT_EQ(zeroMs, base + "000");

    // Summer and winter local round-trip
    std::string summer = "2024-07-15 12:00:00";
    std::string winter = "2024-01-15 12:00:00";
    EXPECT_EQ(TimestampToDate(DateToTimestamp(summer)), summer);
    EXPECT_EQ(TimestampToDate(DateToTimestamp(winter)), winter);
}

TEST(TimeTest, MicroNanoNegativeAndISO8601) {
    std::string us = TimestampToDate("1714131234123456");
    EXPECT_TRUE(us.find(".123456") != std::string::npos);

    std::string ns = TimestampToDate("1714131234123456789");
    EXPECT_TRUE(ns.find(".123456789") != std::string::npos);

    // Negative timestamp (1969-12-31 00:00:00 UTC = -86400)
    EXPECT_EQ(DateToTimestamp(TimestampToDate("-86400")), "-86400");

    // ISO-8601 UTC and explicit offset
    EXPECT_EQ(DateToTimestamp("2024-04-26T12:00:00Z"), "1714132800");
    EXPECT_EQ(DateToTimestamp("2024-04-26T12:00:00.500+08:00"), "1714104000500");

    // Date-only
    std::string dOnly = DateToTimestamp("2024-04-26");
    EXPECT_EQ(TimestampToDate(dOnly), "2024-04-26 00:00:00");

    // Structured result
    ConvertResult bad = SmartConvertEx("not a date");
    EXPECT_FALSE(bad.ok);
    EXPECT_FALSE(bad.error.empty());

    ConvertResult good = SmartConvertEx("2024-04-26T12:00:00Z");
    EXPECT_TRUE(good.ok);
    EXPECT_EQ(good.value, "1714132800");
}

TEST(TimeTest, Pre1970Iso8601AndLocalEpochBoundary) {
    TimeOptions utcIso{true, TimeDateFormat::kIso8601, TimestampOutputUnit::kAuto};
    ConvertResult r1 = TimestampToDateEx("-86400", utcIso);
    ASSERT_TRUE(r1.ok);
    EXPECT_EQ(r1.value, "1969-12-31T00:00:00Z");

    ConvertResult rt1 = DateToTimestampEx(r1.value, utcIso);
    ASSERT_TRUE(rt1.ok) << rt1.error;
    EXPECT_EQ(rt1.value, "-86400");

    // 1969-12-31 12:00:00 +08:00 == 1969-12-31 04:00:00 UTC == -72000
    ConvertResult rOffset = DateToTimestampEx("1969-12-31T12:00:00+08:00", utcIso);
    ASSERT_TRUE(rOffset.ok) << rOffset.error;
    EXPECT_EQ(rOffset.value, "-72000");

    // Local 1970-01-01 00:00:00 must succeed even in UTC+N timezones (e.g. UTC+8)
    TimeOptions localStd{false, TimeDateFormat::kStandard, TimestampOutputUnit::kSeconds};
    ConvertResult localEpoch = DateToTimestampEx("1970-01-01 00:00:00", localStd);
    ASSERT_TRUE(localEpoch.ok) << localEpoch.error;
    ConvertResult localBack = TimestampToDateEx(localEpoch.value, localStd);
    ASSERT_TRUE(localBack.ok) << localBack.error;
    EXPECT_EQ(localBack.value, "1970-01-01 00:00:00");
}

TEST(TimeTest, RejectsInvalidCalendarDatesAndConsistentSeconds) {
    EXPECT_EQ(DateToTimestamp("2024-02-31 00:00:00"), "Invalid Date");
    EXPECT_EQ(DateToTimestamp("2023-02-29 00:00:00"), "Invalid Date");
    EXPECT_EQ(DateToTimestamp("2024-04-31 00:00:00"), "Invalid Date");
    EXPECT_EQ(DateToTimestamp("2024-06-31 00:00:00"), "Invalid Date");
    EXPECT_EQ(DateToTimestamp("2024-02-29 12:00:60"), "Invalid Date");
    EXPECT_EQ(DateToTimestamp("1900-02-29 00:00:00"), "Invalid Date");

    // Valid leap day (2024 and 2000)
    TimeOptions utcOpt{true, TimeDateFormat::kStandard, TimestampOutputUnit::kSeconds};
    ConvertResult leap2024 = DateToTimestampEx("2024-02-29 00:00:00", utcOpt);
    ASSERT_TRUE(leap2024.ok);
    EXPECT_EQ(TimestampToDateEx(leap2024.value, utcOpt).value, "2024-02-29 00:00:00");

    ConvertResult leap2000 = DateToTimestampEx("2000-02-29 00:00:00", utcOpt);
    ASSERT_TRUE(leap2000.ok);
    EXPECT_EQ(TimestampToDateEx(leap2000.value, utcOpt).value, "2000-02-29 00:00:00");
}
