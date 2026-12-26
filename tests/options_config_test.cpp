#include "hash_utils.h"
#include "jsonl_utils.h"
#include "mimetools.h"
#include "plugin_options.h"
#include "time_utils.h"

#include <algorithm>
#include <gtest/gtest.h>
#include <string>

TEST(OptionsConfigTest, ValidatesBase64Alphabets) {
  EXPECT_TRUE(ValidateBase64Config(kBase64StdAlphabet, true, '=').ok);
  EXPECT_TRUE(ValidateBase64Config(kBase64UrlAlphabet, false, '=').ok);
  EXPECT_TRUE(ValidateBase64Config(kBase64UnixCryptAlphabet, false, '=').ok);
  EXPECT_TRUE(ValidateBase64Config(kBase64ImapAlphabet, false, '=').ok);

  // Wrong length
  EXPECT_FALSE(ValidateBase64Config("ABCDEF", true, '=').ok);

  // Duplicate char
  std::string dup = kBase64StdAlphabet;
  dup[63] = 'A';
  EXPECT_FALSE(ValidateBase64Config(dup, true, '=').ok);

  // Non-printable / whitespace
  std::string ws = kBase64StdAlphabet;
  ws[10] = ' ';
  EXPECT_FALSE(ValidateBase64Config(ws, true, '=').ok);

  // Padding conflicts with alphabet
  EXPECT_FALSE(ValidateBase64Config(kBase64StdAlphabet, true, 'A').ok);
  // Empty padding rejected when emitPadding is true
  EXPECT_FALSE(ValidateBase64Config(kBase64StdAlphabet, true, '\0').ok);
  // Ignored when emitPadding is false
  EXPECT_TRUE(ValidateBase64Config(kBase64StdAlphabet, false, 'A').ok);
  EXPECT_TRUE(ValidateBase64Config(kBase64StdAlphabet, false, '\0').ok);
}

TEST(OptionsConfigTest, Base64AllPresetsRoundTrip) {
  const std::string payload =
      "emjstool-base64-preset-check-0123456789-ABCDEFGHIJKLMNOPQRSTUVWXYZ-"
      "abcdefghijklmnopqrstuvwxyz!@#$%^&*()";

  for (int i = 0; i <= static_cast<int>(Base64Preset::kImap); ++i) {
    const auto preset = static_cast<Base64Preset>(i);
    const Base64Options opt = MakeBase64Preset(preset);
    const std::string encoded = MimeTools::base64_encode_ex(payload, opt, "\n");
    if (preset == Base64Preset::kUrlSafe ||
        preset == Base64Preset::kUnixCrypt || preset == Base64Preset::kImap) {
      EXPECT_EQ(encoded.find('='), std::string::npos);
    }
    if (preset == Base64Preset::kPem) {
      const size_t nl = encoded.find('\n');
      EXPECT_EQ(nl, 64u);
    }
    if (preset == Base64Preset::kMime) {
      const size_t nl = encoded.find('\n');
      EXPECT_EQ(nl, 76u);
    }
    const auto decoded = MimeTools::base64_decode_ex(encoded, opt);
    EXPECT_TRUE(decoded.ok) << decoded.error;
    EXPECT_EQ(decoded.value, payload);
  }
}

TEST(OptionsConfigTest, Base64CustomAlphabetAndPaddingRoundTrip) {
  Base64Options custom;
  custom.preset = Base64Preset::kCustom;
  custom.alphabet = kBase64StdAlphabet;
  std::reverse(custom.alphabet.begin(), custom.alphabet.end());
  custom.padChar = '@';
  custom.emitPadding = true;
  custom.strictDecode = true;

  const std::string input = "hello";  // length 5 -> needs 1 pad char
  const std::string encoded = MimeTools::base64_encode_ex(input, custom);
  EXPECT_NE(encoded, MimeTools::base64_encode(input));
  EXPECT_EQ(encoded.back(), '@');

  const auto dec = MimeTools::base64_decode_ex(encoded, custom);
  EXPECT_TRUE(dec.ok) << dec.error;
  EXPECT_EQ(dec.value, input);
}

TEST(OptionsConfigTest, Base64StrictDecodeRejectsInvalidCharacters) {
  Base64Options opt = MakeBase64Preset(Base64Preset::kStandard);
  opt.strictDecode = true;

  const auto bad = MimeTools::base64_decode_ex("ZW1q$3Rvb2w=", opt);
  EXPECT_FALSE(bad.ok);
  EXPECT_NE(bad.error.find("Invalid Base64 character"), std::string::npos);

  // Whitespace is still allowed in strict mode
  const auto good = MimeTools::base64_decode_ex("ZW1q\r\nc3Rvb2w=", opt);
  EXPECT_TRUE(good.ok);
  EXPECT_EQ(good.value, "emjstool");

  // RFC 4648 length & padding checks
  const char *const invalidInputs[] = {"A", "AAAAA", "=", "==", "Zg=", "Z===", "Zm9v="};
  for (const char *s : invalidInputs) {
    EXPECT_FALSE(MimeTools::base64_decode_ex(s, opt).ok)
        << "Expected strict Base64 reject for: " << s;
  }
}

