#ifndef CHROME_BROWSER_UI_ZAN_ZAN_MEMBER_RESTORE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_MEMBER_RESTORE_H_

#include <memory>

#include "chrome/browser/sessions/exit_type_service.h"

class BrowserWindowInterface;
class Profile;
class ProfileBrowserCollection;

namespace zan {

// A Route D member opens outside startup, where Chromium's implicit
// first-window restore skips the crash-loop guard above. The window group
// therefore creates the member with `should_trigger_session_restore = false`
// and asks here whether that profile's first window restores its last session:
// as configured after a clean exit, as `PlanCrashStartup` decides after a crash.
struct MemberRestorePlan {
  std::unique_ptr<ExitTypeService::CrashedLock> lock;
  bool restore = false;
};
MemberRestorePlan PlanMemberRestore(Profile* profile);

// Whether a normal window among a Profile's is open and stays so.
bool HasOpenNormalBrowser(ProfileBrowserCollection* windows);

// The crash lock of a member restore in flight, held until the session is
// read and the member filled (or the restore is cancelled).
struct MemberRestore {
  std::unique_ptr<ExitTypeService::CrashedLock> lock;
};

// Restores the member's profile session into `member` (merging its windows,
// replacing only the invisible placeholder). Call it before the member's first
// tab: ExitTypeService acknowledges a crash on that tab unless a restore is
// already running, in which case it waits for the restore to finish.
void BeginMemberRestore(BrowserWindowInterface* member, MemberRestorePlan plan);
// Whether `browser` is a member whose restore `BeginMemberRestore` is starting:
// session restore keeps that answer for the whole restore, so a member that
// closes before its session is read still ends the restore it waited on.
bool IsMemberRestorePending(const BrowserWindowInterface* browser);
// Called by session restore once the session is read; null unless `browser`
// is a member whose restore `BeginMemberRestore` started.
std::unique_ptr<MemberRestore> TakeMemberRestore(
    const BrowserWindowInterface* browser);
// A member closed before its session was read.
void DropMemberRestore(const BrowserWindowInterface* browser);

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_MEMBER_RESTORE_H_
