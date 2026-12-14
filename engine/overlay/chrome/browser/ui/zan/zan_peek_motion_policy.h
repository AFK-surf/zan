#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PEEK_MOTION_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PEEK_MOTION_POLICY_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <vector>

namespace zan::peek_motion {

// Pure C++20 motion model of Peek: uniform scale + opacity card expansion,
// synchronized dimmed background open/close, fixed side rail fade, Open as Tab
// pulse, and Split View drop. Times are ms, lengths DIP in the Peek widget
// (origin: the content area's top-left).

inline constexpr double kDurationMs = 260;
inline constexpr double kCloseDurationMs = 200;
inline constexpr double kOpenBounce = 0.15;
inline constexpr double kCardStartScale = 0.4;
inline constexpr double kBackgroundScale = 0.97;
inline constexpr double kBackgroundOpacity = 0.68;
inline constexpr double kBackgroundCloseVisualMs = kCloseDurationMs;
inline constexpr double kCardWidthFraction = 0.8;  // full height
inline constexpr int kArcSteps = 90;
inline constexpr double kContentFadeInMs = 160;
inline constexpr double kContentFadeOutMs = kCloseDurationMs;
inline constexpr double kRailInVisualMs = 140;
inline constexpr double kRailInDelayMs = kDurationMs - kRailInVisualMs;
inline constexpr double kRailInOffset = 0;
inline constexpr double kRailOutVisualMs = 100;
inline constexpr double kRailOutBounce = 0.0;

// Side buttons, right of the card.
inline constexpr int kRailTop = 15;
inline constexpr int kRailPadding = 12;
inline constexpr int kRailGap = 12;
inline constexpr int kRailButtonSize = 32;
inline constexpr int kRailIconSize = 16;
inline constexpr double kRailHoverScale = 1.02;
inline constexpr double kRailPressedScale = 0.98;
inline constexpr double kRailStateMs = 50;
// Esc in a focused field first turns Close into "Confirm" (label: CSS ease).
inline constexpr double kConfirmWindowMs = 3000;
inline constexpr double kConfirmLabelMs = 200;
inline constexpr int kConfirmLabelMaxWidth = 64;
inline constexpr int kConfirmLabelGap = 8;
inline constexpr int kRailWidth = 2 * kRailPadding + kRailButtonSize;
inline constexpr int kRailHeight =
    2 * kRailPadding + 3 * kRailButtonSize + 2 * kRailGap;
inline constexpr int kConfirmPillMaxWidth =
    kRailButtonSize + kConfirmLabelGap + kConfirmLabelMaxWidth;
// Room the widest Close pill keeps from the window's edge.
inline constexpr int kPillEdge = 4;
// The side buttons' surface: the rail, the widest pill, glow room round it.
inline constexpr int kRailRoom = 4;
// Open as Tab: the page, now the tab, pulses 1 -> 1.005 -> 1 (ease-in-out).
inline constexpr double kExpandPulseMs = 250;
inline constexpr double kExpandPulseScale = 1.005;
// Split View: the new pane drops in (Motion spring, after a delay).
inline constexpr double kSplitDropDelayMs = 100;
inline constexpr double kSplitDropMs = 200;
inline constexpr double kSplitDropBounce = 0.4;
inline constexpr double kSplitDropScale = 0.97;

struct Rect {
  double x = 0, y = 0, w = 0, h = 0;
};

inline double Clamp01(double v) { return std::clamp(v, 0.0, 1.0); }

// CSS cubic-bezier(x1, y1, x2, y2) at input progress `t`.
inline double CubicBezier(double x1, double y1, double x2, double y2,
                          double t) {
  if (t <= 0 || t >= 1) {
    return Clamp01(t);
  }
  const auto bez = [](double a, double b, double s) {
    return 3 * (1 - s) * (1 - s) * s * a + 3 * (1 - s) * s * s * b + s * s * s;
  };
  double lo = 0, hi = 1, s = t;
  for (int i = 0; i < 64 && std::abs(bez(x1, x2, s) - t) > 1e-9; ++i) {
    (bez(x1, x2, s) < t ? lo : hi) = s;
    s = (lo + hi) / 2;
  }
  return bez(y1, y2, s);
}
inline double EaseInOut(double t) { return CubicBezier(0.42, 0, 0.58, 1, t); }
inline double EaseOut(double t) { return CubicBezier(0, 0, 0.58, 1, t); }
inline double Ease(double t) { return CubicBezier(0.25, 0.1, 0.25, 1, t); }

// `v` at fractional index `index`, linearly interpolated.
template <typename T, typename F>
double At(const std::vector<T>& v, double index, F get) {
  const size_t lo = static_cast<size_t>(std::floor(index));
  const size_t hi = std::min(v.size() - 1, lo + 1);
  return get(v[lo]) + (get(v[hi]) - get(v[lo])) * (index - static_cast<double>(lo));
}
inline double Number(double d) { return d; }
// Evenly spaced keyframes at progress `f`, as Element.animate() samples them.
inline double SampleKeyframes(const std::vector<double>& v, double f) {
  return v.empty() ? 0
                   : At(v, Clamp01(f) * static_cast<double>(v.size() - 1),
                        Number);
}

struct Spring {
  std::vector<double> progress;  // 120 Hz samples, 0 to 1
  double duration_ms = 0;        // settled within 1%
};

// A unit spring released from rest that visibly arrives after `visual_ms`.
inline Spring SpringProgress(double visual_ms, double bounce) {
  const double zeta = std::clamp(1 - bounce, 0.05, 1.0);
  const double omega = 2 * std::numbers::pi / ((visual_ms / 1000) * 1.2);
  double seconds = 0;
  if (zeta < 1) {
    seconds = -std::log(0.01 * std::sqrt(1 - zeta * zeta) / zeta) /
              (zeta * omega);
  } else {
    double lo = 0, hi = 100;
    for (int i = 0; i < 60; ++i) {
      const double mid = (lo + hi) / 2;
      (std::exp(-mid) * (1 + mid) > 0.01 ? lo : hi) = mid;
    }
    seconds = (lo + hi) / 2 / omega;
  }
  const int samples = std::max(12, static_cast<int>(std::ceil(seconds * 120)));
  Spring spring{{}, seconds * 1000};
  const double wd = omega * std::sqrt(std::max(0.0, 1 - zeta * zeta));
  for (int i = 0; i <= samples; ++i) {
    const double t = static_cast<double>(i) / samples * seconds;
    const double decay = std::exp(-zeta * omega * t);
    spring.progress.push_back(
        zeta < 1 ? 1 - decay * (std::cos(wd * t) +
                                zeta * omega / wd * std::sin(wd * t))
                 : 1 - decay * (1 + omega * t));
  }
  spring.progress.back() = 1;
  return spring;
}

// The visual duration that makes a spring settle after exactly `ms`.
inline double SpringVisualDuration(double ms, double bounce) {
  return ms / (SpringProgress(1000, bounce).duration_ms / 1000);
}

// Replays a spring rising as fast but settling over a stretched, smaller
// overshoot (same sample count).
inline std::vector<double> SoftenSettle(const std::vector<double>& p) {
  const size_t last = p.size() - 1;
  const size_t arrival = static_cast<size_t>(
      std::find_if(p.begin(), p.end(), [](double v) { return v >= 1; }) -
      p.begin());
  if (arrival == 0 || arrival >= last) {
    return p;
  }
  const double a = static_cast<double>(arrival);
  const double blend = std::max(1.0, a * 0.35);
  const auto settling = [&](double position) {
    const double t = Clamp01((position - (a - blend)) / (2 * blend));
    return t * t * (3 - 2 * t);
  };
  std::vector<double> positions{0};
  while (positions.back() < static_cast<double>(last)) {
    const double rate = 1 + (1 / 2.2 - 1) * settling(positions.back());
    positions.push_back(
        std::min(static_cast<double>(last), positions.back() + rate));
  }
  std::vector<double> out;
  for (size_t i = 0; i <= last; ++i) {
    const double position =
        At(positions,
           static_cast<double>(i) / static_cast<double>(last) *
               static_cast<double>(positions.size() - 1),
           Number);
    const double value = At(p, position, Number);
    const double overshoot = 1 + (0.5 - 1) * settling(position);
    out.push_back(value > 1 ? 1 + (value - 1) * overshoot : value);
  }
  out.back() = 1;
  return out;
}

inline double OpeningVisualDuration() {
  return SpringVisualDuration(kDurationMs, kOpenBounce);
}
inline Spring OpeningSpring() {
  Spring spring = SpringProgress(OpeningVisualDuration(), kOpenBounce);
  spring.progress = SoftenSettle(spring.progress);
  return spring;
}

// Share the space for the widest pill between both margins. While the
// label grows, the card can slide left without resizing the live page.
inline double RightRoom(double label_width) {
  const double full = kRailPadding + kRailButtonSize + kConfirmLabelGap +
                      std::min<double>(label_width, kConfirmLabelMaxWidth) +
                      kPillEdge;
  return std::max<double>(kRailWidth, std::ceil((full + kRailPadding) / 2));
}

inline Rect FinalCard(double panel_w, double panel_h, double right_room) {
  const double w = std::max(0.0, std::min(panel_w * kCardWidthFraction,
                                         panel_w - 2 * right_room));
  return {(panel_w - w) / 2, 0, w, panel_h};
}

// FinalCard is centered and full height. Keep the small card centered on
// the link until one of its edges reaches the content area's boundary.
inline Rect UniformOrigin(const Rect& card,
                          double anchor_x,
                          double anchor_y,
                          bool has_anchor) {
  const double w = card.w * kCardStartScale;
  const double h = card.h * kCardStartScale;
  const double panel_w = 2 * card.x + card.w;
  const double x = has_anchor ? anchor_x : panel_w / 2;
  const double y = has_anchor ? anchor_y : card.h / 2;
  return {std::clamp(x - w / 2, 0.0, panel_w - w),
          std::clamp(y - h / 2, 0.0, card.h - h), w, h};
}

// One keyframe of the card: top-left, and scale against the final card.
struct ArcFrame {
  double x = 0, y = 0, sx = 1, sy = 1;
};

// The card's curved path from `from` to `to`. Opening follows `spring` (its
// nearest sample), closing follows ease-out. The arc bulges up to 30 DIP towards
// the roomier side of the window (`viewport_h` high).
inline std::vector<ArcFrame> ArcSequence(Rect from, Rect to, double ref_w,
                                         double ref_h, double viewport_h,
                                         const std::vector<double>& spring) {
  const bool opening = !spring.empty();
  const double x0 = from.x + from.w / 2, y0 = from.y + from.h / 2;
  const double x1 = to.x + to.w / 2, y1 = to.y + to.h / 2;
  const double top = std::min(y0, y1);
  const double bottom = viewport_h - std::max(y0, y1);
  const bool down = bottom > top;
  const double arc = std::min({std::hypot(x1 - x0, y1 - y0) * 0.4, 30.0,
                               (down ? bottom : top) * 0.6});
  std::vector<ArcFrame> frames;
  for (int i = 0; i <= kArcSteps; ++i) {
    const double t = static_cast<double>(i) / kArcSteps;
    // A full-height card has no room for spring overshoot.
    const double e = opening
                         ? Clamp01(spring[static_cast<size_t>(std::round(
                               t * static_cast<double>(spring.size() - 1)))])
                         : t;
    const double w = from.w + (to.w - from.w) * e;
    const double h = from.h + (to.h - from.h) * e;
    const double y =
        y0 + (y1 - y0) * e + (down ? 1 : -1) * arc * (1 - std::pow(2 * e - 1, 2));
    frames.push_back({x0 + (x1 - x0) * e - w / 2,
                      std::clamp(y - h / 2, 0.0, std::max(0.0, ref_h - h)),
                      ref_w > 0 ? w / ref_w : 0, ref_h > 0 ? h / ref_h : 0});
  }
  return frames;
}

inline ArcFrame SampleArc(const std::vector<ArcFrame>& v, double f) {
  const double i = Clamp01(f) * static_cast<double>(v.size() - 1);
  return {At(v, i, [](const ArcFrame& a) { return a.x; }),
          At(v, i, [](const ArcFrame& a) { return a.y; }),
          At(v, i, [](const ArcFrame& a) { return a.sx; }),
          At(v, i, [](const ArcFrame& a) { return a.sy; })};
}

// Everything drawn for one frame.
struct Frame {
  ArcFrame card;
  double card_opacity = 0;
  double content_opacity = 0;
  double background_scale = 1;
  double background_opacity = 1;
  bool background_active = false;  // the dimmed page shows (not the live one)
  double rail_opacity = 0;
  double rail_offset_x = 0;
  bool rail_input = false;  // the buttons are visible and take input
  bool at_rest = false;   // the live page can show in the final card
  bool settled = false;   // nothing moves any more
  bool finished = false;  // closed
};

// Open/close state machine. A close interrupting the opening continues from
// what is on screen.
class Motion {
 public:
  Motion(double panel_w, double panel_h, double viewport_h, double right_room);
  Motion(const Motion&);
  Motion& operator=(const Motion&);
  ~Motion();

