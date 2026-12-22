#ifndef CHROME_BROWSER_UI_ZAN_ZAN_INSET_CORNER_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_INSET_CORNER_POLICY_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>

namespace zan {

// Visual corner radius (DIP) for the single-pane inset web contents in
// MultiContentsView (where ContentsContainerView has 0 DIP inner padding).
inline constexpr float kZanInsetCornerRadius = 10.0f;
// The web layer's own rounded clip is drawn 4 DIP tighter than the visual
// radius, so the mask arc always has live web pixels behind it. 2 DIP is not
// enough: where an 8 DIP clip arc ends the mask arc is only 0.2 DIP off the
// edge, less than the 0.75 px a far edge between pixels is snapped outward,
// and the clip's own edge shows beside the mask.
inline constexpr float kZanAuraCornerClipMargin = 4.0f;
// ui::Layer rounds every layer origin to a whole device pixel on its own. A
// piece whose origin is N DIP from the web layer's origin is rounded the same
// way as the web layer only when N * scale is a whole number: 4 DIP is the
// smallest step that holds at 125%, 150% and 175%. A 1 DIP step lands the arc
// 0.5 px off the web edge at 150%.
inline constexpr int kZanInsetPieceGrid = 4;
// Card shadow: CSS `0 1px 6px` (blur 6px is a Gaussian sigma of 3), drawn in
// the frame gutter around the web card. Measured on Arc 1.170 (light Space,
// 2x): the frame is darkened 11.6% beside the card, 7.8% above it and 14.3%
// below it, and is back to its own colour 7 DIP out.
inline constexpr int kZanCardShadowReach = 8;
inline constexpr int kZanCardShadowOffsetY = 1;
inline constexpr float kZanCardShadowSigma = 3.0f;
inline constexpr int kZanCardShadowAlphaOnLight = 61;  // 0.24
inline constexpr int kZanCardShadowAlphaOnDark = 102;  // 0.40
// View IDs of the card's top-left and top-right corner tiles. A bar that
// slides over the card's top edge finds them by ID to learn where the card is.
inline constexpr int kZanInsetTopLeftTileViewId = 0x5A414E4C;   // 'ZANL'
inline constexpr int kZanInsetTopRightTileViewId = 0x5A414E52;  // 'ZANR'
// View ID of the empty-window backdrop inside MultiContentsView so
// Route D (`ZanWindowGroup::SetHostContentVisible(false)`) can hide it
// synchronously without depending on MultiContentsView headers.
inline constexpr int kZanEmptyCanvasViewId = 0x5A414E45;        // 'ZANE'

// A translucent empty page has only the NTP host. Route D hides all three
// surfaces when a member profile covers the host.
inline constexpr bool ShouldInsetCornerMasksPaintCard(
    bool web_view_visible,
    bool empty_canvas_visible,
    bool empty_ntp_visible) noexcept {
  return web_view_visible || empty_canvas_visible || empty_ntp_visible;
}

struct InsetRect {
  int x = 0;
  int y = 0;
  int w = 0;
  int h = 0;

