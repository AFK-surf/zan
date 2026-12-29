#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SYNC_BOOKMARKS_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SYNC_BOOKMARKS_POLICY_H_

// Pure C++20 policy header for Zan Bookmarks sync adapter (PDR-012 / v0.6.7).
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>
#include "chrome/browser/ui/zan/zan_sync_policy.h"

namespace zan {

enum class BookmarkRootKind { kBookmarkBar, kOther, kMobile };
inline constexpr std::string_view kBookmarkRootBarId = "bookmark_bar",
    kBookmarkRootOtherId = "other", kBookmarkRootMobileId = "mobile";
inline constexpr size_t kMaxBookmarkEntryIdLength = 256, kMaxBookmarkUrlBytes = 8192;
inline constexpr int kMaxBookmarkTreeDepth = 64;

inline std::string_view BookmarkRootIdFromKind(BookmarkRootKind k) {
  return k == BookmarkRootKind::kBookmarkBar
             ? kBookmarkRootBarId
             : (k == BookmarkRootKind::kMobile ? kBookmarkRootMobileId : kBookmarkRootOtherId);
}
inline std::optional<BookmarkRootKind> BookmarkRootKindFromId(std::string_view id) {
  if (id == kBookmarkRootBarId) return BookmarkRootKind::kBookmarkBar;
  if (id == kBookmarkRootOtherId) return BookmarkRootKind::kOther;
  return id == kBookmarkRootMobileId ? std::optional(BookmarkRootKind::kMobile) : std::nullopt;
}
inline bool IsReservedBookmarkRootId(std::string_view id) { return BookmarkRootKindFromId(id).has_value(); }
inline bool IsCanonicalUuidShape(std::string_view id) {
  if (id.size() != 36) return false;
  for (size_t i = 0; i < 36; ++i) {
    const char c = id[i];
    if (i == 8 || i == 13 || i == 18 || i == 23) { if (c != '-') return false; }
    else if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
      return false;
  }
  return true;
}
inline std::string NormalizeBookmarkId(std::string_view id) {
  if (!IsCanonicalUuidShape(id)) return std::string(id);
  std::string out(id);
  for (char& ch : out) ch = sync_policy_detail::ToLowerAscii(ch);
  return out;
}
// Rejects Chromium M159 reserved UUIDs (`components/bookmarks/browser/bookmark_uuids.cc`).
inline bool IsReservedChromiumBookmarkUuid(std::string_view id) {
  if (!IsCanonicalUuidShape(id)) return false;
  const std::string low = NormalizeBookmarkId(id);
  static constexpr std::string_view kReserved[] = {
      "2509a7dc-215d-52f7-a429-8d80431c6c75", "0bc5d13f-2cba-5d74-951f-3f233fe6c908",
      "82b081ec-3dd3-529c-8475-ab6c344590dd", "4cf2e351-0e85-532b-bb37-df045d8f8d0f",
      "323123f4-9381-5aee-80e6-ea5fca2f7672", "89fc5b66-beb6-56c1-a99b-70635d7df201",
      "da39a3ee-5e6b-fb0d-b255-bfef95601890",
  };
  for (std::string_view r : kReserved) if (low == r) return true;
  return false;
}
inline bool IsSafeBookmarkUrl(std::string_view url) {
  if (url.size() > kMaxBookmarkUrlBytes || !ShouldSyncUrl(url) ||
      !sync_policy_detail::IsValidUtf8(url)) return false;
  const size_t h = url.find("://") + 3, e = url.find_first_of("/?#", h);
  const std::string_view a = e == std::string_view::npos ? url.substr(h) : url.substr(h, e - h);
  size_t col = std::string_view::npos;
  if (!a.empty() && a.front() == '[') {
    const size_t rb = a.find(']');
    if (rb == std::string_view::npos || (rb + 1 < a.size() && a[rb + 1] != ':')) return false;
    col = rb + 1 < a.size() ? rb + 1 : std::string_view::npos;
  } else if (col = a.find(':');
             col != std::string_view::npos && a.find(':', col + 1) != std::string_view::npos)
    return false;
  if (col == std::string_view::npos) return true;
  const std::string_view port = a.substr(col + 1);
  uint32_t p = 0;
  for (char c : port) {
    if (c < '0' || c > '9' || port.size() > 5) return false;
    p = p * 10u + static_cast<uint32_t>(c - '0');
  }
  return port.empty() || (p > 0 && p <= 65535u);
}
inline bool IsValidBookmarkEntryId(std::string_view id) {
  if (id.empty() || id.size() > kMaxBookmarkEntryIdLength ||
      sync_policy_detail::TrimAsciiWhitespace(id).empty() ||
      IsReservedBookmarkRootId(id) || IsReservedChromiumBookmarkUuid(id) ||
      !sync_policy_detail::IsValidUtf8(id)) return false;
  for (char c : id) if (static_cast<unsigned char>(c) < 0x20u || c == 0x7F) return false;
  return true;
}

struct SyncBookmarkEntry {
  std::string id, title; std::optional<std::string> url; std::string parent_id;
  std::optional<int64_t> order; int64_t updated_at_ms = 0, deleted_at_ms = 0;
  std::map<std::string, std::string> extra_fields;
  bool IsTombstone() const { return deleted_at_ms > 0; }
  bool IsFolder() const { return !IsTombstone() && !url.has_value(); }
  bool IsUrlBookmark() const { return !IsTombstone() && url.has_value(); }
};
struct SyncBookmarksDoc {
  int64_t updated_at_ms = 0; std::vector<SyncBookmarkEntry> bookmarks;
  std::map<std::string, std::string> extra_fields;
};
struct LocalBookmarkNodeSnapshot {
  std::string id, title; std::optional<std::string> url; std::string parent_id;
  int64_t order = 0, updated_at_ms = 0; std::map<std::string, std::string> extra_fields;
  bool IsFolder() const { return !url.has_value(); }
};
struct BookmarkTombstone { std::string id; int64_t updated_at_ms = 0, deleted_at_ms = 0; };
struct BookmarkSyncPersistedState {
  std::map<std::string, int64_t> live_updated_at_ms; std::vector<BookmarkTombstone> tombstones;
  bool has_applied_remote = false;
};
enum class BookmarkApplyOpKind { kCreateFolder, kCreateUrl, kUpdateTitle, kUpdateUrl, kMove, kDelete, kRebindSyncId };
struct BookmarkApplyOp {
  BookmarkApplyOpKind kind = BookmarkApplyOpKind::kCreateUrl;
  std::string id, title, url, parent_id; int64_t index = 0, updated_at_ms = 0;
  std::string target_id;
};
struct BookmarkSyncApplyPlan {
  std::vector<BookmarkApplyOp> ops; std::vector<BookmarkTombstone> merged_tombstones;
  std::vector<std::pair<std::string, int64_t>> accepted_remote_timestamps;
  std::map<std::string, std::map<std::string, std::string>> accepted_extra_fields;
  std::vector<std::pair<std::string, std::string>> converged_sync_ids;
  bool has_changes = false, resync_needed = false;
};

namespace bookmark_policy_detail {
inline int64_t ClampNonNeg(int64_t v) { return v <= 0 ? 0 : (v > kSyncMaxSafeJsonInt ? kSyncMaxSafeJsonInt : v); }
inline int64_t ClampOrder(int64_t v) {
  return v < -kSyncMaxSafeJsonInt ? -kSyncMaxSafeJsonInt : (v > kSyncMaxSafeJsonInt ? kSyncMaxSafeJsonInt : v);
}
inline std::string SafeUtf8(std::string_view s) { return sync_policy_detail::IsValidUtf8(s) ? std::string(s) : std::string(); }
inline bool EntryWins(const SyncBookmarkEntry& a, const SyncBookmarkEntry& b) {
  const int64_t ae = SyncLwwEffectiveTs(a.updated_at_ms, a.deleted_at_ms),
                be = SyncLwwEffectiveTs(b.updated_at_ms, b.deleted_at_ms);
  return ae > be || (ae == be && a.IsTombstone() && !b.IsTombstone());
}
template <typename ParentOf>
inline bool IsAncestor(const std::string& cand, std::string cur, ParentOf&& parent_of) {
  std::set<std::string> seen;
  for (int s = 0; s <= kMaxBookmarkTreeDepth && !cur.empty() && !IsReservedBookmarkRootId(cur) && seen.insert(cur).second; ++s) {
    if (cur == cand) return true;
    cur = parent_of(cur);
  }
  return false;
}
template <typename ParentOf>
inline void SortByDepth(std::vector<std::string>& ids, ParentOf&& parent_of, bool desc) {
  std::map<std::string, int> depths;
  for (const std::string& id : ids) {
    int d = 0; std::string cur = id; std::set<std::string> seen;
    while (d < kMaxBookmarkTreeDepth && !cur.empty() && !IsReservedBookmarkRootId(cur) && seen.insert(cur).second) {
      if ((cur = parent_of(cur)).empty()) break;
      ++d;
    }
    depths[id] = d;
  }
  std::stable_sort(ids.begin(), ids.end(), [&](const std::string& a, const std::string& b) {
    return depths.at(a) != depths.at(b) ? (desc ? depths.at(a) > depths.at(b) : depths.at(a) < depths.at(b)) : a < b;
  });
}
}  // namespace bookmark_policy_detail

// Aggregate-friendly state tracker (0 `[chromium-style]` warnings).
struct BookmarkTombstoneTracker {
  size_t max_tombstones = kSyncMaxTombstonesPerCollection;
  int64_t retention_ms = kSyncTombstoneRetentionMs;
  std::vector<BookmarkTombstone> tombstones;
  std::map<std::string, int64_t> live_timestamps;
  bool has_applied_remote = false;

