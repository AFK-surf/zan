#include <cassert>

#include "chrome/browser/ui/zan/zan_translate_bubble_policy.h"

namespace {

// All 8 quadrants: zan_shell_active x is_user_gesture x bubble_showing.
static_assert(zan::ShouldSuppressTranslateBubble(/*zan_shell_active=*/true,
                                                 /*is_user_gesture=*/false,
                                                 /*bubble_showing=*/false));
static_assert(!zan::ShouldSuppressTranslateBubble(/*zan_shell_active=*/true,
                                                  /*is_user_gesture=*/false,
                                                  /*bubble_showing=*/true));
static_assert(!zan::ShouldSuppressTranslateBubble(/*zan_shell_active=*/true,
                                                  /*is_user_gesture=*/true,
                                                  /*bubble_showing=*/false));
static_assert(!zan::ShouldSuppressTranslateBubble(/*zan_shell_active=*/true,
                                                  /*is_user_gesture=*/true,
                                                  /*bubble_showing=*/true));
static_assert(!zan::ShouldSuppressTranslateBubble(/*zan_shell_active=*/false,
                                                  /*is_user_gesture=*/false,
                                                  /*bubble_showing=*/false));
static_assert(!zan::ShouldSuppressTranslateBubble(/*zan_shell_active=*/false,
                                                  /*is_user_gesture=*/false,
                                                  /*bubble_showing=*/true));
static_assert(!zan::ShouldSuppressTranslateBubble(/*zan_shell_active=*/false,
                                                  /*is_user_gesture=*/true,
                                                  /*bubble_showing=*/false));
static_assert(!zan::ShouldSuppressTranslateBubble(/*zan_shell_active=*/false,
                                                  /*is_user_gesture=*/true,
                                                  /*bubble_showing=*/true));

void TestAllEightQuadrants() {
  // Zan active + automatic offer + no open bubble -> suppress unanchored popup.
  assert(zan::ShouldSuppressTranslateBubble(/*zan_shell_active=*/true,
                                            /*is_user_gesture=*/false,
                                            /*bubble_showing=*/false));
  // Zan active + follow-up callback (!is_user_gesture) while bubble is already
  // showing (e.g. manual translation error/retry update) -> do not suppress.
  assert(!zan::ShouldSuppressTranslateBubble(/*zan_shell_active=*/true,
                                             /*is_user_gesture=*/false,
                                             /*bubble_showing=*/true));
  // Zan active + manual right-click Translate -> keep working.
  assert(!zan::ShouldSuppressTranslateBubble(/*zan_shell_active=*/true,
                                             /*is_user_gesture=*/true,
                                             /*bubble_showing=*/false));
  assert(!zan::ShouldSuppressTranslateBubble(/*zan_shell_active=*/true,
                                             /*is_user_gesture=*/true,
                                             /*bubble_showing=*/true));
  // Zan shell disabled -> preserve upstream Chromium behavior in all 4 cases.
  assert(!zan::ShouldSuppressTranslateBubble(/*zan_shell_active=*/false,
                                             /*is_user_gesture=*/false,
                                             /*bubble_showing=*/false));
  assert(!zan::ShouldSuppressTranslateBubble(/*zan_shell_active=*/false,
                                             /*is_user_gesture=*/false,
                                             /*bubble_showing=*/true));
  assert(!zan::ShouldSuppressTranslateBubble(/*zan_shell_active=*/false,
                                             /*is_user_gesture=*/true,
                                             /*bubble_showing=*/false));
  assert(!zan::ShouldSuppressTranslateBubble(/*zan_shell_active=*/false,
                                             /*is_user_gesture=*/true,
                                             /*bubble_showing=*/true));
}

}  // namespace

int main() {
  TestAllEightQuadrants();
  return 0;
}
