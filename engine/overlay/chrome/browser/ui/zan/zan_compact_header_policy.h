#ifndef CHROME_BROWSER_UI_ZAN_ZAN_COMPACT_HEADER_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_COMPACT_HEADER_POLICY_H_

#include "chrome/browser/ui/zan/zan_frame_spacing.h"

namespace zan {

inline constexpr int kZanCompactHeaderViewId = 0x5A414E43;

struct CompactHeaderRect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;

  constexpr int right() const { return x + width; }
  constexpr int bottom() const { return y + height; }
  constexpr bool IsEmpty() const { return width <= 0 || height <= 0; }
  constexpr bool Contains(int px, int py) const {
    return !IsEmpty() && px >= x && px < right() && py >= y && py < bottom();
  }
  constexpr bool operator==(const CompactHeaderRect&) const = default;
};

inline constexpr int kZanCompactIdleHeightDip = kPageFrameInsetDip;
inline constexpr int kZanCompactOpenHeightDip = 34;
inline constexpr int kZanCompactCurtainTravelDip =
    kZanCompactOpenHeightDip - kZanCompactIdleHeightDip;

inline constexpr int kZanCompactRevealDelayMs = 200;
inline constexpr int kZanCompactHideDelayMs = 200;
inline constexpr int kZanCompactAnimDurationMs = 150;

inline constexpr int kZanCompactOvershootTopDip = 150;
inline constexpr int kZanCompactOvershootHorizontalSlopDip = 7;
inline constexpr int kZanCompactHideHysteresisDip = 6;
inline constexpr int kZanCompactTouchRevealHeightDip = 16;

inline constexpr int kZanSnapFlyoutLeftReachDip = 240;
inline constexpr int kZanSnapFlyoutRightReachDip = 40;
inline constexpr int kZanSnapFlyoutHeightDip = 260;

enum class CompactTopbarState {
  kHidden,
  kRevealPending,
  kRevealing,
  kVisible,
  kHidePending,
  kHiding,
};

enum class CompactRevealSource {
  kNone,
  kHover,
  kKeyboard,
  kTouch,
};

inline constexpr bool ShouldRunCompactHoverExitWatchdog(CompactRevealSource s) {
  return s == CompactRevealSource::kHover;
}

inline constexpr bool IsCompactTopbarButtonsInteractive(CompactTopbarState s) {
  return s == CompactTopbarState::kRevealing || s == CompactTopbarState::kVisible;
}

inline constexpr bool IsCompactTopbarAnimating(CompactTopbarState s) {
  return s == CompactTopbarState::kRevealing || s == CompactTopbarState::kHiding;
}

inline constexpr bool IsCompactTopbarShownOrPendingHide(CompactTopbarState s) {
  return s == CompactTopbarState::kRevealing ||
         s == CompactTopbarState::kVisible ||
         s == CompactTopbarState::kHidePending;
}

inline constexpr double ClampCompact01(double v) {
  return v <= 0.0 ? 0.0 : (v >= 1.0 ? 1.0 : v);
}

// CSS `cubic-bezier(0.42, 0.0, 0.58, 1.0)` (`ease-in-out`).
inline double EvalCompactEaseInOut(double t) {
  if (t <= 0.0) return 0.0;
  if (t >= 1.0) return 1.0;
  auto bez_x = [](double s) {
    const double u = 1.0 - s;
    return 3.0 * u * u * s * 0.42 + 3.0 * u * s * s * 0.58 + s * s * s;
  };
  double lo = 0.0, hi = 1.0, s = t;
  for (int i = 0; i < 64; ++i) {
    const double err = bez_x(s) - t;
    if ((err < 0.0 ? -err : err) <= 1e-9) break;
    if (err < 0.0) lo = s; else hi = s;
    s = 0.5 * (lo + hi);
  }
  const double u = 1.0 - s;
  return ClampCompact01(3.0 * u * s * s + s * s * s);
}

