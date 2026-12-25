#!/usr/bin/env python3
"""C++20 offline test for ZanInvarSidebar PushSnapshot() splitId serialization."""

from cpp_host_harness import ZAN_DIR, compile_and_run, extract_braced
from chromium_test_stubs import STD_INCLUDES

SIDEBAR = ZAN_DIR / "zan_invar_sidebar.cc"
PEEK = ZAN_DIR / "zan_peek_widget.cc"
SOURCE = SIDEBAR.read_text(encoding="utf-8")
PEEK_SOURCE = PEEK.read_text(encoding="utf-8")

# Verify OnSplitTabChanged triggers PushSnapshot() immediately.
on_split_start = SOURCE.index("void ZanInvarSidebar::OnSplitTabChanged(")
on_split_end = SOURCE.index("}", on_split_start) + 1
on_split_body = SOURCE[on_split_start:on_split_end]
assert "PushSnapshot();" in on_split_body, (
    "OnSplitTabChanged must call PushSnapshot() so split changes update the sidebar immediately"
)

# Verify OnTabChangedAt schedules a snapshot so ShouldShowLoadingUI() transitions
# (true -> false) always clear the sidebar spinner promptly.
on_tab_changed_start = SOURCE.index("void ZanInvarSidebar::OnTabChangedAt(")
on_tab_changed_end = SOURCE.index("\n}", on_tab_changed_start) + 2
on_tab_changed_body = SOURCE[on_tab_changed_start:on_tab_changed_end]
assert "ScheduleCoalescedSnapshot();" in on_tab_changed_body, (
    "OnTabChangedAt must call ScheduleCoalescedSnapshot() so loading-UI transitions flush to the sidebar"
)

# Verify bound Essential/Favorite tiles and Peek state serialize ShouldShowLoadingUI(),
# never raw WebContents::IsLoading() (which stays true for hanging subframes/beacons).
assert "bound_loading = bwc->ShouldShowLoadingUI();" in SOURCE, (
    "bound Essential loading state must use bwc->ShouldShowLoadingUI()"
)
assert "->IsLoading()" not in SOURCE, (
    "zan_invar_sidebar.cc must not read raw WebContents::IsLoading() for UI spinner state"
)
peek_serialize_start = PEEK_SOURCE.index("base::DictValue ZanPeekWidget::SerializeState()")
peek_serialize_end = PEEK_SOURCE.index("\n}", peek_serialize_start) + 2
peek_serialize_body = PEEK_SOURCE[peek_serialize_start:peek_serialize_end]
assert "contents_->ShouldShowLoadingUI()" in peek_serialize_body, (
    "ZanPeekWidget::SerializeState must use contents_->ShouldShowLoadingUI()"
)
assert "->IsLoading()" not in PEEK_SOURCE, (
    "zan_peek_widget.cc must not read raw WebContents::IsLoading() for UI spinner state"
)
peek_loading_start = PEEK_SOURCE.index("void ZanPeekWidget::LoadingStateChanged(")
peek_loading_end = PEEK_SOURCE.index("\n}", peek_loading_start) + 2
assert "NotifyStateChanged();" in PEEK_SOURCE[peek_loading_start:peek_loading_end], (
    "ZanPeekWidget::LoadingStateChanged must notify so Peek loading-UI transitions flush"
)

activation = extract_braced(SOURCE, "if (selection.active_tab_changed() && selection.new_contents)")
active_only = extract_braced(activation, "if (BrowserWindowInterface* active = GetActiveBrowser();")
assert "ConsumePinnedWakeReset(" in activation.replace(active_only, ""), (
    "Activating a tab in an inactive window must also consume its pending reset"
)
reset = extract_braced(SOURCE, 'if (method == "resetPinnedTab")')
assert reset.index("reset_from_url.clear()") < reset.index("ActivateTabAt(")
unpin = extract_braced(SOURCE, "void ZanInvarSidebar::SyncPinnedUrlForTab(")
assert "reset_from_url.clear()" in unpin.split("pinned_url.clear();")[1]

# Extract the production per-tab serialization loop from PushSnapshot().
loop_start = SOURCE.index("      const int active_index = model->active_index();")
loop_end = SOURCE.index("    }\n  }\n\n  snap.Set(\"activeTabId\"", loop_start)
loop_snippet = SOURCE[loop_start:loop_end]

