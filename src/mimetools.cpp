#include "mimetools.h"
#include "hash_utils.h"
#include "include/plugin.h"
#include "string_utils.h"
#include "time_utils.h"
#include "tinf.h"
#include <algorithm>
#include <array>
#include <climits>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace MimeTools {

namespace {

static constexpr char HEX_UPPER[] = "0123456789ABCDEF";
static constexpr char HEX_LOWER[] = "0123456789abcdef";
static constexpr char B64_CHARS[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

bool CopyUtf8ToClipboard(HWND hwndOwner, const std::string &textUtf8) {
  const std::wstring textW = utf8_to_utf16(textUtf8);
  if (!OpenClipboard(hwndOwner))
    return false;
  EmptyClipboard();
  const size_t bytes = (textW.size() + 1) * sizeof(wchar_t);
  HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
  bool ok = false;
  if (hMem != nullptr) {
    void *ptr = GlobalLock(hMem);
    if (ptr != nullptr) {
      memcpy(ptr, textW.c_str(), bytes);
      GlobalUnlock(hMem);
      ok = (SetClipboardData(CF_UNICODETEXT, hMem) != nullptr);
    }
    if (!ok)
      GlobalFree(hMem);
  }
  CloseClipboard();
  return ok;
}

std::array<int8_t, 256> BuildBase64DecodeTable(const std::string &alphabet,
                                               bool allowUrlSafeAlias) noexcept {
  std::array<int8_t, 256> t{};
  for (int i = 0; i < 256; ++i)
    t[i] = -1;
  for (size_t i = 0; i < 64 && i < alphabet.size(); ++i) {
    t[static_cast<unsigned char>(alphabet[i])] = static_cast<int8_t>(i);
  }
  if (allowUrlSafeAlias) {
    if (t[static_cast<unsigned char>('-')] == -1)
      t[static_cast<unsigned char>('-')] = 62;
    if (t[static_cast<unsigned char>('_')] == -1)
      t[static_cast<unsigned char>('_')] = 63;
  }
  return t;
}

std::string ResolveBase64Eol(const PluginOptions &opts,
                             const std::wstring &sampleText) {
  if (opts.eolMode == 1)
    return "\r\n";
  if (opts.eolMode == 2)
    return "\n";
  if (sampleText.find(L"\r\n") != std::wstring::npos)
    return "\r\n";
  if (sampleText.find(L'\n') != std::wstring::npos)
    return "\n";
  return "\r\n";
}

constexpr int HexVal(unsigned char c) noexcept {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'A' && c <= 'F')
    return 10 + (c - 'A');
  if (c >= 'a' && c <= 'f')
    return 10 + (c - 'a');
  return -1;
}

constexpr std::array<int8_t, 256> MakeBase64Table() noexcept {
  std::array<int8_t, 256> t{};
  for (int i = 0; i < 256; ++i)
    t[i] = -1;
  for (int i = 0; i < 64; ++i)
    t[static_cast<unsigned char>(B64_CHARS[i])] = static_cast<int8_t>(i);
  // Base64URL support (RFC 4648 Section 5)
  t[static_cast<unsigned char>('-')] = 62;
  t[static_cast<unsigned char>('_')] = 63;
  return t;
}

static constexpr std::array<int8_t, 256> B64_TABLE = MakeBase64Table();

constexpr bool IsUrlUnreserved(unsigned char c) noexcept {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
         (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
}

void AppendUtf8CodePoint(std::string &out, uint32_t uni) {
  if (uni < 0x80) {
    out.push_back(static_cast<char>(uni));
  } else if (uni < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (uni >> 6)));
    out.push_back(static_cast<char>(0x80 | (uni & 0x3F)));
  } else if (uni < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (uni >> 12)));
    out.push_back(static_cast<char>(0x80 | ((uni >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (uni & 0x3F)));
  } else if (uni <= 0x10FFFF) {
    out.push_back(static_cast<char>(0xF0 | (uni >> 18)));
    out.push_back(static_cast<char>(0x80 | ((uni >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((uni >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (uni & 0x3F)));
  }
}

struct NamedEntity {
  const char *name;
  uint32_t codePoint;
};

static constexpr NamedEntity NAMED_ENTITIES[] = {
    {"lt", '<'},        {"gt", '>'},        {"amp", '&'},       {"quot", '"'},
    {"apos", '\''},     {"nbsp", 0x00A0},   {"copy", 0x00A9},   {"reg", 0x00AE},
    {"trade", 0x2122},  {"mdash", 0x2014},  {"ndash", 0x2013},  {"hellip", 0x2026},
    {"laquo", 0x00AB},  {"raquo", 0x00BB},  {"lsquo", 0x2018},  {"rsquo", 0x2019},
    {"ldquo", 0x201C},  {"rdquo", 0x201D},  {"bull", 0x2022},   {"middot", 0x00B7},
    {"times", 0x00D7},  {"divide", 0x00F7}, {"plusmn", 0x00B1}, {"deg", 0x00B0},
    {"euro", 0x20AC},   {"pound", 0x00A3},  {"yen", 0x00A5},    {"cent", 0x00A2},
};

bool LookupNamedEntity(const std::string &entity, uint32_t &outCodePoint) {
  for (const auto &entry : NAMED_ENTITIES) {
    if (entity == entry.name) {
      outCodePoint = entry.codePoint;
      return true;
    }
  }
  return false;
}

std::wstring GetTargetText(HWND hwndView, bool requireSelection, bool &ok) {
  ok = false;
  UINT_PTR nLen = Editor_GetSelTextW(hwndView, 0, NULL);
  if (nLen <= 1) {
    if (requireSelection) {
      Editor_SetStatusW(hwndView, L"Please select text first.");
      return {};
    }
    Editor_ExecCommand(hwndView, EEID_EDIT_SELECT_ALL);
    nLen = Editor_GetSelTextW(hwndView, 0, NULL);
    if (nLen <= 1) {
      Editor_SetStatusW(hwndView, L"Document is empty.");
      return {};
    }
  }
  std::wstring buffer(nLen, L'\0');
  Editor_GetSelTextW(hwndView, nLen, &buffer[0]);
  buffer.resize(nLen - 1);
  ok = true;
  return buffer;
}

void ReplaceTargetText(HWND hwndView, const std::string &resultUtf8,
                       LPCWSTR statusMsg) {
  const bool hasNull = (resultUtf8.find('\0') != std::string::npos);
  std::wstring resultW;
  if (hasNull) {
    std::string sanitized;
    sanitized.reserve(resultUtf8.size());
    for (char c : resultUtf8) {
      if (c != '\0')
        sanitized.push_back(c);
    }
    resultW = utf8_to_utf16(sanitized);
    Editor_InsertW(hwndView, resultW.c_str());
    Editor_SetStatusW(
        hwndView, L"Completed (warning: embedded NUL bytes were stripped).");
    return;
  }
  resultW = utf8_to_utf16(resultUtf8);
  Editor_InsertW(hwndView, resultW.c_str());
  if (statusMsg) {
    Editor_SetStatusW(hwndView, statusMsg);
  }
}

template <typename Fn>
void RunTextTransform(HWND hwndView, bool requireSelection, Fn &&fn,
                      LPCWSTR statusMsg) {
  bool ok = false;
  std::wstring target = GetTargetText(hwndView, requireSelection, ok);
  if (!ok)
    return;
  std::string out = fn(utf16_to_utf8(target));
  ReplaceTargetText(hwndView, out, statusMsg);
}

} // namespace

// --- Base64 算法实现 ---

std::string base64_encode_ex(const std::string &in, const Base64Options &opts,
                             const std::string &eol) {
  const bool valid =
      ValidateBase64Config(opts.alphabet, opts.emitPadding, opts.padChar).ok;
  const char *alpha = valid ? opts.alphabet.c_str() : kBase64StdAlphabet;
  const bool emitPad = valid ? opts.emitPadding : true;
  const char padCh = (valid && opts.padChar != '\0') ? opts.padChar : '=';
  const int wrap =
      (opts.lineWrap == 64 || opts.lineWrap == 76) ? opts.lineWrap : 0;

  std::string raw;
  raw.reserve(((in.size() + 2) / 3) * 4);
  int val = 0, valb = -6;
  for (unsigned char c : in) {
    val = (val << 8) + c;
    valb += 8;
    while (valb >= 0) {
      raw.push_back(alpha[(val >> valb) & 0x3F]);
      valb -= 6;
    }
  }
  if (valb > -6)
    raw.push_back(alpha[((val << 8) >> (valb + 8)) & 0x3F]);
  if (emitPad) {
    while (raw.size() % 4 != 0)
      raw.push_back(padCh);
  }

  if (wrap <= 0 || raw.size() <= static_cast<size_t>(wrap))
    return raw;

  const std::string lineSep = eol.empty() ? "\r\n" : eol;
  std::string wrapped;
  wrapped.reserve(raw.size() + (raw.size() / static_cast<size_t>(wrap)) * lineSep.size());
  for (size_t i = 0; i < raw.size(); i += static_cast<size_t>(wrap)) {
    if (i > 0)
      wrapped.append(lineSep);
    wrapped.append(raw, i,
                   (std::min)(static_cast<size_t>(wrap), raw.size() - i));
  }
  return wrapped;
}

TransformResult base64_decode_ex(const std::string &in,
                                 const Base64Options &opts) {
  const bool valid =
      ValidateBase64Config(opts.alphabet, opts.emitPadding, opts.padChar).ok;
  const std::string &alpha = valid ? opts.alphabet : std::string(kBase64StdAlphabet);
  const bool allowAlias =
      (opts.preset == Base64Preset::kStandard && !opts.strictDecode);
  const auto table = BuildBase64DecodeTable(alpha, allowAlias);
  const char padCh = (valid && opts.padChar != '\0') ? opts.padChar : '=';

  std::string out;
  out.reserve((in.size() * 3) / 4);
  int val = 0, valb = -8;
  bool seenPad = false;

  for (size_t i = 0; i < in.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(in[i]);
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      continue;
    }
    if (c == static_cast<unsigned char>(padCh) ||
        (!opts.strictDecode && c == '=')) {
      seenPad = true;
      continue;
    }
    const int d = table[c];
    if (d == -1) {
      if (opts.strictDecode) {
        return {false, "",
                "Invalid Base64 character '" +
                    std::string(1, static_cast<char>(c)) + "' at offset " +
                    std::to_string(i) + "."};
      }
      continue;
    }
    if (seenPad) {
      if (opts.strictDecode) {
        return {false, "",
                "Unexpected Base64 character after padding at offset " +
                    std::to_string(i) + "."};
      }
      break;
    }
    val = (val << 6) + d;
    valb += 6;
    if (valb >= 0) {
      out.push_back(static_cast<char>((val >> valb) & 0xFF));
      valb -= 8;
    }
  }
  return {true, std::move(out), ""};
}

std::string base64_encode(const std::string &in) {
  return base64_encode_ex(in, MakeBase64Preset(Base64Preset::kStandard));
}

std::string base64_decode(const std::string &in) {
  return base64_decode_ex(in, MakeBase64Preset(Base64Preset::kStandard)).value;
}

// --- URL 算法实现 ---

std::string url_encode_ex(const std::string &value, const UrlOptions &opts) {
  std::string escaped;
  escaped.reserve(value.size());
  for (unsigned char c : value) {
    if (IsUrlUnreserved(c)) {
      escaped.push_back(static_cast<char>(c));
    } else if (c == ' ' && opts.spaceAsPlus) {
      escaped.push_back('+');
    } else {
      escaped.push_back('%');
      escaped.push_back(HEX_UPPER[c >> 4]);
      escaped.push_back(HEX_UPPER[c & 0x0F]);
    }
  }
  return escaped;
}

std::string url_decode_ex(const std::string &value, const UrlOptions &opts) {
  std::string res;
  res.reserve(value.size());
  for (size_t i = 0; i < value.length(); ++i) {
    const char c = value[i];
    if (c == '%' && i + 2 < value.length()) {
      const int hi = HexVal(static_cast<unsigned char>(value[i + 1]));
      const int lo = HexVal(static_cast<unsigned char>(value[i + 2]));
      if (hi >= 0 && lo >= 0) {
        res.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
    } else if (c == '+' && opts.decodePlusAsSpace) {
      res.push_back(' ');
      continue;
    }
    res.push_back(c);
  }
  return res;
}

std::string url_encode(const std::string &value) {
  return url_encode_ex(value, UrlOptions{});
}

std::string url_decode(const std::string &value) {
  return url_decode_ex(value, UrlOptions{});
}

// --- Quoted-Printable 算法实现 ---

std::string qp_encode(const std::string &in) {
  std::string out;
  out.reserve(in.size());
  int lineLen = 0;

  auto ensureRoom = [&](int addLen) {
    if (lineLen + addLen >= 75) {
      out += "=\r\n";
      lineLen = 0;
    }
  };

  auto appendEncoded = [&](unsigned char c) {
    ensureRoom(3);
    out.push_back('=');
    out.push_back(HEX_UPPER[c >> 4]);
    out.push_back(HEX_UPPER[c & 0x0F]);
    lineLen += 3;
  };

  for (size_t i = 0; i < in.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(in[i]);
    if (c == '\r' || c == '\n') {
      out.push_back(static_cast<char>(c));
      lineLen = 0;
    } else if (c == ' ' || c == '\t') {
      const bool atLineEnd =
          (i + 1 == in.size()) || in[i + 1] == '\r' || in[i + 1] == '\n';
      if (atLineEnd) {
        appendEncoded(c);
      } else {
        ensureRoom(1);
        out.push_back(static_cast<char>(c));
        ++lineLen;
      }
    } else if ((c >= 33 && c <= 60) || (c >= 62 && c <= 126)) {
      ensureRoom(1);
      out.push_back(static_cast<char>(c));
      ++lineLen;
    } else {
      appendEncoded(c);
    }
  }
  return out;
}

std::string qp_decode(const std::string &in) {
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.length(); ++i) {
    if (in[i] == '=') {
      if (i + 1 < in.length() && in[i + 1] == '\n') {
        ++i; // Unix soft line break
        continue;
      }
      if (i + 2 < in.length()) {
        if (in[i + 1] == '\r' && in[i + 2] == '\n') {
          i += 2; // CRLF soft line break
          continue;
        }
        const int hi = HexVal(static_cast<unsigned char>(in[i + 1]));
        const int lo = HexVal(static_cast<unsigned char>(in[i + 2]));
        if (hi >= 0 && lo >= 0) {
          out.push_back(static_cast<char>((hi << 4) | lo));
          i += 2;
          continue;
        }
      }
    }
    out.push_back(in[i]);
  }
  return out;
}

// --- Hex 算法实现 ---

std::string hex_encode_ex(const std::string &in, const HexOptions &opts) {
  if (in.empty())
    return {};
  const char *hex = opts.uppercase ? HEX_UPPER : HEX_LOWER;
  std::string out;
  out.reserve(in.size() * 5);
  for (size_t i = 0; i < in.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(in[i]);
    switch (opts.separator) {
    case HexSeparator::kSpace:
      if (i > 0)
        out.push_back(' ');
      break;
    case HexSeparator::kNone:
      break;
    case HexSeparator::kColon:
      if (i > 0)
        out.push_back(':');
      break;
    case HexSeparator::kBackslashX:
      out += "\\x";
      break;
    case HexSeparator::kCArray:
      if (i > 0)
        out += ", ";
      out += "0x";
      break;
    }
    out.push_back(hex[c >> 4]);
    out.push_back(hex[c & 0x0F]);
  }
  return out;
}

std::string hex_decode_ex(const std::string &in) {
  std::string res;
  res.reserve(in.size() / 2);
  size_t i = 0;
  auto skipDelims = [&]() {
    while (i < in.size()) {
      const char ch = in[i];
      if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\v' ||
          ch == '\f' || ch == ':' || ch == ',' || ch == ';') {
        ++i;
        continue;
      }
      if ((ch == '0' || ch == '\\') && i + 1 < in.size() &&
          (in[i + 1] == 'x' || in[i + 1] == 'X')) {
        i += 2;
        continue;
      }
      break;
    }
  };
  while (i < in.size()) {
    skipDelims();
    if (i >= in.size())
      break;
    const unsigned char c1 = static_cast<unsigned char>(in[i++]);
    skipDelims();
    if (i >= in.size())
      break;
    const unsigned char c2 = static_cast<unsigned char>(in[i++]);
    const int hi = HexVal(c1);
    const int lo = HexVal(c2);
    if (hi >= 0 && lo >= 0) {
      res.push_back(static_cast<char>((hi << 4) | lo));
    }
  }
  return res;
}

std::string hex_encode(const std::string &in) {
  return hex_encode_ex(in, HexOptions{});
}

std::string hex_decode(const std::string &in) { return hex_decode_ex(in); }

// --- SAML 算法实现 ---

std::string saml_decode(const std::string &in) {
  std::string stage1 = url_decode(in);
  std::string compressed = base64_decode(stage1);
  if (compressed.empty())
    return in;

  static std::once_flag tinfFlag;
  std::call_once(tinfFlag, tinf_init);

  constexpr size_t kMaxDecompressed = 64u * 1024u * 1024u;
  if (compressed.size() > static_cast<size_t>(UINT_MAX))
    return compressed;

  size_t cap = (std::max<size_t>)(4096, compressed.size() * 4);
  if (cap > kMaxDecompressed)
    cap = kMaxDecompressed;

  while (cap <= kMaxDecompressed) {
    std::vector<unsigned char> dest(cap);
    unsigned int destLen = static_cast<unsigned int>(cap);
    int res = tinf_uncompress(dest.data(), &destLen, compressed.data(),
                              static_cast<unsigned int>(compressed.size()));
    if (res == TINF_OK) {
      return std::string(reinterpret_cast<const char *>(dest.data()), destLen);
    }
    if (res == TINF_BUF_ERROR && cap < kMaxDecompressed) {
      cap = (cap > kMaxDecompressed / 2) ? kMaxDecompressed : cap * 2;
      continue;
    }
    break;
  }
  return compressed;
}

// --- HTML 算法实现 ---

std::string html_encode_ex(const std::string &in, const HtmlOptions &opts) {
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.length(); ++i) {
    const unsigned char c = static_cast<unsigned char>(in[i]);
    if (c == '<')
      out += "&lt;";
    else if (c == '>')
      out += "&gt;";
    else if (c == '&')
      out += "&amp;";
    else if (c == '"')
      out += "&quot;";
    else if (c == '\'')
      out += "&apos;";
    else if (c < 0x80 || !opts.encodeNonAscii) {
      out.push_back(static_cast<char>(c));
    } else {
      // UTF-8 to Unicode scalar value with lookahead validation
      uint32_t uni = 0;
      size_t extra = 0;
      if ((c & 0xE0) == 0xC0) {
        uni = c & 0x1F;
        extra = 1;
      } else if ((c & 0xF0) == 0xE0) {
        uni = c & 0x0F;
        extra = 2;
      } else if ((c & 0xF8) == 0xF0) {
        uni = c & 0x07;
        extra = 3;
      }

      bool valid = (extra > 0 && i + extra < in.length());
      if (valid) {
        for (size_t j = 1; j <= extra; ++j) {
          const unsigned char next = static_cast<unsigned char>(in[i + j]);
          if ((next & 0xC0) != 0x80) {
            valid = false;
            break;
          }
          uni = (uni << 6) | (next & 0x3F);
        }
      }

      // Reject overlong encodings and surrogates
      if (valid) {
        if ((extra == 1 && uni < 0x80) || (extra == 2 && uni < 0x800) ||
            (extra == 3 && (uni < 0x10000 || uni > 0x10FFFF)) ||
            (uni >= 0xD800 && uni <= 0xDFFF)) {
          valid = false;
        }
      }

      if (valid) {
        char buf[16];
        int written = snprintf(buf, sizeof(buf), "&#x%X;", uni);
        if (written > 0 && static_cast<size_t>(written) < sizeof(buf)) {
          out.append(buf, static_cast<size_t>(written));
        }
        i += extra;
      } else {
        // Keep malformed lead byte without consuming subsequent bytes
        out.push_back(static_cast<char>(c));
      }
    }
  }
  return out;
}

