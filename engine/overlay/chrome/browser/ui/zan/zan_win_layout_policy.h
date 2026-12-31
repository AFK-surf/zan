#ifndef CHROME_BROWSER_UI_ZAN_ZAN_WIN_LAYOUT_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_WIN_LAYOUT_POLICY_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "chrome/browser/ui/zan/zan_frame_spacing.h"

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

// A placeholder may hold the overlay open, never change the pin preference.
constexpr bool ShouldHoldEmptyTabFloatingSidebarLock(bool shell_enabled,
                                                    bool normal_window,
                                                    bool member_window,
                                                    bool fullscreen,
                                                    bool collapsed,
                                                    bool empty_placeholder) {
  return shell_enabled && normal_window && !member_window && !fullscreen &&
         collapsed && empty_placeholder;
}

// The normal and maximized reveal strip ends at the page's leading edge.
// Fullscreen has no page inset and uses a narrow in-page strip instead.
inline constexpr int kZanLeftEdgeHoverTriggerWidthFullscreenDip = 4;
inline constexpr int kZanLeftEdgeHoverOuterSlopMaximizedDip = 2;
inline constexpr int kZanLeftEdgeHoverOuterSlopWindowedDip = 4;
// Zen compact-mode parity (`zen.view.compact.hover-hack-delay = 0ms`):
// reveal immediately on leading-edge touch (while still rejecting button-down
// drags so text selection / window resize never pops the flyout).
inline constexpr int kZanLeftEdgeHoverDwellMs = 0;

// Zen compact-mode asymmetric flyout animation timing and outside-window
// keep-alive margins (`sidebar.inc.css` + `ZenCompactMode.mjs` /
// `ZenMouseTrackerWin.cpp`).
inline constexpr double kZanFlyoutRevealDurationMs = 250.0;
inline constexpr double kZanFlyoutHideDurationMs = 150.0;
inline constexpr int kZanFlyoutExitDebounceMs = 150;
inline constexpr int kZanFlyoutOutsideLeadingKeepAliveDip = 120;
inline constexpr int kZanFlyoutOutsideVerticalKeepAliveDip = 24;

inline constexpr int kZanFlyoutMinCornerRadiusDip = 12;

// Zen `sidebar.inc.css` damped-spring reveal curve sampled at Zen's exact
// upstream keyframes (t=0%->0, 10%->0.189, 20%->0.497, 30%->0.743,
// 50%->0.971, 73%->1.0109 ~1.1% gentle overshoot, 100%->1.0) using smooth
// cubic Hermite interpolation (C1 continuous, fast start, silky settle).
inline double EvaluateZenFlyoutRevealCurve(double t) {
  if (t <= 0.0) {
    return 0.0;
  }
  if (t >= 1.0) {
    return 1.0;
  }
  struct Keyframe {
    double x;
    double y;
    double m;  // C1 tangent dy/dx
  };
  static constexpr std::array<Keyframe, 7> kKeys = {{
      {0.00, 0.0000, 1.35},
      {0.10, 0.1890, 2.75},
      {0.20, 0.4970, 2.85},
      {0.30, 0.7430, 1.95},
      {0.50, 0.9710, 0.55},
      {0.73, 1.0109, 0.00},
      {1.00, 1.0000, 0.00},
  }};
  for (size_t i = 0; i + 1 < kKeys.size(); ++i) {
    if (t <= kKeys[i + 1].x) {
      const double h = kKeys[i + 1].x - kKeys[i].x;
      const double u = (t - kKeys[i].x) / h;
      const double u2 = u * u;
      const double u3 = u2 * u;
      const double h00 = 2.0 * u3 - 3.0 * u2 + 1.0;
      const double h10 = u3 - 2.0 * u2 + u;
      const double h01 = -2.0 * u3 + 3.0 * u2;
      const double h11 = u3 - u2;
      return h00 * kKeys[i].y + h10 * h * kKeys[i].m +
             h01 * kKeys[i + 1].y + h11 * h * kKeys[i + 1].m;
    }
  }
  return 1.0;
}

// Exact CSS `ease` (`cubic-bezier(0.25, 0.1, 0.25, 1.0)`) for Zen's crisp
// 150ms flyout hide transition.
inline double EvaluateZenFlyoutHideCurve(double t) {
  if (t <= 0.0) {
    return 0.0;
  }
  if (t >= 1.0) {
    return 1.0;
  }
  // Control points: P0=(0,0), P1=(0.25,0.1), P2=(0.25,1.0), P3=(1,1).
  auto sample_x = [](double s) {
    const double inv = 1.0 - s;
    return 3.0 * inv * inv * s * 0.25 + 3.0 * inv * s * s * 0.25 + s * s * s;
  };
  auto sample_dx = [](double s) {
    const double inv = 1.0 - s;
    return 3.0 * inv * inv * 0.25 + 6.0 * inv * s * 0.0 + 3.0 * s * s * 0.75;
  };
  auto sample_y = [](double s) {
    const double inv = 1.0 - s;
    return 3.0 * inv * inv * s * 0.1 + 3.0 * inv * s * s * 1.0 + s * s * s;
  };
  double s = t;
  for (int i = 0; i < 6; ++i) {
    const double err = sample_x(s) - t;
    const double d = sample_dx(s);
    if (std::fabs(d) < 1e-6) {
      break;
    }
    s = std::clamp(s - err / d, 0.0, 1.0);
  }
  return std::clamp(sample_y(s), 0.0, 1.0);
}

// Continuous asymmetric flyout progress evaluator supporting seamless mid-flight
// reversal (e.g. re-entering edge mid-collapse) with zero jump.
inline double EvaluateZenFlyoutTransition(double from_progress,
                                          bool expanding,
                                          double elapsed_ms) {
  const double safe_from = std::clamp(from_progress, 0.0, 1.05);
  const double safe_ms = elapsed_ms > 0.0 ? elapsed_ms : 0.0;
  if (expanding) {
    const double t = std::clamp(safe_ms / kZanFlyoutRevealDurationMs, 0.0, 1.0);
    const double curve = EvaluateZenFlyoutRevealCurve(t);
    return safe_from + (1.0 - safe_from) * curve;
  }
  const double t = std::clamp(safe_ms / kZanFlyoutHideDurationMs, 0.0, 1.0);
  const double ease = EvaluateZenFlyoutHideCurve(t);
  return safe_from * (1.0 - ease);
}

