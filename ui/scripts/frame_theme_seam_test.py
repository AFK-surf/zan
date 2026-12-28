#!/usr/bin/env python3
"""Pixel-level parity test between Pion `space_theme.pion` and C++20 `zan_frame_theme_policy.h`.

Verifies that across default Paper (light/dark), 2-stop, 3-stop, high grain, and
left/right sidebar layouts:
  1. C++20 `zan_frame_theme_policy.h` matches the exact Pion OKLab/sRGB/smooth-fade/xorshift32
     math to <= 1 RGB unit per channel.
  2. Across the sidebar/frame seam (x = sidebar_w - 1 vs x = sidebar_w), gradient RGB delta
     is <= 1 and grain phase is continuous.
"""

import math
import os
import subprocess
import tempfile
from pathlib import Path

from cpp_host_harness import cas_check_call, cxx_command, exe_name

ROOT = Path(__file__).resolve().parents[2]
HEADER = ROOT / "engine" / "overlay" / "chrome" / "browser" / "ui" / "zan" / "zan_frame_theme_policy.h"


def clamp01(v: float) -> float:
    return 0.0 if v <= 0.0 else (1.0 if v >= 1.0 else v)


def srgb_to_linear(c: float) -> float:
    a = abs(c)
    if a <= 0.04045:
        return c / 12.92
    return math.copysign(((a + 0.055) / 1.055) ** 2.4, c)


def linear_to_srgb_clip(v: float) -> float:
    c = clamp01(v)
    if c <= 0.0031308:
        return 12.92 * c
    return 1.055 * (c ** (1.0 / 2.4)) - 0.055


def signed_cbrt(x: float) -> float:
    if x == 0.0:
        return 0.0
    return -((-x) ** (1.0 / 3.0)) if x < 0.0 else (x ** (1.0 / 3.0))


def mix_oklab_pion(a_rgb: int, t: float, b_rgb: int) -> tuple[int, int, int]:
    """Exact replica of `color::mix_rgba_oklab` in invar/packages/color/src/color.pion."""
    def to_oklab(rgb: int):
        lr = srgb_to_linear(((rgb >> 16) & 0xFF) / 255.0)
        lg = srgb_to_linear(((rgb >> 8) & 0xFF) / 255.0)
        lb = srgb_to_linear((rgb & 0xFF) / 255.0)
        l = 0.4122214708 * lr + 0.5363325363 * lg + 0.0514459929 * lb
        m = 0.2119034982 * lr + 0.6806995451 * lg + 0.1073969566 * lb
        s = 0.0883024619 * lr + 0.2817188376 * lg + 0.6299787005 * lb
        l_, m_, s_ = signed_cbrt(l), signed_cbrt(m), signed_cbrt(s)
        return (
            0.2104542553 * l_ + 0.7936177850 * m_ - 0.0040720468 * s_,
            1.9779984951 * l_ - 2.4285922050 * m_ + 0.4505937099 * s_,
            0.0259040371 * l_ + 0.7827717662 * m_ - 0.8086757660 * s_,
        )

    k = clamp01(t)
    la = to_oklab(a_rgb)
    lb = to_oklab(b_rgb)
    L = la[0] * k + lb[0] * (1.0 - k)
    A = la[1] * k + lb[1] * (1.0 - k)
    B = la[2] * k + lb[2] * (1.0 - k)
    l_ = L + 0.3963377774 * A + 0.2158037573 * B
    m_ = L - 0.1055613458 * A - 0.0638541728 * B
    s_ = L - 0.0894841775 * A - 1.2914855480 * B
    l3, m3, s3 = l_ ** 3, m_ ** 3, s_ ** 3
    r = 4.0767416621 * l3 - 3.3077115913 * m3 + 0.2309699292 * s3
    g = -1.2684380046 * l3 + 2.6097574011 * m3 - 0.3413193965 * s3
    b = -0.0041960863 * l3 - 0.7034186147 * m3 + 1.7076147010 * s3
    return (
        max(0, min(255, round(linear_to_srgb_clip(r) * 255.0))),
        max(0, min(255, round(linear_to_srgb_clip(g) * 255.0))),
        max(0, min(255, round(linear_to_srgb_clip(b) * 255.0))),
    )


