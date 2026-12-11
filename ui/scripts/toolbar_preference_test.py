#!/usr/bin/env python3
"""Run the sidebar preference binding and RPC across windows and mock process restarts."""
import os
from pathlib import Path
import re
import subprocess
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[2]
SRC = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_invar_sidebar.cc").read_text()
rpc = SRC[SRC.index('  if (method == "setTopToolbarVisible")'):SRC.index('  if (method == "setSidebarWidth")')]
key = re.search(r'constexpr char kTopToolbarVisiblePref\[\] = "[^"]+";', SRC)

HARNESS = r"""
#include <cassert>
#include <fstream>
#include <functional>
#include <map>
#include <optional>
#include <string>
using std::string;
namespace base { struct Value { template<class T> explicit Value(T) {} }; }
bool launch_hidden = true;
bool IsTopToolbarHiddenByDefault() { return launch_hidden; }

struct PrefService {
  string path;
  std::optional<bool> value;
  std::map<void*, std::function<void()>> observers;
  explicit PrefService(string path) : path(path) {
    bool saved;
    if (std::ifstream(path) >> saved) value = saved;
  }
  const bool* GetUserPrefValue(const char* key) const { assert(string(key) == "zan.top_toolbar_visible"); return value ? &*value : nullptr; }
  bool GetBoolean(const char*) const { return value.value_or(false); }
  void SetBoolean(const char* key, bool visible) {
    assert(string(key) == "zan.top_toolbar_visible");
    value = visible;
    std::ofstream(path) << visible;
    for (auto& [id, cb] : observers) cb();
  }
};
struct Profile {
  PrefService pref;
  bool regular = true;
  bool IsRegularProfile() { return regular; }
  PrefService* GetPrefs() { return &pref; }
};
struct PrefChangeRegistrar {
  PrefService* service = nullptr;
  void Init(PrefService* s) { assert(!service); service = s; }
  void Reset() { if (service) service->observers.erase(this); service = nullptr; }
  ~PrefChangeRegistrar() { Reset(); }
  PrefService* prefs() const { return service; }
  void Add(const char*, std::function<void()> cb) { service->observers[this] = cb; }
};
struct Browser {
  Profile* profile;
  bool visible = !launch_hidden;
  bool fullscreen = false;
  bool IsToolbarVisible() const { return visible && !fullscreen; }
  Profile* GetProfile() { return profile; }
  Profile* VisibleAddressOwner() { return IsToolbarVisible() ? profile : nullptr; }
};
bool IsTopToolbarHiddenForBrowser(Browser* b) { return !b->visible; }
void SetTopToolbarHiddenForBrowser(Browser* b, bool hidden) { b->visible = !hidden; }
bool SetTopToolbarVisible(Browser* b, bool visible) { b->visible = visible; return true; }
struct Snapshot : std::map<string, bool> {
  void Set(const char* key, bool value) { (*this)[key] = value; }
};
struct Params { bool value; std::optional<bool> FindBool(const char*) { return value; } };
template<class T> struct WeakFactory { T* self; T* GetWeakPtr() { return self; } };
namespace base {
template<class T> auto BindRepeating(void (T::*method)(), T* target) {
  return [=] { (target->*method)(); };
}
}
using BrowserWindowInterface = Browser;
KEY
PROFILE_PREFS
class ZanInvarSidebar {
 public:
  explicit ZanInvarSidebar(Browser* b) : browser_(b), active_browser(b) {}
  Browser *browser_, *active_browser;
  PrefChangeRegistrar toolbar_pref_;
  WeakFactory<ZanInvarSidebar> weak_factory_{this};
  bool attached_to_host_view_ = false;
  bool delivered = false;
  int pushes = 0;
  Snapshot BuildSnapshot() const {
    Snapshot snap;
    Browser* host_bv = browser_;
    TOOLBAR_FIELDS
    return snap;
  }
  void PushSnapshot() { ++pushes; delivered = BuildSnapshot().at("topToolbarVisible"); }
  void Reply(int, int, bool ok, base::Value) { assert(ok); }
  Browser* GetActiveBrowser() const { return active_browser; }
  void Start() { START_BINDING }
  void Switch(Profile* active_profile) { SWITCH_BINDING }
  void BindTopToolbarPreference(Profile*);
  void OnTopToolbarPreferenceChanged();
  bool TopToolbarPreferredVisible() const;
  void ApplyTopToolbarPreference();
  void Set(bool visible) {
    Params params{visible};
    string method = "setTopToolbarVisible";
    int reply_surface_id = 0, req_id = 1;
    RPC
  }
};
BINDING

// The host must relinquish its omnibox before Show/Activate can expose a member.
void BeforePresentMember(Browser* host_) {
  BEFORE_PRESENT
}

int main(int argc, char** argv) {
  assert(argc == 3);
  string dir = argv[2];
  Profile a{PrefService(dir + "/A")}, b{PrefService(dir + "/B")};
  Browser host{&a}, second{&a}, other{&b};
  ZanInvarSidebar first(&host), peer(&second), separate(&other);
  first.Start();
  peer.Start();
  separate.Start();
  first.attached_to_host_view_ = peer.attached_to_host_view_ = true;
  if (string(argv[1]) == "save") {
    assert(!host.visible && !second.visible && !other.visible);
    first.Set(true);
    Browser new_window{&a};
    ZanInvarSidebar opened(&new_window);
    opened.Start();
    assert(new_window.visible);
    assert(host.visible && first.delivered);
    assert(second.visible && peer.delivered && !other.visible);
    BeforePresentMember(&host);
    assert(host.VisibleAddressOwner() == nullptr && first.TopToolbarPreferredVisible());
    first.Set(false);
    separate.Set(true);
    first.active_browser = &other;
    first.Switch(&b);
    assert(host.VisibleAddressOwner() == nullptr && other.VisibleAddressOwner() == &b);
    auto member = first.BuildSnapshot();
    assert(member.at("topToolbarRequiresOwnWindow") && member.at("topToolbarPreferredVisible"));
    assert(!member.at("topToolbarVisible"));
    const int before_member_change = first.pushes;
    first.Set(false);
    assert(first.pushes == before_member_change + 1);
    assert(!other.visible && !second.visible);
    first.Set(true);
    assert(host.VisibleAddressOwner() == nullptr && other.VisibleAddressOwner() == &b);
    first.active_browser = &host;
    first.Switch(&a);
    assert(host.VisibleAddressOwner() == nullptr);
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
    // Shell failure uses only the existing per-window fallback.
    SetTopToolbarVisible(&other, true);
    assert(!b.pref.GetBoolean("zan.top_toolbar_visible"));
  }
}
"""
def method(name):
    return re.search(r"(?:void|bool) ZanInvarSidebar::" + name + r"\([^)]*\)(?: const)? \{.*?\n}\n", SRC, re.S).group()


