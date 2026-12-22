#include "chrome/browser/ui/zan/zan_inset_corner_masks.h"

#include <algorithm>
#include <memory>
#include <string_view>
#include <utility>

#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/i18n/rtl.h"
#include "build/build_config.h"
#include "cc/paint/draw_looper.h"
#include "cc/paint/paint_canvas.h"
#include "cc/paint/paint_flags.h"
#include "cc/paint/paint_shader.h"
#include "third_party/skia/include/core/SkBlendMode.h"
#include "chrome/browser/ui/zan/zan_frame_theme_view.h"
#include "third_party/skia/include/core/SkClipOp.h"
#include "third_party/skia/include/core/SkPath.h"
#include "third_party/skia/include/core/SkPoint.h"
#include "third_party/skia/include/core/SkRRect.h"
#include "third_party/skia/include/core/SkRect.h"
#include "third_party/skia/include/core/SkTileMode.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/metadata/metadata_types.h"
#include "ui/compositor/layer.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/geometry/mask_filter_info.h"
#include "ui/gfx/geometry/rrect_f.h"
#include "ui/gfx/geometry/vector2d_f.h"
#include "ui/gfx/scoped_canvas.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/view.h"
#include "ui/views/view_class_properties.h"
#include "ui/views/view_utils.h"
#include "ui/views/widget/widget.h"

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

// The device pixel column a layer's origin lands on: ui::Layer rounds each
// layer's offset from its parent on its own (no pixel canvas on Windows), so
// it is the sum of the rounded offsets up the chain. Transforms are left out:
// the bar's slide is a whole pixel count at both ends.
int LayerOriginXPx(const ui::Layer* layer) {
  int px = 0;
  for (; layer && layer->parent(); layer = layer->parent()) {
    px += static_cast<int>(
        std::lround(layer->bounds().x() * layer->device_scale_factor()));
  }
  return px;
}

}  // namespace

class ZanCornerMaskView : public views::View {
  METADATA_HEADER(ZanCornerMaskView, views::View)

 public:
  // `fills_frame`: also paints the frame outside the card's rounded corner
  // (an Aura corner tile). `fades_out`: the shadow runs out linearly across the
  // piece's width, away from the card (a strip narrower than the shadow).
  explicit ZanCornerMaskView(bool fills_frame, bool fades_out = false)
      : fills_frame_(fills_frame), fades_out_(fades_out) {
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
    const bool height_changed = container_in_tile_.h != container_in_tile.h;
    color_ = color;
    container_in_tile_ = container_in_tile;
    radius_ = radius;
    ApplyTopShadowClip();
    SchedulePaint();
    if (height_changed && cutout_) {
      cutout_->OnCardContentChanged();
    }
    NotifyCardChanged();
  }

  void SetContentHidden(bool hidden) {
    if (content_hidden_ == hidden) {
      return;
    }
    content_hidden_ = hidden;
    SchedulePaint();
    if (cutout_) {
      cutout_->OnCardContentChanged();
    }
    NotifyCardChanged();
  }

  // Columns of this piece, in device pixels from its origin, that may be
  // painted. A bar piece that starts on a cut outside the bar is held to the
  // bar's own pixel edge with it.
  void SetPaintedColumnsPx(int first, int end) {
    if (first_px_ == first && end_px_ == end) {
      return;
    }
    first_px_ = first;
    end_px_ = end;
    SchedulePaint();
  }

  int top_shadow_clip() const { return top_shadow_clip_; }

  void SetTopShadowClip(int covered) {
    if (top_shadow_clip_ == covered) {
      return;
    }
    top_shadow_clip_ = covered;
    ApplyTopShadowClip();
    NotifyCardChanged();
  }

  void SetPreviewSuppressed(bool suppressed) {
    if (preview_suppressed_ == suppressed) {
      return;
    }
    preview_suppressed_ = suppressed;
    if (layer()) {
      layer()->SetOpacity(suppressed ? 0.0f : 1.0f);
    }
    if (cutout_) {
      cutout_->OnPreviewSuppressedChanged(suppressed);
    }
    if (on_preview_suppressed_changed_) {
      on_preview_suppressed_changed_.Run();
    }
  }
  bool preview_suppressed() const { return preview_suppressed_; }
  void set_on_preview_suppressed_changed(base::RepeatingClosure cb) {
    on_preview_suppressed_changed_ = std::move(cb);
  }