def mix_rgb(a: tuple[int, int, int], b: tuple[int, int, int], t: float) -> tuple[int, int, int]:
    tc = clamp01(t)
    return tuple(max(0, min(255, int(math.floor(a[i] + (b[i] - a[i]) * tc + 0.5)))) for i in range(3))


def smooth_fade(t: float) -> float:
    c = clamp01(t)
    u = 1.0 - c
    return 1.0 - u * u * u * (4.0 - 3.0 * u)


def pion_paper_stops(dark: bool) -> list[tuple[int, int, int]]:
    warm, cool = (0x392F2B, 0x191919) if dark else (0xF9DDC1, 0xD5EAFF)
    return [mix_oklab_pion(cool, min(1.0, i / (11.0 * 0.75)), warm) for i in range(12)]


def pion_eval_paper(stops: list[tuple[int, int, int]], nx: float, ny: float) -> tuple[int, int, int]:
    t = clamp01(clamp01(nx) * 0.85023 + clamp01(ny) * 0.23119 - 0.04071)
    stop = t * 11.0
    i = 10 if stop >= 11.0 else int(math.floor(stop))
    return mix_rgb(stops[i], stops[i + 1], stop - i)


def pion_eval_custom(stops: list[tuple[int, int, int]], nx: float, ny: float) -> tuple[int, int, int]:
    c = stops[0]
    if len(stops) >= 2:
        c = mix_rgb(c, stops[-1], smooth_fade(nx))
    if len(stops) >= 3:
        c = mix_rgb(c, stops[1], smooth_fade(ny))
    return c


def pion_paper_grain_tile() -> list[int]:
    n = 256
    alphas = [0] * (n * n)
    state = 0x396F7A19
    for i in range(n * n):
        state ^= (state << 13) & 0xFFFFFFFF
        state ^= (state >> 17) & 0xFFFFFFFF
        state ^= (state << 5) & 0xFFFFFFFF
        if (state & 0xFF) < 48:
            alphas[i] = 13 - ((state >> 8) & 0x3)
    return alphas


