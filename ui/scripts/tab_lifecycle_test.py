#!/usr/bin/env python3
"""Run the native createTab dispatch against a recording tab strip."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[2]
SIDEBAR = ROOT / "engine/overlay/chrome/browser/ui/zan/zan_invar_sidebar.cc"
source = SIDEBAR.read_text()
begin = source.index('  if (method == "createTab") {')
end = source.index('    Reply(', begin)
dispatch = source[begin:end]
program = r"""
#include <cassert>
#include <string>
#include <vector>
struct GURL {
  std::string spec;
  GURL() = default;
  GURL(std::string s) : spec(std::move(s)) {}
  bool is_valid() const { return !spec.empty(); }
  bool empty() const { return spec.empty(); }
  bool operator==(const char* rhs) const { return spec == rhs; }
};
struct Strip {
  int pinned;
  int IndexOfFirstNonPinnedTab() const { return pinned; }
};
struct Browser {
  Strip strip;
  int GetProfile() { return 1; }
  Strip* GetTabStripModel() { return &strip; }
};
struct Params {
  std::string value;
  const std::string* FindString(const char*) { return &value; }
};
struct Navigation { GURL url; };
Navigation ResolveNavUrl(int, const std::string& value) { return {GURL(value)}; }
struct Call { Browser* window; GURL url; int position; bool active; };
std::vector<Call> calls;
std::vector<std::string> shortcuts;
struct ShellView {
  void HandleBrowserShortcut(const char* action) { shortcuts.emplace_back(action); }
};
ShellView g_shell_view;
ShellView* shell_view_ = &g_shell_view;
namespace chrome {
void AddTabAt(Browser* window, const GURL& url, int position, bool active) {
  calls.push_back({window, url, position, active});
}
void ExecuteCommand(Browser* window, int) { AddTabAt(window, {}, -1, true); }
}
struct ScopedBypassShortcutIntercept { ScopedBypassShortcutIntercept() {} };
constexpr int IDC_NEW_TAB = 1;
void Invoke(Browser* active_browser, Params params) {
  auto* model = active_browser->GetTabStripModel();
  (void)model;
  std::string method = "createTab";
""" + dispatch + r"""
  }
}
int main() {
  Browser first{{2}}, second{{0}};
  Invoke(&first, {"https://example.test/"});
  Invoke(&second, {""});
  assert(calls.size() == 1);
  assert(calls[0].window == &first && calls[0].position == 2);
  assert(calls[0].active && calls[0].url == "https://example.test/");
  assert(shortcuts.size() == 1 && shortcuts[0] == "new_tab");
}
"""
with tempfile.TemporaryDirectory() as tmp:
    src = Path(tmp, "tab_lifecycle.cc")
    exe = Path(tmp, "tab_lifecycle.exe")
    src.write_text(program)
    compiler = os.environ.get("CXX", "clang++")
    subprocess.run([compiler, "-std=c++20", str(src), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print("PASS: new-tab dispatch uses the target window's first non-pinned slot")

# Compile the production window policy with tab handles, navigation state and
# recorded close requests. The native model owns the post-removal index shift.
tabs_dir = ROOT / "engine/overlay/chrome/browser/ui/tabs"
def without_local_includes(path):
    return "\n".join(line for line in path.read_text().splitlines()
                     if not line.startswith('#include "'))

preamble = r"""
#include <algorithm>
#include <cassert>
#include <compare>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace base {
template<class T> using span = std::span<T>;
template<class T> struct WeakPtr { T* value=nullptr; T* get() const { return value; } };
template<class T> struct AutoReset {
  T* dest;
  T old;
  AutoReset(T* d, T v) : dest(d), old(std::exchange(*d, std::move(v))) {}
  ~AutoReset() { *dest = std::move(old); }
};
}
class BrowserWindowInterface;
class TabStripModel;
namespace content { struct WebContents; }
namespace tabs {
struct TabInterface;
struct TabHandle {
  TabInterface* p;
  auto operator<=>(const TabHandle&) const = default;
  TabInterface* Get() const { return p; }
};
}
"""

model = r"""
enum TabCloseTypes { CLOSE_USER_GESTURE = 1, CLOSE_CREATE_HISTORICAL_TAB = 2 };
namespace mojom { enum class LifecycleUnitDiscardReason { EXTERNAL, PROACTIVE }; }
namespace content {
struct NavigationController {
  bool history = false, pending = false;
  bool CanGoBack() const { return history; }
  bool NeedsReload() const { return pending; }
};
struct WebContents {
  tabs::TabInterface* tab;
  NavigationController nav;
  std::string space;
  bool destroyed = false, discarded = false, placeholder = false;
  mojom::LifecycleUnitDiscardReason reason = mojom::LifecycleUnitDiscardReason::PROACTIVE;
  base::WeakPtr<WebContents> GetWeakPtr() { return {this}; }
  bool WasDiscarded() const { return discarded; }
  bool IsBeingDestroyed() const { return destroyed; }
  auto& GetController() { return nav; }
};
}
namespace tabs {
struct TabInterface {
  BrowserWindowInterface* browser;
  content::WebContents wc{this, {}, {}};
  int last = 0, group = 0;
  bool pinned = false, collapsed = false;
  TabHandle GetHandle() const { return {const_cast<TabInterface*>(this)}; }
  bool IsPinned() const { return pinned; }
  int GetLastActiveTime() const { return last; }
  auto* GetBrowserWindowInterface() const { return browser; }
  auto* GetContents() { return &wc; }
  static TabInterface* GetFromContents(content::WebContents* wc) { return wc->tab; }
  static TabInterface* MaybeGetFromContents(content::WebContents* wc) { return wc->tab; }
};
struct TabStripModelSelectionState {
  static bool IsTabValidInFocusedGroup(TabInterface* t, std::optional<int> f) {
    return t->pinned || t->group == *f;
  }
};
}
struct TabStripSelectionChange {
  tabs::TabInterface* old_tab;
  tabs::TabInterface* new_tab;
  bool active_tab_changed() const { return old_tab != new_tab; }
};
class TabStripModelChange {
 public:
  enum Type { kRemoved, kOther };
  struct Removed { tabs::TabInterface* tab; };
  std::vector<Removed> contents;
  Type type() const { return contents.empty() ? kOther : kRemoved; }
  const auto* GetRemove() const { return this; }
};
class BrowserWindowInterface {
 public:
  enum Type { TYPE_NORMAL, TYPE_APP };
  Type GetType() const { return TYPE_NORMAL; }
  TabStripModel* strip;
  std::string space = "Work";
  auto* GetTabStripModel() { return strip; }
  auto* GetBrowserWindowInterface() { return this; }
};
class TabStripModel {
 public:
  static constexpr int kNoTab = -1;
  BrowserWindowInterface browser{this};
  std::vector<tabs::TabInterface*> tabs;
  int active = 0;
  std::optional<int> focus;
  std::vector<std::pair<tabs::TabHandle,int>> closes;
  zan::TabLifecycle lifecycle;
  int GetIndexOfWebContents(content::WebContents* wc) const {
    for (int i = 0; i < count(); ++i) if (&tabs[i]->wc == wc) return i;
    return -1;
  }
  int count() const { return static_cast<int>(tabs.size()); }
  int active_index() const { return active; }
  auto GetFocusedGroup() const { return focus; }
  bool ContainsIndex(int i) const { return i >= 0 && i < count(); }
  int GetIndexOfTab(tabs::TabHandle h) const { return GetIndexOfWebContents(&h.Get()->wc); }
  bool ContainsTab(tabs::TabHandle h) const { return ContainsIndex(GetIndexOfTab(h)); }
  auto* GetTabAtIndex(int i) const { return tabs.at(i); }
  auto* GetActiveTab() const { return GetTabAtIndex(active); }
  bool IsTabCollapsed(int i) const { return tabs[i]->collapsed; }
  int IndexOfFirstNonPinnedTab() const {
    return std::find_if(tabs.begin(), tabs.end(), [](auto* t){return !t->pinned;}) - tabs.begin();
  }
  auto* delegate() const { return const_cast<BrowserWindowInterface*>(&browser); }
  void CloseTab(tabs::TabHandle h, int flags) { closes.emplace_back(h, flags); }
  auto& zan_lifecycle() { return lifecycle; }
};
namespace memory_saver {
auto GetDiscardReason(content::WebContents* wc) { return wc->reason; }
}
namespace zan {
bool shell_enabled = true;
bool IsShellEnabled() { return shell_enabled; }
bool IsEmptyPlaceholderTab(const content::WebContents* tab) { return tab->placeholder; }
auto WindowSpace(BrowserWindowInterface* b) { return b->space; }
bool IsTabInWindowSpace(content::WebContents* wc, const std::string& s) {
  return wc->space.empty() || s.empty() || wc->space == s;
}
}
"""
peek = (SIDEBAR.parent / "zan_peek_widget.cc").read_text()
begin = peek.index("  nav_params.FillNavigateParamsFromOpenURLParams(params);")
end = peek.index("  base::WeakPtr<content::NavigationHandle> handle", begin)
peek_source = r"""
struct PeekNavigation {
  content::WebContents* source_contents = nullptr;
  int initiator = 0;
  void FillNavigateParamsFromOpenURLParams(int params) { initiator = params; }
};
PeekNavigation BuildPeekNavigation(content::WebContents* source) {
  constexpr int params = 42;
  PeekNavigation nav_params;
""" + peek[begin:end] + r"""
  return nav_params;
}
"""

cases = r"""
void CheckBackgroundCreationDoesNotCountAsAVisit() {
  TabStripModel strip;
  tabs::TabInterface a{&strip.browser}, b{&strip.browser}, c{&strip.browser};
  auto& policy = strip.zan_lifecycle();
  strip.tabs = {&a, &c};
  a.last = 10;
  b.last = 20;  // M160 assigns this even for a newly created background tab.
  const int slot = policy.OpenRelated(strip, &a.wc, &b, false);
  strip.tabs.insert(strip.tabs.begin() + slot, &b);
  policy.OnChange({}, {&a, &a});
  strip.active = 2;
  c.last = 30;
  policy.OnChange({}, {&a, &c});
  assert(policy.AfterClosing(strip, 2) == 0);

  // B can become most recent, but only after it actually gets the foreground.
  strip.active = 1;
  policy.OnChange({}, {&c, &b});
  strip.active = 2;
  policy.OnChange({}, {&b, &c});
  assert(policy.AfterClosing(strip, 2) == 1);
}

