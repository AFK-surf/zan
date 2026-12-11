
#include <cassert>
#include <cstdio>
#include <optional>
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

#define BUILDFLAG(X) BUILDFLAG_##X
#define BUILDFLAG_IS_MAC TEST_IS_MAC
#define FROM_HERE 0

namespace gfx {
struct Point {
  int X = 0;
  int Y = 0;
  int x() const { return X; }
  int y() const { return Y; }
};
struct Rect {
  int X = 100, Y = 0, W = 240, H = 800;
  int x() const { return X; }
  int y() const { return Y; }
  int width() const { return W; }
  int height() const { return H; }
  bool Contains(Point p) const {
    return p.x() >= X && p.x() < X + W && p.y() >= Y && p.y() < Y + H;
  }
};
inline Rect IntersectRects(const Rect& a, const Rect& b) {
  const int l = a.x() > b.x() ? a.x() : b.x();
  const int t = a.y() > b.y() ? a.y() : b.y();
  const int r = (a.x() + a.width()) < (b.x() + b.width()) ? (a.x() + a.width()) : (b.x() + b.width());
  const int bt = (a.y() + a.height()) < (b.y() + b.height()) ? (a.y() + a.height()) : (b.y() + b.height());
  return (r > l && bt > t) ? Rect{l, t, r - l, bt - t} : Rect{0, 0, 0, 0};
}
}  // namespace gfx

namespace base {
int now = 0;
namespace i18n {
inline bool g_is_rtl = false;
inline bool IsRTL() { return g_is_rtl; }
}  // namespace i18n
struct TimeTicks {
  int t = 0;
  static TimeTicks Now() { return {now}; }
};
int operator-(TimeTicks a, TimeTicks b) { return a.t - b.t; }
int Milliseconds(int v) { return v; }
template <class T> T* Unretained(T* v) { return v; }
template <class A, class B> int BindOnce(A, B) { return 0; }
}  // namespace base

namespace ui {
enum class EventType {
  kMouseEntered,
  kMouseMoved,
  kMouseDragged,
  kMouseExited,
  kMousePressed,
  kMouseReleased,
};
enum {
  EF_LEFT_MOUSE_BUTTON = 1,
  EF_RIGHT_MOUSE_BUTTON = 2,
  EF_MIDDLE_MOUSE_BUTTON = 4,
};
struct Event {
  gfx::Point p;
  int fl = 0;
  EventType ev_type = EventType::kMouseMoved;
  int changed = 0;
  int flags() const { return fl; }
  EventType type() const { return ev_type; }
  bool IsLocatedEvent() const { return true; }
  bool IsMouseEvent() const { return true; }
  const Event* AsLocatedEvent() const { return this; }
  const Event* AsMouseEvent() const { return this; }
  int changed_button_flags() const { return changed; }
  gfx::Point root_location() const { return p; }
};
}  // namespace ui

struct Browser {
  int origin_x = 100;
  int width() const { return 1000; }
  int height() const { return 800; }
  gfx::Rect GetBoundsInScreen() const { return gfx::Rect{origin_x, 0, width(), height()}; }
  int browser() const { return 1; }
};

namespace views {
struct View {
  static void ConvertPointFromScreen(Browser* b, gfx::Point* p) { p->X -= b->origin_x; }
  static void ConvertPointFromWidget(Browser* /*b*/, gfx::Point* /*p*/) {}
};
}  // namespace views

namespace display {
struct Screen {
  gfx::Point p;
  static Screen* Get() {
    static Screen s;
    return &s;
  }
  gfx::Point GetCursorScreenPoint() const { return p; }
};
}  // namespace display

namespace zan {
inline constexpr int kZanShellViewId = 0x5A414E01;
bool IsShellEnabled() { return true; }
bool IsMemberBrowser(int) { return false; }
}  // namespace zan

struct Widget {
  bool active = true;
  bool maximized = false;
  bool fullscreen = false;
  bool mouse_button_down = false;
  bool ShouldPaintAsActive() const { return active; }
  bool IsMaximized() const { return maximized; }
  bool IsFullscreen() const { return fullscreen; }
  bool IsMouseButtonDown() const { return mouse_button_down; }
};

struct ShellCardView {
  bool visible = true;
  gfx::Rect bounds{100, 8, 240, 784};
  bool GetVisible() const { return visible; }
  gfx::Rect GetBoundsInScreen() const { return bounds; }
};

struct Vts {
  Widget w;
  ShellCardView card;
  bool has_card = true;
  Widget* GetWidget() { return &w; }
  gfx::Rect GetBoundsInScreen() const { return gfx::Rect{100, 0, 240, 800}; }
  const ShellCardView* GetViewByID(int id) const {
    return (has_card && id == zan::kZanShellViewId) ? &card : nullptr;
  }
};

struct State {
  bool collapsed = true;
  bool expand_on_hover = true;
  bool IsCollapsed() const { return collapsed; }
  bool IsExpandOnHoverEnabled() const { return expand_on_hover; }
};

struct Timer {
  bool on = false;
  bool IsRunning() const { return on; }
  void Stop() { on = false; }
  void Start(int, int, int) { on = true; }
};

