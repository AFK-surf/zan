#ifndef CHROME_BROWSER_UI_ZAN_ZAN_TOAST_WIDGET_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_TOAST_WIDGET_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/callback_list.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/timer/timer.h"
#include "build/build_config.h"
#include "ui/views/widget/widget_observer.h"

namespace views {
class NativeViewHost;
class Widget;
}  // namespace views

namespace zan {

class ZanInvarLoader;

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

  bool Show(views::Widget* anchor_widget,
            const std::string& message,
            std::optional<uint32_t> space_frame_argb,
            int top_inset_dip = 0,
            std::string action_kind = std::string(),
            std::optional<int> action_tab_id = std::nullopt,
            base::OnceClosure on_action = base::OnceClosure(),
            bool notice = false,
            std::optional<bool> align_left = std::nullopt);
  void Dismiss();
  void DismissActionToast();
  void DismissIfActionTab(int tab_id);
  void DismissIfActionTabRemoved(int tab_id);
  void DismissDrmRetryIfTabNotIn(const std::vector<int>& visible_tab_ids);
  std::optional<int> action_tab_id() const { return action_tab_id_; }

  // Dismisses the oldest active transient toast to free an Invar surface slot
  // when a primary sidebar or overlay attaches at the 32-surface cap.
  static bool ReclaimOneToast();

  // views::WidgetObserver:
  void OnWidgetDestroying(views::Widget* widget) override;
  void OnWidgetBoundsChanged(views::Widget* widget,
                             const gfx::Rect& new_bounds) override;

 private:
#if BUILDFLAG(IS_WIN)
  class ToastPointerRelayHost;
#endif
  static void OnInvokeJsonThunk(void* host_ctx,
                                uint64_t req_id,
                                const char* method,
                                uint32_t method_len,
                                const char* params_json,
                                uint32_t params_len);
  void HandleInvokeJson(const std::string& method);
  void RelayPointerToInvar(int32_t kind, double x, double y, int32_t button);
  bool AcceptsPointerRelay() const {
    return widget_accept_events_ && invar_surface_id_ > 0;
  }
  void RegisterActiveToast();
  void UnregisterActiveToast();
  void DetachInvarSurface();
#if BUILDFLAG(IS_WIN)
  void OnWinRemoteFallback();
#endif
  void PushToastSnapshot(int pad_dip);
  bool Reposition();

  raw_ptr<views::Widget> anchor_widget_ = nullptr;
  std::unique_ptr<views::Widget> widget_;
  raw_ptr<ZanInvarLoader> owner_ = nullptr;
#if BUILDFLAG(IS_WIN)
  base::CallbackListSubscription remote_fallback_sub_;
#endif
  raw_ptr<views::NativeViewHost> invar_host_ = nullptr;
  int32_t invar_surface_id_ = -1;
  bool invar_attached_ = false;
  bool widget_accept_events_ = false;
  std::string message_;
  std::optional<uint32_t> space_frame_argb_;
  int top_inset_dip_ = 0;
  int last_pad_dip_ = -1;
  std::string action_kind_;
  std::optional<int> action_tab_id_;
  base::OnceClosure on_action_;
  // It tells of something that did not go through: an info mark, not a check.
  bool notice_ = false;
  bool align_left_ = false;
  uint64_t show_generation_ = 0;
  base::OneShotTimer dismiss_timer_;
  base::WeakPtrFactory<ZanToastWidget> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_TOAST_WIDGET_H_