  int64_t ConsumePrior(const std::string& key, bool erase_live) {
    int64_t prior = 0;
    for (auto it = tombstones.begin(); it != tombstones.end(); ++it)
      if (it->id == key) { prior = SyncLwwEffectiveTs(it->updated_at_ms, it->deleted_at_ms); tombstones.erase(it); break; }
    if (auto it = live_timestamps.find(key); it != live_timestamps.end()) {
      if (it->second > prior) prior = it->second;
      if (erase_live) live_timestamps.erase(it);
    }
    return prior;
  }
  bool SeedUntrackedLive(std::string_view raw_id, int64_t baseline_ms) {
    if (!IsValidBookmarkEntryId(raw_id)) return false;
    const std::string key = NormalizeBookmarkId(raw_id);
    if (live_timestamps.count(key)) return false;
    for (const auto& t : tombstones) if (t.id == key) return false;
    live_timestamps[key] = bookmark_policy_detail::ClampNonNeg(baseline_ms);
    return true;
  }
  void RecordRemoval(std::string_view raw_id, int64_t now_ms, bool prune = true) {
    if (!IsValidBookmarkEntryId(raw_id)) return;
    const std::string key = NormalizeBookmarkId(raw_id);
    const int64_t d = SyncSafeNextMonotonicMs(now_ms, ConsumePrior(key, true));
    tombstones.push_back({key, d, d});
    if (prune) Prune(now_ms);
  }
  void RecordLiveMutation(std::string_view raw_id, int64_t now_ms) {
    if (!IsValidBookmarkEntryId(raw_id)) return;
    const std::string key = NormalizeBookmarkId(raw_id);
    live_timestamps[key] = SyncSafeNextMonotonicMs(now_ms, ConsumePrior(key, false));
  }
  void RecordAcceptedRemoteLive(std::string_view raw_id, int64_t remote_ts_ms) {
    if (!IsValidBookmarkEntryId(raw_id)) return;
    const std::string key = NormalizeBookmarkId(raw_id);
    ConsumePrior(key, false);
    live_timestamps[key] = bookmark_policy_detail::ClampNonNeg(remote_ts_ms);
  }
  void ForgetLiveId(std::string_view raw_id) {
    if (!IsValidBookmarkEntryId(raw_id)) return;
    live_timestamps.erase(NormalizeBookmarkId(raw_id));
  }
  void ReplaceTombstones(std::vector<BookmarkTombstone> tombs, int64_t now_ms) {
    tombstones.clear();
    const int64_t ret = retention_ms > 0 ? retention_ms : kSyncTombstoneRetentionMs;
    for (BookmarkTombstone& t : tombs) {
      if (!IsValidBookmarkEntryId(t.id) || t.deleted_at_ms <= 0 ||
          IsSyncTombstoneExpired(t.deleted_at_ms, now_ms, ret)) continue;
      t.id = NormalizeBookmarkId(t.id);
      t.deleted_at_ms = bookmark_policy_detail::ClampNonNeg(t.deleted_at_ms);
      t.updated_at_ms = bookmark_policy_detail::ClampNonNeg(t.updated_at_ms);
      if (t.updated_at_ms < t.deleted_at_ms) t.updated_at_ms = t.deleted_at_ms;
      live_timestamps.erase(t.id);
      tombstones.push_back(std::move(t));
    }
    Prune(now_ms);
  }
  int64_t EffectiveUpdatedAtMs(std::string_view raw_id, int64_t fallback_ms) const {
    auto it = live_timestamps.find(NormalizeBookmarkId(raw_id));
    return it != live_timestamps.end() ? it->second : bookmark_policy_detail::ClampNonNeg(fallback_ms);
  }
  void Prune(int64_t now_ms) {
    const size_t cap = max_tombstones > 0 ? max_tombstones : 1;
    const int64_t ret = retention_ms > 0 ? retention_ms : kSyncTombstoneRetentionMs;
    std::vector<int64_t> del;
    for (const auto& t : tombstones) del.push_back(t.deleted_at_ms);
    std::vector<BookmarkTombstone> next;
    for (size_t i : ComputeRetainedTombstoneIndices(del, {}, now_ms, ret, cap))
      next.push_back(std::move(tombstones[i]));
    tombstones = std::move(next);
  }
  bool HasAppliedRemote() const { return has_applied_remote; }
  void MarkAppliedRemote() { has_applied_remote = true; }
  BookmarkSyncPersistedState ExportState() const {
    return {live_timestamps, tombstones, has_applied_remote};
  }
  void LoadState(BookmarkSyncPersistedState st, int64_t now_ms) {
    Clear();
    has_applied_remote = st.has_applied_remote;
    for (const auto& [id, ts] : st.live_updated_at_ms)
      if (IsValidBookmarkEntryId(id) && ts >= 0)
        live_timestamps[NormalizeBookmarkId(id)] = bookmark_policy_detail::ClampNonNeg(ts);
    ReplaceTombstones(std::move(st.tombstones), now_ms);
  }
  void MergeLoadedState(BookmarkSyncPersistedState disk, int64_t now_ms) {
    auto ml = std::move(live_timestamps); auto mt = std::move(tombstones);
    const bool mem_applied = has_applied_remote;
    LoadState(std::move(disk), now_ms);
    has_applied_remote = has_applied_remote || mem_applied;
    for (const auto& [id, ts] : ml) RecordLiveMutation(id, ts);
    for (const auto& t : mt) if (t.deleted_at_ms > 0) RecordRemoval(t.id, t.deleted_at_ms, false);
    Prune(now_ms);
  }
  const std::vector<BookmarkTombstone>& Tombstones() const { return tombstones; }
  void Clear() { tombstones.clear(); live_timestamps.clear(); has_applied_remote = false; }
};

// One-shot O(N) repair of duplicate effective sync IDs. Copying a bookmark while
// the adapter is not observing (sync off) also copies its `zan_sync_id` meta, so
// two live nodes then claim one ID and deleting either would tombstone both.
// `nodes` lists every syncable node in deterministic pre-order; `uuid` is the
// node's own lowercase UUID, `meta_id` its raw `zan_sync_id` meta ("" if none).
// A node whose ID is its own UUID always keeps it; among nodes rebound to the
// same foreign ID the first in pre-order keeps it and the rest fall back to
// their own UUID (kClearMeta), or to a fresh ID when an earlier rebound node
// already owns that UUID (kReassign).
struct BookmarkSyncIdClaim { std::string uuid, meta_id; };
enum class BookmarkSyncIdFix { kKeep, kClearMeta, kReassign };
inline std::vector<BookmarkSyncIdFix> PlanBookmarkSyncIdDedup(
    const std::vector<BookmarkSyncIdClaim>& nodes) {
  std::vector<BookmarkSyncIdFix> fixes(nodes.size(), BookmarkSyncIdFix::kKeep);
  std::vector<std::string> rebound(nodes.size());
  std::unordered_set<std::string> claimed;
  for (size_t i = 0; i < nodes.size(); ++i) {
    if (IsValidBookmarkEntryId(nodes[i].meta_id)) rebound[i] = NormalizeBookmarkId(nodes[i].meta_id);
    if (rebound[i] == nodes[i].uuid) rebound[i].clear();
    if (rebound[i].empty()) claimed.insert(nodes[i].uuid);
  }
  for (size_t i = 0; i < nodes.size(); ++i) {
    if (rebound[i].empty() || claimed.insert(rebound[i]).second) continue;
    fixes[i] = claimed.insert(nodes[i].uuid).second ? BookmarkSyncIdFix::kClearMeta
                                                    : BookmarkSyncIdFix::kReassign;
  }
  return fixes;
}

inline std::optional<SyncBookmarksDoc> BuildBookmarksExportDoc(
    bool model_loaded, const std::vector<LocalBookmarkNodeSnapshot>& local_nodes,
    const std::vector<BookmarkTombstone>& local_tombstones, int64_t now_ms,
    int64_t tombstone_retention_ms = kSyncTombstoneRetentionMs,
    std::map<std::string, std::string> doc_extra_fields = {}) {
  if (!model_loaded) return std::nullopt;
  std::vector<std::string> order;
  std::map<std::string, SyncBookmarkEntry> winners;
  auto upsert = [&](SyncBookmarkEntry e) {
    auto it = winners.find(e.id);
    if (it == winners.end()) { order.push_back(e.id); winners.emplace(e.id, std::move(e)); }
    else if (bookmark_policy_detail::EntryWins(e, it->second)) it->second = std::move(e);
  };
  std::set<std::string> folders;
  for (const auto& n : local_nodes)
    if (IsValidBookmarkEntryId(n.id) && n.IsFolder()) folders.insert(NormalizeBookmarkId(n.id));
  for (const auto& n : local_nodes) {
    if (!IsValidBookmarkEntryId(n.id) || (n.url && !IsSafeBookmarkUrl(*n.url))) continue;
    const std::string id = NormalizeBookmarkId(n.id), pid = NormalizeBookmarkId(n.parent_id);
    upsert({id, bookmark_policy_detail::SafeUtf8(n.title), n.url,
            (IsReservedBookmarkRootId(pid) || (folders.count(pid) && pid != id))
                ? pid : std::string(kBookmarkRootOtherId),
            bookmark_policy_detail::ClampOrder(n.order >= 0 ? n.order : 0),
            bookmark_policy_detail::ClampNonNeg(n.updated_at_ms), 0, n.extra_fields});
  }
  for (const auto& t : local_tombstones) {
    if (!IsValidBookmarkEntryId(t.id) || t.deleted_at_ms <= 0 ||
        IsSyncTombstoneExpired(t.deleted_at_ms, now_ms, tombstone_retention_ms)) continue;
    const int64_t d = bookmark_policy_detail::ClampNonNeg(t.deleted_at_ms);
    const int64_t u = bookmark_policy_detail::ClampNonNeg(t.updated_at_ms);
    upsert({NormalizeBookmarkId(t.id), {}, std::nullopt, {}, std::nullopt, u > d ? u : d, d, {}});
  }
  SyncBookmarksDoc doc{bookmark_policy_detail::ClampNonNeg(now_ms), {},
                       std::move(doc_extra_fields)};
  doc.bookmarks.reserve(order.size());
  for (const std::string& id : order) doc.bookmarks.push_back(std::move(winners[id]));
  return doc;
}

inline BookmarkSyncApplyPlan PlanBookmarkSyncApply(
    const std::vector<LocalBookmarkNodeSnapshot>& local_nodes,
    const std::vector<BookmarkTombstone>& local_tombstones,
    const SyncBookmarksDoc& remote_doc, int64_t now_ms,
    int64_t tombstone_retention_ms = kSyncTombstoneRetentionMs,
    size_t max_tombstones = kSyncMaxTombstonesPerCollection) {
  BookmarkSyncApplyPlan plan;
  std::map<std::string, LocalBookmarkNodeSnapshot> local_by_id;
  for (LocalBookmarkNodeSnapshot n : local_nodes) {
    if (!IsValidBookmarkEntryId(n.id)) continue;
    n.id = NormalizeBookmarkId(n.id); n.parent_id = NormalizeBookmarkId(n.parent_id);
    local_by_id[n.id] = std::move(n);
  }
  std::map<std::string, BookmarkTombstone> local_tomb;
  for (BookmarkTombstone t : local_tombstones) {
    if (!IsValidBookmarkEntryId(t.id) || t.deleted_at_ms <= 0 ||
        IsSyncTombstoneExpired(t.deleted_at_ms, now_ms, tombstone_retention_ms)) continue;
    t.id = NormalizeBookmarkId(t.id);
    if (auto it = local_tomb.find(t.id); it == local_tomb.end() ||
        SyncLwwEffectiveTs(t.updated_at_ms, t.deleted_at_ms) >
            SyncLwwEffectiveTs(it->second.updated_at_ms, it->second.deleted_at_ms))
      local_tomb[t.id] = std::move(t);
  }
  std::map<std::string, SyncBookmarkEntry> remote_by_id;
  for (SyncBookmarkEntry e : remote_doc.bookmarks) {
    if (!IsValidBookmarkEntryId(e.id) || (!e.IsTombstone() && e.url && !IsSafeBookmarkUrl(*e.url)))
      continue;
    e.id = NormalizeBookmarkId(e.id); e.parent_id = NormalizeBookmarkId(e.parent_id);
    if (auto it = remote_by_id.find(e.id); it == remote_by_id.end())
      remote_by_id.emplace(e.id, std::move(e));
    else if (bookmark_policy_detail::EntryWins(e, it->second)) it->second = std::move(e);
  }
  const std::string other_root(kBookmarkRootOtherId);
  {
    // Initial-import content deduplication: top-down 1-to-1 matching of
    // unmatched remote live entries against local-only live nodes (not present
    // in remote_by_id), converging local sync IDs to remote IDs without
    // duplicating identical trees or resurrecting tombstones.
    std::set<std::string> surviving_folders;
    std::vector<std::string> dedup_remote_folders, dedup_remote_urls;
    for (const auto& [rid, re] : remote_by_id) {
      const auto lit = local_by_id.find(rid);
      const auto tit = local_tomb.find(rid);
      int64_t lu = (lit != local_by_id.end()) ? lit->second.updated_at_ms : 0, ld = 0;
      if (tit != local_tomb.end() &&
          SyncLwwEffectiveTs(tit->second.updated_at_ms, tit->second.deleted_at_ms) >= lu) {
        lu = tit->second.updated_at_ms;
        ld = tit->second.deleted_at_ms;
      }
      const bool remote_wins =
          CompareSyncLww(lu, ld, re.updated_at_ms, re.deleted_at_ms) != SyncLwwWinner::kLocal;
      if (remote_wins) {
        if (re.IsFolder()) surviving_folders.insert(rid);
      } else if (ld == 0 && lit != local_by_id.end() && lit->second.IsFolder()) {
        surviving_folders.insert(rid);
      }
      if (!re.IsTombstone() && lit == local_by_id.end() && remote_wins) {
        if (re.IsFolder()) dedup_remote_folders.push_back(rid);
        else dedup_remote_urls.push_back(rid);
      }
    }
    for (const auto& [lid, ln] : local_by_id) {
      if (remote_by_id.find(lid) == remote_by_id.end() && ln.IsFolder()) {
        surviving_folders.insert(lid);
      }
    }
    if (!dedup_remote_folders.empty() || !dedup_remote_urls.empty()) {
      auto eff_remote_parent = [&](const std::string& rid) -> std::string {
        auto it = remote_by_id.find(rid);
        if (it == remote_by_id.end()) return std::string();
        const std::string& pid = it->second.parent_id;
        if (IsReservedBookmarkRootId(pid)) return pid;
        if (pid != rid && surviving_folders.count(pid)) return pid;
        return other_root;
      };
      auto remote_order_key = [&](const std::string& rid) -> int64_t {
        const auto& re = remote_by_id.at(rid);
        return re.order.has_value() ? *re.order : kSyncMaxSafeJsonInt + 1;
      };
      std::map<std::string, int> rdepths;
      for (const std::string& rid : dedup_remote_folders) {
        int d = 0;
        std::string cur = rid;
        std::set<std::string> seen;
        while (d < kMaxBookmarkTreeDepth && !cur.empty() && !IsReservedBookmarkRootId(cur) &&
               seen.insert(cur).second) {
          cur = eff_remote_parent(cur);
          if (cur.empty()) break;
          ++d;
        }
        rdepths[rid] = d;
      }
      std::stable_sort(dedup_remote_folders.begin(), dedup_remote_folders.end(),
                       [&](const std::string& a, const std::string& b) {
                         if (rdepths.at(a) != rdepths.at(b)) return rdepths.at(a) < rdepths.at(b);
                         const int64_t oa = remote_order_key(a), ob = remote_order_key(b);
                         return oa != ob ? oa < ob : a < b;
                       });
      std::stable_sort(dedup_remote_urls.begin(), dedup_remote_urls.end(),
                       [&](const std::string& a, const std::string& b) {
                         const int64_t oa = remote_order_key(a), ob = remote_order_key(b);
                         return oa != ob ? oa < ob : a < b;
                       });

      struct LocalBucket {
        std::vector<std::string> ids;
        size_t next = 0;
      };
      using FolderKey = std::pair<std::string, std::string>;
      using UrlKey = std::pair<FolderKey, std::string>;
      std::map<FolderKey, LocalBucket> local_folders_by_key;
      std::map<UrlKey, LocalBucket> local_urls_by_key;
      auto raw_local_parent = [&](const LocalBookmarkNodeSnapshot& ln) -> std::string {
        if (IsReservedBookmarkRootId(ln.parent_id)) return ln.parent_id;
        auto pit = local_by_id.find(ln.parent_id);
        if (pit != local_by_id.end() && pit->second.IsFolder() && ln.parent_id != ln.id) {
          return ln.parent_id;
        }
        return other_root;
      };
      std::vector<const LocalBookmarkNodeSnapshot*> eligible_locals;
      for (const auto& [lid, ln] : local_by_id) {
        if (remote_by_id.find(lid) == remote_by_id.end()) eligible_locals.push_back(&ln);
      }
      std::stable_sort(eligible_locals.begin(), eligible_locals.end(),
                       [](const LocalBookmarkNodeSnapshot* a, const LocalBookmarkNodeSnapshot* b) {
                         return a->order != b->order ? a->order < b->order : a->id < b->id;
                       });
      for (const LocalBookmarkNodeSnapshot* ln : eligible_locals) {
        FolderKey fk{raw_local_parent(*ln), bookmark_policy_detail::SafeUtf8(ln->title)};
        if (ln->IsFolder()) {
          local_folders_by_key[std::move(fk)].ids.push_back(ln->id);
        } else if (ln->url.has_value()) {
          local_urls_by_key[{std::move(fk), *ln->url}].ids.push_back(ln->id);
        }
      }

      std::map<std::string, std::string> local_to_remote, remote_to_local;
      auto record_convergence = [&](const std::string& lid, const std::string& rid) {
        local_to_remote.emplace(lid, rid);
        remote_to_local.emplace(rid, lid);
        plan.converged_sync_ids.emplace_back(lid, rid);
        plan.ops.push_back({BookmarkApplyOpKind::kRebindSyncId, lid, {}, {}, {}, 0, 0, rid});
      };
      for (const std::string& rid : dedup_remote_folders) {
        const auto& re = remote_by_id.at(rid);
        const std::string rpar = eff_remote_parent(rid);
        const auto rit = remote_to_local.find(rpar);
        const std::string target_lpar = rit != remote_to_local.end() ? rit->second : rpar;
        auto bit = local_folders_by_key.find({target_lpar, bookmark_policy_detail::SafeUtf8(re.title)});
        if (bit != local_folders_by_key.end() && bit->second.next < bit->second.ids.size()) {
          record_convergence(bit->second.ids[bit->second.next++], rid);
        }
      }
      for (const std::string& rid : dedup_remote_urls) {
        const auto& re = remote_by_id.at(rid);
        if (!re.url.has_value()) continue;
        const std::string rpar = eff_remote_parent(rid);
        const auto rit = remote_to_local.find(rpar);
        const std::string target_lpar = rit != remote_to_local.end() ? rit->second : rpar;
        auto bit = local_urls_by_key.find(
            {{target_lpar, bookmark_policy_detail::SafeUtf8(re.title)}, *re.url});
        if (bit != local_urls_by_key.end() && bit->second.next < bit->second.ids.size()) {
          record_convergence(bit->second.ids[bit->second.next++], rid);
        }
      }
      if (!local_to_remote.empty()) {
        plan.resync_needed = true;
        std::map<std::string, LocalBookmarkNodeSnapshot> rebound_local;
        for (auto& [lid, ln] : local_by_id) {
          if (auto pit = local_to_remote.find(ln.parent_id); pit != local_to_remote.end()) {
            ln.parent_id = pit->second;
          }
          if (auto it = local_to_remote.find(lid); it != local_to_remote.end()) {
            ln.id = it->second;
            ln.updated_at_ms = 0;
            rebound_local.emplace(ln.id, std::move(ln));
          } else {
            rebound_local.emplace(lid, std::move(ln));
          }
        }
        local_by_id = std::move(rebound_local);
      }
    }
  }
  struct DesiredNode {
    std::string id, title; std::optional<std::string> url; std::string parent_id;
    std::optional<int64_t> order; size_t tie_rank = 0; int64_t updated_at_ms = 0;
  };
  std::map<std::string, DesiredNode> desired;
  std::set<std::string> to_delete;
  auto tomb_cand = local_tomb;
  for (const auto& [id, ln] : local_by_id)
    desired.emplace(id, DesiredNode{
        ln.id, bookmark_policy_detail::SafeUtf8(ln.title), ln.url, ln.parent_id, ln.order,
        ln.order >= 0 ? static_cast<size_t>(ln.order) : size_t{0}, ln.updated_at_ms});
  for (const auto& [id, re] : remote_by_id) {
    const auto lit = local_by_id.find(id); const auto tit = local_tomb.find(id);
    int64_t lu = (lit != local_by_id.end()) ? lit->second.updated_at_ms : 0, ld = 0;
    if (tit != local_tomb.end() &&
        SyncLwwEffectiveTs(tit->second.updated_at_ms, tit->second.deleted_at_ms) >= lu) {
      lu = tit->second.updated_at_ms; ld = tit->second.deleted_at_ms;
    }
    if (CompareSyncLww(lu, ld, re.updated_at_ms, re.deleted_at_ms) == SyncLwwWinner::kLocal) {
      plan.resync_needed = true;
      if (ld == 0 && lit != local_by_id.end() && !re.IsTombstone()) {
        auto m = lit->second.extra_fields;
        for (const auto& [k, v] : re.extra_fields) m.try_emplace(k, v);
        if (!m.empty()) plan.accepted_extra_fields[id] = std::move(m);
      }
      continue;
    }
    if (re.IsTombstone()) {
      desired.erase(id);
      if (lit != local_by_id.end()) to_delete.insert(id);
      if (!IsSyncTombstoneExpired(re.deleted_at_ms, now_ms, tombstone_retention_ms))
        tomb_cand[id] = {id, re.updated_at_ms, re.deleted_at_ms};
    } else {
      tomb_cand.erase(id);
      const size_t rk = (lit != local_by_id.end() && lit->second.order >= 0)
                            ? static_cast<size_t>(lit->second.order) : size_t{1000000000};
      const int64_t rts = bookmark_policy_detail::ClampNonNeg(re.updated_at_ms);
      desired[id] = {re.id, bookmark_policy_detail::SafeUtf8(re.title), re.url,
                     re.parent_id, re.order, rk, rts};
      plan.accepted_remote_timestamps.emplace_back(id, rts);
      auto m = re.extra_fields;
      if (ld == 0 && lit != local_by_id.end())
        for (const auto& [k, v] : lit->second.extra_fields) m.try_emplace(k, v);
      if (!m.empty()) plan.accepted_extra_fields[id] = std::move(m);
    }
  }
  std::vector<BookmarkTombstone> cand;
  std::vector<int64_t> eff, del;
  std::vector<std::string> tids;
  for (const auto& [id, t] : tomb_cand) {
    cand.push_back(t); tids.push_back(t.id); del.push_back(t.deleted_at_ms);
    eff.push_back(SyncLwwEffectiveTs(t.updated_at_ms, t.deleted_at_ms));
  }
  for (size_t i : ComputeRetainedTombstoneIndicesForMerge(
           eff, tids, del, now_ms, tombstone_retention_ms, max_tombstones))
    plan.merged_tombstones.push_back(std::move(cand[i]));
  std::set<std::string> folders;
  for (const auto& [id, dn] : desired) if (!dn.url) folders.insert(id);
  for (auto& [id, dn] : desired)
    if (!IsReservedBookmarkRootId(dn.parent_id) &&
        (dn.parent_id == id || !folders.count(dn.parent_id))) dn.parent_id = other_root;
  for (const std::string& fid : folders) {
    std::set<std::string> path;
    std::string cur = fid;
    for (int d = 0; !IsReservedBookmarkRootId(cur);) {
      auto it = desired.find(cur);
      if (++d > kMaxBookmarkTreeDepth || !path.insert(cur).second ||
          it == desired.end() || it->second.parent_id.empty()) {
        desired[fid].parent_id = other_root; break;
      }
      cur = it->second.parent_id;
    }
  }
  std::map<std::string, std::vector<std::string>> desired_kids, sim_kids;
  std::map<std::string, std::vector<SyncOrderEntry>> grp;
  for (const auto& [id, dn] : desired) grp[dn.parent_id].push_back({id, dn.order, dn.tie_rank});
  for (auto& [pid, es] : grp)
    for (size_t i : ComputeMergedOrderIndices(es)) desired_kids[pid].push_back(es[i].id);
  struct SimNode { std::string title; std::optional<std::string> url; std::string parent_id; };
  std::map<std::string, SimNode> sim;
  std::map<std::string, std::vector<const LocalBookmarkNodeSnapshot*>> bp;
  for (const auto& [id, ln] : local_by_id) {
    std::string pid = (IsReservedBookmarkRootId(ln.parent_id) ||
                       local_by_id.count(ln.parent_id)) ? ln.parent_id : other_root;
    sim[id] = {ln.title, ln.url, pid}; bp[pid].push_back(&ln);
  }
  for (auto& [pid, v] : bp) {
    std::stable_sort(v.begin(), v.end(), [](const auto* a, const auto* b) {
      return a->order != b->order ? a->order < b->order : a->id < b->id;
    });
    for (const auto* n : v) sim_kids[pid].push_back(n->id);
  }
  auto d_par = [&](const std::string& id) {
    auto it = desired.find(id); return it == desired.end() ? std::string() : it->second.parent_id;
  };
  auto s_par = [&](const std::string& id) {
    auto it = sim.find(id); return it == sim.end() ? std::string() : it->second.parent_id;
  };
  auto emit_create = [&](const DesiredNode& dn) {
    auto& k = sim_kids[dn.parent_id];
    plan.ops.push_back({dn.url ? BookmarkApplyOpKind::kCreateUrl : BookmarkApplyOpKind::kCreateFolder,
                        dn.id, dn.title, dn.url.value_or(std::string()), dn.parent_id,
                        static_cast<int64_t>(k.size()), dn.updated_at_ms, {}});
    k.push_back(dn.id); sim[dn.id] = {dn.title, dn.url, dn.parent_id};
  };
  auto emit_move = [&](const std::string& id, const std::string& np, int64_t tgt) {
    auto nit = sim.find(id);
    if (nit == sim.end()) return;
    const std::string op = nit->second.parent_id;
    auto& ok = sim_kids[op]; auto oit = std::find(ok.begin(), ok.end(), id);
    if (oit == ok.end()) return;
    auto& nk = sim_kids[np];
    int64_t cl = tgt < 0 ? 0 : tgt;
    const int64_t mx = op == np ? (nk.empty() ? 0 : static_cast<int64_t>(nk.size()) - 1)
                                : static_cast<int64_t>(nk.size());
    if (cl > mx) cl = mx;
    if (op == np && static_cast<int64_t>(oit - ok.begin()) == cl) return;
    ok.erase(oit); nk.insert(nk.begin() + static_cast<std::ptrdiff_t>(cl), id);
    nit->second.parent_id = np;
    plan.ops.push_back({BookmarkApplyOpKind::kMove, id, {}, {}, np, cl, 0, {}});
  };
  auto emit_delete = [&](const std::string& id) {
    auto nit = sim.find(id);
    if (nit == sim.end()) return;
    auto& ok = sim_kids[nit->second.parent_id];
    if (auto p = std::find(ok.begin(), ok.end(), id); p != ok.end()) ok.erase(p);
    sim_kids.erase(id); sim.erase(nit);
    plan.ops.push_back({BookmarkApplyOpKind::kDelete, id, {}, {}, {}, 0, 0, {}});
  };
  auto evacuate = [&](const std::string& cid, bool to_des) {
    if (auto kit = sim_kids.find(cid); kit != sim_kids.end())
      for (const std::string& c : std::vector<std::string>(kit->second))
        if (desired.count(c)) {
          const std::string& dst = to_des ? desired[c].parent_id : other_root;
          emit_move(c, dst, static_cast<int64_t>(sim_kids[dst].size()));
        }
  };
  std::set<std::string> conflicts;
  for (const auto& [id, dn] : desired)
    if (auto it = sim.find(id); it != sim.end() && it->second.url.has_value() != dn.url.has_value())
      conflicts.insert(id);
  std::vector<std::string> ftopo(folders.begin(), folders.end());
  bookmark_policy_detail::SortByDepth(ftopo, d_par, false);
  for (const std::string& fid : ftopo) if (!sim.count(fid)) emit_create(desired[fid]);
  for (const std::string& fid : ftopo) {
    if (conflicts.count(fid)) continue;
    auto sit = sim.find(fid);
    if (sit == sim.end() || sit->second.parent_id == desired[fid].parent_id) continue;
    const std::string& tp = desired[fid].parent_id;
    if (bookmark_policy_detail::IsAncestor(fid, tp, s_par))
      emit_move(tp, other_root, static_cast<int64_t>(sim_kids[other_root].size()));
    emit_move(fid, tp, static_cast<int64_t>(sim_kids[tp].size()));
  }
  for (const auto& [id, dn] : desired)
    if (dn.url && !conflicts.count(id))
      if (auto sit = sim.find(id); sit != sim.end() && sit->second.parent_id != dn.parent_id) {
        const std::string dst = conflicts.count(dn.parent_id) ? other_root : dn.parent_id;
        emit_move(id, dst, static_cast<int64_t>(sim_kids[dst].size()));
      }
  for (const std::string& cid : conflicts) { evacuate(cid, false); emit_delete(cid); }
  for (const std::string& fid : ftopo) if (!sim.count(fid)) emit_create(desired[fid]);
  if (!to_delete.empty()) {
    std::vector<std::string> dord(to_delete.begin(), to_delete.end());
    bookmark_policy_detail::SortByDepth(dord, s_par, true);
    for (const std::string& did : dord) { evacuate(did, true); emit_delete(did); }
  }
  for (const auto& [pid, kids] : desired_kids)
    for (const std::string& id : kids) {
      const auto& dn = desired[id];
      if (!dn.url) continue;
      if (!sim.count(id)) emit_create(dn);
      else if (sim[id].parent_id != dn.parent_id)
        emit_move(id, dn.parent_id, static_cast<int64_t>(sim_kids[dn.parent_id].size()));
    }
  for (const auto& [id, dn] : desired) {
    auto sit = sim.find(id);
    if (sit == sim.end()) continue;
    if (sit->second.title != dn.title) {
      plan.ops.push_back({BookmarkApplyOpKind::kUpdateTitle, id, dn.title, {}, {}, 0, 0, {}});
      sit->second.title = dn.title;
    }
    if (dn.url && sit->second.url != dn.url) {
      plan.ops.push_back({BookmarkApplyOpKind::kUpdateUrl, id, {}, *dn.url, {}, 0, 0, {}});
      sit->second.url = dn.url;
    }
  }
  for (const auto& [pid, tk] : desired_kids)
    for (size_t i = 0; i < tk.size(); ++i)
      if (auto& cur = sim_kids[pid]; i >= cur.size() || cur[i] != tk[i])
        emit_move(tk[i], pid, static_cast<int64_t>(i));
  plan.has_changes = !plan.ops.empty();
  return plan;
}

}  // namespace zan
#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SYNC_BOOKMARKS_POLICY_H_
