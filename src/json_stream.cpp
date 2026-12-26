#include "json_stream.h"
#include "json_utils.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstring>
#include <nlohmann/json.hpp>

namespace {

constexpr size_t kMaxSaxDepth = 4096;
constexpr size_t kMaxDomDepth = 1024;
constexpr char kHexLower[] = "0123456789abcdef";

size_t SkipUtf8Bom(std::string_view s) noexcept {
  if (s.size() >= 3 && static_cast<unsigned char>(s[0]) == 0xEF &&
      static_cast<unsigned char>(s[1]) == 0xBB &&
      static_cast<unsigned char>(s[2]) == 0xBF) {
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
      if (line[i + 1] == '/')
        return true;
      if (line[i + 1] == '*') {
        const size_t close = line.find("*/", i + 2);
        if (close == std::string_view::npos)
          return true;
        i = close + 2;
        continue;
      }
    }
    return false;
  }
  return true;
}

std::string NormalizeEol(std::string_view input, bool keepIndent,
                         std::string_view targetEol) {
  std::string out;
  out.reserve(input.size() + input.size() / 16);
  const bool useCrlf = (targetEol == "\r\n");

  for (size_t i = 0; i < input.size(); ++i) {
    const char c = input[i];
    if (c == '\r')
      continue;
    if (c == '\n') {
      if (!keepIndent) {
        while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) {
          out.pop_back();
        }
      }
      if (useCrlf)
        out.push_back('\r');
      out.push_back('\n');
    } else {
      out.push_back(c);
    }
  }
  return out;
}

void AppendHex4(std::string &out, uint32_t v) {
  out.push_back('\\');
  out.push_back('u');
  out.push_back(kHexLower[(v >> 12) & 0x0F]);
  out.push_back(kHexLower[(v >> 8) & 0x0F]);
  out.push_back(kHexLower[(v >> 4) & 0x0F]);
  out.push_back(kHexLower[v & 0x0F]);
}

void AppendEscapedJsonString(std::string &out, std::string_view s,
                             bool ensureAscii) {
  out.push_back('"');
  const size_t n = s.size();
  for (size_t i = 0; i < n; ++i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    switch (c) {
    case '"':
      out += "\\\"";
      break;
    case '\\':
      out += "\\\\";
      break;
    case '\b':
      out += "\\b";
      break;
    case '\f':
      out += "\\f";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\t':
      out += "\\t";
      break;
    default:
      if (c < 0x20) {
        AppendHex4(out, c);
      } else if (c < 0x80 || !ensureAscii) {
        out.push_back(static_cast<char>(c));
      } else {
        uint32_t cp = 0;
        size_t extra = 0;
        if ((c & 0xE0) == 0xC0) {
          cp = c & 0x1F;
          extra = 1;
        } else if ((c & 0xF0) == 0xE0) {
          cp = c & 0x0F;
          extra = 2;
        } else if ((c & 0xF8) == 0xF0) {
          cp = c & 0x07;
          extra = 3;
        }
        bool valid = (extra > 0 && i + extra < n);
        if (valid) {
          for (size_t j = 1; j <= extra; ++j) {
            const unsigned char cont = static_cast<unsigned char>(s[i + j]);
            if ((cont & 0xC0) != 0x80) {
              valid = false;
              break;
            }
            cp = (cp << 6) | (cont & 0x3F);
          }
        }
        if (valid &&
            ((extra == 1 && cp < 0x80) || (extra == 2 && cp < 0x800) ||
             (extra == 3 && (cp < 0x10000 || cp > 0x10FFFF)) ||
             (cp >= 0xD800 && cp <= 0xDFFF))) {
          valid = false;
        }
        if (valid) {
          if (cp <= 0xFFFF) {
            AppendHex4(out, cp);
          } else {
            const uint32_t u = cp - 0x10000;
            const uint32_t hi = 0xD800 + (u >> 10);
            const uint32_t lo = 0xDC00 + (u & 0x3FF);
            AppendHex4(out, hi);
            AppendHex4(out, lo);
          }
          i += extra;
        } else {
          out.push_back(static_cast<char>(c));
        }
      }
      break;
    }
  }
  out.push_back('"');
}

void EscapeJsonPointerToken(std::string_view key, std::string &out) {
  for (char c : key) {
    if (c == '~')
      out += "~0";
    else if (c == '/')
      out += "~1";
    else
      out.push_back(c);
  }
}

std::string TruncateUtf8Safe(std::string_view s, size_t maxBytes,
                             bool &truncated) {
  if (s.size() <= maxBytes) {
    truncated = false;
    return std::string(s);
  }
  truncated = true;
  size_t len = maxBytes;
  while (len > 0 && (static_cast<unsigned char>(s[len]) & 0xC0) == 0x80) {
    --len;
  }
  return std::string(s.data(), len);
}

unsigned char AsciiLowerByte(unsigned char c) noexcept {
  return (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c + ('a' - 'A'))
                                : c;
}

