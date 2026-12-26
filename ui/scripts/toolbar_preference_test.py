#!/usr/bin/env python3
"""Run the sidebar preference binding and RPC across windows and mock process restarts."""
from pathlib import Path
import re
import subprocess
from tempfile import TemporaryDirectory

from cpp_host_harness import ZAN_DIR, cas_check_call, cxx_command, cxx_compiler, exe_name, extract_slice, sanitizer_flags
from chromium_test_stubs import STD_INCLUDES

SRC = (ZAN_DIR / "zan_invar_sidebar.cc").read_text()
rpc = extract_slice(SRC, '  if (method == "setPref")', '  if (method == "setSidebarWidth")')
set_side_rpc = extract_slice(SRC, '  if (method == "setSidebarSide")', '  if (method == "sidebarMotionSettled")')
side_fields = extract_slice(SRC, '  const bool right_side_active =', '  const int collapsed_rail_width =')
key = re.search(r'constexpr char kTopToolbarVisiblePref\[\] = "[^"]+";', SRC)

HARNESS = r"""
#include "zan_crash_config.h"
#include "zan_little_zan_policy.h"
#include "zan_rail_in_place_policy.h"
#include "zan_window_close_policy.h"
""" + STD_INCLUDES + r"""#include <fstream>
using std::string;
using zan::IsEffectiveTopToolbarVisible;
using zan::IsValidWindowCloseTabPolicyString;
using zan::kCollapsedIconRailPref;
using zan::kCrashReportingEnabledPref;
using zan::kLittleZanExternalLinks;
using zan::kSidebarSidePref;
using zan::kWindowCloseTabPolicyPref;
using zan::ParseSidebarSide;
using zan::ParseWindowCloseTabPolicy;
using zan::ShouldAcceptSetSidebarSide;
using zan::SidebarSide;
using zan::SidebarSideName;
using zan::WindowCloseTabPolicy;
using zan::WindowCloseTabPolicyToString;
namespace base { struct Value { template<class T> explicit Value(T) {} }; }
bool launch_hidden = true;
bool IsTopToolbarHiddenByDefault() { return launch_hidden; }

struct PrefService {
  string path;
  std::optional<bool> value;
  bool little_zan = false;
  bool crash_reporting = true;
  bool collapsed_rail = false;
  string sidebar_side = "left";
  string window_close_policy = "keep_all";
  std::map<void*, std::map<string, std::function<void()>>> observers;
  explicit PrefService(string path) : path(path) {
    bool saved;
    if (std::ifstream(path) >> saved) value = saved;
  }
  const void* FindPreference(const char* key) const {
    if (string(key) == kWindowCloseTabPolicyPref ||
        string(key) == kCrashReportingEnabledPref ||
        string(key) == kCollapsedIconRailPref ||
        string(key) == kSidebarSidePref) {
      return this;
    }
    return nullptr;
  }
  const bool* GetUserPrefValue(const char* key) const { assert(string(key) == "zan.top_toolbar_visible"); return value ? &*value : nullptr; }
  bool GetBoolean(const char* key) const {
    if (string(key) == kLittleZanExternalLinks) return little_zan;
    if (string(key) == "zan.crash_reporting_enabled") return crash_reporting;
    if (string(key) == kCollapsedIconRailPref) return collapsed_rail;
    return value.value_or(false);
  }
  string GetString(const char* key) const {
    if (string(key) == kWindowCloseTabPolicyPref) return window_close_policy;
    if (string(key) == kSidebarSidePref) return sidebar_side;
    return "";
  }
  void SetString(const char* key, const string& val) {
    if (string(key) == kSidebarSidePref) {
      sidebar_side = val;
    } else {
      assert(string(key) == kWindowCloseTabPolicyPref);
      window_close_policy = val;
    }
    for (auto& [id, callbacks] : observers) {
      auto it = callbacks.find(key);
      if (it != callbacks.end()) it->second();
    }
  }
  void SetBoolean(const char* key, bool visible) {
    if (string(key) == kLittleZanExternalLinks) {
      little_zan = visible;
    } else if (string(key) == "zan.crash_reporting_enabled") {
      crash_reporting = visible;
    } else {
      assert(string(key) == "zan.top_toolbar_visible");
      value = visible;
      std::ofstream(path) << visible;
    }
    for (auto& [id, callbacks] : observers) {
      auto it = callbacks.find(key);
      if (it != callbacks.end()) it->second();
    }
  }
};
struct BrowserProcessStub {
  PrefService local_state_pref{""};
  PrefService* local_state() { return &local_state_pref; }
};
BrowserProcessStub g_browser_process_instance;
BrowserProcessStub* g_browser_process = &g_browser_process_instance;
std::vector<bool> crash_reporting_applied;
bool next_crash_sentinel_ok = true;
bool ApplyCrashReportingPreference(bool enabled, bool /*force_sync*/ = false) {
  crash_reporting_applied.push_back(enabled);
  return next_crash_sentinel_ok;
}
int crash_reporting_synced = 0;
void SyncCrashReportingFromLocalState() { ++crash_reporting_synced; }
struct Profile {
  PrefService pref;
  bool regular = true;
  Profile* original = nullptr;
  bool IsRegularProfile() { return regular; }
  Profile* GetOriginalProfile() { return original ? original : this; }
  PrefService* GetPrefs() { return &pref; }
};
struct PrefChangeRegistrar {
  PrefService* service = nullptr;
  void Init(PrefService* s) { assert(!service); service = s; }
  void Reset() { if (service) service->observers.erase(this); service = nullptr; }
  ~PrefChangeRegistrar() { Reset(); }
  PrefService* prefs() const { return service; }
  void Add(const char* key, std::function<void()> cb) { service->observers[this][key] = cb; }
};
struct Browser {
  explicit Browser(Profile* p) : profile(p) {}
  Profile* profile;
  std::vector<bool> applied;
  bool showing_member = false;
  bool visible = !launch_hidden;
  bool fullscreen = false;
  std::optional<bool> preferred_visible;
  bool side_right = false;
  bool collapsed_rail = false;
  bool IsToolbarVisible() const { return visible && !fullscreen && !showing_member; }
  Profile* GetProfile() { return profile; }
  Profile* VisibleAddressOwner() { return IsToolbarVisible() ? profile : nullptr; }
};
bool IsTopToolbarHiddenForBrowser(Browser* b) { return !b->visible; }
void SetTopToolbarHiddenForBrowser(Browser* b, bool hidden) { b->applied.push_back(!hidden); b->visible = !hidden; }
void SetTopToolbarPreferredVisibleForBrowser(Browser* b, bool visible) { b->preferred_visible = visible; }
std::optional<bool> TopToolbarPreferredVisibleForBrowser(Browser* b) { return b ? b->preferred_visible : std::nullopt; }
bool SetTopToolbarVisible(Browser* b, bool visible) { b->applied.push_back(visible); b->visible = visible; return true; }
bool g_rail_in_place_dev = false;
bool IsRailInPlaceDevEnabled() { return g_rail_in_place_dev; }
void SetCollapsedIconRailPreferredForBrowser(Browser* b, bool enabled) { b->collapsed_rail = enabled; }
void SetSidebarSideRightPreferredForBrowser(Browser* b, bool right) { b->side_right = right; }
bool IsSidebarSideRightPreferredForBrowser(Browser* b) { return b && b->side_right; }
struct Snapshot : std::map<string, bool> {
  std::map<string, string> str_values;
  void Set(const char* key, bool value) { (*this)[key] = value; }
  void Set(const char* key, std::string_view value) { str_values[key] = string(value); }
  void Set(const char* key, const string& value) { str_values[key] = value; }
};
struct Params {
  bool value;
  string pref_key = kLittleZanExternalLinks;
  std::optional<string> str_value;
  const string* FindString(const char* k) const {
    if (string(k) == "key") return &pref_key;
    if (string(k) == "value" || string(k) == "side") return str_value ? &*str_value : nullptr;
    return nullptr;
  }
  std::optional<bool> FindBool(const char*) const { return value; }
};
template<class T> struct WeakFactory { T* self; T* GetWeakPtr() { return self; } };
namespace base {
template<class T> auto BindRepeating(void (T::*method)(), T* target) {
  return [=] { (target->*method)(); };
}
}
using BrowserWindowInterface = Browser;
// The auto-PiP one-shot migration rides the same binding (auto_pip_host_test.py
// exercises it); here it only has to reach every bound profile.
std::map<Profile*, int> auto_pip_ensured;
void EnsureAutoPipDefaultApplied(Profile* profile) { ++auto_pip_ensured[profile]; }
KEY
PROFILE_PREFS
class ZanInvarSidebar {
 public:
  explicit ZanInvarSidebar(Browser* b) : browser_(b), active_browser(b) {}
  struct ShellViewStub {
    bool host_cap = false;
    bool right_active = false;
    bool IsRailInPlaceHostCapEnabled() const { return host_cap; }
    bool IsRightSideActive() const { return right_active; }
  };
  ShellViewStub* shell_view_ = nullptr;
  Browser *browser_, *active_browser;
  PrefChangeRegistrar toolbar_pref_;
  PrefChangeRegistrar member_toolbar_pref_;
  PrefChangeRegistrar local_state_pref_;
  WeakFactory<ZanInvarSidebar> weak_factory_{this};
  bool attached_to_host_view_ = false;
  Snapshot delivered;
  int pushes = 0;
  Snapshot BuildSnapshot() const {
    Snapshot snap;
    Browser* host_bv = browser_;
    auto* prefs = TopToolbarPrefsFor(GetActiveBrowser()->GetProfile());
    auto* local_state = g_browser_process ? g_browser_process->local_state() : nullptr;
    TOOLBAR_FIELDS
    SIDE_FIELDS
    return snap;
  }
  void PushSnapshot() { ++pushes; delivered = BuildSnapshot(); }
  void ScheduleCoalescedSnapshot() { PushSnapshot(); }
  bool last_reply_ok = true;
  bool expect_reply_ok = true;
  void Reply(int, int, bool ok, base::Value) { last_reply_ok = ok; assert(ok == expect_reply_ok); }
  Browser* GetActiveBrowser() const { return active_browser; }
  void Start() { START_BINDING }
  void Switch(Profile* active_profile) { SWITCH_BINDING }
  void BindTopToolbarPreference(Profile*);
  void OnTopToolbarPreferenceChanged();
  void OnCrashReportingPrefChanged() { ScheduleCoalescedSnapshot(); }
  bool TopToolbarPreferredVisible(BrowserWindowInterface*) const;
  void ApplyTopToolbarPreference();
  void Set(bool visible, string method = "setTopToolbarVisible", string pref_key = kLittleZanExternalLinks) {
    Params params{visible, std::move(pref_key), std::nullopt};
    int reply_surface_id = 0, req_id = 1;
    RPC
  }
  void SetStringPref(string pref_key, string val) {
    string method = "setPref";
    Params params{false, std::move(pref_key), std::move(val)};
    int reply_surface_id = 0, req_id = 1;
    RPC
  }
  void SetSide(string side) {
    string method = "setSidebarSide";
    Params params{false, "", std::move(side)};
    int reply_surface_id = 0, req_id = 1;
    SET_SIDE_RPC
  }
  void RelayoutForCollapsedRail() {}
  void ApplyCollapsedIconRailPreference();
};
BINDING

int main(int argc, char** argv) {
  assert(argc == 3);
  string dir = argv[2];
  Profile a{PrefService(dir + "/A")}, b{PrefService(dir + "/B")};
  Browser host{&a}, second{&a}, other{&b};
  ZanInvarSidebar first(&host), peer(&second), separate(&other);
  first.Start();
  peer.Start();
  separate.Start();
  assert(auto_pip_ensured[&a] >= 2 && auto_pip_ensured[&b] >= 1);
  first.attached_to_host_view_ = peer.attached_to_host_view_ = true;
  if (string(argv[1]) == "save") {
    assert(!host.visible && !second.visible && !other.visible);
    assert(!first.BuildSnapshot().at("littleZanExternalLinks"));
    first.Set(true, "setPref");
    assert(peer.delivered.at("littleZanExternalLinks") && !host.visible && !second.visible);
    first.Set(true);
    Browser new_window{&a};
    ZanInvarSidebar opened(&new_window);
    opened.Start();
    assert(new_window.visible);
    assert(host.visible && first.delivered.at("topToolbarVisible"));
    assert(second.visible && peer.delivered.at("topToolbarVisible") && !other.visible);
    host.showing_member = true;  // The independent BrowserView ownership guard.
    assert(host.VisibleAddressOwner() == nullptr && first.TopToolbarPreferredVisible(first.active_browser));
    first.Set(false);
    separate.Set(true);
    first.active_browser = &other;
    const int before_switch = first.pushes;
    first.Switch(&b);
    assert(first.pushes == before_switch + 1);
    assert(first.delivered.at("topToolbarPreferredVisible") &&
           !first.delivered.at("topToolbarVisible") &&
           first.delivered.at("topToolbarRequiresOwnWindow"));
    assert(a.pref.observers.size() == 3 && b.pref.observers.size() == 2);
    assert(host.VisibleAddressOwner() == nullptr && other.VisibleAddressOwner() == &b);
    assert(!first.delivered.at("littleZanExternalLinks"));
    first.Set(true, "setPref");
    assert(first.delivered.at("littleZanExternalLinks") && b.pref.little_zan);
    first.Set(false, "setPref");
    assert(!first.delivered.at("littleZanExternalLinks") && a.pref.little_zan);
    const int before_member_change = first.pushes;
    first.Set(false);
    assert(first.pushes == before_member_change + 1);
    assert(!other.visible && !second.visible);
    first.Set(true);
    assert(host.VisibleAddressOwner() == nullptr && other.VisibleAddressOwner() == &b);
    // A peer edits A while A1 is showing B. Even without a sidebar callback on
    // rescue, the first host layout must see the current A setting.
    peer.Set(true);
    assert(host.visible && !host.IsToolbarVisible());
    const auto host_writes = host.applied;
    first.Set(false);
    assert(!other.visible && host.applied == host_writes);
    Profile c{PrefService(dir + "/C")};
    Browser third{&c};
    first.active_browser = &third;
    first.Switch(&c);
    assert(!first.delivered.at("topToolbarPreferredVisible") &&
           !first.delivered.at("topToolbarVisible") &&
           first.delivered.at("topToolbarRequiresOwnWindow"));
    assert(a.pref.observers.size() == 3 && b.pref.observers.size() == 1 &&
           c.pref.observers.size() == 1);
    const int after_c = first.pushes;
    separate.Set(true);
    assert(first.pushes == after_c);
    host.showing_member = false;
    assert(host.VisibleAddressOwner() == &a);
    first.active_browser = &host;
    first.Switch(&a);
    assert(first.delivered.at("topToolbarPreferredVisible") &&
           first.delivered.at("topToolbarVisible") &&
           !first.delivered.at("topToolbarRequiresOwnWindow"));
    assert(a.pref.observers.size() == 3 && b.pref.observers.size() == 1 &&
           c.pref.observers.empty());
    first.Set(true);
    assert(host.VisibleAddressOwner() == &a);
    host.fullscreen = true;
    auto fullscreen = first.BuildSnapshot();
    assert(!fullscreen.at("topToolbarRequiresOwnWindow") && fullscreen.at("topToolbarPreferredVisible"));
    assert(!fullscreen.at("topToolbarVisible"));
    first.Set(!fullscreen.at("topToolbarPreferredVisible"));
    host.fullscreen = false;
    assert(!host.IsToolbarVisible() && !first.BuildSnapshot().at("topToolbarPreferredVisible"));
    first.Set(true);
    separate.Set(false);
    {
      Browser transient_host{&a};
      ZanInvarSidebar transient(&transient_host);
      transient.Start();
      transient.active_browser = &other;
      transient.Switch(&b);
      assert(a.pref.observers.size() == 4 && b.pref.observers.size() == 2);
    }
    assert(a.pref.observers.size() == 3 && b.pref.observers.size() == 1 &&
           c.pref.observers.empty());
  } else {
    assert(host.visible && second.visible && !other.visible);
    launch_hidden = false;
    Browser fresh{&b};
    ZanInvarSidebar explicit_hidden(&fresh);
    explicit_hidden.Start();
    assert(!fresh.visible);
    Profile untouched{PrefService(dir + "/new")};
    Browser unset{&untouched};
    ZanInvarSidebar launch_default(&unset);
    launch_default.Start();
    assert(unset.visible);
    Profile private_profile{PrefService(dir + "/private"), false};
    Browser private_window{&private_profile};
    ZanInvarSidebar private_sidebar(&private_window);
    private_sidebar.Start();
    private_sidebar.Set(false);
    assert(!private_window.visible && !private_profile.pref.value.has_value());
    // Crash reporting is a Local State pref and must work from Incognito/Guest windows too.
    private_sidebar.Set(false, "setPref", kCrashReportingEnabledPref);
    assert(!g_browser_process->local_state()->GetBoolean(kCrashReportingEnabledPref));
    assert(!crash_reporting_applied.empty() && !crash_reporting_applied.back());
    assert(!first.delivered.at("crashReportingEnabled"));
    private_sidebar.Set(true, "setPref", kCrashReportingEnabledPref);
    assert(g_browser_process->local_state()->GetBoolean(kCrashReportingEnabledPref));
    assert(crash_reporting_applied.back());
    assert(first.delivered.at("crashReportingEnabled"));
    // If opt-out sentinel persistence fails while disabling, setPref must NOT silently reply ok=true.
    next_crash_sentinel_ok = false;
    private_sidebar.expect_reply_ok = false;
    private_sidebar.Set(false, "setPref", kCrashReportingEnabledPref);
    assert(!private_sidebar.last_reply_ok);
    assert(g_browser_process->local_state()->GetBoolean(kCrashReportingEnabledPref));
    next_crash_sentinel_ok = true;
    private_sidebar.expect_reply_ok = true;
    // Window close tab policy is a Local State string pref with strict allowlist.
    private_sidebar.SetStringPref(kWindowCloseTabPolicyPref, "keep_pinned");
    assert(g_browser_process->local_state()->GetString(kWindowCloseTabPolicyPref) == "keep_pinned");
    assert(first.delivered.str_values.at("windowCloseTabPolicy") == "keep_pinned");
    private_sidebar.SetStringPref(kWindowCloseTabPolicyPref, "clear_all");
    assert(g_browser_process->local_state()->GetString(kWindowCloseTabPolicyPref) == "clear_all");
    assert(first.delivered.str_values.at("windowCloseTabPolicy") == "clear_all");
    private_sidebar.expect_reply_ok = false;
    private_sidebar.SetStringPref(kWindowCloseTabPolicyPref, "bogus_value");
    assert(!private_sidebar.last_reply_ok);
    assert(g_browser_process->local_state()->GetString(kWindowCloseTabPolicyPref) == "clear_all");
    private_sidebar.expect_reply_ok = true;
    private_sidebar.SetStringPref(kWindowCloseTabPolicyPref, "keep_all");
    assert(first.delivered.str_values.at("windowCloseTabPolicy") == "keep_all");
    // P1-1, P2-1 (N12, N13), P2-3 (collapsed rail preserved), P2-4 (N15):
    // Unseeded Incognito/Guest window (NO hand-seeded preferred_visible):
    {
      Profile parent_regular{PrefService{""}};
      parent_regular.regular = true;
      parent_regular.pref.sidebar_side = "left";
      Profile incognito{PrefService{""}, /*regular=*/false, &parent_regular};
      Browser gw(&incognito);
      gw.visible = false;
      gw.collapsed_rail = true;  // local per-window collapsed rail choice
      assert(!gw.preferred_visible.has_value());
      ZanInvarSidebar::ShellViewStub cap_shell{.host_cap = true, .right_active = false};
      ZanInvarSidebar gs(&gw);
      gs.shell_view_ = &cap_shell;
      gs.attached_to_host_view_ = true;

      // N13: Incognito setSidebarSide("right") updates this window only and
      // does NOT mutate the regular parent profile's zan.sidebar_side.
      gs.SetSide("right");
      assert(gw.side_right && parent_regular.pref.sidebar_side == "left");
      // P1-1 (unseeded): switching right forces toolbar visible, and switching
      // back to left WITHOUT any manual setTopToolbarVisible call restores
      // hidden (must have captured pre-force visibility before forcing visible).
      assert(gw.visible);
      // N12: sidebarSidePref reports user choice ("right") even when active
      // side is "left" (e.g. fullscreen).
      auto snap_fs = gs.BuildSnapshot();
      assert(snap_fs.str_values.at("sidebarSide") == "left" &&
             snap_fs.str_values.at("sidebarSidePref") == "right");
      gs.SetSide("left");
      assert(!gw.side_right && !gw.visible);
      // N14: explicit setTopToolbarVisible(true) updates the per-window choice
      // so right -> left keeps the toolbar visible (not stale false from above).
      gs.Set(true);
      assert(gw.visible);
      gs.SetSide("right");
      assert(gw.visible);
      gs.SetSide("left");
      assert(gw.visible);
      // P2-4 (N15): manually hiding top toolbar while on right still keeps it
      // forced visible, then switching to left restores hidden.
      gs.SetSide("right");
      assert(gw.visible);
      gs.Set(false);
      assert(gw.visible);
      gs.SetSide("left");
      assert(!gw.side_right && !gw.visible);
      // P2-3 second half: re-applying prefs (e.g. main profile side change or
      // sidebar re-mount) must NOT reset Incognito's local collapsed_rail.
      parent_regular.pref.collapsed_rail = false;
      gs.ApplyCollapsedIconRailPreference();
      assert(gw.collapsed_rail);
    }
    // Shell failure uses only the existing per-window fallback.
    SetTopToolbarVisible(&other, true);
    assert(!b.pref.GetBoolean("zan.top_toolbar_visible"));
  }
}
"""
def method(name):
    return re.search(r"(?:void|bool) ZanInvarSidebar::" + name + r"\([^)]*\)(?: const)? \{.*?\n}\n", SRC, re.S).group()


