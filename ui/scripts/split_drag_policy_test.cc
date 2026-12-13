// Offline C++20 unit test for sidebar split-view drag policy
// (`zan_split_drag_policy.h`) and simulated TabStripModel + SnapshotBatch
// execution for `pairSplitTabs` and `unsplitTab` / `moveTab(unsplit)`.
// Evidence tier: Mock host (simulated TabStripModel; no Chromium).

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_split_drag_policy.h"
#include "chrome/browser/ui/zan/zan_tab_batch_policy.h"
#include "chrome/browser/ui/zan/zan_toast_policy.h"

namespace {

int g_checks = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    std::cerr << "SPLIT_DRAG_POLICY_FAIL: " << what << "\n";
    std::exit(1);
  }
}

using zan::ComputeClampedMoveIndex;
using zan::NeedsReverseSplitOrder;
using zan::ParseSplitDragSide;
using zan::PlanSplitDragPair;
using zan::PlanSplitDragUnsplit;
using zan::SnapshotBatch;
using zan::SplitDragPairAction;
using zan::SplitDragPairPlan;
using zan::SplitDragSide;
using zan::SplitDragTabState;
using zan::SplitDragUnsplitInput;
using zan::SplitDragUnsplitPlan;

SplitDragTabState MakeTab(int id,
                          int index,
                          bool pinned = false,
                          std::string split_id = "",
                          std::string folder_id = "",
                          std::string space_id = "s1",
                          bool is_placeholder = false) {
  SplitDragTabState t;
  t.exists = true;
  t.id = id;
  t.index = index;
  t.pinned = pinned;
  t.split_id = std::move(split_id);
  t.folder_id = std::move(folder_id);
  t.space_id = std::move(space_id);
  t.is_placeholder = is_placeholder;
  return t;
}

// Simulated TabStripModel matching Chromium M160 AddToNewSplit / RemoveSplit /
// ReverseTabsInSplit / SetTabPinned / MoveWebContentsAt semantics.
struct SimTab {
  int id = 0;
  bool pinned = false;
  bool placeholder = false;
  std::string split_id;
  std::string folder_id;
  std::string space_id = "s1";
};

struct SimStrip {
  std::vector<SimTab> tabs;
  int active_index = 0;
  int next_split = 1;
  SnapshotBatch batch;
  int pushes = 0;

  void Push() {
    if (!batch.Hold()) {
      ++pushes;
    }
  }

  std::optional<int> FindIndex(int id) const {
    for (size_t i = 0; i < tabs.size(); ++i) {
      if (tabs[i].id == id) {
        return static_cast<int>(i);
      }
    }
    return std::nullopt;
  }

  int FirstNonPinned() const {
    int i = 0;
    while (i < static_cast<int>(tabs.size()) &&
           tabs[static_cast<size_t>(i)].pinned) {
      ++i;
    }
    return i;
  }

  SplitDragTabState StateOf(int id) const {
    SplitDragTabState s;
    s.id = id;
    const auto idx = FindIndex(id);
    if (!idx) {
      return s;
    }
    const SimTab& t = tabs[static_cast<size_t>(*idx)];
    s.exists = true;
    s.index = *idx;
    s.is_placeholder = t.placeholder;
    s.split_id = t.split_id;
    s.pinned = t.pinned;
    s.folder_id = t.folder_id;
    s.space_id = t.space_id;
    return s;
  }

  void SetTabPinned(int idx, bool pinned) {
    SimTab item = tabs[static_cast<size_t>(idx)];
    if (item.pinned == pinned) {
      return;
    }
    const int active_id = tabs[static_cast<size_t>(active_index)].id;
    tabs.erase(tabs.begin() + idx);
    item.pinned = pinned;
    const int dest = FirstNonPinned();
    tabs.insert(tabs.begin() + dest, std::move(item));
    active_index = *FindIndex(active_id);
    Push();
  }