  // Asked to open: the side buttons count from here; nothing moves yet.
  void BeginOpen(double now) { rail_start_ = now; }
  // The card expands smoothly from `origin` (uniform scale, no preview).
  void StartArc(double now, Rect origin) {
    origin_ = origin;
    const Spring spring = OpeningSpring();
    const Rect card = FinalCard(w_, h_, room_);
    arc_ = ArcSequence(origin, card, card.w, card.h, viewport_h_,
                       spring.progress);
    arc_ms_ = spring.duration_ms;
    background_ = SpringProgress(OpeningVisualDuration(), kOpenBounce);
    rail_ = SpringProgress(kRailInVisualMs, 0);
    start_ = now;
    phase_ = Phase::kOpening;
  }
  // Back to the origin; before the arc started, closed at once.
  void BeginClose(double now) {
    if (phase_ == Phase::kAwaiting) {
      phase_ = Phase::kClosed;
      return;
    }
    from_ = At(now);
    const Rect card = FinalCard(w_, h_, room_);
    const Rect from{from_.card.x, from_.card.y, from_.card.sx * card.w,
                    from_.card.sy * card.h};
    arc_ = ArcSequence(from, origin_, card.w, card.h, viewport_h_, {});
    arc_ms_ = kCloseDurationMs;
    rail_ = SpringProgress(kRailOutVisualMs, kRailOutBounce);
    start_ = now;
    phase_ = Phase::kClosing;
  }

