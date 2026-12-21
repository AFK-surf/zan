#include "chrome/browser/ui/zan/zan_window_close_policy.h"

#include <cstdio>
#include <cstdlib>

namespace {

int g_failures = 0;

void Expect(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    ++g_failures;
  }
}

using zan::BootSessionRestoreTracker;
using zan::IsValidWindowCloseTabPolicyString;
using zan::ParseWindowCloseTabPolicy;
using zan::ShouldAttemptSessionRestoreOnMacReopen;
using zan::ShouldBypassStartupPrefForRestore;
using zan::ShouldCommitLastWindowCloseImmediately;
using zan::ShouldRestoreSessionTab;
using zan::ShouldSuppressStartupSessionRestore;
using zan::WindowCloseTabPolicy;
using zan::WindowCloseTabPolicyToString;

void TestParseAndValidation() {
  Expect(IsValidWindowCloseTabPolicyString("keep_all"), "keep_all valid");
  Expect(IsValidWindowCloseTabPolicyString("keep_pinned"), "keep_pinned valid");
  Expect(IsValidWindowCloseTabPolicyString("clear_all"), "clear_all valid");
  Expect(!IsValidWindowCloseTabPolicyString(""), "empty invalid");
  Expect(!IsValidWindowCloseTabPolicyString("KEEP_ALL"), "uppercase invalid");
  Expect(!IsValidWindowCloseTabPolicyString("keep_none"), "unknown invalid");

  Expect(ParseWindowCloseTabPolicy("keep_all") == WindowCloseTabPolicy::kKeepAll,
         "parse keep_all");
  Expect(ParseWindowCloseTabPolicy("keep_pinned") ==
             WindowCloseTabPolicy::kKeepPinned,
         "parse keep_pinned");
  Expect(ParseWindowCloseTabPolicy("clear_all") ==
             WindowCloseTabPolicy::kClearAll,
         "parse clear_all");
  // Unknown / corrupted pref values safely fall back to keep_all.
  Expect(ParseWindowCloseTabPolicy("") == WindowCloseTabPolicy::kKeepAll,
         "empty falls back to keep_all");
  Expect(ParseWindowCloseTabPolicy("garbage") == WindowCloseTabPolicy::kKeepAll,
         "unknown falls back to keep_all");

  Expect(WindowCloseTabPolicyToString(WindowCloseTabPolicy::kKeepAll) ==
             "keep_all",
         "to_string keep_all");
  Expect(WindowCloseTabPolicyToString(WindowCloseTabPolicy::kKeepPinned) ==
             "keep_pinned",
         "to_string keep_pinned");
  Expect(WindowCloseTabPolicyToString(WindowCloseTabPolicy::kClearAll) ==
             "clear_all",
         "to_string clear_all");
}

void TestMacReopenDecision() {
  Expect(ShouldAttemptSessionRestoreOnMacReopen(WindowCloseTabPolicy::kKeepAll,
                                                true),
         "keep_all restores on mac reopen");
  Expect(ShouldAttemptSessionRestoreOnMacReopen(
             WindowCloseTabPolicy::kKeepPinned, true),
         "keep_pinned restores on mac reopen");
  Expect(!ShouldAttemptSessionRestoreOnMacReopen(
             WindowCloseTabPolicy::kClearAll, true),
         "clear_all does not restore on mac reopen");
  // Non-Zan shell never overrides Chromium default behavior.
  Expect(!ShouldAttemptSessionRestoreOnMacReopen(WindowCloseTabPolicy::kKeepAll,
                                                 false),
         "shell disabled: keep_all false");
  Expect(!ShouldAttemptSessionRestoreOnMacReopen(
             WindowCloseTabPolicy::kKeepPinned, false),
         "shell disabled: keep_pinned false");
  Expect(!ShouldAttemptSessionRestoreOnMacReopen(
             WindowCloseTabPolicy::kClearAll, false),
         "shell disabled: clear_all false");
}

void TestImmediateCommitOnLastWindowClose() {
  Expect(ShouldCommitLastWindowCloseImmediately(WindowCloseTabPolicy::kClearAll,
                                                /*shell_enabled=*/true,
                                                /*is_quitting=*/false,
                                                /*preserve_once=*/false),
         "clear_all commits last window close immediately");
  Expect(!ShouldCommitLastWindowCloseImmediately(
             WindowCloseTabPolicy::kClearAll,
             /*shell_enabled=*/true,
             /*is_quitting=*/true,
             /*preserve_once=*/false),
         "clear_all while quitting does not commit immediately");
  Expect(!ShouldCommitLastWindowCloseImmediately(
             WindowCloseTabPolicy::kClearAll,
             /*shell_enabled=*/true,
             /*is_quitting=*/false,
             /*preserve_once=*/true),
         "clear_all with preserve_once does not commit immediately");
  Expect(!ShouldCommitLastWindowCloseImmediately(
             WindowCloseTabPolicy::kClearAll,
             /*shell_enabled=*/false,
             /*is_quitting=*/false,
             /*preserve_once=*/false),
         "shell disabled never commits immediately");
  Expect(!ShouldCommitLastWindowCloseImmediately(WindowCloseTabPolicy::kKeepAll,
                                                 true, false, false),
         "keep_all keeps pending close");
  Expect(!ShouldCommitLastWindowCloseImmediately(
             WindowCloseTabPolicy::kKeepPinned, true, false, false),
         "keep_pinned keeps pending close");
}