  void AddToNewSplit(int pivot_idx, int other_idx) {
    const bool pinned = tabs[static_cast<size_t>(pivot_idx)].pinned;
    const int active_id = tabs[static_cast<size_t>(active_index)].id;
    std::vector<int> indices = {pivot_idx, other_idx};
    std::sort(indices.begin(), indices.end());
    int dest = pivot_idx;
    for (int i : indices) {
      if (i < pivot_idx) {
        --dest;
      }
    }
    std::vector<SimTab> moved;
    for (auto it = indices.rbegin(); it != indices.rend(); ++it) {
      moved.insert(moved.begin(), std::move(tabs[static_cast<size_t>(*it)]));
      tabs.erase(tabs.begin() + *it);
    }
    const std::string sid = "split-" + std::to_string(next_split++);
    for (auto& t : moved) {
      t.pinned = pinned;
      t.split_id = sid;
    }
    tabs.insert(tabs.begin() + dest, std::make_move_iterator(moved.begin()),
                std::make_move_iterator(moved.end()));
    active_index = *FindIndex(active_id);
    Push();
  }

  void ReverseTabsInSplit(const std::string& sid) {
    std::vector<size_t> idxs;
    for (size_t i = 0; i < tabs.size(); ++i) {
      if (tabs[i].split_id == sid) {
        idxs.push_back(i);
      }
    }
    Check(idxs.size() == 2, "ReverseTabsInSplit expects 2 tabs");
    const int active_id = tabs[static_cast<size_t>(active_index)].id;
    std::swap(tabs[idxs[0]], tabs[idxs[1]]);
    active_index = *FindIndex(active_id);
    Push();
  }

  void RemoveSplit(const std::string& sid) {
    for (auto& t : tabs) {
      if (t.split_id == sid) {
        t.split_id.clear();
      }
    }
    Push();
  }

  void MoveTab(int from, int to) {
    if (from == to) {
      return;
    }
    const int active_id = tabs[static_cast<size_t>(active_index)].id;
    SimTab item = std::move(tabs[static_cast<size_t>(from)]);
    tabs.erase(tabs.begin() + from);
    tabs.insert(tabs.begin() + to, std::move(item));
    active_index = *FindIndex(active_id);
    Push();
  }

  bool RunPair(int source_id,
               int target_id,
               SplitDragSide side,
               bool* toast_shown = nullptr) {
    const SplitDragPairPlan plan =
        PlanSplitDragPair(StateOf(source_id), StateOf(target_id), side);
    if (toast_shown) {
      *toast_shown = plan.show_limit_toast;
    }
    if (plan.action == SplitDragPairAction::kReject) {
      return false;
    }
    if (plan.action == SplitDragPairAction::kNoOp) {
      return true;
    }
    batch.Begin();
    if (plan.action == SplitDragPairAction::kSwap) {
      const auto idx = FindIndex(source_id);
      ReverseTabsInSplit(tabs[static_cast<size_t>(*idx)].split_id);
    } else {
      if (plan.align_pinned) {
        SetTabPinned(*FindIndex(source_id), plan.target_pinned);
      }
      if (plan.align_placement) {
        SimTab& t = tabs[static_cast<size_t>(*FindIndex(source_id))];
        t.folder_id = plan.target_folder_id;
        t.space_id = plan.target_space_id;
        Push();
      }
      AddToNewSplit(*FindIndex(target_id), *FindIndex(source_id));
      const int src_after = *FindIndex(source_id);
      const int tgt_after = *FindIndex(target_id);
      if (NeedsReverseSplitOrder(src_after, tgt_after, side)) {
        ReverseTabsInSplit(tabs[static_cast<size_t>(src_after)].split_id);
      }
      const int shown_id = tabs[static_cast<size_t>(active_index)].id;
      if (shown_id != source_id && shown_id != target_id) {
        active_index = *FindIndex(source_id);
        Push();
      }
    }
    (void)batch.End();
    Push();
    return true;
  }

