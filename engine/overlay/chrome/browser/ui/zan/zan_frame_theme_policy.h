#ifndef CHROME_BROWSER_UI_ZAN_ZAN_FRAME_THEME_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_FRAME_THEME_POLICY_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace zan {

inline constexpr size_t kMaxFrameThemeStops = 3;
inline constexpr int kFrameThemeGradientWidth = 160;
inline constexpr int kFrameThemeGradientHeight = 160;

// Default Paper gradient endpoints (0xAARRGGBB, matching space_theme.pion).
inline constexpr uint32_t kPaperWarmLightArgb = 0xFFF9DDC1u;
inline constexpr uint32_t kPaperCoolLightArgb = 0xFFD5EAFFu;
inline constexpr uint32_t kPaperWarmDarkArgb = 0xFF392F2Bu;
inline constexpr uint32_t kPaperCoolDarkArgb = 0xFF191919u;

// Full-window Paper diagonal gradient parameters (0.24255 * 1630 / 465 = 0.85023).
inline constexpr double kPaperGradSlopeX = 0.85023;
inline constexpr double kPaperGradSlopeY = 0.23119;
inline constexpr double kPaperGradOffset = -0.04071;

// Paper and custom grain tile specs (1:1 with space_theme.pion).
inline constexpr int kPaperGrainPixels = 256;
inline constexpr double kPaperGrainTileDip = 128.0;
inline constexpr uint32_t kPaperGrainSeed = 0x396F7A19u;
inline constexpr uint8_t kPaperGrainMaxAlpha = 13;
inline constexpr int kCustomGrainPixels = 512;
inline constexpr double kCustomGrainTileDip = 256.0;
inline constexpr uint32_t kCustomGrainSeed = 0x2F6B3A1Du;
inline constexpr double kCustomGrainMaxAlpha = 0.5;
inline constexpr uint8_t kCustomGrainPeakAlpha = 44;

// Translucent Paper overlay policy per platform:
// - Dark mode (all platforms): 40% black scrim (matching Zen).
// - Light mode on macOS: clear so native NSVisualEffectView vibrancy shines
//   directly through unchanged.
// - Light mode on Windows: subtle Paper gradient tint (alpha 0.35) so Win11
//   Acrylic over dark wallpapers keeps the 8px top gap bright and avoids a
//   warm-to-cold jump when docking the Paper flyout, while staying translucent.
inline constexpr double kWinLightPaperTranslucentAlpha = 0.35;
inline constexpr uint32_t kDarkPaperTranslucentScrimArgb = 0x66000000u;

// Neutral opaque backdrop base colors used when a translucent Acrylic surface
// is forced opaque (e.g. ZanCompactTopbarView / ZanBarCardCutout floating over
// web ContentsWebView without reflowing the page). Because the bar must stay
// strictly opaque (alpha == 1.0) and cannot pass through live desktop DWM
// Acrylic directly, it lays down a neutral Win11 frosted base and composites
// the same 35% light Paper tint / 40% dark scrim as the sidebar for a smooth
// visual transition while keeping normal sidebar Acrylic unchanged.
inline constexpr uint32_t kForcedOpaqueBackdropLightArgb = 0xFFEBEAE6u;
inline constexpr uint32_t kForcedOpaqueBackdropDarkArgb = 0xFF202020u;

inline constexpr uint32_t ResolveForcedOpaqueBackdropBaseArgb(
    bool dark) noexcept {
  return dark ? kForcedOpaqueBackdropDarkArgb : kForcedOpaqueBackdropLightArgb;
}

enum class TranslucentPaperPaintMode {
  kClear,
  kDarkScrim,
  kPaperGradient,
};

inline constexpr TranslucentPaperPaintMode ResolveTranslucentPaperPaintMode(
    bool dark,
    bool is_windows) noexcept {
  if (dark) {
    return TranslucentPaperPaintMode::kDarkScrim;
  }
  return is_windows ? TranslucentPaperPaintMode::kPaperGradient
                    : TranslucentPaperPaintMode::kClear;
}

struct FrameThemeSpec {
  uint32_t solid_argb = 0xFFECEAE4u;
  std::array<uint32_t, kMaxFrameThemeStops> stops = {0xFFECEAE4u, 0u, 0u};
  uint8_t stop_count = 1;
  bool paper = false;
  bool dark = false;
  double grain = 0.0;
  bool translucent = false;
  double alpha = 1.0;
  double paper_alpha = 0.0;
  bool empty_card = false;
  bool translucent_surface_fallback = false;

