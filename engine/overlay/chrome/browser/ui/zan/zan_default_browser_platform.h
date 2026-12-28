#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DEFAULT_BROWSER_PLATFORM_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DEFAULT_BROWSER_PLATFORM_H_

#include "base/functional/callback.h"
#include "chrome/browser/ui/zan/zan_default_browser_policy.h"

namespace zan {

// Blocking OS probe for whether Zan is currently the default HTTP+HTTPS web
// browser. Safe to call on a blocking background worker thread.
DefaultBrowserProbeResult ProbeDefaultBrowserBlocking();

// Asynchronously checks default-browser status on a background worker and
// delivers the result on the calling sequence. Returns false if the task could
// not be scheduled.
bool StartDefaultBrowserCheck(
    base::OnceCallback<void(DefaultBrowserProbeResult)> callback);

// Asynchronously requests Zan as the default browser (or opens OS Default Apps
// for Zan's registered identity on Windows) and delivers the post-launch probe
// result on the calling sequence. Returns false if the task could not be
// scheduled.
bool StartDefaultBrowserSet(
    base::OnceCallback<void(DefaultBrowserProbeResult)> callback);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DEFAULT_BROWSER_PLATFORM_H_
