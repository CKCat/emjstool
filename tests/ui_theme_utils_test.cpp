#include "ui_theme_utils.h"

#include <gtest/gtest.h>

#include <string>

namespace {

TEST(UiThemeUtilsTest, IsDarkRgbClassifiesCommonSurfaces) {
  EXPECT_TRUE(UiTheme::IsDarkRgb(UiTheme::MakeRgb(47, 46, 40)));   // #2F2E28
  EXPECT_TRUE(UiTheme::IsDarkRgb(UiTheme::MakeRgb(0, 0, 0)));      // pure black
  EXPECT_FALSE(UiTheme::IsDarkRgb(UiTheme::MakeRgb(255, 255, 255)));
  EXPECT_FALSE(UiTheme::IsDarkRgb(UiTheme::MakeRgb(240, 240, 240)));
}

TEST(UiThemeUtilsTest, ContrastRatioComputesExpectedBounds) {
  const uint32_t black = UiTheme::MakeRgb(0, 0, 0);
  const uint32_t white = UiTheme::MakeRgb(255, 255, 255);
  EXPECT_GE(UiTheme::ComputeContrastRatioX100(black, white), 2090);
  EXPECT_EQ(UiTheme::ComputeContrastRatioX100(white, white), 100);
}

TEST(UiThemeUtilsTest, LightChromeWithDarkBarUsesAccessibleCustomDarkPalette) {
  const uint32_t barBack = UiTheme::MakeRgb(47, 46, 40);
  const uint32_t barText = UiTheme::MakeRgb(224, 223, 216);

  const UiTheme::BarPalette p =
      UiTheme::ResolveBarPalette(false, barBack, barText, false);
  ASSERT_TRUE(p.useCustomDark);
  EXPECT_GE(UiTheme::ComputeContrastRatioX100(p.selFocusBack, p.selFocusText),
            450);
  EXPECT_GE(UiTheme::ComputeContrastRatioX100(p.selBlurBack, p.selBlurText),
            450);
  EXPECT_GE(UiTheme::ComputeContrastRatioX100(barBack, p.cueText), 450);
  EXPECT_GE(UiTheme::ComputeContrastRatioX100(p.btnBack, p.btnText), 450);
  EXPECT_GE(UiTheme::ComputeContrastRatioX100(p.btnHoverBack, p.btnText), 450);
  EXPECT_GE(UiTheme::ComputeContrastRatioX100(p.btnPressedBack, p.btnText),
            450);
}

TEST(UiThemeUtilsTest, VeryDarkPureBlackBarUsesAccessiblePalette) {
  const uint32_t barBack = UiTheme::MakeRgb(0, 0, 0);
  const uint32_t barText = UiTheme::MakeRgb(240, 240, 240);

  const UiTheme::BarPalette p =
      UiTheme::ResolveBarPalette(true, barBack, barText, false);
  ASSERT_TRUE(p.useCustomDark);
  EXPECT_GE(UiTheme::ComputeContrastRatioX100(p.selFocusBack, p.selFocusText),
            450);
  EXPECT_GE(UiTheme::ComputeContrastRatioX100(p.selBlurBack, p.selBlurText),
            450);
  EXPECT_GE(UiTheme::ComputeContrastRatioX100(barBack, p.cueText), 450);
  EXPECT_GE(UiTheme::ComputeContrastRatioX100(p.btnBack, p.btnText), 450);
}

TEST(UiThemeUtilsTest, LightBarAndHighContrastDisableCustomDark) {
  const UiTheme::BarPalette lightP = UiTheme::ResolveBarPalette(
      false, UiTheme::MakeRgb(255, 255, 255), UiTheme::MakeRgb(0, 0, 0), false);
  EXPECT_FALSE(lightP.useCustomDark);

  const UiTheme::BarPalette hcP = UiTheme::ResolveBarPalette(
      true, UiTheme::MakeRgb(0, 0, 0), UiTheme::MakeRgb(255, 255, 255), true);
  EXPECT_FALSE(hcP.useCustomDark);
}

TEST(UiThemeUtilsTest, OptionsStatusColorsMeetContrastOnLightAndDark) {
  const UiTheme::OptionsStatusColors lightC =
      UiTheme::ResolveOptionsStatusColors(false, false);
  const uint32_t lightBg = UiTheme::MakeRgb(240, 240, 240);
  EXPECT_GE(UiTheme::ComputeContrastRatioX100(lightBg, lightC.okText), 450);
  EXPECT_GE(UiTheme::ComputeContrastRatioX100(lightBg, lightC.errorText), 450);

  const UiTheme::OptionsStatusColors darkC =
      UiTheme::ResolveOptionsStatusColors(true, false);
  const uint32_t darkBg = UiTheme::MakeRgb(32, 32, 32);
  EXPECT_GE(UiTheme::ComputeContrastRatioX100(darkBg, darkC.okText), 450);
  EXPECT_GE(UiTheme::ComputeContrastRatioX100(darkBg, darkC.errorText), 450);
}

TEST(UiThemeUtilsTest, FormatJsonParseErrorStructuresAndWrapsLines) {
  const std::string raw =
      "[json.exception.parse_error.101] parse error at line 3, column 13: "
      "syntax error while parsing value - unexpected '\"'; expected ']'";
  const UiTheme::ParsedErrorView view = UiTheme::FormatJsonParseError(raw);
  EXPECT_EQ(view.headline, "JSON Parse Error (line 3, col 13)");
  ASSERT_FALSE(view.detailLines.empty());
  for (const std::string &line : view.detailLines) {
    EXPECT_FALSE(line.empty());
    EXPECT_LE(line.size(), 64u);
  }
  EXPECT_NE(view.hint.find("Refresh"), std::string::npos);
  EXPECT_NE(view.hint.find("JSON5"), std::string::npos);
}

TEST(UiThemeUtilsTest, FormatJsonParseErrorHandlesGenericException) {
  const UiTheme::ParsedErrorView view =
      UiTheme::FormatJsonParseError("unexpected end of input");
  EXPECT_EQ(view.headline, "JSON Parse Error");
  ASSERT_FALSE(view.detailLines.empty());
  EXPECT_EQ(view.detailLines[0], "unexpected end of input");
  EXPECT_FALSE(view.hint.empty());
}

TEST(UiThemeUtilsTest, FormatCompactBase64ErrorStaysConcise) {
  const Base64Validation lenErr = ValidateBase64Config("ABC", true, '=');
  ASSERT_FALSE(lenErr.ok);
  const std::string sLen = UiTheme::FormatCompactBase64Error(lenErr, 3);
  EXPECT_EQ(sLen, "Invalid: 3/64 chars (need 64)");
  EXPECT_LE(sLen.size(), 36u);

  const std::string dupAlpha =
      "AACDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  const Base64Validation dupErr = ValidateBase64Config(dupAlpha, true, '=');
  const std::string sDup = UiTheme::FormatCompactBase64Error(dupErr, 64);
  EXPECT_FALSE(sDup.empty());
  EXPECT_LE(sDup.size(), 40u);

  const Base64Validation padErr =
      ValidateBase64Config(kBase64StdAlphabet, true, 'A');
  const std::string sPad = UiTheme::FormatCompactBase64Error(padErr, 64);
  EXPECT_FALSE(sPad.empty());
  EXPECT_LE(sPad.size(), 40u);

  const std::string badAscii =
      std::string(" ") + std::string(kBase64StdAlphabet).substr(1);
  const Base64Validation ascErr = ValidateBase64Config(badAscii, true, '=');
  const std::string sAsc = UiTheme::FormatCompactBase64Error(ascErr, 64);
  EXPECT_FALSE(sAsc.empty());
  EXPECT_LE(sAsc.size(), 40u);
}

TEST(UiThemeUtilsTest, ComputeAnchoredRectHandlesAllAnchorCombinations) {
  // 1. Left + Top + Bottom (nav listbox)
  const UiTheme::DialogRect nav = UiTheme::ComputeAnchoredRect(
      {10, 10, 150, 300}, 200, 120,
      UiTheme::kAnchorLeft | UiTheme::kAnchorTop | UiTheme::kAnchorBottom);
  EXPECT_EQ(nav.left, 10);
  EXPECT_EQ(nav.top, 10);
  EXPECT_EQ(nav.right, 150);
  EXPECT_EQ(nav.bottom, 420);

  // 2. Left + Top + Right (groupbox / edit / combo)
  const UiTheme::DialogRect box = UiTheme::ComputeAnchoredRect(
      {160, 10, 560, 110}, 200, 120,
      UiTheme::kAnchorLeft | UiTheme::kAnchorTop | UiTheme::kAnchorRight);
  EXPECT_EQ(box.left, 160);
  EXPECT_EQ(box.top, 10);
  EXPECT_EQ(box.right, 760);
  EXPECT_EQ(box.bottom, 110);

  // 3. Top + Right (right-aligned status label)
  const UiTheme::DialogRect status = UiTheme::ComputeAnchoredRect(
      {400, 60, 540, 80}, 200, 120,
      UiTheme::kAnchorTop | UiTheme::kAnchorRight);
  EXPECT_EQ(status.left, 600);
  EXPECT_EQ(status.top, 60);
  EXPECT_EQ(status.right, 740);
  EXPECT_EQ(status.bottom, 80);

  // 4. Left + Bottom (Reset Defaults)
  const UiTheme::DialogRect reset = UiTheme::ComputeAnchoredRect(
      {10, 320, 120, 350}, 200, 120,
      UiTheme::kAnchorLeft | UiTheme::kAnchorBottom);
  EXPECT_EQ(reset.left, 10);
  EXPECT_EQ(reset.top, 440);
  EXPECT_EQ(reset.right, 120);
  EXPECT_EQ(reset.bottom, 470);

  // 5. Right + Bottom (OK / Cancel)
  const UiTheme::DialogRect ok = UiTheme::ComputeAnchoredRect(
      {460, 320, 540, 350}, 200, 120,
      UiTheme::kAnchorRight | UiTheme::kAnchorBottom);
  EXPECT_EQ(ok.left, 660);
  EXPECT_EQ(ok.top, 440);
  EXPECT_EQ(ok.right, 740);
  EXPECT_EQ(ok.bottom, 470);

  // 6. Left + Right + Bottom (divider / inline error bar)
  const UiTheme::DialogRect divider = UiTheme::ComputeAnchoredRect(
      {10, 305, 560, 307}, 200, 120,
      UiTheme::kAnchorLeft | UiTheme::kAnchorRight | UiTheme::kAnchorBottom);
  EXPECT_EQ(divider.left, 10);
  EXPECT_EQ(divider.top, 425);
  EXPECT_EQ(divider.right, 760);
  EXPECT_EQ(divider.bottom, 427);

  // 7. Negative delta clamping (never invert width/height)
  const UiTheme::DialogRect clamped = UiTheme::ComputeAnchoredRect(
      {10, 20, 60, 50}, -200, -100,
      UiTheme::kAnchorLeft | UiTheme::kAnchorTop | UiTheme::kAnchorRight |
          UiTheme::kAnchorBottom);
  EXPECT_EQ(clamped.left, 10);
  EXPECT_EQ(clamped.top, 20);
  EXPECT_EQ(clamped.right, 10);
  EXPECT_EQ(clamped.bottom, 20);
}

TEST(UiThemeUtilsTest, ComputeEditTextRectCentersVerticallyAndPadsHorizontally) {
  // Normal single-line box with horizontal padding
  const UiTheme::DialogRect normal =
      UiTheme::ComputeEditTextRect(400, 30, 18, 6);
  EXPECT_EQ(normal.left, 6);
  EXPECT_EQ(normal.right, 394);
  EXPECT_EQ(normal.top, 6);
  EXPECT_EQ(normal.bottom, 26);

  // Centered narrow box (padX = 0, e.g. Padding char '=')
  const UiTheme::DialogRect padBox = UiTheme::ComputeEditTextRect(28, 28, 18, 0);
  EXPECT_EQ(padBox.left, 0);
  EXPECT_EQ(padBox.right, 28);
  EXPECT_EQ(padBox.top, 5);
  EXPECT_EQ(padBox.bottom, 25);

  // Degenerate small box clamps safely without inverting
  const UiTheme::DialogRect tiny = UiTheme::ComputeEditTextRect(8, 14, 20, 6);
  EXPECT_EQ(tiny.left, 0);
  EXPECT_EQ(tiny.right, 8);
  EXPECT_EQ(tiny.top, 0);
  EXPECT_EQ(tiny.bottom, 14);
}

TEST(UiThemeUtilsTest, ComputeSplitComboRectsAlignsRightEdgeFlush) {
  const UiTheme::DialogRect full{194, 75, 396, 95};

  // Collapsed (Standard / None / Dot): primary occupies full width
  const UiTheme::SplitControlRects hidden =
      UiTheme::ComputeSplitComboRects(full, 33, 6, false);
  EXPECT_EQ(hidden.primary.left, 194);
  EXPECT_EQ(hidden.primary.top, 75);
  EXPECT_EQ(hidden.primary.right, 396);
  EXPECT_EQ(hidden.primary.bottom, 95);

  // Expanded (Custom): aux sits right-flush, primary stops before gap
  const UiTheme::SplitControlRects shown =
      UiTheme::ComputeSplitComboRects(full, 33, 6, true);
  EXPECT_EQ(shown.aux.right, 396);
  EXPECT_EQ(shown.aux.left, 363);
  EXPECT_EQ(shown.aux.top, 75);
  EXPECT_EQ(shown.aux.bottom, 95);
  EXPECT_EQ(shown.primary.left, 194);
  EXPECT_EQ(shown.primary.right, 357);
  EXPECT_EQ(shown.primary.top, 75);
  EXPECT_EQ(shown.primary.bottom, 95);

  // Narrow clamping: never invert primary width
  const UiTheme::DialogRect narrow{100, 10, 120, 30};
  const UiTheme::SplitControlRects clamped =
      UiTheme::ComputeSplitComboRects(narrow, 40, 6, true);
  EXPECT_GE(clamped.primary.right, clamped.primary.left);
  EXPECT_GE(clamped.aux.left, clamped.primary.left);
  EXPECT_EQ(clamped.aux.right, 120);
}

TEST(UiThemeUtilsTest, OptionsThemePaletteMeetsContrastInLightAndDark) {
  auto verifyTheme = [](const UiTheme::OptionsThemePalette &t) {
    ASSERT_TRUE(t.useFluent);
    EXPECT_GE(UiTheme::ComputeContrastRatioX100(t.canvasBack, t.titleText), 450);
    EXPECT_GE(UiTheme::ComputeContrastRatioX100(t.canvasBack, t.subtitleText),
              450);
    EXPECT_GE(UiTheme::ComputeContrastRatioX100(t.cardBack, t.sectionText), 450);
    EXPECT_GE(UiTheme::ComputeContrastRatioX100(t.cardBack, t.bodyText), 450);
    EXPECT_GE(UiTheme::ComputeContrastRatioX100(t.navSelectedBack, t.bodyText),
              450);
    EXPECT_GE(UiTheme::ComputeContrastRatioX100(t.accent, t.accentText), 450);
    EXPECT_GE(UiTheme::ComputeContrastRatioX100(t.cardBack, t.okText), 450);
    EXPECT_GE(UiTheme::ComputeContrastRatioX100(t.cardBack, t.errorText), 450);
    EXPECT_GE(UiTheme::ComputeContrastRatioX100(t.canvasBack, t.infoText), 450);
  };

  verifyTheme(UiTheme::ResolveOptionsTheme(false, false));
  verifyTheme(UiTheme::ResolveOptionsTheme(true, false));

  const UiTheme::OptionsThemePalette hc =
      UiTheme::ResolveOptionsTheme(true, true);
  EXPECT_FALSE(hc.useFluent);
}

TEST(UiThemeUtilsTest, ComputeTreeToolbarLayoutHandlesIdleActiveAndNarrow) {
  // 1. Idle (no query, no status)
  const UiTheme::TreeToolbarLayout idle =
      UiTheme::ComputeTreeToolbarLayout(360, 24, 4, 3, 64, 24, 56, false, false);
  EXPECT_FALSE(idle.showClear);
  EXPECT_FALSE(idle.showNav);
  EXPECT_FALSE(idle.showStatus);
  EXPECT_EQ(idle.search.left, 4);
  EXPECT_EQ(idle.btnRefresh.right, 356);
  EXPECT_EQ(idle.search.right + 3, idle.btnRefresh.left);
  EXPECT_EQ(idle.search.top, 4);
  EXPECT_EQ(idle.search.bottom, 28);

  // 2. Active wide (all controls visible, strictly non-overlapping)
  const UiTheme::TreeToolbarLayout active =
      UiTheme::ComputeTreeToolbarLayout(480, 24, 4, 3, 64, 24, 56, true, true);
  EXPECT_TRUE(active.showClear);
  EXPECT_TRUE(active.showNav);
  EXPECT_TRUE(active.showStatus);
  EXPECT_GT(active.search.right, active.search.left);
  EXPECT_LE(active.search.right, active.btnClear.left);
  EXPECT_LE(active.btnClear.right, active.btnPrev.left);
  EXPECT_LE(active.btnPrev.right, active.btnNext.left);
  EXPECT_LE(active.btnNext.right, active.status.left);
  EXPECT_LE(active.status.right, active.btnRefresh.left);
  EXPECT_EQ(active.btnRefresh.right, 476);

  // 3. Narrow (gracefully drops status and nav buttons before collapsing search)
  const UiTheme::TreeToolbarLayout narrow =
      UiTheme::ComputeTreeToolbarLayout(140, 24, 4, 3, 64, 24, 56, true, true);
  EXPECT_FALSE(narrow.showStatus);
  EXPECT_FALSE(narrow.showNav);
  EXPECT_GE(narrow.search.right, narrow.search.left);
  EXPECT_EQ(narrow.btnRefresh.right, 136);
}

TEST(UiThemeUtilsTest, OptionsMinSizeAllowsControlledShrink) {
  // Normal shrink: strictly smaller than initial client size
  const UiTheme::OptionsMinSize normal =
      UiTheme::ComputeOptionsMinSize(1110, 860, 880, 850, 640, 130, 6);
  EXPECT_EQ(normal.minClientW, 880);
  EXPECT_EQ(normal.minClientH, 776);
  EXPECT_LT(normal.minClientW, 1110);
  EXPECT_LT(normal.minClientH, 860);

  // Clamping: required min exceeding initial size clamps to initial size
  const UiTheme::OptionsMinSize clamped =
      UiTheme::ComputeOptionsMinSize(1110, 860, 1300, 900, 900, 130, 6);
  EXPECT_EQ(clamped.minClientW, 1110);
  EXPECT_EQ(clamped.minClientH, 860);

  // Fallback: non-positive inputs fall back to initial size
  const UiTheme::OptionsMinSize fallback =
      UiTheme::ComputeOptionsMinSize(1110, 860, 0, 0, 0, 130, 6);
  EXPECT_EQ(fallback.minClientW, 1110);
  EXPECT_EQ(fallback.minClientH, 860);

  // Negative delta anchor behavior (deltaW = -180, deltaH = -70)
  const UiTheme::DialogRect ltr = UiTheme::ComputeAnchoredRect(
      {290, 60, 1070, 200}, -180, -70,
      UiTheme::kAnchorLeft | UiTheme::kAnchorTop | UiTheme::kAnchorRight);
  EXPECT_EQ(ltr.left, 290);
  EXPECT_EQ(ltr.right, 890);
  EXPECT_EQ(ltr.top, 60);
  EXPECT_EQ(ltr.bottom, 200);

  const UiTheme::DialogRect tr = UiTheme::ComputeAnchoredRect(
      {780, 160, 1030, 185}, -180, -70,
      UiTheme::kAnchorTop | UiTheme::kAnchorRight);
  EXPECT_EQ(tr.left, 600);
  EXPECT_EQ(tr.right, 850);
  EXPECT_EQ(tr.top, 160);
  EXPECT_EQ(tr.bottom, 185);

  const UiTheme::DialogRect ltb = UiTheme::ComputeAnchoredRect(
      {15, 25, 250, 720}, -180, -70,
      UiTheme::kAnchorLeft | UiTheme::kAnchorTop | UiTheme::kAnchorBottom);
  EXPECT_EQ(ltb.left, 15);
  EXPECT_EQ(ltb.right, 250);
  EXPECT_EQ(ltb.top, 25);
  EXPECT_EQ(ltb.bottom, 650);

  const UiTheme::DialogRect lrb = UiTheme::ComputeAnchoredRect(
      {0, 760, 1110, 762}, -180, -70,
      UiTheme::kAnchorLeft | UiTheme::kAnchorRight | UiTheme::kAnchorBottom);
  EXPECT_EQ(lrb.left, 0);
  EXPECT_EQ(lrb.right, 930);
  EXPECT_EQ(lrb.top, 690);
  EXPECT_EQ(lrb.bottom, 692);

  const UiTheme::DialogRect lb = UiTheme::ComputeAnchoredRect(
      {30, 785, 225, 822}, -180, -70,
      UiTheme::kAnchorLeft | UiTheme::kAnchorBottom);
  EXPECT_EQ(lb.left, 30);
  EXPECT_EQ(lb.right, 225);
  EXPECT_EQ(lb.top, 715);
  EXPECT_EQ(lb.bottom, 752);

  const UiTheme::DialogRect rb = UiTheme::ComputeAnchoredRect(
      {800, 785, 925, 822}, -180, -70,
      UiTheme::kAnchorRight | UiTheme::kAnchorBottom);
  EXPECT_EQ(rb.left, 620);
  EXPECT_EQ(rb.right, 745);
  EXPECT_EQ(rb.top, 715);
  EXPECT_EQ(rb.bottom, 752);
}

TEST(TreeAutoSyncPolicyTest, IgnoresAllEventsWhenBarClosed) {
  EXPECT_EQ(UiTheme::DecideTreeEventAction(false, true, true, false, false),
            UiTheme::TreeAutoSyncAction::kIgnore);
  EXPECT_EQ(UiTheme::DecideTreeEventAction(false, true, false, false, true),
            UiTheme::TreeAutoSyncAction::kIgnore);
  EXPECT_EQ(UiTheme::DecideTreeEventAction(false, false, true, false, false),
            UiTheme::TreeAutoSyncAction::kIgnore);
}

TEST(TreeAutoSyncPolicyTest, SchedulesSyncOnDocSwitchOrOpen) {
  EXPECT_EQ(UiTheme::DecideTreeEventAction(true, true, false, false, false),
            UiTheme::TreeAutoSyncAction::kScheduleSync);
  EXPECT_EQ(UiTheme::DecideTreeEventAction(true, true, false, false, true),
            UiTheme::TreeAutoSyncAction::kScheduleSync);
  EXPECT_EQ(UiTheme::DecideTreeEventAction(true, true, true, false, false),
            UiTheme::TreeAutoSyncAction::kScheduleSync);
  EXPECT_EQ(UiTheme::DecideTreeEventAction(true, true, true, true, true),
            UiTheme::TreeAutoSyncAction::kScheduleSync);
}

TEST(TreeAutoSyncPolicyTest, MarksOutdatedOnlyOnActiveDocModify) {
  EXPECT_EQ(UiTheme::DecideTreeEventAction(true, false, true, false, false),
            UiTheme::TreeAutoSyncAction::kMarkOutdated);
  EXPECT_EQ(UiTheme::DecideTreeEventAction(true, false, true, true, false),
            UiTheme::TreeAutoSyncAction::kIgnore);
  EXPECT_EQ(UiTheme::DecideTreeEventAction(true, false, true, false, true),
            UiTheme::TreeAutoSyncAction::kIgnore);
  EXPECT_EQ(UiTheme::DecideTreeEventAction(true, false, false, false, false),
            UiTheme::TreeAutoSyncAction::kIgnore);
}

TEST(TreeAutoSyncPolicyTest, DefersAutoSyncOnlyForLargeOrOversizedDocs) {
  constexpr size_t kMax = 4u * 1024u * 1024u;
  EXPECT_FALSE(UiTheme::ShouldDeferAutoSync(false, true, kMax + 100, kMax));
  EXPECT_FALSE(UiTheme::ShouldDeferAutoSync(false, false, kMax + 1, kMax));
  EXPECT_TRUE(UiTheme::ShouldDeferAutoSync(true, true, 0, kMax));
  EXPECT_TRUE(UiTheme::ShouldDeferAutoSync(true, false, kMax + 1, kMax));
  EXPECT_FALSE(UiTheme::ShouldDeferAutoSync(true, false, kMax, kMax));
  EXPECT_FALSE(UiTheme::ShouldDeferAutoSync(true, false, 1024, kMax));
}

TEST(TreeAutoSyncPolicyTest, DocCloseSchedulesMaybeClose) {
  EXPECT_EQ(UiTheme::DecideTreeEventAction(false, true, false, false, false, false),
            UiTheme::TreeAutoSyncAction::kIgnore);
  EXPECT_EQ(UiTheme::DecideTreeEventAction(true, true, false, false, false, false),
            UiTheme::TreeAutoSyncAction::kScheduleSyncAndMaybeClose);
  EXPECT_EQ(UiTheme::DecideTreeEventAction(true, true, true, true, true, true),
            UiTheme::TreeAutoSyncAction::kScheduleSyncAndMaybeClose);
  EXPECT_EQ(UiTheme::DecideTreeEventAction(true, false, true, false, false, false),
            UiTheme::TreeAutoSyncAction::kScheduleSync);
}

TEST(TreeAutoSyncPolicyTest, IsJsonFileExtensionRecognizesCommonJsonExtensions) {
  EXPECT_TRUE(UiTheme::IsJsonFileExtension(L"C:\\data\\a.json"));
  EXPECT_TRUE(UiTheme::IsJsonFileExtension(L"C:\\data\\A.JSON"));
  EXPECT_TRUE(UiTheme::IsJsonFileExtension(L"a.json5"));
  EXPECT_TRUE(UiTheme::IsJsonFileExtension(L"a.jsonl"));
  EXPECT_TRUE(UiTheme::IsJsonFileExtension(L"a.ndjson"));
  EXPECT_TRUE(UiTheme::IsJsonFileExtension(L"a.geojson"));
  EXPECT_TRUE(UiTheme::IsJsonFileExtension(L"a.jsonc"));
  EXPECT_FALSE(UiTheme::IsJsonFileExtension(L""));
  EXPECT_FALSE(UiTheme::IsJsonFileExtension(L"noext"));
  EXPECT_FALSE(UiTheme::IsJsonFileExtension(L"a.txt"));
  EXPECT_FALSE(UiTheme::IsJsonFileExtension(L"a.json.bak"));
  EXPECT_FALSE(UiTheme::IsJsonFileExtension(L"dir.json\\readme"));
}

TEST(TreeAutoSyncPolicyTest, ShouldCloseTreeAfterDocCloseMatchesSmartPolicy) {
  // Not triggered by doc close -> never auto-close
  EXPECT_FALSE(UiTheme::ShouldCloseTreeAfterDocClose(false, true, false, false, false));
  EXPECT_FALSE(UiTheme::ShouldCloseTreeAfterDocClose(false, false, false, false, false));
  // Triggered by doc close: empty or invalid non-JSON -> close
  EXPECT_TRUE(UiTheme::ShouldCloseTreeAfterDocClose(true, true, false, false, false));
  EXPECT_TRUE(UiTheme::ShouldCloseTreeAfterDocClose(true, false, false, false, false));
  EXPECT_TRUE(UiTheme::ShouldCloseTreeAfterDocClose(true, false, false, false, true));
  // Triggered by doc close: valid JSON -> keep open
  EXPECT_FALSE(UiTheme::ShouldCloseTreeAfterDocClose(true, false, true, false, false));
  // Triggered by doc close: deferred large doc -> keep only if .json* ext
  EXPECT_TRUE(UiTheme::ShouldCloseTreeAfterDocClose(true, false, false, true, false));
  EXPECT_FALSE(UiTheme::ShouldCloseTreeAfterDocClose(true, false, false, true, true));
}

TEST(TreeAutoSyncPolicyTest, ComputeTreeChunkCountHandlesBoundaries) {
  EXPECT_EQ(UiTheme::ComputeTreeChunkCount(0, 1000, 500), 0u);
  EXPECT_EQ(UiTheme::ComputeTreeChunkCount(1000, 1000, 500), 0u);
  EXPECT_EQ(UiTheme::ComputeTreeChunkCount(1001, 1000, 500), 3u);
  EXPECT_EQ(UiTheme::ComputeTreeChunkCount(10000, 1000, 500), 20u);
  EXPECT_EQ(UiTheme::ComputeTreeChunkCount(10000, 1000, 0), 0u);
}

TEST(TreeAutoSyncPolicyTest, PerDocTreeTransitionCoversAllStates) {
  EXPECT_EQ(UiTheme::DecidePerDocTreeTransition(true, false, false),
            UiTheme::PerDocTreeAction::kHideBar);
  EXPECT_EQ(UiTheme::DecidePerDocTreeTransition(true, false, true),
            UiTheme::PerDocTreeAction::kHideBar);
  EXPECT_EQ(UiTheme::DecidePerDocTreeTransition(false, false, false),
            UiTheme::PerDocTreeAction::kNone);
  EXPECT_EQ(UiTheme::DecidePerDocTreeTransition(false, true, true),
            UiTheme::PerDocTreeAction::kOpenAndRestore);
  EXPECT_EQ(UiTheme::DecidePerDocTreeTransition(false, true, false),
            UiTheme::PerDocTreeAction::kOpenAndParse);
  EXPECT_EQ(UiTheme::DecidePerDocTreeTransition(true, true, true),
            UiTheme::PerDocTreeAction::kRestoreInPlace);
  EXPECT_EQ(UiTheme::DecidePerDocTreeTransition(true, true, false),
            UiTheme::PerDocTreeAction::kParseInPlace);
}

}  // namespace