bool IsAsciiAlpha(unsigned char c) noexcept {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool ContainsAsciiNoSpace(std::string_view haystack,
                          std::string_view needleLower) noexcept {
  const size_t nLen = needleLower.size();
  if (nLen == 0)
    return true;
  if (nLen > haystack.size())
    return false;
  const char *h = haystack.data();
  const char *n = needleLower.data();
  const size_t limit = haystack.size() - nLen;
  const unsigned char c0 = static_cast<unsigned char>(n[0]);
  const bool c0Alpha = (c0 >= 'a' && c0 <= 'z');

  if (!c0Alpha) {
    size_t i = 0;
    while (i <= limit) {
      const void *hit = std::memchr(h + i, c0, limit - i + 1);
      if (hit == nullptr)
        return false;
      const size_t pos = static_cast<size_t>(static_cast<const char *>(hit) - h);
      size_t j = 1;
      while (j < nLen &&
             AsciiLowerByte(static_cast<unsigned char>(h[pos + j])) ==
                 static_cast<unsigned char>(n[j])) {
        ++j;
      }
      if (j == nLen)
        return true;
      i = pos + 1;
    }
    return false;
  }

  for (size_t i = 0; i <= limit; ++i) {
    if (static_cast<unsigned char>(h[i] | 0x20) != c0)
      continue;
    size_t j = 1;
    while (j < nLen &&
           AsciiLowerByte(static_cast<unsigned char>(h[i + j])) ==
               static_cast<unsigned char>(n[j])) {
      ++j;
    }
    if (j == nLen)
      return true;
  }
  return false;
}

bool ContainsCaseInsensitiveUtf8(std::string_view haystack,
                                 std::string_view needleLower,
                                 bool hasAsciiAlpha) noexcept {
  if (!hasAsciiAlpha) {
    return haystack.find(needleLower) != std::string_view::npos;
  }
  return ContainsAsciiNoSpace(haystack, needleLower);
}

bool ContainsQuery(std::string_view haystack, std::string_view needleLower,
                   bool hasAsciiAlpha, bool hasSpace,
                   bool normalizeSpace) noexcept {
  if (needleLower.empty())
    return true;
  if (!hasSpace) {
    return ContainsCaseInsensitiveUtf8(haystack, needleLower, hasAsciiAlpha);
  }
  if (!normalizeSpace) {
    return hasAsciiAlpha ? ContainsAsciiNoSpace(haystack, needleLower)
                         : (haystack.find(needleLower) !=
                            std::string_view::npos);
  }
  if (needleLower.size() > haystack.size())
    return false;
  auto norm = [](unsigned char c) noexcept -> unsigned char {
    if (c == '\r' || c == '\n' || c == '\t')
      return ' ';
    return AsciiLowerByte(c);
  };
  const size_t nLen = needleLower.size();
  const size_t limit = haystack.size() - nLen;
  for (size_t i = 0; i <= limit; ++i) {
    size_t j = 0;
    while (j < nLen &&
           norm(static_cast<unsigned char>(haystack[i + j])) ==
               static_cast<unsigned char>(needleLower[j])) {
      ++j;
    }
    if (j == nLen)
      return true;
  }
  return false;
}

std::string LowerAsciiInUtf8(std::string_view s) {
  std::string out(s);
  for (char &ch : out) {
    ch = static_cast<char>(AsciiLowerByte(static_cast<unsigned char>(ch)));
  }
  return out;
}

struct Utf8PosScanner {
  const char *p = nullptr;
  const char *end = nullptr;
  uint32_t line = 0;
  uint32_t col = 0;

  explicit Utf8PosScanner(std::string_view s) noexcept
      : p(s.data()), end(s.data() + s.size()) {}

  void Advance() noexcept {
    if (p >= end)
      return;
    const unsigned char c = static_cast<unsigned char>(*p);
    if (c == '\r') {
      ++p;
      if (p < end && *p == '\n')
        ++p;
      ++line;
      col = 0;
    } else if (c == '\n') {
      ++p;
      ++line;
      col = 0;
    } else if (c < 0x80) {
      ++p;
      ++col;
    } else if ((c & 0xC0) != 0x80) {
      ++p;
      col += ((c & 0xF8) == 0xF0) ? 2u : 1u;
      while (p < end && (static_cast<unsigned char>(*p) & 0xC0) == 0x80) {
        ++p;
      }
    } else {
      ++p;
    }
  }

  void SkipTrivia() noexcept {
    while (p < end) {
      const unsigned char c = static_cast<unsigned char>(*p);
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' ||
          c == '\f') {
        Advance();
        continue;
      }
      if (c == 0xC2 && p + 1 < end &&
          static_cast<unsigned char>(p[1]) == 0xA0) {
        p += 2;
        ++col;
        continue;
      }
      if (c == '/' && p + 1 < end) {
        if (p[1] == '/') {
          p += 2;
          col += 2;
          while (p < end && *p != '\n' && *p != '\r') {
            Advance();
          }
          continue;
        }
        if (p[1] == '*') {
          p += 2;
          col += 2;
          while (p < end) {
            if (p[0] == '*' && p + 1 < end && p[1] == '/') {
              p += 2;
              col += 2;
              break;
            }
            Advance();
          }
          continue;
        }
      }
      break;
    }
  }

  bool SkipQuotedString() noexcept {
    if (p >= end || (*p != '"' && *p != '\''))
      return false;
    const char quote = *p;
    Advance();
    while (p < end) {
      if (*p == '\\') {
        Advance();
        if (p < end)
          Advance();
        continue;
      }
      if (*p == quote) {
        Advance();
        return true;
      }
      Advance();
    }
    return false;
  }

  bool SkipBareKey() noexcept {
    const char *start = p;
    while (p < end) {
      const unsigned char c = static_cast<unsigned char>(*p);
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' ||
          c == '\f' || c == ':' || c == ',' || c == '{' || c == '}' ||
          c == '[' || c == ']' || c == '"' || c == '\'') {
        break;
      }
      if (c == 0xC2 && p + 1 < end &&
          static_cast<unsigned char>(p[1]) == 0xA0) {
        break;
      }
      if (c == '/' && p + 1 < end && (p[1] == '/' || p[1] == '*')) {
        break;
      }
      Advance();
    }
    return p != start;
  }

  void SkipPrimitive() noexcept {
    while (p < end) {
      const unsigned char c = static_cast<unsigned char>(*p);
      if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' ||
          c == '\f' || c == ',' || c == ']' || c == '}') {
        break;
      }
      if (c == 0xC2 && p + 1 < end &&
          static_cast<unsigned char>(p[1]) == 0xA0) {
        break;
      }
      if (c == '/' && p + 1 < end && (p[1] == '/' || p[1] == '*')) {
        break;
      }
      Advance();
    }
  }
};

