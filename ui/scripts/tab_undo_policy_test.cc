// Offline C++20 unit test for per-window (profile-isolated) tab operation undo
// stack and split-pair undo policy (`zan_tab_undo_policy.h`).
// Evidence tier: Mock host (pure policy; no Chromium).

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_split_drag_policy.h"
#include "chrome/browser/ui/zan/zan_tab_undo_policy.h"

namespace {

int g_checks = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    std::cerr << "TAB_UNDO_POLICY_FAIL: " << what << "\n";
    std::exit(1);
  }
}

using zan::ComputeAnchoredUndoMoveIndex;
using zan::IsInvarUnhandledTabUndoKey;
using zan::PairSplitUndoRecord;
using zan::PlanSplitDragPair;
using zan::PlanUndoPairSplit;
using zan::ShouldHandleTabUndoAccelerator;
using zan::SplitDragPairAction;
using zan::SplitDragSide;
using zan::SplitDragTabState;
using zan::TabUndoEntry;
using zan::TabUndoOpKind;
using zan::TabUndoStack;
using zan::UndoPairSplitDecision;
using zan::UndoPairSplitLiveState;

// Minimal simulated tab strip to verify pair -> undo round-trip invariants.
struct SimTab {
  int id = 0;
  bool pinned = false;
  std::string split_id;
  std::string folder_id;
  std::string space_id = "s1";
};

struct SimStrip {
  std::vector<SimTab> tabs;
  int active_tab_id = -1;
  std::string active_space_id = "s1";
  int next_split_seq = 1;

  int FirstNonPinned() const {
    int n = 0;
    for (const auto& t : tabs) {
      if (t.pinned) {
        ++n;
      } else {
        break;
      }
    }
    return n;
  }

  std::optional<int> FindIndex(int id) const {
    for (size_t i = 0; i < tabs.size(); ++i) {
      if (tabs[i].id == id) {
        return static_cast<int>(i);
      }
    }
    return std::nullopt;
  }

  SplitDragTabState ReadState(int id) const {
    SplitDragTabState st;
    st.id = id;
    auto idx = FindIndex(id);
    if (!idx) {
      return st;
    }
    const SimTab& t = tabs[static_cast<size_t>(*idx)];
    st.exists = true;
    st.index = *idx;
    st.pinned = t.pinned;
    st.split_id = t.split_id;
    st.folder_id = t.folder_id;
    st.space_id = t.space_id;
    return st;
  }

  void MoveTab(int from, int to) {
    if (from == to) {
      return;
    }
    SimTab moved = std::move(tabs[static_cast<size_t>(from)]);
    tabs.erase(tabs.begin() + from);
    tabs.insert(tabs.begin() + to, std::move(moved));
  }

  void SetPinned(int idx, bool pinned) {
    if (tabs[static_cast<size_t>(idx)].pinned == pinned) {
      return;
    }
    const int first_non = FirstNonPinned();
    tabs[static_cast<size_t>(idx)].pinned = pinned;
    if (pinned) {
      MoveTab(idx, first_non);
    } else {
      MoveTab(idx, first_non - 1);
    }
  }

  bool PairAndRecord(TabUndoStack& stack,
                     const std::string& pid,
                     int source_id,
                     int target_id,
                     SplitDragSide side) {
    const auto src_before = ReadState(source_id);
    const auto tgt_before = ReadState(target_id);
    const auto plan = PlanSplitDragPair(src_before, tgt_before, side);
    if (plan.action != SplitDragPairAction::kPair) {
      return false;
    }
    const int pre_active = active_tab_id;
    const std::string pre_space = active_space_id;

    if (plan.align_pinned) {
      SetPinned(*FindIndex(source_id), plan.target_pinned);
    }
    if (plan.align_placement) {
      auto& src = tabs[static_cast<size_t>(*FindIndex(source_id))];
      src.folder_id = plan.target_folder_id;
      src.space_id = plan.target_space_id;
    }

    // Move source adjacent to target and assign split id.
    const int src_i = *FindIndex(source_id);
    const int tgt_i = *FindIndex(target_id);
    int dest = (side == SplitDragSide::kLeft)
                   ? (src_i < tgt_i ? tgt_i - 1 : tgt_i)
                   : (src_i < tgt_i ? tgt_i : tgt_i + 1);
    MoveTab(src_i, dest);
    const std::string split_id = "sp-" + std::to_string(next_split_seq++);
    tabs[static_cast<size_t>(*FindIndex(source_id))].split_id = split_id;
    tabs[static_cast<size_t>(*FindIndex(target_id))].split_id = split_id;
    active_tab_id = source_id;
    if (!plan.target_space_id.empty()) {
      active_space_id = plan.target_space_id;
    }

    TabUndoEntry entry;
    entry.kind = TabUndoOpKind::kPairSplit;
    entry.pair_split.source_tab_id = source_id;
    entry.pair_split.target_tab_id = target_id;
    entry.pair_split.split_id = split_id;
    entry.pair_split.source_prev_index = src_before.index;
    entry.pair_split.source_prev_pinned = src_before.pinned;
    entry.pair_split.source_prev_folder_id = src_before.folder_id;
    entry.pair_split.source_prev_space_id = src_before.space_id;
    entry.pair_split.prev_active_tab_id = pre_active;
    entry.pair_split.prev_active_space_id = pre_space;
    stack.Push(pid, std::move(entry));
    return true;
  }

