#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SYNC_COORDINATOR_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SYNC_COORDINATOR_H_

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/callback_list.h"
#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/power_monitor/power_observer.h"
#include "base/scoped_observation.h"
#include "base/supports_user_data.h"
#include "base/task/sequenced_task_runner.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_observer.h"
#include "chrome/browser/ui/browser_window/public/browser_collection_observer.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/zan/zan_sync_bookmarks.h"
#include "chrome/browser/ui/zan/zan_sync_data.h"
#include "chrome/browser/ui/zan/zan_sync_extensions.h"
#include "chrome/browser/ui/zan/zan_sync_history.h"
#include "chrome/browser/ui/zan/zan_sync_policy.h"
#include "chrome/browser/ui/zan/zan_sync_scheduler.h"
#include "net/base/network_change_notifier.h"
#include "services/network/public/cpp/network_connection_tracker.h"

namespace zan {

// Process-wide per-Original-Profile coordinator for Zan optional Google Drive
// sync (PDR-012). Owns the single SyncScheduler, timer, in-flight mutex,
// confirmed-persisted `prefs_` + serial FIFO write queue, cached status and
// otherDevices, ZanSharedStore dirty listener, and NetworkConnectionTracker
// observer.
class ZanSyncCoordinator
    : public base::SupportsUserData::Data,
      public ProfileObserver,
      public base::PowerSuspendObserver,
      public BrowserCollectionObserver,
      public network::NetworkConnectionTracker::NetworkConnectionObserver {
 public:
  using RpcCallback =
      base::OnceCallback<void(bool ok, const base::Value& result)>;

  // Returns the per-Original-Profile coordinator, or nullptr for OTR / Guest /
  // System profiles or profiles already shutting down.
  static ZanSyncCoordinator* ForProfile(Profile* profile);

  explicit ZanSyncCoordinator(Profile* profile);
  ZanSyncCoordinator(const ZanSyncCoordinator&) = delete;
  ZanSyncCoordinator& operator=(const ZanSyncCoordinator&) = delete;
  ~ZanSyncCoordinator() override;

  base::CallbackListSubscription RegisterChangeCallback(
      base::RepeatingClosure callback);

  // Hydrates `prefs_` ONCE on the first readable (`"ok"` or `"not_found"`)
  // `ZanSharedStore` load; subsequent store reads are ignored so coordinator
  // maintains sole ownership of `prefs_`.
  void OnProfileStoreDictLoaded(const base::DictValue* profile_dict,
                                bool readable);

  base::DictValue StatusToDict() const;
  base::ListValue OtherDevicesList() const;

  void SetFeatureEnabled(bool enabled, RpcCallback callback);
  void SetScope(std::string_view scope, bool enabled, RpcCallback callback);

  void OnBrowseTabChanged();
  void OnOtherDevicesOpened();
  void RequestMoveSpaceRefresh();

  void RunRpc(std::string subcommand,
              bool confirm,
              std::string expected_email,
              RpcCallback callback);
  void HandleSyncRpc(std::string_view method,
                     const base::DictValue& params,
                     RpcCallback callback);
  void CancelSignIn(RpcCallback callback);

  // ProfileObserver:
  void OnProfileWillBeDestroyed(Profile* profile) override;

  // base::PowerSuspendObserver:
  void OnSuspend() override;
  void OnResume() override;

  // BrowserCollectionObserver:
  void OnBrowserActivated(BrowserWindowInterface* browser) override;
  void OnBrowserDeactivated(BrowserWindowInterface* browser) override;
  void OnBrowserClosed(BrowserWindowInterface* browser) override;

  // network::NetworkConnectionTracker::NetworkConnectionObserver:
  void OnConnectionChanged(
      net::NetworkChangeNotifier::ConnectionType type) override;

 private:
  struct SyncRunResult {
    SyncRunResult();
    SyncRunResult(SyncRunResult&&);
    SyncRunResult& operator=(SyncRunResult&&);
    ~SyncRunResult();
    bool cancelled = false;
    bool outbox_written = false;
    bool inbox_spaces_error = false;
    SyncFileProbeStatus delete_remote_marker_probe =
        SyncFileProbeStatus::kNotFound;
    uint64_t built_dirty_seq = 0;
    SyncStatusInfo status;
    SyncInboxInfo inbox;
    SyncInboxData inbox_data;
    std::optional<base::DictValue> inbox_spaces_patch;
  };

  struct PendingPrefWrite {
    PendingPrefWrite();
    PendingPrefWrite(PendingPrefWrite&&);
    PendingPrefWrite& operator=(PendingPrefWrite&&);
    ~PendingPrefWrite();
    bool is_scope_off = false;
    std::optional<uint64_t> expected_session_gen;
    base::OnceCallback<void(SyncPrefs&)> mutate;
    base::OnceCallback<void(bool ok, std::string error)> done;
  };

  SyncPrefs EffectivePrefs() const;
  bool IsFeatureActive() const;
  void EnqueuePrefWrite(
      base::OnceCallback<void(SyncPrefs&)> mutate,
      base::OnceCallback<void(bool ok, std::string error)> done = {},
      std::optional<uint64_t> expected_session_gen = std::nullopt,
      bool is_scope_off = false);
  void PumpPrefWriteQueue();
  void OnPrefWriteDone(SyncPrefs candidate,
                       std::optional<uint64_t> expected_session_gen,
                       bool is_scope_off,
                       bool ok,
                       uint64_t version,
                       std::string error,
                       base::DictValue applied_patch);
  void OnScopeOffWriteSettled();

  void InvalidateLocalReads();
  void RefreshLocalStateAsync();
  void RefreshOAuthConfiguredAsync();
  void OnOAuthConfiguredLoaded(bool configured);
  void OnLocalStateLoaded(std::shared_ptr<std::atomic<bool>> active_guard,
                          SyncRunResult result);
  void ArmTimer();
  void OnTimerFired();
  void StartOperation(std::string subcommand,
                      bool confirm,
                      std::string expected_email,
                      RpcCallback callback);
  void OnHistorySeedReady(LoginSessionOperation op,
                          uint64_t sync_epoch,
                          uint64_t snap_seq);
  void ContinueBuildOutbox(LoginSessionOperation op,
                           uint64_t sync_epoch,
                           uint64_t snap_seq);
  void PopulateAdapterOutboxInputs(const SyncPrefs& eff,
                                   int64_t now_ms,
                                   SyncStoreSnapshotInput& input);
  void BuildAndLaunchOutbox(LoginSessionOperation op,
                            uint64_t sync_epoch,
                            uint64_t snap_seq,
                            std::vector<SyncOpenTabInput> open_tabs,
                            const base::DictValue* store_state);
  void OnOutboxStoreRead(LoginSessionOperation op,
                         uint64_t sync_epoch,
                         uint64_t snap_seq,
                         std::vector<SyncOpenTabInput> open_tabs,
                         base::DictValue state);
  void LaunchOperationTask(LoginSessionOperation op,
                           uint64_t sync_epoch,
                           std::string subcommand,
                           bool confirm,
                           std::string expected_email,
                           std::string outbox_json,
                           uint64_t built_dirty_seq);
  void OpenOAuthUrlInProfile(uint64_t op_gen,
                             std::string auth_url,
                             std::shared_ptr<std::atomic<int>> open_state);
  void OnOperationFinished(LoginSessionOperation op,
                           uint64_t sync_epoch,
                           std::string subcommand,
                           SyncRunResult result);
  struct OwnerVerifyPrepResult {
    bool ok = false;
    bool needs_tombstone_clear = false;
    bool needs_owner_write = false;
    bool delete_helper_marker = false;
  };
  static OwnerVerifyPrepResult PrepareOwnerVerificationOnIo(
      base::FilePath dir,
      base::FilePath user_data_dir,
      std::string profile_id,
      std::string norm_email);

  void CompleteSignOutAndPersist(LoginSessionOperation op,
                                 SyncStatusInfo status,
                                 SyncCleanupLevel cleanup_level,
                                 bool helper_err);
  void OnSignOutCleanupPrepared(LoginSessionOperation op,
                                uint64_t sign_out_gen,
                                bool helper_err,
                                bool prep_ok);
  void OnSignOutTombstonesCleared(LoginSessionOperation op,
                                  uint64_t sign_out_gen,
                                  bool helper_err,
                                  bool ok,
                                  uint64_t version,
                                  std::string error,
                                  base::DictValue applied_patch);
  void FinishSignOutCleanupAndPersist(LoginSessionOperation op,
                                      uint64_t sign_out_gen,
                                      bool helper_err,
                                      bool cleanup_ok);
  void FailSyncOperation(const LoginSessionOperation& op,
                         uint64_t sync_epoch,
                         std::string_view message,
                         std::string_view error_code,
                         std::optional<SyncStatusInfo> base_status = std::nullopt);
  bool CheckInFlightSyncOp(const LoginSessionOperation& op,
                           uint64_t sync_epoch);
  void AbortPendingPrefWrites(const char* error);
  void TeardownObserversAndCallbacks(const char* error);
  void OnInboxMerged(LoginSessionOperation op,
                     uint64_t sync_epoch,
                     SyncRunResult result,
                     bool ok,
                     uint64_t version,
                     std::string error,
                     base::DictValue applied_patch,
                     bool resync_needed);
  void ApplyPostSyncSuccess(const LoginSessionOperation& op,
                            int64_t now_ms,
                            SyncRunResult& result);
  scoped_refptr<base::SequencedTaskRunner> EnsureAdapterIoRunner();
  bool HasAdapterStateError() const;
  void ResetSessionRuntime(bool reset_scheduler = true);
  void ClearCachedAccountFieldsForNewEmail(std::string_view new_email);
  void SignOutSession();
  void BeginOwnerVerification(
      std::string account_email,
      std::vector<OtherDeviceInfo> verified_devices = {},
      base::OnceClosure on_done = {},
      bool reset_scheduler = true);
  void OnOwnerVerifyPrepared(uint64_t verify_gen,
                             std::string norm_email,
                             std::vector<OtherDeviceInfo> verified_devices,
                             base::OnceClosure on_done,
                             OwnerVerifyPrepResult prep);
  void OnOwnerVerifyTombstonesCleared(
      uint64_t verify_gen,
      std::string norm_email,
      std::vector<OtherDeviceInfo> verified_devices,
      base::OnceClosure on_done,
      bool needs_owner_write,
      bool delete_helper_marker,
      bool ok,
      uint64_t version,
      std::string error,
      base::DictValue applied_patch);
  void OnAdapterOwnerVerified(uint64_t verify_gen,
                              std::string norm_email,
                              std::vector<OtherDeviceInfo> verified_devices,
                              base::OnceClosure on_done,
                              bool ok);
  void ApplyDesiredScopeAdapters(SyncAdapterDesiredSet desired);
  void ReconcileScopeAdapters();
  void ResetScopeAdapters();
  void ScheduleAdapterWarmupCheck();
  void OnAdapterWarmupTimerFired();
  void ResetAdapterWarmupState();
  void OnScopeAdapterChanged(SyncDirtyKind kind, bool SyncPrefs::*scope_flag);
  void FinishOperation(const LoginSessionOperation& op,
                       bool ok,
                       std::optional<base::Value> payload = std::nullopt);
  void OnSharedStoreChanged(uintptr_t origin_id,
                            const base::DictValue& payload);
  void OnInstallControllerChanged();
  void RefreshInstallPaused(bool force_pause = false);
  void ResetInstallDeferralState();
  bool IsPermanentlyDeleted() const;
  void HaltForProfileDeletion();
  bool HaltIfProfileDeleted();
  void SetForeground(bool foreground);
  void RecomputeForegroundFromActiveBrowsers();
  void UnregisterPowerObserver();
  void FlushOnShutdownIfDirty();
  void NotifyChanged();

  raw_ptr<Profile> profile_;
  const std::string profile_id_;
  bool shutting_down_ = false;
  bool permanently_deleted_ = false;
  bool prefs_loaded_ = false;
  bool local_state_loaded_ = false;
  bool offline_ = false;
  bool suspended_ = false;
  bool foreground_ = true;
  bool power_observer_registered_ = false;
  bool oauth_configured_requested_ = false;
  std::optional<bool> oauth_configured_;
  bool pref_write_in_flight_ = false;
  bool runtime_feature_halted_ = false;
  bool runtime_enabled_halted_ = false;
  bool install_paused_ = false;
  bool install_defer_retry_pending_ = false;
  int consecutive_install_deferrals_ = 0;
  bool install_auth_gen_initialized_ = false;
  uint64_t last_observed_install_auth_gen_ = 0;
  uint64_t pre_op_install_auth_gen_ = 0;
  std::string in_flight_login_email_;
  uint64_t feature_intent_seq_ = 0;
  uint64_t dirty_seq_ = 1;
  uint64_t outbox_built_dirty_seq_ = 0;
  uint64_t in_flight_history_seq_ = 0;
  uint64_t history_adapter_gen_ = 0;
  uint64_t bookmarks_adapter_gen_ = 0;
  uint64_t extensions_adapter_gen_ = 0;
  uint64_t in_flight_history_gen_ = 0;
  uint64_t in_flight_bookmarks_gen_ = 0;
  uint64_t in_flight_extensions_gen_ = 0;
  SyncScopeMask in_flight_requested_scopes_;
  size_t pending_scope_off_writes_ = 0;
  std::optional<LoginSessionOperation> awaiting_history_seed_op_;
  uint64_t awaiting_history_seed_sync_epoch_ = 0;
  uint64_t awaiting_history_seed_snap_seq_ = 0;
  bool deferred_bookmarks_export_ = false;
  bool deferred_extensions_export_ = false;
  int adapter_warmup_retries_ = 0;
  LoginSession login_session_;

  scoped_refptr<base::SequencedTaskRunner> adapter_io_runner_;
  std::unique_ptr<ZanSyncHistoryAdapter> history_adapter_;
  std::unique_ptr<ZanSyncBookmarksAdapter> bookmarks_adapter_;
  std::unique_ptr<ZanSyncExtensionsAdapter> extensions_adapter_;
  base::OneShotTimer adapter_warmup_timer_;

  std::shared_ptr<std::atomic<bool>> active_op_cancel_;
  std::shared_ptr<std::atomic<bool>> local_read_active_;
  std::optional<uint64_t> active_op_export_sync_rev_;
  std::string active_op_scopes_csv_;
  RpcCallback active_op_cb_;
  base::OnceCallback<void(bool ok, std::string error)> active_pref_write_done_;
  SyncPrefs prefs_;  // Confirmed-persisted prefs only.
  std::deque<PendingPrefWrite> pref_write_queue_;
  SyncStatusInfo status_;
  std::vector<OtherDeviceInfo> other_devices_;
  SyncScheduler scheduler_;
  base::OneShotTimer timer_;

  base::RepeatingClosureList change_callbacks_;
  base::CallbackListSubscription shared_store_subscription_;
  base::CallbackListSubscription install_controller_subscription_;
  base::ScopedObservation<Profile, ProfileObserver> profile_observation_{this};
  base::ScopedObservation<GlobalBrowserCollection, BrowserCollectionObserver>
      browser_collection_observation_{this};
  base::ScopedObservation<
      network::NetworkConnectionTracker,
      network::NetworkConnectionTracker::NetworkConnectionObserver>
      network_observation_{this};
  base::WeakPtrFactory<ZanSyncCoordinator> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SYNC_COORDINATOR_H_
