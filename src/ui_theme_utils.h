#pragma once

#include "plugin_options.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace UiTheme {

constexpr uint32_t MakeRgb(uint8_t r, uint8_t g, uint8_t b) noexcept {
  return static_cast<uint32_t>(r) | (static_cast<uint32_t>(g) << 8) |
         (static_cast<uint32_t>(b) << 16);
}

constexpr uint8_t RgbR(uint32_t c) noexcept {
  return static_cast<uint8_t>(c & 0xFFu);
}

constexpr uint8_t RgbG(uint32_t c) noexcept {
  return static_cast<uint8_t>((c >> 8) & 0xFFu);
}

constexpr uint8_t RgbB(uint32_t c) noexcept {
  return static_cast<uint8_t>((c >> 16) & 0xFFu);
}

/// Classifies a Win32 COLORREF surface using BT.601 integer luma.
constexpr bool IsDarkRgb(uint32_t colorref) noexcept {
  const uint32_t luma = 299u * RgbR(colorref) + 587u * RgbG(colorref) +
                        114u * RgbB(colorref);
  return luma < 128000u;
}

/// Linearly blends foreground onto background (alpha in [0, 255]).
constexpr uint32_t BlendRgb(uint32_t bg, uint32_t fg, uint8_t alpha) noexcept {
  const uint32_t inv = 255u - alpha;
  const uint8_t r = static_cast<uint8_t>(
      (RgbR(bg) * inv + RgbR(fg) * alpha + 127u) / 255u);
  const uint8_t g = static_cast<uint8_t>(
      (RgbG(bg) * inv + RgbG(fg) * alpha + 127u) / 255u);
  const uint8_t b = static_cast<uint8_t>(
      (RgbB(bg) * inv + RgbB(fg) * alpha + 127u) / 255u);
  return MakeRgb(r, g, b);
}

inline double RelativeLuminance(uint32_t colorref) noexcept {
  auto channel = [](uint8_t c) noexcept -> double {
    const double s = static_cast<double>(c) / 255.0;
    return (s <= 0.04045) ? (s / 12.92) : std::pow((s + 0.055) / 1.055, 2.4);
  };
  return 0.2126 * channel(RgbR(colorref)) + 0.7152 * channel(RgbG(colorref)) +
         0.0722 * channel(RgbB(colorref));
}

/// Returns WCAG 2.1 contrast ratio multiplied by 100 (e.g., 450 == 4.50:1).
inline int ComputeContrastRatioX100(uint32_t c1, uint32_t c2) noexcept {
  const double l1 = RelativeLuminance(c1);
  const double l2 = RelativeLuminance(c2);
  const double hi = (std::max)(l1, l2);
  const double lo = (std::min)(l1, l2);
  const double ratio = (hi + 0.05) / (lo + 0.05);
  return static_cast<int>(std::llround(ratio * 100.0));
}

struct BarPalette {
  bool useCustomDark = false;
  uint32_t selFocusBack = 0;
  uint32_t selFocusText = 0;
  uint32_t selFocusBorder = 0;
  uint32_t selBlurBack = 0;
  uint32_t selBlurText = 0;
  uint32_t cueText = 0;
  uint32_t btnBack = 0;
  uint32_t btnHoverBack = 0;
  uint32_t btnPressedBack = 0;
  uint32_t btnBorder = 0;
  uint32_t btnFocusBorder = 0;
  uint32_t btnText = 0;
};

