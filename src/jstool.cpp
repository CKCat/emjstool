#include "jstool.h"
#include "hash_utils.h"
#include "icon_utils.h"
#include "json_locator.h"
#include "json_stream.h"
#include "mimetools.h"
#include "string_utils.h"
#include "time_utils.h"
#include <algorithm>
#include <atomic>
#include <cctype>
#include <commctrl.h>
#include <cwctype>
#include <exception>
#include <memory>
#include <strsafe.h>
#include <uxtheme.h>
#include <vector>

#pragma comment(lib, "uxtheme.lib")
#pragma comment(lib, "comctl32.lib")

_ETL_IMPLEMENT

namespace {

constexpr UINT_PTR kSearchDebounceTimerId = 1;
constexpr UINT kSearchDebounceMs = 150;
constexpr UINT kLargeTreeSearchDebounceMs = 250;
constexpr UINT_PTR kDocSyncTimerId = 2;
constexpr UINT kDocSyncDebounceMs = 80;
constexpr UINT WM_APP_SEARCH_DONE = WM_APP + 101;
constexpr UINT WM_APP_PARSE_DONE = WM_APP + 102;
constexpr size_t kAsyncSearchNodeThreshold = 2000;
constexpr uint64_t kMaxDiskFastReadBytes = 128ull * 1024ull * 1024ull;
constexpr uint64_t kAsyncParseByteThreshold = 128ull * 1024ull;
constexpr size_t kAsyncParseCharThreshold = 128u * 1024u;
constexpr uint32_t kTreeChunkThreshold = 1000;
constexpr uint32_t kTreeChunkSize = 500;
constexpr size_t kMaxCachedDocArenas = 4;
constexpr size_t kMaxExpandAllBudget = 5000;
constexpr size_t kMaxAutoSyncDocChars = 4u * 1024u * 1024u; // 8 MB UTF-16
constexpr size_t kMaxFallbackLocateChars = 4u * 1024u * 1024u; // 8 MB UTF-16
constexpr wchar_t kTreeViewClassName[] = L"EmJSONTreeViewContainer";

std::atomic<int> s_liveFrames{0};
bool s_treeClassRegistered = false;

struct MenuDeleter {
  void operator()(HMENU hMenu) const noexcept {
    if (hMenu != nullptr)
      DestroyMenu(hMenu);
  }
};
using ScopedMenu = std::unique_ptr<HMENU__, MenuDeleter>;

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

void CleanStringW(wchar_t *sz) noexcept {
  if (sz == nullptr)
    return;
  while (*sz) {
    if (*sz == L'\r' || *sz == L'\n' || *sz == L'\t')
      *sz = L' ';
    ++sz;
  }
}

void InsertJsonNode(HWND hTreeView, HTREEITEM hParent,
                    const JsonTreeArena &arena, uint32_t nodeIdx,
                    std::vector<HTREEITEM> *nodeToItem) {
  if (nodeIdx >= arena.NodeCount())
    return;
  const JsonTreeNode &node = arena.Node(nodeIdx);
  std::wstring label = utf8_to_utf16(arena.FormatNodeLabelUtf8(nodeIdx));
  if (!label.empty())
    CleanStringW(&label[0]);

  TVINSERTSTRUCTW tvis{};
  tvis.hParent = hParent;
  tvis.hInsertAfter = TVI_LAST;
  tvis.item.mask = TVIF_TEXT | TVIF_PARAM | TVIF_CHILDREN;
  // Store (nodeIdx + 1) so lParam == 0 stays reserved for empty/error nodes.
  tvis.item.lParam = static_cast<LPARAM>(nodeIdx) + 1;
  tvis.item.pszText = const_cast<LPWSTR>(label.c_str());
  tvis.item.cChildren =
      ((node.kind == JsonNodeKind::kObject ||
        node.kind == JsonNodeKind::kArray) &&
       node.childCount > 0)
          ? 1
          : 0;

  HTREEITEM hItem = TreeView_InsertItem(hTreeView, &tvis);
  if (hItem != nullptr && nodeToItem != nullptr &&
      nodeIdx < nodeToItem->size()) {
    (*nodeToItem)[nodeIdx] = hItem;
  }
}

void AdvanceOffsetToPoint(const std::wstring &text, size_t fromOffset,
                          size_t toOffset, POINT_PTR &pt) noexcept {
  const size_t limit = (std::min)(toOffset, text.size());
  for (size_t k = fromOffset; k < limit; ++k) {
    const wchar_t c = text[k];
    if (c == L'\r') {
      if (k + 1 < limit && text[k + 1] == L'\n')
        ++k;
      ++pt.y;
      pt.x = 0;
    } else if (c == L'\n') {
      ++pt.y;
      pt.x = 0;
    } else {
      ++pt.x;
    }
  }
}

bool IsWhitespaceOnlyW(const std::wstring &s) noexcept {
  for (wchar_t c : s) {
    if (!iswspace(c))
      return false;
  }
  return true;
}

std::wstring ReadDocumentTextW(HWND hwndView, size_t maxChars = 0,
                               bool *exceededLimit = nullptr) {
  if (exceededLimit != nullptr)
    *exceededLimit = false;
  if (hwndView == nullptr || !IsWindow(hwndView))
    return {};

  const UINT_PTR lineCount = Editor_GetLines(hwndView, POS_LOGICAL_W);
  if (lineCount == 0)
    return {};

  std::wstring out;
  out.reserve((std::min<size_t>)(lineCount * 64, 8u * 1024u * 1024u));
  std::vector<wchar_t> lineBuf(4096);

  GET_LINE_INFO gli{};
  gli.flags = FLAG_LOGICAL | FLAG_WITH_CRLF;

  for (UINT_PTR y = 0; y < lineCount; ++y) {
    gli.yLine = y;
    gli.cch = lineBuf.size();
    UINT_PTR req = Editor_GetLineW(hwndView, &gli, lineBuf.data());
    if (req <= 1)
      continue;
    if (maxChars > 0 &&
        (req - 1 > maxChars || out.size() > maxChars - (req - 1))) {
      if (exceededLimit != nullptr)
        *exceededLimit = true;
      return {};
    }
    if (req > lineBuf.size()) {
      lineBuf.resize(req);
      gli.cch = req;
      req = Editor_GetLineW(hwndView, &gli, lineBuf.data());
      if (req <= 1)
        continue;
    }
    const UINT_PTR copyLen = (std::min)(req, lineBuf.size()) - 1;
    out.append(lineBuf.data(), copyLen);
  }
  return out;
}

std::wstring TryGetDocumentFilePath(HWND hwndView) {
  if (hwndView == nullptr || !IsWindow(hwndView))
    return {};
  std::vector<wchar_t> buf(4096, L'\0');
  STRING_BUF sb{};
  sb.pBuf = buf.data();
  sb.cchBuf = static_cast<UINT>(buf.size());
  Editor_Info(hwndView, EI_GET_FILE_NAME_EX, reinterpret_cast<LPARAM>(&sb));
  if (buf[0] != L'\0') {
    return std::wstring(buf.data());
  }
  wchar_t shortBuf[MAX_PATH]{};
  Editor_Info(hwndView, EI_GET_FILE_NAMEW, reinterpret_cast<LPARAM>(shortBuf));
  if (shortBuf[0] != L'\0') {
    return std::wstring(shortBuf);
  }
  return {};
}

bool TryQueryFileSize(const std::wstring &path, uint64_t &outSize) noexcept {
  outSize = 0;
  if (path.empty())
    return false;
  WIN32_FILE_ATTRIBUTE_DATA fad{};
  if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
    return false;
  }
  if ((fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
    return false;
  }
  ULARGE_INTEGER li{};
  li.LowPart = fad.nFileSizeLow;
  li.HighPart = fad.nFileSizeHigh;
  outSize = li.QuadPart;
  return true;
}

bool ReadUtf8FileDirect(const std::wstring &path, bool stripBom,
                        std::string &outUtf8,
                        const std::atomic<uint64_t> *cancelGen,
                        uint64_t expectedGen) {
  outUtf8.clear();
  if (path.empty())
    return false;
  if (cancelGen != nullptr &&
      cancelGen->load(std::memory_order_acquire) != expectedGen) {
    return false;
  }

  HANDLE hFile = CreateFileW(
      path.c_str(), GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
  if (hFile == INVALID_HANDLE_VALUE) {
    return false;
  }

  LARGE_INTEGER liSize{};
  if (!GetFileSizeEx(hFile, &liSize) || liSize.QuadPart < 0 ||
      static_cast<uint64_t>(liSize.QuadPart) > kMaxDiskFastReadBytes) {
    CloseHandle(hFile);
    return false;
  }

  const size_t totalBytes = static_cast<size_t>(liSize.QuadPart);
  outUtf8.resize(totalBytes);
  size_t offset = 0;
  constexpr DWORD kChunk = 1024u * 1024u;
  bool ok = true;
  while (offset < totalBytes) {
    if (cancelGen != nullptr &&
        cancelGen->load(std::memory_order_acquire) != expectedGen) {
      ok = false;
      break;
    }
    const DWORD toRead =
        static_cast<DWORD>((std::min<size_t>)(totalBytes - offset, kChunk));
    DWORD readBytes = 0;
    if (!ReadFile(hFile, &outUtf8[offset], toRead, &readBytes, nullptr) ||
        readBytes == 0) {
      ok = false;
      break;
    }
    offset += readBytes;
  }
  CloseHandle(hFile);

  if (!ok) {
    outUtf8.clear();
    return false;
  }
  outUtf8.resize(offset);
  if (stripBom && outUtf8.size() >= 3 &&
      static_cast<unsigned char>(outUtf8[0]) == 0xEF &&
      static_cast<unsigned char>(outUtf8[1]) == 0xBB &&
      static_cast<unsigned char>(outUtf8[2]) == 0xBF) {
    outUtf8.erase(0, 3);
  }
  return true;
}

bool IsWhitespaceOnlyUtf8(std::string_view s) noexcept {
  for (unsigned char c : s) {
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n' && c != '\v' &&
        c != '\f') {
      return false;
    }
  }
  return true;
}

void CopyTextToClipboard(HWND hwndOwner, const std::wstring &text) {
  if (!OpenClipboard(hwndOwner))
    return;
  EmptyClipboard();
  const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
  HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
  if (hMem != nullptr) {
    void *ptr = GlobalLock(hMem);
    bool ok = false;
    if (ptr != nullptr) {
      memcpy(ptr, text.c_str(), bytes);
      GlobalUnlock(hMem);
      ok = (SetClipboardData(CF_UNICODETEXT, hMem) != nullptr);
    }
    if (!ok) {
      GlobalFree(hMem);
    }
  }
  CloseClipboard();
}

void SetTreeExpandedIterative(HWND hTree, HTREEITEM hRoot, UINT action,
                              size_t maxBudget, bool &hitLimit) {
  hitLimit = false;
  if (hRoot == nullptr)
    return;
  std::vector<HTREEITEM> stack;
  stack.push_back(hRoot);
  size_t remaining = maxBudget;

  while (!stack.empty()) {
    HTREEITEM hItem = stack.back();
    stack.pop_back();

    if (action == TVE_EXPAND) {
      if (remaining == 0) {
        hitLimit = true;
        return;
      }
      --remaining;
    }

    TreeView_Expand(hTree, hItem, action);

    HTREEITEM hNext = TreeView_GetNextSibling(hTree, hItem);
    if (hNext != nullptr) {
      stack.push_back(hNext);
    }
    HTREEITEM hChild = TreeView_GetChild(hTree, hItem);
    if (hChild != nullptr) {
      stack.push_back(hChild);
    }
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

MyCFrame::MyCFrame() : m_frameCounted(true) {
  s_liveFrames.fetch_add(1, std::memory_order_relaxed);
}

MyCFrame::~MyCFrame() { ReleaseFrameResources(); }

HWND MyCFrame::GetHostHwnd() const noexcept {
  if (m_hWndLastView != nullptr && IsWindow(m_hWndLastView))
    return m_hWndLastView;
  if (m_hWnd != nullptr && IsWindow(m_hWnd))
    return m_hWnd;
  return nullptr;
}

constexpr UINT_PTR kSearchSubclassId = 1;
constexpr wchar_t kSearchCueText[] = L"Search keys or values...";

void MyCFrame::EnsureBgWorkerStarted() {
  if (!m_bgState) {
    m_bgState = std::make_shared<BgWorkerState>();
  }
  if (m_bgWorker.joinable()) {
    return;
  }
  std::shared_ptr<BgWorkerState> state = m_bgState;
  m_bgWorker = std::thread([state]() {
    for (;;) {
      bool isParseJob = false;
      HWND hwnd = nullptr;

      // Parse fields
      uint64_t parseGen = 0;
      HEEDOC parseDoc = nullptr;
      std::wstring filePath;
      std::wstring docTextW;
      bool stripBom = false;
      bool allowJson5 = true;
      bool isAutoSync = false;
      bool closeIfNonJson = false;
      bool hasSearchQuery = false;

      // Search fields
      uint64_t searchGen = 0;
      std::shared_ptr<const JsonTreeArena> arena;
      std::string queryUtf8;
      std::wstring queryW;
      bool navigate = false;

      {
        std::unique_lock<std::mutex> lock(state->mtx);
        state->cv.wait(lock, [&]() {
          return state->stop || state->hasPendingParse || state->hasPendingJob;
        });
        if (state->stop) {
          return;
        }
        hwnd = state->notifyHwnd;
        if (state->hasPendingParse) {
          isParseJob = true;
          parseGen = state->pendingParseGen;
          parseDoc = state->pendingParseDoc;
          filePath = std::move(state->pendingFilePath);
          docTextW = std::move(state->pendingDocTextW);
          stripBom = state->pendingStripBom;
          allowJson5 = state->pendingAllowJson5;
          isAutoSync = state->pendingIsAutoSync;
          closeIfNonJson = state->pendingCloseIfNonJson;
          hasSearchQuery = state->pendingHasSearchQuery;
          state->hasPendingParse = false;
        } else {
          searchGen = state->pendingGen;
          arena = std::move(state->pendingArena);
          queryUtf8 = std::move(state->pendingQueryUtf8);
          queryW = std::move(state->pendingQueryW);
          navigate = state->pendingNavigate;
          state->hasPendingJob = false;
        }
      }

      if (hwnd == nullptr) {
        continue;
      }

      if (isParseJob) {
        if (state->parseGen.load(std::memory_order_acquire) != parseGen) {
          continue;
        }
        std::string utf8;
        bool readOk = true;
        std::wstring errW;
        if (!filePath.empty()) {
          readOk = ReadUtf8FileDirect(filePath, stripBom, utf8,
                                      &state->parseGen, parseGen);
          if (!readOk) {
            errW = L"Failed to read file from disk.";
          }
        } else {
          readOk = TryUtf16ToUtf8(docTextW, utf8);
          docTextW.clear();
          docTextW.shrink_to_fit();
          if (!readOk) {
            errW = L"Document too large or encoding conversion failed.";
          }
        }
        if (state->parseGen.load(std::memory_order_acquire) != parseGen) {
          continue;
        }

        bool isEmpty = false;
        bool parseOk = false;
        std::shared_ptr<JsonTreeArena> parsedArena;
        if (readOk) {
          if (IsWhitespaceOnlyUtf8(utf8)) {
            isEmpty = true;
          } else {
            parsedArena = std::make_shared<JsonTreeArena>();
            std::string errUtf8;
            parseOk = parsedArena->Parse(utf8, allowJson5, errUtf8,
                                         &state->parseGen, parseGen);
            if (!parseOk) {
              parsedArena.reset();
              errW = utf8_to_utf16(errUtf8);
            }
          }
        }
        if (state->parseGen.load(std::memory_order_acquire) != parseGen) {
          continue;
        }

        {
          std::lock_guard<std::mutex> lock(state->mtx);
          if (state->stop || state->notifyHwnd != hwnd ||
              state->parseGen.load(std::memory_order_acquire) != parseGen) {
            continue;
          }
          state->hasParseResult = true;
          state->parseResultGen = parseGen;
          state->parseResultDoc = parseDoc;
          state->parseIsEmpty = isEmpty;
          state->parseOk = parseOk;
          state->parseArena = std::move(parsedArena);
          state->parseError = std::move(errW);
          state->parseIsAutoSync = isAutoSync;
          state->parseCloseIfNonJson = closeIfNonJson;
          state->parseHasSearchQuery = hasSearchQuery;
          PostMessageW(hwnd, WM_APP_PARSE_DONE, 0, 0);
        }
        continue;
      }

      if (!arena ||
          state->searchGen.load(std::memory_order_acquire) != searchGen) {
        continue;
      }

      std::vector<uint32_t> hits;
      const bool completed =
          arena->SearchNodes(queryUtf8, hits, &state->searchGen, searchGen);
      if (!completed ||
          state->searchGen.load(std::memory_order_acquire) != searchGen) {
        continue;
      }

      {
        std::lock_guard<std::mutex> lock(state->mtx);
        if (state->stop || state->notifyHwnd != hwnd ||
            state->searchGen.load(std::memory_order_acquire) != searchGen) {
          continue;
        }
        state->hasResult = true;
        state->resultGen = searchGen;
        state->resultQueryW = std::move(queryW);
        state->resultIndices = std::move(hits);
        state->resultNavigate = navigate;
        PostMessageW(hwnd, WM_APP_SEARCH_DONE, 0, 0);
      }
    }
  });
}

void MyCFrame::CancelAsyncParse() noexcept {
  if (!m_bgState) {
    return;
  }
  m_bgState->parseGen.fetch_add(1, std::memory_order_acq_rel);
  std::lock_guard<std::mutex> lock(m_bgState->mtx);
  m_bgState->hasPendingParse = false;
  m_bgState->pendingFilePath.clear();
  m_bgState->pendingDocTextW.clear();
  m_bgState->hasParseResult = false;
  m_bgState->parseArena.reset();
  m_bgState->parseError.clear();
}

void MyCFrame::CancelAsyncSearch() noexcept {
  if (!m_bgState) {
    return;
  }
  m_bgState->searchGen.fetch_add(1, std::memory_order_acq_rel);
  std::lock_guard<std::mutex> lock(m_bgState->mtx);
  m_bgState->hasPendingJob = false;
  m_bgState->pendingArena.reset();
  m_bgState->pendingQueryUtf8.clear();
  m_bgState->pendingQueryW.clear();
  m_bgState->hasResult = false;
  m_bgState->resultIndices.clear();
  m_bgState->resultQueryW.clear();
}

void MyCFrame::StopBgWorker() noexcept {
  if (m_bgState) {
    m_bgState->parseGen.fetch_add(1, std::memory_order_acq_rel);
    m_bgState->searchGen.fetch_add(1, std::memory_order_acq_rel);
    {
      std::lock_guard<std::mutex> lock(m_bgState->mtx);
      m_bgState->stop = true;
      m_bgState->hasPendingParse = false;
      m_bgState->pendingFilePath.clear();
      m_bgState->pendingDocTextW.clear();
      m_bgState->hasParseResult = false;
      m_bgState->parseArena.reset();
      m_bgState->hasPendingJob = false;
      m_bgState->pendingArena.reset();
      m_bgState->notifyHwnd = nullptr;
      m_bgState->hasResult = false;
    }
    m_bgState->cv.notify_all();
  }
  if (m_bgWorker.joinable()) {
    try {
      m_bgWorker.join();
    } catch (...) {
    }
  }
  m_bgState.reset();
}

void MyCFrame::ExpandTreeNodeChildren(HWND hTree, HTREEITEM hItem,
                                      uint32_t nodeIdx) {
  if (m_treeArena == nullptr || !m_treeArena->IsValid() ||
      nodeIdx >= m_treeArena->NodeCount()) {
    return;
  }
  const JsonTreeNode &node = m_treeArena->Node(nodeIdx);
  if (node.childCount == 0) {
    return;
  }

  const uint32_t chunkCount = UiTheme::ComputeTreeChunkCount(
      node.childCount, kTreeChunkThreshold, kTreeChunkSize);
  RedrawGuard guard(hTree, nullptr);
  if (chunkCount == 0) {
    uint32_t ch = node.firstChild;
    while (ch != kInvalidNodeIndex) {
      InsertJsonNode(hTree, hItem, *m_treeArena, ch, &m_nodeToTreeItem);
      ch = m_treeArena->Node(ch).nextSibling;
    }
    return;
  }

  uint32_t ch = node.firstChild;
  uint32_t startOrd = 0;
  while (ch != kInvalidNodeIndex && startOrd < node.childCount) {
    const uint32_t bucketFirst = ch;
    uint32_t bucketLast = ch;
    uint32_t cnt = 0;
    while (ch != kInvalidNodeIndex && cnt < kTreeChunkSize) {
      bucketLast = ch;
      ch = m_treeArena->Node(ch).nextSibling;
      ++cnt;
    }
    const uint32_t endOrd = startOrd + cnt - 1;
    wchar_t label[64];
    StringCchPrintfW(label, _countof(label),
                     (node.kind == JsonNodeKind::kArray) ? L"[%u .. %u]"
                                                         : L"Items %u .. %u",
                     startOrd, endOrd);

    const uint32_t bucketIdx = static_cast<uint32_t>(m_treeBuckets.size());
    TVINSERTSTRUCTW tvis{};
    tvis.hParent = hItem;
    tvis.hInsertAfter = TVI_LAST;
    tvis.item.mask = TVIF_TEXT | TVIF_PARAM | TVIF_CHILDREN;
    // Negative lParam encodes chunk bucket index: bucketIdx = (-lParam) - 1.
    tvis.item.lParam = -static_cast<LPARAM>(bucketIdx + 1);
    tvis.item.pszText = label;
    tvis.item.cChildren = 1;
    HTREEITEM hBucket = TreeView_InsertItem(hTree, &tvis);
    m_treeBuckets.push_back(
        {nodeIdx, bucketFirst, bucketLast, cnt, hBucket});
    startOrd += cnt;
  }
}

void MyCFrame::ExpandTreeBucket(HWND hTree, HTREEITEM hBucket,
                                uint32_t bucketIdx) {
  if (m_treeArena == nullptr || !m_treeArena->IsValid() ||
      bucketIdx >= m_treeBuckets.size()) {
    return;
  }
  const TreeBucketInfo &b = m_treeBuckets[bucketIdx];
  RedrawGuard guard(hTree, nullptr);
  uint32_t ch = b.firstChildIdx;
  uint32_t left = b.count;
  while (ch != kInvalidNodeIndex && left > 0) {
    InsertJsonNode(hTree, hBucket, *m_treeArena, ch, &m_nodeToTreeItem);
    ch = m_treeArena->Node(ch).nextSibling;
    --left;
  }
}

void MyCFrame::CloseTreeView(HWND hwndView) {
  CancelAsyncParse();
  CancelAsyncSearch();
  m_pendingCloseIfNonJson = false;
  if (m_hCustomBar != nullptr && IsWindow(m_hCustomBar) && m_nBarID > 0) {
    HWND target = (hwndView != nullptr && IsWindow(hwndView)) ? hwndView
                                                              : GetHostHwnd();
    if (target != nullptr && IsWindow(target)) {
      Editor_CustomBarClose(target, m_nBarID);
    }
  }
  ResetCustomBarState();
}

void MyCFrame::UpdateSearchNavButtons() noexcept {
  const bool canStep = !m_searchResults.empty();
  if (m_hBtnPrev != nullptr && IsWindow(m_hBtnPrev))
    EnableWindow(m_hBtnPrev, canStep ? TRUE : FALSE);
  if (m_hBtnNext != nullptr && IsWindow(m_hBtnNext))
    EnableWindow(m_hBtnNext, canStep ? TRUE : FALSE);
}

void MyCFrame::ApplySearchResults(uint64_t gen, const std::wstring &query,
                                  std::vector<uint32_t> &&results,
                                  bool navigate) {
  (void)gen;
  m_lastSearchQuery = query;
  m_searchResults = std::move(results);
  m_searchIndex = 0;

  if (m_searchResults.empty()) {
    UpdateSearchNavButtons();
    SetSearchStatusText(L"0 / 0");
    return;
  }

  UpdateSearchNavButtons();
  wchar_t statusBuf[64];
  StringCchPrintfW(statusBuf, _countof(statusBuf), L"%zu / %zu",
                   m_searchIndex + 1, m_searchResults.size());
  SetSearchStatusText(statusBuf);

  if (navigate) {
    SelectNodeInTree(m_searchResults[m_searchIndex], true);
  }
}

HEEDOC MyCFrame::GetActiveDocHandle(HWND hwndView) const noexcept {
  HWND target = (hwndView != nullptr && IsWindow(hwndView)) ? hwndView
                                                            : GetHostHwnd();
  if (target == nullptr || !IsWindow(target))
    return nullptr;
  return reinterpret_cast<HEEDOC>(Editor_Info(target, EI_GET_ACTIVE_DOC, 0));
}

void MyCFrame::SaveCurrentDocSessionUiState() {
  if (m_activeTreeDoc == nullptr)
    return;
  auto it = m_docTreeSessions.find(m_activeTreeDoc);
  if (it == m_docTreeSessions.end())
    return;
  it->second.outdated = m_docOutdated;
  if (m_treeArena != nullptr && m_treeArena->IsValid()) {
    it->second.arena = m_treeArena;
    it->second.lastUsedSeq = ++m_docSessionSeq;
  }
  if (m_hSearchBox != nullptr && IsWindow(m_hSearchBox)) {
    const int len = GetWindowTextLengthW(m_hSearchBox);
    if (len > 0) {
      std::wstring q(static_cast<size_t>(len) + 1, L'\0');
      GetWindowTextW(m_hSearchBox, &q[0], len + 1);
      q.resize(static_cast<size_t>(len));
      it->second.searchQuery = std::move(q);
    } else {
      it->second.searchQuery.clear();
    }
  }
}

void MyCFrame::EvictOldCachedArenas(HEEDOC keepDoc) noexcept {
  for (;;) {
    size_t cachedCount = 0;
    HEEDOC victimDoc = nullptr;
    uint64_t oldestSeq = UINT64_MAX;
    for (const auto &kv : m_docTreeSessions) {
      if (kv.second.arena != nullptr && kv.second.arena->IsValid()) {
        ++cachedCount;
        if (kv.first != keepDoc && kv.first != m_activeTreeDoc &&
            kv.second.lastUsedSeq < oldestSeq) {
          oldestSeq = kv.second.lastUsedSeq;
          victimDoc = kv.first;
        }
      }
    }
    if (cachedCount <= kMaxCachedDocArenas || victimDoc == nullptr) {
      break;
    }
    m_docTreeSessions[victimDoc].arena.reset();
  }
}

void MyCFrame::PruneClosedDocSessions(HWND hwndView, bool docJustClosed) {
  HWND target = (hwndView != nullptr && IsWindow(hwndView)) ? hwndView
                                                            : GetHostHwnd();
  if (target == nullptr || !IsWindow(target))
    return;
  const int docCount =
      static_cast<int>(Editor_Info(target, EI_GET_DOC_COUNT, 0));
  std::vector<HEEDOC> liveDocs;
  if (docCount > 0) {
    liveDocs.reserve(static_cast<size_t>(docCount));
    for (int i = 0; i < docCount; ++i) {
      HEEDOC d = reinterpret_cast<HEEDOC>(
          Editor_Info(target, EI_INDEX_TO_DOC, static_cast<LPARAM>(i)));
      if (d != nullptr) {
        liveDocs.push_back(d);
      }
    }
  }
  for (auto it = m_docTreeSessions.begin(); it != m_docTreeSessions.end();) {
    const bool stillLive =
        (std::find(liveDocs.begin(), liveDocs.end(), it->first) !=
         liveDocs.end());
    if (!stillLive) {
      it = m_docTreeSessions.erase(it);
    } else {
      ++it;
    }
  }
  // If EmEditor reused the sole HEEDOC slot for an empty Untitled doc on close, drop it.
  if (docJustClosed && docCount <= 1) {
    HEEDOC active = GetActiveDocHandle(target);
    if (active != nullptr && Editor_GetModified(target) == FALSE &&
        TryGetDocumentFilePath(target).empty() &&
        Editor_GetLines(target, POS_LOGICAL_W) <= 1) {
      m_docTreeSessions.erase(active);
    }
  }
}

void MyCFrame::HideTreeViewForDocSwitch(HWND hwndView) {
  SaveCurrentDocSessionUiState();
  m_suppressUserCloseRemoval = true;
  CloseTreeView(hwndView);
  m_suppressUserCloseRemoval = false;
}

void MyCFrame::RestoreTreeFromSession(HWND hwndView, HEEDOC doc) {
  if (m_hTreeView == nullptr || !IsWindow(m_hTreeView) || doc == nullptr)
    return;
  auto it = m_docTreeSessions.find(doc);
  if (it == m_docTreeSessions.end() || it->second.arena == nullptr ||
      !it->second.arena->IsValid()) {
    return;
  }

  CancelAsyncParse();
  CancelAsyncSearch();
  m_pendingDocSync = false;
  m_pendingCloseIfNonJson = false;
  m_hWndLastView = hwndView;
  m_activeTreeDoc = doc;
  m_hasValidDoc = true;
  m_docOutdated = it->second.outdated;
  m_lastParseError.clear();
  m_lastSearchQuery.clear();
  m_searchResults.clear();
  m_searchIndex = 0;
  m_treeArena = it->second.arena;
  it->second.lastUsedSeq = ++m_docSessionSeq;
  m_nodeToTreeItem.assign(m_treeArena->NodeCount(), nullptr);
  m_treeBuckets.clear();
  UpdateSearchNavButtons();

  const std::wstring restoredQuery = it->second.searchQuery;
  {
    RedrawGuard guard(m_hTreeView, &m_bUpdating);
    TreeView_DeleteAllItems(m_hTreeView);
    InsertJsonNode(m_hTreeView, TVI_ROOT, *m_treeArena, 0, &m_nodeToTreeItem);
    HTREEITEM hRoot = TreeView_GetRoot(m_hTreeView);
    if (hRoot != nullptr) {
      TreeView_Expand(m_hTreeView, hRoot, TVE_EXPAND);
    }
    if (m_hSearchBox != nullptr && IsWindow(m_hSearchBox)) {
      SetWindowTextW(m_hSearchBox, restoredQuery.c_str());
    }
  }

  if (!restoredQuery.empty()) {
    ExecuteSearch(true, false, false);
  } else if (m_docOutdated) {
    SetSearchStatusText(L"Outdated");
  } else {
    SetSearchStatusText(L"");
  }
}

void MyCFrame::SyncTreeViewToActiveDoc(HWND hwndView, bool docJustClosed) {
  HWND target = (hwndView != nullptr && IsWindow(hwndView)) ? hwndView
                                                            : GetHostHwnd();
  if (target == nullptr || !IsWindow(target))
    return;

  if (docJustClosed) {
    PruneClosedDocSessions(target, true);
  }

  const bool barOpen =
      (m_hCustomBar != nullptr && IsWindow(m_hCustomBar));
  const HEEDOC curDoc = GetActiveDocHandle(target);
  if (barOpen && curDoc != nullptr && curDoc == m_activeTreeDoc &&
      !docJustClosed) {
    return;
  }

  if (barOpen) {
    SaveCurrentDocSessionUiState();
  }

  const auto it = m_docTreeSessions.find(curDoc);
  const bool bound = (curDoc != nullptr && it != m_docTreeSessions.end());
  const bool hasCached =
      (bound && it->second.arena != nullptr && it->second.arena->IsValid());
  const UiTheme::PerDocTreeAction action =
      UiTheme::DecidePerDocTreeTransition(barOpen, bound, hasCached);

  switch (action) {
  case UiTheme::PerDocTreeAction::kHideBar:
    HideTreeViewForDocSwitch(target);
    break;
  case UiTheme::PerDocTreeAction::kOpenAndRestore:
    if (OpenTreeViewWindow(target)) {
      RestoreTreeFromSession(target, curDoc);
    }
    break;
  case UiTheme::PerDocTreeAction::kOpenAndParse:
    if (OpenTreeViewWindow(target)) {
      m_activeTreeDoc = curDoc;
      UpdateTreeView(target, false);
    }
    break;
  case UiTheme::PerDocTreeAction::kRestoreInPlace:
    RestoreTreeFromSession(target, curDoc);
    break;
  case UiTheme::PerDocTreeAction::kParseInPlace:
    m_activeTreeDoc = curDoc;
    UpdateTreeView(target, false);
    break;
  case UiTheme::PerDocTreeAction::kNone:
  default:
    break;
  }
}

void MyCFrame::ApplyParseResult(HEEDOC parsedDoc, bool isEmpty, bool parseOk,
                                std::shared_ptr<const JsonTreeArena> arena,
                                const std::wstring &errW, bool isAutoSync,
                                bool closeIfNonJson, bool hasSearchQuery) {
  if (parsedDoc != nullptr) {
    auto it = m_docTreeSessions.find(parsedDoc);
    if (it != m_docTreeSessions.end()) {
      it->second.arena =
          (parseOk && arena != nullptr && arena->IsValid()) ? arena : nullptr;
      it->second.outdated = false;
      it->second.lastUsedSeq = ++m_docSessionSeq;
      if (it->second.arena != nullptr) {
        EvictOldCachedArenas(parsedDoc);
      }
    }
  }
  if (parsedDoc != nullptr && m_activeTreeDoc != nullptr &&
      parsedDoc != m_activeTreeDoc) {
    return;
  }
  if (UiTheme::ShouldCloseTreeAfterDocClose(closeIfNonJson, isEmpty, parseOk,
                                            false, false)) {
    if (parsedDoc != nullptr) {
      m_docTreeSessions.erase(parsedDoc);
    }
    CloseTreeView(m_hWndLastView);
    return;
  }
  if (m_hTreeView == nullptr || !IsWindow(m_hTreeView)) {
    return;
  }

  m_hasValidDoc = false;
  m_docOutdated = false;
  m_lastParseError.clear();
  m_treeArena.reset();
  m_nodeToTreeItem.clear();
  m_treeBuckets.clear();

  {
    RedrawGuard guard(m_hTreeView, &m_bUpdating);
    TreeView_DeleteAllItems(m_hTreeView);

    if (isEmpty) {
      TVINSERTSTRUCTW tvis{};
      tvis.hParent = TVI_ROOT;
      tvis.hInsertAfter = TVI_LAST;
      tvis.item.mask = TVIF_TEXT;
      tvis.item.pszText = const_cast<LPWSTR>(
          L"(Empty document - open or paste JSON, then click Refresh)");
      TreeView_InsertItem(m_hTreeView, &tvis);
    } else if (parseOk && arena != nullptr && arena->IsValid()) {
      m_hasValidDoc = true;
      m_treeArena = std::move(arena);
      m_nodeToTreeItem.assign(m_treeArena->NodeCount(), nullptr);
      InsertJsonNode(m_hTreeView, TVI_ROOT, *m_treeArena, 0, &m_nodeToTreeItem);
      HTREEITEM hRoot = TreeView_GetRoot(m_hTreeView);
      if (hRoot != nullptr) {
        TreeView_Expand(m_hTreeView, hRoot, TVE_EXPAND);
      }
    } else {
      m_lastParseError = errW;
      std::string errUtf8;
      if (!TryUtf16ToUtf8(errW, errUtf8)) {
        errUtf8 = "JSON Parse Error";
      }
      const UiTheme::ParsedErrorView pev =
          UiTheme::FormatJsonParseError(errUtf8);
      const std::wstring wHead = utf8_to_utf16(pev.headline);

      TVINSERTSTRUCTW tvis{};
      tvis.hParent = TVI_ROOT;
      tvis.hInsertAfter = TVI_LAST;
      tvis.item.mask = TVIF_TEXT;
      tvis.item.pszText = const_cast<LPWSTR>(wHead.c_str());
      HTREEITEM hRoot = TreeView_InsertItem(m_hTreeView, &tvis);

      if (hRoot != nullptr) {
        for (const std::string &line : pev.detailLines) {
          std::wstring wLine = utf8_to_utf16(line);
          TVINSERTSTRUCTW child{};
          child.hParent = hRoot;
          child.hInsertAfter = TVI_LAST;
          child.item.mask = TVIF_TEXT;
          child.item.pszText = const_cast<LPWSTR>(wLine.c_str());
          TreeView_InsertItem(m_hTreeView, &child);
        }
        std::wstring wHint = utf8_to_utf16(pev.hint);
        TVINSERTSTRUCTW hintItem{};
        hintItem.hParent = hRoot;
        hintItem.hInsertAfter = TVI_LAST;
        hintItem.item.mask = TVIF_TEXT;
        hintItem.item.pszText = const_cast<LPWSTR>(wHint.c_str());
        TreeView_InsertItem(m_hTreeView, &hintItem);
        TreeView_Expand(m_hTreeView, hRoot, TVE_EXPAND);
      }

      if (!isAutoSync && m_hWndLastView != nullptr &&
          IsWindow(m_hWndLastView)) {
        std::wstring statusErr = L"JSON Parse Error: " + wHead;
        Editor_SetStatusW(m_hWndLastView, statusErr.c_str());
      }
    }
  }

  if (hasSearchQuery) {
    if (m_hasValidDoc) {
      ExecuteSearch(true, false, false);
    } else {
      SetSearchStatusText(L"0 / 0");
    }
  } else {
    SetSearchStatusText(L"");
  }
}

void MyCFrame::ResetCustomBarState() noexcept {
  CancelAsyncParse();
  CancelAsyncSearch();
  if (m_bgState) {
    std::lock_guard<std::mutex> lock(m_bgState->mtx);
    m_bgState->notifyHwnd = nullptr;
  }
  m_hCustomBar = nullptr;
  m_hTreeView = nullptr;
  m_hSearchBox = nullptr;
  m_hBtnClear = nullptr;
  m_hBtnPrev = nullptr;
  m_hBtnNext = nullptr;
  m_hBtnRefresh = nullptr;
  m_hSearchStatus = nullptr;
  m_nBarID = 0;
  m_activeTreeDoc = nullptr;
  m_docOutdated = false;
  m_pendingDocSync = false;
  m_pendingCloseIfNonJson = false;
  m_lastParseError.clear();
  m_nodeToTreeItem.clear();
  m_nodeToTreeItem.shrink_to_fit();
  m_treeBuckets.clear();
  m_treeBuckets.shrink_to_fit();
}

void MyCFrame::ReleaseFrameResources() noexcept {
  StopBgWorker();
  m_docTreeSessions.clear();
  m_activeTreeDoc = nullptr;
  m_treeArena.reset();
  m_nodeToTreeItem.clear();
  m_nodeToTreeItem.shrink_to_fit();
  m_treeBuckets.clear();
  m_treeBuckets.shrink_to_fit();
  m_searchResults.clear();
  m_searchResults.shrink_to_fit();
  m_lastSearchQuery.clear();
  m_lastSearchQuery.shrink_to_fit();
  m_lastParseError.clear();
  m_lastParseError.shrink_to_fit();
  m_hasValidDoc = false;
  ResetCustomBarState();
  CleanupResources();
  if (m_frameCounted) {
    m_frameCounted = false;
    const int remaining =
        s_liveFrames.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (remaining <= 0) {
      HashTools::Shutdown();
      if (s_treeClassRegistered) {
        if (UnregisterClassW(kTreeViewClassName, EEGetInstanceHandle()) !=
            FALSE) {
          s_treeClassRegistered = false;
        }
      }
    }
  }
}

bool MyCFrame::QueryHighContrast() const noexcept {
  HIGHCONTRASTW hc{};
  hc.cbSize = sizeof(hc);
  if (SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(hc), &hc, 0) != FALSE) {
    return (hc.dwFlags & HCF_HIGHCONTRASTON) != 0;
  }
  return false;
}

LRESULT CALLBACK MyCFrame::SearchBoxSubclassProc(HWND hWnd, UINT uMsg,
                                                 WPARAM wParam, LPARAM lParam,
                                                 UINT_PTR uIdSubclass,
                                                 DWORD_PTR dwRefData) {
  MyCFrame *pFrame = reinterpret_cast<MyCFrame *>(dwRefData);

  if (uMsg == WM_NCDESTROY) {
    RemoveWindowSubclass(hWnd, SearchBoxSubclassProc, uIdSubclass);
    return DefSubclassProc(hWnd, uMsg, wParam, lParam);
  }

  if (uMsg == WM_PAINT) {
    const LRESULT res = DefSubclassProc(hWnd, uMsg, wParam, lParam);
    if (pFrame != nullptr && pFrame->m_barPalette.useCustomDark &&
        GetWindowTextLengthW(hWnd) == 0 && !pFrame->IsImeComposing(hWnd)) {
      HDC hdc = GetDC(hWnd);
      if (hdc != nullptr) {
        RECT rcEdit{};
        SendMessageW(hWnd, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&rcEdit));
        HGDIOBJ oldFont = (pFrame->m_hUiFont != nullptr)
                              ? SelectObject(hdc, pFrame->m_hUiFont)
                              : nullptr;
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, static_cast<COLORREF>(pFrame->m_barPalette.cueText));
        DrawTextW(hdc, kSearchCueText, -1, &rcEdit,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX |
                      DT_END_ELLIPSIS);
        if (oldFont != nullptr) {
          SelectObject(hdc, oldFont);
        }
        ReleaseDC(hWnd, hdc);
      }
    }
    return res;
  }

