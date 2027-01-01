#ifndef CHROME_BROWSER_UI_ZAN_ZAN_LIVE_PAGES_OVERLAY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_LIVE_PAGES_OVERLAY_H_

#include <memory>
#include <string>
#include <string_view>

#include "base/callback_list.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "chrome/browser/ui/zan/zan_standalone_web_contents_host.h"
#include "content/public/browser/web_contents_delegate.h"
#include "ui/views/controls/webview/unhandled_keyboard_event_handler.h"
#include "ui/views/view.h"
#include "ui/views/view_observer.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_observer.h"

class BrowserWindowInterface;
namespace blink {
class WebMouseWheelEvent;
}
namespace content {
class WebContents;
}
namespace gfx {
class Point;
}
namespace views {
class WebView;
}  // namespace views

namespace zan {

class ZanLivePagesPool;

class ZanLivePagesOverlay final : public content::WebContentsDelegate,
                                  public views::ViewObserver,
                                  public views::WidgetObserver {
 public:
  static ZanLivePagesOverlay* ForBrowser(BrowserWindowInterface* browser);
  static ZanLivePagesOverlay* FromContents(const content::WebContents* wc);

  explicit ZanLivePagesOverlay(BrowserWindowInterface* browser);
  ZanLivePagesOverlay(const ZanLivePagesOverlay&) = delete;
  ZanLivePagesOverlay& operator=(const ZanLivePagesOverlay&) = delete;
  ~ZanLivePagesOverlay() override;

  bool IsOpen() const { return contents_ != nullptr; }
  bool IsModalLocked() const;
  const std::string& active_pin_id() const { return active_pin_id_; }
  bool CanPinToSplit() const;

  std::string_view OpenPin(const std::string& pin_id,
                           const std::string& url_hint = {});
  void CloseOverlay(bool unload = false, bool restore_focus = true);
  std::string_view PinToSplit(const std::string& pin_id = {});
  std::string_view OpenAsTab(const std::string& pin_id = {});
  void Reposition();
  void NotifyThemeChanged();

  // content::WebContentsDelegate:
  content::WebContents* OpenURLFromTab(
      content::WebContents* source,
      const content::OpenURLParams& params,
      base::OnceCallback<void(content::NavigationHandle&)> cb) override;
  content::WebContents* AddNewContents(
      content::WebContents* source,
      std::unique_ptr<content::WebContents> new_contents,
      const GURL& target_url,
      WindowOpenDisposition disposition,
      const blink::mojom::WindowFeatures& window_features,
      bool user_gesture,
      bool* was_blocked) override;
  content::KeyboardEventProcessingResult PreHandleKeyboardEvent(
      content::WebContents* source,
      const input::NativeWebKeyboardEvent& event) override;
  bool HandleKeyboardEvent(content::WebContents* source,
                           const input::NativeWebKeyboardEvent& event) override;
  void RunFileChooser(content::RenderFrameHost* render_frame_host,
                      scoped_refptr<content::FileSelectListener> listener,
                      const blink::mojom::FileChooserParams& params) override;
  void EnumerateDirectory(content::WebContents* web_contents,
                          scoped_refptr<content::FileSelectListener> listener,
                          const base::FilePath& path) override;
  void RequestMediaAccessPermission(
      content::WebContents* web_contents,
      const content::MediaStreamRequest& request,
      content::MediaResponseCallback callback) override;
  bool CheckMediaAccessPermission(content::RenderFrameHost* render_frame_host,
                                  const url::Origin& security_origin,
                                  blink::mojom::MediaStreamType type) override;
  bool CanEnterFullscreenModeForTab(
      content::RenderFrameHost* requesting_frame) override;
  void EnterFullscreenModeForTab(
      content::RenderFrameHost* requesting_frame,
      const blink::mojom::FullscreenOptions& options) override;
  content::PictureInPictureResult EnterPictureInPicture(
      content::WebContents* web_contents) override;
  void CloseContents(content::WebContents* source) override;

  // views::ViewObserver:
  void OnViewBoundsChanged(views::View* observed_view) override;
  void OnViewIsDeleting(views::View* observed_view) override;

  // views::WidgetObserver:
  void OnWidgetBoundsChanged(views::Widget*, const gfx::Rect&) override;
  void OnWidgetDestroying(views::Widget*) override;

 private:
  class ModalFileSelectListener;
  class ScrimView;

  bool EnsureWidget();
  void DestroyWidgetSafely();
  std::unique_ptr<content::WebContents> DetachOwnedContents(bool for_promote);
  std::unique_ptr<content::WebContents> AcquireOwnedContents(
      ZanLivePagesPool* pool,
      const std::string& pin_id,
      const std::string& fallback_url);
  std::unique_ptr<content::WebContents> CreateLiveContents(
      const std::string& pin_id,
      const std::string& url_str);
  bool PromoteActiveForBrowserDelegate();
  void AutoPromoteAndRun(int command_id);
  void OnScrimOutsideClick();
  void ForwardWheelToBasePage(const gfx::Point& screen_pt,
                              blink::WebMouseWheelEvent wheel);
  void OnPoolChanged();
  void OnModalLockDelta(int delta);
  base::ScopedClosureRunner AcquireModalLock();
  int GetNetSplitWidthDip() const;

  raw_ptr<BrowserWindowInterface> browser_;
  std::unique_ptr<views::Widget> widget_;
  raw_ptr<ScrimView> scrim_ = nullptr;
  raw_ptr<views::View> card_host_ = nullptr;
  raw_ptr<views::WebView> web_view_ = nullptr;
  std::unique_ptr<content::WebContents> contents_;
  std::string active_pin_id_;
  ZanStandaloneWebContentsHost standalone_host_;
  views::UnhandledKeyboardEventHandler unhandled_keyboard_event_handler_;
  int modal_lock_count_ = 0;
  base::ScopedObservation<views::View, views::ViewObserver>
      contents_container_obs_{this};
  base::ScopedObservation<views::Widget, views::WidgetObserver>
      browser_widget_obs_{this};
  base::CallbackListSubscription pool_sub_;
  base::WeakPtrFactory<ZanLivePagesOverlay> weak_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_LIVE_PAGES_OVERLAY_H_
