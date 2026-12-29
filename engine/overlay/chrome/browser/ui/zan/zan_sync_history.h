#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SYNC_HISTORY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SYNC_HISTORY_H_

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/scoped_observation.h"
#include "base/task/cancelable_task_tracker.h"
#include "base/task/sequenced_task_runner.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "chrome/browser/ui/zan/zan_sync_history_policy.h"
#include "components/history/core/browser/history_service.h"
#include "components/history/core/browser/history_service_observer.h"
#include "components/history/core/browser/history_types.h"

class Profile;

namespace zan {

struct HistoryExportSnapshot {
  HistoryExportSnapshot();
  HistoryExportSnapshot(HistoryExportSnapshot&&);
  HistoryExportSnapshot& operator=(HistoryExportSnapshot&&);
  ~HistoryExportSnapshot();

  uint64_t seq = 0;
  base::ListValue history_visits;
  base::ListValue history_deletes;
};

struct HistoryStateReadResult {
  enum class Status { kOk, kNotFound, kError };
  Status status = Status::kNotFound;
  SyncHistoryPersistedState state;
};

// Chromium `history::HistoryService` adapter for optional Google Drive history
// sync. Inactive (safe no-op) for OTR, Guest, System, or shutting-down
// profiles. Persists compact hashed dedup/delete state, pending deletes, and
// local clear-all watermark atomically across restarts.
class ZanSyncHistoryAdapter : public history::HistoryServiceObserver {
 public:
  ZanSyncHistoryAdapter(
      Profile* profile,
      base::RepeatingClosure on_browse_changed,
      base::FilePath state_path = base::FilePath(),
      scoped_refptr<base::SequencedTaskRunner> io_task_runner = nullptr);
  ZanSyncHistoryAdapter(const ZanSyncHistoryAdapter&) = delete;
  ZanSyncHistoryAdapter& operator=(const ZanSyncHistoryAdapter&) = delete;
  ~ZanSyncHistoryAdapter() override;

  bool IsActive() const { return history_service_ != nullptr; }
  bool HasPendingChanges() const { return queue_.HasPendingChanges(); }
  bool HasStateLoadError() const { return state_load_failed_; }

  void SeedRecentHistoryIfNeeded(base::OnceClosure on_ready);
  HistoryExportSnapshot BuildExportSnapshot(int64_t now_ms);
  void AcknowledgeExport(uint64_t seq);
  void ApplyInboxHistory(const base::ListValue& visits,
                         const base::ListValue& deletes);

  // history::HistoryServiceObserver:
  void OnURLVisited(history::HistoryService* history_service,
                    const history::VisitedURLInfo& visited_url_info) override;
  void OnHistoryDeletions(history::HistoryService* history_service,
                          const history::DeletionInfo& deletion_info) override;
  void HistoryServiceBeingDeleted(
      history::HistoryService* history_service) override;

 private:
  struct PendingInboxBatch {
    PendingInboxBatch();
    PendingInboxBatch(PendingInboxBatch&&);
    PendingInboxBatch& operator=(PendingInboxBatch&&);
    ~PendingInboxBatch();

    base::ListValue visits;
    base::ListValue deletes;
    int64_t now_ms = 0;
  };

  void OnPersistedStateLoaded(HistoryStateReadResult loaded);
  void StartSeedQuery();
  void OnSeedQueryComplete(history::QueryResults results);
  void ApplyInboxHistoryNow(const base::ListValue& visits,
                            const base::ListValue& deletes,
                            int64_t now_ms);
  void OnInboxDeletesExpired(int64_t deleted_at_ms,
                             std::vector<std::string> urls);
  void SchedulePersistState(int64_t now_ms);
  void OnPersistStateDone(bool ok);
  void OnPersistRetryTimer();
  void DetachHistoryService(bool invoke_pending_callbacks);

  raw_ptr<history::HistoryService> history_service_ = nullptr;
  base::FilePath state_path_;
  scoped_refptr<base::SequencedTaskRunner> io_task_runner_;
  base::RepeatingClosure on_browse_changed_;
  base::ScopedObservation<history::HistoryService,
                          history::HistoryServiceObserver>
      history_observation_{this};
  base::CancelableTaskTracker task_tracker_;

  SyncHistoryQueue queue_;
  bool state_loaded_ = false;
  bool state_load_failed_ = false;
  bool persist_pending_after_load_ = false;
  bool persist_in_flight_ = false;
  bool persist_dirty_ = false;
  int persist_retry_count_ = 0;
  base::OneShotTimer persist_retry_timer_;
  bool seeded_ = false;
  bool seed_requested_ = false;
  bool seed_in_flight_ = false;
  std::vector<base::OnceClosure> pending_seed_callbacks_;
  std::vector<PendingInboxBatch> pending_inbox_batches_;

  base::WeakPtrFactory<ZanSyncHistoryAdapter> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SYNC_HISTORY_H_
