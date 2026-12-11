#include "chrome/browser/ui/zan/zan_inset_corner_masks.h"

#include <algorithm>
#include <memory>
#include <string_view>

#include "base/i18n/rtl.h"
#include "cc/paint/draw_looper.h"
#include "cc/paint/paint_canvas.h"
#include "cc/paint/paint_flags.h"
#include "third_party/skia/include/core/SkClipOp.h"
#include "third_party/skia/include/core/SkPoint.h"
#include "third_party/skia/include/core/SkRRect.h"
#include "third_party/skia/include/core/SkRect.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/metadata/metadata_types.h"
#include "ui/compositor/layer.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/scoped_canvas.h"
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

SkColor CardShadowColorForFrame(SkColor frame_color) {
  return SkColorSetA(
      SK_ColorBLACK,
      CardShadowAlphaForFrame(SkColorGetR(frame_color),
                              SkColorGetG(frame_color),
                              SkColorGetB(frame_color)));
}

// zan_inset_corners cannot depend on //chrome/browser/ui/views/frame, so the
// pane's web view is found by its metadata class name.
views::View* FindContentsWebView(const views::View* container) {
  if (!container) {
    return nullptr;
  }
  for (views::View* child : container->children()) {
    if (child->GetClassMetaData()->type_name() ==
        std::string_view("ContentsWebView")) {
      return child;
    }
  }
  return nullptr;
}

}  // namespace

class ZanCornerMaskView : public views::View {
  METADATA_HEADER(ZanCornerMaskView, views::View)

 public:
  explicit ZanCornerMaskView(bool fills_frame) : fills_frame_(fills_frame) {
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
    SchedulePaint();
  }

  void SetContentHidden(bool hidden) {
    if (content_hidden_ == hidden) {
      return;
    }
    content_hidden_ = hidden;
    SchedulePaint();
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
    if (content_hidden_ || w <= 0 || h <= 0 || radius_ <= 0.0f ||
        container_in_tile_.empty() || SkColorGetA(color_) != SK_AlphaOPAQUE) {
      return;
    }

    const InsetRect card_rect = MirrorContainerInTileForPaint(
        w, container_in_tile_, base::i18n::IsRTL());
    const float radius = std::min(
        radius_, std::min(static_cast<float>(card_rect.w),
                          static_cast<float>(card_rect.h)) *
                     0.5f);
    if (radius <= 0.0f) {
      return;
    }
    const InsetCardEdges edges =
        SnapCardToDevicePixels(card_rect, canvas->image_scale());
    const SkRRect card = SkRRect::MakeRectXY(
        SkRect::MakeLTRB(edges.left, edges.top, edges.right, edges.bottom),
        radius, radius);

    // Everything is drawn outside the card, so the frame fill and the shadow
    // can never tint a web pixel. A single rounded-rect clip is evaluated in
    // the shader on both Skia GPU backends (full coverage range); a concave
    // path would be tessellated into 4x MSAA on Graphite, three grey levels.
    gfx::ScopedCanvas scoped(canvas);
    cc::PaintCanvas* sk_canvas = canvas->sk_canvas();
    sk_canvas->clipRRect(card, SkClipOp::kDifference, /*do_anti_alias=*/true);
    if (fills_frame_) {
      canvas->DrawColor(color_);
    }

    // A looper with only the shadow layer: the card shape itself is not drawn.
    cc::DrawLooperBuilder looper;
    looper.AddShadow(
        SkPoint::Make(0.0f, static_cast<SkScalar>(kZanCardShadowOffsetY)),
        kZanCardShadowSigma,
        SkColor4f::FromColor(CardShadowColorForFrame(color_)),
        cc::DrawLooper::kOverrideAlphaFlag);
    cc::PaintFlags flags;
    flags.setAntiAlias(true);
    flags.setStyle(cc::PaintFlags::kFill_Style);
    flags.setColor(SK_ColorBLACK);
    flags.setLooper(looper.Detach());
    sk_canvas->drawRRect(card, flags);
  }

 private:
  const bool fills_frame_;
  bool content_hidden_ = false;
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
  for (size_t i = 0; i < kPieceCount; ++i) {
    pieces_[i] = host->AddChildView(
        std::make_unique<ZanCornerMaskView>(/*fills_frame=*/i < kCornerCount));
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

  const InsetFramePieces specs = ComputeInsetFramePieces(
      ToInsetRect(host_bounds), ToInsetRect(active_bounds), visual_radius,
      enabled && active_visible, base::i18n::IsRTL());
  for (size_t i = 0; i < kPieceCount; ++i) {
    ZanCornerMaskView* piece = pieces_[i];
    if (!piece) {
      continue;
    }
    const CornerMaskTileSpec& spec =
        i < kCornerCount ? specs.corners[i] : specs.strips[i - kCornerCount];
    child_layouts->emplace_back(piece, spec.visible,
                                ToGfxRect(spec.bounds_in_host));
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
  views::View* web_view = FindContentsWebView(active_container);
  if (web_view_observation_.GetSource() != web_view) {
    web_view_observation_.Reset();
    if (web_view) {
      web_view_observation_.Observe(web_view);
    }
  }
  SetContentHidden(web_view && !web_view->GetVisible());
  for (size_t i = 0; i < kPieceCount; ++i) {
    ZanCornerMaskView* piece = pieces_[i];
    if (!piece) {
      continue;
    }
    const views::ChildLayout* piece_layout = layout.GetLayoutFor(piece);
    if (!enabled || !container_layout || !container_layout->visible ||
        !piece_layout || !piece_layout->visible) {
      piece->UpdatePaintState(frame_color, InsetRect{}, 0.0f);
      continue;
    }
    const gfx::Rect& cb = container_layout->bounds;
    const gfx::Rect& pb = piece_layout->bounds;
    const InsetRect rel{cb.x() - pb.x(), cb.y() - pb.y(), cb.width(),
                        cb.height()};
    piece->UpdatePaintState(frame_color, rel, visual_radius);
  }
}

void ZanInsetCornerMasks::SetColor(SkColor frame_color) {
  for (size_t i = 0; i < kPieceCount; ++i) {
    if (pieces_[i]) {
      pieces_[i]->SetColor(frame_color);
    }
  }
}

void ZanInsetCornerMasks::OnViewVisibilityChanged(
    views::View* observed_view,
    views::View* /*starting_view*/,
    bool /*visible*/) {
  SetContentHidden(!observed_view->GetVisible());
}

void ZanInsetCornerMasks::OnViewIsDeleting(views::View* /*observed_view*/) {
  web_view_observation_.Reset();
  SetContentHidden(false);
}

void ZanInsetCornerMasks::SetContentHidden(bool hidden) {
  for (size_t i = 0; i < kPieceCount; ++i) {
    if (pieces_[i]) {
      pieces_[i]->SetContentHidden(hidden);
    }
  }
}

void ZanInsetCornerMasks::Detach() {
  web_view_observation_.Reset();
  for (size_t i = 0; i < kPieceCount; ++i) {
    pieces_[i] = nullptr;
  }
}

}  // namespace zan
