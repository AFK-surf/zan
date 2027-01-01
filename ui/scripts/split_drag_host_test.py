#!/usr/bin/env python3
"""Production C++20 host test of split-drag RPCs (`pairSplitTabs`, `unsplitTab`,
and `moveTab` with `"unsplit": true`), and of Favorites carried in and out of
their grid (`reorderFavorites`, `releaseFavorite`, `addFavorite`).

Extracts and compiles the real production `ZanTabBatchStripWatch`,
`ZanSnapshotBatchGuard`, `ReadSplitDragTabState`, `HandlePairSplitTabs`,
`HandleUnsplitTab`, and `HandleInvokeJson` dispatch from `zan_invar_sidebar.cc`
under -Wall -Wextra -Werror (and ASan/UBSan on macOS/Linux).
Evidence tier: Mock host (production sidebar methods; no Chromium).
"""

import sys

import chromium_test_stubs as stubs
from cpp_host_harness import ZAN_DIR, compile_and_run, extract_braced, extract_slice as take

SIDEBAR_CC = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")
TXN_CC = (ZAN_DIR / "zan_sync_pin_transactions.cc").read_text(encoding="utf-8")


DISPATCH = take(
    SIDEBAR_CC,
    '  if (method == "pairSplitTabs") {',
    '  if (method == "moveTab") {',
)
SPLIT_DRAG_IMPL = take(
    SIDEBAR_CC,
    "// Whether the strip a batch runs on still stands",
    "void ZanInvarSidebar::CloseTabForUser",
)
UNHANDLED_KEY_IMPL = take(
    SIDEBAR_CC,
    "bool ZanInvarSidebar::HandleUnhandledKey(",
    "void ZanInvarSidebar::CloseTabsForDeletedSpace(",
)
FAVORITES_HELPERS = take(
    SIDEBAR_CC,
    "base::DictValue MakeCollectionUpsertPatch(",
    "base::DictValue MakeCollectionFieldPatch(",
) + extract_braced(SIDEBAR_CC, "content::WebContents* AddAsleepTab(")
FAVORITES_IMPL = "\n".join(
    extract_braced(SIDEBAR_CC, sig)
    for sig in (
        "std::optional<std::string> ZanInvarSidebar::FindFavoriteUrlById(",
        "std::optional<int> ZanInvarSidebar::FindBoundTabIndexForEssential(",
        "void ZanInvarSidebar::BindTabToEssential(",
        "void ZanInvarSidebar::UnbindEssentialTabs(",
        "zan::PersistSpaceResult ZanInvarSidebar::ResolvePersistSpaceState(",
    )
) + take(
    SIDEBAR_CC,
    "const base::DictValue* ZanInvarSidebar::FindFavorite(",
    "void ZanInvarSidebar::Reply(",
) + take(
    TXN_CC,
    "void ZanInvarSidebar::BindPreCreatedFavoritePin(",
    "\n}  // namespace zan",
)
ADD_FAVORITE = extract_braced(SIDEBAR_CC, 'if (method == "addFavorite")')

