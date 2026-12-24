#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PANE_DRAG_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PANE_DRAG_POLICY_H_

#include <cmath>

// Pure, Chromium-free geometry and motion of a Split View pane dragged by its
// header's grip: how its card is posed, when the two panes trade places, and
// where each comes to rest. Lengths are DIP in the panes' parent, angles are
// degrees (clockwise positive), times are milliseconds.
namespace zan::pane_drag {

// The card is this much of its pane (measured in Arc: 211 of 322).
inline constexpr double kCardScale = 0.655;
inline constexpr double kLiftMs = 220;
inline constexpr double kSlideMs = 260;
inline constexpr double kSettleMs = 250;
// The card swings about the pointer like something hung from it: thrown out by
// how fast it is carried across, past straight once as it stops, then still.
inline constexpr double kMaxTiltDeg = 7;
inline constexpr double kTiltDegPerDipPerSec = 0.006;
inline constexpr double kTiltStiffness = 170;
inline constexpr double kTiltDamping = 14;
// Room about the middle where a card held still does not trade back and forth.
inline constexpr double kSwapSlackDip = 12;
// A sidebar let the pane go but the Split View still stands this long after:
// the pane takes its place again.
inline constexpr double kSidebarAnswerMs = 400;
// Narrower than this the sidebar has no rows a pane could be let go between
// (the collapsed icon rail).
inline constexpr int kMinSidebarWidthDip = 120;

// Handed to the sidebar the card is still drawn this long: the row it becomes
// has a round trip to make, and a sidebar that refuses it leaves no gap.
inline constexpr double kHandOverMs = 32;

// The sidebar's answer to a pane over it: its tab leaves the Split View; it
// goes back to its place; or the rows are covered, and it is carried on.
enum class Answer { kLeaves, kStays, kRefused };

struct Point {
  double x = 0, y = 0;
  friend bool operator==(const Point&, const Point&) = default;
};

struct Rect {
  double x = 0, y = 0, w = 0, h = 0;
  bool empty() const { return !(w > 0 && h > 0); }
};

inline double Clamp(double v, double lo, double hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

inline double EaseOut(double elapsed_ms, double duration_ms) {
  if (duration_ms <= 0) {
    return 1;
  }
  const double left = 1 - Clamp(elapsed_ms / duration_ms, 0, 1);
  return 1 - left * left * left;
}

inline double Mix(double a, double b, double t) {
  return a + (b - a) * t;
}

// How far each pane moves for the two to have traded places, each keeping its
// size and the gap between them kept: along x side by side, along y stacked.
struct Trade {
  bool stacked = false;
  bool held_first = false;
  Point held;
  Point sibling;
};

inline Trade ComputeTrade(const Rect& held, const Rect& sibling) {
  Trade t;
  const double dx = (sibling.x + sibling.w / 2) - (held.x + held.w / 2);
  const double dy = (sibling.y + sibling.h / 2) - (held.y + held.h / 2);
  t.stacked = std::abs(dy) > std::abs(dx);
  t.held_first = t.stacked ? dy > 0 : dx > 0;
  const Rect& first = t.held_first ? held : sibling;
  const Rect& second = t.held_first ? sibling : held;
  // (the second takes the first's start; the first goes to the far end)
  const double first_by = t.stacked
                              ? (second.y + second.h) - (first.y + first.h)
                              : (second.x + second.w) - (first.x + first.w);
  const double second_by = t.stacked ? first.y - second.y : first.x - second.x;
  double& held_by = t.stacked ? t.held.y : t.held.x;
  double& sibling_by = t.stacked ? t.sibling.y : t.sibling.x;
  held_by = t.held_first ? first_by : second_by;
  sibling_by = t.held_first ? second_by : first_by;
  return t;
}

// The middle of the card, its grab point `grab` (pane terms) at `pointer`.
inline Point CardCenter(const Rect& held, Point grab, Point pointer) {
  return {pointer.x + (held.w / 2 - grab.x) * kCardScale,
          pointer.y + (held.h / 2 - grab.y) * kCardScale};
}

// Whether the panes trade places with the card's middle at `center`: past the
// middle of the two, with some slack so it takes a move to change it back.
inline bool WantsTrade(const Rect& held,
                       const Rect& sibling,
                       const Trade& trade,
                       Point center,
                       bool traded) {
  const auto span_mid = [](double a, double aw, double b, double bw) {
    const double lo = a < b ? a : b;
    const double hi = a + aw > b + bw ? a + aw : b + bw;
    return (lo + hi) / 2;
  };
  const double mid = trade.stacked
                         ? span_mid(held.y, held.h, sibling.y, sibling.h)
                         : span_mid(held.x, held.w, sibling.x, sibling.w);
  const double at = trade.stacked ? center.y : center.x;
  const double past = trade.held_first ? at - mid : mid - at;
  return past > (traded ? -kSwapSlackDip : kSwapSlackDip);
}

// The card's swing: a damped spring drawn to the angle its speed asks for.
struct Swing {
  double angle = 0;
  double speed = 0;

  void Step(double carried_dip_per_sec, double dt_ms) {
    const double target = Clamp(carried_dip_per_sec * kTiltDegPerDipPerSec,
                                -kMaxTiltDeg, kMaxTiltDeg);
    // (small fixed steps: a late frame never makes the spring blow up)
    double left = Clamp(dt_ms, 0, 100) / 1000;
    while (left > 0) {
      const double dt = left < 0.004 ? left : 0.004;
      speed += ((target - angle) * kTiltStiffness - speed * kTiltDamping) * dt;
      angle += speed * dt;
      left -= dt;
    }
    angle = Clamp(angle, -kMaxTiltDeg, kMaxTiltDeg);
  }
};

// How the pane is drawn: its grab point at `at`, scaled and turned about it.
struct Pose {
  Point at;
  double scale = 1;
  double angle = 0;
};

inline Pose CarriedPose(Point pointer, double lifted_ms, double angle) {
  return {pointer, Mix(1, kCardScale, EaseOut(lifted_ms, kLiftMs)), angle};
}

// Where the pane rests, traded or not.
inline Pose RestingPose(const Rect& held,
                        Point grab,
                        const Trade& trade,
                        bool traded) {
  return {{held.x + grab.x + (traded ? trade.held.x : 0),
           held.y + grab.y + (traded ? trade.held.y : 0)},
          1,
          0};
}

inline Pose SettlingPose(const Pose& from, const Pose& to, double elapsed_ms) {
  const double t = EaseOut(elapsed_ms, kSettleMs);
  return {{Mix(from.at.x, to.at.x, t), Mix(from.at.y, to.at.y, t)},
          Mix(from.scale, to.scale, t),
          Mix(from.angle, to.angle, t)};
}

}  // namespace zan::pane_drag

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PANE_DRAG_POLICY_H_