std::string html_encode(const std::string &in) {
  return html_encode_ex(in, HtmlOptions{});
}

std::string html_decode(const std::string &in) {
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.length(); ++i) {
    if (in[i] == '&') {
      const size_t end = in.find(';', i + 1);
      if (end != std::string::npos && end > i + 1 && end - i <= 16) {
        const std::string entity = in.substr(i + 1, end - i - 1);
        uint32_t uni = 0;
        bool found = false;

        if (LookupNamedEntity(entity, uni)) {
          found = true;
        } else if (entity[0] == '#' && entity.size() >= 2) {
          const bool isHex = (entity[1] == 'x' || entity[1] == 'X');
          const size_t startIdx = isHex ? 2 : 1;
          if (startIdx < entity.size()) {
            bool allValid = true;
            uint64_t acc = 0;
            for (size_t k = startIdx; k < entity.size(); ++k) {
              const unsigned char ch = static_cast<unsigned char>(entity[k]);
              int digit = -1;
              if (isHex) {
                digit = HexVal(ch);
              } else if (ch >= '0' && ch <= '9') {
                digit = ch - '0';
              }
              if (digit < 0) {
                allValid = false;
                break;
              }
              acc = acc * (isHex ? 16u : 10u) + static_cast<uint64_t>(digit);
              if (acc > 0x10FFFFu) {
                allValid = false;
                break;
              }
            }
            if (allValid && !(acc >= 0xD800u && acc <= 0xDFFFu)) {
              uni = static_cast<uint32_t>(acc);
              found = true;
            }
          }
        }

        if (found) {
          AppendUtf8CodePoint(out, uni);
          i = end;
          continue;
        }
      }
    }
    out.push_back(in[i]);
  }
  return out;
}

