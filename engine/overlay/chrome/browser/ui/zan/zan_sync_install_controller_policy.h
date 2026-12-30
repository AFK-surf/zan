#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SYNC_INSTALL_CONTROLLER_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SYNC_INSTALL_CONTROLLER_POLICY_H_

// Pure C++20 single-writer install-wide sync controller engine for PDR-014/016.
// Zero Chromium/OS headers, zero raw pointer arithmetic, clean under
// -Wunsafe-buffer-usage -Werror.

#include <algorithm>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_sync_install_policy.h"

namespace zan {

enum class ScanCompleteness { kNotStarted, kInProgress, kComplete };

enum class InstallDecisionKind {
  kAccept, kDeferScanIncomplete, kDeferWritePending, kRejectStaleGeneration,
  kPauseForeignAccount, kPauseLegacyConflict, kCancelZeroUpload,
  kRejectInvalidProfile, kRejectReservedDefaultSecondary,
};

struct ProfileScanObservation {
  std::string local_profile_dir, account_email;
  bool has_legacy_root_data = false;
};

struct InstallDecision {
  InstallDecisionKind kind = InstallDecisionKind::kAccept;
  bool state_mutated = false, should_persist = false, allow_upload = false;
  std::string bucket_id, reason;
};
enum class HelperRefreshAction { kNone, kDispatchNow, kScheduleRetry };
struct HelperRefreshStep { HelperRefreshAction action = HelperRefreshAction::kNone; int64_t retry_delay_ms = 0; };
inline int64_t ComputeHelperRefreshRetryDelayMs(uint32_t attempt) {
  switch (attempt) {
    case 0: case 1: return 500;
    case 2: return 1000; case 3: return 2000; case 4: return 4000;
    case 5: return 8000; case 6: return 15000; default: return 30000;
  }
}
inline bool IsTransientInstallDeferral(const InstallDecision& d) {
  return d.kind == InstallDecisionKind::kDeferScanIncomplete || d.kind == InstallDecisionKind::kDeferWritePending;
}
inline const char* InstallDecisionReason(InstallDecisionKind kind) {
  switch (kind) {
    case InstallDecisionKind::kAccept: return "ok";
    case InstallDecisionKind::kDeferScanIncomplete: return "scan_incomplete";
    case InstallDecisionKind::kDeferWritePending: return "write_pending";
    case InstallDecisionKind::kRejectStaleGeneration: return "stale_generation";
    case InstallDecisionKind::kPauseForeignAccount: return "paused_mismatch";
    case InstallDecisionKind::kPauseLegacyConflict: return "legacy_root_conflict";
    case InstallDecisionKind::kCancelZeroUpload: return "cancelled_zero_upload";
    case InstallDecisionKind::kRejectInvalidProfile: return "invalid_profile";
    case InstallDecisionKind::kRejectReservedDefaultSecondary: return "reserved_default_secondary";
  }
  return "unknown";
}

class InstallSyncControllerCore {
 public:
  using PersistDoneCallback = std::function<void(bool ok, std::string error)>;
  using PersistFn = std::function<void(const InstallSyncConfig&, PersistDoneCallback)>;
  using MutateFn = std::function<bool(InstallSyncConfig&)>;

  InstallSyncControllerCore() = default;
  explicit InstallSyncControllerCore(PersistFn fn) : persist_fn_(std::move(fn)) {}

  void SetPersistFn(PersistFn fn) { persist_fn_ = std::move(fn); }
  void SetQueueDrainedCallback(std::function<void()> cb) { on_queue_drained_ = std::move(cb); }
  void SetRefreshRetryCallback(std::function<void(int64_t)> cb) { on_refresh_retry_needed_ = std::move(cb); }
  const InstallSyncConfig& config() const { return cfg_; }
  bool hydrated() const { return hydrated_; }
  ScanCompleteness scan_state() const { return scan_state_; }
  bool write_in_flight() const { return write_in_flight_; }
  bool has_pending_writes() const { return HasPendingWrite(); }
  bool has_pending_scan_commit() const { return HasPendingScanCommit(); }
  bool helper_refresh_in_flight() const { return helper_refresh_in_flight_; }
  bool needs_helper_verification() const { return refresh_verified_epoch_ < refresh_required_epoch_; }
  bool helper_refresh_rerun_needed() const { return helper_refresh_in_flight_ && helper_refresh_started_epoch_ < refresh_required_epoch_; }
  bool BeginHelperRefresh(bool force_rerun = false) {
    if (force_rerun) ++refresh_required_epoch_;
    if (helper_refresh_in_flight_) return false;
    helper_refresh_in_flight_ = true; helper_refresh_started_epoch_ = refresh_required_epoch_; return true;
  }
  HelperRefreshStep FinishHelperRefresh(const HelperInstallStateSnapshot& snap) {
    const uint64_t completed_epoch = helper_refresh_started_epoch_, notify_before = drain_notify_seq_, retries_before = retry_emit_count_;
    const bool was_unverified = needs_helper_verification(), will_rerun = completed_epoch < refresh_required_epoch_;
    helper_refresh_in_flight_ = will_rerun;
    if (will_rerun) helper_refresh_started_epoch_ = refresh_required_epoch_;
    if (snap.valid) (void)ApplyHelperSnapshotInternal(snap, completed_epoch, {});
    if (will_rerun) return {HelperRefreshAction::kDispatchNow, 0};
    if (HasPendingWrite()) return {HelperRefreshAction::kNone, 0};
    if (needs_helper_verification() || has_uncommitted_high_water_generation()) {
      if (retry_emit_count_ != retries_before) return {HelperRefreshAction::kNone, 0};
      return {HelperRefreshAction::kScheduleRetry, ComputeHelperRefreshRetryDelayMs(++helper_refresh_retry_count_)};
    }
    helper_refresh_retry_count_ = 0;
    if (was_unverified && drain_notify_seq_ == notify_before && CanNotifyDrained()) FireQueueDrained();
    return {HelperRefreshAction::kNone, 0};
  }
  size_t pending_write_count() const { return write_queue_.size(); }
  uint64_t persisted_write_count() const { return persisted_write_count_; }
  uint64_t effective_auth_generation() const { return EffectiveAuthGeneration(); }
  bool has_uncommitted_high_water_generation() const { return cfg_.auth_generation < high_water_generation_; }

