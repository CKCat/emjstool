#pragma once
#include <nlohmann/json.hpp>
#include <string>

enum class JsonLineMode {
  kFormat,
  kMinify,
  kSort,
};

/**
 * @brief 尝试将输入解析为 JSON Lines 格式（保留键顺序）。
 * 如果成功，返回 true，并将每一行的 JSON 解析为一个 ordered_json 数组元素。
 * 失败时清空 outJson 并返回 false。
 */
bool TryParseJsonLines(const std::string &input,
                       nlohmann::ordered_json &outJson,
                       bool allowJson5 = true);

/**
 * @brief 尝试将输入作为 JSON Lines 处理，执行指定的格式化/排序/压缩操作。
 */
bool ProcessJsonLines(const std::string &input, JsonLineMode mode,
                      std::string &resultUtf8, bool allowJson5 = true,
                      bool ensureAscii = false);