struct Harness {
  Browser b;
  Browser* browser_view_ = &b;
  Vts v;
  Vts* vts_ = &v;
  State s;
  State* state_controller_ = &s;
  bool expanded = false;
  bool lock_keep_state = false;
  int expand_calls = 0;
  int collapse_calls = 0;
  bool poll_stopped = false;

  struct IsExpandedCb {
    Harness* h;
    bool Run() const { return h->expanded; }
  } is_expanded_cb_{this};

  struct TryExpandCb {
    Harness* h;
    void Run() const {
      ++h->expand_calls;
      h->expanded = true;
    }
  } try_expand_cb_{this};

  struct TryCollapseCb {
    Harness* h;
    void Run() const {
      ++h->collapse_calls;
      if (!h->lock_keep_state) {
        h->expanded = false;
      }
    }
  } try_collapse_cb_{this};

  Timer edge_hover_timer_;
  Timer flyout_exit_timer_;
  std::optional<base::TimeTicks> outside_since_;
  void StopFlyoutExitPoll() {
    flyout_exit_timer_.Stop();
    poll_stopped = true;
    outside_since_.reset();
  }

    void ResetHoverTimers() {
    edge_hover_timer_.Stop();
    flyout_exit_timer_.Stop();
    outside_since_.reset();
  }

  void OnEvent(const ui::Event& event) {
    if (!zan::IsShellEnabled() || !browser_view_ || !state_controller_ ||
        zan::IsMemberBrowser(browser_view_->browser()) ||
        !state_controller_->IsCollapsed() ||
        !state_controller_->IsExpandOnHoverEnabled() ||
        is_expanded_cb_.Run() || !vts_->GetWidget() ||
        !vts_->GetWidget()->ShouldPaintAsActive()) {
      edge_hover_timer_.Stop();
      return;
    }
    if (!event.IsLocatedEvent()) {
      return;
    }
    // EventMonitorMac delivers window-local coordinates in root_location()
    // while EventMonitorAura normalizes root_location() to screen coordinates.
    gfx::Point pt = event.AsLocatedEvent()->root_location();
#if BUILDFLAG(IS_MAC)
    views::View::ConvertPointFromWidget(browser_view_, &pt);
#else
    views::View::ConvertPointFromScreen(browser_view_, &pt);
#endif
    const bool btn_down =
        ((event.flags() & (ui::EF_LEFT_MOUSE_BUTTON | ui::EF_RIGHT_MOUSE_BUTTON |
                           ui::EF_MIDDLE_MOUSE_BUTTON)) != 0) ||
        vts_->GetWidget()->IsMouseButtonDown();
    const ui::EventType ev_type = event.type();
    const bool is_fullscreen = vts_->GetWidget()->IsFullscreen();
    const bool is_max_or_fs = vts_->GetWidget()->IsMaximized() || is_fullscreen;
    if (ev_type == ui::EventType::kMouseExited) {
      edge_hover_timer_.Stop();
      if (zan::IsLeadingEdgeExitReveal(pt.x(), pt.y(), browser_view_->width(),
                                       browser_view_->height(), btn_down,
                                       base::i18n::IsRTL(), is_max_or_fs)) {
        try_expand_cb_.Run();
      }
      return;
    }
    const bool allow_slop = edge_hover_timer_.IsRunning();
    if (zan::IsPointInLeadingEdgeTrigger(pt.x(), pt.y(), browser_view_->width(),
                                         browser_view_->height(), btn_down,
                                         base::i18n::IsRTL(), is_max_or_fs,
                                         allow_slop, is_fullscreen)) {
      if (zan::kZanLeftEdgeHoverDwellMs <= 0) {
        edge_hover_timer_.Stop();
        try_expand_cb_.Run();
      } else if (!edge_hover_timer_.IsRunning()) {
        edge_hover_timer_.Start(
            FROM_HERE, base::Milliseconds(zan::kZanLeftEdgeHoverDwellMs),
            base::BindOnce(&Harness::TriggerFlyoutIfStillInEdge,
                           base::Unretained(this)));
      }
    } else {
      edge_hover_timer_.Stop();
    }
  }

  bool IsCursorInKeepAliveZone() const {
    const gfx::Point cursor = display::Screen::Get()->GetCursorScreenPoint();
    const gfx::Rect r = vts_->GetBoundsInScreen();
    const auto* card_view = vts_->GetViewByID(zan::kZanShellViewId);
    gfx::Rect card_rect;
    if (card_view && card_view->GetVisible()) {
      card_rect = gfx::IntersectRects(r, card_view->GetBoundsInScreen());
    } else {
      const int v_inset = zan::FlyoutCardVerticalInsetDip(r.height());
      card_rect = gfx::Rect(r.x(), r.y() + v_inset, r.width(),
                            std::max(0, r.height() - 2 * v_inset));
    }
    const gfx::Rect win_rect =
        browser_view_ ? browser_view_->GetBoundsInScreen() : r;
    const auto* widget = vts_->GetWidget();
    const bool is_max_or_fs =
        widget && (widget->IsMaximized() || widget->IsFullscreen());
    const bool window_active = widget && widget->ShouldPaintAsActive();
    return zan::IsPointInFlyoutKeepAliveZone(
        cursor.x(), cursor.y(), card_rect.x(), card_rect.y(), card_rect.width(),
        card_rect.height(), r.y(), r.height(), win_rect.x(), win_rect.width(),
        base::i18n::IsRTL(), is_max_or_fs, window_active);
  }