  InstallDecision HydrateFromGlobal(const InstallSyncConfig& loaded, bool readable) {
    InstallDecision d;
    if (!readable || hydrated_) { d.reason = hydrated_ ? "already_hydrated" : "unreadable"; return d; }
    cfg_ = loaded;
    hydrated_ = true;
    high_water_generation_ = (std::max)(high_water_generation_, cfg_.auth_generation);
    RecomputeMemoryFlagsFromCommitted();
    d.reason = "hydrated";
    return d;
  }

  std::optional<uint64_t> BeginProfileScan(const std::vector<std::string>& expected_dirs) {
    if (scan_state_ == ScanCompleteness::kInProgress || HasPendingScanCommit()) return std::nullopt;
    std::vector<std::string> slugs;
    for (const auto& dir : expected_dirs)
      if (const std::string slug = MapProfileDirToSyncSlug(dir); !slug.empty()) AddUniqueSlug(slugs, slug);
    if (slugs.empty()) { scan_state_ = ScanCompleteness::kNotStarted; return std::nullopt; }
    expected_scan_slugs_ = std::move(slugs);
    active_scan_observations_.clear();
    active_scan_id_ = ++next_scan_id_;
    scan_generation_ = EffectiveAuthGeneration();
    scan_state_ = ScanCompleteness::kInProgress;
    return active_scan_id_;
  }
  void CancelProfileScan(uint64_t scan_id) {
    if (scan_state_ == ScanCompleteness::kInProgress && !HasPendingScanCommit() && scan_id == active_scan_id_) {
      scan_state_ = ScanCompleteness::kNotStarted; expected_scan_slugs_.clear(); active_scan_observations_.clear();
    }
  }
  InstallDecision ReportProfileScanObservation(uint64_t scan_id, uint64_t scan_gen, const ProfileScanObservation& obs,
                                               PersistDoneCallback done = {}) {
    if (scan_gen < EffectiveAuthGeneration()) return Reject(InstallDecisionKind::kRejectStaleGeneration, done);
    if (scan_state_ != ScanCompleteness::kInProgress || HasPendingScanCommit() || scan_id != active_scan_id_)
      return Reject(InstallDecisionKind::kDeferScanIncomplete, done, {}, "scan_not_in_progress");
    if (scan_gen != scan_generation_) return Reject(InstallDecisionKind::kRejectStaleGeneration, done);
    if (MapProfileDirToSyncSlug(obs.local_profile_dir).empty()) return Reject(InstallDecisionKind::kRejectInvalidProfile, done);
    UpsertScanObservation(active_scan_observations_, obs);
    if (!AllExpectedProfilesObserved(active_scan_observations_)) {
      InstallDecision d{InstallDecisionKind::kDeferScanIncomplete, false, false, false, {}, "scan_incomplete"};
      if (done) done(true, d.reason);
      return d;
    }
    return FinalizeProfileScanLocked(scan_id, scan_gen, active_scan_observations_, {}, std::move(done));
  }
  InstallDecision CompleteProfileScan(uint64_t scan_id, uint64_t scan_gen,
                                      const std::vector<ProfileScanObservation>& observations,
                                      PersistDoneCallback done = {}) {
    return CompleteProfileScanWithHelper(scan_id, scan_gen, observations, {}, std::move(done));
  }
  InstallDecision CompleteProfileScanWithHelper(uint64_t scan_id, uint64_t scan_gen,
                                                const std::vector<ProfileScanObservation>& observations,
                                                const HelperInstallStateSnapshot& helper_snap,
                                                PersistDoneCallback done = {}) {
    const uint64_t eff_gen = EffectiveAuthGeneration();
    if (scan_gen < eff_gen || (helper_snap.valid && helper_snap.auth_generation < eff_gen))
      return Reject(InstallDecisionKind::kRejectStaleGeneration, done);
    if (scan_state_ != ScanCompleteness::kInProgress || HasPendingScanCommit() || scan_id != active_scan_id_)
      return Reject(InstallDecisionKind::kDeferScanIncomplete, done, {}, "scan_not_in_progress");
    if (scan_gen < scan_generation_) return Reject(InstallDecisionKind::kRejectStaleGeneration, done);
    if (observations.empty() || !AllExpectedProfilesObserved(observations))
      return Reject(InstallDecisionKind::kDeferScanIncomplete, done);
    std::vector<ProfileScanObservation> clean_obs;
    for (const auto& obs : observations)
      if (!MapProfileDirToSyncSlug(obs.local_profile_dir).empty()) UpsertScanObservation(clean_obs, obs);
    const uint64_t commit_gen = helper_snap.valid ? (std::max)(scan_gen, helper_snap.auth_generation) : scan_gen;
    if (helper_snap.valid) high_water_generation_ = (std::max)(high_water_generation_, helper_snap.auth_generation);
    return FinalizeProfileScanLocked(scan_id, commit_gen, clean_obs, helper_snap, std::move(done));
  }
  InstallDecision ApplyHelperSnapshot(const HelperInstallStateSnapshot& snap, PersistDoneCallback done = {}) {
    return ApplyHelperSnapshotInternal(snap, 0, std::move(done));
  }

