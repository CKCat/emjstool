#pragma once
#include <climits>
#include <string>
#include <windows.h>

inline std::string utf16_to_utf8(const std::wstring &wstr) {
  if (wstr.empty() || wstr.size() > static_cast<size_t>(INT_MAX))
    return {};
  const int srcLen = static_cast<int>(wstr.size());
  const int n =
      WideCharToMultiByte(CP_UTF8, 0, wstr.data(), srcLen, NULL, 0, NULL, NULL);
  if (n <= 0)
    return {};
  std::string out(static_cast<size_t>(n), '\0');
  const int written = WideCharToMultiByte(CP_UTF8, 0, wstr.data(), srcLen,
                                          &out[0], n, NULL, NULL);
  if (written <= 0)
    return {};
  return out;
}

inline std::wstring utf8_to_utf16(const std::string &str) {
  if (str.empty() || str.size() > static_cast<size_t>(INT_MAX))
    return {};
  const int srcLen = static_cast<int>(str.size());
  const int n = MultiByteToWideChar(CP_UTF8, 0, str.data(), srcLen, NULL, 0);
  if (n <= 0)
    return {};
  std::wstring out(static_cast<size_t>(n), L'\0');
  const int written =
      MultiByteToWideChar(CP_UTF8, 0, str.data(), srcLen, &out[0], n);
  if (written <= 0)
    return {};
  return out;
}
