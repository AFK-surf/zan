#include "chrome/browser/ui/zan/zan_split_drop_preview.h"

#include <algorithm>
#include <memory>
#include <utility>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "cc/paint/paint_canvas.h"
#include "cc/paint/paint_flags.h"
#include "chrome/browser/ui/zan/zan_inset_corner_masks.h"
#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"
#include "third_party/skia/include/core/SkPath.h"
#include "third_party/skia/include/core/SkRRect.h"
#include "third_party/skia/include/core/SkRect.h"
#include "ui/compositor/layer_animation_element.h"
#include "ui/compositor/layer_animation_sequence.h"
#include "ui/compositor/layer_animator.h"
#include "ui/compositor/layer_type.h"
#include "ui/compositor/scoped_layer_animation_settings.h"
#include "ui/gfx/animation/animation.h"
#include "ui/gfx/animation/tween.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/geometry/mask_filter_info.h"
#include "ui/gfx/geometry/rrect_f.h"
#include "ui/gfx/geometry/transform.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/view_class_properties.h"

namespace zan {

namespace {

constexpr int kPlaceholderBorderThicknessDip = 2;

SplitDropPreviewRect ToPreviewRect(const gfx::Rect& r) {
  return SplitDropPreviewRect{r.x(), r.y(), r.width(), r.height()};
}

gfx::Rect ToGfxRect(const SplitDropPreviewRect& r) {
  return gfx::Rect(r.x, r.y, r.w, r.h);
}

gfx::Transform TranslateX(int dx) {
  gfx::Transform t;
  t.Translate(static_cast<float>(dx), 0.0f);
  return t;
}

// Rasterized once at final 50% split pane dimensions; slides/fades via
// ui::Layer TRANSFORM + OPACITY and matches page_radii_ (macOS continuous).
class PlaceholderCardView : public views::View {
 public:
  PlaceholderCardView() {
    SetPaintToLayer(ui::LAYER_TEXTURED);
    layer()->SetFillsBoundsOpaquely(false);
    layer()->SetOpacity(0.0f);
    SetCanProcessEventsWithinSubtree(false);
    GetViewAccessibility().SetIsInvisible(true);
  }
  PlaceholderCardView(const PlaceholderCardView&) = delete;
  PlaceholderCardView& operator=(const PlaceholderCardView&) = delete;
  ~PlaceholderCardView() override = default;

  void SetStyle(SkColor fill_color,
                SkColor border_color,
                const gfx::RoundedCornersF& radii) {
    if (fill_color_ == fill_color && border_color_ == border_color &&
        radii_ == radii) {
      return;
    }
    fill_color_ = fill_color;
    border_color_ = border_color;
    radii_ = radii;
    SchedulePaint();
  }

  void OnPaint(gfx::Canvas* canvas) override {
    const float w = static_cast<float>(width());
    const float h = static_cast<float>(height());
    if (w <= 0.0f || h <= 0.0f) return;
    const float stroke = static_cast<float>(kPlaceholderBorderThicknessDip);
    const float half = stroke * 0.5f;
    const float r = std::clamp(
        radii_.IsEmpty() ? kZanInsetCornerRadius : radii_.upper_left(), 0.0f,
        std::min(w, h) * 0.5f);
    const SkRRect fill_rrect = SkRRect::MakeRectXY(
        SkRect::MakeLTRB(stroke, stroke, std::max(stroke, w - stroke),
                         std::max(stroke, h - stroke)),
        std::max(0.0f, r - stroke), std::max(0.0f, r - stroke));
    const SkRRect stroke_rrect = SkRRect::MakeRectXY(
        SkRect::MakeLTRB(half, half, std::max(half, w - half),
                         std::max(half, h - half)),
        std::max(0.0f, r - half), std::max(0.0f, r - half));
    cc::PaintCanvas* sk_canvas = canvas->sk_canvas();
    cc::PaintFlags fill_flags;
    fill_flags.setAntiAlias(true);
    fill_flags.setStyle(cc::PaintFlags::kFill_Style);
    fill_flags.setColor(fill_color_);
    cc::PaintFlags stroke_flags;
    stroke_flags.setAntiAlias(true);
    stroke_flags.setStyle(cc::PaintFlags::kStroke_Style);
    stroke_flags.setStrokeWidth(stroke);
    stroke_flags.setColor(border_color_);
#if BUILDFLAG(IS_MAC)
    if (radii_.continuous()) {
      sk_canvas->drawPath(gfx::ContinuousRRectPath(gfx::RRectF(fill_rrect)),
                          fill_flags);
      sk_canvas->drawPath(gfx::ContinuousRRectPath(gfx::RRectF(stroke_rrect)),
                          stroke_flags);
      return;
    }
#endif
    sk_canvas->drawRRect(fill_rrect, fill_flags);
    sk_canvas->drawRRect(stroke_rrect, stroke_flags);
  }