 public:
  void TriggerFlyoutIfStillInEdge() {
    if (!zan::IsShellEnabled() || !browser_view_ || !state_controller_ ||
        !state_controller_->IsCollapsed() ||
        !state_controller_->IsExpandOnHoverEnabled() ||
        is_expanded_cb_.Run() || !vts_->GetWidget() ||
        !vts_->GetWidget()->ShouldPaintAsActive()) {
      return;
    }
    gfx::Point pt = display::Screen::Get()->GetCursorScreenPoint();
    views::View::ConvertPointFromScreen(browser_view_, &pt);
    const bool is_fullscreen = vts_->GetWidget()->IsFullscreen();
    const bool is_max_or_fs = vts_->GetWidget()->IsMaximized() || is_fullscreen;
    if (zan::IsPointInLeadingEdgeTrigger(
            pt.x(), pt.y(), browser_view_->width(), browser_view_->height(),
            /*has_mouse_button_down=*/false, base::i18n::IsRTL(), is_max_or_fs,
            /*allow_outer_slop=*/true, is_fullscreen)) {
      try_expand_cb_.Run();
    }
  }

  void CheckFlyoutExit() {
    if (!state_controller_ || !state_controller_->IsCollapsed() ||
        !is_expanded_cb_.Run()) {
      StopFlyoutExitPoll();
      return;
    }
    if (IsCursorInKeepAliveZone()) {
      outside_since_.reset();
      return;
    }
    const base::TimeTicks now = base::TimeTicks::Now();
    if (!outside_since_) {
      outside_since_ = now;
      return;
    }
    if (now - *outside_since_ >=
        base::Milliseconds(zan::kZanFlyoutExitDebounceMs)) {
      outside_since_.reset();
      try_collapse_cb_.Run();
      if (!is_expanded_cb_.Run()) {
        StopFlyoutExitPoll();
      }
    }
  }


};


#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <vector>

struct ProbeLogSink {
  template <class T>
  ProbeLogSink& operator<<(const T&) { return *this; }
};
#define VLOG(level) ProbeLogSink()

namespace base {
inline int ClampRound(double v) { return static_cast<int>(std::lround(v)); }
}  // namespace base

namespace gfx {
struct Size {
  int w = 0;
  int h = 0;
  int width() const { return w; }
};

// ui/gfx/geometry/cubic_bezier.cc: y at the parameter where x(t) == x.
inline double SolveCubicBezier(double p1x, double p1y, double p2x, double p2y, double x) {
  if (x <= 0.0) return 0.0;
  if (x >= 1.0) return 1.0;
  auto coord = [](double a, double b, double t) {
    const double mt = 1.0 - t;
    return 3.0 * mt * mt * t * a + 3.0 * mt * t * t * b + t * t * t;
  };
  double lo = 0.0, hi = 1.0;
  for (int i = 0; i < 60; ++i) {
    const double mid = 0.5 * (lo + hi);
    (coord(p1x, p2x, mid) < x ? lo : hi) = mid;
  }
  return coord(p1y, p2y, 0.5 * (lo + hi));
}

// ui/gfx/animation/tween.cc + ui/gfx/geometry/three_point_cubic_bezier.cc.
struct Tween {
  enum Type { ACCEL_80_DECEL_20, EASE_IN_OUT_EMPHASIZED };
  static double CalculateValue(Type type, double x) {
    if (type == ACCEL_80_DECEL_20) {
      return SolveCubicBezier(0.8, 0.0, 0.8, 1.0, x);
    }
    constexpr double mx = 0.166666, my = 0.4;
    if (x < mx) {
      return SolveCubicBezier(0.05 / mx, 0.0 / my, 0.133333 / mx, 0.06 / my, x / mx) * my;
    }
    return SolveCubicBezier((0.208333 - mx) / (1 - mx), (0.82 - my) / (1 - my),
                            (0.25 - mx) / (1 - mx), (1.0 - my) / (1 - my),
                            (x - mx) / (1 - mx)) * (1 - my) + my;
  }
};
}  // namespace gfx

// chrome/browser/ui/views/animations/common_animation_values.{h,cc}.
namespace browser_animations {
constexpr gfx::Tween::Type kShortExpandTween = gfx::Tween::EASE_IN_OUT_EMPHASIZED;
constexpr int kShortExpandShowMs = 250;
constexpr int kShortExpandHideMs = 200;
}  // namespace browser_animations

struct PlatformMotion {
  int long_show_ms;
  int long_hide_ms;
  gfx::Tween::Type long_tween;
};
// kClipAndSingleReflow (Windows, Linux) vs continuous resize (macOS).
constexpr PlatformMotion kFlyover{300, 250, gfx::Tween::ACCEL_80_DECEL_20};
constexpr PlatformMotion kContinuous{400, 350, gfx::Tween::EASE_IN_OUT_EMPHASIZED};

namespace tabs {
inline constexpr int kVerticalTabStripDefaultUncollapsedWidth = 240;
}  // namespace tabs

