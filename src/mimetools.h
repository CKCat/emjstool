#pragma once
#include "plugin_options.h"
#include <string>
#include <windows.h>

namespace MimeTools {

struct TransformResult {
  bool ok = false;
  std::string value;
  std::string error;
};

// --- 纯算法函数 (用于单元测试，默认签名 100% 向后兼容) ---

std::string base64_encode(const std::string &in);
std::string base64_decode(const std::string &in);
std::string base64_encode_ex(const std::string &in, const Base64Options &opts,
                             const std::string &eol = "\r\n");
TransformResult base64_decode_ex(const std::string &in,
                                 const Base64Options &opts);

std::string url_encode(const std::string &value);
std::string url_decode(const std::string &value);
std::string url_encode_ex(const std::string &value, const UrlOptions &opts);
std::string url_decode_ex(const std::string &value, const UrlOptions &opts);

std::string qp_encode(const std::string &in);
std::string qp_decode(const std::string &in);

std::string hex_encode(const std::string &in);
std::string hex_decode(const std::string &in);
std::string hex_encode_ex(const std::string &in, const HexOptions &opts);
std::string hex_decode_ex(const std::string &in);

std::string saml_decode(const std::string &in);

std::string html_encode(const std::string &in);
std::string html_decode(const std::string &in);
std::string html_encode_ex(const std::string &in, const HtmlOptions &opts);

std::string format_hash_digest(const std::string &rawBytes,
                               HashOutputFormat fmt);

std::string md5_hash(const std::string &in);
std::string sha1_hash(const std::string &in);
std::string sha256_hash(const std::string &in);
std::string sha512_hash(const std::string &in);

// --- EmEditor 交互函数 (插件调用) ---

void EncodeBase64(HWND hwndView, const PluginOptions &opts = PluginOptions{});
void DecodeBase64(HWND hwndView, const PluginOptions &opts = PluginOptions{});
void EncodeUrl(HWND hwndView, const PluginOptions &opts = PluginOptions{});
void DecodeUrl(HWND hwndView, const PluginOptions &opts = PluginOptions{});
void DecodeSaml(HWND hwndView);
void EncodeHex(HWND hwndView, const PluginOptions &opts = PluginOptions{});
void DecodeHex(HWND hwndView);
void EncodeQP(HWND hwndView);
void DecodeQP(HWND hwndView);
void EncodeHtml(HWND hwndView, const PluginOptions &opts = PluginOptions{});
void DecodeHtml(HWND hwndView);

void HashMD5(HWND hwndView, const PluginOptions &opts = PluginOptions{});
void HashSHA1(HWND hwndView, const PluginOptions &opts = PluginOptions{});
void HashSHA256(HWND hwndView, const PluginOptions &opts = PluginOptions{});
void HashSHA512(HWND hwndView, const PluginOptions &opts = PluginOptions{});

void ConvertTimestamp(HWND hwndView,
                      const PluginOptions &opts = PluginOptions{});

} // namespace MimeTools
