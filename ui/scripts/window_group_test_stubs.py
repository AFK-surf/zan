"""C++ fixtures for profile switching, member rescue and deletion tests."""

import chromium_test_stubs as stubs
from cpp_host_harness import extract_braced

# Profile RPCs construct Value explicitly and clone the outer container.
# Keep these semantics separate from the variant-based drag and theme RPCs.
PROFILE_VALUES = r"""
struct DictValue;
struct ListValue;
struct Value {
  enum class Kind { kNone, kBool, kInt, kDouble, kString, kDict, kList };
  Kind kind = Kind::kNone;
  bool b = false;
  int i = 0;
  double d = 0.0;
  string str;
  std::shared_ptr<DictValue> dict;
  std::shared_ptr<ListValue> list;
  Value() = default;
  explicit Value(bool v) : kind(Kind::kBool), b(v) {}
  explicit Value(int v) : kind(Kind::kInt), i(v) {}
  explicit Value(double v) : kind(Kind::kDouble), d(v) {}
  explicit Value(string s) : kind(Kind::kString), str(std::move(s)) {}
  explicit Value(const char* s) : kind(Kind::kString), str(s) {}
  explicit Value(DictValue dv);
  explicit Value(ListValue lv);
  bool is_none() const { return kind == Kind::kNone; }
  bool is_int() const { return kind == Kind::kInt; }
  int GetInt() const { return i; }
  std::optional<int> GetIfInt() const {
    return is_int() ? std::optional<int>(i) : std::nullopt;
  }
  bool is_string() const { return kind == Kind::kString; }
  const string& GetString() const { return str; }
  const string* GetIfString() const {
    return kind == Kind::kString ? &str : nullptr;
  }
  std::optional<bool> GetIfBool() const {
    return kind == Kind::kBool ? std::optional<bool>(b) : std::nullopt;
  }
  const DictValue* GetIfDict() const {
    return kind == Kind::kDict ? dict.get() : nullptr;
  }
  const ListValue* GetIfList() const {
    return kind == Kind::kList ? list.get() : nullptr;
  }
};

struct ListValue {
  std::vector<Value> items;
  void Append(Value v) { items.push_back(std::move(v)); }
  void Append(DictValue dv);
  size_t size() const { return items.size(); }
  bool empty() const { return items.empty(); }
  auto begin() const { return items.begin(); }
  auto end() const { return items.end(); }
  ListValue Clone() const { return *this; }
  void clear() { items.clear(); }
};

struct DictValue : std::map<string, Value> {
  using std::map<string, Value>::map;
  void Set(string k, Value v) { insert_or_assign(std::move(k), std::move(v)); }
  void Set(string k, string v) { insert_or_assign(std::move(k), Value(std::move(v))); }
  void Set(string k, const char* v) { insert_or_assign(std::move(k), Value(v)); }
  void Set(string k, bool v) { insert_or_assign(std::move(k), Value(v)); }
  void Set(string k, int v) { insert_or_assign(std::move(k), Value(v)); }
  void Set(string k, double v) { insert_or_assign(std::move(k), Value(v)); }
  void Set(string k, DictValue v) { insert_or_assign(std::move(k), Value(std::move(v))); }
  void Set(string k, ListValue v) { insert_or_assign(std::move(k), Value(std::move(v))); }
  void SetNone(string k) { Set(std::move(k), Value()); }
  std::optional<int> FindInt(const string& k) const {
    auto* v = Find(k);
    return v ? v->GetIfInt() : std::nullopt;
  }
  const Value* Find(const string& k) const {
    auto it = find(k);
    return it == end() ? nullptr : &it->second;
  }
  const string* FindString(const string& k) const {
    auto it = find(k);
    return it == end() ? nullptr : it->second.GetIfString();
  }
  std::optional<bool> FindBool(const string& k) const {
    auto it = find(k);
    return it == end() ? std::nullopt : it->second.GetIfBool();
  }
  const ListValue* FindList(const string& k) const {
    auto it = find(k);
    return it == end() ? nullptr : it->second.GetIfList();
  }
  const DictValue* FindDict(const string& k) const {
    auto it = find(k);
    return it == end() ? nullptr : it->second.GetIfDict();
  }
  std::optional<double> FindDouble(const string& k) const {
    auto it = find(k);
    if (it == end()) return std::nullopt;
    if (it->second.kind == Value::Kind::kDouble) return it->second.d;
    if (it->second.kind == Value::Kind::kInt) return static_cast<double>(it->second.i);
    return std::nullopt;
  }
  DictValue Clone() const { return *this; }
};

Value::Value(DictValue dv)
    : kind(Kind::kDict), dict(std::make_shared<DictValue>(std::move(dv))) {}
Value::Value(ListValue lv)
    : kind(Kind::kList), list(std::make_shared<ListValue>(std::move(lv))) {}
void ListValue::Append(DictValue dv) { items.emplace_back(std::move(dv)); }
"""