struct TabStripAnimations {
  static constexpr int kVerticalTabStrip = 1;
  static constexpr int kExpand = 1;
  static constexpr int kCollapse = 2;
  static constexpr int kExpandOnHover = 3;
  static constexpr int kCollapseOnHover = 4;
  static constexpr int kTabStripWidth = 1;
  static constexpr int kTabStripHoverWidth = 2;
};

// BrowserAnimationController for the kVerticalTabStrip group
// (browser_animation_controller.cc + tab_strip_animations.cc): a motion's
// scaled progress is its tween of elapsed / duration; kTabStripWidth and
// kTabStripHoverWidth animate linearly in that progress, start at their old
// value, and a sequence the motion does not name returns to its default (0).
struct BrowserAnimationController {
  PlatformMotion platform = kFlyover;
  int motion = 0;
  double width = 0.0;        // kTabStripWidth
  double hover_width = 0.0;  // kTabStripHoverWidth
  double width0 = 0.0;
  double hover0 = 0.0;

  static const BrowserAnimationController* From(int) { return &Get(); }
  static BrowserAnimationController& Get() {
    static BrowserAnimationController c;
    return c;
  }
  int GetCurrentMotion(int) const { return motion; }
  std::optional<double> GetCurrentValue(int, int sequence) const {
    return sequence == TabStripAnimations::kTabStripWidth ? width : hover_width;
  }

  int duration_ms() const {
    switch (motion) {
      case TabStripAnimations::kExpand: return platform.long_show_ms;
      case TabStripAnimations::kCollapse: return platform.long_hide_ms;
      case TabStripAnimations::kExpandOnHover: return browser_animations::kShortExpandShowMs;
      default: return browser_animations::kShortExpandHideMs;
    }
  }
  void Start(int new_motion) {
    motion = new_motion;
    width0 = width;
    hover0 = hover_width;
  }
  // Returns the motion's scaled progress.
  double Advance(double elapsed_ms) {
    const double u = std::clamp(elapsed_ms / duration_ms(), 0.0, 1.0);
    const bool is_long = motion == TabStripAnimations::kExpand ||
                         motion == TabStripAnimations::kCollapse;
    const double s = gfx::Tween::CalculateValue(
        is_long ? platform.long_tween : browser_animations::kShortExpandTween, u);
    width = motion == TabStripAnimations::kExpand ? 1.0 - (1.0 - width0) * (1.0 - s)
                                                  : width0 * (1.0 - s);
    hover_width = motion == TabStripAnimations::kExpandOnHover
                      ? 1.0 - (1.0 - hover0) * (1.0 - s)
                      : hover0 * (1.0 - s);
    return s;
  }
  void End() {
    Advance(duration_ms());
    motion = 0;
  }
};

namespace zan {
struct ZanShellView {
  bool visible = false;
  bool flyout_active = false;
  gfx::Rect rect{0, 0, 0, 0};
  int caption = 0; int reserved_top_caption_height() const { return caption; }
  void SetFlyoutLayoutActive(bool a, void*) { flyout_active = a; }
  void SetFlyoutCornerRadii(int, int) {}
  void SetVisible(bool v) { visible = v; }
  void SetBoundsRect(gfx::Rect r) { rect = r; }
};
}  // namespace zan

struct ZanFlyoutCurveState {
  int last_motion = 0;  // 0=settled, 1=expand, 2=collapse
  double start_raw = 0.0;
  double start_factor = 0.0;
  double last_factor = 0.0;
};

constexpr int kZanFlyoutCurveStateKey = 7;

