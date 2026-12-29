#include "chrome/browser/ui/zan/zan_sync_history.h"

#include <cmath>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/files/file.h"
#include "base/files/file_util.h"
#include "base/files/important_file_writer.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "chrome/browser/history/history_service_factory.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/zan/zan_sync_policy.h"
#include "components/keyed_service/core/service_access_type.h"
#include "url/gurl.h"

namespace zan {

namespace {

constexpr double kMaxExactJsonIntDouble = 9007199254740991.0;  // 2^53 - 1
constexpr size_t kMaxPersistedStateBytes = kSyncHistoryMaxPersistedStateBytes;

std::optional<int64_t> SafeExactInt64(double v) {
  return (!std::isfinite(v) || v < 0.0 || v > kMaxExactJsonIntDouble || std::trunc(v) != v)
             ? std::nullopt
             : std::optional<int64_t>(static_cast<int64_t>(v));
}

std::optional<int64_t> ReadExactInt64Field(const base::DictValue& d, std::string_view key) {
  const base::Value* val = d.Find(key);
  return (val && (val->is_double() || val->is_int())) ? SafeExactInt64(val->GetDouble()) : std::nullopt;
}

std::string SerializePersistedState(const SyncHistoryPersistedState& state) {
  base::DictValue root, visits_map, cutoffs_map;
  root.Set("version", 2);
  root.Set("local_clear_before_ms", static_cast<double>(state.local_clear_before_ms));
  for (const auto& kv : state.applied_visit_ids) visits_map.Set(kv.first, static_cast<double>(kv.second));
  for (const auto& kv : state.applied_delete_cutoffs) cutoffs_map.Set(kv.first, static_cast<double>(kv.second));
  root.Set("applied_visit_ids", std::move(visits_map));
  root.Set("applied_delete_cutoffs", std::move(cutoffs_map));
  base::ListValue pending_vis, pending_dels;
  for (const SyncHistoryVisit& v : state.pending_visits) {
    base::DictValue item;
    item.Set("url", v.url);
    item.Set("title", v.title);
    item.Set("visited_at_ms", static_cast<double>(v.visited_at_ms));
    item.Set("visit_id", v.visit_id);
    pending_vis.Append(std::move(item));
  }
  for (const SyncHistoryDelete& del : state.pending_deletes) {
    base::DictValue item;
    item.Set("url", del.url);
    item.Set("deleted_at_ms", static_cast<double>(del.deleted_at_ms));
    pending_dels.Append(std::move(item));
  }
  root.Set("pending_visits", std::move(pending_vis));
  root.Set("pending_deletes", std::move(pending_dels));
  return base::WriteJsonWithOptions(root, base::OPTIONS_OMIT_DOUBLE_TYPE_PRESERVATION).value_or(std::string());
}

HistoryStateReadResult LoadPersistedStateBlocking(base::FilePath path) {
  using S = HistoryStateReadResult::Status;
  if (path.empty()) return {S::kNotFound, {}};
  base::File f(path, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!f.IsValid()) {
    return {f.error_details() == base::File::FILE_ERROR_NOT_FOUND
                ? S::kNotFound
                : S::kError,
            {}};
  }
  f.Close();
  std::string raw;
  if (!base::ReadFileToStringWithMaxSize(path, &raw, kMaxPersistedStateBytes) ||
      raw.empty()) {
    return {S::kError, {}};
  }
  std::optional<base::DictValue> root =
      base::JSONReader::ReadDict(raw, base::JSON_PARSE_CHROMIUM_EXTENSIONS);
  if (!root) return {S::kError, {}};

  SyncHistoryPersistedState state;
  if (auto clear_ms = ReadExactInt64Field(*root, "local_clear_before_ms"))
    state.local_clear_before_ms = *clear_ms;
  auto read_ts_map = [](const base::DictValue* dict,
                        std::vector<std::pair<std::string, int64_t>>& out) {
    if (!dict) return;
    for (const auto [k, val] : *dict) {
      if (val.is_double() || val.is_int()) {
        if (auto ts = SafeExactInt64(val.GetDouble())) out.emplace_back(k, *ts);
      }
    }
  };
  read_ts_map(root->FindDict("applied_visit_ids"), state.applied_visit_ids);
  read_ts_map(root->FindDict("applied_delete_cutoffs"), state.applied_delete_cutoffs);
  auto parse_visits = [](const base::ListValue* list, bool canonicalize,
                         std::vector<SyncHistoryVisit>& out) {
    if (!list) return;
    out.reserve(list->size());
    for (const base::Value& item : *list) {
      const base::DictValue* d = item.GetIfDict();
      if (!d) continue;
      const std::string* url = d->FindString("url");
      auto ts = ReadExactInt64Field(*d, "visited_at_ms");
      if (!url || url->empty() || !ts) continue;
      std::string final_url = *url;
      if (canonicalize) {
        GURL gurl(*url);
        if (!gurl.is_valid()) continue;
        final_url = gurl.spec();
      }
      SyncHistoryVisit v{std::move(final_url), {}, *ts, {}};
      if (const std::string* title = d->FindString("title")) v.title = *title;
      if (const std::string* vid = d->FindString("visit_id")) v.visit_id = *vid;
      out.push_back(std::move(v));
    }
  };
  parse_visits(root->FindList("pending_visits"), false, state.pending_visits);
  if (const base::ListValue* dels = root->FindList("pending_deletes")) {
    for (const base::Value& item : *dels) {
      const base::DictValue* d = item.GetIfDict();
      if (!d) continue;
      const std::string* url = d->FindString("url");
      auto ts = ReadExactInt64Field(*d, "deleted_at_ms");
      if (url && !url->empty() && ts) state.pending_deletes.push_back(SyncHistoryDelete{*url, *ts});
    }
  }
  return {S::kOk, std::move(state)};
}

bool WritePersistedStateBlocking(base::FilePath path, std::string payload) {
  if (path.empty() || payload.empty() || payload.size() > kMaxPersistedStateBytes) return false;
  base::FilePath dir = path.DirName();
  if (!dir.empty() && !base::CreateDirectory(dir)) return false;
  return base::ImportantFileWriter::WriteFileAtomically(path, std::move(payload));
}

void ReadMergeAndWriteStateBlocking(base::FilePath path,
                                    SyncHistoryPersistedState delta,
                                    int64_t now_ms) {
  HistoryStateReadResult on_disk = LoadPersistedStateBlocking(path);
  if (on_disk.status == HistoryStateReadResult::Status::kError) return;
  SyncHistoryPersistedState final_state =
      (on_disk.status == HistoryStateReadResult::Status::kOk)
          ? MergePersistedStateDelta(on_disk.state, delta, now_ms)
          : std::move(delta);
  WritePersistedStateBlocking(std::move(path), SerializePersistedState(final_state));
}

}  // namespace

HistoryExportSnapshot::HistoryExportSnapshot() = default;
HistoryExportSnapshot::HistoryExportSnapshot(HistoryExportSnapshot&&) = default;
HistoryExportSnapshot& HistoryExportSnapshot::operator=(HistoryExportSnapshot&&) = default;
HistoryExportSnapshot::~HistoryExportSnapshot() = default;
ZanSyncHistoryAdapter::PendingInboxBatch::PendingInboxBatch() = default;
ZanSyncHistoryAdapter::PendingInboxBatch::PendingInboxBatch(PendingInboxBatch&&) = default;
ZanSyncHistoryAdapter::PendingInboxBatch& ZanSyncHistoryAdapter::PendingInboxBatch::operator=(PendingInboxBatch&&) = default;
ZanSyncHistoryAdapter::PendingInboxBatch::~PendingInboxBatch() = default;

ZanSyncHistoryAdapter::ZanSyncHistoryAdapter(
    Profile* profile,
    base::RepeatingClosure on_browse_changed,
    base::FilePath state_path,
    scoped_refptr<base::SequencedTaskRunner> io_task_runner)
    : on_browse_changed_(std::move(on_browse_changed)) {
  if (!profile || profile->ShutdownStarted() ||
      !ShouldSyncBrowserContext(profile->IsOffTheRecord(),
                                profile->IsGuestSession(),
                                profile->IsSystemProfile())) {
    return;
  }
  history::HistoryService* service = HistoryServiceFactory::GetForProfile(
      profile, ServiceAccessType::EXPLICIT_ACCESS);
  if (!service) return;
  history_service_ = service;
  history_observation_.Observe(history_service_);

  state_path_ = state_path.empty()
                    ? profile->GetPath().AppendASCII(
                          "zan_sync_history_state.json")
                    : std::move(state_path);
  io_task_runner_ =
      io_task_runner
          ? std::move(io_task_runner)
          : base::ThreadPool::CreateSequencedTaskRunner(
                {base::MayBlock(), base::TaskPriority::BEST_EFFORT,
                 base::TaskShutdownBehavior::BLOCK_SHUTDOWN});
  io_task_runner_->PostTaskAndReplyWithResult(
      FROM_HERE, base::BindOnce(&LoadPersistedStateBlocking, state_path_),
      base::BindOnce(&ZanSyncHistoryAdapter::OnPersistedStateLoaded,
                     weak_factory_.GetWeakPtr()));
}

ZanSyncHistoryAdapter::~ZanSyncHistoryAdapter() {
  DetachHistoryService(/*invoke_pending_callbacks=*/false);
}

void ZanSyncHistoryAdapter::OnPersistedStateLoaded(
    HistoryStateReadResult loaded) {
  if (!IsActive()) return;
  if (loaded.status == HistoryStateReadResult::Status::kError) {
    state_load_failed_ = true;
    pending_inbox_batches_.clear();
    std::vector<base::OnceClosure> cbs = std::move(pending_seed_callbacks_);
    pending_seed_callbacks_.clear();
    for (base::OnceClosure& cb : cbs) {
      if (cb) std::move(cb).Run();
    }
    return;
  }
  state_loaded_ = true;
  const int64_t now_ms = base::Time::Now().InMillisecondsSinceUnixEpoch();
  if (loaded.status == HistoryStateReadResult::Status::kOk) {
    queue_.MergeImportedState(loaded.state, now_ms);
  }
  std::vector<PendingInboxBatch> pending = std::move(pending_inbox_batches_);
  pending_inbox_batches_.clear();
  for (const PendingInboxBatch& b : pending) ApplyInboxHistoryNow(b.visits, b.deletes, b.now_ms);
  if (persist_pending_after_load_) { persist_pending_after_load_ = false; SchedulePersistState(now_ms); }
  if (seed_requested_ && !seeded_ && !seed_in_flight_) StartSeedQuery();
  if (queue_.HasPendingChanges() && on_browse_changed_) on_browse_changed_.Run();
}

void ZanSyncHistoryAdapter::SeedRecentHistoryIfNeeded(
    base::OnceClosure on_ready) {
  if (!IsActive() || seeded_ || state_load_failed_) {
    if (on_ready) std::move(on_ready).Run();
    return;
  }
  if (on_ready) pending_seed_callbacks_.push_back(std::move(on_ready));
  seed_requested_ = true;
  if (!state_loaded_ || seed_in_flight_) return;
  StartSeedQuery();
}

void ZanSyncHistoryAdapter::StartSeedQuery() {
  if (!IsActive() || seeded_ || seed_in_flight_) return;
  seed_in_flight_ = true;
  history::QueryOptions options;
  options.SetRecentDayRange(kSyncHistorySeedDays);
  options.max_count = kSyncHistorySeedMaxCount;
  options.duplicate_policy = history::QueryOptions::REMOVE_ALL_DUPLICATES;
  options.policy_for_404_visits = history::VisitQuery404sPolicy::kExclude404s;

  history_service_->QueryHistory(
      std::u16string(), options,
      base::BindOnce(&ZanSyncHistoryAdapter::OnSeedQueryComplete,
                     weak_factory_.GetWeakPtr()),
      &task_tracker_);
}

HistoryExportSnapshot ZanSyncHistoryAdapter::BuildExportSnapshot(
    int64_t now_ms) {
  HistoryExportSnapshot snap;
  if (!IsActive() || !state_loaded_ || state_load_failed_) return snap;
  const SyncHistoryExportBatch batch = queue_.BuildExportBatch();
  if (batch.empty()) return snap;
  const int64_t fallback_ms = SanitizeHistoryTimestampMs(now_ms);
  snap.seq = batch.seq;
  for (const SyncHistoryVisit& v : batch.visits) {
    base::DictValue item;
    item.Set("url", v.url);
    item.Set("title", v.title);
    item.Set("visited_at_ms", static_cast<double>(v.visited_at_ms > 0 ? v.visited_at_ms : fallback_ms));
    item.Set("visit_id", v.visit_id);
    snap.history_visits.Append(std::move(item));
  }
  for (const SyncHistoryDelete& d : batch.deletes) {
    base::DictValue item;
    item.Set("url", d.url);
    item.Set("deleted_at_ms", static_cast<double>(d.deleted_at_ms > 0 ? d.deleted_at_ms : fallback_ms));
    snap.history_deletes.Append(std::move(item));
  }
  return snap;
}

void ZanSyncHistoryAdapter::AcknowledgeExport(uint64_t seq) {
  if (queue_.CommitExported(seq) && IsActive()) {
    SchedulePersistState(base::Time::Now().InMillisecondsSinceUnixEpoch());
  }
}

void ZanSyncHistoryAdapter::ApplyInboxHistory(const base::ListValue& visits,
                                              const base::ListValue& deletes) {
  if (!IsActive() || state_load_failed_) return;
  const int64_t now_ms = base::Time::Now().InMillisecondsSinceUnixEpoch();
  if (!state_loaded_) {
    PendingInboxBatch batch;
    batch.visits = visits.Clone();
    batch.deletes = deletes.Clone();
    batch.now_ms = now_ms;
    pending_inbox_batches_.push_back(std::move(batch));
    return;
  }
  ApplyInboxHistoryNow(visits, deletes, now_ms);
}

void ZanSyncHistoryAdapter::ApplyInboxHistoryNow(const base::ListValue& visits,
                                                 const base::ListValue& deletes,
                                                 int64_t now_ms) {
  if (!IsActive()) return;

  std::vector<SyncHistoryVisit> parsed_visits;
  parsed_visits.reserve(visits.size());
  for (const base::Value& val : visits) {
    const base::DictValue* d = val.GetIfDict();
    if (!d) continue;
    const std::string* raw_url = d->FindString("url");
    auto ts = ReadExactInt64Field(*d, "visited_at_ms");
    if (!raw_url || raw_url->empty() || !ts) continue;
    GURL gurl(*raw_url);
    if (!gurl.is_valid()) continue;
    SyncHistoryVisit v{gurl.spec(), {}, *ts, {}};
    if (const std::string* title = d->FindString("title")) v.title = *title;
    if (const std::string* vid = d->FindString("visit_id")) v.visit_id = *vid;
    parsed_visits.push_back(std::move(v));
  }
  std::vector<SyncHistoryDelete> parsed_deletes;
  parsed_deletes.reserve(deletes.size());
  for (const base::Value& val : deletes) {
    const base::DictValue* d = val.GetIfDict();
    if (!d) continue;
    const std::string* raw_url = d->FindString("url");
    auto ts = ReadExactInt64Field(*d, "deleted_at_ms");
    if (!raw_url || raw_url->empty() || !ts) continue;
    GURL gurl(*raw_url);
    if (gurl.is_valid()) parsed_deletes.push_back(SyncHistoryDelete{gurl.spec(), *ts});
  }

  const SyncHistoryInboxPlan plan =
      queue_.PlanInboxApply(parsed_visits, parsed_deletes, now_ms);
  if (plan.deletes_to_apply.empty() && plan.visits_to_add.empty()) return;

  // Group deletes by exact `deleted_at_ms` cutoff; commit cutoffs only when
  // `ExpireHistoryBetween` finishes on DB thread (`OnInboxDeletesExpired`).
  std::map<int64_t, std::pair<std::set<GURL>, std::vector<std::string>>>
      deletes_by_cutoff;
  for (const SyncHistoryDelete& del : plan.deletes_to_apply) {
    GURL gurl(del.url);
    if (!gurl.is_valid()) continue;
    auto& entry = deletes_by_cutoff[del.deleted_at_ms];
    if (entry.first.insert(std::move(gurl)).second) {
      entry.second.push_back(del.url);
    }
  }
  for (auto& [deleted_at_ms, group] : deletes_by_cutoff) {
    if (group.first.empty()) continue;
    const base::Time end_time =
        base::Time::FromMillisecondsSinceUnixEpoch(deleted_at_ms + 1);
    history_service_->ExpireHistoryBetween(
        group.first, std::nullopt, base::Time(), end_time,
        /*user_initiated=*/false,
        base::BindOnce(&ZanSyncHistoryAdapter::OnInboxDeletesExpired,
                       weak_factory_.GetWeakPtr(), deleted_at_ms,
                       std::move(group.second)),
        &task_tracker_);
  }

  for (const SyncHistoryVisit& v : plan.visits_to_add) {
    GURL gurl(v.url);
    if (!gurl.is_valid()) continue;

    history::HistoryAddPageArgs args;
    args.url = std::move(gurl);
    args.time = v.visited_at_ms > 0
                    ? base::Time::FromMillisecondsSinceUnixEpoch(v.visited_at_ms)
                    : base::Time::Now();
    args.hidden = false;
    args.visit_source = history::SOURCE_SYNCED;
    if (!v.title.empty()) args.title = base::UTF8ToUTF16(v.title);
    history_service_->AddPage(std::move(args));
  }

  if (!plan.visits_to_add.empty()) SchedulePersistState(now_ms);
}

void ZanSyncHistoryAdapter::OnInboxDeletesExpired(
    int64_t deleted_at_ms,
    std::vector<std::string> urls) {
  if (!IsActive()) return;
  if (queue_.CommitAppliedDeleteCutoffs(urls, deleted_at_ms)) {
    SchedulePersistState(base::Time::Now().InMillisecondsSinceUnixEpoch());
  }
}

void ZanSyncHistoryAdapter::OnURLVisited(
    history::HistoryService* history_service,
    const history::VisitedURLInfo& visited_url_info) {
  if (!history_service_ || history_service != history_service_) return;
  if (visited_url_info.visit_row.source == history::SOURCE_SYNCED) return;
  if (visited_url_info.url_row.hidden() ||
      visited_url_info.response_code_category ==
          history::VisitResponseCodeCategory::k404) {
    return;
  }
  const GURL& gurl = visited_url_info.url_row.url();
  if (!gurl.is_valid()) return;

  base::Time visit_time = visited_url_info.visit_row.visit_time;
  if (visit_time.is_null()) visit_time = visited_url_info.url_row.last_visit();
  if (visit_time.is_null()) visit_time = base::Time::Now();

  const int64_t ts_ms = visit_time.InMillisecondsSinceUnixEpoch();
  const std::string title = base::UTF16ToUTF8(visited_url_info.url_row.title());

  if (queue_.RecordLocalVisit(gurl.spec(), title, ts_ms)) {
    SchedulePersistState(base::Time::Now().InMillisecondsSinceUnixEpoch());
    if (on_browse_changed_) on_browse_changed_.Run();
  }
}

void ZanSyncHistoryAdapter::OnHistoryDeletions(
    history::HistoryService* history_service,
    const history::DeletionInfo& deletion_info) {
  if (!history_service_ || history_service != history_service_) return;
  if (deletion_info.is_from_expiration()) return;

  const int64_t now_ms = base::Time::Now().InMillisecondsSinceUnixEpoch();
  if (deletion_info.IsAllHistory()) {
    queue_.RecordClearAllHistory(now_ms);
    SchedulePersistState(now_ms);
    return;
  }

  bool any_recorded = false;
  for (const history::URLRow& row : deletion_info.deleted_rows()) {
    if (!row.url().is_valid()) continue;
    if (queue_.RecordLocalDelete(row.url().spec(), now_ms)) any_recorded = true;
  }
  if (any_recorded) {
    SchedulePersistState(now_ms);
    if (on_browse_changed_) on_browse_changed_.Run();
  }
}

void ZanSyncHistoryAdapter::HistoryServiceBeingDeleted(
    history::HistoryService* history_service) {
  if (history_service != history_service_) return;
  DetachHistoryService(/*invoke_pending_callbacks=*/true);
}

void ZanSyncHistoryAdapter::OnSeedQueryComplete(history::QueryResults results) {
  seed_in_flight_ = false;
  seeded_ = true;

  if (IsActive()) {
    for (const history::URLResult& r : results) {
      if (!r.url().is_valid() || r.hidden()) continue;
      const int64_t ts_ms = r.last_visit().is_null()
                                ? base::Time::Now().InMillisecondsSinceUnixEpoch()
                                : r.last_visit().InMillisecondsSinceUnixEpoch();
      queue_.RecordLocalVisit(r.url().spec(), base::UTF16ToUTF8(r.title()),
                              ts_ms, /*explicit_visit_id=*/{}, /*is_seed=*/true);
    }
  }

  std::vector<base::OnceClosure> callbacks = std::move(pending_seed_callbacks_);
  pending_seed_callbacks_.clear();
  for (base::OnceClosure& cb : callbacks) {
    if (cb) std::move(cb).Run();
  }
}

void ZanSyncHistoryAdapter::SchedulePersistState(int64_t now_ms) {
  if (state_load_failed_ || !io_task_runner_ || state_path_.empty()) return;
  if (!state_loaded_) { persist_pending_after_load_ = true; return; }
  if (persist_in_flight_) { persist_dirty_ = true; return; }
  std::string payload = SerializePersistedState(queue_.ExportState(now_ms));
  if (payload.empty()) return;
  persist_in_flight_ = true;
  persist_dirty_ = false;
  io_task_runner_->PostTaskAndReplyWithResult(
      FROM_HERE, base::BindOnce(&WritePersistedStateBlocking, state_path_, std::move(payload)),
      base::BindOnce(&ZanSyncHistoryAdapter::OnPersistStateDone, weak_factory_.GetWeakPtr()));
}

void ZanSyncHistoryAdapter::OnPersistStateDone(bool ok) {
  persist_in_flight_ = false;
  if (!ok) {
    persist_dirty_ = true;
    const int delay_sec = SyncHistoryPersistRetryDelaySec(persist_retry_count_);
    if (IsActive() && delay_sec > 0) {
      ++persist_retry_count_;
      persist_retry_timer_.Start(
          FROM_HERE, base::Seconds(delay_sec),
          base::BindOnce(&ZanSyncHistoryAdapter::OnPersistRetryTimer,
                         weak_factory_.GetWeakPtr()));
    }
    return;
  }
  persist_retry_count_ = 0;
  persist_retry_timer_.Stop();
  if (persist_dirty_ && IsActive()) {
    SchedulePersistState(base::Time::Now().InMillisecondsSinceUnixEpoch());
  }
}

void ZanSyncHistoryAdapter::OnPersistRetryTimer() {
  if (!IsActive() || !persist_dirty_ || persist_in_flight_) return;
  SchedulePersistState(base::Time::Now().InMillisecondsSinceUnixEpoch());
}

void ZanSyncHistoryAdapter::DetachHistoryService(bool invoke_pending_callbacks) {
  persist_retry_timer_.Stop();
  if (!state_load_failed_ && io_task_runner_ && !state_path_.empty() &&
      (persist_dirty_ || persist_pending_after_load_)) {
    const int64_t now_ms = base::Time::Now().InMillisecondsSinceUnixEpoch();
    SyncHistoryPersistedState snap = queue_.ExportState(now_ms);
    persist_dirty_ = false;
    persist_pending_after_load_ = false;
    io_task_runner_->PostTask(
        FROM_HERE,
        state_loaded_
            ? base::BindOnce(base::IgnoreResult(&WritePersistedStateBlocking),
                             state_path_, SerializePersistedState(snap))
            : base::BindOnce(&ReadMergeAndWriteStateBlocking, state_path_,
                             std::move(snap), now_ms));
  }
  task_tracker_.TryCancelAll();
  history_observation_.Reset();
  history_service_ = nullptr;
  seed_in_flight_ = false;
  pending_inbox_batches_.clear();
  weak_factory_.InvalidateWeakPtrs();
  std::vector<base::OnceClosure> callbacks = std::move(pending_seed_callbacks_);
  pending_seed_callbacks_.clear();
  if (invoke_pending_callbacks) {
    for (base::OnceClosure& cb : callbacks) { if (cb) std::move(cb).Run(); }
  }
}

}  // namespace zan
