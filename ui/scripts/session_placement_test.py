#!/usr/bin/env python3
"""Mock host: exercise the production session adapter across two process lifetimes."""
from cpp_host_harness import OVERLAY_DIR as ROOT, compile_and_run, extract_slice, upto
from patch_sources import patch_source
from store_io_test import HARNESS_CODE as STORE_MOCK
from chromium_test_stubs import STD_INCLUDES

SOURCE = (ROOT / "chrome/browser/ui/zan/zan_session_placement.cc").read_text()
# Use the same in-memory base::Value and JSON codec as the store tests.
values = extract_slice(STORE_MOCK, "namespace base {", "struct JSONReader {")
values = values.replace("  const string* GetIfString() const {", """
  bool is_string() const { return GetIfString() != nullptr; }
  const string& GetString() const { return *GetIfString(); }
  const string* GetIfString() const {""")

mock = r'''
#include "chrome/browser/ui/zan/zan_essentials_policy.h"
#include "chrome/browser/ui/zan/zan_pinned_tab_policy.h"
#include "chrome/browser/ui/zan/zan_session_placement.h"
''' + STD_INCLUDES + r'''#include <array>
#include <cctype>
#include <span>
#include <sstream>
using std::string;
''' + values + r'''
struct JSONReader {
  static std::optional<ListValue> ReadList(const string& s, int) {
    auto value = MiniJsonParser(s).ParseRoot();
    if (value && value->GetIfList()) return *value->GetIfList();
    return std::nullopt;
  }
};
std::optional<string> WriteJson(const ListValue& list) {
  string data;
  SerializeValue(Value(list), data);
  return data;
}
struct SupportsUserData {
  struct Data { virtual ~Data() = default; };
  Data* GetUserData(const void* k) {
    auto it = values.find(k);
    return it == values.end() ? nullptr : it->second.get();
  }
  void SetUserData(const void* k, std::unique_ptr<Data> data) { values[k] = std::move(data); }
  std::map<const void*, std::unique_ptr<Data>> values;
};
struct CallbackListSubscription {};
template <typename T> T* Unretained(T* p) { return p; }
template <typename F, typename... Args> auto BindRepeating(F f, Args... args) {
  return [=](auto* window) { f(args..., window); };
}
} // namespace base
struct Id { int value; int id() const { return value; } };
struct Profile;
struct GURL { string url; const string& spec() const { return url; } };
namespace content {
class NavigationEntry { public: GURL url; const GURL& GetVirtualURL() const { return url; } };
class WebContents : public base::SupportsUserData {
 public:
  explicit WebContents(int id) : tid{id} {}
  Id tid;
  std::string url="https://example.test/shared";
  Profile* profile=nullptr;
  Profile* GetBrowserContext() { return profile; }
};
}
namespace sessions {
struct SerializedNavigationEntry {
  GURL url;
  void set_virtual_url(GURL u) { url = u; }
};
struct ContentSerializedNavigationBuilder {
  static auto ToNavigationEntries(std::span<const SerializedNavigationEntry> from, Profile*) {
    std::vector<std::unique_ptr<content::NavigationEntry>> to;
    for (const auto& e : from) to.push_back(std::make_unique<content::NavigationEntry>(content::NavigationEntry{e.url}));
    return to;
  }
};
struct SessionTabHelper {
  static Id IdForTab(content::WebContents* tab) { return tab->tid; }
};
}
using Extra = std::map<string, string>;
struct Journal {
  std::map<int, Extra> windows, tabs;
  void AddWindowExtraData(Id window, const char* key, string s) { windows[window.id()][key] = s; }
  void AddTabExtraData(Id, Id tab, const char* key, string s) { tabs[tab.id()][key] = s; }
};
struct Profile : base::SupportsUserData {
  Journal journal;
  bool regular=true;
  bool IsRegularProfile() const { return regular; }
};
struct SessionServiceFactory {
  static Journal* GetForProfileIfExisting(Profile* p) { return &p->journal; }
};
class BrowserWindowInterface {
 public:
  BrowserWindowInterface(Profile* p, int number) : profile(p), id{number} {}
  Profile* GetProfile() { return profile; }
  Id GetSessionID() { return id; }
  bool IsDeleteScheduled() const { return false; }
  base::CallbackListSubscription RegisterBrowserDidClose(std::function<void(BrowserWindowInterface*)> cb) {
    close = std::move(cb); return {};
  }
  std::vector<content::WebContents*> tabs;
  auto* GetTabStripModel() { return this; }
  int count() const { return static_cast<int>(tabs.size()); }
  auto* GetWebContentsAt(int i) { return tabs.at(i); }
  Profile* profile;
  Id id;
  std::function<void(BrowserWindowInterface*)> close;
};
'''
service_patch = patch_source("chrome/browser/sessions/session_service_base.cc")
restore_patch = patch_source("chrome/browser/sessions/session_restore.cc")
sidebar = (ROOT / "chrome/browser/ui/zan/zan_invar_sidebar.cc").read_text()
# Execute the emitted journal commands. Reset clears all incremental commands.
tab_rebuild = upto(service_patch, "sessions::CreateSetTabWindowCommand(window_id, session_id));", "\n\n  const int current_index", False)
window_rebuild = upto(service_patch, "  if (auto space = zan::SerializedWindowSpace(browser)", "  windows_to_track->insert(")
import_placements = sidebar.split("void ZanInvarSidebar::ImportSessionPlacements()", 1)[1].split("void ZanInvarSidebar::OnSessionRestored", 1)[0]
bind_patch = patch_source("chrome/browser/ui/browser_tabrestore.cc")
bind = upto(bind_patch, "  if (browser->GetProfile()->IsRegularProfile()) {", "  glic::RestoreGlicStateFromExtraData(")
reconcile = sidebar.split("std::map<std::string, std::string> folder_spaces;",1)[1].split("for (auto& [tid, pl] : p_it->second) {", 1)[1].split("\n        }\n      }", 1)[0]
foreign_filter = upto(restore_patch, "    auto foreign_extra = tab.extra_data;", "    WebContents* web_contents;\n")
# Compile the selector passed to AddRestoredTab as well as the filter.
selector = upto(restore_patch, "tab.user_agent_override,\n        ", ",\n        true /* from_session_restore */", False)
local_or_foreign = upto(restore_patch, "    std::map<std::string, std::string> foreign_extra;", "    // Apply the stored group.")
window_binding = upto(restore_patch, "      if (is_normal_window && !is_foreign_session_restore_ &&\n", "      // 2. Track TYPE_NORMAL browsers.")
insert = sidebar.split("      ApplyTransferredPlacementOrDefault(active_pid, tid);",1)[1].split("      if (surface_id_",1)[0]
cases = r'''
namespace sessions {
struct Command { bool window; Id id; string key, value; };
Command CreateAddTabExtraDataCommand(Id id, string k, string v) { return {false,id,k,v}; }
Command CreateAddWindowExtraDataCommand(Id id, string k, string v) { return {true,id,k,v}; }
}
using namespace zan;
Extra ForeignTab(const Extra& data) {
  struct { Extra extra_data; } tab{data};
''' + foreign_filter + r'''
  return foreign_extra;
}
Extra WindowTabData(const Extra& data, bool is_foreign_session_restore_) {
  struct { Extra extra_data; } tab{data};
''' + local_or_foreign + r'''
  return ''' + selector + r''';
}
void BindWindow(BrowserWindowInterface* browser, const Extra& extra, bool is_normal_window,
                bool is_foreign_session_restore_, bool zan_member_restore_ = false,
                bool is_first_window = true) {
  struct { Extra extra_data; } record{extra};
  auto* window=&record;
''' + window_binding + r'''
}
void BindBeforeInsert(BrowserWindowInterface* browser, content::WebContents* tab, const Extra& extra_data,
                      [[maybe_unused]] bool from_session_restore=true) {
  struct Borrowed { content::WebContents* value; auto get() const { return value; } } web_contents{tab};
''' + bind + r'''
}
void Reconcile(SessionPlacement& pl, const std::map<string,string>& folder_spaces,
               const std::set<string>& valid_space_ids={"Home","Work"}) {
  const string global_status="ok";
  const string first_profile_space=valid_space_ids.empty() ? "" : *valid_space_ids.begin();
''' + reconcile + r'''
}
struct Writer {
  Journal disk;
  Writer* command_storage_manager() { return this; }
  void AppendRebuildCommand(sessions::Command c) {
    (c.window ? disk.windows : disk.tabs)[c.id.id()][c.key] = c.value;
  }
  void Tab(content::WebContents* tab) {
    auto session_id=sessions::SessionTabHelper::IdForTab(tab);
''' + tab_rebuild + r'''
  }
  void Window(BrowserWindowInterface* browser) {
''' + window_rebuild + r'''
  }
};
struct ZanInvarSidebar {
  using TabPlacement = SessionPlacement;
  BrowserWindowInterface* browser;
  auto GetActiveBrowser() { return browser; }
  string GetActiveProfileId() { return "p"; }
  std::map<string,std::map<int,SessionPlacement>> tab_placements_by_profile_;
  string active_space_id_;
  void ReconcileImportedTabPlacement(const string&, int) {}
  TabPlacement* FindTabPlacement(const string& pid, int tid) { return &tab_placements_by_profile_[pid][tid]; }
  void RevivePin(const string&, const string&) {}
  void SchedulePinSync() {}
  void InsertRestored(content::WebContents* tab) {
    const auto active_pid = GetActiveProfileId();
    const int tid = tab->tid.id();
    struct { content::WebContents* contents; } inserted{tab};
    // The insert callback has just assigned the active Space as default.
    tab_placements_by_profile_[active_pid][tid]={active_space_id_,""};
''' + insert + r'''
  }
  void ImportSessionPlacements()''' + import_placements.replace("void ZanInvarSidebar::", "void ") + r'''
};
int main() {
  using namespace zan;
  // The built-in default Space has no stored ID. Membership is independent
  // of the native pin bit and the profile's URL-based Essentials collection.
  for (const SessionPlacement& expected : std::vector<SessionPlacement>{
           {"",""}, {"","inbox"}, {"Work",""}, {"Work","drafts"}}) {
    Profile first, second;
    BrowserWindowInterface window(&first,1), opened(&second,2);
    content::WebContents before(5), after(6), twice(7);
    SaveTabPlacement(&window,&before,expected);
    Writer rebuilt;
    rebuilt.Tab(&before);
    assert(rebuilt.disk.tabs==first.journal.tabs);
    if (expected==SessionPlacement{}) {
      assert(rebuilt.disk.tabs.empty());
      BindBeforeInsert(&opened,&after,{});
      Writer first_write;
      first_write.Tab(&after);
      assert(first_write.disk.tabs.empty() && !TakeRestoredPlacement(&after));
      BindBeforeInsert(&opened,&twice,{});
      assert(SerializedTabPlacement(&twice).empty() && !TakeRestoredPlacement(&twice));
      continue;
    }
    assert(first.journal.tabs.contains(5));
    BindBeforeInsert(&opened,&after,first.journal.tabs.at(5));
    Writer insertion;
    insertion.Tab(&after); // first TabRestored: before sidebar and full reset
    assert(insertion.disk.tabs.contains(6));
    assert(insertion.disk.tabs.at(6)==first.journal.tabs.at(5));
    BindBeforeInsert(&opened,&twice,insertion.disk.tabs.at(6));
    assert(TakeRestoredPlacement(&twice)==expected);
    after.profile=&second;
    opened.tabs={&after};
    ZanInvarSidebar sidebar{&opened, {}, ""};
    sidebar.ImportSessionPlacements();
    sidebar.active_space_id_="Other window default";
    sidebar.SaveSessionTab(&after);
    assert(SerializedTabPlacement(&after)==first.journal.tabs.at(5).at(kTabPlacement));
    auto visible=sidebar.tab_placements_by_profile_.at("p").at(6);
    assert(visible==expected);
    if (expected.space_id.empty()) {
      Reconcile(visible,{{"inbox",""}},{});
      assert(visible==expected);
      Reconcile(visible,{{"inbox",""}});
      assert(visible==expected);
    }
    SaveTabPlacement(&window,&before,{});
    assert(first.journal.tabs.at(5).at(kTabPlacement).empty());
    Writer cleared;
    cleared.Tab(&before);
    assert(cleared.disk.tabs.empty());
  }
  Extra mixed{{kTabPlacement,"local-only"},{"glic.instance_id","glic-value"},
              {"contextual_tasks.task_id","task-value"}};
  assert((ForeignTab(mixed)==Extra{{"glic.instance_id","glic-value"},
                                  {"contextual_tasks.task_id","task-value"}}));
  assert(WindowTabData(mixed,false)==mixed);
  assert((WindowTabData(mixed,true)==Extra{{"glic.instance_id","glic-value"},
                                           {"contextual_tasks.task_id","task-value"}}));
  {
    Profile profile;
    BrowserWindowInterface win(&profile,41);
    const Extra source{{kTabPlacement,R"(1:["Work","drafts"])"},{kWindowSpace,"1:Work"}};
    content::WebContents session_tab(42), converted_recent_tab(43);
    BindBeforeInsert(&win,&session_tab,source,true);
    BindBeforeInsert(&win,&converted_recent_tab,source,false);
    assert(TakeRestoredPlacement(&session_tab)==(SessionPlacement{"Work","drafts"}));
    assert(TakeRestoredPlacement(&converted_recent_tab)==(SessionPlacement{"Work","drafts"}));
    Profile private_profile;
    private_profile.regular=false;
    BrowserWindowInterface private_window(&private_profile,44);
    content::WebContents private_tab(45);
    BindBeforeInsert(&private_window,&private_tab,source,true);
    assert(!TakeRestoredPlacement(&private_tab) && SerializedTabPlacement(&private_tab).empty());
    BindWindow(&win,source,true,true);
    BindWindow(&win,source,false,false);
    assert(!TakeRestoredWindowSpace(&win));
    BindWindow(&win,source,true,false);
    assert(TakeRestoredWindowSpace(&win)=="Work");
    // A member merging its profile's windows takes only the leading window's Space.
    BindWindow(&win,source,true,false,/*zan_member_restore_=*/true,/*is_first_window=*/false);
    assert(!TakeRestoredWindowSpace(&win));
    BindWindow(&win,source,true,false,/*zan_member_restore_=*/true,/*is_first_window=*/true);
    assert(TakeRestoredWindowSpace(&win)=="Work");
    ZanInvarSidebar sidebar{&win,{},"Personal"};
    sidebar.SaveSessionPlacements();
    assert(profile.journal.windows.at(41).at(kWindowSpace)=="1:Personal");
  }
  for (size_t length : {63u,64u,65u}) {
    Profile boundary;
    BrowserWindowInterface window(&boundary,1);
    string space(length,'S');
    RestoreWindowSpace(&window,{{kWindowSpace,"1:"+space}});
    auto consumed=TakeRestoredWindowSpace(&window);
    if (length<=64) {
      assert(consumed==space && SerializedWindowSpace(&window)=="1:"+space);
    } else {
      assert(!consumed && SerializedWindowSpace(&window).empty());
    }
  }
  Journal saved;
  {
    Profile profile, other;
    BrowserWindowInterface win(&profile, 1), second(&profile, 2), foreign(&other, 1);
    content::WebContents tab(1), twin(2);
    assert(tab.url==twin.url && tab.tid.id()!=twin.tid.id());
    SaveTabPlacement(&win, &tab, {"Work", "drafts"});
    SaveTabPlacement(&win, &twin, {"Home", "reading"});
    SaveWindowSpace(&win, "Home");
    SaveWindowSpace(&second, "Work");
    assert(WindowSpace(&foreign).empty());
    assert(WindowSpace(&second) == "Work");
    saved = profile.journal;
    assert(saved.tabs.at(1).at(kTabPlacement) == SerializedTabPlacement(&tab));
    assert(saved.windows.at(1).at(kWindowSpace) == SerializedWindowSpace(&win));
    Writer rebuild;
    rebuild.disk = {};
    rebuild.Tab(&tab); rebuild.Tab(&twin); rebuild.Window(&win); rebuild.Window(&second);
    assert(rebuild.disk.tabs == saved.tabs && rebuild.disk.windows == saved.windows);
    win.close(&win);
    assert(WindowSpace(&win).empty() && WindowSpace(&second) == "Work");
  }
  Profile next;
  BrowserWindowInterface restored(&next, 77);
  content::WebContents a(82), b(81), legacy(83), existing(84);
  restored.tabs={&existing};
  const int initial_tab_count=restored.count();
  BindBeforeInsert(&restored, &a, saved.tabs.at(1));
  BindBeforeInsert(&restored, &b, saved.tabs.at(2));
  RestoreWindowSpace(&restored, saved.windows.at(1));
  SaveTabPlacement(&restored, &a, {"New tab default", ""});
  SaveWindowSpace(&restored, "Startup default");
  Writer first_insert;
  // A native pin is inserted before the existing ordinary page. Native
  // TabRestored writes the pin before its later pass from initial_tab_count.
  restored.tabs.insert(restored.tabs.begin(), &a);
  first_insert.Tab(&a);
  restored.tabs.push_back(&b);
  for (int i=initial_tab_count; i<restored.count(); ++i)
    first_insert.Tab(restored.GetWebContentsAt(i));
  assert(first_insert.disk.tabs.at(82) == saved.tabs.at(1));
  assert(SerializedTabPlacement(&a) == saved.tabs.at(1).at(kTabPlacement));
  assert(restored.GetWebContentsAt(0)==&a && restored.GetWebContentsAt(1)==&existing);
  ZanInvarSidebar sidebar{&restored, {}, "placeholder"};
  a.profile=&next;
  sidebar.InsertRestored(&a);
  assert(sidebar.tab_placements_by_profile_.at("p").at(82) == (SessionPlacement{"Work","drafts"}));
  assert(!TakeRestoredPlacement(&a)); // Observed at insertion, before directory load or restore completion.
  sidebar.ImportSessionPlacements();
  assert(sidebar.tab_placements_by_profile_.at("p").at(82) == (SessionPlacement{"Work","drafts"}));
  assert(sidebar.tab_placements_by_profile_.at("p").at(81) == (SessionPlacement{"Home","reading"}));
  assert(sidebar.active_space_id_ == "Home");
  assert(!TakeRestoredPlacement(&a) && !TakeRestoredWindowSpace(&restored));
  assert(WindowSpace(&restored) == "Home");
  // Pinned tab inserted at index zero before an existing normal page. The first
  // TabRestored journal command must already point at the saved Space/Folder.
  content::WebContents twice(91);
  BindBeforeInsert(&restored, &twice, first_insert.disk.tabs.at(82));
  assert(TakeRestoredPlacement(&twice) == (SessionPlacement{"Work", "drafts"}));
  SaveTabPlacement(&restored, &a, {"Work", ""});
  assert(next.journal.tabs.at(82).at(kTabPlacement) == SerializedTabPlacement(&a));
  for (const string& data : {string("2:Work"), string("1:") + string(60000, 'W')}) {
    BrowserWindowInterface malformed_window(&next, 101);
    RestoreWindowSpace(&malformed_window, {{kWindowSpace,data}});
    assert(!TakeRestoredWindowSpace(&malformed_window) && WindowSpace(&malformed_window).empty());
    RestoreTabPlacement(&legacy, {{kTabPlacement,data}});
    assert(!TakeRestoredPlacement(&legacy));
  }
  for (auto payload : {string(R"(2:["Home","reading"])"),
                       string(R"(1:[")")+string(65,'A')+R"(","reading"])",
                       string(R"(1:["Home",")")+string(65,'B')+R"("])"}) {
    RestoreTabPlacement(&legacy, {{kTabPlacement,payload}});
    assert(!TakeRestoredPlacement(&legacy));
  }
  SessionPlacement mismatched{"Work","homeFolder"};
  Reconcile(mismatched,{{"homeFolder","Home"}});
  assert(mismatched == (SessionPlacement{"Work",""}));
  SessionPlacement matching{"Work","workFolder"};
  Reconcile(matching,{{"workFolder","Work"}});
  assert(matching == (SessionPlacement{"Work","workFolder"}));
  RestoreTabPlacement(&legacy, {});
  RestoreTabPlacement(&legacy, {{kTabPlacement, "[0]"}});
  assert(!TakeRestoredPlacement(&legacy) && SerializedTabPlacement(&legacy).empty());
  // Pinned initial URL persists alongside Space/Folder (and standalone when default Space).
  for (const SessionPlacement& pinned_case : std::vector<SessionPlacement>{
           {"", "", "https://mail.example.com/inbox"},
           {"Work", "drafts", "https://docs.example.com/home"}}) {
    Profile p1, p2;
    BrowserWindowInterface w1(&p1, 11), w2(&p2, 12);
    content::WebContents t1(501), t2(502);
    SaveTabPlacement(&w1, &t1, pinned_case);
    assert(p1.journal.tabs.contains(501));
    BindBeforeInsert(&w2, &t2, p1.journal.tabs.at(501));
    assert(TakeRestoredPlacement(&t2) == pinned_case);
  }
  // Dangerous non-HTTP(S) schemes in pinned_url are rejected on both write and restore.
  for (const string& bad : {string("javascript:alert(1)"), string("file:///etc/passwd"),
                            string("data:text/html,x"), string("chrome://crash")}) {
    Profile p;
    BrowserWindowInterface w(&p, 13);
    content::WebContents t(503), r(504);
    SaveTabPlacement(&w, &t, {"Work", "", bad});
    assert(!p.journal.tabs.contains(503));
    RestoreTabPlacement(&r, {{kTabPlacement, string(R"(1:["Work","","")") + bad + R"("])"}});
    RestoreTabPlacement(&r, {{kTabPlacement, string(R"(1:["Work","",")") + bad + R"("])"}});
    assert(!TakeRestoredPlacement(&r));
  }
  // Essential ID round-trips cleanly across Spaces and rejects invalid IDs.
  {
    Profile p1, p2;
    BrowserWindowInterface w1(&p1, 90), w2(&p2, 91);
    content::WebContents t1(701), t2(702);
    t1.profile = &p1; t2.profile = &p2;
    const SessionPlacement ess_case{"Work", "", "https://mail.example.com/", "fav-mail"};
    SaveTabPlacement(&w1, &t1, ess_case);
    assert(IsTabInWindowSpace(&t1, "Personal"));
    const string wire = SerializedTabPlacement(&t1);
    assert(wire.find("fav-mail") != string::npos);
    RestoreTabPlacement(&t2, {{kTabPlacement, wire}});
    auto got = TakeRestoredPlacement(&t2);
    assert(got && *got == ess_case);
    // The pin a tab holds, and the page it sleeps on to wake at its pin, go with it.
    for (const SessionPlacement& pin_case : std::vector<SessionPlacement>{
             {"Work", "", "https://mail.example.com/", "", "pin-1"},
             {"Work", "", "https://mail.example.com/", "", "pin-1", "https://mail.example.com/thread"},
             {"", "", "https://mail.example.com/", "", "", "https://mail.example.com/thread"}}) {
      content::WebContents t3(704), t4(705);
      t3.profile = &p1; t4.profile = &p2;
      SaveTabPlacement(&w1, &t3, pin_case);
      RestoreTabPlacement(&t4, {{kTabPlacement, SerializedTabPlacement(&t3)}});
      assert(TakeRestoredPlacement(&t4) == pin_case);
      assert(SerializedTabPlacement(&t3) == SerializePlacement(pin_case));
    }
    // A session's wandered pin comes back at its page, its way there behind it; one at home, a Favorite and a plain
    // tab as they were.
    const string home = "https://mail.example.com/", away = home + "thread";
    const auto restored = [&](const SessionPlacement& placement, std::vector<string> urls, int selected) {
      content::WebContents t(706);
      t.profile = &p1;
      SaveTabPlacement(&w1, &t, placement);
      std::vector<std::unique_ptr<content::NavigationEntry>> entries;
      for (const string& url : urls) entries.push_back(std::make_unique<content::NavigationEntry>(content::NavigationEntry{{url}}));
      const int at = RestoreAtPin(&t, entries, selected);
      string all = std::to_string(at);
      for (const auto& entry : entries) all += " " + entry->GetVirtualURL().spec();
      assert(SerializedTabPlacement(&t).find("thread") == string::npos || at == selected);
      return all;
    };
    assert(restored({"Work", "", home, "", "pin-1"}, {home, away, home + "next"}, 1) ==
           "2 " + home + " " + away + " " + home);
    assert(restored({"Work", "", home, "", "pin-1", away}, {away}, 0) == "1 " + away + " " + home);
    assert(restored({"Work", "", home, "", "pin-1"}, {home}, 0) == "0 " + home);
    assert(restored({"Work", "", home, "fav-mail"}, {away}, 0) == "0 " + away);
    assert(restored({"Work", ""}, {away}, 0) == "0 " + away);
    // (none of it, and it is written as it always was: an older Zan reads it)
    assert(SerializePlacement({"Work", "drafts"}) == R"(1:["Work","drafts"])");
    content::WebContents bad_t(703);
    bad_t.profile = &p2;
    RestoreTabPlacement(&bad_t, {{kTabPlacement, R"(1:["Work","","https://mail.example.com/","bad\nid"])"}});
    assert(!TakeRestoredPlacement(&bad_t) && SerializedTabPlacement(&bad_t).empty());
  }
}
'''
compile_and_run(
    mock + SOURCE[SOURCE.index("namespace zan {"):] + cases,
    "session",
    sanitize=False,
)
print("SESSION_PLACEMENT_ROUND_TRIP_OK")
