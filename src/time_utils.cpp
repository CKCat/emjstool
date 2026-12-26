#include "time_utils.h"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdio>
#include <ctime>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace TimeTools {

namespace {

std::string Trim(const std::string &s) {
  const auto isWs = [](char c) {
    return std::isspace(static_cast<unsigned char>(c)) != 0;
  };
  const auto first = std::find_if_not(s.begin(), s.end(), isWs);
  if (first == s.end())
    return {};
  const auto last = std::find_if_not(s.rbegin(), s.rend(), isWs).base();
  return std::string(first, last);
}

bool IsStrictInteger(const std::string &s) {
  if (s.empty())
    return false;
  size_t i = 0;
  if (s[0] == '-') {
    if (s.size() == 1)
      return false;
    i = 1;
  }
  for (; i < s.size(); ++i) {
    if (!std::isdigit(static_cast<unsigned char>(s[i])))
      return false;
  }
  return true;
}

bool ParseDigits(const std::string &s, size_t &pos, size_t count, int &out) {
  if (pos + count > s.size())
    return false;
  int val = 0;
  for (size_t i = 0; i < count; ++i) {
    const unsigned char c = static_cast<unsigned char>(s[pos + i]);
    if (!std::isdigit(c))
      return false;
    val = val * 10 + (c - '0');
  }
  pos += count;
  out = val;
  return true;
}

constexpr long long kUnixEpochFileTimeTicks = 116444736000000000LL;
constexpr long long kTicksPerSecond = 10000000LL;

bool UnixSecToLocalTm(long long secLL, struct tm &outTm) {
  if (secLL >= 0) {
    time_t sec = static_cast<time_t>(secLL);
    return localtime_s(&outTm, &sec) == 0;
  }
  const long long ticks = kUnixEpochFileTimeTicks + secLL * kTicksPerSecond;
  if (ticks < 0)
    return false;
  FILETIME ft{};
  ft.dwLowDateTime = static_cast<DWORD>(static_cast<unsigned long long>(ticks) & 0xFFFFFFFFULL);
  ft.dwHighDateTime = static_cast<DWORD>(static_cast<unsigned long long>(ticks) >> 32);
  SYSTEMTIME stUtc{}, stLocal{};
  if (!FileTimeToSystemTime(&ft, &stUtc))
    return false;
  if (!SystemTimeToTzSpecificLocalTime(NULL, &stUtc, &stLocal))
    return false;
  outTm = {};
  outTm.tm_year = stLocal.wYear - 1900;
  outTm.tm_mon = stLocal.wMonth - 1;
  outTm.tm_mday = stLocal.wDay;
  outTm.tm_hour = stLocal.wHour;
  outTm.tm_min = stLocal.wMinute;
  outTm.tm_sec = stLocal.wSecond;
  outTm.tm_isdst = -1;
  return true;
}

bool LocalTmToUnixSec(struct tm &lt, long long &outSec) {
  if (lt.tm_year >= 70) {
    lt.tm_isdst = -1; // Respect DST rules automatically
    time_t t = std::mktime(&lt);
    if (t == -1)
      return false;
    outSec = static_cast<long long>(t);
    return true;
  }
  if (lt.tm_year < 1601 - 1900)
    return false;
  SYSTEMTIME stLocal{}, stUtc{};
  stLocal.wYear = static_cast<WORD>(lt.tm_year + 1900);
  stLocal.wMonth = static_cast<WORD>(lt.tm_mon + 1);
  stLocal.wDay = static_cast<WORD>(lt.tm_mday);
  stLocal.wHour = static_cast<WORD>(lt.tm_hour);
  stLocal.wMinute = static_cast<WORD>(lt.tm_min);
  stLocal.wSecond = static_cast<WORD>(lt.tm_sec);
  if (!TzSpecificLocalTimeToSystemTime(NULL, &stLocal, &stUtc))
    return false;
  FILETIME ft{};
  if (!SystemTimeToFileTime(&stUtc, &ft))
    return false;
  const long long ticks = static_cast<long long>(
      (static_cast<unsigned long long>(ft.dwHighDateTime) << 32) |
      static_cast<unsigned long long>(ft.dwLowDateTime));
  outSec = (ticks - kUnixEpochFileTimeTicks) / kTicksPerSecond;
  return true;
}

ConvertResult TimestampToDateEx(const std::string &raw) {
  std::string trimmed = Trim(raw);
  if (trimmed.empty())
    return {true, "", ""};
  if (!IsStrictInteger(trimmed))
    return {false, "", "Invalid Number"};

  long long val = 0;
  const char *begin = trimmed.data();
  const char *end = begin + trimmed.size();
  auto fc = std::from_chars(begin, end, val);
  if (fc.ec != std::errc{} || fc.ptr != end)
    return {false, "", "Invalid Number"};

  const size_t digits =
      (trimmed[0] == '-') ? (trimmed.size() - 1) : trimmed.size();

  long long scale = 1;
  int fracDigits = 0;
  if (digits <= 10) {
    scale = 1;
    fracDigits = 0;
  } else if (digits <= 13) {
    scale = 1000LL;
    fracDigits = 3;
  } else if (digits <= 16) {
    scale = 1000000LL;
    fracDigits = 6;
  } else {
    scale = 1000000000LL;
    fracDigits = 9;
  }

  long long secLL = val / scale;
  long long sub = val % scale;
  if (sub < 0) {
    sub += scale;
    secLL -= 1;
  }

  struct tm lt {};
  if (!UnixSecToLocalTm(secLL, lt))
    return {false, "", "Invalid Range"};

  char baseBuf[32];
  if (std::strftime(baseBuf, sizeof(baseBuf), "%Y-%m-%d %H:%M:%S", &lt) == 0)
    return {false, "", "Invalid Range"};

  if (fracDigits == 0)
    return {true, baseBuf, ""};

  char fracBuf[16];
  std::snprintf(fracBuf, sizeof(fracBuf), ".%0*lld", fracDigits, sub);
  return {true, std::string(baseBuf) + fracBuf, ""};
}

ConvertResult DateToTimestampEx(const std::string &raw) {
  std::string s = Trim(raw);
  if (s.empty())
    return {true, "", ""};

  size_t pos = 0;
  int year = 0, month = 0, day = 0;
  int hour = 0, minute = 0, second = 0;

  if (!ParseDigits(s, pos, 4, year) || pos >= s.size() || s[pos++] != '-' ||
      !ParseDigits(s, pos, 2, month) || pos >= s.size() || s[pos++] != '-' ||
      !ParseDigits(s, pos, 2, day)) {
    return {false, "", "Parse Error"};
  }
  if (month < 1 || month > 12 || day < 1 || day > 31)
    return {false, "", "Invalid Date"};

  bool hasFraction = false;
  int ms = 0;
  bool hasTz = false;
  long long tzOffsetSec = 0;

  if (pos < s.size()) {
    if (s[pos] != ' ' && s[pos] != 'T' && s[pos] != 't')
      return {false, "", "Parse Error"};
    ++pos;
    if (!ParseDigits(s, pos, 2, hour) || pos >= s.size() || s[pos++] != ':' ||
        !ParseDigits(s, pos, 2, minute)) {
      return {false, "", "Parse Error"};
    }
    if (pos < s.size() && s[pos] == ':') {
      ++pos;
      if (!ParseDigits(s, pos, 2, second))
        return {false, "", "Parse Error"};
    }
    if (hour < 0 || hour > 23 || minute < 0 || minute > 59 || second < 0 ||
        second > 60) {
      return {false, "", "Invalid Date"};
    }

    if (pos < s.size() && s[pos] == '.') {
      ++pos;
      size_t fStart = pos;
      while (pos < s.size() && std::isdigit(static_cast<unsigned char>(s[pos])))
        ++pos;
      if (pos == fStart)
        return {false, "", "Parse Error"};
      hasFraction = true;
      std::string frac = s.substr(fStart, pos - fStart);
      if (frac.size() < 3)
        frac.append(3 - frac.size(), '0');
      ms = (frac[0] - '0') * 100 + (frac[1] - '0') * 10 + (frac[2] - '0');
    }

    if (pos < s.size()) {
      if (s[pos] == 'Z' || s[pos] == 'z') {
        hasTz = true;
        tzOffsetSec = 0;
        ++pos;
      } else if (s[pos] == '+' || s[pos] == '-') {
        const int sign = (s[pos] == '+') ? 1 : -1;
        ++pos;
        int tzh = 0, tzm = 0;
        if (!ParseDigits(s, pos, 2, tzh))
          return {false, "", "Parse Error"};
        if (pos < s.size()) {
          if (s[pos] == ':')
            ++pos;
          if (!ParseDigits(s, pos, 2, tzm))
            return {false, "", "Parse Error"};
        }
        if (tzh > 23 || tzm > 59)
          return {false, "", "Invalid Date"};
        hasTz = true;
        tzOffsetSec = sign * (static_cast<long long>(tzh) * 3600 + tzm * 60);
      }
    }

    if (pos != s.size())
      return {false, "", "Parse Error"};
  }

  struct tm lt {};
  lt.tm_year = year - 1900;
  lt.tm_mon = month - 1;
  lt.tm_mday = day;
  lt.tm_hour = hour;
  lt.tm_min = minute;
  lt.tm_sec = second;

  long long epochSec = 0;
  if (hasTz) {
    lt.tm_isdst = 0;
    time_t t = _mkgmtime(&lt);
    if (t == -1)
      return {false, "", "Invalid Date"};
    epochSec = static_cast<long long>(t) - tzOffsetSec;
  } else {
    if (!LocalTmToUnixSec(lt, epochSec))
      return {false, "", "Invalid Date"};
  }

  if (hasFraction) {
    long long outMs = epochSec * 1000LL;
    outMs += ms;
    return {true, std::to_string(outMs), ""};
  }
  return {true, std::to_string(epochSec), ""};
}

} // namespace

std::string TimestampToDate(const std::string &ts_str) {
  ConvertResult res = TimestampToDateEx(ts_str);
  return res.ok ? res.value : res.error;
}

std::string DateToTimestamp(const std::string &date_str) {
  ConvertResult res = DateToTimestampEx(date_str);
  return res.ok ? res.value : res.error;
}

ConvertResult SmartConvertEx(const std::string &input) {
  std::string trimmed = Trim(input);
  if (trimmed.empty())
    return {true, "", ""};

  if (IsStrictInteger(trimmed))
    return TimestampToDateEx(trimmed);

  return DateToTimestampEx(trimmed);
}

std::string SmartConvert(const std::string &input) {
  ConvertResult res = SmartConvertEx(input);
  return res.ok ? res.value : res.error;
}

} // namespace TimeTools
