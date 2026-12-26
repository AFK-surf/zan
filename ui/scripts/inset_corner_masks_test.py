#!/usr/bin/env python3
"""Offline C++20 regression test for Zan Aura inset corner AA mask policy.

Compiles and executes pure `zan_inset_corner_policy.h` under `-std=c++20 -Wall -Wextra -Werror`:
  - Single-pane vs Split View vs Fullscreen vs custom image theme vs non-Aura enablement.
  - Visual (10 DIP) vs Aura hardware clip (6 DIP): the mask arc clears a far edge snapped 0.75 px
    outward at 125/150/175%, plus non-Aura fallback keeping full 10 DIP.
  - Standard 8 DIP gutter (20x20 corner tiles + 4 gutter shadow strips), odd sizes, top-toolbar-visible
    (`container.y == 0`), narrow cards, RTL.
  - One device-pixel frame at 100/125/150/175/200% for every size, parent offset and direction: pieces
    rounded like the web layer, neighbours meeting on a whole pixel, clipped card == the web's pixels.
"""

import pathlib
import tempfile

from cpp_host_harness import (
    ZAN_DIR,
    compile_and_run,
    cxx_compiler,
)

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

  std::printf("INSET_CORNER_MASKS_POLICY_PASS assertions=%d\n", g_assertions);
  return 0;
}
}  // namespace policy
"""


def main():
    compiler = cxx_compiler()
    with tempfile.TemporaryDirectory() as tmp:
        out = compile_and_run(
            POLICY_HARNESS + "\nint main() { return policy::Run(); }\n",
            "inset_corner_policy_test",
            tmp_dir=pathlib.Path(tmp),
            include_overlay=False,
            include_dirs=[ZAN_DIR],
            capture_output=True,
            cxx=compiler,
        )
    assert "INSET_CORNER_MASKS_POLICY_PASS assertions=" in out, out
    print(out.strip())
    print("INSET_CORNER_MASKS_TEST_PASS")


if __name__ == "__main__":
    main()