  bool Undo(TabUndoStack& stack,
            const std::string& pid,
            bool folder_exists = true,
            bool space_exists = true) {
    while (auto entry = stack.Pop(pid)) {
      if (entry->kind != TabUndoOpKind::kPairSplit) {
        continue;
      }
      const auto& rec = entry->pair_split;
      UndoPairSplitLiveState live;
      live.source = ReadState(rec.source_tab_id);
      live.target = ReadState(rec.target_tab_id);
      live.prev_active_exists = FindIndex(rec.prev_active_tab_id).has_value();
      live.prev_source_folder_exists = folder_exists;
      live.prev_source_space_exists = space_exists;
      live.prev_active_space_exists = space_exists;
      live.current_active_space_id = active_space_id;

      const auto plan = PlanUndoPairSplit(rec, live);
      if (plan.decision == UndoPairSplitDecision::kDiscard) {
        continue;
      }
      if (plan.remove_split) {
        tabs[static_cast<size_t>(*FindIndex(rec.source_tab_id))].split_id.clear();
        tabs[static_cast<size_t>(*FindIndex(rec.target_tab_id))].split_id.clear();
      }
      if (plan.restore_pinned) {
        SetPinned(*FindIndex(rec.source_tab_id), plan.target_pinned);
      }
      if (plan.restore_placement) {
        auto& src = tabs[static_cast<size_t>(*FindIndex(rec.source_tab_id))];
        src.folder_id = plan.target_folder_id;
        src.space_id = plan.target_space_id;
      }
      if (plan.move_source) {
        const int cur = *FindIndex(rec.source_tab_id);
        const auto clamped = ComputeAnchoredUndoMoveIndex(
            cur, plan.target_index, std::nullopt, std::nullopt,
            tabs[static_cast<size_t>(cur)].pinned, FirstNonPinned(),
            static_cast<int>(tabs.size()));
        if (clamped) {
          MoveTab(cur, *clamped);
        }
      }
      if (plan.restore_active_tab) {
        active_tab_id = plan.target_active_tab_id;
      }
      if (plan.restore_active_space) {
        active_space_id = plan.target_active_space_id;
      }
      return true;
    }
    return false;
  }
};

void TestRoundTripSamePartition() {
  SimStrip strip;
  strip.tabs = {
      {10, false, "", "", "s1"},
      {20, false, "", "", "s1"},
      {30, false, "", "", "s1"},
      {40, false, "", "", "s1"},
  };
  strip.active_tab_id = 20;
  TabUndoStack stack;

  // Pair tab 10 (index 0) onto tab 40 (index 3) on right.
  Check(strip.PairAndRecord(stack, "p1", 10, 40, SplitDragSide::kRight),
        "pair 10 onto 40");
  Check(strip.ReadState(10).split_id == strip.ReadState(40).split_id &&
            !strip.ReadState(10).split_id.empty(),
        "10 and 40 are paired");
  Check(strip.active_tab_id == 10, "active tab changed to source");

  Check(strip.Undo(stack, "p1"), "undo pair succeeded");
  const auto s10 = strip.ReadState(10);
  const auto s40 = strip.ReadState(40);
  Check(s10.split_id.empty() && s40.split_id.empty(), "split removed");
  Check(s10.index == 0, "source index restored to 0");
  Check(!s10.pinned, "source pinned restored to false");
  Check(s10.folder_id.empty(), "source folder restored to empty");
  Check(s10.space_id == "s1", "source space restored to s1");
  Check(strip.active_tab_id == 20, "active tab restored to 20");
  Check(stack.Empty("p1"), "stack empty after undo");
}

void TestRoundTripCrossPinFolderSpace() {
  SimStrip strip;
  strip.tabs = {
      {1, true, "", "folder-p", "s-work"},
      {2, true, "", "", "s-work"},
      {10, false, "", "folder-u", "s-home"},
      {20, false, "", "", "s-home"},
      {30, false, "", "", "s-home"},
  };
  strip.active_tab_id = 30;
  strip.active_space_id = "s-home";
  TabUndoStack stack;

  // Drag unpinned tab 10 (idx=2, folder-u, s-home) onto pinned tab 1 (idx=0, folder-p, s-work).
  Check(strip.PairAndRecord(stack, "p1", 10, 1, SplitDragSide::kLeft),
        "pair unpinned onto pinned across folder & space");
  const auto mid = strip.ReadState(10);
  Check(mid.pinned && mid.folder_id == "folder-p" && mid.space_id == "s-work",
        "source aligned to target pin/folder/space");
  Check(strip.active_space_id == "s-work", "active space switched to s-work");

  Check(strip.Undo(stack, "p1"), "undo cross-partition pair");
  const auto after = strip.ReadState(10);
  Check(after.split_id.empty(), "split cleared");
  Check(after.index == 2, "source index restored to 2");
  Check(!after.pinned, "source pinned restored to false");
  Check(after.folder_id == "folder-u", "source folder restored to folder-u");
  Check(after.space_id == "s-home", "source space restored to s-home");
  Check(strip.active_tab_id == 30, "active tab restored to 30");
  Check(strip.active_space_id == "s-home", "active space restored to s-home");
}