  InstallDecision ResolveOrAssignBucketForProfile(
      std::string_view local_profile_dir, std::string_view random_secondary_id,
      std::string_view observed_profile_email = {}, PersistDoneCallback done = {}) {
    const std::string slug = MapProfileDirToSyncSlug(local_profile_dir);
    if (slug.empty()) return Reject(InstallDecisionKind::kRejectInvalidProfile, done);
    if (has_uncommitted_high_water_generation())
      return Reject(InstallDecisionKind::kDeferWritePending, done, {}, "generation_pending");
    if (needs_helper_verification())
      return Reject(InstallDecisionKind::kDeferWritePending, done, {}, "refresh_pending");
    if (scan_state_ != ScanCompleteness::kComplete || cfg_.primary_profile_slug.empty())
      return Reject(InstallDecisionKind::kDeferScanIncomplete, done);
    if (const ProfileBucketBinding* ex = FindProfileBucketBinding(cfg_, local_profile_dir)) {
      if (HasPendingWrite()) return Reject(InstallDecisionKind::kDeferWritePending, done);
      if (ex->foreign_account_paused || IsForeignPausedSlug(slug, observed_profile_email))
        return Reject(InstallDecisionKind::kPauseForeignAccount, done, ex->bucket_id);
      if (ex->legacy_root_conflict_paused || IsLegacyConflictSlug(slug))
        return Reject(InstallDecisionKind::kPauseLegacyConflict, done, ex->bucket_id);
      if (ex->unlinked_remote_delete)
        return Reject(InstallDecisionKind::kPauseForeignAccount, done, ex->bucket_id, "unlinked_remote_delete");
      InstallDecision d{InstallDecisionKind::kAccept, false, false,
                        !ShouldBlockUpload(local_profile_dir, observed_profile_email), ex->bucket_id, "ok"};
      if (done) done(true, d.reason);
      return d;
    }
    if (!HasPendingWrite()) {
      if (IsForeignPausedSlug(slug, observed_profile_email))
        return Reject(InstallDecisionKind::kPauseForeignAccount, done);
      if (IsLegacyConflictSlug(slug)) return Reject(InstallDecisionKind::kPauseLegacyConflict, done);
      if (install_sync_detail::BucketIdEqualsIgnoreCase(slug, kReservedDefaultBucketId) &&
          !install_sync_detail::BucketIdEqualsIgnoreCase(cfg_.primary_profile_slug, kReservedDefaultBucketId))
        return Reject(InstallDecisionKind::kRejectReservedDefaultSecondary, done);
    }
    if (AttachCoalescedBindCallback(local_profile_dir, done))
      return {InstallDecisionKind::kDeferWritePending, false, false, false, {}, "write_pending"};
    PendingIntent pi;
    pi.kind = IntentKind::kBindBucket;
    pi.dir = std::string(local_profile_dir); pi.arg = std::string(random_secondary_id);
    pi.obs_email = std::string(observed_profile_email);
    if (done) pi.dones.push_back(std::move(done));
    EnqueuePending(std::move(pi));
    if (!HasPendingWrite()) {
      if (const ProfileBucketBinding* committed = FindProfileBucketBinding(cfg_, local_profile_dir)) {
        return {InstallDecisionKind::kAccept, true, true,
                !ShouldBlockUpload(local_profile_dir, observed_profile_email), committed->bucket_id, "ok"};
      }
      if (has_uncommitted_high_water_generation())
        return {InstallDecisionKind::kDeferWritePending, false, false, false, {}, "generation_pending"};
      if (IsForeignPausedSlug(slug, observed_profile_email))
        return {InstallDecisionKind::kPauseForeignAccount, false, false, false, {}, "paused_mismatch"};
      if (IsLegacyConflictSlug(slug))
        return {InstallDecisionKind::kPauseLegacyConflict, false, false, false, {}, "legacy_root_conflict"};
      return {InstallDecisionKind::kRejectInvalidProfile, false, false, false, {}, "invalid_profile"};
    }
    return {InstallDecisionKind::kDeferWritePending, false, true, false, {}, "write_pending"};
  }

