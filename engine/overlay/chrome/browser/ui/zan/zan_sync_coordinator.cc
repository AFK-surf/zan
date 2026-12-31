#include "chrome/browser/ui/zan/zan_sync_coordinator.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "base/files/file_util.h"
#include "base/files/important_file_writer.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/power_monitor/power_monitor.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/profiles/profile_attributes_entry.h"
#include "chrome/browser/profiles/profile_attributes_storage.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/ui/browser_window.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "chrome/browser/ui/zan/zan_sync_bridge.h"
#include "chrome/browser/ui/zan/zan_sync_install_controller.h"
#include "chrome/browser/ui/zan/zan_updater_bridge.h"
#include "chrome/browser/ui/zan/zan_window_group.h"
#include "components/version_info/version_info.h"
#include "content/public/browser/network_service_instance.h"
#include "ui/base/page_transition_types.h"
#include "ui/base/window_open_disposition.h"
#include "url/gurl.h"

namespace zan {

namespace {

const void* const kZanSyncCoordinatorKey = &kZanSyncCoordinatorKey;

void ResolveHostProfileDisplayMeta(std::string_view profile_id,
                                   std::string* out_name,
                                   std::optional<int64_t>* out_order) {
  if (out_name) out_name->clear();
  if (out_order) out_order->reset();
  ProfileManager* pm =
      g_browser_process ? g_browser_process->profile_manager() : nullptr;
  if (!pm) return;
  int64_t idx = 0;
  for (ProfileAttributesEntry* entry :
       pm->GetProfileAttributesStorage()
           .GetAllProfilesAttributesSortedForDisplay()) {
    if (!entry || entry->IsOmitted() || entry->IsEphemeral()) continue;
    const std::string local_dir = entry->GetPath().BaseName().AsUTF8Unsafe();
    if (MapProfileDirToSyncSlug(local_dir).empty()) continue;
    if (local_dir == profile_id) {
      if (out_name) *out_name = base::UTF16ToUTF8(entry->GetName());
      if (out_order) *out_order = idx;
      return;
    }
    ++idx;
  }
}

int64_t NowEpochMs() {
  return base::Time::Now().InMillisecondsSinceUnixEpoch();
}

bool HasSyncableProfileKeys(const base::DictValue* data) {
  if (!data) return false;
  for (const char* key :
       {"favorites", "folders", "pinnedTabs", "archivedTabs", "boosts"}) {
    if (data->contains(key)) return true;
  }
  return false;
}

void NormalizeSettledStatus(SyncStatusInfo& status, bool enabled) {
  if (status.state == "syncing") {
    status.state = enabled ? "error" : "signed_out";
    if (status.message.empty() || status.message == "Syncing...") {
      status.message = enabled ? "Sync was interrupted. Try again." : "";
    }
  }
}

bool CsvContainsToken(std::string_view csv, std::string_view token) {
  if (token.empty()) return false;
  size_t pos = 0;
  while (pos <= csv.size()) {
    const size_t comma = csv.find(',', pos);
    const size_t end = (comma == std::string_view::npos) ? csv.size() : comma;
    if (csv.substr(pos, end - pos) == token) return true;
    if (comma == std::string_view::npos) break;
    pos = comma + 1;
  }
  return false;
}

LoginSessionOpKind OpKindForSubcommand(std::string_view subcommand) {
  if (subcommand == "login") return LoginSessionOpKind::kLogin;
  if (subcommand == "logout") return LoginSessionOpKind::kLogout;
  if (subcommand == "delete-remote") return LoginSessionOpKind::kDeleteRemote;
  return LoginSessionOpKind::kSync;
}

constexpr const char* kAdapterStateFiles[3] = {
    "zan_sync_history_state.json",
    "zan_sync_bookmarks_state.json",
    "zan_sync_extensions_state.json",
};
constexpr char kAdapterOwnerFile[] = "zan_sync_adapter_owner.json";
constexpr char kAdapterCleanupPendingFile[] = "zan_sync_adapter_cleanup_pending";
constexpr char kSyncDirCleanupPendingFile[] = "adapter_cleanup_pending";

base::FilePath SyncProfileDirFile(const base::FilePath& user_data_dir,
                                  std::string_view profile_id,
                                  const char* filename) {
  const std::string slug = MapProfileDirToSyncSlug(profile_id);
  if (user_data_dir.empty() || slug.empty()) return {};
  return user_data_dir.AppendASCII("sync").AppendASCII("profiles")
      .AppendASCII(slug).AppendASCII(filename);
}

SyncFileProbeStatus ProbeSyncFileBlocking(const base::FilePath& path) {
  if (path.empty()) return SyncFileProbeStatus::kNotFound;
  switch (GetZanFileIdentityOnIo(path).status) {
    case ZanFileIdentity::Status::kFound:
      return SyncFileProbeStatus::kExists;
    case ZanFileIdentity::Status::kNotFound:
      return SyncFileProbeStatus::kNotFound;
    case ZanFileIdentity::Status::kError:
      return SyncFileProbeStatus::kError;
  }
}

bool DeleteOptionalSyncFileBlocking(const base::FilePath& path) {
  const SyncFileProbeStatus st = ProbeSyncFileBlocking(path);
  if (st == SyncFileProbeStatus::kNotFound) return true;
  if (st == SyncFileProbeStatus::kError) return false;
  return base::DeleteFile(path);
}

std::optional<SyncCleanupLevel> ReadPendingCleanupLevelBlocking(
    const base::FilePath& dir,
    const base::FilePath& sync_marker,
    SyncFileProbeStatus* out_helper_probe = nullptr) {
  const base::FilePath marker = dir.AppendASCII(kAdapterCleanupPendingFile);
  const SyncFileProbeStatus local_probe = ProbeSyncFileBlocking(marker);
  std::string raw;
  const bool local_read_ok =
      local_probe == SyncFileProbeStatus::kExists &&
      base::ReadFileToStringWithMaxSize(marker, &raw, 256);
  const SyncFileProbeStatus helper_probe =
      sync_marker.empty() ? SyncFileProbeStatus::kNotFound
                          : ProbeSyncFileBlocking(sync_marker);
  if (out_helper_probe) *out_helper_probe = helper_probe;
  return ParseLocalCleanupPendingMarker(local_probe, local_read_ok, raw,
                                        helper_probe);
}

bool WriteCleanupPendingMarkerBlocking(const base::FilePath& dir,
                                       SyncCleanupLevel level) {
  if (dir.empty() || level == SyncCleanupLevel::kNone) return false;
  const base::FilePath marker = dir.AppendASCII(kAdapterCleanupPendingFile);
  return base::ImportantFileWriter::WriteFileAtomically(
      marker, SerializeLocalCleanupPendingMarker(level));
}

bool DeleteAdapterFilesWithoutClearingMarkersBlocking(
    const base::FilePath& dir) {
  if (dir.empty()) return false;
  bool ok = true;
  auto del_pair = [&](const char* name) {
    for (const std::string& fn :
         {std::string(name), std::string(name) + ".tmp"}) {
      if (!DeleteOptionalSyncFileBlocking(dir.AppendASCII(fn))) ok = false;
    }
  };
  for (const char* name : kAdapterStateFiles) del_pair(name);
  del_pair(kAdapterOwnerFile);
  return ok;
}

bool DeleteCleanupPendingMarkersBlocking(base::FilePath dir,
                                         base::FilePath sync_marker) {
  if (dir.empty()) return false;
  const bool m1 = DeleteOptionalSyncFileBlocking(
      dir.AppendASCII(kAdapterCleanupPendingFile));
  const bool m2 =
      sync_marker.empty() || DeleteOptionalSyncFileBlocking(sync_marker);
  return m1 && m2;
}

bool WriteAdapterOwnerBlocking(const base::FilePath& dir,
                               std::string_view norm_email) {
  if (dir.empty() || norm_email.empty()) return false;
  const base::FilePath owner_path = dir.AppendASCII(kAdapterOwnerFile);
  base::DictValue root;
  root.Set("account_email", norm_email);
  auto payload = base::WriteJson(root);
  return payload &&
         base::ImportantFileWriter::WriteFileAtomically(owner_path, *payload);
}

bool StageCleanupOnIo(base::FilePath dir,
                      base::FilePath sync_marker,
                      SyncCleanupLevel requested_level) {
  if (dir.empty()) return false;
  const std::optional<SyncCleanupLevel> existing =
      ReadPendingCleanupLevelBlocking(dir, sync_marker);
  if (!existing) return false;
  const SyncCleanupLevel effective =
      MergeSyncCleanupLevel(*existing, requested_level);
  if (effective == SyncCleanupLevel::kNone) return true;
  if (!WriteCleanupPendingMarkerBlocking(dir, effective)) return false;
  if (effective == SyncCleanupLevel::kFullWipe &&
      !DeleteAdapterFilesWithoutClearingMarkersBlocking(dir)) {
    return false;
  }
  return true;
}

bool FinalizeOwnerVerificationOnIo(base::FilePath dir,
                                   base::FilePath sync_marker,
                                   std::string norm_email,
                                   bool write_owner,
                                   bool delete_helper_marker) {
  if (dir.empty() || norm_email.empty()) return false;
  if (write_owner && !WriteAdapterOwnerBlocking(dir, norm_email)) return false;
  return DeleteCleanupPendingMarkersBlocking(
      dir, delete_helper_marker ? sync_marker : base::FilePath());
}

SyncStateEmailReadResult ReadAuthoritativeStateEmailBlocking(
    const base::FilePath& user_data_dir,
    std::string_view profile_id) {
  const base::FilePath state_path =
      SyncProfileDirFile(user_data_dir, profile_id, "state.json");
  if (state_path.empty()) return {SyncStateEmailReadStatus::kNotFound, {}};
  base::File f(state_path, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!f.IsValid()) {
    return {f.error_details() == base::File::FILE_ERROR_NOT_FOUND
                ? SyncStateEmailReadStatus::kNotFound
                : SyncStateEmailReadStatus::kError,
            {}};
  }
  const int64_t len = f.GetLength();
  if (len <= 0 || len > static_cast<int64_t>(kMaxSyncStateJsonBytes))
    return {SyncStateEmailReadStatus::kError, {}};
  std::string raw(static_cast<size_t>(len), '\0');
  if (!f.ReadAtCurrentPosAndCheck(base::as_writable_byte_span(raw)))
    return {SyncStateEmailReadStatus::kError, {}};
  return ParseStateAccountEmailJson(raw);
}

}  // namespace

// static
ZanSyncCoordinator::OwnerVerifyPrepResult
ZanSyncCoordinator::PrepareOwnerVerificationOnIo(base::FilePath dir,
                                                 base::FilePath user_data_dir,
                                                 std::string profile_id,
                                                 std::string norm_email) {
  OwnerVerifyPrepResult res;
  if (dir.empty() || norm_email.empty()) return res;
  const base::FilePath sync_marker =
      SyncProfileDirFile(user_data_dir, profile_id, kSyncDirCleanupPendingFile);
  const auto state_read =
      ReadAuthoritativeStateEmailBlocking(user_data_dir, profile_id);
  if (state_read.status == SyncStateEmailReadStatus::kError) return res;
  if (state_read.status == SyncStateEmailReadStatus::kOk &&
      IsStateAccountConflicting(norm_email, state_read.account_email)) {
    (void)StageCleanupOnIo(dir, sync_marker, SyncCleanupLevel::kFullWipe);
    return res;
  }
  SyncFileProbeStatus helper_probe = SyncFileProbeStatus::kNotFound;
  const std::optional<SyncCleanupLevel> pending_level =
      ReadPendingCleanupLevelBlocking(dir, sync_marker, &helper_probe);
  if (!pending_level) return res;
  const base::FilePath owner_path = dir.AppendASCII(kAdapterOwnerFile);
  const SyncFileProbeStatus owner_probe = ProbeSyncFileBlocking(owner_path);
  if (owner_probe == SyncFileProbeStatus::kError) return res;
  std::string raw;
  SyncStateEmailReadResult owner_rd;
  if (owner_probe == SyncFileProbeStatus::kExists &&
      base::ReadFileToStringWithMaxSize(owner_path, &raw, 4096)) {
    owner_rd = ParseStateAccountEmailJson(raw);
  }
  const bool owner_valid = owner_rd.status == SyncStateEmailReadStatus::kOk &&
                           !owner_rd.account_email.empty();
  const SyncCleanupLevel cleanup_level = ComputeCleanupLevelForOwner(
      owner_valid, owner_rd.account_email, norm_email, *pending_level);
  if (cleanup_level == SyncCleanupLevel::kNone) {
    if (owner_rd.account_email != norm_email &&
        !WriteAdapterOwnerBlocking(dir, norm_email)) {
      return res;
    }
    res.ok = true;
    return res;
  }
  if (!StageCleanupOnIo(dir, sync_marker, cleanup_level)) return res;
  res.ok = true;
  res.needs_tombstone_clear = true;
  res.needs_owner_write = cleanup_level == SyncCleanupLevel::kFullWipe ||
                          !owner_valid ||
                          owner_rd.account_email != norm_email;
  res.delete_helper_marker =
      ShouldDeleteHelperCleanupMarker(helper_probe, cleanup_level);
  return res;
}

ZanSyncCoordinator::SyncRunResult::SyncRunResult() = default;
ZanSyncCoordinator::SyncRunResult::SyncRunResult(SyncRunResult&&) = default;
ZanSyncCoordinator::SyncRunResult&
ZanSyncCoordinator::SyncRunResult::operator=(SyncRunResult&&) = default;
ZanSyncCoordinator::SyncRunResult::~SyncRunResult() = default;

ZanSyncCoordinator::PendingPrefWrite::PendingPrefWrite() = default;
ZanSyncCoordinator::PendingPrefWrite::PendingPrefWrite(PendingPrefWrite&&) =
    default;
ZanSyncCoordinator::PendingPrefWrite&
ZanSyncCoordinator::PendingPrefWrite::operator=(PendingPrefWrite&&) = default;
ZanSyncCoordinator::PendingPrefWrite::~PendingPrefWrite() = default;

// static
ZanSyncCoordinator* ZanSyncCoordinator::ForProfile(Profile* profile) {
  if (!profile || profile->ShutdownStarted() ||
      !ShouldSyncBrowserContext(profile->IsOffTheRecord(),
                                profile->IsGuestSession(),
                                profile->IsSystemProfile())) {
    return nullptr;
  }
  Profile* original = profile->GetOriginalProfile();
  if (!original || original->ShutdownStarted()) return nullptr;
  if (IsProfileDeletionCommitted(
          original->GetPath().BaseName().AsUTF8Unsafe(), original->GetPath())) {
    return nullptr;
  }
  auto* existing = static_cast<ZanSyncCoordinator*>(
      original->GetUserData(kZanSyncCoordinatorKey));
  if (existing) return existing->HaltIfProfileDeleted() ? nullptr : existing;
  auto created = std::make_unique<ZanSyncCoordinator>(original);
  auto* raw = created.get();
  original->SetUserData(kZanSyncCoordinatorKey, std::move(created));
  return raw;
}

ZanSyncCoordinator::ZanSyncCoordinator(Profile* profile)
    : profile_(profile),
      profile_id_(profile->GetPath().BaseName().AsUTF8Unsafe()) {
  prefs_.profile_id = profile_id_;
  profile_observation_.Observe(profile);
  if (network::NetworkConnectionTracker* net_tracker =
          content::GetNetworkConnectionTracker()) {
    network_observation_.Observe(net_tracker);
    auto type = net::NetworkChangeNotifier::CONNECTION_UNKNOWN;
    if (net_tracker->GetConnectionType(
            &type, base::BindOnce(&ZanSyncCoordinator::OnConnectionChanged,
                                  weak_factory_.GetWeakPtr()))) {
      offline_ = type == net::NetworkChangeNotifier::CONNECTION_NONE;
      scheduler_.OnOnlineChanged(!offline_, NowEpochMs());
    }
  }
  if (auto* store = ZanSharedStore::GetInstance()) {
    shared_store_subscription_ = store->RegisterChangeCallback(
        base::BindRepeating(&ZanSyncCoordinator::OnSharedStoreChanged,
                            weak_factory_.GetWeakPtr()));
  }
  if (IsMultiProfileSyncEnabled()) {
    auto* install_ctrl = ZanSyncInstallController::GetInstance();
    if (install_ctrl->hydrated()) {
      last_observed_install_auth_gen_ = install_ctrl->config().auth_generation;
      install_auth_gen_initialized_ = true;
    }
    install_controller_subscription_ = install_ctrl->RegisterChangeCallback(
        base::BindRepeating(&ZanSyncCoordinator::OnInstallControllerChanged,
                            weak_factory_.GetWeakPtr()));
  }
  if (auto* pm = base::PowerMonitor::GetInstance();
      pm && pm->IsInitialized()) {
    power_observer_registered_ = true;
    suspended_ = pm->AddPowerSuspendObserverAndReturnSuspendedState(this);
    if (suspended_) {
      (void)scheduler_.OnSystemSuspendChanged(true, NowEpochMs());
    }
  }
  if (auto* collection = GlobalBrowserCollection::GetInstance()) {
    browser_collection_observation_.Observe(collection);
  }
}

ZanSyncCoordinator::~ZanSyncCoordinator() {
  shutting_down_ = true;
  ResetInstallDeferralState();
  if (active_op_cancel_) {
    active_op_cancel_->store(true, std::memory_order_release);
  }
  InvalidateLocalReads();
  timer_.Stop();
  ResetAdapterWarmupState();
  TeardownObserversAndCallbacks(
      permanently_deleted_ ? "profile_deleted" : "sync_unavailable");
}

base::CallbackListSubscription ZanSyncCoordinator::RegisterChangeCallback(
    base::RepeatingClosure callback) {
  return change_callbacks_.Add(std::move(callback));
}

SyncPrefs ZanSyncCoordinator::EffectivePrefs() const {
  if (IsMultiProfileSyncEnabled()) {
    SyncPrefs eff =
        ZanSyncInstallController::GetInstance()->EffectiveSyncPrefs(profile_id_);
    eff.feature_enabled = eff.feature_enabled && !runtime_feature_halted_;
    eff.enabled = eff.enabled && !runtime_enabled_halted_;
    return eff;
  }
  SyncPrefs eff = prefs_;
  eff.feature_enabled = prefs_.feature_enabled && !runtime_feature_halted_;
  eff.enabled = prefs_.enabled && !runtime_enabled_halted_;
  return eff;
}

bool ZanSyncCoordinator::IsFeatureActive() const {
  if (IsMultiProfileSyncEnabled()) {
    return ZanSyncInstallController::GetInstance()
               ->EffectiveSyncPrefs(profile_id_)
               .feature_enabled &&
           !runtime_feature_halted_;
  }
  return prefs_.feature_enabled && !runtime_feature_halted_;
}

void ZanSyncCoordinator::EnqueuePrefWrite(
    base::OnceCallback<void(SyncPrefs&)> mutate,
    base::OnceCallback<void(bool ok, std::string error)> done,
    std::optional<uint64_t> expected_session_gen,
    bool is_scope_off) {
  PendingPrefWrite entry;
  entry.is_scope_off = is_scope_off;
  entry.expected_session_gen = expected_session_gen;
  entry.mutate = std::move(mutate);
  entry.done = std::move(done);
  if (is_scope_off) ++pending_scope_off_writes_;
  pref_write_queue_.push_back(std::move(entry));
  PumpPrefWriteQueue();
}

void ZanSyncCoordinator::OnScopeOffWriteSettled() {
  if (pending_scope_off_writes_ > 0) --pending_scope_off_writes_;
  if (pending_scope_off_writes_ == 0 && !shutting_down_ && IsFeatureActive() &&
      EffectivePrefs().enabled && login_session_.can_export() &&
      scheduler_.is_signed_in()) {
    ArmTimer();
  }
}

void ZanSyncCoordinator::PumpPrefWriteQueue() {
  if (IsPermanentlyDeleted()) {
    HaltForProfileDeletion();
    return;
  }
  if (shutting_down_ || pref_write_in_flight_ || pref_write_queue_.empty()) {
    return;
  }
  PendingPrefWrite entry = std::move(pref_write_queue_.front());
  pref_write_queue_.pop_front();
  if (entry.expected_session_gen.has_value() &&
      (*entry.expected_session_gen != login_session_.generation ||
       !IsFeatureActive())) {
    if (entry.is_scope_off) OnScopeOffWriteSettled();
    if (entry.done) {
      std::move(entry.done).Run(false, IsFeatureActive()
                                           ? "sync_session_changed"
                                           : "sync_feature_disabled");
    }
    PumpPrefWriteQueue();
    return;
  }
  auto* store = ZanSharedStore::GetInstance();
  if (!store || !ZanSharedStore::IsSafeProfileId(profile_id_)) {
    if (entry.is_scope_off) OnScopeOffWriteSettled();
    if (entry.done) std::move(entry.done).Run(false, "sync_store_unavailable");
    PumpPrefWriteQueue();
    return;
  }
  SyncPrefs candidate = prefs_;
  candidate.profile_id = profile_id_;
  if (entry.mutate) std::move(entry.mutate).Run(candidate);
  pref_write_in_flight_ = true;
  active_pref_write_done_ = std::move(entry.done);
  base::DictValue patch;
  patch.Set("syncPrefs", SyncPrefsToDict(candidate));
  store->WriteProfile(
      profile_id_, std::move(patch), kSyncStoreOriginId,
      base::BindOnce(&ZanSyncCoordinator::OnPrefWriteDone,
                     weak_factory_.GetWeakPtr(), std::move(candidate),
                     entry.expected_session_gen, entry.is_scope_off));
}

void ZanSyncCoordinator::OnPrefWriteDone(
    SyncPrefs candidate,
    std::optional<uint64_t> expected_session_gen,
    bool is_scope_off,
    bool ok,
    uint64_t /*version*/,
    std::string error,
    base::DictValue /*applied_patch*/) {
  pref_write_in_flight_ = false;
  auto done = std::move(active_pref_write_done_);
  if (error == "profile_deleted") {
    HaltForProfileDeletion();
    if (done) std::move(done).Run(false, "profile_deleted");
    return;
  }
  if (shutting_down_) {
    if (done) {
      std::move(done).Run(
          false, permanently_deleted_ ? "profile_deleted" : "sync_unavailable");
    }
    return;
  }
  const bool stale =
      expected_session_gen.has_value() &&
      (*expected_session_gen != login_session_.generation ||
       !IsFeatureActive());
  if (ok && !stale) {
    prefs_ = std::move(candidate);
    status_.enabled = EffectivePrefs().enabled;
    ReconcileScopeAdapters();
  }
  if (done) std::move(done).Run(ok && !stale, std::move(error));
  if (is_scope_off) OnScopeOffWriteSettled();
  NotifyChanged();
  PumpPrefWriteQueue();
}

void ZanSyncCoordinator::AbortPendingPrefWrites(const char* error) {
  auto active_done = std::move(active_pref_write_done_);
  auto pending_writes = std::move(pref_write_queue_);
  pref_write_queue_.clear();
  if (active_done) std::move(active_done).Run(false, error);
  for (auto& entry : pending_writes) {
    if (entry.done) std::move(entry.done).Run(false, error);
  }
}

void ZanSyncCoordinator::TeardownObserversAndCallbacks(const char* error) {
  ResetScopeAdapters();
  in_flight_history_seq_ = 0;
  AbortPendingPrefWrites(error);
  if (active_op_cb_) std::move(active_op_cb_).Run(false, base::Value(error));
  login_session_.ClearActiveOp();
  pending_scope_off_writes_ = 0;
  shared_store_subscription_ = {};
  install_controller_subscription_ = {};
  UnregisterPowerObserver();
  browser_collection_observation_.Reset();
  network_observation_.Reset();
  profile_observation_.Reset();
}

void ZanSyncCoordinator::FailSyncOperation(
    const LoginSessionOperation& op,
    uint64_t sync_epoch,
    std::string_view message,
    std::string_view error_code,
    std::optional<SyncStatusInfo> base_status) {
  (void)scheduler_.OnSyncFailure(sync_epoch, NowEpochMs(), false, false);
  if (base_status.has_value()) status_ = std::move(*base_status);
  status_.state = "error";
  status_.message = std::string(message);
  status_.last_error_offline = false;
  status_.enabled = EffectivePrefs().enabled;
  status_.consecutive_failures = scheduler_.consecutive_failures();
  FinishOperation(op, false, base::Value(error_code));
}

bool ZanSyncCoordinator::CheckInFlightSyncOp(const LoginSessionOperation& op,
                                             uint64_t sync_epoch) {
  if (HaltIfProfileDeleted()) {
    FinishOperation(op, false,
                    base::Value(permanently_deleted_ ? "profile_deleted"
                                                     : "sync_unavailable"));
    return false;
  }
  if (!login_session_.MatchesOp(op) ||
      op.generation != login_session_.generation || !IsFeatureActive()) {
    FinishOperation(op, false,
                    base::Value(IsFeatureActive() ? "sync_session_changed"
                                                  : "sync_feature_disabled"));
    return false;
  }
  if (pending_scope_off_writes_ > 0 ||
      (active_op_cancel_ &&
       active_op_cancel_->load(std::memory_order_acquire)) ||
      active_op_scopes_csv_ != ComputeEnabledScopesCsv(EffectivePrefs())) {
    (void)scheduler_.CancelInFlightSync(sync_epoch);
    FinishOperation(op, false, base::Value("sync_cancelled"));
    return false;
  }
  return true;
}

void ZanSyncCoordinator::OnProfileWillBeDestroyed(Profile* /*profile*/) {
  const bool deleting = permanently_deleted_ || IsPermanentlyDeleted();
  if (deleting) permanently_deleted_ = true;
  shutting_down_ = true;
  ResetInstallDeferralState();
  if (active_op_cancel_) {
    active_op_cancel_->store(true, std::memory_order_release);
  }
  InvalidateLocalReads();
  timer_.Stop();
  ResetAdapterWarmupState();
  if (!deleting) {
    FlushOnShutdownIfDirty();
    if (!IsMultiProfileSyncEnabled()) {
      const bool pending_feature_off =
          runtime_feature_halted_ &&
          (prefs_.feature_enabled || pref_write_in_flight_ ||
           !pref_write_queue_.empty());
      const bool pending_enabled_off =
          runtime_enabled_halted_ &&
          (prefs_.enabled || pref_write_in_flight_ || !pref_write_queue_.empty());
      if (pending_feature_off || pending_enabled_off) {
        if (auto* store = ZanSharedStore::GetInstance();
            store && ZanSharedStore::IsSafeProfileId(profile_id_)) {
          SyncPrefs final_prefs = prefs_;
          final_prefs.profile_id = profile_id_;
          if (runtime_feature_halted_) final_prefs.feature_enabled = false;
          if (runtime_enabled_halted_) final_prefs.enabled = false;
          base::DictValue patch;
          patch.Set("syncPrefs", SyncPrefsToDict(final_prefs));
          store->WriteProfile(profile_id_, std::move(patch), kSyncStoreOriginId,
                              base::DoNothing());
        }
      }
    }
  }
  // Release scope adapters BEFORE KeyedServiceManager destroys KeyedServices.
  TeardownObserversAndCallbacks(
      deleting ? "profile_deleted" : "sync_unavailable");
  weak_factory_.InvalidateWeakPtrs();
  profile_ = nullptr;
}

void ZanSyncCoordinator::UnregisterPowerObserver() {
  if (!power_observer_registered_) return;
  if (auto* pm = base::PowerMonitor::GetInstance();
      pm && pm->IsInitialized()) {
    pm->RemovePowerSuspendObserver(this);
  }
  power_observer_registered_ = false;
}

void ZanSyncCoordinator::OnSuspend() {
  if (HaltIfProfileDeleted() || suspended_) return;
  suspended_ = true;
  (void)scheduler_.OnSystemSuspendChanged(true, NowEpochMs());
  timer_.Stop();
}

void ZanSyncCoordinator::OnResume() {
  if (HaltIfProfileDeleted() || !suspended_) return;
  suspended_ = false;
  (void)scheduler_.OnSystemSuspendChanged(false, NowEpochMs());
  if (!offline_ && scheduler_.is_signed_in()) ArmTimer();
}

void ZanSyncCoordinator::SetForeground(bool foreground) {
  if (HaltIfProfileDeleted() || foreground_ == foreground) return;
  foreground_ = foreground;
  (void)scheduler_.OnForegroundChanged(foreground_, NowEpochMs());
  if (!offline_ && !suspended_ && scheduler_.is_signed_in()) ArmTimer();
}

void ZanSyncCoordinator::OnBrowserActivated(BrowserWindowInterface* browser) {
  if (HaltIfProfileDeleted() || !profile_) return;
  Profile* original = profile_->GetOriginalProfile();
  const bool own_active =
      browser && !browser->IsDeleteScheduled() &&
      browser->GetType() == BrowserWindowInterface::TYPE_NORMAL &&
      browser->GetProfile() == original;
  SetForeground(own_active);
}

void ZanSyncCoordinator::OnBrowserDeactivated(BrowserWindowInterface* browser) {
  if (HaltIfProfileDeleted() || !profile_ || !foreground_) return;
  if (!browser || browser->GetProfile() != profile_->GetOriginalProfile()) {
    return;
  }
  // Defer recomputation to the end of the activation turn so switching between
  // two windows of the same profile does not briefly dip into background.
  base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&ZanSyncCoordinator::RecomputeForegroundFromActiveBrowsers,
                     weak_factory_.GetWeakPtr()));
}

