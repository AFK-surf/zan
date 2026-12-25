#include <cassert>
#include <cstdio>

#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_rail_in_place_policy.h"

int main() {
  using namespace zan;

  // 1. ABI capability bit 25 is unique and does not collide with prior bits.
  static_assert(ZAN_INVAR_CAP_RAIL_IN_PLACE == (1u << 25));
  static_assert((ZAN_INVAR_CAP_RAIL_IN_PLACE & (1u << 24)) == 0);
  static_assert((ZAN_INVAR_CAP_RAIL_IN_PLACE & ZAN_INVAR_CAP_DOWNLOAD_HOLD) ==
                0);
  static_assert(
      (ZAN_INVAR_CAP_RAIL_IN_PLACE & ZAN_INVAR_CAP_COLLAPSED_ICON_RAIL) == 0);

  // 2. User-visible behavior matrix across all 256 gate combinations:
  //    verify toolbar spanning, sidebar top origin, hover exclusion zone,
  //    presentation, and trailing seam inset.
  constexpr int kWindowWidth = 1280;
  constexpr int kToolbarH = 40;
  constexpr int kRailW = 52;
  constexpr int kPinnedW = 240;
  constexpr int kRegionH = 760;
  constexpr int kHandleW = 5;

  int active_count = 0;
  for (unsigned bits = 0; bits < 256; ++bits) {
    const bool host_en = (bits & 1u) != 0;
    const bool shell = (bits & 2u) != 0;
    const bool normal = (bits & 4u) != 0;
    const bool member = (bits & 8u) != 0;
    const bool fs = (bits & 16u) != 0;
    const bool ui_cap = (bits & 32u) != 0;
    const bool toolbar = (bits & 64u) != 0;
    const bool rail_pref = (bits & 128u) != 0;

    const bool active = IsRailInPlaceActive(host_en, shell, normal, member, fs,
                                            ui_cap, toolbar, rail_pref);
    const bool expected = host_en && shell && normal && !member && !fs &&
                          ui_cap && toolbar && rail_pref;
    assert(active == expected);

    if (!active) {
      // Inactive (including rail_pref OFF, UI cap missing, or fullscreen):
      // toolbar does NOT span pinned sidebar, sidebar starts at y=0,
      // legacy 44/80 exclusion stays, and "hidden" is never emitted.
      const auto span = ComputeTopToolbarSpanAdjustment(active, 0, kPinnedW, 0);
      assert(span.outset_left_dip == 0 && span.shift_left_dip == 0);
      assert(ComputeRailInPlaceSidebarTopDip(active, 0, kToolbarH, 0) == 0);
      assert(RailInPlaceTopExclusionDip(active, /*is_mac=*/true) == 44);
      assert(RailInPlaceTopExclusionDip(active, /*is_mac=*/false) == 80);
      assert(ResolveSidebarPresentation(active, /*collapsed=*/true,
                                        /*flyout=*/false,
                                        /*rail=*/false) == "pinned");
      assert(ComputeRailInPlaceTrailingSeamInsetDip(active, 13, 0) == 13);
    } else {
      ++active_count;
      // Active: toolbar spans full window even when sidebar is pinned (240pt)
      // or when a sidebar panel pushes the page aside (sidebar_push_dip=300).
      const auto pinned_span =
          ComputeTopToolbarSpanAdjustment(active, 0, kPinnedW, 0);
      assert((kWindowWidth - kPinnedW) + pinned_span.outset_left_dip ==
             kWindowWidth);
      assert(pinned_span.shift_left_dip == 0);
      const auto push_span =
          ComputeTopToolbarSpanAdjustment(active, 0, kPinnedW, 300);
      assert(push_span.outset_left_dip == kPinnedW);
      assert(push_span.shift_left_dip == 300);
      assert(ComputeRailInPlaceSidebarTopDip(active, 0, kToolbarH, 0) ==
             kToolbarH);
      assert(RailInPlaceTopExclusionDip(active, /*is_mac=*/true) == 0);
      assert(RailInPlaceTopExclusionDip(active, /*is_mac=*/false) == 0);
      // Pointer at y=45 (below 40pt toolbar, inside former 44/80 button zone)
      // triggers hover on both macOS and Windows; y=20 on toolbar does not.
      assert(IsPointInCollapsedRailHoverZone(
          26, 45, kWindowWidth, kToolbarH, kRegionH, kRailW,
          RailInPlaceTopExclusionDip(active, /*is_mac=*/true), false, false));
      assert(IsPointInCollapsedRailHoverZone(
          26, 45, kWindowWidth, kToolbarH, kRegionH, kRailW,
          RailInPlaceTopExclusionDip(active, /*is_mac=*/false), false, false));
      assert(!IsPointInCollapsedRailHoverZone(
          26, 20, kWindowWidth, kToolbarH, kRegionH, kRailW,
          RailInPlaceTopExclusionDip(active, /*is_mac=*/true), false, false));
      assert(ResolveSidebarPresentation(active, /*collapsed=*/true,
                                        /*flyout=*/false,
                                        /*rail=*/false) == "hidden");
      assert(ComputeRailInPlaceTrailingSeamInsetDip(active, 13, 0) == 0);
    }
  }
  assert(active_count == 1);

  // 3. In-place surface geometry & region width across every transition
  //    (hover start/mid/settled, pin start/mid/settled, unpin start/settled,
  //    hover exit start/settled): surface MUST remain visible at x=0 with
  //    full card width during motion, never hidden (P0-2) and never sliding
  //    from negative x (P1-1). When inactive, output is identical to legacy.
  const auto check_active_layout = [&](int region_w, int expected_w) {
    // Legacy layout with window_inset=0 + is_flying_out=true would return
    // visible=false (the P0-2 bug); ComputeRailInPlaceShellLayout must ignore
    // that legacy hide signal when rail-in-place is active.
    const SidebarShellLayout legacy_hidden = ComputeSidebarShellLayout(
        region_w, kRegionH, /*top_y_dip=*/0, kHandleW,
        /*uncollapsed_width_dip=*/kPinnedW, /*flyout_extra_padding_dip=*/6,
        /*is_member=*/false, /*is_flying_out=*/true,
        /*is_animating_size=*/false, /*is_docking_flyout=*/false,
        /*flyout_top_radius_dip=*/12, /*flyout_bottom_radius_dip=*/12,
        /*window_inset=*/0);
    assert(!legacy_hidden.visible);
    const SidebarShellLayout active_layout = ComputeRailInPlaceShellLayout(
        /*rail_in_place_active=*/true, region_w, kRegionH, kHandleW,
        /*is_member=*/false, legacy_hidden);
    assert(active_layout.visible);
    assert(active_layout.x == 0);
    assert(active_layout.y == 0);
    assert(active_layout.w == expected_w);
    assert(active_layout.h == kRegionH);
  };

  // Inactive: ComputeRailInPlaceShellLayout & ComputeRailInPlaceRegionWidthDip
  // pass through legacy values untouched.
  {
    const SidebarShellLayout legacy_hover = ComputeSidebarShellLayout(
        250, kRegionH, /*top_y_dip=*/0, kHandleW, kPinnedW, 6, false, true,
        false, false, 12, 12, 4);
    const SidebarShellLayout inactive_out = ComputeRailInPlaceShellLayout(
        false, 250, kRegionH, kHandleW, false, legacy_hover);
    assert(inactive_out.visible == legacy_hover.visible &&
           inactive_out.x == legacy_hover.x &&
           inactive_out.y == legacy_hover.y &&
           inactive_out.w == legacy_hover.w &&
           inactive_out.h == legacy_hover.h);
    assert(ComputeRailInPlaceRegionWidthDip(
               false, /*default=*/123, kRailW, kPinnedW, true, true,
               RailInPlaceMotionState::kPinningPending) == 123);
  }

  // Rest in rail: region=52, surface visible at x=0, w=52 (handle_w=0 in rail).
  {
    const int rw = ComputeRailInPlaceRegionWidthDip(
        true, 52, kRailW, kPinnedW, /*collapsed=*/true, /*hover=*/false,
        RailInPlaceMotionState::kIdle);
    assert(rw == kRailW);
    const SidebarShellLayout rail_layout = ComputeRailInPlaceShellLayout(
        true, rw, kRegionH, /*handle_w=*/0, false, SidebarShellLayout{});
    assert(rail_layout.visible && rail_layout.x == 0 && rail_layout.y == 0 &&
           rail_layout.w == kRailW && rail_layout.h == kRegionH);
  }

  // Pinned at rest: region MUST use expanded_width_dip (not default_region_width_dip).
  {
    const int rw = ComputeRailInPlaceRegionWidthDip(
        true, /*default=*/80, kRailW, kPinnedW, /*collapsed=*/false,
        /*hover=*/false, RailInPlaceMotionState::kIdle);
    assert(rw == kPinnedW);
  }

  // Hover start / mid / settled: region=240, surface visible at x=0, w=235.
  {
    const int rw = ComputeRailInPlaceRegionWidthDip(
        true, 52, kRailW, kPinnedW, /*collapsed=*/true, /*hover=*/true,
        RailInPlaceMotionState::kIdle);
    assert(rw == kPinnedW);
    check_active_layout(rw, kPinnedW - kHandleW);
  }

  // Pin from rail (start / mid): region=240, surface visible at x=0, w=235,
  // page stays at 52 until UI settles "pinned".
  {
    const auto st = StepRailInPlaceMotionState(
        RailInPlaceMotionState::kIdle, RailInPlaceMotionEvent::kStartPin);
    assert(st == RailInPlaceMotionState::kPinningPending);
    const int rw = ComputeRailInPlaceRegionWidthDip(
        true, 52, kRailW, kPinnedW, /*collapsed=*/false, /*hover=*/false, st);
    assert(rw == kPinnedW);
    check_active_layout(rw, kPinnedW - kHandleW);
    assert(ComputeRailInPlacePageInsetDip(true, 150, kRailW, kPinnedW,
                                          /*collapsed=*/false, st) == kRailW);
  }

  // Unpin start (collapsing to rail): snapshot is "rail" and page is 52
  // immediately, while region stays at 240 (x=0, w=235) until UI settles "rail".
  {
    const auto st = StepRailInPlaceMotionState(
        RailInPlaceMotionState::kIdle, RailInPlaceMotionEvent::kStartUnpin);
    assert(st == RailInPlaceMotionState::kCollapsingToRail);
    const int rw = ComputeRailInPlaceRegionWidthDip(
        true, 52, kRailW, kPinnedW, /*collapsed=*/true, /*hover=*/false, st);
    assert(rw == kPinnedW);
    check_active_layout(rw, kPinnedW - kHandleW);
    assert(ComputeRailInPlacePageInsetDip(true, 150, kRailW, kPinnedW,
                                          /*collapsed=*/true, st) == kRailW);
    const auto settled =
        StepRailInPlaceMotionState(st, RailInPlaceMotionEvent::kUiSettledRail);
    assert(settled == RailInPlaceMotionState::kIdle);
    assert(ComputeRailInPlaceRegionWidthDip(true, 52, kRailW, kPinnedW, true,
                                            false, settled) == kRailW);
  }

  // 4. Four-value `sidebarMotionSettled` parser & state machine sequences:
  static_assert(ParseSidebarMotionSettledPresentation("rail") ==
                RailMotionPresentation::kRail);
  static_assert(ParseSidebarMotionSettledPresentation("floating") ==
                RailMotionPresentation::kFloating);
  static_assert(ParseSidebarMotionSettledPresentation("pinned") ==
                RailMotionPresentation::kPinned);
  static_assert(ParseSidebarMotionSettledPresentation("hidden") ==
                RailMotionPresentation::kHidden);
  static_assert(!ParseSidebarMotionSettledPresentation(""));
  static_assert(!ParseSidebarMotionSettledPresentation("wide"));
  static_assert(kRailPinFallbackTimeoutMs == 350);

  // Sequence A: hover settles "floating" right around clicking Pin (P1-3),
  // and an unexpected kStartHover while kPinningPending (P2-4) MUST NOT
  // prematurely end kPinningPending.
  {
    auto st = StepRailInPlaceMotionState(RailInPlaceMotionState::kIdle,
                                         RailInPlaceMotionEvent::kStartHover);
    assert(st == RailInPlaceMotionState::kIdle);
    st = StepRailInPlaceMotionState(st, RailInPlaceMotionEvent::kStartPin);
    assert(st == RailInPlaceMotionState::kPinningPending);
    // Late "floating" settled from the hover that was in flight:
    st = StepRailInPlaceMotionState(
        st, RailMotionEventFromSettled(RailMotionPresentation::kFloating));
    assert(st == RailInPlaceMotionState::kPinningPending);
    // Unexpected kStartHover during kPinningPending must preserve pending:
    st = StepRailInPlaceMotionState(st, RailInPlaceMotionEvent::kStartHover);
    assert(st == RailInPlaceMotionState::kPinningPending);
    assert(ComputeRailInPlacePageInsetDip(true, 150, kRailW, kPinnedW, false,
                                          st) == kRailW);
    // Now "pinned" arrives -> page resizes once to 240:
    st = StepRailInPlaceMotionState(
        st, RailMotionEventFromSettled(RailMotionPresentation::kPinned));
    assert(st == RailInPlaceMotionState::kIdle);
    assert(ComputeRailInPlacePageInsetDip(true, 150, kRailW, kPinnedW, false,
                                          st) == kPinnedW);
  }

  // Hover start during kCollapsingToRail cancels the pending collapse (N2).
  {
    auto st = StepRailInPlaceMotionState(RailInPlaceMotionState::kIdle,
                                         RailInPlaceMotionEvent::kEndHover);
    assert(st == RailInPlaceMotionState::kCollapsingToRail);
    st = StepRailInPlaceMotionState(st, RailInPlaceMotionEvent::kStartHover);
    assert(st == RailInPlaceMotionState::kIdle);
  }

  // Fallback timer only starts on events that enter a pending state (P2-3);
  // ignored settles must never extend the 350 ms deadline.
  static_assert(
      ShouldStartRailMotionFallbackTimer(RailInPlaceMotionEvent::kStartPin));
  static_assert(
      ShouldStartRailMotionFallbackTimer(RailInPlaceMotionEvent::kStartUnpin));
  static_assert(
      ShouldStartRailMotionFallbackTimer(RailInPlaceMotionEvent::kEndHover));
  static_assert(
      !ShouldStartRailMotionFallbackTimer(RailInPlaceMotionEvent::kStartHover));
  static_assert(!ShouldStartRailMotionFallbackTimer(
      RailInPlaceMotionEvent::kUiSettledRail));
  static_assert(!ShouldStartRailMotionFallbackTimer(
      RailInPlaceMotionEvent::kUiSettledFloating));
  static_assert(!ShouldStartRailMotionFallbackTimer(
      RailInPlaceMotionEvent::kUiSettledPinned));
  static_assert(!ShouldStartRailMotionFallbackTimer(
      RailInPlaceMotionEvent::kUiSettledHidden));
  static_assert(!ShouldStartRailMotionFallbackTimer(
      RailInPlaceMotionEvent::kFallbackTimeout));
  static_assert(
      !ShouldStartRailMotionFallbackTimer(RailInPlaceMotionEvent::kDisabled));

  // 5pt width alignment: floating card == pinning animation == settled pinned
  // == collapsing-to-rail == snapshot `sidebarExpandedWidth` (zero 5 DIP jump).
  {
    constexpr int kUserW = 250;
    constexpr int kH = 720;
    constexpr int kHandle = kRailInPlaceDockedHandleWidthDip;  // 5
    static_assert(kHandle == 5);
    static_assert(ComputeRailInPlaceExpandedSurfaceWidthDip(true, kUserW,
                                                            kHandle) == 245);
    static_assert(ComputeRailInPlaceExpandedSurfaceWidthDip(true, kUserW, 0) ==
                  250);
    static_assert(ComputeRailInPlaceExpandedSurfaceWidthDip(false, kUserW,
                                                            kHandle) == 250);

    const int snap_expanded_w =
        ComputeRailInPlaceExpandedSurfaceWidthDip(true, kUserW, kHandle);
    const auto surface_w = [&](bool collapsed, bool hover,
                               RailInPlaceMotionState ms) {
      const bool resting_rail =
          collapsed && !hover && ms == RailInPlaceMotionState::kIdle;
      const bool animating = ms != RailInPlaceMotionState::kIdle;
      const int rw = ComputeRailInPlaceRegionWidthDip(
          true, 52, kRailW, kUserW, collapsed, hover, ms);
      const int hw = ComputeRailInPlaceHandleWidthDip(
          true, resting_rail, animating, /*legacy=*/0, kHandle);
      return ComputeRailInPlaceShellLayout(true, rw, kH, hw, false,
                                           SidebarShellLayout{})
          .w;
    };
    const int w_rail =
        surface_w(/*collapsed=*/true, /*hover=*/false,
                  RailInPlaceMotionState::kIdle);
    const int w_floating =
        surface_w(/*collapsed=*/true, /*hover=*/true,
                  RailInPlaceMotionState::kIdle);
    const int w_pinning =
        surface_w(/*collapsed=*/false, /*hover=*/false,
                  RailInPlaceMotionState::kPinningPending);
    const int w_pinned =
        surface_w(/*collapsed=*/false, /*hover=*/false,
                  RailInPlaceMotionState::kIdle);
    const int w_collapsing =
        surface_w(/*collapsed=*/true, /*hover=*/false,
                  RailInPlaceMotionState::kCollapsingToRail);
    assert(w_rail == kRailW);
    assert(w_floating == 245);
    assert(w_floating == w_pinning);
    assert(w_pinning == w_pinned);
    assert(w_pinned == w_collapsing);
    assert(w_pinned == snap_expanded_w);
    // Inactive path preserves legacy handle width unchanged.
    static_assert(ComputeRailInPlaceHandleWidthDip(false, true, false, 4, 5) ==
                  4);
  }

  // P2-3 pure policy predicates (B2, B4, S1, S2, S3, S4):
  // B2 / B4: transient expand lock only when active && collapsed && open.
  static_assert(ShouldHoldRailTransientExpandLock(true, true, true));
  static_assert(!ShouldHoldRailTransientExpandLock(true, true, false));
  static_assert(!ShouldHoldRailTransientExpandLock(true, false, true));   // B2
  static_assert(!ShouldHoldRailTransientExpandLock(false, true, true));   // B4
  static_assert(!ShouldHoldRailTransientExpandLock(false, false, false));

  // S2: shell transient callback never dispatches open=true when inactive;
  // open=false is always allowed to release any previously held lock.
  static_assert(ShouldDispatchRailTransientCallback(true, true));
  static_assert(ShouldDispatchRailTransientCallback(true, false));
  static_assert(!ShouldDispatchRailTransientCallback(false, true));       // S2
  static_assert(ShouldDispatchRailTransientCallback(false, false));

  // S1: collapsed_rail fallback inference only when rail-in-place is active.
  static_assert(ShouldInferCollapsedRailPresentation(true, true, false, 52));
  static_assert(!ShouldInferCollapsedRailPresentation(false, true, false, 52));
  static_assert(!ShouldInferCollapsedRailPresentation(true, false, false, 52));
  static_assert(!ShouldInferCollapsedRailPresentation(true, true, true, 52));
  static_assert(!ShouldInferCollapsedRailPresentation(true, true, false, 0));

  // S3: timer action stops on kIdle, starts only on motion-starting events,
  // and does not renew on ignored settles (e.g. floating during kPinningPending).
  static_assert(ResolveRailMotionTimerAction(
                    RailInPlaceMotionState::kPinningPending,
                    RailInPlaceMotionEvent::kStartPin) ==
                RailMotionTimerAction::kStart);
  static_assert(ResolveRailMotionTimerAction(
                    RailInPlaceMotionState::kCollapsingToRail,
                    RailInPlaceMotionEvent::kStartUnpin) ==
                RailMotionTimerAction::kStart);
  static_assert(ResolveRailMotionTimerAction(
                    RailInPlaceMotionState::kCollapsingToRail,
                    RailInPlaceMotionEvent::kEndHover) ==
                RailMotionTimerAction::kStart);
  static_assert(ResolveRailMotionTimerAction(
                    RailInPlaceMotionState::kPinningPending,
                    RailInPlaceMotionEvent::kUiSettledFloating) ==
                RailMotionTimerAction::kNone);
  static_assert(ResolveRailMotionTimerAction(
                    RailInPlaceMotionState::kPinningPending,
                    RailInPlaceMotionEvent::kUiSettledRail) ==
                RailMotionTimerAction::kNone);
  static_assert(ResolveRailMotionTimerAction(
                    RailInPlaceMotionState::kIdle,
                    RailInPlaceMotionEvent::kUiSettledPinned) ==
                RailMotionTimerAction::kStop);
  static_assert(ResolveRailMotionTimerAction(
                    RailInPlaceMotionState::kIdle,
                    RailInPlaceMotionEvent::kDisabled) ==
                RailMotionTimerAction::kStop);

  // S4 / P2-2: top toolbar forwards updateStatus ONLY when spansWindow is true.
  static_assert(ShouldForwardTopToolbarUpdateStatus(true));
  static_assert(!ShouldForwardTopToolbarUpdateStatus(false));

  // Sequence B: rapid reversal (pinned -> unpin -> immediate re-pin before
  // "rail" arrives -> late "rail" arrives -> "pinned" arrives).
  {
    auto st = StepRailInPlaceMotionState(RailInPlaceMotionState::kIdle,
                                         RailInPlaceMotionEvent::kStartUnpin);
    assert(st == RailInPlaceMotionState::kCollapsingToRail);
    st = StepRailInPlaceMotionState(st, RailInPlaceMotionEvent::kStartPin);
    assert(st == RailInPlaceMotionState::kPinningPending);
    // Late "rail" must NOT clear kPinningPending:
    st = StepRailInPlaceMotionState(
        st, RailMotionEventFromSettled(RailMotionPresentation::kRail));
    assert(st == RailInPlaceMotionState::kPinningPending);
    assert(ComputeRailInPlacePageInsetDip(true, 150, kRailW, kPinnedW, false,
                                          st) == kRailW);
    st = StepRailInPlaceMotionState(
        st, RailMotionEventFromSettled(RailMotionPresentation::kPinned));
    assert(st == RailInPlaceMotionState::kIdle);
    assert(ComputeRailInPlacePageInsetDip(true, 150, kRailW, kPinnedW, false,
                                          st) == kPinnedW);
  }

  // Sequence C: fail-open fallback for both kPinningPending and
  // kCollapsingToRail when UI drops `sidebarMotionSettled` or reloads.
  {
    auto st = StepRailInPlaceMotionState(RailInPlaceMotionState::kIdle,
                                         RailInPlaceMotionEvent::kStartPin);
    assert(st == RailInPlaceMotionState::kPinningPending);
    st = StepRailInPlaceMotionState(st,
                                    RailInPlaceMotionEvent::kFallbackTimeout);
    assert(st == RailInPlaceMotionState::kIdle);
    assert(ComputeRailInPlacePageInsetDip(true, 150, kRailW, kPinnedW, false,
                                          st) == kPinnedW);

    st = StepRailInPlaceMotionState(st, RailInPlaceMotionEvent::kEndHover);
    assert(st == RailInPlaceMotionState::kCollapsingToRail);
    assert(ComputeRailInPlaceRegionWidthDip(true, 52, kRailW, kPinnedW, true,
                                            false, st) == kPinnedW);
    st = StepRailInPlaceMotionState(st,
                                    RailInPlaceMotionEvent::kFallbackTimeout);
    assert(st == RailInPlaceMotionState::kIdle);
    assert(ComputeRailInPlaceRegionWidthDip(true, 52, kRailW, kPinnedW, true,
                                            false, st) == kRailW);
  }

  // Sequence D: reversal during pin (start pin -> immediately unpin -> stale
  // "pinned" arrives -> ignored; "hidden" settles collapse).
  {
    auto st = StepRailInPlaceMotionState(RailInPlaceMotionState::kIdle,
                                         RailInPlaceMotionEvent::kStartPin);
    st = StepRailInPlaceMotionState(st, RailInPlaceMotionEvent::kStartUnpin);
    assert(st == RailInPlaceMotionState::kCollapsingToRail);
    st = StepRailInPlaceMotionState(
        st, RailMotionEventFromSettled(RailMotionPresentation::kPinned));
    assert(st == RailInPlaceMotionState::kCollapsingToRail);
    st = StepRailInPlaceMotionState(
        st, RailMotionEventFromSettled(RailMotionPresentation::kHidden));
    assert(st == RailInPlaceMotionState::kIdle);
  }

  // Disabling rail-in-place mid-motion clears pending state.
  assert(StepRailInPlaceMotionState(RailInPlaceMotionState::kPinningPending,
                                    RailInPlaceMotionEvent::kDisabled) ==
         RailInPlaceMotionState::kIdle);
  assert(StepRailInPlaceMotionState(RailInPlaceMotionState::kCollapsingToRail,
                                    RailInPlaceMotionEvent::kDisabled) ==
         RailInPlaceMotionState::kIdle);

  // Inactive mode preserves legacy page inset unchanged.
  assert(ComputeRailInPlacePageInsetDip(
             false, /*default=*/150, kRailW, kPinnedW, false,
             RailInPlaceMotionState::kPinningPending) == 150);

  std::puts("RAIL_IN_PLACE_POLICY_OK");
  return 0;
}
