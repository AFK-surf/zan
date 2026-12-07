#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DATA_BRIDGE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DATA_BRIDGE_H_

#include <cstdint>
#include <set>
#include <string>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/task/cancelable_task_tracker.h"
#include "base/values.h"
#include "components/download/public/common/download_item.h"
#include "content/public/browser/download_manager.h"

class BrowserWindowInterface;
class Profile;

namespace zan {

class ZanDataBridge : public content::DownloadManager::Observer,
                      public download::DownloadItem::Observer {
 public:
  using DownloadsChangedCallback =
      base::RepeatingCallback<void(base::ListValue)>;
  using HistoryResultCallback = base::OnceCallback<void(base::ListValue)>;

  explicit ZanDataBridge(DownloadsChangedCallback on_downloads_changed);
  ZanDataBridge(const ZanDataBridge&) = delete;
  ZanDataBridge& operator=(const ZanDataBridge&) = delete;
  ~ZanDataBridge() override;

  void StartObservingDownloads(Profile* profile);
  void StopObservingDownloads();

  void QueryHistory(Profile* profile,
                    const std::string& query,
                    int limit,
                    HistoryResultCallback callback);

  base::ListValue ListBookmarks(Profile* profile);
  base::DictValue ToggleBookmark(Profile* profile,
                                 const std::string& url,
                                 const std::string& title,
                                 const std::string& folder);
  bool RemoveBookmark(Profile* profile, const std::string& id);

  base::ListValue ListDownloads(Profile* profile);
  bool OpenDownload(Profile* profile, uint32_t id);
  bool ShowDownloadInFolder(Profile* profile, uint32_t id);
  bool CancelDownload(Profile* profile, uint32_t id);
  bool PauseDownload(Profile* profile, uint32_t id);
  bool ResumeDownload(Profile* profile, uint32_t id);

  base::ListValue ListRecentlyClosed(Profile* profile, int limit);
  bool RestoreClosedTab(BrowserWindowInterface* browser, int session_id);

  void OnDownloadCreated(content::DownloadManager* manager,
                         download::DownloadItem* item) override;
  void ManagerGoingDown(content::DownloadManager* manager) override;

  void OnDownloadUpdated(download::DownloadItem* item) override;
  void OnDownloadDestroyed(download::DownloadItem* item) override;

 private:
  void ObserveItem(download::DownloadItem* item);
  void PushDownloads();
  base::ListValue SerializeDownloads(content::DownloadManager* manager) const;

  DownloadsChangedCallback on_downloads_changed_;
  raw_ptr<content::DownloadManager> download_manager_ = nullptr;
  std::set<raw_ptr<download::DownloadItem>> observed_items_;
  base::CancelableTaskTracker history_tracker_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DATA_BRIDGE_H_
