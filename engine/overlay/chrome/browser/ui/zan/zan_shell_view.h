#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SHELL_VIEW_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SHELL_VIEW_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/callback_list.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "chrome/browser/ui/zan/zan_rail_in_place_policy.h"
#include "chrome/browser/ui/zan/zan_sidebar_push_policy.h"
#include "third_party/skia/include/core/SkRegion.h"
#include "ui/base/metadata/metadata_header_macros.h"
#include "ui/events/event_observer.h"
#include "ui/gfx/animation/animation_delegate.h"
#include "ui/gfx/animation/slide_animation.h"
#include "ui/gfx/geometry/size.h"
#include "ui/views/view.h"
#include "ui/views/view_observer.h"
#include "ui/views/view_targeter_delegate.h"
#include "ui/views/widget/widget_observer.h"

class BrowserWindowInterface;
class ShadowFrameView;
struct ZanInvarRect;

namespace gfx {
class Point;
}

namespace tabs {
class VerticalTabStripStateController;
}

namespace views {
class EventMonitor;
class NativeViewHost;
}  // namespace views

namespace zan {

// Whether the host viewport currently belongs to another Profile.
bool IsHostShowingMember(BrowserWindowInterface* host);

struct PopupSurface;
class HeartbeatWindow;
class ZanContentWindowDragController;
class ZanEmptyNtpController;
class ZanInvarSidebar;
class ZanMruSwitcher;
class ZanOverlayWidget;
class ZanPeekWidget;
class ZanToastWidget;
#if BUILDFLAG(IS_WIN)
class ZanInvarTextureViewWin;
#endif

// Native GPU (Pion + Invar) sidebar container view. Also owns the window-scoped
// native surfaces (floating Cmd+K / Settings overlay and Peek) so their
// lifetime is bounded by this browser window's vertical tab strip region.
class ZanShellView : public views::View,
                     public views::ViewObserver,
                     public views::ViewTargeterDelegate,
                     public views::WidgetObserver,
                     public ui::EventObserver,
                     public gfx::AnimationDelegate {
  METADATA_HEADER(ZanShellView, views::View)

 public:
  ZanShellView(BrowserWindowInterface* browser,
               tabs::VerticalTabStripStateController* state_controller,
               base::RepeatingCallback<void(int)> set_user_width = {});
  ZanShellView(const ZanShellView&) = delete;
  ZanShellView& operator=(const ZanShellView&) = delete;
  ~ZanShellView() override;

  const std::string& window_id() const { return window_id_; }

  using views::View::OnEvent;  // Keep normal event dispatch alongside observation.
  void SetSidebarTransientOpen(bool open);
  void DismissSidebarTransientPopovers();
  void ScheduleDismissSidebarTransientPopovers();
  bool ShowCommandOverlay(const std::string& intent,
                          const std::string& scope,
                          const std::string& initial_query = std::string());
  ZanOverlayWidget* overlay() const { return overlay_.get(); }
  ZanMruSwitcher* mru_switcher() const { return mru_switcher_.get(); }
  bool ShowToast(const std::string& message);
  // One about something that did not go through, with an info mark for its check.
  bool ShowNoticeToast(const std::string& message);
  bool ShowActionToast(const std::string& message,
                       const std::string& action_kind,
                       int action_tab_id,
                       base::OnceClosure on_action,
                       bool notice = false);
  void DismissActionToast();
  void DismissToastIfActionTab(int tab_id);
  void DismissToastIfActionTabRemoved(int tab_id);
  void DismissDrmRetryToastIfNotVisible(
      const std::vector<int>& visible_tab_ids);
  void CopyCurrentUrl(base::OnceCallback<void(bool)> done);
  PopupSurface FlyoutTextureSurface() const;
  bool IsOverlayShowing() const;
  bool IsEmptyNtpShowing() const;
  bool CanPushOverlayOmniboxDelta() const;
  void NotifyOverlayOmniboxUpdated(const base::DictValue& omnibox_dict);
  void NotifyOverlaySnapshotUpdated(const base::DictValue& base_snapshot,
                                    bool omnibox_only = false);
#if BUILDFLAG(IS_WIN)
  bool IsEmptyNtpShowingLegacyHwnd() const;
  void OnSidebarSnapshotEncoded(const std::string& encoded_json);
  void OnSidebarTransientSnapshotEncoded(const std::string& encoded_json);
  bool IsUsingTextureHost() const { return win_flyout_texture_active_; }
  ZanInvarTextureViewWin* texture_host_view() const {
    return invar_texture_view_.get();
  }
#endif

#if BUILDFLAG(IS_MAC)
  ZanEmptyNtpController* empty_ntp() const { return empty_ntp_.get(); }
  void SyncMacWindowButtons(bool normal_host, bool fullscreen);
#endif
  void SetToolbarHeightInset(int toolbar_height);
  void SetCaptionWidthInset(int caption_width);
  void SetTrailingSeamInsetDip(int inset_dip);
  int trailing_seam_inset_dip() const { return trailing_seam_inset_dip_; }
  void SetFlyoutLayoutActive(bool active, ShadowFrameView* shadow);
  bool flyout_layout_active() const { return flyout_layout_active_; }
  bool ShouldKeepFlyoutOpenForFocus(const views::View* focused_view) const;
  bool HasOpenSidebarTransientPopover() const;
  bool HasDismissableSidebarTransientPopover() const;
  void ReleaseFlyoutPassiveFocus();
  void CancelFlyoutPassiveFocusRelease();
  void SetDockingFlyoutActive(bool active, ShadowFrameView* shadow = nullptr);
  bool docking_flyout_active() const { return docking_flyout_active_; }
  void SetCollapsedRailActive(bool active);
  bool collapsed_rail_active() const { return collapsed_rail_active_; }
  int CollapsedRailWidthDip() const;
  bool HasRailInPlaceUiCap() const;
  bool IsRailInPlaceHostCapEnabled() const;
  bool IsRightSideHostCapEnabled() const;
  bool IsRailInPlaceActive() const;
  bool IsRightSideActive() const;
  void SetLaidOutExpandedSurfaceWidthDip(int width_dip);
  int laid_out_expanded_surface_width_dip() const {
    return laid_out_expanded_surface_width_dip_;
  }
  void SetRestingGapDip(int gap_dip);
  int resting_gap_dip() const { return resting_gap_dip_; }
  void SetShadowRoomDip(int shadow_room_dip);
  int shadow_room_dip() const { return shadow_room_dip_; }
  void EnsureShadowRoomTargeterInstalled();

  // views::ViewTargeterDelegate:
  bool DoesIntersectRect(const views::View* target,
                         const gfx::Rect& rect) const override;
  void OnRailInPlaceMotionEvent(RailInPlaceMotionEvent event);
  void OnRailInPlaceMotionSettled(RailMotionPresentation presentation);
  void SetRailTransientCallback(base::RepeatingCallback<void(bool)> cb) {
    rail_transient_cb_ = std::move(cb);
  }
  RailInPlaceMotionState rail_in_place_motion_state() const {
    return rail_in_place_motion_state_;
  }
  int GetFlyoutWindowInset() const;
  void UpdateFlyoutShadowClip(ShadowFrameView* shadow) const;
  void SetFlyoutCornerRadii(int top_radius_dip,
                            int bottom_radius_dip,
                            ShadowFrameView* shadow);
  void BindEmptyNtpHost(views::View* multi_contents_view);
  std::optional<int> ResizeSidebarToWidth(int width);
  // A sidebar panel asks for `extra_dip` more than the docked sidebar's width
  // (0: no more): the page slides aside by as much without being resized
  // (zan_sidebar_push_policy.h). The layout reads what shows now and says
  // back what it gave and how wide the shell is without it.
  void SetSidebarPush(int extra_dip);
  int sidebar_push_shown_dip() const;
  bool sidebar_push_active() const;
  void SetSidebarPushLaidOut(int docked_width_dip);
  int sidebar_push_docked_width_dip() const {
    return sidebar_push_docked_width_dip_;
  }
  views::View* PrepareExtensionPopupAnchor(int x, int y, int w, int h);
  views::View* GetExtensionPopupAnchor() const;
  int reserved_top_caption_height() const;

  // Returns true if `point_in_shell_view` (in this view's DIP coordinates)
  // falls inside a drag strip reported by the native GPU sidebar surface.
  bool IsPointInDraggableRegion(const gfx::Point& point_in_shell_view) const;
  void SetDraggableRegion(SkRegion region);
  bool HandleBrowserShortcut(const std::string& action);

  // views::View:
  void Layout(PassKey) override;
  void OnBoundsChanged(const gfx::Rect& previous_bounds) override;
  void VisibilityChanged(views::View* starting_from, bool is_visible) override;
  void AddedToWidget() override;
  void RemovedFromWidget() override;
  void OnThemeChanged() override;

  // views::ViewObserver:
  void OnViewBoundsChanged(views::View* observed_view) override;
  void OnViewIsDeleting(views::View* observed_view) override;

  // gfx::AnimationDelegate:
  void AnimationProgressed(const gfx::Animation* animation) override;
  void AnimationEnded(const gfx::Animation* animation) override;
  void AnimationCanceled(const gfx::Animation* animation) override;

 private:
  void InitInvarSidebar();
  void AttachSidebarToWidget();
#if BUILDFLAG(IS_WIN)
  void CompleteDeferredInvarInit();
#endif
  void ResetSidebarObservation();
  void OnEvent(const ui::Event& event) override;
  void OnWidgetActivationChanged(views::Widget* widget, bool active) override;
  void OnWidgetDestroying(views::Widget* widget) override;
  void OnWidgetShowStateChanged(views::Widget* widget) override;
  // Tells the sidebar the window went into or out of full screen (the Zan
  // Menu's Full Screen row says which way it goes), however the change came.
  void NoteFullscreenChange();

  void SyncInsets();
#if BUILDFLAG(IS_MAC)
  struct MacWindowButtons;
  struct MacWindowButtonsUpdate;
  void OnWidgetClosing(views::Widget* widget) override;
  bool HasLiveMacWindow() const;
  void RestoreMacWindowButtons();
  uint64_t mac_window_buttons_generation_ = 0;
  bool detaching_mac_window_buttons_ = false;
  struct DeleteMacWindowButtons {
    void operator()(MacWindowButtons* buttons) const;
  };
  std::unique_ptr<MacWindowButtons, DeleteMacWindowButtons> mac_window_buttons_;
#endif
  void ScheduleThemeBoundsNotification();
  bool theme_notification_pending_ = false;
#if BUILDFLAG(IS_WIN)
  void EnsureWinTextureView();
  void OnWinRemoteFallback();
  void SyncWinFlyoutTextureHost(ShadowFrameView* shadow = nullptr);
  void OnWinFlyoutTextureHalted();
  void OnWinFlyoutTextureFrameStateChanged();
  void OnWinFlyoutTextureInvokeJson(uint64_t req_id,
                                    int32_t surface_id,
                                    const std::string& method,
                                    const std::string& params_json);
  void OnWinFlyoutTextureDragRects(const ZanInvarRect* rects, uint32_t count);
  bool OnWinFlyoutTextureUnhandledKey(uint32_t key_code, uint32_t mods);
#endif
  void OnRailPinFallbackTimeout();
  void CompleteReleaseFlyoutPassiveFocus(uint64_t generation);
  void CompleteDismissSidebarTransientPopovers(uint64_t generation);
  void DismissSidebarInlinePopovers();
  void DismissSidebarTransientPopoversInternal(bool dismiss_active_host_popup);
  void OnCopyCurrentUrlVerified(std::u16string expected,
                                base::OnceCallback<void(bool)> done,
                                std::u16string actual);

  raw_ptr<BrowserWindowInterface> browser_;
  raw_ptr<tabs::VerticalTabStripStateController> state_controller_;
  base::RepeatingCallback<void(int)> set_user_width_;
  // The adjacent toolbar also anchors toasts. It is not sidebar padding.
  int adjacent_toolbar_height_ = 0;
  int leading_caption_inset_ = 0;
  int trailing_seam_inset_dip_ = 0;
  SidebarPushMove sidebar_push_;
  gfx::SlideAnimation sidebar_push_slide_{this};
  // The shell's width without the push while one shows, 0 otherwise.
  int sidebar_push_docked_width_dip_ = 0;
  bool flyout_layout_active_ = false;
  bool docking_flyout_active_ = false;
  bool collapsed_rail_active_ = false;
  RailInPlaceMotionState rail_in_place_motion_state_ =
      RailInPlaceMotionState::kIdle;
  base::OneShotTimer rail_pin_fallback_timer_;
  int flyout_top_corner_radius_dip_ = 0;
  int flyout_bottom_corner_radius_dip_ = 0;
  const std::string window_id_;
  uint64_t shortcut_token_ = 0;
  uint64_t toast_handler_token_ = 0;
  SkRegion draggable_region_;

  // `overlay_` holds a raw pointer to `peek_`, so it is declared (and thus
  // destroyed) after it. `invar_sidebar_` borrows `invar_host_` (a child View),
  // so it is torn down before `~View()` deletes children.
  std::unique_ptr<ZanPeekWidget> peek_;
  std::unique_ptr<ZanOverlayWidget> overlay_;
  std::unique_ptr<ZanMruSwitcher> mru_switcher_;
  std::unique_ptr<ZanEmptyNtpController> empty_ntp_;
  std::unique_ptr<ZanToastWidget> toast_;
  raw_ptr<views::NativeViewHost> invar_host_ = nullptr;
#if BUILDFLAG(IS_WIN)
  raw_ptr<ZanInvarTextureViewWin> invar_texture_view_ = nullptr;
  base::CallbackListSubscription win_remote_fallback_sub_;
  bool win_flyout_texture_fallback_ = false;
  bool win_flyout_texture_active_ = false;
  bool deferred_invar_init_pending_ = false;
  bool pending_auto_welcome_ = false;
#endif
  uint64_t flyout_focus_release_gen_ = 0;
  bool sidebar_transient_open_ = false;
  int laid_out_expanded_surface_width_dip_ = 0;
  int resting_gap_dip_ = 0;
  int shadow_room_dip_ = 0;
  bool shadow_room_targeter_installed_ = false;
  base::RepeatingCallback<void(bool)> rail_transient_cb_;
  raw_ptr<views::View> extension_popup_anchor_ = nullptr;
  bool last_fullscreen_ = false;
  // Whether this window has had its one chance to open the first-run welcome.
  bool welcome_considered_ = false;
  bool pre_welcome_unseen_ = false;
  base::OneShotTimer pre_welcome_unseen_timer_;
  inline static bool auto_welcome_shown_ = false;
  views::Widget* PreWelcomeTargetWidget();
  bool ShouldAutoShowOnboardingNow() const;
  void ClearPreWelcomeUnseen();
  void ShowWelcome(bool mark_seen = false);
  std::unique_ptr<ZanInvarSidebar> invar_sidebar_;
  std::unique_ptr<HeartbeatWindow> heartbeat_;
  std::unique_ptr<ZanContentWindowDragController> content_window_drag_;
  raw_ptr<views::View> multi_contents_view_ = nullptr;
  base::ScopedObservation<views::View, views::ViewObserver>
      multi_contents_view_observation_{this};
#if BUILDFLAG(IS_WIN)
#endif
  bool needs_fallback_toolbar_ = false;
  base::ScopedObservation<views::Widget, views::WidgetObserver>
      widget_observation_{this};
  std::unique_ptr<views::EventMonitor> sidebar_press_monitor_;
  base::ScopedObservation<views::View, views::ViewObserver>
      root_view_observation_{this};
  gfx::Size last_root_view_size_;
  gfx::Point last_sidebar_origin_;
  bool has_sidebar_origin_ = false;
  base::WeakPtrFactory<ZanShellView> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SHELL_VIEW_H_