  bool RunUnsplit(int tab_id,
                  std::optional<int> before_id,
                  std::optional<int> to_index,
                  std::optional<bool> desired_pinned,
                  std::optional<std::string> desired_folder_id,
                  std::optional<std::string> desired_space_id) {
    SplitDragUnsplitInput in;
    in.tab = StateOf(tab_id);
    in.unsplit_requested = true;
    in.desired_pinned = desired_pinned;
    in.desired_folder_id = desired_folder_id;
    in.desired_space_id = desired_space_id;
    if (before_id.has_value()) {
      in.has_move_target = true;
      if (FindIndex(*before_id).has_value()) {
        in.has_valid_before_id = true;
        in.before_id_is_self = (*before_id == tab_id);
      }
    } else if (to_index.has_value()) {
      in.has_move_target = true;
      in.has_valid_to_index =
          (*to_index >= 0 && *to_index < static_cast<int>(tabs.size()));
    }
    const SplitDragUnsplitPlan plan = PlanSplitDragUnsplit(in);
    if (!plan.valid) {
      return false;
    }
    batch.Begin();
    if (plan.remove_split) {
      const int idx = *FindIndex(tab_id);
      RemoveSplit(tabs[static_cast<size_t>(idx)].split_id);
    }
    if (plan.update_pinned) {
      SetTabPinned(*FindIndex(tab_id), plan.target_pinned);
    }
    if (plan.update_placement) {
      SimTab& t = tabs[static_cast<size_t>(*FindIndex(tab_id))];
      t.folder_id = plan.target_folder_id;
      t.space_id = plan.target_space_id;
      Push();
    }
    if (plan.move_tab) {
      const int idx = *FindIndex(tab_id);
      const auto before_idx = before_id ? FindIndex(*before_id) : std::nullopt;
      const auto dst = ComputeClampedMoveIndex(
          idx, before_idx, to_index, tabs[static_cast<size_t>(idx)].pinned,
          FirstNonPinned(), static_cast<int>(tabs.size()));
      if (dst && *dst != idx) {
        MoveTab(idx, *dst);
      }
    }
    (void)batch.End();
    Push();
    return true;
  }
};

void TestParseSide() {
  Check(ParseSplitDragSide("left") == SplitDragSide::kLeft, "parse left");
  Check(ParseSplitDragSide("right") == SplitDragSide::kRight, "parse right");
  Check(!ParseSplitDragSide("").has_value(), "reject empty side");
  Check(!ParseSplitDragSide("LEFT").has_value(), "reject uppercase side");
  Check(!ParseSplitDragSide("top").has_value(), "reject top side");
  Check(!ParseSplitDragSide("center").has_value(), "reject center side");
}

