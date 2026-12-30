// Offline pure C++20 unit test for Zan adaptive sync scheduler (PDR-012):
// structural (3s) vs browse (20s) debounce coalescing without delaying earlier
// deadlines, startup +2s pull, foreground/wake/reconnect (>30s) and Other
// Devices (>15s) stale pulls, foreground (60s) vs idle background (>5m -> 300s)
// adaptive polling, suspend stop, shutdown flush, 30s -> 2m -> 10m exponential
// backoff, paused_reauth dirty preservation, offline non-counting retry without
// mutating online_, in-flight epoch mismatch protection, and backward wall-clock
// clamping.

#include <cstdint>
#include <cstdlib>
#include <iostream>

#include "chrome/browser/ui/zan/zan_sync_policy.h"
#include "chrome/browser/ui/zan/zan_sync_scheduler.h"

namespace {

int g_checks = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    std::cerr << "ZAN_SYNC_SCHEDULER_FAIL: " << what << "\n";
    std::exit(1);
  }
}

void TestStartupAndDebounceCoalescing() {
  zan::SyncScheduler s;
  Check(!s.NextDueMs(1000).has_value(), "signed out has no due sync");
  Check(!s.ShouldFlushOnShutdown(), "signed out does not flush on shutdown");

  s.OnSessionActivated(10000);
  auto due = s.NextDueEntry(10000);
  Check(due.has_value() && due->due_ms == 12000 &&
            due->reason == zan::SyncTriggerReason::kStartupPull,
        "startup pull scheduled at +2s");
  Check(!s.PollDue(11999).has_value(), "not due before +2s");
  Check(s.PollDue(12000) == zan::SyncTriggerReason::kStartupPull,
        "startup pull due at +2s");

  const uint64_t ep1 = s.OnSyncStarted();
  Check(ep1 > 0, "OnSyncStarted returns non-zero epoch");
  Check(s.OnSyncStarted() == 0, "re-entrant OnSyncStarted rejected");
  Check(!s.NextDueMs(12000).has_value(), "in-flight blocks scheduling");
  Check(s.OnSyncSuccess(ep1, 12500), "matching epoch succeeds");

  // Browse dirty -> +20s (33500).
  s.MarkDirty(zan::SyncDirtyKind::kBrowse, 13500);
  Check(s.ShouldFlushOnShutdown(),
        "dirty signed-in session flushes on shutdown");
  due = s.NextDueEntry(13500);
  Check(due.has_value() && due->due_ms == 33500 &&
            due->reason == zan::SyncTriggerReason::kBrowseDebounce,
        "browse dirty schedules 20s debounce");

  // Structural dirty at 15000 -> tightens deadline to 18000 (never delays).
  s.MarkDirty(zan::SyncDirtyKind::kStructural, 15000);
  due = s.NextDueEntry(15000);
  Check(due.has_value() && due->due_ms == 18000 &&
            due->reason == zan::SyncTriggerReason::kStructuralDebounce,
        "structural dirty tightens browse deadline to 3s");

  // Subsequent browse dirty at 16000 -> must NOT delay 18000 deadline.
  s.MarkDirty(zan::SyncDirtyKind::kBrowse, 16000);
  due = s.NextDueEntry(16000);
  Check(due.has_value() && due->due_ms == 18000 &&
            due->reason == zan::SyncTriggerReason::kStructuralDebounce,
        "later browse dirty never pushes back earlier structural deadline");

  // Dirty arriving while in-flight is preserved for follow-up after success.
  const uint64_t ep2 = s.OnSyncStarted();
  s.MarkDirty(zan::SyncDirtyKind::kStructural, 18500);
  Check(s.OnSyncSuccess(ep2, 19000), "ep2 succeeds");
  due = s.NextDueEntry(19000);
  Check(due.has_value() && due->due_ms == 21500 &&
            due->reason == zan::SyncTriggerReason::kStructuralDebounce,
        "dirty while in-flight promotes cleanly after sync completes");
}