  // The content area was resized: Peek settles at the new size (a later close
  // starts from the new card); a close under way ends.
  void Resize(double now, double panel_w, double panel_h, double viewport_h) {
    if (phase_ == Phase::kOpening) {
      const double x = w_ > 0 ? (origin_.x + origin_.w / 2) / w_ : 0.5;
      const double y = h_ > 0 ? (origin_.y + origin_.h / 2) / h_ : 0.5;
      origin_ = UniformOrigin(FinalCard(panel_w, panel_h, room_),
                              x * panel_w, y * panel_h, true);
    }
    w_ = panel_w;
    h_ = panel_h;
    viewport_h_ = viewport_h;
    if (phase_ == Phase::kClosing) {
      phase_ = Phase::kClosed;
    } else if (phase_ == Phase::kOpening) {
      const Rect card = FinalCard(w_, h_, room_);
      arc_ = {{card.x, card.y, 1, 1}};
      start_ = rail_start_ = now - 1e6;
    }
  }

  bool started() const { return phase_ != Phase::kAwaiting; }
  bool closing() const { return phase_ >= Phase::kClosing; }

  Frame At(double now) const {
    Frame f;
    const Rect card = FinalCard(w_, h_, room_);
    f.card = {card.x, card.y, 1, 1};
    if (phase_ == Phase::kAwaiting || phase_ == Phase::kClosed) {
      f.settled = f.finished = phase_ == Phase::kClosed;
      return f;
    }
    const bool opening = phase_ == Phase::kOpening;
    const double t = now - start_;
    f.background_active = true;
    if (!opening) {
      const double progress = EaseOut(t / arc_ms_);
      f.card = SampleArc(arc_, progress);
      f.background_scale =
          from_.background_scale + (1.0 - from_.background_scale) * progress;
      f.background_opacity = Clamp01(
          from_.background_opacity + (1.0 - from_.background_opacity) * progress);
      f.card_opacity = 1.0 - progress;
      f.content_opacity = from_.content_opacity;
      const double rp = SampleKeyframes(rail_.progress, t / rail_.duration_ms);
      f.rail_opacity = Clamp01(from_.rail_opacity * (1.0 - rp));
      f.rail_offset_x = 0;
      f.settled = f.finished = t >= arc_ms_;
      return f;
    }
    f.card = SampleArc(arc_, EaseInOut(t / arc_ms_));
    const double p = SampleKeyframes(background_.progress,
                                     t / background_.duration_ms);
    f.background_scale = 1.0 + (kBackgroundScale - 1.0) * p;
    f.background_opacity = Clamp01(1.0 + (kBackgroundOpacity - 1.0) * p);
    f.card_opacity = 1;
    f.content_opacity = EaseInOut(t / kContentFadeInMs);
    const double rt = now - rail_start_ - kRailInDelayMs;
    if (rt >= 0) {
      const double rp = SampleKeyframes(rail_.progress, rt / rail_.duration_ms);
      f.rail_opacity = Clamp01(rp);
    }
    f.rail_offset_x = 0;
    // Invisible buttons never catch a click meant for the page behind.
    f.rail_input = f.rail_opacity > 0;
    f.at_rest = t >= arc_ms_ - 1e-6;
    f.settled = f.at_rest && t >= background_.duration_ms - 1e-6 &&
                rt >= rail_.duration_ms;
    return f;
  }

