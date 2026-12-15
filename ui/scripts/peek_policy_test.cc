// Mock host. Exercise the exact policy used by NavigateImpl.
#include "chrome/browser/ui/zan/zan_peek_policy.h"

#include <cstdio>
#include <cstdlib>
#include <initializer_list>

namespace {
using namespace zan;

void Check(bool ok, const char* what) {
  if (!ok) {
    std::fprintf(stderr, "PEEK_POLICY_FAIL: %s\n", what);
    std::exit(1);
  }
}

constexpr PeekNavigation kLink{"https", true, true, true, false, false, false, false};
constexpr PeekInputEvent kClick{PeekInputKind::kMouseDown, PeekMouseButton::kLeft,
                                1, false, true, false, false, false};
constexpr PeekInputEvent kEnter{PeekInputKind::kRawKeyDown, PeekMouseButton::kNone,
                                0, true, true, false, false, false};
void TestInput() {
  for (int mask = 0; mask < 16; ++mask) {
    for (auto event : {kClick, kEnter}) {
      event.shift = mask & 1;
      event.ctrl = mask & 2;
      event.meta = mask & 4;
      event.alt = mask & 8;
      Check(IsPeekArmingInput(event) == (mask == 1), "Shift only");
      event.is_return_key = false;
      event.click_count = 2;
      Check(!IsPeekArmingInput(event), "other key or double click");
    }
  }
  for (auto button : {PeekMouseButton::kMiddle, PeekMouseButton::kRight,
                      PeekMouseButton::kNone, PeekMouseButton::kOther}) {
    auto event = kClick;
    event.button = button;
    Check(!IsPeekArmingInput(event), "non-primary press");
  }
}

void TestIntent() {
  PeekIntentTracker tracker;
  for (auto event : {kClick, kEnter}) {
    for (int mask = 0; mask < 256; ++mask) {
      PeekNavigation nav{"http", bool(mask & 1), bool(mask & 2), bool(mask & 4),
                         bool(mask & 8), bool(mask & 16), bool(mask & 32),
                         bool(mask & 64)};
      tracker.OnInput(101, event);
      Check(tracker.Claim(nav, 101, mask & 128) == (mask == 135),
            "active renderer GET link only, never menu or window.open");
      tracker.Invalidate();
    }
    for (auto scheme : {"file", "chrome", "blob", "javascript", "data", ""}) {
      tracker.OnInput(10, event);
      auto nav = kLink;
      nav.scheme = scheme;
      Check(!tracker.Claim(nav, 11, true), "unsupported scheme");
      Check(!tracker.Claim(kLink, 12, true), "spent even if ineligible");
    }
    for (int64_t dt : {-1, 0, 1, 1000000, 1000001}) {
      tracker.OnInput(100, event);
      Check(tracker.Claim(kLink, 100 + dt, true) == (dt >= 0 && dt <= 1000000),
            "fresh and monotonic");
      Check(!tracker.Claim(kLink, 101, true), "single consumption");
    }
    tracker.OnInput(100, event);
    auto plain = kClick;
    plain.shift = false;
    tracker.OnInput(101, plain);
    Check(!tracker.Claim(kLink, 102, true), "plain click disarms");
    tracker.OnInput(100, event);
    tracker.Invalidate();
    Check(!tracker.Claim(kLink, 105, true), "page change or tab switch");
    tracker.OnInput(100, event);
    auto script = kLink;
    script.inserting_contents = true;
    Check(!tracker.Claim(script, 101, true) && tracker.Claim(kLink, 102, true),
          "script creation does not steal the link's activation");
  }
}
}  // namespace

int main() {
  static_assert(zan::kZanOpenLinkInPeekCommandId == 50110);
  TestInput();
  TestIntent();
  std::puts("peek_policy_test: PASS");
}
