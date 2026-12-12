#include "chrome/browser/ui/zan/zan_member_restore.h"

#include <map>
#include <utility>

#include "base/no_destructor.h"
#include "chrome/browser/lifetime/browser_shutdown.h"
#include "chrome/browser/prefs/session_startup_pref.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/sessions/session_restore.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/profile_browser_collection.h"
#include "chrome/browser/ui/startup/startup_tab.h"
#include "chrome/browser/ui/zan/zan_crash_recovery.h"
#include "chrome/browser/ui/zan/zan_empty_tab_policy.h"
#include "chrome/browser/ui/zan/zan_switches.h"

namespace zan {
namespace {

std::map<const BrowserWindowInterface*, std::unique_ptr<MemberRestore>>&
MemberRestores() {
  static base::NoDestructor<
      std::map<const BrowserWindowInterface*, std::unique_ptr<MemberRestore>>>
      restores;
  return *restores;
}

}  // namespace

MemberRestorePlan PlanMemberRestore(Profile* profile) {
  MemberRestorePlan plan;
  // Chromium restores a session only when the profile's first window opens.
  const ProfileBrowserCollection* windows =
      ProfileBrowserCollection::GetForProfile(profile);
  if (!IsShellEnabled() || !profile->IsRegularProfile() ||
      profile->IsOffTheRecord() || browser_shutdown::HasShutdownStarted() ||
      SessionRestore::IsRestoring(profile) || (windows && windows->GetSize())) {
    return plan;
  }
  const bool crashed =
      ExitTypeService::GetLastSessionExitType(profile) == ExitType::kCrashed;
  CrashStartup crash;
  if (crashed) {
    crash = PlanCrashStartup(profile, /*after_crash=*/true,
                             /*opening_regular_browser=*/true);
  }
  plan.restore = ShouldRestoreMemberSession(
      SessionStartupPref::GetStartupPref(profile).ShouldRestoreLastSession(),
      crashed, crash.restore);
  if (plan.restore) {
    plan.lock = std::move(crash.lock);
  }
  return plan;
}

void BeginMemberRestore(BrowserWindowInterface* member, MemberRestorePlan plan) {
  if (!member || !plan.restore) {
    return;
  }
  MemberRestores()[member] =
      std::make_unique<MemberRestore>(MemberRestore{std::move(plan.lock)});
  SessionRestore::RestoreSession(
      member->GetProfile(), member,
      SessionRestore::RESTORE_BROWSER | SessionRestore::CLOBBER_CURRENT_TAB,
      StartupTabs());
}

bool IsMemberRestorePending(const BrowserWindowInterface* browser) {
  return browser && MemberRestores().contains(browser);
}

std::unique_ptr<MemberRestore> TakeMemberRestore(
    const BrowserWindowInterface* browser) {
  auto& restores = MemberRestores();
  auto it = restores.find(browser);
  if (it == restores.end()) {
    return nullptr;
  }
  std::unique_ptr<MemberRestore> restore = std::move(it->second);
  restores.erase(it);
  return restore;
}

void DropMemberRestore(const BrowserWindowInterface* browser) {
  MemberRestores().erase(browser);
}

}  // namespace zan
