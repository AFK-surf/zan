// Pure C++20 unit tests for `zan_delete_space_policy.h`.

#include <cassert>
#include <vector>

#include "chrome/browser/ui/zan/zan_delete_space_policy.h"

using zan::DeletedSpaceTabInfo;
using zan::DeletedSpaceTabPlan;
using zan::PlanDeletedSpaceTabCleanup;

int main() {
  // 1. Deleting the sole populated Space after creating a new empty Space:
  //    closes all tabs of the deleted Space and inserts an empty placeholder
  //    so the window stays open showing the clean empty Space.
  {
    const std::vector<DeletedSpaceTabInfo> tabs = {
        {0, "sp-old", false, false},
        {1, "sp-old", false, false},
    };
    const DeletedSpaceTabPlan plan = PlanDeletedSpaceTabCleanup(
        tabs, /*active_index=*/0, "sp-old", "sp-new", "sp-old",
        /*switching_to_fallback=*/true);
    assert((plan.close_indices == std::vector<int>{0, 1}));
    assert(plan.activate_index == -1);
    assert(plan.insert_placeholder);
  }

  // 2. Three Spaces: deleting active Space when fallback Space is empty and
  //    a third Space still has tabs -> inserts empty placeholder rather than
  //    jumping to the third Space.
  {
    const std::vector<DeletedSpaceTabInfo> tabs = {
        {0, "sp-old", false, false},
        {1, "sp-other", false, false},
    };
    const DeletedSpaceTabPlan plan = PlanDeletedSpaceTabCleanup(
        tabs, /*active_index=*/0, "sp-old", "sp-new", "sp-old",
        /*switching_to_fallback=*/true);
    assert((plan.close_indices == std::vector<int>{0}));
    assert(plan.activate_index == -1);
    assert(plan.insert_placeholder);
  }

  // 3. Deleting active Space when fallback Space already has tabs -> activates
  //    the fallback Space's tab and closes the deleted Space's tabs.
  {
    const std::vector<DeletedSpaceTabInfo> tabs = {
        {0, "sp-old", false, false},
        {1, "sp-new", false, false},
        {2, "sp-old", false, false},
    };
    const DeletedSpaceTabPlan plan = PlanDeletedSpaceTabCleanup(
        tabs, /*active_index=*/0, "sp-old", "sp-new", "sp-old",
        /*switching_to_fallback=*/true);
    assert((plan.close_indices == std::vector<int>{0, 2}));
    assert(plan.activate_index == 1);
    assert(!plan.insert_placeholder);
  }

  // 4. Deleting a background Space while viewing another Space -> closes only
  //    the deleted Space's tabs without disturbing the active tab.
  {
    const std::vector<DeletedSpaceTabInfo> tabs = {
        {0, "sp-old", false, false},
        {1, "sp-active", false, false},
    };
    const DeletedSpaceTabPlan plan = PlanDeletedSpaceTabCleanup(
        tabs, /*active_index=*/1, "sp-old", "sp-active", "sp-active",
        /*switching_to_fallback=*/false);
    assert((plan.close_indices == std::vector<int>{0}));
    assert(plan.activate_index == -1);
    assert(!plan.insert_placeholder);
  }

  // 5. Global Favorite/Essential tabs are never closed even if their cached
  //    space_id matched the deleted Space.
  {
    const std::vector<DeletedSpaceTabInfo> tabs = {
        {0, "sp-old", false, true},
        {1, "sp-old", false, false},
    };
    const DeletedSpaceTabPlan plan = PlanDeletedSpaceTabCleanup(
        tabs, /*active_index=*/1, "sp-old", "sp-new", "sp-old",
        /*switching_to_fallback=*/true);
    assert((plan.close_indices == std::vector<int>{1}));
    assert(plan.activate_index == -1);
    assert(plan.insert_placeholder);
  }

  // 6. Untagged startup tabs (empty space_id) inherit browser_prev_space_id
  //    and are closed when that Space is deleted instead of leaking into the
  //    new empty Space.
  {
    const std::vector<DeletedSpaceTabInfo> tabs = {
        {0, "", false, false},
    };
    const DeletedSpaceTabPlan plan = PlanDeletedSpaceTabCleanup(
        tabs, /*active_index=*/0, "sp-old", "sp-new", "sp-old",
        /*switching_to_fallback=*/true);
    assert((plan.close_indices == std::vector<int>{0}));
    assert(plan.activate_index == -1);
    assert(plan.insert_placeholder);
  }

  return 0;
}
