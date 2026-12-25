#!/usr/bin/env python3
"""Run the native createTab dispatch against a recording tab strip."""
from cpp_host_harness import OVERLAY_DIR, ZAN_DIR, compile_and_run, extract_slice
from chromium_test_stubs import STD_INCLUDES

SIDEBAR = ZAN_DIR / "zan_invar_sidebar.cc"
source = SIDEBAR.read_text()
dispatch = extract_slice(source, '  if (method == "createTab") {', '    if (self) {')
program = r"""
#include <cassert>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
struct GURL {
  std::string s;
  GURL() = default;
  GURL(std::string v) : s(std::move(v)) {}
  const std::string& spec() const { return s; }
  bool is_valid() const { return !s.empty(); }
  bool empty() const { return s.empty(); }
  bool operator==(const char* rhs) const { return s == rhs; }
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
  const std::string* FindString(const char* key) {
    return std::string_view(key) == "url" ? &value : nullptr;
  }
  std::optional<bool> FindBool(const char*) { return std::nullopt; }
};
enum class OpenPinnedResult { kOpened, kFailed, kDetached };
OpenPinnedResult OpenPinnedTabInPlace(Browser*, Strip*, const std::string&, const Params&) {
  return OpenPinnedResult::kOpened;
}
struct BaseValue { BaseValue(const char*) {} BaseValue(bool) {} };
namespace base { using Value = BaseValue; }
int reply_surface_id = 0;
uint64_t req_id = 0;
struct SelfStub {
  void Reply(int, uint64_t, bool, base::Value) {}
};
struct WeakSelf {
  SelfStub stub;
  explicit operator bool() const { return true; }
  SelfStub* operator->() { return &stub; }
};
struct WeakFactory2 {
  WeakSelf GetWeakPtr() { return {}; }
};
struct Navigation { GURL url; };
Navigation ResolveNavUrl(int, const std::string& value, const std::string& engine) {
  assert(engine == "own");  // The Space's engine goes with what is typed.
  return {GURL(value)};
}
std::string ActiveSpaceSearchEngine() { return "own"; }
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
  WeakFactory2 weak_factory_;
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
compile_and_run(
    program,
    "tab_lifecycle",
    include_overlay=False,
    sanitize=False,
    extra_flags=["-Wno-unused-const-variable"],
)
print("PASS: new-tab dispatch uses the target window's first non-pinned slot")

# Compile the production window policy with tab handles, navigation state and
# recorded close requests. The native model owns the post-removal index shift.
tabs_dir = OVERLAY_DIR / "chrome/browser/ui/tabs"
def without_local_includes(path):
    return "\n".join(line for line in path.read_text().splitlines()
                     if not line.startswith('#include "'))

preamble = STD_INCLUDES + r"""#include <compare>
#include <span>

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
  std::optional<int> last_close_next;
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
  int GetIndexOfTab(tabs::TabInterface* t) const { return t ? GetIndexOfWebContents(&t->wc) : kNoTab; }
  bool ContainsTab(tabs::TabHandle h) const { return ContainsIndex(GetIndexOfTab(h)); }
  auto* GetTabAtIndex(int i) const { return tabs.at(i); }
  auto* GetActiveTab() const { return GetTabAtIndex(active); }
  bool IsTabCollapsed(int i) const { return tabs[i]->collapsed; }
  int IndexOfFirstNonPinnedTab() const {
    return std::find_if(tabs.begin(), tabs.end(), [](auto* t){return !t->pinned;}) - tabs.begin();
  }
  auto* delegate() const { return const_cast<BrowserWindowInterface*>(&browser); }
  void CloseTab(tabs::TabHandle h, int flags) { closes.emplace_back(h, flags); }
  void CloseWebContentsAt(int i, int flags) {
    last_close_next = lifecycle.AfterClosing(*this, i);
    closes.emplace_back(tabs.at(i)->GetHandle(), flags);
  }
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
  // PreviousTabIndex (used by pinned unload fallback) ignores background creation.
  assert(policy.PreviousTabIndex(strip) == 0);
  // Closing an unrelated active tab picks the adjacent UP neighbor (b), not a.
  assert(policy.AfterClosing(strip, 2) == 1);

  // B becomes PreviousTabIndex only after it actually gets the foreground.
  strip.active = 1;
  policy.OnChange({}, {&c, &b});
  strip.active = 2;
  policy.OnChange({}, {&b, &c});
  assert(policy.PreviousTabIndex(strip) == 1);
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
  assert(policy.AfterClosing(a,3) == 2);  // falls back spatially up to child.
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
  assert(policy.AfterClosing(a,2) == 1);  // adjacent UP (parent), not previous tab (other).
  other.wc.space = "Home";
  // Establish visit history for PreviousTabIndex while verifying spatial UP/DOWN eligibility.
  a.active = 0; policy.OnChange({}, {&child, &pinned});
  a.active = 1; policy.OnChange({}, {&pinned, &parent});
  assert(policy.PreviousTabIndex(a) == 0);
  assert(policy.AfterClosing(a,1) == 0);  // adjacent UP (pinned).
  pinned.wc.nav.pending = true;
  assert(policy.AfterClosing(a,1) == 1);  // skips unloaded pinned -> DOWN to child (2->1).
  pinned.wc.nav.pending = false;
  pinned.wc.discarded = true;
  pinned.wc.reason = mojom::LifecycleUnitDiscardReason::EXTERNAL;
  assert(policy.AfterClosing(a,1) == 1);  // skips externally discarded pinned -> DOWN to child.
  pinned.wc.reason = mojom::LifecycleUnitDiscardReason::PROACTIVE;
  assert(policy.AfterClosing(a,1) == 0);  // proactively discarded pinned stays eligible.
  content::WebContents* batch[] = {&pinned.wc, &parent.wc};
  {
    auto exclude = policy.ClosingBatch(batch);
    assert(policy.AfterClosing(a,1) == 1);
  }
  assert(policy.AfterClosing(a,1) == 0);
  // Moving a tab out and back loses its PreviousTabIndex in this strip.
  a.tabs.erase(a.tabs.begin()); a.active = 0;
  policy.OnChange({{{&pinned}}}, {&parent, &parent});
  assert(policy.PreviousTabIndex(a) == TabStripModel::kNoTab);
  a.tabs.insert(a.tabs.begin(), &pinned); a.active = 2;
  policy.OnChange({}, {&parent, &child});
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

  // Tab close parity suite: sibling chains, parent owner, adjacent UP->DOWN
  // close fallback (no multi-row jump to previous_tab_), and PreviousTabIndex
  // retention for pinned unload fallback.
  {
    auto close_active = [](TabStripModel& s) -> tabs::TabInterface* {
      auto& pol = s.zan_lifecycle();
      const int idx = s.active;
      auto* closing_tab = s.tabs[idx];
      auto next_opt = pol.AfterClosing(s, idx);
      assert(next_opt.has_value());
      s.tabs.erase(s.tabs.begin() + idx);
      s.active = *next_opt;
      auto* next_tab = s.tabs[s.active];
      pol.OnChange({{{closing_tab}}}, {closing_tab, next_tab});
      return next_tab;
    };
    auto activate = [](TabStripModel& s, tabs::TabInterface* target) {
      auto* prev = s.tabs[s.active];
      s.active = s.GetIndexOfTab(target);
      assert(s.active >= 0);
      s.zan_lifecycle().OnChange({}, {prev, target});
    };

    // Case 8a: T1 opens background C1, C2, C3 -> enter C2 -> close chain: C2->C3->C1->T1.
    TabStripModel s;
    tabs::TabInterface t1{&s.browser}, t2{&s.browser}, t3{&s.browser},
        t4{&s.browser}, t5{&s.browser}, c1{&s.browser}, c2{&s.browser},
        c3{&s.browser};
    s.tabs = {&t1, &t2, &t3, &t4, &t5};
    s.active = 0;
    auto& pol = s.zan_lifecycle();
    for (auto* c : {&c1, &c2, &c3}) {
      const int pos = pol.OpenRelated(s, &t1.wc, c, false);
      s.tabs.insert(s.tabs.begin() + pos, c);
      pol.OnChange({}, {&t1, &t1});
    }
    assert(s.tabs == (std::vector<tabs::TabInterface*>{&t1, &c1, &c2, &c3, &t2, &t3, &t4, &t5}));
    activate(s, &c2);
    assert(close_active(s) == &c3);
    assert(close_active(s) == &c1);
    assert(close_active(s) == &t1);

    // Case 8c: T1 -> C1 -> C2 (moving inside sibling group keeps group) -> C2->C3->C1->T1.
    TabStripModel s8c;
    tabs::TabInterface a1{&s8c.browser}, a2{&s8c.browser}, k1{&s8c.browser},
        k2{&s8c.browser}, k3{&s8c.browser};
    s8c.tabs = {&a1, &a2};
    s8c.active = 0;
    for (auto* c : {&k1, &k2, &k3}) {
      const int pos = s8c.zan_lifecycle().OpenRelated(s8c, &a1.wc, c, false);
      s8c.tabs.insert(s8c.tabs.begin() + pos, c);
      s8c.zan_lifecycle().OnChange({}, {&a1, &a1});
    }
    activate(s8c, &k1);
    activate(s8c, &k2);
    assert(close_active(s8c) == &k3);
    assert(close_active(s8c) == &k1);
    assert(close_active(s8c) == &a1);

    // Case 8b: leaving sibling group to T5 and returning clears group -> close C2
    // falls back spatially UP to C1 (not sibling C3, and not jumping back to T5).
    TabStripModel s8b;
    tabs::TabInterface b1{&s8b.browser}, b5{&s8b.browser}, m1{&s8b.browser},
        m2{&s8b.browser}, m3{&s8b.browser};
    s8b.tabs = {&b1, &b5};
    s8b.active = 0;
    for (auto* c : {&m1, &m2, &m3}) {
      const int pos = s8b.zan_lifecycle().OpenRelated(s8b, &b1.wc, c, false);
      s8b.tabs.insert(s8b.tabs.begin() + pos, c);
      s8b.zan_lifecycle().OnChange({}, {&b1, &b1});
    }
    activate(s8b, &m2);
    activate(s8b, &b5);
    activate(s8b, &m2);
    assert(close_active(s8b) == &m1);

    // Case 10: 4->1->5->2->3 then close x4 -> 3->2->1->4->5 (spatial UP->DOWN).
    TabStripModel s10;
    tabs::TabInterface u1{&s10.browser}, u2{&s10.browser}, u3{&s10.browser},
        u4{&s10.browser}, u5{&s10.browser};
    s10.tabs = {&u1, &u2, &u3, &u4, &u5};
    s10.active = 3;  // u4
    activate(s10, &u1);
    activate(s10, &u5);
    activate(s10, &u2);
    activate(s10, &u3);
    assert(s10.zan_lifecycle().PreviousTabIndex(s10) == 1);  // u2
    assert(close_active(s10) == &u2);
    assert(s10.zan_lifecycle().PreviousTabIndex(s10) == TabStripModel::kNoTab);
    assert(close_active(s10) == &u1);
    assert(close_active(s10) == &u4);
    assert(close_active(s10) == &u5);

    // Case 10c: 5->2->1->4->3 then close x4 -> 3->2->1->4->5 (adjacent UP, not prev 4).
    TabStripModel s10c;
    tabs::TabInterface v1{&s10c.browser}, v2{&s10c.browser}, v3{&s10c.browser},
        v4{&s10c.browser}, v5{&s10c.browser};
    s10c.tabs = {&v1, &v2, &v3, &v4, &v5};
    s10c.active = 4;  // v5
    activate(s10c, &v2);
    activate(s10c, &v1);
    activate(s10c, &v4);
    activate(s10c, &v3);
    assert(s10c.zan_lifecycle().PreviousTabIndex(s10c) == 3);  // v4
    assert(close_active(s10c) == &v2);
    assert(close_active(s10c) == &v1);
    assert(close_active(s10c) == &v4);
    assert(close_active(s10c) == &v5);

    // Regression: 8 Today tabs, jump 1 -> 8 and close 8 -> lands on adjacent UP (7),
    // continuous close walks up (7 -> 6 -> 5), and closing top row (1) lands on 2.
    TabStripModel s8;
    tabs::TabInterface r1{&s8.browser}, r2{&s8.browser}, r3{&s8.browser},
        r4{&s8.browser}, r5{&s8.browser}, r6{&s8.browser}, r7{&s8.browser},
        r8{&s8.browser};
    s8.tabs = {&r1, &r2, &r3, &r4, &r5, &r6, &r7, &r8};
    s8.active = 0;  // r1
    activate(s8, &r8);
    assert(s8.zan_lifecycle().PreviousTabIndex(s8) == 0);  // r1 still tracked for pinned unload
    assert(close_active(s8) == &r7);
    assert(close_active(s8) == &r6);
    assert(close_active(s8) == &r5);
    activate(s8, &r1);
    assert(close_active(s8) == &r2);

    // Regression: foreground child opened from parent without switching away still
    // returns to parent (owner_) even when another tab sits immediately above it.
    TabStripModel sowner;
    tabs::TabInterface op{&sowner.browser}, op2{&sowner.browser},
        o1{&sowner.browser}, o2{&sowner.browser}, oc{&sowner.browser};
    op.pinned = true;
    op2.pinned = true;
    sowner.tabs = {&op, &op2, &o1, &o2};
    sowner.active = 0;
    {
      const int pos = sowner.zan_lifecycle().OpenRelated(sowner, &op.wc, &oc, true);
      assert(pos == 2);  // first non-pinned slot, separated from op by op2
      sowner.tabs.insert(sowner.tabs.begin() + pos, &oc);
      sowner.active = pos;
      sowner.zan_lifecycle().OnChange({}, {&op, &oc});
    }
    assert(close_active(sowner) == &op);

    // Background close of previous tab: 1->5->3->2, close bg 3, close active 2 -> UP neighbor 1.
    TabStripModel sbg;
    tabs::TabInterface w1{&sbg.browser}, w2{&sbg.browser}, w3{&sbg.browser},
        w4{&sbg.browser}, w5{&sbg.browser};
    sbg.tabs = {&w1, &w2, &w3, &w4, &w5};
    sbg.active = 0;
    activate(sbg, &w5);
    activate(sbg, &w3);
    activate(sbg, &w2);
    assert(sbg.zan_lifecycle().PreviousTabIndex(sbg) == 2);  // w3
    sbg.tabs.erase(sbg.tabs.begin() + 2);  // remove background w3
    sbg.zan_lifecycle().OnChange({{{&w3}}}, {&w2, &w2});
    assert(sbg.zan_lifecycle().PreviousTabIndex(sbg) == TabStripModel::kNoTab);
    assert(close_active(sbg) == &w1);

    // BackWithoutHistory vs normal close when a child has both owner_ and sibling_group_:
    // P opens bg C1 -> switch C1 -> back to P -> P opens bg C2 -> enter C2 ([P, C2, C1]).
    // Normal close picks sibling C1; BackWithoutHistory returns to owner P.
    TabStripModel sback;
    tabs::TabInterface bp{&sback.browser}, bc1{&sback.browser},
        bc2{&sback.browser};
    sback.tabs = {&bp};
    sback.active = 0;
    auto& bpol = sback.zan_lifecycle();
    {
      const int pos = bpol.OpenRelated(sback, &bp.wc, &bc1, false);
      sback.tabs.insert(sback.tabs.begin() + pos, &bc1);
      bpol.OnChange({}, {&bp, &bp});
    }
    activate(sback, &bc1);
    activate(sback, &bp);
    {
      const int pos = bpol.OpenRelated(sback, &bp.wc, &bc2, false);
      sback.tabs.insert(sback.tabs.begin() + pos, &bc2);
      bpol.OnChange({}, {&bp, &bp});
    }
    activate(sback, &bc2);
    assert(sback.tabs == (std::vector<tabs::TabInterface*>{&bp, &bc2, &bc1}));
    assert(bpol.AfterClosing(sback, 1) == 1);  // normal close -> C1 (shifted 2->1)
    assert(zan::TabLifecycle::BackWithoutHistory(&bc2.wc, true) == true);
    assert(sback.last_close_next == 0);        // back without history -> owner P
    assert(bpol.AfterClosing(sback, 1) == 1);  // AutoReset restored -> normal close C1
  }

  zan::shell_enabled = false;
  assert(!zan::TabLifecycle::BackWithoutHistory(&child.wc,true).has_value());
}
"""
compile_and_run(
    "#include <utility>\n"
    + preamble
    + without_local_includes(tabs_dir / "zan_tab_lifecycle.h")
    + model
    + without_local_includes(tabs_dir / "zan_tab_lifecycle.cc")
    + peek_source
    + cases,
    "window_policy",
    include_overlay=False,
)
print("PASS: window-local link order, owner lifetime, MRU and recorded back-close calls")