void TestStaleEntriesDiscardedSafely() {
  SimStrip strip;
  strip.tabs = {
      {10, false, "", "", "s1"},
      {20, false, "", "", "s1"},
      {30, false, "", "", "s1"},
      {40, false, "", "", "s1"},
  };
  strip.active_tab_id = 10;
  TabUndoStack stack;

  // Pair 10+20, then pair 30+40.
  Check(strip.PairAndRecord(stack, "p1", 10, 20, SplitDragSide::kRight),
        "pair 10+20");
  Check(strip.PairAndRecord(stack, "p1", 30, 40, SplitDragSide::kRight),
        "pair 30+40");
  Check(stack.Size("p1") == 2, "2 entries on stack");

  // Close tab 30 so top entry (30+40) is stale.
  strip.tabs.erase(strip.tabs.begin() + *strip.FindIndex(30));
  strip.tabs[static_cast<size_t>(*strip.FindIndex(40))].split_id.clear();

  // Undo should safely discard stale 30+40 and undo 10+20.
  Check(strip.Undo(stack, "p1"), "undo skips stale top and undoes 10+20");
  Check(strip.ReadState(10).split_id.empty() &&
            strip.ReadState(20).split_id.empty(),
        "10+20 unsplit");
  Check(stack.Empty("p1"), "stack drained");

  // Manually unsplit before undo -> entry discarded, returns false.
  Check(strip.PairAndRecord(stack, "p1", 10, 20, SplitDragSide::kLeft),
        "re-pair 10+20");
  strip.tabs[static_cast<size_t>(*strip.FindIndex(10))].split_id.clear();
  strip.tabs[static_cast<size_t>(*strip.FindIndex(20))].split_id.clear();
  Check(!strip.Undo(stack, "p1"), "already-unsplit entry discarded");
  Check(stack.Empty("p1"), "stack empty after discard");

  // Re-paired into a different split_id -> stale entry discarded.
  Check(strip.PairAndRecord(stack, "p1", 10, 20, SplitDragSide::kLeft),
        "pair 10+20 again");
  strip.tabs[static_cast<size_t>(*strip.FindIndex(10))].split_id = "sp-other";
  strip.tabs[static_cast<size_t>(*strip.FindIndex(20))].split_id = "sp-other";
  Check(!strip.Undo(stack, "p1"), "mismatched split_id discarded");
}

void TestStackCapAndProfileIsolation() {
  TabUndoStack stack(/*max_entries_per_profile=*/3);

  auto make_entry = [](int src, int tgt, int prev_idx) {
    TabUndoEntry e;
    e.kind = TabUndoOpKind::kPairSplit;
    e.pair_split.source_tab_id = src;
    e.pair_split.target_tab_id = tgt;
    e.pair_split.source_prev_index = prev_idx;
    return e;
  };

  stack.Push("prof-a", make_entry(1, 2, 0));
  stack.Push("prof-a", make_entry(3, 4, 1));
  stack.Push("prof-a", make_entry(5, 6, 2));
  stack.Push("prof-a", make_entry(7, 8, 3));  // evicts (1, 2)
  stack.Push("prof-b", make_entry(100, 200, 0));

  Check(stack.Size("prof-a") == 3, "prof-a capped at 3");
  Check(stack.Size("prof-b") == 1, "prof-b isolated with 1");

  auto top_a = stack.Pop("prof-a");
  Check(top_a && top_a->pair_split.source_tab_id == 7, "LIFO top is 7");
  auto mid_a = stack.Pop("prof-a");
  Check(mid_a && mid_a->pair_split.source_tab_id == 5, "LIFO mid is 5");
  auto bot_a = stack.Pop("prof-a");
  Check(bot_a && bot_a->pair_split.source_tab_id == 3, "oldest retained is 3");
  Check(stack.Empty("prof-a"), "prof-a now empty (entry 1 was evicted)");
  Check(stack.Size("prof-b") == 1, "prof-b untouched by prof-a pops");

  stack.ClearProfile("prof-b");
  Check(stack.Empty("prof-b"), "ClearProfile clears only target profile");

  stack.Push("prof-a", make_entry(1, 2, 0));
  stack.Push("prof-b", make_entry(3, 4, 0));
  stack.ClearAll();
  Check(stack.Empty("prof-a") && stack.Empty("prof-b"),
        "ClearAll clears every profile");
}

void TestDeletedFolderFallbackAndClamping() {
  SimStrip strip;
  strip.tabs = {
      {10, false, "", "old-folder", "s1"},
      {20, false, "", "", "s1"},
      {30, false, "", "", "s1"},
  };
  TabUndoStack stack;
  Check(strip.PairAndRecord(stack, "p1", 10, 20, SplitDragSide::kRight),
        "pair 10+20");
  // Simulate old-folder deleted before undo.
  Check(strip.Undo(stack, "p1", /*folder_exists=*/false, /*space_exists=*/true),
        "undo with deleted folder succeeds");
  Check(strip.ReadState(10).folder_id.empty(),
        "deleted folder falls back to root");

  // Neighbor-anchored undo index: closing a tab before the split must not shift
  // the restored tab past its former right neighbor.
  // Before split: [T0, T1, T2, T3, T4] -> pair T3 right of T4 -> close T0 ->
  // unsplit gives [T1, T2, T4, T3] (T2 at 1, T3 at 3); left anchor T2 keeps T3 at 2.
  const auto anchored_left = ComputeAnchoredUndoMoveIndex(
      /*current_index=*/3, /*desired_index=*/3, /*left_anchor_index=*/1,
      /*right_anchor_index=*/2, /*is_pinned=*/false, /*first_non_pinned=*/0,
      /*tab_count=*/4);
  Check(anchored_left.has_value() && *anchored_left == 2,
        "left anchor restores T3 immediately after T2 despite earlier tab close");
  // When left neighbor was closed, right anchor restores immediately before it.
  const auto anchored_right = ComputeAnchoredUndoMoveIndex(
      /*current_index=*/1, /*desired_index=*/1,
      /*left_anchor_index=*/std::nullopt, /*right_anchor_index=*/0,
      /*is_pinned=*/false, /*first_non_pinned=*/0, /*tab_count=*/3);
  Check(anchored_right.has_value() && *anchored_right == 0,
        "right anchor restores tab before surviving right neighbor");
  // Anchor in a different pinned partition is ignored; falls back to clamped index.
  const auto cross_partition = ComputeAnchoredUndoMoveIndex(
      /*current_index=*/2, /*desired_index=*/3, /*left_anchor_index=*/0,
      /*right_anchor_index=*/std::nullopt, /*is_pinned=*/false,
      /*first_non_pinned=*/1, /*tab_count=*/4);
  Check(cross_partition.has_value() && *cross_partition == 3,
        "anchor outside current pinned partition falls back to clamped index");
}