void TestRestoreTabFilteringAndSuppression() {
  // keep_all: restores both pinned and unpinned tabs.
  Expect(ShouldRestoreSessionTab(WindowCloseTabPolicy::kKeepAll, false, false,
                                 false),
         "keep_all restores normal tab");
  Expect(ShouldRestoreSessionTab(WindowCloseTabPolicy::kKeepAll, true, false,
                                 false),
         "keep_all restores pinned tab");
  Expect(!ShouldSuppressStartupSessionRestore(WindowCloseTabPolicy::kKeepAll,
                                              false, false),
         "keep_all does not suppress startup restore");

  // keep_pinned: restores pinned tabs only (unless crash or preserve_once).
  Expect(!ShouldRestoreSessionTab(WindowCloseTabPolicy::kKeepPinned, false,
                                  false, false),
         "keep_pinned drops normal tab");
  Expect(ShouldRestoreSessionTab(WindowCloseTabPolicy::kKeepPinned, true, false,
                                 false),
         "keep_pinned keeps pinned tab");
  Expect(ShouldRestoreSessionTab(WindowCloseTabPolicy::kKeepPinned, false, true,
                                 false),
         "keep_pinned + crash recovery keeps normal tab");
  Expect(ShouldRestoreSessionTab(WindowCloseTabPolicy::kKeepPinned, false,
                                 false, true),
         "keep_pinned + preserve_once keeps normal tab");
  Expect(!ShouldSuppressStartupSessionRestore(WindowCloseTabPolicy::kKeepPinned,
                                              false, false),
         "keep_pinned does not suppress startup restore");

  // clear_all: drops all tabs unless crash recovery or preserve_once.
  Expect(!ShouldRestoreSessionTab(WindowCloseTabPolicy::kClearAll, false, false,
                                  false),
         "clear_all drops normal tab");
  Expect(!ShouldRestoreSessionTab(WindowCloseTabPolicy::kClearAll, true, false,
                                  false),
         "clear_all drops pinned tab");
  Expect(ShouldSuppressStartupSessionRestore(WindowCloseTabPolicy::kClearAll,
                                             false, false),
         "clear_all suppresses startup restore");
  Expect(ShouldRestoreSessionTab(WindowCloseTabPolicy::kClearAll, false, true,
                                 false),
         "clear_all + crash recovery keeps normal tab");
  Expect(ShouldRestoreSessionTab(WindowCloseTabPolicy::kClearAll, true, true,
                                 false),
         "clear_all + crash recovery keeps pinned tab");
  Expect(!ShouldSuppressStartupSessionRestore(WindowCloseTabPolicy::kClearAll,
                                              true, false),
         "clear_all + crash recovery does not suppress");
  Expect(ShouldRestoreSessionTab(WindowCloseTabPolicy::kClearAll, false, false,
                                 true),
         "clear_all + preserve_once keeps normal tab");
  Expect(ShouldRestoreSessionTab(WindowCloseTabPolicy::kClearAll, true, false,
                                 true),
         "clear_all + preserve_once keeps pinned tab");
  Expect(!ShouldSuppressStartupSessionRestore(WindowCloseTabPolicy::kClearAll,
                                              false, true),
         "clear_all + preserve_once does not suppress");
}

void TestStartupPrefBypass() {
  Expect(!ShouldBypassStartupPrefForRestore(WindowCloseTabPolicy::kKeepAll,
                                            false, false),
         "shell disabled never bypasses startup pref");
  Expect(!ShouldBypassStartupPrefForRestore(WindowCloseTabPolicy::kClearAll,
                                            false, true),
         "shell disabled + preserve_once never bypasses startup pref");
  Expect(ShouldBypassStartupPrefForRestore(WindowCloseTabPolicy::kKeepAll, true,
                                           false),
         "keep_all bypasses non-kLast startup pref");
  Expect(ShouldBypassStartupPrefForRestore(WindowCloseTabPolicy::kKeepPinned,
                                           true, false),
         "keep_pinned bypasses non-kLast startup pref");
  Expect(!ShouldBypassStartupPrefForRestore(WindowCloseTabPolicy::kClearAll,
                                            true, false),
         "clear_all does not bypass startup pref without preserve_once");
  Expect(ShouldBypassStartupPrefForRestore(WindowCloseTabPolicy::kClearAll,
                                           true, true),
         "clear_all + preserve_once bypasses startup pref for update relaunch");
}

