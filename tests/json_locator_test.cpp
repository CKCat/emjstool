#include "json_locator.h"
#include <gtest/gtest.h>

TEST(JsonLocatorTest, DuplicateKeyInNestedAndRoot) {
  std::wstring doc = LR"({"a": {"id": 1}, "id": 2})";
  SourceSpan s = LocateJsonPointer(doc, "/id");
  ASSERT_TRUE(s.found);
  EXPECT_EQ(doc.substr(s.startOffset, s.endOffset - s.startOffset), L"\"id\"");
  // Must point to root "id" (near index 17), NOT nested "id" (index 7)
  EXPECT_GT(s.startOffset, 15u);
}

TEST(JsonLocatorTest, EscapedBackslashInPrecedingValue) {
  std::wstring doc = LR"({"path": "C:\\", "next": 1})";
  SourceSpan s = LocateJsonPointer(doc, "/next");
  ASSERT_TRUE(s.found);
  EXPECT_EQ(doc.substr(s.startOffset, s.endOffset - s.startOffset), L"\"next\"");
}

TEST(JsonLocatorTest, StringValueContainingTargetKey) {
  std::wstring doc = LR"({"desc": "\"target\": 1", "target": 2})";
  SourceSpan s = LocateJsonPointer(doc, "/target");
  ASSERT_TRUE(s.found);
  EXPECT_EQ(doc.substr(s.startOffset, s.endOffset - s.startOffset),
            L"\"target\"");
  EXPECT_GT(s.startOffset, 24u);
}

TEST(JsonLocatorTest, NumericAndHugeObjectKeys) {
  std::wstring doc = LR"({"0": "zero", "18446744073709551615": "big"})";
  SourceSpan s0 = LocateJsonPointer(doc, "/0");
  ASSERT_TRUE(s0.found);
  EXPECT_EQ(doc.substr(s0.startOffset, s0.endOffset - s0.startOffset), L"\"0\"");

  SourceSpan sBig = LocateJsonPointer(doc, "/18446744073709551615");
  ASSERT_TRUE(sBig.found);
  EXPECT_EQ(doc.substr(sBig.startOffset, sBig.endOffset - sBig.startOffset),
            L"\"18446744073709551615\"");
}

TEST(JsonLocatorTest, ArrayElementsAndNestedObjects) {
  std::wstring doc = LR"({"arr": [{"name": "a"}, {"name": "b"}]})";
  SourceSpan s = LocateJsonPointer(doc, "/arr/1/name");
  ASSERT_TRUE(s.found);
  EXPECT_EQ(doc.substr(s.startOffset, s.endOffset - s.startOffset), L"\"name\"");
  EXPECT_EQ(doc.find(L"\"name\"", 20), s.startOffset);

  SourceSpan elem = LocateJsonPointer(doc, "/arr/0");
  ASSERT_TRUE(elem.found);
  EXPECT_EQ(doc.substr(elem.startOffset, elem.endOffset - elem.startOffset),
            LR"({"name": "a"})");
}

TEST(JsonLocatorTest, EscapedPointerTokensAndBracketKey) {
  std::wstring doc = LR"({"a/b": 1, "m~n": 2, "[0]": {"x": 3}})";
  SourceSpan sSlash = LocateJsonPointer(doc, "/a~1b");
  ASSERT_TRUE(sSlash.found);
  EXPECT_EQ(doc.substr(sSlash.startOffset, sSlash.endOffset - sSlash.startOffset),
            L"\"a/b\"");

  SourceSpan sTilde = LocateJsonPointer(doc, "/m~0n");
  ASSERT_TRUE(sTilde.found);
  EXPECT_EQ(doc.substr(sTilde.startOffset, sTilde.endOffset - sTilde.startOffset),
            L"\"m~n\"");

  SourceSpan sBracket = LocateJsonPointer(doc, "/[0]/x");
  ASSERT_TRUE(sBracket.found);
  EXPECT_EQ(
      doc.substr(sBracket.startOffset, sBracket.endOffset - sBracket.startOffset),
      L"\"x\"");
}

