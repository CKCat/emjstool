# emjstool 代码规范与重构热点清单

以下内容基于当前仓库源码核对，供在修改对应文件时**按需渐进治理**（遵守最小改动原则，不要在无关任务中顺手大改）。

## 1. 标杆范例（推荐沿用）

- **`src/time_utils.cpp`**：
  - 使用匿名命名空间隔离内部辅助函数。
  - 常量遵循 Google `kPascalCase`（`kUnixEpochFileTimeTicks`、`kTicksPerSecond`）。
  - 前置 `#define WIN32_LEAN_AND_MEAN`。
  - 对 `<cctype>` 正确执行 `static_cast<unsigned char>(c)`。
  - 使用结构化返回值 `ConvertResult{ok, value, error}` 避免异常和错误文本覆盖编辑器正文。
  - 引入 `<charconv>` 做零分配、无区域设置污染的数字解析。
- **`src/string_utils.h`**：
  - 已包含 `INT_MAX` 溢出守卫与 `WideCharToMultiByte` / `MultiByteToWideChar` 返回值检查。
  - **可增强点**：新增 `std::string_view` / `std::wstring_view` 重载，减少调用点构造临时 `std::string`/`std::wstring` 的开销。

## 2. 热点 A：`src/jstool.cpp`（最高优先级）

| 位置与现状 | 风险 / 违反项 | 推荐 Google C++ / 现代 C++ 改法 |
| :--- | :--- | :--- |
| `JsonNodeData *pData = new JsonNodeData{...};`（`InsertJsonNode`）与 `TVN_DELETEITEMW` 中 `delete pData;` | 裸 `new`/`delete`；若 `TreeView_InsertItem` 失败即发生内存泄漏 | 使用 `std::unique_ptr<JsonNodeData>` 构造，仅在 `TreeView_InsertItem` 返回非空 `HTREEITEM` 后 `.release()` 移交所有权（或由容器 `std::vector<std::unique_ptr<JsonNodeData>>` 统一托管） |
| `OnCommand` 中 13 个手动 `LoadBitmapW` 与 13 个 `DeleteObject` | 重复样板代码；提前返回或异常时易泄漏 GDI 句柄 | 封装 `UniqueGdiObject<HBITMAP>`（见 `win32-raii-patterns.md`）并配合静态映射表循环加载 |
| `wchar_t buffer[1024];`（`DoSearchJson`、`InsertJsonNode`） | 长键名或长字符串值会被静默截断，导致搜索漏匹配与展示残缺 | 改用 `std::wstring` 拼接；仅对超长展示文本在 UI 层做**可感知省略号截断**并保留完整值（Tooltip/定位） |
| `ProcessJson` 约 150 行混合选区读取、BOM 剥离、顶部注释提取、JSON5 转换、解析、缩进清理、EOL 归一化、回写 | 难以单元测试、圈复杂度高 | 将纯文本变换逻辑拆入独立可测函数（如 `TransformJsonText(utf8_text, mode, options)`），UI 层只负责读/写编辑器与状态栏 |
| `DoSearchJson` 使用 `const std::string&` + `sprintf_s(idx, "%zu", i)` | 频繁堆分配且 C 函数格式化冗长 | 改用 `std::to_string(i)` 与 `std::string_view`；用 `m_searchResults` 完整收集匹配项而非命中第一项即返回 |
| `JumpToPath` 中 `*(p - 1) != L'\\'` 与 `std::stoi(comp)` | 未处理连续反斜杠转义（如 `"foo\\"`）；非法索引可能抛 `std::invalid_argument` / `std::out_of_range` | 跟踪连续反斜杠奇偶性或改为基于字节/字符偏移的结构化 JSON 定位器；索引解析改用 `std::from_chars` 并检查越界 |
| `NULL`、C 风格强转 `(unsigned char)utf8Text[0]`、`(JsonNodeData *)tvi.lParam` | 违反类型安全与 Google 规范 | 统一替换为 `nullptr`、`static_cast<unsigned char>(...)`、`reinterpret_cast<JsonNodeData*>(...)` |
| `eolFixed.reserve(resultUtf8.size() * 1.05)` | 隐式 `double`→`size_t` 精度转换警告 | 改为整数运算 `resultUtf8.size() + resultUtf8.size() / 20` |
| `#ifdef _WIN64 SetWindowLongPtrW ... #else SetWindowLongW` | 冗余条件编译 | 直接使用 `SetWindowLongPtrW` / `GetWindowLongPtrW`（32/64 位 Windows 均原生支持） |
| `CustomBarProc` / `OptionsDlgProc` 无异常边界保护 | 任何 `nlohmann::json` 或 `std::bad_alloc` 抛出会穿透 Win32 回调导致 EmEditor 崩溃 | 回调入口包裹 `try { ... } catch (const std::exception&)` 并输出错误到状态栏 |
| `OptionsDlgProc` 对 `IDM_*` 的链式 `if/else` | 菜单项多时易遗漏 | 考虑使用 `switch` 分发 |
| `InsertJsonNode` 使用 `m_jsonDoc = json::parse(...)` | `nlohmann::json` 无序解析会按字典序重排对象键，与 `JSFormat` 的 `ordered_json` 行为不一致 | 若需 TreeView 键顺序与源码一致，统一改用 `nlohmann::ordered_json` |