 private:
  enum class Phase { kAwaiting, kOpening, kClosing, kClosed };
  double w_, h_, viewport_h_, room_;
  Phase phase_ = Phase::kAwaiting;
  Rect origin_;
  double rail_start_ = 0, start_ = 0, arc_ms_ = kDurationMs;
  std::vector<ArcFrame> arc_;
  Spring background_, rail_;
  Frame from_;
};

// Rects on the pixel grid of DIP: one rounding shared by the card, its
// shadow, the backdrop's hit test, the native buttons and the Invar surface.
struct IntRect {
  int x = 0, y = 0, w = 0, h = 0;
  bool Contains(double px, double py) const {
    return px >= x && px < x + w && py >= y && py < y + h;
  }
};
inline IntRect Snap(const Rect& r) {
  const int l = static_cast<int>(std::lround(r.x));
  const int t = static_cast<int>(std::lround(r.y));
  return {l, t, static_cast<int>(std::lround(r.x + r.w)) - l,
          static_cast<int>(std::lround(r.y + r.h)) - t};
}

// The Close pill's gap and words at `progress` (CSS `ease` of its 200 ms):
// Zen eases an 8 DIP margin and a 64 DIP max-width, so the words show
// min(their width, 64 x progress).
struct Pill {
  double gap = 0, label = 0;
  double extra() const { return gap + label; }
};
inline Pill ConfirmPill(double progress, double label_width,
                        double panel_w = kConfirmPillMaxWidth + kRailPadding + kPillEdge) {
  const double available = std::max(
      0.0, panel_w - kRailPadding - kRailButtonSize - kPillEdge - kConfirmLabelGap);
  const double p = Clamp01(progress);
  return {kConfirmLabelGap * p,
          std::min({label_width, double{kConfirmLabelMaxWidth} * p, available})};
}

// How many side buttons a content area `h` DIP high fits, and how far apart:
// Zen's 12 DIP above, between and below them where there is room; in a lower
// one evenly spaced with what is left, never closer than kRailMinGap; lower
// still, Split View goes, then Open as Tab, then Close (Esc and a click off
// the card still close). Every button laid out is whole inside the area.
struct RailFit {
  int shown = 0, gap = 0;
};
inline constexpr int kRailMinGap = 4;
inline RailFit FitRail(int h) {
  if (h >= kRailHeight) {
    return {3, kRailGap};
  }
  for (int n = 3; n >= 1; --n) {
    const int slack = h - n * kRailButtonSize;
    const int gap = slack < 0 ? -1 : std::min(kRailGap, slack / (n + 1));
    if (gap >= (n > 1 ? kRailMinGap : 0)) {
      return {n, gap};
    }
  }
  return {};
}

// Where everything goes, in the Peek widget's physical coordinates: the card;
// the rail right of it (15 DIP down, higher in a content area too low for
// it); the buttons it fits, Close `close_extra` wider as its pill grows right
// into the room kept for it (those that do not fit empty and not shown); and
// the Invar surface drawing them (the rail and widest pill with glow room
// round them, cut at the content area's edges), which is told where in it
// the first button is and how far apart they are, so it draws them where
// they are pressed.
struct RailLayout {
  IntRect card;
  IntRect column;
  std::array<IntRect, 3> buttons;
  int shown = 0;
  int gap = 0;
  IntRect surface;
};
inline RailLayout LayOutRail(double panel_w, double panel_h, double right_room,
                             double close_extra) {
  RailLayout l;
  l.card = Snap(FinalCard(panel_w, panel_h, right_room));
  const int h = static_cast<int>(std::floor(std::max(0.0, panel_h)));
  const RailFit fit = FitRail(h);
  l.shown = fit.shown;
  l.gap = fit.gap;
  if (!fit.shown) {
    return l;
  }
  const int needed = kRailPadding + kRailButtonSize + kPillEdge +
                     static_cast<int>(std::lround(close_extra));
  l.card.x = std::clamp(static_cast<int>(panel_w) - needed - l.card.w, 0,
                        l.card.x);
  const int column_h =
      fit.shown * kRailButtonSize + (fit.shown + 1) * fit.gap;
  const int y = std::min(kRailTop, h - column_h);
  l.column = {l.card.x + l.card.w, y, kRailWidth, column_h};
  for (int i = 0; i < fit.shown; ++i) {
    const int extra = i == 0 ? static_cast<int>(std::lround(close_extra)) : 0;
    l.buttons[static_cast<size_t>(i)] = {
        l.column.x + kRailPadding,
        l.column.y + fit.gap + i * (kRailButtonSize + fit.gap),
        kRailButtonSize + extra, kRailButtonSize};
  }
  const int sx = l.column.x - kRailRoom;
  const int sy = std::max(0, l.column.y - kRailRoom);
  l.surface = {sx, sy,
               std::max(0, std::min(kRailWidth + kConfirmPillMaxWidth -
                                        kRailButtonSize + 2 * kRailRoom,
                                    static_cast<int>(panel_w) - sx)),
               std::min(h, l.column.y + column_h + kRailRoom) - sy};
  return l;
}

// Scale of the page just opened as a tab, `t` ms into its pulse.
inline double ExpandPulse(double t) {
  return SampleKeyframes({1, kExpandPulseScale, 1}, EaseInOut(t / kExpandPulseMs));
}

// Motion's spring resolved from a duration and bounce (released from rest,
// unit mass): Newton's method on its decay envelope, as Motion does.
struct DurationSpring {
  double stiffness = 100, damping = 10, duration_ms = 0;
};
inline DurationSpring ResolveSpring(double duration_ms, double bounce) {
  const double zeta = std::clamp(1 - bounce, 0.05, 1.0);
  const double d = std::clamp(duration_ms / 1000, 0.01, 10.0);
  const auto damped = [&](double w) { return w * std::sqrt(1 - zeta * zeta); };
  const auto envelope = [&](double w) {
    return zeta < 1 ? 0.001 - w * zeta / damped(w) * std::exp(-w * zeta * d)
                    : std::exp(-w * d) * (w * d + 1) - 0.001;
  };
  const auto derivative = [&](double w) {
    if (zeta >= 1) {
      return std::exp(-w * d) * (d * d * -w);
    }
    const double sign = -envelope(w) + 0.001 > 0 ? -1 : 1;
    return sign * (-(zeta * zeta * w * w * d) * std::exp(-w * zeta * d)) /
           (w * w * std::sqrt(1 - zeta * zeta));
  };
  double w = 5 / d;
  for (int i = 1; i < 12; ++i) {
    w -= envelope(w) / derivative(w);
  }
  if (std::isnan(w)) {
    return {100, 10, d * 1000};
  }
  return {w * w, 2 * zeta * w, d * 1000};
}
// Its value `t` ms in, from `from` to `to` (held at `to` once the duration
// is over).
inline double SpringValue(const DurationSpring& s, double from, double to,
                          double t) {
  if (t >= s.duration_ms) {
    return to;
  }
  const double zeta = s.damping / (2 * std::sqrt(s.stiffness));
  const double w0 = std::sqrt(s.stiffness) / 1000;  // per ms
  const double v = to - from;
  if (zeta < 1) {
    const double wd = w0 * std::sqrt(1 - zeta * zeta);
    return to - std::exp(-zeta * w0 * t) *
                    (zeta * w0 * v / wd * std::sin(wd * t) + v * std::cos(wd * t));
  }
  return to - std::exp(-w0 * t) * (v + w0 * v * t);
}

// The pane a Peek page was split into, `t` ms after the split.
struct Drop {
  double scale = 1, opacity = 1;
};
inline Drop SplitDrop(double t) {
  const double u = t - kSplitDropDelayMs;
  if (u < 0) {
    return {kSplitDropScale, 0};  // the first keyframe through the delay
  }
  const DurationSpring s = ResolveSpring(kSplitDropMs, kSplitDropBounce);
  return {SpringValue(s, kSplitDropScale, 1, u),
          Clamp01(SpringValue(s, 0, 1, u))};
}

}  // namespace zan::peek_motion

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PEEK_MOTION_POLICY_H_
