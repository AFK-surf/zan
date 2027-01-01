#ifndef CHROME_BROWSER_UI_ZAN_ZAN_INVAR_SIDEBAR_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_INVAR_SIDEBAR_H_

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "base/callback_list.h"
#include "base/containers/flat_map.h"
#include "base/containers/flat_set.h"
#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/functional/callback_helpers.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/raw_ptr_exclusion.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "build/build_config.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_manager_observer.h"
#include "chrome/browser/ui/tabs/tab_strip_model_observer.h"
#include "chrome/browser/ui/zan/zan_address_anchor_policy.h"
#include "chrome/browser/ui/zan/zan_default_browser_policy.h"
#include "chrome/browser/ui/zan/zan_download_drag_policy.h"
#include "chrome/browser/ui/zan/zan_essentials_policy.h"
#include "chrome/browser/ui/zan/zan_hooks.h"
#include "chrome/browser/ui/zan/zan_arc_import_open_tabs_policy.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_mac_menu_policy.h"
#include "chrome/browser/ui/zan/zan_pinned_tab_policy.h"
#include "chrome/browser/ui/zan/zan_sync_pin_transactions.h"
#include "chrome/browser/ui/zan/zan_popup.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "chrome/browser/ui/zan/zan_sidebar_dismiss_policy.h"
#include "chrome/browser/ui/zan/zan_sidebar_mode_policy.h"
#include "chrome/browser/ui/zan/zan_sidebar_snapshot_policy.h"
#include "chrome/browser/ui/zan/zan_space_tab_policy.h"
#include "chrome/browser/ui/zan/zan_split_drag_policy.h"
#include "chrome/browser/ui/zan/zan_tab_undo_policy.h"
#include "chrome/browser/ui/zan/zan_tab_batch_policy.h"
#include "chrome/browser/ui/zan/zan_tab_tearoff_policy.h"
#include "chrome/browser/ui/zan/zan_toast_policy.h"
#include "chrome/browser/ui/zan/zan_updater_policy.h"
#include "chrome/browser/ui/zan/zan_tab_drag_perf_policy.h"
#include "chrome/browser/ui/zan/zan_webview_drag_policy.h"
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"
#include "chrome/common/chrome_version.h"
#include "components/prefs/pref_change_registrar.h"
#include "ui/gfx/geometry/point.h"
#include "ui/gfx/geometry/rect.h"

class BrowserWindowInterface;
struct BrowserWindowCreateParams;
class Profile;
class ProfileManager;
class TabStripModel;

namespace tabs {
class VerticalTabStripStateController;
}

namespace views {
class NativeViewHost;
class View;
class Widget;
}

namespace zoom {
class ZoomController;
}

