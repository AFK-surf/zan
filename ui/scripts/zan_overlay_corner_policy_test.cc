#include "chrome/browser/ui/zan/zan_overlay_corner_policy.h"

#include <cassert>
#include <limits>
#include <optional>

int main() {
  using zan::OverlayCornerRadius;
  const double nan = std::numeric_limits<double>::quiet_NaN();
  const double inf = std::numeric_limits<double>::infinity();

  // Reuse the same window for modal -> popup -> fullscreen -> modal.
  assert(OverlayCornerRadius(false, false, 16, 20, 1, 600) == 16.75);
  assert(OverlayCornerRadius(true, false, 16, 20, 1, 600) == 0);
  assert(OverlayCornerRadius(false, true, 16, 20, 1, 600) == 0);
  assert(OverlayCornerRadius(true, true, std::nullopt, 20, 1, 600) == 0);
  assert(OverlayCornerRadius(false, false, 16, 20, 2, 600) == 16.375);

  // Older AppKit has no measurement. An explicit square corner is valid.
  assert(OverlayCornerRadius(false, false, std::nullopt, 20, 1, 600) == 20);
  assert(OverlayCornerRadius(false, false, 0, 20, 1, 600) == 0);
  assert(OverlayCornerRadius(false, false, -1, 10, 1, 600) == 10);
  assert(OverlayCornerRadius(false, false, nan, 10, 1, 600) == 10);
  assert(OverlayCornerRadius(false, false, inf, nan, 1, 600) == 0);
  assert(OverlayCornerRadius(false, false, 13.5, 0, 0, 600) == 13.5);
  assert(OverlayCornerRadius(false, false, 13.5, 0, nan, 600) == 13.5);
  assert(OverlayCornerRadius(false, false, 16, 20, 1, 20) == 10);
  assert(OverlayCornerRadius(false, false, 16, 20, 1, 0) == 0);
  assert(OverlayCornerRadius(false, false, 16, 20, 1, inf) == 0);
}
