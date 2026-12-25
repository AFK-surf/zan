#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SPLIT_HEADER_COLOR_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SPLIT_HEADER_COLOR_POLICY_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace zan {

// Top strip sampled from the web viewport in DIP, downscaled on GPU to a tiny
// 32x2 RGBA bitmap (256 bytes readback) so memory/CPU overhead stays negligible.
inline constexpr int kSplitHeaderSampleStripDip = 8;
inline constexpr int kSplitHeaderSampleWidth = 32;
inline constexpr int kSplitHeaderSampleHeight = 2;
inline constexpr size_t kSplitHeaderSampleMaxPixels =
    static_cast<size_t>(kSplitHeaderSampleWidth * kSplitHeaderSampleHeight);

// Pure event-driven settle & throttle timings (zero periodic polling).
inline constexpr int kSplitHeaderScrollSettleMs = 180;
inline constexpr int kSplitHeaderSmoothScrollSettleMs = 550;
inline constexpr int kSplitHeaderResizeSettleMs = 200;
inline constexpr int kSplitHeaderLoadSettleMs = 350;
inline constexpr int kSplitHeaderNavSampleMs = 120;
inline constexpr int kSplitHeaderThemeSampleMs = 80;
inline constexpr int kSplitHeaderMinCooldownMs = 300;
inline constexpr int kSplitHeaderCaptureTimeoutMs = 500;
inline constexpr int kSplitHeaderInFlightStaleMs = 1000;
inline constexpr int kSplitHeaderColorChangeThreshold = 4;

// Virtual key codes (VKEY_*) that commonly scroll the viewport without wheel events.
constexpr bool IsSplitHeaderScrollKeyCode(int windows_key_code) {
  switch (windows_key_code) {
    case 0x20:  // Space
    case 0x21:  // PageUp (VKEY_PRIOR)
    case 0x22:  // PageDown (VKEY_NEXT)
    case 0x23:  // End
    case 0x24:  // Home
    case 0x26:  // ArrowUp
    case 0x28:  // ArrowDown
      return true;
    default:
      return false;
  }
}

struct SplitHeaderSampleRect {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;
  constexpr bool empty() const { return w <= 0 || h <= 0; }
};

constexpr SplitHeaderSampleRect PlanSplitHeaderSampleRect(int view_w,
                                                          int view_h) {
  if (view_w < 16 || view_h < 8) return {};
  const int strip_h =
      view_h < kSplitHeaderSampleStripDip ? view_h : kSplitHeaderSampleStripDip;
  return {0, 0, view_w, strip_h};
}

constexpr bool ShouldSampleSplitHeader(bool mounted,
                                       bool visible,
                                       bool window_visible,
                                       bool window_minimized,
                                       bool has_contents,
                                       bool is_placeholder,
                                       bool is_discarded,
                                       bool is_crashed,
                                       bool in_flight) {
  return mounted && visible && window_visible && !window_minimized &&
         has_contents && !is_placeholder && !is_discarded && !is_crashed &&
         !in_flight;
}

constexpr int PlanSplitHeaderSampleDelayMs(int64_t now_ms,
                                           int64_t last_sample_ms,
                                           int requested_delay_ms) {
  const int req = requested_delay_ms > 0 ? requested_delay_ms : 0;
  if (last_sample_ms <= 0 || now_ms <= 0) return req;
  const int64_t elapsed = now_ms - last_sample_ms;
  if (elapsed >= kSplitHeaderMinCooldownMs) return req;
  const int remaining = static_cast<int>(kSplitHeaderMinCooldownMs - elapsed);
  return remaining > req ? remaining : req;
}

constexpr int SplitHeaderMaxChannelDelta(uint32_t a_rgb, uint32_t b_rgb) {
  const int ar = static_cast<int>((a_rgb >> 16) & 0xFFu);
  const int ag = static_cast<int>((a_rgb >> 8) & 0xFFu);
  const int ab = static_cast<int>(a_rgb & 0xFFu);
  const int br = static_cast<int>((b_rgb >> 16) & 0xFFu);
  const int bg = static_cast<int>((b_rgb >> 8) & 0xFFu);
  const int bb = static_cast<int>(b_rgb & 0xFFu);
  const int dr = ar > br ? ar - br : br - ar;
  const int dg = ag > bg ? ag - bg : bg - ag;
  const int db = ab > bb ? ab - bb : bb - ab;
  const int m = dr > dg ? dr : dg;
  return m > db ? m : db;
}

