#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ONBOARDING_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ONBOARDING_POLICY_H_

namespace zan {

inline constexpr char kOnboardingSeenPref[] = "zan.onboarding_seen";

// Cold start plays onboarding once per process when the user has not seen
// onboarding yet (`!onboarding_seen`), or when `--force-first-run` is passed,
// unless the window is off-the-record or `--no-first-run` is set.
inline constexpr bool ShouldAutoShowOnboarding(bool already_checked,
                                               bool is_off_the_record,
                                               bool no_first_run,
                                               bool force_first_run,
                                               bool onboarding_seen) {
  return !already_checked && !is_off_the_record && !no_first_run &&
         (force_first_run || !onboarding_seen);
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ONBOARDING_POLICY_H_
