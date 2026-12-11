#ifndef CHROME_BROWSER_UI_ZAN_ZAN_UI_PROBE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_UI_PROBE_H_
#include "base/functional/callback.h"
#include "base/task/single_thread_task_runner.h"
#include "chrome/browser/ui/zan/zan_diag_abi.h"

namespace zan {
// Call on the target UI sequence. Cancel before tearing down that sequence.
base::OnceClosure StartUiHeartbeat(
    scoped_refptr<base::SingleThreadTaskRunner> worker,
    zan_diag_event_fn sink,
    zan_diag_action_fn action);
}  // namespace zan
#endif