inline bool IsPointInsideFlyoutCard(int cursor_x,
                                    int cursor_y,
                                    int region_x,
                                    int region_y,
                                    int region_w,
                                    int region_h) {
  if (region_w <= 0 || region_h <= 0) {
    return false;
  }
  const int v_inset = kFlyoutWindowInsetDip;
  return cursor_x >= region_x && cursor_x < region_x + region_w &&
         cursor_y >= region_y + v_inset &&
         cursor_y < region_y + region_h - v_inset;
}

// Keep-alive hit test for hover-expanded flyout cards:
// - Always keeps alive inside the laid-out floating card rectangle.
// - Also covers the floating margin around the card (leading, top and
//   bottom, from the window edge to the card's trailing edge) so throwing the
//   pointer at a screen edge or corner (x = 0 or y = 0 when maximized) on the
//   way to a control in the card never collapses it. The margin above and
//   below is the card's actual inset from the bottom of the sidebar region
//   [region_y, region_y + region_h): a card laid out without a vertical inset
//   (short window) has none, with or without a caption strip above it.
// - In windowed mode while active, extends Zen's outside-leading-edge buffer
//   (120 DIP horizontal, 24 DIP vertical) so Win11's invisible DWM resize
//   border never drops hover.
inline bool IsPointInFlyoutKeepAliveZone(int cursor_x,
                                         int cursor_y,
                                         int card_x,
                                         int card_y,
                                         int card_w,
                                         int card_h,
                                         int region_y,
                                         int region_h,
                                         int window_x,
                                         int window_w,
                                         bool is_rtl,
                                         bool is_maximized_or_fullscreen,
                                         bool window_active) {
  if (card_w <= 0 || card_h <= 0) {
    return false;
  }
  const bool in_card = cursor_x >= card_x && cursor_x < card_x + card_w &&
                       cursor_y >= card_y && cursor_y < card_y + card_h;
  if (in_card) {
    return true;
  }
  if (!window_active || window_w <= 0) {
    return false;
  }
  const int win_right = window_x + window_w;
  // The card floats half a frame inset inside the window's leading, top and bottom edges.
  // That margin, out to the card's trailing edge, is part of the flyout; a
  // taller strip above it (e.g. the macOS traffic-light row) still collapses.
  const int v_inset =
      std::clamp(region_y + region_h - (card_y + card_h), 0,
                 kBorderlessFlyoutInsetDip);
  if (cursor_y >= card_y - v_inset && cursor_y < card_y + card_h + v_inset) {
    if (is_rtl ? (cursor_x >= card_x && cursor_x < win_right)
               : (cursor_x >= window_x && cursor_x < card_x + card_w)) {
      return true;
    }
  }
  // Outside the leading window edge, keep a Zen-style grace buffer so flicking
  // past the border does not prematurely collapse the flyout.
  const int outer_x = is_maximized_or_fullscreen
                          ? kZanLeftEdgeHoverOuterSlopMaximizedDip
                          : kZanFlyoutOutsideLeadingKeepAliveDip;
  const int outer_y = is_maximized_or_fullscreen
                          ? 0
                          : kZanFlyoutOutsideVerticalKeepAliveDip;
  if (cursor_y < card_y - outer_y || cursor_y >= card_y + card_h + outer_y) {
    return false;
  }
  if (is_rtl) {
    return cursor_x >= win_right && cursor_x < win_right + outer_x;
  }
  return cursor_x >= window_x - outer_x && cursor_x < window_x;
}

// Hover-expanded sidebars stay open for keyboard focus (e.g. resize grip,
// active inline text edit, or open transient sidebar menu/Zan Menu in Windows'
// ZanInvarTextureViewWin), but passive pointer focus left on the Windows Invar
// texture view after clicking a tab, Space, or sidebar button must not pin the
// flyout open once the pointer leaves.
inline constexpr bool ShouldKeepFlyoutOpenForFocusedView(
    bool region_contains_focus,
    bool focused_is_win_invar_texture,
    bool win_invar_has_active_text_input,
    bool sidebar_transient_open = false) {
  if (!region_contains_focus) {
    return false;
  }
  if (focused_is_win_invar_texture && !win_invar_has_active_text_input &&
      !sidebar_transient_open) {
    return false;
  }
  return true;
}

// Windows Invar texture view focusability follows effective drawn state:
// a first frame arriving while hidden leaves focus disabled until a later
// VisibilityChanged(drawn=true) resyncs event processing, and hiding disables
// focus again.
inline constexpr bool ShouldTextureViewAcceptKeyboardFocus(
    bool pointer_input_ready,
    bool is_drawn,
    bool has_text_input_support) {
  return pointer_input_ready && is_drawn && has_text_input_support;
}

// Zen `_getCrossedEdge()` parity: when the mouse exits a windowed browser
// across its leading edge (fast flick past Win11's invisible left resize
// border), reveal the collapsed flyout immediately.
inline bool IsLeadingEdgeExitReveal(int x_dip,
                                    int y_dip,
                                    int view_width_dip,
                                    int view_height_dip,
                                    bool has_mouse_button_down,
                                    bool is_rtl,
                                    bool is_maximized_or_fullscreen,
                                    int top_exclusion_dip = 0) {
  const int min_y = top_exclusion_dip > 0 ? top_exclusion_dip : 0;
  if (has_mouse_button_down || is_maximized_or_fullscreen ||
      view_width_dip <= 0 || view_height_dip <= 0 ||
      y_dip < min_y || y_dip >= view_height_dip) {
    return false;
  }
  // Zen `_getCrossedEdge()` checks ["top", "bottom", "left", "right"] in order,
  // so exiting within its 10 DIP corner tolerance wins over the leading edge.
  const int clamped_y = std::clamp(y_dip, 0, view_height_dip);
  constexpr int kCornerToleranceDip = 10;
  if (clamped_y <= kCornerToleranceDip ||
      view_height_dip - clamped_y <= kCornerToleranceDip) {
    return false;
  }
  if (is_rtl) {
    return x_dip >= view_width_dip - kPageFrameInsetDip;
  }
  return x_dip < kPageFrameInsetDip;
}