  bool content_hidden() const { return content_hidden_; }
  // The bar cutout that copies this tile, told when the page is hidden or
  // shown: neither moves the tile nor changes its visibility.
  void set_cutout(ZanBarCardCutout* cutout) { cutout_ = cutout; }
  // Run when the card this tile draws moves, changes colour, or is hidden or
  // shown, none of which need move the tile itself.
  void set_on_card_changed(base::RepeatingClosure on_card_changed) {
    on_card_changed_ = std::move(on_card_changed);
  }

  const InsetRect& container_in_tile() const { return container_in_tile_; }
  float radius() const { return radius_; }
  SkColor color() const { return color_; }

  void SetColor(SkColor color) {
    if (color_ == color) {
      return;
    }
    color_ = color;
    if (GetVisible()) {
      SchedulePaint();
    }
    NotifyCardChanged();
  }

  void SetFrameTheme(std::optional<FrameThemeSpec> theme) {
    if (theme_ == theme) {
      return;
    }
    theme_ = std::move(theme);
    has_painted_theme_ = false;
    if (GetVisible()) {
      SchedulePaint();
    }
    if (cutout_) {
      cutout_->OnCardContentChanged();
    }
  }

  const std::optional<FrameThemeSpec>& theme() const { return theme_; }

  void SchedulePaintIfTextured() {
    if (!GetVisible() || !theme_.has_value() || !theme_->IsTextured()) {
      return;
    }
    gfx::Point origin;
    gfx::Size win_size;
    GetViewWindowCoordinates(this, &origin, &win_size);
    if (!has_painted_theme_ || origin != last_paint_origin_ ||
        win_size != last_paint_window_size_) {
      SchedulePaint();
    }
  }