/// Resolves CustomBar colors based on actual bar background luminance so both
/// Very Dark chrome and "Light chrome + dark editor palette" stay readable.
inline BarPalette ResolveBarPalette(bool isVeryDark, uint32_t barBack,
                                    uint32_t barText,
                                    bool highContrast) noexcept {
  BarPalette p{};
  p.useCustomDark = !highContrast && (isVeryDark || IsDarkRgb(barBack));
  if (!p.useCustomDark) {
    return p;
  }

  constexpr uint32_t kWhite = MakeRgb(255, 255, 255);
  const uint32_t fg = (ComputeContrastRatioX100(barBack, barText) >= 450)
                          ? barText
                          : MakeRgb(240, 240, 240);

  p.selFocusBack = MakeRgb(38, 79, 120);
  p.selFocusText = kWhite;
  p.selFocusBorder = MakeRgb(76, 148, 214);

  p.selBlurBack = BlendRgb(barBack, kWhite, 38);
  p.selBlurText = MakeRgb(242, 242, 242);

  // Pick a readable muted cue color with at least 4.5:1 contrast.
  uint8_t cueAlpha = 165;
  p.cueText = BlendRgb(barBack, fg, cueAlpha);
  while (cueAlpha < 255 && ComputeContrastRatioX100(barBack, p.cueText) < 450) {
    cueAlpha = static_cast<uint8_t>((std::min)(255, static_cast<int>(cueAlpha) + 15));
    p.cueText = BlendRgb(barBack, fg, cueAlpha);
  }

  p.btnBack = BlendRgb(barBack, kWhite, 24);
  p.btnHoverBack = BlendRgb(barBack, kWhite, 42);
  p.btnPressedBack = BlendRgb(barBack, kWhite, 14);
  p.btnBorder = BlendRgb(barBack, kWhite, 76);
  p.btnFocusBorder = MakeRgb(76, 148, 214);
  p.btnText = fg;
  return p;
}

struct OptionsStatusColors {
  uint32_t okText = 0;
  uint32_t errorText = 0;
};

inline OptionsStatusColors ResolveOptionsStatusColors(
    bool isVeryDark, bool highContrast) noexcept {
  if (highContrast) {
    return OptionsStatusColors{};
  }
  if (isVeryDark) {
    return {MakeRgb(0x6C, 0xCB, 0x5F), MakeRgb(0xFF, 0x99, 0xA4)};
  }
  // Darker Fluent green/red for guaranteed >= 4.5:1 contrast on #F0F0F0.
  return {MakeRgb(0x0E, 0x70, 0x0E), MakeRgb(0xC4, 0x2B, 0x1C)};
}

struct ParsedErrorView {
  std::string headline;
  std::vector<std::string> detailLines;
  std::string hint;
};

namespace detail {

inline std::string TrimAscii(const std::string &s) {
  size_t begin = 0;
  while (begin < s.size() &&
         std::isspace(static_cast<unsigned char>(s[begin]))) {
    ++begin;
  }
  size_t end = s.size();
  while (end > begin && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
    --end;
  }
  return s.substr(begin, end - begin);
}

inline std::vector<std::string> WrapTextWords(const std::string &text,
                                              size_t maxLen) {
  std::vector<std::string> lines;
  if (text.empty()) {
    return lines;
  }
  size_t pos = 0;
  while (pos < text.size()) {
    while (pos < text.size() &&
           std::isspace(static_cast<unsigned char>(text[pos]))) {
      ++pos;
    }
    if (pos >= text.size()) {
      break;
    }
    if (text.size() - pos <= maxLen) {
      lines.push_back(text.substr(pos));
      break;
    }
    size_t cut = pos + maxLen;
    size_t space = text.rfind(' ', cut);
    if (space != std::string::npos && space > pos) {
      lines.push_back(text.substr(pos, space - pos));
      pos = space + 1;
    } else {
      lines.push_back(text.substr(pos, maxLen));
      pos += maxLen;
    }
  }
  return lines;
}

inline bool ExtractDigits(const std::string &s, size_t start,
                          std::string &outDigits, size_t &afterPos) {
  size_t i = start;
  while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
    ++i;
  }
  if (i == start) {
    return false;
  }
  outDigits = s.substr(start, i - start);
  afterPos = i;
  return true;
}

}  // namespace detail