void ZanSyncCoordinator::RecomputeForegroundFromActiveBrowsers() {
  if (HaltIfProfileDeleted() || !profile_) return;
  Profile* original = profile_->GetOriginalProfile();
  bool own_active = false;
  if (auto* collection = GlobalBrowserCollection::GetInstance()) {
    collection->ForEach(
        [&](BrowserWindowInterface* win) {
          if (win && !win->IsDeleteScheduled() &&
              win->GetType() == BrowserWindowInterface::TYPE_NORMAL &&
              win->GetProfile() == original && win->IsActive()) {
            own_active = true;
            return false;
          }
          return true;
        },
        BrowserCollection::Order::kActivation);
  }
  SetForeground(own_active);
}

void ZanSyncCoordinator::OnBrowserClosed(BrowserWindowInterface* browser) {
  if (HaltIfProfileDeleted() || !profile_ || !foreground_) return;
  Profile* original = profile_->GetOriginalProfile();
  if (!browser || browser->GetProfile() != original) return;
  bool has_live = false;
  if (auto* collection = GlobalBrowserCollection::GetInstance()) {
    collection->ForEach(
        [&](BrowserWindowInterface* win) {
          if (win && win != browser && !win->IsDeleteScheduled() &&
              win->GetType() == BrowserWindowInterface::TYPE_NORMAL &&
              win->GetProfile() == original) {
            has_live = true;
            return false;
          }
          return true;
        },
        BrowserCollection::Order::kActivation);
  }
  if (!has_live) SetForeground(false);
}

void ZanSyncCoordinator::OnConnectionChanged(
    net::NetworkChangeNotifier::ConnectionType type) {
  if (HaltIfProfileDeleted()) return;
  const bool was_offline = offline_;
  offline_ = type == net::NetworkChangeNotifier::CONNECTION_NONE;
  scheduler_.OnOnlineChanged(!offline_, NowEpochMs());
  if (!offline_ && !suspended_ && scheduler_.is_signed_in()) {
    if (IsMultiProfileSyncEnabled()) {
      ZanSyncInstallController::GetInstance()->PumpDueSpaceMovesIfAny();
    }
    ArmTimer();
  } else if (offline_) {
    timer_.Stop();
  }
  if (was_offline != offline_) NotifyChanged();
}

