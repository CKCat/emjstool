#include "json_utils.h"
#include <cctype>
#include <cstdint>

namespace {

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

size_t SkipWsAndComments(const std::string &input, size_t pos) {
  while (pos < input.size()) {
    const unsigned char ch = static_cast<unsigned char>(input[pos]);
    if (std::isspace(ch)) {
      ++pos;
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

} // namespace

std::string ConvertJson5ToJson(const std::string &input) {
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

  for (size_t i = 0; i < input.size(); ++i) {
    const char c = input[i];
    const unsigned char uc = static_cast<unsigned char>(c);

    switch (state) {
    case State::kNormal:
      if (c == '/' && i + 1 < input.size()) {
        if (input[i + 1] == '/') {
          state = State::kLineComment;
          ++i;
          continue;
        }
        if (input[i + 1] == '*') {
          state = State::kBlockComment;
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
        while (j < input.size() &&
               IsIdentPart(static_cast<unsigned char>(input[j]))) {
          ++j;
        }
        const size_t k = SkipWsAndComments(input, j);
        if (k < input.size() && input[k] == ':') {
          out.push_back('"');
          out.append(input, i, j - i);
          out.push_back('"');
        } else {
          out.append(input, i, j - i);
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
        if (j > i + 2 && !overflow) {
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

      // JSON5 trailing decimal point (5. -> 5.0)
      if (c == '.' && i > 0 &&
          std::isdigit(static_cast<unsigned char>(input[i - 1]))) {
        const bool nextIsDigit =
            (i + 1 < input.size() &&
             std::isdigit(static_cast<unsigned char>(input[i + 1])));
        if (!nextIsDigit) {
          const bool nextIsExp =
              (i + 1 < input.size() &&
               (input[i + 1] == 'e' || input[i + 1] == 'E'));
          if (!nextIsExp) {
            out += ".0";
            canStartNumber = false;
            continue;
          }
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
      if (c == '\\') {
        if (i + 1 < input.size() && input[i + 1] == '\n') {
          ++i; // JSON5 line continuation
        } else if (i + 2 < input.size() && input[i + 1] == '\r' &&
                   input[i + 2] == '\n') {
          i += 2; // JSON5 CRLF line continuation
        } else {
          out.push_back(c);
          if (i + 1 < input.size())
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
      if (c == '\\') {
        if (i + 1 < input.size() && input[i + 1] == '\n') {
          ++i; // JSON5 line continuation
        } else if (i + 2 < input.size() && input[i + 1] == '\r' &&
                   input[i + 2] == '\n') {
          i += 2; // JSON5 CRLF line continuation
        } else if (i + 1 < input.size()) {
          const char next = input[++i];
          if (next == '\'')
            out.push_back('\'');
          else if (next == '"')
            out += "\\\"";
          else {
            out.push_back('\\');
            out.push_back(next);
          }
        } else {
          out.push_back('\\');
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
        ++i;
      } else if (c == '\n') {
        out.push_back('\n');
      }
      break;
    }
  }
  return out;
}
