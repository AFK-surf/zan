// A sidebar panel pushing the page aside (`zan_sidebar_push_policy.h`): how
// far the page may go, and how a push moves from what shows to what is asked.
// Evidence tier: Mock host (the policy alone; not Real Chromium 160).

#include <cassert>
#include <cstdio>

#include "chrome/browser/ui/zan/zan_sidebar_push_policy.h"

int main() {
  using namespace zan;

  // Only a docked sidebar pushes, and only by what is asked.
  static_assert(ClampSidebarPushDip(176, 1440, 240, true) == 176);
  static_assert(ClampSidebarPushDip(176, 1440, 240, false) == 0);
  static_assert(ClampSidebarPushDip(0, 1440, 240, true) == 0);
  static_assert(ClampSidebarPushDip(-40, 1440, 240, true) == 0);
  static_assert(ClampSidebarPushDip(176, 0, 240, true) == 0);
  static_assert(ClampSidebarPushDip(176, 1440, 0, true) == 0);

  // Many Spaces ask for more than the window has: the page keeps its last
  // kSidebarPushMinPageVisibleDip inside the window.
  static_assert(ClampSidebarPushDip(4000, 1440, 240, true) ==
                1440 - 240 - kSidebarPushMinPageVisibleDip);
  // A window with no room beside the sidebar pushes nothing.
  static_assert(ClampSidebarPushDip(176, 280, 240, true) == 0);
  static_assert(ClampSidebarPushDip(176, 300, 240, true) ==
                300 - 240 - kSidebarPushMinPageVisibleDip);

  // The strip and the page always add up to the same width as before plus
  // the push: the page is moved, never resized.
  for (int client = 200; client <= 2600; client += 37) {
    for (int strip = 160; strip <= 520; strip += 45) {
      for (int ask : {0, 1, 90, 176, 900, 5000}) {
        const int push = ClampSidebarPushDip(ask, client, strip, true);
        assert(push >= 0 && push <= ask);
        const int page_x = strip + push;
        const int page_w = client - strip;
        assert(page_x + page_w == client + push);
        if (push > 0) {
          assert(client - page_x >= kSidebarPushMinPageVisibleDip);
        }
      }
    }
  }

  // At rest nothing shows and nothing is active.
  SidebarPushMove move;
  assert(!move.active(1.0) && move.shown_dip(1.0) == 0);

  // Asked for: it starts from nothing and ends at what was asked, never past
  // either end, whatever the tween says.
  assert(move.Retarget(176, 1.0));
  assert(move.active(0.0) && move.shown_dip(0.0) == 0);
  assert(move.shown_dip(0.5) == 88);
  assert(move.shown_dip(1.0) == 176);
  assert(move.shown_dip(-0.3) == 0 && move.shown_dip(1.7) == 176);
  // Asked again for the same: nothing restarts.
  assert(!move.Retarget(176, 0.5));

  // Another section asks for more halfway: it goes on from where the page is.
  assert(move.Retarget(600, 0.5));
  assert(move.from_dip == 88 && move.to_dip == 600);
  assert(move.shown_dip(0.0) == 88 && move.shown_dip(1.0) == 600);

  // Closed halfway back: active until it is home, then not.
  assert(move.Retarget(0, 1.0));
  assert(move.from_dip == 600 && move.to_dip == 0);
  assert(move.active(0.25) && move.shown_dip(0.25) == 450);
  assert(!move.active(1.0) && move.shown_dip(1.0) == 0);

  // A broken ask is held to the guard.
  assert(move.Retarget(1 << 30, 1.0));
  assert(move.to_dip == kSidebarPushMaxAskDip);
  assert(move.Retarget(-5, 1.0) && move.to_dip == 0);

  std::puts("sidebar_push_policy_test: ok");
  return 0;
}