void ScanValuePositions(Utf8PosScanner &sc, std::vector<JsonTreeNode> &nodes,
                        uint32_t rootNodeIdx,
                        const std::atomic<uint64_t> *cancelGen = nullptr,
                        uint64_t expectedGen = 0) {
  if (rootNodeIdx >= nodes.size())
    return;

  struct ScanFrame {
    uint32_t containerIdx = kInvalidNodeIndex;
    uint32_t nextChildIdx = kInvalidNodeIndex;
    bool isArray = false;
  };

  auto assignPos = [&](uint32_t idx, uint32_t line, uint32_t colStart,
                       uint32_t colEnd) noexcept {
    nodes[idx].srcLine = line;
    nodes[idx].srcColStart = colStart;
    nodes[idx].srcColEnd = colEnd;
  };

  std::vector<ScanFrame> stack;
  uint32_t currentNode = rootNodeIdx;
  bool expectValue = true;
  size_t visited = 0;

  for (;;) {
    if (cancelGen != nullptr && ((++visited & 0xFFu) == 0) &&
        cancelGen->load(std::memory_order_acquire) != expectedGen) {
      return;
    }
    if (expectValue) {
      sc.SkipTrivia();
      if (sc.p >= sc.end || currentNode >= nodes.size())
        return;

      const uint32_t startLine = sc.line;
      const uint32_t startCol = sc.col;
      const char ch = *sc.p;
      const JsonTreeNode &node = nodes[currentNode];
      const bool shouldRecordValuePos = node.isRoot || node.isArrayElement;

      if (ch == '{' && node.kind == JsonNodeKind::kObject) {
        if (shouldRecordValuePos)
          assignPos(currentNode, startLine, startCol, startCol + 1);
        sc.Advance();
        stack.push_back({currentNode, node.firstChild, false});
        expectValue = false;
      } else if (ch == '[' && node.kind == JsonNodeKind::kArray) {
        if (shouldRecordValuePos)
          assignPos(currentNode, startLine, startCol, startCol + 1);
        sc.Advance();
        stack.push_back({currentNode, node.firstChild, true});
        expectValue = false;
      } else if (ch == '"' || ch == '\'') {
        if (!sc.SkipQuotedString())
          return;
        if (shouldRecordValuePos) {
          const uint32_t endCol = (sc.line == startLine) ? sc.col : startCol;
          assignPos(currentNode, startLine, startCol, endCol);
        }
        expectValue = false;
      } else {
        sc.SkipPrimitive();
        if (shouldRecordValuePos) {
          const uint32_t endCol = (sc.line == startLine) ? sc.col : startCol;
          assignPos(currentNode, startLine, startCol, endCol);
        }
        expectValue = false;
      }
      continue;
    }

    if (stack.empty())
      return;

    ScanFrame &top = stack.back();
    sc.SkipTrivia();
    if (sc.p >= sc.end)
      return;

    if (!top.isArray) {
      if (*sc.p == '}') {
        sc.Advance();
        stack.pop_back();
        continue;
      }
      if (*sc.p == ',') {
        sc.Advance();
        sc.SkipTrivia();
        if (sc.p >= sc.end)
          return;
        if (*sc.p == '}') {
          sc.Advance();
          stack.pop_back();
          continue;
        }
      }
      if (top.nextChildIdx == kInvalidNodeIndex ||
          top.nextChildIdx >= nodes.size()) {
        return;
      }
      const uint32_t keyLine = sc.line;
      const uint32_t keyColStart = sc.col;
      bool keyOk = false;
      if (*sc.p == '"' || *sc.p == '\'') {
        keyOk = sc.SkipQuotedString();
      } else {
        keyOk = sc.SkipBareKey();
      }
      if (!keyOk)
        return;
      const uint32_t keyColEnd = (sc.line == keyLine) ? sc.col : keyColStart;
      assignPos(top.nextChildIdx, keyLine, keyColStart, keyColEnd);

      sc.SkipTrivia();
      if (sc.p >= sc.end || *sc.p != ':')
        return;
      sc.Advance();

      currentNode = top.nextChildIdx;
      top.nextChildIdx = nodes[currentNode].nextSibling;
      expectValue = true;
    } else {
      if (*sc.p == ']') {
        sc.Advance();
        stack.pop_back();
        continue;
      }
      if (*sc.p == ',') {
        sc.Advance();
        sc.SkipTrivia();
        if (sc.p >= sc.end)
          return;
        if (*sc.p == ']') {
          sc.Advance();
          stack.pop_back();
          continue;
        }
      }
      if (top.nextChildIdx == kInvalidNodeIndex ||
          top.nextChildIdx >= nodes.size()) {
        return;
      }
      currentNode = top.nextChildIdx;
      top.nextChildIdx = nodes[currentNode].nextSibling;
      expectValue = true;
    }
  }
}

void PopulateSingleDocPositions(std::string_view rawUtf8, size_t bomLen,
                                std::vector<JsonTreeNode> &nodes,
                                const std::atomic<uint64_t> *cancelGen,
                                uint64_t expectedGen) {
  if (nodes.empty())
    return;
  Utf8PosScanner sc(rawUtf8);
  if (bomLen > 0) {
    sc.p += bomLen;
    sc.col = 1;
  }
  ScanValuePositions(sc, nodes, 0, cancelGen, expectedGen);
}

void PopulateJsonLinesPositions(std::string_view rawUtf8, size_t bomLen,
                                bool allowJson5,
                                std::vector<JsonTreeNode> &nodes,
                                const std::atomic<uint64_t> *cancelGen,
                                uint64_t expectedGen) {
  if (nodes.empty())
    return;
  nodes[0].srcLine = 0;
  nodes[0].srcColStart = 0;
  nodes[0].srcColEnd = 0;

  uint32_t chIdx = nodes[0].firstChild;
  uint32_t physLine = 0;
  size_t pos = 0;
  const size_t n = rawUtf8.size();

  while (pos < n && chIdx != kInvalidNodeIndex && chIdx < nodes.size()) {
    if (cancelGen != nullptr &&
        cancelGen->load(std::memory_order_acquire) != expectedGen) {
      return;
    }
    size_t lineEnd = pos;
    while (lineEnd < n && rawUtf8[lineEnd] != '\n' && rawUtf8[lineEnd] != '\r')
      ++lineEnd;

    std::string_view line = rawUtf8.substr(pos, lineEnd - pos);
    size_t lineBom = 0;
    if (physLine == 0 && bomLen > 0 && line.size() >= bomLen) {
      lineBom = bomLen;
      line.remove_prefix(bomLen);
    }

    if (!IsBlankOrCommentOnly(line, allowJson5)) {
      Utf8PosScanner sc(line);
      sc.line = physLine;
      sc.col = (lineBom > 0) ? 1u : 0u;
      ScanValuePositions(sc, nodes, chIdx, cancelGen, expectedGen);
      chIdx = nodes[chIdx].nextSibling;
    }

    if (lineEnd < n) {
      if (rawUtf8[lineEnd] == '\r' && lineEnd + 1 < n &&
          rawUtf8[lineEnd + 1] == '\n') {
        pos = lineEnd + 2;
      } else {
        pos = lineEnd + 1;
      }
      ++physLine;
    } else {
      break;
    }
  }
}

std::string_view ExtractLeadingComments(std::string_view raw,
                                        std::string &outComments) {
  outComments.clear();
  size_t i = 0;
  const size_t n = raw.size();
  while (i < n) {
    if (std::isspace(static_cast<unsigned char>(raw[i]))) {
      ++i;
      continue;
    }
    if (raw[i] == '/' && i + 1 < n && raw[i + 1] == '/') {
      size_t end = raw.find('\n', i + 2);
      if (end == std::string_view::npos)
        end = n;
      std::string_view line = raw.substr(i, end - i);
      if (!line.empty() && line.back() == '\r')
        line.remove_suffix(1);
      outComments.append(line.data(), line.size());
      outComments.push_back('\n');
      i = end;
    } else if (raw[i] == '/' && i + 1 < n && raw[i + 1] == '*') {
      const size_t end = raw.find("*/", i + 2);
      if (end == std::string_view::npos) {
        outComments.append(raw.data() + i, n - i);
        outComments.push_back('\n');
        i = n;
      } else {
        outComments.append(raw.data() + i, end + 2 - i);
        outComments.push_back('\n');
        i = end + 2;
      }
    } else {
      break;
    }
  }
  return raw.substr(i);
}

