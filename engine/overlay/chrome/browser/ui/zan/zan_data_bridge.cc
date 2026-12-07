#include "chrome/browser/ui/zan/zan_data_bridge.h"

#include <algorithm>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "chrome/browser/bookmarks/bookmark_model_factory.h"
#include "chrome/browser/history/history_service_factory.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/sessions/tab_restore_service_factory.h"
#include "chrome/browser/ui/browser_live_tab_context.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "components/bookmarks/browser/bookmark_client.h"
#include "components/bookmarks/browser/bookmark_model.h"
#include "components/bookmarks/browser/bookmark_node.h"
#include "components/bookmarks/common/bookmark_metrics.h"
#include "components/bookmarks/common/bookmark_pref_names.h"
#include "components/download/public/common/download_danger_type.h"
#include "components/history/core/browser/history_service.h"
#include "components/history/core/browser/history_types.h"
#include "components/keyed_service/core/service_access_type.h"
#include "components/prefs/pref_service.h"
#include "components/sessions/core/session_id.h"
#include "components/sessions/core/tab_restore_service.h"
#include "components/sessions/core/tab_restore_types.h"
#include "ui/base/window_open_disposition.h"
#include "url/gurl.h"

namespace zan {

namespace {

void CollectBookmarks(const bookmarks::BookmarkNode* node,
                      const std::string& folder,
                      base::ListValue& out,
                      int max_items) {
  if (!node || static_cast<int>(out.size()) >= max_items) {
    return;
  }
  if (node->is_url()) {
    base::DictValue item;
    item.Set("id", base::NumberToString(node->id()));
    item.Set("title", base::UTF16ToUTF8(node->GetTitle()));
    item.Set("url", node->url().spec());
    item.Set("folder", folder);
    item.Set("dateAddedMs",
             node->date_added().InMillisecondsFSinceUnixEpoch());
    out.Append(std::move(item));
    return;
  }
  std::string next_folder = folder;
  if (!node->GetTitle().empty()) {
    next_folder = base::UTF16ToUTF8(node->GetTitle());
  }
  for (const auto& child : node->children()) {
    CollectBookmarks(child.get(), next_folder, out, max_items);
    if (static_cast<int>(out.size()) >= max_items) {
      return;
    }
  }
}

const bookmarks::BookmarkNode* FindNodeById(
    const bookmarks::BookmarkNode* node,
    int64_t target_id) {
  if (!node) {
    return nullptr;
  }
  if (node->id() == target_id) {
    return node;
  }
  for (const auto& child : node->children()) {
    if (const auto* found = FindNodeById(child.get(), target_id)) {
      return found;
    }
  }
  return nullptr;
}

const bookmarks::BookmarkNode* FindFolderByName(
    const bookmarks::BookmarkNode* root,
    const std::u16string& name) {
  if (!root || name.empty()) {
    return nullptr;
  }
  for (const auto& child : root->children()) {
    if (child->is_folder() && child->GetTitle() == name) {
      return child.get();
    }
  }
  return nullptr;
}

const char* DownloadStateToString(download::DownloadItem::DownloadState state) {
  switch (state) {
    case download::DownloadItem::IN_PROGRESS:
      return "in_progress";
    case download::DownloadItem::COMPLETE:
      return "complete";
    case download::DownloadItem::CANCELLED:
      return "cancelled";
    case download::DownloadItem::INTERRUPTED:
      return "interrupted";
    case download::DownloadItem::MAX_DOWNLOAD_STATE:
      return "unknown";
  }
  return "unknown";
}

base::DictValue SerializeDownloadItem(download::DownloadItem* item) {
  base::DictValue d;
  d.Set("id", static_cast<int>(item->GetId()));
  d.Set("url", item->GetURL().spec());
  d.Set("filename", item->GetTargetFilePath().BaseName().AsUTF8Unsafe());
  d.Set("path", item->GetTargetFilePath().AsUTF8Unsafe());
  d.Set("state", DownloadStateToString(item->GetState()));
  d.Set("receivedBytes", static_cast<double>(item->GetReceivedBytes()));
  d.Set("totalBytes", static_cast<double>(item->GetTotalBytes()));
  const bool is_dangerous = item->IsDangerous();
  const bool is_insecure = item->IsInsecure();
  d.Set("paused", item->IsPaused());
  d.Set("canResume", item->CanResume());
  d.Set("isDangerous", is_dangerous || is_insecure);
  d.Set("isInsecure", is_insecure);
  d.Set("dangerType",
        is_insecure && !is_dangerous
            ? std::string("INSECURE_DOWNLOAD")
            : std::string(download::GetDownloadDangerTypeString(
                  item->GetDangerType())));
  d.Set("canOpen",
        !is_dangerous && !is_insecure &&
            item->GetState() == download::DownloadItem::COMPLETE &&
            item->CanOpenDownload());
  d.Set("startTimeMs", item->GetStartTime().InMillisecondsFSinceUnixEpoch());
  return d;
}

}  // namespace

ZanDataBridge::ZanDataBridge(DownloadsChangedCallback on_downloads_changed)
    : on_downloads_changed_(std::move(on_downloads_changed)) {}

ZanDataBridge::~ZanDataBridge() {
  StopObservingDownloads();
}

void ZanDataBridge::StartObservingDownloads(Profile* profile) {
  StopObservingDownloads();
  if (!profile) {
    return;
  }
  content::DownloadManager* manager = profile->GetDownloadManager();
  if (!manager) {
    return;
  }
  download_manager_ = manager;
  download_manager_->AddObserver(this);
  content::DownloadManager::DownloadVector items;
  download_manager_->GetAllDownloads(&items);
  for (download::DownloadItem* item : items) {
    ObserveItem(item);
  }
}

void ZanDataBridge::StopObservingDownloads() {
  for (download::DownloadItem* item : observed_items_) {
    item->RemoveObserver(this);
  }
  observed_items_.clear();
  if (download_manager_) {
    download_manager_->RemoveObserver(this);
    download_manager_ = nullptr;
  }
}

void ZanDataBridge::ObserveItem(download::DownloadItem* item) {
  if (!item || observed_items_.contains(item)) {
    return;
  }
  item->AddObserver(this);
  observed_items_.insert(item);
}

void ZanDataBridge::OnDownloadCreated(content::DownloadManager* manager,
                                      download::DownloadItem* item) {
  ObserveItem(item);
  PushDownloads();
}

void ZanDataBridge::ManagerGoingDown(content::DownloadManager* manager) {
  if (download_manager_ == manager) {
    StopObservingDownloads();
  }
}

void ZanDataBridge::OnDownloadUpdated(download::DownloadItem* item) {
  PushDownloads();
}

void ZanDataBridge::OnDownloadDestroyed(download::DownloadItem* item) {
  observed_items_.erase(item);
  PushDownloads();
}

void ZanDataBridge::PushDownloads() {
  if (!download_manager_ || !on_downloads_changed_) {
    return;
  }
  on_downloads_changed_.Run(SerializeDownloads(download_manager_));
}

base::ListValue ZanDataBridge::SerializeDownloads(
    content::DownloadManager* manager) const {
  base::ListValue list;
  if (!manager) {
    return list;
  }
  content::DownloadManager::DownloadVector items;
  manager->GetAllDownloads(&items);
  std::sort(items.begin(), items.end(),
            [](const download::DownloadItem* a,
               const download::DownloadItem* b) {
              return a->GetStartTime() > b->GetStartTime();
            });
  const size_t limit = std::min<size_t>(items.size(), 100);
  for (size_t i = 0; i < limit; ++i) {
    list.Append(SerializeDownloadItem(items[i]));
  }
  return list;
}

void ZanDataBridge::QueryHistory(Profile* profile,
                                 const std::string& query,
                                 int limit,
                                 HistoryResultCallback callback) {
  if (!profile || profile->IsOffTheRecord()) {
    std::move(callback).Run(base::ListValue());
    return;
  }
  history::HistoryService* service = HistoryServiceFactory::GetForProfile(
      profile, ServiceAccessType::EXPLICIT_ACCESS);
  if (!service) {
    std::move(callback).Run(base::ListValue());
    return;
  }
  history::QueryOptions options;
  options.max_count = std::clamp(limit > 0 ? limit : 50, 1, 200);
  options.duplicate_policy = history::QueryOptions::REMOVE_ALL_DUPLICATES;
  service->QueryHistory(
      base::UTF8ToUTF16(query), options,
      base::BindOnce(
          [](HistoryResultCallback cb, history::QueryResults results) {
            base::ListValue out;
            for (const history::URLResult& row : results) {
              base::DictValue item;
              item.Set("url", row.url().spec());
              item.Set("title", base::UTF16ToUTF8(row.title()));
              item.Set("visitCount", row.visit_count());
              item.Set("lastVisitMs",
                       row.last_visit().InMillisecondsFSinceUnixEpoch());
              out.Append(std::move(item));
            }
            std::move(cb).Run(std::move(out));
          },
          std::move(callback)),
      &history_tracker_);
}

base::ListValue ZanDataBridge::ListBookmarks(Profile* profile) {
  base::ListValue out;
  if (!profile) {
    return out;
  }
  bookmarks::BookmarkModel* model =
      BookmarkModelFactory::GetForBrowserContext(profile);
  if (!model || !model->loaded()) {
    return out;
  }
  constexpr int kMaxBookmarks = 500;
  CollectBookmarks(model->bookmark_bar_node(), "Bookmarks Bar", out,
                   kMaxBookmarks);
  CollectBookmarks(model->other_node(), "Other Bookmarks", out, kMaxBookmarks);
  CollectBookmarks(model->mobile_node(), "Mobile Bookmarks", out,
                   kMaxBookmarks);
  return out;
}

base::DictValue ZanDataBridge::ToggleBookmark(Profile* profile,
                                              const std::string& raw_url,
                                              const std::string& title,
                                              const std::string& folder) {
  base::DictValue res;
  res.Set("bookmarked", false);
  if (!profile || !profile->GetPrefs() ||
      !profile->GetPrefs()->GetBoolean(
          bookmarks::prefs::kEditBookmarksEnabled)) {
    return res;
  }
  GURL url(raw_url);
  if (!url.is_valid()) {
    return res;
  }
  bookmarks::BookmarkModel* model =
      BookmarkModelFactory::GetForBrowserContext(profile);
  if (!model || !model->loaded()) {
    return res;
  }
  if (const bookmarks::BookmarkNode* existing =
          model->GetMostRecentlyAddedUserNodeForURL(url)) {
    if (model->is_permanent_node(existing) ||
        (model->client() && model->client()->IsNodeManaged(existing))) {
      res.Set("bookmarked", true);
      res.Set("id", base::NumberToString(existing->id()));
      return res;
    }
    model->Remove(existing, bookmarks::metrics::BookmarkEditSource::kUser,
                  FROM_HERE);
    res.Set("bookmarked", false);
    return res;
  }

  const bookmarks::BookmarkNode* parent = model->bookmark_bar_node();
  if (!folder.empty()) {
    if (const auto* match =
            FindFolderByName(model->bookmark_bar_node(),
                             base::UTF8ToUTF16(folder))) {
      parent = match;
    }
  }
  if (!parent || (model->client() && model->client()->IsNodeManaged(parent))) {
    return res;
  }
  const bookmarks::BookmarkNode* added = model->AddURL(
      parent, parent->children().size(),
      base::UTF8ToUTF16(title.empty() ? raw_url : title), url);
  if (added) {
    res.Set("bookmarked", true);
    res.Set("id", base::NumberToString(added->id()));
  }
  return res;
}

bool ZanDataBridge::RemoveBookmark(Profile* profile, const std::string& id) {
  if (!profile || id.empty() || !profile->GetPrefs() ||
      !profile->GetPrefs()->GetBoolean(
          bookmarks::prefs::kEditBookmarksEnabled)) {
    return false;
  }
  int64_t parsed = 0;
  if (!base::StringToInt64(id, &parsed)) {
    return false;
  }
  bookmarks::BookmarkModel* model =
      BookmarkModelFactory::GetForBrowserContext(profile);
  if (!model || !model->loaded()) {
    return false;
  }
  const bookmarks::BookmarkNode* target =
      FindNodeById(model->root_node(), parsed);
  if (!target || !target->is_url() || model->is_permanent_node(target) ||
      (model->client() && model->client()->IsNodeManaged(target))) {
    return false;
  }
  model->Remove(target, bookmarks::metrics::BookmarkEditSource::kUser,
                FROM_HERE);
  return true;
}

base::ListValue ZanDataBridge::ListDownloads(Profile* profile) {
  if (!profile) {
    return base::ListValue();
  }
  return SerializeDownloads(profile->GetDownloadManager());
}

bool ZanDataBridge::OpenDownload(Profile* profile, uint32_t id) {
  if (!profile || !profile->GetDownloadManager()) {
    return false;
  }
  download::DownloadItem* item = profile->GetDownloadManager()->GetDownload(id);
  if (!item || item->GetState() != download::DownloadItem::COMPLETE ||
      !item->CanOpenDownload()) {
    return false;
  }
  item->OpenDownload();
  return true;
}

bool ZanDataBridge::ShowDownloadInFolder(Profile* profile, uint32_t id) {
  if (!profile || !profile->GetDownloadManager()) {
    return false;
  }
  download::DownloadItem* item = profile->GetDownloadManager()->GetDownload(id);
  if (!item || !item->CanShowInFolder()) {
    return false;
  }
  item->ShowDownloadInShell();
  return true;
}

bool ZanDataBridge::CancelDownload(Profile* profile, uint32_t id) {
  if (!profile || !profile->GetDownloadManager()) {
    return false;
  }
  download::DownloadItem* item = profile->GetDownloadManager()->GetDownload(id);
  if (!item) {
    return false;
  }
  item->Cancel(/*user_cancel=*/true);
  return true;
}

bool ZanDataBridge::PauseDownload(Profile* profile, uint32_t id) {
  if (!profile || !profile->GetDownloadManager()) {
    return false;
  }
  download::DownloadItem* item = profile->GetDownloadManager()->GetDownload(id);
  if (!item || item->GetState() != download::DownloadItem::IN_PROGRESS) {
    return false;
  }
  item->Pause();
  return true;
}

bool ZanDataBridge::ResumeDownload(Profile* profile, uint32_t id) {
  if (!profile || !profile->GetDownloadManager()) {
    return false;
  }
  download::DownloadItem* item = profile->GetDownloadManager()->GetDownload(id);
  if (!item || !item->CanResume()) {
    return false;
  }
  item->Resume(/*user_resume=*/true);
  return true;
}

base::ListValue ZanDataBridge::ListRecentlyClosed(Profile* profile, int limit) {
  base::ListValue out;
  if (!profile) {
    return out;
  }
  sessions::TabRestoreService* service =
      TabRestoreServiceFactory::GetForProfile(profile);
  if (!service) {
    return out;
  }
  const int max_items = std::clamp(limit > 0 ? limit : 25, 1, 100);
  for (const auto& entry : service->entries()) {
    if (static_cast<int>(out.size()) >= max_items) {
      break;
    }
    if (!entry || entry->type != sessions::tab_restore::TAB) {
      continue;
    }
    const auto* tab = static_cast<const sessions::tab_restore::Tab*>(entry.get());
    if (tab->navigations.empty()) {
      continue;
    }
    const int idx = tab->normalized_navigation_index();
    const auto& nav = tab->navigations[idx];
    base::DictValue item;
    item.Set("sessionId", static_cast<int>(entry->id.id()));
    item.Set("url", nav.virtual_url().spec());
    item.Set("title", base::UTF16ToUTF8(nav.title()));
    item.Set("timestampMs",
             entry->timestamp.InMillisecondsFSinceUnixEpoch());
    out.Append(std::move(item));
  }
  return out;
}

bool ZanDataBridge::RestoreClosedTab(BrowserWindowInterface* browser,
                                     int session_id) {
  if (!browser || !browser->GetProfile() || session_id <= 0) {
    return false;
  }
  sessions::TabRestoreService* service =
      TabRestoreServiceFactory::GetForProfile(browser->GetProfile());
  auto* live_context = BrowserLiveTabContext::From(browser);
  if (!service || !live_context) {
    return false;
  }
  auto restored = service->RestoreEntryById(
      live_context, SessionID::FromSerializedValue(session_id),
      ui::mojom::WindowOpenDisposition::kNewForegroundTab);
  return restored.has_value() && !restored->empty();
}

}  // namespace zan