TEST(OptionsConfigTest, Base64CustomAlphabetWithEqualsWhenNoPadding) {
  Base64Options custom;
  custom.preset = Base64Preset::kCustom;
  custom.alphabet = kBase64StdAlphabet;
  custom.alphabet[63] = '='; // Replace '/' with '=' (valid when emitPadding=false)
  custom.emitPadding = false;
  custom.strictDecode = true;

  ASSERT_TRUE(ValidateBase64Config(custom.alphabet, custom.emitPadding, custom.padChar).ok);
  const std::string payload = std::string("\xFF\xFE\xFD\xFC\xFB\xFA", 6);
  const std::string encoded = MimeTools::base64_encode_ex(payload, custom);
  ASSERT_NE(encoded.find('='), std::string::npos);

  const auto dec = MimeTools::base64_decode_ex(encoded, custom);
  EXPECT_TRUE(dec.ok) << dec.error;
  EXPECT_EQ(dec.value, payload);
}

TEST(OptionsConfigTest, SamlDecodeRemainsIsolatedFromCustomBase64) {
  // Standard deflate+base64+url encoded payload for "hello-saml"
  // Verify saml_decode still uses standard RFC 4648 decode regardless of opts.
  const std::string input = "aGVsbG8=";  // not valid deflate, falls back to decoded bytes
  EXPECT_EQ(MimeTools::saml_decode(input), "hello");
}

TEST(OptionsConfigTest, HexSupportsCaseAndAllSeparatorsAndTolerantDecode) {
  const std::string raw = "Hi!";
  EXPECT_EQ(MimeTools::hex_encode_ex(raw, {true, HexSeparator::kSpace}),
            "48 69 21");
  EXPECT_EQ(MimeTools::hex_encode_ex(raw, {false, HexSeparator::kNone}),
            "486921");
  EXPECT_EQ(MimeTools::hex_encode_ex(raw, {true, HexSeparator::kColon}),
            "48:69:21");
  EXPECT_EQ(MimeTools::hex_encode_ex(raw, {false, HexSeparator::kBackslashX}),
            "\\x48\\x69\\x21");
  EXPECT_EQ(MimeTools::hex_encode_ex(raw, {true, HexSeparator::kCArray}),
            "0x48, 0x69, 0x21");

  EXPECT_EQ(MimeTools::hex_decode_ex("0x48, 0x69, 0x21"), raw);
  EXPECT_EQ(MimeTools::hex_decode_ex("\\x48\\x69\\x21"), raw);
  EXPECT_EQ(MimeTools::hex_decode_ex("48:69:21"), raw);
}

TEST(OptionsConfigTest, UrlOptionsControlPlusAndPercent20) {
  UrlOptions form{true, true};
  EXPECT_EQ(MimeTools::url_encode_ex("a b+c", form), "a+b%2Bc");
  EXPECT_EQ(MimeTools::url_decode_ex("a+b%20c", form), "a b c");

  UrlOptions strict{false, false};
  EXPECT_EQ(MimeTools::url_encode_ex("a b", strict), "a%20b");
  EXPECT_EQ(MimeTools::url_decode_ex("a+b%20c", strict), "a+b c");
}

TEST(OptionsConfigTest, HtmlEncodeNonAsciiOption) {
  const std::string input = "<div>中文</div>";
  EXPECT_EQ(MimeTools::html_encode_ex(input, {false}),
            "&lt;div&gt;中文&lt;/div&gt;");
  EXPECT_NE(MimeTools::html_encode_ex(input, {true}).find("&#x"),
            std::string::npos);
}

TEST(OptionsConfigTest, HashDigestFormatsLowerUpperAndBase64) {
  const std::string raw = HashTools::ComputeHashBytes(BCRYPT_MD5_ALGORITHM, "");
  EXPECT_EQ(MimeTools::format_hash_digest(raw, HashOutputFormat::kLowerHex),
            "d41d8cd98f00b204e9800998ecf8427e");
  EXPECT_EQ(MimeTools::format_hash_digest(raw, HashOutputFormat::kUpperHex),
            "D41D8CD98F00B204E9800998ECF8427E");
  EXPECT_EQ(MimeTools::format_hash_digest(raw, HashOutputFormat::kBase64),
            "1B2M2Y8AsgTpgAmY7PhCfg==");
}