 private:
  SkColor fill_color_ = SK_ColorTRANSPARENT;
  SkColor border_color_ = SK_ColorTRANSPARENT;
  gfx::RoundedCornersF radii_{kZanInsetCornerRadius};
};

std::unique_ptr<views::View> MakePlaceholderCardView() {
  return std::make_unique<PlaceholderCardView>();
}

void StartTransformSequence(ui::Layer* layer,
                            bool two_stage,
                            int d1_ms,
                            int tx1,
                            int d2_ms,
                            int tx2,
                            ui::LayerAnimationObserver* observer = nullptr) {
  if (!layer) {
    return;
  }
  ui::LayerAnimator* animator = layer->GetAnimator();
  animator->set_preemption_strategy(
      ui::LayerAnimator::IMMEDIATELY_ANIMATE_TO_NEW_TARGET);

  auto seq = std::make_unique<ui::LayerAnimationSequence>();
  auto e1 = ui::LayerAnimationElement::CreateTransformElement(
      TranslateX(tx1), base::Milliseconds(d1_ms));
  e1->set_tween_type(two_stage ? gfx::Tween::EASE_IN
                               : gfx::Tween::FAST_OUT_SLOW_IN);
  seq->AddElement(std::move(e1));
  if (two_stage) {
    auto e2 = ui::LayerAnimationElement::CreateTransformElement(
        TranslateX(tx2), base::Milliseconds(d2_ms));
    e2->set_tween_type(gfx::Tween::FAST_OUT_SLOW_IN);
    seq->AddElement(std::move(e2));
  }
  if (observer) {
    seq->AddObserver(observer);
  }
  animator->StartAnimation(seq.release());
}

void StartOpacitySequence(ui::Layer* layer,
                          bool two_stage,
                          int d1_ms,
                          float op1,
                          int d2_ms,
                          float op2) {
  if (!layer) {
    return;
  }
  ui::LayerAnimator* animator = layer->GetAnimator();
  animator->set_preemption_strategy(
      ui::LayerAnimator::IMMEDIATELY_ANIMATE_TO_NEW_TARGET);

  auto seq = std::make_unique<ui::LayerAnimationSequence>();
  auto e1 = ui::LayerAnimationElement::CreateOpacityElement(
      op1, base::Milliseconds(d1_ms));
  e1->set_tween_type(two_stage ? gfx::Tween::EASE_IN
                               : gfx::Tween::FAST_OUT_SLOW_IN);
  seq->AddElement(std::move(e1));
  if (two_stage) {
    auto e2 = ui::LayerAnimationElement::CreateOpacityElement(
        op2, base::Milliseconds(d2_ms));
    e2->set_tween_type(gfx::Tween::FAST_OUT_SLOW_IN);
    seq->AddElement(std::move(e2));
  }
  animator->StartAnimation(seq.release());
}

}  // namespace

ZanSplitDropPreviewController::ZanSplitDropPreviewController() = default;

ZanSplitDropPreviewController::~ZanSplitDropPreviewController() {
  Detach();
}

void ZanSplitDropPreviewController::AttachToHost(
    views::View* host,
    ZanInsetCornerMasks* corner_masks,
    SetContainerCornersCallback set_container_corners_cb) {
  if (!host) {
    return;
  }
  host_ = host;
  corner_masks_ = corner_masks;
  set_container_corners_cb_ = std::move(set_container_corners_cb);
  host_observation_.Observe(host_);

  auto clip = std::make_unique<views::View>();
  clip->SetProperty(views::kViewIgnoredByLayoutKey, true);
  clip->SetPaintToLayer(ui::LAYER_NOT_DRAWN);
  clip->layer()->SetMasksToBounds(true);
  clip->SetCanProcessEventsWithinSubtree(false);
  clip->SetVisible(false);
  clip->GetViewAccessibility().SetIsInvisible(true);

  left_placeholder_ = clip->AddChildView(MakePlaceholderCardView());
  right_placeholder_ = clip->AddChildView(MakePlaceholderCardView());
  placeholder_clip_view_ = host_->AddChildView(std::move(clip));

  ApplyPlaceholderStyle(std::nullopt);
}

void ZanSplitDropPreviewController::Detach() {
  ResetImmediate();
  host_observation_.Reset();
  container_observation_.Reset();
  active_container_ = nullptr;
  left_placeholder_ = nullptr;
  right_placeholder_ = nullptr;
  placeholder_clip_view_ = nullptr;
  corner_masks_ = nullptr;
  set_container_corners_cb_.Reset();
  active_changed_cb_.Reset();
  host_ = nullptr;
}

void ZanSplitDropPreviewController::SetFrameColor(
    std::optional<SkColor> frame_color) {
  ApplyPlaceholderStyle(frame_color);
}

void ZanSplitDropPreviewController::ApplyPlaceholderStyle(
    std::optional<SkColor> frame_color) {
  if (!left_placeholder_ || !right_placeholder_) {
    return;
  }
  const gfx::RoundedCornersF card_radii =
      page_radii_.IsEmpty() ? gfx::RoundedCornersF(kZanInsetCornerRadius)
                            : page_radii_;
  if (style_applied_ && last_frame_color_ == frame_color &&
      last_style_radii_ == card_radii) {
    return;
  }
  style_applied_ = true;
  last_frame_color_ = frame_color;
  last_style_radii_ = card_radii;
  const std::optional<uint32_t> frame_argb =
      frame_color.has_value()
          ? std::optional<uint32_t>(static_cast<uint32_t>(*frame_color))
          : std::nullopt;
  const SplitDropTargetColors colors = ComputeSplitDropTargetColors(frame_argb);

  for (views::View* v : {left_placeholder_.get(), right_placeholder_.get()}) {
    static_cast<PlaceholderCardView*>(v)->SetStyle(
        static_cast<SkColor>(colors.fill_argb),
        static_cast<SkColor>(colors.border_argb), card_radii);
  }
}

void ZanSplitDropPreviewController::SetTarget(
    SplitDropPreviewTarget target,
    bool suppress_animation,
    views::View* active_container,
    const gfx::Rect& active_rect,
    int split_gap_dip,
    const gfx::RoundedCornersF& page_radii,
    const gfx::RoundedCornersF& restore_container_radii,
    std::optional<SkColor> frame_color) {
  const int effective_gap =
      split_gap_dip > 0 ? split_gap_dip : kSplitDropPreviewDefaultGapDip;

  // Fast-path deduplication: ignore repeated 8ms drag updates when nothing
  // changed, touching zero layers.
  if (target == current_target_ && active_container == active_container_ &&
      active_rect == active_rect_ && effective_gap == split_gap_dip_ &&
      page_radii == page_radii_ &&
      restore_container_radii == restore_container_radii_ &&
      (!style_applied_ || last_frame_color_ == frame_color)) {
    if (target == SplitDropPreviewTarget::kNone) {
      if (!layers_attached_ || (pending_teardown_ && !suppress_animation)) {
        return;
      }
    } else if (layers_attached_) {
      return;
    }
  }

  if (target == SplitDropPreviewTarget::kNone && !layers_attached_) {
    current_target_ = SplitDropPreviewTarget::kNone;
    return;
  }

  const bool container_changed = active_container != active_container_;
  if (container_changed) {
    TearDownLayers();
    container_observation_.Reset();
    active_container_ = active_container;
    if (active_container_) {
      container_observation_.Observe(active_container_);
    }
  }

  const bool geom_changed = active_rect != active_rect_ ||
                            effective_gap != split_gap_dip_ ||
                            page_radii != page_radii_;
  active_rect_ = active_rect;
  split_gap_dip_ = effective_gap;
  page_radii_ = page_radii;
  restore_container_radii_ = restore_container_radii;

  ApplyPlaceholderStyle(frame_color);

  const SplitDropPreviewGeometry geom = ComputeSplitDropPreviewGeometry(
      ToPreviewRect(active_rect_), split_gap_dip_);
  if (!geom.valid || !active_container_) {
    ResetImmediate();
    return;
  }

  const SplitDropPreviewTarget prev_target = current_target_;
  current_target_ = target;

  if (suppress_animation || !ShouldAnimate()) {
    StopObserving();
    pending_teardown_ = false;
    weak_factory_.InvalidateWeakPtrs();
    if (target == SplitDropPreviewTarget::kNone) {
      TearDownLayers();
      return;
    }
    const bool freshly_attached = !layers_attached_;
    if (!EnsureLayersAttached()) return;
    if (outer_clip_layer_) {
      outer_clip_layer_->SetRoundedCornerRadius(page_radii_);
    }
    if (slide_clip_layer_) {
      slide_clip_layer_->SetRoundedCornerRadius(page_radii_);
    }
    SyncPlaceholderGeometry(geom, /*reset_transforms=*/freshly_attached);
    cached_geom_ = geom;
    ApplyTargetsImmediate(ComputeSplitDropPreviewLayerTargets(target, geom));
    return;
  }

  const bool freshly_attached = !layers_attached_;
  if (!EnsureLayersAttached()) return;
  if (freshly_attached || geom_changed || cached_geom_ != geom) {
    if (outer_clip_layer_) {
      outer_clip_layer_->SetRoundedCornerRadius(page_radii_);
    }
    if (slide_clip_layer_) {
      slide_clip_layer_->SetRoundedCornerRadius(page_radii_);
    }
    SyncPlaceholderGeometry(geom, /*reset_transforms=*/freshly_attached);
    cached_geom_ = geom;
  }

  const SplitDropPreviewTransitionPlan plan =
      PlanSplitDropPreviewTransition(prev_target, target, geom);
  AnimateTransition(plan,
                    /*tear_down_on_complete=*/target ==
                        SplitDropPreviewTarget::kNone);
}

void ZanSplitDropPreviewController::ResetImmediate() {
  StopObserving();
  pending_teardown_ = false;
  weak_factory_.InvalidateWeakPtrs();
  current_target_ = SplitDropPreviewTarget::kNone;
  TearDownLayers();
}

void ZanSplitDropPreviewController::OnLayerAnimationEnded(
    ui::LayerAnimationSequence* /*sequence*/) {
  if (pending_teardown_ && current_target_ == SplitDropPreviewTarget::kNone) {
    // Post teardown out of LayerAnimator's callback stack to avoid deleting
    // `slide_clip_layer_` while its animator is finishing the sequence.
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(&ZanSplitDropPreviewController::FinishPendingTeardown,
                       weak_factory_.GetWeakPtr()));
  }
}

