#!/usr/bin/env python3
"""Production C++20 host test of split-drag RPCs (`pairSplitTabs`, `unsplitTab`,
and `moveTab` with `"unsplit": true`).

Extracts and compiles the real production `ZanTabBatchStripWatch`,
`ZanSnapshotBatchGuard`, `ReadSplitDragTabState`, `HandlePairSplitTabs`,
`HandleUnsplitTab`, and `HandleInvokeJson` dispatch from `zan_invar_sidebar.cc`
under -Wall -Wextra -Werror (and ASan/UBSan on macOS/Linux).
Evidence tier: Mock host (production sidebar methods; no Chromium).
"""

import sys

import chromium_test_stubs as stubs
from cpp_host_harness import ZAN_DIR, compile_and_run, extract_slice as take

SIDEBAR_CC = (ZAN_DIR / "zan_invar_sidebar.cc").read_text(encoding="utf-8")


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

HARNESS = stubs.STD_INCLUDES + r"""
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
}  // namespace base

struct GURL {
  std::string s;
  const std::string& spec() const { return s; }
};

namespace content {
struct WebContents {
  int id = 0;
  std::string url = "https://example.com";
  bool placeholder = false;
  GURL GetVisibleURL() const { return GURL{url}; }
};
}  // namespace content

""" + stubs.TAB_STRIP_TYPES + r"""
namespace split_tabs {
struct SplitTabVisualData {};
enum class SplitTabCreatedSource { kTabContextMenu, kDragAndDropTab };
}  // namespace split_tabs

struct Profile {
  bool otr = false;
  bool writable = true;
  std::string err = "profile_store_unavailable";
};

class TabStripModel {
 public:
""" + stubs.TAB_STRIP_MEMBERS + r"""
  int next_split = 1;
  std::function<void()> on_split;
  std::function<void()> on_pin;
  std::function<void()> on_remove_split;
  std::function<void()> on_reverse;

  int IndexOfFirstNonPinnedTab() const {
    int i = 0;
    while (i < count() && tabs[static_cast<size_t>(i)].pinned) ++i;
    return i;
  }
  void ActivateTabAt(int i) {
    active = i;
    if (auto cb = on_change) cb();
  }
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
};

namespace zan {

bool IsEmptyPlaceholderTab(content::WebContents* wc) {
  return wc && wc->placeholder;
}

bool IsBlankOrInternalNewTab(const std::string& url) {
  return url.empty() || url == "about:blank" || url == "chrome://newtab" ||
         url == "chrome://newtab/";
}

struct TabPlacement {
  std::string space_id;
  std::string folder_id;
  std::string essential_id;
};

class ZanInvarSidebar {
 public:
  friend class ZanSnapshotBatchGuard;
  BrowserWindowInterface* active_browser = nullptr;
  std::string active_profile_id_ = "Default";
  std::string active_space_id_ = "s1";
  std::string saved_window_space_;
  std::set<std::string> spaces_ = {"s1", "s2"};
  std::string cached_favorites_profile_id_ = "Default";
  base::ListValue cached_folders_;
  std::map<std::string, std::map<int, TabPlacement>> tab_placements_by_profile_;
  zan::TabUndoStack tab_undo_stack_;
  zan::SnapshotBatch snapshot_batch_;
  base::OneShotTimer snapshot_coalesce_timer_;
  int pushes = 0;
  int toasts = 0;
  bool last_ok = false;
  std::string last_val;
  bool replied = false;
  std::function<void()> on_push;
  base::WeakPtrFactory<ZanInvarSidebar> weak_factory_{this};

  BrowserWindowInterface* GetActiveBrowser() const { return active_browser; }
  std::string GetActiveProfileId() const { return active_profile_id_; }
  std::string EffectiveSpaceId(std::set<std::string>* out) const {
    if (out) *out = spaces_;
    return active_space_id_.empty() ? "s1" : active_space_id_;
  }
  bool ProfileStoreWritable(Profile* prof, const std::string&, std::string* err) const {
    if (!prof || prof->otr || !prof->writable) {
      *err = prof ? prof->err : "profile_store_unavailable";
      return false;
    }
    return true;
  }
  bool IsTabBoundToEssential(const std::string& pid, int tid) const {
    auto pit = tab_placements_by_profile_.find(pid);
    if (pit == tab_placements_by_profile_.end()) return false;
    auto tit = pit->second.find(tid);
    return tit != pit->second.end() && !tit->second.essential_id.empty();
  }
  std::optional<int> FindTabIndexById(TabStripModel* m, int id) const {
    if (!m) return std::nullopt;
    for (int i = 0; i < m->count(); ++i)
      if (m->GetWebContentsAt(i)->id == id) return i;
    return std::nullopt;
  }
  void PlaceTabInFolder(const std::string& pid, int tid, content::WebContents*,
                        const std::string& sp, const std::string& fl) {
    auto& p = tab_placements_by_profile_[pid][tid];
    p.space_id = sp;
    p.folder_id = fl;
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
  void Reply(int32_t, uint64_t, bool ok, const base::Value& v) {
    replied = true;
    last_ok = ok;
    last_val = v.is_string() ? v.GetString() : (ok ? "true" : "false");
  }

  zan::SplitDragTabState ReadSplitDragTabState(TabStripModel* model,
                                               const std::string& pid,
                                               int tab_id) const;
  void HandlePairSplitTabs(TabStripModel* model,
                           const base::DictValue& params,
                           int32_t reply_surface_id,
                           uint64_t req_id);
  bool HandleUndoTabOperationShortcut();
  // (a Space deletion's undo and the redo key are the store's and the overlay's: counted here, run in the browser)
  int space_undos = 0;
  int close_tab_undos = 0;
  int redos = 0;
  bool UndoDeleteSpace(const std::string&, zan::DeleteSpaceUndoRecord) { ++space_undos; return true; }
  bool UndoCloseTab(const std::string&, zan::CloseTabUndoRecord) { ++close_tab_undos; return true; }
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

""" + SPLIT_DRAG_IMPL + "\n" + UNHANDLED_KEY_IMPL + r"""

}  // namespace zan

struct World {
  Profile profile;
  std::unique_ptr<TabStripModel> model = std::make_unique<TabStripModel>();
  BrowserWindowInterface browser;
  std::unique_ptr<zan::ZanInvarSidebar> sidebar = std::make_unique<zan::ZanInvarSidebar>();

  World() {
    browser.profile = &profile;
    browser.model = model.get();
    sidebar->active_browser = &browser;
    model->on_change = [this]() {
      if (sidebar) sidebar->PushSnapshot();
    };
    base::DictValue f1;
    f1.Set("id", "f1");
    f1.Set("spaceId", "s1");
    sidebar->cached_folders_.push_back(base::Value(f1));
    base::DictValue f2;
    f2.Set("id", "f2");
    f2.Set("spaceId", "s2");
    sidebar->cached_folders_.push_back(base::Value(f2));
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
  // 1. OTR/migration gate: pure split/unsplit works in OTR, placement mutation rejected.
  {
    World w;
    w.profile.otr = true;
    w.AddTab(1, "https://a.test", false, "s1", "");
    w.AddTab(2, "https://b.test", false, "s1", "");
    w.AddTab(3, "https://c.test", false, "s1", "f1");

    base::DictValue p_ok;
    p_ok.Set("sourceId", 1);
    p_ok.Set("targetId", 2);
    p_ok.Set("side", "left");
    w.sidebar->Dispatch(w.model.get(), "pairSplitTabs", p_ok);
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
    base::DictValue p_otr_block;
    p_otr_block.Set("sourceId", 1);
    p_otr_block.Set("targetId", 3);
    w.sidebar->Dispatch(w.model.get(), "pairSplitTabs", p_otr_block);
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

    base::DictValue p;
    p.Set("sourceId", 1);
    p.Set("targetId", 2);
    w.sidebar->Dispatch(w.model.get(), "pairSplitTabs", p);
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

    base::DictValue p_ess;
    p_ess.Set("sourceId", 1);
    p_ess.Set("targetId", 2);
    w.sidebar->Dispatch(w.model.get(), "pairSplitTabs", p_ess);
    Check(!w.sidebar->last_ok && w.sidebar->last_val == "cannot_split",
          "essential cannot pair into unpinned");

    base::DictValue u_ess;
    u_ess.Set("id", 1);
    u_ess.Set("pinned", false);
    w.sidebar->Dispatch(w.model.get(), "unsplitTab", u_ess);
    Check(!w.sidebar->last_ok && w.sidebar->last_val == "invalid_move",
          "essential cannot unpin");

    base::DictValue bad_side;
    bad_side.Set("sourceId", 1);
    bad_side.Set("targetId", 2);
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

    base::DictValue p;
    p.Set("sourceId", 1);
    p.Set("targetId", 2);
    p.Set("side", "left");
    w.sidebar->Dispatch(w.model.get(), "pairSplitTabs", p);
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
    base::DictValue p;
    p.Set("sourceId", 1);
    p.Set("targetId", 2);
    w.sidebar->Dispatch(w.model.get(), "pairSplitTabs", p);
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
    base::DictValue p;
    p.Set("sourceId", 1);
    p.Set("targetId", 2);
    w.sidebar->Dispatch(w.model.get(), "pairSplitTabs", p);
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
      base::DictValue p;
      p.Set("sourceId", source);
      p.Set("targetId", target);
      p.Set("side", side);
      return run("pairSplitTabs", std::move(p));
    };

    Check(pair(4, 2, "left") && sb.pushes == 1 && at(4) + 1 == at(2), "pair 4 left of 2");
    Check(!tab(4).split.empty() && tab(4).split == tab(2).split, "4 and 2 share a split");
    Check(w.model->GetActiveWebContents()->id == 4, "activates the source when neither was shown");

    Check(pair(4, 2, "right") && sb.pushes == 1 && at(2) + 1 == at(4), "same split: swapped in one push");

    Check(!pair(3, 4, "right") && sb.toasts == 1 && sb.pushes == 0 && tab(3).split.empty(),
          "a third tab onto a split is refused with the limit toast, no push");

    base::DictValue out;
    out.Set("id", 4);
    out.Set("unsplit", true);
    out.Set("beforeId", 2);
    Check(run("moveTab", std::move(out)) && sb.pushes == 1, "unsplit 4 before its former partner");
    Check(tab(4).split.empty() && tab(2).split.empty() && at(4) + 1 == at(2), "both unsplit, 4 before 2");

    Check(pair(3, 1, "left") && sb.pushes == 1 && at(3) == 0 && at(1) == 1, "unpinned 3 left of pinned 1");
    Check(tab(3).pinned && tab(1).pinned && folder(3).empty(), "3 aligned to 1: pinned, out of f1");

    base::DictValue back;
    back.Set("id", 3);
    back.Set("unsplit", true);
    back.Set("pinned", false);
    back.Set("folderId", "f1");
    back.Set("spaceId", "s1");
    back.Set("beforeId", 2);
    Check(run("moveTab", std::move(back)) && sb.pushes == 1, "unsplit + unpin + folder + move in one push");
    Check(!tab(3).pinned && tab(3).split.empty() && tab(1).split.empty() && folder(3) == "f1" &&
              at(3) + 1 == at(2),
          "3 unpinned, unsplit, in f1, right before 2");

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
      base::DictValue p;
      p.Set("sourceId", 13);
      p.Set("targetId", 14);
      p.Set("side", "right");
      sb2.Dispatch(w2.model.get(), "pairSplitTabs", p);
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
