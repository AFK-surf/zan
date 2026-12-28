#ifndef CHROME_BROWSER_UI_ZAN_ZAN_TAB_BATCH_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_TAB_BATCH_POLICY_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace zan {

// Pure, Chromium-free rules of the sidebar's batch actions (`batchTabs`), the
// host half of ui/packages/zan_shell/src/batch_menu.pion: a batch names the
// tabs selected in one window, Profile and Space, in the sidebar's order, and
// runs only when every one of them is still a tab drawn there
// (`VerifyTabBatch`, the rule of batch_verify / sidebar_list_keys_of), then on
// the ones its op changes (`PlanTabBatch`). Never on what is left of it.

enum class TabBatchOp { kClose, kPin, kUnpin, kMute, kUnmute, kFolder, kSpace, kSplit };

inline std::optional<TabBatchOp> ParseTabBatchOp(std::string_view op) {
  if (op == "close") return TabBatchOp::kClose;
  if (op == "pin") return TabBatchOp::kPin;
  if (op == "unpin") return TabBatchOp::kUnpin;
  if (op == "mute") return TabBatchOp::kMute;
  if (op == "unmute") return TabBatchOp::kUnmute;
  if (op == "folder") return TabBatchOp::kFolder;
  if (op == "space") return TabBatchOp::kSpace;
  if (op == "split") return TabBatchOp::kSplit;
  return std::nullopt;
}

// One tab of the window's strip, in strip order, as the snapshot tells it.
struct TabBatchTab {
  int id = -1;
  std::string space_id;   // its placement's Space ("" none)
  std::string folder_id;  // its placement's folder ("" none)
  std::string split_id;   // "" when not in a split
  bool pinned = false;
  bool muted = false;
  // Its address as the folder rules read it: one the sidebar files (the
  // sidebar's shell_url_copyable, the host's ShouldCopyTabUrl), and one the
  // single moveTabToFolder refuses outright (IsBlankOrInternalNewTab).
  bool copyable = true;
  bool refused_by_folder = false;
  bool archive_pending = false;  // closing into the archive now
};

struct TabBatchFolder {
  std::string id;
  std::string space_id;
  bool collapsed = false;
  std::string parent_id = "";
};

// The window as the sidebar draws it now.
struct TabBatchView {
  std::string window_id;
  std::string profile_id;
  std::string space_id;                  // the effective Space
  std::set<std::string> profile_spaces;  // the Spaces of this Profile
  int active_id = -1;
  std::vector<TabBatchTab> tabs;         // placeholders left out
  std::vector<TabBatchFolder> folders;   // this Profile's
};

struct TabBatchRequest {
  TabBatchOp op = TabBatchOp::kClose;
  std::string window_id;
  std::string profile_id;
  std::string space_id;
  std::vector<int> ids;
  std::string folder_id;  // kFolder: the folder ("" takes them out)
  std::string to_space;   // kSpace: another Space of this Profile
};

// Whether a tab placed in `space` is drawn in `view`'s Space (model.pion: an
// unplaced tab, or one placed in a Space that is not this Profile's, is).
inline bool TabBatchInSpace(const TabBatchView& view, const std::string& space) {
  return view.space_id.empty() || space.empty() ||
         !view.profile_spaces.contains(space) || space == view.space_id;
}

// The folders the sidebar lists in this Space (model.pion: one placed in
// another of this Profile's Spaces is not).
inline bool TabBatchFolderListed(const TabBatchView& view,
                                 const TabBatchFolder& f) {
  return view.space_id.empty() || f.space_id.empty() ||
         !view.profile_spaces.contains(f.space_id) ||
         f.space_id == view.space_id;
}

