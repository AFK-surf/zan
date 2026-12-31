#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SYNC_PROFILE_SHELL_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SYNC_PROFILE_SHELL_POLICY_H_

// Pure C++20 state machine & invariants for PDR-014 / PDR-016 Part 2B-1:
// - Async empty-shell creation for missing remote synced Profiles (single-flight
//   dedup, no same-name auto-merge, bounded backoff, zero global.json pollution
//   before bucketBindings commit, fail-closed cancellation & stale-write
//   revocation on shutdown, sign-out, or remote deletion).
// - Remote Profile deletion = Unlink-Only (never invokes Chrome local deletion
//   APIs; memory-level upload block + bounded retry on unlink write failure).
// Two-layer single-writer boundary: ZanSyncInstallController owns global.json
// `installSync.bucketBindings`; zan-sync helper owns sync/install_state.json
// `dir_bindings` / `dir_bucket_prefixes`.

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_sync_install_policy.h"

namespace zan {

inline constexpr int64_t kProfileShellRetryBaseDelayMs = 2000;
inline constexpr int64_t kProfileShellRetryMaxDelayMs = 60000;

inline int64_t ComputeProfileShellRetryDelayMs(uint32_t failures) {
  if (failures <= 1) return kProfileShellRetryBaseDelayMs;
  if (failures == 2) return 4000;
  if (failures == 3) return 8000;
  if (failures == 4) return 16000;
  if (failures == 5) return 32000;
  return kProfileShellRetryMaxDelayMs;
}

struct RemoteProfileCatalogEntry {
  std::string sync_profile_id, display_name;
  int64_t updated_at_ms = 0, deleted_at_ms = 0;
  bool is_deleted() const { return deleted_at_ms > 0; }
  int64_t effective_ts() const { return (std::max)(updated_at_ms, deleted_at_ms); }
};

struct RemoteSpaceOwnerEntry {
  std::string space_id, owner_profile_id;
  int64_t updated_at_ms = 0, deleted_at_ms = 0;
  bool is_deleted() const { return deleted_at_ms > 0; }
  int64_t effective_ts() const { return (std::max)(updated_at_ms, deleted_at_ms); }
};

struct RemoteProfileIndexSnapshot {
  bool valid = false;
  std::string primary_profile_id;
  std::vector<RemoteProfileCatalogEntry> profiles;
  std::vector<RemoteSpaceOwnerEntry> space_owners;
};

struct PreparedProfileIndex {
  bool valid = false;
  std::string primary_profile_id;
  std::unordered_map<std::string, RemoteProfileCatalogEntry> profiles;
  std::unordered_map<std::string, RemoteSpaceOwnerEntry> space_owners;
};

enum class ProfileShellPhase {
  kCreatingShell, kCreateRetryBackoff, kPersistingBinding, kBindRetryBackoff,
};

struct ProfileShellTaskState {
  std::string sync_profile_id, display_name, created_local_profile_dir;
  uint64_t auth_generation = 0, attempt_token = 0;
  ProfileShellPhase phase = ProfileShellPhase::kCreatingShell;
  uint32_t consecutive_failures = 0;
  int64_t next_retry_at_ms = 0;
  std::vector<std::string> held_space_ids;
};

struct PendingUnlinkState {
  std::string bucket_id, local_profile_dir;
  uint64_t auth_generation = 0, attempt_token = 0;
  bool in_flight = false;
  uint32_t consecutive_failures = 0;
  int64_t next_retry_at_ms = 0;
};

struct CreateShellRequest {
  std::string sync_profile_id, display_name;
  uint64_t auth_generation = 0, attempt_token = 0;
};
struct PersistBindingRequest {
  std::string sync_profile_id, local_profile_dir;
  uint64_t auth_generation = 0, attempt_token = 0;
};
struct RollbackBindingRequest {
  std::string sync_profile_id, local_profile_dir;
};
struct UnlinkBindingRequest {
  std::string bucket_id, local_profile_dir;
  uint64_t auth_generation = 0, attempt_token = 0;
};

struct ProfileShellActions {
  std::vector<CreateShellRequest> create_shells;
  std::vector<PersistBindingRequest> persist_bindings;
  std::vector<RollbackBindingRequest> rollback_bindings;
  std::vector<UnlinkBindingRequest> unlink_bindings;
  std::vector<std::string> released_space_ids;
  std::optional<int64_t> next_retry_delay_ms;
};

enum class SpaceMergeDisposition {
  kAllowMerge, kHoldUnboundOwner, kHoldDeletedOwner,
};

namespace profile_shell_detail {

inline bool IdEqualsCi(std::string_view a, std::string_view b) {
  return install_sync_detail::BucketIdEqualsIgnoreCase(a, b);
}
inline std::string AsciiLower(std::string_view s) {
  std::string out(s);
  for (char& ch : out)
    if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
  return out;
}
inline std::string TrimAscii(std::string_view s) {
  size_t b = 0, e = s.size();
  while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
  while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
  return std::string(s.substr(b, e - b));
}
inline std::string SanitizeShellDisplayName(std::string_view raw) {
  const std::string t = TrimAscii(raw);
  return t.empty() ? std::string("Profile") : t;
}
inline int64_t SafeAddDelayMs(int64_t now_ms, int64_t delay_ms) {
  if (delay_ms <= 0) return now_ms;
  return now_ms > (std::numeric_limits<int64_t>::max)() - delay_ms
             ? (std::numeric_limits<int64_t>::max)() : now_ms + delay_ms;
}
// Aligned with `schema.pion:556-573`: rejects empty string.
inline std::string ValidateStrictRemoteProfileId(std::string_view raw) {
  return raw.empty() ? std::string() : ValidateSyncProfileId(raw);
}
// Aligned with `profiles.pion:39-57`: rejects whitespace edges, `..`, `/`, `\`,
// control chars, and Windows reserved device names.
inline std::string ValidateIndexSpaceId(std::string_view space_id) {
  if (space_id.empty() || TrimAscii(space_id).size() != space_id.size()) return {};
  if (space_id == "." || space_id == ".." || space_id.find("..") != std::string_view::npos) return {};
  for (char ch : space_id) {
    const unsigned char b = static_cast<unsigned char>(ch);
    if (b < 0x20u || b == 0x7Fu || b == '/' || b == '\\') return {};
  }
  return sync_policy_detail::IsWindowsReservedSlug(AsciiLower(space_id)) ? std::string() : std::string(space_id);
}
// Primary local bindings match ONLY `primary_profile_id` (never the literal
// local alias `"primary"` against an unrelated cloud profile `id="primary"`).
inline bool BindingCoversRemoteProfile(const ProfileBucketBinding& binding,
                                       std::string_view remote_pid,
                                       std::string_view primary_profile_id) {
  if (remote_pid.empty()) return false;
  if (binding.is_primary) {
    return !primary_profile_id.empty() && IdEqualsCi(remote_pid, primary_profile_id);
  }
  return !IdEqualsCi(binding.bucket_id, kPrimarySyncBucketId) &&
         IdEqualsCi(binding.bucket_id, remote_pid);
}
inline const ProfileBucketBinding* FindBindingCoveringRemoteProfile(
    const InstallSyncConfig& cfg, std::string_view remote_pid, std::string_view primary_profile_id) {
  for (const auto& b : cfg.bucket_bindings)
    if (BindingCoversRemoteProfile(b, remote_pid, primary_profile_id)) return &b;
  return nullptr;
}
inline void AddUniqueSorted(std::vector<std::string>& list, std::string_view v) {
  if (v.empty()) return;
  auto it = std::lower_bound(list.begin(), list.end(), v);
  if (it == list.end() || *it != v) list.emplace(it, v);
}
inline bool ContainsIdCi(const std::vector<std::string>& list, std::string_view id) {
  for (const auto& s : list) if (IdEqualsCi(s, id)) return true;
  return false;
}

}  // namespace profile_shell_detail

inline PreparedProfileIndex PrepareProfileIndex(const RemoteProfileIndexSnapshot& index) {
  PreparedProfileIndex out;
  if (!index.valid) return out;
  const std::string primary = profile_shell_detail::ValidateStrictRemoteProfileId(index.primary_profile_id);
  if (primary.empty()) return out;
  out.valid = true;
  out.primary_profile_id = primary;
  out.profiles.reserve(index.profiles.size());
  for (const auto& e : index.profiles) {
    const std::string valid_id = profile_shell_detail::ValidateStrictRemoteProfileId(e.sync_profile_id);
    if (valid_id.empty()) continue;
    RemoteProfileCatalogEntry norm = e;
    norm.sync_profile_id = valid_id;
    const std::string key = profile_shell_detail::AsciiLower(valid_id);
    auto it = out.profiles.find(key);
    if (it == out.profiles.end()) {
      out.profiles.emplace(key, std::move(norm));
    } else if (const int64_t ta = norm.effective_ts(), tb = it->second.effective_ts();
               ta > tb || (ta == tb && norm.is_deleted() && !it->second.is_deleted())) {
      it->second = std::move(norm);
    }
  }
  out.space_owners.reserve(index.space_owners.size());
  for (const auto& e : index.space_owners) {
    const std::string sid = profile_shell_detail::ValidateIndexSpaceId(e.space_id);
    if (sid.empty()) continue;
    RemoteSpaceOwnerEntry norm = e;
    norm.space_id = sid;
    if (!norm.is_deleted()) {
      norm.owner_profile_id = profile_shell_detail::ValidateStrictRemoteProfileId(norm.owner_profile_id);
      if (norm.owner_profile_id.empty()) continue;
    }
    auto it = out.space_owners.find(sid);
    if (it == out.space_owners.end()) {
      out.space_owners.emplace(sid, std::move(norm));
    } else if (const int64_t ta = norm.effective_ts(), tb = it->second.effective_ts();
               ta > tb || (ta == tb && norm.is_deleted() && !it->second.is_deleted())) {
      it->second = std::move(norm);
    }
  }
  return out;
}

inline SpaceMergeDisposition ClassifySpaceForProfileMerge(
    std::string_view space_id, std::string_view current_profile_dir,
    const InstallSyncConfig& cfg, const PreparedProfileIndex& prepared,
    bool incoming_space_is_deleted = false, bool current_profile_pending_unlink = false) {
  if (!prepared.valid) return SpaceMergeDisposition::kAllowMerge;
  const std::string sid = profile_shell_detail::ValidateIndexSpaceId(space_id);
  if (sid.empty()) return SpaceMergeDisposition::kHoldUnboundOwner;
  if (current_profile_pending_unlink) return SpaceMergeDisposition::kHoldDeletedOwner;
  const auto owner_it = prepared.space_owners.find(sid);
  if (owner_it == prepared.space_owners.end()) return SpaceMergeDisposition::kAllowMerge;
  const RemoteSpaceOwnerEntry& owner = owner_it->second;
  if (owner.is_deleted()) {
    return incoming_space_is_deleted ? SpaceMergeDisposition::kAllowMerge
                                     : SpaceMergeDisposition::kHoldDeletedOwner;
  }
  if (const auto prof_it = prepared.profiles.find(profile_shell_detail::AsciiLower(owner.owner_profile_id));
      prof_it != prepared.profiles.end() && prof_it->second.is_deleted()) {
    return SpaceMergeDisposition::kHoldDeletedOwner;
  }
  const ProfileBucketBinding* cur = FindProfileBucketBinding(cfg, current_profile_dir);
  if (!cur || cur->unlinked_remote_delete) return SpaceMergeDisposition::kHoldUnboundOwner;
  return profile_shell_detail::BindingCoversRemoteProfile(*cur, owner.owner_profile_id, prepared.primary_profile_id)
             ? SpaceMergeDisposition::kAllowMerge
             : SpaceMergeDisposition::kHoldUnboundOwner;
}

inline SpaceMergeDisposition ClassifySpaceForProfileMerge(
    std::string_view space_id, std::string_view current_profile_dir,
    const InstallSyncConfig& cfg, const RemoteProfileIndexSnapshot& index,
    bool incoming_space_is_deleted = false, bool current_profile_pending_unlink = false) {
  return ClassifySpaceForProfileMerge(space_id, current_profile_dir, cfg, PrepareProfileIndex(index),
                                      incoming_space_is_deleted, current_profile_pending_unlink);
}

// Distinguishes genuine unlink / sign-out / conflict halt from transient
// `needs_helper_verification()` so normal post-sync inbox apply is never dropped.
inline bool ShouldAbortPostSyncInboxApply(const InstallSyncConfig& cfg,
                                          std::string_view local_profile_dir,
                                          bool current_profile_pending_unlink) {
  if (!cfg.feature_enabled || !cfg.enabled || cfg.explicitly_disabled || current_profile_pending_unlink) return true;
  const ProfileBucketBinding* b = FindProfileBucketBinding(cfg, local_profile_dir);
  return b != nullptr && (b->unlinked_remote_delete || b->foreign_account_paused || b->legacy_root_conflict_paused);
}

class ProfileShellPolicyState {
 public:
  ProfileShellPolicyState() = default;
  bool shutting_down() const { return shutting_down_; }
  bool signed_out() const { return signed_out_; }
  uint64_t active_auth_generation() const { return active_auth_generation_; }
  const std::vector<ProfileShellTaskState>& tasks() const { return tasks_; }
  const std::vector<PendingUnlinkState>& pending_unlinks() const { return pending_unlinks_; }
  bool HasTask(std::string_view pid) const { return FindTask(pid) != nullptr; }