  const LRESULT res = DefSubclassProc(hWnd, uMsg, wParam, lParam);
  if (pFrame != nullptr) {
    if (uMsg == WM_IME_ENDCOMPOSITION) {
      HWND hParent = GetParent(hWnd);
      if (hParent != nullptr && IsWindow(hParent) &&
          GetWindowTextLengthW(hWnd) > 0) {
        const bool isLarge =
            (pFrame->m_treeArena != nullptr &&
             pFrame->m_treeArena->NodeCount() >= kAsyncSearchNodeThreshold);
        SetTimer(hParent, kSearchDebounceTimerId,
                 isLarge ? kLargeTreeSearchDebounceMs : kSearchDebounceMs,
                 nullptr);
      }
    }
    if (pFrame->m_barPalette.useCustomDark) {
      switch (uMsg) {
      case WM_SETFOCUS:
      case WM_KILLFOCUS:
      case WM_SETTEXT:
      case WM_CHAR:
      case WM_PASTE:
      case WM_CUT:
      case WM_CLEAR:
        InvalidateRect(hWnd, nullptr, TRUE);
        break;
      default:
        break;
      }
    }
  }
  return res;
}

void MyCFrame::ClearMenuIconCache() noexcept {
  for (auto &kv : m_menuIconCache) {
    if (kv.second != nullptr)
      DeleteObject(kv.second);
  }
  m_menuIconCache.clear();
}

void MyCFrame::CleanupResources() noexcept {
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

  // JSON & TreeView (preserves legacy INI/registry keys)
  m_options.eolMode = GetProfileInt(L"EolMode", 0);
  m_options.minKeepComments = (GetProfileInt(L"MinKeepComments", 0) != 0);
  m_options.formatUseSpaces = (GetProfileInt(L"FormatUseSpaces", 1) != 0);
  m_options.formatSpaces = GetProfileInt(L"FormatSpaces", 4);
  m_options.formatKeepIndent = (GetProfileInt(L"FormatKeepIndent", 0) != 0);
  m_options.allowJson5 = (GetProfileInt(L"AllowJson5", 1) != 0);
  m_options.ensureAscii = (GetProfileInt(L"EnsureAscii", 0) != 0);
  m_options.treeDockPos =
      static_cast<TreeDockPos>(GetProfileInt(L"TreeDockPos", 0));

  // Base64
  m_options.base64.preset =
      static_cast<Base64Preset>(GetProfileInt(L"B64Preset", 0));
  wchar_t alphaBuf[128]{};
  GetProfileString(L"B64Alphabet", alphaBuf, static_cast<DWORD>(_countof(alphaBuf)),
                   utf8_to_utf16(kBase64StdAlphabet).c_str());
  m_options.base64.alphabet = utf16_to_utf8(alphaBuf);
  wchar_t padBuf[8]{};
  GetProfileString(L"B64PadChar", padBuf, static_cast<DWORD>(_countof(padBuf)),
                   L"=");
  m_options.base64.padChar = (padBuf[0] != L'\0' && padBuf[0] < 128)
                                 ? static_cast<char>(padBuf[0])
                                 : '=';
  m_options.base64.emitPadding = (GetProfileInt(L"B64EmitPadding", 1) != 0);
  m_options.base64.lineWrap = GetProfileInt(L"B64LineWrap", 0);
  m_options.base64.strictDecode = (GetProfileInt(L"B64StrictDecode", 0) != 0);

  // Hex / URL / HTML
  m_options.hex.uppercase = (GetProfileInt(L"HexUppercase", 1) != 0);
  m_options.hex.separator =
      static_cast<HexSeparator>(GetProfileInt(L"HexSeparator", 0));
  m_options.url.spaceAsPlus = (GetProfileInt(L"UrlSpaceAsPlus", 0) != 0);
  m_options.url.decodePlusAsSpace =
      (GetProfileInt(L"UrlDecodePlusAsSpace", 1) != 0);
  m_options.html.encodeNonAscii =
      (GetProfileInt(L"HtmlEncodeNonAscii", 1) != 0);

  // Hash / Time
  m_options.hash.format =
      static_cast<HashOutputFormat>(GetProfileInt(L"HashFormat", 0));
  m_options.hash.action =
      static_cast<HashOutputAction>(GetProfileInt(L"HashAction", 0));
  m_options.time.useUtc = (GetProfileInt(L"TimeUseUtc", 0) != 0);
  m_options.time.dateFormat =
      static_cast<TimeDateFormat>(GetProfileInt(L"TimeDateFormat", 0));
  m_options.time.timestampUnit =
      static_cast<TimestampOutputUnit>(GetProfileInt(L"TimeStampUnit", 0));

  SanitizePluginOptions(m_options);
  m_bOptionsLoaded = true;
}

