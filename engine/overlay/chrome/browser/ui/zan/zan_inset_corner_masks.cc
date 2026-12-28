#include "chrome/browser/ui/zan/zan_inset_corner_masks.h"

#include "chrome/browser/ui/zan/zan_sidebar_resize_grip.h"

#include <algorithm>
#include <cstdint>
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
#include "ui/gfx/geometry/transform.h"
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
    color_ = color;
    container_in_tile_ = container_in_tile;
    radius_ = radius;
    SchedulePaint();
    NotifyCardChanged();
  }

  void SetContentHidden(bool hidden) {
    if (content_hidden_ == hidden) {
      return;
    }
    content_hidden_ = hidden;
    SchedulePaint();
    NotifyCardChanged();
  }

  void SetPreviewSuppressed(bool suppressed) {
    if (preview_suppressed_ == suppressed) {
      return;
    }
    preview_suppressed_ = suppressed;
    SyncLayerOpacity();
    if (on_suppressed_changed_) {
      on_suppressed_changed_.Run();
    }
  }
  void SetCurtainSuppressed(bool suppressed) {
    if (curtain_suppressed_ == suppressed) {
      return;
    }
    curtain_suppressed_ = suppressed;
    SyncLayerOpacity();
    if (on_suppressed_changed_) {
      on_suppressed_changed_.Run();
    }
  }
  bool preview_suppressed() const { return preview_suppressed_; }
  bool curtain_suppressed() const { return curtain_suppressed_; }
  void set_on_suppressed_changed(base::RepeatingClosure cb) {
    on_suppressed_changed_ = std::move(cb);
  }

  bool content_hidden() const { return content_hidden_; }
  // Run when the card this tile draws moves, changes colour, or is hidden or
  // shown, none of which need move the tile itself.
  void set_on_card_changed(base::RepeatingClosure on_card_changed) {
    on_card_changed_ = std::move(on_card_changed);
  }

  // The Split View pane this piece is the shadow of (only ever compared).
  void set_split_pane(const views::View* pane) {
    split_pane_ = reinterpret_cast<uintptr_t>(pane);
  }
  bool IsShadowOf(const views::View* pane) const {
    return pane && split_pane_ == reinterpret_cast<uintptr_t>(pane);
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
    // directly, while pieces behind a translucent card punch out the interior
    // with kDstOut inside a layer.
    const bool is_translucent = theme_.has_value() && theme_->IsTranslucent();
#if BUILDFLAG(IS_MAC)
    const bool punch_out_card = fills_frame_ || is_translucent;
#endif
    gfx::ScopedCanvas scoped(canvas);
    cc::PaintCanvas* sk_canvas = canvas->sk_canvas();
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
      // Keep full natural shadow weight next to the card and roll off smoothly
      // to 0 at the far edge (1 - (1 - u)^3), avoiding both a weakened shadow
      // and a hard vertical cut where the narrow strip meets the sidebar.
      const bool card_on_right = card_rect.x >= w;
      const SkPoint ends[2] = {
          SkPoint::Make(0.0f, 0.0f),
          SkPoint::Make(static_cast<SkScalar>(w), 0.0f)};
      const CardSideShadowFadeStops stops =
          ComputeCardSideShadowFadeStops(card_on_right);
      std::array<SkColor4f, kCardSideShadowFadeStopCount> keep{};
      for (size_t i = 0; i < kCardSideShadowFadeStopCount; ++i) {
        const uint8_t alpha =
            static_cast<uint8_t>(std::lround(stops.alphas[i] * 255.0f));
        keep[i] = SkColor4f::FromColor(SkColorSetA(SK_ColorBLACK, alpha));
      }
      cc::PaintFlags fade;
      fade.setBlendMode(SkBlendMode::kDstIn);
      fade.setShader(cc::PaintShader::MakeLinearGradient(
          ends, keep.data(), stops.positions.data(),
          static_cast<int>(kCardSideShadowFadeStopCount), SkTileMode::kClamp));
      sk_canvas->drawRect(
          SkRect::MakeWH(static_cast<SkScalar>(w), static_cast<SkScalar>(h)),
          fade);
    }
  }

 private:
  void SyncLayerOpacity() {
    if (layer()) {
      layer()->SetOpacity((preview_suppressed_ || curtain_suppressed_) ? 0.0f
                                                                       : 1.0f);
    }
  }

  void NotifyCardChanged() {
    if (on_card_changed_) {
      on_card_changed_.Run();
    }
  }

  const bool fills_frame_;
  const bool fades_out_;
  uintptr_t split_pane_ = 0;
  bool content_hidden_ = false;
  bool preview_suppressed_ = false;
  bool curtain_suppressed_ = false;
  base::RepeatingClosure on_card_changed_;
  base::RepeatingClosure on_suppressed_changed_;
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
// it is drawn at all, is read from the card's own top-left tile; in a Split
// View the card is the pane that lies against the strip. The strip is narrower
// than the shadow, so the shadow fades out across it.
class ZanCardSideShadowView : public ZanCornerMaskView,
                              public views::ViewObserver {
  METADATA_HEADER(ZanCardSideShadowView, ZanCornerMaskView)

 public:
  ZanCardSideShadowView()
      : ZanCornerMaskView(/*fills_frame=*/false, /*fades_out=*/true) {
    SetID(kZanCardSideShadowViewId);
    SetProperty(views::kViewIgnoredByLayoutKey, true);
  }
  ZanCardSideShadowView(const ZanCardSideShadowView&) = delete;
  ZanCardSideShadowView& operator=(const ZanCardSideShadowView&) = delete;
  ~ZanCardSideShadowView() override { UnwatchAll(); }

  void SetShadowOpacity(float opacity) {
    opacity_ = opacity;
    SyncSuppressed();
  }

  // Moves the shadow with the Split View pane it belongs to (`pane` is slid by
  // its layer). Another pane's slide leaves it alone.
  void SetPaneTransform(const views::View* pane,
                        const gfx::Transform& transform) {
    if (layer() && card_tile_ && card_tile_->IsShadowOf(pane)) {
      layer()->SetTransform(transform);
      pane_moved_ = !transform.IsIdentity();
    }
  }

  // views::View:
  void AddedToWidget() override {
    if (parent() && !strip_observation_.IsObserving()) {
      strip_observation_.Observe(parent());
    }
    if (parent() && parent()->parent() &&
        !strip_parent_observation_.IsObserving()) {
      strip_parent_observation_.Observe(parent()->parent());
    }
    Place();
  }
  void RemovedFromWidget() override {
    strip_observation_.Reset();
    strip_bg_observation_.Reset();
    strip_parent_observation_.Reset();
    UnwatchAll();
  }

  // views::ViewObserver:
  void OnViewBoundsChanged(views::View* /*observed_view*/) override {
    Place();
  }
  void OnViewVisibilityChanged(views::View* observed_view,
                               views::View* /*starting_view*/,
                               bool /*visible*/) override {
    if (observed_view == parent() ||
        std::ranges::contains(card_tiles_, observed_view)) {
      Place();
    }
  }
  void OnViewIsDeleting(views::View* observed_view) override {
    if (strip_observation_.GetSource() == observed_view) {
      strip_observation_.Reset();
    }
    if (strip_bg_observation_.GetSource() == observed_view) {
      strip_bg_observation_.Reset();
    }
    if (strip_parent_observation_.GetSource() == observed_view) {
      strip_parent_observation_.Reset();
    }
    if (host_observation_.GetSource() == observed_view) {
      host_observation_.Reset();
    }
    for (auto& tile : card_tiles_) {
      if (tile != observed_view) {
        continue;
      }
      // Told from View's own destructor: the tile's members are already gone,
      // so only the observer list is touched.
      if (card_tile_ == tile) {
        card_tile_ = nullptr;
      }
      tile = nullptr;
      observed_view->RemoveObserver(this);
      Place();
      return;
    }
  }

 private:
  void Watch(size_t slot, ZanCornerMaskView* tile) {
    if (!tile) {
      return;
    }
    card_tiles_[slot] = tile;
    tile->AddObserver(this);
    tile->set_on_card_changed(base::BindRepeating(
        &ZanCardSideShadowView::Place, base::Unretained(this)));
    tile->set_on_suppressed_changed(base::BindRepeating(
        &ZanCardSideShadowView::SyncSuppressed,
        base::Unretained(this)));
  }

  void UnwatchAll() {
    host_observation_.Reset();
    card_tile_ = nullptr;
    for (auto& tile : card_tiles_) {
      if (tile) {
        tile->set_on_card_changed(base::RepeatingClosure());
        tile->set_on_suppressed_changed(base::RepeatingClosure());
        tile->RemoveObserver(this);
        tile = nullptr;
      }
    }
  }

  // The single card's tile, then its siblings, the two Split View panes'.
  void WatchCards() {
    UnwatchAll();
    Watch(0, views::AsViewClass<ZanCornerMaskView>(
                 GetWidget()->GetRootView()->GetViewByID(
                     kZanInsetTopLeftTileViewId)));
    if (!card_tiles_[0] || !card_tiles_[0]->parent()) {
      return;
    }
    size_t slot = 1;
    for (views::View* child : card_tiles_[0]->parent()->children()) {
      if (slot < card_tiles_.size() &&
          child->GetID() == kZanSplitTopLeftTileViewId) {
        Watch(slot++, views::AsViewClass<ZanCornerMaskView>(child));
      }
    }
  }

  void Follow(ZanCornerMaskView* tile) {
    if (card_tile_ == tile) {
      return;
    }
    card_tile_ = tile;
    if (pane_moved_ && layer()) {
      layer()->SetTransform(gfx::Transform());
    }
    pane_moved_ = false;
  }

  void Place() {
    views::View* strip = parent();
    if (strip && strip->parent() &&
        strip_parent_observation_.GetSource() != strip->parent()) {
      strip_parent_observation_.Reset();
      strip_parent_observation_.Observe(strip->parent());
    }
    if (!card_tiles_[0] && GetWidget()) {
      WatchCards();
    }
    if (card_tiles_[0] && card_tiles_[0]->parent() &&
        host_observation_.GetSource() != card_tiles_[0]->parent()) {
      host_observation_.Reset();
      host_observation_.Observe(card_tiles_[0]->parent());
    }
    views::View* strip_bg =
        strip ? strip->GetViewByID(kZanSidebarResizeStripBgViewId) : nullptr;
    if (strip_bg_observation_.GetSource() != strip_bg) {
      strip_bg_observation_.Reset();
      if (strip_bg) {
        strip_bg_observation_.Observe(strip_bg);
      }
    }
    const int max_piece_w =
        (strip && strip_bg && strip_bg->width() > 0 &&
         strip_bg->width() < strip->width())
            ? strip_bg->width()
            : 0;
    gfx::Rect bounds;
    InsetRect card_in_piece{};
    float radius = 0.0f;
    ZanCornerMaskView* followed = card_tiles_[0];
    for (ZanCornerMaskView* tile : card_tiles_) {
      if (!strip || !tile || !tile->GetVisible() || tile->content_hidden() ||
          !tile->parent()) {
        continue;
      }
      const views::View* host = tile->parent();
      const InsetRect& in_tile = tile->container_in_tile();
      const gfx::Rect card = views::View::ConvertRectToTarget(
          host, strip,
          host->GetMirroredRect(gfx::Rect(tile->x() + in_tile.x,
                                          tile->y() + in_tile.y, in_tile.w,
                                          in_tile.h)));
      const CornerMaskTileSpec spec = ComputeCardSideShadowPiece(
          InsetRect{0, 0, strip->width(), strip->height()}, ToInsetRect(card),
          tile->radius(), base::i18n::IsRTL(), max_piece_w);
      if (spec.visible) {
        followed = tile;
        bounds = ToGfxRect(spec.bounds_in_host);
        card_in_piece = spec.container_in_tile;
        radius = spec.radius;
        break;
      }
    }
    Follow(followed);
    SetBoundsRect(bounds);
    UpdatePaintState(card_tile_ ? card_tile_->color() : SK_ColorTRANSPARENT,
                     card_in_piece, radius);
    SetVisible(radius > 0.0f);
    SyncSuppressed();
  }

  void SyncSuppressed() {
    if (layer()) {
      // The Windows compact curtain moves this shadow itself beside a single
      // card, and hides a cut Split View pane's shadow whole.
      const bool suppressed =
          card_tile_ && (card_tile_->preview_suppressed() ||
                         (card_tile_ != card_tiles_[0] &&
                          card_tile_->curtain_suppressed()));
      layer()->SetOpacity(suppressed ? 0.0f : opacity_);
    }
  }

  base::ScopedObservation<views::View, views::ViewObserver>
      strip_observation_{this};
  base::ScopedObservation<views::View, views::ViewObserver>
      strip_bg_observation_{this};
  base::ScopedObservation<views::View, views::ViewObserver>
      strip_parent_observation_{this};
  base::ScopedObservation<views::View, views::ViewObserver>
      host_observation_{this};
  // Every card that may lie against the strip, and the one that does.
  std::array<raw_ptr<ZanCornerMaskView>, 3> card_tiles_{};
  raw_ptr<ZanCornerMaskView> card_tile_ = nullptr;
  bool pane_moved_ = false;
  float opacity_ = 1.0f;
};

