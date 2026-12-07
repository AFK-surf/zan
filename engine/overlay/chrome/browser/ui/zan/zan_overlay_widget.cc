#include "chrome/browser/ui/zan/zan_overlay_widget.h"

#include <string>
#include <utility>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/strings/escape.h"
#include "base/task/sequenced_task_runner.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/zan/zan_peek_widget.h"
#include "chrome/browser/ui/zan/zan_shell_tag.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/web_contents.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/views/controls/webview/web_contents_set_background_color.h"
#include "ui/views/controls/webview/webview.h"
#include "ui/views/view.h"
#include "url/gurl.h"

#if BUILDFLAG(IS_WIN)
#include <dwmapi.h>
#include "ui/views/win/hwnd_util.h"
#endif

namespace zan {

namespace {

// Gives the window manager a moment to settle activation (e.g. the overlay
// handing focus to a freshly opened Peek) before treating a deactivation as
// "the user clicked back into the browser".
constexpr base::TimeDelta kDeactivationSettleDelay = base::Milliseconds(120);
// Grace window after Show() so Win32 HWND foreground handoff never dismisses
// a freshly opened overlay.
constexpr base::TimeDelta kShowActivationGrace = base::Milliseconds(300);
// Deduplicates identical Show() calls arriving within the same keystroke.
constexpr base::TimeDelta kDuplicateShowWindow = base::Milliseconds(150);

std::string RequestSignature(const base::DictValue& request) {
  const std::string* intent = request.FindString("intent");
  const std::string* scope = request.FindString("scope");
  const std::string* q = request.FindString("initialQuery");
  return (intent ? *intent : "") + "|" + (scope ? *scope : "") + "|" +
         (q ? *q : "");
}

void AppendQueryParam(std::string& url,
                      const char* key,
                      const std::string* value) {
  if (!value || value->empty()) {
    return;
  }
  url += '&';
  url += key;
  url += '=';
  url += base::EscapeQueryParamValue(*value, /*use_plus=*/false);
}

// The first request is encoded into the URL so the overlay page's very first
// frame already renders the requested intent (store.ts reads these params
// synchronously on mount); later requests arrive as "overlay" events.
GURL BuildOverlayUrl(const base::DictValue& request) {
  std::string url = std::string(kZanShellUrl) + "?surface=overlay";
  AppendQueryParam(url, "intent", request.FindString("intent"));
  AppendQueryParam(url, "scope", request.FindString("scope"));
  AppendQueryParam(url, "q", request.FindString("initialQuery"));
  AppendQueryParam(url, "targetWindowId", request.FindString("targetWindowId"));
  return GURL(url);
}

}  // namespace

ZanOverlayWidget::ZanOverlayWidget(
    views::View* anchor_view,
    BrowserWindowInterface* browser,
    tabs::VerticalTabStripStateController* state_controller,
    ZanPeekWidget* peek,
    std::string window_id)
    : anchor_view_(anchor_view),
      browser_(browser),
      state_controller_(state_controller),
      peek_(peek),
      window_id_(std::move(window_id)) {}

ZanOverlayWidget::~ZanOverlayWidget() {
  DestroyWidget();
}

views::Widget* ZanOverlayWidget::GetBrowserWidget() const {
  views::Widget* widget = anchor_view_ ? anchor_view_->GetWidget() : nullptr;
  return widget ? widget->GetTopLevelWidget() : nullptr;
}

bool ZanOverlayWidget::Show(base::DictValue request) {
  views::Widget* browser_widget = GetBrowserWidget();
  if (!browser_ || !browser_widget || !browser_widget->IsVisible()) {
    return false;
  }

  // Fail-open if the overlay WebUI crashed or hit an error page: tear down
  // any zombie widget and let the caller fall back to Chromium's native
  // command (e.g. native Ctrl+T / Ctrl+L), while clearing `unhealthy_` so a
  // later press can retry recreation cleanly.
  if (unhealthy_) {
    unhealthy_ = false;
    DestroyWidget();
    return false;
  }
  if (widget_) {
    content::WebContents* wc = web_view_ ? web_view_->web_contents() : nullptr;
    if (!wc || wc->IsCrashed()) {
      DestroyWidget();
      return false;
    }
  }

  const base::TimeTicks now = base::TimeTicks::Now();
  const std::string sig = RequestSignature(request);
  const bool duplicate_burst =
      IsShowing() && sig == last_show_signature_ &&
      (now - last_show_time_) < kDuplicateShowWindow;

  if (!widget_) {
    EnsureWidget(request);
    content::WebContents* wc = web_view_ ? web_view_->web_contents() : nullptr;
    if (!widget_ || !wc || wc->IsCrashed()) {
      DestroyWidget();
      return false;
    }
  } else if (!duplicate_burst) {
    Dispatch(base::Value(std::move(request)));
  }

  last_show_time_ = now;
  last_show_signature_ = sig;
  show_grace_until_ = now + kShowActivationGrace;

  if (!paint_as_active_lock_) {
    // Keep the browser frame painted active while the overlay owns focus, as
    // bubbles anchored to the frame do.
    paint_as_active_lock_ = browser_widget->LockPaintAsActive();
  }

  SyncBounds();
  widget_->Show();
  widget_->Activate();
  if (web_view_) {
    web_view_->RequestFocus();
    if (content::WebContents* wc = web_view_->web_contents()) {
      wc->Focus();
    }
  }
  return true;
}

bool ZanOverlayWidget::ShowFromHost(const std::string& intent,
                                    const std::string& scope,
                                    const std::string& initial_query) {
  base::DictValue request;
  request.Set("kind", "cmdk");
  request.Set("intent", (intent == "navigate" || intent == "newTab")
                            ? intent
                            : std::string("command"));
  request.Set("scope", scope == "tabs" ? std::string("tabs")
                                       : std::string("all"));
  if (!initial_query.empty()) {
    request.Set("initialQuery", initial_query);
  }
  // Route forwarded overlay commands to exactly this window's sidebar.
  request.Set("targetWindowId", window_id_);
  return Show(std::move(request));
}

bool ZanOverlayWidget::Hide() {
  if (!IsShowing()) {
    return false;
  }
  widget_->Hide();
  paint_as_active_lock_.reset();
  // Lets the overlay page reset its Cmd+K state so the next open starts fresh.
  Dispatch(base::Value());
  return true;
}

bool ZanOverlayWidget::IsShowing() const {
  return widget_ && widget_->IsVisible();
}

base::CallbackListSubscription ZanOverlayWidget::RegisterRequestCallback(
    RequestCallbackList::CallbackType callback) {
  return request_callbacks_.Add(std::move(callback));
}

std::optional<base::DictValue> ZanOverlayWidget::TakePendingRequest() {
  std::optional<base::DictValue> pending = std::move(pending_request_);
  pending_request_.reset();
  return pending;
}

void ZanOverlayWidget::EnsureWidget(const base::DictValue& initial_request) {
  views::Widget* browser_widget = GetBrowserWidget();
  Profile* profile = browser_ ? browser_->GetProfile() : nullptr;
  if (!browser_widget || !profile) {
    return;
  }

  widget_ = std::make_unique<views::Widget>();
  views::Widget::InitParams params(
      views::Widget::InitParams::CLIENT_OWNS_WIDGET,
      views::Widget::InitParams::TYPE_WINDOW_FRAMELESS);
  params.name = "ZanOverlayWidget";
  params.parent = browser_widget->GetNativeView();
  params.context = browser_widget->GetNativeWindow();
  // Provide initial screen bounds at creation time so mixed-DPI monitors on
  // Windows create the HWND on the browser's monitor with the right scale.
  params.bounds = browser_widget->GetClientAreaBoundsInScreen();
  params.opacity = views::Widget::InitParams::WindowOpacity::kTranslucent;
  params.activatable = views::Widget::InitParams::Activatable::kYes;
  params.shadow_type = views::Widget::InitParams::ShadowType::kNone;
  widget_->Init(std::move(params));
  widget_->SetVisibilityChangedAnimationsEnabled(false);

  auto web_view = std::make_unique<views::WebView>(profile);
  web_view->SetBackground(nullptr);
  const GURL url = BuildOverlayUrl(initial_request);
  content::WebContents* wc = web_view->GetWebContents(url);
  if (!wc) {
    widget_.reset();
    return;
  }
  // Tag before the first navigation commits: ZanShellUI binds the privileged
  // ZanHostHandler to whatever tag is present when the WebUI is created.
  ZanShellWebContentsTag::CreateForWebContents(
      wc, browser_.get(), state_controller_.get(), ZanShellSurface::kOverlay,
      this, peek_.get(), window_id_);
  views::WebContentsSetBackgroundColor::CreateForWebContentsWithColor(
      wc, SK_ColorTRANSPARENT);
  Observe(wc);
  web_view->LoadInitialURL(url);
  web_view_ = widget_->SetContentsView(std::move(web_view));

  widget_observations_.AddObservation(widget_.get());
  if (!widget_observations_.IsObservingSource(browser_widget)) {
    browser_widget_ = browser_widget;
    widget_observations_.AddObservation(browser_widget);
  }
}

void ZanOverlayWidget::DestroyWidget() {
  Observe(nullptr);
  widget_observations_.RemoveAllObservations();
  browser_widget_ = nullptr;
  paint_as_active_lock_.reset();
  DetachTagFromSurfaces();
  web_view_ = nullptr;
  pending_request_.reset();
  widget_.reset();
}

void ZanOverlayWidget::DetachTagFromSurfaces() {
  content::WebContents* wc = web_view_ ? web_view_->web_contents() : nullptr;
  if (auto* tag = wc ? ZanShellWebContentsTag::FromWebContents(wc) : nullptr) {
    tag->ClearNativeSurfaces();
  }
}

void ZanOverlayWidget::SyncBounds() {
  views::Widget* browser_widget = GetBrowserWidget();
  if (!widget_ || !browser_widget) {
    return;
  }
  // Cover the whole client area; the overlay page draws its own dimmed
  // backdrop (click-to-dismiss) and centers the 640px palette with CSS.
  widget_->SetBounds(browser_widget->GetClientAreaBoundsInScreen());
  ApplyWindowCorners();
}

void ZanOverlayWidget::ApplyWindowCorners() {
#if BUILDFLAG(IS_WIN)
  views::Widget* browser_widget = GetBrowserWidget();
  if (!widget_ || !browser_widget) {
    return;
  }
  HWND hwnd = views::HWNDForWidget(widget_.get());
  if (!hwnd) {
    return;
  }
  const bool square =
      browser_widget->IsMaximized() || browser_widget->IsFullscreen();
  const DWM_WINDOW_CORNER_PREFERENCE pref =
      square ? DWMWCP_DONOTROUND : DWMWCP_ROUND;
  DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &pref,
                        sizeof(pref));
#endif
}

