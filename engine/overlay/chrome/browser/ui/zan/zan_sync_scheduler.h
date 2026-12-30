#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SYNC_SCHEDULER_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SYNC_SCHEDULER_H_

// Pure Sans-IO C++20 adaptive sync scheduler for Zan optional Google Drive sync
// (PDR-012). Zero Chromium headers, zero OS headers, zero wall-clock calls,
// zero raw pointer members, and clean under `-Wunsafe-buffer-usage -Werror` +
// ASan/UBSan. Aligned with Peng's adaptive schedule and mobile's
// `sync_scheduler.pion`.
//
// Clock contract:
//   Callers MUST pass a wall-clock UTC epoch millisecond timestamp (`now_ms`,
//   e.g. `base::Time::Now().InMillisecondsSinceUnixEpoch()`) that continues
//   advancing across system sleep (do NOT pass macOS `TimeTicks`, which pauses
//   during sleep). If the wall clock jumps backward (`now_ms` moves before
//   recorded anchors or deadlines exceed their maximum window), `NextDueEntry`
//   and stale-pull checks clamp/reset safely so sync never locks out.

#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

namespace zan {

inline constexpr int64_t kSyncDebounceStructuralMs = 3000;
inline constexpr int64_t kSyncDebounceBrowseMs = 20000;
inline constexpr int64_t kSyncShutdownFlushTimeoutMs = 2500;
inline constexpr int64_t kSyncStartupPullDelayMs = 2000;
inline constexpr int64_t kSyncPullForegroundStaleMs = 30000;
inline constexpr int64_t kSyncPullOtherDevicesStaleMs = 15000;
inline constexpr int64_t kSyncForegroundPollMs = 60000;
inline constexpr int64_t kSyncIdleThresholdMs = 300000;
inline constexpr int64_t kSyncBackgroundPollMs = 300000;

inline constexpr int64_t kSyncBackoffStep1Ms = 30000;
inline constexpr int64_t kSyncBackoffStep2Ms = 120000;
inline constexpr int64_t kSyncBackoffMaxMs = 600000;

enum class SyncDirtyKind {
  kStructural,  // spaces/favorites/folders/pinnedTabs/archivedTabs/boosts/bookmarks/extensions (3s)
  kBrowse,      // tabs/history (20s)
};

enum class SyncTriggerReason {
  kStartupPull,
  kStructuralDebounce,
  kBrowseDebounce,
  kForegroundResume,
  kWakeResume,
  kNetworkReconnect,
  kOtherDevicesOpened,
  kForegroundPoll,
  kBackgroundPoll,
  kBackoffRetry,
  kInstallReady,
};

struct SyncDueEntry {
  int64_t due_ms = 0;
  SyncTriggerReason reason = SyncTriggerReason::kForegroundPoll;
};

// Exponential backoff sequence: 30s -> 2m -> 10m (capped at 10m).
inline int64_t SyncBackoffDelayMs(int consecutive_failures) {
  if (consecutive_failures <= 0) return 0;
  if (consecutive_failures == 1) return kSyncBackoffStep1Ms;
  if (consecutive_failures == 2) return kSyncBackoffStep2Ms;
  return kSyncBackoffMaxMs;
}

class SyncScheduler {
 public:
  bool is_signed_in() const { return signed_in_; }
  bool is_paused_reauth() const { return paused_reauth_; }
  bool is_online() const { return online_; }
  bool is_foreground() const { return foreground_; }
  bool is_suspended() const { return suspended_; }
  bool is_in_flight() const { return in_flight_; }
  uint64_t in_flight_epoch() const { return in_flight_epoch_; }
  int64_t last_success_ms() const { return last_success_ms_; }
  int consecutive_failures() const { return consecutive_failures_; }
  std::optional<int64_t> backoff_until_ms() const { return backoff_until_ms_; }

