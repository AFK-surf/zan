#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PEEK_MOTION_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PEEK_MOTION_POLICY_H_

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <limits>
#include <optional>
#include <vector>

namespace zan::peek_motion {

// Time in ms, coordinates in content-area DIP.
inline constexpr double kDurationMs = 280;
inline constexpr double kCloseDurationMs = 240;
// The close goes back the way the opening came: the card stays solid most of
// it, and fades only where it is small again.
inline constexpr double kCloseFadeFrom = 0.62;
inline constexpr double kCardStartScale = 0.22;
// The most one frame moves the motion on: a late frame (the page loading)
// slows it down instead of skipping what would have been seen.
inline constexpr double kMaxStepMs = 34;
// The pages behind an open Peek (Arc: see-through and a little smaller, over
// the window's own frame).
inline constexpr double kPagesOpacity = 0.45;
inline constexpr double kPagesScale = 0.98;
inline constexpr int kCardEdgeMargin = 12;
// Open as Tab: the page, now the tab, pulses 1 -> 1.005 -> 1 (ease-in-out).
inline constexpr double kExpandPulseMs = 250;
inline constexpr double kExpandPulseScale = 1.005;
// Between Peek and Split View: the card and the page behind travel to their
// new places as pictures, then give way to the pages themselves.
inline constexpr double kSwitchMs = 340;
inline constexpr double kSwitchFadeMs = 120;
// The most one frame moves it on (two frames' way at once is seen as a jump).
inline constexpr double kSwitchStepMs = 22;
inline constexpr double kSwitchCoverMs = 60;  // the pictures in, before it moves
inline constexpr double kSwitchWaitMs = 700;  // the most they wait for the pages
// A layer at opacity 0 is never drawn: this one is, and is not seen.
inline constexpr double kUnseen = 0.01;
inline constexpr double kCardRadius = 12;
inline constexpr double kPaneRadius = 8;

struct Rect {
  double x = 0, y = 0, w = 0, h = 0;
};

inline double Clamp01(double v) { return std::clamp(v, 0.0, 1.0); }

// CSS cubic-bezier(x1, y1, x2, y2) at input progress `t`.
inline double CubicBezier(double x1, double y1, double x2, double y2,
                          double t) {
  if (t <= 0 || t >= 1) {
    return Clamp01(t);
  }
  const auto bez = [](double a, double b, double s) {
    return 3 * (1 - s) * (1 - s) * s * a + 3 * (1 - s) * s * s * b + s * s * s;
  };
  double lo = 0, hi = 1, s = t;
  for (int i = 0; i < 64 && std::abs(bez(x1, x2, s) - t) > 1e-9; ++i) {
    (bez(x1, x2, s) < t ? lo : hi) = s;
    s = (lo + hi) / 2;
  }
  return bez(y1, y2, s);
}
inline double EaseInOut(double t) { return CubicBezier(0.42, 0, 0.58, 1, t); }
inline double EaseOut(double t) { return CubicBezier(0, 0, 0.58, 1, t); }
inline double Ease(double t) { return CubicBezier(0.25, 0.1, 0.25, 1, t); }

// `v` at fractional index `index`, linearly interpolated.
template <typename T, typename F>
double At(const std::vector<T>& v, double index, F get) {
  const size_t lo = static_cast<size_t>(std::floor(index));
  const size_t hi = std::min(v.size() - 1, lo + 1);
  return get(v[lo]) + (get(v[hi]) - get(v[lo])) * (index - static_cast<double>(lo));
}
inline double Number(double d) { return d; }
// Evenly spaced keyframes at progress `f`, as Element.animate() samples them.
inline double SampleKeyframes(const std::vector<double>& v, double f) {
  return v.empty() ? 0
                   : At(v, Clamp01(f) * static_cast<double>(v.size() - 1),
                        Number);
}

// The card, centered: four fifths of the panel, and no narrower than 360 DIP
// where the side margins leave it that.
inline Rect FinalCard(double panel_w, double panel_h) {
  const double pw = std::max(0.0, panel_w);
  const double ph = std::max(0.0, panel_h);
  const double h = std::clamp(ph - 24.0, std::min(ph, 42.0), ph);
  const double room = (std::max)(0.0, pw - 2 * kCardEdgeMargin);
  const double w =
      (std::min)({(std::max)(std::round(pw * 0.80), 360.0), room, 1200.0});
  return {std::round((pw - w) / 2.0), std::round((ph - h) / 2.0), w, h};
}

// Keep even an edge click at the exact center of the first frame. The
// viewport clips the part outside instead of pushing the origin inward.
inline Rect UniformOrigin(Rect card, double x, double y, bool anchored) {
  const double w = card.w * kCardStartScale;
  const double h = card.h * kCardStartScale;
  return {(anchored ? x : card.x + card.w / 2) - w / 2,
          (anchored ? y : card.y + card.h / 2) - h / 2, w, h};
}

// The pages behind, `progress` of the way back.
struct Pages {
  double scale = 1, opacity = 1;
};
inline Pages PagesBehind(double progress) {
  const double p = Clamp01(progress);
  return {std::lerp(1.0, kPagesScale, p), std::lerp(1.0, kPagesOpacity, p)};
}

struct Frame {
  struct Transform {
    double x = 0, y = 0, scale = 1;
  } card;
  double card_opacity = 0;
  double content_opacity = 0;
  double backdrop = 0;  // how far the pages behind have receded, 0 to 1
  bool at_rest = false;
  bool settled = false;
  bool finished = false;
};

class Motion {
 public:
  Motion(double panel_w, double panel_h) : w_(panel_w), h_(panel_h) {}
  void StartArc(double now, Rect origin) {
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
      origin_ = UniformOrigin(FinalCard(w, h), x * w, y * h, true);
      start_ = now - kDurationMs;
    } else if (phase_ == Phase::kClosing) {
      phase_ = Phase::kClosed;
    }
    w_ = w;
    h_ = h;
  }
  bool started() const { return phase_ != Phase::kAwaiting; }
  bool closing() const { return phase_ >= Phase::kClosing; }
  Frame At(double now) const;

