#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_tab_tearoff_policy.h"

namespace {

int g_checks = 0;

void Check(bool ok, const char* msg) {
  ++g_checks;
  if (!ok) {
    std::cerr << "TAB_TEAROFF_POLICY_FAIL: " << msg << "\n";
    std::exit(1);
  }
}

zan::TabTearOffStripTab MakeTab(int id,
                                int index,
                                bool placeholder = false,
                                bool pinned = false,
                                std::string split_id = {}) {
  zan::TabTearOffStripTab t;
  t.id = id;
  t.index = index;
  t.is_placeholder = placeholder;
  t.pinned = pinned;
  t.split_id = std::move(split_id);
  return t;
}

zan::TabTearOffTargetWindow MakeValidTarget(std::string wid = "win-2") {
  zan::TabTearOffTargetWindow tw;
  tw.window_id = std::move(wid);
  tw.exists = true;
  tw.is_self = false;
  tw.is_normal = true;
  tw.is_member = false;
  tw.is_closing = false;
  tw.profile_matches = true;
  return tw;
}

}  // namespace

int main() {
  // 1. Only-tab protection on detach to new window.
  {
    zan::TabTearOffPlanInput in;
    in.target_kind = zan::TabTearOffTargetKind::kNewWindow;
    in.requested_ids = {10};
    in.strip_tabs = {MakeTab(10, 0)};
    auto plan = zan::PlanTabTearOff(in);
    Check(!plan.ok && plan.reason == "only_tab", "single tab rejected as only_tab");
    Check(plan.real_tab_count == 1, "single tab real_tab_count == 1");
  }

  // 2. Placeholder does not count as a real tab for only-tab protection.
  {
    zan::TabTearOffPlanInput in;
    in.target_kind = zan::TabTearOffTargetKind::kNewWindow;
    in.requested_ids = {10};
    in.strip_tabs = {MakeTab(10, 0), MakeTab(11, 1, /*placeholder=*/true)};
    auto plan = zan::PlanTabTearOff(in);
    Check(!plan.ok && plan.reason == "only_tab",
          "1 real + 1 placeholder rejected as only_tab");
    Check(plan.real_tab_count == 1, "placeholder excluded from real_tab_count");
  }

  // 3. Detaching ALL real tabs to new window rejected as only_tab.
  {
    zan::TabTearOffPlanInput in;
    in.target_kind = zan::TabTearOffTargetKind::kNewWindow;
    in.requested_ids = {20, 10};
    in.strip_tabs = {MakeTab(10, 0), MakeTab(20, 1)};
    auto plan = zan::PlanTabTearOff(in);
    Check(!plan.ok && plan.reason == "only_tab",
          "all real tabs to new window rejected as only_tab");
  }

  // 4. Multi-select dedup, strip-order sorting, invalid ID & placeholder filtering.
  {
    zan::TabTearOffPlanInput in;
    in.target_kind = zan::TabTearOffTargetKind::kNewWindow;
    in.requested_ids = {30, -5, 0, 999, 10, 30, 40};
    // Intentionally unsorted strip_tabs to verify index sorting.
    in.strip_tabs = {
        MakeTab(40, 3, /*placeholder=*/true),
        MakeTab(30, 2),
        MakeTab(10, 0),
        MakeTab(20, 1),
    };
    auto plan = zan::PlanTabTearOff(in);
    Check(plan.ok, "valid multi-select detach succeeds");
    Check(plan.real_tab_count == 3, "real_tab_count == 3");
    Check((plan.movable_indices == std::vector<int>{0, 2}),
          "movable_indices sorted ascending and deduplicated");
    Check((plan.movable_ids == std::vector<int>{10, 30}),
          "movable_ids match ascending strip order");
    Check(plan.splits_to_break.empty(), "no splits to break");
  }

  // 5. Empty / invalid / placeholder-only requests rejected.
  {
    zan::TabTearOffPlanInput empty_in;
    empty_in.target_kind = zan::TabTearOffTargetKind::kNewWindow;
    empty_in.strip_tabs = {MakeTab(10, 0), MakeTab(20, 1)};
    auto p1 = zan::PlanTabTearOff(empty_in);
    Check(!p1.ok && p1.reason == "no_tabs", "empty requested_ids -> no_tabs");

    zan::TabTearOffPlanInput bad_in;
    bad_in.target_kind = zan::TabTearOffTargetKind::kNewWindow;
    bad_in.requested_ids = {-1, 0};
    bad_in.strip_tabs = {MakeTab(10, 0), MakeTab(20, 1)};
    auto p2 = zan::PlanTabTearOff(bad_in);
    Check(!p2.ok && p2.reason == "tab_not_found",
          "non-positive IDs -> tab_not_found");

    zan::TabTearOffPlanInput ph_in;
    ph_in.target_kind = zan::TabTearOffTargetKind::kNewWindow;
    ph_in.requested_ids = {99};
    ph_in.strip_tabs = {MakeTab(10, 0), MakeTab(99, 1, /*placeholder=*/true)};
    auto p3 = zan::PlanTabTearOff(ph_in);
    Check(!p3.ok && p3.reason == "tab_not_found",
          "placeholder-only request -> tab_not_found");
  }

  // 6. Move to existing window allows moving the last real tab.
  {
    zan::TabTearOffPlanInput in;
    in.target_kind = zan::TabTearOffTargetKind::kExistingWindow;
    in.requested_ids = {10};
    in.strip_tabs = {MakeTab(10, 0)};
    in.target_window = MakeValidTarget("win-2");
    auto plan = zan::PlanTabTearOff(in);
    Check(plan.ok, "moving last real tab to existing window is allowed");
    Check((plan.movable_indices == std::vector<int>{0}), "index 0 movable");
  }

  // 7. Existing window validation rejections.
  {
    auto run_target = [](zan::TabTearOffTargetWindow tw) {
      zan::TabTearOffPlanInput in;
      in.target_kind = zan::TabTearOffTargetKind::kExistingWindow;
      in.requested_ids = {10};
      in.strip_tabs = {MakeTab(10, 0), MakeTab(20, 1)};
      in.target_window = std::move(tw);
      return zan::PlanTabTearOff(in);
    };

    {
      auto tw = MakeValidTarget("");
      auto p = run_target(tw);
      Check(!p.ok && p.reason == "invalid_target_window",
            "empty target window_id rejected");
    }
    {
      auto tw = MakeValidTarget("win-1");
      tw.is_self = true;
      auto p = run_target(tw);
      Check(!p.ok && p.reason == "same_window", "self window rejected");
    }
    {
      auto tw = MakeValidTarget("win-missing");
      tw.exists = false;
      auto p = run_target(tw);
      Check(!p.ok && p.reason == "target_window_not_found",
            "missing target window rejected");
    }
    {
      auto tw = MakeValidTarget("win-popup");
      tw.is_normal = false;
      auto p = run_target(tw);
      Check(!p.ok && p.reason == "invalid_target_window",
            "non-normal window rejected");
    }
    {
      auto tw = MakeValidTarget("win-member");
      tw.is_member = true;
      auto p = run_target(tw);
      Check(!p.ok && p.reason == "invalid_target_window",
            "ZanWindowGroup member window rejected");
    }
    {
      auto tw = MakeValidTarget("win-closing");
      tw.is_closing = true;
      auto p = run_target(tw);
      Check(!p.ok && p.reason == "target_window_closing",
            "closing window rejected");
    }
    {
      auto tw = MakeValidTarget("win-otr");
      tw.profile_matches = false;
      auto p = run_target(tw);
      Check(!p.ok && p.reason == "profile_mismatch",
            "profile/OTR mismatch rejected");
    }
  }

  // 8. Split-tab safety: partial split broken, full split kept intact.
  {
    zan::TabTearOffPlanInput partial;
    partial.target_kind = zan::TabTearOffTargetKind::kNewWindow;
    partial.requested_ids = {10};
    partial.strip_tabs = {
        MakeTab(10, 0, false, false, "sp-1"),
        MakeTab(20, 1, false, false, "sp-1"),
        MakeTab(30, 2),
    };
    auto p = zan::PlanTabTearOff(partial);
    Check(p.ok, "partial split detach planned ok");
    Check((p.splits_to_break == std::vector<std::string>{"sp-1"}),
          "partial split marked to break");
    Check((p.split_break_indices == std::vector<int>{0}),
          "partial split break index recorded");
  }
  {
    zan::TabTearOffPlanInput full;
    full.target_kind = zan::TabTearOffTargetKind::kNewWindow;
    full.requested_ids = {20, 10};
    full.strip_tabs = {
        MakeTab(10, 0, false, false, "sp-1"),
        MakeTab(20, 1, false, false, "sp-1"),
        MakeTab(30, 2),
    };
    auto p = zan::PlanTabTearOff(full);
    Check(p.ok, "full split detach planned ok");
    Check(p.splits_to_break.empty(), "full split pair NOT broken");
    Check(p.split_break_indices.empty(), "no break indices for full split");
    Check((p.movable_indices == std::vector<int>{0, 1}),
          "both split tabs movable in strip order");
  }
  {
    // Mixed: sp-1 full, sp-2 partial, sp-3 degenerate (1 tab).
    zan::TabTearOffPlanInput mixed;
    mixed.target_kind = zan::TabTearOffTargetKind::kExistingWindow;
    mixed.target_window = MakeValidTarget("win-2");
    mixed.requested_ids = {10, 20, 30, 50};
    mixed.strip_tabs = {
        MakeTab(10, 0, false, false, "sp-1"),
        MakeTab(20, 1, false, false, "sp-1"),
        MakeTab(30, 2, false, false, "sp-2"),
        MakeTab(40, 3, false, false, "sp-2"),
        MakeTab(50, 4, false, false, "sp-3"),
    };
    auto p = zan::PlanTabTearOff(mixed);
    Check(p.ok, "mixed split move planned ok");
    Check((p.splits_to_break == std::vector<std::string>{"sp-2", "sp-3"}),
          "only partial and degenerate splits broken");
    Check((p.split_break_indices == std::vector<int>{2, 4}),
          "break indices match sp-2 and sp-3");
  }

  // 9. BuildOtherWindowsCandidates filtering, order, dedup, title fallback.
  {
    std::vector<zan::OtherWindowCandidateInput> inputs = {
        {.window_id = "w-self",
         .is_self = true,
         .is_normal = true,
         .profile_matches = true,
         .active_tab_title = "Self",
         .real_tab_count = 3},
        {.window_id = "",
         .is_normal = true,
         .profile_matches = true,
         .active_tab_title = "EmptyId",
         .real_tab_count = 1},
        {.window_id = "w-popup",
         .is_normal = false,
         .profile_matches = true,
         .active_tab_title = "Popup",
         .real_tab_count = 1},
        {.window_id = "w-member",
         .is_normal = true,
         .is_member = true,
         .profile_matches = true,
         .active_tab_title = "Member",
         .real_tab_count = 2},
        {.window_id = "w-closing",
         .is_normal = true,
         .is_closing = true,
         .profile_matches = true,
         .active_tab_title = "Closing",
         .real_tab_count = 2},
        {.window_id = "w-otr",
         .is_normal = true,
         .profile_matches = false,
         .active_tab_title = "OTR",
         .real_tab_count = 2},
        {.window_id = "w-2",
         .is_normal = true,
         .profile_matches = true,
         .active_tab_title = "  Docs  ",
         .real_tab_count = 4},
        {.window_id = "w-2",
         .is_normal = true,
         .profile_matches = true,
         .active_tab_title = "Duplicate",
         .real_tab_count = 9},
        {.window_id = "w-3",
         .is_normal = true,
         .profile_matches = true,
         .active_tab_title = "   \t\n ",
         .real_tab_count = -2},
    };
    auto out = zan::BuildOtherWindowsCandidates(inputs);
    Check(out.size() == 2, "only 2 eligible other windows");
    Check(out[0].window_id == "w-2" && out[0].title == "Docs" &&
              out[0].tab_count == 4,
          "first candidate preserves activation order and trims title");
    Check(out[1].window_id == "w-3" && out[1].title == "Zan Window" &&
              out[1].tab_count == 0,
          "blank title falls back to 'Zan Window' and negative tab_count clamps to 0");
  }

  std::cout << "TAB_TEAROFF_POLICY_TEST_OK: " << g_checks << " checks passed\n";
  return 0;
}
