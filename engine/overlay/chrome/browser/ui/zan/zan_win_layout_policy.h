#ifndef CHROME_BROWSER_UI_ZAN_ZAN_WIN_LAYOUT_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_WIN_LAYOUT_POLICY_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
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

// Inner leading-edge hover trigger strip width (DIP) when the sidebar is hidden.
// Fullscreen omits the 6 DIP webpage inset and keeps a tight 4 DIP strip;
// maximized uses 6 DIP matching the exact non-content inset border
// (`multi_contents_view:arc_inset_layout`), so zero webpage pixels are overlapped;
// windowed keeps 10 DIP. All modes retain outer-border dwell slop (2 DIP
// maximized/fullscreen for subpixel/multi-monitor edge clamping, 4 DIP windowed
// for Win32 HTLEFT resize borders).
inline constexpr int kZanLeftEdgeHoverTriggerWidthFullscreenDip = 4;
inline constexpr int kZanLeftEdgeHoverTriggerWidthMaximizedDip = 6;
inline constexpr int kZanLeftEdgeHoverTriggerWidthWindowedDip = 10;
inline constexpr int kZanLeftEdgeHoverOuterSlopMaximizedDip = 2;
inline constexpr int kZanLeftEdgeHoverOuterSlopWindowedDip = 4;
// Zen compact-mode parity (`zen.view.compact.hover-hack-delay = 0ms`):
// reveal immediately on leading-edge touch (while still rejecting button-down
// drags so text selection / window resize never pops the flyout).
inline constexpr int kZanLeftEdgeHoverDwellMs = 0;
inline constexpr int kZanLeftEdgeHoverTriggerWidthDip =
    kZanLeftEdgeHoverTriggerWidthMaximizedDip;

// Zen compact-mode asymmetric flyout animation timing and outside-window
// keep-alive margins (`sidebar.inc.css` + `ZenCompactMode.mjs` /
// `ZenMouseTrackerWin.cpp`).
inline constexpr double kZanFlyoutRevealDurationMs = 250.0;
inline constexpr double kZanFlyoutHideDurationMs = 150.0;
inline constexpr int kZanFlyoutExitDebounceMs = 150;
inline constexpr int kZanFlyoutOutsideLeadingKeepAliveDip = 120;
inline constexpr int kZanFlyoutOutsideVerticalKeepAliveDip = 24;

// Floating card geometry for hover-expanded flyout sidebars (8 DIP margins on
// top, bottom, and leading edge + 12 DIP all-4-corner rounded floating card).
inline constexpr int kZanFlyoutVerticalInsetDip = 8;
inline constexpr int kZanFlyoutLeadingMarginDip = 8;
inline constexpr int kZanFlyoutMinCornerRadiusDip = 12;

inline int FlyoutCardVerticalInsetDip(int region_height_dip) {
  return (region_height_dip > 2 * kZanFlyoutVerticalInsetDip + 80)
             ? kZanFlyoutVerticalInsetDip
             : 0;
}

inline int FlyoutCardLeadingMarginDip(int target_width_dip) {
  return (target_width_dip > kZanFlyoutLeadingMarginDip + 160)
             ? kZanFlyoutLeadingMarginDip
             : 0;
}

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
  const int v_inset = FlyoutCardVerticalInsetDip(region_h);
  return cursor_x >= region_x && cursor_x < region_x + region_w &&
         cursor_y >= region_y + v_inset &&
         cursor_y < region_y + region_h - v_inset;
}

// Keep-alive hit test for hover-expanded flyout cards:
// - Always keeps alive inside the laid-out floating card rectangle.
// - Also covers the 8 DIP floating margin around the card (leading, top and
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
  // The card floats 8 DIP inside the window's leading, top and bottom edges.
  // That margin, out to the card's trailing edge, is part of the flyout; a
  // taller strip above it (e.g. the macOS traffic-light row) still collapses.
  const int v_inset =
      std::clamp(region_y + region_h - (card_y + card_h), 0,
                 kZanFlyoutVerticalInsetDip);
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

