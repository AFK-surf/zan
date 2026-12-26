#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DRM_TAB_HELPER_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DRM_TAB_HELPER_H_

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "build/build_config.h"
#include "chrome/browser/ui/tabs/tab_strip_model_observer.h"
#include "chrome/browser/ui/zan/zan_drm_eme_policy.h"
#include "chrome/browser/ui/zan/zan_drm_tab_controller.h"
#include "chrome/browser/ui/zan/zan_drm_wiring_policy.h"
#include "components/prefs/pref_change_registrar.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/browser/web_contents_user_data.h"
#include "ui/gfx/native_ui_types.h"

class PrefRegistrySimple;
class Profile;
class TabStripModel;

namespace content {
class NavigationHandle;
class NavigationThrottleRegistry;
class WebContents;
}  // namespace content

namespace zan {

struct DrmEmeSignal;

inline constexpr char kDrmTabEnabledPref[] = "zan.mixed_drm_tab.enabled";
inline constexpr char kDrmTabAutoDedicatedPref[] =
    "zan.mixed_drm_tab.auto_switch_dedicated";
inline constexpr char kDrmTabAutoEmePref[] =
    "zan.mixed_drm_tab.auto_switch_on_eme";
inline constexpr char kDrmTabAllowlistPref[] = "zan.mixed_drm_tab.allowlist";
inline constexpr char kDrmTabOnDemandAllowlistPref[] =
    "zan.mixed_drm_tab.on_demand_allowlist";
inline constexpr char kDrmTabDenylistPref[] = "zan.mixed_drm_tab.denylist";
inline constexpr char kDrmTabSwitch[] = "zan-mixed-drm-tab";

void RegisterDrmTabProfilePrefs(PrefRegistrySimple* registry);
bool IsDrmTabEnabled(Profile* profile);
bool IsSystemDrmAvailable();
DrmRoutingConfig DrmRoutingConfigFromPrefs(Profile* profile);
base::DictValue BuildDrmSnapshotDict(const DrmDisplaySnapshot& snap);
#if BUILDFLAG(IS_MAC)
void* DrmMacNativeViewHandle(gfx::NativeView view);
#endif

struct DrmTabCounters {
  uint64_t helpers_alive = 0;
  uint64_t helpers_created = 0;
  uint64_t throttles_added = 0;
  uint64_t containers_created = 0;
  uint64_t activations_timed_out = 0;
  uint64_t prompts_shown = 0;
  uint64_t prompts_hidden = 0;
  uint64_t cookies_read_calls = 0;
  uint64_t cookies_write_calls = 0;
  uint64_t leaving_loads_sent = 0;
  uint64_t shortcuts_run = 0;
  uint64_t park_transitions = 0;
  uint64_t eme_failures_reported = 0;
};

const DrmTabCounters& GetDrmTabCounters();

class ZanDrmTabHelper final
    : public content::WebContentsObserver,
      public content::WebContentsUserData<ZanDrmTabHelper>,
      public DrmTabControllerClient {
 public:
  ZanDrmTabHelper(const ZanDrmTabHelper&) = delete;
  ZanDrmTabHelper& operator=(const ZanDrmTabHelper&) = delete;
  ~ZanDrmTabHelper() override;

  bool ShouldThrottleAskController(uint64_t nav_id,
                                   bool is_renderer_initiated,
                                   bool is_history,
                                   bool is_reload,
                                   bool is_restore) const {
    return nav_tracker_.ShouldThrottleAskController(
        nav_id, is_renderer_initiated, is_history, is_reload, is_restore);
  }
  bool OnNavigationRequested(const DrmUrl& url) {
    return controller_ && controller_->OnChromiumNavigationRequested(url);
  }
  bool GoBack() { return controller_ && controller_->GoBack(); }
  bool GoForward() { return controller_ && controller_->GoForward(); }
  bool Reload(bool bypass_cache) {
    return controller_ && controller_->Reload(bypass_cache);
  }
  bool Stop() { return controller_ && controller_->Stop(); }
  bool FocusPage() { return controller_ && controller_->FocusPage(); }
  void OnUserToggleMute(bool muted);

  void SetActiveInStrip(bool active);
  void OnTabBoundsChanged() {
    if (controller_) controller_->OnTabBoundsChanged();
  }
  void OnTabZoomChanged(double f) {
    if (controller_) controller_->OnTabZoomChanged(f);
  }
  void OnConfigChanged(DrmRoutingConfig c) {
    if (controller_) controller_->OnConfigChanged(std::move(c));
  }
  void OnEmePlaybackFailure(uint64_t s);
  bool OnPromptDecision(DrmPromptChoice c, uint64_t id) {
    return controller_ && controller_->OnPromptDecision(c, id);
  }
  void OnUserSwitchToChromium() {
    if (controller_) controller_->OnUserSwitchToChromium();
  }
  void OnUserRequestContainer() {
    if (controller_) controller_->OnUserRequestContainer();
  }
  std::string CurrentRetryScopeKey() const {
    return controller_ ? controller_->CurrentRetryScopeKey() : std::string();
  }
  bool OnUserRetryFallbackToast(std::string_view expected_scope) {
    return controller_ && controller_->OnUserRetryFallbackToast(expected_scope);
  }
  void OnUserForgetChoice() {
    if (controller_) controller_->OnUserForgetChoice();
  }
  void NotifyRuntimeUnavailable();
  const DrmDisplaySnapshot& snapshot() const { return snapshot_; }
  base::WeakPtr<ZanDrmTabHelper> GetWeakPtr() {
    return weak_factory_.GetWeakPtr();
  }
  const DrmTabCounters& counters() const { return counters_; }
  bool container_focused() const { return container_focused_; }
  bool user_muted() const { return parking_mute_.user_muted(); }
  void OnDetachingFromWindow();
  DrmTabController* controller() { return controller_.get(); }
  void SetDisplayStateChangedCallback(base::RepeatingClosure cb) {
    on_display_changed_ = std::move(cb);
  }
  using ShortcutCallback =
      base::RepeatingCallback<void(content::WebContents*, DrmHostShortcut)>;
  void SetShortcutHandler(ShortcutCallback h) {
    on_shortcut_ = std::move(h);
  }
  using FallbackToastCallback =
      base::RepeatingCallback<void(content::WebContents*, DrmFallbackReason)>;
  void SetFallbackToastHandler(FallbackToastCallback h) {
    on_fallback_toast_ = std::move(h);
  }

  // content::WebContentsObserver:
  void DidStartNavigation(content::NavigationHandle* handle) override;
  void DidFinishNavigation(content::NavigationHandle* handle) override;
  void DidUpdateAudioMutingState(bool muted) override;
  void OnVisibilityChanged(content::Visibility visibility) override;
  void WebContentsDestroyed() override;
  // DrmTabControllerClient:
  std::unique_ptr<DrmContainerHost> CreateDrmContainerHost(
      DrmContainerBackend backend) override;
  void* GetDrmNativeParentView() override;
  DrmContainerBounds GetDrmContainerBounds() override;
  std::string GetDrmUserAgent(DrmContainerBackend) override { return {}; }
  void DeleteDrmContainerHostSoon(
      std::unique_ptr<DrmContainerHost> host) override;
  void ScheduleDrmActivationTimeout(uint64_t generation) override;
  DrmUrl CanonicalizeDrmUrl(std::string_view url) override;
  void SetChromiumPageParked(bool parked) override;
  bool IsChromiumPageNavigating() override {
    return nav_tracker_.IsNavigating() ||
           static_cast<bool>(pending_leaving_handle_);
  }
  void LoadUrlInChromium(const DrmUrl& url) override;
  bool DrmPageAreaHasKeyboard() override;
  void OnDrmContainerFocusChanged(bool f) override { container_focused_ = f; }
  void OnDrmContainerFullscreenChanged(bool fullscreen) override;
  void RunDrmHostShortcut(DrmHostShortcut shortcut) override;
  void ReadProfileCookies(const DrmUrl& url,
                          std::function<void(DrmCookieList)> cb) override;
  void WriteProfileCookies(const DrmUrl& url,
                           const DrmCookieList& set,
                           const DrmCookieList& gone) override;
  int64_t NowUnixSec() override;
  void PersistDrmAutoSwitchOnEme() override;
  void PersistDrmDenylistDomain(std::string_view domain) override;
  void PersistDrmOnDemandAllowlistDomain(std::string_view domain) override;
  void RemoveDrmDenylistDomain(std::string_view domain) override;
  void RemoveDrmOnDemandAllowlistDomain(std::string_view domain) override;
  void ClearDrmAutoSwitchOnEme() override;
  void ShowDrmPrompt(const DrmPromptRequest& request) override;
  void HideDrmPrompt() override;
  void OnDrmDisplayStateChanged() override;

 private:
  friend class content::WebContentsUserData<ZanDrmTabHelper>;
  explicit ZanDrmTabHelper(content::WebContents* contents);
  void OnPrefsChanged();
  void SyncZoomFromWebContents();
  void HandleShownChanged(bool shown);
  void OnDrmEmeSignal(const DrmEmeSignal& signal);
  void OnDeferredEmeFailureFired();
  void CancelPendingEmeFailure();
  void OnActivationTimeoutFired(uint64_t generation);
  void OnPeriodicCookieWritebackTick();
  void RefreshSnapshot();
  DrmInFlightNavTracker nav_tracker_;
  base::WeakPtr<content::NavigationHandle> pending_leaving_handle_;
  PrefChangeRegistrar pref_registrar_;
  DrmParkingMuteState parking_mute_;
  DrmTabShownTracker shown_tracker_;
  DrmEmeDeferredFailureState deferred_eme_failure_;
  uint64_t eme_signal_serial_ = 1;
  std::string eme_last_origin_and_path_;
  std::string eme_last_media_scope_;
  DrmTabCounters counters_;
  std::optional<DrmPromptRequest> active_prompt_;
  DrmDisplaySnapshot snapshot_;
  DrmUrl last_container_url_;
  bool container_focused_ = false;
  bool container_fullscreen_ = false;
  base::OneShotTimer activation_timer_;
  base::OneShotTimer eme_defer_timer_;
  base::RepeatingTimer cookie_writeback_timer_;
  base::RepeatingClosure on_display_changed_;
  ShortcutCallback on_shortcut_;
  FallbackToastCallback on_fallback_toast_;
  std::unique_ptr<DrmTabController> controller_;
  base::WeakPtrFactory<ZanDrmTabHelper> weak_factory_{this};
  WEB_CONTENTS_USER_DATA_KEY_DECL();
};
void MaybeAddDrmNavigationThrottle(
    content::NavigationThrottleRegistry& registry);
class ZanDrmTabStripObserver final : public TabStripModelObserver {
 public:
  explicit ZanDrmTabStripObserver(TabStripModel* model);
  ZanDrmTabStripObserver(const ZanDrmTabStripObserver&) = delete;
  ZanDrmTabStripObserver& operator=(const ZanDrmTabStripObserver&) = delete;
  ~ZanDrmTabStripObserver() override;
  void OnTabStripModelChanged(
      TabStripModel* tab_strip_model,
      const TabStripModelChange& change,
      const TabStripSelectionChange& selection) override;
  void OnSplitTabChanged(const SplitTabChange& change) override;
  void OnTabStripModelDestroyed(TabStripModel* tab_strip_model) override;
  void SetCallbacks(
      base::RepeatingClosure on_display_changed,
      ZanDrmTabHelper::ShortcutCallback on_shortcut,
      ZanDrmTabHelper::FallbackToastCallback on_fallback_toast =
          ZanDrmTabHelper::FallbackToastCallback());
 private:
  void AttachIfEnabled(content::WebContents* contents, bool active_in_strip);
  void ApplyCallbacksToHelper(ZanDrmTabHelper* helper);
  void SyncVisibleInStrip();
  raw_ptr<TabStripModel> model_ = nullptr;
  base::RepeatingClosure on_display_changed_;
  ZanDrmTabHelper::ShortcutCallback on_shortcut_;
  ZanDrmTabHelper::FallbackToastCallback on_fallback_toast_;
  std::vector<base::WeakPtr<ZanDrmTabHelper>> visible_helpers_;
};

void SetDrmTabStripCallbacks(
    TabStripModel* model,
    base::RepeatingClosure on_display_changed,
    ZanDrmTabHelper::ShortcutCallback on_shortcut,
    ZanDrmTabHelper::FallbackToastCallback on_fallback_toast =
        ZanDrmTabHelper::FallbackToastCallback());

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DRM_TAB_HELPER_H_
