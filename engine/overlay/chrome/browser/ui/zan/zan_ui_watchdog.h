#ifndef CHROME_BROWSER_UI_ZAN_ZAN_UI_WATCHDOG_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_UI_WATCHDOG_H_
#include "base/functional/callback.h"

#include "chrome/browser/ui/zan/zan_diag_abi.h"

namespace zan {
enum class HeartbeatPoint { kPosting, kQueued, kThresholdReached, kAck, kFinish, kRetired };
using HeartbeatTestHook = void (*)(HeartbeatPoint, uint64_t);
// Start on UI. Cancel only marks the observation invalid; the worker retires
// it.
base::OnceClosure StartUiHeartbeat(zan_diag_heartbeat_fn sink,
                                   zan_diag_action_fn action,
                                   HeartbeatTestHook hook = nullptr,
                                   bool (*debugger_for_testing)() = nullptr,
                                   base::RepeatingClosure* wake = nullptr);
}  // namespace zan
#endif
