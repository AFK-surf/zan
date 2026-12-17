#include "chrome/browser/ui/zan/zan_frame_drag_policy.h"
#include "chrome/browser/ui/zan/zan_empty_tab_policy.h"

#include <cstdio>
#include <cstdlib>

namespace {

int g_failures = 0;

void Expect(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    ++g_failures;
  }
}

zan::FrameDragInput MakeNormalSinglePane() {
  zan::FrameDragInput in;
  in.shell_enabled = true;
  in.is_normal_type = true;
  in.is_member_browser = false;
  in.is_fullscreen = false;
  in.drop_target_visible = false;
  in.widget_owned_by_anchor_hit = false;
  in.active_is_placeholder = false;
  in.empty_ntp_mounted = false;
  in.has_sidebar_resize_gap = true;
  in.is_in_split = false;
  in.has_split_resize_area = false;
  // 1040x800 MultiContentsView with 8 DIP inset on all 4 sides.
  in.mcv_bounds = {0, 0, 1040, 800};
  in.start_card_rect = {8, 8, 1024, 784};
  in.sidebar_resize_gap_rect = {0, 8, 8, 784};
  return in;
}

void TestFourSideBordersAndExclusions() {
  using zan::ShouldTreatMultiContentsPointAsWindowCaption;

  // Top 8 DIP border (including top-left corner above sidebar_resize_gap and top-right corner).
  {
    auto in = MakeNormalSinglePane();
    in.point_x = 4;
    in.point_y = 4;
    Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "top-left 8 DIP corner drags window");
    in.point_x = 500;
    in.point_y = 0;
    Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "top border y=0 drags window");
    in.point_x = 500;
    in.point_y = 7;
    Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "top border y=7 drags window");
    in.point_x = 1036;
    in.point_y = 4;
    Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "top-right 8 DIP corner drags window");
  }

  // Right 8 DIP border.
  {
    auto in = MakeNormalSinglePane();
    in.point_x = 1032;
    in.point_y = 400;
    Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "right border x=1032 drags window");
    in.point_x = 1039;
    in.point_y = 400;
    Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "right border x=1039 drags window");
  }

  // Bottom 8 DIP border (including bottom-left and bottom-right corners).
  {
    auto in = MakeNormalSinglePane();
    in.point_x = 4;
    in.point_y = 795;
    Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "bottom-left 8 DIP corner drags window");
    in.point_x = 500;
    in.point_y = 792;
    Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "bottom border y=792 drags window");
    in.point_x = 500;
    in.point_y = 799;
    Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "bottom border y=799 drags window");
    in.point_x = 1036;
    in.point_y = 796;
    Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "bottom-right 8 DIP corner drags window");
  }

  // Left 8 DIP gap: excluded while sidebar_resize_gap is active (left docked sidebar).
  {
    auto in = MakeNormalSinglePane();
    in.point_x = 4;
    in.point_y = 400;
    Expect(!ShouldTreatMultiContentsPointAsWindowCaption(in), "left sidebar_resize_gap must NOT drag window");
  }

  // Left 8 DIP border when sidebar is on the right (no left sidebar_resize_gap): draggable!
  {
    auto in = MakeNormalSinglePane();
    in.has_sidebar_resize_gap = false;
    in.point_x = 4;
    in.point_y = 400;
    Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "left border drags window when sidebar is on right");
  }

  // Right-side sidebar / RTL: sidebar_resize_gap on the right edge is excluded, left border drags.
  {
    auto in = MakeNormalSinglePane();
    in.has_sidebar_resize_gap = true;
    in.sidebar_resize_gap_rect = {1032, 8, 8, 784};
    in.point_x = 1035;
    in.point_y = 400;
    Expect(!ShouldTreatMultiContentsPointAsWindowCaption(in), "RTL/right sidebar_resize_gap excluded");
    in.point_x = 4;
    in.point_y = 400;
    Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "RTL/right sidebar left border drags");
  }

  // Docked left Arc sidebar claimed the 8 DIP leading gap: MCV starts at card left edge
  // (`start_card_rect.x == 0`, `has_sidebar_resize_gap == false`), card interior is HTCLIENT,
  // and top/right/bottom 8 DIP borders still return HTCAPTION.
  {
    auto in = MakeNormalSinglePane();
    in.has_sidebar_resize_gap = false;
    in.mcv_bounds = {0, 0, 1032, 800};
    in.start_card_rect = {0, 8, 1024, 784};
    in.sidebar_resize_gap_rect = {};
    in.point_x = 0;
    in.point_y = 400;
    Expect(!ShouldTreatMultiContentsPointAsWindowCaption(in), "claimed left gap: card left edge x=0 is HTCLIENT");
    in.point_x = 0;
    in.point_y = 4;
    Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "claimed left gap: top border x=0,y=4 drags window");
    in.point_x = 1028;
    in.point_y = 400;
    Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "claimed left gap: right border drags window");
    in.point_x = 0;
    in.point_y = 796;
    Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "claimed left gap: bottom border drags window");
  }

  // Inside active web card: never drags window.
  {
    auto in = MakeNormalSinglePane();
    in.point_x = 8;
    in.point_y = 8;
    Expect(!ShouldTreatMultiContentsPointAsWindowCaption(in), "web card top-left corner is HTCLIENT");
    in.point_x = 500;
    in.point_y = 400;
    Expect(!ShouldTreatMultiContentsPointAsWindowCaption(in), "web card center is HTCLIENT");
    in.point_x = 1031;
    in.point_y = 791;
    Expect(!ShouldTreatMultiContentsPointAsWindowCaption(in), "web card bottom-right pixel is HTCLIENT");
  }

  // Outside MultiContentsView bounds: never drags.
  {
    auto in = MakeNormalSinglePane();
    in.point_x = -1;
    in.point_y = 4;
    Expect(!ShouldTreatMultiContentsPointAsWindowCaption(in), "outside mcv left is false");
    in.point_x = 1040;
    in.point_y = 4;
    Expect(!ShouldTreatMultiContentsPointAsWindowCaption(in), "outside mcv right is false");
  }
}

