#pragma once

#include "jsonl_utils.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

struct JsonProcessOptions {
  JsonLineMode mode = JsonLineMode::kFormat;
  bool allowJson5 = true;
  bool ensureAscii = false;
  bool formatUseSpaces = true;
  int formatSpaces = 4;
  bool minKeepComments = false;
  bool formatKeepIndent = false;
  std::string targetEol = "\r\n";
};

struct JsonProcessResult {
  bool ok = false;
  std::string output;
  std::string error;
};

/**
 * @brief O(N) 流式格式化/压缩（SAX）或带深度守卫的排序（DOM）处理器。
 * 优先走标准 JSON 快路径（零 JSON5 预处理开销），失败后按需回退 JSON5 与 JSONL。
 */
JsonProcessResult ProcessJsonDocument(std::string_view rawUtf8,
                                      const JsonProcessOptions &opts);

constexpr uint32_t kInvalidNodeIndex = UINT32_MAX;

enum class JsonNodeKind : uint8_t {
  kNull = 0,
  kBool,
  kInt,
  kUint,
  kFloat,
  kString,
  kObject,
  kArray,
};

struct JsonTreeNode {
  JsonNodeKind kind = JsonNodeKind::kNull;
  bool isRoot = false;
  bool isArrayElement = false;
  uint32_t parent = kInvalidNodeIndex;
  uint32_t firstChild = kInvalidNodeIndex;
  uint32_t lastChild = kInvalidNodeIndex;
  uint32_t nextSibling = kInvalidNodeIndex;
  uint32_t childCount = 0;
  std::string key;        // 对象键名（允许 ""）或数组下标字符串
  std::string scalarText; // 字符串原文或数字/布尔/null 文本

  static constexpr uint32_t kInvalidSourceLine = UINT32_MAX;
  uint32_t srcLine = kInvalidSourceLine;
  uint32_t srcColStart = 0;
  uint32_t srcColEnd = 0;
  bool HasSourcePos() const noexcept { return srcLine != kInvalidSourceLine; }
};

/**
 * @brief 扁平只读 JSON 节点池：迭代式 SAX 构建、零逐节点堆分配、支持空键名 ""、
 *        迭代式子树序列化与零分配 ASCII 搜索。
 */
class JsonTreeArena {
public:
  void Clear() noexcept;

  bool Parse(std::string_view rawUtf8, bool allowJson5, std::string &outError,
             const std::atomic<uint64_t> *cancelGen = nullptr,
             uint64_t expectedGen = 0);

  bool IsValid() const noexcept { return valid_; }
  bool IsJsonLines() const noexcept { return is_json_lines_; }
  size_t NodeCount() const noexcept { return nodes_.size(); }

  const JsonTreeNode &Node(uint32_t idx) const { return nodes_[idx]; }

  std::string BuildJsonPointer(uint32_t nodeIdx) const;
  std::string DisplayKey(uint32_t nodeIdx) const;
  std::string FormatNodeLabelUtf8(uint32_t nodeIdx,
                                  size_t maxPreviewBytes = 256) const;
  std::string SerializeSubtree(uint32_t nodeIdx, int indentSpaces = 2,
                               bool ensureAscii = false) const;
  void SearchNodes(std::string_view queryUtf8,
                   std::vector<uint32_t> &outIndices) const;
  bool SearchNodes(std::string_view queryUtf8,
                   std::vector<uint32_t> &outIndices,
                   const std::atomic<uint64_t> *cancelGen,
                   uint64_t expectedGen) const;

private:
  std::vector<JsonTreeNode> nodes_;
  bool valid_ = false;
  bool is_json_lines_ = false;
};
