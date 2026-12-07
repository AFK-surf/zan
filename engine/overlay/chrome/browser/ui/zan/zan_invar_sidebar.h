#ifndef CHROME_BROWSER_UI_ZAN_ZAN_INVAR_SIDEBAR_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_INVAR_SIDEBAR_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "base/callback_list.h"
#include "base/containers/flat_map.h"
#include "base/files/file_path.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/values.h"
#include "chrome/browser/ui/tabs/tab_strip_model_observer.h"
#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "chrome/browser/ui/zan/zan_tab_slots.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "third_party/blink/public/mojom/dom_storage/storage_area.mojom.h"

class BrowserWindowInterface;
class Profile;
class TabStripModel;

namespace tabs {
class VerticalTabStripStateController;
}

namespace views {
class NativeViewHost;
}

namespace zan {

class ZanShellView;

bool AttachInvarNativeViewPlatform(views::NativeViewHost* host,
                                   void* native_view);
void SyncInvarNativeViewBoundsPlatform(views::NativeViewHost* host,
                                       void* native_view);
void DetachInvarNativeViewPlatform(views::NativeViewHost* host,
                                   void* native_view);
void FocusInvarNativeViewPlatform(views::NativeViewHost* host,
                                  void* native_view);

// WebUI-free Chromium host controller for a single window's native GPU Pion +
// Invar sidebar surface. Zero WebContents, zero renderer process, zero React.
class ZanInvarSidebar : public TabStripModelObserver {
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
  bool OnAddedToWidget();
  void OnRemovedFromWidget();
  void OnHostBoundsChanged();
  void SetInsets(int top_inset, int leading_inset);
  void PushSnapshot();
  base::DictValue BuildOverlaySnapshot(const base::DictValue& overlay_request,
                                       bool open) const;
  void HandleOverlayInvokeJson(uint64_t req_id,
                               int32_t reply_surface_id,
                               const std::string& method,
                               const std::string& params_json);

  // TabStripModelObserver:
  void OnTabStripModelChanged(
      TabStripModel* tab_strip_model,
      const TabStripModelChange& change,
      const TabStripSelectionChange& selection) override;
  void OnTabChangedAt(tabs::TabInterface* tab,
                      TabChangeType change_type) override;
  void OnTabPinnedStateChanged(tabs::TabInterface* tab, int index) override;
  void OnSplitTabChanged(const SplitTabChange& change) override;
  void OnTabStripModelDestroyed(TabStripModel* tab_strip_model) override;

 private:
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
  static void OnUnhandledKeyThunk(void* host_ctx,
                                  uint32_t key_code,
                                  uint32_t mods);

  BrowserWindowInterface* GetActiveBrowser() const;
  std::string GetActiveProfileId() const;
  void RebindActiveTabStripObserver();
  void ReconcileActiveSpaceId();
  void RefreshSharedStoreState();
  void OnSharedStoreRead(uint64_t seq,
                         std::string profile_id,
                         base::DictValue state);
  void MaybeMigrateLegacyLocalStorage(Profile* profile,
                                      const std::string& profile_id,
                                      bool use_fallback_origin = false);
  void OnLegacyLocalStorageLoaded(
      std::string profile_id,
      bool use_fallback_origin,
      std::unique_ptr<mojo::Remote<blink::mojom::StorageArea>> area,
      std::vector<blink::mojom::KeyValuePtr> data);
  void HydrateTabPlacements();
  void PersistTabSlots(const std::string& profile_id,
                       bool closed = false,
                       ZanSharedStore::WriteCallback on_done = {});
  void CancelPendingArchive(int tab_id);
  void OnActiveProfileChanged(BrowserWindowInterface* host,
                              Profile* active_profile);

  void HandleInvokeJson(uint64_t req_id,
                        int32_t reply_surface_id,
                        const std::string& method,
                        const std::string& params_json);
  void HandleSetDragRects(const ZanInvarRect* rects, uint32_t count);
  void HandleUnhandledKey(uint32_t key_code, uint32_t mods);
  void Reply(int32_t target_surface_id,
             uint64_t req_id,
             bool ok,
             const base::Value& value);
  base::DictValue BuildSnapshot() const;
  std::optional<int> FindTabIndexById(TabStripModel* model, int tab_id) const;
  void DetachSurface();

  raw_ptr<ZanShellView> shell_view_;
  raw_ptr<BrowserWindowInterface> browser_;
  raw_ptr<tabs::VerticalTabStripStateController> state_controller_;
  raw_ptr<views::NativeViewHost> host_view_;
  raw_ptr<TabStripModel> observed_model_ = nullptr;
  const std::string window_id_;

  int32_t surface_id_ = -1;
  bool attached_to_host_view_ = false;
  int top_inset_ = 0;
  int leading_inset_ = 0;

  class PendingArchiveObserver;

  struct TabPlacement {
    std::string space_id;
    std::string folder_id;
    std::string last_url;
    bool hydrated = false;
  };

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
    uint64_t req_id = 0;
    std::unique_ptr<PendingArchiveObserver> observer;
  };

  std::string active_space_id_;
  std::string cached_favorites_profile_id_;
  bool profile_store_ready_ = false;
  base::ListValue cached_spaces_;
  base::ListValue cached_favorites_;
  base::ListValue cached_folders_;
  base::ListValue cached_archived_tabs_;
  base::DictValue cached_tab_meta_by_url_;
  base::DictValue cached_tab_slots_by_window_;
  TabSlotHydrator tab_slot_hydrator_;
  base::flat_map<int, TabPlacement> tab_placements_;
  base::flat_map<int, TabPlacement> committed_tab_placements_;
  uint64_t placement_write_seq_ = 0;
  std::set<std::string> legacy_migration_checked_profiles_;
  std::set<std::string> restoring_archive_ids_;
  base::flat_map<int, PendingArchive> pending_archives_;
  uint64_t shared_read_seq_ = 0;
  uint64_t show_profile_seq_ = 0;

  base::CallbackListSubscription shared_store_subscription_;
  base::CallbackListSubscription window_group_subscription_;
  base::WeakPtrFactory<ZanInvarSidebar> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_INVAR_SIDEBAR_H_
