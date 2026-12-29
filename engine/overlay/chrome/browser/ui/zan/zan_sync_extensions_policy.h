#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SYNC_EXTENSIONS_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SYNC_EXTENSIONS_POLICY_H_

// Pure C++20 policy header for Zan Extension list sync (PDR-012 / v0.6.7).
// Zero Chromium/OS headers; aligns with `schema.pion` `ExtensionsDoc`.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_sync_policy.h"

namespace zan {

inline constexpr size_t kSyncExtensionIdLength = 32;
inline constexpr size_t kSyncMaxExtensionInstallsPerApply = 20;
inline constexpr size_t kSyncMaxAttemptedExtensionInstalls = 512;
inline constexpr int64_t kSyncExtensionUnknownBaselineMs = 1;
inline constexpr int64_t kSyncCancelGuardWindowMs = 15000;

inline bool IsValidCrxExtensionId(std::string_view ext_id) {
  return ext_id.size() == kSyncExtensionIdLength &&
         std::all_of(ext_id.begin(), ext_id.end(),
                     [](char c) { return c >= 'a' && c <= 'p'; });
}
inline bool IsExtensionSecretFieldName(std::string_view key) {
  static constexpr std::string_view kSecrets[] = {
      "storage", "private_storage", "token", "access_token",
      "refresh_token", "secret", "client_secret"};
  return std::any_of(std::begin(kSecrets), std::end(kSecrets), [&](auto s) {
    return sync_policy_detail::EqualsIgnoreCaseAscii(key, s);
  });
}
struct ExtensionSyncEligibilityInput {
  std::string_view id;
  bool is_regular_extension = false, from_webstore = false;
  bool is_component = false, is_unpacked_or_command_line = false;
  bool is_policy_managed = false, is_external = false;
  bool user_may_modify = true, chromium_sync_util_allows = true;
};
inline bool IsUserWebstoreExtensionSyncable(const ExtensionSyncEligibilityInput& in) {
  return IsExtensionSyncable(in.id, in.is_component) &&
         IsValidCrxExtensionId(in.id) && in.is_regular_extension &&
         in.from_webstore && in.chromium_sync_util_allows &&
         !in.is_unpacked_or_command_line && !in.is_policy_managed &&
         !in.is_external && in.user_may_modify;
}
inline bool IsPendingInstallOwnedBySync(bool is_from_sync, bool is_internal_source) {
  return is_from_sync && is_internal_source;
}
enum class RemoteEnableAction { kNoOp, kEnableExtension, kRemoveUserDisableReasonOnly };
inline RemoteEnableAction PlanRemoteEnableAction(bool has_user_disable,
                                                 bool has_other_disables,
                                                 bool is_currently_enabled) {
  if (has_other_disables) {
    return has_user_disable ? RemoteEnableAction::kRemoveUserDisableReasonOnly
                            : RemoteEnableAction::kNoOp;
  }
  return (has_user_disable || !is_currently_enabled)
             ? RemoteEnableAction::kEnableExtension
             : RemoteEnableAction::kNoOp;
}
struct SyncExtensionEntry {
  std::string id;
  bool enabled = true;
  int64_t updated_at_ms = 0, deleted_at_ms = 0;
  bool IsDeleted() const { return deleted_at_ms > 0; }
  int64_t EffectiveTs() const { return SyncLwwEffectiveTs(updated_at_ms, deleted_at_ms); }
};
struct SyncExtensionsDoc {
  int64_t updated_at_ms = 0;
  std::vector<SyncExtensionEntry> extensions;
};
struct LocalExtensionSnapshot {
  std::string id;
  bool enabled = false;  // `!prefs->HasDisableReason(id, DISABLE_USER_ACTION)`
  bool can_modify_or_uninstall = true;
  int64_t first_install_ms = 0;  // From GetFirstInstallTime only; 0 if unknown.
};

struct ExtensionSyncPlan {
  std::vector<SyncExtensionEntry> to_enable, to_disable, to_uninstall;
  std::vector<SyncExtensionEntry> to_install_from_webstore, to_cancel_pending_install;
  std::vector<SyncExtensionEntry> already_converged_entries;
  bool IsEmpty() const {
    return to_enable.empty() && to_disable.empty() && to_uninstall.empty() &&
           to_install_from_webstore.empty() && to_cancel_pending_install.empty();
  }
};

enum class PendingInstallCompletionAction {
  kNotPending, kKeepEnabled, kDisableUserAction, kUninstallSync,
};

struct PendingInstallCompletionPlan {
  PendingInstallCompletionAction action = PendingInstallCompletionAction::kNotPending;
  SyncExtensionEntry intent;
};

namespace sync_extensions_detail {

inline int64_t ClampSafeNonNegMs(int64_t v) {
  return v <= 0 ? 0 : (v > kSyncMaxSafeJsonInt ? kSyncMaxSafeJsonInt : v);
}
inline void EraseFromVector(std::vector<std::string>& vec, std::string_view t) {
  vec.erase(std::remove(vec.begin(), vec.end(), t), vec.end());
}
inline void FoldLwwEntry(std::map<std::string, SyncExtensionEntry>& by_id,
                         const SyncExtensionEntry& cand) {
  auto it = by_id.find(cand.id);
  if (it == by_id.end()) {
    by_id.emplace(cand.id, cand);
    return;
  }
  const int64_t cur = it->second.EffectiveTs(), nxt = cand.EffectiveTs();
  if (nxt > cur || (nxt == cur && cand.IsDeleted() && !it->second.IsDeleted()))
    it->second = cand;
}

}  // namespace sync_extensions_detail

struct SyncExtensionLocalTracker {
  std::map<std::string, SyncExtensionEntry> live_entries, tombstones;
  std::vector<std::string> tombstone_fifo_order;
  std::map<std::string, SyncExtensionEntry> pending_remote_intents;
  std::map<std::string, int64_t> pending_cancel_deadline_ms, attempted_install_ts;

