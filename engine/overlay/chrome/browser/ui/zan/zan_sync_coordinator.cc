#include "chrome/browser/ui/zan/zan_sync_coordinator.h"

#include <cmath>
#include <utility>

#include "base/files/file_util.h"
#include "base/files/important_file_writer.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/power_monitor/power_monitor.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "chrome/browser/ui/browser_window.h"
#include "chrome/browser/ui/browser_window/public/browser_window_interface.h"
#include "chrome/browser/ui/browser_window/public/global_browser_collection.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "chrome/browser/ui/zan/zan_sync_bridge.h"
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

bool DeleteAllAdapterFilesWithMarkerBlocking(base::FilePath dir,
                                             base::FilePath sync_marker,
                                             bool include_owner) {
  if (dir.empty()) return false;
  bool ok = true;
  auto del_pair = [&](const char* name) {
    for (const std::string& fn : {std::string(name), std::string(name) + ".tmp"}) {
      const base::FilePath p = dir.AppendASCII(fn);
      if (base::PathExists(p) && !base::DeleteFile(p)) ok = false;
    }
  };
  for (const char* name : kAdapterStateFiles) del_pair(name);
  if (include_owner) del_pair(kAdapterOwnerFile);
  const base::FilePath marker = dir.AppendASCII(kAdapterCleanupPendingFile);
  if (!ok) {
    (void)base::ImportantFileWriter::WriteFileAtomically(marker, "1");
    return false;
  }
  const bool m1 = !base::PathExists(marker) || base::DeleteFile(marker);
  const bool m2 = sync_marker.empty() || !base::PathExists(sync_marker) ||
                  base::DeleteFile(sync_marker);
  return m1 && m2;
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

bool VerifyOrCleanAdapterOwnerBlocking(base::FilePath dir,
                                       base::FilePath user_data_dir,
                                       std::string profile_id,
                                       std::string norm_email) {
  if (dir.empty() || norm_email.empty()) return false;
  const base::FilePath marker = dir.AppendASCII(kAdapterCleanupPendingFile);
  const base::FilePath sync_marker =
      SyncProfileDirFile(user_data_dir, profile_id, kSyncDirCleanupPendingFile);
  const auto state_read =
      ReadAuthoritativeStateEmailBlocking(user_data_dir, profile_id);
  if (state_read.status == SyncStateEmailReadStatus::kError) return false;
  if (state_read.status == SyncStateEmailReadStatus::kOk &&
      IsStateAccountConflicting(norm_email, state_read.account_email)) {
    (void)DeleteAllAdapterFilesWithMarkerBlocking(dir, sync_marker, true);
    return false;
  }
  const bool pending_cleanup =
      base::PathExists(marker) ||
      (!sync_marker.empty() && base::PathExists(sync_marker));
  bool any_state = false;
  for (const char* name : kAdapterStateFiles) {
    if (base::PathExists(dir.AppendASCII(name)) ||
        base::PathExists(dir.AppendASCII(std::string(name) + ".tmp"))) {
      any_state = true;
      break;
    }
  }
  const base::FilePath owner_path = dir.AppendASCII(kAdapterOwnerFile);
  std::string raw;
  SyncStateEmailReadResult owner_rd;
  if (base::ReadFileToStringWithMaxSize(owner_path, &raw, 4096)) {
    owner_rd = ParseStateAccountEmailJson(raw);
  }
  const bool owner_valid = owner_rd.status == SyncStateEmailReadStatus::kOk &&
                           !owner_rd.account_email.empty();
  if (ShouldCleanAdapterStateForOwner(any_state, owner_valid,
                                      owner_rd.account_email, norm_email,
                                      pending_cleanup) &&
      !DeleteAllAdapterFilesWithMarkerBlocking(dir, sync_marker,
                                               pending_cleanup)) {
    return false;
  }
  base::DictValue root;
  root.Set("account_email", norm_email);
  auto payload = base::WriteJson(root);
  return payload &&
         base::ImportantFileWriter::WriteFileAtomically(owner_path, *payload);
}

}  // namespace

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
  if (active_op_cancel_) {
    active_op_cancel_->store(true, std::memory_order_release);
  }
  InvalidateLocalReads();
  timer_.Stop();
  ResetAdapterWarmupState();
  ResetScopeAdapters();
  in_flight_history_seq_ = 0;
  const char* const dtor_err =
      permanently_deleted_ ? "profile_deleted" : "sync_unavailable";
  if (active_pref_write_done_) {
    std::move(active_pref_write_done_).Run(false, dtor_err);
  }
  auto pending_writes = std::move(pref_write_queue_);
  pref_write_queue_.clear();
  for (auto& entry : pending_writes) {
    if (entry.done) std::move(entry.done).Run(false, dtor_err);
  }
  if (active_op_cb_) {
    std::move(active_op_cb_).Run(false, base::Value(dtor_err));
  }
  in_flight_ = false;
  active_op_is_logout_ = false;
  active_op_is_login_ = false;
  active_op_is_sync_ = false;
  pending_scope_off_writes_ = 0;
  shared_store_subscription_ = {};
  UnregisterPowerObserver();
  browser_collection_observation_.Reset();
  network_observation_.Reset();
  profile_observation_.Reset();
}

base::CallbackListSubscription ZanSyncCoordinator::RegisterChangeCallback(
    base::RepeatingClosure callback) {
  return change_callbacks_.Add(std::move(callback));
}

SyncPrefs ZanSyncCoordinator::EffectivePrefs() const {
  SyncPrefs eff = prefs_;
  eff.feature_enabled = prefs_.feature_enabled && !runtime_feature_halted_;
  eff.enabled = prefs_.enabled && !runtime_enabled_halted_;
  return eff;
}

