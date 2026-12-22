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
       the pixel-snapped card, frame fill in corners, `0 1px 6px` shadow), light/dark shadow density,
       idempotent repaint skip, Space switch `SetColor`, real page -> empty window -> real page painting
       8 / 0 / 8 with no layout, and `Detach()`.
     - Non-Aura (macOS) pieces: the same 8, shadow alone, no frame fill over the card's corners.
     - The card's side shadow in the sidebar's resize strip while the docked sidebar claims the frame
       gap: placed beside the card, faded out across the strip, hidden when the strip leaves the card or
       the page is hidden, both teardown orders.
  3. Real extracted `multi_contents_view.cc` V3 anonymous-namespace helpers from `engine/patches/0004-sidebar-and-frame.patch`:
     - Compiles cleanly against M159 `MultiContentsView` class layout (no undeclared `kSplitViewContentRoundedCorners`).
     - Custom image theme (`LAYER_TEXTURED`) + opaque Space color returns `std::nullopt` (`mask=0`).
     - Per-pane transparent `SetBackgroundVisible(false)` is preserved when exiting inset/fullscreen.
     - `RenderViewReady()` after `ContentsWebView::UpdateBackgroundColor()` synchronously restores Space backdrop.
     - Split View disables extra AA mask and preserves `split_radii` untouched.
"""

import pathlib
import tempfile

import chromium_test_stubs as stubs
from cpp_host_harness import (
    ZAN_DIR,
    compile_and_run,
    cxx_compiler,
    extract_slice,
    with_probes,
)
from patch_sources import patch_source
MASKS_CC = ZAN_DIR / "zan_inset_corner_masks.cc"
MCV = "chrome/browser/ui/views/frame/multi_contents_view.cc"

POLICY_HARNESS = r"""
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>

#include "zan_empty_tab_policy.h"
#include "zan_frame_theme_policy.h"
#include "zan_inset_corner_policy.h"

namespace policy {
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

int Run() {
  // 1. Policy enablement matrix (single-pane non-fullscreen Aura with solid bg only)
  check(zan::ShouldInsetCornerMasksPaintCard(true, false, false), "Web page paints its frame");
  check(zan::ShouldInsetCornerMasksPaintCard(false, true, false), "Backdrop keeps the card's frame");
  check(zan::ShouldInsetCornerMasksPaintCard(false, false, true), "NTP alone keeps the frame");
  check(zan::ShouldInsetCornerMasksPaintCard(true, true, true), "The frame holds during a swap");
  check(!zan::ShouldInsetCornerMasksPaintCard(false, false, false), "Hidden host has no frame");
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
  check(zan::ShouldUseInsetCornerMask(true, true, false, false, true, true, false),
        "Opaque Aura single-pane enables corner mask");
  check(!zan::ShouldUseInsetCornerMask(true, true, false, false, true, true, true),
        "Translucent Aura frame disables corner mask so full 10 DIP clip matches shadow cutout");
  // The card shadow is the same matrix on every platform.
  check(zan::ShouldUseInsetCardShadow(true, true, false, false, true),
        "Single-pane normal non-fullscreen with solid frame color draws the card shadow (macOS too)");
  check(!zan::ShouldUseInsetCardShadow(true, true, false, true, true) &&
            !zan::ShouldUseInsetCardShadow(true, true, true, false, true) &&
            !zan::ShouldUseInsetCardShadow(true, false, false, false, true) &&
            !zan::ShouldUseInsetCardShadow(true, true, false, false, false) &&
            !zan::ShouldUseInsetCardShadow(false, true, false, false, true),
        "Split View, fullscreen, popup, image theme and no shell draw no card shadow");
  {
    // Arc 1.170, light Space: the frame is darkened 11.6% beside the card,
    // 7.8% above it and 14.3% below it, and is clear 7 DIP out.
    const double alpha = zan::kZanCardShadowAlphaOnLight / 255.0;
    const auto at = [&](double out) {
      return alpha * 0.5 * std::erfc(out / (zan::kZanCardShadowSigma * std::sqrt(2.0)));
    };
    check(std::abs(at(0.0) - 0.116) < 0.01, "Side shadow is Arc's at the card's edge");
    check(std::abs(at(zan::kZanCardShadowOffsetY) - 0.078) < 0.015,
          "Top shadow is Arc's at the card's edge");
    check(std::abs(at(-zan::kZanCardShadowOffsetY) - 0.143) < 0.015,
          "Bottom shadow is Arc's at the card's edge");
    check(at(7.0) < 0.005, "Side shadow is gone 7 DIP out");
    check(at(zan::kZanCardShadowReach - zan::kZanCardShadowOffsetY) < 0.004,
          "Bottom shadow is under 1/255 where the 8 DIP gutter ends");
  }
  {
    // The sidebar's 4 DIP resize strip against the card's left side: the
    // docked sidebar claimed the frame gap, so the card starts where the strip
    // ends. The card is 8 DIP below the strip's top, as in the window.
    const zan::InsetRect strip{0, 0, 4, 800};
    const auto piece = zan::ComputeCardSideShadowPiece(
        strip, zan::InsetRect{4, 8, 1028, 784}, 10.0f, false);
    check(piece.visible && piece.bounds_in_host == (zan::InsetRect{0, 0, 4, 800}),
          "Side piece fills the strip one shadow reach past the card's top and bottom");
    check(piece.container_in_tile == (zan::InsetRect{4, 8, 1028, 784}) &&
              piece.radius == 10.0f,
          "Side piece draws the whole card's shadow from where the card is");
    const auto tall = zan::ComputeCardSideShadowPiece(
        zan::InsetRect{0, 0, 4, 900}, zan::InsetRect{4, 40, 1028, 700}, 10.0f, false);
    check(tall.bounds_in_host == (zan::InsetRect{0, 32, 4, 716}) &&
              tall.container_in_tile == (zan::InsetRect{4, 8, 1028, 700}),
          "A strip taller than the card is covered beside the card only");
    check(!zan::ComputeCardSideShadowPiece(strip, zan::InsetRect{12, 8, 1020, 784},
                                           10.0f, false).visible,
          "A frame gap between strip and card: the card's own left strip draws there");
    check(!zan::ComputeCardSideShadowPiece(strip, zan::InsetRect{-236, 8, 1272, 784},
                                           10.0f, false).visible,
          "A strip floating over the page has no side piece");
    check(!zan::ComputeCardSideShadowPiece(strip, zan::InsetRect{}, 10.0f, false).visible &&
              !zan::ComputeCardSideShadowPiece(strip, zan::InsetRect{4, 8, 1028, 784},
                                               0.0f, false).visible,
          "No card, no side piece");
    // RTL: the card is painted to the strip's left; the piece stores it logical.
    const auto rtl = zan::ComputeCardSideShadowPiece(
        strip, zan::InsetRect{-1028, 8, 1028, 784}, 10.0f, true);
    check(rtl.visible &&
              zan::MirrorContainerInTileForPaint(4, rtl.container_in_tile, true) ==
                  (zan::InsetRect{-1028, 8, 1028, 784}),
          "RTL: the piece paints the card where it is, left of the strip");
  }

  // 2. Hardware clip radius
  check(zan::ComputeHardwareClipRadius(10.0f, true) == 6.0f,
        "Aura single-pane clip radius shrinks by 4 DIP to 6 DIP");
  check(zan::ComputeHardwareClipRadius(10.0f, false) == 10.0f,
        "Fallback without AA mask preserves full 10 DIP clip");
  check(zan::ComputeHardwareClipRadius(0.0f, true) == 0.0f,
        "Zero visual radius maps to zero clip");

  // 2b. macOS card radius: concentric with the window, never under 10 DIP.
  check(zan::ConcentricInsetCornerRadius(26.0, 8) == 18.0f,
        "A 26 DIP window radius less the 8 DIP gutter gives an 18 DIP card");
  check(zan::ConcentricInsetCornerRadius(15.0, 8) == zan::kZanInsetCornerRadius,
        "A small window radius keeps the fixed 10 DIP card radius");
  check(zan::ConcentricInsetCornerRadius(0.0, 8) == zan::kZanInsetCornerRadius,
        "A square window keeps the fixed card radius");
  check(zan::ConcentricInsetCornerRadius(
            std::numeric_limits<double>::quiet_NaN(), 8) ==
            zan::kZanInsetCornerRadius,
        "A non-finite window radius keeps the fixed card radius");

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

  // 11. Bar cutout: the card's top corners redrawn under a bar that covers the
  // card's top edge (Windows compact header, 32 DIP tall at frame y 1).
  {
    const zan::InsetRect bar{240, 1, 1040, 32};
    const zan::InsetRect card{248, 9, 1024, 783};
    const auto cut = zan::ComputeBarCutoutPieces(bar, card, 10.0f, false, true);
    check(cut[0].visible && cut[1].visible && cut[2].visible,
          "Both cutout tiles and the top strip show");
    check(cut[0].bounds_in_host == (zan::InsetRect{0, 24, 20, 32}),
          "Left tile: 8 DIP gutter + 12 DIP corner, from 8 DIP above the bar's bottom to 24 DIP below");
    check(cut[1].bounds_in_host == (zan::InsetRect{1020, 24, 20, 32}),
          "Right tile ends at the bar's right edge");
    check(cut[2].bounds_in_host == (zan::InsetRect{20, 24, 1000, 8}),
          "Top strip: the bar's last 8 DIP between the tiles");
    check(cut[0].container_in_tile == (zan::InsetRect{8, 8, 1024, 759}),
          "Left tile draws the card from the bar's bottom edge down");
    check(cut[1].container_in_tile == (zan::InsetRect{-1012, 8, 1024, 759}),
          "Right tile draws the same card");
    check(cut[2].container_in_tile == (zan::InsetRect{-12, 8, 1024, 759}),
          "Top strip draws the same card");
    check(cut[0].radius == 10.0f && cut[1].radius == 10.0f,
          "Cutout keeps the card's 10 DIP radius");
    for (const auto& t : cut) {
      check(t.bounds_in_host.y == bar.h - zan::kZanCardShadowReach,
            "Every piece starts one shadow reach above the bar's bottom edge");
      check(t.bounds_in_host.x >= 0 && t.bounds_in_host.right() <= bar.w,
            "Pieces stay within the bar's width");
    }
    check(cut[2].bounds_in_host.bottom() == bar.h,
          "The top strip never reaches below the bar: no web pixel under it");
    check(cut[0].bounds_in_host.bottom() == bar.h + zan::kZanBarCutoutDrop &&
              cut[1].bounds_in_host.bottom() == bar.h + zan::kZanBarCutoutDrop,
          "Tiles hang 24 DIP below the bar, where the side shadow has settled");
    check(zan::kZanBarCutoutDrop % zan::kZanInsetPieceGrid == 0,
          "The drop sits on the pixel grid");
    // Gaussian tail of the side shadow still missing at the tile's bottom edge:
    // 0.5 * erfc((drop - offset) / (sigma * sqrt 2)) of the edge alpha.
    const double missing =
        0.5 * std::erfc((zan::kZanBarCutoutDrop - zan::kZanCardShadowOffsetY) /
                        (zan::kZanCardShadowSigma * std::sqrt(2.0)));
    check(missing * zan::kZanCardShadowAlphaOnDark < 0.01,
          "At the tile's bottom edge the side shadow is within 0.01/255 of steady");

    // RTL: Views mirrors the bar and its children, so the same card seen at
    // its mirrored visual place gives the same logical tiles.
    const zan::InsetRect rtl_bar{0, 1, 1040, 32};
    const zan::InsetRect ltr_card{248, 9, 1020, 783};   // 8 left, 12 right
    const zan::InsetRect rtl_card{12, 9, 1020, 783};    // mirrored: 12 left, 8 right
    const auto ltr_cut = zan::ComputeBarCutoutPieces(bar, ltr_card, 10.0f, false, true);
    const auto rtl_cut = zan::ComputeBarCutoutPieces(rtl_bar, rtl_card, 10.0f, true, true);
    check(ltr_cut[1].bounds_in_host == (zan::InsetRect{1016, 24, 20, 32}),
          "A 12 DIP trailing gutter is covered for the 8 DIP shadow reach only");
    // Pieces are named by where they are painted and cut from the painted
    // card's left edge; their stored bounds are mirrored back to logical.
    check(rtl_cut[0].bounds_in_host == (zan::InsetRect{1016, 24, 20, 32}),
          "RTL: the piece painted at the left (bar x 4..24) is logical x 1016");
    check(rtl_cut[1].bounds_in_host == (zan::InsetRect{0, 24, 20, 32}),
          "RTL: the piece painted at the right (bar x 1020..1040) is logical x 0");
    check(rtl_cut[2].bounds_in_host == (zan::InsetRect{20, 24, 996, 8}),
          "RTL: the top strip fills between them");
    for (int i = 0; i < 3; ++i) {
      const auto& b = rtl_cut[i].bounds_in_host;
      const auto in_paint = zan::MirrorContainerInTileForPaint(
          b.w, rtl_cut[i].container_in_tile, /*is_rtl=*/true);
      const int painted_x = 1040 - b.right();
      check(painted_x + in_paint.x == 12 && in_paint.w == 1020 && in_paint.y == 8,
            "RTL: every piece paints the card at its painted place, bar x 12");
    }

    // Whole-pixel registration at every scale, odd sizes included: each tile
    // origin is a whole pixel count from the card edge it draws and from the
    // bar's top-left, which is the tile layer's parent origin.
    for (double scale : {1.0, 1.25, 1.5, 1.75, 2.0}) {
      // 1018 / 1015 / 1014 with 8 DIP gutters are cards 1002 / 999 / 998 wide:
      // far edges that fall between pixels at 125% / 150% / 175%.
      for (int bar_w : {1040, 1041, 1017, 723, 1018, 1015, 1014}) {
        for (int lead : {0, 4, 6, 8, 11}) {
          for (int trail : {0, 5, 8, 9}) {
            const zan::InsetRect b{240, 1, bar_w, 32};
            const zan::InsetRect c{240 + lead, 9, bar_w - lead - trail, 700};
            const auto t = zan::ComputeBarCutoutPieces(b, c, 10.0f, false, true);
            check(t[0].visible && t[1].visible, "Tiles show for any gutter");
            check(IsWholePixels(t[0].bounds_in_host.x - lead, scale) &&
                      IsWholePixels(t[1].bounds_in_host.x - lead, scale),
                  "Both tile origins are whole pixel counts from the card's left edge, like the card's own pieces");
            check(t[1].bounds_in_host.right() ==
                      lead + c.w + std::min(trail, zan::kZanCardShadowReach) &&
                      t[1].bounds_in_host.x <= lead + c.w - 12 &&
                      t[1].bounds_in_host.x > lead + c.w - 16,
                  "Right tile covers the corner and the gutter's shadow reach");
            const auto own = zan::ComputeInsetFramePieces(
                zan::InsetRect{0, 0, bar_w, 800},
                zan::InsetRect{lead, 8, c.w, 784}, 10.0f, true);
            check(own.corners[0].bounds_in_host.x == t[0].bounds_in_host.x &&
                      own.corners[0].bounds_in_host.right() == t[0].bounds_in_host.right() &&
                      own.corners[1].bounds_in_host.x == t[1].bounds_in_host.x &&
                      own.corners[1].bounds_in_host.right() == t[1].bounds_in_host.right(),
                  "Tiles span exactly the columns of the card's own top corner tiles");
            check(IsWholePixels(t[0].bounds_in_host.y, scale) &&
                      IsWholePixels(t[1].bounds_in_host.y, scale) &&
                      IsWholePixels(t[0].bounds_in_host.bottom(), scale),
                  "Tile top and bottom are whole pixel counts from the bar's top");
            for (const auto& piece : t) {
              const auto e = zan::SnapCardToDevicePixels(
                  piece.container_in_tile, static_cast<float>(scale));
              const double want_left = std::round((lead - piece.bounds_in_host.x) * scale);
              check(std::fabs(e.left * scale - want_left) < 1e-3 &&
                        std::fabs(e.right * scale - (want_left + std::ceil(c.w * scale - 1e-4))) < 1e-3 &&
                        std::fabs(e.top * scale - std::round(8 * scale)) < 1e-3,
                    "Every piece clips out the same whole-pixel card, far edge rounded outward");
            }
            check(t[2].visible &&
                      IsWholePixels(t[2].bounds_in_host.x - lead, scale) &&
                      t[2].bounds_in_host.x == t[0].bounds_in_host.right() &&
                      t[2].bounds_in_host.right() == t[1].bounds_in_host.x,
                  "Top strip fills the gap between the tiles on the same grid");
            check(t[0].bounds_in_host.x >= 0 && t[1].bounds_in_host.right() <= bar_w,
                  "Tiles never leave the bar's width");
            check(t[0].container_in_tile.x + t[0].bounds_in_host.x == lead &&
                      t[1].container_in_tile.x + t[1].bounds_in_host.x == lead,
                  "Both tiles draw the card at its real x");
          }
        }
      }
    }

    // No leading gutter: the tile is the corner alone.
    const auto flush = zan::ComputeBarCutoutPieces(
        bar, zan::InsetRect{240, 9, 1032, 783}, 10.0f, false, true);
    check(flush[0].bounds_in_host == (zan::InsetRect{0, 24, 12, 32}),
          "Card flush with the bar's leading edge: 12 DIP corner only");

    // Narrow card and short card: radius clamps, tiles never overlap.
    const auto narrow = zan::ComputeBarCutoutPieces(
        bar, zan::InsetRect{248, 9, 16, 783}, 10.0f, false, true);
    check(narrow[0].radius == 8.0f, "Narrow card clamps the radius to half its width");
    check(!RectsOverlap(narrow[0].bounds_in_host, narrow[1].bounds_in_host),
          "Narrow card tiles do not overlap");
    check(!narrow[2].visible, "Narrow card: no room for a top strip");
    const auto shallow = zan::ComputeBarCutoutPieces(
        bar, zan::InsetRect{248, 9, 1024, 34}, 10.0f, false, true);
    check(narrow[0].bounds_in_host == (zan::InsetRect{0, 24, 16, 32}) &&
              narrow[1].bounds_in_host == (zan::InsetRect{16, 24, 16, 32}),
          "Narrow card: one cut in the middle, on the grid");
    check(shallow[0].radius == 5.0f && shallow[0].bounds_in_host.bottom() == 32 + 10,
          "Only 10 DIP of card left under the bar: radius halves, tile stops at the card's bottom");

    // Off: card masks off (split view, fullscreen, image theme), card not
    // under the bar, card wider than the bar, nothing to draw.
    auto hidden = [&](const std::array<zan::CornerMaskTileSpec, 3>& t) {
      return !t[0].visible && !t[1].visible && !t[2].visible;
    };
    check(hidden(zan::ComputeBarCutoutPieces(bar, card, 10.0f, false, false)),
          "Card corner masks off: no cutout");
    check(hidden(zan::ComputeBarCutoutPieces(bar, zan::InsetRect{248, 33, 1024, 700}, 10.0f, false, true)),
          "Card starts below the bar: no cutout");
    check(hidden(zan::ComputeBarCutoutPieces(bar, zan::InsetRect{248, 9, 1024, 24}, 10.0f, false, true)),
          "Card ends at the bar's bottom edge: no cutout");
    check(hidden(zan::ComputeBarCutoutPieces(bar, zan::InsetRect{0, 9, 240, 783}, 10.0f, false, true)),
          "Card wholly left of the bar: no cutout");
    check(hidden(zan::ComputeBarCutoutPieces(bar, zan::InsetRect{1280, 9, 100, 783}, 10.0f, false, true)),
          "Card wholly right of the bar: no cutout");
    check(hidden(zan::ComputeBarCutoutPieces(bar, zan::InsetRect{}, 10.0f, false, true)),
          "No card: no cutout");
    check(hidden(zan::ComputeBarCutoutPieces(zan::InsetRect{}, card, 10.0f, false, true)),
          "No bar: no cutout");
    check(hidden(zan::ComputeBarCutoutPieces(bar, card, 0.0f, false, true)),
          "Square card: no cutout");
  }

  // 12. Floating sidebar open over the card: the bar covers only the card's
  // far part. 1000 DIP window, 241 DIP sidebar: LTR bar [241, 1000), card
  // [8, 992). The covered corner tile goes; the other corner and the strip
  // over the uncovered part stay.
  {
    const auto f = zan::ComputeBarCutoutPieces(
        zan::InsetRect{241, 0, 759, 32}, zan::InsetRect{8, 8, 984, 144}, 10.0f, false, true);
    check(!f[0].visible, "LTR floating sidebar: the covered left corner has no tile");
    check(f[1].visible && f[1].bounds_in_host == (zan::InsetRect{739, 24, 20, 32}),
          "LTR floating sidebar: the right corner tile stays");
    check(f[2].visible && f[2].bounds_in_host == (zan::InsetRect{-1, 24, 740, 8}),
          "LTR floating sidebar: the top strip starts on the last cut before the bar's edge, 1 DIP outside it");
    // RTL: the sidebar is at the right, bar [0, 759), card still [8, 992).
    const auto g = zan::ComputeBarCutoutPieces(
        zan::InsetRect{0, 0, 759, 32}, zan::InsetRect{8, 8, 984, 144}, 10.0f, true, true);
    check(g[0].visible && !g[1].visible && g[2].visible,
          "RTL floating sidebar: the left corner and the strip stay, the covered right corner goes");
    check(zan::MirrorInsetRectInHost(zan::InsetRect{0, 0, 759, 176}, g[0].bounds_in_host, true) ==
              (zan::InsetRect{0, 24, 20, 32}),
          "RTL floating sidebar: the left tile is painted at the bar's left end");
    check(zan::MirrorInsetRectInHost(zan::InsetRect{0, 0, 759, 176}, g[2].bounds_in_host, true) ==
              (zan::InsetRect{20, 24, 740, 8}),
          "RTL floating sidebar: the strip ends on the first cut past the bar's edge, 1 DIP outside it");

    int combos = 0;
    for (double scale : {1.0, 1.25, 1.5, 1.75, 2.0}) {
      for (int win_w : {999, 1000}) {
        for (int rail : {160, 240, 241, 242, 243, 400, 975, 990}) {
          for (bool rtl : {false, true}) {
            // Visual rects: collapsed layout (card across the window), bar
            // beside the floating sidebar.
            const zan::InsetRect fbar{rtl ? 0 : rail, 0, win_w - rail, 32};
            const zan::InsetRect fcard{8, 8, win_w - 16, 144};
            const auto t = zan::ComputeBarCutoutPieces(fbar, fcard, 10.0f, rtl, true);
            const zan::InsetRect fhost{0, 0, fbar.w, 176};
            const int card_x_in_bar = fcard.x - fbar.x;
            const auto& open_tile = t[rtl ? 0 : 1];
            const auto& covered_tile = t[rtl ? 1 : 0];
            ++combos;
            check(open_tile.visible,
                  "Floating sidebar: the uncovered corner keeps its tile, down to a 9 DIP bar");
            check(!covered_tile.visible || rail < 8 + 12,
                  "Floating sidebar: a corner under the sidebar has no tile");
            for (const auto& piece : t) {
              if (!piece.visible) {
                continue;
              }
              const auto painted = zan::MirrorInsetRectInHost(fhost, piece.bounds_in_host, rtl);
              check(painted.x > -zan::kZanInsetPieceGrid &&
                        painted.right() < fbar.w + zan::kZanInsetPieceGrid &&
                        (rtl ? painted.x >= 0 : painted.right() <= fbar.w),
                    "Floating sidebar: a piece reaches less than one grid step past the bar, on the sidebar's side only");
              check((painted.x - card_x_in_bar) % zan::kZanInsetPieceGrid == 0 &&
                        IsWholePixels(painted.x - card_x_in_bar, scale),
                    "Floating sidebar: every piece starts on the card's grid");
              const auto in_paint = zan::MirrorContainerInTileForPaint(
                  painted.w, piece.container_in_tile, rtl);
              check(painted.x + in_paint.x == card_x_in_bar && in_paint.w == fcard.w,
                    "Floating sidebar: every piece paints the card at its real place");
            }
            if (t[2].visible && open_tile.visible) {
              const auto strip = zan::MirrorInsetRectInHost(fhost, t[2].bounds_in_host, rtl);
              const auto tile = zan::MirrorInsetRectInHost(fhost, open_tile.bounds_in_host, rtl);
              check(rtl ? tile.right() == strip.x : strip.right() == tile.x,
                    "Floating sidebar: the strip runs up to the corner tile");
              check(rtl ? strip.right() >= fbar.w : strip.x <= 0,
                    "Floating sidebar: the strip covers the bar right up to the sidebar's edge");
            }
          }
        }
      }
    }
    check(combos == 160, "5 scales x 32 floating combinations");
  }

  // 12b. The slide's length: bar height + the tiles' drop + the bar's distance
  // from the window's top rounded up to the grid. A restored window's bar is
  // at y 1 (WindowTopY), a maximized one's at 0.
  check(zan::BarSlideTravel(32, 0) == 56, "Bar at the window's top slides 56 DIP");
  check(zan::BarSlideTravel(32, 1) == 60, "Bar at y 1 slides 60 DIP");
  check(zan::BarSlideTravel(32, 4) == 60 && zan::BarSlideTravel(32, 5) == 64 &&
            zan::BarSlideTravel(32, -3) == 56,
        "The top offset is rounded up to the grid; a negative one counts as 0");
  for (int bar_y = 0; bar_y <= 12; ++bar_y) {
    const int travel = zan::BarSlideTravel(32, bar_y);
    check(bar_y + 32 + zan::kZanBarCutoutDrop - travel <= 0,
          "At the slide's end the tiles' bottom edge is at or above the window's top");
    check(bar_y + 32 + zan::kZanBarCutoutDrop - travel > -zan::kZanInsetPieceGrid,
          "and no further than it needs to be");
    for (double scale : {1.0, 1.25, 1.5, 1.75, 2.0}) {
      check(IsWholePixels(travel, scale), "The slide's end is a whole pixel count away");
    }
  }

  // 13. The bar and the card hang off different layer chains. M160 lets a
  // pinned sidebar overlap the content by 1 DIP at fractional scales, so the
  // bar starts 7 DIP, not 8, left of the card. Rounded on their own, bar
  // origin + piece offset land the card 1 px off the page (150% / 241 DIP:
  // 373 against 372). Pinned with BarPieceOriginPx they cannot.
  {
    auto px = [](int dip, double scale) {
      return static_cast<int>(std::lround(dip * scale));
    };
    int off_by_one = 0;
    for (double scale : {1.0, 1.25, 1.5, 1.75, 2.0}) {
      for (int rail : {0, 240, 241, 242, 243}) {
        for (int overlap : {0, 1}) {
          for (int win_w : {999, 1000, 1280}) {
            if (rail == 0 && overlap) {
              continue;
            }
            const int mcv_x = rail - overlap;
            const zan::InsetRect pbar{rail, 0, win_w - rail, 32};
            const zan::InsetRect pcard{mcv_x + 8, 8, win_w - mcv_x - 16, 144};
            const auto t = zan::ComputeBarCutoutPieces(pbar, pcard, 10.0f, false, true);
            // The card's own top-left tile is a layer at mcv_x in the same
            // parent as the page; the card's left edge is 8 DIP into it.
            const int card_left_px = px(mcv_x, scale) + px(8, scale);
            const int page_left_px = px(mcv_x + 8, scale);
            check(card_left_px == page_left_px || scale == 1.0 || scale == 2.0 ||
                      IsWholePixels(8, scale),
                  "The card's own tile shares the page's pixel column");
            const int bar_px = px(rail, scale);
            for (const auto& piece : t) {
              check(piece.visible, "Pinned sidebar: all three pieces show");
              const int from_card = piece.bounds_in_host.x - (pcard.x - pbar.x);
              const int origin_px = bar_px + zan::BarPieceOriginPx(
                  card_left_px, bar_px, from_card, static_cast<float>(scale));
              const auto e = zan::SnapCardToDevicePixels(
                  piece.container_in_tile, static_cast<float>(scale));
              const int drawn_left = origin_px + px(0, scale) +
                  static_cast<int>(std::lround(e.left * scale));
              check(drawn_left == page_left_px,
                    "Pinned piece clips the card out exactly at the page's left pixel column");
              const float sub = zan::SubpixelOffsetForPx(
                  piece.bounds_in_host.x, origin_px - bar_px, static_cast<float>(scale));
              check(std::fabs((piece.bounds_in_host.x + sub) * scale - (origin_px - bar_px)) < 1e-3 &&
                        std::fabs(sub) * scale <= 1.0 + 1e-3,
                    "The layer offset lands the piece on that pixel, within one pixel of its bounds");
              const int naive_left = bar_px + px(piece.bounds_in_host.x, scale) +
                  static_cast<int>(std::lround(e.left * scale));
              off_by_one += naive_left != page_left_px;
              if (scale == 1.5 && rail == 241 && overlap == 1 && &piece == &t[0]) {
                check(page_left_px == 372 && naive_left == 373,
                      "150% / 241 DIP: rounding each layer on its own gave 373 against the page's 372");
              }
              if (scale == 1.25 && rail == 242 && overlap == 1 && &piece == &t[0]) {
                check(naive_left - page_left_px == 1, "125% / 242 DIP was +1 px");
              }
              if (scale == 1.75 && rail == 243 && overlap == 1 && &piece == &t[0]) {
                check(naive_left - page_left_px == -1, "175% / 243 DIP was -1 px");
              }
            }
          }
        }
      }
    }
    check(off_by_one > 0, "The sweep contains the cases the unpinned layers got wrong");
  }

  std::printf("INSET_CORNER_MASKS_POLICY_PASS assertions=%d\n", g_assertions);
  return 0;
}
}  // namespace policy
"""

STUB_HEADERS = {
    "base/i18n/rtl.h": """
