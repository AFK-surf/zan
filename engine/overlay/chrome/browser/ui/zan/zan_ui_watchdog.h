#ifndef CHROME_BROWSER_UI_ZAN_ZAN_UI_WATCHDOG_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_UI_WATCHDOG_H_
#include "base/functional/callback.h"

#include "chrome/browser/ui/zan/zan_diag_abi.h"

namespace zan {
enum class HeartbeatPoint {
  kPosting,
  kQueued,
  kAck,
  kFinish,
  kSampling,
  kProfileComplete
};
using HeartbeatTestHook = void (*)(HeartbeatPoint);
// Start and stop on the target UI thread. Running the returned closure closes
// admission and destroys any in-flight sampler before returning.
base::OnceClosure StartUiHeartbeat(zan_diag_event_fn sink,
                                   zan_diag_action_fn action,
                                   HeartbeatTestHook hook = nullptr);
}  // namespace zan
#endif
