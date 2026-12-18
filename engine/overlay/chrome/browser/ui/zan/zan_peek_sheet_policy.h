#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PEEK_SHEET_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PEEK_SHEET_POLICY_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>

#include "chrome/browser/ui/zan/zan_peek_motion_policy.h"

// Peek as Dia 1.61 draws it (60fps captures, 2026-12-15): one card, its
// controls in a bar along its own top (Back, Forward, Reload, the address;
// Open as Tab, Split View, Close), no buttons outside it. The card grows out
// of the link fast and settles without overshoot, and shrinks back into it
// faster still. Pure C++20 so offline tests check what the host lays out and
// what shell_ui's `build_peek_rail` (mode "sheet") draws, to the point.
//
// It stands beside the floating-rail policy (zan_peek_motion_policy.h's
// FinalCard / LayOutRail / Motion) until the host switches; nothing here
// changes what a host of today lays out.
namespace zan::peek_sheet {

namespace pm = ::zan::peek_motion;

// Card: 12 DIP from the panel's edges, 80% of its width (at most 1200).
inline constexpr int kCardMargin = 12;
inline constexpr int kCardMinWidth = 360;
inline constexpr int kCardMaxWidth = 1200;
inline constexpr double kCardWidthShare = 0.80;
inline constexpr int kCardRadius = 12;

// Bar: 40 DIP; 28 DIP buttons 6 DIP in from the card's edges, so their
// corners (6) are concentric with the card's (12 - 6); 8 DIP between them,
// 12 around the address, which keeps at least kUrlMinWidth before a button
// gives way (Split View first, then Back/Forward/Reload, then Open as Tab;
// Close always stays).
inline constexpr int kHeaderHeight = 40;
inline constexpr int kInset = 6;
inline constexpr int kButton = 28;
inline constexpr int kButtonRadius = kCardRadius - kInset;
inline constexpr int kGap = 8;
inline constexpr int kUrlGap = 12;
inline constexpr int kUrlMinWidth = 96;
inline constexpr int kIcon = 16;

// Motion (ms). Open: an exponential ease-out from 35% at the link, landing
// at kOpenMs (Dia's card covers 69% of its way in 50 ms, 92% in 100 ms).
// Close: back into the link along cubic-bezier(0.25, 0, 0.5, 1), fading out
// over its second half.
inline constexpr double kOpenMs = 150;
inline constexpr double kOpenRate = 3.3;
inline constexpr double kCloseMs = 90;
inline constexpr double kStartScale = 0.35;
inline constexpr double kCardFadeMs = 50;
inline constexpr double kPageFadeMs = 100;
inline constexpr double kCloseFadeFrom = 0.5;

// Backdrop veil and card edge (RGBA, alpha 0..255): a light cool wash that
// keeps the page behind legible in light; a deeper one in dark. The card
// casts a soft shadow (blur, drop, alpha) and, in dark, a faint light rim.
struct Rgba {
  uint8_t r = 0, g = 0, b = 0, a = 0;
};
inline constexpr Rgba kVeilLight{236, 241, 246, 107};
inline constexpr Rgba kVeilDark{12, 14, 18, 158};
inline constexpr Rgba kRimLight{0, 0, 0, 15};
inline constexpr Rgba kRimDark{255, 255, 255, 26};
inline constexpr Rgba kCardLight{255, 255, 255, 255};
inline constexpr Rgba kCardDark{0x1B, 0x1D, 0x1F, 255};
struct Shadow {
  double blur = 0, dy = 0;
  uint8_t alpha = 0;
};
inline constexpr Shadow kShadowLight{24, 6, 40};
inline constexpr Shadow kShadowDark{24, 6, 102};

inline double ExpoOut(double t) {
  return (1 - std::exp(-kOpenRate * pm::Clamp01(t))) /
         (1 - std::exp(-kOpenRate));
}
inline double CloseCurve(double t) {
  return pm::CubicBezier(0.25, 0, 0.5, 1, t);
}

// The card at rest; width strictly monotonic in the panel's width.
inline pm::Rect FinalSheet(double panel_w, double panel_h) {
  const double pw = std::max(0.0, panel_w);
  const double ph = std::max(0.0, panel_h);
  const double room = std::max(0.0, pw - 2 * kCardMargin);
  const double w = std::clamp(std::round(pw * kCardWidthShare),
                              std::min(room, double{kCardMinWidth}),
                              std::min(room, double{kCardMaxWidth}));
  const double h = std::clamp(ph - 2 * kCardMargin,
                              std::min(ph, double{kHeaderHeight}), ph);
  return {std::round((pw - w) / 2), std::round((ph - h) / 2), w, h};
}

inline pm::Rect Origin(pm::Rect card, double x, double y, bool anchored) {
  const double w = card.w * kStartScale;
  const double h = card.h * kStartScale;
  return {(anchored ? x : card.x + card.w / 2) - w / 2,
          (anchored ? y : card.y + card.h / 2) - h / 2, w, h};
}

enum Button : size_t { kBack, kForward, kReload, kExpand, kSplit, kClose, kCount };

// `card`, `header` (the bar's surface) and `page` in panel coordinates;
// `buttons` and `url` in the bar's. A button not shown is empty.
struct SheetLayout {
  pm::IntRect card;
  pm::IntRect header;
  pm::IntRect page;
  std::array<pm::IntRect, kCount> buttons{};
  pm::IntRect url;
  bool show_nav = false;
  bool show_expand = false;
  bool show_split = false;
};

// `close_extra`: what the Close pill's words add to its width (its Confirm).
inline SheetLayout LayOutSheet(double panel_w,
                               double panel_h,
                               bool split_enabled,
                               double close_extra = 0) {
  SheetLayout l;
  l.card = pm::Snap(FinalSheet(panel_w, panel_h));
  if (l.card.w <= 0 || l.card.h < kHeaderHeight) {
    l.page = l.card;
    return l;
  }
  l.header = {l.card.x, l.card.y, l.card.w, kHeaderHeight};
  l.page = {l.card.x, l.card.y + kHeaderHeight, l.card.w,
            l.card.h - kHeaderHeight};
  const int close_w =
      kButton + static_cast<int>(std::lround(std::max(0.0, close_extra)));
  const int close_x = l.card.w - kInset - close_w;
  if (close_x < kInset) {
    return l;
  }
  l.buttons[kClose] = {close_x, kInset, close_w, kButton};
  constexpr int kStep = kButton + kGap;
  constexpr int kNavEnd = kInset + 3 * kButton + 2 * kGap;
  // The address's width with `nav` shown and `actions` buttons left of Close.
  const auto url_room = [&](bool nav, int actions) {
    return close_x - actions * kStep - kUrlGap - kUrlGap -
           (nav ? kNavEnd : kInset);
  };
  l.show_expand = url_room(false, 1) >= kUrlMinWidth;
  const int expand = l.show_expand ? 1 : 0;
  l.show_nav = url_room(true, expand) >= kUrlMinWidth;
  l.show_split = split_enabled && l.show_nav &&
                 url_room(true, expand + 1) >= kUrlMinWidth;
  int left = close_x;
  if (l.show_split) {
    left -= kStep;
    l.buttons[kSplit] = {left, kInset, kButton, kButton};
  }
  if (l.show_expand) {
    left -= kStep;
    l.buttons[kExpand] = {left, kInset, kButton, kButton};
  }
  if (l.show_nav) {
    for (size_t i = kBack; i <= kReload; ++i) {
      l.buttons[i] = {kInset + static_cast<int>(i) * kStep, kInset, kButton,
                      kButton};
    }
  }
  const int url_x = (l.show_nav ? kNavEnd : kInset) + kUrlGap;
  l.url = {url_x, 0, std::max(0, left - kUrlGap - url_x), kHeaderHeight};
  return l;
}

// The card's way in and out, as pm::Motion's (same frames, same phases) but
// on the sheet's card and timing.
class SheetMotion {
 public:
  SheetMotion(double panel_w, double panel_h) : w_(panel_w), h_(panel_h) {}
  void StartArc(double now, pm::Rect origin) {
    origin_ = origin;
    start_ = now;
    phase_ = Phase::kOpening;
  }
  void BeginClose(double now) {
    if (phase_ != Phase::kOpening) {
      return;
    }
    from_ = At(now);
    start_ = now;
    phase_ = Phase::kClosing;
  }
  void Resize(double now, double w, double h) {
    if (phase_ == Phase::kOpening) {
      const double x = w_ > 0 ? (origin_.x + origin_.w / 2) / w_ : 0.5;
      const double y = h_ > 0 ? (origin_.y + origin_.h / 2) / h_ : 0.5;
      origin_ = Origin(FinalSheet(w, h), x * w, y * h, true);
      start_ = now - kOpenMs;
    } else if (phase_ == Phase::kClosing) {
      phase_ = Phase::kClosed;
    }
    w_ = w;
    h_ = h;
  }
  bool started() const { return phase_ != Phase::kAwaiting; }
  bool closing() const { return phase_ >= Phase::kClosing; }