#pragma once
namespace base::i18n {
inline bool g_is_rtl = false;
inline bool IsRTL() { return g_is_rtl; }
}
""",
    "base/memory/raw_ptr.h": "#pragma once\n" + stubs.RAW_PTR,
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
namespace SkColors {
inline constexpr SkColor4f kTransparent{0x00000000};
inline constexpr SkColor4f kBlack{0xFF000000};
}
""",
    "third_party/skia/include/core/SkBlendMode.h": """
#pragma once
enum class SkBlendMode { kSrcOver, kDstIn };
""",
    "third_party/skia/include/core/SkTileMode.h": """
#pragma once
enum class SkTileMode { kClamp };
""",
    "cc/paint/paint_shader.h": """
#pragma once
#include "third_party/skia/include/core/SkColor.h"
#include "third_party/skia/include/core/SkPoint.h"
#include "third_party/skia/include/core/SkTileMode.h"
namespace cc {
// A two-stop linear gradient, as the pieces make it.
struct PaintShader {
  bool set = false;
  SkPoint from{}, to{};
  SkColor4f from_color{}, to_color{};
  static PaintShader MakeLinearGradient(const SkPoint* points,
                                        const SkColor4f* colors,
                                        const SkScalar* /*pos*/,
                                        int /*count*/,
                                        SkTileMode /*mode*/) {
    return {true, points[0], points[1], colors[0], colors[1]};
  }
};
}
""",
    "base/functional/callback.h": "#pragma once\n#include <functional>\n#include <utility>\nnamespace base {\n"
    + stubs.BASE_REPEATING_CLOSURE + "}  // namespace base\n",
    "base/functional/bind.h": """
#pragma once
#include "base/functional/callback.h"
namespace base {
template <typename T>
struct UnretainedWrapper { T* ptr; };
template <typename T>
UnretainedWrapper<T> Unretained(T* ptr) { return {ptr}; }
template <typename C>
RepeatingClosure BindRepeating(void (C::*method)(), UnretainedWrapper<C> receiver) {
  return RepeatingClosure([method, ptr = receiver.ptr] { (ptr->*method)(); });
}
}
""",
    "ui/views/view_class_properties.h": """
#pragma once
namespace views {
inline constexpr int kViewIgnoredByLayoutKey = 1;
}
""",
    "third_party/skia/include/core/SkClipOp.h": """
#pragma once
enum class SkClipOp { kDifference, kIntersect };
""",
    # The macOS branch (continuous corners from ui/gfx) is compiled out here.
    "build/build_config.h": """
#pragma once
#define BUILDFLAG(flag) (BUILDFLAG_##flag)
#define BUILDFLAG_IS_MAC 0
#define BUILDFLAG_IS_WIN 0
""",
    "third_party/skia/include/core/SkPath.h": "#pragma once\n",
    "ui/gfx/geometry/mask_filter_info.h": "#pragma once\n",
    "ui/gfx/geometry/rrect_f.h": "#pragma once\n",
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
#include "cc/paint/paint_shader.h"
#include "third_party/skia/include/core/SkBlendMode.h"
#include "third_party/skia/include/core/SkColor.h"
namespace cc {
class PaintFlags {
 public:
  enum Style { kFill_Style, kStroke_Style };
  void setAntiAlias(bool aa) { aa_ = aa; }
  void setStyle(Style s) { style_ = s; }
  void setColor(SkColor c) { color_ = c; }
  void setLooper(DrawLooper l) { looper_ = l; }
  void setBlendMode(SkBlendMode m) { blend_ = m; }
  void setShader(PaintShader s) { shader_ = s; }
  bool aa_ = false;
  Style style_ = kStroke_Style;
  SkColor color_ = 0;
  DrawLooper looper_{};
  SkBlendMode blend_ = SkBlendMode::kSrcOver;
  PaintShader shader_{};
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
  enum Kind { kClipRRect, kDrawColor, kDrawRRect, kClipRect, kDrawRect };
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
  void clipRect(const SkRect& rect, SkClipOp op, bool do_anti_alias) {
    RecordedOp rec{RecordedOp::kClipRect};
    rec.rrect.rect = rect;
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
  void drawRect(const SkRect& rect, const PaintFlags& flags) {
    RecordedOp rec{RecordedOp::kDrawRect};
    rec.rrect.rect = rect;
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
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/gfx/geometry/vector2d_f.h"
namespace ui {
enum LayerType { LAYER_TEXTURED, LAYER_SOLID_COLOR };
inline float g_device_scale_factor = 1.0f;
class Layer {
 public:
  LayerType type_ = LAYER_TEXTURED;
  bool fills_opaquely_ = true;
  void SetFillsBoundsOpaquely(bool v) { fills_opaquely_ = v; }
  float opacity_ = 1.0f;
  void SetOpacity(float o) { opacity_ = o; }
  gfx::Rect clip_;
  void SetClipRect(gfx::Rect r) { clip_ = r; }
  gfx::RoundedCornersF rounded_corners_{};
  int rounded_corner_calls_ = 0;
  bool fast_rounded_corner_ = false;
  void SetRoundedCornerRadius(const gfx::RoundedCornersF& r) {
    rounded_corners_ = r;
    ++rounded_corner_calls_;
  }
  void SetIsFastRoundedCorner(bool fast) { fast_rounded_corner_ = fast; }
  const Layer* parent() const { return parent_; }
  const gfx::Rect& bounds() const { return bounds_; }
  float device_scale_factor() const { return g_device_scale_factor; }
  void SetSubpixelPositionOffset(const gfx::Vector2dF& o) {
    subpixel_ = o;
    explicit_subpixel_ = true;
  }
  Layer* parent_ = nullptr;
  gfx::Rect bounds_{};
  gfx::Vector2dF subpixel_{};
  bool explicit_subpixel_ = false;
};
}
""",
    "ui/gfx/geometry/rounded_corners_f.h": """
#pragma once
namespace gfx {
class RoundedCornersF {
 public:
  constexpr RoundedCornersF() = default;
  constexpr explicit RoundedCornersF(float all)
      : ul_(all), ur_(all), lr_(all), ll_(all) {}
  constexpr RoundedCornersF(float ul, float ur, float lr, float ll)
      : ul_(ul), ur_(ur), lr_(lr), ll_(ll) {}
  constexpr float upper_left() const { return ul_; }
  constexpr float upper_right() const { return ur_; }
  constexpr float lower_right() const { return lr_; }
  constexpr float lower_left() const { return ll_; }
  constexpr bool continuous() const { return continuous_; }
  constexpr void set_continuous(bool c) { continuous_ = c; }
  constexpr bool operator==(const RoundedCornersF&) const = default;
 private:
  float ul_ = 0.0f, ur_ = 0.0f, lr_ = 0.0f, ll_ = 0.0f;
  bool continuous_ = false;
};
}
""",
    "ui/gfx/geometry/vector2d_f.h": """
#pragma once
namespace gfx {
class Vector2dF {
 public:
  constexpr Vector2dF() = default;
  constexpr Vector2dF(float x, float y) : x_(x), y_(y) {}
  constexpr float x() const { return x_; }
  constexpr float y() const { return y_; }
 private:
  float x_ = 0, y_ = 0;
};
}
""",
    "ui/gfx/geometry/point.h": """
#pragma once
namespace gfx {
class Point {
 public:
  constexpr Point() = default;
  constexpr Point(int x, int y) : x_(x), y_(y) {}
  constexpr int x() const { return x_; }
  constexpr int y() const { return y_; }
  constexpr bool operator==(const Point&) const = default;
 private:
  int x_ = 0, y_ = 0;
};
}
""",
    "ui/gfx/geometry/size.h": """
#pragma once
namespace gfx {
class Size {
 public:
  constexpr Size() = default;
  constexpr Size(int w, int h) : w_(w), h_(h) {}
  constexpr int width() const { return w_; }
  constexpr int height() const { return h_; }
  constexpr bool IsEmpty() const { return w_ <= 0 || h_ <= 0; }
  constexpr bool operator==(const Size&) const = default;
 private:
  int w_ = 0, h_ = 0;
};
}
""",
    "ui/views/background.h": """
#pragma once
namespace gfx { class Canvas; }
namespace views {
class View;
class Background {
 public:
  virtual ~Background() = default;
  virtual void Paint(gfx::Canvas* canvas, View* view) const = 0;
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
  constexpr int bottom() const { return y_ + h_; }
  constexpr int height() const { return h_; }
  bool Intersects(const Rect& other) const {
    return w_ > 0 && h_ > 0 && other.w_ > 0 && other.h_ > 0 &&
           x_ < other.x_ + other.w_ && x_ + w_ > other.x_ &&
           y_ < other.bottom() && bottom() > other.y_;
  }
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
    "base/scoped_observation.h": "#pragma once\nnamespace base {\n" + stubs.BASE_SCOPED_OBSERVATION + "}  // namespace base\n",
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
  virtual void OnViewBoundsChanged(View*) {}
  virtual void OnViewLayerBoundsSet(View*) {}
  virtual void OnViewVisibilityChanged(View*, View*, bool) {}
  virtual void OnViewRemovedFromWidget(View*) {}
  virtual void OnViewIsDeleting(View*) {}
};
}
""",
    "ui/views/view.h": """
#pragma once
#include <algorithm>
#include <memory>
#include <vector>
#include "base/i18n/rtl.h"
#include "ui/base/metadata/metadata_types.h"
#include "ui/compositor/layer.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/view_observer.h"
namespace views {
class Widget;
class View {
 public:
  virtual ~View() {
    const auto observers = observers_;
    for (ViewObserver* o : observers) o->OnViewIsDeleting(this);
    RemoveAllChildViews();
  }
  void RemoveAllChildViews() {
    auto gone = std::move(children_);
    children_.clear();
  }
  template <typename T>
  T* AddChildView(std::unique_ptr<T> v) {
    T* raw = v.get();
    raw->parent_ = this;
    children_.push_back(std::move(v));
    return raw;
  }
  // Like the real View: a view added under a widget is told so.
  template <typename T>
  T* AddChildViewAt(std::unique_ptr<T> v, size_t index) {
    T* raw = v.get();
    raw->parent_ = this;
    children_.insert(children_.begin() + index, std::move(v));
    if (GetWidget()) raw->AddedToWidget();
    return raw;
  }
  virtual void AddedToWidget() {}
  virtual void RemovedFromWidget() {}
  void NotifyRemovedFromWidget() {
    const auto observers = observers_;
    for (ViewObserver* o : observers) o->OnViewRemovedFromWidget(this);
  }
  template <typename K, typename V>
  void SetProperty(K /*key*/, V value) { ignored_by_layout_ = value; }
  bool ignored_by_layout_ = false;
  View* parent() { return parent_; }
  const View* parent() const { return parent_; }
  void SetID(int id) { id_ = id; }
  View* GetViewByID(int id) {
    if (id_ == id) return this;
    for (auto& c : children_) {
      if (!c) continue;
      if (View* found = c->GetViewByID(id)) return found;
    }
    return nullptr;
  }
  Widget* GetWidget() const {
    const View* v = this;
    while (v->parent_) v = v->parent_;
    return v->widget_;
  }
  // Views keeps child bounds logical and mirrors them inside the parent's
  // width when it places them.
  gfx::Rect GetMirroredRect(const gfx::Rect& r) const {
    if (!base::i18n::IsRTL()) return r;
    return gfx::Rect(width() - r.x() - r.width(), r.y(), r.width(), r.height());
  }
  gfx::Rect GetMirroredBounds() const {
    return parent_ ? parent_->GetMirroredRect(bounds_) : bounds_;
  }
  static gfx::Rect ConvertRectToTarget(const View* source,
                                       const View* target,
                                       const gfx::Rect& rect) {
    int dx = 0, dy = 0;
    for (const View* v = source; v && v->parent_; v = v->parent_) {
      dx += v->GetMirroredBounds().x();
      dy += v->y();
    }
    for (const View* v = target; v && v->parent_; v = v->parent_) {
      dx -= v->GetMirroredBounds().x();
      dy -= v->y();
    }
    return gfx::Rect(rect.x() + dx, rect.y() + dy, rect.width(), rect.height());
  }
  std::vector<View*> children() const {
    std::vector<View*> out;
    for (const auto& c : children_) {
      if (c) out.push_back(c.get());
    }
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
  // A layer's bounds are its view's painted offset from the nearest ancestor
  // that has a layer, which is its parent layer.
  ui::Layer* layer() {
    if (!layer_) return nullptr;
    int dx = GetMirroredBounds().x(), dy = bounds_.y();
    View* p = parent_;
    for (; p && !p->layer_; p = p->parent_) {
      dx += p->GetMirroredBounds().x();
      dy += p->bounds_.y();
    }
    layer_->parent_ = p ? p->layer_.get() : nullptr;
    layer_->bounds_ = gfx::Rect(dx, dy, bounds_.width(), bounds_.height());
    return layer_.get();
  }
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
  virtual void OnBoundsChanged(const gfx::Rect& /*previous_bounds*/) {}
  void SetBoundsRect(const gfx::Rect& r) {
    if (bounds_ == r) return;
    const gfx::Rect prev = bounds_;
    bounds_ = r;
    OnBoundsChanged(prev);
    const auto observers = observers_;
    for (ViewObserver* o : observers) o->OnViewBoundsChanged(this);
    NotifyLayerBoundsSet();
  }
  // Like the real View: a view that moves resets the layer bounds of every
  // layered view below it, and each tells its observers.
  void NotifyLayerBoundsSet() {
    if (layer_) {
      const auto observers = observers_;
      for (ViewObserver* o : observers) o->OnViewLayerBoundsSet(this);
      return;
    }
    for (auto& c : children_) {
      if (c) c->NotifyLayerBoundsSet();
    }
  }
  const gfx::Rect& bounds() const { return bounds_; }
  int x() const { return bounds_.x(); }
  int y() const { return bounds_.y(); }
  int width() const { return bounds_.width(); }
  int height() const { return bounds_.height(); }
  gfx::Rect GetLocalBounds() const { return gfx::Rect(0, 0, bounds_.width(), bounds_.height()); }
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
  View* parent_ = nullptr;
  Widget* widget_ = nullptr;
  int id_ = 0;
};
}
""",
    "ui/views/view_utils.h": """
#pragma once
#include "ui/views/view.h"
namespace views {
template <typename V>
const V* AsViewClass(const View* view) {
  return dynamic_cast<const V*>(view);
}
template <typename V>
V* AsViewClass(View* view) {
  return dynamic_cast<V*>(view);
}
}
""",
    "ui/views/widget/widget.h": """
#pragma once
#include "ui/views/view.h"
namespace views {
class Widget {
 public:
  View* GetRootView() { return root_view_; }
  View* root_view_ = nullptr;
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
#include <utility>

#include "base/i18n/rtl.h"
#include "chrome/browser/ui/zan/zan_inset_corner_masks.h"
#include "chrome/browser/ui/zan/zan_frame_theme_view.h"
#include "ui/gfx/geometry/rounded_corners_f.h"

namespace zan {
inline int g_paint_frame_theme_calls = 0;
gfx::Point painted_origin;
gfx::Size painted_window;
gfx::Rect painted_rect;
void GetViewWindowCoordinates(const views::View* view,
                              gfx::Point* out_origin,
                              gfx::Size* out_size) {
  if (!view) {
    *out_origin = gfx::Point();
    *out_size = gfx::Size();
    return;
  }
  *out_origin = gfx::Point(view->x(), view->y());
  *out_size = gfx::Size(1280, 800);
}
void PaintZanFrameTheme(gfx::Canvas* canvas,
                        const FrameThemeSpec& spec,
                        const gfx::Point& origin,
                        const gfx::Size& window,
                        const gfx::Rect& rect) {
  painted_origin = origin;
  painted_window = window;
  painted_rect = rect;
  ++g_paint_frame_theme_calls;
  if (canvas) {
    canvas->DrawColor(static_cast<SkColor>(spec.solid_argb));
  }
}
""" + extract_slice(
    (ZAN_DIR / "zan_frame_theme_view.cc").read_text(encoding="utf-8"),
    "ZanFrameBackdropView::ZanFrameBackdropView()", "BEGIN_METADATA(ZanFrameBackdropView)",
) + r"""
}  // namespace zan
#include "ui/gfx/canvas.h"
#include "ui/views/layout/proposed_layout.h"
#include "ui/views/view.h"
#include "ui/views/widget/widget.h"

namespace {
int g_checks = 0;
void check(bool cond, const char* msg) {
  ++g_checks;
  if (!cond) {
    std::cerr << "RUNTIME FAIL: " << msg << "\n";
    std::exit(1);
  }
}

// A window as Windows lays it out with the top toolbar hidden: a 240 DIP
// sidebar, then MultiContentsView with the web card inset 8 DIP, and in the
// frame view the 32 DIP compact header bar over the card's top.
struct CompactWindow {
  views::Widget widget;
  std::unique_ptr<views::View> root = std::make_unique<views::View>();
  views::View* frame = nullptr;
  views::View* bar = nullptr;
  views::View* mcv = nullptr;
  views::View pane;
  views::View* web = nullptr;
  zan::ZanInsetCornerMasks masks;

  CompactWindow() {
    root->widget_ = &widget;
    root->SetPaintToLayer();
    widget.root_view_ = root.get();
    views::View* browser_view = root->AddChildView(std::make_unique<views::View>());
    mcv = browser_view->AddChildView(std::make_unique<views::View>());
    masks.AttachToHost(mcv, /*masks_corners=*/true);
    frame = root->AddChildView(std::make_unique<views::View>());
    bar = frame->AddChildView(std::make_unique<views::View>());
    bar->SetPaintToLayer();
    bar->SetVisible(false);
    web = pane.AddChildView(std::make_unique<views::View>());
    web->meta_.type_name_ = "ContentsWebView";
  }

  // `card_inset` is the trailing gutter; the leading one is always 8.
  void LayOutCard(int window_w, bool masks_on, int trailing_gutter = 8,
                  int mcv_x = 240) {
    root->SetBoundsRect(gfx::Rect(0, 0, window_w, 800));
    root->children_[0]->SetBoundsRect(gfx::Rect(0, 0, window_w, 800));
    mcv->SetBoundsRect(gfx::Rect(mcv_x, 0, window_w - mcv_x, 800));
    views::ProposedLayout layout;
    const gfx::Rect pane_rect(8, 8, window_w - mcv_x - 8 - trailing_gutter, 784);
    layout.child_layouts.emplace_back(&pane, true, pane_rect);
    masks.PopulateChildLayouts(gfx::Rect(0, 0, window_w - mcv_x, 800), masks_on,
                               10.0f, true, pane_rect, &layout.child_layouts);
    masks.SyncFromAppliedLayout(layout, &pane, masks_on, 10.0f, 0xFFF1EFEC);
    for (const auto& cl : layout.child_layouts) {
      cl.child_view->SetVisible(cl.visible);
      cl.child_view->SetBoundsRect(cl.bounds);
    }
  }

  void LayOutFrame(int window_w, int bar_x = 240) {
    frame->SetBoundsRect(gfx::Rect(0, 0, window_w, 800));
    bar->SetBoundsRect(gfx::Rect(bar_x, 1, window_w - bar_x, 32));
  }

  // Device pixel column of a bar piece's layer: every layer up the chain is
  // rounded on its own, the piece by the offset the cutout pinned it with.
  int PiecePx(views::View* piece) {
    const float s = ui::g_device_scale_factor;
    const ui::Layer* layer = piece->layer();
    const ui::Layer* bar_layer = bar->layer();
    return static_cast<int>(std::lround(bar_layer->bounds().x() * s)) +
           static_cast<int>(std::lround(
               (layer->bounds().x() + layer->subpixel_.x()) * s));
  }
};

void TestBarCardCutout() {
  constexpr SkColor kSpaceBg = 0xFFF1EFEC;
  base::i18n::g_is_rtl = false;
  auto window = std::make_unique<CompactWindow>();
  CompactWindow& w = *window;
  w.LayOutCard(1280, /*masks_on=*/true);
  w.LayOutFrame(1280);
  check(w.mcv->GetViewByID(zan::kZanInsetTopLeftTileViewId) == w.mcv->children_[0].get() &&
            w.mcv->GetViewByID(zan::kZanInsetTopRightTileViewId) == w.mcv->children_[1].get(),
        "The card's top corner tiles carry their view IDs");

  auto cutout = std::make_unique<zan::ZanBarCardCutout>();
  cutout->AttachToBar(w.bar);
  check(w.bar->children_.size() == 3, "AttachToBar adds 2 tiles and the top strip to the bar");
  views::View* left = w.bar->children_[0].get();
  views::View* right = w.bar->children_[1].get();
  views::View* strip = w.bar->children_[2].get();
  for (views::View* tile : {left, right, strip}) {
    check(tile->layer() && tile->layer()->type_ == ui::LAYER_TEXTURED &&
              !tile->layer()->fills_opaquely_,
          "Cutout tile is a translucent textured layer: it rides the bar's transform");
    check(!tile->GetCanProcessEventsWithinSubtree(), "Cutout tile is click-through");
    check(tile->GetViewAccessibility().invisible_, "Cutout tile is hidden from a11y");
    check(!tile->GetVisible(), "Cutout tile starts hidden");
  }

  // 1. Reveal: Sync, then the bar shows.
  cutout->Sync(kSpaceBg);
  w.bar->SetVisible(true);
  check(left->GetVisible() && right->GetVisible() && strip->GetVisible(),
        "Pieces show with the card masks on");
  check(left->bounds_ == gfx::Rect(0, 24, 20, 32),
        "Left tile: gutter + corner, from the bar's last 8 DIP to 24 DIP below it");
  check(right->bounds_ == gfx::Rect(1020, 24, 20, 32),
        "Right tile at the bar's right end");
  check(strip->bounds_ == gfx::Rect(20, 24, 1000, 8),
        "Top strip stays inside the bar's last 8 DIP");
  {
    gfx::Canvas canvas;
    strip->OnPaint(&canvas);
    const auto& ops = canvas.ops();
    check(ops.size() == 2 && ops[0].kind == cc::RecordedOp::kClipRRect &&
              ops[1].kind == cc::RecordedOp::kDrawRRect,
          "Top strip: clip + shadow, no fill over the bar");
    check(ops[0].rrect.rect.y == 8.0f && ops[0].rrect.rect.x == -12.0f &&
              ops[0].rrect.rect.w == 1024.0f,
          "Top strip's shadow is cast by the card under the bar's bottom edge");
  }
  check(w.bar->bounds_ == gfx::Rect(240, 1, 1040, 32),
        "The bar keeps its own bounds: what it hit-tests is unchanged");
  for (views::View* tile : {left, right}) {
    gfx::Canvas canvas;
    tile->OnPaint(&canvas);
    const auto& ops = canvas.ops();
    check(ops.size() == 3 && canvas.balanced(), "Tile: clip + frame fill + shadow");
    check(ops[0].kind == cc::RecordedOp::kClipRRect &&
              ops[0].clip_op == SkClipOp::kDifference && ops[0].clip_aa,
          "Same anti-aliased rounded-rect difference clip as the card's own tiles");
    check(ops[0].rrect.rx == 10.0f && ops[0].rrect.rect.w == 1024.0f &&
              ops[0].rrect.rect.h == 759.0f && ops[0].rrect.rect.y == 8.0f,
          "The card is drawn from the bar's bottom edge down at the 10 DIP radius");
    check(ops[0].rrect.rect.x == static_cast<float>(8 - tile->bounds_.x()),
          "The card is drawn at its real x: 8 DIP right of the bar's left edge");
    check(ops[1].kind == cc::RecordedOp::kDrawColor && ops[1].color == kSpaceBg,
          "Outside the card the tile is the bar's colour");
    check(ops[2].kind == cc::RecordedOp::kDrawRRect &&
              ops[2].flags.looper_.layers.size() == 1 &&
              ops[2].flags.looper_.layers[0].offset.fY == 1.0f &&
              ops[2].flags.looper_.layers[0].blur_sigma == 3.0f &&
              ops[2].flags.looper_.layers[0].color.argb == 0x3D000000,
          "Same 0 1px 6px card shadow as the card's own tiles");
  }

  auto acrylic = zan::MakeFrameThemeSpec(
      245, 212, 184, false, false, 0.35, {0xffc590, 0xf5d4b8}, true, 0.45);
  cutout->Sync(kSpaceBg, acrylic);
  for (auto* piece : {left, right, strip}) {
    gfx::Canvas canvas;
    piece->OnPaint(&canvas);
    check(canvas.ops().size() == 2 &&
              canvas.ops().back().kind == cc::RecordedOp::kDrawRRect,
          "Translucent Acrylic cutout casts only the shadow without a solid frame fill");
  }
  auto* original = w.mcv->children_[0].get();
  check(original->layer()->clip_.y() >= original->height(),
        "Translucent bar clips the original card's top shadow");
  w.bar->SetVisible(false);
  check(original->layer()->clip_ == gfx::Rect(), "Hide restores the original card shadow");
  w.bar->SetVisible(true);
  acrylic.translucent = false;
  acrylic.translucent_surface_fallback = true;
  cutout->Sync(kSpaceBg, acrylic);
  check(original->layer()->clip_.y() >= original->height(),
        "Opaque bar also clips the original card shadow unconditionally");
  for (auto* piece : {left, right}) {
    gfx::Canvas canvas;
    piece->OnPaint(&canvas);
    check(canvas.ops().size() == 3 && canvas.ops()[1].kind == cc::RecordedOp::kDrawColor,
          "Opaque cutout keeps the opaque theme fill");
  }
  // Hiding the card resets top_shadow_clip even under an opaque bar.
  w.web->SetVisible(false);
  check(original->layer()->clip_ == gfx::Rect(),
        "Hidden card resets top_shadow_clip to 0 under opaque bar");
  w.web->SetVisible(true);
  check(original->layer()->clip_.y() >= original->height(),
        "Visible card re-applies top_shadow_clip under opaque bar");
  // Removing bar or card tile from Widget resets top_shadow_clip immediately.
  w.bar->NotifyRemovedFromWidget();
  check(original->layer()->clip_ == gfx::Rect(),
        "Removing bar from widget resets top_shadow_clip to 0");
  cutout->Sync(kSpaceBg, acrylic);
  check(original->layer()->clip_.y() >= original->height(),
        "Re-syncing bar restores top_shadow_clip");
  original->NotifyRemovedFromWidget();
  check(original->layer()->clip_ == gfx::Rect(),
        "Removing card tile from widget resets top_shadow_clip to 0");
  cutout->Sync(kSpaceBg, acrylic);

  // 1b. Single-stop solid (no grain & fading initial grain) Space <-> light
  // Paper swipe on forced-opaque bar cutout: both left & right tiles must keep
  // dispatching PaintZanFrameTheme across 0.002..0.999 (never falling back to
  // flat DrawColor) and SchedulePaintIfTextured must repaint on geometry shift.
  for (double init_grain : {0.0, 0.4}) {
    for (double pa : {0.001, 0.002, 0.500, 0.994, 0.996, 0.998, 0.999,
                      0.998, 0.996, 0.994, 0.500, 0.002, 0.001}) {
      const bool is_paper = pa >= 0.999;
      const double eff_pa = (pa <= 0.001 || pa >= 0.999) ? 0.0 : pa;
      const double raw_grain = is_paper ? 0.0 : init_grain * (1.0 - pa);
      const double quant_grain = std::round(raw_grain * 1000.0) / 1000.0;
      zan::FrameThemeSpec theme = zan::MakeFrameThemeSpec(
          0xEB, 0xEB, 0xEB, is_paper, false, quant_grain, {0xEBEBEB},
          /*translucent=*/true, 0.45 * (1.0 - pa), eff_pa);
      // Mirror ZanCompactTopbarView::UpdateAppearance forcing opaque for cutout.
      theme.translucent = false;
      cutout->Sync(0xFFEBEBEBu, theme);
      const int before_calls = zan::g_paint_frame_theme_calls;
      for (views::View* piece : {left, right}) {
        gfx::Canvas c;
        check(piece->GetVisible(), "Cutout tile visible during Space<->Paper swipe");
        piece->OnPaint(&c);
        check(c.ops().size() == 3, "Cutout tile paints clip + fill + shadow");
      }
      const bool expect_themed = is_paper || eff_pa > 0.0001 || quant_grain > 0.0001;
      check((zan::g_paint_frame_theme_calls - before_calls) == (expect_themed ? 2 : 0),
            "Both left & right cutout tiles dispatch PaintZanFrameTheme whenever "
            "Paper overlay or grain is active (zero flat DrawColor jump)");
      if (eff_pa == 0.998 && init_grain == 0.0) {
        // Verify SchedulePaintIfTextured repaints when window geometry changes.
        const int before_paint = right->paint_count_;
        w.LayOutCard(1440, true);
        w.LayOutFrame(1440, 240);
        check(right->paint_count_ > before_paint,
              "SchedulePaintIfTextured repaints solid+paperOverlay cutout on geometry move");
        w.LayOutCard(1280, true);
        w.LayOutFrame(1280, 240);
      }
    }
  }
  cutout->Sync(kSpaceBg);

  // 2. Unchanged Sync does not repaint; a Space colour change does, with the
  // denser shadow on a dark frame.
  const int paints = left->paint_count_;
  cutout->Sync(kSpaceBg);
  check(left->paint_count_ == paints, "Unchanged Sync skips the repaint");
  cutout->Sync(0xFF1A1D24);
  check(left->paint_count_ == paints + 1, "Colour change repaints");
  {
    gfx::Canvas canvas;
    left->OnPaint(&canvas);
    check(canvas.ops()[1].color == 0xFF1A1D24 &&
              canvas.ops()[2].flags.looper_.layers[0].color.argb == 0x66000000,
          "Dark frame: dark fill and the 0.40 shadow");
  }

  // 3. Window grows while the bar is revealed (Maximize clicked in the bar).
  // The frame lays out first, against the card's old place; the card's own
  // layout follows and moves the tiles with no further Sync.
  w.LayOutFrame(1400);
  cutout->Sync(kSpaceBg);
  check(right->bounds_ == gfx::Rect(1020, 24, 20, 32),
        "Before the card lays out the right tile is still at the old card edge");
  w.LayOutCard(1400, true);
  check(right->bounds_ == gfx::Rect(1140, 24, 20, 32),
        "The card's layout moves the right tile to the new card edge");
  check(left->bounds_ == gfx::Rect(0, 24, 20, 32), "Left tile stays");
  {
    gfx::Canvas canvas;
    right->OnPaint(&canvas);
    check(canvas.ops()[0].rrect.rect.w == 1144.0f, "Right tile draws the wider card");
  }

  // 4. Card masks go off under a revealed bar (split view, image theme): the
  // tiles hide by themselves, and come back with the masks.
  w.LayOutCard(1400, /*masks_on=*/false);
  check(!left->GetVisible() && !right->GetVisible() && !strip->GetVisible(),
        "Card masks off hides the cutout");
  {
    gfx::Canvas canvas;
    left->OnPaint(&canvas);
    check(canvas.ops().empty(), "Hidden cutout tile paints nothing");
  }
  w.LayOutCard(1400, true);
  check(left->GetVisible() && right->GetVisible() && strip->GetVisible(),
        "Card masks back on shows the cutout");

  // 5. While the bar is hidden, card layouts are ignored; the next reveal syncs.
  w.bar->SetVisible(false);
  w.LayOutFrame(1280);
  w.LayOutCard(1280, true);
  check(right->bounds_ == gfx::Rect(1140, 24, 20, 32), "Hidden bar: no work on card layout");
  cutout->Sync(kSpaceBg);
  w.bar->SetVisible(true);
  check(right->bounds_ == gfx::Rect(1020, 24, 20, 32), "Reveal places the tiles afresh");

  // 6. RTL with a 12 DIP gutter on the card's trailing side. Views mirrors
  // the sidebar to the right, the bar to [0, 1040) and the pieces inside it;
  // the card is painted at bar x 12..1032.
  w.LayOutCard(1280, true, /*trailing_gutter=*/12);
  check(right->bounds_ == gfx::Rect(1016, 24, 20, 32), "LTR: trailing tile covers 8 of the 12 DIP");
  base::i18n::g_is_rtl = true;
  w.LayOutCard(1280, true, /*trailing_gutter=*/12);
  cutout->Sync(kSpaceBg);
  check(left->bounds_ == gfx::Rect(1016, 24, 20, 32) &&
            right->bounds_ == gfx::Rect(0, 24, 20, 32),
        "RTL: the piece painted at the left is stored mirrored, at logical x 1016");
  {
    gfx::Canvas canvas;
    left->OnPaint(&canvas);
    // Logical x 1016..1036 is painted at bar x 4..24.
    check(canvas.ops()[0].rrect.rect.x == 12.0f - 4.0f &&
              canvas.ops()[0].rrect.rect.w == 1020.0f,
          "RTL: the left-painted tile draws the card's left corner");
    gfx::Canvas far_side;
    right->OnPaint(&far_side);
    // Logical x 0..20 is painted at bar x 1020..1040.
    check(far_side.ops()[0].rrect.rect.x == 12.0f - 1020.0f,
          "RTL: the right-painted tile draws the card's right corner");
  }
  base::i18n::g_is_rtl = false;
  w.LayOutCard(1280, true);
  cutout->Sync(kSpaceBg);

  // 6b. Empty window with empty backdrop vs Route D (both hidden):
  // - Without empty canvas (or Route D hiding both): hiding web hides cutout.
  w.web->SetVisible(false);
  check(!left->GetVisible() && !right->GetVisible() && !strip->GetVisible(),
        "Both web and empty canvas hidden hides the cutout with no layout and no Sync");
  // The empty page is a card too (Arc's empty window): revealing the empty backdrop draws it under the bar.
  auto* empty_canvas = w.mcv->AddChildView(std::make_unique<zan::ZanFrameBackdropView>());
  views::View ntp_host;
  ntp_host.SetVisible(false);
  w.masks.SetEmptyViews(empty_canvas, &ntp_host);
  empty_canvas->SetVisible(true);
  check(left->GetVisible() && right->GetVisible() && strip->GetVisible(),
        "Empty canvas keeps both bar corners and its top shadow");
  ntp_host.SetVisible(true);
  empty_canvas->SetVisible(false);
  check(left->GetVisible() && right->GetVisible() && strip->GetVisible(),
        "Translucent NTP alone keeps both cutouts and the top shadow");
  ntp_host.SetVisible(false);
  check(!left->GetVisible() && !right->GetVisible() && !strip->GetVisible(),
        "Route D hiding the NTP hides the cutout without layout");
  w.web->SetVisible(true);
  check(left->GetVisible() && right->GetVisible() && strip->GetVisible(),
        "A real page brings the cutout back");
  // The backdrop appears before the web view hides in SyncZanInsetFrameVisuals: the card never dips out.
  empty_canvas->SetVisible(true);
  check(left->GetVisible() && right->GetVisible() && strip->GetVisible(),
        "Showing the backdrop keeps the cutout before the next layout");
  w.web->SetVisible(false);
  check(left->GetVisible() && right->GetVisible() && strip->GetVisible(),
        "The web view hiding under the backdrop keeps the cutout");
  w.bar->SetVisible(false);
  cutout->Sync(kSpaceBg);
  w.bar->SetVisible(true);
  check(left->GetVisible() && right->GetVisible() && strip->GetVisible(),
        "Revealing the bar while empty shows the cutout");
  // - Route D hides empty canvas while bar hidden -> revealing bar shows no cutout.
  empty_canvas->SetVisible(false);
  w.bar->SetVisible(false);
  cutout->Sync(kSpaceBg);
  w.bar->SetVisible(true);
  check(!left->GetVisible(), "Revealing the bar when both web and empty canvas are hidden shows no cutout");
  w.web->SetVisible(true);
  check(left->GetVisible(), "The page arriving under a revealed bar shows it");
  w.masks.SetEmptyViews(nullptr, nullptr);

  // 6c. A card whose right edge falls between pixels (999 DIP at 150%): every
  // piece clips out the card rounded outward to whole pixels, as the card's
  // own pieces do, so the last part-page column is never shaded.
  w.LayOutFrame(1255);
  w.LayOutCard(1255, true);
  cutout->Sync(kSpaceBg);
  for (views::View* piece : {left, right, strip}) {
    gfx::Canvas canvas(1.5f);
    piece->OnPaint(&canvas);
    const SkRect& rc = canvas.ops()[0].rrect.rect;
    check(rc.w * 1.5f == 1499.0f, "999 DIP card is clipped out 1499 px wide, not 1498.5");
    check(rc.x * 1.5f == static_cast<float>((8 - piece->bounds_.x()) * 3 / 2) &&
              rc.y * 1.5f == 12.0f,
          "The clipped card starts on a whole pixel");
    views::View* own = w.mcv->children_[piece == right ? 1 : 0].get();
    gfx::Canvas own_canvas(1.5f);
    own->OnPaint(&own_canvas);
    check(piece == strip ||
              own_canvas.ops()[0].rrect.rect.x == rc.x,
          "Same card columns as the card's own top corner tile");
    check(own_canvas.ops()[0].rrect.rect.w == rc.w, "Same card width as the card's own tile");
  }
  w.LayOutFrame(1280);
  w.LayOutCard(1280, true);
  cutout->Sync(kSpaceBg);

  // 6d. Pinned sidebar at a fractional scale: M160 overlaps the content by
  // 1 DIP, so the bar starts at 241 and MultiContentsView at 240. The page's
  // left edge is at round(248 x 1.5) = 372 px. Each piece's layer is pinned so
  // that the card it clips out starts on that very column; rounded on their
  // own, the bar (362) and the piece (round(3 x 1.5) = 5, card 6 px in) gave
  // 373 and shaded the page's first column.
  for (const auto& [scale, rail] : {std::pair{1.5f, 241}, {1.25f, 242}, {1.75f, 243},
                                    {1.5f, 243}, {1.0f, 241}, {2.0f, 241}}) {
    ui::g_device_scale_factor = scale;
    w.LayOutFrame(1280, rail);
    w.LayOutCard(1280, true, 8, rail - 1);
    cutout->Sync(kSpaceBg);
    const int page_left_px = static_cast<int>(std::lround((rail - 1 + 8) * scale));
    const int card_tile_px = static_cast<int>(std::lround(
        w.mcv->children_[0]->layer()->bounds().x() * scale));
    {
      gfx::Canvas own(scale);
      w.mcv->children_[0]->OnPaint(&own);
      check(card_tile_px + static_cast<int>(std::lround(
                               own.ops()[0].rrect.rect.x * scale)) == page_left_px,
            "The card's own tile clips the card out at the page's left column");
    }
    for (views::View* piece : {left, right, strip}) {
      check(piece->GetVisible(), "Pinned sidebar with 1 DIP overlap: all pieces show");
      check(piece->layer()->explicit_subpixel_, "Each piece's layer is pinned");
      gfx::Canvas canvas(scale);
      piece->OnPaint(&canvas);
      const int card_in_piece_px =
          static_cast<int>(std::lround(canvas.ops()[0].rrect.rect.x * scale));
      check(w.PiecePx(piece) + card_in_piece_px == page_left_px,
            "Bar piece clips the card out at the page's left column, not 1 px beside it");
      const float sy = piece->layer()->subpixel_.y();
      check(std::fabs((piece->bounds_.y() + sy) * scale -
                      std::lround(piece->bounds_.y() * scale)) < 1e-3,
            "Vertically the piece keeps its own whole-pixel row");
    }
    if (scale == 1.5f && rail == 241) {
      check(page_left_px == 372, "150% / 241 DIP: the page starts at 372 px");
      check(left->bounds_.x() == 3, "The left tile is 3 DIP into the bar");
      check(static_cast<int>(std::lround(241 * 1.5f)) +
                    static_cast<int>(std::lround(3 * 1.5f)) + 6 == 373,
            "Unpinned it would have clipped the card out from 373 px");
    }
  }
  // The card moves under a still bar (sidebar resized): its tile's layer
  // bounds are reset, and the pieces are pinned afresh with no Sync.
  ui::g_device_scale_factor = 1.5f;
  w.LayOutFrame(1280, 241);
  w.LayOutCard(1280, true, 8, 240);
  cutout->Sync(kSpaceBg);
  auto drawn_card_left_px = [&](views::View* piece) {
    gfx::Canvas canvas(1.5f);
    piece->OnPaint(&canvas);
    return w.PiecePx(piece) +
           static_cast<int>(std::lround(canvas.ops()[0].rrect.rect.x * 1.5f));
  };
  check(drawn_card_left_px(right) == 372, "Before the move the card is clipped out from 372 px");
  w.root->children_[0]->SetBoundsRect(gfx::Rect(4, 0, 1280, 800));
  for (views::View* piece : {left, right, strip}) {
    check(drawn_card_left_px(piece) == 378,
          "A card that moves 4 DIP takes the clipped-out card 6 px with it at once");
  }
  w.root->children_[0]->SetBoundsRect(gfx::Rect(0, 0, 1280, 800));
  ui::g_device_scale_factor = 1.0f;

  // 6e. Floating sidebar open over the card: the content is laid out across
  // the window (MultiContentsView at 0) and the bar starts at the sidebar's
  // edge, 241. The covered left corner has no tile; the right corner and the
  // strip over the uncovered part stay.
  w.LayOutFrame(1000, 241);
  w.LayOutCard(1000, true, 8, 0);
  cutout->Sync(kSpaceBg);
  check(!left->GetVisible() && right->GetVisible() && strip->GetVisible(),
        "Floating sidebar: only the covered corner goes");
  check(right->bounds_ == gfx::Rect(739, 24, 20, 32) &&
            strip->bounds_ == gfx::Rect(-1, 24, 740, 8),
        "Floating sidebar: right tile at the bar's end, strip from the last cut before the bar's edge");
  {
    gfx::Canvas canvas;
    strip->OnPaint(&canvas);
    const auto& ops = canvas.ops();
    check(ops.size() == 3 && ops[0].kind == cc::RecordedOp::kClipRect &&
              ops[0].clip_op == SkClipOp::kIntersect && !ops[0].clip_aa,
          "Floating sidebar: the strip is first held to the bar's own pixel columns");
    check(ops[0].rrect.rect.x == 1.0f && ops[0].rrect.rect.x + ops[0].rrect.rect.w == 760.0f,
          "The strip starts 1 px left of the bar and paints from the bar's first column to its last");
    check(ops[1].kind == cc::RecordedOp::kClipRRect &&
              ops[1].rrect.rect.x == 8.0f - 241.0f + 1.0f &&
              ops[1].rrect.rect.w == 984.0f,
          "Floating sidebar: the strip still draws the whole card at its real place");
    gfx::Canvas tile;
    right->OnPaint(&tile);
    check(tile.ops().size() == 3 && tile.ops()[0].kind == cc::RecordedOp::kClipRRect,
          "A piece wholly inside the bar is not clipped");
  }
  // The same at 150%: the strip's layer is pinned 1 px (round(-1 x 1.5) from
  // the card grid) left of the bar's first column and paints from there on.
  ui::g_device_scale_factor = 1.5f;
  cutout->Sync(kSpaceBg);
  {
    gfx::Canvas canvas(1.5f);
    strip->OnPaint(&canvas);
    const int origin_px = w.PiecePx(strip);
    const int bar_px = static_cast<int>(std::lround(241 * 1.5f));
    const SkRect& clip = canvas.ops()[0].rrect.rect;
    check(canvas.ops()[0].kind == cc::RecordedOp::kClipRect &&
              origin_px + static_cast<int>(std::lround(clip.x * 1.5f)) == bar_px,
          "150%: the strip's first painted column is the bar's first column");
    check(origin_px + static_cast<int>(std::lround((clip.x + clip.w) * 1.5f)) ==
              bar_px + static_cast<int>(std::lround(759 * 1.5f)),
          "150%: its last painted column is the bar's last");
    check(origin_px <= bar_px && bar_px - origin_px < 6,
          "150%: the layer itself starts less than one grid step before the bar");
  }
  ui::g_device_scale_factor = 1.0f;
  base::i18n::g_is_rtl = true;
  w.LayOutCard(1000, true, 8, 0);
  cutout->Sync(kSpaceBg);
  check(left->GetVisible() && !right->GetVisible() && strip->GetVisible(),
        "RTL floating sidebar: the left-painted corner stays, the covered right one goes");
  check(left->GetMirroredBounds() == gfx::Rect(0, 24, 20, 32) &&
            strip->GetMirroredBounds() == gfx::Rect(20, 24, 740, 8),
        "RTL floating sidebar: painted from the bar's left end to the first cut past its right edge");
  {
    gfx::Canvas canvas;
    strip->OnPaint(&canvas);
    check(canvas.ops()[0].kind == cc::RecordedOp::kClipRect &&
              canvas.ops()[0].rrect.rect.x == 0.0f && canvas.ops()[0].rrect.rect.w == 739.0f,
          "RTL floating sidebar: the strip stops at the bar's last column, 1 px short of its own end");
  }
  base::i18n::g_is_rtl = false;
  w.LayOutFrame(1280);
  w.LayOutCard(1280, true);
  cutout->Sync(kSpaceBg);

  // 7. The bar is not in a widget (frame being rebuilt): no card, no tiles.
  w.root->widget_ = nullptr;
  cutout->Sync(kSpaceBg);
  check(!left->GetVisible() && !right->GetVisible(), "No widget hides the cutout");
  check(w.mcv->children_[0]->observers_.empty() && w.mcv->children_[1]->observers_.empty(),
        "Card tiles are no longer watched");
  w.root->widget_ = &w.widget;
  cutout->Sync(kSpaceBg);
  check(left->GetVisible(), "Back in the widget shows the cutout");
  check(w.mcv->children_[0]->observers_.size() == 1 &&
            w.mcv->children_[1]->observers_.size() == 1,
        "Each card top tile is watched once, however many Syncs ran");

  // 8. The card's tiles die first (BrowserView torn down before the frame).
  views::View* browser_view = w.root->children_[0].get();
  w.masks.Detach();
  w.web = nullptr;
  browser_view->RemoveAllChildViews();
  w.mcv = nullptr;
  check(!left->GetVisible() && !right->GetVisible() && !strip->GetVisible(),
        "Card gone hides the cutout");
  cutout->Sync(kSpaceBg);
  check(!left->GetVisible(), "Sync with no card keeps it hidden");

  // 9. The cutout dies before the card's tiles: it stops watching them.
  auto window2 = std::make_unique<CompactWindow>();
  window2->LayOutCard(1280, true);
  window2->LayOutFrame(1280);
  auto cutout2 = std::make_unique<zan::ZanBarCardCutout>();
  cutout2->AttachToBar(window2->bar);
  cutout2->Sync(kSpaceBg);
  check(window2->mcv->children_[0]->observers_.size() == 1, "Watching the card");
  cutout2.reset();
  check(window2->mcv->children_[0]->observers_.empty() &&
            window2->mcv->children_[1]->observers_.empty(),
        "Destroyed cutout leaves no observer behind");
  window2->masks.Detach();
  w.masks.Detach();
}

// macOS: CoreAnimation rounds the card's corners, so no piece repaints the
// frame; all 8 still carry the shadow.
void TestShadowOnlyPieces() {
  base::i18n::g_is_rtl = false;
  views::View host;
  views::View pane;
  zan::ZanInsetCornerMasks masks;
  masks.AttachToHost(&host, /*masks_corners=*/false);
  check(host.children_.size() == 8, "Non-Aura still has all 8 pieces");
  views::ProposedLayout layout;
  const gfx::Rect pane_rect(8, 8, 1000, 800);
  layout.child_layouts.emplace_back(&pane, true, pane_rect);
  masks.PopulateChildLayouts(gfx::Rect(0, 0, 1016, 816), true, 10.0f, true,
                             pane_rect, &layout.child_layouts);
  masks.SyncFromAppliedLayout(layout, &pane, true, 10.0f, 0xFFF1EFEC);
  for (const auto& cl : layout.child_layouts) {
    cl.child_view->SetVisible(cl.visible);
    cl.child_view->SetBoundsRect(cl.bounds);
  }
  for (size_t i = 0; i < 8; ++i) {
    views::View* piece = host.children_[i].get();
    check(piece->GetVisible(), "Non-Aura piece visible");
    gfx::Canvas canvas;
    piece->OnPaint(&canvas);
    const auto& ops = canvas.ops();
    check(ops.size() == 2 && ops[0].kind == cc::RecordedOp::kClipRRect &&
              ops[0].clip_op == SkClipOp::kDifference &&
              ops[0].rrect.rx == 10.0f &&
              ops[1].kind == cc::RecordedOp::kDrawRRect &&
              ops[1].flags.looper_.layers.size() == 1 &&
              ops[1].flags.looper_.layers[0].color.argb == 0x3D000000,
          "Non-Aura piece: the card clipped out at its 10 DIP radius, then the shadow, no frame fill");
  }
  masks.Detach();
}

// A window with the docked sidebar's region ending in the 4 DIP resize strip,
// and MultiContentsView starting where the strip ends: the sidebar claimed the
// frame gap, so the card has no left gutter of its own.
struct ClaimedWindow {
  views::Widget widget;
  std::unique_ptr<views::View> root = std::make_unique<views::View>();
  views::View* region = nullptr;
  views::View* strip = nullptr;
  views::View* mcv = nullptr;
  views::View pane;
  views::View* web = nullptr;
  zan::ZanInsetCornerMasks masks;

  explicit ClaimedWindow(bool masks_corners) {
    root->widget_ = &widget;
    widget.root_view_ = root.get();
    region = root->AddChildView(std::make_unique<views::View>());
    strip = region->AddChildView(std::make_unique<views::View>());
    mcv = root->AddChildView(std::make_unique<views::View>());
    masks.AttachToHost(mcv, masks_corners);
    web = pane.AddChildView(std::make_unique<views::View>());
    web->meta_.type_name_ = "ContentsWebView";
  }

  // `gap`: MultiContentsView's own left gutter (0 while the gap is claimed).
  void LayOut(int region_w, int gap, SkColor frame = 0xFFF1EFEC,
              int card_h = 784, int window_h = 800) {
    root->SetBoundsRect(gfx::Rect(0, 0, 1280, window_h));
    region->SetBoundsRect(gfx::Rect(0, 0, region_w, window_h));
    strip->SetBoundsRect(gfx::Rect(region_w - 4, 0, 4, window_h));
    mcv->SetBoundsRect(gfx::Rect(region_w, 0, 1280 - region_w, window_h));
    views::ProposedLayout layout;
    const gfx::Rect pane_rect(gap, 8, 1280 - region_w - gap - 8, card_h);
    layout.child_layouts.emplace_back(&pane, true, pane_rect);
    masks.PopulateChildLayouts(gfx::Rect(0, 0, 1280 - region_w, window_h), true,
                               10.0f, true, pane_rect, &layout.child_layouts);
    masks.SyncFromAppliedLayout(layout, &pane, true, 10.0f, frame);
    for (const auto& cl : layout.child_layouts) {
      cl.child_view->SetVisible(cl.visible);
      cl.child_view->SetBoundsRect(cl.bounds);
    }
  }
};

void TestCardSideShadow() {
  for (const bool masks_corners : {true, false}) {
    base::i18n::g_is_rtl = false;
    auto window = std::make_unique<ClaimedWindow>(masks_corners);
    ClaimedWindow& w = *window;
    w.strip->AddChildView(std::make_unique<views::View>());  // the resize grip
    views::View* side = zan::AddCardSideShadow(w.strip);
    check(side && w.strip->children_.size() == 2 &&
              w.strip->children_[0].get() == side,
          "Side shadow is the strip's first child: the resize bar is drawn over it");
    check(side->ignored_by_layout_, "Side shadow is left out of the strip's layout");
    check(side->layer() && side->layer()->type_ == ui::LAYER_TEXTURED &&
              !side->layer()->fills_opaquely_ &&
              !side->GetCanProcessEventsWithinSubtree() &&
              side->GetViewAccessibility().invisible_,
          "Side shadow is a translucent click-through layer hidden from a11y");
    check(!side->GetVisible(), "No card laid out yet: no side shadow");

    w.LayOut(/*region_w=*/248, /*gap=*/0);
    check(side->GetVisible() && side->bounds() == gfx::Rect(0, 0, 4, 800),
          "Claimed gap: the side shadow fills the strip beside the card");
    {
      gfx::Canvas canvas;
      side->OnPaint(&canvas);
      const auto& ops = canvas.ops();
      check(ops.size() == 3, "Side shadow: clip + shadow + fade, never a frame fill");
      check(ops[0].kind == cc::RecordedOp::kClipRRect &&
                ops[0].clip_op == SkClipOp::kDifference &&
                ops[0].rrect.rect.x == 4.0f && ops[0].rrect.rect.y == 8.0f &&
                ops[0].rrect.rect.w == 1024.0f && ops[0].rrect.rect.h == 784.0f &&
                ops[0].rrect.rx == 10.0f,
            "The card starts at the strip's right edge, 8 DIP down, at its 10 DIP radius");
      check(ops[1].kind == cc::RecordedOp::kDrawRRect &&
                ops[1].flags.looper_.layers.size() == 1 &&
                ops[1].flags.looper_.layers[0].offset.fY == 1.0f &&
                ops[1].flags.looper_.layers[0].blur_sigma == 3.0f &&
                ops[1].flags.looper_.layers[0].color.argb == 0x3D000000,
            "Same 0 1px 6px shadow as the card's own pieces");
      const auto& fade = ops[2];
      check(fade.kind == cc::RecordedOp::kDrawRect &&
                fade.flags.blend_ == SkBlendMode::kDstIn &&
                fade.rrect.rect.w == 4.0f && fade.rrect.rect.h == 800.0f &&
                fade.flags.shader_.set && fade.flags.shader_.from.fX == 0.0f &&
                fade.flags.shader_.to.fX == 4.0f &&
                fade.flags.shader_.from_color.argb == 0x00000000 &&
                fade.flags.shader_.to_color.argb == 0xFF000000,
            "The shadow is whole at the card and gone at the strip's far edge");
    }

    // The card grows without its top-left tile moving.
    w.LayOut(248, 0, 0xFFF1EFEC, /*card_h=*/700);
    check(side->GetVisible() && side->bounds() == gfx::Rect(0, 0, 4, 716),
          "A shorter card: the side shadow ends one reach below it");
    w.LayOut(248, 0);

    // Space switch to a dark frame: denser shadow, with no layout.
    w.masks.SetColor(0xFF1A1D24);
    {
      gfx::Canvas canvas;
      side->OnPaint(&canvas);
      check(canvas.ops().size() == 3 &&
                canvas.ops()[1].flags.looper_.layers[0].color.argb == 0x66000000,
            "Dark frame: the side shadow follows the card's 0.40");
    }
    w.masks.SetColor(0xFFF1EFEC);

    views::View ntp_host;
    ntp_host.SetVisible(true);
    w.masks.SetEmptyViews(nullptr, &ntp_host);
    w.web->SetVisible(false);
    check(side->GetVisible(), "Translucent NTP alone keeps the side shadow");
    {
      auto* bar = w.root->AddChildView(std::make_unique<views::View>());
      bar->SetPaintToLayer();
      bar->SetBoundsRect(gfx::Rect(248, 0, 1032, 32));
      zan::ZanBarCardCutout cutout;
      cutout.AttachToBar(bar);
      auto acrylic = zan::MakeSolidFrameTheme(0xfff5d4b8);
      acrylic.translucent = true;
      w.LayOut(248, 0, 0xFFF1EFEC, 400, 416);
      cutout.Sync(acrylic.solid_argb, acrylic);
      bar->SetVisible(true);
      auto* right = w.mcv->children_[zan::ZanInsetCornerMasks::kCornerCount +
                                     static_cast<size_t>(zan::InsetEdge::kRight)].get();
      auto check_right = [&] {
        const auto clip = right->layer()->clip_;
        check(right->height() == 760 && clip.y() == 36 &&
                  clip.width() == right->width() && clip.bottom() == right->height(),
              "Right shadow reaches the resized bottom before another cutout sync");
      };
      w.LayOut(248, 0);
      check_right();

      auto* corner = bar->children_[0].get();
      auto in_window = [&](views::View* view) {
        return views::View::ConvertRectToTarget(view, w.root.get(), view->GetLocalBounds());
      };
      const auto strip_bounds = in_window(side);
      const auto corner_bounds = in_window(corner);
      check(side->GetVisible() && corner->GetVisible() &&
                strip_bounds.x() + strip_bounds.width() == corner_bounds.x() &&
                strip_bounds.y() == corner_bounds.y() &&
                strip_bounds.bottom() >= corner_bounds.bottom() &&
                side->layer()->clip_ == gfx::Rect(),
            "Strip meets the cutout throughout the hanging corner's height");
      gfx::Canvas strip_canvas, corner_canvas;
      side->OnPaint(&strip_canvas);
      corner->OnPaint(&corner_canvas);
      check(strip_canvas.ops().size() == 3 && corner_canvas.ops().size() == 2,
            "Both adjoining shadows are painted");
      const auto& a = strip_canvas.ops()[0].rrect;
      const auto& b = corner_canvas.ops()[0].rrect;
      check(strip_bounds.x() + a.rect.x == corner_bounds.x() + b.rect.x &&
                strip_bounds.y() + a.rect.y == bar->bounds().bottom() &&
                corner_bounds.y() + b.rect.y == bar->bounds().bottom() &&
                a.rx == b.rx && a.rx == 10.0f,
            "Strip and cutout cast the same rounded shadow at the visible card top");
      bar->SetVisible(false);
      check(side->bounds() == gfx::Rect(0, 0, 4, 800), "Hide restores the docked shadow");
      bar->SetVisible(true);
      cutout.Sync(acrylic.solid_argb);
      check(in_window(side) == strip_bounds,
            "Opaque bar also clips the docked side shadow to bar.bottom()");
      cutout.Sync(acrylic.solid_argb, acrylic);
      check(in_window(side) == strip_bounds,
            "Translucent bar keeps the docked side shadow clipped to bar.bottom()");
      for (int card_h : {25, 24, 784}) {
        w.LayOut(248, 0, 0xFFF1EFEC, card_h);
        const bool visible = card_h > 24;
        check(corner->GetVisible() == visible &&
                  bar->children_[1]->GetVisible() == visible &&
                  side->GetVisible() == visible,
              "Both cutouts and the docked shadow follow exact coverage before another sync");
      }
      w.LayOut(248, 0, 0xFFF1EFEC, /*card_h=*/10);
      check(!side->GetVisible(), "Fully covered cards leave no docked shadow");
      check(right->layer()->clip_.width() > 0 && right->layer()->clip_.height() > 0 &&
                right->layer()->clip_.y() >= right->height(),
            "Full coverage clips outside the layer without clearing the clip");
      w.LayOut(248, 0);
      check_right();
      check(side->GetVisible() && in_window(side) == strip_bounds,
            "Expanding a covered card restores its docked shadow without another sync");
    }
    check(side->bounds() == gfx::Rect(0, 0, 4, 800), "Removing the bar restores the shadow");
    ntp_host.SetVisible(false);
    check(!side->GetVisible(), "Route D hides the side shadow");
    w.web->SetVisible(true);
    check(side->GetVisible(), "Page back: side shadow back");

    // The sidebar gives the gap back (collapsing, Split View, side panel):
    // the card's own left strip draws there instead.
    w.LayOut(240, /*gap=*/8);
    check(!side->GetVisible(), "Unclaimed gap: no side shadow in the strip");
    w.LayOut(248, 0);
    check(side->GetVisible(), "Claimed again: side shadow back");

    // The strip alone moves over the page (sidebar floating): no layout of the card.
    w.strip->SetBoundsRect(gfx::Rect(300, 0, 4, 800));
    check(!side->GetVisible(), "Strip off the card's edge: no side shadow");
    w.strip->SetBoundsRect(gfx::Rect(244, 0, 4, 800));
    check(side->GetVisible(), "Strip back at the card's edge: side shadow back");

    // RTL: the strip is painted right of the card.
    base::i18n::g_is_rtl = true;
    w.LayOut(248, 0);
    check(side->GetVisible(), "RTL: side shadow beside the card");
    {
      gfx::Canvas canvas;
      side->OnPaint(&canvas);
      const auto& ops = canvas.ops();
      check(ops.size() == 3 && ops[0].rrect.rect.x == -1024.0f &&
                ops[2].flags.shader_.from_color.argb == 0xFF000000 &&
                ops[2].flags.shader_.to_color.argb == 0x00000000,
            "RTL: the card is left of the strip and the shadow fades to the right");
    }
    base::i18n::g_is_rtl = false;
    w.LayOut(248, 0);

    if (masks_corners) {
      // The card's pieces go first (MultiContentsView destroyed before the sidebar).
      w.masks.Detach();
      w.mcv->RemoveAllChildViews();
      check(!side->GetVisible(), "Card tiles deleted: side shadow hidden, nothing dangling");
      w.strip->SetBoundsRect(gfx::Rect(240, 0, 4, 800));
    } else {
      // The sidebar goes first: the tile must not call into the dead view.
      w.region->RemoveAllChildViews();
      w.masks.SetColor(0xFF1A1D24);
      w.web->SetVisible(false);
      w.web->SetVisible(true);
      w.masks.Detach();
    }
  }
}
}  // namespace

int main() {
  views::View host;
  views::View active_pane;
  zan::ZanInsetCornerMasks masks;
  masks.AttachToHost(&host, /*masks_corners=*/true);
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
    check(layer.offset.fX == 0.0f && layer.offset.fY == 1.0f &&
              layer.blur_sigma == 3.0f,
          "Shadow is 0 1px 6px (sigma 3)");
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
    masks2.AttachToHost(&host2, /*masks_corners=*/true);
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
    masks3.AttachToHost(&host3, /*masks_corners=*/true);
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

    // 6d. The empty backdrop draws the window theme directly at every scale.
    {
      views::View host5;
      auto* canvas_view =
          host5.AddChildView(std::make_unique<zan::ZanFrameBackdropView>());
      check(!canvas_view->GetVisible() && !canvas_view->GetCanProcessEventsWithinSubtree() &&
                canvas_view->GetViewAccessibility().invisible_,
            "Empty backdrop starts hidden, click-through and invisible to accessibility");
      gfx::RoundedCornersF cont_corners(12.0f);
      cont_corners.set_continuous(true);
      canvas_view->SetRoundedCorners(cont_corners);
      check(canvas_view->layer()->rounded_corners_ == cont_corners &&
                canvas_view->layer()->fast_rounded_corner_ &&
                canvas_view->layer()->rounded_corner_calls_ == 1,
            "ZanFrameBackdropView::SetRoundedCorners applies continuous rounded corners to layer");
      canvas_view->SetRoundedCorners(cont_corners);
      check(canvas_view->layer()->rounded_corner_calls_ == 1,
            "ZanFrameBackdropView::SetRoundedCorners skips redundant layer updates");
      canvas_view->SetRoundedCorners(gfx::RoundedCornersF());
      check(canvas_view->layer()->rounded_corners_ == gfx::RoundedCornersF() &&
                !canvas_view->layer()->fast_rounded_corner_ &&
                canvas_view->layer()->rounded_corner_calls_ == 2,
            "ZanFrameBackdropView::SetRoundedCorners clears fast rounded corners when zero");
      canvas_view->SetBoundsRect(gfx::Rect(8, 32, 999, 701));
      for (bool paper : {false, true}) {
        auto theme = zan::MakeSolidFrameTheme(paper ? 0xFFECEAE4u : 0xFF19191Cu);
        theme.paper = paper;
        canvas_view->SetTheme(theme);
        for (float sc : {1.0f, 1.25f, 1.5f, 1.75f, 2.0f}) {
          gfx::Canvas c(sc);
          canvas_view->OnPaint(&c);
          check(c.ops().size() == 1 && c.ops()[0].kind == cc::RecordedOp::kDrawColor &&
                    c.ops()[0].color == theme.solid_argb,
                "Only the frame theme paints, with no rounded clip or shadow");
          check(zan::painted_origin == gfx::Point(8, 32) &&
                    zan::painted_window == gfx::Size(1280, 800) &&
                    zan::painted_rect == canvas_view->GetLocalBounds(),
                "Paper and grain use full window coordinates on the entire canvas");
        }
      }

      zan::ZanInsetCornerMasks masks5;
      masks5.AttachToHost(&host5, /*masks_corners=*/true);
      views::View ntp_host;
      ntp_host.SetVisible(false);
      masks5.SetEmptyViews(canvas_view, &ntp_host);
      views::ProposedLayout l5;
      l5.child_layouts.emplace_back(&pane, true, pane0);
      masks5.PopulateChildLayouts(host_rect, true, 10.0f, true, pane0,
                                  &l5.child_layouts);
      masks5.SyncFromAppliedLayout(l5, &pane, true, 10.0f, kSpaceBg);
      for (const auto& cl : l5.child_layouts) {
        cl.child_view->SetVisible(cl.visible);
        cl.child_view->SetBoundsRect(cl.bounds);
      }
      auto painted5 = [&] {
        int n = 0;
        for (size_t i = 1; i < host5.children_.size(); ++i) {
          gfx::Canvas c;
          host5.children_[i]->OnPaint(&c);
          n += !c.ops().empty();
        }
        return n;
      };
      check(painted5() == 8, "Real page paints 8 mask pieces");
      canvas_view->SetVisible(true);
      check(painted5() == 8, "Showing the backdrop keeps all eight pieces");
      web->SetVisible(false);
      check(painted5() == 8, "The empty page keeps the card's corners and shadow, with no layout");
      masks5.SyncFromAppliedLayout(l5, &pane, true, 10.0f, kSpaceBg);
      check(painted5() == 8, "Layout while empty keeps all eight pieces");
      web->SetVisible(true);
      check(painted5() == 8, "The frame holds while the page comes back under the backdrop");
      canvas_view->SetVisible(false);
      check(painted5() == 8, "A real web view alone paints all eight pieces");
      web->SetVisible(false);
      check(painted5() == 0, "Route D hiding all surfaces stops all eight pieces");
      ntp_host.SetVisible(true);
      masks5.SetFrameTheme(zan::MakeFrameThemeSpec(
          236, 234, 228, true, false, 0.0, {0xECEAE4}, true, 0.45, 0.0));
      check(painted5() == 8, "Translucent NTP restores all eight shadows without layout");
      ntp_host.SetVisible(false);
      check(painted5() == 0, "Route D over a translucent NTP stops all eight shadows");
      web->SetVisible(true);
      masks5.Detach();
      check(canvas_view->observers_.empty(), "Detach stops observing empty_canvas");
      check(ntp_host.observers_.empty(), "Detach stops observing the NTP host");
    }

    // The observed web view going away, or Detach, must leave no observer.
    masks3.Detach();
    check(web->observers_.size() == 1, "Detach stops observing");
    masks2.Detach();
    check(web->observers_.empty(), "Detach stops observing");
    zan::ZanInsetCornerMasks masks4;
    views::View host4;
    masks4.AttachToHost(&host4, /*masks_corners=*/true);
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

  // 8. The card's top edge redrawn under the Windows compact header bar.
  TestBarCardCutout();

  // 9. Non-Aura pieces and the side shadow in the sidebar's resize strip.
  TestShadowOnlyPieces();
  TestCardSideShadow();

  std::printf("INSET_CORNER_MASKS_RUNTIME_PASS checks=%d\n", g_checks);
  return 0;
}
"""


def run_mcv_v4_helper_probe(compiler: str, tmp_path: pathlib.Path):
    """Extract and compile the REAL anonymous-namespace helpers the multi_contents_view.cc patch adds."""
    js = patch_source(MCV)
    start = js.index("namespace {\n#if defined(USE_AURA)\nconstexpr bool kZanUseAuraCornerMask = true;")
    end = js.index("\n\nMultiContentsView::MultiContentsView(", start)
    helpers_cpp = js[start:end]
    layout_start = js.index(
        "const bool has_solid =",
        js.index("zan_state && zan_state->frame_backdrop)"),
    )
    layout_end = js.index(
        "layouts.child_layouts.emplace_back(zan_state->frame_backdrop",
        layout_start,
    )
    layout_backdrop_cpp = js[layout_start:layout_end]
    empty_input_start = js.index(
        "const bool host_hidden_by_route_d =",
        js.index("const content::WebContents* active_wc ="),
    )
    empty_input_end = js.index(
        "if (zan_state->empty_canvas) {",
        empty_input_start,
    )
    layout_empty_input_cpp = js[empty_input_start:empty_input_end]
    empty_start = js.index(
        "const std::optional<zan::FrameThemeSpec> frame_theme =",
        empty_input_end,
    )
    empty_end = js.index(
        "layouts.child_layouts.emplace_back(\n          zan_state->empty_canvas.get()",
        empty_start,
    )
    layout_empty_canvas_cpp = js[empty_start:empty_end]

    probe_src = f"""
#define USE_AURA 1
// The helpers' macOS branches (continuous, concentric corners) need AppKit.
#define BUILDFLAG(flag) (BUILDFLAG_##flag)
#define BUILDFLAG_IS_MAC 0
#define BUILDFLAG_IS_WIN 0
{stubs.STD_INCLUDES}#include <array>

#include "zan_empty_tab_policy.h"
#include "zan_frame_theme_policy.h"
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

{stubs.RAW_PTR}

namespace base {{
{stubs.BASE_REPEATING_CLOSURE}
{stubs.BASE_NO_DESTRUCTOR}
}}  // namespace base

namespace gfx {{
struct Rect {{
  int x_ = 0, y_ = 0, w_ = 0, h_ = 0;
  constexpr Rect() = default;
  constexpr Rect(int x, int y, int w, int h) : x_(x), y_(y), w_(w), h_(h) {{}}
  constexpr int x() const {{ return x_; }}
  constexpr int y() const {{ return y_; }}
  constexpr int width() const {{ return w_; }}
  constexpr int height() const {{ return h_; }}
  constexpr bool IsEmpty() const {{ return w_ <= 0 || h_ <= 0; }}
  constexpr bool operator==(const Rect&) const = default;
}};
struct RoundedCornersF {{
  float r = 0.0f;
  bool continuous_ = false;
  constexpr RoundedCornersF() = default;
  constexpr explicit RoundedCornersF(float v) : r(v) {{}}
  constexpr bool continuous() const {{ return continuous_; }}
  constexpr void set_continuous(bool c) {{ continuous_ = c; }}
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

namespace SkColors {{
inline const SkColor4f kTransparent = SkColor4f::FromColor(0x00000000u);
}}  // namespace SkColors

struct SolidLayer {{
  SkColor4f color = SkColor4f::FromColor(0xFFFFFFFFu);
  SkColor4f background_color() const {{ return color; }}
  void SetColor(SkColor4f c) {{ color = c; }}
}};

struct StubLayer {{
  bool textured = false;
  bool opaque = true;
  SolidLayer solid;
  SolidLayer* AsSolidColor() {{ return textured ? nullptr : &solid; }}
  void SetFillsBoundsOpaquely(bool v) {{ opaque = v; }}
}};

namespace base {{
template <typename Sig>
struct RepeatingCallback;
template <typename R>
struct RepeatingCallback<R()> {{
  std::function<R()> fn;
  explicit operator bool() const {{ return static_cast<bool>(fn); }}
  R Run() const {{ return fn(); }}
}};
template <typename T>
T* Unretained(T* p) {{ return p; }}
template <typename Fn, typename Arg>
auto BindRepeating(Fn&& f, Arg* a) {{
  return RepeatingCallback<decltype(f(a))()>{{[f = std::forward<Fn>(f), a]() {{ return f(a); }}}};
}}
{stubs.BASE_SCOPED_OBSERVATION}
}}  // namespace base

namespace views {{
class View;
class ViewObserver {{
 public:
  virtual ~ViewObserver() = default;
  virtual void OnViewVisibilityChanged(View*, View*, bool) {{}}
  virtual void OnViewIsDeleting(View*) {{}}
}};
class View {{
 public:
  mutable StubLayer layer_storage;
  StubLayer* layer() const {{ return &layer_storage; }}
  bool has_widget = true;
  const void* GetWidget() const {{ return has_widget ? this : nullptr; }}
  int invalidate_count = 0;
  void InvalidateLayout() {{ ++invalidate_count; }}
  int width_ = 1016;
  int height_ = 816;
  int width() const {{ return width_; }}
  int height() const {{ return height_; }}
  gfx::RoundedCornersF bg_radii;
  const gfx::RoundedCornersF& GetRoundedCorners() const {{ return bg_radii; }}
  void SetRoundedCorners(const gfx::RoundedCornersF& r) {{ bg_radii = r; }}
  bool visible_ = false;
  std::vector<ViewObserver*> view_observers_;
  void AddObserver(ViewObserver* o) {{ view_observers_.push_back(o); }}
  void RemoveObserver(ViewObserver* o) {{
    view_observers_.erase(std::remove(view_observers_.begin(), view_observers_.end(), o),
                          view_observers_.end());
  }}
  bool GetVisible() const {{ return visible_; }}
  void SetVisible(bool v) {{
    if (visible_ == v) return;
    visible_ = v;
    auto snap = view_observers_;
    for (auto* o : snap) o->OnViewVisibilityChanged(this, this, v);
  }}
  void SetBoundsRect(const gfx::Rect&) {{}}
}};
class NativeViewHost : public View {{}};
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
  int invalidate_layout_calls = 0;
  void InvalidateLayout() {{ ++invalidate_layout_calls; }}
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

struct ContentsContainerView : views::View {{
  ContentsWebView cw;
  gfx::RoundedCornersF last_corners;
  gfx::Rect bounds_{{8, 8, 1000, 800}};
  bool visible_ = true;
  ContentsWebView* contents_view() {{ return &cw; }}
  const gfx::Rect& bounds() const {{ return bounds_; }}
  bool GetVisible() const {{ return visible_; }}
  void SetVisible(bool v) {{ visible_ = v; }}
  void SetRoundedCorners(const gfx::RoundedCornersF& r) {{ last_corners = r; }}
}};

struct MultiContentsBackgroundView : views::View {{
  int width_ = 1016;
  int height_ = 816;
  int width() const {{ return width_; }}
  int height() const {{ return height_; }}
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
inline std::optional<FrameThemeSpec> g_space_theme = std::nullopt;
inline int g_unregister_calls = 0;
inline const content::WebContents* g_empty_placeholder_wc = nullptr;
inline bool g_host_hidden_by_route_d = false;
inline base::RepeatingCallback<bool()> g_drop_target_query;
bool IsShellEnabled() {{ return g_shell_enabled; }}
void SetDropTargetVisibleQueryForBrowser(const BrowserWindowInterface*, base::RepeatingCallback<bool()> q) {{
  g_drop_target_query = std::move(q);
}}
bool IsMultiContentsDropTargetVisibleForBrowser(const BrowserWindowInterface*) {{
  return g_drop_target_query && g_drop_target_query.Run();
}}
bool IsEmptyPlaceholderTab(const content::WebContents* wc) {{
  return wc != nullptr && wc == g_empty_placeholder_wc;
}}
bool IsHostContentHiddenByRouteD(const BrowserWindowInterface*) {{
  return g_host_hidden_by_route_d;
}}
std::optional<uint32_t> GetFrameColorForBrowser(const BrowserWindowInterface*) {{
  return g_space_color;
}}
std::optional<FrameThemeSpec> GetFrameThemeForBrowser(const BrowserWindowInterface*) {{
  if (g_space_theme.has_value()) return g_space_theme;
  if (g_space_color.has_value()) return MakeSolidFrameTheme(*g_space_color);
  return std::nullopt;
}}
void UnregisterFrameColorChangedCallback(const BrowserWindowInterface*, uint64_t) {{
  ++g_unregister_calls;
}}
void UnregisterSplitDropTargetHandler(const BrowserWindowInterface*, uint64_t) {{}}
void ClearMultiContentsCaptionHitTestCallback(const void*) {{}}
struct ZanFrameBackdropView {{
  bool visible = false;
  int paint_calls = 0;
  FrameThemeSpec theme{{}};
  gfx::RoundedCornersF rounded_corners{{}};
  gfx::Rect bounds_rect{{}};
  void SetBoundsRect(const gfx::Rect& r) {{ bounds_rect = r; }}
  bool GetVisible() const {{ return visible; }}
  void SetVisible(bool v) {{ visible = v; }}
  void SetTheme(const FrameThemeSpec& t) {{ theme = t; }}
  void SetRoundedCorners(const gfx::RoundedCornersF& r) {{ rounded_corners = r; }}
  void SchedulePaint() {{ ++paint_calls; }}
  void SchedulePaintIfGeometryChanged() {{ ++paint_calls; }}
}};
class SidebarResizeGrip;
struct ZanInsetCornerMasks {{
  SkColor last_color = 0;
  std::optional<FrameThemeSpec> last_theme;
  int textured_paint_calls = 0;
  bool detached = false;
  void SetColor(SkColor c) {{ last_color = c; }}
  void SetFrameTheme(std::optional<FrameThemeSpec> t) {{ last_theme = std::move(t); }}
  void SchedulePaintIfTextured() {{ ++textured_paint_calls; }}
  void Detach() {{ detached = true; }}
  void SetPreviewSuppressed(bool) {{}}
}};
struct ZanSplitDropPreviewController {{
  bool detached = false;
  void SetFrameColor(std::optional<SkColor>) {{}}
  void Detach() {{ detached = true; }}
  bool IsActive() const {{ return false; }}
  bool IsSuppressingContainerCorners(const void*) const {{ return false; }}
  void ResetImmediate() {{}}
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

  zan::ZanFrameBackdropView frame_backdrop_storage;
  zan::ZanFrameBackdropView empty_canvas_storage;
  auto state = std::make_unique<ZanMcvState>();
  state->browser = bv.browser();
  state->frame_color_token = 42;
  state->frame_backdrop = &frame_backdrop_storage;
  state->empty_canvas = &empty_canvas_storage;
  views::NativeViewHost ntp_host;
  state->empty_ntp_host = &ntp_host;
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

  // 5e. Single-source-of-truth empty-state visibility + empty canvas card + Route D:
  // Basic hide/show + untouched null-WebContents inactive split container:
  c0.cw.SetVisible(true);
  c1.cw.SetWebContents(nullptr);
  c1.cw.SetVisible(false);
  zan::g_host_hidden_by_route_d = false;
  zan::g_space_color = 0xFFEDEAE5u;
  zan::g_empty_placeholder_wc = &wc;
  sync_now(false, true);
  check(!c0.cw.GetVisible(), "Empty placeholder hides visible ContentsWebView");
  check(empty_canvas_storage.GetVisible(),
        "Empty placeholder shows empty backdrop");
  check(empty_canvas_storage.bounds_rect == c0.bounds(),
        "empty backdrop syncs exact inset bounds from active container");
  check(ntp_host.GetVisible() && empty_canvas_storage.theme.solid_argb == 0xFFEDEAE5u,
        "NTP mounts over the unmodified light frame color");
  check(!c1.cw.GetVisible(), "Null-WebContents inactive container stays untouched");
  zan::g_space_color = 0xFF19191Cu;
  sync_now(false, true);
  check(empty_canvas_storage.theme.solid_argb == 0xFF19191Cu,
        "Dark frame color continues directly into the blank page");
  bg.layer()->textured = true;
  sync_now(false, true);
  check(empty_canvas_storage.GetVisible() &&
            empty_canvas_storage.theme.solid_argb == 0xFF19191Cu &&
            empty_canvas_storage.bounds_rect == c0.bounds(),
        "Custom image theme has no empty card shadow gutter");
  // 5f. P1 #5 (!has_solid Chrome image theme gating) & P1 #3 (textured repaint):
  //     Paper/textured backdrop MUST stay hidden when MultiContentsBackgroundView
  //     is LAYER_TEXTURED (!has_solid) so custom Chrome image themes are never
  //     covered, and MUST show + schedule repaint when has_solid is true.
  zan::FrameThemeSpec paper_theme = zan::MakeSolidFrameTheme(0xFFECEAE4u);
  paper_theme.paper = true;
  zan::g_space_theme = paper_theme;
  zan::g_space_color = 0xFFECEAE4u;
  bv.widget_storage.fullscreen = false;
  bg.layer()->textured = true;
  sync_now(false, true);
  check(!frame_backdrop_storage.GetVisible(),
        "Custom Chrome image theme (!has_solid) keeps ZanFrameBackdropView hidden");
  bg.layer()->textured = false;
  sync_now(false, true);
  check(frame_backdrop_storage.GetVisible() && frame_backdrop_storage.theme.paper,
        "Solid frame + Paper theme shows ZanFrameBackdropView");
  check(empty_canvas_storage.theme == paper_theme &&
            empty_canvas_storage.paint_calls > 0,
        "Empty canvas receives the same paper theme and layout notifications");
  const int paints_before = frame_backdrop_storage.paint_calls;
  sync_now(false, true);
  check(frame_backdrop_storage.paint_calls > paints_before,
        "Textured ZanFrameBackdropView schedules repaint on layout/bounds sync");

  // 11b. SyncZanInsetFrameVisuals (want_backdrop) and CalculateProposedLayout
  //      (show_backdrop) MUST agree on frame_backdrop visibility across
  //      translucent light Space<->Paper swipes and opaque themes.
  {{
    auto eval_proposed_backdrop = [&](bool is_in_split = false,
                                      bool drop_target_visible = false) -> bool {{
      auto* browser_view_ = &bv;
      auto* background_view_ = &bg;
      const bool zan_inset = IsZanInsetActive(browser_view_);
      const bool show_background =
          drop_target_visible || is_in_split || zan_inset;
      (void)show_background;
{layout_backdrop_cpp}
      return show_backdrop;
    }};
    auto eval_proposed_empty_canvas = [&](bool is_in_split,
                                          bool active_visible) -> bool {{
      auto* browser_view_ = &bv;
      const content::WebContents* active_wc = c0.contents_view()->web_contents();
{layout_empty_input_cpp}
{layout_empty_canvas_cpp}
      return show_empty_canvas;
    }};
    // Translucent single-stop light Space <-> Paper bidirectional swipe:
    // BrowserView owns the translucent backdrop, so MultiContentsView's
    // frame_backdrop MUST stay hidden in both Sync and ProposedLayout.
    for (double pa : {{0.0, 0.002, 0.500, 0.998, 0.999, 0.998, 0.002, 0.0}}) {{
      const bool is_paper = pa >= 0.999;
      zan::g_space_theme = zan::MakeFrameThemeSpec(
          236, 234, 228, is_paper, false, 0.0, {{0xECEAE4}}, true,
          is_paper ? 0.45 : 0.45 * (1.0 - pa), is_paper ? 0.0 : pa);
      sync_now(false, false);
      const bool proposed = eval_proposed_backdrop();
      check(!proposed && !frame_backdrop_storage.GetVisible(),
            "Translucent light Space/Paper swipe keeps frame_backdrop hidden in both layout and sync");
    }}
    // Opaque textured (2-stop gradient) and opaque pure Paper: both MUST show.
    zan::g_space_theme = zan::MakeFrameThemeSpec(
        236, 234, 228, false, false, 0.0, {{0xECEAE4, 0xD9D5CC}}, false,
        1.0, 0.0);
    sync_now(false, false);
    check(eval_proposed_backdrop() && frame_backdrop_storage.GetVisible(),
          "Opaque textured theme shows frame_backdrop in both layout and sync");

    zan::g_space_theme = paper_theme;
    sync_now(false, false);
    check(eval_proposed_backdrop() && frame_backdrop_storage.GetVisible(),
          "Opaque Paper theme shows frame_backdrop in both layout and sync");

    // Opaque untextured single-stop solid: both MUST hide.
    zan::g_space_theme = zan::MakeSolidFrameTheme(0xFFECEAE4u);
    sync_now(false, false);
    check(!eval_proposed_backdrop() && !frame_backdrop_storage.GetVisible(),
          "Opaque untextured solid theme keeps frame_backdrop hidden in both layout and sync");

    // 11c. Full 16-state SSOT matrix:
    //      {{fullscreen: 0/1}} x {{split: 0/1}} x {{drop_target: 0/1}} x {{translucent: 0/1}}
    //      (empty placeholder active + Paper theme + solid layer + active container visible).
    //      Both frame_backdrop and empty_canvas MUST match 100% between
    //      SyncZanInsetFrameVisuals and CalculateProposedLayout.
    bg.layer()->textured = false;
    c0.SetVisible(true);
    zan::g_empty_placeholder_wc = &wc;
    zan::g_host_hidden_by_route_d = false;
    const zan::FrameThemeSpec translucent_paper = zan::MakeFrameThemeSpec(
        236, 234, 228, true, false, 0.0, {{0xECEAE4}}, true, 0.45, 0.0);
    int matrix_cases = 0;
    for (bool fullscreen : {{false, true}}) {{
      for (bool split : {{false, true}}) {{
        for (bool drop_target : {{false, true}}) {{
          for (bool translucent : {{false, true}}) {{
            ++matrix_cases;
            bv.widget_storage.fullscreen = fullscreen;
            zan::g_space_theme = translucent ? translucent_paper : paper_theme;
            sync_now(split, false);
            const bool sync_backdrop = frame_backdrop_storage.GetVisible();
            const bool layout_backdrop =
                eval_proposed_backdrop(split, drop_target);
            const bool sync_empty = empty_canvas_storage.GetVisible();
            const bool layout_empty =
                eval_proposed_empty_canvas(split, c0.GetVisible());
            check(sync_backdrop == layout_backdrop,
                  "16-state matrix: frame_backdrop visibility matches between sync and layout");
            check(sync_empty == layout_empty,
                  "16-state matrix: empty_canvas visibility matches between sync and layout");
            if (translucent && !split && !fullscreen) {{
              check(!c0.cw.GetVisible() && !sync_empty && ntp_host.GetVisible() &&
                        ShouldUseZanCardShadow(&bv, &bg, split),
                    "Translucent placeholder leaves only the NTP visible with card shadows");
            }}
            if (translucent) {{
              check(!sync_backdrop && !layout_backdrop &&
                        !sync_empty && !layout_empty,
                    "16-state matrix: translucent mode hides both frame_backdrop and empty_canvas");
            }}
            if (fullscreen) {{
              check(!sync_backdrop && !layout_backdrop,
                    "16-state matrix: fullscreen hides frame_backdrop even in split or drop_target");
            }}
            if (!fullscreen && !split && !translucent) {{
              check(sync_backdrop && layout_backdrop &&
                        sync_empty && layout_empty,
                    "16-state matrix: non-fullscreen non-split opaque Paper shows both frame_backdrop and empty_canvas");
            }}
          }}
        }}
      }}
    }}
    check(matrix_cases == 16, "Full 16-state visibility matrix executed");
    // Hidden active container also keeps empty_canvas hidden in both sync and layout.
    bv.widget_storage.fullscreen = false;
    zan::g_space_theme = paper_theme;
    c0.SetVisible(false);
    sync_now(false, false);
    check(!empty_canvas_storage.GetVisible() &&
              !eval_proposed_empty_canvas(false, c0.GetVisible()),
          "Hidden active container keeps empty_canvas hidden in both sync and layout");
    c0.SetVisible(true);
  }}

  zan::g_space_theme = std::nullopt;
  bg.layer()->textured = true;

  // When both image theme and Space color are absent, fall back cleanly to light neutral:
  zan::g_space_color = std::nullopt;
  sync_now(false, true);
  check(empty_canvas_storage.theme.solid_argb == zan::kZanFallbackEmptyCanvasColor,
        "Image theme with no Space color uses the fallback backdrop");
  zan::g_space_color = 0xFF19191Cu;
  bg.layer()->textured = false;
  bv.widget_storage.fullscreen = true;
  sync_now(false, true);
  check(!empty_canvas_storage.GetVisible() && ntp_host.GetVisible() &&
            !ShouldUseZanCornerMask(&bv, &bg, false),
        "Fullscreen keeps the empty NTP without an inset frame");
  bv.widget_storage.fullscreen = false;
  sync_now(true, true);
  check(!empty_canvas_storage.GetVisible() && !ntp_host.GetVisible() &&
            !ShouldUseZanCornerMask(&bv, &bg, true),
        "Split view suppresses both empty layers and the single-page mask");
  bv.normal = false;
  sync_now(false, true);
  check(!empty_canvas_storage.GetVisible() && !ntp_host.GetVisible() &&
            !ShouldUseZanCornerMask(&bv, &bg, false),
        "Popup windows never adopt the empty surface or inset mask");
  bv.normal = true;
  sync_now(false, true);
  check(empty_canvas_storage.GetVisible() && ntp_host.GetVisible() &&
            empty_canvas_storage.bounds_rect == c0.bounds() &&
            empty_canvas_storage.rounded_corners == gfx::RoundedCornersF(),
        "The normal empty window restores the backdrop under the NTP (Aura leaves corner clip to corner masks)");
  // Opening a real tab immediately hides empty canvas and shows ContentsWebView:
  zan::g_empty_placeholder_wc = nullptr;
  sync_now(false, true);
  check(c0.cw.GetVisible(), "Exiting empty placeholder restores ContentsWebView");
  check(!empty_canvas_storage.GetVisible() && !ntp_host.GetVisible() &&
            ShouldUseZanCornerMask(&bv, &bg, false),
        "Opening a page removes both empty layers and restores its mask");
  check(!c1.cw.GetVisible(), "Null-WebContents inactive container still untouched");
  zan::g_space_color = 0xFF123456u;

  // Forward order: Route D hides Host first -> Host becomes empty -> Host gets real tab:
  zan::g_host_hidden_by_route_d = true;
  c0.cw.SetVisible(false);
  zan::g_empty_placeholder_wc = &wc;
  sync_now(false, true);
  check(!c0.cw.GetVisible() && !empty_canvas_storage.GetVisible() && !ntp_host.GetVisible(),
        "Forward order: Route D hides web, canvas and NTP");
  zan::g_empty_placeholder_wc = nullptr;
  sync_now(false, true);
  check(!c0.cw.GetVisible() && !empty_canvas_storage.GetVisible(),
        "Forward order: Route D hidden Host stays hidden when Host gets real tab");

  // Reverse order (R2 counterexample): Host hidden by empty gate FIRST ->
  // switch to Member -> Host receives background real tab / in-place navigation
  // while Member is still active -> Host MUST remain hidden!
  zan::g_host_hidden_by_route_d = false;
  c0.cw.SetVisible(true);
  zan::g_empty_placeholder_wc = &wc;
  sync_now(false, true);
  check(!c0.cw.GetVisible() && empty_canvas_storage.GetVisible(),
        "Reverse order: empty gate hides Host web view and shows empty canvas first");
  // Switch to Member (SetHostContentVisible(false)):
  zan::g_host_hidden_by_route_d = true;
  // Background real tab / in-place navigation clears placeholder while Member active:
  zan::g_empty_placeholder_wc = nullptr;
  sync_now(false, true);
  check(!c0.cw.GetVisible() && !empty_canvas_storage.GetVisible(),
        "Reverse order: Host web view and empty canvas MUST both stay hidden while Member is active");

  // Switch back to Host while Host is STILL empty -> SetHostContentVisible(true)
  // skips placeholder -> SyncZanInsetFrameVisuals restores empty canvas ->
  // subsequent real tab hides empty canvas and restores ContentsWebView:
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
  check(!c0.cw.GetVisible() && empty_canvas_storage.GetVisible(),
        "Empty Host keeps web view hidden and restores empty canvas after SyncZanInsetFrameVisuals");
  zan::g_empty_placeholder_wc = nullptr;  // User opens real tab in Host
  sync_now(false, true);
  check(c0.cw.GetVisible() && !empty_canvas_storage.GetVisible(),
        "Opening real tab in previously empty Host restores web view and hides empty canvas");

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

  // 5b. ZanDropTargetVisibilityObserver exposes live drop_target->GetVisible()
  // and invalidates BrowserView layout synchronously on every flip (zero 1-frame lag).
  {{
    views::View drop_target;
    bv.invalidate_layout_calls = 0;
    ZanDropTargetVisibilityObserver obs(&bv, &drop_target);
    check(!zan::IsMultiContentsDropTargetVisibleForBrowser(bv.browser()) &&
              bv.invalidate_layout_calls == 0,
          "Drop target observer starts hidden without spurious invalidation");
    drop_target.SetVisible(true);
    check(zan::IsMultiContentsDropTargetVisibleForBrowser(bv.browser()) &&
              bv.invalidate_layout_calls == 1,
          "Drop target show reads live visible=true and invalidates BrowserView layout immediately");
    drop_target.SetVisible(false);
    check(!zan::IsMultiContentsDropTargetVisibleForBrowser(bv.browser()) &&
              bv.invalidate_layout_calls == 2,
          "Drop target hide reads live visible=false and invalidates BrowserView layout immediately");
  }}
  check(!zan::IsMultiContentsDropTargetVisibleForBrowser(bv.browser()),
        "Drop target observer clears query on destruction");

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
    out = compile_and_run(
        with_probes(probe_src, policy=POLICY_HARNESS),
        "mcv_v4_probe",
        tmp_dir=tmp_path,
        include_overlay=False,
        include_dirs=[ZAN_DIR],
        capture_output=True,
        cxx=compiler,
    )
    assert "INSET_CORNER_MASKS_POLICY_PASS assertions=" in out, out
    assert "MCV_V4_HELPER_PROBE_PASS checks=" in out, out

    mac_probe_src = f"""
#define BUILDFLAG(flag) (BUILDFLAG_##flag)
#define BUILDFLAG_IS_MAC 1
{stubs.STD_INCLUDES}#include <array>

#include "zan_empty_tab_policy.h"
#include "zan_frame_theme_policy.h"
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

{stubs.RAW_PTR}

namespace base {{
{stubs.BASE_REPEATING_CLOSURE}
{stubs.BASE_NO_DESTRUCTOR}
}}  // namespace base

namespace gfx {{
struct Rect {{
  int x_ = 0, y_ = 0, w_ = 0, h_ = 0;
  constexpr Rect() = default;
  constexpr Rect(int x, int y, int w, int h) : x_(x), y_(y), w_(w), h_(h) {{}}
  constexpr bool IsEmpty() const {{ return w_ <= 0 || h_ <= 0; }}
  constexpr bool operator==(const Rect&) const = default;
}};
struct RoundedCornersF {{
  float r = 0.0f;
  bool continuous_ = false;
  constexpr RoundedCornersF() = default;
  constexpr explicit RoundedCornersF(float v) : r(v) {{}}
  constexpr bool continuous() const {{ return continuous_; }}
  constexpr void set_continuous(bool c) {{ continuous_ = c; }}
  constexpr bool operator==(const RoundedCornersF&) const = default;
}};
}}  // namespace gfx

namespace content {{
class WebContentsObserver;
class WebContents {{
 public:
  void AddObserver(WebContentsObserver*) {{}}
  void RemoveObserver(WebContentsObserver*) {{}}
}};
class WebContentsObserver {{
 public:
  virtual ~WebContentsObserver() = default;
  void Observe(WebContents* wc) {{ wc_ = wc; }}
  WebContents* web_contents() const {{ return wc_; }}
  virtual void RenderViewReady() {{}}
  virtual void WebContentsDestroyed() {{}}
 private:
  WebContents* wc_ = nullptr;
}};
}}  // namespace content

namespace SkColors {{
inline const SkColor4f kTransparent = SkColor4f::FromColor(0x00000000u);
}}  // namespace SkColors

struct SolidLayer {{
  SkColor4f color = SkColor4f::FromColor(0xFFFFFFFFu);
  SkColor4f background_color() const {{ return color; }}
  void SetColor(SkColor4f c) {{ color = c; }}
}};

struct StubLayer {{
  bool textured = false;
  bool opaque = true;
  SolidLayer solid;
  SolidLayer* AsSolidColor() {{ return textured ? nullptr : &solid; }}
  void SetFillsBoundsOpaquely(bool v) {{ opaque = v; }}
}};

namespace base {{
template <typename Sig>
struct RepeatingCallback;
template <typename R>
struct RepeatingCallback<R()> {{
  std::function<R()> fn;
  explicit operator bool() const {{ return static_cast<bool>(fn); }}
  R Run() const {{ return fn(); }}
}};
template <typename T>
T* Unretained(T* p) {{ return p; }}
template <typename Fn, typename Arg>
auto BindRepeating(Fn&& f, Arg* a) {{
  return RepeatingCallback<decltype(f(a))()>{{[f = std::forward<Fn>(f), a]() {{ return f(a); }}}};
}}
{stubs.BASE_SCOPED_OBSERVATION}
}}  // namespace base

namespace views {{
class View;
class ViewObserver {{
 public:
  virtual ~ViewObserver() = default;
  virtual void OnViewVisibilityChanged(View*, View*, bool) {{}}
  virtual void OnViewIsDeleting(View*) {{}}
}};
struct Widget {{
  void* native_window = reinterpret_cast<void*>(0x1);
  void* GetNativeWindow() const {{ return native_window; }}
}};
class View {{
 public:
  mutable StubLayer layer_storage;
  StubLayer* layer() const {{ return &layer_storage; }}
  bool has_widget = true;
  const void* GetWidget() const {{ return has_widget ? this : nullptr; }}
  void InvalidateLayout() {{}}
  gfx::RoundedCornersF bg_radii;
  const gfx::RoundedCornersF& GetRoundedCorners() const {{ return bg_radii; }}
  void SetRoundedCorners(const gfx::RoundedCornersF& r) {{ bg_radii = r; }}
  bool visible_ = false;
  void AddObserver(ViewObserver*) {{}}
  void RemoveObserver(ViewObserver*) {{}}
  bool GetVisible() const {{ return visible_; }}
  void SetVisible(bool v) {{ visible_ = v; }}
  void SetBoundsRect(const gfx::Rect&) {{}}
}};
class NativeViewHost : public View {{}};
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
  views::Widget views_widget;
  const BrowserWindowInterface* browser() const {{ return &bwi; }}
  BrowserWidget* browser_widget() const {{ return widget_ptr; }}
  const views::Widget* GetWidget() const {{ return &views_widget; }}
  bool GetIsNormalType() const {{ return normal; }}
  bool IsFullscreen() const {{ return widget_storage.IsFullscreen(); }}
  void InvalidateLayout() {{}}
}};

struct ContentsWebView : views::View, content::WebContentsObserver {{
  bool visible_ = true;
  bool GetVisible() const {{ return visible_; }}
  void SetVisible(bool v) {{ visible_ = v; }}
  void SetWebContents(content::WebContents* wc) {{ Observe(wc); }}
  void SetBackgroundVisible(bool) {{}}
}};

struct ContentsContainerView : views::View {{
  ContentsWebView cw;
  gfx::RoundedCornersF last_corners;
  gfx::Rect bounds_{{8, 8, 1000, 800}};
  bool visible_ = true;
  ContentsWebView* contents_view() {{ return &cw; }}
  const gfx::Rect& bounds() const {{ return bounds_; }}
  bool GetVisible() const {{ return visible_; }}
  void SetVisible(bool v) {{ visible_ = v; }}
  void SetRoundedCorners(const gfx::RoundedCornersF& r) {{ last_corners = r; }}
}};

struct MultiContentsBackgroundView : views::View {{
  gfx::RoundedCornersF bg_radii;
  const gfx::RoundedCornersF& GetRoundedCorners() const {{ return bg_radii; }}
  void SetRoundedCorners(const gfx::RoundedCornersF& r) {{ bg_radii = r; }}
}};

struct MultiContentsView : views::View {{
  static constexpr gfx::RoundedCornersF kSplitViewContentRoundedCorners{{6.0f}};
}};

namespace zan {{
inline constexpr int kPageFrameInsetDip = 8;
inline std::optional<double> g_system_window_radius = 20.0;
inline std::optional<double> SystemWindowCornerRadius(const void*) {{
  return g_system_window_radius;
}}
inline std::optional<uint32_t> g_space_color = 0xFF123456u;
inline std::optional<FrameThemeSpec> g_space_theme = std::nullopt;
inline const content::WebContents* g_empty_placeholder_wc = nullptr;
bool IsShellEnabled() {{ return true; }}
void SetDropTargetVisibleQueryForBrowser(const BrowserWindowInterface*, base::RepeatingCallback<bool()>) {{}}
bool IsEmptyPlaceholderTab(const content::WebContents* wc) {{
  return wc != nullptr && wc == g_empty_placeholder_wc;
}}
bool IsHostContentHiddenByRouteD(const BrowserWindowInterface*) {{ return false; }}
std::optional<uint32_t> GetFrameColorForBrowser(const BrowserWindowInterface*) {{ return g_space_color; }}
std::optional<FrameThemeSpec> GetFrameThemeForBrowser(const BrowserWindowInterface*) {{
  return g_space_theme.has_value() ? g_space_theme : std::optional<FrameThemeSpec>(MakeSolidFrameTheme(*g_space_color));
}}
void UnregisterFrameColorChangedCallback(const BrowserWindowInterface*, uint64_t) {{}}
void UnregisterSplitDropTargetHandler(const BrowserWindowInterface*, uint64_t) {{}}
void ClearMultiContentsCaptionHitTestCallback(const void*) {{}}
struct ZanFrameBackdropView {{
  bool visible = false;
  FrameThemeSpec theme{{}};
  gfx::RoundedCornersF rounded_corners{{}};
  gfx::Rect bounds_rect{{}};
  void SetBoundsRect(const gfx::Rect& r) {{ bounds_rect = r; }}
  bool GetVisible() const {{ return visible; }}
  void SetVisible(bool v) {{ visible = v; }}
  void SetTheme(const FrameThemeSpec& t) {{ theme = t; }}
  void SetRoundedCorners(const gfx::RoundedCornersF& r) {{ rounded_corners = r; }}
  void SchedulePaintIfGeometryChanged() {{}}
}};
class SidebarResizeGrip;
struct ZanInsetCornerMasks {{
  void SetColor(SkColor) {{}}
  void SetFrameTheme(std::optional<FrameThemeSpec>) {{}}
  void SchedulePaintIfTextured() {{}}
  void Detach() {{}}
  void SetPreviewSuppressed(bool) {{}}
}};
struct ZanSplitDropPreviewController {{
  void SetFrameColor(std::optional<SkColor>) {{}}
  void Detach() {{}}
  bool IsActive() const {{ return false; }}
  bool IsSuppressingContainerCorners(const void*) const {{ return false; }}
  void ResetImmediate() {{}}
}};
}}  // namespace zan

{helpers_cpp}

int main() {{
  MultiContentsView mcv;
  MultiContentsBackgroundView bg;
  BrowserView bv;
  ContentsContainerView c0, c1;
  std::array<ContentsContainerView*, 2> containers{{&c0, &c1}};
  content::WebContents empty_wc;
  c0.cw.SetWebContents(&empty_wc);
  zan::g_empty_placeholder_wc = &empty_wc;

  zan::ZanFrameBackdropView empty_canvas_storage;
  views::NativeViewHost ntp_host;
  auto state = std::make_unique<ZanMcvState>();
  state->browser = bv.browser();
  state->empty_canvas = &empty_canvas_storage;
  state->empty_ntp_host = &ntp_host;
  state->corner_masks = std::make_unique<zan::ZanInsetCornerMasks>();
  ZanMcvStates()[&mcv] = std::move(state);

  auto sync_now = [&]() {{
    SyncZanInsetFrameVisuals(
        &mcv, &bg, &bv, containers, /*is_in_split=*/false,
        MultiContentsView::kSplitViewContentRoundedCorners,
        gfx::RoundedCornersF(0.0f), c0.contents_view(), true, true);
  }};

  // macOS opaque empty tab: empty_canvas sits above corner_masks and MUST clip
  // to the concentric continuous card radius (20 - 8 = 12 DIP) so corner shadows show.
  sync_now();
  if (!empty_canvas_storage.GetVisible() ||
      empty_canvas_storage.rounded_corners.r != 12.0f ||
      !empty_canvas_storage.rounded_corners.continuous()) {{
    std::cerr << "FAIL: macOS opaque empty_canvas did not get 12 DIP continuous corners\\n";
    return 1;
  }}

  // Updating the system window corner radius updates empty_canvas's clip in lockstep.
  zan::g_system_window_radius = 16.0;
  sync_now();
  if (empty_canvas_storage.rounded_corners.r != 10.0f ||
      !empty_canvas_storage.rounded_corners.continuous()) {{
    std::cerr << "FAIL: macOS opaque empty_canvas did not track updated 10 DIP continuous corners\\n";
    return 1;
  }}

  // Translucent macOS empty tab hides empty_canvas cleanly.
  auto tr = zan::MakeSolidFrameTheme(0xFF123456u);
  tr.translucent = true;
  zan::g_space_theme = tr;
  sync_now();
  if (empty_canvas_storage.GetVisible()) {{
    std::cerr << "FAIL: translucent macOS empty tab must hide empty_canvas\\n";
    return 1;
  }}

  DestroyZanMcvState(&mcv);
  std::printf("MCV_V4_MAC_EMPTY_CANVAS_PROBE_PASS\\n");
  return 0;
}}
"""
    mac_out = compile_and_run(
        mac_probe_src,
        "mcv_v4_mac_empty_canvas_probe",
        tmp_dir=tmp_path,
        include_overlay=False,
        include_dirs=[ZAN_DIR],
        capture_output=True,
        cxx=compiler,
    )
    assert "MCV_V4_MAC_EMPTY_CANVAS_PROBE_PASS" in mac_out, mac_out
    return out.strip() + "\n" + mac_out.strip()


def main():
    from concurrent.futures import ThreadPoolExecutor

    compiler = cxx_compiler()
    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = pathlib.Path(tmp)
        mcv_dir = tmp_path / "mcv"
        runtime_dir = tmp_path / "runtime"
        mcv_dir.mkdir()
        runtime_dir.mkdir()
        # Run the geometry/MCV probe and real `zan_inset_corner_masks.cc` ASan harness concurrently,
        # preserving deterministic output order.
        with ThreadPoolExecutor(max_workers=2) as pool:
            mcv_fut = pool.submit(run_mcv_v4_helper_probe, compiler, mcv_dir)
            rt_fut = pool.submit(
                compile_and_run,
                RUNTIME_HARNESS,
                "runtime_test",
                tmp_dir=runtime_dir,
                extra_sources=[MASKS_CC],
                mock_headers=STUB_HEADERS,
                capture_output=True,
                cxx=compiler,
            )
            mcv_out = mcv_fut.result()
            rt_out = rt_fut.result()
        print(mcv_out)
        print(rt_out.strip())

        print("INSET_CORNER_MASKS_TEST_PASS")


if __name__ == "__main__":
    main()