constexpr bool ShouldAcceptSampledColor(std::optional<uint32_t> current_rgb,
                                        uint32_t candidate_rgb) {
  const uint32_t masked = candidate_rgb & 0xFFFFFFu;
  if (!current_rgb.has_value()) return true;
  return SplitHeaderMaxChannelDelta(*current_rgb & 0xFFFFFFu, masked) >=
         kSplitHeaderColorChangeThreshold;
}

// Extracts the dominant top-edge color (opaque 0x00RRGGBB) from up to 64 ARGB
// pixels (`SkColor` 0xAARRGGBB). Uses a 4-bit-per-channel quantized mode plus
// local cluster averaging (+/-24 per channel) so logos/text in the top bar are
// ignored while subtle gradients stay faithful to the actual rendered edge.
constexpr std::optional<uint32_t> ExtractSplitHeaderColor(
    std::span<const uint32_t> argb_pixels) {
  if (argb_pixels.empty()) return std::nullopt;
  const size_t n = argb_pixels.size() <= kSplitHeaderSampleMaxPixels
                       ? argb_pixels.size()
                       : kSplitHeaderSampleMaxPixels;

  struct Bucket {
    uint16_t key = 0;
    uint16_t count = 0;
    uint32_t r_sum = 0;
    uint32_t g_sum = 0;
    uint32_t b_sum = 0;
  };

  std::array<Bucket, kSplitHeaderSampleMaxPixels> buckets{};
  size_t bucket_count = 0;
  size_t opaque_count = 0;

  for (size_t i = 0; i < n; ++i) {
    const uint32_t p = argb_pixels[i];
    const uint32_t a = (p >> 24) & 0xFFu;
    if (a < 128u) continue;
    ++opaque_count;
    const uint32_t r = (p >> 16) & 0xFFu;
    const uint32_t g = (p >> 8) & 0xFFu;
    const uint32_t b = p & 0xFFu;
    const uint16_t key = static_cast<uint16_t>(((r >> 4) << 8) | ((g >> 4) << 4) |
                                               (b >> 4));
    bool found = false;
    for (size_t j = 0; j < bucket_count; ++j) {
      if (buckets[j].key == key) {
        buckets[j].count += 1;
        buckets[j].r_sum += r;
        buckets[j].g_sum += g;
        buckets[j].b_sum += b;
        found = true;
        break;
      }
    }
    if (!found && bucket_count < buckets.size()) {
      buckets[bucket_count++] = Bucket{key, 1, r, g, b};
    }
  }

  // Require at least half the strip to be opaque; otherwise keep default bg.
  if (opaque_count == 0 || opaque_count * 2 < n || bucket_count == 0) {
    return std::nullopt;
  }

  size_t best_idx = 0;
  for (size_t j = 1; j < bucket_count; ++j) {
    if (buckets[j].count > buckets[best_idx].count) {
      best_idx = j;
    }
  }

  const uint32_t mode_r = buckets[best_idx].r_sum / buckets[best_idx].count;
  const uint32_t mode_g = buckets[best_idx].g_sum / buckets[best_idx].count;
  const uint32_t mode_b = buckets[best_idx].b_sum / buckets[best_idx].count;
  const uint32_t mode_rgb = (mode_r << 16) | (mode_g << 8) | mode_b;

  uint32_t sum_r = 0;
  uint32_t sum_g = 0;
  uint32_t sum_b = 0;
  uint32_t cluster_n = 0;
  for (size_t i = 0; i < n; ++i) {
    const uint32_t p = argb_pixels[i];
    if (((p >> 24) & 0xFFu) < 128u) continue;
    const uint32_t rgb = p & 0xFFFFFFu;
    if (SplitHeaderMaxChannelDelta(rgb, mode_rgb) <= 24) {
      sum_r += (rgb >> 16) & 0xFFu;
      sum_g += (rgb >> 8) & 0xFFu;
      sum_b += rgb & 0xFFu;
      ++cluster_n;
    }
  }

  if (cluster_n == 0) return mode_rgb;
  const uint32_t r = (sum_r + cluster_n / 2u) / cluster_n;
  const uint32_t g = (sum_g + cluster_n / 2u) / cluster_n;
  const uint32_t b = (sum_b + cluster_n / 2u) / cluster_n;
  return (r << 16) | (g << 8) | b;
}

}  // namespace zan
#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SPLIT_HEADER_COLOR_POLICY_H_