  bool HasDirty() const {
    return dirty_kind_.has_value() || in_flight_dirty_.has_value() ||
           dirty_while_in_flight_.has_value();
  }

  // Activates (or re-activates after reauth) a signed-in session. Any stale
  // in-flight callback from a prior session is invalidated via epoch bump.
  // When `schedule_startup_pull` is true, schedules a full pull+upload at +2s
  // which reconciles any local changes accumulated prior to activation.
  void OnSessionActivated(int64_t now_ms, bool schedule_startup_pull = true) {
    signed_in_ = true;
    paused_reauth_ = false;
    in_flight_ = false;
    in_flight_epoch_ = 0;
    ++next_epoch_;
    last_success_ms_ = 0;
    last_poll_anchor_ms_ = now_ms;
    RestoreAllInFlightDirty();
    immediate_reason_.reset();
    immediate_due_ms_.reset();
    consecutive_failures_ = 0;
    offline_retry_failures_ = 0;
    backoff_until_ms_.reset();
    if (schedule_startup_pull) {
      immediate_reason_ = SyncTriggerReason::kStartupPull;
      immediate_due_ms_ = ClampAdd(now_ms, kSyncStartupPullDelayMs);
    }
  }

  void SignOut() {
    signed_in_ = false;
    paused_reauth_ = false;
    in_flight_ = false;
    in_flight_epoch_ = 0;
    ++next_epoch_;
    last_success_ms_ = 0;
    last_poll_anchor_ms_ = 0;
    dirty_kind_.reset();
    dirty_due_ms_.reset();
    in_flight_dirty_.reset();
    in_flight_dirty_due_ms_.reset();
    dirty_while_in_flight_.reset();
    dirty_while_in_flight_due_ms_.reset();
    immediate_reason_.reset();
    immediate_due_ms_.reset();
    consecutive_failures_ = 0;
    offline_retry_failures_ = 0;
    backoff_until_ms_.reset();
  }

  // Tightens an existing later deadline (never delays an earlier one).
  // Still records dirty changes while `paused_reauth_` so edits made before
  // re-login are flushed cleanly once re-authenticated.
  void MarkDirty(SyncDirtyKind kind, int64_t now_ms) {
    if (!signed_in_) return;
    const int64_t cand_due = ClampAdd(now_ms, DebounceFor(kind));
    if (in_flight_) {
      dirty_while_in_flight_ = MergeDirtyKind(dirty_while_in_flight_, kind);
      dirty_while_in_flight_due_ms_ =
          MinDue(dirty_while_in_flight_due_ms_, cand_due);
      return;
    }
    dirty_kind_ = MergeDirtyKind(dirty_kind_, kind);
    dirty_due_ms_ = MinDue(dirty_due_ms_, cand_due);
  }

  std::optional<SyncTriggerReason> OnForegroundChanged(bool foreground,
                                                       int64_t now_ms) {
    if (foreground == foreground_) return std::nullopt;
    foreground_ = foreground;
    if (!foreground) {
      background_since_ms_ = now_ms;
      return std::nullopt;
    }
    background_since_ms_.reset();
    if (last_poll_anchor_ms_ == 0 || now_ms < last_poll_anchor_ms_) {
      last_poll_anchor_ms_ = now_ms;
    }
    return MaybeScheduleStalePull(SyncTriggerReason::kForegroundResume,
                                  kSyncPullForegroundStaleMs, now_ms);
  }

  std::optional<SyncTriggerReason> OnSystemSuspendChanged(bool suspended,
                                                          int64_t now_ms) {
    if (suspended == suspended_) return std::nullopt;
    suspended_ = suspended;
    if (suspended) {
      immediate_reason_.reset();
      immediate_due_ms_.reset();
      return std::nullopt;
    }
    return MaybeScheduleStalePull(SyncTriggerReason::kWakeResume,
                                  kSyncPullForegroundStaleMs, now_ms);
  }

