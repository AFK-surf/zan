// Standard C++20 offline policy tests for #1342 (docked sidebar card side
// shadow fade curve) and #1343 (hover-flyout-to-docked pin seam, resize area
// transparency/visibility, corner radii tapering, and drop shadow continuity).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"
#include "chrome/browser/ui/zan/zan_texture_embed_policy.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

namespace {

int g_failures = 0;

void Check(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    ++g_failures;
  }
}

void TestResizeAreaTransparencyAndVisibility() {
  // Opaque docked settled: resize area paints opaque frame background and stays
  // visible.
  Check(!zan::ShouldResizeAreaUseTransparentBackground(
            /*is_translucent=*/false, /*flyout_layout_active=*/false,
            /*docking_flyout_active=*/false),
        "opaque settled docked resize_area_ must paint frame background");
  Check(!zan::ShouldHideResizeAreaDuringLayout(/*shell_enabled=*/true,
                                               /*docking_flyout_active=*/false),
        "settled docked resize_area_ must remain visible");

  // Translucent frame: always transparent.
  Check(zan::ShouldResizeAreaUseTransparentBackground(
            /*is_translucent=*/true, false, false),
        "translucent frame keeps resize_area_ transparent");

  // Hover flyout: transparent.
  Check(zan::ShouldResizeAreaUseTransparentBackground(
            false, /*flyout_layout_active=*/true, false),
        "floating hover flyout keeps resize_area_ transparent");

  // #1343 core regression: docking_flyout_active must keep resize_area_ BOTH
  // transparent and hidden until docking settles.
  Check(zan::ShouldResizeAreaUseTransparentBackground(
            false, /*flyout_layout_active=*/false,
            /*docking_flyout_active=*/true),
        "docking_flyout_active must keep resize_area_ background transparent");
  Check(zan::ShouldHideResizeAreaDuringLayout(/*shell_enabled=*/true,
                                              /*docking_flyout_active=*/true),
        "docking_flyout_active must hide resize_area_ during layout");
  Check(!zan::ShouldHideResizeAreaDuringLayout(/*shell_enabled=*/false,
                                               /*docking_flyout_active=*/true),
        "non-Zan shell must not hide resize_area_");
}

