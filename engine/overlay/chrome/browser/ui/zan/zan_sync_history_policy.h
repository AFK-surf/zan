#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SYNC_HISTORY_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SYNC_HISTORY_POLICY_H_

// Pure C++20 policy header for Zan optional Google Drive history sync.
// Zero Chromium/OS headers; clean under `-Wunsafe-buffer-usage -Werror`,
// ASan/UBSan, and Chromium clang-style.
// Wire format (`sync/pion/core/src/schema.pion`):
//   HistoryVisit:  { url, title, visited_at_ms, visit_id }
//   HistoryDelete: { url, deleted_at_ms }
// Deletion semantics: `sync/pion/core` uses per-URL tombstones (no global
// clear-all), so Chromium `IsAllHistory()` advances a persistent local
// `local_clear_before_ms` watermark; `deleted_rows` follows Chromium semantics
// (fully deleted URLs); remote deletes apply exact `[0, deleted_at_ms + 1ms)`
// and commit their cutoff only after DB expiration succeeds.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_sync_policy.h"

namespace zan {

inline constexpr size_t kSyncHistoryMaxUrlBytes = 2048;
inline constexpr size_t kSyncHistoryMaxTitleBytes = 512;
inline constexpr size_t kSyncHistoryDefaultBatchLimit = 500;
inline constexpr size_t kSyncHistoryMaxBufferedVisits = 2000;
inline constexpr size_t kSyncHistoryMaxPendingDeletes = 8000;
inline constexpr size_t kSyncHistoryMaxAppliedVisitIds = 100000;
inline constexpr size_t kSyncHistoryMaxDeleteCutoffs = 100000;
inline constexpr size_t kSyncHistoryMaxPersistedStateBytes = 64 * 1024 * 1024;
inline constexpr int kSyncHistoryMaxPersistRetries = 3;
inline constexpr int64_t kSyncHistoryRetentionMs = 90LL * 24 * 60 * 60 * 1000;
inline constexpr int kSyncHistorySeedDays = 90;
inline constexpr int kSyncHistorySeedMaxCount = 2000;
inline constexpr int64_t kSyncHistoryMaxExactJsonInt = 9007199254740991LL;

inline int SyncHistoryPersistRetryDelaySec(int attempt) {
  if (attempt == 0) return 2;
  if (attempt == 1) return 5;
  if (attempt == 2) return 15;
  return 0;
}

struct SyncHistoryVisit { std::string url, title; int64_t visited_at_ms = 0; std::string visit_id; };
struct SyncHistoryDelete { std::string url; int64_t deleted_at_ms = 0; };
struct SyncHistoryExportBatch {
  uint64_t seq = 0;
  std::vector<SyncHistoryVisit> visits;
  std::vector<SyncHistoryDelete> deletes;
  bool empty() const { return visits.empty() && deletes.empty(); }
};
struct SyncHistoryInboxPlan {
  std::vector<SyncHistoryVisit> visits_to_add;
  std::vector<SyncHistoryDelete> deletes_to_apply;
};
struct SyncHistoryPersistedState {
  int64_t local_clear_before_ms = 0;
  std::vector<std::pair<std::string, int64_t>> applied_visit_ids;
  std::vector<std::pair<std::string, int64_t>> applied_delete_cutoffs;
  std::vector<SyncHistoryVisit> pending_visits;
  std::vector<SyncHistoryDelete> pending_deletes;
};

namespace sync_history_detail {

inline std::string TruncateValidUtf8(std::string_view s, size_t max_bytes) {
  if (!sync_policy_detail::IsValidUtf8(s)) return {};
  if (s.size() <= max_bytes) return std::string(s);
  size_t end = max_bytes;
  while (end > 0 && (static_cast<unsigned char>(s[end]) & 0xC0u) == 0x80u) --end;
  return std::string(s.substr(0, end));
}

inline uint64_t Fnv1a64Bytes(uint64_t seed, std::string_view s) {
  uint64_t h = seed;
  constexpr uint64_t kPrime = 1099511628211ULL;
  for (char ch : s) { h ^= static_cast<unsigned char>(ch); h *= kPrime; }
  return h;
}

inline uint64_t Fnv1a64WithSeed(uint64_t seed, std::string_view url, int64_t visited_at_ms) {
  constexpr uint64_t kPrime = 1099511628211ULL;
  uint64_t h = Fnv1a64Bytes(seed, url);
  h ^= 0xFFu;
  h *= kPrime;
  uint64_t ts = static_cast<uint64_t>(visited_at_ms);
  for (int i = 0; i < 8; ++i) { h ^= (ts & 0xFFu); h *= kPrime; ts >>= 8; }
  return h;
}

inline std::string Hex16(uint64_t v) {
  static constexpr std::string_view kHex = "0123456789abcdef";
  std::string out(16, '0');
  for (int i = 15; i >= 0; --i) { out[static_cast<size_t>(i)] = kHex[v & 0xFu]; v >>= 4; }
  return out;
}

inline bool IsHex16(std::string_view s) {
  if (s.size() != 16) return false;
  for (char ch : s) {
    if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) return false;
  }
  return true;
}

inline int64_t RetentionCutoffMs(int64_t now_ms) {
  return now_ms <= kSyncHistoryRetentionMs ? 0 : (now_ms - kSyncHistoryRetentionMs);
}

inline void PruneTimestampMap(std::map<std::string, int64_t>& table,
                              int64_t cutoff_ms,
                              size_t max_entries) {
  if (cutoff_ms > 0) {
    for (auto it = table.begin(); it != table.end();) {
      it = (it->second < cutoff_ms) ? table.erase(it) : std::next(it);
    }
  }
  if (table.size() <= max_entries) return;
  std::vector<std::pair<int64_t, std::string>> order;
  order.reserve(table.size());
  for (const auto& kv : table) order.emplace_back(kv.second, kv.first);
  const size_t excess = table.size() - max_entries;
  std::nth_element(order.begin(), order.begin() + static_cast<ptrdiff_t>(excess), order.end());
  for (size_t i = 0; i < excess; ++i) table.erase(order[i].second);
}

}  // namespace sync_history_detail

