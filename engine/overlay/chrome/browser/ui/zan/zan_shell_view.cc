#include "chrome/browser/ui/zan/zan_shell_view.h"

#include "base/functional/bind.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "build/build_config.h"
#if BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_CHROMEOS)
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/ui/browser_commands.h"
#else
#include "chrome/browser/profiles/profile.h"
#include "chrome/common/pref_names.h"
#include "components/prefs/pref_service.h"
#endif
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/tabs/vertical_tab_strip_state_controller.h"
#include "chrome/browser/ui/zan/zan_extensions_policy.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_overlay_widget.h"
#include "chrome/browser/ui/zan/zan_peek_widget.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_toast_policy.h"
#include "chrome/browser/ui/zan/zan_toast_widget.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"
#include "chrome/browser/ui/zan/zan_window_bridge.h"
#include "chrome/browser/ui/zan/zan_window_group.h"
#include "components/sessions/core/session_id.h"
#include "content/public/browser/web_contents.h"
#include "ui/base/clipboard/clipboard_buffer.h"
#include "ui/base/clipboard/scoped_clipboard_writer.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/gfx/geometry/point.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/controls/resize_area_delegate.h"
#include "url/gurl.h"

namespace zan {

ZanShellView::ZanShellView(
    BrowserWindowInterface* browser,
    tabs::VerticalTabStripStateController* state_controller,
    views::ResizeAreaDelegate* resize_delegate)
    : browser_(browser),
      state_controller_(state_controller),
      resize_delegate_(resize_delegate),
      window_id_(base::NumberToString(browser->GetSessionID().id())) {
  SetID(kZanShellViewId);
  SetBackground(nullptr);

  peek_ = std::make_unique<ZanPeekWidget>(this, browser);
  overlay_ = std::make_unique<ZanOverlayWidget>(this, browser, peek_.get(),
                                                window_id_);
  toast_ = std::make_unique<ZanToastWidget>();

  shortcut_token_ = RegisterShortcutHandler(
      browser_,
      base::BindRepeating(&ZanShellView::HandleBrowserShortcut,
                          base::Unretained(this)));
#if BUILDFLAG(IS_MAC)
  EnsureMacSettingsMenuRouting();
#endif

  invar_host_ = AddChildView(std::make_unique<views::NativeViewHost>());
  auto anchor = std::make_unique<views::View>();
  anchor->SetCanProcessEventsWithinSubtree(false);
  anchor->SetBounds(0, 0, 28, 28);
  extension_popup_anchor_ = AddChildView(std::move(anchor));
  invar_sidebar_ = std::make_unique<ZanInvarSidebar>(
      this, browser, state_controller, invar_host_, window_id_);
  if (!invar_sidebar_->Init()) {
    invar_sidebar_.reset();
    // Release shortcut interception so Cmd+L / Cmd+T / Cmd+K fall through to
    // Chromium's native commands when the native GPU library is unavailable.
    if (shortcut_token_ != 0 && browser_) {
      UnregisterShortcutHandler(browser_, shortcut_token_);
      shortcut_token_ = 0;
    }
    // Fail open so the user always retains a usable address bar. Retry in
    // AddedToWidget() in case BrowserView has not registered its toolbar hook.
    needs_fallback_toolbar_ = true;
    SetTopToolbarVisible(browser_, true);
  } else if (overlay_) {
    overlay_->SetInvarSidebar(invar_sidebar_.get());
  }
}

ZanShellView::~ZanShellView() {
  if (overlay_) {
    overlay_->SetInvarSidebar(nullptr);
  }
  invar_sidebar_.reset();
  extension_popup_anchor_ = nullptr;
  invar_host_ = nullptr;
  if (shortcut_token_ != 0 && browser_) {
    UnregisterShortcutHandler(browser_, shortcut_token_);
    shortcut_token_ = 0;
  }
  ClearTopToolbarStateForBrowser(browser_);
  toast_.reset();
  overlay_.reset();
  peek_.reset();
}

void ZanShellView::ShowToast(const std::string& message) {
  if (!toast_ || message.empty()) {
    return;
  }
  views::Widget* anchor = GetWidget();
  if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
    if (ZanWindowGroup* group = mgr->GetGroupForHost(browser_)) {
      if (views::Widget* member_w = group->GetActiveMemberWidget();
          member_w && !member_w->IsClosed()) {
        anchor = member_w;
      }
    }
  }
  if (!anchor || anchor->IsClosed()) {
    return;
  }
  toast_->Show(anchor, message, GetFrameColorForBrowser(browser_),
               top_caption_inset_);
}

