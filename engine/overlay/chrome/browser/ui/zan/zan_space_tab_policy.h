#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SPACE_TAB_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SPACE_TAB_POLICY_H_

#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace zan {

// Pure C++20 policy and per-(profile, space) active-tab tracker for keeping
// the window's active Space and Chromium's active TabStripModel tab in sync:
// - Switching Spaces saves the outgoing Space's active tab and restores the
//   target Space's remembered active tab (falling back to a tab in that Space,
//   or an invisible empty placeholder when the target Space has no tabs).
// - Activating a tab belonging to another Space switches `active_space_id_` to
//   that tab's Space (Essentials are shared across Spaces of a Profile and do
//   not force a Space switch).
// Zero Chromium header dependencies so offline ASan/UBSan tests compile and
// exercise the exact production logic.

struct SpaceTabEntry {
  int index = -1;
  int tab_id = -1;
  std::string_view space_id = {};
  bool is_placeholder = false;
  bool is_essential = false;
  bool is_discarded = false;
  bool is_pinned = false;
  bool in_valid_space = true;
};

enum class SpaceSwitchTabAction {
  kNoOp,
  kActivateIndex,
  kInsertPlaceholder,
};

struct SpaceSwitchTabDecision {
  SpaceSwitchTabAction action = SpaceSwitchTabAction::kNoOp;
  int target_index = -1;
};

// Returns true when `entry` is a regular (non-placeholder, non-essential) tab
// that belongs to `target_space_id` under the same rules the sidebar UI uses.
constexpr bool TabBelongsToSpace(const SpaceTabEntry& entry,
                                 std::string_view target_space_id) noexcept {
  if (entry.is_placeholder || entry.is_essential) {
    return false;
  }
  if (target_space_id.empty() || entry.space_id.empty() ||
      !entry.in_valid_space) {
    return true;
  }
  return entry.space_id == target_space_id;
}

// Returns true when `entry` is valid as the remembered active tab for
// `target_space_id`. Essentials are shared across all Spaces of a Profile, so
// an Essential explicitly activated while in `target_space_id` remains valid
// when returning to `target_space_id`.
constexpr bool TabValidAsRememberedForSpace(
    const SpaceTabEntry& entry,
    std::string_view target_space_id) noexcept {
  if (entry.is_placeholder) {
    return false;
  }
  return entry.is_essential || TabBelongsToSpace(entry, target_space_id);
}

// Returns true when `entry` should be recorded as the active tab for
// `space_id`.
constexpr bool ShouldRecordActiveTabForSpace(
    const SpaceTabEntry& entry,
    std::string_view space_id) noexcept {
  return !space_id.empty() && entry.tab_id > 0 &&
         TabValidAsRememberedForSpace(entry, space_id);
}

// Decides which tab (if any) to activate when switching the window to
// `target_space_id`:
// 1. If `remembered_tab_id > 0` matches a live/valid tab for `target_space_id`
//    (including an Essential previously active in that Space), activate it.
// 2. Otherwise, if the currently active tab already belongs to
//    `target_space_id`, keep it (kNoOp).
// 3. Otherwise, activate the first non-discarded tab belonging to
//    `target_space_id`.
// 4. Otherwise, activate the first tab (even if discarded) belonging to
//    `target_space_id`.
// 5. Otherwise (`target_space_id` has no tabs of its own), activate an existing
//    empty placeholder tab if present, or request inserting one when
//    `can_insert_placeholder` is true.
inline SpaceSwitchTabDecision PlanTabForSpaceSwitch(
    const std::vector<SpaceTabEntry>& tabs,
    int current_active_index,
    std::string_view target_space_id,
    int remembered_tab_id,
    bool can_insert_placeholder) noexcept {
  if (target_space_id.empty() || tabs.empty()) {
    return {};
  }

  // 1. Remembered active tab for target Space.
  if (remembered_tab_id > 0) {
    for (const SpaceTabEntry& e : tabs) {
      if (e.tab_id == remembered_tab_id &&
          TabValidAsRememberedForSpace(e, target_space_id)) {
        if (e.index == current_active_index) {
          return {SpaceSwitchTabAction::kNoOp, e.index};
        }
        return {SpaceSwitchTabAction::kActivateIndex, e.index};
      }
    }
  }

  // 2. Current active tab already belongs to target Space.
  for (const SpaceTabEntry& e : tabs) {
    if (e.index == current_active_index &&
        TabBelongsToSpace(e, target_space_id)) {
      return {SpaceSwitchTabAction::kNoOp, e.index};
    }
  }

  // 3. First non-discarded tab in target Space.
  for (const SpaceTabEntry& e : tabs) {
    if (TabBelongsToSpace(e, target_space_id) && !e.is_discarded) {
      return {SpaceSwitchTabAction::kActivateIndex, e.index};
    }
  }

  // 4. First tab (even if discarded) in target Space.
  for (const SpaceTabEntry& e : tabs) {
    if (TabBelongsToSpace(e, target_space_id)) {
      return {SpaceSwitchTabAction::kActivateIndex, e.index};
    }
  }

  // 5. Target Space has no tabs: reuse existing placeholder or insert one.
  for (const SpaceTabEntry& e : tabs) {
    if (e.is_placeholder) {
      if (e.index == current_active_index) {
        return {SpaceSwitchTabAction::kNoOp, e.index};
      }
      return {SpaceSwitchTabAction::kActivateIndex, e.index};
    }
  }
  if (can_insert_placeholder) {
    return {SpaceSwitchTabAction::kInsertPlaceholder, -1};
  }
  return {};
}