  pm::Frame At(double now) const {
    pm::Frame f;
    const pm::Rect card = FinalSheet(w_, h_);
    f.card = {card.x, card.y, 1};
    if (phase_ == Phase::kAwaiting || phase_ == Phase::kClosed) {
      f.finished = f.settled = phase_ == Phase::kClosed;
      return f;
    }
    const double t = std::max(0.0, now - start_);
    const pm::Frame::Transform origin{origin_.x, origin_.y, kStartScale};
    pm::Frame::Transform from = origin;
    pm::Frame::Transform to = f.card;
    double p;
    if (closing()) {
      from = from_.card;
      to = origin;
      p = CloseCurve(t / kCloseMs);
      const double fade =
          pm::Clamp01((p - kCloseFadeFrom) / (1 - kCloseFadeFrom));
      f.scrim_opacity = from_.scrim_opacity * (1 - p);
      f.card_opacity = from_.card_opacity * (1 - fade);
      f.content_opacity = from_.content_opacity;
      f.finished = f.settled = t >= kCloseMs;
    } else {
      p = ExpoOut(t / kOpenMs);
      f.scrim_opacity = p;
      f.card_opacity = pm::EaseOut(t / kCardFadeMs);
      f.content_opacity = pm::EaseOut(t / kPageFadeMs);
      f.at_rest = f.settled = t >= kOpenMs;
    }
    f.card = {std::lerp(from.x, to.x, p), std::lerp(from.y, to.y, p),
              std::lerp(from.scale, to.scale, p)};
    return f;
  }

 private:
  enum class Phase { kAwaiting, kOpening, kClosing, kClosed };
  double w_, h_;
  Phase phase_ = Phase::kAwaiting;
  pm::Rect origin_;
  double start_ = 0;
  pm::Frame from_;
};

}  // namespace zan::peek_sheet

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PEEK_SHEET_POLICY_H_
