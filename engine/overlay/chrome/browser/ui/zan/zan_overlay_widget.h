#ifndef CHROME_BROWSER_UI_ZAN_ZAN_OVERLAY_WIDGET_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_OVERLAY_WIDGET_H_

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "build/build_config.h"

#include "base/callback_list.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_multi_source_observation.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "build/build_config.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_omnibox_policy.h"
#include "chrome/browser/ui/zan/zan_overlay_floating_policy.h"
#include "chrome/browser/ui/zan/zan_popup.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"
#include "ui/views/widget/widget.h"
#include "ui/views/widget/widget_observer.h"

class BrowserWindowInterface;
namespace tabs {
class ScopedAcceptMouseEventsWhileWindowInactive;
}

namespace views {
class NativeViewHost;
class View;
}  // namespace views

namespace zan {

class HeartbeatWindow;
class PopupMouseDispatch;
class ZanInvarSidebar;
class ZanInvarLoader;
class ZanMruSwitcher;
class ZanPeekWidget;

// Window-level floating native GPU (Pion + Invar) Command Palette, Omnibox,
// Tab Search, and Settings overlay parented to the browser window and covering
// its client area. Owned by the sidebar `ZanShellView` of the same window.
class ZanOverlayWidget : public views::WidgetObserver {
 public:
  ZanOverlayWidget(views::View* anchor_view,
                   BrowserWindowInterface* browser,
                   ZanPeekWidget* peek,
                   std::string window_id);
  ZanOverlayWidget(const ZanOverlayWidget&) = delete;
  ZanOverlayWidget& operator=(const ZanOverlayWidget&) = delete;
  ~ZanOverlayWidget() override;

  bool Show(base::DictValue request);
  bool ShowFromHost(const std::string& intent,
                    const std::string& scope,
                    const std::string& initial_query = std::string());
  bool ShowMruSwitcher(base::DictValue mru_switcher_payload);
  void SetMruSwitcher(ZanMruSwitcher* switcher) { mru_switcher_ = switcher; }
  views::Widget* widget() const { return widget_.get(); }
  // First run: the welcome window. On macOS the overlay opens over the whole
  // display (the request's `anchor`), above every window, while the browser
  // window stays unseen: the opening plays there. The UI then asks for a
  // window of its own size in the middle of the display (`onboardingStage`
  // with w/h, `StageCard`), where Welcome and the import are. `EndStage`, as
  // the overlay goes, shows the browser window where it was; it also happens
  // kStageLimit into an opening that never asks.
  bool ShowWelcome();
  void StageCard(const gfx::Size& size, const gfx::Vector2d& moved);
  void EndStage(bool tearing_down = false, bool browser_destroying = false);
  bool Hide();
  // Hides the overlay only while it shows what the host asked for with
  // `intent` (the sidebar leaving Create a Space closes the theme editor on its
  // draft, never another surface opened since).
  bool HideHostIntent(const std::string& intent);
  uint64_t root_revision() const { return root_revision_; }
  PopupSurface surface() const {
#if BUILDFLAG(IS_MAC)
    if (routed_ && invar_surface_id_ > 0)
      return {OverlayAddress::ForInstance(surface_instance_), surface_instance_};
#endif
    return {invar_surface_id_, surface_instance_};
  }
  void RefreshPopupMouseAccess(bool key_window = true);
  base::Value HandlePopup(const std::string& method,
                          const base::DictValue& params,
                          PopupSurface caller,
                          const PopupOrigin& origin,
                          const gfx::Rect& work_area,
                          const gfx::Point& sidebar_origin_in_screen);
  void DismissPopup();
  base::WeakPtr<ZanOverlayWidget> GetWeakPtr() {
    return weak_factory_.GetWeakPtr();
  }
  const PopupOrigin& popup_owner_origin() const { return popup_owner_.origin; }
  void DismissPopupForOriginSurface(PopupSurface origin_surface) {
    if ((IsShowing() && popup_owner_.origin.surface == origin_surface) ||
        (popup_owner_.pending_origin &&
         popup_owner_.pending_origin->surface == origin_surface)) {
      DismissPopup();
    }
  }
  void OnBrowserWindowDeactivated();
  void ArmPendingSidebarPopupExpiry(const PopupOrigin& origin);
  bool HasOpenSidebarPopup() const;
  bool HasPendingOrPresentedSidebarPopup() const;
  bool ConsumeCancelledPendingPopup(std::string_view popup_id);

  bool IsShowing() const;
  bool IsStaged() const { return stage_; }
  bool IsActive() const { return widget_ && widget_->IsActive(); }
  bool IsFloatingBoost() const;
  bool IsMruSwitcher() const;
  int MruSwitcherItemCount() const;
  bool BlocksContentWindowDrag() const { return IsShowing() && !IsFloatingBoost(); }
  bool CanPresentPopup() const;
  static bool ReclaimOneHiddenOverlay();
  static bool ReclaimHiddenFor(ZanInvarLoader* loader);
#if BUILDFLAG(IS_MAC)
  void ReplyToOverlay(int address, uint64_t request, bool ok,
                      const std::string& payload);
#endif
  void SetInvarSidebar(ZanInvarSidebar* sidebar);
  bool CanPushOmniboxDelta() const;
  void PushInvarOmniboxDeltaOnly(const base::DictValue& omnibox_dict);
  void OnSidebarSnapshotUpdated(
      const base::DictValue& base_snapshot,
      OverlaySnapshotUpdateKind kind = OverlaySnapshotUpdateKind::kBaseState);