  InstallDecision ConfirmForeignAccount(std::string_view local_profile_dir, uint64_t expected_gen,
                                        PersistDoneCallback done = {}) {
    if (has_uncommitted_high_water_generation())
      return Reject(InstallDecisionKind::kRejectStaleGeneration, done, {}, "generation_pending");
    if (needs_helper_verification())
      return Reject(InstallDecisionKind::kRejectStaleGeneration, done, {}, "refresh_pending");
    if (expected_gen != EffectiveAuthGeneration()) return Reject(InstallDecisionKind::kRejectStaleGeneration, done);
    const std::string slug = MapProfileDirToSyncSlug(local_profile_dir);
    if (slug.empty()) return Reject(InstallDecisionKind::kRejectInvalidProfile, done);
    PendingIntent pi; pi.kind = IntentKind::kConfirmForeign; pi.target_gen = expected_gen;
    pi.dir = std::string(local_profile_dir); pi.arg = slug;
    if (done) pi.dones.push_back(std::move(done));
    EnqueuePending(std::move(pi));
    if (HasPendingWrite()) return {InstallDecisionKind::kDeferWritePending, false, true, false, {}, "write_pending"};
    return {InstallDecisionKind::kAccept, true, FindProfileBucketBinding(cfg_, local_profile_dir) != nullptr,
            !ShouldBlockUpload(local_profile_dir), {}, "ok"};
  }
  InstallDecision CancelForeignAccount(std::string_view local_profile_dir) {
    const ProfileBucketBinding* ex = FindProfileBucketBinding(cfg_, local_profile_dir);
    return {InstallDecisionKind::kCancelZeroUpload, false, false, false, ex ? ex->bucket_id : std::string(), "cancelled_zero_upload"};
  }
  BrowserWideSignOutPlan SignOutBrowserWide(PersistDoneCallback done = {}) {
    const uint64_t target_gen = EffectiveAuthGeneration() + 1;
    high_water_generation_ = target_gen;
    InstallSyncConfig preview = cfg_;
    BrowserWideSignOutPlan plan = ApplyBrowserWideAccountSignOut(preview);
    plan.new_auth_generation = target_gen;
    PendingIntent pi; pi.kind = IntentKind::kSignOut; pi.target_gen = target_gen;
    if (done) pi.dones.push_back(std::move(done));
    EnqueuePending(std::move(pi));
    return plan;
  }
  InstallDecision UnlinkRemoteDeletedBucket(std::string_view bucket_id, uint64_t expected_gen,
                                            PersistDoneCallback done = {}) {
    if (expected_gen < EffectiveAuthGeneration()) return Reject(InstallDecisionKind::kRejectStaleGeneration, done);
    PendingIntent pi; pi.kind = IntentKind::kUnlinkRemote; pi.target_gen = expected_gen; pi.dir = std::string(bucket_id);
    if (done) pi.dones.push_back(std::move(done));
    EnqueuePending(std::move(pi));
    return {InstallDecisionKind::kAccept, true, true, false, std::string(bucket_id), "unlinked_remote_delete"};
  }
  void EnqueueConfigCommit(MutateFn mutate, PersistDoneCallback done = {}) {
    PendingIntent pi; pi.kind = IntentKind::kCustom; pi.custom_mutate = std::move(mutate);
    if (done) pi.dones.push_back(std::move(done));
    EnqueuePending(std::move(pi));
  }
  bool ShouldBlockUpload(std::string_view local_profile_dir, std::string_view observed_profile_email = {}) const {
    if (!cfg_.feature_enabled || !cfg_.enabled || HasPendingWrite() || has_uncommitted_high_water_generation() ||
        needs_helper_verification() || scan_state_ != ScanCompleteness::kComplete || cfg_.primary_profile_slug.empty())
      return true;
    const std::string slug = MapProfileDirToSyncSlug(local_profile_dir);
    return slug.empty() || IsForeignPausedSlug(slug, observed_profile_email) ||
           IsLegacyConflictSlug(slug) || ShouldBlockUploadForProfile(cfg_, local_profile_dir);
  }

 private:
  enum class IntentKind { kCustom, kScanComplete, kApplyHelper, kBindBucket, kConfirmForeign, kSignOut, kUnlinkRemote };
  enum class EvalOutcome { kPersist, kNoOpOk, kReject };

  struct PendingIntent {
    IntentKind kind = IntentKind::kCustom;
    MutateFn custom_mutate;
    std::vector<PersistDoneCallback> dones;
    uint64_t target_gen = 0, scan_id = 0, verify_epoch = 0;
    std::string dir, arg, obs_email;
    HelperInstallStateSnapshot helper_snap;
    std::vector<ProfileScanObservation> scan_observations;
    std::vector<std::string> computed_legacy_conflicts;
  };

