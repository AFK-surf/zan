#include "chrome/browser/ui/zan/zan_inset_corner_masks.h"

#include <algorithm>
#include <memory>

#include "base/i18n/rtl.h"
#include "cc/paint/paint_flags.h"
#include "third_party/skia/include/core/SkPath.h"
#include "third_party/skia/include/core/SkPathBuilder.h"
#include "third_party/skia/include/core/SkRect.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/compositor/layer.h"
#include "ui/gfx/canvas.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/view.h"

namespace zan {

namespace {

InsetRect ToInsetRect(const gfx::Rect& r) {
  return InsetRect{r.x(), r.y(), r.width(), r.height()};
}

gfx::Rect ToGfxRect(const InsetRect& r) {
  return gfx::Rect(r.x, r.y, r.w, r.h);
}

}  // namespace

class ZanCornerMaskView : public views::View {
  METADATA_HEADER(ZanCornerMaskView, views::View)

 public:
  explicit ZanCornerMaskView(InsetCorner corner) : corner_(corner) {
    SetPaintToLayer(ui::LAYER_TEXTURED);
    layer()->SetFillsBoundsOpaquely(false);
    SetCanProcessEventsWithinSubtree(false);
    SetVisible(false);
    GetViewAccessibility().SetIsInvisible(true);
  }
  ZanCornerMaskView(const ZanCornerMaskView&) = delete;
  ZanCornerMaskView& operator=(const ZanCornerMaskView&) = delete;
  ~ZanCornerMaskView() override = default;

  void UpdatePaintState(SkColor color,
                        const InsetRect& container_in_tile,
                        float radius) {
    if (color_ == color && container_in_tile_ == container_in_tile &&
        radius_ == radius) {
      return;
    }
    color_ = color;
    container_in_tile_ = container_in_tile;
    radius_ = radius;
    if (radius_ > 0.0f) {
      SchedulePaint();
    }
  }

  void SetColor(SkColor color) {
    if (color_ == color) {
      return;
    }
    color_ = color;
    if (GetVisible()) {
      SchedulePaint();
    }
  }

  void OnPaint(gfx::Canvas* canvas) override {
    const int w = width();
    const int h = height();
    if (w <= 0 || h <= 0 || radius_ <= 0.0f || container_in_tile_.empty() ||
        SkColorGetA(color_) != SK_AlphaOPAQUE) {
      return;
    }

    const bool is_rtl = base::i18n::IsRTL();
    const InsetRect paint_container =
        MirrorContainerInTileForPaint(w, container_in_tile_, is_rtl);
    const float effective_r = std::min(
        radius_,
        std::min(static_cast<float>(paint_container.w),
                 static_cast<float>(paint_container.h)) *
            0.5f);
    if (effective_r <= 0.0f) {
      return;
    }

    // Draw ONLY the outer corner spandrel (kWinding) with outer edges bled
    // outside the tile bounds. Zero path segments lie on the tile's inner
    // straight edges inside the webpage, eliminating fractional-DPI (150%)
    // half-pixel grey inner seams mathematically.
    const InsetCorner physical_corner =
        MirrorInsetCornerForPaint(corner_, is_rtl);
    const CornerSpandrelSpec sp = ComputeCornerSpandrelSpec(
        physical_corner, w, h, paint_container, effective_r);

    SkPathBuilder path;
    path.setFillType(SkPathFillType::kWinding);
    path.moveTo(sp.outer_x, sp.outer_y);
    path.lineTo(sp.pre_arc_x, sp.pre_arc_y);
    path.lineTo(sp.arc_start_x, sp.arc_start_y);
    path.arcTo(SkRect::MakeXYWH(sp.oval_x, sp.oval_y, sp.oval_size,
                                sp.oval_size),
               sp.start_angle_deg, sp.sweep_angle_deg,
               /*forceMoveTo=*/false);
    path.lineTo(sp.post_arc_x, sp.post_arc_y);
    path.close();

    cc::PaintFlags flags;
    flags.setAntiAlias(true);
    flags.setStyle(cc::PaintFlags::kFill_Style);
    flags.setColor(color_);
    canvas->DrawPath(path.detach(), flags);
  }

 private:
  InsetCorner corner_;
  SkColor color_ = SK_ColorTRANSPARENT;
  InsetRect container_in_tile_{};
  float radius_ = 0.0f;
};

BEGIN_METADATA(ZanCornerMaskView)
END_METADATA

ZanInsetCornerMasks::ZanInsetCornerMasks() = default;
ZanInsetCornerMasks::~ZanInsetCornerMasks() = default;

void ZanInsetCornerMasks::AttachToHost(views::View* host) {
  if (!host) {
    return;
  }
  for (size_t c = 0; c < kCornerCount; ++c) {
    tiles_[c] = host->AddChildView(
        std::make_unique<ZanCornerMaskView>(static_cast<InsetCorner>(c)));
  }
}

void ZanInsetCornerMasks::PopulateChildLayouts(
    const gfx::Rect& host_bounds,
    bool enabled,
    float visual_radius,
    bool active_visible,
    const gfx::Rect& active_bounds,
    views::ProposedLayout::ChildLayoutList* child_layouts) const {
  if (!child_layouts) {
    return;
  }

  const auto specs = ComputeCornerMaskTiles(
      ToInsetRect(host_bounds), ToInsetRect(active_bounds), visual_radius,
      enabled && active_visible);
  for (size_t c = 0; c < kCornerCount; ++c) {
    ZanCornerMaskView* tile = tiles_[c];
    if (!tile) {
      continue;
    }
    child_layouts->emplace_back(tile, specs[c].visible,
                                ToGfxRect(specs[c].bounds_in_host));
  }
}

void ZanInsetCornerMasks::SyncFromAppliedLayout(
    const views::ProposedLayout& layout,
    const views::View* active_container,
    bool enabled,
    float visual_radius,
    SkColor frame_color) {
  const views::ChildLayout* container_layout =
      active_container ? layout.GetLayoutFor(active_container) : nullptr;
  for (size_t c = 0; c < kCornerCount; ++c) {
    ZanCornerMaskView* tile = tiles_[c];
    if (!tile) {
      continue;
    }
    const views::ChildLayout* tile_layout = layout.GetLayoutFor(tile);
    if (!enabled || !container_layout || !container_layout->visible ||
        !tile_layout || !tile_layout->visible) {
      tile->UpdatePaintState(frame_color, InsetRect{}, 0.0f);
      continue;
    }
    const gfx::Rect& cb = container_layout->bounds;
    const gfx::Rect& tb = tile_layout->bounds;
    const InsetRect rel{cb.x() - tb.x(), cb.y() - tb.y(), cb.width(),
                        cb.height()};
    tile->UpdatePaintState(frame_color, rel, visual_radius);
  }
}

void ZanInsetCornerMasks::SetColor(SkColor frame_color) {
  for (size_t c = 0; c < kCornerCount; ++c) {
    if (tiles_[c]) {
      tiles_[c]->SetColor(frame_color);
    }
  }
}

void ZanInsetCornerMasks::Detach() {
  for (size_t c = 0; c < kCornerCount; ++c) {
    tiles_[c] = nullptr;
  }
}

}  // namespace zan
