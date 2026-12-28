#include "chrome/browser/ui/zan/zan_pane_drag_policy.h"

#include <cassert>
#include <cmath>
#include <initializer_list>
#include <vector>

using namespace zan::pane_drag;

namespace {

bool Near(double a, double b, double by = 1e-6) {
  return std::abs(a - b) <= by;
}

// Panes of 300 and 500 with a gap of 8: each keeps its size, the gap stays.
void TestTradeKeepsSizesAndGap() {
  const Rect a{10, 4, 300, 600}, b{318, 4, 500, 600};
  const Trade first = ComputeTrade(a, b);
  assert(!first.stacked && first.held_first);
  assert(Near(b.x + first.sibling.x, 10));
  assert(Near(a.x + first.held.x + a.w, 818));
  assert(Near((a.x + first.held.x) - (b.x + first.sibling.x + b.w), 8));
  assert(first.held.y == 0 && first.sibling.y == 0);
  const Trade second = ComputeTrade(b, a);
  assert(!second.held_first);
  assert(Near(second.held.x, first.sibling.x));
  assert(Near(second.sibling.x, first.held.x));
}

void TestTradeStacked() {
  const Rect a{0, 0, 800, 200}, b{0, 208, 800, 400};
  const Trade t = ComputeTrade(a, b);
  assert(t.stacked && t.held_first);
  assert(t.held.x == 0 && t.sibling.x == 0);
  assert(Near(b.y + t.sibling.y, 0));
  assert(Near(a.y + t.held.y + a.h, 608));
}

void TestTradeTakesACrossingAndHolds() {
  const Rect a{0, 0, 400, 600}, b{400, 0, 400, 600};
  const Trade t = ComputeTrade(a, b);
  assert(!WantsTrade(a, b, t, {200, 0}, false));
  assert(!WantsTrade(a, b, t, {400 + kSwapSlackDip, 0}, false));
  assert(WantsTrade(a, b, t, {401 + kSwapSlackDip, 0}, false));
  // Held still about the middle it stays as it is, either way.
  assert(WantsTrade(a, b, t, {400, 0}, true));
  assert(!WantsTrade(a, b, t, {400, 0}, false));
  assert(!WantsTrade(a, b, t, {399 - kSwapSlackDip, 0}, true));
  const Trade back = ComputeTrade(b, a);
  assert(!WantsTrade(b, a, back, {600, 0}, false));
  assert(WantsTrade(b, a, back, {300, 0}, false));
}

void TestCardHangsFromThePointer() {
  const Rect held{400, 0, 400, 600};
  const Pose at_once = CarriedPose({420, 16}, 0, 0);
  assert(at_once.scale == 1 && at_once.at.x == 420 && at_once.at.y == 16);
  const Pose lifted = CarriedPose({420, 16}, kLiftMs, 3);
  assert(Near(lifted.scale, kCardScale) && lifted.angle == 3);
  const Point c = CardCenter(held, {20, 16}, {420, 16});
  assert(Near(c.x, 420 + 180 * kCardScale));
  assert(Near(c.y, 16 + 284 * kCardScale));
}

void TestSettlingEndsAtRest() {
  const Rect a{0, 0, 300, 600}, b{308, 0, 500, 600};
  const Trade t = ComputeTrade(a, b);
  const Pose from = CarriedPose({700, 300}, kLiftMs, -5);
  for (bool traded : {false, true}) {
    const Pose rest = RestingPose(a, {20, 16}, t, traded);
    const Pose start = SettlingPose(from, rest, 0);
    assert(start.at == from.at && start.scale == from.scale);
    const Pose end = SettlingPose(from, rest, kSettleMs);
    assert(Near(end.at.x, (traded ? 508 : 0) + 20) && Near(end.at.y, 16));
    assert(end.scale == 1 && end.angle == 0);
  }
}

// Thrown the way it is carried, past straight once as it stops, then still;
// the same whatever the frame rate, and never past its limit.
void TestSwing() {
  for (double dt : {1000.0 / 60, 1000.0 / 120, 90.0}) {
    Swing s;
    for (double at = 0; at < 600; at += dt) {
      s.Step(-3000, dt);
      assert(std::abs(s.angle) <= kMaxTiltDeg);
    }
    assert(s.angle < -kMaxTiltDeg * 0.8);
    double most = 0;
    for (double at = 0; at < 2000; at += dt) {
      s.Step(0, dt);
      most = s.angle > most ? s.angle : most;
    }
    assert(most > 0.3 && most < kMaxTiltDeg / 2);
    assert(Near(s.angle, 0, 0.01));
  }
  Swing late;
  late.Step(5000, 60000);
  assert(std::isfinite(late.angle) && late.angle <= kMaxTiltDeg);
}

// A drag as ZanPaneDrag runs it: 60 frames a second, the sidebar the 200 left
// of two panes of 400, what it is told kept, and how often the drag ended.
struct Drag {
  Course course;
  double now = 1000;
  Point at{210, 10};
  std::vector<Phase> told;
  int finished = 0;