class JsonStreamFormatter : public nlohmann::json::json_sax_t {
public:
  JsonStreamFormatter(std::string &out, bool pretty, int indentSize,
                      char indentChar, bool ensureAscii,
                      std::string_view targetEol, size_t maxDepth)
      : out_(out), pretty_(pretty), indent_size_(indentSize),
        indent_char_(indentChar), ensure_ascii_(ensureAscii),
        eol_(targetEol), max_depth_(maxDepth) {}

  const std::string &Error() const noexcept { return error_; }

  bool null() override {
    BeginValue();
    out_ += "null";
    return true;
  }

  bool boolean(bool val) override {
    BeginValue();
    out_ += (val ? "true" : "false");
    return true;
  }

  bool number_integer(number_integer_t val) override {
    BeginValue();
    char buf[32];
    auto res = std::to_chars(buf, buf + sizeof(buf), val);
    out_.append(buf, static_cast<size_t>(res.ptr - buf));
    return true;
  }

  bool number_unsigned(number_unsigned_t val) override {
    BeginValue();
    char buf[32];
    auto res = std::to_chars(buf, buf + sizeof(buf), val);
    out_.append(buf, static_cast<size_t>(res.ptr - buf));
    return true;
  }

  bool number_float(number_float_t val, const string_t &s) override {
    BeginValue();
    if (!std::isfinite(val)) {
      out_ += "null";
    } else if (!s.empty()) {
      out_.append(s);
    } else {
      char buf[64];
      auto res = std::to_chars(buf, buf + sizeof(buf), val);
      out_.append(buf, static_cast<size_t>(res.ptr - buf));
    }
    return true;
  }

  bool string(string_t &val) override {
    BeginValue();
    AppendEscapedJsonString(out_, val, ensure_ascii_);
    return true;
  }

  bool binary(binary_t & /*val*/) override {
    error_ = "Binary values are not supported in JSON text.";
    return false;
  }

  bool start_object(std::size_t /*elements*/) override {
    if (stack_.size() >= max_depth_) {
      error_ = "Maximum JSON nesting depth exceeded.";
      return false;
    }
    BeginValue();
    out_.push_back('{');
    stack_.push_back({false, true, false});
    return true;
  }

  bool key(string_t &val) override {
    Frame &top = stack_.back();
    if (!top.empty) {
      out_.push_back(',');
    }
    top.empty = false;
    if (pretty_) {
      AppendNewlineAndIndent(stack_.size());
    }
    AppendEscapedJsonString(out_, val, ensure_ascii_);
    out_.push_back(':');
    if (pretty_) {
      out_.push_back(' ');
    }
    top.expect_value = true;
    return true;
  }

  bool end_object() override {
    const Frame top = stack_.back();
    stack_.pop_back();
    if (pretty_ && !top.empty) {
      AppendNewlineAndIndent(stack_.size());
    }
    out_.push_back('}');
    return true;
  }

  bool start_array(std::size_t /*elements*/) override {
    if (stack_.size() >= max_depth_) {
      error_ = "Maximum JSON nesting depth exceeded.";
      return false;
    }
    BeginValue();
    out_.push_back('[');
    stack_.push_back({true, true, false});
    return true;
  }

  bool end_array() override {
    const Frame top = stack_.back();
    stack_.pop_back();
    if (pretty_ && !top.empty) {
      AppendNewlineAndIndent(stack_.size());
    }
    out_.push_back(']');
    return true;
  }

  bool parse_error(std::size_t /*position*/, const std::string & /*last_token*/,
                   const nlohmann::detail::exception &ex) override {
    error_ = ex.what();
    return false;
  }

private:
  struct Frame {
    bool is_array = false;
    bool empty = true;
    bool expect_value = false;
  };

  void BeginValue() {
    if (stack_.empty())
      return;
    Frame &top = stack_.back();
    if (top.is_array) {
      if (!top.empty) {
        out_.push_back(',');
      }
      top.empty = false;
      if (pretty_) {
        AppendNewlineAndIndent(stack_.size());
      }
    } else {
      top.expect_value = false;
    }
  }

  void AppendNewlineAndIndent(size_t depth) {
    out_.append(eol_);
    const size_t total = depth * static_cast<size_t>(indent_size_);
    out_.append(total, indent_char_);
  }

  std::string &out_;
  bool pretty_ = true;
  int indent_size_ = 4;
  char indent_char_ = ' ';
  bool ensure_ascii_ = false;
  std::string_view eol_;
  size_t max_depth_ = kMaxSaxDepth;
  std::vector<Frame> stack_;
  std::string error_;
};

class DepthCheckerSax : public nlohmann::json::json_sax_t {
public:
  explicit DepthCheckerSax(size_t maxDepth) : max_depth_(maxDepth) {}
  bool ExceededDepth() const noexcept { return exceeded_; }
  const std::string &Error() const noexcept { return error_; }

  bool null() override { return true; }
  bool boolean(bool) override { return true; }
  bool number_integer(number_integer_t) override { return true; }
  bool number_unsigned(number_unsigned_t) override { return true; }
  bool number_float(number_float_t, const string_t &) override { return true; }
  bool string(string_t &) override { return true; }
  bool binary(binary_t &) override { return false; }
  bool key(string_t &) override { return true; }

  bool start_object(std::size_t) override {
    if (++depth_ > max_depth_) {
      exceeded_ = true;
      error_ = "Maximum JSON nesting depth exceeded for Sort.";
      return false;
    }
    return true;
  }
  bool end_object() override {
    --depth_;
    return true;
  }
  bool start_array(std::size_t) override {
    if (++depth_ > max_depth_) {
      exceeded_ = true;
      error_ = "Maximum JSON nesting depth exceeded for Sort.";
      return false;
    }
    return true;
  }
  bool end_array() override {
    --depth_;
    return true;
  }
  bool parse_error(std::size_t, const std::string &,
                   const nlohmann::detail::exception &ex) override {
    error_ = ex.what();
    return false;
  }

private:
  size_t depth_ = 0;
  size_t max_depth_ = kMaxDomDepth;
  bool exceeded_ = false;
  std::string error_;
};

class ArenaSaxBuilder : public nlohmann::json::json_sax_t {
public:
  ArenaSaxBuilder(std::vector<JsonTreeNode> &nodes, uint32_t attachParent,
                  bool rootIsArrayElement, uint32_t rootArrayIndex,
                  size_t maxDepth,
                  const std::atomic<uint64_t> *cancelGen = nullptr,
                  uint64_t expectedGen = 0)
      : nodes_(nodes), attach_parent_(attachParent),
        root_is_array_elem_(rootIsArrayElement),
        root_array_index_(rootArrayIndex), max_depth_(maxDepth),
        cancel_gen_(cancelGen), expected_gen_(expectedGen) {}

