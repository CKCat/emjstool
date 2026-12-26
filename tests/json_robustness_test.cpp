#include "json_utils.h"
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <string>

using json = nlohmann::json;

class JsonRobustnessTest : public ::testing::Test {
protected:
    void AssertParse(const std::string& input, bool shouldPass, const std::string& msg = "") {
        std::string processed;
        bool preprocessError = false;
        
        try {
            processed = ConvertJson5ToJson(input);
        } catch (...) {
            preprocessError = true;
        }

        if (preprocessError) {
            if (shouldPass) FAIL() << "Preprocess failed on valid input: " << msg;
            return;
        }

        try {
            auto j = json::parse(processed);
            (void)j;
            if (!shouldPass) {
                FAIL() << "Parsed invalid JSON: " << msg << "\nProcessed: " << processed;
            }
        } catch (const std::exception&) {
            if (shouldPass) FAIL() << "Failed to parse valid JSON: " << msg << "\nProcessed: " << processed;
        }
    }
};

// --- 来自 nst/JSONTestSuite 的案例 (精选) ---

TEST_F(JsonRobustnessTest, StandardCompliance_Y) {
    // y_structure_whitespace_array.json
    AssertParse("[ ]", true);
    // y_object_string_unicode.json
    AssertParse("{\"title\":\"\\u00fcber\"}", true);
    // y_number.json (使用更合理的数字，避免 double 溢出)
    AssertParse("[123e45]", true);
    // y_array_with_leading_zeros.json
    AssertParse("[0.123]", true);
    // y_string_escaped_char.json
    AssertParse("[\"\\\"\\\\\\/\\b\\f\\n\\r\\t\"]", true);
}

TEST_F(JsonRobustnessTest, StandardCompliance_N) {
    // n_structure_unclosed_array.json
    AssertParse("[1, 2", false);
    // n_object_missing_value.json
    AssertParse("{\"key\": }", false, "object missing value");
    // n_string_incomplete_escape.json
    AssertParse("[\"\\u00\"]", false, "incomplete unicode escape");
    // n_number_invalid_negative.json
    AssertParse("-01", false, "leading zero after minus");
}

// --- 复杂嵌套与 Unicode ---

TEST_F(JsonRobustnessTest, ComplexStructures) {
    // Nested mixed types
    AssertParse("{\"a\":[1,{\"b\":2},3],\"c\":null}", true);
    // Multibyte Unicode (Rocket)
    AssertParse("{\"emoji\":\"\xF0\x9F\x9A\x80\"}", true);
}

// --- 本项目特有的 JSON5 预处理器测试 ---

TEST_F(JsonRobustnessTest, JSON5_Features) {
    // 1. Comments
    AssertParse("// comment\n{\"a\":1/* block */}", true, "Line and block comments");
    
    // 2. Single Quotes
    AssertParse("{'key': 'value'}", true, "Single quotes");
    
    // 3. Bare Keys
    AssertParse("{key: 123}", true, "Bare keys");
    
    // 4. Trailing Commas
    AssertParse("[1, 2, 3,]", true, "Array trailing comma");
    AssertParse("{\"a\":1,}", true, "Object trailing comma");

    // 5. Comment between bare key and colon
    AssertParse("{ key /* comment */ : 1, key2 // line\n : 2 }", true, "Comment between bare key and colon");

    // 6. UTF-8 non-ASCII bare keys
    AssertParse("{\xE4\xB8\xAD\xE6\x96\x87\xE9\x94\xAE: \"\xE5\x80\xBC\"}", true, "UTF-8 bare key");

    // 7. JSON5 number literals (hex, explicit +, leading/trailing dot)
    AssertParse("{hex: 0xFF, pos: +42, lead: .123, trail: 5.}", true, "JSON5 numeric forms");
    std::string hexOut = ConvertJson5ToJson("{hex: 0xFF}");
    EXPECT_EQ(json::parse(hexOut)["hex"].get<int>(), 255);
    std::string numOut = ConvertJson5ToJson("{pos: +42, lead: .5, trail: 5.}");
    auto numJ = json::parse(numOut);
    EXPECT_EQ(numJ["pos"].get<int>(), 42);
    EXPECT_DOUBLE_EQ(numJ["lead"].get<double>(), 0.5);
    EXPECT_DOUBLE_EQ(numJ["trail"].get<double>(), 5.0);

    // 8. Multiline string continuation
    AssertParse("{'s': 'hello \\\nworld', \"t\": \"a\\\r\nb\"}", true, "Multiline string continuation");
    auto mlJ = json::parse(ConvertJson5ToJson("{'s': 'hello \\\nworld'}"));
    EXPECT_EQ(mlJ["s"].get<std::string>(), "hello world");

    // 9. Trailing decimal point before exponent (5.e2 -> 5.0e2, 5.E+2 -> 5.0E+2)
    AssertParse("{a: 5.e2, b: 5.E+2}", true, "Trailing decimal before exponent");
    auto expJ = json::parse(ConvertJson5ToJson("{a: 5.e2, b: 5.E+2}"));
    EXPECT_DOUBLE_EQ(expJ["a"].get<double>(), 500.0);
    EXPECT_DOUBLE_EQ(expJ["b"].get<double>(), 500.0);

    // 10. Block comment must not merge adjacent tokens
    AssertParse("[1/*c*/2]", false, "Block comment separating numbers must not merge");

    // 11. Hex literal followed by decimal point must be rejected
    AssertParse("{bad: 0x10.5}", false, "Hex float 0x10.5 must fail");

    // 12. JSON5 string escapes: \' in double-quoted, \xHH, \v, \0
    AssertParse(R"({"q": "it\'s", "x": "\x41", "v": "\v", "z": "\0"})", true, "JSON5 escapes");
    auto escJ = json::parse(ConvertJson5ToJson(R"({"q": "it\'s", "x": "\x41", "v": "\v", "z": "\0"})"));
    EXPECT_EQ(escJ["q"].get<std::string>(), "it's");
    EXPECT_EQ(escJ["x"].get<std::string>(), "A");
    EXPECT_EQ(escJ["v"].get<std::string>(), "\v");
    EXPECT_EQ(escJ["z"].get<std::string>(), std::string(1, '\0'));

    // 13. UTF-8 NBSP (C2 A0) and BOM (EF BB BF) skipped as whitespace
    AssertParse("\xEF\xBB\xBF{\xC2\xA0key\xC2\xA0: 1}", true, "UTF-8 BOM and NBSP whitespace");
    auto nbspJ = json::parse(ConvertJson5ToJson("\xEF\xBB\xBF{\xC2\xA0key\xC2\xA0: 1}"));
    EXPECT_EQ(nbspJ["key"].get<int>(), 1);
}

// --- 极端深度测试 (nst/JSONTestSuite i_ 类别) ---

TEST_F(JsonRobustnessTest, DeepRecursion) {
    std::string deep;
    for(int i=0; i<100; ++i) deep += "[";
    for(int i=0; i<100; ++i) deep += "]";
    AssertParse(deep, true, "100 levels deep");
}

// --- 非法编码与空字节 ---

TEST_F(JsonRobustnessTest, InvalidEncoding) {
    // 虽然 nlohmann 默认很稳，但经过预处理器后需要确认
    AssertParse("{\"a\":\"\\uD800\"}", false, "Lone high surrogate");
}