  explicit Drag(bool still = false) : still(still) {
    course.Start({200, 0, 400, 700}, {600, 0, 400, 700}, {10, 10}, at.x, now);
    Frames(20);
    assert(course.held_shown() && Near(course.pose().scale, kCardScale));
  }
  void Frame() {
    now += 16;
    if (course.in_hand()) {
      if (const auto phase = course.Track(now, at, at.x < 200)) {
        told.push_back(*phase);
      }
      course.Carry(now, at, still);
    } else if (course.Coast(now, still)) {
      assert(course.at_rest());
      AssertAtRest();
      finished += course.End();
    }
  }
  void Frames(int n) {
    while (n-- > 0) {
      Frame();
    }
  }
  void To(Point p, int frames) {
    at = p;
    Frames(frames);
  }
  void IntoSidebar() {
    To({50, 200}, 4);
    assert(told == std::vector<Phase>{Phase::kMove});
    assert(!course.held_shown() && course.sidebar_holds());
  }
  void Release() {
    if (const auto phase = course.Release(now, still)) {
      told.push_back(*phase);
    }
  }
  void Cancel() {
    if (const auto phase = course.CallOff()) {
      told.push_back(*phase);
    }
    course.GoBack(now, still);
  }
  void Interrupt(Interruption why) {
    if (Course::EndsAtOnce(why)) {
      finished += course.End();
    } else {
      Cancel();
    }
  }
  // The last frame is drawn as the panes will be laid out, in full view.
  void AssertAtRest() const {
    const double held_by = course.traded() ? 400 : 0;
    assert(Near(course.pose().at.x, 210 + held_by));
    assert(Near(course.pose().at.y, 10));
    assert(course.pose().scale == 1 && course.pose().angle == 0);
    assert(course.held_shown() && Near(course.shadow(), 0));
    assert(Near(course.sibling_offset().x, -held_by));
  }
  // Every end comes to this, however often it is ended again.
  void AssertOver(bool traded) {
    assert(finished == 1 && course.over() && course.traded() == traded);
    for (Interruption why :
         {Interruption::kWindowInactive, Interruption::kWindowHidden,
          Interruption::kWindowClosing, Interruption::kPaneGone}) {
      Interrupt(why);
    }
    Release();
    course.OnAnswer(Answer::kStays, now, still);
    Frames(40);
    assert(finished == 1 && course.over());
  }

