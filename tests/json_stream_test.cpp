#include "json_stream.h"

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

TEST(JsonStreamTest, FormatsAndMinifiesWithEolAndEnsureAscii) {
  JsonProcessOptions fmtOpt;
  fmtOpt.mode = JsonLineMode::kFormat;
  fmtOpt.formatUseSpaces = true;
  fmtOpt.formatSpaces = 2;
  fmtOpt.targetEol = "\n";
  fmtOpt.ensureAscii = true;

  const std::string input = "{\"name\":\"\xE4\xB8\xAD\xE6\x96\x87\",\"emoji\":\"\xF0\x9F\x9A\x80\",\"n\":1}";
  const JsonProcessResult r = ProcessJsonDocument(input, fmtOpt);
  ASSERT_TRUE(r.ok) << r.error;
  EXPECT_NE(r.output.find("\\u4e2d\\u6587"), std::string::npos);
  EXPECT_NE(r.output.find("\\ud83d\\ude80"), std::string::npos);
  EXPECT_EQ(r.output.find('\r'), std::string::npos);

  auto parsed = nlohmann::json::parse(r.output);
  EXPECT_EQ(parsed["name"].get<std::string>(), "\xE4\xB8\xAD\xE6\x96\x87");
  EXPECT_EQ(parsed["emoji"].get<std::string>(), "\xF0\x9F\x9A\x80");
  EXPECT_EQ(parsed["n"].get<int>(), 1);
}

TEST(JsonStreamTest, PreservesDuplicateKeysOnFormatAndMinifySortsOnSort) {
  const std::string dup = R"({"b":1,"a":2,"b":3})";

  JsonProcessOptions minOpt;
  minOpt.mode = JsonLineMode::kMinify;
  minOpt.targetEol = "\n";
  const auto minRes = ProcessJsonDocument(dup, minOpt);
  ASSERT_TRUE(minRes.ok) << minRes.error;
  EXPECT_EQ(minRes.output, R"({"b":1,"a":2,"b":3})");

  JsonProcessOptions sortOpt;
  sortOpt.mode = JsonLineMode::kSort;
  sortOpt.formatUseSpaces = false;
  sortOpt.targetEol = "\n";
  const auto sortRes = ProcessJsonDocument(dup, sortOpt);
  ASSERT_TRUE(sortRes.ok) << sortRes.error;
  EXPECT_EQ(sortRes.output, "{\n\t\"a\": 2,\n\t\"b\": 3\n}");
}

TEST(JsonStreamTest, MinKeepCommentsWorksWithAllowJson5False) {
  const std::string input = "// lead comment\n/* block */\n{\"a\": 1, \"b\": 2}";
  JsonProcessOptions opt;
  opt.mode = JsonLineMode::kMinify;
  opt.allowJson5 = false;
  opt.minKeepComments = true;
  opt.targetEol = "\n";

  const auto res = ProcessJsonDocument(input, opt);
  ASSERT_TRUE(res.ok) << res.error;
  EXPECT_EQ(res.output, "// lead comment\n/* block */\n{\"a\":1,\"b\":2}");
}