// Checks the whole request against `view`. Returns the ids in the request's
// order when every one stands, else nullopt (and `why`).
inline std::optional<std::vector<int>> VerifyTabBatch(
    const TabBatchRequest& req,
    const TabBatchView& view,
    std::string* why = nullptr) {
  auto fail = [&](const char* reason) -> std::optional<std::vector<int>> {
    if (why) *why = reason;
    return std::nullopt;
  };
  if (req.window_id != view.window_id || req.profile_id != view.profile_id ||
      req.space_id != view.space_id || req.space_id.empty())
    return fail("batch_stale");
  if (req.ids.size() < 2) return fail("batch_invalid");
  std::unordered_set<int> seen;
  for (int id : req.ids) {
    if (id <= 0 || !seen.insert(id).second) return fail("batch_invalid");
  }
  // (folders listed here, once: id -> folder)
  std::unordered_map<std::string, const TabBatchFolder*> listed;
  for (const TabBatchFolder& f : view.folders) {
    if (!f.id.empty() && TabBatchFolderListed(view, f)) listed[f.id] = &f;
  }
  if (req.op == TabBatchOp::kFolder && !req.folder_id.empty() &&
      !listed.contains(req.folder_id))
    return fail("folder_not_found");
  // Another Space of this Profile only: a tab cannot cross Profiles.
  if (req.op == TabBatchOp::kSpace &&
      (req.to_space.empty() || req.to_space == view.space_id ||
       !view.profile_spaces.contains(req.to_space)))
    return fail("space_not_found");
  // (the tabs drawn in this Space, in strip order, and each folder's in order)
  std::unordered_map<int, size_t> drawn;
  std::unordered_map<std::string, std::vector<size_t>> by_folder;
  for (size_t i = 0; i < view.tabs.size(); ++i) {
    const TabBatchTab& t = view.tabs[i];
    if (!TabBatchInSpace(view, t.space_id)) continue;
    drawn[t.id] = i;
    if (!t.folder_id.empty() && listed.contains(t.folder_id))
      by_folder[t.folder_id].push_back(i);
  }
  // A folder is collapsed if it or any ancestor in `listed` is collapsed.
  auto folder_collapsed = [&](const std::string& start_id) -> bool {
    std::string cur = start_id;
    std::unordered_set<std::string> visited;
    while (!cur.empty() && visited.insert(cur).second) {
      auto it = listed.find(cur);
      if (it == listed.end()) break;
      if (it->second->collapsed) return true;
      cur = it->second->parent_id;
    }
    return false;
  };
  // A collapsed folder (or folder under a collapsed ancestor) draws only the
  // tab shown, or both halves of the split pair it is in (adjacent, the same
  // split), as sidebar_list_keys_of.
  std::unordered_map<std::string, std::unordered_set<int>> collapsed_drawn;
  for (const auto& [fid, f] : listed) {
    if (!folder_collapsed(fid)) continue;
    std::unordered_set<int>& out = collapsed_drawn[fid];
    const std::vector<size_t>& order = by_folder[fid];
    for (size_t k = 0; k < order.size();) {
      const TabBatchTab& a = view.tabs[order[k]];
      if (!a.split_id.empty() && k + 1 < order.size() &&
          view.tabs[order[k + 1]].split_id == a.split_id) {
        const TabBatchTab& b = view.tabs[order[k + 1]];
        if (a.id == view.active_id || b.id == view.active_id) {
          out.insert(a.id);
          out.insert(b.id);
          break;
        }
        k += 2;
        continue;
      }
      if (a.id == view.active_id) {
        out.insert(a.id);
        break;
      }
      ++k;
    }
  }
  for (int id : req.ids) {
    auto it = drawn.find(id);
    if (it == drawn.end()) return fail("batch_stale");
    const TabBatchTab& t = view.tabs[it->second];
    if (t.archive_pending) return fail("tab_archive_pending");
    auto c = collapsed_drawn.find(t.folder_id);
    if (!t.folder_id.empty() && c != collapsed_drawn.end() &&
        !c->second.contains(id))
      return fail("batch_stale");
  }
  // A move to another Space takes a split whole or not at all: never one
  // half there and the other here.
  if (req.op == TabBatchOp::kSpace) {
    std::unordered_set<int> asked(req.ids.begin(), req.ids.end());
    for (int id : req.ids) {
      const TabBatchTab& t = view.tabs[drawn[id]];
      if (t.split_id.empty()) continue;
      for (const TabBatchTab& o : view.tabs) {
        if (o.id != id && o.split_id == t.split_id && !asked.contains(o.id))
          return fail("split_apart");
      }
    }
  }
  // Two tabs side by side: neither in a split already (Chromium CHECKs it),
  // both pinned or neither and in the same folder (AddToNewSplit gives the
  // second the first's pinned state and moves it beside the first).
  if (req.op == TabBatchOp::kSplit) {
    if (req.ids.size() != 2) return fail("cannot_split");
    const TabBatchTab& a = view.tabs[drawn[req.ids[0]]];
    const TabBatchTab& b = view.tabs[drawn[req.ids[1]]];
    if (!a.split_id.empty() || !b.split_id.empty() || a.pinned != b.pinned ||
        a.folder_id != b.folder_id)
      return fail("cannot_split");
  }
  return req.ids;
}

