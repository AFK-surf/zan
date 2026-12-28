#include "chrome/browser/ui/zan/zan_sidebar_dismiss_policy.h"

#include <cassert>

int main() {
  using zan::ShouldDismissSidebarTransientOnOutsidePointer;
  const auto outside = [](int x, int y) {
    return ShouldDismissSidebarTransientOnOutsidePointer(true, x, y, 240, 720);
  };
  assert(!outside(0, 0));
  assert(!outside(239, 719));
  assert(outside(-1, 0));
  assert(outside(0, -1));
  assert(outside(240, 719));
  assert(outside(239, 720));
  assert(!ShouldDismissSidebarTransientOnOutsidePointer(false, -1, -1, 0, 0));
  assert(ShouldDismissSidebarTransientOnOutsidePointer(true, 0, 0, 0, 1));
  assert(ShouldDismissSidebarTransientOnOutsidePointer(true, 0, 0, 1, -1));

  zan::SidebarTransientDismissState state;
  assert(!state.TriggerDismiss());
  state.SetTransientOpen(true);
  state.SetTransientOpen(false);
  assert(!state.TriggerDismiss());
  assert(state.dismiss_seq() == 0);
  state.SetTransientOpen(true);
  state.SetTransientOpen(true);
  assert(state.TriggerDismiss());
  assert(!state.TriggerDismiss());
  assert(!state.TriggerDismiss());
  assert(state.dismiss_seq() == 1);
  state.SetTransientOpen(true);
  assert(state.TriggerDismiss());
  assert(state.dismiss_seq() == 2);
}
