#ifndef CHROME_BROWSER_UI_ZAN_ZAN_OVERLAY_WIDGET_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_OVERLAY_WIDGET_H_

#include <memory>
#include <optional>
#include <string>

#include "base/callback_list.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/process/kill.h"
#include "base/scoped_multi_source_observation.h"
#include "base/time/time.h"
#include "base/values.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "content/public/browser/web_contents_observer.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_observer.h"

class BrowserWindowInterface;

namespace tabs {
class VerticalTabStripStateController;
}

namespace views {
class NativeViewHost;
class View;
class WebView;
}  // namespace views

namespace zan {

class ZanInvarSidebar;
class ZanPeekWidget;

// Window-level floating Cmd+K surface.
//
// Hosts `chrome://zan-shell.top-chrome/?surface=overlay` in a frameless,
// transparent `views::Widget` parented to the browser window and covering its
// client area, so the shell's unified Cmd+K renders centered across the whole
// BrowserView instead of being clipped inside the sidebar WebView. The
// WebContents is created on first use and kept alive while hidden so every
// later Cmd+K / Cmd+L / Cmd+T opens instantly.
//
// Owned by the sidebar `ZanShellView` of the same browser window.
class ZanOverlayWidget : public views::WidgetObserver,
                         public content::WebContentsObserver {
 public:
  // Receives `ZanOverlayRequest` dicts, or a none Value when the overlay hides.
  using RequestCallbackList =
      base::RepeatingCallbackList<void(const base::Value&)>;

  ZanOverlayWidget(views::View* anchor_view,
                   BrowserWindowInterface* browser,
                   tabs::VerticalTabStripStateController* state_controller,
                   ZanPeekWidget* peek,
                   std::string window_id);
  ZanOverlayWidget(const ZanOverlayWidget&) = delete;
  ZanOverlayWidget& operator=(const ZanOverlayWidget&) = delete;
  ~ZanOverlayWidget() override;

  // Shows the overlay (creating it on first use) and forwards `request`
  // (`{kind:"cmdk", intent, scope?, initialQuery?, targetWindowId?}`) to the
  // overlay page. Returns false when the browser window is not available.
  bool Show(base::DictValue request);

  // Entry point for host-side triggers that are not the sidebar page, e.g.
  // the base engine's (2B) browser accelerators for Cmd+K / Cmd+L / Cmd+T
  // while a web page has focus. `intent` is "command" | "navigate" | "newTab"
  // (anything else falls back to "command"), `scope` is "all" | "tabs", and
  // `initial_query` pre-fills the palette (e.g. the active URL for Cmd+L).
  bool ShowFromHost(const std::string& intent,
                    const std::string& scope,
                    const std::string& initial_query = std::string());

  // Hides the overlay and tells the overlay page to reset. Returns whether it
  // was showing. Never destroys the WebContents, so it is safe to call from
  // the overlay page's own message handler.
  bool Hide();

  bool IsShowing() const;
  void SetInvarSidebar(ZanInvarSidebar* sidebar);
  void OnSidebarSnapshotUpdated();

  // Called by the overlay page's `ZanHostHandler` once its JavaScript is
  // allowed. Requests that arrive while nothing is subscribed are kept in
  // `pending_request_` and handed out by `TakePendingRequest()`.
  base::CallbackListSubscription RegisterRequestCallback(
      RequestCallbackList::CallbackType callback);
  std::optional<base::DictValue> TakePendingRequest();

  // views::WidgetObserver:
  void OnWidgetBoundsChanged(views::Widget* widget,
                             const gfx::Rect& new_bounds) override;
  void OnWidgetActivationChanged(views::Widget* widget, bool active) override;
  void OnWidgetDestroying(views::Widget* widget) override;

  // content::WebContentsObserver:
  void PrimaryMainFrameRenderProcessGone(
      base::TerminationStatus status) override;
  void DidFinishNavigation(content::NavigationHandle* navigation_handle) override;

 private:
  static const ZanInvarHostVtable& GetInvarVtable();
  static void OnInvarInvokeJsonThunk(void* host_ctx,
                                     uint64_t req_id,
                                     const char* method,
                                     uint32_t method_len,
                                     const char* params_json,
                                     uint32_t params_len);
  static void OnInvarSetDragRectsThunk(void* host_ctx,
                                       const ZanInvarRect* rects,
                                       uint32_t count);
  static void OnInvarUnhandledKeyThunk(void* host_ctx,
                                       uint32_t key_code,
                                       uint32_t mods);

  views::Widget* GetBrowserWidget() const;
  void EnsureWidget(const base::DictValue& initial_request);
  void DestroyWidget();
  void ReleaseHiddenInvarOverlay();
  void DetachTagFromSurfaces();
  void PushInvarOverlayState(const base::DictValue& request, bool open);
  void HandleInvarInvoke(uint64_t req_id,
                         const std::string& method,
                         const std::string& params_json);
  void SyncBounds();
  void ApplyWindowCorners();
  void Dispatch(base::Value payload);
  bool HideInternal(bool restore_member_focus);
  void HideIfFocusMovedToBrowser();

  raw_ptr<views::View> anchor_view_;
  raw_ptr<BrowserWindowInterface> browser_;
  raw_ptr<tabs::VerticalTabStripStateController> state_controller_;
  raw_ptr<ZanPeekWidget> peek_;
  const std::string window_id_;

  std::unique_ptr<views::Widget> widget_;
  raw_ptr<views::WebView> web_view_ = nullptr;
  raw_ptr<views::NativeViewHost> invar_host_ = nullptr;
  raw_ptr<ZanInvarSidebar> invar_sidebar_ = nullptr;
  int32_t invar_surface_id_ = -1;
  bool invar_attached_ = false;
  uint64_t overlay_open_seq_ = 0;
  base::DictValue last_overlay_request_;
  raw_ptr<views::Widget> browser_widget_ = nullptr;
  std::unique_ptr<views::Widget::PaintAsActiveLock> paint_as_active_lock_;

  base::TimeTicks show_grace_until_;
  base::TimeTicks last_show_time_;
  std::string last_show_signature_;
  bool unhealthy_ = false;

  RequestCallbackList request_callbacks_;
  std::optional<base::DictValue> pending_request_;

  base::ScopedMultiSourceObservation<views::Widget, views::WidgetObserver>
      widget_observations_{this};
  base::WeakPtrFactory<ZanOverlayWidget> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_OVERLAY_WIDGET_H_