void TestStalePullsAdaptivePollAndSuspend() {
  zan::SyncScheduler s;
  s.OnSessionActivated(1000, /*schedule_startup_pull=*/false);
  Check(s.OnSyncSuccess(s.OnSyncStarted(), 10000), "initial sync");

  // Foreground poll at +60s (70000).
  auto due = s.NextDueEntry(10000);
  Check(due.has_value() && due->due_ms == 70000 &&
            due->reason == zan::SyncTriggerReason::kForegroundPoll,
        "foreground active polls at 60s");

  // Other Devices opened at +15s (not >15s) -> no immediate pull.
  Check(!s.OnOtherDevicesOpened(25000).has_value(),
        "Other Devices at exactly 15s is not stale");
  // Other Devices opened at +15001ms (>15s) -> immediate silent pull.
  Check(s.OnOtherDevicesOpened(25001) ==
            zan::SyncTriggerReason::kOtherDevicesOpened,
        "Other Devices >15s triggers silent refresh");
  Check(s.OnSyncSuccess(s.OnSyncStarted(), 26000), "other devices sync ok");

  // Backgrounded -> after 5m idle, poll degrades to 5m (300s).
  s.OnForegroundChanged(false, 26000);
  due = s.NextDueEntry(26000 + 60000);
  Check(due.has_value() &&
            due->reason == zan::SyncTriggerReason::kForegroundPoll,
        "background <5m has not yet entered idle poll");
  due = s.NextDueEntry(26000 + 300000);
  Check(due.has_value() && due->due_ms == 26000 + 300000 &&
            due->reason == zan::SyncTriggerReason::kBackgroundPoll,
        "background >=5m degrades poll to 300s");

  // Return to foreground when >30s stale -> immediate ForegroundResume.
  Check(s.OnForegroundChanged(true, 60000) ==
            zan::SyncTriggerReason::kForegroundResume,
        "foreground resume >30s triggers immediate pull");
  Check(s.OnSyncSuccess(s.OnSyncStarted(), 61000), "foreground sync ok");

  // Return to foreground when <=30s -> no immediate pull.
  s.OnForegroundChanged(false, 62000);
  Check(!s.OnForegroundChanged(true, 90000).has_value(),
        "foreground resume <=30s does not pull");

  // System suspend stops all scheduling; wake >30s pulls immediately.
  s.OnSystemSuspendChanged(true, 91000);
  Check(!s.NextDueMs(91000).has_value(), "suspended system stops all syncs");
  Check(!s.ShouldFlushOnShutdown(), "suspended system does not flush");
  Check(s.OnSystemSuspendChanged(false, 120000) ==
            zan::SyncTriggerReason::kWakeResume,
        "wake >30s after last success triggers immediate pull");
  Check(s.OnSyncSuccess(s.OnSyncStarted(), 121000), "wake sync ok");

  // True OS offline stops scheduling while preserving dirty; reconnect >30s pulls.
  s.MarkDirty(zan::SyncDirtyKind::kStructural, 122000);
  s.OnOnlineChanged(false, 123000);
  Check(!s.is_online() && !s.NextDueMs(123000).has_value(),
        "OS offline stops scheduling");
  Check(s.HasDirty(), "OS offline preserves pending dirty state");
  Check(s.OnOnlineChanged(true, 160000) ==
            zan::SyncTriggerReason::kNetworkReconnect,
        "reconnect >30s triggers immediate pull");
}

