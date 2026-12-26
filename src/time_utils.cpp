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

bool IsLeapYear(int year) noexcept {
  return (year % 4 == 0) && (year % 100 != 0 || year % 400 == 0);
}

int DaysInMonth(int year, int month) noexcept {
  switch (month) {
  case 1:
  case 3:
  case 5:
  case 7:
  case 8:
  case 10:
  case 12:
    return 31;
  case 4:
  case 6:
  case 9:
  case 11:
    return 30;
  case 2:
    return IsLeapYear(year) ? 29 : 28;
  default:
    return 0;
  }
}

bool IsValidCalendarDate(int year, int month, int day) noexcept {
  if (month < 1 || month > 12)
    return false;
  const int maxDay = DaysInMonth(year, month);
  return day >= 1 && day <= maxDay;
}

bool NaiveTmToUnixSec(struct tm &lt, bool useUtc, long long &outSec) {
  if (useUtc) {
    if (lt.tm_year >= 70) {
      struct tm tmp = lt;
      tmp.tm_isdst = 0;
      time_t t = _mkgmtime(&tmp);
      if (t != -1) {
        outSec = static_cast<long long>(t);
        return true;
      }
      // Fall through to FILETIME conversion if CRT rejects boundary date.
    }
    if (lt.tm_year < 1601 - 1900)
      return false;
    SYSTEMTIME stUtc{};
    stUtc.wYear = static_cast<WORD>(lt.tm_year + 1900);
    stUtc.wMonth = static_cast<WORD>(lt.tm_mon + 1);
    stUtc.wDay = static_cast<WORD>(lt.tm_mday);
    stUtc.wHour = static_cast<WORD>(lt.tm_hour);
    stUtc.wMinute = static_cast<WORD>(lt.tm_min);
    stUtc.wSecond = static_cast<WORD>(lt.tm_sec);
    FILETIME ft{};
    if (!SystemTimeToFileTime(&stUtc, &ft))
      return false;
    const long long ticks = static_cast<long long>(
        (static_cast<unsigned long long>(ft.dwHighDateTime) << 32) |
        static_cast<unsigned long long>(ft.dwLowDateTime));
    outSec = (ticks - kUnixEpochFileTimeTicks) / kTicksPerSecond;
    return true;
  }

  if (lt.tm_year >= 70) {
    struct tm tmp = lt;
    tmp.tm_isdst = -1; // Respect DST rules automatically
    time_t t = std::mktime(&tmp);
    if (t != -1) {
      outSec = static_cast<long long>(t);
      return true;
    }
    // Fall through for UTC+N local times on 1970-01-01 whose UTC epoch is negative.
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
  if (!TzSpecificLocalTimeToSystemTime(nullptr, &stLocal, &stUtc))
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

bool UnixSecToTm(long long secLL, bool useUtc, struct tm &outTm,
                 int &outTzOffsetMinutes) {
  outTzOffsetMinutes = 0;
  if (secLL >= 0) {
    time_t sec = static_cast<time_t>(secLL);
    if (useUtc) {
      return gmtime_s(&outTm, &sec) == 0;
    }
    if (localtime_s(&outTm, &sec) != 0)
      return false;
    struct tm localCopy = outTm;
    localCopy.tm_isdst = 0;
    long long localAsUtc = 0;
    if (NaiveTmToUnixSec(localCopy, /*useUtc=*/true, localAsUtc)) {
      outTzOffsetMinutes = static_cast<int>((localAsUtc - secLL) / 60);
    }
    return true;
  }

  const long long ticks = kUnixEpochFileTimeTicks + secLL * kTicksPerSecond;
  if (ticks < 0)
    return false;
  FILETIME ft{};
  ft.dwLowDateTime =
      static_cast<DWORD>(static_cast<unsigned long long>(ticks) & 0xFFFFFFFFULL);
  ft.dwHighDateTime =
      static_cast<DWORD>(static_cast<unsigned long long>(ticks) >> 32);
  SYSTEMTIME stUtc{}, stTarget{};
  if (!FileTimeToSystemTime(&ft, &stUtc))
    return false;
  if (useUtc) {
    stTarget = stUtc;
  } else {
    if (!SystemTimeToTzSpecificLocalTime(nullptr, &stUtc, &stTarget))
      return false;
    FILETIME ftLocal{};
    if (SystemTimeToFileTime(&stTarget, &ftLocal)) {
      const long long localTicks = static_cast<long long>(
          (static_cast<unsigned long long>(ftLocal.dwHighDateTime) << 32) |
          static_cast<unsigned long long>(ftLocal.dwLowDateTime));
      outTzOffsetMinutes =
          static_cast<int>((localTicks - ticks) / (kTicksPerSecond * 60LL));
    }
  }
  outTm = {};
  outTm.tm_year = stTarget.wYear - 1900;
  outTm.tm_mon = stTarget.wMonth - 1;
  outTm.tm_mday = stTarget.wDay;
  outTm.tm_hour = stTarget.wHour;
  outTm.tm_min = stTarget.wMinute;
  outTm.tm_sec = stTarget.wSecond;
  outTm.tm_isdst = useUtc ? 0 : -1;
  return true;
}

ConvertResult TimestampToDateImpl(const std::string &raw,
                                  const TimeOptions &opts) {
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
  int tzOffsetMinutes = 0;
  if (!UnixSecToTm(secLL, opts.useUtc, lt, tzOffsetMinutes))
    return {false, "", "Invalid Range"};

  const bool iso = (opts.dateFormat == TimeDateFormat::kIso8601);
  char baseBuf[32];
  if (std::strftime(baseBuf, sizeof(baseBuf),
                    iso ? "%Y-%m-%dT%H:%M:%S" : "%Y-%m-%d %H:%M:%S",
                    &lt) == 0) {
    return {false, "", "Invalid Range"};
  }

  std::string out(baseBuf);
  if (fracDigits > 0) {
    char fracBuf[16];
    std::snprintf(fracBuf, sizeof(fracBuf), ".%0*lld", fracDigits, sub);
    out += fracBuf;
  }

  if (iso) {
    if (opts.useUtc) {
      out.push_back('Z');
    } else {
      const char sign = (tzOffsetMinutes >= 0) ? '+' : '-';
      const int absMin =
          (tzOffsetMinutes >= 0) ? tzOffsetMinutes : -tzOffsetMinutes;
      char tzBuf[16];
      std::snprintf(tzBuf, sizeof(tzBuf), "%c%02d:%02d", sign, absMin / 60,
                    absMin % 60);
      out += tzBuf;
    }
  }
  return {true, std::move(out), ""};
}

ConvertResult DateToTimestampImpl(const std::string &raw,
                                  const TimeOptions &opts) {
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
  if (!IsValidCalendarDate(year, month, day))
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
        second > 59) {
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
    long long utcSec = 0;
    if (!NaiveTmToUnixSec(lt, /*useUtc=*/true, utcSec))
      return {false, "", "Invalid Date"};
    epochSec = utcSec - tzOffsetSec;
  } else {
    if (!NaiveTmToUnixSec(lt, opts.useUtc, epochSec))
      return {false, "", "Invalid Date"};
  }

  const bool outputMs =
      (opts.timestampUnit == TimestampOutputUnit::kMilliseconds) ||
      (opts.timestampUnit == TimestampOutputUnit::kAuto && hasFraction);
  if (outputMs) {
    long long outMs = epochSec * 1000LL + ms;
    return {true, std::to_string(outMs), ""};
  }
  return {true, std::to_string(epochSec), ""};
}

} // namespace

