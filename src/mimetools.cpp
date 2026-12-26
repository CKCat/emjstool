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
#include <exception>
#include <mutex>
#include <string>
#include <string_view>

namespace MimeTools {

namespace {

constexpr char HEX_UPPER[] = "0123456789ABCDEF";
constexpr char HEX_LOWER[] = "0123456789abcdef";

constexpr std::array<int8_t, 256> MakeDecodeTable(const char *alphabet,
                                                  bool allowUrlSafeAlias) noexcept {
  std::array<int8_t, 256> t{};
  for (int i = 0; i < 256; ++i)
    t[static_cast<size_t>(i)] = -1;
  for (int i = 0; i < 64; ++i)
    t[static_cast<unsigned char>(alphabet[i])] = static_cast<int8_t>(i);
  if (allowUrlSafeAlias) {
    if (t[static_cast<unsigned char>('-')] == -1)
      t[static_cast<unsigned char>('-')] = 62;
    if (t[static_cast<unsigned char>('_')] == -1)
      t[static_cast<unsigned char>('_')] = 63;
  }
  return t;
}

constexpr std::array<int8_t, 256> kStdDecodeTableAlias =
    MakeDecodeTable(kBase64StdAlphabet, true);
constexpr std::array<int8_t, 256> kStdDecodeTableStrict =
    MakeDecodeTable(kBase64StdAlphabet, false);
constexpr std::array<int8_t, 256> kUrlDecodeTable =
    MakeDecodeTable(kBase64UrlAlphabet, false);
constexpr std::array<int8_t, 256> kUnixCryptDecodeTable =
    MakeDecodeTable(kBase64UnixCryptAlphabet, false);
constexpr std::array<int8_t, 256> kImapDecodeTable =
    MakeDecodeTable(kBase64ImapAlphabet, false);

bool CopyUtf8ToClipboard(HWND hwndOwner, const std::string &textUtf8) {
  std::wstring textW;
  if (!TryUtf8ToUtf16(textUtf8, textW))
    return false;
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

std::array<int8_t, 256> BuildCustomDecodeTable(const std::string &alphabet,
                                               bool allowUrlSafeAlias) noexcept {
  std::array<int8_t, 256> t{};
  for (int i = 0; i < 256; ++i)
    t[static_cast<size_t>(i)] = -1;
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

constexpr bool IsUrlUnreserved(unsigned char c) noexcept {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
         (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
}

constexpr bool IsHexDelim(char ch) noexcept {
  return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\v' ||
         ch == '\f' || ch == ':' || ch == ',' || ch == ';' || ch == '{' ||
         ch == '}' || ch == '[' || ch == ']' || ch == '(' || ch == ')';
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
  std::string_view name;
  uint32_t codePoint;
};

constexpr NamedEntity NAMED_ENTITIES[] = {
    {"lt", '<'},        {"gt", '>'},        {"amp", '&'},       {"quot", '"'},
    {"apos", '\''},     {"nbsp", 0x00A0},   {"copy", 0x00A9},   {"reg", 0x00AE},
    {"trade", 0x2122},  {"mdash", 0x2014},  {"ndash", 0x2013},  {"hellip", 0x2026},
    {"laquo", 0x00AB},  {"raquo", 0x00BB},  {"lsquo", 0x2018},  {"rsquo", 0x2019},
    {"ldquo", 0x201C},  {"rdquo", 0x201D},  {"bull", 0x2022},   {"middot", 0x00B7},
    {"times", 0x00D7},  {"divide", 0x00F7}, {"plusmn", 0x00B1}, {"deg", 0x00B0},
    {"euro", 0x20AC},   {"pound", 0x00A3},  {"yen", 0x00A5},    {"cent", 0x00A2},
};

bool LookupNamedEntity(std::string_view entity, uint32_t &outCodePoint) noexcept {
  for (const auto &entry : NAMED_ENTITIES) {
    if (entity == entry.name) {
      outCodePoint = entry.codePoint;
      return true;
    }
  }
  return false;
}

struct TargetSelection {
  bool allSelected = false;
  POINT_PTR oldStart{0, 0};
  POINT_PTR oldEnd{0, 0};

  void Restore(HWND hwndView) const noexcept {
    if (allSelected && hwndView != nullptr && IsWindow(hwndView)) {
      Editor_SetCaretPos(hwndView, POS_LOGICAL_W,
                         const_cast<POINT_PTR *>(&oldStart));
      Editor_SetCaretPosEx(hwndView, POS_LOGICAL_W,
                           const_cast<POINT_PTR *>(&oldEnd), TRUE);
    }
  }
};

std::wstring GetTargetText(HWND hwndView, bool requireSelection, bool &ok,
                           TargetSelection &sel) {
  ok = false;
  sel = {};
  Editor_GetSelStart(hwndView, POS_LOGICAL_W, &sel.oldStart);
  Editor_GetSelEnd(hwndView, POS_LOGICAL_W, &sel.oldEnd);

  UINT_PTR nLen = Editor_GetSelTextW(hwndView, 0, nullptr);
  if (nLen <= 1) {
    if (requireSelection) {
      Editor_SetStatusW(hwndView, L"Please select text first.");
      return {};
    }
    Editor_ExecCommand(hwndView, EEID_EDIT_SELECT_ALL);
    sel.allSelected = true;
    nLen = Editor_GetSelTextW(hwndView, 0, nullptr);
    if (nLen <= 1) {
      sel.Restore(hwndView);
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
                       LPCWSTR statusMsg, const TargetSelection &sel) {
  const bool hasNull = (resultUtf8.find('\0') != std::string::npos);
  std::wstring resultW;
  bool convOk = false;
  if (hasNull) {
    std::string sanitized;
    sanitized.reserve(resultUtf8.size());
    for (char c : resultUtf8) {
      if (c != '\0')
        sanitized.push_back(c);
    }
    convOk = TryUtf8ToUtf16(sanitized, resultW);
  } else {
    convOk = TryUtf8ToUtf16(resultUtf8, resultW);
  }
  if (!convOk) {
    sel.Restore(hwndView);
    Editor_SetStatusW(hwndView, L"Text too large or encoding conversion failed.");
    return;
  }
  Editor_InsertW(hwndView, resultW.c_str());
  if (hasNull) {
    Editor_SetStatusW(
        hwndView, L"Completed (warning: embedded NUL bytes were stripped).");
  } else if (statusMsg != nullptr) {
    Editor_SetStatusW(hwndView, statusMsg);
  }
}

void ReportMimeException(HWND hwndView, const std::string &msg,
                         const TargetSelection &sel) noexcept {
  try {
    sel.Restore(hwndView);
    if (hwndView != nullptr && IsWindow(hwndView)) {
      std::wstring status = L"MimeTools Error: ";
      std::wstring wMsg;
      if (TryUtf8ToUtf16(msg, wMsg)) {
        status += wMsg;
      } else {
        status += L"unexpected error.";
      }
      Editor_SetStatusW(hwndView, status.c_str());
    }
  } catch (...) {
  }
}

template <typename Fn>
void RunTextTransform(HWND hwndView, bool requireSelection, Fn &&fn,
                      LPCWSTR statusMsg) {
  TargetSelection sel;
  try {
    bool ok = false;
    std::wstring target = GetTargetText(hwndView, requireSelection, ok, sel);
    if (!ok)
      return;
    std::string targetUtf8;
    if (!TryUtf16ToUtf8(target, targetUtf8)) {
      sel.Restore(hwndView);
      Editor_SetStatusW(hwndView,
                        L"Text too large or encoding conversion failed.");
      return;
    }
    target.clear();
    target.shrink_to_fit();
    std::string out = fn(targetUtf8);
    ReplaceTargetText(hwndView, out, statusMsg, sel);
  } catch (const std::exception &e) {
    ReportMimeException(hwndView, e.what(), sel);
  } catch (...) {
    ReportMimeException(hwndView, "unexpected error.", sel);
  }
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
  const std::string_view lineSep = eol.empty() ? std::string_view("\r\n")
                                               : std::string_view(eol);

  const size_t rawEst = ((in.size() + 2) / 3) * 4;
  const size_t wrapExtra =
      (wrap > 0 && rawEst > static_cast<size_t>(wrap))
          ? ((rawEst - 1) / static_cast<size_t>(wrap)) * lineSep.size()
          : 0;

  std::string out;
  out.reserve(rawEst + wrapExtra);

  size_t lineLen = 0;
  size_t emitted = 0;
  auto emitChar = [&](char ch) {
    if (wrap > 0 && lineLen == static_cast<size_t>(wrap)) {
      out.append(lineSep);
      lineLen = 0;
    }
    out.push_back(ch);
    ++lineLen;
    ++emitted;
  };

  int val = 0;
  int valb = -6;
  for (unsigned char c : in) {
    val = (val << 8) + c;
    valb += 8;
    while (valb >= 0) {
      emitChar(alpha[(val >> valb) & 0x3F]);
      valb -= 6;
    }
  }
  if (valb > -6)
    emitChar(alpha[((val << 8) >> (valb + 8)) & 0x3F]);
  if (emitPad) {
    while (emitted % 4 != 0)
      emitChar(padCh);
  }
  return out;
}

TransformResult base64_decode_ex(const std::string &in,
                                 const Base64Options &opts) {
  const bool valid =
      ValidateBase64Config(opts.alphabet, opts.emitPadding, opts.padChar).ok;
  const bool allowAlias =
      (opts.preset == Base64Preset::kStandard && !opts.strictDecode);
  const bool emitPad = valid ? opts.emitPadding : true;
  const char padCh = (valid && opts.padChar != '\0') ? opts.padChar : '=';

  const std::array<int8_t, 256> *tablePtr = nullptr;
  std::array<int8_t, 256> customTable{};
  const std::string_view alphaView =
      valid ? std::string_view(opts.alphabet)
            : std::string_view(kBase64StdAlphabet);

  if (alphaView == kBase64StdAlphabet) {
    tablePtr = allowAlias ? &kStdDecodeTableAlias : &kStdDecodeTableStrict;
  } else if (alphaView == kBase64UrlAlphabet) {
    tablePtr = &kUrlDecodeTable;
  } else if (alphaView == kBase64UnixCryptAlphabet) {
    tablePtr = &kUnixCryptDecodeTable;
  } else if (alphaView == kBase64ImapAlphabet) {
    tablePtr = &kImapDecodeTable;
  } else {
    customTable = BuildCustomDecodeTable(std::string(alphaView), allowAlias);
    tablePtr = &customTable;
  }
  const auto &table = *tablePtr;

  std::string out;
  out.reserve((in.size() * 3) / 4);
  int val = 0;
  int valb = -8;
  bool seenPad = false;
  size_t dataCount = 0;
  size_t padCount = 0;

  for (size_t i = 0; i < in.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(in[i]);
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      continue;
    }
    const bool isConfiguredPad =
        emitPad && c == static_cast<unsigned char>(padCh);
    const bool isLegacyAliasPad =
        !opts.strictDecode && c == '=' && table[static_cast<unsigned char>('=')] == -1;
    if (isConfiguredPad || isLegacyAliasPad) {
      seenPad = true;
      ++padCount;
      if (opts.strictDecode && padCount > 2) {
        return {false, "", "Invalid Base64 padding length."};
      }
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
    ++dataCount;
    val = (val << 6) + d;
    valb += 6;
    if (valb >= 0) {
      out.push_back(static_cast<char>((val >> valb) & 0xFF));
      valb -= 8;
    }
  }

  if (opts.strictDecode) {
    if (dataCount % 4 == 1) {
      return {false, "", "Invalid Base64 length (dangling single character)."};
    }
    if (padCount > 0 && (dataCount + padCount) % 4 != 0) {
      return {false, "", "Invalid Base64 padding length."};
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
  const size_t n = in.size();
  std::string out;

  switch (opts.separator) {
  case HexSeparator::kNone:
    out.reserve(n * 2);
    for (size_t i = 0; i < n; ++i) {
      const unsigned char c = static_cast<unsigned char>(in[i]);
      out.push_back(hex[c >> 4]);
      out.push_back(hex[c & 0x0F]);
    }
    break;
  case HexSeparator::kSpace:
    out.reserve(n * 3 - 1);
    for (size_t i = 0; i < n; ++i) {
      if (i > 0)
        out.push_back(' ');
      const unsigned char c = static_cast<unsigned char>(in[i]);
      out.push_back(hex[c >> 4]);
      out.push_back(hex[c & 0x0F]);
    }
    break;
  case HexSeparator::kColon:
    out.reserve(n * 3 - 1);
    for (size_t i = 0; i < n; ++i) {
      if (i > 0)
        out.push_back(':');
      const unsigned char c = static_cast<unsigned char>(in[i]);
      out.push_back(hex[c >> 4]);
      out.push_back(hex[c & 0x0F]);
    }
    break;
  case HexSeparator::kBackslashX:
    out.reserve(n * 4);
    for (size_t i = 0; i < n; ++i) {
      const unsigned char c = static_cast<unsigned char>(in[i]);
      out.push_back('\\');
      out.push_back('x');
      out.push_back(hex[c >> 4]);
      out.push_back(hex[c & 0x0F]);
    }
    break;
  case HexSeparator::kCArray:
    out.reserve(n * 6 - 2);
    for (size_t i = 0; i < n; ++i) {
      if (i > 0) {
        out.push_back(',');
        out.push_back(' ');
      }
      const unsigned char c = static_cast<unsigned char>(in[i]);
      out.push_back('0');
      out.push_back('x');
      out.push_back(hex[c >> 4]);
      out.push_back(hex[c & 0x0F]);
    }
    break;
  }
  return out;
}

std::string hex_decode_ex(const std::string &in) {
  std::string res;
  res.reserve(in.size() / 2);
  size_t i = 0;
  const size_t n = in.size();

  while (i < n) {
    while (i < n && IsHexDelim(in[i]))
      ++i;
    if (i >= n)
      break;

    // Skip optional 0x / \x prefix at start of token
    if ((in[i] == '0' || in[i] == '\\') && i + 1 < n &&
        (in[i + 1] == 'x' || in[i + 1] == 'X')) {
      i += 2;
      if (i >= n || IsHexDelim(in[i]))
        continue;
    }

    const size_t tokStart = i;
    bool allHex = true;
    while (i < n && !IsHexDelim(in[i])) {
      // Stop before a new \x escaped byte sequence inside packed strings like \x48\x69
      if (i > tokStart && in[i] == '\\' && i + 1 < n &&
          (in[i + 1] == 'x' || in[i + 1] == 'X')) {
        break;
      }
      if (HexVal(static_cast<unsigned char>(in[i])) < 0) {
        allHex = false;
      }
      ++i;
    }

    const size_t tokLen = i - tokStart;
    if (!allHex || tokLen < 2) {
      continue;
    }
    const size_t pairCount = tokLen / 2;
    for (size_t k = 0; k < pairCount; ++k) {
      const int hi =
          HexVal(static_cast<unsigned char>(in[tokStart + k * 2]));
      const int lo =
          HexVal(static_cast<unsigned char>(in[tokStart + k * 2 + 1]));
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
  // Never treat literal '+' as space: raw (already URL-decoded) Base64 uses '+'
  std::string stage1 =
      url_decode_ex(in, UrlOptions{/*spaceAsPlus=*/false, /*decodePlusAsSpace=*/false});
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
    std::string dest(cap, '\0');
    unsigned int destLen = static_cast<unsigned int>(cap);
    int res = tinf_uncompress(dest.data(), &destLen, compressed.data(),
                              static_cast<unsigned int>(compressed.size()));
    if (res == TINF_OK) {
      dest.resize(destLen);
      return dest;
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
        char digits[8];
        int count = 0;
        uint32_t v = uni;
        do {
          digits[count++] = HEX_UPPER[v & 0x0F];
          v >>= 4;
        } while (v != 0);
        out += "&#x";
        while (count > 0) {
          out.push_back(digits[--count]);
        }
        out.push_back(';');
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
  const size_t n = in.length();
  for (size_t i = 0; i < n; ++i) {
    if (in[i] == '&') {
      // Bounded lookahead of at most 16 bytes guarantees O(N) worst-case time
      const size_t limit = (std::min)(n, i + 17);
      size_t end = n;
      for (size_t j = i + 1; j < limit; ++j) {
        if (in[j] == ';') {
          end = j;
          break;
        }
        if (in[j] == '&') {
          break;
        }
      }

      if (end < n && end > i + 1) {
        const std::string_view entity(in.data() + i + 1, end - i - 1);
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
  TargetSelection sel;
  try {
    bool ok = false;
    std::wstring target = GetTargetText(hwndView, true, ok, sel);
    if (!ok)
      return;
    std::string targetUtf8;
    if (!TryUtf16ToUtf8(target, targetUtf8)) {
      sel.Restore(hwndView);
      Editor_SetStatusW(hwndView,
                        L"Text too large or encoding conversion failed.");
      return;
    }
    target.clear();
    target.shrink_to_fit();
    const std::string raw = HashTools::ComputeHashBytes(algo, targetUtf8);
    const std::string digest = format_hash_digest(raw, opts.hash.format);
    if (digest.empty()) {
      sel.Restore(hwndView);
      Editor_SetStatusW(hwndView, L"Hash computation failed.");
      return;
    }
    if (opts.hash.action == HashOutputAction::kCopyToClipboard) {
      if (CopyUtf8ToClipboard(hwndView, digest)) {
        std::wstring msg =
            std::wstring(label) + L" copied: " + utf8_to_utf16(digest);
        Editor_SetStatusW(hwndView, msg.c_str());
      } else {
        Editor_SetStatusW(hwndView, L"Failed to copy hash to clipboard.");
      }
      return;
    }
    std::wstring doneMsg = std::wstring(label) + L" hash computed.";
    ReplaceTargetText(hwndView, digest, doneMsg.c_str(), sel);
  } catch (const std::exception &e) {
    ReportMimeException(hwndView, e.what(), sel);
  } catch (...) {
    ReportMimeException(hwndView, "unexpected error.", sel);
  }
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
  TargetSelection sel;
  try {
    bool ok = false;
    std::wstring target = GetTargetText(hwndView, false, ok, sel);
    if (!ok)
      return;
    const std::string eol = ResolveBase64Eol(opts, target);
    std::string targetUtf8;
    if (!TryUtf16ToUtf8(target, targetUtf8)) {
      sel.Restore(hwndView);
      Editor_SetStatusW(hwndView,
                        L"Text too large or encoding conversion failed.");
      return;
    }
    target.clear();
    target.shrink_to_fit();
    std::string out = base64_encode_ex(targetUtf8, opts.base64, eol);
    ReplaceTargetText(hwndView, out, L"Base64 encoded.", sel);
  } catch (const std::exception &e) {
    ReportMimeException(hwndView, e.what(), sel);
  } catch (...) {
    ReportMimeException(hwndView, "unexpected error.", sel);
  }
}

void DecodeBase64(HWND hwndView, const PluginOptions &opts) {
  TargetSelection sel;
  try {
    bool ok = false;
    std::wstring target = GetTargetText(hwndView, false, ok, sel);
    if (!ok)
      return;
    std::string targetUtf8;
    if (!TryUtf16ToUtf8(target, targetUtf8)) {
      sel.Restore(hwndView);
      Editor_SetStatusW(hwndView,
                        L"Text too large or encoding conversion failed.");
      return;
    }
    target.clear();
    target.shrink_to_fit();
    const TransformResult res = base64_decode_ex(targetUtf8, opts.base64);
    if (!res.ok) {
      sel.Restore(hwndView);
      std::wstring err = L"Base64 Error: " + utf8_to_utf16(res.error);
      Editor_SetStatusW(hwndView, err.c_str());
      return;
    }
    ReplaceTargetText(hwndView, res.value, L"Base64 decoded.", sel);
  } catch (const std::exception &e) {
    ReportMimeException(hwndView, e.what(), sel);
  } catch (...) {
    ReportMimeException(hwndView, "unexpected error.", sel);
  }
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
  TargetSelection sel;
  try {
    bool ok = false;
    std::wstring target = GetTargetText(hwndView, true, ok, sel);
    if (!ok)
      return;
    std::string targetUtf8;
    if (!TryUtf16ToUtf8(target, targetUtf8)) {
      sel.Restore(hwndView);
      Editor_SetStatusW(hwndView,
                        L"Text too large or encoding conversion failed.");
      return;
    }
    TimeTools::ConvertResult res =
        TimeTools::SmartConvertEx(targetUtf8, opts.time);
    if (!res.ok) {
      sel.Restore(hwndView);
      std::wstring err = L"Timestamp Error: " + utf8_to_utf16(res.error);
      Editor_SetStatusW(hwndView, err.c_str());
      return;
    }
    ReplaceTargetText(hwndView, res.value, L"Timestamp converted.", sel);
  } catch (const std::exception &e) {
    ReportMimeException(hwndView, e.what(), sel);
  } catch (...) {
    ReportMimeException(hwndView, "unexpected error.", sel);
  }
}

} // namespace MimeTools