methods = [method(name) for name in ("BindTopToolbarPreference", "TopToolbarPreferredVisible", "ApplyTopToolbarPreference", "OnTopToolbarPreferenceChanged", "ApplyCollapsedIconRailPreference")]

# Exercise the actual regular-window startup and Profile switch bindings.
def bind_call(begin, end):
    section = SRC[SRC.index(begin):SRC.index(end, SRC.index(begin))]
    return re.search(r"BindTopToolbarPreference\([^;]+;", section).group()


start = bind_call("bool ZanInvarSidebar::Init()", "bool ZanInvarSidebar::OnAddedToWidget()")
# Include the notification from the actual switch entry. Binding alone does
# not deliver the new profile's fields to an already-open Settings panel.
switch_method = method("OnActiveProfileChanged")
switch = switch_method[switch_method.index("  BindTopToolbarPreference("):switch_method.rindex("}")]
toolbar_fields = ("littleZanExternalLinks", "crashReportingEnabled", "windowCloseTabPolicy", "topToolbarVisible", "topToolbarPreferredVisible", "topToolbarRequiresOwnWindow")
fields = "\n".join(
    re.search(rf'^  snap\.Set\("{field}",[^;]+;', SRC, re.M).group()
    for field in toolbar_fields
)
helper = re.search(r"PrefService\* TopToolbarPrefsFor\(Profile\* profile\) \{.*?\n\}", SRC, re.S).group()
side_helper = re.search(r"PrefService\* SidebarSidePrefsFor\(Profile\* profile\) \{.*?\n\}", SRC, re.S).group()
code = (HARNESS.replace("PROFILE_PREFS", helper + "\n" + side_helper).replace("TOOLBAR_FIELDS", fields).replace("SIDE_FIELDS", side_fields).replace("START_BINDING", start).replace("SWITCH_BINDING", switch)
        .replace("KEY", key.group()).replace("SET_SIDE_RPC", set_side_rpc).replace("RPC", rpc).replace("BINDING", "\n".join(methods)))
with TemporaryDirectory() as directory:
    work = Path(directory)
    src = work / "toolbar.cc"
    exe = work / exe_name("toolbar")
    src.write_text(code)
    flags = ["-std=c++20", "-Wall", "-Wextra", "-Werror", *sanitizer_flags()]
    cas_check_call([*cxx_command(cxx_compiler()), *flags, "-I", str(ZAN_DIR.parents[3]), "-I", str(ZAN_DIR), str(src), "-o", str(exe)], exe, work=work)
    for phase in ("save", "restore"):
        subprocess.run([str(exe), phase, directory], check=True)
print("TOOLBAR_PREFERENCE_PASS two_processes same_profile active_member private fallback")