void TestDockingFlyoutCornerRadiiAndShadow() {
  // At dock_progress == 0 (click Pin), radii start at full floating radii
  // (>= kZanFlyoutMinCornerRadiusDip = 12 DIP) with no single-frame snap.
  const auto r0 = zan::ComputeDockingFlyoutCornerRadii(8, 8, 0.0);
  Check(r0.top == zan::kZanFlyoutMinCornerRadiusDip &&
            r0.bottom == zan::kZanFlyoutMinCornerRadiusDip,
        "dock_progress=0 keeps full 12 DIP floating corner radii");

  // Mid-animation: smoothly tapers downward.
  const auto r_mid = zan::ComputeDockingFlyoutCornerRadii(12, 12, 0.5);
  Check(r_mid.top == 6 && r_mid.bottom == 6,
        "dock_progress=0.5 halves corner radii smoothly");

  // Asymmetric radii preserved proportionally.
  const auto r_asym = zan::ComputeDockingFlyoutCornerRadii(16, 12, 0.25);
  Check(r_asym.top == 12 && r_asym.bottom == 9,
        "dock_progress=0.25 scales asymmetric radii proportionally");

  // Settled (progress >= 1.0): exact 0 DIP.
  const auto r1 = zan::ComputeDockingFlyoutCornerRadii(16, 16, 1.0);
  Check(r1.top == 0 && r1.bottom == 0, "dock_progress=1.0 settles to 0 DIP");
  const auto r_over = zan::ComputeDockingFlyoutCornerRadii(16, 16, 1.5);
  Check(r_over.top == 0 && r_over.bottom == 0,
        "dock_progress > 1.0 clamps to 0 DIP");

  // Shell corner radii resolution:
  const auto shell_float =
      zan::ResolveSidebarShellCornerRadii(true, false, 8, 8);
  Check(shell_float.top == 12 && shell_float.bottom == 12,
        "floating shell enforces min flyout radius");
  const auto shell_docking =
      zan::ResolveSidebarShellCornerRadii(false, true, 6, 6);
  Check(shell_docking.top == 6 && shell_docking.bottom == 6,
        "docking shell preserves smoothly tapering radii");
  const auto shell_settled =
      zan::ResolveSidebarShellCornerRadii(false, false, 12, 12);
  Check(shell_settled.top == 0 && shell_settled.bottom == 0,
        "settled docked shell clears corner radii");

  // Flyout shadow stays alive throughout docking while hover width > 0.
  Check(zan::ShouldShowFlyoutShadowDuringTransition(true, false, false, 1.0),
        "shadow visible while hover-expanded");
  Check(zan::ShouldShowFlyoutShadowDuringTransition(false, true, false, 0.4),
        "shadow visible while collapsing on hover");
  Check(zan::ShouldShowFlyoutShadowDuringTransition(false, false, true, 0.5),
        "shadow stays visible while docking from flyout (hover width > 0)");
  Check(!zan::ShouldShowFlyoutShadowDuringTransition(false, false, true, 0.0),
        "shadow hides once hover width reaches 0");
  Check(!zan::ShouldShowFlyoutShadowDuringTransition(false, false, false, 0.0),
        "shadow hidden when settled docked");

  // Windows texture host preserves tapering radii during docking_flyout_active.
  const auto win_docking = zan::ResolveFlyoutTexturePresentation(
      /*switch_enabled=*/true, /*flyout_active=*/false,
      /*has_non_empty_bounds=*/true, /*texture_attached=*/true,
      /*texture_fallback=*/false, /*top_radius_dip=*/7,
      /*bottom_radius_dip=*/7, /*min_flyout_radius_dip=*/12,
      /*texture_has_frame=*/true, /*texture_recovering=*/false,
      /*native_page_visible=*/false, /*allow_docked_texture=*/true,
      /*has_text_input_support=*/true, /*docking_flyout_active=*/true);
  Check(win_docking.card_top_radius_dip == 7 &&
            win_docking.card_bottom_radius_dip == 7 &&
            win_docking.fast_rounded_corner,
        "Windows texture host keeps tapering radii during docking_flyout");

  const auto win_settled = zan::ResolveFlyoutTexturePresentation(
      true, false, true, true, false, 7, 7, 12, true, false, false, true, true,
      /*docking_flyout_active=*/false);
  Check(win_settled.card_top_radius_dip == 0 &&
            win_settled.card_bottom_radius_dip == 0 &&
            !win_settled.fast_rounded_corner,
        "Windows texture host clears radii once docking settles");
}

void TestCardSideShadowFadeStops() {
  const auto ltr = zan::ComputeCardSideShadowFadeStops(/*card_on_right=*/true);
  Check(ltr.positions[0] == 0.0f &&
            ltr.positions[zan::kCardSideShadowFadeStopCount - 1] == 1.0f,
        "fade stops span [0, 1]");
  Check(ltr.alphas[0] == 0.0f &&
            ltr.alphas[zan::kCardSideShadowFadeStopCount - 1] == 1.0f,
        "LTR fade starts at 0 on far edge and reaches 1 at card edge");
  // Midpoint (2 DIP from card in 4 DIP strip) must retain strong shadow weight
  // (>0.85) instead of the old linear 0.50 cutoff.
  Check(ltr.alphas[2] >= 0.85f && ltr.alphas[3] >= 0.95f,
        "LTR cubic roll-off preserves strong shadow beside card edge");
  for (size_t i = 1; i < zan::kCardSideShadowFadeStopCount; ++i) {
    Check(ltr.positions[i] > ltr.positions[i - 1], "positions strictly increase");
    Check(ltr.alphas[i] > ltr.alphas[i - 1], "LTR alphas strictly increase");
  }

  // RTL is the exact mirror of LTR.
  const auto rtl = zan::ComputeCardSideShadowFadeStops(/*card_on_right=*/false);
  for (size_t i = 0; i < zan::kCardSideShadowFadeStopCount; ++i) {
    const float expected =
        ltr.alphas[zan::kCardSideShadowFadeStopCount - 1 - i];
    Check(std::fabs(rtl.alphas[i] - expected) < 1e-6f,
          "RTL fade stops mirror LTR");
  }
}

