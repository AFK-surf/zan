#!/usr/bin/env python3
"""Offline C++20 regression test for Zan Aura inset corner AA masks & MCV V3 helpers.

Compiles and executes three production layers under `-std=c++20 -Wall -Wextra -Werror`:
  1. `zan_inset_corner_policy.h`:
     - Single-pane vs Split View vs Fullscreen vs custom image theme vs non-Aura enablement.
     - Visual (10 DIP) vs Aura hardware clip (6 DIP): the mask arc clears a far edge snapped 0.75 px
       outward at 125/150/175%, plus non-Aura fallback keeping full 10 DIP.
     - Standard 8 DIP gutter (20x20 corner tiles + 4 gutter shadow strips), odd sizes, top-toolbar-visible
       (`container.y == 0`), narrow cards, RTL.
     - One device-pixel frame at 100/125/150/175/200% for every size, parent offset and direction: pieces
       rounded like the web layer, neighbours meeting on a whole pixel, clipped card == the web's pixels.
  2. Real production `zan_inset_corner_masks.cc`:
     - 8 LAYER_TEXTURED click-through a11y-invisible pieces, LTR & RTL `OnPaint` (AA difference clip of
       the pixel-snapped card, frame fill in corners, `0 3px 8px` shadow), light/dark shadow density,
       idempotent repaint skip, Space switch `SetColor`, real page -> empty window -> real page painting
       8 / 0 / 8 with no layout, and `Detach()`.
  3. Real extracted `multi_contents_view.cc` V3 anonymous-namespace helpers from `apply-patches.mjs`:
     - Compiles cleanly against M159 `MultiContentsView` class layout (no undeclared `kSplitViewContentRoundedCorners`).
     - Custom image theme (`LAYER_TEXTURED`) + opaque Space color returns `std::nullopt` (`mask=0`).
     - Per-pane transparent `SetBackgroundVisible(false)` is preserved when exiting inset/fullscreen.
     - `RenderViewReady()` after `ContentsWebView::UpdateBackgroundColor()` synchronously restores Space backdrop.
     - Split View disables extra AA mask and preserves `split_radii` untouched.
"""

import os
import pathlib
import platform
import subprocess
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[2]
ZAN_DIR = ROOT / "engine/overlay/chrome/browser/ui/zan"
MASKS_CC = ZAN_DIR / "zan_inset_corner_masks.cc"
MASKS_H = ZAN_DIR / "zan_inset_corner_masks.h"
BUILD_GN = ZAN_DIR / "BUILD.gn"
APPLY_PATCHES = ROOT / "engine/scripts/apply-patches.mjs"