// Minimum interval (ms) between Win32 child-HWND input VSync pump kicks so
// high-polling mice/wheels keep 240Hz burst leases alive without redundant
// per-event tracker scans (well under kZanVsyncBurstDurationMs = 400 ms).
inline constexpr int64_t kZanInputVsyncKickThrottleMs = 100;

inline bool ShouldKickInputVsyncPump(int64_t last_kick_ms, int64_t now_ms) {
  return last_kick_ms < 0 || now_ms < last_kick_ms ||
         (now_ms - last_kick_ms) >= kZanInputVsyncKickThrottleMs;
}

inline bool IsVsyncKickInputMessage(uint32_t msg) {
  switch (msg) {
    case 0x0100u:  // WM_KEYDOWN
    case 0x0104u:  // WM_SYSKEYDOWN
    case 0x0200u:  // WM_MOUSEMOVE
    case 0x0201u:  // WM_LBUTTONDOWN
    case 0x0204u:  // WM_RBUTTONDOWN
    case 0x0207u:  // WM_MBUTTONDOWN
    case 0x020Au:  // WM_MOUSEWHEEL
    case 0x020Eu:  // WM_MOUSEHWHEEL
    case 0x0245u:  // WM_POINTERUPDATE
    case 0x0246u:  // WM_POINTERDOWN
    case 0x024Eu:  // WM_POINTERWHEEL
    case 0x024Fu:  // WM_POINTERHWHEEL
      return true;
    default:
      return false;
  }
}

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

inline TrailingCornerRadiiDip FlyoutCardRadii(bool floating,
                                             int top_radius_dip,
                                             int bottom_radius_dip) {
  if (!floating) {
    return {};
  }
  return {(std::max)(top_radius_dip, kZanFlyoutMinCornerRadiusDip),
          (std::max)(bottom_radius_dip, kZanFlyoutMinCornerRadiusDip)};
}

// Scales floating card corner radii smoothly from their full floating values
// (`dock_progress = 0`) down to 0 (`dock_progress = 1`) while a hover flyout
// docks into place, eliminating the single-frame corner snap when Pin is
// clicked.
inline TrailingCornerRadiiDip ComputeDockingFlyoutCornerRadii(
    int top_radius_dip,
    int bottom_radius_dip,
    double dock_progress) noexcept {
  const double remaining = 1.0 - std::clamp(dock_progress, 0.0, 1.0);
  if (remaining <= 0.0) {
    return {};
  }
  const auto base =
      FlyoutCardRadii(/*floating=*/true, top_radius_dip, bottom_radius_dip);
  return TrailingCornerRadiiDip{
      static_cast<int>(std::lround(static_cast<double>(base.top) * remaining)),
      static_cast<int>(
          std::lround(static_cast<double>(base.bottom) * remaining)),
  };
}

// Resolves the corner radii applied to ZanShellView's native/texture surface:
// - Floating: enforce at least kZanFlyoutMinCornerRadiusDip.
// - Docking from flyout: preserve the smoothly tapering radii (> 0) as given.
// - Docked/settled: 0 DIP.
inline TrailingCornerRadiiDip ResolveSidebarShellCornerRadii(
    bool flyout_layout_active,
    bool docking_flyout_active,
    int top_radius_dip,
    int bottom_radius_dip) noexcept {
  if (flyout_layout_active) {
    return FlyoutCardRadii(/*floating=*/true, top_radius_dip,
                           bottom_radius_dip);
  }
  if (docking_flyout_active) {
    return TrailingCornerRadiiDip{
        top_radius_dip > 0 ? top_radius_dip : 0,
        bottom_radius_dip > 0 ? bottom_radius_dip : 0,
    };
  }
  return {};
}

// The sidebar resize strip sits over the web page while floating OR while
// docking back from a hover flyout, and on translucent frames the window
// backdrop paints through it. Keep its background transparent in all of those
// states so no opaque vertical seam flashes during the pin animation.
inline constexpr bool ShouldResizeAreaUseTransparentBackground(
    bool is_translucent,
    bool flyout_layout_active,
    bool docking_flyout_active) noexcept {
  return is_translucent || flyout_layout_active || docking_flyout_active;
}

// During a hover-flyout-to-docked pin transition, hide the docked resize strip
// until the docking animation settles so it never flashes along the sliding
// sidebar's trailing edge.
inline constexpr bool ShouldHideResizeAreaDuringLayout(
    bool shell_enabled,
    bool docking_flyout_active) noexcept {
  return shell_enabled && docking_flyout_active;
}