struct CompactCurtainSample {
  double progress = 0.0;
  bool finished = true;
};

struct CompactCurtainAnimation {
  double start_progress = 0.0;
  double target_progress = 0.0;
  double start_ms = 0.0;
  double duration_ms = 0.0;
  bool active = false;

  void Snap(double progress) {
    const double p = ClampCompact01(progress);
    start_progress = target_progress = p;
    start_ms = duration_ms = 0.0;
    active = false;
  }

  void Start(double now_ms, double current_progress, double target, bool immediate) {
    const double cur = ClampCompact01(current_progress);
    const double dst = ClampCompact01(target);
    const double dist = dst >= cur ? (dst - cur) : (cur - dst);
    if (immediate || dist <= 1e-6) {
      Snap(dst);
      return;
    }
    start_progress = cur;
    target_progress = dst;
    start_ms = now_ms;
    const double scaled = static_cast<double>(kZanCompactAnimDurationMs) * dist;
    duration_ms = scaled < 1.0 ? 1.0 : scaled;
    active = true;
  }

  CompactCurtainSample Sample(double now_ms) const {
    if (!active || duration_ms <= 0.0) return {target_progress, true};
    const double elapsed = now_ms - start_ms;
    if (elapsed <= 0.0) return {start_progress, false};
    if (elapsed >= duration_ms) return {target_progress, true};
    const double eased = EvalCompactEaseInOut(elapsed / duration_ms);
    return {ClampCompact01(start_progress + (target_progress - start_progress) * eased), false};
  }
};

inline constexpr bool ShouldReserveStaticWinControlsStrip(
    bool shell_enabled, bool vertical_tab_strip, bool toolbar_visible,
    bool fullscreen, bool wco_enabled, bool member_browser,
    bool has_child_hwnd_obstruction, bool route_d_content_hidden) {
  if (!shell_enabled || !vertical_tab_strip || toolbar_visible || fullscreen ||
      wco_enabled || member_browser) {
    return false;
  }
  return has_child_hwnd_obstruction || route_d_content_hidden;
}

inline constexpr int ComputeCompactVisibleTopY(int window_top_y, bool is_maximized) {
  if (is_maximized) return window_top_y > 0 ? window_top_y : 0;
  return window_top_y == 1 ? 0 : (window_top_y > 0 ? window_top_y : 0);
}

inline constexpr CompactHeaderRect ComputeCompactTopbarLogicalBounds(
    int frame_width, int visible_top_y,
    const CompactHeaderRect& sidebar_visual_in_frame,
    bool has_visible_sidebar, bool is_rtl,
    const CompactHeaderRect& floating_card = {}) {
  if (frame_width <= 0) return {0, visible_top_y, 0, kZanCompactOpenHeightDip};
  int leading_inset = 0;
  if (has_visible_sidebar && !sidebar_visual_in_frame.IsEmpty() &&
      floating_card.IsEmpty()) {
    const int raw = is_rtl ? (frame_width - sidebar_visual_in_frame.x)
                           : sidebar_visual_in_frame.right();
    leading_inset = raw < 0 ? 0 : (raw > frame_width ? frame_width : raw);
  }
  const int bar_width = frame_width - leading_inset;
  return {leading_inset, visible_top_y, bar_width > 0 ? bar_width : 0,
          kZanCompactOpenHeightDip};
}

inline constexpr CompactHeaderRect MirrorCompactHeaderRect(
    const CompactHeaderRect& logical, int frame_width, bool is_rtl) {
  if (!is_rtl) return logical;
  return {frame_width - logical.right(), logical.y, logical.width, logical.height};
}

inline constexpr CompactHeaderRect ComputeCompactRevealTriggerRect(
    const CompactHeaderRect& full_bar_visual, int visible_top_y) {
  if (full_bar_visual.IsEmpty()) return {};
  return {full_bar_visual.x, visible_top_y, full_bar_visual.width,
          kZanCompactIdleHeightDip};
}