  // Same white lift as shell_empty_card_fill in ntp_surface.pion.
  constexpr uint32_t EmptyCardLift() const {
    return dark ? 0x1AFFFFFFu : 0xADFFFFFFu;
  }

  constexpr bool IsTranslucent() const noexcept { return translucent; }
  constexpr bool HasPaperOverlay() const noexcept {
    return !paper && !dark && paper_alpha > 0.0001;
  }
  constexpr bool IsTextured() const noexcept {
    return empty_card || translucent_surface_fallback || paper ||
           stop_count >= 2 || grain > 0.0001 || HasPaperOverlay();
  }
  constexpr bool HasGradient() const noexcept { return paper || stop_count >= 2; }
  constexpr bool HasCustomGrain() const noexcept { return !paper && grain > 0.0001; }
  constexpr bool operator==(const FrameThemeSpec& o) const noexcept {
    const double d_pa = paper_alpha - o.paper_alpha;
    return empty_card == o.empty_card &&
           translucent_surface_fallback == o.translucent_surface_fallback &&
           solid_argb == o.solid_argb && stops == o.stops &&
           stop_count == o.stop_count && paper == o.paper && dark == o.dark &&
           grain == o.grain && translucent == o.translucent &&
           alpha == o.alpha && (d_pa < 0.0 ? -d_pa : d_pa) < 1e-4;
  }
};

inline constexpr FrameThemeSpec MakeSolidFrameTheme(uint32_t argb) noexcept {
  return FrameThemeSpec{argb, {argb, 0u, 0u}, 1, false, false, 0.0, false, 1.0, 0.0};
}

// The theme a surface reports with `setFrameColor`: its ground color, then up
// to kMaxFrameThemeStops gradient stops as 0xRRGGBB (none: the ground alone).
inline FrameThemeSpec MakeFrameThemeSpec(int r,
                                         int g,
                                         int b,
                                         bool paper,
                                         bool dark,
                                         double grain,
                                         const std::vector<int>& stops,
                                         bool translucent = false,
                                         double alpha = 1.0,
                                         double paper_alpha = 0.0) {
  const auto channel = [](int v) {
    return static_cast<uint32_t>(std::clamp(v, 0, 255));
  };
  FrameThemeSpec spec = MakeSolidFrameTheme(
      0xFF000000u | (channel(r) << 16) | (channel(g) << 8) | channel(b));
  spec.paper = paper;
  spec.dark = dark;
  spec.grain = std::clamp(grain, 0.0, 1.0);
  spec.translucent = translucent;
  spec.alpha = std::clamp(alpha, 0.0, 1.0);
  spec.paper_alpha = (spec.translucent && !spec.paper && !spec.dark)
                         ? std::clamp(paper_alpha, 0.0, 1.0)
                         : 0.0;
  uint8_t count = 0;
  for (int rgb : stops) {
    if (count >= kMaxFrameThemeStops) {
      break;
    }
    spec.stops[count++] = 0xFF000000u | (static_cast<uint32_t>(rgb) & 0xFFFFFFu);
  }
  if (count > 0) {
    spec.stop_count = count;
  }
  return spec;
}

inline constexpr double Clamp01(double v) noexcept {
  return v <= 0.0 ? 0.0 : (v >= 1.0 ? 1.0 : v);
}

// Opacity of the Windows light-mode Paper gradient tint overlaid on Win11
// Acrylic: 0 on non-Windows, dark mode, or opaque themes; 0.35 on pure Paper;
// and 0.35 * paper_alpha during light translucent Space<->Paper crossfades so
// crossing the 0.999 / 0.001 thresholds stays continuous.
inline constexpr double ResolveTranslucentPaperOverlayAlpha(
    const FrameThemeSpec& spec,
    bool is_windows) noexcept {
  if (!is_windows || !spec.IsTranslucent() || spec.dark) {
    return 0.0;
  }
  if (spec.paper) {
    return kWinLightPaperTranslucentAlpha;
  }
  if (!spec.HasPaperOverlay()) {
    return 0.0;
  }
  return kWinLightPaperTranslucentAlpha * Clamp01(spec.paper_alpha);
}