  static InstallDecision Reject(InstallDecisionKind kind, PersistDoneCallback& done,
                                std::string bucket_id = {}, const char* reason = nullptr) {
    InstallDecision d{kind, false, false, false, std::move(bucket_id), reason ? reason : InstallDecisionReason(kind)};
    if (done) done(false, d.reason);
    return d;
  }
  static void AddUniqueSlug(std::vector<std::string>& list, std::string_view slug) {
    if (!slug.empty() && !install_sync_detail::ContainsSlug(list, slug)) list.emplace_back(slug);
  }
  static void RemoveSlug(std::vector<std::string>& list, std::string_view slug) {
    std::vector<std::string> next;
    for (const auto& s : list) if (!install_sync_detail::BucketIdEqualsIgnoreCase(s, slug)) next.push_back(s);
    list = std::move(next);
  }
  static ProfileBucketBinding* FindMutableBinding(InstallSyncConfig& cfg, std::string_view dir) {
    for (auto& b : cfg.bucket_bindings) if (b.local_profile_dir == dir) return &b;
    return nullptr;
  }
  bool HasPendingWrite() const { return write_in_flight_ || !write_queue_.empty(); }
  bool HasPendingScanCommit() const {
    if (write_in_flight_ && in_flight_intent_.kind == IntentKind::kScanComplete) return true;
    for (const auto& e : write_queue_) if (e.kind == IntentKind::kScanComplete) return true;
    return false;
  }
  bool AttachCoalescedBindCallback(std::string_view dir, PersistDoneCallback& done) {
    if (write_in_flight_ && in_flight_intent_.kind == IntentKind::kBindBucket && in_flight_intent_.dir == dir) {
      if (done) in_flight_intent_.dones.push_back(std::move(done));
      return true;
    }
    for (auto& e : write_queue_)
      if (e.kind == IntentKind::kBindBucket && e.dir == dir) { if (done) e.dones.push_back(std::move(done)); return true; }
    return false;
  }
  std::string FindHelperBoundSecondaryBucket(std::string_view slug, const InstallSyncConfig& cand) const {
    if (!committed_helper_snapshot_.valid) return {};
    for (const auto& [dslug, bid] : committed_helper_snapshot_.dir_bindings) {
      if (!install_sync_detail::BucketIdEqualsIgnoreCase(dslug, slug)) continue;
      const std::string valid = ValidateSecondaryBucketId(bid);
      if (!valid.empty() && !install_sync_detail::HasBucketIdCollision(cand, valid)) return valid;
    }
    return {};
  }
  static void UpsertScanObservation(std::vector<ProfileScanObservation>& list, const ProfileScanObservation& obs) {
    const std::string slug = MapProfileDirToSyncSlug(obs.local_profile_dir);
    for (auto& e : list)
      if (install_sync_detail::BucketIdEqualsIgnoreCase(MapProfileDirToSyncSlug(e.local_profile_dir), slug)) { e = obs; return; }
    list.push_back(obs);
  }
  bool AllExpectedProfilesObserved(const std::vector<ProfileScanObservation>& obs_list) const {
    if (expected_scan_slugs_.empty()) return false;
    for (const auto& exp_slug : expected_scan_slugs_) {
      bool found = false;
      for (const auto& obs : obs_list)
        if (install_sync_detail::BucketIdEqualsIgnoreCase(MapProfileDirToSyncSlug(obs.local_profile_dir), exp_slug)) { found = true; break; }
      if (!found) return false;
    }
    return true;
  }
  bool HasForeignScannedEmail(std::string_view slug, std::string_view install_email) const {
    if (install_email.empty()) return false;
    for (const auto& obs : committed_scan_observations_)
      if (install_sync_detail::BucketIdEqualsIgnoreCase(MapProfileDirToSyncSlug(obs.local_profile_dir), slug)) {
        const std::string oe = ValidateExpectedSyncEmail(obs.account_email);
        if (!oe.empty() && !SyncEmailsEqualIgnoreCase(oe, install_email)) return true;
      }
    return false;
  }
  static bool ApplyScannedForeignPauses(InstallSyncConfig& target, const std::vector<ProfileScanObservation>& obs_list) {
    bool changed = false;
    if (target.account_email.empty()) return false;
    for (const auto& obs : obs_list) {
      const std::string oe = ValidateExpectedSyncEmail(obs.account_email);
      if (oe.empty() || SyncEmailsEqualIgnoreCase(oe, target.account_email)) continue;
      if (ProfileBucketBinding* b = FindMutableBinding(target, obs.local_profile_dir)) {
        if (!b->foreign_account_paused || b->foreign_account_email != oe) {
          b->foreign_account_paused = true; b->foreign_account_email = oe; changed = true;
        }
      }
    }
    return changed;
  }
  void ClearConfirmedSlugInMemory(std::string_view slug) {
    if (committed_helper_snapshot_.valid) RemoveSlug(committed_helper_snapshot_.paused_foreign_dirs, slug);
    for (auto& obs : committed_scan_observations_)
      if (install_sync_detail::BucketIdEqualsIgnoreCase(MapProfileDirToSyncSlug(obs.local_profile_dir), slug))
        obs.account_email = cfg_.account_email;
  }
  void RecomputeMemoryFlagsFromCommitted() {
    paused_foreign_slugs_.clear();
    if (committed_helper_snapshot_.valid && committed_helper_snapshot_.auth_generation == cfg_.auth_generation)
      for (const auto& s : committed_helper_snapshot_.paused_foreign_dirs) AddUniqueSlug(paused_foreign_slugs_, s);
    for (const auto& b : cfg_.bucket_bindings)
      if (b.foreign_account_paused) AddUniqueSlug(paused_foreign_slugs_, MapProfileDirToSyncSlug(b.local_profile_dir));
    if (!cfg_.account_email.empty()) {
      for (const auto& obs : committed_scan_observations_) {
        const std::string oe = ValidateExpectedSyncEmail(obs.account_email);
        if (!oe.empty() && !SyncEmailsEqualIgnoreCase(oe, cfg_.account_email))
          AddUniqueSlug(paused_foreign_slugs_, MapProfileDirToSyncSlug(obs.local_profile_dir));
      }
    }
  }
  bool IsForeignPausedSlug(std::string_view slug, std::string_view obs_email) const {
    if (install_sync_detail::ContainsSlug(paused_foreign_slugs_, slug)) return true;
    if (cfg_.account_email.empty()) return false;
    const std::string oe = ValidateExpectedSyncEmail(obs_email);
    return (!oe.empty() && !SyncEmailsEqualIgnoreCase(oe, cfg_.account_email)) ||
           HasForeignScannedEmail(slug, cfg_.account_email);
  }
  bool IsLegacyConflictSlug(std::string_view slug) const {
    return install_sync_detail::ContainsSlug(legacy_conflict_slugs_, slug);
  }
  InstallDecision FinalizeProfileScanLocked(uint64_t scan_id, uint64_t scan_gen,
                                            const std::vector<ProfileScanObservation>& obs_snapshot,
                                            const HelperInstallStateSnapshot& helper_snap,
                                            PersistDoneCallback done) {
    if (scan_gen < EffectiveAuthGeneration()) return Reject(InstallDecisionKind::kRejectStaleGeneration, done);
    const uint64_t before_writes = persisted_write_count_;
    PendingIntent pi; pi.kind = IntentKind::kScanComplete; pi.target_gen = scan_gen; pi.scan_id = scan_id;
    pi.scan_observations = obs_snapshot; pi.helper_snap = helper_snap;
    if (done) pi.dones.push_back(std::move(done));
    EnqueuePending(std::move(pi));
    if (HasPendingWrite()) return {InstallDecisionKind::kDeferWritePending, false, true, false, {}, "write_pending"};
    const bool ok = scan_state_ == ScanCompleteness::kComplete;
    return {ok ? InstallDecisionKind::kAccept : InstallDecisionKind::kDeferScanIncomplete,
            persisted_write_count_ > before_writes, persisted_write_count_ > before_writes, false, {},
            ok ? "ok" : "scan_incomplete"};
  }
  uint64_t EffectiveAuthGeneration() const {
    uint64_t g = (std::max)(high_water_generation_, cfg_.auth_generation);
    if (write_in_flight_)
      g = (std::max)(g, (std::max)(in_flight_candidate_.auth_generation, in_flight_intent_.target_gen));
    for (const auto& e : write_queue_) g = (std::max)(g, e.target_gen);
    return g;
  }
  void EnqueuePending(PendingIntent pi) { write_queue_.push_back(std::move(pi)); PumpWriteQueue(); }

