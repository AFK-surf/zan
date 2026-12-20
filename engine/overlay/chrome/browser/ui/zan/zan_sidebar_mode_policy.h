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

// Collapsed Icon Rail is temporarily disabled; keep the enum and layout helpers
// for future rework while resolving persisted/requested modes back to Arc.
inline constexpr bool kCollapsedSidebarEnabled = false;

constexpr bool IsCollapsedSidebarEnabled() {
  return kCollapsedSidebarEnabled;
}

constexpr SidebarMode ResolveSidebarMode(SidebarMode mode) {
  return kCollapsedSidebarEnabled ? mode : SidebarMode::kArc;
}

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
  return ResolveSidebarMode(name == kSidebarModeIconRail
                                ? SidebarMode::kIconRail
                                : SidebarMode::kArc);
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

// The wide sidebar has its own top row beside the toolbar. Only the narrow
// rail needs to move below caption buttons on its edge. The layout supplies
// zero leading clearance for Windows, the right rail and a separate strip.
constexpr int SidebarCaptionHeight(SidebarMode mode,
                                   int toolbar_height,
                                   int leading_caption_width) {
  return mode == SidebarMode::kIconRail && leading_caption_width > 0
             ? std::max(0, toolbar_height)
             : 0;
}

// Only the Arc sidebar is resized at its edge: the rail has one width.
constexpr bool SidebarResizable(SidebarMode mode) {
  return mode == SidebarMode::kArc;
}

// Which window edge the rail sits on, kept per Profile in `zan.sidebar_side`:
// left (the default, any value it does not know included) or right, as Zen's
// `zen.tabs.vertical.right-side`. Right is the trailing edge of the layout.
enum class SidebarSide { kLeft, kRight };

inline constexpr char kSidebarSidePref[] = "zan.sidebar_side";
inline constexpr std::string_view kSidebarSideLeft = "left";
inline constexpr std::string_view kSidebarSideRight = "right";

constexpr bool IsSidebarSideName(std::string_view name) {
  return name == kSidebarSideLeft || name == kSidebarSideRight;
}

constexpr SidebarSide ParseSidebarSide(std::string_view name) {
  return name == kSidebarSideRight ? SidebarSide::kRight : SidebarSide::kLeft;
}

constexpr std::string_view SidebarSideName(SidebarSide side) {
  return side == SidebarSide::kRight ? kSidebarSideRight : kSidebarSideLeft;
}

// The Library section last shown (Downloads, Spaces, Boosts, Archived Tabs),
// kept per Profile in `zan.library_section` so the Library opens on it again
// in a new window and after a restart; any value it does not know reads as
// Downloads.
inline constexpr char kLibrarySectionPref[] = "zan.library_section";
inline constexpr std::string_view kLibrarySectionDownloads = "downloads";

constexpr bool IsLibrarySectionName(std::string_view name) {
  return name == kLibrarySectionDownloads || name == "spaces" ||
         name == "boosts" || name == "archive";
}

constexpr std::string_view LibrarySectionOrDefault(std::string_view name) {
  return IsLibrarySectionName(name) ? name : kLibrarySectionDownloads;
}

// The edge the sidebar is laid out on: the chosen one for the rail; the Arc
// sidebar always on the left (the choice is kept, so switching back to the
// rail puts it where it was).
constexpr SidebarSide EffectiveSidebarSide(SidebarMode mode,
                                           SidebarSide pref_side) {
  return mode == SidebarMode::kIconRail ? pref_side : SidebarSide::kLeft;
}

// The edge helpers take "the sidebar is at the physical right": RTL already
// puts the leading sidebar there, and a right (trailing) rail flips it back.
constexpr bool SidebarAtPhysicalRight(bool is_rtl, SidebarSide side) {
  return is_rtl != (side == SidebarSide::kRight);
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_MODE_POLICY_H_
