#ifndef CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_WIN_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_WIN_POLICY_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <type_traits>
#include <utility>

namespace zan {

// Single source of truth for ADR-012/ADR-017 Windows remote GPU lifecycle,
// adapter LUID verification, IV_DEVICE_LOST recovery, and automatic
// circuit-breaker fail-open to native Chromium chrome.
// Pure C++20 header with zero Chromium dependencies.

enum class WinRemoteFallbackReason {
  kNone = 0,
  kDisabledBySwitch,
  kGpuCompositingUnavailable,
  kMissingDlls,
  kInvalidAdapterLuid,
  kDeviceLostBudgetExceeded,
  kPermanentHostFailure,
};

inline constexpr const char* WinRemoteFallbackReasonName(
    WinRemoteFallbackReason reason) {
  switch (reason) {
    case WinRemoteFallbackReason::kNone:
      return "none";
    case WinRemoteFallbackReason::kDisabledBySwitch:
      return "disabled_by_switch";
    case WinRemoteFallbackReason::kGpuCompositingUnavailable:
      return "gpu_compositing_unavailable";
    case WinRemoteFallbackReason::kMissingDlls:
      return "missing_dlls";
    case WinRemoteFallbackReason::kInvalidAdapterLuid:
      return "invalid_adapter_luid";
    case WinRemoteFallbackReason::kDeviceLostBudgetExceeded:
      return "device_lost_budget_exceeded";
    case WinRemoteFallbackReason::kPermanentHostFailure:
      return "permanent_host_failure";
  }
  return "unknown";
}

struct WinRemoteEnvConfig {
  bool shell_enabled = true;
  bool gpu_compositing_available = false;
  bool dlls_available = true;
};

inline constexpr WinRemoteFallbackReason EvaluateWinRemoteGate(
    const WinRemoteEnvConfig& env) {
  if (!env.shell_enabled)
    return WinRemoteFallbackReason::kDisabledBySwitch;
  if (!env.gpu_compositing_available)
    return WinRemoteFallbackReason::kGpuCompositingUnavailable;
  if (!env.dlls_available)
    return WinRemoteFallbackReason::kMissingDlls;
  return WinRemoteFallbackReason::kNone;
}

inline constexpr bool ShouldLogWinRemoteStartupDisabled(
    const WinRemoteEnvConfig& env) {
  return env.shell_enabled;
}

// Whether GpuDataManagerObserver::OnGpuInfoUpdate() must immediately trip
// permanent fallback instead of waiting for the next Tick().
inline constexpr bool ShouldTripWinRemoteOnGpuInfoUpdate(
    bool gpu_compositing_disabled,
    bool uses_swiftshader) {
  return gpu_compositing_disabled || uses_swiftshader;
}

// Whether a runtime circuit-breaker trip should emit a rate-limited
// DumpWithoutCrashing() report to Sentry. Expected or explicitly requested
// fallback modes (e.g. --disable-gpu / --disable-gpu-compositing, or
// kDisabledBySwitch / kNone) are suppressed so intentional software fallback
// and GPU-fallback probes do not generate spurious minidumps.
inline constexpr bool ShouldReportWinRemoteFallbackDump(
    WinRemoteFallbackReason reason,
    bool gpu_disabled_by_switch) {
  switch (reason) {
    case WinRemoteFallbackReason::kNone:
    case WinRemoteFallbackReason::kDisabledBySwitch:
      return false;
    case WinRemoteFallbackReason::kGpuCompositingUnavailable:
      return !gpu_disabled_by_switch;
    case WinRemoteFallbackReason::kMissingDlls:
    case WinRemoteFallbackReason::kInvalidAdapterLuid:
    case WinRemoteFallbackReason::kDeviceLostBudgetExceeded:
    case WinRemoteFallbackReason::kPermanentHostFailure:
      return true;
  }
  return false;
}

// Process-wide one-shot gate for fallback crash-dump reporting.
inline bool TryAcquireWinRemoteFallbackReportSlot(
    std::atomic<bool>& reported) {
  return !reported.exchange(true, std::memory_order_acq_rel);
}

// By-value zero-PII diagnostic snapshot captured on the UI thread before
// ResetGpu() and handed off to a background ThreadPool task so Crashpad /
// DumpWithoutCrashing() can never block native fallback recovery.
struct WinRemoteFallbackReportSnapshot {
  WinRemoteFallbackReason reason = WinRemoteFallbackReason::kNone;
  uint32_t surface_count = 0;
  uint32_t consecutive_failures = 0;
  uint32_t gpu_restarts = 0;

