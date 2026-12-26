#include "json_locator.h"
#include "string_utils.h"
#include <charconv>
#include <cstdint>
#include <cwctype>
#include <vector>

namespace {

std::string UnescapeJsonPointerToken(const std::string &token) {
  std::string out;
  out.reserve(token.size());
  for (size_t i = 0; i < token.size(); ++i) {
    if (token[i] == '~' && i + 1 < token.size()) {
      if (token[i + 1] == '0') {
        out.push_back('~');
        ++i;
        continue;
      }
      if (token[i + 1] == '1') {
        out.push_back('/');
        ++i;
        continue;
      }
    }
    out.push_back(token[i]);
  }
  return out;
}

std::vector<std::string> SplitJsonPointer(const std::string &path) {
  std::vector<std::string> parts;
  if (path.empty())
    return parts;
  size_t i = (path[0] == '/') ? 1 : 0;
  std::string cur;
  for (; i < path.size(); ++i) {
    if (path[i] == '/') {
      parts.push_back(UnescapeJsonPointerToken(cur));
      cur.clear();
    } else {
      cur.push_back(path[i]);
    }
  }
  parts.push_back(UnescapeJsonPointerToken(cur));
  return parts;
}

bool TryParseIndex(const std::string &s, size_t &outIdx) {
  if (s.empty())
    return false;
  const char *begin = s.data();
  const char *end = begin + s.size();
  auto fc = std::from_chars(begin, end, outIdx);
  return fc.ec == std::errc{} && fc.ptr == end;
}

int HexValW(wchar_t c) noexcept {
  if (c >= L'0' && c <= L'9')
    return c - L'0';
  if (c >= L'A' && c <= L'F')
    return 10 + (c - L'A');
  if (c >= L'a' && c <= L'f')
    return 10 + (c - L'a');
  return -1;
}

void SkipTrivia(const wchar_t *&p, const wchar_t *end) {
  while (p < end) {
    if (iswspace(*p)) {
      ++p;
      continue;
    }
    if (*p == L'/' && p + 1 < end && p[1] == L'/') {
      p += 2;
      while (p < end && *p != L'\n')
        ++p;
      continue;
    }
    if (*p == L'/' && p + 1 < end && p[1] == L'*') {
      p += 2;
      while (p + 1 < end && !(p[0] == L'*' && p[1] == L'/'))
        ++p;
      p = (p + 1 < end) ? (p + 2) : end;
      continue;
    }
    break;
  }
}

bool ParseHex4(const wchar_t *p, const wchar_t *end, uint16_t &out) {
  if (p + 4 > end)
    return false;
  uint16_t val = 0;
  for (int i = 0; i < 4; ++i) {
    int d = HexValW(p[i]);
    if (d < 0)
      return false;
    val = static_cast<uint16_t>((val << 4) | d);
  }
  out = val;
  return true;
}

bool ParseQuotedString(const wchar_t *&p, const wchar_t *end,
                       std::wstring &outDecoded) {
  outDecoded.clear();
  if (p >= end || (*p != L'"' && *p != L'\''))
    return false;
  const wchar_t quote = *p++;
  while (p < end) {
    const wchar_t c = *p++;
    if (c == quote) {
      return true;
    }
    if (c == L'\\' && p < end) {
      const wchar_t esc = *p++;
      switch (esc) {
      case L'"':
      case L'\'':
      case L'\\':
      case L'/':
        outDecoded.push_back(esc);
        break;
      case L'b':
        outDecoded.push_back(L'\b');
        break;
      case L'f':
        outDecoded.push_back(L'\f');
        break;
      case L'n':
        outDecoded.push_back(L'\n');
        break;
      case L'r':
        outDecoded.push_back(L'\r');
        break;
      case L'\r':
        if (p < end && *p == L'\n')
          ++p; // CRLF line continuation
        break;
      case L't':
        outDecoded.push_back(L'\t');
        break;
      case L'\n':
        break; // LF line continuation
      case L'u': {
        uint16_t codeUnit = 0;
        if (ParseHex4(p, end, codeUnit)) {
          outDecoded.push_back(static_cast<wchar_t>(codeUnit));
          p += 4;
        }
        break;
      }
      default:
        outDecoded.push_back(esc);
        break;
      }
    } else {
      outDecoded.push_back(c);
    }
  }
  return false;
}

bool ParseBareKey(const wchar_t *&p, const wchar_t *end,
                  std::wstring &outKey) {
  outKey.clear();
  const wchar_t *start = p;
  while (p < end) {
    const wchar_t c = *p;
    if (iswspace(c) || c == L':' || c == L',' || c == L'{' || c == L'}' ||
        c == L'[' || c == L']' || c == L'"' || c == L'\'' ||
        (c == L'/' && p + 1 < end && (p[1] == L'/' || p[1] == L'*'))) {
      break;
    }
    ++p;
  }
  if (p == start)
    return false;
  outKey.assign(start, p);
  return true;
}

void SkipQuotedString(const wchar_t *&p, const wchar_t *end) {
  if (p >= end || (*p != L'"' && *p != L'\''))
    return;
  const wchar_t quote = *p++;
  while (p < end) {
    const wchar_t c = *p++;
    if (c == L'\\') {
      if (p < end)
        ++p; // Skip escaped character pair (handles \\" cleanly)
      continue;
    }
    if (c == quote)
      return;
  }
}

void SkipValue(const wchar_t *&p, const wchar_t *end) {
  SkipTrivia(p, end);
  if (p >= end)
    return;

  if (*p == L'{' || *p == L'[') {
    int depth = 1;
    ++p;
    while (p < end && depth > 0) {
      SkipTrivia(p, end);
      if (p >= end)
        break;
      const wchar_t c = *p;
      if (c == L'"' || c == L'\'') {
        SkipQuotedString(p, end);
      } else if (c == L'{' || c == L'[') {
        ++depth;
        ++p;
      } else if (c == L'}' || c == L']') {
        --depth;
        ++p;
      } else {
        ++p;
      }
    }
    return;
  }

  if (*p == L'"' || *p == L'\'') {
    SkipQuotedString(p, end);
    return;
  }

  // Primitive literal (number, true, false, null, Infinity, NaN)
  while (p < end) {
    const wchar_t c = *p;
    if (iswspace(c) || c == L',' || c == L']' || c == L'}' ||
        (c == L'/' && p + 1 < end && (p[1] == L'/' || p[1] == L'*'))) {
      break;
    }
    ++p;
  }
}

bool IsBlankLineW(const wchar_t *first, const wchar_t *last) noexcept {
  for (const wchar_t *p = first; p < last; ++p) {
    if (!iswspace(*p))
      return false;
  }
  return true;
}

} // namespace

