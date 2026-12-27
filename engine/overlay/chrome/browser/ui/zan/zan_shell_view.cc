#include "chrome/browser/ui/zan/zan_shell_view.h"
#include "chrome/browser/ui/zan/zan_empty_ntp_controller.h"
#include "chrome/browser/ui/zan/zan_invar_top_toolbar.h"

#include <algorithm>
#include <optional>
#include <utility>

#include "base/command_line.h"
#include "base/functional/bind.h"
#include "base/i18n/rtl.h"
#include "base/functional/callback.h"
#include "base/functional/callback_helpers.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/single_thread_task_runner.h"
#include "base/time/time.h"
#include "build/build_config.h"
#include "chrome/browser/ui/browser_commands.h"
#if BUILDFLAG(IS_ANDROID) || BUILDFLAG(IS_CHROMEOS)
#include "chrome/app/chrome_command_ids.h"
#else
#include "chrome/browser/browser_process.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/common/chrome_switches.h"
#include "chrome/common/pref_names.h"
#include "components/prefs/pref_service.h"
#endif
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/tabs/tab_strip_model.h"
#include "chrome/browser/ui/tabs/vertical_tab_strip_state.h"
#include "chrome/browser/ui/tabs/vertical_tab_strip_state_controller.h"
#include "chrome/browser/ui/views/frame/shadow_frame_view.h"
#include "chrome/browser/ui/zan/zan_content_window_drag.h"
#include "chrome/browser/ui/zan/zan_extensions_policy.h"
#include "chrome/browser/ui/zan/zan_frame_spacing.h"
#include "chrome/browser/ui/zan/zan_heartbeat.h"
#include "chrome/browser/ui/zan/zan_frame_theme_view.h"
#include "chrome/browser/ui/zan/zan_fullscreen_sidebar.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"
#include "chrome/browser/ui/zan/zan_invar_sidebar.h"
#include "chrome/browser/ui/zan/zan_mru_switcher.h"
#include "chrome/browser/ui/zan/zan_omnibox_policy.h"
#include "chrome/browser/ui/zan/zan_onboarding_policy.h"
#include "chrome/browser/ui/zan/zan_overlay_widget.h"
#include "chrome/browser/ui/zan/zan_popup.h"
#include "chrome/browser/ui/zan/zan_peek_widget.h"
#include "chrome/browser/ui/zan/zan_rail_in_place_policy.h"
#include "chrome/browser/ui/zan/zan_sidebar_dismiss_policy.h"
#include "chrome/browser/ui/zan/zan_switches.h"
#include "chrome/browser/ui/zan/zan_toast_policy.h"
#include "chrome/browser/ui/zan/zan_toast_widget.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"
#include "chrome/browser/ui/zan/zan_window_bridge.h"
#include "chrome/browser/ui/zan/zan_window_group.h"
#if BUILDFLAG(IS_WIN)
#include "chrome/browser/ui/zan/zan_invar_texture_view_win.h"
#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"
#include "ui/views/win/hwnd_util.h"
#endif
#include "components/sessions/core/session_id.h"
#include "content/public/browser/web_contents.h"
#include "ui/base/clipboard/clipboard.h"
#include "ui/base/clipboard/clipboard_buffer.h"
#include "ui/base/clipboard/scoped_clipboard_writer.h"
#include "ui/views/view_targeter.h"
#include "ui/base/metadata/metadata_impl_macros.h"
#include "ui/compositor/layer.h"
#include "ui/events/event.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/rounded_corners_f.h"
#include "ui/views/controls/native/native_view_host.h"
#include "ui/views/event_monitor.h"
#include "ui/views/focus/focus_manager.h"
#include "ui/views/widget/widget.h"
#include "url/gurl.h"

namespace zan {

namespace {

#if BUILDFLAG(IS_WIN)
// Fail-open bound on pre-hiding the browser window before ShowWelcome() stages
// the onboarding overlay (covers missed activation, stalled Invar prewarm, or
// secondary restored windows so the browser is never stranded invisible).
constexpr base::TimeDelta kPreWelcomeUnseenLimit = base::Seconds(4);
#endif

}  // namespace

bool IsHostShowingMember(BrowserWindowInterface* host) {
  if (!IsShellEnabled()) {
    return false;
  }
  const auto* group =
      ZanWindowGroupManager::GetInstance()->GetGroupForHost(host);
  return group && group->active_member();
}

ZanShellView::ZanShellView(
    BrowserWindowInterface* browser,
    tabs::VerticalTabStripStateController* state_controller,
    base::RepeatingCallback<void(int)> set_user_width)
    : browser_(browser),
      state_controller_(state_controller),
      set_user_width_(std::move(set_user_width)),
      window_id_(base::NumberToString(browser->GetSessionID().id())) {
  SetID(kZanShellViewId);
  SetBackground(nullptr);
  sidebar_push_slide_.SetSlideDuration(
      base::Milliseconds(kSidebarPushSlideMs));
  sidebar_push_slide_.SetTweenType(gfx::Tween::FAST_OUT_SLOW_IN);
  sidebar_push_slide_.Reset(1.0);

  peek_ = std::make_unique<ZanPeekWidget>(this, browser);
  overlay_ = std::make_unique<ZanOverlayWidget>(this, browser, peek_.get(),
                                                window_id_);
  mru_switcher_ =
      std::make_unique<ZanMruSwitcher>(this, browser, overlay_.get());
  overlay_->SetMruSwitcher(mru_switcher_.get());
  toast_ = std::make_unique<ZanToastWidget>();

  shortcut_token_ = RegisterShortcutHandler(
      browser_,
      base::BindRepeating(&ZanShellView::HandleBrowserShortcut,
                          base::Unretained(this)));
  toast_handler_token_ = RegisterToastHandler(
      browser_,
      base::BindRepeating(&ZanShellView::ShowToast, base::Unretained(this)));

  invar_host_ = AddChildView(std::make_unique<views::NativeViewHost>());
#if BUILDFLAG(IS_WIN)
  auto* sidebar_loader = ZanInvarLoader::ForSidebar();
  const bool use_remote_sidebar =
      sidebar_loader == ZanInvarLoader::RemoteIfLoaded();
  if (use_remote_sidebar) {
    win_remote_fallback_sub_ = RegisterWinRemoteFallbackCallback(
        base::BindRepeating(&ZanShellView::OnWinRemoteFallback,
                            weak_factory_.GetWeakPtr()));
  } else {
    EnsureWinTextureView();
  }
#endif
  auto anchor = std::make_unique<views::View>();
  anchor->SetCanProcessEventsWithinSubtree(false);
  anchor->SetBounds(0, 0, 28, 28);
  extension_popup_anchor_ = AddChildView(std::move(anchor));
#if BUILDFLAG(IS_WIN)
  if (ZanInvarLoader::ForSidebar()->ShouldDeferStartupInit()) {
    deferred_invar_init_pending_ = true;
    ZanInvarSidebar::ApplyInitialWindowPreferences(browser_);
    ZanInvarLoader::ForSidebar()->WaitForPrewarmThenRun(
        base::BindOnce(&ZanShellView::CompleteDeferredInvarInit,
                       weak_factory_.GetWeakPtr()));
  } else {
    InitInvarSidebar();
  }
#else
  InitInvarSidebar();
#endif
}

void ZanShellView::InitInvarSidebar() {
  if (invar_sidebar_) {
    return;
  }
  invar_sidebar_ = std::make_unique<ZanInvarSidebar>(
      this, browser_, state_controller_, invar_host_, window_id_);
  if (!invar_sidebar_->Init()) {
    invar_sidebar_.reset();
    // Release shortcut interception so Cmd+L / Cmd+T fall through to
    // Chromium's native commands when the native GPU library is unavailable.
    if (shortcut_token_ != 0 && browser_) {
      UnregisterShortcutHandler(browser_, shortcut_token_);
      shortcut_token_ = 0;
    }
    if (toast_handler_token_ != 0 && browser_) {
      UnregisterToastHandler(browser_, toast_handler_token_);
      toast_handler_token_ = 0;
    }
    // Fail open so the user always retains a usable address bar. Retry in
    // AddedToWidget() in case BrowserView has not registered its toolbar hook.
    needs_fallback_toolbar_ = true;
    SetTopToolbarVisible(browser_, true);
    return;
  }
  if (overlay_) {
    overlay_->SetInvarSidebar(invar_sidebar_.get());
  }
  if (mru_switcher_) {
    mru_switcher_->SetInvarSidebar(invar_sidebar_.get());
  }
  empty_ntp_ = std::make_unique<ZanEmptyNtpController>(
      base::BindRepeating(
          [](ZanShellView* self, uint64_t req_id, int32_t surface_id,
             const std::string& method, const std::string& params_json) {
            if (self->invar_sidebar_) {
              self->invar_sidebar_->HandleOverlayInvokeJson(
                  req_id, surface_id, method, params_json);
            }
          },
          base::Unretained(this)),
      base::BindRepeating(
          [](base::WeakPtr<ZanShellView> self, bool mounted) {
#if BUILDFLAG(IS_WIN)
            // Switch before the first native page frame and switch back
            // on detach, even when the sidebar receives no new layout.
            if (self) {
              self->SyncWinFlyoutTextureHost();
            }
#endif
            if (mounted && self && self->invar_sidebar_) {
              self->invar_sidebar_->PushSnapshotToEmptyNtp();
            }
          },
          weak_factory_.GetWeakPtr()));
  if (multi_contents_view_ && empty_ntp_) {
    empty_ntp_->BindMultiContentsView(multi_contents_view_);
  }
}

#if BUILDFLAG(IS_WIN)
void ZanShellView::CompleteDeferredInvarInit() {
  if (!deferred_invar_init_pending_) {
    return;
  }
  deferred_invar_init_pending_ = false;
  InitInvarSidebar();
  if (GetWidget()) {
    AttachSidebarToWidget();
    if (invar_sidebar_) {
      invar_sidebar_->SetFlyoutCornerRadii(flyout_top_corner_radius_dip_,
                                           flyout_bottom_corner_radius_dip_);
      SyncInsets();
      invar_sidebar_->OnHostBoundsChanged();
      ScheduleThemeBoundsNotification();
    }
    SyncWinFlyoutTextureHost();
    RefreshTopToolbar(browser_);
    if (pending_auto_welcome_) {
      pending_auto_welcome_ = false;
      if (overlay_ && invar_sidebar_) {
        base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
            FROM_HERE, base::BindOnce(&ZanShellView::ShowWelcome,
                                      weak_factory_.GetWeakPtr(),
                                      /*mark_seen=*/true));
      } else {
        ClearPreWelcomeUnseen();
      }
    }
  } else {
    pending_auto_welcome_ = false;
    ClearPreWelcomeUnseen();
  }
}
#endif