// Keep the flyout drop shadow alive while hovering, collapsing from hover, or
// docking from hover (while hover width is still > 0) so ShadowFrameView fades
// out smoothly instead of snapping off on frame 1 of Pin.
inline constexpr bool ShouldShowFlyoutShadowDuringTransition(
    bool is_expanded_on_hover,
    bool is_collapsing_on_hover,
    bool is_expanding_from_hover,
    double expand_on_hover_width) noexcept {
  return is_expanded_on_hover || is_collapsing_on_hover ||
         (is_expanding_from_hover && expand_on_hover_width > 0.0);
}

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
    int flyout_extra_padding_dip,
    bool is_member,
    bool is_flying_out,
    bool is_animating_size,
    bool is_docking_flyout,
    int flyout_top_radius_dip,
    int flyout_bottom_radius_dip,
    int window_inset = kFlyoutWindowInsetDip) {
  const int safe_top = top_y_dip > 0 ? top_y_dip : 0;
  const int shell_h = region_height_dip - safe_top;
  if (is_member || region_width_dip <= 0 || shell_h <= 0 ||
      (is_flying_out && window_inset <= 0)) {
    return SidebarShellLayout{};
  }
  const int safe_resize_w = resize_area_width_dip > 0 ? resize_area_width_dip : 0;
  const int avail_w = region_width_dip - safe_resize_w;
  if (avail_w <= 0) {
    return {};
  }
  if (!is_flying_out && !is_animating_size) {
    return {true, 0, safe_top, avail_w, shell_h};
  }

  // The row has six more DIPs of padding only while the native card is drawn.
  // On pin, remove those DIPs together with the card, keeping the row stationary.
  const int base_w = std::max(1, uncollapsed_width_dip - safe_resize_w);
  int full_w = std::max(base_w, avail_w);
  int slide_x = avail_w - full_w;
  if (is_flying_out) {
    full_w = base_w + flyout_extra_padding_dip;
    slide_x = avail_w - full_w;
  } else if (is_docking_flyout) {
    full_w = base_w;
    const int margin = window_inset;
    const int decoration = margin + flyout_extra_padding_dip;
    const int remaining = std::clamp(region_width_dip - uncollapsed_width_dip, 0, decoration);
    slide_x = region_width_dip < uncollapsed_width_dip ? avail_w - full_w :
        (decoration > 0 ? (margin * remaining + decoration / 2) / decoration : 0);
  }
  const int v_inset = is_flying_out ? window_inset : 0;
  const int final_y = safe_top + v_inset;
  const int final_h = shell_h - 2 * v_inset;
  if (final_h <= 0) {
    return {};
  }
  const auto radii = FlyoutCardRadii(is_flying_out, flyout_top_radius_dip,
                                     flyout_bottom_radius_dip);
  return SidebarShellLayout{true, slide_x, final_y, full_w, final_h, radii.top,
                            radii.bottom};
}

// Width (DIP) of the docked left Arc resize strip hugging the web card when
// the 8 DIP frame gap is claimed by VerticalTabStripRegionView. Keeping
// ZanShellView strictly left of this strip (`shell_w = region_w - 4`) prevents
// the native Invar view (NSView / HWND) from covering Views' ResizeArea while
// placing the 3 DIP scrollbar thumb at `[card_left - 7, card_left - 4]` (4 DIP
// clear of the card, Arc parity).
inline constexpr int kZanClaimedSeamResizeAreaWidthDip = 4;

// Whether the docked left Arc sidebar claims the 8 DIP frame gap beside the
// page card (web page, empty placeholder card or nearest Split View pane) so its Invar surface reaches
// `[0, card_left - 4)` and draws the tab list scrollbar inside the gap (Arc
// parity). The claimed gap is extra layout width on VerticalTabStripRegionView
// (removed from MultiContentsView's leading inset) and never enters saved user
// width (`uncollapsed_width`), min/max sidebar width, or window minimum-width
// policy.
inline constexpr int ComputeDockedSidebarClaimedGapDip(
    bool zan_inset,
    bool is_member,
    bool is_expanded_settled,
    bool has_side_panel,
    bool drop_target_visible) {
  if (!zan_inset || is_member || !is_expanded_settled || has_side_panel ||
      drop_target_visible) {
    return 0;
  }
  return kPageFrameInsetDip;
}

// MultiContentsView's own gap (DIP) at one side of its card, or of the Split
// View panes: none on the sidebar's side once the sidebar has claimed it.
inline constexpr int ComputeCardSideInsetDip(int inset_dip,
                                             int claimed_gap_dip,
                                             bool sidebar_side) {
  return claimed_gap_dip > 0 && sidebar_side ? 0 : inset_dip;
}

// Width (DIP) of VerticalTabStripRegionView's resize strip. When the 8 DIP
// frame gap is claimed, the strip narrows from 5 DIP to 4 DIP beside the web
// card and remains outside ZanShellView (zero overlap with the native view).
inline constexpr int ComputeDockedSidebarHandleWidthDip(
    int default_handle_width_dip,
    int claimed_gap_dip) {
  if (claimed_gap_dip > 0 && default_handle_width_dip > 0) {
    return kZanClaimedSeamResizeAreaWidthDip;
  }
  return default_handle_width_dip > 0 ? default_handle_width_dip : 0;
}

// Target hit-target width (DIP) for the sidebar resize handle in docked
// seam-claimed and floating modes: covers the full 8 DIP visual seam between
// tab rows and the web card without encroaching onto the web card
// (`ComputeDockedSidebarContentOverlapDip == 0`).
inline constexpr int kZanSidebarResizeTargetWidthDip = kPageFrameInsetDip;

// Extra hit-target width (DIP) reclaimed inward from ZanShellView's blank
// page-facing edge via pointer passthrough so the total resize hit zone
// reaches `kZanSidebarResizeTargetWidthDip` (8 DIP):
// - Docked seam-claimed (4 DIP outer strip): 4 DIP inward -> 8 DIP total.
// - Rail-in-place floating (4 DIP outer strip): 4 DIP inward -> 8 DIP total.
// - Legacy floating (5 DIP outer strip): 3 DIP inward -> 8 DIP total.
// - Docked unclaimed (5 DIP strip + 8 DIP MCV gap = 13 DIP) or hidden: 0.
inline constexpr int ComputeSidebarResizeInnerPassthroughDip(
    int outer_handle_width_dip,
    bool allow_inward_extension) noexcept {
  if (!allow_inward_extension || outer_handle_width_dip <= 0 ||
      outer_handle_width_dip >= kZanSidebarResizeTargetWidthDip) {
    return 0;
  }
  return kZanSidebarResizeTargetWidthDip - outer_handle_width_dip;
}