POLICY_HARNESS = r"""
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>

#include "zan_empty_tab_policy.h"
#include "zan_inset_corner_policy.h"

namespace {

int g_assertions = 0;

void check(bool cond, const char* msg) {
  ++g_assertions;
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    std::exit(1);
  }
}

bool RectsOverlap(const zan::InsetRect& a, const zan::InsetRect& b) {
  if (a.empty() || b.empty()) return false;
  return a.x < b.right() && b.x < a.right() &&
         a.y < b.bottom() && b.y < a.bottom();
}

bool Inside(const zan::InsetRect& outer, const zan::InsetRect& inner) {
  return inner.x >= outer.x && inner.y >= outer.y &&
         inner.right() <= outer.right() && inner.bottom() <= outer.bottom();
}

bool IsWholePixels(int dip, double scale) {
  const double px = dip * scale;
  return std::fabs(px - std::round(px)) < 1e-9;
}

bool Near(double a, double b) {
  return std::fabs(a - b) < 1e-3;
}

// Pixels a layer `dip` long touches when it starts on a whole pixel, counted
// one by one rather than with the production rounding. Viz draws the page into
// all of them: the surface quad is the enclosing rect under an AA clip.
double OwnedPixels(int dip, double scale) {
  const double len = dip * scale;
  int n = 0;
  while (n < len - 1e-6) {
    ++n;
  }
  return n;
}

// One row across a straight far edge, away from the corners, with the web
// layer starting at pixel 0. `card_px` is where a piece's clip ends.
struct EdgeRow {
  double web = 0;      // page coverage of the column (viz AA clip)
  double outside = 0;  // part of the column a piece may paint
};
EdgeRow EdgeRowAt(int column, double web_len_px, double card_px) {
  auto covered = [&](double edge) {
    return std::clamp(edge - column, 0.0, 1.0);
  };
  return EdgeRow{covered(web_len_px), 1.0 - covered(card_px)};
}
double EdgePixel(const EdgeRow& row, double page, double frame, double shadow) {
  const double base = page * row.web + frame * (1.0 - row.web);
  return std::round(base * (1.0 - row.outside * shadow));
}

bool NoPieceOverlaps(const zan::InsetFramePieces& p) {
  for (int i = 0; i < 8; ++i) {
    for (int j = i + 1; j < 8; ++j) {
      const auto& a = i < 4 ? p.corners[i] : p.strips[i - 4];
      const auto& b = j < 4 ? p.corners[j] : p.strips[j - 4];
      if (a.visible && b.visible &&
          RectsOverlap(a.bounds_in_host, b.bounds_in_host)) {
        return false;
      }
    }
  }
  return true;
}

}  // namespace

int main() {
  // 1. Policy enablement matrix (single-pane non-fullscreen Aura with solid bg only)
  check(zan::ShouldUseInsetCornerMask(true, true, false, false, true, true),
        "Aura single-pane normal non-fullscreen with solid frame color enables mask");
  check(!zan::ShouldUseInsetCornerMask(true, true, false, true, true, true),
        "Split View disables extra corner mask (Chromium ContentsContainerOutline handles it)");
  check(!zan::ShouldUseInsetCornerMask(true, true, false, false, true, false),
        "Non-Aura (macOS) disables extra corner mask");
  check(!zan::ShouldUseInsetCornerMask(true, true, true, false, true, true),
        "Fullscreen disables corner mask");
  check(!zan::ShouldUseInsetCornerMask(true, false, false, false, true, true),
        "Non-normal popup/app window disables corner mask");
  check(!zan::ShouldUseInsetCornerMask(true, true, false, false, false, true),
        "Custom image theme (no solid color) disables corner mask");
  check(!zan::ShouldUseInsetCornerMask(false, true, false, false, true, true),
        "Disabled zan shell disables corner mask");

  // 2. Hardware clip radius
  check(zan::ComputeHardwareClipRadius(10.0f, true) == 6.0f,
        "Aura single-pane clip radius shrinks by 4 DIP to 6 DIP");
  check(zan::ComputeHardwareClipRadius(10.0f, false) == 10.0f,
        "Fallback without AA mask preserves full 10 DIP clip");
  check(zan::ComputeHardwareClipRadius(0.0f, true) == 0.0f,
        "Zero visual radius maps to zero clip");

  // 3. The web layer's 1-bit clip arc must stay hidden under the smooth mask
  // arc even where the mask is snapped up to 0.75 px outward of a far edge that
  // falls between pixels. The two arcs are closest where the clip arc ends
  // (`clip_r` DIP along the edge from the corner): there the mask arc has to
  // have left the edge by more than those 0.75 px.
  const double clip_r = zan::ComputeHardwareClipRadius(10.0f, true);
  const double mask_leaves_edge =
      10.0 - std::sqrt(100.0 - (10.0 - clip_r) * (10.0 - clip_r));
  check(std::fabs(mask_leaves_edge - 0.834849) < 0.001,
        "Mask arc is 0.835 DIP off the edge where the 6 DIP clip arc ends");
  for (double scale : {1.25, 1.5, 1.75}) {
    check(mask_leaves_edge * scale > 0.75,
          "Mask arc clears a far edge snapped 0.75 px outward");
  }
  const double old_clearance = 10.0 - std::sqrt(100.0 - 4.0);
  check(old_clearance * 1.25 < 0.75,
        "A 2 DIP margin (8 DIP clip) did not: 0.25 px at 125%");

  // 4. Standard 8 DIP gutter on all 4 sides (hidden top toolbar)
  const zan::InsetRect host{0, 0, 1016, 816};
  const zan::InsetRect container{8, 8, 1000, 800};
  const auto pieces = zan::ComputeInsetFramePieces(host, container, 10.0f, true);
  const auto& tiles = pieces.corners;
  const auto& strips = pieces.strips;
  for (int i = 0; i < 4; ++i) {
    check(tiles[i].visible, "All 4 corner tiles visible in standard inset");
    check(tiles[i].bounds_in_host.w == 20 && tiles[i].bounds_in_host.h == 20,
          "Standard tile is 20x20 DIP (8 DIP gutter + 12 DIP inward)");
    check(Inside(host, tiles[i].bounds_in_host), "Tile inside host bounds");
    check(tiles[i].radius == 10.0f, "Tile visual radius is 10 DIP");
    check(strips[i].visible, "All 4 shadow strips visible in standard inset");
    check(Inside(host, strips[i].bounds_in_host), "Strip inside host bounds");
    check(strips[i].radius == 10.0f, "Strip keeps the card radius");
  }
  check(NoPieceOverlaps(pieces), "No two pieces overlap");
  check(tiles[0].bounds_in_host == (zan::InsetRect{0, 0, 20, 20}),
        "TopLeft bounds exact");
  check(tiles[0].container_in_tile == (zan::InsetRect{8, 8, 1000, 800}),
        "TopLeft container offset exact");
  check(tiles[1].bounds_in_host == (zan::InsetRect{996, 0, 20, 20}),
        "TopRight bounds exact");
  check(tiles[1].container_in_tile == (zan::InsetRect{-988, 8, 1000, 800}),
        "TopRight container offset exact");
  check(tiles[2].bounds_in_host == (zan::InsetRect{0, 796, 20, 20}),
        "BottomLeft bounds exact");
  check(tiles[3].bounds_in_host == (zan::InsetRect{996, 796, 20, 20}),
        "BottomRight bounds exact");
  check(strips[0].bounds_in_host == (zan::InsetRect{20, 0, 976, 8}),
        "Top strip fills the top gutter between the corner tiles");
  check(strips[1].bounds_in_host == (zan::InsetRect{0, 20, 8, 776}),
        "Left strip fills the left gutter between the corner tiles");
  check(strips[2].bounds_in_host == (zan::InsetRect{1008, 20, 8, 776}),
        "Right strip fills the right gutter between the corner tiles");
  check(strips[3].bounds_in_host == (zan::InsetRect{20, 808, 976, 8}),
        "Bottom strip fills the bottom gutter between the corner tiles");
  check(strips[3].container_in_tile == (zan::InsetRect{-12, -800, 1000, 800}),
        "Bottom strip container offset exact");

  // 4b. Odd card size: the far pieces start on the grid, up to 3 DIP inside
  // the card, instead of at the card's far edge.
  const zan::InsetRect odd_host{0, 0, 1015, 817};
  const zan::InsetRect odd_card{8, 8, 999, 801};
  const auto odd = zan::ComputeInsetFramePieces(odd_host, odd_card, 10.0f, true);
  check(odd.corners[1].bounds_in_host == (zan::InsetRect{992, 0, 23, 20}),
        "TopRight starts 984 DIP (a grid multiple) from the card's left edge");
  check(odd.corners[2].bounds_in_host == (zan::InsetRect{0, 796, 20, 21}),
        "BottomLeft starts 788 DIP from the card's top edge");
  check(odd.strips[2].bounds_in_host == (zan::InsetRect{1004, 20, 11, 776}),
        "Right strip starts 996 DIP from the card's left edge");
  check(odd.strips[3].bounds_in_host == (zan::InsetRect{20, 808, 972, 9}),
        "Bottom strip starts 800 DIP from the card's top edge");
  check(odd.strips[0].bounds_in_host == (zan::InsetRect{20, 0, 972, 8}),
        "Top strip ends where the TopRight tile starts");
  check(NoPieceOverlaps(odd), "No two pieces overlap at an odd size");

  // 5. Top toolbar visible (zan_top_inset == 0 -> container.y == 0)
  const zan::InsetRect container_no_top{8, 0, 1000, 808};
  const auto no_top =
      zan::ComputeInsetFramePieces(host, container_no_top, 10.0f, true);
  check(no_top.corners[0].bounds_in_host == (zan::InsetRect{0, 0, 20, 12}),
        "TopLeft has no outward reach on top when container.y == 0");
  check(no_top.corners[0].container_in_tile.y == 0,
        "TopLeft container y offset is 0 without a top gutter");
  check(no_top.corners[1].bounds_in_host == (zan::InsetRect{996, 0, 20, 12}),
        "TopRight has no outward reach on top when container.y == 0");
  check(no_top.corners[2].bounds_in_host == (zan::InsetRect{0, 796, 20, 20}),
        "BottomLeft keeps the full bottom gutter");
  check(!no_top.strips[0].visible, "No top strip without a top gutter");
  check(no_top.strips[1].visible && no_top.strips[2].visible &&
            no_top.strips[3].visible,
        "Side and bottom strips stay when the toolbar is shown");
  check(no_top.strips[1].bounds_in_host == (zan::InsetRect{0, 12, 8, 784}),
        "Left strip starts below the 12 DIP top tile");

  // 6. Narrow card: one cut near the middle, still on the grid, no overlap.
  const zan::InsetRect tiny_host{0, 0, 30, 28};
  const zan::InsetRect tiny_container{8, 8, 14, 12};
  const auto tiny =
      zan::ComputeInsetFramePieces(tiny_host, tiny_container, 10.0f, true);
  for (int i = 0; i < 4; ++i) {
    check(tiny.corners[i].visible, "Tiny tile visible");
    check(tiny.corners[i].radius == 6.0f,
          "Tiny container clamps radius to min(w,h)/2 == 6.0");
    check(Inside(tiny_host, tiny.corners[i].bounds_in_host),
          "Tiny tile inside host bounds");
  }
  check(NoPieceOverlaps(tiny), "Narrow card pieces never overlap");
  check(tiny.corners[0].bounds_in_host == (zan::InsetRect{0, 0, 12, 12}),
        "Narrow TopLeft ends 4 DIP into the 14x12 card on both axes");
  check(tiny.corners[3].bounds_in_host == (zan::InsetRect{12, 12, 18, 16}),
        "Narrow BottomRight takes the rest");
  check(!tiny.strips[0].visible && !tiny.strips[3].visible,
        "No top/bottom strip when the corner tiles already meet");
  const auto sliver = zan::ComputeInsetFramePieces(
      zan::InsetRect{0, 0, 22, 40}, zan::InsetRect{8, 8, 6, 24}, 10.0f, true);
  check(sliver.corners[1].visible &&
            sliver.corners[1].bounds_in_host == (zan::InsetRect{8, 0, 14, 20}),
        "A card under 8 DIP wide is covered by the far tiles alone");
  check(NoPieceOverlaps(sliver), "Sliver pieces never overlap");

  // 7. Disabled / empty inputs produce zero visible pieces
  for (const auto& none :
       {zan::ComputeInsetFramePieces(host, container, 10.0f, false),
        zan::ComputeInsetFramePieces(host, zan::InsetRect{}, 10.0f, true),
        zan::ComputeInsetFramePieces(host, container, 0.0f, true)}) {
    for (int i = 0; i < 4; ++i) {
      check(!none.corners[i].visible, "Disabled / empty hides all tiles");
      check(!none.strips[i].visible, "Disabled / empty hides all strips");
    }
  }

  // 8. RTL: Views mirrors child bounds, so the cuts are made on the painted
  // card. Painted geometry in RTL is the mirror image of LTR on a mirrored host.
  {
    const zan::InsetRect h{0, 0, 1019, 816};
    const zan::InsetRect c{12, 8, 999, 800};  // 12 left, 8 right
    const auto rtl = zan::ComputeInsetFramePieces(h, c, 10.0f, true, true);
    const zan::InsetRect painted_card = zan::MirrorInsetRectInHost(h, c, true);
    check(painted_card == (zan::InsetRect{8, 8, 999, 800}),
          "RTL paints the card 8 DIP from the left");
    const auto ltr = zan::ComputeInsetFramePieces(h, painted_card, 10.0f, true);
    for (int i = 0; i < 8; ++i) {
      const auto& r = i < 4 ? rtl.corners[i] : rtl.strips[i - 4];
      const auto& l = i < 4 ? ltr.corners[i] : ltr.strips[i - 4];
      check(r.visible == l.visible, "RTL has the same pieces");
      check(zan::MirrorInsetRectInHost(h, r.bounds_in_host, true) ==
                l.bounds_in_host,
            "RTL piece is painted where the LTR piece of the mirrored card is");
      const auto painted = zan::MirrorContainerInTileForPaint(
          r.bounds_in_host.w, r.container_in_tile, true);
      check(painted == l.container_in_tile,
            "RTL paints the card at the same offset inside the piece");
    }
  }

  // 9. One device-pixel frame. ui::Layer rounds each layer origin to a whole
  // pixel on its own; the web layer starts at round(origin * scale) and has
  // page in every pixel it touches. For every size, scale, parent offset
  // and direction: each piece is a whole pixel count from the web origin (so
  // rounded like it), neighbours meet on a whole pixel (no seam drawn twice or
  // missed), and the card each piece clips out is exactly the web's pixels (no
  // shadow on the page's last column, no frame showing beside it).
  check(!IsWholePixels(1, 1.5), "1 DIP is not a whole pixel count at 150%");
  int frames = 0;
  for (double scale : {1.0, 1.25, 1.5, 1.75, 2.0}) {
    for (bool rtl : {false, true}) {
      for (int w = 20; w <= 1004; w += (w < 44 ? 1 : (w < 996 ? 119 : 1))) {
        for (int hh : {801, 802, 803, 804, 31}) {
          for (int top_gutter : {0, 8}) {
            const zan::InsetRect h{0, 0, w + 16, hh + 8 + top_gutter};
            const zan::InsetRect c{8, top_gutter, w, hh};
            const auto p = zan::ComputeInsetFramePieces(h, c, 10.0f, true, rtl);
            check(NoPieceOverlaps(p), "Pieces never overlap");
            const zan::InsetRect card = zan::MirrorInsetRectInHost(h, c, rtl);
            for (int parent = 0; parent < 4; ++parent) {
              ++frames;
              const double web_x = std::round((parent + card.x) * scale);
              const double web_y = std::round((parent + card.y) * scale);
              const double own_w = OwnedPixels(card.w, scale);
              const double own_h = OwnedPixels(card.h, scale);
              for (int i = 0; i < 8; ++i) {
                const auto& piece = i < 4 ? p.corners[i] : p.strips[i - 4];
                if (!piece.visible) {
                  continue;
                }
                const zan::InsetRect pb =
                    zan::MirrorInsetRectInHost(h, piece.bounds_in_host, rtl);
                check(Inside(h, pb), "Piece inside host");
                check(IsWholePixels(pb.x - card.x, scale) &&
                          IsWholePixels(pb.y - card.y, scale),
                      "Piece origin is a whole pixel count from the web origin");
                const double px = std::round((parent + pb.x) * scale);
                const double py = std::round((parent + pb.y) * scale);
                check(px - web_x == (pb.x - card.x) * scale &&
                          py - web_y == (pb.y - card.y) * scale,
                      "Piece layer lands in the web layer's pixel frame");
                // An edge that meets a neighbour must be a whole pixel.
                if (pb.right() < card.right()) {
                  check(IsWholePixels(pb.right() - card.x, scale),
                        "Inner right edge meets its neighbour on a pixel");
                }
                if (pb.bottom() < card.bottom()) {
                  check(IsWholePixels(pb.bottom() - card.y, scale),
                        "Inner bottom edge meets its neighbour on a pixel");
                }
                const auto e = zan::SnapCardToDevicePixels(
                    zan::MirrorContainerInTileForPaint(
                        piece.bounds_in_host.w, piece.container_in_tile, rtl),
                    static_cast<float>(scale));
                check(Near(px + e.left * scale, web_x) &&
                          Near(py + e.top * scale, web_y),
                      "Clipped card starts at the web layer's first pixel");
                check(Near(px + e.right * scale, web_x + own_w) &&
                          Near(py + e.bottom * scale, web_y + own_h),
                      "Clipped card ends after the web layer's last pixel");
              }
            }
          }
        }
      }
    }
  }
  check(frames > 5000, "Pixel frame sweep ran");
  check(OwnedPixels(999, 1.25) == 1249.0 && OwnedPixels(1001, 1.25) == 1252.0 &&
            OwnedPixels(1002, 1.25) == 1253.0 && OwnedPixels(999, 1.5) == 1499.0 &&
            OwnedPixels(998, 1.75) == 1747.0 && OwnedPixels(1000, 1.5) == 1500.0,
        "A layer touches every pixel up to its far edge, rounded up");

  // 9b. A far edge half way through a pixel: 1252.5 px at 125%, 1498.5 px at
  // 150%, 1746.5 px at 175%. The last column is half page. With a black and a
  // white page, shadow on and off: the shadow must not change any column that
  // has page in it (or it lowers the page's contrast there), and the first
  // column past the page must be all frame and shadow, with nothing bare.
  struct HalfPixelCase {
    double scale;
    int dip;
    int last_column;
  };
  for (const HalfPixelCase& hc : {HalfPixelCase{1.25, 1002, 1252},
                                 HalfPixelCase{1.5, 999, 1498},
                                 HalfPixelCase{1.75, 998, 1746}}) {
    const double web_len = hc.dip * hc.scale;
    check(web_len == hc.last_column + 0.5, "Far edge is half way through a pixel");
    const auto e = zan::SnapCardToDevicePixels(
        zan::InsetRect{0, 0, hc.dip, 800}, static_cast<float>(hc.scale));
    const double card_px = std::round(e.right * hc.scale);
    check(Near(card_px, e.right * hc.scale), "Clipped card ends on a whole pixel");
    constexpr double kFrame = 160.0;
    constexpr double kShadow = 0.24;
    for (int column = hc.last_column - 2; column <= hc.last_column + 2; ++column) {
      const EdgeRow row = EdgeRowAt(column, web_len, card_px);
      const double black_off = EdgePixel(row, 0.0, kFrame, 0.0);
      const double white_off = EdgePixel(row, 255.0, kFrame, 0.0);
      const double black_on = EdgePixel(row, 0.0, kFrame, kShadow);
      const double white_on = EdgePixel(row, 255.0, kFrame, kShadow);
      if (row.web > 0.0) {
        check(black_on == black_off && white_on == white_off,
              "Shadow leaves every column with page in it untouched");
        check(white_on - black_on == white_off - black_off,
              "Page contrast in the last column is unchanged");
      } else {
        check(row.outside == 1.0 && black_on == white_on && black_on < kFrame,
              "First column past the page is all frame under the shadow");
      }
    }
    const EdgeRow last = EdgeRowAt(hc.last_column, web_len, card_px);
    check(EdgePixel(last, 0.0, kFrame, kShadow) == 80.0 &&
              EdgePixel(last, 255.0, kFrame, kShadow) == 208.0,
          "Half-page column stays 80 / 208, as with no shadow");
    // The same row with the clip ending at the pixel centres covered (the rule
    // this replaces) is darkened to 71 / 185: the check above can fail.
    const EdgeRow old_row = EdgeRowAt(hc.last_column, web_len, hc.last_column);
    check(EdgePixel(old_row, 0.0, kFrame, kShadow) < 80.0 &&
              EdgePixel(old_row, 255.0, kFrame, kShadow) < 208.0,
          "Ending the clip one column early darkens the half-page column");
  }

  // 10. Card shadow density follows the frame colour.
  check(zan::CardShadowAlphaForFrame(0xED, 0xEA, 0xE5) == 61,
        "Light frame uses the 0.24 shadow");
  check(zan::CardShadowAlphaForFrame(0x1A, 0x1D, 0x24) == 102,
        "Dark frame uses the denser 0.40 shadow");
  check(zan::kZanCardShadowReach % zan::kZanInsetPieceGrid == 0,
        "Shadow reach sits on the pixel grid");

  std::printf("INSET_CORNER_MASKS_POLICY_PASS assertions=%d\n", g_assertions);
  return 0;
}
"""

