#include <cassert>

#include "chrome/browser/ui/zan/zan_onboarding_policy.h"

int main() {
  using zan::ShouldAutoShowOnboarding;

  // Cold start without having seen onboarding plays it (fresh or upgraded user).
  assert(ShouldAutoShowOnboarding(/*already_checked=*/false,
                                  /*is_off_the_record=*/false,
                                  /*no_first_run=*/false,
                                  /*force_first_run=*/false,
                                  /*onboarding_seen=*/false));

  // Already seen onboarding: skip on normal cold start.
  assert(!ShouldAutoShowOnboarding(/*already_checked=*/false,
                                   /*is_off_the_record=*/false,
                                   /*no_first_run=*/false,
                                   /*force_first_run=*/false,
                                   /*onboarding_seen=*/true));

  // Explicit --force-first-run replays even if already seen.
  assert(ShouldAutoShowOnboarding(/*already_checked=*/false,
                                  /*is_off_the_record=*/false,
                                  /*no_first_run=*/false,
                                  /*force_first_run=*/true,
                                  /*onboarding_seen=*/true));

  // Explicit --no-first-run suppresses onboarding (automation / real_browser tests).
  assert(!ShouldAutoShowOnboarding(/*already_checked=*/false,
                                   /*is_off_the_record=*/false,
                                   /*no_first_run=*/true,
                                   /*force_first_run=*/false,
                                   /*onboarding_seen=*/false));
  assert(!ShouldAutoShowOnboarding(/*already_checked=*/false,
                                   /*is_off_the_record=*/false,
                                   /*no_first_run=*/true,
                                   /*force_first_run=*/true,
                                   /*onboarding_seen=*/false));

  // Off-the-record windows never auto-trigger onboarding.
  assert(!ShouldAutoShowOnboarding(/*already_checked=*/false,
                                   /*is_off_the_record=*/true,
                                   /*no_first_run=*/false,
                                   /*force_first_run=*/false,
                                   /*onboarding_seen=*/false));

  // Already triggered once in this process: do not trigger again.
  assert(!ShouldAutoShowOnboarding(/*already_checked=*/true,
                                   /*is_off_the_record=*/false,
                                   /*no_first_run=*/false,
                                   /*force_first_run=*/true,
                                   /*onboarding_seen=*/false));

  return 0;
}
