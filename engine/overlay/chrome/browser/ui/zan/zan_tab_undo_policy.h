#ifndef CHROME_BROWSER_UI_ZAN_ZAN_TAB_UNDO_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_TAB_UNDO_POLICY_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_split_drag_policy.h"

namespace zan {

// Pure, Chromium-free per-window (profile-isolated) operation undo stack and
// planning policy. Extensible via TabUndoOpKind; records drag-to-split pairing
// operations, Space deletions, Spaces turned into folders, folder deletions, and
// tab closures. Undone Space deletions, folder deletions and tab closures can be
// redone (a Space deletion asks again before it deletes, and so does a folder's
// when the folder holds saved links or subfolders; a tab closure closes the
// restored tab(s) again and pushes back to the undo stack without clearing
// remaining redo entries, as a Space's or a folder's deletion redone does).

inline constexpr size_t kDefaultMaxTabUndoEntriesPerProfile = 32;

enum class TabUndoOpKind {
  kPairSplit,
  kDeleteSpace,
  kCloseTab,
  kDeleteFolder,
  kSpaceIntoFolder,
};

struct PairSplitUndoRecord {
  int source_tab_id = -1;
  int target_tab_id = -1;
  std::string split_id;

  // Source tab's exact state before pairing.
  int source_prev_index = -1;
  int source_prev_left_tab_id = -1;
  int source_prev_right_tab_id = -1;
  bool source_prev_pinned = false;
  std::string source_prev_folder_id;
  std::string source_prev_space_id;

  // Window state before pairing.
  int prev_active_tab_id = -1;
  std::string prev_active_space_id;
};

// A tab the deleted Space had open in the window that deleted it: what its
// undo opens again (by address: the page's own state went with the tab).
struct DeletedSpaceTabRecord {
  std::string url;
  bool pinned = false;
  std::string folder_id;
  bool was_active = false;
  // The pin it was (its record in the Profile, and that one's page).
  std::string pin_id = {};
  std::string pinned_url = {};
};

struct DeleteSpaceUndoRecord {
  std::string space_id;
  // ZanSharedStore::DeleteSpace's `deletedSnapshot`, as JSON (kept opaque here).
  std::string snapshot_json;
  // In tab strip order.
  std::vector<DeletedSpaceTabRecord> tabs;
  // Whether the window was showing the Space as it went (its undo shows it again).
  bool was_active_space = false;
};

// A single tab closed by the user: prefers Chromium's TabRestoreService entry
// (preserving navigation history), falling back to reopening `url` when no
// historical entry exists (e.g. off-the-record or already consumed).
struct ClosedTabRecord {
  int restore_entry_id = 0;
  std::string url;