STUB_HEADERS = {
    "base/i18n/rtl.h": """
#pragma once
namespace base::i18n {
inline bool g_is_rtl = false;
inline bool IsRTL() { return g_is_rtl; }
}
""",
    "base/memory/raw_ptr.h": """
#pragma once
template <typename T>
class raw_ptr {
 public:
  raw_ptr() = default;
  raw_ptr(T* p) : ptr_(p) {}
  raw_ptr& operator=(T* p) { ptr_ = p; return *this; }
  T* get() const { return ptr_; }
  T* operator->() const { return ptr_; }
  operator T*() const { return ptr_; }
  explicit operator bool() const { return ptr_ != nullptr; }
 private:
  T* ptr_ = nullptr;
};
""",
    "third_party/skia/include/core/SkColor.h": """
#pragma once
#include <cstdint>
using SkColor = uint32_t;
using SkScalar = float;
using U8CPU = unsigned;
inline constexpr uint8_t SK_AlphaOPAQUE = 0xFF;
inline constexpr SkColor SK_ColorTRANSPARENT = 0x00000000;
inline constexpr SkColor SK_ColorBLACK = 0xFF000000;
inline constexpr uint8_t SkColorGetA(SkColor c) { return (c >> 24) & 0xFF; }
inline constexpr uint8_t SkColorGetR(SkColor c) { return (c >> 16) & 0xFF; }
inline constexpr uint8_t SkColorGetG(SkColor c) { return (c >> 8) & 0xFF; }
inline constexpr uint8_t SkColorGetB(SkColor c) { return c & 0xFF; }
inline constexpr SkColor SkColorSetA(SkColor c, U8CPU a) {
  return (c & 0x00FFFFFF) | (a << 24);
}
struct SkColor4f {
  SkColor argb = 0;
  static SkColor4f FromColor(SkColor c) { return {c}; }
};
""",
    "third_party/skia/include/core/SkClipOp.h": """
#pragma once
enum class SkClipOp { kDifference, kIntersect };
""",
    "third_party/skia/include/core/SkPoint.h": """
#pragma once
#include "third_party/skia/include/core/SkColor.h"
struct SkPoint {
  SkScalar fX = 0, fY = 0;
  static constexpr SkPoint Make(SkScalar x, SkScalar y) { return {x, y}; }
};
""",
    "third_party/skia/include/core/SkRect.h": """
#pragma once
#include "third_party/skia/include/core/SkColor.h"
struct SkRect {
  SkScalar x = 0, y = 0, w = 0, h = 0;
  static SkRect MakeWH(SkScalar w, SkScalar h) { return {0, 0, w, h}; }
  static SkRect MakeXYWH(SkScalar x, SkScalar y, SkScalar w, SkScalar h) {
    return {x, y, w, h};
  }
  static SkRect MakeLTRB(SkScalar l, SkScalar t, SkScalar r, SkScalar b) {
    return {l, t, r - l, b - t};
  }
};
""",
    "third_party/skia/include/core/SkRRect.h": """
#pragma once
#include "third_party/skia/include/core/SkRect.h"
struct SkRRect {
  SkRect rect{};
  SkScalar rx = 0, ry = 0;
  static SkRRect MakeRectXY(const SkRect& r, SkScalar rx, SkScalar ry) {
    return {r, rx, ry};
  }
};
""",
    "cc/paint/draw_looper.h": """
#pragma once
#include <cstdint>
#include <vector>
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkPoint.h"
namespace cc {
struct DrawLooper {
  enum Flags {
    kPostTransformFlag = 1 << 0,
    kOverrideAlphaFlag = 1 << 1,
    kDontModifyPaintFlag = 1 << 2,
  };
  struct Layer {
    SkPoint offset;
    float blur_sigma;
    SkColor4f color;
    uint32_t flags;
  };
  std::vector<Layer> layers;
};
class DrawLooperBuilder {
 public:
  void AddShadow(SkPoint offset, float blur_sigma, SkColor4f color,
                 uint32_t flags) {
    looper_.layers.push_back({offset, blur_sigma, color, flags});
  }
  DrawLooper Detach() { return looper_; }
 private:
  DrawLooper looper_{};
};
}
""",
    "cc/paint/paint_flags.h": """
#pragma once
#include "cc/paint/draw_looper.h"
#include "third_party/skia/include/core/SkColor.h"
namespace cc {
class PaintFlags {
 public:
  enum Style { kFill_Style, kStroke_Style };
  void setAntiAlias(bool aa) { aa_ = aa; }
  void setStyle(Style s) { style_ = s; }
  void setColor(SkColor c) { color_ = c; }
  void setLooper(DrawLooper l) { looper_ = l; }
  bool aa_ = false;
  Style style_ = kStroke_Style;
  SkColor color_ = 0;
  DrawLooper looper_{};
};
}
""",
    "cc/paint/paint_canvas.h": """
#pragma once
#include <vector>
#include "cc/paint/paint_flags.h"
#include "third_party/skia/include/core/SkClipOp.h"
#include "third_party/skia/include/core/SkRRect.h"
namespace cc {
struct RecordedOp {
  enum Kind { kClipRRect, kDrawColor, kDrawRRect };
  Kind kind;
  SkRRect rrect{};
  SkClipOp clip_op = SkClipOp::kIntersect;
  bool clip_aa = false;
  SkColor color = 0;
  PaintFlags flags{};
};
class PaintCanvas {
 public:
  void clipRRect(const SkRRect& rrect, SkClipOp op, bool do_anti_alias) {
    RecordedOp rec{RecordedOp::kClipRRect};
    rec.rrect = rrect;
    rec.clip_op = op;
    rec.clip_aa = do_anti_alias;
    ops_.push_back(rec);
  }
  void drawRRect(const SkRRect& rrect, const PaintFlags& flags) {
    RecordedOp rec{RecordedOp::kDrawRRect};
    rec.rrect = rrect;
    rec.flags = flags;
    ops_.push_back(rec);
  }
  std::vector<RecordedOp> ops_;
  int saves_ = 0;
  int restores_ = 0;
};
}
""",
    "ui/base/metadata/metadata_header_macros.h": """
#pragma once
#define METADATA_HEADER(cls, base)
""",
    "ui/base/metadata/metadata_impl_macros.h": """
#pragma once
#define BEGIN_METADATA(cls)
#define END_METADATA
""",
    "ui/compositor/layer.h": """
#pragma once
namespace ui {
enum LayerType { LAYER_TEXTURED, LAYER_SOLID_COLOR };
class Layer {
 public:
  LayerType type_ = LAYER_TEXTURED;
  bool fills_opaquely_ = true;
  void SetFillsBoundsOpaquely(bool v) { fills_opaquely_ = v; }
};
}
""",
    "ui/gfx/geometry/rect.h": """
#pragma once
namespace gfx {
class Rect {
 public:
  constexpr Rect() = default;
  constexpr Rect(int x, int y, int w, int h) : x_(x), y_(y), w_(w), h_(h) {}
  constexpr int x() const { return x_; }
  constexpr int y() const { return y_; }
  constexpr int width() const { return w_; }
  constexpr int height() const { return h_; }
  constexpr bool operator==(const Rect&) const = default;
 private:
  int x_ = 0, y_ = 0, w_ = 0, h_ = 0;
};
}
""",
    "ui/gfx/canvas.h": """
#pragma once
#include "cc/paint/paint_canvas.h"
namespace gfx {
class Canvas {
 public:
  explicit Canvas(float image_scale = 1.0f) : image_scale_(image_scale) {}
  float image_scale() const { return image_scale_; }
  cc::PaintCanvas* sk_canvas() { return &sk_; }
  void Save() { ++sk_.saves_; }
  void Restore() { ++sk_.restores_; }
  void DrawColor(SkColor c) {
    cc::RecordedOp rec{cc::RecordedOp::kDrawColor};
    rec.color = c;
    sk_.ops_.push_back(rec);
  }
  const std::vector<cc::RecordedOp>& ops() const { return sk_.ops_; }
  bool balanced() const { return sk_.saves_ == sk_.restores_; }
 private:
  float image_scale_;
  cc::PaintCanvas sk_{};
};
}
""",
    "ui/gfx/scoped_canvas.h": """
#pragma once
#include "ui/gfx/canvas.h"
namespace gfx {
class ScopedCanvas {
 public:
  explicit ScopedCanvas(Canvas* canvas) : canvas_(canvas) { canvas_->Save(); }
  ~ScopedCanvas() { canvas_->Restore(); }
 private:
  Canvas* canvas_;
};
}
""",
    "ui/views/accessibility/view_accessibility.h": """
#pragma once
namespace views {
class ViewAccessibility {
 public:
  void SetIsInvisible(bool v) { invisible_ = v; }
  bool invisible_ = false;
};
}
""",
    "base/scoped_observation.h": """
#pragma once
namespace base {
template <typename Source, typename Observer>
class ScopedObservation {
 public:
  explicit ScopedObservation(Observer* observer) : observer_(observer) {}
  ~ScopedObservation() { Reset(); }
  void Observe(Source* source) {
    source_ = source;
    source_->AddObserver(observer_);
  }
  void Reset() {
    if (source_) {
      source_->RemoveObserver(observer_);
      source_ = nullptr;
    }
  }
  Source* GetSource() const { return source_; }
 private:
  Observer* observer_;
  Source* source_ = nullptr;
};
}
""",
    "ui/base/metadata/metadata_types.h": """
#pragma once
#include <string_view>
namespace ui::metadata {
class ClassMetaData {
 public:
  std::string_view type_name() const { return type_name_; }
  std::string_view type_name_ = "View";
};
}
""",
    "ui/views/view_observer.h": """
#pragma once
namespace views {
class View;
class ViewObserver {
 public:
  virtual ~ViewObserver() = default;
  virtual void OnViewVisibilityChanged(View*, View*, bool) {}
  virtual void OnViewIsDeleting(View*) {}
};
}
""",
    "ui/views/view.h": """
#pragma once
#include <algorithm>
#include <memory>
#include <vector>
#include "ui/base/metadata/metadata_types.h"
#include "ui/compositor/layer.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/view_observer.h"
namespace views {
class View {
 public:
  virtual ~View() {
    const auto observers = observers_;
    for (ViewObserver* o : observers) o->OnViewIsDeleting(this);
  }
  template <typename T>
  T* AddChildView(std::unique_ptr<T> v) {
    T* raw = v.get();
    children_.push_back(std::move(v));
    return raw;
  }
  std::vector<View*> children() const {
    std::vector<View*> out;
    for (const auto& c : children_) out.push_back(c.get());
    return out;
  }
  const ui::metadata::ClassMetaData* GetClassMetaData() const { return &meta_; }
  void AddObserver(ViewObserver* o) { observers_.push_back(o); }
  void RemoveObserver(ViewObserver* o) {
    observers_.erase(std::remove(observers_.begin(), observers_.end(), o),
                     observers_.end());
  }
  void SetPaintToLayer(ui::LayerType t = ui::LAYER_TEXTURED) {
    layer_ = std::make_unique<ui::Layer>();
    layer_->type_ = t;
  }
  ui::Layer* layer() { return layer_.get(); }
  void SetCanProcessEventsWithinSubtree(bool v) { can_process_events_ = v; }
  bool GetCanProcessEventsWithinSubtree() const { return can_process_events_; }
  // Like the real View: tells observers, lays nothing out.
  void SetVisible(bool v) {
    if (visible_ == v) return;
    visible_ = v;
    const auto observers = observers_;
    for (ViewObserver* o : observers) o->OnViewVisibilityChanged(this, this, v);
  }
  bool GetVisible() const { return visible_; }
  void SetBoundsRect(const gfx::Rect& r) { bounds_ = r; }
  int width() const { return bounds_.width(); }
  int height() const { return bounds_.height(); }
  void SchedulePaint() { ++paint_count_; }
  ViewAccessibility& GetViewAccessibility() { return a11y_; }
  virtual void OnPaint(gfx::Canvas* /*canvas*/) {}

  std::vector<std::unique_ptr<View>> children_;
  std::vector<ViewObserver*> observers_;
  ui::metadata::ClassMetaData meta_{};
  std::unique_ptr<ui::Layer> layer_;
  bool can_process_events_ = true;
  bool visible_ = true;
  gfx::Rect bounds_{};
  int paint_count_ = 0;
  ViewAccessibility a11y_{};
};
}
""",
    "ui/views/layout/proposed_layout.h": """
#pragma once
#include <vector>
#include "ui/gfx/geometry/rect.h"
#include "ui/views/view.h"
namespace views {
struct ChildLayout {
  View* child_view = nullptr;
  bool visible = false;
  gfx::Rect bounds{};
  ChildLayout(View* v, bool vis, const gfx::Rect& b)
      : child_view(v), visible(vis), bounds(b) {}
};
struct ProposedLayout {
  using ChildLayoutList = std::vector<ChildLayout>;
  ChildLayoutList child_layouts;
  const ChildLayout* GetLayoutFor(const View* v) const {
    for (const auto& c : child_layouts) {
      if (c.child_view == v) return &c;
    }
    return nullptr;
  }
};
}
""",
}

