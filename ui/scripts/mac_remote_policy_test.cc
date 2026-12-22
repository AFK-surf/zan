#include <cassert>

#include "chrome/browser/ui/zan/zan_remote_mac_policy.h"

int main() {
  using Policy = zan::MacRemoteGpuHealthPolicy;
  using Reason = zan::MacRemoteRejectReason;
  using zan::EvaluateMacRemoteStart;
  static_assert(EvaluateMacRemoteStart(true, false).allowed);
  static_assert(EvaluateMacRemoteStart(false, false).reason ==
                Reason::kHardwareAccelerationDisabled);
  static_assert(EvaluateMacRemoteStart(true, true).reason ==
                Reason::kSoftwareRenderer);

  const auto check = [](auto fail, Reason reason) {
    Policy policy;
    for (int i = 0; i < 4; ++i) {
      auto d = (policy.*fail)(true, false);
      assert(d.should_retry && !d.tripped && d.backoff_ms == (100 << i));
    }
    auto stop = (policy.*fail)(true, false);
    assert(stop.tripped && !stop.should_retry && stop.backoff_ms == 0);
    assert(stop.reason == reason);
    policy.OnFramePresented();
    assert(policy.OnChannelLost(true, false) == stop);
    assert(policy.OnDrawRejected(false, true) == stop);
    assert(policy.OnCreateBufferFailed(true, false) == stop);
    assert(policy.OnChannelConnectFailed(true, false) == stop);
  };
  check(&Policy::OnCreateBufferFailed, Reason::kCreateBufferBudgetExceeded);
  check(&Policy::OnDrawRejected, Reason::kDrawRejectedBudgetExceeded);
  check(&Policy::OnChannelConnectFailed, Reason::kChannelConnectBudgetExceeded);
  check(&Policy::OnChannelLost, Reason::kChannelLostBudgetExceeded);

  Policy mixed;
  assert(mixed.OnChannelLost(true, false).backoff_ms == 100);
  assert(mixed.OnDrawRejected(true, false).backoff_ms == 200);
  mixed.OnFramePresented();
  assert(mixed.OnCreateBufferFailed(true, false).backoff_ms == 100);
  auto software = mixed.OnChannelConnectFailed(true, true);
  assert(software.tripped && !software.should_retry &&
         software.reason == Reason::kSoftwareRenderer);
  auto disabled = Policy().OnChannelLost(false, false);
  assert(disabled.tripped && !disabled.should_retry &&
         disabled.reason == Reason::kHardwareAccelerationDisabled);
}