/// Structures nlohmann/generic JSON parse errors into a concise root headline,
/// wrapped detail child lines (<= 64 chars), and an actionable recovery hint.
inline ParsedErrorView FormatJsonParseError(const std::string &rawError) {
  ParsedErrorView view;
  view.headline = "JSON Parse Error";
  view.hint =
      "Tip: Fix syntax in editor (or enable JSON5 in Options), then click Refresh.";

  std::string body = detail::TrimAscii(rawError);
  if (body.empty()) {
    view.detailLines.push_back("Unable to parse document as JSON.");
    return view;
  }

  // Strip verbose nlohmann exception prefix like "[json.exception.parse_error.101] "
  if (body.rfind("[json.exception.", 0) == 0) {
    const size_t closeBracket = body.find(']');
    if (closeBracket != std::string::npos) {
      body = detail::TrimAscii(body.substr(closeBracket + 1));
    }
  }

  // Extract "line X, column Y" when present.
  const std::string lineToken = "line ";
  const size_t linePos = body.find(lineToken);
  if (linePos != std::string::npos) {
    std::string lineNum;
    size_t afterLine = 0;
    if (detail::ExtractDigits(body, linePos + lineToken.size(), lineNum,
                              afterLine)) {
      const std::string colToken = "column ";
      const size_t colPos = body.find(colToken, afterLine);
      if (colPos != std::string::npos && colPos - afterLine <= 4) {
        std::string colNum;
        size_t afterCol = 0;
        if (detail::ExtractDigits(body, colPos + colToken.size(), colNum,
                                  afterCol)) {
          view.headline =
              "JSON Parse Error (line " + lineNum + ", col " + colNum + ")";
          if (afterCol < body.size() && body[afterCol] == ':') {
            std::string rest = detail::TrimAscii(body.substr(afterCol + 1));
            if (!rest.empty()) {
              body = std::move(rest);
            }
          }
        }
      }
    }
  }

  view.detailLines = detail::WrapTextWords(body, 64);
  if (view.detailLines.empty()) {
    view.detailLines.push_back("Invalid JSON syntax.");
  }
  return view;
}

/// Formats a compact single-line Base64 validation error suitable for the
/// Options Live Preview edit box without truncation.
inline std::string FormatCompactBase64Error(const Base64Validation &val,
                                            size_t alphabetLen) {
  if (val.ok) {
    return {};
  }
  if (alphabetLen != 64) {
    return "Invalid: " + std::to_string(alphabetLen) + "/64 chars (need 64)";
  }
  if (val.error.find("Duplicate character") != std::string::npos) {
    const size_t q1 = val.error.find('\'');
    const size_t q2 = (q1 != std::string::npos) ? val.error.find('\'', q1 + 1)
                                                : std::string::npos;
    if (q1 != std::string::npos && q2 != std::string::npos && q2 > q1 + 1) {
      return "Invalid: duplicate char '" + val.error.substr(q1 + 1, q2 - q1 - 1) +
             "'";
    }
    return "Invalid: duplicate char in alphabet";
  }
  if (val.error.find("conflicts with alphabet") != std::string::npos) {
    return "Invalid: pad conflicts with alphabet";
  }
  if (val.error.find("Padding char") != std::string::npos) {
    return "Invalid: pad must be ASCII (0x21-7E)";
  }
  if (val.error.find("printable non-space ASCII") != std::string::npos) {
    return "Invalid: alphabet must be ASCII";
  }
  constexpr size_t kMaxLen = 38;
  if (val.error.size() <= kMaxLen) {
    return val.error;
  }
  return val.error.substr(0, kMaxLen - 3) + "...";
}

struct DialogRect {
  int left = 0;
  int top = 0;
  int right = 0;
  int bottom = 0;
};

enum AnchorFlags : uint8_t {
  kAnchorNone = 0,
  kAnchorLeft = 1 << 0,
  kAnchorTop = 1 << 1,
  kAnchorRight = 1 << 2,
  kAnchorBottom = 1 << 3,
};