BEGIN_METADATA(ZanCardSideShadowView)
END_METADATA

void SetSplitPaneShadowHidden(const views::View* pane, bool hidden) {
  if (!pane || !pane->parent()) {
    return;
  }
  for (views::View* child : pane->parent()->children()) {
    auto* piece = views::AsViewClass<ZanCornerMaskView>(child);
    if (piece && piece->IsShadowOf(pane)) {
      piece->SetPreviewSuppressed(hidden);
    }
  }
}

void SetSplitPaneShadowTransform(const views::View* pane,
                                 const gfx::Transform& transform) {
  if (!pane || !pane->parent()) {
    return;
  }
  views::Widget* widget = nullptr;
  for (views::View* child : pane->parent()->children()) {
    widget = child->GetWidget();
    auto* piece = views::AsViewClass<ZanCornerMaskView>(child);
    if (piece && piece->IsShadowOf(pane) && piece->layer()) {
      piece->layer()->SetTransform(transform);
    }
  }
  if (!widget) {
    return;
  }
  if (auto* side = views::AsViewClass<ZanCardSideShadowView>(
          widget->GetRootView()->GetViewByID(kZanCardSideShadowViewId))) {
    side->SetPaneTransform(pane, transform);
  }
}

void SetCardSideShadowOpacity(views::View* shadow, float opacity) {
  if (auto* view = views::AsViewClass<ZanCardSideShadowView>(shadow)) {
    view->SetShadowOpacity(opacity);
  }
}

