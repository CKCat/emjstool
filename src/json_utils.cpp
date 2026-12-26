#include "json_utils.h"

#include <cctype>
#include <cstdint>

namespace {

constexpr char kHexLower[] = "0123456789abcdef";

bool IsIdentStart(unsigned char c) noexcept {
  return std::isalpha(c) != 0 || c == '_' || c == '$' || c >= 0x80;
}

bool IsIdentPart(unsigned char c) noexcept {
  return std::isalnum(c) != 0 || c == '_' || c == '$' || c >= 0x80;
}

int HexVal(unsigned char c) noexcept {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'A' && c <= 'F')
    return 10 + (c - 'A');
  if (c >= 'a' && c <= 'f')
    return 10 + (c - 'a');
  return -1;
}

bool IsUtf8Nbsp(std::string_view s, size_t pos) noexcept {
  return pos + 1 < s.size() && static_cast<unsigned char>(s[pos]) == 0xC2 &&
         static_cast<unsigned char>(s[pos + 1]) == 0xA0;
}

bool IsUtf8Bom(std::string_view s, size_t pos) noexcept {
  return pos + 2 < s.size() && static_cast<unsigned char>(s[pos]) == 0xEF &&
         static_cast<unsigned char>(s[pos + 1]) == 0xBB &&
         static_cast<unsigned char>(s[pos + 2]) == 0xBF;
}

size_t SkipWsAndComments(std::string_view input, size_t pos) noexcept {
  while (pos < input.size()) {
    const unsigned char ch = static_cast<unsigned char>(input[pos]);
    if (std::isspace(ch)) {
      ++pos;
      continue;
    }
    if (IsUtf8Nbsp(input, pos)) {
      pos += 2;
      continue;
    }
    if (IsUtf8Bom(input, pos)) {
      pos += 3;
      continue;
    }
    if (ch == '/' && pos + 1 < input.size() && input[pos + 1] == '/') {
      pos += 2;
      while (pos < input.size() && input[pos] != '\n')
        ++pos;
      continue;
    }
    if (ch == '/' && pos + 1 < input.size() && input[pos + 1] == '*') {
      pos += 2;
      while (pos + 1 < input.size() &&
             !(input[pos] == '*' && input[pos + 1] == '/')) {
        ++pos;
      }
      pos = (pos + 1 < input.size()) ? (pos + 2) : input.size();
      continue;
    }
    break;
  }
  return pos;
}

// Emits JSON5 string escape extensions (\xHH, \v, \0) into standard JSON output.
// Returns true if handled and advances idx to the last consumed char.
bool TryEmitJson5StringEscape(std::string_view input, size_t &idx,
                              bool isDoubleQuote, std::string &out) {
  const char next = input[idx + 1];
  if (next == '\n') {
    ++idx; // JSON5 LF line continuation
    return true;
  }
  if (next == '\r' && idx + 2 < input.size() && input[idx + 2] == '\n') {
    idx += 2; // JSON5 CRLF line continuation
    return true;
  }
  if (next == 'v') {
    out += "\\u000b";
    ++idx;
    return true;
  }
  if (next == '0' &&
      (idx + 2 >= input.size() ||
       !(input[idx + 2] >= '0' && input[idx + 2] <= '9'))) {
    out += "\\u0000";
    ++idx;
    return true;
  }
  if (next == 'x' && idx + 3 < input.size()) {
    const int hi = HexVal(static_cast<unsigned char>(input[idx + 2]));
    const int lo = HexVal(static_cast<unsigned char>(input[idx + 3]));
    if (hi >= 0 && lo >= 0) {
      out += "\\u00";
      out.push_back(kHexLower[hi]);
      out.push_back(kHexLower[lo]);
      idx += 3;
      return true;
    }
  }
  if (next == '\'') {
    out.push_back('\''); // RFC 8259 forbids \' in double-quoted strings
    ++idx;
    return true;
  }
  if (!isDoubleQuote && next == '"') {
    out += "\\\"";
    ++idx;
    return true;
  }
  return false;
}

} // namespace