struct SidebarResizeAreaGeometry {
  int x = 0;                 // ResizeArea x inside VerticalTabStripRegionView.
  int width = 0;             // Total hit-target width (outer + inner).
  int outer_width = 0;       // Uncovered page-facing strip width (4 or 5 DIP).
  int inner_passthrough = 0; // Width overlapped with ZanShellView (0, 3, or 4 DIP).
  int visual_x_in_area = 0;  // Local x of the uncovered outer strip inside ResizeArea.
};

// Computes ResizeArea's hit-target bounds and its uncovered visual sub-band
// from the uncovered outer strip `[outer_x_dip, outer_x_dip + outer_width_dip)`.
// Left sidebar (`!trailing_side`) extends inward to the left; right sidebar
// (`trailing_side`) extends inward to the right.
inline constexpr SidebarResizeAreaGeometry ComputeSidebarResizeAreaGeometry(
    int outer_x_dip,
    int outer_width_dip,
    bool trailing_side,
    bool allow_inward_extension) noexcept {
  const int safe_outer = outer_width_dip > 0 ? outer_width_dip : 0;
  if (safe_outer <= 0) {
    return {};
  }
  const int inner = ComputeSidebarResizeInnerPassthroughDip(
      safe_outer, allow_inward_extension);
  const int total_w = safe_outer + inner;
  const int x = trailing_side ? outer_x_dip : (outer_x_dip - inner);
  const int visual_x = trailing_side ? 0 : inner;
  return SidebarResizeAreaGeometry{x, total_w, safe_outer, inner, visual_x};
}

// Effective horizontal overlap (DIP) between the docked vertical tab strip and
// MultiContentsView. Upstream Chromium returns 1 DIP on fractional Windows/Linux
// scaling (`GetVerticalTabStripContentOverlap()`) beside a zero-gutter web pane.
// When Zan's docked sidebar claims the 8 DIP frame gap (`claimed_gap_dip > 0`),
// MultiContentsView has 0 DIP inset on that side and `resize_area_` sits above
// MultiContentsView in Z-order painting an opaque frame background + the 4 DIP
// `ZanCardSideShadowView` (`kZanInsetPieceGrid`): overlapping by 1 DIP causes
// `resize_area_` to paint over the card's leading 1 DIP (1-2 physical px) and
// trims `ZanCardSideShadowView` off the 4-DIP pixel grid, opening a 1-2 px
// unshadowed seam at 125% / 150%-even / 175% DPI. Returning 0 when the gap is
// claimed keeps `resize_area_` (`[W-4, W)`) and `MultiContentsView` (`[W, ...)`)
// flush on the exact same snapped pixel boundary at every scale and width.
inline constexpr int ComputeDockedSidebarContentOverlapDip(
    int upstream_overlap_dip,
    int claimed_gap_dip) {
  if (claimed_gap_dip > 0) {
    return 0;
  }
  return upstream_overlap_dip > 0 ? upstream_overlap_dip : 0;
}

// How many DIPs the docked sidebar Invar surface extends past the row area
// when the gap is claimed (`claimed_gap + (default_handle - claimed_handle)`,
// e.g. 8 + (5 - 4) = 9 DIP); 0 otherwise.
inline constexpr int ComputeDockedSidebarTrailingSeamDip(
    int default_handle_width_dip,
    int claimed_gap_dip) {
  if (claimed_gap_dip <= 0) {
    return 0;
  }
  const int base_handle =
      default_handle_width_dip > 0 ? default_handle_width_dip : 0;
  const int active_handle =
      ComputeDockedSidebarHandleWidthDip(base_handle, claimed_gap_dip);
  const int seam = claimed_gap_dip + (base_handle - active_handle);
  return seam > 0 ? seam : 0;
}

// How far into the claimed seam the docked rows reach: SIDEBAR_SEAM_REACH in
// ui/packages/zan_shell/src/model.pion. What is left of the seam stays blank.
inline constexpr int kDockedRowSeamReachDip = 7;

// How much of `resting_seam_dip` the sidebar covers while it slides between
// docked and collapsed: all of it, so its rows are as wide as at rest. Only a
// pinned floating card, whose rows are narrower, grows into it with
// `dock_progress`. That card's leading edge also travels back from `from_x_dip`,
// where the pin found it, to the window's; the growth makes up for that, so the
// rows' trailing edge only ever moves out.
inline int ComputeSlidingSidebarSeamDip(int resting_seam_dip,
                                        double dock_progress,
                                        int from_x_dip,
                                        int shell_x_dip) {
  if (resting_seam_dip <= 0) {
    return 0;
  }
  if (dock_progress >= 1.0) {
    return resting_seam_dip;
  }
  const double progress = (std::max)(0.0, dock_progress);
  const int reach = (std::min)(resting_seam_dip, kDockedRowSeamReachDip);
  const int from = std::clamp(from_x_dip, 0, reach);
  return from - std::clamp(shell_x_dip, 0, from) +
         static_cast<int>((reach - from) * progress + 0.5);
}

// Occupied docked width reported to overlay surfaces (Command Bar / Omnibox /
// Tab Search) and the Top Address Toolbar. Collapsed 0-DIP hidden states occupy
// 0 DIP, whereas an active 52-DIP collapsed icon rail occupies its real width
// so overlays center over the web page and the top toolbar omits its fold icon.
inline int OccupiedSidebarWidthDip(bool is_collapsed,
                                   int uncollapsed_width_dip,
                                   int collapsed_width_dip = 0) {
  if (is_collapsed) {
    return collapsed_width_dip > 0 ? collapsed_width_dip : 0;
  }
  return uncollapsed_width_dip > 0 ? uncollapsed_width_dip : 0;
}

