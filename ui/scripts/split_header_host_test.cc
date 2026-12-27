#include "chrome/browser/ui/zan/zan_split_header_policy.h"

#include <cassert>
#include <cstdint>

int main() {
  using namespace zan;
  static_assert(ZAN_INVAR_CAP_SPLIT_HEADER == (1u << 17));
  static_assert(kSplitHeaderHeight == 32);

  for (unsigned mask = 0; mask < 8; ++mask) {
    const uint32_t caps =
        (mask & 1) ? ZAN_INVAR_CAP_SPLIT_HEADER : ZAN_INVAR_CAP_TOP_TOOLBAR;
    assert(UseNativeSplitHeader(caps, (mask & 2) != 0, (mask & 4) != 0) ==
           (mask == 7));
  }

  using enum SplitHeaderIntent;
  const SplitHeaderAnchor empty{};
  assert(SplitHeaderRoute("activatePane", 0, empty, 500) == kActivate);
  assert(SplitHeaderRoute("goBack", 0, empty, 500) == kBack);
  assert(SplitHeaderRoute("goForward", 0, empty, 500) == kForward);
  assert(SplitHeaderRoute("reload", 0, empty, 500) == kReload);
  assert(SplitHeaderRoute("stopLoading", 0, empty, 500) == kStop);
  assert(SplitHeaderRoute("copyUrl", 0, empty, 500) == kCopy);
  assert(SplitHeaderRoute("toggleSplitView", 0, empty, 500) == kSplit);
  assert(SplitHeaderRoute("closePane", 0, empty, 500) == kClose);
  assert(SplitHeaderRoute("openAsTab", 0, empty, 500) == kOpenAsTab);
  assert(SplitHeaderRoute("returnToPeek", 0, empty, 500) == kReturnToPeek);
  assert(!SplitHeaderRoute("unknown", 0, empty, 500).has_value());
  assert(!SplitHeaderRoute("closePane", 1, empty, 500).has_value());

  const SplitHeaderAnchor grip{14, 15, -1, -1};
  assert(SplitHeaderRoute("beginPaneDrag", 2, grip, 500) == kBeginPaneDrag);
  assert(SplitHeaderRoute("endPaneDrag", 0, empty, 500) == kEndPaneDrag);
  assert(SplitHeaderRoute("cancelPaneDrag", 0, empty, 500) == kCancelPaneDrag);
  assert(!SplitHeaderRoute("beginPaneDrag", 0, empty, 500).has_value());
  assert(!SplitHeaderRoute("beginPaneDrag", 4, grip, 500).has_value());
  assert(!SplitHeaderRoute("beginPaneDrag", 2, SplitHeaderAnchor{-1, 15, -1, -1}, 500).has_value());
  assert(!SplitHeaderRoute("beginPaneDrag", 2, SplitHeaderAnchor{500, 15, -1, -1}, 500).has_value());
  assert(!SplitHeaderRoute("beginPaneDrag", 2, SplitHeaderAnchor{14, 32, -1, -1}, 500).has_value());

  const SplitHeaderAnchor ok{120, 4, 180, 24};
  assert(SplitHeaderRoute("focusAddressBar", 4, ok, 500) == kAddress);
  assert(SplitHeaderRoute("openSiteControls", 4, ok, 500) == kSite);
  assert(SplitHeaderRoute("openDrmCard", 4, ok, 500) == kDrmCard);
  assert(!SplitHeaderRoute("openDrmCard", 0, ok, 500).has_value());
  assert(!SplitHeaderRoute("openDrmCard", 4, SplitHeaderAnchor{-1, 4, 10, 20},
                           500)
              .has_value());
  assert(!SplitHeaderRoute("focusAddressBar", 3, ok, 500).has_value());
  assert(!SplitHeaderRoute("focusAddressBar", 4, SplitHeaderAnchor{-1, 4, 10, 20},
                           500)
              .has_value());
  assert(!SplitHeaderRoute("focusAddressBar", 4, SplitHeaderAnchor{490, 4, 20, 20},
                           500)
              .has_value());
  assert(!SplitHeaderRoute("focusAddressBar", 4, SplitHeaderAnchor{10, 10, 20, 25},
                           500)
              .has_value());

  // Peek's address field: centered, clear of the buttons, or none at all.
  for (int width = 0; width <= 2000; ++width) {
    const PeekField f = PlacePeekField(width);
    if (f.w == 0) {
      assert(width < 272);
      continue;
    }
    assert(f.x >= 96 && f.x + f.w <= width - 96 && f.w >= 80 && f.w <= 560);
    assert(f.x - (width - f.x - f.w) <= 0 && f.x - (width - f.x - f.w) >= -1);
    assert(f.y >= 0 && f.y + f.h < kSplitHeaderHeight);
  }
  return 0;
}
