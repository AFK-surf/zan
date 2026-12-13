// Offline C++20 unit test for the Peek motion model (`zan_peek_motion_policy.h`):
// uniform scale + opacity card expansion (no non-uniform WebView stretching),
// synchronized card/backdrop close (zero lingering veil), fixed rail position
// (rail_offset_x == 0, zero per-frame SetWindowPos), Open as Tab pulse, Split
// View drop, and rail geometry.
// Evidence tier: Mock host (pure math; the widget maps a Frame to paint).

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_peek_motion_policy.h"

namespace {

namespace pm = zan::peek_motion;

int g_checks = 0;

void Check(bool ok, const char* what, double t = -1) {
  ++g_checks;
  if (!ok) {
    std::fprintf(stderr, "PEEK_MOTION_FAIL: %s (t=%.3f)\n", what, t);
    std::exit(1);
  }
}

bool Near(double a, double b, double tol = 1e-6) {
  return std::abs(a - b) <= tol * std::max(1.0, std::abs(b));
}

constexpr double kPanelW = 1600, kPanelH = 1000, kViewportH = 1056;
// "Confirm" at 12 DIP medium as the host measures it; the room it keeps.
constexpr double kWords = 47.3;
const double kRoom = pm::RightRoom(kWords);

void TestSprings() {
  // The opening spring is tuned to settle at kDurationMs (260 ms).
  Check(Near(pm::OpeningSpring().duration_ms, pm::kDurationMs),
        "opening settles at kDurationMs");
  Check(pm::OpeningSpring().progress.back() == 1, "opening lands on 1");
  Check(pm::kRailInOffset == 0, "rail stays fixed (no per-frame slide)");
  Check(pm::kContentFadeOutMs == pm::kCloseDurationMs &&
            pm::kBackgroundCloseVisualMs == pm::kCloseDurationMs,
        "close card fade and background restore share one duration");
}

void TestUniformOrigin() {
  const pm::Rect card = pm::FinalCard(kPanelW, kPanelH, kRoom);
  const pm::Rect centered = pm::UniformOrigin(card, 0, 0, /*has_anchor=*/false);
  Check(Near(centered.w / card.w, pm::kCardStartScale) &&
            Near(centered.h / card.h, pm::kCardStartScale),
        "centered origin uses uniform scale");
  Check(Near(centered.x + centered.w / 2, card.x + card.w / 2) &&
            Near(centered.y + centered.h / 2, card.y + card.h / 2),
        "centered origin keeps card center");
  // Extreme anchor is clamped to +/- kAnchorMaxOffset.
  const pm::Rect biased = pm::UniformOrigin(card, 0, 0, /*has_anchor=*/true);
  Check(Near(biased.w / card.w, pm::kCardStartScale) &&
            Near(biased.h / card.h, pm::kCardStartScale),
        "biased origin stays uniform");
  const double dx = (biased.x + biased.w / 2) - (card.x + card.w / 2);
  const double dy = (biased.y + biased.h / 2) - (card.y + card.h / 2);
  Check(Near(dx, -pm::kAnchorMaxOffset) && Near(dy, -pm::kAnchorMaxOffset),
        "anchor bias clamped");
}

void TestOpenUniformAndFixedRail() {
  pm::Motion motion(kPanelW, kPanelH, kViewportH, kRoom);
  const pm::Rect card = pm::FinalCard(kPanelW, kPanelH, kRoom);
  const pm::Rect origin = pm::UniformOrigin(card, 300, 200, /*has_anchor=*/true);
  motion.BeginOpen(1000);
  Check(!motion.At(1000).background_active, "awaiting shows the live page");
  motion.StartArc(1000, origin);
  const pm::Frame first = motion.At(1000);
  Check(Near(first.card.sx, pm::kCardStartScale) &&
            Near(first.card.sy, pm::kCardStartScale),
        "starts at uniform kCardStartScale");
  Check(Near(first.content_opacity, 0.0), "fades in from 0");
  // Every frame of opening keeps sx == sy (zero non-uniform WebView stretch)
  // and rail_offset_x == 0 (zero per-frame SetWindowPos).
  for (double t = 0; t <= pm::kDurationMs + 200; t += 8.0) {
    const pm::Frame f = motion.At(1000 + t);
    Check(Near(f.card.sx, f.card.sy, 1e-6), "uniform scale throughout open", t);
    Check(f.rail_offset_x == 0, "fixed rail position throughout open", t);
    Check(f.content_opacity >= 0 && f.content_opacity <= 1, "opacity clamped", t);
  }
  const pm::Frame faded = motion.At(1000 + pm::kContentFadeInMs);
  Check(Near(faded.content_opacity, 1.0), "content fully opaque at kContentFadeInMs");
  const pm::Frame last = motion.At(1000 + pm::kDurationMs);
  Check(Near(last.card.x, card.x) && Near(last.card.y, card.y) &&
            Near(last.card.sx, 1) && Near(last.card.sy, 1),
        "lands on the final card");
  Check(last.at_rest && !motion.At(1000 + pm::kDurationMs - 1).at_rest,
        "at rest at kDurationMs");
  Check(motion.At(1000 + pm::kDurationMs + 300).settled, "settled after rail fade");
}

void TestCloseBeforeArc() {
  pm::Motion motion(kPanelW, kPanelH, kViewportH, kRoom);
  motion.BeginOpen(0);
  motion.BeginClose(20);
  Check(motion.closing() && motion.At(20).finished, "nothing shown: ends at once");
}

void TestSynchronizedClose() {
  pm::Motion motion(kPanelW, kPanelH, kViewportH, kRoom);
  const pm::Rect card = pm::FinalCard(kPanelW, kPanelH, kRoom);
  const pm::Rect origin = pm::UniformOrigin(card, 300, 200, /*has_anchor=*/true);
  motion.BeginOpen(0);
  motion.StartArc(0, origin);
  motion.BeginClose(5000);  // long at rest
  Check(motion.closing(), "closing");
  // Card opacity and background restore progress in lockstep (zero veil lag),
  // scale stays uniform, and rail never moves horizontally.
  for (double t = 0; t <= pm::kCloseDurationMs; t += 10.0) {
    const pm::Frame f = motion.At(5000 + t);
    const double expected_progress = pm::EaseOut(t / pm::kCloseDurationMs);
    Check(Near(f.card.sx, f.card.sy, 1e-6), "uniform scale throughout close", t);
    Check(f.rail_offset_x == 0, "fixed rail position throughout close", t);
    Check(Near(f.content_opacity, 1.0 - expected_progress),
          "card opacity tracks close progress", t);
    Check(Near(f.background_opacity,
               pm::kBackgroundOpacity +
                   (1.0 - pm::kBackgroundOpacity) * expected_progress),
          "background opacity tracks close progress", t);
    Check(Near(f.background_scale,
               pm::kBackgroundScale +
                   (1.0 - pm::kBackgroundScale) * expected_progress),
          "background scale tracks close progress", t);
  }
  const pm::Frame done = motion.At(5000 + pm::kCloseDurationMs);
  Check(done.finished && !motion.At(5000 + pm::kCloseDurationMs - 1).finished,
        "finished at kCloseDurationMs");
  Check(Near(done.content_opacity, 0.0) && Near(done.background_scale, 1.0) &&
            Near(done.background_opacity, 1.0) && Near(done.rail_opacity, 0.0),
        "card, rail, and background all finish together");
}

void TestCloseWhileOpening() {
  // Interrupted mid-open: the close starts smoothly from what is on screen.
  pm::Motion motion(kPanelW, kPanelH, kViewportH, kRoom);
  const pm::Rect card = pm::FinalCard(kPanelW, kPanelH, kRoom);
  const pm::Rect origin = pm::UniformOrigin(card, 300, 200, /*has_anchor=*/true);
  motion.BeginOpen(0);
  motion.StartArc(0, origin);
  const pm::Frame shown = motion.At(80);
  motion.BeginClose(80);
  const pm::Frame start = motion.At(80);
  Check(Near(start.card.x, shown.card.x) && Near(start.card.y, shown.card.y) &&
            Near(start.card.sx, shown.card.sx) && Near(start.card.sy, shown.card.sy),
        "no jump at the interruption");
  Check(Near(start.background_scale, shown.background_scale) &&
            Near(start.background_opacity, shown.background_opacity) &&
            Near(start.content_opacity, shown.content_opacity),
        "background and page continue");
  const pm::Frame end = motion.At(80 + pm::kCloseDurationMs);
  Check(end.finished && Near(end.background_scale, 1.0) &&
            Near(end.background_opacity, 1.0) && Near(end.content_opacity, 0.0),
        "finishes cleanly");
  Check(end.rail_opacity == 0, "buttons never flash in");
}

void TestCubicBezier() {
  Check(pm::EaseInOut(0) == 0 && pm::EaseInOut(1) == 1, "ease-in-out ends");
  Check(Near(pm::EaseInOut(0.5), 0.5), "ease-in-out symmetric");
  Check(Near(pm::Ease(0.25), 0.40851059, 1e-6), "css ease");
  Check(pm::EaseOut(0.5) > 0.5, "ease-out leads");
}


// Split View drop (Zen's animateBrowserDrop: Motion spring, duration 0.2 s,
// bounce 0.4, delay 0.1 s, first keyframe held through the delay), from the
// Motion build Zen vendors: t, scale, opacity.
struct DropGolden {
  double t, scale, opacity;
};
const std::vector<DropGolden> kSplitDrop = {
    {0, 0.970000000000, 0.00000000000},
    {50, 0.970000000000, 0.00000000000},
    {99, 0.970000000000, 0.00000000000},
    {100, 0.970000000000, 0.00000000000},
    {108.333, 0.972614620686, 0.0871540228754},
    {116.667, 0.978492278400, 0.283075946666},
    {125, 0.985310211839, 0.510340394619},
    {150, 0.999945494663, 0.998183155449},
    {175, 1.00278557762, 1.00000000000},
    {200, 1.00110781641, 1.00000000000},
    {250, 0.999750544647, 0.991684821568},
    {299, 1.00001453831, 1.00000000000},
    {300, 1.00000000000, 1.00000000000},
    {350, 1.00000000000, 1.00000000000},
};
// Open as Tab pulse: keyframes [1, 1.005, 1], 250 ms ease-in-out.
const std::vector<std::pair<double, double>> kPulse = {
    {0, 1.00000000000},
    {25, 1.00019722454},
    {62.5, 1.00129161931},
    {100, 1.00331883870},
    {125, 1.00500000000},
    {150, 1.00331883870},
    {187.5, 1.00129161931},
    {225, 1.00019722454},
    {250, 1.00000000000},
    {300, 1.00000000000},

};

void TestSplitDropAndPulse() {
  for (const DropGolden& g : kSplitDrop) {
    const pm::Drop d = pm::SplitDrop(g.t);
    Check(Near(d.scale, g.scale), "split drop scale", g.t);
    Check(Near(d.opacity, g.opacity), "split drop opacity", g.t);
  }
  for (const auto& [t, scale] : kPulse) {
    Check(Near(pm::ExpandPulse(t), scale), "expand pulse", t);
  }
}

// The room kept right of the card and how the card gives it up: Zen's centered
// 80% wherever its margin holds the rail and the whole Close pill; else moved
// left (at least 12 DIP kept on its left); only then narrowed; never negative.
void TestRightRoom() {
  Check(Near(kRoom, 12 + 32 + 8 + kWords + 4), "room from the real words");
  Check(pm::RightRoom(0) == 56 && pm::RightRoom(200) == 12 + 32 + 8 + 64 + 4,
        "at least the rail, words capped at 64");
  // Roomy: untouched (0.1 W >= room from 1034 DIP on).
  for (double w : {1034.0, 1035.0, 1600.0, 1601.0, 3000.0}) {
    const pm::Rect c = pm::FinalCard(w, 900, kRoom);
    Check(Near(c.w, 0.8 * w) && Near(c.x, 0.1 * w), "Zen's card when roomy", w);
  }
  // 800: keeps 640 DIP, moved about 24 left.
  const pm::Rect c800 = pm::FinalCard(800, 900, kRoom);
  Check(Near(c800.w, 640) && Near(80 - c800.x, kRoom - 80), "800: 640 wide, moved left", 800);
  for (double w : {100.0, 120.0, 400.0, 401.0, 559.0, 560.0, 561.0, 800.0, 801.0,
                   1032.0, 1033.0}) {
    const pm::Rect c = pm::FinalCard(w, 900, kRoom);
    Check(c.x >= 0 && c.w >= 0, "never negative", w);
    Check(w - (c.x + c.w) >= kRoom - 1e-9 || c.w == 0, "room kept on the right", w);
    Check(c.x >= 12 - 1e-9 || w - kRoom < 12, "12 DIP on the left", w);
    Check(c.w <= 0.8 * w + 1e-9, "never wider than Zen's", w);
    if (c.w < 0.8 * w - 1e-9) {
      Check(Near(c.x, 12) || w - kRoom < 12, "narrowed only once fully left", w);
    }
  }
}

// One integer layout for every width (odd and even, both sides of every
// threshold) and height: the whole Close pill, at every step, within the
// content area and its room; each button's visible center inside its own
// rect and no other, never on the card (the backdrop would take it).
void TestRailLayout() {
  std::vector<double> heights = {900.0, 1601.0};
  for (int h = 0; h <= 200; ++h) {
    heights.push_back(h);
  }
  heights.push_back(119.5);
  for (double w : {100.0, 400.0, 401.0, 559.0, 560.0, 561.0, 799.0, 800.0, 801.0,
                   1032.0, 1033.0, 1034.0, 1600.0, 1601.0}) {
    int last_shown = 0;
    for (double h : heights) {
      for (int step = 0; step <= 10; ++step) {
        const pm::Pill pill = pm::ConfirmPill(pm::Ease(step / 10.0), kWords);
        const pm::RailLayout l = pm::LayOutRail(w, h, kRoom, pill.extra());
        const int ih = static_cast<int>(std::floor(h));
        // As many as fit: three from 112 DIP (4 DIP apart), two from 76, one from 32.
        const int want = ih >= 112 ? 3 : ih >= 76 ? 2 : ih >= 32 ? 1 : 0;
        Check(l.shown == want, "buttons that fit", h);
        if (step == 0 && h <= 200) {
          Check(last_shown <= l.shown, "more room never shows fewer", h);
          last_shown = l.shown;
        }
        if (l.shown == 0) {
          continue;
        }
        Check(l.column.x == l.card.x + l.card.w, "rail right of the card", w);
        // Zen's 12 DIP apart and 15 down; lower, evenly spaced and higher (15 down or up to the bottom).
        Check(l.gap == (ih >= 144 ? 12 : l.gap) && l.gap <= 12 && l.gap >= (l.shown > 1 ? 4 : 0) &&
                  l.column.h == l.shown * 32 + (l.shown + 1) * l.gap &&
                  l.column.y == std::min(15, ih - l.column.h) && l.column.y >= 0,
              "spaced and placed as Zen, or evenly when lower", h);
        const pm::IntRect& close = l.buttons[0];
        Check(close.w == 32 + static_cast<int>(std::lround(pill.extra())), "pill as wide as laid out", w);
        if (w >= 12 + kRoom) {
          Check(close.x + close.w + 4 <= w + 1, "the whole pill in the content area", w);
        }
        // What the Invar surface is told (the first button's corner in it and the gap) lays out every
        // button it draws exactly where the native one is pressed.
        const int left = close.x - l.surface.x, top = close.y - l.surface.y;
        Check(l.surface.y >= 0 && l.surface.y + l.surface.h <= ih, "surface inside the area, top to bottom", h);
        Check(l.surface.x + l.surface.w <= static_cast<int>(w), "surface cut at the edge", w);
        for (size_t i = 0; i < 3; ++i) {
          const pm::IntRect& b = l.buttons[i];
          if (static_cast<int>(i) >= l.shown) {
            Check(b.w == 0 && b.h == 0, "a button that does not fit is empty", h);
            continue;
          }
          Check(b.y >= 0 && b.y + b.h <= ih, "every button whole inside the area", h);
          Check(b.x == l.surface.x + left && b.y == l.surface.y + top + static_cast<int>(i) * (32 + l.gap),
                "drawn where pressed", h);
          Check(b.y >= l.surface.y && b.y + b.h <= l.surface.y + l.surface.h, "drawn inside the surface", h);
          const double cx = b.x + b.w / 2.0, cy = b.y + b.h / 2.0;
          Check(!l.card.Contains(cx, cy), "never on the card", w);
          for (size_t j = 0; j < 3; ++j) {
            Check(l.buttons[j].Contains(cx, cy) == (i == j), "its own button only", w);
          }
        }
      }
    }
  }
  // The leader's case: 120 DIP high keeps all three, the last ending inside it.
  const pm::RailLayout low = pm::LayOutRail(800, 120, kRoom, 0);
  Check(low.shown == 3 && low.gap == 6 && low.buttons[2].y + 32 == 114, "120 DIP: 6 apart, last ends at 114");
  // The pill only grows right: its circle never moves.
  const pm::RailLayout rest = pm::LayOutRail(800, 900, kRoom, 0);
  const pm::RailLayout open = pm::LayOutRail(800, 900, kRoom, 8 + kWords);
  Check(rest.buttons[0].x == open.buttons[0].x, "the circle stays");
  Check(pm::ConfirmPill(1, 90).label == 64, "words capped at 64 DIP");
  Check(pm::ConfirmPill(0.5, kWords).label == 32 && pm::ConfirmPill(0.5, kWords).gap == 4,
        "half way: min(words, 32) and 4");
}

void TestRailInput() {
  pm::Motion motion(kPanelW, kPanelH, kViewportH, kRoom);
  const pm::Rect card = pm::FinalCard(kPanelW, kPanelH, kRoom);
  motion.BeginOpen(0);
  motion.StartArc(0, pm::UniformOrigin(card, 300, 200, true));
  Check(!motion.At(pm::kRailInDelayMs - 10).rail_input,
        "invisible buttons take no input");
  Check(motion.At(pm::kRailInDelayMs + 40).rail_input,
        "fading-in buttons take input");
  Check(motion.At(1000).rail_input, "buttons take input at rest");
  motion.BeginClose(1000);
  Check(!motion.At(1000).rail_input && !motion.At(1100).rail_input,
        "closing buttons take no input");
}

void TestResize() {
  // At rest, then resized: a close starts from the new card.
  pm::Motion motion(kPanelW, kPanelH, kViewportH, kRoom);
  const pm::Rect orig = pm::UniformOrigin(pm::FinalCard(kPanelW, kPanelH, kRoom),
                                          300, 200, true);
  motion.BeginOpen(0);
  motion.StartArc(0, orig);
  motion.Resize(1000, 1200, 800, 900);
  const pm::Frame rest = motion.At(1000);
  const pm::Rect card = pm::FinalCard(1200, 800, kRoom);
  Check(rest.at_rest && rest.settled && Near(rest.card.x, card.x) &&
            Near(rest.card.sx, 1) && Near(rest.background_scale, 0.97) &&
            Near(rest.rail_opacity, 1),
        "settled at the new size");
  motion.BeginClose(2000);
  const pm::Frame start = motion.At(2000);
  Check(Near(start.card.x, card.x) && Near(start.card.sx, 1),
        "close starts from the new card");
  Check(motion.At(2000 + pm::kCloseDurationMs).finished, "and still ends");
  // Mid-opening: settles at once.
  pm::Motion opening(kPanelW, kPanelH, kViewportH, kRoom);
  opening.BeginOpen(0);
  opening.StartArc(0, orig);
  opening.Resize(100, 900, 700, 800);
  Check(opening.At(100).at_rest, "mid-opening resize lands");
  // Mid-closing: ends.
  pm::Motion closing(kPanelW, kPanelH, kViewportH, kRoom);
  closing.BeginOpen(0);
  closing.StartArc(0, orig);
  closing.BeginClose(1000);
  closing.Resize(1100, 900, 700, 800);
  Check(closing.At(1100).finished, "mid-closing resize ends the close");
}

void TestNarrowWindow() {
  // 800 DIP: the card keeps 640 DIP, moved left, and the motion lands on it.
  pm::Motion motion(800, 600, 700, kRoom);
  const pm::Rect card = pm::FinalCard(800, 600, kRoom);
  motion.BeginOpen(0);
  motion.StartArc(0, pm::UniformOrigin(card, 100, 100, true));
  const pm::Frame f = motion.At(pm::kDurationMs);
  Check(Near(card.w, 640) && Near(f.card.x, card.x) && Near(f.card.sx, 1),
        "narrow card lands");
}

}  // namespace

int main() {
  TestSprings();
  TestUniformOrigin();
  TestCubicBezier();
  TestOpenUniformAndFixedRail();
  TestSynchronizedClose();
  TestCloseWhileOpening();
  TestCloseBeforeArc();
  TestSplitDropAndPulse();
  TestRightRoom();
  TestRailLayout();
  TestRailInput();
  TestResize();
  TestNarrowWindow();
  std::printf("peek_motion_policy_test: PASS (%d checks)\n", g_checks);
  return 0;
}