TEST(JsonStreamTest, HandlesWide50KObjectAndDeep2000Nesting) {
  std::string wide;
  wide.reserve(600000);
  wide.push_back('{');
  for (int i = 0; i < 50000; ++i) {
    if (i > 0)
      wide.push_back(',');
    wide += "\"k" + std::to_string(i) + "\":" + std::to_string(i);
  }
  wide.push_back('}');

  JsonProcessOptions opt;
  opt.mode = JsonLineMode::kMinify;
  opt.targetEol = "\n";
  const auto wideRes = ProcessJsonDocument(wide, opt);
  ASSERT_TRUE(wideRes.ok) << wideRes.error;
  EXPECT_EQ(wideRes.output.size(), wide.size());

  JsonTreeArena arena;
  std::string err;
  ASSERT_TRUE(arena.Parse(wide, false, err)) << err;
  EXPECT_EQ(arena.NodeCount(), 50001u);

  // 2000 levels deep array (must not stack overflow)
  std::string deep(2000, '[');
  deep.push_back('1');
  deep.append(2000, ']');

  const auto deepFmt = ProcessJsonDocument(deep, opt);
  ASSERT_TRUE(deepFmt.ok) << deepFmt.error;
  EXPECT_EQ(deepFmt.output, deep);

  ASSERT_TRUE(arena.Parse(deep, false, err)) << err;
  EXPECT_EQ(arena.NodeCount(), 2001u);

  std::vector<uint32_t> hits;
  arena.SearchNodes("1", hits);
  ASSERT_EQ(hits.size(), 1u);
  EXPECT_EQ(arena.SerializeSubtree(hits[0], 0, false), "1");

  // Depth limit guards: >4096 fails SAX; >1024 fails kSort
  std::string tooDeep(4200, '[');
  tooDeep.append(4200, ']');
  EXPECT_FALSE(ProcessJsonDocument(tooDeep, opt).ok);

  JsonProcessOptions sortOpt;
  sortOpt.mode = JsonLineMode::kSort;
  EXPECT_FALSE(ProcessJsonDocument(deep, sortOpt).ok);
}

TEST(JsonStreamTest, EmptyKeyBuildsDistinctPointerAndNoRecursion) {
  const std::string doc = R"({"":{"nested":1},"normal":{"":{"x":2}}})";
  JsonTreeArena arena;
  std::string err;
  ASSERT_TRUE(arena.Parse(doc, false, err)) << err;
  ASSERT_TRUE(arena.IsValid());

  // Root -> child "" -> child "nested"
  const uint32_t root = 0;
  EXPECT_EQ(arena.BuildJsonPointer(root), "");

  const uint32_t emptyChild = arena.Node(root).firstChild;
  ASSERT_NE(emptyChild, kInvalidNodeIndex);
  EXPECT_EQ(arena.Node(emptyChild).key, "");
  EXPECT_EQ(arena.BuildJsonPointer(emptyChild), "/");
  EXPECT_EQ(arena.FormatNodeLabelUtf8(emptyChild), "\"\" { }");

  const uint32_t nested = arena.Node(emptyChild).firstChild;
  ASSERT_NE(nested, kInvalidNodeIndex);
  EXPECT_EQ(arena.BuildJsonPointer(nested), "//nested");

  const std::string sub = arena.SerializeSubtree(emptyChild, 0, false);
  EXPECT_EQ(sub, R"({"nested":1})");
}

TEST(JsonStreamTest, SearchMatchesKeysLongValuesAndJsonLines) {
  const std::string longVal(400, 'a');
  const std::string doc =
      "{\"first\":\"" + longVal + "NEEDLE_TAIL\",\"items\":[{\"label\":\"\xE4\xB8\xAD\xE6\x96\x87\"}]}";
  JsonTreeArena arena;
  std::string err;
  ASSERT_TRUE(arena.Parse(doc, false, err)) << err;

  std::vector<uint32_t> hits;
  arena.SearchNodes("needle_tail", hits);
  ASSERT_EQ(hits.size(), 1u);
  EXPECT_EQ(arena.BuildJsonPointer(hits[0]), "/first");

  arena.SearchNodes("\xE4\xB8\xAD\xE6\x96\x87", hits);
  ASSERT_EQ(hits.size(), 1u);
  EXPECT_EQ(arena.BuildJsonPointer(hits[0]), "/items/0/label");

  // JSONL fallback with comment line
  const std::string jsonl = "// comment\n{a: 1}\n{\"b\": 2}\n";
  ASSERT_TRUE(arena.Parse(jsonl, true, err)) << err;
  EXPECT_TRUE(arena.IsJsonLines());
  arena.SearchNodes("b", hits);
  ASSERT_EQ(hits.size(), 1u);
  EXPECT_EQ(arena.BuildJsonPointer(hits[0]), "/1/b");
}
