// Mock host: card, backdrop and promotion effects.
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
  double prev_w = 0.0;
  for (int w = 0; w <= 2560; ++w) {
    const auto c = pm::FinalCard(w, 800);
    Check(c.w >= prev_w, "a wider panel never has a narrower card", w);
    prev_w = c.w;
  }
  Check(pm::FinalCard(300, 800).w == 276 && pm::FinalCard(400, 800).w == 360 &&
            pm::FinalCard(600, 800).w == 480 && pm::FinalCard(600, 800).x == 60 &&
            pm::FinalCard(1440, 900).w == 1152 && pm::FinalCard(1440, 900).x == 144 &&
            pm::FinalCard(2560, 800).w == 1200 && pm::FinalCard(2560, 800).x == 680,
        "width clamps");

  for (int w = 0; w <= 2560; ++w) {
    for (int h : {0, 15, 40, 41, 42, 65, 66, 120, 501, 800}) {
      const auto card = pm::FinalCard(w, h);
      Check(card.w >= 0 && card.w <= w && card.h >= 0 && card.h <= h &&
                std::abs(2 * card.x + card.w - w) <= 1 &&
                std::abs(2 * card.y + card.h - h) <= 1,
            "centered");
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
        const auto end = motion.At(interrupt + 240);
        Check(!motion.At(interrupt + 239).finished && end.finished &&
                  Near(end.card.x, origin.x) && Near(end.card.y, origin.y) &&
                  Near(end.card.scale, 0.22) && end.card_opacity == 0 &&
                  end.backdrop == 0,
              "reverse to anchor");
        // Seen going back, not faded away where it was.
        const auto half = motion.At(interrupt + 140);
        Check(Near(half.card_opacity, a.card_opacity) &&
                  half.card.scale <= a.card.scale &&
                  (interrupt < 280 || half.card.scale < 0.5),
              "whole for most of the way back");
        double scale = a.card.scale, behind = a.backdrop;
        for (int t = 0; t <= 240; t += 4) {
          const auto f = motion.At(interrupt + t);
          Check(f.card.scale <= scale + 1e-9 && f.backdrop <= behind + 1e-9 &&
                    scale - f.card.scale < 0.12,
                "back without a jump", t);
          scale = f.card.scale;
          behind = f.backdrop;
        }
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