  const ProfileShellTaskState* FindTask(std::string_view pid) const {
    for (const auto& t : tasks_) if (profile_shell_detail::IdEqualsCi(t.sync_profile_id, pid)) return &t;
    return nullptr;
  }
  bool IsLocalProfilePendingUnlink(std::string_view dir) const {
    const std::string slug = MapProfileDirToSyncSlug(dir);
    for (const auto& u : pending_unlinks_) {
      if (!u.local_profile_dir.empty() &&
          (u.local_profile_dir == dir ||
           (!slug.empty() && profile_shell_detail::IdEqualsCi(MapProfileDirToSyncSlug(u.local_profile_dir), slug)))) {
        return true;
      }
    }
    return false;
  }
  bool IsBucketPendingUnlink(std::string_view bid) const {
    for (const auto& u : pending_unlinks_) if (profile_shell_detail::IdEqualsCi(u.bucket_id, bid)) return true;
    return false;
  }
  bool IsProfileTombstonedAtOrAfter(std::string_view pid, int64_t live_updated_at_ms) const {
    for (const auto& [k, del_ts] : observed_deleted_at_ms_)
      if (profile_shell_detail::IdEqualsCi(k, pid)) return live_updated_at_ms <= del_ts;
    return false;
  }
  bool CanDispatchPersistBinding(const PersistBindingRequest& req) const {
    if (shutting_down_ || signed_out_ || req.auth_generation != active_auth_generation_) return false;
    if (IsBucketPendingUnlink(req.sync_profile_id) || IsLocalProfilePendingUnlink(req.local_profile_dir)) return false;
    for (const auto& [k, _] : observed_deleted_at_ms_)
      if (profile_shell_detail::IdEqualsCi(k, req.sync_profile_id)) return false;
    const ProfileShellTaskState* t = FindTask(req.sync_profile_id);
    return t != nullptr && t->phase == ProfileShellPhase::kPersistingBinding &&
           t->auth_generation == req.auth_generation && t->attempt_token == req.attempt_token &&
           t->created_local_profile_dir == req.local_profile_dir;
  }
  std::vector<std::string> HeldSpaceIdsForProfile(std::string_view pid) const {
    for (const auto& [k, spaces] : held_spaces_by_profile_)
      if (profile_shell_detail::IdEqualsCi(k, pid)) return spaces;
    return {};
  }
  bool IsSpaceHeld(std::string_view sid) const {
    for (const auto& [_, spaces] : held_spaces_by_profile_)
      if (std::binary_search(spaces.begin(), spaces.end(), sid)) return true;
    return false;
  }