namespace {
double InvertZanShortExpandTween(double eased) {
  if (eased <= 0.0) {
    return 0.0;
  }
  if (eased >= 1.0) {
    return 1.0;
  }
  double lo = 0.0;
  double hi = 1.0;
  for (int i = 0; i < 12; ++i) {
    const double mid = 0.5 * (lo + hi);
    if (gfx::Tween::CalculateValue(browser_animations::kShortExpandTween, mid) <
        eased) {
      lo = mid;
    } else {
      hi = mid;
    }
  }
  return 0.5 * (lo + hi);
}

double EvalZanZenRevealCurve(double t) {
  if (t <= 0.0) {
    return 0.0;
  }
  if (t >= 1.0) {
    return 1.0;
  }
  struct Key { double x; double y; double m; };
  static constexpr std::array<Key, 7> kKeys = {{
      {0.00, 0.0000, 1.35}, {0.10, 0.1890, 2.75}, {0.20, 0.4970, 2.85},
      {0.30, 0.7430, 1.95}, {0.50, 0.9710, 0.55}, {0.73, 1.0109, 0.00},
      {1.00, 1.0000, 0.00},
  }};
  for (size_t i = 0; i + 1 < kKeys.size(); ++i) {
    const Key& a = kKeys.at(i);
    const Key& b = kKeys.at(i + 1);
    if (t <= b.x) {
      const double h = b.x - a.x;
      const double u = (t - a.x) / h;
      const double u2 = u * u;
      const double u3 = u2 * u;
      return (2.0 * u3 - 3.0 * u2 + 1.0) * a.y +
             (u3 - 2.0 * u2 + u) * h * a.m +
             (-2.0 * u3 + 3.0 * u2) * b.y +
             (u3 - u2) * h * b.m;
    }
  }
  return 1.0;
}

double EvalZanZenHideEase(double t) {
  if (t <= 0.0) {
    return 0.0;
  }
  if (t >= 1.0) {
    return 1.0;
  }
  // CSS ease cubic-bezier(0.25, 0.1, 0.25, 1.0).
  double s = t;
  for (int i = 0; i < 6; ++i) {
    const double inv = 1.0 - s;
    const double x =
        3.0 * inv * inv * s * 0.25 + 3.0 * inv * s * s * 0.25 + s * s * s;
    const double dx = 3.0 * inv * inv * 0.25 + 3.0 * s * s * 0.75;
    if (dx < 1e-6 && dx > -1e-6) {
      break;
    }
    s = std::clamp(s - (x - t) / dx, 0.0, 1.0);
  }
  const double inv = 1.0 - s;
  return std::clamp(
      3.0 * inv * inv * s * 0.1 + 3.0 * inv * s * s * 1.0 + s * s * s, 0.0,
      1.0);
}

double ComputeZanHoverWidthFactor(double raw_hover_width,
                                  bool expanding,
                                  bool collapsing,
                                  ZanFlyoutCurveState* state) {
  const int motion = expanding ? 1 : (collapsing ? 2 : 0);
  if (motion == 0) {
    if (state) {
      state->last_motion = 0;
      state->start_raw = raw_hover_width;
      state->start_factor = raw_hover_width;
      state->last_factor = raw_hover_width;
    }
    return raw_hover_width;
  }
  if (state && state->last_motion != motion) {
    const int prev_motion = state->last_motion;
    state->last_motion = motion;
    if (prev_motion == 0) {
      state->start_raw = (motion == 1) ? 0.0 : 1.0;
      state->start_factor = state->start_raw;
    } else {
      state->start_raw = raw_hover_width;
      state->start_factor = state->last_factor;
    }
  }
  const double start_raw =
      state ? state->start_raw : ((motion == 1) ? 0.0 : 1.0);
  const double start_factor = state ? state->start_factor : start_raw;
  double factor = raw_hover_width;
  if (motion == 1) {
    const double denom = 1.0 - start_raw;
    const double p = denom > 1e-6
                         ? std::clamp((raw_hover_width - start_raw) / denom,
                                      0.0, 1.0)
                         : 1.0;
    factor = start_factor +
             (1.0 - start_factor) *
                 EvalZanZenRevealCurve(InvertZanShortExpandTween(p));
  } else {
    const double denom = start_raw;
    const double p = denom > 1e-6
                         ? std::clamp((start_raw - raw_hover_width) / denom,
                                      0.0, 1.0)
                         : 1.0;
    const double u = InvertZanShortExpandTween(p);
    const double elapsed_ms =
        u * static_cast<double>(browser_animations::kShortExpandHideMs);
    const double t_hide = std::clamp(elapsed_ms / 150.0, 0.0, 1.0);
    factor = start_factor * (1.0 - EvalZanZenHideEase(t_hide));
  }
  if (state) {
    state->last_factor = factor;
  }
  return factor;
}
}  // namespace

struct HiddenView {
  void SetVisible(bool) {}
};

struct StateController {
  bool collapsed = false;
  bool ShouldDisplayVerticalTabs() const { return true; }
  bool IsCollapsed() const { return collapsed; }
  bool IsExpandOnHoverEnabled() const { return true; }
};

struct FocusManager {
  const void* focused = nullptr;
  const void* GetFocusedView() const { return focused; }
};

class VerticalTabStripRegionView;
std::map<VerticalTabStripRegionView*, std::unique_ptr<Harness>>&
ZanVtsHelpers() {
  static std::map<VerticalTabStripRegionView*, std::unique_ptr<Harness>> map;
  return map;
}

class VerticalTabStripRegionView {
 public:
  void RequestCollapse(bool collapse);  // production head + StartDockedMotion()
  void Layout();                        // production shell block