SourceSpan LocateJsonPointer(const std::wstring &text,
                             const std::string &jsonPointer,
                             bool isJsonLines) {
  if (text.empty())
    return {};

  const wchar_t *docStart = text.data();
  const wchar_t *docEnd = docStart + text.size();
  const wchar_t *p = docStart;
  const wchar_t *end = docEnd;

  // Skip UTF-16 BOM if present
  if (p < end && *p == 0xFEFF)
    ++p;

  // Per RFC 6901, "" refers to the whole document, while "/" refers to key "".
  if (jsonPointer.empty()) {
    return {static_cast<size_t>(p - docStart),
            static_cast<size_t>(p - docStart), true};
  }

  std::vector<std::string> segments = SplitJsonPointer(jsonPointer);
  size_t segStart = 0;

  if (isJsonLines) {
    size_t targetLine = 0;
    if (!TryParseIndex(segments[0], targetLine))
      return {};

    size_t nonEmptyIdx = 0;
    const wchar_t *lineStart = p;
    bool foundLine = false;
    while (lineStart < docEnd) {
      const wchar_t *lineEnd = lineStart;
      while (lineEnd < docEnd && *lineEnd != L'\n' && *lineEnd != L'\r')
        ++lineEnd;
      const wchar_t *trimmedEnd = lineEnd;
      if (!IsBlankLineW(lineStart, trimmedEnd)) {
        if (nonEmptyIdx == targetLine) {
          p = lineStart;
          end = trimmedEnd;
          foundLine = true;
          break;
        }
        ++nonEmptyIdx;
      }
      if (lineEnd < docEnd) {
        if (*lineEnd == L'\r' && lineEnd + 1 < docEnd && lineEnd[1] == L'\n') {
          lineStart = lineEnd + 2;
        } else {
          lineStart = lineEnd + 1;
        }
      } else {
        lineStart = docEnd;
      }
    }

    if (!foundLine)
      return {};

    if (segments.size() == 1) {
      return {static_cast<size_t>(p - docStart),
              static_cast<size_t>(end - docStart), true};
    }
    segStart = 1;
  }

  for (size_t s = segStart; s < segments.size(); ++s) {
    const std::string &segUtf8 = segments[s];
    const bool isLast = (s + 1 == segments.size());

    SkipTrivia(p, end);
    if (p >= end)
      return {};

    if (*p == L'{') {
      const std::wstring targetKey = utf8_to_utf16(segUtf8);
      ++p; // Enter object
      bool matched = false;
      const wchar_t *lastMatchStart = nullptr;
      const wchar_t *lastMatchEnd = nullptr;
      const wchar_t *lastValueStart = nullptr;

      while (p < end) {
        SkipTrivia(p, end);
        if (p >= end || *p == L'}')
          break;

        const wchar_t *keyStart = p;
        std::wstring key;
        bool ok = false;
        if (*p == L'"' || *p == L'\'') {
          ok = ParseQuotedString(p, end, key);
        } else {
          ok = ParseBareKey(p, end, key);
        }
        if (!ok)
          return {};
        const wchar_t *keyEnd = p;

        SkipTrivia(p, end);
        if (p >= end || *p != L':')
          return {};
        ++p; // Skip ':'

        if (key == targetKey) {
          matched = true;
          lastMatchStart = keyStart;
          lastMatchEnd = keyEnd;
          lastValueStart = p;
        }

        // Skip value and continue scanning so duplicate keys match the last definition (aligned with DOM)
        SkipValue(p, end);
        SkipTrivia(p, end);
        if (p < end && *p == L',') {
          ++p;
          continue;
        }
        break;
      }

      if (!matched)
        return {};
      if (isLast) {
        return {static_cast<size_t>(lastMatchStart - docStart),
                static_cast<size_t>(lastMatchEnd - docStart), true};
      }
      p = lastValueStart;
    } else if (*p == L'[') {
      size_t targetIdx = 0;
      if (!TryParseIndex(segUtf8, targetIdx))
        return {};

      ++p; // Enter array
      bool foundElem = false;
      for (size_t idx = 0; p < end; ++idx) {
        SkipTrivia(p, end);
        if (p >= end || *p == L']')
          break;

        if (idx == targetIdx) {
          const wchar_t *elemStart = p;
          if (isLast) {
            SkipValue(p, end);
            return {static_cast<size_t>(elemStart - docStart),
                    static_cast<size_t>(p - docStart), true};
          }
          foundElem = true;
          break;
        }

        SkipValue(p, end);
        SkipTrivia(p, end);
        if (p < end && *p == L',') {
          ++p;
          continue;
        }
        break;
      }

      if (!foundElem)
        return {};
    } else {
      return {};
    }
  }

  return {};
}
