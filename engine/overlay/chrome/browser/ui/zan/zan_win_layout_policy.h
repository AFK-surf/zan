#ifndef CHROME_BROWSER_UI_ZAN_ZAN_WIN_LAYOUT_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_WIN_LAYOUT_POLICY_H_

#include <cmath>
#include <cstdint>
#include <string>

namespace zan {

// Physical pixel rectangle computed by shared-endpoint rounding so adjacent
// Views/HWNDs never open a 1px seam on fractional DPI (e.g. 150% odd DIPs).
struct ScaledPixelRect {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
};

inline ScaledPixelRect ComputeScaledChildRect(int dip_x,
                                              int dip_y,
                                              int dip_w,
                                              int dip_h,
                                              double scale) {
  if (dip_w <= 0 || dip_h <= 0 || scale <= 0.0) {
    return ScaledPixelRect{0, 0, 0, 0};
  }
  const int x0 = static_cast<int>(std::lround(static_cast<double>(dip_x) * scale));
  const int y0 = static_cast<int>(std::lround(static_cast<double>(dip_y) * scale));
  const int x1 =
      static_cast<int>(std::lround(static_cast<double>(dip_x + dip_w) * scale));
  const int y1 =
      static_cast<int>(std::lround(static_cast<double>(dip_y + dip_h) * scale));
  return ScaledPixelRect{x0, y0, x1 > x0 ? (x1 - x0) : 0,
                         y1 > y0 ? (y1 - y0) : 0};
}

// Minimum visible width (DIP) for mounting/showing ZanShellView; below this
// threshold (0 DIP collapsed / mid-collapse tail), the child HWND is hidden so
// no truncated rail or stray click surface remains.
inline constexpr int kZanMinVisibleSidebarWidthDip = 80;

// Inner left-edge hover trigger strip width (DIP) when the sidebar is hidden.
inline constexpr int kZanLeftEdgeHoverTriggerWidthDip = 2;

inline bool ShouldShowSidebarShell(int region_width_dip, bool is_member) {
  return !is_member && region_width_dip >= kZanMinVisibleSidebarWidthDip;
}

// Mirrors tabs::VerticalTabStripCollapseState without pulling Chromium headers
// into standalone C++20 policy probes.
enum class SidebarCollapseState {
  kCollapsed,
  kCollapsing,
  kExpanded,
};

// Target collapsed state for an explicit Toggle Sidebar action (button or
// keyboard shortcut). Both kCollapsed and mid-flight kCollapsing resolve to
// expanded (`false`) so rapid double-toggles never drop the second click while
// the collapse animation is still running.
inline bool ComputeNextCollapsedOnToggle(SidebarCollapseState current) {
  return current == SidebarCollapseState::kExpanded;
}

struct TrailingCornerRadiiDip {
  int top = 0;
  int bottom = 0;
};

// Extracts the physical trailing-edge (top & bottom) corner radii from a
// `views::Background::GetRoundedCornerRadii()` value (which already mirrors
// corners for RTL).
inline TrailingCornerRadiiDip SelectTrailingCornerRadiiDip(double upper_left,
                                                           double upper_right,
                                                           double lower_right,
                                                           double lower_left,
                                                           bool is_rtl) {
  const double top_f = is_rtl ? upper_left : upper_right;
  const double bottom_f = is_rtl ? lower_left : lower_right;
  return TrailingCornerRadiiDip{
      top_f > 0.0 ? static_cast<int>(std::lround(top_f)) : 0,
      bottom_f > 0.0 ? static_cast<int>(std::lround(bottom_f)) : 0,
  };
}

// Computed logical layout (DIP) for ZanShellView inside
// VerticalTabStripRegionView. During collapse/expand or hover-flyout
// animations, keeps the surface at its full target width and slides it off the
// leading edge (`x <= 0`) rather than squishing UI or hard-popping at < 80 DIP,
// hiding only once the region reaches 0 DIP.
struct SidebarShellLayout {
  bool visible = false;
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
  int flyout_top_corner_radius_dip = 0;
  int flyout_bottom_corner_radius_dip = 0;
};

inline SidebarShellLayout ComputeSidebarShellLayout(
    int region_width_dip,
    int region_height_dip,
    int top_y_dip,
    int resize_area_width_dip,
    int uncollapsed_width_dip,
    int default_uncollapsed_width_dip,
    bool is_member,
    bool is_flying_out,
    bool is_animating_size,
    int flyout_top_radius_dip,
    int flyout_bottom_radius_dip) {
  const int safe_top = top_y_dip > 0 ? top_y_dip : 0;
  const int shell_h = region_height_dip - safe_top;
  if (is_member || region_width_dip <= 0 || shell_h <= 0) {
    return SidebarShellLayout{};
  }
  const int safe_resize_w = resize_area_width_dip > 0 ? resize_area_width_dip : 0;
  const int avail_w =
      is_flying_out ? region_width_dip : (region_width_dip - safe_resize_w);
  if (avail_w <= 0) {
    return SidebarShellLayout{};
  }

  // Stationary docked: exact 1:1 width matching the user's resized width.
  if (!is_flying_out && !is_animating_size) {
    return SidebarShellLayout{true, 0, safe_top, avail_w, shell_h, 0, 0};
  }

  // Flyout targets Chromium's hover-flyout width (`default_uncollapsed_width`,
  // 240 DIP) so resizing the docked sidebar wider (e.g. 320 DIP) never leaves
  // the left edge clipped when flying out. Docked collapse/expand animates at
  // the docked target width.
  const int base_target =
      is_flying_out
          ? (default_uncollapsed_width_dip > region_width_dip
                 ? default_uncollapsed_width_dip
                 : region_width_dip)
          : ((uncollapsed_width_dip > region_width_dip ? uncollapsed_width_dip
                                                       : region_width_dip) -
             safe_resize_w);
  const int full_w = base_target > avail_w ? base_target : avail_w;
  const int slide_x = avail_w - full_w;  // <= 0, right edge aligns with avail_w
  const int top_r =
      (is_flying_out && flyout_top_radius_dip > 0) ? flyout_top_radius_dip : 0;
  const int bottom_r = (is_flying_out && flyout_bottom_radius_dip > 0)
                           ? flyout_bottom_radius_dip
                           : 0;
  return SidebarShellLayout{true, slide_x, safe_top, full_w, shell_h, top_r,
                            bottom_r};
}

// Occupied docked width reported to overlay surfaces (Command Bar / Omnibox /
// Tab Search) for centering. Collapsed or flyout states occupy 0 DIP of the
// page, so overlays center on the full page rather than shifting right by
// half the uncollapsed width.
inline int OccupiedSidebarWidthDip(bool is_collapsed, int uncollapsed_width_dip) {
  if (is_collapsed || uncollapsed_width_dip <= 0) {
    return 0;
  }
  return uncollapsed_width_dip;
}

inline bool IsPointInLeadingEdgeTrigger(int x_dip,
                                        int y_dip,
                                        int view_width_dip,
                                        int view_height_dip,
                                        bool has_mouse_button_down,
                                        bool is_rtl) {
  if (has_mouse_button_down || view_width_dip <= 0 || view_height_dip <= 0 ||
      y_dip < 0 || y_dip >= view_height_dip) {
    return false;
  }
  if (is_rtl) {
    return x_dip >= view_width_dip - kZanLeftEdgeHoverTriggerWidthDip &&
           x_dip < view_width_dip;
  }
  return x_dip >= 0 && x_dip < kZanLeftEdgeHoverTriggerWidthDip;
}

inline bool IsPointInLeftEdgeTrigger(int x_dip,
                                     int y_dip,
                                     int view_height_dip,
                                     bool has_mouse_button_down) {
  return IsPointInLeadingEdgeTrigger(x_dip, y_dip,
                                     kZanLeftEdgeHoverTriggerWidthDip,
                                     view_height_dip, has_mouse_button_down,
                                     /*is_rtl=*/false);
}

// Luminance-matched foreground (0xAARRGGBB) and subtle bottom hairline border
// for the Windows hover-reveal compact topbar given a Space frame background.
inline uint32_t PickCompactHeaderForegroundArgb(uint32_t bg_argb) {
  const int r = static_cast<int>((bg_argb >> 16) & 0xFFu);
  const int g = static_cast<int>((bg_argb >> 8) & 0xFFu);
  const int b = static_cast<int>(bg_argb & 0xFFu);
  const int luma = r * 299 + g * 587 + b * 114;
  return luma >= 128000 ? 0xFF1C1B1Au : 0xFFF2F0EEu;
}

inline uint32_t PickCompactHeaderBorderArgb(uint32_t bg_argb) {
  const uint32_t fg = PickCompactHeaderForegroundArgb(bg_argb);
  return (fg & 0x00FFFFFFu) | 0x1A000000u;
}

// Coalescing & deduplication policy for snapshot pushes (sidebar & overlay).
// Coalesced bursts (e.g. OnTabChangedAt during heavy page loads) mark pending
// and flush at most once per timer tick; identical serialized JSON is dropped.
struct ZanSnapshotGate {
  bool pending_coalesced = false;
  std::string last_pushed_json;