ZanShellView::~ZanShellView() {
  content_window_drag_.reset();
  multi_contents_view_observation_.Reset();
  multi_contents_view_ = nullptr;
#if BUILDFLAG(IS_MAC)
  mac_window_buttons_.reset();
#endif
  ResetSidebarObservation();
  if (overlay_) {
    overlay_->SetMruSwitcher(nullptr);
  }
  mru_switcher_.reset();
  empty_ntp_.reset();
  if (overlay_) {
    overlay_->SetInvarSidebar(nullptr);
  }
  invar_sidebar_.reset();
  extension_popup_anchor_ = nullptr;
#if BUILDFLAG(IS_WIN)
  invar_texture_view_ = nullptr;
#endif
  invar_host_ = nullptr;
  if (shortcut_token_ != 0 && browser_) {
    UnregisterShortcutHandler(browser_, shortcut_token_);
    shortcut_token_ = 0;
  }
  if (toast_handler_token_ != 0 && browser_) {
    UnregisterToastHandler(browser_, toast_handler_token_);
    toast_handler_token_ = 0;
  }
  ClearTopToolbarStateForBrowser(browser_);
  toast_.reset();
  overlay_.reset();
  peek_.reset();
}

bool ZanShellView::ShowToast(const std::string& message) {
  return ShowActionToast(message, std::string(), 0, base::OnceClosure());
}

bool ZanShellView::ShowNoticeToast(const std::string& message) {
  return ShowActionToast(message, std::string(), 0, base::OnceClosure(),
                         /*notice=*/true);
}

bool ZanShellView::ShowActionToast(const std::string& message,
                                   const std::string& action_kind,
                                   int action_tab_id,
                                   base::OnceClosure on_action,
                                   bool notice) {
  if (!toast_ || message.empty()) {
    return false;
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
    return false;
  }
  std::optional<int> tab_id =
      action_kind.empty() ? std::nullopt : std::optional<int>(action_tab_id);
  const bool toast_on_left =
      zan::IsSidebarOnVisualRightEdge(IsRightSideActive(), base::i18n::IsRTL());
  return toast_->Show(anchor, message, GetFrameColorForBrowser(browser_),
                      adjacent_toolbar_height_, action_kind, tab_id,
                      std::move(on_action), notice, toast_on_left);
}

void ZanShellView::DismissActionToast() {
  if (toast_) {
    toast_->DismissActionToast();
  }
}

void ZanShellView::DismissToastIfActionTab(int tab_id) {
  if (toast_) {
    toast_->DismissIfActionTab(tab_id);
  }
}

void ZanShellView::DismissToastIfActionTabRemoved(int tab_id) {
  if (toast_) {
    toast_->DismissIfActionTabRemoved(tab_id);
  }
}

void ZanShellView::DismissDrmRetryToastIfNotVisible(
    const std::vector<int>& visible_tab_ids) {
  if (toast_) {
    toast_->DismissDrmRetryIfTabNotIn(visible_tab_ids);
  }
}

void ZanShellView::CopyCurrentUrl(base::OnceCallback<void(bool)> done) {
  auto finish = [&done](bool ok) {
    if (done) {
      std::move(done).Run(ok);
    }
  };
  if (!browser_) {
    finish(false);
    return;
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
    finish(false);
    return;
  }
#if !BUILDFLAG(IS_ANDROID) && !BUILDFLAG(IS_CHROMEOS)
  Profile* profile = active_browser->GetProfile();
  const PrefService* prefs = profile ? profile->GetPrefs() : nullptr;
  if (!prefs || !prefs->GetBoolean(prefs::kDesktopSharingHubEnabled)) {
    finish(false);
    return;
  }
#else
  if (!chrome::IsCommandEnabled(active_browser, IDC_COPY_URL)) {
    finish(false);
    return;
  }
#endif
  if (TabStripModel* model = active_browser->GetTabStripModel()) {
    if (content::WebContents* wc = model->GetActiveWebContents()) {
      if (IsEmptyPlaceholderTab(wc)) {
        finish(false);
        return;
      }
      const std::optional<std::string> drm_url = DrmTabVisibleUrl(wc);
      GURL url;
      if (drm_url) {
        url = GURL{*drm_url};
      } else {
        const GURL visible = wc->GetVisibleURL();
        url = visible.is_valid() ? visible : wc->GetLastCommittedURL();
      }
      if (url.is_valid() && !url.IsAboutBlank() &&
          ShouldCopyTabUrl(url.spec())) {
        ui::Clipboard* clipboard = ui::Clipboard::GetForCurrentThread();
        if (!clipboard) {
          finish(false);
          return;
        }
        const std::u16string expected = base::UTF8ToUTF16(url.spec());
        const ui::ClipboardSequenceNumberToken before =
            clipboard->GetSequenceNumber(ui::ClipboardBuffer::kCopyPaste);
        {
          ui::ScopedClipboardWriter writer(ui::ClipboardBuffer::kCopyPaste);
          writer.WriteText(expected);
        }
        if (clipboard->GetSequenceNumber(ui::ClipboardBuffer::kCopyPaste) ==
            before) {
          finish(false);
          return;
        }
        clipboard->ReadText(
            ui::ClipboardBuffer::kCopyPaste, std::nullopt,
            base::BindOnce(&ZanShellView::OnCopyCurrentUrlVerified,
                           weak_factory_.GetWeakPtr(), expected,
                           std::move(done)));
        return;
      }
    }
  }
  finish(false);
}

void ZanShellView::OnCopyCurrentUrlVerified(std::u16string expected,
                                            base::OnceCallback<void(bool)> done,
                                            std::u16string actual) {
  const bool ok = (actual == expected);
  if (ok) {
    ShowToast("Copied current URL!");
  }
  if (done) {
    std::move(done).Run(ok);
  }
}

bool ZanShellView::ShowCommandOverlay(const std::string& intent,
                                      const std::string& scope,
                                      const std::string& initial_query) {
#if BUILDFLAG(IS_WIN)
  if (deferred_invar_init_pending_) {
    CompleteDeferredInvarInit();
  }
#endif
  if (intent == "welcome") {
    return overlay_ && overlay_->ShowWelcome();
  }
  if (intent == "settings" || intent == "command")
    ZanInvarLoader::Get()->MarkAction(intent == "settings" ? 6 : 7);
  return overlay_ && overlay_->ShowFromHost(intent, scope, initial_query);
}

PopupSurface ZanShellView::FlyoutTextureSurface() const {
#if BUILDFLAG(IS_WIN)
  if (IsUsingTextureHost() && invar_texture_view_ &&
      invar_texture_view_->is_attached()) {
    return {invar_texture_view_->surface_id(),
            invar_texture_view_->surface_epoch()};
  }
#endif
  return {};
}

bool ZanShellView::IsOverlayShowing() const {
  return overlay_ && overlay_->IsShowing();
}

bool ZanShellView::IsEmptyNtpShowing() const {
  return empty_ntp_ && empty_ntp_->IsShowing();
}

bool ZanShellView::CanPushOverlayOmniboxDelta() const {
  return overlay_ && overlay_->CanPushOmniboxDelta() && !IsEmptyNtpShowing();
}