void TestCardSideShadowFractionalDpiOverlap() {
  const zan::InsetRect strip{0, 0, 4, 800};

  // Integer DPI (overlap = 0): exact 4 DIP strip preserved.
  const auto exact_ltr = zan::ComputeCardSideShadowPiece(
      strip, zan::InsetRect{4, 8, 1028, 784}, 10.0f, /*is_rtl=*/false);
  Check(exact_ltr.visible &&
            exact_ltr.bounds_in_host == (zan::InsetRect{0, 0, 4, 800}) &&
            exact_ltr.container_in_tile == (zan::InsetRect{4, 8, 1028, 784}),
        "integer DPI LTR left sidebar keeps full 4 DIP side shadow piece");

  // Windows fractional DPI (125%/150%/175%): GetVerticalTabStripContentOverlap()
  // overlaps MultiContentsView by 1 DIP onto resize_area_ (card.x == 3).
  const auto frac_ltr_left = zan::ComputeCardSideShadowPiece(
      strip, zan::InsetRect{3, 8, 1029, 784}, 10.0f, /*is_rtl=*/false);
  Check(frac_ltr_left.visible &&
            frac_ltr_left.bounds_in_host == (zan::InsetRect{0, 0, 3, 800}) &&
            frac_ltr_left.container_in_tile == (zan::InsetRect{3, 8, 1029, 784}),
        "fractional DPI LTR left sidebar trims side shadow to 3 DIP flush with card");

  // Fractional DPI right-side docked sidebar: card.right() == strip.x + 1 == 1.
  const auto frac_ltr_right = zan::ComputeCardSideShadowPiece(
      strip, zan::InsetRect{-1028, 8, 1029, 784}, 10.0f, /*is_rtl=*/false);
  Check(frac_ltr_right.visible &&
            frac_ltr_right.bounds_in_host == (zan::InsetRect{1, 0, 3, 800}) &&
            frac_ltr_right.container_in_tile ==
                (zan::InsetRect{-1029, 8, 1029, 784}),
        "fractional DPI LTR right sidebar trims side shadow to [1,4) flush with card");

  // Fractional DPI RTL left sidebar (visually right of card): logical bounds
  // mirror inside strip to physical [1,4) and paint card flush at right()==0.
  const auto frac_rtl = zan::ComputeCardSideShadowPiece(
      strip, zan::InsetRect{-1028, 8, 1029, 784}, 10.0f, /*is_rtl=*/true);
  Check(frac_rtl.visible &&
            frac_rtl.bounds_in_host == (zan::InsetRect{0, 0, 3, 800}) &&
            zan::MirrorInsetRectInHost(strip, frac_rtl.bounds_in_host, true) ==
                (zan::InsetRect{1, 0, 3, 800}) &&
            zan::MirrorContainerInTileForPaint(
                frac_rtl.bounds_in_host.w, frac_rtl.container_in_tile, true) ==
                (zan::InsetRect{-1029, 8, 1029, 784}),
        "fractional DPI RTL mirrors piece bounds and painted card flush at seam");

  // Deeper overlap (> 1 DIP) or floating sidebar must still produce no piece.
  Check(!zan::ComputeCardSideShadowPiece(
             strip, zan::InsetRect{2, 8, 1030, 784}, 10.0f, false)
             .visible,
        "2 DIP overlap is rejected (not a fractional-DPI seam)");
  Check(!zan::ComputeCardSideShadowPiece(
             strip, zan::InsetRect{-1027, 8, 1029, 784}, 10.0f, false)
             .visible,
        "2 DIP right-sidebar overlap is rejected");
  Check(!zan::ComputeCardSideShadowPiece(
             zan::InsetRect{0, 0, 1, 800}, zan::InsetRect{0, 8, 100, 784}, 10.0f,
             false)
             .visible,
        "1 DIP strip fully covered by 1 DIP overlap produces no empty piece");
  Check(!zan::ComputeCardSideShadowPiece(
             strip, zan::InsetRect{5, 8, 1027, 784}, 10.0f, false)
             .visible,
        "positive gap between strip and card still produces no side piece");
}