void TestPairPolicy() {
  // Left & right pairing with source before target.
  {
    const auto s = MakeTab(10, 1);
    const auto t = MakeTab(20, 3);
    const auto left = PlanSplitDragPair(s, t, SplitDragSide::kLeft);
    Check(left.action == SplitDragPairAction::kPair, "pair left action");
    Check(!left.align_pinned && !left.align_placement, "same pin/folder");
    Check(!NeedsReverseSplitOrder(s.index, t.index, SplitDragSide::kLeft),
          "src<tgt left needs no reverse");

    const auto right = PlanSplitDragPair(s, t, SplitDragSide::kRight);
    Check(right.action == SplitDragPairAction::kPair, "pair right action");
    Check(NeedsReverseSplitOrder(s.index, t.index, SplitDragSide::kRight),
          "src<tgt right needs reverse");
  }

  // Left & right pairing with source after target.
  {
    const auto s = MakeTab(10, 4);
    const auto t = MakeTab(20, 2);
    const auto left = PlanSplitDragPair(s, t, SplitDragSide::kLeft);
    Check(left.action == SplitDragPairAction::kPair, "src>tgt left pair");
    Check(NeedsReverseSplitOrder(s.index, t.index, SplitDragSide::kLeft),
          "src>tgt left needs reverse");

    const auto right = PlanSplitDragPair(s, t, SplitDragSide::kRight);
    Check(right.action == SplitDragPairAction::kPair, "src>tgt right pair");
    Check(!NeedsReverseSplitOrder(s.index, t.index, SplitDragSide::kRight),
          "src>tgt right needs no reverse");
  }

  // Case A: same split -> swap iff side flips current order, else no-op.
  {
    const auto left_pane = MakeTab(10, 1, false, "sp1");
    const auto right_pane = MakeTab(20, 2, false, "sp1");

    const auto swap = PlanSplitDragPair(left_pane, right_pane,
                                        SplitDragSide::kRight);
    Check(swap.action == SplitDragPairAction::kSwap, "same-split drag right swaps");
    Check(!swap.show_limit_toast, "same-split swap has no toast");

    const auto noop = PlanSplitDragPair(left_pane, right_pane,
                                        SplitDragSide::kLeft);
    Check(noop.action == SplitDragPairAction::kNoOp, "same-split drag left is no-op");

    const auto swap_back = PlanSplitDragPair(right_pane, left_pane,
                                             SplitDragSide::kLeft);
    Check(swap_back.action == SplitDragPairAction::kSwap,
          "right-pane dragged left swaps");

    const auto noop_right = PlanSplitDragPair(right_pane, left_pane,
                                              SplitDragSide::kRight);
    Check(noop_right.action == SplitDragPairAction::kNoOp,
          "right-pane dragged right is no-op");
  }

  // Case B: already in another split -> reject with limit toast.
  {
    const auto in_sp1 = MakeTab(10, 0, false, "sp1");
    const auto in_sp2 = MakeTab(20, 2, false, "sp2");
    const auto plain = MakeTab(30, 4, false, "");

    const auto r1 = PlanSplitDragPair(in_sp1, plain, SplitDragSide::kRight);
    Check(r1.action == SplitDragPairAction::kReject &&
              r1.error == "cannot_split" && r1.show_limit_toast,
          "source in split rejects with toast");

    const auto r2 = PlanSplitDragPair(plain, in_sp2, SplitDragSide::kLeft);
    Check(r2.action == SplitDragPairAction::kReject &&
              r2.error == "cannot_split" && r2.show_limit_toast,
          "target in split rejects with toast");

    const auto r3 = PlanSplitDragPair(in_sp1, in_sp2, SplitDragSide::kLeft);
    Check(r3.action == SplitDragPairAction::kReject &&
              r3.error == "cannot_split" && r3.show_limit_toast,
          "different splits reject with toast");
    Check(zan::FormatSplitLimitToast() ==
              "Can't add more panels to the split view!",
          "limit toast copy matches");
  }

  // Placeholders, same tab, missing tab -> reject WITHOUT limit toast.
  {
    const auto ph = MakeTab(10, 0, false, "", "", "s1", true);
    const auto plain = MakeTab(20, 1);
    const auto missing = SplitDragTabState{};

    const auto r_ph1 = PlanSplitDragPair(ph, plain, SplitDragSide::kRight);
    Check(r_ph1.action == SplitDragPairAction::kReject &&
              !r_ph1.show_limit_toast,
          "source placeholder rejected without toast");

    const auto r_ph2 = PlanSplitDragPair(plain, ph, SplitDragSide::kLeft);
    Check(r_ph2.action == SplitDragPairAction::kReject &&
              !r_ph2.show_limit_toast,
          "target placeholder rejected without toast");

    const auto r_same = PlanSplitDragPair(plain, plain, SplitDragSide::kRight);
    Check(r_same.action == SplitDragPairAction::kReject &&
              !r_same.show_limit_toast,
          "same tab rejected without toast");

    const auto r_miss = PlanSplitDragPair(missing, plain, SplitDragSide::kRight);
    Check(r_miss.action == SplitDragPairAction::kReject &&
              r_miss.error == "tab_not_found" && !r_miss.show_limit_toast,
          "missing tab rejected as tab_not_found");
  }

  // Cross-pinned & cross-folder/space alignment + Essential guard.
  {
    const auto unpinned = MakeTab(10, 3, false, "", "f-old", "s1");
    const auto pinned = MakeTab(20, 0, true, "", "f-new", "s2");

    const auto p_left = PlanSplitDragPair(unpinned, pinned, SplitDragSide::kLeft);
    Check(p_left.action == SplitDragPairAction::kPair && p_left.align_pinned &&
              p_left.target_pinned && p_left.align_placement &&
              p_left.target_folder_id == "f-new" &&
              p_left.target_space_id == "s2",
          "unpinned->pinned left aligns pin/folder/space");

    const auto p_unpin =
        PlanSplitDragPair(pinned, unpinned, SplitDragSide::kRight);
    Check(p_unpin.action == SplitDragPairAction::kPair &&
              p_unpin.align_pinned && !p_unpin.target_pinned,
          "pinned->unpinned right aligns pin");

    auto ess = MakeTab(30, 0, true, "", "", "s1");
    ess.is_essential = true;
    const auto ess_to_unpinned =
        PlanSplitDragPair(ess, unpinned, SplitDragSide::kRight);
    Check(ess_to_unpinned.action == SplitDragPairAction::kReject &&
              ess_to_unpinned.error == "cannot_split",
          "essential tab cannot pair into unpinned target");

    const auto ess_to_folder =
        PlanSplitDragPair(ess, pinned, SplitDragSide::kRight);
    Check(ess_to_folder.action == SplitDragPairAction::kReject &&
              ess_to_folder.error == "cannot_split",
          "essential tab cannot pair into folder target");

    const auto pinned_plain = MakeTab(40, 1, true, "", "", "s1");
    const auto ess_to_pinned =
        PlanSplitDragPair(ess, pinned_plain, SplitDragSide::kRight);
    Check(ess_to_pinned.action == SplitDragPairAction::kPair,
          "essential tab can pair with pinned non-folder target");
  }
}

