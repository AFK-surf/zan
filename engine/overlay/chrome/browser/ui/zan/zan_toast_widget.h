#ifndef CHROME_BROWSER_UI_ZAN_ZAN_TOAST_WIDGET_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_TOAST_WIDGET_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>

#include "base/memory/raw_ptr.h"
#include "base/timer/timer.h"
#include "ui/views/widget/widget_observer.h"

namespace views {
class NativeViewHost;
class Widget;
}  // namespace views

namespace zan {

// Lightweight, non-activating, click-through native GPU toast pill anchored to
// the top-trailing corner of the active browser window (e.g. "Copied current
// URL!" on Ctrl+Shift+C / Cmd+Shift+C). Visible UI is rendered 100% by
// Pion + Invar (`kind = "toast"`), while this class owns only the native
// translucent popup window, screen placement, and lifecycle timer.
class ZanToastWidget : public views::WidgetObserver {
 public:
  ZanToastWidget();
  ZanToastWidget(const ZanToastWidget&) = delete;
  ZanToastWidget& operator=(const ZanToastWidget&) = delete;
  ~ZanToastWidget() override;

  void Show(views::Widget* anchor_widget,
            const std::string& message,
            std::optional<uint32_t> space_frame_argb,
            int top_inset_dip = 0);
  void Dismiss();

  // Dismisses the oldest active transient toast to free an Invar surface slot
  // when a primary sidebar or overlay attaches at the 32-surface cap.
  static bool ReclaimOneToast();

  // views::WidgetObserver:
  void OnWidgetDestroying(views::Widget* widget) override;
  void OnWidgetBoundsChanged(views::Widget* widget,
                             const gfx::Rect& new_bounds) override;

 private:
  void RegisterActiveToast();
  void UnregisterActiveToast();
  void DetachInvarSurface();
  void PushToastSnapshot(int pad_dip);
  bool Reposition();

  raw_ptr<views::Widget> anchor_widget_ = nullptr;
  std::unique_ptr<views::Widget> widget_;
  raw_ptr<views::NativeViewHost> invar_host_ = nullptr;
  int32_t invar_surface_id_ = -1;
  bool invar_attached_ = false;
  std::string message_;
  std::optional<uint32_t> space_frame_argb_;
  int top_inset_dip_ = 0;
  int last_pad_dip_ = -1;
  base::OneShotTimer dismiss_timer_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_TOAST_WIDGET_H_