  // Sole writer of `online_`. Going offline halts scheduling while preserving
  // dirty state; reconnecting schedules an immediate pull when stale (>30s).
  std::optional<SyncTriggerReason> OnOnlineChanged(bool online,
                                                   int64_t now_ms) {
    if (online == online_) return std::nullopt;
    online_ = online;
    if (!online) {
      immediate_reason_.reset();
      immediate_due_ms_.reset();
      return std::nullopt;
    }
    offline_retry_failures_ = 0;
    return MaybeScheduleStalePull(SyncTriggerReason::kNetworkReconnect,
                                  kSyncPullForegroundStaleMs, now_ms);
  }

  std::optional<SyncTriggerReason> OnOtherDevicesOpened(int64_t now_ms) {
    return MaybeScheduleStalePull(SyncTriggerReason::kOtherDevicesOpened,
                                  kSyncPullOtherDevicesStaleMs, now_ms);
  }

  // Returns true when exiting/closing the window should run a bounded 2-3s
  // (`kSyncShutdownFlushTimeoutMs`) flush for unsynced local changes.
  bool ShouldFlushOnShutdown() const { return CanSchedule() && HasDirty(); }

  // Begins an in-flight sync and returns a non-zero epoch token that callers
  // pass to `OnSyncSuccess` / `OnSyncFailure`. Returns 0 if not schedulable or
  // already in-flight (re-entry safe).
  uint64_t OnSyncStarted() {
    if (!signed_in_ || paused_reauth_ || in_flight_) return 0;
    if (dirty_kind_.has_value()) {
      in_flight_dirty_ = MergeDirtyKind(in_flight_dirty_, *dirty_kind_);
      if (dirty_due_ms_.has_value()) {
        in_flight_dirty_due_ms_ =
            MinDue(in_flight_dirty_due_ms_, *dirty_due_ms_);
      }
    }
    if (dirty_while_in_flight_.has_value()) {
      in_flight_dirty_ =
          MergeDirtyKind(in_flight_dirty_, *dirty_while_in_flight_);
      if (dirty_while_in_flight_due_ms_.has_value()) {
        in_flight_dirty_due_ms_ =
            MinDue(in_flight_dirty_due_ms_, *dirty_while_in_flight_due_ms_);
      }
    }
    in_flight_ = true;
    in_flight_epoch_ = next_epoch_++;
    dirty_kind_.reset();
    dirty_due_ms_.reset();
    dirty_while_in_flight_.reset();
    dirty_while_in_flight_due_ms_.reset();
    immediate_reason_.reset();
    immediate_due_ms_.reset();
    return in_flight_epoch_;
  }

  // Returns false and ignores late/mismatched callbacks whose `epoch` does not
  // match the active in-flight sync.
  bool OnSyncSuccess(uint64_t epoch, int64_t now_ms) {
    if (!signed_in_ || paused_reauth_ || !in_flight_ || epoch == 0 ||
        epoch != in_flight_epoch_) {
      return false;
    }
    consecutive_failures_ = 0;
    offline_retry_failures_ = 0;
    backoff_until_ms_.reset();
    last_success_ms_ = now_ms;
    last_poll_anchor_ms_ = now_ms;
    in_flight_ = false;
    in_flight_epoch_ = 0;
    in_flight_dirty_.reset();
    in_flight_dirty_due_ms_.reset();
    PromoteInFlightDirty();
    return true;
  }