  int prev_index = -1;
  int prev_left_tab_id = -1;
  int prev_right_tab_id = -1;
  bool pinned = false;
  std::string folder_id;
  std::string space_id;
  bool was_active = false;
};

struct CloseTabUndoRecord {
  // Tabs closed in one user operation, in the order they were removed.
  std::vector<ClosedTabRecord> tabs;
  std::string prev_active_space_id;
};

struct CloseTabRedoRecord {
  // Restored tab IDs (in close order) to close again on redo.
  std::vector<int> tab_ids;
};

// A tab the deleted folder, or a subfolder that went with it, held in the window
// that deleted it: its undo puts the tab back in (the tab itself stayed open).
struct DeletedFolderTabRecord {
  int tab_id = -1;
  std::string folder_id;
};

struct DeleteFolderUndoRecord {
  std::string folder_id;
  // ZanSharedStore::DeleteFolder's `deletedSnapshot`, as JSON (kept opaque here).
  std::string snapshot_json;
  std::vector<DeletedFolderTabRecord> tabs;
};

// A Space turned into a folder: its undo puts the Space back with all it held.
struct SpaceIntoFolderUndoRecord {
  std::string space_id;
  // ZanSharedStore::MoveSpaceIntoFolder's `deletedSnapshot`, as JSON.
  std::string snapshot_json;
};

struct TabUndoEntry {
  TabUndoOpKind kind = TabUndoOpKind::kPairSplit;
  PairSplitUndoRecord pair_split;
  DeleteSpaceUndoRecord delete_space;
  CloseTabUndoRecord close_tab;
  DeleteFolderUndoRecord delete_folder;
  SpaceIntoFolderUndoRecord space_into_folder;
  // Which push this is, given by the stack: what a toast's Undo button names.
  uint64_t serial = 0;
};

// What an undone operation leaves to be done again.
struct TabRedoEntry {
  TabUndoOpKind kind = TabUndoOpKind::kDeleteSpace;
  std::string space_id;
  CloseTabRedoRecord close_tab;
  std::string folder_id = {};
};

inline bool IsValidClosedTabRecord(const ClosedTabRecord& rec) {
  return rec.restore_entry_id > 0 || !rec.url.empty();
}

inline bool IsValidTabUndoEntry(const TabUndoEntry& entry) {
  switch (entry.kind) {
    case TabUndoOpKind::kPairSplit: {
      const auto& r = entry.pair_split;
      return r.source_tab_id > 0 && r.target_tab_id > 0 &&
             r.source_tab_id != r.target_tab_id && r.source_prev_index >= 0;
    }
    case TabUndoOpKind::kDeleteSpace:
      return !entry.delete_space.space_id.empty() &&
             !entry.delete_space.snapshot_json.empty();
    case TabUndoOpKind::kCloseTab: {
      if (entry.close_tab.tabs.empty()) {
        return false;
      }
      for (const auto& tab : entry.close_tab.tabs) {
        if (!IsValidClosedTabRecord(tab)) {
          return false;
        }
      }
      return true;
    }
    case TabUndoOpKind::kDeleteFolder:
      return !entry.delete_folder.folder_id.empty() &&
             !entry.delete_folder.snapshot_json.empty();
    case TabUndoOpKind::kSpaceIntoFolder:
      return !entry.space_into_folder.space_id.empty() &&
             !entry.space_into_folder.snapshot_json.empty();
  }
  return false;
}

inline bool IsValidTabRedoEntry(const TabRedoEntry& entry) {
  switch (entry.kind) {
    case TabUndoOpKind::kDeleteSpace:
      return !entry.space_id.empty();
    case TabUndoOpKind::kDeleteFolder:
      return !entry.folder_id.empty();
    case TabUndoOpKind::kCloseTab:
      for (int id : entry.close_tab.tab_ids) {
        if (id > 0) {
          return true;
        }
      }
      return false;
    case TabUndoOpKind::kPairSplit:
    case TabUndoOpKind::kSpaceIntoFolder:
      return false;
  }
  return false;
}

// Guard input for recording tab removals onto the per-window close-tab undo
// stack. Named struct avoids positional boolean transposition at call sites.
struct CloseTabUndoGuardInput {
  bool is_placeholder = false;
  bool is_deleted_reason = false;
  bool is_closing_all = false;
  bool is_suppressed = false;
  bool is_pending_archive = false;
};

inline bool ShouldRecordClosedTabUndo(const CloseTabUndoGuardInput& in) {
  return !in.is_placeholder && in.is_deleted_reason && !in.is_closing_all &&
         !in.is_suppressed && !in.is_pending_archive;
}

class TabUndoStack {
 public:
  explicit TabUndoStack(
      size_t max_entries_per_profile = kDefaultMaxTabUndoEntriesPerProfile)
      : max_entries_per_profile_(max_entries_per_profile) {}

  // A new operation: what was undone before it can no longer be redone.
  void Push(const std::string& profile_id, TabUndoEntry entry) {
    if (profile_id.empty() || max_entries_per_profile_ == 0 ||
        !IsValidTabUndoEntry(entry)) {
      return;
    }
    redo_by_profile_.erase(profile_id);
    PushUndoPreservingRedo(profile_id, std::move(entry));
  }

