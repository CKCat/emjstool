#include "jstool.h"
#include "icon_utils.h"
#include "json_locator.h"
#include "json_utils.h"
#include "jsonl_utils.h"
#include "mimetools.h"
#include "string_utils.h"
#include <algorithm>
#include <cctype>
#include <commctrl.h>
#include <cwctype>
#include <memory>
#include <strsafe.h>
#include <uxtheme.h>
#include <vector>

#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "comctl32.lib")

using ojson = nlohmann::ordered_json;

_ETL_IMPLEMENT

namespace {

constexpr UINT_PTR kSearchDebounceTimerId = 1;
constexpr UINT kSearchDebounceMs = 150;
constexpr size_t kMaxTreePreviewUtf8Bytes = 256;
constexpr size_t kMaxExpandAllBudget = 5000;

struct JsonNodeData {
  std::string path; // RFC 6901 JSON Pointer
  std::string displayKey;
};

struct RedrawGuard {
  HWND hWnd = nullptr;
  bool *pFlag = nullptr;
  RedrawGuard(HWND h, bool *flag) : hWnd(h), pFlag(flag) {
    if (pFlag != nullptr)
      *pFlag = true;
    if (hWnd != nullptr && IsWindow(hWnd))
      SendMessageW(hWnd, WM_SETREDRAW, FALSE, 0);
  }
  ~RedrawGuard() {
    if (hWnd != nullptr && IsWindow(hWnd)) {
      SendMessageW(hWnd, WM_SETREDRAW, TRUE, 0);
      InvalidateRect(hWnd, nullptr, TRUE);
    }
    if (pFlag != nullptr)
      *pFlag = false;
  }
};

std::string EscapeJsonPointer(const std::string &key) {
  std::string escaped;
  escaped.reserve(key.size());
  for (char c : key) {
    if (c == '~')
      escaped += "~0";
    else if (c == '/')
      escaped += "~1";
    else
      escaped.push_back(c);
  }
  return escaped;
}

std::string TruncateUtf8Safe(const std::string &s, size_t maxBytes,
                             bool &truncated) {
  if (s.size() <= maxBytes) {
    truncated = false;
    return s;
  }
  truncated = true;
  size_t len = maxBytes;
  while (len > 0 && (static_cast<unsigned char>(s[len]) & 0xC0) == 0x80) {
    --len;
  }
  return s.substr(0, len);
}

void CleanStringW(wchar_t *sz) {
  if (sz == nullptr)
    return;
  while (*sz) {
    if (*sz == L'\r' || *sz == L'\n' || *sz == L'\t')
      *sz = L' ';
    ++sz;
  }
}

std::wstring FormatNodeLabel(const std::string &displayKey,
                             const ojson &val) {
  std::wstring wKey = utf8_to_utf16(displayKey);
  if (val.is_object()) {
    return (wKey.empty() ? L"JSON" : wKey) + L" { }";
  }
  if (val.is_array()) {
    return (wKey.empty() ? L"JSON" : wKey) + L" [ ]";
  }

  std::string previewUtf8;
  if (val.is_string()) {
    bool truncated = false;
    const std::string &raw = val.get_ref<const std::string &>();
    std::string head =
        TruncateUtf8Safe(raw, kMaxTreePreviewUtf8Bytes, truncated);
    previewUtf8 = "\"" + head + (truncated ? "...\"" : "\"");
  } else {
    std::string dumped = val.dump();
    bool truncated = false;
    previewUtf8 =
        TruncateUtf8Safe(dumped, kMaxTreePreviewUtf8Bytes, truncated);
    if (truncated)
      previewUtf8 += "...";
  }

  std::wstring wVal = utf8_to_utf16(previewUtf8);
  std::wstring label = wKey.empty() ? wVal : (wKey + L": " + wVal);
  if (!label.empty())
    CleanStringW(&label[0]);
  return label;
}

std::wstring ToLowerW(std::wstring s) {
  for (auto &c : s) {
    c = static_cast<wchar_t>(towlower(c));
  }
  return s;
}

bool NodeMatchesQuery(const std::string &displayKey, const ojson &node,
                      const std::wstring &queryLower) {
  // Always match against key text (even for container nodes)
  std::wstring keyW = utf8_to_utf16(displayKey);
  if (!keyW.empty() &&
      ToLowerW(keyW).find(queryLower) != std::wstring::npos) {
    return true;
  }

  if (node.is_object()) {
    std::wstring label =
        (keyW.empty() ? L"JSON" : keyW) + L" { }";
    return ToLowerW(label).find(queryLower) != std::wstring::npos;
  }
  if (node.is_array()) {
    std::wstring label =
        (keyW.empty() ? L"JSON" : keyW) + L" [ ]";
    return ToLowerW(label).find(queryLower) != std::wstring::npos;
  }

  // Match against the FULL untruncated value so long strings past 256 bytes are searchable
  std::string fullValUtf8 =
      node.is_string() ? ("\"" + node.get_ref<const std::string &>() + "\"")
                       : node.dump();
  std::wstring fullValW = utf8_to_utf16(fullValUtf8);
  std::wstring fullLabel = keyW.empty() ? fullValW : (keyW + L": " + fullValW);
  if (!fullLabel.empty())
    CleanStringW(&fullLabel[0]);
  return ToLowerW(fullLabel).find(queryLower) != std::wstring::npos;
}

void CollectSearchMatches(const ojson &node, const std::string &displayKey,
                          const std::string &path,
                          const std::wstring &queryLower,
                          std::vector<std::string> &results) {
  if (NodeMatchesQuery(displayKey, node, queryLower)) {
    results.push_back(path);
  }

  if (node.is_object()) {
    for (auto it = node.begin(); it != node.end(); ++it) {
      std::string childPath = path + "/" + EscapeJsonPointer(it.key());
      CollectSearchMatches(it.value(), it.key(), childPath, queryLower,
                           results);
    }
  } else if (node.is_array()) {
    for (size_t i = 0; i < node.size(); ++i) {
      std::string idxStr = std::to_string(i);
      std::string childDisplay = "[" + idxStr + "]";
      std::string childPath = path + "/" + idxStr;
      CollectSearchMatches(node[i], childDisplay, childPath, queryLower,
                           results);
    }
  }
}

void InsertJsonNode(HWND hTreeView, HTREEITEM hParent,
                    const std::string &rawKey, const ojson &val,
                    const std::string &parentPath, bool isArrayElement) {
  std::string currentPath = parentPath;
  std::string displayKey = rawKey;
  if (!rawKey.empty()) {
    if (isArrayElement) {
      displayKey = "[" + rawKey + "]";
    }
    currentPath += "/" + EscapeJsonPointer(rawKey);
  }

  auto data = std::make_unique<JsonNodeData>(
      JsonNodeData{currentPath, displayKey});
  std::wstring label = FormatNodeLabel(displayKey, val);

  TVINSERTSTRUCTW tvis{};
  tvis.hParent = hParent;
  tvis.hInsertAfter = TVI_LAST;
  tvis.item.mask = TVIF_TEXT | TVIF_PARAM | TVIF_CHILDREN;
  tvis.item.lParam = reinterpret_cast<LPARAM>(data.get());
  tvis.item.pszText = const_cast<LPWSTR>(label.c_str());
  tvis.item.cChildren =
      ((val.is_object() || val.is_array()) && !val.empty()) ? 1 : 0;

  if (TreeView_InsertItem(hTreeView, &tvis) != nullptr) {
    data.release(); // Ownership transferred to TreeView (freed on TVN_DELETEITEMW)
  }
}

std::wstring ReadDocumentTextW(HWND hwndView) {
  if (hwndView == nullptr || !IsWindow(hwndView))
    return {};

  const UINT_PTR lineCount = Editor_GetLines(hwndView, POS_LOGICAL_W);
  if (lineCount == 0)
    return {};

  std::wstring out;
  out.reserve((std::min<size_t>)(lineCount * 64, 8u * 1024u * 1024u));
  std::vector<wchar_t> lineBuf;

  GET_LINE_INFO gli{};
  gli.flags = FLAG_LOGICAL | FLAG_WITH_CRLF;

  for (UINT_PTR y = 0; y < lineCount; ++y) {
    gli.yLine = y;
    gli.cch = 0;
    const UINT_PTR req = Editor_GetLineW(hwndView, &gli, nullptr);
    if (req <= 1)
      continue;
    if (lineBuf.size() < req)
      lineBuf.resize(req);
    gli.cch = req;
    const UINT_PTR got = Editor_GetLineW(hwndView, &gli, lineBuf.data());
    if (got > 1) {
      const UINT_PTR copyLen = (std::min)(got, req) - 1;
      out.append(lineBuf.data(), copyLen);
    }
  }
  return out;
}

size_t SkipUtf8Bom(const std::string &utf8Text) noexcept {
  if (utf8Text.size() >= 3 &&
      static_cast<unsigned char>(utf8Text[0]) == 0xEF &&
      static_cast<unsigned char>(utf8Text[1]) == 0xBB &&
      static_cast<unsigned char>(utf8Text[2]) == 0xBF) {
    return 3;
  }
  return 0;
}

std::string NormalizeWhitespaceAndEol(const std::string &input,
                                      bool keepIndent,
                                      const std::string &targetEol) {
  std::string out;
  out.reserve(input.size() + input.size() / 16);
  const bool useCrlf = (targetEol == "\r\n");

  for (size_t i = 0; i < input.size(); ++i) {
    const char c = input[i];
    if (c == '\r') {
      continue;
    }
    if (c == '\n') {
      if (!keepIndent) {
        while (!out.empty() && (out.back() == ' ' || out.back() == '\t')) {
          out.pop_back();
        }
      }
      if (useCrlf)
        out.push_back('\r');
      out.push_back('\n');
    } else {
      out.push_back(c);
    }
  }
  return out;
}

void CopyTextToClipboard(HWND hwndOwner, const std::wstring &text) {
  if (!OpenClipboard(hwndOwner))
    return;
  EmptyClipboard();
  const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
  HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
  if (hMem != nullptr) {
    void *ptr = GlobalLock(hMem);
    if (ptr != nullptr) {
      memcpy(ptr, text.c_str(), bytes);
      GlobalUnlock(hMem);
      SetClipboardData(CF_UNICODETEXT, hMem);
    } else {
      GlobalFree(hMem);
    }
  }
  CloseClipboard();
}

void SetTreeExpandedRecursive(HWND hTree, HTREEITEM hItem, UINT action,
                              size_t &remainingBudget, bool &hitLimit) {
  while (hItem != nullptr) {
    if (action == TVE_EXPAND) {
      if (remainingBudget == 0) {
        hitLimit = true;
        return;
      }
      --remainingBudget;
    }
    TreeView_Expand(hTree, hItem, action);
    HTREEITEM hChild = TreeView_GetChild(hTree, hItem);
    if (hChild != nullptr) {
      SetTreeExpandedRecursive(hTree, hChild, action, remainingBudget,
                               hitLimit);
      if (hitLimit)
        return;
    }
    hItem = TreeView_GetNextSibling(hTree, hItem);
  }
}

HBITMAP ConvertToPargbBitmap(HBITMAP hSrc) {
  if (hSrc == nullptr)
    return nullptr;
  BITMAP bm{};
  if (!GetObjectW(hSrc, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight <= 0)
    return nullptr;

  BITMAPINFO bi{};
  bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bi.bmiHeader.biWidth = bm.bmWidth;
  bi.bmiHeader.biHeight = bm.bmHeight; // bottom-up
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;

  void *pBits = nullptr;
  HDC hdc = GetDC(nullptr);
  HBITMAP hDst =
      CreateDIBSection(hdc, &bi, DIB_RGB_COLORS, &pBits, nullptr, 0);
  if (hDst != nullptr && pBits != nullptr) {
    GetDIBits(hdc, hSrc, 0, bm.bmHeight, pBits, &bi, DIB_RGB_COLORS);
    DWORD *pixels = static_cast<DWORD *>(pBits);
    const size_t count =
        static_cast<size_t>(bm.bmWidth) * static_cast<size_t>(bm.bmHeight);

    bool hasAlpha = false;
    if (bm.bmBitsPixel == 32) {
      for (size_t i = 0; i < count; ++i) {
        if ((pixels[i] & 0xFF000000u) != 0) {
          hasAlpha = true;
          break;
        }
      }
    }

    if (hasAlpha) {
      for (size_t i = 0; i < count; ++i) {
        DWORD px = pixels[i];
        DWORD a = (px >> 24) & 0xFFu;
        DWORD r = ((px >> 16) & 0xFFu) * a / 255u;
        DWORD g = ((px >> 8) & 0xFFu) * a / 255u;
        DWORD b = (px & 0xFFu) * a / 255u;
        pixels[i] = (a << 24) | (r << 16) | (g << 8) | b;
      }
    } else {
      for (size_t i = 0; i < count; ++i) {
        DWORD rgb = pixels[i] & 0x00FFFFFFu;
        if (rgb == 0x00FFFFFFu) {
          pixels[i] = 0x00000000u;
        } else {
          pixels[i] = 0xFF000000u | rgb;
        }
      }
    }
  }
  ReleaseDC(nullptr, hdc);
  return hDst;
}

HBITMAP ConvertIconToPargbBitmap(HICON hIcon) {
  if (hIcon == nullptr)
    return nullptr;
  ICONINFO ii{};
  if (!GetIconInfo(hIcon, &ii))
    return nullptr;

  HBITMAP hPargb = ConvertToPargbBitmap(ii.hbmColor);
  if (ii.hbmColor != nullptr)
    DeleteObject(ii.hbmColor);
  if (ii.hbmMask != nullptr)
    DeleteObject(ii.hbmMask);
  return hPargb;
}

} // namespace

// --------------------------------------------------------------------------------
// MyCFrame 资源与配置管理
// --------------------------------------------------------------------------------

MyCFrame::~MyCFrame() { CleanupResources(); }

HWND MyCFrame::GetHostHwnd() const noexcept {
  if (m_hWndLastView != nullptr && IsWindow(m_hWndLastView))
    return m_hWndLastView;
  if (m_hWnd != nullptr && IsWindow(m_hWnd))
    return m_hWnd;
  return nullptr;
}

void MyCFrame::ResetCustomBarState() noexcept {
  m_hCustomBar = nullptr;
  m_hTreeView = nullptr;
  m_hSearchBox = nullptr;
  m_hBtnRefresh = nullptr;
  m_hSearchStatus = nullptr;
  m_nBarID = 0;
}

void MyCFrame::ClearMenuIconCache() {
  for (auto &kv : m_menuIconCache) {
    if (kv.second != nullptr)
      DeleteObject(kv.second);
  }
  m_menuIconCache.clear();
}

void MyCFrame::CleanupResources() {
  ClearMenuIconCache();
  if (m_hUiFont != nullptr) {
    DeleteObject(m_hUiFont);
    m_hUiFont = nullptr;
  }
  if (m_hBarBrush != nullptr) {
    DeleteObject(m_hBarBrush);
    m_hBarBrush = nullptr;
  }
}

void MyCFrame::LoadOptions() {
  if (m_bOptionsLoaded)
    return;
  m_options.eolMode = GetProfileInt(L"EolMode", 0);
  if (m_options.eolMode < 0 || m_options.eolMode > 2)
    m_options.eolMode = 0;
  m_options.minKeepComments = (GetProfileInt(L"MinKeepComments", 0) != 0);
  m_options.formatUseSpaces = (GetProfileInt(L"FormatUseSpaces", 1) != 0);
  m_options.formatSpaces = GetProfileInt(L"FormatSpaces", 4);
  if (m_options.formatSpaces < 1 || m_options.formatSpaces > 16)
    m_options.formatSpaces = 4;
  m_options.formatKeepIndent = (GetProfileInt(L"FormatKeepIndent", 0) != 0);
  m_bOptionsLoaded = true;
}

void MyCFrame::SaveOptions() {
  WriteProfileInt(L"EolMode", m_options.eolMode);
  WriteProfileInt(L"MinKeepComments", m_options.minKeepComments ? 1 : 0);
  WriteProfileInt(L"FormatUseSpaces", m_options.formatUseSpaces ? 1 : 0);
  WriteProfileInt(L"FormatSpaces", m_options.formatSpaces);
  WriteProfileInt(L"FormatKeepIndent", m_options.formatKeepIndent ? 1 : 0);
}

bool MyCFrame::IsImeComposing(HWND hwnd) const {
  if (hwnd == nullptr || !IsWindow(hwnd))
    return false;
  HIMC hImc = ImmGetContext(hwnd);
  if (hImc == nullptr)
    return false;
  const LONG compLen = ImmGetCompositionStringW(hImc, GCS_COMPSTR, nullptr, 0);
  ImmReleaseContext(hwnd, hImc);
  return compLen > 0;
}

BOOL MyCFrame::PreTranslateMessage(HWND hwnd, MSG *pMsg) {
  (void)hwnd;
  if (pMsg == nullptr || pMsg->message < WM_KEYFIRST ||
      pMsg->message > WM_KEYLAST) {
    return FALSE;
  }

  HWND hFocus = GetFocus();
  if (hFocus == nullptr || (hFocus != m_hSearchBox && hFocus != m_hTreeView &&
                            hFocus != m_hBtnRefresh)) {
    return FALSE;
  }

  if (pMsg->message == WM_SYSKEYDOWN || pMsg->message == WM_SYSKEYUP ||
      pMsg->message == WM_SYSCHAR || (GetKeyState(VK_MENU) & 0x8000) != 0) {
    return FALSE;
  }

  const bool ctrlDown = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
  if (ctrlDown && pMsg->message == WM_KEYDOWN) {
    if (hFocus == m_hSearchBox &&
        (pMsg->wParam == 'A' || pMsg->wParam == 'C' || pMsg->wParam == 'V' ||
         pMsg->wParam == 'X' || pMsg->wParam == 'Z')) {
      TranslateMessage(pMsg);
      DispatchMessage(pMsg);
      return TRUE;
    }
    return FALSE;
  }

  if (pMsg->message == WM_KEYDOWN) {
    if (pMsg->wParam == VK_ESCAPE) {
      if (!IsImeComposing(hFocus) && m_hWndLastView != nullptr &&
          IsWindow(m_hWndLastView)) {
        SetFocus(m_hWndLastView);
        return TRUE;
      }
      return FALSE;
    }

    if (pMsg->wParam == VK_RETURN && hFocus == m_hSearchBox) {
      if (!IsImeComposing(hFocus)) {
        const bool shiftDown = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
        ExecuteSearch(false, shiftDown, true);
        return TRUE;
      }
      return FALSE;
    }

    if (pMsg->wParam == VK_TAB) {
      const bool shiftDown = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
      HWND order[3] = {m_hSearchBox, m_hBtnRefresh, m_hTreeView};
      int idx = -1;
      for (int i = 0; i < 3; ++i) {
        if (order[i] == hFocus) {
          idx = i;
          break;
        }
      }
      if (idx >= 0) {
        int next = shiftDown ? (idx + 2) % 3 : (idx + 1) % 3;
        if (order[next] != nullptr && IsWindow(order[next])) {
          SetFocus(order[next]);
          return TRUE;
        }
      }
    }
  }

  TranslateMessage(pMsg);
  DispatchMessage(pMsg);
  return TRUE;
}

void MyCFrame::SyncHostThemeAndDpi(HWND hwndView) {
  HWND host =
      (hwndView != nullptr && IsWindow(hwndView)) ? hwndView : GetHostHwnd();
  UINT dpi = 0;
  bool isVeryDark = false;

  if (host != nullptr && IsWindow(host)) {
    dpi = static_cast<UINT>(Editor_Info(host, EI_GET_DPI, 0));
    isVeryDark = (Editor_Info(host, EI_IS_VERY_DARK, 0) == TRUE);
  }
  if (dpi == 0) {
    HDC hdc = GetDC(host);
    if (hdc != nullptr) {
      dpi = static_cast<UINT>(GetDeviceCaps(hdc, LOGPIXELSY));
      ReleaseDC(host, hdc);
    }
  }

  m_nDpi = IconUtils::NormalizeDpi(dpi);
  m_isVeryDark = isVeryDark;

  if (m_cachedIconDpi != m_nDpi || m_cachedIconDark != m_isVeryDark) {
    ClearMenuIconCache();
    m_cachedIconDpi = m_nDpi;
    m_cachedIconDark = m_isVeryDark;
  }
}

HBITMAP MyCFrame::GetMenuIcon(UINT lightIconId, UINT darkIconId) {
  const UINT resId =
      IconUtils::ResolveThemeIconId(lightIconId, darkIconId, m_isVeryDark);
  auto it = m_menuIconCache.find(resId);
  if (it != m_menuIconCache.end())
    return it->second;

  const int iconSize = IconUtils::SelectMenuIconSizeForDpi(m_nDpi);
  HICON hIcon = static_cast<HICON>(
      LoadImageW(EEGetInstanceHandle(), MAKEINTRESOURCEW(resId), IMAGE_ICON,
                 iconSize, iconSize, LR_DEFAULTCOLOR));
  HBITMAP hPargb = ConvertIconToPargbBitmap(hIcon);
  if (hIcon != nullptr)
    DestroyIcon(hIcon);

  m_menuIconCache.emplace(resId, hPargb);
  return hPargb;
}

void MyCFrame::RecreateUiFont() {
  if (m_hUiFont != nullptr) {
    DeleteObject(m_hUiFont);
    m_hUiFont = nullptr;
  }

  NONCLIENTMETRICSW ncm{};
  ncm.cbSize = sizeof(ncm);

  using SpiForDpiFn = BOOL(WINAPI *)(UINT, UINT, PVOID, UINT, UINT);
  static const auto spiForDpi = []() noexcept -> SpiForDpiFn {
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    return (user32 != nullptr)
               ? reinterpret_cast<SpiForDpiFn>(
                     GetProcAddress(user32, "SystemParametersInfoForDpi"))
               : nullptr;
  }();

  const bool ok =
      (spiForDpi != nullptr)
          ? (spiForDpi(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0, m_nDpi) !=
             FALSE)
          : (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm,
                                   0) != FALSE);
  if (ok) {
    LOGFONTW lf = ncm.lfMessageFont;
    if (spiForDpi == nullptr) {
      lf.lfHeight = -MulDiv(9, static_cast<int>(m_nDpi), 72);
    }
    StringCchCopyW(lf.lfFaceName, LF_FACESIZE, L"Segoe UI");
    m_hUiFont = CreateFontIndirectW(&lf);
  }
  if (m_hUiFont == nullptr) {
    m_hUiFont = CreateFontW(-MulDiv(9, static_cast<int>(m_nDpi), 72), 0, 0, 0,
                            FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS,
                            L"Segoe UI");
  }
}