  // Records a sync failure for `epoch` (ignoring late/mismatched epochs).
  // `online_` is NEVER mutated here (exclusively owned by `OnOnlineChanged`).
  // When `offline == true`, `consecutive_failures_` is not incremented; if the
  // OS still reports `online_ == true` (e.g. captive portal / DNS / proxy),
  // schedules a silent uncounted 30s retry so sync cannot stall permanently.
  bool OnSyncFailure(uint64_t epoch,
                     int64_t now_ms,
                     bool auth_expired = false,
                     bool offline = false) {
    if (!signed_in_ || paused_reauth_ || !in_flight_ || epoch == 0 ||
        epoch != in_flight_epoch_) {
      return false;
    }
    if (auth_expired) {
      OnAuthExpired();
      return true;
    }
    in_flight_ = false;
    in_flight_epoch_ = 0;
    immediate_reason_.reset();
    immediate_due_ms_.reset();
    RestoreAllInFlightDirty();
    if (offline || !online_) {
      if (online_) {
        ++offline_retry_failures_;
        backoff_until_ms_ =
            ClampAdd(now_ms, SyncBackoffDelayMs(offline_retry_failures_));
      }
      return true;
    }
    offline_retry_failures_ = 0;
    ++consecutive_failures_;
    backoff_until_ms_ =
        ClampAdd(now_ms, SyncBackoffDelayMs(consecutive_failures_));
    return true;
  }

  // Cancels an in-flight sync (e.g. scope disabled before the worker ran)
  // without mutating failure counters or backoff; restores in-flight dirty
  // flags so remaining enabled scopes still flush.
  bool CancelInFlightSync(uint64_t epoch) {
    if (!in_flight_ || epoch == 0 || epoch != in_flight_epoch_) return false;
    in_flight_ = false;
    in_flight_epoch_ = 0;
    RestoreAllInFlightDirty();
    return true;
  }

  // Schedules a prompt retry (clearing any backoff) once a transient local
  // deferral (such as an async install-config bucket bind write) has drained.
  // No-op when not schedulable or already in-flight.
  void ScheduleImmediateRetry(int64_t now_ms, int64_t delay_ms = 0) {
    if (!CanSchedule() || in_flight_) return;
    consecutive_failures_ = 0;
    offline_retry_failures_ = 0;
    backoff_until_ms_.reset();
    int64_t clamped_delay = delay_ms > 0 ? delay_ms : 0;
    if (clamped_delay > kSyncStartupPullDelayMs) {
      clamped_delay = kSyncStartupPullDelayMs;
    }
    const int64_t due = ClampAdd(now_ms, clamped_delay);
    if (!immediate_due_ms_.has_value() || due < *immediate_due_ms_) {
      immediate_reason_ = SyncTriggerReason::kInstallReady;
      immediate_due_ms_ = due;
    }
  }

  // Enters `paused_reauth` and preserves pending dirty changes so edits made
  // before or during reauth are not lost once re-authenticated.
  void OnAuthExpired() {
    if (!signed_in_) return;
    paused_reauth_ = true;
    in_flight_ = false;
    in_flight_epoch_ = 0;
    immediate_reason_.reset();
    immediate_due_ms_.reset();
    backoff_until_ms_.reset();
    RestoreAllInFlightDirty();
  }

  std::optional<SyncDueEntry> NextDueEntry(int64_t now_ms) {
    if (!CanSchedule() || in_flight_) return std::nullopt;
    NormalizeClockRollback(now_ms);
    if (backoff_until_ms_.has_value()) {
      const int64_t b = *backoff_until_ms_;
      if (immediate_reason_.has_value() && immediate_due_ms_.has_value()) {
        const int64_t t = *immediate_due_ms_;
        return SyncDueEntry{t > b ? t : b, *immediate_reason_};
      }
      return SyncDueEntry{b, SyncTriggerReason::kBackoffRetry};
    }

    std::optional<SyncDueEntry> best;
    auto consider = [&](int64_t due, SyncTriggerReason reason) {
      if (!best.has_value() || due < best->due_ms) {
        best = SyncDueEntry{due, reason};
      }
    };

    if (immediate_reason_.has_value() && immediate_due_ms_.has_value()) {
      consider(*immediate_due_ms_, *immediate_reason_);
    }
    if (dirty_kind_.has_value() && dirty_due_ms_.has_value()) {
      const SyncTriggerReason r =
          (*dirty_kind_ == SyncDirtyKind::kStructural)
              ? SyncTriggerReason::kStructuralDebounce
              : SyncTriggerReason::kBrowseDebounce;
      consider(*dirty_due_ms_, r);
    }

    const int64_t anchor =
        last_success_ms_ > last_poll_anchor_ms_ ? last_success_ms_
                                                : last_poll_anchor_ms_;
    const bool idle_background =
        !foreground_ && background_since_ms_.has_value() &&
        now_ms >= *background_since_ms_ &&
        (now_ms - *background_since_ms_ >= kSyncIdleThresholdMs);
    if (idle_background) {
      consider(ClampAdd(anchor, kSyncBackgroundPollMs),
               SyncTriggerReason::kBackgroundPoll);
    } else {
      consider(ClampAdd(anchor, kSyncForegroundPollMs),
               SyncTriggerReason::kForegroundPoll);
    }
    return best;
  }

