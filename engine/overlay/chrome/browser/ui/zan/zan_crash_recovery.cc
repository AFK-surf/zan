#include "chrome/browser/ui/zan/zan_crash_recovery.h"

#include <algorithm>
#include <string>
#include <utility>

#include "base/command_line.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/memory/ref_counted.h"
#include "base/run_loop.h"
#include "base/strings/string_number_conversions.h"
#include "base/task/thread_pool.h"
#include "base/timer/timer.h"
#include "chrome/browser/headless/headless_mode_util.h"
#include "chrome/browser/lifetime/browser_shutdown.h"
#include "chrome/browser/profiles/keep_alive/profile_keep_alive_types.h"
#include "chrome/browser/profiles/keep_alive/scoped_profile_keep_alive.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/sessions/session_restore.h"
#include "chrome/browser/sessions/session_service_log.h"
#include "chrome/browser/ui/zan/zan_crash_history.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/common/chrome_constants.h"
#include "chrome/common/chrome_switches.h"
#include "components/prefs/pref_service.h"
#include "content/public/common/content_switches.h"

namespace zan {
namespace {

// Keep command/headless automation on its original output and exit path.
// An invalid app request may also fall back to the tabbed browser creator.
bool IsInteractiveBrowserLaunch() {
  const auto* command = base::CommandLine::ForCurrentProcess();
  const char* const special_switches[] = {
      switches::kApp,                 switches::kAppId,
      switches::kNoStartupWindow,     switches::kSilentLaunch,
      switches::kEnableAutomation,    switches::kRemoteDebuggingPort,
      switches::kRemoteDebuggingPipe, switches::kTestType,
  };
  return !headless::IsHeadlessMode() &&
         std::ranges::none_of(special_switches, [command](const char* flag) {
           return command->HasSwitch(flag);
         });
}

// Chromium logs the profile's current startup before the first browser opens.
// A write-queue reply also fires on failed atomic replacement. Verify the
// specific start event in the on-disk profile before restoring any page.
bool HasPersistedStart(const base::FilePath& path, const std::string& stamp) {
  std::string contents;
  if (!base::ReadFileToString(path, &contents)) {
    return false;
  }
  auto prefs = base::JSONReader::ReadDict(contents, base::JSON_PARSE_RFC);
  const auto* events = prefs ? prefs->FindListByDottedPath("sessions.event_log")
                             : nullptr;
  if (events) {
    for (auto it = events->rbegin(); it != events->rend(); ++it) {
      auto* dict = it->GetIfDict();
      if (dict && dict->FindInt("type") ==
                      static_cast<int>(SessionServiceEventLogType::kStart)) {
        auto* time = dict->FindString("time");
        return time && *time == stamp && dict->FindBool("crashed") == true;
      }
    }
  }
  return false;
}

bool ConfirmStart(Profile* profile, base::Time start_time) {
  auto persisted = base::MakeRefCounted<base::RefCountedData<bool>>(false);
  base::RunLoop loop(base::RunLoop::Type::kNestableTasksAllowed);
  // A cancelled/shutdown prefs backend need not deliver its reply. A slow
  // disk therefore takes the safe startup path. Late replies own their result.
  base::OneShotTimer deadline;
  deadline.Start(FROM_HERE, base::Seconds(5), loop.QuitClosure());
  profile->GetPrefs()->CommitPendingWrite(base::BindOnce(
      [](base::FilePath path, std::string stamp,
         base::OnceCallback<void(bool)> reply) {
        base::ThreadPool::PostTaskAndReplyWithResult(
            FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_BLOCKING},
            base::BindOnce(&HasPersistedStart, std::move(path), std::move(stamp)),
            std::move(reply));
      },
      profile->GetPath().Append(chrome::kPreferencesFilename),
      base::NumberToString(start_time.since_origin().InMicroseconds()),
      base::BindOnce(
          [](scoped_refptr<base::RefCountedData<bool>> result,
             base::OnceClosure quit, bool ok) {
            result->data = ok;
            std::move(quit).Run();
          },
          persisted, loop.QuitClosure())));
  loop.Run();
  return persisted->data;
}

}  // namespace

CrashStartup PlanCrashStartup(Profile* profile, bool after_crash,
                              bool opening_regular_browser) {
  CrashStartup plan;
  if (!after_crash || !opening_regular_browser || !IsInteractiveBrowserLaunch() ||
      !IsTopToolbarHiddenByDefault() || !profile->IsRegularProfile() ||
      profile->IsOffTheRecord() || browser_shutdown::HasShutdownStarted() ||
      profile->restored_last_session() || SessionRestore::IsRestoring(profile)) {
    return plan;
  }
  auto* exit = ExitTypeService::GetInstanceForProfile(profile);
  if (!exit || !(plan.lock = exit->CreateCrashedLock())) {
    return plan;
  }

  const auto events = GetSessionServiceEvents(profile);
  if (profile->GetPrefs()->ReadOnly() || !IsFirstCrashLaunch(events)) {
    return plan;
  }
  const auto start =
      std::find_if(events.rbegin(), events.rend(), [](const auto& event) {
        return event.type == SessionServiceEventLogType::kStart;
      });
  auto keep_profile = ScopedProfileKeepAlive::TryAcquire(
      profile, ProfileKeepAliveOrigin::kSessionRestore);
  if (keep_profile && ConfirmStart(profile, start->time) &&
      !browser_shutdown::HasShutdownStarted() &&
      !profile->restored_last_session() && !SessionRestore::IsRestoring(profile) &&
      exit->waiting_for_user_to_ack_crash()) {
    plan.restore = true;
  }
  return plan;
}

}  // namespace zan
