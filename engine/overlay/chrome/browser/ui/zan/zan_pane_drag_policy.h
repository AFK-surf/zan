#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PANE_DRAG_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PANE_DRAG_POLICY_H_

#include <cmath>
#include <optional>

// Pure, Chromium-free geometry, motion and course of a Split View pane dragged
// by its header's grip: how its card is posed, when the two panes trade
// places, where each comes to rest, and how a drag ends, let go or cut short.
// Lengths are DIP in the panes' parent, angles are degrees (clockwise
// positive), times are milliseconds.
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

// What the sidebar is told of a pane over it.
enum class Phase { kMove, kLeave, kDrop };

// What ends a drag the person has not let go of.
enum class Interruption {
  kWindowInactive,
  kWindowHidden,
  kWindowClosing,
  kPanesLaidOut,
  kPaneGone,
  kLayerGone,
  kCompositorGone,
};

// One drag, from the grip taken to both panes at rest. ZanPaneDrag feeds it
// frames and events and draws what it says. `still`: motion is to be reduced.
//
// Telling the sidebar may bring its answer, or the end of the Split View,
// before it returns, so nothing here calls out: a method returns what is to be
// told.
class Course {
 public:
  void Start(const Rect& held,
             const Rect& sibling,
             Point grab,
             double pointer_x,
             double now) {
    held_ = held;
    sibling_ = sibling;
    grab_ = grab;
    pointer_x_ = pointer_x;
    trade_ = ComputeTrade(held, sibling);
    pose_ = RestingPose(held, grab, trade_, false);
    state_ = State::kCarried;
    lifted_at_ = state_at_ = slide_at_ = now;
  }

  // The person has it: a frame is Track, then Carry. Otherwise it is Coast.
  bool in_hand() const {
    return state_ == State::kCarried || state_ == State::kInSidebar;
  }

  // The pointer, in screen terms, and whether the sidebar takes a pane there.
  std::optional<Phase> Track(double now, Point screen, bool over_sidebar) {
    if (!in_hand()) {
      return std::nullopt;
    }
    refused_ = refused_ && over_sidebar;
    if (over_sidebar && !refused_) {
      const bool enters = state_ == State::kCarried;
      if (enters) {
        state_at_ = now;
      }
      if (now - state_at_ >= kHandOverMs) {
        held_shown_ = false;
      }
      if (!enters && screen == told_) {
        return std::nullopt;
      }
      state_ = State::kInSidebar;
      told_ = screen;
      sidebar_holds_ = true;
      return Phase::kMove;
    }
    if (state_ == State::kInSidebar) {
      leaving_ = true;
      sidebar_holds_ = false;
      return Phase::kLeave;
    }
    return std::nullopt;
  }

  // The pointer in the panes' parent, the sidebar told what Track said.
  void Carry(double now, Point pointer, bool still) {
    const bool left = leaving_ && state_ == State::kInSidebar;
    leaving_ = false;
    if (!in_hand()) {
      return;
    }
    if (left) {
      state_ = State::kCarried;
      swing_ = {};
      held_shown_ = true;
    }
    const double dt = last_carry_ ? now - *last_carry_ : 0;
    last_carry_ = now;
    if (!still && dt > 0) {
      swing_.Step((pointer.x - pointer_x_) / dt * 1000, dt);
    }
    pointer_x_ = pointer.x;
    const double lifted = still ? kLiftMs : now - lifted_at_;
    pose_ = CarriedPose(pointer, lifted, swing_.angle);
    shadow_ = EaseOut(lifted, kLiftMs);
    if (state_ == State::kCarried) {
      SetTraded(WantsTrade(held_, sibling_, trade_,
                           CardCenter(held_, grab_, pointer), traded_),
                now);
    }
    SlideSibling(now, still);
  }

  // A frame once let go. True on the one that brings both panes to rest.
  bool Coast(double now, bool still) {
    if (state_ == State::kAwaitingSidebar) {
      if (now - state_at_ >= kSidebarAnswerMs) {
        Settle(false, now, still);
      }
      return false;
    }
    if (state_ != State::kSettling) {
      return false;
    }
    const double elapsed = now - state_at_;
    pose_ = SettlingPose(
        settle_from_, RestingPose(held_, grab_, trade_, traded_), elapsed);
    shadow_ = 1 - EaseOut(elapsed, kSettleMs);
    SlideSibling(now, still);
    if (elapsed < kSettleMs || slide_ != (traded_ ? 1 : 0)) {
      return false;
    }
    state_ = State::kAtRest;
    return true;
  }