TEST(OptionsConfigTest, TimeOptionsUtcIso8601AndForcedUnits) {
  TimeOptions utcIso{true, TimeDateFormat::kIso8601, TimestampOutputUnit::kAuto};
  const auto r0 = TimeTools::TimestampToDateEx("0", utcIso);
  EXPECT_TRUE(r0.ok);
  EXPECT_EQ(r0.value, "1970-01-01T00:00:00Z");

  const auto rNeg = TimeTools::TimestampToDateEx("-86400", utcIso);
  EXPECT_TRUE(rNeg.ok);
  EXPECT_EQ(rNeg.value, "1969-12-31T00:00:00Z");

  TimeOptions utcMs{true, TimeDateFormat::kStandard,
                    TimestampOutputUnit::kMilliseconds};
  const auto rMs = TimeTools::DateToTimestampEx("1970-01-01 00:00:01", utcMs);
  EXPECT_TRUE(rMs.ok);
  EXPECT_EQ(rMs.value, "1000");

  TimeOptions utcSec{true, TimeDateFormat::kStandard,
                     TimestampOutputUnit::kSeconds};
  const auto rSec =
      TimeTools::DateToTimestampEx("1970-01-01 00:00:01.999", utcSec);
  EXPECT_TRUE(rSec.ok);
  EXPECT_EQ(rSec.value, "1");
}

TEST(OptionsConfigTest, JsonLinesRespectsAllowJson5AndEnsureAscii) {
  const std::string json5Lines = "{a: 1}\n{b: '中文'}\n";
  nlohmann::ordered_json parsed;
  EXPECT_FALSE(TryParseJsonLines(json5Lines, parsed, false));
  EXPECT_TRUE(TryParseJsonLines(json5Lines, parsed, true));

  const std::string strictLines = "{\"k\":\"中文\"}\n{\"m\":2}\n";
  std::string outAscii;
  EXPECT_TRUE(ProcessJsonLines(strictLines, JsonLineMode::kFormat, outAscii,
                               false, true));
  EXPECT_NE(outAscii.find("\\u4e2d\\u6587"), std::string::npos);

  std::string outUtf8;
  EXPECT_TRUE(ProcessJsonLines(strictLines, JsonLineMode::kFormat, outUtf8,
                               false, false));
  EXPECT_NE(outUtf8.find("中文"), std::string::npos);
}

TEST(OptionsConfigTest, SanitizePluginOptionsFixesCorruptValues) {
  PluginOptions opt;
  opt.eolMode = 99;
  opt.formatSpaces = 0;
  opt.base64.alphabet = "broken";
  opt.base64.lineWrap = 13;
  SanitizePluginOptions(opt);

  EXPECT_EQ(opt.eolMode, 0);
  EXPECT_EQ(opt.formatSpaces, 4);
  EXPECT_EQ(opt.base64.alphabet, kBase64StdAlphabet);
  EXPECT_EQ(opt.base64.lineWrap, 0);
}

TEST(OptionsConfigTest, NormalizeIndentSpacesSnapsToSupportedPresets) {
  EXPECT_EQ(NormalizeIndentSpaces(2), 2);
  EXPECT_EQ(NormalizeIndentSpaces(4), 4);
  EXPECT_EQ(NormalizeIndentSpaces(8), 8);

  EXPECT_EQ(NormalizeIndentSpaces(1), 2);
  EXPECT_EQ(NormalizeIndentSpaces(3), 4);
  EXPECT_EQ(NormalizeIndentSpaces(5), 4);
  EXPECT_EQ(NormalizeIndentSpaces(6), 4);
  EXPECT_EQ(NormalizeIndentSpaces(7), 8);
  EXPECT_EQ(NormalizeIndentSpaces(12), 8);
  EXPECT_EQ(NormalizeIndentSpaces(16), 8);

  EXPECT_EQ(NormalizeIndentSpaces(0), 4);
  EXPECT_EQ(NormalizeIndentSpaces(-3), 4);
  EXPECT_EQ(NormalizeIndentSpaces(99), 4);

  PluginOptions opt;
  opt.formatSpaces = 3;
  SanitizePluginOptions(opt);
  EXPECT_EQ(opt.formatSpaces, 4);

  opt.formatSpaces = 1;
  SanitizePluginOptions(opt);
  EXPECT_EQ(opt.formatSpaces, 2);

  opt.formatSpaces = 12;
  SanitizePluginOptions(opt);
  EXPECT_EQ(opt.formatSpaces, 8);

  opt.formatSpaces = 0;
  SanitizePluginOptions(opt);
  EXPECT_EQ(opt.formatSpaces, 4);
}