inline int64_t SanitizeHistoryTimestampMs(int64_t ts_ms) {
  if (ts_ms <= 0) return 0;
  return ts_ms > kSyncHistoryMaxExactJsonInt ? kSyncHistoryMaxExactJsonInt : ts_ms;
}

// Rejects overlong URLs whole (`std::nullopt`) — never truncates into a prefix.
inline std::optional<std::string> SanitizeHistoryUrl(std::string_view raw_url) {
  if (raw_url.size() > kSyncHistoryMaxUrlBytes) return std::nullopt;
  if (!ShouldSyncUrl(raw_url) || !sync_policy_detail::IsValidUtf8(raw_url)) {
    return std::nullopt;
  }
  return std::string(raw_url);
}

inline std::string SanitizeHistoryTitle(std::string_view raw_title) {
  if (!sync_policy_detail::IsValidUtf8(raw_title)) return {};
  std::string cleaned;
  cleaned.reserve(raw_title.size() < kSyncHistoryMaxTitleBytes ? raw_title.size() : kSyncHistoryMaxTitleBytes);
  for (char ch : raw_title) { if (ch != '\0') cleaned.push_back(ch); }
  return sync_history_detail::TruncateValidUtf8(cleaned, kSyncHistoryMaxTitleBytes);
}

inline std::string MakeDeterministicVisitId(std::string_view url, int64_t visited_at_ms) {
  const int64_t ts = SanitizeHistoryTimestampMs(visited_at_ms);
  const uint64_t h1 = sync_history_detail::Fnv1a64WithSeed(14695981039346656037ULL, url, ts);
  const uint64_t h2 = sync_history_detail::Fnv1a64WithSeed(0x9e3779b97f4a7c15ULL, url, ts);
  return "v1-" + sync_history_detail::Hex16(h1) + sync_history_detail::Hex16(h2);
}

// Compact 16-hex (64-bit) key used for persisted dedup/cutoff maps.
inline std::string CompactHistoryHash(std::string_view key) {
  return sync_history_detail::Hex16(
      sync_history_detail::Fnv1a64Bytes(14695981039346656037ULL, key));
}