void ZanShellView::NotifyOverlayOmniboxUpdated(
    const base::DictValue& omnibox_dict) {
  if (overlay_) {
    overlay_->PushInvarOmniboxDeltaOnly(omnibox_dict);
  }
}

void ZanShellView::NotifyOverlaySnapshotUpdated(
    const base::DictValue& base_snapshot,
    bool omnibox_only) {
  if (overlay_) {
    overlay_->OnSidebarSnapshotUpdated(
        base_snapshot, omnibox_only ? OverlaySnapshotUpdateKind::kOmniboxOnly
                                    : OverlaySnapshotUpdateKind::kBaseState);
  }
  if (empty_ntp_) {
    empty_ntp_->PushSnapshot(base_snapshot);
  }
}

#if BUILDFLAG(IS_WIN)
void ZanShellView::EnsureWinTextureView() {
  if (invar_texture_view_ || !IsInvarUiEnabled()) {
    return;
  }
  invar_texture_view_ =
      AddChildView(std::make_unique<ZanInvarTextureViewWin>("sidebar"));
  invar_texture_view_->SetVisible(false);
  invar_texture_view_->SetInteractive(true);
  invar_texture_view_->SetInvokeJsonCallback(base::BindRepeating(
      &ZanShellView::OnWinFlyoutTextureInvokeJson, weak_factory_.GetWeakPtr()));
  invar_texture_view_->SetDragRectsCallback(base::BindRepeating(
      &ZanShellView::OnWinFlyoutTextureDragRects, weak_factory_.GetWeakPtr()));
  invar_texture_view_->SetUnhandledKeyCallback(base::BindRepeating(
      [](base::WeakPtr<ZanShellView> self, uint32_t key,
         uint32_t mods) -> bool {
        return self ? self->OnWinFlyoutTextureUnhandledKey(key, mods) : false;
      },
      weak_factory_.GetWeakPtr()));
  invar_texture_view_->SetHaltedCallback(base::BindRepeating(
      &ZanShellView::OnWinFlyoutTextureHalted, weak_factory_.GetWeakPtr()));
  invar_texture_view_->SetFrameStateCallback(base::BindRepeating(
      &ZanShellView::OnWinFlyoutTextureFrameStateChanged,
      weak_factory_.GetWeakPtr()));
}

void ZanShellView::OnWinRemoteFallback() {
  win_remote_fallback_sub_ = {};
  if (IsInvarUiEnabled()) {
    EnsureWinTextureView();
    if (invar_texture_view_) {
      invar_texture_view_->SetBoundsRect(GetContentsBounds());
      if (GetWidget()) {
        invar_texture_view_->SetBlurCallback(base::BindRepeating(
            &ZanShellView::DismissSidebarInlinePopovers,
            weak_factory_.GetWeakPtr()));
      }
    }
  }
  if (invar_sidebar_) {
    if (!invar_sidebar_->ReattachLocalAfterRemoteFallback()) {
      if (overlay_) {
        overlay_->SetInvarSidebar(nullptr);
      }
      if (mru_switcher_) {
        mru_switcher_->SetInvarSidebar(nullptr);
      }
      invar_sidebar_.reset();
      if (shortcut_token_ != 0 && browser_) {
        UnregisterShortcutHandler(browser_, shortcut_token_);
        shortcut_token_ = 0;
      }
      if (toast_handler_token_ != 0 && browser_) {
        UnregisterToastHandler(browser_, toast_handler_token_);
        toast_handler_token_ = 0;
      }
      needs_fallback_toolbar_ = true;
      SetTopToolbarVisible(browser_, true);
      return;
    }
    SyncInsets();
    SyncWinFlyoutTextureHost();
    invar_sidebar_->OnHostBoundsChanged();
    invar_sidebar_->PushSnapshot();
  }
  RefreshTopToolbar(browser_);
}

bool ZanShellView::IsEmptyNtpShowingLegacyHwnd() const {
  return empty_ntp_ && empty_ntp_->IsShowingLegacyHwnd();
}

void ZanShellView::OnSidebarSnapshotEncoded(const std::string& encoded_json) {
  if (invar_texture_view_) {
    invar_texture_view_->PushSnapshot(encoded_json);
  }
}

void ZanShellView::OnSidebarTransientSnapshotEncoded(
    const std::string& encoded_json) {
  if (invar_texture_view_) {
    invar_texture_view_->PushTransientSnapshot(encoded_json);
  }
}

void ZanShellView::OnWinFlyoutTextureHalted() {
  win_flyout_texture_fallback_ = true;
  auto weak = weak_factory_.GetWeakPtr();
  if (overlay_) {
    overlay_->DismissPopup();
  }
  if (!weak) {
    return;
  }
  if (invar_texture_view_) {
    invar_texture_view_->Detach();
  }
  SyncWinFlyoutTextureHost();
}

void ZanShellView::OnWinFlyoutTextureFrameStateChanged() {
  SyncWinFlyoutTextureHost();
}

void ZanShellView::OnWinFlyoutTextureInvokeJson(uint64_t req_id,
                                                int32_t surface_id,
                                                const std::string& method,
                                                const std::string& params_json) {
  if (invar_sidebar_) {
    invar_sidebar_->HandleTextureInvokeJson(req_id, surface_id, method,
                                            params_json);
  }
}

void ZanShellView::OnWinFlyoutTextureDragRects(const ZanInvarRect* rects,
                                               uint32_t count) {
  if (invar_sidebar_) {
    invar_sidebar_->HandleTextureSetDragRects(rects, count);
  }
}

bool ZanShellView::OnWinFlyoutTextureUnhandledKey(uint32_t key_code,
                                                  uint32_t mods) {
  return invar_sidebar_ && invar_sidebar_->HandleUnhandledKey(key_code, mods);
}

void ZanShellView::SyncWinFlyoutTextureHost(ShadowFrameView* shadow) {
  if (!invar_texture_view_ ||
      ZanInvarLoader::ForSidebar() == ZanInvarLoader::RemoteIfLoaded()) {
    return;
  }
  const PopupSurface prev_surface =
      invar_sidebar_ ? invar_sidebar_->CurrentPopupOrigin().surface
                     : PopupSurface{};
  const gfx::Rect content_bounds = GetContentsBounds();
  auto compute_plan = [&]() {
    return ResolveFlyoutTexturePresentation(
        IsInvarUiEnabled(), flyout_layout_active_,
        !content_bounds.IsEmpty(), invar_texture_view_->is_attached(),
        win_flyout_texture_fallback_, flyout_top_corner_radius_dip_,
        flyout_bottom_corner_radius_dip_, kZanFlyoutMinCornerRadiusDip,
        invar_texture_view_->has_committed_frame(),
        invar_texture_view_->is_recovering(), IsEmptyNtpShowingLegacyHwnd(),
        /*allow_docked_texture=*/true,
        ZanInvarLoader::Get()->HasTextureTextInputSupport(),
        docking_flyout_active_);
  };
  FlyoutTexturePresentationPlan plan = compute_plan();
  if (plan.should_attach_texture && invar_sidebar_ && GetWidget()) {
    invar_texture_view_->SetBoundsRect(content_bounds);
    if (!invar_texture_view_->AttachIfSupported()) {
      win_flyout_texture_fallback_ = true;
      invar_texture_view_->Detach();
    }
    plan = compute_plan();
  }
  invar_texture_view_->SetCornerRadii(plan.card_top_radius_dip,
                                      plan.card_bottom_radius_dip);
  const bool next_texture_active =
      plan.show_texture_view && !plan.show_legacy_host;
  const PopupSurface next_texture_surface =
      (next_texture_active && invar_texture_view_->is_attached())
          ? PopupSurface{invar_texture_view_->surface_id(),
                         invar_texture_view_->surface_epoch()}
          : PopupSurface{};
  const PopupSurface next_surface =
      invar_sidebar_
          ? ResolveActivePopupSurface(next_texture_active, next_texture_surface,
                                      invar_sidebar_->LegacyPopupSurface())
          : PopupSurface{};
  if (overlay_ && invar_sidebar_ &&
      ShouldDismissPopupOnSurfaceChange(prev_surface, next_surface)) {
    auto weak = weak_factory_.GetWeakPtr();
    overlay_->DismissPopup();
    if (!weak) {
      return;
    }
  }
  win_flyout_texture_active_ = next_texture_active;
  if (invar_texture_view_->GetVisible() != plan.show_texture_view) {
    invar_texture_view_->SetVisible(plan.show_texture_view);
  }
  if (invar_host_ && invar_host_->GetVisible() != plan.show_legacy_host) {
    invar_host_->SetVisible(plan.show_legacy_host);
    if (invar_sidebar_) {
      invar_sidebar_->OnHostBoundsChanged();
    }
  }
  if (shadow) {
    shadow->SetShadowCornerRadii(gfx::RoundedCornersF(
        plan.shadow_top_radius_dip, plan.shadow_top_radius_dip,
        plan.shadow_bottom_radius_dip, plan.shadow_bottom_radius_dip));
  }
}
#endif

