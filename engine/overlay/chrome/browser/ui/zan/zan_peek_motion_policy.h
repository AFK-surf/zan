#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PEEK_MOTION_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PEEK_MOTION_POLICY_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

namespace zan::peek_motion {

// Time in ms, coordinates in content-area DIP.
inline constexpr double kDurationMs = 280;
inline constexpr double kCloseDurationMs = 180;
inline constexpr double kCardStartScale = 0.22;
// The most one frame moves the motion on: a late frame (the page loading)
// slows it down instead of skipping what would have been seen.
inline constexpr double kMaxStepMs = 34;
// The pages behind an open Peek (Arc: see-through and a little smaller, over
// the window's own frame).
inline constexpr double kPagesOpacity = 0.45;
inline constexpr double kPagesScale = 0.98;
// The bar on top of the card, and its buttons (shell_ui's PEEK_HEADER_*).
inline constexpr int kHeaderHeight = 41;
inline constexpr int kRailButtonSize = 28;
inline constexpr int kRailIconSize = 16;
inline constexpr int kHeaderEdge = 10;
inline constexpr int kHeaderNavStep = 32;
inline constexpr int kHeaderActionStep = 34;
// The address: its hover wash, and its words inside it.
inline constexpr int kAddressX = 106;
inline constexpr int kAddressPad = 8;
inline constexpr int kAddressGap = 6;
inline constexpr int kCardEdgeMargin = 12;
// Open as Tab: the page, now the tab, pulses 1 -> 1.005 -> 1 (ease-in-out).
inline constexpr double kExpandPulseMs = 250;
inline constexpr double kExpandPulseScale = 1.005;
// Split View: the new pane drops in (Motion spring, after a delay).
inline constexpr double kSplitDropDelayMs = 100;
inline constexpr double kSplitDropMs = 200;
inline constexpr double kSplitDropBounce = 0.4;
inline constexpr double kSplitDropScale = 0.97;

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

// Rects on the pixel grid of DIP: one rounding shared by the card, its
// shadow, the backdrop's hit test, the native buttons and the Invar surface.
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

// The bar's buttons, in its own coordinates (physical DIP): Back, Forward and
// Reload, the address, then Open as Tab, Split View and Close.
enum Button : size_t {
  kClose, kExpand, kSplit, kBack, kForward, kReload, kAddress, kCount
};
struct HeaderLayout {
  IntRect card;  // in the panel
  std::array<IntRect, kCount> buttons{};
  bool show_split = false;
  bool full = false;  // every button has its room: as shell_ui lays them out
};

inline HeaderLayout LayOutHeader(double panel_w, double panel_h,
                                 bool split_enabled) {
  HeaderLayout l;
  l.card = Snap(FinalCard(panel_w, panel_h));
  constexpr int kY = (kHeaderHeight - 1 - kRailButtonSize) / 2;
  constexpr int kWordsX = kAddressX + kAddressPad;
  int left = l.card.w - kHeaderEdge - kRailButtonSize;
  if (left < kHeaderEdge || l.card.h < kHeaderHeight) {
    return l;
  }
  const auto put = [&](Button button, int x) {
    l.buttons[button] = {x, kY, kRailButtonSize, kRailButtonSize};
  };
  put(kClose, left);
  l.show_split = split_enabled && left >= kWordsX + 2 * kHeaderActionStep;
  if (l.show_split) {
    put(kSplit, left -= kHeaderActionStep);
  }
  if (left >= kHeaderEdge + kHeaderActionStep) {
    put(kExpand, left -= kHeaderActionStep);
  }
  for (int i = 0; i < 3; ++i) {
    const int x = kHeaderEdge + kHeaderNavStep * i;
    if (x + kHeaderActionStep <= left) {
      put(static_cast<Button>(kBack + i), x);
    }
  }
  if (const int w = left - kAddressGap - kAddressX; w >= 2 * kAddressPad) {
    l.buttons[kAddress] = {kAddressX, kY, w, kRailButtonSize};
  }
  l.full = left >= kWordsX;
  return l;
}

// Scale of the page just opened as a tab, `t` ms into its pulse.
inline double ExpandPulse(double t) {
  return SampleKeyframes({1, kExpandPulseScale, 1}, EaseInOut(t / kExpandPulseMs));
}

// Motion's spring resolved from a duration and bounce (released from rest,
// unit mass): Newton's method on its decay envelope, as Motion does.
struct DurationSpring {
  double stiffness = 100, damping = 10, duration_ms = 0;
};
inline DurationSpring ResolveSpring(double duration_ms, double bounce) {
  const double zeta = std::clamp(1 - bounce, 0.05, 1.0);
  const double d = std::clamp(duration_ms / 1000, 0.01, 10.0);
  const auto damped = [&](double w) { return w * std::sqrt(1 - zeta * zeta); };
  const auto envelope = [&](double w) {
    return zeta < 1 ? 0.001 - w * zeta / damped(w) * std::exp(-w * zeta * d)
                    : std::exp(-w * d) * (w * d + 1) - 0.001;
  };
  const auto derivative = [&](double w) {
    if (zeta >= 1) {
      return std::exp(-w * d) * (d * d * -w);
    }
    const double sign = -envelope(w) + 0.001 > 0 ? -1 : 1;
    return sign * (-(zeta * zeta * w * w * d) * std::exp(-w * zeta * d)) /
           (w * w * std::sqrt(1 - zeta * zeta));
  };
  double w = 5 / d;
  for (int i = 1; i < 12; ++i) {
    w -= envelope(w) / derivative(w);
  }
  if (std::isnan(w)) {
    return {100, 10, d * 1000};
  }
  return {w * w, 2 * zeta * w, d * 1000};
}
// Its value `t` ms in, from `from` to `to` (held at `to` once the duration
// is over).
inline double SpringValue(const DurationSpring& s, double from, double to,
                          double t) {
  if (t >= s.duration_ms) {
    return to;
  }
  const double zeta = s.damping / (2 * std::sqrt(s.stiffness));
  const double w0 = std::sqrt(s.stiffness) / 1000;  // per ms
  const double v = to - from;
  if (zeta < 1) {
    const double wd = w0 * std::sqrt(1 - zeta * zeta);
    return to - std::exp(-zeta * w0 * t) *
                    (zeta * w0 * v / wd * std::sin(wd * t) + v * std::cos(wd * t));
  }
  return to - std::exp(-w0 * t) * (v + w0 * v * t);
}

// The pane a Peek page was split into, `t` ms after the split.
struct Drop {
  double scale = 1, opacity = 1;
};
inline Drop SplitDrop(double t) {
  const double u = t - kSplitDropDelayMs;
  if (u < 0) {
    return {kSplitDropScale, 0};  // the first keyframe through the delay
  }
  const DurationSpring s = ResolveSpring(kSplitDropMs, kSplitDropBounce);
  return {SpringValue(s, kSplitDropScale, 1, u),
          Clamp01(SpringValue(s, 0, 1, u))};
}

}  // namespace zan::peek_motion

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PEEK_MOTION_POLICY_H_
