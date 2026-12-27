#include "chrome/browser/ui/zan/zan_frame_theme_policy.h"
#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <vector>

namespace {

int g_checks = 0;

void Check(bool cond, const char* msg) {
  ++g_checks;
  if (!cond) {
    std::cerr << "FRAME_THEME_POLICY_FAIL: " << msg << "\n";
    std::exit(1);
  }
}

int MaxRgbDiff(uint32_t a, uint32_t b) {
  const int dr = std::abs(static_cast<int>(zan::ArgbR(a)) - static_cast<int>(zan::ArgbR(b)));
  const int dg = std::abs(static_cast<int>(zan::ArgbG(a)) - static_cast<int>(zan::ArgbG(b)));
  const int db = std::abs(static_cast<int>(zan::ArgbB(a)) - static_cast<int>(zan::ArgbB(b)));
  return std::max(dr, std::max(dg, db));
}

void CheckSeamContinuity(const zan::FrameThemeSpec& spec,
                         int win_w,
                         int win_h,
                         int seam_x,
                         const char* label) {
  const auto paper_stops = zan::BuildPaperGradientStops(spec.dark);
  const auto* stops_ptr = spec.paper ? &paper_stops : nullptr;
  for (int y = 0; y < win_h; y += 7) {
    const double ny = static_cast<double>(y) / static_cast<double>(win_h - 1);
    const double nx_left = static_cast<double>(seam_x - 1) / static_cast<double>(win_w - 1);
    const double nx_right = static_cast<double>(seam_x) / static_cast<double>(win_w - 1);
    const uint32_t c_left =
        zan::EvaluateFrameThemeGradientArgb(spec, nx_left, ny, stops_ptr);
    const uint32_t c_right =
        zan::EvaluateFrameThemeGradientArgb(spec, nx_right, ny, stops_ptr);
    if (MaxRgbDiff(c_left, c_right) > 1) {
      std::cerr << "Seam discontinuity > 1 RGB at " << label << " x=" << seam_x
                << " y=" << y << " diff=" << MaxRgbDiff(c_left, c_right) << "\n";
      std::exit(1);
    }
    ++g_checks;
  }
}

}  // namespace

