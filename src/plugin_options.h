#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

enum class TreeDockPos : int {
  kRight = 0,
  kLeft = 1,
  kBottom = 2,
};

enum class Base64Preset : int {
  kStandard = 0,
  kUrlSafe = 1,
  kMime = 2,
  kPem = 3,
  kUnixCrypt = 4,
  kImap = 5,
  kCustom = 6,
};

enum class HexSeparator : int {
  kSpace = 0,
  kNone = 1,
  kColon = 2,
  kBackslashX = 3,
  kCArray = 4,
};

enum class HashOutputFormat : int {
  kLowerHex = 0,
  kUpperHex = 1,
  kBase64 = 2,
};

enum class HashOutputAction : int {
  kReplaceSelection = 0,
  kCopyToClipboard = 1,
};

enum class TimeDateFormat : int {
  kStandard = 0,
  kIso8601 = 1,
};

enum class TimestampOutputUnit : int {
  kAuto = 0,
  kSeconds = 1,
  kMilliseconds = 2,
};

constexpr char kBase64StdAlphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr char kBase64UrlAlphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
constexpr char kBase64UnixCryptAlphabet[] =
    "./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
constexpr char kBase64ImapAlphabet[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+,";

struct Base64Options {
  Base64Preset preset = Base64Preset::kStandard;
  std::string alphabet = kBase64StdAlphabet;
  char padChar = '=';
  bool emitPadding = true;
  int lineWrap = 0;  // 0 = none, 64 = PEM, 76 = MIME
  bool strictDecode = false;
};

struct HexOptions {
  bool uppercase = true;
  HexSeparator separator = HexSeparator::kSpace;
};

struct UrlOptions {
  bool spaceAsPlus = false;
  bool decodePlusAsSpace = true;
};

struct HtmlOptions {
  bool encodeNonAscii = true;
};

struct HashOptions {
  HashOutputFormat format = HashOutputFormat::kLowerHex;
  HashOutputAction action = HashOutputAction::kReplaceSelection;
};

struct TimeOptions {
  bool useUtc = false;
  TimeDateFormat dateFormat = TimeDateFormat::kStandard;
  TimestampOutputUnit timestampUnit = TimestampOutputUnit::kAuto;
};

struct PluginOptions {
  // JSON & TreeView
  int eolMode = 0;  // 0: Auto, 1: Win (CRLF), 2: Unix (LF)
  bool minKeepComments = false;
  bool formatUseSpaces = true;
  int formatSpaces = 4;
  bool formatKeepIndent = false;
  bool allowJson5 = true;
  bool ensureAscii = false;
  TreeDockPos treeDockPos = TreeDockPos::kRight;

  // Tool modules
  Base64Options base64;
  HexOptions hex;
  UrlOptions url;
  HtmlOptions html;
  HashOptions hash;
  TimeOptions time;
};

struct Base64Validation {
  bool ok = false;
  std::string error;
};

inline bool IsPrintableNonSpaceAscii(unsigned char c) noexcept {
  return c >= 0x21 && c <= 0x7E;
}

constexpr int NormalizeIndentSpaces(int spaces) noexcept {
  if (spaces < 1 || spaces > 16)
    return 4;
  if (spaces <= 2)
    return 2;
  if (spaces <= 6)
    return 4;
  return 8;
}

inline Base64Options MakeBase64Preset(Base64Preset preset) {
  Base64Options opt;
  opt.preset = preset;
  switch (preset) {
  case Base64Preset::kStandard:
    opt.alphabet = kBase64StdAlphabet;
    opt.padChar = '=';
    opt.emitPadding = true;
    opt.lineWrap = 0;
    break;
  case Base64Preset::kUrlSafe:
    opt.alphabet = kBase64UrlAlphabet;
    opt.padChar = '=';
    opt.emitPadding = false;
    opt.lineWrap = 0;
    break;
  case Base64Preset::kMime:
    opt.alphabet = kBase64StdAlphabet;
    opt.padChar = '=';
    opt.emitPadding = true;
    opt.lineWrap = 76;
    break;
  case Base64Preset::kPem:
    opt.alphabet = kBase64StdAlphabet;
    opt.padChar = '=';
    opt.emitPadding = true;
    opt.lineWrap = 64;
    break;
  case Base64Preset::kUnixCrypt:
    opt.alphabet = kBase64UnixCryptAlphabet;
    opt.padChar = '=';
    opt.emitPadding = false;
    opt.lineWrap = 0;
    break;
  case Base64Preset::kImap:
    opt.alphabet = kBase64ImapAlphabet;
    opt.padChar = '=';
    opt.emitPadding = false;
    opt.lineWrap = 0;
    break;
  case Base64Preset::kCustom:
    break;
  }
  return opt;
}

inline Base64Validation ValidateBase64Config(const std::string &alphabet,
                                             bool emitPadding, char padChar) {
  if (alphabet.size() != 64) {
    return {false,
            "Alphabet must contain exactly 64 characters (got " +
                std::to_string(alphabet.size()) + ")."};
  }

  std::array<bool, 256> seen{};
  for (size_t i = 0; i < alphabet.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(alphabet[i]);
    if (!IsPrintableNonSpaceAscii(c)) {
      return {false, "Alphabet must use printable non-space ASCII characters."};
    }
    if (seen[c]) {
      return {false, std::string("Duplicate character in alphabet: '") +
                         static_cast<char>(c) + "'."};
    }
    seen[c] = true;
  }

  if (emitPadding) {
    if (padChar == '\0') {
      return {false, "Padding char is required when padding is enabled."};
    }
    const unsigned char pc = static_cast<unsigned char>(padChar);
    if (!IsPrintableNonSpaceAscii(pc)) {
      return {false, "Padding char must be printable non-space ASCII."};
    }
    if (seen[pc]) {
      return {false, std::string("Padding char '") + padChar +
                         "' conflicts with alphabet."};
    }
  }
  return {true, ""};
}

inline void SanitizePluginOptions(PluginOptions &opt) {
  if (opt.eolMode < 0 || opt.eolMode > 2)
    opt.eolMode = 0;
  opt.formatSpaces = NormalizeIndentSpaces(opt.formatSpaces);

  const int dock = static_cast<int>(opt.treeDockPos);
  if (dock < 0 || dock > 2)
    opt.treeDockPos = TreeDockPos::kRight;

  const int b64p = static_cast<int>(opt.base64.preset);
  if (b64p < 0 || b64p > 6)
    opt.base64.preset = Base64Preset::kStandard;

  if (opt.base64.lineWrap != 0 && opt.base64.lineWrap != 64 &&
      opt.base64.lineWrap != 76) {
    opt.base64.lineWrap = 0;
  }

  if (!ValidateBase64Config(opt.base64.alphabet, opt.base64.emitPadding,
                              opt.base64.padChar)
           .ok) {
    opt.base64 = MakeBase64Preset(Base64Preset::kStandard);
  }

  const int hexSep = static_cast<int>(opt.hex.separator);
  if (hexSep < 0 || hexSep > 4)
    opt.hex.separator = HexSeparator::kSpace;

  const int hFmt = static_cast<int>(opt.hash.format);
  if (hFmt < 0 || hFmt > 2)
    opt.hash.format = HashOutputFormat::kLowerHex;

  const int hAct = static_cast<int>(opt.hash.action);
  if (hAct < 0 || hAct > 1)
    opt.hash.action = HashOutputAction::kReplaceSelection;

  const int tFmt = static_cast<int>(opt.time.dateFormat);
  if (tFmt < 0 || tFmt > 1)
    opt.time.dateFormat = TimeDateFormat::kStandard;

  const int tUnit = static_cast<int>(opt.time.timestampUnit);
  if (tUnit < 0 || tUnit > 2)
    opt.time.timestampUnit = TimestampOutputUnit::kAuto;
}
