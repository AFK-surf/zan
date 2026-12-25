#ifndef CHROME_BROWSER_UI_ZAN_ZAN_RAIL_IN_PLACE_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_RAIL_IN_PLACE_POLICY_H_

#include <optional>
#include <string_view>

#include "chrome/browser/ui/zan/zan_sidebar_mode_policy.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

namespace zan {

// PDR-011 "rail in place" host policy (pure C++20 header, zero Chromium deps).
// PR 1 scope: left-side rail-in-place core; `RailMotionPresentation::kHidden`
// is part of the 4-value `sidebarMotionSettled` contract (used when 0-DIP /
// right-side lands in PR 2). Right-side prefs/placement helpers land in PR 2;
// shadow room expansion in PR 3.

// Fail-open timeout for UI-driven in-place transitions.
// Basis: under rail-in-place the host bypasses Chromium's 400/300 ms sidebar
// width animations and lets UI animate on a single clock (`rail_morph.pion`:
// pin 240 ms, unpin 180 ms, hover 160/110 ms). 350 ms gives 110 ms headroom
// over the longest UI transition while still failing open promptly if a UI
// `sidebarMotionSettled` message is dropped or the UI reloads mid-motion.
inline constexpr int kRailPinFallbackTimeoutMs = 350;

// Four `sidebarPresentation` values reported by UI in `sidebarMotionSettled`.
enum class RailMotionPresentation {
  kRail,
  kFloating,
  kPinned,
  kHidden,
};

// Unified in-place motion state machine (single UI clock; Chromium sidebar
// width animations are bypassed when rail-in-place is active):
// - kIdle: at rest (`rail`, `floating`, `pinned`, or `hidden`).
// - kPinningPending: pin started; surface is at full card width (x=0), snapshot
//   reports `pinned`, page stays at collapsed inset until UI reports `pinned`
//   or the fail-open fallback fires.
// - kCollapsingToRail: unpin or hover-exit started; snapshot immediately
//   reports `rail` and page switches immediately to collapsed inset, while the
//   surface stays at full card width (x=0) until UI reports `rail`/`hidden` or
//   the fail-open fallback fires, then shrinks back to 52 DIP.
enum class RailInPlaceMotionState {
  kIdle,
  kPinningPending,
  kCollapsingToRail,
};

enum class RailInPlaceMotionEvent {
  kStartPin,
  kStartUnpin,
  kStartHover,
  kEndHover,
  kUiSettledRail,
  kUiSettledFloating,
  kUiSettledPinned,
  kUiSettledHidden,
  kFallbackTimeout,
  kDisabled,
};

// Activation hard rule (PR 1, left-side only; PR 2 adds right-side):
// active ONLY when host rail-in-place is enabled (dev switch in PR 1/2), shell
// is enabled, browser is a normal non-member non-fullscreen window (matching
// PDR-008 and `UseNativeTopToolbar`), UI advertises
// `ZAN_INVAR_CAP_RAIL_IN_PLACE`, the native Top Address Toolbar is active, and
// the collapsed icon rail pref is ON.
constexpr bool IsRailInPlaceActive(bool host_enabled,
                                   bool shell_enabled,
                                   bool is_normal_browser,
                                   bool is_member_browser,
                                   bool is_fullscreen,
                                   bool ui_capable,
                                   bool native_top_toolbar_active,
                                   bool collapsed_icon_rail_pref) {
  return host_enabled && shell_enabled && is_normal_browser &&
         !is_member_browser && !is_fullscreen && ui_capable &&
         native_top_toolbar_active && collapsed_icon_rail_pref;
}

// Snapshot `sidebarPresentation` value. When `rail_in_place_active` is false,
// never emits `"hidden"` (matches pre-PDR-011 host behavior).
constexpr std::string_view ResolveSidebarPresentation(
    bool rail_in_place_active,
    bool is_collapsed,
    bool flyout_layout_active,
    bool collapsed_rail_active) {
  if (flyout_layout_active) {
    return "floating";
  }
  if (collapsed_rail_active) {
    return "rail";
  }
  if (rail_in_place_active && is_collapsed) {
    return "hidden";
  }
  return "pinned";
}

// In rail-in-place mode, the Expand and Windows `...` buttons live in the
// full-width Top Address Toolbar, so the 52 DIP rail has 0 top exclusion.
constexpr int RailInPlaceTopExclusionDip(bool rail_in_place_active,
                                         bool is_mac) {
  return rail_in_place_active ? 0 : CollapsedRailTopExclusionDip(is_mac);
}

constexpr std::optional<RailMotionPresentation>
ParseSidebarMotionSettledPresentation(std::string_view presentation) {
  if (presentation == "rail") {
    return RailMotionPresentation::kRail;
  }
  if (presentation == "floating") {
    return RailMotionPresentation::kFloating;
  }
  if (presentation == "pinned") {
    return RailMotionPresentation::kPinned;
  }
  if (presentation == "hidden") {
    return RailMotionPresentation::kHidden;
  }
  return std::nullopt;
}

constexpr RailInPlaceMotionEvent RailMotionEventFromSettled(
    RailMotionPresentation presentation) {
  switch (presentation) {
    case RailMotionPresentation::kRail:
      return RailInPlaceMotionEvent::kUiSettledRail;
    case RailMotionPresentation::kFloating:
      return RailInPlaceMotionEvent::kUiSettledFloating;
    case RailMotionPresentation::kPinned:
      return RailInPlaceMotionEvent::kUiSettledPinned;
    case RailMotionPresentation::kHidden:
      return RailInPlaceMotionEvent::kUiSettledHidden;
  }
  return RailInPlaceMotionEvent::kUiSettledRail;
}

// Default resize handle width (DIP) matching `kResizeAreaWidth` in
// `VerticalTabStripRegionView`.
inline constexpr int kRailInPlaceDockedHandleWidthDip = 5;

// Pure state transition for in-place pin / unpin / hover timing:
// - `kStartPin` enters `kPinningPending` (page holds 52 DIP until `pinned` or
//   fallback). Even on rapid unpin -> re-pin before `rail` arrives, this holds
//   52 DIP on frame 1.
// - `kStartUnpin` / `kEndHover` enters `kCollapsingToRail` (surface stays at
//   full card width while UI animates back to 52 DIP; page is already at 52).
// - `kStartHover` cancels any pending collapse (`kCollapsingToRail -> kIdle`)
//   but preserves `kPinningPending` so a hover event cannot prematurely resize
//   web contents while a pin is awaiting settle.
// - `kUiSettledPinned` ONLY completes `kPinningPending -> kIdle`.
// - `kUiSettledFloating` NEVER completes `kPinningPending` or
//   `kCollapsingToRail` (settling a hover right around clicking Pin cannot
//   prematurely resize the web page).
// - `kUiSettledRail` / `kUiSettledHidden` ONLY completes
//   `kCollapsingToRail -> kIdle` (late `rail` never breaks `kPinningPending`).
// - `kFallbackTimeout` fail-opens either pending state back to `kIdle`.
constexpr bool ShouldStartRailMotionFallbackTimer(
    RailInPlaceMotionEvent event) {
  return event == RailInPlaceMotionEvent::kStartPin ||
         event == RailInPlaceMotionEvent::kStartUnpin ||
         event == RailInPlaceMotionEvent::kEndHover;
}

enum class RailMotionTimerAction {
  kNone,
  kStart,
  kStop,
};

constexpr RailMotionTimerAction ResolveRailMotionTimerAction(
    RailInPlaceMotionState next_state,
    RailInPlaceMotionEvent effective_event) {
  if (next_state == RailInPlaceMotionState::kIdle) {
    return RailMotionTimerAction::kStop;
  }
  return ShouldStartRailMotionFallbackTimer(effective_event)
             ? RailMotionTimerAction::kStart
             : RailMotionTimerAction::kNone;
}

// Hold a `kKeepExpanded` lock for sidebar transient popovers (Library / context
// menu opened from the resting 52 DIP rail) ONLY when rail-in-place is active,
// the sidebar is collapsed, and a transient popover is open.
constexpr bool ShouldHoldRailTransientExpandLock(bool rail_in_place_active,
                                                 bool is_collapsed,
                                                 bool transient_open) {
  return rail_in_place_active && is_collapsed && transient_open;
}

// Only dispatch `rail_transient_cb_` for `open=true` when rail-in-place is
// active; for `open=false`, allow releasing any previously acquired lock
// (no-op when no lock is held).
constexpr bool ShouldDispatchRailTransientCallback(bool rail_in_place_active,
                                                   bool transient_open) {
  return rail_in_place_active || !transient_open;
}

// Infer `collapsed_rail` in snapshots before the first layout settles (e.g.
// immediately on unpin or hover exit) only when rail-in-place is active.
constexpr bool ShouldInferCollapsedRailPresentation(
    bool rail_in_place_active,
    bool is_collapsed,
    bool flyout_layout_active,
    int collapsed_rail_width_dip) {
  return rail_in_place_active && is_collapsed && !flyout_layout_active &&
         collapsed_rail_width_dip > 0;
}

// Forward `updateStatus` (state only) into the top toolbar snapshot ONLY when
// the toolbar spans the window (rail-in-place active), keeping the inactive
// top toolbar snapshot identical to main.
constexpr bool ShouldForwardTopToolbarUpdateStatus(bool spans_window) {
  return spans_window;
}

// Resize handle width reserved inside `VerticalTabStripRegionView` when
// rail-in-place is active: 0 at rest in the 52 DIP rail, and
// `docked_handle_width_dip` across floating, pinning, settled pinned, and
// collapsing-to-rail so the Invar surface keeps the exact same width
// (`uncollapsed_width - docked_handle_width_dip`) throughout every card/pin
// transition (zero 5 DIP handoff jump).
constexpr int ComputeRailInPlaceHandleWidthDip(
    bool rail_in_place_active,
    bool resting_collapsed_rail,
    bool rail_in_place_animating,
    int legacy_handle_width_dip,
    int docked_handle_width_dip) {
  if (!rail_in_place_active) {
    return legacy_handle_width_dip;
  }
  if (resting_collapsed_rail && !rail_in_place_animating) {
    return 0;
  }
  return docked_handle_width_dip > 0 ? docked_handle_width_dip : 0;
}

// Snapshot `sidebarExpandedWidth` (DIP): under rail-in-place, reports the
// exact surface content width (`uncollapsed_width - docked_handle_width_dip`),
// matching floating card width, pinning animation width, and settled pinned
// width. Inactive path returns `uncollapsed_width_dip` unchanged.
constexpr int ComputeRailInPlaceExpandedSurfaceWidthDip(
    bool rail_in_place_active,
    int uncollapsed_width_dip,
    int docked_handle_width_dip) {
  if (!rail_in_place_active) {
    return uncollapsed_width_dip;
  }
  const int safe_handle =
      docked_handle_width_dip > 0 ? docked_handle_width_dip : 0;
  const int w = uncollapsed_width_dip - safe_handle;
  return w > 0 ? w : 0;
}

constexpr RailInPlaceMotionState StepRailInPlaceMotionState(
    RailInPlaceMotionState current,
    RailInPlaceMotionEvent event) {
  switch (event) {
    case RailInPlaceMotionEvent::kStartPin:
      return RailInPlaceMotionState::kPinningPending;
    case RailInPlaceMotionEvent::kStartUnpin:
    case RailInPlaceMotionEvent::kEndHover:
      return RailInPlaceMotionState::kCollapsingToRail;
    case RailInPlaceMotionEvent::kStartHover:
      return current == RailInPlaceMotionState::kPinningPending
                 ? current
                 : RailInPlaceMotionState::kIdle;
    case RailInPlaceMotionEvent::kDisabled:
    case RailInPlaceMotionEvent::kFallbackTimeout:
      return RailInPlaceMotionState::kIdle;
    case RailInPlaceMotionEvent::kUiSettledPinned:
      return current == RailInPlaceMotionState::kPinningPending
                 ? RailInPlaceMotionState::kIdle
                 : current;
    case RailInPlaceMotionEvent::kUiSettledRail:
    case RailInPlaceMotionEvent::kUiSettledHidden:
      return current == RailInPlaceMotionState::kCollapsingToRail
                 ? RailInPlaceMotionState::kIdle
                 : current;
    case RailInPlaceMotionEvent::kUiSettledFloating:
      return current;
  }
  return current;
}

// Sidebar vertical origin under PDR-011: when rail-in-place is active and the
// native top toolbar is visible, the sidebar starts directly beneath the
// full-width top toolbar in all states (pinned, rail, hover, hidden).
constexpr int ComputeRailInPlaceSidebarTopDip(bool rail_in_place_active,
                                              int client_top_dip,
                                              int top_toolbar_height_dip,
                                              int controls_strip_height_dip) {
  if (rail_in_place_active && top_toolbar_height_dip > 0) {
    return client_top_dip + top_toolbar_height_dip;
  }
  if (controls_strip_height_dip > 0) {
    return client_top_dip + controls_strip_height_dip;
  }
  return client_top_dip;
}

// Full-window top toolbar span adjustment. When rail-in-place is active, the
// top toolbar spans the full browser window width even when the sidebar is
// pinned or when a sidebar panel pushes the page aside (`sidebar_push_dip`).
struct TopToolbarSpanAdjustment {
  int outset_left_dip = 0;   // Added to top_container width and leading edge.
  int shift_left_dip = 0;    // Shifts top_container left without adding width.
};

constexpr TopToolbarSpanAdjustment ComputeTopToolbarSpanAdjustment(
    bool rail_in_place_active,
    int legacy_collapsed_adjustment_dip,
    int sidebar_reserved_inset_dip,
    int sidebar_push_dip) {
  if (!rail_in_place_active) {
    return {legacy_collapsed_adjustment_dip > 0 ? legacy_collapsed_adjustment_dip
                                                : 0,
            0};
  }
  return {sidebar_reserved_inset_dip > 0 ? sidebar_reserved_inset_dip : 0,
          sidebar_push_dip > 0 ? sidebar_push_dip : 0};
}

// Region width (DIP) for `VerticalTabStripRegionView`:
// - Inactive: unchanged from main.
// - Active: full expanded card width whenever pinned, hovering, pinning, or
//   collapsing-to-rail (so UI's in-place morph is never clipped to 52 DIP);
//   shrinks to collapsed width (52 DIP) only at rest in `rail`.
constexpr int ComputeRailInPlaceRegionWidthDip(
    bool rail_in_place_active,
    int default_region_width_dip,
    int collapsed_width_dip,
    int expanded_width_dip,
    bool is_collapsed,
    bool is_expanded_on_hover,
    RailInPlaceMotionState motion_state) {
  if (!rail_in_place_active) {
    return default_region_width_dip;
  }
  if (!is_collapsed || is_expanded_on_hover ||
      motion_state != RailInPlaceMotionState::kIdle) {
    return expanded_width_dip;
  }
  return collapsed_width_dip;
}

// In-place `ZanShellView` surface layout inside `VerticalTabStripRegionView`:
// - Inactive: returns `legacy_layout` unchanged.
// - Active: always places the surface at x=0, y=0, full available width and
//   height (never slides off-screen to negative x, never hides via the legacy
//   `is_flying_out && window_inset <= 0` DOM-fullscreen guard).
constexpr SidebarShellLayout ComputeRailInPlaceShellLayout(
    bool rail_in_place_active,
    int region_width_dip,
    int region_height_dip,
    int handle_width_dip,
    bool is_member,
    SidebarShellLayout legacy_layout) {
  if (!rail_in_place_active) {
    return legacy_layout;
  }
  if (is_member || region_width_dip <= 0 || region_height_dip <= 0) {
    return SidebarShellLayout{};
  }
  const int safe_handle = handle_width_dip > 0 ? handle_width_dip : 0;
  const int avail_w = region_width_dip - safe_handle;
  if (avail_w <= 0) {
    return SidebarShellLayout{};
  }
  return SidebarShellLayout{true, 0, 0, avail_w, region_height_dip};
}

// Horizontal inset applied to web contents:
// - Inactive: unchanged from main.
// - Active: holds collapsed inset (52 DIP) while collapsed, hovering, unpinning,
//   or `kPinningPending`; switches once to expanded inset when pinned and
//   settled (`!is_collapsed && motion_state == kIdle`).
constexpr int ComputeRailInPlacePageInsetDip(
    bool rail_in_place_active,
    int default_page_inset_dip,
    int collapsed_inset_dip,
    int expanded_inset_dip,
    bool is_collapsed,
    RailInPlaceMotionState motion_state) {
  if (!rail_in_place_active) {
    return default_page_inset_dip;
  }
  if (is_collapsed || motion_state == RailInPlaceMotionState::kPinningPending) {
    return collapsed_inset_dip;
  }
  return expanded_inset_dip;
}

// Under PDR-011, `trailingSeamInset` carries the card's shadow room (0 at rest
// in rail or pinned; 40 DIP while floating or in motion in PR 3). When
// rail-in-place is inactive, preserves the legacy docked trailing seam.
constexpr int ComputeRailInPlaceTrailingSeamInsetDip(
    bool rail_in_place_active,
    int default_trailing_seam_dip,
    int shadow_room_dip) {
  if (!rail_in_place_active) {
    return default_trailing_seam_dip;
  }
  return shadow_room_dip > 0 ? shadow_room_dip : 0;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_RAIL_IN_PLACE_POLICY_H_