  void OnBrowserShutdown() {
    shutting_down_ = true;
    tasks_.clear();
    held_spaces_by_profile_.clear();
  }

  ProfileShellActions OnSyncSignedOut(uint64_t new_auth_generation) {
    ProfileShellActions actions;
    signed_out_ = true;
    active_auth_generation_ = (std::max)(active_auth_generation_, new_auth_generation);
    for (const auto& t : tasks_) {
      if (t.phase == ProfileShellPhase::kPersistingBinding && !t.created_local_profile_dir.empty()) {
        actions.rollback_bindings.push_back(RollbackBindingRequest{t.sync_profile_id, t.created_local_profile_dir});
      }
    }
    tasks_.clear();
    held_spaces_by_profile_.clear();
    return actions;
  }

  ProfileShellActions OnCatalogObserved(const RemoteProfileIndexSnapshot& index, const InstallSyncConfig& cfg,
                                        bool sync_active, int64_t now_ms,
                                        const std::vector<std::string>& locally_deleted_profile_ids = {}) {
    ProfileShellActions actions;
    if (shutting_down_ || cfg.auth_generation < active_auth_generation_) return actions;
    if (!sync_active || !cfg.feature_enabled || !cfg.enabled || cfg.explicitly_disabled) {
      return OnSyncSignedOut(cfg.auth_generation);
    }
    if (cfg.auth_generation > active_auth_generation_) {
      signed_out_ = false;
      active_auth_generation_ = cfg.auth_generation;
      tasks_.clear(); held_spaces_by_profile_.clear(); pending_unlinks_.clear(); observed_deleted_at_ms_.clear();
    } else if (signed_out_) {
      signed_out_ = false;
      tasks_.clear(); held_spaces_by_profile_.clear();
    }
    const PreparedProfileIndex prepared = PrepareProfileIndex(index);
    if (!prepared.valid) return actions;

    // 1. Remote deletions (Unlink-Only; never delete local Chrome profiles).
    std::vector<std::string> tombstoned_ids;
    for (const auto& [_, p] : prepared.profiles) {
      if (!p.is_deleted()) continue;
      RecordObservedDeletion(p.sync_profile_id, p.effective_ts());
      tombstoned_ids.push_back(p.sync_profile_id);
      if (const ProfileShellTaskState* task = FindTask(p.sync_profile_id)) {
        if (task->phase == ProfileShellPhase::kPersistingBinding && !task->created_local_profile_dir.empty()) {
          EnsurePendingUnlinkAndMaybeDispatch(p.sync_profile_id, task->created_local_profile_dir,
                                              cfg.auth_generation, now_ms, actions);
        }
        EraseTask(p.sync_profile_id);
      }
      for (const auto& b : cfg.bucket_bindings) {
        if (b.unlinked_remote_delete) { ErasePendingUnlink(b.bucket_id); continue; }
        if (profile_shell_detail::BindingCoversRemoteProfile(b, p.sync_profile_id, prepared.primary_profile_id)) {
          EnsurePendingUnlinkAndMaybeDispatch(b.bucket_id, b.local_profile_dir, cfg.auth_generation, now_ms, actions);
        }
      }
    }

    // 2. Recompute held spaces for unbound / unlinked / pending-unlink / deleted owners.
    std::vector<std::pair<std::string, std::vector<std::string>>> next_held;
    auto add_held = [&](std::string_view owner_pid, std::string_view sid) {
      for (auto& [pid, list] : next_held) {
        if (profile_shell_detail::IdEqualsCi(pid, owner_pid)) { profile_shell_detail::AddUniqueSorted(list, sid); return; }
      }
      next_held.push_back({std::string(owner_pid), {std::string(sid)}});
    };
    for (const auto& [_, so] : prepared.space_owners) {
      if (so.is_deleted()) continue;
      const bool owner_tombstoned = profile_shell_detail::ContainsIdCi(tombstoned_ids, so.owner_profile_id) ||
                                    IsProfileTombstonedAtOrAfter(so.owner_profile_id, so.updated_at_ms);
      const ProfileBucketBinding* bound =
          profile_shell_detail::FindBindingCoveringRemoteProfile(cfg, so.owner_profile_id, prepared.primary_profile_id);
      if (owner_tombstoned || !bound || bound->unlinked_remote_delete ||
          IsBucketPendingUnlink(bound->bucket_id) || IsLocalProfilePendingUnlink(bound->local_profile_dir)) {
        add_held(so.owner_profile_id, so.space_id);
      }
    }
    held_spaces_by_profile_ = std::move(next_held);

    // 3. Reconcile active remote profiles against local bindings (never same-name merge).
    std::vector<const RemoteProfileCatalogEntry*> sorted;
    sorted.reserve(prepared.profiles.size());
    for (const auto& [_, p] : prepared.profiles) sorted.push_back(&p);
    std::sort(sorted.begin(), sorted.end(), [](const auto* a, const auto* b) {
      return a->sync_profile_id < b->sync_profile_id;
    });
    for (const RemoteProfileCatalogEntry* ptr : sorted) {
      const RemoteProfileCatalogEntry& p = *ptr;
      if (p.is_deleted()) continue;
      if (IsProfileTombstonedAtOrAfter(p.sync_profile_id, p.updated_at_ms) ||
          profile_shell_detail::ContainsIdCi(locally_deleted_profile_ids, p.sync_profile_id)) {
        EraseTask(p.sync_profile_id);
        continue;
      }
      if (const ProfileBucketBinding* bound =
              profile_shell_detail::FindBindingCoveringRemoteProfile(cfg, p.sync_profile_id, prepared.primary_profile_id)) {
        if (const ProfileShellTaskState* old = FindTask(p.sync_profile_id)) {
          if (!bound->unlinked_remote_delete && !IsBucketPendingUnlink(bound->bucket_id)) {
            for (const auto& sid : old->held_space_ids) profile_shell_detail::AddUniqueSorted(actions.released_space_ids, sid);
          }
          EraseTask(p.sync_profile_id);
        }
        continue;
      }
      if (!prepared.primary_profile_id.empty() &&
          profile_shell_detail::IdEqualsCi(p.sync_profile_id, prepared.primary_profile_id) &&
          !cfg.primary_profile_slug.empty()) {
        continue;
      }
      const std::string safe_name = profile_shell_detail::SanitizeShellDisplayName(p.display_name);
      std::vector<std::string> held = HeldSpaceIdsForProfile(p.sync_profile_id);
      if (ProfileShellTaskState* ex = FindMutableTask(p.sync_profile_id)) {
        ex->display_name = safe_name;
        ex->held_space_ids = std::move(held);
        if (ex->phase != ProfileShellPhase::kCreatingShell && ex->phase != ProfileShellPhase::kPersistingBinding &&
            now_ms >= ex->next_retry_at_ms) {
          DispatchRetryLocked(*ex, actions);
        }
        continue;
      }
      ProfileShellTaskState task;
      task.sync_profile_id = p.sync_profile_id;
      task.display_name = safe_name;
      task.auth_generation = cfg.auth_generation;
      task.attempt_token = ++next_attempt_token_;
      task.phase = ProfileShellPhase::kCreatingShell;
      task.held_space_ids = std::move(held);
      actions.create_shells.push_back(CreateShellRequest{task.sync_profile_id, task.display_name, task.auth_generation, task.attempt_token});
      tasks_.push_back(std::move(task));
    }
    actions.next_retry_delay_ms = ComputeNextRetryDelayMs(now_ms);
    return actions;
  }