// Whether to paint the Paper grain noise overlay. Translucent surfaces and
// forced-opaque fallbacks converted from translucent Acrylic never paint Paper
// grain so they match the smooth frosted sidebar without coarse speckles.
inline constexpr bool ShouldPaintPaperGrain(const FrameThemeSpec& spec) noexcept {
  if (spec.IsTranslucent() || spec.translucent_surface_fallback) {
    return false;
  }
  return spec.paper || spec.HasPaperOverlay();
}

// Opacity of the Windows light-mode Paper gradient tint overlaid on a
// forced-opaque fallback surface (e.g. ZanCompactTopbarView / ZanBarCardCutout)
// converted from translucent Acrylic: matches ResolveTranslucentPaperOverlayAlpha
// (0.35 on pure Paper, 0.35 * paper_alpha during Space<->Paper crossfades) so
// the compact bar avoids 100%-saturated Paper tint and keeps Space<->Paper
// threshold crossings (0.999 / 0.001) continuous.
inline constexpr double ResolveForcedOpaquePaperOverlayAlpha(
    const FrameThemeSpec& spec,
    bool is_windows) noexcept {
  if (!is_windows || spec.IsTranslucent() ||
      !spec.translucent_surface_fallback || spec.dark) {
    return 0.0;
  }
  if (spec.paper) {
    return kWinLightPaperTranslucentAlpha;
  }
  if (!spec.HasPaperOverlay()) {
    return 0.0;
  }
  return kWinLightPaperTranslucentAlpha * Clamp01(spec.paper_alpha);
}

// Opacity of the Paper gradient + grain overlay on an explicitly opaque
// surface (not a translucent_surface_fallback) during a light Space<->Paper
// swipe: blends smoothly over the opaque custom fill.
inline constexpr double ResolveOpaquePaperOverlayAlpha(
    const FrameThemeSpec& spec) noexcept {
  if (spec.IsTranslucent() || spec.translucent_surface_fallback ||
      !spec.HasPaperOverlay()) {
    return 0.0;
  }
  return Clamp01(spec.paper_alpha);
}
inline constexpr uint8_t ArgbA(uint32_t c) noexcept { return static_cast<uint8_t>((c >> 24) & 0xFFu); }
inline constexpr uint8_t ArgbR(uint32_t c) noexcept { return static_cast<uint8_t>((c >> 16) & 0xFFu); }
inline constexpr uint8_t ArgbG(uint32_t c) noexcept { return static_cast<uint8_t>((c >> 8) & 0xFFu); }
inline constexpr uint8_t ArgbB(uint32_t c) noexcept { return static_cast<uint8_t>(c & 0xFFu); }
inline constexpr uint32_t PackArgb(uint8_t a, uint8_t r, uint8_t g, uint8_t b) noexcept {
  return (static_cast<uint32_t>(a) << 24) | (static_cast<uint32_t>(r) << 16) |
         (static_cast<uint32_t>(g) << 8) | static_cast<uint32_t>(b);
}

inline uint8_t MixChannel8(uint8_t a, uint8_t b, double t) noexcept {
  const double v = static_cast<double>(a) + (static_cast<double>(b) - static_cast<double>(a)) * Clamp01(t);
  return static_cast<uint8_t>(std::clamp(static_cast<int>(std::floor(v + 0.5)), 0, 255));
}

inline uint32_t MixArgbSrgb(uint32_t a, uint32_t b, double t) noexcept {
  return PackArgb(ArgbA(a), MixChannel8(ArgbR(a), ArgbR(b), t),
                  MixChannel8(ArgbG(a), ArgbG(b), t), MixChannel8(ArgbB(a), ArgbB(b), t));
}

// Invar `mb_fade_edge` smooth ramp: `1 - (1-t)^3 * (4 - 3*(1-t))`.
inline constexpr double SmoothFadeCurve(double t) noexcept {
  const double u = 1.0 - Clamp01(t);
  return 1.0 - u * u * u * (4.0 - 3.0 * u);
}