  constexpr bool operator==(const WinRemoteFallbackReportSnapshot&) const =
      default;
};

// Evaluates reporting gates, acquires the process-wide one-shot slot, and
// forwards a by-value snapshot to an asynchronous poster (`post_report`).
// Returns true iff a report task was queued.
template <class PostReportFn>
inline bool DispatchWinRemoteFallbackReport(
    const WinRemoteFallbackReportSnapshot& snapshot,
    bool gpu_disabled_by_switch,
    std::atomic<bool>& reported,
    PostReportFn&& post_report) {
  if (!ShouldReportWinRemoteFallbackDump(snapshot.reason,
                                         gpu_disabled_by_switch)) {
    return false;
  }
  if (!TryAcquireWinRemoteFallbackReportSlot(reported)) {
    return false;
  }
  std::forward<PostReportFn>(post_report)(snapshot);
  return true;
}

struct WinAdapterLuid {
  uint32_t low = 0;
  int32_t high = 0;

  constexpr bool IsValid() const { return low != 0u || high != 0; }
  constexpr bool operator==(const WinAdapterLuid&) const = default;
};

enum class WinRemoteAction {
  kUseRemote = 0,
  kRebuildRemote,
  kDisableRemote,
  kIgnore,
};

struct WinRemoteDecision {
  WinRemoteAction action = WinRemoteAction::kDisableRemote;
  uint64_t epoch = 0;
  WinRemoteFallbackReason reason = WinRemoteFallbackReason::kNone;

  constexpr bool operator==(const WinRemoteDecision&) const = default;
};

// Per-surface exponential backoff and circuit-breaker state for
// `device_preserved=true` GPU encode failures (e.g. deterministic IV_INVALID on
// one surface while the D3D11 device stays healthy). Prevents 0ms spin-loops
// even while sibling surfaces animate, and trips fallback after repeated
// consecutive failures without a successful present.
struct WinRemoteEncodeRetryState {
  static constexpr uint32_t kMaxConsecutiveFailures = 8;
  static constexpr int kInitialDelayMs = 16;
  static constexpr int kMaxDelayMs = 200;

  uint32_t consecutive_failures = 0;
  int64_t retry_after_ms = 0;

  // Records a preserved-device encode failure at `now_ms`. Returns a positive
  // backoff delay (ms) before this surface may retry, or 0 once
  // `kMaxConsecutiveFailures` is reached (caller must trip fallback).
  int RecordFailure(int64_t now_ms) {
    if (consecutive_failures < kMaxConsecutiveFailures)
      ++consecutive_failures;
    if (consecutive_failures >= kMaxConsecutiveFailures) {
      retry_after_ms = 0;
      return 0;
    }
    int delay = kInitialDelayMs;
    for (uint32_t i = 1; i < consecutive_failures && delay < kMaxDelayMs; ++i)
      delay = delay * 2 > kMaxDelayMs ? kMaxDelayMs : delay * 2;
    retry_after_ms = now_ms + delay;
    return delay;
  }

  void Reset() {
    consecutive_failures = 0;
    retry_after_ms = 0;
  }

  int DelayRemainingMs(int64_t now_ms) const {
    if (consecutive_failures == 0 || retry_after_ms <= now_ms)
      return 0;
    const int64_t rem = retry_after_ms - now_ms;
    return rem > kMaxDelayMs ? kMaxDelayMs : static_cast<int>(rem);
  }
};

struct WinRemotePolicyConfig {
  // Number of IV_DEVICE_LOST events within `loss_window_ms` that trips the
  // circuit breaker and fails open to native Chromium chrome.
  // With default 3: losses 1 and 2 recover at epoch + 1; loss 3 trips fallback.
  uint32_t max_losses_before_fallback = 3;
  // Sliding window duration (ms) for counting recent IV_DEVICE_LOST events.
  // Values <= 0 mean "never expire" (lifetime counting).
  int64_t loss_window_ms = 60'000;
  // Consecutive successful presentations required to reset the loss budget.
  uint32_t stable_presents_to_reset = 30;
  // Starting epoch (clamped to >= 1).
  uint64_t initial_epoch = 1;
  // Minimum elapsed time (ms) since the latest recorded IV_DEVICE_LOST before
  // stable presentations may reset the loss budget. Values <= 0 disable the
  // duration requirement (reset by frame count alone).
  int64_t stable_duration_ms_to_reset = 30'000;
};

class WinRemoteWinPolicy {
 public:
  explicit WinRemoteWinPolicy(WinRemotePolicyConfig config = {})
      : config_(config),
        epoch_(config.initial_epoch ? config.initial_epoch : 1u) {}