// What a verified batch does, in the order it does it: the ones its op
// changes (a close every one, the tab shown last; a pin in order; an unpin
// from the last up). A folder op does what the sidebar's single calls did,
// tab by tab: into a folder, the pages the sidebar files (copyable) not in it
// yet; out of folders, every tab in one but those moveTabToFolder refuses.
inline std::vector<int> PlanTabBatch(const TabBatchRequest& req,
                                     const TabBatchView& view,
                                     const std::vector<int>& verified) {
  std::unordered_map<int, const TabBatchTab*> by_id;
  for (const TabBatchTab& t : view.tabs) by_id[t.id] = &t;
  std::vector<int> out;
  bool shown = false;
  for (int id : verified) {
    const TabBatchTab& t = *by_id.at(id);
    switch (req.op) {
      case TabBatchOp::kClose:
        if (id == view.active_id) shown = true; else out.push_back(id);
        break;
      case TabBatchOp::kPin:
        if (!t.pinned) out.push_back(id);
        break;
      case TabBatchOp::kUnpin:
        if (t.pinned) out.push_back(id);
        break;
      case TabBatchOp::kMute:
        if (!t.muted) out.push_back(id);
        break;
      case TabBatchOp::kUnmute:
        if (t.muted) out.push_back(id);
        break;
      case TabBatchOp::kSpace:
      case TabBatchOp::kSplit:
        out.push_back(id);
        break;
      case TabBatchOp::kFolder:
        if (req.folder_id.empty()) {
          if (!t.folder_id.empty() && !t.refused_by_folder) out.push_back(id);
        } else if (t.copyable && !t.refused_by_folder &&
                   t.folder_id != req.folder_id) {
          out.push_back(id);
        }
        break;
    }
  }
  if (shown) out.push_back(view.active_id);
  if (req.op == TabBatchOp::kUnpin) std::reverse(out.begin(), out.end());
  // (two side by side: the first in the strip is the pivot, whatever order
  // they were asked in; both share a folder and pinned state, so this is the
  // sidebar's order too)
  if (req.op == TabBatchOp::kSplit && out.size() == 2 &&
      by_id.at(out[0]) > by_id.at(out[1]))
    std::swap(out[0], out[1]);
  return out;
}

// Snapshot pushes held for the length of a batch: each push asked for inside
// it only marks one due, and the batch's end pushes once if any was.
struct SnapshotBatch {
  int depth = 0;
  bool due = false;
  // True when a push asked for now is held (and marked due).
  bool Hold() {
    if (depth <= 0) return false;
    due = true;
    return true;
  }
  void Begin() { ++depth; }
  // True when the outermost batch ended with a push due.
  bool End() {
    if (depth > 0) --depth;
    if (depth == 0 && due) {
      due = false;
      return true;
    }
    return false;
  }
};

// What the sidebar spent on snapshots: every build, those made by a push
// (the rest were made directly: getSnapshot, a popup's close, an overlay's
// flush, an omnibox update), encodes, pushes sent by PushSnapshot (observers
// and handlers), pushes sent directly (a popup's close, an overlay's flush),
// and pushes a batch held.
struct SnapshotCounters {
  uint64_t builds = 0;
  uint64_t push_builds = 0;
  uint64_t encodes = 0;
  uint64_t pushes = 0;
  uint64_t direct_pushes = 0;
  uint64_t held = 0;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_TAB_BATCH_POLICY_H_