void ZanOverlayWidget::Dispatch(base::Value payload) {
  if (request_callbacks_.empty()) {
    // The overlay page has not connected yet (first load or a reload): keep
    // the latest open request so its handler can replay it on connect.
    if (payload.is_dict()) {
      pending_request_ = std::move(payload).TakeDict();
    } else {
      pending_request_.reset();
    }
    return;
  }
  request_callbacks_.Notify(payload);
}

void ZanOverlayWidget::HideIfFocusMovedToBrowser() {
  if (!IsShowing() || widget_->IsActive()) {
    return;
  }
  const base::TimeTicks now = base::TimeTicks::Now();
  if (now < show_grace_until_) {
    // Re-check right after the grace window expires so a legitimate click back
    // into the browser during Show() handoff is never silently dropped.
    base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
        FROM_HERE,
        base::BindOnce(&ZanOverlayWidget::HideIfFocusMovedToBrowser,
                       weak_factory_.GetWeakPtr()),
        (show_grace_until_ - now) + base::Milliseconds(16));
    return;
  }
  views::Widget* browser_widget = GetBrowserWidget();
  const bool browser_active = browser_widget && browser_widget->IsActive();
  const bool peek_active = peek_ && peek_->IsActive();
  // Losing focus to another application keeps the overlay; clicking back
  // into this browser window (or handing off to Peek) dismisses it.
  if (browser_active || peek_active) {
    Hide();
  }
}