void TestUnsplitPolicy() {
  // Split tab dragged out to gap + folder + pin.
  {
    SplitDragUnsplitInput in;
    in.tab = MakeTab(10, 2, false, "sp1", "", "s1");
    in.desired_pinned = true;
    in.desired_folder_id = "f1";
    in.desired_space_id = "s2";
    in.has_move_target = true;
    in.has_valid_before_id = true;
    const auto plan = PlanSplitDragUnsplit(in);
    Check(plan.valid && plan.remove_split && plan.update_pinned &&
              plan.target_pinned && plan.update_placement &&
              plan.target_folder_id == "f1" && plan.target_space_id == "s2" &&
              plan.move_tab,
          "unsplit + pin + folder + move");
  }

  // beforeId == self still unsplits without moving.
  {
    SplitDragUnsplitInput in;
    in.tab = MakeTab(10, 1, false, "sp1");
    in.has_move_target = true;
    in.has_valid_before_id = true;
    in.before_id_is_self = true;
    const auto plan = PlanSplitDragUnsplit(in);
    Check(plan.valid && plan.remove_split && !plan.move_tab,
          "beforeId==self unsplits with no-op move");
  }

  // Non-split tab with unsplit requested does not set remove_split.
  {
    SplitDragUnsplitInput in;
    in.tab = MakeTab(10, 1, false, "");
    in.has_move_target = true;
    in.has_valid_to_index = true;
    const auto plan = PlanSplitDragUnsplit(in);
    Check(plan.valid && !plan.remove_split && plan.move_tab,
          "non-split tab skips remove_split");
  }

  // Invalid move target, placeholder, missing tab, essential guard, stale folder clear.
  {
    SplitDragUnsplitInput bad_target;
    bad_target.tab = MakeTab(10, 1, false, "sp1");
    bad_target.has_move_target = true;
    Check(!PlanSplitDragUnsplit(bad_target).valid, "invalid move target rejected");

    SplitDragUnsplitInput ph;
    ph.tab = MakeTab(10, 0, false, "", "", "s1", true);
    Check(!PlanSplitDragUnsplit(ph).valid, "placeholder rejected");

    SplitDragUnsplitInput missing;
    Check(!PlanSplitDragUnsplit(missing).valid &&
              PlanSplitDragUnsplit(missing).error == "tab_not_found",
          "missing tab rejected as tab_not_found");

    // Changing pinned or targeting same pinned section clears stale folder_id.
    SplitDragUnsplitInput pin_clear;
    pin_clear.tab = MakeTab(10, 2, false, "sp1", "f-old", "s1");
    pin_clear.desired_pinned = true;
    const auto pin_plan = PlanSplitDragUnsplit(pin_clear);
    Check(pin_plan.valid && pin_plan.update_pinned && pin_plan.target_pinned &&
              pin_plan.update_placement && pin_plan.target_folder_id.empty(),
          "pin change auto-clears stale folder_id");

    SplitDragUnsplitInput same_pinned_clear;
    same_pinned_clear.tab = MakeTab(10, 0, true, "sp1", "f-old", "s1");
    same_pinned_clear.desired_pinned = true;
    const auto sp_plan = PlanSplitDragUnsplit(same_pinned_clear);
    Check(sp_plan.valid && !sp_plan.update_pinned && sp_plan.update_placement &&
              sp_plan.target_folder_id.empty(),
          "pinned folder tab dragged to pinned section clears folder_id");

    SplitDragUnsplitInput same_unpinned_clear;
    same_unpinned_clear.tab = MakeTab(10, 2, false, "sp1", "f-old", "s1");
    same_unpinned_clear.desired_pinned = false;
    const auto su_plan = PlanSplitDragUnsplit(same_unpinned_clear);
    Check(su_plan.valid && !su_plan.update_pinned && su_plan.update_placement &&
              su_plan.target_folder_id.empty(),
          "unpinned folder tab dragged to Today clears folder_id");

    // Switching Space clears stale folder_id automatically.
    SplitDragUnsplitInput space_clear;
    space_clear.tab = MakeTab(10, 2, false, "sp1", "f-old", "s1");
    space_clear.desired_space_id = "s2";
    const auto space_plan = PlanSplitDragUnsplit(space_clear);
    Check(space_plan.valid && space_plan.update_placement &&
              space_plan.target_space_id == "s2" &&
              space_plan.target_folder_id.empty(),
          "space change auto-clears stale folder_id");

    // Essential tab cannot be unpinned or placed into a folder.
    SplitDragUnsplitInput ess_unpin;
    ess_unpin.tab = MakeTab(10, 0, true, "sp1", "", "s1");
    ess_unpin.tab.is_essential = true;
    ess_unpin.desired_pinned = false;
    Check(!PlanSplitDragUnsplit(ess_unpin).valid &&
              PlanSplitDragUnsplit(ess_unpin).error == "invalid_move",
          "essential tab cannot be unpinned");

    SplitDragUnsplitInput ess_folder;
    ess_folder.tab = MakeTab(10, 0, true, "sp1", "", "s1");
    ess_folder.tab.is_essential = true;
    ess_folder.desired_folder_id = "f1";
    Check(!PlanSplitDragUnsplit(ess_folder).valid &&
              PlanSplitDragUnsplit(ess_folder).error == "invalid_move",
          "essential tab cannot enter folder");
  }

  // Clamped move index checks.
  Check(ComputeClampedMoveIndex(1, 3, std::nullopt, false, 1, 5) == 2,
        "before_index after current adjusts by -1");
  Check(ComputeClampedMoveIndex(3, 1, std::nullopt, false, 1, 5) == 1,
        "before_index before current keeps index");
  Check(ComputeClampedMoveIndex(3, 0, std::nullopt, false, 2, 5) == 2,
        "unpinned tab clamps to first_non_pinned");
  Check(ComputeClampedMoveIndex(0, 4, std::nullopt, true, 2, 5) == 1,
        "pinned tab clamps to pinned region");
  Check(!ComputeClampedMoveIndex(0, std::nullopt, 9, false, 0, 5).has_value(),
        "out-of-range toIndex rejected");
}