// Zen `_getCrossedEdge()` parity: when the mouse exits a windowed browser
// across its leading edge (fast flick past Win11's invisible left resize
// border), reveal the collapsed flyout immediately.
inline bool IsLeadingEdgeExitReveal(int x_dip,
                                    int y_dip,
                                    int view_width_dip,
                                    int view_height_dip,
                                    bool has_mouse_button_down,
                                    bool is_rtl,
                                    bool is_maximized_or_fullscreen) {
  if (has_mouse_button_down || is_maximized_or_fullscreen ||
      view_width_dip <= 0 || view_height_dip <= 0 ||
      y_dip < 0 || y_dip >= view_height_dip) {
    return false;
  }
  const int band = kZanLeftEdgeHoverTriggerWidthWindowedDip;
  // Zen `_getCrossedEdge()` checks ["top", "bottom", "left", "right"] in order,
  // so exiting within `band` DIP of top or bottom corners wins over leading edge.
  const int clamped_y = std::clamp(y_dip, 0, view_height_dip);
  if (clamped_y <= band || (view_height_dip - clamped_y) <= band) {
    return false;
  }
  if (is_rtl) {
    return x_dip >= view_width_dip - band;
  }
  return x_dip <= band;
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
  return {std::max(top_radius_dip, kZanFlyoutMinCornerRadiusDip),
          std::max(bottom_radius_dip, kZanFlyoutMinCornerRadiusDip)};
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
    int default_uncollapsed_width_dip,
    bool is_member,
    bool is_flying_out,
    bool is_animating_size,
    bool is_docking_flyout,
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
  // Docking an open flyout (pin) fills the region the same way while Chromium
  // animates it from the flyout band to the docked width (wider or narrower):
  // that sidebar is already on screen, and the slide-in below would throw its
  // leading content off the window edge until the region caught up.
  if (!is_flying_out && (!is_animating_size || is_docking_flyout)) {
    return SidebarShellLayout{true, 0, safe_top, avail_w, shell_h, 0, 0};
  }

  // Flyout targets a constant floating card width (`default_uncollapsed_width -
  // leading_margin`, e.g. 232 DIP inside Chromium's 240 DIP flyout band) so:
  // - resizing the docked sidebar wider never clips the flyout,
  // - width stays 100% constant during reveal/overshoot/hide (0 Pion reflow),
  // - at settled progress=1.0 (`avail_w == 240`), `slide_x == +8 DIP` gives a
  //   crisp 8 DIP leading floating margin (and +11 DIP at 1.1% spring peak).
  // Docked collapse/expand animates at the docked target width.
  const int flyout_margin =
      is_flying_out ? FlyoutCardLeadingMarginDip(default_uncollapsed_width_dip)
                    : 0;
  const int full_w =
      is_flying_out
          ? (default_uncollapsed_width_dip > flyout_margin
                 ? (default_uncollapsed_width_dip - flyout_margin)
                 : avail_w)
          : (((uncollapsed_width_dip > region_width_dip
                   ? uncollapsed_width_dip
                   : region_width_dip) -
              safe_resize_w) > avail_w
                 ? ((uncollapsed_width_dip > region_width_dip
                         ? uncollapsed_width_dip
                         : region_width_dip) -
                    safe_resize_w)
                 : avail_w);
  const int slide_x = avail_w - full_w;
  const int v_inset = is_flying_out ? FlyoutCardVerticalInsetDip(shell_h) : 0;
  const int final_y = safe_top + v_inset;
  const int final_h = shell_h - 2 * v_inset;
  const auto radii = FlyoutCardRadii(is_flying_out, flyout_top_radius_dip,
                                     flyout_bottom_radius_dip);
  return SidebarShellLayout{true, slide_x, final_y, full_w, final_h, radii.top,
                            radii.bottom};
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
                                        bool is_rtl,
                                        bool is_maximized_or_fullscreen = true,
                                        bool allow_outer_slop = false,
                                        bool is_fullscreen = false) {
  if (has_mouse_button_down || view_width_dip <= 0 || view_height_dip <= 0 ||
      y_dip < 0 || y_dip >= view_height_dip) {
    return false;
  }
  const int trigger_w =
      is_fullscreen
          ? kZanLeftEdgeHoverTriggerWidthFullscreenDip
          : (is_maximized_or_fullscreen
                 ? kZanLeftEdgeHoverTriggerWidthMaximizedDip
                 : kZanLeftEdgeHoverTriggerWidthWindowedDip);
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
                                     kZanLeftEdgeHoverTriggerWidthMaximizedDip,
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
    // Alt+Shift+Y (Vertical Tabs toggle), Alt+D (focus address bar).
    // Never intercept Alt+F4 (OS close) or plain Alt menu activation.
    if (shift && vk == 'Y') {
      return true;
    }
    if (!shift && vk == 'D') {
      return true;
    }
    return false;
  }
  if (ctrl && !alt) {
    if (!shift) {
      // Core Ctrl+<key> browser shortcuts; deliberately excludes clipboard/undo
      // & selection keys (A, C, V, X, Z, Y) so sidebar text inputs work natively.
      switch (vk) {
        case 'K':     // Command Palette / Focus Search
        case 'L':     // Address Bar / Location
        case 'T':     // New Tab
        case 'W':     // Close Tab
        case 'R':     // Reload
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
    // Function keys: F5 (Reload), F11 (Fullscreen), F12 (DevTools).
    return vk == 0x74 || vk == 0x7A || vk == 0x7B;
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

  void RecordForwardedDown(uint32_t vk) {
    for (size_t i = 0; i < count_; ++i) {
      if (keys_[i] == vk) {
        return;
      }
    }
    if (count_ < kMaxTrackedKeys) {
      keys_[count_++] = vk;
    } else {
      // Shift left to keep the most recently forwarded keys.
      for (size_t i = 1; i < kMaxTrackedKeys; ++i) {
        keys_[i - 1] = keys_[i];
      }
      keys_[kMaxTrackedKeys - 1] = vk;
    }
  }

  bool ConsumeForwardedUp(uint32_t vk) {
    for (size_t i = 0; i < count_; ++i) {
      if (keys_[i] == vk) {
        keys_[i] = keys_[--count_];
        return true;
      }
    }
    return false;
  }

  void Clear() { count_ = 0; }
  bool empty() const { return count_ == 0; }

 private:
  std::array<uint32_t, kMaxTrackedKeys> keys_{};
  size_t count_ = 0;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_WIN_LAYOUT_POLICY_H_
