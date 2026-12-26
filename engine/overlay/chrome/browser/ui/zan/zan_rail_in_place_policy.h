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
// Basis: UI review measured 366-400 ms to settle after mid-flight reversals
// (with UI's own wait fallback set to 1000 ms). 550 ms gives ~150 ms headroom
// over the 400 ms worst-case reversal while still failing open well ahead of
// UI's 1000 ms guard if a `sidebarMotionSettled` message is dropped.
inline constexpr int kRailPinFallbackTimeoutMs = 550;

// Profile pref for sidebar side (`PDR-011`): `"left"` (default) or `"right"`.
enum class SidebarSide {
  kLeft,
  kRight,
};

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

// Effective Top Address Toolbar visibility (`PDR-011`): when right-side
// placement is capable (`--zan-rail-in-place-dev` in PR 2b) and stored pref is
// `"right"`, the native Top Address Toolbar is forced visible without
// overwriting the user's stored `zan.top_toolbar_visible` preference so
// switching back to Left restores their original choice.
constexpr bool IsEffectiveTopToolbarVisible(bool top_toolbar_pref,
                                            bool sidebar_side_capable,
                                            bool sidebar_side_right) {
  return top_toolbar_pref || (sidebar_side_capable && sidebar_side_right);
}

// Whether a `setSidebarSide` RPC should persist `side_name` to prefs:
// strictly gated by host capability (dev switch in PR 2b) and valid side name
// so inactive users never persist `"right"` ahead of launch (Fable P2-2).
constexpr bool ShouldAcceptSetSidebarSide(bool host_enabled,
                                          std::string_view side_name) {
  return host_enabled && IsSidebarSideName(side_name);
}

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

// Activation hard rule (`PDR-011`):
// active ONLY when host rail-in-place is enabled (dev switch in PR 1/2), shell
// is enabled, browser is a normal non-member non-fullscreen window, UI
// advertises `ZAN_INVAR_CAP_RAIL_IN_PLACE`, the native Top Address Toolbar is
// active, and EITHER the collapsed icon rail pref is ON OR the sidebar is
// placed on the right edge (`sidebar_side_right_preferred`).
constexpr bool IsRailInPlaceActive(bool host_enabled,
                                   bool shell_enabled,
                                   bool is_normal_browser,
                                   bool is_member_browser,
                                   bool is_fullscreen,
                                   bool ui_capable,
                                   bool native_top_toolbar_active,
                                   bool collapsed_icon_rail_pref,
                                   bool sidebar_side_right_preferred = false) {
  return host_enabled && shell_enabled && is_normal_browser &&
         !is_member_browser && !is_fullscreen && ui_capable &&
         native_top_toolbar_active &&
         (collapsed_icon_rail_pref || sidebar_side_right_preferred);
}

// Single unified predicate for right-side sidebar placement (Fable P1-1):
// used consistently across layout, hover trigger, keep-alive zone, handle
// position, drag delta, resize gap grip, and snapshot `sidebarSide`.
// In fullscreen (or before UI cap / toolbar is ready), `rail_in_place_active`
// is false so right-side cleanly falls back to left with zero split-brain.
constexpr bool IsRightSideActive(bool rail_in_place_active,
                                 bool sidebar_side_right_preferred) {
  return rail_in_place_active && sidebar_side_right_preferred;
}

// Visual trailing edge check combining right-side placement and UI RTL via XOR
// (Fable P2-4): in LTR, right-side puts sidebar on the visual right; in RTL,
// default leading side is already visual right so right-side mirrors to left.
constexpr bool IsSidebarOnVisualRightEdge(bool right_side_active, bool is_rtl) {
  return right_side_active != is_rtl;
}

// Sidebar panel page-push amount under PDR-011 (Fable P1-2):
// on the right side, clamp sidebar push to 0 so panels like Library render in
// narrow mode inside the 244 DIP card instead of pushing the web contents and
// top toolbar off-screen.
constexpr int ComputeRailInPlaceSidebarPushDip(bool right_side_active,
                                               int sidebar_push_dip) {
  if (right_side_active) {
    return 0;
  }
  return sidebar_push_dip > 0 ? sidebar_push_dip : 0;
}