void TestClaimedGapZeroOverlapPixelGridSeam() {
  // Exhaustive device-pixel alignment check across integer and fractional
  // Windows display scales and all mod-4 sidebar widths (odd & even).
  // Models:
  //   - ui::Layer origin snapping: ToRoundedPoint(dip * s) = floor(dip * s + 0.5)
  //   - Skia non-AA SolidBackground fill of resize_area_ [W-4, W):
  //       pixel column i (center i+0.5) is painted iff i+0.5 < W * s
  //       => exclusive right px = ceil(W * s - 0.5)
  //   - ZanCardSideShadowView layer at [W-4, W-4+piece_w), clipped at
  //     SnapCardToDevicePixels(card_rect, s).left.
  auto round_half_up = [](double v) -> int {
    return static_cast<int>(std::floor(v + 0.5));
  };
  auto skia_non_aa_right = [](double right_px) -> int {
    return static_cast<int>(std::ceil(right_px - 0.5));
  };

  constexpr std::array<double, 7> kScales = {1.0,  1.25, 1.5, 1.75,
                                             2.0,  2.25, 2.5};
  const int claimed_gap = zan::ComputeDockedSidebarClaimedGapDip(
      /*zan_inset=*/true, /*is_member=*/false, /*is_expanded_settled=*/true,
      /*is_in_split=*/false, /*has_side_panel=*/false,
      /*drop_target_visible=*/false);
  Check(claimed_gap == zan::kPageFrameInsetDip,
        "docked settled single-pane claims the 8 DIP frame gap");
  const int handle_w = zan::ComputeDockedSidebarHandleWidthDip(5, claimed_gap);
  Check(handle_w == zan::kZanInsetPieceGrid,
        "claimed-seam resize_area_ width matches 4-DIP pixel grid");

  for (double s : kScales) {
    const int upstream_overlap = (s != std::floor(s)) ? 1 : 0;
    const int effective_overlap = zan::ComputeDockedSidebarContentOverlapDip(
        upstream_overlap, claimed_gap);
    Check(effective_overlap == 0,
          "claimed gap suppresses upstream 1-DIP fractional-DPI overlap");

    for (int sidebar_w = 360; sidebar_w < 376; ++sidebar_w) {
      const int region_w = sidebar_w + claimed_gap;
      const int strip_x = region_w - handle_w;
      const int card_x = region_w - effective_overlap;
      const zan::InsetRect strip{0, 0, handle_w, 800};
      const zan::InsetRect card_in_strip{card_x - strip_x, 8, 600, 784};

      const auto piece = zan::ComputeCardSideShadowPiece(
          strip, card_in_strip, 10.0f, /*is_rtl=*/false);
      Check(piece.visible &&
                piece.bounds_in_host == (zan::InsetRect{0, 0, 4, 800}) &&
                piece.container_in_tile == (zan::InsetRect{4, 8, 600, 784}),
            "zero overlap keeps full 4-DIP side shadow piece on pixel grid");

      const int card_left_px = round_half_up(card_x * s);
      const int shadow_left_px = round_half_up(strip_x * s);
      const int shadow_layer_w_px =
          static_cast<int>(std::ceil(piece.bounds_in_host.w * s - 1e-9));
      const auto edges = zan::SnapCardToDevicePixels(piece.container_in_tile,
                                                     static_cast<float>(s));
      const int clip_left_px = round_half_up(edges.left * s);
      const int shadow_right_px =
          shadow_left_px + std::min(shadow_layer_w_px, clip_left_px);
      const int resize_bg_right_px = skia_non_aa_right(region_w * s);

      Check(shadow_right_px == card_left_px,
            "side shadow ends flush at card_left_px with 0 px gap and 0 px bleed");
      Check(resize_bg_right_px <= card_left_px,
            "opaque resize_area_ background never paints over card_left_px");
    }
  }

  // Verify unclaimed states (Split View / Side Panel / collapsed) preserve
  // upstream fractional-DPI overlap untouched.
  Check(zan::ComputeDockedSidebarContentOverlapDip(1, 0) == 1,
        "unclaimed gap keeps upstream 1-DIP overlap");

  // Extended 8 DIP ResizeArea hit strip (`[240, 248)` left / `[0, 8)` right)
  // clamped via `max_piece_width = 4` keeps ZanCardSideShadowView strictly in
  // the uncovered 4-DIP outer sub-band aligned to `kZanInsetPieceGrid` in LTR,
  // right-side, and RTL (never painting shadow into the 4 DIP ZanShellView
  // passthrough region).
  {
    const zan::InsetRect wide_strip{0, 0, 8, 800};
    // Left docked LTR: card starts at x=8 in strip -> shadow occupies [4, 8).
    const auto left_ltr = zan::ComputeCardSideShadowPiece(
        wide_strip, zan::InsetRect{8, 8, 600, 784}, 10.0f, /*is_rtl=*/false,
        /*max_piece_width=*/4);
    Check(left_ltr.visible &&
              left_ltr.bounds_in_host == (zan::InsetRect{4, 0, 4, 800}) &&
              left_ltr.container_in_tile == (zan::InsetRect{4, 8, 600, 784}),
          "8 DIP left hit strip clamps side shadow to uncovered [4,8)");
    // Right docked LTR: card ends at x=0 in strip -> shadow occupies [0, 4).
    const auto right_ltr = zan::ComputeCardSideShadowPiece(
        wide_strip, zan::InsetRect{-600, 8, 600, 784}, 10.0f, /*is_rtl=*/false,
        /*max_piece_width=*/4);
    Check(right_ltr.visible &&
              right_ltr.bounds_in_host == (zan::InsetRect{0, 0, 4, 800}) &&
              right_ltr.container_in_tile == (zan::InsetRect{-600, 8, 600, 784}),
          "8 DIP right hit strip clamps side shadow to uncovered [0,4)");
    // Left docked RTL (visually on right of card): physical [0, 4) mirrors to
    // logical [4, 8) inside width 8, with card flush at right()==0.
    const auto left_rtl = zan::ComputeCardSideShadowPiece(
        wide_strip, zan::InsetRect{-600, 8, 600, 784}, 10.0f, /*is_rtl=*/true,
        /*max_piece_width=*/4);
    Check(left_rtl.visible &&
              left_rtl.bounds_in_host == (zan::InsetRect{4, 0, 4, 800}) &&
              zan::MirrorInsetRectInHost(wide_strip, left_rtl.bounds_in_host,
                                         true) == (zan::InsetRect{0, 0, 4, 800}) &&
              zan::MirrorContainerInTileForPaint(
                  left_rtl.bounds_in_host.w, left_rtl.container_in_tile, true) ==
                  (zan::InsetRect{-600, 8, 600, 784}),
          "8 DIP RTL hit strip clamps & mirrors side shadow to physical [0,4)");
  }
}

}  // namespace

int main() {
  TestResizeAreaTransparencyAndVisibility();
  TestDockingFlyoutCornerRadiiAndShadow();
  TestCardSideShadowFadeStops();
  TestCardSideShadowFractionalDpiOverlap();
  TestClaimedGapZeroOverlapPixelGridSeam();
  if (g_failures > 0) {
    std::fprintf(stderr, "FAILED: %d check(s)\n", g_failures);
    return 1;
  }
  std::printf("sidebar_seam_shadow_policy_test OK\n");
  return 0;
}
