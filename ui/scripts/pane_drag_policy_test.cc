#include "chrome/browser/ui/zan/zan_pane_drag_policy.h"

#include <cassert>
#include <cmath>
#include <initializer_list>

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

}  // namespace

int main() {
  TestTradeKeepsSizesAndGap();
  TestTradeStacked();
  TestTradeTakesACrossingAndHolds();
  TestCardHangsFromThePointer();
  TestSettlingEndsAtRest();
  TestSwing();
  return 0;
}
