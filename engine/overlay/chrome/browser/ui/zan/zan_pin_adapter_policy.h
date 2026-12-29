// Copyright 2026 The Zan Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PIN_ADAPTER_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PIN_ADAPTER_POLICY_H_

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_pin_reconciler.h"

namespace zan {

inline constexpr int64_t kPinTombstoneMaxSafeInt = 9007199254740991LL;

struct PinTombstoneStamp {
  double deleted_at_ms = 0.0;
  double updated_at_ms = 0.0;

  bool IsValid() const {
    const double max_safe = static_cast<double>(kPinTombstoneMaxSafeInt);
    const bool del_ok = std::isfinite(deleted_at_ms) && deleted_at_ms > 0.0 &&
                        deleted_at_ms <= max_safe &&
                        std::trunc(deleted_at_ms) == deleted_at_ms;
    const bool upd_ok = std::isfinite(updated_at_ms) && updated_at_ms >= 0.0 &&
                        updated_at_ms <= max_safe &&
                        std::trunc(updated_at_ms) == updated_at_ms;
    return del_ok && upd_ok;
  }

  bool IsSaturated() const {
    const double max_safe = static_cast<double>(kPinTombstoneMaxSafeInt);
    return deleted_at_ms >= max_safe || updated_at_ms >= max_safe;
  }

  bool operator==(const PinTombstoneStamp& other) const = default;
};

struct PinLocationPatchSpec {
  std::string_view op_key = "patch";
  bool array_payload = true;
  bool require_live_space = true;
};

constexpr PinLocationPatchSpec PinLocationPatchContract() {
  return PinLocationPatchSpec{};
}

struct PinInsertTombstonePolicy {
  bool skip_tombstoned = true;
  bool require_live_space = true;
  std::optional<PinTombstoneStamp> if_tombstone;
};

inline PinInsertTombstonePolicy ResolvePinInsertTombstonePolicy(
    const std::optional<PinTombstoneStamp>& undo_receipt) {
  PinInsertTombstonePolicy out;
  if (undo_receipt.has_value() && undo_receipt->IsValid()) {
    out.if_tombstone = *undo_receipt;
  }
  return out;
}

struct PinTombstoneAccum {
  int total_count = 0;
  bool has_positive_del = false;
  std::optional<PinTombstoneStamp> unique_valid;
};

inline void AccumulatePinTombstoneRow(PinTombstoneAccum& acc,
                                      bool has_del,
                                      double del,
                                      bool has_upd_key,
                                      bool upd_is_num,
                                      double upd) {
  ++acc.total_count;
  if (has_del && del > 0.0) {
    acc.has_positive_del = true;
  }
  if (acc.total_count == 1 && has_del && del > 0.0 &&
      (!has_upd_key || upd_is_num)) {
    PinTombstoneStamp stmp{del, upd_is_num ? upd : 0.0};
    if (stmp.IsValid() && !stmp.IsSaturated()) {
      acc.unique_valid = stmp;
      return;
    }
  }
  acc.unique_valid.reset();
}

struct ReadbackTombstoneEval {
  bool disk_tombstoned = false;
  bool clear_stale_receipt = false;
};

inline ReadbackTombstoneEval EvaluateReadbackTombstone(
    bool read_ok,
    bool disk_present,
    bool disk_has_tombstone,
    const std::optional<PinTombstoneStamp>& disk_unique_tomb,
    const std::optional<PinTombstoneStamp>& undo_receipt) {
  if (!read_ok || disk_present) {
    return {};
  }
  if (!disk_has_tombstone) {
    return {false, undo_receipt.has_value()};
  }
  if (disk_unique_tomb.has_value() && undo_receipt.has_value() &&
      undo_receipt->IsValid() && !undo_receipt->IsSaturated() &&
      !disk_unique_tomb->IsSaturated() && *disk_unique_tomb == *undo_receipt) {
    return {};
  }
  return {true, undo_receipt.has_value()};
}

class BgReadCoalescer {
 public:
  bool CoalesceIfInflight(const std::string& pid, uint64_t min_epoch) {
    if (!inflight_.contains(pid)) {
      return false;
    }
    uint64_t& req = required_[pid];
    if (min_epoch > req) {
      req = min_epoch;
    }
    return true;
  }