WINDOW_GROUP_PRELUDE = (
    r"""
#include "chrome/browser/ui/zan/zan_profile_gate.h"

#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

using std::string;

"""
    + stubs.EXPECT
    + r"""
struct GURL {
  string spec;
  GURL() = default;
  explicit GURL(string s) : spec(std::move(s)) {}
};

namespace base {

template <class K, class V>
using flat_map = std::map<K, V>;

template <class T>
using raw_ptr = T*;

"""
    + stubs.BASE_NO_DESTRUCTOR
    + stubs.BASE_SCOPED_OBSERVATION
    + stubs.BASE_FILE_PATH
    + PROFILE_VALUES
    + r"""
}  // namespace base

using base::raw_ptr;

struct Profile {
  string id;
  bool otr = false;
  bool guest = false;
  Profile* original = nullptr;
  bool vertical = true;
  Profile* GetOriginalProfile() { return original ? original : this; }
  const Profile* GetOriginalProfile() const { return original ? original : this; }
  bool IsOffTheRecord() const { return otr; }
  bool IsGuestSession() const { return guest; }
  base::FilePath GetPath() const { return base::FilePath("/ud/" + id); }
};

namespace content {
struct WebContents {
  int tab_id = 0;
  string url;
};
}  // namespace content

namespace sessions {
struct SessionID {
  int v = 0;
  int id() const { return v; }
};
struct SessionTabHelper {
  static SessionID IdForTab(content::WebContents* wc) {
    return SessionID{wc ? wc->tab_id : 0};
  }
};
}  // namespace sessions

enum class TabRemovedReason { kDeleted, kInsertedIntoOtherTabStrip };

struct TabStripModel {
  std::vector<content::WebContents*> tabs;
  int count() const { return static_cast<int>(tabs.size()); }
  bool empty() const { return tabs.empty(); }
  content::WebContents* GetWebContentsAt(int i) const {
    return (i >= 0 && i < count()) ? tabs[static_cast<size_t>(i)] : nullptr;
  }
};

struct BaseWindowStub {
  int show_calls = 0;
  int activate_calls = 0;
  void Show() { ++show_calls; }
  void Activate() { ++activate_calls; }
};

struct UnloadController {
  bool attempting_close = false;
  bool is_attempting_to_close_browser() const { return attempting_close; }
  static UnloadController* From(struct BrowserWindowInterface* b);
};

struct BrowserCollection {
  enum class Order { kActivation };
};

struct BrowserWindowInterface {
  enum Type { TYPE_NORMAL, TYPE_POPUP };
  enum class CreationStatus { kOk, kErrorNoProcess };
  Profile* prof = nullptr;
  Type type = TYPE_NORMAL;
  TabStripModel model;
  UnloadController unload;
  BaseWindowStub window{};
  Profile* GetProfile() { return prof; }
  const Profile* GetProfile() const { return prof; }
  Type GetType() const { return type; }
  TabStripModel* GetTabStripModel() { return &model; }
  const TabStripModel* GetTabStripModel() const { return &model; }
  BaseWindowStub* GetWindow() { return &window; }
};

UnloadController* UnloadController::From(BrowserWindowInterface* b) {
  return b ? &b->unload : nullptr;
}

struct ProfileManagerObserver {
  virtual ~ProfileManagerObserver() = default;
  virtual void OnProfileAdded(Profile*) {}
  virtual void OnProfileMarkedForPermanentDeletion(Profile*) {}
  virtual void OnProfileManagerDestroying() {}
};
"""
)

BROWSER_PROCESS = r"""
struct BrowserProcess {
  ProfileManager* pm = nullptr;
  bool shutting_down = false;
  ProfileManager* profile_manager() { return pm; }
  bool IsShuttingDown() const { return shutting_down; }
};
BrowserProcess* g_browser_process = nullptr;
"""


def manager_methods(source: str) -> str:
    """Inline the production definitions in each test's ZanWindowGroupManager."""

    def method(signature: str, *, observer: bool = False) -> str:
        definition = extract_braced(source, signature)
        declaration, body = definition.split("{", 1)
        declaration = declaration.replace("ZanWindowGroupManager::", "", 1)
        if observer:
            declaration += "override "
        return declaration + "{" + body

    return "\n".join([
        method("void ZanWindowGroupManager::EnsureProfileManagerObserved("),
        method("std::vector<ZanWindowGroup*> ZanWindowGroupManager::GetGroupsForHostProfile("),
        method("bool ZanWindowGroupManager::HasActiveMembersForHostProfile("),
        method("void ZanWindowGroupManager::RescueSurvivingMembersForHostProfile("),
        method("void ZanWindowGroupManager::OnBrowserClosed("),
        method("void ZanWindowGroupManager::OnProfileMarkedForPermanentDeletion(", observer=True),
        method("void ZanWindowGroupManager::OnProfileManagerDestroying(", observer=True),
        method("void ZanWindowGroupManager::OnProfileWillBeRemoved(", observer=True),
        "using ProfileManagerObserver::OnProfileAdded;",
        method("void ZanWindowGroupManager::OnProfileAdded(", observer=True),
    ])