  // Internal Win32 subclass callbacks (also directly unit-testable).
  void HandleParentNativeSetFocus();
  void UninstallParentFocusSubclass();

  // views::WidgetObserver:
  void OnWidgetBoundsChanged(views::Widget* widget,
                             const gfx::Rect& new_bounds) override;
  void OnWidgetVisibilityChanged(views::Widget* widget, bool visible) override;
  void OnWidgetVisibilityOnScreenChanged(views::Widget* widget,
                                         bool visible) override;
  void OnWidgetActivationChanged(views::Widget* widget, bool active) override;
  void OnWidgetDestroying(views::Widget* widget) override;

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

  views::Widget* GetBrowserWidget() const;
  void EnsureWidget();
  void DestroyWidget();
  ZanInvarLoader* SurfaceLoader() const;
#if BUILDFLAG(IS_WIN)
  void OnWinRemoteFallback();
#endif
  void ReleaseHiddenInvarOverlay();
  void RegisterHiddenWarm();
  void UnregisterHiddenWarm();
#if BUILDFLAG(IS_WIN)
  void SyncPopupShortcutTarget(const base::DictValue& request, bool open);
#endif
  void PushInvarOverlayState(const base::DictValue& request,
                             bool open,
                             const base::DictValue* prebuilt_base = nullptr);
  void PushInvarOverlayDeltaOnly(const base::DictValue& request, bool open);
  void HandleInvarInvoke(uint64_t req_id,
                         const std::string& method,
                         const std::string& params_json);
  gfx::Rect MruSwitcherBoundsFor(views::Widget* browser_widget) const;
  void SyncBounds();
  void ApplyWindowCorners();
#if BUILDFLAG(IS_MAC)
  bool CanExecuteBrowserCommand(int command_id) const;
  void ExecuteBrowserCommand(int command_id);
  void ApplyMacWindowCorners(views::Widget* browser_widget);
  void OnWidgetShowStateChanged(views::Widget* widget) override;
#endif
  void KickVsyncPump();
  void MaybeRefreshDefaultBrowserStatus();
  bool BeginRemoteFrameCloak(ZanInvarLoader* loader);
  void ScheduleRemoteFrameUncloak();
  void EndRemoteFrameCloak();
  void OnRemoteFrameHidden();
  void InstallParentFocusSubclass();
  void FocusInvarSurface(bool request_view_focus);
  void OnInvarHostFocused();
  void OnStageTimeout();
  bool HideInternal(bool restore_member_focus, bool externally_hidden = false);
  void HideIfFocusMovedToBrowser(uint64_t revision);
  bool ClosePopup(const std::string& reason, bool field_in_sidebar = false);
  PopupOwner popup_owner_;
  void InvalidatePopupSurface();
  void ReleasePopupKeyboard(bool to_sidebar);
  uint64_t surface_instance_ = 1;
#if BUILDFLAG(IS_MAC)
  bool routed_ = false;
  std::vector<std::unique_ptr<tabs::ScopedAcceptMouseEventsWhileWindowInactive>>
      popup_mouse_access_;
  std::unique_ptr<PopupMouseDispatch> popup_mouse_dispatch_;
#endif
  gfx::Rect popup_screen_bounds_;
  bool stage_ = false;
  gfx::Rect stage_screen_bounds_;
  // How far up from that display's foot a Dock shown along it reaches (0: none).
  int stage_dock_ = 0;
  base::OneShotTimer stage_timer_;
  base::OneShotTimer pending_popup_timer_;
  uint64_t root_revision_ = 0;

  raw_ptr<views::View> anchor_view_;
  raw_ptr<BrowserWindowInterface> browser_;
  raw_ptr<ZanPeekWidget> peek_;
  const std::string window_id_;

  std::unique_ptr<views::Widget> widget_;
  std::unique_ptr<HeartbeatWindow> heartbeat_;
  raw_ptr<views::NativeViewHost> invar_host_ = nullptr;
  raw_ptr<ZanInvarSidebar> invar_sidebar_ = nullptr;
  raw_ptr<ZanMruSwitcher> mru_switcher_ = nullptr;
  raw_ptr<ZanInvarLoader> owner_ = nullptr;
#if BUILDFLAG(IS_WIN)
  base::CallbackListSubscription remote_fallback_sub_;
  bool focus_active_web_contents_on_hide_ = false;
#endif
  int32_t invar_surface_id_ = -1;
  bool invar_attached_ = false;
  bool visual_cleared_ = false;
  bool remote_frame_stale_ = false;
  bool remote_frame_cloaked_ = false;
  uint64_t remote_cloak_generation_ = 0;
  base::OneShotTimer remote_cloak_fallback_timer_;
  bool focusing_invar_surface_ = false;
  uint64_t overlay_open_seq_ = 0;
  base::DictValue last_overlay_request_;
  std::string floating_boost_profile_id_;
  raw_ptr<views::Widget> browser_widget_ = nullptr;
  std::unique_ptr<views::Widget::PaintAsActiveLock> paint_as_active_lock_;

  base::TimeTicks show_grace_until_;
  base::TimeTicks last_show_time_;
  std::string last_show_signature_;
  OverlaySyncState overlay_sync_state_;
  ZanSnapshotGate overlay_snapshot_gate_;
  std::string last_omnibox_delta_json_;
  base::OneShotTimer release_hidden_timer_;

  base::ScopedMultiSourceObservation<views::Widget, views::WidgetObserver>
      widget_observations_{this};
  base::WeakPtrFactory<ZanOverlayWidget> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_OVERLAY_WIDGET_H_