constexpr DialogRect ComputeAnchoredRect(DialogRect initRect, int deltaW,
                                         int deltaH,
                                         uint8_t flags) noexcept {
  DialogRect r = initRect;
  const bool anchorL = (flags & kAnchorLeft) != 0;
  const bool anchorR = (flags & kAnchorRight) != 0;
  const bool anchorT = (flags & kAnchorTop) != 0;
  const bool anchorB = (flags & kAnchorBottom) != 0;

  if (anchorL && anchorR) {
    r.right = (r.right + deltaW >= r.left) ? (r.right + deltaW) : r.left;
  } else if (anchorR) {
    r.left += deltaW;
    r.right += deltaW;
  }

  if (anchorT && anchorB) {
    r.bottom = (r.bottom + deltaH >= r.top) ? (r.bottom + deltaH) : r.top;
  } else if (anchorB) {
    r.top += deltaH;
    r.bottom += deltaH;
  }
  return r;
}

struct OptionsMinSize {
  int minClientW = 0;
  int minClientH = 0;
};

constexpr OptionsMinSize ComputeOptionsMinSize(
    int initClientW, int initClientH, int maxFixedRight, int minComboRight,
    int maxCardBottom, int footerBandHeight, int minGapY) noexcept {
  const int safeInitW = (initClientW > 0) ? initClientW : 1;
  const int safeInitH = (initClientH > 0) ? initClientH : 1;

  int reqW = (maxFixedRight > minComboRight) ? maxFixedRight : minComboRight;
  int minW = (reqW > 0) ? reqW : safeInitW;
  if (minW > safeInitW) minW = safeInitW;
  if (minW < 1) minW = 1;

  const int safeGap = (minGapY > 0) ? minGapY : 0;
  const int safeFooter = (footerBandHeight > 0) ? footerBandHeight : 0;
  int minH = (maxCardBottom > 0) ? (maxCardBottom + safeGap + safeFooter)
                                 : safeInitH;
  if (minH > safeInitH) minH = safeInitH;
  if (minH < 1) minH = 1;

  return {minW, minH};
}

constexpr DialogRect ComputeEditTextRect(int clientW, int clientH, int textH,
                                         int padX) noexcept {
  const int safeW = (clientW > 0) ? clientW : 0;
  const int safeH = (clientH > 0) ? clientH : 0;
  const int safePad = (padX > 0 && safeW > padX * 2) ? padX : 0;
  const int top = (safeH > textH && textH > 0) ? ((safeH - textH) / 2) : 0;
  const int desiredBottom = (textH > 0) ? (top + textH + 2) : safeH;
  const int bottom = (desiredBottom < safeH) ? desiredBottom : safeH;
  return {safePad, top, safeW - safePad, bottom};
}

struct SplitControlRects {
  DialogRect primary{};
  DialogRect aux{};
};

constexpr SplitControlRects ComputeSplitComboRects(DialogRect fullRect,
                                                   int auxWidth, int gap,
                                                   bool showAux) noexcept {
  if (!showAux) {
    return {fullRect, {}};
  }
  const int safeAuxW = (auxWidth > 0) ? auxWidth : 0;
  const int safeGap = (gap > 0) ? gap : 0;
  const int auxLeft = (fullRect.right - safeAuxW >= fullRect.left)
                          ? (fullRect.right - safeAuxW)
                          : fullRect.left;
  const int primaryRight = (auxLeft - safeGap >= fullRect.left)
                               ? (auxLeft - safeGap)
                               : fullRect.left;
  return {{fullRect.left, fullRect.top, primaryRight, fullRect.bottom},
          {auxLeft, fullRect.top, fullRect.right, fullRect.bottom}};
}

