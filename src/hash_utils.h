#pragma once

#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>

#pragma comment(lib, "bcrypt.lib")

namespace HashTools {

/**
 * @brief 显式释放缓存的 CNG 算法句柄（应在正常卸载路径调用，避免 Loader Lock 析构）
 */
void Shutdown() noexcept;

/**
 * @brief 使用 Windows CNG API 计算原始二进制摘要字节
 */
std::string ComputeHashBytes(LPCWSTR algo, const std::string &input);

/**
 * @brief 使用 Windows CNG API 计算哈希值
 * @param algo 算法标识符 (如 BCRYPT_MD5_ALGORITHM)
 * @param input 输入字符串 (UTF-8)
 * @return 十六进制哈希字符串
 */
std::string ComputeHash(LPCWSTR algo, const std::string &input);

std::string md5(const std::string &input);
std::string sha1(const std::string &input);
std::string sha256(const std::string &input);
std::string sha512(const std::string &input);

} // namespace HashTools
