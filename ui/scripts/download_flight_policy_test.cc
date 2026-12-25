// Offline C++20 test of a started download's flight (zan_download_flight_policy.h):
// where it leaves from, the parabola to the Library button, and the popup that
// holds all of it.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <optional>

#include "chrome/browser/ui/zan/zan_download_flight_policy.h"

namespace {

using zan::LibraryTakesDownloads;
using zan::DownloadDockPopup;
using zan::DownloadDockTile;
using zan::DownloadFlightOrigin;
using zan::kDownloadDockGapDip;
using zan::DownloadFlightPlan;
using zan::FlightPoint;
using zan::FlightRect;
using zan::PlanDownloadFlight;

void Check(bool ok, const char* what) {
  if (!ok) {
    std::fprintf(stderr, "DOWNLOAD_FLIGHT_POLICY_FAIL: %s\n", what);
    std::exit(1);
  }
}

FlightPoint At(const DownloadFlightPlan& p, double t) {
  const double u = 1.0 - t;
  return {u * u * p.from.x + 2 * u * t * p.via.x + t * t * p.to.x,
          u * u * p.from.y + 2 * u * t * p.via.y + t * t * p.to.y};
}

const FlightRect kWindow{100, 50, 1400, 900};
const FlightRect kPage{340, 58, 1152, 884};
const FlightRect kLibrary{108, 910, 32, 32};

void TestOrigin() {
  const FlightPoint press{900, 400};
  const FlightPoint middle{916, 500};
  Check(DownloadFlightOrigin(press, 200, kWindow, kPage) == press,
        "a fresh press in the window is where it leaves");
  Check(DownloadFlightOrigin(press, zan::kDownloadFlightPressMaxAgeMs + 1,
                             kWindow, kPage) == middle,
        "an old press did not ask for this download");
  Check(DownloadFlightOrigin(FlightPoint{20, 20}, 200, kWindow, kPage) == middle,
        "a press outside the window: the page's middle");
  Check(DownloadFlightOrigin(std::nullopt, 0, kWindow, kPage) == middle,
        "no press: the page's middle");
  Check(DownloadFlightOrigin(std::nullopt, 0, kWindow, {}) ==
            FlightPoint{800, 500},
        "no page: the window's middle");
}

void TestPath(FlightPoint from, const char* what) {
  const auto plan = PlanDownloadFlight(from, kLibrary, kWindow);
  Check(plan.has_value(), what);
  const FlightPoint start = At(*plan, 0), end = At(*plan, 1);
  Check(std::abs(plan->x + start.x - from.x) < 0.01 &&
            std::abs(plan->y + start.y - from.y) < 0.01,
        "leaves from the press");
  Check(std::abs(plan->x + end.x - 124) < 0.01 &&
            std::abs(plan->y + end.y - 926) < 0.01,
        "lands in the middle of the Library button");
  bool rose = false;
  double last_x = start.x;
  for (int i = 1; i <= 100; ++i) {
    const FlightPoint p = At(*plan, i / 100.0);
    Check(p.x >= 30 && p.y >= 30 && p.x <= plan->w - 30 && p.y <= plan->h - 30,
          "the badge stays inside the popup");
    Check(plan->y + p.y >= kWindow.y, "never above the window");
    Check((p.x - last_x) * (end.x - start.x) >= 0, "never turns back sideways");
    last_x = p.x;
    rose = rose || p.y < start.y - 1.0;
  }
  Check(rose, "thrown: it climbs before it falls");
}

void TestPlan() {
  TestPath({900, 400}, "from the page");
  // Popped as high as there is room for, then gravity alone.
  const auto thrown = PlanDownloadFlight({900, 400}, kLibrary, kWindow);
  double apex = 1e9;
  for (int i = 0; i <= 1000; ++i)
    apex = std::fmin(apex, thrown->y + At(*thrown, i / 1000.0).y);
  Check(std::abs(apex - 300) < 1, "a clear pop with room above");
  const double g = thrown->from.y - 2 * thrown->via.y + thrown->to.y;
  Check(std::abs(2 * g / (thrown->ms * thrown->ms) -
                 2 / (zan::kDownloadFlightMsPerRootDip *
                      zan::kDownloadFlightMsPerRootDip)) < 1e-6,
        "the same gravity whatever the throw");
  const auto low = PlanDownloadFlight({900, 120}, kLibrary, kWindow);
  Check(low && low->y == static_cast<int>(kWindow.y),
        "little room: only as high as the window lets it");
  TestPath({1450, 940}, "from the far bottom corner");
  TestPath({700, 100}, "from near the top");
  // A hidden sidebar's button may be outside: the flight ends at the edge.
  const auto edge = PlanDownloadFlight({900, 400}, {-200, 910, 32, 32}, kWindow);
  Check(edge && std::abs(edge->x + edge->to.x - kWindow.x) < 0.01,
        "a button outside the window: its edge");
  // No bigger than what it flies over.
  const auto flat = PlanDownloadFlight({900, 926}, kLibrary, kWindow);
  Check(flat && flat->h < 300 && flat->w < 860, "the popup hugs the path");
  Check(!PlanDownloadFlight({124, 926}, kLibrary, kWindow), "nowhere to fly");
  Check(!PlanDownloadFlight({900, 400}, {}, kWindow), "no button");
  Check(!PlanDownloadFlight({900, 400}, kLibrary, {}), "no window");
  Check(!PlanDownloadFlight({std::nan(""), 400}, kLibrary, kWindow),
        "no such place");
}

void TestDock() {
  for (const bool at_right : {false, true}) {
    const FlightRect popup = DownloadDockPopup(kWindow, at_right);
    const FlightRect tile = DownloadDockTile(kWindow, at_right);
    Check(popup.y + popup.h == kWindow.y + kWindow.h &&
              (at_right ? popup.x + popup.w == kWindow.x + kWindow.w
                        : popup.x == kWindow.x),
          "flush with the window's corner");
    Check(popup.Contains({tile.x, tile.y}) &&
              popup.Contains({tile.x + tile.w, tile.y + tile.h}),
          "the tile and its shadow inside");
    Check(tile.y + tile.h + kDownloadDockGapDip == kWindow.y + kWindow.h &&
              (at_right ? tile.x + tile.w + kDownloadDockGapDip ==
                              kWindow.x + kWindow.w
                        : tile.x == kWindow.x + kDownloadDockGapDip),
          "a gap from both edges");
    const auto plan = PlanDownloadFlight({900, 400}, tile, kWindow);
    Check(plan && std::abs(plan->x + plan->to.x - tile.x - 20) < 0.01 &&
              std::abs(plan->y + plan->to.y - tile.y - 20) < 0.01,
          "the badge lands in it");
  }
}

void TestLibraryTakesDownloads() {
  Check(LibraryTakesDownloads(ZAN_INVAR_CAP_DOWNLOAD_FLIGHT |
                              ZAN_INVAR_CAP_DOWNLOAD_HOLD | 1u),
        "a library with both");
  Check(!LibraryTakesDownloads(ZAN_INVAR_CAP_DOWNLOAD_FLIGHT),
        "one that cannot settle a held download leaves it to the bubble");
  Check(!LibraryTakesDownloads(ZAN_INVAR_CAP_DOWNLOAD_HOLD) &&
            !LibraryTakesDownloads(0),
        "nor does one without the badge");
}

}  // namespace

int main() {
  TestLibraryTakesDownloads();
  TestOrigin();
  TestPlan();
  TestDock();
  std::printf("DOWNLOAD_FLIGHT_POLICY_TEST_OK\n");
  return 0;
}
