# EmEditor Plugin SDK 速查（基于 `src/include/plugin.h` 实查）

所有宏值与函数签名均已对照本仓库 `src/include/plugin.h` 核对（附参考行号）。

## 1. 主题与暗黑模式（EmEditor v20.5+）

通用调用入口：`Editor_Info(HWND hwnd, WPARAM nCmd, LPARAM lParam)`（`plugin.h:2204`）。

| 宏 | 数值 | 行号 | 参数 / 返回语义 |
| :--- | :--- | :--- | :--- |
| `NOT_SUPPORTED` | `2` | `plugin.h:4004` | 宿主或系统不支持暗黑模式时的返回值 |
| `EI_IS_VERY_DARK` | `377` | `plugin.h:4005` | 返回 `NOT_SUPPORTED (2)` / `TRUE (1)`（Very Dark）/ `FALSE (0)`（非 Very Dark） |
| `EI_WM_INITDIALOG` | `378` | `plugin.h:4006` | `lParam = (LPARAM)hwndDlg`；在 `WM_INITDIALOG` 中通知宿主接管对话框暗黑样式 |
| `EI_WM_CTLCOLOR` | `379` | `plugin.h:4007` | `lParam = wParam`（来自 `WM_CTLCOLOR*` 的 `HDC`）；返回宿主对应的画刷 `HBRUSH`（非 0 时直接返回） |
| `EI_WM_THEMECHANGED` | `380` | `plugin.h:4008` | `lParam = (LPARAM)hwnd`；在 `WM_THEMECHANGED` 中同步刷新主题 |
| `EI_INIT_LISTVIEW` | `381` | `plugin.h:4009` | 初始化 ListView 以适配宿主主题 |
| `EI_GET_BAR_TEXT_COLOR` | `322` | `plugin.h:3898` | 获取自定义栏/工具栏文本前景色（`COLORREF`） |
| `EI_GET_BAR_BACK_COLOR` | `323` | `plugin.h:3899` | 获取自定义栏/工具栏背景色（`COLORREF`） |
| `EI_GET_VIEW_FONT` | `382` | `plugin.h:4012` | 查询视图字体信息（v20.7+） |

> **关键提示**：调用 `EI_IS_VERY_DARK` 时务必同时区分 `NOT_SUPPORTED (2)` 与 `TRUE (1)`；切勿写成 `if (Editor_Info(hwnd, EI_IS_VERY_DARK, 0))`，否则在不支持暗黑模式的旧版宿主上会把 `2` 误判为真！正确写法为 `== TRUE`。

## 2. DPI 常量与查询

| 宏 | 数值 | 行号 | 说明 |
| :--- | :--- | :--- | :--- |
| `DEFAULT_DPI` | `96` | `plugin.h:334` | 标准 100% 缩放基准 DPI |
| `EI_GET_DPI` | `356` | `plugin.h:3945` | 获取宿主当前 DPI（v16.1.4+） |
| `EI_GET_DPI_OPTIONS` | `361` | `plugin.h:3954` | 获取 EmEditor DPI 选项（v16.3+） |
| `EI_SET_DPI_OPTIONS` | `362` | `plugin.h:3955` | 设置 EmEditor DPI 选项（v16.3+） |

## 3. Custom Bar 生命周期与事件

### 3.1 停靠位置与事件位

| 宏 | 数值 | 行号 | 说明 |
| :--- | :--- | :--- | :--- |
| `CUSTOM_BAR_LEFT` | `0` | `plugin.h:692` | 左侧停靠 |
| `CUSTOM_BAR_TOP` | `1` | `plugin.h:693` | 顶部停靠 |
| `CUSTOM_BAR_RIGHT` | `2` | `plugin.h:694` | 右侧停靠（本项目 TreeView 默认） |
| `CUSTOM_BAR_BOTTOM` | `3` | `plugin.h:695` | 底部停靠 |
| `EVENT_CUSTOM_BAR_CLOSED` | `0x00400000` | `plugin.h:740` | Custom Bar 已关闭，用于清理全部句柄状态 |
| `EVENT_CUSTOM_BAR_CLOSING` | `0x00800000` | `plugin.h:741` | Custom Bar 正在关闭 |
| `EVENT_IDLE` | `0x00200000` | `plugin.h:739` | 编辑器空闲事件 |

### 3.2 结构体（`plugin.h:1005-1020`）

```cpp
typedef struct _CUSTOM_BAR_INFO {
  size_t  cbSize;
  HWND    hwndCustomBar;
  HWND    hwndClient;
  LPCWSTR pszTitle;
  int     iPos;
} CUSTOM_BAR_INFO;

#define CLOSED_FRAME_WINDOW        1
#define CLOSED_ANOTHER_CUSTOM_BAR  2

typedef struct _CUSTOM_BAR_CLOSE_INFO {
  UINT  nID;
  int   iPos;
  DWORD dwFlags;
} CUSTOM_BAR_CLOSE_INFO;
```

### 3.3 打开与关闭内联函数

- `UINT Editor_CustomBarOpen(HWND hwnd, CUSTOM_BAR_INFO* pCustomBarInfo)`（`plugin.h:2480`）：返回非 0 的 `nID`，并回填 `pCustomBarInfo->hwndCustomBar`。
- `BOOL Editor_CustomBarClose(HWND hwnd, UINT nCustomBarID)`（`plugin.h:2492`）：关闭指定 ID 的 Custom Bar。

## 4. 文本、光标与状态栏常用接口

| 函数 / 消息 | 行号 | 说明与注意事项 |
| :--- | :--- | :--- |
| `Editor_GetSelTextW(hwnd, nBufferSize, szBuffer)` | `plugin.h:1269` | `nBufferSize=0` 时返回所需缓冲字符数（含 `\0`） |
| `Editor_InsertW(hwnd, szString, bKeepDestReturnType)` | `plugin.h:1883` | 替换选区或插入文本；`bKeepDestReturnType` 默认 `false` |
| `Editor_SetStatusW(hwnd, szStatus)` | `plugin.h:2015` | 更新底部状态栏文本，无阻塞弹窗，适合高频反馈与可恢复报错 |
| `EE_SET_CARET_POS` (`EE_FIRST+18`) | `plugin.h:1554` | `wParam = MAKEWPARAM(nLogical, bExtend)`，`lParam = (POINT_PTR*)&ptPos` |
| `POS_SCROLL_CENTER` | `plugin.h:4075` | `0x00000010`：跳转后将目标行垂直居中 |
| `POS_SCROLL_ALWAYS` | `plugin.h:4077` | `0x00000040`：即使目标在可视区附近也执行滚动 |
| `POS_CELL_LOGICAL` | `plugin.h:4070` | `3`；逻辑坐标模式使用 `1`（`POS_LOGICAL_A`） |