  EvalOutcome EvaluateIntentOnCommitted(PendingIntent& pi, InstallSyncConfig& cand, std::string* err) {
    switch (pi.kind) {
      case IntentKind::kCustom:
        return (pi.custom_mutate && pi.custom_mutate(cand)) ? EvalOutcome::kPersist : EvalOutcome::kNoOpOk;
      case IntentKind::kApplyHelper: {
        if (!pi.helper_snap.valid || pi.helper_snap.auth_generation < cand.auth_generation) {
          *err = "stale_generation"; return EvalOutcome::kReject;
        }
        const bool a = ApplyHelperInstallState(cand, pi.helper_snap);
        const bool b = ApplyScannedForeignPauses(cand, committed_scan_observations_);
        return (a || b) ? EvalOutcome::kPersist : EvalOutcome::kNoOpOk;
      }
      case IntentKind::kScanComplete: {
        if (pi.scan_id != active_scan_id_ || pi.target_gen < cand.auth_generation) {
          *err = "stale_generation"; return EvalOutcome::kReject;
        }
        bool ch = false;
        if (pi.helper_snap.valid) {
          if (pi.helper_snap.auth_generation < cand.auth_generation) { *err = "stale_generation"; return EvalOutcome::kReject; }
          if (ApplyHelperInstallState(cand, pi.helper_snap)) ch = true;
        }
        LegacyRootScanResult scan_res{true, {}};
        for (const auto& obs : pi.scan_observations)
          if (obs.has_legacy_root_data) AddUniqueSlug(scan_res.legacy_root_slugs, MapProfileDirToSyncSlug(obs.local_profile_dir));
        const HelperInstallStateSnapshot& eff_snap = pi.helper_snap.valid ? pi.helper_snap : committed_helper_snapshot_;
        const std::string resolved_primary = ResolvePrimaryProfileSlug(cand, eff_snap, scan_res);
        pi.computed_legacy_conflicts.clear();
        for (const auto& ls : scan_res.legacy_root_slugs)
          if (!install_sync_detail::BucketIdEqualsIgnoreCase(ls, resolved_primary)) pi.computed_legacy_conflicts.push_back(ls);
        if (cand.primary_profile_slug.empty() && !resolved_primary.empty()) { cand.primary_profile_slug = resolved_primary; ch = true; }
        if (ApplyScannedForeignPauses(cand, pi.scan_observations)) ch = true;
        for (auto& b : cand.bucket_bindings) {
          const std::string bslug = MapProfileDirToSyncSlug(b.local_profile_dir);
          if (install_sync_detail::ContainsSlug(pi.computed_legacy_conflicts, bslug) && !b.legacy_root_conflict_paused) {
            b.legacy_root_conflict_paused = true; ch = true;
          }
        }
        return ch ? EvalOutcome::kPersist : EvalOutcome::kNoOpOk;
      }
      case IntentKind::kBindBucket: {
        const std::string slug = MapProfileDirToSyncSlug(pi.dir);
        if (cand.auth_generation < high_water_generation_) { *err = "generation_pending"; return EvalOutcome::kReject; }
        if (scan_state_ != ScanCompleteness::kComplete || cand.primary_profile_slug.empty()) { *err = "scan_incomplete"; return EvalOutcome::kReject; }
        if (FindProfileBucketBinding(cand, pi.dir) != nullptr) return EvalOutcome::kNoOpOk;
        if (IsForeignPausedSlug(slug, pi.obs_email)) { *err = "paused_mismatch"; return EvalOutcome::kReject; }
        if (IsLegacyConflictSlug(slug)) { *err = "legacy_root_conflict"; return EvalOutcome::kReject; }
        const std::string hb = FindHelperBoundSecondaryBucket(slug, cand);
        if (!ResolveOrAssignSyncBucket(cand, pi.dir, hb.empty() ? pi.arg : hb).has_value()) { *err = "invalid_profile"; return EvalOutcome::kReject; }
        return EvalOutcome::kPersist;
      }
      case IntentKind::kConfirmForeign: {
        if (cand.auth_generation < high_water_generation_ || pi.target_gen != cand.auth_generation) {
          *err = cand.auth_generation < high_water_generation_ ? "generation_pending" : "stale_generation";
          return EvalOutcome::kReject;
        }
        if (ProfileBucketBinding* b = FindMutableBinding(cand, pi.dir); b && b->foreign_account_paused) {
          b->foreign_account_paused = false; b->foreign_account_email.clear(); return EvalOutcome::kPersist;
        }
        return EvalOutcome::kNoOpOk;
      }
      case IntentKind::kSignOut:
        (void)ApplyBrowserWideAccountSignOut(cand);
        if (cand.auth_generation < pi.target_gen) cand.auth_generation = pi.target_gen;
        return EvalOutcome::kPersist;
      case IntentKind::kUnlinkRemote:
        if (pi.target_gen < cand.auth_generation) { *err = "stale_generation"; return EvalOutcome::kReject; }
        return UnlinkRemoteDeletedProfile(cand, pi.dir) ? EvalOutcome::kPersist : EvalOutcome::kNoOpOk;
    }
    return EvalOutcome::kNoOpOk;
  }