void MyCFrame::SaveOptions() {
  SanitizePluginOptions(m_options);

  // JSON & TreeView
  WriteProfileInt(L"EolMode", m_options.eolMode);
  WriteProfileInt(L"MinKeepComments", m_options.minKeepComments ? 1 : 0);
  WriteProfileInt(L"FormatUseSpaces", m_options.formatUseSpaces ? 1 : 0);
  WriteProfileInt(L"FormatSpaces", m_options.formatSpaces);
  WriteProfileInt(L"FormatKeepIndent", m_options.formatKeepIndent ? 1 : 0);
  WriteProfileInt(L"AllowJson5", m_options.allowJson5 ? 1 : 0);
  WriteProfileInt(L"EnsureAscii", m_options.ensureAscii ? 1 : 0);
  WriteProfileInt(L"TreeDockPos", static_cast<int>(m_options.treeDockPos));

  // Base64
  WriteProfileInt(L"B64Preset", static_cast<int>(m_options.base64.preset));
  WriteProfileString(L"B64Alphabet",
                     utf8_to_utf16(m_options.base64.alphabet).c_str());
  wchar_t padBuf[2]{static_cast<wchar_t>(
                        static_cast<unsigned char>(m_options.base64.padChar)),
                    L'\0'};
  WriteProfileString(L"B64PadChar", padBuf);
  WriteProfileInt(L"B64EmitPadding", m_options.base64.emitPadding ? 1 : 0);
  WriteProfileInt(L"B64LineWrap", m_options.base64.lineWrap);
  WriteProfileInt(L"B64StrictDecode", m_options.base64.strictDecode ? 1 : 0);

  // Hex / URL / HTML
  WriteProfileInt(L"HexUppercase", m_options.hex.uppercase ? 1 : 0);
  WriteProfileInt(L"HexSeparator", static_cast<int>(m_options.hex.separator));
  WriteProfileInt(L"UrlSpaceAsPlus", m_options.url.spaceAsPlus ? 1 : 0);
  WriteProfileInt(L"UrlDecodePlusAsSpace",
                  m_options.url.decodePlusAsSpace ? 1 : 0);
  WriteProfileInt(L"HtmlEncodeNonAscii", m_options.html.encodeNonAscii ? 1 : 0);

  // Hash / Time
  WriteProfileInt(L"HashFormat", static_cast<int>(m_options.hash.format));
  WriteProfileInt(L"HashAction", static_cast<int>(m_options.hash.action));
  WriteProfileInt(L"TimeUseUtc", m_options.time.useUtc ? 1 : 0);
  WriteProfileInt(L"TimeDateFormat",
                  static_cast<int>(m_options.time.dateFormat));
  WriteProfileInt(L"TimeStampUnit",
                  static_cast<int>(m_options.time.timestampUnit));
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
  try {
    (void)hwnd;
    if (pMsg == nullptr || pMsg->message < WM_KEYFIRST ||
        pMsg->message > WM_KEYLAST) {
      return FALSE;
    }

    HWND order[6] = {m_hSearchBox, m_hBtnClear, m_hBtnPrev,
                     m_hBtnNext,   m_hBtnRefresh, m_hTreeView};
    HWND hFocus = GetFocus();
    int focusIdx = -1;
    for (int i = 0; i < 6; ++i) {
      if (hFocus != nullptr && order[i] == hFocus) {
        focusIdx = i;
        break;
      }
    }
    if (focusIdx < 0) {
      return FALSE;
    }

    if (pMsg->message == WM_SYSKEYDOWN || pMsg->message == WM_SYSKEYUP ||
        pMsg->message == WM_SYSCHAR || (GetKeyState(VK_MENU) & 0x8000) != 0) {
      return FALSE;
    }

    // Do not swallow EmEditor global function-key shortcuts (e.g. F3/F5/F11)
    if (hFocus == m_hTreeView && pMsg->message == WM_KEYDOWN &&
        pMsg->wParam >= VK_F1 && pMsg->wParam <= VK_F12) {
      return FALSE;
    }

    const bool ctrlDown = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    if (ctrlDown && pMsg->message == WM_KEYDOWN) {
      if (hFocus == m_hSearchBox) {
        if (pMsg->wParam == 'A') {
          SendMessageW(m_hSearchBox, EM_SETSEL, 0, -1);
          return TRUE;
        }
        if (pMsg->wParam == 'C' || pMsg->wParam == 'V' ||
            pMsg->wParam == 'X' || pMsg->wParam == 'Z') {
          TranslateMessage(pMsg);
          DispatchMessage(pMsg);
          return TRUE;
        }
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
        const int step = shiftDown ? -1 : 1;
        for (int off = 1; off <= 6; ++off) {
          const int next = (focusIdx + off * step + 6) % 6;
          HWND hNext = order[next];
          if (hNext != nullptr && IsWindow(hNext) && IsWindowVisible(hNext) &&
              IsWindowEnabled(hNext)) {
            SetFocus(hNext);
            return TRUE;
          }
        }
        return TRUE;
      }
    }

    TranslateMessage(pMsg);
    DispatchMessage(pMsg);
    return TRUE;
  } catch (...) {
    return FALSE;
  }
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

  m_highContrast = QueryHighContrast();
  m_barPalette = UiTheme::ResolveBarPalette(
      isVeryDark, static_cast<uint32_t>(m_crBarBack),
      static_cast<uint32_t>(m_crBarText), m_highContrast);
  const bool darkControls = m_barPalette.useCustomDark;

  RecreateUiFont();

  if (m_hBarBrush != nullptr) {
    DeleteObject(m_hBarBrush);
    m_hBarBrush = nullptr;
  }
  m_hBarBrush = CreateSolidBrush(m_crBarBack);

  HWND controls[] = {m_hTreeView, m_hSearchBox, m_hBtnClear, m_hBtnPrev,
                     m_hBtnNext, m_hBtnRefresh, m_hSearchStatus};
  for (HWND hCtrl : controls) {
    if (hCtrl != nullptr && IsWindow(hCtrl) && m_hUiFont != nullptr) {
      SendMessageW(hCtrl, WM_SETFONT, reinterpret_cast<WPARAM>(m_hUiFont),
                   TRUE);
    }
  }

  auto setClientEdge = [](HWND hCtrl, bool enable) {
    if (hCtrl == nullptr || !IsWindow(hCtrl))
      return;
    LONG_PTR ex = GetWindowLongPtrW(hCtrl, GWL_EXSTYLE);
    const LONG_PTR next = enable ? (ex | WS_EX_CLIENTEDGE)
                                 : (ex & ~static_cast<LONG_PTR>(WS_EX_CLIENTEDGE));
    if (next != ex) {
      SetWindowLongPtrW(hCtrl, GWL_EXSTYLE, next);
      SetWindowPos(hCtrl, nullptr, 0, 0, 0, 0,
                   SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE |
                       SWP_FRAMECHANGED);
    }
  };

  if (m_hTreeView != nullptr && IsWindow(m_hTreeView)) {
    setClientEdge(m_hTreeView, !darkControls);
    SetWindowTheme(m_hTreeView,
                   darkControls ? L"DarkMode_Explorer" : L"Explorer", nullptr);
    TreeView_SetBkColor(m_hTreeView, m_crBarBack);
    TreeView_SetTextColor(m_hTreeView, m_crBarText);
    TreeView_SetIndent(m_hTreeView, ScaleDpi(20));
    InvalidateRect(m_hTreeView, nullptr, TRUE);
  }
  if (m_hSearchBox != nullptr && IsWindow(m_hSearchBox)) {
    setClientEdge(m_hSearchBox, !darkControls);
    SetWindowTheme(m_hSearchBox, darkControls ? L"DarkMode_CFD" : L"Explorer",
                   nullptr);
    SendMessageW(m_hSearchBox, EM_SETCUEBANNER, TRUE,
                 reinterpret_cast<LPARAM>(darkControls ? L"" : kSearchCueText));
    InvalidateRect(m_hSearchBox, nullptr, TRUE);
  }
  HWND btns[] = {m_hBtnClear, m_hBtnPrev, m_hBtnNext, m_hBtnRefresh};
  for (HWND hBtn : btns) {
    if (hBtn != nullptr && IsWindow(hBtn)) {
      SetWindowTheme(hBtn, darkControls ? L"DarkMode_Explorer" : L"Explorer",
                     nullptr);
      InvalidateRect(hBtn, nullptr, TRUE);
    }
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
  const int margin = ScaleDpi(4);
  const int gap = ScaleDpi(3);
  const int refreshW = ScaleDpi(64);
  const int miniW = ScaleDpi(24);
  const int statusW = ScaleDpi(56);

  const bool hasQuery = (m_hSearchBox != nullptr && IsWindow(m_hSearchBox) &&
                         GetWindowTextLengthW(m_hSearchBox) > 0);
  const bool hasStatus = (m_hSearchStatus != nullptr &&
                          IsWindow(m_hSearchStatus) &&
                          GetWindowTextLengthW(m_hSearchStatus) > 0);

  const UiTheme::TreeToolbarLayout lay = UiTheme::ComputeTreeToolbarLayout(
      w, rowH, margin, gap, refreshW, miniW, statusW, hasQuery, hasStatus);

  auto place = [](HWND hWnd, const UiTheme::DialogRect &r, bool show) {
    if (hWnd == nullptr || !IsWindow(hWnd))
      return;
    ShowWindow(hWnd, show ? SW_SHOW : SW_HIDE);
    if (show) {
      MoveWindow(hWnd, r.left, r.top, (std::max)(0, r.right - r.left),
                 (std::max)(0, r.bottom - r.top), TRUE);
    }
  };

  place(m_hSearchBox, lay.search, true);
  place(m_hBtnClear, lay.btnClear, lay.showClear);
  place(m_hBtnPrev, lay.btnPrev, lay.showNav);
  place(m_hBtnNext, lay.btnNext, lay.showNav);
  place(m_hSearchStatus, lay.status, lay.showStatus);
  place(m_hBtnRefresh, lay.btnRefresh, true);

  const bool canStep = !m_searchResults.empty();
  if (m_hBtnPrev != nullptr && IsWindow(m_hBtnPrev))
    EnableWindow(m_hBtnPrev, canStep ? TRUE : FALSE);
  if (m_hBtnNext != nullptr && IsWindow(m_hBtnNext))
    EnableWindow(m_hBtnNext, canStep ? TRUE : FALSE);

  const int treeTop = margin + rowH + ScaleDpi(5);
  if (m_hTreeView != nullptr) {
    MoveWindow(m_hTreeView, 0, treeTop, w, (std::max)(0, h - treeTop), TRUE);
  }
  InvalidateRect(hContainer, nullptr, TRUE);
}

void MyCFrame::SetSearchStatusText(const wchar_t *text) {
  if (m_hSearchStatus != nullptr && IsWindow(m_hSearchStatus)) {
    const bool wasEmpty = (GetWindowTextLengthW(m_hSearchStatus) == 0);
    const wchar_t *safeText = (text != nullptr) ? text : L"";
    const bool isEmpty = (safeText[0] == L'\0');
    SetWindowTextW(m_hSearchStatus, safeText);
    if (wasEmpty != isEmpty) {
      HWND hContainer = GetParent(m_hSearchStatus);
      if (hContainer != nullptr && IsWindow(hContainer)) {
        LayoutCustomBar(hContainer);
        InvalidateRect(hContainer, nullptr, TRUE);
      }
    }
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

  auto restoreSelection = [&]() noexcept {
    if (allSelected && hwnd != nullptr && IsWindow(hwnd)) {
      Editor_SetCaretPos(hwnd, POS_LOGICAL_W, &ptOldStart);
      Editor_SetCaretPosEx(hwnd, POS_LOGICAL_W, &ptOldEnd, TRUE);
    }
  };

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
      restoreSelection();
      Editor_SetStatusW(hwnd, L"Document is empty.");
      return;
    }

    std::wstring selectedText(selSize, L'\0');
    Editor_GetSelTextW(hwnd, selSize, &selectedText[0]);
    selectedText.resize(selSize - 1);

    if (selectedText.empty()) {
      restoreSelection();
      Editor_SetStatusW(hwnd, L"Document is empty.");
      return;
    }

    std::string utf8Text;
    if (!TryUtf16ToUtf8(selectedText, utf8Text)) {
      restoreSelection();
      Editor_SetStatusW(hwnd,
                        L"Text too large or encoding conversion failed.");
      return;
    }
    selectedText.clear();
    selectedText.shrink_to_fit();

    JsonProcessOptions procOpts;
    if (commandId == IDM_JSON_SORT) {
      procOpts.mode = JsonLineMode::kSort;
    } else if (commandId == IDM_JSON_FORMAT) {
      procOpts.mode = JsonLineMode::kFormat;
    } else if (commandId == IDM_JSON_MINIFY) {
      procOpts.mode = JsonLineMode::kMinify;
    } else {
      restoreSelection();
      return;
    }
    procOpts.allowJson5 = m_options.allowJson5;
    procOpts.ensureAscii = m_options.ensureAscii;
    procOpts.formatUseSpaces = m_options.formatUseSpaces;
    procOpts.formatSpaces = m_options.formatSpaces;
    procOpts.minKeepComments = m_options.minKeepComments;
    procOpts.formatKeepIndent = m_options.formatKeepIndent;

    if (m_options.eolMode == 1) {
      procOpts.targetEol = "\r\n";
    } else if (m_options.eolMode == 2) {
      procOpts.targetEol = "\n";
    } else {
      if (utf8Text.find("\r\n") != std::string::npos)
        procOpts.targetEol = "\r\n";
      else if (utf8Text.find('\n') != std::string::npos)
        procOpts.targetEol = "\n";
      else
        procOpts.targetEol = "\r\n";
    }

    const JsonProcessResult res = ProcessJsonDocument(utf8Text, procOpts);
    utf8Text.clear();
    utf8Text.shrink_to_fit();

    if (!res.ok) {
      restoreSelection();
      std::wstring errorMsg = L"JSON Parse Error: " + utf8_to_utf16(res.error);
      Editor_SetStatusW(hwnd, errorMsg.c_str());
      return;
    }

    std::wstring resultW;
    if (!TryUtf8ToUtf16(res.output, resultW)) {
      restoreSelection();
      Editor_SetStatusW(hwnd,
                        L"Result too large or encoding conversion failed.");
      return;
    }

    Editor_InsertW(hwnd, resultW.c_str());

    if (allSelected) {
      POINT_PTR pt = {0, 0};
      Editor_SetCaretPos(hwnd, POS_LOGICAL_W, &pt);
    }

    Editor_SetStatusW(hwnd, L"JSON processed successfully.");
  } catch (const std::exception &e) {
    restoreSelection();
    std::wstring errorMsg = L"JSTool Error: " + utf8_to_utf16(e.what());
    Editor_SetStatusW(hwnd, errorMsg.c_str());
  } catch (...) {
    restoreSelection();
    Editor_SetStatusW(hwnd, L"JSTool Error: unexpected error.");
  }
}

// --------------------------------------------------------------------------------
// 树视图导航与搜索
// --------------------------------------------------------------------------------

void MyCFrame::JumpToNode(HWND hwndView, uint32_t nodeIdx) {
  if (hwndView == nullptr || !IsWindow(hwndView) || m_treeArena == nullptr ||
      !m_treeArena->IsValid() || nodeIdx >= m_treeArena->NodeCount()) {
    return;
  }

  const JsonTreeNode &node = m_treeArena->Node(nodeIdx);
  if (node.isRoot) {
    POINT_PTR pt = {0, 0};
    Editor_SetCaretPos(hwndView, POS_LOGICAL_W, &pt);
    return;
  }

  // O(1) direct jump using source coordinates captured during parse.
  if (!m_docOutdated && node.HasSourcePos()) {
    POINT_PTR ptStart{static_cast<INT_PTR>(node.srcColStart),
                      static_cast<INT_PTR>(node.srcLine)};
    POINT_PTR ptEnd{static_cast<INT_PTR>(node.srcColEnd),
                    static_cast<INT_PTR>(node.srcLine)};
    Editor_SetCaretPos(hwndView, POS_LOGICAL_W, &ptStart);
    SNDMSG(hwndView, EE_SET_CARET_POS,
           MAKEWPARAM(POS_LOGICAL_W | POS_SCROLL_CENTER | POS_SCROLL_ALWAYS,
                      TRUE),
           reinterpret_cast<LPARAM>(&ptEnd));
    Editor_Redraw(hwndView, TRUE);
    return;
  }

  // Outdated or missing source pos: bounded fallback to avoid UI freezes on large files.
  const bool isLargeDoc = (Editor_Info(hwndView, EI_IS_LARGE_DOC, 0) != 0);
  bool exceeded = false;
  std::wstring wText =
      isLargeDoc
          ? std::wstring{}
          : ReadDocumentTextW(hwndView, kMaxFallbackLocateChars, &exceeded);
  if (isLargeDoc || exceeded) {
    if (node.HasSourcePos()) {
      const UINT_PTR lines = Editor_GetLines(hwndView, POS_LOGICAL_W);
      const INT_PTR maxLine =
          (lines > 0) ? static_cast<INT_PTR>(lines - 1) : 0;
      const INT_PTR targetLine =
          (std::min)(static_cast<INT_PTR>(node.srcLine), maxLine);
      POINT_PTR ptStart{0, targetLine};
      Editor_SetCaretPos(hwndView, POS_LOGICAL_W, &ptStart);
      Editor_Redraw(hwndView, TRUE);
    }
    Editor_SetStatusW(
        hwndView,
        L"TreeView is outdated; jumped to last parsed position (click Refresh).");
    return;
  }
  if (wText.empty())
    return;

  const std::string path = m_treeArena->BuildJsonPointer(nodeIdx);
  SourceSpan span = LocateJsonPointer(wText, path, m_treeArena->IsJsonLines());
  if (!span.found) {
    Editor_SetStatusW(hwndView, L"Could not locate node in document.");
    return;
  }

  POINT_PTR ptStart{0, 0};
  AdvanceOffsetToPoint(wText, 0, span.startOffset, ptStart);
  POINT_PTR ptEnd = ptStart;
  if (span.endOffset > span.startOffset) {
    AdvanceOffsetToPoint(wText, span.startOffset, span.endOffset, ptEnd);
  }

  Editor_SetCaretPos(hwndView, POS_LOGICAL_W, &ptStart);
  SNDMSG(hwndView, EE_SET_CARET_POS,
         MAKEWPARAM(POS_LOGICAL_W | POS_SCROLL_CENTER | POS_SCROLL_ALWAYS, TRUE),
         reinterpret_cast<LPARAM>(&ptEnd));
  Editor_Redraw(hwndView, TRUE);
}

void MyCFrame::SelectNodeInTree(uint32_t targetNodeIdx, bool keepSearchFocus) {
  if (m_hTreeView == nullptr || !IsWindow(m_hTreeView) ||
      m_treeArena == nullptr || !m_treeArena->IsValid() ||
      targetNodeIdx >= m_treeArena->NodeCount()) {
    return;
  }

  std::vector<uint32_t> chain;
  uint32_t cur = targetNodeIdx;
  while (cur != kInvalidNodeIndex && cur < m_treeArena->NodeCount()) {
    chain.push_back(cur);
    if (m_treeArena->Node(cur).isRoot)
      break;
    cur = m_treeArena->Node(cur).parent;
  }
  std::reverse(chain.begin(), chain.end());

  m_bProgrammaticSelect = true;
  HTREEITEM hItem = TreeView_GetRoot(m_hTreeView);
  for (size_t i = 1; i < chain.size() && hItem != nullptr; ++i) {
    const uint32_t parentIdx = chain[i - 1];
    const uint32_t childIdx = chain[i];
    HTREEITEM hNext = (childIdx < m_nodeToTreeItem.size())
                          ? m_nodeToTreeItem[childIdx]
                          : nullptr;
    if (hNext == nullptr) {
      TreeView_Expand(m_hTreeView, hItem, TVE_EXPAND);
      hNext = (childIdx < m_nodeToTreeItem.size()) ? m_nodeToTreeItem[childIdx]
                                                   : nullptr;
    }
    if (hNext == nullptr) {
      // Container may be chunked into lazy buckets; expand matching bucket.
      for (const TreeBucketInfo &b : m_treeBuckets) {
        if (b.parentNodeIdx == parentIdx && b.firstChildIdx <= childIdx &&
            childIdx <= b.lastChildIdx && b.hItem != nullptr) {
          TreeView_Expand(m_hTreeView, b.hItem, TVE_EXPAND);
          hNext = (childIdx < m_nodeToTreeItem.size())
                      ? m_nodeToTreeItem[childIdx]
                      : nullptr;
          break;
        }
      }
    }
    if (hNext == nullptr)
      break;
    hItem = hNext;
  }

  if (hItem != nullptr) {
    TreeView_SelectSetFirstVisible(m_hTreeView, hItem);
    TreeView_SelectItem(m_hTreeView, hItem);
  }
  m_bProgrammaticSelect = false;

  if (hItem != nullptr && keepSearchFocus && m_hWndLastView != nullptr &&
      IsWindow(m_hWndLastView)) {
    JumpToNode(m_hWndLastView, targetNodeIdx);
  }
}

void MyCFrame::ExecuteSearch(bool forceRefresh, bool backwards, bool navigate) {
  if (m_hSearchBox == nullptr || !IsWindow(m_hSearchBox) ||
      m_hTreeView == nullptr || !IsWindow(m_hTreeView)) {
    return;
  }

  HWND hContainer = GetParent(m_hSearchBox);
  if (hContainer != nullptr) {
    KillTimer(hContainer, kSearchDebounceTimerId);
  }

  const int len = GetWindowTextLengthW(m_hSearchBox);
  if (len <= 0) {
    CancelAsyncSearch();
    const bool hadQuery = !m_lastSearchQuery.empty();
    const bool hadResults = !m_searchResults.empty();
    m_lastSearchQuery.clear();
    m_searchResults.clear();
    m_searchIndex = 0;
    UpdateSearchNavButtons();
    SetSearchStatusText(L"");
    if (hadQuery || hadResults) {
      LayoutCustomBar(hContainer);
    }
    return;
  }

  std::wstring query(static_cast<size_t>(len) + 1, L'\0');
  GetWindowTextW(m_hSearchBox, &query[0], len + 1);
  query.resize(static_cast<size_t>(len));

  if (!m_hasValidDoc || m_treeArena == nullptr || !m_treeArena->IsValid()) {
    CancelAsyncSearch();
    m_searchResults.clear();
    UpdateSearchNavButtons();
    SetSearchStatusText(L"0 / 0");
    return;
  }

  if (!forceRefresh && query == m_lastSearchQuery) {
    if (!m_searchResults.empty()) {
      if (backwards) {
        m_searchIndex = (m_searchIndex == 0) ? (m_searchResults.size() - 1)
                                             : (m_searchIndex - 1);
      } else {
        m_searchIndex = (m_searchIndex + 1) % m_searchResults.size();
      }
      wchar_t statusBuf[64];
      StringCchPrintfW(statusBuf, _countof(statusBuf), L"%zu / %zu",
                       m_searchIndex + 1, m_searchResults.size());
      SetSearchStatusText(statusBuf);
      if (navigate) {
        SelectNodeInTree(m_searchResults[m_searchIndex], true);
      }
    }
    return;
  }

  std::string queryUtf8;
  if (!TryUtf16ToUtf8(query, queryUtf8)) {
    CancelAsyncSearch();
    m_searchResults.clear();
    UpdateSearchNavButtons();
    SetSearchStatusText(L"0 / 0");
    return;
  }

  if (m_treeArena->NodeCount() < kAsyncSearchNodeThreshold) {
    CancelAsyncSearch();
    std::vector<uint32_t> hits;
    m_treeArena->SearchNodes(queryUtf8, hits, nullptr, 0);
    ApplySearchResults(0, query, std::move(hits), navigate);
    return;
  }

  // Large tree: dispatch to persistent background worker with cancellation token.
  EnsureBgWorkerStarted();
  const uint64_t nextGen =
      m_bgState->searchGen.fetch_add(1, std::memory_order_acq_rel) + 1;
  {
    std::lock_guard<std::mutex> lock(m_bgState->mtx);
    m_bgState->notifyHwnd = hContainer;
    m_bgState->pendingGen = nextGen;
    m_bgState->pendingArena = m_treeArena;
    m_bgState->pendingQueryUtf8 = std::move(queryUtf8);
    m_bgState->pendingQueryW = query;
    m_bgState->pendingNavigate = navigate;
    m_bgState->hasPendingJob = true;
    m_bgState->hasResult = false;
  }
  m_bgState->cv.notify_one();

  m_lastSearchQuery = query;
  m_searchResults.clear();
  m_searchIndex = 0;
  UpdateSearchNavButtons();
  SetSearchStatusText(L"...");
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

  const bool hasNode =
      (tvi.lParam > 0 && m_treeArena != nullptr && m_treeArena->IsValid() &&
       static_cast<size_t>(tvi.lParam - 1) < m_treeArena->NodeCount());
  const uint32_t nodeIdx =
      hasNode ? static_cast<uint32_t>(tvi.lParam - 1) : kInvalidNodeIndex;
  const bool isErrorNode =
      (!hasNode && !m_hasValidDoc && !m_lastParseError.empty());

  ScopedMenu hMenu(CreatePopupMenu());
  if (!hMenu)
    return;
  AppendMenuW(hMenu.get(), MF_STRING | (hasNode ? MF_ENABLED : MF_GRAYED),
              IDM_TV_COPY_KEY, L"Copy &Key");
  AppendMenuW(
      hMenu.get(),
      MF_STRING | ((hasNode || isErrorNode) ? MF_ENABLED : MF_GRAYED),
      IDM_TV_COPY_VALUE,
      isErrorNode ? L"Copy &Error Details" : L"Copy &Value");
  AppendMenuW(hMenu.get(), MF_STRING | (hasNode ? MF_ENABLED : MF_GRAYED),
              IDM_TV_COPY_PATH, L"Copy JSON &Pointer");
  AppendMenuW(hMenu.get(), MF_SEPARATOR, 0, nullptr);
  AppendMenuW(hMenu.get(), MF_STRING, IDM_TV_EXPAND_ALL, L"&Expand All");
  AppendMenuW(hMenu.get(), MF_STRING, IDM_TV_COLLAPSE_ALL, L"&Collapse All");

  SetForegroundWindow(hTree);
  const int cmd =
      TrackPopupMenu(hMenu.get(), TPM_LEFTALIGN | TPM_RIGHTBUTTON | TPM_RETURNCMD,
                     screenPt.x, screenPt.y, 0, hTree, nullptr);
  hMenu.reset();

  if (cmd == IDM_TV_COPY_KEY && hasNode) {
    CopyTextToClipboard(hTree, utf8_to_utf16(m_treeArena->DisplayKey(nodeIdx)));
  } else if (cmd == IDM_TV_COPY_PATH && hasNode) {
    const std::string ptr = m_treeArena->BuildJsonPointer(nodeIdx);
    CopyTextToClipboard(hTree, utf8_to_utf16(ptr));
  } else if (cmd == IDM_TV_COPY_VALUE && isErrorNode) {
    CopyTextToClipboard(hTree, m_lastParseError);
  } else if (cmd == IDM_TV_COPY_VALUE && hasNode) {
    const JsonTreeNode &node = m_treeArena->Node(nodeIdx);
    const std::string out =
        (node.kind == JsonNodeKind::kString)
            ? node.scalarText
            : m_treeArena->SerializeSubtree(nodeIdx, 2, m_options.ensureAscii);
    CopyTextToClipboard(hTree, utf8_to_utf16(out));
  } else if (cmd == IDM_TV_EXPAND_ALL) {
    bool hitLimit = false;
    {
      RedrawGuard guard(hTree, nullptr);
      SetTreeExpandedIterative(hTree, TreeView_GetRoot(hTree), TVE_EXPAND,
                               kMaxExpandAllBudget, hitLimit);
    }
    if (hitLimit && m_hWndLastView != nullptr && IsWindow(m_hWndLastView)) {
      Editor_SetStatusW(
          m_hWndLastView,
          L"Expand All capped at 5000 nodes to keep UI responsive.");
    }
  } else if (cmd == IDM_TV_COLLAPSE_ALL) {
    bool hitLimit = false;
    RedrawGuard guard(hTree, nullptr);
    SetTreeExpandedIterative(hTree, TreeView_GetRoot(hTree), TVE_COLLAPSE,
                             kMaxExpandAllBudget, hitLimit);
  }
}

void MyCFrame::ScheduleTreeViewSync() {
  m_pendingDocSync = true;
  if (m_hTreeView != nullptr && IsWindow(m_hTreeView)) {
    HWND hContainer = GetParent(m_hTreeView);
    if (hContainer != nullptr && IsWindow(hContainer)) {
      KillTimer(hContainer, kSearchDebounceTimerId);
      SetTimer(hContainer, kDocSyncTimerId, kDocSyncDebounceMs, nullptr);
    }
  }
}

