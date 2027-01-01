#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SYNC_INSTALL_CONTROLLER_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SYNC_INSTALL_CONTROLLER_POLICY_H_

// Pure C++20 single-writer install-wide sync controller engine for PDR-014/016.
// Zero Chromium/OS headers, zero raw pointer arithmetic, clean under
// -Wunsafe-buffer-usage -Werror.

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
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
  bool has_legacy_sync_prefs = false;
  SyncPrefs legacy_sync_prefs{};
};

inline bool IsValidSyncScopeName(std::string_view scope) {
  return scope == "tabs" || scope == "history" || scope == "spaces" ||
         scope == "bookmarks" || scope == "extensions";
}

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

inline constexpr int kMaxImmediateInstallDeferralRetries = 3;
inline constexpr int64_t kInstallDeferralImmediateRetryDelayMs = 50;

enum class TransientInstallDeferralAction {
  kDeferUntilControllerChanged,
  kRetryImmediately,
  kFallbackBackoff,
};

inline TransientInstallDeferralAction DecideTransientInstallDeferralAction(
    int next_consecutive_deferrals,
    bool has_pending_writes,
    bool needs_helper_verification,
    ScanCompleteness scan_state) {
  if (next_consecutive_deferrals > kMaxImmediateInstallDeferralRetries) {
    return TransientInstallDeferralAction::kFallbackBackoff;
  }
  if (!has_pending_writes && !needs_helper_verification) {
    if (scan_state == ScanCompleteness::kComplete) {
      return TransientInstallDeferralAction::kRetryImmediately;
    }
    if (scan_state == ScanCompleteness::kNotStarted) {
      return TransientInstallDeferralAction::kFallbackBackoff;
    }
  }
  return TransientInstallDeferralAction::kDeferUntilControllerChanged;
}

inline bool ShouldResumeDeferredInstallSync(
    bool install_defer_retry_pending,
    bool has_pending_writes,
    bool needs_helper_verification,
    ScanCompleteness scan_state,
    bool effective_enabled,
    bool can_export,
    bool scheduler_signed_in,
    bool session_busy,
    bool install_paused) {
  return install_defer_retry_pending && !has_pending_writes &&
         !needs_helper_verification &&
         scan_state == ScanCompleteness::kComplete && effective_enabled &&
         can_export && scheduler_signed_in && !session_busy && !install_paused;
}

inline bool ShouldArmSyncTimer(bool halted_or_deleted,
                               bool session_busy,
                               bool install_paused,
                               bool install_defer_retry_pending,
                               size_t pending_scope_off_writes,
                               bool feature_enabled,
                               bool enabled,
                               bool can_export) {
  return !halted_or_deleted && !session_busy && !install_paused &&
         !install_defer_retry_pending && pending_scope_off_writes == 0 &&
         feature_enabled && enabled && can_export;
}

inline bool ShouldPauseInstallSync(bool multi_profile_enabled,
                                   bool effective_enabled,
                                   bool should_block_upload,
                                   bool force_pause = false) {
  return multi_profile_enabled && effective_enabled &&
         (force_pause || should_block_upload);
}

enum class OwnerVerifiedSchedulerAction {
  kNone,
  kActivateAuthExpired,
  kActivateAndArm,
  kArmOnly,
};

inline OwnerVerifiedSchedulerAction EvaluateOwnerVerifiedAction(
    std::string_view status_state,
    bool scheduler_signed_in) {
  if (status_state == "signed_out") {
    return OwnerVerifiedSchedulerAction::kNone;
  }
  if (status_state == "paused_reauth") {
    return OwnerVerifiedSchedulerAction::kActivateAuthExpired;
  }
  if (!scheduler_signed_in) {
    return OwnerVerifiedSchedulerAction::kActivateAndArm;
  }
  return OwnerVerifiedSchedulerAction::kArmOnly;
}

enum class InstallChangeAction {
  kDisableFeature,
  kKeepLoginCommitting,
  kSignOutOrRefresh,
  kReconcileAndWake,
};

struct InstallControllerChangeInput {
  bool feature_active = false;
  bool install_hydrated = false;
  bool install_enabled = false;
  bool install_explicitly_disabled = false;
  bool effective_enabled = false;
  uint64_t install_auth_gen = 0;
  bool auth_gen_initialized = false;
  uint64_t last_observed_auth_gen = 0;
  bool is_login_committing = false;
  bool session_busy = false;
  bool can_export = false;
  bool scheduler_signed_in = false;
  bool status_enabled = false;
  bool local_state_loaded = false;
  bool install_paused = false;
  bool install_defer_retry_pending = false;
  bool should_block_upload = false;
  bool has_pending_writes = false;
  bool needs_helper_verification = false;
  ScanCompleteness scan_state = ScanCompleteness::kNotStarted;
  std::string_view install_account_email = {};
  std::string_view in_flight_login_email = {};
  std::string_view session_account_email = {};
};

struct InstallControllerChangePlan {
  InstallChangeAction action = InstallChangeAction::kReconcileAndWake;
  uint64_t next_observed_auth_gen = 0;
  bool install_signed_out = false;
  bool clear_runtime_enabled_halted = false;
  bool should_refresh_local_state = false;
  bool should_arm_timer = false;
  bool should_resume_deferred_sync = false;
};

inline InstallControllerChangePlan EvaluateInstallControllerChange(
    const InstallControllerChangeInput& in) {
  InstallControllerChangePlan plan;
  plan.next_observed_auth_gen =
      (std::max)(in.last_observed_auth_gen, in.install_auth_gen);
  if (!in.feature_active) {
    plan.action = InstallChangeAction::kDisableFeature;
    return plan;
  }
  const bool gen_advanced =
      in.auth_gen_initialized && in.install_auth_gen > in.last_observed_auth_gen;
  const bool login_matches_install =
      !in.install_explicitly_disabled &&
      (in.install_account_email.empty() ||
       (!in.in_flight_login_email.empty() &&
        SyncEmailsEqualIgnoreCase(in.install_account_email,
                                  in.in_flight_login_email)));
  if (in.is_login_committing && login_matches_install) {
    plan.action = InstallChangeAction::kKeepLoginCommitting;
    return plan;
  }
  const bool install_signed_out =
      in.install_hydrated &&
      (!in.install_enabled || in.install_explicitly_disabled);
  const bool local_signed_in = in.scheduler_signed_in || in.can_export ||
                               in.status_enabled ||
                               in.install_defer_retry_pending;
  const bool account_mismatch =
      !in.session_account_email.empty() && !in.install_account_email.empty() &&
      !SyncEmailsEqualIgnoreCase(in.session_account_email,
                                 in.install_account_email);
  const bool need_sign_out =
      (install_signed_out && (local_signed_in || in.is_login_committing)) ||
      (gen_advanced && (install_signed_out || account_mismatch));
  if (need_sign_out) {
    plan.action = InstallChangeAction::kSignOutOrRefresh;
    plan.install_signed_out = install_signed_out;
    plan.should_refresh_local_state = !install_signed_out && !in.session_busy;
    return plan;
  }
  plan.action = InstallChangeAction::kReconcileAndWake;
  plan.clear_runtime_enabled_halted =
      in.install_enabled && !in.install_account_email.empty();
  const bool eff_enabled =
      plan.clear_runtime_enabled_halted
          ? (in.install_hydrated && in.feature_active && in.install_enabled)
          : in.effective_enabled;
  const bool next_install_paused =
      ShouldPauseInstallSync(true, eff_enabled, in.should_block_upload);
  const bool unpaused_now = in.install_paused && !next_install_paused;
  plan.should_refresh_local_state =
      (!in.local_state_loaded ||
       (eff_enabled && !in.scheduler_signed_in && !next_install_paused)) &&
      !in.session_busy;
  plan.should_arm_timer = unpaused_now && in.scheduler_signed_in;
  plan.should_resume_deferred_sync = ShouldResumeDeferredInstallSync(
      in.install_defer_retry_pending, in.has_pending_writes,
      in.needs_helper_verification, in.scan_state, eff_enabled, in.can_export,
      in.scheduler_signed_in, in.session_busy, next_install_paused);
  return plan;
}

enum class LocalProfileAccountAction {
  kActivate,
  kSignOut,
  kPauseBlocked,
};

struct LocalProfileAccountResolution {
  LocalProfileAccountAction action = LocalProfileAccountAction::kSignOut;
  std::string resolved_account_email;
  std::string resolved_state;
  bool inherited_from_install = false;
};