void MyCFrame::RefreshThemeAndDpi(HWND hwndView) {
  SyncHostThemeAndDpi(hwndView);

  HWND host =
      (hwndView != nullptr && IsWindow(hwndView)) ? hwndView : GetHostHwnd();
  const bool isVeryDark = m_isVeryDark;

  if (host != nullptr && IsWindow(host)) {
    LRESULT back = Editor_Info(host, EI_GET_BAR_BACK_COLOR, 0);
    LRESULT text = Editor_Info(host, EI_GET_BAR_TEXT_COLOR, 0);
    const COLORREF crBack = static_cast<COLORREF>(back);
    const COLORREF crText = static_cast<COLORREF>(text);

    // RGB(0, 0, 0) is a valid pure-black dark-mode color; only reject CLR_INVALID
    // or the uninitialized (0, 0) pair when the host is not in very-dark mode.
    const bool validPair = (crBack != CLR_INVALID && crText != CLR_INVALID &&
                            !(back == 0 && text == 0 && !isVeryDark));
    m_crBarBack = validPair ? crBack : GetSysColor(COLOR_WINDOW);
    m_crBarText = validPair ? crText : GetSysColor(COLOR_WINDOWTEXT);
  } else {
    m_crBarBack = GetSysColor(COLOR_WINDOW);
    m_crBarText = GetSysColor(COLOR_WINDOWTEXT);
  }

  RecreateUiFont();

  if (m_hBarBrush != nullptr) {
    DeleteObject(m_hBarBrush);
    m_hBarBrush = nullptr;
  }
  m_hBarBrush = CreateSolidBrush(m_crBarBack);

  HWND controls[] = {m_hTreeView, m_hSearchBox, m_hBtnRefresh, m_hSearchStatus};
  for (HWND hCtrl : controls) {
    if (hCtrl != nullptr && IsWindow(hCtrl) && m_hUiFont != nullptr) {
      SendMessageW(hCtrl, WM_SETFONT, reinterpret_cast<WPARAM>(m_hUiFont),
                   TRUE);
    }
  }

  if (m_hTreeView != nullptr && IsWindow(m_hTreeView)) {
    SetWindowTheme(m_hTreeView, isVeryDark ? L"DarkMode_Explorer" : L"Explorer",
                   nullptr);
    TreeView_SetBkColor(m_hTreeView, m_crBarBack);
    TreeView_SetTextColor(m_hTreeView, m_crBarText);
    TreeView_SetIndent(m_hTreeView, ScaleDpi(20));
  }
  if (m_hSearchBox != nullptr && IsWindow(m_hSearchBox)) {
    SetWindowTheme(m_hSearchBox, isVeryDark ? L"DarkMode_CFD" : L"Explorer",
                   nullptr);
  }
  if (m_hBtnRefresh != nullptr && IsWindow(m_hBtnRefresh)) {
    SetWindowTheme(m_hBtnRefresh,
                   isVeryDark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
  }
}

void MyCFrame::LayoutCustomBar(HWND hContainer) {
  if (hContainer == nullptr || !IsWindow(hContainer))
    return;
  RECT rc{};
  GetClientRect(hContainer, &rc);
  const int w = (std::max)(0, static_cast<int>(rc.right - rc.left));
  const int h = (std::max)(0, static_cast<int>(rc.bottom - rc.top));

  const int rowH = ScaleDpi(24);
  const int btnW = ScaleDpi(68);
  const int statusW = ScaleDpi(54);
  const int pad = ScaleDpi(2);

  int searchW = w - btnW - statusW - pad * 2;
  if (searchW < ScaleDpi(40)) {
    searchW = (std::max)(0, w - btnW - pad);
    if (m_hSearchBox != nullptr)
      MoveWindow(m_hSearchBox, 0, 0, searchW, rowH, TRUE);
    if (m_hSearchStatus != nullptr)
      ShowWindow(m_hSearchStatus, SW_HIDE);
    if (m_hBtnRefresh != nullptr)
      MoveWindow(m_hBtnRefresh, searchW + pad, 0,
                 (std::max)(0, w - searchW - pad), rowH, TRUE);
  } else {
    if (m_hSearchBox != nullptr)
      MoveWindow(m_hSearchBox, 0, 0, searchW, rowH, TRUE);
    if (m_hSearchStatus != nullptr) {
      ShowWindow(m_hSearchStatus, SW_SHOW);
      MoveWindow(m_hSearchStatus, searchW + pad, 0, statusW, rowH, TRUE);
    }
    if (m_hBtnRefresh != nullptr)
      MoveWindow(m_hBtnRefresh, searchW + pad + statusW + pad, 0,
                 (std::max)(0, w - (searchW + pad + statusW + pad)), rowH,
                 TRUE);
  }

  if (m_hTreeView != nullptr) {
    MoveWindow(m_hTreeView, 0, rowH + pad, w, (std::max)(0, h - rowH - pad),
               TRUE);
  }
}

void MyCFrame::SetSearchStatusText(const wchar_t *text) {
  if (m_hSearchStatus != nullptr && IsWindow(m_hSearchStatus)) {
    SetWindowTextW(m_hSearchStatus, text != nullptr ? text : L"");
  }
}

// --------------------------------------------------------------------------------
// 核心 JSON 处理函数
// --------------------------------------------------------------------------------

void MyCFrame::ProcessJson(HWND hwnd, int commandId) {
  LoadOptions();
  bool allSelected = false;
  POINT_PTR ptOldStart{0, 0};
  POINT_PTR ptOldEnd{0, 0};

  try {
    Editor_GetSelStart(hwnd, POS_LOGICAL_W, &ptOldStart);
    Editor_GetSelEnd(hwnd, POS_LOGICAL_W, &ptOldEnd);

    UINT_PTR selSize = Editor_GetSelTextW(hwnd, 0, nullptr);
    if (selSize <= 1) {
      Editor_ExecCommand(hwnd, EEID_EDIT_SELECT_ALL);
      selSize = Editor_GetSelTextW(hwnd, 0, nullptr);
      allSelected = true;
    }

    if (selSize <= 1) {
      Editor_SetStatusW(hwnd, L"Document is empty.");
      return;
    }

    std::wstring selectedText(selSize, L'\0');
    Editor_GetSelTextW(hwnd, selSize, &selectedText[0]);
    selectedText.resize(selSize - 1);

    if (selectedText.empty()) {
      Editor_SetStatusW(hwnd, L"Document is empty.");
      return;
    }

    std::string utf8Text = utf16_to_utf8(selectedText);
    const size_t bomOffset = SkipUtf8Bom(utf8Text);
    std::string rawJson =
        (bomOffset > 0) ? utf8Text.substr(bomOffset) : utf8Text;

    std::string resultUtf8;
    const bool wantKeepComments =
        (commandId == IDM_JSON_MINIFY && m_options.minKeepComments);

    std::string topComments;
    if (wantKeepComments) {
      size_t i = 0;
      while (i < rawJson.length()) {
        if (std::isspace(static_cast<unsigned char>(rawJson[i]))) {
          ++i;
          continue;
        }
        if (rawJson[i] == '/' && i + 1 < rawJson.length() &&
            rawJson[i + 1] == '/') {
          size_t end = rawJson.find('\n', i + 2);
          if (end == std::string::npos)
            end = rawJson.length();
          topComments += rawJson.substr(i, end - i) + "\n";
          i = end;
        } else if (rawJson[i] == '/' && i + 1 < rawJson.length() &&
                   rawJson[i + 1] == '*') {
          size_t end = rawJson.find("*/", i + 2);
          if (end == std::string::npos) {
            topComments += rawJson.substr(i) + "\n";
            i = rawJson.length();
          } else {
            topComments += rawJson.substr(i, end + 2 - i) + "\n";
            i = end + 2;
          }
        } else {
          break;
        }
      }
    }

    std::string strictJson = ConvertJson5ToJson(rawJson);
    const int indentSize =
        m_options.formatUseSpaces ? m_options.formatSpaces : 1;
    const char indentChar = m_options.formatUseSpaces ? ' ' : '\t';

    JsonLineMode lineMode = JsonLineMode::kFormat;
    bool processedOk = false;
    try {
      if (commandId == IDM_JSON_SORT) {
        lineMode = JsonLineMode::kSort;
        nlohmann::json j =
            nlohmann::json::parse(strictJson, nullptr, true, true);
        resultUtf8 = j.dump(indentSize, indentChar);
        processedOk = true;
      } else if (commandId == IDM_JSON_FORMAT) {
        lineMode = JsonLineMode::kFormat;
        ojson oj = ojson::parse(strictJson, nullptr, true, true);
        resultUtf8 = oj.dump(indentSize, indentChar);
        processedOk = true;
      } else if (commandId == IDM_JSON_MINIFY) {
        lineMode = JsonLineMode::kMinify;
        ojson oj = ojson::parse(strictJson, nullptr, true, true);
        resultUtf8 = oj.dump();
        processedOk = true;
      } else {
        return;
      }
    } catch (const nlohmann::json::parse_error &) {
      if (ProcessJsonLines(rawJson, lineMode, resultUtf8)) {
        processedOk = true;
      } else {
        throw;
      }
    }

    if (!processedOk)
      return;

    if (wantKeepComments && !topComments.empty()) {
      resultUtf8 = topComments + resultUtf8;
    }

    std::string targetEol = "\r\n";
    if (m_options.eolMode == 1)
      targetEol = "\r\n";
    else if (m_options.eolMode == 2)
      targetEol = "\n";
    else {
      if (utf8Text.find("\r\n") != std::string::npos)
        targetEol = "\r\n";
      else if (utf8Text.find('\n') != std::string::npos)
        targetEol = "\n";
    }

    resultUtf8 = NormalizeWhitespaceAndEol(resultUtf8,
                                           m_options.formatKeepIndent,
                                           targetEol);

    Editor_InsertW(hwnd, utf8_to_utf16(resultUtf8).c_str());

    if (allSelected) {
      POINT_PTR pt = {0, 0};
      Editor_SetCaretPos(hwnd, POS_LOGICAL_W, &pt);
    }

    Editor_SetStatusW(hwnd, L"JSON processed successfully.");
  } catch (const nlohmann::json::parse_error &e) {
    if (allSelected) {
      Editor_SetCaretPos(hwnd, POS_LOGICAL_W, &ptOldStart);
      Editor_SetCaretPosEx(hwnd, POS_LOGICAL_W, &ptOldEnd, TRUE);
    }
    std::wstring errorMsg = L"JSON Parse Error: " + utf8_to_utf16(e.what());
    Editor_SetStatusW(hwnd, errorMsg.c_str());
  } catch (const std::exception &e) {
    if (allSelected) {
      Editor_SetCaretPos(hwnd, POS_LOGICAL_W, &ptOldStart);
      Editor_SetCaretPosEx(hwnd, POS_LOGICAL_W, &ptOldEnd, TRUE);
    }
    std::wstring errorMsg = L"JSTool Error: " + utf8_to_utf16(e.what());
    Editor_SetStatusW(hwnd, errorMsg.c_str());
  }
}

// --------------------------------------------------------------------------------
// 树视图导航与搜索
// --------------------------------------------------------------------------------

void MyCFrame::JumpToPath(HWND hwndView, const std::string &path) {
  if (hwndView == nullptr || !IsWindow(hwndView))
    return;

  if (path.empty() || path == "/") {
    POINT_PTR pt = {0, 0};
    Editor_SetCaretPos(hwndView, POS_LOGICAL_W, &pt);
    return;
  }

  std::wstring wText = ReadDocumentTextW(hwndView);
  if (wText.empty())
    return;

  SourceSpan span = LocateJsonPointer(wText, path, m_isJsonLines);
  if (!span.found) {
    Editor_SetStatusW(hwndView, L"Could not locate node in document.");
    return;
  }

  auto offsetToPoint = [&](size_t offset, POINT_PTR &pt) {
    pt.y = 0;
    pt.x = 0;
    const size_t limit = (std::min)(offset, wText.size());
    for (size_t k = 0; k < limit; ++k) {
      if (wText[k] == L'\n') {
        ++pt.y;
        pt.x = 0;
      } else if (wText[k] != L'\r') {
        ++pt.x;
      }
    }
  };

  POINT_PTR ptStart{0, 0};
  POINT_PTR ptEnd{0, 0};
  offsetToPoint(span.startOffset, ptStart);
  offsetToPoint(span.endOffset, ptEnd);

  Editor_SetCaretPos(hwndView, POS_LOGICAL_W, &ptStart);
  SNDMSG(hwndView, EE_SET_CARET_POS,
         MAKEWPARAM(POS_LOGICAL_W | POS_SCROLL_CENTER | POS_SCROLL_ALWAYS, TRUE),
         reinterpret_cast<LPARAM>(&ptEnd));
  Editor_Redraw(hwndView, TRUE);
}

void MyCFrame::SelectPathInTree(const std::string &pointerPath,
                                bool keepSearchFocus) {
  if (m_hTreeView == nullptr || !IsWindow(m_hTreeView))
    return;

  std::vector<std::string> prefixes;
  prefixes.push_back("");
  if (!pointerPath.empty() && pointerPath != "/") {
    size_t pos = (pointerPath[0] == '/') ? 1 : 0;
    while (pos <= pointerPath.size()) {
      size_t slash = pointerPath.find('/', pos);
      if (slash == std::string::npos) {
        prefixes.push_back(pointerPath);
        break;
      }
      prefixes.push_back(pointerPath.substr(0, slash));
      pos = slash + 1;
    }
  }

  HTREEITEM hItem = TreeView_GetRoot(m_hTreeView);
  for (size_t i = 1; i < prefixes.size() && hItem != nullptr; ++i) {
    TreeView_Expand(m_hTreeView, hItem, TVE_EXPAND);
    HTREEITEM hChild = TreeView_GetChild(m_hTreeView, hItem);
    HTREEITEM hNext = nullptr;
    while (hChild != nullptr) {
      TVITEMW tvi{};
      tvi.hItem = hChild;
      tvi.mask = TVIF_PARAM;
      if (TreeView_GetItem(m_hTreeView, &tvi)) {
        JsonNodeData *pItemData =
            reinterpret_cast<JsonNodeData *>(tvi.lParam);
        if (pItemData != nullptr && pItemData->path == prefixes[i]) {
          hNext = hChild;
          break;
        }
      }
      hChild = TreeView_GetNextSibling(m_hTreeView, hChild);
    }
    if (hNext == nullptr)
      break;
    hItem = hNext;
  }

  if (hItem != nullptr) {
    m_bProgrammaticSelect = keepSearchFocus;
    TreeView_SelectSetFirstVisible(m_hTreeView, hItem);
    TreeView_SelectItem(m_hTreeView, hItem);
    m_bProgrammaticSelect = false;
    if (keepSearchFocus && m_hWndLastView != nullptr &&
        IsWindow(m_hWndLastView)) {
      JumpToPath(m_hWndLastView, pointerPath);
    }
  }
}

void MyCFrame::ExecuteSearch(bool forceRefresh, bool backwards, bool navigate) {
  if (m_hSearchBox == nullptr || !IsWindow(m_hSearchBox) ||
      m_hTreeView == nullptr || !IsWindow(m_hTreeView)) {
    return;
  }

  if (HWND hParent = GetParent(m_hSearchBox)) {
    KillTimer(hParent, kSearchDebounceTimerId);
  }

  const int len = GetWindowTextLengthW(m_hSearchBox);
  if (len <= 0) {
    m_lastSearchQuery.clear();
    m_searchResults.clear();
    m_searchIndex = 0;
    SetSearchStatusText(L"");
    return;
  }

  std::wstring query(static_cast<size_t>(len) + 1, L'\0');
  GetWindowTextW(m_hSearchBox, &query[0], len + 1);
  query.resize(static_cast<size_t>(len));
  std::wstring queryLower = ToLowerW(query);

  if (!m_hasValidDoc) {
    SetSearchStatusText(L"0 / 0");
    return;
  }

  if (forceRefresh || queryLower != m_lastSearchQuery) {
    m_lastSearchQuery = queryLower;
    m_searchResults.clear();
    m_searchIndex = 0;
    CollectSearchMatches(m_jsonDoc, "", "", queryLower, m_searchResults);
  } else if (!m_searchResults.empty()) {
    if (backwards) {
      m_searchIndex = (m_searchIndex == 0) ? (m_searchResults.size() - 1)
                                           : (m_searchIndex - 1);
    } else {
      m_searchIndex = (m_searchIndex + 1) % m_searchResults.size();
    }
  }

  if (m_searchResults.empty()) {
    SetSearchStatusText(L"0 / 0");
    return;
  }

  wchar_t statusBuf[64];
  StringCchPrintfW(statusBuf, _countof(statusBuf), L"%zu / %zu",
                   m_searchIndex + 1, m_searchResults.size());
  SetSearchStatusText(statusBuf);

  if (navigate) {
    SelectPathInTree(m_searchResults[m_searchIndex], true);
  }
}

void MyCFrame::ShowTreeContextMenu(HWND hTree, POINT screenPt) {
  HTREEITEM hItem = TreeView_GetSelection(hTree);
  if (hItem == nullptr)
    return;

  TVITEMW tvi{};
  tvi.hItem = hItem;
  tvi.mask = TVIF_PARAM;
  if (!TreeView_GetItem(hTree, &tvi))
    return;
  JsonNodeData *pData = reinterpret_cast<JsonNodeData *>(tvi.lParam);

  HMENU hMenu = CreatePopupMenu();
  AppendMenuW(hMenu, MF_STRING | (pData != nullptr ? MF_ENABLED : MF_GRAYED),
              IDM_TV_COPY_KEY, L"Copy &Key");
  AppendMenuW(hMenu, MF_STRING | (pData != nullptr ? MF_ENABLED : MF_GRAYED),
              IDM_TV_COPY_VALUE, L"Copy &Value");
  AppendMenuW(hMenu, MF_STRING | (pData != nullptr ? MF_ENABLED : MF_GRAYED),
              IDM_TV_COPY_PATH, L"Copy JSON &Pointer");
  AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(hMenu, MF_STRING, IDM_TV_EXPAND_ALL, L"&Expand All");
  AppendMenuW(hMenu, MF_STRING, IDM_TV_COLLAPSE_ALL, L"&Collapse All");

  SetForegroundWindow(hTree);
  const int cmd =
      TrackPopupMenu(hMenu, TPM_LEFTALIGN | TPM_RIGHTBUTTON | TPM_RETURNCMD,
                     screenPt.x, screenPt.y, 0, hTree, nullptr);
  DestroyMenu(hMenu);

  if (cmd == IDM_TV_COPY_KEY && pData != nullptr) {
    CopyTextToClipboard(hTree, utf8_to_utf16(pData->displayKey));
  } else if (cmd == IDM_TV_COPY_PATH && pData != nullptr) {
    CopyTextToClipboard(
        hTree, utf8_to_utf16(pData->path.empty() ? "/" : pData->path));
  } else if (cmd == IDM_TV_COPY_VALUE && pData != nullptr) {
    try {
      const ojson &val =
          pData->path.empty() ? m_jsonDoc
                              : m_jsonDoc.at(ojson::json_pointer(pData->path));
      std::string out = val.is_string() ? val.get<std::string>() : val.dump(2);
      CopyTextToClipboard(hTree, utf8_to_utf16(out));
    } catch (...) {
    }
  } else if (cmd == IDM_TV_EXPAND_ALL) {
    size_t budget = kMaxExpandAllBudget;
    bool hitLimit = false;
    {
      RedrawGuard guard(hTree, nullptr);
      SetTreeExpandedRecursive(hTree, TreeView_GetRoot(hTree), TVE_EXPAND,
                               budget, hitLimit);
    }
    if (hitLimit && m_hWndLastView != nullptr && IsWindow(m_hWndLastView)) {
      Editor_SetStatusW(
          m_hWndLastView,
          L"Expand All capped at 5000 nodes to keep UI responsive.");
    }
  } else if (cmd == IDM_TV_COLLAPSE_ALL) {
    size_t budget = kMaxExpandAllBudget;
    bool hitLimit = false;
    RedrawGuard guard(hTree, nullptr);
    SetTreeExpandedRecursive(hTree, TreeView_GetRoot(hTree), TVE_COLLAPSE,
                             budget, hitLimit);
  }
}

void MyCFrame::UpdateTreeView(HWND hwndView) {
  if (m_hTreeView == nullptr || !IsWindow(m_hTreeView))
    return;
  if (hwndView == nullptr || !IsWindow(hwndView))
    return;
  if (m_bUpdating)
    return;

  m_hWndLastView = hwndView;
  m_isJsonLines = false;
  m_hasValidDoc = false;
  m_lastSearchQuery.clear();
  m_searchResults.clear();
  m_searchIndex = 0;
  SetSearchStatusText(L"");

  RedrawGuard guard(m_hTreeView, &m_bUpdating);
  TreeView_DeleteAllItems(m_hTreeView);

  std::wstring wText = ReadDocumentTextW(hwndView);
  while (!wText.empty() && (wText.back() == L'\n' || wText.back() == L'\r')) {
    wText.pop_back();
  }

  if (wText.empty()) {
    m_jsonDoc = ojson();
    TVINSERTSTRUCTW tvis{};
    tvis.hParent = TVI_ROOT;
    tvis.hInsertAfter = TVI_LAST;
    tvis.item.mask = TVIF_TEXT;
    tvis.item.pszText = const_cast<LPWSTR>(
        L"(Empty document - open or paste JSON, then click Refresh)");
    TreeView_InsertItem(m_hTreeView, &tvis);
    return;
  }

  try {
    std::string utf8Text = utf16_to_utf8(wText);
    const size_t bomOffset = SkipUtf8Bom(utf8Text);
    std::string rawJson =
        (bomOffset > 0) ? utf8Text.substr(bomOffset) : utf8Text;

    try {
      std::string strictJson = ConvertJson5ToJson(rawJson);
      m_jsonDoc = ojson::parse(strictJson, nullptr, true, true);
      m_isJsonLines = false;
    } catch (const nlohmann::json::parse_error &) {
      if (!TryParseJsonLines(rawJson, m_jsonDoc)) {
        throw;
      }
      m_isJsonLines = true;
    }

    m_hasValidDoc = true;
    InsertJsonNode(m_hTreeView, TVI_ROOT, "", m_jsonDoc, "", false);
    HTREEITEM hRoot = TreeView_GetRoot(m_hTreeView);
    if (hRoot != nullptr)
      TreeView_Expand(m_hTreeView, hRoot, TVE_EXPAND);
  } catch (const std::exception &e) {
    m_jsonDoc = ojson();
    m_hasValidDoc = false;
    std::wstring error = L"Parse Error: " + utf8_to_utf16(e.what());
    TVINSERTSTRUCTW tvis{};
    tvis.hParent = TVI_ROOT;
    tvis.hInsertAfter = TVI_LAST;
    tvis.item.mask = TVIF_TEXT;
    tvis.item.pszText = const_cast<LPWSTR>(error.c_str());
    TreeView_InsertItem(m_hTreeView, &tvis);
  }
}

void MyCFrame::ToggleTreeView(HWND hwndView) {
  if (m_hCustomBar != nullptr && IsWindow(m_hCustomBar)) {
    Editor_CustomBarClose(hwndView, m_nBarID);
    ResetCustomBarState();
    return;
  }

  static bool classRegistered = false;
  if (!classRegistered) {
    WNDCLASSEXW wcx{};
    wcx.cbSize = sizeof(wcx);
    wcx.lpfnWndProc = CustomBarProc;
    wcx.hInstance = EEGetInstanceHandle();
    wcx.lpszClassName = L"EmJSONTreeViewContainer";
    wcx.hbrBackground = nullptr;
    RegisterClassExW(&wcx);
    classRegistered = true;
  }

  INITCOMMONCONTROLSEX icex{};
  icex.dwSize = sizeof(icex);
  icex.dwICC = ICC_TREEVIEW_CLASSES;
  InitCommonControlsEx(&icex);

  HWND hContainer = CreateWindowExW(
      0, L"EmJSONTreeViewContainer", L"",
      WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 240, 400,
      hwndView, nullptr, EEGetInstanceHandle(), nullptr);
  if (hContainer == nullptr)
    return;

  m_hSearchBox = CreateWindowExW(
      WS_EX_CLIENTEDGE, L"EDIT", L"",
      WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_LEFT, 0, 0, 120, 24,
      hContainer, reinterpret_cast<HMENU>(IDC_TXT_SEARCH),
      EEGetInstanceHandle(), nullptr);

  m_hSearchStatus = CreateWindowExW(
      0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTER | SS_CENTERIMAGE,
      122, 0, 48, 24, hContainer,
      reinterpret_cast<HMENU>(IDC_LBL_SEARCH_STATUS), EEGetInstanceHandle(),
      nullptr);

  m_hBtnRefresh = CreateWindowExW(
      0, L"BUTTON", L"Refresh", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 172, 0,
      68, 24, hContainer, reinterpret_cast<HMENU>(IDC_REFRESH_BUTTON),
      EEGetInstanceHandle(), nullptr);

  m_hTreeView = CreateWindowExW(
      WS_EX_CLIENTEDGE, WC_TREEVIEWW, L"",
      WS_CHILD | WS_VISIBLE | TVS_HASLINES | TVS_HASBUTTONS | TVS_LINESATROOT |
          TVS_SHOWSELALWAYS | WS_HSCROLL | WS_VSCROLL,
      0, 26, 240, 374, hContainer, reinterpret_cast<HMENU>(IDC_TREE_VIEW),
      EEGetInstanceHandle(), nullptr);

  if (m_hSearchBox != nullptr) {
    SendMessageW(m_hSearchBox, EM_SETCUEBANNER, TRUE,
                 reinterpret_cast<LPARAM>(L"Search keys or values..."));
  }

  RefreshThemeAndDpi(hwndView);
  LayoutCustomBar(hContainer);

  SetWindowLongPtrW(hContainer, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));

  CUSTOM_BAR_INFO cbi{};
  cbi.cbSize = sizeof(cbi);
  cbi.iPos = CUSTOM_BAR_RIGHT;
  cbi.pszTitle = L"JSON TreeView";
  cbi.hwndClient = hContainer;

  m_nBarID = Editor_CustomBarOpen(hwndView, &cbi);
  if (m_nBarID > 0) {
    m_hCustomBar = cbi.hwndCustomBar;
    UpdateTreeView(hwndView);
  } else {
    DestroyWindow(hContainer);
    ResetCustomBarState();
  }
}

