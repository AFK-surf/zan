#ifndef CHROME_BROWSER_UI_ZAN_ZAN_TOAST_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_TOAST_POLICY_H_

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>

namespace zan {

inline constexpr int kZanToastMarginTrailingDip = 24;
inline constexpr int kZanToastMarginTopDip = 24;
inline constexpr int kZanToastHeightDip = 36;
inline constexpr int kZanToastCornerRadiusDip = 12;
inline constexpr int kZanToastShadowPadDip = 24;
inline constexpr int kZanToastMinWidthDip = 140;
inline constexpr int kZanToastMaxWidthDip = 340;
inline constexpr int kZanToastDurationMs = 1800;

// Warm amber fallback matching Arc/Zen toast styling when no Space color is set.
inline constexpr uint32_t kZanToastDefaultFillArgb = 0xFFE87A14u;
inline constexpr uint32_t kZanToastDarkInkArgb = 0xFF141414u;
inline constexpr uint32_t kZanToastLightInkArgb = 0xFFFFFFFFu;

struct ToastColors {
  uint32_t fill_argb = kZanToastDefaultFillArgb;
  uint32_t ink_argb = kZanToastDarkInkArgb;
  uint32_t badge_fill_argb = 0x26FFFFFFu;
  uint32_t border_argb = 0x28000000u;
};

struct ToastBounds {
  // Outer translucent widget bounds in screen DIPs (includes shadow padding).
  int widget_x = 0;
  int widget_y = 0;
  int widget_w = 0;
  int widget_h = 0;
  // Pill rectangle inside the widget in local DIPs.
  int pill_x = 0;
  int pill_y = 0;
  int pill_w = 0;
  int pill_h = 0;
};

namespace detail {

inline double SrgbToLinear(uint8_t c) {
  const double v = static_cast<double>(c) / 255.0;
  return v <= 0.04045 ? (v / 12.92) : std::pow((v + 0.055) / 1.055, 2.4);
}

inline double RelativeLuminance(uint32_t argb) {
  const uint8_t r = static_cast<uint8_t>((argb >> 16) & 0xFFu);
  const uint8_t g = static_cast<uint8_t>((argb >> 8) & 0xFFu);
  const uint8_t b = static_cast<uint8_t>(argb & 0xFFu);
  return 0.2126 * SrgbToLinear(r) + 0.7152 * SrgbToLinear(g) +
         0.0722 * SrgbToLinear(b);
}

inline uint32_t MixOpaqueRgb(uint32_t a, uint32_t b, double t) {
  const double clamped = std::clamp(t, 0.0, 1.0);
  auto mix_ch = [clamped](uint8_t c0, uint8_t c1) -> uint32_t {
    const double v =
        static_cast<double>(c0) + (static_cast<double>(c1) - c0) * clamped;
    return static_cast<uint32_t>(std::clamp(std::lround(v), 0L, 255L));
  };
  const uint32_t r = mix_ch(static_cast<uint8_t>((a >> 16) & 0xFFu),
                            static_cast<uint8_t>((b >> 16) & 0xFFu));
  const uint32_t g = mix_ch(static_cast<uint8_t>((a >> 8) & 0xFFu),
                            static_cast<uint8_t>((b >> 8) & 0xFFu));
  const uint32_t bl = mix_ch(static_cast<uint8_t>(a & 0xFFu),
                             static_cast<uint8_t>(b & 0xFFu));
  return 0xFF000000u | (r << 16) | (g << 8) | bl;
}

}  // namespace detail

inline double ToastContrastRatio(uint32_t argb_a, uint32_t argb_b) {
  const double l1 = detail::RelativeLuminance(argb_a);
  const double l2 = detail::RelativeLuminance(argb_b);
  const double hi = std::max(l1, l2);
  const double lo = std::min(l1, l2);
  return (hi + 0.05) / (lo + 0.05);
}

// Converts Chromium 0xAARRGGBB SkColor to Pion/Invar 0xRRGGBBAA color integer.
inline uint32_t ArgbToRgba(uint32_t argb) {
  const uint32_t a = (argb >> 24) & 0xFFu;
  return ((argb & 0x00FFFFFFu) << 8) | a;
}

// Computes an opaque Space-tinted pill fill and WCAG AA (>= 4.5:1) foreground
// ink, gently adjusting fill brightness only if the raw Space color falls in
// the mid-luminance gap where neither dark nor light ink hits 4.5:1.
// The badge tint shifts away from ink so badge iconography strictly exceeds
// 4.5:1 contrast across all 16,777,216 opaque inputs.
inline ToastColors ComputeToastColors(std::optional<uint32_t> space_frame_argb) {
  uint32_t fill = kZanToastDefaultFillArgb;
  if (space_frame_argb.has_value() && ((*space_frame_argb >> 24) & 0xFFu) > 0) {
    fill = 0xFF000000u | (*space_frame_argb & 0x00FFFFFFu);
  }
  const double c_dark = ToastContrastRatio(fill, kZanToastDarkInkArgb);
  const double c_light = ToastContrastRatio(fill, kZanToastLightInkArgb);
  const bool use_dark_ink = c_dark >= c_light;
  const uint32_t ink =
      use_dark_ink ? kZanToastDarkInkArgb : kZanToastLightInkArgb;
  const uint32_t push_target = use_dark_ink ? 0xFFFFFFFFu : 0xFF000000u;
  uint32_t adjusted = fill;
  for (int step = 1; step <= 12 && ToastContrastRatio(adjusted, ink) < 4.5;
       ++step) {
    adjusted = detail::MixOpaqueRgb(fill, push_target, 0.06 * step);
  }
  ToastColors out;
  out.fill_argb = adjusted;
  out.ink_argb = ink;
  out.badge_fill_argb = use_dark_ink ? 0x26FFFFFFu : 0x24000000u;
  out.border_argb = use_dark_ink ? 0x28000000u : 0x2EFFFFFFu;
  return out;
}

// Deterministic width estimator for the Pion/Invar toast pill (in DIPs),
// avoiding Chromium Views text measurement on the host side.
inline int EstimateToastPillWidthDip(std::string_view message) {
  int text_w = 0;
  for (size_t i = 0; i < message.size();) {
    const unsigned char c = static_cast<unsigned char>(message[i]);
    if (c < 0x80u) {
      text_w += (c == 'i' || c == 'l' || c == '!' || c == '.' || c == ' ')
                    ? 5
                    : 8;
      ++i;
    } else if ((c & 0xE0u) == 0xC0u) {
      text_w += 9;
      i += 2;
    } else if ((c & 0xF0u) == 0xE0u) {
      text_w += 13;
      i += 3;
    } else {
      text_w += 14;
      i += 4;
    }
  }
  // 10px leading + 22px badge + 8px gap + text + 14px trailing + 8px breathing.
  return std::clamp(62 + text_w, kZanToastMinWidthDip, kZanToastMaxWidthDip);
}

// Computes screen coordinates for the non-activating top-trailing toast pill.
// Guarantees both the outer translucent widget and inner pill stay strictly
// within [anchor_x, anchor_x + anchor_w] x [anchor_y, anchor_y + anchor_h]
// for every positive anchor size, LTR/RTL, and negative screen coordinates.
inline ToastBounds ComputeToastBoundsInScreen(int anchor_x,
                                              int anchor_y,
                                              int anchor_w,
                                              int anchor_h,
                                              int preferred_pill_w,
                                              int top_inset_dip,
                                              bool is_rtl) {
  ToastBounds out;
  if (anchor_w <= 0 || anchor_h <= 0) {
    return out;
  }
  const int safe_top_inset = std::max(0, top_inset_dip);
  const int pad = std::min(
      kZanToastShadowPadDip,
      std::min((anchor_w - 1) / 2, (anchor_h - 1) / 2));
  const int max_pill_w_fit = std::max(1, anchor_w - 2 * pad);
  const int max_pill_w_margin =
      anchor_w - 2 * kZanToastMarginTrailingDip > 0
          ? std::min(max_pill_w_fit, anchor_w - 2 * kZanToastMarginTrailingDip)
          : max_pill_w_fit;
  const int max_w = std::max(1, std::min(kZanToastMaxWidthDip, max_pill_w_margin));
  const int clamped_min_w = std::min(kZanToastMinWidthDip, max_w);
  const int pill_w = std::clamp(preferred_pill_w, clamped_min_w, max_w);
  const int pill_h = std::min(kZanToastHeightDip, std::max(1, anchor_h - 2 * pad));

  const int widget_w = pill_w + 2 * pad;
  const int widget_h = pill_h + 2 * pad;

  const int64_t max_rel_x =
      std::max<int64_t>(0, static_cast<int64_t>(anchor_w) - widget_w);
  const int64_t desired_rel_x =
      is_rtl ? (static_cast<int64_t>(kZanToastMarginTrailingDip) - pad)
             : (static_cast<int64_t>(anchor_w) - kZanToastMarginTrailingDip -
                pill_w - pad);
  const int64_t rel_x = std::clamp<int64_t>(desired_rel_x, 0, max_rel_x);

  const int64_t max_rel_y =
      std::max<int64_t>(0, static_cast<int64_t>(anchor_h) - widget_h);
  const int64_t desired_rel_y =
      static_cast<int64_t>(safe_top_inset) + kZanToastMarginTopDip - pad;
  const int64_t rel_y = std::clamp<int64_t>(desired_rel_y, 0, max_rel_y);

  const int64_t kIntMin = static_cast<int64_t>(std::numeric_limits<int>::min());
  const int64_t kIntMax = static_cast<int64_t>(std::numeric_limits<int>::max());
  out.widget_x = static_cast<int>(std::clamp<int64_t>(
      static_cast<int64_t>(anchor_x) + rel_x, kIntMin, kIntMax));
  out.widget_y = static_cast<int>(std::clamp<int64_t>(
      static_cast<int64_t>(anchor_y) + rel_y, kIntMin, kIntMax));
  out.widget_w = widget_w;
  out.widget_h = widget_h;
  out.pill_x = pad;
  out.pill_y = pad;
  out.pill_w = pill_w;
  out.pill_h = pill_h;
  return out;
}

// Matches Chromium's GURL::IsAboutBlank() semantics for canonical specs:
// "about:blank" with optional trailing '/' followed by end, '?query', or '#ref'.
inline bool IsAboutBlankSpec(std::string_view url) {
  constexpr std::string_view kPrefix = "about:blank";
  if (url.size() < kPrefix.size() ||
      url.substr(0, kPrefix.size()) != kPrefix) {
    return false;
  }
  std::string_view rest = url.substr(kPrefix.size());
  if (!rest.empty() && rest.front() == '/') {
    rest.remove_prefix(1);
  }
  return rest.empty() || rest.front() == '?' || rest.front() == '#';
}

// Matches Chromium's internal New Tab Page scheme + host URLs
// (chrome://newtab, chrome://new-tab-page, chrome://new-tab-page-third-party,
// chrome-native://newtab) with any trailing path, '?query', or '#fragment'.
inline bool IsInternalNewTabUrlSpec(std::string_view url) {
  constexpr std::string_view kChromePrefix = "chrome://";
  constexpr std::string_view kChromeNativePrefix = "chrome-native://";
  std::string_view rest;
  if (url.size() > kChromePrefix.size() &&
      url.substr(0, kChromePrefix.size()) == kChromePrefix) {
    rest = url.substr(kChromePrefix.size());
  } else if (url.size() > kChromeNativePrefix.size() &&
             url.substr(0, kChromeNativePrefix.size()) == kChromeNativePrefix) {
    rest = url.substr(kChromeNativePrefix.size());
  } else {
    return false;
  }
  const size_t host_end = rest.find_first_of("/?#");
  const std::string_view host =
      host_end == std::string_view::npos ? rest : rest.substr(0, host_end);
  return host == "newtab" || host == "new-tab-page" ||
         host == "new-tab-page-third-party";
}

// Rejects empty / blank / internal New Tab URLs so Ctrl/Cmd+Shift+C on a blank
// tab never clobbers the user's clipboard with about:blank or chrome://newtab/.
inline bool ShouldCopyTabUrl(std::string_view url) {
  if (url.empty() || IsAboutBlankSpec(url) || IsInternalNewTabUrlSpec(url)) {
    return false;
  }
  return true;
}

enum class ResetPinnedTabAction {
  kNone,
  kResetToOrigin,
  kUnload,
};

// Zen-style pinned tab reset policy:
// - Non-pinned tabs: no-op (`kNone`).
// - Pinned tab navigated away from its recorded pinned origin URL: reload the
//   origin URL (`kResetToOrigin`).
// - Pinned tab already at its origin URL (or without a distinct origin URL):
//   discard/unload its WebContents (`kUnload`).
inline ResetPinnedTabAction DecideResetPinnedTabAction(
    bool is_pinned,
    std::string_view current_url,
    std::string_view origin_url) {
  if (!is_pinned) {
    return ResetPinnedTabAction::kNone;
  }
  if (!origin_url.empty() && origin_url != current_url) {
    return ResetPinnedTabAction::kResetToOrigin;
  }
  return ResetPinnedTabAction::kUnload;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_TOAST_POLICY_H_