  // --- Upstream (vertical_tab_strip_region_view.cc, M159 == M160) ---------
  void UpdateExpandOnHoverState(std::optional<bool> hovered = std::nullopt) {
    if (!state_controller_->ShouldDisplayVerticalTabs() ||
        !state_controller_->IsCollapsed()) {
      ResetExpandOnHoverTimers();
      is_expanded_on_hover_ = false;
      return;
    }
    if (suppress_expand_on_hover_ && !IsCollapseButtonHovered()) {
      suppress_expand_on_hover_ = false;
    }
    if (force_collapse_lock_count_ > 0) {
      if (is_expanded_on_hover_) {
        AnimateExpandOnHover(/*expand=*/false);
      }
      return;
    }
    if (keep_current_state_lock_count_ > 0) {
      ResetExpandOnHoverTimers();
      return;
    }
    if (GetWidget() && !GetWidget()->ShouldPaintAsActive()) {
      if (is_expanded_on_hover_) {
        AnimateExpandOnHover(/*expand=*/false);
      } else {
        ResetExpandOnHoverTimers();
      }
      return;
    }
    const bool should_expand =
        !suppress_expand_on_hover_ &&
        state_controller_->IsExpandOnHoverEnabled() &&
        (hovered.value_or(IsMouseHovered()) ||
         (GetFocusManager() && Contains(GetFocusManager()->GetFocusedView())));
    if (!should_expand) {
      if (is_expanded_on_hover_ && keep_current_state_lock_count_ == 0) {
        AnimateExpandOnHover(/*expand=*/false);
      } else {
        ResetExpandOnHoverTimers();
      }
      return;
    }
    if (is_expanded_on_hover_) {
      return;
    }
    // CalculateMouseVelocityForExpandOnHover(): starts the heuristic timer
    // that expands a resting pointer after 50 ms.
    ++native_expand_timer_starts;
  }
  void OnCollapseStateChanged() { UpdateExpandOnHoverState(); }
  void OnMouseMoved() { UpdateExpandOnHoverState(true); }
  void AnimateExpandOnHover(bool expand) {
    is_expanded_on_hover_ = expand;
    ++(expand ? reveals : hides);
    BrowserAnimationController::Get().Start(
        expand ? TabStripAnimations::kExpandOnHover
               : TabStripAnimations::kCollapseOnHover);
  }
  // Tail of RequestCollapse(): start the docked motion. kExpand reports
  // "expanded" to the state controller when it starts.
  void StartDockedMotion(bool collapse) {
    BrowserAnimationController::Get().Start(
        collapse ? TabStripAnimations::kCollapse : TabStripAnimations::kExpand);
    if (!collapse) {
      state.collapsed = false;
      OnCollapseStateChanged();
    }
  }
  // OnAnimationProgressed(kEnded): kCollapse reports "collapsed".
  void EndMotion() {
    auto& controller = BrowserAnimationController::Get();
    const bool collapsed_now = controller.motion == TabStripAnimations::kCollapse;
    controller.End();
    if (collapsed_now) {
      state.collapsed = true;
      OnCollapseStateChanged();
    }
  }
  // CalculatePreferredSize() as patched for the Zan shell (0 DIP collapsed),
  // then CalculateHorizontalLayout()'s cap by the window's remaining width.
  int DockedWidth() const {
    const auto& controller = BrowserAnimationController::Get();
    const double w = docked_w * controller.width;
    const int preferred = static_cast<int>(
        controller.motion == TabStripAnimations::kExpand ? std::floor(w) : std::ceil(w));
    return std::min(preferred, window_cap);
  }

  void* shadow_frame() { return nullptr; }
  // --- Model plumbing ------------------------------------------------------
  bool IsCollapseButtonHovered() const { return pointer_on_hidden_collapse_button; }
  bool IsMouseHovered() const { return pointer_in_region; }
  void ResetExpandOnHoverTimers() {}
  bool IsAnimatingSize() const { return BrowserAnimationController::Get().motion != 0; }
  Browser* browser_view() { return &browser; }
  Widget* GetWidget() { return &widget; }
  FocusManager* GetFocusManager() { return &focus_manager; }
  bool Contains(const void* view) const { return view != nullptr; }
  zan::ZanShellView* GetViewByID(int id) {
    return id == zan::kZanShellViewId ? &shell : nullptr;
  }
  gfx::Rect bounds() const { return gfx::Rect{0, 0, region_w, 800}; }
  gfx::Size GetMinimumSize() const { return gfx::Size{0, 0}; }
  int uncollapsed_width() const { return docked_w; }
  ZanFlyoutCurveState* GetProperty(int) { return curve.get(); }
  ZanFlyoutCurveState* SetProperty(int, std::unique_ptr<ZanFlyoutCurveState> v) {
    curve = std::move(v);
    return curve.get();
  }

  struct { bool collapsed = false; } target_collapse_state_;
  bool suppress_expand_on_hover_ = false;
  bool is_expanded_on_hover_ = false;
  int force_collapse_lock_count_ = 0;
  int keep_current_state_lock_count_ = 0;
  int resize_area_width_ = 5;
  StateController state;
  StateController* state_controller_ = &state;
  HiddenView hidden;
  HiddenView* top_button_container_ = &hidden;
  HiddenView* content_area_view_ = &hidden;
  HiddenView* resize_area_ = &hidden;
  Browser browser;
  Widget widget;
  FocusManager focus_manager;
  zan::ZanShellView shell;
  std::unique_ptr<ZanFlyoutCurveState> curve;

  bool pointer_on_hidden_collapse_button = false;
  bool pointer_in_region = false;
  int native_expand_timer_starts = 0;
  int reveals = 0;
  int hides = 0;
  int region_w = 0;
  int docked_w = 240;
  int window_cap = 1 << 20;
};

void VerticalTabStripRegionView::RequestCollapse(bool collapse) {
  target_collapse_state_.collapsed = collapse;
  if (collapse) {
    suppress_expand_on_hover_ = IsCollapseButtonHovered();
    ResetExpandOnHoverTimers();
  } else {
    suppress_expand_on_hover_ = false;
  }
  if (auto it = ZanVtsHelpers().find(this); it != ZanVtsHelpers().end()) {
    it->second->ResetHoverTimers();
  }
  StartDockedMotion(collapse);
}

