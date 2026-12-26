#pragma once

#include <string>
#include <string_view>

/**
 * @brief 将 JSON5 风格的输入转换为标准 JSON。
 * 支持：行/块注释、单引号、裸键、尾随逗号、十六进制整数、数值前导+/小数点、多行字符串续行、\xHH/\v/\0 转义、BOM/NBSP。
 */
std::string ConvertJson5ToJson(std::string_view input);
