#!/usr/bin/env python3
"""Mock host for the native startup decision, Preferences readback and lock lifetime."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

from cpp_host_harness import cxx_command
from patch_sources import patch_source
from store_io_test import HARNESS_CODE

ROOT = Path(__file__).resolve().parents[2]
OVERLAY = ROOT / "engine/overlay"
ZAN = OVERLAY / "chrome/browser/ui/zan"
PATCH = patch_source("chrome/browser/ui/startup/startup_browser_creator_impl.cc")
# Compile the emitted hook. With a patched Chromium tree, also exercise the
# real flags and RestoreOrCreateBrowser call between the hook and startup UI.
start = "  // ZAN_NATIVE_CRASH_STARTUP"
hook = start + PATCH.split(start, 1)[1].split("  SessionRestore::BehaviorBitmask restore_options =", 1)[0]
dispatch = """
  int restore_options = restore_tabbed_browser ? SessionRestore::RESTORE_BROWSER : 0;
  if (behavior == BrowserOpenBehavior::SYNCHRONOUS_RESTORE) {
    restore_options = DetermineSynchronousRestoreOptions(true, false, false, restore_tabbed_browser);
  }
  RestoreOrCreateBrowser(tabs, behavior, restore_options, process_startup, is_post_crash_launch);
"""
# These are the fields set on normal desktop launches in OpenTabsInBrowser.
# Tagged-source runs substitute the upstream block through the call to Navigate.
navigation = """
    int flags = first_tab ? AddTabTypes::ADD_ACTIVE : AddTabTypes::ADD_NONE;
    flags |= AddTabTypes::ADD_FORCE_INDEX;
    if (tab.type == StartupTab::Type::kPinned) flags |= AddTabTypes::ADD_PINNED;
    NavigateParams params(browser, tab.url, ui::PAGE_TRANSITION_AUTO_TOPLEVEL);
    if (tab.is_untrusted_launch) params.initiator_origin = url::Origin();
    params.disposition = first_tab && !open_in_background
        ? ui::mojom::WindowOpenDisposition::kNewForegroundTab
        : ui::mojom::WindowOpenDisposition::kNewBackgroundTab;
    params.tabstrip_add_types = flags;
    Navigate(&params);
"""
# Keep the handler and the exit callback separate so a lost dispatch or a
# dropped callback is observable. Tagged runs compile Chromium's own branch.
headless_dispatch = """
    if (first_tab && process_headless_commands) {
      headless::ProcessHeadlessCommands(profile_, tab.url, [](auto) {
        chrome::CloseAllBrowsersAndQuit();
      });
      continue;
    }
