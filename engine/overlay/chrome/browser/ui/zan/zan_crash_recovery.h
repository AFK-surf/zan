#ifndef CHROME_BROWSER_UI_ZAN_ZAN_CRASH_RECOVERY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_CRASH_RECOVERY_H_

#include <memory>

#include "chrome/browser/sessions/exit_type_service.h"

class Profile;

namespace zan {

// Keep the native crash lock until RestoreOrCreateBrowser has returned, also
// when falling back to a regular safe startup.
struct CrashStartup {
  std::unique_ptr<ExitTypeService::CrashedLock> lock;
  bool restore = false;
};

CrashStartup PlanCrashStartup(Profile* profile, bool after_crash,
                              bool opening_regular_browser);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_CRASH_RECOVERY_H_
