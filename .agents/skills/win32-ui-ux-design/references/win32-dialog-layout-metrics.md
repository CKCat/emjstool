# Win32 对话框布局度量与 `IDD_OPTIONS` 优化指南

依据 Microsoft Learn Windows Desktop Dialog Box Layout Guidelines（DLU 度量与 Fluent 桌面规范）制定。

## 1. 标准 DLU 度量表

| 布局项 | 推荐 DLU 值 | 说明 |
| :--- | :--- | :--- |
| 对话框外边距（上下左右） | `7 DLU` | 所有最外层控件/GroupBox 距客户区边缘至少 7 DLU |
| GroupBox 内边距（左右/顶部/底部） | `7 / 11 / 7 DLU` | 顶部需为 GroupBox 标题行预留约 11 DLU |
| 垂直相邻 GroupBox 间距 | `7 DLU` | 形成清晰的视觉分组 |
| 同组相关控件行间距 | `4 DLU` | 如标签与紧随其后的复选框/输入框 |
| 标准命令按钮尺寸 | `50 × 14 DLU` | 宽度按最长按钮文案自适应扩展（至少 50 DLU） |
| 底部按钮间距 | `4 DLU` | 水平排列于右下角，`OK` 在左、`Cancel` 在右 |
| 单行静态文本高度 | `8 DLU` | `LTEXT` 基准高度 |
| 单行编辑框高度 | `14 DLU` | 与按钮视觉高度一致，文字垂直居中 |
| 复选框 / 单选框高度 | `10 DLU` | 确保文本基线与同行控件对齐 |
| 字体 | `9 pt Segoe UI` | 搭配 `DS_SHELLFONT`（替代旧版 `8 pt MS Shell Dlg`） |

## 2. 本项目 `src/res/Resource.rc`（`IDD_OPTIONS`）现状诊断

| 位置 / 现状 | 问题 | 级别 | 改进建议 |
| :--- | :--- | :--- | :--- |
| `FONT 8, "MS Shell Dlg", 400, 0, 0x1` 且缺 `DS_SHELLFONT` | 遗留 XP 时代字体，中文/高分屏下观感发虚、与 EmEditor 现代界面脱节 | MEDIUM | 改为 `STYLE DS_SHELLFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP | WS_CAPTION | WS_SYSMENU` 与 `FONT 9, "Segoe UI", 400, 0, 0x1` |
| 所有 Radio/Check/Label 均无 `&` 助记符 | 无法使用 `Alt+字母` 快速跳转定位 | MEDIUM | 为关键选项添加唯一助记符（如 `&Auto detect`、`&Windows (CRLF \r\n)`、`&Unix (LF \n)`、`&Keep comments`、`&Use`、`Keep &indent`） |
| `IDC_RDO_EOL_AUTO` 缺少 `WS_TABSTOP` 显式标注与部分按钮分组一致性 | 键盘 Tab 焦点流需明确受控 | LOW–MEDIUM | `WS_GROUP | WS_TABSTOP` 放在首项单选按钮，确认整个对话框 Tab 顺序为 EOL → Keep comments → Use spaces → Indent count → Keep indent → OK → Cancel |
| `EDITTEXT IDC_EDT_FORMAT_SPACES,74,101,20,13` | 仅 `20 DLU` 宽、`13 DLU` 高，高 DPI 下数字易显拥挤；未与 `IDC_CHK_FORMAT_USE_SPACES` 联动禁用 | MEDIUM | 扩宽至 `28 × 14 DLU`；增加 `ES_NUMBER` + 上限校验（如 `1..16` 或 `0..32`）；在 `WM_INITDIALOG` 与复选框点击时联动 `EnableWindow` |
| `DEFPUSHBUTTON "OK",IDOK,148,138,50,14` 与 `PUSHBUTTON "Cancel",IDCANCEL,202,138,50,14` | 右边距 `260 - (202 + 50) = 8 DLU`，与 GroupBox 右边缘 `253` 差 1 DLU | LOW | 统一右对齐到 `253`（`OK` x=149, `Cancel` x=203, 间距 4 DLU） |
| `CAPTION "Options"` | 独立模态弹窗标题过于泛化，未标明所属插件 | LOW | 改为 `"JSTool Options"` |
| `Keep comments (/*...*/) at the top of codes.` | 文案语法不够自然（"codes" 复数） | LOW | 改为 `"&Keep leading comments (/* ... */ or //) when minifying"`（与实际代码同时保留 `//` 和 `/*...*/` 的行为一致！） |

