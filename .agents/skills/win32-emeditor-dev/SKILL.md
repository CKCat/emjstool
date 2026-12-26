---
name: win32-emeditor-dev
description: >-
  Provides zero-dependency Win32 RAII patterns, Unicode/x64 safety rules, CNG
  (bcrypt) resource hygiene, and EmEditor Plugin SDK lifecycle guidelines for
  emjstool. Use when writing, modifying, or debugging Win32 API calls, window
  or dialog procedures, CustomBar, GDI/Common Controls, or plugin.h/etlframe.h
  integration in src/.
---

# Win32 与 EmEditor 插件开发规范

本技能针对 `emjstool`（纯 Win32 + EmEditor Plugin SDK + 静态 CRT DLL，不引入 WIL/WRL/MFC 等外部重型框架）提供安全、现代、零额外依赖的开发与审查规范。

## 1. 零依赖轻量 RAII 铁律

- **不引入 WIL**：为保持 `CMakeLists.txt` 构建轻量且离线可用，统一使用项目内基于 `std::unique_ptr` 自定义删除器与极简作用域守卫的 RAII 包装（完整模板见 [win32-raii-patterns.md](./references/win32-raii-patterns.md)）。
- 必须 RAII 托管的原生资源：
  - 菜单句柄：`HMENU` → `DestroyMenu`（注意：**成功挂接进父菜单的子菜单所有权转移给父菜单**，仅对未挂接的子菜单或根弹出菜单调用 `DestroyMenu`）。
  - GDI 对象：`HBITMAP`、`HFONT`、`HBRUSH`、`HPEN` → `DeleteObject`（禁止删除 `GetStockObject` 返回的系统对象，以及仍选入 `HDC` 的对象）。
  - 窗口重绘锁：`ScopedRedraw`（构造发送 `WM_SETREDRAW(FALSE)`，析构恢复 `TRUE` 并 `InvalidateRect`）。
  - Windows CNG 句柄：`BCRYPT_HASH_HANDLE` → `BCryptDestroyHash`，`BCRYPT_ALG_HANDLE` → `BCryptCloseAlgorithmProvider`。
  - TreeView 节点附加数据：构造 `std::unique_ptr<JsonNodeData>`，仅在 `TreeView_InsertItem` 成功返回非空 `HTREEITEM` 后 `.release()`，并在 `TVN_DELETEITEMW` 回收。

## 2. Unicode 与字符串安全

- `CMakeLists.txt` 已全局定义 `UNICODE` 与 `_UNICODE`；所有 Win32 API **显式调用 `W` 后缀版本**（`CreateWindowExW`、`SendMessageW`、`DefWindowProcW`、`LoadBitmapW`、`GetWindowTextW`、`SetWindowTextW`）。
- **严禁将 UTF-8 字节串直接传给 ANSI API**；编码边界统一复用 `src/string_utils.h` 中的 `utf8_to_utf16` / `utf16_to_utf8`（内含 `INT_MAX` 长度守卫与返回值检查）。
- 读取不确定长度的控件/编辑器文本时，优先先查询长度（`GetWindowTextLengthW` / `Editor_GetSelTextW(hwnd, 0, nullptr)`）再按需分配 `std::wstring`，避免固定栈数组（如 `wchar_t buffer[1024]`）静默截断。
- 对 `Editor_GetSelTextW` 返回的 `nRequired`：它是包含末尾 `\0` 的字符数；仅在 `nRequired > 1` 时分配 `std::wstring(nRequired, L'\0')`，写入后按实际内容 `resize(nRequired - 1)`。

## 3. 64 位兼容与回调安全

- **统一指针宽度 API**：直接调用 `SetWindowLongPtrW` / `GetWindowLongPtrW`（搭配 `GWLP_USERDATA`），移除冗余的 `#ifdef _WIN64` 分支。
- **严禁异常跨越 OS 回调**：`CustomBarProc`、`OptionsDlgProc` 及任何 DLL 导出/宿主回调入口必须使用 `try { ... } catch (...)` 兜底，避免未捕获 C++ 异常导致 EmEditor 宿主直接崩溃。
- **错误检查**：关键 Win32 调用失败后第一时间保存 `DWORD err = GetLastError();`（以免被后续 API 覆盖），并给出可操作的中文/英文状态栏提示。
- **DLL 加载期约束**：禁止在 `DllMain` 中执行文件 I/O、注册表复杂操作、网络访问、创建窗口或获取跨线程锁（Loader Lock 死锁风险）。