namespace detail {

inline double SrgbToLinear(double c) noexcept {
  const double a = std::abs(c);
  return a <= 0.04045 ? c / 12.92 : (c < 0.0 ? -1.0 : 1.0) * std::pow((a + 0.055) / 1.055, 2.4);
}
inline double LinearToSrgbClip(double v) noexcept {
  const double c = Clamp01(v);
  return c <= 0.0031308 ? 12.92 * c : 1.055 * std::pow(c, 1.0 / 2.4) - 0.055;
}
inline double SignedCbrt(double x) noexcept {
  return x == 0.0 ? 0.0 : (x < 0.0 ? -std::pow(-x, 1.0 / 3.0) : std::pow(x, 1.0 / 3.0));
}

struct OklabTriple {
  double l = 0.0, a = 0.0, b = 0.0;
};

inline OklabTriple ArgbToOklab(uint32_t c) noexcept {
  const double lr = SrgbToLinear(static_cast<double>(ArgbR(c)) / 255.0);
  const double lg = SrgbToLinear(static_cast<double>(ArgbG(c)) / 255.0);
  const double lb = SrgbToLinear(static_cast<double>(ArgbB(c)) / 255.0);
  const double l_ = SignedCbrt(0.4122214708 * lr + 0.5363325363 * lg + 0.0514459929 * lb);
  const double m_ = SignedCbrt(0.2119034982 * lr + 0.6806995451 * lg + 0.1073969566 * lb);
  const double s_ = SignedCbrt(0.0883024619 * lr + 0.2817188376 * lg + 0.6299787005 * lb);
  return OklabTriple{
      0.2104542553 * l_ + 0.7936177850 * m_ - 0.0040720468 * s_,
      1.9779984951 * l_ - 2.4285922050 * m_ + 0.4505937099 * s_,
      0.0259040371 * l_ + 0.7827717662 * m_ - 0.8086757660 * s_,
  };
}

inline uint32_t OklabToArgb(const OklabTriple& c) noexcept {
  const double l_ = c.l + 0.3963377774 * c.a + 0.2158037573 * c.b;
  const double m_ = c.l - 0.1055613458 * c.a - 0.0638541728 * c.b;
  const double s_ = c.l - 0.0894841775 * c.a - 1.2914855480 * c.b;
  const double l3 = l_ * l_ * l_, m3 = m_ * m_ * m_, s3 = s_ * s_ * s_;
  auto to_u8 = [](double v) -> uint8_t {
    return static_cast<uint8_t>(std::clamp(static_cast<int>(std::llround(LinearToSrgbClip(v) * 255.0)), 0, 255));
  };
  return PackArgb(0xFFu,
                  to_u8(4.0767416621 * l3 - 3.3077115913 * m3 + 0.2309699292 * s3),
                  to_u8(-1.2684380046 * l3 + 2.6097574011 * m3 - 0.3413193965 * s3),
                  to_u8(-0.0041960863 * l3 - 0.7034186147 * m3 + 1.7076147010 * s3));
}

inline uint32_t MixArgbOklab(uint32_t a, double t, uint32_t b) noexcept {
  const double k = Clamp01(t);
  const OklabTriple la = ArgbToOklab(a), lb = ArgbToOklab(b);
  return OklabToArgb({la.l * k + lb.l * (1.0 - k), la.a * k + lb.a * (1.0 - k), la.b * k + lb.b * (1.0 - k)});
}

inline uint32_t Xorshift32(uint32_t state) noexcept {
  state ^= (state << 13);
  state ^= (state >> 17);
  state ^= (state << 5);
  return state;
}

}  // namespace detail

inline std::array<uint32_t, 12> BuildPaperGradientStops(bool dark) noexcept {
  const uint32_t warm = dark ? kPaperWarmDarkArgb : kPaperWarmLightArgb;
  const uint32_t cool = dark ? kPaperCoolDarkArgb : kPaperCoolLightArgb;
  std::array<uint32_t, 12> stops{};
  for (size_t i = 0; i < stops.size(); ++i) {
    stops[i] = detail::MixArgbOklab(cool, std::min(1.0, static_cast<double>(i) / (11.0 * 0.75)), warm);
  }
  return stops;
}

inline uint32_t EvaluatePaperGradientArgb(const std::array<uint32_t, 12>& paper_stops,
                                          double nx,
                                          double ny) noexcept {
  const double t = Clamp01(Clamp01(nx) * kPaperGradSlopeX + Clamp01(ny) * kPaperGradSlopeY + kPaperGradOffset);
  const double stop_pos = t * 11.0;
  const size_t idx = stop_pos >= 11.0 ? 10u : static_cast<size_t>(std::floor(stop_pos));
  return MixArgbSrgb(paper_stops[idx], paper_stops[idx + 1], stop_pos - static_cast<double>(idx));
}