void TestShortcutGuards() {
  Check(ShouldHandleTabUndoAccelerator(false, false, false),
        "allow when non-editable non-repeat");
  Check(!ShouldHandleTabUndoAccelerator(true, false, false),
        "reject auto-repeat");
  Check(!ShouldHandleTabUndoAccelerator(false, true, false),
        "reject when Views Textfield focused");
  Check(!ShouldHandleTabUndoAccelerator(false, false, true),
        "reject when WebContents editable element focused");

  // (is_mac, key_code, shift, ctrl, alt, cmd)
  using zan::IsTabUndoOrRedoAccelerator;
  Check(IsTabUndoOrRedoAccelerator(true, 0x5A, false, false, false, true),
        "macOS: the page is offered Cmd+Z first");
  Check(IsTabUndoOrRedoAccelerator(true, 0x5A, true, false, false, true),
        "macOS: the page is offered Shift+Cmd+Z first");
  Check(!IsTabUndoOrRedoAccelerator(true, 0x59, false, false, false, true),
        "macOS: Cmd+Y (History) is not redo");
  Check(!IsTabUndoOrRedoAccelerator(true, 0x5A, false, true, false, false) &&
            !IsTabUndoOrRedoAccelerator(true, 0x5A, false, false, true, true) &&
            !IsTabUndoOrRedoAccelerator(true, 0x5A, false, true, false, true),
        "macOS: Ctrl+Z, Alt+Cmd+Z and Ctrl+Cmd+Z are not tab undo");
  Check(IsTabUndoOrRedoAccelerator(false, 0x5A, false, true, false, false),
        "Win: the page is offered Ctrl+Z first");
  Check(IsTabUndoOrRedoAccelerator(false, 0x5A, true, true, false, false) &&
            IsTabUndoOrRedoAccelerator(false, 0x59, false, true, false, false),
        "Win: the page is offered Ctrl+Shift+Z and Ctrl+Y first");
  Check(!IsTabUndoOrRedoAccelerator(false, 0x59, true, true, false, false) &&
            !IsTabUndoOrRedoAccelerator(false, 0x5A, false, true, true, false) &&
            !IsTabUndoOrRedoAccelerator(false, 0x5A, false, false, false, false) &&
            !IsTabUndoOrRedoAccelerator(false, 0x57, false, true, false, false),
        "Win: Ctrl+Shift+Y, AltGr+Z, plain Z and Ctrl+W are not");

  Check(IsInvarUnhandledTabUndoKey(true, 6u, 8u), "macOS Cmd+Z matches");
  Check(!IsInvarUnhandledTabUndoKey(true, 6u, 9u),
        "macOS Cmd+Shift+Z does not match");
  Check(!IsInvarUnhandledTabUndoKey(true, 6u, 2u), "macOS Ctrl+Z does not match");
  Check(!IsInvarUnhandledTabUndoKey(true, 13u, 8u), "macOS Cmd+W does not match");
  Check(IsInvarUnhandledTabUndoKey(false, 0x5Au, 2u), "Win Ctrl+Z (VK 'Z') matches");
  Check(!IsInvarUnhandledTabUndoKey(false, 0x5Au, 3u),
        "Win Ctrl+Shift+Z does not match");
  Check(!IsInvarUnhandledTabUndoKey(false, 0x5Au, 6u),
        "Win AltGr+Z (Ctrl+Alt+Z) does not match");
  Check(!IsInvarUnhandledTabUndoKey(false, 0x57u, 2u),
        "Win Ctrl+W does not match");
}