  ProfileShellActions OnShellCreateFinished(std::string_view pid, uint64_t gen, uint64_t tok, bool ok,
                                            std::string_view local_dir, int64_t now_ms) {
    ProfileShellActions actions;
    if (shutting_down_ || signed_out_ || gen != active_auth_generation_) return actions;
    ProfileShellTaskState* task = FindMutableTask(pid);
    if (!task || task->phase != ProfileShellPhase::kCreatingShell || task->attempt_token != tok || task->auth_generation != gen) {
      return actions;
    }
    if (ok && !MapProfileDirToSyncSlug(local_dir).empty()) {
      task->phase = ProfileShellPhase::kPersistingBinding;
      task->created_local_profile_dir = std::string(local_dir);
      task->attempt_token = ++next_attempt_token_;
      task->consecutive_failures = 0;
      task->next_retry_at_ms = 0;
      actions.persist_bindings.push_back(PersistBindingRequest{task->sync_profile_id, task->created_local_profile_dir, task->auth_generation, task->attempt_token});
    } else {
      if (task->consecutive_failures < 1000u) ++task->consecutive_failures;
      task->phase = ProfileShellPhase::kCreateRetryBackoff;
      task->next_retry_at_ms = profile_shell_detail::SafeAddDelayMs(now_ms, ComputeProfileShellRetryDelayMs(task->consecutive_failures));
    }
    actions.next_retry_delay_ms = ComputeNextRetryDelayMs(now_ms);
    return actions;
  }

