#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SYNC_INSTALL_CONTROLLER_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SYNC_INSTALL_CONTROLLER_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "base/callback_list.h"
#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/weak_ptr.h"
#include "base/no_destructor.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "chrome/browser/ui/zan/zan_sync_install_controller_policy.h"

namespace zan {

// Process-wide single-writer coordinator for PDR-014/016 browser-wide single
// sync account and per-profile bucket bindings (persisted in `global.json`).
class ZanSyncInstallController {
 public:
  using PersistCallback = base::OnceCallback<void(bool ok, std::string error)>;

  static ZanSyncInstallController* GetInstance();
  ZanSyncInstallController(const ZanSyncInstallController&) = delete;
  ZanSyncInstallController& operator=(const ZanSyncInstallController&) = delete;

  base::CallbackListSubscription RegisterChangeCallback(base::RepeatingClosure callback);
  const InstallSyncConfig& config() const { return core_.config(); }
  bool hydrated() const { return core_.hydrated(); }
  bool has_pending_writes() const { return core_.has_pending_writes(); }
  bool needs_helper_verification() const { return core_.needs_helper_verification(); }
  uint64_t effective_auth_generation() const { return core_.effective_auth_generation(); }
  ScanCompleteness scan_state() const { return core_.scan_state(); }
  SyncPrefs EffectiveSyncPrefs(std::string_view local_profile_dir) const;
  void SetFeatureEnabled(bool enabled, PersistCallback callback = {});
  void SetScope(std::string_view scope, bool enabled, PersistCallback callback = {});
  void SetSyncEnabled(bool enabled, uint64_t expected_auth_gen,
                      PersistCallback callback = {},
                      std::string_view account_email = {});

