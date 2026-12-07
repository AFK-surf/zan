#include "chrome/browser/ui/zan/zan_tab_slots.h"

#include <cstdlib>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace {

int g_assertions = 0;
int g_failures = 0;

void Expect(bool cond, const char* msg) {
  ++g_assertions;
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    ++g_failures;
  }
}

}  // namespace

int main() {
  using zan::LiveTabSlotInput;
  using zan::TabSlotEntry;
  using zan::TabSlotHydrator;
  using zan::WindowTabSlotsRecord;

  // 1. Batched restore of duplicate URLs consumes slots 1-to-1 (A then B, NEVER A/A).
  std::map<std::string, WindowTabSlotsRecord> windows;
  WindowTabSlotsRecord w1;
  w1.updated_at_ms = 100;
  w1.closed = false;
  w1.slots["https://example.test/"] = {
      TabSlotEntry{"work", "A"},
      TabSlotEntry{"home", "B"},
  };
  windows["w1"] = w1;

  TabSlotHydrator hydrator;
  auto claimed1 = hydrator.Load(
      "w1", {"https://example.test/", "https://example.test/"}, {"w1"}, windows,
      {});
  Expect(claimed1.has_value() && *claimed1 == "w1", "claims exact window w1");

  // Batch 1 arrives with tab 1:
  auto s1 = hydrator.ConsumeNextForUrl("https://example.test/");
  Expect(s1.has_value() && s1->space_id == "work" && s1->folder_id == "A",
         "batch 1 consumes slot A");

  // Batch 2 arrives later with tab 2 (same URL):
  auto s2 = hydrator.ConsumeNextForUrl("https://example.test/");
  Expect(s2.has_value() && s2->space_id == "home" && s2->folder_id == "B",
         "batch 2 consumes slot B (not A/A)");

  // Third tab with same URL gets nullopt (no recycled slot):
  auto s3 = hydrator.ConsumeNextForUrl("https://example.test/");
  Expect(!s3.has_value(), "third duplicate tab gets no stale slot");

  // 2. Two restored windows sharing a URL each claim ONLY their own record by
  //    URL multiset overlap (Astra R5 probe: A gets anchor=A shared=A, B gets B/B).
  std::map<std::string, WindowTabSlotsRecord> two_wins;
  for (const std::string& id : std::vector<std::string>{"A", "B"}) {
    auto& rec = two_wins[id];
    rec.closed = true;
    rec.updated_at_ms = (id == "B") ? 2 : 1;
    rec.slots["https://shared.test/"] = {{"work", id}};
    rec.slots["https://anchor-" + id + ".test/"] = {{"work", id}};
  }
  {
    TabSlotHydrator hA;
    auto cA = hA.Load("new-A", {"https://anchor-A.test/", "https://shared.test/"},
                      {"new-A", "new-B"}, two_wins, {});
    Expect(cA.has_value() && *cA == "A", "window A claims only record A");
    auto anchorA = hA.ConsumeNextForUrl("https://anchor-A.test/");
    auto sharedA = hA.ConsumeNextForUrl("https://shared.test/");
    Expect(anchorA.has_value() && anchorA->folder_id == "A" &&
               sharedA.has_value() && sharedA->folder_id == "A",
           "window A restores anchor=A and shared=A (not B)");
  }
  {
    TabSlotHydrator hB;
    auto cB = hB.Load("new-B", {"https://anchor-B.test/", "https://shared.test/"},
                      {"new-A", "new-B"}, two_wins, {});
    Expect(cB.has_value() && *cB == "B", "window B claims only record B");
    auto anchorB = hB.ConsumeNextForUrl("https://anchor-B.test/");
    auto sharedB = hB.ConsumeNextForUrl("https://shared.test/");
    Expect(anchorB.has_value() && anchorB->folder_id == "B" &&
               sharedB.has_value() && sharedB->folder_id == "B",
           "window B restores anchor=B and shared=B");
  }

  // 3. Fresh window NEVER steals slots from a currently live neighbor window.
  two_wins.erase("A");
  two_wins.at("B").closed = false;
  {
    TabSlotHydrator hFresh;
    auto cF = hFresh.Load("fresh", {"https://shared.test/"}, {"fresh", "B"},
                          two_wins, {});
    Expect(!cF.has_value() &&
               !hFresh.ConsumeNextForUrl("https://shared.test/").has_value(),
           "fresh window never steals live neighbor B slots");
  }

  // 4. Two windows of the same Profile persist disjoint keys without clobbering.
  auto slots_a = TabSlotHydrator::BuildWindowSlots({
      LiveTabSlotInput{1, "https://a1.example/", "work", "F1"},
      LiveTabSlotInput{2, "https://a2.example/", "work", ""},
      LiveTabSlotInput{3, "chrome://newtab/", "work", ""},
  });
  auto slots_b = TabSlotHydrator::BuildWindowSlots({
      LiveTabSlotInput{10, "https://b1.example/", "home", "F2"},
  });
  std::map<std::string, WindowTabSlotsRecord> multi_win;
  multi_win["win-A"] = WindowTabSlotsRecord{10, false, slots_a};
  multi_win["win-B"] = WindowTabSlotsRecord{20, false, slots_b};
  Expect(multi_win.size() == 2 && multi_win["win-A"].slots.size() == 2 &&
             multi_win["win-B"].slots.size() == 1,
         "window B save preserves window A slots");

  // 5. Navigate placed tab from URL X to URL Y updates window slots on disk so
  //    switching Profile away & back restores it at URL Y.
  auto after_nav = TabSlotHydrator::BuildWindowSlots({
      LiveTabSlotInput{1, "https://y.example/", "work", "F1"},
  });
  multi_win["win-A"] = WindowTabSlotsRecord{30, false, after_nav};
  TabSlotHydrator rehydrate;
  rehydrate.Load("win-A", {"https://y.example/"}, {"win-A"}, multi_win, {});
  auto sy = rehydrate.ConsumeNextForUrl("https://y.example/");
  Expect(sy.has_value() && sy->space_id == "work" && sy->folder_id == "F1",
         "navigated URL Y preserves folder F1 across Profile roundtrip");
  auto sx = rehydrate.ConsumeNextForUrl("https://a1.example/");
  Expect(!sx.has_value(), "old URL X no longer stale in win-A");

  // 6. Prune oldest closed windows beyond max_windows, NEVER pruning live (!closed) windows!
  std::map<std::string, WindowTabSlotsRecord> many;
  for (int i = 0; i < 14; ++i) {
    many["w-" + std::to_string(i)] =
        WindowTabSlotsRecord{i * 10, i < 5, {}};
  }
  auto prune = TabSlotHydrator::SelectPrunableWindowIds(many, "w-0", 12);
  Expect(prune.size() == 2 && prune[0] == "w-1" && prune[1] == "w-2",
         "prunes oldest closed windows while preserving keep_window_id");

  std::map<std::string, WindowTabSlotsRecord> thirteen_live;
  for (int i = 0; i < 13; ++i) {
    thirteen_live[std::to_string(i)] = WindowTabSlotsRecord{i, false, {}};
  }
  auto prune_live =
      TabSlotHydrator::SelectPrunableWindowIds(thirteen_live, "12", 12);
  Expect(prune_live.empty(), "13 live (!closed) windows prune 0 entries");

  // 7. Astra R6 probes:
  //    (a) Partial tie on shared URL defers claim until anchor URL arrives!
  //    (b) Synchronous in-process claimed set prevents two windows claiming same record!
  std::map<std::string, WindowTabSlotsRecord> r6_wins;
  for (const std::string& id : std::vector<std::string>{"old-A", "old-B"}) {
    auto& rec = r6_wins[id];
    rec.closed = true;
    rec.updated_at_ms = (id == "old-B") ? 2 : 1;
    rec.slots["https://shared.test/"] = {{"work", id}};
    rec.slots["https://anchor-" + id + ".test/"] = {{"work", id}};
  }
  {
    std::set<std::string> unavailable{"new-A", "new-B"};
    TabSlotHydrator hA;
    // Step 1: only shared URL has arrived in new-A -> tie between old-A & old-B
    // (both have 2 slots, only 1 URL so far) -> MUST defer claim instead of guessing old-B!
    auto deferA = hA.Load("new-A", {"https://shared.test/"}, unavailable, r6_wins, {});
    Expect(!deferA.has_value() && !hA.loaded(),
           "partial shared-URL tie defers claim until distinguishing tab arrives");
    // Step 2: anchor-old-A arrives -> unique winner old-A!
    auto winA = hA.Load("new-A", {"https://shared.test/", "https://anchor-old-A.test/"},
                        unavailable, r6_wins, {});
    Expect(winA.has_value() && *winA == "old-A",
           "once anchor arrives, window A claims old-A (not old-B)");
    if (winA) {
      unavailable.insert(*winA);
    }
    auto shA = hA.ConsumeNextForUrl("https://shared.test/");
    auto anA = hA.ConsumeNextForUrl("https://anchor-old-A.test/");
    Expect(shA.has_value() && shA->folder_id == "old-A" &&
               anA.has_value() && anA->folder_id == "old-A",
           "window A restores both shared and anchor to old-A");

    // Step 3: Window B reads same snapshot synchronously before async delete ->
    // `old-A` is already in `unavailable`, so B cleanly claims `old-B` (never double-claims)!
    TabSlotHydrator hB;
    auto winB = hB.Load("new-B", {"https://shared.test/"}, unavailable, r6_wins, {});
    Expect(winB.has_value() && *winB == "old-B",
           "second window cannot double-claim old-A, claims old-B");
  }

  if (g_failures != 0) {
    std::cerr << g_failures << " tab_slots test(s) failed.\n";
    return EXIT_FAILURE;
  }
  std::cout << "TAB_SLOTS_TEST_OK (" << g_assertions << " assertions passed)\n";
  return EXIT_SUCCESS;
}