  ProfileShellActions OnBindingPersisted(std::string_view pid, uint64_t gen, uint64_t tok, bool ok, int64_t now_ms) {
    ProfileShellActions actions;
    if (shutting_down_ || signed_out_ || gen != active_auth_generation_) return actions;
    ProfileShellTaskState* task = FindMutableTask(pid);
    if (!task || task->phase != ProfileShellPhase::kPersistingBinding || task->attempt_token != tok || task->auth_generation != gen) {
      return actions;
    }
    if (ok) {
      for (const auto& sid : task->held_space_ids) profile_shell_detail::AddUniqueSorted(actions.released_space_ids, sid);
      for (const auto& sid : HeldSpaceIdsForProfile(task->sync_profile_id)) profile_shell_detail::AddUniqueSorted(actions.released_space_ids, sid);
      EraseHeldProfile(task->sync_profile_id);
      EraseTask(task->sync_profile_id);
    } else {
      if (task->consecutive_failures < 1000u) ++task->consecutive_failures;
      task->phase = ProfileShellPhase::kBindRetryBackoff;
      task->next_retry_at_ms = profile_shell_detail::SafeAddDelayMs(now_ms, ComputeProfileShellRetryDelayMs(task->consecutive_failures));
    }
    actions.next_retry_delay_ms = ComputeNextRetryDelayMs(now_ms);
    return actions;
  }

