#include <cassert>
#include <cstdio>
#include <algorithm>
#include <string_view>

#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_rail_in_place_policy.h"
#include "chrome/browser/ui/zan/zan_sidebar_resize_policy.h"
#include "chrome/browser/ui/zan/zan_window_min_size_policy.h"

namespace {

using namespace zan;

const char* MotionStateName(RailInPlaceMotionState s) {
  switch (s) {
    case RailInPlaceMotionState::kIdle:
      return "idle";
    case RailInPlaceMotionState::kPinningPending:
      return "pinning_pending";
    case RailInPlaceMotionState::kUnpinningPending:
      return "unpinning_pending";
    case RailInPlaceMotionState::kCollapsingToRail:
      return "collapsing_to_rail";
  }
  return "idle";
}

const char* TimerActionName(RailMotionTimerAction a) {
  switch (a) {
    case RailMotionTimerAction::kNone:
      return "none";
    case RailMotionTimerAction::kStart:
      return "start";
    case RailMotionTimerAction::kStop:
      return "stop";
  }
  return "none";
}


// Replay the policy at snapshot boundaries. The host can publish a new intent
// before the surface is resized, so keep the last committed geometry separate.
struct Sequence {
  bool right = false;
  bool split = false;
  int window = 1280;
  int exclusion = 0;

  bool collapsed = true;
  bool hover = false;
  bool collapsed_rail_active = false;
  bool flyout_layout_active = false;
  RailInPlaceMotionState motion = RailInPlaceMotionState::kIdle;
  int region = 0;
  int shadow = 0;
  int gap = 0;
  int inset = 0;
  int card = 0;
  SidebarShellLayout surface{};

  static constexpr int kPreferred = 240;
  static constexpr int kHandle = 5;
  static constexpr int kHeight = 780;

  void Begin(const char* name) {
    std::printf("    {\"name\":\"%s\",\"windowWidth\":%d,\"toolbarExclusion\":%d,"
                "\"split\":%s,\"steps\":[\n", name, window, exclusion,
                split ? "true" : "false");
    Snapshot(collapsed ? "rest_rail" : "pinned_rest", {});
  }

  void Snapshot(const char* step, RailMotionTimerDecision timer,
                bool before_layout = false) {
    const int resting_gap = ComputeDockedSidebarClaimedGapDip(
        true, false, true, false, false);
    // Integer device scale: GetVerticalTabStripContentOverlap() == 0.
    const bool rail = collapsed && !hover;
    const bool moving = motion != RailInPlaceMotionState::kIdle;
    const int handle = ComputeRailInPlaceHandleWidthDip(
        true, rail, moving, 0, kHandle, resting_gap);
    if (!before_layout) {
      const int budget = SidebarWidthBudget(
          window, WindowContentMinimumWidth(split, 200, 500),
          TopToolbarMinimumWidth(true), exclusion);
      const int allocated = std::clamp(budget, kZanSidebarUncollapsedMinWidthDip,
                                       kPreferred);
      const bool settled = IsRailInPlaceExpandedSettled(
          true, !collapsed, false, motion);
      gap = ComputeDockedSidebarClaimedGapDip(
          true, false, IsDockedGapEligibleForLayout(settled, hover, false),
          false, false);

      region = ComputeRailInPlaceRegionWidthDip(
          true, 0, kCollapsedIconRailWidthDip, allocated + resting_gap,
          collapsed, hover, motion);
      const auto next_surface = ComputeRailInPlaceShellLayout(
          true, right, region, kHeight, handle, false, {});
      // Each changed setter pushes a snapshot synchronously. Preserve the
      // previous shell bounds through all four setters, just like 0004.
      auto publish = [&](const char* name) {
        if (surface.w) {
          Snapshot(name, timer, true);
          timer = {};
          std::printf(",\n");
        }
      };
      const int next_shadow = ComputeRailInPlaceShadowRoomDip(true, hover, motion);
      if (shadow != next_shadow) {
        shadow = next_shadow;
        if (motion == RailInPlaceMotionState::kPinningPending)
          publish("pin_shadow");
        else if (motion == RailInPlaceMotionState::kUnpinningPending)
          publish("unpin_pre_layout");
        else
          publish("shadow_changed");
      }
      if (collapsed_rail_active != rail) {
        collapsed_rail_active = rail;
        publish(!collapsed ? "pin_pre_layout" : "rail_changed");
      }
      if (flyout_layout_active != hover) {
        flyout_layout_active = hover;
        publish("flyout_changed");
      }
      if (!rail || moving) {
        const int next_card = std::max(1, next_surface.w - shadow);
        if (next_card != card) {
          card = next_card;
          publish("expanded_width");
        }
      }
      surface = next_surface;
      // Layout inset before the page's own frame padding.
      inset = ComputeRailInPlacePageInsetDip(
          true, 0, kCollapsedIconRailWidthDip, allocated + gap, collapsed, motion);
    }
    const auto presentation = ResolveSidebarPresentation(
        true, collapsed, flyout_layout_active,
        collapsed_rail_active || ShouldInferCollapsedRailPresentation(
            true, collapsed, flyout_layout_active, kCollapsedIconRailWidthDip));
    const int expanded = ComputeRailInPlaceExpandedSurfaceWidthDip(
        true, card, kPreferred, kHandle, resting_gap);
    const int origin = ComputeRailInPlaceRegionXDip(right, 0, window, region);
    std::printf(
        "      {\"step\":\"%s\",\"substep\":\"%s\","
        "\"motionState\":\"%s\",\"isCollapsed\":%s,\"isExpandedOnHover\":%s,"
        "\"sidebarPresentation\":\"%.*s\",\"sidebarDocking\":%s,"
        "\"sidebarSide\":\"%s\",\"sidebarExpandedWidth\":%d,"
        "\"trailingSeamInset\":%d,\"shadowRoom\":%d,"
        "\"regionWidthDip\":%d,\"surfaceX\":%d,\"surfaceY\":%d,"
        "\"surfaceWidthDip\":%d,\"surfaceHeightDip\":%d,"
        "\"sidebarOriginX\":%d,\"sidebarOriginY\":%d,"
        "\"resizeHandleX\":%d,\"resizeHandleVisible\":%s,"
        "\"claimedGapDip\":%d,\"pageInsetDip\":%d,"
        "\"timerAction\":\"%s\",\"timerTimeoutMs\":%d}",
        step, before_layout ? "pre_layout" : "layout", MotionStateName(motion),
        collapsed ? "true" : "false", hover ? "true" : "false",
        static_cast<int>(presentation.size()), presentation.data(),
        IsRailInPlaceSidebarDocking(true, false, motion) ? "true" : "false",
        right ? "right" : "left", expanded,
        ComputeRailInPlaceTrailingSeamInsetDip(true, 0, kHandle, resting_gap),
        shadow, region, surface.x, surface.y, surface.w, surface.h,
        origin + surface.x, kTopToolbarHeight + surface.y,
        ComputeRailInPlaceResizeAreaXDip(right, surface.x, surface.w, shadow),
        ShouldShowRailInPlaceResizeArea(true, rail || collapsed_rail_active,
                                         moving, handle) ? "true" : "false",
        gap, inset, TimerActionName(timer.action), timer.timeout_ms);
  }