  void MergePersistedEntries(const std::vector<SyncExtensionEntry>& disk_entries,
                             int64_t now_ms,
                             int64_t retention_ms = kSyncTombstoneRetentionMs,
                             size_t max_tombstones = kSyncMaxTombstonesPerCollection) {
    using namespace sync_extensions_detail;
    std::map<std::string, SyncExtensionEntry> folded;
    for (const auto& raw : disk_entries) {
      if (!IsValidCrxExtensionId(raw.id)) continue;
      const int64_t del = ClampSafeNonNegMs(raw.deleted_at_ms);
      const int64_t upd = ClampSafeNonNegMs(raw.updated_at_ms);
      FoldLwwEntry(folded, {raw.id, del > 0 ? false : raw.enabled,
                            (del > 0 && upd <= 0) ? del : upd, del});
    }
    auto bump_mem = [&](SyncExtensionEntry e) {
      if (auto dit = folded.find(e.id); dit != folded.end()) {
        const int64_t nxt = SyncSafeNextMonotonicMs(e.EffectiveTs(), dit->second.EffectiveTs());
        e.updated_at_ms = nxt;
        if (e.IsDeleted()) e.deleted_at_ms = nxt;
      }
      folded[e.id] = std::move(e);
    };
    for (const auto& [_, e] : live_entries) bump_mem(e);
    for (const auto& [_, t] : tombstones) bump_mem(t);
    live_entries.clear();
    tombstones.clear();
    tombstone_fifo_order.clear();
    for (auto& [id, e] : folded) {
      if (e.IsDeleted()) { tombstones[id] = std::move(e); tombstone_fifo_order.push_back(id); }
      else live_entries[id] = std::move(e);
    }
    PruneTombstones(now_ms, retention_ms, max_tombstones);
  }

