#include "chrome/browser/ui/zan/zan_compact_topbar_clip.h"

#include <algorithm>
#include <utility>

#include "ui/compositor/layer_type.h"
#include "ui/gfx/geometry/point.h"

namespace zan {

namespace {
gfx::Rect ToGfxRect(const CompactHeaderRect& r) {
  return gfx::Rect(r.x, r.y, r.width, r.height);
}
}  // namespace

ZanCompactTopbarWebClip::ZanCompactTopbarWebClip() = default;
ZanCompactTopbarWebClip::~ZanCompactTopbarWebClip() { TearDown(); }

void ZanCompactTopbarWebClip::SetContainerCornersCallback(
    ContainerCornersCallback cb) {
  set_container_corners_cb_ = std::move(cb);
}

void ZanCompactTopbarWebClip::Sync(int topbar_bottom_dip,
                                   bool is_translucent_theme,
                                   bool split_drop_preview_active,
                                   const std::vector<Target>& targets) {
  topbar_bottom_dip_ = topbar_bottom_dip;
  is_translucent_theme_ = is_translucent_theme;
  split_drop_preview_active_ = split_drop_preview_active;

  for (auto it = slots_.begin(); it != slots_.end();) {
    const views::View* c = (*it)->container;
    const bool keep = std::any_of(
        targets.begin(), targets.end(),
        [c](const Target& t) { return t.container.get() == c; });
    if (!keep) {
      TearDownSlot(it->get(), /*restore_corners=*/true);
      if ((*it)->container) (*it)->container->RemoveObserver(this);
      it = slots_.erase(it);
    } else {
      ++it;
    }
  }

  for (const Target& t : targets) {
    if (!t.container) continue;
    Slot* slot = FindSlot(t.container.get());
    if (!slot) {
      auto created = std::make_unique<Slot>();
      created->container = t.container.get();
      t.container->AddObserver(this);
      slot = created.get();
      slots_.push_back(std::move(created));
    }
    slot->visual_radii = t.visual_radii;
    slot->restore_radii = t.restore_radii;
    ApplySlot(slot);
  }
}

void ZanCompactTopbarWebClip::TearDown() {
  for (auto& slot : slots_) {
    TearDownSlot(slot.get(), /*restore_corners=*/true);
    if (slot->container) slot->container->RemoveObserver(this);
  }
  slots_.clear();
}

bool ZanCompactTopbarWebClip::IsSuppressingContainerCorners(
    const views::View* container) const {
  const Slot* slot = container ? FindSlot(container) : nullptr;
  return slot && slot->clip_active;
}

void ZanCompactTopbarWebClip::OnViewBoundsChanged(views::View* observed_view) {
  if (!updating_layers_) ApplySlot(FindSlot(observed_view));
}

void ZanCompactTopbarWebClip::OnViewLayerBoundsSet(views::View* observed_view) {
  if (!updating_layers_) ApplySlot(FindSlot(observed_view));
}

void ZanCompactTopbarWebClip::OnViewVisibilityChanged(
    views::View* observed_view, views::View*, bool) {
  if (!updating_layers_) ApplySlot(FindSlot(observed_view));
}

void ZanCompactTopbarWebClip::OnViewIsDeleting(views::View* observed_view) {
  for (auto it = slots_.begin(); it != slots_.end(); ++it) {
    if ((*it)->container == observed_view) {
      observed_view->RemoveObserver(this);
      slots_.erase(it);
      return;
    }
  }
}

ZanCompactTopbarWebClip::Slot* ZanCompactTopbarWebClip::FindSlot(
    const views::View* container) const {
  for (const auto& slot : slots_) {
    if (slot->container == container) return slot.get();
  }
  return nullptr;
}

void ZanCompactTopbarWebClip::ApplySlot(Slot* slot) {
  if (!slot || !slot->container) return;
  views::View* container = slot->container;
  if (!container->GetVisible() || container->bounds().IsEmpty()) {
    TearDownSlot(slot, /*restore_corners=*/true);
    return;
  }

  gfx::Point origin_in_widget;
  views::View::ConvertPointToWidget(container, &origin_in_widget);
  const CompactTopbarWebClipGeometry geom = ComputeCompactTopbarWebClip(
      topbar_bottom_dip_, origin_in_widget.y(), container->bounds().width(),
      container->bounds().height(), is_translucent_theme_,
      split_drop_preview_active_);
  if (!geom.active) {
    TearDownSlot(slot, /*restore_corners=*/true);
    return;
  }

  updating_layers_ = true;
  const bool newly_activated = !slot->clip_active;
  if (newly_activated) {
    if (!container->layer()) {
      container->SetPaintToLayer(ui::LAYER_NOT_DRAWN);
      slot->owns_container_layer = true;
    }
    ui::Layer* container_layer = container->layer();
    if (!container_layer) {
      slot->owns_container_layer = false;
      updating_layers_ = false;
      return;
    }
    slot->prev_clip_rect = container_layer->clip_rect();
    slot->prev_masks_to_bounds = container_layer->GetMasksToBounds();
    slot->prev_rounded_corners = container_layer->rounded_corner_radii();
    slot->prev_is_fast_rounded_corner =
        container_layer->is_fast_rounded_corner();
    slot->clip_active = true;
  }

  ui::Layer* container_layer = container->layer();
  if (!container_layer) {
    slot->owns_container_layer = false;
    slot->clip_active = false;
    updating_layers_ = false;
    return;
  }
  container_layer->SetClipRect(ToGfxRect(geom.clip_rect));
  container_layer->SetMasksToBounds(true);
  container_layer->SetRoundedCornerRadius(slot->visual_radii);
  container_layer->SetIsFastRoundedCorner(true);
  updating_layers_ = false;
  if (newly_activated && set_container_corners_cb_) {
    set_container_corners_cb_.Run(container, gfx::RoundedCornersF());
  }
}

void ZanCompactTopbarWebClip::TearDownSlot(Slot* slot, bool restore_corners) {
  if (!slot || !slot->clip_active) return;
  updating_layers_ = true;
  views::View* container = slot->container;
  if (container && container->layer()) {
    if (slot->owns_container_layer) {
      container->DestroyLayer();
    } else {
      ui::Layer* container_layer = container->layer();
      container_layer->SetClipRect(slot->prev_clip_rect);
      container_layer->SetMasksToBounds(slot->prev_masks_to_bounds);
      container_layer->SetRoundedCornerRadius(slot->prev_rounded_corners);
      container_layer->SetIsFastRoundedCorner(
          slot->prev_is_fast_rounded_corner);
    }
  }
  slot->owns_container_layer = false;
  slot->clip_active = false;
  updating_layers_ = false;
  if (restore_corners && container && set_container_corners_cb_) {
    set_container_corners_cb_.Run(container, slot->restore_radii);
  }
}

}  // namespace zan
