#include "chrome/browser/ui/zan/zan_sidebar_resize_policy.h"

#include <cstdio>
#include <cstdlib>

#include "chrome/browser/ui/zan/zan_frame_spacing.h"
#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"

namespace {

int g_checks = 0;

void Expect(bool ok, const char* what, long a = 0, long b = 0) {
  ++g_checks;
  if (!ok) {
    std::fprintf(stderr, "FAIL: %s (%ld, %ld)\n", what, a, b);
    std::exit(1);
  }
}

uint32_t Hsv(int hue, double s, double v) {
  const double c = v * s;
  const double h = hue / 60.0;
  const double x = c * (1.0 - std::fabs(std::fmod(h, 2.0) - 1.0));
  double r = 0, g = 0, b = 0;
  switch (static_cast<int>(h) % 6) {
    case 0: r = c; g = x; break;
    case 1: r = x; g = c; break;
    case 2: g = c; b = x; break;
    case 3: g = x; b = c; break;
    case 4: r = x; b = c; break;
    default: r = c; b = x; break;
  }
  const double m = v - c;
  const auto to8 = [m](double f) {
    return static_cast<uint32_t>(std::lround((f + m) * 255.0));
  };
  return to8(r) << 16 | to8(g) << 8 | to8(b);
}

}  // namespace