inline bool IsPointInLeadingEdgeTrigger(int x_dip,
                                        int y_dip,
                                        int view_width_dip,
                                        int view_height_dip,
                                        bool has_mouse_button_down,
                                        bool is_rtl,
                                        bool is_maximized_or_fullscreen = true,
                                        bool allow_outer_slop = false,
                                        bool is_fullscreen = false,
                                        int top_exclusion_dip = 0) {
  const int min_y = top_exclusion_dip > 0 ? top_exclusion_dip : 0;
  if (has_mouse_button_down || view_width_dip <= 0 || view_height_dip <= 0 ||
      y_dip < min_y || y_dip >= view_height_dip) {
    return false;
  }
  const int trigger_w =
      is_fullscreen ? kZanLeftEdgeHoverTriggerWidthFullscreenDip : kPageFrameInsetDip;
  const int effective_w =
      trigger_w < view_width_dip ? trigger_w : view_width_dip;
  const int outer_slop =
      allow_outer_slop
          ? (is_maximized_or_fullscreen ? kZanLeftEdgeHoverOuterSlopMaximizedDip
                                        : kZanLeftEdgeHoverOuterSlopWindowedDip)
          : 0;
  if (is_rtl) {
    return x_dip >= view_width_dip - effective_w &&
           x_dip < view_width_dip + outer_slop;
  }
  return x_dip >= -outer_slop && x_dip < effective_w;
}

