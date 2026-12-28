#include "chrome/browser/ui/zan/zan_compact_curtain.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "cc/paint/draw_looper.h"
#include "cc/paint/paint_canvas.h"
#include "cc/paint/paint_flags.h"
#include "chrome/browser/ui/zan/zan_inset_corner_masks.h"
#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"
#include "third_party/skia/include/core/SkClipOp.h"
#include "third_party/skia/include/core/SkPoint.h"
#include "third_party/skia/include/core/SkRRect.h"
#include "third_party/skia/include/core/SkRect.h"
#include "ui/compositor/layer.h"
#include "ui/compositor/layer_nine_patch.h"
#include "ui/compositor/layer_type.h"
#include "ui/gfx/canvas.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/size.h"
#include "ui/gfx/geometry/transform.h"
#include "ui/gfx/image/canvas_image_source.h"
#include "ui/gfx/image/image_skia.h"
#include "ui/views/accessibility/view_accessibility.h"
#include "ui/views/view_class_properties.h"
#include "ui/views/widget/widget.h"

namespace zan {
namespace {

constexpr int kSplitHeaderViewId = 0x5A414E53;
constexpr int kNinePatchApertureDip = 2;

struct ScopedFlag {
  raw_ptr<bool> flag;
  bool prev;
  explicit ScopedFlag(bool& f) : flag(&f), prev(f) { *flag.get() = true; }
  ~ScopedFlag() { *flag.get() = prev; }
};

class CardShadowNinePatchSource : public gfx::CanvasImageSource {
 public:
  CardShadowNinePatchSource(const gfx::Size& size, float radius, SkColor color)
      : gfx::CanvasImageSource(size), radius_(radius), color_(color) {}
  ~CardShadowNinePatchSource() override = default;

  void Draw(gfx::Canvas* canvas) override {
    const float reach = static_cast<float>(kZanCardShadowReach);
    const SkRRect card = SkRRect::MakeRectXY(
        SkRect::MakeLTRB(reach, reach, size().width() - reach,
                         size().height() - reach),
        radius_, radius_);
    cc::PaintCanvas* sk = canvas->sk_canvas();
    sk->save();
    sk->clipRRect(card, SkClipOp::kDifference, true);
    cc::DrawLooperBuilder looper;
    looper.AddShadow(
        SkPoint::Make(0.0f, static_cast<SkScalar>(kZanCardShadowOffsetY)),
        kZanCardShadowSigma, SkColor4f::FromColor(color_),
        cc::DrawLooper::kOverrideAlphaFlag);
    cc::PaintFlags flags;
    flags.setAntiAlias(true);
    flags.setStyle(cc::PaintFlags::kFill_Style);
    flags.setColor(SK_ColorBLACK);
    flags.setLooper(looper.Detach());
    sk->drawRRect(card, flags);
    sk->restore();
  }