int main() {
  using namespace zan;

  // The bar ends about where the web card's rounded corners begin.
  static_assert(kSidebarResizeBarEndInsetDip ==
                kPageFrameInsetDip + static_cast<int>(kZanInsetCornerRadius) - 2);

  // The bar never touches either side of its strip, whatever the strip's
  // size: the frame gap beside the card, and the 5 DIP strip beside a floating
  // card. So it covers neither the sidebar nor a pixel of the web card.
  for (int w = 0; w <= 24; ++w) {
    for (int h = 0; h <= 1200; h += 7) {
      const SidebarResizeBar bar = ComputeSidebarResizeBar(w, h);
      if (bar.empty()) {
        Expect(w < 5 || h < 2 * std::min(4, w - 2) + 2 * kSidebarResizeBarEndInsetDip,
               "a strip with room draws its bar", w, h);
        continue;
      }
      Expect(bar.x >= 1 && bar.x + bar.w <= w - 1, "clear of both sides", w, h);
      Expect(bar.x == w - bar.x - bar.w || bar.x + 1 == w - bar.x - bar.w,
             "centered", w, h);
      Expect(bar.y == kSidebarResizeBarEndInsetDip &&
                 bar.y + bar.h == h - kSidebarResizeBarEndInsetDip,
             "clear of the card's corners at each end", w, h);
      Expect(bar.w >= 3 && bar.w <= 4 && bar.h >= 2 * bar.w, "a bar, not a dot", w, h);
    }
  }
  const SidebarResizeBar gap = ComputeSidebarResizeBar(kPageFrameInsetDip, 700);
  Expect(gap.x == 2 && gap.w == 4 && gap.y == 16 && gap.h == 668, "gap bar");
  const SidebarResizeBar floating = ComputeSidebarResizeBar(5, 700);
  Expect(floating.x == 1 && floating.w == 3, "floating bar");
  // Chromium's collapsed rail keeps a 2 DIP strip: too thin for a bar.
  Expect(ComputeSidebarResizeBar(2, 700).empty(), "no bar on the collapsed rail");

  // Docked: the gap begins where the strip ends, on either side of the window.
  Expect(IsSidebarResizeGapDocked(255, 260, 260, 268, false), "docked");
  Expect(IsSidebarResizeGapDocked(255, 260, 259, 267, false), "docked, 1 DIP overlap");
  Expect(IsSidebarResizeGapDocked(1020, 1025, 1012, 1020, true), "docked, RTL");
  Expect(IsSidebarResizeGapDocked(1020, 1025, 1013, 1021, true), "docked, RTL overlap");
  // A floating card's strip lies over the page, past the window's leading gap.
  Expect(!IsSidebarResizeGapDocked(259, 264, 0, 8, false), "floating");
  Expect(!IsSidebarResizeGapDocked(760, 765, 1016, 1024, true), "floating, RTL");
  // A side panel or drop target between the sidebar and the page.
  Expect(!IsSidebarResizeGapDocked(255, 260, 580, 588, false), "panel between");
  Expect(!IsSidebarResizeGapDocked(255, 260, 261, 269, false), "a seam is not docked");
  Expect(!IsSidebarResizeGapDocked(255, 260, 258, 266, false), "2 DIP overlap is not");
  // The wrong side of the strip.
  Expect(!IsSidebarResizeGapDocked(255, 260, 247, 255, false), "gap before strip");
  Expect(!IsSidebarResizeGapDocked(255, 260, 260, 268, true), "LTR seam read as RTL");
  // A collapsed sidebar or a window without the inset has an empty rect.
  Expect(!IsSidebarResizeGapDocked(0, 0, 0, 8, false), "empty strip");
  Expect(!IsSidebarResizeGapDocked(255, 260, 260, 260, false), "empty gap");

  // Over any frame colour a Space can pick, the blended bar stands out from
  // the frame at least as much as a 2:1 step.
  double weakest = 100.0;
  uint32_t weakest_rgb = 0;
  const auto check_frame = [&](uint32_t rgb) {
    const uint32_t bar = SidebarResizeBarColor(rgb);
    Expect(bar == 0x73000000u || bar == 0x73FFFFFFu, "black or white", rgb);
    const double contrast =
        SidebarResizeContrast(BlendSidebarResizeBar(bar, rgb), rgb);
    if (contrast < weakest) {
      weakest = contrast;
      weakest_rgb = rgb;
    }
    // The page beside a floating card may be anything; fill or outline shows.
    const SidebarResizeBarOverPage over = SidebarResizeBarOverPageColors(rgb);
    Expect((over.fill & 0xFFFFFF) != (over.outline & 0xFFFFFF), "two tones", rgb);
    for (uint32_t page : {0x000000u, 0x1C1C1Eu, 0x808080u, 0xFFFFFFu}) {
      const double fill =
          SidebarResizeContrast(BlendSidebarResizeBar(over.fill, page), page);
      const double outline =
          SidebarResizeContrast(BlendSidebarResizeBar(over.outline, page), page);
      Expect(fill >= 2.0 || outline >= 2.0, "visible over the page", rgb, page);
    }
  };
  for (int v = 0; v <= 255; ++v) {
    check_frame(static_cast<uint32_t>(v) * 0x010101u);
  }
  for (int hue = 0; hue < 360; hue += 5) {
    for (double s : {0.15, 0.4, 0.7, 1.0}) {
      for (double v : {0.12, 0.3, 0.5, 0.7, 0.85, 1.0}) {
        check_frame(Hsv(hue, s, v));
      }
    }
  }
  Expect(weakest >= 2.0, "weakest frame contrast", weakest_rgb,
         std::lround(weakest * 100));
  // The light and dark default frames.
  Expect(SidebarResizeBarColor(0xECE9E4) == 0x73000000u, "dark bar on light frame");
  Expect(SidebarResizeBarColor(0x1C1C1E) == 0x73FFFFFFu, "light bar on dark frame");
  Expect(BlendSidebarResizeBar(0x73000000u, 0xFFFFFF) == 0xFF8C8C8Cu, "blend");

  // Claimed seam: the docked resize strip narrows to 4 DIP hugging the web card
  // (outside ZanShellView) and draws a 2 DIP centered bar `[1, 3)` clear of both sides.
  // An unclaimed 4 DIP strip still draws none.
  const SidebarResizeBar claimed_4 = ComputeSidebarResizeBar(4, 700, true);
  Expect(claimed_4.x == 1 && claimed_4.w == 2 && claimed_4.y == 16 && claimed_4.h == 668,
         "claimed 4 DIP strip draws 2 DIP centered bar [1,3)", claimed_4.x, claimed_4.w);
  Expect(ComputeSidebarResizeBar(4, 700, false).empty(),
         "unclaimed 4 DIP strip still draws none");
  Expect(ComputeSidebarResizeBar(3, 700, true).empty(),
         "claimed 3 DIP strip too thin for 2 DIP bar");

  // Extended 8 DIP hit-target (4 DIP inner passthrough + 4 DIP uncovered outer
  // strip when claimed, or 3 DIP inner + 5 DIP outer when legacy floating):
  // the hover bar paints strictly inside the uncovered outer sub-band so it
  // never paints into ZanShellView or occludes the [241, 244] scrollbar thumb.
  const SidebarResizeBar claimed_8_left =
      ComputeSidebarResizeBar(8, 700, /*seam_claimed=*/true,
                              /*inner_passthrough_dip=*/4,
                              /*trailing_side=*/false);
  Expect(claimed_8_left.x == 5 && claimed_8_left.w == 2 &&
             claimed_8_left.y == 16 && claimed_8_left.h == 668,
         "left claimed 8 DIP hit strip draws 2 DIP bar in uncovered [4,8) at [5,7)",
         claimed_8_left.x, claimed_8_left.w);
  const SidebarResizeBar claimed_8_right =
      ComputeSidebarResizeBar(8, 700, /*seam_claimed=*/true,
                              /*inner_passthrough_dip=*/4,
                              /*trailing_side=*/true);
  Expect(claimed_8_right.x == 1 && claimed_8_right.w == 2 &&
             claimed_8_right.y == 16 && claimed_8_right.h == 668,
         "right claimed 8 DIP hit strip draws 2 DIP bar in uncovered [0,4) at [1,3)",
         claimed_8_right.x, claimed_8_right.w);
  const SidebarResizeBar float_8_left =
      ComputeSidebarResizeBar(8, 700, /*seam_claimed=*/false,
                              /*inner_passthrough_dip=*/3,
                              /*trailing_side=*/false);
  Expect(float_8_left.x == 4 && float_8_left.w == 3,
         "left legacy floating 8 DIP hit strip draws 3 DIP bar in uncovered [3,8) at [4,7)",
         float_8_left.x, float_8_left.w);
  const SidebarResizeBar float_8_right =
      ComputeSidebarResizeBar(8, 700, /*seam_claimed=*/false,
                              /*inner_passthrough_dip=*/3,
                              /*trailing_side=*/true);
  Expect(float_8_right.x == 1 && float_8_right.w == 3,
         "right legacy floating 8 DIP hit strip draws 3 DIP bar in uncovered [0,5) at [1,4)",
         float_8_right.x, float_8_right.w);

  // Default-width snap distance: disabled in Zan shell so dragging from the
  // 240 DIP default responds on step 1 instead of stalling for 15 DIP (#1372).
  Expect(SidebarDefaultWidthSnapDistanceDip(/*shell_enabled=*/true, 15) == 0,
         "Zan shell disables 15 DIP default-width snap dead-zone");
  Expect(SidebarDefaultWidthSnapDistanceDip(/*shell_enabled=*/false, 15) == 15,
         "non-Zan shell preserves upstream default-width snap distance");

  std::printf("SIDEBAR_RESIZE_POLICY_TEST_OK (%d assertions passed, weakest contrast %.2f at #%06X)\n",
              g_checks, weakest, weakest_rgb);
  return 0;
}