RUNTIME_HARNESS = r"""
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>

#include "base/i18n/rtl.h"
#include "chrome/browser/ui/zan/zan_inset_corner_masks.h"
#include "ui/gfx/canvas.h"
#include "ui/views/layout/proposed_layout.h"
#include "ui/views/view.h"

namespace {
int g_checks = 0;
void check(bool cond, const char* msg) {
  ++g_checks;
  if (!cond) {
    std::cerr << "RUNTIME FAIL: " << msg << "\n";
    std::exit(1);
  }
}
}  // namespace

int main() {
  views::View host;
  views::View active_pane;
  zan::ZanInsetCornerMasks masks;
  masks.AttachToHost(&host);
  check(host.children_.size() == 8, "AttachToHost adds 4 corner tiles + 4 shadow strips");
  for (const auto& child : host.children_) {
    check(child->layer() && child->layer()->type_ == ui::LAYER_TEXTURED,
          "Each piece uses LAYER_TEXTURED");
    check(!child->layer()->fills_opaquely_, "Each piece is translucent");
    check(!child->GetCanProcessEventsWithinSubtree(), "Each piece is click-through");
    check(child->GetViewAccessibility().invisible_, "Each piece is hidden from a11y");
    check(!child->GetVisible(), "Each piece starts hidden");
  }

  // 1. Single-pane layout + SyncFromAppliedLayout + OnPaint (LTR)
  views::ProposedLayout layout;
  const gfx::Rect host_rect(0, 0, 1016, 816);
  const gfx::Rect pane0(8, 8, 1000, 800);
  layout.child_layouts.emplace_back(&active_pane, true, pane0);
  masks.PopulateChildLayouts(host_rect, /*enabled=*/true, 10.0f,
                             /*active_visible=*/true, pane0,
                             &layout.child_layouts);
  check(layout.child_layouts.size() == 9, "1 pane + 8 piece layouts");
  constexpr SkColor kSpaceBg = 0xFFF1EFEC;
  masks.SyncFromAppliedLayout(layout, &active_pane, true, 10.0f, kSpaceBg);

  for (const auto& cl : layout.child_layouts) {
    cl.child_view->SetVisible(cl.visible);
    cl.child_view->SetBoundsRect(cl.bounds);
  }
  base::i18n::g_is_rtl = false;
  for (size_t i = 0; i < 8; ++i) {
    const bool is_corner = i < 4;
    views::View* piece = host.children_[i].get();
    check(piece->GetVisible(), "Piece visible");
    check(piece->paint_count_ == 1, "Initial SyncFromAppliedLayout schedules paint");
    gfx::Canvas canvas;
    piece->OnPaint(&canvas);
    check(canvas.balanced(), "Clip is scoped to the paint");
    const auto& ops = canvas.ops();
    check(ops.size() == (is_corner ? 3u : 2u),
          "Corner: clip + frame fill + shadow. Strip: clip + shadow");
    const auto& clip = ops.front();
    check(clip.kind == cc::RecordedOp::kClipRRect &&
              clip.clip_op == SkClipOp::kDifference && clip.clip_aa,
          "First op clips the card out with an anti-aliased difference clip");
    check(clip.rrect.rx == 10.0f && clip.rrect.ry == 10.0f &&
              clip.rrect.rect.w == 1000.0f && clip.rrect.rect.h == 800.0f,
          "Clip is the whole card at the 10 DIP visual radius");
    check(clip.rrect.rect.x == static_cast<float>(pane0.x() - piece->bounds_.x()) &&
              clip.rrect.rect.y == static_cast<float>(pane0.y() - piece->bounds_.y()),
          "Card sits at the pane's offset inside the piece");
    if (is_corner) {
      check(ops[1].kind == cc::RecordedOp::kDrawColor && ops[1].color == kSpaceBg,
            "Corner tile fills the exact Space frame colour outside the card");
    }
    const auto& shadow = ops.back();
    check(shadow.kind == cc::RecordedOp::kDrawRRect &&
              shadow.rrect.rect.x == clip.rrect.rect.x &&
              shadow.rrect.rect.y == clip.rrect.rect.y &&
              shadow.rrect.rect.w == 1000.0f && shadow.rrect.rx == 10.0f,
          "Shadow is cast by the card shape");
    check(shadow.flags.aa_ && shadow.flags.style_ == cc::PaintFlags::kFill_Style,
          "Shadow draw is an AA fill");
    check(shadow.flags.looper_.layers.size() == 1,
          "Looper holds the shadow only, never the card itself");
    const auto& layer = shadow.flags.looper_.layers[0];
    check(layer.offset.fX == 0.0f && layer.offset.fY == 3.0f &&
              layer.blur_sigma == 4.0f,
          "Shadow is 0 3px 8px (sigma 4)");
    check(layer.color.argb == 0x3D000000, "Light frame shadow is rgba(0,0,0,0.24)");
    check(layer.flags == cc::DrawLooper::kOverrideAlphaFlag,
          "Shadow offset and blur follow the canvas scale");
  }

  // 2. Idempotent SyncFromAppliedLayout does NOT schedule redundant repaints.
  masks.SyncFromAppliedLayout(layout, &active_pane, true, 10.0f, kSpaceBg);
  for (size_t i = 0; i < 8; ++i) {
    check(host.children_[i]->paint_count_ == 1, "Unchanged paint state skips SchedulePaint");
  }

  // 3. Space switch SetColor repaints visible pieces; a dark frame gets the denser shadow.
  constexpr SkColor kDarkSpace = 0xFF1A1D24;
  masks.SetColor(kDarkSpace);
  for (size_t i = 0; i < 8; ++i) {
    check(host.children_[i]->paint_count_ == 2, "SetColor repaints visible piece");
  }
  {
    gfx::Canvas canvas;
    host.children_[0]->OnPaint(&canvas);
    check(canvas.ops()[1].color == kDarkSpace, "Corner repaints with the new frame colour");
    check(canvas.ops()[2].flags.looper_.layers[0].color.argb == 0x66000000,
          "Dark frame shadow is rgba(0,0,0,0.40)");
  }

  // 4. RTL: Views mirrors the tile, so the card is painted at the mirrored offset.
  {
    gfx::Canvas rtl_canvas;
    base::i18n::g_is_rtl = true;
    host.children_[0]->OnPaint(&rtl_canvas);
    check(rtl_canvas.ops().size() == 3, "RTL corner paints");
    check(rtl_canvas.ops()[0].rrect.rect.x == -988.0f &&
              rtl_canvas.ops()[0].rrect.rect.y == 8.0f,
          "RTL paints logical TopLeft as the physical TopRight corner");
    base::i18n::g_is_rtl = false;
  }

  // 5. Top toolbar shown (pane at y == 0): no top strip, and it paints nothing.
  views::ProposedLayout bar_layout;
  const gfx::Rect pane_bar(8, 0, 1000, 808);
  bar_layout.child_layouts.emplace_back(&active_pane, true, pane_bar);
  masks.PopulateChildLayouts(host_rect, true, 10.0f, true, pane_bar,
                             &bar_layout.child_layouts);
  masks.SyncFromAppliedLayout(bar_layout, &active_pane, true, 10.0f, kDarkSpace);
  for (const auto& cl : bar_layout.child_layouts) {
    cl.child_view->SetVisible(cl.visible);
    cl.child_view->SetBoundsRect(cl.bounds);
  }
  check(!host.children_[4]->GetVisible(), "Top strip hidden without a top gutter");
  check(host.children_[5]->GetVisible() && host.children_[6]->GetVisible() &&
            host.children_[7]->GetVisible(),
        "Side and bottom strips stay");
  check(host.children_[0]->bounds_ == gfx::Rect(0, 0, 20, 12),
        "TopLeft tile starts at the pane's top edge");
  {
    gfx::Canvas canvas;
    host.children_[4]->OnPaint(&canvas);
    check(canvas.ops().empty(), "Hidden strip paints nothing");
  }

  // 6. Disabled (e.g. Split View / Fullscreen / image theme / empty window) hides all 8.
  views::ProposedLayout off_layout;
  off_layout.child_layouts.emplace_back(&active_pane, true, pane0);
  masks.PopulateChildLayouts(host_rect, /*enabled=*/false, 10.0f, true, pane0,
                             &off_layout.child_layouts);
  for (const auto& cl : off_layout.child_layouts) {
    cl.child_view->SetVisible(cl.visible);
    cl.child_view->SetBoundsRect(cl.bounds);
  }
  for (size_t i = 0; i < 8; ++i) {
    check(!host.children_[i]->GetVisible(), "Disabled mask hides all 8 pieces");
  }
  views::ProposedLayout hidden_pane_layout;
  hidden_pane_layout.child_layouts.emplace_back(&active_pane, false, pane0);
  masks.PopulateChildLayouts(host_rect, true, 10.0f, /*active_visible=*/false,
                             pane0, &hidden_pane_layout.child_layouts);
  for (size_t i = 1; i < hidden_pane_layout.child_layouts.size(); ++i) {
    check(!hidden_pane_layout.child_layouts[i].visible,
          "No visible pane hides all 8 pieces");
  }

  // 6b. Odd card width at 125%: the web layer is 1248.75 px wide and touches
  // 1249 pixels. Every piece clips out exactly those, so the shadow cannot tint the
  // page's last column, and the pieces that start inside the card start on the
  // 4 DIP grid.
  {
    views::ProposedLayout odd_layout;
    const gfx::Rect odd_host(0, 0, 1015, 817);
    const gfx::Rect odd_pane(8, 8, 999, 801);
    odd_layout.child_layouts.emplace_back(&active_pane, true, odd_pane);
    masks.PopulateChildLayouts(odd_host, true, 10.0f, true, odd_pane,
                               &odd_layout.child_layouts);
    masks.SyncFromAppliedLayout(odd_layout, &active_pane, true, 10.0f, kSpaceBg);
    for (const auto& cl : odd_layout.child_layouts) {
      cl.child_view->SetVisible(cl.visible);
      cl.child_view->SetBoundsRect(cl.bounds);
    }
    for (size_t i = 0; i < 8; ++i) {
      views::View* piece = host.children_[i].get();
      check(piece->GetVisible(), "Odd-size piece visible");
      check((piece->bounds_.x() - odd_pane.x()) % 4 == 0 &&
                (piece->bounds_.y() - odd_pane.y()) % 4 == 0,
            "Odd-size piece starts on the grid from the pane origin");
      gfx::Canvas canvas(1.25f);
      piece->OnPaint(&canvas);
      const auto& r = canvas.ops().front().rrect.rect;
      const float left_px = (piece->bounds_.x() + r.x) * 1.25f;
      const float top_px = (piece->bounds_.y() + r.y) * 1.25f;
      check(std::fabs(left_px - 10.0f) < 1e-3f && std::fabs(top_px - 10.0f) < 1e-3f,
            "Card starts on the web layer's first pixel (8 DIP = 10 px)");
      check(std::fabs(r.w * 1.25f - 1249.0f) < 1e-2f,
            "Card is the 1249 px the web layer touches, not 1248.75");
      check(std::fabs(r.h * 1.25f - 1002.0f) < 1e-2f,
            "Card is the 1002 px the web layer touches, not 1001.25");
      const auto& shadow = canvas.ops().back().rrect.rect;
      check(shadow.x == r.x && shadow.w == r.w && shadow.h == r.h,
            "Shadow is cast by the same pixel-snapped card");
    }
  }

  // 6c. Empty window: Zan hides the pane's ContentsWebView and leaves the pane
  // itself visible, with no layout of MultiContentsView. Real page -> empty ->
  // real page must paint 8 / 0 / 8 pieces.
  {
    views::View host2;
    views::View pane;
    auto* scrim = pane.AddChildView(std::make_unique<views::View>());
    auto* web = pane.AddChildView(std::make_unique<views::View>());
    web->meta_.type_name_ = "ContentsWebView";
    zan::ZanInsetCornerMasks masks2;
    masks2.AttachToHost(&host2);
    views::ProposedLayout l2;
    l2.child_layouts.emplace_back(&pane, true, pane0);
    masks2.PopulateChildLayouts(host_rect, true, 10.0f, pane.GetVisible(), pane0,
                                &l2.child_layouts);
    masks2.SyncFromAppliedLayout(l2, &pane, true, 10.0f, kSpaceBg);
    for (const auto& cl : l2.child_layouts) {
      cl.child_view->SetVisible(cl.visible);
      cl.child_view->SetBoundsRect(cl.bounds);
    }
    auto painted = [&] {
      int n = 0;
      for (const auto& child : host2.children_) {
        gfx::Canvas canvas;
        child->OnPaint(&canvas);
        n += !canvas.ops().empty();
      }
      return n;
    };
    check(web->observers_.size() == 1, "The pane's ContentsWebView is observed");
    check(scrim->observers_.empty(), "Other pane children are not");
    check(painted() == 8, "Real page paints 8 pieces");
    const int paints_before = host2.children_[0]->paint_count_;
    web->SetVisible(false);
    check(pane.GetVisible(), "The pane itself stays visible");
    check(painted() == 0, "Empty window paints 0 pieces, with no layout");
    check(host2.children_[0]->paint_count_ == paints_before + 1,
          "Hiding the web view repaints the pieces");
    masks2.SyncFromAppliedLayout(l2, &pane, true, 10.0f, kSpaceBg);
    check(painted() == 0, "A layout while empty still paints 0");
    web->SetVisible(true);
    check(painted() == 8, "Back to a real page paints 8 pieces");

    // A window opened empty: the web view is already hidden at the first sync.
    web->SetVisible(false);
    zan::ZanInsetCornerMasks masks3;
    views::View host3;
    masks3.AttachToHost(&host3);
    views::ProposedLayout l3;
    l3.child_layouts.emplace_back(&pane, true, pane0);
    masks3.PopulateChildLayouts(host_rect, true, 10.0f, true, pane0,
                                &l3.child_layouts);
    masks3.SyncFromAppliedLayout(l3, &pane, true, 10.0f, kSpaceBg);
    int n3 = 0;
    for (const auto& cl : l3.child_layouts) {
      cl.child_view->SetVisible(cl.visible);
      cl.child_view->SetBoundsRect(cl.bounds);
    }
    for (const auto& child : host3.children_) {
      gfx::Canvas canvas;
      child->OnPaint(&canvas);
      n3 += !canvas.ops().empty();
    }
    check(n3 == 0, "A window opened empty paints 0 pieces");
    web->SetVisible(true);

    // The observed web view going away, or Detach, must leave no observer.
    masks3.Detach();
    check(web->observers_.size() == 1, "Detach stops observing");
    masks2.Detach();
    check(web->observers_.empty(), "Detach stops observing");
    zan::ZanInsetCornerMasks masks4;
    views::View host4;
    masks4.AttachToHost(&host4);
    {
      views::View short_pane;
      auto* short_web = short_pane.AddChildView(std::make_unique<views::View>());
      short_web->meta_.type_name_ = "ContentsWebView";
      short_web->SetVisible(false);
      views::ProposedLayout l4;
      l4.child_layouts.emplace_back(&short_pane, true, pane0);
      masks4.PopulateChildLayouts(host_rect, true, 10.0f, true, pane0,
                                  &l4.child_layouts);
      masks4.SyncFromAppliedLayout(l4, &short_pane, true, 10.0f, kSpaceBg);
    }
    masks4.SetColor(0xFF000000);
  }

  // 7. Detach clears raw pointers safely.
  masks.Detach();
  masks.SetColor(0xFF000000);

  std::printf("INSET_CORNER_MASKS_RUNTIME_PASS checks=%d\n", g_checks);
  return 0;
}
"""