inline bool IsPointInLeftEdgeTrigger(int x_dip,
                                     int y_dip,
                                     int view_height_dip,
                                     bool has_mouse_button_down) {
  return IsPointInLeadingEdgeTrigger(x_dip, y_dip,
                                     kPageFrameInsetDip,
                                     view_height_dip, has_mouse_button_down,
                                     /*is_rtl=*/false,
                                     /*is_maximized_or_fullscreen=*/true,
                                     /*allow_outer_slop=*/false);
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

  // Invalidates only the deduplication baseline when a full snapshot is sent
  // outside ShouldPush() (e.g. PopupClosed), preserving pending_coalesced so
  // an armed coalesced timer still flushes and is never falsely deduped.
  void InvalidateLastPushed() { last_pushed_json.clear(); }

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

// Pure decision policy for synchronously presenting a Windows hover-flyout
// child HWND via `zan_invar_present_now(surface_id)` on its hidden -> visible
// transition, strictly outside `OnComposed()`, re-entrant `present_now()`, and
// `PositionChildHwnd()`'s `in_flight` serializer.
struct FlyoutPresentNowDecisionInput {
  bool flyout_active = false;
  bool using_texture_host = false;
  bool host_drawn_and_non_empty = false;
  bool parent_visible_and_not_iconic = false;
  bool child_currently_visible = false;
  bool has_surface_id = false;
  bool has_present_now_fn = false;
  bool in_composed = false;
  bool in_present_now = false;
  bool hwnd_sync_in_flight = false;
};

enum class FlyoutPresentNowSkipReason {
  kPresentNow,
  kNotFlyout,
  kUsingTextureHost,
  kHostNotDrawnOrEmpty,
  kParentHiddenOrIconic,
  kAlreadyVisible,
  kNoSurfaceId,
  kMissingPresentNowExport,
  kInComposed,
  kReentrantPresentNow,
  kHwndSyncInFlight,
};

inline FlyoutPresentNowSkipReason DecideFlyoutPresentNow(
    const FlyoutPresentNowDecisionInput& in) {
  if (!in.flyout_active) {
    return FlyoutPresentNowSkipReason::kNotFlyout;
  }
  if (in.using_texture_host) {
    return FlyoutPresentNowSkipReason::kUsingTextureHost;
  }
  if (!in.host_drawn_and_non_empty) {
    return FlyoutPresentNowSkipReason::kHostNotDrawnOrEmpty;
  }
  if (!in.parent_visible_and_not_iconic) {
    return FlyoutPresentNowSkipReason::kParentHiddenOrIconic;
  }
  if (in.child_currently_visible) {
    return FlyoutPresentNowSkipReason::kAlreadyVisible;
  }
  if (!in.has_surface_id) {
    return FlyoutPresentNowSkipReason::kNoSurfaceId;
  }
  if (!in.has_present_now_fn) {
    return FlyoutPresentNowSkipReason::kMissingPresentNowExport;
  }
  if (in.in_composed) {
    return FlyoutPresentNowSkipReason::kInComposed;
  }
  if (in.in_present_now) {
    return FlyoutPresentNowSkipReason::kReentrantPresentNow;
  }
  if (in.hwnd_sync_in_flight) {
    return FlyoutPresentNowSkipReason::kHwndSyncInFlight;
  }
  return FlyoutPresentNowSkipReason::kPresentNow;
}

inline bool ShouldPresentFlyoutBeforeShow(
    const FlyoutPresentNowDecisionInput& in) {
  return DecideFlyoutPresentNow(in) == FlyoutPresentNowSkipReason::kPresentNow;
}

// Pure decision policy for 0-VBlank atomic popup reveal:
// Only skip root cloak (`set_root_cloaked`) and pass
// `ZAN_INVAR_PRESENT_NO_DWM_FLUSH` when BOTH `clear_visual` and
// `present_now_ex` are exported AND this surface's visual is guaranteed empty
// (newly created or cleared on hide). Otherwise fall back to root cloak +
// synchronous present (or `tick()`).
enum class WinPopupPresentMode {
  kZeroVblankNoCloak,
  kCloakWithPresentNow,
  kCloakWithTickFallback,
};

struct WinPopupPresentInput {
  bool visual_is_clean = false;
  bool has_clear_visual = false;
  bool has_present_now_ex = false;
  bool has_present_now = false;
};

inline WinPopupPresentMode DecideWinPopupPresentMode(
    const WinPopupPresentInput& in) {
  if (in.visual_is_clean && in.has_clear_visual && in.has_present_now_ex) {
    return WinPopupPresentMode::kZeroVblankNoCloak;
  }
  if (in.has_present_now) {
    return WinPopupPresentMode::kCloakWithPresentNow;
  }
  return WinPopupPresentMode::kCloakWithTickFallback;
}

// Export selection for the Windows hover-flyout pre-show synchronous present.
enum class WinFlyoutPresentExport {
  kNone,
  kPresentNowExNoDwmFlush,
  kPresentNowLegacy,
};

inline WinFlyoutPresentExport ChooseFlyoutPresentExport(
    bool visual_is_clean,
    bool has_clear_visual,
    bool has_present_now_ex,
    bool has_present_now) {
  if (visual_is_clean && has_clear_visual && has_present_now_ex) {
    return WinFlyoutPresentExport::kPresentNowExNoDwmFlush;
  }
  if (has_present_now) {
    return WinFlyoutPresentExport::kPresentNowLegacy;
  }
  return WinFlyoutPresentExport::kNone;
}

// Whether `ZanInvarSidebar::OnHostBoundsChanged()` should clear the DComp
// visual right after hiding a visible non-texture flyout child HWND.
// Requires re-probing post-sync state so a re-entrant show, active in_flight
// serializer, or docked-mode hide can never clear a visible/docked visual.
struct FlyoutClearVisualInput {
  bool using_texture_host = false;
  bool child_was_visible = false;
  bool post_child_visible = false;
  bool post_host_drawn_and_non_empty = false;
  bool post_hwnd_sync_in_flight = false;
  bool in_composed = false;
  bool flyout_active = false;
  bool has_clear_visual = false;
  bool has_surface_id = false;
};

inline bool ShouldClearFlyoutVisualAfterHide(const FlyoutClearVisualInput& in) {
  return !in.using_texture_host && in.child_was_visible &&
         !in.post_child_visible && !in.post_host_drawn_and_non_empty &&
         !in.post_hwnd_sync_in_flight && !in.in_composed && in.flyout_active &&
         in.has_clear_visual && in.has_surface_id;
}

// Pure classifier deciding whether a Win32 keydown arriving on a focused Zan
// sidebar child HWND should be forwarded to the parent Chromium BrowserView
// HWND so global browser shortcuts keep working while inline text editing,
// clipboard/undo, IME, Escape, Enter, and European AltGr stay strictly local.
inline bool ShouldForwardChildHwndKeyToParent(uint32_t vk,
                                              bool ctrl,
                                              bool alt,
                                              bool shift,
                                              bool is_syskey) {
  // Never steal European AltGr (Ctrl+Alt) printable combinations.
  if (ctrl && alt) {
    return false;
  }
  if (is_syskey || (alt && !ctrl)) {
    // Alt+Shift+Y (Vertical Tabs toggle), Alt+D (focus address bar), Alt+F /
    // Alt+E (the Zan Menu). Never intercept Alt+F4 (OS close) or plain Alt
    // menu activation.
    if (shift && vk == 'Y') {
      return true;
    }
    if (!shift && (vk == 'D' || vk == 'F' || vk == 'E')) {
      return true;
    }
    // F10 alone (a WM_SYSKEYDOWN without Alt): the Zan Menu. Shift+F10 stays
    // the sidebar's own context-menu key.
    if (!alt && !shift && vk == 0x79) {
      return true;
    }
    return false;
  }
  if (ctrl && !alt) {
    if (!shift) {
      // Core Ctrl+<key> browser shortcuts; deliberately excludes clipboard/undo
      // & selection keys (A, C, V, X, Z, Y) so sidebar text inputs work natively.
      switch (vk) {
        case 'L':     // Address Bar / Location
        case 'N':     // New Window
        case 'T':     // New Tab
        case 'W':     // Close Tab
        case 'R':     // Reload
        case 0x74:    // VK_F5 (Ctrl+F5 Hard Reload)
        case 'F':     // Find in Page
        case 'S':     // Save Page
        case 0xBC:    // VK_OEM_COMMA (Ctrl+, Settings)
        case 0xBB:    // VK_OEM_PLUS (Ctrl+= Zoom In)
        case 0xBD:    // VK_OEM_MINUS (Ctrl+- Zoom Out)
        case 0x09:    // VK_TAB (Ctrl+Tab Next Tab)
        case '0':     // Zoom Reset
        case '1':
        case '2':
        case '3':
        case '4':
        case '5':
        case '6':
        case '7':
        case '8':
        case '9':
          return true;
        default:
          return false;
      }
    }
    // Ctrl+Shift+<key>:
    switch (vk) {
      case 'C':     // Quick Copy Current URL (Ctrl+Shift+C)
      case 'S':     // Toggle Sidebar (bound in BrowserView::LoadAccelerators)
      case 'A':     // Tab Search
      case 'T':     // Reopen Closed Tab
      case 'I':     // DevTools
      case 'B':     // Bookmarks Bar
      case 'N':     // Incognito Window
      case 0xBB:    // VK_OEM_PLUS (Ctrl+Shift+= US Zoom In)
      case 0x09:    // VK_TAB (Ctrl+Shift+Tab Previous Tab)
        return true;
      default:
        return false;
    }
  }
  if (!ctrl && !alt && !shift) {
    // Function keys: F5 (Reload), F10 (the Zan Menu), F11 (Fullscreen),
    // F12 (DevTools).
    return vk == 0x74 || vk == 0x79 || vk == 0x7A || vk == 0x7B;
  }
  return false;
}

// Tracks virtual keys whose WM_KEYDOWN/WM_SYSKEYDOWN was forwarded from a
// Win32 sidebar child HWND to the parent browser HWND so their matching
// WM_KEYUP/WM_SYSKEYUP is also forwarded (even if modifier keys were released
// first). Without paired keyups, Chromium M159's ui::KeyEvent::IsRepeated()
// synthesizes EF_IS_REPEAT on a quick second press within 2 seconds.
class ForwardedChildKeyTracker {
 public:
  static constexpr size_t kMaxTrackedKeys = 8;

  void RecordForwardedDown(uint32_t vk, uintptr_t target) {
    for (size_t i = 0; i < count_; ++i) {
      if (keys_[i].vk == vk) {
        return;
      }
    }
    if (count_ < kMaxTrackedKeys) {
      keys_[count_++] = {vk, target};
    } else {
      // Shift left to keep the most recently forwarded keys.
      for (size_t i = 1; i < kMaxTrackedKeys; ++i) {
        keys_[i - 1] = keys_[i];
      }
      keys_[kMaxTrackedKeys - 1] = {vk, target};
    }
  }

  uintptr_t ConsumeForwardedUp(uint32_t vk) {
    for (size_t i = 0; i < count_; ++i) {
      if (keys_[i].vk == vk) {
        const uintptr_t target = keys_[i].target;
        keys_[i] = keys_[--count_];
        return target;
      }
    }
    return 0;
  }

  void KeepTarget(uintptr_t target) {
    size_t kept = 0;
    for (size_t i = 0; i < count_; ++i) {
      if (keys_[i].target == target)
        keys_[kept++] = keys_[i];
    }
    count_ = kept;
  }

  void Clear() { count_ = 0; }
  bool empty() const { return count_ == 0; }

 private:
  struct Key {
    uint32_t vk;
    uintptr_t target;
  };
  std::array<Key, kMaxTrackedKeys> keys_{};
  size_t count_ = 0;
};

// Returns true for Win32 client mouse-button press / double-click and pointer
// down messages that should reclaim Win32 keyboard focus for the receiving
// host HWND when a sibling or ancestor HWND in the same active root window
// still holds ::GetFocus().
inline constexpr bool IsWinMouseOrPointerDownMessage(unsigned int message) {
  // WM_LBUTTONDOWN (0x0201), WM_LBUTTONDBLCLK (0x0203),
  // WM_RBUTTONDOWN (0x0204), WM_RBUTTONDBLCLK (0x0206),
  // WM_MBUTTONDOWN (0x0207), WM_MBUTTONDBLCLK (0x0209),
  // WM_XBUTTONDOWN (0x020B), WM_XBUTTONDBLCLK (0x020D),
  // WM_POINTERDOWN (0x0246).
  return message == 0x0201u || message == 0x0203u || message == 0x0204u ||
         message == 0x0206u || message == 0x0207u || message == 0x0209u ||
         message == 0x020Bu || message == 0x020Du || message == 0x0246u;
}

// Decides whether an active browser/member host HWND should call ::SetFocus(host)
// to reclaim Win32 keyboard focus after an embedded WS_CHILD (e.g. Invar top
// toolbar, split header, legacy sidebar) or Route D host HWND held ::GetFocus()
// while Aura/Views focus remained inside the target window.
inline constexpr bool ShouldReclaimWinHostFocusOnInput(
    bool host_valid,
    bool host_enabled,
    bool root_matches_active,
    bool focused_equals_host,
    bool focused_null_or_same_root) {
  return host_valid && host_enabled && root_matches_active &&
         !focused_equals_host && focused_null_or_same_root;
}

// After reclaiming Win32 host HWND focus, only fall back to WebContents::Focus
// when Views focus was lost (nullptr) or remains on a passive Windows Invar
// view (no active inline text input / popover). Any other legitimate focused
// Views control (e.g. docked DevTools, Find Bar, Omnibox, already-focused
// WebView) must be preserved so Chromium's RestoreFocus() is never clobbered.
inline constexpr bool ShouldFallbackToActiveWebContentsAfterReclaim(
    bool has_focused_view,
    bool focused_is_passive_win_invar) {
  return !has_focused_view || focused_is_passive_win_invar;
}

// Overlay invokes that commit a page navigation or tab selection and must hand
// keyboard focus back to the active WebContents when the overlay hides. Cancel
// / query / non-navigation invokes (e.g. Escape -> overlayClose) return false
// so FocusManager restores whatever view had focus before the overlay opened.
inline constexpr bool OverlayInvokeCommitsNavigation(std::string_view method) {
  return method == "navigate" || method == "createTab" ||
         method == "activateTab" || method == "restoreArchivedTab";
}

// Whether VerticalTabStripRegionView should suppress Chromium's native vertical
// tab strip subviews in favor of Zan's GPU sidebar. Member browsers always
// suppress their own native tabs inside the host viewport; normal windows
// suppress native tabs only while ZanShellView holds an active Invar sidebar
// and has not fallen back to native chrome.
inline constexpr bool ShouldZanShellReplaceNativeTabs(
    bool is_member_browser,
    bool has_shell_view,
    bool has_active_sidebar,
    bool needs_fallback_toolbar) {
  if (is_member_browser) {
    return true;
  }
  return has_shell_view && has_active_sidebar && !needs_fallback_toolbar;
}

struct ShellHostLocalRect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;

  constexpr bool IsEmpty() const { return width <= 0 || height <= 0; }
  constexpr bool operator==(const ShellHostLocalRect&) const = default;
};

// ZanShellView is mounted inside VerticalTabStripRegionView (FlexLayout) with
// views::kViewIgnoredByLayoutKey = true, and LayoutZanSidebar mutates its
// bounds inside DoPostLayoutVisualAdjustments() while invisible (e.g. 0-DIP
// collapsed -> hover flyout calls SetBoundsRect(flyout_rect) while
// !GetVisible(), then SetVisible(true), followed by origin-only slide frames
// where size_changed is false). Because Chromium View::BoundsChanged skips
// DeprecatedLayoutImmediately() while invisible or on origin-only moves and
// FlexLayout skips kViewIgnoredByLayoutKey children on SetVisible(true),
// ZanShellView must synchronize invar_host_'s local bounds in Layout(),
// OnBoundsChanged(), and VisibilityChanged() before OnHostBoundsChanged().
inline constexpr bool ShouldSyncShellInvarHostBounds(
    const ShellHostLocalRect& current_host_bounds,
    const ShellHostLocalRect& shell_contents_bounds) {
  return current_host_bounds != shell_contents_bounds;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_WIN_LAYOUT_POLICY_H_
