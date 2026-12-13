#!/usr/bin/env python3
"""C++20 offline test for ZanInvarSidebar PushSnapshot() splitId serialization."""

from pathlib import Path
from tempfile import TemporaryDirectory
import os
import platform
import subprocess
import sys

ROOT = Path(__file__).resolve().parents[2]
SIDEBAR = ROOT / "engine/overlay/chrome/browser/ui/zan/zan_invar_sidebar.cc"
SOURCE = SIDEBAR.read_text(encoding="utf-8")

# Verify OnSplitTabChanged triggers PushSnapshot() immediately.
on_split_start = SOURCE.index("void ZanInvarSidebar::OnSplitTabChanged(")
on_split_end = SOURCE.index("}", on_split_start) + 1
on_split_body = SOURCE[on_split_start:on_split_end]
assert "PushSnapshot();" in on_split_body, (
    "OnSplitTabChanged must call PushSnapshot() so split changes update the sidebar immediately"
)

# Extract the production per-tab serialization loop from PushSnapshot().
loop_start = SOURCE.index("      const int active_index = model->active_index();")
loop_end = SOURCE.index("    }\n  }\n\n  snap.Set(\"activeTabId\"", loop_start)
loop_snippet = SOURCE[loop_start:loop_end]

PROGRAM = r"""
#include <cassert>
#include <iostream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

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
  NavController nav;
  const std::string& GetTitle() const { return title; }
  const GURL& GetVisibleURL() const { return url; }
  bool IsLoading() const { return loading; }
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
}  // namespace chrome

struct TabRow {
  content::WebContents wc;
  bool pinned = false;
  std::optional<split_tabs::SplitTabId> split;
};

struct TabStripModel {
  std::vector<TabRow> rows;
  int active = 0;
  int active_index() const { return active; }
  int count() const { return static_cast<int>(rows.size()); }
  content::WebContents* GetWebContentsAt(int i) { return &rows[static_cast<size_t>(i)].wc; }
  bool IsTabPinned(int i) const { return rows[static_cast<size_t>(i)].pinned; }
  std::optional<split_tabs::SplitTabId> GetSplitForTab(int i) const {
    return rows[static_cast<size_t>(i)].split;
  }
};

bool IsEmptyPlaceholderTab(content::WebContents*) { return false; }
void PopulateTabMeta(content::WebContents*, base::DictValue&) {}
base::DictValue GetSiteSecurityInfo(content::WebContents*) {
  base::DictValue d;
  d.Set("securityLevel", "secure");
  return d;
}
enum class SitePwaState { kNone, kInstallable, kInstalled };
struct SitePwaInfo {
  SitePwaState state = SitePwaState::kNone;
  std::string name;
};
std::string_view SitePwaStateToString(SitePwaState) { return "none"; }
base::ListValue GetSitePermissions(content::WebContents*) { return {}; }
SitePwaInfo GetSitePwaState(content::WebContents*) { return {}; }

struct Placement {
  std::string space_id;
  std::string folder_id;
  std::string pinned_url;
  std::string essential_id;
};

int main() {
  TabStripModel model_obj;
  model_obj.rows.push_back({{100, "Plain", {"https://plain.example"}, false, {}}, false, std::nullopt});
  model_obj.rows.push_back({{101, "Left A", {"https://a1.example"}, false, {}}, false, split_tabs::SplitTabId("00112233445566778899AABBCCDDEEFF")});
  model_obj.rows.push_back({{102, "Right A", {"https://a2.example"}, false, {}}, false, split_tabs::SplitTabId("00112233445566778899AABBCCDDEEFF")});
  model_obj.rows.push_back({{103, "Left B", {"https://b1.example"}, false, {}}, false, split_tabs::SplitTabId("FFEEDDCCBBAA99887766554433221100")});
  model_obj.active = 1;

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
  std::string active_profile_id = "Default";
  std::string active_space_id_ = "sp-work";
  std::map<std::string, std::map<int, Placement>> tab_placements_by_profile_;
  std::set<std::string> live_favorite_ids;

""" + loop_snippet + r"""

  assert(tabs.items.size() == 4);
  assert(active_tab_id == 101);
  assert(split_active == true);
  (void)can_go_back;
  (void)can_go_forward;
  (void)active_url;
  (void)active_security_level;
  (void)active_site_permissions;
  (void)active_pwa_state;
  (void)active_pwa_name;

  // Non-split tab: inSplit=false and splitId omitted.
  assert(tabs.items[0].FindInt("id") == 100);
  assert(tabs.items[0].FindBool("inSplit") == false);
  assert(tabs.items[0].FindString("splitId") == nullptr);

  // Split group A pair: both inSplit=true and identical non-empty splitId.
  assert(tabs.items[1].FindInt("id") == 101);
  assert(tabs.items[1].FindBool("inSplit") == true);
  assert(tabs.items[1].FindString("splitId") != nullptr);
  assert(*tabs.items[1].FindString("splitId") == "00112233445566778899AABBCCDDEEFF");

  assert(tabs.items[2].FindInt("id") == 102);
  assert(tabs.items[2].FindBool("inSplit") == true);
  assert(tabs.items[2].FindString("splitId") != nullptr);
  assert(*tabs.items[2].FindString("splitId") == *tabs.items[1].FindString("splitId"));

  // Split group B: distinct splitId.
  assert(tabs.items[3].FindInt("id") == 103);
  assert(tabs.items[3].FindBool("inSplit") == true);
  assert(tabs.items[3].FindString("splitId") != nullptr);
  assert(*tabs.items[3].FindString("splitId") == "FFEEDDCCBBAA99887766554433221100");
  assert(*tabs.items[3].FindString("splitId") != *tabs.items[1].FindString("splitId"));

  std::cout << "SPLIT_TAB_SNAPSHOT_TEST_OK\n";
  return 0;
}
"""

with TemporaryDirectory() as tmp:
    src = Path(tmp) / "split_tab_snapshot_test.cc"
    exe = Path(tmp) / "split_tab_snapshot_test"
    src.write_text(PROGRAM, encoding="utf-8")
    cxx = os.environ.get("CXX", "clang++")
    cmd = [cxx, "-std=c++20", "-Wall", "-Wextra", "-Werror"]
    if platform.system() in ("Darwin", "Linux"):
        cmd += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    cmd += [str(src), "-o", str(exe)]
    subprocess.run(cmd, check=True)
    subprocess.run([str(exe)], check=True)