// Top exclusion band (in DIP from browser-view top) for the 0-DIP leading-edge
// hover trigger (`IsPointInLeadingEdgeTrigger` / `IsLeadingEdgeExitReveal`).
// When the sidebar is on the right side (which forces the Top Address Toolbar
// visible), exclude the top toolbar band `[0, vts_top_dip)` so moving to the
// Windows close button or top-right toolbar controls never misfires flyout.
constexpr int ComputeLeadingEdgeTriggerTopExclusionDip(bool right_side_active,
                                                       int vts_top_dip) {
  return (right_side_active && vts_top_dip > 0) ? vts_top_dip : 0;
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

// Drag-resize starting origin (DIP) when dragging the floating hover card's
// edge: under rail-in-place, always starts from the stored `uncollapsed_width`
// (fixing the -6 DIP jump from the legacy `shell_width + handle - 6` formula).
constexpr int ComputeFloatingDragOriginDip(bool rail_in_place_active,
                                           int uncollapsed_width_dip,
                                           int shell_width_dip,
                                           int resize_area_width_dip) {
  if (rail_in_place_active) {
    return uncollapsed_width_dip;
  }
  return shell_width_dip + resize_area_width_dip - 6;
}

// Whether the docked sidebar is eligible to claim the 8 DIP frame gap from
// MultiContentsView. Hovering blocks claiming the live gap (`ignore_hover =
// false`) for every user (including inactive/mainline), whereas the resting
// gap query (`ignore_hover = true`) preserves the docked gap while hovering
// so rail-in-place hover cards match settled pinned width.
constexpr bool IsDockedGapEligibleForLayout(bool is_expanded_settled,
                                            bool is_expanded_on_hover,
                                            bool ignore_hover) {
  return is_expanded_settled && (ignore_hover || !is_expanded_on_hover);
}

// Whether the docked expanded sidebar is settled for claiming the 8 DIP frame
// gap from MultiContentsView. Under rail-in-place, must stay false while
// `kPinningPending` so the webpage does not shift left by 8 DIP before UI
// settles and moves the page to the pinned inset.
constexpr bool IsRailInPlaceExpandedSettled(
    bool rail_in_place_active,
    bool is_expanded,
    bool has_chromium_motion,
    RailInPlaceMotionState motion_state) {
  if (!is_expanded || has_chromium_motion) {
    return false;
  }
  return !rail_in_place_active || motion_state == RailInPlaceMotionState::kIdle;
}

// Resize handle width reserved inside `VerticalTabStripRegionView` when
// rail-in-place is active (shared across macOS and Windows, zero platform
// forks):
// - Resting collapsed rail: 0.
// - Hover card, pinning/unpinning animation, and settled pinned: uses the
//   docked seam handle width `ComputeDockedSidebarHandleWidthDip(base, gap)`
//   (4 DIP when `resting_gap_dip == 8`, 5 DIP when `resting_gap_dip == 0`),
//   matching mainline's `seam_claimed` pinned surface width (`244 DIP` for
//   `uncollapsed_width = 240`, leaving an exact `4 DIP` gap to the web page at
//   `x = 248`) across all three states with zero handoff jump.
constexpr int ComputeRailInPlaceHandleWidthDip(
    bool rail_in_place_active,
    bool resting_collapsed_rail,
    bool rail_in_place_animating,
    int legacy_handle_width_dip,
    int base_handle_width_dip,
    int resting_gap_dip) {
  if (!rail_in_place_active) {
    return legacy_handle_width_dip;
  }
  if (resting_collapsed_rail && !rail_in_place_animating) {
    return 0;
  }
  return ComputeDockedSidebarHandleWidthDip(base_handle_width_dip,
                                            resting_gap_dip);
}

// Hide the resize handle view while an in-place transition is animating
// (`motion != kIdle`), keeping its slot reserved so the surface width stays
// invariant while eliminating any opaque-theme strip at the trailing edge.
constexpr bool ShouldShowRailInPlaceResizeArea(bool rail_in_place_active,
                                               bool resting_collapsed_rail,
                                               bool rail_in_place_animating,
                                               int handle_width_dip) {
  if (handle_width_dip <= 0) {
    return false;
  }
  if (rail_in_place_active &&
      (rail_in_place_animating || resting_collapsed_rail)) {
    return false;
  }
  return true;
}

// Snapshot `sidebarExpandedWidth` (DIP): prefers the actual laid-out expanded
// surface width recorded on `ZanShellView` (single source of truth across
// live drag and narrow-window clamping), falling back to
// `uncollapsed_width + resting_gap - docked_handle` before the first expanded
// layout or after a resting-gap change (e.g. split view toggle while in rail).
// Inactive path returns `uncollapsed_width_dip` unchanged.
constexpr int ComputeRailInPlaceExpandedSurfaceWidthDip(
    bool rail_in_place_active,
    int laid_out_expanded_surface_width_dip,
    int uncollapsed_width_dip,
    int base_handle_width_dip,
    int resting_gap_dip) {
  if (!rail_in_place_active) {
    return uncollapsed_width_dip;
  }
  if (laid_out_expanded_surface_width_dip > 0) {
    return laid_out_expanded_surface_width_dip;
  }
  const int safe_gap = resting_gap_dip > 0 ? resting_gap_dip : 0;
  const int handle =
      ComputeDockedSidebarHandleWidthDip(base_handle_width_dip, safe_gap);
  const int w = uncollapsed_width_dip + safe_gap - handle;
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

// Horizontal region origin for `VerticalTabStripRegionView`:
// on the left side, starts at `client_x_dip`; on the right side, aligns its
// trailing edge to `client_x_dip + client_width_dip`.
constexpr int ComputeRailInPlaceRegionXDip(bool right_side_active,
                                           int client_x_dip,
                                           int client_width_dip,
                                           int region_width_dip) {
  if (!right_side_active) {
    return client_x_dip;
  }
  const int safe_w = region_width_dip > 0 ? region_width_dip : 0;
  return client_x_dip + client_width_dip - safe_w;
}

// Full-window top toolbar span adjustment. When rail-in-place is active, the
// top toolbar spans the full browser window width regardless of whether the
// sidebar is on the left or right, pinned, or pushing the page aside.
struct TopToolbarSpanAdjustment {
  int outset_left_dip = 0;   // Added to top_container width and leading edge.
  int outset_right_dip = 0;  // Added to top_container width on trailing edge.
  int shift_left_dip = 0;    // Shifts top_container left without adding width.
};

constexpr TopToolbarSpanAdjustment ComputeTopToolbarSpanAdjustment(
    bool rail_in_place_active,
    bool right_side_active,
    int legacy_collapsed_adjustment_dip,
    int sidebar_reserved_inset_dip,
    int sidebar_push_dip) {
  if (!rail_in_place_active) {
    return {legacy_collapsed_adjustment_dip > 0 ? legacy_collapsed_adjustment_dip
                                                : 0,
            0, 0};
  }
  const int safe_inset =
      sidebar_reserved_inset_dip > 0 ? sidebar_reserved_inset_dip : 0;
  const int safe_push = sidebar_push_dip > 0 ? sidebar_push_dip : 0;
  if (right_side_active) {
    return {0, safe_inset, 0};
  }
  return {safe_inset, 0, safe_push};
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
// - Active: places the surface at x=0 (left side) or x=handle_width (right
//   side), y=0, width = region_width - handle_width, full region height.
constexpr SidebarShellLayout ComputeRailInPlaceShellLayout(
    bool rail_in_place_active,
    bool right_side_active,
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
  const int shell_x = right_side_active ? safe_handle : 0;
  return SidebarShellLayout{true, shell_x, 0, avail_w, region_height_dip};
}

// Resize handle x-coordinate inside `VerticalTabStripRegionView`:
// on the left side it sits at the trailing edge of `zan_shell` (`x = shell_x +
// shell_w`); on the right side it sits at the leading/page-facing edge (`x = 0`).
constexpr int ComputeRailInPlaceResizeAreaXDip(bool right_side_active,
                                               int shell_x_dip,
                                               int shell_w_dip) {
  return right_side_active ? 0 : (shell_x_dip + shell_w_dip);
}

// Target sidebar width (DIP) during a resize drag or keyboard resize:
// on the left side, positive `resize_amount_dip` widens; on the right side,
// negative `resize_amount_dip` (dragging left toward the page) widens.
constexpr int ComputeSidebarResizeTargetWidthDip(bool right_side_active,
                                                 int origin_width_dip,
                                                 int resize_amount_dip) {
  return origin_width_dip +
         (right_side_active ? -resize_amount_dip : resize_amount_dip);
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

// Under PDR-011, `trailingSeamInset` is invariant across every presentation
// state (resting rail, hover card, pinning/unpinning animation, settled
// pinned, and hidden) and equals mainline's docked trailing seam
// (`ComputeDockedSidebarTrailingSeamDip(base_handle, resting_gap)`, e.g. 9 DIP
// when resting_gap=8, 0 when resting_gap=0). Because UI renders a single
// unified sidebar tree laid out at expanded width, keeping `trailingSeamInset`
// constant prevents any row-width reflow on rail <-> hover <-> pinned
// transitions; shadow margin is handled separately via `shadowRoom` (PR 3).
// Inactive preserves legacy.
constexpr int ComputeRailInPlaceTrailingSeamInsetDip(
    bool rail_in_place_active,
    int default_trailing_seam_dip,
    int base_handle_width_dip,
    int resting_gap_dip) {
  if (!rail_in_place_active) {
    return default_trailing_seam_dip;
  }
  return ComputeDockedSidebarTrailingSeamDip(base_handle_width_dip,
                                             resting_gap_dip);
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_RAIL_IN_PLACE_POLICY_H_