  // Sole activation entry: remote mode cannot become active without passing
  // the feature/env gate and a valid adapter LUID here.
  WinRemoteDecision EvaluateStart(const WinRemoteEnvConfig& env,
                                  WinAdapterLuid adapter_luid) {
    if (fallen_back_) {
      return {WinRemoteAction::kDisableRemote, epoch_, fallback_reason_};
    }
    const WinRemoteFallbackReason gate = EvaluateWinRemoteGate(env);
    if (gate != WinRemoteFallbackReason::kNone) {
      if (active_)
        AdvanceEpochForExitLocked();
      TripFallbackLocked(gate);
      return {WinRemoteAction::kDisableRemote, epoch_, fallback_reason_};
    }
    if (!adapter_luid.IsValid()) {
      if (active_)
        AdvanceEpochForExitLocked();
      TripFallbackLocked(WinRemoteFallbackReason::kInvalidAdapterLuid);
      return {WinRemoteAction::kDisableRemote, epoch_, fallback_reason_};
    }
    if (active_ && bound_luid_.IsValid() && bound_luid_ != adapter_luid) {
      if (!AdvanceEpochForContinueLocked()) {
        return {WinRemoteAction::kDisableRemote, epoch_, fallback_reason_};
      }
      bound_luid_ = adapter_luid;
      consecutive_presents_ = 0;
      return {WinRemoteAction::kRebuildRemote, epoch_,
              WinRemoteFallbackReason::kNone};
    }
    bound_luid_ = adapter_luid;
    active_ = true;
    return {WinRemoteAction::kUseRemote, epoch_,
            WinRemoteFallbackReason::kNone};
  }

  // Verify the adapter LUID before submitting a frame or binding a device.
  // Ignored with zero state mutation until EvaluateStart() activates remote
  // mode. A LUID change triggers a clean device rebuild at `epoch + 1` so
  // frames are never submitted cross-adapter; an invalid LUID trips fallback.
  WinRemoteDecision OnAdapterLuid(WinAdapterLuid luid) {
    if (fallen_back_) {
      return {WinRemoteAction::kDisableRemote, epoch_, fallback_reason_};
    }
    if (!active_) {
      return {WinRemoteAction::kIgnore, epoch_, WinRemoteFallbackReason::kNone};
    }
    if (!luid.IsValid()) {
      AdvanceEpochForExitLocked();
      TripFallbackLocked(WinRemoteFallbackReason::kInvalidAdapterLuid);
      return {WinRemoteAction::kDisableRemote, epoch_, fallback_reason_};
    }
    if (bound_luid_ == luid) {
      return {WinRemoteAction::kUseRemote, epoch_,
              WinRemoteFallbackReason::kNone};
    }
    if (!AdvanceEpochForContinueLocked()) {
      return {WinRemoteAction::kDisableRemote, epoch_, fallback_reason_};
    }
    bound_luid_ = luid;
    consecutive_presents_ = 0;
    return {WinRemoteAction::kRebuildRemote, epoch_,
            WinRemoteFallbackReason::kNone};
  }

  // Record an IV_DEVICE_LOST event at timestamp `now_ms`.
  // Ignored with zero state mutation until EvaluateStart() activates remote
  // mode. Advances `epoch` so any lease from the lost device is invalidated.
  // Recovers with `kRebuildRemote` while recent losses remain below threshold;
  // otherwise trips permanent fail-open to native Chromium chrome.
  WinRemoteDecision OnDeviceLost(int64_t now_ms) {
    if (fallen_back_) {
      return {WinRemoteAction::kDisableRemote, epoch_, fallback_reason_};
    }
    if (!active_) {
      return {WinRemoteAction::kIgnore, epoch_, WinRemoteFallbackReason::kNone};
    }
    consecutive_presents_ = 0;
    if (!AdvanceEpochForContinueLocked()) {
      return {WinRemoteAction::kDisableRemote, epoch_, fallback_reason_};
    }
    if (!has_max_loss_ts_ || now_ms > max_loss_ts_ms_) {
      max_loss_ts_ms_ = now_ms;
      has_max_loss_ts_ = true;
    }
    loss_timestamps_ms_.push_back(now_ms);
    PruneExpiredLosses();
    if (config_.max_losses_before_fallback == 0 ||
        loss_timestamps_ms_.size() >= config_.max_losses_before_fallback) {
      TripFallbackLocked(WinRemoteFallbackReason::kDeviceLostBudgetExceeded);
      return {WinRemoteAction::kDisableRemote, epoch_, fallback_reason_};
    }
    if (total_recoveries_ < UINT32_MAX)
      ++total_recoveries_;
    return {WinRemoteAction::kRebuildRemote, epoch_,
            WinRemoteFallbackReason::kNone};
  }