inline constexpr bool ShouldRevealCompactHeaderOnMouseHover(
    int cursor_x, int cursor_y, int visible_top_y,
    const CompactHeaderRect& full_bar_visual, bool has_mouse_button_down) {
  return !has_mouse_button_down && !full_bar_visual.IsEmpty() &&
         ComputeCompactRevealTriggerRect(full_bar_visual, visible_top_y)
             .Contains(cursor_x, cursor_y);
}

inline constexpr bool ShouldArmCompactTopOvershoot(
    int cursor_x, int cursor_y, int visible_top_y,
    const CompactHeaderRect& full_bar_visual, bool has_mouse_button_down,
    bool window_active) {
  if (!window_active || has_mouse_button_down || full_bar_visual.IsEmpty()) return false;
  const CompactHeaderRect trigger =
      ComputeCompactRevealTriggerRect(full_bar_visual, visible_top_y);
  return cursor_x >= trigger.x - kZanCompactOvershootHorizontalSlopDip &&
         cursor_x <= trigger.right() + kZanCompactOvershootHorizontalSlopDip &&
         cursor_y >= visible_top_y - kZanCompactOvershootTopDip &&
         cursor_y < visible_top_y;
}

inline constexpr bool ShouldKeepCompactOutsideTopOvershoot(
    bool crossed_top_edge, bool window_active, int cursor_x, int cursor_y,
    int visible_top_y, int frame_width) {
  return crossed_top_edge && window_active && frame_width > 0 &&
         cursor_y >= visible_top_y - kZanCompactOvershootTopDip &&
         cursor_y < visible_top_y && cursor_x >= 0 && cursor_x <= frame_width;
}

inline constexpr bool IsInWin11SnapLayoutsZone(
    bool last_hovered_max_button, bool cursor_on_external_window,
    const CompactHeaderRect& caption_buttons_rect, int bar_bottom_y,
    int cursor_x, int cursor_y, bool is_rtl = false) {
  if (!last_hovered_max_button || !cursor_on_external_window ||
      caption_buttons_rect.IsEmpty()) {
    return false;
  }
  const int min_x = caption_buttons_rect.x -
                    (is_rtl ? kZanSnapFlyoutRightReachDip : kZanSnapFlyoutLeftReachDip);
  const int max_x = caption_buttons_rect.right() +
                    (is_rtl ? kZanSnapFlyoutLeftReachDip : kZanSnapFlyoutRightReachDip);
  return cursor_y >= bar_bottom_y &&
         cursor_y <= bar_bottom_y + kZanSnapFlyoutHeightDip &&
         cursor_x >= min_x && cursor_x <= max_x;
}

struct CompactHeaderKeepOpenInput {
  int cursor_x = 0;
  int cursor_y = 0;
  int visible_top_y = 0;
  int frame_width = 0;
  CompactHeaderRect full_bar_visual;
  int hide_hysteresis = kZanCompactHideHysteresisDip;
  bool window_active = false;
  bool crossed_top_edge = false;
  bool in_snap_layouts_zone = false;
  bool native_drag_or_capture = false;
};

inline constexpr bool ShouldKeepCompactHeaderOpen(const CompactHeaderKeepOpenInput& in) {
  if (in.full_bar_visual.IsEmpty()) return false;
  if (in.native_drag_or_capture || in.in_snap_layouts_zone) return true;
  if (ShouldKeepCompactOutsideTopOvershoot(in.crossed_top_edge, in.window_active,
                                           in.cursor_x, in.cursor_y,
                                           in.visible_top_y, in.frame_width)) {
    return true;
  }
  return in.cursor_x >= in.full_bar_visual.x &&
         in.cursor_x < in.full_bar_visual.right() &&
         in.cursor_y >= in.visible_top_y &&
         in.cursor_y <= in.full_bar_visual.bottom() + in.hide_hysteresis;
}