void TestDeleteSpaceUndoAndRedo() {
  zan::TabUndoStack stack(4);
  auto deleted = [](const std::string& sid) {
    TabUndoEntry e;
    e.kind = zan::TabUndoOpKind::kDeleteSpace;
    e.delete_space.space_id = sid;
    e.delete_space.snapshot_json = "{}";
    e.delete_space.tabs.push_back({"https://a.test/", true, "f1", true});
    return e;
  };
  TabUndoEntry no_snapshot = deleted("s0");
  no_snapshot.delete_space.snapshot_json.clear();
  stack.Push("p", no_snapshot);
  Check(stack.Empty("p"), "a Space deletion without its snapshot is not recorded");

  stack.Push("p", deleted("s1"));
  auto top = stack.Pop("p");
  Check(top && top->kind == zan::TabUndoOpKind::kDeleteSpace &&
            top->delete_space.space_id == "s1" &&
            top->delete_space.tabs.size() == 1 &&
            top->delete_space.tabs[0].pinned &&
            top->delete_space.tabs[0].folder_id == "f1",
        "a Space deletion comes back off the stack whole");

  // Undone, it can be redone; the redo stays until it is done or dropped.
  stack.PushRedo("p", {zan::TabUndoOpKind::kDeleteSpace, "s1", {}});
  Check(stack.RedoSize("p") == 1 && stack.PeekRedo("p")->space_id == "s1" &&
            stack.RedoSize("p") == 1,
        "PeekRedo leaves the redo where it is (asked again, it may be called off)");
  Check(!stack.PeekRedo("other"), "redo is per Profile");
  stack.PushRedo("p", {zan::TabUndoOpKind::kDeleteSpace, "", {}});
  Check(stack.RedoSize("p") == 1, "a redo naming no Space is not recorded");

  // Done again (a new deletion pushed), nothing is left to redo.
  stack.Push("p", deleted("s1"));
  Check(stack.RedoSize("p") == 0 && !stack.PeekRedo("p"),
        "a new operation clears what could be redone");

  stack.PushRedo("p", {zan::TabUndoOpKind::kDeleteSpace, "s2", {}});
  stack.PushRedo("p", {zan::TabUndoOpKind::kDeleteSpace, "s3", {}});
  stack.DropRedo("p");
  Check(stack.PeekRedo("p")->space_id == "s2", "DropRedo takes the top one off");
  stack.ClearProfile("p");
  Check(stack.Empty("p") && stack.RedoSize("p") == 0,
        "ClearProfile clears undo and redo");
  stack.PushRedo("q", {zan::TabUndoOpKind::kDeleteSpace, "s9", {}});
  stack.ClearAll();
  Check(stack.RedoSize("q") == 0, "ClearAll clears redo");

  Check(zan::IsInvarUnhandledTabRedoKey(true, 6u, 9u), "macOS Shift+Cmd+Z redoes");
  Check(!zan::IsInvarUnhandledTabRedoKey(true, 6u, 8u), "macOS Cmd+Z does not redo");
  Check(zan::IsInvarUnhandledTabRedoKey(false, 0x5Au, 3u), "Win Ctrl+Shift+Z redoes");
  Check(zan::IsInvarUnhandledTabRedoKey(false, 0x59u, 2u), "Win Ctrl+Y redoes");
  Check(!zan::IsInvarUnhandledTabRedoKey(false, 0x5Au, 2u), "Win Ctrl+Z does not redo");
  Check(zan::FormatSpaceDeletedToast(true) == "Space deleted! Use \xE2\x8C\x98Z to undo." &&
            zan::FormatSpaceDeletedToast(false) == "Space deleted! Use Ctrl+Z to undo.",
        "the toast names the platform's undo key");
}

}  // namespace

// What was undone is redone in turn, whatever its kinds: a deletion done again
// uses up its own redo alone.
void TestDeletionsRedoneInTurn() {
  auto space = [](const std::string& sid) {
    TabUndoEntry e;
    e.kind = zan::TabUndoOpKind::kDeleteSpace;
    e.delete_space.space_id = sid;
    e.delete_space.snapshot_json = "{}";
    return e;
  };
  auto folder = [](const std::string& fid) {
    TabUndoEntry e;
    e.kind = zan::TabUndoOpKind::kDeleteFolder;
    e.delete_folder.folder_id = fid;
    e.delete_folder.snapshot_json = "{}";
    return e;
  };
  auto redo_of_folder = [](const std::string& fid) {
    zan::TabRedoEntry r;
    r.kind = zan::TabUndoOpKind::kDeleteFolder;
    r.folder_id = fid;
    return r;
  };
  zan::TabRedoEntry closed;
  closed.kind = zan::TabUndoOpKind::kCloseTab;
  closed.close_tab.tab_ids = {101};

  // A tab closure, a folder's deletion and a Space's undone, the Space's last:
  // it is the next to redo.
  zan::TabUndoStack stack(8);
  stack.PushRedo("p", closed);
  stack.PushRedo("p", redo_of_folder("f1"));
  stack.PushRedo("p", {zan::TabUndoOpKind::kDeleteSpace, "s1", {}});
  // Deleted again (asked again and confirmed): the others stay, the folder's
  // the next.
  stack.PushDeletion("p", space("s1"));
  Check(stack.Size("p") == 1 && stack.RedoSize("p") == 2 &&
            stack.PeekRedo("p")->kind == zan::TabUndoOpKind::kDeleteFolder &&
            stack.PeekRedo("p")->folder_id == "f1",
        "a Space's deletion redone uses its redo up and leaves the others");
  stack.PushDeletion("p", folder("f1"));
  Check(stack.Size("p") == 2 && stack.RedoSize("p") == 1 &&
            stack.PeekRedo("p")->kind == zan::TabUndoOpKind::kCloseTab,
        "and so does the folder's after it");

  // The other way round: the folder's is redone first, then the Space's.
  zan::TabUndoStack other(8);
  other.PushRedo("p", {zan::TabUndoOpKind::kDeleteSpace, "s1", {}});
  other.PushRedo("p", redo_of_folder("f1"));
  other.PushDeletion("p", folder("f1"));
  Check(other.RedoSize("p") == 1 && other.PeekRedo("p")->space_id == "s1",
        "a folder's deletion redone leaves the Space's under it");
  other.PushDeletion("p", space("s1"));
  Check(other.Size("p") == 2 && other.RedoSize("p") == 0,
        "which is redone after it");

  // A Space deletion that cannot be recorded leaves undo and redo as they were.
  zan::TabUndoStack kept(8);
  kept.PushRedo("p", redo_of_folder("f1"));
  kept.PushRedo("p", {zan::TabUndoOpKind::kDeleteSpace, "s1", {}});
  TabUndoEntry unrecorded = space("s1");
  unrecorded.delete_space.snapshot_json.clear();
  kept.PushDeletion("p", unrecorded);
  Check(kept.Empty("p") && kept.RedoSize("p") == 2,
        "a Space deletion that is not recorded takes no redo with it");
  // Another Profile's deletion of a Space so named is its own.
  kept.PushDeletion("q", space("s1"));
  Check(kept.Size("q") == 1 && kept.RedoSize("p") == 2,
        "a Space deletion is recorded per Profile");
  // Any other Space deleted is a new operation: nothing is left to redo.
  kept.PushDeletion("p", space("s9"));
  Check(kept.Size("p") == 1 && kept.RedoSize("p") == 0,
        "another Space deleted clears what could be redone");
  // A folder's redo on top is not a Space's, whatever it names.
  zan::TabRedoEntry named = redo_of_folder("s3");
  named.space_id = "s3";
  kept.PushRedo("p", closed);
  kept.PushRedo("p", named);
  kept.PushDeletion("p", space("s3"));
  Check(kept.Size("p") == 2 && kept.RedoSize("p") == 0,
        "a folder's redo is not used up by a Space's deletion");
}