  bool still;
};

void TestLetGoOverThePanes() {
  for (bool still : {false, true}) {
    Drag there(still);
    there.To({900, 100}, 30);
    assert(Near(there.course.sibling_offset().x, -400));
    there.Release();
    there.Frames(40);
    there.AssertOver(true);

    Drag back(still);
    back.To({900, 100}, 30);
    back.To({210, 10}, 30);
    back.Release();
    back.Frames(40);
    assert(back.told.empty());
    back.AssertOver(false);

    Drag cancelled(still);
    cancelled.To({900, 100}, 30);
    cancelled.Cancel();
    cancelled.Frames(40);
    cancelled.AssertOver(false);
  }
}

// Reduced motion turned off again right after a trade: the sibling, already
// there, does not go back to slide.
void TestSiblingStaysWhereItGot() {
  Drag d(true);
  d.To({900, 100}, 1);
  assert(Near(d.course.sibling_offset().x, -400));
  d.still = false;
  d.Frames(1);
  assert(Near(d.course.sibling_offset().x, -400));
}

void TestInAndOutOfTheSidebar() {
  Drag d;
  // The card is seen until the row it becomes can be there.
  d.To({50, 200}, 1);
  assert(d.course.held_shown());
  d.Frames(3);
  assert(!d.course.held_shown());
  // Held still it is told nothing more; moved, it is.
  d.Frames(10);
  assert(d.told.size() == 1);
  d.To({50, 220}, 1);
  assert(d.told.size() == 2 && d.told.back() == Phase::kMove);
  d.To({300, 200}, 1);
  assert(d.told.back() == Phase::kLeave);
  assert(d.course.held_shown() && !d.course.sidebar_holds());
  d.Release();
  d.Frames(40);
  assert(d.told.size() == 3);
  d.AssertOver(false);
}

void TestLetGoInTheSidebar() {
  // It leaves: the Split View ends the drag, and the sidebar is told no more.
  Drag leaves;
  leaves.IntoSidebar();
  leaves.Release();
  assert(leaves.told.back() == Phase::kDrop);
  leaves.course.OnAnswer(Answer::kLeaves, leaves.now, false);
  assert(!leaves.course.sidebar_holds() && !leaves.course.held_shown());
  leaves.Interrupt(Interruption::kPaneGone);
  leaves.AssertOver(false);
  assert(leaves.told.size() == 2);

  for (Answer answer : {Answer::kStays, Answer::kRefused}) {
    Drag d;
    d.IntoSidebar();
    d.Release();
    d.course.OnAnswer(answer, d.now, false);
    assert(d.course.held_shown());
    d.Frames(40);
    d.AssertOver(false);
  }

  Drag unanswered;
  unanswered.IntoSidebar();
  unanswered.Release();
  unanswered.Frames(20);
  assert(unanswered.finished == 0);
  unanswered.Frames(60);
  unanswered.AssertOver(false);
}

// Called off by the sidebar itself, it is not told what it said.
void TestSidebarCallsItOff() {
  Drag d;
  d.IntoSidebar();
  d.course.OnAnswer(Answer::kStays, d.now, false);
  d.Frames(40);
  assert(d.told.size() == 1);
  d.AssertOver(false);
}

// The rows covered: carried on in full view, and not offered again until it has
// been out of the sidebar.
void TestCoveredSidebar() {
  Drag d;
  d.To({50, 200}, 1);
  d.course.OnAnswer(Answer::kRefused, d.now, false);
  d.To({60, 210}, 10);
  assert(d.told.size() == 1 && d.course.held_shown());
  d.To({900, 100}, 30);
  d.To({50, 200}, 4);
  assert(d.told.size() == 2 && !d.course.held_shown());
  d.course.OnAnswer(Answer::kRefused, d.now, false);
  assert(d.course.held_shown());
  d.To({900, 100}, 30);
  d.Release();
  d.Frames(40);
  d.AssertOver(true);
}

// No release ever comes. A window that is only left shows the pane going back;
// anything else ends it there and then. Over the sidebar, the sidebar is told:
// here, or, where the drag is dropped, by the header, which sees it still holds.
void TestCutShort() {
  for (bool in_sidebar : {false, true}) {
    for (Interruption why :
         {Interruption::kWindowInactive, Interruption::kWindowHidden,
          Interruption::kWindowClosing, Interruption::kPanesLaidOut,
          Interruption::kPaneGone, Interruption::kLayerGone,
          Interruption::kCompositorGone}) {
      Drag d;
      if (in_sidebar) {
        d.IntoSidebar();
      }
      d.Interrupt(why);
      if (why == Interruption::kWindowInactive) {
        assert(d.finished == 0 && d.course.held_shown());
        assert(!d.course.sidebar_holds());
        assert(d.told.empty() || d.told.back() == Phase::kLeave);
        d.Frames(40);
      } else {
        assert(d.finished == 1 && d.course.sidebar_holds() == in_sidebar);
      }
      const bool holds = d.course.sidebar_holds();
      assert(!holds || d.told.back() == Phase::kMove);
      assert(d.finished == 1 && d.course.over() && !d.course.traded());
    }
  }
  // Cut short on its way back.
  Drag settling;
  settling.Release();
  settling.Frames(3);
  settling.Interrupt(Interruption::kPanesLaidOut);
  settling.AssertOver(false);
}

// The sidebar answers, or the Split View ends, before being told returns.
void TestAnsweredWhileTold() {
  Drag moved;
  moved.at = {50, 200};
  assert(moved.course.Track(moved.now += 16, moved.at, true) == Phase::kMove);
  moved.course.OnAnswer(Answer::kStays, moved.now, false);
  moved.course.Carry(moved.now, moved.at, false);
  moved.Frames(40);
  moved.AssertOver(false);

  Drag left;
  left.IntoSidebar();
  left.at = {300, 200};
  assert(left.course.Track(left.now += 16, left.at, false) == Phase::kLeave);
  left.course.OnAnswer(Answer::kStays, left.now, false);
  left.course.Carry(left.now, left.at, false);
  assert(!left.course.in_hand());
  left.Frames(40);
  left.AssertOver(false);

  Drag ended;
  ended.IntoSidebar();
  assert(ended.course.CallOff() == Phase::kLeave);
  ended.Interrupt(Interruption::kPaneGone);
  ended.course.GoBack(ended.now, false);
  ended.AssertOver(false);
}

}  // namespace

int main() {
  TestTradeKeepsSizesAndGap();
  TestTradeStacked();
  TestTradeTakesACrossingAndHolds();
  TestCardHangsFromThePointer();
  TestSettlingEndsAtRest();
  TestSwing();
  TestLetGoOverThePanes();
  TestSiblingStaysWhereItGot();
  TestInAndOutOfTheSidebar();
  TestLetGoInTheSidebar();
  TestSidebarCallsItOff();
  TestCoveredSidebar();
  TestCutShort();
  TestAnsweredWhileTold();
  return 0;
}