// Exact parity with `sync/pion/core/src/schema.pion` `history_visit_key`.
inline std::string HistoryVisitDedupKey(const SyncHistoryVisit& v) {
  if (!v.visit_id.empty()) return "id:" + v.visit_id;
  return "uv:" + v.url + "|" + std::to_string(v.visited_at_ms);
}

// Exact parity with `sync/pion/core/src/schema.pion` `history_delete_key`.
inline std::string HistoryDeleteDedupKey(const SyncHistoryDelete& d) {
  return d.url + "|" + std::to_string(d.deleted_at_ms);
}

// Templated to stay header-only with 0 Chromium clang-style warnings.
template <typename Tag = void>
class SyncHistoryQueueT {
 public:
  explicit SyncHistoryQueueT(
      size_t max_buffered_visits = kSyncHistoryMaxBufferedVisits,
      size_t max_pending_deletes = kSyncHistoryMaxPendingDeletes,
      size_t max_applied_visit_ids = kSyncHistoryMaxAppliedVisitIds,
      size_t max_delete_cutoffs = kSyncHistoryMaxDeleteCutoffs)
      : max_buffered_visits_(max_buffered_visits > 0 ? max_buffered_visits : 1),
        max_pending_deletes_(max_pending_deletes > 0 ? max_pending_deletes : 1),
        max_applied_visit_ids_(max_applied_visit_ids > 0 ? max_applied_visit_ids : 1),
        max_delete_cutoffs_(max_delete_cutoffs > 0 ? max_delete_cutoffs : 1) {}

  // Queues a local visit without marking it in `applied_visit_ids_` until
  // `CommitExported(seq)` confirms export, so un-ACKed visits are recoverable
  // via seed rescan after restart.
  bool RecordLocalVisit(std::string_view raw_url,
                        std::string_view raw_title,
                        int64_t visited_at_ms,
                        std::string_view explicit_visit_id = {},
                        bool is_seed = false) {
    if (is_seed && pending_visits_.size() >= max_buffered_visits_) return false;
    std::optional<std::string> url = SanitizeHistoryUrl(raw_url);
    if (!url) return false;
    const int64_t ts = SanitizeHistoryTimestampMs(visited_at_ms);

    if (local_clear_before_ms_ > 0 && ts <= local_clear_before_ms_) return false;
    const std::string url_hash = CompactHistoryHash(*url);
    if (MaxKnownDeleteCutoff(url_hash) >= ts) return false;

    SyncHistoryVisit visit;
    visit.url = std::move(*url);
    visit.title = SanitizeHistoryTitle(raw_title);
    visit.visited_at_ms = ts;
    if (!explicit_visit_id.empty() && sync_policy_detail::IsValidUtf8(explicit_visit_id)) {
      visit.visit_id = std::string(explicit_visit_id);
    } else {
      visit.visit_id = MakeDeterministicVisitId(visit.url, visit.visited_at_ms);
    }

    const std::string key_hash = CompactHistoryHash(HistoryVisitDedupKey(visit));
    const std::string det_hash = CompactHistoryHash(
        "id:" + MakeDeterministicVisitId(visit.url, visit.visited_at_ms));
    if (applied_visit_ids_.contains(key_hash) || applied_visit_ids_.contains(det_hash) ||
        pending_visit_hashes_.contains(key_hash)) {
      return false;
    }

    pending_visit_hashes_.insert(key_hash);
    pending_visits_.push_back(QueuedVisit{++item_seq_, key_hash, std::move(visit)});
    while (pending_visits_.size() > max_buffered_visits_) {
      pending_visit_hashes_.erase(pending_visits_.front().key_hash);
      pending_visits_.pop_front();
    }
    return true;
  }