  ProfileShellActions OnUnlinkPersisted(std::string_view bid, uint64_t gen, uint64_t tok, bool ok, int64_t now_ms) {
    ProfileShellActions actions;
    if (shutting_down_ || gen != active_auth_generation_) return actions;
    PendingUnlinkState* u = FindMutablePendingUnlink(bid);
    if (!u || !u->in_flight || u->attempt_token != tok || u->auth_generation != gen) return actions;
    if (ok) {
      ErasePendingUnlink(bid);
    } else {
      u->in_flight = false;
      if (u->consecutive_failures < 1000u) ++u->consecutive_failures;
      u->next_retry_at_ms = profile_shell_detail::SafeAddDelayMs(now_ms, ComputeProfileShellRetryDelayMs(u->consecutive_failures));
    }
    actions.next_retry_delay_ms = ComputeNextRetryDelayMs(now_ms);
    return actions;
  }

  ProfileShellActions OnRetryTimerFired(const InstallSyncConfig& cfg, bool sync_active, int64_t now_ms) {
    ProfileShellActions actions;
    if (shutting_down_ || cfg.auth_generation < active_auth_generation_) return actions;
    if (!sync_active || !cfg.feature_enabled || !cfg.enabled || cfg.explicitly_disabled) return OnSyncSignedOut(cfg.auth_generation);
    if (signed_out_ || cfg.auth_generation != active_auth_generation_) return actions;
    for (auto& u : pending_unlinks_) {
      if (!u.in_flight && now_ms >= u.next_retry_at_ms) {
        u.in_flight = true; u.auth_generation = cfg.auth_generation; u.attempt_token = ++next_attempt_token_; u.next_retry_at_ms = 0;
        actions.unlink_bindings.push_back(UnlinkBindingRequest{u.bucket_id, u.local_profile_dir, u.auth_generation, u.attempt_token});
      }
    }
    for (auto& task : tasks_) {
      if ((task.phase == ProfileShellPhase::kCreateRetryBackoff || task.phase == ProfileShellPhase::kBindRetryBackoff) &&
          now_ms >= task.next_retry_at_ms) {
        DispatchRetryLocked(task, actions);
      }
    }
    actions.next_retry_delay_ms = ComputeNextRetryDelayMs(now_ms);
    return actions;
  }