  void OnBoundsChanged(const gfx::Rect& /*previous_bounds*/) override {
    ApplyTopShadowClip();
    SchedulePaintIfTextured();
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
#if BUILDFLAG(IS_MAC)
    // The compositor clips the card with continuous corners on macOS
    // (multi_contents_view.cc ZanInsetCardCorners): cut and shadow that curve.
    const SkPath card_shape = gfx::ContinuousRRectPath(gfx::RRectF(card));
#endif

    // Everything is drawn outside the card, so the frame fill and the shadow
    // can never tint a web pixel. On Aura a single rounded-rect clip is
    // evaluated in the shader on both Skia GPU backends (full coverage range).
    // On macOS a concave clipPath(kDifference) is tessellated into 4x MSAA on
    // Graphite Metal (three grey levels) and leaks shadow onto the card's
    // corners; main card shadow pieces sit below ContentsContainerView so
    // CoreAnimation's native kCACornerCurveContinuous layer clips the interior
    // directly, while pieces above the card (ZanBarCardCutout) or behind a
    // translucent card punch out the interior with kDstOut inside a layer.
    const bool is_translucent = theme_.has_value() && theme_->IsTranslucent();
#if BUILDFLAG(IS_MAC)
    const bool punch_out_card = fills_frame_ || is_translucent;
#endif
    gfx::ScopedCanvas scoped(canvas);
    cc::PaintCanvas* sk_canvas = canvas->sk_canvas();
    if (end_px_ > first_px_) {
      const float scale = canvas->image_scale() > 0.0f ? canvas->image_scale()
                                                       : 1.0f;
      sk_canvas->clipRect(
          SkRect::MakeLTRB(static_cast<SkScalar>(first_px_) / scale, 0.0f,
                           static_cast<SkScalar>(end_px_) / scale,
                           static_cast<SkScalar>(h)),
          SkClipOp::kIntersect, /*do_anti_alias=*/false);
    }
#if BUILDFLAG(IS_MAC)
    if (punch_out_card) {
      cc::PaintFlags layer_flags;
      sk_canvas->saveLayer(
          SkRect::MakeWH(static_cast<SkScalar>(w), static_cast<SkScalar>(h)),
          layer_flags);
    }
#else
    sk_canvas->clipRRect(card, SkClipOp::kDifference, /*do_anti_alias=*/true);
#endif
    if (fills_frame_ && !is_translucent) {
      if (theme_.has_value() && theme_->IsTextured()) {
        gfx::Point origin;
        gfx::Size win_size;
        GetViewWindowCoordinates(this, &origin, &win_size);
        last_paint_origin_ = origin;
        last_paint_window_size_ = win_size;
        has_painted_theme_ = true;
        PaintZanFrameTheme(canvas, *theme_, origin, win_size, GetLocalBounds());
      } else {
        canvas->DrawColor(color_);
      }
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
#if BUILDFLAG(IS_MAC)
    sk_canvas->drawPath(card_shape, flags);
    if (punch_out_card) {
      cc::PaintFlags cut;
      cut.setAntiAlias(true);
      cut.setStyle(cc::PaintFlags::kFill_Style);
      cut.setColor(SK_ColorBLACK);
      cut.setBlendMode(SkBlendMode::kDstOut);
      sk_canvas->drawPath(card_shape, cut);
      sk_canvas->restore();
    }
#else
    sk_canvas->drawRRect(card, flags);
#endif

    if (fades_out_) {
      // Keep all of the shadow at the card's side of the piece and none of it
      // at the far side, so it ends without a step where the piece does.
      const bool card_on_right = card_rect.x >= w;
      const SkPoint ends[2] = {
          SkPoint::Make(0.0f, 0.0f),
          SkPoint::Make(static_cast<SkScalar>(w), 0.0f)};
      const SkColor4f keep[2] = {
          card_on_right ? SkColors::kTransparent : SkColors::kBlack,
          card_on_right ? SkColors::kBlack : SkColors::kTransparent};
      cc::PaintFlags fade;
      fade.setBlendMode(SkBlendMode::kDstIn);
      fade.setShader(cc::PaintShader::MakeLinearGradient(
          ends, keep, nullptr, 2, SkTileMode::kClamp));
      sk_canvas->drawRect(
          SkRect::MakeWH(static_cast<SkScalar>(w), static_cast<SkScalar>(h)),
          fade);
    }
  }

 private:
  void ApplyTopShadowClip() {
    if (!layer()) {
      return;
    }
    const int top = container_in_tile_.y + top_shadow_clip_ + kZanBarCutoutDrop;
    gfx::Rect clip;
    if (top_shadow_clip_ > 0 && top > 0) {
      clip = gfx::Rect(0, top, (std::max)(1, width()),
                       (std::max)(1, height() - top));
    }
    layer()->SetClipRect(clip);
  }

  void NotifyCardChanged() {
    if (on_card_changed_) {
      on_card_changed_.Run();
    }
  }

  const bool fills_frame_;
  const bool fades_out_;
  bool content_hidden_ = false;
  bool preview_suppressed_ = false;
  int top_shadow_clip_ = 0;
  // No limit while empty.
  int first_px_ = 0;
  int end_px_ = 0;
  raw_ptr<ZanBarCardCutout> cutout_ = nullptr;
  base::RepeatingClosure on_card_changed_;
  base::RepeatingClosure on_preview_suppressed_changed_;
  SkColor color_ = SK_ColorTRANSPARENT;
  std::optional<FrameThemeSpec> theme_;
  gfx::Point last_paint_origin_;
  gfx::Size last_paint_window_size_;
  bool has_painted_theme_ = false;
  InsetRect container_in_tile_{};
  float radius_ = 0.0f;
};

BEGIN_METADATA(ZanCornerMaskView)
END_METADATA

// The card's shadow in a strip that lies against the card's side but belongs
// to another view: the sidebar's resize strip, when the docked sidebar has
// claimed the frame gap and MultiContentsView has no gutter of its own there.
// A child of that strip, outside its layout. Where the card is, and whether
// it is drawn at all, is read from the card's own top-left tile. The strip is
// narrower than the shadow, so the shadow fades out across it.
class ZanCardSideShadowView : public ZanCornerMaskView,
                              public views::ViewObserver {
  METADATA_HEADER(ZanCardSideShadowView, ZanCornerMaskView)

 public:
  ZanCardSideShadowView()
      : ZanCornerMaskView(/*fills_frame=*/false, /*fades_out=*/true) {
    SetProperty(views::kViewIgnoredByLayoutKey, true);
  }
  ZanCardSideShadowView(const ZanCardSideShadowView&) = delete;
  ZanCardSideShadowView& operator=(const ZanCardSideShadowView&) = delete;
  ~ZanCardSideShadowView() override { Watch(nullptr); }

  // views::View:
  void AddedToWidget() override {
    if (parent() && !strip_observation_.IsObserving()) {
      strip_observation_.Observe(parent());
    }
    Place();
  }
  void RemovedFromWidget() override {
    strip_observation_.Reset();
    Watch(nullptr);
  }

  // views::ViewObserver:
  void OnViewBoundsChanged(views::View* /*observed_view*/) override {
    Place();
  }
  void OnViewVisibilityChanged(views::View* observed_view,
                               views::View* /*starting_view*/,
                               bool /*visible*/) override {
    if (observed_view == card_tile_) {
      Place();
    }
  }
  void OnViewIsDeleting(views::View* observed_view) override {
    if (strip_observation_.GetSource() == observed_view) {
      strip_observation_.Reset();
    }
    if (card_tile_ == observed_view) {
      // Told from View's own destructor: the tile's members are already gone,
      // so only the observer list is touched.
      card_tile_ = nullptr;
      observed_view->RemoveObserver(this);
      Place();
    }
  }

 private:
  void Watch(ZanCornerMaskView* card_tile) {
    if (card_tile_ == card_tile) {
      return;
    }
    if (card_tile_) {
      card_tile_->set_on_card_changed(base::RepeatingClosure());
      card_tile_->set_on_preview_suppressed_changed(base::RepeatingClosure());
      card_tile_->RemoveObserver(this);
    }
    card_tile_ = card_tile;
    if (card_tile_) {
      card_tile_->AddObserver(this);
      card_tile_->set_on_card_changed(base::BindRepeating(
          &ZanCardSideShadowView::Place, base::Unretained(this)));
      card_tile_->set_on_preview_suppressed_changed(base::BindRepeating(
          &ZanCardSideShadowView::SyncPreviewSuppressed,
          base::Unretained(this)));
      SyncPreviewSuppressed();
    }
  }

  void Place() {
    views::View* strip = parent();
    if (!card_tile_ && GetWidget()) {
      Watch(views::AsViewClass<ZanCornerMaskView>(
          GetWidget()->GetRootView()->GetViewByID(kZanInsetTopLeftTileViewId)));
    }
    gfx::Rect bounds;
    InsetRect card_in_piece{};
    float radius = 0.0f;
    const bool card_drawn = strip && card_tile_ && card_tile_->GetVisible() &&
                            !card_tile_->content_hidden() &&
                            card_tile_->parent();
    if (card_drawn) {
      const views::View* host = card_tile_->parent();
      const InsetRect& in_tile = card_tile_->container_in_tile();
      const gfx::Rect card = views::View::ConvertRectToTarget(
          host, strip,
          host->GetMirroredRect(gfx::Rect(card_tile_->x() + in_tile.x,
                                          card_tile_->y() + in_tile.y,
                                          in_tile.w, in_tile.h)));
      InsetRect visible_card = ToInsetRect(card);
      visible_card.y += card_tile_->top_shadow_clip();
      visible_card.h -= card_tile_->top_shadow_clip();
      const CornerMaskTileSpec spec = ComputeCardSideShadowPiece(
          InsetRect{0, 0, strip->width(), strip->height()}, visible_card,
          card_tile_->radius(), base::i18n::IsRTL());
      if (spec.visible) {
        bounds = ToGfxRect(spec.bounds_in_host);
        card_in_piece = spec.container_in_tile;
        radius = spec.radius;
      }
    }
    SetBoundsRect(bounds);
    UpdatePaintState(card_tile_ ? card_tile_->color() : SK_ColorTRANSPARENT,
                     card_in_piece, radius);
    SetVisible(radius > 0.0f);
    SyncPreviewSuppressed();
  }

  void SyncPreviewSuppressed() {
    if (layer()) {
      const bool suppressed = card_tile_ && card_tile_->preview_suppressed();
      layer()->SetOpacity(suppressed ? 0.0f : 1.0f);
    }
  }

  base::ScopedObservation<views::View, views::ViewObserver>
      strip_observation_{this};
  raw_ptr<ZanCornerMaskView> card_tile_ = nullptr;
};

BEGIN_METADATA(ZanCardSideShadowView)
END_METADATA

views::View* AddCardSideShadow(views::View* strip) {
  // Below the strip's own children: the resize bar is drawn over the shadow.
  return strip ? strip->AddChildViewAt(
                     std::make_unique<ZanCardSideShadowView>(), 0)
               : nullptr;
}

ZanInsetCornerMasks::ZanInsetCornerMasks() = default;
ZanInsetCornerMasks::~ZanInsetCornerMasks() = default;

void ZanInsetCornerMasks::AttachToHost(views::View* host,
                                       bool masks_corners) {
  if (!host) {
    return;
  }
  for (size_t i = 0; i < kPieceCount; ++i) {
    pieces_[i] = host->AddChildView(std::make_unique<ZanCornerMaskView>(
        /*fills_frame=*/masks_corners && i < kCornerCount));
  }
  pieces_[static_cast<size_t>(InsetCorner::kTopLeft)]->SetID(
      kZanInsetTopLeftTileViewId);
  pieces_[static_cast<size_t>(InsetCorner::kTopRight)]->SetID(
      kZanInsetTopRightTileViewId);
}

void ZanInsetCornerMasks::SetEmptyViews(views::View* empty_canvas,
                                        views::View* empty_ntp_host) {
  empty_canvas_observation_.Reset();
  empty_ntp_observation_.Reset();
  if (empty_canvas) {
    empty_canvas_observation_.Observe(empty_canvas);
  }
  if (empty_ntp_host) {
    empty_ntp_observation_.Observe(empty_ntp_host);
  }
  RefreshContentHidden();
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
  RefreshContentHidden();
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

void ZanInsetCornerMasks::SetFrameTheme(std::optional<FrameThemeSpec> theme) {
  for (size_t i = 0; i < kPieceCount; ++i) {
    if (pieces_[i]) {
      pieces_[i]->SetFrameTheme(theme);
    }
  }
}

void ZanInsetCornerMasks::SchedulePaintIfTextured() {
  for (size_t i = 0; i < kPieceCount; ++i) {
    if (pieces_[i]) {
      pieces_[i]->SchedulePaintIfTextured();
    }
  }
}

void ZanInsetCornerMasks::OnViewVisibilityChanged(
    views::View* /*observed_view*/,
    views::View* /*starting_view*/,
    bool /*visible*/) {
  RefreshContentHidden();
}

void ZanInsetCornerMasks::OnViewIsDeleting(views::View* observed_view) {
  if (web_view_observation_.GetSource() == observed_view) {
    web_view_observation_.Reset();
  }
  if (empty_canvas_observation_.GetSource() == observed_view) {
    empty_canvas_observation_.Reset();
  }
  if (empty_ntp_observation_.GetSource() == observed_view) {
    empty_ntp_observation_.Reset();
  }
  RefreshContentHidden();
}

void ZanInsetCornerMasks::RefreshContentHidden() {
  views::View* web_view = web_view_observation_.GetSource();
  views::View* empty_canvas = empty_canvas_observation_.GetSource();
  views::View* empty_ntp = empty_ntp_observation_.GetSource();
  SetContentHidden(!ShouldInsetCornerMasksPaintCard(
      !web_view || web_view->GetVisible(),
      empty_canvas && empty_canvas->GetVisible(),
      empty_ntp && empty_ntp->GetVisible()));
}

void ZanInsetCornerMasks::SetContentHidden(bool hidden) {
  for (size_t i = 0; i < kPieceCount; ++i) {
    if (pieces_[i]) {
      pieces_[i]->SetContentHidden(hidden);
    }
  }
}

void ZanInsetCornerMasks::SetPreviewSuppressed(bool suppressed) {
  for (ZanCornerMaskView* piece : pieces_) {
    if (piece) {
      piece->SetPreviewSuppressed(suppressed);
    }
  }
}

void ZanInsetCornerMasks::Detach() {
  web_view_observation_.Reset();
  empty_canvas_observation_.Reset();
  empty_ntp_observation_.Reset();
  for (size_t i = 0; i < kPieceCount; ++i) {
    pieces_[i] = nullptr;
  }
}

// Clip the original card shadow (and the sidebar resize strip's side shadow)
// down to the bar's bottom edge whenever a bar covers the card's top.
static void ClipCardShadow(views::View* tile, int covered) {
  if (!tile || !tile->parent()) {
    return;
  }
  for (views::View* sibling : tile->parent()->children()) {
    if (auto* piece = views::AsViewClass<ZanCornerMaskView>(sibling)) {
      piece->SetTopShadowClip(covered);
    }
  }
}

ZanBarCardCutout::ZanBarCardCutout() = default;

ZanBarCardCutout::~ZanBarCardCutout() {
  if (bar_) {
    bar_->RemoveObserver(this);
  }
  Watch(nullptr, nullptr);
}

void ZanBarCardCutout::AttachToBar(views::View* bar) {
  if (!bar || bar_) {
    return;
  }
  bar_ = bar;
  bar_->AddObserver(this);
  for (size_t i = 0; i < kPieceCount; ++i) {
    pieces_[i] = bar->AddChildView(
        std::make_unique<ZanCornerMaskView>(/*fills_frame=*/i < 2));
  }
}

void ZanBarCardCutout::Sync(SkColor frame_color,
                            std::optional<FrameThemeSpec> theme) {
  if (!bar_) {
    return;
  }
  color_ = frame_color;
  theme_ = std::move(theme);
  views::Widget* widget = bar_->GetWidget();
  views::View* root = widget ? widget->GetRootView() : nullptr;
  Watch(root ? root->GetViewByID(kZanInsetTopLeftTileViewId) : nullptr,
        root ? root->GetViewByID(kZanInsetTopRightTileViewId) : nullptr);
  Place();
}

void ZanBarCardCutout::OnViewBoundsChanged(
    views::View* /*observed_view*/) {
  if (bar_ && bar_->GetVisible()) {
    Place();
  }
}

void ZanBarCardCutout::OnViewVisibilityChanged(
    views::View* observed_view,
    views::View* /*starting_view*/,
    bool /*visible*/) {
  if (bar_ && (observed_view == bar_ || bar_->GetVisible())) {
    Place();
  }
}

void ZanBarCardCutout::OnViewLayerBoundsSet(views::View* /*observed_view*/) {
  if (bar_ && bar_->GetVisible()) {
    Place();
  }
}

void ZanBarCardCutout::OnCardContentChanged() {
  if (bar_ && bar_->GetVisible()) {
    Place();
  }
}

void ZanBarCardCutout::OnPreviewSuppressedChanged(bool suppressed) {
  const float opacity = suppressed ? 0.0f : 1.0f;
  for (ZanCornerMaskView* piece : pieces_) {
    if (piece && piece->layer()) {
      piece->layer()->SetOpacity(opacity);
    }
  }
}

void ZanBarCardCutout::OnViewRemovedFromWidget(views::View* observed_view) {
  if (observed_view == bar_ || observed_view == card_tiles_[0]) {
    ClipCardShadow(card_tiles_[0], 0);
  }
}

void ZanBarCardCutout::OnViewIsDeleting(views::View* observed_view) {
  if (observed_view == bar_) {
    bar_ = nullptr;
    Watch(nullptr, nullptr);
    return;
  }
  for (auto& card_tile : card_tiles_) {
    if (card_tile == observed_view) {
      card_tile = nullptr;
      observed_view->RemoveObserver(this);
    }
  }
  Place();
}

void ZanBarCardCutout::Watch(views::View* top_left, views::View* top_right) {
  const std::array<views::View*, kCardTileCount> next{top_left, top_right};
  for (size_t i = 0; i < kCardTileCount; ++i) {
    views::View* const prev = card_tiles_[i];
    if (prev == next[i]) {
      continue;
    }
    card_tiles_[i] = next[i];
    if (prev) {
      if (i == 0) {
        ClipCardShadow(prev, 0);
      }
      prev->RemoveObserver(this);
      if (auto* tile = views::AsViewClass<ZanCornerMaskView>(prev)) {
        tile->set_cutout(nullptr);
      }
    }
    if (next[i]) {
      next[i]->AddObserver(this);
      if (auto* tile = views::AsViewClass<ZanCornerMaskView>(next[i])) {
        tile->set_cutout(this);
      }
    }
  }
}

void ZanBarCardCutout::Place() {
  if (!bar_) {
    return;
  }
  std::array<CornerMaskTileSpec, kPieceCount> specs{};
  // The top-left tile alone gives the whole card rect; the top-right one is
  // watched because it is the one that moves when only the card's width does.
  ZanCornerMaskView* card_tile =
      views::AsViewClass<ZanCornerMaskView>(card_tiles_[0].get());
  const bool card_drawn = card_tile && card_tile->GetVisible() &&
                          !card_tile->content_hidden() &&
                          card_tile->parent() && bar_->parent();
  gfx::Rect bar;
  gfx::Rect card;
  int card_left_in_tile = 0;
  if (card_drawn) {
    const views::View* host = card_tile->parent();
    const InsetRect& in_tile = card_tile->container_in_tile();
    const gfx::Rect card_in_host = host->GetMirroredRect(
        gfx::Rect(card_tile->x() + in_tile.x, card_tile->y() + in_tile.y,
                  in_tile.w, in_tile.h));
    card_left_in_tile = card_in_host.x() - card_tile->GetMirroredBounds().x();
    card = views::View::ConvertRectToTarget(host, bar_->parent(), card_in_host);
    bar = bar_->GetMirroredBounds();
    specs = ComputeBarCutoutPieces(ToInsetRect(bar), ToInsetRect(card),
                                   card_tile->radius(), base::i18n::IsRTL(),
                                   /*enabled=*/true);
  }
  const bool covered =
      card_drawn && bar_->GetVisible() && bar.Intersects(card);
  ClipCardShadow(card_tile, covered ? bar.bottom() - card.y() : 0);
  const std::optional<FrameThemeSpec> effective_theme =
      theme_.has_value()
          ? theme_
          : (card_tile ? card_tile->theme() : std::nullopt);
  for (size_t i = 0; i < kPieceCount; ++i) {
    ZanCornerMaskView* piece = pieces_[i];
    piece->SetBoundsRect(ToGfxRect(specs[i].bounds_in_host));
    piece->UpdatePaintState(color_, specs[i].container_in_tile,
                            specs[i].radius);
    piece->SetFrameTheme(effective_theme);
    piece->SetVisible(specs[i].visible);
    if (piece->layer()) {
      piece->layer()->SetOpacity(
          (card_tile && card_tile->preview_suppressed()) ? 0.0f : 1.0f);
    }
    piece->SchedulePaintIfTextured();
  }

  // Pin every piece to the card's pixel frame (see BarPieceOriginPx).
  const ui::Layer* bar_layer = bar_->layer();
  const ui::Layer* card_layer = card_drawn ? card_tile->layer() : nullptr;
  if (!bar_layer || !card_layer) {
    return;
  }
  const float scale = bar_layer->device_scale_factor();
  if (scale <= 0.0f) {
    return;
  }
  const int card_left_px =
      LayerOriginXPx(card_layer) +
      static_cast<int>(std::lround(card_left_in_tile * scale));
  const int bar_px = LayerOriginXPx(bar_layer);
  const int card_x_in_bar = card.x() - bar.x();
  const int bar_width_px = static_cast<int>(std::lround(bar.width() * scale));
  for (ZanCornerMaskView* piece : pieces_) {
    if (!piece->GetVisible() || !piece->layer()) {
      continue;
    }
    const int x = piece->GetMirroredBounds().x();
    const int y = piece->y();
    const int origin_px =
        BarPieceOriginPx(card_left_px, bar_px, x - card_x_in_bar, scale);
    piece->layer()->SetSubpixelPositionOffset(gfx::Vector2dF(
        SubpixelOffsetForPx(x, origin_px, scale),
        SubpixelOffsetForPx(y, static_cast<int>(std::lround(y * scale)),
                            scale)));
    // A piece that starts or ends on a cut outside the bar (floating sidebar
    // over the card) paints only the bar's own pixel columns.
    if (x < 0 || x + piece->width() > bar.width()) {
      piece->SetPaintedColumnsPx(std::max(0, -origin_px),
                                 bar_width_px - origin_px);
    } else {
      piece->SetPaintedColumnsPx(0, 0);
    }
  }
}

}  // namespace zan
