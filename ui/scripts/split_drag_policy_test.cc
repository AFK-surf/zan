// Offline C++20 unit test for sidebar split-view drag policy
// (`zan_split_drag_policy.h`). The handlers that run these plans over a strip
// (`pairSplitTabs`, `unsplitTab`, `moveTab(unsplit)`) are run as they are by
// split_drag_host_test.py.
// Evidence tier: Mock host (pure policy; no Chromium).

#include <cstdlib>
#include <iostream>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_split_drag_policy.h"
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
    Check(ess_to_unpinned.action == SplitDragPairAction::kPair &&
              !ess_to_unpinned.align_placement,
          "a Favorite's tab pairs with an unpinned one");

    const auto ess_to_folder =
        PlanSplitDragPair(ess, pinned, SplitDragSide::kRight);
    Check(ess_to_folder.action == SplitDragPairAction::kPair &&
              !ess_to_folder.align_placement &&
              ess_to_folder.target_folder_id.empty(),
          "a Favorite's tab pairs with one in a folder, and stays out of it");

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

  // Unpinned split tab dragged into a folder without explicit desired_pinned still pins.
  {
    SplitDragUnsplitInput in;
    in.tab = MakeTab(10, 2, false, "sp1", "", "s1");
    in.desired_folder_id = "f1";
    in.desired_space_id = "s1";
    const auto plan = PlanSplitDragUnsplit(in);
    Check(plan.valid && plan.remove_split && plan.update_pinned &&
              plan.target_pinned && plan.update_placement &&
              plan.target_folder_id == "f1",
          "unsplit into folder defaults to pinned");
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

}  // namespace

int main() {
  TestParseSide();
  TestPairPolicy();
  TestUnsplitPolicy();
  std::cout << "SPLIT_DRAG_POLICY_TESTS_OK: " << g_checks
            << " checks passed\n";
  return 0;
}