  bool WasCancelled() const noexcept { return cancelled_; }
  const std::string &Error() const noexcept { return error_; }

  bool null() override {
    return AddLeaf(JsonNodeKind::kNull, "null");
  }

  bool boolean(bool val) override {
    return AddLeaf(JsonNodeKind::kBool, val ? "true" : "false");
  }

  bool number_integer(number_integer_t val) override {
    char buf[32];
    auto res = std::to_chars(buf, buf + sizeof(buf), val);
    return AddLeaf(JsonNodeKind::kInt, std::string(buf, static_cast<size_t>(res.ptr - buf)));
  }

  bool number_unsigned(number_unsigned_t val) override {
    char buf[32];
    auto res = std::to_chars(buf, buf + sizeof(buf), val);
    return AddLeaf(JsonNodeKind::kUint, std::string(buf, static_cast<size_t>(res.ptr - buf)));
  }

  bool number_float(number_float_t val, const string_t &s) override {
    if (!s.empty()) {
      return AddLeaf(JsonNodeKind::kFloat, s);
    } else if (!std::isfinite(val)) {
      return AddLeaf(JsonNodeKind::kNull, "null");
    } else {
      char buf[64];
      auto res = std::to_chars(buf, buf + sizeof(buf), val);
      return AddLeaf(JsonNodeKind::kFloat, std::string(buf, static_cast<size_t>(res.ptr - buf)));
    }
  }

  bool string(string_t &val) override {
    return AddLeaf(JsonNodeKind::kString, std::move(val));
  }

  bool binary(binary_t &) override {
    error_ = "Binary values are not supported.";
    return false;
  }

  bool start_object(std::size_t) override {
    if (CheckCancelled())
      return false;
    if (stack_.size() >= max_depth_) {
      error_ = "Maximum JSON nesting depth exceeded.";
      return false;
    }
    const uint32_t idx = PushNode(JsonNodeKind::kObject, {});
    stack_.push_back({idx, false});
    return true;
  }

  bool key(string_t &val) override {
    pending_key_ = std::move(val);
    has_pending_key_ = true;
    return true;
  }

  bool end_object() override {
    stack_.pop_back();
    return true;
  }

  bool start_array(std::size_t) override {
    if (CheckCancelled())
      return false;
    if (stack_.size() >= max_depth_) {
      error_ = "Maximum JSON nesting depth exceeded.";
      return false;
    }
    const uint32_t idx = PushNode(JsonNodeKind::kArray, {});
    stack_.push_back({idx, true});
    return true;
  }

  bool end_array() override {
    stack_.pop_back();
    return true;
  }

  bool parse_error(std::size_t, const std::string &,
                   const nlohmann::detail::exception &ex) override {
    error_ = ex.what();
    return false;
  }

private:
  struct Frame {
    uint32_t nodeIdx = kInvalidNodeIndex;
    bool isArray = false;
  };

  uint32_t PushNode(JsonNodeKind kind, std::string scalar) {
    const uint32_t newIdx = static_cast<uint32_t>(nodes_.size());
    JsonTreeNode node;
    node.kind = kind;
    node.scalarText = std::move(scalar);

    if (stack_.empty()) {
      node.parent = attach_parent_;
      if (attach_parent_ == kInvalidNodeIndex) {
        node.isRoot = true;
      } else {
        node.isArrayElement = root_is_array_elem_;
        node.key = std::to_string(root_array_index_);
      }
    } else {
      const Frame &parentFrame = stack_.back();
      node.parent = parentFrame.nodeIdx;
      if (parentFrame.isArray) {
        node.isArrayElement = true;
        node.key = std::to_string(nodes_[parentFrame.nodeIdx].childCount);
      } else {
        node.isArrayElement = false;
        if (has_pending_key_) {
          node.key = std::move(pending_key_);
          pending_key_.clear();
          has_pending_key_ = false;
        }
      }
    }

    const uint32_t p = node.parent;
    nodes_.push_back(std::move(node));
    if (p != kInvalidNodeIndex) {
      JsonTreeNode &parentNode = nodes_[p];
      if (parentNode.firstChild == kInvalidNodeIndex) {
        parentNode.firstChild = newIdx;
        parentNode.lastChild = newIdx;
      } else {
        nodes_[parentNode.lastChild].nextSibling = newIdx;
        parentNode.lastChild = newIdx;
      }
      ++parentNode.childCount;
    }
    return newIdx;
  }

  bool CheckCancelled() noexcept {
    if (cancel_gen_ != nullptr && ((++pushed_ & 0xFFu) == 0) &&
        cancel_gen_->load(std::memory_order_acquire) != expected_gen_) {
      cancelled_ = true;
      error_ = "Parse cancelled.";
      return true;
    }
    return false;
  }

  bool AddLeaf(JsonNodeKind kind, std::string scalar) {
    if (CheckCancelled())
      return false;
    (void)PushNode(kind, std::move(scalar));
    return true;
  }

  std::vector<JsonTreeNode> &nodes_;
  uint32_t attach_parent_ = kInvalidNodeIndex;
  bool root_is_array_elem_ = false;
  uint32_t root_array_index_ = 0;
  size_t max_depth_ = kMaxSaxDepth;
  const std::atomic<uint64_t> *cancel_gen_ = nullptr;
  uint64_t expected_gen_ = 0;
  size_t pushed_ = 0;
  bool cancelled_ = false;
  std::vector<Frame> stack_;
  std::string pending_key_;
  bool has_pending_key_ = false;
  std::string error_;
};

bool TrySaxFormat(std::string_view input, bool ignoreComments, bool pretty,
                  int indentSize, char indentChar, bool ensureAscii,
                  std::string_view targetEol, std::string &out,
                  std::string &outErr) {
  out.clear();
  out.reserve(input.size() + (pretty ? input.size() / 2 : 0));
  JsonStreamFormatter fmt(out, pretty, indentSize, indentChar, ensureAscii,
                          targetEol, kMaxSaxDepth);
  const bool ok = nlohmann::json::sax_parse(
      input.data(), input.data() + input.size(), &fmt,
      nlohmann::json::input_format_t::json, /*strict=*/true, ignoreComments);
  if (!ok) {
    outErr = fmt.Error();
    out.clear();
    return false;
  }
  return true;
}

} // namespace