  // Record a verified successful presentation on the current epoch at `now_ms`.
  // Returns true on the transition that resets a non-empty loss budget.
  // Both `stable_presents_to_reset` and `stable_duration_ms_to_reset` (when
  // > 0) must be satisfied so periodic GPU crashes separated by brief bursts of
  // frames still accumulate toward `max_losses_before_fallback`.
  bool OnPresentSuccess(int64_t now_ms) {
    if (fallen_back_ || !active_)
      return false;
    pre_reset_consecutive_failures_ = 0;
    if (consecutive_presents_ < UINT32_MAX)
      ++consecutive_presents_;
    if (config_.stable_presents_to_reset > 0 &&
        consecutive_presents_ >= config_.stable_presents_to_reset &&
        !loss_timestamps_ms_.empty() &&
        HasStableDurationElapsed(now_ms)) {
      loss_timestamps_ms_.clear();
      has_max_loss_ts_ = false;
      max_loss_ts_ms_ = 0;
      return true;
    }
    return false;
  }

  // Without a clock, count frames but never infer elapsed time.
  bool OnPresentSuccess() { return OnPresentSuccess(max_loss_ts_ms_); }

  WinRemoteDecision TripPermanentFailure(WinRemoteFallbackReason reason) {
    if (fallen_back_) {
      return {WinRemoteAction::kDisableRemote, epoch_, fallback_reason_};
    }
    AdvanceEpochForExitLocked();
    const WinRemoteFallbackReason effective =
        reason == WinRemoteFallbackReason::kNone
            ? WinRemoteFallbackReason::kPermanentHostFailure
            : reason;
    TripFallbackLocked(effective);
    return {WinRemoteAction::kDisableRemote, epoch_, fallback_reason_};
  }

  void RecordTripReason(WinRemoteFallbackReason reason) {
    if (trip_reason_ == WinRemoteFallbackReason::kNone &&
        reason != WinRemoteFallbackReason::kNone) {
      trip_reason_ = reason;
    }
  }

  void NotePreResetConsecutiveFailures(uint32_t max_failures) {
    if (max_failures > pre_reset_consecutive_failures_) {
      pre_reset_consecutive_failures_ = max_failures;
    }
  }

  void ClearPreResetConsecutiveFailures() {
    pre_reset_consecutive_failures_ = 0;
  }

  uint32_t pre_reset_consecutive_failures() const {
    return pre_reset_consecutive_failures_;
  }

  uint64_t epoch() const { return epoch_; }
  WinAdapterLuid bound_luid() const { return bound_luid_; }
  bool is_active() const { return active_; }
  bool is_fallen_back() const { return fallen_back_; }
  WinRemoteFallbackReason fallback_reason() const { return fallback_reason_; }
  WinRemoteFallbackReason trip_reason() const {
    return trip_reason_ != WinRemoteFallbackReason::kNone ? trip_reason_
                                                          : fallback_reason_;
  }
  uint32_t recent_loss_count() const {
    return static_cast<uint32_t>(loss_timestamps_ms_.size());
  }
  uint32_t consecutive_presents() const { return consecutive_presents_; }
  uint32_t total_recoveries() const { return total_recoveries_; }

 private:
  // Advance epoch for a continuing remote session; never wrap UINT64_MAX to 0.
  bool AdvanceEpochForContinueLocked() {
    if (epoch_ == UINT64_MAX) {
      TripFallbackLocked(WinRemoteFallbackReason::kPermanentHostFailure);
      return false;
    }
    ++epoch_;
    return true;
  }

  // Advance epoch when exiting active mode into fallback; saturate at UINT64_MAX.
  void AdvanceEpochForExitLocked() {
    if (epoch_ < UINT64_MAX)
      ++epoch_;
  }

  bool HasStableDurationElapsed(int64_t now_ms) const {
    if (config_.stable_duration_ms_to_reset <= 0 || !has_max_loss_ts_) {
      return true;
    }
    if (now_ms < max_loss_ts_ms_) {
      return false;
    }
    const uint64_t elapsed = static_cast<uint64_t>(now_ms) -
                             static_cast<uint64_t>(max_loss_ts_ms_);
    return elapsed >=
           static_cast<uint64_t>(config_.stable_duration_ms_to_reset);
  }