"""
if len(sys.argv) == 2:
    applied = Path(sys.argv[1]).read_text()
    hook = start + applied.split(start, 1)[1].split("  tab_groups::", 1)[0]
    dispatch = "(void)browser;"
    begin = applied.index("    int add_types = first_tab ?")
    end = applied.index("    Navigate(&params);", begin) + len("    Navigate(&params);")
    navigation = applied[begin:end]
    begin = applied.index("    if (first_tab && process_headless_commands)")
    end = applied.index("    // Active tab overwrites", begin)
    headless_dispatch = applied[begin:end]

values = HARNESS_CODE.split("namespace base {", 1)[1].split("struct FilePath {", 1)[0]
values = values.replace("  std::optional<bool> FindBool", """
  std::optional<int> FindInt(const string& key) const {
    return FindDouble(key);
  }
  const ListValue* FindListByDottedPath(const string& key) const {
    auto dot = key.find('.');
    const auto* dict = FindDict(key.substr(0, dot));
    return dict ? dict->FindList(key.substr(dot + 1)) : nullptr;
  }
  std::optional<bool> FindBool""")

mock = r'''
#include <algorithm>
#include <cassert>
#include <deque>
#include <filesystem>
#include <fstream>
#include <functional>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#include "chrome/browser/ui/zan/zan_crash_history.h"
using std::string;
#define FROM_HERE 0
#define BUILDFLAG(x) 0
template<class T> using scoped_refptr = std::shared_ptr<T>;
namespace base {
''' + values + r'''
struct FilePath : std::filesystem::path {
  using path::path;
  FilePath Append(const char* name) const { return FilePath((*this / name).string()); }
};
bool ReadFileToString(const FilePath& path, string* out) {
  std::ifstream file(path);
  if (!file) return false;
  *out = {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
  return true;
}
using Time = struct Stamp {
  int value;
  Stamp since_origin() const { return *this; }
  int InMicroseconds() const { return value; }
};
auto NumberToString(int i) { return std::to_string(i); }
template<class T> struct RefCountedData { T data; };
template<class T> auto MakeRefCounted(bool v) { return std::make_shared<T>(v); }
template<class F> using OnceCallback = std::function<F>;
struct OnceClosure : std::function<void()> {
  using function::function;
  void Run() { (*this)(); }
};
template<class F, class... Args> auto BindOnce(F f, Args... args) {
  return std::bind_front(std::move(f),std::move(args)...);
}
std::deque<OnceClosure> queue;
OnceClosure timeout;
bool stall_worker = false;
OnceClosure pending_worker;
struct RunLoop {
  enum class Type { kNestableTasksAllowed };
  explicit RunLoop(Type) {}
  std::shared_ptr<bool> quit = std::make_shared<bool>(false);
  OnceClosure QuitClosure() { return [state=quit]{ *state=true; }; }
  void Run() {
    while (!*quit) {
      if (queue.empty()) {
        assert(timeout && "a stalled disk needs a deadline");
        std::exchange(timeout, {})();
        continue;
      }
      auto task=std::move(queue.front()); queue.pop_front(); task.Run();
    }
  }
};
int Seconds(int n) { return n; }
struct OneShotTimer {
  void Start(int,int seconds,OnceClosure callback) {
    assert(seconds==5);
    assert(!timeout);
    timeout=std::move(callback);
  }
  ~OneShotTimer() { timeout=nullptr; }
};
enum TaskPriority { USER_BLOCKING };
int MayBlock() { return 0; }
struct ThreadPool {
  template<class F,class R> static void PostTaskAndReplyWithResult(
      int, std::initializer_list<int>, F work, R reply) {
    OnceClosure completion = [=]() mutable { reply(work()); };
    if (stall_worker) pending_worker = std::move(completion);
    else queue.push_back(std::move(completion));
  }
};
enum class Mode { desktop, headless };
Mode mode=Mode::desktop;
std::string launch_switch;
struct CommandLine {
  static const CommandLine* ForCurrentProcess() {
    static const CommandLine command;
    return &command;
  }
  bool HasSwitch(const char* key) const { return launch_switch == key; }
};
struct SupportsUserData {
  struct Data { virtual ~Data()=default; };
  std::unique_ptr<Data> data;
  Data* GetUserData(const void*) { return data.get(); }
  void SetUserData(const void*, std::unique_ptr<Data> d) { data=std::move(d); }
};
} // namespace base
enum class SessionServiceEventLogType { kStart };
struct Event {
  SessionServiceEventLogType type = SessionServiceEventLogType::kStart;
  base::Time time;
  struct { struct { bool did_last_session_crash; } start; } data;
};
namespace chrome { constexpr char kPreferencesFilename[]="Preferences"; }
namespace browser_shutdown { bool HasShutdownStarted() { return false; } }
namespace headless { bool IsHeadlessMode() { return base::mode == base::Mode::headless; } }
namespace switches {
constexpr char kApp[]="app", kAppId[]="app-id", kKioskMode[]="kiosk";
constexpr char kNoStartupWindow[]="no-startup-window", kSilentLaunch[]="silent-launch";
constexpr char kEnableAutomation[]="enable-automation", kRemoteDebuggingPort[]="remote-debugging-port";
constexpr char kRemoteDebuggingPipe[]="remote-debugging-pipe", kTestType[]="test-type";
}
namespace zan { bool compact=true; bool IsTopToolbarHiddenByDefault() { return compact; } }
struct Profile;
struct ExitTypeService {
  int locks=0;
  bool held=false, saving=false;
  struct CrashedLock {
    ExitTypeService& service;
    explicit CrashedLock(ExitTypeService& s):service(s) { service.held=true; ++service.locks; }
    ~CrashedLock() { service.held=false; service.saving=true; }
  };
  auto CreateCrashedLock() { return std::make_unique<CrashedLock>(*this); }
  bool waiting_for_user_to_ack_crash() const { return !saving; }
  static ExitTypeService* GetInstanceForProfile(Profile*);
};
enum class ProfileKeepAliveOrigin { kSessionRestore, kHeadlessCommand };
struct ScopedProfileKeepAlive {
  ScopedProfileKeepAlive(Profile*, ProfileKeepAliveOrigin) {}
  static bool TryAcquire(Profile*, ProfileKeepAliveOrigin);
};
struct SessionRestore {
  static bool IsRestoring(Profile*) { return false; }
  using BehaviorBitmask=int;
  static constexpr int RESTORE_BROWSER=1, SYNCHRONOUS=2, ALWAYS_CREATE_TABBED_BROWSER=4;
};
struct Profile : base::SupportsUserData {
  ExitTypeService exit;
  bool regular=true, otr=false, restored=false, replace=true, readonly=false;
  base::FilePath directory;
  std::list<Event> history;
  int restores=0;
  std::vector<string> pages;
  std::function<void()> during_read, during_commit;
  int commits=0;
  bool allow_profile_keep_alive=true;
  std::string headless_output;
  int headless_commands=0;
  explicit Profile(const char* dir):directory(dir) { std::filesystem::create_directories(dir); }
  bool IsRegularProfile() const { return regular; }
  bool IsOffTheRecord() const { return otr; }
  bool restored_last_session() const { return restored; }
  bool ReadOnly() const { return readonly; }
  Profile* GetPrefs() { return this; }
  auto GetPath() const { return directory; }
  void CommitPendingWrite(base::OnceClosure reply) {
    ++commits;
    if (during_commit) base::queue.push_back([this] { during_commit(); });
    if (replace) {
      std::ofstream file(directory.Append("Preferences"));
      file << R"({"sessions":{"event_log":[)";
      bool comma=false;
      for (auto event:history) {
        if (comma) file << ',';
        comma=true;
        file << R"({"type":0,"time":")" << event.time.value << R"(","crashed":)"
             << (event.data.start.did_last_session_crash ? "true":"false") << "}";
      }
      file << "]}}";
    }
    base::queue.push_back(std::move(reply)); // Chromium replies after failed writes too.
  }
};
namespace chrome {
int quit_requests=0;
void CloseAllBrowsersAndQuit() { ++quit_requests; }
}
namespace headless {
struct HeadlessCommandHandler { enum class Result { kSuccess }; };
template<class Callback>
void ProcessHeadlessCommands(Profile* profile, const string&, Callback callback) {
  profile->headless_output="<html><head></head><body></body></html>";
  ++profile->headless_commands;
  std::move(callback)(HeadlessCommandHandler::Result::kSuccess);
}
}
bool ScopedProfileKeepAlive::TryAcquire(Profile* profile, ProfileKeepAliveOrigin) {
  return profile->allow_profile_keep_alive;
}
auto GetSessionServiceEvents(Profile* profile) { return profile->history; }
ExitTypeService* ExitTypeService::GetInstanceForProfile(Profile* p) { return &p->exit; }
'''

def without_includes(src):
    return "\n".join(line for line in src.splitlines() if not line.startswith("#include"))

source = mock + without_includes((ZAN / "zan_crash_recovery.h").read_text())
source += "\n" + without_includes((ZAN / "zan_crash_recovery.cc").read_text())
source += r'''
enum class BrowserOpenBehavior { NEW, SYNCHRONOUS_RESTORE };
enum class LaunchResult { kWithGivenUrls, kNormally };
namespace browser_defaults { constexpr bool kAlwaysCreateTabbedBrowserOnSessionRestore=true; }
int DetermineSynchronousRestoreOptions(bool default_window, bool forced_window,
                                       bool mac_resume, bool restore_browser) {
  return SessionRestore::SYNCHRONOUS |
         (restore_browser ? SessionRestore::RESTORE_BROWSER : 0) |
         ((!mac_resume && (default_window || forced_window)) ?
              SessionRestore::ALWAYS_CREATE_TABBED_BROWSER : 0);
}
using BrowserWindowInterface=int;
namespace chrome::startup {
enum class IsProcessStartup { kYes, kNo };
enum class IsFirstRun { kYes, kNo };
}
enum class CommandLineTabsPresent { kNo, kYes, kUnknown };
CommandLineTabsPresent original_arguments = CommandLineTabsPresent::kNo;
struct StartupTabProviderImpl {
  CommandLineTabsPresent HasCommandLineTabs(const base::CommandLine&, int) {
    return original_arguments;
  }
};
struct StartupTab {
  enum class Type { kNormal, kPinned };
  string url;
  bool is_untrusted_launch;
  Type type = Type::kNormal;
};
using StartupTabs = std::vector<StartupTab>;
namespace url { struct Origin { bool operator==(const Origin&) const = default; }; }
namespace ui {
enum PageTransition { PAGE_TRANSITION_AUTO_TOPLEVEL };
namespace mojom {
enum class WindowOpenDisposition { kNewForegroundTab, kNewBackgroundTab };
}
}
enum AddTabTypes { ADD_NONE=0, ADD_ACTIVE=1, ADD_FORCE_INDEX=2, ADD_PINNED=4 };
struct NavigateParams {
  BrowserWindowInterface* browser;
  string url;
  ui::PageTransition transition;
  std::optional<url::Origin> initiator_origin;
  ui::mojom::WindowOpenDisposition disposition{};
  int tabstrip_add_types=0;
  bool operator==(const NavigateParams&) const = default;
};
struct Startup {
  std::vector<NavigateParams> observed;
  chrome::startup::IsFirstRun is_first_run_ = chrome::startup::IsFirstRun::kNo;
  explicit Startup(Profile* p) : profile_(p) {}
  void Navigate(const NavigateParams* params) { observed.push_back(*params); }
  void OpenTabsInBrowser(const StartupTabs& tabs) {
    static BrowserWindowInterface shared_test_browser;
    auto* browser = &shared_test_browser;
    bool first_tab = true;
    const bool open_in_background = false;
    const bool process_headless_commands = headless::IsHeadlessMode() && base::launch_switch=="dump-dom";
    for (const auto& tab : tabs) {
''' + headless_dispatch + navigation + r'''
      first_tab = false;
      profile_->pages.push_back(tab.url);
    }
  }
  Profile* profile_;
  bool IsKioskModeEnabled() const { return base::launch_switch == switches::kKioskMode; }
  BrowserWindowInterface* RestoreOrCreateBrowser(const StartupTabs& tabs,
      BrowserOpenBehavior behavior,int flags,chrome::startup::IsProcessStartup,bool) {
    if (behavior==BrowserOpenBehavior::SYNCHRONOUS_RESTORE) {
      assert((flags & (SessionRestore::SYNCHRONOUS | SessionRestore::RESTORE_BROWSER)) ==
             (SessionRestore::SYNCHRONOUS | SessionRestore::RESTORE_BROWSER));
      assert(profile_->exit.held && !profile_->exit.saving);
      if (profile_->during_read) profile_->during_read();
      profile_->restores++;
      profile_->restored=true;
      profile_->pages.push_back("saved");
      for (const auto& tab : tabs) profile_->pages.push_back(tab.url);
    } else {
      OpenTabsInBrowser(tabs);
    }
    return nullptr;
  }
  void Launch(bool is_post_crash_launch=true, bool restore_tabbed_browser=true, const StartupTabs& given = {}, bool cold = true) {
    auto behavior=BrowserOpenBehavior::NEW;
    struct { LaunchResult launch_result; } result{
        given.empty() ? LaunchResult::kNormally : LaunchResult::kWithGivenUrls};
    StartupTabs tabs = given.empty() ? StartupTabs{{"NTP",false}} : given;
    int cur_dir_ = 0;
    auto process_startup = cold ? chrome::startup::IsProcessStartup::kYes
                                : chrome::startup::IsProcessStartup::kNo;
''' + hook + "\n" + dispatch + r'''
  }
};
void Prepare(Profile& p, bool previous_crash=false, int time=100) {
  p.history={{SessionServiceEventLogType::kStart,{time-1},{{previous_crash}}},
             {SessionServiceEventLogType::kStart,{time},{{true}}}};
}
// Recreate the profile from the last committed start records on each launch.
void CrashRestart(Profile& profile, int stamp) {
  std::string json;
  assert(base::ReadFileToString(profile.GetPath().Append("Preferences"), &json));
  auto prefs = base::JSONReader::ReadDict(json, base::JSON_PARSE_RFC);
  for (auto& value : *prefs->FindListByDottedPath("sessions.event_log")) {
    const auto* event = value.GetIfDict();
    profile.history.push_back({SessionServiceEventLogType::kStart,
        {std::stoi(*event->FindString("time"))}, {{*event->FindBool("crashed")}}});
  }
  profile.history.push_back({SessionServiceEventLogType::kStart,{stamp},{{true}}});
}
int main() {
  for (bool replace : {true, false}) {
    const char* dir = replace ? "writable" : "failed-replace";
    Profile seed(dir);
    std::ofstream(seed.GetPath().Append("Preferences"))
        << R"({"sessions":{"event_log":[{"type":0,"time":"1","crashed":false}]}})";
    int total = 0;
    for (int stamp : {2, 3}) {
      Profile launch(dir);
      CrashRestart(launch, stamp);
      launch.replace = replace;
      Startup{&launch}.Launch();
      total += launch.restores;
      assert(launch.exit.saving);
    }
    assert(total == (replace ? 1 : 0));
  }
  for (const char* option : {"dump-dom", switches::kApp, switches::kAppId, switches::kKioskMode,
           switches::kNoStartupWindow, switches::kSilentLaunch, switches::kEnableAutomation,
           switches::kRemoteDebuggingPort, switches::kRemoteDebuggingPipe, switches::kTestType,
           "first-run", "headless"}) {
    Profile special("special"); Prepare(special);
    base::launch_switch=option;
    base::mode=(base::launch_switch=="headless" || base::launch_switch=="dump-dom")
         ? base::Mode::headless : base::Mode::desktop;
    Startup opening(&special);
    if (base::launch_switch=="first-run") opening.is_first_run_=chrome::startup::IsFirstRun::kYes;
    opening.Launch();
    assert(special.restores==0 && special.commits==0 && special.exit.locks==0);
    if (base::launch_switch=="dump-dom") {
      assert(special.headless_commands==1 && chrome::quit_requests==1);
      assert(special.headless_output=="<html><head></head><body></body></html>");
      assert(special.pages.empty());
    }
  }
  base::mode=base::Mode::desktop; base::launch_switch.clear();
  Profile a("A"), b("B"); Prepare(a); Prepare(b);
  a.during_read=[&] { a.pages.push_back("warm-link"); a.pages.push_back("edited"); };
  Profile external("external"); Prepare(external);
  StartupTabs given{{"external-link", true}, {"command-line-url", false, StartupTab::Type::kPinned}};
  Startup baseline(&external), candidate(&external);
  baseline.OpenTabsInBrowser(given);
  candidate.Launch(true, true, given);
  assert(candidate.observed == baseline.observed && candidate.observed.size() == 2);
  assert(candidate.observed[0].initiator_origin.has_value());
  assert(!candidate.observed[1].initiator_origin.has_value());
  assert(external.restores == 0 && external.commits == 0 && external.exit.locks == 0);
  assert(!std::filesystem::exists(external.GetPath().Append("Preferences")));
  for (auto origin : {CommandLineTabsPresent::kYes, CommandLineTabsPresent::kUnknown}) {
    original_arguments = origin;
    Profile sibling("sibling"); Prepare(sibling);
    Startup{&sibling}.Launch();  // Its per-profile command line was stripped.
    assert(sibling.commits == 0 && sibling.exit.locks == 0 && sibling.restores == 0);
  }
  original_arguments = CommandLineTabsPresent::kNo;
  Profile warm("warm"); Prepare(warm);
  Startup{&warm}.Launch(true, true, {}, false);
  assert(warm.restores == 0 && warm.commits == 0 && warm.exit.locks == 0);
  Profile late("late"); Prepare(late);
  base::stall_worker = true;
  Startup{&late}.Launch();
  assert(late.restores==0 && late.exit.saving && base::pending_worker);
  base::stall_worker = false;
  std::exchange(base::pending_worker, {})();
  assert(late.restores==0 && late.pages==std::vector<string>{"NTP"});

  Profile unavailable("unavailable"); Prepare(unavailable);
  unavailable.allow_profile_keep_alive=false;
  Startup{&unavailable}.Launch();
  assert(unavailable.restores==0 && unavailable.commits==0 && unavailable.exit.saving);
  assert(unavailable.pages==std::vector<string>{"NTP"} && base::queue.empty());
  Profile mismatched("wrong-crash-bit"); Prepare(mismatched);
  mismatched.replace=false;
  std::ofstream(mismatched.GetPath().Append("Preferences"))
      << R"({"sessions":{"event_log":[{"type":0,"time":"100","crashed":false}]}})";
  Startup{&mismatched}.Launch();
  assert(mismatched.commits==1 && mismatched.restores==0 && mismatched.exit.saving);
  assert(mismatched.pages==std::vector<string>{"NTP"});

  Profile acked("acked"); Prepare(acked);
  acked.during_commit=[&]{ acked.exit.saving = true; };
  Startup{&acked}.Launch();
  assert(acked.commits==1 && acked.restores==0 && acked.pages.front()=="NTP");

  Profile nested("nested"); Prepare(nested);
  nested.during_commit=[&] {
    Startup{&nested}.Launch(true,true,{},false); // Re-delivery in the running process.
  };
  Startup{&nested}.Launch();
  assert(nested.commits==1 && nested.exit.locks==1 && nested.restores==1);

  Startup{&a}.Launch();
  assert(a.restores==1 && a.exit.saving && !a.exit.held);
  assert((a.pages==std::vector<string>{"warm-link","edited","saved"}));
  Startup mac_dispatch(&a);  // LaunchServices delivers separately after the cold restore.
  mac_dispatch.OpenTabsInBrowser({{"system-link",true}});
  assert((a.pages==std::vector<string>{"warm-link","edited","saved","system-link"}));
  assert(mac_dispatch.observed.size()==1 && mac_dispatch.observed[0].initiator_origin);
  assert(mac_dispatch.observed[0].disposition==ui::mojom::WindowOpenDisposition::kNewForegroundTab);
  Startup{&a}.Launch(); assert(a.restores==1);
  Startup{&b}.Launch(); assert((b.pages==std::vector<string>{"saved"}));
  Profile again("A"); Prepare(again,true,101); Startup{&again}.Launch();
  assert(again.restores==0 && again.exit.saving && again.pages.front()=="NTP");
  for (int i=0; i<2; ++i) {
    Profile failed("A"); Prepare(failed,false,102+i); failed.replace=false;
    Startup{&failed}.Launch(); assert(failed.restores==0 && failed.exit.saving);
  }
  for (int i=0; i<6; ++i) {
    Profile skipped("C"); Prepare(skipped);
    skipped.regular=(i!=0); skipped.otr=(i==1); skipped.readonly=(i==2);
    zan::compact=(i!=3);
    Startup{&skipped}.Launch(i!=4,i!=5); assert(skipped.restores==0);
  }
  zan::compact=true;
  Profile cancelled("D"); Prepare(cancelled); cancelled.pages={"other-window"};
  cancelled.during_read=[&] { cancelled.pages.clear(); }; // Close the other browser.
  Startup{&cancelled}.Launch();
  assert(cancelled.restores==1 && cancelled.exit.saving && cancelled.pages.front()=="saved");
}
'''
with tempfile.TemporaryDirectory() as tmp:
    cpp = Path(tmp) / "startup.cc"
    cpp.write_text(source)
    exe = Path(tmp) / "startup"
    subprocess.run([*cxx_command(os.environ.get("CXX", "clang++")), "-std=c++20", "-I", str(OVERLAY),
                    str(cpp), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], cwd=tmp, check=True)
print("CRASH_STARTUP_HOST_PASS")