struct OptionsThemePalette {
  bool useFluent = false;
  uint32_t canvasBack = 0;
  uint32_t sidebarBack = 0;
  uint32_t sidebarSep = 0;
  uint32_t cardBack = 0;
  uint32_t cardBorder = 0;
  uint32_t navHoverBack = 0;
  uint32_t navSelectedBack = 0;
  uint32_t accent = 0;
  uint32_t accentHover = 0;
  uint32_t accentPressed = 0;
  uint32_t accentText = 0;
  uint32_t titleText = 0;
  uint32_t subtitleText = 0;
  uint32_t sectionText = 0;
  uint32_t bodyText = 0;
  uint32_t divider = 0;
  uint32_t okText = 0;
  uint32_t errorText = 0;
  uint32_t infoText = 0;
};

inline OptionsThemePalette ResolveOptionsTheme(bool isVeryDark,
                                               bool highContrast) noexcept {
  OptionsThemePalette t{};
  if (highContrast) {
    return t;
  }

  t.useFluent = true;
  if (isVeryDark) {
    t.canvasBack = MakeRgb(0x20, 0x20, 0x20);
    t.sidebarBack = MakeRgb(0x1A, 0x1A, 0x1A);
    t.sidebarSep = MakeRgb(0x32, 0x32, 0x32);
    t.cardBack = MakeRgb(0x2B, 0x2B, 0x2B);
    t.cardBorder = MakeRgb(0x3D, 0x3D, 0x3D);
    t.navHoverBack = MakeRgb(0x2A, 0x2A, 0x2A);
    t.navSelectedBack = MakeRgb(0x32, 0x32, 0x32);
    t.accent = MakeRgb(0x60, 0xCD, 0xFF);
    t.accentHover = MakeRgb(0x78, 0xD6, 0xFF);
    t.accentPressed = MakeRgb(0x4C, 0xC2, 0xFF);
    t.accentText = MakeRgb(0x11, 0x11, 0x11);
    t.titleText = MakeRgb(0xFF, 0xFF, 0xFF);
    t.subtitleText = MakeRgb(0xB8, 0xB8, 0xB8);
    t.sectionText = MakeRgb(0xF5, 0xF5, 0xF5);
    t.bodyText = MakeRgb(0xE8, 0xE8, 0xE8);
    t.divider = MakeRgb(0x38, 0x38, 0x38);
    t.okText = MakeRgb(0x6C, 0xCB, 0x5F);
    t.errorText = MakeRgb(0xFF, 0x99, 0xA4);
    t.infoText = MakeRgb(0x60, 0xCD, 0xFF);
  } else {
    t.canvasBack = MakeRgb(0xF3, 0xF3, 0xF3);
    t.sidebarBack = MakeRgb(0xEB, 0xEC, 0xEF);
    t.sidebarSep = MakeRgb(0xDD, 0xDF, 0xE3);
    t.cardBack = MakeRgb(0xFF, 0xFF, 0xFF);
    t.cardBorder = MakeRgb(0xE2, 0xE4, 0xE8);
    t.navHoverBack = MakeRgb(0xE1, 0xE3, 0xE8);
    t.navSelectedBack = MakeRgb(0xDC, 0xE6, 0xF2);
    t.accent = MakeRgb(0x00, 0x67, 0xC0);
    t.accentHover = MakeRgb(0x19, 0x75, 0xC6);
    t.accentPressed = MakeRgb(0x00, 0x5A, 0xA8);
    t.accentText = MakeRgb(0xFF, 0xFF, 0xFF);
    t.titleText = MakeRgb(0x1A, 0x1A, 0x1A);
    t.subtitleText = MakeRgb(0x5C, 0x5C, 0x5C);
    t.sectionText = MakeRgb(0x1F, 0x1F, 0x1F);
    t.bodyText = MakeRgb(0x22, 0x22, 0x22);
    t.divider = MakeRgb(0xDF, 0xE1, 0xE5);
    t.okText = MakeRgb(0x0F, 0x7B, 0x0F);
    t.errorText = MakeRgb(0xC4, 0x2B, 0x1C);
    t.infoText = MakeRgb(0x00, 0x5A, 0xA8);
  }
  return t;
}