  void Emit(const char* name, RailInPlaceMotionEvent event) {
    const auto prev = motion;
    motion = StepRailInPlaceMotionState(prev, event);
    std::printf(",\n");
    Snapshot(name, ResolveRailMotionTimerDecision(prev, motion, event));
  }

  void Hover() {
    hover = true;
    Emit("hover_enter", RailInPlaceMotionEvent::kStartHover);
  }

  void Pin(bool from_hover) {
    using enum RailInPlaceMotionEvent;
    if (from_hover)
      Hover();
    // RequestCollapse publishes the controller change before starting motion.
    // The shell's presentation flags still belong to the previous layout.
    collapsed = hover = false;
    std::printf(",\n");
    Snapshot("pin_requested", {}, true);
    Emit(from_hover ? "pin_from_hover" : "pin_layout", kStartPin);
    Emit("pin_settled", kUiSettledPinned);
  }

  void Unpin(bool timeout = false) {
    using enum RailInPlaceMotionEvent;
    collapsed = true;
    std::printf(",\n");
    Snapshot("unpin_requested", {}, true);
    Emit("unpin_pending", kStartUnpin);
    if (timeout) {
      Emit("unpin_timeout", kFallbackTimeout);
      Emit("collapse_timeout", kFallbackTimeout);
    } else {
      Emit("unpin_docking", kUiSettledDocking);
      Emit("unpin_settled", kUiSettledRail);
    }
  }
};

void DumpRailInPlaceSequenceFixture() {
  std::printf("{\n  \"schemaVersion\":1,\n"
              "  \"constants\":{\"toolbarHeight\":%d,\"regionHeight\":%d,"
              "\"collapsedWidth\":%d,\"preferredWidth\":%d,\"handleWidth\":%d,"
              "\"shadowRoomDip\":%d,\"pinFallbackTimeoutMs\":%d,"
              "\"unpinReadyTimeoutMs\":%d},\n  \"sequences\":[\n",
              kTopToolbarHeight, Sequence::kHeight, kCollapsedIconRailWidthDip,
              Sequence::kPreferred, Sequence::kHandle, kRailInPlaceShadowRoomDip,
              kRailPinFallbackTimeoutMs, kRailUnpinReadyTimeoutMs);
  bool first = true;
  auto run = [&](const char* name, Sequence seq, auto actions) {
    if (!first)
      std::printf(",\n");
    first = false;
    seq.Begin(name);
    actions(seq);
    std::printf("\n    ]}");
  };
  auto hover_pin = [](Sequence& seq) {
    seq.Pin(true);
    seq.Unpin();
  };
  auto direct = [](Sequence& seq) { seq.Pin(false); };
  auto split = [](Sequence& seq) {
    seq.Pin(false);
    seq.Unpin();
  };
  run("left_hover_pin_unpin", {}, hover_pin);
  run("left_rest_direct_pin", {}, direct);
  run("left_hover_exit", {}, [](Sequence& seq) {
    using enum RailInPlaceMotionEvent;
    seq.Hover();
    seq.hover = false;
    seq.Emit("hover_exit", kEndHover);
    seq.Emit("hover_exit_docking", kUiSettledDocking);
    seq.Emit("hover_exit_settled", kUiSettledRail);
  });
  run("left_unpin_timeout_failopen", {.collapsed = false},
      [](Sequence& seq) { seq.Unpin(true); });
  run("left_split_view_pin_unpin", {.split = true}, split);
  run("right_hover_pin_unpin", {.right = true}, hover_pin);
  run("right_rest_direct_pin", {.right = true}, direct);
  run("right_split_view_pin_unpin", {.right = true, .split = true}, split);
  run("narrow_direct_pin", {.window = 360}, direct);
  run("narrow_direct_pin_with_exclusion", {.window = 360, .exclusion = 78}, direct);
  std::printf("\n  ]\n}\n");
}

}  // namespace

