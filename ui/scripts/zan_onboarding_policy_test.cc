#include <cassert>
#include <string_view>

#include "chrome/browser/ui/zan/zan_onboarding_policy.h"

int main() {
  using zan::ShouldAutoShowOnboarding;

  assert(std::string_view(zan::kNoOnboardingSwitch) == "zan-no-onboarding");

  // Cold start without having seen onboarding plays it (fresh or upgraded user),
  // including official launcher launches where --no-first-run is set but
  // --zan-no-onboarding is not (suppress_onboarding=false).
  assert(ShouldAutoShowOnboarding(/*already_checked=*/false,
                                  /*is_off_the_record=*/false,
                                  /*suppress_onboarding=*/false,
                                  /*force_first_run=*/false,
                                  /*onboarding_seen=*/false));

  // Already seen onboarding: skip on normal cold start.
  assert(!ShouldAutoShowOnboarding(/*already_checked=*/false,
                                   /*is_off_the_record=*/false,
                                   /*suppress_onboarding=*/false,
                                   /*force_first_run=*/false,
                                   /*onboarding_seen=*/true));

  // Explicit --force-first-run replays even if already seen.
  assert(ShouldAutoShowOnboarding(/*already_checked=*/false,
                                  /*is_off_the_record=*/false,
                                  /*suppress_onboarding=*/false,
                                  /*force_first_run=*/true,
                                  /*onboarding_seen=*/true));

  // Explicit --zan-no-onboarding suppresses onboarding (automation / real_browser tests),
  // even when --force-first-run is also present.
  assert(!ShouldAutoShowOnboarding(/*already_checked=*/false,
                                   /*is_off_the_record=*/false,
                                   /*suppress_onboarding=*/true,
                                   /*force_first_run=*/false,
                                   /*onboarding_seen=*/false));
  assert(!ShouldAutoShowOnboarding(/*already_checked=*/false,
                                   /*is_off_the_record=*/false,
                                   /*suppress_onboarding=*/true,
                                   /*force_first_run=*/true,
                                   /*onboarding_seen=*/false));

  // Off-the-record windows never auto-trigger onboarding, even with --force-first-run.
  assert(!ShouldAutoShowOnboarding(/*already_checked=*/false,
                                   /*is_off_the_record=*/true,
                                   /*suppress_onboarding=*/false,
                                   /*force_first_run=*/false,
                                   /*onboarding_seen=*/false));
  assert(!ShouldAutoShowOnboarding(/*already_checked=*/false,
                                   /*is_off_the_record=*/true,
                                   /*suppress_onboarding=*/false,
                                   /*force_first_run=*/true,
                                   /*onboarding_seen=*/false));

  // Already triggered once in this process: do not trigger again.
  assert(!ShouldAutoShowOnboarding(/*already_checked=*/true,
                                   /*is_off_the_record=*/false,
                                   /*suppress_onboarding=*/false,
                                   /*force_first_run=*/true,
                                   /*onboarding_seen=*/false));

  return 0;
}
