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

}  // namespace

int main() {
  TestResizeAreaTransparencyAndVisibility();
  TestDockingFlyoutCornerRadiiAndShadow();
  TestCardSideShadowFadeStops();
  if (g_failures > 0) {
    std::fprintf(stderr, "FAILED: %d check(s)\n", g_failures);
    return 1;
  }
  std::printf("sidebar_seam_shadow_policy_test OK\n");
  return 0;
}