// --------------------------------------------------------------------------------
// Options 对话框
// --------------------------------------------------------------------------------

INT_PTR CALLBACK MyCFrame::OptionsDlgProc(HWND hwndDlg, UINT uMsg,
                                          WPARAM wParam, LPARAM lParam) {
  try {
    MyCFrame *pFrame = reinterpret_cast<MyCFrame *>(
        GetWindowLongPtrW(hwndDlg, GWLP_USERDATA));

    switch (uMsg) {
    case WM_INITDIALOG: {
      pFrame = reinterpret_cast<MyCFrame *>(lParam);
      SetWindowLongPtrW(hwndDlg, GWLP_USERDATA, lParam);
      if (pFrame != nullptr) {
        pFrame->LoadOptions();
        HWND host = pFrame->GetHostHwnd();
        if (host != nullptr && IsWindow(host)) {
          Editor_Info(host, EI_WM_INITDIALOG,
                      reinterpret_cast<LPARAM>(hwndDlg));
        }
        const EmJsonOptions &opt = pFrame->m_options;
        const int radioId = (opt.eolMode == 1)
                                ? IDC_RDO_EOL_WIN
                                : (opt.eolMode == 2 ? IDC_RDO_EOL_UNIX
                                                    : IDC_RDO_EOL_AUTO);
        CheckRadioButton(hwndDlg, IDC_RDO_EOL_AUTO, IDC_RDO_EOL_UNIX, radioId);
        CheckDlgButton(hwndDlg, IDC_CHK_MIN_KEEP_COMMENTS,
                       opt.minKeepComments ? BST_CHECKED : BST_UNCHECKED);
        CheckDlgButton(hwndDlg, IDC_CHK_FORMAT_USE_SPACES,
                       opt.formatUseSpaces ? BST_CHECKED : BST_UNCHECKED);
        SendDlgItemMessageW(hwndDlg, IDC_EDT_FORMAT_SPACES, EM_SETLIMITTEXT, 2,
                            0);
        SetDlgItemInt(hwndDlg, IDC_EDT_FORMAT_SPACES, opt.formatSpaces, FALSE);
        EnableWindow(GetDlgItem(hwndDlg, IDC_EDT_FORMAT_SPACES),
                     opt.formatUseSpaces ? TRUE : FALSE);
        CheckDlgButton(hwndDlg, IDC_CHK_FORMAT_KEEP_INDENT,
                       opt.formatKeepIndent ? BST_CHECKED : BST_UNCHECKED);
      }
      return TRUE;
    }
    case WM_CTLCOLORDLG:
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORBTN: {
      if (pFrame != nullptr) {
        HWND host = pFrame->GetHostHwnd();
        if (host != nullptr && IsWindow(host)) {
          LRESULT res = Editor_Info(host, EI_WM_CTLCOLOR, wParam);
          if (res != 0)
            return res;
        }
      }
      break;
    }
    case WM_COMMAND: {
      if (LOWORD(wParam) == IDC_CHK_FORMAT_USE_SPACES) {
        const bool checked =
            (IsDlgButtonChecked(hwndDlg, IDC_CHK_FORMAT_USE_SPACES) ==
             BST_CHECKED);
        EnableWindow(GetDlgItem(hwndDlg, IDC_EDT_FORMAT_SPACES),
                     checked ? TRUE : FALSE);
        return TRUE;
      }
      if (LOWORD(wParam) == IDOK && pFrame != nullptr) {
        BOOL translated = FALSE;
        const UINT spaces =
            GetDlgItemInt(hwndDlg, IDC_EDT_FORMAT_SPACES, &translated, FALSE);
        const bool useSpaces =
            (IsDlgButtonChecked(hwndDlg, IDC_CHK_FORMAT_USE_SPACES) ==
             BST_CHECKED);
        if (useSpaces && (!translated || spaces < 1 || spaces > 16)) {
          MessageBoxW(hwndDlg,
                      L"Indent spaces must be an integer between 1 and 16.",
                      L"JSTool Options", MB_OK | MB_ICONWARNING);
          SetFocus(GetDlgItem(hwndDlg, IDC_EDT_FORMAT_SPACES));
          return TRUE;
        }

        if (IsDlgButtonChecked(hwndDlg, IDC_RDO_EOL_WIN) == BST_CHECKED)
          pFrame->m_options.eolMode = 1;
        else if (IsDlgButtonChecked(hwndDlg, IDC_RDO_EOL_UNIX) == BST_CHECKED)
          pFrame->m_options.eolMode = 2;
        else
          pFrame->m_options.eolMode = 0;

        pFrame->m_options.minKeepComments =
            (IsDlgButtonChecked(hwndDlg, IDC_CHK_MIN_KEEP_COMMENTS) ==
             BST_CHECKED);
        pFrame->m_options.formatUseSpaces = useSpaces;
        if (useSpaces)
          pFrame->m_options.formatSpaces = static_cast<int>(spaces);
        pFrame->m_options.formatKeepIndent =
            (IsDlgButtonChecked(hwndDlg, IDC_CHK_FORMAT_KEEP_INDENT) ==
             BST_CHECKED);

        pFrame->SaveOptions();
        EndDialog(hwndDlg, IDOK);
        return TRUE;
      }
      if (LOWORD(wParam) == IDCANCEL) {
        EndDialog(hwndDlg, IDCANCEL);
        return TRUE;
      }
      break;
    }
    case WM_CLOSE:
      EndDialog(hwndDlg, IDCANCEL);
      return TRUE;
    }
  } catch (...) {
    return FALSE;
  }
  return FALSE;
}

