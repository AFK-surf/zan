#ifndef CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_CLOSE_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_CLOSE_POLICY_H_

#include <set>
#include <string>
#include <string_view>

namespace zan {

inline constexpr char kWindowCloseTabPolicyPref[] =
    "zan.window_close_tab_policy";
inline constexpr char kPreserveSessionNextRestorePref[] =
    "zan.preserve_session_next_restore";

inline constexpr char kWindowCloseTabPolicyKeepAll[] = "keep_all";
inline constexpr char kWindowCloseTabPolicyKeepPinned[] = "keep_pinned";
inline constexpr char kWindowCloseTabPolicyClearAll[] = "clear_all";

enum class WindowCloseTabPolicy {
  kKeepAll,
  kKeepPinned,
  kClearAll,
};

constexpr bool IsValidWindowCloseTabPolicyString(std::string_view value) {
  return value == kWindowCloseTabPolicyKeepAll ||
         value == kWindowCloseTabPolicyKeepPinned ||
         value == kWindowCloseTabPolicyClearAll;
}

constexpr WindowCloseTabPolicy ParseWindowCloseTabPolicy(
    std::string_view value) {
  if (value == kWindowCloseTabPolicyKeepPinned) {
    return WindowCloseTabPolicy::kKeepPinned;
  }
  if (value == kWindowCloseTabPolicyClearAll) {
    return WindowCloseTabPolicy::kClearAll;
  }
  return WindowCloseTabPolicy::kKeepAll;
}

constexpr std::string_view WindowCloseTabPolicyToString(
    WindowCloseTabPolicy policy) {
  switch (policy) {
    case WindowCloseTabPolicy::kKeepAll:
      return kWindowCloseTabPolicyKeepAll;
    case WindowCloseTabPolicy::kKeepPinned:
      return kWindowCloseTabPolicyKeepPinned;
    case WindowCloseTabPolicy::kClearAll:
      return kWindowCloseTabPolicyClearAll;
  }
  return kWindowCloseTabPolicyKeepAll;
}

// On macOS, closing the last browser window with the red X leaves the process
// running and records the window in SessionService::pending_window_close_ids_.
// Reopening via Dock click, Cmd+N, Cmd+T, Cmd+L, or external link should
// restore the pending session under keep_all / keep_pinned instead of creating
// a blank window that calls CommitPendingCloses() and wipes all tabs.
constexpr bool ShouldAttemptSessionRestoreOnMacReopen(
    WindowCloseTabPolicy policy,
    bool shell_enabled) {
  if (!shell_enabled) {
    return false;
  }
  return policy == WindowCloseTabPolicy::kKeepAll ||
         policy == WindowCloseTabPolicy::kKeepPinned;
}

// When Zan Shell is active and either the policy retains tabs on reopen
// (keep_all / keep_pinned) or a one-shot update relaunch preserve is active,
// SessionService::RestoreIfNecessary / member restore must not be blocked by a
// stale non-kLast Chromium startup pref.
constexpr bool ShouldBypassStartupPrefForRestore(WindowCloseTabPolicy policy,
                                                 bool shell_enabled,
                                                 bool preserve_once) {
  if (!shell_enabled) {
    return false;
  }
  return preserve_once || policy == WindowCloseTabPolicy::kKeepAll ||
         policy == WindowCloseTabPolicy::kKeepPinned;
}

// Under clear_all, closing the last window (when not quitting and not
// preserving once for an update relaunch) commits the window close immediately
// rather than keeping it in pending_window_close_ids_, so a subsequent Cmd+Q
// and cold launch will not resurrect the closed window.
constexpr bool ShouldCommitLastWindowCloseImmediately(
    WindowCloseTabPolicy policy,
    bool shell_enabled,
    bool is_quitting,
    bool preserve_once) {
  if (!shell_enabled || is_quitting || preserve_once) {
    return false;
  }
  return policy == WindowCloseTabPolicy::kClearAll;
}

// Decides whether an individual restored tab survives session restore.
// Crash recovery and one-shot update relaunch always preserve the full session.
constexpr bool ShouldRestoreSessionTab(WindowCloseTabPolicy policy,
                                       bool is_pinned,
                                       bool is_crash_recovery,
                                       bool preserve_once) {
  if (is_crash_recovery || preserve_once ||
      policy == WindowCloseTabPolicy::kKeepAll) {
    return true;
  }
  if (policy == WindowCloseTabPolicy::kKeepPinned) {
    return is_pinned;
  }
  return false;
}

// Under clear_all (when not crash recovery and not a one-shot update relaunch),
// suppress restoring saved normal/popup windows on startup / member restore.
constexpr bool ShouldSuppressStartupSessionRestore(WindowCloseTabPolicy policy,
                                                   bool is_crash_recovery,
                                                   bool preserve_once) {
  return policy == WindowCloseTabPolicy::kClearAll && !is_crash_recovery &&
         !preserve_once;
}

// Process-lifetime tracker that latches the one-shot update-relaunch preserve
// pref once per boot and tracks per-profile first-restore consumption.
// This guarantees:
// 1. Primary profile, Route D member profiles, and secondary profiles all get
//    their one-shot full-session preserve after Restart to Update.
// 2. After a profile completes its first boot restore (whether crash recovery
//    or update relaunch), subsequent intentional window closes + reopens in
//    the SAME process no longer inherit stale kCrashed / update exemptions.
class BootSessionRestoreTracker {
 public:
  // Latches `disk_flag` on the first call in this process. Returns true if
  // `disk_flag` was true on that first latch (so the caller clears the disk
  // pref immediately to avoid leaking into a future cold launch).
  bool LatchBootUpdatePreserve(bool disk_flag) {
    if (initialized_) {
      return false;
    }
    initialized_ = true;
    boot_update_preserve_active_ = disk_flag;
    return disk_flag;
  }

