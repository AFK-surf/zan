#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_MODE_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_MODE_POLICY_H_

#include <algorithm>
#include <string_view>

namespace zan {

// The sidebar's style, kept per Profile in `zan.sidebar_mode`: the Arc wide
// sidebar (the default, any value it does not know included) or Zen's
// collapsed icon rail. Zero Chromium headers so the offline C++20 gate runs
// the production logic.
enum class SidebarMode { kArc, kIconRail };

inline constexpr char kSidebarModePref[] = "zan.sidebar_mode";
inline constexpr std::string_view kSidebarModeArc = "arc";
inline constexpr std::string_view kSidebarModeIconRail = "icon_rail";

// Zen's collapsed toolbox (vertical-tabs.css, `:root:not([zen-sidebar-expanded])`):
// `--tab-min-width: 48px` between two `--zen-toolbox-padding: 6px`, so
// `--zen-toolbox-max-width` is 60px. The one width the rail is laid out at.
inline constexpr int kIconRailTabWidthDip = 48;
inline constexpr int kIconRailPaddingDip = 6;
inline constexpr int kIconRailWidthDip =
    kIconRailTabWidthDip + 2 * kIconRailPaddingDip;

constexpr bool IsSidebarModeName(std::string_view name) {
  return name == kSidebarModeArc || name == kSidebarModeIconRail;
}

constexpr SidebarMode ParseSidebarMode(std::string_view name) {
  return name == kSidebarModeIconRail ? SidebarMode::kIconRail
                                      : SidebarMode::kArc;
}

constexpr std::string_view SidebarModeName(SidebarMode mode) {
  return mode == SidebarMode::kIconRail ? kSidebarModeIconRail
                                        : kSidebarModeArc;
}

// The width the expanded sidebar is laid out at: the rail's, or the width the
// person chose for the Arc sidebar (kept untouched while the rail shows, so
// switching back restores it).
constexpr int SidebarLayoutWidthDip(SidebarMode mode, int user_width_dip) {
  return mode == SidebarMode::kIconRail ? kIconRailWidthDip : user_width_dip;
}

// The least width the expanded sidebar may take: Chromium's uncollapsed
// minimum, never more than the width it is laid out at (so the rail is not
// pushed back out to the wide minimum).
constexpr int SidebarMinExpandedWidthDip(int uncollapsed_min_dip,
                                         int layout_width_dip) {
  return std::min(uncollapsed_min_dip, layout_width_dip);
}

// Only the Arc sidebar is resized at its edge: the rail has one width.
constexpr bool SidebarResizable(SidebarMode mode) {
  return mode == SidebarMode::kArc;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_MODE_POLICY_H_