// --- Hash 摘要格式化 ---

std::string format_hash_digest(const std::string &rawBytes,
                               HashOutputFormat fmt) {
  if (rawBytes.empty())
    return {};
  if (fmt == HashOutputFormat::kBase64) {
    return base64_encode_ex(rawBytes, MakeBase64Preset(Base64Preset::kStandard));
  }
  const char *hex =
      (fmt == HashOutputFormat::kUpperHex) ? HEX_UPPER : HEX_LOWER;
  std::string out(rawBytes.size() * 2, '\0');
  for (size_t i = 0; i < rawBytes.size(); ++i) {
    const unsigned char b = static_cast<unsigned char>(rawBytes[i]);
    out[i * 2] = hex[b >> 4];
    out[i * 2 + 1] = hex[b & 0x0F];
  }
  return out;
}

// --- 接口映射 (UI 桥接) ---

namespace {

void RunHashAction(HWND hwndView, LPCWSTR algo, LPCWSTR label,
                   const PluginOptions &opts) {
  bool ok = false;
  std::wstring target = GetTargetText(hwndView, true, ok);
  if (!ok)
    return;
  const std::string raw = HashTools::ComputeHashBytes(algo, utf16_to_utf8(target));
  const std::string digest = format_hash_digest(raw, opts.hash.format);
  if (digest.empty()) {
    Editor_SetStatusW(hwndView, L"Hash computation failed.");
    return;
  }
  if (opts.hash.action == HashOutputAction::kCopyToClipboard) {
    if (CopyUtf8ToClipboard(hwndView, digest)) {
      std::wstring msg = std::wstring(label) + L" copied: " + utf8_to_utf16(digest);
      Editor_SetStatusW(hwndView, msg.c_str());
    } else {
      Editor_SetStatusW(hwndView, L"Failed to copy hash to clipboard.");
    }
    return;
  }
  std::wstring doneMsg = std::wstring(label) + L" hash computed.";
  ReplaceTargetText(hwndView, digest, doneMsg.c_str());
}

} // namespace

