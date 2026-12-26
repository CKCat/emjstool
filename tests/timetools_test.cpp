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
