# Google C++ Style Guide 速查（emjstool C++17 适配版）

参考上游：[Google C++ Style Guide](https://google.github.io/styleguide/cppguide.html)。上游近年目标已推进至 C++20，本表已按 `emjstool` 当前的 **C++17 + MSVC + Win32** 约束完成裁剪。

## 1. 规则适配总览

| 维度 | Google 上游准则 | emjstool 项目落地规则 |
| :--- | :--- | :--- |
| 标准版本 | C++20（禁用非标扩展） | **C++17**（`CMAKE_CXX_EXTENSIONS OFF`），禁用 C++20/23 特性 |
| 行宽与缩进 | 80 列、2 空格缩进 | 增量代码遵循 **2 空格缩进**，合理控制在 80–100 列；不批量重排无关文件 |
| 头文件保护 | 路径宏 Guard | 统一使用 `#pragma once`（与全仓既有头文件一致） |
| Include 原则 | IWYU，按层级排序 | 同名头 → C 标准头 → C++ 标准头 → 第三方 → Win32/SDK → 项目内头 |
| 异常 | 禁用 C++ 异常 | 纯算法层禁抛异常，返回 `ConvertResult` / `std::optional`；`nlohmann::json` 边界显式收敛；Win32 回调强制 `catch (...)` |
| RTTI | 禁用 `dynamic_cast` / `typeid` | 不使用 RTTI |
| 智能指针 | `std::unique_ptr` 为主 | 堆对象与 Win32/CNG 句柄均使用 `std::unique_ptr` + 自定义 deleter 或轻量 RAII |
| 字符串参数 | `std::string_view` | 纯算法优先 `std::string_view`；需 null-terminated C API 时使用 `const std::wstring&` |
| 类型转换 | 禁用 C 风格强转 | 仅使用 `static_cast` / `reinterpret_cast` / `const_cast` |
| 空指针 | `nullptr` | 新代码禁用 `NULL` / `0` |
| 整数宽度 | `<cstdint>` 固定宽度类型 | 协议/编码/哈希/偏移使用 `uint8_t` / `uint32_t` / `uint64_t` / `size_t` |
| 宏 | 极度克制，优先 `constexpr` | 除 Win32/资源 ID 与头文件开关（`WIN32_LEAN_AND_MEAN`、`NOMINMAX`）外，禁用业务宏 |

## 2. Include 排序示例

```cpp
// src/example_tool.cpp
#include "example_tool.h"  // 1. 对应头文件（验证自包含）

#include <cctype>          // 2. C 标准库
#include <cstdint>

#include <algorithm>       // 3. C++ 标准库
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>  // 4. 第三方库

#ifndef WIN32_LEAN_AND_MEAN   // 5. Win32 与宿主 SDK
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "string_utils.h"  // 6. 项目内头文件
```

> **提示**：在包含 `<windows.h>` 前定义 `NOMINMAX`，可防止 `min`/`max` 宏破坏 `std::min` / `std::max` 和 `std::numeric_limits<T>::max()`。

## 3. 命名映射表

| 实体 | Google 风格示例 | emjstool 兼容说明 |
| :--- | :--- | :--- |
| 文件名 | `json_utils.h`, `win32_raii.h` | 全小写 + 下划线（现有 `mimetools.*` 保持不变） |
| 类 / 结构体 / 别名 | `JsonNodeData`, `ConvertResult` | 强制 `PascalCase` |
| 枚举类及枚举值 | `enum class EolMode { kAuto, kWindows, kUnix };` | 禁止裸 `enum` 污染作用域 |
| 普通函数 / 成员函数 | `EscapeJsonPointer()`, `SkipWsAndComments()` | 既有 `MimeTools::base64_encode`、`utf16_to_utf8` 等公共接口保持兼容 |
| 局部变量 / 参数 | `bom_offset`, `target_eol`, `node_path` | 新增代码用 `snake_case` |
| 类非静态成员 | `hwnd_tree_view_`, `search_results_` | 既有 `MyCFrame::m_*` 在未重命名整类前维持局部一致，新增类统一末尾 `_` |
| 常量 | `kDefaultIndentSpaces`, `kHexLower` | `constexpr` / `const` 静态与命名空间常量 |
| 命名空间 | `emjstool::json_locator` | 既有 `MimeTools`、`HashTools`、`TimeTools` 保持兼容 |

## 4. 头文件自包含与依赖控制

- 每个 `.h` 文件单独作为第一个 `#include` 编入空 `.cpp` 时必须可独立编译。
- 避免在 `.h` 文件顶层使用 `using namespace ...;`。
- 避免在 `.h` 中放置 `#pragma comment(lib, ...)`；库链接统一收敛在 `CMakeLists.txt` 的 `target_link_libraries(...)`（已有遗留声明逐步迁移）。
- 内部实现辅助函数放在 `.cpp` 的匿名 `namespace { ... }` 中，替代旧式 `static` 函数声明。

## 5. 注释规范

- 公共头文件接口使用简洁的 Doxygen `/** ... */` 或 `///` 说明**契约、输入编码（UTF-8 / UTF-16）、边界条件、失败语义**。
- 实现代码使用 `//` 解释**为什么这样做**（例如 Win32 API  quirk、RFC 依据、溢出守卫），不复述“做什么”。
- 禁用大段注释掉的死代码；历史版本依赖 Git 追溯。
- 待办统一写 `// TODO(area): 具体动作与条件`。

## 6. GoogleTest 单元测试规范（`tests/`）

- 命名格式：`TEST(ModuleNameTest, ExpectedBehaviorWhenCondition)`，例如：
  - `TEST(JsonUtilsTest, StripsTrailingCommaBeforeClosingBrace)`
  - `TEST(TimeToolsTest, ReturnsErrorForNonNumericInput)`
- 每个新功能或 Bug 修复至少覆盖三类用例：
  1. **正常路径**（典型合法输入、RFC/官方测试向量）。
  2. **边界路径**（空串、单字符、Unicode/Emoji、负时间戳、大整数/溢出阈值、嵌套深度极限）。
  3. **异常路径**（非法 UTF-8、畸形输入、未闭合引号/注释、超长字段）。
- 断言选型：
  - `EXPECT_*` 用于无依赖的多项属性检查；`ASSERT_*` 用于前置条件（失败后继续执行会解引用空指针或越界）。
  - 字符串比较优先 `EXPECT_EQ(actual, expected)`，避免无意义的 `EXPECT_STREQ`。
- 测试不得依赖真实剪贴板、窗口焦点或外部网络。
