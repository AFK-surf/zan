#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_MODE_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_MODE_POLICY_H_

#include <string_view>

namespace zan {

// Legacy profile pref `zan.sidebar_mode` kept registered so upgrading profiles
// that previously stored `"icon_rail"` safely resolve back to Arc (`PDR-008`).
enum class SidebarMode { kArc };

inline constexpr char kSidebarModePref[] = "zan.sidebar_mode";
inline constexpr std::string_view kSidebarModeArc = "arc";
inline constexpr std::string_view kSidebarModeIconRail = "icon_rail";

constexpr bool IsSidebarModeName(std::string_view name) {
  return name == kSidebarModeArc || name == kSidebarModeIconRail;
}

constexpr SidebarMode ParseSidebarMode(std::string_view /*name*/) {
  return SidebarMode::kArc;
}

constexpr std::string_view SidebarModeName(SidebarMode /*mode*/) {
  return kSidebarModeArc;
}

// Subordinate collapsed icon-rail option (`PDR-008`, Model Y + 2B):
// default OFF; active ONLY when the native Top Address Toolbar is effective,
// the window is a normal non-member non-fullscreen browser, and the loaded UI
// advertises `ZAN_INVAR_CAP_COLLAPSED_ICON_RAIL`. Turning off Top Address
// Toolbar preserves the stored pref while falling back to 0 DIP hidden.
inline constexpr char kCollapsedIconRailPref[] = "zan.collapsed_icon_rail";
inline constexpr int kCollapsedIconRailWidthDip = 52;
inline constexpr int kCollapsedRailHoverDwellMs = 120;
// Fixed top controls on the 52 DIP rail that must never trigger auto-flyout:
// macOS has 1 Expand button (44 DIP); Windows has Expand + Zan Menu `...` (80 DIP).
inline constexpr int kCollapsedRailTopExclusionMacDip = 44;
inline constexpr int kCollapsedRailTopExclusionWinDip = 80;

constexpr int CollapsedSidebarWidthDip(bool shell_enabled,
                                       bool is_normal_browser,
                                       bool is_member_browser,
                                       bool is_fullscreen,
                                       bool native_top_toolbar_active,
                                       bool pref_enabled,
                                       bool ui_capable) {
  if (!shell_enabled || !is_normal_browser || is_member_browser ||
      is_fullscreen || !native_top_toolbar_active || !pref_enabled ||
      !ui_capable) {
    return 0;
  }
  return kCollapsedIconRailWidthDip;
}

// Decouples floating flyout presentation from collapsed state: when the
// collapsed width is 0 DIP, a visible collapsed sidebar can only be a flyout;
// when a docked 52 DIP collapsed rail is active, resting collapsed is NOT a
// flyout (no rounded flyout region/shadow/translucent overlay).
constexpr bool IsSidebarFlyoutActive(bool flyout_layout_active,
                                     bool is_collapsed,
                                     int collapsed_width_dip,
                                     int flyout_top_radius_dip,
                                     int flyout_bottom_radius_dip) {
  if (flyout_layout_active || flyout_top_radius_dip > 0 ||
      flyout_bottom_radius_dip > 0) {
    return true;
  }
  return is_collapsed && collapsed_width_dip == 0;
}

// Alt+F / F10 opens Zan Menu whenever the sidebar is drawn on screen (expanded,
// flying out, or resting in the 52 DIP collapsed icon rail) OR when PDR-020
// spanning top toolbar is active on a visible top-level window (even if the
// sidebar is collapsed to 0 DIP).
constexpr bool CanShowSidebarAppMenuShortcut(
    bool is_drawn,
    int width_dip,
    bool is_collapsed,
    bool flyout_active,
    bool collapsed_rail_active,
    bool spanning_toolbar_active = false,
    bool top_level_visible = false) {
  if (spanning_toolbar_active && top_level_visible) {
    return true;
  }
  return is_drawn && width_dip > 0 &&
         (!is_collapsed || flyout_active || collapsed_rail_active);
}

constexpr int CollapsedRailTopExclusionDip(bool is_mac) {
  return is_mac ? kCollapsedRailTopExclusionMacDip
                : kCollapsedRailTopExclusionWinDip;
}

// Cross-platform hover trigger zone for the resting 52 DIP collapsed rail:
// matches the rail column below its fixed top buttons (Expand / Win `...`) and
// rejects mouse-down presses/drags so quick clicks never flash the flyout.
constexpr bool IsPointInCollapsedRailHoverZone(int x_dip,
                                               int y_dip,
                                               int view_width_dip,
                                               int rail_top_dip,
                                               int rail_height_dip,
                                               int rail_width_dip,
                                               int top_exclusion_dip,
                                               bool has_mouse_button_down,
                                               bool is_rtl) {
  if (has_mouse_button_down || view_width_dip <= 0 || rail_width_dip <= 0 ||
      rail_height_dip <= 0) {
    return false;
  }
  const int effective_w =
      rail_width_dip < view_width_dip ? rail_width_dip : view_width_dip;
  const bool in_x = is_rtl ? (x_dip >= view_width_dip - effective_w &&
                              x_dip < view_width_dip)
                           : (x_dip >= 0 && x_dip < effective_w);
  if (!in_x) {
    return false;
  }
  const int excl = top_exclusion_dip > 0 ? top_exclusion_dip : 0;
  const int min_y = rail_top_dip + excl;
  const int max_y = rail_top_dip + rail_height_dip;
  return y_dip >= min_y && y_dip < max_y;
}

// The Library section last shown (Downloads, Spaces, Boosts, Archived Tabs),
// kept per Profile in `zan.library_section` so the Library opens on it again
// in a new window and after a restart; any value it does not know reads as
// Downloads.
inline constexpr char kLibrarySectionPref[] = "zan.library_section";
inline constexpr std::string_view kLibrarySectionDownloads = "downloads";

constexpr bool IsLibrarySectionName(std::string_view name) {
  return name == kLibrarySectionDownloads || name == "spaces" ||
         name == "boosts" || name == "archive" || name == "devices";
}

constexpr std::string_view LibrarySectionOrDefault(std::string_view name) {
  return IsLibrarySectionName(name) ? name : kLibrarySectionDownloads;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SIDEBAR_MODE_POLICY_H_
