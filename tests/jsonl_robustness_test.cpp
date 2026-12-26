#include "jsonl_utils.h"
#include <gtest/gtest.h>

TEST(JsonLinesTest, ValidJsonLines) {
  std::string input = "{\"a\": 1}\n{\"b\": 2}\r\n{\"c\": 3}";
  nlohmann::ordered_json outJson;
  EXPECT_TRUE(TryParseJsonLines(input, outJson));
  EXPECT_EQ(outJson.size(), 3u);
  EXPECT_EQ(outJson[0]["a"], 1);
  EXPECT_EQ(outJson[1]["b"], 2);
  EXPECT_EQ(outJson[2]["c"], 3);
}

TEST(JsonLinesTest, InvalidJsonLinesClearsOutput) {
  std::string input = "{\"a\": 1}\nnot_json\n{\"c\": 3}";
  nlohmann::ordered_json outJson = nlohmann::ordered_json::array({1, 2, 3});
  EXPECT_FALSE(TryParseJsonLines(input, outJson));
  EXPECT_TRUE(outJson.empty());
}

TEST(JsonLinesTest, ProcessJsonLinesFormat) {
  std::string input = "{\"z\":    1, \"a\": 2}\n{\"b\": 2}";
  std::string result;
  EXPECT_TRUE(ProcessJsonLines(input, JsonLineMode::kFormat, result));
  EXPECT_EQ(result, "{\"z\":1,\"a\":2}\n{\"b\":2}");
}

TEST(JsonLinesTest, ProcessJsonLinesSort) {
  std::string input = "{\"z\": 1, \"a\": 2}\n{\"y\": 3, \"b\": 4}";
  std::string result;
  EXPECT_TRUE(ProcessJsonLines(input, JsonLineMode::kSort, result));
  EXPECT_EQ(result, "{\"a\":2,\"z\":1}\n{\"b\":4,\"y\":3}");
}

TEST(JsonLinesTest, ProcessJsonLinesSingleLineFallback) {
  std::string input = "{\"a\": 1}";
  std::string result;
  EXPECT_FALSE(ProcessJsonLines(input, JsonLineMode::kFormat, result));
}

TEST(JsonLinesTest, EmptyLinesPreserved) {
  std::string input = "{\"a\": 1}\n\n{\"b\": 2}\r\n\r\n";
  std::string result;
  EXPECT_TRUE(ProcessJsonLines(input, JsonLineMode::kFormat, result));
  EXPECT_EQ(result, "{\"a\":1}\n\n{\"b\":2}\r\n\r\n");
}

TEST(JsonLinesTest, HandlesUtf8BomAndJson5Lines) {
  std::string input = "\xEF\xBB\xBF{b: 1, a: 2}\n{'c': 3,}";
  nlohmann::ordered_json outJson;
  EXPECT_TRUE(TryParseJsonLines(input, outJson));
  ASSERT_EQ(outJson.size(), 2u);
  EXPECT_EQ(outJson[0]["b"], 1);
  EXPECT_EQ(outJson[0].begin().key(), "b");
  EXPECT_EQ(outJson[1]["c"], 3);

  std::string result;
  EXPECT_TRUE(ProcessJsonLines(input, JsonLineMode::kMinify, result));
  EXPECT_EQ(result, "{\"b\":1,\"a\":2}\n{\"c\":3}");
}

TEST(JsonLinesTest, SkipsCommentOnlyLinesWhenJson5Allowed) {
  std::string input = "// header comment\n{\"a\": 1}\n/* block comment */\n{\"b\": 2}\n";
  nlohmann::ordered_json outJson;
  EXPECT_FALSE(TryParseJsonLines(input, outJson, false));
  EXPECT_TRUE(TryParseJsonLines(input, outJson, true));
  ASSERT_EQ(outJson.size(), 2u);
  EXPECT_EQ(outJson[0]["a"], 1);
  EXPECT_EQ(outJson[1]["b"], 2);

  std::string result;
  EXPECT_TRUE(ProcessJsonLines(input, JsonLineMode::kMinify, result, true, false));
  EXPECT_EQ(result, "// header comment\n{\"a\":1}\n/* block comment */\n{\"b\":2}\n");
}