void ZanOverlayWidget::OnWidgetBoundsChanged(views::Widget* widget,
                                             const gfx::Rect& new_bounds) {
  if (widget == browser_widget_ && IsShowing()) {
    SyncBounds();
  }
}

void ZanOverlayWidget::OnWidgetActivationChanged(views::Widget* widget,
                                                 bool active) {
  if (!IsShowing()) {
    return;
  }
  const bool overlay_deactivated = (widget == widget_.get() && !active);
  const bool browser_activated = (widget == browser_widget_ && active);
  if (!overlay_deactivated && !browser_activated) {
    return;
  }
  // Never hide re-entrantly from inside the activation notification; the
  // native widget keeps touching itself after notifying observers.
  base::SequencedTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(&ZanOverlayWidget::HideIfFocusMovedToBrowser,
                     weak_factory_.GetWeakPtr()),
      kDeactivationSettleDelay);
}

void ZanOverlayWidget::OnWidgetDestroying(views::Widget* widget) {
  if (widget == browser_widget_) {
    // The browser window is going away: tear the overlay down with it so no
    // child widget or WebContents outlives its parent window.
    DestroyWidget();
    return;
  }
  if (widget == widget_.get()) {
    // Closed natively (e.g. by the OS). Keep the Widget object (client-owned)
    // but stop observing it; the next Show() recreates everything.
    Observe(nullptr);
    widget_observations_.RemoveObservation(widget);
    DetachTagFromSurfaces();
    web_view_ = nullptr;
    paint_as_active_lock_.reset();
    base::SequencedTaskRunner::GetCurrentDefault()->DeleteSoon(
        FROM_HERE, std::move(widget_));
  }
}

void ZanOverlayWidget::PrimaryMainFrameRenderProcessGone(
    base::TerminationStatus status) {
  // Never leave a full-window transparent overlay trapping input/Esc if its
  // renderer crashes; tear down immediately and fail open on the next trigger.
  unhealthy_ = true;
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&ZanOverlayWidget::DestroyWidget,
                                weak_factory_.GetWeakPtr()));
}

void ZanOverlayWidget::DidFinishNavigation(
    content::NavigationHandle* navigation_handle) {
  if (navigation_handle && navigation_handle->IsInPrimaryMainFrame() &&
      navigation_handle->IsErrorPage()) {
    unhealthy_ = true;
    base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&ZanOverlayWidget::DestroyWidget,
                                  weak_factory_.GetWeakPtr()));
  }
}

}  // namespace zan