bool ZanShellView::CopyCurrentUrl() {
  if (!browser_) {
    return false;
  }
  BrowserWindowInterface* active_browser = browser_;
  if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
    if (ZanWindowGroup* group = mgr->GetGroupForHost(browser_)) {
      if (BrowserWindowInterface* member = group->active_member()) {
        active_browser = member;
      }
    }
  }
  if (!active_browser) {
    return false;
  }
#if !BUILDFLAG(IS_ANDROID) && !BUILDFLAG(IS_CHROMEOS)
  Profile* profile = active_browser->GetProfile();
  const PrefService* prefs = profile ? profile->GetPrefs() : nullptr;
  if (!prefs || !prefs->GetBoolean(prefs::kDesktopSharingHubEnabled)) {
    return false;
  }
#else
  if (!chrome::IsCommandEnabled(active_browser, IDC_COPY_URL)) {
    return false;
  }
#endif
  if (TabStripModel* model = active_browser->GetTabStripModel()) {
    if (content::WebContents* wc = model->GetActiveWebContents()) {
      const GURL& visible = wc->GetVisibleURL();
      const GURL& url =
          visible.is_valid() ? visible : wc->GetLastCommittedURL();
      if (url.is_valid() && !url.IsAboutBlank() &&
          ShouldCopyTabUrl(url.spec())) {
        ui::ScopedClipboardWriter(ui::ClipboardBuffer::kCopyPaste)
            .WriteText(base::UTF8ToUTF16(url.spec()));
        ShowToast("Copied current URL!");
        return true;
      }
    }
  }
  return false;
}

bool ZanShellView::ShowCommandOverlay(const std::string& intent,
                                      const std::string& scope,
                                      const std::string& initial_query) {
  return overlay_ && overlay_->ShowFromHost(intent, scope, initial_query);
}

void ZanShellView::NotifyOverlaySnapshotUpdated(
    const base::DictValue& base_snapshot) {
  if (overlay_) {
    overlay_->OnSidebarSnapshotUpdated(base_snapshot);
  }
}