void ZanSplitDropPreviewController::FinishPendingTeardown() {
  if (pending_teardown_ && current_target_ == SplitDropPreviewTarget::kNone) {
    pending_teardown_ = false;
    TearDownLayers();
  }
}

void ZanSplitDropPreviewController::OnViewBoundsChanged(
    views::View* observed_view) {
  if (observed_view != active_container_ || !layers_attached_) {
    return;
  }
  const gfx::Rect new_bounds = observed_view->bounds();
  if (new_bounds == active_rect_) {
    return;
  }
  // Window resized while preview is active: snap cleanly to the new geometry.
  const SplitDropPreviewTarget saved_target = current_target_;
  TearDownLayers();
  if (saved_target != SplitDropPreviewTarget::kNone) {
    SetTarget(saved_target, /*suppress_animation=*/true, active_container_,
              new_bounds, split_gap_dip_, page_radii_,
              restore_container_radii_, last_frame_color_);
  }
}

void ZanSplitDropPreviewController::OnViewIsDeleting(
    views::View* observed_view) {
  if (observed_view == active_container_) {
    StopObserving();
    weak_factory_.InvalidateWeakPtrs();
    container_observation_.Reset();
    slide_clip_layer_.reset();
    render_surface_sentinel_.reset();
    outer_clip_layer_.reset();
    original_parent_layer_ = nullptr;
    active_container_ = nullptr;
    layers_attached_ = false;
    owns_container_layer_ = false;
    pending_teardown_ = false;
    current_target_ = SplitDropPreviewTarget::kNone;
    cached_geom_ = SplitDropPreviewGeometry{};
    HidePlaceholders();
    SetCornerMasksSuppressed(false);
    NotifyActiveChanged(false);
    return;
  }
  if (observed_view == host_) {
    Detach();
  }
}

