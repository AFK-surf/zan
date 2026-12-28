#include "chrome/browser/ui/zan/zan_space_tab_policy.h"

#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

namespace {

using zan::PlanTabForSpaceSwitch;
using zan::ShouldRecordActiveTabForSpace;
using zan::ShouldSwitchSpaceForActivatedTab;
using zan::SpaceActiveTabTracker;
using zan::SpaceSwitchTabAction;
using zan::SpaceSwitchTabDecision;
using zan::SpaceTabEntry;
using zan::TabActivationSpaceInput;

SpaceTabEntry MakeTab(int index,
                      int tab_id,
                      std::string_view space_id,
                      bool is_placeholder = false,
                      bool is_essential = false,
                      bool is_discarded = false,
                      bool is_pinned = false,
                      bool in_valid_space = true) {
  SpaceTabEntry e;
  e.index = index;
  e.tab_id = tab_id;
  e.space_id = space_id;
  e.is_placeholder = is_placeholder;
  e.is_essential = is_essential;
  e.is_discarded = is_discarded;
  e.is_pinned = is_pinned;
  e.in_valid_space = in_valid_space;
  return e;
}

void TestRememberedTabRestoredPerSpace() {
  const std::vector<SpaceTabEntry> tabs = {
      MakeTab(0, 101, "sp-a"),
      MakeTab(1, 102, "sp-a"),
      MakeTab(2, 201, "sp-b"),
      MakeTab(3, 202, "sp-b"),
  };

  // Switching from sp-a (102 active) to sp-b with remembered 202 -> activates 3.
  const SpaceSwitchTabDecision d1 =
      PlanTabForSpaceSwitch(tabs, /*current_active_index=*/1, "sp-b",
                            /*remembered_tab_id=*/202,
                            /*can_insert_placeholder=*/true);
  assert(d1.action == SpaceSwitchTabAction::kActivateIndex);
  assert(d1.target_index == 3);

  // Switching back to sp-a with remembered 102 -> activates 1.
  const SpaceSwitchTabDecision d2 =
      PlanTabForSpaceSwitch(tabs, /*current_active_index=*/3, "sp-a",
                            /*remembered_tab_id=*/102,
                            /*can_insert_placeholder=*/true);
  assert(d2.action == SpaceSwitchTabAction::kActivateIndex);
  assert(d2.target_index == 1);

  // Switching to sp-a when remembered 102 is already active -> kNoOp.
  const SpaceSwitchTabDecision d3 =
      PlanTabForSpaceSwitch(tabs, /*current_active_index=*/1, "sp-a",
                            /*remembered_tab_id=*/102,
                            /*can_insert_placeholder=*/true);
  assert(d3.action == SpaceSwitchTabAction::kNoOp);
  assert(d3.target_index == 1);
}

void TestFallbackPrefersLiveTabThenDiscarded() {
  const std::vector<SpaceTabEntry> tabs = {
      MakeTab(0, 101, "sp-a"),
      MakeTab(1, 201, "sp-b", /*is_placeholder=*/false, /*is_essential=*/false,
              /*is_discarded=*/true, /*is_pinned=*/true),
      MakeTab(2, 202, "sp-b", /*is_placeholder=*/false, /*is_essential=*/false,
              /*is_discarded=*/false, /*is_pinned=*/false),
  };

  // No remembered tab for sp-b -> picks live tab 202 (index 2) over discarded 201.
  const SpaceSwitchTabDecision d1 =
      PlanTabForSpaceSwitch(tabs, /*current_active_index=*/0, "sp-b",
                            /*remembered_tab_id=*/-1,
                            /*can_insert_placeholder=*/true);
  assert(d1.action == SpaceSwitchTabAction::kActivateIndex);
  assert(d1.target_index == 2);

  // If sp-b has only a discarded tab, fall back to it.
  const std::vector<SpaceTabEntry> only_discarded = {
      MakeTab(0, 101, "sp-a"),
      MakeTab(1, 201, "sp-b", /*is_placeholder=*/false, /*is_essential=*/false,
              /*is_discarded=*/true, /*is_pinned=*/true),
  };
  const SpaceSwitchTabDecision d2 =
      PlanTabForSpaceSwitch(only_discarded, /*current_active_index=*/0, "sp-b",
                            /*remembered_tab_id=*/-1,
                            /*can_insert_placeholder=*/true);
  assert(d2.action == SpaceSwitchTabAction::kActivateIndex);
  assert(d2.target_index == 1);
}

void TestRememberedTabMovedOrClosedFallsBack() {
  const std::vector<SpaceTabEntry> tabs = {
      MakeTab(0, 101, "sp-a"),
      MakeTab(1, 102, "sp-b"),  // moved from sp-a to sp-b
      MakeTab(2, 201, "sp-b"),
  };

  // sp-a remembered 102, which now lives in sp-b -> must NOT stay on 102;
  // falls back to sp-a's own tab 101 (index 0).
  const SpaceSwitchTabDecision d1 =
      PlanTabForSpaceSwitch(tabs, /*current_active_index=*/1, "sp-a",
                            /*remembered_tab_id=*/102,
                            /*can_insert_placeholder=*/true);
  assert(d1.action == SpaceSwitchTabAction::kActivateIndex);
  assert(d1.target_index == 0);

  // sp-a remembered 999 (closed) -> falls back to sp-a's tab 101.
  const SpaceSwitchTabDecision d2 =
      PlanTabForSpaceSwitch(tabs, /*current_active_index=*/2, "sp-a",
                            /*remembered_tab_id=*/999,
                            /*can_insert_placeholder=*/true);
  assert(d2.action == SpaceSwitchTabAction::kActivateIndex);
  assert(d2.target_index == 0);
}

void TestEmptySpaceUsesPlaceholder() {
  const std::vector<SpaceTabEntry> tabs = {
      MakeTab(0, 101, "sp-a"),
      MakeTab(1, 301, "sp-a", /*is_placeholder=*/false, /*is_essential=*/true),
  };

  // sp-empty has no tabs of its own (Essential does not count unless remembered).
  const SpaceSwitchTabDecision d1 =
      PlanTabForSpaceSwitch(tabs, /*current_active_index=*/0, "sp-empty",
                            /*remembered_tab_id=*/-1,
                            /*can_insert_placeholder=*/true);
  assert(d1.action == SpaceSwitchTabAction::kInsertPlaceholder);

  // When placeholder cannot be inserted, do nothing.
  const SpaceSwitchTabDecision d2 =
      PlanTabForSpaceSwitch(tabs, /*current_active_index=*/0, "sp-empty",
                            /*remembered_tab_id=*/-1,
                            /*can_insert_placeholder=*/false);
  assert(d2.action == SpaceSwitchTabAction::kNoOp);

  // When a placeholder already exists in the strip:
  const std::vector<SpaceTabEntry> with_ph = {
      MakeTab(0, 101, "sp-a"),
      MakeTab(1, -1, "", /*is_placeholder=*/true),
  };
  // Already active on placeholder -> kNoOp (no duplicate placeholder).
  const SpaceSwitchTabDecision d3 =
      PlanTabForSpaceSwitch(with_ph, /*current_active_index=*/1, "sp-empty-2",
                            /*remembered_tab_id=*/-1,
                            /*can_insert_placeholder=*/true);
  assert(d3.action == SpaceSwitchTabAction::kNoOp);
  assert(d3.target_index == 1);

  // Placeholder exists but not active -> activate it.
  const SpaceSwitchTabDecision d4 =
      PlanTabForSpaceSwitch(with_ph, /*current_active_index=*/0, "sp-empty-2",
                            /*remembered_tab_id=*/-1,
                            /*can_insert_placeholder=*/true);
  assert(d4.action == SpaceSwitchTabAction::kActivateIndex);
  assert(d4.target_index == 1);
}

void TestEssentialsAndSpaceFollowPolicy() {
  const std::vector<SpaceTabEntry> tabs = {
      MakeTab(0, 101, "sp-a"),
      MakeTab(1, 201, "sp-b"),
      MakeTab(2, 301, "sp-a", /*is_placeholder=*/false, /*is_essential=*/true),
  };

  // Essential 301 was remembered for sp-b -> switching to sp-b restores 301.
  const SpaceSwitchTabDecision d1 =
      PlanTabForSpaceSwitch(tabs, /*current_active_index=*/0, "sp-b",
                            /*remembered_tab_id=*/301,
                            /*can_insert_placeholder=*/true);
  assert(d1.action == SpaceSwitchTabAction::kActivateIndex);
  assert(d1.target_index == 2);

  // Essential active in sp-a; switching to sp-b (no remembered tab) -> activates
  // sp-b's own tab 201 instead of staying on the Essential.
  const SpaceSwitchTabDecision d2 =
      PlanTabForSpaceSwitch(tabs, /*current_active_index=*/2, "sp-b",
                            /*remembered_tab_id=*/-1,
                            /*can_insert_placeholder=*/true);
  assert(d2.action == SpaceSwitchTabAction::kActivateIndex);
  assert(d2.target_index == 1);

  // Activating a regular tab in another Space switches to that Space.
  TabActivationSpaceInput in;
  in.active_space_id = "sp-a";
  in.tab_space_id = "sp-b";
  in.is_placeholder = false;
  in.is_essential = false;
  in.tab_space_is_valid = true;
  in.is_restoring_session = false;
  in.suppress_follow = false;
  assert(ShouldSwitchSpaceForActivatedTab(in));

  // Same Space -> no switch.
  in.tab_space_id = "sp-a";
  assert(!ShouldSwitchSpaceForActivatedTab(in));

  // Essential -> no switch.
  in.tab_space_id = "sp-b";
  in.is_essential = true;
  assert(!ShouldSwitchSpaceForActivatedTab(in));

  // Placeholder -> no switch.
  in.is_essential = false;
  in.is_placeholder = true;
  assert(!ShouldSwitchSpaceForActivatedTab(in));

  // Invalid / deleted Space -> no switch.
  in.is_placeholder = false;
  in.tab_space_is_valid = false;
  assert(!ShouldSwitchSpaceForActivatedTab(in));

  // Session restore -> no switch.
  in.tab_space_is_valid = true;
  in.is_restoring_session = true;
  assert(!ShouldSwitchSpaceForActivatedTab(in));

  // Suppressed during explicit Space switch -> no switch.
  in.is_restoring_session = false;
  in.suppress_follow = true;
  assert(!ShouldSwitchSpaceForActivatedTab(in));
}

void TestTrackerLifecycleAndProfileIsolation() {
  SpaceActiveTabTracker tracker;
  tracker.Record("Default", "sp-a", 10);
  tracker.Record("Default", "sp-b", 20);
  tracker.Record("Profile 1", "sp-a", 99);

  assert(tracker.Lookup("Default", "sp-a") == 10);
  assert(tracker.Lookup("Default", "sp-b") == 20);
  assert(tracker.Lookup("Profile 1", "sp-a") == 99);
  assert(tracker.Lookup("Default", "sp-c") == -1);

  // Tab replacement migrates remembered id only in that profile.
  tracker.OnTabReplaced("Default", 10, 11);
  assert(tracker.Lookup("Default", "sp-a") == 11);
  assert(tracker.Lookup("Profile 1", "sp-a") == 99);

  // Tab removal clears only spaces pointing to that tab.
  tracker.OnTabRemoved("Default", 11);
  assert(tracker.Lookup("Default", "sp-a") == -1);
  assert(tracker.Lookup("Default", "sp-b") == 20);

  // Space deletion clears only that space.
  tracker.OnSpaceDeleted("Default", "sp-b");
  assert(tracker.Lookup("Default", "sp-b") == -1);
  assert(tracker.Lookup("Profile 1", "sp-a") == 99);

  // ShouldRecordActiveTabForSpace rejects mismatched spaces & placeholders.
  assert(ShouldRecordActiveTabForSpace(MakeTab(0, 10, "sp-a"), "sp-a"));
  assert(!ShouldRecordActiveTabForSpace(MakeTab(0, 10, "sp-b"), "sp-a"));
  assert(!ShouldRecordActiveTabForSpace(
      MakeTab(0, -1, "", /*is_placeholder=*/true), "sp-a"));
  assert(ShouldRecordActiveTabForSpace(
      MakeTab(0, 50, "sp-b", /*is_placeholder=*/false, /*is_essential=*/true),
      "sp-a"));
}

void TestBidirectionalStateMachineSimulation() {
  std::vector<SpaceTabEntry> tabs = {
      MakeTab(0, 101, "sp-a"),
      MakeTab(1, 102, "sp-a"),
      MakeTab(2, 201, "sp-b"),
      MakeTab(3, 202, "sp-b"),
  };
  SpaceActiveTabTracker tracker;
  std::string active_space = "sp-a";
  int active_idx = 1;  // 102 active in sp-a

  auto switch_space = [&](const std::string& next_space) {
    if (active_idx >= 0 && active_idx < static_cast<int>(tabs.size())) {
      if (tabs[active_idx].is_placeholder) {
        tracker.ClearSpace("Default", active_space);
      } else if (ShouldRecordActiveTabForSpace(tabs[active_idx],
                                               active_space)) {
        tracker.Record("Default", active_space, tabs[active_idx].tab_id);
      }
    }
    active_space = next_space;
    const SpaceSwitchTabDecision dec = PlanTabForSpaceSwitch(
        tabs, active_idx, active_space, tracker.Lookup("Default", active_space),
        /*can_insert_placeholder=*/true);
    if (dec.action == SpaceSwitchTabAction::kActivateIndex) {
      active_idx = dec.target_index;
      if (ShouldRecordActiveTabForSpace(tabs[active_idx], active_space)) {
        tracker.Record("Default", active_space, tabs[active_idx].tab_id);
      }
    } else if (dec.action == SpaceSwitchTabAction::kInsertPlaceholder) {
      tabs.push_back(MakeTab(static_cast<int>(tabs.size()), -1, "",
                             /*is_placeholder=*/true));
      active_idx = static_cast<int>(tabs.size()) - 1;
      tracker.ClearSpace("Default", active_space);
    }
  };

  auto activate_tab = [&](int idx) {
    if (active_idx >= 0 && active_idx < static_cast<int>(tabs.size()) &&
        ShouldRecordActiveTabForSpace(tabs[active_idx], active_space)) {
      tracker.Record("Default", active_space, tabs[active_idx].tab_id);
    }
    active_idx = idx;
    TabActivationSpaceInput in;
    in.active_space_id = active_space;
    in.tab_space_id = tabs[idx].space_id;
    in.is_placeholder = tabs[idx].is_placeholder;
    in.is_essential = tabs[idx].is_essential;
    in.tab_space_is_valid = tabs[idx].in_valid_space;
    if (ShouldSwitchSpaceForActivatedTab(in)) {
      active_space = std::string(tabs[idx].space_id);
    }
    if (ShouldRecordActiveTabForSpace(tabs[idx], active_space)) {
      tracker.Record("Default", active_space, tabs[idx].tab_id);
    }
  };

  // 1. Switch sp-a -> sp-b: activates 201 (first tab in sp-b), remembers 102 for sp-a.
  switch_space("sp-b");
  assert(active_space == "sp-b");
  assert(tabs[active_idx].tab_id == 201);
  assert(tracker.Lookup("Default", "sp-a") == 102);

  // 2. Activate 202 in sp-b, then switch back to sp-a -> restores 102!
  activate_tab(3);
  assert(active_space == "sp-b");
  assert(tabs[active_idx].tab_id == 202);
  switch_space("sp-a");
  assert(active_space == "sp-a");
  assert(tabs[active_idx].tab_id == 102);

  // 3. Activate 201 (belongs to sp-b) while in sp-a -> switches to sp-b and records 201!
  activate_tab(2);
  assert(active_space == "sp-b");
  assert(tabs[active_idx].tab_id == 201);
  assert(tracker.Lookup("Default", "sp-b") == 201);

  // 4. Switch to empty sp-c -> inserts placeholder.
  switch_space("sp-c");
  assert(active_space == "sp-c");
  assert(tabs[active_idx].is_placeholder);

  // 5. Switch back to sp-b -> restores 201; switch to sp-a -> restores 102.
  switch_space("sp-b");
  assert(active_space == "sp-b");
  assert(tabs[active_idx].tab_id == 201);
  switch_space("sp-a");
  assert(active_space == "sp-a");
  assert(tabs[active_idx].tab_id == 102);
}

}  // namespace

int main() {
  TestRememberedTabRestoredPerSpace();
  TestFallbackPrefersLiveTabThenDiscarded();
  TestRememberedTabMovedOrClosedFallsBack();
  TestEmptySpaceUsesPlaceholder();
  TestEssentialsAndSpaceFollowPolicy();
  TestTrackerLifecycleAndProfileIsolation();
  TestBidirectionalStateMachineSimulation();
  std::printf("space_tab_policy_test: all assertions passed\n");
  return 0;
}
