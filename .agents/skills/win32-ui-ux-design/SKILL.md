---
name: win32-ui-ux-design
description: >-
  Guides native Win32 desktop UI/UX design and evidence-based interface review
  for emjstool, covering IDD_OPTIONS dialog layout, JSON TreeView CustomBar,
  popup menus, icons, EmEditor dark mode, Per-Monitor V2 DPI scaling, keyboard
  accessibility, and status-bar feedback. Use when designing, modifying, or
  reviewing UI resources, layouts, colors, fonts, or user interactions.
---

# Win32 桌面 UI/UX 设计与审查规范（emjstool）

面向高频开发者的原生 Windows 插件界面准则：结合 **Microsoft Learn Win32 Desktop Guidelines**、**Fluent Design** 原则与**证据驱动 UI 审查**方法论，围绕 `emjstool` 的实际界面表面（`IDD_OPTIONS` 对话框、`JSON TreeView` 侧边栏、弹出菜单、状态栏反馈与图标位图）制定。

## 1. 设计哲学

- **低摩擦、键盘优先**：核心操作与搜索可在键盘上闭环完成，焦点不会困在侧边栏。
- **与 EmEditor 宿主无缝融合**：尊重宿主浅色 / Dark / Very Dark 主题、DPI 与高对比度设置，不自行造一套格格不入的“皮肤”。
- **锐利清晰、零闪烁**：Per-Monitor DPI 自适应缩放，`Segoe UI` 系统字体，批量更新加 `WM_SETREDRAW` 锁。
- **安全可恢复**：任何解析失败、越界输入或大文件限制均在状态栏/提示节点清晰告知原因和恢复方式，**绝不静默覆盖用户正文**。

## 2. 优先级 1→6 设计与审查矩阵

| 优先级 | 维度 | 核心要求（必做） | 反模式（禁止） |
| :--- | :--- | :--- | :--- |
| 1 (CRITICAL) | **无障碍与键盘导航** | 所有交互控件具备 `WS_TABSTOP` 与从左上到右下的自然 Tab 顺序；菜单项与对话框标签提供 `&` 助记符（如 `&OK`、`&Windows (CRLF)`）；`Enter` 提交、`Esc` 取消/回归编辑器焦点；高对比度模式使用系统语义色 | 依赖鼠标点击唯一路径；硬编码 RGB 导致高对比度失效；仅靠颜色传达错误/状态 |
| 2 (HIGH) | **暗黑模式与宿主融合** | 对接 EmEditor `EI_IS_VERY_DARK`（区分 `NOT_SUPPORTED=2`）、`EI_WM_INITDIALOG`、`EI_WM_CTLCOLOR`、`EI_WM_THEMECHANGED`、`EI_GET_BAR_TEXT_COLOR` / `EI_GET_BAR_BACK_COLOR`；TreeView 在暗黑模式切换 `L"DarkMode_Explorer"` | 固定硬编码 `COLOR_BTNFACE`、`RGB(255,255,255)` 或写死 `L"Explorer"` 导致暗黑主题下刺眼白底 |
| 3 (HIGH) | **高 DPI（PMv2）自适应** | `.rc` 对话框使用 `DS_SHELLFONT` + 9pt `Segoe UI`；侧边栏动态用 `SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS)` 获取 `Segoe UI`；所有尺寸与缩进通过 `MulDiv(px, dpi, 96)` 缩放；处理 `WM_DPICHANGED` | 写死 `75px`、`24px`、`20px` 等 96 DPI 像素值；使用过时的 `MS Shell Dlg` 与 `DEFAULT_GUI_FONT` |
| 4 (MEDIUM) | **对话框布局与信息架构** | 遵循 Microsoft Learn DLU 规范（详见 [win32-dialog-layout-metrics.md](./references/win32-dialog-layout-metrics.md)）；外边距 7 DLU、组间 7 DLU、提交按钮右下角 50×14 DLU；控件启用态联动（如取消 `Use spaces` 时禁用空格数框并提示范围） | 控件挤压、标签未对齐；无效控件仍可编辑；无关工具混杂在同一子菜单且缺乏说明（如 `Timestamp / Date` 放在 `Mime Tools` 下） |
| 5 (MEDIUM) | **搜索、大文件与错误反馈** | 搜索框提供 `EM_SETCUEBANNER` 提示语；支持 `Enter`/`Shift+Enter`（及 `F3`/`Shift+F3`）遍历所有匹配并显示 `i / N` 计数；超过阈值的大文件给出非阻塞提示或懒加载（详见 [dark-mode-and-treeview-ux.md](./references/dark-mode-and-treeview-ux.md)） | 每次击键都全量遍历大文档导致卡顿；搜索永远只停在第一个匹配；状态栏报错不含修复建议 |
| 6 (LOW–MEDIUM) | **菜单图标与视觉资产** | 图标边缘干净、适配浅色/深色背景与高 DPI 缩放（推荐 32-bit premultiplied ARGB DIB 替换纯色遮罩 BMP） | 16×16 纯色遮罩在深色菜单出现白边/锯齿；高分屏模糊拉伸 |