void ZanShellView::SetToolbarHeightInset(int toolbar_height) {
  top_caption_inset_ = toolbar_height;
  SyncInsets();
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

views::View* ZanShellView::PrepareExtensionPopupAnchor(int x,
                                                       int y,
                                                       int w,
                                                       int h) {
  if (!extension_popup_anchor_) {
    return nullptr;
  }
  const ExtensionAnchorRect rect =
      ClampExtensionAnchorRect(width(), height(), x, y, w, h);
  extension_popup_anchor_->SetBounds(rect.x, rect.y, rect.w, rect.h);
  return extension_popup_anchor_.get();
}

views::View* ZanShellView::GetExtensionPopupAnchor() const {
  return extension_popup_anchor_.get();
}

void ZanShellView::SetCaptionWidthInset(int caption_width) {
  leading_caption_inset_ = caption_width;
  SyncInsets();
}

void ZanShellView::SetFlyoutCornerRadii(int top_radius_dip,
                                        int bottom_radius_dip) {
  const int clamped_top = top_radius_dip > 0 ? top_radius_dip : 0;
  const int clamped_bottom = bottom_radius_dip > 0 ? bottom_radius_dip : 0;
  if (flyout_top_corner_radius_dip_ == clamped_top &&
      flyout_bottom_corner_radius_dip_ == clamped_bottom) {
    return;
  }
  flyout_top_corner_radius_dip_ = clamped_top;
  flyout_bottom_corner_radius_dip_ = clamped_bottom;
  if (invar_sidebar_) {
    invar_sidebar_->SetFlyoutCornerRadii(clamped_top, clamped_bottom);
  }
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
  LayoutSuperclass<views::View>(this);
  if (invar_host_) {
    invar_host_->SetBoundsRect(GetContentsBounds());
  }
  if (invar_sidebar_) {
    invar_sidebar_->OnHostBoundsChanged();
  }
}

void ZanShellView::OnBoundsChanged(const gfx::Rect& /*previous_bounds*/) {
  if (invar_sidebar_) {
    invar_sidebar_->OnHostBoundsChanged();
  }
}

void ZanShellView::VisibilityChanged(views::View* /*starting_from*/,
                                     bool /*is_visible*/) {
  if (invar_sidebar_) {
    invar_sidebar_->OnHostBoundsChanged();
  }
}

void ZanShellView::AddedToWidget() {
  views::View::AddedToWidget();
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
  if (toast_) {
    toast_->Dismiss();
  }
  if (invar_sidebar_) {
    invar_sidebar_->OnRemovedFromWidget();
  }
  views::View::RemovedFromWidget();
}

void ZanShellView::OnThemeChanged() {
  views::View::OnThemeChanged();
  if (invar_sidebar_) {
    invar_sidebar_->PushSnapshot();
  }
}

void ZanShellView::SyncInsets() {
  if (invar_sidebar_) {
    invar_sidebar_->SetInsets(top_caption_inset_, leading_caption_inset_);
  }
}

bool ZanShellView::HandleBrowserShortcut(const std::string& action) {
  if (!browser_) {
    return false;
  }
  if (action == "toggle_sidebar") {
    if (state_controller_) {
      SidebarCollapseState cur = SidebarCollapseState::kExpanded;
      switch (state_controller_->GetCollapseState()) {
        case tabs::VerticalTabStripCollapseState::kCollapsed:
          cur = SidebarCollapseState::kCollapsed;
          break;
        case tabs::VerticalTabStripCollapseState::kCollapsing:
          cur = SidebarCollapseState::kCollapsing;
          break;
        case tabs::VerticalTabStripCollapseState::kExpanded:
          cur = SidebarCollapseState::kExpanded;
          break;
      }
      state_controller_->RequestCollapse(ComputeNextCollapsedOnToggle(cur));
      return true;
    }
    return false;
  }
  if (action == "copy_url") {
    BrowserWindowInterface* active_browser = browser_;
    if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
      if (ZanWindowGroup* group = mgr->GetGroupForHost(browser_)) {
        if (BrowserWindowInterface* member = group->active_member()) {
          active_browser = member;
        }
      }
    }
    // Enforce live per-Profile sharing policy on the resolved active browser
    // (Route D Member or Host). On desktop (!Android && !ChromeOS), M159's
    // BrowserCommandController initializes IDC_COPY_URL from
    // !SharingIsDisabledByPolicy() and updates kActionCopyUrl visibility on
    // runtime kDesktopSharingHubEnabled changes without toggling
    // CommandUpdater; reading the live pref directly handles both tightening
    // (true -> false) and loosening (false -> true) on already-open windows
    // without touching upstream BrowserCommandController for non-Zan or
    // --disable-zan-shell windows. Always return true so normal Zan windows
    // consume Ctrl/Cmd+Shift+C cleanly without falling through to AppKit's
    // global Inspect shortcut on macOS.
    if (!active_browser) {
      return true;
    }
#if !BUILDFLAG(IS_ANDROID) && !BUILDFLAG(IS_CHROMEOS)
    Profile* profile = active_browser->GetProfile();
    const PrefService* prefs = profile ? profile->GetPrefs() : nullptr;
    if (!prefs || !prefs->GetBoolean(prefs::kDesktopSharingHubEnabled)) {
      return true;
    }
#else
    if (!chrome::IsCommandEnabled(active_browser, IDC_COPY_URL)) {
      return true;
    }
#endif
    if (TabStripModel* model = active_browser->GetTabStripModel()) {
      if (content::WebContents* wc = model->GetActiveWebContents()) {
        const GURL& visible = wc->GetVisibleURL();
        const GURL& url =
            visible.is_valid() ? visible : wc->GetLastCommittedURL();
        if (url.is_valid() && !url.IsAboutBlank() &&
            ShouldCopyTabUrl(url.spec())) {
          ui::ScopedClipboardWriter(ui::ClipboardBuffer::kCopyPaste)
              .WriteText(base::UTF8ToUTF16(url.spec()));
          ShowToast("Copied current URL!");
        }
      }
    }
    return true;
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