namespace zan {

struct SessionPlacement;
struct ZanDownloadDragDiskProbe;
enum class ToolbarIntent;
class ZanArcImport;
class ZanBoostManager;
class ZanDownloadObserver;
class ZanDownloadThumbnailer;
enum class DrmFallbackReason;
enum class DrmHostShortcut;
class ZanDownloadFlightWidget;
class ZanDragCardWidget;
class ZanSpaceTipWidget;
class ZanExtensionsBridge;
class ZanFaviconFetcher;
class ZanInvarLoader;
class ZanOmniboxSession;
class ZanShellView;

// True only while a specific browser/overlay owns foreground input and may
// accept focus without displacing a system dialog or another application.
bool CanFocusPopupWindowPlatform(views::Widget* widget);
#if BUILDFLAG(IS_MAC)
class PopupMouseDispatch {
 public:
  virtual ~PopupMouseDispatch() = default;
  virtual bool RetainForOwner(views::Widget* owner, base::OnceClosure finished) = 0;
};
std::unique_ptr<PopupMouseDispatch> ObservePopupMouseDispatch();
#endif
#if BUILDFLAG(IS_WIN)
void SetInvarChildBlurCallback(void* native_view, base::RepeatingClosure blur);
void SetInvarChildTopResizePassthroughDip(void* native_view, int dip);
// Reclaims Win32 keyboard focus for an active browser or Route D WS_CHILD
// member widget when ::GetFocus() is held by another HWND in the same active
// root window (or is null). Returns true if the widget's HWND owns focus.
bool ReclaimBrowserHostFocusPlatform(views::Widget* widget);
#endif
bool InvarNativeViewHasFocusPlatform(void* native_view);
void NotePopupPointerRequestPlatform(void* native_view);
bool PointerStartedInSidebarPlatform(void* native_view, bool keyboard);
bool FinishPopupPointerPlatform(void* native_view, bool restore_previous);
void ResetPopupPointerPlatform(void* native_view);
bool AttachInvarNativeViewPlatform(views::NativeViewHost* host,
                                   void* native_view,
                                   bool forward_browser_shortcuts = false,
                                   uint64_t vsync_surface_key = 0,
                                   bool wrap_shadow_room_passthrough = false);
// Updates the platform-level click-through shadow band on an embedded sidebar
// native view so pointer events in the page-facing `shadow_room_dip` margin
// pass straight through to the web page (macOS AppKit `hitTest:`).
void SetSidebarShadowRoomPassthroughPlatform(views::NativeViewHost* host,
                                             int shadow_room_dip,
                                             bool visual_right_side);
// A window neither seen nor in the pointer's way (first run's opening plays
// over the display before the browser window shows), or as it was.
void SetWindowUnseenPlatform(views::Widget* widget, bool unseen);
// Temporarily hides/reveals an overlay widget's window composition while
// waiting for the first post-show remote GPU frame to replace a stale pre-hide
// compositor frame (macOS alphaValue; Windows cloaks directly in RemoteHostWin
// via DWMWA_CLOAK).
void SetOverlayFrameCloakedPlatform(views::Widget* widget, bool cloaked);
// macOS: a soft shade of the given colour (0xRRGGBB) just under the Dock, over
// every other window, in that rect of the screen (DIP, from its top left): it
// shows through the Dock's own glass. `alpha` 0 or an empty rect: none.
void SetUnderDockShadePlatform(int x,
                               int y,
                               int width,
                               int height,
                               int rgb,
                               double alpha);
// Lets the pointer through `widget`'s window everywhere but over the rect
// (x, y, width, height: DIP, in screen coordinates): the window takes pointer
// events only while the pointer is there. An empty rect ends it and the window
// takes them all again. While the pointer is elsewhere, `native_view` (the
// window's Invar view) is still told where it moves, so what follows the
// pointer keeps following it. Returns true when cleared or when the gate and
// its tracking timer are installed, and false if installation failed.
bool SetWindowPointerGatePlatform(views::Widget* widget,
                                  void* native_view,
                                  int x,
                                  int y,
                                  int width,
                                  int height);

// Frosts what is behind `widget`'s window (the desktop and the other windows)
// within the rect (x, y, width, height: DIP, in the window, from its top left),
// its corners rounded by `radius`: glass for a scene drawn translucent there.
// An empty rect takes it away. `dark`: the dark glass or the light one;
// `alpha` (0..1): how much of it is there yet (a window drawing itself in).
// `layers`: 2 lays a second sheet of the system's glass over the first, for text
// one leaves readable (never more; before macOS 26 always one).
void SetWindowGlassRegionPlatform(views::Widget* widget,
                                  int x,
                                  int y,
                                  int width,
                                  int height,
                                  int radius,
                                  bool dark,
                                  double alpha,
                                  int layers = 1);
void SyncInvarNativeViewBoundsPlatform(views::NativeViewHost* host,
                                       void* native_view,
                                       int flyout_top_radius_dip = 0,
                                       int flyout_bottom_radius_dip = 0,
                                       bool flyout_active = false,
                                       bool composited_corners = false,
                                       bool force_raise = false,
                                       int caption_width_dip = 0,
                                       int caption_height_dip = 0);
void DetachInvarNativeViewPlatform(views::NativeViewHost* host,
                                   void* native_view);
// Peek's rail: Invar's `view` mounted in the rail's own place under `host`
// (Windows: a child of the popup's HWND, never a click or focus target;
// macOS: the only subview of a container of the rail's own, which the host
// holds, never Invar's view itself), whether it is still there (both alive,
// each in the place it was put), and taken out of it. `view` null: only the
// rail's own (its host, its container) is let go of, no view of Invar's
// touched.
bool MountPeekRailViewPlatform(views::NativeViewHost* host, void* view);
bool PeekRailViewMountedPlatform(views::NativeViewHost* host, void* view);
void UnmountPeekRailViewPlatform(views::NativeViewHost* host, void* view);
void FocusInvarNativeViewPlatform(views::NativeViewHost* host,
                                  void* native_view);
#if BUILDFLAG(IS_WIN)
void SyncEmptyNtpBoundsPlatform(views::NativeViewHost* host,
                                void* native_view);
struct WinFlyoutPresentProbeState {
  bool host_drawn_and_non_empty = false;
  bool parent_visible_and_not_iconic = false;
  bool child_currently_visible = false;
  bool hwnd_sync_in_flight = false;
};
void SetInvarPopupShortcutTarget(void* native_view,
                                 base::RepeatingCallback<void*()> target);
void NotifyMemberWindowRaisedPlatform(void* host_hwnd_ptr);
void RaiseFlyoutAboveSiblingsPlatform(views::NativeViewHost* host);
WinFlyoutPresentProbeState QueryWinFlyoutPresentStatePlatform(
    views::NativeViewHost* host,
    void* native_view);
bool PrepareHiddenFlyoutChildHwndPlatform(
    views::NativeViewHost* host,
    void* native_view,
    int32_t surface_id,
    zan_invar_set_bounds_fn set_bounds_fn);
#endif
#if BUILDFLAG(IS_MAC)
bool MountOverlayViewPlatform(views::NativeViewHost* host,
                              void* native_view,
                              base::RepeatingCallback<bool(int)> can_execute,
                              base::RepeatingCallback<void(int)> execute);
void UnmountOverlayViewPlatform(views::NativeViewHost* host,
                                void* native_view);
#endif

// WebUI-free Chromium host controller for a single window's native GPU Pion +
// Invar sidebar surface. Zero WebContents, zero renderer process, zero React.
class ZanInvarSidebar : public TabStripModelObserver,
                        public ProfileManagerObserver,
                        public ProfileAttributesStorage::Observer {
 public:
  ZanInvarSidebar(ZanShellView* shell_view,
                  BrowserWindowInterface* browser,
                  tabs::VerticalTabStripStateController* state_controller,
                  views::NativeViewHost* host_view,
                  std::string window_id);
  ZanInvarSidebar(const ZanInvarSidebar&) = delete;
  ZanInvarSidebar& operator=(const ZanInvarSidebar&) = delete;
  ~ZanInvarSidebar() override;

  bool Init();
  static void ApplyInitialWindowPreferences(BrowserWindowInterface* browser);
  bool OnAddedToWidget();
  void OnRemovedFromWidget();
  void DismissTransientPopovers();
  void OnHostBoundsChanged();
  void CancelActiveTabDrag(bool immediate, bool async_hide = false);
  void NotifyPointerLeftPress() { (void)download_drag_pointer_.OnLeftPress(); }
  void NotifyPointerGestureEnded() {
    download_drag_pointer_.OnReleaseOrCancel();
  }
  void SetInsets(int top_inset, int leading_inset);
  void HideDownloadDock();
  // Whether this window's Library has the downloads and can say so.
  bool ListsDownloads() const;
  void SetFlyoutCornerRadii(int top_radius_dip, int bottom_radius_dip);
  void MarkExplicitSidebarToggle(bool target_collapsed);
  // Handles Ctrl/Cmd+W on an active pinned tab (Zen unload-switch policy).
  // Returns true if the active tab was pinned and handled (consumed).
  bool HandleClosePinnedTabShortcut();
  // Undoes the latest recorded tab operation for the active profile in this
  // window (drag-to-split pairing, a Space's or a folder's deletion, closed
  // tabs). Returns true if an entry was applied, false if the stack had no
  // valid entry.
  bool HandleUndoTabOperationShortcut();
  // Shift+Cmd+Z / Ctrl+Shift+Z / Ctrl+Y: redoes the operation last undone in
  // this window. A Space deletion is asked again first (the window's Delete
  // Space dialog), and so is a folder's while it holds saved links or
  // subfolders; it deletes only once that is confirmed. Returns true when
  // there was something to redo.
  bool HandleRedoTabOperationShortcut();
  // Handles unhandled Cmd/Ctrl shortcuts forwarded from non-text sidebar focus.
  // Returns true when consumed (stopping AppKit menu / Win32 fallback).
  bool HandleUnhandledKey(uint32_t key_code, uint32_t mods);
  // Shows the window's Nth Space (0-based, in the order the snapshot lists
  // them) as picking it in the sidebar does. False where there is none.
  bool HandleSelectSpaceShortcut(int index);
  // Alt+F / F10 (Windows, Linux): counts `appMenuToggleSeq` up and pushes it,
  // for the sidebar to open its Zan Menu from the keys (or close it). Focuses
  // the sidebar's surface so the menu's rows take the keys that follow.
  void ToggleAppMenuFromShortcut();
  // Consumed by PDR-011 UI (PR #1398); do not prune as unused.
  // Top toolbar `...` button (Windows / Linux under PDR-011): opens the Zan
  // Menu anchored at `anchor` in window-client DIPs.
  void ToggleAppMenuAtAnchor(const gfx::Rect& anchor);
  // Whether this window's Spaces have keys: not in a private or guest window,
  // which shows no other Profile.
  bool SpaceShortcutsAvailable() const;
  // The macOS menu bar (zan_mac_menu_controller.mm): the sidebar of `browser`
  // (or of its Route D host), what its window says and does for Zan's rows.
  static ZanInvarSidebar* ForMenuBar(BrowserWindowInterface* browser);
  mac_menu::Context MenuBarContext() const;
  std::vector<std::string> MenuBarSpaceNames() const;
  void RunMenuBarAction(mac_menu::Action action, int index);
  // The address capsule in the command overlay's space (the client area), for
  // the address popover to open from; none when the sidebar shows none.
  std::optional<AddressAnchorRect> AddressAnchorInOverlay() const;
  // The whole sidebar in that space, for the theme editor of Create a Space.
  std::optional<AddressAnchorRect> SidebarAnchorInOverlay() const;
  // Select the destination before appending so the normal insertion observer
  // records the right Space in the session and the sidebar's placement map.
  static std::string LittleZanSpace(Profile* profile);
  static BrowserWindowInterface* PrepareLittleZanTarget(
      Profile* profile, const std::string& space_id,
      base::WeakPtr<BrowserWindowInterface>* window);
  static BrowserWindowInterface* PrepareAtcTarget(
      Profile* profile, const std::string& space_id,
      base::WeakPtr<BrowserWindowInterface>* window);
  void PushHostUiAction(std::string_view action);
  void ShowHandoffDownloadToast(const std::string& message, bool held);
  base::DictValue InitialToolbarSnapshot() const { return BuildSnapshot(); }
  void CloseTopToolbarPopups(views::View* anchor);
  bool RunTopToolbarIntent(ToolbarIntent intent,
                           const std::string& id,
                           views::View* anchor,
                           const gfx::Rect& overlay_rect);
#if BUILDFLAG(IS_WIN)
  void RestoreWinFocusAfterChromeAction();
  void FocusActiveWebContents();
#endif
  void PushSnapshot();
  void PushSnapshotToEmptyNtp();
  void ScheduleCoalescedSnapshot();
  bool HasPendingSnapshot() const {
    return snapshot_coalesce_timer_.IsRunning() ||
           snapshot_gate_.pending_coalesced ||
           snapshot_coalesce_policy_.HasPending() || snapshot_batch_.due;
  }
  static base::DictValue BuildOverlayPayloadDict(
      const base::DictValue& overlay_request,
      bool open,
      int seq);
  base::DictValue BuildOmniboxPayloadDict() const;
  base::DictValue FlushAndBuildOverlaySnapshot(
      const base::DictValue& overlay_request,
      bool open,
      int seq);
  void StopOmniboxSession();
  PopupOrigin CurrentPopupOrigin() const;
  bool PointerStartedInSidebar(bool keyboard) const;
  void FinishPopupPointer(const PopupOrigin& origin, bool restore_previous);
  void PreparePopupEscapeFocus(const PopupOrigin& origin);
  void PopupClosed(const PopupOrigin& origin,
                   uint64_t revision,
                   base::DictValue event,
                   PopupFocusReturn focus);
  BrowserWindowInterface* GetActiveBrowser() const;
  std::string GetActiveProfileId() const;
  // The engine the Space in view searches with, "" for the Profile's default.
  std::string ActiveSpaceSearchEngine() const;
  void ActivateTabById(int tab_id);
  void CollectSpaceTabEntriesForMru(
      TabStripModel* model,
      std::string* out_active_space_id,
      std::vector<std::string>* out_space_storage,
      std::vector<SpaceTabEntry>* out_entries) const;
  const std::string& window_id() const { return window_id_; }
  bool IsAttached() const { return attached_to_host_view_ && surface_id_ > 0; }
  views::View* ActiveSidebarHostView() const;
  PopupSurface LegacyPopupSurface() const {
    return {surface_id_, surface_instance_};
  }
  PopupSurface ActivePopupSurface() const;
  gfx::Rect PopupWorkArea() const;
  gfx::Rect PopupScreenWorkArea() const;
  gfx::Point SidebarOriginInScreen() const;
  // A Split View pane dragged by its header (ZanPaneDrag): whether the sidebar
  // has rows for it at this screen point, and where it is over them. The
  // answer to "drop" comes back as `paneDragDropped`.
  bool TakesPaneAt(const gfx::Point& screen) const;
  void PushPaneDrag(int tab_id, const char* phase, const gfx::Point& screen);
  base::DictValue AttachOverlayToSnapshot(
      base::DictValue base_snapshot,
      const base::DictValue& overlay_request,
      bool open,
      int seq) const;
  void HandleOverlayInvokeJson(uint64_t req_id,
                               int32_t reply_surface_id,
                               const std::string& method,
                               const std::string& params_json);
  void RefreshDefaultBrowserStatusAsync();
#if BUILDFLAG(IS_WIN)
  bool ConsumeOverlayNavigationCommitted() {
    const bool committed = last_overlay_nav_committed_;
    last_overlay_nav_committed_ = false;
    return committed;
  }
#endif

  // Snapshots effective per-tab (Space, Folder) placements owned by `host` for
  // EVERY live tab in `member` (explicit entries plus active-Space fallback)
  // into GlobalTabPlacementHandoff before rescue transfer or promotion.
  static void StashTabPlacementsForRescue(BrowserWindowInterface* host,
                                          const std::string& profile_id,
                                          BrowserWindowInterface* member);

  // TabStripModelObserver:
  void OnTabWillBeRemoved(tabs::TabInterface* tab, int index) override;
  void OnTabStripModelChanged(
      TabStripModel* tab_strip_model,
      const TabStripModelChange& change,
      const TabStripSelectionChange& selection) override;
  void OnTabChangedAt(tabs::TabInterface* tab,
                      TabChangeType change_type) override;
#if CHROME_VERSION_MAJOR >= 160
  void OnTabPinnedStateChanged(tabs::TabHandle tab) override;
  void OnTabAudioChanged(tabs::TabInterface* tab) override;
#else
  void OnTabPinnedStateChanged(tabs::TabInterface* tab, int index) override;
#endif
  void OnSplitTabChanged(const SplitTabChange& change) override;
  void OnTabStripModelDestroyed(TabStripModel* tab_strip_model) override;

  // ProfileManagerObserver:
  void OnProfileManagerDestroying() override;

  // ProfileAttributesStorage::Observer:
  using ProfileManagerObserver::OnProfileAdded;
  void OnProfileAdded(const base::FilePath& profile_path) override;
  void OnProfileWasRemoved(const base::FilePath& profile_path,
                           const std::u16string& profile_name) override;
  void OnProfileNameChanged(const base::FilePath& profile_path,
                            const std::u16string& old_profile_name) override;
  void OnProfileIsOmittedChanged(const base::FilePath& profile_path) override;

 private:
  void* NativePopupOpenerView(bool require_drawn = true) const;
  static const ZanInvarHostVtable& GetHostVtable();
  static void OnInvokeJsonThunk(void* host_ctx,
                                uint64_t req_id,
                                const char* method,
                                uint32_t method_len,
                                const char* params_json,
                                uint32_t params_len);
  static void OnSetDragRectsThunk(void* host_ctx,
                                  const ZanInvarRect* rects,
                                  uint32_t count);
  static int32_t OnUnhandledKeyThunk(void* host_ctx,
                                     uint32_t key_code,
                                     uint32_t mods);
  static void OnComposedThunk(void* host_ctx,
                              int32_t surface_id,
                              int32_t composed);
  // Whether the card floats (its corners rounded), as its region is shaped.
  bool FlyoutActive() const;
  // Inside the surface's frame, before it is drawn: reshapes the window region
  // for the kind of frame (transparent or opaque) about to be shown.
  void OnComposed(bool composed);

  // A tab on its way to another window, and one arriving from another.
  void HandOffPlacement(const std::string& profile_id,
                        int tab_id,
                        const std::string& space_id);
  bool TakeHandedPlacement(const std::string& profile_id, int tab_id);
  void ApplyTransferredPlacementOrDefault(const std::string& profile_id,
                                          int tab_id);
  void RebindActiveTabStripObserver();
  void FlushPendingFaviconSyncs();
  void PushSnapshotInternal(bool from_selection_only);
  void MaybeReconcileOrphanedProfiles();
  void ReconcileActiveSpaceId();
  void ImportSessionPlacements();
  void ImportSessionTab(content::WebContents* tab, const std::string& profile_id);
  void ReconcileImportedTabPlacement(const std::string& profile_id, int tab_id);
  void SaveSessionPlacements();
  void SaveSessionTab(content::WebContents* tab);
  void OnSessionRestored(Profile* profile, int tab_count);
  zan::arc::OpenTabsWriteResult OpenImportedTabs(
      base::WeakPtr<BrowserWindowInterface> target_browser,
      const std::string& target_profile_id,
      const std::string& target_space_id,
      const std::vector<zan::arc::OpenTab>& tabs);
  void RefreshSharedStoreState();
  void OnSharedStoreRead(uint64_t seq,
                         uint64_t read_started_epoch,
                         uint64_t atc_epoch,
                         std::string profile_id,
                         base::DictValue state);
  void RefreshUpdateStatusAsync();
  void StartAutoArchiveTimers();
  void StopAutoArchiveTimers();
  void OnAutoArchivePrefChanged();
  void RunAutoArchivePass();
  void OnDefaultBrowserStatusLoaded(uint64_t seq,
                                    DefaultBrowserProbeResult probe);
  void HandleSetDefaultBrowser(int32_t reply_surface_id,
                               uint64_t req_id,
                               Profile* prof);
  void OnSetDefaultBrowserFinished(uint64_t op_id,
                                   int32_t reply_surface_id,
                                   uint64_t expected_mount_gen,
                                   uint64_t req_id,
                                   DefaultBrowserProbeResult probe);
  void OnSetDefaultBrowserTimedOut(uint64_t op_id,
                                   int32_t reply_surface_id,
                                   uint64_t expected_mount_gen,
                                   uint64_t req_id);
  void FinishSetDefaultBrowser(const DefaultBrowserSetComplete& done,
                               int32_t reply_surface_id,
                               uint64_t expected_mount_gen,
                               uint64_t req_id);
  void OnUpdateStatusPollTick();
  void OnBackgroundUpdateCheckSpawned(bool spawned);
  void OnUpdateStatusLoaded(uint64_t seq, UpdateStatusInfo info);
  // While `checkForUpdates` waits for zan-updater to exit, reads what it has
  // written of its download so far and passes it on to the UI.
  void PollInFlightUpdateStatus(uint64_t seq);
  void OnInFlightUpdateStatusLoaded(uint64_t seq, UpdateStatusInfo info);
  void OnCheckForUpdatesFinished(uint64_t seq,
                                 int32_t reply_surface_id,
                                 uint64_t expected_mount_gen,
                                 uint64_t req_id,
                                 UpdateStatusInfo info);
  void OnUpdaterRelaunchLaunched(int32_t reply_surface_id,
                                 uint64_t expected_mount_gen,
                                 uint64_t req_id,
                                 bool launched);
  void OnCopyCurrentUrlFinished(int32_t reply_surface_id,
                                uint64_t expected_mount_gen,
                                uint64_t req_id,
                                bool copied);
  void CancelPendingArchive(int tab_id);
  void CommitPendingArchive(int tab_id, bool transferred);
  void EnsurePendingModelObserved(TabStripModel* model);
  void PrunePendingModelObserver(TabStripModel* model);
  void ClearPendingArchivesForModel(TabStripModel* tab_strip_model);
  void OnClearTodayTabSettled(uint64_t batch_id, bool closed);
  void RebindActiveSecurityObserver();
  void RebindActiveContentSettingsObserver();
  void RebindActiveZoomObserver();
  void EnsureTabMediaSessionObserved(content::WebContents* wc);
  void RemoveTabMediaSessionObserver(uintptr_t key);
  void OnActiveTabZoomChanged(content::WebContents* wc,
                              double old_zoom_level,
                              double new_zoom_level,
                              bool can_show_bubble);
  void OnSidebarCollapseChanged(bool now_collapsed_or_collapsing);
  // With `undo`, the toast's trailing check is a button that runs it.
  void ShowToastIfActive(const std::string& message,
                         base::OnceClosure undo = base::OnceClosure());
  bool TopToolbarPreferredVisible(BrowserWindowInterface* browser) const;
  bool IsRightSideCapable() const;
  void ApplyTopToolbarPreference();
  void OnTopToolbarPreferenceChanged();
  void BindCollapsedIconRailPreference();
  void ApplyCollapsedIconRailPreference();
  void OnCollapsedIconRailPreferenceChanged();
  void RelayoutForCollapsedRail();
  void SyncCrashReportingFromLocalState();
  void OnCrashReportingPrefChanged();
  void OnCustomShortcutsPrefChanged();
  void BindTopToolbarPreference(Profile* profile);
  void OnActiveProfileChanged(BrowserWindowInterface* host,
                              Profile* active_profile);
  void OnOmniboxResults(const std::string& profile_id,
                        uint64_t seq,
                        const std::string& query,
                        base::ListValue matches);
  void PushOmniboxUpdateToOverlay();
  void SyncExtensionsBridge();
  void OnExtensionsChanged();
  void SyncDownloadObserver();
  void OnDownloadsChanged();
  void OnDownloadDragFileProbed(int32_t reply_surface_id,
                                uint64_t mount_gen,
                                uint64_t req_id,
                                uint64_t gesture_seq,
                                uint32_t download_id,
                                base::FilePath expected_file_path,
                                ZanDownloadDragDiskProbe probe);
  void OnSidebarPointerGesture(bool left_down) {
    if (left_down) {
      NotifyPointerLeftPress();
    } else {
      NotifyPointerGestureEnded();
    }
  }
  void OnDownloadToast(const std::string& message, bool held);
  void OnDownloadStarted();
  // Throws a started download's badge into the Library button at `library`
  // (sidebar DIP); with none on show, to the window's foot where it would be.
  void FlyDownload(std::optional<gfx::Rect> library);
  void SyncBoostManager();
  void OnBoostsChanged();
  void SyncSyncCoordinatorSubscription();
  void OnSyncCoordinatorChanged();
  void RecordTabForSpaceIfValid(const std::string& profile_id,
                                const std::string& space_id,
                                content::WebContents* wc);
  void RecordCurrentSpaceActiveTab(BrowserWindowInterface* browser,
                                   const std::string& profile_id,
                                   const std::string& space_id);
  bool SyncSpaceToActivatedTab(BrowserWindowInterface* browser,
                               TabStripModel* model,
                               content::WebContents* wc);
  void ActivateTabForActiveSpace(BrowserWindowInterface* browser);
  void CloseTabsForDeletedSpace(const std::string& deleted_space_id,
                                const std::string& fallback_space_id,
                                const std::string& owner_profile_id,
                                const std::string& prev_active_space_id);
  // The deleted Space's undo record as it is about to go: the tabs it has open
  // in this window, in strip order (its snapshot comes with the store's reply).
  zan::DeleteSpaceUndoRecord CollectDeleteSpaceUndoRecord(
      const std::string& space_id) const;
  // The Space is gone: recorded for undo under `pid`, and said in a toast.
  void OnSpaceDeletedByUser(const std::string& pid,
                            zan::DeleteSpaceUndoRecord record,
                            const base::DictValue& applied);
  // Puts the Space back (ZanSharedStore::RestoreSpace), then its tabs.
  bool UndoDeleteSpace(const std::string& pid,
                       zan::DeleteSpaceUndoRecord record);
  bool OpenTabsOfSpace(const std::string& pid,
                       const zan::DeleteSpaceUndoRecord& record,
                       bool* all_open = nullptr);
  void OnSpaceLeftProfile(const base::DictValue& data,
                          bool asked_here,
                          uint64_t event_ver = 0);
  void OnSpaceProfileSet(const std::string& space_id,
                         Profile* target,
                         const base::DictValue& applied);
  void OnSpaceIntoFolder(const base::DictValue& data);
  bool UndoSpaceIntoFolder(const std::string& pid,
                           zan::SpaceIntoFolderUndoRecord record);
  void OnSpaceOutOfFolder(const base::DictValue& data, bool asked_here);
  void KeepTabOfActiveSpaceInFront(BrowserWindowInterface* browser);
  void TakeProfileWrite(const std::string& pid, const base::DictValue& wrote);
  void OnDeletedSpaceRestored(const std::string& pid,
                              zan::DeleteSpaceUndoRecord record,
                              const base::DictValue& applied);
  // Whether `pid`'s folder is known here; `holds` (when asked for): whether it
  // holds saved links or subfolders, what its menu asks about before removing
  // it.
  bool FindFolder(const std::string& pid,
                  const std::string& folder_id,
                  bool* holds) const;
  // The folders (and tab records) a folder write left, known here at once: the
  // store's change event only asks for a re-read, which lands later.
  void TakeFolderWrite(const std::string& pid, const base::DictValue& applied);
  // Deletes the folder (ZanSharedStore::DeleteFolder: its subfolders with it)
  // and records that for undo; `done` is told how it went. `only_if_empty` is
  // a caller that saw nothing saved in it and deletes unasked (its menu's
  // Unpack, the redo of one, an older UI library's `deleteFolder` of a folder
  // read here as holding nothing saved): once it holds something saved
  // nothing is deleted, and it is asked about instead
  // (AskToDeleteFolderAgain).
  void DeleteFolderForUser(const std::string& pid,
                           const std::string& folder_id,
                           bool only_if_empty,
                           ZanSharedStore::WriteCallback done);
  // The host's own ask about a folder, before its deletion is redone or where
  // one that was to go unasked holds something saved by now: the window's
  // dialog on that folder, as its menu asks (`deleteFolder` from it is what
  // deletes). False with no window to ask in, or with a UI library that
  // cannot ask about a folder the host names: nothing is shown.
  bool AskToDeleteFolderAgain(const std::string& folder_id);
  // The folder is gone: the tabs it held here are left in no folder, it is
  // recorded for undo under `pid`, and said in a toast.
  void OnFolderDeletedByUser(const std::string& pid,
                             const base::DictValue& applied);
  // Puts the folder back (ZanSharedStore::RestoreFolder), then its tabs in it.
  bool UndoDeleteFolder(const std::string& pid,
                        zan::DeleteFolderUndoRecord record);
  void OnDeletedFolderRestored(const std::string& pid,
                               zan::DeleteFolderUndoRecord record,
                               const base::DictValue& applied);
  // Restores tab(s) closed in one user operation and pushes a matching redo.
  bool UndoCloseTab(const std::string& pid, zan::CloseTabUndoRecord record);
  // The Undo button of a deletion's toast: undoes that deletion, not whatever
  // was done last.
  void UndoDeletionBySerial(const std::string& pid, uint64_t serial);
  // The Undo button of Clear Today's: its tabs open again, out of the archive.
  void UndoClearToday(const std::string& pid,
                      zan::CloseTabUndoRecord record,
                      const std::vector<std::string>& archive_ids);
  // Closes tab(s) previously restored by UndoCloseTab and re-pushes to undo.
  bool RedoCloseTab(const std::string& pid, zan::CloseTabRedoRecord record);
  void BeginCloseTabUndoBatch(const std::string& pid, bool is_redo);
  void RecordRemovedTabsForUndo(
      const std::vector<TabStripModelChange::RemovedTab>& removed_tabs,
      const std::string& active_pid,
      bool closing_all);
  void EndCloseTabUndoBatch();
  bool IsActiveHostWindow() const;
  bool IsSiteWindowActive() const;

  void HandleInvokeJson(uint64_t req_id,
                        int32_t reply_surface_id,
                        const std::string& method,
                        const std::string& params_json);
  bool HandleFolderInvoke(const std::string& method,
                          const base::DictValue& params,
                          BrowserWindowInterface* active_browser,
                          TabStripModel* model,
                          Profile* prof,
                          const std::string& pid,
                          ZanSharedStore* store,
                          int32_t reply_surface_id,
                          uint64_t req_id,
                          ZanSharedStore::WriteCallback* send_write_reply);
  bool HandleSpaceInvoke(const std::string& method,
                         const base::DictValue& params,
                         BrowserWindowInterface* active_browser,
                         int32_t reply_surface_id,
                         uint64_t req_id);
  static base::DictValue MakeStoreUpsertPatch(const std::string& field,
                                              base::DictValue item);
  static base::DictValue MakeStoreFieldPatch(const std::string& field,
                                             const std::string& id,
                                             const std::string& prop_name,
                                             base::Value prop_value);
  static base::DictValue MakeStoreOrderPatch(
      const std::string& field,
      base::ListValue order,
      const std::string& expected_profile_id);
  static bool IsBlankOrInternalTabUrl(const std::string& url);
  static ProfileAttributesEntry* FindProfileAttributesById(
      ProfileManager* pm,
      const std::string& id);
  static std::string ValidateSpaceOwnerProfile(const std::string& profile_id);
  static std::string ParseSpaceThemeFields(const base::DictValue* raw,
                                           base::DictValue* fields);
  static uint64_t NextPinGeneration();
  static content::WebContents* AddAsleepTabForSidebar(
      BrowserWindowInterface* browser,
      const std::string& url,
      const std::string& title,
      bool pinned,
      const SessionPlacement& placement);
  static bool IsTabAsleepForSidebar(content::WebContents* wc);
  static std::string ExplicitCommittedPageTitleForSidebar(
      content::WebContents* wc);
  void HandleSetDragRects(const ZanInvarRect* rects, uint32_t count);
  const base::DictValue* FindFavorite(const std::string& id) const;
  void TakeFavorites(const std::string& profile_id, base::DictValue& applied);
  std::optional<int> OpenFavoriteInBackground(BrowserWindowInterface* browser,
                                              const std::string& id);
  void HandleReorderFavorites(const base::DictValue& params,
                              int32_t reply_surface_id,
                              uint64_t req_id);
  void HandleReleaseFavorite(const base::DictValue& params,
                             int32_t reply_surface_id,
                             uint64_t req_id);
  std::string PlaceReleasedFavorite(int32_t reply_surface_id,
                                    uint64_t expected_mount_gen,
                                    uint64_t req_id,
                                    const std::string& profile_id,
                                    const base::DictValue& favorite,
                                    const base::DictValue& params,
                                    base::DictValue& applied,
                                    const std::string& pre_created_pin_id,
                                    const std::string& persist_space,
                                    const std::string& resolved_folder);
  void BindPreCreatedFavoritePin(const std::string& profile_id,
                                 int tab_id,
                                 const std::string& url,
                                 const std::string& pre_created_pin_id,
                                 const std::string& persist_space,
                                 const std::string& resolved_folder,
                                 const base::DictValue& applied);
  std::string WhyFavoriteStays(const std::string& profile_id,
                               const std::string& id,
                               const base::DictValue& params) const;
  std::string ResolveTabPlace(const std::optional<std::string>& folder_id,
                              std::optional<std::string>& space_id) const;
  void Reply(int32_t target_surface_id,
             uint64_t req_id,
             bool ok,
             const base::Value& value);
  void ReplyForMount(int32_t target_surface_id,
                     uint64_t expected_mount_gen,
                     uint64_t req_id,
                     bool ok,
                     const base::Value& value);
  void SyncTopToolbar(const base::DictValue& snapshot);
  base::DictValue BuildSnapshot() const;
  base::DictValue BuildSnapshot(
      std::vector<std::pair<uintptr_t, uint8_t>>* out_audio_bits) const {
    auto prev = std::exchange(audio_baseline_capture_, std::nullopt);
    if (out_audio_bits) {
      audio_baseline_capture_.emplace();
    }
    base::DictValue snap = BuildSnapshot();
    auto captured = std::exchange(audio_baseline_capture_, std::move(prev));
    if (out_audio_bits) {
      *out_audio_bits = captured ? std::move(*captured)
                                 : std::vector<std::pair<uintptr_t, uint8_t>>{};
    }
    return snap;
  }
  std::optional<int> FindTabIndexById(TabStripModel* model, int tab_id) const;
  // The sidebar's batch actions (`batchTabs`): the whole target checked once
  // against the window as the sidebar draws it, then the single actions'
  // own steps, one snapshot pushed at the end.
  void HandleTabBatch(TabStripModel* model,
                      const base::DictValue& params,
                      int32_t reply_surface_id,
                      uint64_t req_id);
  friend class ZanSnapshotBatchGuard;
  zan::SplitDragTabState ReadSplitDragTabState(TabStripModel* model,
                                               const std::string& pid,
                                               int tab_id) const;
  void HandlePairSplitTabs(TabStripModel* model,
                           const base::DictValue& params,
                           int32_t reply_surface_id,
                           uint64_t req_id);
  void HandleUnsplitTab(TabStripModel* model,
                        const base::DictValue& params,
                        int32_t reply_surface_id,
                        uint64_t req_id);
  void HandleDetachTabToNewWindow(TabStripModel* model,
                                  const base::DictValue& params,
                                  int32_t reply_surface_id,
                                  uint64_t req_id);
  void HandleMoveTabToWindow(TabStripModel* model,
                             const base::DictValue& params,
                             int32_t reply_surface_id,
                             uint64_t req_id);
  void HandleTabDragUpdate(TabStripModel* model,
                           const base::DictValue& params,
                           int32_t reply_surface_id,
                           uint64_t req_id);
  void ExecuteTabDragUpdate(TabStripModel* model,
                            std::string_view phase,
                            int tab_id,
                            int32_t reply_surface_id,
                            uint64_t req_id);
  void ProcessTabDragMove(TabStripModel* model,
                          int tab_id,
                          int32_t reply_surface_id,
                          uint64_t req_id);
  void OnDragMoveFrameFlush();
  void FlushSupersededDragMoveReply(
      std::optional<zan::PendingDragMoveRequest> req);
  int64_t GetDragFrameIntervalUs() const;
  void PostSplitDropTargetUpdate(std::optional<zan::SplitDropTargetSide> side,
                                 bool suppress_animation);
  // A tab let go outside the window (`dropX`/`dropY`): its new window there.
  void PlaceTornOffWindow(const base::DictValue& params,
                          BrowserWindowCreateParams* create_params) const;
  // The dragged tab's card over the page, centred on `cursor`; none: hidden.
  void PostDragCard(std::optional<gfx::Point> cursor, base::DictValue card);
  void ApplyPostedDragCard(uint64_t post_seq);
  void CaptureDragThumbnail(content::WebContents* contents);
  bool IsCurrentDragSource(uint64_t seq, int tab_id) const;
  void OnDragThumbnailEncoded(uint64_t seq,
                              int tab_id,
                              DragThumbnail thumbnail);
  void ApplyPostedSplitDropTargetUpdate(
      uint64_t post_seq,
      std::optional<zan::SplitDropTargetSide> side,
      bool suppress_animation);
  void CollectOtherWindowsForDrag(const gfx::Point& cursor,
                                  WebViewDragZoneInput& input);
  zan::TabBatchView BuildTabBatchView(TabStripModel* model) const;
  // The Space the sidebar shows (zan_effective_space_id); `profile_spaces`,
  // when given, takes the Spaces of the active Profile.
  std::string EffectiveSpaceId(std::set<std::string>* profile_spaces) const;
  // The single actions' steps, shared by the one-tab RPCs and a batch.
  void CloseTabForUser(TabStripModel* model, int index);
  void SyncPinnedUrlForTab(TabStripModel* model,
                           int index,
                           bool from_pinned_state_change = false);
  void SyncPinnedUrlsForActiveModel();
  // The Profile's pins (ZanSharedStore `pinnedTabs`): each pinned tab that is
  // no Essential holds one, shared by every window of the Profile. A pin this
  // window has no tab for is told as an unloaded row, and gets its tab when
  // the row is first acted on.
  const base::DictValue* FindPin(const std::string& pin_id) const;
  zan::PersistSpaceResult ResolvePersistSpaceState(
      const std::string& profile_id,
      std::string_view candidate) const;
  std::string PersistSpaceIdForProfile(const std::string& profile_id,
                                       std::string_view candidate) const;
  base::DictValue* FindCachedPinMutable(const std::string& profile_id,
                                        const std::string& pin_id);
  std::set<std::string> HeldPins(TabStripModel* model) const;
  void SchedulePinSync();
  void SyncPins();
  void WritePin(const std::string& pin_id,
                base::DictValue fields,
                ZanSharedStore::WriteCallback done,
                const std::string& expected_title_url = std::string(),
                int tab_id = 0,
                uint64_t expected_bind_gen = 0,
                uint64_t expected_loc_edit_gen = 0);
  void ForgetPin(const std::string& profile_id,
                 const std::string& pin_id,
                 bool confirmed_binding = false,
                 uint64_t bind_gen = 0,
                 bool save_undo_snapshot = false,
                 int tab_id = 0);
  void OnProfileDeletedPinCleanup(const std::string& profile_id,
                                  bool clear_global);
  void RevivePin(const std::string& profile_id,
                 const std::string& pin_id,
                 int tab_id = 0);
  void ReleaseTabPinHolder(const std::string& profile_id,
                           const std::string& pin_id,
                           int tab_id,
                           uint64_t bind_gen);
  static void ExecutePinReconcileActions(
      const std::vector<zan::PinReconcileAction>& actions);
  static void FeedPinReconcilerReadback(
      const std::string& profile_id,
      uint64_t read_started_epoch,
      const std::string& profile_status,
      const base::DictValue* prof_dict,
      const std::string& global_status = std::string(),
      const base::ListValue* global_spaces = nullptr,
      const base::DictValue* global_dict = nullptr);
  static bool IsProfileWritableForPinReconcile(const std::string& profile_id);
  int OpenHeldBackPin(BrowserWindowInterface* browser, int row_id);
  void OpenHeldBackPins(BrowserWindowInterface* browser,
                        const std::string& method,
                        base::DictValue& params);
  enum class OpenPinnedResult { kOpened, kFailed, kDetached };
  OpenPinnedResult OpenPinnedTabInPlace(BrowserWindowInterface* active_browser,
                                        TabStripModel* model,
                                        const std::string& target_spec,
                                        const base::DictValue& params);
  // A tab pinned before its page arrived takes the page it arrives at, and its
  // pin the title it loads with.
  void KeepPinCurrent(tabs::TabInterface* tab);
  void TellPinnedRow(const std::string& profile_id,
                     int tab_id,
                     content::WebContents* wc,
                     bool active,
                     base::DictValue& entry) const;
  void AppendHeldBackPins(TabStripModel* model, base::ListValue& tabs) const;
  void HandlePinEdit(TabStripModel* model,
                     const std::string& method,
                     const base::DictValue& params,
                     int32_t reply_surface_id,
                     uint64_t req_id);
  std::optional<std::string> FindFavoriteUrlById(const std::string& id) const;
  std::optional<int> FindBoundTabIndexForEssential(
      TabStripModel* model,
      const std::string& profile_id,
      const std::string& essential_id) const;
  bool IsTabBoundToEssential(const std::string& profile_id, int tab_id) const;
  void BindTabToEssential(TabStripModel* model,
                          int index,
                          const std::string& profile_id,
                          const std::string& essential_id,
                          const std::string& essential_url);
  void UnbindEssentialTabs(const std::string& profile_id,
                           const std::string& essential_id);
  void PruneOrphanEssentialBindings(const std::string& profile_id);
  bool ToggleSplitAtIndex(TabStripModel* model, int target_idx);
  std::vector<PinnedUnloadCandidate> BuildUnloadCandidates(
      TabStripModel* model,
      int target_index) const;
  bool UnloadTabAtIndex(BrowserWindowInterface* active_browser,
                        TabStripModel* model,
                        int index);
  // UnloadTabAtIndex, a pin away from its page to wake at that page.
  bool UnloadTabToPin(BrowserWindowInterface* active_browser,
                      TabStripModel* model,
                      int index);
  bool HandleCloseTabWithPolicy(BrowserWindowInterface* active_browser,
                                TabStripModel* model,
                                int index,
                                PinnedCloseTrigger trigger);
  void PlaceTabInFolder(const std::string& pid,
                        int tab_id,
                        content::WebContents* wc,
                        const std::string& space_id,
                        const std::string& folder_id);
  // Whether the Profile store takes writes (not off the record, a safe id,
  // migration done); `err` says why not.
  bool ProfileStoreWritable(Profile* prof,
                            const std::string& pid,
                            std::string* err) const;
  std::string GetFaviconScopeKey() const;
  void EnsureFaviconFetcher();
  void OnAsyncFaviconPushed();
  void SyncAllOpenTabFavicons();
  void PrefetchStoredFavicons(const base::ListValue* previous_folders = nullptr);
  void PrefetchFaviconsForMatchList(const base::ListValue& matches);
  void DetachSurface();
  ZanInvarLoader* SurfaceLoader() const;

  raw_ptr<ZanShellView> shell_view_;
  SidebarTransientDismissState transient_dismiss_;
  int app_menu_toggle_seq_ = 0;
  std::optional<gfx::Rect> app_menu_anchor_;
  // A sidebar panel the menu bar asked for (`hostUiAction`, counted up in
  // `hostUiActionSeq`; zan_mac_menu_policy.h HostUiActionFor).
  int host_ui_action_seq_ = 0;
  std::string host_ui_action_;
  raw_ptr<BrowserWindowInterface> browser_;
  raw_ptr<tabs::VerticalTabStripStateController> state_controller_;
  raw_ptr<views::NativeViewHost> host_view_;
  raw_ptr<TabStripModel> observed_model_ = nullptr;
  const std::string window_id_;

  uint64_t surface_instance_ = 1;
  uint64_t mount_gen_ = 0;
  uint64_t profile_revision_ = 0;
  raw_ptr<ZanInvarLoader> owner_ = nullptr;
  int32_t surface_id_ = -1;
  // Until the first before-frame report, a composited attach allows backdrop
  // in the snapshot but still needs the hard window region.
  bool composited_corners_ = false;
  std::optional<bool> composed_;
  bool in_composed_ = false;
  bool attached_to_host_view_ = false;
  bool initial_snapshot_pushed_ = false;
  int top_inset_ = 0;
  int leading_inset_ = 0;
  // The address capsule as the sidebar surface last laid it out (w == 0: none).
  AddressAnchorRect address_anchor_;
  int flyout_top_corner_radius_dip_ = 0;
  int flyout_bottom_corner_radius_dip_ = 0;

  class PendingArchiveObserver;
  class PendingModelObserver;
  class ActiveSecurityObserver;
  class ActiveContentSettingsObserver;
  class ActiveZoomObserver;
  class TabMediaSessionObserver;

  struct TabPlacement {
    std::string space_id;
    std::string folder_id;
    std::string pinned_url = {};
    std::string essential_id = {};
    std::string reset_from_url = {};
    // The Profile's record this pin is (`pinnedTabs`), and the Space and folder
    // the tab and that record last agreed on.
    std::string pin_id = {};
    bool pin_synced = false;
    bool pin_removed = false;
    std::string pin_space = {};
    std::string pin_folder = {};
    uint64_t bind_gen = 0;
    uint64_t user_pin_intent_gen = 0;
    uint64_t loc_edit_gen = 0;
    uint64_t failed_create_store_ver = 0;
    uint64_t failed_create_loc_edit_gen = 0;
    std::string failed_create_pin_id = {};
    void AgreeWithPin() {
      pin_synced = true;
      pin_space = space_id;
      pin_folder = folder_id;
    }
    void ResetPinBindingKeepIntent(uint64_t next_gen,
                                   std::string new_id = {}) {
      pin_id = std::move(new_id);
      pin_synced = false;
      pin_space.clear();
      pin_folder.clear();
      failed_create_pin_id.clear();
      failed_create_store_ver = 0;
      failed_create_loc_edit_gen = 0;
      bind_gen = next_gen;
    }
    uint64_t ClearPinBinding(uint64_t next_gen, bool clear_folder = true) {
      pin_id.clear();
      pinned_url.clear();
      pin_space.clear();
      pin_folder.clear();
      if (clear_folder) folder_id.clear();
      pin_removed = false;
      pin_synced = false;
      user_pin_intent_gen = 0;
      failed_create_store_ver = 0;
      failed_create_loc_edit_gen = 0;
      failed_create_pin_id.clear();
      loc_edit_gen = next_gen;
      bind_gen = next_gen;
      return bind_gen;
    }
  };
  TabPlacement* FindTabPlacement(const std::string& profile_id, int tab_id);
  struct PinSyncBatchState {
    std::set<std::string> held;
    std::set<std::string> seen;
    base::ListValue made;
    std::vector<MadePinEntry> made_entries;
    std::vector<std::pair<int, uint64_t>> to_unpin_stale;
  };
  static uint64_t AllocPinGen();
  static std::vector<base::WeakPtr<ZanInvarSidebar>> CollectLiveSidebars();
  static std::string ProfileIdForProfile(Profile* profile);
  static void SaveTabPlacementFor(BrowserWindowInterface* browser,
                                  content::WebContents* wc,
                                  const TabPlacement& pl);
  void MarkExplicitUserPinIntent(const std::string& profile_id, int tab_id);
  void OnPinBindingChanged(const std::string& profile_id, int tab_id);
  bool UnpinTabAndSave(const std::string& profile_id, int tab_id);
  void HandleTabPinnedStateChanged(TabStripModel* model,
                                   content::WebContents* wc,
                                   int index,
                                   int tab_id,
                                   const std::string& pid,
                                   bool from_pinned_state_change);
  void HandleUndoCloseTabPinRestore(
      const std::string& pid,
      int tab_id,
      const zan::ClosedTabRecord& rec,
      const std::set<std::string>& profile_spaces);
  void HandleInsertedPinnedTabRestore(const std::string& pid,
                                      int tab_id,
                                      const std::string& orig_space_id,
                                      const std::string& orig_folder_id);
  void HandleNativeRestoreTabPinRestore(const std::string& pid,
                                        int tab_id,
                                        const std::string& orig_space_id,
                                        const std::string& orig_folder_id);
  void HandleImportedTabPinRestore(
      const std::string& pid,
      int tab_id,
      const std::string& orig_space_id = std::string(),
      const std::string& orig_folder_id = std::string());
  void UpdateCachedTombstonesFromStoreRead(const std::string& profile_id,
                                           const std::string& global_status,
                                           const base::DictValue* global,
                                           const std::string& profile_status,
                                           const base::DictValue* prof);
  bool HasLivePinForSpaceUrl(const std::string& space_id,
                             const std::string& url) const;
  void PinFiledTabsForSpaceIntoFolder(const std::string& profile_id,
                                      const std::string& folder_id,
                                      bool shows_profile,
                                      BrowserWindowInterface* browser,
                                      const std::vector<int>& filed);
  void FlushPendingFiledPinsOnProfileSwitch();
  void HandleTabReplacedInPinRestoreSM(const std::string& pid,
                                       int old_tab_id,
                                       int new_tab_id);
  void HandleTabClosedInPinRestoreSM(const std::string& pid,
                                     int tab_id,
                                     uint64_t bind_gen);
  void HandleTabDetachedForHandOff(const std::string& pid,
                                   int tab_id,
                                   uint64_t bind_gen);
  void HandleTabInsertedAfterHandOff(const std::string& pid, int tab_id);
  void DrainPinRestoreSMForProfile(
      const std::string& profile_id,
      uint64_t read_started_epoch,
      const std::string& global_status,
      const std::string& profile_status,
      const base::DictValue* prof_dict,
      const base::ListValue* global_spaces = nullptr,
      const base::DictValue* global_dict = nullptr);
  void ApplyPinRestoreDecision(const std::string& profile_id,
                               const zan::RestoreDecision& decision,
                               const zan::DecisionToken* token);
  void ScheduleDeferredUnpinTask(const std::string& profile_id,
                                 int tab_id,
                                 uint64_t bind_gen,
                                 uint64_t loc_edit_gen);
  void OnDeferredUnpinTimerFired(const std::string& profile_id,
                                 int tab_id,
                                 uint64_t bind_gen,
                                 uint64_t loc_edit_gen);
  bool in_explicit_undo_restore_ = false;
  int suppress_user_pin_sm_depth_ = 0;
  std::set<std::string> cached_pin_tombstone_ids_;
  std::set<zan::RestoreSpaceKey> cached_deleted_space_ids_;
  struct PendingFiledPin {
    std::string folder_id;
    uint64_t loc_edit_gen = 0;
  };
  std::map<std::pair<std::string, int>, PendingFiledPin> pending_filed_pins_;
  static uint64_t GetUnboundCreateBarrierEpoch(const std::string& pid);
  static uint64_t AdvanceUnboundCreateBarrierEpoch(const std::string& pid);
  static void ClearGlobalPinStateForProfile(const std::string& profile_id);
  bool RequestCoalescedProfileRead(const std::string& profile_id,
                                   uint64_t min_epoch);
  void ResetProfileReadBarrierState();
  bool SettleProfileReadBarrier(const std::string& profile_id,
                                uint64_t read_started_epoch,
                                uint64_t queued_reread_epoch,
                                bool folders_loaded,
                                bool* out_schedule_sync);
  void SyncPinLocationInReconciler(const std::string& profile_id,
                                   const std::string& pin_id,
                                   int tab_id,
                                   TabPlacement* pl,
                                   const std::string& persist_space);
  bool TryReplaceRetiredPinInSync(const std::string& pid, TabPlacement* pl,
                                  const PinSyncBatchState& batch);
  bool PreparePinCreateInSync(BrowserWindowInterface* browser,
                              content::WebContents* wc, const std::string& pid,
                              int tab_id, TabPlacement* pl,
                              const PersistSpaceResult& sp_res,
                              std::string_view saved_title,
                              PinSyncBatchState* batch);
  void FinishAutoTitleWrite(const std::string& profile_id,
                            const std::string& pin_id,
                            const std::string& expected_url,
                            const std::string& title, uint64_t gen, bool ok,
                            uint64_t ver, const base::DictValue& applied);
  static void SettlePinCreateBatch(base::WeakPtr<ZanInvarSidebar> self,
                                   const std::string& profile_id,
                                   uintptr_t origin_id,
                                   const std::vector<MadePinEntry>& entries,
                                   bool ok, uint64_t ver,
                                   const std::string& err,
                                   const base::DictValue& applied);
  void ReconcilePinFoldersAfterRead(
      const std::string& profile_id,
      const std::map<std::string, std::string>& folder_spaces);
  friend struct PinTxnHelpers;
  friend uint64_t AllocProfileReadEpoch(const std::string& profile_id,
                                        uint64_t min_epoch);
  friend bool DispatchBackgroundProfileRead(const std::string& profile_id,
                                            uint64_t min_epoch);

  struct PendingArchive {
    PendingArchive();
    PendingArchive(PendingArchive&&);
    PendingArchive& operator=(PendingArchive&&);
    ~PendingArchive();

    int tab_id = -1;
    std::string profile_id;
    base::FilePath profile_path;
    std::string url;
    std::string title;
    std::string space_id;
    int32_t reply_surface_id = -1;
    uint64_t mount_gen = 0;
    uint64_t req_id = 0;
    uint64_t clear_today_batch_id = 0;
    // The record it is to become, when named beforehand (Clear Today's).
    std::string archive_id;
    raw_ptr<TabStripModel> source_model = nullptr;
    std::unique_ptr<PendingArchiveObserver> observer;
  };

  struct ClearTodayBatch {
    int remaining = 0;
    int closed = 0;
    raw_ptr<TabStripModel> source_model = nullptr;
    std::string profile_id;
    // What the toast's Undo opens again, and the archive records it takes out.
    std::vector<zan::ClosedTabRecord> tabs = {};
    std::vector<std::string> archive_ids = {};
  };

  struct ActiveWebViewDragState {
    bool active = false;
    int tab_id = -1;
    // The Favorite carried when `tab_id` is kUnopenedFavoriteTabId.
    std::string favorite_id;
    zan::WebViewDragZone last_zone = zan::WebViewDragZone::kSidebar;
    std::string target_window_id;
    std::string target_window_title;
    uint64_t seq = 0;
    uint64_t drag_session_seq = 0;
    base::WeakPtr<content::WebContents> source;
    std::optional<gfx::Point> cursor;
    bool prewarm_card = false;
    DragCardRowGeometry row_geom;
    bool row_active = false;
    bool row_half = false;
    bool row_discarded = false;
    std::string row_bg;
    base::DictValue card;
    DragThumbnail thumbnail;
    // Opaque registry key for whichever Browser's MultiContentsView currently
    // shows drop_target_view_ (never dereferenced; safe across Profile switch).
    RAW_PTR_EXCLUSION const BrowserWindowInterface* drop_target_browser =
        nullptr;
    // Redundancy suppression state (reset on CancelActiveTabDrag).
    bool has_posted_drop_side = false;
    std::optional<zan::SplitDropTargetSide> last_posted_drop_side;
    bool has_cached_card_meta = false;
    zan::WebViewDragZone cached_card_zone = zan::WebViewDragZone::kSidebar;
    std::string cached_card_target_win_id;
    std::string cached_card_target_win_title;
    std::string cached_card_title;
    std::string cached_card_url;
    bool cached_card_dark = false;
    // Native window query candidate-set cache (reset on CancelActiveTabDrag).
    zan::DragWindowQueryCacheState window_query_cache;
    bool cached_occluded_by_other = false;
    std::optional<zan::WebViewDragOtherWindow> cached_other_window;
  };

  ActiveWebViewDragState active_drag_state_;
  uint64_t split_drop_target_post_seq_ = 0;
  std::unique_ptr<ZanDragCardWidget> drag_card_;
  uint64_t drag_card_post_seq_ = 0;
  std::unique_ptr<ZanSpaceTipWidget> space_tip_;
  uint64_t space_tip_post_seq_ = 0;
  std::unique_ptr<ZanDownloadFlightWidget> download_flight_;
  // The Library button the badge lands in while the sidebar is away.
  std::unique_ptr<ZanDownloadFlightWidget> download_dock_;
  zan::TabDragMoveCoalescer drag_move_coalescer_;
  base::OneShotTimer drag_move_flush_timer_;
  base::DictValue last_drag_move_reply_;

  base::CallbackListSubscription session_restored_subscription_;
  std::string active_space_id_;
  // Whether this window is giving a Space to another Profile
  // (`setSpaceProfile`): one at a time.
  bool space_moving_ = false;
  // By the folder a Space was turned into: the Space it is in, whether this
  // window showed the Space that went, and the tabs that were in no folder and
  // not pinned here. For its undo.
  struct SpaceInFolder {
    std::string to_space_id;
    bool shown = false;
    std::vector<int> filed;
  };
  std::map<std::string, SpaceInFolder> spaces_in_folders_;
  std::string cached_favorites_profile_id_;
  bool folders_loaded_for_profile_ = false;
  base::ListValue cached_spaces_;
  base::ListValue cached_atc_rules_;
  base::ListValue cached_favorites_;
  bool cached_arc_card_dismissed_ = false;
  base::ListValue cached_folders_;
  base::ListValue cached_archived_tabs_;
  base::ListValue cached_pins_;
  // Pins told as rows without a tab here: their row keeps its key once opened.
  mutable std::set<int> held_back_rows_;
  // The tab each such row became, for what is still asked of the row.
  std::map<int, int> opened_pin_rows_;
  bool pin_sync_scheduled_ = false;
  base::flat_map<std::pair<std::string, std::string>, zan::PinTitleTracker>
      pin_title_state_;
  std::set<std::pair<std::string, std::string>> pins_pending_verify_;
  uint64_t cached_store_ver_ = 0;
  uint64_t cached_profile_snapshot_ver_ = 0;
  uint64_t pending_profile_read_epoch_ = 0;
  std::string pending_read_profile_id_;
  uint64_t cached_profile_read_epoch_ = 0;
  uint64_t required_reread_epoch_ = 0;
  bool spaces_loaded_ = false;
  base::DictValue cached_tab_meta_by_url_;
  // Live session tab placements keyed by (profile_id -> (tab_id -> placement))
  // so switching Profiles in the same window never drops live tab assignments
  // for still-open tabs in another Profile's member Browser.
  base::flat_map<std::string, base::flat_map<int, TabPlacement>>
      tab_placements_by_profile_;
  zan::SpaceActiveTabTracker space_active_tabs_;
  bool suppress_space_follow_on_activate_ = false;
  struct ActiveCloseTabUndoBatch {
    std::string profile_id;
    std::string prev_active_space_id;
    bool is_redo = false;
    std::vector<zan::ClosedTabRecord> tabs;
  };
  zan::TabUndoStack tab_undo_stack_;
  base::flat_map<int, zan::ClosedTabRecord> pending_close_undo_by_tid_;
  int suppress_close_tab_undo_depth_ = 0;
  std::optional<ActiveCloseTabUndoBatch> active_close_tab_undo_batch_;
  std::unique_ptr<ActiveSecurityObserver> active_security_observer_;
  std::unique_ptr<ActiveContentSettingsObserver>
      active_content_settings_observer_;
  std::unique_ptr<ActiveZoomObserver> active_zoom_observer_;
  base::flat_map<uintptr_t, std::unique_ptr<TabMediaSessionObserver>>
      tab_media_observers_;
  base::flat_map<uintptr_t, uint8_t> tab_audio_bits_;
  uintptr_t pending_favicon_sync_model_key_ = 0;
  base::flat_set<uintptr_t> pending_favicon_sync_wcs_;
  mutable std::optional<std::vector<std::pair<uintptr_t, uint8_t>>>
      audio_baseline_capture_;
  std::set<std::string> restoring_archive_ids_;
  std::unique_ptr<ZanFaviconFetcher> favicon_fetcher_;
  std::unique_ptr<ZanOmniboxSession> omnibox_session_;
  std::unique_ptr<ZanExtensionsBridge> extensions_bridge_;
  DownloadDragPointerTracker download_drag_pointer_;
  std::unique_ptr<ZanDownloadObserver> download_observer_;
  bool download_flight_armed_ = false;
  std::unique_ptr<ZanDownloadThumbnailer> download_thumbnailer_;
  std::unique_ptr<ZanBoostManager> boost_manager_;
  std::unique_ptr<ZanArcImport> arc_import_;
  bool suppress_background_tab_toast_ = false;
  std::string cached_omnibox_profile_id_;
  uint64_t omnibox_session_generation_ = 1;
  uint64_t cached_omnibox_seq_ = 0;
  std::string cached_omnibox_query_;
  base::ListValue cached_omnibox_matches_;
  base::flat_map<int, PendingArchive> pending_archives_;
  base::flat_map<TabStripModel*, std::unique_ptr<PendingModelObserver>>
      pending_model_observers_;
  base::flat_map<uint64_t, ClearTodayBatch> clear_today_batches_;
  uint64_t next_clear_today_batch_id_ = 1;
  SidebarCollapseToastState collapse_toast_state_;
  uint64_t shared_read_seq_ = 0;
  uint64_t show_profile_seq_ = 0;
  uint64_t update_status_seq_ = 0;
  bool update_check_in_flight_ = false;
  bool update_relaunch_in_flight_ = false;
  int update_check_poll_count_ = 0;
  UpdateStatusInfo cached_update_status_;
  DefaultBrowserHostState default_browser_host_state_;
  base::OneShotTimer default_browser_set_timeout_timer_;

  PrefChangeRegistrar toolbar_pref_;
  PrefChangeRegistrar member_toolbar_pref_;
  PrefChangeRegistrar collapsed_rail_pref_;
  PrefChangeRegistrar local_state_pref_;
  uint64_t backdrop_callback_token_ = 0;
  base::CallbackListSubscription shared_store_subscription_;
  base::CallbackListSubscription sync_coordinator_subscription_;
  base::CallbackListSubscription window_group_subscription_;
  base::CallbackListSubscription collapse_subscription_;
  base::OneShotTimer snapshot_coalesce_timer_;
  base::OneShotTimer startup_update_refresh_timer_;
  base::RepeatingTimer update_status_poll_timer_;
  base::OneShotTimer auto_archive_startup_timer_;
  base::RepeatingTimer auto_archive_sweep_timer_;
  bool RecordTabAudioChanged(const void* wc, bool audible, bool muted) {
    return UpdateTabAudioBits(tab_audio_bits_[reinterpret_cast<uintptr_t>(wc)],
                              audible, muted);
  }
  void CommitTabAudioBaseline(
      const std::vector<std::pair<uintptr_t, uint8_t>>& live_entries) {
    ReplaceTabAudioBaseline(tab_audio_bits_, live_entries);
  }
  void ClearPendingSnapshot() {
    snapshot_coalesce_timer_.Stop();
    snapshot_gate_.ClearPending();
    snapshot_coalesce_policy_.ClearPending();
  }
  void ScheduleCoalescedSnapshotWithTier(SidebarSnapshotCoalesceTier tier,
                                         bool from_selection_only = false) {
    const auto action = snapshot_coalesce_policy_.RequestSchedule(
        tier, base::TimeTicks::Now().since_origin().InMilliseconds(),
        from_selection_only);
    if (action == SidebarSnapshotScheduleAction::kNoOp) {
      return;
    }
    snapshot_gate_.pending_coalesced = true;
    const int64_t delay_ms =
        action == SidebarSnapshotScheduleAction::kArmBackground
            ? kSidebarBackgroundTabCoalesceWindowMs
            : kSidebarSnapshotCoalesceWindowMs;
    snapshot_coalesce_timer_.Start(
        FROM_HERE, base::Milliseconds(delay_ms),
        base::BindOnce(&ZanInvarSidebar::OnCoalescedSnapshotTimer,
                       weak_factory_.GetWeakPtr()));
  }
  void OnCoalescedSnapshotTimer() {
    PushSnapshotInternal(snapshot_coalesce_policy_.pending_from_selection_only);
  }
  void ResetSnapshotGate() {
    snapshot_coalesce_timer_.Stop();
    snapshot_gate_.Reset();
    snapshot_coalesce_policy_.Reset();
    tab_audio_bits_.clear();
    pending_favicon_sync_model_key_ = 0;
    pending_favicon_sync_wcs_.clear();
  }
  void SyncSurfaceBridges(bool prefetch_favicons) {
    SyncAllOpenTabFavicons();
    if (prefetch_favicons) PrefetchStoredFavicons();
    SyncExtensionsBridge();
    SyncDownloadObserver();
    SyncBoostManager();
    SyncSyncCoordinatorSubscription();
  }
  void DispatchTabStripSnapshot(const TabStripModelChange& change,
                                const TabStripSelectionChange& selection,
                                bool closing_all,
                                int remaining_tab_count) {
    SidebarTabStripChangeKind kind = SidebarTabStripChangeKind::kSelectionOnly;
    switch (change.type()) {
      case TabStripModelChange::kInserted:
        kind = SidebarTabStripChangeKind::kInserted;
        break;
      case TabStripModelChange::kRemoved:
        kind = SidebarTabStripChangeKind::kRemoved;
        break;
      case TabStripModelChange::kMoved:
        kind = SidebarTabStripChangeKind::kMoved;
        break;
      case TabStripModelChange::kReplaced:
        kind = SidebarTabStripChangeKind::kReplaced;
        break;
      default:
        break;
    }
    const bool from_selection_only =
        kind == SidebarTabStripChangeKind::kSelectionOnly;
    if (snapshot_coalesce_policy_.DecideTabStripChange({
            .change_kind = kind,
            .active_tab_changed = selection.active_tab_changed(),
            .closing_all = closing_all,
            .remaining_tab_count = remaining_tab_count,
            .inside_batch = snapshot_batch_.depth > 0,
            .now_ms = base::TimeTicks::Now().since_origin().InMilliseconds(),
        }) == SidebarSnapshotPushAction::kScheduleCoalesced) {
      ScheduleCoalescedSnapshotWithTier(SidebarSnapshotCoalesceTier::kFast,
                                        from_selection_only);
    } else {
      PushSnapshotInternal(from_selection_only);
    }
  }
  void SyncTabFavicon(content::WebContents* wc, const std::string& scope);
  ZanSnapshotGate snapshot_gate_;
  zan::SidebarSnapshotCoalescePolicy snapshot_coalesce_policy_;
  zan::SnapshotBatch snapshot_batch_;
  mutable zan::SnapshotCounters snapshot_counters_;
  base::ScopedObservation<ProfileManager, ProfileManagerObserver>
      profile_manager_observation_{this};
  base::ScopedObservation<ProfileAttributesStorage,
                          ProfileAttributesStorage::Observer>
      profile_storage_observation_{this};
#if BUILDFLAG(IS_WIN)
  bool last_overlay_nav_committed_ = false;
#endif
  void BindDrmTabStripCallbacks(TabStripModel* model);
  void ClearDrmTabStripCallbacks(TabStripModel* model);
  void NotifyDrmBoundsChanged();
  void ForwardDrmTabZoomChanged(content::WebContents* wc,
                                double new_zoom_level);
  void SyncActiveDrmCommandState();
  void SyncDrmCommandStateForStrip(TabStripModel* tab_strip_model,
                                   content::WebContents* old_contents,
                                   content::WebContents* new_contents);
  void HandleDrmDisplayStateChanged();
  void HandleDrmHostShortcut(content::WebContents* source_wc,
                             DrmHostShortcut shortcut);
  void HandleDrmFallbackToast(content::WebContents* source_wc,
                              DrmFallbackReason reason);
  base::WeakPtrFactory<ZanInvarSidebar> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_INVAR_SIDEBAR_H_