  void MarkInflight(const std::string& pid, uint64_t started_epoch) {
    inflight_[pid] = started_epoch;
  }

  uint64_t Complete(const std::string& pid) {
    uint64_t started = 0;
    if (auto it = inflight_.find(pid); it != inflight_.end()) {
      started = it->second;
      inflight_.erase(it);
    }
    auto rit = required_.find(pid);
    if (rit == required_.end()) {
      return 0;
    }
    const uint64_t req = rit->second;
    required_.erase(rit);
    return req > started ? req : 0;
  }

  void ClearRequired(const std::string& pid) { required_.erase(pid); }

 private:
  std::map<std::string, uint64_t> inflight_;
  std::map<std::string, uint64_t> required_;
};

class PinRemoveUndoTracker {
 public:
  void SetDeferred(const std::string& pid,
                   const std::string& id,
                   bool save_undo) {
    if (pid.empty() || id.empty()) {
      return;
    }
    if (save_undo) {
      deferred_.insert({pid, id});
    } else {
      deferred_.erase({pid, id});
    }
  }

  void ClearDeferred(const std::string& pid, const std::string& id) {
    deferred_.erase({pid, id});
  }

  void MarkOp(const std::string& pid, const std::string& id, uint64_t op_gen) {
    if (!pid.empty() && !id.empty() && op_gen != 0) {
      pending_ops_.insert({pid, id, op_gen});
    }
  }

  bool HasPending(const std::string& pid, const std::string& id) const {
    if (deferred_.contains({pid, id})) {
      return true;
    }
    for (const auto& [p, k, g] : pending_ops_) {
      if (p == pid && k == id) {
        return true;
      }
    }
    return false;
  }

  void OnDispatchRemove(const std::string& pid,
                        const std::string& id,
                        uint64_t op_gen) {
    if (deferred_.contains({pid, id}) && op_gen != 0) {
      pending_ops_.insert({pid, id, op_gen});
    }
  }

  void OnRemoveAborted(const std::string& pid,
                       const std::string& id,
                       uint64_t op_gen) {
    pending_ops_.erase({pid, id, op_gen});
  }

  bool ConsumeOnRemoveAccepted(const std::string& pid,
                               const std::string& id,
                               uint64_t op_gen) {
    return pending_ops_.erase({pid, id, op_gen}) > 0;
  }

  void OnUpsertSettled(const std::string& pid,
                       const std::string& id,
                       PinOpOutcome outcome,
                       const std::vector<PinReconcileAction>& actions) {
    if (outcome == PinOpOutcome::kFailed) {
      return;
    }
    for (const PinReconcileAction& act : actions) {
      if (act.kind == PinReconcileActionKind::kRemove) {
        return;
      }
    }
    deferred_.erase({pid, id});
  }

  void ClearProfile(const std::string& pid) {
    std::erase_if(deferred_, [&](const auto& k) { return k.first == pid; });
    std::erase_if(pending_ops_,
                  [&](const auto& k) { return std::get<0>(k) == pid; });
  }