struct TreeToolbarLayout {
  DialogRect search{};
  DialogRect btnClear{};
  DialogRect btnPrev{};
  DialogRect btnNext{};
  DialogRect status{};
  DialogRect btnRefresh{};
  bool showClear = false;
  bool showNav = false;
  bool showStatus = false;
};

inline TreeToolbarLayout ComputeTreeToolbarLayout(
    int containerW, int rowH, int margin, int gap, int refreshW, int miniW,
    int statusW, bool hasQuery, bool hasStatus) noexcept {
  TreeToolbarLayout out{};
  const int safeW = (std::max)(0, containerW);
  const int safeM = (std::max)(0, margin);
  const int safeGap = (std::max)(0, gap);
  const int top = safeM;
  const int bottom = safeM + (std::max)(0, rowH);
  const int innerLeft = safeM;
  const int innerRight = (std::max)(innerLeft, safeW - safeM);
  const int avail = innerRight - innerLeft;
  const int minSearchW = (std::max)(48, rowH * 2);

  out.showClear = hasQuery;
  out.showNav = hasQuery;
  out.showStatus = hasStatus;

  auto calcSearchWidth = [&]() noexcept -> int {
    int used = refreshW;
    if (out.showStatus) used += safeGap + statusW;
    if (out.showNav) used += safeGap + miniW + safeGap + miniW;
    if (out.showClear) used += safeGap + miniW;
    return avail - used - safeGap;
  };

  if (out.showStatus && calcSearchWidth() < minSearchW) {
    out.showStatus = false;
  }
  if (out.showNav && calcSearchWidth() < minSearchW) {
    out.showNav = false;
  }
  if (out.showClear && calcSearchWidth() < minSearchW) {
    out.showClear = false;
  }

  int rightEdge = innerRight;
  const int actualRefreshW = (std::min)(refreshW, rightEdge - innerLeft);
  out.btnRefresh = {rightEdge - actualRefreshW, top, rightEdge, bottom};
  rightEdge = out.btnRefresh.left;

  if (out.showStatus) {
    rightEdge -= safeGap;
    out.status = {rightEdge - statusW, top, rightEdge, bottom};
    rightEdge = out.status.left;
  }
  if (out.showNav) {
    rightEdge -= safeGap;
    out.btnNext = {rightEdge - miniW, top, rightEdge, bottom};
    rightEdge = out.btnNext.left - safeGap;
    out.btnPrev = {rightEdge - miniW, top, rightEdge, bottom};
    rightEdge = out.btnPrev.left;
  }
  if (out.showClear) {
    rightEdge -= safeGap;
    out.btnClear = {rightEdge - miniW, top, rightEdge, bottom};
    rightEdge = out.btnClear.left;
  }

  const int searchRight = (std::max)(innerLeft, rightEdge - safeGap);
  out.search = {innerLeft, top, searchRight, bottom};
  return out;
}

enum class TreeAutoSyncAction {
  kIgnore,
  kScheduleSync,
  kScheduleSyncAndMaybeClose,
  kMarkOutdated,
};

constexpr TreeAutoSyncAction DecideTreeEventAction(bool barOpen,
                                                   bool docClosed,
                                                   bool docSwitchedOrOpened,
                                                   bool docModified,
                                                   bool isUpdating,
                                                   bool alreadyOutdated) noexcept {
  if (!barOpen) {
    return TreeAutoSyncAction::kIgnore;
  }
  if (docClosed) {
    return TreeAutoSyncAction::kScheduleSyncAndMaybeClose;
  }
  if (docSwitchedOrOpened) {
    return TreeAutoSyncAction::kScheduleSync;
  }
  if (docModified && !isUpdating && !alreadyOutdated) {
    return TreeAutoSyncAction::kMarkOutdated;
  }
  return TreeAutoSyncAction::kIgnore;
}