  constexpr int right() const { return x + w; }
  constexpr int bottom() const { return y + h; }
  constexpr bool empty() const { return w <= 0 || h <= 0; }
  constexpr bool operator==(const InsetRect&) const = default;
};

enum class InsetCorner : int {
  kTopLeft = 0,
  kTopRight = 1,
  kBottomLeft = 2,
  kBottomRight = 3,
};

enum class InsetEdge : int {
  kTop = 0,
  kLeft = 1,
  kRight = 2,
  kBottom = 3,
};

struct CornerMaskTileSpec {
  bool visible = false;
  // Tile bounds in MultiContentsView logical (unmirrored) coordinates.
  InsetRect bounds_in_host{};
  // Full container rect translated into this tile's logical coordinates.
  InsetRect container_in_tile{};
  float radius = 0.0f;
};

// Single-pane non-fullscreen windows with a solid frame backdrop draw the card
// shadow around the web card, on every platform. Split View already renders
// Chromium's anti-aliased ContentsContainerOutline with 5 DIP inner padding +
// mini-toolbar.
inline constexpr bool ShouldUseInsetCardShadow(bool shell_enabled,
                                               bool is_normal_type,
                                               bool is_fullscreen,
                                               bool is_in_split,
                                               bool has_solid_frame_color) {
  return shell_enabled && is_normal_type && !is_fullscreen && !is_in_split &&
         has_solid_frame_color;
}

// Only Aura also repaints the frame over the card's corners (the corner mask):
// macOS uses native CoreAnimation anti-aliased CALayer corner radii, and
// translucent frames skip the frame fill in ZanCornerMaskView::OnPaint, so both
// carry the shadow alone and keep the full visual radius instead of shrinking
// the card clip by 4 DIP.
inline constexpr bool ShouldUseInsetCornerMask(bool shell_enabled,
                                               bool is_normal_type,
                                               bool is_fullscreen,
                                               bool is_in_split,
                                               bool has_solid_frame_color,
                                               bool is_aura_platform,
                                               bool is_translucent = false) {
  return ShouldUseInsetCardShadow(shell_enabled, is_normal_type, is_fullscreen,
                                  is_in_split, has_solid_frame_color) &&
         is_aura_platform && !is_translucent;
}

// The card's corners are concentric with the window's: the window radius
// less the gutter between the window edge and the card, never below the
// fixed inset radius.
inline float ConcentricInsetCornerRadius(double window_radius,
                                         int frame_inset) {
  if (!std::isfinite(window_radius) || window_radius <= 0) {
    return kZanInsetCornerRadius;
  }
  return std::max(kZanInsetCornerRadius,
                  static_cast<float>(window_radius) -
                      static_cast<float>(frame_inset));
}

inline constexpr float ComputeHardwareClipRadius(float visual_radius,
                                                 bool use_aa_corner_mask) {
  if (visual_radius <= 0.0f) {
    return 0.0f;
  }
  if (!use_aa_corner_mask) {
    return visual_radius;
  }
  return std::max(0.0f, visual_radius - kZanAuraCornerClipMargin);
}

// Translates a logical `container_in_tile` rect into physical paint coordinates
// inside a tile of width `tile_w` when Views horizontally mirrors child bounds
// in RTL UI mode.
inline constexpr InsetRect MirrorContainerInTileForPaint(
    int tile_w,
    const InsetRect& container_in_tile,
    bool is_rtl) {
  if (!is_rtl) {
    return container_in_tile;
  }
  return InsetRect{
      tile_w - (container_in_tile.x + container_in_tile.w),
      container_in_tile.y,
      container_in_tile.w,
      container_in_tile.h,
  };
}

// Black reads weaker on a dark frame, so the shadow there is denser.
inline constexpr int CardShadowAlphaForFrame(int red, int green, int blue) {
  const int luma = (red * 299 + green * 587 + blue * 114) / 1000;
  return luma < 128 ? kZanCardShadowAlphaOnDark : kZanCardShadowAlphaOnLight;
}

inline constexpr int FloorToInsetGrid(int dip) {
  return dip / kZanInsetPieceGrid * kZanInsetPieceGrid;
}

// Where one axis of the card is cut into pieces, in DIP from the card's near
// edge (left or top). Every cut a piece starts at is a grid multiple, so every
// piece layer is rounded to the same device pixel offset as the web layer and
// the 8 pieces share one pixel frame: no seam between neighbours at any size.
//   [-out_near, near_end)   near corner tiles
//   [near_end, far_start)   the strip between them (empty on a narrow card)
//   [far_start, len + out_far)  far corner tiles
//   [far_strip, len + out_far)  the far side's strip
// The far pieces start up to 3 DIP inside the card; they paint nothing there
// (the card is clipped out), it only keeps their origin on the grid.
struct InsetAxisCuts {
  int out_near = 0;
  int near_end = 0;
  int far_start = 0;
  int far_strip = 0;
  int out_far = 0;
};

inline constexpr InsetAxisCuts ComputeInsetAxisCuts(int len,
                                                    int gutter_near,
                                                    int gutter_far) {
  const int two_corners = 2 * (kZanInsetPieceGrid * 3);
  InsetAxisCuts cuts;
  cuts.out_near =
      FloorToInsetGrid(std::clamp(gutter_near, 0, kZanCardShadowReach));
  cuts.out_far = std::clamp(gutter_far, 0, kZanCardShadowReach);
  if (len >= two_corners) {
    cuts.near_end = two_corners / 2;
    cuts.far_start = FloorToInsetGrid(len - two_corners / 2);
  } else {
    // Too narrow for two full corners: one cut near the middle, still on the
    // grid. Every piece paints the whole card's outside, so it does not matter
    // which piece an arc falls in.
    cuts.near_end = FloorToInsetGrid(len / 2);
    cuts.far_start = cuts.near_end;
  }
  cuts.far_strip = FloorToInsetGrid(len);
  return cuts;
}

inline constexpr InsetRect MirrorInsetRectInHost(const InsetRect& host,
                                                 const InsetRect& rect,
                                                 bool is_rtl) {
  if (!is_rtl) {
    return rect;
  }
  return InsetRect{host.x + host.right() - rect.right(), rect.y, rect.w,
                   rect.h};
}

struct InsetFramePieces {
  // InsetCorner order, then InsetEdge order, named by where they are painted.
  std::array<CornerMaskTileSpec, 4> corners{};
  std::array<CornerMaskTileSpec, 4> strips{};
};

// The 4 corner tiles and 4 shadow strips around the single active
// ContentsContainerView inside MultiContentsView. `host` and `container` are
// logical; Views mirrors child bounds in RTL, so the cuts are made on the
// mirrored (painted) card and the bounds mirrored back.
inline InsetFramePieces ComputeInsetFramePieces(const InsetRect& host,
                                                const InsetRect& container,
                                                float radius,
                                                bool enabled,
                                                bool is_rtl = false) {
  InsetFramePieces pieces;
  if (!enabled || host.empty() || container.empty() || radius <= 0.0f) {
    return pieces;
  }
  const float effective_radius = std::min(
      radius,
      std::min(static_cast<float>(container.w),
               static_cast<float>(container.h)) *
          0.5f);
  const InsetRect card = MirrorInsetRectInHost(host, container, is_rtl);
  const InsetAxisCuts cx = ComputeInsetAxisCuts(
      card.w, card.x - host.x, host.right() - card.right());
  const InsetAxisCuts cy = ComputeInsetAxisCuts(
      card.h, card.y - host.y, host.bottom() - card.bottom());

  auto make = [&](int left, int top, int right, int bottom) {
    CornerMaskTileSpec spec;
    if (right <= left || bottom <= top) {
      return spec;
    }
    spec.visible = true;
    spec.bounds_in_host = MirrorInsetRectInHost(
        host, InsetRect{left, top, right - left, bottom - top}, is_rtl);
    spec.container_in_tile =
        InsetRect{container.x - spec.bounds_in_host.x,
                  container.y - spec.bounds_in_host.y, container.w,
                  container.h};
    spec.radius = effective_radius;
    return spec;
  };

  const int xa = card.x - cx.out_near;
  const int xb = card.x + cx.near_end;
  const int xc = card.x + cx.far_start;
  const int xs = card.x + cx.far_strip;
  const int xd = card.right() + cx.out_far;
  const int ya = card.y - cy.out_near;
  const int yb = card.y + cy.near_end;
  const int yc = card.y + cy.far_start;
  const int ys = card.y + cy.far_strip;
  const int yd = card.bottom() + cy.out_far;

  pieces.corners[static_cast<int>(InsetCorner::kTopLeft)] = make(xa, ya, xb, yb);
  pieces.corners[static_cast<int>(InsetCorner::kTopRight)] =
      make(xc, ya, xd, yb);
  pieces.corners[static_cast<int>(InsetCorner::kBottomLeft)] =
      make(xa, yc, xb, yd);
  pieces.corners[static_cast<int>(InsetCorner::kBottomRight)] =
      make(xc, yc, xd, yd);
  // A side with no gutter has no strip.
  if (cy.out_near > 0) {
    pieces.strips[static_cast<int>(InsetEdge::kTop)] =
        make(xb, ya, xc, card.y);
  }
  if (cx.out_near > 0) {
    pieces.strips[static_cast<int>(InsetEdge::kLeft)] =
        make(xa, yb, card.x, yc);
  }
  if (cx.out_far > 0) {
    pieces.strips[static_cast<int>(InsetEdge::kRight)] = make(xs, yb, xd, yc);
  }
  if (cy.out_far > 0) {
    pieces.strips[static_cast<int>(InsetEdge::kBottom)] = make(xb, ys, xc, yd);
  }
  return pieces;
}

// The card a piece clips out, in the piece's own DIP space but on whole device
// pixels. The web layer starts on a whole pixel and its far edge may not: viz
// then draws the page into every pixel the layer touches (the surface quad is
// the enclosing rect, under an anti-aliased rounded clip), so the last column
// is part page. The pieces clip out every touched pixel, or the shadow darkens
// that column.
struct InsetCardEdges {
  float left = 0.0f;
  float top = 0.0f;
  float right = 0.0f;
  float bottom = 0.0f;
};

inline InsetCardEdges SnapCardToDevicePixels(const InsetRect& card_in_piece,
                                             float scale) {
  if (scale <= 0.0f) {
    scale = 1.0f;
  }
  const double s = scale;
  const double left = std::round(card_in_piece.x * s);
  const double top = std::round(card_in_piece.y * s);
  // The tolerance only absorbs float error in `scale`.
  const double right = left + std::ceil(card_in_piece.w * s - 1e-4);
  const double bottom = top + std::ceil(card_in_piece.h * s - 1e-4);
  return InsetCardEdges{
      static_cast<float>(left / s), static_cast<float>(top / s),
      static_cast<float>(right / s), static_cast<float>(bottom / s)};
}

// The card's shadow in a strip that lies against the card's side outside
// MultiContentsView (the sidebar's resize strip while the docked sidebar claims
// the frame gap). `strip` is the strip's own local rect and `card` the card as
// painted, in the strip's coordinates. The piece spans the strip's width beside
// the card, one shadow reach past the card's top and bottom. A strip the card
// does not touch (the sidebar floating over the page, or a frame gap between
// them, which carries the card's own left strip) has no piece.
inline CornerMaskTileSpec ComputeCardSideShadowPiece(const InsetRect& strip,
                                                     const InsetRect& card,
                                                     float radius,
                                                     bool is_rtl) {
  CornerMaskTileSpec spec;
  if (strip.empty() || card.empty() || radius <= 0.0f ||
      (card.x != strip.right() && card.right() != strip.x)) {
    return spec;
  }
  const int top = std::max(strip.y, card.y - kZanCardShadowReach);
  const int bottom = std::min(strip.bottom(), card.bottom() + kZanCardShadowReach);
  if (bottom <= top) {
    return spec;
  }
  spec.visible = true;
  spec.bounds_in_host = InsetRect{strip.x, top, strip.w, bottom - top};
  // A piece stores the card in logical coordinates and mirrors it to paint.
  spec.container_in_tile = MirrorContainerInTileForPaint(
      strip.w, InsetRect{card.x - strip.x, card.y - top, card.w, card.h},
      is_rtl);
  spec.radius = std::min(
      radius,
      std::min(static_cast<float>(card.w), static_cast<float>(card.h)) * 0.5f);
  return spec;
}

// How far a bar cutout tile reaches below the bar. The card's side shadow
// (sigma 3, offset 1) is within 1/255 of its steady value 24 DIP below the
// card's top, so the tile's bottom edge meets the card's own side strip with
// no visible step.
inline constexpr int kZanBarCutoutDrop = 24;

// The card's top edge redrawn where a bar covers it, in the bar's logical
// coordinates: left corner tile, right corner tile, and the top shadow strip
// between them, named by where they are painted. The card is taken to start at
// the bar's bottom edge. The tiles start one shadow reach above that edge,
// inside the bar's last rows, and hang `kZanBarCutoutDrop` below it, outside
// the bar's bounds; the strip lies entirely in the bar's last rows. The bar's
// own bounds, and what it hit-tests, stay as they are. `bar` and `card` are
// visual rects in one coordinate space. The horizontal cuts are the card's own
// (`ComputeInsetAxisCuts`): every piece starts a grid multiple from the card's
// left edge, whatever the bar's own origin is. A bar that covers only part of
// the card's width (a floating sidebar open over the card's leading end)
// keeps the pieces that still reach into it. The piece at the bar's edge
// still starts on a cut, up to 3 DIP outside the bar, so its layer stays in
// the card's pixel frame; whoever paints it clips it to the bar.
inline std::array<CornerMaskTileSpec, 3> ComputeBarCutoutPieces(
    const InsetRect& bar,
    const InsetRect& card,
    float radius,
    bool is_rtl,
    bool enabled) {
  std::array<CornerMaskTileSpec, 3> pieces{};
  if (!enabled || radius <= 0.0f || bar.empty() || card.empty() ||
      card.right() <= bar.x || card.x >= bar.right() ||
      card.y >= bar.bottom() || card.bottom() <= bar.bottom()) {
    return pieces;
  }
  const int below = card.bottom() - bar.bottom();
  const InsetRect host{0, 0, bar.w, bar.h + below};
  // The card under the bar as it is painted, and the same in logical
  // coordinates, which is what a piece stores.
  const InsetRect painted{card.x - bar.x, bar.h, card.w, below};
  const InsetRect shape = MirrorInsetRectInHost(host, painted, is_rtl);
  const float effective_radius = std::min(
      radius, std::min(static_cast<float>(shape.w),
                       static_cast<float>(shape.h)) *
                  0.5f);
  const InsetAxisCuts cx = ComputeInsetAxisCuts(
      painted.w, std::max(painted.x, 0),
      std::max(host.right() - painted.right(), 0));
  const int out_top =
      FloorToInsetGrid(std::clamp(bar.h, 0, kZanCardShadowReach));
  const int drop = std::min(kZanBarCutoutDrop, below);

  auto make = [&](int left, int top, int right, int bottom) {
    CornerMaskTileSpec spec;
    if (right <= left || bottom <= top) {
      return spec;
    }
    spec.visible = true;
    spec.bounds_in_host = MirrorInsetRectInHost(
        host, InsetRect{left, top, right - left, bottom - top}, is_rtl);
    spec.container_in_tile =
        InsetRect{shape.x - spec.bounds_in_host.x,
                  shape.y - spec.bounds_in_host.y, shape.w, shape.h};
    spec.radius = effective_radius;
    return spec;
  };

  // Last cut at or left of the bar's left edge.
  const int lo = painted.x >= 0
                     ? painted.x - cx.out_near
                     : painted.x + FloorToInsetGrid(-painted.x);
  // First cut at or right of the bar's right edge.
  const int hi = painted.right() <= host.right()
                     ? painted.right() + cx.out_far
                     : painted.x + FloorToInsetGrid(host.right() - painted.x +
                                                    kZanInsetPieceGrid - 1);
  if (lo >= hi) {
    return pieces;
  }
  const int xb = std::clamp(painted.x + cx.near_end, lo, hi);
  const int xc = std::clamp(painted.x + cx.far_start, lo, hi);
  pieces[0] = make(lo, bar.h - out_top, xb, bar.h + drop);
  pieces[1] = make(xc, bar.h - out_top, hi, bar.h + drop);
  pieces[2] = make(xb, bar.h - out_top, xc, bar.h);
  return pieces;
}

// A bar piece is a child layer of the bar, and ui::Layer rounds each layer's
// offset from its parent on its own: bar origin rounded, plus piece offset
// rounded, is not where the card's own layers land (bar at 241 DIP, card at
// 248 DIP, 150%: 362 + 5 + 6 = 373 against the page's 372). So the piece is
// pinned instead: this is the device pixel, from the bar layer's origin, where
// a piece `from_card_left_dip` (a grid multiple) from the card's left edge
// must start, given where the card's left edge and the bar's origin really
// are in device pixels.
inline int BarPieceOriginPx(int card_left_px,
                            int bar_origin_px,
                            int from_card_left_dip,
                            float scale) {
  return card_left_px - bar_origin_px +
         static_cast<int>(std::lround(from_card_left_dip * scale));
}

// How far the bar slides to hide, in DIP: its own height, the tiles' drop
// under it, and its distance from the window's top (1 DIP in a restored
// window) rounded up to the grid, so the tiles' bottom edge ends at or above
// the window's top and the far end stays on a whole pixel.
inline constexpr int BarSlideTravel(int bar_height, int bar_y) {
  const int top = bar_y > 0 ? bar_y : 0;
  return bar_height + kZanBarCutoutDrop +
         FloorToInsetGrid(top + kZanInsetPieceGrid - 1);
}

// The ui::Layer subpixel offset (DIP) that lands a layer whose bounds start at
// `origin_dip` on `want_px`.
inline float SubpixelOffsetForPx(int origin_dip, int want_px, float scale) {
  return static_cast<float>(want_px) / scale - static_cast<float>(origin_dip);
}

// Zen-parity Split View drop-target fill & 2px border colors derived from the
// active Space frame background color (`0xAARRGGBB`). Guarantees visible
// contrast against light neutral (`#EBEBEB`), dark neutral (`#1B1B1B`), and
// saturated Space frames (never draws `frame` on top of `frame`).
struct SplitDropTargetColors {
  uint32_t fill_argb = 0x1FFFFFFFu;
  uint32_t border_argb = 0x6BFFFFFFu;
};

inline SplitDropTargetColors ComputeSplitDropTargetColors(
    std::optional<uint32_t> frame_argb) noexcept {
  SplitDropTargetColors out;
  if (!frame_argb.has_value() || (((*frame_argb) >> 24) & 0xFFu) != 0xFFu) {
    return out;
  }
  const uint32_t c = *frame_argb;
  const uint32_t r = (c >> 16) & 0xFFu;
  const uint32_t g = (c >> 8) & 0xFFu;
  const uint32_t b = c & 0xFFu;
  const uint32_t chroma = std::max(r, std::max(g, b)) - std::min(r, std::min(g, b));

  auto srgb_lin = [](double v) -> double {
    const double s = v / 255.0;
    return s <= 0.03928 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4);
  };
  auto rel_luma = [&](double cr, double cg, double cb) -> double {
    return 0.2126 * srgb_lin(cr) + 0.7152 * srgb_lin(cg) + 0.0722 * srgb_lin(cb);
  };
  const double bg_luma = rel_luma(static_cast<double>(r), static_cast<double>(g),
                                  static_cast<double>(b));
  auto contrast_over_frame = [&](uint32_t fg) -> double {
    const double a = static_cast<double>((fg >> 24) & 0xFFu) / 255.0;
    const double fr = static_cast<double>((fg >> 16) & 0xFFu);
    const double fg_g = static_cast<double>((fg >> 8) & 0xFFu);
    const double fb = static_cast<double>(fg & 0xFFu);
    const double cr = fr * a + static_cast<double>(r) * (1.0 - a);
    const double cg = fg_g * a + static_cast<double>(g) * (1.0 - a);
    const double cb = fb * a + static_cast<double>(b) * (1.0 - a);
    const double fl = rel_luma(cr, cg, cb);
    return (std::max(fl, bg_luma) + 0.05) / (std::min(fl, bg_luma) + 0.05);
  };