inline uint32_t EvaluateFrameThemeGradientArgb(
    const FrameThemeSpec& spec,
    double nx,
    double ny,
    const std::array<uint32_t, 12>* precomputed_paper_stops = nullptr) noexcept {
  if (spec.paper) {
    if (precomputed_paper_stops) {
      return EvaluatePaperGradientArgb(*precomputed_paper_stops, nx, ny);
    }
    const auto stops = BuildPaperGradientStops(spec.dark);
    return EvaluatePaperGradientArgb(stops, nx, ny);
  }
  if (spec.stop_count == 0) {
    return spec.solid_argb;
  }
  uint32_t c = spec.stops[0];
  const size_t count = std::min<size_t>(spec.stop_count, kMaxFrameThemeStops);
  if (count >= 2) {
    c = MixArgbSrgb(c, spec.stops[count - 1], SmoothFadeCurve(nx));
  }
  if (count >= 3) {
    c = MixArgbSrgb(c, spec.stops[1], SmoothFadeCurve(ny));
  }
  return c;
}

// Evaluates the final strictly-opaque (0xFF......) color painted by the
// forced-opaque compact topbar at normalized window coordinates (nx, ny),
// matching PaintZanFrameTheme's exact compositing order for both translucent
// fallback surfaces (neutral backdrop base + 0.35 light Paper tint / 40% dark
// scrim / custom alpha + optional empty-page lift) and explicitly opaque
// themes. Used by caption-button contrast sampling so glyph contrast tracks
// the actual painted compact header pixels.
inline uint32_t EvaluateForcedOpaqueCompactBackdropArgb(
    const FrameThemeSpec& spec,
    double nx,
    double ny,
    bool is_windows,
    bool empty_page = false) noexcept {
  const bool uses_fallback =
      spec.IsTranslucent() || spec.translucent_surface_fallback;
  uint32_t color = 0xFF000000u;

  if (uses_fallback) {
    FrameThemeSpec eff = spec;
    eff.translucent_surface_fallback = true;
    eff.translucent = false;

    color = ResolveForcedOpaqueBackdropBaseArgb(eff.dark);
    if (eff.paper) {
      switch (ResolveTranslucentPaperPaintMode(eff.dark, is_windows)) {
        case TranslucentPaperPaintMode::kClear:
          break;
        case TranslucentPaperPaintMode::kDarkScrim:
          color = MixArgbSrgb(
              color, 0xFF000000u,
              static_cast<double>(ArgbA(kDarkPaperTranslucentScrimArgb)) /
                  255.0);
          break;
        case TranslucentPaperPaintMode::kPaperGradient: {
          const double overlay_alpha =
              ResolveForcedOpaquePaperOverlayAlpha(eff, is_windows);
          if (overlay_alpha > 0.0) {
            const uint32_t paper_rgb =
                EvaluateFrameThemeGradientArgb(eff, nx, ny);
            color = MixArgbSrgb(color, paper_rgb, overlay_alpha);
          }
          break;
        }
      }
    } else {
      const double base_alpha = Clamp01(eff.alpha);
      if (base_alpha > 0.0) {
        const uint32_t fill_rgb =
            eff.HasGradient() ? EvaluateFrameThemeGradientArgb(eff, nx, ny)
                              : eff.solid_argb;
        color = MixArgbSrgb(color, fill_rgb, base_alpha);
      }
      const double overlay_alpha =
          ResolveForcedOpaquePaperOverlayAlpha(eff, is_windows);
      if (overlay_alpha > 0.0) {
        FrameThemeSpec light_paper = MakeSolidFrameTheme(color);
        light_paper.paper = true;
        light_paper.dark = false;
        const uint32_t paper_rgb =
            EvaluateFrameThemeGradientArgb(light_paper, nx, ny);
        color = MixArgbSrgb(color, paper_rgb, overlay_alpha);
      }
    }
    if (empty_page || eff.empty_card) {
      color = MixArgbSrgb(
          color, 0xFFFFFFFFu,
          static_cast<double>(ArgbA(eff.EmptyCardLift())) / 255.0);
    }
    return color;
  }

  color = spec.HasGradient() ? EvaluateFrameThemeGradientArgb(spec, nx, ny)
                             : spec.solid_argb;
  const double opaque_overlay = ResolveOpaquePaperOverlayAlpha(spec);
  if (opaque_overlay > 0.0) {
    FrameThemeSpec light_paper = MakeSolidFrameTheme(color);
    light_paper.paper = true;
    light_paper.dark = false;
    const uint32_t paper_rgb =
        EvaluateFrameThemeGradientArgb(light_paper, nx, ny);
    color = MixArgbSrgb(color, paper_rgb, opaque_overlay);
  }
  if (spec.empty_card) {
    color = MixArgbSrgb(
        color, 0xFFFFFFFFu,
        static_cast<double>(ArgbA(spec.EmptyCardLift())) / 255.0);
  }
  return color;
}