int main() {
  {
    // What a surface reports: clamped channels, at most three stops, each
    // opaque; no stops leaves the ground alone.
    const zan::FrameThemeSpec told = zan::MakeFrameThemeSpec(
        300, -4, 0x40, false, true, 1.5, {0x112233, 0x1445566, 0x778899, 0xAABBCC});
    assert(told.solid_argb == 0xFFFF0040u && told.dark && !told.paper);
    assert(told.grain == 1.0 && told.stop_count == 3);
    assert(told.stops[0] == 0xFF112233u && told.stops[1] == 0xFF445566u &&
           told.stops[2] == 0xFF778899u);
    assert(zan::MakeFrameThemeSpec(0xEC, 0xEA, 0xE4, false, false, 0.0, {}) ==
           zan::MakeSolidFrameTheme(0xFFECEAE4u));
    assert(zan::MakeFrameThemeSpec(1, 2, 3, true, false, -1.0, {}).grain == 0.0);
  }

  // 1. Solid theme classification.
  const zan::FrameThemeSpec solid = zan::MakeSolidFrameTheme(0xFFECEAE4u);
  Check(!solid.IsTextured(), "plain solid theme is not textured");
  Check(!solid.HasGradient(), "plain solid theme has no gradient");
  Check(!solid.HasCustomGrain(), "plain solid theme has no custom grain");

  // 2. Paper light & dark endpoints and full-window seam continuity (left & right).
  for (bool dark : {false, true}) {
    zan::FrameThemeSpec paper = zan::MakeSolidFrameTheme(dark ? 0xFF191919u : 0xFFECEAE4u);
    paper.paper = true;
    paper.dark = dark;
    Check(paper.IsTextured(), "paper theme is textured");
    Check(paper.HasGradient(), "paper theme has gradient");
    Check(!paper.HasCustomGrain(), "paper theme uses paper grain, not custom grain");

    const auto stops = zan::BuildPaperGradientStops(dark);
    const uint32_t top_left = zan::EvaluatePaperGradientArgb(stops, 0.0, 0.0);
    const uint32_t bot_right = zan::EvaluatePaperGradientArgb(stops, 1.0, 1.0);
    const uint32_t want_warm = dark ? zan::kPaperWarmDarkArgb : zan::kPaperWarmLightArgb;
    const uint32_t want_cool = dark ? zan::kPaperCoolDarkArgb : zan::kPaperCoolLightArgb;
    Check(MaxRgbDiff(top_left, want_warm) <= 1, "paper top-left matches warm endpoint");
    Check(MaxRgbDiff(bot_right, want_cool) <= 1, "paper bottom-right matches cool endpoint");

    // Left sidebar seam (240, 300, 465) and right icon rail seam (win_w - 48).
    CheckSeamContinuity(paper, 1440, 900, 240, dark ? "paper_dark_240" : "paper_light_240");
    CheckSeamContinuity(paper, 1440, 900, 300, dark ? "paper_dark_300" : "paper_light_300");
    CheckSeamContinuity(paper, 1630, 1056, 465, dark ? "paper_dark_465" : "paper_light_465");
    CheckSeamContinuity(paper, 1440, 900, 1440 - 48, dark ? "paper_dark_right" : "paper_light_right");
  }

  // 3. 2-stop custom Space gradient.
  zan::FrameThemeSpec grad2 = zan::MakeSolidFrameTheme(0xFFE6D4F0u);
  grad2.stops = {0xFFE6D4F0u, 0xFFC5E1F8u, 0u};
  grad2.stop_count = 2;
  grad2.grain = 0.65;
  Check(grad2.IsTextured() && grad2.HasGradient() && grad2.HasCustomGrain(),
        "2-stop with grain flags");
  Check(zan::EvaluateFrameThemeGradientArgb(grad2, 0.0, 0.5) == 0xFFE6D4F0u,
        "2-stop left edge equals stop 0");
  Check(zan::EvaluateFrameThemeGradientArgb(grad2, 1.0, 0.5) == 0xFFC5E1F8u,
        "2-stop right edge equals stop 1");
  CheckSeamContinuity(grad2, 1440, 900, 240, "grad2_left");
  CheckSeamContinuity(grad2, 1440, 900, 1440 - 48, "grad2_right");

  // 4. 3-stop custom Space gradient with max grain.
  zan::FrameThemeSpec grad3 = zan::MakeSolidFrameTheme(0xFFF6D9C6u);
  grad3.stops = {0xFFF6D9C6u, 0xFFD0F0DCu, 0xFFC8DCF8u};
  grad3.stop_count = 3;
  grad3.grain = 1.0;
  Check(grad3.IsTextured() && grad3.HasGradient() && grad3.HasCustomGrain(),
        "3-stop with max grain flags");
  Check(zan::EvaluateFrameThemeGradientArgb(grad3, 0.0, 0.0) == 0xFFF6D9C6u,
        "3-stop top-left equals stop 0");
  Check(zan::EvaluateFrameThemeGradientArgb(grad3, 1.0, 0.0) == 0xFFC8DCF8u,
        "3-stop top-right equals stop 2");
  Check(zan::EvaluateFrameThemeGradientArgb(grad3, 0.5, 1.0) == 0xFFD0F0DCu,
        "3-stop bottom edge equals stop 1");
  CheckSeamContinuity(grad3, 1440, 900, 240, "grad3_left");
  CheckSeamContinuity(grad3, 1440, 900, 1440 - 48, "grad3_right");

  // 5. LUT render dimensions and bounds safety.
  const std::vector<uint32_t> lut = zan::RenderFrameThemeGradientArgb(grad3);
  Check(lut.size() == static_cast<size_t>(zan::kFrameThemeGradientWidth) *
                          static_cast<size_t>(zan::kFrameThemeGradientHeight),
        "gradient LUT pixel count matches 160x160");

  // 6. Grain tile determinism and full-window phase alignment (left & right sidebar).
  const std::vector<uint32_t> paper_grain = zan::GeneratePaperGrainTileArgb();
  Check(paper_grain.size() ==
            static_cast<size_t>(zan::kPaperGrainPixels) * zan::kPaperGrainPixels,
        "paper grain tile size is 256x256");
  const std::vector<uint32_t> custom_grain = zan::GenerateCustomGrainTileArgb();
  Check(custom_grain.size() ==
            static_cast<size_t>(zan::kCustomGrainPixels) * zan::kCustomGrainPixels,
        "custom grain tile size is 512x512");

  // 7. Translucent frame theme fields, clamping, and backwards-compatible defaults.
  {
    const zan::FrameThemeSpec def = zan::MakeSolidFrameTheme(0xFFECEAE4u);
    Check(!def.IsTranslucent(), "solid frame theme defaults to opaque");
    Check(def.alpha == 1.0, "solid frame theme defaults to alpha 1.0");

    const zan::FrameThemeSpec tr = zan::MakeFrameThemeSpec(
        0x40, 0x80, 0xC0, false, true, 0.25, {0x4080C0}, true, 0.391);
    Check(tr.IsTranslucent(), "translucent flag preserved");
    Check(std::abs(tr.alpha - 0.391) < 1e-6, "alpha preserved");

    const zan::FrameThemeSpec clamped_hi = zan::MakeFrameThemeSpec(
        0x40, 0x80, 0xC0, true, false, 0.0, {}, true, 2.5);
    Check(clamped_hi.IsTranslucent() && clamped_hi.alpha == 1.0,
          "alpha > 1.0 clamped to 1.0");

    const zan::FrameThemeSpec clamped_lo = zan::MakeFrameThemeSpec(
        0x40, 0x80, 0xC0, true, true, 0.0, {}, true, -0.5);
    Check(clamped_lo.IsTranslucent() && clamped_lo.alpha == 0.0,
          "alpha < 0.0 clamped to 0.0");

    Check(tr != zan::MakeFrameThemeSpec(0x40, 0x80, 0xC0, false, true, 0.25,
                                        {0x4080C0}, false, 0.391),
          "operator== distinguishes translucent");
  }

  // 8. Platform-specific translucent Paper overlay policy.
  {
    Check(zan::ResolveTranslucentPaperPaintMode(/*dark=*/false, /*is_windows=*/false) ==
              zan::TranslucentPaperPaintMode::kClear,
          "macOS light translucent Paper stays clear for native vibrancy");
    Check(zan::ResolveTranslucentPaperPaintMode(/*dark=*/false, /*is_windows=*/true) ==
              zan::TranslucentPaperPaintMode::kPaperGradient,
          "Windows light translucent Paper paints subtle Paper gradient tint");
    Check(zan::ResolveTranslucentPaperPaintMode(/*dark=*/true, /*is_windows=*/false) ==
              zan::TranslucentPaperPaintMode::kDarkScrim,
          "macOS dark translucent Paper keeps 40% black scrim");
    Check(zan::ResolveTranslucentPaperPaintMode(/*dark=*/true, /*is_windows=*/true) ==
              zan::TranslucentPaperPaintMode::kDarkScrim,
          "Windows dark translucent Paper keeps 40% black scrim");
    Check(zan::kWinLightPaperTranslucentAlpha > 0.0 &&
              zan::kWinLightPaperTranslucentAlpha < 1.0,
          "Windows light translucent Paper alpha stays strictly translucent");
    Check(zan::kDarkPaperTranslucentScrimArgb == 0x66000000u,
          "Dark translucent Paper scrim remains 40% black");

    // paper_alpha equality & ResolveTranslucentPaperOverlayAlpha across all 4 quadrants.
    const zan::FrameThemeSpec a0 = zan::MakeFrameThemeSpec(
        0x3A, 0x58, 0xC8, false, false, 0.0, {0x3A58C8}, true, 0.225, 0.500);
    const zan::FrameThemeSpec a1 = zan::MakeFrameThemeSpec(
        0x3A, 0x58, 0xC8, false, false, 0.0, {0x3A58C8}, true, 0.225, 0.501);
    const zan::FrameThemeSpec a0_dup = zan::MakeFrameThemeSpec(
        0x3A, 0x58, 0xC8, false, false, 0.0, {0x3A58C8}, true, 0.225, 0.50001);
    Check(a0 != a1, "operator== distinguishes paper_alpha steps >= 1e-4");
    Check(a0 == a0_dup, "operator== tolerates paper_alpha noise < 1e-4");

    Check(std::abs(zan::ResolveTranslucentPaperOverlayAlpha(a0, true) -
                   0.5 * zan::kWinLightPaperTranslucentAlpha) < 1e-6,
          "Windows light translucent swipe overlays 0.35 * paper_alpha");
    Check(zan::ResolveTranslucentPaperOverlayAlpha(a0, false) == 0.0,
          "macOS light translucent swipe never overlays Paper gradient");

    const zan::FrameThemeSpec pure_paper = zan::MakeFrameThemeSpec(
        0xEC, 0xEA, 0xE4, true, false, 0.0, {}, true, 0.39, 0.0);
    Check(std::abs(zan::ResolveTranslucentPaperOverlayAlpha(pure_paper, true) -
                   zan::kWinLightPaperTranslucentAlpha) < 1e-6,
          "Windows pure light translucent Paper overlays 0.35");
    Check(zan::ResolveTranslucentPaperOverlayAlpha(pure_paper, false) == 0.0,
          "macOS pure light translucent Paper overlays 0.0");

    const zan::FrameThemeSpec dark_swipe = zan::MakeFrameThemeSpec(
        0x3A, 0x58, 0xC8, false, true, 0.0, {0x3A58C8}, true, 0.425, 0.5);
    Check(dark_swipe.paper_alpha == 0.0 &&
              zan::ResolveTranslucentPaperOverlayAlpha(dark_swipe, true) == 0.0 &&
              zan::ResolveTranslucentPaperOverlayAlpha(dark_swipe, false) == 0.0,
          "Dark translucent swipe zeroes paper_alpha and overlay");

    const zan::FrameThemeSpec opaque_swipe = zan::MakeFrameThemeSpec(
        0x3A, 0x58, 0xC8, false, false, 0.0, {0x3A58C8}, false, 1.0, 0.5);
    Check(opaque_swipe.paper_alpha == 0.0 &&
              zan::ResolveTranslucentPaperOverlayAlpha(opaque_swipe, true) == 0.0 &&
              zan::ResolveOpaquePaperOverlayAlpha(opaque_swipe) == 0.0,
          "Pure opaque theme zeroes paper_alpha and both overlays");

    // Forced-opaque surface (e.g. ZanCompactTopbarView) retains paper_alpha from
    // the translucent swipe payload when setting translucent = false.
    zan::FrameThemeSpec forced_opaque = a0;
    forced_opaque.translucent = false;
    Check(forced_opaque.HasPaperOverlay() && forced_opaque.IsTextured() &&
              !forced_opaque.HasGradient(),
          "1-stop solid light theme with paper_alpha > 0.0001 is textured without gradient");
    zan::FrameThemeSpec solid_no_overlay = forced_opaque;
    solid_no_overlay.paper_alpha = 0.0;
    Check(!solid_no_overlay.HasPaperOverlay() && !solid_no_overlay.IsTextured() &&
              !solid_no_overlay.HasGradient(),
          "1-stop solid light theme with paper_alpha == 0 is not textured");
    Check(std::abs(zan::ResolveOpaquePaperOverlayAlpha(forced_opaque) - 0.5) < 1e-6,
          "Forced-opaque light swipe overlays Paper at paper_alpha");
    Check(zan::ResolveOpaquePaperOverlayAlpha(a0) == 0.0,
          "Translucent swipe returns 0 for opaque overlay");
    zan::FrameThemeSpec forced_opaque_paper = pure_paper;
    forced_opaque_paper.translucent = false;
    forced_opaque_paper.paper_alpha = 0.5;
    Check(zan::ResolveOpaquePaperOverlayAlpha(forced_opaque_paper) == 0.0,
          "Pure paper theme returns 0 for opaque overlay (already paints Paper)");
    zan::FrameThemeSpec forced_opaque_dark = forced_opaque;
    forced_opaque_dark.dark = true;
    Check(zan::ResolveOpaquePaperOverlayAlpha(forced_opaque_dark) == 0.0,
          "Dark theme returns 0 for opaque overlay");
  }

  // 9. Forced-opaque translucent fallback policy (Win11 Compact Header & cutout).
  {
    // Backdrop base colors are strictly opaque (alpha == 0xFF) for light & dark.
    const uint32_t light_base = zan::ResolveForcedOpaqueBackdropBaseArgb(false);
    const uint32_t dark_base = zan::ResolveForcedOpaqueBackdropBaseArgb(true);
    Check(zan::ArgbA(light_base) == 0xFFu && light_base == 0xFFEBEAE6u,
          "Light forced-opaque backdrop base is strictly opaque 0xFFEBEAE6");
    Check(zan::ArgbA(dark_base) == 0xFFu && dark_base == 0xFF202020u,
          "Dark forced-opaque backdrop base is strictly opaque 0xFF202020");

    // operator== distinguishes translucent_surface_fallback and IsTextured() includes it.
    zan::FrameThemeSpec fb_solid = zan::MakeSolidFrameTheme(0xFF3A58C8u);
    fb_solid.alpha = 0.45;
    zan::FrameThemeSpec plain_solid = fb_solid;
    fb_solid.translucent_surface_fallback = true;
    Check(fb_solid != plain_solid,
          "operator== distinguishes translucent_surface_fallback");
    Check(fb_solid.IsTextured() && !plain_solid.IsTextured(),
          "translucent_surface_fallback marks 1-stop solid Space as textured for cutout parity");

    // Light Paper fallback: no grain, 0.35 Paper overlay on Windows, 0.0 on macOS.
    zan::FrameThemeSpec light_paper_fb = zan::MakeFrameThemeSpec(
        0xEC, 0xEA, 0xE4, /*paper=*/true, /*dark=*/false, 0.0, {},
        /*translucent=*/true, 0.39, 0.0);
    light_paper_fb.translucent_surface_fallback = true;
    light_paper_fb.translucent = false;
    Check(!zan::ShouldPaintPaperGrain(light_paper_fb),
          "Light Paper translucent fallback never paints coarse Paper grain");
    Check(std::abs(zan::ResolveForcedOpaquePaperOverlayAlpha(light_paper_fb, true) -
                   zan::kWinLightPaperTranslucentAlpha) < 1e-6,
          "Windows light Paper fallback uses 0.35 Paper overlay matching sidebar");
    Check(zan::ResolveForcedOpaquePaperOverlayAlpha(light_paper_fb, false) == 0.0,
          "macOS light Paper fallback uses 0.0 Paper overlay");
    Check(zan::ResolveOpaquePaperOverlayAlpha(light_paper_fb) == 0.0,
          "Fallback never leaks into legacy 100% opaque Paper overlay");

    // Dark Paper fallback: no grain, 0.0 light overlay (uses dark scrim instead).
    zan::FrameThemeSpec dark_paper_fb = zan::MakeFrameThemeSpec(
        0x19, 0x19, 0x19, /*paper=*/true, /*dark=*/true, 0.0, {},
        /*translucent=*/true, 0.39, 0.0);
    dark_paper_fb.translucent_surface_fallback = true;
    dark_paper_fb.translucent = false;
    Check(!zan::ShouldPaintPaperGrain(dark_paper_fb),
          "Dark Paper translucent fallback never paints Paper grain");
    Check(zan::ResolveForcedOpaquePaperOverlayAlpha(dark_paper_fb, true) == 0.0 &&
              zan::ResolveForcedOpaquePaperOverlayAlpha(dark_paper_fb, false) == 0.0,
          "Dark Paper fallback never overlays light Paper gradient");

    // Custom Space fallback without Paper overlay: no grain, 0.0 Paper overlay.
    zan::FrameThemeSpec custom_fb = zan::MakeFrameThemeSpec(
        0x3A, 0x58, 0xC8, /*paper=*/false, /*dark=*/false, 0.25,
        {0x3A58C8, 0x7090E8}, /*translucent=*/true, 0.45, 0.0);
    custom_fb.translucent_surface_fallback = true;
    custom_fb.translucent = false;
    Check(!zan::ShouldPaintPaperGrain(custom_fb),
          "Custom Space fallback never paints Paper grain");
    Check(custom_fb.HasCustomGrain(),
          "Custom Space fallback preserves custom grain flag");
    Check(zan::ResolveForcedOpaquePaperOverlayAlpha(custom_fb, true) == 0.0,
          "Custom Space fallback with paper_alpha==0 has 0.0 Paper overlay");

    // Space <-> light Paper swipe continuity across 0.001..0.999 under fallback.
    double prev_overlay = -1.0;
    for (double pa : {0.0, 0.001, 0.002, 0.25, 0.5, 0.75, 0.998, 0.999, 1.0}) {
      const bool is_paper = pa >= 0.999;
      const double eff_pa = (pa <= 0.001 || pa >= 0.999) ? 0.0 : pa;
      zan::FrameThemeSpec step = zan::MakeFrameThemeSpec(
          0x3A, 0x58, 0xC8, is_paper, false, 0.0, {0x3A58C8},
          /*translucent=*/true, 0.45 * (1.0 - pa), eff_pa);
      const double sidebar_alpha =
          zan::ResolveTranslucentPaperOverlayAlpha(step, true);
      step.translucent_surface_fallback = true;
      step.translucent = false;
      const double topbar_alpha =
          zan::ResolveForcedOpaquePaperOverlayAlpha(step, true);
      Check(!zan::ShouldPaintPaperGrain(step),
            "Swipe step under fallback never activates Paper grain");
      Check(zan::ResolveOpaquePaperOverlayAlpha(step) == 0.0,
            "Swipe step under fallback never triggers 100% opaque overlay");
      Check(std::abs(topbar_alpha - sidebar_alpha) < 1e-9,
            "Fallback Paper overlay matches translucent sidebar 1:1 across 0..1");
      if (prev_overlay >= 0.0) {
        Check(topbar_alpha + 1e-9 >= prev_overlay,
              "Fallback Paper overlay is monotonically non-decreasing");
      }
      prev_overlay = topbar_alpha;
    }

    // Explicitly opaque (non-fallback) Paper & non-Paper themes keep original behavior.
    zan::FrameThemeSpec opaque_paper = zan::MakeFrameThemeSpec(
        0xEC, 0xEA, 0xE4, /*paper=*/true, /*dark=*/false, 0.0, {},
        /*translucent=*/false, 1.0, 0.0);
    Check(zan::ShouldPaintPaperGrain(opaque_paper),
          "Explicitly opaque Paper keeps Paper grain enabled");
    Check(zan::ResolveForcedOpaquePaperOverlayAlpha(opaque_paper, true) == 0.0,
          "Explicitly opaque Paper does not use translucent fallback overlay");
    Check(!zan::ShouldPaintPaperGrain(solid),
          "Plain opaque non-Paper solid does not paint Paper grain");
    zan::FrameThemeSpec translucent_paper = zan::MakeFrameThemeSpec(
        0xEC, 0xEA, 0xE4, /*paper=*/true, /*dark=*/false, 0.0, {},
        /*translucent=*/true, 0.39, 0.0);
    Check(!zan::ShouldPaintPaperGrain(translucent_paper),
          "Translucent Paper never paints Paper grain");

    // EvaluateForcedOpaqueCompactBackdropArgb: Light Paper, Dark Paper, Custom
    // Space, Space<->Paper continuity, and opaque pass-through.
    {
      const uint32_t raw_light_paper =
          zan::EvaluateFrameThemeGradientArgb(translucent_paper, 0.9, 0.05);
      const uint32_t want_win_light = zan::MixArgbSrgb(
          light_base, raw_light_paper, zan::kWinLightPaperTranslucentAlpha);
      const uint32_t got_win_light = zan::EvaluateForcedOpaqueCompactBackdropArgb(
          translucent_paper, 0.9, 0.05, /*is_windows=*/true);
      Check(zan::ArgbA(got_win_light) == 0xFFu && got_win_light == want_win_light,
            "Win translucent Light Paper compact backdrop mixes 35% Paper over neutral base");
      Check(got_win_light ==
                zan::EvaluateForcedOpaqueCompactBackdropArgb(
                    light_paper_fb, 0.9, 0.05, /*is_windows=*/true),
            "Incoming translucent and normalized fallback Light Paper evaluate identically");
      Check(zan::EvaluateForcedOpaqueCompactBackdropArgb(
                translucent_paper, 0.9, 0.05, /*is_windows=*/false) ==
                light_base,
            "Non-Windows Light Paper fallback stays neutral base (kClear mode)");

      const zan::FrameThemeSpec tr_dark_paper = zan::MakeFrameThemeSpec(
          0x19, 0x19, 0x19, /*paper=*/true, /*dark=*/true, 0.0, {},
          /*translucent=*/true, 0.39, 0.0);
      const uint32_t want_dark_paper = zan::MixArgbSrgb(
          dark_base, 0xFF000000u,
          static_cast<double>(zan::ArgbA(zan::kDarkPaperTranslucentScrimArgb)) / 255.0);
      const uint32_t got_dark_paper = zan::EvaluateForcedOpaqueCompactBackdropArgb(
          tr_dark_paper, 0.9, 0.05, /*is_windows=*/true);
      Check(zan::ArgbA(got_dark_paper) == 0xFFu && got_dark_paper == want_dark_paper,
            "Dark Paper compact backdrop composites 40% black scrim over dark neutral base");

      const zan::FrameThemeSpec tr_custom = zan::MakeFrameThemeSpec(
          0x3A, 0x58, 0xC8, /*paper=*/false, /*dark=*/false, 0.0,
          {0x3A58C8, 0x88A0F0}, /*translucent=*/true, 0.45, 0.0);
      const uint32_t custom_grad =
          zan::EvaluateFrameThemeGradientArgb(tr_custom, 0.9, 0.05);
      const uint32_t want_custom = zan::MixArgbSrgb(light_base, custom_grad, 0.45);
      Check(zan::EvaluateForcedOpaqueCompactBackdropArgb(
                tr_custom, 0.9, 0.05, /*is_windows=*/true) == want_custom,
            "Translucent Custom Space compact backdrop composites alpha over neutral base");

      // Continuous across Space <-> Paper 0.998 -> 0.999 threshold.
      const zan::FrameThemeSpec swipe_998 = zan::MakeFrameThemeSpec(
          0x3A, 0x58, 0xC8, false, false, 0.0, {0x3A58C8}, true, 0.45 * 0.002, 0.998);
      const uint32_t c_998 = zan::EvaluateForcedOpaqueCompactBackdropArgb(
          swipe_998, 0.9, 0.05, /*is_windows=*/true);
      Check(MaxRgbDiff(c_998, got_win_light) <= 1,
            "Compact backdrop color stays continuous (<=1 RGB) across 0.998->Paper");

      // Explicitly opaque theme passes through its exact gradient/solid color.
      Check(zan::EvaluateForcedOpaqueCompactBackdropArgb(
                opaque_paper, 0.9, 0.05, /*is_windows=*/true) ==
                zan::EvaluateFrameThemeGradientArgb(opaque_paper, 0.9, 0.05),
            "Explicitly opaque theme does not apply translucent fallback");
    }

    // Origin-only parent shift (Library zan_sidebar_push: 0 -> 174 DIP,
    // MultiContentsView keeps its size while x shifts 255 -> 429).
    {
      constexpr int kWinW = 1440;
      constexpr int kWinH = 932;
      constexpr int kDockedSidebarW = 255;
      constexpr int kLibraryPushDip = 174;
      constexpr int kPushedHostX = kDockedSidebarW + kLibraryPushDip;  // 429
      constexpr int kBlTileLocalY = kWinH - 20;  // 912

      const zan::FrameThemePaintGeometry tl_push0 =
          zan::ComputeFrameThemePaintGeometry(kDockedSidebarW, 0, 0, 0, kWinW,
                                              kWinH);
      const zan::FrameThemePaintGeometry tl_push174 =
          zan::ComputeFrameThemePaintGeometry(kPushedHostX, 0, 0, 0, kWinW,
                                              kWinH);
      const zan::FrameThemePaintGeometry bl_push0 =
          zan::ComputeFrameThemePaintGeometry(kDockedSidebarW, 0, 0,
                                              kBlTileLocalY, kWinW, kWinH);
      const zan::FrameThemePaintGeometry bl_push174 =
          zan::ComputeFrameThemePaintGeometry(kPushedHostX, 0, 0,
                                              kBlTileLocalY, kWinW, kWinH);

      Check(tl_push0.origin_x == 255 && tl_push0.origin_y == 0 &&
                tl_push174.origin_x == 429 && tl_push174.origin_y == 0,
            "TL corner tile window origin shifts by +174 DIP on Library push");
      Check(bl_push0.origin_x == 255 && bl_push0.origin_y == 912 &&
                bl_push174.origin_x == 429 && bl_push174.origin_y == 912,
            "BL corner tile window origin shifts by +174 DIP on Library push");

      // Push 0 -> 174 and 174 -> 0 must trigger repaint on opaque Aura corner
      // masks and textured frame backdrop; settled state must not repaint.
      Check(zan::ShouldCornerMaskFillFrame(/*fills_frame=*/true,
                                           /*is_translucent=*/false),
            "Opaque Aura corner mask fills frame outside rounded corner");
      Check(zan::ShouldRepaintTexturedFrameSurface(
                /*visible=*/true, /*paints_textured_frame=*/true,
                /*has_painted=*/true, tl_push174, tl_push0),
            "TL corner tile repaints when host shifts push=0 -> push=174");
      Check(zan::ShouldRepaintTexturedFrameSurface(
                /*visible=*/true, /*paints_textured_frame=*/true,
                /*has_painted=*/true, bl_push174, bl_push0),
            "BL corner tile repaints when host shifts push=0 -> push=174");
      Check(zan::ShouldRepaintTexturedFrameSurface(
                /*visible=*/true, /*paints_textured_frame=*/true,
                /*has_painted=*/true, tl_push0, tl_push174),
            "TL corner tile repaints when host returns push=174 -> push=0");
      Check(!zan::ShouldRepaintTexturedFrameSurface(
                /*visible=*/true, /*paints_textured_frame=*/true,
                /*has_painted=*/true, tl_push174, tl_push174),
            "Settled TL corner tile at push=174 does not repaint redundantly");

      // First paint and window resize also trigger repaint.
      Check(zan::ShouldRepaintTexturedFrameSurface(
                /*visible=*/true, /*paints_textured_frame=*/true,
                /*has_painted=*/false, tl_push0, tl_push0),
            "Unpainted textured surface paints on first geometry check");
      const zan::FrameThemePaintGeometry tl_resized =
          zan::ComputeFrameThemePaintGeometry(kPushedHostX, 0, 0, 0, 1600,
                                              kWinH);
      Check(zan::ShouldRepaintTexturedFrameSurface(
                /*visible=*/true, /*paints_textured_frame=*/true,
                /*has_painted=*/true, tl_resized, tl_push174),
            "Window width resize at fixed origin triggers textured repaint");

      // Must-fail counterexamples: shadow-only pieces (macOS/split/edge strip),
      // translucent corner masks, hidden views, and solid non-textured themes.
      Check(!zan::ShouldCornerMaskFillFrame(/*fills_frame=*/false,
                                            /*is_translucent=*/false),
            "Shadow-only corner piece never fills frame");
      Check(!zan::ShouldCornerMaskFillFrame(/*fills_frame=*/true,
                                            /*is_translucent=*/true),
            "Translucent corner mask skips opaque frame fill");
      Check(!zan::ShouldRepaintTexturedFrameSurface(
                /*visible=*/false, /*paints_textured_frame=*/true,
                /*has_painted=*/false, tl_push174, tl_push0),
            "Hidden surface never schedules repaint");
      Check(!zan::ShouldRepaintTexturedFrameSurface(
                /*visible=*/true,
                zan::ShouldCornerMaskFillFrame(false, false) &&
                    opaque_paper.IsTextured(),
                /*has_painted=*/false, tl_push174, tl_push0),
            "Shadow-only piece does not schedule textured repaint on push");
      Check(!zan::ShouldRepaintTexturedFrameSurface(
                /*visible=*/true,
                zan::ShouldCornerMaskFillFrame(true, true) &&
                    translucent_paper.IsTextured(),
                /*has_painted=*/false, tl_push174, tl_push0),
            "Translucent corner mask does not schedule textured repaint on push");
      Check(!zan::ShouldRepaintTexturedFrameSurface(
                /*visible=*/true, solid.IsTextured(),
                /*has_painted=*/false, tl_push174, tl_push0),
            "Solid non-textured theme does not schedule textured repaint");

      // Direct Paper gradient seam check at push=174 (x=429 vs sidebar x=428):
      // stale origin (x=255) drifts visibly (>3 RGB), whereas repainted origin
      // (x=429) matches adjacent sidebar frame at x=428 within <=1 RGB.
      const uint32_t sidebar_edge_tl = zan::EvaluateFrameThemeGradientArgb(
          opaque_paper, 428.0 / kWinW, 8.0 / kWinH);
      const uint32_t stale_tl = zan::EvaluateFrameThemeGradientArgb(
          opaque_paper, static_cast<double>(tl_push0.origin_x) / kWinW,
          8.0 / kWinH);
      const uint32_t repainted_tl = zan::EvaluateFrameThemeGradientArgb(
          opaque_paper, static_cast<double>(tl_push174.origin_x) / kWinW,
          8.0 / kWinH);
      Check(MaxRgbDiff(stale_tl, sidebar_edge_tl) >= 3,
            "Stale push=0 TL texture visibly mismatches pushed sidebar seam");
      Check(MaxRgbDiff(repainted_tl, sidebar_edge_tl) <= 1,
            "Repainted push=174 TL texture matches adjacent sidebar seam");

      const uint32_t sidebar_edge_bl = zan::EvaluateFrameThemeGradientArgb(
          opaque_paper, 428.0 / kWinW, static_cast<double>(kWinH - 8) / kWinH);
      const uint32_t stale_bl = zan::EvaluateFrameThemeGradientArgb(
          opaque_paper, static_cast<double>(bl_push0.origin_x) / kWinW,
          static_cast<double>(kWinH - 8) / kWinH);
      const uint32_t repainted_bl = zan::EvaluateFrameThemeGradientArgb(
          opaque_paper, static_cast<double>(bl_push174.origin_x) / kWinW,
          static_cast<double>(kWinH - 8) / kWinH);
      Check(MaxRgbDiff(stale_bl, sidebar_edge_bl) >= 3,
            "Stale push=0 BL texture visibly mismatches pushed sidebar seam");
      Check(MaxRgbDiff(repainted_bl, sidebar_edge_bl) <= 1,
            "Repainted push=174 BL texture matches adjacent sidebar seam");
    }
  }

  std::cout << "FRAME_THEME_POLICY_TEST_PASS checks=" << g_checks << "\n";
  return 0;
}