HARNESS = stubs.STD_INCLUDES + r"""
#include <array>
#include "chrome/browser/ui/zan/zan_essentials_policy.h"
#include "chrome/browser/ui/zan/zan_pin_adapter_policy.h"
#include "chrome/browser/ui/zan/zan_split_drag_policy.h"
#include "chrome/browser/ui/zan/zan_tab_batch_policy.h"
#include "chrome/browser/ui/zan/zan_tab_undo_policy.h"
#include "chrome/browser/ui/zan/zan_toast_policy.h"

#ifndef BUILDFLAG
#define BUILDFLAG(x) x
#endif
#ifndef IS_MAC
#define IS_MAC __TEST_IS_MAC__
#endif

namespace {
""" + stubs.checker("SPLIT_DRAG_HOST_FAIL") + r"""}  // namespace

namespace base {
""" + stubs.BASE_VALUES + stubs.BASE_TAB_LIFETIME + r"""
struct TimeTicks {}; struct Time {}; struct FilePath {};
struct Uuid {
  static Uuid GenerateRandomV4() { return {}; }
  std::string AsLowercaseString() const { static int n = 0; return "pin-" + std::to_string(++n); }
};
std::string UTF8ToUTF16(const std::string& s) { return s; }
std::string UTF16ToUTF8(const std::string& s) { return s; }
template <class F, class... B>
auto BindOnce(F f, B... bound) {
  return [f, bound...](auto&&... args) mutable {
    if constexpr (std::is_member_function_pointer_v<F>) {
      [&](auto weak, auto... rest) { if (weak) (weak.get()->*f)(rest...); }(bound..., std::move(args)...);
    } else {
      f(std::move(bound)..., std::move(args)...);
    }
  };
}
}  // namespace base

struct GURL {
  std::string s; GURL() = default; explicit GURL(std::string_view v) : s(v) {}
  const std::string& spec() const { return s; }
  bool is_valid() const { return !s.empty(); }
  bool SchemeIsHTTPOrHTTPS() const { return s.starts_with("http"); }
};
namespace content {
struct WebContents {
  int id = 0; std::string url = "https://example.com", title = {};
  bool placeholder = false, asleep = false;
  GURL GetVisibleURL() const { return GURL{url}; }
  std::string GetTitle() const { return title; }
};
}  // namespace content

""" + stubs.TAB_STRIP_TYPES + r"""
namespace split_tabs {
struct SplitTabVisualData {};
enum class SplitTabCreatedSource { kTabContextMenu, kDragAndDropTab };
}  // namespace split_tabs

struct Profile {
  bool otr = false, writable = true; std::string err = "profile_store_unavailable";
  base::FilePath GetPath() const { return {}; }
};

class TabStripModel {
 public:
""" + stubs.TAB_STRIP_MEMBERS + r"""
  static constexpr int kNoTab = -1;
  int next_split = 1;
  int GetIndexOfWebContents(const content::WebContents* wc) const {
    for (int i = 0; i < count(); ++i) if (GetWebContentsAt(i) == wc) return i;
    return kNoTab;
  }
  std::function<void()> on_split, on_pin, on_remove_split, on_reverse;
  int IndexOfFirstNonPinnedTab() const { int i = 0; while (i < count() && tabs[static_cast<size_t>(i)].pinned) ++i; return i; }
  void ActivateTabAt(int i) { active = i; if (auto cb = on_change) cb(); }
  void SetTabPinned(int i, bool p) {
    if (tabs[static_cast<size_t>(i)].pinned == p) return;
    const int shown = GetActiveWebContents() ? GetActiveWebContents()->id : -1;
    Entry e = std::move(tabs[static_cast<size_t>(i)]);
    tabs.erase(tabs.begin() + i);
    e.pinned = p;
    const int dest = IndexOfFirstNonPinnedTab();
    tabs.insert(tabs.begin() + dest, std::move(e));
    for (int k = 0; k < count(); ++k)
      if (GetWebContentsAt(k)->id == shown) active = k;
    if (auto cb = on_change) cb();
    if (auto cb = on_pin) cb();
  }
  void AddToNewSplit(std::vector<int> indices,
                     split_tabs::SplitTabVisualData,
                     split_tabs::SplitTabCreatedSource src) {
    assert(src == split_tabs::SplitTabCreatedSource::kDragAndDropTab);
    assert(indices.size() == 2);
    const int pivot = indices[0];
    const bool pinned = IsTabPinned(pivot);
    const int shown = GetActiveWebContents() ? GetActiveWebContents()->id : -1;
    std::sort(indices.begin(), indices.end());
    for (int idx : indices) assert(tabs[static_cast<size_t>(idx)].split.empty());
    int dest = pivot;
    for (int idx : indices) if (idx < pivot) --dest;
    std::vector<Entry> moved;
    for (auto it = indices.rbegin(); it != indices.rend(); ++it) {
      moved.insert(moved.begin(), std::move(tabs[static_cast<size_t>(*it)]));
      tabs.erase(tabs.begin() + *it);
    }
    const std::string sid = "sp-" + std::to_string(next_split++);
    for (auto& e : moved) { e.pinned = pinned; e.split = sid; }
    tabs.insert(tabs.begin() + dest, std::make_move_iterator(moved.begin()),
                std::make_move_iterator(moved.end()));
    for (int k = 0; k < count(); ++k)
      if (GetWebContentsAt(k)->id == shown) active = k;
    if (auto cb = on_change) cb();
    if (auto cb = on_split) cb();
  }
  void ReverseTabsInSplit(const split_tabs::SplitTabId& sid) {
    std::vector<size_t> idxs;
    for (size_t i = 0; i < tabs.size(); ++i)
      if (tabs[i].split == sid.s) idxs.push_back(i);
    assert(idxs.size() == 2);
    const int shown = GetActiveWebContents() ? GetActiveWebContents()->id : -1;
    std::swap(tabs[idxs[0]], tabs[idxs[1]]);
    for (int k = 0; k < count(); ++k)
      if (GetWebContentsAt(k)->id == shown) active = k;
    if (auto cb = on_change) cb();
    if (auto cb = on_reverse) cb();
  }
  void RemoveSplit(const split_tabs::SplitTabId& sid) {
    for (auto& e : tabs)
      if (e.split == sid.s) e.split.clear();
    if (auto cb = on_change) cb();
    if (auto cb = on_remove_split) cb();
  }
  void MoveWebContentsAt(int from, int to, bool) {
    if (from == to) return;
    const int shown = GetActiveWebContents() ? GetActiveWebContents()->id : -1;
    Entry e = std::move(tabs[static_cast<size_t>(from)]);
    tabs.erase(tabs.begin() + from);
    tabs.insert(tabs.begin() + to, std::move(e));
    for (int k = 0; k < count(); ++k)
      if (GetWebContentsAt(k)->id == shown) active = k;
    if (auto cb = on_change) cb();
  }
};

TabStripModelObserver::~TabStripModelObserver() {
  if (watched_) watched_->RemoveObserver(this);
}

struct BrowserWindowInterface {
  Profile* profile = nullptr;
  TabStripModel* model = nullptr;
  Profile* GetProfile() const { return profile; }
  TabStripModel* GetTabStripModel() const { return model; }
  std::shared_ptr<BrowserWindowInterface*> slot = std::make_shared<BrowserWindowInterface*>(this);
  base::WeakPtr<BrowserWindowInterface> GetWeakPtr() { return {slot}; }
};

namespace sessions {
struct SerializedUserAgentOverride {};
struct SerializedNavigationEntry {
  GURL url; std::string title;
  void set_index(int) {} void set_virtual_url(GURL u) { url = std::move(u); }
  void set_title(std::string t) { title = std::move(t); } void set_transition_type(int) {}
};
}  // namespace sessions
namespace ui { constexpr int PAGE_TRANSITION_AUTO_BOOKMARK = 0; }
namespace chrome {
// Tabs made here get ids from 100; `made` counts those that load at once.
int next_id = 100, made = 0;
bool refuse_restored = false;
content::WebContents* Insert(BrowserWindowInterface* b, int index, bool pinned, std::string url, bool asleep) {
  auto wc = std::make_unique<content::WebContents>();
  wc->id = next_id++;
  wc->url = std::move(url);
  wc->asleep = asleep;
  content::WebContents* out = wc.get();
  b->model->tabs.insert(b->model->tabs.begin() + index, TabStripModel::Entry{std::move(wc), pinned, ""});
  if (b->model->active >= index) ++b->model->active;
  if (auto cb = b->model->on_change) cb();
  return out;
}
content::WebContents* AddRestoredTab(BrowserWindowInterface* b,
                                     const std::array<sessions::SerializedNavigationEntry, 1>& navs, int index, int,
                                     std::string, std::nullopt_t, bool, bool pin, base::TimeTicks, base::Time,
                                     std::nullptr_t, sessions::SerializedUserAgentOverride,
                                     std::map<std::string, std::string>, bool, bool) {
  return refuse_restored ? nullptr : Insert(b, index, pin, navs[0].url.spec(), true);
}
content::WebContents* AddAndReturnTabAt(BrowserWindowInterface* b, const GURL& url, int index, bool) {
  ++made;
  return Insert(b, index, false, url.spec(), false);
}
}  // namespace chrome

namespace zan {

constexpr char kTabPlacement[] = "zan.tabPlacement";
struct SessionPlacement {
  std::string space_id, folder_id;
  std::string pinned_url = {}, essential_id = {}, pin_id = {}, reset_from_url = {};
};
std::string SerializePlacement(const SessionPlacement&) { return ""; }
std::string FavoriteIdForUrl(const std::string& url) { return "fav-" + url.substr(8); }

bool profile_deleted = false;
bool IsProfileDeletionCommitted(const std::string&, const base::FilePath&) { return profile_deleted; }

// The Profile's file: `favorites` as the real store's item operations leave it,
// written in the order asked; its answers come at once, or (`hold`) on Settle.
struct ZanSharedStore {
  using WriteCallback = std::function<void(bool, uint64_t, std::string, base::DictValue)>;
  base::ListValue favorites, pinned_tabs;
  std::string refuse;
  int writes = 0;
  bool hold = false;
  std::vector<std::function<void()>> answers;
  void Settle() { hold = false; for (auto& answer : std::exchange(answers, {})) answer(); }
  static ZanSharedStore* GetInstance() { static ZanSharedStore store; return &store; }
  static std::string Id(const base::Value& item) { return *item.GetDict().FindString("id"); }
  std::string Order() const {
    std::string out;
    for (const base::Value& item : favorites) out += (out.empty() ? "" : ",") + Id(item);
    return out;
  }
  void WriteProfile(const std::string&, base::DictValue patch, uintptr_t, WriteCallback done) {
    ++writes;
    if (!refuse.empty()) { done(false, 1, refuse, {}); return; }
    const base::DictValue* ops = patch.FindDict("__ops");
    base::DictValue applied;
    if (const base::DictValue* op = ops ? ops->FindDict("favorites") : nullptr) {
      if (const base::ListValue* gone = op->FindList("remove")) {
        base::ListValue removed, removed_items; base::DictValue tombs, prevs, idxs;
        for (const base::Value& id : *gone) {
          for (size_t i = 0; i < favorites.size(); ++i) {
            if (Id(favorites[i]) != id.GetString()) continue;
            removed.Append(id); removed_items.Append(favorites[i].Clone());
            base::DictValue td; td.Set("deleted_at_ms", 1); td.Set("updated_at_ms", 1);
            tombs.Set(id.GetString(), std::move(td));
            prevs.Set(id.GetString(), i > 0 ? Id(favorites[i - 1]) : std::string());
            idxs.Set(id.GetString(), static_cast<int>(i));
            favorites.erase(favorites.begin() + static_cast<ptrdiff_t>(i)); break;
          }
        }
        if (const base::ListValue* req = op->FindList("requireRemoved"); req && removed.size() < req->size()) {
          if (hold) answers.push_back([done] { done(false, 1, "favorite_not_found", {}); });
          else done(false, 1, "favorite_not_found", {});
          return;
        }
        if (!removed.empty()) {
          applied.Set("__removed_favorites", removed); applied.Set("__removedItems_favorites", std::move(removed_items));
          applied.Set("__removedTombstone_favorites", std::move(tombs));
          applied.Set("__removedPrevId_favorites", std::move(prevs)); applied.Set("__removedIndex_favorites", std::move(idxs));
        }
      }
      if (const base::ListValue* more = op->FindList("upsert")) {
        for (const base::Value& item : *more) {
          auto at = std::find_if(favorites.begin(), favorites.end(), [&](const base::Value& f) { return Id(f) == Id(item); });
          if (at == favorites.end()) favorites.Append(item); else *at = item;
        }
      }
      if (const base::DictValue* ro = op->FindDict("restoreOrder")) {
        const std::string rid = *ro->FindString("id"), prev = *ro->FindString("prevId");
        const int idx = ro->FindInt("index").value_or(0);
        auto at = std::find_if(favorites.begin(), favorites.end(), [&](const base::Value& f) { return Id(f) == rid; });
        if (at != favorites.end()) {
          base::Value moved = std::move(*at); favorites.erase(at);
          size_t pos = prev.empty() ? 0 : favorites.size();
          if (!prev.empty()) {
            for (size_t i = 0; i < favorites.size(); ++i) if (Id(favorites[i]) == prev) { pos = i + 1; break; }
            if (pos == favorites.size()) pos = std::min(static_cast<size_t>(std::max(0, idx)), favorites.size());
          }
          favorites.insert(favorites.begin() + static_cast<ptrdiff_t>(pos), std::move(moved));
        }
      }
      if (const base::ListValue* order = op->FindList("order")) {
        base::ListValue named; std::vector<size_t> places;
        for (const base::Value& id : *order) for (const base::Value& f : favorites) if (Id(f) == id.GetString()) named.Append(f);
        for (size_t i = 0; i < favorites.size(); ++i) for (const base::Value& f : named) if (Id(f) == Id(favorites[i])) places.push_back(i);
        Check(places.size() == named.size(), "an order names a Favorite once");
        for (size_t i = 0; i < places.size(); ++i) favorites[places[i]] = named[i];
      }
    }
    if (const base::DictValue* pop = ops ? ops->FindDict("pinnedTabs") : nullptr) {
      if (const base::ListValue* ins = pop->FindList("insert"))
        for (const base::Value& item : *ins) pinned_tabs.Append(item.Clone());
      if (const base::ListValue* rem = pop->FindList("remove"))
        for (const base::Value& id : *rem)
          pinned_tabs.EraseIf([&](const base::Value& p) { return Id(p) == id.GetString(); });
    }
    applied.Set("favorites", favorites);
    applied.Set("pinnedTabs", pinned_tabs);
    if (hold) { answers.push_back([done, applied] { done(true, 1, "", applied); }); return; }
    done(true, 1, "", std::move(applied));
  }
};

std::string EffectiveSpaceProfileId(const base::DictValue& sp) {
  const std::string* p = sp.FindString("profileId"); return (p && !p->empty()) ? *p : "Default";
}
bool IsPinSuppressedByReconciler(const std::string&, const std::string&) { return false; }
bool IsEmptyPlaceholderTab(content::WebContents* wc) { return wc && wc->placeholder; }
bool IsLivePageCompanionWebContents(const content::WebContents*) { return false; }
bool IsBlankOrInternalNewTab(const std::string& url) {
  return url.empty() || url == "about:blank" || url == "chrome://newtab" || url == "chrome://newtab/";
}

struct FavoriteReleaseReceipt {
  FavoriteReleaseReceipt(); FavoriteReleaseReceipt(const FavoriteReleaseReceipt&) = delete;
  FavoriteReleaseReceipt& operator=(const FavoriteReleaseReceipt&) = delete;
  FavoriteReleaseReceipt(FavoriteReleaseReceipt&&) noexcept;
  FavoriteReleaseReceipt& operator=(FavoriteReleaseReceipt&&) noexcept;
  ~FavoriteReleaseReceipt();
  bool claimed = false; base::DictValue removed_favorite;
  std::optional<base::DictValue> removed_tombstone; std::string removed_prev_id; int removed_index = 0;
};
struct TabPlacement {
  std::string space_id, folder_id, essential_id, pinned_url = {}, pin_id = {}, pin_space = {}, pin_folder = {}, failed_create_pin_id = {};
  bool pin_synced = false, pin_removed = false;
  uint64_t loc_edit_gen = 0, bind_gen = 0, user_pin_intent_gen = 0, failed_create_store_ver = 0, failed_create_loc_edit_gen = 0;
};

""" + FAVORITES_HELPERS + r"""
class ZanInvarSidebar {
 public:
  friend class ZanSnapshotBatchGuard;
  BrowserWindowInterface* active_browser = nullptr;
  std::string active_profile_id_ = "Default", active_space_id_ = "s1", saved_window_space_, cached_favorites_profile_id_ = "Default";
  std::set<std::string> spaces_ = {"s1", "s2"};
  bool spaces_loaded_ = true; uint64_t next_pin_gen_ = 1;
  base::ListValue cached_spaces_, cached_folders_, cached_favorites_, cached_pins_;
  bool suppress_background_tab_toast_ = false;
  uint64_t AllocPinGen() { return next_pin_gen_++; }
  std::vector<std::pair<std::string, int>> pin_intents;
  void MarkExplicitUserPinIntent(const std::string& pid, int tid) { pin_intents.push_back({pid, tid}); }
  void OnPinBindingChanged(const std::string&, int) {}
  void SaveSessionTab(content::WebContents*) {}
  const TabPlacement* FindTabPlacement(const std::string& pid, int tid) const {
    auto p = tab_placements_by_profile_.find(pid);
    if (p == tab_placements_by_profile_.end()) return nullptr;
    auto t = p->second.find(tid);
    return t == p->second.end() ? nullptr : &t->second;
  }
  std::optional<std::string> FindFavoriteUrlById(const std::string& id) const;
  std::optional<int> FindBoundTabIndexForEssential(TabStripModel*, const std::string&, const std::string&) const;
  void BindTabToEssential(TabStripModel*, int, const std::string&, const std::string&, const std::string&);
  void UnbindEssentialTabs(const std::string&, const std::string&);
  const base::DictValue* FindFavorite(const std::string& id) const;
  void TakeFavorites(const std::string&, base::DictValue&);
  std::optional<int> OpenFavoriteInBackground(BrowserWindowInterface*, const std::string&);
  void HandleReorderFavorites(const base::DictValue&, int32_t, uint64_t);
  void HandleReleaseFavorite(const base::DictValue&, int32_t, uint64_t);
  std::string PlaceReleasedFavorite(int32_t, uint64_t, uint64_t, const std::string&, const base::DictValue&,
                                    const base::DictValue&, base::DictValue&, const std::string&, const std::string&,
                                    const std::string&);
  void BindPreCreatedFavoritePin(const std::string&, int, const std::string&, const std::string&,
                                 const std::string&, const std::string&, const base::DictValue&);
  PersistSpaceResult ResolvePersistSpaceState(const std::string&, std::string_view) const;
  std::string WhyFavoriteStays(const std::string&, const std::string&, const base::DictValue&) const;
  std::string ResolveTabPlace(const std::optional<std::string>&, std::optional<std::string>&) const;
  void AddFavorite(TabStripModel* model, const base::DictValue& params) {
    const std::string method = "addFavorite", pid = active_profile_id_;
    auto* store = ZanSharedStore::GetInstance();
    const int32_t reply_surface_id = 1;
    const uint64_t req_id = 1;
""" + ADD_FAVORITE + r"""
  }
  std::map<std::string, std::map<int, TabPlacement>> tab_placements_by_profile_;
  zan::TabUndoStack tab_undo_stack_; zan::SnapshotBatch snapshot_batch_; base::OneShotTimer snapshot_coalesce_timer_;
  int pushes = 0, toasts = 0; bool last_ok = false, replied = false; std::string last_val;
  std::function<void()> on_push; base::WeakPtrFactory<ZanInvarSidebar> weak_factory_{this};
  BrowserWindowInterface* GetActiveBrowser() const { return active_browser; }
  std::string GetActiveProfileId() const { return active_profile_id_; }
  std::string EffectiveSpaceId(std::set<std::string>* out) const { if (out) *out = spaces_; return active_space_id_.empty() ? "s1" : active_space_id_; }
  bool ProfileStoreWritable(Profile* prof, const std::string&, std::string* err) const {
    if (!prof || prof->otr || !prof->writable) { *err = prof ? prof->err : "profile_store_unavailable"; return false; }
    return true;
  }
  bool IsTabBoundToEssential(const std::string& pid, int tid) const {
    const TabPlacement* pl = FindTabPlacement(pid, tid); return pl && !pl->essential_id.empty();
  }
  std::optional<int> FindTabIndexById(TabStripModel* m, int id) const {
    if (!m) return std::nullopt;
    for (int i = 0; i < m->count(); ++i) if (m->GetWebContentsAt(i)->id == id) return i;
    return std::nullopt;
  }
  void PlaceTabInFolder(const std::string& pid, int tid, content::WebContents*, const std::string& sp, const std::string& fl) {
    auto& p = tab_placements_by_profile_[pid][tid]; p.space_id = sp; p.folder_id = fl;
    PushSnapshot();
  }
  void SaveWindowSpace(BrowserWindowInterface*, const std::string& sp) {
    saved_window_space_ = sp;
  }
  void ShowToastIfActive(const std::string&) { ++toasts; }
  void PushSnapshot() {
    if (snapshot_batch_.Hold()) return;
    snapshot_coalesce_timer_.Stop();
    ++pushes;
    if (auto cb = on_push) cb();
  }
  uint64_t mount_gen_ = 0;
  void Reply(int32_t, uint64_t, bool ok, const base::Value& v) {
    replied = true;
    last_ok = ok;
    last_val = v.is_string() ? v.GetString() : (ok ? "true" : "false");
  }
  void ReplyForMount(int32_t sid, uint64_t gen, uint64_t rid, bool ok,
                     const base::Value& v) {
    if (gen != mount_gen_) return;
    Reply(sid, rid, ok, v);
  }

  zan::SplitDragTabState ReadSplitDragTabState(TabStripModel* model,
                                               const std::string& pid,
                                               int tab_id) const;
  void HandlePairSplitTabs(TabStripModel* model,
                           const base::DictValue& params,
                           int32_t reply_surface_id,
                           uint64_t req_id);
  bool HandleUndoTabOperationShortcut();
  // (a Space deletion's undo and the redo key are the store's and the overlay's: counted here, run in the browser;
  // a folder deletion's undo is the store's too, its own steps in pinned_rows_host_test.py)
  int space_undos = 0;
  int close_tab_undos = 0;
  int redos = 0;
  std::vector<std::string> folder_undos;
  bool folder_undo_runs = true;
  bool UndoDeleteSpace(const std::string&, zan::DeleteSpaceUndoRecord) { ++space_undos; return true; }
  bool UndoSpaceIntoFolder(const std::string&, zan::SpaceIntoFolderUndoRecord) { ++space_undos; return true; }
  bool UndoCloseTab(const std::string&, zan::CloseTabUndoRecord) { ++close_tab_undos; return true; }
  bool UndoDeleteFolder(const std::string& pid, zan::DeleteFolderUndoRecord record) {
    folder_undos.push_back(pid + ":" + record.folder_id);
    return folder_undo_runs;
  }
  bool HandleRedoTabOperationShortcut() { ++redos; return true; }
  bool HandleUnhandledKey(uint32_t key_code, uint32_t mods);
  void HandleUnsplitTab(TabStripModel* model,
                        const base::DictValue& params,
                        int32_t reply_surface_id,
                        uint64_t req_id);

  void Dispatch(TabStripModel* model,
                const std::string& method,
                const base::DictValue& params) {
    replied = false;
    last_ok = false;
    last_val.clear();
    int32_t reply_surface_id = 1;
    uint64_t req_id = 1;
""" + DISPATCH + r"""
    // Fallback to classic moveTab (not unsplit)
    Reply(reply_surface_id, req_id, true, base::Value("classic_move"));
  }
};

""" + SPLIT_DRAG_IMPL + "\n" + UNHANDLED_KEY_IMPL + FAVORITES_IMPL + r"""

}  // namespace zan

struct World {
  Profile profile;
  std::unique_ptr<TabStripModel> model = std::make_unique<TabStripModel>();
  BrowserWindowInterface browser;
  std::unique_ptr<zan::ZanInvarSidebar> sidebar = std::make_unique<zan::ZanInvarSidebar>();

  World() {
    browser.profile = &profile; browser.model = model.get(); sidebar->active_browser = &browser;
    model->on_change = [this]() { if (sidebar) sidebar->PushSnapshot(); };
    for (const char* s : {"s1", "s2"}) { base::DictValue d; d.Set("id", s); d.Set("profileId", "Default"); sidebar->cached_spaces_.push_back(base::Value(d)); }
    base::DictValue f1; f1.Set("id", "f1"); f1.Set("spaceId", "s1"); sidebar->cached_folders_.push_back(base::Value(f1));
    base::DictValue f2; f2.Set("id", "f2"); f2.Set("spaceId", "s2"); sidebar->cached_folders_.push_back(base::Value(f2));
  }

  void AddTab(int id, std::string url = "https://example.com", bool pinned = false,
              std::string sp = "s1", std::string fl = "", std::string ess = "") {
    auto wc = std::make_unique<content::WebContents>();
    wc->id = id;
    wc->url = std::move(url);
    model->tabs.push_back(TabStripModel::Entry{std::move(wc), pinned, ""});
    sidebar->tab_placements_by_profile_["Default"][id] =
        zan::TabPlacement{std::move(sp), std::move(fl), std::move(ess)};
  }
};

int main() {
  auto make_pair = [](int src, int dst, const char* side = nullptr) {
    base::DictValue p;
    p.Set("sourceId", src);
    p.Set("targetId", dst);
    if (side) p.Set("side", side);
    return p;
  };
  // 1. OTR/migration gate: pure split/unsplit works in OTR, placement mutation rejected.
  {
    World w;
    w.profile.otr = true;
    w.AddTab(1, "https://a.test", false, "s1", "");
    w.AddTab(2, "https://b.test", false, "s1", "");
    w.AddTab(3, "https://c.test", false, "s1", "f1");

    w.sidebar->Dispatch(w.model.get(), "pairSplitTabs", make_pair(1, 2, "left"));
    Check(w.sidebar->last_ok && w.sidebar->pushes == 1, "OTR pure pair succeeds in 1 push");

    // Pure unsplit in OTR succeeds.
    w.sidebar->pushes = 0;
    base::DictValue u_ok;
    u_ok.Set("id", 1);
    u_ok.Set("unsplit", true);
    u_ok.Set("beforeId", 2);
    w.sidebar->Dispatch(w.model.get(), "moveTab", u_ok);
    Check(w.sidebar->last_ok && w.sidebar->pushes == 1, "OTR pure moveTab(unsplit) succeeds");

    // Pairing across folders in OTR requires ProfileStoreWritable -> rejected.
    w.sidebar->Dispatch(w.model.get(), "pairSplitTabs", make_pair(1, 3));
    Check(!w.sidebar->last_ok && w.sidebar->last_val == "profile_store_unavailable",
          "OTR pair aligning folder rejected");

    // Unsplit moving into folder in OTR -> rejected.
    base::DictValue u_otr_block;
    u_otr_block.Set("id", 1);
    u_otr_block.Set("folderId", "f1");
    w.sidebar->Dispatch(w.model.get(), "unsplitTab", u_otr_block);
    Check(!w.sidebar->last_ok && w.sidebar->last_val == "profile_store_unavailable",
          "OTR unsplit into folder rejected");
  }

  // 2. Blank / internal new tab blocked from entering folder in both RPCs.
  {
    World w;
    w.AddTab(1, "about:blank", false, "s1", "");
    w.AddTab(2, "https://b.test", false, "s1", "f1");
    w.sidebar->Dispatch(w.model.get(), "pairSplitTabs", make_pair(1, 2));
    Check(!w.sidebar->last_ok && w.sidebar->last_val == "invalid_url",
          "blank tab rejected from pairing into folder");

    base::DictValue u;
    u.Set("id", 1);
    u.Set("folderId", "f1");
    w.sidebar->Dispatch(w.model.get(), "unsplitTab", u);
    Check(!w.sidebar->last_ok && w.sidebar->last_val == "invalid_url",
          "blank tab rejected from unsplit into folder");
  }

  // 3. spaceId validation, folder/space mismatch, empty spaceId fallback, stale folder clear.
  {
    World w;
    w.AddTab(1, "https://a.test", false, "s1", "f1");
    w.AddTab(2, "https://b.test", false, "s1", "f1");

    // Unknown spaceId rejected.
    base::DictValue bad_sp;
    bad_sp.Set("id", 1);
    bad_sp.Set("spaceId", "no-such-space");
    w.sidebar->Dispatch(w.model.get(), "unsplitTab", bad_sp);
    Check(!w.sidebar->last_ok && w.sidebar->last_val == "space_not_found",
          "unknown spaceId rejected");

    // Folder/space mismatch rejected.
    base::DictValue mismatch;
    mismatch.Set("id", 1);
    mismatch.Set("folderId", "f1");
    mismatch.Set("spaceId", "s2");
    w.sidebar->Dispatch(w.model.get(), "unsplitTab", mismatch);
    Check(!w.sidebar->last_ok && w.sidebar->last_val == "invalid_move",
          "folder/space mismatch rejected");

    // Empty spaceId falls back to effective space ("s1"), never wipes space_id.
    base::DictValue empty_sp;
    empty_sp.Set("id", 1);
    empty_sp.Set("spaceId", "");
    w.sidebar->Dispatch(w.model.get(), "unsplitTab", empty_sp);
    Check(w.sidebar->last_ok &&
              w.sidebar->tab_placements_by_profile_["Default"][1].space_id == "s1",
          "empty spaceId falls back to effective space");

    // Changing space clears stale folder_id.
    base::DictValue move_sp;
    move_sp.Set("id", 1);
    move_sp.Set("spaceId", "s2");
    w.sidebar->Dispatch(w.model.get(), "unsplitTab", move_sp);
    Check(w.sidebar->last_ok &&
              w.sidebar->tab_placements_by_profile_["Default"][1].space_id == "s2" &&
              w.sidebar->tab_placements_by_profile_["Default"][1].folder_id.empty(),
          "switching space clears stale folder_id");

    // Same-pinned drag out of folder clears folder_id (both pinned & unpinned).
    w.AddTab(3, "https://c.test", true, "s1", "f1");
    base::DictValue same_pin;
    same_pin.Set("id", 3);
    same_pin.Set("pinned", true);
    w.sidebar->Dispatch(w.model.get(), "unsplitTab", same_pin);
    Check(w.sidebar->last_ok &&
              w.sidebar->tab_placements_by_profile_["Default"][3].folder_id.empty(),
          "pinned folder tab dragged to Pinned clears folder_id");

    base::DictValue same_unpin;
    same_unpin.Set("id", 2);
    same_unpin.Set("pinned", false);
    w.sidebar->Dispatch(w.model.get(), "unsplitTab", same_unpin);
    Check(w.sidebar->last_ok &&
              w.sidebar->tab_placements_by_profile_["Default"][2].folder_id.empty(),
          "unpinned folder tab dragged to Today clears folder_id");

    // Empty cached_spaces_ (OTR/first-run) still accepts spaceId == effective_space.
    w.sidebar->spaces_.clear();
    w.sidebar->active_space_id_ = "default";
    base::DictValue eff_sp;
    eff_sp.Set("id", 2);
    eff_sp.Set("spaceId", "default");
    w.sidebar->Dispatch(w.model.get(), "unsplitTab", eff_sp);
    Check(w.sidebar->last_ok &&
              w.sidebar->tab_placements_by_profile_["Default"][2].space_id == "default",
          "empty profile_spaces allows effective_space");
  }

  // 4. Essential protection & invalid params.
  {
    World w;
    w.AddTab(1, "https://a.test", true, "s1", "", "ess-1");
    w.AddTab(2, "https://b.test", false, "s1", "");

    w.sidebar->Dispatch(w.model.get(), "pairSplitTabs", make_pair(1, 2));
    const auto& paired = w.sidebar->tab_placements_by_profile_["Default"][1];
    Check(w.sidebar->last_ok && w.model->GetSplitForTab(0).has_value() &&
              paired.essential_id == "ess-1" && paired.folder_id.empty(),
          "a Favorite's tab pairs with any tab and stays the Favorite's");

    base::DictValue u_ess;
    u_ess.Set("id", 1);
    u_ess.Set("pinned", false);
    w.sidebar->Dispatch(w.model.get(), "unsplitTab", u_ess);
    Check(!w.sidebar->last_ok && w.sidebar->last_val == "invalid_move",
          "essential cannot unpin");

    base::DictValue bad_side = make_pair(1, 2);
    bad_side.Set("side", 42);
    w.sidebar->Dispatch(w.model.get(), "pairSplitTabs", bad_side);
    Check(!w.sidebar->last_ok && w.sidebar->last_val == "invalid_side",
          "non-string side rejected");

    base::DictValue bad_unsplit;
    bad_unsplit.Set("id", 2);
    bad_unsplit.Set("unsplit", "yes");
    w.sidebar->Dispatch(w.model.get(), "moveTab", bad_unsplit);
    Check(!w.sidebar->last_ok && w.sidebar->last_val == "invalid_move",
          "non-bool moveTab.unsplit rejected");
  }

  // 5. Cross-space activation in HandlePairSplitTabs syncs active_space_id_ & SaveWindowSpace.
  {
    World w;
    w.AddTab(1, "https://a.test", false, "s1", "");
    w.AddTab(2, "https://b.test", false, "s2", "");
    w.AddTab(3, "https://c.test", false, "s1", "");
    w.model->active = 2;  // tab 3 active
    w.sidebar->active_space_id_ = "s1";
    w.sidebar->Dispatch(w.model.get(), "pairSplitTabs", make_pair(1, 2, "left"));
    Check(w.sidebar->last_ok && w.sidebar->active_space_id_ == "s2" &&
              w.sidebar->saved_window_space_ == "s2",
          "cross-space pair syncs active_space_id_ and calls SaveWindowSpace");
  }

  // 6. !alive() strip switch mid-op flushes pending snapshot via RAII guard & returns true after AddToNewSplit.
  {
    World w;
    w.AddTab(1, "https://a.test", false, "s1", "");
    w.AddTab(2, "https://b.test", false, "s1", "");
    TabStripModel other_model;
    w.model->on_split = [&]() {
      w.browser.model = &other_model;  // strip switched away right after AddToNewSplit!
    };
    w.sidebar->Dispatch(w.model.get(), "pairSplitTabs", make_pair(1, 2));
    Check(w.sidebar->last_ok && w.sidebar->pushes == 1 &&
              w.sidebar->snapshot_batch_.depth == 0,
          "strip switch after AddToNewSplit flushes snapshot and returns true");
  }

  // 7. Re-entrant destruction of ZanInvarSidebar mid-mutation: zero UAF under ASan/UBSan.
  {
    World w;
    w.AddTab(1, "https://a.test", false, "s1", "");
    w.AddTab(2, "https://b.test", false, "s1", "");
    w.model->on_split = [&]() {
      w.sidebar.reset();  // destroy `this` inside AddToNewSplit!
    };
    w.sidebar->Dispatch(w.model.get(), "pairSplitTabs", make_pair(1, 2));
    Check(!w.sidebar, "re-entrant destroy inside AddToNewSplit exited cleanly");
  }

  {
    World w;
    w.AddTab(1, "https://a.test", false, "s1", "");
    w.AddTab(2, "https://b.test", false, "s1", "");
    w.model->tabs[0].split = "sp-1";
    w.model->tabs[1].split = "sp-1";
    w.model->on_remove_split = [&]() {
      w.sidebar.reset();  // destroy `this` inside RemoveSplit!
    };
    base::DictValue u;
    u.Set("id", 1);
    w.sidebar->Dispatch(w.model.get(), "unsplitTab", u);
    Check(!w.sidebar, "re-entrant destroy inside RemoveSplit exited cleanly");
  }

  // 8. A drag sequence end to end over the real handlers (one push each):
  //    pair, swap within the split, a third tab refused with the limit toast,
  //    unsplit before the former partner, a pair across the pinned boundary
  //    (placement aligned to the target), and unsplit + unpin + folder + move.
  {
    World w;
    w.AddTab(1, "https://a.test", true, "s1", "");
    w.AddTab(2, "https://b.test", false, "s1", "");
    w.AddTab(3, "https://c.test", false, "s1", "f1");
    w.AddTab(4, "https://d.test", false, "s1", "");
    w.model->active = 0;
    auto& sb = *w.sidebar;
    auto& tabs = w.model->tabs;
    auto at = [&](int id) { return *sb.FindTabIndexById(w.model.get(), id); };
    auto tab = [&](int id) -> TabStripModel::Entry& { return tabs[static_cast<size_t>(at(id))]; };
    auto folder = [&](int id) { return sb.tab_placements_by_profile_["Default"][id].folder_id; };
    auto run = [&](const char* method, base::DictValue p) {
      sb.pushes = 0;
      sb.Dispatch(w.model.get(), method, p);
      return sb.last_ok;
    };
    auto pair = [&](int source, int target, const char* side) {
      return run("pairSplitTabs", make_pair(source, target, side));
    };

    Check(pair(4, 2, "left") && sb.pushes == 1 && at(4) + 1 == at(2), "pair 4 left of 2");
    Check(pair(4, 2, "right") && sb.pushes == 1 && at(2) + 1 == at(4), "same split: swapped in one push");

    Check(!pair(3, 4, "right") && sb.toasts == 1 && sb.pushes == 0 && tab(3).split.empty(),
          "a third tab onto a split is refused with the limit toast, no push");

    auto move_unsplit = [&](int id, std::optional<bool> pinned, const char* fld,
                            const char* sp, int before_id) {
      base::DictValue req;
      req.Set("id", id);
      req.Set("unsplit", true);
      if (pinned) req.Set("pinned", *pinned);
      if (fld) req.Set("folderId", fld);
      if (sp) req.Set("spaceId", sp);
      if (before_id >= 0) req.Set("beforeId", before_id);
      return run("moveTab", std::move(req));
    };
    Check(move_unsplit(4, std::nullopt, nullptr, nullptr, 2) && sb.pushes == 1,
          "unsplit 4 before its former partner");
    Check(tab(4).split.empty() && tab(2).split.empty() && at(4) + 1 == at(2),
          "both unsplit, 4 before 2");
    sb.pin_intents.clear();
    Check(pair(3, 1, "left") && sb.pushes == 1 && at(3) == 0 && at(1) == 1,
          "unpinned 3 left of pinned 1");
    Check(tab(3).pinned && tab(1).pinned && folder(3).empty() &&
              sb.pin_intents.size() == 1 &&
              sb.pin_intents[0] == std::pair<std::string, int>{"Default", 3},
          "3 aligned to 1: pinned, out of f1, recorded 1 pin intent");
    sb.pin_intents.clear();
    Check(move_unsplit(3, false, "f1", "s1", 2) && sb.pushes == 1 &&
              sb.pin_intents.empty(),
          "unsplit + unpin + folder + move in one push without pin intent");
    Check(!tab(3).pinned && tab(3).split.empty() && tab(1).split.empty() &&
              folder(3) == "f1" && at(3) + 1 == at(2),
          "3 unpinned, unsplit, in f1, right before 2");
    Check(move_unsplit(1, true, nullptr, nullptr, -1) && sb.pushes == 1 &&
              tab(1).pinned && sb.pin_intents.empty(),
          "already-pinned moveTab (unsplit=true) succeeds without pin intent");
    sb.pin_intents.clear();
    Check(pair(1, 2, "left") && !tab(1).pinned && sb.pin_intents.empty(),
          "unpinning 1 onto unpinned 2 records no pin intent");
    Check(sb.HandleUndoTabOperationShortcut() && tab(1).pinned &&
              sb.pin_intents.size() == 1 &&
              sb.pin_intents[0] == std::pair<std::string, int>{"Default", 1},
          "undo restoring pinned 1 records pin intent");

    // Production HandlePairSplitTabs -> HandleUndoTabOperationShortcut round-trip:
    // pair unpinned tab 3 (in f1, s1) onto pinned tab 1 (s1), then undo restores
    // split removal, unpinned state, folder f1, original index, and active tab.
    const int pre_idx_3 = at(3);
    w.model->ActivateTabAt(at(2));
    Check(pair(3, 1, "left") && tab(3).pinned && !tab(3).split.empty() &&
              tab(3).split == tab(1).split && folder(3).empty(),
          "pair 3 onto 1 before undo");
    sb.pushes = 0;
    Check(sb.HandleUndoTabOperationShortcut() && sb.pushes == 1,
          "undo pair split succeeds in one snapshot push");
    Check(tab(3).split.empty() && tab(1).split.empty() && !tab(3).pinned &&
              folder(3) == "f1" && at(3) == pre_idx_3 &&
              w.model->GetActiveWebContents()->id == 2,
          "undo restored split, pinned, folder, index, and active tab");
    Check(!sb.HandleUndoTabOperationShortcut(),
          "stale/empty undo stack returns false");

    // Production HandleUnhandledKey returns true only when an undoable entry
    // was actually consumed (macOS Cmd+Z = keycode 6, mods 8; Windows Ctrl+Z =
    // VK 'Z' 0x5A, mods 2), and false on empty stack or non-undo shortcuts.
    const uint32_t undo_key = BUILDFLAG(IS_MAC) ? 6u : 0x5Au;
    const uint32_t undo_mods = BUILDFLAG(IS_MAC) ? 8u : 2u;
    const uint32_t other_key = BUILDFLAG(IS_MAC) ? 13u : 0x57u;
    Check(pair(3, 1, "left") && !tab(3).split.empty(),
          "pair 3 onto 1 before HandleUnhandledKey test");
    Check(!sb.HandleUnhandledKey(other_key, undo_mods) && !tab(3).split.empty(),
          "non-undo shortcut returns false and leaves split intact");
    Check(sb.HandleUnhandledKey(undo_key, undo_mods) && tab(3).split.empty() &&
              tab(1).split.empty() && !tab(3).pinned && folder(3) == "f1" &&
              at(3) == pre_idx_3,
          "Cmd/Ctrl+Z via HandleUnhandledKey consumes event (returns true) and undoes split");
    Check(!sb.HandleUnhandledKey(undo_key, undo_mods),
          "Cmd/Ctrl+Z via HandleUnhandledKey returns false when undo stack is empty");

    // A folder's deletion on the stack goes to its own undo, with this
    // Profile's id and its record; one that cannot be undone any more (the
    // folder back already) is passed over for the entry under it.
    const auto folder_deleted = [](const char* id) {
      zan::TabUndoEntry entry;
      entry.kind = zan::TabUndoOpKind::kDeleteFolder;
      entry.delete_folder.folder_id = id;
      entry.delete_folder.snapshot_json = "{}";
      return entry;
    };
    sb.tab_undo_stack_.Push("Default", folder_deleted("f1"));
    sb.tab_undo_stack_.Push("Work", folder_deleted("other-profile"));
    Check(sb.HandleUnhandledKey(undo_key, undo_mods) &&
              sb.folder_undos == std::vector<std::string>{"Default:f1"} &&
              sb.space_undos == 0 && sb.close_tab_undos == 0,
          "Cmd/Ctrl+Z undoes this Profile's folder deletion, and nothing else");
    Check(!sb.HandleUndoTabOperationShortcut() && sb.folder_undos.size() == 1,
          "a folder deletion is undone once");
    Check(pair(3, 1, "left") && !tab(3).split.empty(), "pair 3 onto 1 under a folder deletion");
    sb.tab_undo_stack_.PushUndoPreservingRedo("Default", folder_deleted("f2"));
    sb.folder_undo_runs = false;
    Check(sb.HandleUndoTabOperationShortcut() && sb.folder_undos.size() == 2 &&
              sb.folder_undos.back() == "Default:f2" && tab(3).split.empty(),
          "a folder deletion that cannot be undone is passed over: the split under it is");
    Check(!sb.HandleUndoTabOperationShortcut() && sb.folder_undos.size() == 2,
          "and both entries are spent");
    sb.folder_undo_runs = true;

    // Closing a tab before the split must not shift the undone tab to the wrong
    // index: [1(p), 10, 11, 12, 13, 14] -> pair 13 right of 14 -> close 10 ->
    // undo must restore 13 between 12 and 14 (not after 14).
    {
      World w2;
      w2.AddTab(1, "https://p.test", true, "s1", "");
      w2.AddTab(10, "https://t0.test", false, "s1", "");
      w2.AddTab(11, "https://t1.test", false, "s1", "");
      w2.AddTab(12, "https://t2.test", false, "s1", "");
      w2.AddTab(13, "https://t3.test", false, "s1", "");
      w2.AddTab(14, "https://t4.test", false, "s1", "");
      w2.model->active = 5;
      auto& sb2 = *w2.sidebar;
      auto at2 = [&](int id) { return *sb2.FindTabIndexById(w2.model.get(), id); };
      sb2.Dispatch(w2.model.get(), "pairSplitTabs", make_pair(13, 14, "right"));
      Check(sb2.last_ok &&
                w2.model->tabs[static_cast<size_t>(at2(13))].split ==
                    w2.model->tabs[static_cast<size_t>(at2(14))].split &&
                !w2.model->tabs[static_cast<size_t>(at2(13))].split.empty(),
            "anchor test: paired 13 right of 14");
      // Close tab 10 (index 1) before undoing.
      w2.model->tabs.erase(w2.model->tabs.begin() + at2(10));
      Check(sb2.HandleUndoTabOperationShortcut(),
            "anchor test: undo succeeds after earlier tab closed");
      Check(w2.model->tabs[static_cast<size_t>(at2(13))].split.empty() &&
                w2.model->tabs[static_cast<size_t>(at2(14))].split.empty() &&
                at2(12) + 1 == at2(13) && at2(13) + 1 == at2(14),
            "anchor test: 13 restored between 12 and 14 instead of shifting past 14");
    }
  }

  // Favorites carried in and out of their grid.
  {
    auto& store = *zan::ZanSharedStore::GetInstance();
    const auto favorite = [](std::string id, std::string url) {
      base::DictValue f; f.Set("id", id); f.Set("url", url); f.Set("title", id); return base::Value(f);
    };
    // Tabs 1 (Favorite b's), 2 pinned, 3 pinned in f1, 4 and 5 in Today.
    const auto fresh = [&](World& w) {
      store.favorites.clear(); store.pinned_tabs.clear();
      for (const char* id : {"a", "b", "c"}) store.favorites.Append(favorite(id, std::string("https://") + id + ".test/"));
      store.refuse.clear(); store.writes = 0; store.hold = false; store.answers.clear();
      w.sidebar->cached_favorites_ = store.favorites; w.sidebar->cached_pins_.clear();
      w.AddTab(1, "https://b.test/deep", true, "s1", "", "b"); w.AddTab(2, "https://p.test", true);
      w.AddTab(3, "https://q.test", true, "s1", "f1"); w.AddTab(4, "https://t.test"); w.AddTab(5, "https://u.test");
      w.model->active = 3;
    };
    const auto strip = [](World& w) {
      std::string out;
      for (int i = 0; i < w.model->count(); ++i)
        out += (i ? "," : "") + std::to_string(w.model->GetWebContentsAt(i)->id) + (w.model->IsTabPinned(i) ? "p" : "");
      return out;
    };
    const auto release = [](World& w, const char* id, bool pinned, const char* folder, std::optional<int> before) {
      base::DictValue p; p.Set("id", id); p.Set("pinned", pinned); p.Set("folderId", folder); p.Set("spaceId", "s1");
      if (before) p.Set("beforeId", *before);
      w.sidebar->pushes = 0; w.sidebar->last_val.clear(); w.sidebar->HandleReleaseFavorite(p, 1, 1);
    };
    {
      World w; fresh(w);
      base::DictValue p; base::ListValue ids;
      for (const char* id : {"c", "a", "b"}) ids.Append(id);
      p.Set("ids", ids); w.sidebar->HandleReorderFavorites(p, 1, 1);
      Check(w.sidebar->last_ok && store.Order() == "c,a,b" && w.sidebar->pushes == 1 &&
                zan::ZanSharedStore::Id(w.sidebar->cached_favorites_[0]) == "c" && strip(w) == "1p,2p,3p,4,5",
            "a new order is kept, told once, and moves no tab");
      w.sidebar->HandleReorderFavorites({}, 1, 1);
      Check(!w.sidebar->last_ok && w.sidebar->last_val == "missing_ids", "no ids is refused");
    }
    {
      World w; fresh(w);
      content::WebContents* page = w.model->GetWebContentsAt(0);
      release(w, "b", false, "", 5);
      Check(w.sidebar->last_ok && store.Order() == "a,c" && strip(w) == "2p,3p,4,1,5" &&
                w.model->GetWebContentsAt(3) == page && page->url == "https://b.test/deep" &&
                w.sidebar->tab_placements_by_profile_["Default"][1].essential_id.empty() && w.model->active == 2,
            "an open Favorite's own page goes to Today where it was let go, the page shown kept");
      Check(w.sidebar->pushes == 1, "leaving Favorites is told once, whole");
    }
    {
      World w; fresh(w);
      const int loaded = chrome::made;
      release(w, "a", true, "f1", std::nullopt);
      const int id = chrome::next_id - 1;
      Check(w.sidebar->last_ok && store.Order() == "b,c" && chrome::made == loaded &&
                strip(w) == "1p,2p,3p," + std::to_string(id) + "p,4,5" && w.model->GetWebContentsAt(3)->asleep &&
                w.sidebar->tab_placements_by_profile_["Default"][id].folder_id == "f1" && w.model->active == 4 &&
                w.sidebar->pushes == 1,
            "an unopened Favorite goes into a folder asleep, its page not loaded");
      release(w, "c", true, "", 2);
      Check(strip(w) == "1p," + std::to_string(id + 1) + "p,2p,3p," + std::to_string(id) + "p,4,5",
            "and into Pinned before the row it was let go over");
    }
    {
      World w; fresh(w);
      store.refuse = "write_failed"; release(w, "a", false, "", std::nullopt);
      Check(!w.sidebar->last_ok && w.sidebar->last_val == "write_failed" && strip(w) == "1p,2p,3p,4,5",
            "a refused write makes and moves nothing");
      release(w, "gone", false, "", std::nullopt);
      Check(!w.sidebar->last_ok && w.sidebar->last_val == "favorite_not_found" && store.writes == 1,
            "a Favorite no longer there is refused before any write");
    }
    // What changes between the write that takes a Favorite out and its answer.
    const auto stays = [&](World& w, const char* why) {
      return !w.sidebar->last_ok && w.sidebar->last_val == why && store.Order() == "a,b,c" && strip(w) == "1p,2p,3p,4,5" &&
             w.sidebar->tab_placements_by_profile_["Default"][1].essential_id == "b" &&
             w.sidebar->cached_favorites_.size() == 3 && !w.sidebar->snapshot_batch_.Hold();
    };
    for (const char* id : {"a", "b", "c"}) {
      const auto by_then = [&](const char* folder, auto change, const char* why, const char* what) {
        World w; fresh(w); store.hold = true;
        release(w, id, true, folder, std::nullopt);
        Check(store.Order().size() == 3, "it left Favorites with that write");
        change(w); store.Settle();
        Check(w.sidebar ? stays(w, why) : store.Order() == "a,b,c", what);
      };
      by_then("", [](World& w) { w.sidebar->active_profile_id_ = "Work"; }, "profile_window_closed",
              "a window on another Profile by then puts it back in its slot");
      by_then("", [](World& w) { w.sidebar->active_browser = nullptr; }, "profile_window_closed", "and one with no browser");
      by_then("", [](World& w) { w.sidebar.reset(); }, "", "and one closed");
      by_then("f1", [](World& w) { w.sidebar->cached_folders_.clear(); }, "folder_not_found",
              "and one whose folder is gone, before any tab is made or let go");
      World w;
      fresh(w);
      release(w, id, true, "gone", std::nullopt);
      Check(stays(w, "folder_not_found") && store.writes == 0, "a folder gone before is refused before any write");
    }
    {
      World w; fresh(w); store.hold = true; release(w, "a", true, "", std::nullopt);
      w.sidebar.reset(); zan::profile_deleted = true; store.Settle();
      Check(store.Order() == "b,c" && store.writes == 1, "a Profile being deleted is not written again");
      zan::profile_deleted = false;
    }
    {
      World w; fresh(w); chrome::refuse_restored = true; release(w, "a", true, "", std::nullopt); chrome::refuse_restored = false;
      Check(stays(w, "tab_create_failed"), "a tab that cannot be made leaves it a Favorite");
      w.model->GetWebContentsAt(0)->url = "chrome://newtab/"; release(w, "b", true, "f1", std::nullopt);
      Check(stays(w, "invalid_url") && store.writes == 2, "so does a page no folder takes");
      release(w, "b", true, "f2", std::nullopt);
      Check(stays(w, "invalid_move") && store.writes == 2, "and a folder of another Space");
    }
    for (const char* id : {"a", "b"}) {
      World w; fresh(w); store.hold = true; release(w, id, true, "", std::nullopt); release(w, id, true, "", std::nullopt);
      std::vector<bool> told; auto answers = std::exchange(store.answers, {});
      for (auto& answer : answers) { answer(); told.push_back(w.sidebar->last_ok); }
      Check(answers.size() == 2 && told[0] && !told[1] && w.sidebar->last_val == "favorite_not_found" &&
                w.model->count() == (id[0] == 'a' ? 6 : 5) && store.Order() == (id[0] == 'a' ? "b,c" : "a,c") && store.writes == 2,
            "let go twice at once it makes one tab, and is not brought back");
    }
    {
      World w; fresh(w);
      base::DictValue p; p.Set("url", "https://t.test/"); p.Set("title", "T"); p.Set("tabId", 4); p.Set("beforeFavoriteId", "b");
      w.sidebar->AddFavorite(w.model.get(), p);
      Check(w.sidebar->last_ok && store.Order() == "a,fav-t.test/,b,c" && store.writes == 1 &&
                w.sidebar->tab_placements_by_profile_["Default"][4].essential_id == "fav-t.test/",
            "a tab let go in the grid is a Favorite at that slot, in one write");
      base::DictValue last; last.Set("url", "https://u.test/"); last.Set("tabId", 5); last.Set("beforeFavoriteId", "no-longer-there");
      w.sidebar->AddFavorite(w.model.get(), last);
      Check(w.sidebar->last_ok && store.Order() == "a,fav-t.test/,b,c,fav-u.test/", "else after them all");
    }
    {
      World w; fresh(w);
      w.sidebar->pushes = 0;
      const auto at = w.sidebar->OpenFavoriteInBackground(&w.browser, "a");
      Check(at && w.model->IsTabPinned(*at) && w.sidebar->pushes == 1 && w.model->GetWebContentsAt(w.model->active)->id == 4,
            "a Favorite opened to drop on a page is told once, already the Favorite's, the page shown kept");
    }
    // P1-3 & P2: invalid current space `gone` -> zero write; space switch mid-write still lands in s1; pin + cleanup fields aligned.
    {
      World w; fresh(w);
      w.sidebar->active_space_id_ = "gone";
      base::DictValue p; p.Set("id", "a"); p.Set("pinned", true); p.Set("spaceId", "");
      w.sidebar->HandleReleaseFavorite(p, 1, 1);
      Check(!w.sidebar->last_ok && w.sidebar->last_val == "space_not_found" && store.writes == 0 && store.Order() == "a,b,c" &&
                store.pinned_tabs.empty(), "invalid current space gone refuses before write and keeps Favorite");
    }
    {
      World w; fresh(w);
      auto& pl1 = w.sidebar->tab_placements_by_profile_["Default"][1];
      pl1.user_pin_intent_gen = 99; pl1.failed_create_pin_id = "stale"; pl1.failed_create_store_ver = 7; pl1.failed_create_loc_edit_gen = 8;
      store.hold = true;
      base::DictValue p; p.Set("id", "b"); p.Set("pinned", true); p.Set("spaceId", "");
      w.sidebar->HandleReleaseFavorite(p, 1, 1);
      w.sidebar->active_space_id_ = "s2";
      store.Settle();
      const auto& pl = w.sidebar->tab_placements_by_profile_["Default"][1];
      const base::DictValue* sp = store.pinned_tabs.size() == 1 ? store.pinned_tabs[0].GetIfDict() : nullptr;
      Check(w.sidebar->last_ok && pl.space_id == "s1" && pl.pin_space == "s1" && pl.pin_synced && !pl.pin_id.empty() &&
                sp && *sp->FindString("id") == pl.pin_id && *sp->FindString("spaceId") == "s1" &&
                w.sidebar->cached_pins_.size() == 1 && pl.user_pin_intent_gen == 0 && pl.failed_create_pin_id.empty() &&
                pl.failed_create_store_ver == 0 && pl.failed_create_loc_edit_gen == 0,
            "space switch mid-write still lands in s1 with committed pin and cleanup fields aligned");
    }
  }

  std::cout << "SPLIT_DRAG_HOST_TEST_OK: " << g_checks << " checks passed\n";
  return 0;
}
"""


def main() -> int:
    compile_and_run(HARNESS.replace("__TEST_IS_MAC__", "1"), "split_drag_host_test_mac", prefix="zan_split_drag_host_")
    compile_and_run(HARNESS.replace("__TEST_IS_MAC__", "0"), "split_drag_host_test_win", prefix="zan_split_drag_host_")
    return 0


if __name__ == "__main__":
    sys.exit(main())