void EncodeHtml(HWND hwndView, const PluginOptions &opts) {
  RunTextTransform(
      hwndView, false,
      [&](const std::string &s) { return html_encode_ex(s, opts.html); },
      L"HTML encoded.");
}

void DecodeHtml(HWND hwndView) {
  RunTextTransform(hwndView, false, html_decode, L"HTML decoded.");
}

void EncodeBase64(HWND hwndView, const PluginOptions &opts) {
  bool ok = false;
  std::wstring target = GetTargetText(hwndView, false, ok);
  if (!ok)
    return;
  const std::string eol = ResolveBase64Eol(opts, target);
  std::string out = base64_encode_ex(utf16_to_utf8(target), opts.base64, eol);
  ReplaceTargetText(hwndView, out, L"Base64 encoded.");
}

void DecodeBase64(HWND hwndView, const PluginOptions &opts) {
  bool ok = false;
  std::wstring target = GetTargetText(hwndView, false, ok);
  if (!ok)
    return;
  const TransformResult res =
      base64_decode_ex(utf16_to_utf8(target), opts.base64);
  if (!res.ok) {
    std::wstring err = L"Base64 Error: " + utf8_to_utf16(res.error);
    Editor_SetStatusW(hwndView, err.c_str());
    return;
  }
  ReplaceTargetText(hwndView, res.value, L"Base64 decoded.");
}

