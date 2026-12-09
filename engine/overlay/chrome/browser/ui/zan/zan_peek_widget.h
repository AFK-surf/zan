#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PEEK_WIDGET_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PEEK_WIDGET_H_

#include <memory>
#include <vector>

#include "base/callback_list.h"
#include "base/functional/callback_forward.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_multi_source_observation.h"
#include "base/scoped_observation.h"
#include "base/values.h"
#include "chrome/browser/ui/browser_window/public/browser_collection_observer.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "content/public/browser/web_contents_delegate.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/controls/webview/unhandled_keyboard_event_handler.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_observer.h"

class Profile;
class BrowserWindowInterface;
class GURL;

namespace content {
class WebContents;
}

namespace views {
class View;
class WebView;
}  // namespace views

namespace zan {

class ZanPeekRootView;

// Arc-style Peek: previews a link in a large rounded floating card above the
// current page without creating a tab.
//
// The card is a frameless translucent `views::Widget` parented to the browser
// window that covers the content area with a dimmed veil (click to dismiss)
// and centers a card at ~84% of it: a native control bar (Open as Tab, Split
// View, Close) above a real `views::WebView`. The WebContents is created in
// the browser window's Profile, so it shares cookies, storage, logins and
// profile-wide extension content scripts with normal tabs. It is owned here
// until it is either discarded (Close) or handed to the tab strip intact
// (PromoteToTab / PromoteToSplit), where TabFeatures attaches the full set of
// tab helpers.
//
// Owned by the sidebar `ZanShellView` of the same browser window.
class ZanPeekWidget : public content::WebContentsDelegate,
                      public views::WidgetObserver,
                      public BrowserCollectionObserver {
 public:
  enum class PromoteResult {
    kOk,
    kNotOpen,
    kNoActiveTab,
    kActiveTabAlreadySplit,
  };

  ZanPeekWidget(views::View* anchor_view, BrowserWindowInterface* browser);
  ZanPeekWidget(const ZanPeekWidget&) = delete;
  ZanPeekWidget& operator=(const ZanPeekWidget&) = delete;
  ~ZanPeekWidget() override;

  // Only http:// and https:// URLs may be previewed.
  static bool IsAllowedUrl(const GURL& url);

  // Opens Peek on `url`, or navigates the open Peek to it. Returns false for
  // disallowed URLs or when the browser window is unavailable.
  bool Open(const GURL& url);

  // Dismisses Peek and discards its page. Returns whether it was open. Safe to
  // call from any callback (widget, button, WebContentsDelegate): the widget
  // and WebContents are destroyed asynchronously.
  bool Close();

  // Moves the Peek page (same WebContents, history and state) into the tab
  // strip right after the active tab, optionally activating it, and closes
  // Peek.
  bool PromoteToTab(bool activate = true);

  // User-initiated dismissal (Close button, backdrop click, Esc): if the page
  // has an active beforeunload handler (unsaved form/editor), promotes it to an
  // active tab and invokes native tab close confirmation instead of silently
  // discarding user input.
  bool RequestClose();

  // Moves the Peek page into the tab strip and puts it in a native Split View
  // next to the active tab, then closes Peek.
  PromoteResult PromoteToSplit();

  bool IsOpen() const;
  bool IsActive() const;

  // `{open, url, title, loading}` for `ZanSnapshot.peek`.
  base::DictValue SerializeState();

  base::CallbackListSubscription RegisterStateChangedCallback(
      base::RepeatingClosure callback);

  // content::WebContentsDelegate:
  content::WebContents* OpenURLFromTab(
      content::WebContents* source,
      const content::OpenURLParams& params,
      base::OnceCallback<void(content::NavigationHandle&)>
          navigation_handle_callback) override;
  content::WebContents* AddNewContents(
      content::WebContents* source,
      std::unique_ptr<content::WebContents> new_contents,
      const GURL& target_url,
      WindowOpenDisposition disposition,
      const blink::mojom::WindowFeatures& window_features,
      bool user_gesture,
      bool* was_blocked) override;
  void NavigationStateChanged(content::WebContents* source,
                              content::InvalidateTypes changed_flags) override;
  void LoadingStateChanged(content::WebContents* source,
                           bool should_show_loading_ui) override;
  void CloseContents(content::WebContents* source) override;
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
  bool CheckMediaAccessPermission(
      content::RenderFrameHost* render_frame_host,
      const url::Origin& security_origin,
      blink::mojom::MediaStreamType type) override;

  // views::WidgetObserver:
  void OnWidgetBoundsChanged(views::Widget* widget,
                             const gfx::Rect& new_bounds) override;
  void OnWidgetActivationChanged(views::Widget* widget, bool active) override;
  void OnWidgetDestroying(views::Widget* widget) override;

  // BrowserCollectionObserver:
  void OnBrowserClosed(BrowserWindowInterface* browser) override;

 private:
  BrowserWindowInterface* ResolveActiveBrowser() const;
  BrowserWindowInterface* GetTargetBrowser() const;
  views::Widget* GetBrowserWidget() const;
  views::Widget* GetActiveMemberWidget() const;
  void OnActiveProfileChanged(BrowserWindowInterface* host,
                              Profile* active_profile);
  gfx::Rect GetContentAreaInScreen() const;
  bool EnsureWidget();
  void SyncBounds();
  void ShowAndFocus();
  // Detaches the WebContents from the WebView and this delegate and returns
  // ownership to the caller.
  std::unique_ptr<content::WebContents> TakeContents();
  void CloseIfFocusMovedToBrowser();
  bool CanPromoteToSplit() const;
  void UpdateControls();
  void DeletePending();
  void NotifyStateChanged();

  raw_ptr<views::View> anchor_view_;
  raw_ptr<BrowserWindowInterface> browser_;
  // Active Host or Route D Member browser whose Profile created `contents_`.
  // Strictly pinned for the lifetime of an open Peek so Promote/Navigation
  // never cross Profile boundaries.
  raw_ptr<BrowserWindowInterface> target_browser_ = nullptr;
  raw_ptr<views::Widget> target_widget_ = nullptr;

  std::unique_ptr<content::WebContents> contents_;
  std::unique_ptr<views::Widget> widget_;
  raw_ptr<ZanPeekRootView> root_view_ = nullptr;
  raw_ptr<views::WebView> web_view_ = nullptr;
  raw_ptr<views::Widget> browser_widget_ = nullptr;
  std::unique_ptr<views::Widget::PaintAsActiveLock> paint_as_active_lock_;

  // Widgets / WebContents queued for deletion after the current call stack.
  std::vector<std::unique_ptr<views::Widget>> pending_widgets_;
  std::vector<std::unique_ptr<content::WebContents>> pending_contents_;

  views::UnhandledKeyboardEventHandler unhandled_keyboard_event_handler_;
  base::RepeatingClosureList state_changed_callbacks_;
  base::CallbackListSubscription window_group_subscription_;
  base::ScopedObservation<GlobalBrowserCollection, BrowserCollectionObserver>
      browser_collection_observation_{this};
  base::ScopedMultiSourceObservation<views::Widget, views::WidgetObserver>
      widget_observations_{this};
  base::WeakPtrFactory<ZanPeekWidget> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PEEK_WIDGET_H_
