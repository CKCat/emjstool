#include "json_stream.h"

#include <atomic>
#include <chrono>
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

TEST(JsonStreamTest, NodeSourcePositionsTrackJsonJson5JsonlDuplicatesAndUtf16Cols) {
  // Line 0: {
  // Line 1:   "zh": "中文",
  // Line 2:   "emoji": "🚀",
  // Line 3:   "": 1,
  // Line 4:   "dup": 10,
  // Line 5:   "dup": 20,
  // Line 6:   "arr": [
  // Line 7:     "hi🚀x",
  // Line 8:     123
  // Line 9:   ]
  // Line 10: }
  const std::string doc =
      "{\n"
      "  \"zh\": \"\xE4\xB8\xAD\xE6\x96\x87\",\n"
      "  \"emoji\": \"\xF0\x9F\x9A\x80\",\n"
      "  \"\": 1,\n"
      "  \"dup\": 10,\n"
      "  \"dup\": 20,\n"
      "  \"arr\": [\n"
      "    \"hi\xF0\x9F\x9A\x80x\",\n"
      "    123\n"
      "  ]\n"
      "}";
  JsonTreeArena arena;
  std::string err;
  ASSERT_TRUE(arena.Parse(doc, false, err)) << err;

  uint32_t ch = arena.Node(0).firstChild;
  ASSERT_NE(ch, kInvalidNodeIndex);
  // "zh"
  EXPECT_TRUE(arena.Node(ch).HasSourcePos());
  EXPECT_EQ(arena.Node(ch).srcLine, 1u);
  EXPECT_EQ(arena.Node(ch).srcColStart, 2u);
  EXPECT_EQ(arena.Node(ch).srcColEnd, 6u);
  // "emoji"
  ch = arena.Node(ch).nextSibling;
  ASSERT_NE(ch, kInvalidNodeIndex);
  EXPECT_EQ(arena.Node(ch).srcLine, 2u);
  EXPECT_EQ(arena.Node(ch).srcColStart, 2u);
  EXPECT_EQ(arena.Node(ch).srcColEnd, 9u);
  // ""
  ch = arena.Node(ch).nextSibling;
  ASSERT_NE(ch, kInvalidNodeIndex);
  EXPECT_EQ(arena.Node(ch).srcLine, 3u);
  EXPECT_EQ(arena.Node(ch).srcColStart, 2u);
  EXPECT_EQ(arena.Node(ch).srcColEnd, 4u);
  // first "dup"
  ch = arena.Node(ch).nextSibling;
  ASSERT_NE(ch, kInvalidNodeIndex);
  EXPECT_EQ(arena.Node(ch).srcLine, 4u);
  EXPECT_EQ(arena.Node(ch).srcColStart, 2u);
  EXPECT_EQ(arena.Node(ch).srcColEnd, 7u);
  // second "dup" (must keep distinct line number!)
  ch = arena.Node(ch).nextSibling;
  ASSERT_NE(ch, kInvalidNodeIndex);
  EXPECT_EQ(arena.Node(ch).srcLine, 5u);
  EXPECT_EQ(arena.Node(ch).srcColStart, 2u);
  EXPECT_EQ(arena.Node(ch).srcColEnd, 7u);
  // "arr"
  ch = arena.Node(ch).nextSibling;
  ASSERT_NE(ch, kInvalidNodeIndex);
  EXPECT_EQ(arena.Node(ch).srcLine, 6u);
  EXPECT_EQ(arena.Node(ch).srcColStart, 2u);
  EXPECT_EQ(arena.Node(ch).srcColEnd, 7u);
  const uint32_t arr0 = arena.Node(ch).firstChild;
  ASSERT_NE(arr0, kInvalidNodeIndex);
  // "hi🚀x" -> 1(") + 2(hi) + 2(🚀 UTF-16 surrogate pair) + 1(x) + 1(") = 7 cols
  EXPECT_EQ(arena.Node(arr0).srcLine, 7u);
  EXPECT_EQ(arena.Node(arr0).srcColStart, 4u);
  EXPECT_EQ(arena.Node(arr0).srcColEnd, 11u);
  const uint32_t arr1 = arena.Node(arr0).nextSibling;
  ASSERT_NE(arr1, kInvalidNodeIndex);
  EXPECT_EQ(arena.Node(arr1).srcLine, 8u);
  EXPECT_EQ(arena.Node(arr1).srcColStart, 4u);
  EXPECT_EQ(arena.Node(arr1).srcColEnd, 7u);

  // UTF-8 BOM shifts line 0 col by 1 UTF-16 unit
  const std::string bomDoc = "\xEF\xBB\xBF{\"k\": 1}";
  ASSERT_TRUE(arena.Parse(bomDoc, false, err)) << err;
  const uint32_t kNode = arena.Node(0).firstChild;
  ASSERT_NE(kNode, kInvalidNodeIndex);
  EXPECT_EQ(arena.Node(kNode).srcLine, 0u);
  EXPECT_EQ(arena.Node(kNode).srcColStart, 2u);
  EXPECT_EQ(arena.Node(kNode).srcColEnd, 5u);

  // JSON5: line comment, multi-line block comment, bare key, single-quoted key, trailing comma
  const std::string json5 =
      "{\n"
      "  // comment\n"
      "  /* line2\n"
      "     line3 */\n"
      "  bareKey: 1,\n"
      "  'sq': 'val',\n"
      "}";
  ASSERT_TRUE(arena.Parse(json5, true, err)) << err;
  const uint32_t bare = arena.Node(0).firstChild;
  ASSERT_NE(bare, kInvalidNodeIndex);
  EXPECT_EQ(arena.Node(bare).srcLine, 4u);
  EXPECT_EQ(arena.Node(bare).srcColStart, 2u);
  EXPECT_EQ(arena.Node(bare).srcColEnd, 9u);
  const uint32_t sq = arena.Node(bare).nextSibling;
  ASSERT_NE(sq, kInvalidNodeIndex);
  EXPECT_EQ(arena.Node(sq).srcLine, 5u);
  EXPECT_EQ(arena.Node(sq).srcColStart, 2u);
  EXPECT_EQ(arena.Node(sq).srcColEnd, 6u);

  // JSONL: blank & comment lines must keep real physical line numbers
  const std::string jsonl =
      "// header comment\n"
      "\n"
      "{\"first\": 1}\n"
      "  // mid comment\n"
      "{\"second\": 2}\n";
  ASSERT_TRUE(arena.Parse(jsonl, true, err)) << err;
  ASSERT_TRUE(arena.IsJsonLines());
  const uint32_t row0 = arena.Node(0).firstChild;
  ASSERT_NE(row0, kInvalidNodeIndex);
  EXPECT_EQ(arena.Node(row0).srcLine, 2u);
  const uint32_t row1 = arena.Node(row0).nextSibling;
  ASSERT_NE(row1, kInvalidNodeIndex);
  EXPECT_EQ(arena.Node(row1).srcLine, 4u);
  const uint32_t secKey = arena.Node(row1).firstChild;
  ASSERT_NE(secKey, kInvalidNodeIndex);
  EXPECT_EQ(arena.Node(secKey).srcLine, 4u);
  EXPECT_EQ(arena.Node(secKey).srcColStart, 1u);
  EXPECT_EQ(arena.Node(secKey).srcColEnd, 9u);
}