void ZanSplitDropPreviewController::HidePlaceholders() {
  if (!placeholder_clip_view_) return;
  for (views::View* v : {left_placeholder_.get(), right_placeholder_.get()}) {
    if (v && v->layer()) {
      v->layer()->GetAnimator()->AbortAllAnimations();
      v->layer()->SetOpacity(0.0f);
    }
  }
  if (placeholder_clip_view_->GetVisible()) placeholder_clip_view_->SetVisible(false);
}

void ZanSplitDropPreviewController::NotifyActiveChanged(bool active) {
  if (notified_active_ == active) return;
  notified_active_ = active;
  if (active_changed_cb_) active_changed_cb_.Run(active);
}

bool ZanSplitDropPreviewController::EnsureLayersAttached() {
  if (layers_attached_) return true;
  auto fail = [&]() {
    if (owns_container_layer_ && active_container_) {
      active_container_->DestroyLayer();
      owns_container_layer_ = false;
    }
    current_target_ = SplitDropPreviewTarget::kNone;
    cached_geom_ = SplitDropPreviewGeometry{};
    HidePlaceholders();
    SetCornerMasksSuppressed(false);
    NotifyActiveChanged(false);
    return false;
  };
  if (!active_container_) return fail();
  NotifyActiveChanged(true);
  if (!active_container_) return fail();
  if (!active_container_->layer()) {
    active_container_->SetPaintToLayer(ui::LAYER_NOT_DRAWN);
    owns_container_layer_ = true;
  }
  ui::Layer* container_layer = active_container_->layer();
  ui::Layer* parent_layer = container_layer ? container_layer->parent() : nullptr;
  if (!container_layer || !parent_layer) return fail();

  original_parent_layer_ = parent_layer;
  base_layer_origin_ = container_layer->bounds().origin();

  outer_clip_layer_ = ui::Layer::Create(ui::LAYER_NOT_DRAWN);
  outer_clip_layer_->SetBounds(gfx::Rect(base_layer_origin_, active_rect_.size()));
  outer_clip_layer_->SetMasksToBounds(true);
  outer_clip_layer_->SetRoundedCornerRadius(page_radii_);
  // Force a single RenderSurface on `outer_clip_layer_` (guaranteed by the 1x1
  // transparent sentinel below so `NumDescendantsThatDrawContent() >= 2`).
  // That way `slide_clip_layer_` (fast rounded clip, zero extra RenderSurface)
  // rounds the moving edge inside `outer_clip_layer_`'s RenderPass, while
  // `outer_clip_layer_` rounds the stationary outer edge when blitted to root.
  outer_clip_layer_->SetIsFastRoundedCorner(false);

  render_surface_sentinel_ = ui::Layer::Create(ui::LAYER_TEXTURED);
  render_surface_sentinel_->SetFillsBoundsOpaquely(false);
  render_surface_sentinel_->SetBounds(gfx::Rect(0, 0, 1, 1));

  slide_clip_layer_ = ui::Layer::Create(ui::LAYER_NOT_DRAWN);
  slide_clip_layer_->SetBounds(gfx::Rect(active_rect_.size()));
  slide_clip_layer_->SetMasksToBounds(true);
  slide_clip_layer_->SetRoundedCornerRadius(page_radii_);
  slide_clip_layer_->SetIsFastRoundedCorner(true);

  parent_layer->Add(outer_clip_layer_.get());
  parent_layer->StackAbove(outer_clip_layer_.get(), container_layer);
  outer_clip_layer_->Add(render_surface_sentinel_.get());
  outer_clip_layer_->Add(slide_clip_layer_.get());
  slide_clip_layer_->Add(container_layer);
  container_layer->SetBounds(gfx::Rect(active_rect_.size()));
  container_layer->SetTransform(gfx::Transform());

  layers_attached_ = true;
  if (set_container_corners_cb_) {
    // Clear `active_container_`'s inner NativeViewHost rounded corners while
    // preview owns the clip hierarchy; otherwise `cc::GetMaskFilterInfoPair`
    // stops at NativeViewHost's full-rect MaskFilterInfo and drops
    // `slide_clip_layer_`'s moving rounded corners.
    set_container_corners_cb_.Run(active_container_, gfx::RoundedCornersF());
  }
  SetCornerMasksSuppressed(true);
  return true;
}

