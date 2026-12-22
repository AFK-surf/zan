#include <cassert>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_mru_switcher_policy.h"

namespace {

using zan::MruSessionAction;
using zan::MruStepDirection;
using zan::MruSwitcherSession;
using zan::MruSwitcherState;
using zan::MruTabHistory;
using zan::MruThumbnailCache;
using zan::MruThumbnailEntry;
using zan::MruThumbnailPlan;
using zan::PlanMruThumbnailCrop;
using zan::PlanMruThumbnailSize;
using zan::ShouldCaptureMruThumbnailUrl;
using zan::SpaceTabEntry;

SpaceTabEntry MakeTab(int index,
                      int tab_id,
                      std::string_view space_id,
                      bool is_placeholder = false,
                      bool is_essential = false) {
  SpaceTabEntry e;
  e.index = index;
  e.tab_id = tab_id;
  e.space_id = space_id;
  e.is_placeholder = is_placeholder;
  e.is_essential = is_essential;
  e.is_discarded = false;
  e.is_pinned = false;
  e.in_valid_space = true;
  return e;
}

void TestMruHistoryOrderingAndSpaceFilter() {
  MruTabHistory history;
  history.RecordActivated(10);
  history.RecordActivated(20);
  history.RecordActivated(30);
  history.RecordActivated(20);  // dedup + promote to front
  assert((history.raw_order() == std::vector<int>{20, 30, 10}));

  const std::vector<SpaceTabEntry> strip = {
      MakeTab(0, 10, "work"),
      MakeTab(1, 20, "work"),
      MakeTab(2, 30, "personal"),            // hidden: other Space
      MakeTab(3, 40, "work"),                // unvisited in work
      MakeTab(4, 50, "personal", false, true),  // shared Essential
      MakeTab(5, 60, "work", true, false),   // placeholder: excluded
      MakeTab(6, 70, "work"),
      MakeTab(7, 80, "work"),
  };

  // Current active is 40; MRU has 20, 30 (filtered out), 10; remaining strip
  // has 50, 70, 80. Cap at 5 items.
  const std::vector<int> visible = history.QueryVisible(strip, "work", 40);
  assert((visible == std::vector<int>{40, 20, 10, 50, 70}));

  // Tab replacement preserves position and deduplicates.
  history.OnTabReplaced(10, 11);
  assert((history.raw_order() == std::vector<int>{20, 30, 11}));
  history.OnTabReplaced(30, 20);
  assert((history.raw_order() == std::vector<int>{20, 11}));

  // Tab removal drops entry.
  history.OnTabRemoved(20);
  assert((history.raw_order() == std::vector<int>{11}));
}

void TestQuickTapInstantFlipNoHud() {
  MruSwitcherSession session;
  assert(session.state() == MruSwitcherState::kIdle);

  // Fewer than 2 tabs is a no-op.
  const MruSessionAction noop =
      session.OnStep(MruStepDirection::kForward, {10}, 1000);
  assert(noop == MruSessionAction{});
  assert(session.state() == MruSwitcherState::kIdle);

  // First Ctrl+Tab arms session with slot 1 preselected, no HUD shown yet.
  const MruSessionAction step1 =
      session.OnStep(MruStepDirection::kForward, {10, 20, 30}, 1000);
  assert(session.state() == MruSwitcherState::kArmed);
  assert(session.selected_index() == 1);
  assert(session.selected_tab_id() == 20);
  assert(step1.state_changed);
  assert(step1.start_reveal_timer);
  assert(step1.install_monitor);
  assert(!step1.show_or_update_hud);

  // Quick release of Ctrl within 120ms commits slot 1 with zero HUD flash.
  const MruSessionAction rel = session.OnModifierReleased();
  assert(session.state() == MruSwitcherState::kIdle);
  assert(rel.state_changed);
  assert(rel.stop_reveal_timer);
  assert(rel.remove_monitor);
  assert(!rel.hide_hud);
  assert(rel.commit_tab_id == 20);
}

void TestSecondTabEarlyRevealAndWraparound() {
  MruSwitcherSession session;
  // First Ctrl+Shift+Tab selects N-1 (index 2 -> tab 30).
  const MruSessionAction step1 =
      session.OnStep(MruStepDirection::kBackward, {10, 20, 30}, 2000);
  assert(session.state() == MruSwitcherState::kArmed);
  assert(session.selected_index() == 2);
  assert(step1.start_reveal_timer);

  // Second Tab within 120ms immediately reveals HUD and wraps 2 -> 0.
  const MruSessionAction step2 =
      session.OnStep(MruStepDirection::kForward, {}, 2040);
  assert(session.state() == MruSwitcherState::kVisible);
  assert(session.selected_index() == 0);
  assert(step2.state_changed);
  assert(step2.stop_reveal_timer);
  assert(step2.show_or_update_hud);

  // Another Shift+Tab wraps 0 -> 2.
  const MruSessionAction step3 =
      session.OnStep(MruStepDirection::kBackward, {}, 2080);
  assert(session.state() == MruSwitcherState::kVisible);
  assert(session.selected_index() == 2);
  assert(!step3.state_changed);
  assert(step3.show_or_update_hud);

  // Release Ctrl commits tab 30 and hides HUD.
  const MruSessionAction rel = session.OnModifierReleased();
  assert(session.state() == MruSwitcherState::kIdle);
  assert(rel.hide_hud);
  assert(rel.remove_monitor);
  assert(rel.commit_tab_id == 30);
}

void TestHoldRevealCancelAndUiInteractions() {
  MruSwitcherSession session;
  session.OnStep(MruStepDirection::kForward, {10, 20, 30, 40}, 5000);
  assert(session.state() == MruSwitcherState::kArmed);

  // Timer before 120ms does not reveal.
  assert(session.OnRevealTimer(5119) == MruSessionAction{});
  assert(session.state() == MruSwitcherState::kArmed);

  // Timer at 120ms reveals HUD.
  const MruSessionAction rev = session.OnRevealTimer(5120);
  assert(session.state() == MruSwitcherState::kVisible);
  assert(rev.state_changed);
  assert(rev.show_or_update_hud);

  // UI select clamps out-of-range index and updates HUD.
  const MruSessionAction sel = session.OnSelectIndex(99);
  assert(session.selected_index() == 3);
  assert(sel.show_or_update_hud);

  // Esc / blur cancels without switching.
  const MruSessionAction cancel = session.OnCancel();
  assert(session.state() == MruSwitcherState::kIdle);
  assert(cancel.hide_hud);
  assert(cancel.remove_monitor);
  assert(cancel.commit_tab_id == -1);

  // Reopen and click a specific card via OnCommitTabId.
  session.OnStep(MruStepDirection::kForward, {10, 20, 30}, 6000);
  session.OnRevealTimer(6120);
  const MruSessionAction click = session.OnCommitTabId(30);
  assert(session.state() == MruSwitcherState::kIdle);
  assert(click.hide_hud);
  assert(click.remove_monitor);
  assert(click.commit_tab_id == 30);
}

void TestLiveTabRemovalMidSession() {
  MruSwitcherSession session;
  session.OnStep(MruStepDirection::kForward, {10, 20, 30}, 1000);
  session.OnRevealTimer(1120);
  assert(session.selected_index() == 1);  // tab 20

  // Close non-selected tab 10: selection follows tab 20 -> index 0.
  const MruSessionAction u1 = session.OnTabsChanged({20, 30});
  assert(u1.show_or_update_hud);
  assert((session.items() == std::vector<int>{20, 30}));
  assert(session.selected_index() == 0);
  assert(session.selected_tab_id() == 20);

  // Close selected tab 20: selection clamps to remaining tab 30 (index 0).
  const MruSessionAction u2 = session.OnTabsChanged({30});
  assert(u2.show_or_update_hud);
  assert((session.items() == std::vector<int>{30}));
  assert(session.selected_index() == 0);
  assert(session.selected_tab_id() == 30);

  // Close last remaining tab: session cancels cleanly.
  const MruSessionAction u3 = session.OnTabsChanged({});
  assert(session.state() == MruSwitcherState::kIdle);
  assert(u3.hide_hud);
  assert(u3.remove_monitor);
  assert(u3.commit_tab_id == -1);
}

void TestThumbnailCacheLruAndSizing() {
  MruThumbnailCache cache;
  for (int i = 1; i <= 8; ++i) {
    cache.Put(i, "https://example.com/" + std::to_string(i),
              "data:image/jpeg;base64,AA==", 314, 210);
  }
  assert(cache.size() == 8);

  // Touch tab 1 so tab 2 becomes LRU.
  const MruThumbnailEntry* hit1 = cache.Get(1, "https://example.com/1");
  assert(hit1 != nullptr && hit1->width == 314 && hit1->height == 210);

  // Inserting tab 9 evicts tab 2 (LRU), keeping tab 1.
  cache.Put(9, "https://example.com/9", "data:image/jpeg;base64,BB==", 314, 210);
  assert(cache.size() == 8);
  assert(cache.Peek(2, "https://example.com/2") == nullptr);
  assert(cache.Peek(1, "https://example.com/1") != nullptr);

  // URL change invalidates cached thumbnail.
  assert(cache.Get(1, "https://example.com/other") == nullptr);
  assert(cache.size() == 7);

  // Tab replacement rekeys entry.
  cache.OnTabReplaced(3, 33);
  assert(cache.Peek(3, "https://example.com/3") == nullptr);
  assert(cache.Peek(33, "https://example.com/3") != nullptr);

  // Tab removal drops entry.
  cache.InvalidateTab(33);
  assert(cache.Peek(33, "https://example.com/3") == nullptr);

  // Invalid dimensions rejected.
  cache.Put(99, "https://example.com/99", "data:image/jpeg;base64,CC==", 500,
            300);
  assert(cache.Peek(99, "https://example.com/99") == nullptr);

  // 3:2 (314x210) crop & sizing plans.
  const MruThumbnailPlan wide = PlanMruThumbnailCrop(1920, 1080);
  assert(wide.crop_w == 1615 && wide.crop_h == 1080);
  assert(wide.crop_x == 152 && wide.crop_y == 0);
  assert(wide.out_w == 314 && wide.out_h == 210);

  const MruThumbnailPlan tall = PlanMruThumbnailCrop(600, 1200);
  assert(tall.crop_w == 600 && tall.crop_h == 401);
  assert(tall.crop_x == 0 && tall.crop_y == 399);
  assert(tall.out_w == 314 && tall.out_h == 210);

  const auto exact = PlanMruThumbnailSize(314, 210);
  assert(exact.first == 314 && exact.second == 210);

  const auto unknown = PlanMruThumbnailSize(0, 0);
  assert(unknown.first == 314 && unknown.second == 210);

  assert(ShouldCaptureMruThumbnailUrl("https://example.com/design"));
  assert(!ShouldCaptureMruThumbnailUrl(""));
  assert(!ShouldCaptureMruThumbnailUrl("about:blank"));
  assert(!ShouldCaptureMruThumbnailUrl("chrome://settings"));
  assert(!ShouldCaptureMruThumbnailUrl("chrome-extension://abc/popup.html"));
}

}  // namespace

int main() {
  TestMruHistoryOrderingAndSpaceFilter();
  TestQuickTapInstantFlipNoHud();
  TestSecondTabEarlyRevealAndWraparound();
  TestHoldRevealCancelAndUiInteractions();
  TestLiveTabRemovalMidSession();
  TestThumbnailCacheLruAndSizing();
  std::cout << "mru_switcher_policy_test OK\n";
  return 0;
}
