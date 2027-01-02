#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PEEK_WIDGET_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PEEK_WIDGET_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/callback_list.h"
#include "base/functional/callback_forward.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_multi_source_observation.h"
#include "base/scoped_observation.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "build/build_config.h"
#include "chrome/browser/ui/zan/zan_peek_switch.h"
#include "components/zoom/zoom_controller.h"
#include "components/zoom/zoom_observer.h"
#include "content/public/browser/keyboard_event_processing_result.h"
#include "content/public/browser/web_contents_delegate.h"
#include "content/public/common/page_zoom.h"
#include "ui/base/accelerators/accelerator.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/rect.h"
#include "ui/views/controls/webview/unhandled_keyboard_event_handler.h"
#include "ui/views/view_tracker.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_observer.h"

class BrowserWindowInterface;
class GURL;

namespace content {
class JavaScriptDialogManager;
struct Referrer;
class WebContents;
}  // namespace content

namespace url {
class Origin;
}  // namespace url

namespace views {
class View;
class WebView;
}  // namespace views

namespace zan {

class ZanPeekRootView;
class ZanPeekTabArming;
class ZanStandaloneWebContentsHost;
class ZanToastWidget;
enum class SplitHeaderIntent;

// Peek: previews a link in a large rounded floating card above the current
// page without creating a tab.
//
// The card is a frameless translucent `views::Widget` parented to the browser
// window that covers the content area (click beside the card to dismiss), the
// pages behind it see-through and a little smaller meanwhile (ZanPeekBackdrop):
// a 12 DIP rounded card with the header of a Split View pane (as Peek has it)
// over a real views::WebView.
// The WebContents is
// created in the browser window's Profile, so it shares cookies, storage,
// logins and profile-wide extension content scripts with normal tabs. It is
// owned here until it is either discarded (Close) or handed to the tab strip
// intact (PromoteToTab / PromoteToSplit), where TabFeatures attaches the full
// set of tab helpers.
//
// Its life: opening (the page taking no input till it lands), open, closing
// (its widget and page held, muted and taking no input, till the close ends),
// closed. Every step is tied to the Peek it began with (open_generation_,
// closing_generation_), so nothing late or re-entrant acts on another. Here
// it lands and closes at once; the motion between is laid on these steps.
//
// Owned by the sidebar `ZanShellView` of the same browser window.
class ZanPeekWidget : public content::WebContentsDelegate,
                      public views::WidgetObserver,
                      public ui::AcceleratorTarget,
                      public zoom::ZoomObserver {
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

  // The view of the window's pages (its MultiContentsView), which recede behind
  // an open Peek; null when it goes.
  void SetPagesView(views::View* pages);

  // Only http:// and https:// URLs may be previewed.
  static bool IsAllowedUrl(const GURL& url);

  // The Peek owned by `browser`'s window, if any.
  static ZanPeekWidget* FromBrowser(const BrowserWindowInterface* browser);
  // The Peek currently showing `contents`, if any.
  static ZanPeekWidget* FromContents(const content::WebContents* contents);

  // Opens Peek on `url`, or navigates the open Peek to it. Returns false for
  // disallowed URLs or when the browser window is unavailable.
  bool Open(const GURL& url);
  // Same, for a link followed from a page: the load carries that page's
  // `referrer` and `initiator_origin` like a link navigation would. A newly
  // shown Peek grows out of the link at `anchor_in_screen`, else the middle.
  bool Open(const GURL& url,
            const content::Referrer& referrer,
            const std::optional<url::Origin>& initiator_origin,
            std::optional<gfx::Point> anchor_in_screen = std::nullopt,
            bool reassert_focus = false);

  // Dismisses Peek and discards its page. Returns whether it was open. Safe to
  // call from any callback (widget, button, WebContentsDelegate): the widget
  // and WebContents are destroyed asynchronously.
  bool Close();

  // Moves the Peek page (same WebContents, history and state) into the tab
  // strip right after the active tab, optionally activating it, and closes
  // Peek.
  bool PromoteToTab(bool activate = true);

  // Dismiss in place, including when the page asks whether to leave.
  bool RequestClose();

  // Moves the Peek page into the tab strip and puts it in a native Split View
  // next to the active tab, then closes Peek.
  PromoteResult PromoteToSplit();

  // The way back: `page`, a pane of the active Split View, shown in Peek over
  // the page of the other pane. CanReturn: neither pinned nor a Favorite, and
  // one Peek may show (a page in no tab is Peek's own).
  static bool CanReturn(BrowserWindowInterface* browser,
                        content::WebContents* page);
  bool ReturnFromSplit(content::WebContents* page);

  bool IsOpen() const;
  bool IsActive() const;

  base::WeakPtr<ZanPeekWidget> GetWeakPtr();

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
  void BeforeUnloadFired(content::WebContents* source,
                         bool proceed,
                         bool* proceed_to_fire_unload) override;
  void CloseContents(content::WebContents* source) override;
  content::JavaScriptDialogManager* GetJavaScriptDialogManager(
      content::WebContents* source) override;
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
  bool CheckMediaAccessPermission(
      content::RenderFrameHost* render_frame_host,
      const url::Origin& security_origin,
      blink::mojom::MediaStreamType type) override;
  bool CanEnterFullscreenModeForTab(
      content::RenderFrameHost* requesting_frame) override;
  void EnterFullscreenModeForTab(
      content::RenderFrameHost* requesting_frame,
      const blink::mojom::FullscreenOptions& options) override;
  void ExitFullscreenModeForTab(content::WebContents* web_contents) override;
  bool IsFullscreenForTabOrPending(
      const content::WebContents* web_contents) override;
  content::PictureInPictureResult EnterPictureInPicture(
      content::WebContents* web_contents) override;
  void ExitPictureInPicture() override;
  void ContentsZoomChange(bool zoom_in) override;

  // views::WidgetObserver:
  void OnWidgetBoundsChanged(views::Widget* widget,
                             const gfx::Rect& new_bounds) override;
  void OnWidgetActivationChanged(views::Widget* widget, bool active) override;
  void OnWidgetDestroying(views::Widget* widget) override;

  // ui::AcceleratorTarget:
  bool CanHandleAccelerators() const override;
  bool AcceleratorPressed(const ui::Accelerator& accelerator) override;

  // zoom::ZoomObserver:
  void OnZoomControllerDestroyed(zoom::ZoomController* source) override;
  void OnZoomChanged(
      const zoom::ZoomController::ZoomChangedEventData& data) override;

 private:
  views::Widget* GetBrowserWidget() const;
  // The active tab's page, or both pages of its split.
  std::vector<content::WebContents*> GetVisiblePanes() const;
  gfx::Rect GetContentAreaInScreen() const;
  bool EnsureWidget();
  void SyncBounds();
  void ShowAndFocus(bool focus_contents = true);
  void RegisterAcceleratorsOn(views::Widget* target,
                              bool include_window_commands);
  void UnregisterAcceleratorsFrom(views::Widget* target);
  void ReassertFocusIfBrowserTookIt(uint64_t generation);
  struct Opening;
  struct Closing;
  struct Switch;
  class Afterglow;
  void AdoptContents(std::unique_ptr<content::WebContents> contents);
  void EndMotionsBeforeOpen(bool shown);
  // An Open succeeded (`was_shown`: the Peek shown already, taken to another
  // page): a new open generation, shown and focused, opening if it is new.
  void DidOpen(bool was_shown,
               std::optional<gfx::Point> anchor_in_screen,
               bool reassert_focus = false);
  // A Peek shown anew opens: the page takes no input till it lands (when its
  // card reaches its place, or by a deadline of its own). The card grows from
  // `anchor_in_screen` as soon as its window is on screen.
  void BeginOpening(std::optional<gfx::Point> anchor_in_screen);
  void OnLandingDeadline(uint64_t generation);
  // Lands the opening with `generation`; once, and only that opening: the
  // page takes input and focus.
  void OnLanded(uint64_t generation);
  // Ends any opening: the page's input given back.
  void CancelOpening();
  // kMoving: the card moves back when it can; kAtOnce: no motion (the browser
  // window going); kTornDown: the Peek widget is being destroyed natively, the
  // close ends at once, the widget not hidden; kSwitch: the page is in a pane
  // now, the card goes there.
  enum class CloseKind { kMoving, kAtOnce, kTornDown, kSwitch };
  bool CloseInternal(CloseKind kind);
  PromoteResult PromoteToSplit(CloseKind kind);
  // A button of the header; false: it is the header's to do, to the page.
  bool OnHeaderButton(SplitHeaderIntent intent);
  // Open as Tab / Split View from the header buttons: as the other promotions,
  // but the new tab pulses, and the card and the page behind go to their panes.
  void PromoteFromButton(bool split);
  void PromoteToPulsingTab();
  // Between Peek and Split View, both ways: pictures of both pages are put over
  // them, then travel as the page goes. Where that cannot be, it goes at once.
  bool SwitchToSplit();
  void BeginSwitch(bool to_split,
                   content::WebContents* page,
                   content::WebContents* behind);
  void OnSwitchPictures(uint64_t generation, PeekPictures pictures);
  void OnSwitchCovered();
  // Off before the page went anywhere.
  void AbandonSwitch();
  void StartAfterglow(base::WeakPtr<content::WebContents> page,
                      uint64_t generation);
  void OnAfterglowDone(uint64_t generation);
  // The browser window has shown its pages without Peek over them.
  void OnPagesShown(uint64_t generation);
  // How a close ends: its widget hidden; or being destroyed natively (not
  // hidden); or this owner going (not hidden, nothing posted).
  enum class ClosingEnd { kHide, kTornDown, kOwnerGone };
  // Ends the close with `generation`: the root's layers put back at once, the
  // widget and page deleted after this call stack. Only that close.
  void FinishClosing(uint64_t generation,
                     ClosingEnd end = ClosingEnd::kHide);
  // The same, cut short between Peek and Split View: once the browser window,
  // drawn on its own, shows the pages again.
  void FinishClosingOverPages(uint64_t generation);
  void PostDeletePending();
  // Detaches the WebContents from the WebView and this delegate (cancelling
  // its JavaScript dialogs first) and returns ownership to the caller. May
  // return null if a dialog callback re-entered and discarded the page.
  // `detach_view`: false keeps it shown in the WebView (a closing Peek's);
  // `cancel_dialogs`: false where the caller cancelled them already. Any
  // opening ends before the page leaves.
  std::unique_ptr<content::WebContents> TakeContents(
      bool detach_view = true,
      bool cancel_dialogs = true,
      bool for_promote = false);
  // Cancels the Peek page's dialogs with reset_state=true while this is still
  // its delegate. Re-entrancy safe.
  void CancelPageDialogs();
  void AttachStandaloneHost();
  void DetachStandaloneHost(bool for_promote = false);
  bool HasActiveStandaloneModalDialog() const;
  void OnStandaloneModalBlockedChanged(bool blocked);
  void CloseIfFocusMovedToBrowser(uint64_t generation);
  // Esc: leaves the address being edited, else closes Peek immediately.
  void OnEscape();
  void CopyCurrentUrl();
  void OnCopyCurrentUrlVerified(uint64_t contents_generation,
                                std::u16string expected,
                                std::u16string actual);
  void ShowToast(const std::string& message);
  void ReloadPage(bool bypass_cache);
  void GoHistory(int step);
  void ZoomPage(content::PageZoom zoom);
  void FindInPage();
  void PrintPage();
  void SavePage();
  void OpenDevTools(bool show_console);
  void PromoteAndRunCommand(int command_id);
  // Goes where the address typed leads (a search among them); false when
  // nowhere Peek may.
  bool NavigateTyped(const std::u16string& text);
  bool MayCopyUrl() const;
  // Another document in the page's main frame.
  void OnPrimaryPageChanged();
  // A JavaScript dialog of the Peek page closed: give Peek its focus back, as
  // the dialog hands activation to the browser window, which would otherwise
  // read as a click back into the browser.
  void OnPageDialogClosed();
  bool CanPromoteToSplit() const;
  void UpdateControls();
  // No header can be drawn any more: the page goes on as a tab.
  void PromoteWithoutHeader();
  void DeletePending();
  void NotifyStateChanged();

  raw_ptr<views::View> anchor_view_;
  raw_ptr<BrowserWindowInterface> browser_;
  views::ViewTracker pages_;

  std::unique_ptr<content::WebContents> contents_;
  std::unique_ptr<ZanStandaloneWebContentsHost> standalone_host_;
  std::unique_ptr<ZanToastWidget> toast_;
  class PageObserver;
  std::unique_ptr<PageObserver> page_observer_;
  std::unique_ptr<views::Widget> widget_;
  raw_ptr<ZanPeekRootView> root_view_ = nullptr;
  raw_ptr<views::WebView> web_view_ = nullptr;
  raw_ptr<views::Widget> browser_widget_ = nullptr;
  std::unique_ptr<views::Widget::PaintAsActiveLock> paint_as_active_lock_;
#if BUILDFLAG(IS_WIN)
  base::CallbackListSubscription remote_fallback_sub_;
#endif

  // Widgets / WebContents queued for deletion after the current call stack.
  std::vector<std::unique_ptr<views::Widget>> pending_widgets_;
  std::vector<std::unique_ptr<content::WebContents>> pending_contents_;

  views::UnhandledKeyboardEventHandler unhandled_keyboard_event_handler_;
  // Forwards to the app-modal manager and counts the Peek page's open dialogs:
  // while one is up (and as it hands focus back) Peek is not blur-dismissed.
  class PageDialogManager;
  std::unique_ptr<PageDialogManager> dialog_manager_;
  int open_page_dialogs_ = 0;
  bool beforeunload_pending_ = false;
  bool cancelling_page_dialogs_ = false;
  // Bumped whenever `contents_` is created or handed off, so posted work for
  // one Peek page never acts on the next.
  uint64_t contents_generation_ = 0;
  // Bumped by every Open that succeeds (Peek shown, or the shown one taken to
  // another page): a close begun before it never goes on after it.
  uint64_t open_generation_ = 0;
  std::unique_ptr<Opening> opening_;
  uint64_t landing_generation_ = 0;
  base::OneShotTimer landing_deadline_;
  std::unique_ptr<Afterglow> afterglow_;
  uint64_t afterglow_generation_ = 0;
  // The tab to pulse once the close of this generation ended.
  base::WeakPtr<content::WebContents> afterglow_page_;
  uint64_t afterglow_after_ = 0;
  base::OneShotTimer afterglow_deadline_;
  std::unique_ptr<Switch> switch_;
  uint64_t switch_generation_ = 0;
  std::unique_ptr<Closing> closing_;
  uint64_t closing_generation_ = 0;
  base::OneShotTimer closing_deadline_;
  // The open generation whose close is cancelling its page's dialogs: a
  // Close() of that same Peek from a dialog callback is not a second one (a
  // Peek opened since is closed as any).
  std::optional<uint64_t> closing_open_generation_;
  // Arms this window's tabs for Shift+click into Peek.
  std::unique_ptr<ZanPeekTabArming> tab_arming_;
  base::ScopedMultiSourceObservation<views::Widget, views::WidgetObserver>
      widget_observations_{this};
  base::ScopedObservation<zoom::ZoomController, zoom::ZoomObserver>
      zoom_observation_{this};
  base::WeakPtrFactory<ZanPeekWidget> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PEEK_WIDGET_H_