 private:
  enum class Phase { kAwaiting, kOpening, kClosing, kClosed };
  double w_, h_;
  Phase phase_ = Phase::kAwaiting;
  Rect origin_;
  double start_ = 0;
  Frame from_;
};

// Rects on the pixel grid of DIP.
struct IntRect {
  int x = 0, y = 0, w = 0, h = 0;
  bool Contains(double px, double py) const {
    return px >= x && px < x + w && py >= y && py < y + h;
  }
};
inline IntRect Snap(const Rect& r) {
  const int l = static_cast<int>(std::lround(r.x));
  const int t = static_cast<int>(std::lround(r.y));
  return {l, t, static_cast<int>(std::lround(r.x + r.w)) - l,
          static_cast<int>(std::lround(r.y + r.h)) - t};
}

// One frame of a switch, `t` ms after it began to move. `ready_at`: when the
// pages, laid out for where they go, could be seen: pictures of them take the
// old ones' place on the way, and give way to the pages once arrived.
// `to_split`: the pages lie still in another window (the panes).
struct SwitchFrame {
  double move = 0;   // 0 where it was, 1 where it goes
  double ahead = 0;  // `move`, the header's `lead` later
  double cover = 1;  // the pictures' opacity
  double next = 0;   // how far they are of the pages as they are there
  double pages = 0;  // how far the pages under them are back
  bool done = false;
};
inline SwitchFrame SwitchAt(double t, std::optional<double> ready_at,
                            bool to_split, double lead = 0) {
  const double ready = (std::min)(ready_at.value_or(kSwitchWaitMs), kSwitchWaitMs);
  const double fade_at = (std::max)(ready + kSwitchFadeMs, kSwitchMs);
  const auto way = [](double at) { return CubicBezier(0.4, 0, 0.1, 1, at / kSwitchMs); };
  SwitchFrame f;
  f.move = way(t);
  f.ahead = way(t + lead);
  f.next = EaseInOut(Clamp01((t - ready) / kSwitchFadeMs));
  f.cover = 1 - EaseInOut(Clamp01((t - fade_at) / kSwitchFadeMs));
  // (the panes are whole again under pictures that hide them; behind Peek they
  // are see-through, and take over from theirs)
  f.pages = to_split ? Clamp01((t / kSwitchMs - 0.6) / 0.4) : 1 - f.cover;
  f.done = t >= kSwitchMs && t >= fade_at + kSwitchFadeMs;
  return f;
}
// How far ahead a header is to be drawn for the width it has once that is on
// screen: as late as the widths asked for have come so far (machines differ).
class HeaderLead {
 public:
  // At `now`, `on_screen` wide: what to draw next is for this much later.
  double At(double now, int on_screen) {
    const auto it = std::find_if(
        asked_.rbegin(), asked_.rend(),
        [&](const Asked& a) { return a.width == on_screen; });
    if (it != asked_.rend()) {
      lead_ += std::clamp((std::min)(now - it->at, kMost) - lead_, -kStep, kStep);
      asked_.erase(asked_.begin(), it.base() - 1);
    }
    return lead_;
  }
  void Ask(double now, int width) {
    if (asked_.empty() || asked_.back().width != width) {
      asked_.push_back({now, width});
    }
  }