void ZanShellView::SetToolbarHeightInset(int toolbar_height) {
  adjacent_toolbar_height_ = toolbar_height;
  // SetCaptionWidthInset follows in the same layout pass. Publish once, with
  // both dimensions known, so a toggle never sends stale caption geometry.
}

int ZanShellView::reserved_top_caption_height() const {
  return 0;
}

std::optional<int> ZanShellView::ResizeSidebarToWidth(int width) {
  if (!set_user_width_ || !state_controller_ || !parent() || parent()->width() <= 0) {
    return std::nullopt;
  }
  const int target = std::clamp(width, zan::kZanSidebarUncollapsedMinWidthDip,
                                tabs::kVerticalTabStripUncollapsedMaxWidth);
  ZanInvarLoader::Get()->MarkAction(4);
  set_user_width_.Run(target);
  return state_controller_->GetUncollapsedWidth();
}

void ZanShellView::SetSidebarPush(int extra_dip) {
  if (!sidebar_push_.Retarget(extra_dip,
                              sidebar_push_slide_.GetCurrentValue())) {
    return;
  }
  sidebar_push_slide_.Reset(0.0);
  sidebar_push_slide_.Show();
  InvalidateLayout();
}

int ZanShellView::sidebar_push_shown_dip() const {
  return sidebar_push_.shown_dip(sidebar_push_slide_.GetCurrentValue());
}

bool ZanShellView::sidebar_push_active() const {
  return sidebar_push_.active(sidebar_push_slide_.GetCurrentValue());
}

void ZanShellView::SetSidebarPushLaidOut(int docked_width_dip) {
  const int safe = docked_width_dip > 0 ? docked_width_dip : 0;
  if (sidebar_push_docked_width_dip_ == safe) {
    return;
  }
  sidebar_push_docked_width_dip_ = safe;
  // Said in this layout pass, before the native child is sized.
  if (invar_sidebar_) {
    invar_sidebar_->PushSnapshot();
  }
}

void ZanShellView::AnimationProgressed(const gfx::Animation* animation) {
  if (animation == &sidebar_push_slide_) {
    InvalidateLayout();
  }
}

void ZanShellView::AnimationEnded(const gfx::Animation* animation) {
  AnimationProgressed(animation);
}

void ZanShellView::AnimationCanceled(const gfx::Animation* animation) {
  AnimationProgressed(animation);
}

views::View* ZanShellView::PrepareExtensionPopupAnchor(int x,
                                                       int y,
                                                       int w,
                                                       int h) {
  if (!extension_popup_anchor_ || !extension_popup_anchor_->GetWidget()) {
    return nullptr;
  }
  int min_x = 0;
  int min_y = 0;
  int area_w = width();
  int area_h = height();
  if (views::Widget* top =
          extension_popup_anchor_->GetWidget()->GetTopLevelWidget()) {
    const gfx::Rect client = top->GetClientAreaBoundsInScreen();
    if (!client.IsEmpty()) {
      const gfx::Point origin = GetBoundsInScreen().origin();
      min_x = client.x() - origin.x();
      min_y = client.y() - origin.y();
      area_w = client.width();
      area_h = client.height();
    }
  }
  const ExtensionAnchorRect rect = ClampExtensionAnchorRectInBounds(
      min_x, min_y, area_w, area_h, width(), x, y, w, h);
  const int layout_x =
      (w > 0 && h > 0) ? GetMirroredXWithWidthInView(rect.x, rect.w) : rect.x;
  extension_popup_anchor_->SetBounds(layout_x, rect.y, rect.w, rect.h);
  return extension_popup_anchor_.get();
}

views::View* ZanShellView::GetExtensionPopupAnchor() const {
  return extension_popup_anchor_.get();
}

void ZanShellView::SetCaptionWidthInset(int caption_width) {
  leading_caption_inset_ = caption_width;
  SyncInsets();
}

void ZanShellView::SetTrailingSeamInsetDip(int inset_dip) {
  const int safe = inset_dip > 0 ? inset_dip : 0;
  if (trailing_seam_inset_dip_ == safe) {
    return;
  }
  trailing_seam_inset_dip_ = safe;
  if (invar_sidebar_) {
    invar_sidebar_->PushSnapshot();
  }
}

void ZanShellView::SetDockingFlyoutActive(bool active,
                                          ShadowFrameView* shadow) {
  if (docking_flyout_active_ != active) {
    docking_flyout_active_ = active;
    if (!active && !flyout_layout_active_) {
      SetFlyoutCornerRadii(0, 0, shadow);
      UpdateFlyoutShadowClip(shadow);
    }
#if BUILDFLAG(IS_WIN)
    SyncWinFlyoutTextureHost(shadow);
#endif
    // Publish before sizing the native child so the sidebar keeps an opaque
    // backdrop while docking_flyout slides over the page and restores
    // translucency as soon as the dock settles.
    if (invar_sidebar_) {
      invar_sidebar_->PushSnapshot();
    }
  }
}

void ZanShellView::SetCollapsedRailActive(bool active) {
  if (collapsed_rail_active_ != active) {
    collapsed_rail_active_ = active;
    if (invar_sidebar_) {
      invar_sidebar_->PushSnapshot();
    }
  }
}

int ZanShellView::CollapsedRailWidthDip() const {
  const auto* loader = ZanInvarLoader::ForSidebar();
  return CollapsedSidebarWidthDip(
      IsShellEnabled(),
      browser_ && browser_->GetType() == BrowserWindowInterface::TYPE_NORMAL,
      browser_ && IsMemberBrowser(browser_),
      GetWidget() && GetWidget()->IsFullscreen(),
      browser_ && IsNativeTopToolbarActiveForBrowser(browser_),
      browser_ && IsCollapsedIconRailPreferredForBrowser(browser_),
      loader && loader->is_loaded() &&
          loader->HasCapability(ZAN_INVAR_CAP_COLLAPSED_ICON_RAIL));
}

bool ZanShellView::HasRailInPlaceUiCap() const {
  const auto* loader = ZanInvarLoader::ForSidebar();
  return loader && loader->is_loaded() &&
         loader->HasCapability(ZAN_INVAR_CAP_RAIL_IN_PLACE);
}

bool ZanShellView::IsRailInPlaceHostCapEnabled() const {
  return IsRailInPlaceHostEnabled();
}

bool ZanShellView::IsRightSideHostCapEnabled() const {
  return IsRailInPlaceDevEnabled();
}

bool ZanShellView::IsRailInPlaceActive() const {
  // Short-circuit on the cheap host-enable and UI-capability checks first so
  // hot paths (layout, mouse move) pay zero overhead when disabled or when the
  // loaded UI library does not advertise bit 25.
  if (!IsRailInPlaceHostCapEnabled() || !HasRailInPlaceUiCap()) {
    return false;
  }
  const bool right_side_preferred = IsEffectiveRightSidePreferred(
      IsRightSideHostCapEnabled(),
      browser_ && IsSidebarSideRightPreferredForBrowser(browser_));
  return zan::IsRailInPlaceActive(
      /*host_enabled=*/true, IsShellEnabled(),
      browser_ && browser_->GetType() == BrowserWindowInterface::TYPE_NORMAL,
      browser_ && IsMemberBrowser(browser_),
      GetWidget() && GetWidget()->IsFullscreen(), /*ui_capable=*/true,
      browser_ && IsNativeTopToolbarActiveForBrowser(browser_),
      browser_ && IsCollapsedIconRailPreferredForBrowser(browser_),
      right_side_preferred);
}

bool ZanShellView::IsRightSideActive() const {
  const bool right = IsEffectiveRightSidePreferred(
      IsRightSideHostCapEnabled(),
      browser_ && IsSidebarSideRightPreferredForBrowser(browser_));
  if (!right)
    return false;
  const bool fullscreen_flyout =
      GetWidget() && GetWidget()->IsFullscreen() &&
      IsRailInPlaceHostCapEnabled() && HasRailInPlaceUiCap() &&
      CanFloatSidebarInFullscreen(browser_);
  return zan::IsRightSideActive(IsRailInPlaceActive(), right, fullscreen_flyout);
}

void ZanShellView::SetLaidOutExpandedSurfaceWidthDip(int width_dip) {
  const int safe = width_dip > 0 ? width_dip : 0;
  if (laid_out_expanded_surface_width_dip_ == safe) {
    return;
  }
  laid_out_expanded_surface_width_dip_ = safe;
  if (invar_sidebar_) {
    invar_sidebar_->PushSnapshot();
  }
}

void ZanShellView::SetRestingGapDip(int gap_dip) {
  const int safe = gap_dip > 0 ? gap_dip : 0;
  if (resting_gap_dip_ == safe) {
    return;
  }
  resting_gap_dip_ = safe;
  // Clear cached expanded surface width so the fallback recomputes immediately
  // with the new resting gap (e.g. split view toggled while resting in rail).
  laid_out_expanded_surface_width_dip_ = 0;
  if (invar_sidebar_) {
    invar_sidebar_->PushSnapshot();
  }
}