bool MyCFrame::ShowOptionsDialog(HWND hwndParent) {
  return DialogBoxParamW(EEGetInstanceHandle(), MAKEINTRESOURCEW(IDD_OPTIONS),
                         hwndParent, OptionsDlgProc,
                         reinterpret_cast<LPARAM>(this)) == IDOK;
}

BOOL MyCFrame::SetProperties(HWND hwnd) {
  // Note: hwnd here is the Plug-ins Settings dialog, NOT an editor view.
  // Never overwrite m_hWndLastView with it.
  return ShowOptionsDialog(hwnd) ? TRUE : FALSE;
}

// --------------------------------------------------------------------------------
// 菜单与事件处理
// --------------------------------------------------------------------------------

void MyCFrame::OnCommand(HWND hwndView) {
  LoadOptions();
  m_hWndLastView = hwndView;
  SyncHostThemeAndDpi(hwndView);

  auto setIcon = [this](HMENU hTarget, UINT idOrPos, UINT lightId, UINT darkId,
                        bool byPos = false) {
    HBITMAP hBmp = GetMenuIcon(lightId, darkId);
    if (hBmp == nullptr)
      return;
    MENUITEMINFOW mii{};
    mii.cbSize = sizeof(mii);
    mii.fMask = MIIM_BITMAP;
    mii.hbmpItem = hBmp;
    SetMenuItemInfoW(hTarget, idOrPos, byPos ? TRUE : FALSE, &mii);
  };

  HMENU hMenu = CreatePopupMenu();
  AppendMenuW(hMenu, MF_STRING, IDM_JSON_FORMAT, L"JS&Format");
  AppendMenuW(hMenu, MF_STRING, IDM_JSON_SORT, L"JS&Sort");
  AppendMenuW(hMenu, MF_STRING, IDM_JSON_MINIFY, L"JS&Min");

  const bool treeOpen = (m_hCustomBar != nullptr && IsWindow(m_hCustomBar));
  AppendMenuW(hMenu, MF_STRING | (treeOpen ? MF_CHECKED : MF_UNCHECKED),
              IDM_JSON_TREE, L"JSON &TreeView");
  AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);

  AppendMenuW(hMenu, MF_STRING, IDM_TIMESTAMP, L"Timestamp / &Date");
  AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);

  // Hash Submenu
  HMENU hHashMenu = CreatePopupMenu();
  AppendMenuW(hHashMenu, MF_STRING, IDM_MD5, L"&MD5");
  AppendMenuW(hHashMenu, MF_STRING, IDM_SHA1, L"SHA-&1");
  AppendMenuW(hHashMenu, MF_STRING, IDM_SHA256, L"SHA-&256");
  AppendMenuW(hHashMenu, MF_STRING, IDM_SHA512, L"SHA-&512");
  const UINT hashPos = static_cast<UINT>(GetMenuItemCount(hMenu));
  AppendMenuW(hMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(hHashMenu), L"&Hash");
  AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);

  // Mime Tools Submenu
  HMENU hMimeMenu = CreatePopupMenu();
  AppendMenuW(hMimeMenu, MF_STRING, IDM_B64_ENCODE, L"Base64 &Encode");
  AppendMenuW(hMimeMenu, MF_STRING, IDM_B64_DECODE, L"Base64 &Decode");
  AppendMenuW(hMimeMenu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(hMimeMenu, MF_STRING, IDM_URL_ENCODE, L"&URL Encode");
  AppendMenuW(hMimeMenu, MF_STRING, IDM_URL_DECODE, L"URL De&code");
  AppendMenuW(hMimeMenu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(hMimeMenu, MF_STRING, IDM_HEX_ENCODE, L"&Hex Encode");
  AppendMenuW(hMimeMenu, MF_STRING, IDM_HEX_DECODE, L"Hex Dec&ode");
  AppendMenuW(hMimeMenu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(hMimeMenu, MF_STRING, IDM_HTML_ENCODE, L"HT&ML Encode");
  AppendMenuW(hMimeMenu, MF_STRING, IDM_HTML_DECODE, L"HTML Deco&de");
  AppendMenuW(hMimeMenu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(hMimeMenu, MF_STRING, IDM_QP_ENCODE, L"&QP Encode");
  AppendMenuW(hMimeMenu, MF_STRING, IDM_QP_DECODE, L"QP Decod&e");
  AppendMenuW(hMimeMenu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(hMimeMenu, MF_STRING, IDM_SAML_DECODE, L"&SAML Decode");
  const UINT mimePos = static_cast<UINT>(GetMenuItemCount(hMenu));
  AppendMenuW(hMenu, MF_POPUP, reinterpret_cast<UINT_PTR>(hMimeMenu),
              L"Mi&me Tools");
  AppendMenuW(hMenu, MF_SEPARATOR, 0, nullptr);

  AppendMenuW(hMenu, MF_STRING, IDM_OPTIONS, L"&Options...");

  setIcon(hMenu, IDM_JSON_FORMAT, IDI_MENU_FORMAT_LIGHT, IDI_MENU_FORMAT_DARK);
  setIcon(hMenu, IDM_JSON_SORT, IDI_MENU_SORT_LIGHT, IDI_MENU_SORT_DARK);
  setIcon(hMenu, IDM_JSON_MINIFY, IDI_MENU_MIN_LIGHT, IDI_MENU_MIN_DARK);
  setIcon(hMenu, IDM_JSON_TREE, IDI_MENU_TREE_LIGHT, IDI_MENU_TREE_DARK);
  setIcon(hMenu, IDM_TIMESTAMP, IDI_MENU_TIME_LIGHT, IDI_MENU_TIME_DARK);
  setIcon(hMenu, hashPos, IDI_MENU_HASH_LIGHT, IDI_MENU_HASH_DARK, true);
  setIcon(hMenu, mimePos, IDI_MENU_MIME_LIGHT, IDI_MENU_MIME_DARK, true);
  setIcon(hMenu, IDM_OPTIONS, IDI_MENU_OPTIONS_LIGHT, IDI_MENU_OPTIONS_DARK);

  setIcon(hMimeMenu, IDM_B64_ENCODE, IDI_MENU_B64_ENC_LIGHT, IDI_MENU_B64_ENC_DARK);
  setIcon(hMimeMenu, IDM_B64_DECODE, IDI_MENU_B64_DEC_LIGHT, IDI_MENU_B64_DEC_DARK);
  setIcon(hMimeMenu, IDM_URL_ENCODE, IDI_MENU_URL_ENC_LIGHT, IDI_MENU_URL_ENC_DARK);
  setIcon(hMimeMenu, IDM_URL_DECODE, IDI_MENU_URL_DEC_LIGHT, IDI_MENU_URL_DEC_DARK);
  setIcon(hMimeMenu, IDM_HEX_ENCODE, IDI_MENU_HEX_ENC_LIGHT, IDI_MENU_HEX_ENC_DARK);
  setIcon(hMimeMenu, IDM_HEX_DECODE, IDI_MENU_HEX_DEC_LIGHT, IDI_MENU_HEX_DEC_DARK);
  setIcon(hMimeMenu, IDM_HTML_ENCODE, IDI_MENU_HTML_ENC_LIGHT, IDI_MENU_HTML_ENC_DARK);
  setIcon(hMimeMenu, IDM_HTML_DECODE, IDI_MENU_HTML_DEC_LIGHT, IDI_MENU_HTML_DEC_DARK);
  setIcon(hMimeMenu, IDM_QP_ENCODE, IDI_MENU_QP_ENC_LIGHT, IDI_MENU_QP_ENC_DARK);
  setIcon(hMimeMenu, IDM_QP_DECODE, IDI_MENU_QP_DEC_LIGHT, IDI_MENU_QP_DEC_DARK);
  setIcon(hMimeMenu, IDM_SAML_DECODE, IDI_MENU_SAML_DEC_LIGHT, IDI_MENU_SAML_DEC_DARK);

  setIcon(hHashMenu, IDM_MD5, IDI_MENU_HASH_MD5_LIGHT, IDI_MENU_HASH_MD5_DARK);
  setIcon(hHashMenu, IDM_SHA1, IDI_MENU_HASH_SHA1_LIGHT, IDI_MENU_HASH_SHA1_DARK);
  setIcon(hHashMenu, IDM_SHA256, IDI_MENU_HASH_SHA256_LIGHT, IDI_MENU_HASH_SHA256_DARK);
  setIcon(hHashMenu, IDM_SHA512, IDI_MENU_HASH_SHA512_LIGHT, IDI_MENU_HASH_SHA512_DARK);

  POINT pt{};
  GetCursorPos(&pt);

  HWND hwndRoot = (hwndView != nullptr && IsWindow(hwndView))
                      ? GetAncestor(hwndView, GA_ROOT)
                      : nullptr;
  RECT rcRoot{};
  const bool hasRootRect =
      (hwndRoot != nullptr && GetWindowRect(hwndRoot, &rcRoot) != FALSE);
  RECT rcView{};
  const bool hasViewRect = (hwndView != nullptr && IsWindow(hwndView) &&
                            GetWindowRect(hwndView, &rcView) != FALSE);

  // If invoked by clicking a toolbar button inside the host frame, anchor
  // directly below that button (standard drop-down menu UX).
  bool hasToolbarBtn = false;
  RECT rcBtn{};
  HWND hUnder = WindowFromPoint(pt);
  if (hUnder != nullptr && hwndRoot != nullptr &&
      GetAncestor(hUnder, GA_ROOT) == hwndRoot) {
    wchar_t cls[64]{};
    if (GetClassNameW(hUnder, cls, static_cast<int>(_countof(cls))) > 0 &&
        lstrcmpiW(cls, L"ToolbarWindow32") == 0) {
      POINT ptClient = pt;
      ScreenToClient(hUnder, &ptClient);
      const LRESULT hit =
          SendMessageW(hUnder, TB_HITTEST, 0, reinterpret_cast<LPARAM>(&ptClient));
      if (hit >= 0 &&
          SendMessageW(hUnder, TB_GETITEMRECT, static_cast<WPARAM>(hit),
                       reinterpret_cast<LPARAM>(&rcBtn)) != FALSE) {
        MapWindowPoints(hUnder, nullptr, reinterpret_cast<LPPOINT>(&rcBtn), 2);
        hasToolbarBtn = true;
      }
    }
  }

  const IconUtils::PopupAnchor anchor = IconUtils::ResolvePopupMenuAnchor(
      pt.x, pt.y, hasToolbarBtn,
      {rcBtn.left, rcBtn.top, rcBtn.right, rcBtn.bottom}, hasRootRect,
      {rcRoot.left, rcRoot.top, rcRoot.right, rcRoot.bottom}, hasViewRect,
      {rcView.left, rcView.top, rcView.right, rcView.bottom}, ScaleDpi(24));

  TPMPARAMS tpm{};
  tpm.cbSize = sizeof(tpm);
  tpm.rcExclude = rcBtn;

  SetForegroundWindow(hwndView);
  const int selId = TrackPopupMenuEx(
      hMenu,
      TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON | TPM_RETURNCMD |
          TPM_VERTICAL,
      anchor.x, anchor.y, hwndView, anchor.use_exclude_rect ? &tpm : nullptr);
  DestroyMenu(hMenu);

  switch (selId) {
  case IDM_JSON_TREE:
    ToggleTreeView(hwndView);
    break;
  case IDM_OPTIONS:
    ShowOptionsDialog(hwndView);
    break;
  case IDM_B64_ENCODE:
    MimeTools::EncodeBase64(hwndView);
    break;
  case IDM_B64_DECODE:
    MimeTools::DecodeBase64(hwndView);
    break;
  case IDM_URL_ENCODE:
    MimeTools::EncodeUrl(hwndView);
    break;
  case IDM_URL_DECODE:
    MimeTools::DecodeUrl(hwndView);
    break;
  case IDM_HEX_ENCODE:
    MimeTools::EncodeHex(hwndView);
    break;
  case IDM_HEX_DECODE:
    MimeTools::DecodeHex(hwndView);
    break;
  case IDM_SAML_DECODE:
    MimeTools::DecodeSaml(hwndView);
    break;
  case IDM_HTML_ENCODE:
    MimeTools::EncodeHtml(hwndView);
    break;
  case IDM_HTML_DECODE:
    MimeTools::DecodeHtml(hwndView);
    break;
  case IDM_QP_ENCODE:
    MimeTools::EncodeQP(hwndView);
    break;
  case IDM_QP_DECODE:
    MimeTools::DecodeQP(hwndView);
    break;
  case IDM_MD5:
    MimeTools::HashMD5(hwndView);
    break;
  case IDM_SHA1:
    MimeTools::HashSHA1(hwndView);
    break;
  case IDM_SHA256:
    MimeTools::HashSHA256(hwndView);
    break;
  case IDM_SHA512:
    MimeTools::HashSHA512(hwndView);
    break;
  case IDM_TIMESTAMP:
    MimeTools::ConvertTimestamp(hwndView);
    break;
  case IDM_JSON_FORMAT:
  case IDM_JSON_SORT:
  case IDM_JSON_MINIFY:
    ProcessJson(hwndView, selId);
    break;
  default:
    break;
  }
}

void MyCFrame::OnEvents(HWND hwndView, UINT nEvent, LPARAM lParam) {
  if (nEvent & EVENT_CREATE_FRAME) {
    LoadOptions();
  } else if (nEvent & EVENT_CUSTOM_BAR_CLOSED) {
    const CUSTOM_BAR_CLOSE_INFO *pInfo =
        reinterpret_cast<const CUSTOM_BAR_CLOSE_INFO *>(lParam);
    if (pInfo != nullptr && pInfo->nID == m_nBarID) {
      ResetCustomBarState();
    }
  } else if (nEvent & EVENT_DOC_SEL_CHANGED) {
    m_hWndLastView = hwndView;
    if (m_hCustomBar != nullptr && IsWindow(m_hCustomBar)) {
      SetSearchStatusText(L"Outdated");
    }
  } else if (nEvent & EVENT_UI_CHANGED) {
    SyncHostThemeAndDpi(hwndView);
    if (m_hCustomBar != nullptr && IsWindow(m_hCustomBar)) {
      RefreshThemeAndDpi(hwndView);
      if (m_hTreeView != nullptr) {
        HWND hContainer = GetParent(m_hTreeView);
        if (hContainer != nullptr) {
          LayoutCustomBar(hContainer);
          InvalidateRect(hContainer, nullptr, TRUE);
        }
      }
    }
  } else if (nEvent & EVENT_CLOSE_FRAME) {
    CleanupResources();
  }
}

LRESULT CALLBACK MyCFrame::CustomBarProc(HWND hwnd, UINT uMsg, WPARAM wParam,
                                         LPARAM lParam) {
  try {
    MyCFrame *pFrame =
        reinterpret_cast<MyCFrame *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (uMsg) {
    case WM_COMMAND: {
      if (LOWORD(wParam) == IDC_REFRESH_BUTTON) {
        if (pFrame != nullptr && pFrame->m_hWndLastView != nullptr &&
            IsWindow(pFrame->m_hWndLastView)) {
          pFrame->UpdateTreeView(pFrame->m_hWndLastView);
        }
        return 0;
      }
      if (LOWORD(wParam) == IDC_TXT_SEARCH && HIWORD(wParam) == EN_CHANGE) {
        SetTimer(hwnd, kSearchDebounceTimerId, kSearchDebounceMs, nullptr);
        return 0;
      }
      break;
    }
    case WM_TIMER: {
      if (wParam == kSearchDebounceTimerId) {
        KillTimer(hwnd, kSearchDebounceTimerId);
        if (pFrame != nullptr) {
          pFrame->ExecuteSearch(true, false, true);
        }
        return 0;
      }
      break;
    }
    case WM_THEMECHANGED: {
      if (pFrame != nullptr) {
        HWND host = pFrame->GetHostHwnd();
        if (host != nullptr && IsWindow(host)) {
          Editor_Info(host, EI_WM_THEMECHANGED,
                      reinterpret_cast<LPARAM>(hwnd));
        }
        pFrame->RefreshThemeAndDpi(host);
        InvalidateRect(hwnd, nullptr, TRUE);
      }
      return 0;
    }
    case WM_DPICHANGED: {
      if (pFrame != nullptr) {
        pFrame->RefreshThemeAndDpi(pFrame->GetHostHwnd());
        pFrame->LayoutCustomBar(hwnd);
        InvalidateRect(hwnd, nullptr, TRUE);
      }
      return 0;
    }
    case WM_ERASEBKGND: {
      HDC hdc = reinterpret_cast<HDC>(wParam);
      RECT rc{};
      GetClientRect(hwnd, &rc);
      if (pFrame != nullptr && pFrame->m_hBarBrush != nullptr) {
        FillRect(hdc, &rc, pFrame->m_hBarBrush);
      } else {
        FillRect(hdc, &rc, reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1));
      }
      return 1;
    }
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT: {
      if (pFrame != nullptr && pFrame->m_hBarBrush != nullptr) {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        SetTextColor(hdc, pFrame->m_crBarText);
        SetBkColor(hdc, pFrame->m_crBarBack);
        return reinterpret_cast<LRESULT>(pFrame->m_hBarBrush);
      }
      break;
    }
    case WM_SIZE: {
      if (pFrame != nullptr) {
        pFrame->LayoutCustomBar(hwnd);
      }
      return 0;
    }
    case WM_CONTEXTMENU: {
      if (pFrame != nullptr &&
          reinterpret_cast<HWND>(wParam) == pFrame->m_hTreeView) {
        POINT pt{GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam)};
        if (pt.x == -1 && pt.y == -1) {
          HTREEITEM hSel = TreeView_GetSelection(pFrame->m_hTreeView);
          RECT rcItem{};
          if (hSel != nullptr &&
              TreeView_GetItemRect(pFrame->m_hTreeView, hSel, &rcItem, TRUE)) {
            pt.x = rcItem.left;
            pt.y = rcItem.bottom;
          } else {
            pt.x = 0;
            pt.y = 0;
          }
          ClientToScreen(pFrame->m_hTreeView, &pt);
        }
        pFrame->ShowTreeContextMenu(pFrame->m_hTreeView, pt);
        return 0;
      }
      break;
    }
    case WM_NOTIFY: {
      LPNMHDR lpnmhdr = reinterpret_cast<LPNMHDR>(lParam);
      if (lpnmhdr != nullptr && lpnmhdr->idFrom == IDC_TREE_VIEW) {
        if (lpnmhdr->code == TVN_ITEMEXPANDINGW) {
          LPNMTREEVIEWW pnmtv = reinterpret_cast<LPNMTREEVIEWW>(lParam);
          if (pnmtv->action == TVE_EXPAND && pFrame != nullptr) {
            HTREEITEM hItem = pnmtv->itemNew.hItem;
            HWND hTree = lpnmhdr->hwndFrom;
            if (TreeView_GetChild(hTree, hItem) == nullptr) {
              TVITEMW tvi{};
              tvi.hItem = hItem;
              tvi.mask = TVIF_PARAM;
              if (TreeView_GetItem(hTree, &tvi)) {
                JsonNodeData *pData =
                    reinterpret_cast<JsonNodeData *>(tvi.lParam);
                if (pData != nullptr) {
                  try {
                    const ojson &val =
                        pData->path.empty()
                            ? pFrame->m_jsonDoc
                            : pFrame->m_jsonDoc.at(
                                  ojson::json_pointer(pData->path));
                    RedrawGuard guard(hTree, nullptr);
                    if (val.is_object()) {
                      for (auto &el : val.items()) {
                        InsertJsonNode(hTree, hItem, el.key(), el.value(),
                                       pData->path, false);
                      }
                    } else if (val.is_array()) {
                      for (size_t i = 0; i < val.size(); ++i) {
                        InsertJsonNode(hTree, hItem, std::to_string(i), val[i],
                                       pData->path, true);
                      }
                    }
                  } catch (...) {
                  }
                }
              }
            }
          }
        } else if (lpnmhdr->code == TVN_DELETEITEMW) {
          LPNMTREEVIEWW pnmtv = reinterpret_cast<LPNMTREEVIEWW>(lParam);
          JsonNodeData *pData =
              reinterpret_cast<JsonNodeData *>(pnmtv->itemOld.lParam);
          delete pData;
        } else if (lpnmhdr->code == NM_RCLICK) {
          POINT pt{};
          GetCursorPos(&pt);
          TVHITTESTINFO ht{};
          ht.pt = pt;
          ScreenToClient(lpnmhdr->hwndFrom, &ht.pt);
          HTREEITEM hHit = TreeView_HitTest(lpnmhdr->hwndFrom, &ht);
          if (hHit != nullptr) {
            TreeView_SelectItem(lpnmhdr->hwndFrom, hHit);
          }
          return 0;
        } else if (lpnmhdr->code == TVN_SELCHANGEDW && pFrame != nullptr &&
                   !pFrame->m_bProgrammaticSelect) {
          LPNMTREEVIEWW pnmtv = reinterpret_cast<LPNMTREEVIEWW>(lParam);
          JsonNodeData *pData =
              reinterpret_cast<JsonNodeData *>(pnmtv->itemNew.lParam);
          if (pData != nullptr && pFrame->m_hWndLastView != nullptr &&
              IsWindow(pFrame->m_hWndLastView)) {
            pFrame->JumpToPath(pFrame->m_hWndLastView, pData->path);
          }
        }
      }
      return 0;
    }
    }
  } catch (const std::exception &e) {
    MyCFrame *pFrame =
        reinterpret_cast<MyCFrame *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (pFrame != nullptr) {
      HWND host = pFrame->GetHostHwnd();
      if (host != nullptr && IsWindow(host)) {
        std::wstring msg = L"JSTool Error: " + utf8_to_utf16(e.what());
        Editor_SetStatusW(host, msg.c_str());
      }
    }
    return 0;
  } catch (...) {
    return 0;
  }
  return DefWindowProcW(hwnd, uMsg, wParam, lParam);
}