std::string ConvertJson5ToJson(std::string_view input) {
  std::string out;
  out.reserve(input.size() + input.size() / 5);
  enum class State {
    kNormal,
    kDoubleString,
    kSingleString,
    kLineComment,
    kBlockComment,
  };
  State state = State::kNormal;
  bool canStartNumber = true;
  bool blockHadNewline = false;

  for (size_t i = 0; i < input.size(); ++i) {
    const char c = input[i];
    const unsigned char uc = static_cast<unsigned char>(c);

    switch (state) {
    case State::kNormal:
      if (IsUtf8Bom(input, i)) {
        i += 2;
        continue;
      }
      if (IsUtf8Nbsp(input, i)) {
        out.push_back(' ');
        i += 1;
        continue;
      }
      if (c == '/' && i + 1 < input.size()) {
        if (input[i + 1] == '/') {
          state = State::kLineComment;
          ++i;
          continue;
        }
        if (input[i + 1] == '*') {
          state = State::kBlockComment;
          blockHadNewline = false;
          ++i;
          continue;
        }
      }
      if (c == '"') {
        state = State::kDoubleString;
        out.push_back(c);
        canStartNumber = false;
        continue;
      }
      if (c == '\'') {
        state = State::kSingleString;
        out.push_back('"');
        canStartNumber = false;
        continue;
      }

      if (IsIdentStart(uc)) {
        size_t j = i;
        while (j < input.size()) {
          if (IsUtf8Nbsp(input, j) || IsUtf8Bom(input, j))
            break;
          if (!IsIdentPart(static_cast<unsigned char>(input[j])))
            break;
          ++j;
        }
        const size_t k = SkipWsAndComments(input, j);
        if (k < input.size() && input[k] == ':') {
          out.push_back('"');
          out.append(input.data() + i, j - i);
          out.push_back('"');
        } else {
          out.append(input.data() + i, j - i);
        }
        i = j - 1;
        canStartNumber = false;
        continue;
      }

      // JSON5 explicit unary '+' before numeric literal
      if (canStartNumber && c == '+' && i + 1 < input.size()) {
        const unsigned char next = static_cast<unsigned char>(input[i + 1]);
        if (std::isdigit(next) || next == '.') {
          continue; // Strip leading '+'
        }
      }

      // JSON5 hexadecimal integer (0x... / 0X...)
      if (canStartNumber && c == '0' && i + 1 < input.size() &&
          (input[i + 1] == 'x' || input[i + 1] == 'X')) {
        size_t j = i + 2;
        uint64_t val = 0;
        bool overflow = false;
        while (j < input.size()) {
          const int hv = HexVal(static_cast<unsigned char>(input[j]));
          if (hv < 0)
            break;
          if (val > (UINT64_MAX - static_cast<uint64_t>(hv)) / 16u) {
            overflow = true;
          } else {
            val = val * 16u + static_cast<uint64_t>(hv);
          }
          ++j;
        }
        const bool badSuffix =
            (j < input.size() &&
             (input[j] == '.' ||
              IsIdentPart(static_cast<unsigned char>(input[j]))));
        if (j > i + 2 && !overflow && !badSuffix) {
          out += std::to_string(val);
          i = j - 1;
          canStartNumber = false;
          continue;
        }
      }

      // JSON5 leading decimal point (.5 -> 0.5)
      if (canStartNumber && c == '.' && i + 1 < input.size() &&
          std::isdigit(static_cast<unsigned char>(input[i + 1]))) {
        out += "0.";
        canStartNumber = false;
        continue;
      }

      // JSON5 trailing decimal point (5. -> 5.0, 5.e2 -> 5.0e2)
      if (c == '.' && i > 0 &&
          std::isdigit(static_cast<unsigned char>(input[i - 1]))) {
        const bool nextIsDigit =
            (i + 1 < input.size() &&
             std::isdigit(static_cast<unsigned char>(input[i + 1])));
        if (!nextIsDigit) {
          out += ".0";
          canStartNumber = false;
          continue;
        }
      }

      if (c == ',') {
        const size_t j = SkipWsAndComments(input, i + 1);
        if (j < input.size() && (input[j] == '}' || input[j] == ']')) {
          canStartNumber = false;
          continue;
        }
        out.push_back(',');
        canStartNumber = true;
        continue;
      }

      out.push_back(c);
      if (c == ':' || c == '[' || c == '{' || c == '-') {
        canStartNumber = true;
      } else if (!std::isspace(uc)) {
        canStartNumber = false;
      }
      break;

    case State::kDoubleString:
      if (c == '\\' && i + 1 < input.size()) {
        if (!TryEmitJson5StringEscape(input, i, true, out)) {
          out.push_back(c);
          out.push_back(input[++i]);
        }
      } else if (c == '"') {
        state = State::kNormal;
        out.push_back(c);
      } else {
        out.push_back(c);
      }
      break;

    case State::kSingleString:
      if (c == '\\' && i + 1 < input.size()) {
        if (!TryEmitJson5StringEscape(input, i, false, out)) {
          out.push_back(c);
          out.push_back(input[++i]);
        }
      } else if (c == '\'') {
        state = State::kNormal;
        out.push_back('"');
      } else if (c == '"') {
        out += "\\\"";
      } else {
        out.push_back(c);
      }
      break;

    case State::kLineComment:
      if (c == '\n') {
        state = State::kNormal;
        out.push_back('\n');
      }
      break;

    case State::kBlockComment:
      if (c == '*' && i + 1 < input.size() && input[i + 1] == '/') {
        state = State::kNormal;
        if (!blockHadNewline) {
          out.push_back(' '); // Prevent merging adjacent tokens like [1/*c*/2]
        }
        ++i;
      } else if (c == '\n') {
        blockHadNewline = true;
        out.push_back('\n');
      }
      break;
    }
  }
  return out;
}
