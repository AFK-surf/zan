#ifndef CHROME_BROWSER_UI_ZAN_ZAN_INSET_CORNER_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_INSET_CORNER_POLICY_H_

#include <algorithm>
#include <array>
#include <cmath>

namespace zan {

// Visual corner radius (DIP) for single-pane Arc-style inset web contents in
// MultiContentsView (where ContentsContainerView has 0 DIP inner padding).
inline constexpr float kZanInsetCornerRadius = 10.0f;
// On Aura/DirectComposition, native rounded-corner clipping uses fast 1-bit
// hardware clipping (`SetIsFastRoundedCorner(true)`). Shrinking the underlying
// hardware clip by 2 DIP (10 -> 8 DIP) gives a 0.828 DIP (1.24 px @ 150% DPI)
// margin at the 45-degree corner diagonal (tapering smoothly to 0.202 DIP at
// x=8 and 0 at the tangents) so live web pixels back the smooth Skia AA arc.
inline constexpr float kZanAuraCornerClipMargin = 2.0f;
// 1 DIP outward overlap into the surrounding frame gutter prevents hairline
// seams at fractional DPI scales (125%, 150%, 175%).
inline constexpr int kZanCornerMaskOutwardBleed = 1;
// Outer spandrel path bleed (DIP) beyond the tile's outer edges so Skia AA
// only touches the curved arc facing the webpage, never the tile's inner
// straight edges (eliminating the 150% DPI half-pixel 1px grey inner seam).
inline constexpr float kZanCornerSpandrelOuterBleed = 2.0f;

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

// Pure geometry for a single outer-corner spandrel path (filled with kWinding).
// The path traces ONLY the outer corner + quarter-circle arc facing the webpage:
//   outer_corner -> pre_arc_outer -> arc_start --(arcTo)--> arc_end -> post_arc_outer -> close
// Because no segment lies on the tile's inner straight edges inside the webpage,
// fractional DPI (125%/150%/175%) cannot produce an anti-aliased inner seam.
struct CornerSpandrelSpec {
  float outer_x = 0.0f;
  float outer_y = 0.0f;
  float pre_arc_x = 0.0f;
  float pre_arc_y = 0.0f;
  float arc_start_x = 0.0f;
  float arc_start_y = 0.0f;
  float post_arc_x = 0.0f;
  float post_arc_y = 0.0f;
  float oval_x = 0.0f;
  float oval_y = 0.0f;
  float oval_size = 0.0f;
  float start_angle_deg = 0.0f;
  float sweep_angle_deg = 0.0f;
};

inline constexpr InsetCorner MirrorInsetCornerForPaint(InsetCorner corner,
                                                       bool is_rtl) {
  if (!is_rtl) {
    return corner;
  }
  switch (corner) {
    case InsetCorner::kTopLeft:
      return InsetCorner::kTopRight;
    case InsetCorner::kTopRight:
      return InsetCorner::kTopLeft;
    case InsetCorner::kBottomLeft:
      return InsetCorner::kBottomRight;
    case InsetCorner::kBottomRight:
      return InsetCorner::kBottomLeft;
  }
  return corner;
}

inline constexpr CornerSpandrelSpec ComputeCornerSpandrelSpec(
    InsetCorner physical_corner,
    int tile_w,
    int tile_h,
    const InsetRect& paint_container,
    float radius) {
  const float l = static_cast<float>(paint_container.x);
  const float t = static_cast<float>(paint_container.y);
  const float r = static_cast<float>(paint_container.right());
  const float b = static_cast<float>(paint_container.bottom());
  const float tw = static_cast<float>(tile_w);
  const float th = static_cast<float>(tile_h);
  const float outer_l = (l < 0.0f ? l : 0.0f) - kZanCornerSpandrelOuterBleed;
  const float outer_t = (t < 0.0f ? t : 0.0f) - kZanCornerSpandrelOuterBleed;
  const float outer_r = (r > tw ? r : tw) + kZanCornerSpandrelOuterBleed;
  const float outer_b = (b > th ? b : th) + kZanCornerSpandrelOuterBleed;
  const float diam = 2.0f * radius;

  switch (physical_corner) {
    case InsetCorner::kTopLeft:
      return CornerSpandrelSpec{
          outer_l, outer_t,
          l + radius, outer_t,
          l + radius, t,
          outer_l, t + radius,
          l, t, diam,
          270.0f, -90.0f,
      };
    case InsetCorner::kTopRight:
      return CornerSpandrelSpec{
          outer_r, outer_t,
          outer_r, t + radius,
          r, t + radius,
          r - radius, outer_t,
          r - diam, t, diam,
          0.0f, -90.0f,
      };
    case InsetCorner::kBottomLeft:
      return CornerSpandrelSpec{
          outer_l, outer_b,
          outer_l, b - radius,
          l, b - radius,
          l + radius, outer_b,
          l, b - diam, diam,
          180.0f, -90.0f,
      };
    case InsetCorner::kBottomRight:
      return CornerSpandrelSpec{
          outer_r, outer_b,
          r - radius, outer_b,
          r - radius, b,
          outer_r, b - radius,
          r - diam, b - diam, diam,
          90.0f, -90.0f,
      };
  }
  return CornerSpandrelSpec{};
}

struct CornerMaskTileSpec {
  bool visible = false;
  // Tile bounds in MultiContentsView logical (unmirrored) coordinates.
  InsetRect bounds_in_host{};
  // Full container rect translated into this tile's logical coordinates.
  InsetRect container_in_tile{};
  float radius = 0.0f;
};

// Only single-pane non-fullscreen Aura windows with a solid frame backdrop use
// the 4-corner AA mask. Split View already renders Chromium's anti-aliased
// ContentsContainerOutline with 5 DIP inner padding + mini-toolbar, and macOS
// uses native CoreAnimation anti-aliased CALayer corner radii.
inline constexpr bool ShouldUseInsetCornerMask(bool shell_enabled,
                                               bool is_normal_type,
                                               bool is_fullscreen,
                                               bool is_in_split,
                                               bool has_solid_frame_color,
                                               bool is_aura_platform) {
  return shell_enabled && is_normal_type && !is_fullscreen && !is_in_split &&
         has_solid_frame_color && is_aura_platform;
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

// Computes the 4 compact corner-mask tiles for the single active
// ContentsContainerView inside MultiContentsView. Opposite tiles are clamped to
// half the container size so they never overlap in narrow windows, and outward
// bleed is clamped strictly inside `host` (e.g. top bleed becomes 0 when the
// top toolbar is shown and `container.y == 0`).
inline std::array<CornerMaskTileSpec, 4> ComputeCornerMaskTiles(
    const InsetRect& host,
    const InsetRect& container,
    float radius,
    bool enabled) {
  std::array<CornerMaskTileSpec, 4> tiles{};
  if (!enabled || host.empty() || container.empty() || radius <= 0.0f) {
    return tiles;
  }

  const float effective_radius = std::min(
      radius,
      std::min(static_cast<float>(container.w),
               static_cast<float>(container.h)) *
          0.5f);
  if (effective_radius <= 0.0f) {
    return tiles;
  }

  const int ceil_r = static_cast<int>(std::ceil(effective_radius));
  const int inward_w = std::min(ceil_r, container.w / 2);
  const int inward_h = std::min(ceil_r, container.h / 2);
  if (inward_w <= 0 || inward_h <= 0) {
    return tiles;
  }

  const int bleed_l =
      std::min(kZanCornerMaskOutwardBleed, std::max(0, container.x - host.x));
  const int bleed_t =
      std::min(kZanCornerMaskOutwardBleed, std::max(0, container.y - host.y));
  const int bleed_r = std::min(kZanCornerMaskOutwardBleed,
                               std::max(0, host.right() - container.right()));
  const int bleed_b = std::min(kZanCornerMaskOutwardBleed,
                               std::max(0, host.bottom() - container.bottom()));

  auto make_tile = [&](int left, int top, int right, int bottom) {
    CornerMaskTileSpec spec;
    const int clamped_l = std::max(host.x, left);
    const int clamped_t = std::max(host.y, top);
    const int clamped_r = std::min(host.right(), right);
    const int clamped_b = std::min(host.bottom(), bottom);
    const int w = clamped_r - clamped_l;
    const int h = clamped_b - clamped_t;
    if (w <= 0 || h <= 0) {
      return spec;
    }
    spec.visible = true;
    spec.bounds_in_host = InsetRect{clamped_l, clamped_t, w, h};
    spec.container_in_tile = InsetRect{container.x - clamped_l,
                                       container.y - clamped_t,
                                       container.w,
                                       container.h};
    spec.radius = effective_radius;
    return spec;
  };

  tiles[static_cast<int>(InsetCorner::kTopLeft)] = make_tile(
      container.x - bleed_l, container.y - bleed_t, container.x + inward_w,
      container.y + inward_h);
  tiles[static_cast<int>(InsetCorner::kTopRight)] = make_tile(
      container.right() - inward_w, container.y - bleed_t,
      container.right() + bleed_r, container.y + inward_h);
  tiles[static_cast<int>(InsetCorner::kBottomLeft)] = make_tile(
      container.x - bleed_l, container.bottom() - inward_h,
      container.x + inward_w, container.bottom() + bleed_b);
  tiles[static_cast<int>(InsetCorner::kBottomRight)] = make_tile(
      container.right() - inward_w, container.bottom() - inward_h,
      container.right() + bleed_r, container.bottom() + bleed_b);

  return tiles;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_INSET_CORNER_POLICY_H_