void ZanShellView::EnsureShadowRoomTargeterInstalled() {
  if (shadow_room_targeter_installed_) {
    return;
  }
  shadow_room_targeter_installed_ = true;
  SetEventTargeter(std::make_unique<views::ViewTargeter>(this));
}

void ZanShellView::SetShadowRoomDip(int shadow_room_dip) {
  if (rail_in_place_motion_state_ != RailInPlaceMotionState::kIdle &&
      !IsRailInPlaceActive()) {
    OnRailInPlaceMotionEvent(RailInPlaceMotionEvent::kDisabled);
  }
  const int safe = shadow_room_dip > 0 ? shadow_room_dip : 0;
  if (safe > 0 && ShouldInstallRailInPlaceShadowRoomHooks(
                      IsRailInPlaceHostCapEnabled(), HasRailInPlaceUiCap())) {
    EnsureShadowRoomTargeterInstalled();
  }
  const bool changed = (shadow_room_dip_ != safe);
  shadow_room_dip_ = safe;
  SetSidebarShadowRoomPassthroughPlatform(
      invar_host_, shadow_room_dip_,
      IsSidebarOnVisualRightEdge(IsRightSideActive(), base::i18n::IsRTL()));
  if (changed && invar_sidebar_) {
    invar_sidebar_->PushSnapshot();
  }
}

bool ZanShellView::DoesIntersectRect(const views::View* target,
                                     const gfx::Rect& rect) const {
  if (!views::ViewTargeterDelegate::DoesIntersectRect(target, rect)) {
    return false;
  }
  if (shadow_room_dip_ <= 0) {
    return true;
  }
  const bool visual_right =
      IsSidebarOnVisualRightEdge(IsRightSideActive(), base::i18n::IsRTL());
  if (!DoesRectIntersectRailInPlaceCardBand(
          rect.x(), rect.width(), width(), visual_right, shadow_room_dip_)) {
    return false;
  }
#if BUILDFLAG(IS_WIN)
  if (invar_host_ && invar_host_->GetVisible() &&
      !invar_host_->children().empty()) {
    for (const views::View* child : invar_host_->children()) {
      if (!child->GetVisible()) {
        continue;
      }
      const gfx::Rect child_rect =
          views::View::ConvertRectToTarget(this, child, rect);
      if (child->HitTestRect(child_rect)) {
        return true;
      }
    }
    return false;
  }
#endif
  return true;
}

void ZanShellView::OnRailInPlaceMotionEvent(RailInPlaceMotionEvent event) {
  const bool active = IsRailInPlaceActive();
  const RailInPlaceMotionEvent effective_event =
      active ? event : RailInPlaceMotionEvent::kDisabled;
  const RailInPlaceMotionState prev = rail_in_place_motion_state_;
  const RailInPlaceMotionState next =
      StepRailInPlaceMotionState(prev, effective_event);
  const RailMotionTimerDecision timer =
      ResolveRailMotionTimerDecision(prev, next, effective_event);
  switch (timer.action) {
    case RailMotionTimerAction::kStop:
      rail_pin_fallback_timer_.Stop();
      break;
    case RailMotionTimerAction::kStart:
      rail_pin_fallback_timer_.Start(
          FROM_HERE, base::Milliseconds(timer.timeout_ms), this,
          &ZanShellView::OnRailPinFallbackTimeout);
      break;
    case RailMotionTimerAction::kNone:
      break;
  }
  if (rail_in_place_motion_state_ != next) {
    rail_in_place_motion_state_ = next;
    if (views::View* p = parent()) {
      p->InvalidateLayout();
    }
  }
}

void ZanShellView::OnRailInPlaceMotionSettled(
    RailMotionPresentation presentation) {
  OnRailInPlaceMotionEvent(RailMotionEventFromSettled(presentation));
}

void ZanShellView::OnRailPinFallbackTimeout() {
  OnRailInPlaceMotionEvent(RailInPlaceMotionEvent::kFallbackTimeout);
}

int ZanShellView::GetFlyoutWindowInset() const {
  auto* contents = browser_->GetTabStripModel()->GetActiveWebContents();
  return FlyoutWindowInset(GetWidget() && GetWidget()->IsFullscreen(),
                           contents && contents->IsFullscreen());
}

void ZanShellView::UpdateFlyoutShadowClip(ShadowFrameView* shadow) const {
  // The decoration and the card are siblings in the compositor. Keep the
  // existing shadow on the page side and clip the other three sides to the
  // real window padding. Layer clips are relative to the decoration itself.
  if (!shadow || !shadow->layer()) {
    return;
  }
  for (ui::Layer* decoration : shadow->GetLayersInOrder(views::ViewLayer::kExclude)) {
    gfx::Rect clip;
    if (flyout_layout_active_ || docking_flyout_active_) {
      const int inset = GetFlyoutWindowInset();
      const gfx::Rect card = shadow->layer()->bounds();
      clip = decoration->bounds();
      // (the page side is the left one when the sidebar is at the right)
      const bool at_right =
          IsSidebarOnVisualRightEdge(IsRightSideActive(), base::i18n::IsRTL());
      const int left = at_right ? clip.x() : card.x() - inset;
      const int right = at_right ? card.right() + inset : clip.right();
      clip.Intersect(gfx::Rect(left, card.y() - inset, right - left,
                               card.height() + 2 * inset));
      clip.Offset(-decoration->bounds().OffsetFromOrigin());
    }
    decoration->SetClipRect(clip);
  }
}

void ZanShellView::SetFlyoutLayoutActive(bool active, ShadowFrameView* shadow) {
  if (flyout_layout_active_ != active) {
    flyout_layout_active_ = active;
    if (!active && !docking_flyout_active_) {
      SetFlyoutCornerRadii(0, 0, shadow);
      UpdateFlyoutShadowClip(shadow);
    } else if (active) {
      SetFlyoutCornerRadii(0, 0, shadow);
    }
#if BUILDFLAG(IS_WIN)
    SyncWinFlyoutTextureHost(shadow);
#endif
    // Publish the card state in this layout pass before sizing its native child.
    if (invar_sidebar_) {
      invar_sidebar_->HideDownloadDock();
      invar_sidebar_->PushSnapshot();
    }
  }
}

void ZanShellView::SetFlyoutCornerRadii(int top_radius_dip,
                                        int bottom_radius_dip,
                                        ShadowFrameView* shadow) {
  if (flyout_layout_active_ || docking_flyout_active_) {
    UpdateFlyoutShadowClip(shadow);
  }
  const auto radii = ResolveSidebarShellCornerRadii(
      flyout_layout_active_, docking_flyout_active_, top_radius_dip,
      bottom_radius_dip);
#if BUILDFLAG(IS_WIN)
  if (shadow) {
    shadow->SetShadowCornerRadii(
        gfx::RoundedCornersF(radii.top, radii.top, radii.bottom, radii.bottom));
  }
#endif
  if (flyout_top_corner_radius_dip_ == radii.top &&
      flyout_bottom_corner_radius_dip_ == radii.bottom) {
#if BUILDFLAG(IS_WIN)
    SyncWinFlyoutTextureHost(shadow);
#endif
    return;
  }
  flyout_top_corner_radius_dip_ = radii.top;
  flyout_bottom_corner_radius_dip_ = radii.bottom;
  if (invar_sidebar_) {
    invar_sidebar_->SetFlyoutCornerRadii(radii.top, radii.bottom);
  }
#if BUILDFLAG(IS_WIN)
  SyncWinFlyoutTextureHost(shadow);
#endif
}

bool ZanShellView::IsPointInDraggableRegion(
    const gfx::Point& point_in_shell_view) const {
  return draggable_region_.contains(point_in_shell_view.x(),
                                    point_in_shell_view.y());
}

void ZanShellView::SetDraggableRegion(SkRegion region) {
  draggable_region_ = std::move(region);
}

void ZanShellView::BindEmptyNtpHost(views::View* multi_contents_view) {
  multi_contents_view_observation_.Reset();
  multi_contents_view_ = multi_contents_view;
  if (multi_contents_view_) {
    multi_contents_view_observation_.Observe(multi_contents_view_);
  }
  if (content_window_drag_) {
    content_window_drag_->SetViewportView(multi_contents_view_);
  }
  if (empty_ntp_) {
    empty_ntp_->BindMultiContentsView(multi_contents_view);
  }
  if (peek_) {
    peek_->SetPagesView(multi_contents_view);
  }
}

void ZanShellView::Layout(PassKey) {
  LayoutSuperclass<views::View>(this);
  if (invar_host_) {
    invar_host_->SetBoundsRect(GetContentsBounds());
  }
#if BUILDFLAG(IS_WIN)
  if (invar_texture_view_) {
    invar_texture_view_->SetBoundsRect(GetContentsBounds());
    SyncWinFlyoutTextureHost();
  }
#endif
  if (invar_sidebar_) {
    invar_sidebar_->OnHostBoundsChanged();
  }
}

