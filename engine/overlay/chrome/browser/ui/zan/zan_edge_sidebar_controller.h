#ifndef CHROME_BROWSER_UI_ZAN_ZAN_EDGE_SIDEBAR_CONTROLLER_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_EDGE_SIDEBAR_CONTROLLER_H_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "base/containers/flat_map.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/values.h"
#include "chrome/browser/ui/zan/zan_edge_sidebar_policy.h"
#include "components/prefs/pref_change_registrar.h"
#include "content/public/browser/web_contents_delegate.h"
#include "ui/views/controls/webview/unhandled_keyboard_event_handler.h"
#include "ui/views/view.h"
#include "ui/views/view_observer.h"
#include "ui/views/view_tracker.h"

class BrowserWindowInterface;
class Profile;

namespace content { class JavaScriptDialogManager; class WebContents; }
namespace views { class NativeViewHost; class WebView; }

namespace zan {

// Host controller for the Edge-style right-edge Web-App rail and keep-alive
// docked side web panel. Strictly disabled by default (`zan.edge_sidebar_enabled == false`).
// Panel geometry and visibility are owned solely by BrowserViewTabbedLayoutImpl.
class ZanEdgeSidebarController : public content::WebContentsDelegate,
                                 public views::ViewObserver {
 public:
  using ActiveBrowserGetter = base::RepeatingCallback<BrowserWindowInterface*()>;
  // The rail surface's own Edge sidebar calls, answered to `surface_id`.
  using RailInvoke = base::RepeatingCallback<void(uint64_t req_id, int32_t surface_id,
                                                  const std::string& method, const std::string& params_json)>;

  ZanEdgeSidebarController(base::RepeatingClosure on_state_changed,
                           ActiveBrowserGetter active_browser_getter,
                           RailInvoke on_rail_invoke);
  ZanEdgeSidebarController(const ZanEdgeSidebarController&) = delete;
  ZanEdgeSidebarController& operator=(const ZanEdgeSidebarController&) = delete;
  ~ZanEdgeSidebarController() override;

  void SetContext(Profile* active_profile);
  void BindHostBrowserView(views::View* browser_view);
  void Reset();
  int GetReservedWidth(int window_width_dip) const;
  base::DictValue BuildSnapshotDict() const;
  const std::vector<EdgeSidebarApp>& apps() const { return apps_; }
  // Hands the rail surface what it draws from the window's snapshot (its theme, the page shown, `edgeSidebar`);
  // nothing while no rail is mounted.
  void PushRail(const base::DictValue& window_snapshot);

  bool SetEnabled(bool enabled, std::string* error_out);
  bool AddApp(const base::DictValue& params, base::DictValue* added_out, std::string* error_out);
  bool RemoveApp(const std::string& app_id, std::string* error_out);
  bool ReorderApps(const base::ListValue& ids, std::string* error_out);
  bool ToggleApp(const std::string& app_id, std::string* error_out);
  bool ClosePanel();
  bool ResizePanel(int width_dip, std::string* error_out);
  bool ReloadApp(const std::string& app_id, std::string* error_out);
  bool OpenAppInTab(const std::string& app_id, std::string* error_out);

  // content::WebContentsDelegate:
  content::WebContents* OpenURLFromTab(content::WebContents* source, const content::OpenURLParams& params,
      base::OnceCallback<void(content::NavigationHandle&)> navigation_handle_callback) override;
  content::WebContents* AddNewContents(content::WebContents* source, std::unique_ptr<content::WebContents> new_contents,
      const GURL& target_url, WindowOpenDisposition disposition, const blink::mojom::WindowFeatures& window_features,
      bool user_gesture, bool* was_blocked) override;
  void NavigationStateChanged(content::WebContents* source, content::InvalidateTypes changed_flags) override;
  void CloseContents(content::WebContents* source) override;
  content::JavaScriptDialogManager* GetJavaScriptDialogManager(content::WebContents* source) override;
  bool HandleKeyboardEvent(content::WebContents* source, const input::NativeWebKeyboardEvent& event) override;
  void RunFileChooser(content::RenderFrameHost* render_frame_host, scoped_refptr<content::FileSelectListener> listener,
      const blink::mojom::FileChooserParams& params) override;
  void EnumerateDirectory(content::WebContents* web_contents, scoped_refptr<content::FileSelectListener> listener,
      const base::FilePath& path) override;
  void RequestMediaAccessPermission(content::WebContents* web_contents, const content::MediaStreamRequest& request,
      content::MediaResponseCallback callback) override;
  bool CheckMediaAccessPermission(content::RenderFrameHost* render_frame_host, const url::Origin& security_origin,
      blink::mojom::MediaStreamType type) override;

  // views::ViewObserver:
  void OnViewIsDeleting(views::View* observed_view) override;
  void OnViewBoundsChanged(views::View* observed_view) override;
  void OnViewVisibilityChanged(views::View* observed_view, views::View* starting_view, bool visible) override;
  void OnViewAddedToWidget(views::View* observed_view) override;
  void OnViewRemovedFromWidget(views::View* observed_view) override;

 private:
  class AppPageObserver;
  struct LiveAppEntry {
    LiveAppEntry();
    LiveAppEntry(LiveAppEntry&&);
    LiveAppEntry& operator=(LiveAppEntry&&);
    ~LiveAppEntry();
    std::unique_ptr<content::WebContents> contents;
    std::unique_ptr<AppPageObserver> observer;
    std::string last_title;
  };

  BrowserWindowInterface* GetActiveBrowser() const;
  views::WebView* GetPanelWebView() const;
  void UnbindHostBrowserView(bool host_is_deleting = false);
  void LoadFromPrefs();
  void PersistAppsToPrefs();
  void OnPrefChanged();
  bool EnsurePanelWebView();
  void AttachActiveWebContents();
  content::WebContents* GetOrCreateLiveContents(const EdgeSidebarApp& app);
  void EvictExcessLiveContents();
  void DestroyLiveApp(const std::string& app_id, bool defer_delete);
  void DestroyAllLiveApps(bool defer_delete);
  void PostDeletePending();
  void DeletePending();
  EdgeSidebarApp* FindAppById(const std::string& app_id);
  const EdgeSidebarApp* FindAppById(const std::string& app_id) const;
  std::string FindAppIdForContents(const content::WebContents* contents) const;
  void HandleAppTitleChanged(const std::string& app_id, content::WebContents* contents);
  void HandleAppContentsDestroyed(const std::string& app_id, const content::WebContents* destroyed);
  void InvalidateHostLayout();
  void NotifyStateChanged();
  // The 46 DIP rail: a NativeViewHost child of the BrowserView (laid out by
  // BrowserViewTabbedLayoutImpl by its id) holding an Invar `edge_rail`
  // surface, there only while the sidebar is on.
  void SyncRail();
  void UnmountRail(bool host_is_deleting);
  // Whether Invar's view for the rail's id is still the one it mounted (an id Invar closed may be another's now).
  bool OwnsRailView() const;
  void SyncRailBounds();
  static void OnRailInvokeThunk(void* host_ctx, uint64_t req_id, const char* method, uint32_t method_len,
                                const char* params_json, uint32_t params_len);

  base::RepeatingClosure on_state_changed_;
  ActiveBrowserGetter active_browser_getter_;
  raw_ptr<Profile> active_profile_ = nullptr;
  raw_ptr<views::View> host_browser_view_ = nullptr;
  views::ViewTracker panel_web_view_tracker_;
  base::ScopedObservation<views::View, views::ViewObserver> host_view_observation_{this};
  RailInvoke on_rail_invoke_;
  raw_ptr<views::NativeViewHost> rail_host_ = nullptr;
  base::ScopedObservation<views::View, views::ViewObserver> rail_host_observation_{this};
  int32_t rail_surface_id_ = -1;
  uintptr_t rail_native_view_ = 0;
  std::string rail_pushed_;
  PrefChangeRegistrar pref_registrar_;
  bool writing_pref_ = false;
  bool enabled_ = false;
  bool panel_open_ = false;
  int panel_width_dip_ = kEdgeSidebarDefaultPanelWidthDip;
  std::string active_app_id_;
  std::vector<EdgeSidebarApp> apps_;
  base::flat_map<std::string, LiveAppEntry> live_apps_;
  std::vector<EdgeSidebarLruSlot> lru_slots_;
  uint64_t lru_seq_ = 0;
  std::vector<std::unique_ptr<content::WebContents>> pending_contents_;
  views::UnhandledKeyboardEventHandler unhandled_keyboard_event_handler_;
  base::WeakPtrFactory<ZanEdgeSidebarController> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_EDGE_SIDEBAR_CONTROLLER_H_