## 4. EmEditor 插件 SDK 生命周期契约

常用常量、结构体与精确行号见 [emeditor-sdk-cheatsheet.md](./references/emeditor-sdk-cheatsheet.md)。

1. **Custom Bar 关闭与悬空句柄防护（必查）**：
   - 用户可能直接点击 Custom Bar 标题栏右上角的 `X` 按钮关闭侧边栏，而非再次点击菜单项。
   - 必须在 `MyCFrame::OnEvents` 中监听 `EVENT_CUSTOM_BAR_CLOSED`（并按 `CUSTOM_BAR_CLOSE_INFO::nID == m_nBarID` 核对），统一清空 `m_hCustomBar`、`m_hTreeView`、`m_hSearchBox`、`m_nBarID` 等全部句柄状态。
   - 当 `ToggleTreeView` 主动关闭时，也复用同一清理函数，避免漏置空 `m_hSearchBox` 等子控件句柄。
2. **键盘消息拦截（`PreTranslateMessage`）**：
   - 仅当 `GetFocus()` 等于插件自身交互控件（如搜索框、TreeView）且属于特定导航键（`VK_RETURN`、`VK_ESCAPE`、未来 `F3`/`Shift+F3`）时消费消息并返回 `TRUE`。
   - **禁止劫持 EmEditor 全局快捷键**（如 `Ctrl+S`、`Ctrl+Z`、`Alt+F4` 等）。
3. **无损读取编辑器文本**：
   - 使用全选读取方案时必须记录并还原用户原有选区与锚点，并用重入守卫（`m_bUpdating`）避免事件递归。
   - 执行正文替换（`Editor_InsertW`）前先确认目标算法执行成功；失败时**禁止覆盖用户选区/正文**，改为写入 `Editor_SetStatusW`。
4. **配置持久化**：
   - 选项（`EmJsonOptions`）不应仅保存在进程内存变量中；新增持久化逻辑时优先使用 EmEditor 提供的设置接口或 `%APPDATA%` 下的 UTF-8 配置文件，并在读取时做值域钳制（如缩进空格数限制在 `1..16` 或 `0..32`）。

## 5. CMake / MSVC 与系统库约定

- 依赖库统一在 `CMakeLists.txt` 的 `target_link_libraries(jstool PRIVATE ...)` 中声明：当前已链接 `shlwapi`, `kernel32`, `user32`, `gdi32`, `uxtheme`, `comctl32`, `bcrypt`, `imm32` 等。
- 若后续调用 `DwmSetWindowAttribute` 实现暗黑标题栏或边框融合，需在 `CMakeLists.txt` 中显式追加 `dwmapi`。
- `jstool` 保持静态 CRT（`/MT`/`/MTd`）以减少部署依赖；GTest 保持 `gtest_force_shared_crt ON`。
- 如需支持旧版 Windows，对 Windows 10 1607+ 才引入的 API（如 `GetDpiForWindow`、`SystemParametersInfoForDpi`）采用 `GetModuleHandleW(L"user32.dll")` + `GetProcAddress` 动态探测并回退至 `DEFAULT_DPI`（`96`）。

## 6. 验证清单

- 编译 Release/Debug DLL 无新警告（特别关注 `C4819` 编码、`C4244`/`C4267` 窄化、`C4312` 句柄强转）。
- 全部 GTest 用例通过：

```powershell
$global:LASTEXITCODE = $null
cmake --build build --config Release && ctest --test-dir build -C Release --output-on-failure
```

- 在 EmEditor 中实测（手动/未自动化时标注「未验证」）：打开/点击 `X` 关闭/重开 TreeView、切换视图标签页、浅色与 Very Dark 主题切换、不同 DPI 屏幕拖动。