TEST(JsonStreamTest, SearchSupportsFastPathsContainerLabelsAndCancellation) {
  const std::string doc =
      "{\"items\":[{\"name\":\"Hello\\nWorld\"},{\"tips\":\"\xE8\xAF\xA5\xE8\xBD\xAF\xE4\xBB\xB6\xE6\xB6\x89\xE5\xAB\x8C\xE5\xAD\x98\xE5\x9C\xA8\xE5\x8D\xB1\xE9\x99\xA9\xE8\xA1\x8C\xE4\xB8\xBA\xE4\xBB\xA3\xE7\xA0\x81\"}],\"meta\":{\"k\":1}}";
  JsonTreeArena arena;
  std::string err;
  ASSERT_TRUE(arena.Parse(doc, false, err)) << err;

  std::vector<uint32_t> hits;
  // Pure Chinese (SIMD fast path)
  ASSERT_TRUE(arena.SearchNodes("\xE8\xAF\xA5\xE8\xBD\xAF\xE4\xBB\xB6", hits, nullptr, 0));
  ASSERT_EQ(hits.size(), 1u);
  EXPECT_EQ(arena.BuildJsonPointer(hits[0]), "/items/1/tips");

  // ASCII case-insensitive without spaces
  ASSERT_TRUE(arena.SearchNodes("HELLO", hits, nullptr, 0));
  ASSERT_EQ(hits.size(), 1u);
  EXPECT_EQ(arena.BuildJsonPointer(hits[0]), "/items/0/name");

  // Space-normalized match across '\n'
  ASSERT_TRUE(arena.SearchNodes("hello world", hits, nullptr, 0));
  ASSERT_EQ(hits.size(), 1u);
  EXPECT_EQ(arena.BuildJsonPointer(hits[0]), "/items/0/name");

  // Array index & container label
  ASSERT_TRUE(arena.SearchNodes("[1]", hits, nullptr, 0));
  ASSERT_EQ(hits.size(), 1u);
  EXPECT_EQ(arena.BuildJsonPointer(hits[0]), "/items/1");

  ASSERT_TRUE(arena.SearchNodes("items [ ]", hits, nullptr, 0));
  ASSERT_EQ(hits.size(), 1u);
  EXPECT_EQ(arena.BuildJsonPointer(hits[0]), "/items");

  ASSERT_TRUE(arena.SearchNodes("meta { }", hits, nullptr, 0));
  ASSERT_EQ(hits.size(), 1u);
  EXPECT_EQ(arena.BuildJsonPointer(hits[0]), "/meta");

  // Pre-cancelled generation token must abort immediately and return false
  std::atomic<uint64_t> gen{2};
  EXPECT_FALSE(arena.SearchNodes("items", hits, &gen, 1));
  EXPECT_TRUE(hits.empty());
}

