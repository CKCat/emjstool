# 暗黑模式融合与 JSON TreeView 交互设计指南

## 1. EmEditor 暗黑模式（Very Dark / Light）完整消息流

EmEditor v20.5+ 内置主题转发机制，无需引入未公开的 `uxtheme.dll` 私有序号即可安全对接宿主主题（常量行号见 [emeditor-sdk-cheatsheet.md](../../win32-emeditor-dev/references/emeditor-sdk-cheatsheet.md)）：

```cpp
// 判定宿主是否处于 Very Dark 模式（必须排除 NOT_SUPPORTED == 2）
bool IsHostVeryDark(HWND hwnd_view) noexcept {
  if (hwnd_view == nullptr || !::IsWindow(hwnd_view)) {
    return false;
  }
  return Editor_Info(hwnd_view, EI_IS_VERY_DARK, 0) == TRUE;
}
```

### 1.1 Custom Bar 容器与子控件主题同步

```cpp
void ApplyTreeViewTheme(HWND hwnd_view, HWND hwnd_container,
                        HWND hwnd_tree, HWND hwnd_search,
                        HWND hwnd_refresh_btn) noexcept {
  const bool dark = IsHostVeryDark(hwnd_view);
  const COLORREF bg = static_cast<COLORREF>(
      Editor_Info(hwnd_view, EI_GET_BAR_BACK_COLOR, 0));
  const COLORREF fg = static_cast<COLORREF>(
      Editor_Info(hwnd_view, EI_GET_BAR_TEXT_COLOR, 0));

  if (hwnd_tree != nullptr) {
    ::SetWindowTheme(hwnd_tree, dark ? L"DarkMode_Explorer" : L"Explorer",
                     nullptr);
    TreeView_SetBkColor(hwnd_tree, bg);
    TreeView_SetTextColor(hwnd_tree, fg);
  }
  if (hwnd_search != nullptr) {
    ::SetWindowTheme(hwnd_search, dark ? L"DarkMode_CFD" : L"Explorer",
                     nullptr);
  }
  if (hwnd_refresh_btn != nullptr) {
    ::SetWindowTheme(hwnd_refresh_btn, dark ? L"DarkMode_Explorer" : L"Explorer",
                     nullptr);
  }

  ::InvalidateRect(hwnd_container, nullptr, TRUE);
}
```

> **说明**：
> - `WM_THEMECHANGED` 与 EmEditor 主题切换发生时重新调用 `ApplyTreeViewTheme`，无需重启插件或重开侧边栏。
> - `WM_ERASEBKGND` 与 `WM_CTLCOLOR*` 中应使用宿主返回的 `EI_GET_BAR_BACK_COLOR` 画刷（或 `EI_WM_CTLCOLOR`），**不再硬编码 `COLOR_BTNFACE + 1`**。
> - 对比度底线：如果 `EI_GET_BAR_BACK_COLOR` / `EI_GET_BAR_TEXT_COLOR` 返回 `DEFAULT_COLOR` 或无效值，回退到 `::GetSysColor(COLOR_WINDOW)` / `::GetSysColor(COLOR_WINDOWTEXT)` 以自动兼容 Windows 高对比度模式。

### 1.2 动态 `Segoe UI` 系统字体（随 DPI 缩放）

```cpp
win32_raii::UniqueHFont CreateUiFontForDpi(UINT dpi) noexcept {
  NONCLIENTMETRICSW ncm{};
  ncm.cbSize = sizeof(ncm);

  using SpiForDpiFn = BOOL(WINAPI*)(UINT, UINT, PVOID, UINT, UINT);
  static const auto spi_for_dpi = []() noexcept -> SpiForDpiFn {
    HMODULE user32 = ::GetModuleHandleW(L"user32.dll");
    return user32 ? reinterpret_cast<SpiForDpiFn>(
                        ::GetProcAddress(user32, "SystemParametersInfoForDpi"))
                  : nullptr;
  }();

  const bool ok = spi_for_dpi
                      ? spi_for_dpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm,
                                    0, dpi)
                      : ::SystemParametersInfoW(SPI_GETNONCLIENTMETRICS,
                                                sizeof(ncm), &ncm, 0);
  if (!ok) {
    return nullptr;
  }
  return win32_raii::UniqueHFont(::CreateFontIndirectW(&ncm.lfMessageFont));
}
```