methods = [method(name) for name in ("BindTopToolbarPreference", "TopToolbarPreferredVisible", "ApplyTopToolbarPreference", "OnTopToolbarPreferenceChanged")]

# Exercise the actual regular-window startup and Profile switch bindings.
def bind_call(begin, end):
    section = SRC[SRC.index(begin):SRC.index(end, SRC.index(begin))]
    return re.search(r"BindTopToolbarPreference\([^;]+;", section).group()


start = bind_call("bool ZanInvarSidebar::Init()", "bool ZanInvarSidebar::OnAddedToWidget()")
switch = bind_call("void ZanInvarSidebar::OnActiveProfileChanged(", "bool ZanInvarSidebar::Init()")
fields = SRC[SRC.index('  snap.Set("topToolbarVisible"'):SRC.index('  snap.Set("sidebarWidth"')]
helper = re.search(r"PrefService\* TopToolbarPrefsFor\(Profile\* profile\) \{.*?\n}", SRC, re.S).group()
group = (ROOT / "engine/overlay/chrome/browser/ui/zan/zan_window_group.cc").read_text()
present = group.split("  active_profile_ = target_profile;\n", 2)[2].split("  if (views::Widget* mw = WidgetForBrowser(member))", 1)[0]
code = (HARNESS.replace("BEFORE_PRESENT", present).replace("PROFILE_PREFS", helper).replace("TOOLBAR_FIELDS", fields).replace("START_BINDING", start).replace("SWITCH_BINDING", switch)
        .replace("KEY", key.group()).replace("RPC", rpc).replace("BINDING", "\n".join(methods)))
with TemporaryDirectory() as directory:
    work = Path(directory)
    src = work / "toolbar.cc"
    exe = work / ("toolbar.exe" if os.name == "nt" else "toolbar")
    src.write_text(code)
    flags = ["-std=c++20", "-Wall", "-Wextra", "-Werror"]
    if os.name != "nt":
        flags += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    subprocess.run([os.environ.get("CXX", "clang++"), *flags, str(src), "-o", str(exe)], check=True)
    for phase in ("save", "restore"):
        subprocess.run([str(exe), phase, directory], check=True)
print("TOOLBAR_PREFERENCE_PASS two_processes same_profile active_member private fallback")
