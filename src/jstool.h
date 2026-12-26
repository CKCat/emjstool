#pragma once

#include "json_stream.h"
#include "plugin_options.h"
#include "resource.h"
#include "ui_theme_utils.h"
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <imm.h>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "imm32.lib")

#ifdef _DEBUG
#define VERIFY(f) _ASSERTE(f)
#else
#define VERIFY(f) ((void)(f))
#endif
#define ETL_FRAME_CLASS_NAME MyCFrame
#include "etlframe.h"

class MyCFrame : public CETLFrame<MyCFrame> {
public:
  enum {
    _IDS_NAME = IDS_NAME,
    _IDS_MENU = IDS_NAME,
    _IDS_STATUS = IDS_NAME,
    _IDS_VER = 0,
    _USE_LOC_DLL = 0,
    _IDB_BITMAP = IDB_TOOLBAR_16_DEFAULT,
    _IDB_16C_24 = IDB_TOOLBAR_24_DEFAULT,
    _IDB_TRUE_16_DEFAULT = IDB_TOOLBAR_16_DEFAULT,
    _IDB_TRUE_16_HOT = IDB_TOOLBAR_16_HOT,
    _IDB_TRUE_16_BW = IDB_TOOLBAR_16_BW,
    _IDB_TRUE_24_DEFAULT = IDB_TOOLBAR_24_DEFAULT,
    _IDB_TRUE_24_HOT = IDB_TOOLBAR_24_HOT,
    _IDB_TRUE_24_BW = IDB_TOOLBAR_24_BW,
    _MASK_TRUE_COLOR = RGB(0, 0, 0),
    _ALLOW_OPEN_SAME_GROUP = 0,
    _ALLOW_MULTIPLE_INSTANCES = 0,
    _MAX_EE_VERSION = 0,
    _MIN_EE_VERSION = 0,
    _SUPPORT_EE_PRO = 0,
    _SUPPORT_EE_STD = 0
  };

  MyCFrame();
  ~MyCFrame();

  void OnCommand(HWND hwnd);
  void OnEvents(HWND hwnd, UINT nEvent, LPARAM lParam);

  static LRESULT CALLBACK CustomBarProc(HWND hwnd, UINT uMsg, WPARAM wParam,
                                        LPARAM lParam);
  static INT_PTR CALLBACK OptionsDlgProc(HWND hwndDlg, UINT uMsg, WPARAM wParam,
                                         LPARAM lParam);

  BOOL QueryStatus(HWND hwnd, LPBOOL pbChecked) noexcept {
    (void)hwnd;
    if (pbChecked != nullptr) {
      *pbChecked =
          (m_hCustomBar != nullptr && IsWindow(m_hCustomBar)) ? TRUE : FALSE;
    }
    return TRUE;
  }

  BOOL DisableAutoComplete(HWND hwnd) noexcept {
    (void)hwnd;
    return FALSE;
  }
  BOOL UseDroppedFiles(HWND hwnd) noexcept {
    (void)hwnd;
    return FALSE;
  }
  BOOL QueryUninstall(HWND hwnd) noexcept {
    (void)hwnd;
    return FALSE;
  }
  BOOL SetUninstall(HWND hwnd, LPTSTR command, LPTSTR param) noexcept {
    (void)hwnd;
    (void)command;
    (void)param;
    return UNINSTALL_SIMPLE_DELETE;
  }
  BOOL QueryProperties(HWND hwnd) noexcept {
    (void)hwnd;
    return TRUE;
  }
  BOOL SetProperties(HWND hwnd);
  BOOL PreTranslateMessage(HWND hwnd, MSG *pMsg);
  LRESULT UserMessage(HWND hwnd, WPARAM wParam, LPARAM lParam) noexcept {
    (void)hwnd;
    (void)wParam;
    (void)lParam;
    return 0;
  }

private:
  HWND m_hCustomBar = nullptr;
  HWND m_hTreeView = nullptr;
  HWND m_hSearchBox = nullptr;
  HWND m_hBtnClear = nullptr;
  HWND m_hBtnPrev = nullptr;
  HWND m_hBtnNext = nullptr;
  HWND m_hBtnRefresh = nullptr;
  HWND m_hSearchStatus = nullptr;
  HWND m_hWndLastView = nullptr;
  UINT m_nBarID = 0;
  bool m_bUpdating = false;
  bool m_bProgrammaticSelect = false;
  bool m_hasValidDoc = false;
  bool m_docOutdated = false;
  bool m_pendingDocSync = false;
  bool m_bOptionsLoaded = false;
  bool m_frameCounted = false;

  PluginOptions m_options;
  JsonTreeArena m_treeArena;
  std::wstring m_cachedDocW;
  std::vector<size_t> m_cachedLineStarts;

  // Search state (node indices into m_treeArena)
  std::wstring m_lastSearchQuery;
  std::vector<uint32_t> m_searchResults;
  size_t m_searchIndex = 0;

  // DPI, Theme & cached GDI resources
  UINT m_nDpi = 96;
  bool m_isVeryDark = false;
  bool m_highContrast = false;
  UINT m_cachedIconDpi = 0;
  bool m_cachedIconDark = false;
  HFONT m_hUiFont = nullptr;
  HBRUSH m_hBarBrush = nullptr;
  COLORREF m_crBarBack = RGB(255, 255, 255);
  COLORREF m_crBarText = RGB(0, 0, 0);
  UiTheme::BarPalette m_barPalette{};
  std::wstring m_lastParseError;
  std::unordered_map<UINT, HBITMAP> m_menuIconCache;

  int ScaleDpi(int px) const noexcept { return MulDiv(px, (int)m_nDpi, 96); }
  HWND GetHostHwnd() const noexcept;
  void ClearDocCache() noexcept;
  void ResetCustomBarState() noexcept;
  void ReleaseFrameResources() noexcept;
  bool IsImeComposing(HWND hwnd) const;
  bool QueryHighContrast() const noexcept;
  static LRESULT CALLBACK SearchBoxSubclassProc(HWND hWnd, UINT uMsg,
                                                WPARAM wParam, LPARAM lParam,
                                                UINT_PTR uIdSubclass,
                                                DWORD_PTR dwRefData);
  void LoadOptions();
  void SaveOptions();
  void SyncHostThemeAndDpi(HWND hwndView);
  void ClearMenuIconCache() noexcept;
  void RefreshThemeAndDpi(HWND hwndView);
  void RecreateUiFont();
  void LayoutCustomBar(HWND hContainer);
  void CleanupResources() noexcept;
  HBITMAP GetMenuIcon(UINT lightIconId, UINT darkIconId);

  void ToggleTreeView(HWND hwndView);
  void ScheduleTreeViewSync();
  void UpdateTreeView(HWND hwndView, bool isAutoSync = false);
  void ProcessJson(HWND hwndView, int commandId);
  void JumpToPath(HWND hwndView, const std::string &path);
  void ExecuteSearch(bool forceRefresh, bool backwards, bool navigate);
  void SelectNodeInTree(uint32_t targetNodeIdx, bool keepSearchFocus);
  void ShowTreeContextMenu(HWND hTree, POINT screenPt);
  void SetSearchStatusText(const wchar_t *text);
  bool ShowOptionsDialog(HWND hwndParent);
};