void ZanSplitDropPreviewController::TearDownLayers() {
  StopObserving();
  pending_teardown_ = false;
  weak_factory_.InvalidateWeakPtrs();
  HidePlaceholders();

  if (layers_attached_) {
    if (slide_clip_layer_) {
      slide_clip_layer_->GetAnimator()->AbortAllAnimations();
    }
    if (active_container_ && active_container_->layer()) {
      ui::Layer* container_layer = active_container_->layer();
      container_layer->GetAnimator()->AbortAllAnimations();
      container_layer->SetTransform(gfx::Transform());
      if (original_parent_layer_) {
        original_parent_layer_->Add(container_layer);
        if (outer_clip_layer_ &&
            outer_clip_layer_->parent() == original_parent_layer_) {
          original_parent_layer_->StackAbove(container_layer,
                                             outer_clip_layer_.get());
        }
      }
      container_layer->SetBounds(
          gfx::Rect(base_layer_origin_, active_container_->bounds().size()));
      if (owns_container_layer_) {
        active_container_->DestroyLayer();
      }
    }
    slide_clip_layer_.reset();
    render_surface_sentinel_.reset();
    outer_clip_layer_.reset();
    original_parent_layer_ = nullptr;
    owns_container_layer_ = false;
    layers_attached_ = false;
    if (active_container_ && set_container_corners_cb_) {
      set_container_corners_cb_.Run(active_container_,
                                    restore_container_radii_);
    }
  }

  cached_geom_ = SplitDropPreviewGeometry{};
  SetCornerMasksSuppressed(false);
  NotifyActiveChanged(false);
}