void TestBackoffOfflineReauthAndEpochGuard() {
  Check(zan::SyncBackoffDelayMs(0) == 0, "0 failures -> 0ms backoff");
  Check(zan::SyncBackoffDelayMs(1) == 30000, "1st failure -> 30s backoff");
  Check(zan::SyncBackoffDelayMs(2) == 120000, "2nd failure -> 2m backoff");
  Check(zan::SyncBackoffDelayMs(3) == 600000, "3rd failure -> 10m backoff");
  Check(zan::SyncBackoffDelayMs(10) == 600000, "capped at 10m backoff");

  zan::SyncScheduler s;
  s.OnSessionActivated(1000, /*schedule_startup_pull=*/false);
  s.MarkDirty(zan::SyncDirtyKind::kStructural, 1000);

  // 1st transient failure: 30s backoff, dirty restored, banner still hidden.
  Check(s.OnSyncFailure(s.OnSyncStarted(), 2000, /*auth_expired=*/false),
        "1st failure recorded");
  Check(s.consecutive_failures() == 1, "consecutive_failures == 1");
  Check(s.HasDirty(), "in-flight dirty restored on failure");
  Check(!zan::ShouldShowRecoveryBanner(true, "error", s.consecutive_failures()),
        "1st transient failure keeps banner hidden");
  auto due = s.NextDueEntry(2000);
  Check(due.has_value() && due->due_ms == 32000 &&
            due->reason == zan::SyncTriggerReason::kBackoffRetry,
        "1st failure retries after 30s");

  // 2nd failure: 2m backoff, banner shown.
  Check(s.OnSyncFailure(s.OnSyncStarted(), 32000, /*auth_expired=*/false),
        "2nd failure recorded");
  Check(s.consecutive_failures() == 2, "consecutive_failures == 2");
  Check(zan::ShouldShowRecoveryBanner(true, "error", s.consecutive_failures()),
        "2nd consecutive failure shows recovery banner");
  due = s.NextDueEntry(32000);
  Check(due.has_value() && due->due_ms == 152000,
        "2nd failure retries after 2m");

  // 3rd failure: 10m backoff.
  Check(s.OnSyncFailure(s.OnSyncStarted(), 152000, /*auth_expired=*/false),
        "3rd failure recorded");
  due = s.NextDueEntry(152000);
  Check(due.has_value() && due->due_ms == 752000,
        "3rd failure retries after 10m");

  // Auth expired: immediately pauses scheduling while preserving dirty state.
  Check(s.OnSyncFailure(s.OnSyncStarted(), 752000, /*auth_expired=*/true),
        "auth_expired recorded");
  Check(s.is_paused_reauth(), "auth_expired sets paused_reauth");
  Check(s.HasDirty(), "paused_reauth preserves pending dirty changes");
  Check(!s.NextDueMs(900000).has_value(), "paused_reauth halts scheduling");
  Check(zan::ShouldShowRecoveryBanner(true, "paused_reauth", 0),
        "paused_reauth shows recovery banner immediately");
  s.MarkDirty(zan::SyncDirtyKind::kBrowse, 800000);
  Check(s.HasDirty(), "MarkDirty during paused_reauth retains dirty state");

  // P1-1: Offline failure while OS reports online does NOT mutate online_ or
  // increment consecutive_failures, and still schedules a silent +30s retry.
  {
    zan::SyncScheduler off;
    off.OnSessionActivated(1000, /*schedule_startup_pull=*/false);
    off.MarkDirty(zan::SyncDirtyKind::kStructural, 1000);
    const uint64_t ep = off.OnSyncStarted();
    Check(off.OnSyncFailure(ep, 2000, /*auth_expired=*/false, /*offline=*/true),
          "offline failure accepted");
    Check(off.is_online(),
          "offline sync failure never mutates online_ (owned by OnOnlineChanged)");
    Check(off.consecutive_failures() == 0,
          "offline failure does not increment consecutive_failures");
    Check(off.HasDirty() && off.ShouldFlushOnShutdown(),
          "offline failure preserves dirty and shutdown flush eligibility");
    const auto retry_due = off.NextDueEntry(2000);
    Check(retry_due.has_value() && retry_due->due_ms == 32000 &&
              retry_due->reason == zan::SyncTriggerReason::kBackoffRetry,
          "offline failure while online still retries silently after 30s");
    Check(!zan::ShouldShowRecoveryBanner(true, "error",
                                         off.consecutive_failures()),
          "offline failure keeps recovery banner hidden");
    // Repeated offline failures while online back off 30s -> 2m -> 10m via
    // independent counter while keeping consecutive_failures == 0.
    Check(off.OnSyncFailure(off.OnSyncStarted(), 32000, false, true),
          "2nd offline failure accepted");
    Check(off.consecutive_failures() == 0 && off.is_online() &&
              off.NextDueMs(32000) == 152000,
          "2nd offline failure stays uncounted and backs off 2m");
    Check(off.OnSyncFailure(off.OnSyncStarted(), 152000, false, true),
          "3rd offline failure accepted");
    Check(off.consecutive_failures() == 0 && off.is_online() &&
              off.NextDueMs(152000) == 752000,
          "3rd offline failure stays uncounted and caps at 10m");
  }

  // P2-2: Stale/late callback from Session A cannot clear Session B's state,
  // and re-activating while in-flight preserves in-flight dirty edits.
  {
    zan::SyncScheduler ep_sched;
    ep_sched.OnSessionActivated(1000, /*schedule_startup_pull=*/false);
    ep_sched.MarkDirty(zan::SyncDirtyKind::kStructural, 1000);
    const uint64_t react_ep = ep_sched.OnSyncStarted();
    Check(react_ep > 0, "started before re-activation");
    ep_sched.OnSessionActivated(2000, /*schedule_startup_pull=*/true);
    Check(ep_sched.HasDirty(),
          "OnSessionActivated while in-flight restores in_flight_dirty_");
    Check(!ep_sched.OnSyncSuccess(react_ep, 2500),
          "stale pre-reactivation epoch rejected");
  }
  {
    zan::SyncScheduler ep_sched;
    ep_sched.OnSessionActivated(1000, /*schedule_startup_pull=*/false);
    const uint64_t session_a_ep = ep_sched.OnSyncStarted();
    ep_sched.SignOut();
    ep_sched.OnSessionActivated(5000, /*schedule_startup_pull=*/false);
    ep_sched.MarkDirty(zan::SyncDirtyKind::kStructural, 5000);
    const uint64_t session_b_ep = ep_sched.OnSyncStarted();
    ep_sched.MarkDirty(zan::SyncDirtyKind::kStructural, 5500);
    Check(!ep_sched.OnSyncSuccess(session_a_ep, 6000),
          "late session A success ignored");
    Check(!ep_sched.OnSyncFailure(session_a_ep, 6000),
          "late session A failure ignored");
    Check(ep_sched.is_in_flight() && ep_sched.HasDirty(),
          "session B in-flight and dirty state untouched by session A callback");
    Check(ep_sched.OnSyncSuccess(session_b_ep, 7000),
          "session B matching epoch succeeds");
  }

  // P2-1: Backward wall-clock jump clamps deadlines instead of locking out.
  {
    zan::SyncScheduler clk;
    clk.OnSessionActivated(10000000, /*schedule_startup_pull=*/false);
    Check(clk.OnSyncSuccess(clk.OnSyncStarted(), 10000000), "sync at t=10M");
    Check(clk.OnSyncFailure(clk.OnSyncStarted(), 10001000, false, false),
          "backoff until 10031000");
    // Clock jumps backward by 1 hour (3,600,000 ms).
    const int64_t rolled_back_now = 10000000 - 3600000;
    const auto clamped = clk.NextDueMs(rolled_back_now);
    Check(clamped.has_value() &&
              *clamped == rolled_back_now + zan::kSyncBackoffMaxMs,
          "backward clock jump statefully clamps backoff to now + max backoff");
    // Advancing past the clamped deadline fires (does not slide forward).
    Check(clk.PollDue(rolled_back_now + zan::kSyncBackoffMaxMs) ==
              zan::SyncTriggerReason::kBackoffRetry,
          "statefully clamped backoff fires once clock reaches clamped due");
    // Fresh session rollback: poll anchor clamps to rolled_back_now + 60s.
    zan::SyncScheduler clk2;
    clk2.OnSessionActivated(10000000, /*schedule_startup_pull=*/false);
    Check(clk2.OnSyncSuccess(clk2.OnSyncStarted(), 10000000), "sync at t=10M");
    const auto poll_clamped = clk2.NextDueMs(rolled_back_now);
    Check(poll_clamped.has_value() &&
              *poll_clamped == rolled_back_now + zan::kSyncForegroundPollMs,
          "backward clock jump clamps poll deadline to now + 60s");
    Check(clk2.PollDue(rolled_back_now + zan::kSyncForegroundPollMs) ==
              zan::SyncTriggerReason::kForegroundPoll,
          "statefully clamped poll fires after 60s without sliding");
    // P2-4: Clock rollback triggers immediate stale pull on Other Devices open
    // (rolled_back detected before InBackoffCooldown rewrites last_success_ms_).
    zan::SyncScheduler clk3;
    clk3.OnSessionActivated(10000000, /*schedule_startup_pull=*/false);
    Check(clk3.OnSyncSuccess(clk3.OnSyncStarted(), 10000000), "sync at t=10M");
    Check(clk3.OnOtherDevicesOpened(rolled_back_now) ==
              zan::SyncTriggerReason::kOtherDevicesOpened,
          "backward clock jump triggers immediate stale pull on Other Devices");
  }

  // CancelInFlightSync: clears in_flight_ and restores dirty edits without
  // mutating failure counters or backoff; rejects wrong/zero epochs.
  {
    zan::SyncScheduler cs;
    cs.OnSessionActivated(100000, /*schedule_startup_pull=*/false);
    cs.MarkDirty(zan::SyncDirtyKind::kStructural, 100000);
    const uint64_t ep = cs.OnSyncStarted();
    Check(ep != 0 && cs.is_in_flight(), "CancelInFlightSync: sync started");
    Check(!cs.CancelInFlightSync(0), "CancelInFlightSync rejects epoch 0");
    Check(!cs.CancelInFlightSync(ep + 1),
          "CancelInFlightSync rejects mismatched epoch");
    Check(cs.is_in_flight(), "still in_flight after rejected cancel");
    Check(cs.CancelInFlightSync(ep), "CancelInFlightSync accepts active epoch");
    Check(!cs.is_in_flight() && cs.consecutive_failures() == 0,
          "CancelInFlightSync clears in_flight without incrementing failures");
    Check(cs.ShouldFlushOnShutdown(),
          "CancelInFlightSync restores in-flight dirty edits");
    Check(cs.OnSyncStarted() != 0,
          "new sync can start cleanly after CancelInFlightSync");
  }

  // ScheduleImmediateRetry: clears backoff and schedules a prompt kInstallReady
  // trigger without violating in-flight or signed-out guards.
  {
    zan::SyncScheduler ir;
    ir.ScheduleImmediateRetry(100000, 50);
    Check(!ir.NextDueMs(100000).has_value(),
          "ScheduleImmediateRetry is no-op while signed out");
    ir.OnSessionActivated(100000, /*schedule_startup_pull=*/false);
    const uint64_t ep = ir.OnSyncStarted();
    Check(ir.OnSyncFailure(ep, 100100, false, false), "enter 30s backoff");
    Check(ir.backoff_until_ms().has_value() && ir.consecutive_failures() == 1,
          "backoff armed before ScheduleImmediateRetry");
    ir.ScheduleImmediateRetry(100200, 50);
    Check(!ir.backoff_until_ms().has_value() && ir.consecutive_failures() == 0,
          "ScheduleImmediateRetry clears stale backoff");
    const auto due = ir.NextDueEntry(100200);
    Check(due.has_value() && due->due_ms == 100250 &&
              due->reason == zan::SyncTriggerReason::kInstallReady,
          "ScheduleImmediateRetry sets prompt kInstallReady due");
    Check(ir.PollDue(100250) == zan::SyncTriggerReason::kInstallReady,
          "ScheduleImmediateRetry fires at due_ms");
    // Clamp excessively large delay to kSyncStartupPullDelayMs.
    ir.ScheduleImmediateRetry(100300, 999999);
    const auto clamped = ir.NextDueEntry(100300);
    Check(clamped.has_value() &&
              clamped->due_ms <= 100300 + zan::kSyncStartupPullDelayMs,
          "ScheduleImmediateRetry clamps delay to startup pull window");
  }

  // Re-login resets failures & resumes.
  s.OnSessionActivated(910000);
  Check(!s.is_paused_reauth() && s.consecutive_failures() == 0,
        "re-activation clears paused_reauth and failure counter");
  s.SignOut();
  Check(!s.is_signed_in() && !s.NextDueMs(920000).has_value(),
        "SignOut stops all scheduling");
}

