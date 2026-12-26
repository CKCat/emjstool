#pragma once
#include "plugin_options.h"
#include <cstdint>
#include <string>

namespace TimeTools {

struct ConvertResult {
  bool ok = false;
  std::string value;
  std::string error;
};

/**
 * @brief 将时间戳转换为日期字符串 (自动识别秒/毫秒/微秒/纳秒及负时间戳)
 */
std::string TimestampToDate(const std::string &ts_str);
ConvertResult TimestampToDateEx(const std::string &raw,
                                const TimeOptions &opts);

/**
 * @brief 将日期字符串转换为时间戳 (支持 YYYY-MM-DD [HH:MM:SS[.sss]][Z|±HH:MM])
 */
std::string DateToTimestamp(const std::string &date_str);
ConvertResult DateToTimestampEx(const std::string &raw,
                                const TimeOptions &opts);

/**
 * @brief 智能转换：返回结构化结果，便于 UI 避免错误覆盖正文
 */
ConvertResult SmartConvertEx(const std::string &input);
ConvertResult SmartConvertEx(const std::string &input, const TimeOptions &opts);

/**
 * @brief 智能转换：根据内容自动决定转换方向
 */
std::string SmartConvert(const std::string &input);

} // namespace TimeTools