## 3. 证据驱动 UI 审查流程

审查 `emjstool` 的 UI 改动或现状时，按以下顺序执行：

1. **界定范围与状态**：覆盖默认态、空文档态、解析错误态、超长文本态、窄侧边栏态、浅色/Very Dark 主题态与高 DPI（150%/200%）态。
2. **基于证据定位**：每条发现必须引用 `path/to/file:line` 与实际源码值（如 `MoveWindow(hSearch, 0, 0, rc.right - 75, 24, TRUE)`），区分「源码可验证问题」与「需运行 EmEditor 实测项（标注 **Not verified**）」。
3. **分级与 Escalation Triggers**：
   - `HIGH`（触发以下任一项直接升为 `HIGH`）：
     - 交互控件无可见名称或不可键盘访问；
     - 焦点被困或无清晰焦点反馈；
     - 暗黑模式下出现白底黑字或对比度不达标（正文 < 4.5:1）；
     - 高 DPI 或窄宽度下控件裁切、重叠（例如 `rc.right - 75` 为负）；
     - 失败操作静默覆盖用户正文或报错未说明如何恢复；
     - 状态或错误仅由颜色区分（没有文字/图标冗余表达）。
   - `MEDIUM`：明显损害效率、可读性、一致性或适应性（如缺少助记符、搜索无计数、控件未联动禁用）。
   - `LOW`：孤立的视觉打磨项（如间距微调、文案润色）。
4. **修复成本阶梯（优先选最便宜且彻底的方案）**：
   1. **删除冗余**（去掉多余边框如同时设置 `WS_EX_CLIENTEDGE` 与 `WS_BORDER`、去掉无效分隔线）。
   2. **使用平台/宿主能力**（优先 EmEditor `EI_WM_INITDIALOG` / `EI_WM_CTLCOLOR`、`TaskDialogIndirect`、`DS_SHELLFONT`）。
   3. **复用既有度量/Token**（统一间距常量 `kBarPadding`、`kControlHeight`）。
   4. **修正数值**（修正 DLU 坐标、DPI 缩放、按钮宽度与助记符）。
   5. **新增封装**（仅在平台无法直接提供时封装 ThemeHelper / DpiScaler）。

## 4. 交付前 UI 自检

- `IDD_OPTIONS`：全部单选/复选/输入框是否具备 `&` 助记符、合理 Tab 顺序、`Segoe UI` 字体、非法输入校验（例如空格数 0..16）与取消 `Use spaces` 时的联动禁用？
- `JSON TreeView`：宽度缩到 150px 时搜索框宽度是否做 `std::max(0, ...)` 防负值保护？`X` 关闭后重开是否正常？
- 文案一致性：菜单动词（`Encode`/`Decode`/`Format`/`Sort`/`Minify`）、英文/中文语言统一、状态栏反馈是否准确简洁且带恢复建议？
- 主题切换：在 EmEditor 中切换 Light ↔ Very Dark 后，未重启插件是否实时响应 `WM_THEMECHANGED`？