void TestGatesAndModes() {
  using zan::ShouldTreatMultiContentsPointAsWindowCaption;

  // Fullscreen: disabled.
  {
    auto in = MakeNormalSinglePane();
    in.is_fullscreen = true;
    in.point_x = 500;
    in.point_y = 4;
    Expect(!ShouldTreatMultiContentsPointAsWindowCaption(in), "fullscreen disables border drag");
  }

  // Non-normal window / shell disabled / Route D member: disabled.
  {
    auto in = MakeNormalSinglePane();
    in.point_x = 500;
    in.point_y = 4;
    in.shell_enabled = false;
    Expect(!ShouldTreatMultiContentsPointAsWindowCaption(in), "shell disabled");
    in.shell_enabled = true;
    in.is_normal_type = false;
    Expect(!ShouldTreatMultiContentsPointAsWindowCaption(in), "popup/non-normal type disabled");
    in.is_normal_type = true;
    in.is_member_browser = true;
    Expect(!ShouldTreatMultiContentsPointAsWindowCaption(in), "Route D member disabled");
  }

  // Split drop target visible or anchored child widget hit: disabled.
  {
    auto in = MakeNormalSinglePane();
    in.point_x = 500;
    in.point_y = 4;
    in.drop_target_visible = true;
    Expect(!ShouldTreatMultiContentsPointAsWindowCaption(in), "drop target visible disables border drag");
    in.drop_target_visible = false;
    in.widget_owned_by_anchor_hit = true;
    Expect(!ShouldTreatMultiContentsPointAsWindowCaption(in), "anchored widget hit disables border drag");
  }

  // Top toolbar visible (top_inset == 0, start_card_rect.y == 0): top edge is web card, right/bottom still drag.
  {
    auto in = MakeNormalSinglePane();
    in.start_card_rect = {8, 0, 1024, 792};
    in.sidebar_resize_gap_rect = {0, 0, 8, 792};
    in.point_x = 500;
    in.point_y = 4;
    Expect(!ShouldTreatMultiContentsPointAsWindowCaption(in), "toolbar visible: top y=4 is inside web card");
    in.point_x = 1036;
    in.point_y = 400;
    Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "toolbar visible: right border still drags");
    in.point_x = 500;
    in.point_y = 796;
    Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "toolbar visible: bottom border still drags");
  }
}

void TestSplitView() {
  using zan::ShouldTreatMultiContentsPointAsWindowCaption;

  auto in = MakeNormalSinglePane();
  in.is_in_split = true;
  in.has_split_resize_area = true;
  in.start_card_rect = {8, 8, 508, 784};
  in.split_resize_area_rect = {516, 8, 8, 784};
  in.end_card_rect = {524, 8, 508, 784};

  in.point_x = 200;
  in.point_y = 400;
  Expect(!ShouldTreatMultiContentsPointAsWindowCaption(in), "split start card is HTCLIENT");

  in.point_x = 700;
  in.point_y = 400;
  Expect(!ShouldTreatMultiContentsPointAsWindowCaption(in), "split end card is HTCLIENT");

  in.point_x = 520;
  in.point_y = 400;
  Expect(!ShouldTreatMultiContentsPointAsWindowCaption(in), "split resize divider is NOT HTCAPTION");

  in.point_x = 520;
  in.point_y = 4;
  Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "top border above split divider drags window");

  in.point_x = 520;
  in.point_y = 796;
  Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "bottom border below split divider drags window");

  in.point_x = 1036;
  in.point_y = 400;
  Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "right border in split view drags window");
}