void TestCloseTabUndoAndRedo() {
  zan::TabUndoStack stack(4);
  auto closed_tab = [](int entry_id, const std::string& url, int prev_idx,
                       int left_id, int right_id, bool pinned,
                       const std::string& space_id,
                       const std::string& folder_id, bool was_active) {
    zan::ClosedTabRecord r;
    r.restore_entry_id = entry_id;
    r.url = url;
    r.prev_index = prev_idx;
    r.prev_left_tab_id = left_id;
    r.prev_right_tab_id = right_id;
    r.pinned = pinned;
    r.space_id = space_id;
    r.folder_id = folder_id;
    r.was_active = was_active;
    return r;
  };
  auto closed_entry = [&](std::vector<zan::ClosedTabRecord> tabs,
                          const std::string& active_space = "s1") {
    TabUndoEntry e;
    e.kind = zan::TabUndoOpKind::kCloseTab;
    e.close_tab.tabs = std::move(tabs);
    e.close_tab.prev_active_space_id = active_space;
    return e;
  };

  // Invalid records rejected: empty tabs or missing both entry id and url.
  stack.Push("p", closed_entry({}));
  Check(stack.Empty("p"), "close tab entry with no tabs is rejected");
  stack.Push("p", closed_entry({closed_tab(0, "", 1, -1, -1, false, "s1", "", false)}));
  Check(stack.Empty("p"), "close tab without restore_entry_id or url is rejected");

  // Valid by restore_entry_id alone or url alone.
  stack.Push("p", closed_entry({closed_tab(42, "", 2, 10, 12, false, "s1", "", true)}));
  stack.Push("p", closed_entry({closed_tab(0, "https://example.test/", 0, -1, 10, true, "s1", "f1", false)}));
  Check(stack.Size("p") == 2, "both close tab entries pushed");

  auto top = stack.Pop("p");
  Check(top && top->kind == zan::TabUndoOpKind::kCloseTab &&
            top->close_tab.tabs.size() == 1 &&
            top->close_tab.tabs[0].url == "https://example.test/" &&
            top->close_tab.tabs[0].pinned &&
            top->close_tab.tabs[0].folder_id == "f1",
        "LIFO pop returns latest closed tab");
  auto prev = stack.Pop("p");
  Check(prev && prev->kind == zan::TabUndoOpKind::kCloseTab &&
            prev->close_tab.tabs[0].restore_entry_id == 42 &&
            prev->close_tab.tabs[0].was_active,
        "second pop returns earlier closed tab");

  // Redo stack: PushRedo + PopRedo + PushUndoPreservingRedo keeps remaining redo.
  zan::TabRedoEntry r1;
  r1.kind = zan::TabUndoOpKind::kCloseTab;
  r1.close_tab.tab_ids = {101};
  zan::TabRedoEntry r2;
  r2.kind = zan::TabUndoOpKind::kCloseTab;
  r2.close_tab.tab_ids = {102, 103};
  zan::TabRedoEntry bad_redo;
  bad_redo.kind = zan::TabUndoOpKind::kCloseTab;
  bad_redo.close_tab.tab_ids = {0, -1};
  stack.PushRedo("p", bad_redo);
  Check(stack.RedoSize("p") == 0, "close tab redo with no positive tab id is rejected");

  stack.PushRedo("p", r1);
  stack.PushRedo("p", r2);
  Check(stack.RedoSize("p") == 2, "two close tab redo entries recorded");
  auto popped_redo = stack.PopRedo("p");
  Check(popped_redo && popped_redo->kind == zan::TabUndoOpKind::kCloseTab &&
            popped_redo->close_tab.tab_ids.size() == 2 &&
            popped_redo->close_tab.tab_ids[0] == 102 &&
            stack.RedoSize("p") == 1,
        "PopRedo pops top close tab redo and leaves earlier one");

  // Redoing pushes back to undo stack WITHOUT clearing remaining redo entries.
  stack.PushUndoPreservingRedo(
      "p", closed_entry({closed_tab(77, "https://b.test/", 1, 10, 12, false, "s1", "", true)}));
  Check(stack.Size("p") == 1 && stack.RedoSize("p") == 1,
        "PushUndoPreservingRedo keeps remaining redo stack intact");

  // A brand new user action clears redo stack.
  stack.Push("p", closed_entry({closed_tab(78, "https://c.test/", 1, 10, 12, false, "s1", "", false)}));
  Check(stack.Size("p") == 2 && stack.RedoSize("p") == 0,
        "new Push clears redo stack");

  // Recording guard checks.
  Check(zan::ShouldRecordClosedTabUndo({
            .is_placeholder = false,
            .is_deleted_reason = true,
            .is_closing_all = false,
            .is_suppressed = false,
            .is_pending_archive = false,
        }),
        "normal user tab close is recorded");
  Check(!zan::ShouldRecordClosedTabUndo({
            .is_placeholder = true,
            .is_deleted_reason = true,
            .is_closing_all = false,
            .is_suppressed = false,
            .is_pending_archive = false,
        }),
        "placeholder tab is not recorded");
  Check(!zan::ShouldRecordClosedTabUndo({
            .is_placeholder = false,
            .is_deleted_reason = false,
            .is_closing_all = false,
            .is_suppressed = false,
            .is_pending_archive = false,
        }),
        "non-deleted removal (tear-off/move) is not recorded");
  Check(!zan::ShouldRecordClosedTabUndo({
            .is_placeholder = false,
            .is_deleted_reason = true,
            .is_closing_all = true,
            .is_suppressed = false,
            .is_pending_archive = false,
        }),
        "closing_all window close is not recorded");
  Check(!zan::ShouldRecordClosedTabUndo({
            .is_placeholder = false,
            .is_deleted_reason = true,
            .is_closing_all = false,
            .is_suppressed = true,
            .is_pending_archive = false,
        }),
        "suppressed close (e.g. Delete Space) is not recorded");
  Check(!zan::ShouldRecordClosedTabUndo({
            .is_placeholder = false,
            .is_deleted_reason = true,
            .is_closing_all = false,
            .is_suppressed = false,
            .is_pending_archive = true,
        }),
        "pending archive / clearToday is not recorded");

  // Batch close reverse-order anchor restoration: [A(1), B(2), C(3), D(4)]
  // Close B then C -> remaining [A(1), D(4)].
  // Restore C (new id 5, appended at index 2, left=A@0): lands at 1 -> [A, C', D].
  auto c_target = zan::ComputeAnchoredUndoMoveIndex(
      /*current_index=*/2, /*desired_index=*/1,
      /*left_anchor_index=*/0, /*right_anchor_index=*/1,
      /*is_pinned=*/false, /*first_non_pinned=*/0, /*tab_count=*/3);
  Check(c_target && *c_target == 1, "batch undo: C' lands right after A");
  // Restore B (new id 6, appended at index 3, left=A@0, right=C(gone)): lands at 1 -> [A, B', C', D].
  auto b_target = zan::ComputeAnchoredUndoMoveIndex(
      /*current_index=*/3, /*desired_index=*/1,
      /*left_anchor_index=*/0, /*right_anchor_index=*/std::nullopt,
      /*is_pinned=*/false, /*first_non_pinned=*/0, /*tab_count=*/4);
  Check(b_target && *b_target == 1, "batch undo: B' lands right after A and before C'");
}