inline LocalProfileAccountResolution ResolveLocalProfileAccountOnLoad(
    bool multi_profile_enabled,
    bool eff_enabled,
    bool install_hydrated,
    const InstallSyncConfig& install_cfg,
    bool should_block_upload,
    std::string_view local_account_email,
    std::string_view local_state) {
  LocalProfileAccountResolution res;
  res.resolved_account_email = ValidateExpectedSyncEmail(local_account_email);
  res.resolved_state = std::string(local_state);
  if (!eff_enabled) {
    res.action = LocalProfileAccountAction::kSignOut;
    return res;
  }
  if (multi_profile_enabled && should_block_upload) {
    res.action = LocalProfileAccountAction::kPauseBlocked;
    return res;
  }
  if (multi_profile_enabled && res.resolved_account_email.empty() &&
      install_hydrated && install_cfg.enabled &&
      !install_cfg.explicitly_disabled) {
    const std::string install_email =
        ValidateExpectedSyncEmail(install_cfg.account_email);
    if (!install_email.empty()) {
      res.resolved_account_email = install_email;
      res.inherited_from_install = true;
      if (res.resolved_state.empty() || res.resolved_state == "signed_out") {
        res.resolved_state = "synced";
      }
    }
  }
  if (!res.resolved_account_email.empty()) {
    res.action = LocalProfileAccountAction::kActivate;
  } else {
    res.action = LocalProfileAccountAction::kSignOut;
  }
  return res;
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

inline constexpr uint32_t kMaxSpaceMoveRetries = 5;
inline int64_t ComputeSpaceMoveRetryDelayMs(uint32_t attempt) {
  switch (attempt) {
    case 0: case 1: return 5000;
    case 2: return 15000; case 3: return 45000; case 4: return 135000;
    default: return 300000;
  }
}
inline bool IsPermanentSpaceMoveError(std::string_view err) {
  return err == "shutting_down" || err == "invalid_account_email" || err == "missing_install_dir" ||
         err == "invalid_profile" || err == "invalid_space_id" || err == "same_bucket" ||
         err == "stale_generation" || err == "account_mismatch" || err == "bucket_mismatch";
}

enum class SwitchOpKind {
  kProbeAccount,
  kProbeProfile,
  kCancelAccountSwitch,
  kConfirmAccountSwitch,
  kConfirmProfileCombine,
  kReconcile,
};

struct InFlightSwitchOp {
  uint64_t op_id = 0;
  SwitchOpKind kind = SwitchOpKind::kReconcile;
  uint64_t auth_generation = 0;
  uint64_t expected_generation = 0;
  std::string from_email;
  std::string to_email;
  std::string profile_dir;
  std::string profile_slug;
  std::string profile_name;
  std::shared_ptr<std::atomic<bool>> cancel_flag;
};

struct PendingSwitchView {
  std::string kind, from_email, to_email, profile_id, profile_name;
  std::string probe = "checking";  // "checking" | "has_data" | "empty" | "failed"
  int device_count = 0;
  bool has_matching_profile = false;
  uint64_t expected_generation = 0;
};

struct SwitchOpFinishPlan {
  bool matched = false;
  SwitchOpKind kind = SwitchOpKind::kReconcile;
  bool should_refresh_now = false;
  int64_t retry_delay_ms = 0;
};

struct PendingSwitchViewSyncPlan {
  bool view_changed = false, should_start_account_probe = false;
  std::optional<PendingSwitchView> next_view;
};

// Projects committed state into `pending_switch_view_`; skips stale snapshots
// while a switch op, helper refresh verification, or config write is pending.
inline PendingSwitchViewSyncPlan PlanPendingSwitchViewSync(
    const InstallSyncConfig& cfg, const HelperInstallStateSnapshot& snap,
    const std::optional<PendingSwitchView>& cur_view,
    bool needs_helper_verification, bool has_in_flight_switch_op, bool has_pending_writes) {
  PendingSwitchViewSyncPlan plan{false, false, cur_view};
  if (needs_helper_verification || has_in_flight_switch_op || has_pending_writes) return plan;
  const PendingSwitchViewAction act = ResolvePendingSwitchViewAction(
      cfg.feature_enabled, cfg.enabled, cfg.auth_generation, cfg.account_email, snap,
      cur_view ? std::string_view(cur_view->kind) : std::string_view(),
      cur_view ? std::string_view(cur_view->from_email) : std::string_view(),
      cur_view ? std::string_view(cur_view->to_email) : std::string_view(),
      cur_view ? cur_view->expected_generation : 0);
  if (act == PendingSwitchViewAction::kClear) {
    plan.view_changed = cur_view.has_value();
    plan.next_view.reset();
  } else if (act == PendingSwitchViewAction::kShowAccount) {
    plan.view_changed = plan.should_start_account_probe = true;
    plan.next_view = PendingSwitchView{
        "account", snap.staged_from_email, snap.staged_to_email, {}, {},
        "checking", 0, false, snap.staged_expected_generation};
  }
  return plan;
}

enum class SwitchActionPlanKind { kReject, kDeferAfterCancelProbe, kStartOp, kCompleteNow };

struct SwitchActionStartPlan {
  SwitchActionPlanKind kind = SwitchActionPlanKind::kReject;
  std::string error, profile_dir, from_email, to_email, profile_name;
  uint64_t expected_generation = 0;
  bool cancel_in_flight_probe = false, update_view = false;
  std::optional<PendingSwitchView> next_view;
};

inline SwitchActionStartPlan PlanCancelAccountSwitchStart(
    const InstallSyncConfig& cfg, const std::optional<InFlightSwitchOp>& cur_op, bool has_deferred) {
  SwitchActionStartPlan plan;
  if (cur_op && (cur_op->kind == SwitchOpKind::kProbeAccount || cur_op->kind == SwitchOpKind::kProbeProfile)) {
    if (has_deferred) { plan.error = "switch_action_busy"; return plan; }
    plan.kind = SwitchActionPlanKind::kDeferAfterCancelProbe;
    plan.cancel_in_flight_probe = true;
    return plan;
  }
  plan.kind = SwitchActionPlanKind::kStartOp;
  plan.profile_dir = cfg.primary_profile_slug.empty() ? std::string(kDefaultChromiumProfileDir) : cfg.primary_profile_slug;
  return plan;
}

inline SwitchActionStartPlan PlanConfirmAccountSwitchStart(
    const std::optional<PendingSwitchView>& cur_view, const std::optional<InFlightSwitchOp>& cur_op,
    bool has_deferred, std::string_view requesting_profile_dir, bool confirm,
    std::string_view from_email, std::string_view to_email) {
  SwitchActionStartPlan plan;
  const std::string fe = ValidateExpectedSyncEmail(from_email), te = ValidateExpectedSyncEmail(to_email);
  if (!confirm || fe.empty() || te.empty() || SyncEmailsEqualIgnoreCase(fe, te) ||
      !cur_view || cur_view->kind != "account" ||
      !SyncEmailsEqualIgnoreCase(cur_view->from_email, fe) || !SyncEmailsEqualIgnoreCase(cur_view->to_email, te)) {
    plan.error = "confirm_account_switch_mismatch"; return plan;
  }
  plan.from_email = fe; plan.to_email = te; plan.expected_generation = cur_view->expected_generation;
  if (cur_op && (cur_op->kind == SwitchOpKind::kProbeAccount || cur_op->kind == SwitchOpKind::kProbeProfile)) {
    if (has_deferred) { plan.error = "switch_action_busy"; return plan; }
    plan.kind = SwitchActionPlanKind::kDeferAfterCancelProbe;
    plan.cancel_in_flight_probe = true;
    return plan;
  }
  plan.kind = SwitchActionPlanKind::kStartOp;
  plan.profile_dir = !MapProfileDirToSyncSlug(requesting_profile_dir).empty()
                         ? std::string(requesting_profile_dir) : std::string(kDefaultChromiumProfileDir);
  return plan;
}

inline SwitchActionStartPlan PlanProbeProfileCombineStart(
    const InstallSyncConfig& cfg, const std::optional<PendingSwitchView>& cur_view,
    std::string_view profile_dir, std::string_view profile_name) {
  SwitchActionStartPlan plan;
  if (!cfg.enabled || cfg.account_email.empty()) { plan.error = "sync_not_enabled"; return plan; }
  if (cur_view && cur_view->kind == "account") { plan.error = "account_switch_pending"; return plan; }
  const ProfileBucketBinding* b = FindProfileBucketBinding(cfg, profile_dir);
  if (!b || !b->foreign_account_paused || MapProfileDirToSyncSlug(profile_dir).empty()) {
    plan.error = "profile_not_paused_mismatch"; return plan;
  }
  const std::string vn = profile_name.empty() ? std::string() : ValidateSyncProfileNameArg(profile_name);
  plan.kind = SwitchActionPlanKind::kStartOp;
  plan.profile_dir = std::string(profile_dir); plan.from_email = b->foreign_account_email;
  plan.to_email = cfg.account_email; plan.profile_name = vn; plan.expected_generation = cfg.auth_generation;
  plan.update_view = true;
  plan.next_view = PendingSwitchView{
      "profile", b->foreign_account_email, cfg.account_email, std::string(profile_dir),
      vn.empty() ? std::string(profile_dir) : vn, "checking", 0, false, cfg.auth_generation};
  return plan;
}

inline SwitchActionStartPlan PlanCancelProfileCombine(
    const std::optional<PendingSwitchView>& cur_view, const std::optional<InFlightSwitchOp>& cur_op,
    std::string_view profile_dir) {
  SwitchActionStartPlan plan;
  if (cur_op) {
    if (cur_op->kind == SwitchOpKind::kConfirmProfileCombine) { plan.error = "confirm_in_flight"; return plan; }
    if (cur_op->kind == SwitchOpKind::kProbeProfile) plan.cancel_in_flight_probe = true;
  }
  plan.kind = SwitchActionPlanKind::kCompleteNow;
  if (cur_view && cur_view->kind == "profile" &&
      (profile_dir.empty() || cur_view->profile_id == profile_dir)) {
    plan.update_view = true;
    plan.next_view.reset();
  }
  return plan;
}

inline SwitchActionStartPlan PlanConfirmProfileCombineStart(
    const InstallSyncConfig& cfg, const std::optional<PendingSwitchView>& cur_view,
    const std::optional<InFlightSwitchOp>& cur_op, bool has_deferred,
    std::string_view profile_dir, bool confirm, std::string_view expected_email) {
  SwitchActionStartPlan plan;
  const std::string ve = ValidateExpectedSyncEmail(expected_email);
  const ProfileBucketBinding* b = FindProfileBucketBinding(cfg, profile_dir);
  if (!confirm || MapProfileDirToSyncSlug(profile_dir).empty() || ve.empty() ||
      cfg.account_email.empty() || !SyncEmailsEqualIgnoreCase(ve, cfg.account_email) ||
      !cur_view || cur_view->kind != "profile" || cur_view->profile_id != profile_dir ||
      !b || !b->foreign_account_paused) {
    plan.error = "confirm_profile_combine_invalid_args"; return plan;
  }
  plan.profile_dir = std::string(profile_dir); plan.to_email = ve; plan.expected_generation = cfg.auth_generation;
  if (cur_op && cur_op->kind == SwitchOpKind::kProbeProfile) {
    if (has_deferred) { plan.error = "switch_action_busy"; return plan; }
    plan.kind = SwitchActionPlanKind::kDeferAfterCancelProbe;
    plan.cancel_in_flight_probe = true;
    return plan;
  }
  plan.kind = SwitchActionPlanKind::kStartOp;
  return plan;
}

struct SwitchHelperOpOutcomePlan {
  bool need_clear_tombstones = false, finish_op_ok = false, update_view = false, rpc_ok = false;
  std::string reconcile_confirmed_slug, reconcile_confirmed_email, rpc_error;
  std::optional<PendingSwitchView> next_view;
};

inline SwitchHelperOpOutcomePlan PlanSwitchHelperOpOutcome(
    const InFlightSwitchOp& op, const SyncStatusInfo& st,
    const std::optional<PendingSwitchView>& cur_view, bool can_clear_tombstones) {
  SwitchHelperOpOutcomePlan plan;
  const bool ok = (st.state == "ok");
  if ((op.kind == SwitchOpKind::kConfirmAccountSwitch || op.kind == SwitchOpKind::kConfirmProfileCombine) && ok) {
    if (can_clear_tombstones) { plan.need_clear_tombstones = true; return plan; }
    plan.rpc_error = "tombstone_clear_failed"; return plan;
  }
  plan.finish_op_ok = plan.rpc_ok = ok;
  if (!ok) plan.rpc_error = st.message;
  if (op.kind == SwitchOpKind::kReconcile && ok && st.reconcile_committed) {
    plan.reconcile_confirmed_slug = st.reconcile_confirm_profile;
    plan.reconcile_confirmed_email = st.reconcile_account_email;
  } else if (op.kind == SwitchOpKind::kProbeAccount && cur_view && cur_view->kind == "account" &&
             SyncEmailsEqualIgnoreCase(cur_view->from_email, op.from_email) &&
             SyncEmailsEqualIgnoreCase(cur_view->to_email, op.to_email)) {
    PendingSwitchView next = *cur_view;
    next.probe = ok ? st.probe_state : "failed"; next.device_count = ok ? st.probe_device_count : 0;
    plan.update_view = true; plan.next_view = std::move(next);
  } else if (op.kind == SwitchOpKind::kProbeProfile && cur_view && cur_view->kind == "profile" &&
             cur_view->profile_id == op.profile_dir) {
    PendingSwitchView next = *cur_view;
    next.probe = ok ? st.probe_state : "failed"; next.device_count = ok ? st.probe_device_count : 0;
    next.has_matching_profile = ok && st.probe_has_matching_profile;
    plan.update_view = true; plan.next_view = std::move(next);
  } else if (op.kind == SwitchOpKind::kCancelAccountSwitch && ok) {
    plan.update_view = true; plan.next_view.reset();
  }
  return plan;
}

struct ConfirmTombstonesOutcomePlan {
  bool finish_op_ok = false, clear_view = false, enable_sync_after = false, rpc_ok = false;
  std::string rpc_error;
};

inline ConfirmTombstonesOutcomePlan PlanConfirmTombstonesOutcome(
    const InFlightSwitchOp& op, bool tombstones_ok, std::string_view tombstones_error, bool cfg_enabled) {
  ConfirmTombstonesOutcomePlan plan;
  if (!tombstones_ok) {
    plan.rpc_error = tombstones_error.empty() ? "tombstone_clear_failed" : std::string(tombstones_error);
    return plan;
  }
  plan.finish_op_ok = plan.clear_view = plan.rpc_ok = true;
  plan.enable_sync_after = (op.kind == SwitchOpKind::kConfirmAccountSwitch && !cfg_enabled);
  return plan;
}

class InstallSyncControllerCore {
 public:
  using PersistDoneCallback = std::function<void(bool ok, std::string error)>;
  using PersistFn = std::function<void(const InstallSyncConfig&, PersistDoneCallback)>;
  using UnlinkHelperFn = std::function<void(const std::string&, const std::string&, const std::string&, PersistDoneCallback)>;
  using MoveSpaceDoneCallback = std::function<void(bool ok, std::string error, int64_t owner_updated_at_ms)>;
  using MoveSpaceHelperFn = std::function<void(uint64_t, uint64_t, const std::string&, const SyncMoveSpaceArgs&,
                                               const std::string&, std::shared_ptr<std::atomic<bool>>, MoveSpaceDoneCallback)>;
  using CreateLocalProfileFn = std::function<void(const MissingLocalProfilePlanItem&, const std::string&, uint64_t,
                                                  std::function<void(bool, std::string, std::string)>)>;
  using MutateFn = std::function<bool(InstallSyncConfig&)>;
  static constexpr uint32_t kMaxProfileProvisionFailures = 5;

  InstallSyncControllerCore() = default;
  explicit InstallSyncControllerCore(PersistFn fn) : persist_fn_(std::move(fn)) {}

  void SetPersistFn(PersistFn fn) { persist_fn_ = std::move(fn); }
  void SetUnlinkHelperFn(UnlinkHelperFn fn) { unlink_helper_fn_ = std::move(fn); }
  void SetMoveSpaceHelperFn(MoveSpaceHelperFn fn) { move_space_helper_fn_ = std::move(fn); }
  void SetMoveSpaceRetryCallback(std::function<void(int64_t)> cb) { on_space_move_retry_needed_ = std::move(cb); }
  void SetMoveSpaceCompletedCallback(std::function<void(const std::string&, const std::string&)> cb) { on_space_move_completed_ = std::move(cb); }
  void SetMoveSpaceStateChangedCallback(std::function<void()> cb) { on_space_move_state_changed_ = std::move(cb); }
  void SetMoveSpaceClearedCallback(std::function<void()> cb) { on_space_moves_cleared_ = std::move(cb); }
  void SetCreateLocalProfileFn(CreateLocalProfileFn fn) { create_local_profile_fn_ = std::move(fn); }
  void SetProfileProvisionRetryCallback(std::function<void(int64_t)> cb) { on_provision_retry_needed_ = std::move(cb); }
  void SetProvisionedProfileBoundCallback(std::function<void(const std::string&, const std::string&)> cb) { on_profile_bound_ = std::move(cb); }
  void SetNowMsFn(std::function<int64_t()> fn) { now_ms_fn_ = std::move(fn); }
  void SetQueueDrainedCallback(std::function<void()> cb) { on_queue_drained_ = std::move(cb); }
  void SetRefreshRetryCallback(std::function<void(int64_t)> cb) { on_refresh_retry_needed_ = std::move(cb); }
  void SetScanRetryCallback(std::function<void(int64_t)> cb) { on_scan_retry_needed_ = std::move(cb); }
  bool shutting_down() const { return shutting_down_; }
  void MarkShuttingDown() {
    shutting_down_ = true;
    CancelInFlightSwitchOpIfAny();
    ClearSpaceMoves("shutting_down");
    if (pumping_) return;
    while (!write_queue_.empty()) {
      PendingIntent pi = std::move(write_queue_.front()); write_queue_.pop_front();
      for (auto& cb : pi.dones) if (cb) cb(false, "shutting_down");
    }
  }
  const InstallSyncConfig& config() const { return cfg_; }
  const HelperInstallStateSnapshot& committed_helper_snapshot() const { return committed_helper_snapshot_; }
  size_t active_scan_observation_count() const { return active_scan_observations_.size(); }
  size_t expected_scan_slug_count() const { return expected_scan_slugs_.size(); }
  bool hydrated() const { return hydrated_; }
  SyncPrefs EffectiveSyncPrefs(std::string_view local_profile_dir) const {
    SyncPrefs p;
    p.profile_id = std::string(local_profile_dir);
    if (!hydrated_) return p;
    p.feature_enabled = cfg_.feature_enabled;
    p.enabled = cfg_.enabled;
    p.tabs = cfg_.tabs; p.history = cfg_.history; p.spaces = cfg_.spaces;
    p.bookmarks = cfg_.bookmarks; p.extensions = cfg_.extensions;
    return p;
  }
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
    if (will_rerun) {
      helper_refresh_started_epoch_ = refresh_required_epoch_;
      return {HelperRefreshAction::kDispatchNow, 0};
    }
    if (snap.valid) (void)ApplyHelperSnapshotInternal(snap, completed_epoch, {});
    if (HasPendingWrite()) return {HelperRefreshAction::kNone, 0};
    if (needs_helper_verification() || has_uncommitted_high_water_generation() ||
        has_pending_auth_on_disk()) {
      if (retry_emit_count_ != retries_before) return {HelperRefreshAction::kNone, 0};
      return {HelperRefreshAction::kScheduleRetry, ComputeHelperRefreshRetryDelayMs(++helper_refresh_retry_count_)};
    }
    helper_refresh_retry_count_ = 0;
    if (CanDispatchSpaceMoveNow()) (void)PumpSpaceMoves();
    if (was_unverified && drain_notify_seq_ == notify_before && CanNotifyDrained()) FireQueueDrained();
    return {HelperRefreshAction::kNone, 0};
  }
  const std::optional<InFlightSwitchOp>& in_flight_switch_op() const { return in_flight_switch_op_; }
  bool has_in_flight_switch_op() const { return in_flight_switch_op_.has_value(); }
  bool has_pending_auth_on_disk() const {
    return committed_helper_snapshot_.valid && committed_helper_snapshot_.has_pending_auth;
  }
  bool NeedsPendingAuthReconcile() const {
    return hydrated_ && !shutting_down_ && !in_flight_switch_op_.has_value() &&
           !HasPendingWrite() && has_pending_auth_on_disk();
  }
  void CancelInFlightSwitchOpIfAny() {
    if (in_flight_switch_op_ && in_flight_switch_op_->cancel_flag) {
      in_flight_switch_op_->cancel_flag->store(true, std::memory_order_release);
    }
  }
  std::optional<InFlightSwitchOp> BeginSwitchOp(
      SwitchOpKind kind,
      std::string_view from_email = {},
      std::string_view to_email = {},
      std::string_view profile_dir = {},
      std::string_view profile_name = {},
      uint64_t expected_generation = 0,
      std::string* out_error = nullptr) {
    auto fail = [&](const char* e) -> std::optional<InFlightSwitchOp> {
      if (out_error) *out_error = e;
      return std::nullopt;
    };
    if (shutting_down_) return fail("shutting_down");
    if (!hydrated_) return fail("not_hydrated");
    if (in_flight_switch_op_.has_value()) return fail("switch_op_in_flight");
    if (kind != SwitchOpKind::kReconcile && has_pending_auth_on_disk()) {
      return fail("pending_auth_reconcile_required");
    }
    if (kind == SwitchOpKind::kConfirmAccountSwitch ||
        kind == SwitchOpKind::kConfirmProfileCombine ||
        kind == SwitchOpKind::kReconcile) {
      ClearSpaceMoves("switch_op_started");
    }
    InFlightSwitchOp op;
    op.op_id = ++next_switch_op_id_;
    op.kind = kind;
    op.auth_generation = EffectiveAuthGeneration();
    op.expected_generation = expected_generation;
    op.from_email = std::string(from_email);
    op.to_email = std::string(to_email);
    op.profile_dir = std::string(profile_dir);
    op.profile_slug = profile_dir.empty() ? std::string() : MapProfileDirToSyncSlug(profile_dir);
    op.profile_name = std::string(profile_name);
    op.cancel_flag = std::make_shared<std::atomic<bool>>(false);
    in_flight_switch_op_ = op;
    return op;
  }
  SwitchOpFinishPlan FinishSwitchOp(uint64_t op_id,
                                    bool ok,
                                    std::string_view confirmed_slug = {},
                                    std::string_view confirmed_email = {}) {
    SwitchOpFinishPlan plan;
    if (!in_flight_switch_op_.has_value() || in_flight_switch_op_->op_id != op_id) {
      return plan;
    }
    plan.matched = true;
    plan.kind = in_flight_switch_op_->kind;
    if (ok) {
      if (plan.kind == SwitchOpKind::kConfirmAccountSwitch) {
        ClearConfirmedSlugInMemory(in_flight_switch_op_->profile_slug,
                                   in_flight_switch_op_->to_email);
      } else if (plan.kind == SwitchOpKind::kConfirmProfileCombine) {
        ClearConfirmedSlugInMemory(in_flight_switch_op_->profile_slug);
      } else if (plan.kind == SwitchOpKind::kReconcile &&
                 !confirmed_slug.empty() && !confirmed_email.empty()) {
        ClearConfirmedSlugInMemory(confirmed_slug, confirmed_email);
      }
    }
    // Raise refresh barrier BEFORE releasing the serial switch slot so
    // ShouldBlockUpload stays true seamlessly until the fresh snapshot commits.
    ++refresh_required_epoch_;
    in_flight_switch_op_.reset();
    if (plan.kind == SwitchOpKind::kReconcile && !ok) {
      plan.should_refresh_now = false;
      plan.retry_delay_ms = ComputeHelperRefreshRetryDelayMs(++helper_refresh_retry_count_);
      return plan;
    }
    plan.should_refresh_now = true;
    return plan;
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
    EnqueuePendingHelperUnlinksFromCommitted();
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
  void CancelProfileScan(uint64_t scan_id, bool schedule_retry = false) {
    if (scan_state_ == ScanCompleteness::kInProgress && !HasPendingScanCommit() && scan_id == active_scan_id_) {
      scan_state_ = ScanCompleteness::kNotStarted; expected_scan_slugs_.clear(); active_scan_observations_.clear();
      if (schedule_retry) {
        EmitScanRetry();
        if (CanNotifyDrained()) FireQueueDrained();
      }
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
      if (IsUnlinkedRemoteDeleteActiveForAccount(cfg_, *ex) || IsBindingBlockedByObservedIndex(*ex))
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
  BrowserWideSignOutPlan SignOutBrowserWide(
      PersistDoneCallback done = {},
      std::optional<uint64_t> min_target_gen = std::nullopt) {
    const uint64_t eff = EffectiveAuthGeneration();
    if (min_target_gen.has_value() && *min_target_gen > 0 && eff > *min_target_gen) {
      if (done) done(false, "stale_generation");
      return BrowserWideSignOutPlan{0, cfg_.last_synced_email, {}};
    }
    const uint64_t target_gen = min_target_gen.has_value() ? *min_target_gen : (eff + 1);
    high_water_generation_ = (std::max)(high_water_generation_, target_gen);
    ClearSpaceMoves("sign_out");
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
    if (shutting_down_) return Reject(InstallDecisionKind::kRejectStaleGeneration, done, {}, "shutting_down");
    if (expected_gen < EffectiveAuthGeneration()) return Reject(InstallDecisionKind::kRejectStaleGeneration, done);
    PendingIntent pi; pi.kind = IntentKind::kUnlinkRemote; pi.target_gen = expected_gen; pi.dir = std::string(bucket_id);
    if (done) pi.dones.push_back(std::move(done));
    EnqueuePending(std::move(pi));
    return {InstallDecisionKind::kAccept, true, true, false, std::string(bucket_id), "unlinked_remote_delete"};
  }
  InstallDecision ObserveProfileIndex(const InboxProfileIndexDoc& index, uint64_t observed_auth_gen,
                                      std::string_view account_email = {}, PersistDoneCallback done = {}) {
    if (shutting_down_) return Reject(InstallDecisionKind::kRejectStaleGeneration, done, {}, "shutting_down");
    if (index.primary_profile_id.empty() || ValidateSyncProfileId(index.primary_profile_id).empty())
      return Reject(InstallDecisionKind::kRejectInvalidProfile, done, {}, "invalid_profile_index");
    if (observed_auth_gen < EffectiveAuthGeneration() || has_uncommitted_high_water_generation())
      return Reject(InstallDecisionKind::kRejectStaleGeneration, done);
    const std::string eff_email = ValidateExpectedSyncEmail(account_email);
    if (eff_email.empty() || cfg_.account_email.empty())
      return Reject(InstallDecisionKind::kRejectStaleGeneration, done, {}, "missing_account_email");
    if (!SyncEmailsEqualIgnoreCase(eff_email, cfg_.account_email))
      return Reject(InstallDecisionKind::kRejectStaleGeneration, done, {}, "account_mismatch");
    const bool same_acct = observed_profile_index_.has_value() && !observed_profile_index_->account_email.empty() &&
                           SyncEmailsEqualIgnoreCase(observed_profile_index_->account_email, eff_email);
    if (same_acct && index.updated_at_ms < observed_profile_index_->doc.updated_at_ms)
      return Reject(InstallDecisionKind::kRejectStaleGeneration, done, {}, "stale_profile_index");
    const bool index_advanced = !same_acct || index.updated_at_ms > observed_profile_index_->doc.updated_at_ms;
    InboxProfileIndexDoc merged = index;
    if (same_acct) {
      for (const auto& prev : observed_profile_index_->doc.profiles) {
        if (prev.deleted_at_ms <= 0) continue;
        const int64_t pts = SyncLwwEffectiveTs(prev.updated_at_ms, prev.deleted_at_ms);
        bool found = false;
        for (auto& cur : merged.profiles) {
          if (!install_sync_detail::BucketIdEqualsIgnoreCase(cur.id, prev.id)) continue;
          found = true;
          const int64_t cts = SyncLwwEffectiveTs(cur.updated_at_ms, cur.deleted_at_ms);
          if (pts > cts || (pts == cts && cur.deleted_at_ms <= 0)) cur = prev;
          break;
        }
        if (!found) merged.profiles.push_back(prev);
      }
      for (const auto& prev_so : observed_profile_index_->doc.space_owners) {
        InboxSpaceOwnerEntry norm_prev = prev_so;
        if (install_sync_detail::BucketIdEqualsIgnoreCase(norm_prev.profile_id, kPrimarySyncBucketId) &&
            !merged.primary_profile_id.empty()) {
          norm_prev.profile_id = merged.primary_profile_id;
        }
        const int64_t pts = SyncLwwEffectiveTs(norm_prev.updated_at_ms, norm_prev.deleted_at_ms);
        bool found = false;
        for (auto& cur_so : merged.space_owners) {
          if (cur_so.space_id != norm_prev.space_id) continue;
          found = true;
          const int64_t cts = SyncLwwEffectiveTs(cur_so.updated_at_ms, cur_so.deleted_at_ms);
          if (pts > cts || (pts == cts && norm_prev.deleted_at_ms > 0 && cur_so.deleted_at_ms <= 0)) cur_so = norm_prev;
          break;
        }
        if (!found) merged.space_owners.push_back(norm_prev);
      }
    }
    observed_profile_index_ = ObservedProfileIndex{eff_email, observed_auth_gen, std::move(merged)};
    if (index_advanced) {
      for (auto& s : provision_slots_)
        if (!s.in_flight && SyncEmailsEqualIgnoreCase(s.account_email, eff_email)) {
          s.consecutive_failures = 0; s.next_retry_after_ms = 0;
        }
    }
    std::vector<std::string> targets;
    auto scan = [&](const std::vector<ProfileBucketBinding>& bs) {
      for (const auto& b : bs) {
        if (!IsBindingRemoteDeletedInIndex(b, observed_profile_index_->doc)) continue;
        const bool is_prim = b.is_primary || install_sync_detail::BucketIdEqualsIgnoreCase(b.bucket_id, kPrimarySyncBucketId);
        if (!IsUnlinkedRemoteDeleteActiveForAccount(cfg_, b) ||
            (!is_prim && IsHelperUnlinkPending(cfg_, b.bucket_id, eff_email)))
          AddUniqueSlug(targets, b.bucket_id);
      }
    };
    scan(cfg_.bucket_bindings);
    if (write_in_flight_) scan(in_flight_candidate_.bucket_bindings);
    if (targets.empty()) {
      PumpMissingLocalProfiles();
      if (done) done(true, "ok");
      return {InstallDecisionKind::kAccept, false, false, false, {}, "ok"};
    }
    std::vector<PendingIntent*> existing;
    std::vector<std::string> fresh_targets;
    for (const auto& bid : targets) {
      if (PendingIntent* ex = FindPendingUnlinkIntent(bid, eff_email)) {
        if (std::find(existing.begin(), existing.end(), ex) == existing.end()) existing.push_back(ex);
      } else {
        fresh_targets.push_back(bid);
      }
    }
    const size_t slots = existing.size() + (fresh_targets.empty() ? 0u : 1u);
    struct Barrier { size_t rem; bool all_ok = true; std::string first_err; PersistDoneCallback cb; };
    auto bar = done ? std::make_shared<Barrier>(Barrier{slots, true, {}, std::move(done)}) : nullptr;
    auto make_slot = [&]() -> PersistDoneCallback {
      if (!bar) return {};
      return [bar](bool ok, std::string err) {
        if (!ok) { bar->all_ok = false; if (bar->first_err.empty()) bar->first_err = std::move(err); }
        if (--bar->rem == 0 && bar->cb) bar->cb(bar->all_ok, std::move(bar->first_err));
      };
    };
    for (PendingIntent* ex : existing) if (bar) ex->dones.push_back(make_slot());
    if (!fresh_targets.empty()) {
      PendingIntent pi; pi.kind = IntentKind::kUnlinkRemote; pi.target_gen = observed_auth_gen;
      pi.dir = fresh_targets.front(); pi.obs_email = eff_email; pi.batch_buckets = std::move(fresh_targets);
      if (bar) pi.dones.push_back(make_slot());
      EnqueuePending(std::move(pi));
    }
    PumpMissingLocalProfiles();
    return {HasPendingWrite() ? InstallDecisionKind::kDeferWritePending : InstallDecisionKind::kAccept,
            true, true, false, targets.front(), "unlinked_remote_delete"};
  }
  bool ShouldHoldRemoteSpace(std::string_view local_profile_dir, std::string_view space_id,
                             const InboxProfileIndexDoc* observed_index = nullptr) const {
    const InboxProfileIndexDoc* idx = observed_index;
    if (IsObservedIndexForCurrentAccount(cfg_) &&
        (!observed_index || observed_index->updated_at_ms <= observed_profile_index_->doc.updated_at_ms)) {
      idx = &observed_profile_index_->doc;
    }
    return idx ? ShouldHoldRemoteSpaceForOwnerIsolation(cfg_, local_profile_dir, *idx, space_id) : false;
  }
  bool ShouldFilterRemoteSpacePatchEntry(std::string_view local_profile_dir, std::string_view space_id,
                                         bool is_tombstone, const InboxProfileIndexDoc* observed_index = nullptr) const {
    if (is_tombstone || space_id.empty()) return false;
    return ShouldHoldRemoteSpace(local_profile_dir, space_id, observed_index);
  }
  std::map<std::string, int64_t> CollectAuthoritativelyOwnedSpaces(
      std::string_view local_profile_dir, const InboxProfileIndexDoc* observed_index = nullptr) const {
    const InboxProfileIndexDoc* idx = observed_index;
    if (IsObservedIndexForCurrentAccount(cfg_) &&
        (!observed_index || observed_index->updated_at_ms <= observed_profile_index_->doc.updated_at_ms)) {
      idx = &observed_profile_index_->doc;
    }
    return idx ? CollectAuthoritativelyOwnedSpacesForProfile(cfg_, local_profile_dir, *idx)
               : std::map<std::string, int64_t>{};
  }
  void PumpMissingLocalProfiles() {
    if (!create_local_profile_fn_ || shutting_down_ || !hydrated_ || !cfg_.feature_enabled || !cfg_.enabled ||
        has_uncommitted_high_water_generation() || scan_state_ != ScanCompleteness::kComplete ||
        !IsObservedIndexForCurrentAccount(cfg_) || cfg_.account_email.empty())
      return;
    const std::string email = cfg_.account_email;
    const uint64_t gen = EffectiveAuthGeneration();
    const int64_t now = NowMs();
    if (last_provision_pump_gen_ != gen) {
      for (auto& s : provision_slots_) {
        s.consecutive_failures = 0; s.next_retry_after_ms = 0;
        if (!s.in_flight) { s.created_local_dir.clear(); s.created_auth_gen = 0; }
      }
      last_provision_pump_gen_ = gen;
    }
    provision_slots_.erase(std::remove_if(provision_slots_.begin(), provision_slots_.end(), [&](const ProfileProvisionSlot& s) {
      return !s.in_flight && !SyncEmailsEqualIgnoreCase(s.account_email, email);
    }), provision_slots_.end());
    const auto missing = ComputeMissingRemoteProfiles(
        cfg_, write_in_flight_ ? &in_flight_candidate_ : nullptr, observed_profile_index_->doc, email);
    int64_t earliest_future_retry_ms = 0;
    for (const auto& item : missing) {
      if (IsBucketBoundLocally(cfg_, item.bucket_id)) continue;
      ProfileProvisionSlot& slot = UpsertProvisionSlot(email, item.bucket_id);
      if (slot.in_flight || slot.consecutive_failures >= kMaxProfileProvisionFailures) continue;
      if (slot.next_retry_after_ms > 0 && now < slot.next_retry_after_ms) {
        if (earliest_future_retry_ms == 0 || slot.next_retry_after_ms < earliest_future_retry_ms)
          earliest_future_retry_ms = slot.next_retry_after_ms;
        continue;
      }
      slot.in_flight = true;
      const std::string bid = item.bucket_id;
      if (!slot.created_local_dir.empty() && slot.created_auth_gen == gen &&
          FindProfileBucketBinding(cfg_, slot.created_local_dir) == nullptr &&
          (!write_in_flight_ || FindProfileBucketBinding(in_flight_candidate_, slot.created_local_dir) == nullptr)) {
        EnqueueProvisionedBind(bid, email, gen, slot.created_local_dir);
        continue;
      }
      slot.created_local_dir.clear();
      slot.created_auth_gen = 0;
      create_local_profile_fn_(item, email, gen, [this, bid, email, gen](bool ok, std::string local_dir, std::string err) {
        OnLocalProfileProvisioned(bid, email, gen, ok, std::move(local_dir), std::move(err));
      });
    }
    if (earliest_future_retry_ms > now && on_provision_retry_needed_ && !shutting_down_)
      on_provision_retry_needed_(earliest_future_retry_ms - now);
  }
  bool CanApplySyncInboxResult(std::string_view local_profile_dir, uint64_t op_auth_generation,
                               const InboxProfileIndexDoc* observed_index = nullptr) const {
    if (shutting_down_ || !cfg_.feature_enabled || !cfg_.enabled ||
        has_uncommitted_high_water_generation() || op_auth_generation != EffectiveAuthGeneration()) return false;
    const std::string slug = MapProfileDirToSyncSlug(local_profile_dir);
    if (slug.empty() || IsForeignPausedSlug(slug, {}) || IsLegacyConflictSlug(slug)) return false;
    if (const ProfileBucketBinding* b = FindProfileBucketBinding(cfg_, local_profile_dir)) {
      if (IsUnlinkedRemoteDeleteActiveForAccount(cfg_, *b) || b->foreign_account_paused ||
          b->legacy_root_conflict_paused ||
          (observed_index && IsBindingRemoteDeletedInIndex(*b, *observed_index)) || IsBindingBlockedByObservedIndex(*b))
        return false;
    } else if (cfg_.primary_profile_slug.empty() ||
               !install_sync_detail::BucketIdEqualsIgnoreCase(slug, cfg_.primary_profile_slug)) {
      return false;
    }
    return true;
  }
  InstallDecision SetFeatureEnabled(bool enabled, PersistDoneCallback done = {}) {
    if (!hydrated_) return Reject(InstallDecisionKind::kDeferScanIncomplete, done, {}, "not_hydrated");
    if (!enabled) ClearSpaceMoves("feature_disabled");
    PendingIntent pi; pi.kind = IntentKind::kSetFeatureEnabled; pi.bool_arg = enabled;
    return EnqueuePrefIntent(std::move(pi), std::move(done));
  }
  InstallDecision SetScope(std::string_view scope, bool enabled, PersistDoneCallback done = {}) {
    if (!hydrated_) return Reject(InstallDecisionKind::kDeferScanIncomplete, done, {}, "not_hydrated");
    if (!IsValidSyncScopeName(scope)) return Reject(InstallDecisionKind::kRejectInvalidProfile, done, {}, "invalid_scope");
    if (!HasPendingWrite() && !cfg_.feature_enabled)
      return Reject(InstallDecisionKind::kRejectInvalidProfile, done, {}, "sync_feature_disabled");
    if (scope == "spaces" && !enabled) ClearSpaceMoves("spaces_scope_disabled");
    PendingIntent pi; pi.kind = IntentKind::kSetScope; pi.arg = std::string(scope); pi.bool_arg = enabled;
    return EnqueuePrefIntent(std::move(pi), std::move(done));
  }
  InstallDecision SetSyncEnabled(bool enabled, uint64_t expected_auth_gen,
                                 PersistDoneCallback done = {},
                                 std::string_view account_email = {}) {
    if (!hydrated_) return Reject(InstallDecisionKind::kDeferScanIncomplete, done, {}, "not_hydrated");
    const std::string valid_email = ValidateExpectedSyncEmail(account_email);
    if (enabled) {
      if (valid_email.empty() || !IsLoginCommitAllowedAtEnqueue(expected_auth_gen, valid_email))
        return Reject(InstallDecisionKind::kRejectStaleGeneration, done, {}, "stale_generation");
      if (!HasPendingWrite()) {
        if (!cfg_.feature_enabled)
          return Reject(InstallDecisionKind::kRejectInvalidProfile, done, {}, "sync_feature_disabled");
        if (!cfg_.account_email.empty() && !SyncEmailsEqualIgnoreCase(cfg_.account_email, valid_email))
          return Reject(InstallDecisionKind::kRejectStaleGeneration, done, {}, "stale_generation");
      }
    } else if (expected_auth_gen != EffectiveAuthGeneration()) {
      return Reject(InstallDecisionKind::kRejectStaleGeneration, done, {}, "stale_generation");
    } else {
      ClearSpaceMoves("sync_disabled");
    }
    PendingIntent pi; pi.kind = IntentKind::kSetSyncEnabled;
    pi.target_gen = expected_auth_gen; pi.bool_arg = enabled; pi.obs_email = valid_email;
    return EnqueuePrefIntent(std::move(pi), std::move(done));
  }
  size_t pending_space_move_count() const { return space_moves_.size(); }
  size_t in_flight_space_move_count() const {
    size_t n = 0; for (const auto& m : space_moves_) if (m.in_flight) ++n; return n;
  }
  size_t active_space_move_helper_count() const { return active_space_move_helpers_.size(); }
  const std::string& last_space_move_error() const { return last_space_move_error_; }

  bool QueueSpaceMove(std::string_view space_id, std::string_view from_dir, std::string_view to_dir,
                      std::optional<int64_t> now_ms = std::nullopt) {
    if (!IsSpaceMoveEffectivelyEnabled() || !install_sync_detail::IsValidIndexSpaceId(space_id)) return false;
    const std::string from_slug = MapProfileDirToSyncSlug(from_dir), to_slug = MapProfileDirToSyncSlug(to_dir);
    if (from_slug.empty() || to_slug.empty() || from_dir == to_dir ||
        install_sync_detail::BucketIdEqualsIgnoreCase(from_slug, to_slug)) return false;
    const ProfileBucketBinding* from_b = FindHealthyMoveBinding(from_dir, from_slug);
    const ProfileBucketBinding* to_b = FindHealthyMoveBinding(to_dir, to_slug);
    if (!from_b || !to_b || install_sync_detail::BucketIdEqualsIgnoreCase(from_b->bucket_id, to_b->bucket_id)) return false;
    const uint64_t gen = EffectiveAuthGeneration();
    for (size_t i = 0; i < space_moves_.size(); ++i) {
      auto& ex = space_moves_[i];
      if (ex.space_id != space_id) continue;
      if (ex.in_flight || ex.ever_dispatched) {
        ex.has_follow_up = true;
        ex.follow_up_to_local_profile_dir = std::string(to_dir);
        ex.follow_up_to_bucket = to_b->bucket_id;
        if (!ex.in_flight) { ex.next_retry_after_ms = 0; (void)PumpSpaceMoves(now_ms); }
        return true;
      }
      if (install_sync_detail::BucketIdEqualsIgnoreCase(ex.from_bucket, to_b->bucket_id)) {
        space_moves_.erase(space_moves_.begin() + static_cast<ptrdiff_t>(i));
        if (on_space_move_state_changed_) on_space_move_state_changed_();
        return true;
      }
      ex.auth_generation = gen; ex.to_local_profile_dir = std::string(to_dir); ex.to_bucket = to_b->bucket_id;
      ex.account_email = cfg_.account_email; ex.consecutive_failures = 0; ex.next_retry_after_ms = 0;
      (void)PumpSpaceMoves(now_ms);
      return true;
    }
    SpaceMoveRequest req;
    req.move_id = ++next_space_move_id_; req.auth_generation = gen; req.space_id = std::string(space_id);
    req.from_local_profile_dir = std::string(from_dir); req.to_local_profile_dir = std::string(to_dir);
    req.from_bucket = from_b->bucket_id; req.to_bucket = to_b->bucket_id; req.account_email = cfg_.account_email;
    space_moves_.push_back(std::move(req));
    (void)PumpSpaceMoves(now_ms);
    return true;
  }

  bool PumpSpaceMoves(std::optional<int64_t> now_ms = std::nullopt) {
    if (pumping_space_moves_ || shutting_down_ || !move_space_helper_fn_) return false;
    if (!IsSpaceMoveEffectivelyEnabled()) {
      if (!space_moves_.empty()) ClearSpaceMoves("sync_inactive");
      return false;
    }
    if (!CanDispatchSpaceMoveNow()) return false;
    pumping_space_moves_ = true;
    const int64_t now = now_ms.value_or(NowMs());
    const uint64_t cur_gen = EffectiveAuthGeneration();
    bool dispatched_any = false;
    while (!shutting_down_ && CanDispatchSpaceMoveNow()) {
      size_t pick = std::string::npos;
      for (size_t i = 0; i < space_moves_.size();) {
        auto& m = space_moves_[i];
        if (m.in_flight || IsSpaceMoveHelperActive(m.space_id)) { ++i; continue; }
        const ProfileBucketBinding* fb = FindHealthyMoveBinding(m.from_local_profile_dir, MapProfileDirToSyncSlug(m.from_local_profile_dir));
        const ProfileBucketBinding* tb = FindHealthyMoveBinding(m.to_local_profile_dir, MapProfileDirToSyncSlug(m.to_local_profile_dir));
        if (m.auth_generation != cur_gen || !SyncEmailsEqualIgnoreCase(m.account_email, cfg_.account_email) ||
            !fb || !tb || install_sync_detail::BucketIdEqualsIgnoreCase(fb->bucket_id, tb->bucket_id)) {
          space_moves_.erase(space_moves_.begin() + static_cast<ptrdiff_t>(i));
          continue;
        }
        m.from_bucket = fb->bucket_id; m.to_bucket = tb->bucket_id;
        m.auth_generation = cur_gen; m.account_email = cfg_.account_email;
        if (m.next_retry_after_ms > 0 && now < m.next_retry_after_ms) { ++i; continue; }
        pick = i; break;
      }
      if (pick == std::string::npos) break;
      auto& m = space_moves_[pick];
      m.in_flight = true; m.ever_dispatched = true;
      const uint64_t mid = m.move_id, mgen = m.auth_generation;
      const std::string sp_id = m.space_id, slug = MapProfileDirToSyncSlug(m.from_local_profile_dir), email = m.account_email;
      const SyncMoveSpaceArgs args{m.space_id, m.from_bucket, m.to_bucket};
      auto cancel_flag = std::make_shared<std::atomic<bool>>(false);
      active_space_move_helpers_.push_back({mid, sp_id, cancel_flag});
      dispatched_any = true;
      move_space_helper_fn_(mid, mgen, slug, args, email, cancel_flag,
                            [this, mid, mgen](bool ok, std::string err, int64_t owner_ts) {
                              (void)OnMoveSpaceFinished(mid, mgen, ok, std::move(err), owner_ts);
                            });
      if (shutting_down_) break;
    }
    pumping_space_moves_ = false;
    if (!shutting_down_ && on_space_move_retry_needed_) {
      int64_t earliest = 0;
      for (const auto& m : space_moves_)
        if (!m.in_flight && m.next_retry_after_ms > now && (earliest == 0 || m.next_retry_after_ms < earliest))
          earliest = m.next_retry_after_ms;
      if (earliest > now) on_space_move_retry_needed_(earliest - now);
    }
    return dispatched_any;
  }

  bool OnMoveSpaceFinished(uint64_t move_id, uint64_t auth_generation, bool ok, std::string err_msg,
                           int64_t owner_updated_at_ms = 0, std::optional<int64_t> now_ms = std::nullopt) {
    const bool was_draining = HasDrainingCancelledSpaceMoveHelper();
    ReleaseActiveSpaceMoveHelper(move_id);
    const bool drain_cleared = was_draining && !HasDrainingCancelledSpaceMoveHelper();
    auto notify_if_drained = [&]() {
      if (drain_cleared && on_space_move_state_changed_) on_space_move_state_changed_();
    };
    if (!IsSpaceMoveEffectivelyEnabled()) {
      ClearSpaceMoves("disabled_on_finish");
      notify_if_drained();
      return false;
    }
    if (auth_generation != EffectiveAuthGeneration()) {
      if (!pumping_space_moves_ && CanDispatchSpaceMoveNow()) (void)PumpSpaceMoves(now_ms);
      notify_if_drained();
      return false;
    }
    size_t idx = space_moves_.size();
    for (size_t i = 0; i < space_moves_.size(); ++i) if (space_moves_[i].move_id == move_id) { idx = i; break; }
    if (idx == space_moves_.size()) {
      if (!pumping_space_moves_ && CanDispatchSpaceMoveNow()) (void)PumpSpaceMoves(now_ms);
      notify_if_drained();
      return false;
    }
    auto& entry = space_moves_[idx];
    if (!entry.in_flight || entry.auth_generation != auth_generation ||
        !SyncEmailsEqualIgnoreCase(entry.account_email, cfg_.account_email)) {
      if (!pumping_space_moves_ && CanDispatchSpaceMoveNow()) (void)PumpSpaceMoves(now_ms);
      notify_if_drained();
      return false;
    }
    entry.in_flight = false;
    if (ok) {
      last_space_move_error_.clear();
      const std::string done_space = entry.space_id, done_from = entry.from_local_profile_dir;
      const std::string done_to = entry.to_local_profile_dir, done_to_bucket = entry.to_bucket;
      UpdateObservedSpaceOwnerAfterMove(done_space, done_to_bucket, owner_updated_at_ms);
      if (entry.has_follow_up &&
          !install_sync_detail::BucketIdEqualsIgnoreCase(done_to_bucket, entry.follow_up_to_bucket)) {
        entry.move_id = ++next_space_move_id_; entry.from_local_profile_dir = done_to; entry.from_bucket = done_to_bucket;
        entry.to_local_profile_dir = std::move(entry.follow_up_to_local_profile_dir);
        entry.to_bucket = std::move(entry.follow_up_to_bucket);
        entry.ever_dispatched = false; entry.has_follow_up = false;
        entry.follow_up_to_local_profile_dir.clear(); entry.follow_up_to_bucket.clear();
        entry.consecutive_failures = 0; entry.next_retry_after_ms = 0;
      } else {
        space_moves_.erase(space_moves_.begin() + static_cast<ptrdiff_t>(idx));
      }
      if (on_space_move_completed_) on_space_move_completed_(done_from, done_to);
      if (!pumping_space_moves_ && CanDispatchSpaceMoveNow()) (void)PumpSpaceMoves(now_ms);
      return true;
    }
    last_space_move_error_ = err_msg.empty() ? "move_space_failed" : err_msg;
    if (IsPermanentSpaceMoveError(last_space_move_error_) || entry.consecutive_failures + 1 >= kMaxSpaceMoveRetries) {
      space_moves_.erase(space_moves_.begin() + static_cast<ptrdiff_t>(idx));
      if (on_space_move_state_changed_) on_space_move_state_changed_();
      return true;
    }
    const int64_t delay_ms = ComputeSpaceMoveRetryDelayMs(++entry.consecutive_failures);
    entry.next_retry_after_ms = now_ms.value_or(NowMs()) + delay_ms;
    if (on_space_move_state_changed_) on_space_move_state_changed_();
    if (on_space_move_retry_needed_ && !shutting_down_) on_space_move_retry_needed_(delay_ms);
    return true;
  }

  void EnqueueConfigCommit(MutateFn mutate, PersistDoneCallback done = {}) {
    PendingIntent pi; pi.kind = IntentKind::kCustom; pi.custom_mutate = std::move(mutate);
    if (done) pi.dones.push_back(std::move(done));
    EnqueuePending(std::move(pi));
  }
  bool ShouldBlockUpload(std::string_view local_profile_dir, std::string_view observed_profile_email = {}) const {
    if (shutting_down_ || !cfg_.feature_enabled || !cfg_.enabled || HasPendingWrite() ||
        has_uncommitted_high_water_generation() || needs_helper_verification() ||
        in_flight_switch_op_.has_value() || has_pending_auth_on_disk() ||
        HasDrainingCancelledSpaceMoveHelper() ||
        scan_state_ != ScanCompleteness::kComplete || cfg_.primary_profile_slug.empty())
      return true;
    const std::string slug = MapProfileDirToSyncSlug(local_profile_dir);
    if (slug.empty() || IsForeignPausedSlug(slug, observed_profile_email) ||
        IsLegacyConflictSlug(slug) || ShouldBlockUploadForProfile(cfg_, local_profile_dir))
      return true;
    if (const ProfileBucketBinding* b = FindProfileBucketBinding(cfg_, local_profile_dir))
      if (IsBindingBlockedByObservedIndex(*b)) return true;
    if (HasActiveSpaceMoveForProfile(slug)) return true;
    return false;
  }

 private:
  enum class IntentKind {
    kCustom, kScanComplete, kApplyHelper, kBindBucket, kConfirmForeign,
    kSignOut, kUnlinkRemote, kFlushHelperUnlink, kSetFeatureEnabled, kSetScope, kSetSyncEnabled,
  };
  enum class EvalOutcome { kPersist, kNoOpOk, kReject };

  struct PendingIntent {
    IntentKind kind = IntentKind::kCustom;
    MutateFn custom_mutate;
    std::vector<PersistDoneCallback> dones;
    uint64_t target_gen = 0, scan_id = 0, verify_epoch = 0;
    bool bool_arg = false;
    std::string dir, arg, obs_email;
    HelperInstallStateSnapshot helper_snap;
    std::vector<ProfileScanObservation> scan_observations;
    std::vector<std::string> computed_legacy_conflicts, batch_buckets;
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
  static const ProfileBucketBinding* FindBindingBySlug(
      const InstallSyncConfig& cfg, std::string_view dir_or_slug) {
    const std::string slug = MapProfileDirToSyncSlug(dir_or_slug);
    if (slug.empty()) return nullptr;
    for (const auto& b : cfg.bucket_bindings)
      if (install_sync_detail::BucketIdEqualsIgnoreCase(MapProfileDirToSyncSlug(b.local_profile_dir), slug))
        return &b;
    return nullptr;
  }
  static ProfileBucketBinding* FindMutableBinding(InstallSyncConfig& cfg, std::string_view dir_or_slug) {
    const std::string slug = MapProfileDirToSyncSlug(dir_or_slug);
    if (slug.empty()) return nullptr;
    for (auto& b : cfg.bucket_bindings)
      if (install_sync_detail::BucketIdEqualsIgnoreCase(MapProfileDirToSyncSlug(b.local_profile_dir), slug))
        return &b;
    return nullptr;
  }
  bool HasPendingWrite() const { return write_in_flight_ || !write_queue_.empty(); }
  bool HasPendingScanCommit() const {
    if (write_in_flight_ && in_flight_intent_.kind == IntentKind::kScanComplete) return true;
    for (const auto& e : write_queue_) if (e.kind == IntentKind::kScanComplete) return true;
    return false;
  }
  bool AttachCoalescedFlushCallback(std::string_view bucket_id, std::string_view email, PersistDoneCallback& done) {
    auto match = [&](const PendingIntent& e) {
      return e.kind == IntentKind::kFlushHelperUnlink &&
             install_sync_detail::BucketIdEqualsIgnoreCase(e.dir, bucket_id) &&
             SyncEmailsEqualIgnoreCase(e.obs_email, email);
    };
    if (write_in_flight_ && match(in_flight_intent_)) { if (done) in_flight_intent_.dones.push_back(std::move(done)); return true; }
    for (auto& e : write_queue_) if (match(e)) { if (done) e.dones.push_back(std::move(done)); return true; }
    return false;
  }
  PendingIntent* FindPendingUnlinkIntent(std::string_view bucket_id, std::string_view email) {
    auto match = [&](const PendingIntent& e) {
      if (!SyncEmailsEqualIgnoreCase(e.obs_email, email)) return false;
      if (e.kind == IntentKind::kFlushHelperUnlink)
        return install_sync_detail::BucketIdEqualsIgnoreCase(e.dir, bucket_id);
      return e.kind == IntentKind::kUnlinkRemote && install_sync_detail::ContainsSlug(e.batch_buckets, bucket_id);
    };
    if (write_in_flight_ && match(in_flight_intent_)) return &in_flight_intent_;
    for (auto& e : write_queue_) if (match(e)) return &e;
    return nullptr;
  }
  static RemoteUnlinkRecord& UpsertRemoteUnlinkRecord(InstallSyncConfig& c, std::string_view bid, std::string_view email) {
    for (auto& r : c.remote_unlinks)
      if (install_sync_detail::BucketIdEqualsIgnoreCase(r.bucket_id, bid) && SyncEmailsEqualIgnoreCase(r.account_email, email))
        return r;
    c.remote_unlinks.push_back({std::string(bid), std::string(email), false});
    return c.remote_unlinks.back();
  }
  void EnqueuePendingHelperUnlinksFromCommitted() {
    if (!unlink_helper_fn_ || shutting_down_) return;
    for (const auto& b : cfg_.bucket_bindings) {
      if (b.is_primary || install_sync_detail::BucketIdEqualsIgnoreCase(b.bucket_id, kPrimarySyncBucketId)) continue;
      const RemoteUnlinkRecord* ur = FindRemoteUnlinkRecord(cfg_, b.bucket_id);
      if (!b.unlinked_remote_delete || !ur || !ur->helper_unlink_pending ||
          !IsUnlinkedRemoteDeleteActiveForAccount(cfg_, b)) continue;
      const std::string eff_email = !ur->account_email.empty() ? ur->account_email : cfg_.account_email;
      PersistDoneCallback empty;
      if (AttachCoalescedFlushCallback(b.bucket_id, eff_email, empty)) continue;
      PendingIntent pi; pi.kind = IntentKind::kFlushHelperUnlink; pi.target_gen = cfg_.auth_generation;
      pi.dir = b.bucket_id; pi.arg = MapProfileDirToSyncSlug(b.local_profile_dir); pi.obs_email = eff_email;
      EnqueuePending(std::move(pi));
    }
  }
  bool DispatchHelperFlushesForBatch(PendingIntent& finished) {
    if (finished.kind != IntentKind::kUnlinkRemote || finished.obs_email.empty() || !unlink_helper_fn_) return false;
    std::vector<std::pair<std::string, std::string>> htargets;
    for (const auto& bid : finished.batch_buckets) {
      for (const auto& b : cfg_.bucket_bindings) {
        if (b.is_primary || install_sync_detail::BucketIdEqualsIgnoreCase(b.bucket_id, kPrimarySyncBucketId) ||
            !install_sync_detail::BucketIdEqualsIgnoreCase(b.bucket_id, bid)) continue;
        if (!IsHelperUnlinkPending(cfg_, b.bucket_id, finished.obs_email)) continue;
        const std::string slug = MapProfileDirToSyncSlug(b.local_profile_dir);
        if (!slug.empty()) htargets.emplace_back(b.bucket_id, slug);
        break;
      }
    }
    if (htargets.empty()) return false;
    struct Barrier { size_t rem; bool all_ok = true; std::string first_err; std::vector<PersistDoneCallback> cbs; };
    auto bar = !finished.dones.empty()
                   ? std::make_shared<Barrier>(Barrier{htargets.size(), true, {}, std::move(finished.dones)})
                   : nullptr;
    for (const auto& [bid, slug] : htargets) {
      PersistDoneCallback tcb;
      if (bar) tcb = [bar](bool ok, std::string err) {
        if (!ok) { bar->all_ok = false; if (bar->first_err.empty()) bar->first_err = std::move(err); }
        if (--bar->rem == 0) for (auto& cb : bar->cbs) if (cb) cb(bar->all_ok, bar->first_err);
      };
      if (AttachCoalescedFlushCallback(bid, finished.obs_email, tcb)) continue;
      PendingIntent fi; fi.kind = IntentKind::kFlushHelperUnlink; fi.target_gen = finished.target_gen;
      fi.dir = bid; fi.arg = slug; fi.obs_email = finished.obs_email;
      if (tcb) fi.dones.push_back(std::move(tcb));
      write_queue_.push_back(std::move(fi));
    }
    return true;
  }
  bool IsObservedIndexForCurrentAccount(const InstallSyncConfig& c) const {
    if (!observed_profile_index_.has_value()) return false;
    const std::string& eff_email = !c.account_email.empty() ? c.account_email : c.last_synced_email;
    return !observed_profile_index_->account_email.empty() && !eff_email.empty() &&
           SyncEmailsEqualIgnoreCase(observed_profile_index_->account_email, eff_email);
  }
  bool IsBindingBlockedByObservedIndex(const ProfileBucketBinding& b) const {
    return IsObservedIndexForCurrentAccount(cfg_) &&
           IsBindingRemoteDeletedInIndex(b, observed_profile_index_->doc);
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
  static bool IsAuthoritativeCommittedHelperSnap(const HelperInstallStateSnapshot& snap) {
    return snap.valid && !snap.signed_out && !snap.has_pending_auth &&
           !snap.has_staged_switch && !ValidateExpectedSyncEmail(snap.account_email).empty();
  }
  std::vector<std::string> CollectHelperAuthorizedUnpausedSlugs(
      const InstallSyncConfig& cand,
      const HelperInstallStateSnapshot& snap,
      uint64_t prev_gen,
      std::string_view prev_email,
      std::string_view prev_last_synced_email = {}) const {
    std::vector<std::string> slugs;
    if (!IsAuthoritativeCommittedHelperSnap(snap)) return slugs;
    const std::string snap_email = ValidateExpectedSyncEmail(snap.account_email);
    const std::string prior_install_email =
        !prev_email.empty()
            ? ValidateExpectedSyncEmail(prev_email)
            : (!prev_last_synced_email.empty()
                   ? ValidateExpectedSyncEmail(prev_last_synced_email)
                   : (committed_helper_snapshot_.valid
                          ? ValidateExpectedSyncEmail(committed_helper_snapshot_.account_email)
                          : std::string()));
    const bool identity_or_gen_changed =
        snap.auth_generation > prev_gen ||
        (!prev_email.empty() && !SyncEmailsEqualIgnoreCase(prev_email, snap_email)) ||
        (committed_helper_snapshot_.valid &&
         (snap.auth_generation > committed_helper_snapshot_.auth_generation ||
          (!committed_helper_snapshot_.account_email.empty() &&
           !SyncEmailsEqualIgnoreCase(committed_helper_snapshot_.account_email, snap_email))));
    for (const auto& obs : committed_scan_observations_) {
      const std::string slug = MapProfileDirToSyncSlug(obs.local_profile_dir);
      if (slug.empty() || install_sync_detail::ContainsSlug(snap.paused_foreign_dirs, slug)) {
        continue;
      }
      const bool bound_or_primary =
          FindBindingBySlug(cand, slug) != nullptr ||
          (!cand.primary_profile_slug.empty() &&
           install_sync_detail::BucketIdEqualsIgnoreCase(slug, cand.primary_profile_slug));
      if (!bound_or_primary) continue;
      const bool removed_from_helper_paused =
          committed_helper_snapshot_.valid &&
          install_sync_detail::ContainsSlug(committed_helper_snapshot_.paused_foreign_dirs, slug);
      const std::string obs_email = ValidateExpectedSyncEmail(obs.account_email);
      const bool matches_prior_install_email =
          !obs_email.empty() && !prior_install_email.empty() &&
          SyncEmailsEqualIgnoreCase(obs_email, prior_install_email);
      if (removed_from_helper_paused ||
          (identity_or_gen_changed && matches_prior_install_email)) {
        AddUniqueSlug(slugs, slug);
      }
    }
    return slugs;
  }
  static bool ApplyScannedForeignPauses(
      InstallSyncConfig& target,
      const std::vector<ProfileScanObservation>& obs_list,
      const std::vector<std::string>* skip_slugs = nullptr) {
    bool changed = false;
    if (target.account_email.empty()) return false;
    for (const auto& obs : obs_list) {
      const std::string oe = ValidateExpectedSyncEmail(obs.account_email);
      if (oe.empty() || SyncEmailsEqualIgnoreCase(oe, target.account_email)) continue;
      if (skip_slugs && install_sync_detail::ContainsSlug(
                            *skip_slugs, MapProfileDirToSyncSlug(obs.local_profile_dir))) {
        continue;
      }
      if (ProfileBucketBinding* b = FindMutableBinding(target, obs.local_profile_dir)) {
        if (!b->foreign_account_paused || b->foreign_account_email != oe) {
          b->foreign_account_paused = true; b->foreign_account_email = oe; changed = true;
        }
      }
    }
    return changed;
  }
  void ClearConfirmedSlugInMemory(std::string_view slug,
                                  std::string_view confirmed_email = {}) {
    if (committed_helper_snapshot_.valid) RemoveSlug(committed_helper_snapshot_.paused_foreign_dirs, slug);
    const std::string target_email =
        confirmed_email.empty() ? cfg_.account_email : std::string(confirmed_email);
    for (auto& obs : committed_scan_observations_)
      if (install_sync_detail::BucketIdEqualsIgnoreCase(MapProfileDirToSyncSlug(obs.local_profile_dir), slug))
        obs.account_email = target_email;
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
  bool MatchesLoginHelperSnap(const HelperInstallStateSnapshot& snap,
                              uint64_t next_gen,
                              std::string_view login_email) const {
    return snap.valid && !snap.signed_out && snap.auth_generation == next_gen &&
           SyncEmailsEqualIgnoreCase(snap.account_email, login_email);
  }
  bool HasPendingOwnLoginHelperAt(uint64_t next_gen, std::string_view login_email) const {
    bool found = false;
    auto check = [&](const PendingIntent& e) -> bool {
      if (e.kind == IntentKind::kSignOut && e.target_gen >= next_gen) return false;
      if (e.kind == IntentKind::kApplyHelper && e.helper_snap.valid &&
          e.helper_snap.auth_generation >= next_gen) {
        if (MatchesLoginHelperSnap(e.helper_snap, next_gen, login_email)) found = true;
        else return false;
      }
      return true;
    };
    if (write_in_flight_ && !check(in_flight_intent_)) return false;
    for (const auto& e : write_queue_) if (!check(e)) return false;
    return found;
  }
  bool IsLoginCommitAllowedAtEnqueue(uint64_t pre_login_gen, std::string_view login_email) const {
    const uint64_t eff = EffectiveAuthGeneration();
    if (eff == pre_login_gen) {
      return !(committed_helper_snapshot_.valid && committed_helper_snapshot_.signed_out &&
               committed_helper_snapshot_.auth_generation > pre_login_gen);
    }
    if (eff == pre_login_gen + 1) {
      if (MatchesLoginHelperSnap(committed_helper_snapshot_, pre_login_gen + 1, login_email) &&
          !cfg_.account_email.empty() &&
          !(write_in_flight_ && in_flight_intent_.kind == IntentKind::kSignOut &&
            in_flight_intent_.target_gen >= pre_login_gen + 1)) {
        for (const auto& e : write_queue_)
          if (e.kind == IntentKind::kSignOut && e.target_gen >= pre_login_gen + 1) return false;
        return true;
      }
      return HasPendingOwnLoginHelperAt(pre_login_gen + 1, login_email);
    }
    return false;
  }
  uint64_t EffectiveAuthGeneration() const {
    uint64_t g = (std::max)(high_water_generation_, cfg_.auth_generation);
    if (write_in_flight_)
      g = (std::max)(g, (std::max)(in_flight_candidate_.auth_generation, in_flight_intent_.target_gen));
    for (const auto& e : write_queue_) g = (std::max)(g, e.target_gen);
    return g;
  }
  void EnqueuePending(PendingIntent pi) { write_queue_.push_back(std::move(pi)); PumpWriteQueue(); }
  InstallDecision EnqueuePrefIntent(PendingIntent pi, PersistDoneCallback done) {
    const uint64_t before_writes = persisted_write_count_;
    auto res = std::make_shared<std::pair<bool, std::string>>(true, std::string());
    pi.dones.push_back([res, user_done = std::move(done)](bool ok, std::string err) mutable {
      res->first = ok;
      res->second = err;
      if (user_done) user_done(ok, std::move(err));
    });
    EnqueuePending(std::move(pi));
    if (HasPendingWrite()) return {InstallDecisionKind::kDeferWritePending, false, true, false, {}, "write_pending"};
    if (!res->first) {
      const InstallDecisionKind rk =
          (res->second == "stale_generation") ? InstallDecisionKind::kRejectStaleGeneration
          : (res->second == "invalid_scope" || res->second == "sync_feature_disabled")
                ? InstallDecisionKind::kRejectInvalidProfile
                : InstallDecisionKind::kDeferWritePending;
      return {rk, false, false, false, {}, res->second};
    }
    const bool m = persisted_write_count_ > before_writes;
    return {InstallDecisionKind::kAccept, m, m, false, {}, "ok"};
  }

  EvalOutcome EvaluateIntentOnCommitted(PendingIntent& pi, InstallSyncConfig& cand, std::string* err) {
    switch (pi.kind) {
      case IntentKind::kCustom:
        return (pi.custom_mutate && pi.custom_mutate(cand)) ? EvalOutcome::kPersist : EvalOutcome::kNoOpOk;
      case IntentKind::kApplyHelper: {
        if (!pi.helper_snap.valid || pi.helper_snap.auth_generation < cand.auth_generation) {
          *err = "stale_generation"; return EvalOutcome::kReject;
        }
        const uint64_t prev_gen = cand.auth_generation;
        const std::string prev_email = cand.account_email;
        const std::string prev_last_email = cand.last_synced_email;
        const bool a = ApplyHelperInstallState(cand, pi.helper_snap);
        pi.batch_buckets = CollectHelperAuthorizedUnpausedSlugs(
            cand, pi.helper_snap, prev_gen, prev_email, prev_last_email);
        const bool b = ApplyScannedForeignPauses(cand, committed_scan_observations_, &pi.batch_buckets);
        return (a || b) ? EvalOutcome::kPersist : EvalOutcome::kNoOpOk;
      }
      case IntentKind::kScanComplete: {
        if (pi.scan_id != active_scan_id_ || pi.target_gen < cand.auth_generation) {
          *err = "stale_generation"; return EvalOutcome::kReject;
        }
        const bool pre_scan_explicitly_disabled = cand.explicitly_disabled;
        const bool pre_scan_feature_enabled = cand.feature_enabled;
        const bool pre_scan_enabled = cand.enabled;
        bool ch = false;
        if (pi.helper_snap.valid) {
          if (pi.helper_snap.auth_generation < cand.auth_generation) { *err = "stale_generation"; return EvalOutcome::kReject; }
          if (ApplyHelperInstallState(cand, pi.helper_snap)) ch = true;
        }
        if (pre_scan_explicitly_disabled) {
          cand.explicitly_disabled = true;
          cand.feature_enabled = pre_scan_feature_enabled;
          cand.enabled = pre_scan_enabled;
        }
        LegacyRootScanResult scan_res{true, {}};
        for (const auto& obs : pi.scan_observations)
          if (obs.has_legacy_root_data) AddUniqueSlug(scan_res.legacy_root_slugs, MapProfileDirToSyncSlug(obs.local_profile_dir));
        const HelperInstallStateSnapshot& eff_snap = pi.helper_snap.valid ? pi.helper_snap : committed_helper_snapshot_;
        std::string resolved_primary = ResolvePrimaryProfileSlug(cand, eff_snap, scan_res);
        bool any_legacy_prefs = false;
        for (const auto& obs : pi.scan_observations)
          if (obs.has_legacy_sync_prefs) { any_legacy_prefs = true; break; }
        if (!cand.migrated && !pre_scan_explicitly_disabled && !cand.explicitly_disabled && any_legacy_prefs) {
          const ProfileScanObservation* primary_obs = nullptr;
          std::vector<const ProfileScanObservation*> active_obs;
          int feature_only_count = 0;
          for (const auto& obs : pi.scan_observations) {
            if (!obs.has_legacy_sync_prefs) continue;
            const std::string oslug = MapProfileDirToSyncSlug(obs.local_profile_dir);
            if (!oslug.empty() && install_sync_detail::BucketIdEqualsIgnoreCase(oslug, resolved_primary))
              primary_obs = &obs;
            if (obs.legacy_sync_prefs.feature_enabled && obs.legacy_sync_prefs.enabled) active_obs.push_back(&obs);
            else if (obs.legacy_sync_prefs.feature_enabled) ++feature_only_count;
          }
          const ProfileScanObservation* selected = nullptr;
          if (primary_obs && primary_obs->legacy_sync_prefs.feature_enabled && primary_obs->legacy_sync_prefs.enabled) {
            selected = primary_obs;
          } else if (active_obs.size() == 1) {
            selected = active_obs.front();
            if (cand.primary_profile_slug.empty()) {
              if (const std::string sslug = MapProfileDirToSyncSlug(selected->local_profile_dir); !sslug.empty())
                resolved_primary = sslug;
            }
          } else if (active_obs.empty() && ((primary_obs && primary_obs->legacy_sync_prefs.feature_enabled) || feature_only_count == 1)) {
            cand.feature_enabled = true;
          }
          if (selected) {
            const SyncPrefs& lp = selected->legacy_sync_prefs;
            cand.feature_enabled = lp.feature_enabled; cand.enabled = lp.enabled;
            cand.has_explicit_scopes = true;
            cand.tabs = lp.tabs; cand.history = lp.history; cand.spaces = lp.spaces;
            cand.bookmarks = lp.bookmarks; cand.extensions = lp.extensions;
            const std::string oe = ValidateExpectedSyncEmail(selected->account_email);
            if (!oe.empty() && cand.last_synced_email.empty()) cand.last_synced_email = oe;
            if (cand.enabled && cand.account_email.empty() && !cand.last_synced_email.empty())
              cand.account_email = cand.last_synced_email;
          }
          cand.migrated = true; ch = true;
        }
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
        if (pi.bool_arg) {
          if (!cand.feature_enabled || !cand.enabled || cand.auth_generation != pi.target_gen ||
              cand.account_email.empty() || !SyncEmailsEqualIgnoreCase(cand.account_email, pi.obs_email)) {
            *err = "stale_generation"; return EvalOutcome::kReject;
          }
          if (!IsObservedIndexForCurrentAccount(cand) ||
              IsProfileIdTombstonedInIndex(observed_profile_index_->doc, pi.arg) ||
              FindRemoteUnlinkRecord(cand, pi.arg, pi.obs_email) != nullptr) {
            *err = "unlinked_remote_delete"; return EvalOutcome::kReject;
          }
          if (IsBucketBoundLocally(cand, pi.arg)) return EvalOutcome::kNoOpOk;
          if (FindProfileBucketBinding(cand, pi.dir) != nullptr) { *err = "dir_already_bound"; return EvalOutcome::kReject; }
          if (!ResolveOrAssignSyncBucket(cand, pi.dir, pi.arg).has_value()) { *err = "invalid_profile"; return EvalOutcome::kReject; }
          return EvalOutcome::kPersist;
        }
        if (FindProfileBucketBinding(cand, pi.dir) != nullptr) return EvalOutcome::kNoOpOk;
        if (IsForeignPausedSlug(slug, pi.obs_email)) { *err = "paused_mismatch"; return EvalOutcome::kReject; }
        if (IsLegacyConflictSlug(slug)) { *err = "legacy_root_conflict"; return EvalOutcome::kReject; }
        const std::string hb = FindHelperBoundSecondaryBucket(slug, cand);
        const std::string target_sec = hb.empty() ? pi.arg : hb;
        if (!install_sync_detail::BucketIdEqualsIgnoreCase(slug, cand.primary_profile_slug) &&
            IsObservedIndexForCurrentAccount(cand) &&
            IsProfileIdTombstonedInIndex(observed_profile_index_->doc, target_sec)) {
          *err = "unlinked_remote_delete"; return EvalOutcome::kReject;
        }
        if (!ResolveOrAssignSyncBucket(cand, pi.dir, target_sec).has_value()) { *err = "invalid_profile"; return EvalOutcome::kReject; }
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
      case IntentKind::kSignOut: {
        if (pi.target_gen < cand.auth_generation) {
          *err = "stale_generation"; return EvalOutcome::kReject;
        }
        bool ch = false;
        if (!cand.account_email.empty()) {
          cand.last_synced_email = cand.account_email;
          cand.account_email.clear();
          ch = true;
        }
        if (cand.enabled) { cand.enabled = false; ch = true; }
        if (!cand.migrated) { cand.migrated = true; ch = true; }
        if (!cand.explicitly_disabled) { cand.explicitly_disabled = true; ch = true; }
        if (cand.auth_generation < pi.target_gen) { cand.auth_generation = pi.target_gen; ch = true; }
        return ch ? EvalOutcome::kPersist : EvalOutcome::kNoOpOk;
      }
      case IntentKind::kUnlinkRemote: {
        if (pi.target_gen < cand.auth_generation) { *err = "stale_generation"; return EvalOutcome::kReject; }
        if (pi.obs_email.empty()) return UnlinkRemoteDeletedProfile(cand, pi.dir) ? EvalOutcome::kPersist : EvalOutcome::kNoOpOk;
        bool changed = false;
        for (const auto& bid : pi.batch_buckets) {
          for (auto& b : cand.bucket_bindings) {
            if (!install_sync_detail::BucketIdEqualsIgnoreCase(b.bucket_id, bid)) continue;
            const bool is_prim = b.is_primary || install_sync_detail::BucketIdEqualsIgnoreCase(b.bucket_id, kPrimarySyncBucketId);
            const bool need_h = !is_prim && static_cast<bool>(unlink_helper_fn_) && !MapProfileDirToSyncSlug(b.local_profile_dir).empty();
            const bool had_rec = FindRemoteUnlinkRecord(cand, b.bucket_id, pi.obs_email) != nullptr;
            RemoteUnlinkRecord& ur = UpsertRemoteUnlinkRecord(cand, b.bucket_id, pi.obs_email);
            if (!b.unlinked_remote_delete || !had_rec) { b.unlinked_remote_delete = true; changed = true; }
            if (need_h && !ur.helper_unlink_pending) { ur.helper_unlink_pending = true; changed = true; }
            break;
          }
        }
        return changed ? EvalOutcome::kPersist : EvalOutcome::kNoOpOk;
      }
      case IntentKind::kFlushHelperUnlink: {
        if (!unlink_helper_fn_ || pi.target_gen < cand.auth_generation) return EvalOutcome::kNoOpOk;
        for (const auto& b : cand.bucket_bindings)
          if (!b.is_primary && !install_sync_detail::BucketIdEqualsIgnoreCase(b.bucket_id, kPrimarySyncBucketId) &&
              b.unlinked_remote_delete && IsHelperUnlinkPending(cand, b.bucket_id, pi.obs_email) &&
              install_sync_detail::BucketIdEqualsIgnoreCase(b.bucket_id, pi.dir)) {
            pi.arg = MapProfileDirToSyncSlug(b.local_profile_dir);
            return pi.arg.empty() ? EvalOutcome::kNoOpOk : EvalOutcome::kPersist;
          }
        return EvalOutcome::kNoOpOk;
      }
      case IntentKind::kSetFeatureEnabled: {
        if (!hydrated_) { *err = "not_hydrated"; return EvalOutcome::kReject; }
        if (!pi.bool_arg) {
          if (!cand.feature_enabled && cand.explicitly_disabled && cand.migrated) return EvalOutcome::kNoOpOk;
          cand.feature_enabled = false; cand.explicitly_disabled = true; cand.migrated = true;
          return EvalOutcome::kPersist;
        }
        if (cand.feature_enabled && !cand.explicitly_disabled && cand.migrated) return EvalOutcome::kNoOpOk;
        cand.feature_enabled = true; cand.explicitly_disabled = false; cand.migrated = true;
        return EvalOutcome::kPersist;
      }
      case IntentKind::kSetScope: {
        if (!hydrated_) { *err = "not_hydrated"; return EvalOutcome::kReject; }
        if (!cand.feature_enabled) { *err = "sync_feature_disabled"; return EvalOutcome::kReject; }
        bool* field = nullptr;
        if (pi.arg == "tabs") field = &cand.tabs;
        else if (pi.arg == "history") field = &cand.history;
        else if (pi.arg == "spaces") field = &cand.spaces;
        else if (pi.arg == "bookmarks") field = &cand.bookmarks;
        else if (pi.arg == "extensions") field = &cand.extensions;
        if (!field) { *err = "invalid_scope"; return EvalOutcome::kReject; }
        if (*field == pi.bool_arg && cand.has_explicit_scopes) return EvalOutcome::kNoOpOk;
        *field = pi.bool_arg; cand.has_explicit_scopes = true;
        return EvalOutcome::kPersist;
      }
      case IntentKind::kSetSyncEnabled: {
        if (!hydrated_) { *err = "not_hydrated"; return EvalOutcome::kReject; }
        if (pi.bool_arg) {
          if (!cand.feature_enabled) { *err = "sync_feature_disabled"; return EvalOutcome::kReject; }
          if (pi.obs_email.empty()) { *err = "stale_generation"; return EvalOutcome::kReject; }
          if (!cand.account_email.empty() && !SyncEmailsEqualIgnoreCase(cand.account_email, pi.obs_email)) {
            *err = "stale_generation"; return EvalOutcome::kReject;
          }
          const bool same_gen_ok =
              (cand.auth_generation == pi.target_gen &&
               (high_water_generation_ == pi.target_gen ||
                (high_water_generation_ == pi.target_gen + 1 &&
                 HasPendingOwnLoginHelperAt(pi.target_gen + 1, pi.obs_email))) &&
               !(committed_helper_snapshot_.valid && committed_helper_snapshot_.signed_out &&
                 committed_helper_snapshot_.auth_generation > pi.target_gen));
          const bool own_refresh_landed_ok =
              (cand.auth_generation == pi.target_gen + 1 &&
               high_water_generation_ == pi.target_gen + 1 &&
               !cand.account_email.empty() &&
               MatchesLoginHelperSnap(committed_helper_snapshot_, pi.target_gen + 1, pi.obs_email));
          if (!same_gen_ok && !own_refresh_landed_ok) {
            *err = "stale_generation"; return EvalOutcome::kReject;
          }
          InstallSyncConfig next = cand;
          if (next.account_email.empty()) next.account_email = pi.obs_email;
          if (next.last_synced_email.empty()) next.last_synced_email = pi.obs_email;
          next.enabled = true; next.explicitly_disabled = false; next.migrated = true;
          ApplyDefaultScopesIfUnset(next);
          if (next.enabled == cand.enabled && next.explicitly_disabled == cand.explicitly_disabled &&
              next.migrated == cand.migrated && next.has_explicit_scopes == cand.has_explicit_scopes &&
              next.account_email == cand.account_email && next.last_synced_email == cand.last_synced_email &&
              next.tabs == cand.tabs && next.history == cand.history && next.spaces == cand.spaces &&
              next.bookmarks == cand.bookmarks && next.extensions == cand.extensions) {
            return EvalOutcome::kNoOpOk;
          }
          cand = std::move(next);
          return EvalOutcome::kPersist;
        }
        if (pi.target_gen != cand.auth_generation || cand.auth_generation < high_water_generation_) {
          *err = "stale_generation"; return EvalOutcome::kReject;
        }
        if (!cand.enabled) return EvalOutcome::kNoOpOk;
        cand.enabled = false;
        return EvalOutcome::kPersist;
      }
    }
    return EvalOutcome::kNoOpOk;
  }

  InstallDecision ApplyHelperSnapshotInternal(const HelperInstallStateSnapshot& snap, uint64_t verify_epoch,
                                              PersistDoneCallback done) {
    if (!snap.valid || snap.auth_generation < EffectiveAuthGeneration())
      return Reject(InstallDecisionKind::kRejectStaleGeneration, done);
    if (snap.signed_out ||
        (!snap.account_email.empty() && !cfg_.account_email.empty() &&
         !SyncEmailsEqualIgnoreCase(snap.account_email, cfg_.account_email))) {
      ClearSpaceMoves("helper_identity_invalidated");
    }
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
        scan_retry_count_ = 0;
      } else if (pi.scan_id == active_scan_id_) {
        scan_state_ = ScanCompleteness::kNotStarted;
        EmitScanRetry();
      }
    } else if (ok && pi.kind == IntentKind::kApplyHelper) {
      if (pi.helper_snap.valid && pi.helper_snap.auth_generation >= committed_helper_snapshot_.auth_generation)
        committed_helper_snapshot_ = pi.helper_snap;
      if (!pi.batch_buckets.empty() && IsAuthoritativeCommittedHelperSnap(pi.helper_snap)) {
        const std::string snap_email = ValidateExpectedSyncEmail(pi.helper_snap.account_email);
        for (auto& obs : committed_scan_observations_) {
          const std::string slug = MapProfileDirToSyncSlug(obs.local_profile_dir);
          if (install_sync_detail::ContainsSlug(pi.batch_buckets, slug)) {
            obs.account_email = snap_email;
          }
        }
      }
      if (pi.verify_epoch > refresh_verified_epoch_) refresh_verified_epoch_ = pi.verify_epoch;
    } else if (ok && pi.kind == IntentKind::kConfirmForeign) {
      ClearConfirmedSlugInMemory(pi.arg);
    } else if (ok && pi.kind == IntentKind::kBindBucket && pi.bool_arg && on_profile_bound_) {
      if (const ProfileBucketBinding* b = FindProfileBucketBinding(cfg_, pi.dir);
          b && install_sync_detail::BucketIdEqualsIgnoreCase(b->bucket_id, pi.arg)) {
        on_profile_bound_(pi.dir, pi.arg);
      }
    }
    RecomputeMemoryFlagsFromCommitted();
    if (!space_moves_.empty()) {
      const uint64_t eff_gen = EffectiveAuthGeneration();
      const bool invalid = !IsSpaceMoveEffectivelyEnabled() ||
                           space_moves_.front().auth_generation != eff_gen ||
                           !SyncEmailsEqualIgnoreCase(space_moves_.front().account_email, cfg_.account_email);
      if (invalid) ClearSpaceMoves("auth_changed");
    }
  }

  void HandlePostDrainRetry() {
    if (!needs_helper_verification() && !has_uncommitted_high_water_generation() &&
        !has_pending_auth_on_disk()) {
      helper_refresh_retry_count_ = 0;
      return;
    }
    if (!needs_helper_verification() && !has_uncommitted_high_water_generation()) return;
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
      if (shutting_down_) {
        settled_any = true; for (auto& cb : entry.dones) if (cb) cb(false, "shutting_down"); continue;
      }
      InstallSyncConfig candidate = cfg_; std::string err;
      const EvalOutcome out = EvaluateIntentOnCommitted(entry, candidate, &err);
      if (out == EvalOutcome::kReject) {
        if (entry.kind == IntentKind::kScanComplete && entry.scan_id == active_scan_id_) {
          scan_state_ = ScanCompleteness::kNotStarted;
          EmitScanRetry();
        }
        settled_any = true; for (auto& cb : entry.dones) if (cb) cb(false, err); continue;
      }
      if (out == EvalOutcome::kNoOpOk) {
        FinalizeIntentEffect(entry, true); settled_any = true;
        if (!DispatchHelperFlushesForBatch(entry))
          for (auto& cb : entry.dones) if (cb) cb(true, "unchanged");
        continue;
      }
      if (entry.kind == IntentKind::kFlushHelperUnlink && unlink_helper_fn_ && !entry.arg.empty()) {
        write_in_flight_ = true; in_flight_candidate_ = std::move(candidate); in_flight_intent_ = std::move(entry);
        const std::string eff_email = !in_flight_intent_.obs_email.empty() ? in_flight_intent_.obs_email : cfg_.account_email;
        unlink_helper_fn_(in_flight_intent_.arg, in_flight_intent_.dir, eff_email,
                          [this](bool hok, std::string herr) { OnUnlinkHelperFinished(hok, std::move(herr)); });
        if (write_in_flight_) break;
        settled_any = true;
        continue;
      }
      if (!persist_fn_) {
        cfg_ = std::move(candidate); high_water_generation_ = (std::max)(high_water_generation_, cfg_.auth_generation);
        ++persisted_write_count_; FinalizeIntentEffect(entry, true); settled_any = true;
        if (!DispatchHelperFlushesForBatch(entry))
          for (auto& cb : entry.dones) if (cb) cb(true, {});
        continue;
      }
      write_in_flight_ = true; in_flight_candidate_ = std::move(candidate); in_flight_intent_ = std::move(entry);
      persist_fn_(in_flight_candidate_, [this](bool ok, std::string e) { OnPersistFinished(ok, std::move(e)); });
      if (write_in_flight_) break;
      settled_any = true;
    }
    pumping_ = false;
    if (settled_any && !HasPendingWrite() && !shutting_down_) {
      HandlePostDrainRetry();
      if (CanDispatchSpaceMoveNow()) (void)PumpSpaceMoves();
      if (CanNotifyDrained()) { FireQueueDrained(); return true; }
    }
    return false;
  }
  void OnUnlinkHelperFinished(bool helper_ok, std::string helper_err) {
    if (!write_in_flight_) return;
    if (shutting_down_) { OnPersistFinished(false, "shutting_down"); return; }
    const bool is_mm = !helper_ok && helper_err.find("bucket_mismatch") != std::string::npos;
    if (!helper_ok && !is_mm) { OnPersistFinished(false, helper_err.empty() ? "helper_unlink_failed" : std::move(helper_err)); return; }
    InstallSyncConfig cleared = cfg_;
    bool changed = false;
    for (auto& ur : cleared.remote_unlinks)
      if (install_sync_detail::BucketIdEqualsIgnoreCase(ur.bucket_id, in_flight_intent_.dir) &&
          SyncEmailsEqualIgnoreCase(ur.account_email, in_flight_intent_.obs_email) && ur.helper_unlink_pending) {
        ur.helper_unlink_pending = false; changed = true;
      }
    if (!changed || !persist_fn_) {
      if (changed) { cfg_ = std::move(cleared); ++persisted_write_count_; }
      OnPersistFinished(!is_mm, is_mm ? std::move(helper_err) : std::string());
      return;
    }
    in_flight_candidate_ = std::move(cleared);
    persist_fn_(in_flight_candidate_, [this, is_mm, err = std::move(helper_err)](bool ok, std::string e) mutable {
      if (ok && is_mm) { cfg_ = in_flight_candidate_; ++persisted_write_count_; }
      OnPersistFinished(ok && !is_mm, is_mm ? std::move(err) : std::move(e));
    });
  }
  void OnPersistFinished(bool ok, std::string error) {
    if (!write_in_flight_) return;
    if (shutting_down_) {
      write_in_flight_ = false; PendingIntent fin = std::move(in_flight_intent_);
      for (auto& cb : fin.dones) if (cb) cb(false, "shutting_down");
      return;
    }
    write_in_flight_ = false;
    PendingIntent finished = std::move(in_flight_intent_);
    if (ok) { cfg_ = std::move(in_flight_candidate_); high_water_generation_ = (std::max)(high_water_generation_, cfg_.auth_generation); ++persisted_write_count_; }
    FinalizeIntentEffect(finished, ok);
    if (!ok || !DispatchHelperFlushesForBatch(finished))
      for (auto& cb : finished.dones) if (cb) cb(ok, error);
    const uint64_t retries_before = retry_emit_count_;
    const bool notified = !pumping_ && PumpWriteQueue();
    if (!pumping_ && !HasPendingWrite()) {
      if (retry_emit_count_ == retries_before) HandlePostDrainRetry();
      if (CanDispatchSpaceMoveNow()) (void)PumpSpaceMoves();
      if (!notified && CanNotifyDrained()) FireQueueDrained();
    }
  }
  int64_t NowMs() const { return now_ms_fn_ ? now_ms_fn_() : 0; }
  struct ProfileProvisionSlot {
    std::string account_email, bucket_id, created_local_dir;
    uint64_t created_auth_gen = 0;
    bool in_flight = false;
    uint32_t consecutive_failures = 0;
    int64_t next_retry_after_ms = 0;
  };
  ProfileProvisionSlot& UpsertProvisionSlot(std::string_view email, std::string_view bid) {
    for (auto& s : provision_slots_)
      if (SyncEmailsEqualIgnoreCase(s.account_email, email) && install_sync_detail::BucketIdEqualsIgnoreCase(s.bucket_id, bid))
        return s;
    provision_slots_.push_back({std::string(email), std::string(bid), {}, 0, false, 0, 0});
    return provision_slots_.back();
  }
  void RecordProvisionFailure(const std::string& email, const std::string& bid) {
    ProfileProvisionSlot& s = UpsertProvisionSlot(email, bid);
    if (s.consecutive_failures < kMaxProfileProvisionFailures) ++s.consecutive_failures;
    const int64_t delay = ComputeHelperRefreshRetryDelayMs(s.consecutive_failures);
    s.next_retry_after_ms = NowMs() + delay;
    if (s.consecutive_failures < kMaxProfileProvisionFailures && on_provision_retry_needed_ && !shutting_down_)
      on_provision_retry_needed_(delay);
  }
  void EnqueueProvisionedBind(const std::string& bid, const std::string& email, uint64_t gen, std::string local_dir) {
    PendingIntent pi;
    pi.kind = IntentKind::kBindBucket; pi.bool_arg = true;
    pi.target_gen = gen; pi.obs_email = email; pi.dir = std::move(local_dir); pi.arg = bid;
    pi.dones.push_back([this, email, bid, gen](bool bok, std::string berr) {
      ProfileProvisionSlot& slot = UpsertProvisionSlot(email, bid);
      slot.in_flight = false;
      if (shutting_down_) { slot.created_local_dir.clear(); slot.created_auth_gen = 0; return; }
      if (bok) {
        slot.created_local_dir.clear(); slot.created_auth_gen = 0;
        slot.consecutive_failures = 0; slot.next_retry_after_ms = 0;
        return;
      }
      if (berr == "stale_generation" || berr == "account_mismatch" || berr == "unlinked_remote_delete" ||
          berr == "dir_already_bound" || gen != EffectiveAuthGeneration() ||
          !SyncEmailsEqualIgnoreCase(cfg_.account_email, email)) {
        slot.created_local_dir.clear(); slot.created_auth_gen = 0;
        return;
      }
      RecordProvisionFailure(email, bid);
    });
    EnqueuePending(std::move(pi));
  }
  void OnLocalProfileProvisioned(const std::string& bid, const std::string& email, uint64_t gen,
                                 bool ok, std::string local_dir, std::string /*err*/) {
    ProfileProvisionSlot& s = UpsertProvisionSlot(email, bid);
    if (shutting_down_) { s.in_flight = false; s.created_local_dir.clear(); s.created_auth_gen = 0; return; }
    if (has_uncommitted_high_water_generation() || gen != EffectiveAuthGeneration() ||
        !cfg_.feature_enabled || !cfg_.enabled || cfg_.account_email.empty() ||
        !SyncEmailsEqualIgnoreCase(cfg_.account_email, email)) {
      s.in_flight = false; s.created_local_dir.clear(); s.created_auth_gen = 0; return;
    }
    if (!IsObservedIndexForCurrentAccount(cfg_) ||
        IsProfileIdTombstonedInIndex(observed_profile_index_->doc, bid) ||
        FindRemoteUnlinkRecord(cfg_, bid, email) != nullptr) {
      s.in_flight = false; s.created_local_dir.clear(); s.created_auth_gen = 0; return;
    }
    if (!ok || local_dir.empty() || MapProfileDirToSyncSlug(local_dir).empty()) {
      s.in_flight = false;
      RecordProvisionFailure(email, bid);
      return;
    }
    if (IsBucketBoundLocally(cfg_, bid)) {
      s.in_flight = false; s.created_local_dir.clear(); s.created_auth_gen = 0;
      s.consecutive_failures = 0; s.next_retry_after_ms = 0;
      return;
    }
    // Retain `created_local_dir` and keep `in_flight = true` across `kBindBucket` so
    // transient disk write failures retry binding the SAME directory (zero orphan dirs).
    s.created_local_dir = local_dir;
    s.created_auth_gen = gen;
    EnqueueProvisionedBind(bid, email, gen, std::move(local_dir));
  }
  void EmitScanRetry() {
    if (on_scan_retry_needed_) {
      on_scan_retry_needed_(ComputeHelperRefreshRetryDelayMs(++scan_retry_count_));
    }
  }
  bool CanNotifyDrained() const { return !HasPendingWrite() && !needs_helper_verification() && on_queue_drained_; }
  void FireQueueDrained() { ++drain_notify_seq_; on_queue_drained_(); }

  struct SpaceMoveRequest {
    uint64_t move_id = 0, auth_generation = 0;
    std::string space_id, from_local_profile_dir, to_local_profile_dir;
    std::string from_bucket, to_bucket, account_email;
    bool in_flight = false, ever_dispatched = false, has_follow_up = false;
    std::string follow_up_to_local_profile_dir, follow_up_to_bucket;
    uint32_t consecutive_failures = 0;
    int64_t next_retry_after_ms = 0;
  };
  struct ActiveMoveHelper {
    uint64_t move_id = 0;
    std::string space_id;
    std::shared_ptr<std::atomic<bool>> cancel_flag;
  };

  bool IsSpaceMoveEffectivelyEnabled() const {
    if (shutting_down_ || !hydrated_ || !cfg_.feature_enabled || !cfg_.enabled || !cfg_.spaces ||
        cfg_.account_email.empty() || has_uncommitted_high_water_generation()) return false;
    auto disables = [&](const PendingIntent& pi) {
      return pi.kind == IntentKind::kSignOut ||
             (pi.kind == IntentKind::kSetFeatureEnabled && !pi.bool_arg) ||
             (pi.kind == IntentKind::kSetSyncEnabled && !pi.bool_arg) ||
             (pi.kind == IntentKind::kSetScope && pi.arg == "spaces" && !pi.bool_arg) ||
             (pi.kind == IntentKind::kApplyHelper && pi.helper_snap.valid &&
              (pi.helper_snap.signed_out || (!pi.helper_snap.account_email.empty() &&
               !SyncEmailsEqualIgnoreCase(pi.helper_snap.account_email, cfg_.account_email))));
    };
    if (write_in_flight_ && disables(in_flight_intent_)) return false;
    for (const auto& pi : write_queue_) if (disables(pi)) return false;
    return true;
  }
  bool HasDrainingCancelledSpaceMoveHelper() const {
    for (const auto& h : active_space_move_helpers_) {
      if (h.cancel_flag && h.cancel_flag->load(std::memory_order_acquire)) return true;
    }
    return false;
  }
  bool CanDispatchSpaceMoveNow() const {
    return IsSpaceMoveEffectivelyEnabled() && scan_state_ == ScanCompleteness::kComplete &&
           !needs_helper_verification() && !in_flight_switch_op_.has_value() &&
           !has_pending_auth_on_disk() && !HasDrainingCancelledSpaceMoveHelper();
  }
  bool IsSpaceMoveHelperActive(std::string_view space_id) const {
    for (const auto& h : active_space_move_helpers_) if (h.space_id == space_id) return true;
    return false;
  }
  void ReleaseActiveSpaceMoveHelper(uint64_t move_id) {
    for (size_t i = 0; i < active_space_move_helpers_.size(); ++i)
      if (active_space_move_helpers_[i].move_id == move_id) {
        active_space_move_helpers_.erase(active_space_move_helpers_.begin() + static_cast<ptrdiff_t>(i)); return;
      }
  }
  const ProfileBucketBinding* FindHealthyMoveBinding(std::string_view dir, std::string_view slug) const {
    const ProfileBucketBinding* b = FindProfileBucketBinding(cfg_, dir);
    if (!b || !IsValidSyncBucketArg(b->bucket_id) || b->foreign_account_paused || b->legacy_root_conflict_paused ||
        IsForeignPausedSlug(slug, {}) || IsLegacyConflictSlug(slug) ||
        IsUnlinkedRemoteDeleteActiveForAccount(cfg_, *b) || IsBindingBlockedByObservedIndex(*b)) return nullptr;
    return b;
  }
  bool HasActiveSpaceMoveForProfile(std::string_view slug) const {
    if (slug.empty()) return false;
    for (const auto& m : space_moves_) {
      if (!m.in_flight && m.consecutive_failures > 0) continue;
      if (install_sync_detail::BucketIdEqualsIgnoreCase(MapProfileDirToSyncSlug(m.from_local_profile_dir), slug) ||
          install_sync_detail::BucketIdEqualsIgnoreCase(MapProfileDirToSyncSlug(m.to_local_profile_dir), slug) ||
          (m.has_follow_up && install_sync_detail::BucketIdEqualsIgnoreCase(
                                  MapProfileDirToSyncSlug(m.follow_up_to_local_profile_dir), slug))) return true;
    }
    return false;
  }
  void ClearSpaceMoves(std::string_view reason) {
    const bool had = !space_moves_.empty() || !active_space_move_helpers_.empty();
    for (auto& h : active_space_move_helpers_) if (h.cancel_flag) h.cancel_flag->store(true, std::memory_order_release);
    space_moves_.clear();
    if (!reason.empty() && had) last_space_move_error_ = std::string(reason);
    if (on_space_moves_cleared_) on_space_moves_cleared_();
  }
  void UpdateObservedSpaceOwnerAfterMove(std::string_view space_id, std::string_view to_bucket, int64_t owner_ts) {
    if (owner_ts <= 0 || cfg_.account_email.empty()) return;
    if (!IsObservedIndexForCurrentAccount(cfg_)) {
      InboxProfileIndexDoc synth{1, 0, std::string(kPrimarySyncBucketId), {}, {}};
      for (const auto& b : cfg_.bucket_bindings)
        if (IsValidSyncBucketArg(b.bucket_id) && !b.foreign_account_paused && !b.legacy_root_conflict_paused &&
            !IsUnlinkedRemoteDeleteActiveForAccount(cfg_, b))
          synth.profiles.push_back({b.bucket_id, b.local_profile_dir, 1, 0, std::nullopt});
      observed_profile_index_ = ObservedProfileIndex{cfg_.account_email, EffectiveAuthGeneration(), std::move(synth)};
    }
    auto& doc = observed_profile_index_->doc;
    const std::string cpid = (install_sync_detail::BucketIdEqualsIgnoreCase(to_bucket, kPrimarySyncBucketId) &&
                              !doc.primary_profile_id.empty()) ? doc.primary_profile_id : std::string(to_bucket);
    if (LookupProfileStatusInIndex(doc, cpid) == 0) doc.profiles.push_back({cpid, cpid, 1, 0, std::nullopt});
    for (auto& so : doc.space_owners) {
      if (so.space_id != space_id) continue;
      if (owner_ts >= SyncLwwEffectiveTs(so.updated_at_ms, so.deleted_at_ms)) {
        so.profile_id = cpid; so.updated_at_ms = owner_ts; so.deleted_at_ms = 0;
      }
      return;
    }
    doc.space_owners.push_back({std::string(space_id), cpid, owner_ts, 0});
  }

  struct ObservedProfileIndex { std::string account_email; uint64_t auth_generation = 0; InboxProfileIndexDoc doc; };

  InstallSyncConfig cfg_, in_flight_candidate_;
  bool hydrated_ = false, write_in_flight_ = false, pumping_ = false, helper_refresh_in_flight_ = false;
  bool shutting_down_ = false, pumping_space_moves_ = false;
  uint64_t persisted_write_count_ = 0, high_water_generation_ = 0, scan_generation_ = 0;
  uint64_t next_scan_id_ = 0, active_scan_id_ = 0, drain_notify_seq_ = 0, retry_emit_count_ = 0;
  uint64_t refresh_required_epoch_ = 0, refresh_verified_epoch_ = 0, helper_refresh_started_epoch_ = 0;
  uint64_t last_provision_pump_gen_ = 0, next_space_move_id_ = 0;
  uint32_t helper_refresh_retry_count_ = 0, scan_retry_count_ = 0;
  ScanCompleteness scan_state_ = ScanCompleteness::kNotStarted;
  HelperInstallStateSnapshot committed_helper_snapshot_;
  std::optional<ObservedProfileIndex> observed_profile_index_;
  std::vector<ProfileProvisionSlot> provision_slots_;
  std::vector<SpaceMoveRequest> space_moves_;
  std::vector<ActiveMoveHelper> active_space_move_helpers_;
  std::string last_space_move_error_;
  std::vector<std::string> expected_scan_slugs_, paused_foreign_slugs_, legacy_conflict_slugs_;
  std::vector<ProfileScanObservation> active_scan_observations_, committed_scan_observations_;
  PersistFn persist_fn_;
  UnlinkHelperFn unlink_helper_fn_;
  MoveSpaceHelperFn move_space_helper_fn_;
  CreateLocalProfileFn create_local_profile_fn_;
  std::function<void()> on_queue_drained_;
  std::function<void(int64_t)> on_refresh_retry_needed_;
  std::function<void(int64_t)> on_scan_retry_needed_;
  std::function<void(int64_t)> on_provision_retry_needed_;
  std::function<void(const std::string&, const std::string&)> on_profile_bound_;
  std::function<void(int64_t)> on_space_move_retry_needed_;
  std::function<void(const std::string&, const std::string&)> on_space_move_completed_;
  std::function<void()> on_space_move_state_changed_;
  std::function<void()> on_space_moves_cleared_;
  std::function<int64_t()> now_ms_fn_;
  PendingIntent in_flight_intent_;
  std::deque<PendingIntent> write_queue_;
  std::optional<InFlightSwitchOp> in_flight_switch_op_;
  uint64_t next_switch_op_id_ = 0;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SYNC_INSTALL_CONTROLLER_POLICY_H_