## 3. 热点 B：`src/json_utils.cpp`

- 已完成 `out.reserve(input.size() + input.size() / 5)`、`static_cast<unsigned char>` 与匿名命名空间封装。
- **待改进**：
  - `enum State { NORMAL, DOUBLE_STR, ... };` 改为 `enum class State { kNormal, kDoubleString, kSingleString, kLineComment, kBlockComment };`。
  - 若未来继续扩展 JSON5 特性（如 `Infinity`、`NaN`、Unicode 转义键名），先在 `tests/json_robustness_test.cpp` 补充 RED 用例。

## 4. 热点 C：`src/hash_utils.cpp`

- **待改进**：
  - `static constexpr char HEX_LOWER[]` 按 Google 命名改为 `kHexLower`。
  - 缓存 `BCRYPT_ALG_HANDLE` 的静态 `std::unordered_map` 析构时未调用 `BCryptCloseAlgorithmProvider`；应封装带析构函数的 RAII 包装类（如 `struct AlgHandleDeleter`），并在 `DLL_PROCESS_DETACH` 或析构顺序安全前提下正确释放（避免在 loader lock 下复杂操作，优先使用轻量固定表或 `BCryptAlgorithmCache` 析构清理，注意 Windows CNG 伪句柄在现代系统亦可用 `BCRYPT_MD5_ALG_HANDLE` 等预定义常量评估替代）。
  - `BCRYPT_HASH_HANDLE` 改用 `std::unique_ptr` 自定义 deleter 或 `ScopeExit`，消除嵌套 `if` 缩进并杜绝提前返回泄漏。
  - 注意 `hash_utils.h` 末尾 `#pragma comment(lib, "bcrypt.lib")` 可收敛至 `CMakeLists.txt`（目前 `CMakeLists.txt` 已显式链接 `bcrypt`）。

## 5. 热点 D：`src/jstool.h`

- `#define WIN32_LEAN_AND_MEAN` 前应加 `#ifndef WIN32_LEAN_AND_MEAN` 防重复定义警告，并补齐 `#ifndef NOMINMAX` / `#define NOMINMAX`。
- 头文件内使用了 `std::wstring`、`std::vector`、`std::string`，但未显式 `#include <string>` 与 `#include <vector>`（违反 IWYU，当前仅靠传递包含生效）。
- `PreTranslateMessage` 实现较长且内含业务分发，适合移至 `src/jstool.cpp`，保持头文件清爽。
- `m_hSearchBox` 在 `ToggleTreeView` 关闭面板分支中未被置空（悬空隐患），`m_hCustomBar` / `m_hTreeView` / `m_hSearchBox` / `m_nBarID` 应统一通过辅助方法 `ResetCustomBarState()` 归零。