 private:
  const float radius_;
  const SkColor color_;
};

views::View* ResolveClipTarget(views::View* view,
                               ZanCompactCurtain::TargetKind kind) {
  if (!view) return nullptr;
  if (kind == ZanCompactCurtain::TargetKind::kEmptyNtpHost &&
      !view->children().empty()) {
    views::View* child = view->children().front();
    if (child && child->layer() && child->layer()->type() == ui::LAYER_NOT_DRAWN)
      return child;
  }
  return view;
}

CompactCardClip ClipForView(int edge_y, views::View* v) {
  gfx::Point pt;
  views::View::ConvertPointToWidget(v, &pt);
  return ComputeCompactCardClip(edge_y, {pt.x(), pt.y(), v->width(), v->height()});
}

}  // namespace

ZanCompactCurtain::ZanCompactCurtain() = default;
ZanCompactCurtain::~ZanCompactCurtain() { Detach(); }

void ZanCompactCurtain::ObserveView(views::View* view) {
  if (view && ++observed_views_[view] == 1) view->AddObserver(this);
}

void ZanCompactCurtain::UnobserveView(views::View* view) {
  if (!view) return;
  auto it = observed_views_.find(view);
  if (it != observed_views_.end() && --it->second == 0) {
    view->RemoveObserver(this);
    observed_views_.erase(it);
  }
}

void ZanCompactCurtain::SetObserved(raw_ptr<views::View>& field, views::View* next) {
  if (field.get() == next) return;
  UnobserveView(field.get());
  field = next;
  ObserveView(next);
}

void ZanCompactCurtain::QueuePendingCorner(views::View* view,
                                           const gfx::RoundedCornersF& radii) {
  if (!view) return;
  for (auto& e : pending_corners_) {
    if (e.first == view) { e.second = radii; return; }
  }
  ObserveView(view);
  pending_corners_.emplace_back(view, radii);
}
void ZanCompactCurtain::CancelPendingCorner(views::View* view) {
  if (!view) return;
  for (auto it = pending_corners_.begin(); it != pending_corners_.end(); ++it) {
    if (it->first == view) { pending_corners_.erase(it); UnobserveView(view); return; }
  }
}
void ZanCompactCurtain::ClearPendingCorners() {
  while (!pending_corners_.empty()) {
    views::View* v = pending_corners_.back().first.get();
    pending_corners_.pop_back();
    UnobserveView(v);
  }
}

void ZanCompactCurtain::FlushPendingCorners() {
  if (updating_layers_ || flushing_corners_ || !set_container_corners_cb_) return;
  ScopedFlag guard(flushing_corners_);
  while (!pending_corners_.empty() && set_container_corners_cb_) {
    views::View* v = pending_corners_.front().first.get();
    const gfx::RoundedCornersF radii = pending_corners_.front().second;
    pending_corners_.erase(pending_corners_.begin());
    UnobserveView(v);
    SetContainerCornersCallback cb = set_container_corners_cb_;
    cb.Run(v, radii);
  }
}

void ZanCompactCurtain::AttachShadowToHost(views::View* host) {
  if (!host || shadow_view_) return;
  SetObserved(host_, host);
  cached_np_radius_ = -1.0f;
  cached_np_shadow_color_ = SK_ColorTRANSPARENT;
  auto shadow = std::make_unique<views::View>();
  shadow->SetProperty(views::kViewIgnoredByLayoutKey, true);
  shadow->SetPaintToLayer(ui::LAYER_NINE_PATCH);
  shadow->layer()->SetFillsBoundsOpaquely(false);
  shadow->SetCanProcessEventsWithinSubtree(false);
  shadow->SetVisible(false);
  shadow->GetViewAccessibility().SetIsInvisible(true);
  SetObserved(shadow_view_, host->AddChildView(std::move(shadow)));
}

void ZanCompactCurtain::SetHostDeps(
    ZanInsetCornerMasks* corner_masks,
    views::View* split_divider,
    SetContainerCornersCallback set_container_corners_cb) {
  if (corner_masks_ != corner_masks) {
    if (corner_masks_) corner_masks_->SetCurtainSuppressed(false);
    corner_masks_ = corner_masks;
    if (corner_masks_ && IsActive())
      corner_masks_->SetCurtainSuppressed(!is_in_split_ && draw_card_shadow_);
  }
  if (split_divider_ != split_divider) {
    ResetSplitDivider();
    SetObserved(split_divider_, split_divider);
  }
  set_container_corners_cb_ = std::move(set_container_corners_cb);
  if (!set_container_corners_cb_) ClearPendingCorners();
}

void ZanCompactCurtain::SetSplitShadows(
    std::array<ZanInsetCornerMasks*, 2> split_shadows) {
  SuppressSplitShadows(false);
  for (size_t i = 0; i < split_shadows.size(); ++i) {
    split_shadows_[i] = split_shadows[i];
  }
  if (IsActive()) ApplyAll();
}

void ZanCompactCurtain::SuppressSplitShadows(bool suppressed) {
  for (ZanInsetCornerMasks* shadow : split_shadows_) {
    if (shadow) shadow->SetCurtainSuppressed(suppressed);
  }
}

void ZanCompactCurtain::SetTargets(const std::vector<Target>& targets,
                                   bool is_in_split, bool draw_card_shadow,
                                   float shadow_radius,
                                   std::optional<SkColor> frame_color) {
  is_in_split_ = is_in_split;
  draw_card_shadow_ = draw_card_shadow;
  shadow_radius_ = shadow_radius;
  frame_color_ = frame_color;

  {
    ScopedFlag guard(updating_layers_);
    for (auto it = slots_.begin(); it != slots_.end();) {
      const views::View* v = (*it)->view;
      const bool keep = std::any_of(
          targets.begin(), targets.end(),
          [v](const Target& t) { return t.view.get() == v; });
      if (!keep) {
        TearDownSlot(it->get(), true);
        SetObserved((*it)->view, nullptr);
        it = slots_.erase(it);
      } else {
        ++it;
      }
    }
    for (const Target& t : targets) {
      if (!t.view) continue;
      Slot* slot = FindSlot(t.view.get());
      if (!slot) {
        auto created = std::make_unique<Slot>();
        SetObserved(created->view, t.view.get());
        slot = created.get();
        slots_.push_back(std::move(created));
      }
      slot->kind = t.kind;
      slot->visual_radii = t.visual_radii;
      slot->restore_radii = t.restore_radii;
      if (!slot->attached) {
        for (auto& e : pending_corners_) {
          if (e.first == slot->view) e.second = slot->restore_radii;
        }
      }
    }
    ApplyAll();
  }
  FlushPendingCorners();
}

void ZanCompactCurtain::UpdateEdge(bool compact_active, int edge_y_in_frame,
                                   double progress) {
  const bool was_active = IsActive();
  compact_active_ = compact_active;
  edge_y_in_frame_ = edge_y_in_frame;
  progress_ = ClampCompact01(progress);
  if (!IsActive()) {
    if (was_active) TearDownAll(true);
    return;
  }
  ApplyAll();
}

void ZanCompactCurtain::SetSplitDropPreviewActive(bool active) {
  if (split_drop_preview_active_ == active) return;
  split_drop_preview_active_ = active;
  if (active) TearDownAll(false);
  else if (IsActive()) ApplyAll();
}

bool ZanCompactCurtain::IsSuppressingContainerCorners(const views::View* view) const {
  const Slot* slot = (IsActive() && view) ? FindSlot(view) : nullptr;
  return slot && slot->kind == TargetKind::kContentsContainer && slot->attached;
}

void ZanCompactCurtain::Detach() {
  {
    ScopedFlag guard(updating_layers_);
    TearDownAll(false);
    ClearPendingCorners();
    for (auto& slot : slots_) {
      SetObserved(slot->clipped_view, nullptr);
      SetObserved(slot->split_header, nullptr);
      SetObserved(slot->view, nullptr);
    }
    slots_.clear();
    SetObserved(shadow_view_, nullptr);
    SetObserved(split_divider_, nullptr);
    SetObserved(host_, nullptr);
  }
  while (!observed_views_.empty()) {
    views::View* v = observed_views_.begin()->first;
    observed_views_.erase(observed_views_.begin());
    if (v) v->RemoveObserver(this);
  }
  corner_masks_ = nullptr;
  split_shadows_ = {};
  set_container_corners_cb_.Reset();
  divider_owns_layer_ = divider_modified_ = false;
  cached_np_radius_ = -1.0f;
  cached_np_shadow_color_ = SK_ColorTRANSPARENT;
}

void ZanCompactCurtain::OnViewBoundsChanged(views::View* observed_view) {
  if (!updating_layers_ && IsActive() && observed_view != shadow_view_) ApplyAll();
}
void ZanCompactCurtain::OnViewLayerBoundsSet(views::View* observed_view) {
  if (!updating_layers_ && IsActive() && observed_view != shadow_view_) ApplyAll();
}
void ZanCompactCurtain::OnViewVisibilityChanged(views::View* observed_view,
                                                views::View*, bool) {
  if (!updating_layers_ && IsActive() && observed_view != shadow_view_) ApplyAll();
}
void ZanCompactCurtain::OnViewIsDeleting(views::View* observed_view) {
  if (!observed_view) return;
  if (observed_views_.erase(observed_view) > 0) observed_view->RemoveObserver(this);
  std::erase_if(pending_corners_,
                [observed_view](const auto& e) { return e.first == observed_view; });
  if (host_ == observed_view) host_ = nullptr;
  if (shadow_view_ == observed_view) {
    shadow_view_ = nullptr;
    cached_np_radius_ = -1.0f;
    cached_np_shadow_color_ = SK_ColorTRANSPARENT;
  }
  if (split_divider_ == observed_view) {
    split_divider_ = nullptr;
    divider_owns_layer_ = divider_modified_ = false;
  }
  for (auto it = slots_.begin(); it != slots_.end();) {
    Slot* slot = it->get();
    if (slot->split_header == observed_view) {
      slot->split_header = nullptr;
      slot->split_header_owns_layer = slot->split_header_modified = false;
      slot->split_header_prev_opacity = 1.0f;
    }
    if (slot->clipped_view == observed_view) {
      slot->clipped_view = nullptr;
      slot->attached = slot->owns_layer = slot->cleared_child_radii = false;
    }
    if (slot->view == observed_view) {
      SetObserved(slot->clipped_view, nullptr);
      RestoreSplitHeader(slot);
      slot->view = nullptr;
      it = slots_.erase(it);
    } else {
      ++it;
    }
  }
}

ZanCompactCurtain::Slot* ZanCompactCurtain::FindSlot(const views::View* view) const {
  for (const auto& s : slots_) {
    if (s->view == view) return s.get();
  }
  return nullptr;
}

void ZanCompactCurtain::ApplyAll() {
  if (!IsActive()) {
    TearDownAll(true);
    return;
  }
  {
    ScopedFlag guard(updating_layers_);
    if (corner_masks_) corner_masks_->SetCurtainSuppressed(!is_in_split_ && draw_card_shadow_);
    gfx::Rect active_vis;
    bool has_active = false;
    int active_cut = 0;
    bool split_cut = false;
    for (auto& slot : slots_) {
      ApplySlot(slot.get());
      if (!has_active && slot->attached && slot->view &&
          slot->view->GetVisible() && !slot->view->bounds().IsEmpty()) {
        const CompactCardClip clip = ClipForView(edge_y_in_frame_, slot->view);
        split_cut |= is_in_split_ && clip.cut > 0;
        if (!clip.fully_clipped) {
          const gfx::Rect b = slot->view->bounds();
          active_vis = gfx::Rect(b.x(), b.y() + clip.cut, b.width(), b.height() - clip.cut);
          active_cut = clip.cut;
          has_active = true;
        }
      }
    }
    ApplySplitDivider();
    SuppressSplitShadows(split_cut);
    SyncShadow(has_active ? &active_vis : nullptr, active_cut);
  }
  FlushPendingCorners();
}

void ZanCompactCurtain::RestoreSplitHeader(Slot* slot) {
  if (!slot) return;
  if (slot->split_header && slot->split_header_modified) {
    if (slot->split_header->layer()) {
      slot->split_header->layer()->SetOpacity(slot->split_header_prev_opacity);
      if (slot->split_header_owns_layer) slot->split_header->DestroyLayer();
    }
    slot->split_header->SetCanProcessEventsWithinSubtree(true);
  }
  SetObserved(slot->split_header, nullptr);
  slot->split_header_owns_layer = slot->split_header_modified = false;
  slot->split_header_prev_opacity = 1.0f;
}

void ZanCompactCurtain::ApplySlot(Slot* slot) {
  if (!slot || !slot->view) return;
  views::View* view = slot->view;
  views::View* target = ResolveClipTarget(view, slot->kind);
  if (!view->GetVisible() || view->bounds().IsEmpty() || !target ||
      target->GetClipLayerToVisibleBounds()) {
    TearDownSlot(slot, true);
    return;
  }
  if (slot->attached && slot->clipped_view != target) TearDownSlot(slot, true);

  const CompactCardClip clip = ClipForView(edge_y_in_frame_, target);
  ScopedFlag guard(updating_layers_);
  const bool newly_attached = !slot->attached || !target->layer();
  if (newly_attached) {
    SetObserved(slot->clipped_view, target);
    if (!target->layer()) {
      const ui::LayerType lt = slot->kind == TargetKind::kEmptyCanvas
                                   ? ui::LAYER_TEXTURED : ui::LAYER_NOT_DRAWN;
      target->SetPaintToLayer(lt);
      if (lt == ui::LAYER_TEXTURED && target->layer())
        target->layer()->SetFillsBoundsOpaquely(false);
      slot->owns_layer = true;
    }
    if (ui::Layer* l = target->layer()) {
      slot->prev_clip_rect = l->clip_rect();
      slot->prev_masks_to_bounds = l->GetMasksToBounds();
      slot->prev_rounded_corners = l->rounded_corner_radii();
      slot->prev_is_fast_rounded_corner = l->is_fast_rounded_corner();
      slot->prev_opacity = l->opacity();
      slot->attached = true;
    } else {
      SetObserved(slot->clipped_view, nullptr);
      slot->owns_layer = slot->attached = false;
      return;
    }
  }

  ui::Layer* l = target->layer();
  if (!l) {
    SetObserved(slot->clipped_view, nullptr);
    slot->attached = slot->owns_layer = false;
    return;
  }
  if (slot->kind == TargetKind::kEmptyNtpHost && target == view) {
    for (ui::Layer* child : l->children()) {
      if (child && !child->rounded_corner_radii().IsEmpty()) {
        child->SetRoundedCornerRadius(gfx::RoundedCornersF());
        slot->cleared_child_radii = true;
      }
    }
  }
  if (clip.fully_clipped) {
    l->SetOpacity(0.0f);
  } else {
    if (l->opacity() != slot->prev_opacity) l->SetOpacity(slot->prev_opacity);
    l->SetMasksToBounds(true);
    l->SetRoundedCornerRadius(slot->visual_radii);
    l->SetClipRect(gfx::Rect(clip.clip_local.x, clip.clip_local.y,
                             clip.clip_local.width, clip.clip_local.height));
  }

  if (slot->kind == TargetKind::kContentsContainer) {
    views::View* header = is_in_split_ ? view->GetViewByID(kSplitHeaderViewId) : nullptr;
    if (header && header->GetVisible() && progress_ > 0.001) {
      if (slot->split_header != header) {
        RestoreSplitHeader(slot);
        SetObserved(slot->split_header, header);
      }
      if (!header->layer()) {
        header->SetPaintToLayer(ui::LAYER_NOT_DRAWN);
        slot->split_header_owns_layer = true;
        slot->split_header_prev_opacity = 1.0f;
      } else if (!slot->split_header_modified) {
        slot->split_header_prev_opacity = header->layer()->opacity();
      }
      if (header->layer())
        header->layer()->SetOpacity(ComputeCompactSplitHeaderOpacity(progress_));
      header->SetCanProcessEventsWithinSubtree(false);
      slot->split_header_modified = true;
    } else if (slot->split_header_modified || slot->split_header) {
      RestoreSplitHeader(slot);
    }
  }
  if (newly_attached && slot->kind == TargetKind::kContentsContainer) {
    QueuePendingCorner(view, gfx::RoundedCornersF());
  }
}

void ZanCompactCurtain::TearDownSlot(Slot* slot, bool restore_corners) {
  if (!slot || !slot->attached) return;
  ScopedFlag guard(updating_layers_);
  views::View* target = slot->clipped_view ? slot->clipped_view : slot->view;
  if (target && target->layer()) {
    if (slot->cleared_child_radii) {
      for (ui::Layer* c : target->layer()->children()) {
        if (c) c->SetRoundedCornerRadius(slot->restore_radii);
      }
    }
    if (slot->owns_layer) {
      target->DestroyLayer();
    } else {
      ui::Layer* l = target->layer();
      l->SetOpacity(slot->prev_opacity);
      l->SetClipRect(slot->prev_clip_rect);
      l->SetMasksToBounds(slot->prev_masks_to_bounds);
      l->SetRoundedCornerRadius(slot->prev_rounded_corners);
      l->SetIsFastRoundedCorner(slot->prev_is_fast_rounded_corner);
    }
  }
  RestoreSplitHeader(slot);
  SetObserved(slot->clipped_view, nullptr);
  slot->owns_layer = slot->cleared_child_radii = slot->attached = false;
  if (slot->view && slot->kind == TargetKind::kContentsContainer) {
    if (restore_corners) QueuePendingCorner(slot->view, slot->restore_radii);
    else CancelPendingCorner(slot->view);
  }
}

void ZanCompactCurtain::TearDownAll(bool restore_corners) {
  {
    ScopedFlag guard(updating_layers_);
    for (auto& slot : slots_) TearDownSlot(slot.get(), restore_corners);
    ResetSplitDivider();
    if (shadow_view_) shadow_view_->SetVisible(false);
    SyncSideShadow(0);
    if (corner_masks_) corner_masks_->SetCurtainSuppressed(false);
    SuppressSplitShadows(false);
  }
  FlushPendingCorners();
}

void ZanCompactCurtain::ApplySplitDivider() {
  if (!split_divider_ || !is_in_split_ || !split_divider_->GetVisible() ||
      split_divider_->bounds().IsEmpty() || progress_ <= 0.001) {
    ResetSplitDivider();
    return;
  }
  const CompactCardClip clip = ClipForView(edge_y_in_frame_, split_divider_);
  if (clip.cut <= 0) {
    ResetSplitDivider();
    return;
  }
  if (!split_divider_->layer()) {
    split_divider_->SetPaintToLayer(ui::LAYER_TEXTURED);
    if (split_divider_->layer()) split_divider_->layer()->SetFillsBoundsOpaquely(false);
    divider_owns_layer_ = true;
  }
  if (ui::Layer* l = split_divider_->layer()) {
    if (!divider_modified_) {
      divider_prev_opacity_ = l->opacity();
      divider_prev_masks_to_bounds_ = l->GetMasksToBounds();
      divider_prev_clip_rect_ = l->clip_rect();
    }
    if (clip.fully_clipped) {
      l->SetOpacity(0.0f);
    } else {
      l->SetOpacity(divider_prev_opacity_);
      l->SetMasksToBounds(true);
      l->SetClipRect(gfx::Rect(clip.clip_local.x, clip.clip_local.y,
                               clip.clip_local.width, clip.clip_local.height));
    }
    divider_modified_ = true;
  }
}

void ZanCompactCurtain::ResetSplitDivider() {
  if (!divider_modified_ || !split_divider_) {
    divider_modified_ = divider_owns_layer_ = false;
    return;
  }
  if (ui::Layer* l = split_divider_->layer()) {
    if (divider_owns_layer_) {
      split_divider_->DestroyLayer();
    } else {
      l->SetOpacity(divider_prev_opacity_);
      l->SetMasksToBounds(divider_prev_masks_to_bounds_);
      l->SetClipRect(divider_prev_clip_rect_);
    }
  }
  divider_modified_ = divider_owns_layer_ = false;
}

void ZanCompactCurtain::SyncShadow(const gfx::Rect* active_vis, int active_cut) {
  if (!shadow_view_) return;
  if (is_in_split_ || !draw_card_shadow_ || !active_vis || active_vis->IsEmpty() ||
      shadow_radius_ <= 0.0f || !frame_color_.has_value()) {
    shadow_view_->SetVisible(false);
    SyncSideShadow(0);
    return;
  }
  gfx::Rect bounds = *active_vis;
  bounds.Outset(kZanCardShadowReach);
  const int r_ceil = static_cast<int>(std::ceil(shadow_radius_));
  const int min_dim = (kZanCardShadowReach + (r_ceil > 0 ? r_ceil : 0)) * 2;
  if (bounds.width() < min_dim || bounds.height() < min_dim) {
    shadow_view_->SetVisible(false);
    SyncSideShadow(active_cut);
    return;
  }
  UpdateNinePatchResource(shadow_radius_, *frame_color_);
  if (shadow_view_->bounds() != bounds) shadow_view_->SetBoundsRect(bounds);
  if (!shadow_view_->GetVisible()) shadow_view_->SetVisible(true);
  SyncSideShadow(active_cut);
}

void ZanCompactCurtain::UpdateNinePatchResource(float radius, SkColor frame_color) {
  const SkColor color = SkColorSetA(
      SK_ColorBLACK,
      CardShadowAlphaForFrame(SkColorGetR(frame_color), SkColorGetG(frame_color),
                              SkColorGetB(frame_color)));
  if (std::fabs(cached_np_radius_ - radius) < 1e-3f &&
      cached_np_shadow_color_ == color) {
    return;
  }
  ui::LayerNinePatch* np = (shadow_view_ && shadow_view_->layer())
                               ? shadow_view_->layer()->AsNinePatch() : nullptr;
  if (!np) return;
  cached_np_radius_ = radius;
  cached_np_shadow_color_ = color;
  const int r_ceil = static_cast<int>(std::ceil(radius));
  const int patch = kZanCardShadowReach + (r_ceil > 0 ? r_ceil : 0);
  const int total = patch * 2 + kNinePatchApertureDip;
  np->UpdateNinePatchLayerImage(
      gfx::CanvasImageSource::MakeImageSkia<CardShadowNinePatchSource>(
          gfx::Size(total, total), radius, color));
  np->UpdateNinePatchLayerAperture(
      gfx::Rect(patch, patch, kNinePatchApertureDip, kNinePatchApertureDip));
  np->UpdateNinePatchLayerBorder(gfx::Rect(patch, patch, patch * 2, patch * 2));
}

void ZanCompactCurtain::SyncSideShadow(int cut_dip) {
  if (!host_ || !host_->GetWidget() || !host_->GetWidget()->GetRootView()) return;
  views::View* side =
      host_->GetWidget()->GetRootView()->GetViewByID(kZanCardSideShadowViewId);
  if (!side || !side->layer()) return;
  ui::Layer* l = side->layer();
  const int vis_h = side->height() - cut_dip;
  if (cut_dip <= 0 || !IsActive() || is_in_split_ || vis_h <= 0) {
    l->SetTransform(gfx::Transform());
    l->SetClipRect(gfx::Rect());
    return;
  }
  gfx::Transform t;
  t.Translate(0.0f, static_cast<float>(cut_dip));
  l->SetTransform(t);
  l->SetClipRect(gfx::Rect(0, 0, side->width(), vis_h));
}

}  // namespace zan