  bool boot_update_preserve_active() const {
    return boot_update_preserve_active_;
  }

  bool IsProfileConsumed(std::string_view profile_key) const {
    return consumed_profiles_.find(profile_key) != consumed_profiles_.end();
  }

  void PeekProfileBootRestore(std::string_view profile_key,
                              bool last_exit_crashed,
                              bool& out_is_crash_recovery,
                              bool& out_preserve_once) const {
    if (IsProfileConsumed(profile_key)) {
      out_is_crash_recovery = false;
      out_preserve_once = false;
      return;
    }
    out_is_crash_recovery = last_exit_crashed;
    out_preserve_once = boot_update_preserve_active_;
  }

  void ConsumeProfileBootRestore(std::string_view profile_key,
                                 bool last_exit_crashed,
                                 bool& out_is_crash_recovery,
                                 bool& out_preserve_once) {
    PeekProfileBootRestore(profile_key, last_exit_crashed,
                           out_is_crash_recovery, out_preserve_once);
    consumed_profiles_.emplace(profile_key);
  }

  void ArmUpdateRestartPreserve() { update_restart_preserve_armed_ = true; }
  void CancelUpdateRestartPreserve() { update_restart_preserve_armed_ = false; }
  bool IsUpdateRestartPreserveArmed() const {
    return update_restart_preserve_armed_;
  }
  bool ConsumeUpdateRestartPreserveArmed() {
    const bool was_armed = update_restart_preserve_armed_;
    update_restart_preserve_armed_ = false;
    return was_armed;
  }

  void ResetForTesting() {
    initialized_ = false;
    boot_update_preserve_active_ = false;
    update_restart_preserve_armed_ = false;
    consumed_profiles_.clear();
  }

 private:
  bool initialized_ = false;
  bool boot_update_preserve_active_ = false;
  bool update_restart_preserve_armed_ = false;
  std::set<std::string, std::less<>> consumed_profiles_;
};

inline BootSessionRestoreTracker& GlobalBootSessionRestoreTracker() {
  static BootSessionRestoreTracker* tracker = new BootSessionRestoreTracker();
  return *tracker;
}

inline void ArmUpdateRestartPreserve() {
  GlobalBootSessionRestoreTracker().ArmUpdateRestartPreserve();
}

inline void CancelUpdateRestartPreserve() {
  GlobalBootSessionRestoreTracker().CancelUpdateRestartPreserve();
}

inline bool IsUpdateRestartPreserveArmed() {
  return GlobalBootSessionRestoreTracker().IsUpdateRestartPreserveArmed();
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_CLOSE_POLICY_H_