views::View* AddCardSideShadow(views::View* strip) {
  // Below the strip's own children: the resize bar is drawn over the shadow.
  return strip ? strip->AddChildViewAt(
                     std::make_unique<ZanCardSideShadowView>(), 0)
               : nullptr;
}

ZanInsetCornerMasks::ZanInsetCornerMasks() = default;
ZanInsetCornerMasks::~ZanInsetCornerMasks() = default;

void ZanInsetCornerMasks::AttachToHost(views::View* host,
                                       bool masks_corners,
                                       bool is_split_pane) {
  if (!host) {
    return;
  }
  for (size_t i = 0; i < kPieceCount; ++i) {
    pieces_[i] = host->AddChildView(std::make_unique<ZanCornerMaskView>(
        /*fills_frame=*/masks_corners && i < kCornerCount));
  }
  is_split_pane_ = is_split_pane;
  if (is_split_pane) {
    pieces_[static_cast<size_t>(InsetCorner::kTopLeft)]->SetID(
        kZanSplitTopLeftTileViewId);
    return;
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
    if (is_split_pane_) {
      piece->set_split_pane(active_container);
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

void ZanInsetCornerMasks::SetCurtainSuppressed(bool suppressed) {
  for (ZanCornerMaskView* piece : pieces_) {
    if (piece) {
      piece->SetCurtainSuppressed(suppressed);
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

}  // namespace zan