  // A Space's or a folder's deletion, recorded. That of the one next to be
  // redone uses that redo up and leaves the others, whether the redo deleted
  // it (asked again and confirmed, or an empty folder's at once) or a menu
  // did: it is told by what was deleted, not by how. Any other is a new
  // operation (Push).
  void PushDeletion(const std::string& profile_id, TabUndoEntry entry) {
    const std::optional<TabRedoEntry> next = PeekRedo(profile_id);
    if (next && next->kind == entry.kind && IsValidTabUndoEntry(entry) &&
        ((entry.kind == TabUndoOpKind::kDeleteSpace &&
          next->space_id == entry.delete_space.space_id) ||
         (entry.kind == TabUndoOpKind::kDeleteFolder &&
          next->folder_id == entry.delete_folder.folder_id))) {
      DropRedo(profile_id);
      PushUndoPreservingRedo(profile_id, std::move(entry));
      return;
    }
    Push(profile_id, std::move(entry));
  }

  // Re-records an operation performed by Redo without clearing remaining redo
  // entries for the profile.
  void PushUndoPreservingRedo(const std::string& profile_id,
                              TabUndoEntry entry) {
    if (profile_id.empty() || max_entries_per_profile_ == 0 ||
        !IsValidTabUndoEntry(entry)) {
      return;
    }
    entry.serial = ++last_serial_;
    auto& stack = stacks_by_profile_[profile_id];
    stack.push_back(std::move(entry));
    while (stack.size() > max_entries_per_profile_) {
      stack.pop_front();
    }
  }

  std::optional<TabUndoEntry> Pop(const std::string& profile_id) {
    auto it = stacks_by_profile_.find(profile_id);
    if (it == stacks_by_profile_.end() || it->second.empty()) {
      return std::nullopt;
    }
    TabUndoEntry top = std::move(it->second.back());
    it->second.pop_back();
    if (it->second.empty()) {
      stacks_by_profile_.erase(it);
    }
    return top;
  }

  // The serial of the operation next to be undone, 0 with none.
  uint64_t TopSerial(const std::string& profile_id) const {
    auto it = stacks_by_profile_.find(profile_id);
    return it == stacks_by_profile_.end() || it->second.empty()
               ? 0
               : it->second.back().serial;
  }

  // That very operation, whatever was done after it; nothing once it is undone.
  std::optional<TabUndoEntry> Take(const std::string& profile_id,
                                   uint64_t serial) {
    auto it = stacks_by_profile_.find(profile_id);
    if (it == stacks_by_profile_.end()) {
      return std::nullopt;
    }
    auto& stack = it->second;
    const auto at =
        std::find_if(stack.begin(), stack.end(), [serial](const auto& entry) {
          return entry.serial == serial;
        });
    if (at == stack.end()) {
      return std::nullopt;
    }
    TabUndoEntry taken = std::move(*at);
    stack.erase(at);
    if (stack.empty()) {
      stacks_by_profile_.erase(it);
    }
    return taken;
  }

  bool Empty(const std::string& profile_id) const {
    auto it = stacks_by_profile_.find(profile_id);
    return it == stacks_by_profile_.end() || it->second.empty();
  }

  size_t Size(const std::string& profile_id) const {
    auto it = stacks_by_profile_.find(profile_id);
    return it == stacks_by_profile_.end() ? 0 : it->second.size();
  }

  void ClearProfile(const std::string& profile_id) {
    stacks_by_profile_.erase(profile_id);
    redo_by_profile_.erase(profile_id);
  }

  void ClearAll() {
    stacks_by_profile_.clear();
    redo_by_profile_.clear();
  }

  // An operation undone, left to be done again.
  void PushRedo(const std::string& profile_id, TabRedoEntry entry) {
    if (profile_id.empty() || max_entries_per_profile_ == 0 ||
        !IsValidTabRedoEntry(entry)) {
      return;
    }
    auto& stack = redo_by_profile_[profile_id];
    stack.push_back(std::move(entry));
    while (stack.size() > max_entries_per_profile_) {
      stack.pop_front();
    }
  }