  void HydrateFromGlobalDict(const base::DictValue* global_dict, bool readable);
  void EnsureInitialized(const base::FilePath& user_data_dir, std::string_view requesting_profile_dir);
  InstallDecision ResolveInstallArgsForCommand(const base::FilePath& user_data_dir, std::string_view subcommand,
                                               std::string_view local_profile_dir, std::string_view observed_profile_email,
                                               SyncInstallArgs* out_args);
  bool ShouldBlockUpload(std::string_view local_profile_dir, std::string_view observed_profile_email = {}) const;
  void RefreshHelperSnapshotAsync(const base::FilePath& user_data_dir, bool force_rerun = false);
  void ConfirmForeignAccount(std::string_view local_profile_dir, PersistCallback callback = {});
  InstallDecision CancelForeignAccount(std::string_view local_profile_dir);
  void SignOutBrowserWide(PersistCallback callback = {},
                          std::optional<uint64_t> min_target_gen = std::nullopt);
  void ObserveInboxProfileIndex(const base::FilePath& user_data_dir,
                                const InboxProfileIndexDoc& index,
                                uint64_t observed_auth_gen,
                                std::string_view account_email = {});
  bool CanApplySyncInboxResult(std::string_view local_profile_dir,
                               uint64_t op_auth_generation,
                               const InboxProfileIndexDoc* observed_index = nullptr) const;
  bool ShouldHoldRemoteSpace(std::string_view local_profile_dir,
                             std::string_view space_id,
                             const InboxProfileIndexDoc* observed_index = nullptr) const;
  bool ShouldFilterRemoteSpacePatchEntry(std::string_view local_profile_dir,
                                         std::string_view space_id,
                                         bool is_tombstone,
                                         const InboxProfileIndexDoc* observed_index = nullptr) const;
  std::map<std::string, int64_t> CollectAuthoritativelyOwnedSpaces(
      std::string_view local_profile_dir,
      const InboxProfileIndexDoc* observed_index = nullptr) const;
  void OnSpaceMovedAcrossProfiles(const base::FilePath& user_data_dir,
                                  std::string_view space_id,
                                  std::string_view from_local_profile_dir,
                                  std::string_view to_local_profile_dir);
  void PumpDueSpaceMovesIfAny();
  const std::optional<PendingSwitchView>& pending_switch_view() const { return pending_switch_view_; }
  void OnStagedAccountSwitchDetected(const base::FilePath& user_data_dir,
                                     std::string_view from_email,
                                     std::string_view to_email,
                                     uint64_t expected_generation);
  void RetryAccountProbe(const base::FilePath& user_data_dir, PersistCallback callback = {});
  void CancelAccountSwitch(const base::FilePath& user_data_dir, PersistCallback callback = {});
  void ConfirmAccountSwitch(const base::FilePath& user_data_dir,
                            std::string_view requesting_profile_dir,
                            bool confirm,
                            std::string_view from_email,
                            std::string_view to_email,
                            PersistCallback callback = {});
  void ProbeProfileCombine(const base::FilePath& user_data_dir,
                           std::string_view profile_dir,
                           std::string_view profile_name,
                           PersistCallback callback = {});
  void CancelProfileCombine(std::string_view profile_dir, PersistCallback callback = {});
  void ConfirmProfileCombine(const base::FilePath& user_data_dir,
                             std::string_view profile_dir,
                             bool confirm,
                             std::string_view expected_email,
                             PersistCallback callback = {});
  static InstallSyncConfig InstallSyncConfigFromDict(const base::DictValue* install_dict);
  static base::DictValue InstallSyncConfigToDict(const InstallSyncConfig& cfg);
  static HelperInstallStateSnapshot ParseHelperInstallStateJson(std::string_view raw_json);
 private:
  friend class base::NoDestructor<ZanSyncInstallController>;
  struct DiskScanBundle {
    DiskScanBundle(); DiskScanBundle(DiskScanBundle&&);
    DiskScanBundle& operator=(DiskScanBundle&&); ~DiskScanBundle();
    bool scan_ok = true;
    HelperInstallStateSnapshot helper_snapshot;
    std::vector<ProfileScanObservation> observations;
  };
  ZanSyncInstallController(); ~ZanSyncInstallController();
  static DiskScanBundle ScanInstallDiskBlocking(base::FilePath user_data_dir,
                                                std::string requesting_profile_dir,
                                                bool read_legacy_sync_prefs);
  static HelperInstallStateSnapshot ReadHelperInstallStateBlocking(base::FilePath user_data_dir);
  static std::string GenerateSecondaryBucketId();
  void OnInitialStoreRead(base::FilePath user_data_dir, std::string requesting_profile_dir, base::DictValue state);
  void StartDiskScanIfNeeded(const base::FilePath& user_data_dir, const std::string& requesting_profile_dir);
  void OnDiskScanCompleted(uint64_t scan_id, uint64_t scan_gen, DiskScanBundle bundle);
  void ScheduleDiskScanRetry(const base::FilePath& user_data_dir, int64_t delay_ms);
  void OnDiskScanRetryTimer(base::FilePath user_data_dir);
  void OnHelperSnapshotLoaded(base::FilePath user_data_dir, HelperInstallStateSnapshot snap);
  void DispatchHelperSnapshotRead(const base::FilePath& user_data_dir);
  void ScheduleHelperRefreshRetry(const base::FilePath& user_data_dir, int64_t delay_ms);
  void OnHelperRefreshRetryTimer(base::FilePath user_data_dir);
  void RunHelperUnlinkProfile(const std::string& profile_slug,
                              const std::string& bucket_id,
                              const std::string& account_email,
                              InstallSyncControllerCore::PersistDoneCallback done);
  void RunHelperMoveSpace(const std::string& profile_slug,
                          const SyncMoveSpaceArgs& move_args,
                          const std::string& account_email,
                          std::shared_ptr<std::atomic<bool>> cancel_flag,
                          InstallSyncControllerCore::MoveSpaceDoneCallback done);
  void ScheduleSpaceMoveRetry(int64_t delay_ms);
  void OnSpaceMoveRetryTimer();
  void OnSpaceMoveCompleted(const std::string& from_local_profile_dir,
                            const std::string& to_local_profile_dir);
  void SyncPendingSwitchViewFromCommitted();
  void PumpPendingAuthReconcile();
  void ScheduleReconcileRetry(int64_t delay_ms);
  void OnReconcileRetryTimer();
  void RunSwitchHelperOp(InFlightSwitchOp op,
                         std::string subcommand,
                         bool confirm,
                         std::string expected_email,
                         SyncStagedSwitchArgs staged_args,
                         PersistCallback rpc_cb);
  void OnSwitchHelperOpFinished(InFlightSwitchOp op, PersistCallback rpc_cb, SyncStatusInfo st);
  void OnConfirmTombstonesCleared(InFlightSwitchOp op,
                                  PersistCallback rpc_cb,
                                  bool ok,
                                  uint64_t version,
                                  std::string error,
                                  base::DictValue applied_patch);
  void CompleteSwitchOpAndRunDeferred(const SwitchOpFinishPlan& plan,
                                      bool rpc_ok,
                                      std::string rpc_error,
                                      PersistCallback rpc_cb,
                                      bool enable_sync_after = false,
                                      uint64_t enable_gen = 0,
                                      std::string enable_email = {});
  void CreateLocalProfileForSync(const MissingLocalProfilePlanItem& item,
                                 const std::string& account_email,
                                 uint64_t auth_generation,
                                 std::function<void(bool ok, std::string local_profile_dir, std::string error)> done);
  void ScheduleProfileProvisionRetry(int64_t delay_ms);
  void OnProfileProvisionRetryTimer();
  void OnProvisionedProfileBound(const std::string& local_profile_dir, const std::string& bucket_id);
  void PersistInstallConfig(const InstallSyncConfig& candidate, InstallSyncControllerCore::PersistDoneCallback done);
  void NotifyChanged();

  InstallSyncControllerCore core_;
  bool init_in_flight_ = false, scan_in_flight_ = false;
  base::FilePath last_user_data_dir_;
  std::string last_requesting_profile_dir_;
  base::OneShotTimer scan_retry_timer_;
  base::OneShotTimer helper_refresh_retry_timer_;
  base::OneShotTimer profile_provision_retry_timer_;
  base::OneShotTimer space_move_retry_timer_;
  base::OneShotTimer reconcile_retry_timer_;
  std::optional<PendingSwitchView> pending_switch_view_;
  base::OnceClosure deferred_switch_action_;
  base::RepeatingClosureList change_callbacks_;
  base::WeakPtrFactory<ZanSyncInstallController> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SYNC_INSTALL_CONTROLLER_H_