void MyCFrame::UpdateTreeView(HWND hwndView, bool isAutoSync) {
  if (m_hTreeView == nullptr || !IsWindow(m_hTreeView))
    return;
  if (hwndView == nullptr || !IsWindow(hwndView))
    return;
  if (m_bUpdating)
    return;

  const HEEDOC targetDoc = GetActiveDocHandle(hwndView);
  const bool closeIfNonJson = isAutoSync && m_pendingCloseIfNonJson;
  m_pendingCloseIfNonJson = false;
  m_pendingDocSync = false;
  HWND hContainer = GetParent(m_hTreeView);
  if (hContainer != nullptr && IsWindow(hContainer)) {
    KillTimer(hContainer, kDocSyncTimerId);
    KillTimer(hContainer, kSearchDebounceTimerId);
  }

  CancelAsyncParse();
  CancelAsyncSearch();
  m_hWndLastView = hwndView;
  m_activeTreeDoc = targetDoc;
  m_hasValidDoc = false;
  m_docOutdated = false;
  m_lastParseError.clear();
  m_lastSearchQuery.clear();
  m_searchResults.clear();
  m_searchIndex = 0;
  m_treeArena.reset();
  m_nodeToTreeItem.clear();
  m_treeBuckets.clear();
  UpdateSearchNavButtons();

  const bool hasSearchQuery =
      (m_hSearchBox != nullptr && IsWindow(m_hSearchBox) &&
       GetWindowTextLengthW(m_hSearchBox) > 0);

  auto showPlaceholder = [&](const wchar_t *msg) {
    RedrawGuard guard(m_hTreeView, &m_bUpdating);
    TreeView_DeleteAllItems(m_hTreeView);
    TVINSERTSTRUCTW tvis{};
    tvis.hParent = TVI_ROOT;
    tvis.hInsertAfter = TVI_LAST;
    tvis.item.mask = TVIF_TEXT;
    tvis.item.pszText = const_cast<LPWSTR>(msg);
    TreeView_InsertItem(m_hTreeView, &tvis);
  };

  // Fast path: unmodified UTF-8 disk file -> direct sequential read on bg thread.
  const bool isModified = (Editor_GetModified(hwndView) != FALSE);
  const LRESULT encode = Editor_Info(hwndView, EI_GET_ENCODE, 0);
  const bool hostIsLarge = (Editor_Info(hwndView, EI_IS_LARGE_DOC, 0) != 0);
  std::wstring filePath;
  uint64_t diskSize = 0;
  if (!isModified && encode == CODEPAGE_UTF8) {
    filePath = TryGetDocumentFilePath(hwndView);
    if (!filePath.empty() && TryQueryFileSize(filePath, diskSize) &&
        diskSize <= kMaxDiskFastReadBytes) {
      const bool deferLarge =
          isAutoSync &&
          (hostIsLarge || diskSize > static_cast<uint64_t>(kMaxAutoSyncDocChars) * 2ull);
      if (deferLarge) {
        if (UiTheme::ShouldCloseTreeAfterDocClose(
                closeIfNonJson, false, false, true,
                UiTheme::IsJsonFileExtension(filePath))) {
          CloseTreeView(hwndView);
          return;
        }
        showPlaceholder(L"(Large document - click Refresh to parse JSON)");
        m_docOutdated = true;
        if (!hasSearchQuery)
          SetSearchStatusText(L"Outdated");
        return;
      }
      if (diskSize == 0) {
        ApplyParseResult(targetDoc, true, false, nullptr, L"", isAutoSync,
                         closeIfNonJson, hasSearchQuery);
        return;
      }
      const bool hasSig = (Editor_Info(hwndView, EI_GET_SIGNATURE, 0) != 0);
      if (diskSize >= kAsyncParseByteThreshold && hContainer != nullptr &&
          IsWindow(hContainer)) {
        showPlaceholder(L"Loading JSON...");
        SetSearchStatusText(L"Loading...");
        EnsureBgWorkerStarted();
        const uint64_t nextGen =
            m_bgState->parseGen.fetch_add(1, std::memory_order_acq_rel) + 1;
        {
          std::lock_guard<std::mutex> lock(m_bgState->mtx);
          m_bgState->notifyHwnd = hContainer;
          m_bgState->pendingParseGen = nextGen;
          m_bgState->pendingParseDoc = targetDoc;
          m_bgState->pendingFilePath = std::move(filePath);
          m_bgState->pendingDocTextW.clear();
          m_bgState->pendingStripBom = hasSig;
          m_bgState->pendingAllowJson5 = m_options.allowJson5;
          m_bgState->pendingIsAutoSync = isAutoSync;
          m_bgState->pendingCloseIfNonJson = closeIfNonJson;
          m_bgState->pendingHasSearchQuery = hasSearchQuery;
          m_bgState->hasPendingParse = true;
          m_bgState->hasParseResult = false;
        }
        m_bgState->cv.notify_one();
        return;
      }
      std::string utf8;
      if (ReadUtf8FileDirect(filePath, hasSig, utf8, nullptr, 0)) {
        if (IsWhitespaceOnlyUtf8(utf8)) {
          ApplyParseResult(targetDoc, true, false, nullptr, L"", isAutoSync,
                           closeIfNonJson, hasSearchQuery);
          return;
        }
        auto arena = std::make_shared<JsonTreeArena>();
        std::string errUtf8;
        const bool ok = arena->Parse(utf8, m_options.allowJson5, errUtf8);
        ApplyParseResult(targetDoc, false, ok, ok ? arena : nullptr,
                         ok ? L"" : utf8_to_utf16(errUtf8), isAutoSync,
                         closeIfNonJson, hasSearchQuery);
        return;
      }
    }
  }

  // Fallback path: read document text from EmEditor (modified, untitled, or non-UTF-8).
  if (filePath.empty()) {
    filePath = TryGetDocumentFilePath(hwndView);
  }
  const bool isLargeDoc = isAutoSync && hostIsLarge;
  bool exceededAutoSyncLimit = false;
  std::wstring wText =
      isLargeDoc ? std::wstring{}
                 : ReadDocumentTextW(hwndView,
                                     isAutoSync ? kMaxAutoSyncDocChars : 0,
                                     &exceededAutoSyncLimit);
  if (UiTheme::ShouldDeferAutoSync(
          isAutoSync, isLargeDoc,
          exceededAutoSyncLimit ? (kMaxAutoSyncDocChars + 1) : wText.size(),
          kMaxAutoSyncDocChars)) {
    if (UiTheme::ShouldCloseTreeAfterDocClose(
            closeIfNonJson, false, false, true,
            UiTheme::IsJsonFileExtension(filePath))) {
      CloseTreeView(hwndView);
      return;
    }
    showPlaceholder(L"(Large document - click Refresh to parse JSON)");
    m_docOutdated = true;
    if (!hasSearchQuery) {
      SetSearchStatusText(L"Outdated");
    }
    return;
  }
  if (IsWhitespaceOnlyW(wText)) {
    ApplyParseResult(targetDoc, true, false, nullptr, L"", isAutoSync,
                     closeIfNonJson, hasSearchQuery);
    return;
  }
  if (wText.size() >= kAsyncParseCharThreshold && hContainer != nullptr &&
      IsWindow(hContainer)) {
    showPlaceholder(L"Loading JSON...");
    SetSearchStatusText(L"Loading...");
    EnsureBgWorkerStarted();
    const uint64_t nextGen =
        m_bgState->parseGen.fetch_add(1, std::memory_order_acq_rel) + 1;
    {
      std::lock_guard<std::mutex> lock(m_bgState->mtx);
      m_bgState->notifyHwnd = hContainer;
      m_bgState->pendingParseGen = nextGen;
      m_bgState->pendingParseDoc = targetDoc;
      m_bgState->pendingFilePath.clear();
      m_bgState->pendingDocTextW = std::move(wText);
      m_bgState->pendingStripBom = false;
      m_bgState->pendingAllowJson5 = m_options.allowJson5;
      m_bgState->pendingIsAutoSync = isAutoSync;
      m_bgState->pendingCloseIfNonJson = closeIfNonJson;
      m_bgState->pendingHasSearchQuery = hasSearchQuery;
      m_bgState->hasPendingParse = true;
      m_bgState->hasParseResult = false;
    }
    m_bgState->cv.notify_one();
    return;
  }

  std::string utf8Text;
  if (!TryUtf16ToUtf8(wText, utf8Text)) {
    ApplyParseResult(targetDoc, false, false, nullptr,
                     L"Document too large or encoding conversion failed.",
                     isAutoSync, closeIfNonJson, hasSearchQuery);
    return;
  }
  auto arena = std::make_shared<JsonTreeArena>();
  std::string errUtf8;
  const bool ok = arena->Parse(utf8Text, m_options.allowJson5, errUtf8);
  ApplyParseResult(targetDoc, false, ok, ok ? arena : nullptr,
                   ok ? L"" : utf8_to_utf16(errUtf8), isAutoSync,
                   closeIfNonJson, hasSearchQuery);
}

bool MyCFrame::OpenTreeViewWindow(HWND hwndView) {
  if (m_hCustomBar != nullptr && IsWindow(m_hCustomBar)) {
    return true;
  }

  if (!s_treeClassRegistered) {
    WNDCLASSEXW wcx{};
    wcx.cbSize = sizeof(wcx);
    wcx.lpfnWndProc = CustomBarProc;
    wcx.hInstance = EEGetInstanceHandle();
    wcx.lpszClassName = kTreeViewClassName;
    wcx.hbrBackground = nullptr;
    if (RegisterClassExW(&wcx) != 0 ||
        GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
      s_treeClassRegistered = true;
    } else {
      Editor_SetStatusW(hwndView,
                        L"Failed to register JSON TreeView window class.");
      return false;
    }
  }

  INITCOMMONCONTROLSEX icex{};
  icex.dwSize = sizeof(icex);
  icex.dwICC = ICC_TREEVIEW_CLASSES;
  InitCommonControlsEx(&icex);

  HWND hContainer = CreateWindowExW(
      0, kTreeViewClassName, L"",
      WS_CHILD | WS_VISIBLE | WS_CLIPCHILDREN | WS_CLIPSIBLINGS, 0, 0, 240, 400,
      hwndView, nullptr, EEGetInstanceHandle(), nullptr);
  if (hContainer == nullptr)
    return false;

  m_hSearchBox = CreateWindowExW(
      WS_EX_CLIENTEDGE, L"EDIT", L"",
      WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_LEFT, 0, 0, 120, 24,
      hContainer, reinterpret_cast<HMENU>(IDC_TXT_SEARCH),
      EEGetInstanceHandle(), nullptr);

  m_hBtnClear = CreateWindowExW(
      0, L"BUTTON", L"\x00D7", WS_CHILD | BS_PUSHBUTTON, 120, 0, 24, 24,
      hContainer, reinterpret_cast<HMENU>(IDC_BTN_SEARCH_CLEAR),
      EEGetInstanceHandle(), nullptr);

  m_hBtnPrev = CreateWindowExW(
      0, L"BUTTON", L"\x2191", WS_CHILD | BS_PUSHBUTTON, 146, 0, 24, 24,
      hContainer, reinterpret_cast<HMENU>(IDC_BTN_SEARCH_PREV),
      EEGetInstanceHandle(), nullptr);

  m_hBtnNext = CreateWindowExW(
      0, L"BUTTON", L"\x2193", WS_CHILD | BS_PUSHBUTTON, 172, 0, 24, 24,
      hContainer, reinterpret_cast<HMENU>(IDC_BTN_SEARCH_NEXT),
      EEGetInstanceHandle(), nullptr);

  m_hSearchStatus = CreateWindowExW(
      0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTER | SS_CENTERIMAGE,
      198, 0, 56, 24, hContainer,
      reinterpret_cast<HMENU>(IDC_LBL_SEARCH_STATUS), EEGetInstanceHandle(),
      nullptr);

  m_hBtnRefresh = CreateWindowExW(
      0, L"BUTTON", L"Refresh", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 256, 0,
      64, 24, hContainer, reinterpret_cast<HMENU>(IDC_REFRESH_BUTTON),
      EEGetInstanceHandle(), nullptr);

  m_hTreeView = CreateWindowExW(
      WS_EX_CLIENTEDGE, WC_TREEVIEWW, L"",
      WS_CHILD | WS_VISIBLE | TVS_HASLINES | TVS_HASBUTTONS | TVS_LINESATROOT |
          TVS_SHOWSELALWAYS | TVS_INFOTIP | WS_HSCROLL | WS_VSCROLL,
      0, 26, 240, 374, hContainer, reinterpret_cast<HMENU>(IDC_TREE_VIEW),
      EEGetInstanceHandle(), nullptr);

  if (m_hSearchBox != nullptr) {
    SetWindowSubclass(m_hSearchBox, SearchBoxSubclassProc, kSearchSubclassId,
                      reinterpret_cast<DWORD_PTR>(this));
  }

  RefreshThemeAndDpi(hwndView);
  LayoutCustomBar(hContainer);

  SetWindowLongPtrW(hContainer, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));

  CUSTOM_BAR_INFO cbi{};
  cbi.cbSize = sizeof(cbi);
  switch (m_options.treeDockPos) {
  case TreeDockPos::kLeft:
    cbi.iPos = CUSTOM_BAR_LEFT;
    break;
  case TreeDockPos::kBottom:
    cbi.iPos = CUSTOM_BAR_BOTTOM;
    break;
  case TreeDockPos::kRight:
  default:
    cbi.iPos = CUSTOM_BAR_RIGHT;
    break;
  }
  cbi.pszTitle = L"JSON TreeView";
  cbi.hwndClient = hContainer;

  m_nBarID = Editor_CustomBarOpen(hwndView, &cbi);
  if (m_nBarID > 0) {
    m_hCustomBar = cbi.hwndCustomBar;
    return true;
  }
  DestroyWindow(hContainer);
  ResetCustomBarState();
  return false;
}

void MyCFrame::ToggleTreeView(HWND hwndView) {
  const HEEDOC curDoc = GetActiveDocHandle(hwndView);
  if (m_hCustomBar != nullptr && IsWindow(m_hCustomBar)) {
    if (curDoc != nullptr) {
      m_docTreeSessions.erase(curDoc);
    }
    if (m_activeTreeDoc != nullptr) {
      m_docTreeSessions.erase(m_activeTreeDoc);
    }
    CloseTreeView(hwndView);
    return;
  }

  if (curDoc != nullptr) {
    DocTreeSession &sess = m_docTreeSessions[curDoc];
    sess.lastUsedSeq = ++m_docSessionSeq;
  }
  if (OpenTreeViewWindow(hwndView)) {
    m_activeTreeDoc = curDoc;
    UpdateTreeView(hwndView, false);
  }
}

// --------------------------------------------------------------------------------
// Options 对话框
// --------------------------------------------------------------------------------

namespace {

constexpr int kOptPageCount = 4;

const int kPage0Controls[] = {
    IDC_GRP_JSON_BASIC, IDC_LBL_EOL, IDC_RDO_EOL_AUTO, IDC_RDO_EOL_WIN,
    IDC_RDO_EOL_UNIX, IDC_CHK_ALLOW_JSON5, IDC_CHK_ENSURE_ASCII,
    IDC_GRP_JSON_FMT, IDC_LBL_INDENT, IDC_RDO_INDENT_2, IDC_RDO_INDENT_4,
    IDC_RDO_INDENT_8, IDC_RDO_INDENT_TAB,
    IDC_CHK_MIN_KEEP_COMMENTS, IDC_CHK_FORMAT_KEEP_INDENT,
    IDC_GRP_TREEVIEW, IDC_LBL_TREE_DOCK, IDC_CMB_TREE_DOCK,
};

const int kPage1Controls[] = {
    IDC_GRP_B64_TABLE, IDC_LBL_B64_PRESET, IDC_CMB_B64_PRESET,
    IDC_LBL_B64_ALPHA, IDC_LBL_B64_STATUS, IDC_EDT_B64_ALPHABET,
    IDC_LBL_B64_PAD, IDC_CMB_B64_PAD,
    IDC_GRP_B64_BEHAVIOR, IDC_LBL_B64_WRAP, IDC_CMB_B64_WRAP,
    IDC_CHK_B64_STRICT, IDC_GRP_B64_PREVIEW, IDC_LBL_B64_SAMPLE,
    IDC_EDT_B64_PREVIEW,
};

const int kPage2Controls[] = {
    IDC_GRP_ENC_HEX, IDC_LBL_HEX_CASE, IDC_CMB_HEX_CASE,
    IDC_LBL_HEX_SEP, IDC_CMB_HEX_SEP, IDC_GRP_ENC_URL,
    IDC_LBL_URL_SPACE, IDC_CMB_URL_SPACE, IDC_CHK_URL_DECODE_PLUS,
    IDC_CHK_HTML_NON_ASCII, IDC_GRP_ENC_PREVIEW,
    IDC_LBL_ENC_HEX_SAMPLE, IDC_EDT_ENC_HEX_PREVIEW,
    IDC_LBL_ENC_URL_SAMPLE, IDC_EDT_ENC_URL_PREVIEW,
};

const int kPage3Controls[] = {
    IDC_GRP_HASH, IDC_LBL_HASH_FMT, IDC_CMB_HASH_FMT,
    IDC_LBL_HASH_ACT, IDC_CMB_HASH_ACT, IDC_GRP_TIME,
    IDC_LBL_TIME_TZ, IDC_CMB_TIME_TZ, IDC_LBL_TIME_FMT,
    IDC_CMB_TIME_FMT, IDC_LBL_TIME_UNIT, IDC_CMB_TIME_UNIT,
    IDC_GRP_HT_PREVIEW, IDC_LBL_HASH_SAMPLE, IDC_EDT_HASH_PREVIEW,
    IDC_LBL_TIME_SAMPLE, IDC_EDT_TIME_PREVIEW,
};

const int kAllGroupBoxes[] = {
    IDC_GRP_JSON_BASIC, IDC_GRP_JSON_FMT, IDC_GRP_TREEVIEW,
    IDC_GRP_B64_TABLE, IDC_GRP_B64_BEHAVIOR, IDC_GRP_B64_PREVIEW,
    IDC_GRP_ENC_HEX, IDC_GRP_ENC_URL, IDC_GRP_ENC_PREVIEW,
    IDC_GRP_HASH, IDC_GRP_TIME, IDC_GRP_HT_PREVIEW,
};

const int kPage0Groups[] = {IDC_GRP_JSON_BASIC, IDC_GRP_JSON_FMT,
                            IDC_GRP_TREEVIEW};
const int kPage1Groups[] = {IDC_GRP_B64_TABLE, IDC_GRP_B64_BEHAVIOR,
                            IDC_GRP_B64_PREVIEW};
const int kPage2Groups[] = {IDC_GRP_ENC_HEX, IDC_GRP_ENC_URL,
                            IDC_GRP_ENC_PREVIEW};
const int kPage3Groups[] = {IDC_GRP_HASH, IDC_GRP_TIME, IDC_GRP_HT_PREVIEW};

constexpr UINT_PTR kOptNavSubclassId = 2;

enum class OptNoticeKind {
  kNone = 0,
  kInfo = 1,
  kError = 2,
};

struct OptionsDlgContext {
  struct ControlAnchor {
    int ctrlId = 0;
    UiTheme::DialogRect initRect{};
    uint8_t flags = 0;
  };

  MyCFrame *frame = nullptr;
  HFONT monoFont = nullptr;
  HFONT titleFont = nullptr;
  HFONT sectionFont = nullptr;
  HFONT navBoldFont = nullptr;
  HBRUSH canvasBrush = nullptr;
  HBRUSH sidebarBrush = nullptr;
  HBRUSH cardBrush = nullptr;
  HICON navIcons[kOptPageCount]{};
  UiTheme::OptionsThemePalette theme{};
  bool suppressB64Events = false;
  bool b64Valid = true;
  bool isVeryDark = false;
  bool highContrast = false;
  UINT dpi = 96;
  int currentPage = 0;
  int navHoverIndex = -1;
  int sidebarWidthPx = 0;
  int footerTopOffset = 0;
  OptNoticeKind noticeKind = OptNoticeKind::kNone;
  int minClientW = 0;
  int minClientH = 0;
  int minTrackW = 0;
  int minTrackH = 0;
  int initClientW = 0;
  int initClientH = 0;
  UiTheme::DialogRect initPadComboRect{};
  int initPadEditW = 0;
  int initPadEditH = 0;
  std::vector<ControlAnchor> anchors;

  ~OptionsDlgContext() {
    auto delFont = [](HFONT &f) {
      if (f != nullptr) {
        DeleteObject(f);
        f = nullptr;
      }
    };
    auto delBrush = [](HBRUSH &b) {
      if (b != nullptr) {
        DeleteObject(b);
        b = nullptr;
      }
    };
    delFont(monoFont);
    delFont(titleFont);
    delFont(sectionFont);
    delFont(navBoldFont);
    delBrush(canvasBrush);
    delBrush(sidebarBrush);
    delBrush(cardBrush);
    for (HICON &hIcon : navIcons) {
      if (hIcon != nullptr) {
        DestroyIcon(hIcon);
        hIcon = nullptr;
      }
    }
  }
};

LRESULT CALLBACK OptionsNavSubclassProc(HWND hWnd, UINT uMsg, WPARAM wParam,
                                        LPARAM lParam, UINT_PTR uIdSubclass,
                                        DWORD_PTR dwRefData) {
  OptionsDlgContext *ctx = reinterpret_cast<OptionsDlgContext *>(dwRefData);
  if (uMsg == WM_NCDESTROY) {
    RemoveWindowSubclass(hWnd, OptionsNavSubclassProc, uIdSubclass);
    return DefSubclassProc(hWnd, uMsg, wParam, lParam);
  }
  if (uMsg == WM_MOUSEMOVE && ctx != nullptr) {
    TRACKMOUSEEVENT tme{};
    tme.cbSize = sizeof(tme);
    tme.dwFlags = TME_LEAVE;
    tme.hwndTrack = hWnd;
    TrackMouseEvent(&tme);

    const LRESULT hit = SendMessageW(hWnd, LB_ITEMFROMPOINT, 0, lParam);
    const int idx = (HIWORD(hit) == 0) ? LOWORD(hit) : -1;
    if (idx != ctx->navHoverIndex) {
      const int oldIdx = ctx->navHoverIndex;
      ctx->navHoverIndex = idx;
      RECT rc{};
      if (oldIdx >= 0 &&
          SendMessageW(hWnd, LB_GETITEMRECT, oldIdx,
                       reinterpret_cast<LPARAM>(&rc)) != LB_ERR) {
        InvalidateRect(hWnd, &rc, FALSE);
      }
      if (idx >= 0 &&
          SendMessageW(hWnd, LB_GETITEMRECT, idx,
                       reinterpret_cast<LPARAM>(&rc)) != LB_ERR) {
        InvalidateRect(hWnd, &rc, FALSE);
      }
    }
  } else if (uMsg == WM_MOUSELEAVE && ctx != nullptr) {
    if (ctx->navHoverIndex >= 0) {
      const int oldIdx = ctx->navHoverIndex;
      ctx->navHoverIndex = -1;
      RECT rc{};
      if (SendMessageW(hWnd, LB_GETITEMRECT, oldIdx,
                       reinterpret_cast<LPARAM>(&rc)) != LB_ERR) {
        InvalidateRect(hWnd, &rc, FALSE);
      }
    }
  }
  return DefSubclassProc(hWnd, uMsg, wParam, lParam);
}

std::wstring UnescapeMnemonics(const std::wstring &s) {
  std::wstring out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    if (s[i] == L'&' && i + 1 < s.size() && s[i + 1] == L'&') {
      out.push_back(L'&');
      ++i;
    } else {
      out.push_back(s[i]);
    }
  }
  return out;
}