JsonProcessResult ProcessJsonDocument(std::string_view rawUtf8,
                                      const JsonProcessOptions &opts) {
  JsonProcessResult res;
  const size_t bom = SkipUtf8Bom(rawUtf8);
  std::string_view body = rawUtf8.substr(bom);

  std::string topComments;
  const bool wantKeepComments =
      (opts.mode == JsonLineMode::kMinify && opts.minKeepComments);
  if (wantKeepComments) {
    body = ExtractLeadingComments(body, topComments);
  }

  const int indentSize = opts.formatUseSpaces ? opts.formatSpaces : 1;
  const char indentChar = opts.formatUseSpaces ? ' ' : '\t';
  const std::string_view targetEol =
      opts.targetEol.empty() ? std::string_view("\r\n")
                             : std::string_view(opts.targetEol);

  std::string firstError;

  if (opts.mode == JsonLineMode::kFormat ||
      opts.mode == JsonLineMode::kMinify) {
    const bool pretty = (opts.mode == JsonLineMode::kFormat);
    // Fast path: strict JSON with zero JSON5 preprocessing
    if (TrySaxFormat(body, /*ignoreComments=*/false, pretty, indentSize,
                     indentChar, opts.ensureAscii, targetEol, res.output,
                     firstError)) {
      res.ok = true;
    } else if (opts.allowJson5 &&
               firstError.find("nesting depth") == std::string::npos) {
      std::string converted = ConvertJson5ToJson(body);
      std::string j5Err;
      if (TrySaxFormat(converted, /*ignoreComments=*/true, pretty, indentSize,
                       indentChar, opts.ensureAscii, targetEol, res.output,
                       j5Err)) {
        res.ok = true;
      } else {
        firstError = std::move(j5Err);
      }
    }

    if (!res.ok && firstError.find("nesting depth") == std::string::npos) {
      std::string jsonlOut;
      if (ProcessJsonLines(std::string(body), opts.mode, jsonlOut,
                           opts.allowJson5, opts.ensureAscii)) {
        res.output = NormalizeEol(jsonlOut, opts.formatKeepIndent, targetEol);
        res.ok = true;
      }
    }
  } else {
    // kSort path: guard nesting depth before DOM parse/dump
    auto trySort = [&](std::string_view src, bool ignoreComments,
                       std::string &outErr) -> bool {
      DepthCheckerSax checker(kMaxDomDepth);
      if (!nlohmann::json::sax_parse(src.data(), src.data() + src.size(),
                                     &checker,
                                     nlohmann::json::input_format_t::json,
                                     /*strict=*/true, ignoreComments)) {
        outErr = checker.Error();
        return false;
      }
      nlohmann::json j = nlohmann::json::parse(src.data(), src.data() + src.size(),
                                               nullptr, false, ignoreComments);
      if (j.is_discarded()) {
        outErr = "JSON Parse Error";
        return false;
      }
      std::string dumped = j.dump(indentSize, indentChar, opts.ensureAscii);
      if (targetEol == "\n" && opts.formatKeepIndent) {
        res.output = std::move(dumped);
      } else {
        res.output = NormalizeEol(dumped, opts.formatKeepIndent, targetEol);
      }
      return true;
    };

    if (trySort(body, /*ignoreComments=*/false, firstError)) {
      res.ok = true;
    } else if (opts.allowJson5 &&
               firstError.find("nesting depth") == std::string::npos) {
      std::string converted = ConvertJson5ToJson(body);
      std::string j5Err;
      if (trySort(converted, /*ignoreComments=*/true, j5Err)) {
        res.ok = true;
      } else {
        firstError = std::move(j5Err);
      }
    }

    if (!res.ok && firstError.find("nesting depth") == std::string::npos) {
      std::string jsonlOut;
      if (ProcessJsonLines(std::string(body), JsonLineMode::kSort, jsonlOut,
                           opts.allowJson5, opts.ensureAscii)) {
        res.output = NormalizeEol(jsonlOut, opts.formatKeepIndent, targetEol);
        res.ok = true;
      }
    }
  }

  if (!res.ok) {
    res.error = firstError.empty() ? "JSON Parse Error" : std::move(firstError);
    return res;
  }

  if (wantKeepComments && !topComments.empty()) {
    std::string normComments =
        NormalizeEol(topComments, opts.formatKeepIndent, targetEol);
    res.output.insert(0, normComments);
  }
  return res;
}

// -----------------------------------------------------------------------------
// JsonTreeArena
// -----------------------------------------------------------------------------

void JsonTreeArena::Clear() noexcept {
  nodes_.clear();
  nodes_.shrink_to_fit();
  valid_ = false;
  is_json_lines_ = false;
}