  InstallDecision ApplyHelperSnapshotInternal(const HelperInstallStateSnapshot& snap, uint64_t verify_epoch,
                                              PersistDoneCallback done) {
    if (!snap.valid || snap.auth_generation < EffectiveAuthGeneration())
      return Reject(InstallDecisionKind::kRejectStaleGeneration, done);
    high_water_generation_ = (std::max)(high_water_generation_, snap.auth_generation);
    const uint64_t before_writes = persisted_write_count_;
    PendingIntent pi; pi.kind = IntentKind::kApplyHelper; pi.target_gen = snap.auth_generation;
    pi.verify_epoch = verify_epoch; pi.helper_snap = snap;
    if (done) pi.dones.push_back(std::move(done));
    EnqueuePending(std::move(pi));
    const bool pq = HasPendingWrite() || persisted_write_count_ > before_writes;
    return {InstallDecisionKind::kAccept, pq, pq, false, {}, "ok"};
  }
  void FinalizeIntentEffect(const PendingIntent& pi, bool ok) {
    if (pi.kind == IntentKind::kScanComplete) {
      if (ok && pi.scan_id == active_scan_id_ && !cfg_.primary_profile_slug.empty()) {
        if (pi.helper_snap.valid && pi.helper_snap.auth_generation >= committed_helper_snapshot_.auth_generation)
          committed_helper_snapshot_ = pi.helper_snap;
        committed_scan_observations_ = pi.scan_observations;
        legacy_conflict_slugs_ = pi.computed_legacy_conflicts;
        scan_state_ = ScanCompleteness::kComplete;
      } else if (pi.scan_id == active_scan_id_) {
        scan_state_ = ScanCompleteness::kNotStarted;
      }
    } else if (ok && pi.kind == IntentKind::kApplyHelper) {
      if (pi.helper_snap.valid && pi.helper_snap.auth_generation >= committed_helper_snapshot_.auth_generation)
        committed_helper_snapshot_ = pi.helper_snap;
      if (pi.verify_epoch > refresh_verified_epoch_) refresh_verified_epoch_ = pi.verify_epoch;
    } else if (ok && pi.kind == IntentKind::kConfirmForeign) {
      ClearConfirmedSlugInMemory(pi.arg);
    }
    RecomputeMemoryFlagsFromCommitted();
  }