struct TabActivationSpaceInput {
  std::string_view active_space_id = {};
  std::string_view tab_space_id = {};
  bool is_placeholder = false;
  bool is_essential = false;
  bool tab_space_is_valid = true;
  bool is_restoring_session = false;
  bool suppress_follow = false;
};

// Returns true when activating a tab with `tab_space_id` should switch the
// window's `active_space_id_` to `tab_space_id`.
constexpr bool ShouldSwitchSpaceForActivatedTab(
    const TabActivationSpaceInput& in) noexcept {
  if (in.suppress_follow || in.is_restoring_session || in.is_placeholder ||
      in.is_essential) {
    return false;
  }
  if (in.tab_space_id.empty() || !in.tab_space_is_valid) {
    return false;
  }
  return in.tab_space_id != in.active_space_id;
}

// Per-window tracker storing the last active tab id for each (profile, space).
class SpaceActiveTabTracker {
 public:
  void Record(std::string_view profile_id,
              std::string_view space_id,
              int tab_id) {
    if (profile_id.empty() || space_id.empty() || tab_id <= 0) {
      return;
    }
    by_profile_[std::string(profile_id)][std::string(space_id)] = tab_id;
  }

  int Lookup(std::string_view profile_id, std::string_view space_id) const {
    if (profile_id.empty() || space_id.empty()) {
      return -1;
    }
    const auto pit = by_profile_.find(std::string(profile_id));
    if (pit == by_profile_.end()) {
      return -1;
    }
    const auto sit = pit->second.find(std::string(space_id));
    return sit != pit->second.end() ? sit->second : -1;
  }

  void OnTabReplaced(std::string_view profile_id,
                     int old_tab_id,
                     int new_tab_id) {
    if (profile_id.empty() || old_tab_id <= 0 || new_tab_id <= 0 ||
        old_tab_id == new_tab_id) {
      return;
    }
    const auto pit = by_profile_.find(std::string(profile_id));
    if (pit == by_profile_.end()) {
      return;
    }
    for (auto& [space, tid] : pit->second) {
      if (tid == old_tab_id) {
        tid = new_tab_id;
      }
    }
  }

  void OnTabRemoved(std::string_view profile_id, int tab_id) {
    if (profile_id.empty() || tab_id <= 0) {
      return;
    }
    const auto pit = by_profile_.find(std::string(profile_id));
    if (pit == by_profile_.end()) {
      return;
    }
    for (auto it = pit->second.begin(); it != pit->second.end();) {
      if (it->second == tab_id) {
        it = pit->second.erase(it);
      } else {
        ++it;
      }
    }
  }

  void OnSpaceDeleted(std::string_view profile_id, std::string_view space_id) {
    ClearSpace(profile_id, space_id);
  }

  void ClearSpace(std::string_view profile_id, std::string_view space_id) {
    if (profile_id.empty() || space_id.empty()) {
      return;
    }
    const auto pit = by_profile_.find(std::string(profile_id));
    if (pit == by_profile_.end()) {
      return;
    }
    pit->second.erase(std::string(space_id));
  }

 private:
  std::map<std::string, std::map<std::string, int>> by_profile_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SPACE_TAB_POLICY_H_