TEST(JsonLocatorTest, Json5BareKeysSingleQuotesAndComments) {
  std::wstring doc =
      L"{\n// fake: 1, { }\n/* 'sq': 99 */\nbareKey: 1,\n'sq': 2\n}";
  SourceSpan sBare = LocateJsonPointer(doc, "/bareKey");
  ASSERT_TRUE(sBare.found);
  EXPECT_EQ(doc.substr(sBare.startOffset, sBare.endOffset - sBare.startOffset),
            L"bareKey");

  SourceSpan sSq = LocateJsonPointer(doc, "/sq");
  ASSERT_TRUE(sSq.found);
  EXPECT_EQ(doc.substr(sSq.startOffset, sSq.endOffset - sSq.startOffset),
            L"'sq'");
}

TEST(JsonLocatorTest, ChineseCharactersExactUtf16Offset) {
  std::wstring doc = L"{\"描述\": \"你好世界\", \"target\": 42}";
  SourceSpan s = LocateJsonPointer(doc, "/target");
  ASSERT_TRUE(s.found);
  EXPECT_EQ(doc.substr(s.startOffset, s.endOffset - s.startOffset),
            L"\"target\"");
}

TEST(JsonLocatorTest, JsonLinesMode) {
  std::wstring doc = L"{\"a\": 1}\n\n{\"b\": 2, \"c\": 3}\r\n{\"d\": 4}";
  SourceSpan s = LocateJsonPointer(doc, "/1/c", true);
  ASSERT_TRUE(s.found);
  EXPECT_EQ(doc.substr(s.startOffset, s.endOffset - s.startOffset), L"\"c\"");
}

TEST(JsonLocatorTest, MissingPathReturnsNotFound) {
  std::wstring doc = LR"({"a": [1, 2]})";
  EXPECT_FALSE(LocateJsonPointer(doc, "/missing").found);
  EXPECT_FALSE(LocateJsonPointer(doc, "/a/9").found);
}

TEST(JsonLocatorTest, EscapedCarriageReturnKey) {
  std::wstring doc = LR"({"a\rb": 1})";
  SourceSpan s = LocateJsonPointer(doc, "/a\rb");
  ASSERT_TRUE(s.found);
  EXPECT_EQ(doc.substr(s.startOffset, s.endOffset - s.startOffset),
            LR"("a\rb")");
}

TEST(JsonLocatorTest, Json5CrLfLineContinuationKey) {
  std::wstring doc = L"{'hello \\\r\nworld': 1}";
  SourceSpan s = LocateJsonPointer(doc, "/hello world");
  ASSERT_TRUE(s.found);
  EXPECT_EQ(doc.substr(s.startOffset, s.endOffset - s.startOffset),
            L"'hello \\\r\nworld'");
}

TEST(JsonLocatorTest, EmptyKeyDistinguishedFromRoot) {
  std::wstring doc = LR"({"": {"a": 1}})";
  SourceSpan root = LocateJsonPointer(doc, "");
  ASSERT_TRUE(root.found);
  EXPECT_EQ(root.startOffset, 0u);

  SourceSpan emptyKey = LocateJsonPointer(doc, "/");
  ASSERT_TRUE(emptyKey.found);
  EXPECT_EQ(doc.substr(emptyKey.startOffset, emptyKey.endOffset - emptyKey.startOffset),
            LR"("")");

  SourceSpan nested = LocateJsonPointer(doc, "//a");
  ASSERT_TRUE(nested.found);
  EXPECT_EQ(doc.substr(nested.startOffset, nested.endOffset - nested.startOffset),
            LR"("a")");
}

TEST(JsonLocatorTest, DuplicateKeysMatchLastDefinition) {
  std::wstring doc = LR"({"a": 1, "a": 2})";
  SourceSpan s = LocateJsonPointer(doc, "/a");
  ASSERT_TRUE(s.found);
  EXPECT_EQ(doc.substr(s.startOffset, s.endOffset - s.startOffset), LR"("a")");
  EXPECT_GT(s.startOffset, 7u);
}

TEST(JsonLocatorTest, JsonLinesSupportsCrOnlyLineEndings) {
  std::wstring doc = L"{\"a\":1}\r{\"b\":2}";
  SourceSpan s = LocateJsonPointer(doc, "/1/b", true);
  ASSERT_TRUE(s.found);
  EXPECT_EQ(doc.substr(s.startOffset, s.endOffset - s.startOffset), LR"("b")");
}
