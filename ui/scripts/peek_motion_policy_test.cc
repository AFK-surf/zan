// Mock host: card, backdrop, promotion pulse and the way to and from Split View.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>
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

void TestPulse() {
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

void TestSwitch() {
  // `ready`: when the pages are drawn where they go; never, in the last.
  for (const std::optional<double> ready :
       {std::optional<double>(0), std::optional<double>(90),
        std::optional<double>(500), std::optional<double>()}) {
    for (const bool to_split : {true, false}) {
      pm::SwitchFrame last = pm::SwitchAt(0, ready, to_split);
      Check(last.move == 0 && last.cover == 1 && !last.done && last.pages == 0,
            "starts as it was");
      double done_at = -1;
      for (int t = 0; t <= 1200; t += 4) {
        const pm::SwitchFrame f = pm::SwitchAt(t, ready, to_split, 40);
        Check(f.move >= last.move - 1e-9 && f.move - last.move < 0.12 &&
                  f.cover <= last.cover + 1e-9 && last.cover - f.cover < 0.08 &&
                  f.pages >= last.pages - 1e-9 && f.done >= last.done &&
                  f.next >= last.next - 1e-9 && f.next - last.next < 0.08 &&
                  f.ahead >= f.move &&
                  Near(f.ahead, pm::SwitchAt(t + 40, ready, to_split).move),
              "one way, without a jump", t);
        if (t < ready.value_or(pm::kSwitchWaitMs)) {
          Check(f.cover == 1, "the pictures stay till the pages are drawn", t);
        }
        Check(f.cover == 1 || (f.move == 1 && f.next == 1),
              "the pages show only once pictures of them lie on them", t);
        Check(to_split ? f.cover == 1 || f.pages == 1 : Near(f.cover + f.pages, 1),
              "the page behind is never missing", t);
        if (f.done && done_at < 0) {
          done_at = t;
          Check(f.move == 1 && f.cover == 0 && f.pages == 1, "ends there", t);
        }
        last = f;
      }
      Check(done_at >= pm::kSwitchMs && done_at < 1000, "ends in time", done_at);
    }
  }
  const pm::Rect a{0, 0, 100, 200}, b{50, 10, 300, 180};
  const pm::Rect m = pm::Between(a, b, 0.5), e = pm::Between(a, b, 1);
  Check(m.x == 25 && m.y == 5 && m.w == 200 && m.h == 190 && e.x == b.x &&
            e.w == b.w && e.h == b.h,
        "between two places");
}

// However late what is drawn comes, the header is as wide as its card.
void TestHeaderLead() {
  for (const int late : {1, 2, 4}) {  // frames
    pm::HeaderLead lead;
    std::vector<int> asked;
    double before = 0;
    for (int frame = 0; frame < 60; ++frame) {
      const double now = frame * 16.0;
      const auto width = [](double t) {
        return static_cast<int>(std::lround(400 + t));
      };
      const int on_screen =
          asked.empty() ? 400 : asked[std::max(0, frame - late)];
      const double ahead = lead.At(now, on_screen);
      Check(now + ahead >= before, "never back", now);
      before = now + ahead;
      asked.push_back(width(now + ahead));
      lead.Ask(now, asked.back());
      if (frame > 30) {
        Check(std::abs(on_screen - width(now)) <= 2, "as wide as the card", now);
      }
    }
  }
}

// A column of text `text_w` wide from `left`, on plain paper.
struct Page {
  int left, text_w;
  int operator()(int x, int y) const {
    const int at = x - left;
    return at < 0 || at >= text_w || y % 24 > 12 ? 250
                                                 : 30 + (at * 37 + y * 11) % 90;
  }
};

void TestPictures() {
  // Laid out for 460 and for 750: at the left, in the middle, and as wide as it
  // may be (560), which is neither.
  const auto place = [](Page narrow, Page wide) {
    return pm::PlaceInWider(narrow, 460, wide, 750, 700);
  };
  Check(place({20, 300}, {20, 300}) == 0, "content at the left stays there");
  Check(place({80, 300}, {225, 300}) == 145, "centered content");
  Check(place({0, 460}, {95, 560}) == 95, "content as wide as it may be");
  Check(place({0, 0}, {0, 0}) == 145, "a blank page: the middle");
  Check(pm::PlaceInWider(Page{0, 9}, 460, Page{0, 9}, 460, 700) == 0,
        "as wide as before");
  Check(pm::LeftMargin(Page{95, 560}, 750, 700) == 95 &&
            pm::LeftMargin(Page{0, 0}, 750, 700) == 0,
        "where content begins");
  Check(pm::GuessPlace(750, 460, 95) == -95 && pm::GuessPlace(750, 460, 200) == -145 &&
            pm::GuessPlace(460, 750, 0) == 145,
        "content never leaves a narrower page");
  for (const double to : {0.0, 95.0, -145.0}) {
    double last = 0;
    for (double t = 0; t <= 1; t += 0.01) {
      const auto at = pm::PlacePictures(t, pm::Clamp01(t * 3 - 1), to / 2, to);
      Check(Near(at.old_x - at.next_x, to), "content lies on content", t);
      Check(std::abs(at.old_x - last) < 4, "without a jump", t);
      last = at.old_x;
    }
    const auto end = pm::PlacePictures(1, 1, to / 2, to);
    Check(Near(end.next_x, 0) && Near(pm::PlacePictures(0, 0, 9, to).old_x, 0),
          "from where the old one lay to where the next one does");
  }
}
}  // namespace

int main() {
  TestCubicBezier();
  TestPulse();
  TestLayout();
  TestMotion();
  TestSwitch();
  TestPictures();
  TestHeaderLead();
  std::printf("peek_motion_policy_test: PASS (%d checks)\n", g_checks);
}