void TestDeleteFolderUndoAndRedo() {
  zan::TabUndoStack stack(4);
  auto deleted = [](const std::string& fid) {
    TabUndoEntry e;
    e.kind = zan::TabUndoOpKind::kDeleteFolder;
    e.delete_folder.folder_id = fid;
    e.delete_folder.snapshot_json = "{}";
    zan::DeletedFolderTabRecord tab;
    tab.tab_id = 7;
    tab.folder_id = fid + "-sub";
    e.delete_folder.tabs.push_back(tab);
    return e;
  };
  auto redo_of = [](const std::string& fid) {
    zan::TabRedoEntry r;
    r.kind = zan::TabUndoOpKind::kDeleteFolder;
    r.folder_id = fid;
    return r;
  };
  TabUndoEntry no_snapshot = deleted("f0");
  no_snapshot.delete_folder.snapshot_json.clear();
  stack.Push("p", no_snapshot);
  stack.Push("p", deleted(""));
  Check(stack.Empty("p"),
        "a folder deletion without its snapshot or its id is not recorded");

  stack.Push("p", deleted("f1"));
  auto top = stack.Pop("p");
  Check(top && top->kind == zan::TabUndoOpKind::kDeleteFolder &&
            top->delete_folder.folder_id == "f1" &&
            top->delete_folder.tabs.size() == 1 &&
            top->delete_folder.tabs[0].tab_id == 7 &&
            top->delete_folder.tabs[0].folder_id == "f1-sub",
        "a folder deletion comes back off the stack whole");

  stack.PushRedo("p", redo_of(""));
  Check(stack.RedoSize("p") == 0, "a redo naming no folder is not recorded");

  // A tab closure and two folder deletions undone: f2's is the next to redo.
  zan::TabRedoEntry closed;
  closed.kind = zan::TabUndoOpKind::kCloseTab;
  closed.close_tab.tab_ids = {101};
  stack.PushRedo("p", closed);
  stack.PushRedo("p", redo_of("f1"));
  stack.PushRedo("p", redo_of("f2"));
  // f2 deleted again (asked again and confirmed, or an empty one at once): its
  // redo is used up and the others stay.
  stack.PushDeletion("p", deleted("f2"));
  Check(stack.Size("p") == 1 && stack.RedoSize("p") == 2 &&
            stack.PeekRedo("p")->folder_id == "f1",
        "the deletion next to be redone uses its redo up and leaves the others");
  // A deletion that cannot be recorded leaves undo and redo as they were.
  TabUndoEntry unrecorded = deleted("f1");
  unrecorded.delete_folder.snapshot_json.clear();
  stack.PushDeletion("p", unrecorded);
  Check(stack.Size("p") == 1 && stack.RedoSize("p") == 2,
        "a folder deletion that is not recorded takes no redo with it");
  // Another Profile's deletion of a folder so named is its own.
  stack.PushDeletion("q", deleted("f1"));
  Check(stack.Size("q") == 1 && stack.RedoSize("p") == 2,
        "a folder deletion is recorded per Profile");
  // Any other folder deleted is a new operation: nothing is left to redo.
  stack.PushDeletion("p", deleted("f9"));
  Check(stack.Size("p") == 2 && stack.RedoSize("p") == 0,
        "another folder deleted clears what could be redone");
  // A Space deletion's redo on top is not a folder's, whatever it names.
  stack.PushRedo("p", {zan::TabUndoOpKind::kDeleteSpace, "f3", {}, "f3"});
  stack.PushDeletion("p", deleted("f3"));
  Check(stack.Size("p") == 3 && stack.RedoSize("p") == 0,
        "a Space's redo is not used up by a folder's deletion");

  Check(zan::FormatFolderDeletedToast(true) ==
                "Folder deleted! Use \xE2\x8C\x98Z to undo." &&
            zan::FormatFolderDeletedToast(false) ==
                "Folder deleted! Use Ctrl+Z to undo.",
        "the folder toast names the platform's undo key");

  // One told by its serial is taken from under what was done since, once.
  zan::TabUndoStack told;
  told.Push("p", deleted("f1"));
  const uint64_t first = told.TopSerial("p");
  told.Push("p", deleted("f2"));
  Check(first != 0 && told.TopSerial("p") != first && told.TopSerial("q") == 0,
        "each operation has a serial of its own, none has 0");
  Check(!told.Take("q", first) && told.Size("p") == 2,
        "a serial is taken from its own Profile alone");
  const auto taken = told.Take("p", first);
  Check(taken && taken->delete_folder.folder_id == "f1" &&
            told.Size("p") == 1 && !told.Take("p", first),
        "the one named is taken, once, and the later one stays");
  Check(told.Take("p", told.TopSerial("p")) && told.Empty("p") &&
            told.TopSerial("p") == 0,
        "and that one is the last");

  Check(zan::ShouldReturnTabToFolder("", "s1", "s1"),
        "a tab no folder holds goes back into its folder");
  Check(!zan::ShouldReturnTabToFolder("f2", "s1", "s1"),
        "a tab filed elsewhere since stays where it is");
  Check(!zan::ShouldReturnTabToFolder("", "s2", "s1"),
        "a tab moved to another Space since stays there");
  Check(zan::ShouldReturnTabToFolder("", "s2", ""),
        "a folder of no Space takes its tab back from any");

  Check(zan::PlanRedoDeleteFolder(false, false) ==
                zan::RedoDeleteFolderDecision::kDrop &&
            zan::PlanRedoDeleteFolder(false, true) ==
                zan::RedoDeleteFolderDecision::kDrop,
        "a folder gone since has nothing to delete again");
  Check(zan::PlanRedoDeleteFolder(true, true) ==
            zan::RedoDeleteFolderDecision::kAsk,
        "a folder holding saved links or subfolders is asked about again");
  Check(zan::PlanRedoDeleteFolder(true, false) ==
            zan::RedoDeleteFolderDecision::kDeleteNow,
        "an empty folder is deleted again at once, as its menu does");

  // OpenTabsOfSpace regression on [F (pinned), A, B]:
  // 1) Same model, F leaves model during SetTabPinned -> cut_short=true
  //    (all_open=false so migration keeps source tabs) AND A, B still restore.
  // 2) Browser/model changes during SetTabPinned -> cut_short=true and stop.
  auto run_open_tabs = [](bool same_target_on_f, bool f_in_model) {
    struct Rec {
      const char* name;
      bool pinned;
    };
    const Rec recs[] = {{"F", true}, {"A", false}, {"B", false}};
    bool cut_short = false;
    std::vector<std::string> restored;
    for (const auto& r : recs) {
      if (r.pinned) {
        const auto act =
            zan::DecideOpenTabsAfterPin(same_target_on_f, f_in_model);
        if (act == zan::OpenTabsAfterPinAction::kStopBatchCutShort) {
          cut_short = true;
          break;
        }
        if (act == zan::OpenTabsAfterPinAction::kSkipTabCutShort) {
          cut_short = true;
          continue;
        }
      }
      restored.emplace_back(r.name);
    }
    return std::pair{cut_short, restored};
  };
  {
    auto [cut, restored] = run_open_tabs(/*same_target_on_f=*/true,
                                         /*f_in_model=*/false);
    Check(cut && restored == std::vector<std::string>({"A", "B"}),
          "same-model missing F sets all_open=false yet still restores A and B");
  }
  {
    auto [cut, restored] = run_open_tabs(/*same_target_on_f=*/false,
                                         /*f_in_model=*/false);
    Check(cut && restored.empty(),
          "target browser/model change cuts short and stops batch immediately");
  }
  {
    auto [cut, restored] = run_open_tabs(/*same_target_on_f=*/true,
                                         /*f_in_model=*/true);
    Check(!cut && restored == std::vector<std::string>({"F", "A", "B"}),
          "live target and F restore all tabs with all_open=true");
  }
}

int main() {
  TestDeleteSpaceUndoAndRedo();
  TestDeleteFolderUndoAndRedo();
  TestDeletionsRedoneInTurn();
  TestCloseTabUndoAndRedo();
  TestRoundTripSamePartition();
  TestRoundTripCrossPinFolderSpace();
  TestStaleEntriesDiscardedSafely();
  TestStackCapAndProfileIsolation();
  TestDeletedFolderFallbackAndClamping();
  TestShortcutGuards();
  std::cout << "TAB_UNDO_POLICY_OK: " << g_checks << " checks passed\n";
  return 0;
}