void VerticalTabStripRegionView::Layout() {
  const bool is_member = zan::IsMemberBrowser(browser_view()->browser());
  if (is_member) {
    top_button_container_->SetVisible(false);
    content_area_view_->SetVisible(false);
    resize_area_->SetVisible(false);
    return;
  }

  if (auto* zan_shell = static_cast<zan::ZanShellView*>(
          GetViewByID(zan::kZanShellViewId))) {
    top_button_container_->SetVisible(false);
    content_area_view_->SetVisible(false);
    const auto* anim_controller =
        BrowserAnimationController::From(browser_view()->browser());
    const bool flying_out =
        is_expanded_on_hover_ ||
        (anim_controller &&
         anim_controller->GetCurrentMotion(
             TabStripAnimations::kVerticalTabStrip) ==
             TabStripAnimations::kCollapseOnHover);
    // kExpand while the hover width is still returning to 0: an open flyout
    // is being docked.
    const bool docking_flyout =
        anim_controller &&
        anim_controller->GetCurrentMotion(
            TabStripAnimations::kVerticalTabStrip) ==
            TabStripAnimations::kExpand &&
        anim_controller
                ->GetCurrentValue(TabStripAnimations::kVerticalTabStrip,
                                  TabStripAnimations::kTabStripHoverWidth)
                .value_or(0.0) > 0.0;
    const zan::SidebarShellLayout shell_layout = zan::ComputeSidebarShellLayout(
        bounds().width(), bounds().height(),
        zan_shell->reserved_top_caption_height(), resize_area_width_,
        uncollapsed_width(), tabs::kVerticalTabStripDefaultUncollapsedWidth,
        is_member, flying_out, IsAnimatingSize(), docking_flyout, 0, 0);
    if (!shell_layout.visible) {
      zan_shell->SetFlyoutLayoutActive(false, shadow_frame());
      zan_shell->SetVisible(false);
      zan_shell->SetBoundsRect(gfx::Rect());
      resize_area_->SetVisible(false);
      return;
    }
    zan_shell->SetFlyoutLayoutActive(flying_out, shadow_frame());
    zan_shell->SetBoundsRect(gfx::Rect(shell_layout.x, shell_layout.y,
                                       shell_layout.w, shell_layout.h));
    zan_shell->SetVisible(true);
  }
}

// BrowserViewTabbedLayoutImpl::CalculateProposedLayout(), vertical tab strip
// width: production flyout width block, then upstream's sum and monotonic
// clamp (browser_view_tabbed_layout_impl.cc, M159 == M160).
struct ParentLayout {
  struct Views {
    VerticalTabStripRegionView* vertical_tab_strip_region_view = nullptr;
  } v;
  const Views& views() const { return v; }
  mutable int last_vertical_tab_strip_width_ = 0;

  int Width() const {
    const auto& controller = BrowserAnimationController::Get();
    const struct {
      int current_motion;
      double expand_on_hover_width;
      double tab_strip_width;
    } vertical_tab_strip_animation{controller.motion, controller.hover_width, controller.width};
    const struct {
      int vertical_tab_strip_width;
    } horizontal_layout{v.vertical_tab_strip_region_view->DockedWidth()};
      ZanFlyoutCurveState* zan_curve_state = nullptr;
      if (views().vertical_tab_strip_region_view->GetMinimumSize().width() ==
          0) {
        zan_curve_state = views().vertical_tab_strip_region_view->GetProperty(
            kZanFlyoutCurveStateKey);
        if (!zan_curve_state) {
          zan_curve_state = views().vertical_tab_strip_region_view->SetProperty(
              kZanFlyoutCurveStateKey,
              std::make_unique<ZanFlyoutCurveState>());
        }
      }
      const double zan_hover_factor =
          zan_curve_state
              ? ComputeZanHoverWidthFactor(
                    vertical_tab_strip_animation.expand_on_hover_width,
                    vertical_tab_strip_animation.current_motion ==
                        TabStripAnimations::kExpandOnHover,
                    vertical_tab_strip_animation.current_motion ==
                        TabStripAnimations::kCollapseOnHover,
                    zan_curve_state)
              : vertical_tab_strip_animation.expand_on_hover_width;
      const int vertical_tab_strip_hover_width = base::ClampRound(
          std::max(0, tabs::kVerticalTabStripDefaultUncollapsedWidth -
                          horizontal_layout.vertical_tab_strip_width) *
          zan_hover_factor);

    int vertical_tab_strip_width =
        horizontal_layout.vertical_tab_strip_width +
        vertical_tab_strip_hover_width;

    // The overall width during an expand must change monotonically.
    if (vertical_tab_strip_animation.current_motion ==
        TabStripAnimations::kExpand) {
      const int target_width =
          views().vertical_tab_strip_region_view->uncollapsed_width();
      if (last_vertical_tab_strip_width_ > target_width) {
        vertical_tab_strip_width =
            std::clamp(vertical_tab_strip_width, target_width,
                       last_vertical_tab_strip_width_);
      } else {
        vertical_tab_strip_width =
            std::clamp(vertical_tab_strip_width,
                       last_vertical_tab_strip_width_, target_width);
      }
    } else {
      last_vertical_tab_strip_width_ = vertical_tab_strip_width;
    }
    return vertical_tab_strip_width;
  }
};

