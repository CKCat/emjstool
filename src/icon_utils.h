#pragma once

#include <cstdint>

namespace IconUtils {

constexpr uint32_t kDefaultDpi = 96;
constexpr uint32_t kMinValidDpi = 72;
constexpr uint32_t kMaxValidDpi = 480;

/// Clamps invalid or out-of-range DPI queries to standard 96 DPI.
constexpr uint32_t NormalizeDpi(uint32_t dpi) noexcept {
  return (dpi >= kMinValidDpi && dpi <= kMaxValidDpi) ? dpi : kDefaultDpi;
}

/// Maps host DPI to the nearest native embedded .ico frame size {16, 24, 32}.
/// - 100% (<= 119 DPI) -> 16px
/// - 125%-150% (120..167 DPI) -> 24px
/// - 175%+ (>= 168 DPI) -> 32px
constexpr int SelectMenuIconSizeForDpi(uint32_t dpi) noexcept {
  const uint32_t normalized = NormalizeDpi(dpi);
  if (normalized >= 168) {
    return 32;
  }
  if (normalized >= 120) {
    return 24;
  }
  return 16;
}

/// Picks the light or dark icon resource ID matching the EmEditor host theme.
constexpr uint32_t ResolveThemeIconId(uint32_t light_id, uint32_t dark_id,
                                      bool is_very_dark) noexcept {
  return is_very_dark ? dark_id : light_id;
}

struct PopupRect {
  int left = 0;
  int top = 0;
  int right = 0;
  int bottom = 0;
};

struct PopupAnchor {
  int x = 0;
  int y = 0;
  bool use_exclude_rect = false;
};

constexpr bool PointInPopupRect(int x, int y, const PopupRect &r) noexcept {
  return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}

/// Computes the popup menu screen anchor:
/// 1. Clicked inside a toolbar button -> drop directly below the button's
///    bottom-left edge, excluding the button rect so it is never covered.
/// 2. Cursor anywhere inside the root host frame (toolbar/menubar/editor) ->
///    open at the cursor position.
/// 3. Cursor outside the root host frame (e.g. keyboard shortcut with pointer
///    elsewhere) -> fall back near the editor view top-left corner.
constexpr PopupAnchor ResolvePopupMenuAnchor(
    int cursor_x, int cursor_y, bool has_toolbar_button,
    const PopupRect &toolbar_btn_rect, bool has_root_rect,
    const PopupRect &root_rect, bool has_view_rect,
    const PopupRect &view_rect, int fallback_offset) noexcept {
  if (has_toolbar_button &&
      PointInPopupRect(cursor_x, cursor_y, toolbar_btn_rect)) {
    return {toolbar_btn_rect.left, toolbar_btn_rect.bottom, true};
  }
  if (!has_root_rect || PointInPopupRect(cursor_x, cursor_y, root_rect)) {
    return {cursor_x, cursor_y, false};
  }
  if (has_view_rect) {
    return {view_rect.left + fallback_offset, view_rect.top + fallback_offset,
            false};
  }
  return {cursor_x, cursor_y, false};
}

}  // namespace IconUtils