void ZanSyncCoordinator::OnProfileStoreDictLoaded(
    const base::DictValue* profile_dict,
    bool readable) {
  // Sole ownership invariant: hydrate `prefs_` once on first readable load.
  if (shutting_down_ || !readable || prefs_loaded_) return;
  prefs_ = SyncPrefsFromProfileDict(profile_dict, profile_id_);
  prefs_loaded_ = true;
  status_.enabled = EffectivePrefs().enabled;
  if (IsMultiProfileSyncEnabled()) {
    ZanSyncInstallController::GetInstance()->EnsureInitialized(
        GetZanUserDataDir(), profile_id_);
  }
  if (!IsFeatureActive()) {
    RefreshOAuthConfiguredAsync();
    return;
  }
  RefreshLocalStateAsync();
}

base::DictValue ZanSyncCoordinator::StatusToDict() const {
  const SyncPrefs eff = EffectivePrefs();
  SyncStatusInfo view = ProjectSyncStatusView(
      status_, eff, IsFeatureActive(), login_session_.is_busy(),
      login_session_.is_logout_op(), offline_, oauth_configured_);
  view = ApplyAdapterErrorToStatusView(std::move(view), eff.enabled,
                                       HasAdapterStateError(),
                                       login_session_.is_cleanup_failed());
  base::DictValue dict = SyncStatusToDict(view, eff);
  if (IsMultiProfileSyncEnabled()) {
    const InstallSyncConfig& icfg =
        ZanSyncInstallController::GetInstance()->config();
    const ProfileBucketBinding* binding =
        FindProfileBucketBinding(icfg, profile_id_);
    dict.Set("multiProfileSyncEnabled", true);
    dict.Set("bucketId", binding ? binding->bucket_id : std::string());
    dict.Set("foreignAccountPaused",
             binding ? binding->foreign_account_paused : false);
    dict.Set("foreignAccountEmail",
             binding ? binding->foreign_account_email : std::string());
    dict.Set("legacyRootConflictPaused",
             binding ? binding->legacy_root_conflict_paused : false);
    dict.Set("unlinkedRemoteDelete",
             binding ? IsUnlinkedRemoteDeleteActiveForAccount(icfg, *binding)
                     : false);
    if (!icfg.last_synced_email.empty()) {
      dict.Set("lastSyncedEmail", icfg.last_synced_email);
    }
    auto* controller = ZanSyncInstallController::GetInstance();
    if (const auto& sw = controller->pending_switch_view(); sw.has_value()) {
      base::DictValue sw_dict;
      sw_dict.Set("kind", sw->kind);
      sw_dict.Set("fromEmail", sw->from_email);
      sw_dict.Set("toEmail", sw->to_email);
      sw_dict.Set("profileId", sw->profile_id);
      sw_dict.Set("profileName", sw->profile_name);
      sw_dict.Set("probe", sw->probe);
      sw_dict.Set("deviceCount", sw->device_count);
      sw_dict.Set("hasMatchingProfile", sw->has_matching_profile);
      dict.Set("pendingSwitch", std::move(sw_dict));
    }
    if (ProfileManager* pm =
            g_browser_process ? g_browser_process->profile_manager() : nullptr) {
      base::ListValue profiles_list;
      for (ProfileAttributesEntry* entry :
           pm->GetProfileAttributesStorage().GetAllProfilesAttributes()) {
        if (!entry || entry->IsOmitted() || entry->IsEphemeral()) continue;
        const std::string local_dir = entry->GetPath().BaseName().AsUTF8Unsafe();
        if (MapProfileDirToSyncSlug(local_dir).empty()) continue;
        Profile* loaded = pm->GetProfileByPath(entry->GetPath());
        ZanSyncCoordinator* coord = loaded ? ForProfile(loaded) : nullptr;
        const bool is_syncing = coord && coord->login_session_.is_busy();
        const bool is_reauth = coord && coord->status_.state == "paused_reauth";
        const SyncProfileProjection proj = ProjectSyncProfileItemState(
            icfg, local_dir, loaded != nullptr, is_syncing, is_reauth);
        base::DictValue item;
        item.Set("profileId", local_dir);
        item.Set("name", base::UTF16ToUTF8(entry->GetName()));
        item.Set("state", proj.state);
        item.Set("pausedEmail", proj.paused_email);
        profiles_list.Append(std::move(item));
      }
      dict.Set("profiles", std::move(profiles_list));
    }
  }
  return dict;
}

base::ListValue ZanSyncCoordinator::OtherDevicesList() const {
  if (!IsFeatureActive() || !EffectivePrefs().enabled ||
      !login_session_.can_show_devices()) {
    return base::ListValue();
  }
  return OtherDevicesToList(other_devices_);
}

void ZanSyncCoordinator::SetFeatureEnabled(bool enabled, RpcCallback callback) {
  if (HaltIfProfileDeleted()) {
    std::move(callback).Run(
        false, base::Value(permanently_deleted_ ? "profile_deleted"
                                                : "sync_unavailable"));
    return;
  }
  if (!prefs_loaded_) {
    std::move(callback).Run(false, base::Value("sync_prefs_not_loaded"));
    return;
  }
  if (IsMultiProfileSyncEnabled() &&
      !ZanSyncInstallController::GetInstance()->hydrated()) {
    std::move(callback).Run(false, base::Value("sync_prefs_not_loaded"));
    return;
  }
  const bool multi_pending =
      IsMultiProfileSyncEnabled() &&
      ZanSyncInstallController::GetInstance()->has_pending_writes();
  if (enabled && IsFeatureActive() && !multi_pending) {
    std::move(callback).Run(true, base::Value(true));
    return;
  }
  const uint64_t intent = ++feature_intent_seq_;
  if (!enabled) {
    runtime_feature_halted_ = true;
    ++dirty_seq_;
    if (active_op_cancel_) {
      active_op_cancel_->store(true, std::memory_order_release);
    }
    login_session_.DisableFeature();
    ResetSessionRuntime();
    local_state_loaded_ = false;
    if (!oauth_configured_) RefreshOAuthConfiguredAsync();
    NotifyChanged();
  }
  auto done_cb = base::BindOnce(
      [](base::WeakPtr<ZanSyncCoordinator> self, bool want_on,
         uint64_t intent_seq, RpcCallback cb, bool ok, std::string error) {
        const std::string err = ResolvePrefWriteRpcError(
            ok, error, static_cast<bool>(self),
            self ? self->shutting_down_ : true,
            self ? self->permanently_deleted_ : false);
        if (!err.empty()) {
          std::move(cb).Run(false, base::Value(err));
          return;
        }
        if (want_on && intent_seq == self->feature_intent_seq_) {
          self->runtime_feature_halted_ = false;
          self->local_state_loaded_ = false;
          self->ResetAdapterWarmupState();
          if (!self->login_session_.is_busy()) {
            self->RefreshLocalStateAsync();
          }
        } else if (!want_on && IsMultiProfileSyncEnabled() &&
                   intent_seq == self->feature_intent_seq_) {
          self->runtime_feature_halted_ = false;
        }
        if (IsMultiProfileSyncEnabled()) {
          self->status_.enabled = self->EffectivePrefs().enabled;
          self->ReconcileScopeAdapters();
          self->NotifyChanged();
        }
        std::move(cb).Run(true, base::Value(true));
      },
      weak_factory_.GetWeakPtr(), enabled, intent, std::move(callback));
  if (IsMultiProfileSyncEnabled()) {
    ZanSyncInstallController::GetInstance()->SetFeatureEnabled(
        enabled, std::move(done_cb));
    return;
  }
  EnqueuePrefWrite(
      base::BindOnce([](bool on, SyncPrefs& c) { c.feature_enabled = on; },
                     enabled),
      std::move(done_cb));
}

void ZanSyncCoordinator::SetScope(std::string_view scope,
                                  bool enabled,
                                  RpcCallback callback) {
  if (HaltIfProfileDeleted()) {
    std::move(callback).Run(
        false, base::Value(permanently_deleted_ ? "profile_deleted"
                                                : "sync_unavailable"));
    return;
  }
  if (!prefs_loaded_) {
    std::move(callback).Run(false, base::Value("sync_prefs_not_loaded"));
    return;
  }
  if (IsMultiProfileSyncEnabled() &&
      !ZanSyncInstallController::GetInstance()->hydrated()) {
    std::move(callback).Run(false, base::Value("sync_prefs_not_loaded"));
    return;
  }
  if (!IsFeatureActive()) {
    std::move(callback).Run(false, base::Value("sync_feature_disabled"));
    return;
  }
  if (scope != "tabs" && scope != "history" && scope != "spaces" &&
      scope != "bookmarks" && scope != "extensions") {
    std::move(callback).Run(false, base::Value("invalid_scope"));
    return;
  }
  if (!enabled && login_session_.is_sync_op() && active_op_cancel_ &&
      CsvContainsToken(active_op_scopes_csv_, scope)) {
    active_op_cancel_->store(true, std::memory_order_release);
  }
  ++dirty_seq_;
  if (IsMultiProfileSyncEnabled()) {
    if (!enabled) ++pending_scope_off_writes_;
    ZanSyncInstallController::GetInstance()->SetScope(
        scope, enabled,
        base::BindOnce(
            [](base::WeakPtr<ZanSyncCoordinator> self, bool on, RpcCallback cb,
               bool ok, std::string error) {
              if (self && !on) self->OnScopeOffWriteSettled();
              const std::string err = ResolvePrefWriteRpcError(
                  ok, error, static_cast<bool>(self),
                  self ? self->shutting_down_ : true,
                  self ? self->permanently_deleted_ : false);
              if (!err.empty()) {
                std::move(cb).Run(false, base::Value(err));
                return;
              }
              self->ReconcileScopeAdapters();
              if (on && self->IsFeatureActive() &&
                  self->EffectivePrefs().enabled &&
                  self->scheduler_.is_signed_in()) {
                self->ResetAdapterWarmupState();
                self->scheduler_.MarkDirty(SyncDirtyKind::kStructural,
                                           NowEpochMs());
                self->ArmTimer();
              }
              self->NotifyChanged();
              std::move(cb).Run(true, base::Value(true));
            },
            weak_factory_.GetWeakPtr(), enabled, std::move(callback)));
    return;
  }
  std::string scope_name(scope);
  EnqueuePrefWrite(
      base::BindOnce(
          [](std::string sc, bool on, SyncPrefs& c) {
            if (sc == "tabs") c.tabs = on;
            else if (sc == "history") c.history = on;
            else if (sc == "spaces") c.spaces = on;
            else if (sc == "bookmarks") c.bookmarks = on;
            else if (sc == "extensions") c.extensions = on;
          },
          std::move(scope_name), enabled),
      base::BindOnce(
          [](base::WeakPtr<ZanSyncCoordinator> self, bool on, RpcCallback cb,
             bool ok, std::string error) {
            const std::string err = ResolvePrefWriteRpcError(
                ok, error, static_cast<bool>(self),
                self ? self->shutting_down_ : true,
                self ? self->permanently_deleted_ : false);
            if (!err.empty()) {
              std::move(cb).Run(false, base::Value(err));
              return;
            }
            if (on && self->IsFeatureActive() &&
                self->EffectivePrefs().enabled &&
                self->scheduler_.is_signed_in()) {
              self->ResetAdapterWarmupState();
              self->scheduler_.MarkDirty(SyncDirtyKind::kStructural,
                                         NowEpochMs());
              self->ArmTimer();
            }
            std::move(cb).Run(true, base::Value(true));
          },
          weak_factory_.GetWeakPtr(), enabled, std::move(callback)),
      std::nullopt, /*is_scope_off=*/!enabled);
}

void ZanSyncCoordinator::OnBrowseTabChanged() {
  if (HaltIfProfileDeleted()) return;
  const SyncPrefs eff = EffectivePrefs();
  if (!eff.feature_enabled || !eff.enabled || !eff.tabs ||
      !scheduler_.is_signed_in()) {
    return;
  }
  ++dirty_seq_;
  scheduler_.MarkDirty(SyncDirtyKind::kBrowse, NowEpochMs());
  ArmTimer();
}

void ZanSyncCoordinator::OnOtherDevicesOpened() {
  if (HaltIfProfileDeleted()) return;
  const SyncPrefs eff = EffectivePrefs();
  if (!eff.feature_enabled || !eff.enabled ||
      !scheduler_.is_signed_in() || offline_) {
    return;
  }
  if (scheduler_.OnOtherDevicesOpened(NowEpochMs()).has_value()) {
    ArmTimer();
  }
}

// Signals cancellation for an in-flight `login`. Returning with the operation
// still busy (`state = "syncing"`) is expected until the helper exits within
// the 50ms poll slice and `FinishOperation` clears state and notifies again.
void ZanSyncCoordinator::CancelSignIn(RpcCallback callback) {
  if (HaltIfProfileDeleted()) {
    if (callback) {
      std::move(callback).Run(
          false, base::Value(permanently_deleted_ ? "profile_deleted"
                                                  : "sync_unavailable"));
    }
    return;
  }
  if (!login_session_.CancelLogin()) {
    if (callback) std::move(callback).Run(true, base::Value(StatusToDict()));
    return;
  }
  if (active_op_cancel_) {
    active_op_cancel_->store(true, std::memory_order_release);
  }
  ResetSessionRuntime();
  local_state_loaded_ = false;
  NotifyChanged();
  if (callback) std::move(callback).Run(true, base::Value(StatusToDict()));
}

void ZanSyncCoordinator::HandleSyncRpc(std::string_view method,
                                       const base::DictValue& params,
                                       RpcCallback callback) {
  if (auto sub = ResolveSyncRpcSubcommand(method)) {
    const bool is_del = (*sub == "delete-remote");
    const bool confirm = is_del && params.FindBool("confirm").value_or(false);
    const std::string* email =
        is_del ? params.FindString("expectedEmail") : nullptr;
    RunRpc(std::move(*sub), confirm, email ? *email : std::string(),
           std::move(callback));
    return;
  }
  if (!IsMultiProfileSyncEnabled()) {
    std::move(callback).Run(false, base::Value("multi_profile_sync_disabled"));
    return;
  }
  auto* ctrl = ZanSyncInstallController::GetInstance();
  const std::string confirm_to =
      (method == "syncConfirmAccountSwitch" && params.FindString("toEmail"))
          ? ValidateExpectedSyncEmail(*params.FindString("toEmail"))
          : std::string();
  auto wrap = base::BindOnce(
      [](base::WeakPtr<ZanSyncCoordinator> self, RpcCallback cb,
         std::string new_email, bool ok, std::string err) {
        if (!cb) return;
        if (ok) {
          if (self && !new_email.empty()) {
            self->ClearCachedAccountFieldsForNewEmail(new_email);
          }
          std::move(cb).Run(
              true, self ? base::Value(self->StatusToDict()) : base::Value(true));
        } else {
          std::move(cb).Run(
              false, base::Value(err.empty() ? "sync_switch_failed" : err));
        }
      },
      weak_factory_.GetWeakPtr(), std::move(callback), confirm_to);
  const base::FilePath udd = GetZanUserDataDir();
  if (method == "syncRetryAccountProbe") {
    ctrl->RetryAccountProbe(udd, std::move(wrap));
  } else if (method == "syncCancelAccountSwitch") {
    ctrl->CancelAccountSwitch(udd, std::move(wrap));
  } else if (method == "syncConfirmAccountSwitch") {
    const bool confirm = params.FindBool("confirm").value_or(false);
    const std::string* from = params.FindString("fromEmail");
    const std::string* to = params.FindString("toEmail");
    ctrl->ConfirmAccountSwitch(udd, profile_id_, confirm,
                               from ? *from : std::string(),
                               to ? *to : std::string(), std::move(wrap));
  } else if (method == "syncProbeProfileCombine") {
    const std::string* pid = params.FindString("profileId");
    const std::string pdir = pid ? *pid : std::string();
    std::string pname;
    if (ProfileManager* pm =
            g_browser_process ? g_browser_process->profile_manager() : nullptr) {
      for (ProfileAttributesEntry* e :
           pm->GetProfileAttributesStorage().GetAllProfilesAttributes()) {
        if (e && e->GetPath().BaseName().AsUTF8Unsafe() == pdir) {
          pname = base::UTF16ToUTF8(e->GetName());
          break;
        }
      }
    }
    ctrl->ProbeProfileCombine(udd, pdir, pname, std::move(wrap));
  } else if (method == "syncCancelProfileCombine") {
    const std::string* pid = params.FindString("profileId");
    ctrl->CancelProfileCombine(pid ? *pid : std::string(), std::move(wrap));
  } else if (method == "syncConfirmProfileCombine") {
    const bool confirm = params.FindBool("confirm").value_or(false);
    const std::string* pid = params.FindString("profileId");
    const std::string* email = params.FindString("expectedEmail");
    ctrl->ConfirmProfileCombine(udd, pid ? *pid : std::string(), confirm,
                                email ? *email : std::string(), std::move(wrap));
  } else {
    std::move(wrap).Run(false, "unsupported_sync_rpc");
  }
}