  // Fill: pick higher-contrast translucent frosted surface (light vs dark).
  constexpr uint32_t kLightFill = 0x2EFFFFFFu;  // rgba(255,255,255,0.18)
  constexpr uint32_t kDarkFill = 0x22000000u;   // rgba(0,0,0,0.133)
  out.fill_argb = contrast_over_frame(kLightFill) >= contrast_over_frame(kDarkFill)
                      ? kLightFill
                      : kDarkFill;

  // Border: pick higher-contrast candidate (light vs dark) for >= 2.8:1 across full RGB gamut.
  uint32_t light_border = 0x99FFFFFFu;  // rgba(255,255,255,0.60)
  uint32_t dark_border = 0x99000000u;   // rgba(0,0,0,0.60)
  if (chroma >= 28u) {
    const uint32_t lr = r + ((255u - r) * 72u + 50u) / 100u;
    const uint32_t lg = g + ((255u - g) * 72u + 50u) / 100u;
    const uint32_t lb = b + ((255u - b) * 72u + 50u) / 100u;
    light_border = (0xF2u << 24) | (lr << 16) | (lg << 8) | lb;
    const uint32_t dr = (r * 28u + 50u) / 100u;
    const uint32_t dg = (g * 28u + 50u) / 100u;
    const uint32_t db = (b * 28u + 50u) / 100u;
    dark_border = (0xF2u << 24) | (dr << 16) | (dg << 8) | db;
  }
  out.border_argb =
      contrast_over_frame(light_border) >= contrast_over_frame(dark_border)
          ? light_border
          : dark_border;
  return out;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_INSET_CORNER_POLICY_H_
