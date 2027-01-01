#include "chrome/browser/ui/zan/zan_download_observer.h"

#include <limits>
#include <memory>
#include <utility>

#include "base/files/file_path.h"
#include "base/functional/bind.h"
#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "chrome/browser/download/download_commands.h"
#include "chrome/browser/download/download_item_model.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/zan/zan_download_drag_policy.h"
#include "components/download/public/common/download_danger_type.h"
#include "components/offline_items_collection/core/fail_state.h"
#include "net/base/filename_util.h"
#include "url/gurl.h"

namespace zan {

namespace {

int64_t NowMonotonicMs() { return (base::TimeTicks::Now() - base::TimeTicks()).InMilliseconds(); }
int64_t NowUnixMs() { return (base::Time::Now() - base::Time::UnixEpoch()).InMilliseconds(); }

int64_t ExistingItemTimestampMs(download::DownloadItem* item) {
  if (!item) return 0;
  const base::Time t = !item->GetEndTime().is_null() ? item->GetEndTime() : item->GetStartTime();
  return t.is_null() ? 0 : (t - base::Time::UnixEpoch()).InMilliseconds();
}

int64_t ItemTimestampMs(download::DownloadItem* item) {
  if (const int64_t ts = ExistingItemTimestampMs(item); ts > 0) return ts;
  return NowUnixMs();
}

ZanDownloadState MapDownloadState(download::DownloadItem::DownloadState state) {
  switch (state) {
    case download::DownloadItem::IN_PROGRESS: return ZanDownloadState::kInProgress;
    case download::DownloadItem::COMPLETE: return ZanDownloadState::kComplete;
    case download::DownloadItem::CANCELLED: return ZanDownloadState::kCancelled;
    case download::DownloadItem::INTERRUPTED:
    case download::DownloadItem::MAX_DOWNLOAD_STATE: return ZanDownloadState::kInterrupted;
  }
  return ZanDownloadState::kInterrupted;
}

// What Chromium knows of `item`, for DownloadHold.
ZanDownloadHoldFacts HoldFactsOf(download::DownloadItem* item) {
  ZanDownloadHoldFacts facts;
  facts.state = MapDownloadState(item->GetState());
  facts.silent_block = item->GetInsecureDownloadStatus() == download::DownloadItem::InsecureDownloadStatus::SILENT_BLOCK;
  facts.insecure = item->IsInsecure();
  facts.dangerous = item->IsDangerous();
  switch (item->GetDangerType()) {
    case download::DOWNLOAD_DANGER_TYPE_DANGEROUS_FILE:
    case download::DOWNLOAD_DANGER_TYPE_UNCOMMON_CONTENT:
      facts.one_press = true;
      break;
    case download::DOWNLOAD_DANGER_TYPE_PROMPT_FOR_SCANNING:
    case download::DOWNLOAD_DANGER_TYPE_PROMPT_FOR_LOCAL_PASSWORD_SCANNING:
      facts.scan_prompt = true;
      break;
    default:
      break;
  }
  if (facts.state == ZanDownloadState::kInterrupted) {
    using offline_items_collection::FailState;
    const FailState why = DownloadItemModel(item).GetLastFailState();
    facts.blocked = why == FailState::FILE_BLOCKED || why == FailState::LOCAL_DOWNLOAD_BLOCKED ||
                    why == FailState::FILE_VIRUS_INFECTED || why == FailState::FILE_SECURITY_CHECK_FAILED;
  }
  return facts;
}

ZanDownloadItemView BuildItemView(download::DownloadItem* item, int64_t updated_ms) {
  ZanDownloadItemView view;
  if (!item) return view;
  base::FilePath name_path = item->GetFileNameToReportUser();
  if (name_path.empty()) name_path = item->GetTargetFilePath().BaseName();
  if (name_path.empty()) name_path = item->GetFullPath().BaseName();
  if (name_path.empty() && item->GetState() == download::DownloadItem::INTERRUPTED) {
    // (a policy ends it before Chromium settles its path: the name it would have had)
    name_path = net::GenerateFileName(item->GetURL(), item->GetContentDisposition(), std::string(),
                                      item->GetSuggestedFilename(), item->GetMimeType(), std::string());
  }
  view.id = item->GetId();
  view.filename = SanitizeDownloadFilename(name_path.AsUTF8Unsafe(), kZanDownloadSnapshotMaxFilenameChars);
  base::FilePath disk_path = item->GetTargetFilePath();
  if (disk_path.empty()) disk_path = item->GetFullPath();
  view.full_path = disk_path.AsUTF8Unsafe();
  view.url = item->GetURL().spec();
  view.state = MapDownloadState(item->GetState());
  view.received_bytes = item->GetReceivedBytes();
  view.total_bytes = item->GetTotalBytes();
  view.percent = ComputeDownloadItemPercent(view.state, view.received_bytes, view.total_bytes);
  view.file_externally_removed = item->GetFileExternallyRemoved();
  view.can_open = (view.state == ZanDownloadState::kComplete &&
                   !view.file_externally_removed && item->CanOpenDownload());
  view.is_paused = item->IsPaused();
  view.hold = DownloadHold(HoldFactsOf(item));
  if (!view.hold.empty()) {
    view.note = base::UTF16ToUTF8(
        DownloadItemModel(item, std::make_unique<DownloadUIModel::BubbleStatusTextBuilder>()).GetStatusText());
  }
  view.updated_ms = updated_ms;
  return view;
}

}  // namespace

ZanDownloadObserver::ZanDownloadObserver(
    base::RepeatingClosure on_snapshot_changed,
    base::RepeatingCallback<void(const std::string&, bool held)> on_toast,
    base::RepeatingClosure on_started,
    ItemFilter item_filter)
    : on_snapshot_changed_(std::move(on_snapshot_changed)),
      on_toast_(std::move(on_toast)),
      on_started_(std::move(on_started)),
      item_filter_(std::move(item_filter)) {}

ZanDownloadObserver::~ZanDownloadObserver() { Reset(); }

void ZanDownloadObserver::SetProfile(Profile* profile) {
  if (profile == profile_) return;
  Reset();
  if (!profile) return;
  profile_ = profile;
  profile_observation_.Observe(profile);
  manager_ = profile->GetDownloadManager();
  if (!manager_) return;
  manager_observation_.Observe(manager_);
  content::DownloadManager::DownloadVector existing;
  manager_->GetAllDownloads(&existing);
  for (download::DownloadItem* item : existing) {
    if (!item || item->IsTransient()) continue;
    if (item_filter_ && !item_filter_.Run(item)) continue;
    if (!item_observations_.IsObservingSource(item)) item_observations_.AddObservation(item);
    tracker_.SeedExistingItem(BuildItemView(item, ExistingItemTimestampMs(item)), false);
  }
}

void ZanDownloadObserver::Reset() {
  throttle_timer_.Stop();
  item_observations_.RemoveAllObservations();
  manager_observation_.Reset();
  profile_observation_.Reset();
  manager_ = nullptr;
  profile_ = nullptr;
  tracker_.Reset();
}

base::DictValue ZanDownloadObserver::BuildSnapshotDict(
    std::vector<ZanDownloadItemView>* items_out) const {
  ZanDownloadsSnapshot snap = tracker_.Snapshot();
  base::DictValue out;
  out.Set("activeCount", snap.active_count);
  out.Set("aggregatePercent", snap.aggregate_percent);
  base::ListValue items_list;
  for (const ZanDownloadItemView& item : snap.items) {
    base::DictValue entry;
    if (item.id <= static_cast<uint32_t>(std::numeric_limits<int>::max())) entry.Set("id", static_cast<int>(item.id));
    else entry.Set("id", static_cast<double>(item.id));
    entry.Set("filename", item.filename);
    entry.Set("url", item.url);
    entry.Set("state", std::string(ZanDownloadStateToString(item.state)));
    entry.Set("receivedBytes", static_cast<double>(item.received_bytes));
    entry.Set("totalBytes", static_cast<double>(item.total_bytes));
    entry.Set("percent", item.percent);
    entry.Set("canOpen", item.can_open);
    entry.Set("isPaused", item.is_paused);
    if (!item.hold.empty()) {
      entry.Set("hold", item.hold);
      entry.Set("note", item.note);
    }
    entry.Set("updatedMs", static_cast<double>(item.updated_ms));
    items_list.Append(std::move(entry));
  }
  out.Set("items", std::move(items_list));
  if (items_out) *items_out = std::move(snap.items);
  return out;
}

bool ZanDownloadObserver::PerformAction(std::string_view method, uint32_t id) {
  if (!manager_ || id == 0) return false;
  download::DownloadItem* item = manager_->GetDownload(id);
  if (!item || item->IsTransient()) return false;
  const auto st = item->GetState();
  if (method == "openDownloadItem") {
    if (st != download::DownloadItem::COMPLETE || item->GetFileExternallyRemoved() || !item->CanOpenDownload()) return false;
    item->OpenDownload();
    return true;
  }
  if (method == "showDownloadInFolder") {
    if (!item->CanShowInFolder()) return false;
    item->ShowDownloadInShell();
    return true;
  }
  if (method == "cancelDownload") {
    if (st != download::DownloadItem::IN_PROGRESS) return false;
    item->Cancel(/*user_cancel=*/true);
    return true;
  }
  if (method == "keepDownload" || method == "discardDownload") {
    const bool keep = method == "keepDownload";
    const std::string_view hold = DownloadHold(HoldFactsOf(item));
    if (hold != "keep" && (keep || hold != "review")) return false;
    // (the item may be gone after either)
    DownloadItemModel model(item);
    DownloadCommands(model.GetWeakPtr()).ExecuteCommand(keep ? DownloadCommands::KEEP : DownloadCommands::DISCARD);
    return true;
  }
  if (method == "pauseDownload") {
    if (st != download::DownloadItem::IN_PROGRESS || item->IsPaused()) return false;
    item->Pause();
    return true;
  }
  if (method == "resumeDownload") {
    if (!((st == download::DownloadItem::IN_PROGRESS && item->IsPaused()) ||
          (st == download::DownloadItem::INTERRUPTED && item->CanResume()))) return false;
    item->Resume(/*user_resume=*/true);
    return true;
  }
  return false;
}

std::optional<ZanDownloadObserver::ResolvedDownloadDragTarget>
ZanDownloadObserver::ResolveDragTarget(uint32_t id) const {
  if (!manager_ || id == 0) return std::nullopt;
  download::DownloadItem* item = manager_->GetDownload(id);
  if (!item) return std::nullopt;

  // Strictly use GetTargetFilePath() with zero disk IO on the UI thread; never
  // fall back to GetFullPath() (which may point to a temporary .crdownload).
  base::FilePath target_path = item->GetTargetFilePath();
  ResolvedDownloadDragTarget target;
  target.id = item->GetId();
  target.state = MapDownloadState(item->GetState());
  target.is_transient = item->IsTransient();
  target.is_dangerous = item->IsDangerous();
  target.is_insecure = item->IsInsecure();
  target.file_externally_removed = item->GetFileExternallyRemoved();
  target.hold = std::string(DownloadHold(HoldFactsOf(item)));
  target.target_path_utf8 = target_path.AsUTF8Unsafe();
  if (!EvaluateDownloadFileDragMetadata(target.ToMetadataFacts()).allowed) {
    return std::nullopt;
  }

  base::FilePath name_path = item->GetFileNameToReportUser();
  if (name_path.empty()) name_path = target_path.BaseName();
  target.file_path = std::move(target_path);
  target.display_name = SanitizeDownloadFilename(
      name_path.AsUTF8Unsafe(), kZanDownloadSnapshotMaxFilenameChars);
  return target;
}

void ZanDownloadObserver::OnDownloadCreated(content::DownloadManager* manager, download::DownloadItem* item) {
  if (!manager || manager != manager_ || !item || item->IsTransient()) return;
  if (item_filter_ && !item_filter_.Run(item)) return;
  if (!item_observations_.IsObservingSource(item)) item_observations_.AddObservation(item);
  ApplyEffect(tracker_.OnCreated(
      BuildItemView(item, ItemTimestampMs(item)),
      false, NowMonotonicMs()));
}

void ZanDownloadObserver::ManagerGoingDown(content::DownloadManager* manager) {
  if (!manager || manager != manager_) return;
  Reset();
  if (on_snapshot_changed_) on_snapshot_changed_.Run();
}
void ZanDownloadObserver::OnDownloadUpdated(download::DownloadItem* item) {
  if (!item || !manager_) return;
  const bool transient = item->IsTransient();
  const ZanDownloadEventEffect effect = tracker_.OnUpdated(
      BuildItemView(item, ItemTimestampMs(item)), transient,
      NowMonotonicMs());
  if (transient && item_observations_.IsObservingSource(item)) item_observations_.RemoveObservation(item);
  ApplyEffect(effect);
}
void ZanDownloadObserver::OnDownloadRemoved(download::DownloadItem* item) { RemoveItem(item); }
void ZanDownloadObserver::OnDownloadDestroyed(download::DownloadItem* item) { RemoveItem(item); }
void ZanDownloadObserver::OnProfileWillBeDestroyed(Profile* profile) {
  if (!profile || profile != profile_) return;
  Reset();
  if (on_snapshot_changed_) on_snapshot_changed_.Run();
}

void ZanDownloadObserver::RemoveItem(download::DownloadItem* item) {
  if (!item) return;
  const uint32_t id = item->GetId();
  if (item_observations_.IsObservingSource(item)) item_observations_.RemoveObservation(item);
  ApplyEffect(tracker_.OnRemoved(id, NowMonotonicMs()));
}

void ZanDownloadObserver::ApplyEffect(const ZanDownloadEventEffect& effect) {
  if (!effect.toast_message.empty() && on_toast_) on_toast_.Run(effect.toast_message, effect.toast_held);
  // (before the push, which carries what a start changes)
  if (effect.started && on_started_) on_started_.Run();
  if (effect.push_snapshot_now) {
    throttle_timer_.Stop();
    if (on_snapshot_changed_) on_snapshot_changed_.Run();
    return;
  }
  if (effect.schedule_throttled_snapshot && !throttle_timer_.IsRunning()) {
    throttle_timer_.Start(FROM_HERE, base::Milliseconds(effect.throttle_delay_ms),
                          base::BindOnce(&ZanDownloadObserver::OnThrottleTimerFired, base::Unretained(this)));
  }
}

void ZanDownloadObserver::OnThrottleTimerFired() {
  if (tracker_.FlushDeferredProgress(NowMonotonicMs()) && on_snapshot_changed_) {
    on_snapshot_changed_.Run();
  }
}

}  // namespace zan
