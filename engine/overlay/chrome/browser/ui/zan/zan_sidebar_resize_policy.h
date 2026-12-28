#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_RESIZE_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_RESIZE_POLICY_H_

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace zan {

// Zen's #zen-sidebar-splitter: a rounded bar that fades in 200 ms after the
// pointer has rested on it. Its strip spans the window and the web card sits
// one frame inset inside it, so the bar stops about where the card's rounded
// corners begin: 2 DIP short of kPageFrameInsetDip + kZanInsetCornerRadius,
// where the arc has left the edge by only 0.2 DIP (not included here:
// zan_inset_corners depends on this target; the policy test holds the sum).
inline constexpr int kSidebarResizeBarEndInsetDip = 16;
inline constexpr int kSidebarResizeBarShowDelayMs = 200;
inline constexpr int kSidebarResizeBarFadeMs = 200;

struct SidebarResizeBar {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
  constexpr bool empty() const { return w <= 0 || h <= 0; }
};

// The bar inside a resize strip of the given size: centered inside the
// uncovered outer sub-band (`strip_w - inner_passthrough_dip`), never touching
// either side of that sub-band or painting into the inner `inner_passthrough_dip`
// overlapped with ZanShellView. When `seam_claimed` is true, the uncovered outer
// strip is 4 DIP wide beside the web card and draws a 2 DIP centered bar
// (`[1, 3)` within the outer strip), 1 DIP clear of both the scrollbar thumb
// and the web card. A strip too thin or too short draws none.
constexpr SidebarResizeBar ComputeSidebarResizeBar(
    int strip_w,
    int strip_h,
    bool seam_claimed = false,
    int inner_passthrough_dip = 0,
    bool trailing_side = false) {
  const int safe_inner =
      inner_passthrough_dip > 0 ? inner_passthrough_dip : 0;
  const int uncovered_w = strip_w > safe_inner ? (strip_w - safe_inner) : 0;
  const int min_w = seam_claimed ? 2 : 3;
  const int w = (std::min)(4, uncovered_w - 2);
  const int h = strip_h - 2 * kSidebarResizeBarEndInsetDip;
  if (w < min_w || h < 2 * w) {
    return {};
  }
  const int visual_x = trailing_side ? 0 : safe_inner;
  return {visual_x + (uncovered_w - w) / 2, kSidebarResizeBarEndInsetDip, w, h};
}

// Whether the frame gap beside the web card begins where the sidebar's own
// resize strip ends, in screen coordinates. A sidebar that floats over the
// page, or has a panel between it and the page, is not docked to the gap.
// On fractional display scales the page overlaps the sidebar by 1 DIP.
constexpr bool IsSidebarResizeGapDocked(int strip_x,
                                        int strip_right,
                                        int gap_x,
                                        int gap_right,
                                        bool is_rtl) {
  if (strip_right <= strip_x || gap_right <= gap_x) {
    return false;
  }
  const int seam = is_rtl ? strip_x - gap_right : gap_x - strip_right;
  return seam == 0 || seam == -1;
}

inline double SidebarResizeLuminance(uint32_t rgb) {
  const auto channel = [](uint32_t v) {
    const double c = static_cast<double>(v & 0xFF) / 255.0;
    return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
  };
  return 0.2126 * channel(rgb >> 16) + 0.7152 * channel(rgb >> 8) +
         0.0722 * channel(rgb);
}

inline double SidebarResizeContrast(uint32_t a_rgb, uint32_t b_rgb) {
  const double a = SidebarResizeLuminance(a_rgb);
  const double b = SidebarResizeLuminance(b_rgb);
  return (std::max(a, b) + 0.05) / (std::min(a, b) + 0.05);
}

constexpr uint32_t BlendSidebarResizeBar(uint32_t over_argb, uint32_t under_rgb) {
  const uint32_t a = over_argb >> 24;
  uint32_t out = 0xFF000000u;
  for (int shift = 0; shift <= 16; shift += 8) {
    const uint32_t o = (over_argb >> shift) & 0xFF;
    const uint32_t u = (under_rgb >> shift) & 0xFF;
    out |= ((o * a + u * (255 - a) + 127) / 255) << shift;
  }
  return out;
}

// The bar's colour over the Space's frame colour: black or white, whichever
// stands out more once blended, at one fixed strength. The frame can be any
// colour a Space picks, so the tone is chosen per colour and not per theme.
inline uint32_t SidebarResizeBarColor(uint32_t frame_rgb) {
  constexpr uint32_t kBlack = 0x73000000u;
  constexpr uint32_t kWhite = 0x73FFFFFFu;
  const double black =
      SidebarResizeContrast(BlendSidebarResizeBar(kBlack, frame_rgb), frame_rgb);
  const double white =
      SidebarResizeContrast(BlendSidebarResizeBar(kWhite, frame_rgb), frame_rgb);
  return black >= white ? kBlack : kWhite;
}

// Beside a floating card the bar lies over the page, whose colour is unknown:
// it is filled in the tone that stands out from the card and outlined in the
// other, so one of the two shows on any page.
struct SidebarResizeBarOverPage {
  uint32_t fill = 0;
  uint32_t outline = 0;
};

inline SidebarResizeBarOverPage SidebarResizeBarOverPageColors(uint32_t frame_rgb) {
  const bool dark_fill = (SidebarResizeBarColor(frame_rgb) & 0xFFFFFF) == 0;
  return dark_fill ? SidebarResizeBarOverPage{0x99000000u, 0x80FFFFFFu}
                   : SidebarResizeBarOverPage{0xB3FFFFFFu, 0x73000000u};
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_RESIZE_POLICY_H_
