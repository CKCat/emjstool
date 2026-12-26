#pragma once

#include <climits>
#include <string>
#include <string_view>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

inline bool TryUtf16ToUtf8(std::wstring_view wstr, std::string &out) {
  out.clear();
  if (wstr.empty())
    return true;
  if (wstr.size() > static_cast<size_t>(INT_MAX))
    return false;
  const int src_len = static_cast<int>(wstr.size());
  const int n = WideCharToMultiByte(CP_UTF8, 0, wstr.data(), src_len, nullptr,
                                    0, nullptr, nullptr);
  if (n <= 0)
    return false;
  out.assign(static_cast<size_t>(n), '\0');
  const int written = WideCharToMultiByte(CP_UTF8, 0, wstr.data(), src_len,
                                          &out[0], n, nullptr, nullptr);
  if (written <= 0) {
    out.clear();
    return false;
  }
  out.resize(static_cast<size_t>(written));
  return true;
}

inline bool TryUtf8ToUtf16(std::string_view str, std::wstring &out) {
  out.clear();
  if (str.empty())
    return true;
  if (str.size() > static_cast<size_t>(INT_MAX))
    return false;
  const int src_len = static_cast<int>(str.size());
  const int n =
      MultiByteToWideChar(CP_UTF8, 0, str.data(), src_len, nullptr, 0);
  if (n <= 0)
    return false;
  out.assign(static_cast<size_t>(n), L'\0');
  const int written =
      MultiByteToWideChar(CP_UTF8, 0, str.data(), src_len, &out[0], n);
  if (written <= 0) {
    out.clear();
    return false;
  }
  out.resize(static_cast<size_t>(written));
  return true;
}

inline std::string utf16_to_utf8(const std::wstring &wstr) {
  std::string out;
  if (!TryUtf16ToUtf8(wstr, out))
    return {};
  return out;
}

inline std::wstring utf8_to_utf16(const std::string &str) {
  std::wstring out;
  if (!TryUtf8ToUtf16(str, out))
    return {};
  return out;
}