void TestSimulatedEndToEnd() {
  SimStrip strip;
  strip.tabs = {
      SimTab{1, true, false, "", "", "s1"},
      SimTab{2, false, false, "", "", "s1"},
      SimTab{3, false, false, "", "f1", "s1"},
      SimTab{4, false, false, "", "", "s1"},
  };
  strip.active_index = 0;  // tab 1 active

  // Pair unpinned tab 4 onto left of unpinned tab 2 (different folder/space: none).
  strip.pushes = 0;
  Check(strip.RunPair(4, 2, SplitDragSide::kLeft), "pair 4 left of 2");
  Check(strip.pushes == 1, "pair emits single batched snapshot");
  const int i4 = *strip.FindIndex(4);
  const int i2 = *strip.FindIndex(2);
  Check(i4 + 1 == i2, "4 is left of 2");
  Check(!strip.tabs[static_cast<size_t>(i4)].split_id.empty() &&
            strip.tabs[static_cast<size_t>(i4)].split_id ==
                strip.tabs[static_cast<size_t>(i2)].split_id,
        "4 and 2 share split_id");
  Check(strip.tabs[static_cast<size_t>(strip.active_index)].id == 4,
        "activates source when neither tab was active");

  // Same-split drag: 4 onto right of 2 swaps them in 1 push.
  strip.pushes = 0;
  Check(strip.RunPair(4, 2, SplitDragSide::kRight), "swap 4 to right of 2");
  Check(strip.pushes == 1, "swap emits single snapshot");
  Check(*strip.FindIndex(2) + 1 == *strip.FindIndex(4), "2 is now left of 4");

  // Dragging third tab 3 onto 4 fails with limit toast.
  bool toast = false;
  strip.pushes = 0;
  Check(!strip.RunPair(3, 4, SplitDragSide::kRight, &toast) && toast,
        "3 onto existing split rejected with limit toast");
  Check(strip.pushes == 0, "rejected pair emits zero pushes");

  // Unsplit right-pane 4 and drop before its former partner 2!
  strip.pushes = 0;
  Check(strip.RunUnsplit(4, 2, std::nullopt, std::nullopt, std::nullopt,
                         std::nullopt),
        "unsplit 4 before former partner 2");
  Check(strip.pushes == 1, "unsplit+move emits single snapshot");
  Check(strip.tabs[static_cast<size_t>(*strip.FindIndex(4))].split_id.empty() &&
            strip.tabs[static_cast<size_t>(*strip.FindIndex(2))].split_id.empty(),
        "both tabs unsplit");
  Check(*strip.FindIndex(4) + 1 == *strip.FindIndex(2),
        "4 moved right before former partner 2");

  // Cross-pinned pair: drag unpinned 3 onto left of pinned 1.
  strip.pushes = 0;
  Check(strip.RunPair(3, 1, SplitDragSide::kLeft), "pair unpinned 3 left of pinned 1");
  Check(strip.pushes == 1, "cross-pinned pair emits single snapshot");
  const int i3 = *strip.FindIndex(3);
  const int i1 = *strip.FindIndex(1);
  Check(i3 == 0 && i1 == 1, "3 is left of 1 in pinned section");
  Check(strip.tabs[static_cast<size_t>(i3)].pinned &&
            strip.tabs[static_cast<size_t>(i1)].pinned,
        "both tabs are pinned");
  Check(strip.tabs[static_cast<size_t>(i3)].folder_id.empty(),
        "3 aligned folder_id to 1");

  // Unsplit pinned 3 out to unpinned folder f1 before tab 2.
  strip.pushes = 0;
  Check(strip.RunUnsplit(3, 2, std::nullopt, false, std::string("f1"),
                         std::string("s1")),
        "unsplit pinned 3 to unpinned f1 before 2");
  Check(strip.pushes == 1, "unsplit+unpin+folder+move emits single snapshot");
  const int i3_after = *strip.FindIndex(3);
  const int i2_after = *strip.FindIndex(2);
  Check(!strip.tabs[static_cast<size_t>(i3_after)].pinned &&
            strip.tabs[static_cast<size_t>(i3_after)].split_id.empty() &&
            strip.tabs[static_cast<size_t>(i3_after)].folder_id == "f1" &&
            i3_after + 1 == i2_after,
        "3 is unpinned, unsplit, in f1, and right before 2");
}

}  // namespace

int main() {
  TestParseSide();
  TestPairPolicy();
  TestUnsplitPolicy();
  TestSimulatedEndToEnd();
  std::cout << "SPLIT_DRAG_POLICY_TESTS_OK: " << g_checks
            << " checks passed\n";
  return 0;
}