ConvertResult TimestampToDateEx(const std::string &raw,
                                const TimeOptions &opts) {
  return TimestampToDateImpl(raw, opts);
}

ConvertResult DateToTimestampEx(const std::string &raw,
                                const TimeOptions &opts) {
  return DateToTimestampImpl(raw, opts);
}

std::string TimestampToDate(const std::string &ts_str) {
  ConvertResult res = TimestampToDateImpl(ts_str, TimeOptions{});
  return res.ok ? res.value : res.error;
}

std::string DateToTimestamp(const std::string &date_str) {
  ConvertResult res = DateToTimestampImpl(date_str, TimeOptions{});
  return res.ok ? res.value : res.error;
}

ConvertResult SmartConvertEx(const std::string &input,
                             const TimeOptions &opts) {
  std::string trimmed = Trim(input);
  if (trimmed.empty())
    return {true, "", ""};

  if (IsStrictInteger(trimmed))
    return TimestampToDateImpl(trimmed, opts);

  return DateToTimestampImpl(trimmed, opts);
}

ConvertResult SmartConvertEx(const std::string &input) {
  return SmartConvertEx(input, TimeOptions{});
}

std::string SmartConvert(const std::string &input) {
  ConvertResult res = SmartConvertEx(input);
  return res.ok ? res.value : res.error;
}

} // namespace TimeTools
