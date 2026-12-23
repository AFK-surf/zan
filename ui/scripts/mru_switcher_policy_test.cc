#include <cassert>
#include <cstdint>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_mru_switcher_policy.h"

namespace {

using zan::ClassifyWinMruKeyMessage;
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
using zan::ShouldConsumeWinMruKeyAction;
using zan::SpaceTabEntry;
using zan::WinMruKeyAction;
using zan::WinMruKeyMessage;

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

void TestWinMruKeyClassificationMatrix() {
  constexpr uint32_t kWmKeyDown = 0x0100;
  constexpr uint32_t kWmKeyUp = 0x0101;
  constexpr uint32_t kWmSysKeyDown = 0x0104;
  constexpr uint32_t kWmSysKeyUp = 0x0105;
  constexpr uint32_t kWmChar = 0x0102;
  constexpr uint32_t kVkTab = 0x09;
  constexpr uint32_t kVkReturn = 0x0D;
  constexpr uint32_t kVkControl = 0x11;
  constexpr uint32_t kVkEscape = 0x1B;
  constexpr uint32_t kVkLControl = 0xA2;
  constexpr uint32_t kVkRControl = 0xA3;
  constexpr int64_t kFreshPressLParam = 0x000F0001;  // bit 30 == 0
  constexpr int64_t kRepeatLParam =
      static_cast<int64_t>(uint64_t{1} << 30) | 0x000F0001;

  auto make_msg = [](uint32_t message, uint32_t vk, int64_t lparam,
                     bool ctrl_down, bool shift_down,
                     bool hwnd_in_session) -> WinMruKeyMessage {
    WinMruKeyMessage m;
    m.message = message;
    m.vk = vk;
    m.lparam = lparam;
    m.ctrl_down = ctrl_down;
    m.shift_down = shift_down;
    m.hwnd_in_session = hwnd_in_session;
    return m;
  };

  // 5 consecutive fresh Ctrl+Tab presses -> all kStepForward + consumed.
  for (int i = 0; i < 5; ++i) {
    const WinMruKeyAction act = ClassifyWinMruKeyMessage(
        make_msg(kWmKeyDown, kVkTab, kFreshPressLParam, true, false, true));
    assert(act == WinMruKeyAction::kStepForward);
    assert(ShouldConsumeWinMruKeyAction(act));
  }

  // Consecutive fresh Ctrl+Shift+Tab presses -> all kStepBackward + consumed.
  for (int i = 0; i < 3; ++i) {
    const WinMruKeyAction act = ClassifyWinMruKeyMessage(
        make_msg(kWmKeyDown, kVkTab, kFreshPressLParam, true, true, true));
    assert(act == WinMruKeyAction::kStepBackward);
    assert(ShouldConsumeWinMruKeyAction(act));
  }

  // WM_SYSKEYDOWN behaves identically for Tab and Escape.
  assert(ClassifyWinMruKeyMessage(make_msg(
             kWmSysKeyDown, kVkTab, kFreshPressLParam, true, false, true)) ==
         WinMruKeyAction::kStepForward);
  assert(ClassifyWinMruKeyMessage(make_msg(
             kWmSysKeyDown, kVkTab, kFreshPressLParam, true, true, true)) ==
         WinMruKeyAction::kStepBackward);
  assert(ClassifyWinMruKeyMessage(make_msg(
             kWmSysKeyDown, kVkEscape, kFreshPressLParam, true, false, true)) ==
         WinMruKeyAction::kCancel);

  // Hardware auto-repeat (bit 30 == 1) on Tab -> kConsumeNoop + consumed.
  const WinMruKeyAction rep_fwd = ClassifyWinMruKeyMessage(
      make_msg(kWmKeyDown, kVkTab, kRepeatLParam, true, false, true));
  assert(rep_fwd == WinMruKeyAction::kConsumeNoop);
  assert(ShouldConsumeWinMruKeyAction(rep_fwd));

  const WinMruKeyAction rep_bwd = ClassifyWinMruKeyMessage(
      make_msg(kWmKeyDown, kVkTab, kRepeatLParam, true, true, true));
  assert(rep_bwd == WinMruKeyAction::kConsumeNoop);
  assert(ShouldConsumeWinMruKeyAction(rep_bwd));

  // Escape cancels and consumes.
  const WinMruKeyAction esc = ClassifyWinMruKeyMessage(
      make_msg(kWmKeyDown, kVkEscape, kFreshPressLParam, true, false, true));
  assert(esc == WinMruKeyAction::kCancel);
  assert(ShouldConsumeWinMruKeyAction(esc));

  // Ctrl keyup commits when !ctrl_down and does NOT consume; ignored if another
  // Ctrl key is still held (ctrl_down == true).
  for (uint32_t vk : {kVkControl, kVkLControl, kVkRControl}) {
    for (uint32_t msg_id : {kWmKeyUp, kWmSysKeyUp}) {
      const WinMruKeyAction rel = ClassifyWinMruKeyMessage(
          make_msg(msg_id, vk, kFreshPressLParam, false, false, true));
      assert(rel == WinMruKeyAction::kCommitModifierReleased);
      assert(!ShouldConsumeWinMruKeyAction(rel));

      const WinMruKeyAction still_held = ClassifyWinMruKeyMessage(
          make_msg(msg_id, vk, kFreshPressLParam, true, false, true));
      assert(still_held == WinMruKeyAction::kIgnore);
      assert(!ShouldConsumeWinMruKeyAction(still_held));
    }
  }

  // Tab pressed after Ctrl already released -> commit modifier released, not
  // consumed.
  const WinMruKeyAction tab_no_ctrl = ClassifyWinMruKeyMessage(
      make_msg(kWmKeyDown, kVkTab, kFreshPressLParam, false, false, true));
  assert(tab_no_ctrl == WinMruKeyAction::kCommitModifierReleased);
  assert(!ShouldConsumeWinMruKeyAction(tab_no_ctrl));

  // Non-session HWND: every key event is ignored and not consumed.
  assert(ClassifyWinMruKeyMessage(make_msg(
             kWmKeyDown, kVkTab, kFreshPressLParam, true, false, false)) ==
         WinMruKeyAction::kIgnore);
  assert(ClassifyWinMruKeyMessage(make_msg(
             kWmKeyDown, kVkTab, kFreshPressLParam, true, true, false)) ==
         WinMruKeyAction::kIgnore);
  assert(ClassifyWinMruKeyMessage(make_msg(
             kWmKeyDown, kVkEscape, kFreshPressLParam, true, false, false)) ==
         WinMruKeyAction::kIgnore);
  assert(ClassifyWinMruKeyMessage(make_msg(
             kWmKeyUp, kVkControl, kFreshPressLParam, false, false, false)) ==
         WinMruKeyAction::kIgnore);

  // Unrelated keys / messages are ignored.
  assert(ClassifyWinMruKeyMessage(make_msg(
             kWmKeyDown, kVkReturn, kFreshPressLParam, true, false, true)) ==
         WinMruKeyAction::kIgnore);
  assert(ClassifyWinMruKeyMessage(make_msg(
             kWmChar, kVkTab, kFreshPressLParam, true, false, true)) ==
         WinMruKeyAction::kIgnore);
}

void TestWinMruKeyClassificationEndToEndSession() {
  constexpr uint32_t kWmKeyDown = 0x0100;
  constexpr uint32_t kWmKeyUp = 0x0101;
  constexpr uint32_t kVkTab = 0x09;
  constexpr uint32_t kVkControl = 0x11;
  constexpr uint32_t kVkEscape = 0x1B;
  constexpr int64_t kFresh = 0x000F0001;
  constexpr int64_t kRepeat =
      static_cast<int64_t>(uint64_t{1} << 30) | 0x000F0001;

  MruSwitcherSession session;
  const std::vector<int> tabs = {10, 20, 30, 40, 50};
  int64_t now_ms = 1000;

  auto dispatch = [&](uint32_t message, uint32_t vk, int64_t lparam,
                      bool ctrl_down, bool shift_down,
                      bool in_session) -> MruSessionAction {
    WinMruKeyMessage m;
    m.message = message;
    m.vk = vk;
    m.lparam = lparam;
    m.ctrl_down = ctrl_down;
    m.shift_down = shift_down;
    m.hwnd_in_session = in_session;
    const WinMruKeyAction act = ClassifyWinMruKeyMessage(m);
    now_ms += 40;
    switch (act) {
      case WinMruKeyAction::kStepForward:
        return session.OnStep(MruStepDirection::kForward, tabs, now_ms);
      case WinMruKeyAction::kStepBackward:
        return session.OnStep(MruStepDirection::kBackward, tabs, now_ms);
      case WinMruKeyAction::kCancel:
        return session.OnCancel();
      case WinMruKeyAction::kCommitModifierReleased:
        return session.OnModifierReleased();
      case WinMruKeyAction::kIgnore:
      case WinMruKeyAction::kConsumeNoop:
        return {};
    }
    return {};
  };

  // Initial Ctrl+Tab arms session at index 1 (tab 20).
  const MruSessionAction s0 = session.OnStep(MruStepDirection::kForward, tabs, now_ms);
  assert(s0.install_monitor && session.selected_index() == 1);

  // 4 more fresh Ctrl+Tab presses: 1 -> 2 -> 3 -> 4 -> 0 (wrap).
  const int expected_fwd[] = {2, 3, 4, 0};
  for (int idx : expected_fwd) {
    const MruSessionAction a =
        dispatch(kWmKeyDown, kVkTab, kFresh, true, false, true);
    assert(a.show_or_update_hud);
    assert(session.state() == MruSwitcherState::kVisible);
    assert(session.selected_index() == idx);
  }

  // Hardware repeat while holding Tab: consumed as noop, selection stays at 0.
  const MruSessionAction rep =
      dispatch(kWmKeyDown, kVkTab, kRepeat, true, false, true);
  assert(rep == MruSessionAction{});
  assert(session.selected_index() == 0);

  // 2 fresh Ctrl+Shift+Tab presses: 0 -> 4 -> 3.
  assert(dispatch(kWmKeyDown, kVkTab, kFresh, true, true, true).show_or_update_hud);
  assert(session.selected_index() == 4);
  assert(dispatch(kWmKeyDown, kVkTab, kFresh, true, true, true).show_or_update_hud);
  assert(session.selected_index() == 3);

  // Alternating forward then backward: 3 -> 4 -> 3.
  assert(dispatch(kWmKeyDown, kVkTab, kFresh, true, false, true).show_or_update_hud);
  assert(session.selected_index() == 4);
  assert(dispatch(kWmKeyDown, kVkTab, kFresh, true, true, true).show_or_update_hud);
  assert(session.selected_index() == 3);

  // Event targeting another window is ignored without disturbing session.
  assert(dispatch(kWmKeyDown, kVkTab, kFresh, true, false, false) ==
         MruSessionAction{});
  assert(session.selected_index() == 3);

  // Release Ctrl commits tab 40 (index 3) and hides HUD.
  const MruSessionAction commit =
      dispatch(kWmKeyUp, kVkControl, kFresh, false, false, true);
  assert(session.state() == MruSwitcherState::kIdle);
  assert(commit.hide_hud && commit.remove_monitor && commit.commit_tab_id == 40);

  // Second session cancelled via Escape.
  session.OnStep(MruStepDirection::kForward, tabs, now_ms);
  assert(dispatch(kWmKeyDown, kVkTab, kFresh, true, false, true).show_or_update_hud);
  const MruSessionAction cancel =
      dispatch(kWmKeyDown, kVkEscape, kFresh, true, false, true);
  assert(session.state() == MruSwitcherState::kIdle);
  assert(cancel.hide_hud && cancel.remove_monitor && cancel.commit_tab_id == -1);
}

}  // namespace

int main() {
  TestMruHistoryOrderingAndSpaceFilter();
  TestQuickTapInstantFlipNoHud();
  TestSecondTabEarlyRevealAndWraparound();
  TestHoldRevealCancelAndUiInteractions();
  TestLiveTabRemovalMidSession();
  TestThumbnailCacheLruAndSizing();
  TestWinMruKeyClassificationMatrix();
  TestWinMruKeyClassificationEndToEndSession();
  std::cout << "mru_switcher_policy_test OK\n";
  return 0;
}
