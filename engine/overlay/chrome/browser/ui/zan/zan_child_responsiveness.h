#ifndef CHROME_BROWSER_UI_ZAN_ZAN_CHILD_RESPONSIVENESS_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_CHILD_RESPONSIVENESS_H_

namespace zan {
// Called on the browser UI sequence by the shared window/power observer.
void SetChildMonitoringActive(bool active);
}  // namespace zan
#endif