void ZanSyncCoordinator::RunRpc(std::string subcommand,
                                bool confirm,
                                std::string expected_email,
                                RpcCallback callback) {
  if (subcommand == "cancel-login" || subcommand == "syncCancelSignIn") {
    CancelSignIn(std::move(callback));
    return;
  }
  if (HaltIfProfileDeleted()) {
    std::move(callback).Run(
        false, base::Value(permanently_deleted_ ? "profile_deleted"
                                                : "sync_unavailable"));
    return;
  }
  if (!prefs_loaded_) {
    std::move(callback).Run(false, base::Value("sync_prefs_not_loaded"));
    return;
  }
  if (login_session_.is_busy()) {
    std::move(callback).Run(false, base::Value("sync_busy"));
    return;
  }
  const SyncPrefs eff = EffectivePrefs();
  if (subcommand != "logout" && !eff.feature_enabled) {
    std::move(callback).Run(false, base::Value("sync_feature_disabled"));
    return;
  }
  if (subcommand == "sync" && !eff.enabled) {
    std::move(callback).Run(false, base::Value("sync_not_enabled"));
    return;
  }
  if (subcommand == "delete-remote") {
    const std::string valid_email = ValidateExpectedSyncEmail(expected_email);
    if (!confirm || valid_email.empty() || status_.account_email.empty() ||
        !SyncEmailsEqualIgnoreCase(valid_email, status_.account_email)) {
      std::move(callback).Run(false,
                              base::Value("delete_confirmation_mismatch"));
      return;
    }
    expected_email = valid_email;
  }
  if (subcommand == "sync") {
    if (pending_scope_off_writes_ > 0) {
      std::move(callback).Run(false, base::Value("sync_prefs_updating"));
      return;
    }
    if (!local_state_loaded_ || !login_session_.can_export() ||
        !scheduler_.is_signed_in()) {
      if (!local_state_loaded_) RefreshLocalStateAsync();
      std::move(callback).Run(false, base::Value("sync_not_ready"));
      return;
    }
    if (offline_) {
      std::move(callback).Run(false, base::Value("sync_offline"));
      return;
    }
  }
  StartOperation(std::move(subcommand), confirm, std::move(expected_email),
                 std::move(callback));
}

void ZanSyncCoordinator::RefreshOAuthConfiguredAsync() {
  if (shutting_down_ || oauth_configured_requested_) return;
  oauth_configured_requested_ = true;
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE,
      {base::MayBlock(), base::TaskPriority::BEST_EFFORT,
       base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
      base::BindOnce(
          [](base::FilePath ed) {
            return ReadSyncOAuthConfigBlocking(ed).IsConfigured();
          },
          GetZanExecutableDir()),
      base::BindOnce(&ZanSyncCoordinator::OnOAuthConfiguredLoaded,
                     weak_factory_.GetWeakPtr()));
}

void ZanSyncCoordinator::OnOAuthConfiguredLoaded(bool configured) {
  if (shutting_down_ || permanently_deleted_) return;
  oauth_configured_ = configured;
  if (!local_state_loaded_) status_.configured = configured;
  NotifyChanged();
}

void ZanSyncCoordinator::InvalidateLocalReads() {
  if (local_read_active_) {
    local_read_active_->store(false, std::memory_order_release);
    local_read_active_.reset();
  }
}

void ZanSyncCoordinator::RefreshLocalStateAsync() {
  if (HaltIfProfileDeleted() || login_session_.is_busy() ||
      profile_id_.empty() || !IsFeatureActive()) {
    return;
  }
  InvalidateLocalReads();
  auto active_guard = std::make_shared<std::atomic<bool>>(true);
  local_read_active_ = active_guard;
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE,
      {base::MayBlock(), base::TaskPriority::BEST_EFFORT,
       base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
      base::BindOnce(
          [](base::FilePath udd, base::FilePath ed, std::string pid, bool en,
             std::shared_ptr<std::atomic<bool>> active) {
            SyncRunResult res;
            if (!active || !active->load(std::memory_order_acquire)) {
              return res;
            }
            res.status = ReadSyncStatusBlocking(
                udd, ed, pid, en,
                /*allow_avatar_read=*/active->load(std::memory_order_acquire));
            if (!active->load(std::memory_order_acquire)) {
              return res;
            }
            res.inbox = ReadSyncInboxBlocking(udd, pid);
            return res;
          },
          GetZanUserDataDir(), GetZanExecutableDir(), profile_id_,
          EffectivePrefs().enabled, active_guard),
      base::BindOnce(&ZanSyncCoordinator::OnLocalStateLoaded,
                     weak_factory_.GetWeakPtr(), active_guard));
}

void ZanSyncCoordinator::OnLocalStateLoaded(
    std::shared_ptr<std::atomic<bool>> active_guard,
    SyncRunResult result) {
  if (shutting_down_ || local_read_active_ != active_guard ||
      login_session_.is_busy() || !IsFeatureActive()) {
    return;
  }
  local_read_active_.reset();
  const SyncPrefs eff = EffectivePrefs();
  local_state_loaded_ = true;
  oauth_configured_ = result.status.configured;
  status_ = std::move(result.status);
  NormalizeSettledStatus(status_, eff.enabled);
  status_.enabled = eff.enabled;
  bool install_hydrated = false;
  bool should_block_upload = false;
  InstallSyncConfig install_cfg;
  if (IsMultiProfileSyncEnabled()) {
    auto* install_ctrl = ZanSyncInstallController::GetInstance();
    install_hydrated = install_ctrl->hydrated();
    install_cfg = install_ctrl->config();
    should_block_upload =
        install_ctrl->ShouldBlockUpload(profile_id_, status_.account_email);
  }
  const LocalProfileAccountResolution account_res =
      ResolveLocalProfileAccountOnLoad(
          IsMultiProfileSyncEnabled(), eff.enabled, install_hydrated,
          install_cfg, should_block_upload, status_.account_email,
          status_.state);
  RefreshInstallPaused();
  if (account_res.action == LocalProfileAccountAction::kActivate) {
    status_.account_email = account_res.resolved_account_email;
    status_.state = account_res.resolved_state;
    BeginOwnerVerification(status_.account_email,
                           std::move(result.inbox.other_devices));
  } else {
    SignOutSession();
  }
  NotifyChanged();
}

void ZanSyncCoordinator::ArmTimer() {
  timer_.Stop();
  const SyncPrefs eff = EffectivePrefs();
  if (!ShouldArmSyncTimer(HaltIfProfileDeleted(), login_session_.is_busy(),
                          install_paused_, install_defer_retry_pending_,
                          pending_scope_off_writes_, eff.feature_enabled,
                          eff.enabled, login_session_.can_export())) {
    return;
  }
  const int64_t now_ms = NowEpochMs();
  const std::optional<int64_t> due = scheduler_.NextDueMs(now_ms);
  if (!due.has_value()) return;
  const int64_t delay_ms = *due > now_ms ? (*due - now_ms) : 0;
  timer_.Start(FROM_HERE, base::Milliseconds(delay_ms),
               base::BindOnce(&ZanSyncCoordinator::OnTimerFired,
                              weak_factory_.GetWeakPtr()));
}

void ZanSyncCoordinator::OnTimerFired() {
  if (HaltIfProfileDeleted()) return;
  const SyncPrefs eff = EffectivePrefs();
  if (login_session_.is_busy() || install_paused_ ||
      pending_scope_off_writes_ > 0 || !eff.feature_enabled || !eff.enabled ||
      offline_ || !login_session_.can_export() || !scheduler_.is_signed_in()) {
    return;
  }
  const int64_t now_ms = NowEpochMs();
  if (!scheduler_.PollDue(now_ms).has_value()) {
    ArmTimer();
    return;
  }
  if (ComputeEnabledScopesCsv(eff).empty()) return;
  StartOperation("sync", false, std::string(), RpcCallback());
}

void ZanSyncCoordinator::StartOperation(std::string subcommand,
                                        bool confirm,
                                        std::string expected_email,
                                        RpcCallback callback) {
  if (HaltIfProfileDeleted()) {
    if (callback) {
      std::move(callback).Run(
          false, base::Value(permanently_deleted_ ? "profile_deleted"
                                                  : "sync_unavailable"));
    }
    return;
  }
  const LoginSessionOpKind op_kind = OpKindForSubcommand(subcommand);
  if (op_kind == LoginSessionOpKind::kSync && !login_session_.can_export()) {
    if (callback) std::move(callback).Run(false, base::Value("sync_not_ready"));
    return;
  }
  auto started_op = login_session_.StartOp(op_kind);
  if (!started_op) {
    if (callback) std::move(callback).Run(false, base::Value("sync_busy"));
    return;
  }
  const LoginSessionOperation op = *started_op;
  uint64_t sync_epoch = 0;
  if (op_kind == LoginSessionOpKind::kSync) {
    sync_epoch = scheduler_.OnSyncStarted();
    if (sync_epoch == 0) {
      login_session_.FinishOp(op);
      if (callback) {
        std::move(callback).Run(false, base::Value("sync_not_ready"));
      }
      return;
    }
  }
  active_op_cancel_ = std::make_shared<std::atomic<bool>>(false);
  active_op_export_sync_rev_.reset();
  in_flight_history_seq_ = 0;
  const SyncPrefs eff = EffectivePrefs();
  in_flight_requested_scopes_ = SyncScopeMaskFromPrefs(eff);
  in_flight_history_gen_ = history_adapter_gen_;
  in_flight_bookmarks_gen_ = bookmarks_adapter_gen_;
  in_flight_extensions_gen_ = extensions_adapter_gen_;
  active_op_scopes_csv_ = ComputeEnabledScopesCsv(eff);
  active_op_cb_ = std::move(callback);
  InvalidateLocalReads();
  timer_.Stop();
  NotifyChanged();

  if (op_kind == LoginSessionOpKind::kSync &&
      (eff.tabs || eff.spaces || eff.history || eff.bookmarks ||
       eff.extensions)) {
    // Capture `dirty_seq_` BEFORE seeding history, collecting tabs, or reading
    // `ZanSharedStore` so any edit during async read/export marks outbox stale.
    const uint64_t snap_seq = dirty_seq_;
    if (eff.history && history_adapter_ && history_adapter_->IsActive()) {
      awaiting_history_seed_op_ = op;
      awaiting_history_seed_sync_epoch_ = sync_epoch;
      awaiting_history_seed_snap_seq_ = snap_seq;
      history_adapter_->SeedRecentHistoryIfNeeded(base::BindOnce(
          &ZanSyncCoordinator::OnHistorySeedReady, weak_factory_.GetWeakPtr(),
          op, sync_epoch, snap_seq));
      return;
    }
    ContinueBuildOutbox(op, sync_epoch, snap_seq);
    return;
  }

  LaunchOperationTask(op, sync_epoch, std::move(subcommand), confirm,
                      std::move(expected_email), std::string(), 0);
}

void ZanSyncCoordinator::OnHistorySeedReady(LoginSessionOperation op,
                                            uint64_t sync_epoch,
                                            uint64_t snap_seq) {
  awaiting_history_seed_op_.reset();
  if (!CheckInFlightSyncOp(op, sync_epoch)) return;
  ContinueBuildOutbox(std::move(op), sync_epoch, snap_seq);
}

void ZanSyncCoordinator::ContinueBuildOutbox(LoginSessionOperation op,
                                             uint64_t sync_epoch,
                                             uint64_t snap_seq) {
  const SyncPrefs eff = EffectivePrefs();
  if (op.normalized_email.empty() || !login_session_.can_export()) {
    FailSyncOperation(op, sync_epoch, "Sync account is not verified yet.",
                      "sync_account_unverified");
    return;
  }
  std::vector<SyncOpenTabInput> open_tabs =
      eff.tabs ? CollectOpenTabsForProfile(profile_)
               : std::vector<SyncOpenTabInput>{};
  if (eff.spaces) {
    auto* store = ZanSharedStore::GetInstance();
    if (!store || !ZanSharedStore::IsSafeProfileId(profile_id_)) {
      FailSyncOperation(op, sync_epoch, "Couldn't read local sync data.",
                        "sync_store_unavailable");
      return;
    }
    store->ReadState(
        profile_id_,
        base::BindOnce(&ZanSyncCoordinator::OnOutboxStoreRead,
                       weak_factory_.GetWeakPtr(), std::move(op), sync_epoch,
                       snap_seq, std::move(open_tabs)));
    return;
  }
  BuildAndLaunchOutbox(std::move(op), sync_epoch, snap_seq,
                       std::move(open_tabs), nullptr);
}

void ZanSyncCoordinator::BuildAndLaunchOutbox(
    LoginSessionOperation op,
    uint64_t sync_epoch,
    uint64_t snap_seq,
    std::vector<SyncOpenTabInput> open_tabs,
    const base::DictValue* store_state) {
  const int64_t now_ms = NowEpochMs();
  const SyncPrefs eff = EffectivePrefs();
  SyncStoreSnapshotInput input;
  input.profile_id = profile_id_;
  input.account_email = op.normalized_email;
  input.device_id = status_.device_id;
  input.app_version = std::string(version_info::GetVersionNumber());
  input.now_ms = now_ms;
  input.prefs = eff;
  input.open_tabs = std::move(open_tabs);
  if (store_state) {
    if (const base::DictValue* global = store_state->FindDict("global")) {
      if (const base::ListValue* v = global->FindList("spaces")) input.spaces = v->Clone();
      if (const base::DictValue* v = global->FindDict("syncTombstones")) input.global_tombstones = v->Clone();
    }
    if (const base::DictValue* own = store_state->FindDict("profile")) {
      if (const base::ListValue* v = own->FindList("favorites")) input.favorites = v->Clone();
      if (const base::ListValue* v = own->FindList("folders")) input.folders = v->Clone();
      if (const base::ListValue* v = own->FindList("pinnedTabs")) input.pinned_tabs = v->Clone();
      if (const base::ListValue* v = own->FindList("archivedTabs")) input.archived_tabs = v->Clone();
      if (const base::ListValue* v = own->FindList("boosts")) input.boosts = v->Clone();
      if (const base::DictValue* v = own->FindDict("syncTombstones")) input.profile_tombstones = v->Clone();
    }
  }
  PopulateAdapterOutboxInputs(eff, now_ms, input);
  if (IsMultiProfileSyncEnabled()) {
    auto* ic = ZanSyncInstallController::GetInstance();
    const ProfileBucketBinding* binding =
        FindProfileBucketBinding(ic->config(), profile_id_);
    if (binding && !binding->bucket_id.empty() &&
        !ic->ShouldBlockUpload(profile_id_, status_.account_email)) {
      std::string display_name;
      std::optional<int64_t> display_order;
      ResolveHostProfileDisplayMeta(profile_id_, &display_name, &display_order);
      input.local_profile_meta = BuildLocalProfileMetaHint(
          binding->bucket_id, display_name, display_order);
    }
  }
  std::string outbox = BuildSyncOutboxJson(input);
  if (outbox.empty()) {
    FailSyncOperation(op, sync_epoch, "Couldn't prepare local sync data.",
                      "sync_outbox_serialize_failed");
    return;
  }
  LaunchOperationTask(std::move(op), sync_epoch, "sync", false, std::string(),
                      std::move(outbox), snap_seq);
}

