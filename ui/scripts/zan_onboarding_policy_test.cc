#include <cassert>
#include <string_view>

#include "chrome/browser/ui/zan/zan_onboarding_policy.h"

int main() {
  using zan::IsOnboardingEnabledForPlatform;
  using zan::ShouldAutoShowOnboarding;

  assert(std::string_view(zan::kNoOnboardingSwitch) == "zan-no-onboarding");
  assert(std::string_view(zan::kWinOnboardingSwitch) == "zan-win-onboarding");

  // Platform gating: enabled by default on both non-Windows and Windows
  // (`--zan-win-onboarding` remains accepted as a backwards-compatible no-op).
  assert(IsOnboardingEnabledForPlatform(/*is_win=*/false,
                                        /*win_onboarding_switch_set=*/false));
  assert(IsOnboardingEnabledForPlatform(/*is_win=*/false,
                                        /*win_onboarding_switch_set=*/true));
  assert(IsOnboardingEnabledForPlatform(/*is_win=*/true,
                                        /*win_onboarding_switch_set=*/false));
  assert(IsOnboardingEnabledForPlatform(/*is_win=*/true,
                                        /*win_onboarding_switch_set=*/true));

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

  // Platform disabled (e.g. Windows without `--zan-win-onboarding`) suppresses
  // auto-onboarding even when `--force-first-run` is set.
  assert(!ShouldAutoShowOnboarding(/*already_checked=*/false,
                                   /*is_off_the_record=*/false,
                                   /*suppress_onboarding=*/false,
                                   /*force_first_run=*/false,
                                   /*onboarding_seen=*/false,
                                   /*platform_enabled=*/false));
  assert(!ShouldAutoShowOnboarding(/*already_checked=*/false,
                                   /*is_off_the_record=*/false,
                                   /*suppress_onboarding=*/false,
                                   /*force_first_run=*/true,
                                   /*onboarding_seen=*/false,
                                   /*platform_enabled=*/false));
  assert(ShouldAutoShowOnboarding(/*already_checked=*/false,
                                  /*is_off_the_record=*/false,
                                  /*suppress_onboarding=*/false,
                                  /*force_first_run=*/false,
                                  /*onboarding_seen=*/false,
                                  /*platform_enabled=*/true));

  return 0;
}