void CaptureOptionsAnchors(HWND hwndDlg, OptionsDlgContext *ctx) {
  if (ctx == nullptr || hwndDlg == nullptr || !IsWindow(hwndDlg))
    return;

  RECT rcWin{};
  RECT rcCli{};
  int nonClientW = 0;
  int nonClientH = 0;
  if (GetClientRect(hwndDlg, &rcCli) != FALSE) {
    ctx->initClientW = static_cast<int>(rcCli.right - rcCli.left);
    ctx->initClientH = static_cast<int>(rcCli.bottom - rcCli.top);
  }
  if (GetWindowRect(hwndDlg, &rcWin) != FALSE) {
    nonClientW =
        static_cast<int>(rcWin.right - rcWin.left) - ctx->initClientW;
    nonClientH =
        static_cast<int>(rcWin.bottom - rcWin.top) - ctx->initClientH;
  }

  auto getChildRect = [hwndDlg](int ctrlId, RECT &out) -> bool {
    HWND hCtrl = GetDlgItem(hwndDlg, ctrlId);
    if (hCtrl == nullptr || GetWindowRect(hCtrl, &out) == FALSE)
      return false;
    MapWindowPoints(nullptr, hwndDlg, reinterpret_cast<LPPOINT>(&out), 2);
    return true;
  };

  const int dpiInt = static_cast<int>(ctx->dpi);
  int rightPad = MulDiv(24, dpiInt, 96);
  RECT rcGrpBasic{};
  RECT rcTreeCmb{};
  if (getChildRect(IDC_GRP_JSON_BASIC, rcGrpBasic) &&
      getChildRect(IDC_CMB_TREE_DOCK, rcTreeCmb)) {
    rightPad = static_cast<int>(rcGrpBasic.right - rcTreeCmb.right) +
               (ctx->initClientW - static_cast<int>(rcGrpBasic.right));
  }

  int maxFixedRight = 0;
  RECT rcTmp{};
  if (getChildRect(IDC_RDO_EOL_UNIX, rcTmp)) {
    maxFixedRight =
        (std::max)(maxFixedRight, static_cast<int>(rcTmp.right) + rightPad);
  }
  if (getChildRect(IDC_RDO_INDENT_TAB, rcTmp)) {
    maxFixedRight =
        (std::max)(maxFixedRight, static_cast<int>(rcTmp.right) + rightPad);
  }
  RECT rcAlpha{};
  RECT rcStatus{};
  if (getChildRect(IDC_LBL_B64_ALPHA, rcAlpha) &&
      getChildRect(IDC_LBL_B64_STATUS, rcStatus)) {
    const int b64RowMinRight = static_cast<int>(rcAlpha.right) +
                               MulDiv(8, dpiInt, 96) +
                               static_cast<int>(rcStatus.right - rcStatus.left) +
                               rightPad;
    maxFixedRight = (std::max)(maxFixedRight, b64RowMinRight);
  }

  int minComboRight = 0;
  if (getChildRect(IDC_CMB_TREE_DOCK, rcTreeCmb)) {
    minComboRight =
        static_cast<int>(rcTreeCmb.left) + MulDiv(195, dpiInt, 96) + rightPad;
  }

  int maxCardBottom = 0;
  for (int grpId : kAllGroupBoxes) {
    if (getChildRect(grpId, rcTmp)) {
      maxCardBottom = (std::max)(maxCardBottom, static_cast<int>(rcTmp.bottom));
    }
  }

  int footerBandHeight = 0;
  if (getChildRect(IDC_LBL_OPT_ERROR, rcTmp)) {
    footerBandHeight = ctx->initClientH - static_cast<int>(rcTmp.top);
  }

  const UiTheme::OptionsMinSize minSz = UiTheme::ComputeOptionsMinSize(
      ctx->initClientW, ctx->initClientH, maxFixedRight, minComboRight,
      maxCardBottom, footerBandHeight, MulDiv(4, dpiInt, 96));
  ctx->minClientW = minSz.minClientW;
  ctx->minClientH = minSz.minClientH;
  ctx->minTrackW = ctx->minClientW + nonClientW;
  ctx->minTrackH = ctx->minClientH + nonClientH;

  ctx->anchors.clear();
  auto addAnchor = [hwndDlg, ctx](int ctrlId, uint8_t flags) {
    HWND hCtrl = GetDlgItem(hwndDlg, ctrlId);
    if (hCtrl == nullptr)
      return;
    RECT rc{};
    if (GetWindowRect(hCtrl, &rc) == FALSE)
      return;
    MapWindowPoints(nullptr, hwndDlg, reinterpret_cast<LPPOINT>(&rc), 2);
    ctx->anchors.push_back(
        {ctrlId,
         {static_cast<int>(rc.left), static_cast<int>(rc.top),
          static_cast<int>(rc.right), static_cast<int>(rc.bottom)},
         flags});
  };

  constexpr uint8_t kLTB =
      UiTheme::kAnchorLeft | UiTheme::kAnchorTop | UiTheme::kAnchorBottom;
  constexpr uint8_t kLTR =
      UiTheme::kAnchorLeft | UiTheme::kAnchorTop | UiTheme::kAnchorRight;
  constexpr uint8_t kTR = UiTheme::kAnchorTop | UiTheme::kAnchorRight;
  constexpr uint8_t kLRB =
      UiTheme::kAnchorLeft | UiTheme::kAnchorRight | UiTheme::kAnchorBottom;
  constexpr uint8_t kLB = UiTheme::kAnchorLeft | UiTheme::kAnchorBottom;
  constexpr uint8_t kRB = UiTheme::kAnchorRight | UiTheme::kAnchorBottom;

  addAnchor(IDC_OPT_NAV, kLTB);

  const int kStretchLTR[] = {
      // Page header
      IDC_LBL_OPT_PAGE_TITLE, IDC_LBL_OPT_PAGE_SUBTITLE,
      // GroupBoxes / Cards (all 4 pages)
      IDC_GRP_JSON_BASIC, IDC_GRP_JSON_FMT, IDC_GRP_TREEVIEW,
      IDC_GRP_B64_TABLE, IDC_GRP_B64_BEHAVIOR, IDC_GRP_B64_PREVIEW,
      IDC_GRP_ENC_HEX, IDC_GRP_ENC_URL, IDC_GRP_ENC_PREVIEW,
      IDC_GRP_HASH, IDC_GRP_TIME, IDC_GRP_HT_PREVIEW,
      // Stretchable controls
      IDC_CHK_ALLOW_JSON5, IDC_CHK_ENSURE_ASCII,
      IDC_CHK_MIN_KEEP_COMMENTS, IDC_CHK_FORMAT_KEEP_INDENT, IDC_CMB_TREE_DOCK,
      IDC_CMB_B64_PRESET, IDC_EDT_B64_ALPHABET, IDC_CMB_B64_WRAP,
      IDC_CHK_B64_STRICT, IDC_EDT_B64_PREVIEW, IDC_CMB_HEX_CASE,
      IDC_CMB_HEX_SEP, IDC_CMB_URL_SPACE, IDC_CHK_URL_DECODE_PLUS,
      IDC_CHK_HTML_NON_ASCII, IDC_EDT_ENC_HEX_PREVIEW, IDC_EDT_ENC_URL_PREVIEW,
      IDC_CMB_HASH_FMT, IDC_CMB_HASH_ACT, IDC_CMB_TIME_TZ, IDC_CMB_TIME_FMT,
      IDC_CMB_TIME_UNIT, IDC_EDT_HASH_PREVIEW, IDC_EDT_TIME_PREVIEW,
  };
  for (int id : kStretchLTR) {
    addAnchor(id, kLTR);
  }

  addAnchor(IDC_LBL_B64_STATUS, kTR);
  addAnchor(IDC_LBL_OPT_ERROR, kLRB);
  addAnchor(IDC_OPT_DIVIDER, kLRB);
  addAnchor(IDC_BTN_RESET_DEFAULTS, kLB);
  addAnchor(IDOK, kRB);
  addAnchor(IDCANCEL, kRB);

  // Capture sidebar width & footer divider offset for Fluent WM_ERASEBKGND.
  if (HWND hNav = GetDlgItem(hwndDlg, IDC_OPT_NAV)) {
    RECT rc{};
    if (GetWindowRect(hNav, &rc) != FALSE) {
      MapWindowPoints(nullptr, hwndDlg, reinterpret_cast<LPPOINT>(&rc), 2);
      ctx->sidebarWidthPx =
          static_cast<int>(rc.right) + MulDiv(6, static_cast<int>(ctx->dpi), 96);
    }
  }
  if (HWND hDiv = GetDlgItem(hwndDlg, IDC_OPT_DIVIDER)) {
    RECT rc{};
    if (GetWindowRect(hDiv, &rc) != FALSE) {
      MapWindowPoints(nullptr, hwndDlg, reinterpret_cast<LPPOINT>(&rc), 2);
      ctx->footerTopOffset = ctx->initClientH - static_cast<int>(rc.top);
    }
  }

  // Capture Base64 Padding combo/edit initial rects for dynamic Custom split.
  if (HWND hPadCombo = GetDlgItem(hwndDlg, IDC_CMB_B64_PAD)) {
    RECT rc{};
    if (GetWindowRect(hPadCombo, &rc) != FALSE) {
      MapWindowPoints(nullptr, hwndDlg, reinterpret_cast<LPPOINT>(&rc), 2);
      ctx->initPadComboRect = {static_cast<int>(rc.left),
                               static_cast<int>(rc.top),
                               static_cast<int>(rc.right),
                               static_cast<int>(rc.bottom)};
    }
  }
  if (HWND hPadEdit = GetDlgItem(hwndDlg, IDC_EDT_B64_PAD)) {
    RECT rc{};
    if (GetWindowRect(hPadEdit, &rc) != FALSE) {
      ctx->initPadEditW = static_cast<int>(rc.right - rc.left);
      ctx->initPadEditH = static_cast<int>(rc.bottom - rc.top);
    }
  }
}

void ApplyEditVerticalCenter(HWND hEdit, int padX) {
  if (hEdit == nullptr || !IsWindow(hEdit))
    return;
  RECT rc{};
  if (GetClientRect(hEdit, &rc) == FALSE)
    return;

  HFONT hFont = reinterpret_cast<HFONT>(
      SendMessageW(hEdit, WM_GETFONT, 0, 0));
  if (hFont == nullptr) {
    HWND hParent = GetParent(hEdit);
    if (hParent != nullptr) {
      hFont = reinterpret_cast<HFONT>(SendMessageW(hParent, WM_GETFONT, 0, 0));
    }
  }

  int textH = 0;
  HDC hdc = GetDC(hEdit);
  if (hdc != nullptr) {
    HGDIOBJ oldFont = (hFont != nullptr) ? SelectObject(hdc, hFont) : nullptr;
    TEXTMETRICW tm{};
    if (GetTextMetricsW(hdc, &tm) != FALSE) {
      textH = static_cast<int>(tm.tmHeight);
    }
    if (oldFont != nullptr) {
      SelectObject(hdc, oldFont);
    }
    ReleaseDC(hEdit, hdc);
  }

  const UiTheme::DialogRect tr = UiTheme::ComputeEditTextRect(
      static_cast<int>(rc.right - rc.left),
      static_cast<int>(rc.bottom - rc.top), textH, padX);
  RECT rcFmt{tr.left, tr.top, tr.right, tr.bottom};
  SendMessageW(hEdit, EM_SETRECT, 0, reinterpret_cast<LPARAM>(&rcFmt));
}

void ApplyAllOptionsEditPadding(HWND hwndDlg, const OptionsDlgContext *ctx) {
  if (hwndDlg == nullptr || ctx == nullptr)
    return;
  const int pad = MulDiv(6, static_cast<int>(ctx->dpi), 96);
  ApplyEditVerticalCenter(GetDlgItem(hwndDlg, IDC_EDT_B64_ALPHABET), pad);
  ApplyEditVerticalCenter(GetDlgItem(hwndDlg, IDC_EDT_B64_PAD), 0);
  ApplyEditVerticalCenter(GetDlgItem(hwndDlg, IDC_EDT_B64_PREVIEW), pad);
  ApplyEditVerticalCenter(GetDlgItem(hwndDlg, IDC_EDT_ENC_HEX_PREVIEW), pad);
  ApplyEditVerticalCenter(GetDlgItem(hwndDlg, IDC_EDT_ENC_URL_PREVIEW), pad);
  ApplyEditVerticalCenter(GetDlgItem(hwndDlg, IDC_EDT_HASH_PREVIEW), pad);
  ApplyEditVerticalCenter(GetDlgItem(hwndDlg, IDC_EDT_TIME_PREVIEW), pad);
}