// Root resize and right-side movement can arrive in either order during
// layout. Read the final coordinates once, including origin-only changes.
void ZanShellView::ScheduleThemeBoundsNotification() {
  if (theme_notification_pending_) {
    return;
  }
  theme_notification_pending_ = true;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce([](base::WeakPtr<ZanShellView> self) {
        if (self) {
          self->theme_notification_pending_ = false;
          if (self->GetWidget()) {
            NotifyFrameThemeBoundsChanged(self->browser_);
          }
        }
      }, weak_factory_.GetWeakPtr()));
}

void ZanShellView::OnBoundsChanged(const gfx::Rect& /*previous_bounds*/) {
  NoteFullscreenChange();
  if (invar_sidebar_) {
    invar_sidebar_->OnHostBoundsChanged();
    gfx::Point origin;
    gfx::Size win_size;
    GetViewWindowCoordinates(this, &origin, &win_size);
    if (win_size.width() > 0 &&
        (!has_sidebar_origin_ || origin != last_sidebar_origin_)) {
      last_sidebar_origin_ = origin;
      has_sidebar_origin_ = true;
      invar_sidebar_->ScheduleCoalescedSnapshot();
      ScheduleThemeBoundsNotification();
    }
  }
}

void ZanShellView::SetSidebarTransientOpen(bool open) {
  sidebar_transient_open_ = open;
  if (!open) {
    sidebar_press_monitor_.reset();
    if (ShouldDispatchRailTransientCallback(IsRailInPlaceActive(), false) &&
        rail_transient_cb_) {
      rail_transient_cb_.Run(false);
    }
    return;
  }
  auto* widget = GetWidget();
  if (!sidebar_press_monitor_ && widget && widget_observation_.IsObserving() &&
      widget->GetNativeWindow()) {
    sidebar_press_monitor_ = views::EventMonitor::CreateWindowMonitor(
        this, widget->GetNativeWindow(),
        {ui::EventType::kMousePressed, ui::EventType::kTouchPressed});
  }
  if (ShouldDispatchRailTransientCallback(IsRailInPlaceActive(), true) &&
      rail_transient_cb_) {
    rail_transient_cb_.Run(true);
  }
}

void ZanShellView::DismissSidebarInlinePopovers() {
  if (invar_sidebar_) {
    invar_sidebar_->DismissTransientPopovers();
  }
}

void ZanShellView::DismissSidebarTransientPopoversInternal(
    bool dismiss_active_host_popup) {
  auto weak = weak_factory_.GetWeakPtr();
  if (overlay_ && overlay_->HasPendingOrPresentedSidebarPopup()) {
    if (dismiss_active_host_popup) {
      overlay_->DismissPopup();
    } else {
      overlay_->OnBrowserWindowDeactivated();
    }
    if (!weak)
      return;
  }
  if (invar_sidebar_)
    invar_sidebar_->DismissTransientPopovers();
}

void ZanShellView::DismissSidebarTransientPopovers() {
  DismissSidebarTransientPopoversInternal(/*dismiss_active_host_popup=*/true);
}

void ZanShellView::OnEvent(const ui::Event& event) {
  if (!sidebar_press_monitor_ || !event.IsLocatedEvent())
    return;

  // EventMonitorMac delivers widget coordinates, Aura delivers screen points.
  gfx::Point pt = event.AsLocatedEvent()->root_location();
#if BUILDFLAG(IS_MAC)
  views::View::ConvertPointFromWidget(this, &pt);
#else
  views::View::ConvertPointFromScreen(this, &pt);
#endif
  const HorizontalSpan card_span = TrimRailInPlaceShadowRoom(
      0, width(),
      IsSidebarOnVisualRightEdge(IsRightSideActive(), base::i18n::IsRTL()),
      shadow_room_dip_);
  if (ShouldDismissSidebarTransientOnOutsidePointer(
          sidebar_press_monitor_ != nullptr, pt.x() - card_span.x, pt.y(),
          card_span.width, height())) {
    DismissSidebarTransientPopovers();
  }
}

views::Widget* ZanShellView::PreWelcomeTargetWidget() {
  views::Widget* widget = GetWidget();
  return widget ? widget->GetTopLevelWidget() : nullptr;
}

bool ZanShellView::ShouldAutoShowOnboardingNow() const {
#if !BUILDFLAG(IS_ANDROID) && !BUILDFLAG(IS_CHROMEOS)
  const base::CommandLine* cmd = base::CommandLine::ForCurrentProcess();
  const PrefService* local_state =
      g_browser_process ? g_browser_process->local_state() : nullptr;
  const bool seen =
      local_state && local_state->FindPreference(kOnboardingSeenPref) &&
      local_state->GetBoolean(kOnboardingSeenPref);
  const bool is_otr = !browser_ || !browser_->GetProfile() ||
                      browser_->GetProfile()->IsOffTheRecord();
  return ShouldAutoShowOnboarding(
      auto_welcome_shown_, is_otr,
      cmd && cmd->HasSwitch(kNoOnboardingSwitch),
      cmd && cmd->HasSwitch(switches::kForceFirstRun), seen);
#else
  return false;
#endif
}

void ZanShellView::ClearPreWelcomeUnseen() {
  pre_welcome_unseen_timer_.Stop();
  if (!pre_welcome_unseen_) {
    return;
  }
  pre_welcome_unseen_ = false;
  if (views::Widget* target = PreWelcomeTargetWidget()) {
    SetWindowUnseenPlatform(target, false);
  }
}

void ZanShellView::ShowWelcome(bool mark_seen) {
  if (!overlay_ || !browser_ || !browser_->GetProfile() ||
      browser_->GetProfile()->IsOffTheRecord()) {
    ClearPreWelcomeUnseen();
    return;
  }
  if (mark_seen && (auto_welcome_shown_ || overlay_->IsShowing())) {
    ClearPreWelcomeUnseen();
    return;
  }
  if (overlay_->ShowWelcome()) {
    // Hand off unseen ownership only when the overlay actually entered the
    // fullscreen stage (which owns restoring browser visibility via EndStage()).
    // If ShowWelcome() ran without staging (e.g. browser entered fullscreen
    // before ShowWelcome()), restore browser visibility immediately.
    if (overlay_->IsStaged()) {
      pre_welcome_unseen_ = false;
      pre_welcome_unseen_timer_.Stop();
    } else {
      ClearPreWelcomeUnseen();
    }
    if (mark_seen) {
      auto_welcome_shown_ = true;
#if !BUILDFLAG(IS_ANDROID) && !BUILDFLAG(IS_CHROMEOS)
      if (PrefService* local_state =
              g_browser_process ? g_browser_process->local_state() : nullptr;
          local_state && local_state->FindPreference(kOnboardingSeenPref)) {
        local_state->SetBoolean(kOnboardingSeenPref, true);
      }
#endif
    }
  } else {
    ClearPreWelcomeUnseen();
  }
}

void ZanShellView::OnWidgetActivationChanged(views::Widget*, bool active) {
  // Cold start plays onboarding once when the user has not seen it yet
  // (`zan.onboarding_seen` is false), or on `--force-first-run`.
  if (active && !welcome_considered_) {
    welcome_considered_ = true;
    if (ShouldAutoShowOnboardingNow()) {
#if BUILDFLAG(IS_WIN)
      if (deferred_invar_init_pending_) {
        pending_auto_welcome_ = true;
      } else
#endif
      if (overlay_) {
        base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
            FROM_HERE, base::BindOnce(&ZanShellView::ShowWelcome,
                                      weak_factory_.GetWeakPtr(),
                                      /*mark_seen=*/true));
      } else {
        welcome_considered_ = false;
        ClearPreWelcomeUnseen();
      }
    } else {
      ClearPreWelcomeUnseen();
    }
  }
  RefreshTopToolbar(browser_);
  if (!active) {
    auto weak = weak_factory_.GetWeakPtr();
    DismissSidebarTransientPopoversInternal(/*dismiss_active_host_popup=*/false);
    if (!weak)
      return;
    if (content_window_drag_) {
      content_window_drag_->ResetDragState();
    }
  }
}

void ZanShellView::ResetSidebarObservation() {
  sidebar_transient_open_ = false;
  sidebar_press_monitor_.reset();
  widget_observation_.Reset();
#if BUILDFLAG(IS_WIN)
  if (invar_texture_view_)
    invar_texture_view_->SetBlurCallback({});
#endif
}

void ZanShellView::OnWidgetShowStateChanged(views::Widget*) {
  NoteFullscreenChange();
}

void ZanShellView::NoteFullscreenChange() {
  const bool fullscreen = GetWidget() && GetWidget()->IsFullscreen();
  if (fullscreen == last_fullscreen_) {
    return;
  }
  last_fullscreen_ = fullscreen;
  if (invar_sidebar_) {
    invar_sidebar_->ScheduleCoalescedSnapshot();
  }
}

