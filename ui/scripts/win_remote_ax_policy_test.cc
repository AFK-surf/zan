// Standard C++20 policy tests for Windows remote AX sync gating and keyed
// incremental virtual-child diffing (`zan_remote_ax_tree.h`).

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "chrome/browser/ui/zan/zan_remote_ax_tree.h"

namespace {

struct FakeNode {
  int32_t id = 0;
  int generation = 0;
};

struct ApplyStats {
  int removals = 0;
  int moves = 0;
  int inserts = 0;
  std::vector<FakeNode> children;
};

ApplyStats ApplyDiffPlan(const std::vector<FakeNode>& initial,
                         const std::vector<bool>& shape_matches,
                         const std::vector<int32_t>& desired,
                         int next_generation) {
  assert(initial.size() == shape_matches.size());
  std::vector<zan::RemoteAxExistingChild> current_desc;
  current_desc.reserve(initial.size());
  for (size_t i = 0; i < initial.size(); ++i) {
    current_desc.push_back({initial[i].id, shape_matches[i]});
  }

  const auto plan = zan::PlanRemoteAxChildDiff(current_desc, desired);

  ApplyStats stats;
  stats.children = initial;

  // Verify removals are strictly descending and in range.
  for (size_t i = 0; i < plan.remove_indices.size(); ++i) {
    assert(plan.remove_indices[i] < stats.children.size());
    if (i > 0) assert(plan.remove_indices[i] < plan.remove_indices[i - 1]);
    stats.children.erase(
        stats.children.begin() +
        static_cast<std::ptrdiff_t>(plan.remove_indices[i]));
    ++stats.removals;
  }

  for (const auto& mv : plan.moves) {
    size_t cur = 0;
    while (cur < stats.children.size() && stats.children[cur].id != mv.id) {
      ++cur;
    }
    assert(cur < stats.children.size());
    assert(mv.to_index < stats.children.size());
    FakeNode moved = stats.children[cur];
    stats.children.erase(stats.children.begin() +
                         static_cast<std::ptrdiff_t>(cur));
    stats.children.insert(stats.children.begin() +
                              static_cast<std::ptrdiff_t>(mv.to_index),
                          moved);
    ++stats.moves;
  }

  for (const auto& ins : plan.inserts) {
    assert(ins.at_index <= stats.children.size());
    stats.children.insert(stats.children.begin() +
                              static_cast<std::ptrdiff_t>(ins.at_index),
                          FakeNode{ins.id, next_generation});
    ++stats.inserts;
  }

  assert(stats.children.size() == desired.size());
  for (size_t i = 0; i < desired.size(); ++i) {
    assert(stats.children[i].id == desired[i]);
  }
  return stats;
}

void TestCanSyncRemoteAxTreeNow() {
  // Unbound / missing surface must defer.
  assert(!zan::CanSyncRemoteAxTreeNow(/*has_surface=*/false,
                                      /*needs_bind=*/false,
                                      /*parked=*/false));
  assert(!zan::CanSyncRemoteAxTreeNow(/*has_surface=*/false,
                                      /*needs_bind=*/true,
                                      /*parked=*/false));
  // NeedsBind() true must defer even if surface exists and is unparked.
  assert(!zan::CanSyncRemoteAxTreeNow(/*has_surface=*/true,
                                      /*needs_bind=*/true,
                                      /*parked=*/false));
  // Parked surface must defer even if not NeedsBind().
  assert(!zan::CanSyncRemoteAxTreeNow(/*has_surface=*/true,
                                      /*needs_bind=*/false,
                                      /*parked=*/true));
  assert(!zan::CanSyncRemoteAxTreeNow(/*has_surface=*/true,
                                      /*needs_bind=*/true,
                                      /*parked=*/true));
  // Only bound, unparked surfaces sync immediately.
  assert(zan::CanSyncRemoteAxTreeNow(/*has_surface=*/true,
                                     /*needs_bind=*/false,
                                     /*parked=*/false));
}

void TestHoverInsertPreservesAllSiblings() {
  // Simulates hovering a tab row: a close button (id=99) appears between
  // surviving tab rows 10, 20, 30. Zero siblings may be removed or moved.
  const std::vector<FakeNode> initial = {{10, 1}, {20, 1}, {30, 1}};
  const auto stats = ApplyDiffPlan(initial, {true, true, true},
                                   {10, 20, 99, 30}, /*next_generation=*/2);
  assert(stats.removals == 0);
  assert(stats.moves == 0);
  assert(stats.inserts == 1);
  assert(stats.children[0].generation == 1);
  assert(stats.children[1].generation == 1);
  assert(stats.children[2].id == 99 && stats.children[2].generation == 2);
  assert(stats.children[3].generation == 1);
}

void TestHoverRemovePreservesAllSiblings() {
  const std::vector<FakeNode> initial = {{10, 1}, {20, 1}, {99, 2}, {30, 1}};
  const auto stats = ApplyDiffPlan(initial, {true, true, true, true},
                                   {10, 20, 30}, /*next_generation=*/3);
  assert(stats.removals == 1);
  assert(stats.moves == 0);
  assert(stats.inserts == 0);
  assert(stats.children[0].generation == 1);
  assert(stats.children[1].generation == 1);
  assert(stats.children[2].generation == 1);
}

void TestSingleShapeChangeOnlyReplacesThatNode() {
  // Node 20 changes shape (e.g., selectable flag toggled). Siblings 10 and 30
  // must keep their generation=1 provider handles untouched.
  const std::vector<FakeNode> initial = {{10, 1}, {20, 1}, {30, 1}};
  const auto stats = ApplyDiffPlan(initial, {true, false, true},
                                   {10, 20, 30}, /*next_generation=*/2);
  assert(stats.removals == 1);
  assert(stats.moves == 0);
  assert(stats.inserts == 1);
  assert(stats.children[0].generation == 1);
  assert(stats.children[1].generation == 2);
  assert(stats.children[2].generation == 1);
}

void TestReorderUsesMinimalMoves() {
  // Dragging tab 40 to front: [10, 20, 30, 40] -> [40, 10, 20, 30].
  // LIS is [10, 20, 30], so only 40 moves.
  const std::vector<FakeNode> initial = {{10, 1}, {20, 1}, {30, 1}, {40, 1}};
  const auto stats = ApplyDiffPlan(initial, {true, true, true, true},
                                   {40, 10, 20, 30}, /*next_generation=*/2);
  assert(stats.removals == 0);
  assert(stats.moves == 1);
  assert(stats.inserts == 0);
  for (const auto& n : stats.children) assert(n.generation == 1);

  // Dragging tab 10 to end: [10, 20, 30, 40] -> [20, 30, 40, 10].
  // LIS is [20, 30, 40], so only 10 moves.
  const auto stats2 = ApplyDiffPlan(initial, {true, true, true, true},
                                    {20, 30, 40, 10}, /*next_generation=*/2);
  assert(stats2.removals == 0);
  assert(stats2.moves == 1);
  assert(stats2.inserts == 0);

  // Full reversal: [10, 20, 30, 40] -> [40, 30, 20, 10].
  const auto stats3 = ApplyDiffPlan(initial, {true, true, true, true},
                                    {40, 30, 20, 10}, /*next_generation=*/2);
  assert(stats3.removals == 0);
  assert(stats3.moves == 3);
  assert(stats3.inserts == 0);
}

void TestEmptyAndMixedEdits() {
  // Empty -> non-empty.
  const auto s1 = ApplyDiffPlan({}, {}, {1, 2, 3}, 1);
  assert(s1.removals == 0 && s1.moves == 0 && s1.inserts == 3);

  // Non-empty -> empty.
  const auto s2 = ApplyDiffPlan({{1, 1}, {2, 1}}, {true, true}, {}, 2);
  assert(s2.removals == 2 && s2.moves == 0 && s2.inserts == 0);

  // Duplicate existing IDs: keep first, remove duplicate.
  const auto s3 = ApplyDiffPlan({{10, 1}, {10, 2}, {20, 1}},
                                {true, true, true}, {10, 20}, 3);
  assert(s3.removals == 1 && s3.moves == 0 && s3.inserts == 0);
  assert(s3.children[0].generation == 1 && s3.children[1].generation == 1);

  // Combined remove + reorder + shape replace + insert.
  const auto s4 = ApplyDiffPlan(
      {{40, 1}, {10, 1}, {50, 1}, {30, 1}, {20, 1}},
      {true, true, true, false, true},
      {10, 20, 30, 60, 40}, /*next_generation=*/2);
  assert(s4.removals == 2);  // 50 gone, 30 shape mismatch
  assert(s4.moves == 1);     // 40 moved to end; 10 and 20 stay in LIS
  assert(s4.inserts == 2);   // 30 recreated, 60 new
  assert(s4.children[0].id == 10 && s4.children[0].generation == 1);
  assert(s4.children[1].id == 20 && s4.children[1].generation == 1);
  assert(s4.children[2].id == 30 && s4.children[2].generation == 2);
  assert(s4.children[3].id == 60 && s4.children[3].generation == 2);
  assert(s4.children[4].id == 40 && s4.children[4].generation == 1);
}

void TestAllPermutationsOfSizeFive() {
  // Exhaustively verify all 5! = 120 permutations of {1,2,3,4,5}.
  std::vector<int32_t> perm = {1, 2, 3, 4, 5};
  const std::vector<FakeNode> initial = {{1, 1}, {2, 1}, {3, 1}, {4, 1}, {5, 1}};
  const std::vector<bool> all_match(5, true);
  int count = 0;
  do {
    const auto stats = ApplyDiffPlan(initial, all_match, perm, 2);
    assert(stats.removals == 0);
    assert(stats.inserts == 0);
    for (const auto& n : stats.children) assert(n.generation == 1);
    ++count;
  } while (std::next_permutation(perm.begin(), perm.end()));
  assert(count == 120);
}

void TestShouldRequestHostFocusOnRemoteAxFocus() {
  using zan::RemoteAxRole;
  using zan::ShouldRequestHostFocusOnRemoteAxFocus;

  // Sidebar (`forward_shortcuts == true`): only editable TextFields request
  // host Views focus on UIA SetFocus; non-editable buttons (e.g. Zan Menu)
  // forward `"focus"` to the remote tree without stealing webpage focus.
  assert(!ShouldRequestHostFocusOnRemoteAxFocus(/*forward_shortcuts=*/true,
                                                RemoteAxRole::kButton));
  assert(!ShouldRequestHostFocusOnRemoteAxFocus(/*forward_shortcuts=*/true,
                                                RemoteAxRole::kTab));
  assert(!ShouldRequestHostFocusOnRemoteAxFocus(/*forward_shortcuts=*/true,
                                                RemoteAxRole::kMenuItem));
  assert(ShouldRequestHostFocusOnRemoteAxFocus(/*forward_shortcuts=*/true,
                                               RemoteAxRole::kTextField));

  // Overlays/dialogs (`forward_shortcuts == false`): all focusable controls
  // request host Views focus.
  assert(ShouldRequestHostFocusOnRemoteAxFocus(/*forward_shortcuts=*/false,
                                               RemoteAxRole::kButton));
  assert(ShouldRequestHostFocusOnRemoteAxFocus(/*forward_shortcuts=*/false,
                                               RemoteAxRole::kTextField));
}

void TestSidebarTabSelectedFlagPreservesVirtualNodes() {
  zan::RemoteAxTree tree;
  const std::string sep(1, '\x1f');
  auto tab_line = [&](int32_t id, const char* flags, const char* label) {
    return "N" + sep + std::to_string(id) + sep + "Tab" + sep + flags + sep +
           "8" + sep + std::to_string(id * 40) + sep + "200" + sep + "36" + sep +
           label + sep + sep + sep + sep + sep + sep + "af" + sep +
           std::to_string(id) + sep;
  };
  const std::string initial =
      "T" + sep + "1" + sep + "0\n" +
      "N" + sep + "0" + sep + "Group" + sep + sep + "0" + sep + "0" + sep +
      "240" + sep + "600" + sep + "Sidebar" + sep + sep + sep + sep + sep +
      sep + sep + "0" + sep + "10,20,30\n" +
      tab_line(10, "s", "Tab One") + "\n" +
      tab_line(20, "", "Tab Two") + "\n" +
      tab_line(30, "", "Tab Three") + "\n";
  assert(tree.ApplyWireUpdate(initial));
  assert(zan::MapRemoteAxRole(tree.Find(10)->role) == zan::RemoteAxRole::kTab);
  assert(tree.Find(10)->HasFlag('s'));
  assert(!tree.Find(20)->HasFlag('s'));
  assert(!tree.Find(30)->HasFlag('s'));

  // Switching active tab 10 -> 20 flips `'s'` in place: `Tab` is a selectable
  // role so `has_selected_attr_` stays true and virtual nodes are updated in
  // place with zero removals and zero inserts.
  const std::string switched =
      "T" + sep + "0" + sep + "0\n" +
      tab_line(10, "", "Tab One") + "\n" +
      tab_line(20, "s", "Tab Two") + "\n";
  assert(tree.ApplyWireUpdate(switched));
  assert(!tree.Find(10)->HasFlag('s'));
  assert(tree.Find(20)->HasFlag('s'));
  assert(!tree.Find(30)->HasFlag('s'));

  const std::vector<FakeNode> prev = {{10, 1}, {20, 1}, {30, 1}};
  const auto stats = ApplyDiffPlan(prev, {true, true, true}, {10, 20, 30}, 2);
  assert(stats.removals == 0 && stats.moves == 0 && stats.inserts == 0);
  assert(stats.children[0].generation == 1);
  assert(stats.children[1].generation == 1);
  assert(stats.children[2].generation == 1);
}

}  // namespace

int main() {
  TestCanSyncRemoteAxTreeNow();
  TestHoverInsertPreservesAllSiblings();
  TestHoverRemovePreservesAllSiblings();
  TestSingleShapeChangeOnlyReplacesThatNode();
  TestReorderUsesMinimalMoves();
  TestEmptyAndMixedEdits();
  TestAllPermutationsOfSizeFive();
  TestShouldRequestHostFocusOnRemoteAxFocus();
  TestSidebarTabSelectedFlagPreservesVirtualNodes();
  return 0;
}