  void PruneExpiredLosses() {
    // loss_window_ms <= 0 means lifetime counting (entries never expire).
    if (config_.loss_window_ms <= 0 || !has_max_loss_ts_) {
      return;
    }
    const uint64_t window = static_cast<uint64_t>(config_.loss_window_ms);
    const uint64_t max_u = static_cast<uint64_t>(max_loss_ts_ms_);
    std::erase_if(loss_timestamps_ms_, [&](int64_t ts) {
      return max_loss_ts_ms_ >= ts &&
             (max_u - static_cast<uint64_t>(ts)) >= window;
    });
  }

  void TripFallbackLocked(WinRemoteFallbackReason reason) {
    active_ = false;
    fallen_back_ = true;
    fallback_reason_ = reason;
    consecutive_presents_ = 0;
  }

  WinRemotePolicyConfig config_;
  uint64_t epoch_ = 1;
  WinAdapterLuid bound_luid_ = {};
  bool active_ = false;
  bool fallen_back_ = false;
  WinRemoteFallbackReason fallback_reason_ = WinRemoteFallbackReason::kNone;
  WinRemoteFallbackReason trip_reason_ = WinRemoteFallbackReason::kNone;
  bool has_max_loss_ts_ = false;
  int64_t max_loss_ts_ms_ = 0;
  std::deque<int64_t> loss_timestamps_ms_;
  uint32_t consecutive_presents_ = 0;
  uint32_t total_recoveries_ = 0;
  uint32_t pre_reset_consecutive_failures_ = 0;
};

// Whether a remote UI surface is ready for `iv_remote_tick` to encode a new
// frame (parity with macOS `RemoteHost::SurfaceReadyToTick`): able to produce
// a frame, bound at current layout/scale, no frame in flight or queued in
// `RemoteFlow`, and not waiting on a presentation receipt.
inline constexpr bool IsRemoteSurfaceReadyToTick(bool show,
                                                 bool needs_bind,
                                                 bool flow_busy,
                                                 bool flow_has_pending,
                                                 bool watch_waiting) {
  return show && !needs_bind && !flow_busy && !flow_has_pending &&
         !watch_waiting;
}

template <typename SurfaceT>
inline bool IsWinRemoteSurfaceReadyToTick(const SurfaceT& s, bool show) {
  bool has_pending = false;
  if constexpr (requires { s.flow.has_pending(); }) {
    has_pending = s.flow.has_pending();
  }
  bool watch_waiting = false;
  if constexpr (requires { s.watch->waiting(); }) {
    watch_waiting = static_cast<bool>(s.watch) && s.watch->waiting();
  }
  return IsRemoteSurfaceReadyToTick(show, s.NeedsBind(), s.flow.busy(),
                                    has_pending, watch_waiting);
}

// Whether unpausing a Windows remote surface at the end of `Resolve()` must
// suppress an immediate 0 ms wake (`pacing_settling_ = true`) so any backlog
// accumulated while a frame was in flight paces onto VSync instead of
// spinning back-to-back draws. Cold/idle first wakes stay 0 ms because the
// surface is not paused.
inline constexpr bool ShouldSuppressImmediateWinRemoteUnpauseWake(
    bool settling,
    bool deferred_wake,
    bool presented_frame) {
  return settling || deferred_wake || presented_frame;
}

// Guards `ZanRemoteWinApi::set_paused` via `struct_size` so newer hosts paired
// with older `zan_remote.dll` builds (and test mocks without `set_paused`)
// degrade cleanly without ABI mismatch.
template <typename ApiPtr>
inline bool SyncWinRemoteSurfacePause(const ApiPtr& api, int id, bool paused) {
  if constexpr (requires {
                  api->struct_size;
                  api->set_paused;
                }) {
    using ApiT = std::remove_cvref_t<decltype(*api)>;
    if (id > 0 && api &&
        api->struct_size >=
            offsetof(ApiT, set_paused) + sizeof(api->set_paused) &&
        api->set_paused != nullptr) {
      api->set_paused(id, paused ? 1 : 0);
      return true;
    }
  } else {
    (void)api;
    (void)id;
    (void)paused;
  }
  return false;
}

// Whether `RemoteHostWin::Sync` must update the child
// `ZanRemoteInputViewWin`'s bounds to match its `NativeViewHost` local bounds.
// Prevents input views attached before initial widget layout from remaining
// stuck at 0x0 and dropping all mouse hit-tests after layout completes.
template <typename RectT>
inline constexpr bool ShouldSyncWinRemoteInputViewBounds(
    const RectT& current,
    const RectT& host_local) {
  return current != host_local;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_WIN_POLICY_H_
