#include "jsonl_utils.h"
#include "json_utils.h"
#include <cctype>
#include <string_view>

namespace {

size_t SkipBom(std::string_view input) noexcept {
  if (input.size() >= 3 && static_cast<unsigned char>(input[0]) == 0xEF &&
      static_cast<unsigned char>(input[1]) == 0xBB &&
      static_cast<unsigned char>(input[2]) == 0xBF) {
    return 3;
  }
  return 0;
}

bool IsBlankOrCommentOnly(std::string_view line, bool allowJson5) noexcept {
  size_t i = 0;
  const size_t n = line.size();
  while (i < n) {
    const unsigned char c = static_cast<unsigned char>(line[i]);
    if (std::isspace(c)) {
      ++i;
      continue;
    }
    if (allowJson5 && c == '/' && i + 1 < n) {
      if (line[i + 1] == '/') {
        return true; // Rest of line is a line comment
      }
      if (line[i + 1] == '*') {
        size_t close = line.find("*/", i + 2);
        if (close == std::string_view::npos) {
          return true; // Unclosed block comment occupies rest of line
        }
        i = close + 2;
        continue;
      }
    }
    return false;
  }
  return true;
}

} // namespace

bool TryParseJsonLines(const std::string &input,
                       nlohmann::ordered_json &outJson, bool allowJson5) {
  outJson = nlohmann::ordered_json::array();
  if (input.empty())
    return false;

  size_t start = SkipBom(input);
  size_t end = 0;
  int validLinesCount = 0;

  while (end != std::string::npos && start < input.length()) {
    end = input.find('\n', start);
    const size_t len =
        (end == std::string::npos) ? (input.length() - start) : (end - start);
    const bool hasCR = (len > 0 && input[start + len - 1] == '\r');
    const size_t textLen = hasCR ? (len - 1) : len;

    const char *first = input.data() + start;
    const char *last = first + textLen;
    const std::string_view lineView(first, textLen);

    if (!IsBlankOrCommentOnly(lineView, allowJson5)) {
      nlohmann::ordered_json parsed =
          nlohmann::ordered_json::parse(first, last, nullptr, false,
                                        allowJson5);
      if (parsed.is_discarded() && allowJson5) {
        std::string fixed = ConvertJson5ToJson(lineView);
        parsed = nlohmann::ordered_json::parse(fixed, nullptr, false, true);
      }
      if (parsed.is_discarded()) {
        outJson.clear();
        return false;
      }
      outJson.push_back(std::move(parsed));
      ++validLinesCount;
    }

    start = (end == std::string::npos) ? std::string::npos : (end + 1);
  }

  if (validLinesCount <= 1) {
    outJson.clear();
    return false;
  }
  return true;
}

bool ProcessJsonLines(const std::string &input, JsonLineMode mode,
                      std::string &resultUtf8, bool allowJson5,
                      bool ensureAscii) {
  if (input.empty())
    return false;

  std::string result;
  result.reserve(input.size() + 256);

  size_t start = SkipBom(input);
  size_t end = 0;
  int validLinesCount = 0;

  while (end != std::string::npos && start < input.length()) {
    end = input.find('\n', start);
    const size_t len =
        (end == std::string::npos) ? (input.length() - start) : (end - start);
    const bool hasCR = (len > 0 && input[start + len - 1] == '\r');
    const size_t textLen = hasCR ? (len - 1) : len;

    const char *first = input.data() + start;
    const char *last = first + textLen;
    const std::string_view lineView(first, textLen);

    if (IsBlankOrCommentOnly(lineView, allowJson5)) {
      result.append(input, start, len);
      if (end != std::string::npos)
        result.push_back('\n');
    } else {
      std::string dumped;
      if (mode == JsonLineMode::kSort) {
        nlohmann::json parsed =
            nlohmann::json::parse(first, last, nullptr, false, allowJson5);
        if (parsed.is_discarded() && allowJson5) {
          std::string fixed = ConvertJson5ToJson(lineView);
          parsed = nlohmann::json::parse(fixed, nullptr, false, true);
        }
        if (parsed.is_discarded())
          return false;
        dumped = parsed.dump(-1, ' ', ensureAscii);
      } else {
        nlohmann::ordered_json parsed = nlohmann::ordered_json::parse(
            first, last, nullptr, false, allowJson5);
        if (parsed.is_discarded() && allowJson5) {
          std::string fixed = ConvertJson5ToJson(lineView);
          parsed = nlohmann::ordered_json::parse(fixed, nullptr, false, true);
        }
        if (parsed.is_discarded())
          return false;
        dumped = parsed.dump(-1, ' ', ensureAscii);
      }

      result.append(dumped);
      if (hasCR)
        result.push_back('\r');
      if (end != std::string::npos)
        result.push_back('\n');
      ++validLinesCount;
    }

    start = (end == std::string::npos) ? std::string::npos : (end + 1);
  }

  if (validLinesCount <= 1)
    return false;

  resultUtf8 = std::move(result);
  return true;
}
