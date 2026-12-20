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
                                1, false, true, false, false, false, false};
constexpr PeekInputEvent kEnter{PeekInputKind::kRawKeyDown, PeekMouseButton::kNone,
                                0, true, true, false, false, false, false};
constexpr PeekInputEvent kShiftRepeat{PeekInputKind::kRawKeyDown, PeekMouseButton::kNone,
                                      0, false, true, false, false, false, true};
constexpr PeekInputEvent kCtrlRepeat{PeekInputKind::kRawKeyDown, PeekMouseButton::kNone,
                                     0, false, false, true, false, false, true};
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
  Check(!IsPeekArmingInput(kShiftRepeat), "modifier repeat alone never arms");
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
    // Windows key-repeat of held Shift (or other pure modifier keys) after
    // MouseDown must NOT disarm the pending Shift+click intent.
    tracker.OnInput(100, event);
    tracker.OnInput(110, kShiftRepeat);
    tracker.OnInput(120, kShiftRepeat);
    tracker.OnInput(130, kCtrlRepeat);
    Check(tracker.Claim(kLink, 140, true), "held modifier repeat keeps arm");

    // Non-modifier key press still disarms.
    tracker.OnInput(100, event);
    PeekInputEvent letter{PeekInputKind::kRawKeyDown, PeekMouseButton::kNone,
                          0, false, true, false, false, false, false};
    tracker.OnInput(110, letter);
    Check(!tracker.Claim(kLink, 120, true), "non-modifier key disarms");

    tracker.OnInput(100, event);
    auto plain = kClick;
    plain.shift = false;
    tracker.OnInput(101, plain);
    Check(!tracker.Claim(kLink, 102, true), "plain click disarms");
    tracker.OnInput(100, event);
    tracker.Invalidate();
    Check(!tracker.Claim(kLink, 105, true), "page change or tab switch");

    // Four real-world Shift+Click entry cases (Chromium M159):
    // 1) Normal Shift+Click link (including <a target="_blank" rel="opener">,
    //    which takes OpenURL with kNewWindow and no contents_to_insert): hits.
    tracker.OnInput(100, event);
    Check(tracker.Claim(kLink, 101, true), "normal Shift+Click link enters Peek");

    // 2) Script window.open(url) inside Shift+Click handler (contents_to_insert):
    //    rejected without stealing the link's activation.
    tracker.OnInput(100, event);
    PeekNavigation script_open{"https", true, true, false, false, true, false, false};
    Check(!tracker.Claim(script_open, 101, true) && tracker.Claim(kLink, 102, true),
          "script window.open insertion is rejected and does not steal arm");

    // 3) kNewPopup (new_window == false): rejected without stealing arm.
    tracker.OnInput(100, event);
    PeekNavigation popup{"https", false, true, true, false, false, false, false};
    Check(!tracker.Claim(popup, 101, true) && tracker.Claim(kLink, 102, true),
          "kNewPopup is rejected and does not steal arm");

    // 4) Script form.submit() POST with target="_blank" (contents_to_insert,
    //    post may be false at AddNewContents time or true on OpenURL): rejected.
    tracker.OnInput(100, event);
    PeekNavigation form_insert{"https", true, true, false, false, true, true, false};
    Check(!tracker.Claim(form_insert, 101, true),
          "script form.submit insertion is rejected");
    tracker.OnInput(100, event);
    PeekNavigation form_post{"https", true, true, true, false, false, true, false};
    Check(!tracker.Claim(form_post, 101, true),
          "POST link navigation is rejected");
  }
}
}  // namespace

int main() {
  static_assert(zan::kZanOpenLinkInPeekCommandId == 50110);
  TestInput();
  TestIntent();
  std::puts("peek_policy_test: PASS");
}