PROGRAM = STD_INCLUDES + r"""
namespace base {
struct DictValue;
struct ListValue;

struct Value {
  std::string str;
  int iv = 0;
  bool bv = false;
  enum Kind { kNone, kStr, kInt, kBool } kind = kNone;
  Value() = default;
  Value(std::string s) : str(std::move(s)), kind(kStr) {}
  Value(const char* s) : str(s), kind(kStr) {}
  Value(int v) : iv(v), kind(kInt) {}
  Value(bool b) : bv(b), kind(kBool) {}
};

struct DictValue {
  std::map<std::string, Value> fields;
  void Set(const std::string& k, Value v) { fields[k] = std::move(v); }
  const std::string* FindString(const std::string& k) const {
    auto it = fields.find(k);
    if (it != fields.end() && it->second.kind == Value::kStr) {
      return &it->second.str;
    }
    return nullptr;
  }
  std::optional<bool> FindBool(const std::string& k) const {
    auto it = fields.find(k);
    if (it != fields.end() && it->second.kind == Value::kBool) {
      return it->second.bv;
    }
    return std::nullopt;
  }
  std::optional<int> FindInt(const std::string& k) const {
    auto it = fields.find(k);
    if (it != fields.end() && it->second.kind == Value::kInt) {
      return it->second.iv;
    }
    return std::nullopt;
  }
};

struct ListValue {
  std::vector<DictValue> items;
  void Append(DictValue d) { items.push_back(std::move(d)); }
};

std::string UTF16ToUTF8(const std::string& s) { return s; }
}  // namespace base

namespace split_tabs {
class SplitTabId {
 public:
  explicit SplitTabId(std::string tok) : tok_(std::move(tok)) {}
  std::string ToString() const { return tok_; }
 private:
  std::string tok_;
};
}  // namespace split_tabs

struct GURL {
  std::string s;
  const std::string& spec() const { return s; }
};

namespace content {
struct NavController {
  bool CanGoForward() const { return false; }
};
struct WebContents {
  int id;
  std::string title;
  GURL url;
  bool loading = false;
  bool show_loading_ui = false;
  NavController nav;
  const std::string& GetTitle() const { return title; }
  const GURL& GetVisibleURL() const { return url; }
  bool IsLoading() const { return loading; }
  bool ShouldShowLoadingUI() const { return show_loading_ui; }
  NavController& GetController() { return nav; }
};
}  // namespace content

namespace sessions {
struct SessionID {
  int v;
  int id() const { return v; }
};
struct SessionTabHelper {
  static SessionID IdForTab(content::WebContents* wc) { return {wc->id}; }
};
}  // namespace sessions

namespace chrome {
bool CanGoBack(content::WebContents*) { return false; }
bool CanGoForward(content::WebContents* wc) { return wc && wc->GetController().CanGoForward(); }
}  // namespace chrome

struct TabRow {
  struct Handle {
    int value;
    int raw_value() const { return value; }
  };
  Handle GetHandle() const { return {handle}; }
  content::WebContents wc;
  bool pinned = false;
  std::optional<split_tabs::SplitTabId> split;
  int handle = 0;
};

struct TabStripModel {
  std::vector<TabRow> rows;
  int active = 0;
  int active_index() const { return active; }
  int count() const { return static_cast<int>(rows.size()); }
  TabRow* GetTabAtIndex(int i) { return &rows[static_cast<size_t>(i)]; }
  content::WebContents* GetWebContentsAt(int i) { return &rows[static_cast<size_t>(i)].wc; }
  bool IsTabPinned(int i) const { return rows[static_cast<size_t>(i)].pinned; }
  std::optional<split_tabs::SplitTabId> GetSplitForTab(int i) const {
    return rows[static_cast<size_t>(i)].split;
  }
};

bool IsEmptyPlaceholderTab(content::WebContents*) { return false; }
void PopulateTabMeta(content::WebContents*, base::DictValue&) {}
base::DictValue GetSiteSecurityInfo(content::WebContents*, std::string& level) {
  level = "secure";
  base::DictValue d;
  d.Set("state", level);
  return d;
}
enum class SitePwaState { kNone, kInstallable, kInstalled };
struct SitePwaInfo {
  SitePwaState state = SitePwaState::kNone;
  std::string name;
  std::string app_id;
  bool can_uninstall = false;
};
std::string_view SitePwaStateToString(SitePwaState) { return "none"; }
base::ListValue GetSitePermissions(content::WebContents*) { return {}; }
SitePwaInfo GetSitePwaState(content::WebContents* wc) {
  return {SitePwaState::kInstalled, "Demo", std::to_string(wc->id), true};
}

struct Placement {
  std::string space_id;
  std::string folder_id;
  std::string pinned_url;
  std::string essential_id;
};

void ApplyDrmTabSnapshot(content::WebContents*,
                         base::DictValue&,
                         std::string&,
                         bool&,
                         bool&,
                         bool,
                         std::optional<base::DictValue>&) {}

int main() {
  TabStripModel model_obj;
  model_obj.rows.push_back({{100, "Plain", {"https://plain.example"}, false, false, {}}, false, std::nullopt});
  model_obj.rows.push_back({{101, "Left A", {"https://a1.example"}, true, false, {}}, false, split_tabs::SplitTabId("00112233445566778899AABBCCDDEEFF")});
  model_obj.rows.push_back({{102, "Right A", {"https://a2.example"}, true, true, {}}, false, split_tabs::SplitTabId("00112233445566778899AABBCCDDEEFF")});
  model_obj.rows.push_back({{103, "Left B", {"https://b1.example"}, false, false, {}}, false, split_tabs::SplitTabId("FFEEDDCCBBAA99887766554433221100")});
  model_obj.active = 1;
  for (int i = 0; i < model_obj.count(); ++i) model_obj.GetTabAtIndex(i)->handle = 80 + i;

  TabStripModel* model = &model_obj;
  base::ListValue tabs;
  int active_tab_id = -1;
  bool can_go_back = false;
  bool can_go_forward = false;
  bool split_active = false;
  std::string active_url;
  std::string active_security_level;
  base::ListValue active_site_permissions;
  std::string active_pwa_state;
  std::string active_pwa_name;
  std::string active_pwa_id;
  bool active_pwa_can_uninstall = false;
  base::DictValue active_site_security;
  std::optional<base::DictValue> active_drm;
  std::string active_profile_id = "Default";
  std::string active_space_id_ = "sp-work";
  std::map<std::string, std::map<int, Placement>> tab_placements_by_profile_;
  std::set<std::string> live_favorite_ids;
  const auto TellPinnedRow = [](auto&&...) {};

""" + loop_snippet + r"""

  assert(tabs.items.size() == 4);
  assert(tabs.items[1].FindInt("rowKey") == 81);
  assert(active_tab_id == 101);
  assert(split_active == true);
  (void)can_go_back;
  (void)can_go_forward;
  (void)active_url;
  assert(active_security_level == "secure");
  assert(*active_site_security.FindString("state") == "secure");
  assert(active_pwa_id == "101");
  assert(active_pwa_can_uninstall);
  (void)active_site_permissions;
  (void)active_pwa_state;
  (void)active_pwa_name;

  // Non-split tab: inSplit=false, splitId omitted, loading=false.
  assert(tabs.items[0].FindInt("id") == 100);
  assert(tabs.items[0].FindBool("inSplit") == false);
  assert(tabs.items[0].FindString("splitId") == nullptr);
  assert(tabs.items[0].FindBool("loading") == false);

  // Split group A pair: both inSplit=true and identical non-empty splitId.
  // Tab 101 has IsLoading()==true but ShouldShowLoadingUI()==false (hanging subframe/beacon):
  // serialized loading MUST be false so the sidebar spinner does not keep Metal awake.
  assert(tabs.items[1].FindInt("id") == 101);
  assert(tabs.items[1].FindBool("inSplit") == true);
  assert(tabs.items[1].FindString("splitId") != nullptr);
  assert(*tabs.items[1].FindString("splitId") == "00112233445566778899AABBCCDDEEFF");
  assert(tabs.items[1].FindBool("loading") == false);

  // Tab 102 has ShouldShowLoadingUI()==true: serialized loading MUST be true.
  assert(tabs.items[2].FindInt("id") == 102);
  assert(tabs.items[2].FindBool("inSplit") == true);
  assert(tabs.items[2].FindString("splitId") != nullptr);
  assert(*tabs.items[2].FindString("splitId") == *tabs.items[1].FindString("splitId"));
  assert(tabs.items[2].FindBool("loading") == true);

  // Split group B: distinct splitId.
  assert(tabs.items[3].FindInt("id") == 103);
  assert(tabs.items[3].FindBool("inSplit") == true);
  assert(tabs.items[3].FindString("splitId") != nullptr);
  assert(*tabs.items[3].FindString("splitId") == "FFEEDDCCBBAA99887766554433221100");
  assert(*tabs.items[3].FindString("splitId") != *tabs.items[1].FindString("splitId"));

  model_obj.rows[1].wc.id = 301;
  tabs.items.clear();
  {
""" + loop_snippet + r"""
  }
  assert(tabs.items[1].FindInt("id") == 301);
  assert(tabs.items[1].FindInt("rowKey") == 81);
  std::cout << "SPLIT_TAB_SNAPSHOT_TEST_OK\n";
  return 0;
}
"""

compile_and_run(PROGRAM, "split_tab_snapshot_test", include_overlay=False)