  // The next to redo, left on the stack: a redo that asks first is taken off
  // only once it is done (PushDeletion) or can no longer be (DropRedo).
  std::optional<TabRedoEntry> PeekRedo(const std::string& profile_id) const {
    auto it = redo_by_profile_.find(profile_id);
    if (it == redo_by_profile_.end() || it->second.empty()) {
      return std::nullopt;
    }
    return it->second.back();
  }

  std::optional<TabRedoEntry> PopRedo(const std::string& profile_id) {
    auto it = redo_by_profile_.find(profile_id);
    if (it == redo_by_profile_.end() || it->second.empty()) {
      return std::nullopt;
    }
    TabRedoEntry top = std::move(it->second.back());
    it->second.pop_back();
    if (it->second.empty()) {
      redo_by_profile_.erase(it);
    }
    return top;
  }

  void DropRedo(const std::string& profile_id) {
    auto it = redo_by_profile_.find(profile_id);
    if (it == redo_by_profile_.end() || it->second.empty()) {
      return;
    }
    it->second.pop_back();
    if (it->second.empty()) {
      redo_by_profile_.erase(it);
    }
  }

  size_t RedoSize(const std::string& profile_id) const {
    auto it = redo_by_profile_.find(profile_id);
    return it == redo_by_profile_.end() ? 0 : it->second.size();
  }