  // Returns true whenever state changed (cutoff advanced, pending visit purged,
  // or pending delete enqueued/updated) so callers always persist and wake sync.
  bool RecordLocalDelete(std::string_view raw_url, int64_t deleted_at_ms) {
    std::optional<std::string> url = SanitizeHistoryUrl(raw_url);
    if (!url) return false;
    const int64_t ts = SanitizeHistoryTimestampMs(deleted_at_ms);
    const std::string url_hash = CompactHistoryHash(*url);

    const bool cutoff_changed = RememberDeleteCutoffHash(url_hash, ts);
    const bool purged_visits = PurgePendingVisitsForUrlHash(url_hash, ts);

    for (auto it = pending_deletes_.begin(); it != pending_deletes_.end(); ++it) {
      if (it->del.url == *url) {
        if (ts > it->del.deleted_at_ms) {
          it->del.deleted_at_ms = ts;
          it->seq = ++item_seq_;
          QueuedDelete updated = std::move(*it);
          pending_deletes_.erase(it);
          pending_deletes_.push_back(std::move(updated));
          return true;
        }
        return cutoff_changed || purged_visits;
      }
    }

    if (pending_deletes_.size() >= max_pending_deletes_) {
      return cutoff_changed || purged_visits;
    }
    pending_deletes_.push_back(QueuedDelete{++item_seq_, SyncHistoryDelete{std::move(*url), ts}});
    return true;
  }

  void RecordClearAllHistory(int64_t cleared_at_ms) {
    const int64_t ts = SanitizeHistoryTimestampMs(cleared_at_ms);
    if (ts > local_clear_before_ms_) local_clear_before_ms_ = ts;
    pending_visits_.clear();
    pending_visit_hashes_.clear();
  }

  SyncHistoryExportBatch BuildExportBatch(
      size_t max_visits = kSyncHistoryDefaultBatchLimit,
      size_t max_deletes = kSyncHistoryDefaultBatchLimit) {
    SyncHistoryExportBatch batch;
    if (pending_visits_.empty() && pending_deletes_.empty()) return batch;
    uint64_t visits_wm = 0, deletes_wm = 0;
    const size_t v_count = pending_visits_.size() < max_visits ? pending_visits_.size() : max_visits;
    batch.visits.reserve(v_count);
    for (size_t i = 0; i < v_count; ++i) {
      batch.visits.push_back(pending_visits_[i].visit);
      visits_wm = pending_visits_[i].seq;
    }
    const size_t d_count = pending_deletes_.size() < max_deletes ? pending_deletes_.size() : max_deletes;
    batch.deletes.reserve(d_count);
    for (size_t i = 0; i < d_count; ++i) {
      batch.deletes.push_back(pending_deletes_[i].del);
      deletes_wm = pending_deletes_[i].seq;
    }
    if (batch.empty()) return batch;
    batch.seq = ++export_seq_;
    in_flight_watermarks_[batch.seq] = ExportWatermark{visits_wm, deletes_wm};
    while (in_flight_watermarks_.size() > 64) in_flight_watermarks_.erase(in_flight_watermarks_.begin());
    return batch;
  }

  bool CommitExported(uint64_t watermark_seq) {
    if (watermark_seq == 0) return false;
    auto it = in_flight_watermarks_.find(watermark_seq);
    if (it == in_flight_watermarks_.end()) return false;
    const ExportWatermark wm = it->second;
    in_flight_watermarks_.erase(in_flight_watermarks_.begin(), std::next(it));
    bool changed = false;
    while (!pending_visits_.empty() && pending_visits_.front().seq <= wm.visits_item_seq) {
      const QueuedVisit& qv = pending_visits_.front();
      RememberAppliedVisit(qv.visit);
      pending_visit_hashes_.erase(qv.key_hash);
      pending_visits_.pop_front();
      changed = true;
    }
    while (!pending_deletes_.empty() && pending_deletes_.front().seq <= wm.deletes_item_seq) {
      pending_deletes_.pop_front();
      changed = true;
    }
    if (changed && applied_visit_ids_.size() > max_applied_visit_ids_) {
      sync_history_detail::PruneTimestampMap(applied_visit_ids_, 0, max_applied_visit_ids_);
    }
    return changed;
  }