  std::vector<SyncExtensionEntry> ExportPersistedEntries() const {
    std::vector<SyncExtensionEntry> out;
    out.reserve(live_entries.size() + tombstones.size());
    for (const auto& [_, e] : live_entries) out.push_back(e);
    for (const auto& [_, t] : tombstones) out.push_back(t);
    return out;
  }
  bool EnsureLocalBaselines(const std::vector<LocalExtensionSnapshot>& local,
                            int64_t now_ms) {
    const int64_t safe_now = sync_extensions_detail::ClampSafeNonNegMs(now_ms);
    bool added = false;
    for (const auto& l : local) {
      if (!IsValidCrxExtensionId(l.id) || live_entries.contains(l.id) ||
          tombstones.contains(l.id)) continue;
      const int64_t ts = sync_extensions_detail::ClampSafeNonNegMs(l.first_install_ms);
      live_entries[l.id] = {
          l.id, l.enabled,
          (ts > 0 && ts <= safe_now) ? ts : kSyncExtensionUnknownBaselineMs, 0};
      added = true;
    }
    return added;
  }
  int64_t ConsumePriorTs(const std::string& key, bool erase_live, bool erase_tomb) {
    int64_t prior = 0;
    if (auto it = live_entries.find(key); it != live_entries.end()) {
      prior = it->second.EffectiveTs();
      if (erase_live) live_entries.erase(it);
    }
    if (auto tit = tombstones.find(key); tit != tombstones.end()) {
      if (tit->second.EffectiveTs() > prior) prior = tit->second.EffectiveTs();
      if (erase_tomb) {
        tombstones.erase(tit);
        sync_extensions_detail::EraseFromVector(tombstone_fifo_order, key);
      }
    }
    ClearPendingRemoteIntent(key);
    attempted_install_ts.erase(key);
    return prior;
  }
  int64_t RecordInstalledOrStateChanged(std::string_view id, bool enabled, int64_t now_ms) {
    if (!IsValidCrxExtensionId(id)) return 0;
    const std::string key(id);
    const int64_t nxt = SyncSafeNextMonotonicMs(now_ms, ConsumePriorTs(key, false, true));
    live_entries[key] = {key, enabled, nxt, 0};
    return nxt;
  }
  int64_t RecordUninstalled(std::string_view id, int64_t now_ms,
                            int64_t retention_ms = kSyncTombstoneRetentionMs,
                            size_t max_tombstones = kSyncMaxTombstonesPerCollection) {
    if (!IsValidCrxExtensionId(id)) return 0;
    const std::string key(id);
    const int64_t nxt = SyncSafeNextMonotonicMs(now_ms, ConsumePriorTs(key, true, false));
    tombstones[key] = {key, false, nxt, nxt};
    sync_extensions_detail::EraseFromVector(tombstone_fifo_order, key);
    tombstone_fifo_order.push_back(key);
    PruneTombstones(nxt, retention_ms, max_tombstones);
    return nxt;
  }
  void RecordRemoteApplied(const SyncExtensionEntry& entry, int64_t now_ms,
                           int64_t retention_ms = kSyncTombstoneRetentionMs,
                           size_t max_tombstones = kSyncMaxTombstonesPerCollection) {
    if (!IsValidCrxExtensionId(entry.id) ||
        HasNewerRecordedEntry(entry.id, entry.EffectiveTs())) return;
    const int64_t upd = sync_extensions_detail::ClampSafeNonNegMs(entry.updated_at_ms);
    const int64_t del = sync_extensions_detail::ClampSafeNonNegMs(entry.deleted_at_ms);
    attempted_install_ts.erase(entry.id);
    sync_extensions_detail::EraseFromVector(tombstone_fifo_order, entry.id);
    if (del > 0) {
      live_entries.erase(entry.id);
      if (IsSyncTombstoneExpired(del, now_ms, retention_ms)) { tombstones.erase(entry.id); return; }
      tombstones[entry.id] = {entry.id, false, upd > 0 ? upd : del, del};
      tombstone_fifo_order.push_back(entry.id);
      PruneTombstones(now_ms, retention_ms, max_tombstones);
    } else {
      tombstones.erase(entry.id);
      live_entries[entry.id] = {entry.id, entry.enabled, upd, 0};
    }
  }
  void RecordPendingInstallQueued(const SyncExtensionEntry& remote,
                                  size_t max_attempted = kSyncMaxAttemptedExtensionInstalls) {
    if (!IsValidCrxExtensionId(remote.id)) return;
    pending_cancel_deadline_ms.erase(remote.id);
    pending_remote_intents[remote.id] = remote;
    if (auto it = attempted_install_ts.find(remote.id); it != attempted_install_ts.end()) {
      if (remote.updated_at_ms > it->second) it->second = remote.updated_at_ms;
    } else if (attempted_install_ts.size() < max_attempted) {
      attempted_install_ts.emplace(remote.id, remote.updated_at_ms);
    }
  }
  void RecordPendingInstallCancelled(const SyncExtensionEntry& tomb, int64_t now_ms,
                                     int64_t guard_window_ms = kSyncCancelGuardWindowMs) {
    if (!IsValidCrxExtensionId(tomb.id) || !tomb.IsDeleted()) return;
    pending_remote_intents[tomb.id] = tomb;
    pending_cancel_deadline_ms[tomb.id] =
        sync_extensions_detail::ClampSafeNonNegMs(now_ms) + guard_window_ms;
  }
  bool UpdatePendingRemoteIntent(const SyncExtensionEntry& remote) {
    auto it = pending_remote_intents.find(remote.id);
    if (it == pending_remote_intents.end() ||
        CompareSyncLww(it->second.updated_at_ms, it->second.deleted_at_ms,
                       remote.updated_at_ms, remote.deleted_at_ms) != SyncLwwWinner::kRemote)
      return false;
    if (it->second.IsDeleted()) {
      if (remote.IsDeleted()) it->second = remote;
      else ClearPendingRemoteIntent(remote.id);
      return false;
    }
    if (remote.IsDeleted()) return false;
    it->second = remote;
    return true;
  }
  void PruneExpiredCancelGuards(int64_t now_ms) {
    const int64_t safe_now = sync_extensions_detail::ClampSafeNonNegMs(now_ms);
    std::erase_if(pending_remote_intents, [&](const auto& kv) {
      if (!kv.second.IsDeleted()) return false;
      auto dit = pending_cancel_deadline_ms.find(kv.first);
      if (dit != pending_cancel_deadline_ms.end() && safe_now < dit->second) return false;
      if (dit != pending_cancel_deadline_ms.end()) pending_cancel_deadline_ms.erase(dit);
      return true;
    });
    std::erase_if(pending_cancel_deadline_ms, [&](const auto& kv) {
      return safe_now >= kv.second || !pending_remote_intents.contains(kv.first);
    });
  }
  std::vector<std::string> ReconcileDroppedPendingInstalls(
      const std::set<std::string>& installed_ids, const std::set<std::string>& pending_ids) {
    std::vector<std::string> dropped;
    std::erase_if(pending_remote_intents, [&](const auto& kv) {
      if (kv.second.IsDeleted() || installed_ids.contains(kv.first) ||
          pending_ids.contains(kv.first)) return false;
      dropped.push_back(kv.first);
      return true;
    });
    return dropped;
  }
  bool HasNewerRecordedEntry(std::string_view id, int64_t expected_ts) const {
    const std::string key(id);
    auto newer = [&](const auto& m) {
      auto it = m.find(key);
      return it != m.end() && it->second.EffectiveTs() > expected_ts;
    };
    return newer(live_entries) || newer(tombstones);
  }