TEST(JsonStreamTest, LargeArrayChineseSearchAndPositionsAreFast) {
  std::string xmlPayload(1024, 'x');
  std::string doc;
  doc.reserve(12500000);
  doc.push_back('[');
  for (int i = 0; i < 10000; ++i) {
    if (i > 0)
      doc.push_back(',');
    doc += "\n  {\"tips\":\"\xE8\xAF\xA5\xE8\xBD\xAF\xE4\xBB\xB6\xE6\xB6\x89\xE5\xAB\x8C\xE5\xAD\x98\xE5\x9C\xA8\xE5\x8D\xB1\xE9\x99\xA9\xE8\xA1\x8C\xE4\xB8\xBA\xE4\xBB\xA3\xE7\xA0\x81\xEF\xBC\x8C\xE5\x8F\xAF\xE8\x83\xBD\xE7\xBB\x99\xE6\x82\xA8\xE9\x80\xA0\xE6\x88\x90\xE4\xB8\x8D\xE5\xBF\x85\xE8\xA6\x81\xE7\x9A\x84\xE6\x8D\x9F\xE5\xA4\xB1\xE3\x80\x82\",\"xml_id\":\"";
    doc += std::to_string(240000 + i);
    doc += "\",\"xml_content\":\"";
    doc += xmlPayload;
    doc += "\",\"samples\":[],\"log\":[]}";
  }
  doc += "\n]";

  JsonTreeArena arena;
  std::string err;
  ASSERT_TRUE(arena.Parse(doc, false, err)) << err;
  EXPECT_EQ(arena.NodeCount(), 1u + 10000u * 6u);

  std::vector<uint32_t> hits;
  const auto t0 = std::chrono::steady_clock::now();
  ASSERT_TRUE(arena.SearchNodes(
      "\xE8\xAF\xA5\xE8\xBD\xAF\xE4\xBB\xB6\xE6\xB6\x89\xE5\xAB\x8C\xE5\xAD\x98\xE5\x9C\xA8\xE5\x8D\xB1\xE9\x99\xA9\xE8\xA1\x8C\xE4\xB8\xBA\xE4\xBB\xA3\xE7\xA0\x81",
      hits, nullptr, 0));
  const auto t1 = std::chrono::steady_clock::now();
  const auto ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
  EXPECT_LT(ms, 500) << "Chinese search over 10k records took " << ms << " ms";

  ASSERT_EQ(hits.size(), 10000u);
  EXPECT_TRUE(arena.Node(hits.front()).HasSourcePos());
  EXPECT_TRUE(arena.Node(hits.back()).HasSourcePos());
  EXPECT_EQ(arena.Node(hits.front()).srcLine, 1u);
  EXPECT_EQ(arena.Node(hits.back()).srcLine, 10000u);
}

TEST(JsonStreamTest, ParseAbortsEarlyWhenCancelled) {
  std::atomic<uint64_t> gen{5};
  JsonTreeArena arena;
  std::string err;
  EXPECT_FALSE(arena.Parse("{\"a\":1,\"b\":2}", false, err, &gen, 4));
  EXPECT_FALSE(arena.IsValid());
  EXPECT_EQ(arena.NodeCount(), 0u);
}