  SyncHistoryInboxPlan PlanInboxApply(
      const std::vector<SyncHistoryVisit>& inbox_visits,
      const std::vector<SyncHistoryDelete>& inbox_deletes,
      int64_t now_ms) {
    SyncHistoryInboxPlan plan;
    const int64_t rc = sync_history_detail::RetentionCutoffMs(SanitizeHistoryTimestampMs(now_ms));
    sync_history_detail::PruneTimestampMap(applied_visit_ids_, rc, max_applied_visit_ids_);
    sync_history_detail::PruneTimestampMap(applied_delete_cutoffs_, rc, max_delete_cutoffs_);
    sync_history_detail::PruneTimestampMap(in_flight_delete_cutoffs_, rc, max_delete_cutoffs_);

    std::map<std::string, int64_t> remote_del_max;
    for (const SyncHistoryDelete& raw_del : inbox_deletes) {
      std::optional<std::string> url = SanitizeHistoryUrl(raw_del.url);
      if (!url) continue;
      const int64_t ts = SanitizeHistoryTimestampMs(raw_del.deleted_at_ms);
      auto it = remote_del_max.find(*url);
      if (it == remote_del_max.end() || ts > it->second) remote_del_max[*url] = ts;
    }
    std::map<std::string, int64_t> effective_del_max = applied_delete_cutoffs_;
    for (const auto& kv : in_flight_delete_cutoffs_) {
      auto it = effective_del_max.find(kv.first);
      if (it == effective_del_max.end() || kv.second > it->second) effective_del_max[kv.first] = kv.second;
    }
    for (const auto& kv : remote_del_max) {
      const std::string url_hash = CompactHistoryHash(kv.first);
      auto it_eff = effective_del_max.find(url_hash);
      if (it_eff == effective_del_max.end() || kv.second > it_eff->second) effective_del_max[url_hash] = kv.second;
      if (rc > 0 && kv.second < rc) continue;
      if (kv.second > MaxKnownDeleteCutoff(url_hash)) {
        in_flight_delete_cutoffs_[url_hash] = kv.second;
        PurgePendingVisitsForUrlHash(url_hash, kv.second);
        plan.deletes_to_apply.push_back(SyncHistoryDelete{kv.first, kv.second});
      }
    }
    std::set<std::string> batch_seen;
    for (const SyncHistoryVisit& raw_visit : inbox_visits) {
      std::optional<std::string> url = SanitizeHistoryUrl(raw_visit.url);
      if (!url) continue;
      const int64_t ts = SanitizeHistoryTimestampMs(raw_visit.visited_at_ms);
      if ((rc > 0 && ts < rc) || (local_clear_before_ms_ > 0 && ts <= local_clear_before_ms_)) continue;
      if (auto it_del = effective_del_max.find(CompactHistoryHash(*url));
          it_del != effective_del_max.end() && it_del->second >= ts) continue;
      SyncHistoryVisit clean{std::move(*url), SanitizeHistoryTitle(raw_visit.title), ts, {}};
      clean.visit_id = (!raw_visit.visit_id.empty() && sync_policy_detail::IsValidUtf8(raw_visit.visit_id))
                           ? raw_visit.visit_id
                           : MakeDeterministicVisitId(clean.url, clean.visited_at_ms);
      const std::string key_hash = CompactHistoryHash(HistoryVisitDedupKey(clean));
      const std::string det_hash = CompactHistoryHash("id:" + MakeDeterministicVisitId(clean.url, clean.visited_at_ms));
      if (applied_visit_ids_.contains(key_hash) || pending_visit_hashes_.contains(key_hash) ||
          pending_visit_hashes_.contains(det_hash) || !batch_seen.insert(key_hash).second) continue;
      RememberAppliedVisit(clean);
      plan.visits_to_add.push_back(std::move(clean));
    }
    if (applied_visit_ids_.size() > max_applied_visit_ids_) {
      sync_history_detail::PruneTimestampMap(applied_visit_ids_, rc, max_applied_visit_ids_);
    }
    std::stable_sort(plan.visits_to_add.begin(), plan.visits_to_add.end(),
                     [](const SyncHistoryVisit& a, const SyncHistoryVisit& b) {
                       return a.visited_at_ms != b.visited_at_ms ? a.visited_at_ms < b.visited_at_ms : a.visit_id < b.visit_id;
                     });
    return plan;
  }

