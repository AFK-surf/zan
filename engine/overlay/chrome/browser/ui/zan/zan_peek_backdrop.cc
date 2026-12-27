#include "chrome/browser/ui/zan/zan_peek_backdrop.h"

#include <algorithm>
#include <string_view>

#include "chrome/browser/ui/zan/zan_frame_theme_view.h"
#include "chrome/browser/ui/zan/zan_inset_corner_masks.h"
#include "chrome/browser/ui/zan/zan_inset_corner_policy.h"
#include "chrome/browser/ui/zan/zan_peek_motion_policy.h"
#include "chrome/browser/ui/zan/zan_sidebar_resize_grip.h"
#include "ui/compositor/layer.h"
#include "ui/compositor/layer_type.h"
#include "ui/gfx/geometry/point_f.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/gfx/geometry/transform.h"
#include "ui/gfx/geometry/transform_util.h"
#include "ui/views/view.h"
#include "ui/views/view_utils.h"
#include "ui/views/widget/widget.h"

namespace zan {

namespace {

// Part of the window's frame, which stays as it is behind the pages. (The
// background is known by its class name, as panes are to the corner masks:
// //chrome/browser/ui/views/frame depends on Zan, not the other way round.)
bool IsFrame(const views::View* view) {
  return view->GetClassMetaData()->type_name() ==
             std::string_view("MultiContentsBackgroundView") ||
         (views::IsViewClass<ZanFrameBackdropView>(view) &&
          view->GetID() != kZanEmptyCanvasViewId) ||
         views::IsViewClass<SidebarResizeGrip>(view);
}

void GiveLayer(views::View* view) {
  if (!view->layer()) {
    view->SetPaintToLayer(ui::LAYER_TEXTURED);
    view->layer()->SetFillsBoundsOpaquely(false);
  }
}

}  // namespace

ZanPeekBackdrop::ZanPeekBackdrop(views::View* pages) {
  if (!pages || !pages->GetWidget()) {
    return;
  }
  pages_.SetView(pages);
  GiveLayer(pages);
  std::vector<ui::Layer*> frame;
  for (views::View* child : pages->children()) {
    if (IsFrame(child)) {
      if (child->layer()) {
        frame.push_back(child->layer());
      }
    } else if (child->GetVisible()) {
      GiveLayer(child);  // else what it paints would stay behind
    }
  }

  group_ = ui::Layer::Create(ui::LAYER_NOT_DRAWN);
  group_->SetName("ZanPeekBackdrop");
  group_->SetBounds(gfx::Rect(pages->size()));
  const auto layers = pages->layer()->children();  // (a copy: it changes)
  pages->layer()->Add(group_.get());
  for (ui::Layer* layer : layers) {
    Slot slot;
    slot.layer = layer->AsWeakPtr();
    for (views::View* child : pages->children()) {
      if (child->layer() == layer) {
        slot.view = std::make_unique<views::ViewTracker>(child);
      }
    }
    order_.push_back(std::move(slot));
    if (!std::ranges::contains(frame, layer)) {
      group_->Add(layer);
    }
  }

  side_shadow_.SetView(pages->GetWidget()->GetRootView()->GetViewByID(
      kZanCardSideShadowViewId));
}

ZanPeekBackdrop::~ZanPeekBackdrop() {
  SetCardSideShadowOpacity(side_shadow_.view(), 1.0f);
  views::View* const pages = pages_.view();
  if (!group_ || !pages || !pages->layer()) {
    return;
  }
  ui::Layer* const parent = pages->layer();
  // As they were, then whatever came since.
  std::vector<ui::Layer*> order;
  for (const Slot& slot : order_) {
    ui::Layer* const layer = slot.view && slot.view->view()
                                 ? slot.view->view()->layer()
                                 : slot.layer.get();
    if (layer &&
        (layer->parent() == group_.get() || layer->parent() == parent)) {
      order.push_back(layer);
    }
  }
  for (ui::Layer* from : {parent, group_.get()}) {
    for (ui::Layer* layer : from->children()) {
      if (layer != group_.get() && !std::ranges::contains(order, layer)) {
        order.push_back(layer);
      }
    }
  }
  for (ui::Layer* layer : order) {
    if (layer->parent() != parent) {
      parent->Add(layer);
    }
    parent->StackAtTop(layer);
  }
}

void ZanPeekBackdrop::Set(double progress, const gfx::Point& center_in_screen,
                          double shown) {
  views::View* const pages = pages_.view();
  if (!group_ || !pages) {
    return;
  }
  const peek_motion::Pages look = peek_motion::PagesBehind(progress);
  const gfx::PointF center(center_in_screen -
                           pages->GetBoundsInScreen().OffsetFromOrigin());
  group_->SetTransform(gfx::TransformAboutPivot(
      center, gfx::Transform::MakeScale(static_cast<float>(look.scale))));
  group_->SetOpacity(static_cast<float>(
      look.opacity * (std::max)(shown, peek_motion::kUnseen)));
  // The card's edge has left the strip: its shadow goes altogether.
  SetCardSideShadowOpacity(side_shadow_.view(),
                           static_cast<float>((1 - progress) * shown));
}

}  // namespace zan