void ZanShellView::OnWidgetDestroying(views::Widget*) {
  if (mru_switcher_) {
    mru_switcher_->Cancel();
  }
  content_window_drag_.reset();
#if BUILDFLAG(IS_MAC)
  // Drop frame observers before AppKit tears down the titlebar.
  mac_window_buttons_.reset();
#endif
  ResetSidebarObservation();
}

void ZanShellView::VisibilityChanged(views::View* /*starting_from*/,
                                     bool is_visible) {
  if (!is_visible && invar_sidebar_) {
    // The synchronous dismissal snapshot can destroy the browser window.
    auto weak = weak_factory_.GetWeakPtr();
    DismissSidebarTransientPopovers();
    if (!weak || !invar_sidebar_)
      return;
    invar_sidebar_->CancelActiveTabDrag(/*immediate=*/true);
  }
  if (invar_sidebar_) {
    invar_sidebar_->OnHostBoundsChanged();
  }
}

void ZanShellView::AddedToWidget() {
  views::View::AddedToWidget();
  widget_observation_.Observe(GetWidget());
#if BUILDFLAG(IS_WIN)
  if (invar_texture_view_) {
    invar_texture_view_->SetBlurCallback(base::BindRepeating(
        &ZanShellView::DismissSidebarInlinePopovers,
        weak_factory_.GetWeakPtr()));
  }
#endif
  content_window_drag_ = CreateContentWindowDragController(
      this, browser_, GetWidget(), multi_contents_view_);
  root_view_observation_.Reset();
  last_root_view_size_ = gfx::Size();
  if (views::Widget* widget = GetWidget(); widget && widget->GetRootView()) {
    root_view_observation_.Observe(widget->GetRootView());
    last_root_view_size_ = widget->GetRootView()->size();
  }
  AttachSidebarToWidget();
#if BUILDFLAG(IS_WIN)
  // Hide the empty browser window before its initial show when cold-start
  // onboarding will play, so the browser only appears after onboarding ends.
  // Bounded by kPreWelcomeUnseenLimit so missed activation, stalled prewarm,
  // or secondary restored windows fail open and never stay invisible.
  if (!welcome_considered_ && ShouldAutoShowOnboardingNow()) {
    if (views::Widget* target = PreWelcomeTargetWidget();
        target && !target->IsVisible() && !target->IsFullscreen()) {
      SetWindowUnseenPlatform(target, true);
      pre_welcome_unseen_ = true;
      pre_welcome_unseen_timer_.Start(
          FROM_HERE, kPreWelcomeUnseenLimit, this,
          &ZanShellView::ClearPreWelcomeUnseen);
    }
  }
  SyncWinFlyoutTextureHost();
#endif
}

void ZanShellView::AttachSidebarToWidget() {
  if (!heartbeat_ && GetWidget()) {
    heartbeat_ = HeartbeatWindow::Observe(GetWidget());
  }
  if (invar_sidebar_) {
    if (!invar_sidebar_->OnAddedToWidget()) {
      if (overlay_) {
        overlay_->SetInvarSidebar(nullptr);
      }
      if (mru_switcher_) {
        mru_switcher_->SetInvarSidebar(nullptr);
      }
      invar_sidebar_.reset();
      if (shortcut_token_ != 0 && browser_) {
        UnregisterShortcutHandler(browser_, shortcut_token_);
        shortcut_token_ = 0;
      }
      if (toast_handler_token_ != 0 && browser_) {
        UnregisterToastHandler(browser_, toast_handler_token_);
        toast_handler_token_ = 0;
      }
      needs_fallback_toolbar_ = true;
    }
  }
  if (needs_fallback_toolbar_) {
    SetTopToolbarVisible(browser_, true);
  }
}

void ZanShellView::RemovedFromWidget() {
  ClearPreWelcomeUnseen();
#if BUILDFLAG(IS_MAC)
  // Restoring a live titlebar can synchronously request another layout.
  auto weak = weak_factory_.GetWeakPtr();
  detaching_mac_window_buttons_ = true;
  RestoreMacWindowButtons();
  if (!weak) {
    return;
  }
  detaching_mac_window_buttons_ = false;
#endif
  ResetSidebarObservation();
  root_view_observation_.Reset();
  last_root_view_size_ = gfx::Size();
  last_sidebar_origin_ = gfx::Point();
  has_sidebar_origin_ = false;
  heartbeat_.reset();
  content_window_drag_.reset();
#if BUILDFLAG(IS_WIN)
  win_flyout_texture_active_ = false;
  if (invar_texture_view_) {
    invar_texture_view_->Detach();
    invar_texture_view_->SetVisible(false);
  }
  if (invar_host_) {
    invar_host_->SetVisible(true);
  }
#endif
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

void ZanShellView::OnViewBoundsChanged(views::View* observed_view) {
  if (!root_view_observation_.IsObservingSource(observed_view)) {
    return;
  }
  if (observed_view && observed_view->size() != last_root_view_size_) {
    last_root_view_size_ = observed_view->size();
    if (invar_sidebar_) {
      invar_sidebar_->ScheduleCoalescedSnapshot();
    }
    ScheduleThemeBoundsNotification();
  }
}

void ZanShellView::OnViewIsDeleting(views::View* observed_view) {
  if (root_view_observation_.IsObservingSource(observed_view)) {
    root_view_observation_.Reset();
  }
  if (multi_contents_view_observation_.IsObservingSource(observed_view)) {
    multi_contents_view_observation_.Reset();
    multi_contents_view_ = nullptr;
    if (content_window_drag_) {
      content_window_drag_->SetViewportView(nullptr);
    }
  }
}

void ZanShellView::SyncInsets() {
  // LayoutZanSidebar already moved a narrow rail below the traffic lights.
  // A wide sidebar shares their row and needs only horizontal clearance.
  const int leading = reserved_top_caption_height() ? 0 : leading_caption_inset_;
  if (invar_sidebar_) {
    invar_sidebar_->SetInsets(/*top_inset=*/0, leading);
  }
#if BUILDFLAG(IS_WIN)
  if (invar_texture_view_) {
    invar_texture_view_->SetInsets(/*top_inset=*/0, leading);
  }
#endif
}

bool ZanShellView::HandleBrowserShortcut(const std::string& action) {
  if (!browser_) {
    return false;
  }
#if BUILDFLAG(IS_WIN)
  if (deferred_invar_init_pending_) {
    CompleteDeferredInvarInit();
  }
#endif
  if (const int space = SpaceIndexFromShortcutAction(action); space >= 0) {
    return invar_sidebar_ && invar_sidebar_->HandleSelectSpaceShortcut(space);
  }
  if (action == "undo_tab_op") {
    return invar_sidebar_ && invar_sidebar_->HandleUndoTabOperationShortcut();
  }
  if (action == "redo_tab_op") {
    return invar_sidebar_ && invar_sidebar_->HandleRedoTabOperationShortcut();
  }
  if (action == "mru_next_tab" || action == "mru_prev_tab") {
    return invar_sidebar_ && mru_switcher_ &&
           mru_switcher_->HandleShortcut(action == "mru_next_tab");
  }
  BrowserWindowInterface* active_browser = browser_;
  if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
    if (ZanWindowGroup* group = mgr->GetGroupForHost(browser_)) {
      if (BrowserWindowInterface* member = group->active_member()) {
        active_browser = member;
      }
    }
  }
  TabStripModel* active_model =
      active_browser ? active_browser->GetTabStripModel() : nullptr;
  content::WebContents* active_wc =
      active_model ? active_model->GetActiveWebContents() : nullptr;
  bool has_other_real_tabs = false;
  if (active_model && IsEmptyPlaceholderTab(active_wc)) {
    for (int i = 0; i < active_model->count(); ++i) {
      content::WebContents* wc = active_model->GetWebContentsAt(i);
      if (wc && !IsEmptyPlaceholderTab(wc)) {
        has_other_real_tabs = true;
        break;
      }
    }
  }
  const EmptyTabCommandAction empty_action = DecideCommandOnEmptyPlaceholder(
      action, IsEmptyPlaceholderTab(active_wc),
      /*close_window_with_empty=*/true, has_other_real_tabs);
  if (empty_action == EmptyTabCommandAction::kCloseWindow) {
    chrome::CloseWindow(browser_);
    return true;
  }
  if (empty_action == EmptyTabCommandAction::kSuppress) {
    return true;
  }
  if (action == "close_tab") {
    if (invar_sidebar_ && invar_sidebar_->HandleClosePinnedTabShortcut()) {
      return true;
    }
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
      const bool target_collapsed = ComputeNextCollapsedOnToggle(cur);
      if (invar_sidebar_) {
        invar_sidebar_->MarkExplicitSidebarToggle(target_collapsed);
      }
      state_controller_->RequestCollapse(target_collapsed);
      return true;
    }
    return false;
  }