  // Commits remote delete cutoffs after `ExpireHistoryBetween` finishes on DB.
  bool CommitAppliedDeleteCutoffs(const std::vector<std::string>& urls, int64_t deleted_at_ms) {
    const int64_t ts = SanitizeHistoryTimestampMs(deleted_at_ms);
    bool advanced = false;
    for (const std::string& raw_url : urls) {
      std::optional<std::string> url = SanitizeHistoryUrl(raw_url);
      if (!url) continue;
      const std::string url_hash = CompactHistoryHash(*url);
      auto it_if = in_flight_delete_cutoffs_.find(url_hash);
      if (it_if != in_flight_delete_cutoffs_.end() && it_if->second <= ts) {
        in_flight_delete_cutoffs_.erase(it_if);
      }
      auto it = applied_delete_cutoffs_.find(url_hash);
      if (it == applied_delete_cutoffs_.end() || ts > it->second) {
        RememberDeleteCutoffHash(url_hash, ts);
        advanced = true;
      }
    }
    return advanced;
  }

  SyncHistoryPersistedState ExportState(int64_t now_ms) const {
    const int64_t rc = sync_history_detail::RetentionCutoffMs(SanitizeHistoryTimestampMs(now_ms));
    SyncHistoryPersistedState out;
    out.local_clear_before_ms = local_clear_before_ms_;
    for (const auto& kv : applied_visit_ids_) {
      if (rc == 0 || kv.second >= rc) out.applied_visit_ids.emplace_back(kv.first, kv.second);
    }
    for (const auto& kv : applied_delete_cutoffs_) {
      if (rc == 0 || kv.second >= rc) out.applied_delete_cutoffs.emplace_back(kv.first, kv.second);
    }
    out.pending_visits.reserve(pending_visits_.size());
    for (const QueuedVisit& qv : pending_visits_) out.pending_visits.push_back(qv.visit);
    out.pending_deletes.reserve(pending_deletes_.size());
    for (const QueuedDelete& qd : pending_deletes_) out.pending_deletes.push_back(qd.del);
    return out;
  }

  void MergeImportedState(const SyncHistoryPersistedState& state, int64_t now_ms) {
    const int64_t rc = sync_history_detail::RetentionCutoffMs(SanitizeHistoryTimestampMs(now_ms));
    const int64_t loaded_clear = SanitizeHistoryTimestampMs(state.local_clear_before_ms);
    if (loaded_clear > local_clear_before_ms_) {
      local_clear_before_ms_ = loaded_clear;
      std::deque<QueuedVisit> kept;
      pending_visit_hashes_.clear();
      for (QueuedVisit& qv : pending_visits_) {
        if (qv.visit.visited_at_ms > local_clear_before_ms_) {
          pending_visit_hashes_.insert(qv.key_hash);
          kept.push_back(std::move(qv));
        }
      }
      pending_visits_ = std::move(kept);
    }
    for (const auto& kv : state.applied_visit_ids) {
      if (!sync_history_detail::IsHex16(kv.first)) continue;
      const int64_t ts = SanitizeHistoryTimestampMs(kv.second);
      if (rc > 0 && ts < rc) continue;
      auto it = applied_visit_ids_.find(kv.first);
      if (it == applied_visit_ids_.end() || ts > it->second) applied_visit_ids_[kv.first] = ts;
    }
    for (const auto& kv : state.applied_delete_cutoffs) {
      if (!sync_history_detail::IsHex16(kv.first)) continue;
      const int64_t ts = SanitizeHistoryTimestampMs(kv.second);
      if (rc > 0 && ts < rc) continue;
      RememberDeleteCutoffHash(kv.first, ts);
      PurgePendingVisitsForUrlHash(kv.first, ts);
    }
    for (const SyncHistoryDelete& del : state.pending_deletes) RecordLocalDelete(del.url, del.deleted_at_ms);
    for (const SyncHistoryVisit& v : state.pending_visits) {
      if (rc == 0 || v.visited_at_ms >= rc) RecordLocalVisit(v.url, v.title, v.visited_at_ms, v.visit_id);
    }
    sync_history_detail::PruneTimestampMap(applied_visit_ids_, rc, max_applied_visit_ids_);
    sync_history_detail::PruneTimestampMap(applied_delete_cutoffs_, rc, max_delete_cutoffs_);
  }