void ZanSyncCoordinator::OnOutboxStoreRead(
    LoginSessionOperation op,
    uint64_t sync_epoch,
    uint64_t snap_seq,
    std::vector<SyncOpenTabInput> open_tabs,
    base::DictValue state) {
  if (!CheckInFlightSyncOp(op, sync_epoch)) return;
  const std::string* raw_gs = state.FindString("globalStatus");
  const std::string* raw_ps = state.FindString("profileStatus");
  const bool g_ok = raw_gs && (*raw_gs == "ok" || *raw_gs == "not_found");
  const bool p_ok = raw_ps && (*raw_ps == "ok" || *raw_ps == "not_found");
  if (!g_ok || !p_ok) {
    FailSyncOperation(op, sync_epoch, "Couldn't read local sync data.",
                      "sync_store_read_failed");
    return;
  }
  if (const std::optional<double> rev = state.FindDouble("syncRev");
      rev && std::isfinite(*rev) && *rev >= 0.0) {
    active_op_export_sync_rev_ = static_cast<uint64_t>(*rev);
  }
  BuildAndLaunchOutbox(std::move(op), sync_epoch, snap_seq,
                       std::move(open_tabs), &state);
}

void ZanSyncCoordinator::PopulateAdapterOutboxInputs(
    const SyncPrefs& eff, int64_t now_ms, SyncStoreSnapshotInput& input) {
  in_flight_history_seq_ = 0;
  bool deferred_bm = false, deferred_ext = false;
  if (eff.history && history_adapter_ && history_adapter_->IsActive() &&
      !history_adapter_->HasStateLoadError()) {
    HistoryExportSnapshot snap = history_adapter_->BuildExportSnapshot(now_ms);
    in_flight_history_seq_ = snap.seq;
    if (snap.seq > 0) {
      if (!snap.history_visits.empty()) input.history_visits = std::move(snap.history_visits);
      if (!snap.history_deletes.empty()) input.history_deletes = std::move(snap.history_deletes);
    }
  }
  if (eff.bookmarks && bookmarks_adapter_ && bookmarks_adapter_->IsActive()) {
    if (auto doc = bookmarks_adapter_->ExportBookmarksDoc(now_ms)) input.bookmarks = std::move(*doc);
    else if (!bookmarks_adapter_->HasStateLoadError()) deferred_bm = true;
  }
  if (eff.extensions && extensions_adapter_ && extensions_adapter_->IsActive()) {
    if (auto doc = extensions_adapter_->ExportExtensionsDoc(now_ms)) input.extensions = std::move(*doc);
    else if (!extensions_adapter_->HasStateLoadError()) deferred_ext = true;
  }
  if (deferred_bm || deferred_ext) {
    deferred_bookmarks_export_ = deferred_bm;
    deferred_extensions_export_ = deferred_ext;
  } else {
    ResetAdapterWarmupState();
  }
}

void ZanSyncCoordinator::OpenOAuthUrlInProfile(
    uint64_t op_gen,
    std::string auth_url,
    std::shared_ptr<std::atomic<int>> open_state) {
  auto reject = [&]() {
    if (open_state) {
      open_state->store(kAuthUrlOpenRejected, std::memory_order_release);
    }
  };
  if (shutting_down_ || permanently_deleted_ ||
      !login_session_.is_login_cancellable() ||
      op_gen != login_session_.generation || !profile_ ||
      profile_->ShutdownStarted() || IsPermanentlyDeleted() ||
      (active_op_cancel_ &&
       active_op_cancel_->load(std::memory_order_acquire))) {
    reject();
    return;
  }
  const GURL url(auth_url);
  if (!url.is_valid()) {
    reject();
    return;
  }
  Profile* original = profile_->GetOriginalProfile();
  if (!original || original->ShutdownStarted()) {
    reject();
    return;
  }
  BrowserWindowInterface* target = nullptr;
  if (auto* collection = GlobalBrowserCollection::GetInstance()) {
    collection->ForEach(
        [&](BrowserWindowInterface* window) {
          if (!window || window->IsDeleteScheduled() ||
              window->GetType() != BrowserWindowInterface::TYPE_NORMAL ||
              window->GetProfile() != original) {
            return true;
          }
          target = window;
          return false;
        },
        BrowserCollection::Order::kActivation);
  }
  if (!target) {
    reject();
    return;
  }
  NavigateParams nav_params(target, url, ui::PAGE_TRANSITION_LINK);
  nav_params.disposition = WindowOpenDisposition::kNewForegroundTab;
  nav_params.window_action = NavigateParams::WindowAction::kShowWindow;
  ::Navigate(&nav_params);
  const bool opened = nav_params.navigated_or_inserted_contents != nullptr;
  if (open_state) {
    open_state->store(opened ? kAuthUrlOpenSucceeded : kAuthUrlOpenRejected,
                      std::memory_order_release);
  }
}

void ZanSyncCoordinator::LaunchOperationTask(LoginSessionOperation op,
                                             uint64_t sync_epoch,
                                             std::string subcommand,
                                             bool confirm,
                                             std::string expected_email,
                                             std::string outbox_json,
                                             uint64_t built_dirty_seq) {
  const base::FilePath user_data_dir = GetZanUserDataDir();
  SyncInstallArgs install_args;
  if (IsMultiProfileSyncEnabled()) {
    auto* install_ctrl = ZanSyncInstallController::GetInstance();
    pre_op_install_auth_gen_ = install_ctrl->effective_auth_generation();
    install_ctrl->EnsureInitialized(user_data_dir, profile_id_);
    const InstallDecision decision = install_ctrl->ResolveInstallArgsForCommand(
        user_data_dir, subcommand, profile_id_, status_.account_email,
        &install_args);
    if (subcommand == "login" && install_ctrl->config().account_email.empty() &&
        !install_ctrl->config().last_synced_email.empty()) {
      install_args.login_hint = install_ctrl->config().last_synced_email;
    }
    if (subcommand == "sync" &&
        (decision.kind != InstallDecisionKind::kAccept ||
         !decision.allow_upload || install_args.install_dir.empty() ||
         install_args.bucket_id.empty())) {
      if (IsTransientInstallDeferral(decision)) {
        ++consecutive_install_deferrals_;
        const TransientInstallDeferralAction action =
            DecideTransientInstallDeferralAction(
                consecutive_install_deferrals_,
                install_ctrl->has_pending_writes(),
                install_ctrl->needs_helper_verification(),
                install_ctrl->scan_state());
        if (action == TransientInstallDeferralAction::kFallbackBackoff) {
          install_defer_retry_pending_ = false;
          (void)scheduler_.OnSyncFailure(sync_epoch, NowEpochMs(),
                                         /*auth_expired=*/false,
                                         /*offline=*/false);
        } else {
          (void)scheduler_.CancelInFlightSync(sync_epoch);
          if (action == TransientInstallDeferralAction::kRetryImmediately) {
            install_defer_retry_pending_ = false;
            scheduler_.ScheduleImmediateRetry(
                NowEpochMs(), kInstallDeferralImmediateRetryDelayMs);
          } else {
            install_defer_retry_pending_ = true;
          }
        }
      } else {
        ResetInstallDeferralState();
        RefreshInstallPaused(/*force_pause=*/true);
        (void)scheduler_.CancelInFlightSync(sync_epoch);
        timer_.Stop();
      }
      FinishOperation(op, false, base::Value(decision.reason));
      return;
    }
  }
  ResetInstallDeferralState();
  const SyncPrefs eff = EffectivePrefs();
  const std::string scopes_csv = ComputeEnabledScopesCsv(eff);
  const bool enabled = (subcommand == "login") ? true : eff.enabled;
  auto cancel = active_op_cancel_;
  OAuthLaunchCallback on_auth_url;
  if (subcommand == "login") {
    scoped_refptr<base::SequencedTaskRunner> ui_runner =
        base::SequencedTaskRunner::GetCurrentDefault();
    base::WeakPtr<ZanSyncCoordinator> weak_self = weak_factory_.GetWeakPtr();
    on_auth_url = base::BindOnce(
        [](scoped_refptr<base::SequencedTaskRunner> runner,
           base::WeakPtr<ZanSyncCoordinator> self, uint64_t gen,
           std::string url, std::shared_ptr<std::atomic<int>> open_st) {
          base::ScopedClosureRunner reject_on_drop(base::BindOnce(
              [](std::shared_ptr<std::atomic<int>> st) {
                int expected = kAuthUrlOpenPending;
                if (st) {
                  st->compare_exchange_strong(expected, kAuthUrlOpenRejected,
                                              std::memory_order_acq_rel);
                }
              },
              open_st));
          runner->PostTask(
              FROM_HERE,
              base::BindOnce(
                  [](base::WeakPtr<ZanSyncCoordinator> coord, uint64_t g,
                     std::string u, std::shared_ptr<std::atomic<int>> st,
                     base::ScopedClosureRunner /*guard*/) {
                    if (!coord) return;
                    coord->OpenOAuthUrlInProfile(g, std::move(u),
                                                 std::move(st));
                  },
                  self, gen, std::move(url), std::move(open_st),
                  std::move(reject_on_drop)));
        },
        std::move(ui_runner), std::move(weak_self), op.generation);
  }
  // Use `SKIP_ON_SHUTDOWN` for `login` so normal browser shutdown waits for
  // the 50ms cancel poll slice to terminate `zan-sync` and release its lock.
  const base::TaskShutdownBehavior shutdown_behavior =
      (subcommand == "login")
          ? base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN
          : base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN;
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE,
      {base::MayBlock(), base::WithBaseSyncPrimitives(),
       base::TaskPriority::USER_VISIBLE, shutdown_behavior},
      base::BindOnce(
          [](std::string sub, base::FilePath udd, base::FilePath ed,
             std::string pid, std::string scopes, bool conf, bool en,
             bool allow_avatar, bool import_spaces, std::string exp_email,
             std::string outbox, uint64_t snap_seq,
             std::shared_ptr<std::atomic<bool>> cancel_flag,
             OAuthLaunchCallback auth_cb,
             SyncInstallArgs inst_args) {
            SyncRunResult res;
            if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) {
              res.cancelled = true;
              return res;
            }
            const bool can_read_avatar =
                allow_avatar && sub != "logout" && sub != "delete-remote";
            std::string loopback_err;
            if (!ValidateLoopbackSyncOverrideForCurrentProcess(
                    udd, nullptr, &loopback_err)) {
              res.status = ReadSyncStatusBlocking(udd, ed, pid, en,
                                                  can_read_avatar);
              res.status.state = "error";
              res.status.message = loopback_err;
              res.status.last_error_offline = false;
              return res;
            }
            if (sub == "sync" && !outbox.empty()) {
              if (!WriteSyncOutboxBlocking(udd, pid, outbox)) {
                res.status = ReadSyncStatusBlocking(udd, ed, pid, en,
                                                    can_read_avatar);
                res.status.state = "error";
                res.status.message = "Unable to prepare sync data.";
                res.status.last_error_offline = false;
                return res;
              }
              res.outbox_written = true;
              res.built_dirty_seq = snap_seq;
            }
            if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) {
              res.cancelled = true;
              return res;
            }
            SyncStagedSwitchArgs staged_args;
            if (sub == "login" && !inst_args.install_dir.empty()) {
              staged_args.stage_switch = true;
            }
            res.status = RunSyncCommandBlocking(
                sub, udd, ed, pid, scopes, conf, base::TimeDelta(), en,
                exp_email, cancel_flag, std::move(auth_cb), can_read_avatar,
                inst_args, {}, staged_args);
            if (sub == "delete-remote") {
              res.delete_remote_marker_probe = ProbeSyncFileBlocking(
                  SyncProfileDirFile(udd, pid, kSyncDirCleanupPendingFile));
            }
            if (cancel_flag && cancel_flag->load(std::memory_order_acquire)) {
              res.cancelled = true;
              return res;
            }
            if (sub == "sync" && res.status.state == "synced") {
              res.inbox_data = ReadSyncInboxStrictBlocking(udd, pid);
              if (res.inbox_data.ok) {
                res.status.synced_scopes =
                    SyncedScopesFromMask(res.inbox_data.synced_scopes);
                res.inbox.other_devices = res.inbox_data.other_devices;
                if (import_spaces && res.inbox_data.synced_scopes.spaces) {
                  std::optional<base::DictValue> prepared =
                      PrepareSyncInboxSpacesPatch(res.inbox_data.spaces);
                  if (!prepared) res.inbox_spaces_error = true;
                  else res.inbox_spaces_patch = std::move(*prepared);
                }
              }
            } else if (sub != "logout" && sub != "delete-remote") {
              res.inbox = ReadSyncInboxBlocking(udd, pid);
            }
            return res;
          },
          subcommand, user_data_dir, GetZanExecutableDir(), profile_id_,
          scopes_csv, confirm, enabled, IsFeatureActive(),
          subcommand == "sync" && eff.spaces,
          std::move(expected_email), std::move(outbox_json), built_dirty_seq,
          std::move(cancel), std::move(on_auth_url), std::move(install_args)),
      base::BindOnce(&ZanSyncCoordinator::OnOperationFinished,
                     weak_factory_.GetWeakPtr(), std::move(op), sync_epoch,
                     subcommand));
}

void ZanSyncCoordinator::FinishOperation(const LoginSessionOperation& op,
                                         bool ok,
                                         std::optional<base::Value> payload) {
  if (!login_session_.FinishOp(op)) return;
  InvalidateLocalReads();
  active_op_cancel_.reset();
  active_op_export_sync_rev_.reset();
  in_flight_history_seq_ = 0;
  awaiting_history_seed_op_.reset();
  active_op_scopes_csv_.clear();
  in_flight_login_email_.clear();
  RpcCallback cb = std::move(active_op_cb_);
  if (!shutting_down_) {
    if (IsFeatureActive() && !local_state_loaded_) RefreshLocalStateAsync();
    if (deferred_bookmarks_export_ || deferred_extensions_export_) {
      ScheduleAdapterWarmupCheck();
    }
    ArmTimer();
    NotifyChanged();
  }
  if (cb) {
    base::Value result =
        payload.has_value() ? std::move(*payload) : base::Value(StatusToDict());
    std::move(cb).Run(ok, result);
  }
}

void ZanSyncCoordinator::CompleteSignOutAndPersist(
    LoginSessionOperation op,
    SyncStatusInfo status,
    SyncCleanupLevel cleanup_level,
    bool helper_err) {
  runtime_enabled_halted_ = true;
  SignOutSession();
  status_ = std::move(status);
  status_.enabled = false;
  status_.consecutive_failures = 0;
  NotifyChanged();
  const uint64_t sign_out_gen = login_session_.generation;
  if (cleanup_level == SyncCleanupLevel::kNone) {
    FinishSignOutCleanupAndPersist(std::move(op), sign_out_gen, helper_err,
                                   /*cleanup_ok=*/true);
    return;
  }
  if (!profile_ || profile_->GetPath().empty()) {
    FinishSignOutCleanupAndPersist(std::move(op), sign_out_gen, helper_err,
                                   /*cleanup_ok=*/false);
    return;
  }
  EnsureAdapterIoRunner()->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(&StageCleanupOnIo, profile_->GetPath(),
                     SyncProfileDirFile(GetZanUserDataDir(), profile_id_,
                                        kSyncDirCleanupPendingFile),
                     cleanup_level),
      base::BindOnce(&ZanSyncCoordinator::OnSignOutCleanupPrepared,
                     weak_factory_.GetWeakPtr(), std::move(op), sign_out_gen,
                     helper_err));
}