namespace {

const auto kLeadingEdgeReveal = [](VerticalTabStripRegionView* self) {
              VLOG(1) << "Zan leading-edge reveal: collapse-button latch="
                      << self->suppress_expand_on_hover_ << " focus in region="
                      << (self->GetFocusManager() &&
                          self->Contains(
                              self->GetFocusManager()->GetFocusedView()))
                      << " locks=" << self->force_collapse_lock_count_ << "/"
                      << self->keep_current_state_lock_count_;
              if (!self->state_controller_->ShouldDisplayVerticalTabs() ||
                  !self->state_controller_->IsCollapsed() ||
                  !self->state_controller_->IsExpandOnHoverEnabled() ||
                  self->force_collapse_lock_count_ > 0 ||
                  self->keep_current_state_lock_count_ > 0 ||
                  self->is_expanded_on_hover_) {
                return;
              }
              if (self->GetWidget() &&
                  !self->GetWidget()->ShouldPaintAsActive()) {
                return;
              }
              // Upstream holds off hover-expand after a collapse until the
              // pointer leaves its collapse button, and only re-checks on
              // mouse events over the region. The Zan shell hides that button
              // and collapses the region to 0 DIP, so nothing would ever
              // release the latch. A pointer on the leading edge has left the
              // button: release it here, for this entry only.
              self->suppress_expand_on_hover_ = false;
              self->AnimateExpandOnHover(/*expand=*/true);
            };

struct Scene {
  explicit Scene(int docked_w, PlatformMotion platform = kFlyover) {
    BrowserAnimationController::Get() = BrowserAnimationController{};
    BrowserAnimationController::Get().platform = platform;
    r.docked_w = docked_w;
    parent.v.vertical_tab_strip_region_view = &r;
    ZanVtsHelpers()[&r] = std::make_unique<Harness>();
  }
  ~Scene() { ZanVtsHelpers().erase(&r); }

  // One BrowserView layout pass: parent width, then the region's own layout.
  int LayoutFrame() {
    r.region_w = parent.Width();
    r.Layout();
    return r.region_w;
  }
  // Toggle Sidebar as the user reaches it (Zan toggle, shortcut, palette).
  void ToggleSidebar(bool collapse) { r.RequestCollapse(collapse); }
  // Runs the current motion at `hz`: the frame at t = 0, every vsync after
  // it and (unless stopped early) the ended frame. Returns (scaled progress,
  // region width) per frame; `each_frame` runs right after each layout.
  std::vector<std::pair<double, int>> Play(
      double hz,
      double stop_at_ms = -1.0,
      const std::function<void()>& each_frame = [] {}) {
    auto& controller = BrowserAnimationController::Get();
    std::vector<std::pair<double, int>> frames;
    const double duration = controller.duration_ms();
    for (int k = 0;; ++k) {
      const double t = k * 1000.0 / hz;
      if (t >= duration || (stop_at_ms >= 0.0 && t > stop_at_ms)) {
        break;
      }
      const double s = controller.Advance(t);
      frames.emplace_back(s, LayoutFrame());
      each_frame();
    }
    if (stop_at_ms < 0.0) {
      r.EndMotion();
      frames.emplace_back(1.0, LayoutFrame());
      each_frame();
    }
    return frames;
  }
  void OpenFlyout() {
    r.state.collapsed = true;
    kLeadingEdgeReveal(&r);
    assert(r.is_expanded_on_hover_);
    Play(60.0);
  }
  void ExpectFilled() const {
    assert(r.shell.visible && !r.shell.flyout_active);
    assert(r.shell.rect.x() == 0 && r.shell.rect.y() == 0);
    assert(r.shell.rect.width() == r.region_w - r.resize_area_width_);
    assert(r.shell.rect.height() == 800);
  }

  VerticalTabStripRegionView r;
  ParentLayout parent;
};

}  // namespace


int main(){
  std::puts("motion_profile,hz,rtl,stage,frame,region,child,visible,flyout,collapsed,snapshot_width,expected_inset");
  for(auto profile:{kContinuous,kFlyover}) for(int hz:{60,240}) for(bool rtl:{false,true}) {
    Scene sc(300,profile); auto& v=sc.r; base::i18n::g_is_rtl=rtl;
    int frame=0,stage=0;
    auto sample=[&](){
      const int snap=zan::OccupiedSidebarWidthDip(v.state.IsCollapsed(),v.docked_w);
      const int inset=snap==0?8:2;
      std::printf("%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d\n",profile.long_show_ms,hz,rtl,stage,frame,v.region_w,v.shell.rect.width(),v.shell.visible,v.shell.flyout_active,v.state.IsCollapsed(),snap,inset);
      if(v.shell.visible) assert((inset==8)==v.shell.flyout_active);
      ++frame;
    };
    v.state.collapsed=true;sc.LayoutFrame();sample();
    ++stage;kLeadingEdgeReveal(&v);sc.Play(hz,65,sample);
    ++stage;v.AnimateExpandOnHover(false);sc.Play(hz,25,sample);
    ++stage;v.AnimateExpandOnHover(true);sc.Play(hz,-1,sample);
    ++stage;sc.ToggleSidebar(false);sc.Play(hz,90,sample);
    ++stage;v.window_cap=160;v.shell.caption=38;sc.ToggleSidebar(true);sc.Play(hz,80,sample);
    ++stage;v.window_cap=260;v.shell.caption=0;sc.ToggleSidebar(false);sc.Play(hz,-1,sample);
    ++stage;for(int w:{126,159,160,300,400}){v.docked_w=w;sc.LayoutFrame();sample();}
    ++stage;sc.ToggleSidebar(true);sc.Play(hz,-1,sample);
  }
}
