# 零依赖 Win32 RAII 模式模板（C++17）

适用于 `emjstool` 内部工具头（例如后续新增 `src/win32_raii.h`）。所有类型均只依赖标准库与 Windows SDK，不引入 WIL/ATL。

## 1. GDI / Menu / CNG 智能句柄

```cpp
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>

#include <memory>
#include <type_traits>

namespace win32_raii {

struct GdiObjectDeleter {
  void operator()(HGDIOBJ obj) const noexcept {
    if (obj != nullptr) {
      ::DeleteObject(obj);
    }
  }
};

template <typename HandleT>
using UniqueGdiObject =
    std::unique_ptr<std::remove_pointer_t<HandleT>, GdiObjectDeleter>;

using UniqueHBitmap = UniqueGdiObject<HBITMAP>;
using UniqueHFont = UniqueGdiObject<HFONT>;
using UniqueHBrush = UniqueGdiObject<HBRUSH>;

struct MenuDeleter {
  void operator()(HMENU menu) const noexcept {
    if (menu != nullptr) {
      ::DestroyMenu(menu);
    }
  }
};

using UniqueHMenu = std::unique_ptr<std::remove_pointer_t<HMENU>, MenuDeleter>;

struct BCryptHashDeleter {
  void operator()(BCRYPT_HASH_HANDLE handle) const noexcept {
    if (handle != nullptr) {
      ::BCryptDestroyHash(handle);
    }
  }
};

using UniqueBCryptHash =
    std::unique_ptr<std::remove_pointer_t<BCRYPT_HASH_HANDLE>, BCryptHashDeleter>;

}  // namespace win32_raii
```

> **注意（HMENU 所有权转移）**：`AppendMenuW(parent.get(), MF_POPUP, reinterpret_cast<UINT_PTR>(sub.get()), L"Hash")` 成功后，系统接管子菜单销毁权，此时必须调用 `sub.release()`，否则父子双重 `DestroyMenu` 会出错。

## 2. `WM_SETREDRAW` 零闪烁守卫

```cpp
class ScopedRedraw {
 public:
  explicit ScopedRedraw(HWND hwnd) noexcept : hwnd_(hwnd) {
    if (hwnd_ != nullptr && ::IsWindow(hwnd_)) {
      ::SendMessageW(hwnd_, WM_SETREDRAW, FALSE, 0);
    }
  }

  ~ScopedRedraw() noexcept {
    if (hwnd_ != nullptr && ::IsWindow(hwnd_)) {
      ::SendMessageW(hwnd_, WM_SETREDRAW, TRUE, 0);
      ::RedrawWindow(hwnd_, nullptr, nullptr,
                     RDW_ERASE | RDW_FRAME | RDW_INVALIDATE | RDW_ALLCHILDREN);
    }
  }

  ScopedRedraw(const ScopedRedraw&) = delete;
  ScopedRedraw& operator=(const ScopedRedraw&) = delete;

 private:
  HWND hwnd_;
};
```

> **对比现状**：`UpdateTreeView` 在 `m_bUpdating` 早返回前就发了 `WM_SETREDRAW(FALSE)`，存在窗口永久停止重绘的隐患；使用 `ScopedRedraw` 可保证任何早返回或异常路径都恢复重绘。

## 3. TreeView 节点数据安全插入

```cpp
auto node_data = std::make_unique<JsonNodeData>(JsonNodeData{current_path});

TVINSERTSTRUCTW tvis{};
tvis.hParent = parent;
tvis.hInsertAfter = TVI_LAST;
tvis.item.mask = TVIF_TEXT | TVIF_PARAM | TVIF_CHILDREN;
tvis.item.lParam = reinterpret_cast<LPARAM>(node_data.get());
tvis.item.pszText = label.data();
tvis.item.cChildren = has_children ? 1 : 0;

if (TreeView_InsertItem(tree_view, &tvis) != nullptr) {
  // 所有权已移交 TreeView，在 TVN_DELETEITEMW 中由 delete 回收。
  node_data.release();
}
// 插入失败时 node_data 自动析构，无泄漏。
```

## 4. Per-Monitor DPI 兼容查询封装

```cpp
inline UINT QueryWindowDpi(HWND hwnd) noexcept {
  using GetDpiForWindowFn = UINT(WINAPI*)(HWND);
  static const auto get_dpi_fn = []() noexcept -> GetDpiForWindowFn {
    HMODULE user32 = ::GetModuleHandleW(L"user32.dll");
    if (user32 == nullptr) {
      return nullptr;
    }
    return reinterpret_cast<GetDpiForWindowFn>(
        ::GetProcAddress(user32, "GetDpiForWindow"));
  }();

  if (get_dpi_fn != nullptr && hwnd != nullptr) {
    const UINT dpi = get_dpi_fn(hwnd);
    if (dpi > 0) {
      return dpi;
    }
  }
  return 96;  // DEFAULT_DPI
}

inline int ScaleForDpi(int px_at_96, UINT dpi) noexcept {
  return ::MulDiv(px_at_96, static_cast<int>(dpi), 96);
}
```

## 5. `GetWindowLongPtrW` 类型安全包装

```cpp
template <typename T>
inline T* GetUserDataPtr(HWND hwnd) noexcept {
  return reinterpret_cast<T*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));
}

template <typename T>
inline void SetUserDataPtr(HWND hwnd, T* ptr) noexcept {
  ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(ptr));
}
```

## 6. `WM_COMMAND` 菜单资源表模式（消除 13 个重复变量）

```cpp
struct MenuIconBinding {
  UINT command_or_pos;
  UINT resource_id;
  bool by_position;
};

// 按需将 HBITMAP 存入 std::vector<win32_raii::UniqueHBitmap> 保持至 TrackPopupMenu 返回，
// 函数退出时自动全部释放，且对共享图标（如 Encode/Decode 共用）只加载一次。
```