  bool HasPendingRemoteIntent(std::string_view id) const {
    return pending_remote_intents.contains(std::string(id));
  }
  bool HasActiveCancelGuard(std::string_view id, int64_t now_ms) const {
    auto pit = pending_remote_intents.find(std::string(id));
    auto dit = pending_cancel_deadline_ms.find(std::string(id));
    return pit != pending_remote_intents.end() && pit->second.IsDeleted() &&
           dit != pending_cancel_deadline_ms.end() && now_ms < dit->second;
  }
  void ClearPendingRemoteIntent(std::string_view id) {
    const std::string key(id);
    pending_remote_intents.erase(key);
    pending_cancel_deadline_ms.erase(key);
  }
  PendingInstallCompletionPlan PlanPendingInstallCompletion(std::string_view id) const {
    auto it = pending_remote_intents.find(std::string(id));
    if (it == pending_remote_intents.end()) return {};
    const auto act = it->second.IsDeleted()
                         ? PendingInstallCompletionAction::kUninstallSync
                         : (!it->second.enabled
                                ? PendingInstallCompletionAction::kDisableUserAction
                                : PendingInstallCompletionAction::kKeepEnabled);
    return {act, it->second};
  }
  bool ShouldSkipInstallAttempt(std::string_view id, int64_t remote_updated_at_ms,
                                size_t max_attempted = kSyncMaxAttemptedExtensionInstalls) const {
    if (auto it = attempted_install_ts.find(std::string(id)); it != attempted_install_ts.end())
      return remote_updated_at_ms <= it->second;
    return attempted_install_ts.size() >= max_attempted;
  }

