#ifndef CHROME_BROWSER_UI_ZAN_ZAN_TOP_TOOLBAR_SPAN_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_TOP_TOOLBAR_SPAN_POLICY_H_

#include <cstdint>
#include <string_view>

#include "chrome/browser/ui/zan/zan_invar_abi.h"

namespace zan {

// Frame gap (DIP) between the docked sidebar and the top toolbar's leading
// navigation button when the sidebar does not claim the 8 DIP frame seam.
inline constexpr int kTopToolbarFrameGapDip = 8;

// Shared remote UI capability bits forwarded on both macOS and Windows.
inline constexpr uint32_t kCommonRemoteUiCapabilitiesMask =
    ZAN_INVAR_CAP_COLLAPSED_ICON_RAIL | ZAN_INVAR_CAP_FOLDER_DELETE_ASK |
    ZAN_INVAR_CAP_DOWNLOAD_FLIGHT | ZAN_INVAR_CAP_DOWNLOAD_HOLD |
    ZAN_INVAR_CAP_RAIL_IN_PLACE | ZAN_INVAR_CAP_PEEK_BAR |
    ZAN_INVAR_CAP_PERMISSION_PROMPT | ZAN_INVAR_CAP_LIVE_PAGES;

// macOS forwards bit 30 (`ZAN_INVAR_CAP_TOP_TOOLBAR_SPAN`); Windows forwards
// bit 31 (`ZAN_INVAR_CAP_WIN_TOP_TOOLBAR_SPAN`) so older Windows UI DLLs that
// advertised bit 30 before Windows `sidebarEdgeX` support fail open safely.
inline constexpr uint32_t kMacRemoteUiCapabilitiesMask =
    kCommonRemoteUiCapabilitiesMask | ZAN_INVAR_CAP_TOP_TOOLBAR_SPAN;
inline constexpr uint32_t kWinRemoteUiCapabilitiesMask =
    kCommonRemoteUiCapabilitiesMask | ZAN_INVAR_CAP_WIN_TOP_TOOLBAR_SPAN;

constexpr uint32_t FilterMacRemoteUiCapabilities(uint32_t ui_capabilities) {
  return ui_capabilities & kMacRemoteUiCapabilitiesMask;
}

constexpr uint32_t FilterWinRemoteUiCapabilities(uint32_t ui_capabilities) {
  return ui_capabilities & kWinRemoteUiCapabilitiesMask;
}

struct TopToolbarSpanInput {
  bool is_mac = false;
  bool is_win = false;
  bool is_rtl = false;
  bool is_right_side = false;
  bool is_fullscreen = false;
  bool is_member_browser = false;
  bool native_top_toolbar_mounted = false;
  bool top_toolbar_visible = false;
  bool rail_in_place = false;
  uint32_t ui_capabilities = 0;
};

// Returns true when macOS (bit 30) or Windows (bit 31) left-docked mode should
// span the native top toolbar across the full window width (PDR-020), anchoring
// the leading controls without mutating `IsRailInPlaceActive`.
constexpr bool ShouldSpanTopToolbar(const TopToolbarSpanInput& input) {
  const bool has_platform_cap =
      (input.is_mac &&
       (input.ui_capabilities & ZAN_INVAR_CAP_TOP_TOOLBAR_SPAN) != 0u) ||
      (input.is_win &&
       (input.ui_capabilities & ZAN_INVAR_CAP_WIN_TOP_TOOLBAR_SPAN) != 0u);
  return has_platform_cap && !input.is_rtl && !input.is_right_side &&
         !input.is_fullscreen && !input.is_member_browser &&
         input.native_top_toolbar_mounted && input.top_toolbar_visible &&
         !input.rail_in_place;
}

// Mirrors `drm_badge_visible()` in `ui/packages/shell_ui/drm_badge.pion`:
// visible in non-split mode when playing (`in_container`), activating,
// prompting (`activeDrm.prompt.id > 0`), or offering re-entry (`can_reenter`
// unless `remembered == "never"`).
constexpr bool IsTopToolbarDrmBadgeVisible(bool in_split,
                                           bool in_container,
                                           bool activating,
                                           double prompt_id,
                                           bool can_reenter,
                                           std::string_view remembered) {
  return !in_split &&
         (in_container || activating || prompt_id > 0.0 ||
          (can_reenter && remembered != "never"));
}

// Computes the physical window-space X (DIP) where the spanning top toolbar's
// `Back` button should sit given `VerticalTabStripRegionView`'s visible right
// edge (never `ZanShellView::right()`, which includes +4 DIP of shell/handle
// overhang during slide) and the claimed frame seam gap.
// Returns 0 in RTL, during hover flyout, or when the sidebar region is
// collapsed/hidden so no left nav gap is added and the address bar is never
// pushed or crushed.
constexpr int ComputeSpanningTopToolbarNavWindowXDip(
    int region_right_window_x_dip,
    int claimed_gap_dip,
    bool is_rtl,
    bool flyout_active) {
  if (is_rtl || flyout_active || region_right_window_x_dip <= 0) {
    return 0;
  }
  const int safe_claimed = claimed_gap_dip > 0 ? claimed_gap_dip : 0;
  const int extra_gap =
      safe_claimed < kTopToolbarFrameGapDip
          ? (kTopToolbarFrameGapDip - safe_claimed)
          : 0;
  return region_right_window_x_dip + extra_gap;
}

// Computes the rigid spacer width (`nav_gap`, DIP) between the anchored
// `[|]` toggle and `Back` in a spanning macOS top toolbar. Shrinks `nav_gap`
// first on narrow windows so URL / DRM / right controls keep their budget.
constexpr int ComputeSpanningTopToolbarNavGapDip(int nav_window_x_dip,
                                                 int lead_dip,
                                                 int toggle_w_dip,
                                                 int trail_dip,
                                                 int toolbar_w_dip,
                                                 int preferred_content_w_dip) {
  if (nav_window_x_dip <= 0 || toolbar_w_dip <= 0) {
    return 0;
  }
  const int safe_lead = lead_dip > 0 ? lead_dip : 0;
  const int safe_toggle = toggle_w_dip > 0 ? toggle_w_dip : 0;
  const int safe_trail = trail_dip > 0 ? trail_dip : 0;
  const int desired = nav_window_x_dip - (safe_lead + safe_toggle);
  if (desired <= 0) {
    return 0;
  }
  const int safe_pref =
      preferred_content_w_dip > 0 ? preferred_content_w_dip : 0;
  const int avail_after_toggle =
      toolbar_w_dip - safe_lead - safe_toggle - safe_trail;
  const int max_gap =
      avail_after_toggle > safe_pref ? (avail_after_toggle - safe_pref) : 0;
  return desired < max_gap ? desired : max_gap;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_TOP_TOOLBAR_SPAN_POLICY_H_
