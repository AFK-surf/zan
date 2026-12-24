#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SPLIT_DRAG_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SPLIT_DRAG_POLICY_H_

#include <algorithm>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

namespace zan {

// Pure, Chromium-free state machine for sidebar split-view drag gestures:
// pairing two tabs into a split, swapping panes inside the same split, and
// atomically unsplitting + moving/re-pinning/re-filing a tab dragged out of a
// split.

enum class SplitDragSide {
  kLeft,
  kRight,
};

// The tab id a dragged Favorite with no tab open yet goes by: none a tab gets.
inline constexpr int kUnopenedFavoriteTabId = std::numeric_limits<int>::max();

inline std::optional<SplitDragSide> ParseSplitDragSide(std::string_view raw) {
  if (raw == "left") {
    return SplitDragSide::kLeft;
  }
  if (raw == "right") {
    return SplitDragSide::kRight;
  }
  return std::nullopt;
}

struct SplitDragTabState {
  bool exists = false;
  int id = -1;
  int index = -1;
  bool is_placeholder = false;
  bool is_essential = false;
  std::string split_id;
  bool pinned = false;
  std::string folder_id;
  std::string space_id;
};

enum class SplitDragPairAction {
  kReject,
  kNoOp,
  kSwap,
  kPair,
};

struct SplitDragPairPlan {
  SplitDragPairAction action = SplitDragPairAction::kReject;
  std::string error;
  bool show_limit_toast = false;
  bool align_pinned = false;
  bool target_pinned = false;
  bool align_placement = false;
  std::string target_folder_id;
  std::string target_space_id;
};

// Returns true when `source_index` and `target_index` are in the opposite
// left/right order from `desired_side` (where `kLeft` expects source < target
// and `kRight` expects source > target).
inline bool NeedsReverseSplitOrder(int source_index,
                                   int target_index,
                                   SplitDragSide desired_side) {
  if (source_index < 0 || target_index < 0 || source_index == target_index) {
    return false;
  }
  const bool source_is_left = source_index < target_index;
  return desired_side == SplitDragSide::kLeft ? !source_is_left
                                              : source_is_left;
}

inline SplitDragPairPlan PlanSplitDragPair(const SplitDragTabState& source,
                                           const SplitDragTabState& target,
                                           SplitDragSide side) {
  SplitDragPairPlan plan;
  if (!source.exists || !target.exists) {
    plan.action = SplitDragPairAction::kReject;
    plan.error = "tab_not_found";
    return plan;
  }
  if (source.id <= 0 || target.id <= 0 || source.id == target.id) {
    plan.action = SplitDragPairAction::kReject;
    plan.error = "cannot_split";
    return plan;
  }
  if (source.is_placeholder || target.is_placeholder) {
    plan.action = SplitDragPairAction::kReject;
    plan.error = "cannot_split";
    return plan;
  }

  // Case A: dragging within the same split swaps panes iff the requested side
  // flips their current left/right order.
  if (!source.split_id.empty() && source.split_id == target.split_id) {
    if (source.index < 0 || target.index < 0 || source.index == target.index) {
      plan.action = SplitDragPairAction::kReject;
      plan.error = "cannot_split";
      return plan;
    }
    if (NeedsReverseSplitOrder(source.index, target.index, side)) {
      plan.action = SplitDragPairAction::kSwap;
    } else {
      plan.action = SplitDragPairAction::kNoOp;
    }
    return plan;
  }

  // Case B: either tab is already in another split (2-pane limit).
  if (!source.split_id.empty() || !target.split_id.empty()) {
    plan.action = SplitDragPairAction::kReject;
    plan.error = "cannot_split";
    plan.show_limit_toast = true;
    return plan;
  }

  // Case C: both tabs are unsplit and eligible to pair. A Favorite's tab pairs
  // with any and stays that Favorite's: no Space or folder of the target's.
  plan.action = SplitDragPairAction::kPair;
  plan.align_pinned = (source.pinned != target.pinned);
  plan.target_pinned = target.pinned;
  plan.align_placement =
      !source.is_essential &&
      (source.folder_id != target.folder_id || source.space_id != target.space_id);
  plan.target_folder_id = source.is_essential ? "" : target.folder_id;
  plan.target_space_id = target.space_id;
  return plan;
}

struct SplitDragUnsplitInput {
  SplitDragTabState tab;
  bool unsplit_requested = true;
  std::optional<bool> desired_pinned;
  std::optional<std::string> desired_folder_id;
  std::optional<std::string> desired_space_id;
  bool has_move_target = false;
  bool has_valid_before_id = false;
  bool before_id_is_self = false;
  bool has_valid_to_index = false;
};

struct SplitDragUnsplitPlan {
  bool valid = false;
  std::string error;
  bool remove_split = false;
  bool update_pinned = false;
  bool target_pinned = false;
  bool update_placement = false;
  std::string target_folder_id;
  std::string target_space_id;
  bool move_tab = false;
};

inline SplitDragUnsplitPlan PlanSplitDragUnsplit(
    const SplitDragUnsplitInput& in) {
  SplitDragUnsplitPlan plan;
  if (!in.tab.exists || in.tab.id <= 0) {
    plan.error = "tab_not_found";
    return plan;
  }
  if (in.tab.is_placeholder) {
    plan.error = "invalid_move";
    return plan;
  }
  if (in.has_move_target && !in.has_valid_before_id && !in.has_valid_to_index) {
    plan.error = "invalid_move";
    return plan;
  }
  if (in.tab.is_essential &&
      ((in.desired_pinned.has_value() && !*in.desired_pinned) ||
       (in.desired_folder_id.has_value() && !in.desired_folder_id->empty()))) {
    plan.error = "invalid_move";
    return plan;
  }

  plan.valid = true;
  plan.remove_split = in.unsplit_requested && !in.tab.split_id.empty();

  const bool into_folder =
      in.desired_folder_id.has_value() && !in.desired_folder_id->empty();
  const std::optional<bool> effective_desired_pinned =
      in.desired_pinned.has_value()
          ? in.desired_pinned
          : (into_folder ? std::optional<bool>(true) : std::nullopt);
  const bool pinned_changed =
      effective_desired_pinned.has_value() &&
      *effective_desired_pinned != in.tab.pinned;
  if (pinned_changed) {
    plan.update_pinned = true;
    plan.target_pinned = *effective_desired_pinned;
  } else {
    plan.target_pinned = in.tab.pinned;
  }

  const bool space_changed =
      in.desired_space_id.has_value() && *in.desired_space_id != in.tab.space_id;
  plan.target_space_id = in.desired_space_id.has_value()
                             ? *in.desired_space_id
                             : in.tab.space_id;
  if (in.desired_folder_id.has_value()) {
    plan.target_folder_id = *in.desired_folder_id;
  } else if ((in.desired_pinned.has_value() || space_changed) &&
             !in.tab.folder_id.empty()) {
    // Targeting a pinned/unpinned section or switching Space without an
    // explicit folder clears any stale folder membership.
    plan.target_folder_id.clear();
  } else {
    plan.target_folder_id = in.tab.folder_id;
  }
  plan.update_placement = (plan.target_folder_id != in.tab.folder_id) ||
                          (plan.target_space_id != in.tab.space_id);

  if (in.has_move_target) {
    plan.move_tab = !(in.has_valid_before_id && in.before_id_is_self);
  }
  return plan;
}

// Computes the clamped destination index for moving a tab to `before_index` or
// `to_index` within its pinned/unpinned partition.
inline std::optional<int> ComputeClampedMoveIndex(
    int current_index,
    std::optional<int> before_index,
    std::optional<int> to_index,
    bool is_pinned,
    int first_non_pinned,
    int tab_count) {
  if (current_index < 0 || current_index >= tab_count || tab_count <= 0) {
    return std::nullopt;
  }
  int raw_target = -1;
  if (before_index.has_value()) {
    if (*before_index < 0 || *before_index >= tab_count) {
      return std::nullopt;
    }
    if (*before_index == current_index) {
      return current_index;
    }
    raw_target = (current_index < *before_index) ? (*before_index - 1)
                                                 : *before_index;
  } else if (to_index.has_value()) {
    if (*to_index < 0 || *to_index >= tab_count) {
      return std::nullopt;
    }
    raw_target = *to_index;
  } else {
    return std::nullopt;
  }
  const int min_idx = is_pinned ? 0 : first_non_pinned;
  const int max_idx = is_pinned ? (first_non_pinned - 1) : (tab_count - 1);
  if (max_idx < min_idx) {
    return std::nullopt;
  }
  return std::clamp(raw_target, min_idx, max_idx);
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SPLIT_DRAG_POLICY_H_