void TestPrefWriteRpcProfileDeletedPassthrough() {
  // 1. In-flight or queued callback fired with error="profile_deleted" during
  //    shutdown (or after WeakPtr invalidation) MUST preserve "profile_deleted".
  Check(zan::ResolvePrefWriteRpcError(false, "profile_deleted",
                                      /*coordinator_alive=*/false,
                                      /*shutting_down=*/true,
                                      /*permanently_deleted=*/false) ==
            "profile_deleted",
        "post-invalidation profile_deleted error is preserved");
  Check(zan::ResolvePrefWriteRpcError(false, "profile_deleted",
                                      /*coordinator_alive=*/true,
                                      /*shutting_down=*/true,
                                      /*permanently_deleted=*/true) ==
            "profile_deleted",
        "shutting-down profile_deleted error is preserved");
  // 2. Even if store returned ok=true or generic error after permanent deletion
  //    was latched, permanently_deleted=true still reports "profile_deleted".
  Check(zan::ResolvePrefWriteRpcError(true, "", /*coordinator_alive=*/true,
                                      /*shutting_down=*/true,
                                      /*permanently_deleted=*/true) ==
            "profile_deleted",
        "permanently_deleted overrides ok=true during shutdown");
  // 3. Normal shutdown (not deleting) maps to "sync_unavailable".
  Check(zan::ResolvePrefWriteRpcError(false, "sync_unavailable",
                                      /*coordinator_alive=*/true,
                                      /*shutting_down=*/true,
                                      /*permanently_deleted=*/false) ==
            "sync_unavailable",
        "normal shutdown maps to sync_unavailable");
  // 4. Normal persistence failure falls back to "sync_persist_failed" if empty.
  Check(zan::ResolvePrefWriteRpcError(false, "", /*coordinator_alive=*/true,
                                      /*shutting_down=*/false,
                                      /*permanently_deleted=*/false) ==
            "sync_persist_failed",
        "empty persistence failure falls back to sync_persist_failed");
  Check(zan::ResolvePrefWriteRpcError(false, "disk_full",
                                      /*coordinator_alive=*/true,
                                      /*shutting_down=*/false,
                                      /*permanently_deleted=*/false) ==
            "disk_full",
        "non-empty persistence failure is passed through");
  // 5. Healthy success returns empty error.
  Check(zan::ResolvePrefWriteRpcError(true, "", /*coordinator_alive=*/true,
                                      /*shutting_down=*/false,
                                      /*permanently_deleted=*/false)
            .empty(),
        "healthy pref write returns empty error");
}

}  // namespace

int main() {
  TestStartupAndDebounceCoalescing();
  TestStalePullsAdaptivePollAndSuspend();
  TestBackoffOfflineReauthAndEpochGuard();
  TestPrefWriteRpcProfileDeletedPassthrough();
  std::cout << "ZAN_SYNC_SCHEDULER_PASS checks=" << g_checks << "\n";
  return 0;
}