bool JsonTreeArena::Parse(std::string_view rawUtf8, bool allowJson5,
                          std::string &outError,
                          const std::atomic<uint64_t> *cancelGen,
                          uint64_t expectedGen) {
  nodes_.clear();
  valid_ = false;
  is_json_lines_ = false;
  outError.clear();

  if (cancelGen != nullptr &&
      cancelGen->load(std::memory_order_acquire) != expectedGen) {
    outError = "Parse cancelled.";
    return false;
  }

  const size_t bom = SkipUtf8Bom(rawUtf8);
  const std::string_view body = rawUtf8.substr(bom);
  if (body.empty()) {
    outError = "Document is empty.";
    return false;
  }

  bool cancelled = false;
  auto trySingleDoc = [&](std::string_view src, bool ignoreComments,
                          std::string &err) -> bool {
    nodes_.clear();
    ArenaSaxBuilder builder(nodes_, kInvalidNodeIndex, false, 0, kMaxSaxDepth,
                            cancelGen, expectedGen);
    const bool ok = nlohmann::json::sax_parse(
        src.data(), src.data() + src.size(), &builder,
        nlohmann::json::input_format_t::json, /*strict=*/true, ignoreComments);
    if (!ok || nodes_.empty()) {
      cancelled = builder.WasCancelled();
      err = builder.Error();
      nodes_.clear();
      return false;
    }
    return true;
  };

  // Fast path: strict JSON
  std::string firstErr;
  if (trySingleDoc(body, /*ignoreComments=*/false, firstErr)) {
    PopulateSingleDocPositions(rawUtf8, bom, nodes_, cancelGen, expectedGen);
    if (cancelGen != nullptr &&
        cancelGen->load(std::memory_order_acquire) != expectedGen) {
      nodes_.clear();
      outError = "Parse cancelled.";
      return false;
    }
    valid_ = true;
    return true;
  }

  // Fallback 1: JSON5 preprocessing
  if (!cancelled && allowJson5 &&
      firstErr.find("nesting depth") == std::string::npos) {
    std::string converted = ConvertJson5ToJson(body);
    std::string j5Err;
    if (trySingleDoc(converted, /*ignoreComments=*/true, j5Err)) {
      PopulateSingleDocPositions(rawUtf8, bom, nodes_, cancelGen, expectedGen);
      if (cancelGen != nullptr &&
          cancelGen->load(std::memory_order_acquire) != expectedGen) {
        nodes_.clear();
        outError = "Parse cancelled.";
        return false;
      }
      valid_ = true;
      return true;
    }
    firstErr = std::move(j5Err);
  }

  // Fallback 2: JSON Lines (each non-blank/non-comment line parsed as an element of root array)
  if (!cancelled && firstErr.find("nesting depth") == std::string::npos) {
    nodes_.clear();
    JsonTreeNode root;
    root.kind = JsonNodeKind::kArray;
    root.isRoot = true;
    nodes_.push_back(std::move(root));

    uint32_t validLines = 0;
    size_t start = 0;
    bool jsonlOk = true;
    while (start < body.size()) {
      if (cancelGen != nullptr &&
          cancelGen->load(std::memory_order_acquire) != expectedGen) {
        cancelled = true;
        jsonlOk = false;
        break;
      }
      const size_t end = body.find('\n', start);
      const size_t len = (end == std::string_view::npos) ? (body.size() - start)
                                                         : (end - start);
      std::string_view line = body.substr(start, len);
      if (!line.empty() && line.back() == '\r')
        line.remove_suffix(1);

      if (!IsBlankOrCommentOnly(line, allowJson5)) {
        const size_t rollbackSize = nodes_.size();
        const uint32_t rollbackLast = nodes_[0].lastChild;
        const uint32_t rollbackFirst = nodes_[0].firstChild;
        const uint32_t rollbackCount = nodes_[0].childCount;

        ArenaSaxBuilder lineBuilder(nodes_, 0, true, validLines, kMaxSaxDepth,
                                    cancelGen, expectedGen);
        bool lineOk = nlohmann::json::sax_parse(
            line.data(), line.data() + line.size(), &lineBuilder,
            nlohmann::json::input_format_t::json, /*strict=*/true, allowJson5);
        if (!lineOk && !lineBuilder.WasCancelled() && allowJson5) {
          nodes_.resize(rollbackSize);
          nodes_[0].firstChild = rollbackFirst;
          nodes_[0].lastChild = rollbackLast;
          nodes_[0].childCount = rollbackCount;

          std::string fixed = ConvertJson5ToJson(line);
          ArenaSaxBuilder retryBuilder(nodes_, 0, true, validLines,
                                       kMaxSaxDepth, cancelGen, expectedGen);
          lineOk = nlohmann::json::sax_parse(
              fixed.data(), fixed.data() + fixed.size(), &retryBuilder,
              nlohmann::json::input_format_t::json, /*strict=*/true, true);
          if (retryBuilder.WasCancelled())
            cancelled = true;
        } else if (lineBuilder.WasCancelled()) {
          cancelled = true;
        }
        if (!lineOk) {
          jsonlOk = false;
          break;
        }
        ++validLines;
      }

      if (end == std::string_view::npos)
        break;
      start = end + 1;
    }

    if (!cancelled && jsonlOk && validLines > 1) {
      PopulateJsonLinesPositions(rawUtf8, bom, allowJson5, nodes_, cancelGen,
                                 expectedGen);
      if (cancelGen != nullptr &&
          cancelGen->load(std::memory_order_acquire) != expectedGen) {
        nodes_.clear();
        outError = "Parse cancelled.";
        return false;
      }
      valid_ = true;
      is_json_lines_ = true;
      return true;
    }
    nodes_.clear();
  }

  outError = cancelled
                 ? "Parse cancelled."
                 : (firstErr.empty() ? "JSON Parse Error" : std::move(firstErr));
  return false;
}

std::string JsonTreeArena::BuildJsonPointer(uint32_t nodeIdx) const {
  if (nodeIdx >= nodes_.size() || nodes_[nodeIdx].isRoot)
    return {};

  std::vector<uint32_t> chain;
  uint32_t cur = nodeIdx;
  while (cur != kInvalidNodeIndex && cur < nodes_.size() &&
         !nodes_[cur].isRoot) {
    chain.push_back(cur);
    cur = nodes_[cur].parent;
  }

  std::string out;
  for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
    out.push_back('/');
    EscapeJsonPointerToken(nodes_[*it].key, out);
  }
  return out;
}

std::string JsonTreeArena::DisplayKey(uint32_t nodeIdx) const {
  if (nodeIdx >= nodes_.size() || nodes_[nodeIdx].isRoot)
    return {};
  const JsonTreeNode &n = nodes_[nodeIdx];
  if (n.isArrayElement) {
    return "[" + n.key + "]";
  }
  return n.key;
}

std::string JsonTreeArena::FormatNodeLabelUtf8(uint32_t nodeIdx,
                                               size_t maxPreviewBytes) const {
  if (nodeIdx >= nodes_.size())
    return {};
  const JsonTreeNode &n = nodes_[nodeIdx];

  std::string keyLabel;
  if (n.isRoot) {
    keyLabel = "JSON";
  } else if (n.isArrayElement) {
    keyLabel = "[" + n.key + "]";
  } else if (n.key.empty()) {
    keyLabel = "\"\"";
  } else {
    keyLabel = n.key;
  }

  if (n.kind == JsonNodeKind::kObject) {
    return keyLabel + " { }";
  }
  if (n.kind == JsonNodeKind::kArray) {
    return keyLabel + " [ ]";
  }

  bool truncated = false;
  std::string head = TruncateUtf8Safe(n.scalarText, maxPreviewBytes, truncated);
  std::string valPreview;
  if (n.kind == JsonNodeKind::kString) {
    valPreview.reserve(head.size() + 6);
    valPreview.push_back('"');
    valPreview.append(head);
    valPreview.append(truncated ? "...\"" : "\"");
  } else {
    valPreview = std::move(head);
    if (truncated)
      valPreview += "...";
  }

  if (n.isRoot)
    return valPreview;
  return keyLabel + ": " + valPreview;
}

