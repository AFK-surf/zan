#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_OBSERVER_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_OBSERVER_H_

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "base/files/file_path.h"

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/scoped_multi_source_observation.h"
#include "base/scoped_observation.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "chrome/browser/profiles/profile_observer.h"
#include "chrome/browser/ui/zan/zan_download_drag_policy.h"
#include "chrome/browser/ui/zan/zan_download_policy.h"
#include "components/download/public/common/download_item.h"
#include "content/public/browser/download_manager.h"

class Profile;

namespace zan {

class ZanDownloadObserver : public content::DownloadManager::Observer,
                            public download::DownloadItem::Observer,
                            public ProfileObserver {
 public:
  using ItemFilter = base::RepeatingCallback<bool(download::DownloadItem*)>;

  ZanDownloadObserver(
      base::RepeatingClosure on_snapshot_changed,
      base::RepeatingCallback<void(const std::string&, bool held)> on_toast,
      base::RepeatingClosure on_started = {},
      ItemFilter item_filter = {});
  ZanDownloadObserver(const ZanDownloadObserver&) = delete;
  ZanDownloadObserver& operator=(const ZanDownloadObserver&) = delete;
  ~ZanDownloadObserver() override;

  struct ResolvedDownloadDragTarget {
    uint32_t id = 0;
    ZanDownloadState state = ZanDownloadState::kInProgress;
    bool is_transient = false;
    bool is_dangerous = false;
    bool is_insecure = false;
    bool file_externally_removed = false;
    std::string hold;
    std::string target_path_utf8;
    base::FilePath file_path;
    std::string display_name;

    ZanDownloadDragMetadataFacts ToMetadataFacts() const {
      return {id,
              state,
              is_transient,
              is_dangerous,
              is_insecure,
              file_externally_removed,
              hold,
              target_path_utf8};
    }
  };

  void SetProfile(Profile* profile);
  void Reset();
  base::DictValue BuildSnapshotDict(
      std::vector<ZanDownloadItemView>* items_out = nullptr) const;
  bool PerformAction(std::string_view method, uint32_t id);
  std::optional<ResolvedDownloadDragTarget> ResolveDragTarget(uint32_t id) const;

  void OnDownloadCreated(content::DownloadManager* manager, download::DownloadItem* item) override;
  void ManagerGoingDown(content::DownloadManager* manager) override;
  void OnDownloadUpdated(download::DownloadItem* item) override;
  void OnDownloadRemoved(download::DownloadItem* item) override;
  void OnDownloadDestroyed(download::DownloadItem* item) override;
  void OnProfileWillBeDestroyed(Profile* profile) override;

 private:
  void RemoveItem(download::DownloadItem* item);
  void ApplyEffect(const ZanDownloadEventEffect& effect);
  void OnThrottleTimerFired();

  base::RepeatingClosure on_snapshot_changed_;
  base::RepeatingCallback<void(const std::string&, bool held)> on_toast_;
  base::RepeatingClosure on_started_;
  ItemFilter item_filter_;
  raw_ptr<Profile> profile_ = nullptr;
  raw_ptr<content::DownloadManager> manager_ = nullptr;
  ZanDownloadTracker tracker_;
  base::OneShotTimer throttle_timer_;
  base::ScopedObservation<Profile, ProfileObserver> profile_observation_{this};
  base::ScopedObservation<content::DownloadManager, content::DownloadManager::Observer>
      manager_observation_{this};
  base::ScopedMultiSourceObservation<download::DownloadItem, download::DownloadItem::Observer>
      item_observations_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DOWNLOAD_OBSERVER_H_
