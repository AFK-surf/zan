// Mock host: card, rail, backdrop and promotion effects.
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

void TestCubicBezier() {
  Check(pm::EaseInOut(0) == 0 && pm::EaseInOut(1) == 1, "ease-in-out ends");
  Check(Near(pm::EaseInOut(0.5), 0.5), "ease-in-out symmetric");
  Check(Near(pm::Ease(0.25), 0.40851059, 1e-6), "css ease");
  Check(pm::EaseOut(0.5) > 0.5, "ease-out leads");
}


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

void TestLayout() {
  // 1280x800 reference: centered 1024x776 card, floating 34pt right rail at x=1166, y=20/64/108.
  const auto l = pm::LayOutRail(1280, 800, true);
  Check(l.card.x == 128 && l.card.y == 12 && l.card.w == 1024 &&
            l.card.h == 776 && l.shown == 3 && l.show_split && l.full &&
            l.gap == pm::kRailGap,
        "1280x800 reference");
  Check(l.buttons[pm::kClose].x == 1166 && l.buttons[pm::kClose].y == 20 &&
            l.buttons[pm::kClose].w == 34 && l.buttons[pm::kClose].h == 34 &&
            l.buttons[pm::kExpand].x == 1166 && l.buttons[pm::kExpand].y == 64 &&
            l.buttons[pm::kSplit].x == 1166 && l.buttons[pm::kSplit].y == 108,
        "1280x800 floating right rail positions");
  Check(l.rail_surface.x == 1154 && l.rail_surface.y == 8 &&
            l.rail_surface.w == 58 && l.rail_surface.h == 146 &&
            l.inset_left == 12 && l.inset_top == 12,
        "1280x800 popup surface is 58x146 with 12pt shadow room on all 4 sides");
  Check(l.rail_surface.x == l.card.x + l.card.w + 2,
        "popup left edge sits 2pt clear of card right edge");

  // Strict monotonicity of FinalCard width across 0..2560 DIP (no 471->472 jump).
  double prev_w = 0.0;
  for (int w = 0; w <= 2560; ++w) {
    const auto c = pm::FinalCard(w, 800);
    Check(c.w >= prev_w, "FinalCard width strictly non-decreasing across 0..2560", w);
    prev_w = c.w;
  }
  Check(pm::FinalCard(471, 800).w == 377 && pm::FinalCard(472, 800).w == 378 &&
            pm::FinalCard(600, 800).w == 480 && pm::FinalCard(600, 800).x == 60 &&
            pm::FinalCard(1440, 900).w == 1152 && pm::FinalCard(1440, 900).x == 144 &&
            pm::FinalCard(2560, 800).w == 1200 && pm::FinalCard(2560, 800).x == 680,
        "monotonic width checkpoints and 600..2560 centering");

  // 360x800 narrow window (#610 minimum width): card 288pt at x=12, rail 314..348,
  // all 4 shadow sides == 12pt, zero overlap or clip.
  const auto n360 = pm::LayOutRail(360, 800, true);
  Check(n360.card.x == 12 && n360.card.w == 288 && n360.shown == 3 &&
            n360.show_split && n360.buttons[pm::kClose].x == 314 &&
            n360.buttons[pm::kClose].x + n360.buttons[pm::kClose].w == 348 &&
            n360.rail_surface.x == 302 && n360.rail_surface.w == 58 &&
            n360.rail_surface.x >= n360.card.x + n360.card.w + 2 &&
            360 - (n360.buttons[pm::kClose].x + 34) == pm::kRailRoom &&
            n360.inset_left == pm::kRailRoom && n360.inset_top == pm::kRailRoom,
        "360x800 preserves full 12pt shadow room on all 4 sides");

  // 1280x142 low window: 3 buttons compressed to gap=8, top/bottom shadow pads == 12pt.
  const auto low142 = pm::LayOutRail(1280, 142, true);
  Check(low142.shown == 3 && low142.gap == 8 && low142.rail_surface.w == 58 &&
            low142.rail_surface.y == 0 && low142.rail_surface.h == 142 &&
            low142.buttons[pm::kClose].y == 12 &&
            low142.buttons[pm::kSplit].y + 34 == 130 &&
            142 - (low142.buttons[pm::kSplit].y + 34) == pm::kRailRoom,
        "1280x142 keeps all 3 buttons with full 12pt top/bottom shadow room");

  // 1280x120 low window: drops cleanly to 2 buttons with gap=10 and >=12pt shadow room on all 4 sides.
  const auto low120 = pm::LayOutRail(1280, 120, true);
  Check(low120.shown == 2 && !low120.show_split && low120.gap == 10 &&
            low120.rail_surface.w == 58 && low120.rail_surface.h == 102 &&
            low120.buttons[pm::kClose].y >= pm::kRailRoom &&
            120 - (low120.buttons[pm::kExpand].y + 34) >= pm::kRailRoom,
        "1280x120 degrades to 2 buttons with full 12pt shadow room on all 4 sides");

  // Further vertical cutoffs: 138 (3 @ gap=6), 98 (2 @ gap=6), 97 (1), 58 (1), 57 (0).
  Check(pm::LayOutRail(1280, 138, true).shown == 3 &&
            pm::LayOutRail(1280, 138, true).gap == 6 &&
            pm::LayOutRail(1280, 137, true).shown == 2 &&
            pm::LayOutRail(1280, 98, true).shown == 2 &&
            pm::LayOutRail(1280, 98, true).gap == 6 &&
            pm::LayOutRail(1280, 97, true).shown == 1 &&
            pm::LayOutRail(1280, 58, true).shown == 1 &&
            pm::LayOutRail(1280, 57, true).shown == 0,
        "vertical degradation thresholds preserve 12pt shadow room");

  // Ultra-narrow (< 104 DIP) degrades cleanly to shown = 0 with no negative sizes.
  const auto u103 = pm::LayOutRail(103, 800, true);
  const auto u104 = pm::LayOutRail(104, 800, true);
  Check(u103.shown == 0 && !u103.full && u103.rail_surface.w == 0 && u104.shown == 3,
        "104 DIP rail cutoff");

  // Exhaustive sweep across widths 0..2560, heights, and split availability.
  for (int w = 0; w <= 2560; ++w) {
    for (int h : {0, 15, 57, 58, 97, 98, 120, 137, 138, 142, 154, 501, 800}) {
      auto card = pm::FinalCard(w, h);
      Check(card.w >= 0 && card.x >= 0 && card.x + card.w <= w &&
                card.h >= 0 && card.y >= 0 && card.y + card.h <= h,
            "card inside panel");
      if (w >= 600) {
        Check(std::abs(2 * card.x + card.w - w) <= 1, "centered on >= 600 DIP panels");
      }
      Check(std::abs(2 * card.y + card.h - h) <= 1, "vertically centered");
      for (bool split : {true, false}) {
        const auto a = pm::LayOutRail(w, h, split);
        Check(a.card.x == card.x && a.card.w == card.w, "stationary card");
        Check(!a.show_split || (split && a.shown == 3), "split eligibility");
        Check(a.shown >= 0 && a.shown <= (split ? 3 : 2), "shown bounds");
        if (w < 104 || h < pm::kRailButtonSize + 2 * pm::kRailRoom) {
          Check(a.shown == 0, "no rail below cutoff");
        }
        if (a.shown == 0) {
          Check(a.rail_surface.w == 0 && a.rail_surface.h == 0, "empty surface when hidden");
          for (size_t i = 0; i < pm::kCount; ++i) {
            Check(a.buttons[i].w == 0 && a.buttons[i].h == 0, "empty buttons when hidden");
          }
          continue;
        }
        const int stack_h =
            a.shown * pm::kRailButtonSize + (a.shown - 1) * a.gap;
        Check(a.rail_surface.w == pm::kRailButtonSize + 2 * pm::kRailRoom &&
                  a.rail_surface.h == stack_h + 2 * pm::kRailRoom &&
                  a.inset_left == pm::kRailRoom &&
                  a.inset_top == pm::kRailRoom &&
                  a.rail_surface.x >= a.card.x + a.card.w + 2 &&
                  a.rail_surface.x >= 0 && a.rail_surface.y >= 0 &&
                  a.rail_surface.x + a.rail_surface.w <= w &&
                  a.rail_surface.y + a.rail_surface.h <= h,
              "unclipped popup surface with 12pt shadow room on all 4 sides");
        int prev_bottom = 0;
        for (size_t i = 0; i < pm::kCount; ++i) {
          const auto& b = a.buttons[i];
          if (static_cast<int>(i) >= a.shown) {
            Check(b.w == 0 && b.h == 0, "unshown button empty");
            continue;
          }
          Check(b.x == a.rail_surface.x + a.inset_left &&
                    b.y == a.rail_surface.y + a.inset_top +
                               static_cast<int>(i) * (pm::kRailButtonSize + a.gap) &&
                    b.w == pm::kRailButtonSize && b.h == pm::kRailButtonSize &&
                    b.x >= a.card.x + a.card.w + pm::kRailCardGap &&
                    w - (b.x + b.w) >= pm::kRailRoom &&
                    b.y >= pm::kRailRoom && h - (b.y + b.h) >= pm::kRailRoom &&
                    b.y >= prev_bottom,
                "1:1 button and surface coordinates with >= 12pt 4-side shadow room");
          prev_bottom = b.y + b.h;
        }
      }
    }
  }
}

