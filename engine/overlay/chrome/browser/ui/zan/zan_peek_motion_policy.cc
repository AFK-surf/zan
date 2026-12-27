#include "chrome/browser/ui/zan/zan_peek_motion_policy.h"

namespace zan::peek_motion {

Frame Motion::At(double now) const {
  Frame f;
  const auto card = FinalCard(w_, h_);
  f.card = {card.x, card.y, 1};
  if (phase_ == Phase::kAwaiting || phase_ == Phase::kClosed) {
    f.finished = f.settled = phase_ == Phase::kClosed;
    return f;
  }
  const double t = std::max(0.0, now - start_);
  const Frame::Transform origin{origin_.x, origin_.y, kCardStartScale};
  Frame::Transform from = origin;
  Frame::Transform to = f.card;
  double p;
  if (closing()) {
    from = from_.card;
    to = origin;
    const double u = Clamp01(t / kCloseDurationMs);
    p = CubicBezier(0.4, 0, 0.2, 1, u);
    f.backdrop = from_.backdrop * (1 - p);
    f.card_opacity = from_.card_opacity *
                     (1 - Clamp01((u - kCloseFadeFrom) / (1 - kCloseFadeFrom)));
    f.content_opacity = from_.content_opacity;
    f.finished = f.settled = t >= kCloseDurationMs;
  } else {
    // Critically damped step response normalized to land exactly at the end.
    const double u = 8 * Clamp01(t / kDurationMs);
    p = (1 - (1 + u) * std::exp(-u)) / (1 - 9 * std::exp(-8.0));
    f.backdrop = p;
    f.card_opacity = EaseOut(t / 50);  // seen where it starts, at the link
    f.content_opacity = EaseOut(t / 120);
    f.at_rest = f.settled = t >= kDurationMs;
  }
  f.card = {std::lerp(from.x, to.x, p), std::lerp(from.y, to.y, p),
            std::lerp(from.scale, to.scale, p)};
  return f;
}

}  // namespace zan::peek_motion