void ZanSyncCoordinator::OnSignOutCleanupPrepared(LoginSessionOperation op,
                                                  uint64_t sign_out_gen,
                                                  bool helper_err,
                                                  bool prep_ok) {
  if (shutting_down_ || IsPermanentlyDeleted() ||
      !login_session_.MatchesOp(op)) {
    return;
  }
  if (!prep_ok || sign_out_gen != login_session_.generation) {
    FinishSignOutCleanupAndPersist(std::move(op), sign_out_gen, helper_err,
                                   /*cleanup_ok=*/false);
    return;
  }
  auto* store = ZanSharedStore::GetInstance();
  if (!store || !ZanSharedStore::IsSafeProfileId(profile_id_)) {
    FinishSignOutCleanupAndPersist(std::move(op), sign_out_gen, helper_err,
                                   /*cleanup_ok=*/false);
    return;
  }
  store->ClearSyncTombstones(
      profile_id_, kSyncStoreOriginId,
      base::BindOnce(&ZanSyncCoordinator::OnSignOutTombstonesCleared,
                     weak_factory_.GetWeakPtr(), std::move(op), sign_out_gen,
                     helper_err));
}

void ZanSyncCoordinator::OnSignOutTombstonesCleared(
    LoginSessionOperation op,
    uint64_t sign_out_gen,
    bool helper_err,
    bool ok,
    uint64_t /*version*/,
    std::string error,
    base::DictValue /*applied_patch*/) {
  if (error == "profile_deleted") {
    HaltForProfileDeletion();
    FinishOperation(op, false, base::Value("profile_deleted"));
    return;
  }
  if (shutting_down_ || IsPermanentlyDeleted() ||
      !login_session_.MatchesOp(op)) {
    return;
  }
  if (!ok || sign_out_gen != login_session_.generation || !profile_ ||
      profile_->GetPath().empty()) {
    FinishSignOutCleanupAndPersist(std::move(op), sign_out_gen, helper_err,
                                   /*cleanup_ok=*/false);
    return;
  }
  EnsureAdapterIoRunner()->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(&DeleteCleanupPendingMarkersBlocking, profile_->GetPath(),
                     SyncProfileDirFile(GetZanUserDataDir(), profile_id_,
                                        kSyncDirCleanupPendingFile)),
      base::BindOnce(&ZanSyncCoordinator::FinishSignOutCleanupAndPersist,
                     weak_factory_.GetWeakPtr(), std::move(op), sign_out_gen,
                     helper_err));
}

void ZanSyncCoordinator::FinishSignOutCleanupAndPersist(
    LoginSessionOperation op,
    uint64_t sign_out_gen,
    bool helper_err,
    bool cleanup_ok) {
  if (shutting_down_ || IsPermanentlyDeleted() ||
      !login_session_.MatchesOp(op)) {
    return;
  }
  if (!cleanup_ok) login_session_.MarkCleanupFailed(sign_out_gen);
  auto done_cb = base::BindOnce(
      [](base::WeakPtr<ZanSyncCoordinator> c, LoginSessionOperation op,
         bool helper_err, bool del_ok, bool pref_ok, std::string pref_err) {
        if (!c || c->shutting_down_) return;
        if (!pref_ok) {
          c->FinishOperation(
              op, false,
              base::Value(pref_err.empty() ? "sync_persist_failed" : pref_err));
        } else {
          if (IsMultiProfileSyncEnabled()) c->runtime_enabled_halted_ = false;
          if (!del_ok) {
            c->FinishOperation(op, false,
                               base::Value("sync_adapter_cleanup_failed"));
          } else if (helper_err) {
            c->FinishOperation(op, false,
                               base::Value("delete_remote_helper_error"));
          } else {
            c->FinishOperation(op, true);
          }
        }
      },
      weak_factory_.GetWeakPtr(), std::move(op), helper_err, cleanup_ok);
  if (IsMultiProfileSyncEnabled()) {
    ZanSyncInstallController::GetInstance()->SignOutBrowserWide(
        std::move(done_cb), pre_op_install_auth_gen_ + 1);
    return;
  }
  EnqueuePrefWrite(
      base::BindOnce([](SyncPrefs& c) { c.enabled = false; }),
      std::move(done_cb));
}

void ZanSyncCoordinator::OnOperationFinished(LoginSessionOperation op,
                                             uint64_t sync_epoch,
                                             std::string subcommand,
                                             SyncRunResult result) {
  if (HaltIfProfileDeleted()) {
    FinishOperation(op, false, base::Value(permanently_deleted_ ? "profile_deleted" : "sync_unavailable"));
    return;
  }
  if (!login_session_.MatchesOp(op)) return;
  if (IsMultiProfileSyncEnabled()) {
    ZanSyncInstallController::GetInstance()->RefreshHelperSnapshotAsync(
        GetZanUserDataDir(), /*force_rerun=*/true);
  }
  if (result.cancelled) {
    if (subcommand == "sync" && op.generation == login_session_.generation &&
        IsFeatureActive()) {
      (void)scheduler_.CancelInFlightSync(sync_epoch);
    }
    FinishOperation(op, false, base::Value("sync_cancelled"));
    return;
  }
  const int64_t now_ms = NowEpochMs();

  if (subcommand == "logout" || subcommand == "delete-remote") {
    if (subcommand == "delete-remote") {
      const DeleteRemoteOutcome outcome = ResolveDeleteRemoteOutcome(
          result.delete_remote_marker_probe, result.status.state);
      if (outcome == DeleteRemoteOutcome::kCommittedFullWipe ||
          outcome == DeleteRemoteOutcome::kSignedOutTombstonesOnly) {
        const bool helper_err = result.status.state != "signed_out";
        const SyncCleanupLevel level =
            outcome == DeleteRemoteOutcome::kCommittedFullWipe
                ? SyncCleanupLevel::kFullWipe
                : SyncCleanupLevel::kTombstonesOnly;
        CompleteSignOutAndPersist(std::move(op), std::move(result.status),
                                  level, helper_err);
        return;
      }
      if (outcome == DeleteRemoteOutcome::kProbeErrorFailClosed) {
        login_session_.MarkCleanupFailed(login_session_.generation);
        ResetScopeAdapters();
        other_devices_.clear();
        timer_.Stop();
        status_ = std::move(result.status);
        NormalizeSettledStatus(status_, EffectivePrefs().enabled);
        status_.enabled = EffectivePrefs().enabled;
        status_.consecutive_failures =
            offline_ ? 0 : scheduler_.consecutive_failures();
        FinishOperation(op, false, base::Value("sync_adapter_cleanup_failed"));
        return;
      }
    } else if (result.status.state == "signed_out") {
      CompleteSignOutAndPersist(std::move(op), std::move(result.status),
                                SyncCleanupLevel::kTombstonesOnly,
                                /*helper_err=*/false);
      return;
    }
    if (op.generation != login_session_.generation) {
      FinishOperation(op, false, base::Value("sync_session_changed"));
      return;
    }
    if (result.status.state == "paused_reauth") {
      scheduler_.OnAuthExpired();
    }
    status_ = std::move(result.status);
    NormalizeSettledStatus(status_, EffectivePrefs().enabled);
    status_.enabled = EffectivePrefs().enabled;
    status_.consecutive_failures =
        offline_ ? 0 : scheduler_.consecutive_failures();
    FinishOperation(op, true);
    return;
  }

  // `login` / `sync`: reject cross-session or post-disable late completions.
  if (op.generation != login_session_.generation || !IsFeatureActive()) {
    FinishOperation(op, false,
                    base::Value(IsFeatureActive() ? "sync_session_changed"
                                                  : "sync_feature_disabled"));
    return;
  }
  if (result.outbox_written) outbox_built_dirty_seq_ = result.built_dirty_seq;

  local_state_loaded_ = true;
  bool sync_account_switched = false;
  if (subcommand == "login") {
    if (!result.status.staged_switch_error.empty()) {
      FinishOperation(op, false, base::Value(result.status.staged_switch_error));
      return;
    }
    if (result.status.staged_switch_active) {
      if (IsMultiProfileSyncEnabled()) {
        ZanSyncInstallController::GetInstance()->OnStagedAccountSwitchDetected(
            GetZanUserDataDir(), result.status.staged_from_email,
            result.status.staged_to_email,
            result.status.staged_expected_generation);
      }
      FinishOperation(op, true);
      return;
    }
    if (result.status.state != "signed_out" && result.status.state != "error" &&
        result.status.state != "paused_reauth") {
      // Login succeeded and entered the pref-commit phase: transition to
      // `kLoginCommitting` before enqueueing `enabled=true` so a concurrent
      // `CancelSignIn` cannot bump generation while persistence is queued.
      auto committing = login_session_.CommitLogin(op);
      if (!committing) {
        FinishOperation(op, false, base::Value("sync_session_changed"));
        return;
      }
      active_op_cancel_.reset();
      const std::string login_email =
          ValidateExpectedSyncEmail(result.status.account_email);
      in_flight_login_email_ = login_email;
      auto login_commit_cb = base::BindOnce(
          [](base::WeakPtr<ZanSyncCoordinator> self,
             LoginSessionOperation commit_op, SyncRunResult res, bool ok,
             std::string err) {
            if (!self || self->shutting_down_ ||
                !self->login_session_.MatchesOp(commit_op)) {
              return;
            }
            if (commit_op.generation != self->login_session_.generation ||
                !self->IsFeatureActive()) {
              self->FinishOperation(
                  commit_op, false,
                  base::Value(self->IsFeatureActive()
                                  ? "sync_session_changed"
                                  : "sync_feature_disabled"));
              return;
            }
            if (!ok) {
              self->runtime_enabled_halted_ = true;
              self->FinishOperation(
                  commit_op, false,
                  base::Value(err.empty() ? "sync_persist_failed" : err));
              return;
            }
            self->runtime_enabled_halted_ = false;
            self->status_ = std::move(res.status);
            NormalizeSettledStatus(self->status_, true);
            self->status_.enabled = true;
            self->status_.consecutive_failures = 0;
            self->RefreshInstallPaused();
            const uint64_t next_gen = self->login_session_.generation + 1;
            self->BeginOwnerVerification(
                self->status_.account_email,
                std::move(res.inbox.other_devices),
                base::BindOnce(
                    [](base::WeakPtr<ZanSyncCoordinator> coord,
                       LoginSessionOperation op, uint64_t verify_gen) {
                      if (!coord || coord->shutting_down_) return;
                      if (verify_gen != coord->login_session_.generation ||
                          !coord->IsFeatureActive()) {
                        coord->FinishOperation(
                            op, false,
                            base::Value(coord->IsFeatureActive()
                                            ? "sync_session_changed"
                                            : "sync_feature_disabled"));
                        return;
                      }
                      coord->FinishOperation(op, true);
                    },
                    self, commit_op, next_gen));
          },
          weak_factory_.GetWeakPtr(), *committing, std::move(result));
      if (IsMultiProfileSyncEnabled()) {
        auto* install_ctrl = ZanSyncInstallController::GetInstance();
        install_ctrl->SetSyncEnabled(
            true, pre_op_install_auth_gen_,
            std::move(login_commit_cb), login_email);
        return;
      }
      EnqueuePrefWrite(
          base::BindOnce([](SyncPrefs& c) {
            c.enabled = true;
            if (ComputeEnabledScopesCsv(c).empty()) {
              c.tabs = true;
              c.history = true;
              c.spaces = true;
              c.bookmarks = true;
            }
          }),
          std::move(login_commit_cb), committing->generation);
      return;
    } else {
      result.status =
          ResolvePostLoginFailureStatus(status_, std::move(result.status));
      const std::string res_email =
          NormalizeSyncAccountEmail(result.status.account_email);
      if (res_email != login_session_.account_email &&
          (!res_email.empty() || !login_session_.account_email.empty())) {
        SignOutSession();
        local_state_loaded_ = false;
      }
    }
  } else if (subcommand == "sync") {
    if (result.status.state == "synced") {
      if (!login_session_.MatchesOpForPostSync(op,
                                               result.status.account_email)) {
        in_flight_history_seq_ = 0;
        (void)scheduler_.CancelInFlightSync(sync_epoch);
        status_ = std::move(result.status);
        status_.state = "idle";
        status_.last_sync_ms = 0;
        status_.synced_scopes.clear();
        status_.message = "Sync account changed — refreshing.";
        NormalizeSettledStatus(status_, EffectivePrefs().enabled);
        status_.enabled = EffectivePrefs().enabled;
        status_.consecutive_failures = 0;
        if (!status_.account_email.empty()) {
          BeginOwnerVerification(status_.account_email);
        } else {
          SignOutSession();
        }
        FinishOperation(op, false, base::Value("sync_account_changed"));
        return;
      }
      if (result.inbox_spaces_error || !result.inbox_data.ok) {
        FailSyncOperation(
            op, sync_epoch,
            "Sync data could not be applied — will try again later.",
            "sync_inbox_invalid", std::move(result.status));
        return;
      }
      if (IsMultiProfileSyncEnabled()) {
        auto* ic = ZanSyncInstallController::GetInstance();
        if (result.inbox_data.has_profile_index)
          ic->ObserveInboxProfileIndex(GetZanUserDataDir(), result.inbox_data.profile_index, pre_op_install_auth_gen_, result.status.account_email);
        if (!ic->CanApplySyncInboxResult(profile_id_, pre_op_install_auth_gen_, result.inbox_data.has_profile_index ? &result.inbox_data.profile_index : nullptr)) {
          (void)scheduler_.CancelInFlightSync(sync_epoch);
          RefreshInstallPaused();
          FinishOperation(op, false, base::Value("sync_install_blocked"));
          return;
        }
      }
      if (result.inbox_spaces_patch.has_value()) {
        auto* store = ZanSharedStore::GetInstance();
        if (!store) {
          FailSyncOperation(op, sync_epoch,
                            "Sync data could not be saved locally.",
                            "sync_store_unavailable", std::move(result.status));
          return;
        }
        base::DictValue patch = std::move(*result.inbox_spaces_patch);
        result.inbox_spaces_patch.reset();
        std::map<std::string, int64_t> owned_space_min_ts;
        if (IsMultiProfileSyncEnabled()) {
          auto* ic = ZanSyncInstallController::GetInstance();
          const InboxProfileIndexDoc* idx = result.inbox_data.has_profile_index ? &result.inbox_data.profile_index : nullptr;
          owned_space_min_ts = ic->CollectAuthoritativelyOwnedSpaces(profile_id_, idx);
          auto filter_list = [&](const char* key, bool is_spaces) {
            base::ListValue* list = patch.FindList(key);
            if (!list) return;
            list->EraseIf([&](const base::Value& item) {
              const base::DictValue* d = item.GetIfDict();
              if (!d) return false;
              const auto del_ms = d->FindDouble("deleted_at_ms");
              const bool is_tombstone = del_ms && *del_ms > 0.0;
              const std::string* sid = is_spaces ? d->FindString("id")
                                                 : (d->FindString("spaceId") ? d->FindString("spaceId") : d->FindString("space_id"));
              return sid && ic->ShouldFilterRemoteSpacePatchEntry(profile_id_, *sid, is_tombstone, idx);
            });
          };
          filter_list("spaces", /*is_spaces=*/true);
          filter_list("favorites", /*is_spaces=*/false);
          filter_list("folders", /*is_spaces=*/false);
          filter_list("pinnedTabs", /*is_spaces=*/false);
          filter_list("archivedTabs", /*is_spaces=*/false);
        }
        store->MergeSyncedSpaces(
            profile_id_, std::move(patch), kSyncStoreOriginId,
            active_op_cancel_, active_op_export_sync_rev_,
            base::BindOnce(&ZanSyncCoordinator::OnInboxMerged,
                           weak_factory_.GetWeakPtr(), std::move(op),
                           sync_epoch, std::move(result)),
            std::move(owned_space_min_ts));
        return;
      }
      (void)scheduler_.OnSyncSuccess(sync_epoch, now_ms);
      other_devices_ = std::move(result.inbox.other_devices);
      ApplyPostSyncSuccess(op, now_ms, result);
    } else if (result.status.state == "paused_reauth") {
      (void)scheduler_.OnSyncFailure(sync_epoch, now_ms, /*auth_expired=*/true,
                                     /*offline=*/false);
    } else if (result.status.state == "signed_out") {
      CompleteSignOutAndPersist(std::move(op), std::move(result.status),
                                SyncCleanupLevel::kTombstonesOnly,
                                /*helper_err=*/false);
      return;
    } else {
      const bool req_offline =
          (result.status.state == "error") && result.status.last_error_offline;
      (void)scheduler_.OnSyncFailure(sync_epoch, now_ms, /*auth_expired=*/false,
                                     /*offline=*/req_offline);
    }
    sync_account_switched =
        !result.status.account_email.empty() &&
        !ShouldApplyPostSyncForAccount(op.normalized_email,
                                       result.status.account_email);
  }

  status_ = std::move(result.status);
  NormalizeSettledStatus(status_, EffectivePrefs().enabled);
  status_.enabled = EffectivePrefs().enabled;
  status_.consecutive_failures = scheduler_.consecutive_failures();
  if (sync_account_switched && !status_.account_email.empty()) {
    BeginOwnerVerification(status_.account_email, {}, {},
                           /*reset_scheduler=*/false);
  }
  FinishOperation(op, true);
}