 private:
  ProfileShellTaskState* FindMutableTask(std::string_view pid) {
    for (auto& t : tasks_) if (profile_shell_detail::IdEqualsCi(t.sync_profile_id, pid)) return &t;
    return nullptr;
  }
  PendingUnlinkState* FindMutablePendingUnlink(std::string_view bid) {
    for (auto& u : pending_unlinks_) if (profile_shell_detail::IdEqualsCi(u.bucket_id, bid)) return &u;
    return nullptr;
  }
  void RecordObservedDeletion(std::string_view pid, int64_t ts) {
    for (auto& [k, prev] : observed_deleted_at_ms_) {
      if (profile_shell_detail::IdEqualsCi(k, pid)) { if (ts > prev) prev = ts; return; }
    }
    observed_deleted_at_ms_.emplace_back(std::string(pid), ts);
  }
  void EnsurePendingUnlinkAndMaybeDispatch(std::string_view bid, std::string_view dir, uint64_t gen,
                                           int64_t now_ms, ProfileShellActions& actions) {
    PendingUnlinkState* u = FindMutablePendingUnlink(bid);
    if (!u) {
      PendingUnlinkState e;
      e.bucket_id = std::string(bid); e.local_profile_dir = std::string(dir);
      e.auth_generation = gen; e.attempt_token = ++next_attempt_token_; e.in_flight = true;
      actions.unlink_bindings.push_back(UnlinkBindingRequest{e.bucket_id, e.local_profile_dir, e.auth_generation, e.attempt_token});
      pending_unlinks_.push_back(std::move(e));
      return;
    }
    if (u->local_profile_dir.empty() && !dir.empty()) u->local_profile_dir = std::string(dir);
    if (!u->in_flight && now_ms >= u->next_retry_at_ms) {
      u->in_flight = true; u->auth_generation = gen; u->attempt_token = ++next_attempt_token_; u->next_retry_at_ms = 0;
      actions.unlink_bindings.push_back(UnlinkBindingRequest{u->bucket_id, u->local_profile_dir, u->auth_generation, u->attempt_token});
    }
  }
  void EraseTask(std::string_view pid) {
    tasks_.erase(std::remove_if(tasks_.begin(), tasks_.end(),
                                [&](const auto& t) { return profile_shell_detail::IdEqualsCi(t.sync_profile_id, pid); }),
                 tasks_.end());
  }
  void ErasePendingUnlink(std::string_view bid) {
    pending_unlinks_.erase(std::remove_if(pending_unlinks_.begin(), pending_unlinks_.end(),
                                          [&](const auto& u) { return profile_shell_detail::IdEqualsCi(u.bucket_id, bid); }),
                           pending_unlinks_.end());
  }
  void EraseHeldProfile(std::string_view pid) {
    held_spaces_by_profile_.erase(std::remove_if(held_spaces_by_profile_.begin(), held_spaces_by_profile_.end(),
                                                 [&](const auto& e) { return profile_shell_detail::IdEqualsCi(e.first, pid); }),
                                  held_spaces_by_profile_.end());
  }
  void DispatchRetryLocked(ProfileShellTaskState& task, ProfileShellActions& actions) {
    task.attempt_token = ++next_attempt_token_;
    task.next_retry_at_ms = 0;
    if (task.phase == ProfileShellPhase::kCreateRetryBackoff) {
      task.phase = ProfileShellPhase::kCreatingShell;
      actions.create_shells.push_back(CreateShellRequest{task.sync_profile_id, task.display_name, task.auth_generation, task.attempt_token});
    } else if (task.phase == ProfileShellPhase::kBindRetryBackoff) {
      task.phase = ProfileShellPhase::kPersistingBinding;
      actions.persist_bindings.push_back(PersistBindingRequest{task.sync_profile_id, task.created_local_profile_dir, task.auth_generation, task.attempt_token});
    }
  }
  std::optional<int64_t> ComputeNextRetryDelayMs(int64_t now_ms) const {
    std::optional<int64_t> min_delay;
    auto consider = [&](int64_t target) {
      const int64_t rem = target > now_ms ? (target - now_ms) : 0;
      if (!min_delay || rem < *min_delay) min_delay = rem;
    };
    for (const auto& t : tasks_)
      if (t.phase == ProfileShellPhase::kCreateRetryBackoff || t.phase == ProfileShellPhase::kBindRetryBackoff) consider(t.next_retry_at_ms);
    for (const auto& u : pending_unlinks_) if (!u.in_flight) consider(u.next_retry_at_ms);
    return min_delay;
  }