  void HandlePostDrainRetry() {
    if (!needs_helper_verification() && !has_uncommitted_high_water_generation()) { helper_refresh_retry_count_ = 0; return; }
    if (!helper_refresh_in_flight_ && on_refresh_retry_needed_) {
      ++retry_emit_count_;
      on_refresh_retry_needed_(ComputeHelperRefreshRetryDelayMs(++helper_refresh_retry_count_));
    }
  }
  bool PumpWriteQueue() {
    if (pumping_) return false;
    pumping_ = true;
    bool settled_any = false;
    while (!write_in_flight_ && !write_queue_.empty()) {
      PendingIntent entry = std::move(write_queue_.front()); write_queue_.pop_front();
      InstallSyncConfig candidate = cfg_; std::string err;
      const EvalOutcome out = EvaluateIntentOnCommitted(entry, candidate, &err);
      if (out == EvalOutcome::kReject) {
        if (entry.kind == IntentKind::kScanComplete && entry.scan_id == active_scan_id_) scan_state_ = ScanCompleteness::kNotStarted;
        settled_any = true; for (auto& cb : entry.dones) if (cb) cb(false, err); continue;
      }
      if (out == EvalOutcome::kNoOpOk) {
        FinalizeIntentEffect(entry, true); settled_any = true;
        for (auto& cb : entry.dones) if (cb) cb(true, "unchanged"); continue;
      }
      if (!persist_fn_) {
        cfg_ = std::move(candidate); high_water_generation_ = (std::max)(high_water_generation_, cfg_.auth_generation);
        ++persisted_write_count_; FinalizeIntentEffect(entry, true); settled_any = true;
        for (auto& cb : entry.dones) if (cb) cb(true, {}); continue;
      }
      write_in_flight_ = true; in_flight_candidate_ = std::move(candidate); in_flight_intent_ = std::move(entry);
      persist_fn_(in_flight_candidate_, [this](bool ok, std::string e) { OnPersistFinished(ok, std::move(e)); });
      if (write_in_flight_) break;
      settled_any = true;
    }
    pumping_ = false;
    if (settled_any && !HasPendingWrite()) {
      HandlePostDrainRetry();
      if (CanNotifyDrained()) { FireQueueDrained(); return true; }
    }
    return false;
  }
  void OnPersistFinished(bool ok, std::string error) {
    if (!write_in_flight_) return;
    write_in_flight_ = false;
    PendingIntent finished = std::move(in_flight_intent_);
    if (ok) { cfg_ = std::move(in_flight_candidate_); high_water_generation_ = (std::max)(high_water_generation_, cfg_.auth_generation); ++persisted_write_count_; }
    FinalizeIntentEffect(finished, ok);
    for (auto& cb : finished.dones) if (cb) cb(ok, error);
    const uint64_t retries_before = retry_emit_count_;
    const bool notified = !pumping_ && PumpWriteQueue();
    if (!pumping_ && !HasPendingWrite()) {
      if (retry_emit_count_ == retries_before) HandlePostDrainRetry();
      if (!notified && CanNotifyDrained()) FireQueueDrained();
    }
  }
  bool CanNotifyDrained() const { return !HasPendingWrite() && !needs_helper_verification() && on_queue_drained_; }
  void FireQueueDrained() { ++drain_notify_seq_; on_queue_drained_(); }

  InstallSyncConfig cfg_, in_flight_candidate_;
  bool hydrated_ = false, write_in_flight_ = false, pumping_ = false, helper_refresh_in_flight_ = false;
  uint64_t persisted_write_count_ = 0, high_water_generation_ = 0, scan_generation_ = 0;
  uint64_t next_scan_id_ = 0, active_scan_id_ = 0, drain_notify_seq_ = 0, retry_emit_count_ = 0;
  uint64_t refresh_required_epoch_ = 0, refresh_verified_epoch_ = 0, helper_refresh_started_epoch_ = 0;
  uint32_t helper_refresh_retry_count_ = 0;
  ScanCompleteness scan_state_ = ScanCompleteness::kNotStarted;
  HelperInstallStateSnapshot committed_helper_snapshot_;
  std::vector<std::string> expected_scan_slugs_, paused_foreign_slugs_, legacy_conflict_slugs_;
  std::vector<ProfileScanObservation> active_scan_observations_, committed_scan_observations_;
  PersistFn persist_fn_;
  std::function<void()> on_queue_drained_;
  std::function<void(int64_t)> on_refresh_retry_needed_;
  PendingIntent in_flight_intent_;
  std::deque<PendingIntent> write_queue_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SYNC_INSTALL_CONTROLLER_POLICY_H_