std::string JsonTreeArena::SerializeSubtree(uint32_t nodeIdx, int indentSpaces,
                                            bool ensureAscii) const {
  if (nodeIdx >= nodes_.size())
    return {};

  std::string out;
  const bool pretty = (indentSpaces > 0);
  const size_t indentStep = pretty ? static_cast<size_t>(indentSpaces) : 0;

  struct StackEntry {
    uint32_t nodeIdx = 0;
    bool closing = false;
    bool needsComma = false;
    size_t depth = 0;
    bool emitKey = false;
  };

  std::vector<StackEntry> stack;
  stack.push_back({nodeIdx, false, false, 0, false});

  while (!stack.empty()) {
    StackEntry e = stack.back();
    stack.pop_back();
    const JsonTreeNode &n = nodes_[e.nodeIdx];

    if (e.closing) {
      if (pretty && n.childCount > 0) {
        out.push_back('\n');
        out.append(e.depth * indentStep, ' ');
      }
      out.push_back(n.kind == JsonNodeKind::kObject ? '}' : ']');
      continue;
    }

    if (e.needsComma) {
      out.push_back(',');
    }
    if (pretty && e.depth > 0) {
      out.push_back('\n');
      out.append(e.depth * indentStep, ' ');
    }
    if (e.emitKey) {
      AppendEscapedJsonString(out, n.key, ensureAscii);
      out.push_back(':');
      if (pretty)
        out.push_back(' ');
    }

    if (n.kind == JsonNodeKind::kObject || n.kind == JsonNodeKind::kArray) {
      out.push_back(n.kind == JsonNodeKind::kObject ? '{' : '[');
      stack.push_back({e.nodeIdx, true, false, e.depth, false});
      if (n.childCount > 0) {
        // Collect children in reverse order so they pop in original order
        const size_t base = stack.size();
        uint32_t ch = n.firstChild;
        size_t idx = 0;
        while (ch != kInvalidNodeIndex) {
          stack.push_back({ch, false, idx > 0, e.depth + 1,
                           n.kind == JsonNodeKind::kObject});
          ch = nodes_[ch].nextSibling;
          ++idx;
        }
        std::reverse(stack.begin() + static_cast<ptrdiff_t>(base), stack.end());
      }
    } else if (n.kind == JsonNodeKind::kString) {
      AppendEscapedJsonString(out, n.scalarText, ensureAscii);
    } else {
      out.append(n.scalarText);
    }
  }
  return out;
}

void JsonTreeArena::SearchNodes(std::string_view queryUtf8,
                                std::vector<uint32_t> &outIndices) const {
  (void)SearchNodes(queryUtf8, outIndices, nullptr, 0);
}

bool JsonTreeArena::SearchNodes(std::string_view queryUtf8,
                                std::vector<uint32_t> &outIndices,
                                const std::atomic<uint64_t> *cancelGen,
                                uint64_t expectedGen) const {
  outIndices.clear();
  if (cancelGen != nullptr &&
      cancelGen->load(std::memory_order_acquire) != expectedGen) {
    return false;
  }
  if (!valid_ || nodes_.empty() || queryUtf8.empty())
    return true;

  const std::string qLower = LowerAsciiInUtf8(queryUtf8);
  bool hasAsciiAlpha = false;
  bool hasSpace = false;
  bool hasContainerPunct = false;
  for (unsigned char c : qLower) {
    if (IsAsciiAlpha(c))
      hasAsciiAlpha = true;
    if (c == ' ')
      hasSpace = true;
    if (c == '{' || c == '}' || c == '[' || c == ']' || c == ' ')
      hasContainerPunct = true;
  }

  std::string scratch;
  char arrBuf[32];
  std::vector<uint32_t> stack;
  stack.reserve(64);
  stack.push_back(0);
  size_t visited = 0;

  while (!stack.empty()) {
    if (cancelGen != nullptr && ((++visited & 0xFFu) == 0) &&
        cancelGen->load(std::memory_order_acquire) != expectedGen) {
      outIndices.clear();
      return false;
    }

    const uint32_t idx = stack.back();
    stack.pop_back();
    const JsonTreeNode &n = nodes_[idx];

    bool matched = false;
    if (n.isRoot) {
      if (n.kind == JsonNodeKind::kObject) {
        matched = hasContainerPunct &&
                  ContainsQuery("json { }", qLower, hasAsciiAlpha, hasSpace,
                                false);
        if (!matched && !hasContainerPunct) {
          matched = ContainsQuery("json", qLower, hasAsciiAlpha, hasSpace,
                                  false);
        }
      } else if (n.kind == JsonNodeKind::kArray) {
        matched = hasContainerPunct &&
                  ContainsQuery("json [ ]", qLower, hasAsciiAlpha, hasSpace,
                                false);
        if (!matched && !hasContainerPunct) {
          matched = ContainsQuery("json", qLower, hasAsciiAlpha, hasSpace,
                                  false);
        }
      } else {
        matched = ContainsQuery(n.scalarText, qLower, hasAsciiAlpha, hasSpace,
                                true);
      }
    } else if (n.isArrayElement) {
      if (hasContainerPunct ||
          (qLower[0] >= '0' && qLower[0] <= '9')) {
        size_t len = 0;
        arrBuf[len++] = '[';
        const size_t kLen =
            (std::min)(n.key.size(), sizeof(arrBuf) - 8);
        std::memcpy(arrBuf + len, n.key.data(), kLen);
        len += kLen;
        arrBuf[len++] = ']';
        if (n.kind == JsonNodeKind::kObject) {
          std::memcpy(arrBuf + len, " { }", 4);
          len += 4;
        } else if (n.kind == JsonNodeKind::kArray) {
          std::memcpy(arrBuf + len, " [ ]", 4);
          len += 4;
        }
        matched = ContainsQuery(std::string_view(arrBuf, len), qLower,
                                hasAsciiAlpha, hasSpace, false);
      }
      if (!matched && n.kind != JsonNodeKind::kObject &&
          n.kind != JsonNodeKind::kArray) {
        matched = ContainsQuery(n.scalarText, qLower, hasAsciiAlpha, hasSpace,
                                true);
      }
    } else {
      if (ContainsQuery(n.key, qLower, hasAsciiAlpha, hasSpace, true)) {
        matched = true;
      } else if (n.kind == JsonNodeKind::kObject) {
        if (hasContainerPunct) {
          scratch.clear();
          scratch.append(n.key);
          scratch.append(" { }");
          matched = ContainsQuery(scratch, qLower, hasAsciiAlpha, hasSpace,
                                  false);
        }
      } else if (n.kind == JsonNodeKind::kArray) {
        if (hasContainerPunct) {
          scratch.clear();
          scratch.append(n.key);
          scratch.append(" [ ]");
          matched = ContainsQuery(scratch, qLower, hasAsciiAlpha, hasSpace,
                                  false);
        }
      } else {
        matched = ContainsQuery(n.scalarText, qLower, hasAsciiAlpha, hasSpace,
                                true);
      }
    }

    if (matched) {
      outIndices.push_back(idx);
    }

    // Push children in reverse order for pre-order DFS matching original tree traversal
    if (n.childCount > 0) {
      const size_t base = stack.size();
      uint32_t ch = n.firstChild;
      while (ch != kInvalidNodeIndex) {
        stack.push_back(ch);
        ch = nodes_[ch].nextSibling;
      }
      std::reverse(stack.begin() + static_cast<ptrdiff_t>(base), stack.end());
    }
  }
  return true;
}