void TestEmptyPlaceholderModes() {
  using zan::ShouldTreatMultiContentsPointAsWindowCaption;

  // Case A: Native Invar `ntp` surface mounted over start_card_rect.
  {
    auto in = MakeNormalSinglePane();
    in.active_is_placeholder = true;
    in.empty_ntp_mounted = true;

    in.point_x = 500;
    in.point_y = 4;
    Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "empty ntp: top 8 DIP border drags window");

    in.point_x = 500;
    in.point_y = 400;
    Expect(!ShouldTreatMultiContentsPointAsWindowCaption(in),
           "empty ntp: inside card stays HTCLIENT so Invar ntp handles input + moves_window");

    in.empty_ntp_drag_hit = true;
    Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "texture background drags");
    in.widget_owned_by_anchor_hit = true;
    Expect(!ShouldTreatMultiContentsPointAsWindowCaption(in), "popup wins over background");
    in.widget_owned_by_anchor_hit = false;
    in.active_is_placeholder = false;
    Expect(!ShouldTreatMultiContentsPointAsWindowCaption(in), "real page ignores stale hit");
    in.active_is_placeholder = true;
    in.point_x = 4;
    in.point_y = 400;
    Expect(!ShouldTreatMultiContentsPointAsWindowCaption(in), "empty ntp: sidebar_resize_gap still excluded");
  }

  // Case B: Fallback ZanEmptyCanvasView (old dylib without ZAN_INVAR_CAP_EMPTY_NTP).
  {
    auto in = MakeNormalSinglePane();
    in.active_is_placeholder = true;
    in.empty_ntp_mounted = false;

    in.point_x = 100;
    in.point_y = 100;
    Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "empty fallback: blank canvas area drags window");

    in.point_x = 500;
    in.point_y = 400;
    Expect(ShouldTreatMultiContentsPointAsWindowCaption(in), "empty fallback: entire right canvas drags window");

    in.point_x = 4;
    in.point_y = 400;
    Expect(!ShouldTreatMultiContentsPointAsWindowCaption(in), "empty fallback: sidebar_resize_gap excluded");
  }

  // Windows top-edge and 16px diagonal top-corner resize protection.
  {
    constexpr int kClient = 1;
    constexpr int kCaption = 2;
    constexpr int kTop = 12;
    constexpr int kTopLeft = 13;
    constexpr int kTopRight = 14;
    using zan::ShouldPreferWindowTopResizeOverClientHit;

    Expect(ShouldPreferWindowTopResizeOverClientHit(true, false, kCaption, kTop, kCaption, kTop, kTopLeft, kTopRight),
           "win: HTTOP overrides HTCAPTION");
    Expect(ShouldPreferWindowTopResizeOverClientHit(true, false, kCaption, kTopLeft, kCaption, kTop, kTopLeft, kTopRight),
           "win: HTTOPLEFT overrides HTCAPTION when restored");
    Expect(ShouldPreferWindowTopResizeOverClientHit(true, false, kCaption, kTopRight, kCaption, kTop, kTopLeft, kTopRight),
           "win: HTTOPRIGHT overrides HTCAPTION when restored");
    Expect(!ShouldPreferWindowTopResizeOverClientHit(true, true, kCaption, kTopRight, kCaption, kTop, kTopLeft, kTopRight),
           "win: maximized disables top-corner resize override");
    Expect(!ShouldPreferWindowTopResizeOverClientHit(true, false, kClient, kTopRight, kCaption, kTop, kTopLeft, kTopRight),
           "win: HTCLIENT is not overridden by HTTOPRIGHT");
    Expect(!ShouldPreferWindowTopResizeOverClientHit(false, false, kCaption, kTopRight, kCaption, kTop, kTopLeft, kTopRight),
           "win: non-Zan shell preserves stock behavior");
  }

  // Policy: ShouldShowEmptyNtpSurface allows fullscreen empty state, blocks Route D & split.
  {
    zan::EmptyCanvasCardInput ec;
    ec.shell_enabled = true;
    ec.is_normal_type = true;
    ec.active_is_placeholder = true;
    Expect(zan::ShouldShowEmptyNtpSurface(ec), "empty ntp shown in normal empty window");
    ec.is_fullscreen = true;
    Expect(!zan::ShouldShowEmptyCanvasCard(ec), "empty inset canvas hidden in fullscreen");
    Expect(zan::ShouldShowEmptyNtpSurface(ec), "empty ntp remains available in fullscreen");
    ec.host_hidden_by_route_d = true;
    Expect(!zan::ShouldShowEmptyNtpSurface(ec), "empty ntp hidden when Route D owns host");
    ec.host_hidden_by_route_d = false;
    ec.is_in_split = true;
    Expect(!zan::ShouldShowEmptyNtpSurface(ec), "empty ntp hidden in split");
  }
}

}  // namespace

int main() {
  TestFourSideBordersAndExclusions();
  TestGatesAndModes();
  TestSplitView();
  TestEmptyPlaceholderModes();
  if (g_failures > 0) {
    std::fprintf(stderr, "frame_drag_policy_test: %d failure(s)\n", g_failures);
    return 1;
  }
  std::printf("FRAME_DRAG_POLICY_TEST_OK\n");
  return 0;
}