void EncodeUrl(HWND hwndView, const PluginOptions &opts) {
  RunTextTransform(
      hwndView, false,
      [&](const std::string &s) { return url_encode_ex(s, opts.url); },
      L"URL encoded.");
}

void DecodeUrl(HWND hwndView, const PluginOptions &opts) {
  RunTextTransform(
      hwndView, false,
      [&](const std::string &s) { return url_decode_ex(s, opts.url); },
      L"URL decoded.");
}

void DecodeSaml(HWND hwndView) {
  RunTextTransform(hwndView, false, saml_decode, L"SAML decoded.");
}

void EncodeHex(HWND hwndView, const PluginOptions &opts) {
  RunTextTransform(
      hwndView, false,
      [&](const std::string &s) { return hex_encode_ex(s, opts.hex); },
      L"Hex encoded.");
}

void DecodeHex(HWND hwndView) {
  RunTextTransform(hwndView, false, hex_decode_ex, L"Hex decoded.");
}

void EncodeQP(HWND hwndView) {
  RunTextTransform(hwndView, false, qp_encode, L"Quoted-Printable encoded.");
}

void DecodeQP(HWND hwndView) {
  RunTextTransform(hwndView, false, qp_decode, L"Quoted-Printable decoded.");
}

std::string md5_hash(const std::string &in) { return HashTools::md5(in); }
std::string sha1_hash(const std::string &in) { return HashTools::sha1(in); }
std::string sha256_hash(const std::string &in) { return HashTools::sha256(in); }
std::string sha512_hash(const std::string &in) { return HashTools::sha512(in); }

