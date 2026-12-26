#include "jsonl_utils.h"
#include "json_utils.h"
#include <cctype>

namespace {

size_t SkipBom(const std::string &input) noexcept {
  if (input.size() >= 3 && static_cast<unsigned char>(input[0]) == 0xEF &&
      static_cast<unsigned char>(input[1]) == 0xBB &&
      static_cast<unsigned char>(input[2]) == 0xBF) {
    return 3;
  }
  return 0;
}

bool IsBlankRange(const char *first, const char *last) noexcept {
  for (const char *p = first; p != last; ++p) {
    if (!std::isspace(static_cast<unsigned char>(*p)))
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

    if (!IsBlankRange(first, last)) {
      nlohmann::ordered_json parsed =
          nlohmann::ordered_json::parse(first, last, nullptr, false,
                                        allowJson5);
      if (parsed.is_discarded() && allowJson5) {
        std::string line(first, last);
        std::string fixed = ConvertJson5ToJson(line);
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

    if (IsBlankRange(first, last)) {
      result.append(input, start, len);
      if (end != std::string::npos)
        result.push_back('\n');
    } else {
      std::string dumped;
      if (mode == JsonLineMode::kSort) {
        nlohmann::json parsed =
            nlohmann::json::parse(first, last, nullptr, false, allowJson5);
        if (parsed.is_discarded() && allowJson5) {
          std::string fixed = ConvertJson5ToJson(std::string(first, last));
          parsed = nlohmann::json::parse(fixed, nullptr, false, true);
        }
        if (parsed.is_discarded())
          return false;
        dumped = parsed.dump(-1, ' ', ensureAscii);
      } else {
        nlohmann::ordered_json parsed = nlohmann::ordered_json::parse(
            first, last, nullptr, false, allowJson5);
        if (parsed.is_discarded() && allowJson5) {
          std::string fixed = ConvertJson5ToJson(std::string(first, last));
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