  bool HasPendingChanges() const { return !pending_visits_.empty() || !pending_deletes_.empty(); }
  size_t PendingVisitCount() const { return pending_visits_.size(); }
  size_t PendingDeleteCount() const { return pending_deletes_.size(); }
  size_t AppliedVisitKeyCount() const { return applied_visit_ids_.size(); }
  size_t AppliedDeleteCutoffCount() const { return applied_delete_cutoffs_.size(); }
  int64_t LocalClearBeforeMs() const { return local_clear_before_ms_; }

 private:
  struct QueuedVisit { uint64_t seq = 0; std::string key_hash; SyncHistoryVisit visit; };
  struct QueuedDelete { uint64_t seq = 0; SyncHistoryDelete del; };
  struct ExportWatermark { uint64_t visits_item_seq = 0, deletes_item_seq = 0; };

  int64_t MaxKnownDeleteCutoff(const std::string& url_hash) const {
    int64_t best = 0;
    if (auto it = applied_delete_cutoffs_.find(url_hash); it != applied_delete_cutoffs_.end()) best = it->second;
    if (auto it = in_flight_delete_cutoffs_.find(url_hash);
        it != in_flight_delete_cutoffs_.end() && it->second > best) best = it->second;
    return best;
  }

  void RememberAppliedVisit(const SyncHistoryVisit& v) {
    auto put = [&](const std::string& h) {
      auto it = applied_visit_ids_.find(h);
      if (it == applied_visit_ids_.end() || v.visited_at_ms > it->second) applied_visit_ids_[h] = v.visited_at_ms;
    };
    put(CompactHistoryHash(HistoryVisitDedupKey(v)));
    put(CompactHistoryHash("id:" + MakeDeterministicVisitId(v.url, v.visited_at_ms)));
  }

  bool RememberDeleteCutoffHash(const std::string& url_hash, int64_t ts) {
    auto it = applied_delete_cutoffs_.find(url_hash);
    if (it != applied_delete_cutoffs_.end()) {
      if (ts > it->second) { it->second = ts; return true; }
      return false;
    }
    applied_delete_cutoffs_.emplace(url_hash, ts);
    if (applied_delete_cutoffs_.size() > max_delete_cutoffs_) {
      sync_history_detail::PruneTimestampMap(applied_delete_cutoffs_, 0, max_delete_cutoffs_);
    }
    return true;
  }

  bool PurgePendingVisitsForUrlHash(std::string_view url_hash, int64_t deleted_at_ms) {
    std::deque<QueuedVisit> kept;
    pending_visit_hashes_.clear();
    bool purged = false;
    for (QueuedVisit& qv : pending_visits_) {
      if (CompactHistoryHash(qv.visit.url) == url_hash &&
          qv.visit.visited_at_ms <= deleted_at_ms) {
        purged = true;
        continue;
      }
      pending_visit_hashes_.insert(qv.key_hash);
      kept.push_back(std::move(qv));
    }
    pending_visits_ = std::move(kept);
    return purged;
  }

  const size_t max_buffered_visits_;
  const size_t max_pending_deletes_;
  const size_t max_applied_visit_ids_;
  const size_t max_delete_cutoffs_;
  uint64_t item_seq_ = 0;
  uint64_t export_seq_ = 0;
  int64_t local_clear_before_ms_ = 0;

  std::deque<QueuedVisit> pending_visits_;
  std::set<std::string> pending_visit_hashes_;
  std::deque<QueuedDelete> pending_deletes_;
  std::map<uint64_t, ExportWatermark> in_flight_watermarks_;

  std::map<std::string, int64_t> applied_visit_ids_;
  std::map<std::string, int64_t> applied_delete_cutoffs_;
  std::map<std::string, int64_t> in_flight_delete_cutoffs_;
};

using SyncHistoryQueue = SyncHistoryQueueT<>;

// Lossless shutdown merge: folds an on-disk state and an in-memory delta
// recorded before startup load completed.
inline SyncHistoryPersistedState MergePersistedStateDelta(
    const SyncHistoryPersistedState& on_disk,
    const SyncHistoryPersistedState& in_memory_delta,
    int64_t now_ms) {
  SyncHistoryQueue merged;
  merged.MergeImportedState(on_disk, now_ms);
  merged.MergeImportedState(in_memory_delta, now_ms);
  return merged.ExportState(now_ms);
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SYNC_HISTORY_POLICY_H_