 private:
  static constexpr double kMost = 120;
  static constexpr double kStep = 8;  // (less than a frame: never back)
  struct Asked { double at; int width; };
  std::vector<Asked> asked_;
  double lead_ = 17;
};

inline Rect Between(const Rect& a, const Rect& b, double p) {
  return {std::lerp(a.x, b.x, p), std::lerp(a.y, b.y, p),
          std::lerp(a.w, b.w, p), std::lerp(a.h, b.h, p)};
}

// Where a page's content lies in it once laid out at another width: how far
// from the wider picture's left edge the narrower one's is. `narrow` and `wide`
// give their brightness at (x, y). Pages are centered, or not, or as wide as may
// be: it is where they look alike, and the middle where they nowhere do.
template <typename Narrow, typename Wide>
int PlaceInWider(const Narrow& narrow, int narrow_w, const Wide& wide,
                 int wide_w, int height) {
  const int room = wide_w - narrow_w;
  const int middle = room / 2;
  if (room <= 0) {
    return 0;
  }
  const int rows = (std::min)(height, 420);
  // The difference at `x`, or anything past `limit` once it is past it.
  const auto differ = [&](int x, long limit) {
    long sum = 0;
    for (int row = 2; row < rows && sum <= limit; row += 6) {
      for (int at = 1; at < narrow_w; at += 3) {
        sum += std::abs(narrow(at, row) - wide(at + x, row));
      }
    }
    return sum;
  };
  const long as_middle = differ(middle, std::numeric_limits<long>::max());
  int best = middle;
  long least = as_middle * 7 / 10;  // (clearly better, or the middle it is)
  for (int x = 0; x <= room; ++x) {
    const long at = differ(x, least);
    if (at < least) {
      least = at;
      best = x;
    }
  }
  return best;
}

// How far from a page's left edge its color is no longer the one it has there.
template <typename Light>
int LeftMargin(const Light& light, int width, int height) {
  const int rows = (std::min)(height, 420);
  for (int x = 1; x < width; ++x) {
    for (int row = 2; row < rows; row += 3) {
      if (std::abs(light(x, row) - light(0, row)) > 24) {
        return x;
      }
    }
  }
  return 0;
}
// Before the next picture is there: the middle, but never so far that content
// `margin` from the page's left edge would leave a narrower one.
inline double GuessPlace(int from_w, int to_w, int margin) {
  const double middle = (to_w - from_w) / 2.0;
  return middle < 0 ? (std::max)(middle, -static_cast<double>(margin)) : middle;
}

// Where the old picture and the next one are drawn, `move` of the way from one's
// width to the other's gone and `next` of the old one replaced. `place`: where
// the old one's content is in the next one; `guess`, before there is one.
struct PicturesAt { double old_x = 0, next_x = 0; };
inline PicturesAt PlacePictures(double move, double next, double guess,
                                double place) {
  const double x = move * std::lerp(guess, place, next);
  return {x, x - place};
}

// Scale of the page just opened as a tab, `t` ms into its pulse.
inline double ExpandPulse(double t) {
  return SampleKeyframes({1, kExpandPulseScale, 1}, EaseInOut(t / kExpandPulseMs));
}

}  // namespace zan::peek_motion

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PEEK_MOTION_POLICY_H_
