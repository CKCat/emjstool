---
name: cpp-google-style
description: >-
  Enforces Google C++ Style Guide conventions adapted for emjstool's C++17,
  MSVC, Win32, and EmEditor plugin codebase. Use when writing, refactoring,
  or reviewing C++ source/header files in src/ or GoogleTest unit tests in
  tests/.
---

# C++ 与 Google 规范指南（emjstool 适配版）

本技能将 [Google C++ Style Guide](https://google.github.io/styleguide/cppguide.html) 适配到 `emjstool` 当前的真实工程约束（C++17、MSVC `/utf-8`、`jstool.dll` 静态 CRT、EmEditor Plugin SDK 与 GoogleTest v1.15.2）。

## 1. 触发范围与工程基线

- **适用目录**：`src/` 与 `tests/` 下的 `.h`、`.hpp`、`.cpp` 文件（排除第三方头文件 `src/nlohmann/json.hpp`、`src/include/plugin.h`、`src/include/etlframe.h` 与 C 文件 `src/tinflate.c`）。
- **语言与编译器基线**（以 `CMakeLists.txt` 为准）：
  - `CMAKE_CXX_STANDARD 17`、`CMAKE_CXX_STANDARD_REQUIRED ON`、`CMAKE_CXX_EXTENSIONS OFF`；不要引入 C++20/23 独占语法（如 `concepts`、`std::span`、`std::format`）。
  - MSVC 启用 `/utf-8`，源码文件一律保存为 **UTF-8 无 BOM**。
  - `jstool` DLL 使用静态 CRT（`MultiThreaded$<$<CONFIG:Debug>:Debug>`）；测试目标依赖 `gtest_force_shared_crt ON`。

## 2. 架构分层铁律

1. **核心算法与 UI 解耦**：纯数据转换逻辑（`json_utils`, `jsonl_utils`, `hash_utils`, `time_utils`, 以及 `mimetools` 中的纯算法函数）禁止直接调用 `Editor_*` 或 Win32 GUI API，确保能被 `tests/*_test.cpp` 独立编译链接。
2. **薄插件胶水层**：`src/jstool.cpp` 与 `MimeTools` 的 `HWND` 交互包装只负责读取编辑器文本、调用核心逻辑、回写文本与状态栏提示。
3. **跨边界契约**：禁止在纯算法模块中引入 `resource.h` 或 EmEditor 命令 ID；如需复用命令路由（例如 `ProcessJsonLines`），优先改为显式 `enum class`。

## 3. Google C++ 核心规范（项目适配）

### 3.1 头文件与 Include 顺序

- 每个头文件必须**自包含**，使用 `#pragma once`，遵守 **IWYU（Include What You Use）**。
- 推荐排序（组间空一行）：
  1. 当前 `.cpp` 对应的头文件（如 `"json_utils.h"`）。
  2. C 系统/标准头（`<cctype>`, `<cstdint>`, `<climits>`）。
  3. C++ 标准库头（`<algorithm>`, `<string>`, `<string_view>`, `<vector>`）。
  4. 第三方库头（`<nlohmann/json.hpp>`, `<gtest/gtest.h>`）。
  5. 平台/Win32 与 SDK 头（前置 `#ifndef WIN32_LEAN_AND_MEAN` / `#define WIN32_LEAN_AND_MEAN`、`#ifndef NOMINMAX` / `#define NOMINMAX`，再包含 `<windows.h>`、`<commctrl.h>`、`<uxtheme.h>`、`"plugin.h"`）。
  6. 项目内其他头文件（`"string_utils.h"`, `"time_utils.h"`）。
- 完整规则与示例见 [google-cpp-rules.md](./references/google-cpp-rules.md)。

### 3.2 命名规范与遗留兼容边界

- **新增代码强制遵循 Google 命名**：
  - 类型（`class` / `struct` / `enum class` / 别名）：`PascalCase`（如 `JsonNodeData`、`ConvertResult`）。
  - 函数与方法：`PascalCase`（如 `EscapeJsonPointer`、`SkipWsAndComments`）。
  - 局部变量与函数参数：`snake_case`（如 `bom_offset`、`target_eol`）。
  - 类私有/受保护非静态数据成员：`snake_case_` 末尾下划线（如 `bar_id_`、`search_results_`）。
  - 编译期/全局常量与枚举值：`kPascalCase`（如 `kHexLower`、`kDefaultIndentSpaces`、`kUnixEpochFileTimeTicks`）。
  - 命名空间：`snake_case`（新模块优先使用小写命名空间，或延续所属模块的既定命名空间）。
- **兼容豁免边界（不擅自重命名破坏外部接口）**：
  - `CETLFrame` 覆写方法与 Win32 回调签名（`OnCommand`、`OnEvents`、`PreTranslateMessage`、`CustomBarProc`）。
  - 已有公共 API 与测试调用点（如 `MimeTools::base64_encode`、`utf16_to_utf8`、`HashTools::sha256`、`TimeTools::TimestampToDate`），除非用户明确要求破坏性重构。

### 3.3 类型安全、所有权与现代 C++17

- 统一使用 `nullptr`，禁止新增 `NULL` 或 `0` 作为空指针。
- 使用 `static_cast` / `reinterpret_cast` / `const_cast`，禁止 C 风格强制转换（如 `(unsigned char)x`、`(JsonNodeData*)lParam`）。
- 向 `<cctype>` / `<cwctype>` 函数（`std::isspace`、`std::isdigit`、`std::isalpha`）传参时必须先 `static_cast<unsigned char>(c)`，避免负 `char` 触发 UB。
- 只读字符串参数优先使用 `std::string_view` / `std::wstring_view`（需 C 风格 `\0` 结尾传给 Win32 API 时除外）。
- 作用域枚举使用 `enum class` 替代裸 `enum`。
- **所有权显式化**：独占所有权使用 `std::unique_ptr`（含自定义 deleter），非拥有借用使用裸指针 `T*` 或引用 `T&`；禁止无包装的裸 `new` / `delete`。
- 明确不可抛异常的纯函数标注 `noexcept`；无隐式转换意图时单参构造函数标注 `explicit`。

### 3.4 错误处理边界（适配 Google 禁异常原则）

- **纯算法/业务层**：遵循项目标杆 `TimeTools::ConvertResult{ok, value, error}` 模式，优先使用返回值、`std::optional<T>` 或结构化结果表达失败，不向调用方泄漏异常。
- **`nlohmann::json` 边界**：优先使用 `parse(..., /*cb=*/nullptr, /*allow_exceptions=*/false, /*ignore_comments=*/true)` 并检查 `is_discarded()`；无法避免异常的路径（如 `json_pointer` / `dump`）必须在最小局部 `try/catch` 内收敛并转换为用户可理解的错误状态。
- **OS / DLL 硬红线**：严禁任何 C++ 异常跨越 Win32 `CALLBACK` / `WndProc` / `DlgProc` / `CustomBarProc` 或 DLL 导出边界。

## 4. 审查与改造路线

- 编写或审查代码时，先对照 [project-refactoring-hotspots.md](./references/project-refactoring-hotspots.md) 检查当前模块的已知热点（例如 `src/jstool.cpp` 的 `JsonNodeData` 裸 `new`/`delete`、位图资源管理、`wchar_t buffer[1024]` 截断风险）。
- 遵守最小改动原则：只修改当前任务涉及的文件，不顺手全量格式化无关源码。

## 5. 验证命令

修改任意 `src/` 或 `tests/` 后，在仓库根目录执行构建与测试（PowerShell 7+）：

```powershell
$global:LASTEXITCODE = $null
cmake --build build --config Release
if ($LASTEXITCODE -ne 0) { throw "Build failed" }

$global:LASTEXITCODE = $null
ctest --test-dir build -C Release --output-on-failure
if ($LASTEXITCODE -ne 0) { throw "Tests failed" }
```

- 确认所有测试套件（`MimeToolsTest`、`HTMLToolsTest`、`JSONRobustnessTest`、`JSONLRobustnessTest`、`HashToolsTest`、`TimeToolsTest`）全部通过且退出码为 `0`。
