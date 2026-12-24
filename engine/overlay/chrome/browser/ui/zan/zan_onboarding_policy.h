#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ONBOARDING_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ONBOARDING_POLICY_H_

namespace zan {

inline constexpr char kOnboardingSeenPref[] = "zan.onboarding_seen";
inline constexpr char kNoOnboardingSwitch[] = "zan-no-onboarding";
inline constexpr char kWinOnboardingSwitch[] = "zan-win-onboarding";

// Onboarding is enabled by default on all desktop platforms (macOS and
// Windows). `--zan-win-onboarding` is retained as a backwards-compatible no-op
// switch; automation scripts suppress onboarding via `--zan-no-onboarding`.
inline constexpr bool IsOnboardingEnabledForPlatform(
    bool is_win,
    bool win_onboarding_switch_set) {
  (void)is_win;
  (void)win_onboarding_switch_set;
  return true;
}

// Cold start plays onboarding once per process when the platform enables
// onboarding and the user has not seen onboarding yet (`!onboarding_seen`), or
// when `--force-first-run` is passed, unless the window is off-the-record or
// `--zan-no-onboarding` is set.
//
// `--no-first-run` is injected by the macOS and Windows official launchers to
// suppress Chromium's native first-run dialog and intentionally does not block
// Zan's welcome flow. Automation scripts that want to suppress Zan onboarding
// should pass `--zan-no-onboarding` (or set `zan.onboarding_seen: true` in
// `Local State`).
inline constexpr bool ShouldAutoShowOnboarding(bool already_checked,
                                               bool is_off_the_record,
                                               bool suppress_onboarding,
                                               bool force_first_run,
                                               bool onboarding_seen,
                                               bool platform_enabled = true) {
  return platform_enabled && !already_checked && !is_off_the_record &&
         !suppress_onboarding && (force_first_run || !onboarding_seen);
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ONBOARDING_POLICY_H_
