#ifndef CHROME_BROWSER_UI_ZAN_ZAN_TOP_TOOLBAR_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_TOP_TOOLBAR_POLICY_H_

#include <algorithm>
#include <cstdint>

#include "chrome/browser/ui/zan/zan_frame_theme_policy.h"
#include "chrome/browser/ui/zan/zan_sidebar_resize_policy.h"

namespace zan {

constexpr bool UseToolbarFrame(bool vertical_tabs,
                               bool toolbar_visible,
                               bool fullscreen) {
  return vertical_tabs && toolbar_visible && !fullscreen;
}

// Chromium owns the foreground, including hover, disabled and promo states.
// Keep the frame untouched whenever its contrast with the normal icon allows.
// Otherwise blend only inside the control's native highlight path. A Space can
// run from black to white, independently of the browser's light/dark setting.
inline uint32_t ToolbarIconBacking(const FrameThemeSpec& theme,
                                   uint32_t icon,
                                   double left,
                                   double top,
                                   double right,
                                   double bottom) {
  const double ink = SidebarResizeLuminance(icon);
  const bool lighten = 1.05 / (ink + 0.05) >= (ink + 0.05) / 0.05;
  const uint32_t target = lighten ? 0xFFFFFFFFu : 0xFF000000u;
  // Bound each channel across the button, not just at its centre. Custom
  // gradients interpolate monotonically on each axis. Paper's endpoints
  // bound its entire ramp and do not require rebuilding its Oklab stops.
  uint32_t limit = target;
  const auto include = [&](uint32_t color) {
    const auto worst = [lighten](uint8_t a, uint8_t b) {
      return lighten ? std::min(a, b) : std::max(a, b);
    };
    limit = PackArgb(255, worst(ArgbR(limit), ArgbR(color)),
                     worst(ArgbG(limit), ArgbG(color)),
                     worst(ArgbB(limit), ArgbB(color)));
  };
  if (theme.paper) {
    include(theme.dark ? kPaperWarmDarkArgb : kPaperWarmLightArgb);
    include(theme.dark ? kPaperCoolDarkArgb : kPaperCoolLightArgb);
    if (lighten) {
      limit = MixArgbSrgb(limit, 0xFF000000u, kPaperGrainMaxAlpha / 255.0);
    }
  } else {
    for (double x : {left, right}) {
      for (double y : {top, bottom}) {
        include(EvaluateFrameThemeGradientArgb(theme, x, y));
      }
    }
    if (theme.HasCustomGrain()) {
      limit = MixArgbSrgb(limit, target ^ 0x00FFFFFFu,
                          Clamp01(theme.grain) * kCustomGrainMaxAlpha *
                              kCustomGrainPeakAlpha / 255.0);
    }
  }

  const auto readable = [&](int alpha) {
    const double bg = SidebarResizeLuminance(
        MixArgbSrgb(limit, target, alpha / 255.0));
    return lighten ? bg + 0.05 >= 4.5 * (ink + 0.05)
                   : ink + 0.05 >= 4.5 * (bg + 0.05);
  };
  if (readable(0)) {
    return 0;
  }
  int low = 0;
  int high = 255;
  while (high - low > 1) {
    const int mid = (low + high) / 2;
    if (readable(mid)) {
      high = mid;
    } else {
      low = mid;
    }
  }
  return (static_cast<uint32_t>(high) << 24) | (target & 0x00FFFFFFu);
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_TOP_TOOLBAR_POLICY_H_
