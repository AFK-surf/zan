#include "chrome/browser/ui/zan/zan_member_restore.h"

#include <map>
#include <utility>

#include "base/no_destructor.h"
#include "chrome/browser/browser_process.h"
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
#include "chrome/browser/ui/zan/zan_window_close_policy.h"
#include "components/prefs/pref_service.h"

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

bool HasOpenNormalBrowser(ProfileBrowserCollection* windows) {
  if (!windows) {
    return false;
  }
  bool found = false;
  windows->ForEach([&](BrowserWindowInterface* browser) {
    if (browser &&
        browser->GetType() == BrowserWindowInterface::Type::TYPE_NORMAL &&
        !browser->IsDeleteScheduled()) {
      found = true;
      return false;
    }
    return true;
  });
  return found;
}

MemberRestorePlan PlanMemberRestore(Profile* profile) {
  MemberRestorePlan plan;
  // Chromium restores a session only when the profile's first normal window
  // opens (open PWA/App or closing windows must not block member restore).
  ProfileBrowserCollection* windows =
      ProfileBrowserCollection::GetForProfile(profile);
  if (!IsShellEnabled() || !profile->IsRegularProfile() ||
      profile->IsOffTheRecord() || browser_shutdown::HasShutdownStarted() ||
      SessionRestore::IsRestoring(profile) || HasOpenNormalBrowser(windows)) {
    return plan;
  }
  const bool raw_crashed =
      ExitTypeService::GetLastSessionExitType(profile) == ExitType::kCrashed;
  PrefService* local_state =
      g_browser_process ? g_browser_process->local_state() : nullptr;
  const WindowCloseTabPolicy policy =
      (local_state && local_state->FindPreference(kWindowCloseTabPolicyPref))
          ? ParseWindowCloseTabPolicy(
                local_state->GetString(kWindowCloseTabPolicyPref))
          : WindowCloseTabPolicy::kKeepAll;
  auto& tracker = GlobalBootSessionRestoreTracker();
  if (local_state &&
      local_state->FindPreference(kPreserveSessionNextRestorePref)) {
    if (tracker.LatchBootUpdatePreserve(
            local_state->GetBoolean(kPreserveSessionNextRestorePref))) {
      local_state->SetBoolean(kPreserveSessionNextRestorePref, false);
    }
  } else {
    tracker.LatchBootUpdatePreserve(false);
  }
  const std::string profile_key = profile->GetPath().AsUTF8Unsafe();
  bool crashed = false;
  bool preserve_once = false;
  tracker.PeekProfileBootRestore(profile_key, raw_crashed, crashed,
                                 preserve_once);
  if (ShouldSuppressStartupSessionRestore(policy, crashed, preserve_once)) {
    bool ignored_crash = false;
    bool ignored_preserve = false;
    tracker.ConsumeProfileBootRestore(profile_key, raw_crashed, ignored_crash,
                                      ignored_preserve);
    return plan;
  }
  CrashStartup crash;
  if (crashed) {
    crash = PlanCrashStartup(profile, /*after_crash=*/true,
                             /*opening_regular_browser=*/true);
  }
  const bool continue_session =
      SessionStartupPref::GetStartupPref(profile).ShouldRestoreLastSession() ||
      ShouldBypassStartupPrefForRestore(policy, /*shell_enabled=*/true,
                                        preserve_once);
  plan.restore =
      ShouldRestoreMemberSession(continue_session, crashed, crash.restore);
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