int main(int argc, char** argv) {
  if (argc >= 2 && std::string_view(argv[1]) == "--dump-fixture") {
    DumpRailInPlaceSequenceFixture();
    return 0;
  }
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

  // Hover start / mid / settled: region=240+40 shadow room, surface visible at x=0, w=235+40.
  {
    const int rw = ComputeRailInPlaceRegionWidthDip(
        true, 52, kRailW, kPinnedW, /*collapsed=*/true, /*hover=*/true,
        RailInPlaceMotionState::kIdle);
    assert(rw == kPinnedW + kRailInPlaceShadowRoomDip);
    check_active_layout(rw, kPinnedW - kHandleW + kRailInPlaceShadowRoomDip);
  }

  // Pin from rail (start / mid): region=240+40 shadow room, surface visible at
  // x=0, w=235+40, page stays at 52 until UI settles "pinned".
  {
    const auto st = StepRailInPlaceMotionState(
        RailInPlaceMotionState::kIdle, RailInPlaceMotionEvent::kStartPin);
    assert(st == RailInPlaceMotionState::kPinningPending);
    const int rw = ComputeRailInPlaceRegionWidthDip(
        true, 52, kRailW, kPinnedW, /*collapsed=*/false, /*hover=*/false, st);
    assert(rw == kPinnedW + kRailInPlaceShadowRoomDip);
    check_active_layout(rw, kPinnedW - kHandleW + kRailInPlaceShadowRoomDip);
    assert(ComputeRailInPlacePageInsetDip(true, 150, kRailW, kPinnedW,
                                          /*collapsed=*/false, st) == kRailW);
  }

  // Unpin start (kUnpinningPending -> kCollapsingToRail -> kIdle):
  // On kStartUnpin, page stays at exact expanded inset (holding 8 DIP gap)
  // while sidebarDocking=true and surface holds 240+40 shadow room; once UI
  // sends "docking" (after opaque frame commits), state moves to
  // kCollapsingToRail and page switches to 52; then "rail" finishes to kIdle.
  {
    const auto st = StepRailInPlaceMotionState(
        RailInPlaceMotionState::kIdle, RailInPlaceMotionEvent::kStartUnpin);
    assert(st == RailInPlaceMotionState::kUnpinningPending);
    const int rw = ComputeRailInPlaceRegionWidthDip(
        true, 52, kRailW, kPinnedW, /*collapsed=*/true, /*hover=*/false, st);
    assert(rw == kPinnedW + kRailInPlaceShadowRoomDip);
    check_active_layout(rw, kPinnedW - kHandleW + kRailInPlaceShadowRoomDip);
    assert(ComputeRailInPlacePageInsetDip(true, 150, kRailW, kPinnedW,
                                          /*collapsed=*/true, st) == kPinnedW);
    const auto collapsing = StepRailInPlaceMotionState(
        st, RailInPlaceMotionEvent::kUiSettledDocking);
    assert(collapsing == RailInPlaceMotionState::kCollapsingToRail);
    assert(ComputeRailInPlacePageInsetDip(true, 150, kRailW, kPinnedW,
                                          /*collapsed=*/true,
                                          collapsing) == kRailW);
    const auto settled = StepRailInPlaceMotionState(
        collapsing, RailInPlaceMotionEvent::kUiSettledRail);
    assert(settled == RailInPlaceMotionState::kIdle);
    assert(ComputeRailInPlaceRegionWidthDip(true, 52, kRailW, kPinnedW, true,
                                            false, settled) == kRailW);
  }

  // 4. Five-value `sidebarMotionSettled` parser & state machine sequences:
  static_assert(ParseSidebarMotionSettledPresentation("rail") ==
                RailMotionPresentation::kRail);
  static_assert(ParseSidebarMotionSettledPresentation("floating") ==
                RailMotionPresentation::kFloating);
  static_assert(ParseSidebarMotionSettledPresentation("pinned") ==
                RailMotionPresentation::kPinned);
  static_assert(ParseSidebarMotionSettledPresentation("hidden") ==
                RailMotionPresentation::kHidden);
  static_assert(ParseSidebarMotionSettledPresentation("docking") ==
                RailMotionPresentation::kDocking);
  static_assert(!ParseSidebarMotionSettledPresentation(""));
  static_assert(!ParseSidebarMotionSettledPresentation("wide"));
  static_assert(kRailPinFallbackTimeoutMs == 550);
  static_assert(kRailUnpinReadyTimeoutMs == 120);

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
      // Floating, pinning, and collapsing expand by +40 DIP shadow room while
      // keeping the card width (`w - shadow_room`) identical to settled pinned.
      assert(l_floating.w == expected_surface + kRailInPlaceShadowRoomDip);
      assert(l_floating.w == l_pinning.w);
      assert(l_pinning.w == l_collapsing.w);
      assert(l_pinned.w == expected_surface);
      assert(l_floating.w - kRailInPlaceShadowRoomDip == l_pinned.w);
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
  // "docking"/"rail" arrives -> late "rail" arrives -> "pinned" arrives).
  {
    auto st = StepRailInPlaceMotionState(RailInPlaceMotionState::kIdle,
                                         RailInPlaceMotionEvent::kStartUnpin);
    assert(st == RailInPlaceMotionState::kUnpinningPending);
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
                                            false, st) ==
           kPinnedW + kRailInPlaceShadowRoomDip);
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
    assert(st == RailInPlaceMotionState::kUnpinningPending);
    st = StepRailInPlaceMotionState(
        st, RailMotionEventFromSettled(RailMotionPresentation::kPinned));
    assert(st == RailInPlaceMotionState::kUnpinningPending);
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

  // During fullscreen collapse, trim the handle before mirroring the card.
  for (int width : {5, 52, 240}) {
    constexpr int handle = 5;
    auto sliding = ComputeSidebarShellLayout(
        width, 800, 0, 0, 240, 6, false, false, true, false, 0, 0);
    const int seam = ComputeSlidingSidebarSeamDip(
        ComputeDockedSidebarTrailingSeamDip(handle, 0), 1.0, 0, sliding.x);
    sliding.w += seam - handle;
    sliding.visible &= sliding.x + sliding.w > 0;
    const auto right = ComputeRailInPlaceShellLayout(
        false, true, width, 800, handle, false, sliding);
    assert(right.visible == (width > handle));
    if (right.visible)
      assert(right.x == 5 && right.w == 235);
  }

  // Only a browser fullscreen flyout may retain the edge without a toolbar.
  for (bool right : {false, true}) {
    for (bool rtl : {false, true}) {
      const bool edge = IsRightSideActive(false, right, true);
      assert(edge == right && IsRightSideActive(true, right) == edge);
      assert(!IsRightSideActive(false, right, false));
      const bool visual_right = IsSidebarOnVisualRightEdge(edge, rtl);
      for (int x : {0, 1279}) {
        assert(IsPointInLeadingEdgeTrigger(x, 400, 1280, 800, false,
                                           visual_right, true, false, true) ==
               ((x == 1279) == (right != rtl)));
      }
      for (int width : {0, 6, 52, 135, 254}) {
        const auto left = ComputeSidebarShellLayout(
            width, 800, 0, 5, 240, 6, false, true, true, false, 12, 12, 8);
        const auto card = ComputeRailInPlaceShellLayout(
            false, edge, width, 800, 5, false, left);
        assert(card.visible == left.visible && card.w == left.w &&
               card.y == left.y && card.h == left.h);
        if (card.visible) {
          assert(card.x == (right ? 5 : left.x));
          const int region = ComputeRailInPlaceRegionXDip(edge, 0, 1280, width);
          assert(region == (right ? 1280 - width : 0));
        }
      }
    }
  }
  // Hidden fullscreen and unavailable windowed hosts fall back to left.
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

  // PR 3: +40 DIP shadow room, click-through card hit band, keep-alive
  // trimming, host shadow suppression, and `sidebarDocking` parity.
  static_assert(kRailInPlaceShadowRoomDip == 40);
  // Inactive: shadowRoom always 0, sidebarDocking preserves legacy, host
  // shadow not suppressed.
  static_assert(ComputeRailInPlaceShadowRoomDip(
                    false, true, RailInPlaceMotionState::kPinningPending) == 0);
  static_assert(IsRailInPlaceSidebarDocking(
                    false, true, RailInPlaceMotionState::kIdle));
  static_assert(!IsRailInPlaceSidebarDocking(
                    false, false, RailInPlaceMotionState::kPinningPending));
  static_assert(!ShouldSuppressHostFlyoutShadow(false));
  static_assert(ShouldSuppressHostFlyoutShadow(true));

  // Active `shadowRoom` across all 6 states:
  static_assert(ComputeRailInPlaceShadowRoomDip(
                    true, false, RailInPlaceMotionState::kIdle) == 0);
  static_assert(ComputeRailInPlaceShadowRoomDip(
                    true, true, RailInPlaceMotionState::kIdle) == 40);
  static_assert(ComputeRailInPlaceShadowRoomDip(
                    true, false, RailInPlaceMotionState::kPinningPending) ==
                40);
  static_assert(ComputeRailInPlaceShadowRoomDip(
                    true, false, RailInPlaceMotionState::kCollapsingToRail) ==
                40);

  // Active `sidebarDocking` across all 6 states:
  // - kIdle (resting rail, hidden, hover, settled pinned): false
  // - kPinningPending (pin animation while page still at 60): true
  // - kCollapsingToRail (unpin / hover-exit while page already at 60): true
  static_assert(!IsRailInPlaceSidebarDocking(
                    true, true, RailInPlaceMotionState::kIdle));
  static_assert(IsRailInPlaceSidebarDocking(
                    true, false, RailInPlaceMotionState::kPinningPending));
  static_assert(IsRailInPlaceSidebarDocking(
                    true, false, RailInPlaceMotionState::kCollapsingToRail));

  // Left & right card window-rect and handle window-rect invariance with
  // shadowRoom = 40 vs 0 (client_w = 1280, uncollapsed = 240, resting_gap = 8,
  // handle = 4):
  {
    constexpr int kClientW = 1280;
    constexpr int kExpandedW = 248;  // 240 + 8
    constexpr int kHandle = 4;
    for (bool right : {false, true}) {
      const int pinned_rw = ComputeRailInPlaceRegionWidthDip(
          true, 52, kRailW, kExpandedW, false, false,
          RailInPlaceMotionState::kIdle);
      const int hover_rw = ComputeRailInPlaceRegionWidthDip(
          true, 52, kRailW, kExpandedW, true, true,
          RailInPlaceMotionState::kIdle);
      assert(pinned_rw == 248 && hover_rw == 288);
      const int pinned_rx =
          ComputeRailInPlaceRegionXDip(right, 0, kClientW, pinned_rw);
      const int hover_rx =
          ComputeRailInPlaceRegionXDip(right, 0, kClientW, hover_rw);
      const auto pinned_shell = ComputeRailInPlaceShellLayout(
          true, right, pinned_rw, 720, kHandle, false, SidebarShellLayout{});
      const auto hover_shell = ComputeRailInPlaceShellLayout(
          true, right, hover_rw, 720, kHandle, false, SidebarShellLayout{});
      assert(pinned_shell.w == 244 && hover_shell.w == 284);
      // Card window-space span is pixel-identical between hover and pinned!
      const auto pinned_card = TrimRailInPlaceShadowRoom(
          pinned_rx + pinned_shell.x, pinned_shell.w, right, 0);
      const auto hover_card = TrimRailInPlaceShadowRoom(
          hover_rx + hover_shell.x, hover_shell.w, right,
          kRailInPlaceShadowRoomDip);
      assert(pinned_card.x == hover_card.x &&
             pinned_card.width == hover_card.width &&
             pinned_card.width == 244);
      assert(pinned_card.x == (right ? 1036 : 0));
      // Resize handle window-space x is pixel-identical between hover & pinned!
      const int pinned_handle_win_x =
          pinned_rx + ComputeRailInPlaceResizeAreaXDip(
                          right, pinned_shell.x, pinned_shell.w, 0);
      const int hover_handle_win_x =
          hover_rx + ComputeRailInPlaceResizeAreaXDip(
                         right, hover_shell.x, hover_shell.w,
                         kRailInPlaceShadowRoomDip);
      assert(pinned_handle_win_x == hover_handle_win_x);
      assert(pinned_handle_win_x == (right ? 1032 : 244));
    }
  }

  // Click-through hit band (`DoesRectIntersectRailInPlaceCardBand`):
  // - shadow_room == 0: always hits.
  static_assert(DoesRectIntersectRailInPlaceCardBand(250, 1, 284, false, 0));
  // - Visual left (`visual_right_side = false`, 284 wide, 40 shadow room on
  //   right => card [0, 244)):
  static_assert(DoesRectIntersectRailInPlaceCardBand(0, 1, 284, false, 40));
  static_assert(DoesRectIntersectRailInPlaceCardBand(243, 1, 284, false, 40));
  static_assert(!DoesRectIntersectRailInPlaceCardBand(244, 1, 284, false, 40));
  static_assert(!DoesRectIntersectRailInPlaceCardBand(265, 1, 284, false, 40));
  // - Visual right (`visual_right_side = true`, 284 wide, 40 shadow room on
  //   left => card [40, 284)):
  static_assert(!DoesRectIntersectRailInPlaceCardBand(0, 1, 284, true, 40));
  static_assert(!DoesRectIntersectRailInPlaceCardBand(39, 1, 284, true, 40));
  static_assert(DoesRectIntersectRailInPlaceCardBand(40, 1, 284, true, 40));
  static_assert(DoesRectIntersectRailInPlaceCardBand(283, 1, 284, true, 40));
  // - RTL XOR (`IsSidebarOnVisualRightEdge(right_side_active, is_rtl)`):
  //   LTR+left -> visual left; LTR+right -> visual right;
  //   RTL+left -> visual right; RTL+right -> visual left.
  for (bool right : {false, true}) {
    for (bool rtl : {false, true}) {
      const bool visual_right = IsSidebarOnVisualRightEdge(right, rtl);
      assert(visual_right == (right != rtl));
      assert(DoesRectIntersectRailInPlaceCardBand(10, 1, 284, visual_right,
                                                  40) == !visual_right);
      assert(DoesRectIntersectRailInPlaceCardBand(270, 1, 284, visual_right,
                                                  40) == visual_right);
      const auto trimmed =
          TrimRailInPlaceShadowRoom(100, 284, visual_right, 40);
      assert(trimmed.width == 244);
      assert(trimmed.x == (visual_right ? 140 : 100));
    }
  }

  // `ShouldCapturePrivateWindowTopToolbarPreference` 16-case truth table
  // (migrated from deleted `toolbar_preference_test.py`: covers N17/N17d/N17e
  // capture-once guard and P2-9 N17cp/N17fp/N17gp flag-off / left-side
  // non-capture): true iff !has_profile_prefs && host_cap && side_right &&
  // !has_recorded_preference.
  for (bool has_prefs : {false, true}) {
    for (bool host_cap : {false, true}) {
      for (bool side_right : {false, true}) {
        for (bool has_recorded : {false, true}) {
          const bool expected =
              !has_prefs && host_cap && side_right && !has_recorded;
          assert(ShouldCapturePrivateWindowTopToolbarPreference(
                     has_prefs, host_cap, side_right, has_recorded) ==
                 expected);
        }
      }
    }
  }
  // N17 / N17d / N17e: private window cold-start & repeat ApplyTopToolbar:
  // captures pre-force visibility on first pass, never overwrites on repeat.
  static_assert(ShouldCapturePrivateWindowTopToolbarPreference(
      /*has_profile_prefs=*/false, /*host_cap=*/true, /*side_right=*/true,
      /*has_recorded_preference=*/false));
  static_assert(!ShouldCapturePrivateWindowTopToolbarPreference(
      /*has_profile_prefs=*/false, /*host_cap=*/true, /*side_right=*/true,
      /*has_recorded_preference=*/true));
  // N17cp / N17fp / N17gp: flag OFF or left side never captures.
  static_assert(!ShouldCapturePrivateWindowTopToolbarPreference(
      false, /*host_cap=*/false, /*side_right=*/true, false));
  static_assert(!ShouldCapturePrivateWindowTopToolbarPreference(
      false, /*host_cap=*/true, /*side_right=*/false, false));

  // O3/O4/O5/O7 (migrated from deleted `toolbar_preference_test.py`): when dev
  // flag is OFF (`sidebar_side_capable = false`), `setSidebarSide` is rejected,
  // top toolbar is NOT forced visible even when stored pref is "right",
  // `IsRailInPlaceActive` and `IsRightSideActive` are false, `shadowRoom` is 0,
  // and `sidebarDocking` preserves legacy `docking_flyout` unchanged.
  static_assert(!ShouldAcceptSetSidebarSide(/*host_enabled=*/false, "left"));
  static_assert(!ShouldAcceptSetSidebarSide(/*host_enabled=*/false, "right"));
  // O4: flag OFF (`sidebar_side_capable = false`) + stored pref "right" ->
  // top toolbar NOT forced visible.
  static_assert(!IsEffectiveTopToolbarVisible(
      /*top_toolbar_pref=*/false, /*sidebar_side_capable=*/false,
      /*sidebar_side_right=*/true));
  // O5: flag ON (`sidebar_side_capable = true`), sidebar on left ->
  // top toolbar NOT forced visible; sidebar on right -> forced visible.
  static_assert(!IsEffectiveTopToolbarVisible(
      /*top_toolbar_pref=*/false, /*sidebar_side_capable=*/true,
      /*sidebar_side_right=*/false));
  static_assert(IsEffectiveTopToolbarVisible(
      /*top_toolbar_pref=*/false, /*sidebar_side_capable=*/true,
      /*sidebar_side_right=*/true));
  static_assert(!IsRailInPlaceActive(
      /*host_enabled=*/false, true, true, false, false, true, true, true,
      true));
  static_assert(!IsRightSideActive(/*rail_in_place_active=*/false,
                                   /*sidebar_side_right=*/true));
  static_assert(!IsRightSideActive(/*rail_in_place_active=*/true,
                                   /*sidebar_side_right=*/false));
  // S60/S61 + Ruling B (migrated from deleted `toolbar_preference_test.py`):
  // shadowRoom=40 & sidebarDocking=true while pinning/collapsing when active;
  // shadowRoom=0 & sidebarDocking follows legacy docking_flyout when inactive.
  static_assert(ComputeRailInPlaceShadowRoomDip(
                    true, false, RailInPlaceMotionState::kPinningPending) == 40);
  static_assert(IsRailInPlaceSidebarDocking(
      true, false, RailInPlaceMotionState::kPinningPending));
  static_assert(ComputeRailInPlaceShadowRoomDip(
                    true, false, RailInPlaceMotionState::kIdle) == 0);
  static_assert(!IsRailInPlaceSidebarDocking(
      true, false, RailInPlaceMotionState::kIdle));
  static_assert(ComputeRailInPlaceShadowRoomDip(
                    false, true, RailInPlaceMotionState::kPinningPending) == 0);
  static_assert(IsRailInPlaceSidebarDocking(
      false, /*legacy_docking_flyout=*/true, RailInPlaceMotionState::kIdle));
  static_assert(!IsRailInPlaceSidebarDocking(
      false, /*legacy_docking_flyout=*/false,
      RailInPlaceMotionState::kPinningPending));

  // P2-2: `DoesRailInPlaceRegionAcceptHit` pure region hit-test policy.
  static_assert(!DoesRailInPlaceRegionAcceptHit(false, 0, true, true));
  static_assert(DoesRailInPlaceRegionAcceptHit(true, 0, false, false));
  static_assert(DoesRailInPlaceRegionAcceptHit(true, 40, true, false));
  static_assert(DoesRailInPlaceRegionAcceptHit(true, 40, false, true));
  static_assert(!DoesRailInPlaceRegionAcceptHit(true, 40, false, false));

  // P2-8: `ComputeRailInPlaceSidePanelClipStartDip` follows visible card edge
  // rather than the +40 DIP shadow room surface edge on left-side hover.
  static_assert(ComputeRailInPlaceSidePanelClipStartDip(288, false, 40) == 248);
  static_assert(ComputeRailInPlaceSidePanelClipStartDip(248, false, 0) == 248);
  static_assert(ComputeRailInPlaceSidePanelClipStartDip(1280, true, 40) ==
                1280);
  static_assert(ComputeRailInPlaceSidePanelClipStartDip(20, false, 40) == 0);

  // Left + right default-on host gate / legacy `--zan-rail-in-place-dev`
  // compatibility arg / escape switch (`--disable-zan-rail-in-place`) full
  // 128-case truth table covering all 5 release-readiness invariants (plus
  // Astra P1 legacy-UI compatibility when `ui_cap=false` and `right_pref=true`):
  //   (1) UI without bit25: inactive, railInPlaceV1=false, sidebarSideV1=false,
  //       mount-time shadow-room hooks OFF regardless of switches.
  //   (2) UI with bit25 + collapsed_pref=false + right_pref=false (no disable):
  //       inactive (zero impact on existing users).
  //   (3) UI with bit25 + right_pref=true + no dev switch (no disable):
  //       active, right_active=true, railInPlaceV1=true, sidebarSideV1=true.
  //   (4) `--disable-zan-rail-in-place`: everything OFF even if dev switch set.
  //   (5) `--zan-rail-in-place-dev` (without disable): equivalent to default.
  for (bool invar_ui : {false, true}) {
    for (bool dev_sw : {false, true}) {
      for (bool disable_sw : {false, true}) {
        const bool left_host =
            IsRailInPlaceLeftHostEnabled(invar_ui, disable_sw);
        const bool right_host =
            IsRailInPlaceRightHostEnabled(invar_ui, dev_sw, disable_sw);
        assert(left_host == (invar_ui && !disable_sw));
        assert(right_host == (invar_ui && !disable_sw));
        // Disable switch always overrides dev switch (Invariant 4).
        if (disable_sw) {
          assert(!left_host && !right_host);
        }
        // Invariant 5: dev_sw is a no-op compatible with default right_host.
        assert(right_host == IsRailInPlaceRightHostEnabled(invar_ui, !dev_sw,
                                                           disable_sw));
        for (bool ui_cap : {false, true}) {
          const bool emit_rip = ShouldEmitRailInPlaceHostCap(left_host, ui_cap);
          const bool emit_side =
              ShouldEmitRightSideHostCap(right_host, ui_cap);
          const bool install_hooks =
              ShouldInstallRailInPlaceShadowRoomHooks(left_host, ui_cap);
          assert(emit_rip == (left_host && ui_cap));
          assert(emit_side == (right_host && ui_cap));
          assert(install_hooks == (left_host && ui_cap));
          // Invariant 1: UI without bit25 never emits caps or mounts hooks.
          if (!ui_cap) {
            assert(!emit_rip && !emit_side && !install_hooks);
          }
          for (bool top_toolbar_pref : {false, true}) {
            for (bool collapsed_pref : {false, true}) {
              for (bool right_pref : {false, true}) {
                const bool eff_right_cap =
                    ShouldEmitRightSideHostCap(right_host, ui_cap);
                const bool eff_right =
                    IsEffectiveRightSidePreferred(right_host, right_pref);
                assert(eff_right == (right_host && right_pref));
                const bool normal_toolbar_visible =
                    IsEffectiveTopToolbarVisible(top_toolbar_pref,
                                                 eff_right_cap, right_pref);
                const bool private_capture =
                    ShouldCapturePrivateWindowTopToolbarPreference(
                        /*has_profile_prefs=*/false, eff_right_cap, right_pref,
                        /*already_captured=*/false);
                const bool private_toolbar_visible =
                    IsEffectiveTopToolbarVisible(top_toolbar_pref,
                                                 eff_right_cap, right_pref);
                const bool accept_set_right =
                    ShouldAcceptSetSidebarSide(eff_right_cap, "right");
                const bool active = IsRailInPlaceActive(
                    left_host, /*shell_enabled=*/invar_ui,
                    /*is_normal_browser=*/true, /*is_member_browser=*/false,
                    /*is_fullscreen=*/false, ui_cap,
                    /*native_top_toolbar_active=*/normal_toolbar_visible,
                    collapsed_pref, eff_right);
                const bool right_active =
                    IsRightSideActive(active, eff_right);
                // Invariant 1: no bit25 -> inactive regardless of switches or
                // prefs, and never forces top toolbar or accepts setSidebarSide
                // (Astra P1 legacy-UI compatibility guard).
                if (!ui_cap) {
                  assert(!active && !right_active);
                  assert(!eff_right_cap && !accept_set_right);
                  assert(normal_toolbar_visible == top_toolbar_pref);
                  assert(private_toolbar_visible == top_toolbar_pref);
                  assert(!private_capture);
                }
                // Explicit Astra P1 counterexample: legacy UI (ui_cap=false) on
                // new default-on host + stored right_pref=true +
                // top_toolbar_pref=false + collapsed_pref=false.
                if (invar_ui && !dev_sw && !disable_sw && !ui_cap &&
                    !top_toolbar_pref && !collapsed_pref && right_pref) {
                  assert(!normal_toolbar_visible && !private_toolbar_visible);
                  assert(!private_capture && !accept_set_right);
                  assert(!emit_side && !right_active);
                }
                // Invariant 2: bit25 + collapsed_pref=false + right_pref=false
                // -> inactive (zero impact on existing users).
                if (invar_ui && ui_cap && !collapsed_pref && !right_pref &&
                    !disable_sw) {
                  assert(!active && !right_active);
                  assert(normal_toolbar_visible == top_toolbar_pref);
                }
                // Invariant 3: bit25 + right_pref=true + no dev switch ->
                // forces top toolbar visible (normal & private), captures
                // private pref, accepts setSidebarSide, and activates right
                // side by default.
                if (invar_ui && ui_cap && right_pref && !dev_sw &&
                    !disable_sw) {
                  assert(normal_toolbar_visible && private_toolbar_visible);
                  assert(private_capture && accept_set_right);
                  assert(active && right_active);
                  assert(emit_rip && emit_side);
                }
                // Invariant 4: disable switch -> completely inactive even with
                // dev_sw, never forces top toolbar or accepts setSidebarSide.
                if (disable_sw) {
                  assert(!active && !right_active && !emit_rip && !emit_side &&
                         !install_hooks && !accept_set_right &&
                         !private_capture);
                  assert(normal_toolbar_visible == top_toolbar_pref);
                  assert(private_toolbar_visible == top_toolbar_pref);
                }
                // Invariant 5: dev switch (no disable) + bit25 -> equivalent to
                // default behavior across left and right.
                if (invar_ui && dev_sw && !disable_sw && ui_cap) {
                  assert(emit_rip && emit_side && install_hooks);
                  assert(accept_set_right);
                  assert(normal_toolbar_visible ==
                         (top_toolbar_pref || right_pref));
                  assert(active ==
                         ((collapsed_pref && normal_toolbar_visible) ||
                          right_pref));
                  assert(right_active == right_pref);
                }
              }
            }
          }
        }
      }
    }
  }

  std::puts("RAIL_IN_PLACE_POLICY_OK");
  // Unpin handshake (`kUnpinningPending`) exact 8 DIP gap invariance, all exit
  // paths (zero deadlock / fail-open), timer decisions, and bit25-off parity:
  {
    // (a) Requirement 1: 8 DIP gap invariance during `kUnpinningPending`.
    // Mirrors `BrowserViewTabbedLayoutImpl::CalculateProposedLayout` exactly:
    // `zan_expanded_settled` -> `zan_claimed_gap` -> `zan_expanded_inset` ->
    // `ComputeRailInPlacePageInsetDip`. Even though Chromium immediately flips
    // `collapsed_state` to `kCollapsed` on unpin, `kUnpinningPending` MUST
    // produce the exact same page inset as settled pinned (zero 8 DIP jump)
    // across normal, split-view, and side-panel layouts.
    for (int user_w : {200, 240, 300}) {
      for (int frame_gap : {0, 8}) {
        const bool pinned_settled = IsRailInPlaceExpandedSettled(
            /*rail_in_place_active=*/true, /*is_expanded=*/true,
            /*has_chromium_motion=*/false, RailInPlaceMotionState::kIdle);
        const bool unpin_pending_settled = IsRailInPlaceExpandedSettled(
            /*rail_in_place_active=*/true, /*is_expanded=*/false,
            /*has_chromium_motion=*/false,
            RailInPlaceMotionState::kUnpinningPending);
        assert(pinned_settled && unpin_pending_settled);
        const int pinned_gap =
            IsDockedGapEligibleForLayout(pinned_settled, false, false)
                ? frame_gap
                : 0;
        const int unpin_gap =
            IsDockedGapEligibleForLayout(unpin_pending_settled, false, false)
                ? frame_gap
                : 0;
        assert(pinned_gap == unpin_gap);
        const int pinned_inset = ComputeRailInPlacePageInsetDip(
            true, 999, kRailW, user_w + pinned_gap, /*is_collapsed=*/false,
            RailInPlaceMotionState::kIdle);
        const int unpin_pending_inset = ComputeRailInPlacePageInsetDip(
            true, 999, kRailW, user_w + unpin_gap, /*is_collapsed=*/true,
            RailInPlaceMotionState::kUnpinningPending);
        assert(unpin_pending_inset == pinned_inset);
        assert(unpin_pending_inset == user_w + frame_gap);
        // Once `docking` or 120ms fail-open transitions to `kCollapsingToRail`,
        // expanded_settled flips false and page moves to collapsed inset:
        const bool collapsing_settled = IsRailInPlaceExpandedSettled(
            true, /*is_expanded=*/false, /*has_chromium_motion=*/false,
            RailInPlaceMotionState::kCollapsingToRail);
        assert(!collapsing_settled);
        assert(ComputeRailInPlacePageInsetDip(
                   true, 999, kRailW, user_w, /*is_collapsed=*/true,
                   RailInPlaceMotionState::kCollapsingToRail) == kRailW);
      }
    }
    // `kUnpinningPending` emits `sidebarDocking=true` and `shadowRoom=40`:
    static_assert(IsRailInPlaceSidebarDocking(
        true, false, RailInPlaceMotionState::kUnpinningPending));
    static_assert(ComputeRailInPlaceShadowRoomDip(
                      true, false, RailInPlaceMotionState::kUnpinningPending) ==
                  kRailInPlaceShadowRoomDip);

    // (b) Requirement 2: every exit path from `kUnpinningPending` leaves
    // pending cleanly with the exact timer decision (never deadlocks):
    auto enter_unpin = []() {
      const auto st = StepRailInPlaceMotionState(
          RailInPlaceMotionState::kIdle, RailInPlaceMotionEvent::kStartUnpin);
      assert(st == RailInPlaceMotionState::kUnpinningPending);
      const auto td = ResolveRailMotionTimerDecision(
          RailInPlaceMotionState::kIdle, st,
          RailInPlaceMotionEvent::kStartUnpin);
      assert(td.action == RailMotionTimerAction::kStart &&
             td.timeout_ms == kRailUnpinReadyTimeoutMs);
      return st;
    };

    // Exit 1: receive `"docking"` -> `kCollapsingToRail` (550ms timer) -> `"rail"` -> `kIdle`.
    {
      auto st = enter_unpin();
      const auto ev =
          RailMotionEventFromSettled(*ParseSidebarMotionSettledPresentation("docking"));
      const auto next = StepRailInPlaceMotionState(st, ev);
      assert(next == RailInPlaceMotionState::kCollapsingToRail);
      const auto td = ResolveRailMotionTimerDecision(st, next, ev);
      assert(td.action == RailMotionTimerAction::kStart &&
             td.timeout_ms == kRailPinFallbackTimeoutMs);
      const auto done = StepRailInPlaceMotionState(
          next, RailInPlaceMotionEvent::kUiSettledRail);
      assert(done == RailInPlaceMotionState::kIdle);
      assert(ResolveRailMotionTimerDecision(
                 next, done, RailInPlaceMotionEvent::kUiSettledRail)
                 .action == RailMotionTimerAction::kStop);
    }

    // Exit 2: 120ms fail-open timeout -> `kCollapsingToRail` (550ms timer) ->
    // 550ms fallback timeout -> `kIdle` (timer stop).
    {
      auto st = enter_unpin();
      const auto next = StepRailInPlaceMotionState(
          st, RailInPlaceMotionEvent::kFallbackTimeout);
      assert(next == RailInPlaceMotionState::kCollapsingToRail);
      const auto td = ResolveRailMotionTimerDecision(
          st, next, RailInPlaceMotionEvent::kFallbackTimeout);
      assert(td.action == RailMotionTimerAction::kStart &&
             td.timeout_ms == kRailPinFallbackTimeoutMs);
      const auto done = StepRailInPlaceMotionState(
          next, RailInPlaceMotionEvent::kFallbackTimeout);
      assert(done == RailInPlaceMotionState::kIdle);
      assert(ResolveRailMotionTimerDecision(
                 next, done, RailInPlaceMotionEvent::kFallbackTimeout)
                 .action == RailMotionTimerAction::kStop);
    }

    // Exit 3: mid-flight re-pin -> `kPinningPending` (550ms timer).
    {
      auto st = enter_unpin();
      const auto next =
          StepRailInPlaceMotionState(st, RailInPlaceMotionEvent::kStartPin);
      assert(next == RailInPlaceMotionState::kPinningPending);
      const auto td = ResolveRailMotionTimerDecision(
          st, next, RailInPlaceMotionEvent::kStartPin);
      assert(td.action == RailMotionTimerAction::kStart &&
             td.timeout_ms == kRailPinFallbackTimeoutMs);
    }

    // Exit 4: mid-flight hover -> `kIdle` (stop timer).
    {
      auto st = enter_unpin();
      const auto next =
          StepRailInPlaceMotionState(st, RailInPlaceMotionEvent::kStartHover);
      assert(next == RailInPlaceMotionState::kIdle);
      assert(ResolveRailMotionTimerDecision(
                 st, next, RailInPlaceMotionEvent::kStartHover)
                 .action == RailMotionTimerAction::kStop);
    }

    // Exit 5: early `"rail"` or `"hidden"` -> `kIdle` (stop timer).
    for (auto ev : {RailInPlaceMotionEvent::kUiSettledRail,
                    RailInPlaceMotionEvent::kUiSettledHidden}) {
      auto st = enter_unpin();
      const auto next = StepRailInPlaceMotionState(st, ev);
      assert(next == RailInPlaceMotionState::kIdle);
      assert(ResolveRailMotionTimerDecision(st, next, ev).action ==
             RailMotionTimerAction::kStop);
    }

    // Exit 6: fullscreen / switch side / disable rail-in-place (`kDisabled`)
    // -> `kIdle` (stop timer).
    {
      auto st = enter_unpin();
      const auto next =
          StepRailInPlaceMotionState(st, RailInPlaceMotionEvent::kDisabled);
      assert(next == RailInPlaceMotionState::kIdle);
      assert(ResolveRailMotionTimerDecision(
                 st, next, RailInPlaceMotionEvent::kDisabled)
                 .action == RailMotionTimerAction::kStop);
    }

    // Spurious/late `"docking"` in non-unpinning states is a strict no-op,
    // and `"floating"` during `kUnpinningPending` never resets the 120ms timer:
    for (auto st : {RailInPlaceMotionState::kIdle,
                    RailInPlaceMotionState::kPinningPending,
                    RailInPlaceMotionState::kCollapsingToRail}) {
      const auto next = StepRailInPlaceMotionState(
          st, RailInPlaceMotionEvent::kUiSettledDocking);
      assert(next == st);
      const auto td = ResolveRailMotionTimerDecision(
          st, next, RailInPlaceMotionEvent::kUiSettledDocking);
      assert(td.action == (st == RailInPlaceMotionState::kIdle
                               ? RailMotionTimerAction::kStop
                               : RailMotionTimerAction::kNone));
    }
    {
      auto st = enter_unpin();
      const auto next = StepRailInPlaceMotionState(
          st, RailInPlaceMotionEvent::kUiSettledFloating);
      assert(next == RailInPlaceMotionState::kUnpinningPending);
      assert(ResolveRailMotionTimerDecision(
                 st, next, RailInPlaceMotionEvent::kUiSettledFloating)
                 .action == RailMotionTimerAction::kNone);
    }

    // Requirement 4: UI without bit25 (`rail_in_place_active = false`) is
    // strictly unaffected even if `kUnpinningPending` is passed.
    static_assert(!IsRailInPlaceExpandedSettled(
        false, /*is_expanded=*/false, false,
        RailInPlaceMotionState::kUnpinningPending));
    static_assert(ComputeRailInPlacePageInsetDip(
                      false, 123, kRailW, kPinnedW, true,
                      RailInPlaceMotionState::kUnpinningPending) == 123);
    static_assert(!IsRailInPlaceSidebarDocking(
        false, false, RailInPlaceMotionState::kUnpinningPending));
    static_assert(ComputeRailInPlaceShadowRoomDip(
                      false, false,
                      RailInPlaceMotionState::kUnpinningPending) == 0);
  }

  return 0;
}