void ZanSplitDropPreviewController::SyncPlaceholderGeometry(
    const SplitDropPreviewGeometry& geom,
    bool reset_transforms) {
  if (!placeholder_clip_view_ || !left_placeholder_ || !right_placeholder_) {
    return;
  }
  placeholder_clip_view_->SetBoundsRect(ToGfxRect(geom.active_rect));
  if (ui::Layer* clip_layer = placeholder_clip_view_->layer()) {
    clip_layer->SetMasksToBounds(true);
    clip_layer->SetRoundedCornerRadius(page_radii_);
    clip_layer->SetIsFastRoundedCorner(true);
  }

  // Position left & right cards in placeholder_clip_view_ local coordinates
  // (rasterized ONCE at their final 50% split pane dimensions).
  const gfx::Rect left_local(0, 0, geom.left_placeholder_rect.w,
                             geom.left_placeholder_rect.h);
  const gfx::Rect right_local(
      geom.active_rect.w - geom.right_placeholder_rect.w, 0,
      geom.right_placeholder_rect.w, geom.right_placeholder_rect.h);

  if (left_placeholder_->bounds() != left_local) {
    left_placeholder_->SetBoundsRect(left_local);
  }
  if (right_placeholder_->bounds() != right_local) {
    right_placeholder_->SetBoundsRect(right_local);
  }

  if (reset_transforms) {
    const SplitDropPreviewLayerTargets neutral =
        ComputeSplitDropPreviewLayerTargets(SplitDropPreviewTarget::kNone, geom);
    left_placeholder_->layer()->SetTransform(
        TranslateX(neutral.left_placeholder_tx));
    left_placeholder_->layer()->SetOpacity(neutral.left_placeholder_opacity);
    right_placeholder_->layer()->SetTransform(
        TranslateX(neutral.right_placeholder_tx));
    right_placeholder_->layer()->SetOpacity(neutral.right_placeholder_opacity);
  }

  if (!placeholder_clip_view_->GetVisible()) {
    placeholder_clip_view_->SetVisible(true);
  }
}