  // Returns true if the caller should arm the 16ms coalesce timer.
  bool RequestCoalesced() {
    if (pending_coalesced) {
      return false;
    }
    pending_coalesced = true;
    return true;
  }

  void ClearPending() { pending_coalesced = false; }

  // Returns true if `encoded_json` differs from the last pushed payload and
  // should be transmitted to the native surface.
  bool ShouldPush(const std::string& encoded_json) {
    pending_coalesced = false;
    if (encoded_json.empty() || encoded_json == last_pushed_json) {
      return false;
    }
    last_pushed_json = encoded_json;
    return true;
  }

  void Reset() {
    pending_coalesced = false;
    last_pushed_json.clear();
  }
};

// Cached Win32 child-HWND placement & action planner so repeated Layout() /
// OnBoundsChanged() calls with identical pixel geometry skip redundant
// SetWindowPos calls, steady-state moves omit HWND_TOP Z-order recomputation,
// and any sibling member-window raise bumps `member_z_epoch` so an active
// flyout sidebar re-raises above the member HWND immediately.
struct ChildHwndPlacement {
  bool visible = false;
  bool flyout = false;
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
  uint64_t member_z_epoch = 0;
  bool operator==(const ChildHwndPlacement&) const = default;
};

enum class ChildHwndMoveAction {
  kNone,
  kHide,
  kMoveOnly,
  kShowAndRaise,
};

inline ChildHwndMoveAction PlanChildHwndMove(bool has_prev,
                                             const ChildHwndPlacement& prev,
                                             const ChildHwndPlacement& next,
                                             bool force_raise = false) {
  if (!next.visible) {
    if (has_prev && !prev.visible) {
      return ChildHwndMoveAction::kNone;
    }
    return ChildHwndMoveAction::kHide;
  }
  const bool flyout_needs_raise_after_member =
      next.flyout && (!has_prev || prev.member_z_epoch != next.member_z_epoch);
  if (has_prev && prev == next && !force_raise &&
      !flyout_needs_raise_after_member) {
    return ChildHwndMoveAction::kNone;
  }
  const bool entering_visible = !has_prev || !prev.visible;
  const bool entering_flyout = !has_prev || (!prev.flyout && next.flyout);
  if (force_raise || entering_visible || entering_flyout ||
      flyout_needs_raise_after_member) {
    return ChildHwndMoveAction::kShowAndRaise;
  }
  return ChildHwndMoveAction::kMoveOnly;
}

// Decides whether a WM_KEYDOWN / WM_SYSKEYDOWN arriving at the Windows sidebar
enum class ChildHwndKeyAction : int {
  kLocal = 0,
  kForwardToParent = 1,
  kToggleSidebar = 2,
};

// Pure Win32 child-HWND shortcut classification policy.
// When the embedded Invar sidebar child HWND holds Win32 keyboard focus,
// Win32 dispatches WM_KEYDOWN / WM_SYSKEYDOWN directly to the child HWND rather
// than the parent Chromium BrowserWidget HWND. Classify which keys must:
//   - kToggleSidebar: directly invoke Zan's IDC_TOGGLE_VERTICAL_TABS handler
//     (Ctrl+Shift+S has no default M159 Win32 accelerator binding);
//   - kForwardToParent: forward to the parent browser HWND (Ctrl+K/L/T/W/S/...,
//     Ctrl+Shift+Plus/..., Alt+Shift+Y, Alt+D, F5/F11/F12);
//   - kLocal: remain local to Invar text fields & menus (Ctrl+A/C/V/X/Z/Y,
//     Esc/Enter/Backspace/Arrows, AltGr Ctrl+Alt, Alt+F4, Shift+F10).
inline constexpr ChildHwndKeyAction ClassifyChildHwndKey(
    uint32_t vk,
    bool ctrl,
    bool alt,
    bool shift,
    bool is_syskeydown) {
  constexpr uint32_t kVkTab = 0x09u;
  constexpr uint32_t kVkDelete = 0x2Eu;
  constexpr uint32_t kVkF5 = 0x74u;
  constexpr uint32_t kVkF11 = 0x7Au;
  constexpr uint32_t kVkF12 = 0x7Bu;
  constexpr uint32_t kVkAdd = 0x6Bu;
  constexpr uint32_t kVkSubtract = 0x6Du;
  constexpr uint32_t kVkOemPlus = 0xBBu;
  constexpr uint32_t kVkOemComma = 0xBCu;
  constexpr uint32_t kVkOemMinus = 0xBDu;

  // Never intercept European AltGr (Ctrl+Alt) printable combinations.
  if (ctrl && alt) {
    return ChildHwndKeyAction::kLocal;
  }

  // Alt-only / Alt+Shift browser shortcuts (e.g. Alt+Shift+Y Compact Header
  // toggle, Alt+D address bar focus).
  if (alt && !ctrl) {
    if (shift && vk == static_cast<uint32_t>('Y')) {
      return ChildHwndKeyAction::kForwardToParent;
    }
    if (!shift && vk == static_cast<uint32_t>('D')) {
      return ChildHwndKeyAction::kForwardToParent;
    }
    return ChildHwndKeyAction::kLocal;
  }

  // Function keys (not Alt+F4, not Shift+F10 context menu).
  if (!alt && !is_syskeydown) {
    if (vk == kVkF11 || vk == kVkF12) {
      return (!ctrl && !shift) ? ChildHwndKeyAction::kForwardToParent
                               : ChildHwndKeyAction::kLocal;
    }
    if (vk == kVkF5) {
      return ChildHwndKeyAction::kForwardToParent;
    }
  }

  if (!ctrl) {
    return ChildHwndKeyAction::kLocal;
  }

  // Ctrl+Shift+<key> browser shortcuts (never intercepts Ctrl+Shift+Z redo).
  if (shift) {
    if (vk == static_cast<uint32_t>('S')) {
      return ChildHwndKeyAction::kToggleSidebar;
    }
    switch (vk) {
      case static_cast<uint32_t>('A'):  // Tab Search
      case static_cast<uint32_t>('B'):  // Bookmarks bar
      case static_cast<uint32_t>('I'):  // DevTools
      case static_cast<uint32_t>('N'):  // Incognito window
      case static_cast<uint32_t>('O'):  // Bookmark manager
      case static_cast<uint32_t>('P'):  // Print dialog
      case static_cast<uint32_t>('R'):  // Hard reload
      case static_cast<uint32_t>('T'):  // Reopen closed tab
      case kVkDelete:                   // Clear browsing data
      case kVkTab:                      // Previous tab
      case kVkOemPlus:                  // Zoom in on US keyboard (Ctrl+Shift+=)
        return ChildHwndKeyAction::kForwardToParent;
      default:
        return ChildHwndKeyAction::kLocal;
    }
  }

  // Ctrl+<key> browser shortcuts — explicitly EXCLUDES text-editing keys
  // (Ctrl+A select all, Ctrl+C/V/X clipboard, Ctrl+Z/Y undo/redo).
  if (vk >= static_cast<uint32_t>('0') && vk <= static_cast<uint32_t>('9')) {
    return ChildHwndKeyAction::kForwardToParent;
  }
  switch (vk) {
    case static_cast<uint32_t>('D'):  // Bookmark
    case static_cast<uint32_t>('F'):  // Find
    case static_cast<uint32_t>('H'):  // History
    case static_cast<uint32_t>('J'):  // Downloads
    case static_cast<uint32_t>('K'):  // Command Bar
    case static_cast<uint32_t>('L'):  // Focus Address Bar
    case static_cast<uint32_t>('N'):  // New Window
    case static_cast<uint32_t>('O'):  // Open File
    case static_cast<uint32_t>('P'):  // Print
    case static_cast<uint32_t>('R'):  // Reload
    case static_cast<uint32_t>('S'):  // Save Page
    case static_cast<uint32_t>('T'):  // New Tab
    case static_cast<uint32_t>('W'):  // Close Tab
    case kVkOemComma:                 // Settings
    case kVkOemPlus:                  // Zoom in
    case kVkOemMinus:                 // Zoom out
    case kVkAdd:                      // Numpad zoom in
    case kVkSubtract:                 // Numpad zoom out
    case kVkTab:                      // Next tab
      return ChildHwndKeyAction::kForwardToParent;
    default:
      return ChildHwndKeyAction::kLocal;
  }
}

inline constexpr bool ShouldForwardChildHwndKeyToParent(uint32_t vk,
                                                        bool ctrl,
                                                        bool alt,
                                                        bool shift,
                                                        bool is_syskeydown) {
  return ClassifyChildHwndKey(vk, ctrl, alt, shift, is_syskeydown) ==
         ChildHwndKeyAction::kForwardToParent;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_WIN_LAYOUT_POLICY_H_