bool ZanSyncCoordinator::IsFeatureActive() const {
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
      EffectivePrefs().enabled && scheduler_.is_signed_in()) {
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
      (*entry.expected_session_gen != session_gen_ || !IsFeatureActive())) {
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
      (*expected_session_gen != session_gen_ || !IsFeatureActive());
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

void ZanSyncCoordinator::OnProfileWillBeDestroyed(Profile* /*profile*/) {
  const bool deleting = permanently_deleted_ || IsPermanentlyDeleted();
  if (deleting) permanently_deleted_ = true;
  shutting_down_ = true;
  if (active_op_cancel_) {
    active_op_cancel_->store(true, std::memory_order_release);
  }
  InvalidateLocalReads();
  timer_.Stop();
  ResetAdapterWarmupState();
  if (!deleting) {
    FlushOnShutdownIfDirty();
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
  // Release scope adapters BEFORE KeyedServiceManager destroys KeyedServices.
  ResetScopeAdapters();
  in_flight_history_seq_ = 0;
  const char* const shutdown_err =
      deleting ? "profile_deleted" : "sync_unavailable";
  if (active_pref_write_done_) {
    std::move(active_pref_write_done_).Run(false, shutdown_err);
  }
  auto pending_writes = std::move(pref_write_queue_);
  pref_write_queue_.clear();
  for (auto& entry : pending_writes) {
    if (entry.done) std::move(entry.done).Run(false, shutdown_err);
  }
  if (active_op_cb_) {
    std::move(active_op_cb_).Run(false, base::Value(shutdown_err));
  }
  in_flight_ = false;
  active_op_is_logout_ = false;
  active_op_is_login_ = false;
  active_op_is_sync_ = false;
  pending_scope_off_writes_ = 0;
  weak_factory_.InvalidateWeakPtrs();
  shared_store_subscription_ = {};
  UnregisterPowerObserver();
  browser_collection_observation_.Reset();
  network_observation_.Reset();
  profile_observation_.Reset();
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
  const SyncPrefs eff = EffectivePrefs();
  if (!offline_ && IsFeatureActive() && eff.enabled &&
      scheduler_.is_signed_in()) {
    ArmTimer();
  }
}

void ZanSyncCoordinator::SetForeground(bool foreground) {
  if (HaltIfProfileDeleted() || foreground_ == foreground) return;
  foreground_ = foreground;
  (void)scheduler_.OnForegroundChanged(foreground_, NowEpochMs());
  const SyncPrefs eff = EffectivePrefs();
  if (!offline_ && !suspended_ && IsFeatureActive() && eff.enabled &&
      scheduler_.is_signed_in()) {
    ArmTimer();
  }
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
  const SyncPrefs eff = EffectivePrefs();
  if (!offline_ && !suspended_ && IsFeatureActive() && eff.enabled &&
      scheduler_.is_signed_in()) {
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
  if (!IsFeatureActive()) {
    RefreshOAuthConfiguredAsync();
    return;
  }
  RefreshLocalStateAsync();
}

base::DictValue ZanSyncCoordinator::StatusToDict() const {
  const SyncPrefs eff = EffectivePrefs();
  SyncStatusInfo view = ProjectSyncStatusView(
      status_, eff, IsFeatureActive(), in_flight_, active_op_is_logout_,
      offline_, oauth_configured_);
  view = ApplyAdapterErrorToStatusView(std::move(view), eff.enabled,
                                       HasAdapterStateError(),
                                       adapter_cleanup_failed_);
  return SyncStatusToDict(view, eff);
}

base::ListValue ZanSyncCoordinator::OtherDevicesList() const {
  if (!IsFeatureActive()) return base::ListValue();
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
  if (enabled && IsFeatureActive()) {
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
    ++session_gen_;
    InvalidateLocalReads();
    local_state_loaded_ = false;
    other_devices_.clear();
    timer_.Stop();
    ResetAdapterWarmupState();
    InvalidateAdapterOwner();
    scheduler_.SignOut();
    if (!oauth_configured_) RefreshOAuthConfiguredAsync();
    NotifyChanged();
  }
  EnqueuePrefWrite(
      base::BindOnce([](bool on, SyncPrefs& c) { c.feature_enabled = on; },
                     enabled),
      base::BindOnce(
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
              if (!self->in_flight_) self->RefreshLocalStateAsync();
            }
            std::move(cb).Run(true, base::Value(true));
          },
          weak_factory_.GetWeakPtr(), enabled, intent, std::move(callback)));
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
  if (!IsFeatureActive()) {
    std::move(callback).Run(false, base::Value("sync_feature_disabled"));
    return;
  }
  if (scope != "tabs" && scope != "history" && scope != "spaces" &&
      scope != "bookmarks" && scope != "extensions") {
    std::move(callback).Run(false, base::Value("invalid_scope"));
    return;
  }
  if (!enabled && in_flight_ && active_op_is_sync_ && active_op_cancel_ &&
      CsvContainsToken(active_op_scopes_csv_, scope)) {
    active_op_cancel_->store(true, std::memory_order_release);
  }
  ++dirty_seq_;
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

// Signals cancellation for an in-flight `login`. Returning with `in_flight_`
// still `true` (`state = "syncing"`) is expected until the helper exits within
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
  if (!in_flight_ || !active_op_is_login_) {
    if (callback) std::move(callback).Run(true, base::Value(StatusToDict()));
    return;
  }
  if (active_op_cancel_) {
    active_op_cancel_->store(true, std::memory_order_release);
  }
  ++session_gen_;
  NotifyChanged();
  if (callback) std::move(callback).Run(true, base::Value(StatusToDict()));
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
  if (in_flight_) {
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
    if (!local_state_loaded_ || !scheduler_.is_signed_in()) {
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
  ++local_read_seq_;
  if (local_read_active_) {
    local_read_active_->store(false, std::memory_order_release);
    local_read_active_.reset();
  }
}

void ZanSyncCoordinator::RefreshLocalStateAsync() {
  if (HaltIfProfileDeleted() || in_flight_ || profile_id_.empty() ||
      !IsFeatureActive()) {
    return;
  }
  InvalidateLocalReads();
  const uint64_t seq = local_read_seq_;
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
          EffectivePrefs().enabled, std::move(active_guard)),
      base::BindOnce(&ZanSyncCoordinator::OnLocalStateLoaded,
                     weak_factory_.GetWeakPtr(), seq));
}

void ZanSyncCoordinator::OnLocalStateLoaded(uint64_t seq,
                                            SyncRunResult result) {
  if (shutting_down_ || seq != local_read_seq_ || in_flight_ ||
      !IsFeatureActive()) {
    return;
  }
  local_read_active_.reset();
  const SyncPrefs eff = EffectivePrefs();
  local_state_loaded_ = true;
  oauth_configured_ = result.status.configured;
  status_ = std::move(result.status);
  NormalizeSettledStatus(status_, eff.enabled);
  status_.enabled = eff.enabled;
  other_devices_ = std::move(result.inbox.other_devices);
  if (eff.enabled && !status_.account_email.empty()) {
    VerifyOrCleanAdapterOwnerAsync(status_.account_email);
  } else {
    InvalidateAdapterOwner();
  }
  const int64_t now_ms = NowEpochMs();
  if (eff.enabled && status_.state != "signed_out") {
    if (status_.state == "paused_reauth") {
      scheduler_.OnSessionActivated(now_ms, /*schedule_startup_pull=*/false);
      scheduler_.OnAuthExpired();
    } else if (!scheduler_.is_signed_in()) {
      scheduler_.OnSessionActivated(now_ms, /*schedule_startup_pull=*/true);
      ArmTimer();
    }
  }
  NotifyChanged();
}

void ZanSyncCoordinator::ArmTimer() {
  timer_.Stop();
  const SyncPrefs eff = EffectivePrefs();
  if (HaltIfProfileDeleted() || in_flight_ || pending_scope_off_writes_ > 0 ||
      !eff.feature_enabled || !eff.enabled) {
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
  if (in_flight_ || pending_scope_off_writes_ > 0 ||
      !eff.feature_enabled || !eff.enabled || offline_ ||
      !scheduler_.is_signed_in()) {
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
  uint64_t sync_epoch = 0;
  if (subcommand == "sync") {
    sync_epoch = scheduler_.OnSyncStarted();
    if (sync_epoch == 0) {
      if (callback) std::move(callback).Run(false, base::Value("sync_not_ready"));
      return;
    }
  }
  in_flight_ = true;
  active_op_is_logout_ =
      (subcommand == "logout" || subcommand == "delete-remote");
  active_op_is_login_ = (subcommand == "login");
  active_op_is_sync_ = (subcommand == "sync");
  active_op_cancel_ = std::make_shared<std::atomic<bool>>(false);
  active_op_export_sync_rev_.reset();
  in_flight_history_seq_ = 0;
  in_flight_account_email_ =
      CanConstructSyncAdapters(adapter_owner_verified_,
                               adapter_cleanup_in_flight_,
                               adapter_cleanup_failed_,
                               verified_adapter_owner_email_,
                               status_.account_email)
          ? NormalizeSyncAccountEmail(verified_adapter_owner_email_)
          : std::string();
  in_flight_requested_scopes_ = SyncScopeMaskFromPrefs(EffectivePrefs());
  in_flight_history_gen_ = history_adapter_gen_;
  in_flight_bookmarks_gen_ = bookmarks_adapter_gen_;
  in_flight_extensions_gen_ = extensions_adapter_gen_;
  active_op_scopes_csv_ = ComputeEnabledScopesCsv(EffectivePrefs());
  active_op_cb_ = std::move(callback);
  InvalidateLocalReads();
  timer_.Stop();
  const uint64_t op_gen = session_gen_;
  NotifyChanged();

  const SyncPrefs eff = EffectivePrefs();
  if (subcommand == "sync" &&
      (eff.tabs || eff.spaces || eff.history || eff.bookmarks ||
       eff.extensions)) {
    // Capture `dirty_seq_` BEFORE seeding history, collecting tabs, or reading
    // `ZanSharedStore` so any edit during async read/export marks outbox stale.
    const uint64_t snap_seq = dirty_seq_;
    if (eff.history && history_adapter_ && history_adapter_->IsActive()) {
      awaiting_history_seed_ = true;
      awaiting_history_seed_op_gen_ = op_gen;
      awaiting_history_seed_sync_epoch_ = sync_epoch;
      awaiting_history_seed_snap_seq_ = snap_seq;
      history_adapter_->SeedRecentHistoryIfNeeded(base::BindOnce(
          &ZanSyncCoordinator::OnHistorySeedReady, weak_factory_.GetWeakPtr(),
          op_gen, sync_epoch, snap_seq));
      return;
    }
    ContinueBuildOutbox(op_gen, sync_epoch, snap_seq);
    return;
  }

  LaunchOperationTask(op_gen, sync_epoch, std::move(subcommand), confirm,
                      std::move(expected_email), std::string(), 0);
}

void ZanSyncCoordinator::OnHistorySeedReady(uint64_t op_gen,
                                            uint64_t sync_epoch,
                                            uint64_t snap_seq) {
  awaiting_history_seed_ = false;
  if (HaltIfProfileDeleted()) {
    FinishOperation(false, base::Value(permanently_deleted_ ? "profile_deleted"
                                                            : "sync_unavailable"));
    return;
  }
  if (op_gen != session_gen_ || !IsFeatureActive()) {
    FinishOperation(false, base::Value(IsFeatureActive() ? "sync_session_changed"
                                                         : "sync_feature_disabled"));
    return;
  }
  if (pending_scope_off_writes_ > 0 ||
      (active_op_cancel_ && active_op_cancel_->load(std::memory_order_acquire)) ||
      active_op_scopes_csv_ != ComputeEnabledScopesCsv(EffectivePrefs())) {
    (void)scheduler_.CancelInFlightSync(sync_epoch);
    FinishOperation(false, base::Value("sync_cancelled"));
    return;
  }
  ContinueBuildOutbox(op_gen, sync_epoch, snap_seq);
}

void ZanSyncCoordinator::ContinueBuildOutbox(uint64_t op_gen,
                                             uint64_t sync_epoch,
                                             uint64_t snap_seq) {
  const SyncPrefs eff = EffectivePrefs();
  if (in_flight_account_email_.empty()) {
    (void)scheduler_.OnSyncFailure(sync_epoch, NowEpochMs(), false, false);
    status_.state = "error";
    status_.message = "Sync account is not verified yet.";
    status_.last_error_offline = false;
    status_.consecutive_failures = scheduler_.consecutive_failures();
    FinishOperation(false, base::Value("sync_account_unverified"));
    return;
  }
  std::vector<SyncOpenTabInput> open_tabs =
      eff.tabs ? CollectOpenTabsForProfile(profile_)
               : std::vector<SyncOpenTabInput>{};
  if (eff.spaces) {
    auto* store = ZanSharedStore::GetInstance();
    if (!store || !ZanSharedStore::IsSafeProfileId(profile_id_)) {
      (void)scheduler_.OnSyncFailure(sync_epoch, NowEpochMs(), false, false);
      status_.state = "error";
      status_.message = "Couldn't read local sync data.";
      status_.last_error_offline = false;
      status_.consecutive_failures = scheduler_.consecutive_failures();
      FinishOperation(false, base::Value("sync_store_unavailable"));
      return;
    }
    store->ReadState(
        profile_id_,
        base::BindOnce(&ZanSyncCoordinator::OnOutboxStoreRead,
                       weak_factory_.GetWeakPtr(), op_gen, sync_epoch, snap_seq,
                       std::move(open_tabs)));
    return;
  }
  const int64_t now_ms = NowEpochMs();
  SyncStoreSnapshotInput input;
  input.profile_id = profile_id_;
  input.account_email = in_flight_account_email_;
  input.device_id = status_.device_id;
  input.app_version = std::string(version_info::GetVersionNumber());
  input.now_ms = now_ms;
  input.prefs = eff;
  input.open_tabs = std::move(open_tabs);
  PopulateAdapterOutboxInputs(eff, now_ms, input);
  std::string outbox = BuildSyncOutboxJson(input);
  if (outbox.empty()) {
    (void)scheduler_.OnSyncFailure(sync_epoch, NowEpochMs(), false, false);
    status_.state = "error";
    status_.message = "Couldn't prepare local sync data.";
    status_.last_error_offline = false;
    status_.consecutive_failures = scheduler_.consecutive_failures();
    FinishOperation(false, base::Value("sync_outbox_serialize_failed"));
    return;
  }
  LaunchOperationTask(op_gen, sync_epoch, "sync", false, std::string(),
                      std::move(outbox), snap_seq);
}

void ZanSyncCoordinator::OnOutboxStoreRead(
    uint64_t op_gen,
    uint64_t sync_epoch,
    uint64_t snap_seq,
    std::vector<SyncOpenTabInput> open_tabs,
    base::DictValue state) {
  if (HaltIfProfileDeleted()) {
    FinishOperation(false, base::Value(permanently_deleted_ ? "profile_deleted"
                                                            : "sync_unavailable"));
    return;
  }
  if (op_gen != session_gen_ || !IsFeatureActive()) {
    FinishOperation(false, base::Value(IsFeatureActive()
                                           ? "sync_session_changed"
                                           : "sync_feature_disabled"));
    return;
  }
  if (pending_scope_off_writes_ > 0 ||
      (active_op_cancel_ &&
       active_op_cancel_->load(std::memory_order_acquire)) ||
      active_op_scopes_csv_ != ComputeEnabledScopesCsv(EffectivePrefs())) {
    (void)scheduler_.CancelInFlightSync(sync_epoch);
    FinishOperation(false, base::Value("sync_cancelled"));
    return;
  }
  const std::string* raw_gs = state.FindString("globalStatus");
  const std::string* raw_ps = state.FindString("profileStatus");
  const bool g_ok = raw_gs && (*raw_gs == "ok" || *raw_gs == "not_found");
  const bool p_ok = raw_ps && (*raw_ps == "ok" || *raw_ps == "not_found");
  if (!g_ok || !p_ok) {
    (void)scheduler_.OnSyncFailure(sync_epoch, NowEpochMs(),
                                   /*auth_expired=*/false, /*offline=*/false);
    status_.state = "error";
    status_.message = "Couldn't read local sync data.";
    status_.last_error_offline = false;
    status_.consecutive_failures = scheduler_.consecutive_failures();
    FinishOperation(false, base::Value("sync_store_read_failed"));
    return;
  }
  if (const std::optional<double> rev = state.FindDouble("syncRev");
      rev && std::isfinite(*rev) && *rev >= 0.0) {
    active_op_export_sync_rev_ = static_cast<uint64_t>(*rev);
  }
  const int64_t now_ms = NowEpochMs();
  const SyncPrefs eff = EffectivePrefs();
  SyncStoreSnapshotInput input;
  input.profile_id = profile_id_;
  input.account_email = in_flight_account_email_;
  input.device_id = status_.device_id;
  input.app_version = std::string(version_info::GetVersionNumber());
  input.now_ms = now_ms;
  input.prefs = eff;
  input.open_tabs = std::move(open_tabs);
  if (const base::DictValue* global = state.FindDict("global")) {
    if (const base::ListValue* spaces = global->FindList("spaces")) {
      input.spaces = spaces->Clone();
    }
    if (const base::DictValue* gt = global->FindDict("syncTombstones")) {
      input.global_tombstones = gt->Clone();
    }
  }
  if (const base::DictValue* own = state.FindDict("profile")) {
    if (const base::ListValue* v = own->FindList("favorites")) {
      input.favorites = v->Clone();
    }
    if (const base::ListValue* v = own->FindList("folders")) {
      input.folders = v->Clone();
    }
    if (const base::ListValue* v = own->FindList("pinnedTabs")) {
      input.pinned_tabs = v->Clone();
    }
    if (const base::ListValue* v = own->FindList("archivedTabs")) {
      input.archived_tabs = v->Clone();
    }
    if (const base::ListValue* v = own->FindList("boosts")) {
      input.boosts = v->Clone();
    }
    if (const base::DictValue* pt = own->FindDict("syncTombstones")) {
      input.profile_tombstones = pt->Clone();
    }
  }
  PopulateAdapterOutboxInputs(eff, now_ms, input);
  std::string outbox = BuildSyncOutboxJson(input);
  if (outbox.empty()) {
    (void)scheduler_.OnSyncFailure(sync_epoch, NowEpochMs(),
                                   /*auth_expired=*/false, /*offline=*/false);
    status_.state = "error";
    status_.message = "Couldn't prepare local sync data.";
    status_.last_error_offline = false;
    status_.consecutive_failures = scheduler_.consecutive_failures();
    FinishOperation(false, base::Value("sync_outbox_serialize_failed"));
    return;
  }
  LaunchOperationTask(op_gen, sync_epoch, "sync", false, std::string(),
                      std::move(outbox), snap_seq);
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
  if (shutting_down_ || permanently_deleted_ || !in_flight_ ||
      op_gen != session_gen_ || !profile_ || profile_->ShutdownStarted() ||
      IsPermanentlyDeleted() ||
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

void ZanSyncCoordinator::LaunchOperationTask(uint64_t op_gen,
                                             uint64_t sync_epoch,
                                             std::string subcommand,
                                             bool confirm,
                                             std::string expected_email,
                                             std::string outbox_json,
                                             uint64_t built_dirty_seq) {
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
        std::move(ui_runner), std::move(weak_self), op_gen);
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
             OAuthLaunchCallback auth_cb) {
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
            res.status = RunSyncCommandBlocking(
                sub, udd, ed, pid, scopes, conf, base::TimeDelta(), en,
                exp_email, cancel_flag, std::move(auth_cb), can_read_avatar);
            if (sub == "delete-remote") {
              res.delete_remote_committed = base::PathExists(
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
          subcommand, GetZanUserDataDir(), GetZanExecutableDir(), profile_id_,
          scopes_csv, confirm, enabled, IsFeatureActive(),
          subcommand == "sync" && eff.spaces,
          std::move(expected_email), std::move(outbox_json), built_dirty_seq,
          std::move(cancel), std::move(on_auth_url)),
      base::BindOnce(&ZanSyncCoordinator::OnOperationFinished,
                     weak_factory_.GetWeakPtr(), op_gen, sync_epoch,
                     subcommand));
}

void ZanSyncCoordinator::FinishOperation(bool ok,
                                         std::optional<base::Value> payload) {
  InvalidateLocalReads();
  in_flight_ = false;
  active_op_is_logout_ = false;
  active_op_is_login_ = false;
  active_op_is_sync_ = false;
  active_op_cancel_.reset();
  active_op_export_sync_rev_.reset();
  in_flight_history_seq_ = 0;
  in_flight_account_email_.clear();
  awaiting_history_seed_ = false;
  active_op_scopes_csv_.clear();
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

void ZanSyncCoordinator::OnOperationFinished(uint64_t op_gen,
                                             uint64_t sync_epoch,
                                             std::string subcommand,
                                             SyncRunResult result) {
  if (HaltIfProfileDeleted()) {
    FinishOperation(false, base::Value(permanently_deleted_ ? "profile_deleted"
                                                            : "sync_unavailable"));
    return;
  }
  if (result.cancelled) {
    if (subcommand == "sync" && op_gen == session_gen_ && IsFeatureActive()) {
      (void)scheduler_.CancelInFlightSync(sync_epoch);
    }
    FinishOperation(false, base::Value("sync_cancelled"));
    return;
  }
  const int64_t now_ms = NowEpochMs();

  if (subcommand == "logout" || subcommand == "delete-remote") {
    const bool del_committed =
        subcommand == "delete-remote" && result.delete_remote_committed;
    if (result.status.state == "signed_out" || del_committed) {
      const bool helper_err = result.status.state != "signed_out";
      runtime_enabled_halted_ = true;
      ++session_gen_;
      ResetAdapterWarmupState();
      InvalidateAdapterOwner();
      scheduler_.SignOut();
      other_devices_.clear();
      status_ = std::move(result.status);
      status_.enabled = false;
      status_.consecutive_failures = 0;
      NotifyChanged();
      const bool wipe_state = subcommand == "delete-remote" && profile_ &&
                              !profile_->GetPath().empty();
      if (wipe_state) adapter_cleanup_in_flight_ = true;
      struct DeleteJoin {
        bool pref_done = false, del_done = false, pref_ok = true, del_ok = true;
        bool helper_err = false;
        std::string pref_err;
      };
      auto join = std::make_shared<DeleteJoin>();
      join->del_done = !wipe_state;
      join->helper_err = helper_err;
      auto settle = base::BindRepeating(
          [](base::WeakPtr<ZanSyncCoordinator> c, std::shared_ptr<DeleteJoin> j) {
            if (!c || c->shutting_down_ || !j->pref_done || !j->del_done) return;
            c->adapter_cleanup_in_flight_ = false;
            if (!j->del_ok) c->adapter_cleanup_failed_ = true;
            if (!j->pref_ok) {
              c->FinishOperation(false, base::Value(j->pref_err.empty()
                                                        ? "sync_persist_failed"
                                                        : j->pref_err));
            } else if (!j->del_ok) {
              c->FinishOperation(false, base::Value("sync_adapter_cleanup_failed"));
            } else if (j->helper_err) {
              c->FinishOperation(false, base::Value("delete_remote_helper_error"));
            } else {
              c->FinishOperation(true);
            }
          },
          weak_factory_.GetWeakPtr(), join);
      if (wipe_state) {
        EnsureAdapterIoRunner()->PostTaskAndReplyWithResult(
            FROM_HERE,
            base::BindOnce(&DeleteAllAdapterFilesWithMarkerBlocking,
                           profile_->GetPath(),
                           SyncProfileDirFile(GetZanUserDataDir(), profile_id_,
                                              kSyncDirCleanupPendingFile),
                           true),
            base::BindOnce([](std::shared_ptr<DeleteJoin> j,
                              base::RepeatingClosure done, bool del_ok) {
              j->del_done = true;
              j->del_ok = del_ok;
              done.Run();
            }, join, settle));
      }
      EnqueuePrefWrite(
          base::BindOnce([](SyncPrefs& c) { c.enabled = false; }),
          base::BindOnce([](std::shared_ptr<DeleteJoin> j,
                            base::RepeatingClosure done, bool ok,
                            std::string err) {
            j->pref_done = true;
            j->pref_ok = ok;
            j->pref_err = std::move(err);
            done.Run();
          }, join, std::move(settle)));
      return;
    }
    if (op_gen != session_gen_) {
      FinishOperation(false, base::Value("sync_session_changed"));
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
    FinishOperation(true);
    return;
  }

  // `login` / `sync`: reject cross-session or post-disable late completions.
  if (op_gen != session_gen_ || !IsFeatureActive()) {
    FinishOperation(false, base::Value(IsFeatureActive()
                                           ? "sync_session_changed"
                                           : "sync_feature_disabled"));
    return;
  }
  if (result.outbox_written) outbox_built_dirty_seq_ = result.built_dirty_seq;

  local_state_loaded_ = true;
  bool sync_account_switched = false;
  if (subcommand == "login") {
    if (result.status.state != "signed_out" && result.status.state != "error" &&
        result.status.state != "paused_reauth") {
      // Login succeeded and entered the pref-commit phase: end the cancellable
      // sign-in window before enqueueing `enabled=true` so a concurrent
      // `CancelSignIn` cannot bump `session_gen_` while persistence is queued.
      active_op_is_login_ = false;
      active_op_cancel_.reset();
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
          base::BindOnce(
              [](base::WeakPtr<ZanSyncCoordinator> self, uint64_t expected_gen,
                 SyncRunResult res, bool ok, std::string err) {
                if (!self || self->shutting_down_) return;
                if (expected_gen != self->session_gen_ ||
                    !self->IsFeatureActive()) {
                  self->FinishOperation(
                      false, base::Value(self->IsFeatureActive()
                                             ? "sync_session_changed"
                                             : "sync_feature_disabled"));
                  return;
                }
                if (!ok) {
                  self->runtime_enabled_halted_ = true;
                  self->FinishOperation(
                      false,
                      base::Value(err.empty() ? "sync_persist_failed" : err));
                  return;
                }
                self->runtime_enabled_halted_ = false;
                self->ResetAdapterWarmupState();
                self->status_ = std::move(res.status);
                NormalizeSettledStatus(self->status_, true);
                self->status_.enabled = true;
                self->status_.consecutive_failures = 0;
                self->other_devices_ = std::move(res.inbox.other_devices);
                self->scheduler_.OnSessionActivated(
                    NowEpochMs(), /*schedule_startup_pull=*/true);
                self->VerifyOrCleanAdapterOwnerAsync(
                    self->status_.account_email,
                    base::BindOnce(
                        [](base::WeakPtr<ZanSyncCoordinator> coord,
                           uint64_t gen) {
                          if (!coord || coord->shutting_down_) return;
                          if (gen != coord->session_gen_ ||
                              !coord->IsFeatureActive()) {
                            coord->FinishOperation(
                                false,
                                base::Value(coord->IsFeatureActive()
                                                ? "sync_session_changed"
                                                : "sync_feature_disabled"));
                            return;
                          }
                          coord->FinishOperation(true);
                        },
                        self, expected_gen));
                return;
              },
              weak_factory_.GetWeakPtr(), op_gen, std::move(result)),
          op_gen);
      return;
    } else {
      result.status =
          ResolvePostLoginFailureStatus(status_, std::move(result.status));
    }
  } else if (subcommand == "sync") {
    if (result.status.state == "synced") {
      if (!ShouldApplyPostSyncForAccount(in_flight_account_email_,
                                         result.status.account_email)) {
        in_flight_history_seq_ = 0;
        (void)scheduler_.CancelInFlightSync(sync_epoch);
        ResetAdapterWarmupState();
        InvalidateAdapterOwner();
        other_devices_.clear();
        status_ = std::move(result.status);
        status_.state = "idle";
        status_.last_sync_ms = 0;
        status_.synced_scopes.clear();
        status_.message = "Sync account changed — refreshing.";
        NormalizeSettledStatus(status_, EffectivePrefs().enabled);
        status_.enabled = EffectivePrefs().enabled;
        status_.consecutive_failures = 0;
        if (!status_.account_email.empty()) {
          VerifyOrCleanAdapterOwnerAsync(
              status_.account_email,
              base::BindOnce(
                  [](base::WeakPtr<ZanSyncCoordinator> coord, uint64_t gen) {
                    if (!coord || coord->shutting_down_ ||
                        gen != coord->session_gen_ ||
                        !coord->adapter_owner_verified_) {
                      return;
                    }
                    coord->scheduler_.OnSessionActivated(
                        NowEpochMs(), /*schedule_startup_pull=*/true);
                    coord->ArmTimer();
                  },
                  weak_factory_.GetWeakPtr(), op_gen));
        }
        FinishOperation(false, base::Value("sync_account_changed"));
        return;
      }
      if (result.inbox_spaces_error || !result.inbox_data.ok) {
        (void)scheduler_.OnSyncFailure(sync_epoch, now_ms,
                                       /*auth_expired=*/false,
                                       /*offline=*/false);
        status_ = std::move(result.status);
        status_.state = "error";
        status_.message = "Sync data could not be applied — will try again later.";
        status_.last_error_offline = false;
        status_.enabled = EffectivePrefs().enabled;
        status_.consecutive_failures = scheduler_.consecutive_failures();
        FinishOperation(false, base::Value("sync_inbox_invalid"));
        return;
      }
      if (result.inbox_spaces_patch.has_value()) {
        auto* store = ZanSharedStore::GetInstance();
        if (!store) {
          (void)scheduler_.OnSyncFailure(sync_epoch, now_ms,
                                         /*auth_expired=*/false,
                                         /*offline=*/false);
          status_ = std::move(result.status);
          status_.state = "error";
          status_.message = "Sync data could not be saved locally.";
          status_.last_error_offline = false;
          status_.enabled = EffectivePrefs().enabled;
          status_.consecutive_failures = scheduler_.consecutive_failures();
          FinishOperation(false, base::Value("sync_store_unavailable"));
          return;
        }
        base::DictValue patch = std::move(*result.inbox_spaces_patch);
        result.inbox_spaces_patch.reset();
        store->MergeSyncedSpaces(
            profile_id_, std::move(patch), kSyncStoreOriginId,
            active_op_cancel_, active_op_export_sync_rev_,
            base::BindOnce(&ZanSyncCoordinator::OnInboxMerged,
                           weak_factory_.GetWeakPtr(), op_gen, sync_epoch,
                           std::move(result)));
        return;
      }
      (void)scheduler_.OnSyncSuccess(sync_epoch, now_ms);
      other_devices_ = std::move(result.inbox.other_devices);
      ApplyPostSyncSuccess(op_gen, now_ms, result);
    } else if (result.status.state == "paused_reauth") {
      (void)scheduler_.OnSyncFailure(sync_epoch, now_ms, /*auth_expired=*/true,
                                     /*offline=*/false);
    } else if (result.status.state == "signed_out") {
      runtime_enabled_halted_ = true;
      ++session_gen_;
      ResetAdapterWarmupState();
      InvalidateAdapterOwner();
      scheduler_.SignOut();
      other_devices_.clear();
      status_ = std::move(result.status);
      status_.enabled = false;
      status_.consecutive_failures = 0;
      NotifyChanged();
      EnqueuePrefWrite(
          base::BindOnce([](SyncPrefs& c) { c.enabled = false; }),
          base::BindOnce(
              [](base::WeakPtr<ZanSyncCoordinator> self, bool ok,
                 std::string err) {
                if (!self || self->shutting_down_) return;
                if (!ok) {
                  self->FinishOperation(
                      false,
                      base::Value(err.empty() ? "sync_persist_failed" : err));
                  return;
                }
                self->FinishOperation(true);
              },
              weak_factory_.GetWeakPtr()));
      return;
    } else {
      const bool req_offline =
          (result.status.state == "error") && result.status.last_error_offline;
      (void)scheduler_.OnSyncFailure(sync_epoch, now_ms, /*auth_expired=*/false,
                                     /*offline=*/req_offline);
    }
    sync_account_switched =
        !result.status.account_email.empty() &&
        !ShouldApplyPostSyncForAccount(in_flight_account_email_,
                                       result.status.account_email);
    if (sync_account_switched) {
      other_devices_.clear();
      ResetAdapterWarmupState();
      InvalidateAdapterOwner();
    }
  }

  status_ = std::move(result.status);
  NormalizeSettledStatus(status_, EffectivePrefs().enabled);
  status_.enabled = EffectivePrefs().enabled;
  status_.consecutive_failures = scheduler_.consecutive_failures();
  if (sync_account_switched && !status_.account_email.empty()) {
    VerifyOrCleanAdapterOwnerAsync(status_.account_email);
  }
  FinishOperation(true);
}

void ZanSyncCoordinator::OnInboxMerged(uint64_t op_gen,
                                       uint64_t sync_epoch,
                                       SyncRunResult result,
                                       bool ok,
                                       uint64_t /*version*/,
                                       std::string error,
                                       base::DictValue /*applied_patch*/,
                                       bool resync_needed) {
  if (error == "profile_deleted") {
    HaltForProfileDeletion();
    (void)scheduler_.CancelInFlightSync(sync_epoch);
    FinishOperation(false, base::Value("profile_deleted"));
    return;
  }
  if (HaltIfProfileDeleted()) {
    FinishOperation(false, base::Value(permanently_deleted_ ? "profile_deleted"
                                                            : "sync_unavailable"));
    return;
  }
  if (op_gen != session_gen_ || !IsFeatureActive()) {
    FinishOperation(false, base::Value(IsFeatureActive()
                                           ? "sync_session_changed"
                                           : "sync_feature_disabled"));
    return;
  }
  const int64_t now_ms = NowEpochMs();
  // Trust the settled IO result: an already-committed merge (`ok`) succeeds
  // even if cancel flipped before the UI reply ran; only `!ok && error == "cancelled"`
  // reports `sync_cancelled`.
  if (ok) {
    (void)scheduler_.OnSyncSuccess(sync_epoch, now_ms);
    if (resync_needed) {
      ++dirty_seq_;
      scheduler_.MarkDirty(SyncDirtyKind::kStructural, now_ms);
    }
    other_devices_ = std::move(result.inbox.other_devices);
    ApplyPostSyncSuccess(op_gen, now_ms, result);
    status_ = std::move(result.status);
    NormalizeSettledStatus(status_, EffectivePrefs().enabled);
    status_.enabled = EffectivePrefs().enabled;
    status_.consecutive_failures = scheduler_.consecutive_failures();
    FinishOperation(true);
    return;
  }
  if (error == "cancelled") {
    (void)scheduler_.CancelInFlightSync(sync_epoch);
    FinishOperation(false, base::Value("sync_cancelled"));
    return;
  }
  (void)scheduler_.OnSyncFailure(sync_epoch, now_ms, /*auth_expired=*/false,
                                 /*offline=*/false);
  status_ = std::move(result.status);
  status_.state = "error";
  status_.message = "Sync data could not be saved locally.";
  status_.last_error_offline = false;
  status_.enabled = EffectivePrefs().enabled;
  status_.consecutive_failures = scheduler_.consecutive_failures();
  FinishOperation(false, base::Value(error.empty() ? "sync_merge_failed" : error));
}

bool ZanSyncCoordinator::IsPermanentlyDeleted() const {
  return permanently_deleted_ || !profile_ ||
         IsProfileDeletionCommitted(profile_id_, profile_->GetPath());
}

void ZanSyncCoordinator::HaltForProfileDeletion() {
  if (permanently_deleted_ && shutting_down_) return;
  permanently_deleted_ = true;
  shutting_down_ = true;
  ++session_gen_;
  if (active_op_cancel_) {
    active_op_cancel_->store(true, std::memory_order_release);
  }
  InvalidateLocalReads();
  timer_.Stop();
  ResetAdapterWarmupState();
  ResetScopeAdapters();
  in_flight_history_seq_ = 0;
  // Do not call `RemovePowerSuspendObserver` synchronously here: this helper
  // may be entered from `OnSuspend`/`OnResume`; `OnProfileWillBeDestroyed`
  // unregisters on teardown while `shutting_down_` keeps callbacks no-op.
  browser_collection_observation_.Reset();
  pending_scope_off_writes_ = 0;
  auto active_done = std::move(active_pref_write_done_);
  auto pending_writes = std::move(pref_write_queue_);
  pref_write_queue_.clear();
  if (active_done) std::move(active_done).Run(false, "profile_deleted");
  for (auto& entry : pending_writes) {
    if (entry.done) std::move(entry.done).Run(false, "profile_deleted");
  }
  if (in_flight_ || active_op_cb_) {
    FinishOperation(false, base::Value("profile_deleted"));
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
  if (in_flight_ || pending_scope_off_writes_ > 0 || !eff.feature_enabled ||
      !eff.enabled || offline_ || !scheduler_.ShouldFlushOnShutdown()) {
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
  base::ThreadPool::PostTask(
      FROM_HERE,
      {base::MayBlock(), base::WithBaseSyncPrimitives(),
       base::TaskPriority::USER_VISIBLE,
       base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
      base::BindOnce(
          [](base::FilePath udd, base::FilePath ed, std::string pid,
             std::string scopes) {
            (void)RunSyncCommandBlocking(
                "sync", udd, ed, pid, scopes, false,
                base::Milliseconds(kSyncShutdownFlushTimeoutMs), true);
          },
          GetZanUserDataDir(), GetZanExecutableDir(), profile_id_, scopes_csv));
}

void ZanSyncCoordinator::ApplyPostSyncSuccess(uint64_t op_gen,
                                              int64_t now_ms,
                                              SyncRunResult& result) {
  if (shutting_down_ || IsPermanentlyDeleted() ||
      !ShouldApplyPostSyncForAccount(in_flight_account_email_,
                                     result.status.account_email)) {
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
      ShouldAckHistoryExport(in_flight_history_seq_, true, op_gen, session_gen_,
                             shutting_down_, permanently_deleted_)) {
    history_adapter_->AcknowledgeExport(in_flight_history_seq_);
  }
  in_flight_history_seq_ = 0;
  if (op_gen != session_gen_) return;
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
  return adapter_cleanup_failed_ ||
         (history_adapter_ && history_adapter_->HasStateLoadError()) ||
         (bookmarks_adapter_ && bookmarks_adapter_->HasStateLoadError()) ||
         (extensions_adapter_ && extensions_adapter_->HasStateLoadError());
}

void ZanSyncCoordinator::InvalidateAdapterOwner() {
  adapter_owner_verified_ = false;
  verified_adapter_owner_email_.clear();
  ResetScopeAdapters();
}

void ZanSyncCoordinator::VerifyOrCleanAdapterOwnerAsync(
    std::string account_email, base::OnceClosure on_done) {
  const std::string norm = NormalizeSyncAccountEmail(account_email);
  if (shutting_down_ || IsPermanentlyDeleted() || !IsFeatureActive() ||
      !EffectivePrefs().enabled || norm.empty() || !profile_ ||
      profile_->GetPath().empty()) {
    ResetScopeAdapters();
    if (on_done) std::move(on_done).Run();
    return;
  }
  InvalidateAdapterOwner();
  adapter_cleanup_in_flight_ = true;
  adapter_cleanup_failed_ = false;
  EnsureAdapterIoRunner()->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(&VerifyOrCleanAdapterOwnerBlocking, profile_->GetPath(),
                     GetZanUserDataDir(), profile_id_, norm),
      base::BindOnce(&ZanSyncCoordinator::OnAdapterOwnerVerified,
                     weak_factory_.GetWeakPtr(), session_gen_, norm,
                     std::move(on_done)));
}

void ZanSyncCoordinator::OnAdapterOwnerVerified(uint64_t op_gen,
                                                std::string norm_email,
                                                base::OnceClosure on_done,
                                                bool ok) {
  adapter_cleanup_in_flight_ = false;
  if (shutting_down_ || IsPermanentlyDeleted() || op_gen != session_gen_ ||
      !IsFeatureActive() || !EffectivePrefs().enabled) {
    if (on_done) std::move(on_done).Run();
    return;
  }
  adapter_owner_verified_ = ok;
  adapter_cleanup_failed_ = !ok;
  verified_adapter_owner_email_ = ok ? std::move(norm_email) : std::string();
  if (ok) ReconcileScopeAdapters();
  else ResetScopeAdapters();
  if (on_done) std::move(on_done).Run();
  NotifyChanged();
}

void ZanSyncCoordinator::ResetScopeAdapters() {
  ApplyDesiredScopeAdapters(SyncAdapterDesiredSet{});
}

void ZanSyncCoordinator::ReconcileScopeAdapters() {
  SyncAdapterDesiredSet desired = ComputeDesiredSyncAdapters(
      shutting_down_, IsPermanentlyDeleted(), EffectivePrefs());
  if (!CanConstructSyncAdapters(adapter_owner_verified_, adapter_cleanup_in_flight_,
                                adapter_cleanup_failed_,
                                verified_adapter_owner_email_,
                                status_.account_email)) {
    desired = {};
  }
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
    const bool had_seed = awaiting_history_seed_;
    awaiting_history_seed_ = false;
    ++history_adapter_gen_;
    history_adapter_.reset();
    if (had_seed && !shutting_down_ && in_flight_ && active_op_is_sync_) {
      base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
          FROM_HERE,
          base::BindOnce(&ZanSyncCoordinator::OnHistorySeedReady,
                         weak_factory_.GetWeakPtr(),
                         awaiting_history_seed_op_gen_,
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

void ZanSyncCoordinator::NotifyChanged() {
  if (!shutting_down_) change_callbacks_.Notify();
}

}  // namespace zan