void SyncBase64PadLayout(HWND hwndDlg, const OptionsDlgContext *ctx,
                         bool page1Visible) {
  HWND hCombo = GetDlgItem(hwndDlg, IDC_CMB_B64_PAD);
  HWND hPad = GetDlgItem(hwndDlg, IDC_EDT_B64_PAD);
  if (hCombo == nullptr || hPad == nullptr || ctx == nullptr)
    return;

  const bool isCustom =
      (SendMessageW(hCombo, CB_GETCURSEL, 0, 0) == 3);

  if (ctx->initPadComboRect.right > ctx->initPadComboRect.left) {
    RECT rcCli{};
    GetClientRect(hwndDlg, &rcCli);
    const int minW = (ctx->minClientW > 0) ? ctx->minClientW : ctx->initClientW;
    const int deltaW =
        (std::max)(minW, static_cast<int>(rcCli.right - rcCli.left)) -
        ctx->initClientW;
    const UiTheme::DialogRect fullCombo = UiTheme::ComputeAnchoredRect(
        ctx->initPadComboRect, deltaW, 0,
        UiTheme::kAnchorLeft | UiTheme::kAnchorTop | UiTheme::kAnchorRight);
    const int gap = MulDiv(4, static_cast<int>(ctx->dpi), 96);
    const UiTheme::SplitControlRects split = UiTheme::ComputeSplitComboRects(
        fullCombo, ctx->initPadEditW, gap, isCustom);

    SetWindowPos(hCombo, nullptr, split.primary.left, split.primary.top,
                 split.primary.right - split.primary.left,
                 split.primary.bottom - split.primary.top,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    if (isCustom) {
      SetWindowPos(hPad, nullptr, split.aux.left, split.aux.top,
                   split.aux.right - split.aux.left, ctx->initPadEditH,
                   SWP_NOZORDER | SWP_NOACTIVATE);
    }
  }

  const bool showPad = page1Visible && isCustom;
  ShowWindow(hPad, showPad ? SW_SHOW : SW_HIDE);
  EnableWindow(hPad, showPad ? TRUE : FALSE);
  if (showPad) {
    ApplyEditVerticalCenter(hPad, 0);
  }
}

void LayoutOptionsDialog(HWND hwndDlg, const OptionsDlgContext *ctx,
                         int clientW, int clientH) {
  if (ctx == nullptr || ctx->anchors.empty() || hwndDlg == nullptr ||
      !IsWindow(hwndDlg)) {
    return;
  }

  const int minW = (ctx->minClientW > 0) ? ctx->minClientW : ctx->initClientW;
  const int minH = (ctx->minClientH > 0) ? ctx->minClientH : ctx->initClientH;
  const int deltaW = (std::max)(minW, clientW) - ctx->initClientW;
  const int deltaH = (std::max)(minH, clientH) - ctx->initClientH;

  HDWP hdwp = BeginDeferWindowPos(static_cast<int>(ctx->anchors.size()));
  for (const auto &a : ctx->anchors) {
    HWND hCtrl = GetDlgItem(hwndDlg, a.ctrlId);
    if (hCtrl == nullptr)
      continue;
    const UiTheme::DialogRect r =
        UiTheme::ComputeAnchoredRect(a.initRect, deltaW, deltaH, a.flags);
    const int w = r.right - r.left;
    const int h = r.bottom - r.top;
    if (hdwp != nullptr) {
      hdwp = DeferWindowPos(hdwp, hCtrl, nullptr, r.left, r.top, w, h,
                            SWP_NOZORDER | SWP_NOACTIVATE);
    } else {
      SetWindowPos(hCtrl, nullptr, r.left, r.top, w, h,
                   SWP_NOZORDER | SWP_NOACTIVATE);
    }
  }
  if (hdwp != nullptr) {
    EndDeferWindowPos(hdwp);
  }
  const bool onPage1 =
      (SendDlgItemMessageW(hwndDlg, IDC_OPT_NAV, LB_GETCURSEL, 0, 0) == 1);
  SyncBase64PadLayout(hwndDlg, ctx, onPage1);
  ApplyAllOptionsEditPadding(hwndDlg, ctx);
  RedrawWindow(hwndDlg, nullptr, nullptr,
               RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
}

void SetOptionsInlineNotice(HWND hwndDlg, OptionsDlgContext *ctx,
                            OptNoticeKind kind, const std::wstring &msg) {
  if (ctx != nullptr) {
    ctx->noticeKind = kind;
  }
  HWND hErr = GetDlgItem(hwndDlg, IDC_LBL_OPT_ERROR);
  if (hErr != nullptr) {
    SetWindowTextW(hErr, msg.c_str());
    InvalidateRect(hErr, nullptr, TRUE);
  }
}

void ShowOptionsPage(HWND hwndDlg, int pageIndex, OptionsDlgContext *ctx) {
  if (ctx != nullptr) {
    ctx->currentPage = pageIndex;
  }
  auto setGroup = [hwndDlg](const int *ids, size_t count, bool show) {
    const int cmd = show ? SW_SHOW : SW_HIDE;
    for (size_t i = 0; i < count; ++i) {
      HWND h = GetDlgItem(hwndDlg, ids[i]);
      if (h != nullptr)
        ShowWindow(h, cmd);
    }
  };

  setGroup(kPage0Controls, _countof(kPage0Controls), pageIndex == 0);
  setGroup(kPage1Controls, _countof(kPage1Controls), pageIndex == 1);
  setGroup(kPage2Controls, _countof(kPage2Controls), pageIndex == 2);
  setGroup(kPage3Controls, _countof(kPage3Controls), pageIndex == 3);

  // In Fluent mode, card backgrounds & section titles are painted cleanly in
  // WM_ERASEBKGND, so native wire-frame GroupBoxes and etched divider stay hidden.
  if (ctx != nullptr && ctx->theme.useFluent) {
    setGroup(kAllGroupBoxes, _countof(kAllGroupBoxes), false);
    if (HWND hDiv = GetDlgItem(hwndDlg, IDC_OPT_DIVIDER))
      ShowWindow(hDiv, SW_HIDE);
  }

  static const wchar_t *kPageTitles[kOptPageCount] = {
      L"JSON & TreeView",
      L"Base64",
      L"Encoding",
      L"Hash & Time",
  };
  static const wchar_t *kPageSubtitles[kOptPageCount] = {
      L"Formatting, syntax tolerance, and JSON TreeView docking preferences.",
      L"Custom 64-character alphabet presets, padding mode, line wrap, and strict decoding.",
      L"Hexadecimal byte formatting, URL space rules, and HTML entity escaping.",
      L"Cryptographic digest output style and timestamp conversion defaults.",
  };
  if (pageIndex >= 0 && pageIndex < kOptPageCount) {
    SetDlgItemTextW(hwndDlg, IDC_LBL_OPT_PAGE_TITLE, kPageTitles[pageIndex]);
    SetDlgItemTextW(hwndDlg, IDC_LBL_OPT_PAGE_SUBTITLE,
                    kPageSubtitles[pageIndex]);
  }

  SyncBase64PadLayout(hwndDlg, ctx, pageIndex == 1);
  InvalidateRect(hwndDlg, nullptr, TRUE);
}

int WrapValueToComboIndex(int lineWrap) noexcept {
  if (lineWrap == 64)
    return 1;
  if (lineWrap == 76)
    return 2;
  return 0;
}

int ComboIndexToWrapValue(int idx) noexcept {
  if (idx == 1)
    return 64;
  if (idx == 2)
    return 76;
  return 0;
}

std::string ReadDlgUtf8(HWND hwndDlg, int ctrlId) {
  HWND h = GetDlgItem(hwndDlg, ctrlId);
  if (h == nullptr)
    return {};
  const int len = GetWindowTextLengthW(h);
  if (len <= 0)
    return {};
  std::wstring buf(static_cast<size_t>(len) + 1, L'\0');
  GetWindowTextW(h, &buf[0], len + 1);
  buf.resize(static_cast<size_t>(len));
  return utf16_to_utf8(buf);
}

Base64Options ReadBase64FromDialog(HWND hwndDlg) {
  Base64Options opt;
  const int presetSel = static_cast<int>(
      SendDlgItemMessageW(hwndDlg, IDC_CMB_B64_PRESET, CB_GETCURSEL, 0, 0));
  opt.preset = (presetSel >= 0 && presetSel <= 6)
                   ? static_cast<Base64Preset>(presetSel)
                   : Base64Preset::kCustom;

  std::string rawAlpha = ReadDlgUtf8(hwndDlg, IDC_EDT_B64_ALPHABET);
  // Strip accidental CR/LF from multiline edit box
  std::string cleanAlpha;
  cleanAlpha.reserve(rawAlpha.size());
  for (char c : rawAlpha) {
    if (c != '\r' && c != '\n')
      cleanAlpha.push_back(c);
  }
  opt.alphabet = std::move(cleanAlpha);

  const std::string padStr = ReadDlgUtf8(hwndDlg, IDC_EDT_B64_PAD);
  const int padSel = static_cast<int>(
      SendDlgItemMessageW(hwndDlg, IDC_CMB_B64_PAD, CB_GETCURSEL, 0, 0));
  if (padSel == 1) {
    opt.emitPadding = false;
    opt.padChar = '=';
  } else if (padSel == 2) {
    opt.emitPadding = true;
    opt.padChar = '.';
  } else if (padSel == 3) {
    opt.emitPadding = true;
    opt.padChar = padStr.empty() ? '\0' : padStr[0];
  } else {
    opt.emitPadding = true;
    opt.padChar = '=';
  }

  const int wrapSel = static_cast<int>(
      SendDlgItemMessageW(hwndDlg, IDC_CMB_B64_WRAP, CB_GETCURSEL, 0, 0));
  opt.lineWrap = ComboIndexToWrapValue(wrapSel);
  opt.strictDecode =
      (IsDlgButtonChecked(hwndDlg, IDC_CHK_B64_STRICT) == BST_CHECKED);
  return opt;
}

void UpdateBase64Preview(HWND hwndDlg, OptionsDlgContext *ctx) {
  const Base64Options b64 = ReadBase64FromDialog(hwndDlg);
  const Base64Validation val =
      ValidateBase64Config(b64.alphabet, b64.emitPadding, b64.padChar);

  if (ctx != nullptr) {
    ctx->b64Valid = val.ok;
  }

  if (val.ok) {
    SetDlgItemTextW(hwndDlg, IDC_LBL_B64_STATUS, L"\x2713 64/64 Valid");
    const std::string preview = MimeTools::base64_encode_ex("emjstool", b64);
    SetDlgItemTextW(hwndDlg, IDC_EDT_B64_PREVIEW, utf8_to_utf16(preview).c_str());
  } else {
    std::wstring countStatus =
        L"\x26A0 " + std::to_wstring(b64.alphabet.size()) + L"/64 Invalid";
    SetDlgItemTextW(hwndDlg, IDC_LBL_B64_STATUS, countStatus.c_str());
    const std::string compactErr =
        UiTheme::FormatCompactBase64Error(val, b64.alphabet.size());
    SetDlgItemTextW(hwndDlg, IDC_EDT_B64_PREVIEW,
                    utf8_to_utf16(compactErr).c_str());
  }
  HWND hStatus = GetDlgItem(hwndDlg, IDC_LBL_B64_STATUS);
  if (hStatus != nullptr) {
    InvalidateRect(hStatus, nullptr, TRUE);
  }
  const bool onPage1 =
      (SendDlgItemMessageW(hwndDlg, IDC_OPT_NAV, LB_GETCURSEL, 0, 0) == 1);
  SyncBase64PadLayout(hwndDlg, ctx, onPage1);
}

void UpdateEncodingPreview(HWND hwndDlg) {
  HexOptions hexOpt;
  hexOpt.uppercase =
      (SendDlgItemMessageW(hwndDlg, IDC_CMB_HEX_CASE, CB_GETCURSEL, 0, 0) == 0);
  hexOpt.separator = static_cast<HexSeparator>(
      SendDlgItemMessageW(hwndDlg, IDC_CMB_HEX_SEP, CB_GETCURSEL, 0, 0));
  const std::string hexOut = MimeTools::hex_encode_ex("Hi!", hexOpt);
  SetDlgItemTextW(hwndDlg, IDC_EDT_ENC_HEX_PREVIEW,
                  utf8_to_utf16(hexOut).c_str());

  UrlOptions urlOpt;
  urlOpt.spaceAsPlus =
      (SendDlgItemMessageW(hwndDlg, IDC_CMB_URL_SPACE, CB_GETCURSEL, 0, 0) == 1);
  const std::string urlOut = MimeTools::url_encode_ex("a b", urlOpt);
  SetDlgItemTextW(hwndDlg, IDC_EDT_ENC_URL_PREVIEW,
                  utf8_to_utf16(urlOut).c_str());
}

void UpdateHashTimePreview(HWND hwndDlg) {
  const HashOutputFormat fmt = static_cast<HashOutputFormat>(
      SendDlgItemMessageW(hwndDlg, IDC_CMB_HASH_FMT, CB_GETCURSEL, 0, 0));
  const std::string raw =
      HashTools::ComputeHashBytes(BCRYPT_MD5_ALGORITHM, "hello");
  const std::string digest = MimeTools::format_hash_digest(raw, fmt);
  SetDlgItemTextW(hwndDlg, IDC_EDT_HASH_PREVIEW,
                  utf8_to_utf16(digest).c_str());

  TimeOptions timeOpt;
  timeOpt.useUtc =
      (SendDlgItemMessageW(hwndDlg, IDC_CMB_TIME_TZ, CB_GETCURSEL, 0, 0) == 1);
  timeOpt.dateFormat = static_cast<TimeDateFormat>(
      SendDlgItemMessageW(hwndDlg, IDC_CMB_TIME_FMT, CB_GETCURSEL, 0, 0));
  const TimeTools::ConvertResult tr =
      TimeTools::TimestampToDateEx("1700000000", timeOpt);
  SetDlgItemTextW(hwndDlg, IDC_EDT_TIME_PREVIEW,
                  utf8_to_utf16(tr.ok ? tr.value : tr.error).c_str());
}

void ApplyOptionsToDialog(HWND hwndDlg, const PluginOptions &opt,
                          OptionsDlgContext *ctx) {
  ctx->suppressB64Events = true;

  // Page 0: JSON & TreeView
  const int radioId = (opt.eolMode == 1)
                          ? IDC_RDO_EOL_WIN
                          : (opt.eolMode == 2 ? IDC_RDO_EOL_UNIX
                                              : IDC_RDO_EOL_AUTO);
  CheckRadioButton(hwndDlg, IDC_RDO_EOL_AUTO, IDC_RDO_EOL_UNIX, radioId);
  CheckDlgButton(hwndDlg, IDC_CHK_ALLOW_JSON5,
                 opt.allowJson5 ? BST_CHECKED : BST_UNCHECKED);
  CheckDlgButton(hwndDlg, IDC_CHK_ENSURE_ASCII,
                 opt.ensureAscii ? BST_CHECKED : BST_UNCHECKED);
  CheckDlgButton(hwndDlg, IDC_CHK_MIN_KEEP_COMMENTS,
                 opt.minKeepComments ? BST_CHECKED : BST_UNCHECKED);
  int indentRadioId = IDC_RDO_INDENT_4;
  if (!opt.formatUseSpaces) {
    indentRadioId = IDC_RDO_INDENT_TAB;
  } else {
    const int snapped = NormalizeIndentSpaces(opt.formatSpaces);
    if (snapped == 2)
      indentRadioId = IDC_RDO_INDENT_2;
    else if (snapped == 8)
      indentRadioId = IDC_RDO_INDENT_8;
    else
      indentRadioId = IDC_RDO_INDENT_4;
  }
  CheckRadioButton(hwndDlg, IDC_RDO_INDENT_2, IDC_RDO_INDENT_TAB,
                   indentRadioId);
  CheckDlgButton(hwndDlg, IDC_CHK_FORMAT_KEEP_INDENT,
                 opt.formatKeepIndent ? BST_CHECKED : BST_UNCHECKED);
  SendDlgItemMessageW(hwndDlg, IDC_CMB_TREE_DOCK, CB_SETCURSEL,
                      static_cast<WPARAM>(opt.treeDockPos), 0);

  // Page 1: Base64
  SendDlgItemMessageW(hwndDlg, IDC_CMB_B64_PRESET, CB_SETCURSEL,
                      static_cast<WPARAM>(opt.base64.preset), 0);
  SetDlgItemTextW(hwndDlg, IDC_EDT_B64_ALPHABET,
                  utf8_to_utf16(opt.base64.alphabet).c_str());
  if (!opt.base64.emitPadding) {
    SendDlgItemMessageW(hwndDlg, IDC_CMB_B64_PAD, CB_SETCURSEL, 1, 0);
    SetDlgItemTextW(hwndDlg, IDC_EDT_B64_PAD, L"*");
  } else if (opt.base64.padChar == '=') {
    SendDlgItemMessageW(hwndDlg, IDC_CMB_B64_PAD, CB_SETCURSEL, 0, 0);
    SetDlgItemTextW(hwndDlg, IDC_EDT_B64_PAD, L"*");
  } else if (opt.base64.padChar == '.') {
    SendDlgItemMessageW(hwndDlg, IDC_CMB_B64_PAD, CB_SETCURSEL, 2, 0);
    SetDlgItemTextW(hwndDlg, IDC_EDT_B64_PAD, L"*");
  } else {
    SendDlgItemMessageW(hwndDlg, IDC_CMB_B64_PAD, CB_SETCURSEL, 3, 0);
    wchar_t padBuf[2]{
        static_cast<wchar_t>(static_cast<unsigned char>(opt.base64.padChar)),
        L'\0'};
    SetDlgItemTextW(hwndDlg, IDC_EDT_B64_PAD, padBuf);
  }
  SendDlgItemMessageW(hwndDlg, IDC_CMB_B64_WRAP, CB_SETCURSEL,
                      WrapValueToComboIndex(opt.base64.lineWrap), 0);
  CheckDlgButton(hwndDlg, IDC_CHK_B64_STRICT,
                 opt.base64.strictDecode ? BST_CHECKED : BST_UNCHECKED);

  // Page 2: Encoding
  SendDlgItemMessageW(hwndDlg, IDC_CMB_HEX_CASE, CB_SETCURSEL,
                      opt.hex.uppercase ? 0 : 1, 0);
  SendDlgItemMessageW(hwndDlg, IDC_CMB_HEX_SEP, CB_SETCURSEL,
                      static_cast<WPARAM>(opt.hex.separator), 0);
  SendDlgItemMessageW(hwndDlg, IDC_CMB_URL_SPACE, CB_SETCURSEL,
                      opt.url.spaceAsPlus ? 1 : 0, 0);
  CheckDlgButton(hwndDlg, IDC_CHK_URL_DECODE_PLUS,
                 opt.url.decodePlusAsSpace ? BST_CHECKED : BST_UNCHECKED);
  CheckDlgButton(hwndDlg, IDC_CHK_HTML_NON_ASCII,
                 opt.html.encodeNonAscii ? BST_CHECKED : BST_UNCHECKED);

  // Page 3: Hash & Time
  SendDlgItemMessageW(hwndDlg, IDC_CMB_HASH_FMT, CB_SETCURSEL,
                      static_cast<WPARAM>(opt.hash.format), 0);
  SendDlgItemMessageW(hwndDlg, IDC_CMB_HASH_ACT, CB_SETCURSEL,
                      static_cast<WPARAM>(opt.hash.action), 0);
  SendDlgItemMessageW(hwndDlg, IDC_CMB_TIME_TZ, CB_SETCURSEL,
                      opt.time.useUtc ? 1 : 0, 0);
  SendDlgItemMessageW(hwndDlg, IDC_CMB_TIME_FMT, CB_SETCURSEL,
                      static_cast<WPARAM>(opt.time.dateFormat), 0);
  SendDlgItemMessageW(hwndDlg, IDC_CMB_TIME_UNIT, CB_SETCURSEL,
                      static_cast<WPARAM>(opt.time.timestampUnit), 0);

  ctx->suppressB64Events = false;
  SetOptionsInlineNotice(hwndDlg, ctx, OptNoticeKind::kNone, L"");
  UpdateBase64Preview(hwndDlg, ctx);
  UpdateEncodingPreview(hwndDlg);
  UpdateHashTimePreview(hwndDlg);
}

void PopulateCombo(HWND hwndDlg, int ctrlId, const wchar_t *const *items,
                   size_t count) {
  HWND h = GetDlgItem(hwndDlg, ctrlId);
  if (h == nullptr)
    return;
  SendMessageW(h, CB_RESETCONTENT, 0, 0);
  for (size_t i = 0; i < count; ++i) {
    SendMessageW(h, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(items[i]));
  }
}

} // namespace

INT_PTR CALLBACK MyCFrame::OptionsDlgProc(HWND hwndDlg, UINT uMsg,
                                          WPARAM wParam, LPARAM lParam) {
  try {
    OptionsDlgContext *ctx = reinterpret_cast<OptionsDlgContext *>(
        GetWindowLongPtrW(hwndDlg, GWLP_USERDATA));

    switch (uMsg) {
    case WM_INITDIALOG: {
      ctx = reinterpret_cast<OptionsDlgContext *>(lParam);
      SetWindowLongPtrW(hwndDlg, GWLP_USERDATA, lParam);
      if (ctx == nullptr || ctx->frame == nullptr)
        return TRUE;

      MyCFrame *pFrame = ctx->frame;
      pFrame->LoadOptions();
      pFrame->SyncHostThemeAndDpi(pFrame->GetHostHwnd());
      ctx->isVeryDark = pFrame->m_isVeryDark;
      ctx->highContrast = pFrame->QueryHighContrast();
      ctx->dpi = pFrame->m_nDpi;
      ctx->theme = UiTheme::ResolveOptionsTheme(ctx->isVeryDark,
                                                ctx->highContrast);

      HWND host = pFrame->GetHostHwnd();
      if (host != nullptr && IsWindow(host)) {
        Editor_Info(host, EI_WM_INITDIALOG, reinterpret_cast<LPARAM>(hwndDlg));
      }

      if (ctx->theme.useFluent) {
        ctx->canvasBrush =
            CreateSolidBrush(static_cast<COLORREF>(ctx->theme.canvasBack));
        ctx->sidebarBrush =
            CreateSolidBrush(static_cast<COLORREF>(ctx->theme.sidebarBack));
        ctx->cardBrush =
            CreateSolidBrush(static_cast<COLORREF>(ctx->theme.cardBack));
      }

      const int dpiInt = static_cast<int>(ctx->dpi);
      ctx->monoFont = CreateFontW(-MulDiv(9, dpiInt, 72), 0, 0, 0, FW_NORMAL,
                                  FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN,
                                  L"Consolas");
      ctx->titleFont = CreateFontW(-MulDiv(13, dpiInt, 72), 0, 0, 0,
                                   FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                   CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                   DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
      ctx->sectionFont = CreateFontW(-MulDiv(9, dpiInt, 72), 0, 0, 0,
                                     FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                     DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                     CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                     DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
      ctx->navBoldFont = CreateFontW(-MulDiv(9, dpiInt, 72), 0, 0, 0,
                                     FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                     DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                     CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                     DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

      if (ctx->titleFont != nullptr) {
        SendDlgItemMessageW(hwndDlg, IDC_LBL_OPT_PAGE_TITLE, WM_SETFONT,
                            reinterpret_cast<WPARAM>(ctx->titleFont), TRUE);
      }
      if (ctx->monoFont != nullptr) {
        const int kMonoCtrls[] = {
            IDC_EDT_B64_ALPHABET, IDC_EDT_B64_PAD, IDC_EDT_B64_PREVIEW,
            IDC_EDT_ENC_HEX_PREVIEW, IDC_EDT_ENC_URL_PREVIEW,
            IDC_EDT_HASH_PREVIEW, IDC_EDT_TIME_PREVIEW,
        };
        for (int id : kMonoCtrls) {
          SendDlgItemMessageW(hwndDlg, id, WM_SETFONT,
                              reinterpret_cast<WPARAM>(ctx->monoFont), TRUE);
        }
      }

      // Load crisp multi-DPI navigation icons matching host theme
      const int navIconSz = IconUtils::SelectMenuIconSizeForDpi(ctx->dpi);
      const UINT kNavIconLight[kOptPageCount] = {
          IDI_MENU_TREE_LIGHT,
          IDI_MENU_B64_ENC_LIGHT,
          IDI_MENU_MIME_LIGHT,
          IDI_MENU_HASH_LIGHT,
      };
      const UINT kNavIconDark[kOptPageCount] = {
          IDI_MENU_TREE_DARK,
          IDI_MENU_B64_ENC_DARK,
          IDI_MENU_MIME_DARK,
          IDI_MENU_HASH_DARK,
      };
      for (int i = 0; i < kOptPageCount; ++i) {
        const UINT iconId = IconUtils::ResolveThemeIconId(
            kNavIconLight[i], kNavIconDark[i], ctx->isVeryDark);
        ctx->navIcons[i] = static_cast<HICON>(LoadImageW(
            EEGetInstanceHandle(), MAKEINTRESOURCEW(iconId), IMAGE_ICON,
            navIconSz, navIconSz, LR_DEFAULTCOLOR));
      }

      // Left navigation items (owner-drawn Fluent pills + icons)
      HWND hNav = GetDlgItem(hwndDlg, IDC_OPT_NAV);
      if (hNav != nullptr) {
        const wchar_t *kNavItems[kOptPageCount] = {
            L"JSON & TreeView",
            L"Base64",
            L"Encoding",
            L"Hash & Time",
        };
        for (const wchar_t *item : kNavItems) {
          SendMessageW(hNav, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(item));
        }
        SendMessageW(hNav, LB_SETITEMHEIGHT, 0, pFrame->ScaleDpi(34));
        SendMessageW(hNav, LB_SETCURSEL, 0, 0);
        SetWindowSubclass(hNav, OptionsNavSubclassProc, kOptNavSubclassId,
                          reinterpret_cast<DWORD_PTR>(ctx));
      }

      // Input limits for Base64 fields
      SendDlgItemMessageW(hwndDlg, IDC_EDT_B64_PAD, EM_SETLIMITTEXT, 1, 0);
      SendDlgItemMessageW(hwndDlg, IDC_EDT_B64_ALPHABET, EM_SETLIMITTEXT, 80, 0);

      // Populate ComboBoxes
      const wchar_t *kDockItems[] = {L"Right", L"Left", L"Bottom"};
      PopulateCombo(hwndDlg, IDC_CMB_TREE_DOCK, kDockItems,
                    _countof(kDockItems));

      const wchar_t *kB64Presets[] = {
          L"Standard (RFC 4648)",
          L"URL & Filename Safe (JWT)",
          L"MIME (RFC 2045, 76 wrap)",
          L"PEM (RFC 1421, 64 wrap)",
          L"Unix crypt(3)",
          L"IMAP Mailbox (RFC 3501)",
          L"Custom",
      };
      PopulateCombo(hwndDlg, IDC_CMB_B64_PRESET, kB64Presets,
                    _countof(kB64Presets));

      const wchar_t *kB64Padding[] = {
          L"Standard (=)",
          L"None (no padding)",
          L"Dot (.)",
          L"Custom",
      };
      PopulateCombo(hwndDlg, IDC_CMB_B64_PAD, kB64Padding,
                    _countof(kB64Padding));

      const wchar_t *kB64Wraps[] = {L"None", L"64 (PEM)", L"76 (MIME)"};
      PopulateCombo(hwndDlg, IDC_CMB_B64_WRAP, kB64Wraps, _countof(kB64Wraps));

      const wchar_t *kHexCase[] = {L"UPPERCASE (4A 6F)", L"lowercase (4a 6f)"};
      PopulateCombo(hwndDlg, IDC_CMB_HEX_CASE, kHexCase, _countof(kHexCase));

      const wchar_t *kHexSep[] = {
          L"Space (48 65 6C)",
          L"None (48656C)",
          L"Colon (48:65:6C)",
          L"\\x Escape (\\x48\\x65)",
          L"C Array (0x48, 0x65)",
      };
      PopulateCombo(hwndDlg, IDC_CMB_HEX_SEP, kHexSep, _countof(kHexSep));

      const wchar_t *kUrlSpace[] = {L"%20 (RFC 3986)", L"+ (Form)"};
      PopulateCombo(hwndDlg, IDC_CMB_URL_SPACE, kUrlSpace, _countof(kUrlSpace));

      const wchar_t *kHashFmt[] = {L"Lowercase Hex", L"UPPERCASE Hex",
                                   L"Base64 (Standard)"};
      PopulateCombo(hwndDlg, IDC_CMB_HASH_FMT, kHashFmt, _countof(kHashFmt));

      const wchar_t *kHashAct[] = {L"Replace selection",
                                   L"Copy to clipboard (keep text)"};
      PopulateCombo(hwndDlg, IDC_CMB_HASH_ACT, kHashAct, _countof(kHashAct));

      const wchar_t *kTimeTz[] = {L"Local Time", L"UTC"};
      PopulateCombo(hwndDlg, IDC_CMB_TIME_TZ, kTimeTz, _countof(kTimeTz));

      const wchar_t *kTimeFmt[] = {L"YYYY-MM-DD HH:MM:SS",
                                   L"ISO 8601 (T...Z / ±HH:MM)"};
      PopulateCombo(hwndDlg, IDC_CMB_TIME_FMT, kTimeFmt, _countof(kTimeFmt));

      const wchar_t *kTimeUnit[] = {L"Auto", L"Always Seconds (10-digit)",
                                    L"Always Milliseconds (13-digit)"};
      PopulateCombo(hwndDlg, IDC_CMB_TIME_UNIT, kTimeUnit, _countof(kTimeUnit));

      CaptureOptionsAnchors(hwndDlg, ctx);
      ApplyOptionsToDialog(hwndDlg, pFrame->m_options, ctx);
      ApplyAllOptionsEditPadding(hwndDlg, ctx);
      ShowOptionsPage(hwndDlg, 0, ctx);
      return TRUE;
    }
    case WM_MEASUREITEM: {
      LPMEASUREITEMSTRUCT pmis =
          reinterpret_cast<LPMEASUREITEMSTRUCT>(lParam);
      if (pmis != nullptr && pmis->CtlID == IDC_OPT_NAV && ctx != nullptr) {
        pmis->itemHeight =
            static_cast<UINT>(MulDiv(34, static_cast<int>(ctx->dpi), 96));
        return TRUE;
      }
      break;
    }
    case WM_DRAWITEM: {
      LPDRAWITEMSTRUCT pdis = reinterpret_cast<LPDRAWITEMSTRUCT>(lParam);
      if (pdis != nullptr && pdis->CtlID == IDC_OPT_NAV && ctx != nullptr) {
        if (pdis->itemID == static_cast<UINT>(-1))
          return TRUE;
        HDC hdc = pdis->hDC;
        const RECT rcItem = pdis->rcItem;
        const bool selected = (pdis->itemState & ODS_SELECTED) != 0;
        const bool hovered =
            (!selected && static_cast<int>(pdis->itemID) == ctx->navHoverIndex);

        if (ctx->theme.useFluent) {
          FillRect(hdc, &rcItem, ctx->sidebarBrush);
          const bool focused = (pdis->itemState & ODS_FOCUS) != 0;

          if (selected || hovered || focused) {
            const int insetX = MulDiv(4, static_cast<int>(ctx->dpi), 96);
            const int insetY = MulDiv(2, static_cast<int>(ctx->dpi), 96);
            const int rad = MulDiv(5, static_cast<int>(ctx->dpi), 96);
            RECT rcPill{rcItem.left + insetX, rcItem.top + insetY,
                        rcItem.right - insetX, rcItem.bottom - insetY};
            HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(DC_BRUSH));
            HGDIOBJ oldPen =
                SelectObject(hdc, focused ? GetStockObject(DC_PEN)
                                          : GetStockObject(NULL_PEN));
            SetDCBrushColor(hdc, static_cast<COLORREF>(
                                     selected ? ctx->theme.navSelectedBack
                                              : (hovered ? ctx->theme.navHoverBack
                                                         : ctx->theme.sidebarBack)));
            if (focused) {
              SetDCPenColor(hdc, static_cast<COLORREF>(ctx->theme.accent));
            }
            RoundRect(hdc, rcPill.left, rcPill.top, rcPill.right, rcPill.bottom,
                      rad, rad);
            SelectObject(hdc, oldPen);
            SelectObject(hdc, oldBrush);

            if (selected) {
              const int barW = MulDiv(3, static_cast<int>(ctx->dpi), 96);
              const int barH = MulDiv(16, static_cast<int>(ctx->dpi), 96);
              const int barX = rcPill.left;
              const int barY =
                  rcPill.top + ((rcPill.bottom - rcPill.top) - barH) / 2;
              HGDIOBJ ob = SelectObject(hdc, GetStockObject(DC_BRUSH));
              HGDIOBJ op = SelectObject(hdc, GetStockObject(NULL_PEN));
              SetDCBrushColor(hdc, static_cast<COLORREF>(ctx->theme.accent));
              RoundRect(hdc, barX, barY, barX + barW, barY + barH, barW, barW);
              SelectObject(hdc, op);
              SelectObject(hdc, ob);
            }
          }

          // Navigation icon
          const int iconSz = MulDiv(16, static_cast<int>(ctx->dpi), 96);
          const int iconX = rcItem.left + MulDiv(14, static_cast<int>(ctx->dpi), 96);
          const int iconY =
              rcItem.top + ((rcItem.bottom - rcItem.top) - iconSz) / 2;
          if (pdis->itemID < kOptPageCount &&
              ctx->navIcons[pdis->itemID] != nullptr) {
            DrawIconEx(hdc, iconX, iconY, ctx->navIcons[pdis->itemID], iconSz,
                       iconSz, 0, nullptr, DI_NORMAL);
          }

          wchar_t text[128]{};
          SendMessageW(pdis->hwndItem, LB_GETTEXT, pdis->itemID,
                       reinterpret_cast<LPARAM>(text));
          RECT rcText = rcItem;
          rcText.left = rcItem.left + MulDiv(38, static_cast<int>(ctx->dpi), 96);
          rcText.right = rcItem.right - MulDiv(8, static_cast<int>(ctx->dpi), 96);

          HFONT useFont =
              (selected && ctx->navBoldFont != nullptr)
                  ? ctx->navBoldFont
                  : reinterpret_cast<HFONT>(SendMessageW(hwndDlg, WM_GETFONT, 0, 0));
          HGDIOBJ oldFont = (useFont != nullptr) ? SelectObject(hdc, useFont) : nullptr;
          SetBkMode(hdc, TRANSPARENT);
          SetTextColor(hdc, static_cast<COLORREF>(ctx->theme.bodyText));
          DrawTextW(hdc, text, -1, &rcText,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
          if (oldFont != nullptr)
            SelectObject(hdc, oldFont);
        } else {
          // High Contrast fallback
          FillRect(hdc, &rcItem,
                   GetSysColorBrush(selected ? COLOR_HIGHLIGHT : COLOR_WINDOW));
          wchar_t text[128]{};
          SendMessageW(pdis->hwndItem, LB_GETTEXT, pdis->itemID,
                       reinterpret_cast<LPARAM>(text));
          RECT rcText = rcItem;
          rcText.left += MulDiv(10, static_cast<int>(ctx->dpi), 96);
          SetBkMode(hdc, TRANSPARENT);
          SetTextColor(hdc, GetSysColor(selected ? COLOR_HIGHLIGHTTEXT
                                                 : COLOR_WINDOWTEXT));
          DrawTextW(hdc, text, -1, &rcText,
                    DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
          if ((pdis->itemState & ODS_FOCUS) != 0) {
            DrawFocusRect(hdc, &rcItem);
          }
        }
        return TRUE;
      }
      break;
    }
    case WM_ERASEBKGND: {
      if (ctx != nullptr && ctx->theme.useFluent && ctx->canvasBrush != nullptr) {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        RECT rcCli{};
        GetClientRect(hwndDlg, &rcCli);
        FillRect(hdc, &rcCli, ctx->canvasBrush);

        const int footerY =
            (ctx->footerTopOffset > 0)
                ? (rcCli.bottom - ctx->footerTopOffset)
                : rcCli.bottom;

        // Sidebar surface + right vertical hairline (reuse stock DC_PEN)
        HGDIOBJ oldStockPen = SelectObject(hdc, GetStockObject(DC_PEN));
        if (ctx->sidebarBrush != nullptr && ctx->sidebarWidthPx > 0) {
          RECT rcSide{0, 0, ctx->sidebarWidthPx, footerY};
          FillRect(hdc, &rcSide, ctx->sidebarBrush);

          SetDCPenColor(hdc, static_cast<COLORREF>(ctx->theme.sidebarSep));
          MoveToEx(hdc, ctx->sidebarWidthPx, 0, nullptr);
          LineTo(hdc, ctx->sidebarWidthPx, footerY);
        }

        // Full-width footer divider hairline
        if (footerY > 0 && footerY < rcCli.bottom) {
          SetDCPenColor(hdc, static_cast<COLORREF>(ctx->theme.divider));
          MoveToEx(hdc, 0, footerY, nullptr);
          LineTo(hdc, rcCli.right, footerY);
        }

        // Paint rounded Fluent cards & section titles for the active page
        const int *grpIds = kPage0Groups;
        size_t grpCount = _countof(kPage0Groups);
        if (ctx->currentPage == 1) {
          grpIds = kPage1Groups;
          grpCount = _countof(kPage1Groups);
        } else if (ctx->currentPage == 2) {
          grpIds = kPage2Groups;
          grpCount = _countof(kPage2Groups);
        } else if (ctx->currentPage == 3) {
          grpIds = kPage3Groups;
          grpCount = _countof(kPage3Groups);
        }

        const int rad = MulDiv(6, static_cast<int>(ctx->dpi), 96);
        const int titlePadX = MulDiv(12, static_cast<int>(ctx->dpi), 96);
        const int titlePadY = MulDiv(7, static_cast<int>(ctx->dpi), 96);
        SetDCPenColor(hdc, static_cast<COLORREF>(ctx->theme.cardBorder));
        HGDIOBJ oldBrush =
            (ctx->cardBrush != nullptr) ? SelectObject(hdc, ctx->cardBrush)
                                        : nullptr;
        HGDIOBJ oldFont = (ctx->sectionFont != nullptr)
                              ? SelectObject(hdc, ctx->sectionFont)
                              : nullptr;
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, static_cast<COLORREF>(ctx->theme.sectionText));

        for (size_t i = 0; i < grpCount; ++i) {
          HWND hGrp = GetDlgItem(hwndDlg, grpIds[i]);
          if (hGrp == nullptr)
            continue;
          RECT rcGrp{};
          if (GetWindowRect(hGrp, &rcGrp) == FALSE)
            continue;
          MapWindowPoints(nullptr, hwndDlg, reinterpret_cast<LPPOINT>(&rcGrp),
                          2);
          RoundRect(hdc, rcGrp.left, rcGrp.top, rcGrp.right, rcGrp.bottom, rad,
                    rad);

          wchar_t cap[128]{};
          GetWindowTextW(hGrp, cap, static_cast<int>(_countof(cap)));
          const std::wstring cleanCap = UnescapeMnemonics(cap);
          RECT rcTitle{rcGrp.left + titlePadX, rcGrp.top + titlePadY,
                       rcGrp.right - titlePadX, rcGrp.bottom};
          DrawTextW(hdc, cleanCap.c_str(), -1, &rcTitle,
                    DT_LEFT | DT_TOP | DT_SINGLELINE | DT_NOPREFIX);
        }

        if (oldFont != nullptr)
          SelectObject(hdc, oldFont);
        if (oldBrush != nullptr)
          SelectObject(hdc, oldBrush);
        SelectObject(hdc, oldStockPen);

        // Subtle 3-2-1 diagonal dot resize grip in the bottom-right corner
        if (!IsZoomed(hwndDlg)) {
          const int dpiInt = static_cast<int>(ctx->dpi);
          const int dot = MulDiv(2, dpiInt, 96);
          const int step = MulDiv(4, dpiInt, 96);
          const int margin = MulDiv(4, dpiInt, 96);
          HGDIOBJ gb = SelectObject(hdc, GetStockObject(DC_BRUSH));
          HGDIOBJ gp = SelectObject(hdc, GetStockObject(NULL_PEN));
          SetDCBrushColor(hdc, static_cast<COLORREF>(ctx->theme.cardBorder));
          for (int row = 0; row < 3; ++row) {
            for (int col = 0; col <= row; ++col) {
              const int x = rcCli.right - margin - dot - (row - col) * step;
              const int y = rcCli.bottom - margin - dot - col * step;
              Ellipse(hdc, x, y, x + dot + 1, y + dot + 1);
            }
          }
          SelectObject(hdc, gp);
          SelectObject(hdc, gb);
        }

        return TRUE;
      }
      break;
    }
    case WM_NOTIFY: {
      LPNMHDR pnm = reinterpret_cast<LPNMHDR>(lParam);
      if (pnm != nullptr && pnm->idFrom == IDOK && pnm->code == NM_CUSTOMDRAW &&
          ctx != nullptr && ctx->theme.useFluent) {
        LPNMCUSTOMDRAW pCustom = reinterpret_cast<LPNMCUSTOMDRAW>(lParam);
        if (pCustom->dwDrawStage == CDDS_PREPAINT) {
          const UINT state = pCustom->uItemState;
          const uint32_t bg = (state & CDIS_SELECTED)
                                  ? ctx->theme.accentPressed
                                  : ((state & CDIS_HOT) ? ctx->theme.accentHover
                                                        : ctx->theme.accent);
          const int rad = MulDiv(4, static_cast<int>(ctx->dpi), 96);
          HDC hdc = pCustom->hdc;
          HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(DC_BRUSH));
          HGDIOBJ oldPen = SelectObject(hdc, GetStockObject(DC_PEN));
          SetDCBrushColor(hdc, static_cast<COLORREF>(bg));
          SetDCPenColor(hdc, static_cast<COLORREF>(
                                 (state & CDIS_FOCUS) ? ctx->theme.titleText
                                                      : bg));
          RoundRect(hdc, pCustom->rc.left, pCustom->rc.top, pCustom->rc.right,
                    pCustom->rc.bottom, rad, rad);
          SelectObject(hdc, oldPen);
          SelectObject(hdc, oldBrush);

          wchar_t text[32]{};
          GetWindowTextW(pnm->hwndFrom, text, static_cast<int>(_countof(text)));
          HFONT useFont =
              (ctx->navBoldFont != nullptr)
                  ? ctx->navBoldFont
                  : reinterpret_cast<HFONT>(
                        SendMessageW(hwndDlg, WM_GETFONT, 0, 0));
          HGDIOBJ oldFont =
              (useFont != nullptr) ? SelectObject(hdc, useFont) : nullptr;
          SetBkMode(hdc, TRANSPARENT);
          SetTextColor(hdc, static_cast<COLORREF>(ctx->theme.accentText));
          DrawTextW(hdc, text, -1, &pCustom->rc,
                    DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
          if (oldFont != nullptr)
            SelectObject(hdc, oldFont);

          SetWindowLongPtrW(hwndDlg, DWLP_MSGRESULT, CDRF_SKIPDEFAULT);
          return TRUE;
        }
      }
      break;
    }
    case WM_CTLCOLORLISTBOX: {
      if (ctx != nullptr && ctx->theme.useFluent &&
          reinterpret_cast<HWND>(lParam) == GetDlgItem(hwndDlg, IDC_OPT_NAV) &&
          ctx->sidebarBrush != nullptr) {
        return reinterpret_cast<LRESULT>(ctx->sidebarBrush);
      }
      if (ctx != nullptr && ctx->frame != nullptr) {
        HWND host = ctx->frame->GetHostHwnd();
        if (host != nullptr && IsWindow(host)) {
          LRESULT res = Editor_Info(host, EI_WM_CTLCOLOR, wParam);
          if (res != 0)
            return res;
        }
      }
      break;
    }
    case WM_CTLCOLORSTATIC: {
      if (ctx != nullptr && ctx->frame != nullptr) {
        HDC hdc = reinterpret_cast<HDC>(wParam);
        HWND hCtrl = reinterpret_cast<HWND>(lParam);
        const int ctrlId = (hCtrl != nullptr) ? GetDlgCtrlID(hCtrl) : 0;

        if (ctx->theme.useFluent && ctx->canvasBrush != nullptr &&
            ctx->cardBrush != nullptr) {
          if (ctrlId == IDC_LBL_OPT_PAGE_TITLE) {
            SetTextColor(hdc, static_cast<COLORREF>(ctx->theme.titleText));
            SetBkColor(hdc, static_cast<COLORREF>(ctx->theme.canvasBack));
            return reinterpret_cast<LRESULT>(ctx->canvasBrush);
          }
          if (ctrlId == IDC_LBL_OPT_PAGE_SUBTITLE) {
            SetTextColor(hdc, static_cast<COLORREF>(ctx->theme.subtitleText));
            SetBkColor(hdc, static_cast<COLORREF>(ctx->theme.canvasBack));
            return reinterpret_cast<LRESULT>(ctx->canvasBrush);
          }
          if (ctrlId == IDC_LBL_OPT_ERROR) {
            const uint32_t col = (ctx->noticeKind == OptNoticeKind::kInfo)
                                     ? ctx->theme.infoText
                                     : ctx->theme.errorText;
            SetTextColor(hdc, static_cast<COLORREF>(col));
            SetBkColor(hdc, static_cast<COLORREF>(ctx->theme.canvasBack));
            return reinterpret_cast<LRESULT>(ctx->canvasBrush);
          }
          if (ctrlId == IDC_LBL_B64_STATUS) {
            SetTextColor(hdc,
                         static_cast<COLORREF>(ctx->b64Valid
                                                   ? ctx->theme.okText
                                                   : ctx->theme.errorText));
            SetBkColor(hdc, static_cast<COLORREF>(ctx->theme.cardBack));
            return reinterpret_cast<LRESULT>(ctx->cardBrush);
          }
          // All labels, checkboxes, and radio buttons inside cards!
          SetTextColor(hdc, static_cast<COLORREF>(ctx->theme.bodyText));
          SetBkColor(hdc, static_cast<COLORREF>(ctx->theme.cardBack));
          return reinterpret_cast<LRESULT>(ctx->cardBrush);
        }

        // High Contrast / non-Fluent fallback
        LRESULT hostRes = 0;
        HWND host = ctx->frame->GetHostHwnd();
        if (host != nullptr && IsWindow(host)) {
          hostRes = Editor_Info(host, EI_WM_CTLCOLOR, wParam);
        }
        if (hostRes != 0)
          return hostRes;
      }
      break;
    }
    case WM_CTLCOLORDLG:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORBTN: {
      if (ctx != nullptr && ctx->theme.useFluent &&
          uMsg == WM_CTLCOLORDLG && ctx->canvasBrush != nullptr) {
        return reinterpret_cast<LRESULT>(ctx->canvasBrush);
      }
      if (ctx != nullptr && ctx->frame != nullptr) {
        HWND host = ctx->frame->GetHostHwnd();
        if (host != nullptr && IsWindow(host)) {
          LRESULT res = Editor_Info(host, EI_WM_CTLCOLOR, wParam);
          if (res != 0)
            return res;
        }
      }
      break;
    }
    case WM_COMMAND: {
      if (ctx == nullptr || ctx->frame == nullptr)
        break;
      const WORD id = LOWORD(wParam);
      const WORD code = HIWORD(wParam);

      if (id == IDC_OPT_NAV && code == LBN_SELCHANGE) {
        const int sel = static_cast<int>(
            SendDlgItemMessageW(hwndDlg, IDC_OPT_NAV, LB_GETCURSEL, 0, 0));
        if (sel >= 0 && sel < kOptPageCount) {
          ShowOptionsPage(hwndDlg, sel, ctx);
        }
        return TRUE;
      }

      if (!ctx->suppressB64Events) {
        if (id == IDC_CMB_B64_PRESET && code == CBN_SELCHANGE) {
          const int sel = static_cast<int>(SendDlgItemMessageW(
              hwndDlg, IDC_CMB_B64_PRESET, CB_GETCURSEL, 0, 0));
          if (sel >= 0 && sel < static_cast<int>(Base64Preset::kCustom)) {
            Base64Options p =
                MakeBase64Preset(static_cast<Base64Preset>(sel));
            ctx->suppressB64Events = true;
            SetDlgItemTextW(hwndDlg, IDC_EDT_B64_ALPHABET,
                            utf8_to_utf16(p.alphabet).c_str());
            SendDlgItemMessageW(hwndDlg, IDC_CMB_B64_PAD, CB_SETCURSEL,
                                p.emitPadding ? 0 : 1, 0);
            SendDlgItemMessageW(hwndDlg, IDC_CMB_B64_WRAP, CB_SETCURSEL,
                                WrapValueToComboIndex(p.lineWrap), 0);
            ctx->suppressB64Events = false;
          }
          SetOptionsInlineNotice(hwndDlg, ctx, OptNoticeKind::kNone, L"");
          UpdateBase64Preview(hwndDlg, ctx);
          return TRUE;
        }
        if (id == IDC_EDT_B64_ALPHABET && code == EN_CHANGE) {
          ctx->suppressB64Events = true;
          SendDlgItemMessageW(hwndDlg, IDC_CMB_B64_PRESET, CB_SETCURSEL,
                              static_cast<WPARAM>(Base64Preset::kCustom), 0);
          ctx->suppressB64Events = false;
          SetOptionsInlineNotice(hwndDlg, ctx, OptNoticeKind::kNone, L"");
          UpdateBase64Preview(hwndDlg, ctx);
          return TRUE;
        }
        if (id == IDC_CMB_B64_PAD && code == CBN_SELCHANGE) {
          const int padSel = static_cast<int>(SendDlgItemMessageW(
              hwndDlg, IDC_CMB_B64_PAD, CB_GETCURSEL, 0, 0));
          ctx->suppressB64Events = true;
          SendDlgItemMessageW(hwndDlg, IDC_CMB_B64_PRESET, CB_SETCURSEL,
                              static_cast<WPARAM>(Base64Preset::kCustom), 0);
          if (padSel == 3 &&
              GetWindowTextLengthW(GetDlgItem(hwndDlg, IDC_EDT_B64_PAD)) == 0) {
            SetDlgItemTextW(hwndDlg, IDC_EDT_B64_PAD, L"*");
          }
          ctx->suppressB64Events = false;
          SetOptionsInlineNotice(hwndDlg, ctx, OptNoticeKind::kNone, L"");
          UpdateBase64Preview(hwndDlg, ctx);
          if (padSel == 3) {
            HWND hPad = GetDlgItem(hwndDlg, IDC_EDT_B64_PAD);
            if (hPad != nullptr) {
              SetFocus(hPad);
              SendMessageW(hPad, EM_SETSEL, 0, -1);
            }
          }
          return TRUE;
        }
        if (id == IDC_EDT_B64_PAD && code == EN_CHANGE) {
          ctx->suppressB64Events = true;
          SendDlgItemMessageW(hwndDlg, IDC_CMB_B64_PRESET, CB_SETCURSEL,
                              static_cast<WPARAM>(Base64Preset::kCustom), 0);
          ctx->suppressB64Events = false;
          SetOptionsInlineNotice(hwndDlg, ctx, OptNoticeKind::kNone, L"");
          UpdateBase64Preview(hwndDlg, ctx);
          return TRUE;
        }
        if (id == IDC_CMB_B64_WRAP && code == CBN_SELCHANGE) {
          ctx->suppressB64Events = true;
          SendDlgItemMessageW(hwndDlg, IDC_CMB_B64_PRESET, CB_SETCURSEL,
                              static_cast<WPARAM>(Base64Preset::kCustom), 0);
          ctx->suppressB64Events = false;
          SetOptionsInlineNotice(hwndDlg, ctx, OptNoticeKind::kNone, L"");
          UpdateBase64Preview(hwndDlg, ctx);
          return TRUE;
        }
      }

      if ((id == IDC_CMB_HEX_CASE || id == IDC_CMB_HEX_SEP ||
           id == IDC_CMB_URL_SPACE) &&
          code == CBN_SELCHANGE) {
        UpdateEncodingPreview(hwndDlg);
        return TRUE;
      }
      if ((id == IDC_CMB_HASH_FMT || id == IDC_CMB_TIME_TZ ||
           id == IDC_CMB_TIME_FMT) &&
          code == CBN_SELCHANGE) {
        UpdateHashTimePreview(hwndDlg);
        return TRUE;
      }

      if (id == IDC_BTN_RESET_DEFAULTS) {
        ApplyOptionsToDialog(hwndDlg, PluginOptions{}, ctx);
        SetOptionsInlineNotice(
            hwndDlg, ctx, OptNoticeKind::kInfo,
            L"Defaults restored \x2014 click OK to save or Cancel to undo.");
        return TRUE;
      }

      if (id == IDOK) {
        const Base64Options b64 = ReadBase64FromDialog(hwndDlg);
        const Base64Validation val =
            ValidateBase64Config(b64.alphabet, b64.emitPadding, b64.padChar);
        if (!val.ok) {
          SendDlgItemMessageW(hwndDlg, IDC_OPT_NAV, LB_SETCURSEL, 1, 0);
          ShowOptionsPage(hwndDlg, 1, ctx);
          SetOptionsInlineNotice(hwndDlg, ctx, OptNoticeKind::kError,
                                 L"Base64: " + utf8_to_utf16(val.error));
          MessageBeep(MB_ICONWARNING);
          const int focusId = (val.error.find("Padding") != std::string::npos)
                                  ? IDC_EDT_B64_PAD
                                  : IDC_EDT_B64_ALPHABET;
          HWND hTarget = GetDlgItem(hwndDlg, focusId);
          if (hTarget != nullptr) {
            SetFocus(hTarget);
            SendMessageW(hTarget, EM_SETSEL, 0, -1);
          }
          return TRUE;
        }

        PluginOptions &opt = ctx->frame->m_options;
        // Page 0
        if (IsDlgButtonChecked(hwndDlg, IDC_RDO_EOL_WIN) == BST_CHECKED)
          opt.eolMode = 1;
        else if (IsDlgButtonChecked(hwndDlg, IDC_RDO_EOL_UNIX) == BST_CHECKED)
          opt.eolMode = 2;
        else
          opt.eolMode = 0;

        opt.allowJson5 =
            (IsDlgButtonChecked(hwndDlg, IDC_CHK_ALLOW_JSON5) == BST_CHECKED);
        opt.ensureAscii =
            (IsDlgButtonChecked(hwndDlg, IDC_CHK_ENSURE_ASCII) == BST_CHECKED);
        opt.minKeepComments =
            (IsDlgButtonChecked(hwndDlg, IDC_CHK_MIN_KEEP_COMMENTS) ==
             BST_CHECKED);
        if (IsDlgButtonChecked(hwndDlg, IDC_RDO_INDENT_TAB) == BST_CHECKED) {
          opt.formatUseSpaces = false;
        } else {
          opt.formatUseSpaces = true;
          if (IsDlgButtonChecked(hwndDlg, IDC_RDO_INDENT_2) == BST_CHECKED)
            opt.formatSpaces = 2;
          else if (IsDlgButtonChecked(hwndDlg, IDC_RDO_INDENT_8) == BST_CHECKED)
            opt.formatSpaces = 8;
          else
            opt.formatSpaces = 4;
        }
        opt.formatKeepIndent =
            (IsDlgButtonChecked(hwndDlg, IDC_CHK_FORMAT_KEEP_INDENT) ==
             BST_CHECKED);
        opt.treeDockPos = static_cast<TreeDockPos>(
            SendDlgItemMessageW(hwndDlg, IDC_CMB_TREE_DOCK, CB_GETCURSEL, 0, 0));

        // Page 1
        opt.base64 = b64;

        // Page 2
        opt.hex.uppercase =
            (SendDlgItemMessageW(hwndDlg, IDC_CMB_HEX_CASE, CB_GETCURSEL, 0,
                                 0) == 0);
        opt.hex.separator = static_cast<HexSeparator>(
            SendDlgItemMessageW(hwndDlg, IDC_CMB_HEX_SEP, CB_GETCURSEL, 0, 0));
        opt.url.spaceAsPlus =
            (SendDlgItemMessageW(hwndDlg, IDC_CMB_URL_SPACE, CB_GETCURSEL, 0,
                                 0) == 1);
        opt.url.decodePlusAsSpace =
            (IsDlgButtonChecked(hwndDlg, IDC_CHK_URL_DECODE_PLUS) ==
             BST_CHECKED);
        opt.html.encodeNonAscii =
            (IsDlgButtonChecked(hwndDlg, IDC_CHK_HTML_NON_ASCII) ==
             BST_CHECKED);

        // Page 3
        opt.hash.format = static_cast<HashOutputFormat>(
            SendDlgItemMessageW(hwndDlg, IDC_CMB_HASH_FMT, CB_GETCURSEL, 0, 0));
        opt.hash.action = static_cast<HashOutputAction>(
            SendDlgItemMessageW(hwndDlg, IDC_CMB_HASH_ACT, CB_GETCURSEL, 0, 0));
        opt.time.useUtc =
            (SendDlgItemMessageW(hwndDlg, IDC_CMB_TIME_TZ, CB_GETCURSEL, 0,
                                 0) == 1);
        opt.time.dateFormat = static_cast<TimeDateFormat>(
            SendDlgItemMessageW(hwndDlg, IDC_CMB_TIME_FMT, CB_GETCURSEL, 0, 0));
        opt.time.timestampUnit = static_cast<TimestampOutputUnit>(
            SendDlgItemMessageW(hwndDlg, IDC_CMB_TIME_UNIT, CB_GETCURSEL, 0, 0));

        ctx->frame->SaveOptions();
        EndDialog(hwndDlg, IDOK);
        return TRUE;
      }

      if (id == IDCANCEL) {
        EndDialog(hwndDlg, IDCANCEL);
        return TRUE;
      }
      break;
    }
    case WM_GETMINMAXINFO: {
      if (ctx != nullptr && ctx->minTrackW > 0 && ctx->minTrackH > 0) {
        MINMAXINFO *pmmi = reinterpret_cast<MINMAXINFO *>(lParam);
        if (pmmi != nullptr) {
          pmmi->ptMinTrackSize.x = ctx->minTrackW;
          pmmi->ptMinTrackSize.y = ctx->minTrackH;
          return TRUE;
        }
      }
      break;
    }
    case WM_SIZE: {
      if (wParam != SIZE_MINIMIZED && ctx != nullptr && !ctx->anchors.empty()) {
        LayoutOptionsDialog(hwndDlg, ctx, LOWORD(lParam), HIWORD(lParam));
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
  try {
    INITCOMMONCONTROLSEX icex{};
    icex.dwSize = sizeof(icex);
    icex.dwICC = ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&icex);

    const TreeDockPos oldDock = m_options.treeDockPos;
    OptionsDlgContext ctx;
    ctx.frame = this;
    const bool accepted =
        (DialogBoxParamW(EEGetInstanceHandle(), MAKEINTRESOURCEW(IDD_OPTIONS),
                         hwndParent, OptionsDlgProc,
                         reinterpret_cast<LPARAM>(&ctx)) == IDOK);

    if (accepted && m_options.treeDockPos != oldDock &&
        m_hCustomBar != nullptr && IsWindow(m_hCustomBar)) {
      HWND host = GetHostHwnd();
      if (host != nullptr && IsWindow(host)) {
        Editor_CustomBarClose(host, m_nBarID);
        ResetCustomBarState();
        ToggleTreeView(host);
      }
    }
    return accepted;
  } catch (...) {
    return false;
  }
}

BOOL MyCFrame::SetProperties(HWND hwnd) {
  try {
    // Note: hwnd here is the Plug-ins Settings dialog, NOT an editor view.
    // Never overwrite m_hWndLastView with it.
    return ShowOptionsDialog(hwnd) ? TRUE : FALSE;
  } catch (...) {
    return FALSE;
  }
}

// --------------------------------------------------------------------------------
// 菜单与事件处理
// --------------------------------------------------------------------------------

void MyCFrame::OnCommand(HWND hwndView) {
  try {
    LoadOptions();
    m_hWndLastView = hwndView;
    SyncHostThemeAndDpi(hwndView);

    auto setIcon = [this](HMENU hTarget, UINT idOrPos, UINT lightId,
                          UINT darkId, bool byPos = false) {
      HBITMAP hBmp = GetMenuIcon(lightId, darkId);
      if (hBmp == nullptr)
        return;
      MENUITEMINFOW mii{};
      mii.cbSize = sizeof(mii);
      mii.fMask = MIIM_BITMAP;
      mii.hbmpItem = hBmp;
      SetMenuItemInfoW(hTarget, idOrPos, byPos ? TRUE : FALSE, &mii);
    };

    ScopedMenu hMenu(CreatePopupMenu());
    if (!hMenu)
      return;
    AppendMenuW(hMenu.get(), MF_STRING, IDM_JSON_FORMAT, L"JS&Format");
    AppendMenuW(hMenu.get(), MF_STRING, IDM_JSON_SORT, L"JS&Sort");
    AppendMenuW(hMenu.get(), MF_STRING, IDM_JSON_MINIFY, L"JS&Min");

    const bool treeOpen = (m_hCustomBar != nullptr && IsWindow(m_hCustomBar));
    AppendMenuW(hMenu.get(), MF_STRING | (treeOpen ? MF_CHECKED : MF_UNCHECKED),
                IDM_JSON_TREE, L"JSON &TreeView");
    AppendMenuW(hMenu.get(), MF_SEPARATOR, 0, nullptr);

    AppendMenuW(hMenu.get(), MF_STRING, IDM_TIMESTAMP, L"Timestamp / &Date");
    AppendMenuW(hMenu.get(), MF_SEPARATOR, 0, nullptr);

    // Hash Submenu (ownership transferred to hMenu on successful AppendMenuW)
    ScopedMenu hHashMenu(CreatePopupMenu());
    if (!hHashMenu)
      return;
    AppendMenuW(hHashMenu.get(), MF_STRING, IDM_MD5, L"&MD5");
    AppendMenuW(hHashMenu.get(), MF_STRING, IDM_SHA1, L"SHA-&1");
    AppendMenuW(hHashMenu.get(), MF_STRING, IDM_SHA256, L"SHA-&256");
    AppendMenuW(hHashMenu.get(), MF_STRING, IDM_SHA512, L"SHA-&512");
    const UINT hashPos = static_cast<UINT>(GetMenuItemCount(hMenu.get()));
    HMENU hHashRaw = hHashMenu.get();
    if (AppendMenuW(hMenu.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(hHashRaw),
                    L"&Hash")) {
      hHashMenu.release();
    } else {
      return;
    }
    AppendMenuW(hMenu.get(), MF_SEPARATOR, 0, nullptr);

    // Mime Tools Submenu
    ScopedMenu hMimeMenu(CreatePopupMenu());
    if (!hMimeMenu)
      return;
    AppendMenuW(hMimeMenu.get(), MF_STRING, IDM_B64_ENCODE, L"Base64 &Encode");
    AppendMenuW(hMimeMenu.get(), MF_STRING, IDM_B64_DECODE, L"Base64 &Decode");
    AppendMenuW(hMimeMenu.get(), MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMimeMenu.get(), MF_STRING, IDM_URL_ENCODE, L"&URL Encode");
    AppendMenuW(hMimeMenu.get(), MF_STRING, IDM_URL_DECODE, L"URL De&code");
    AppendMenuW(hMimeMenu.get(), MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMimeMenu.get(), MF_STRING, IDM_HEX_ENCODE, L"&Hex Encode");
    AppendMenuW(hMimeMenu.get(), MF_STRING, IDM_HEX_DECODE, L"Hex Dec&ode");
    AppendMenuW(hMimeMenu.get(), MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMimeMenu.get(), MF_STRING, IDM_HTML_ENCODE, L"HT&ML Encode");
    AppendMenuW(hMimeMenu.get(), MF_STRING, IDM_HTML_DECODE, L"HTML Deco&de");
    AppendMenuW(hMimeMenu.get(), MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMimeMenu.get(), MF_STRING, IDM_QP_ENCODE, L"&QP Encode");
    AppendMenuW(hMimeMenu.get(), MF_STRING, IDM_QP_DECODE, L"QP Decod&e");
    AppendMenuW(hMimeMenu.get(), MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hMimeMenu.get(), MF_STRING, IDM_SAML_DECODE, L"&SAML Decode");
    const UINT mimePos = static_cast<UINT>(GetMenuItemCount(hMenu.get()));
    HMENU hMimeRaw = hMimeMenu.get();
    if (AppendMenuW(hMenu.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(hMimeRaw),
                    L"Mi&me Tools")) {
      hMimeMenu.release();
    } else {
      return;
    }
    AppendMenuW(hMenu.get(), MF_SEPARATOR, 0, nullptr);

    AppendMenuW(hMenu.get(), MF_STRING, IDM_OPTIONS, L"&Options...");

    setIcon(hMenu.get(), IDM_JSON_FORMAT, IDI_MENU_FORMAT_LIGHT,
            IDI_MENU_FORMAT_DARK);
    setIcon(hMenu.get(), IDM_JSON_SORT, IDI_MENU_SORT_LIGHT,
            IDI_MENU_SORT_DARK);
    setIcon(hMenu.get(), IDM_JSON_MINIFY, IDI_MENU_MIN_LIGHT,
            IDI_MENU_MIN_DARK);
    setIcon(hMenu.get(), IDM_JSON_TREE, IDI_MENU_TREE_LIGHT,
            IDI_MENU_TREE_DARK);
    setIcon(hMenu.get(), IDM_TIMESTAMP, IDI_MENU_TIME_LIGHT,
            IDI_MENU_TIME_DARK);
    setIcon(hMenu.get(), hashPos, IDI_MENU_HASH_LIGHT, IDI_MENU_HASH_DARK,
            true);
    setIcon(hMenu.get(), mimePos, IDI_MENU_MIME_LIGHT, IDI_MENU_MIME_DARK,
            true);
    setIcon(hMenu.get(), IDM_OPTIONS, IDI_MENU_OPTIONS_LIGHT,
            IDI_MENU_OPTIONS_DARK);

    setIcon(hMimeRaw, IDM_B64_ENCODE, IDI_MENU_B64_ENC_LIGHT,
            IDI_MENU_B64_ENC_DARK);
    setIcon(hMimeRaw, IDM_B64_DECODE, IDI_MENU_B64_DEC_LIGHT,
            IDI_MENU_B64_DEC_DARK);
    setIcon(hMimeRaw, IDM_URL_ENCODE, IDI_MENU_URL_ENC_LIGHT,
            IDI_MENU_URL_ENC_DARK);
    setIcon(hMimeRaw, IDM_URL_DECODE, IDI_MENU_URL_DEC_LIGHT,
            IDI_MENU_URL_DEC_DARK);
    setIcon(hMimeRaw, IDM_HEX_ENCODE, IDI_MENU_HEX_ENC_LIGHT,
            IDI_MENU_HEX_ENC_DARK);
    setIcon(hMimeRaw, IDM_HEX_DECODE, IDI_MENU_HEX_DEC_LIGHT,
            IDI_MENU_HEX_DEC_DARK);
    setIcon(hMimeRaw, IDM_HTML_ENCODE, IDI_MENU_HTML_ENC_LIGHT,
            IDI_MENU_HTML_ENC_DARK);
    setIcon(hMimeRaw, IDM_HTML_DECODE, IDI_MENU_HTML_DEC_LIGHT,
            IDI_MENU_HTML_DEC_DARK);
    setIcon(hMimeRaw, IDM_QP_ENCODE, IDI_MENU_QP_ENC_LIGHT,
            IDI_MENU_QP_ENC_DARK);
    setIcon(hMimeRaw, IDM_QP_DECODE, IDI_MENU_QP_DEC_LIGHT,
            IDI_MENU_QP_DEC_DARK);
    setIcon(hMimeRaw, IDM_SAML_DECODE, IDI_MENU_SAML_DEC_LIGHT,
            IDI_MENU_SAML_DEC_DARK);

    setIcon(hHashRaw, IDM_MD5, IDI_MENU_HASH_MD5_LIGHT, IDI_MENU_HASH_MD5_DARK);
    setIcon(hHashRaw, IDM_SHA1, IDI_MENU_HASH_SHA1_LIGHT,
            IDI_MENU_HASH_SHA1_DARK);
    setIcon(hHashRaw, IDM_SHA256, IDI_MENU_HASH_SHA256_LIGHT,
            IDI_MENU_HASH_SHA256_DARK);
    setIcon(hHashRaw, IDM_SHA512, IDI_MENU_HASH_SHA512_LIGHT,
            IDI_MENU_HASH_SHA512_DARK);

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
        const LRESULT hit = SendMessageW(hUnder, TB_HITTEST, 0,
                                         reinterpret_cast<LPARAM>(&ptClient));
        if (hit >= 0 &&
            SendMessageW(hUnder, TB_GETITEMRECT, static_cast<WPARAM>(hit),
                         reinterpret_cast<LPARAM>(&rcBtn)) != FALSE) {
          MapWindowPoints(hUnder, nullptr, reinterpret_cast<LPPOINT>(&rcBtn),
                          2);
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
        hMenu.get(),
        TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON | TPM_RETURNCMD |
            TPM_VERTICAL,
        anchor.x, anchor.y, hwndView, anchor.use_exclude_rect ? &tpm : nullptr);
    hMenu.reset();

    switch (selId) {
    case IDM_JSON_TREE:
      ToggleTreeView(hwndView);
      break;
    case IDM_OPTIONS:
      ShowOptionsDialog(hwndView);
      break;
    case IDM_B64_ENCODE:
      MimeTools::EncodeBase64(hwndView, m_options);
      break;
    case IDM_B64_DECODE:
      MimeTools::DecodeBase64(hwndView, m_options);
      break;
    case IDM_URL_ENCODE:
      MimeTools::EncodeUrl(hwndView, m_options);
      break;
    case IDM_URL_DECODE:
      MimeTools::DecodeUrl(hwndView, m_options);
      break;
    case IDM_HEX_ENCODE:
      MimeTools::EncodeHex(hwndView, m_options);
      break;
    case IDM_HEX_DECODE:
      MimeTools::DecodeHex(hwndView);
      break;
    case IDM_SAML_DECODE:
      MimeTools::DecodeSaml(hwndView);
      break;
    case IDM_HTML_ENCODE:
      MimeTools::EncodeHtml(hwndView, m_options);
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
      MimeTools::HashMD5(hwndView, m_options);
      break;
    case IDM_SHA1:
      MimeTools::HashSHA1(hwndView, m_options);
      break;
    case IDM_SHA256:
      MimeTools::HashSHA256(hwndView, m_options);
      break;
    case IDM_SHA512:
      MimeTools::HashSHA512(hwndView, m_options);
      break;
    case IDM_TIMESTAMP:
      MimeTools::ConvertTimestamp(hwndView, m_options);
      break;
    case IDM_JSON_FORMAT:
    case IDM_JSON_SORT:
    case IDM_JSON_MINIFY:
      ProcessJson(hwndView, selId);
      break;
    default:
      break;
    }
  } catch (const std::exception &e) {
    if (hwndView != nullptr && IsWindow(hwndView)) {
      std::wstring msg = L"JSTool Error: " + utf8_to_utf16(e.what());
      Editor_SetStatusW(hwndView, msg.c_str());
    }
  } catch (...) {
    if (hwndView != nullptr && IsWindow(hwndView)) {
      Editor_SetStatusW(hwndView, L"JSTool Error: unexpected error.");
    }
  }
}

void MyCFrame::OnEvents(HWND hwndView, UINT nEvent, LPARAM lParam) {
  try {
    if (nEvent & EVENT_CREATE_FRAME) {
      LoadOptions();
    }
    if (nEvent & EVENT_CUSTOM_BAR_CLOSED) {
      const CUSTOM_BAR_CLOSE_INFO *pInfo =
          reinterpret_cast<const CUSTOM_BAR_CLOSE_INFO *>(lParam);
      if (pInfo != nullptr && pInfo->nID == m_nBarID) {
        if (!m_suppressUserCloseRemoval) {
          if (m_activeTreeDoc != nullptr) {
            m_docTreeSessions.erase(m_activeTreeDoc);
          }
          const HEEDOC curDoc = GetActiveDocHandle(hwndView);
          if (curDoc != nullptr) {
            m_docTreeSessions.erase(curDoc);
          }
        }
        ResetCustomBarState();
      }
    }
    const bool barOpen =
        (m_hCustomBar != nullptr && IsWindow(m_hCustomBar));
    const bool docClosed = ((nEvent & EVENT_DOC_CLOSE) != 0);
    const bool docSwitched = ((nEvent & EVENT_DOC_SEL_CHANGED) != 0);
    const bool fileOpened = ((nEvent & EVENT_FILE_OPENED) != 0);
    const bool docModified = ((nEvent & (EVENT_CHANGE | EVENT_MODIFIED)) != 0);

    if (docClosed || docSwitched) {
      if (barOpen || !m_docTreeSessions.empty()) {
        SyncTreeViewToActiveDoc(hwndView, docClosed);
      }
    } else if (fileOpened && barOpen) {
      const HEEDOC curDoc = GetActiveDocHandle(hwndView);
      if (curDoc != nullptr && curDoc == m_activeTreeDoc) {
        auto it = m_docTreeSessions.find(curDoc);
        if (it != m_docTreeSessions.end()) {
          it->second.arena.reset();
          it->second.outdated = false;
        }
        UpdateTreeView(hwndView, false);
      }
    }

    if (docModified && !m_bUpdating) {
      const HEEDOC curDoc = GetActiveDocHandle(hwndView);
      if (curDoc != nullptr) {
        auto it = m_docTreeSessions.find(curDoc);
        if (it != m_docTreeSessions.end()) {
          it->second.outdated = true;
        }
        if (barOpen && m_activeTreeDoc == curDoc && !m_docOutdated) {
          m_docOutdated = true;
          SetSearchStatusText(L"Outdated");
        }
      }
    }
    if (nEvent & EVENT_UI_CHANGED) {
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
    }
    if (nEvent & EVENT_CLOSE_FRAME) {
      ReleaseFrameResources();
    }
  } catch (...) {
  }
}

LRESULT CALLBACK MyCFrame::CustomBarProc(HWND hwnd, UINT uMsg, WPARAM wParam,
                                         LPARAM lParam) {
  try {
    MyCFrame *pFrame =
        reinterpret_cast<MyCFrame *>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (uMsg) {
    case WM_DESTROY:
      KillTimer(hwnd, kSearchDebounceTimerId);
      KillTimer(hwnd, kDocSyncTimerId);
      if (pFrame != nullptr) {
        pFrame->CancelAsyncParse();
        pFrame->CancelAsyncSearch();
        if (pFrame->m_bgState) {
          std::lock_guard<std::mutex> lock(pFrame->m_bgState->mtx);
          if (pFrame->m_bgState->notifyHwnd == hwnd) {
            pFrame->m_bgState->notifyHwnd = nullptr;
          }
        }
      }
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
      return 0;
    case WM_NCDESTROY:
      KillTimer(hwnd, kSearchDebounceTimerId);
      KillTimer(hwnd, kDocSyncTimerId);
      SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
      return DefWindowProcW(hwnd, uMsg, wParam, lParam);
    case WM_APP_PARSE_DONE: {
      if (pFrame != nullptr && pFrame->m_bgState) {
        HEEDOC parsedDoc = nullptr;
        bool isEmpty = false;
        bool parseOk = false;
        std::shared_ptr<const JsonTreeArena> arena;
        std::wstring errW;
        bool isAutoSync = false;
        bool closeIfNonJson = false;
        bool hasSearchQuery = false;
        bool ready = false;
        {
          std::lock_guard<std::mutex> lock(pFrame->m_bgState->mtx);
          if (pFrame->m_bgState->hasParseResult &&
              pFrame->m_bgState->parseResultGen ==
                  pFrame->m_bgState->parseGen.load(
                      std::memory_order_acquire)) {
            parsedDoc = pFrame->m_bgState->parseResultDoc;
            isEmpty = pFrame->m_bgState->parseIsEmpty;
            parseOk = pFrame->m_bgState->parseOk;
            arena = std::move(pFrame->m_bgState->parseArena);
            errW = std::move(pFrame->m_bgState->parseError);
            isAutoSync = pFrame->m_bgState->parseIsAutoSync;
            closeIfNonJson = pFrame->m_bgState->parseCloseIfNonJson;
            hasSearchQuery = pFrame->m_bgState->parseHasSearchQuery;
            pFrame->m_bgState->hasParseResult = false;
            ready = true;
          }
        }
        if (ready) {
          pFrame->ApplyParseResult(parsedDoc, isEmpty, parseOk,
                                   std::move(arena), errW, isAutoSync,
                                   closeIfNonJson, hasSearchQuery);
        }
      }
      return 0;
    }
    case WM_APP_SEARCH_DONE: {
      if (pFrame != nullptr && pFrame->m_bgState) {
        uint64_t gen = 0;
        std::wstring query;
        std::vector<uint32_t> hits;
        bool navigate = false;
        bool ready = false;
        {
          std::lock_guard<std::mutex> lock(pFrame->m_bgState->mtx);
          if (pFrame->m_bgState->hasResult &&
              pFrame->m_bgState->resultGen ==
                  pFrame->m_bgState->searchGen.load(
                      std::memory_order_acquire)) {
            gen = pFrame->m_bgState->resultGen;
            query = std::move(pFrame->m_bgState->resultQueryW);
            hits = std::move(pFrame->m_bgState->resultIndices);
            navigate = pFrame->m_bgState->resultNavigate;
            pFrame->m_bgState->hasResult = false;
            ready = true;
          }
        }
        if (ready) {
          pFrame->ApplySearchResults(gen, query, std::move(hits), navigate);
        }
      }
      return 0;
    }
    case WM_COMMAND: {
      const WORD cmdId = LOWORD(wParam);
      if (cmdId == IDC_REFRESH_BUTTON) {
        if (pFrame != nullptr && pFrame->m_hWndLastView != nullptr &&
            IsWindow(pFrame->m_hWndLastView)) {
          pFrame->UpdateTreeView(pFrame->m_hWndLastView);
        }
        return 0;
      }
      if (cmdId == IDC_BTN_SEARCH_CLEAR) {
        if (pFrame != nullptr && pFrame->m_hSearchBox != nullptr &&
            IsWindow(pFrame->m_hSearchBox)) {
          SetWindowTextW(pFrame->m_hSearchBox, L"");
          pFrame->ExecuteSearch(true, false, false);
          SetFocus(pFrame->m_hSearchBox);
        }
        return 0;
      }
      if (cmdId == IDC_BTN_SEARCH_PREV) {
        if (pFrame != nullptr) {
          pFrame->ExecuteSearch(false, true, true);
        }
        return 0;
      }
      if (cmdId == IDC_BTN_SEARCH_NEXT) {
        if (pFrame != nullptr) {
          pFrame->ExecuteSearch(false, false, true);
        }
        return 0;
      }
      if (cmdId == IDC_TXT_SEARCH && HIWORD(wParam) == EN_CHANGE) {
        if (pFrame != nullptr &&
            (pFrame->m_bUpdating ||
             pFrame->IsImeComposing(pFrame->m_hSearchBox))) {
          KillTimer(hwnd, kSearchDebounceTimerId);
          return 0;
        }
        const bool isLarge =
            (pFrame != nullptr && pFrame->m_treeArena != nullptr &&
             pFrame->m_treeArena->NodeCount() >= kAsyncSearchNodeThreshold);
        SetTimer(hwnd, kSearchDebounceTimerId,
                 isLarge ? kLargeTreeSearchDebounceMs : kSearchDebounceMs,
                 nullptr);
        return 0;
      }
      break;
    }
    case WM_TIMER: {
      if (wParam == kDocSyncTimerId) {
        KillTimer(hwnd, kDocSyncTimerId);
        if (pFrame != nullptr) {
          HWND target =
              (pFrame->m_hWndLastView != nullptr &&
               IsWindow(pFrame->m_hWndLastView))
                  ? pFrame->m_hWndLastView
                  : pFrame->GetHostHwnd();
          if (target != nullptr && IsWindow(target)) {
            pFrame->UpdateTreeView(target, true);
          }
        }
        return 0;
      }
      if (wParam == kSearchDebounceTimerId) {
        KillTimer(hwnd, kSearchDebounceTimerId);
        if (pFrame != nullptr &&
            !pFrame->IsImeComposing(pFrame->m_hSearchBox)) {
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
        if (pFrame->m_barPalette.useCustomDark) {
          HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
          HPEN hPen = CreatePen(
              PS_SOLID, 1, static_cast<COLORREF>(pFrame->m_barPalette.btnBorder));
          if (hPen != nullptr) {
            HGDIOBJ oldPen = SelectObject(hdc, hPen);
            if (pFrame->m_hSearchBox != nullptr &&
                IsWindowVisible(pFrame->m_hSearchBox)) {
              RECT rcSrch{};
              GetWindowRect(pFrame->m_hSearchBox, &rcSrch);
              MapWindowPoints(nullptr, hwnd, reinterpret_cast<LPPOINT>(&rcSrch),
                              2);
              InflateRect(&rcSrch, 1, 1);
              Rectangle(hdc, rcSrch.left, rcSrch.top, rcSrch.right,
                        rcSrch.bottom);
            }
            if (pFrame->m_hTreeView != nullptr &&
                IsWindowVisible(pFrame->m_hTreeView)) {
              RECT rcTv{};
              GetWindowRect(pFrame->m_hTreeView, &rcTv);
              MapWindowPoints(nullptr, hwnd, reinterpret_cast<LPPOINT>(&rcTv),
                              2);
              MoveToEx(hdc, 0, rcTv.top - 1, nullptr);
              LineTo(hdc, rc.right, rcTv.top - 1);
            }
            SelectObject(hdc, oldPen);
            DeleteObject(hPen);
          }
          SelectObject(hdc, oldBrush);
        }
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
      const bool isBarBtn =
          (lpnmhdr != nullptr &&
           (lpnmhdr->idFrom == IDC_REFRESH_BUTTON ||
            lpnmhdr->idFrom == IDC_BTN_SEARCH_CLEAR ||
            lpnmhdr->idFrom == IDC_BTN_SEARCH_PREV ||
            lpnmhdr->idFrom == IDC_BTN_SEARCH_NEXT));
      if (isBarBtn && lpnmhdr->code == NM_CUSTOMDRAW && pFrame != nullptr &&
          pFrame->m_barPalette.useCustomDark) {
        LPNMCUSTOMDRAW pCustom = reinterpret_cast<LPNMCUSTOMDRAW>(lParam);
        if (pCustom->dwDrawStage == CDDS_PREPAINT) {
          const UINT state = pCustom->uItemState;
          const bool disabled = (state & CDIS_DISABLED) != 0;
          const uint32_t bg = disabled
                                  ? static_cast<uint32_t>(pFrame->m_crBarBack)
                                  : ((state & CDIS_SELECTED)
                                         ? pFrame->m_barPalette.btnPressedBack
                                         : ((state & CDIS_HOT)
                                                ? pFrame->m_barPalette.btnHoverBack
                                                : pFrame->m_barPalette.btnBack));
          const uint32_t border = (!disabled && (state & CDIS_FOCUS))
                                      ? pFrame->m_barPalette.btnFocusBorder
                                      : pFrame->m_barPalette.btnBorder;
          const uint32_t fg = disabled
                                  ? UiTheme::BlendRgb(
                                        static_cast<uint32_t>(pFrame->m_crBarBack),
                                        pFrame->m_barPalette.btnText, 110)
                                  : pFrame->m_barPalette.btnText;

          HDC hdc = pCustom->hdc;
          HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(DC_BRUSH));
          HGDIOBJ oldPen = SelectObject(hdc, GetStockObject(DC_PEN));
          SetDCBrushColor(hdc, static_cast<COLORREF>(bg));
          SetDCPenColor(hdc, static_cast<COLORREF>(border));
          Rectangle(hdc, pCustom->rc.left, pCustom->rc.top, pCustom->rc.right,
                    pCustom->rc.bottom);
          SelectObject(hdc, oldPen);
          SelectObject(hdc, oldBrush);

          wchar_t text[64]{};
          GetWindowTextW(lpnmhdr->hwndFrom, text,
                         static_cast<int>(_countof(text)));
          HGDIOBJ oldFont = (pFrame->m_hUiFont != nullptr)
                                ? SelectObject(hdc, pFrame->m_hUiFont)
                                : nullptr;
          SetBkMode(hdc, TRANSPARENT);
          SetTextColor(hdc, static_cast<COLORREF>(fg));
          DrawTextW(hdc, text, -1, &pCustom->rc,
                    DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
          if (oldFont != nullptr) {
            SelectObject(hdc, oldFont);
          }
          return CDRF_SKIPDEFAULT;
        }
        return CDRF_DODEFAULT;
      }
      if (lpnmhdr != nullptr && lpnmhdr->idFrom == IDC_TREE_VIEW) {
        if (lpnmhdr->code == NM_CUSTOMDRAW && pFrame != nullptr &&
            pFrame->m_barPalette.useCustomDark) {
          LPNMTVCUSTOMDRAW pTv = reinterpret_cast<LPNMTVCUSTOMDRAW>(lParam);
          if (pTv->nmcd.dwDrawStage == CDDS_PREPAINT) {
            return CDRF_NOTIFYITEMDRAW;
          }
          if (pTv->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
            if ((pTv->nmcd.uItemState & CDIS_SELECTED) != 0) {
              return CDRF_NOTIFYPOSTPAINT;
            }
            return CDRF_DODEFAULT;
          }
          if (pTv->nmcd.dwDrawStage == CDDS_ITEMPOSTPAINT) {
            HWND hTree = lpnmhdr->hwndFrom;
            HTREEITEM hItem =
                reinterpret_cast<HTREEITEM>(pTv->nmcd.dwItemSpec);
            RECT rcText{};
            if (hItem != nullptr &&
                TreeView_GetItemRect(hTree, hItem, &rcText, TRUE)) {
              TVITEMW tvi{};
              tvi.hItem = hItem;
              tvi.mask = TVIF_PARAM;
              if (TreeView_GetItem(hTree, &tvi)) {
                std::wstring itemText;
                if (tvi.lParam > 0 && pFrame->m_treeArena != nullptr &&
                    pFrame->m_treeArena->IsValid() &&
                    static_cast<size_t>(tvi.lParam - 1) <
                        pFrame->m_treeArena->NodeCount()) {
                  const uint32_t nodeIdx =
                      static_cast<uint32_t>(tvi.lParam - 1);
                  itemText = utf8_to_utf16(
                      pFrame->m_treeArena->FormatNodeLabelUtf8(nodeIdx));
                  if (!itemText.empty()) {
                    CleanStringW(&itemText[0]);
                  }
                } else {
                  wchar_t buf[512]{};
                  TVITEMW tviText{};
                  tviText.hItem = hItem;
                  tviText.mask = TVIF_TEXT;
                  tviText.pszText = buf;
                  tviText.cchTextMax = static_cast<int>(_countof(buf));
                  if (TreeView_GetItem(hTree, &tviText)) {
                    itemText = buf;
                  }
                }

                const int padX = pFrame->ScaleDpi(2);
                RECT rcFill = rcText;
                rcFill.left =
                    (std::max)(pTv->nmcd.rc.left, rcFill.left - padX);
                rcFill.right =
                    (std::min)(pTv->nmcd.rc.right, rcFill.right + padX);

                const bool focused = (GetFocus() == hTree);
                const uint32_t bg = focused
                                        ? pFrame->m_barPalette.selFocusBack
                                        : pFrame->m_barPalette.selBlurBack;
                const uint32_t fg = focused
                                        ? pFrame->m_barPalette.selFocusText
                                        : pFrame->m_barPalette.selBlurText;

                HDC hdc = pTv->nmcd.hdc;
                HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(DC_BRUSH));
                HGDIOBJ oldPen = SelectObject(hdc, GetStockObject(DC_PEN));
                SetDCBrushColor(hdc, static_cast<COLORREF>(bg));
                SetDCPenColor(
                    hdc, static_cast<COLORREF>(
                             focused ? pFrame->m_barPalette.selFocusBorder
                                     : bg));
                Rectangle(hdc, rcFill.left, rcFill.top, rcFill.right,
                          rcFill.bottom);
                SelectObject(hdc, oldPen);
                SelectObject(hdc, oldBrush);

                HGDIOBJ oldFont = (pFrame->m_hUiFont != nullptr)
                                      ? SelectObject(hdc, pFrame->m_hUiFont)
                                      : nullptr;
                SetBkMode(hdc, TRANSPARENT);
                SetTextColor(hdc, static_cast<COLORREF>(fg));
                DrawTextW(hdc, itemText.c_str(), -1, &rcText,
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX |
                              DT_END_ELLIPSIS);
                if (oldFont != nullptr) {
                  SelectObject(hdc, oldFont);
                }
              }
            }
            return CDRF_DODEFAULT;
          }
          return CDRF_DODEFAULT;
        }
        if (lpnmhdr->code == TVN_ITEMEXPANDINGW) {
          LPNMTREEVIEWW pnmtv = reinterpret_cast<LPNMTREEVIEWW>(lParam);
          if (pnmtv->action == TVE_EXPAND && pFrame != nullptr &&
              pFrame->m_treeArena != nullptr &&
              pFrame->m_treeArena->IsValid()) {
            HTREEITEM hItem = pnmtv->itemNew.hItem;
            HWND hTree = lpnmhdr->hwndFrom;
            if (TreeView_GetChild(hTree, hItem) == nullptr) {
              TVITEMW tvi{};
              tvi.hItem = hItem;
              tvi.mask = TVIF_PARAM;
              if (TreeView_GetItem(hTree, &tvi)) {
                if (tvi.lParam > 0) {
                  pFrame->ExpandTreeNodeChildren(
                      hTree, hItem, static_cast<uint32_t>(tvi.lParam - 1));
                } else if (tvi.lParam < 0) {
                  pFrame->ExpandTreeBucket(
                      hTree, hItem, static_cast<uint32_t>((-tvi.lParam) - 1));
                }
              }
            }
          }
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
                   !pFrame->m_bProgrammaticSelect &&
                   !pFrame->m_pendingDocSync &&
                   pFrame->m_treeArena != nullptr &&
                   pFrame->m_treeArena->IsValid()) {
          LPNMTREEVIEWW pnmtv = reinterpret_cast<LPNMTREEVIEWW>(lParam);
          if (pnmtv->itemNew.lParam > 0) {
            const uint32_t nodeIdx =
                static_cast<uint32_t>(pnmtv->itemNew.lParam - 1);
            if (nodeIdx < pFrame->m_treeArena->NodeCount() &&
                pFrame->m_hWndLastView != nullptr &&
                IsWindow(pFrame->m_hWndLastView)) {
              pFrame->JumpToNode(pFrame->m_hWndLastView, nodeIdx);
            }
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
