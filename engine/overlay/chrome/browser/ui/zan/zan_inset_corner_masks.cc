#include "chrome/browser/ui/zan/zan_inset_corner_masks.h"

#include <algorithm>
#include <memory>
#include <string_view>

#include "base/i18n/rtl.h"
#include "cc/paint/draw_looper.h"
#include "cc/paint/paint_canvas.h"
#include "cc/paint/paint_flags.h"
#include "chrome/browser/ui/zan/zan_frame_theme_view.h"
#include "third_party/skia/include/core/SkClipOp.h"
#include "third_party/skia/include/core/SkPoint.h"
#include "third_party/skia/include/core/SkRRect.h"
#include "third_party/skia/include/core/SkRect.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/base/metadata/metadata_types.h"
#include "ui/compositor/layer.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/geometry/vector2d_f.h"
#include "ui/gfx/scoped_canvas.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/view.h"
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
    if (cutout_) {
      cutout_->OnCardContentChanged();
    }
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

  bool content_hidden() const { return content_hidden_; }
  // The bar cutout that copies this tile, told when the page is hidden or
  // shown: neither moves the tile nor changes its visibility.
  void set_cutout(ZanBarCardCutout* cutout) { cutout_ = cutout; }

  const InsetRect& container_in_tile() const { return container_in_tile_; }
  float radius() const { return radius_; }

  void SetColor(SkColor color) {
    if (color_ == color) {
      return;
    }
    color_ = color;
    if (GetVisible()) {
      SchedulePaint();
    }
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

    // Everything is drawn outside the card, so the frame fill and the shadow
    // can never tint a web pixel. A single rounded-rect clip is evaluated in
    // the shader on both Skia GPU backends (full coverage range); a concave
    // path would be tessellated into 4x MSAA on Graphite, three grey levels.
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
    sk_canvas->clipRRect(card, SkClipOp::kDifference, /*do_anti_alias=*/true);
    if (fills_frame_) {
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
    sk_canvas->drawRRect(card, flags);
  }

 private:
  const bool fills_frame_;
  bool content_hidden_ = false;
  // No limit while empty.
  int first_px_ = 0;
  int end_px_ = 0;
  raw_ptr<ZanBarCardCutout> cutout_ = nullptr;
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

ZanEmptyCanvasView::ZanEmptyCanvasView() {
  SetID(kZanEmptyCanvasViewId);
  SetPaintToLayer(ui::LAYER_TEXTURED);
  layer()->SetFillsBoundsOpaquely(false);
  SetCanProcessEventsWithinSubtree(false);
  SetVisible(false);
  GetViewAccessibility().SetIsInvisible(true);
}

void ZanEmptyCanvasView::UpdatePaintState(SkColor surface_color,
                                          float visual_radius,
                                          bool use_aa_corner_mask,
                                          SkColor shadow_frame_color) {
  if (surface_color_ == surface_color && visual_radius_ == visual_radius &&
      use_aa_corner_mask_ == use_aa_corner_mask &&
      shadow_frame_color_ == shadow_frame_color) {
    return;
  }
  surface_color_ = surface_color;
  visual_radius_ = visual_radius;
  use_aa_corner_mask_ = use_aa_corner_mask;
  shadow_frame_color_ = shadow_frame_color;
  SchedulePaint();
}

void ZanEmptyCanvasView::SetCardRectInView(const InsetRect& card_in_view) {
  if (card_in_view_ == card_in_view) {
    return;
  }
  card_in_view_ = card_in_view;
  SchedulePaint();
}

void ZanEmptyCanvasView::SetFrameTheme(std::optional<FrameThemeSpec> theme) {
  if (theme_ != theme) {
    theme_ = std::move(theme);
    has_painted_theme_ = false;
    SchedulePaint();
  }
}

void ZanEmptyCanvasView::SchedulePaintIfTextured() {
  if (!GetVisible() || !theme_ || !theme_->IsTextured()) {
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

void ZanEmptyCanvasView::OnBoundsChanged(const gfx::Rect&) {
  SchedulePaintIfTextured();
}

void ZanEmptyCanvasView::OnPaint(gfx::Canvas* canvas) {
  const int w = width();
  const int h = height();
  if (w <= 0 || h <= 0 || SkColorGetA(surface_color_) != SK_AlphaOPAQUE) {
    return;
  }
  const InsetRect logical_card =
      card_in_view_.empty() ? InsetRect{0, 0, w, h} : card_in_view_;
  const InsetRect card_rect =
      MirrorContainerInTileForPaint(w, logical_card, base::i18n::IsRTL());
  const float clip_radius =
      ComputeHardwareClipRadius(visual_radius_, use_aa_corner_mask_);
  const float max_radius =
      std::min(static_cast<float>(card_rect.w),
               static_cast<float>(card_rect.h)) *
      0.5f;
  const float r = std::min(clip_radius, max_radius);
  // Align the card rect to the exact same whole device pixels that
  // ZanCornerMaskView clips out, eliminating up to 0.75 px fractional-scale
  // edge seams on odd DIP sizes (125% / 150% / 175%).
  const InsetCardEdges edges =
      SnapCardToDevicePixels(card_rect, canvas->image_scale());
  const SkRRect card = SkRRect::MakeRectXY(
      SkRect::MakeLTRB(edges.left, edges.top, edges.right, edges.bottom), r, r);

  cc::PaintCanvas* sk_canvas = canvas->sk_canvas();
  if (!use_aa_corner_mask_) {
    // Non-Aura (macOS) or custom image theme: draw the exact same 0 3px 8px
    // soft card shadow around the 10 DIP rounded card, without ever painting
    // opaque corner fills over a custom image theme.
    const SkColor shadow_ref =
        SkColorGetA(shadow_frame_color_) == SK_AlphaOPAQUE
            ? shadow_frame_color_
            : surface_color_;
    cc::DrawLooperBuilder looper;
    looper.AddShadow(
        SkPoint::Make(0.0f, static_cast<SkScalar>(kZanCardShadowOffsetY)),
        kZanCardShadowSigma,
        SkColor4f::FromColor(CardShadowColorForFrame(shadow_ref)),
        cc::DrawLooper::kOverrideAlphaFlag);
    cc::PaintFlags shadow_flags;
    shadow_flags.setAntiAlias(true);
    shadow_flags.setStyle(cc::PaintFlags::kFill_Style);
    shadow_flags.setColor(SK_ColorBLACK);
    shadow_flags.setLooper(looper.Detach());
    sk_canvas->drawRRect(card, shadow_flags);
  }

  if (theme_ && theme_->IsTextured()) {
    gfx::ScopedCanvas scoped(canvas);
    sk_canvas->clipRRect(card, SkClipOp::kIntersect, true);
    GetViewWindowCoordinates(this, &last_paint_origin_, &last_paint_window_size_);
    has_painted_theme_ = true;
    PaintZanFrameTheme(canvas, *theme_, last_paint_origin_,
                       last_paint_window_size_, GetLocalBounds());
    return;
  }

  cc::PaintFlags flags;
  flags.setAntiAlias(true);
  flags.setStyle(cc::PaintFlags::kFill_Style);
  flags.setColor(surface_color_);
  sk_canvas->drawRRect(card, flags);
}

BEGIN_METADATA(ZanEmptyCanvasView)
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
  pieces_[static_cast<size_t>(InsetCorner::kTopLeft)]->SetID(
      kZanInsetTopLeftTileViewId);
  pieces_[static_cast<size_t>(InsetCorner::kTopRight)]->SetID(
      kZanInsetTopRightTileViewId);
}

void ZanInsetCornerMasks::SetEmptyCanvasView(views::View* empty_canvas) {
  if (empty_canvas_observation_.GetSource() != empty_canvas) {
    empty_canvas_observation_.Reset();
    if (empty_canvas) {
      empty_canvas_observation_.Observe(empty_canvas);
    }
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
  RefreshContentHidden();
}

void ZanInsetCornerMasks::RefreshContentHidden() {
  views::View* web_view = web_view_observation_.GetSource();
  views::View* empty_canvas = empty_canvas_observation_.GetSource();
  const bool web_visible = !web_view || web_view->GetVisible();
  const bool empty_visible = empty_canvas && empty_canvas->GetVisible();
  SetContentHidden(
      !ShouldInsetCornerMasksPaintCard(web_visible, empty_visible));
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
  empty_canvas_observation_.Reset();
  for (size_t i = 0; i < kPieceCount; ++i) {
    pieces_[i] = nullptr;
  }
}

ZanBarCardCutout::ZanBarCardCutout() = default;

ZanBarCardCutout::~ZanBarCardCutout() {
  Watch(nullptr, nullptr);
}

void ZanBarCardCutout::AttachToBar(views::View* bar) {
  if (!bar || bar_) {
    return;
  }
  bar_ = bar;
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
    views::View* /*observed_view*/,
    views::View* /*starting_view*/,
    bool /*visible*/) {
  if (bar_ && bar_->GetVisible()) {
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

void ZanBarCardCutout::OnViewIsDeleting(views::View* observed_view) {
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