  std::optional<int64_t> NextDueMs(int64_t now_ms) {
    const auto entry = NextDueEntry(now_ms);
    return entry.has_value() ? std::optional<int64_t>(entry->due_ms)
                             : std::nullopt;
  }

  std::optional<SyncTriggerReason> PollDue(int64_t now_ms) {
    const auto entry = NextDueEntry(now_ms);
    if (entry.has_value() && now_ms >= entry->due_ms) return entry->reason;
    return std::nullopt;
  }

 private:
  static int64_t ClampAdd(int64_t a, int64_t delta) {
    constexpr int64_t kMaxI64 = (std::numeric_limits<int64_t>::max)();
    if (delta > 0 && a > kMaxI64 - delta) return kMaxI64;
    return a + delta;
  }

  static int64_t DebounceFor(SyncDirtyKind kind) {
    return kind == SyncDirtyKind::kStructural ? kSyncDebounceStructuralMs
                                              : kSyncDebounceBrowseMs;
  }

  static SyncDirtyKind MergeDirtyKind(std::optional<SyncDirtyKind> existing,
                                      SyncDirtyKind incoming) {
    if ((existing.has_value() && *existing == SyncDirtyKind::kStructural) ||
        incoming == SyncDirtyKind::kStructural) {
      return SyncDirtyKind::kStructural;
    }
    return SyncDirtyKind::kBrowse;
  }

  static int64_t MinDue(std::optional<int64_t> existing, int64_t cand) {
    return (existing.has_value() && *existing < cand) ? *existing : cand;
  }

  bool CanSchedule() const {
    return signed_in_ && !paused_reauth_ && online_ && !suspended_;
  }

  // Statefully rewrites stored anchors and deadlines if the wall clock jumped
  // backward, so subsequent ticks advance toward a fixed clamped deadline
  // instead of sliding forward forever.
  void NormalizeClockRollback(int64_t now_ms) {
    if (last_success_ms_ > now_ms) last_success_ms_ = now_ms;
    if (last_poll_anchor_ms_ > now_ms) last_poll_anchor_ms_ = now_ms;
    if (background_since_ms_.has_value() && *background_since_ms_ > now_ms) {
      background_since_ms_ = now_ms;
    }
    if (backoff_until_ms_.has_value()) {
      const int64_t max_b = ClampAdd(now_ms, kSyncBackoffMaxMs);
      if (*backoff_until_ms_ > max_b) backoff_until_ms_ = max_b;
    }
    if (dirty_kind_.has_value() && dirty_due_ms_.has_value()) {
      const int64_t max_d = ClampAdd(now_ms, DebounceFor(*dirty_kind_));
      if (*dirty_due_ms_ > max_d) dirty_due_ms_ = max_d;
    }
    if (immediate_due_ms_.has_value()) {
      const int64_t max_imm = ClampAdd(now_ms, kSyncStartupPullDelayMs);
      if (*immediate_due_ms_ > max_imm) immediate_due_ms_ = max_imm;
    }
  }