  void PruneTombstones(int64_t now_ms, int64_t retention_ms = kSyncTombstoneRetentionMs,
                       size_t max_count = kSyncMaxTombstonesPerCollection) {
    std::vector<std::string> ordered;
    std::vector<int64_t> del_ms;
    std::set<std::string> seen;
    auto push = [&](const std::string& id) {
      if (tombstones.contains(id) && seen.insert(id).second) {
        ordered.push_back(id);
        del_ms.push_back(tombstones[id].deleted_at_ms);
      }
    };
    for (const auto& id : tombstone_fifo_order) push(id);
    for (const auto& [id, _] : tombstones) push(id);
    std::map<std::string, SyncExtensionEntry> next_tombs;
    std::vector<std::string> next_fifo;
    for (size_t idx : ComputeRetainedTombstoneIndices(del_ms, {}, now_ms, retention_ms, max_count)) {
      next_tombs[ordered[idx]] = tombstones[ordered[idx]];
      next_fifo.push_back(ordered[idx]);
    }
    tombstones = std::move(next_tombs);
    tombstone_fifo_order = std::move(next_fifo);
  }
  SyncExtensionsDoc BuildExportDoc(const std::vector<LocalExtensionSnapshot>& local,
                                   int64_t now_ms,
                                   int64_t retention_ms = kSyncTombstoneRetentionMs,
                                   size_t max_tombstones = kSyncMaxTombstonesPerCollection) {
    using namespace sync_extensions_detail;
    const int64_t safe_now = ClampSafeNonNegMs(now_ms);
    PruneTombstones(safe_now, retention_ms, max_tombstones);
    EnsureLocalBaselines(local, safe_now);
    std::map<std::string, SyncExtensionEntry> winners;
    for (const auto& l : local) {
      if (auto it = live_entries.find(l.id);
          IsValidCrxExtensionId(l.id) && it != live_entries.end()) {
        FoldLwwEntry(winners, {l.id, l.enabled, ClampSafeNonNegMs(it->second.updated_at_ms), 0});
      }
    }
    for (const auto& [id, t] : tombstones)
      if (IsValidCrxExtensionId(id) && t.IsDeleted()) FoldLwwEntry(winners, t);
    SyncExtensionsDoc doc{safe_now, {}};
    doc.extensions.reserve(winners.size());
    for (auto& [_, e] : winners) doc.extensions.push_back(std::move(e));
    return doc;
  }
};

inline ExtensionSyncPlan ComputeExtensionSyncPlan(
    const std::vector<LocalExtensionSnapshot>& local_installed,
    const SyncExtensionLocalTracker& tracker,
    const std::vector<SyncExtensionEntry>& remote_entries,
    const std::set<std::string>& already_pending_ids = {},
    size_t max_installs_per_apply = kSyncMaxExtensionInstallsPerApply,
    size_t max_attempted = kSyncMaxAttemptedExtensionInstalls) {
  ExtensionSyncPlan plan;
  std::map<std::string, LocalExtensionSnapshot> local_map;
  for (const auto& loc : local_installed)
    if (IsValidCrxExtensionId(loc.id)) local_map[loc.id] = loc;
  std::map<std::string, SyncExtensionEntry> remote_map;
  for (const auto& r : remote_entries)
    if (IsValidCrxExtensionId(r.id)) sync_extensions_detail::FoldLwwEntry(remote_map, r);
  for (const auto& [id, remote] : remote_map) {
    int64_t local_upd = 0, local_del = 0;
    auto fold_ts = [&](const SyncExtensionEntry& e) {
      const int64_t cur = SyncLwwEffectiveTs(local_upd, local_del);
      if (e.EffectiveTs() > cur || (e.EffectiveTs() == cur && e.IsDeleted() && local_del == 0)) {
        local_upd = e.updated_at_ms;
        local_del = e.deleted_at_ms;
      }
    };
    if (auto it = tracker.live_entries.find(id); it != tracker.live_entries.end()) fold_ts(it->second);
    if (auto tit = tracker.tombstones.find(id); tit != tracker.tombstones.end()) fold_ts(tit->second);
    const auto pit = tracker.pending_remote_intents.find(id);
    if (pit != tracker.pending_remote_intents.end()) fold_ts(pit->second);
    if (CompareSyncLww(local_upd, local_del, remote.updated_at_ms,
                       remote.deleted_at_ms) == SyncLwwWinner::kLocal) continue;
    const auto lit = local_map.find(id);
    if (remote.IsDeleted()) {
      if (pit != tracker.pending_remote_intents.end() && !pit->second.IsDeleted() &&
          remote.EffectiveTs() >= pit->second.EffectiveTs())
        plan.to_cancel_pending_install.push_back(remote);
      if (lit != local_map.end()) {
        if (lit->second.can_modify_or_uninstall) plan.to_uninstall.push_back(remote);
      } else if (remote.EffectiveTs() > SyncLwwEffectiveTs(local_upd, local_del)) {
        plan.already_converged_entries.push_back(remote);
      }
      continue;
    }
    if (lit != local_map.end()) {
      if (!lit->second.can_modify_or_uninstall) continue;
      if (lit->second.enabled != remote.enabled)
        (remote.enabled ? plan.to_enable : plan.to_disable).push_back(remote);
      else if (remote.EffectiveTs() > SyncLwwEffectiveTs(local_upd, local_del))
        plan.already_converged_entries.push_back(remote);
      continue;
    }
    const bool has_live_pending =
        pit != tracker.pending_remote_intents.end() && !pit->second.IsDeleted();
    if (!already_pending_ids.contains(id) && !has_live_pending &&
        !tracker.ShouldSkipInstallAttempt(id, remote.updated_at_ms, max_attempted) &&
        plan.to_install_from_webstore.size() < max_installs_per_apply) {
      plan.to_install_from_webstore.push_back(remote);
    }
  }
  return plan;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SYNC_EXTENSIONS_POLICY_H_
