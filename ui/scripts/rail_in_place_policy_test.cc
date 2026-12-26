#include <cassert>
#include <cstdio>

#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_rail_in_place_policy.h"
#include "chrome/browser/ui/zan/zan_sidebar_resize_policy.h"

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
      const auto span =
          ComputeTopToolbarSpanAdjustment(active, false, 0, kPinnedW, 0);
      assert(span.outset_left_dip == 0 && span.shift_left_dip == 0);
      assert(ComputeRailInPlaceSidebarTopDip(active, 0, kToolbarH, 0) == 0);
      assert(RailInPlaceTopExclusionDip(active, /*is_mac=*/true) == 44);
      assert(RailInPlaceTopExclusionDip(active, /*is_mac=*/false) == 80);
      assert(ResolveSidebarPresentation(active, /*collapsed=*/true,
                                        /*flyout=*/false,
                                        /*rail=*/false) == "pinned");
      assert(ComputeRailInPlaceTrailingSeamInsetDip(active, 13, kHandleW, 8) ==
             13);
    } else {
      ++active_count;
      // Active: toolbar spans full window even when sidebar is pinned (240pt)
      // or when a sidebar panel pushes the page aside (sidebar_push_dip=300).
      const auto pinned_span =
          ComputeTopToolbarSpanAdjustment(active, false, 0, kPinnedW, 0);
      assert((kWindowWidth - kPinnedW) + pinned_span.outset_left_dip ==
             kWindowWidth);
      assert(pinned_span.outset_right_dip == 0 && pinned_span.shift_left_dip == 0);
      const auto push_span =
          ComputeTopToolbarSpanAdjustment(active, false, 0, kPinnedW, 300);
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
      // Active: `trailingSeamInset` is invariant across all presentations
      // (rail, floating, animating, pinned, hidden) and equals mainline's
      // docked trailing seam (`ComputeDockedSidebarTrailingSeamDip`).
      assert(ComputeRailInPlaceTrailingSeamInsetDip(active, 0, kHandleW, 8) ==
             ComputeDockedSidebarTrailingSeamDip(kHandleW, 8));
      assert(ComputeRailInPlaceTrailingSeamInsetDip(active, 13, kHandleW, 8) ==
             9);
      assert(ComputeRailInPlaceTrailingSeamInsetDip(active, 13, kHandleW, 0) ==
             0);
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
        /*rail_in_place_active=*/true, /*right_side_active=*/false, region_w,
        kRegionH, kHandleW, /*is_member=*/false, legacy_hidden);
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
        false, false, 250, kRegionH, kHandleW, false, legacy_hover);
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
        true, false, rw, kRegionH, /*handle_w=*/0, false, SidebarShellLayout{});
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
  static_assert(kRailPinFallbackTimeoutMs == 550);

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

  // 4 DIP resting gap parity & three-state invariant surface width:
  // floating card == pinning animation == settled pinned == collapsing-to-rail
  // == snapshot `sidebarExpandedWidth`, and settled right edge matches
  // mainline `seam_claimed` exactly (244 DIP surface + 4 DIP gap = 248 DIP).
  {
    constexpr int kUserW = 240;
    constexpr int kRestingGap = 8;
    constexpr int kH = 720;
    constexpr int kBaseHandle = 5;
    constexpr int kDockedHandle =
        ComputeDockedSidebarHandleWidthDip(kBaseHandle, kRestingGap);
    static_assert(kDockedHandle == 4);
    static_assert(ComputeRailInPlaceExpandedSurfaceWidthDip(
                      true, /*laid_out=*/0, kUserW, kBaseHandle, kRestingGap) ==
                  244);
    static_assert(ComputeRailInPlaceExpandedSurfaceWidthDip(
                      true, /*laid_out=*/210, kUserW, kBaseHandle,
                      kRestingGap) == 210);
    static_assert(ComputeRailInPlaceExpandedSurfaceWidthDip(
                      true, /*laid_out=*/0, kUserW, kBaseHandle, 0) == 235);
    static_assert(ComputeRailInPlaceExpandedSurfaceWidthDip(
                      false, /*laid_out=*/210, kUserW, kBaseHandle,
                      kRestingGap) == 240);

    // Mainline `seam_claimed` settled pinned layout (240 + 8 gap, 4 DIP handle)
    const SidebarShellLayout mainline_pinned = ComputeSidebarShellLayout(
        kUserW + kRestingGap, kH, /*top_y=*/0, kDockedHandle,
        kUserW + kRestingGap, 6, false, false, false, false, 0, 0, 0);
    assert(mainline_pinned.visible && mainline_pinned.x == 0 &&
           mainline_pinned.w == 244);

    for (const int resting_gap : {kRestingGap, 0}) {
      const int expanded_region_w = kUserW + resting_gap;
      const int expected_handle =
          ComputeDockedSidebarHandleWidthDip(kBaseHandle, resting_gap);
      const int expected_surface = expanded_region_w - expected_handle;
      const int expected_seam =
          ComputeDockedSidebarTrailingSeamDip(kBaseHandle, resting_gap);
      const int snap_fallback = ComputeRailInPlaceExpandedSurfaceWidthDip(
          true, 0, kUserW, kBaseHandle, resting_gap);
      assert(snap_fallback == expected_surface);

      const auto surface_layout = [&](bool collapsed, bool hover,
                                      RailInPlaceMotionState ms) {
        const bool resting_rail =
            collapsed && !hover && ms == RailInPlaceMotionState::kIdle;
        const bool animating = ms != RailInPlaceMotionState::kIdle;
        const int rw = ComputeRailInPlaceRegionWidthDip(
            true, 52, kRailW, expanded_region_w, collapsed, hover, ms);
        const int hw = ComputeRailInPlaceHandleWidthDip(
            true, resting_rail, animating, /*legacy=*/0, kBaseHandle,
            resting_gap);
        assert(ShouldShowRailInPlaceResizeArea(true, resting_rail, animating,
                                               hw) ==
               (!resting_rail && !animating && hw > 0));
        // Invariant across rail, floating, pinning, pinned, collapsing, hidden:
        assert(ComputeRailInPlaceTrailingSeamInsetDip(
                   true, /*default=*/0, kBaseHandle, resting_gap) ==
               expected_seam);
        assert(ComputeRailInPlaceTrailingSeamInsetDip(
                   true, /*default=*/13, kBaseHandle, resting_gap) ==
               expected_seam);
        return ComputeRailInPlaceShellLayout(true, false, rw, kH, hw, false,
                                             SidebarShellLayout{});
      };

      const auto l_rail =
          surface_layout(true, false, RailInPlaceMotionState::kIdle);
      const auto l_floating =
          surface_layout(true, true, RailInPlaceMotionState::kIdle);
      const auto l_pinning = surface_layout(
          false, false, RailInPlaceMotionState::kPinningPending);
      const auto l_pinned =
          surface_layout(false, false, RailInPlaceMotionState::kIdle);
      const auto l_collapsing = surface_layout(
          true, false, RailInPlaceMotionState::kCollapsingToRail);
      assert(l_rail.w == kRailW);
      assert(l_floating.w == expected_surface);
      assert(l_floating.w == l_pinning.w);
      assert(l_pinning.w == l_pinned.w);
      assert(l_pinned.w == l_collapsing.w);
      assert(l_pinned.w == snap_fallback);
      assert(ComputeRailInPlaceExpandedSurfaceWidthDip(
                 true, l_pinned.w, kUserW, kBaseHandle, resting_gap) ==
             l_pinned.w);
      if (resting_gap == kRestingGap) {
        // Settled right edge and trailingSeamInset match mainline `seam_claimed`
        // pixel-for-pixel (244 DIP surface, 9 DIP trailing seam, 4 DIP gap).
        assert(l_pinned.x + l_pinned.w ==
               mainline_pinned.x + mainline_pinned.w);
        assert(expanded_region_w - (l_pinned.x + l_pinned.w) == 4);
        assert(expected_seam == 9);
      }
    }
    // Inactive path preserves legacy handle width unchanged.
    static_assert(
        ComputeRailInPlaceHandleWidthDip(false, true, false, 4, 5, 8) == 4);
  }

  // P2-1: Floating drag origin uses stored uncollapsed width when active
  // (no -6 DIP start jump); inactive preserves legacy `shell_w + handle - 6`.
  static_assert(ComputeFloatingDragOriginDip(true, 300, 296, 5) == 300);
  static_assert(ComputeFloatingDragOriginDip(false, 300, 296, 5) == 295);

  // Docked gap eligibility: hovering blocks claiming the live gap for every
  // user (E6 trunk guard), while `ignore_hover = true` preserves the resting
  // gap so rail-in-place hover cards match settled pinned width.
  static_assert(
      !IsDockedGapEligibleForLayout(/*settled=*/true, /*hover=*/true,
                                    /*ignore_hover=*/false));
  static_assert(
      IsDockedGapEligibleForLayout(/*settled=*/true, /*hover=*/true,
                                   /*ignore_hover=*/true));
  static_assert(
      IsDockedGapEligibleForLayout(/*settled=*/true, /*hover=*/false,
                                   /*ignore_hover=*/false));
  static_assert(
      !IsDockedGapEligibleForLayout(/*settled=*/false, /*hover=*/false,
                                    /*ignore_hover=*/true));

  // W3: IsRailInPlaceExpandedSettled must stay false while kPinningPending so
  // the 8 DIP frame gap is claimed only once UI settles.
  static_assert(!IsRailInPlaceExpandedSettled(
      true, /*is_expanded=*/true, /*has_motion=*/false,
      RailInPlaceMotionState::kPinningPending));
  static_assert(IsRailInPlaceExpandedSettled(
      true, /*is_expanded=*/true, /*has_motion=*/false,
      RailInPlaceMotionState::kIdle));
  static_assert(!IsRailInPlaceExpandedSettled(
      true, /*is_expanded=*/false, /*has_motion=*/false,
      RailInPlaceMotionState::kIdle));
  static_assert(!IsRailInPlaceExpandedSettled(
      true, /*is_expanded=*/true, /*has_motion=*/true,
      RailInPlaceMotionState::kIdle));
  static_assert(IsRailInPlaceExpandedSettled(
      false, /*is_expanded=*/true, /*has_motion=*/false,
      RailInPlaceMotionState::kPinningPending));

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

  // PR 2b: Right-side sidebar placement, dev-switch gating, unified predicate
  // (Fable P1-1), right-side push clamp (P1-2), RTL XOR (P2-4), and resize gap
  // grip mirroring (P2-5).
  static_assert(IsSidebarSideName("left"));
  static_assert(IsSidebarSideName("right"));
  static_assert(!IsSidebarSideName("top"));
  static_assert(ParseSidebarSide("right") == SidebarSide::kRight);
  static_assert(ParseSidebarSide("left") == SidebarSide::kLeft);
  static_assert(ParseSidebarSide("") == SidebarSide::kLeft);
  static_assert(SidebarSideName(SidebarSide::kLeft) == "left");
  static_assert(SidebarSideName(SidebarSide::kRight) == "right");

  // Dev-switch gating (Fable P2-2): inactive users never accept setSidebarSide,
  // never force top toolbar visible, and never activate right-side.
  static_assert(!ShouldAcceptSetSidebarSide(/*host_enabled=*/false, "right"));
  static_assert(!ShouldAcceptSetSidebarSide(/*host_enabled=*/false, "left"));
  static_assert(ShouldAcceptSetSidebarSide(/*host_enabled=*/true, "right"));
  static_assert(ShouldAcceptSetSidebarSide(/*host_enabled=*/true, "left"));
  static_assert(!ShouldAcceptSetSidebarSide(/*host_enabled=*/true, "invalid"));
  static_assert(!IsEffectiveTopToolbarVisible(/*pref=*/false, /*cap=*/false,
                                              /*right=*/true));
  static_assert(IsEffectiveTopToolbarVisible(/*pref=*/false, /*cap=*/true,
                                             /*right=*/true));
  static_assert(!IsEffectiveTopToolbarVisible(/*pref=*/false, /*cap=*/true,
                                              /*right=*/false));
  static_assert(IsEffectiveTopToolbarVisible(/*pref=*/true, /*cap=*/false,
                                             /*right=*/false));

  // P1-1: Single unified predicate `IsRightSideActive` requires rail-in-place
  // active (so fullscreen, dev-switch-off, missing UI cap, hidden toolbar, or
  // member browser cleanly fall back to left everywhere with zero split-brain).
  static_assert(!IsRightSideActive(
      IsRailInPlaceActive(true, true, true, false, /*is_fullscreen=*/true, true,
                          true, false, /*right=*/true),
      true));
  static_assert(!IsRightSideActive(
      IsRailInPlaceActive(/*host=*/false, true, true, false, false, true, true,
                          false, /*right=*/true),
      true));
  // R5: missing UI cap with right-side preferred -> false.
  static_assert(!IsRightSideActive(
      IsRailInPlaceActive(true, true, true, false, false, /*ui_capable=*/false,
                          true, false, /*right=*/true),
      true));
  // R6: native top toolbar inactive with right-side preferred -> false.
  static_assert(!IsRightSideActive(
      IsRailInPlaceActive(true, true, true, false, false, true,
                          /*native_top_toolbar_active=*/false, false,
                          /*right=*/true),
      true));
  // R7: member (Little Zan) window with right-side preferred -> false.
  static_assert(!IsRightSideActive(
      IsRailInPlaceActive(true, true, true, /*is_member_browser=*/true, false,
                          true, true, false, /*right=*/true),
      true));
  static_assert(IsRightSideActive(
      IsRailInPlaceActive(true, true, true, false, false, true, true,
                          /*collapsed_rail_pref=*/false, /*right=*/true),
      true));

  // P1-2: Right-side Library push clamped to 0 (narrow Library inside 244 DIP
  // card); left preserves push.
  static_assert(ComputeRailInPlaceSidebarPushDip(/*right=*/true, 176) == 0);
  static_assert(ComputeRailInPlaceSidebarPushDip(/*right=*/false, 176) == 176);
  static_assert(ComputeRailInPlaceSidebarPushDip(/*right=*/false, -10) == 0);

  // Right-edge 0-DIP hover trigger top exclusion avoids the top toolbar band
  // (Windows close button / macOS top-right toolbar controls).
  static_assert(ComputeLeadingEdgeTriggerTopExclusionDip(false, 40) == 0);
  static_assert(ComputeLeadingEdgeTriggerTopExclusionDip(true, 40) == 40);
  static_assert(ComputeLeadingEdgeTriggerTopExclusionDip(true, 0) == 0);
  static_assert(ComputeLeadingEdgeTriggerTopExclusionDip(true, -8) == 0);
  assert(!IsPointInLeadingEdgeTrigger(1276, 15, 1280, 800, false,
                                      /*is_rtl=*/true, false, false, false,
                                      /*top_exclusion_dip=*/40));
  assert(!IsPointInLeadingEdgeTrigger(1276, 39, 1280, 800, false,
                                      /*is_rtl=*/true, false, false, false,
                                      /*top_exclusion_dip=*/40));
  assert(IsPointInLeadingEdgeTrigger(1276, 40, 1280, 800, false,
                                     /*is_rtl=*/true, false, false, false,
                                     /*top_exclusion_dip=*/40));
  assert(!IsLeadingEdgeExitReveal(1282, 20, 1280, 800, false, /*is_rtl=*/true,
                                  false, /*top_exclusion_dip=*/40));
  assert(IsLeadingEdgeExitReveal(1282, 40, 1280, 800, false, /*is_rtl=*/true,
                                 false, /*top_exclusion_dip=*/40));

  // P2-4: RTL XOR (`right_side_active != is_rtl`).
  static_assert(!IsSidebarOnVisualRightEdge(false, false));
  static_assert(IsSidebarOnVisualRightEdge(true, false));
  static_assert(IsSidebarOnVisualRightEdge(false, true));
  static_assert(!IsSidebarOnVisualRightEdge(true, true));

  // Right-side layout mirror: region x (including non-zero client_x R19),
  // shell x/w, handle x, resize delta, toolbar right outset, and P2-5 gap grip.
  static_assert(ComputeRailInPlaceRegionXDip(false, 0, 1280, 248) == 0);
  static_assert(ComputeRailInPlaceRegionXDip(true, 0, 1280, 248) == 1032);
  static_assert(ComputeRailInPlaceRegionXDip(true, 20, 1280, 248) == 1052);
  static_assert(ComputeRailInPlaceRegionXDip(false, 20, 1280, 248) == 20);
  static_assert(ComputeRailInPlaceRegionXDip(true, 0, 1280, 52) == 1228);
  static_assert(ComputeRailInPlaceRegionXDip(true, 0, 1280, 0) == 1280);
  {
    const auto right_shell = ComputeRailInPlaceShellLayout(
        true, /*right=*/true, 248, 720, 4, false, SidebarShellLayout{});
    assert(right_shell.visible && right_shell.x == 4 && right_shell.y == 0 &&
           right_shell.w == 244 && right_shell.h == 720);
    assert(ComputeRailInPlaceResizeAreaXDip(true, right_shell.x,
                                            right_shell.w) == 0);
    assert(ComputeRailInPlaceResizeAreaXDip(false, 0, 244) == 244);
    assert(ComputeSidebarResizeTargetWidthDip(false, 240, 60) == 300);
    assert(ComputeSidebarResizeTargetWidthDip(true, 240, -60) == 300);
    assert(ComputeSidebarResizeTargetWidthDip(true, 240, 40) == 200);
    const auto right_span =
        ComputeTopToolbarSpanAdjustment(true, /*right=*/true, 0, 248, 0);
    assert(right_span.outset_left_dip == 0 &&
           right_span.outset_right_dip == 248 &&
           right_span.shift_left_dip == 0);
    // P2-5: right-side LTR (`trailing_side != is_rtl` == true): gap at
    // [1024,1032) touches strip at [1032,1036).
    assert(IsSidebarResizeGapDocked(1032, 1036, 1024, 1032,
                                    IsSidebarOnVisualRightEdge(true, false)));
    assert(!IsSidebarResizeGapDocked(1032, 1036, 0, 8,
                                     IsSidebarOnVisualRightEdge(true, false)));
  }

  std::puts("RAIL_IN_PLACE_POLICY_OK");
  return 0;
}
