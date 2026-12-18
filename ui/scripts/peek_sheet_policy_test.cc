// Mock host: the Dia-style Peek card, its top bar and its motion.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "chrome/browser/ui/zan/zan_peek_sheet_policy.h"

namespace {

namespace pm = zan::peek_motion;
namespace ps = zan::peek_sheet;

int g_checks = 0;

void Check(bool ok, const char* what, double at = -1) {
  ++g_checks;
  if (!ok) {
    std::fprintf(stderr, "PEEK_SHEET_FAIL: %s (at=%.3f)\n", what, at);
    std::exit(1);
  }
}

bool Near(double a, double b, double tol = 1e-6) {
  return std::abs(a - b) <= tol * std::max(1.0, std::abs(b));
}

bool Same(const pm::IntRect& r, int x, int y, int w, int h) {
  return r.x == x && r.y == y && r.w == w && r.h == h;
}

bool Empty(const pm::IntRect& r) {
  return r.w == 0 && r.h == 0;
}

void TestCard() {
  // 80% of the panel, centred, 12 DIP above and below.
  const pm::Rect c = ps::FinalSheet(1000, 760);
  Check(c.x == 100 && c.y == 12 && c.w == 800 && c.h == 736, "1000x760 card");
  Check(ps::FinalSheet(2000, 900).w == 1200, "width capped at 1200");
  // Narrow panels keep 12 DIP each side; the width never shrinks as the
  // panel grows.
  Check(ps::FinalSheet(400, 600).w == 360, "360 minimum");
  Check(ps::FinalSheet(300, 600).w == 276 && ps::FinalSheet(300, 600).x == 12,
        "narrow: 12 DIP margins");
  double last = -1;
  for (int w = 0; w <= 2400; ++w) {
    const pm::Rect r = ps::FinalSheet(w, 700);
    Check(r.w >= last, "monotonic width", w);
    Check(w < 24 || (r.x >= 12 && r.x + r.w <= w - 12 + 0.5), "inside margins",
          w);
    last = r.w;
  }
  // Never taller than the panel, never shorter than its bar where it fits.
  Check(ps::FinalSheet(800, 30).h == 30, "short panel");
  Check(ps::FinalSheet(800, 60).h == 40, "bar height kept");
}

void TestBar() {
  // A 1000 DIP panel: an 800 DIP card, every button.
  ps::SheetLayout l = ps::LayOutSheet(1000, 760, true);
  Check(Same(l.card, 100, 12, 800, 736), "card");
  Check(Same(l.header, 100, 12, 800, 40), "bar surface");
  Check(Same(l.page, 100, 52, 800, 696), "page under the bar");
  Check(Same(l.buttons[ps::kBack], 6, 6, 28, 28), "back");
  Check(Same(l.buttons[ps::kForward], 42, 6, 28, 28), "forward");
  Check(Same(l.buttons[ps::kReload], 78, 6, 28, 28), "reload");
  Check(Same(l.buttons[ps::kClose], 766, 6, 28, 28), "close");
  Check(Same(l.buttons[ps::kSplit], 730, 6, 28, 28), "split");
  Check(Same(l.buttons[ps::kExpand], 694, 6, 28, 28), "expand");
  Check(Same(l.url, 118, 0, 564, 40), "address");
  Check(l.show_nav && l.show_expand && l.show_split, "all shown");
  // The corners of the buttons are concentric with the card's.
  Check(ps::kButtonRadius == ps::kCardRadius - ps::kInset, "concentric");
  // Symmetric: Close as far from the right edge as Back from the left.
  Check(l.card.w - (l.buttons[ps::kClose].x + 28) == l.buttons[ps::kBack].x,
        "symmetric edges");

  // No Split View when the active tab cannot split.
  l = ps::LayOutSheet(1000, 760, false);
  Check(!l.show_split && Empty(l.buttons[ps::kSplit]), "split off");
  Check(Same(l.buttons[ps::kExpand], 730, 6, 28, 28), "expand next to close");
  Check(Same(l.url, 118, 0, 600, 40), "address wider");

  // Confirm: Close widens to the left, the rest moves with it.
  l = ps::LayOutSheet(1000, 760, true, 63.6);
  Check(Same(l.buttons[ps::kClose], 702, 6, 92, 28), "confirm pill");
  Check(Same(l.buttons[ps::kSplit], 666, 6, 28, 28), "split moved");
  Check(Same(l.url, 118, 0, 500, 40), "address narrower");

  // What gives way as the card narrows: Split View, then the navigation,
  // then Open as Tab; Close stays. The address keeps 96 DIP meanwhile.
  bool split = true, nav = true, expand = true;
  for (int w = 2400; w >= 0; --w) {
    l = ps::LayOutSheet(w, 600, true);
    if (l.card.w < 40) {
      continue;
    }
    Check(!(l.show_split && !l.show_nav), "split goes before nav", w);
    Check(!(l.show_nav && !l.show_expand), "nav goes before expand", w);
    Check(!(split && !l.show_split) || nav, "order", w);
    Check(split || !l.show_split, "split never comes back narrower", w);
    Check(nav || !l.show_nav, "nav never comes back narrower", w);
    Check(expand || !l.show_expand, "expand never comes back narrower", w);
    split = l.show_split;
    nav = l.show_nav;
    expand = l.show_expand;
    if (l.show_expand) {
      Check(l.url.w >= ps::kUrlMinWidth, "address room", w);
    }
    const int left = l.show_split    ? l.buttons[ps::kSplit].x
                     : l.show_expand ? l.buttons[ps::kExpand].x
                                     : l.buttons[ps::kClose].x;
    Check(l.url.x + l.url.w <= left - ps::kUrlGap || l.url.w == 0,
          "address clear of the actions", w);
    Check(!l.show_nav || l.url.x == 118, "address after the navigation", w);
    Check(l.show_nav || l.url.x == 18, "address at the start", w);
  }
  Check(!split && !nav && !expand, "all but close gone at the narrowest");
  // The thresholds, exactly (cards of 332, 296 and 196 DIP).
  Check(ps::LayOutSheet(356, 600, true).show_split, "split at 356");
  Check(!ps::LayOutSheet(355, 600, true).show_split, "no split at 355");
  Check(ps::LayOutSheet(320, 600, true).show_nav, "nav at 320");
  Check(!ps::LayOutSheet(319, 600, true).show_nav, "no nav at 319");
  Check(ps::LayOutSheet(220, 600, true).show_expand, "expand at 220");
  Check(!ps::LayOutSheet(219, 600, true).show_expand, "no expand at 219");
  Check(Same(ps::LayOutSheet(200, 600, true).buttons[ps::kClose], 142, 6, 28,
             28),
        "close alone");
  // Too short for the bar: no bar, the page fills the card.
  l = ps::LayOutSheet(800, 30, true);
  Check(Empty(l.header) && Empty(l.buttons[ps::kClose]), "no bar");
  Check(Same(l.page, l.card.x, l.card.y, l.card.w, l.card.h), "page is card");
}

void TestCurves() {
  Check(ps::ExpoOut(0) == 0 && Near(ps::ExpoOut(1), 1), "expo ends");
  // Dia's way in (measured): 31% at 1 frame, 69% at 50 ms, 92% at 100 ms.
  Check(std::abs(ps::ExpoOut(16.667 / 150) - 0.31) < 0.03, "expo 1 frame");
  Check(std::abs(ps::ExpoOut(50.0 / 150) - 0.69) < 0.03, "expo 50 ms");
  Check(std::abs(ps::ExpoOut(100.0 / 150) - 0.92) < 0.03, "expo 100 ms");
  // Dia's way out (measured): 17%, 43%, 69%, gone at the 4th frame.
  Check(std::abs(ps::CloseCurve(16.667 / 90) - 0.15) < 0.04, "close 1");
  Check(std::abs(ps::CloseCurve(33.333 / 90) - 0.43) < 0.04, "close 2");
  Check(std::abs(ps::CloseCurve(50.0 / 90) - 0.71) < 0.04, "close 3");
  double last = 0;
  for (int i = 0; i <= 100; ++i) {
    const double v = ps::ExpoOut(i / 100.0);
    const double c = ps::CloseCurve(i / 100.0);
    Check(v >= last && v <= 1 + 1e-12 && c >= 0 && c <= 1, "monotonic", i);
    last = v;
  }
}

void TestMotion() {
  const pm::Rect card = ps::FinalSheet(1000, 760);
  ps::SheetMotion m(1000, 760);
  Check(!m.started(), "awaiting");
  pm::Frame f = m.At(0);
  Check(f.card_opacity == 0 && f.scrim_opacity == 0 && !f.settled,
        "nothing shows before");

  // From the link at (300, 200), 35% of the card centred on it.
  const pm::Rect o = ps::Origin(card, 300, 200, true);
  Check(Near(o.w, 280) && Near(o.x, 160) && Near(o.y, 200 - 736 * 0.35 / 2),
        "origin");
  m.StartArc(1000, o);
  f = m.At(1000);
  Check(Near(f.card.scale, ps::kStartScale) && Near(f.card.x, o.x) &&
            f.card_opacity == 0,
        "first frame at the link");
  double last_scale = 0;
  for (double t = 0; t < 149.9; t += 1000.0 / 60) {
    f = m.At(1000 + t);
    Check(f.card.scale >= last_scale && f.card.scale <= 1, "grows, no overshoot",
          t);
    Check(!f.at_rest, "not yet at rest", t);
    last_scale = f.card.scale;
  }
  f = m.At(1000 + 50);
  Check(f.card_opacity == 1 && f.content_opacity > 0.5, "opaque by 50 ms");
  f = m.At(1000 + 150);
  Check(f.at_rest && f.settled && Near(f.card.scale, 1) &&
            Near(f.card.x, card.x) && Near(f.card.y, card.y) &&
            f.scrim_opacity == 1 && f.content_opacity == 1,
        "lands at 150 ms");

  // Close from rest: back into the link in 90 ms, fading over its second half.
  m.BeginClose(2000);
  Check(m.closing(), "closing");
  f = m.At(2000 + 20);
  Check(f.card_opacity == 1 && f.card.scale < 1, "first half still opaque");
  f = m.At(2000 + 60);
  Check(f.card_opacity < 1 && f.card_opacity > 0, "fading");
  f = m.At(2000 + 90);
  Check(f.finished && f.settled && f.card_opacity == 0 &&
            f.scrim_opacity == 0 && Near(f.card.scale, ps::kStartScale) &&
            Near(f.card.x, o.x),
        "back at the link at 90 ms");

  // A close mid-open goes back from where the card is.
  ps::SheetMotion n(1000, 760);
  n.StartArc(0, o);
  const pm::Frame mid = n.At(40);
  n.BeginClose(40);
  f = n.At(40);
  Check(Near(f.card.scale, mid.card.scale) && Near(f.card.x, mid.card.x),
        "close starts where the open was");
  // Resized while opening: lands at once on the new card.
  ps::SheetMotion r(1000, 760);
  r.StartArc(0, o);
  r.Resize(30, 1200, 800);
  f = r.At(30);
  const pm::Rect big = ps::FinalSheet(1200, 800);
  Check(f.at_rest && Near(f.card.x, big.x) && Near(f.card.scale, 1),
        "resize lands");
  // The sheet is faster than the floating rail's motion both ways.
  Check(ps::kOpenMs < pm::kDurationMs && ps::kCloseMs < pm::kCloseDurationMs,
        "faster than the rail");
}

void TestLook() {
  // The bar's ground is the card's: one surface, no seam.
  Check(ps::kCardLight.r == 255 && ps::kCardDark.r == 0x1B &&
            ps::kCardDark.g == 0x1D && ps::kCardDark.b == 0x1F,
        "card grounds");
  Check(ps::kVeilLight.a < ps::kVeilDark.a, "lighter veil in light");
  // The shadow fits in the panel's 12 DIP margin round the card: 2.5 sigma
  // (blur / 2) + drop stays within the margin + the card's own radius.
  Check(ps::kShadowLight.blur / 2 * 2.5 / 2 + ps::kShadowLight.dy <=
            ps::kCardMargin + ps::kCardRadius,
        "shadow within the margin");
}

}  // namespace

int main() {
  TestCard();
  TestBar();
  TestCurves();
  TestMotion();
  TestLook();
  std::printf("peek_sheet_policy_test: PASS (%d checks)\n", g_checks);
}