  bool InBackoffCooldown(int64_t now_ms) {
    NormalizeClockRollback(now_ms);
    return backoff_until_ms_.has_value() && now_ms < *backoff_until_ms_;
  }

  std::optional<SyncTriggerReason> MaybeScheduleStalePull(
      SyncTriggerReason reason,
      int64_t stale_threshold_ms,
      int64_t now_ms) {
    // Capture clock-rollback condition BEFORE InBackoffCooldown normalizes
    // `last_success_ms_` down to `now_ms`.
    const bool rolled_back = last_success_ms_ > 0 && now_ms < last_success_ms_;
    if (!CanSchedule() || in_flight_ || InBackoffCooldown(now_ms)) {
      return std::nullopt;
    }
    if (last_success_ms_ == 0 || rolled_back ||
        now_ms - last_success_ms_ > stale_threshold_ms) {
      immediate_reason_ = reason;
      immediate_due_ms_ = now_ms;
      return reason;
    }
    return std::nullopt;
  }

  void PromoteInFlightDirty() {
    if (dirty_while_in_flight_.has_value()) {
      dirty_kind_ = MergeDirtyKind(dirty_kind_, *dirty_while_in_flight_);
      if (dirty_while_in_flight_due_ms_.has_value()) {
        dirty_due_ms_ = MinDue(dirty_due_ms_, *dirty_while_in_flight_due_ms_);
      }
      dirty_while_in_flight_.reset();
      dirty_while_in_flight_due_ms_.reset();
    }
  }

  void RestoreAllInFlightDirty() {
    if (in_flight_dirty_.has_value()) {
      dirty_kind_ = MergeDirtyKind(dirty_kind_, *in_flight_dirty_);
      if (in_flight_dirty_due_ms_.has_value()) {
        dirty_due_ms_ = MinDue(dirty_due_ms_, *in_flight_dirty_due_ms_);
      }
      in_flight_dirty_.reset();
      in_flight_dirty_due_ms_.reset();
    }
    PromoteInFlightDirty();
  }

  bool signed_in_ = false;
  bool paused_reauth_ = false;
  bool online_ = true;
  bool foreground_ = true;
  bool suspended_ = false;
  bool in_flight_ = false;
  uint64_t in_flight_epoch_ = 0;
  uint64_t next_epoch_ = 1;
  int64_t last_success_ms_ = 0;
  int64_t last_poll_anchor_ms_ = 0;
  std::optional<int64_t> background_since_ms_;
  std::optional<SyncDirtyKind> dirty_kind_;
  std::optional<int64_t> dirty_due_ms_;
  std::optional<SyncDirtyKind> in_flight_dirty_;
  std::optional<int64_t> in_flight_dirty_due_ms_;
  std::optional<SyncDirtyKind> dirty_while_in_flight_;
  std::optional<int64_t> dirty_while_in_flight_due_ms_;
  std::optional<SyncTriggerReason> immediate_reason_;
  std::optional<int64_t> immediate_due_ms_;
  int consecutive_failures_ = 0;
  int offline_retry_failures_ = 0;
  std::optional<int64_t> backoff_until_ms_;
};

// Resolves the RPC error string returned to JS callers of sync pref writes
// (`SetFeatureEnabled` / `SetScope`). Preserves "profile_deleted" across
// coordinator shutdown or WeakPtr invalidation instead of masking it behind
// generic "sync_unavailable".
inline std::string ResolvePrefWriteRpcError(bool ok,
                                            std::string_view error,
                                            bool coordinator_alive,
                                            bool shutting_down,
                                            bool permanently_deleted) {
  if (permanently_deleted || (!ok && error == "profile_deleted")) {
    return "profile_deleted";
  }
  if (!coordinator_alive || shutting_down) {
    return "sync_unavailable";
  }
  if (!ok) {
    return error.empty() ? std::string("sync_persist_failed")
                         : std::string(error);
  }
  return {};
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SYNC_SCHEDULER_H_