## 3. 推荐升级版 `.rc` 模板（参考实现，暂未改动源码）

```rc
IDD_OPTIONS DIALOGEX 0, 0, 268, 166
STYLE DS_SHELLFONT | DS_MODALFRAME | DS_CENTER | WS_POPUP | WS_CAPTION | WS_SYSMENU
CAPTION "JSTool Options"
FONT 9, "Segoe UI", 400, 0, 0x1
BEGIN
    GROUPBOX        "End of line",IDC_STATIC,7,7,254,44
    LTEXT           "Preferred line ending:",IDC_STATIC,14,18,120,8
    CONTROL         "&Auto detect",IDC_RDO_EOL_AUTO,"Button",
                    BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP,14,32,62,10
    CONTROL         "&Windows (CRLF)",IDC_RDO_EOL_WIN,"Button",
                    BS_AUTORADIOBUTTON,86,32,76,10
    CONTROL         "&Unix (LF)",IDC_RDO_EOL_UNIX,"Button",
                    BS_AUTORADIOBUTTON,174,32,60,10

    GROUPBOX        "Minify",IDC_STATIC,7,58,254,28
    CONTROL         "&Keep leading comments (// and /*...*/)",
                    IDC_CHK_MIN_KEEP_COMMENTS,"Button",
                    BS_AUTOCHECKBOX | WS_TABSTOP,14,70,220,10

    GROUPBOX        "Format",IDC_STATIC,7,93,254,46
    LTEXT           "Indent:",IDC_STATIC,14,108,28,8
    CONTROL         "&Use",IDC_CHK_FORMAT_USE_SPACES,"Button",
                    BS_AUTOCHECKBOX | WS_TABSTOP,44,107,28,10
    EDITTEXT        IDC_EDT_FORMAT_SPACES,74,105,28,14,
                    ES_AUTOHSCROLL | ES_NUMBER | WS_TABSTOP
    LTEXT           "spaces instead of tab (\\t)",IDC_STATIC,108,108,120,8
    CONTROL         "Keep &indent on empty lines (not recommended)",
                    IDC_CHK_FORMAT_KEEP_INDENT,"Button",
                    BS_AUTOCHECKBOX | WS_TABSTOP,44,123,205,10

    DEFPUSHBUTTON   "OK",IDOK,157,145,50,14,WS_TABSTOP
    PUSHBUTTON      "Cancel",IDCANCEL,211,145,50,14,WS_TABSTOP
END
```

## 4. `OptionsDlgProc` 交互联动增强清单

- `WM_INITDIALOG`：
  1. 通知宿主 `Editor_Info(hwndView, EI_WM_INITDIALOG, reinterpret_cast<LPARAM>(hwndDlg))` 适配暗黑模式（需通过 `lParam` 传入 `hwndView`）。
  2. 根据 `IDC_CHK_FORMAT_USE_SPACES` 状态同步启用/禁用 `IDC_EDT_FORMAT_SPACES`。
  3. 用 `SendDlgItemMessageW(hwndDlg, IDC_EDT_FORMAT_SPACES, EM_SETLIMITTEXT, 2, 0)` 限制最多两位数字输入。
- `WM_COMMAND`：
  - 点击 `IDC_CHK_FORMAT_USE_SPACES` 时即时切换 `EnableWindow(GetDlgItem(hwndDlg, IDC_EDT_FORMAT_SPACES), checked)`。
  - 点击 `IDOK` 时用 `BOOL translated = FALSE; UINT val = GetDlgItemInt(..., &translated, FALSE);` 检查合法性，超界（如 `< 1` 或 `> 16`）则弹出明确提示并聚焦回输入框，而不是静默改回 `4`。
- `WM_CTLCOLORDLG` / `WM_CTLCOLORSTATIC` / `WM_CTLCOLOREDIT` / `WM_CTLCOLORBTN`：
  - 转发给 `Editor_Info(hwndView, EI_WM_CTLCOLOR, reinterpret_cast<LPARAM>(wParam))`，非 `0` 时直接返回宿主画刷。