inline std::vector<uint32_t> RenderFrameThemeGradientArgb(
    const FrameThemeSpec& spec,
    int width = kFrameThemeGradientWidth,
    int height = kFrameThemeGradientHeight) {
  const int w = std::max(1, width), h = std::max(1, height);
  std::vector<uint32_t> pixels(static_cast<size_t>(w) * static_cast<size_t>(h));
  const auto paper_stops = spec.paper ? BuildPaperGradientStops(spec.dark) : std::array<uint32_t, 12>{};
  const double denom_x = w > 1 ? static_cast<double>(w - 1) : 1.0;
  const double denom_y = h > 1 ? static_cast<double>(h - 1) : 1.0;
  for (int y = 0; y < h; ++y) {
    const double ny = static_cast<double>(y) / denom_y;
    const size_t row_off = static_cast<size_t>(y) * static_cast<size_t>(w);
    for (int x = 0; x < w; ++x) {
      pixels[row_off + static_cast<size_t>(x)] = EvaluateFrameThemeGradientArgb(
          spec, static_cast<double>(x) / denom_x, ny, spec.paper ? &paper_stops : nullptr);
    }
  }
  return pixels;
}

inline std::vector<uint32_t> GeneratePaperGrainTileArgb() {
  constexpr size_t kCount = static_cast<size_t>(kPaperGrainPixels) * static_cast<size_t>(kPaperGrainPixels);
  std::vector<uint32_t> pixels(kCount, 0u);
  uint32_t state = kPaperGrainSeed;
  for (size_t i = 0; i < kCount; ++i) {
    state = detail::Xorshift32(state);
    if ((state & 0xFFu) < 48u) {
      const uint8_t alpha = static_cast<uint8_t>(kPaperGrainMaxAlpha - static_cast<uint8_t>((state >> 8) & 0x3u));
      pixels[i] = PackArgb(alpha, 0u, 0u, 0u);
    }
  }
  return pixels;
}

inline std::vector<uint32_t> GenerateCustomGrainTileArgb() {
  constexpr size_t kCount = static_cast<size_t>(kCustomGrainPixels) * static_cast<size_t>(kCustomGrainPixels);
  std::vector<uint32_t> pixels(kCount, 0u);
  uint32_t state = kCustomGrainSeed;
  for (size_t i = 0; i < kCount; ++i) {
    state = detail::Xorshift32(state);
    const uint32_t r = state & 0xFFu, a = (state >> 8) & 0xFFu;
    if (r < 110u) {
      const uint8_t alpha = static_cast<uint8_t>(16u + (a * (kCustomGrainPeakAlpha - 16u)) / 255u);
      const uint8_t rgb = r < 40u ? alpha : 0u;
      pixels[i] = PackArgb(alpha, rgb, rgb, rgb);
    }
  }
  return pixels;
}

inline uint32_t SampleWindowGrainTileArgb(const std::vector<uint32_t>& tile_pixels,
                                          int tile_px,
                                          double tile_dip,
                                          double win_x,
                                          double win_y) noexcept {
  if (tile_pixels.empty() || tile_px <= 0 || tile_dip <= 0.0) {
    return 0u;
  }
  auto wrap = [&](double v) -> int {
    double m = std::fmod(v, tile_dip);
    if (m < 0.0) {
      m += tile_dip;
    }
    return std::clamp(static_cast<int>(std::floor((m / tile_dip) * static_cast<double>(tile_px))), 0, tile_px - 1);
  };
  const size_t offset = static_cast<size_t>(wrap(win_y)) * static_cast<size_t>(tile_px) + static_cast<size_t>(wrap(win_x));
  return offset < tile_pixels.size() ? tile_pixels[offset] : 0u;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_FRAME_THEME_POLICY_H_
