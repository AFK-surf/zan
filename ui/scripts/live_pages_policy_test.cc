#include <cassert>
#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_live_pages_policy.h"
#include "chrome/browser/ui/zan/zan_pinned_tab_policy.h"
#include "chrome/browser/ui/zan/zan_remote_api.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

namespace {

void TestAbiAndCapabilityGate() {
  static_assert(ZAN_REMOTE_LIVE_PAGES == (1u << 13));
  static_assert(ZAN_INVAR_CAP_LIVE_PAGES == (1u << 29));
  static_assert(ZAN_INVAR_CAP_LIVE_PAGES != ZAN_INVAR_CAP_PERMISSION_PROMPT);

  assert(!zan::ShouldGateLivePages(false, ZAN_INVAR_CAP_LIVE_PAGES));
  assert(!zan::ShouldGateLivePages(true, 0u));
  assert(!zan::ShouldGateLivePages(true, ZAN_INVAR_CAP_PERMISSION_PROMPT));
  assert(zan::ShouldGateLivePages(true, ZAN_INVAR_CAP_LIVE_PAGES));
}

void TestStrictBaseFloorAndPinSplitRatio() {
  // Net split width deducts side insets and the 10 DIP MultiContentsResizeArea.
  // Base >= 320 + companion >= 200 => minimum net width 520 DIP.
  assert(zan::ComputeLivePagesNetSplitWidthDip(528, 0) == 518);
  assert(!zan::CanPinLivePageToSplitWidth(
      zan::ComputeLivePagesNetSplitWidthDip(528, 0)));
  assert(zan::CanPinLivePageToSplitWidth(
      zan::ComputeLivePagesNetSplitWidthDip(530, 0)));
  assert(!zan::CanPinLivePageToSplitWidth(
      zan::ComputeLivePagesNetSplitWidthDip(545, 16)));
  assert(zan::CanPinLivePageToSplitWidth(
      zan::ComputeLivePagesNetSplitWidthDip(546, 16)));

  // Route D member browser keeps claimed_gap == 0 even when host gap == 8,
  // so both sides keep 8 DIP (16 total): 545 -> 519 rejects, 546 -> 520 allows.
  for (bool on_right : {false, true}) {
    const int member_insets =
        zan::ComputeCardSideInsetDip(zan::kPageFrameInsetDip, 0, !on_right) +
        zan::ComputeCardSideInsetDip(zan::kPageFrameInsetDip, 0, on_right);
    assert(member_insets == 16);
    assert(!zan::ComputeLivePagesPinSplitRatio(
                zan::ComputeLivePagesNetSplitWidthDip(545, member_insets), 420,
                !on_right)
                .has_value());
    assert(zan::ComputeLivePagesPinSplitRatio(
               zan::ComputeLivePagesNetSplitWidthDip(546, member_insets), 420,
               !on_right)
               .has_value());
  }

  assert(!zan::CanPinLivePageToSplitWidth(519));
  assert(zan::CanPinLivePageToSplitWidth(520));

  // Narrow viewports must reject split promotion (would violate base >= 320).
  assert(!zan::ComputeLivePagesPinSplitRatio(518, 420, true).has_value());
  assert(!zan::ComputeLivePagesPinSplitRatio(519, 200, false).has_value());

  // At exact minimum 520 net DIP: companion = 200, base = 320.
  auto min_r = zan::ComputeLivePagesPinSplitRatio(520, 420, true);
  assert(min_r.has_value());
  assert(std::fabs(*min_r - (320.0 / 520.0)) < 1e-6);

  // At 1200 net DIP with 420 DIP card: base = 780, companion = 420.
  auto wide_r = zan::ComputeLivePagesPinSplitRatio(1200, 420, true);
  assert(wide_r.has_value());
  assert(std::fabs(*wide_r - (780.0 / 1200.0)) < 1e-6);

  // Mirrored rail on left: companion on left (420 / 1200).
  auto wide_l = zan::ComputeLivePagesPinSplitRatio(1200, 420, false);
  assert(wide_l.has_value());
  assert(std::fabs(*wide_l - (420.0 / 1200.0)) < 1e-6);

  // At 620 net DIP: max_companion = 300 so base keeps 320 DIP.
  auto tight_r = zan::ComputeLivePagesPinSplitRatio(620, 420, true);
  assert(tight_r.has_value());
  assert(std::fabs(*tight_r - (320.0 / 620.0)) < 1e-6);
}

void TestCompanionClosePolicy() {
  assert(zan::ResolveLivePageCloseAction(/*unload_requested=*/false,
                                         /*has_warm_pool=*/true) ==
         zan::LivePageCloseAction::kParkWarmNoOverlay);
  assert(zan::ResolveLivePageCloseAction(/*unload_requested=*/true,
                                         /*has_warm_pool=*/true) ==
         zan::LivePageCloseAction::kReleaseAndDestroy);
  assert(zan::ResolveLivePageCloseAction(/*unload_requested=*/false,
                                         /*has_warm_pool=*/false) ==
         zan::LivePageCloseAction::kReleaseAndDestroy);
  assert(zan::ResolveLivePageCloseAction(/*unload_requested=*/true,
                                         /*has_warm_pool=*/false) ==
         zan::LivePageCloseAction::kReleaseAndDestroy);
}

void TestEvictionAndDecoupledProtection() {
  // Each protection signal works independently.
  assert(!zan::ShouldProtectLivePageFromEviction(false, false, false, false,
                                                 false));
  assert(zan::ShouldProtectLivePageFromEviction(true, false, false, false,
                                                false));
  assert(zan::ShouldProtectLivePageFromEviction(false, true, false, false,
                                                false));
  assert(zan::ShouldProtectLivePageFromEviction(false, false, true, false,
                                                false));
  assert(zan::ShouldProtectLivePageFromEviction(false, false, false, true,
                                                false));
  assert(zan::ShouldProtectLivePageFromEviction(false, false, false, false,
                                                true));

  // K=3 eviction picks oldest unprotected warm entries and spares protected.
  std::vector<zan::LivePagesPoolEntryInfo> entries = {
      {"p1", 1, true, false, true, false, false},   // capturing media
      {"p2", 2, true, false, false, false, false},  // oldest unprotected
      {"p3", 3, true, false, false, true, false},   // unsaved/dirty input
      {"p4", 4, true, false, false, false, false},  // second oldest unprotected
      {"p5", 5, true, true, false, false, false},   // audible
      {"p6", 6, true, false, false, false, true},   // fullscreen
  };
  auto victims = zan::SelectLivePagesEvictions(entries, 3);
  assert(victims.size() == 2);
  assert(victims[0] == "p2");
  assert(victims[1] == "p4");

  // Under limit (K=3 with 3 warm unprotected entries): 0 evictions.
  std::vector<zan::LivePagesPoolEntryInfo> under = {
      {"a", 1, true, false, false, false, false},
      {"b", 2, true, false, false, false, false},
      {"c", 3, true, false, false, false, false},
  };
  assert(zan::SelectLivePagesEvictions(under, 3).empty());

  // Critical memory pressure (limit 0) evicts all unprotected warm entries
  // without touching protected ones.
  auto critical = zan::SelectLivePagesEvictions(entries, 0);
  assert(critical.size() == 2);
  assert(critical[0] == "p2");
  assert(critical[1] == "p4");
}

void TestOverlayBoundsAndWidthClamp() {
  assert(zan::ClampLivePagesCardWidthDip(0, 900) == 420);
  assert(zan::ClampLivePagesCardWidthDip(150, 900) == 200);
  assert(zan::ClampLivePagesCardWidthDip(260, 900) == 260);
  assert(zan::ClampLivePagesCardWidthDip(900, 900) == 720);
  assert(zan::ClampLivePagesCardWidthDip(420, 260) == 260);
  assert(zan::ClampLivePagesCardWidthDip(420, 180) == 180);

  const auto right =
      zan::ComputeLivePagesOverlayBounds(1000, 800, 420, true, 8);
  assert(right == (zan::LivePagesOverlayRect{572, 8, 420, 784}));

  const auto left =
      zan::ComputeLivePagesOverlayBounds(1000, 800, 420, false, 8);
  assert(left == (zan::LivePagesOverlayRect{8, 8, 420, 784}));

  const auto win_top =
      zan::ComputeLivePagesOverlayBounds(1000, 800, 420, true, 42);
  assert(win_top == (zan::LivePagesOverlayRect{572, 42, 420, 750}));

  // Overlay card preserves base >= 320 DIP while allowing 200..720 DIP.
  const auto base_floor =
      zan::ComputeLivePagesOverlayBounds(1000, 800, 720, true, 8);
  assert(base_floor == (zan::LivePagesOverlayRect{320, 8, 672, 784}));
  const auto narrow_card =
      zan::ComputeLivePagesOverlayBounds(1000, 800, 240, true, 8);
  assert(narrow_card == (zan::LivePagesOverlayRect{752, 8, 240, 784}));
  const auto tight_area =
      zan::ComputeLivePagesOverlayBounds(560, 800, 420, true, 8);
  assert(tight_area == (zan::LivePagesOverlayRect{320, 8, 232, 784}));
  const auto hard_floor =
      zan::ComputeLivePagesOverlayBounds(500, 800, 420, true, 8);
  assert(hard_floor == (zan::LivePagesOverlayRect{292, 8, 200, 784}));

  // Drag resize handle sits flush outside the inner card edge (zero scrollbar
  // overlap for both right and left rail orientations).
  assert(zan::ComputeLivePagesResizeHandleBounds(right, 1000, true) ==
         (zan::LivePagesOverlayRect{566, 8, 6, 784}));
  assert(zan::ComputeLivePagesResizeHandleBounds(left, 1000, false) ==
         (zan::LivePagesOverlayRect{428, 8, 6, 784}));
  assert(zan::ComputeLivePagesResizeHandleBounds({2, 8, 200, 400}, 500, true) ==
         (zan::LivePagesOverlayRect{0, 8, 6, 400}));

  // Drag resize width math: 200..720 DIP and base >= 320 DIP floor.
  assert(zan::ComputeLivePagesResizedCardWidthDip(420, -100, true, 1200) ==
         520);
  assert(zan::ComputeLivePagesResizedCardWidthDip(420, 180, true, 1200) == 240);
  assert(zan::ComputeLivePagesResizedCardWidthDip(420, 300, true, 1200) == 200);
  assert(zan::ComputeLivePagesResizedCardWidthDip(420, -500, true, 1200) ==
         720);
  assert(zan::ComputeLivePagesResizedCardWidthDip(420, -500, true, 1000) ==
         672);
  assert(zan::ComputeLivePagesResizedCardWidthDip(420, 100, false, 1200) ==
         520);
  assert(zan::ComputeLivePagesResizedCardWidthDip(420, -250, false, 1200) ==
         200);
  assert(zan::ComputeLivePagesResizedCardWidthDip(420, 500, false, 1000) ==
         672);
  assert(zan::ComputeLivePagesResizedCardWidthDip(420, -100, true, 560) == 232);
  assert(zan::ComputeLivePagesResizedCardWidthDip(420, -100, true, 500) == 200);

  assert(!zan::kLivePagesHostRuntimeEnabled);
  assert(zan::ComputeLivePagesRailTopClearanceDip(true, true, true, false,
                                                  0) == 34);
  assert(zan::ComputeLivePagesRailTopClearanceDip(true, true, true, false,
                                                  34) == 0);
  assert(zan::ComputeLivePagesRailTopClearanceDip(true, false, true, false,
                                                  0) == 0);
  assert(zan::ComputeLivePagesRailTopClearanceDip(true, true, false, false,
                                                  0) == 0);
  assert(zan::ComputeLivePagesRailTopClearanceDip(true, true, true, true,
                                                  0) == 0);
  assert(zan::ComputeLivePagesRailTopClearanceDip(false, false, true, false,
                                                  0) == 0);
  assert(zan::ComputeLivePagesRailTopClearanceDip(false, true, true, false,
                                                  0) == 0);
  assert(zan::ComputeLivePagesCardTopInsetDip(true, true, true, false, 0) ==
         42);
  assert(zan::ComputeLivePagesCardTopInsetDip(true, true, true, false, 34) ==
         8);
  assert(zan::ComputeLivePagesCardTopInsetDip(true, true, false, false, 0) ==
         8);
  assert(zan::ComputeLivePagesCardTopInsetDip(false, false, true, false, 0) ==
         8);
  assert(zan::ComputeLivePagesCardTopInsetDip(false, true, true, false, 0) ==
         8);
  assert(zan::ParseLivePageUnreadFromTitle("(7) Slack") ==
         (zan::LivePageUnreadInfo{7, true}));
  assert(zan::ParseLivePageUnreadFromTitle("[99+] Mail") ==
         (zan::LivePageUnreadInfo{99, true}));
  assert(zan::ParseLivePageUnreadFromTitle("\xE2\x80\xA2 Linear") ==
         (zan::LivePageUnreadInfo{0, true}));
  assert(zan::ParseLivePageUnreadFromTitle("Docs") ==
         (zan::LivePageUnreadInfo{0, false}));
}

void TestStoreSyncGateAndRemovedPinDiff() {
  assert(!zan::ShouldSyncLivePagesStoreSnapshot(false, true));
  assert(!zan::ShouldSyncLivePagesStoreSnapshot(true, false));
  assert(!zan::ShouldSyncLivePagesStoreSnapshot(false, false));
  assert(zan::ShouldSyncLivePagesStoreSnapshot(true, true));

  const std::vector<std::string> tracked = {"p1", "p2", "p3", "p4"};
  const std::vector<std::string> next = {"p2", "p4", "p5"};
  const auto removed = zan::SelectRemovedLivePagePinIds(tracked, next);
  assert(removed.size() == 2);
  assert(removed[0] == "p1");
  assert(removed[1] == "p3");

  assert(zan::SelectRemovedLivePagePinIds({}, next).empty());
  assert(zan::SelectRemovedLivePagePinIds(tracked, tracked).empty());
}

void TestBindIntentQueueAndWinnerTieBreak() {
  // Deterministic multi-device winner tie-break: higher updated_at_ms wins;
  // equal timestamp breaks ties by lexicographically smaller folder id.
  assert(zan::IsBetterLivePagesWinner(100.0, "b", -1.0, ""));
  assert(zan::IsBetterLivePagesWinner(200.0, "z", 100.0, "a"));
  assert(!zan::IsBetterLivePagesWinner(100.0, "a", 200.0, "z"));
  assert(zan::IsBetterLivePagesWinner(200.0, "a", 200.0, "b"));
  assert(!zan::IsBetterLivePagesWinner(200.0, "b", 200.0, "a"));

  // A in-flight -> B queued -> SetEnabled(false) -> A finishes -> B finishes:
  // queued B keeps the intent_seq captured before disable, so final state is
  // boundFolderId == "B" with enabled == false and explicitly_disabled == true.
  zan::LivePagesBindIntentState s;
  const uint64_t seq_a = s.CaptureBindIntent();
  const uint64_t seq_b = s.CaptureBindIntent();
  s.SetEnabled(false);
  assert(!s.enabled && s.explicitly_disabled);
  s.ApplyBindCommit("A", seq_a);
  assert(s.bound_folder_id == "A" && !s.enabled && s.explicitly_disabled);
  s.ApplyBindCommit("B", seq_b);
  assert(s.bound_folder_id == "B" && !s.enabled && s.explicitly_disabled);

  // Reverse ordering: A in-flight -> SetEnabled(false) -> B queued AFTER
  // disable -> A finishes (stays disabled) -> B finishes (re-enables).
  zan::LivePagesBindIntentState s2;
  const uint64_t seq2_a = s2.CaptureBindIntent();
  s2.SetEnabled(false);
  const uint64_t seq2_b = s2.CaptureBindIntent();
  s2.ApplyBindCommit("A", seq2_a);
  assert(s2.bound_folder_id == "A" && !s2.enabled && s2.explicitly_disabled);
  s2.ApplyBindCommit("B", seq2_b);
  assert(s2.bound_folder_id == "B" && s2.enabled && !s2.explicitly_disabled);

  // Unbind intent ordering: direct user unbind marks explicitly_disabled,
  // whereas an older in-flight/queued/empty-clear_ids unbind superseded by a
  // newer SetEnabled(true) clears binding without setting explicitly_disabled.
  zan::LivePagesBindIntentState u1;
  u1.ApplyStoreWinner("f-a");
  const uint64_t u1_seq = u1.CaptureBindIntent();
  u1.ApplyUnbindCommit(/*user_initiated=*/true, u1_seq);
  assert(u1.bound_folder_id.empty() && !u1.enabled && u1.explicitly_disabled);

  zan::LivePagesBindIntentState u2;
  u2.ApplyStoreWinner("f-a");
  const uint64_t u2_seq = u2.CaptureBindIntent();
  u2.SetEnabled(false);
  u2.SetEnabled(true);
  u2.ApplyUnbindCommit(/*user_initiated=*/true, u2_seq);
  assert(u2.bound_folder_id.empty() && !u2.enabled && !u2.explicitly_disabled);

  zan::LivePagesBindIntentState u3;
  const uint64_t u3_seq = u3.CaptureBindIntent();
  u3.SetEnabled(true);
  u3.ApplyUnbindCommit(/*user_initiated=*/true, u3_seq);
  assert(u3.bound_folder_id.empty() && !u3.enabled && !u3.explicitly_disabled);

  zan::LivePagesBindIntentState u4;
  u4.ApplyStoreWinner("f-a");
  const uint64_t u4_seq = u4.CaptureBindIntent();
  u4.ApplyUnbindCommit(/*user_initiated=*/false, u4_seq);
  assert(u4.bound_folder_id.empty() && !u4.enabled && !u4.explicitly_disabled);

  // Restart recovery: persisted explicitly_disabled keeps Live Pages off even
  // when store still carries livePages=true, until user re-enables or binds.
  zan::LivePagesBindIntentState s3;
  s3.RestoreExplicitlyDisabled(true);
  s3.ApplyStoreWinner("f-persisted");
  assert(s3.bound_folder_id == "f-persisted");
  assert(!s3.enabled && s3.explicitly_disabled);
  assert(s3.SetEnabled(true));
  assert(s3.enabled && !s3.explicitly_disabled);
  s3.RestoreExplicitlyDisabled(true);
  const uint64_t seq3 = s3.CaptureBindIntent();
  s3.ApplyBindCommit("f-new", seq3);
  assert(s3.bound_folder_id == "f-new" && s3.enabled &&
         !s3.explicitly_disabled);

  // Shared live-folder dict predicate matches both string and dict markers.
  struct StubDict {
    bool has_dict = false;
    std::string live_str;
    const void* FindDict(std::string_view k) const {
      return (k == "live" && has_dict) ? this : nullptr;
    }
    const std::string* FindString(std::string_view k) const {
      return (k == "live" && !has_dict) ? &live_str : nullptr;
    }
  };
  assert(zan::IsLiveFolderDictRecord(StubDict{true, ""}));
  assert(zan::IsLiveFolderDictRecord(StubDict{false, "ok"}));
  assert(zan::IsLiveFolderDictRecord(StubDict{false, "failed"}));
  assert(!zan::IsLiveFolderDictRecord(StubDict{false, ""}));
}

void TestCardHeaderPinButtonAndLocalePolicy() {
  using Reason = zan::LivePagesPinDisabledReason;
  assert(zan::ComputeLivePagesPinButtonState(true, false, true, false, 520) ==
         (zan::LivePagesPinButtonState{true, Reason::kNone}));
  assert(zan::ComputeLivePagesPinButtonState(true, false, true, false, 519) ==
         (zan::LivePagesPinButtonState{false, Reason::kNarrowWindow}));
  assert(zan::ComputeLivePagesPinButtonState(true, false, true, true, 1200) ==
         (zan::LivePagesPinButtonState{false, Reason::kAlreadySplit}));
  assert(zan::ComputeLivePagesPinButtonState(true, false, true, true, 400) ==
         (zan::LivePagesPinButtonState{false, Reason::kAlreadySplit}));
  assert(zan::ComputeLivePagesPinButtonState(true, false, false, false, 1200) ==
         (zan::LivePagesPinButtonState{false, Reason::kNoBaseTab}));
  assert(zan::ComputeLivePagesPinButtonState(false, false, true, false, 1200) ==
         (zan::LivePagesPinButtonState{false, Reason::kNoBaseTab}));
  assert(zan::ComputeLivePagesPinButtonState(true, true, true, false, 1200) ==
         (zan::LivePagesPinButtonState{false, Reason::kModalLocked}));

  assert(zan::LivePagesPinDisabledReasonCode(Reason::kNone).empty());
  assert(zan::LivePagesPinDisabledReasonCode(Reason::kAlreadySplit) ==
         "already_split");
  assert(zan::LivePagesPinDisabledReasonCode(Reason::kNarrowWindow) ==
         "window_too_narrow");
  assert(zan::LivePagesPinDisabledReasonCode(Reason::kNoBaseTab) ==
         "no_base_tab");
  assert(zan::LivePagesPinDisabledReasonCode(Reason::kModalLocked) ==
         "modal_locked");
}

void TestNormalPinTakeoverBoundaries() {
  zan::LivePagesPinTakeoverCandidate base;
  base.same_profile = true;
  base.normal_browser = true;
  base.browser_closing = false;
  base.tab_is_pinned = true;
  base.is_live_companion = false;
  base.is_placeholder = false;
  base.is_essential = false;
  base.is_in_split = false;
  base.is_modal_locked = false;
  base.pin_id_matches = true;
  base.tab_count = 2;

  // Regular pinned tab in multi-tab window: zero-reload takeover, no NTP.
  assert(zan::EvaluateLivePagesPinTakeover(base) ==
         (zan::LivePagesPinTakeoverDecision{true, false}));

  // Sole tab in window: insert fallback NTP/placeholder before detach.
  auto sole = base;
  sole.tab_count = 1;
  assert(zan::EvaluateLivePagesPinTakeover(sole) ==
         (zan::LivePagesPinTakeoverDecision{true, true}));

  // Split tab: skip takeover.
  auto in_split = base;
  in_split.is_in_split = true;
  assert(zan::EvaluateLivePagesPinTakeover(in_split) ==
         (zan::LivePagesPinTakeoverDecision{false, false}));

  // Modal-locked tab: skip takeover.
  auto modal = base;
  modal.is_modal_locked = true;
  assert(zan::EvaluateLivePagesPinTakeover(modal) ==
         (zan::LivePagesPinTakeoverDecision{false, false}));

  // Already Live Page companion, unpinned, essential, placeholder, closing,
  // wrong profile, non-normal, or mismatched pin_id: skip takeover.
  auto companion = base;
  companion.is_live_companion = true;
  assert(!zan::EvaluateLivePagesPinTakeover(companion).should_take_over);

  auto unpinned = base;
  unpinned.tab_is_pinned = false;
  assert(!zan::EvaluateLivePagesPinTakeover(unpinned).should_take_over);

  auto essential = base;
  essential.is_essential = true;
  assert(!zan::EvaluateLivePagesPinTakeover(essential).should_take_over);

  auto placeholder = base;
  placeholder.is_placeholder = true;
  assert(!zan::EvaluateLivePagesPinTakeover(placeholder).should_take_over);

  auto closing = base;
  closing.browser_closing = true;
  assert(!zan::EvaluateLivePagesPinTakeover(closing).should_take_over);

  auto other_prof = base;
  other_prof.same_profile = false;
  assert(!zan::EvaluateLivePagesPinTakeover(other_prof).should_take_over);

  auto popup_win = base;
  popup_win.normal_browser = false;
  assert(!zan::EvaluateLivePagesPinTakeover(popup_win).should_take_over);

  auto mismatch = base;
  mismatch.pin_id_matches = false;
  assert(!zan::EvaluateLivePagesPinTakeover(mismatch).should_take_over);

  // Excluded base tab (e.g. chosen base_wc for PinToSplit) must never be
  // detached, even when pin_id matches.
  auto excluded = base;
  excluded.is_excluded_base = true;
  assert(zan::EvaluateLivePagesPinTakeover(excluded) ==
         (zan::LivePagesPinTakeoverDecision{false, false}));

  // Three-state takeover fallback guard: only kNotFound may create a new
  // Live Page instance; kAborted must never fall back to CreateLiveContents.
  assert(zan::ShouldFallbackCreateAfterLivePagesTakeover(
      zan::LivePagesTakeoverStatus::kNotFound));
  assert(!zan::ShouldFallbackCreateAfterLivePagesTakeover(
      zan::LivePagesTakeoverStatus::kTakenOver));
  assert(!zan::ShouldFallbackCreateAfterLivePagesTakeover(
      zan::LivePagesTakeoverStatus::kAborted));
}

void TestDirectPinToSplitSelfBaseSelection() {
  using Info = zan::LivePagesPinSplitTabInfo;
  // Normal active tab (not matching target pin) stays selected.
  assert(zan::SelectLivePagesPinSplitBaseIndex(
             {Info{false, false, false, false},
              Info{false, false, false, true}},
             0) == 0);
  // Sole tab IS the target normal Pin: reject (-1) before any takeover.
  assert(zan::SelectLivePagesPinSplitBaseIndex(
             {Info{false, false, false, true}}, 0) == -1);
  // Multi-tab where active is target Pin: pick alternate eligible base tab.
  assert(zan::SelectLivePagesPinSplitBaseIndex(
             {Info{false, false, false, true},
              Info{false, false, false, false}},
             0) == 1);
  assert(zan::SelectLivePagesPinSplitBaseIndex(
             {Info{false, false, false, false},
              Info{false, false, false, true}},
             1) == 0);
  // Multi-tab where only other tabs are in split / placeholder / companion /
  // same pin_id: reject (-1).
  assert(zan::SelectLivePagesPinSplitBaseIndex(
             {Info{false, false, false, true},
              Info{false, false, true, false},
              Info{false, false, true, false}},
             0) == -1);
  assert(zan::SelectLivePagesPinSplitBaseIndex(
             {Info{false, false, false, true},
              Info{true, false, false, false}},
             0) == -1);
  assert(zan::SelectLivePagesPinSplitBaseIndex(
             {Info{false, false, false, true},
              Info{false, true, false, false}},
             0) == -1);
  assert(zan::SelectLivePagesPinSplitBaseIndex(
             {Info{false, false, false, true},
              Info{false, false, false, true}},
             0) == -1);
  // Active placeholder, companion, or split stays rejected.
  assert(zan::SelectLivePagesPinSplitBaseIndex(
             {Info{true, false, false, false},
              Info{false, false, false, false}},
             0) == -1);
  assert(zan::SelectLivePagesPinSplitBaseIndex(
             {Info{false, true, false, false},
              Info{false, false, false, false}},
             0) == -1);
  assert(zan::SelectLivePagesPinSplitBaseIndex(
             {Info{false, false, true, false},
              Info{false, false, false, false}},
             0) == -1);

  // Multi-Space isolation (Path A): Space B (idx 0, out of space) + Space A
  // active Pin P (idx 1) + Space A normal tab A (idx 2) -> must pick A (2),
  // never Space B (0).
  const Info space_b{false, false, false, false, /*in_window_space=*/false,
                     false};
  const Info pin_p{false, false, false, true, /*in_window_space=*/true, false};
  const Info space_a{false, false, false, false, /*in_window_space=*/true,
                     false};
  const Info cold_pin{false, false, false, false, /*in_window_space=*/true,
                      /*is_unloaded_pin=*/true};
  assert(zan::SelectLivePagesPinSplitBaseIndex({space_b, pin_p, space_a}, 1) ==
         2);
  // Deleting Space A normal tab leaves only Space B (and/or unloaded pin):
  // reject (-1) cleanly with zero cross-Space pull.
  assert(zan::SelectLivePagesPinSplitBaseIndex({space_b, pin_p}, 1) == -1);
  assert(zan::SelectLivePagesPinSplitBaseIndex({space_b, pin_p, cold_pin}, 1) ==
         -1);
  // Preferred previous tab in active Space wins over earlier Space A tab,
  // while cross-Space preferred tab is ignored.
  assert(zan::SelectLivePagesPinSplitBaseIndex(
             {space_b, pin_p, space_a, space_a}, 1, /*preferred_index=*/3) ==
         3);
  assert(zan::SelectLivePagesPinSplitBaseIndex(
             {space_b, pin_p, space_a}, 1, /*preferred_index=*/0) == 2);

  // Multi-Space takeover focus isolation (Path B): when Space A only has active
  // Pin P (idx 1) while Space B has hidden tab (idx 0), unload selection must
  // return -1 and trigger foreground placeholder instead of jumping to Space B.
  const std::vector<zan::PinnedUnloadCandidate> multi_space_only_p = {
      {0, false, false, /*in_active_space=*/false, false, false, false, false,
       false},
      {1, false, false, /*in_active_space=*/true, true, false, false, false,
       false},
  };
  const int next_empty_space =
      zan::SelectNextTabAfterPinnedUnload(multi_space_only_p, 1, 0);
  assert(next_empty_space == -1);
  assert(zan::ShouldInsertEmptyPlaceholderForUnload(next_empty_space, true,
                                                    true, true));
  const std::vector<zan::PinnedUnloadCandidate> multi_space_with_a = {
      {0, false, false, /*in_active_space=*/false, false, false, false, false,
       false},
      {1, false, false, /*in_active_space=*/true, true, false, false, false,
       false},
      {2, false, false, /*in_active_space=*/true, false, false, false, false,
       false},
  };
  assert(zan::SelectNextTabAfterPinnedUnload(multi_space_with_a, 1, 0) == 2);
}

}  // namespace

int main() {
  TestAbiAndCapabilityGate();
  TestStrictBaseFloorAndPinSplitRatio();
  TestCompanionClosePolicy();
  TestEvictionAndDecoupledProtection();
  TestOverlayBoundsAndWidthClamp();
  TestCardHeaderPinButtonAndLocalePolicy();
  TestNormalPinTakeoverBoundaries();
  TestDirectPinToSplitSelfBaseSelection();
  TestStoreSyncGateAndRemovedPinDiff();
  TestBindIntentQueueAndWinnerTieBreak();
  std::cout << "live_pages_policy_test: ALL PASSED\n";
  return 0;
}
