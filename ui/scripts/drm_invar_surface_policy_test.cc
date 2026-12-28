#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>

#include "chrome/browser/ui/zan/zan_drm_invar_surface_policy.h"
#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"

namespace {

int g_checks = 0;
int g_failed = 0;

#define CHECK(cond)                                                \
  do {                                                             \
    ++g_checks;                                                    \
    if (!(cond)) {                                                 \
      std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #cond); \
      ++g_failed;                                                  \
    }                                                              \
  } while (0)

using zan::ComputeDrmContainerCornersDip;
using zan::DrmBoundsEqual;
using zan::DrmContainerBounds;
using zan::DrmCornerRadii;
using zan::DrmCornerRadiusInput;
using zan::DrmDipToWinPixels;
using zan::DrmInvarPixelRect;
using zan::DrmInvarSurfaceClearBg;
using zan::kDrmInvarSurfaceClearBg;
using zan::kDrmSplitViewFallbackCornerRadiusDip;
using zan::kZanInsetCornerRadius;

void TestFractionalDpiClientAlignment() {
  // 100% DPI (96): exact 1:1 DIP == physical pixels.
  {
    DrmContainerBounds b{};
    b.x = 248;
    b.y = 8;
    b.width = 1170;
    b.height = 917;
    b.device_scale_factor = 1.0f;
    b.root_width_dip = 1426;
    b.root_height_dip = 933;
    b.client_width_px = 1426;
    b.client_height_px = 933;
    const auto px = DrmDipToWinPixels(b, 96, 1426, 933);
    CHECK((px == DrmInvarPixelRect{248, 8, 1170, 917}));
  }

  // 150% DPI (144) — exact Issue #1456 regression case:
  // 1440x940 DIP window -> 2160x1410 px outer, Win32 client 2139x1399 px
  // (RootView 1426x933 DIP). Must land at {372, 12, 1755, 1375} client px
  // (window coords [383, 12, 2137, 1386] inclusive, exact 12px bottom gutter).
  {
    DrmContainerBounds b{};
    b.x = 248;
    b.y = 8;
    b.width = 1170;
    b.height = 917;
    b.device_scale_factor = 1.5f;
    b.root_width_dip = 1426;
    b.root_height_dip = 933;
    b.client_width_px = 2139;
    b.client_height_px = 1399;
    const auto px = DrmDipToWinPixels(b, 144, 2139, 1399);
    CHECK((px == DrmInvarPixelRect{372, 12, 1755, 1375}));
    CHECK(1399 - (px.y + px.height) == 12);
    CHECK(2139 - (px.x + px.width) == 12);
  }

  // 175% DPI (168) — Astra R1 P1 regression case:
  // client_h_px=1402 -> root_h_dip=802 (round(802*1.75)=1404, delta=-2!).
  // 8 DIP bottom gutter == 14 px -> bottom MUST land at 1402 - 14 = 1388
  // (height = 1374), NOT 1390!
  {
    DrmContainerBounds b{};
    b.x = 248;
    b.y = 8;
    b.width = 1000;
    b.height = 786;
    b.device_scale_factor = 1.75f;
    b.root_width_dip = 1256;
    b.root_height_dip = 802;
    b.client_width_px = 2198;
    b.client_height_px = 1402;
    const auto px = DrmDipToWinPixels(b, 168, 2198, 1402);
    CHECK((px == DrmInvarPixelRect{434, 14, 1750, 1374}));
    CHECK(px.y + px.height == 1388);
    CHECK(1402 - (px.y + px.height) == 14);
  }

  // 200% DPI (192): exact 2x scaling with 8 DIP inset == 16 px.
  {
    DrmContainerBounds b{};
    b.x = 248;
    b.y = 8;
    b.width = 1170;
    b.height = 917;
    b.device_scale_factor = 2.0f;
    b.root_width_dip = 1426;
    b.root_height_dip = 933;
    b.client_width_px = 2852;
    b.client_height_px = 1866;
    const auto px = DrmDipToWinPixels(b, 192, 2852, 1866);
    CHECK((px == DrmInvarPixelRect{496, 16, 2340, 1834}));
    CHECK(1866 - (px.y + px.height) == 16);
    CHECK(2852 - (px.x + px.width) == 16);
  }

  // Exhaustive sweep across 100% / 125% / 150% / 175% / 200% DPI over
  // client heights 1050..2449 px: 8 DIP bottom gutter MUST match round(8*scale)
  // for EVERY single pixel height (0 errors out of 7,000 cases).
  {
    constexpr uint32_t kDpis[] = {96, 120, 144, 168, 192};
    for (uint32_t dpi : kDpis) {
      const double scale = static_cast<double>(dpi) / 96.0;
      const int expected_gutter = static_cast<int>(std::lround(8.0 * scale));
      for (int client_h = 1050; client_h <= 2449; ++client_h) {
        const int root_h =
            static_cast<int>(std::ceil(static_cast<double>(client_h) / scale));
        DrmContainerBounds b{};
        b.x = 248;
        b.y = 8;
        b.width = 800;
        b.height = root_h - 16;
        b.device_scale_factor = static_cast<float>(scale);
        b.root_width_dip = 1056;
        b.root_height_dip = root_h;
        b.client_width_px = static_cast<int>(std::lround(1056.0 * scale));
        b.client_height_px = client_h;
        const auto px = DrmDipToWinPixels(b, dpi, b.client_width_px, client_h);
        if (client_h - (px.y + px.height) != expected_gutter) {
          CHECK(client_h - (px.y + px.height) == expected_gutter);
          break;
        }
      }
      CHECK(true);
    }
  }

  // Same-DIP continuous resize (Astra R1 P1): 1400 -> 1401 px @ 150% DPI
  // both map to root_h_dip = 934. Bounds MUST NOT compare equal, DrmBoundsEqual
  // MUST return false, and bottom edge MUST advance from 1388 to 1389.
  {
    DrmContainerBounds b1400{};
    b1400.x = 248;
    b1400.y = 8;
    b1400.width = 1170;
    b1400.height = 918;
    b1400.device_scale_factor = 1.5f;
    b1400.root_width_dip = 1426;
    b1400.root_height_dip = 934;
    b1400.client_width_px = 2139;
    b1400.client_height_px = 1400;

    DrmContainerBounds b1401 = b1400;
    b1401.client_height_px = 1401;

    CHECK(b1400 != b1401);
    CHECK(!DrmBoundsEqual(b1400, b1401));
    const auto px1400 = DrmDipToWinPixels(b1400, 144);
    const auto px1401 = DrmDipToWinPixels(b1401, 144);
    CHECK(px1400.y + px1400.height == 1388);
    CHECK(px1401.y + px1401.height == 1389);
    CHECK(px1401.height - px1400.height == 1);
  }

  // Right-side sidebar (page on left: x=8, right_margin_dip=248 > 16):
  // right edge stays at internal divider, bottom edge aligns to client_h_px.
  {
    DrmContainerBounds b{};
    b.x = 8;
    b.y = 8;
    b.width = 1170;
    b.height = 917;
    b.device_scale_factor = 1.5f;
    b.root_width_dip = 1426;
    b.root_height_dip = 933;
    b.client_width_px = 2138;
    b.client_height_px = 1399;
    const auto px = DrmDipToWinPixels(b, 144, 2138, 1399);
    CHECK((px == DrmInvarPixelRect{12, 12, 1755, 1375}));
  }

  // Narrow window (width=320 DIP @ 150%, root=336 DIP -> 504 px, client=503 px).
  {
    DrmContainerBounds b{};
    b.x = 8;
    b.y = 8;
    b.width = 320;
    b.height = 484;
    b.device_scale_factor = 1.5f;
    b.root_width_dip = 336;
    b.root_height_dip = 500;
    b.client_width_px = 503;
    b.client_height_px = 749;
    const auto px = DrmDipToWinPixels(b, 144, 503, 749);
    CHECK(503 - (px.x + px.width) == 12);
    CHECK(749 - (px.y + px.height) == 12);
  }

  // Framed & frameless maximized / fullscreen (margin == 0): fills client rect.
  {
    DrmContainerBounds frameless{};
    frameless.x = 0;
    frameless.y = 0;
    frameless.width = 1426;
    frameless.height = 933;
    frameless.device_scale_factor = 1.5f;
    frameless.root_width_dip = 1426;
    frameless.root_height_dip = 933;
    frameless.client_width_px = 2138;
    frameless.client_height_px = 1399;
    CHECK((DrmDipToWinPixels(frameless, 144, 2138, 1399) ==
           DrmInvarPixelRect{0, 0, 2138, 1399}));

    DrmContainerBounds framed_max{};
    framed_max.x = 248;
    framed_max.y = 8;
    framed_max.width = 1170;
    framed_max.height = 917;
    framed_max.device_scale_factor = 1.5f;
    framed_max.root_width_dip = 1426;
    framed_max.root_height_dip = 933;
    framed_max.client_width_px = 2138;
    framed_max.client_height_px = 1399;
    const auto px = DrmDipToWinPixels(framed_max, 144, 2138, 1399);
    CHECK(2138 - (px.x + px.width) == 12);
    CHECK(1399 - (px.y + px.height) == 12);
  }

  // Margin boundary 16 DIP (inclusive -> aligned) vs 17 DIP (internal -> unaligned).
  {
    // root=1000 DIP @ 150% = 1500 px, client=1498 px (delta=-2).
    DrmContainerBounds m16{};
    m16.x = 0;
    m16.y = 0;
    m16.width = 984;  // margin = 16 DIP
    m16.height = 984;
    m16.device_scale_factor = 1.5f;
    m16.root_width_dip = 1000;
    m16.root_height_dip = 1000;
    const auto px16 = DrmDipToWinPixels(m16, 144, 1498, 1498);
    // 1498 - round(16 * 1.5) = 1498 - 24 = 1474.
    CHECK((px16 == DrmInvarPixelRect{0, 0, 1474, 1474}));

    DrmContainerBounds m17 = m16;
    m17.width = 983;  // margin = 17 DIP -> NOT aligned to outer client edge.
    m17.height = 983;
    const auto px17 = DrmDipToWinPixels(m17, 144, 1498, 1498);
    // round(983 * 1.5) = round(1474.5) = 1475.
    CHECK((px17 == DrmInvarPixelRect{0, 0, 1475, 1475}));
  }

  // Split View: left pane does NOT touch the right edge (margin > 16 DIP), so
  // client_w_px alignment only affects the right pane, not the left.
  {
    DrmContainerBounds left_pane{};
    left_pane.x = 248;
    left_pane.y = 8;
    left_pane.width = 580;
    left_pane.height = 917;
    left_pane.device_scale_factor = 1.5f;
    left_pane.root_width_dip = 1425;
    left_pane.root_height_dip = 933;
    const auto px_left = DrmDipToWinPixels(left_pane, 144, 2137, 1399);
    CHECK((px_left == DrmInvarPixelRect{372, 12, 870, 1375}));

    DrmContainerBounds right_pane{};
    right_pane.x = 836;
    right_pane.y = 8;
    right_pane.width = 581;
    right_pane.height = 917;
    right_pane.device_scale_factor = 1.5f;
    right_pane.root_width_dip = 1425;
    right_pane.root_height_dip = 933;
    const auto px_right = DrmDipToWinPixels(right_pane, 144, 2137, 1399);
    CHECK((px_right == DrmInvarPixelRect{1254, 12, 871, 1375}));
    CHECK(2137 - (px_right.x + px_right.width) == 12);
  }

  // 2-arg call without client rect keeps legacy edge-based rounding unchanged.
  {
    DrmContainerBounds b{};
    b.x = 248;
    b.y = 8;
    b.width = 1170;
    b.height = 917;
    b.device_scale_factor = 1.5f;
    const auto px = DrmDipToWinPixels(b, 144);
    CHECK((px == DrmInvarPixelRect{372, 12, 1755, 1376}));
  }
}

void TestCornerRadiusPolicy() {
  // Windows normal single-pane with Zan shell -> uniform 10 DIP inset radius.
  {
    DrmCornerRadiusInput in{
        .is_windows = true,
        .shell_enabled = true,
        .is_normal_type = true,
        .is_fullscreen = false,
        .is_in_split = false,
        .has_split_header = false,
        .inset_card_radius_dip = kZanInsetCornerRadius,
        .split_pane_radius_dip = 0.0f,
    };
    CHECK((ComputeDrmContainerCornersDip(in) ==
           DrmCornerRadii{10.0f, 10.0f, 10.0f, 10.0f}));
  }

  // Windows Split View WITH SplitHeader -> top corners square, bottom 6 DIP:
  // (0, 0, 6, 6).
  {
    DrmCornerRadiusInput split_with_header{
        .is_windows = true,
        .shell_enabled = true,
        .is_normal_type = true,
        .is_fullscreen = false,
        .is_in_split = true,
        .has_split_header = true,
        .inset_card_radius_dip = kZanInsetCornerRadius,
        .split_pane_radius_dip = 6.0f,
    };
    CHECK((ComputeDrmContainerCornersDip(split_with_header) ==
           DrmCornerRadii{0.0f, 0.0f, 6.0f, 6.0f}));

    // Fallback when live header radius is 0 -> still (0, 0, 6, 6), NEVER 8.
    DrmCornerRadiusInput split_header_fallback = split_with_header;
    split_header_fallback.split_pane_radius_dip = 0.0f;
    CHECK((ComputeDrmContainerCornersDip(split_header_fallback) ==
           DrmCornerRadii{0.0f, 0.0f, 6.0f, 6.0f}));
  }

  // Windows Split View WITHOUT SplitHeader -> all 4 corners 6 DIP: (6, 6, 6, 6).
  {
    DrmCornerRadiusInput split_no_header{
        .is_windows = true,
        .shell_enabled = true,
        .is_normal_type = true,
        .is_fullscreen = false,
        .is_in_split = true,
        .has_split_header = false,
        .inset_card_radius_dip = kZanInsetCornerRadius,
        .split_pane_radius_dip = 0.0f,
    };
    CHECK(kDrmSplitViewFallbackCornerRadiusDip == 6);
    CHECK((ComputeDrmContainerCornersDip(split_no_header) ==
           DrmCornerRadii{6.0f, 6.0f, 6.0f, 6.0f}));

    // Exiting Split View returns to uniform 10 DIP single-pane inset.
    DrmCornerRadiusInput exited_split = split_no_header;
    exited_split.is_in_split = false;
    CHECK((ComputeDrmContainerCornersDip(exited_split) ==
           DrmCornerRadii{10.0f, 10.0f, 10.0f, 10.0f}));
  }

  // Windows fullscreen (single-pane and split) -> (0, 0, 0, 0).
  {
    DrmCornerRadiusInput fs_single{
        .is_windows = true,
        .shell_enabled = true,
        .is_normal_type = true,
        .is_fullscreen = true,
        .is_in_split = false,
        .has_split_header = false,
        .inset_card_radius_dip = kZanInsetCornerRadius,
        .split_pane_radius_dip = 0.0f,
    };
    CHECK((ComputeDrmContainerCornersDip(fs_single) == DrmCornerRadii{}));

    DrmCornerRadiusInput fs_split = fs_single;
    fs_split.is_in_split = true;
    fs_split.has_split_header = true;
    fs_split.split_pane_radius_dip = 6.0f;
    CHECK((ComputeDrmContainerCornersDip(fs_split) == DrmCornerRadii{}));
  }

  // Windows non-normal window (popup/app) or shell disabled -> (0, 0, 0, 0).
  {
    DrmCornerRadiusInput popup{
        .is_windows = true,
        .shell_enabled = true,
        .is_normal_type = false,
        .is_fullscreen = false,
        .is_in_split = false,
        .has_split_header = false,
        .inset_card_radius_dip = kZanInsetCornerRadius,
        .split_pane_radius_dip = 0.0f,
    };
    CHECK((ComputeDrmContainerCornersDip(popup) == DrmCornerRadii{}));

    DrmCornerRadiusInput no_shell = popup;
    no_shell.is_normal_type = true;
    no_shell.shell_enabled = false;
    CHECK((ComputeDrmContainerCornersDip(no_shell) == DrmCornerRadii{}));
  }

  // macOS (non-Windows): parent WebContentsViewCocoa already clips -> 0.
  {
    DrmCornerRadiusInput mac_normal{
        .is_windows = false,
        .shell_enabled = true,
        .is_normal_type = true,
        .is_fullscreen = false,
        .is_in_split = false,
        .has_split_header = false,
        .inset_card_radius_dip = kZanInsetCornerRadius,
        .split_pane_radius_dip = 6.0f,
    };
    CHECK((ComputeDrmContainerCornersDip(mac_normal) == DrmCornerRadii{}));
    mac_normal.is_in_split = true;
    mac_normal.has_split_header = true;
    CHECK((ComputeDrmContainerCornersDip(mac_normal) == DrmCornerRadii{}));
  }

  // Non-finite radius inputs fail closed to 0 / fallback 6 DIP.
  {
    const float kNan = std::numeric_limits<float>::quiet_NaN();
    DrmCornerRadiusInput bad{
        .is_windows = true,
        .shell_enabled = true,
        .is_normal_type = true,
        .is_fullscreen = false,
        .is_in_split = false,
        .has_split_header = false,
        .inset_card_radius_dip = kNan,
        .split_pane_radius_dip = kNan,
    };
    CHECK((ComputeDrmContainerCornersDip(bad) == DrmCornerRadii{}));
    bad.is_in_split = true;
    bad.has_split_header = true;
    CHECK((ComputeDrmContainerCornersDip(bad) ==
           DrmCornerRadii{0.0f, 0.0f, 6.0f, 6.0f}));
  }
}

void TestClearBgPolicy() {
  CHECK(DrmInvarSurfaceClearBg(/*is_windows=*/true) == 1);
  CHECK(DrmInvarSurfaceClearBg(/*is_windows=*/false) == 0);
  CHECK(kDrmInvarSurfaceClearBg == 1);
}

}  // namespace

int main() {
  TestFractionalDpiClientAlignment();
  TestCornerRadiusPolicy();
  TestClearBgPolicy();
  if (g_failed != 0) {
    std::fprintf(stderr, "DRM_INVAR_SURFACE_POLICY_FAIL failed=%d/%d\n",
                 g_failed, g_checks);
    return 1;
  }
  std::printf("DRM_INVAR_SURFACE_POLICY_PASS checks=%d\n", g_checks);
  return 0;
}
