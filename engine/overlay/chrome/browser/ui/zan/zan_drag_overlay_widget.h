#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DRAG_OVERLAY_WIDGET_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DRAG_OVERLAY_WIDGET_H_

#include <cstdint>
#include <memory>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_multi_source_observation.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_observer.h"

namespace views {
class NativeViewHost;
}

namespace zan {

// Passive, non-activating, click-through translucent native GPU overlay
// (`kind = "drag_overlay"`) covering the browser client area during tab drag.
class ZanDragOverlayWidget : public views::WidgetObserver {
 public:
  ZanDragOverlayWidget();
  ZanDragOverlayWidget(const ZanDragOverlayWidget&) = delete;
  ZanDragOverlayWidget& operator=(const ZanDragOverlayWidget&) = delete;
  ~ZanDragOverlayWidget() override;

  void SetOnExternalHideCallback(base::RepeatingClosure cb);
  bool Update(views::Widget* browser_widget,
              base::DictValue drag_payload,
              uint64_t drag_seq = 0);
  void FinishAndHide(base::DictValue inactive_payload);
  void HideImmediately();
  bool IsShowing() const;
  static bool ReclaimOneHidden();

  // views::WidgetObserver:
  void OnWidgetDestroying(views::Widget* widget) override;
  void OnWidgetBoundsChanged(views::Widget* widget,
                             const gfx::Rect& new_bounds) override;
  void OnWidgetVisibilityChanged(views::Widget* widget, bool visible) override;
  void OnWidgetActivationChanged(views::Widget* widget, bool active) override;

 private:
  bool EnsureWidget(views::Widget* browser_widget);
  void DestroyWidget();
  void DetachInvarSurface();
  bool SyncBounds();
  void PushDragPayload(base::DictValue drag_payload);
  void KickVsyncPump();
  void NotifyExternalHide();
  void PostExternalHide();
  void ApplyExternalHide(uint64_t gen);
  void PushResetPayload();
  void PresentNow(bool no_dwm_flush = false);
  void ReleaseHiddenSurface();
  void RegisterHidden();
  void UnregisterHidden();

  raw_ptr<views::Widget> browser_widget_ = nullptr;
  std::unique_ptr<views::Widget> widget_;
  raw_ptr<views::NativeViewHost> invar_host_ = nullptr;
  int32_t invar_surface_id_ = -1;
  bool invar_attached_ = false;
  uint64_t attach_failed_seq_ = 0;
  // Bumped by every Update(): an external hide posted before it never hides the overlay it shows.
  uint64_t external_hide_gen_ = 0;
  bool in_present_now_ = false;
  std::string last_pushed_json_;
  base::RepeatingClosure on_external_hide_;
  base::OneShotTimer hide_timer_;
  base::OneShotTimer reclaim_timer_;
  base::ScopedMultiSourceObservation<views::Widget, views::WidgetObserver>
      widget_observations_{this};
  base::WeakPtrFactory<ZanDragOverlayWidget> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DRAG_OVERLAY_WIDGET_H_