#if !BUILDFLAG(IS_MAC)
  // Alt+F / F10: the sidebar's Zan Menu in place of Chromium's own (which
  // lists Chromium Settings), opened from the keys. A sidebar off screen
  // (collapsed with no flyout out, hidden in full screen) has no menu to show:
  // the keys are still taken, so Chromium's never shows either.
  if (action == "show_app_menu") {
    const bool collapsed = state_controller_ && state_controller_->IsCollapsed();
    if (invar_sidebar_ &&
        CanShowSidebarAppMenuShortcut(IsDrawn(), width(), collapsed,
                                      flyout_layout_active_,
                                      collapsed_rail_active_)) {
      // (a Command Bar or Settings over the window would hide the menu
      // behind it: put away first, as Find in Page does)
      if (overlay_ && overlay_->IsShowing()) {
        overlay_->Hide();
      }
      invar_sidebar_->ToggleAppMenuFromShortcut();
#if BUILDFLAG(IS_WIN)
      // (a sidebar drawn through the texture host takes the keys there)
      if (IsUsingTextureHost() && invar_texture_view_) {
        // A Route D member is a WS_CHILD of this window that may hold the
        // Win32 keyboard focus: hand it back to this window's HWND first,
        // with the same native focus helper the legacy sidebar child uses,
        // so the texture view's Views focus has the keys behind it.
        auto* mgr = ZanWindowGroupManager::GetInstance();
        ZanWindowGroup* group = mgr ? mgr->GetGroupForHost(browser_) : nullptr;
        if (group && group->GetActiveMemberWidget() && GetWidget()) {
          FocusInvarNativeViewPlatform(
              nullptr, views::HWNDForWidget(GetWidget()->GetTopLevelWidget()));
        }
        invar_texture_view_->RequestFocus();
      }
#endif
    }
    return true;
  }
#endif
  if (action == "copy_url") {
    // Delegate to the single CopyCurrentUrl() implementation (live per-Profile
    // kDesktopSharingHubEnabled policy, blank/NTP guard, and clipboard sequence
    // + read-back verification so failed Windows clipboard acquisition or
    // EmptyClipboard-without-SetClipboardData suppresses the toast), while
    // always returning true so normal Zan windows consume Ctrl/Cmd+Shift+C
    // cleanly without falling through to AppKit's global Inspect shortcut.
    CopyCurrentUrl(base::NullCallback());
    return true;
  }
  if (!overlay_) {
    return false;
  }
  if (action == "find") {
    if (ShouldHideOverlayBeforeShortcut(action, overlay_->IsShowing())) {
      overlay_->Hide();
    }
    return false;
  }
  if (action == "focus_location") {
    if (IsEmptyPlaceholderTab(active_wc) && empty_ntp_ &&
        empty_ntp_->FocusFromShortcut()) {
      return true;
    }
    std::string initial;
    if (active_wc && !IsEmptyPlaceholderTab(active_wc)) {
      const GURL& url = active_wc->GetLastCommittedURL();
      if (url.is_valid() && url.spec() != "about:blank" &&
          url.spec() != "chrome://newtab/") {
        initial = url.spec();
      }
    }
    return overlay_->ShowFromHost("navigate", "all", initial);
  }
  if (action == "new_tab") {
    if (IsEmptyPlaceholderTab(active_wc) && empty_ntp_ &&
        empty_ntp_->FocusFromShortcut()) {
      return true;
    }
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

bool ZanShellView::ShouldKeepFlyoutOpenForFocus(
    const views::View* focused_view) const {
#if BUILDFLAG(IS_WIN)
  const bool is_texture =
      invar_texture_view_ && focused_view == invar_texture_view_;
  const bool is_remote = !is_texture && IsWinRemoteInputView(focused_view);
  const bool is_win_invar = is_texture || is_remote;
  const bool has_active_text =
      (is_texture &&
       (invar_texture_view_->GetTextInputType() != ui::TEXT_INPUT_TYPE_NONE ||
        invar_texture_view_->HasCompositionText())) ||
      (is_remote && WinRemoteInputViewHasActiveTextInput(focused_view));
  const bool transient_open =
      HasOpenSidebarTransientPopover() || (overlay_ && overlay_->IsShowing());
  return ShouldKeepFlyoutOpenForFocusedView(/*region_contains_focus=*/true,
                                            is_win_invar, has_active_text,
                                            transient_open);
#else
  (void)focused_view;
  return true;
#endif
}

bool ZanShellView::HasOpenSidebarTransientPopover() const {
  return sidebar_transient_open_ || sidebar_press_monitor_ != nullptr ||
         (overlay_ && overlay_->HasOpenSidebarPopup());
}

bool ZanShellView::HasDismissableSidebarTransientPopover() const {
  return sidebar_transient_open_ || sidebar_press_monitor_ != nullptr ||
         (overlay_ && overlay_->HasPendingOrPresentedSidebarPopup());
}

void ZanShellView::CancelFlyoutPassiveFocusRelease() {
  ++flyout_focus_release_gen_;
}

void ZanShellView::ScheduleDismissSidebarTransientPopovers() {
  if (!HasDismissableSidebarTransientPopover()) {
    return;
  }
  const uint64_t generation = ++flyout_focus_release_gen_;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&ZanShellView::CompleteDismissSidebarTransientPopovers,
                     weak_factory_.GetWeakPtr(), generation));
}

void ZanShellView::CompleteDismissSidebarTransientPopovers(
    uint64_t generation) {
  if (generation != flyout_focus_release_gen_) {
    return;
  }
  auto weak = weak_factory_.GetWeakPtr();
  DismissSidebarTransientPopovers();
  if (!weak) {
    return;
  }
  ReleaseFlyoutPassiveFocus();
}

void ZanShellView::ReleaseFlyoutPassiveFocus() {
#if BUILDFLAG(IS_WIN)
  views::FocusManager* focus = GetFocusManager();
  const views::View* focused = focus ? focus->GetFocusedView() : nullptr;
  const bool focused_invar =
      (invar_texture_view_ && invar_texture_view_->HasFocus()) ||
      (focused && IsWinRemoteInputView(focused) && Contains(focused));
  const views::View* target =
      (invar_texture_view_ && invar_texture_view_->HasFocus())
          ? static_cast<const views::View*>(invar_texture_view_)
          : focused;
  if (!focused_invar || ShouldKeepFlyoutOpenForFocus(target)) {
    return;
  }
  const uint64_t generation = ++flyout_focus_release_gen_;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&ZanShellView::CompleteReleaseFlyoutPassiveFocus,
                     weak_factory_.GetWeakPtr(), generation));
#endif
}

void ZanShellView::CompleteReleaseFlyoutPassiveFocus(uint64_t generation) {
#if BUILDFLAG(IS_WIN)
  if (generation != flyout_focus_release_gen_) {
    return;
  }
  const bool pinned_windowed =
      state_controller_ && !state_controller_->IsCollapsed() &&
      !(GetWidget() && GetWidget()->IsFullscreen());
  views::FocusManager* focus = GetFocusManager();
  const views::View* focused = focus ? focus->GetFocusedView() : nullptr;
  const bool focused_invar =
      (invar_texture_view_ && invar_texture_view_->HasFocus()) ||
      (focused && IsWinRemoteInputView(focused) && Contains(focused));
  const views::View* target =
      (invar_texture_view_ && invar_texture_view_->HasFocus())
          ? static_cast<const views::View*>(invar_texture_view_)
          : focused;
  if (pinned_windowed || !GetWidget() || GetWidget()->IsClosed() ||
      !focused_invar || ShouldKeepFlyoutOpenForFocus(target)) {
    return;
  }
  if (!focus) {
    return;
  }
  auto weak = weak_factory_.GetWeakPtr();
  focus->ClearFocus();
  // ClearFocus() synchronously triggers OnBlur -> DismissTransientPopovers ->
  // PushSnapshot, which may close the window or move focus to another control.
  if (!weak || !GetWidget() || GetWidget()->IsClosed() ||
      !GetWidget()->IsActive()) {
    return;
  }
  focus = GetFocusManager();
  if (!focus || focus->GetFocusedView() != nullptr || !browser_) {
    return;
  }
  views::Widget* active_widget = GetWidget();
  if (auto* mgr = ZanWindowGroupManager::GetInstance()) {
    if (ZanWindowGroup* group = mgr->GetGroupForHost(browser_)) {
      if (views::Widget* member_widget = group->GetActiveMemberWidget()) {
        active_widget = member_widget;
      }
    }
  }
  if (!active_widget || !ReclaimBrowserHostFocusPlatform(active_widget)) {
    return;
  }
  if (!weak || !GetWidget() || GetWidget()->IsClosed() ||
      !GetWidget()->IsActive() || !browser_) {
    return;
  }
  focus = GetFocusManager();
  if (!focus || focus->GetFocusedView() != nullptr) {
    return;
  }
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
    if (content::WebContents* active_wc = model->GetActiveWebContents()) {
      active_wc->Focus();
    }
  }
#else
  (void)generation;
#endif
}

BEGIN_METADATA(ZanShellView)
END_METADATA

}  // namespace zan