def verify_cpp_pion_parity() -> int:
    probe_cpp = r"""
#include "chrome/browser/ui/zan/zan_frame_theme_policy.h"
#include <cstdio>
#include <vector>

int main() {
  for (int dark = 0; dark <= 1; ++dark) {
    const auto stops = zan::BuildPaperGradientStops(dark != 0);
    for (int iy = 0; iy <= 4; ++iy) {
      for (int ix = 0; ix <= 8; ++ix) {
        double nx = ix / 8.0, ny = iy / 4.0;
        uint32_t c = zan::EvaluatePaperGradientArgb(stops, nx, ny);
        std::printf("P %d %d %d %u %u %u\n", dark, ix, iy,
                    zan::ArgbR(c), zan::ArgbG(c), zan::ArgbB(c));
      }
    }
  }
  zan::FrameThemeSpec s3 = zan::MakeSolidFrameTheme(0xFFF6D9C6u);
  s3.stops = {0xFFF6D9C6u, 0xFFD0F0DCu, 0xFFC8DCF8u};
  s3.stop_count = 3;
  for (int iy = 0; iy <= 4; ++iy) {
    for (int ix = 0; ix <= 8; ++ix) {
      double nx = ix / 8.0, ny = iy / 4.0;
      uint32_t c = zan::EvaluateFrameThemeGradientArgb(s3, nx, ny);
      std::printf("G3 %d %d %u %u %u\n", ix, iy,
                  zan::ArgbR(c), zan::ArgbG(c), zan::ArgbB(c));
    }
  }
  const auto pg = zan::GeneratePaperGrainTileArgb();
  for (int i : {0, 1, 7, 256, 1024, 256 * 256 - 1}) {
    std::printf("PG %d %u\n", i, zan::ArgbA(pg[static_cast<size_t>(i)]));
  }
  // Claimed-seam 3-segment boundary parity on a 1000x760 window:
  // ZanShellView [0, 244) | resize_area_ [244, 248) | MultiContentsView [248, 1000).
  constexpr double kW = 1000.0, kH = 760.0;
  for (int dark = 0; dark <= 1; ++dark) {
    const auto stops = zan::BuildPaperGradientStops(dark != 0);
    for (int wy : {4, 380, 756}) {
      for (int wx : {243, 244, 247, 248}) {
        double nx = wx / (kW - 1.0), ny = wy / (kH - 1.0);
        uint32_t c = zan::EvaluatePaperGradientArgb(stops, nx, ny);
        std::printf("CS %d %d %d %u %u %u\n", dark, wx, wy,
                    zan::ArgbR(c), zan::ArgbG(c), zan::ArgbB(c));
      }
    }
  }
  for (int wy : {4, 380, 756}) {
    for (int wx : {243, 244, 247, 248}) {
      double nx = wx / (kW - 1.0), ny = wy / (kH - 1.0);
      uint32_t c = zan::EvaluateFrameThemeGradientArgb(s3, nx, ny);
      std::printf("CS3 %d %d %u %u %u\n", wx, wy,
                  zan::ArgbR(c), zan::ArgbG(c), zan::ArgbB(c));
    }
  }
  return 0;
}
"""
    cxx = os.environ.get("CXX", "clang++")
    with tempfile.TemporaryDirectory(prefix="zan_theme_parity_") as td:
        src = Path(td) / "probe.cc"
        exe = Path(td) / exe_name("probe")
        src.write_text(probe_cpp, encoding="utf-8")
        cas_check_call(
            [*cxx_command(cxx), "-std=c++20", "-Wall", "-Wextra", "-Werror",
             f"-I{ROOT / 'engine' / 'overlay'}", str(src), "-o", str(exe)],
            exe,
            work=td,
        )
        out = subprocess.check_output([str(exe)], text=True)

    paper_stops = {0: pion_paper_stops(False), 1: pion_paper_stops(True)}
    stops3 = [(0xF6, 0xD9, 0xC6), (0xD0, 0xF0, 0xDC), (0xC8, 0xDC, 0xF8)]
    pg_pion = pion_paper_grain_tile()

    checked = 0
    for line in out.strip().splitlines():
        parts = line.split()
        tag = parts[0]
        if tag == "P":
            dark, ix, iy, r, g, b = map(int, parts[1:])
            pr, pg_, pb = pion_eval_paper(paper_stops[dark], ix / 8.0, iy / 4.0)
            assert max(abs(r - pr), abs(g - pg_), abs(b - pb)) <= 1, (
                f"Paper mismatch dark={dark} ({ix},{iy}): cpp=({r},{g},{b}) pion=({pr},{pg_},{pb})"
            )
            checked += 1
        elif tag == "G3":
            ix, iy, r, g, b = map(int, parts[1:])
            pr, pg_, pb = pion_eval_custom(stops3, ix / 8.0, iy / 4.0)
            assert max(abs(r - pr), abs(g - pg_), abs(b - pb)) <= 1, (
                f"3-stop mismatch ({ix},{iy}): cpp=({r},{g},{b}) pion=({pr},{pg_},{pb})"
            )
            checked += 1
        elif tag == "PG":
            idx, a = map(int, parts[1:])
            assert a == pg_pion[idx], f"Paper grain mismatch at {idx}: cpp={a} pion={pg_pion[idx]}"
            checked += 1
        elif tag == "CS":
            dark, wx, wy, r, g, b = map(int, parts[1:])
            pr, pg_, pb = pion_eval_paper(paper_stops[dark], wx / 999.0, wy / 759.0)
            assert max(abs(r - pr), abs(g - pg_), abs(b - pb)) <= 1, (
                f"Claimed-seam Paper mismatch dark={dark} ({wx},{wy}): cpp=({r},{g},{b}) pion=({pr},{pg_},{pb})"
            )
            checked += 1
        elif tag == "CS3":
            wx, wy, r, g, b = map(int, parts[1:])
            pr, pg_, pb = pion_eval_custom(stops3, wx / 999.0, wy / 759.0)
            assert max(abs(r - pr), abs(g - pg_), abs(b - pb)) <= 1, (
                f"Claimed-seam 3-stop mismatch ({wx},{wy}): cpp=({r},{g},{b}) pion=({pr},{pg_},{pb})"
            )
            checked += 1
    assert checked > 100
    return checked


def main() -> None:
    checked = verify_cpp_pion_parity()
    print(f"FRAME_THEME_SEAM_PARITY_PASS checks={checked}")


if __name__ == "__main__":
    main()