struct CompactFrameGeometry {
  double progress = 0.0;
  int visible_top_y = 0;
  int edge_y = kZanCompactIdleHeightDip;
  CompactHeaderRect full_bar_visual;
  CompactHeaderRect revealed_bar_visual;
  CompactHeaderRect caption_clip_local;
  CompactHeaderRect web_intercept_visual;
  float caption_opacity = 0.0f;
  bool bar_visible = false;
  bool buttons_interactive = false;
  constexpr bool operator==(const CompactFrameGeometry&) const = default;
};

inline CompactFrameGeometry ComputeCompactFrameGeometry(
    int visible_top_y, const CompactHeaderRect& full_bar_visual,
    double raw_progress, CompactTopbarState state) {
  CompactFrameGeometry g;
  g.progress = ClampCompact01(raw_progress);
  g.visible_top_y = visible_top_y;
  g.full_bar_visual = full_bar_visual;
  const int raw_t = static_cast<int>(
      static_cast<double>(kZanCompactCurtainTravelDip) * g.progress + 0.5);
  const int travel = raw_t < 0 ? 0
                               : (raw_t > kZanCompactCurtainTravelDip
                                      ? kZanCompactCurtainTravelDip : raw_t);
  g.edge_y = visible_top_y + kZanCompactIdleHeightDip + travel;
  const int revealed_h = g.edge_y - visible_top_y;
  const bool open = travel > 0;
  if (open && !full_bar_visual.IsEmpty() && revealed_h > 0) {
    g.revealed_bar_visual = {full_bar_visual.x, visible_top_y,
                             full_bar_visual.width, revealed_h};
    g.caption_clip_local = {0, 0, full_bar_visual.width, revealed_h};
    g.web_intercept_visual = g.revealed_bar_visual;
  }
  g.bar_visible = open && !g.revealed_bar_visual.IsEmpty();
  g.buttons_interactive = g.bar_visible &&
                          IsCompactTopbarButtonsInteractive(state) &&
                          g.progress >= 0.5;
  g.caption_opacity = g.bar_visible ? static_cast<float>(g.progress) : 0.0f;
  return g;
}

struct CompactCardClip {
  int cut = 0;
  CompactHeaderRect clip_local;
  CompactHeaderRect visible_card_in_frame;
  bool fully_clipped = false;
  constexpr bool operator==(const CompactCardClip&) const = default;
};

inline constexpr CompactCardClip ComputeCompactCardClip(
    int edge_y, const CompactHeaderRect& card_in_frame) {
  CompactCardClip out;
  if (card_in_frame.IsEmpty()) {
    out.fully_clipped = true;
    return out;
  }
  const int raw = edge_y - card_in_frame.y;
  out.cut = raw <= 0 ? 0 : (raw >= card_in_frame.height ? card_in_frame.height : raw);
  const int vis_h = card_in_frame.height - out.cut;
  out.fully_clipped = vis_h <= 0;
  if (!out.fully_clipped) {
    out.clip_local = {0, out.cut, card_in_frame.width, vis_h};
    out.visible_card_in_frame = {card_in_frame.x, card_in_frame.y + out.cut,
                                 card_in_frame.width, vis_h};
  }
  return out;
}

inline constexpr float ComputeCompactSplitHeaderOpacity(double progress) {
  const double v = 1.0 - ClampCompact01(progress) * 2.0;
  return v <= 0.0 ? 0.0f : static_cast<float>(v);
}

inline constexpr int ComputeTopToolbarCaptionHeight(
    int top_inset, int window_top_y, int toolbar_height = kTopToolbarHeight) {
  if (toolbar_height <= 0) return 0;
  const int bottom = top_inset + toolbar_height;
  return bottom > window_top_y ? bottom - window_top_y : 0;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_COMPACT_HEADER_POLICY_H_