  std::optional<Phase> Release(double now, bool still) {
    if (state_ == State::kCarried) {
      Settle(traded_, now, still);
    } else if (state_ == State::kInSidebar) {
      state_ = State::kAwaitingSidebar;
      state_at_ = now;
      // (it is the sidebar's to answer: it holds nothing after)
      sidebar_holds_ = false;
      return Phase::kDrop;
    }
    return std::nullopt;
  }

  // Called off, in two steps: what to tell the sidebar, then, that told, back
  // to its place.
  std::optional<Phase> CallOff() {
    if (state_ != State::kInSidebar) {
      return std::nullopt;
    }
    sidebar_holds_ = false;
    return Phase::kLeave;
  }
  void GoBack(double now, bool still) {
    if (in_hand()) {
      Settle(false, now, still);
    }
  }

  void OnAnswer(Answer answer, double now, bool still) {
    sidebar_holds_ = false;
    // (it leaves: the Split View ends next, and the drag with it)
    if (answer == Answer::kLeaves || (state_ != State::kInSidebar &&
                                      state_ != State::kAwaitingSidebar)) {
      return;
    }
    if (answer == Answer::kStays) {
      Settle(false, now, still);
    } else if (state_ == State::kAwaitingSidebar) {
      Settle(traded_, now, still);
    } else {
      refused_ = true;
      state_ = State::kCarried;
      held_shown_ = true;
    }
  }

  // Whether `why` ends the drag where it is. Only a window that lost the person
  // still has frames to bring the pane back by, and it is called off instead.
  static bool EndsAtOnce(Interruption why) {
    return why != Interruption::kWindowInactive;
  }

  // Over, and whoever began it is to be told: true once, whatever comes after.
  // What the sidebar holds it still holds.
  bool End() {
    if (state_ == State::kIdle) {
      return false;
    }
    state_ = State::kIdle;
    return true;
  }

  bool over() const { return state_ == State::kIdle; }
  bool at_rest() const { return state_ == State::kAtRest; }
  bool traded() const { return traded_; }
  // Whether the sidebar still draws the pane as its own: ended from elsewhere,
  // it has to be told.
  bool sidebar_holds() const { return sidebar_holds_; }

  // What is drawn.
  const Pose& pose() const { return pose_; }
  bool held_shown() const { return held_shown_; }
  double shadow() const { return shadow_; }
  Point sibling_offset() const {
    return {trade_.sibling.x * slide_, trade_.sibling.y * slide_};
  }

 private:
  enum class State {
    kIdle,
    kCarried,
    kInSidebar,
    kAwaitingSidebar,
    kSettling,
    kAtRest,
  };

  void Settle(bool traded, double now, bool still) {
    state_ = State::kSettling;
    state_at_ = still ? now - kSettleMs : now;
    settle_from_ = pose_;
    SetTraded(traded, now);
    held_shown_ = true;
  }

  void SetTraded(bool traded, double now) {
    if (traded_ == traded) {
      return;
    }
    traded_ = traded;
    slide_from_ = slide_;
    slide_at_ = now;
  }

  void SlideSibling(double now, bool still) {
    const double to = traded_ ? 1 : 0;
    if (slide_ == to) {
      return;
    }
    const double elapsed = still ? kSlideMs : now - slide_at_;
    slide_ = elapsed >= kSlideMs
                 ? to
                 : Mix(slide_from_, to, EaseOut(elapsed, kSlideMs));
  }

  State state_ = State::kIdle;
  Rect held_;
  Rect sibling_;
  Point grab_;
  Trade trade_;
  Swing swing_;
  Pose pose_;
  Pose settle_from_;
  bool traded_ = false;
  bool held_shown_ = true;
  bool sidebar_holds_ = false;
  bool leaving_ = false;
  // Until the pointer is out of the sidebar again.
  bool refused_ = false;
  double shadow_ = 0;
  double slide_from_ = 0;
  double slide_ = 0;
  Point told_;
  double pointer_x_ = 0;
  // Unset until the first frame.
  std::optional<double> last_carry_;
  double lifted_at_ = 0;
  double slide_at_ = 0;
  double state_at_ = 0;
};

}  // namespace zan::pane_drag

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PANE_DRAG_POLICY_H_