void CheckPromotedPreview() {
  TabStripModel strip;
  tabs::TabInterface parent{&strip.browser}, preview{&strip.browser},
      neighbor{&strip.browser}, child{&strip.browser};
  strip.tabs = {&parent, &neighbor};
  auto& policy = strip.zan_lifecycle();
  policy.RememberPreview(&preview.wc, &parent);
  auto navigation = BuildPeekNavigation(&preview.wc);
  assert(navigation.source_contents == &preview.wc && navigation.initiator == 42);
  assert(policy.LinkSource(strip, navigation.source_contents) == &parent.wc);

  // PromoteToTab transfers this WebContents into the strip.
  strip.tabs.insert(strip.tabs.begin() + 1, &preview);
  strip.active = 1;
  policy.OnChange({}, {&parent, &preview});
  auto* source = policy.LinkSource(strip, &preview.wc);
  assert(source == &preview.wc);
  const int index = policy.OpenRelated(strip, source, &child, true);
  assert(index == 2);
  strip.tabs.insert(strip.tabs.begin() + index, &child);
  strip.active = index;
  policy.OnChange({}, {&preview, &child});
  parent.last = 100;
  assert(policy.AfterClosing(strip, index) == 1);
}

int main() {
  CheckBackgroundCreationDoesNotCountAsAVisit();
  CheckPromotedPreview();
  TabStripModel a, b;
  tabs::TabInterface pinned{&a.browser}, parent{&a.browser}, other{&a.browser},
      child{&a.browser}, later{&a.browser}, foreign{&b.browser};
  pinned.pinned = true;
  a.tabs = {&pinned,&parent,&other}; a.active = 1;
  b.tabs = {&foreign};
  auto& policy = a.zan_lifecycle();
  content::WebContents preview{nullptr, {}, {}};
  policy.RememberPreview(&preview,&parent);
  assert(policy.LinkSource(a,&preview) == &parent.wc);
  assert(policy.LinkSource(b,&preview) == nullptr);
  assert(policy.LinkSource(a,&other.wc) == &other.wc);
  assert(policy.OpenRelated(a, &foreign.wc, &child, true) == -1);
  assert(policy.OpenRelated(a, &parent.wc, &child, false) == 2);
  a.tabs.insert(a.tabs.begin()+2,&child);
  assert(policy.OpenRelated(a, &parent.wc, &later, true) == 3);
  a.tabs.insert(a.tabs.begin()+3,&later); a.active = 3;
  policy.OnChange({}, {&parent,&later});
  other.last = 200;
  assert(policy.AfterClosing(a,3) == 1);  // owner outranks the newer neighbor.
  assert(!policy.AfterClosing(a,2));  // closing a background tab.
  parent.wc.placeholder = true;
  assert(policy.AfterClosing(a,3) == 3);
  parent.wc.placeholder = false;
  later.wc.placeholder = true;
  assert(!policy.AfterClosing(a,3));
  assert(zan::TabLifecycle::BackWithoutHistory(&later.wc,true) == false);
  later.wc.placeholder = false;
  assert(zan::TabLifecycle::BackWithoutHistory(&later.wc,false) == true);
  assert(a.closes.empty());
  later.wc.nav.history = true;
  assert(zan::TabLifecycle::BackWithoutHistory(&later.wc,true) == false);
  later.wc.nav.history = false; later.pinned = true;
  assert(zan::TabLifecycle::BackWithoutHistory(&later.wc,true) == false);
  later.pinned = false;
  assert(zan::TabLifecycle::BackWithoutHistory(&later.wc,true) == true);
  assert(a.closes.size() == 1 && a.closes[0].first == later.GetHandle() &&
         a.closes[0].second == (CLOSE_USER_GESTURE|CLOSE_CREATE_HISTORICAL_TAB));
  assert(b.closes.empty());
  policy.OnChange({}, {&later,&other}); a.active = 4;
  assert(zan::TabLifecycle::BackWithoutHistory(&other.wc,false) == false);
  a.active = 2;
  policy.OnChange({}, {&other, &child});
  assert(zan::TabLifecycle::BackWithoutHistory(&child.wc,false) == false);
  assert(policy.AfterClosing(a,2) == 3);  // MRU on the right shifts down.
  other.wc.space = "Home";
  // Establish the visit order used below through actual selection changes.
  a.active = 1; policy.OnChange({}, {&child, &parent});
  a.active = 0; policy.OnChange({}, {&parent, &pinned});
  a.active = 2; policy.OnChange({}, {&pinned, &child});
  assert(policy.AfterClosing(a,2) == 0);
  pinned.wc.nav.pending = true;
  assert(policy.AfterClosing(a,2) == 1);
  pinned.wc.nav.pending = false;
  pinned.wc.discarded = true;
  pinned.wc.reason = mojom::LifecycleUnitDiscardReason::EXTERNAL;
  assert(policy.AfterClosing(a,2) == 1);
  pinned.wc.reason = mojom::LifecycleUnitDiscardReason::PROACTIVE;
  assert(policy.AfterClosing(a,2) == 0);
  content::WebContents* batch[] = {&pinned.wc, &child.wc};
  {
    auto exclude = policy.ClosingBatch(batch);
    assert(policy.AfterClosing(a,2) == 1);
  }
  assert(policy.AfterClosing(a,2) == 0);
  // Moving a tab out and back loses its visit history in this strip.
  a.tabs.erase(a.tabs.begin()); a.active = 1;
  policy.OnChange({{{&pinned}}}, {&child, &child});
  a.tabs.insert(a.tabs.begin(), &pinned); a.active = 2;
  policy.OnChange({}, {&child, &child});
  pinned.last = 1000;
  assert(policy.AfterClosing(a,2) == 1);
  parent.collapsed = true; pinned.wc.destroyed = true;
  assert(policy.AfterClosing(a,2) == 2);  // remaining index 3 (later).
  parent.collapsed = false; pinned.wc.destroyed = false;
  assert(policy.OpenRelated(a,&pinned.wc,&child,false) == 1);
  assert(zan::TabLifecycle::BackWithoutHistory(&child.wc,false) == true);
  policy.OnChange({{{&pinned}}}, {&child,&child});  // parent moves out and back.
  assert(zan::TabLifecycle::BackWithoutHistory(&child.wc,false) == false);
  a.tabs={&child}; a.active=0; assert(!policy.AfterClosing(a,0));
  zan::shell_enabled = false;
  assert(!zan::TabLifecycle::BackWithoutHistory(&child.wc,true).has_value());
}
"""
with tempfile.TemporaryDirectory() as tmp:
    src = Path(tmp, "window_policy.cc")
    exe = Path(tmp, "window_policy.exe")
    src.write_text("#include <utility>\n" + preamble +
                   without_local_includes(tabs_dir / "zan_tab_lifecycle.h") +
                   model + without_local_includes(tabs_dir / "zan_tab_lifecycle.cc") + peek_source + cases)
    flags = ["-std=c++20", "-Wall", "-Wextra", "-Werror"]
    if sys.platform != "win32":
        flags += ["-fsanitize=address,undefined"]
    subprocess.run([compiler, *flags, str(src), "-o", str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
print("PASS: window-local link order, owner lifetime, MRU and recorded back-close calls")
