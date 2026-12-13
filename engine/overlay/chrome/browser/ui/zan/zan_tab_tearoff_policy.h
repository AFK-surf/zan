#ifndef CHROME_BROWSER_UI_ZAN_ZAN_TAB_TEAROFF_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_TAB_TEAROFF_POLICY_H_

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace zan {

// Pure, Chromium-free planning and filtering logic for Tab Tear-off RPCs
// (`detachTabToNewWindow`, `moveTabToWindow`) and `otherWindows` snapshot
// candidates.

inline constexpr std::string_view kDefaultOtherWindowTitle = "Zan Window";

enum class TabTearOffTargetKind {
  kNewWindow,
  kExistingWindow,
};

struct TabTearOffStripTab {
  int id = -1;
  int index = -1;
  bool is_placeholder = false;
  bool pinned = false;
  std::string split_id;
};

struct TabTearOffTargetWindow {
  std::string window_id;
  bool exists = false;
  bool is_self = false;
  bool is_normal = true;
  bool is_member = false;
  bool is_closing = false;
  bool profile_matches = false;
};

struct TabTearOffPlanInput {
  TabTearOffTargetKind target_kind = TabTearOffTargetKind::kNewWindow;
  std::vector<int> requested_ids;
  std::vector<TabTearOffStripTab> strip_tabs;
  TabTearOffTargetWindow target_window;
};

struct TabTearOffPlan {
  bool ok = false;
  std::string reason;
  // Deduplicated, valid, non-placeholder indices in ascending TabStripModel
  // order, with matching tab IDs in the same order.
  std::vector<int> movable_indices;
  std::vector<int> movable_ids;
  // Split IDs whose tabs are only partially included in `movable_indices` (or
  // degenerate < 2 tab splits) and must be broken via `RemoveSplit` before
  // `MoveTabsToExistingWindow`.
  std::vector<std::string> splits_to_break;
  // Representative tab index (one per entry in `splits_to_break`) in strip
  // order so the host can resolve `SplitTabId` via `GetSplitForTab(idx)`.
  std::vector<int> split_break_indices;
  int real_tab_count = 0;
};

inline TabTearOffPlan PlanTabTearOff(const TabTearOffPlanInput& in) {
  TabTearOffPlan plan;

  if (in.target_kind == TabTearOffTargetKind::kExistingWindow) {
    if (in.target_window.window_id.empty()) {
      plan.reason = "invalid_target_window";
      return plan;
    }
    if (in.target_window.is_self) {
      plan.reason = "same_window";
      return plan;
    }
    if (!in.target_window.exists) {
      plan.reason = "target_window_not_found";
      return plan;
    }
    if (!in.target_window.is_normal || in.target_window.is_member) {
      plan.reason = "invalid_target_window";
      return plan;
    }
    if (in.target_window.is_closing) {
      plan.reason = "target_window_closing";
      return plan;
    }
    if (!in.target_window.profile_matches) {
      plan.reason = "profile_mismatch";
      return plan;
    }
  }

  if (in.requested_ids.empty()) {
    plan.reason = "no_tabs";
    return plan;
  }

  std::set<int> requested_set;
  for (int id : in.requested_ids) {
    if (id > 0) {
      requested_set.insert(id);
    }
  }
  if (requested_set.empty()) {
    plan.reason = "tab_not_found";
    return plan;
  }

  // Normalize strip order by ascending `index` so callers don't need to
  // pre-sort.
  std::vector<size_t> order(in.strip_tabs.size());
  for (size_t i = 0; i < order.size(); ++i) {
    order[i] = i;
  }
  std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
    return in.strip_tabs[a].index < in.strip_tabs[b].index;
  });

  std::map<std::string, int> split_total_counts;
  std::map<std::string, int> split_moving_counts;
  std::map<std::string, int> split_first_moving_index;
  std::vector<std::string> split_order;

  std::set<int> seen_ids;
  std::set<int> seen_indices;
  for (size_t pos : order) {
    const TabTearOffStripTab& tab = in.strip_tabs[pos];
    if (tab.index < 0 || tab.id <= 0 || tab.is_placeholder) {
      continue;
    }
    if (!seen_indices.insert(tab.index).second ||
        !seen_ids.insert(tab.id).second) {
      continue;
    }
    ++plan.real_tab_count;

    if (!tab.split_id.empty()) {
      if (split_total_counts[tab.split_id] == 0) {
        split_order.push_back(tab.split_id);
      }
      ++split_total_counts[tab.split_id];
    }

    if (requested_set.contains(tab.id)) {
      plan.movable_indices.push_back(tab.index);
      plan.movable_ids.push_back(tab.id);
      if (!tab.split_id.empty()) {
        if (split_moving_counts[tab.split_id] == 0) {
          split_first_moving_index[tab.split_id] = tab.index;
        }
        ++split_moving_counts[tab.split_id];
      }
    }
  }

  if (plan.movable_indices.empty()) {
    plan.reason = "tab_not_found";
    return plan;
  }

  if (in.target_kind == TabTearOffTargetKind::kNewWindow &&
      static_cast<int>(plan.movable_indices.size()) >= plan.real_tab_count) {
    plan.reason = "only_tab";
    return plan;
  }

  for (const std::string& sid : split_order) {
    const int moving = split_moving_counts[sid];
    const int total = split_total_counts[sid];
    if (moving > 0 && (moving < total || total < 2)) {
      plan.splits_to_break.push_back(sid);
      plan.split_break_indices.push_back(split_first_moving_index[sid]);
    }
  }

  plan.ok = true;
  return plan;
}

struct OtherWindowCandidateInput {
  std::string window_id;
  bool is_self = false;
  bool is_normal = true;
  bool is_member = false;
  bool is_closing = false;
  bool profile_matches = false;
  std::string active_tab_title;
  int real_tab_count = 0;
};

struct OtherWindowCandidate {
  std::string window_id;
  std::string title;
  int tab_count = 0;
};

inline std::string NormalizeOtherWindowTitle(std::string_view raw) {
  size_t start = 0;
  while (start < raw.size() &&
         (raw[start] == ' ' || raw[start] == '\t' || raw[start] == '\r' ||
          raw[start] == '\n')) {
    ++start;
  }
  size_t end = raw.size();
  while (end > start &&
         (raw[end - 1] == ' ' || raw[end - 1] == '\t' ||
          raw[end - 1] == '\r' || raw[end - 1] == '\n')) {
    --end;
  }
  if (start >= end) {
    return std::string(kDefaultOtherWindowTitle);
  }
  return std::string(raw.substr(start, end - start));
}

inline std::vector<OtherWindowCandidate> BuildOtherWindowsCandidates(
    const std::vector<OtherWindowCandidateInput>& inputs) {
  std::vector<OtherWindowCandidate> out;
  std::set<std::string> seen_ids;
  for (const auto& in : inputs) {
    if (in.window_id.empty() || in.is_self || !in.is_normal || in.is_member ||
        in.is_closing || !in.profile_matches) {
      continue;
    }
    if (!seen_ids.insert(in.window_id).second) {
      continue;
    }
    OtherWindowCandidate item;
    item.window_id = in.window_id;
    item.title = NormalizeOtherWindowTitle(in.active_tab_title);
    item.tab_count = std::max(0, in.real_tab_count);
    out.push_back(std::move(item));
  }
  return out;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_TAB_TEAROFF_POLICY_H_