void HashMD5(HWND hwndView, const PluginOptions &opts) {
  RunHashAction(hwndView, BCRYPT_MD5_ALGORITHM, L"MD5", opts);
}

void HashSHA1(HWND hwndView, const PluginOptions &opts) {
  RunHashAction(hwndView, BCRYPT_SHA1_ALGORITHM, L"SHA-1", opts);
}

void HashSHA256(HWND hwndView, const PluginOptions &opts) {
  RunHashAction(hwndView, BCRYPT_SHA256_ALGORITHM, L"SHA-256", opts);
}

void HashSHA512(HWND hwndView, const PluginOptions &opts) {
  RunHashAction(hwndView, BCRYPT_SHA512_ALGORITHM, L"SHA-512", opts);
}

void ConvertTimestamp(HWND hwndView, const PluginOptions &opts) {
  bool ok = false;
  std::wstring target = GetTargetText(hwndView, true, ok);
  if (!ok)
    return;
  TimeTools::ConvertResult res =
      TimeTools::SmartConvertEx(utf16_to_utf8(target), opts.time);
  if (!res.ok) {
    std::wstring err = L"Timestamp Error: " + utf8_to_utf16(res.error);
    Editor_SetStatusW(hwndView, err.c_str());
    return;
  }
  ReplaceTargetText(hwndView, res.value, L"Timestamp converted.");
}

} // namespace MimeTools
