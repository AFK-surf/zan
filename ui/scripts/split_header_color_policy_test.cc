#include "chrome/browser/ui/zan/zan_split_header_color_policy.h"

#include <array>
#include <cassert>
#include <cstdint>

int main() {
  using namespace zan;

  // 1. Sample rect planning: top 8 DIP strip, empty for tiny viewports.
  static_assert(PlanSplitHeaderSampleRect(15, 400).empty());
  static_assert(PlanSplitHeaderSampleRect(400, 7).empty());
  constexpr auto r = PlanSplitHeaderSampleRect(720, 900);
  static_assert(!r.empty() && r.x == 0 && r.y == 0 && r.w == 720 && r.h == 8);

  // 2. Sampling gate: zero work when hidden, minimized, non-split, or in-flight.
  static_assert(ShouldSampleSplitHeader(true, true, true, false, true, false,
                                        false, false, false));
  static_assert(!ShouldSampleSplitHeader(false, true, true, false, true, false,
                                         false, false, false));
  static_assert(!ShouldSampleSplitHeader(true, false, true, false, true, false,
                                         false, false, false));
  static_assert(!ShouldSampleSplitHeader(true, true, false, false, true, false,
                                         false, false, false));
  static_assert(!ShouldSampleSplitHeader(true, true, true, true, true, false,
                                         false, false, false));
  static_assert(!ShouldSampleSplitHeader(true, true, true, false, false, false,
                                         false, false, false));
  static_assert(!ShouldSampleSplitHeader(true, true, true, false, true, true,
                                         false, false, false));
  static_assert(!ShouldSampleSplitHeader(true, true, true, false, true, false,
                                         true, false, false));
  static_assert(!ShouldSampleSplitHeader(true, true, true, false, true, false,
                                         false, true, false));
  static_assert(!ShouldSampleSplitHeader(true, true, true, false, true, false,
                                         false, false, true));

  // 3. Cooldown throttle.
  static_assert(PlanSplitHeaderSampleDelayMs(1000, 900, 80) == 200);
  static_assert(PlanSplitHeaderSampleDelayMs(1000, 900, 250) == 250);
  static_assert(PlanSplitHeaderSampleDelayMs(1500, 900, 80) == 80);

  // 4. Hysteresis rejects <=3 subpixel jitter, accepts >=4 real change.
  static_assert(ShouldAcceptSampledColor(std::nullopt, 0x203040u));
  static_assert(!ShouldAcceptSampledColor(0x203040u, 0x223143u));
  static_assert(ShouldAcceptSampledColor(0x203040u, 0x243040u));

  // 5. Dominant color ignores logo outliers on a solid dark header.
  std::array<uint32_t, 64> dark_with_logo{};
  dark_with_logo.fill(0xFF0D1117u);
  for (size_t i = 0; i < 8; ++i) dark_with_logo[i] = 0xFFFFFFFFu;
  const auto dark_res = ExtractSplitHeaderColor(dark_with_logo);
  assert(dark_res.has_value() && *dark_res == 0x0D1117u);

  // 6. Subtle hero gradient averages smoothly around the dominant cluster.
  std::array<uint32_t, 64> hero_grad{};
  for (size_t i = 0; i < 32; ++i) hero_grad[i] = 0xFF4C6078u;
  for (size_t i = 32; i < 64; ++i) hero_grad[i] = 0xFF526680u;
  const auto grad_res = ExtractSplitHeaderColor(hero_grad);
  assert(grad_res.has_value());
  assert(SplitHeaderMaxChannelDelta(*grad_res, 0x4F637Cu) <= 1);

  // 7. Mostly transparent strip returns nullopt (falls back to default bg).
  std::array<uint32_t, 64> transparent{};
  transparent.fill(0x20FFFFFFu);
  for (size_t i = 0; i < 20; ++i) transparent[i] = 0xFFFFFFFFu;
  assert(!ExtractSplitHeaderColor(transparent).has_value());

  // 8. Keyboard scroll keycodes match Space/PageUp/PageDown/Home/End/Up/Down only.
  static_assert(IsSplitHeaderScrollKeyCode(0x20));
  static_assert(IsSplitHeaderScrollKeyCode(0x21));
  static_assert(IsSplitHeaderScrollKeyCode(0x22));
  static_assert(IsSplitHeaderScrollKeyCode(0x23));
  static_assert(IsSplitHeaderScrollKeyCode(0x24));
  static_assert(IsSplitHeaderScrollKeyCode(0x26));
  static_assert(IsSplitHeaderScrollKeyCode(0x28));
  static_assert(!IsSplitHeaderScrollKeyCode('A'));
  static_assert(!IsSplitHeaderScrollKeyCode(0x0D));

  return 0;
}
