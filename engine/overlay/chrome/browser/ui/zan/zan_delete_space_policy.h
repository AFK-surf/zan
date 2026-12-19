#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DELETE_SPACE_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DELETE_SPACE_POLICY_H_

#include <string>
#include <string_view>
#include <vector>

namespace zan {

// Pure C++20 policy decisions for closing live tabs belonging to a deleted
// Space without closing the browser window or leaking tabs into another Space.
// Zero Chromium header dependencies so offline ASan/UBSan tests compile and
// exercise the exact production logic.

struct DeletedSpaceTabInfo {
  int index = -1;
  std::string space_id;
  bool is_placeholder = false;
  bool is_essential = false;
};

struct DeletedSpaceTabPlan {
  // Indices of tabs to close (in ascending order of original strip index).
  std::vector<int> close_indices;
  // Index of a surviving tab to activate before closing, or -1 if none.
  int activate_index = -1;
  // True when an invisible empty placeholder tab must be inserted and
  // activated before closing `close_indices` (either because closing would
  // empty the tab strip, or because this browser is switching to
  // `fallback_space_id` which has no surviving regular tabs).
  bool insert_placeholder = false;
};

inline DeletedSpaceTabPlan PlanDeletedSpaceTabCleanup(
    const std::vector<DeletedSpaceTabInfo>& tabs,
    int active_index,
    std::string_view deleted_space_id,
    std::string_view fallback_space_id,
    std::string_view browser_prev_space_id,
    bool switching_to_fallback) {
  DeletedSpaceTabPlan plan;
  if (deleted_space_id.empty() || tabs.empty()) {
    return plan;
  }

  int surviving_total = 0;
  int first_fallback_surviving = -1;
  int first_essential_surviving = -1;
  bool closing_active = false;
  bool active_is_placeholder = false;

  for (const auto& tab : tabs) {
    if (tab.is_placeholder) {
      ++surviving_total;
      if (tab.index == active_index) {
        active_is_placeholder = true;
      }
      continue;
    }
    if (tab.is_essential) {
      ++surviving_total;
      if (first_essential_surviving < 0) {
        first_essential_surviving = tab.index;
      }
      continue;
    }
    const std::string_view eff_space =
        tab.space_id.empty() ? browser_prev_space_id
                             : std::string_view(tab.space_id);
    if (eff_space == deleted_space_id) {
      plan.close_indices.push_back(tab.index);
      if (tab.index == active_index) {
        closing_active = true;
      }
    } else {
      ++surviving_total;
      if (first_fallback_surviving < 0 && !fallback_space_id.empty() &&
          eff_space == fallback_space_id) {
        first_fallback_surviving = tab.index;
      }
    }
  }

  if (plan.close_indices.empty()) {
    return plan;
  }

  if (surviving_total == 0) {
    plan.insert_placeholder = true;
    return plan;
  }

  if (switching_to_fallback || closing_active) {
    if (first_fallback_surviving >= 0) {
      plan.activate_index = first_fallback_surviving;
    } else if (switching_to_fallback) {
      if (!active_is_placeholder) {
        plan.insert_placeholder = true;
      }
    } else if (first_essential_surviving >= 0) {
      plan.activate_index = first_essential_surviving;
    }
  }

  return plan;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DELETE_SPACE_POLICY_H_