def run_mcv_v4_helper_probe(compiler: str, tmp_path: pathlib.Path):
    """Extract and compile the REAL `v4HelpersBlock` from `apply-patches.mjs`."""
    js = APPLY_PATCHES.read_text(encoding="utf-8")
    marker = "const v4HelpersBlock = `"
    start = js.index(marker) + len(marker)
    end = js.index("`;\n\n    const applyToV5", start)
    helpers_cpp = js[start:end]

    probe_src = f"""
#define USE_AURA 1
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "zan_empty_tab_policy.h"
#include "zan_inset_corner_policy.h"

using SkColor = uint32_t;
inline constexpr uint8_t SK_AlphaOPAQUE = 0xFF;
inline constexpr SkColor SK_ColorTRANSPARENT = 0x00000000;
inline constexpr uint8_t SkColorGetA(SkColor c) {{ return (c >> 24) & 0xFF; }}

struct SkColor4f {{
  SkColor value = 0;
  float fA = 0.0f;
  static SkColor4f FromColor(SkColor c) {{
    return {{c, static_cast<float>(SkColorGetA(c)) / 255.0f}};
  }}
  SkColor toSkColor() const {{ return value; }}
}};

template <typename T>
class raw_ptr {{
 public:
  raw_ptr() = default;
  raw_ptr(T* p) : ptr_(p) {{}}
  raw_ptr& operator=(T* p) {{ ptr_ = p; return *this; }}
  T* get() const {{ return ptr_; }}
  operator T*() const {{ return ptr_; }}
 private:
  T* ptr_ = nullptr;
}};

namespace base {{
struct RepeatingClosure {{
  std::function<void()> fn;
  RepeatingClosure() = default;
  template <typename F>
  RepeatingClosure(F f) : fn(std::move(f)) {{}}
  explicit operator bool() const {{ return static_cast<bool>(fn); }}
  void Run() const {{ if (fn) fn(); }}
}};
template <typename T>
class NoDestructor {{
 public:
  T& operator*() {{ return val_; }}
  T* operator->() {{ return &val_; }}
 private:
  T val_;
}};
}}  // namespace base

namespace gfx {{
struct RoundedCornersF {{
  float r = 0.0f;
  constexpr RoundedCornersF() = default;
  constexpr explicit RoundedCornersF(float v) : r(v) {{}}
  constexpr bool operator==(const RoundedCornersF&) const = default;
}};
}}  // namespace gfx

namespace content {{
class WebContentsObserver;
class WebContents {{
 public:
  std::vector<WebContentsObserver*> observers;
  WebContentsObserver* currently_notified = nullptr;
  int self_readds = 0;
  int mutations_during_ready = 0;
  void AddObserver(WebContentsObserver* o) {{
    if (currently_notified != nullptr) {{
      ++mutations_during_ready;
      if (currently_notified == o) ++self_readds;
    }}
    observers.push_back(o);
  }}
  void RemoveObserver(WebContentsObserver* o) {{
    if (currently_notified != nullptr) {{
      ++mutations_during_ready;
    }}
    observers.erase(std::remove(observers.begin(), observers.end(), o),
                    observers.end());
  }}
  void NotifyRenderViewReady();
}};
class WebContentsObserver {{
 public:
  virtual ~WebContentsObserver() {{ Observe(nullptr); }}
  void Observe(WebContents* wc) {{
    if (wc_ == wc) return;
    if (wc_) wc_->RemoveObserver(this);
    wc_ = wc;
    if (wc_) wc_->AddObserver(this);
  }}
  WebContents* web_contents() const {{ return wc_; }}
  virtual void RenderViewReady() {{}}
  virtual void WebContentsDestroyed() {{}}
 private:
  WebContents* wc_ = nullptr;
}};
void WebContents::NotifyRenderViewReady() {{
  auto snap = observers;
  for (auto* o : snap) {{
    currently_notified = o;
    o->RenderViewReady();
    currently_notified = nullptr;
  }}
}}
}}  // namespace content

struct SolidLayer {{
  SkColor4f color = SkColor4f::FromColor(0xFFFFFFFFu);
  SkColor4f background_color() const {{ return color; }}
  void SetColor(SkColor4f c) {{ color = c; }}
}};

struct StubLayer {{
  bool textured = false;
  SolidLayer solid;
  SolidLayer* AsSolidColor() {{ return textured ? nullptr : &solid; }}
}};

namespace views {{
class View {{
 public:
  mutable StubLayer layer_storage;
  StubLayer* layer() const {{ return &layer_storage; }}
  bool has_widget = true;
  const void* GetWidget() const {{ return has_widget ? this : nullptr; }}
  int invalidate_count = 0;
  void InvalidateLayout() {{ ++invalidate_count; }}
  gfx::RoundedCornersF bg_radii;
  const gfx::RoundedCornersF& GetRoundedCorners() const {{ return bg_radii; }}
  void SetRoundedCorners(const gfx::RoundedCornersF& r) {{ bg_radii = r; }}
}};
}}  // namespace views

struct BrowserWindowInterface {{}};
struct BrowserWidget {{
  bool fullscreen = false;
  bool IsFullscreen() const {{ return fullscreen; }}
}};
struct BrowserView {{
  BrowserWindowInterface bwi;
  bool normal = true;
  BrowserWidget widget_storage;
  BrowserWidget* widget_ptr = &widget_storage;
  const BrowserWindowInterface* browser() const {{ return &bwi; }}
  BrowserWidget* browser_widget() const {{ return widget_ptr; }}
  bool GetIsNormalType() const {{ return normal; }}
  // Matches M159 BrowserView::IsFullscreen() which dereferences browser_widget_
  // unconditionally; crashes under ASan/UBSan if called before browser_widget()
  // is checked non-null.
  bool IsFullscreen() const {{ return widget_ptr->IsFullscreen(); }}
}};

struct ContentsWebView : views::View, content::WebContentsObserver {{
  bool background_visible = true;
  bool visible_ = true;
  bool GetVisible() const {{ return visible_; }}
  void SetVisible(bool v) {{ visible_ = v; }}
  void SetWebContents(content::WebContents* wc) {{ Observe(wc); }}
  void SetBackgroundVisible(bool show) {{
    background_visible = show;
    layer()->solid.SetColor(SkColor4f::FromColor(show ? 0xFFFFFFFFu : 0x00000000u));
  }}
  void RenderViewReady() override {{
    layer()->solid.SetColor(
        SkColor4f::FromColor(background_visible ? 0xFFFFFFFFu : 0x00000000u));
  }}
}};

struct ContentsContainerView {{
  ContentsWebView cw;
  gfx::RoundedCornersF last_corners;
  ContentsWebView* contents_view() {{ return &cw; }}
  void SetRoundedCorners(const gfx::RoundedCornersF& r) {{ last_corners = r; }}
}};

struct MultiContentsBackgroundView : views::View {{
  gfx::RoundedCornersF bg_radii;
  const gfx::RoundedCornersF& GetRoundedCorners() const {{ return bg_radii; }}
  void SetRoundedCorners(const gfx::RoundedCornersF& r) {{ bg_radii = r; }}
}};

struct MultiContentsView : views::View {{
  static constexpr float kSplitViewContentCornerRadius = 6.0f;
  static constexpr gfx::RoundedCornersF kSplitViewContentRoundedCorners{{
      kSplitViewContentCornerRadius}};
}};

namespace zan {{
inline bool g_shell_enabled = true;
inline std::optional<uint32_t> g_space_color = 0xFF123456u;
inline int g_unregister_calls = 0;
inline const content::WebContents* g_empty_placeholder_wc = nullptr;
inline bool g_host_hidden_by_route_d = false;
bool IsShellEnabled() {{ return g_shell_enabled; }}
bool IsEmptyPlaceholderTab(const content::WebContents* wc) {{
  return wc != nullptr && wc == g_empty_placeholder_wc;
}}
bool IsHostContentHiddenByRouteD(const BrowserWindowInterface*) {{
  return g_host_hidden_by_route_d;
}}
std::optional<uint32_t> GetFrameColorForBrowser(const BrowserWindowInterface*) {{
  return g_space_color;
}}
void UnregisterFrameColorChangedCallback(const BrowserWindowInterface*, uint64_t) {{
  ++g_unregister_calls;
}}
struct ZanInsetCornerMasks {{
  SkColor last_color = 0;
  bool detached = false;
  void SetColor(SkColor c) {{ last_color = c; }}
  void Detach() {{ detached = true; }}
}};
}}  // namespace zan

{helpers_cpp}

namespace {{
int g_mcv_checks = 0;
void check(bool cond, const char* msg) {{
  ++g_mcv_checks;
  if (!cond) {{
    std::cerr << "MCV PROBE FAIL: " << msg << "\\n";
    std::exit(1);
  }}
}}
}}  // namespace

int main() {{
  MultiContentsView mcv;
  MultiContentsBackgroundView bg_storage;
  raw_ptr<MultiContentsBackgroundView> bg_ptr(&bg_storage);
  MultiContentsBackgroundView& bg = bg_storage;
  BrowserView bv;
  ContentsContainerView c0, c1;
  std::array<ContentsContainerView*, 2> containers{{&c0, &c1}};

  auto state = std::make_unique<ZanMcvState>();
  state->browser = bv.browser();
  state->frame_color_token = 42;
  state->corner_masks = std::make_unique<zan::ZanInsetCornerMasks>();
  auto sync_now = [&](bool is_in_split, bool allow_inv, bool sync_obs = true) {{
    // Pass raw_ptr<MultiContentsBackgroundView> directly — exact M159 call shape!
    SyncZanInsetFrameVisuals(
        &mcv, bg_ptr, &bv, containers, is_in_split,
        MultiContentsView::kSplitViewContentRoundedCorners,
        gfx::RoundedCornersF(0.0f), c0.contents_view(), allow_inv, sync_obs);
  }};
  for (auto& obs : state->wc_observers) {{
    obs = std::make_unique<ZanBackdropWebContentsObserver>(
        [&]() {{ sync_now(false, true, /*sync_obs=*/false); }});
  }}
  ZanMcvStates()[&mcv] = std::move(state);

  // 0. P0 regression (Win11 0.3.4-preview.3 cold-start crash): synchronous
  //    setFrameColor RPC during BrowserView construction when browser_widget()
  //    and GetWidget() are both nullptr MUST NOT dereference browser_widget_
  //    or invoke InvalidateLayout() on an unattached view.
  bv.widget_ptr = nullptr;
  mcv.has_widget = false;
  mcv.invalidate_count = 0;
  sync_now(false, true);
  check(!IsZanBrowserFullscreen(&bv),
        "Null browser_widget reports non-fullscreen without dereference");
  check(IsZanInsetActive(&bv),
        "Null browser_widget keeps normal Zan window inset active safely");
  check(bg.layer()->solid.color.value == 0xFF123456u,
        "Null browser_widget construction sync still applies Space background color");
  check(mcv.invalidate_count == 0,
        "Unattached MultiContentsView skips InvalidateLayout during construction");
  bv.widget_ptr = &bv.widget_storage;
  mcv.has_widget = true;

  // 1. Custom image theme (LAYER_TEXTURED) + opaque Space color => nullopt & mask=0
  bg.layer()->textured = true;
  auto img_color = PeekZanSolidFrameColor(&bg, &bv);
  check(!img_color.has_value(), "Image theme returns nullopt even with Space color");
  check(!ShouldUseZanCornerMask(&bv, &bg, false), "Image theme disables corner mask");
  check(ComputeZanClipCorners(&bv, &bg, false, true,
                              MultiContentsView::kSplitViewContentRoundedCorners,
                              gfx::RoundedCornersF(0.0f)) ==
            gfx::RoundedCornersF(10.0f),
        "Image theme keeps full 10 DIP hardware clip");

  // 2. Solid theme single-pane => mask=1, clip=6 DIP
  bg.layer()->textured = false;
  auto solid_color = PeekZanSolidFrameColor(&bg, &bv);
  check(solid_color.has_value() && *solid_color == 0xFF123456u,
        "Solid theme uses Space color");
  check(ShouldUseZanCornerMask(&bv, &bg, false), "Solid single-pane enables mask");
  check(ComputeZanClipCorners(&bv, &bg, false, true,
                              MultiContentsView::kSplitViewContentRoundedCorners,
                              gfx::RoundedCornersF(0.0f)) ==
            gfx::RoundedCornersF(6.0f),
        "Solid single-pane shrinks hardware clip to 6 DIP");

  // 3. Split View disables extra AA mask and preserves M159 split_radii untouched
  check(!ShouldUseZanCornerMask(&bv, &bg, true), "Split View disables AA mask");
  check(ComputeZanClipCorners(&bv, &bg, true, true,
                              MultiContentsView::kSplitViewContentRoundedCorners,
                              gfx::RoundedCornersF(0.0f)) ==
            MultiContentsView::kSplitViewContentRoundedCorners,
        "Split View preserves MultiContentsView::kSplitViewContentRoundedCorners");

  // 4. Per-pane transparent pane B preserved across enter-inset -> fullscreen exit
  c1.cw.SetBackgroundVisible(false);
  check(!c1.cw.background_visible && c1.cw.layer()->solid.color.value == 0x00000000u,
        "Pane B starts transparent");
  sync_now(false, true);
  check(c0.cw.layer()->solid.color.value == 0xFF123456u,
        "Opaque pane A backdrop adopts Space color");
  check(!c1.cw.background_visible && c1.cw.layer()->solid.color.value == 0x00000000u,
        "Transparent pane B stays untouched in inset mode");
  bv.widget_storage.fullscreen = true;
  sync_now(false, true);
  check(c0.cw.background_visible && c0.cw.layer()->solid.color.value == 0xFFFFFFFFu,
        "Pane A restores native white backdrop on fullscreen");
  check(!c1.cw.background_visible && c1.cw.layer()->solid.color.value == 0x00000000u,
        "Transparent pane B stays transparent on fullscreen exit");
  bv.widget_storage.fullscreen = false;

  // 5. RenderViewReady() after layout synchronously restores Space backdrop
  content::WebContents wc;
  c0.cw.SetWebContents(&wc);  // Registers ContentsWebView observer FIRST.
  sync_now(false, true);      // Registers ZanBackdropWebContentsObserver SECOND.
  check(c0.cw.layer()->solid.color.value == 0xFF123456u,
        "Initial sync sets Space backdrop");
  wc.NotifyRenderViewReady();  // ContentsWebView resets to white, Zan observer restores Space color.
  check(c0.cw.layer()->solid.color.value == 0xFF123456u,
        "RenderViewReady synchronously restores Space backdrop over white reset");
  check(wc.self_readds == 0 && wc.mutations_during_ready == 0,
        "RenderViewReady never re-adds or mutates WebContentsObserverList");

  // 5b. Astra R2 P2: same WebContents detached & re-attached between two syncs
  //     must re-register Zan observer AFTER ContentsWebView so RenderViewReady
  //     still ends with Space backdrop.
  c0.cw.SetWebContents(nullptr);
  c0.cw.SetWebContents(&wc);
  sync_now(false, true);
  check(wc.observers.front() == &c0.cw && wc.observers.back() != &c0.cw,
        "Same-WC reattach re-registers Zan observer after ContentsWebView");
  wc.NotifyRenderViewReady();
  check(c0.cw.layer()->solid.color.value == 0xFF123456u,
        "RenderViewReady after same-WC reattach keeps Space backdrop");
  check(wc.self_readds == 0 && wc.mutations_during_ready == 0,
        "RenderViewReady after same-WC reattach performs zero observer mutations");

  // 5c. Astra R2 P2: pane tinted in inset mode, then switched to transparent
  //     (SetBackgroundVisible(false)), then entering fullscreen OR switching
  //     to custom image theme must remain transparent (never flipped white).
  sync_now(false, true);
  c0.cw.SetBackgroundVisible(false);
  bv.widget_storage.fullscreen = true;
  sync_now(false, true);
  check(!c0.cw.background_visible && c0.cw.layer()->solid.color.value == 0u,
        "Tinted -> transparent -> fullscreen stays transparent");
  bv.widget_storage.fullscreen = false;
  bg.layer()->textured = false;
  c0.cw.SetBackgroundVisible(true);
  sync_now(false, true);
  c0.cw.SetBackgroundVisible(false);
  bg.layer()->textured = true;
  sync_now(false, true);
  check(!c0.cw.background_visible && c0.cw.layer()->solid.color.value == 0u,
        "Tinted -> transparent -> image theme stays transparent");
  bg.layer()->textured = false;
  c0.cw.SetBackgroundVisible(true);

  // 5d. P2 #4 (#D3E3FD top-left 4 DIP blue corner leak): in Zan inset mode,
  //     MultiContentsBackgroundView stays square (0 DIP) while requested_bg_radii
  //     preserves Chromium's requested 4 DIP radii and restores it on fullscreen.
  ZanMcvState* st = GetZanMcvState(&mcv);
  st->requested_bg_radii = gfx::RoundedCornersF(4.0f);
  bg.SetRoundedCorners(gfx::RoundedCornersF(4.0f));
  bv.widget_storage.fullscreen = false;
  sync_now(false, true);
  check(bg.GetRoundedCorners() == gfx::RoundedCornersF(0.0f),
        "Zan inset clears MultiContentsBackgroundView rounded corners to 0 DIP");
  check(st->requested_bg_radii == gfx::RoundedCornersF(4.0f),
        "Requested background radii preserved in ZanMcvState");
  bv.widget_storage.fullscreen = true;
  sync_now(false, true);
  check(bg.GetRoundedCorners() == gfx::RoundedCornersF(4.0f),
        "Fullscreen restores requested MultiContentsBackgroundView radii");
  bv.widget_storage.fullscreen = false;
  sync_now(false, true);
  check(bg.GetRoundedCorners() == gfx::RoundedCornersF(0.0f),
        "Exiting fullscreen re-squares MultiContentsBackgroundView");

  // 5e. Single-source-of-truth empty-state visibility + Route D Host ownership:
  // Basic hide/show + untouched null-WebContents inactive split container:
  c0.cw.SetVisible(true);
  c1.cw.SetWebContents(nullptr);
  c1.cw.SetVisible(false);
  zan::g_host_hidden_by_route_d = false;
  zan::g_empty_placeholder_wc = &wc;
  sync_now(false, true);
  check(!c0.cw.GetVisible(), "Empty placeholder hides visible ContentsWebView");
  check(!c1.cw.GetVisible(), "Null-WebContents inactive container stays untouched");
  zan::g_empty_placeholder_wc = nullptr;
  sync_now(false, true);
  check(c0.cw.GetVisible(), "Exiting empty placeholder restores ContentsWebView");
  check(!c1.cw.GetVisible(), "Null-WebContents inactive container still untouched");

  // Forward order: Route D hides Host first -> Host becomes empty -> Host gets real tab:
  zan::g_host_hidden_by_route_d = true;
  c0.cw.SetVisible(false);
  zan::g_empty_placeholder_wc = &wc;
  sync_now(false, true);
  check(!c0.cw.GetVisible(), "Forward order: Route D hidden Host stays hidden on empty placeholder");
  zan::g_empty_placeholder_wc = nullptr;
  sync_now(false, true);
  check(!c0.cw.GetVisible(), "Forward order: Route D hidden Host stays hidden when Host gets real tab");

  // Reverse order (R2 counterexample): Host hidden by empty gate FIRST ->
  // switch to Member -> Host receives background real tab / in-place navigation
  // while Member is still active -> Host MUST remain hidden!
  zan::g_host_hidden_by_route_d = false;
  c0.cw.SetVisible(true);
  zan::g_empty_placeholder_wc = &wc;
  sync_now(false, true);
  check(!c0.cw.GetVisible(), "Reverse order: empty gate hides Host first");
  // Switch to Member (SetHostContentVisible(false)):
  zan::g_host_hidden_by_route_d = true;
  // Background real tab / in-place navigation clears placeholder while Member active:
  zan::g_empty_placeholder_wc = nullptr;
  sync_now(false, true);
  check(!c0.cw.GetVisible(),
        "Reverse order: Host MUST stay hidden while Member is active even after background real tab");

  // Switch back to Host while Host is STILL empty -> SetHostContentVisible(true)
  // skips placeholder -> subsequent real tab restores visibility immediately:
  zan::g_empty_placeholder_wc = &wc;
  zan::g_host_hidden_by_route_d = false;  // SetHostContentVisible(true) clears flag
  if (zan::ShouldShowHostWebViewOnRouteDRestore(
          c0.cw.web_contents() != nullptr,
          zan::IsEmptyPlaceholderTab(c0.cw.web_contents()))) {{
    c0.cw.SetVisible(true);
  }}
  check(!c0.cw.GetVisible(),
        "Switch back to empty Host skips SetVisible(true) on placeholder");
  sync_now(false, true);
  check(!c0.cw.GetVisible(), "Empty Host stays hidden after SyncZanInsetFrameVisuals");
  zan::g_empty_placeholder_wc = nullptr;  // User opens real tab in Host
  sync_now(false, true);
  check(c0.cw.GetVisible(), "Opening real tab in previously empty Host restores visibility");

  // Split-view second pane appearing while Member is active MUST be hidden by
  // SyncZanInsetFrameVisuals, and restored when switching back to Host:
  content::WebContents wc_split;
  zan::g_host_hidden_by_route_d = true;
  c0.cw.SetVisible(false);
  c1.cw.SetWebContents(&wc_split);
  c1.cw.SetVisible(true);  // Default views::View visible_=true on newly bound slot
  sync_now(true, true);
  check(!c0.cw.GetVisible() && !c1.cw.GetVisible(),
        "Newly populated split pane while Member is active MUST be hidden");
  // Returning to Host restores BOTH populated split panes, while skipping unbound slots:
  zan::g_host_hidden_by_route_d = false;
  sync_now(true, true);
  check(c0.cw.GetVisible() && c1.cw.GetVisible(),
        "Returning to Host restores both populated split panes");
  // Collapsing split view while Member is active leaves unbound slot hidden on restore:
  c1.cw.SetWebContents(nullptr);
  c1.cw.SetVisible(false);
  check(!zan::ShouldShowHostWebViewOnRouteDRestore(
            c1.cw.web_contents() != nullptr,
            zan::IsEmptyPlaceholderTab(c1.cw.web_contents())),
        "Route D restore skips unbound null-WebContents split slot");

  // 6. DestroyZanMcvState unregisters callback, detaches masks, and disconnects observers
  DestroyZanMcvState(&mcv);
  check(zan::g_unregister_calls == 1, "DestroyZanMcvState unregisters frame callback");
  check(GetZanMcvState(&mcv) == nullptr, "DestroyZanMcvState erases map entry");
  check(wc.observers.size() == 1, "DestroyZanMcvState unregisters WebContentsObserver");
  c0.cw.SetWebContents(nullptr);

  std::printf("MCV_V4_HELPER_PROBE_PASS checks=%d\\n", g_mcv_checks);
  return 0;
}}
"""
    mcv_src = tmp_path / "mcv_v4_probe.cc"
    mcv_exe = tmp_path / ("mcv_v4_probe.exe" if platform.system() == "Windows" else "mcv_v4_probe")
    mcv_src.write_text(probe_src, encoding="utf-8")
    cmd = [
        compiler,
        "-std=c++20",
        "-Wall",
        "-Wextra",
        "-Werror",
    ]
    if platform.system() in ("Darwin", "Linux"):
        cmd += ["-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    cmd += [
        f"-I{ZAN_DIR}",
        str(mcv_src),
        "-o",
        str(mcv_exe),
    ]
    subprocess.run(cmd, check=True)
    res = subprocess.run([str(mcv_exe)], check=True, capture_output=True, text=True)
    print(res.stdout.strip())