## 2. JSON TreeView 侧边栏布局与交互升级蓝图

### 2.1 DPI 自适应顶部工具栏排版

针对当前 `jstool.cpp` 中硬编码 `75px` / `24px` / `20px` 且在窄栏时 `rc.right - 75` 可能为负的问题：

- 统一定义 96 DPI 基准常量并通过 `ScaleForDpi(px, dpi)` 缩放：
  - 外边距 `kPadding = 4`
  - 工具栏行高 `kToolbarHeight = 24`
  - 控件水平间距 `kGap = 4`
  - `Refresh` 按钮宽 `kRefreshBtnWidth = 64`
  - （可选增强）`Prev`/`Next` 搜索按钮各 `24 × 24`
  - TreeView 节点缩进 `kTreeIndent = 18`（96 DPI 下 `18px`，150% DPI 下自动 `27px`）
- 宽度计算必须钳制下界：`int search_width = std::max(0, total_width - fixed_controls_width);`
- 去除重复边框：搜索框已带 `WS_EX_CLIENTEDGE` 时，**移除 `WS_BORDER`**，避免双层厚边框视觉噪音。

### 2.2 搜索框与匹配导航体验

1. **提示语（Cue Banner）**：
   ```cpp
   SendMessageW(hwnd_search, EM_SETCUEBANNER, TRUE,
                reinterpret_cast<LPARAM>(L"Search key or value..."));
   ```
   （`wParam = TRUE` 表示即使获得焦点也保留提示语直到输入首个字符。）
2. **多结果循环跳转**（激活既有成员 `m_searchResults` 与 `m_searchIndex`）：
   - 按 `Enter` 或点击 `Next`：定位下一条匹配并更新状态提示 `Match i / N`。
   - 按 `Shift+Enter` 或点击 `Prev`：定位上一条匹配。
   - 查询串变更时重新计算（大文档建议加 `150ms`–`250ms` 防抖或仅在回车时搜索，避免每次击键冻结 UI 线程）。
   - 无匹配时给出中性文字提示（如 `No matches`），避免静默无反应。

### 2.3 键盘快捷键矩阵

| 按键 | 焦点位置 | 预期行为 |
| :--- | :--- | :--- |
| `Enter` | 搜索框 | 执行搜索 / 跳转到下一个匹配项 |
| `Shift+Enter` | 搜索框 | 跳转到上一个匹配项 |
| `Esc` | 搜索框 / TreeView | 焦点返回编辑器主视图 `m_hWndLastView` |
| `Tab` | 任意侧边栏控件 | 在 搜索框 → Refresh → TreeView 间循环切换 |
| `←` / `→` / `↑` / `↓` | TreeView | 原生折叠/展开与上下节点选择 |
| `Enter` / 双击 | TreeView | 跳转到源码对应位置并垂直居中（`POS_SCROLL_CENTER`） |

## 3. 错误状态与菜单信息架构优化建议

### 3.1 错误态呈现（含可恢复建议）

- **JSON 解析错误**：
  - 在 TreeView 根节点清晰展示 `Parse error (Line X, Col Y): <brief reason>`（不只依赖红色文字），同时将编辑器光标跳转到出错行列，提示用户在修复后点击 `Refresh`。
  - 在 `ProcessJson` 中绝不覆盖编辑器正文；状态栏给出简短原因与定位信息。
- **空文档态**：显示 `(Empty document — open or paste JSON, then click Refresh)`，给出明确下一步指引。

### 3.2 弹出菜单信息架构建议

审视当前 `OnCommand` 菜单结构：
- `JSFormat` / `JSSort` / `JSMin` / `JSON TreeView`：建议后续为高频项补齐 `&` 助记符（如 `JS&Format`、`JS&Sort`、`JS&Min`、`JSON &TreeView`、`&Options...`）。
- 模态对话框入口 `Options` 按 Windows 桌面规范建议追加省略号 `"&Options..."`（表明点击后会打开后续对话框）。
- `Timestamp / Date` 当前挂在 `Mime Tools` 子菜单下，从用户心智模型来看更适合独立成顶层项或归入 `Tools` / `Convert` 子菜单。