constexpr TreeAutoSyncAction DecideTreeEventAction(bool barOpen,
                                                   bool docSwitchedOrOpened,
                                                   bool docModified,
                                                   bool isUpdating,
                                                   bool alreadyOutdated) noexcept {
  return DecideTreeEventAction(barOpen, false, docSwitchedOrOpened, docModified,
                               isUpdating, alreadyOutdated);
}

constexpr bool AsciiEqualsIgnoreCaseW(std::wstring_view a,
                                      std::wstring_view b) noexcept {
  if (a.size() != b.size()) {
    return false;
  }
  for (size_t i = 0; i < a.size(); ++i) {
    wchar_t ca = a[i];
    wchar_t cb = b[i];
    if (ca >= L'A' && ca <= L'Z') ca = static_cast<wchar_t>(ca + (L'a' - L'A'));
    if (cb >= L'A' && cb <= L'Z') cb = static_cast<wchar_t>(cb + (L'a' - L'A'));
    if (ca != cb) {
      return false;
    }
  }
  return true;
}

constexpr bool IsJsonFileExtension(std::wstring_view path) noexcept {
  if (path.empty()) {
    return false;
  }
  const size_t dot = path.find_last_of(L'.');
  if (dot == std::wstring_view::npos) {
    return false;
  }
  const size_t sep = path.find_last_of(L"\\/");
  if (sep != std::wstring_view::npos && sep > dot) {
    return false;
  }
  const std::wstring_view ext = path.substr(dot);
  return AsciiEqualsIgnoreCaseW(ext, L".json") ||
         AsciiEqualsIgnoreCaseW(ext, L".json5") ||
         AsciiEqualsIgnoreCaseW(ext, L".jsonl") ||
         AsciiEqualsIgnoreCaseW(ext, L".ndjson") ||
         AsciiEqualsIgnoreCaseW(ext, L".geojson") ||
         AsciiEqualsIgnoreCaseW(ext, L".jsonc");
}

constexpr bool ShouldCloseTreeAfterDocClose(bool closeIfNonJson,
                                            bool isEmptyDoc,
                                            bool parseSucceeded,
                                            bool deferredLargeDoc,
                                            bool hasJsonExt) noexcept {
  if (!closeIfNonJson) {
    return false;
  }
  if (isEmptyDoc) {
    return true;
  }
  if (deferredLargeDoc) {
    return !hasJsonExt;
  }
  return !parseSucceeded;
}

constexpr uint32_t ComputeTreeChunkCount(uint32_t childCount,
                                         uint32_t chunkThreshold,
                                         uint32_t chunkSize) noexcept {
  if (chunkSize == 0 || childCount <= chunkThreshold) {
    return 0;
  }
  return (childCount + chunkSize - 1) / chunkSize;
}

constexpr bool ShouldDeferAutoSync(bool isAutoSync, bool isLargeDoc,
                                   size_t docChars,
                                   size_t maxAutoSyncChars) noexcept {
  if (!isAutoSync) {
    return false;
  }
  return isLargeDoc || docChars > maxAutoSyncChars;
}

enum class PerDocTreeAction {
  kNone,
  kHideBar,
  kOpenAndRestore,
  kOpenAndParse,
  kRestoreInPlace,
  kParseInPlace,
};

constexpr PerDocTreeAction DecidePerDocTreeTransition(
    bool barOpen, bool targetDocBound, bool targetHasCachedArena) noexcept {
  if (!targetDocBound) {
    return barOpen ? PerDocTreeAction::kHideBar : PerDocTreeAction::kNone;
  }
  if (barOpen) {
    return targetHasCachedArena ? PerDocTreeAction::kRestoreInPlace
                                : PerDocTreeAction::kParseInPlace;
  }
  return targetHasCachedArena ? PerDocTreeAction::kOpenAndRestore
                              : PerDocTreeAction::kOpenAndParse;
}

}  // namespace UiTheme