def main():
    masks_cc = MASKS_CC.read_text(encoding="utf-8")
    masks_h = MASKS_H.read_text(encoding="utf-8")
    build_gn = BUILD_GN.read_text(encoding="utf-8")

    assert "SetPaintToLayer(ui::LAYER_TEXTURED);" in masks_cc
    assert "layer()->SetFillsBoundsOpaquely(false);" in masks_cc
    assert "SetCanProcessEventsWithinSubtree(false);" in masks_cc
    assert "GetViewAccessibility().SetIsInvisible(true);" in masks_cc
    assert "SkClipOp::kDifference" in masks_cc
    assert "ComputeInsetFramePieces" in masks_cc
    assert "SnapCardToDevicePixels" in masks_cc
    assert "flags.setAntiAlias(true);" in masks_cc
    assert "MirrorContainerInTileForPaint" in masks_cc
    assert "base::i18n::IsRTL()" in masks_cc
    assert 'source_set("zan_inset_corners")' in build_gn
    assert '"zan_inset_corner_masks.cc"' in build_gn
    assert '"zan_inset_corner_policy.h"' in build_gn
    assert "class ZanInsetCornerMasks" in masks_h

    compiler = os.environ.get("CXX", "clang++")
    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = pathlib.Path(tmp)
        # 1. Policy geometry unit test
        src = tmp_path / "policy_test.cc"
        exe = tmp_path / "policy_bin"
        src.write_text(POLICY_HARNESS, encoding="utf-8")
        subprocess.run(
            [
                compiler,
                "-std=c++20",
                "-Wall",
                "-Wextra",
                "-Werror",
                f"-I{ZAN_DIR}",
                str(src),
                "-o",
                str(exe),
            ],
            check=True,
        )
        res1 = subprocess.run([str(exe)], check=True, capture_output=True, text=True)
        print(res1.stdout.strip())

        # 2. Real production `zan_inset_corner_masks.cc`
        stub_inc = tmp_path / "stubs"
        for rel, content in STUB_HEADERS.items():
            p = stub_inc / rel
            p.parent.mkdir(parents=True, exist_ok=True)
            p.write_text(content, encoding="utf-8")
        rt_src = tmp_path / "runtime_test.cc"
        rt_exe = tmp_path / "runtime_bin"
        rt_src.write_text(RUNTIME_HARNESS, encoding="utf-8")
        subprocess.run(
            [
                compiler,
                "-std=c++20",
                "-Wall",
                "-Wextra",
                "-Werror",
                f"-I{ROOT / 'engine/overlay'}",
                f"-I{stub_inc}",
                str(MASKS_CC),
                str(rt_src),
                "-o",
                str(rt_exe),
            ],
            check=True,
        )
        res2 = subprocess.run([str(rt_exe)], check=True, capture_output=True, text=True)
        print(res2.stdout.strip())

        # 3. Real extracted `multi_contents_view.cc` V4 anonymous-namespace helpers
        run_mcv_v4_helper_probe(compiler, tmp_path)
        print("INSET_CORNER_MASKS_TEST_PASS")


if __name__ == "__main__":
    main()