void TestBootSessionRestoreTracker() {
  // 1. Update relaunch: disk flag latched once per boot, cleared once, and
  // preserved across primary + Route D member + secondary profiles, then NOT
  // inherited by subsequent same-process reopens.
  {
    BootSessionRestoreTracker tracker;
    Expect(tracker.LatchBootUpdatePreserve(true),
           "first latch with true requests clearing disk pref");
    Expect(!tracker.LatchBootUpdatePreserve(false),
           "second latch is a no-op and does not overwrite latched true");
    Expect(tracker.boot_update_preserve_active(),
           "latched update preserve remains active for this boot");

    bool crash = false, preserve = false;
    tracker.PeekProfileBootRestore("Default", false, crash, preserve);
    Expect(!crash && preserve, "peek Default before consume sees preserve=true");
    Expect(!tracker.IsProfileConsumed("Default"), "peek does not consume");

    tracker.ConsumeProfileBootRestore("Default", false, crash, preserve);
    Expect(!crash && preserve, "Default first boot restore gets preserve=true");
    Expect(tracker.IsProfileConsumed("Default"), "Default now consumed");

    // Route D member and secondary profile still get preserve=true on their
    // first restore in this boot!
    tracker.ConsumeProfileBootRestore("Profile 2", false, crash, preserve);
    Expect(!crash && preserve,
           "Route D member first boot restore gets preserve=true");
    tracker.ConsumeProfileBootRestore("Profile 3", false, crash, preserve);
    Expect(!crash && preserve,
           "secondary profile first boot restore gets preserve=true");

    // Subsequent reopen of Default in the SAME process must NOT inherit
    // update preserve.
    tracker.ConsumeProfileBootRestore("Default", false, crash, preserve);
    Expect(!crash && !preserve,
           "Default second restore in same process gets preserve=false");
  }

  // 2. Crash recovery: first boot restore of a profile gets crash=true, but
  // subsequent intentional close + reopen in the SAME process (where
  // ExitTypeService still reports kCrashed) gets crash=false!
  {
    BootSessionRestoreTracker tracker;
    Expect(!tracker.LatchBootUpdatePreserve(false),
           "latch with false does not request clearing disk pref");

    bool crash = false, preserve = false;
    tracker.ConsumeProfileBootRestore("Default", true, crash, preserve);
    Expect(crash && !preserve, "Default first boot restore gets crash=true");

    tracker.ConsumeProfileBootRestore("Default", true, crash, preserve);
    Expect(!crash && !preserve,
           "Default second restore in same process does NOT reuse kCrashed");

    // Another profile whose own first restore happens later still gets its own
    // one-shot crash recovery.
    tracker.ConsumeProfileBootRestore("Profile 2", true, crash, preserve);
    Expect(crash && !preserve,
           "Profile 2 first boot restore still gets its own crash=true");
    tracker.ConsumeProfileBootRestore("Profile 2", true, crash, preserve);
    Expect(!crash && !preserve,
           "Profile 2 second restore in same process gets crash=false");
  }

  // 3. P0-2: Update restart armed -> confirm (OnShutdownStarting) vs cancel
  // (SetTryingToQuit(false)).
  {
    BootSessionRestoreTracker tracker;
    Expect(!tracker.IsUpdateRestartPreserveArmed(), "initially unarmed");
    tracker.ArmUpdateRestartPreserve();
    Expect(tracker.IsUpdateRestartPreserveArmed(), "armed after relaunch");
    tracker.CancelUpdateRestartPreserve();
    Expect(!tracker.IsUpdateRestartPreserveArmed(), "cleared on cancel");
    Expect(!tracker.ConsumeUpdateRestartPreserveArmed(),
           "consume returns false after cancel");

    tracker.ArmUpdateRestartPreserve();
    Expect(tracker.ConsumeUpdateRestartPreserveArmed(),
           "consume returns true once on confirmed shutdown");
    Expect(!tracker.IsUpdateRestartPreserveArmed(),
           "unarmed after consume");
    Expect(!tracker.ConsumeUpdateRestartPreserveArmed(),
           "second consume is false");

    tracker.ArmUpdateRestartPreserve();
    tracker.ResetForTesting();
    Expect(!tracker.IsUpdateRestartPreserveArmed(),
           "ResetForTesting clears armed flag");
  }
}

}  // namespace

int main() {
  TestParseAndValidation();
  TestMacReopenDecision();
  TestImmediateCommitOnLastWindowClose();
  TestRestoreTabFilteringAndSuppression();
  TestStartupPrefBypass();
  TestBootSessionRestoreTracker();
  if (g_failures != 0) {
    std::fprintf(stderr, "window_close_policy_test: %d failure(s)\n",
                 g_failures);
    return EXIT_FAILURE;
  }
  std::printf("WINDOW_CLOSE_POLICY_TEST_PASS\n");
  return EXIT_SUCCESS;
}