void ZanSyncCoordinator::OnInboxMerged(LoginSessionOperation op,
                                       uint64_t sync_epoch,
                                       SyncRunResult result,
                                       bool ok,
                                       uint64_t /*version*/,
                                       std::string error,
                                       base::DictValue /*applied_patch*/,
                                       bool resync_needed) {
  if (!login_session_.MatchesOp(op)) return;
  if (error == "profile_deleted") {
    (void)scheduler_.CancelInFlightSync(sync_epoch);
    HaltForProfileDeletion();
    FinishOperation(op, false, base::Value("profile_deleted"));
    return;
  }
  if (HaltIfProfileDeleted()) {
    FinishOperation(op, false, base::Value(permanently_deleted_ ? "profile_deleted" : "sync_unavailable"));
    return;
  }
  if (!login_session_.MatchesOp(op) ||
      op.generation != login_session_.generation || !IsFeatureActive()) {
    FinishOperation(op, false,
                    base::Value(IsFeatureActive() ? "sync_session_changed"
                                                  : "sync_feature_disabled"));
    return;
  }
  const int64_t now_ms = NowEpochMs();
  // Trust the settled IO result: an already-committed merge (`ok`) succeeds
  // even if cancel flipped before the UI reply ran; only `!ok && error == "cancelled"`
  // reports `sync_cancelled`.
  if (ok) {
    if (!login_session_.MatchesOpForPostSync(op,
                                             result.status.account_email)) {
      (void)scheduler_.CancelInFlightSync(sync_epoch);
      FinishOperation(op, false, base::Value("sync_account_changed"));
      return;
    }
    if (IsMultiProfileSyncEnabled() &&
        !ZanSyncInstallController::GetInstance()->CanApplySyncInboxResult(
            profile_id_, pre_op_install_auth_gen_, result.inbox_data.has_profile_index ? &result.inbox_data.profile_index : nullptr)) {
      (void)scheduler_.CancelInFlightSync(sync_epoch);
      RefreshInstallPaused();
      FinishOperation(op, false, base::Value("sync_install_blocked"));
      return;
    }
    (void)scheduler_.OnSyncSuccess(sync_epoch, now_ms);
    if (resync_needed) {
      ++dirty_seq_;
      scheduler_.MarkDirty(SyncDirtyKind::kStructural, now_ms);
    }
    other_devices_ = std::move(result.inbox.other_devices);
    ApplyPostSyncSuccess(op, now_ms, result);
    status_ = std::move(result.status);
    NormalizeSettledStatus(status_, EffectivePrefs().enabled);
    status_.enabled = EffectivePrefs().enabled;
    status_.consecutive_failures = scheduler_.consecutive_failures();
    FinishOperation(op, true);
    return;
  }
  if (error == "cancelled") {
    (void)scheduler_.CancelInFlightSync(sync_epoch);
    FinishOperation(op, false, base::Value("sync_cancelled"));
    return;
  }
  FailSyncOperation(op, sync_epoch, "Sync data could not be saved locally.",
                    error.empty() ? "sync_merge_failed" : error,
                    std::move(result.status));
}

bool ZanSyncCoordinator::IsPermanentlyDeleted() const {
  return permanently_deleted_ || !profile_ ||
         IsProfileDeletionCommitted(profile_id_, profile_->GetPath());
}

void ZanSyncCoordinator::HaltForProfileDeletion() {
  if (permanently_deleted_ && shutting_down_) return;
  permanently_deleted_ = true;
  shutting_down_ = true;
  login_session_.HaltForDeletion();
  if (active_op_cancel_) {
    active_op_cancel_->store(true, std::memory_order_release);
  }
  ResetSessionRuntime();
  in_flight_history_seq_ = 0;
  // Do not call `RemovePowerSuspendObserver` synchronously here: this helper
  // may be entered from `OnSuspend`/`OnResume`; `OnProfileWillBeDestroyed`
  // unregisters on teardown while `shutting_down_` keeps callbacks no-op.
  browser_collection_observation_.Reset();
  pending_scope_off_writes_ = 0;
  AbortPendingPrefWrites("profile_deleted");
  if (login_session_.active_op.has_value()) {
    const LoginSessionOperation active = *login_session_.active_op;
    FinishOperation(active, false, base::Value("profile_deleted"));
  } else if (active_op_cb_) {
    std::move(active_op_cb_).Run(false, base::Value("profile_deleted"));
  }
}

bool ZanSyncCoordinator::HaltIfProfileDeleted() {
  if (shutting_down_) return true;
  if (IsPermanentlyDeleted()) {
    HaltForProfileDeletion();
    return true;
  }
  return false;
}

void ZanSyncCoordinator::OnSharedStoreChanged(uintptr_t origin_id,
                                              const base::DictValue& payload) {
  const std::string* scope = payload.FindString("scope");
  if (scope && *scope == "deleteProfile") {
    const std::string* changed_pid = payload.FindString("profileId");
    if (changed_pid && *changed_pid == profile_id_ &&
        payload.FindBool("permanent").value_or(false)) {
      // `DeleteProfileOnIo` broadcasts asynchronously without a profile
      // instance generation; verify deletion is still committed so a stale
      // broadcast cannot halt a quickly recreated same-ID profile after
      // `OnProfileAdded` resets the migration gate.
      if (IsPermanentlyDeleted()) {
        HaltForProfileDeletion();
      }
      return;
    }
  }
  if (HaltIfProfileDeleted()) return;
  const SyncPrefs eff = EffectivePrefs();
  if (origin_id == kSyncStoreOriginId || !eff.feature_enabled || !eff.enabled ||
      !eff.spaces || !scheduler_.is_signed_in()) {
    return;
  }
  if (!scope) return;
  bool relevant = false;
  if (*scope == "profile") {
    const std::string* changed_pid = payload.FindString("profileId");
    if (changed_pid && *changed_pid == profile_id_ &&
        HasSyncableProfileKeys(payload.FindDict("data"))) {
      relevant = true;
    }
  } else if (*scope == "global") {
    const base::DictValue* data = payload.FindDict("data");
    if (data && data->contains("spaces")) relevant = true;
  } else if (*scope == "deleteSpace" || *scope == "spaceProfile" ||
             *scope == "spaceIntoFolder" || *scope == "spaceOutOfFolder") {
    relevant = true;
  }
  if (!relevant) return;
  ++dirty_seq_;
  scheduler_.MarkDirty(SyncDirtyKind::kStructural, NowEpochMs());
  ArmTimer();
}

void ZanSyncCoordinator::FlushOnShutdownIfDirty() {
  if (IsPermanentlyDeleted()) {
    return;
  }
  const SyncPrefs eff = EffectivePrefs();
  if (!login_session_.can_flush_on_shutdown() || pending_scope_off_writes_ > 0 ||
      !eff.feature_enabled || !eff.enabled || offline_ ||
      !scheduler_.ShouldFlushOnShutdown()) {
    return;
  }
  // Never spawn `zan-sync` with a stale `outbox.json` on shutdown (rebuilding
  // outbox from `ZanSharedStore` / History is async); defer to the next
  // startup's +2s sync when local edits occurred after the last outbox build.
  const bool history_pending =
      history_adapter_ && history_adapter_->HasPendingChanges();
  if (ShouldSkipShutdownFlushForStaleOutbox(outbox_built_dirty_seq_, dirty_seq_,
                                            eff, history_pending)) {
    return;
  }
  const std::string scopes_csv = ComputeEnabledScopesCsv(eff);
  if (profile_id_.empty() || scopes_csv.empty()) return;
  const base::FilePath udd = GetZanUserDataDir();
  SyncInstallArgs install_args;
  if (IsMultiProfileSyncEnabled()) {
    const InstallDecision decision =
        ZanSyncInstallController::GetInstance()->ResolveInstallArgsForCommand(
            udd, "sync", profile_id_, status_.account_email, &install_args);
    if (decision.kind != InstallDecisionKind::kAccept ||
        !decision.allow_upload || install_args.install_dir.empty() ||
        install_args.bucket_id.empty()) {
      return;
    }
  }
  base::ThreadPool::PostTask(
      FROM_HERE,
      {base::MayBlock(), base::WithBaseSyncPrimitives(),
       base::TaskPriority::USER_VISIBLE,
       base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
      base::BindOnce(
          [](base::FilePath udd_arg, base::FilePath ed, std::string pid,
             std::string scopes, SyncInstallArgs inst_args) {
            (void)RunSyncCommandBlocking(
                "sync", udd_arg, ed, pid, scopes, false,
                base::Milliseconds(kSyncShutdownFlushTimeoutMs), true, {},
                nullptr, {}, false, inst_args);
          },
          udd, GetZanExecutableDir(), profile_id_, scopes_csv,
          std::move(install_args)));
}

void ZanSyncCoordinator::ApplyPostSyncSuccess(const LoginSessionOperation& op,
                                              int64_t now_ms,
                                              SyncRunResult& result) {
  ResetInstallDeferralState();
  if (shutting_down_ || IsPermanentlyDeleted() ||
      !login_session_.MatchesOpForPostSync(op, result.status.account_email)) {
    in_flight_history_seq_ = 0;
    return;
  }
  const bool cancelled =
      active_op_cancel_ && active_op_cancel_->load(std::memory_order_acquire);
  const SyncPrefs eff = EffectivePrefs();
  const SyncScopeMask& sc = result.inbox_data.synced_scopes;
  const bool allow_hist = ShouldApplySyncedScope(
      in_flight_requested_scopes_.history, sc.history, eff.history, cancelled,
      in_flight_history_gen_, history_adapter_gen_);
  if (allow_hist && history_adapter_ && history_adapter_->IsActive() &&
      ShouldAckHistoryExport(in_flight_history_seq_, true, op.generation,
                             login_session_.generation, shutting_down_,
                             permanently_deleted_)) {
    history_adapter_->AcknowledgeExport(in_flight_history_seq_);
  }
  in_flight_history_seq_ = 0;
  if (op.generation != login_session_.generation) return;
  if (allow_hist && history_adapter_ && history_adapter_->IsActive() &&
      (result.inbox_data.has_history_visits || result.inbox_data.has_history_deletes)) {
    history_adapter_->ApplyInboxHistory(result.inbox_data.history_visits,
                                        result.inbox_data.history_deletes);
  }
  if (ShouldApplySyncedScope(in_flight_requested_scopes_.bookmarks, sc.bookmarks,
                             eff.bookmarks, cancelled, in_flight_bookmarks_gen_,
                             bookmarks_adapter_gen_) &&
      bookmarks_adapter_ && bookmarks_adapter_->IsActive() &&
      result.inbox_data.has_bookmarks) {
    (void)bookmarks_adapter_->ApplyBookmarksDoc(result.inbox_data.bookmarks, now_ms);
  }
  if (ShouldApplySyncedScope(in_flight_requested_scopes_.extensions, sc.extensions,
                             eff.extensions, cancelled, in_flight_extensions_gen_,
                             extensions_adapter_gen_) &&
      extensions_adapter_ && extensions_adapter_->IsActive() &&
      result.inbox_data.has_extensions) {
    (void)extensions_adapter_->ApplyExtensionsDoc(result.inbox_data.extensions, now_ms);
  }
}

scoped_refptr<base::SequencedTaskRunner>
ZanSyncCoordinator::EnsureAdapterIoRunner() {
  if (!adapter_io_runner_) {
    adapter_io_runner_ = base::ThreadPool::CreateSequencedTaskRunner(
        {base::MayBlock(), base::TaskPriority::USER_VISIBLE,
         base::TaskShutdownBehavior::BLOCK_SHUTDOWN});
  }
  return adapter_io_runner_;
}

bool ZanSyncCoordinator::HasAdapterStateError() const {
  return login_session_.is_cleanup_failed() ||
         (history_adapter_ && history_adapter_->HasStateLoadError()) ||
         (bookmarks_adapter_ && bookmarks_adapter_->HasStateLoadError()) ||
         (extensions_adapter_ && extensions_adapter_->HasStateLoadError());
}

void ZanSyncCoordinator::ResetSessionRuntime(bool reset_scheduler) {
  InvalidateLocalReads();
  timer_.Stop();
  ResetInstallDeferralState();
  if (reset_scheduler) scheduler_.SignOut();
  other_devices_.clear();
  outbox_built_dirty_seq_ = 0;
  ResetAdapterWarmupState();
  ResetScopeAdapters();
}

void ZanSyncCoordinator::SignOutSession() {
  login_session_.SignOut();
  ResetSessionRuntime();
}

void ZanSyncCoordinator::BeginOwnerVerification(
    std::string account_email,
    std::vector<OtherDeviceInfo> verified_devices,
    base::OnceClosure on_done,
    bool reset_scheduler) {
  ResetSessionRuntime(reset_scheduler);
  const std::string norm = NormalizeSyncAccountEmail(account_email);
  if (shutting_down_ || IsPermanentlyDeleted() || !IsFeatureActive() ||
      !EffectivePrefs().enabled || norm.empty() || !profile_ ||
      profile_->GetPath().empty()) {
    login_session_.SignOut();
    if (on_done) std::move(on_done).Run();
    return;
  }
  const uint64_t verify_gen = login_session_.BeginVerifyOwner(norm);
  EnsureAdapterIoRunner()->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(&ZanSyncCoordinator::PrepareOwnerVerificationOnIo,
                     profile_->GetPath(), GetZanUserDataDir(), profile_id_,
                     norm),
      base::BindOnce(&ZanSyncCoordinator::OnOwnerVerifyPrepared,
                     weak_factory_.GetWeakPtr(), verify_gen, norm,
                     std::move(verified_devices), std::move(on_done)));
}

void ZanSyncCoordinator::OnOwnerVerifyPrepared(
    uint64_t verify_gen,
    std::string norm_email,
    std::vector<OtherDeviceInfo> verified_devices,
    base::OnceClosure on_done,
    OwnerVerifyPrepResult prep) {
  if (shutting_down_ || IsPermanentlyDeleted() || !IsFeatureActive() ||
      !EffectivePrefs().enabled || verify_gen != login_session_.generation ||
      login_session_.phase != LoginSessionPhase::kVerifyingOwner ||
      login_session_.account_email != norm_email) {
    if (on_done) std::move(on_done).Run();
    return;
  }
  if (!prep.ok) {
    OnAdapterOwnerVerified(verify_gen, std::move(norm_email), {},
                           std::move(on_done), /*ok=*/false);
    return;
  }
  if (!prep.needs_tombstone_clear) {
    OnAdapterOwnerVerified(verify_gen, std::move(norm_email),
                           std::move(verified_devices), std::move(on_done),
                           /*ok=*/true);
    return;
  }
  auto* store = ZanSharedStore::GetInstance();
  if (!store || !ZanSharedStore::IsSafeProfileId(profile_id_)) {
    OnAdapterOwnerVerified(verify_gen, std::move(norm_email), {},
                           std::move(on_done), /*ok=*/false);
    return;
  }
  store->ClearSyncTombstones(
      profile_id_, kSyncStoreOriginId,
      base::BindOnce(&ZanSyncCoordinator::OnOwnerVerifyTombstonesCleared,
                     weak_factory_.GetWeakPtr(), verify_gen,
                     std::move(norm_email), std::move(verified_devices),
                     std::move(on_done), prep.needs_owner_write,
                     prep.delete_helper_marker));
}

