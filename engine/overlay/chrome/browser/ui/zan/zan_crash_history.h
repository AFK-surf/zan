#ifndef CHROME_BROWSER_UI_ZAN_ZAN_CRASH_HISTORY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_CRASH_HISTORY_H_

namespace zan {

// SessionService logs one kStart per profile launch, with the previous exit
// status. A missing/truncated history cannot establish a safe first retry.
template <typename Events>
bool IsFirstCrashLaunch(const Events& events) {
  bool found_current_start = false;
  for (auto it = events.rbegin(); it != events.rend(); ++it) {
    if (it->type != decltype(it->type)::kStart) {
      continue;
    }
    if (found_current_start) {
      return !it->data.start.did_last_session_crash;
    }
    if (!it->data.start.did_last_session_crash) {
      return false;
    }
    found_current_start = true;
  }
  return false;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_CRASH_HISTORY_H_
