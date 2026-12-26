#include "icon_utils.h"

#include <gtest/gtest.h>

TEST(IconMetricsTest, NormalizesDpiWithinSupportedBounds) {
  EXPECT_EQ(IconUtils::NormalizeDpi(96), 96u);
  EXPECT_EQ(IconUtils::NormalizeDpi(120), 120u);
  EXPECT_EQ(IconUtils::NormalizeDpi(144), 144u);
  EXPECT_EQ(IconUtils::NormalizeDpi(192), 192u);
  EXPECT_EQ(IconUtils::NormalizeDpi(72), 72u);
  EXPECT_EQ(IconUtils::NormalizeDpi(480), 480u);
}

TEST(IconMetricsTest, FallsBackToDefaultDpiWhenOutOfRange) {
  EXPECT_EQ(IconUtils::NormalizeDpi(0), 96u);
  EXPECT_EQ(IconUtils::NormalizeDpi(48), 96u);
  EXPECT_EQ(IconUtils::NormalizeDpi(71), 96u);
  EXPECT_EQ(IconUtils::NormalizeDpi(481), 96u);
  EXPECT_EQ(IconUtils::NormalizeDpi(9999), 96u);
}

TEST(IconMetricsTest, SelectsExactNativeMenuIconBucketForDpi) {
  // 100% DPI -> 16px frame
  EXPECT_EQ(IconUtils::SelectMenuIconSizeForDpi(96), 16);
  EXPECT_EQ(IconUtils::SelectMenuIconSizeForDpi(119), 16);
  // 125% - 150% DPI -> 24px frame (matches 144 DPI / 150% test machine)
  EXPECT_EQ(IconUtils::SelectMenuIconSizeForDpi(120), 24);
  EXPECT_EQ(IconUtils::SelectMenuIconSizeForDpi(144), 24);
  EXPECT_EQ(IconUtils::SelectMenuIconSizeForDpi(167), 24);
  // 175%+ DPI -> 32px frame
  EXPECT_EQ(IconUtils::SelectMenuIconSizeForDpi(168), 32);
  EXPECT_EQ(IconUtils::SelectMenuIconSizeForDpi(192), 32);
  EXPECT_EQ(IconUtils::SelectMenuIconSizeForDpi(288), 32);
  EXPECT_EQ(IconUtils::SelectMenuIconSizeForDpi(480), 32);
}

TEST(IconMetricsTest, SelectsSmallIconWhenDpiIsInvalidOrTiny) {
  EXPECT_EQ(IconUtils::SelectMenuIconSizeForDpi(0), 16);
  EXPECT_EQ(IconUtils::SelectMenuIconSizeForDpi(48), 16);
  EXPECT_EQ(IconUtils::SelectMenuIconSizeForDpi(9999), 16);
}

TEST(IconMetricsTest, ResolvesThemeSpecificIconId) {
  constexpr uint32_t kLightId = 500;
  constexpr uint32_t kDarkId = 600;
  EXPECT_EQ(IconUtils::ResolveThemeIconId(kLightId, kDarkId, false), kLightId);
  EXPECT_EQ(IconUtils::ResolveThemeIconId(kLightId, kDarkId, true), kDarkId);
}

TEST(PopupMenuAnchorTest, AnchorsBelowToolbarButtonWhenClicked) {
  const IconUtils::PopupRect btn{1449, 69, 1480, 99};
  const IconUtils::PopupRect root{0, 0, 2560, 1550};
  const IconUtils::PopupRect view{4, 201, 2556, 1500};

  const auto anchor = IconUtils::ResolvePopupMenuAnchor(
      1464, 84, true, btn, true, root, true, view, 36);
  EXPECT_EQ(anchor.x, 1449);
  EXPECT_EQ(anchor.y, 99);
  EXPECT_TRUE(anchor.use_exclude_rect);
}

TEST(PopupMenuAnchorTest, KeepsCursorInsideRootOutsideView) {
  const IconUtils::PopupRect empty{};
  const IconUtils::PopupRect root{0, 0, 2560, 1550};
  const IconUtils::PopupRect view{4, 201, 2556, 1500};

  // Cursor in toolbar/menubar area (inside root, outside editor view)
  const auto anchor = IconUtils::ResolvePopupMenuAnchor(
      1464, 84, false, empty, true, root, true, view, 36);
  EXPECT_EQ(anchor.x, 1464);
  EXPECT_EQ(anchor.y, 84);
  EXPECT_FALSE(anchor.use_exclude_rect);
}

TEST(PopupMenuAnchorTest, KeepsCursorInsideEditorView) {
  const IconUtils::PopupRect empty{};
  const IconUtils::PopupRect root{0, 0, 2560, 1550};
  const IconUtils::PopupRect view{4, 201, 2556, 1500};

  const auto anchor = IconUtils::ResolvePopupMenuAnchor(
      520, 480, false, empty, true, root, true, view, 36);
  EXPECT_EQ(anchor.x, 520);
  EXPECT_EQ(anchor.y, 480);
  EXPECT_FALSE(anchor.use_exclude_rect);
}

TEST(PopupMenuAnchorTest, FallsBackToViewTopLeftWhenCursorOutsideRoot) {
  const IconUtils::PopupRect empty{};
  const IconUtils::PopupRect root{0, 0, 2560, 1550};
  const IconUtils::PopupRect view{4, 201, 2556, 1500};

  const auto anchor = IconUtils::ResolvePopupMenuAnchor(
      3000, 400, false, empty, true, root, true, view, 36);
  EXPECT_EQ(anchor.x, 40);
  EXPECT_EQ(anchor.y, 237);
  EXPECT_FALSE(anchor.use_exclude_rect);
}
