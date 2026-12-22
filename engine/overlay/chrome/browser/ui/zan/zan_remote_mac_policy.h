#ifndef CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_MAC_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_MAC_POLICY_H_

#include <cstdint>

namespace zan {

// Pure C++20 startup gate and runtime circuit-breaker/backoff policy for the
// macOS remote GPU host (`zan_remote_gpu_mac.mm`). Zero Chromium dependencies.

enum class MacRemoteRejectReason {
  kNone = 0,
  kHardwareAccelerationDisabled,
  kSoftwareRenderer,
  kCreateBufferBudgetExceeded,
  kDrawRejectedBudgetExceeded,
  kChannelConnectBudgetExceeded,
  kChannelLostBudgetExceeded,
};

inline constexpr const char* MacRemoteRejectReasonName(
    MacRemoteRejectReason reason) {
  switch (reason) {
    case MacRemoteRejectReason::kNone:
      return "none";
    case MacRemoteRejectReason::kHardwareAccelerationDisabled:
      return "hardware_acceleration_disabled";
    case MacRemoteRejectReason::kSoftwareRenderer:
      return "software_renderer";
    case MacRemoteRejectReason::kCreateBufferBudgetExceeded:
      return "create_buffer_budget_exceeded";
    case MacRemoteRejectReason::kDrawRejectedBudgetExceeded:
      return "draw_rejected_budget_exceeded";
    case MacRemoteRejectReason::kChannelConnectBudgetExceeded:
      return "channel_connect_budget_exceeded";
    case MacRemoteRejectReason::kChannelLostBudgetExceeded:
      return "channel_lost_budget_exceeded";
  }
  return "unknown";
}

struct MacRemoteStartDecision {
  bool allowed = false;
  MacRemoteRejectReason reason = MacRemoteRejectReason::kNone;

  constexpr bool operator==(const MacRemoteStartDecision&) const = default;
};

// macOS Remote GPU requires real hardware acceleration (Metal/IOSurface) and
// must never start when hardware acceleration is disabled or SwiftShader is
// active; falling back to the native Chromium toolbar avoids 0-frame spin loops.
inline constexpr MacRemoteStartDecision EvaluateMacRemoteStart(
    bool hw_accel_enabled,
    bool uses_swiftshader) {
  if (!hw_accel_enabled) {
    return {false, MacRemoteRejectReason::kHardwareAccelerationDisabled};
  }
  if (uses_swiftshader) {
    return {false, MacRemoteRejectReason::kSoftwareRenderer};
  }
  return {true, MacRemoteRejectReason::kNone};
}

struct MacRemoteGpuHealthConfig {
  // Consecutive failures without a presented frame before permanently tripping
  // the circuit breaker. With default 5: failures 1..4 retry with exponential
  // backoff (100, 200, 400, 800 ms); failure 5 trips permanently.
  uint32_t max_consecutive_failures = 5;
  int initial_backoff_ms = 100;
  int max_backoff_ms = 1600;
};

struct MacRemoteFailureDecision {
  bool should_retry = false;
  int backoff_ms = 0;
  bool tripped = false;
  MacRemoteRejectReason reason = MacRemoteRejectReason::kNone;

  constexpr bool operator==(const MacRemoteFailureDecision&) const = default;
};

class MacRemoteGpuHealthPolicy {
 public:
  explicit MacRemoteGpuHealthPolicy(MacRemoteGpuHealthConfig config = {})
      : config_(config) {}

  MacRemoteFailureDecision OnCreateBufferFailed(bool hw_accel_enabled,
                                                bool uses_swiftshader) {
    return RecordFailure(hw_accel_enabled, uses_swiftshader,
                         MacRemoteRejectReason::kCreateBufferBudgetExceeded);
  }

  MacRemoteFailureDecision OnDrawRejected(bool hw_accel_enabled,
                                          bool uses_swiftshader) {
    return RecordFailure(hw_accel_enabled, uses_swiftshader,
                         MacRemoteRejectReason::kDrawRejectedBudgetExceeded);
  }

  MacRemoteFailureDecision OnChannelConnectFailed(bool hw_accel_enabled,
                                                  bool uses_swiftshader) {
    return RecordFailure(hw_accel_enabled, uses_swiftshader,
                         MacRemoteRejectReason::kChannelConnectBudgetExceeded);
  }

  MacRemoteFailureDecision OnChannelLost(bool hw_accel_enabled,
                                         bool uses_swiftshader) {
    return RecordFailure(hw_accel_enabled, uses_swiftshader,
                         MacRemoteRejectReason::kChannelLostBudgetExceeded);
  }

  // Only called when a frame is genuinely queued for presentation. Does not
  // un-trip a permanently tripped circuit breaker.
  void OnFramePresented() {
    if (tripped_)
      return;
    consecutive_failures_ = 0;
  }

  bool is_tripped() const { return tripped_; }
  uint32_t consecutive_failures() const { return consecutive_failures_; }
  MacRemoteRejectReason trip_reason() const { return trip_reason_; }

 private:
  MacRemoteFailureDecision RecordFailure(bool hw_accel_enabled,
                                         bool uses_swiftshader,
                                         MacRemoteRejectReason budget_reason) {
    if (tripped_) {
      return {false, 0, true, trip_reason_};
    }
    const MacRemoteStartDecision start =
        EvaluateMacRemoteStart(hw_accel_enabled, uses_swiftshader);
    if (!start.allowed) {
      tripped_ = true;
      trip_reason_ = start.reason;
      return {false, 0, true, trip_reason_};
    }
    if (consecutive_failures_ < UINT32_MAX)
      ++consecutive_failures_;
    if (config_.max_consecutive_failures == 0 ||
        consecutive_failures_ >= config_.max_consecutive_failures) {
      tripped_ = true;
      trip_reason_ = budget_reason;
      return {false, 0, true, trip_reason_};
    }
    int backoff =
        config_.initial_backoff_ms > 0 ? config_.initial_backoff_ms : 100;
    const int cap =
        config_.max_backoff_ms >= backoff ? config_.max_backoff_ms : backoff;
    const uint32_t shift =
        consecutive_failures_ > 1 ? (consecutive_failures_ - 1) : 0;
    for (uint32_t i = 0; i < shift && backoff < cap; ++i) {
      backoff = (backoff <= cap / 2) ? (backoff * 2) : cap;
    }
    return {true, backoff, false, MacRemoteRejectReason::kNone};
  }

  MacRemoteGpuHealthConfig config_;
  uint32_t consecutive_failures_ = 0;
  bool tripped_ = false;
  MacRemoteRejectReason trip_reason_ = MacRemoteRejectReason::kNone;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_MAC_POLICY_H_