void ZanSyncCoordinator::OnOwnerVerifyTombstonesCleared(
    uint64_t verify_gen,
    std::string norm_email,
    std::vector<OtherDeviceInfo> verified_devices,
    base::OnceClosure on_done,
    bool needs_owner_write,
    bool delete_helper_marker,
    bool ok,
    uint64_t /*version*/,
    std::string error,
    base::DictValue /*applied_patch*/) {
  if (error == "profile_deleted") {
    HaltForProfileDeletion();
    if (on_done) std::move(on_done).Run();
    return;
  }
  if (shutting_down_ || IsPermanentlyDeleted() || !IsFeatureActive() ||
      !EffectivePrefs().enabled || verify_gen != login_session_.generation ||
      login_session_.phase != LoginSessionPhase::kVerifyingOwner ||
      login_session_.account_email != norm_email) {
    if (on_done) std::move(on_done).Run();
    return;
  }
  if (!ok || !profile_ || profile_->GetPath().empty()) {
    OnAdapterOwnerVerified(verify_gen, std::move(norm_email), {},
                           std::move(on_done), /*ok=*/false);
    return;
  }
  EnsureAdapterIoRunner()->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(&FinalizeOwnerVerificationOnIo, profile_->GetPath(),
                     SyncProfileDirFile(GetZanUserDataDir(), profile_id_,
                                        kSyncDirCleanupPendingFile),
                     norm_email, needs_owner_write, delete_helper_marker),
      base::BindOnce(&ZanSyncCoordinator::OnAdapterOwnerVerified,
                     weak_factory_.GetWeakPtr(), verify_gen, norm_email,
                     std::move(verified_devices), std::move(on_done)));
}

void ZanSyncCoordinator::OnAdapterOwnerVerified(
    uint64_t verify_gen,
    std::string norm_email,
    std::vector<OtherDeviceInfo> verified_devices,
    base::OnceClosure on_done,
    bool ok) {
  if (shutting_down_ || IsPermanentlyDeleted() || !IsFeatureActive() ||
      !EffectivePrefs().enabled ||
      !login_session_.CompleteVerifyOwner(verify_gen, norm_email, ok)) {
    if (on_done) std::move(on_done).Run();
    return;
  }
  if (ok) {
    other_devices_ = std::move(verified_devices);
    ReconcileScopeAdapters();
    const OwnerVerifiedSchedulerAction action =
        EvaluateOwnerVerifiedAction(status_.state, scheduler_.is_signed_in());
    RefreshInstallPaused();
    const int64_t now_ms = NowEpochMs();
    if (action == OwnerVerifiedSchedulerAction::kActivateAuthExpired) {
      scheduler_.OnSessionActivated(now_ms, /*schedule_startup_pull=*/false);
      scheduler_.OnAuthExpired();
    } else if (action == OwnerVerifiedSchedulerAction::kActivateAndArm) {
      scheduler_.OnSessionActivated(now_ms, /*schedule_startup_pull=*/true);
      ArmTimer();
    } else if (action == OwnerVerifiedSchedulerAction::kArmOnly) {
      ArmTimer();
    }
  } else {
    ResetScopeAdapters();
  }
  if (on_done) std::move(on_done).Run();
  NotifyChanged();
}

void ZanSyncCoordinator::ResetScopeAdapters() {
  ApplyDesiredScopeAdapters(SyncAdapterDesiredSet{});
}

void ZanSyncCoordinator::ReconcileScopeAdapters() {
  SyncAdapterDesiredSet desired = ComputeDesiredSyncAdapters(
      shutting_down_, IsPermanentlyDeleted(), EffectivePrefs());
  if (!login_session_.can_construct_adapters()) desired = {};
  ApplyDesiredScopeAdapters(desired);
}

void ZanSyncCoordinator::ApplyDesiredScopeAdapters(
    SyncAdapterDesiredSet desired) {
  auto make_cb = [&](SyncDirtyKind k, bool SyncPrefs::*f) {
    return base::BindRepeating(&ZanSyncCoordinator::OnScopeAdapterChanged,
                               weak_factory_.GetWeakPtr(), k, f);
  };
  if (desired.history) {
    if (!history_adapter_ && profile_) {
      ++history_adapter_gen_;
      history_adapter_ = std::make_unique<ZanSyncHistoryAdapter>(
          profile_, make_cb(SyncDirtyKind::kBrowse, &SyncPrefs::history),
          base::FilePath(), EnsureAdapterIoRunner());
    }
  } else if (history_adapter_) {
    auto seed_op = std::move(awaiting_history_seed_op_);
    awaiting_history_seed_op_.reset();
    ++history_adapter_gen_;
    history_adapter_.reset();
    if (seed_op && !shutting_down_ && login_session_.is_sync_op()) {
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE,
          base::BindOnce(&ZanSyncCoordinator::OnHistorySeedReady,
                         weak_factory_.GetWeakPtr(), std::move(*seed_op),
                         awaiting_history_seed_sync_epoch_,
                         awaiting_history_seed_snap_seq_));
    }
  }
  if (desired.bookmarks) {
    if (!bookmarks_adapter_ && profile_) {
      ++bookmarks_adapter_gen_;
      bookmarks_adapter_ = std::make_unique<ZanSyncBookmarksAdapter>(
          profile_, make_cb(SyncDirtyKind::kStructural, &SyncPrefs::bookmarks),
          base::FilePath(), EnsureAdapterIoRunner());
    }
  } else if (bookmarks_adapter_) {
    ++bookmarks_adapter_gen_;
    bookmarks_adapter_->Shutdown();
    bookmarks_adapter_.reset();
    deferred_bookmarks_export_ = false;
  }
  if (desired.extensions) {
    if (!extensions_adapter_ && profile_) {
      ++extensions_adapter_gen_;
      extensions_adapter_ = std::make_unique<ZanSyncExtensionsAdapter>(
          profile_, make_cb(SyncDirtyKind::kStructural, &SyncPrefs::extensions),
          base::FilePath(), EnsureAdapterIoRunner());
    }
  } else if (extensions_adapter_) {
    ++extensions_adapter_gen_;
    extensions_adapter_.reset();
    deferred_extensions_export_ = false;
  }
  if (!desired.bookmarks && !desired.extensions) ResetAdapterWarmupState();
}

void ZanSyncCoordinator::ResetAdapterWarmupState() {
  adapter_warmup_timer_.Stop();
  deferred_bookmarks_export_ = false;
  deferred_extensions_export_ = false;
  adapter_warmup_retries_ = 0;
}

void ZanSyncCoordinator::ScheduleAdapterWarmupCheck() {
  if (shutting_down_ || IsPermanentlyDeleted() || !IsFeatureActive() ||
      !EffectivePrefs().enabled || !scheduler_.is_signed_in() ||
      (!deferred_bookmarks_export_ && !deferred_extensions_export_)) {
    ResetAdapterWarmupState();
    return;
  }
  if (adapter_warmup_timer_.IsRunning()) return;
  const auto delay_ms = ComputeAdapterWarmupDelayMs(adapter_warmup_retries_);
  if (!delay_ms) {
    deferred_bookmarks_export_ = deferred_extensions_export_ = false;
    return;
  }
  adapter_warmup_timer_.Start(
      FROM_HERE, base::Milliseconds(*delay_ms),
      base::BindOnce(&ZanSyncCoordinator::OnAdapterWarmupTimerFired,
                     weak_factory_.GetWeakPtr()));
}

void ZanSyncCoordinator::OnAdapterWarmupTimerFired() {
  if (HaltIfProfileDeleted() || !IsFeatureActive() ||
      !EffectivePrefs().enabled || !scheduler_.is_signed_in()) {
    ResetAdapterWarmupState();
    return;
  }
  ++adapter_warmup_retries_;
  const SyncPrefs eff = EffectivePrefs();
  const int64_t now_ms = NowEpochMs();
  bool any_ready = false;
  if (deferred_bookmarks_export_) {
    const bool ready = eff.bookmarks && bookmarks_adapter_ &&
                       !bookmarks_adapter_->HasStateLoadError() &&
                       bookmarks_adapter_->IsModelLoaded() &&
                       bookmarks_adapter_->IsStateLoaded();
    if (ready || !eff.bookmarks || !bookmarks_adapter_ ||
        bookmarks_adapter_->HasStateLoadError()) {
      deferred_bookmarks_export_ = false;
      any_ready |= ready;
    }
  }
  if (deferred_extensions_export_) {
    const bool ready = eff.extensions && extensions_adapter_ &&
                       !extensions_adapter_->HasStateLoadError() &&
                       extensions_adapter_->ExportExtensionsDoc(now_ms).has_value();
    if (ready || !eff.extensions || !extensions_adapter_ ||
        extensions_adapter_->HasStateLoadError()) {
      deferred_extensions_export_ = false;
      any_ready |= ready;
    }
  }
  if (any_ready) {
    ++dirty_seq_;
    scheduler_.MarkDirty(SyncDirtyKind::kStructural, now_ms);
    ArmTimer();
  }
  if (deferred_bookmarks_export_ || deferred_extensions_export_) {
    ScheduleAdapterWarmupCheck();
  } else {
    ResetAdapterWarmupState();
  }
  if (HasAdapterStateError()) NotifyChanged();
}

void ZanSyncCoordinator::OnScopeAdapterChanged(SyncDirtyKind kind,
                                               bool SyncPrefs::*scope_flag) {
  if (HaltIfProfileDeleted()) return;
  const SyncPrefs eff = EffectivePrefs();
  if (!eff.feature_enabled || !eff.enabled || !(eff.*scope_flag) ||
      !scheduler_.is_signed_in()) {
    return;
  }
  ++dirty_seq_;
  scheduler_.MarkDirty(kind, NowEpochMs());
  ArmTimer();
}

void ZanSyncCoordinator::RequestMoveSpaceRefresh() {
  if (HaltIfProfileDeleted()) return;
  const SyncPrefs eff = EffectivePrefs();
  if (!eff.feature_enabled || !eff.enabled || !eff.spaces ||
      !scheduler_.is_signed_in()) {
    return;
  }
  ++dirty_seq_;
  scheduler_.MarkDirty(SyncDirtyKind::kStructural, NowEpochMs());
  ArmTimer();
}

void ZanSyncCoordinator::RefreshInstallPaused(bool force_pause) {
  const bool multi_enabled = IsMultiProfileSyncEnabled();
  const bool should_block =
      multi_enabled &&
      ZanSyncInstallController::GetInstance()->ShouldBlockUpload(
          profile_id_, status_.account_email);
  install_paused_ = ShouldPauseInstallSync(
      multi_enabled, EffectivePrefs().enabled, should_block, force_pause);
}

void ZanSyncCoordinator::ResetInstallDeferralState() {
  install_defer_retry_pending_ = false;
  consecutive_install_deferrals_ = 0;
}

void ZanSyncCoordinator::ClearCachedAccountFieldsForNewEmail(
    std::string_view new_email) {
  if (new_email.empty() ||
      SyncEmailsEqualIgnoreCase(status_.account_email, new_email)) {
    return;
  }
  status_.device_id.clear();
  status_.avatar_file.clear();
  status_.avatar_sha256.clear();
  status_.avatar_data_base64.clear();
  status_.last_sync_ms = 0;
  status_.message.clear();
}

void ZanSyncCoordinator::OnInstallControllerChanged() {
  if (shutting_down_ || !IsMultiProfileSyncEnabled() || HaltIfProfileDeleted()) {
    return;
  }
  auto* install_ctrl = ZanSyncInstallController::GetInstance();
  const InstallSyncConfig& icfg = install_ctrl->config();
  ClearCachedAccountFieldsForNewEmail(icfg.account_email);
  if (!install_auth_gen_initialized_ && install_ctrl->hydrated()) {
    last_observed_install_auth_gen_ = icfg.auth_generation;
    install_auth_gen_initialized_ = true;
  }
  const bool is_login_committing =
      login_session_.active_op &&
      login_session_.active_op->kind == LoginSessionOpKind::kLoginCommitting;
  const InstallControllerChangePlan plan = EvaluateInstallControllerChange({
      .feature_active = IsFeatureActive(),
      .install_hydrated = install_ctrl->hydrated(),
      .install_enabled = icfg.enabled,
      .install_explicitly_disabled = icfg.explicitly_disabled,
      .effective_enabled = EffectivePrefs().enabled,
      .install_auth_gen = icfg.auth_generation,
      .auth_gen_initialized = install_auth_gen_initialized_,
      .last_observed_auth_gen = last_observed_install_auth_gen_,
      .is_login_committing = is_login_committing,
      .session_busy = login_session_.is_busy(),
      .can_export = login_session_.can_export(),
      .scheduler_signed_in = scheduler_.is_signed_in(),
      .status_enabled = status_.enabled,
      .local_state_loaded = local_state_loaded_,
      .install_paused = install_paused_,
      .install_defer_retry_pending = install_defer_retry_pending_,
      .should_block_upload =
          install_ctrl->ShouldBlockUpload(profile_id_, status_.account_email),
      .has_pending_writes = install_ctrl->has_pending_writes(),
      .needs_helper_verification = install_ctrl->needs_helper_verification(),
      .scan_state = install_ctrl->scan_state(),
      .install_account_email = icfg.account_email,
      .in_flight_login_email = in_flight_login_email_,
      .session_account_email = login_session_.account_email,
  });
  last_observed_install_auth_gen_ = plan.next_observed_auth_gen;
  if (plan.action == InstallChangeAction::kDisableFeature) {
    if (active_op_cancel_ && !login_session_.is_logout_op()) {
      active_op_cancel_->store(true, std::memory_order_release);
    }
    login_session_.DisableFeature();
    ResetSessionRuntime();
    local_state_loaded_ = false;
    status_.enabled = false;
    RefreshInstallPaused();
    ReconcileScopeAdapters();
    NotifyChanged();
    return;
  }
  if (plan.action == InstallChangeAction::kKeepLoginCommitting) {
    RefreshInstallPaused();
    NotifyChanged();
    return;
  }
  if (plan.action == InstallChangeAction::kSignOutOrRefresh) {
    if (active_op_cancel_ && !login_session_.is_logout_op()) {
      active_op_cancel_->store(true, std::memory_order_release);
    }
    if (!login_session_.is_logout_op()) {
      SignOutSession();
      local_state_loaded_ = false;
    }
    status_.enabled = EffectivePrefs().enabled;
    if (plan.install_signed_out) {
      status_.state = "signed_out";
      status_.account_email.clear();
    }
    RefreshInstallPaused();
    ReconcileScopeAdapters();
    if (plan.should_refresh_local_state) RefreshLocalStateAsync();
    NotifyChanged();
    return;
  }
  if (plan.clear_runtime_enabled_halted) runtime_enabled_halted_ = false;
  const SyncPrefs eff = EffectivePrefs();
  if (login_session_.is_sync_op() && active_op_cancel_ &&
      active_op_scopes_csv_ != ComputeEnabledScopesCsv(eff)) {
    active_op_cancel_->store(true, std::memory_order_release);
  }
  status_.enabled = eff.enabled;
  ReconcileScopeAdapters();
  RefreshInstallPaused();
  if (plan.should_refresh_local_state) RefreshLocalStateAsync();
  if (plan.should_arm_timer) ArmTimer();
  if (plan.should_resume_deferred_sync) {
    install_defer_retry_pending_ = false;
    scheduler_.ScheduleImmediateRetry(NowEpochMs(),
                                      kInstallDeferralImmediateRetryDelayMs);
    ArmTimer();
  }
  NotifyChanged();
}

void ZanSyncCoordinator::NotifyChanged() {
  if (!shutting_down_) change_callbacks_.Notify();
}

}  // namespace zan