 private:
  uint64_t last_serial_ = 0;
  size_t max_entries_per_profile_ = kDefaultMaxTabUndoEntriesPerProfile;
  std::map<std::string, std::deque<TabUndoEntry>> stacks_by_profile_;
  std::map<std::string, std::deque<TabRedoEntry>> redo_by_profile_;
};

struct UndoPairSplitLiveState {
  SplitDragTabState source;
  SplitDragTabState target;
  bool prev_active_exists = false;
  bool prev_source_folder_exists = true;
  bool prev_source_space_exists = true;
  bool prev_active_space_exists = true;
  std::string current_active_space_id;
};

enum class UndoPairSplitDecision {
  kDiscard,
  kApply,
};

struct UndoPairSplitPlan {
  UndoPairSplitDecision decision = UndoPairSplitDecision::kDiscard;
  bool remove_split = false;
  bool restore_pinned = false;
  bool target_pinned = false;
  bool restore_placement = false;
  std::string target_folder_id;
  std::string target_space_id;
  bool move_source = false;
  int target_index = -1;
  bool restore_active_tab = false;
  int target_active_tab_id = -1;
  bool restore_active_space = false;
  std::string target_active_space_id;
};

inline UndoPairSplitPlan PlanUndoPairSplit(const PairSplitUndoRecord& rec,
                                           const UndoPairSplitLiveState& live) {
  UndoPairSplitPlan plan;
  if (rec.source_tab_id <= 0 || rec.target_tab_id <= 0 ||
      rec.source_tab_id == rec.target_tab_id || rec.source_prev_index < 0) {
    return plan;
  }
  if (!live.source.exists || !live.target.exists) {
    return plan;
  }
  if (live.source.id != rec.source_tab_id ||
      live.target.id != rec.target_tab_id) {
    return plan;
  }
  if (live.source.is_placeholder || live.target.is_placeholder) {
    return plan;
  }
  if (live.source.split_id.empty() || live.target.split_id.empty() ||
      live.source.split_id != live.target.split_id) {
    return plan;
  }
  if (!rec.split_id.empty() && live.source.split_id != rec.split_id) {
    return plan;
  }
  if (live.source.is_essential &&
      (!rec.source_prev_pinned || !rec.source_prev_folder_id.empty())) {
    return plan;
  }

  plan.decision = UndoPairSplitDecision::kApply;
  plan.remove_split = true;

  plan.target_pinned = rec.source_prev_pinned;
  plan.restore_pinned = (live.source.pinned != rec.source_prev_pinned);

  plan.target_space_id =
      (!rec.source_prev_space_id.empty() && live.prev_source_space_exists)
          ? rec.source_prev_space_id
          : live.source.space_id;
  plan.target_folder_id =
      (!rec.source_prev_folder_id.empty() && live.prev_source_folder_exists)
          ? rec.source_prev_folder_id
          : std::string();
  plan.restore_placement = (plan.target_folder_id != live.source.folder_id) ||
                           (plan.target_space_id != live.source.space_id);

  plan.move_source = true;
  plan.target_index = rec.source_prev_index;

  if (live.prev_active_exists && rec.prev_active_tab_id > 0) {
    plan.restore_active_tab = true;
    plan.target_active_tab_id = rec.prev_active_tab_id;
  }

  if (!rec.prev_active_space_id.empty() && live.prev_active_space_exists &&
      live.current_active_space_id != rec.prev_active_space_id) {
    plan.restore_active_space = true;
    plan.target_active_space_id = rec.prev_active_space_id;
  }

  return plan;
}

// Clamps a recorded pre-split index into the valid pinned/unpinned partition
// after the split has been removed and pinned state restored.
inline std::optional<int> ComputeClampedUndoMoveIndex(int current_index,
                                                      int desired_index,
                                                      bool is_pinned,
                                                      int first_non_pinned,
                                                      int tab_count) {
  if (current_index < 0 || current_index >= tab_count || tab_count <= 0 ||
      desired_index < 0) {
    return std::nullopt;
  }
  const int min_idx = is_pinned ? 0 : first_non_pinned;
  const int max_idx = is_pinned ? (first_non_pinned - 1) : (tab_count - 1);
  if (max_idx < min_idx) {
    return std::nullopt;
  }
  return std::clamp(desired_index, min_idx, max_idx);
}

// Computes the post-unsplit move target for `source` using live neighbor
// anchors in the same pinned/unpinned partition first (so closing or inserting
// tabs before the split does not shift `source` to the wrong slot), falling
// back to the clamped pre-split index when neither neighbor survives in the
// partition.
inline std::optional<int> ComputeAnchoredUndoMoveIndex(
    int current_index,
    int desired_index,
    std::optional<int> left_anchor_index,
    std::optional<int> right_anchor_index,
    bool is_pinned,
    int first_non_pinned,
    int tab_count) {
  if (current_index < 0 || current_index >= tab_count || tab_count <= 0 ||
      desired_index < 0) {
    return std::nullopt;
  }
  const int min_idx = is_pinned ? 0 : first_non_pinned;
  const int max_idx = is_pinned ? (first_non_pinned - 1) : (tab_count - 1);
  if (max_idx < min_idx) {
    return std::nullopt;
  }
  auto in_partition = [min_idx, max_idx, current_index](int idx) {
    return idx >= min_idx && idx <= max_idx && idx != current_index;
  };
  if (left_anchor_index && in_partition(*left_anchor_index)) {
    const int target = (*left_anchor_index < current_index)
                           ? (*left_anchor_index + 1)
                           : *left_anchor_index;
    return std::clamp(target, min_idx, max_idx);
  }
  if (right_anchor_index && in_partition(*right_anchor_index)) {
    const int target = (*right_anchor_index > current_index)
                           ? (*right_anchor_index - 1)
                           : *right_anchor_index;
    return std::clamp(target, min_idx, max_idx);
  }
  return std::clamp(desired_index, min_idx, max_idx);
}

// Guard for Chromium BrowserView::AcceleratorPressed(Cmd+Z / Ctrl+Z): never
// steal undo from an editable webpage element, a Views Textfield, or repeat.
inline bool ShouldHandleTabUndoAccelerator(bool is_repeat,
                                           bool focused_view_is_textfield,
                                           bool web_contents_focused_editable) {
  return !is_repeat && !focused_view_is_textfield &&
         !web_contents_focused_editable;
}

// Whether a key is tab undo's or redo's, as BrowserView registers them: Cmd+Z and
// Shift+Cmd+Z on macOS; Ctrl+Z, Ctrl+Shift+Z and Ctrl+Y elsewhere. `key_code` is
// Chromium's (VKEY_Z = 0x5A, VKEY_Y = 0x59 on every platform). A focused page is
// offered these first.
inline bool IsTabUndoOrRedoAccelerator(bool is_mac,
                                       int key_code,
                                       bool shift,
                                       bool ctrl,
                                       bool alt,
                                       bool cmd) {
  if (alt || (is_mac ? (!cmd || ctrl) : (!ctrl || cmd))) {
    return false;
  }
  return key_code == 0x5A || (!is_mac && key_code == 0x59 && !shift);
}

// Matches Invar's unhandled-key handler for Cmd+Z (macOS: kVK_ANSI_Z=6,
// mods=8) and Ctrl+Z (Windows: Win32 VK 'Z'=0x5A, mods=2). Invar only invokes
// the handler when no Invar text input owns the shortcut.
inline bool IsInvarUnhandledTabUndoKey(bool is_mac,
                                       uint32_t key_code,
                                       uint32_t mods) {
  if (is_mac) {
    return mods == 8u && key_code == 6u;
  }
  return mods == 2u && key_code == 0x5Au;
}

// The redo of the same: Shift+Cmd+Z (macOS: mods=8|1) and Ctrl+Shift+Z or
// Ctrl+Y (Windows: mods=2|1 with 'Z', mods=2 with 'Y'=0x59).
inline bool IsInvarUnhandledTabRedoKey(bool is_mac,
                                       uint32_t key_code,
                                       uint32_t mods) {
  if (is_mac) {
    return mods == 9u && key_code == 6u;
  }
  return (mods == 3u && key_code == 0x5Au) || (mods == 2u && key_code == 0x59u);
}

// What the window says once a Space is deleted, with the key that undoes it.
inline std::string FormatSpaceDeletedToast(bool is_mac) {
  return is_mac ? "Space deleted! Use \xE2\x8C\x98Z to undo."
                : "Space deleted! Use Ctrl+Z to undo.";
}

// The same once a Space is turned into a folder.
inline std::string FormatSpaceIntoFolderToast(bool is_mac) {
  return is_mac ? "Space is now a folder! Use \xE2\x8C\x98Z to undo."
                : "Space is now a folder! Use Ctrl+Z to undo.";
}

// The same once a folder is deleted.
inline std::string FormatFolderDeletedToast(bool is_mac) {
  return is_mac ? "Folder deleted! Use \xE2\x8C\x98Z to undo."
                : "Folder deleted! Use Ctrl+Z to undo.";
}

// Whether a tab the deleted folder held goes back into it as the folder is
// restored: only one that no folder holds since, still in the folder's Space (a
// folder of no Space takes it from any).
inline bool ShouldReturnTabToFolder(const std::string& tab_folder_id,
                                    const std::string& tab_space_id,
                                    const std::string& folder_space_id) {
  return tab_folder_id.empty() &&
         (folder_space_id.empty() || tab_space_id == folder_space_id);
}

// What the redo of a folder's deletion does, as the folder's menu would: asks
// again in the window's dialog while the folder holds saved links or
// subfolders, deletes at once one that holds none, and has nothing to delete
// once the folder is gone.
enum class RedoDeleteFolderDecision {
  kDrop,
  kAsk,
  kDeleteNow,
};

inline RedoDeleteFolderDecision PlanRedoDeleteFolder(
    bool folder_exists,
    bool holds_links_or_subfolders) {
  if (!folder_exists) {
    return RedoDeleteFolderDecision::kDrop;
  }
  return holds_links_or_subfolders ? RedoDeleteFolderDecision::kAsk
                                   : RedoDeleteFolderDecision::kDeleteNow;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_TAB_UNDO_POLICY_H_
