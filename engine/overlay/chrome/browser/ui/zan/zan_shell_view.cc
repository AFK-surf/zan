#include "chrome/browser/ui/zan/zan_shell_view.h"

#include "base/functional/bind.h"
#include "base/strings/string_number_conversions.h"
#include "build/build_config.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/tabs/vertical_tab_strip_state_controller.h"
#include "chrome/browser/ui/zan/zan_atc.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_overlay_widget.h"
#include "chrome/browser/ui/zan/zan_peek_widget.h"
#include "chrome/browser/ui/zan/zan_shell_tag.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_window_bridge.h"
#include "chrome/browser/ui/zan/zan_window_group.h"
#include "components/input/native_web_keyboard_event.h"
#include "components/sessions/core/session_id.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "third_party/blink/public/common/input/web_input_event.h"
#include "third_party/blink/public/mojom/page/draggable_region.mojom.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/events/keycodes/keyboard_codes.h"
#include "ui/gfx/draggable_region.h"
#include "ui/gfx/geometry/point.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/controls/resize_area_delegate.h"
#include "ui/views/controls/webview/web_contents_set_background_color.h"
#include "url/gurl.h"

namespace zan {

namespace {

bool IsCommandPaletteShortcut(const input::NativeWebKeyboardEvent& event) {
  if (event.GetType() != blink::WebInputEvent::Type::kRawKeyDown) {
    return false;
  }
  const int modifiers = event.GetModifiers();
  if (modifiers & blink::WebInputEvent::kIsAutoRepeat) {
    return false;
  }
  constexpr int kShortcutMask = blink::WebInputEvent::kShiftKey |
                                blink::WebInputEvent::kControlKey |
                                blink::WebInputEvent::kAltKey |
                                blink::WebInputEvent::kMetaKey;
#if BUILDFLAG(IS_MAC)
  constexpr int kExpectedModifier = blink::WebInputEvent::kMetaKey;
#else
  constexpr int kExpectedModifier = blink::WebInputEvent::kControlKey;
#endif
  return event.windows_key_code == ui::VKEY_K &&
         (modifiers & kShortcutMask) == kExpectedModifier;
}

}  // namespace

ZanShellView::ZanShellView(
    BrowserWindowInterface* browser,
    tabs::VerticalTabStripStateController* state_controller,
    views::ResizeAreaDelegate* resize_delegate)
    : views::WebView(browser->GetProfile()),
      browser_(browser),
      state_controller_(state_controller),
      resize_delegate_(resize_delegate),
      window_id_(base::NumberToString(browser->GetSessionID().id())) {
  SetID(kZanShellViewId);
  SetBackground(nullptr);
  SetAcceleratorHandling(views::WebContentsAcceleratorHandling::kEnabled);

  peek_ = std::make_unique<ZanPeekWidget>(this, browser);
  overlay_ = std::make_unique<ZanOverlayWidget>(this, browser, state_controller,
                                                peek_.get(), window_id_);

  // Register native browser shortcuts directly on ZanShellView so Cmd+K /
  // Ctrl+K / Cmd+L / Cmd+T / Cmd+S / Cmd+, work reliably even while the sidebar
  // WebUI is loading, reloading, or crashed.
  shortcut_token_ = RegisterShortcutHandler(
      browser_,
      base::BindRepeating(&ZanShellView::HandleBrowserShortcut,
                          base::Unretained(this)));
#if BUILDFLAG(IS_MAC)
  EnsureMacSettingsMenuRouting();
#endif
  // Initialize Air Traffic Control router in BOTH default and --zan-invar-ui
  // modes as soon as the first host window mounts.
  ZanAtcRouter::GetInstance()->EnsureInitialized();

  if (IsInvarUiEnabled()) {
    invar_host_ = AddChildView(std::make_unique<views::NativeViewHost>());
    invar_sidebar_ = std::make_unique<ZanInvarSidebar>(
        this, browser, state_controller, invar_host_, window_id_);
    if (!invar_sidebar_->Init()) {
      invar_sidebar_.reset();
      // Release shortcut interception so Cmd+L / Cmd+T / Cmd+K fall through to
      // Chromium's native commands rather than opening a legacy WebUI overlay.
      if (shortcut_token_ != 0 && browser_) {
        UnregisterShortcutHandler(browser_, shortcut_token_);
        shortcut_token_ = 0;
      }
      // Fail open so the user always retains a usable address bar if the
      // native GPU shell library is unavailable. Retry in AddedToWidget() in
      // case BrowserView has not registered its toolbar hook yet.
      needs_fallback_toolbar_ = true;
      SetTopToolbarVisible(browser_, true);
    } else if (overlay_) {
      overlay_->SetInvarSidebar(invar_sidebar_.get());
    }
    return;
  }

  content::WebContents* wc = GetWebContents(GURL(kZanShellUrl));
  if (wc) {
    ZanShellWebContentsTag::CreateForWebContents(
        wc, browser, state_controller, ZanShellSurface::kSidebar,
        overlay_.get(), peek_.get(), window_id_, this);
    views::WebContentsSetBackgroundColor::CreateForWebContentsWithColor(
        wc, SK_ColorTRANSPARENT);
    wc->SetSupportsDraggableRegions(true);
    LoadInitialURL(GURL(kZanShellUrl));
  }
}

ZanShellView::~ZanShellView() {
  if (overlay_) {
    overlay_->SetInvarSidebar(nullptr);
  }
  invar_sidebar_.reset();
  invar_host_ = nullptr;
  if (shortcut_token_ != 0 && browser_) {
    UnregisterShortcutHandler(browser_, shortcut_token_);
    shortcut_token_ = 0;
  }
  ClearTopToolbarStateForBrowser(browser_);
  if (content::WebContents* wc = web_contents()) {
    if (auto* tag = ZanShellWebContentsTag::FromWebContents(wc)) {
      tag->ClearNativeSurfaces();
    }
  }
  overlay_.reset();
  peek_.reset();
}

bool ZanShellView::ShowCommandOverlay(const std::string& intent,
                                      const std::string& scope,
                                      const std::string& initial_query) {
  return overlay_ && overlay_->ShowFromHost(intent, scope, initial_query);
}

void ZanShellView::NotifyOverlaySnapshotUpdated() {
  if (overlay_) {
    overlay_->OnSidebarSnapshotUpdated();
  }
}

void ZanShellView::SetToolbarHeightInset(int toolbar_height) {
  top_caption_inset_ = toolbar_height;
  SyncInsetsToTag();
}

bool ZanShellView::ResizeSidebarToWidth(int width) {
  if (!resize_delegate_ || !parent()) {
    return false;
  }
  const int current_width = parent()->width();
  if (current_width <= 0) {
    return false;
  }
  resize_delegate_->OnResize(width - current_width, /*done_resizing=*/true);
  return true;
}

void ZanShellView::SetCaptionWidthInset(int caption_width) {
  leading_caption_inset_ = caption_width;
  SyncInsetsToTag();
}

bool ZanShellView::IsPointInDraggableRegion(
    const gfx::Point& point_in_shell_view) const {
  return draggable_region_.contains(point_in_shell_view.x(),
                                    point_in_shell_view.y());
}

void ZanShellView::SetDraggableRegion(SkRegion region) {
  draggable_region_ = std::move(region);
}

void ZanShellView::Layout(PassKey) {
  LayoutSuperclass<views::WebView>(this);
  if (invar_host_) {
    invar_host_->SetBoundsRect(GetContentsBounds());
  }
  if (invar_sidebar_) {
    invar_sidebar_->OnHostBoundsChanged();
  }
}

void ZanShellView::AddedToWidget() {
  views::WebView::AddedToWidget();
  if (invar_sidebar_) {
    if (!invar_sidebar_->OnAddedToWidget()) {
      if (overlay_) {
        overlay_->SetInvarSidebar(nullptr);
      }
      invar_sidebar_.reset();
      if (shortcut_token_ != 0 && browser_) {
        UnregisterShortcutHandler(browser_, shortcut_token_);
        shortcut_token_ = 0;
      }
      needs_fallback_toolbar_ = true;
    }
  }
  if (needs_fallback_toolbar_) {
    SetTopToolbarVisible(browser_, true);
  }
}

void ZanShellView::RemovedFromWidget() {
  if (invar_sidebar_) {
    invar_sidebar_->OnRemovedFromWidget();
  }
  views::WebView::RemovedFromWidget();
}

void ZanShellView::OnThemeChanged() {
  views::WebView::OnThemeChanged();
  if (invar_sidebar_) {
    invar_sidebar_->PushSnapshot();
  }
}

void ZanShellView::DraggableRegionsChanged(
    const std::vector<blink::mojom::DraggableRegionPtr>& regions,
    content::WebContents* contents) {
  if (contents != web_contents()) {
    return;
  }
  draggable_region_ = gfx::DraggableRegionsToSkRegion(regions);
}

content::KeyboardEventProcessingResult ZanShellView::PreHandleKeyboardEvent(
    content::WebContents* source,
    const input::NativeWebKeyboardEvent& event) {
  if (IsShellEnabled() && IsCommandPaletteShortcut(event) &&
      !IsBrowserShortcutDisabled(browser_, "command_palette") &&
      ShowCommandOverlay("command", "all")) {
    return content::KeyboardEventProcessingResult::HANDLED;
  }
  return views::WebView::PreHandleKeyboardEvent(source, event);
}

void ZanShellView::PrimaryPageChanged(content::Page& page) {
  draggable_region_.setEmpty();
  views::WebView::PrimaryPageChanged(page);
}

void ZanShellView::RenderFrameDeleted(
    content::RenderFrameHost* render_frame_host) {
  if (!web_contents() ||
      render_frame_host == web_contents()->GetPrimaryMainFrame()) {
    draggable_region_.setEmpty();
  }
  views::WebView::RenderFrameDeleted(render_frame_host);
}

void ZanShellView::PrimaryMainFrameRenderProcessGone(
    base::TerminationStatus status) {
  draggable_region_.setEmpty();
  // Fail open: restore Chromium's native top toolbar if the sidebar WebUI
  // crashes so the user is never stranded without an address bar.
  SetTopToolbarVisible(browser_, true);
  content::WebContentsObserver::PrimaryMainFrameRenderProcessGone(status);
}

void ZanShellView::DidFinishNavigation(
    content::NavigationHandle* navigation_handle) {
  if (navigation_handle && navigation_handle->IsInPrimaryMainFrame() &&
      navigation_handle->IsErrorPage()) {
    draggable_region_.setEmpty();
    SetTopToolbarVisible(browser_, true);
  }
  content::WebContentsObserver::DidFinishNavigation(navigation_handle);
}

void ZanShellView::SyncInsetsToTag() {
  if (invar_sidebar_) {
    invar_sidebar_->SetInsets(top_caption_inset_, leading_caption_inset_);
  }
  if (content::WebContents* wc = web_contents()) {
    if (auto* tag = ZanShellWebContentsTag::FromWebContents(wc)) {
      tag->SetCaptionInsets(top_caption_inset_, leading_caption_inset_);
    }
  }
}

bool ZanShellView::HandleBrowserShortcut(const std::string& action) {
  if (!browser_) {
    return false;
  }
  if (action == "toggle_sidebar") {
    if (state_controller_) {
      state_controller_->RequestCollapse(!state_controller_->IsCollapsed());
      return true;
    }
    return false;
  }
  if (!overlay_) {
    return false;
  }
  if (action == "focus_location") {
    std::string initial;
    BrowserWindowInterface* active_browser = browser_;
    if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
      if (ZanWindowGroup* group = mgr->GetGroupForHost(browser_)) {
        if (BrowserWindowInterface* member = group->active_member()) {
          active_browser = member;
        }
      }
    }
    if (TabStripModel* model =
            active_browser ? active_browser->GetTabStripModel() : nullptr) {
      if (content::WebContents* wc = model->GetActiveWebContents()) {
        const GURL& url = wc->GetLastCommittedURL();
        if (url.is_valid() && url.spec() != "about:blank" &&
            url.spec() != "chrome://newtab/") {
          initial = url.spec();
        }
      }
    }
    return overlay_->ShowFromHost("navigate", "all", initial);
  }
  if (action == "command_palette") {
    return overlay_->ShowFromHost("command", "all");
  }
  if (action == "new_tab") {
    return overlay_->ShowFromHost("newTab", "all");
  }
  if (action == "search_tabs") {
    return overlay_->ShowFromHost("command", "tabs");
  }
  if (action == "open_settings") {
    return overlay_->ShowFromHost("settings", "all");
  }
  return false;
}

BEGIN_METADATA(ZanShellView)
END_METADATA

}  // namespace zan