  bool shutting_down_ = false, signed_out_ = false;
  uint64_t active_auth_generation_ = 0, next_attempt_token_ = 0;
  std::vector<ProfileShellTaskState> tasks_;
  std::vector<PendingUnlinkState> pending_unlinks_;
  std::vector<std::pair<std::string, int64_t>> observed_deleted_at_ms_;
  std::vector<std::pair<std::string, std::vector<std::string>>> held_spaces_by_profile_;
};

inline bool ApplyPersistBindingMutation(InstallSyncConfig& cand, const PersistBindingRequest& req,
                                        const ProfileShellPolicyState& policy, bool has_uncommitted_high_water_gen,
                                        bool* out_committed) {
  if (!policy.CanDispatchPersistBinding(req) || has_uncommitted_high_water_gen ||
      cand.auth_generation != req.auth_generation || !cand.feature_enabled || !cand.enabled || cand.explicitly_disabled) {
    if (out_committed) *out_committed = false;
    return false;
  }
  if (const ProfileBucketBinding* ex = FindProfileBucketBinding(cand, req.local_profile_dir)) {
    if (out_committed) {
      *out_committed = !ex->unlinked_remote_delete &&
                       install_sync_detail::BucketIdEqualsIgnoreCase(ex->bucket_id, req.sync_profile_id);
    }
    return false;
  }
  if (!ResolveOrAssignSyncBucket(cand, req.local_profile_dir, req.sync_profile_id).has_value()) {
    if (out_committed) *out_committed = false;
    return false;
  }
  if (out_committed) *out_committed = true;
  return true;
}

inline bool ApplyRollbackStaleBindingMutation(InstallSyncConfig& cand, const RollbackBindingRequest& req) {
  const size_t before = cand.bucket_bindings.size();
  cand.bucket_bindings.erase(
      std::remove_if(cand.bucket_bindings.begin(), cand.bucket_bindings.end(),
                     [&](const ProfileBucketBinding& b) {
                       return !b.is_primary && b.local_profile_dir == req.local_profile_dir &&
                              install_sync_detail::BucketIdEqualsIgnoreCase(b.bucket_id, req.sync_profile_id);
                     }),
      cand.bucket_bindings.end());
  return cand.bucket_bindings.size() != before;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SYNC_PROFILE_SHELL_POLICY_H_