void TestMotion() {
  const auto card = pm::FinalCard(1280, 800);
  for (int x : {0, 640, 1234}) {
    for (int y : {0, 400, 799}) {
      auto origin = pm::UniformOrigin(card, x, y, true);
      Check(Near(origin.x + origin.w / 2, x) && Near(origin.y + origin.h / 2, y),
            "exact edge anchor");
      for (int interrupt : {0, 33, 100, 279, 280, 900}) {
        pm::Motion motion(1280, 800);
        Check(!motion.At(0).at_rest && motion.At(0).card_opacity == 0, "awaiting");
        motion.StartArc(0, origin);
        Check(Near(motion.At(0).card.scale, 0.22), "start scale");
        Check(motion.At(100).card.scale > 0.22 + 0.78 * 0.7, "early displacement");
        Check(motion.At(17).card_opacity > 0.4 && motion.At(17).card.scale < 0.4,
              "seen near the link before it has grown");
        Check(!motion.At(279).at_rest && motion.At(280).settled &&
                  motion.At(280).card.x == card.x && motion.At(280).card.y == card.y &&
                  motion.At(280).backdrop == 1,
              "land at 280 ms");
        const auto a = motion.At(interrupt);
        motion.BeginClose(interrupt);
        const auto b = motion.At(interrupt);
        Check(Near(a.card.x, b.card.x) && Near(a.card.y, b.card.y) &&
                  Near(a.card.scale, b.card.scale) && Near(a.card_opacity, b.card_opacity) &&
                  Near(a.backdrop, b.backdrop), "continuous interruption");
        const auto end = motion.At(interrupt + 180);
        Check(!motion.At(interrupt + 179).finished && end.finished &&
                  Near(end.card.x, origin.x) && Near(end.card.y, origin.y) &&
                  end.card_opacity == 0 && end.backdrop == 0, "reverse to anchor");
      }
    }
  }
  const auto still = pm::PagesBehind(0), back = pm::PagesBehind(1);
  Check(still.scale == 1 && still.opacity == 1 && Near(back.scale, 0.98) &&
            Near(back.opacity, 0.45),
        "the pages behind: untouched, then see-through and smaller");
  pm::Motion resize(1280, 800);
  const auto center = pm::UniformOrigin(card, 0, 0, false);
  Check(Near(center.x + center.w / 2, 640) && Near(center.y + center.h / 2, 400),
        "keyboard center");
  resize.StartArc(0, center);
  resize.Resize(10, 800, 600);
  Check(resize.At(10).settled, "resize lands");
  resize.BeginClose(20);
  resize.Resize(30, 1200, 800);
  Check(resize.At(30).finished, "resize ends closing");
}
}  // namespace

int main() {
  TestCubicBezier();
  TestSplitDropAndPulse();
  TestLayout();
  TestMotion();
  std::printf("peek_motion_policy_test: PASS (%d checks)\n", g_checks);
}