 private:
  std::set<std::pair<std::string, std::string>> deferred_;
  std::set<std::tuple<std::string, std::string, uint64_t>> pending_ops_;
};

inline bool ShouldRetireAfterRemoveActions(
    const std::vector<PinReconcileAction>& actions) {
  for (const PinReconcileAction& act : actions) {
    if (act.kind == PinReconcileActionKind::kUpsert ||
        act.kind == PinReconcileActionKind::kMarkVerify) {
      return false;
    }
    if (act.kind == PinReconcileActionKind::kRequestReadback) {
      return act.affected_holders.empty();
    }
    if (act.kind == PinReconcileActionKind::kFlushWaiters) {
      return act.disk_known && !act.disk_present;
    }
  }
  return false;
}

inline bool ShouldLatchFailedCreate(bool writable, PinOpOutcome outcome) {
  return writable && outcome == PinOpOutcome::kFailed;
}

inline bool ShouldApplyOpCallbackSideEffects(const PinReconciler& reconciler,
                                             const std::string& pid,
                                             const std::string& id,
                                             PinInflightOp op,
                                             uint64_t op_gen) {
  return reconciler.IsInflight(pid, id, op, op_gen);
}

inline PinLocation ResolveUndoSpaceLocation(bool space_resolved,
                                            std::string_view resolved_space,
                                            std::string_view tab_folder,
                                            const PinLocation& fallback_loc) {
  if (space_resolved) {
    return {std::string(resolved_space), std::string(tab_folder)};
  }
  return fallback_loc;
}

inline bool ShouldAgreeWithPinInSync(bool loc_changed, bool pin_managed) {
  return !loc_changed && !pin_managed;
}

inline bool ShouldSendForgetOnTabDelete(bool pin_removed) {
  return !pin_removed;
}

inline bool MatchesUndoReceiptStamp(
    const std::optional<PinTombstoneStamp>& cur,
    const PinTombstoneStamp& expected) {
  return cur.has_value() && *cur == expected;
}

// Production drain loop for cold-start explicit unpins after readback.
template <typename PendingMap, typename CanContinueFn, typename HasCachedFn,
          typename HasLiveTabFn, typename HasReviveFn, typename EmitRemoveFn>
size_t DrainDeferredExplicitUnpins(const std::string& profile_id,
                                   PendingMap& pending_by_profile,
                                   CanContinueFn&& can_continue,
                                   HasCachedFn&& has_cached,
                                   HasLiveTabFn&& has_live_tab,
                                   HasReviveFn&& has_revive,
                                   EmitRemoveFn&& emit_remove) {
  size_t emitted = 0;
  while (can_continue()) {
    auto uit = pending_by_profile.find(profile_id);
    if (uit == pending_by_profile.end() || uit->second.empty()) break;
    const std::string pin_id = uit->second.begin()->first;
    uit->second.erase(uit->second.begin());
    if (uit->second.empty()) pending_by_profile.erase(uit);
    if (has_cached(pin_id) && !has_live_tab(pin_id) && !has_revive(pin_id) &&
        emit_remove(pin_id)) {
      ++emitted;
    }
  }
  return emitted;
}

template <typename EntryT,
          typename LiveFn,
          typename OccupiedFn,
          typename MintFn>
std::string ResolveOrMintReplacementInBucket(
    std::vector<EntryT>& bucket,
    std::string_view url,
    std::string_view persist_space,
    std::string_view folder_id,
    LiveFn&& is_live_or_busy,
    OccupiedFn&& is_locally_occupied,
    MintFn&& mint_id,
    size_t max_per_key = 16) {
  for (auto it = bucket.begin(); it != bucket.end(); ++it) {
    if (it->url != url || it->persist_space != persist_space ||
        it->folder_id != folder_id) {
      continue;
    }
    if (is_live_or_busy(it->new_id)) {
      std::rotate(it, it + 1, bucket.end());
      const std::string& shared_id = bucket.back().new_id;
      return is_locally_occupied(shared_id) ? std::string(mint_id())
                                            : shared_id;
    }
    bucket.erase(it);
    break;
  }
  std::string minted(mint_id());
  bucket.emplace_back(minted, std::string(url), std::string(persist_space),
                      std::string(folder_id));
  while (bucket.size() > max_per_key) {
    bucket.erase(bucket.begin());
  }
  return minted;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PIN_ADAPTER_POLICY_H_