void ZanSplitDropPreviewController::ApplyTargetsImmediate(
    const SplitDropPreviewLayerTargets& targets) {
  if (slide_clip_layer_) {
    slide_clip_layer_->GetAnimator()->AbortAllAnimations();
    slide_clip_layer_->SetTransform(TranslateX(targets.clip_translate_x));
  }
  if (active_container_ && active_container_->layer()) {
    active_container_->layer()->GetAnimator()->AbortAllAnimations();
    active_container_->layer()->SetTransform(
        TranslateX(targets.content_translate_x));
  }
  if (left_placeholder_ && left_placeholder_->layer()) {
    left_placeholder_->layer()->GetAnimator()->AbortAllAnimations();
    left_placeholder_->layer()->SetTransform(
        TranslateX(targets.left_placeholder_tx));
    left_placeholder_->layer()->SetOpacity(targets.left_placeholder_opacity);
  }
  if (right_placeholder_ && right_placeholder_->layer()) {
    right_placeholder_->layer()->GetAnimator()->AbortAllAnimations();
    right_placeholder_->layer()->SetTransform(
        TranslateX(targets.right_placeholder_tx));
    right_placeholder_->layer()->SetOpacity(targets.right_placeholder_opacity);
  }
}

void ZanSplitDropPreviewController::AnimateTransition(
    const SplitDropPreviewTransitionPlan& plan,
    bool tear_down_on_complete) {
  StopObserving();
  weak_factory_.InvalidateWeakPtrs();
  pending_teardown_ = tear_down_on_complete;

  const auto& s1 = plan.stage1_targets;
  const auto& s2 = plan.final_targets;

  StartTransformSequence(slide_clip_layer_.get(), plan.two_stage,
                         plan.stage1_duration_ms, s1.clip_translate_x,
                         plan.stage2_duration_ms, s2.clip_translate_x,
                         tear_down_on_complete ? this : nullptr);
  if (active_container_ && active_container_->layer()) {
    StartTransformSequence(active_container_->layer(), plan.two_stage,
                           plan.stage1_duration_ms, s1.content_translate_x,
                           plan.stage2_duration_ms, s2.content_translate_x);
  }
  if (left_placeholder_ && left_placeholder_->layer()) {
    StartTransformSequence(left_placeholder_->layer(), plan.two_stage,
                           plan.stage1_duration_ms, s1.left_placeholder_tx,
                           plan.stage2_duration_ms, s2.left_placeholder_tx);
    StartOpacitySequence(left_placeholder_->layer(), plan.two_stage,
                         plan.stage1_duration_ms, s1.left_placeholder_opacity,
                         plan.stage2_duration_ms, s2.left_placeholder_opacity);
  }
  if (right_placeholder_ && right_placeholder_->layer()) {
    StartTransformSequence(right_placeholder_->layer(), plan.two_stage,
                           plan.stage1_duration_ms, s1.right_placeholder_tx,
                           plan.stage2_duration_ms, s2.right_placeholder_tx);
    StartOpacitySequence(right_placeholder_->layer(), plan.two_stage,
                         plan.stage1_duration_ms, s1.right_placeholder_opacity,
                         plan.stage2_duration_ms, s2.right_placeholder_opacity);
  }
}

void ZanSplitDropPreviewController::SetCornerMasksSuppressed(bool suppressed) {
  if (corner_masks_suppressed_ == suppressed) {
    return;
  }
  corner_masks_suppressed_ = suppressed;
  if (corner_masks_) {
    corner_masks_->SetPreviewSuppressed(suppressed);
  }
}

// static
bool ZanSplitDropPreviewController::ShouldAnimate() {
  return gfx::Animation::ShouldRenderRichAnimation() &&
         !gfx::Animation::PrefersReducedMotion();
}

}  // namespace zan
