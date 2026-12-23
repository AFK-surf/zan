#ifndef CHROME_BROWSER_UI_ZAN_ZAN_FRAME_SPACING_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_FRAME_SPACING_H_

namespace zan {

inline constexpr int kPageFrameInsetDip = 8;
inline constexpr int kTopToolbarHeight = 40;
inline constexpr int kFlyoutWindowInsetDip = kPageFrameInsetDip / 2;

// Zen compact mode's borderless browser window uses a 10 DIP float.
inline constexpr int kBorderlessFlyoutInsetDip = 10 / 2;

// Minimum uncollapsed sidebar width (DIP) for Zan's 1-column traffic-lights-only
// narrow layout, and the drag threshold below which resizing snaps to collapsed.
inline constexpr int kZanSidebarUncollapsedMinWidthDip = 80;
inline constexpr int kZanSidebarCollapseSnapWidthDip = 56;

constexpr int FlyoutWindowInset(bool browser_fullscreen, bool content_fullscreen) {
  return content_fullscreen ? 0 :
      (browser_fullscreen ? kBorderlessFlyoutInsetDip : kFlyoutWindowInsetDip);
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_FRAME_SPACING_H_
