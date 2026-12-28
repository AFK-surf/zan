#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_FLIGHT_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_FLIGHT_POLICY_H_

#include <cmath>
#include <cstdint>
#include <optional>

#include "chrome/browser/ui/zan/zan_invar_abi.h"

namespace zan {

// Whether a UI library of these capabilities takes a download over from
// Chromium's bubble: it draws the badge, and settles what is held where it lands.
inline bool LibraryTakesDownloads(uint32_t capabilities) {
  constexpr uint32_t kNeeds =
      ZAN_INVAR_CAP_DOWNLOAD_FLIGHT | ZAN_INVAR_CAP_DOWNLOAD_HOLD;
  return (capabilities & kNeeds) == kNeeds;
}

// Where a started download's badge flies: from the click that asked for it,
// along a thrown object's parabola, into the sidebar's Library button. Pure
// C++20, tested offline by download_flight_policy_test.cc.

// The badge is 44 DIP at its largest (download_flight_surface.pion), and its
// shadow stays in the rest of the room.
inline constexpr double kDownloadFlightRoomDip = 36.0;
// How high above its higher end the throw pops.
inline constexpr double kDownloadFlightMinLiftDip = 40.0;
inline constexpr double kDownloadFlightMaxLiftDip = 100.0;
// Its gravity, as the ms a fall takes per root of a DIP.
inline constexpr double kDownloadFlightMsPerRootDip = 21.0;
// Two starts closer than this share the flight already in the air.
inline constexpr int64_t kDownloadFlightBusyMs = 1000;
// When its popup goes: the motion is over by then, with room for a cold start.
inline constexpr int64_t kDownloadFlightLifeMs = 2000;
// A press older than this did not ask for the download that starts now.
inline constexpr int64_t kDownloadFlightPressMaxAgeMs = 30000;

struct FlightPoint {
  double x = 0.0;
  double y = 0.0;
  constexpr bool operator==(const FlightPoint&) const = default;
};

struct FlightRect {
  double x = 0.0;
  double y = 0.0;
  double w = 0.0;
  double h = 0.0;
  constexpr bool empty() const { return w <= 0.0 || h <= 0.0; }
  constexpr bool Contains(FlightPoint p) const {
    return p.x >= x && p.y >= y && p.x < x + w && p.y < y + h;
  }
  constexpr bool operator==(const FlightRect&) const = default;
};

// The popup in screen DIP, and the path's three points inside it.
struct DownloadFlightPlan {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
  FlightPoint from;
  FlightPoint via;  // the quadratic curve's control point
  FlightPoint to;
  double ms = 0.0;  // how long it is in the air
};

namespace detail {

constexpr double FlightMin(double a, double b) { return a < b ? a : b; }
constexpr double FlightMax(double a, double b) { return a > b ? a : b; }
constexpr double FlightClamp(double v, double lo, double hi) {
  return v < lo ? lo : (v > hi ? hi : v);
}

}  // namespace detail

// The press a flight leaves from: the last one, while it is recent and inside
// the window; else the middle of the page.
inline FlightPoint DownloadFlightOrigin(std::optional<FlightPoint> press,
                                        int64_t press_age_ms,
                                        const FlightRect& window,
                                        const FlightRect& page) {
  if (press && press_age_ms >= 0 &&
      press_age_ms <= kDownloadFlightPressMaxAgeMs && window.Contains(*press)) {
    return *press;
  }
  const FlightRect& area = page.empty() ? window : page;
  return {area.x + area.w / 2.0, area.y + area.h / 2.0};
}

// The path from `from` to the middle of `target`, both screen DIP, held inside
// `window` (so a sidebar that is hidden is still flown to, at the window's
// edge). None without a window, or when there is nowhere to fly.
inline std::optional<DownloadFlightPlan> PlanDownloadFlight(
    FlightPoint from,
    const FlightRect& target,
    const FlightRect& window) {
  using detail::FlightClamp;
  using detail::FlightMax;
  using detail::FlightMin;
  if (window.empty() || target.empty()) return std::nullopt;
  const FlightPoint to{
      FlightClamp(target.x + target.w / 2.0, window.x, window.x + window.w),
      FlightClamp(target.y + target.h / 2.0, window.y, window.y + window.h)};
  const double dist = std::hypot(to.x - from.x, to.y - from.y);
  if (!(dist >= 24.0)) return std::nullopt;

  // Popped up to its highest point as far as the window has room, then falling:
  // each leg takes the root of its height under one gravity, so an even walk
  // along the curve is the throw's own speed.
  const double top = FlightMin(from.y, to.y);
  const double apex = FlightMax(
      FlightMin(top, window.y + kDownloadFlightRoomDip),
      top - FlightClamp(dist * 0.12, kDownloadFlightMinLiftDip,
                        kDownloadFlightMaxLiftDip));
  const double up = std::sqrt(from.y - apex), down = std::sqrt(to.y - apex);
  const FlightPoint via{(from.x + to.x) / 2.0, from.y - up * (up + down)};
  const double left = FlightMin(from.x, to.x) - kDownloadFlightRoomDip;
  const double right = FlightMax(from.x, to.x) + kDownloadFlightRoomDip;
  const double above = apex - kDownloadFlightRoomDip;
  const double below = FlightMax(from.y, to.y) + kDownloadFlightRoomDip;

  DownloadFlightPlan plan;
  plan.x = static_cast<int>(std::floor(left));
  plan.y = static_cast<int>(std::floor(above));
  plan.w = static_cast<int>(std::ceil(right)) - plan.x;
  plan.h = static_cast<int>(std::ceil(below)) - plan.y;
  plan.from = {from.x - plan.x, from.y - plan.y};
  plan.via = {via.x - plan.x, via.y - plan.y};
  plan.to = {to.x - plan.x, to.y - plan.y};
  plan.ms = FlightClamp((up + down) * kDownloadFlightMsPerRootDip, 550.0, 1000.0);
  return plan;
}

// With the sidebar away there is no Library button to land in: one slides out
// of the window's bottom corner on the sidebar's side, and back in after a
// while. A pointer on it holds it; it goes a moment after the pointer has left.
inline constexpr int kDownloadDockStayMs = 4500;
inline constexpr int kDownloadDockLeaveMs = 1200;
inline constexpr int kDownloadDockSlideMs = 240;
inline constexpr double kDownloadDockTileDip = 40.0;
inline constexpr double kDownloadDockGapDip = 16.0;
// (its shadow's room on the sides that face the page)
inline constexpr double kDownloadDockRoomDip = 12.0;

// Its popup, flush with the window's corner: the window's edge cuts the slide.
inline FlightRect DownloadDockPopup(const FlightRect& window, bool at_right) {
  const double side =
      kDownloadDockGapDip + kDownloadDockTileDip + kDownloadDockRoomDip;
  return {at_right ? window.x + window.w - side : window.x,
          window.y + window.h - side, side, side};
}

// Its tile, where the badge lands.
inline FlightRect DownloadDockTile(const FlightRect& window, bool at_right) {
  const FlightRect popup = DownloadDockPopup(window, at_right);
  return {popup.x + (at_right ? kDownloadDockRoomDip : kDownloadDockGapDip),
          popup.y + kDownloadDockRoomDip, kDownloadDockTileDip,
          kDownloadDockTileDip};
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_FLIGHT_POLICY_H_
