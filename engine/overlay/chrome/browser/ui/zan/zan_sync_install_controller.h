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
#include "base/scoped_observation.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/profiles/profile_manager_observer.h"
#include "chrome/browser/ui/zan/zan_sync_install_controller_policy.h"
#include "chrome/browser/ui/zan/zan_sync_profile_shell_policy.h"

class Profile;

namespace zan {

// Process-wide single-writer coordinator for PDR-014/016 browser-wide single
// sync account and per-profile bucket bindings (persisted in `global.json`).
class ZanSyncInstallController : public ProfileManagerObserver {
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
  void OnRemoteProfileIndexObserved(const RemoteProfileIndexSnapshot& index,
                                    int64_t now_ms);
  bool IsLocalProfilePendingUnlink(std::string_view local_profile_dir) const;
  // ProfileManagerObserver:
  void OnProfileManagerDestroying() override;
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
  ZanSyncInstallController(); ~ZanSyncInstallController() override;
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
  void PersistInstallConfig(const InstallSyncConfig& candidate, InstallSyncControllerCore::PersistDoneCallback done);
  void EnsureProfileManagerObserved();
  void ApplyProfileShellActions(const ProfileShellActions& actions);
  void LaunchCreateProfileShell(const CreateShellRequest& req);
  void OnCreateProfileShellDone(std::string sync_profile_id,
                                uint64_t auth_generation,
                                uint64_t attempt_token,
                                Profile* created);
  void PersistProfileShellBinding(const PersistBindingRequest& req);
  void RollbackStaleProfileShellBinding(const RollbackBindingRequest& req);
  void UnlinkRemoteDeletedProfileBinding(const UnlinkBindingRequest& req);
  void OnPersistProfileShellBindingDone(std::string sync_profile_id,
                                        uint64_t auth_generation,
                                        uint64_t attempt_token,
                                        bool ok);
  void OnUnlinkProfileBindingDone(std::string bucket_id,
                                  uint64_t auth_generation,
                                  uint64_t attempt_token,
                                  bool ok);
  void ScheduleShellRetryTimer(int64_t delay_ms);
  void OnShellRetryTimerFired();
  void NotifyChanged();

  InstallSyncControllerCore core_;
  ProfileShellPolicyState shell_policy_;
  bool init_in_flight_ = false, scan_in_flight_ = false;
  base::FilePath last_user_data_dir_;
  std::string last_requesting_profile_dir_;
  base::OneShotTimer scan_retry_timer_;
  base::OneShotTimer helper_refresh_retry_timer_;
  base::OneShotTimer shell_retry_timer_;
  base::ScopedObservation<ProfileManager, ProfileManagerObserver>
      profile_manager_observation_{this};
  base::RepeatingClosureList change_callbacks_;
  base::WeakPtrFactory<ZanSyncInstallController> weak_factory_{this};
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SYNC_INSTALL_CONTROLLER_H_
