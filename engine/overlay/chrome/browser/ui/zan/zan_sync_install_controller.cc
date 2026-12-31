#include "chrome/browser/ui/zan/zan_sync_install_controller.h"

#include <array>
#include <cmath>
#include <memory>
#include <utility>

#include "base/containers/span.h"
#include "base/files/file.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/rand_util.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_avatar_icon_util.h"
#include "chrome/browser/profiles/profiles_state.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "chrome/browser/ui/zan/zan_sync_bridge.h"

namespace zan {

namespace {

constexpr size_t kMaxInstallStateJsonBytes = 256 * 1024;
constexpr size_t kMaxProfileStateJsonBytes = 512 * 1024;
constexpr size_t kMaxLegacyProfileStoreJsonBytes = 8 * 1024 * 1024;
constexpr double kMaxSafeJsonUint64 = 9007199254740991.0;

uint64_t ReadNonNegativeUint64(const base::DictValue& dict, std::string_view key) {
  if (const auto iv = dict.FindInt(key); iv && *iv >= 0) return static_cast<uint64_t>(*iv);
  if (const auto dv = dict.FindDouble(key);
      dv && std::isfinite(*dv) && *dv >= 0.0 && *dv <= kMaxSafeJsonUint64) {
    return static_cast<uint64_t>(*dv);
  }
  return 0;
}

bool ReadRegularFileStrict(const base::FilePath& path, size_t max_bytes,
                           std::string* out, bool* out_exists) {
  *out_exists = false;
  if (base::IsLink(path)) return false;
  const ZanFileIdentity id = GetZanFileIdentityOnIo(path);
  if (id.status == ZanFileIdentity::Status::kNotFound) return true;
  if (id.status == ZanFileIdentity::Status::kError) return false;
  *out_exists = true;
  base::File f(path, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!f.IsValid()) return false;
  const int64_t len = f.GetLength();
  if (len < 0 || static_cast<uint64_t>(len) > max_bytes) return false;
  out->assign(static_cast<size_t>(len), '\0');
  if (len == 0) return true;
  return f.ReadAtCurrentPosAndCheck(base::as_writable_byte_span(*out));
}

bool ReadRegularInboxStrict(const base::FilePath& path,
                            std::string* out, bool* out_exists) {
  *out_exists = false;
  if (base::IsLink(path)) return false;
  const ZanFileIdentity id = GetZanFileIdentityOnIo(path);
  if (id.status == ZanFileIdentity::Status::kNotFound) return true;
  if (id.status == ZanFileIdentity::Status::kError) return false;
  *out_exists = true;
  base::File f(path, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!f.IsValid()) return false;
  const int64_t len = f.GetLength();
  if (!IsValidSyncInboxByteLength(len)) return false;
  out->assign(static_cast<size_t>(len), '\0');
  if (len == 0) return true;
  return f.ReadAtCurrentPosAndCheck(base::as_writable_byte_span(*out));
}

void InspectStateDictPaths(const base::DictValue& state_dict,
                           bool* has_legacy_root,
                           bool* has_secondary) {
  *has_legacy_root = false;
  *has_secondary = false;
  for (const char* k : {"file_ids", "history_cursors", "history_cursor_fids", "content_hashes"}) {
    if (const base::DictValue* m = state_dict.FindDict(k)) {
      for (const auto [path_key, _] : *m) {
        if (IsLegacyRootDevicePath(path_key)) *has_legacy_root = true;
        if (path_key.find("/profiles/") != std::string::npos) *has_secondary = true;
      }
    }
  }
}

}  // namespace

ZanSyncInstallController::DiskScanBundle::DiskScanBundle() = default;
ZanSyncInstallController::DiskScanBundle::DiskScanBundle(DiskScanBundle&&) = default;
ZanSyncInstallController::DiskScanBundle& ZanSyncInstallController::DiskScanBundle::operator=(DiskScanBundle&&) = default;
ZanSyncInstallController::DiskScanBundle::~DiskScanBundle() = default;
ZanSyncInstallController* ZanSyncInstallController::GetInstance() {
  static base::NoDestructor<ZanSyncInstallController> instance;
  return instance.get();
}
ZanSyncInstallController::ZanSyncInstallController() {
  core_.SetPersistFn([this](const InstallSyncConfig& cand, InstallSyncControllerCore::PersistDoneCallback done) {
    PersistInstallConfig(cand, std::move(done));
  });
  core_.SetQueueDrainedCallback([this]() { NotifyChanged(); });
  core_.SetRefreshRetryCallback([this](int64_t delay_ms) { ScheduleHelperRefreshRetry(last_user_data_dir_, delay_ms); });
  core_.SetScanRetryCallback([this](int64_t delay_ms) {
    ScheduleDiskScanRetry(last_user_data_dir_, delay_ms);
  });
}
ZanSyncInstallController::~ZanSyncInstallController() = default;
base::CallbackListSubscription ZanSyncInstallController::RegisterChangeCallback(base::RepeatingClosure cb) {
  return change_callbacks_.Add(std::move(cb));
}

// static
InstallSyncConfig ZanSyncInstallController::InstallSyncConfigFromDict(const base::DictValue* d) {
  InstallSyncConfig cfg;
  if (!d) return cfg;
  cfg.schema_version = d->FindInt("schemaVersion").value_or(1);
  cfg.migrated = d->FindBool("migrated").value_or(false);
  cfg.explicitly_disabled = d->FindBool("explicitlyDisabled").value_or(false);
  cfg.feature_enabled = d->FindBool("featureEnabled").value_or(false);
  cfg.enabled = d->FindBool("enabled").value_or(false);
  cfg.has_explicit_scopes = d->FindBool("hasExplicitScopes").value_or(false);
  cfg.tabs = d->FindBool("tabs").value_or(false); cfg.history = d->FindBool("history").value_or(false);
  cfg.spaces = d->FindBool("spaces").value_or(false); cfg.bookmarks = d->FindBool("bookmarks").value_or(false);
  cfg.extensions = d->FindBool("extensions").value_or(false);
  if (const auto* s = d->FindString("accountEmail")) cfg.account_email = ValidateExpectedSyncEmail(*s);
  if (const auto* s = d->FindString("lastSyncedEmail")) cfg.last_synced_email = ValidateExpectedSyncEmail(*s);
  if (const auto* s = d->FindString("deviceId")) cfg.device_id = *s;
  if (const auto* s = d->FindString("primaryProfileSlug")) cfg.primary_profile_slug = ValidateSyncProfileId(*s);
  cfg.auth_generation = ReadNonNegativeUint64(*d, "authGeneration");
  if (const base::ListValue* list = d->FindList("bucketBindings")) {
    for (const base::Value& item : *list) {
      const base::DictValue* bd = item.GetIfDict();
      if (!bd) continue;
      const auto *dir = bd->FindString("localProfileDir"), *bid = bd->FindString("bucketId");
      if (!dir || !bid || MapProfileDirToSyncSlug(*dir).empty() || !IsValidSyncBucketArg(*bid)) continue;
      ProfileBucketBinding b{*dir, *bid, {}, bd->FindBool("isPrimary").value_or(*bid == kPrimarySyncBucketId),
                             bd->FindBool("foreignAccountPaused").value_or(false),
                             bd->FindBool("legacyRootConflictPaused").value_or(false),
                             bd->FindBool("unlinkedRemoteDelete").value_or(false)};
      if (const auto* fe = bd->FindString("foreignAccountEmail")) b.foreign_account_email = ValidateExpectedSyncEmail(*fe);
      cfg.bucket_bindings.push_back(std::move(b));
    }
  }
  return cfg;
}

// static
base::DictValue ZanSyncInstallController::InstallSyncConfigToDict(const InstallSyncConfig& cfg) {
  base::DictValue d;
  d.Set("schemaVersion", cfg.schema_version); d.Set("migrated", cfg.migrated);
  d.Set("explicitlyDisabled", cfg.explicitly_disabled); d.Set("featureEnabled", cfg.feature_enabled);
  d.Set("enabled", cfg.enabled); d.Set("hasExplicitScopes", cfg.has_explicit_scopes);
  d.Set("tabs", cfg.tabs); d.Set("history", cfg.history); d.Set("spaces", cfg.spaces);
  d.Set("bookmarks", cfg.bookmarks); d.Set("extensions", cfg.extensions);
  d.Set("accountEmail", cfg.account_email); d.Set("lastSyncedEmail", cfg.last_synced_email);
  d.Set("deviceId", cfg.device_id); d.Set("primaryProfileSlug", cfg.primary_profile_slug);
  d.Set("authGeneration", static_cast<double>(cfg.auth_generation));
  base::ListValue bindings;
  for (const auto& b : cfg.bucket_bindings) {
    base::DictValue bd;
    bd.Set("localProfileDir", b.local_profile_dir); bd.Set("bucketId", b.bucket_id);
    bd.Set("isPrimary", b.is_primary); bd.Set("foreignAccountPaused", b.foreign_account_paused);
    bd.Set("legacyRootConflictPaused", b.legacy_root_conflict_paused);
    bd.Set("unlinkedRemoteDelete", b.unlinked_remote_delete); bd.Set("foreignAccountEmail", b.foreign_account_email);
    bindings.Append(std::move(bd));
  }
  d.Set("bucketBindings", std::move(bindings));
  return d;
}

HelperInstallStateSnapshot ZanSyncInstallController::ParseHelperInstallStateJson(std::string_view raw_json) {
  HelperInstallStateSnapshot snap;
  if (raw_json.empty() || raw_json.size() > kMaxInstallStateJsonBytes || !IsSafeSyncJsonPayload(raw_json)) return snap;
  auto root = base::JSONReader::ReadDict(raw_json, base::JSON_PARSE_RFC);
  if (!root) return snap;
  snap.valid = true;
  snap.migrated = root->FindBool("migrated").value_or(false);
  snap.signed_out = root->FindBool("signed_out").value_or(false);
  snap.auth_generation = ReadNonNegativeUint64(*root, "auth_generation");
  if (const auto* s = root->FindString("account_email")) snap.account_email = ValidateExpectedSyncEmail(*s);
  if (const auto* s = root->FindString("device_id")) snap.device_id = *s;
  if (const auto* paused = root->FindList("paused_foreign_dirs"))
    for (const base::Value& v : *paused)
      if (const auto* s = v.GetIfString())
        if (auto valid = ValidateSyncProfileId(*s); !valid.empty()) snap.paused_foreign_dirs.push_back(std::move(valid));
  if (const auto* bindings = root->FindDict("dir_bindings")) {
    const auto* prefixes = root->FindDict("dir_bucket_prefixes");
    for (const auto [dir_slug, val] : *bindings) {
      const auto* bid = val.GetIfString();
      if (!bid) continue;
      snap.dir_bindings.emplace_back(dir_slug, *bid);
      if (snap.primary_root_slug.empty() && prefixes)
        if (const auto* pfx = prefixes->FindString(dir_slug); pfx && pfx->empty())
          if (auto valid = ValidateSyncProfileId(dir_slug); !valid.empty()) snap.primary_root_slug = std::move(valid);
    }
  }
  return snap;
}

std::string ZanSyncInstallController::GenerateSecondaryBucketId() {
  std::array<uint8_t, 8> bytes{}; base::RandBytes(bytes);
  return "p_" + base::ToLowerASCII(base::HexEncode(bytes));
}
HelperInstallStateSnapshot ZanSyncInstallController::ReadHelperInstallStateBlocking(base::FilePath user_data_dir) {
  if (user_data_dir.empty() || base::IsLink(user_data_dir)) return {};
  const base::FilePath sync_dir = user_data_dir.AppendASCII("sync");
  if (base::IsLink(sync_dir) || GetZanFileIdentityOnIo(sync_dir).status != ZanFileIdentity::Status::kFound) return {};
  std::string raw; bool exists = false;
  return (ReadRegularFileStrict(sync_dir.AppendASCII("install_state.json"), kMaxInstallStateJsonBytes, &raw, &exists) && exists)
             ? ParseHelperInstallStateJson(raw) : HelperInstallStateSnapshot{};
}
ZanSyncInstallController::DiskScanBundle ZanSyncInstallController::ScanInstallDiskBlocking(
    base::FilePath user_data_dir, std::string requesting_profile_dir, bool read_legacy_sync_prefs) {
  DiskScanBundle bundle;
  if (user_data_dir.empty() || base::IsLink(user_data_dir)) { bundle.scan_ok = false; return bundle; }
  const base::FilePath sync_dir = user_data_dir.AppendASCII("sync");
  if (base::IsLink(sync_dir)) { bundle.scan_ok = false; return bundle; }
  const ZanFileIdentity sync_id = GetZanFileIdentityOnIo(sync_dir);
  if (sync_id.status == ZanFileIdentity::Status::kError) { bundle.scan_ok = false; return bundle; }
  if (sync_id.status == ZanFileIdentity::Status::kFound) {
    std::string raw_install; bool install_exists = false;
    if (!ReadRegularFileStrict(sync_dir.AppendASCII("install_state.json"), kMaxInstallStateJsonBytes, &raw_install, &install_exists)) {
      bundle.scan_ok = false; return bundle;
    }
    if (install_exists) {
      bundle.helper_snapshot = ParseHelperInstallStateJson(raw_install);
      if (!bundle.helper_snapshot.valid) { bundle.scan_ok = false; return bundle; }
    }
    const base::FilePath profiles_root = sync_dir.AppendASCII("profiles");
    if (base::IsLink(profiles_root)) { bundle.scan_ok = false; return bundle; }
    const ZanFileIdentity prof_id = GetZanFileIdentityOnIo(profiles_root);
    if (prof_id.status == ZanFileIdentity::Status::kError) { bundle.scan_ok = false; return bundle; }
    if (prof_id.status == ZanFileIdentity::Status::kFound) {
      if (!base::DirectoryExists(profiles_root)) { bundle.scan_ok = false; return bundle; }
      base::FileEnumerator it(profiles_root, false, base::FileEnumerator::DIRECTORIES, base::FilePath::StringType(),
                              base::FileEnumerator::FolderSearchPolicy::MATCH_ONLY, base::FileEnumerator::ErrorPolicy::STOP_ENUMERATION);
      for (base::FilePath dir = it.Next(); !dir.empty(); dir = it.Next()) {
        if (base::IsLink(dir)) { bundle.scan_ok = false; return bundle; }
        const std::string slug = dir.BaseName().AsUTF8Unsafe();
        if (ValidateSyncProfileId(slug).empty()) continue;
        ProfileScanObservation obs{slug, {}, false};
        std::string raw_state; bool state_exists = false, has_secondary = false;
        if (!ReadRegularFileStrict(dir.AppendASCII("state.json"), kMaxProfileStateJsonBytes, &raw_state, &state_exists)) { bundle.scan_ok = false; return bundle; }
        if (state_exists) {
          auto st = base::JSONReader::ReadDict(raw_state, base::JSON_PARSE_RFC);
          if (!st) { bundle.scan_ok = false; return bundle; }
          if (const auto* em = st->FindString("account_email")) obs.account_email = ValidateExpectedSyncEmail(*em);
          InspectStateDictPaths(*st, &obs.has_legacy_root_data, &has_secondary);
        }
        if (!obs.has_legacy_root_data && !has_secondary) {
          std::string raw_inbox; bool inbox_exists = false;
          if (!ReadRegularInboxStrict(dir.AppendASCII("inbox.json"), &raw_inbox, &inbox_exists)) { bundle.scan_ok = false; return bundle; }
          if (inbox_exists && !base::TrimWhitespaceASCII(raw_inbox, base::TRIM_ALL).empty()) obs.has_legacy_root_data = true;
        }
        bundle.observations.push_back(std::move(obs));
      }
      if (it.GetError() != base::File::FILE_OK) { bundle.scan_ok = false; return bundle; }
    }
  }
  if (read_legacy_sync_prefs) {
    const std::string req_slug_for_legacy = MapProfileDirToSyncSlug(requesting_profile_dir);
    const base::FilePath zan_dir = user_data_dir.AppendASCII("Zan");
    if (!base::IsLink(zan_dir) &&
        GetZanFileIdentityOnIo(zan_dir).status == ZanFileIdentity::Status::kFound) {
      const base::FilePath zan_profiles_dir = zan_dir.AppendASCII("profiles");
      if (!base::IsLink(zan_profiles_dir) &&
          GetZanFileIdentityOnIo(zan_profiles_dir).status == ZanFileIdentity::Status::kFound &&
          base::DirectoryExists(zan_profiles_dir)) {
        base::FileEnumerator pit(zan_profiles_dir, false, base::FileEnumerator::FILES, FILE_PATH_LITERAL(""),
                                 base::FileEnumerator::FolderSearchPolicy::MATCH_ONLY, base::FileEnumerator::ErrorPolicy::STOP_ENUMERATION);
        for (base::FilePath file = pit.Next(); !file.empty(); file = pit.Next()) {
          if (file.FinalExtension() != FILE_PATH_LITERAL(".json")) continue;
          if (base::IsLink(file)) continue;
          const std::string pid = file.RemoveExtension().BaseName().AsUTF8Unsafe();
          const std::string pslug = MapProfileDirToSyncSlug(pid);
          if (!ZanSharedStore::IsSafeProfileId(pid) || pslug.empty()) continue;
          const bool is_critical_legacy =
              install_sync_detail::BucketIdEqualsIgnoreCase(pslug, kReservedDefaultBucketId) ||
              (!req_slug_for_legacy.empty() &&
               install_sync_detail::BucketIdEqualsIgnoreCase(pslug, req_slug_for_legacy));
          const ZanFileIdentity fid = GetZanFileIdentityOnIo(file);
          if (fid.status == ZanFileIdentity::Status::kNotFound) continue;
          if (fid.status == ZanFileIdentity::Status::kError) {
            if (is_critical_legacy) { bundle.scan_ok = false; return bundle; }
            continue;
          }
          std::string raw_prof; bool prof_exists = false;
          if (!ReadRegularFileStrict(file, kMaxLegacyProfileStoreJsonBytes, &raw_prof, &prof_exists)) {
            if (is_critical_legacy) { bundle.scan_ok = false; return bundle; }
            continue;
          }
          if (!prof_exists) continue;
          auto pdict = base::JSONReader::ReadDict(raw_prof, base::JSON_PARSE_RFC);
          if (!pdict || !pdict->FindDict("syncPrefs")) continue;
          SyncPrefs legacy = SyncPrefsFromProfileDict(&*pdict, pid);
          bool matched = false;
          for (auto& obs : bundle.observations) {
            if (install_sync_detail::BucketIdEqualsIgnoreCase(MapProfileDirToSyncSlug(obs.local_profile_dir), pslug)) {
              obs.has_legacy_sync_prefs = true; obs.legacy_sync_prefs = std::move(legacy); matched = true; break;
            }
          }
          if (!matched) bundle.observations.push_back({pid, {}, false, true, std::move(legacy)});
        }
        if (pit.GetError() != base::File::FILE_OK) { bundle.scan_ok = false; return bundle; }
      }
    }
  }
  const std::string req_slug = MapProfileDirToSyncSlug(requesting_profile_dir);
  if (!req_slug.empty()) {
    bool present = false;
    for (const auto& obs : bundle.observations)
      if (install_sync_detail::BucketIdEqualsIgnoreCase(MapProfileDirToSyncSlug(obs.local_profile_dir), req_slug)) { present = true; break; }
    if (!present) bundle.observations.push_back({requesting_profile_dir, {}, false});
  }
  return bundle;
}
void ZanSyncInstallController::HydrateFromGlobalDict(const base::DictValue* global_dict, bool readable) {
  if (!readable || core_.hydrated()) return;
  (void)core_.HydrateFromGlobal(InstallSyncConfigFromDict(global_dict ? global_dict->FindDict("installSync") : nullptr), true);
  NotifyChanged();
}
void ZanSyncInstallController::EnsureInitialized(const base::FilePath& user_data_dir, std::string_view requesting_profile_dir) {
  if (!IsMultiProfileSyncEnabled() || user_data_dir.empty()) return;
  last_user_data_dir_ = user_data_dir;
  const std::string req_dir(requesting_profile_dir);
  if (!req_dir.empty()) last_requesting_profile_dir_ = req_dir;
  if (!core_.hydrated()) {
    if (init_in_flight_) return;
    auto* store = ZanSharedStore::GetInstance();
    if (!store) return;
    init_in_flight_ = true;
    store->ReadState(ZanSharedStore::IsSafeProfileId(req_dir) ? req_dir : "Default",
                     base::BindOnce(&ZanSyncInstallController::OnInitialStoreRead, weak_factory_.GetWeakPtr(), user_data_dir, req_dir));
    return;
  }
  StartDiskScanIfNeeded(user_data_dir, req_dir);
}
void ZanSyncInstallController::OnInitialStoreRead(base::FilePath user_data_dir, std::string requesting_profile_dir, base::DictValue state) {
  init_in_flight_ = false;
  const auto* gs = state.FindString("globalStatus");
  if (!gs || (*gs != "ok" && *gs != "not_found")) return;
  HydrateFromGlobalDict(state.FindDict("global"), true);
  if (core_.hydrated()) StartDiskScanIfNeeded(user_data_dir, requesting_profile_dir);
}
void ZanSyncInstallController::StartDiskScanIfNeeded(const base::FilePath& user_data_dir, const std::string& requesting_profile_dir) {
  if (!core_.hydrated() || scan_in_flight_ || scan_retry_timer_.IsRunning() ||
      core_.scan_state() != ScanCompleteness::kNotStarted ||
      core_.has_pending_scan_commit() || user_data_dir.empty()) return;
  std::vector<std::string> seed{!MapProfileDirToSyncSlug(requesting_profile_dir).empty() ? requesting_profile_dir : "Default"};
  const uint64_t scan_gen = core_.effective_auth_generation();
  const std::optional<uint64_t> scan_id = core_.BeginProfileScan(seed);
  if (!scan_id) return;
  const bool read_legacy_sync_prefs = !core_.config().migrated && !core_.config().explicitly_disabled;
  scan_in_flight_ = true;
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE, base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
      base::BindOnce(&ZanSyncInstallController::ScanInstallDiskBlocking, user_data_dir, requesting_profile_dir, read_legacy_sync_prefs),
      base::BindOnce(&ZanSyncInstallController::OnDiskScanCompleted, weak_factory_.GetWeakPtr(), *scan_id, scan_gen));
}
void ZanSyncInstallController::OnDiskScanCompleted(uint64_t scan_id, uint64_t scan_gen, DiskScanBundle bundle) {
  scan_in_flight_ = false;
  if (!bundle.scan_ok) { core_.CancelProfileScan(scan_id, /*schedule_retry=*/true); return; }
  const uint64_t eff_gen = bundle.helper_snapshot.valid && bundle.helper_snapshot.auth_generation > scan_gen
                               ? bundle.helper_snapshot.auth_generation : scan_gen;
  const InstallDecision d = core_.CompleteProfileScanWithHelper(scan_id, eff_gen, bundle.observations, bundle.helper_snapshot);
  if (d.kind != InstallDecisionKind::kAccept && d.kind != InstallDecisionKind::kDeferWritePending) {
    core_.CancelProfileScan(scan_id, /*schedule_retry=*/true);
  }
}
void ZanSyncInstallController::ScheduleDiskScanRetry(
    const base::FilePath& user_data_dir,
    int64_t delay_ms) {
  if (!IsMultiProfileSyncEnabled() || user_data_dir.empty() || scan_in_flight_ ||
      core_.scan_state() != ScanCompleteness::kNotStarted ||
      core_.has_pending_scan_commit()) {
    return;
  }
  scan_retry_timer_.Start(
      FROM_HERE, base::Milliseconds(delay_ms),
      base::BindOnce(&ZanSyncInstallController::OnDiskScanRetryTimer,
                     weak_factory_.GetWeakPtr(), user_data_dir));
}
void ZanSyncInstallController::OnDiskScanRetryTimer(
    base::FilePath user_data_dir) {
  StartDiskScanIfNeeded(user_data_dir, last_requesting_profile_dir_);
}

void ZanSyncInstallController::RefreshHelperSnapshotAsync(const base::FilePath& user_data_dir, bool force_rerun) {
  if (!IsMultiProfileSyncEnabled() || user_data_dir.empty()) return;
  last_user_data_dir_ = user_data_dir;
  helper_refresh_retry_timer_.Stop();
  if (!core_.BeginHelperRefresh(force_rerun)) return;
  DispatchHelperSnapshotRead(user_data_dir);
}
void ZanSyncInstallController::DispatchHelperSnapshotRead(const base::FilePath& user_data_dir) {
  helper_refresh_retry_timer_.Stop();
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE, base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
      base::BindOnce(&ZanSyncInstallController::ReadHelperInstallStateBlocking, user_data_dir),
      base::BindOnce(&ZanSyncInstallController::OnHelperSnapshotLoaded, weak_factory_.GetWeakPtr(), user_data_dir));
}
void ZanSyncInstallController::OnHelperSnapshotLoaded(base::FilePath user_data_dir, HelperInstallStateSnapshot snap) {
  const HelperRefreshStep step = core_.FinishHelperRefresh(snap);
  if (step.action == HelperRefreshAction::kDispatchNow) DispatchHelperSnapshotRead(user_data_dir);
  else if (step.action == HelperRefreshAction::kScheduleRetry) ScheduleHelperRefreshRetry(user_data_dir, step.retry_delay_ms);
}
void ZanSyncInstallController::ScheduleHelperRefreshRetry(const base::FilePath& user_data_dir, int64_t delay_ms) {
  if (!IsMultiProfileSyncEnabled() || user_data_dir.empty() || core_.helper_refresh_in_flight()) return;
  helper_refresh_retry_timer_.Start(
      FROM_HERE, base::Milliseconds(delay_ms),
      base::BindOnce(&ZanSyncInstallController::OnHelperRefreshRetryTimer, weak_factory_.GetWeakPtr(), user_data_dir));
}
void ZanSyncInstallController::OnHelperRefreshRetryTimer(base::FilePath user_data_dir) {
  RefreshHelperSnapshotAsync(user_data_dir, /*force_rerun=*/false);
}

InstallDecision ZanSyncInstallController::ResolveInstallArgsForCommand(
    const base::FilePath& user_data_dir, std::string_view subcommand,
    std::string_view local_profile_dir, std::string_view observed_profile_email,
    SyncInstallArgs* out_args) {
  InstallDecision d;
  if (out_args) {
    out_args->install_dir.clear();
    out_args->bucket_id.clear();
    out_args->primary_profile_slug.clear();
  }
  if (!IsMultiProfileSyncEnabled()) { d.allow_upload = true; d.reason = "disabled"; return d; }
  const std::string install_dir_utf8 = user_data_dir.AsUTF8Unsafe();
  if (user_data_dir.empty() || install_dir_utf8.empty())
    return {InstallDecisionKind::kRejectInvalidProfile, false, false, false, {}, "missing_install_dir"};
  last_user_data_dir_ = user_data_dir;
  if (subcommand != "sync") {
    if (out_args) {
      out_args->install_dir = install_dir_utf8;
      out_args->primary_profile_slug = core_.config().primary_profile_slug;
    }
    d.allow_upload = true; d.reason = "ok"; return d;
  }
  if (!core_.hydrated())
    return {InstallDecisionKind::kDeferScanIncomplete, false, false, false, {}, "not_hydrated"};
  if (shell_policy_.IsLocalProfilePendingUnlink(local_profile_dir)) {
    return {InstallDecisionKind::kPauseForeignAccount, false, false, false, {},
            "unlinked_remote_delete"};
  }
  d = core_.ResolveOrAssignBucketForProfile(
      local_profile_dir, GenerateSecondaryBucketId(), observed_profile_email);
  if ((d.reason == "generation_pending" || d.reason == "refresh_pending") &&
      !core_.has_pending_writes() && !core_.helper_refresh_in_flight() && !helper_refresh_retry_timer_.IsRunning()) {
    RefreshHelperSnapshotAsync(user_data_dir, /*force_rerun=*/false);
  }
  if (d.kind == InstallDecisionKind::kAccept && d.allow_upload && !d.bucket_id.empty()) {
    if (out_args) {
      out_args->install_dir = install_dir_utf8;
      out_args->bucket_id = d.bucket_id;
      out_args->primary_profile_slug = core_.config().primary_profile_slug;
    }
    if (d.state_mutated) NotifyChanged();
  }
  return d;
}

bool ZanSyncInstallController::ShouldBlockUpload(
    std::string_view local_profile_dir, std::string_view observed_profile_email) const {
  return IsMultiProfileSyncEnabled() &&
         (shell_policy_.IsLocalProfilePendingUnlink(local_profile_dir) ||
          core_.ShouldBlockUpload(local_profile_dir, observed_profile_email));
}

bool ZanSyncInstallController::IsLocalProfilePendingUnlink(
    std::string_view local_profile_dir) const {
  return IsMultiProfileSyncEnabled() &&
         shell_policy_.IsLocalProfilePendingUnlink(local_profile_dir);
}

void ZanSyncInstallController::ConfirmForeignAccount(std::string_view local_profile_dir,
                                                     PersistCallback callback) {
  auto shared_cb = std::make_shared<PersistCallback>(std::move(callback));
  const InstallDecision d = core_.ConfirmForeignAccount(
      local_profile_dir, core_.config().auth_generation,
      [shared_cb](bool ok, std::string err) {
        if (shared_cb && *shared_cb) std::move(*shared_cb).Run(ok, std::move(err));
      });
  if (d.state_mutated) NotifyChanged();
}

InstallDecision ZanSyncInstallController::CancelForeignAccount(std::string_view local_profile_dir) {
  return core_.CancelForeignAccount(local_profile_dir);
}

SyncPrefs ZanSyncInstallController::EffectiveSyncPrefs(std::string_view local_profile_dir) const {
  return core_.EffectiveSyncPrefs(local_profile_dir);
}

void ZanSyncInstallController::SetFeatureEnabled(bool enabled, PersistCallback callback) {
  auto shared_cb = std::make_shared<PersistCallback>(std::move(callback));
  const InstallDecision d = core_.SetFeatureEnabled(enabled, [shared_cb](bool ok, std::string err) {
    if (shared_cb && *shared_cb) std::move(*shared_cb).Run(ok, std::move(err));
  });
  if (d.state_mutated) NotifyChanged();
}

void ZanSyncInstallController::SetScope(std::string_view scope, bool enabled, PersistCallback callback) {
  auto shared_cb = std::make_shared<PersistCallback>(std::move(callback));
  const InstallDecision d = core_.SetScope(scope, enabled, [shared_cb](bool ok, std::string err) {
    if (shared_cb && *shared_cb) std::move(*shared_cb).Run(ok, std::move(err));
  });
  if (d.state_mutated) NotifyChanged();
}

void ZanSyncInstallController::SetSyncEnabled(bool enabled, uint64_t expected_auth_gen,
                                              PersistCallback callback,
                                              std::string_view account_email) {
  auto shared_cb = std::make_shared<PersistCallback>(std::move(callback));
  const InstallDecision d = core_.SetSyncEnabled(
      enabled, expected_auth_gen,
      [shared_cb](bool ok, std::string err) {
        if (shared_cb && *shared_cb) std::move(*shared_cb).Run(ok, std::move(err));
      },
      account_email);
  if (d.state_mutated) NotifyChanged();
}

void ZanSyncInstallController::SignOutBrowserWide(
    PersistCallback callback, std::optional<uint64_t> min_target_gen) {
  auto shared_cb = std::make_shared<PersistCallback>(std::move(callback));
  const BrowserWideSignOutPlan plan = core_.SignOutBrowserWide(
      [shared_cb](bool ok, std::string err) {
        if (shared_cb && *shared_cb) std::move(*shared_cb).Run(ok, std::move(err));
      },
      min_target_gen);
  const ProfileShellActions signout_actions =
      shell_policy_.OnSyncSignedOut(plan.new_auth_generation);
  shell_retry_timer_.Stop();
  ApplyProfileShellActions(signout_actions);
  NotifyChanged();
}

void ZanSyncInstallController::OnProfileManagerDestroying() {
  shell_policy_.OnBrowserShutdown();
  shell_retry_timer_.Stop();
  profile_manager_observation_.Reset();
}

void ZanSyncInstallController::EnsureProfileManagerObserved() {
  if (profile_manager_observation_.IsObserving() || !g_browser_process ||
      g_browser_process->IsShuttingDown()) {
    return;
  }
  if (ProfileManager* pm = g_browser_process->profile_manager()) {
    profile_manager_observation_.Observe(pm);
  }
}

void ZanSyncInstallController::OnRemoteProfileIndexObserved(
    const RemoteProfileIndexSnapshot& index,
    int64_t now_ms) {
  if (!IsMultiProfileSyncEnabled() || !core_.hydrated() ||
      shell_policy_.shutting_down()) {
    return;
  }
  if (!g_browser_process || g_browser_process->IsShuttingDown()) {
    OnProfileManagerDestroying();
    return;
  }
  if (core_.has_uncommitted_high_water_generation()) {
    return;
  }
  EnsureProfileManagerObserved();
  const InstallSyncConfig& cfg = core_.config();
  const bool sync_active =
      cfg.feature_enabled && cfg.enabled && !cfg.explicitly_disabled;
  ApplyProfileShellActions(
      shell_policy_.OnCatalogObserved(index, cfg, sync_active, now_ms));
}

void ZanSyncInstallController::ApplyProfileShellActions(
    const ProfileShellActions& actions) {
  // PDR-016 hard redline: remote deletion is strictly unlink-only; never invoke
  // Chrome local profile deletion APIs.
  bool unlinked_any = false;
  for (const RollbackBindingRequest& r : actions.rollback_bindings) {
    RollbackStaleProfileShellBinding(r);
  }
  for (const UnlinkBindingRequest& u : actions.unlink_bindings) {
    UnlinkRemoteDeletedProfileBinding(u);
    unlinked_any = true;
  }
  for (const CreateShellRequest& c : actions.create_shells) {
    LaunchCreateProfileShell(c);
  }
  for (const PersistBindingRequest& b : actions.persist_bindings) {
    PersistProfileShellBinding(b);
  }
  if (actions.next_retry_delay_ms.has_value()) {
    ScheduleShellRetryTimer(*actions.next_retry_delay_ms);
  } else if (shell_policy_.tasks().empty() &&
             shell_policy_.pending_unlinks().empty()) {
    shell_retry_timer_.Stop();
  }
  if (unlinked_any || !actions.released_space_ids.empty()) {
    NotifyChanged();
  }
}

void ZanSyncInstallController::LaunchCreateProfileShell(
    const CreateShellRequest& req) {
  if (shell_policy_.shutting_down() || !g_browser_process ||
      g_browser_process->IsShuttingDown()) {
    OnProfileManagerDestroying();
    return;
  }
  ProfileManager* pm = g_browser_process->profile_manager();
  if (!pm || !profiles::IsProfileCreationAllowed()) {
    OnCreateProfileShellDone(req.sync_profile_id, req.auth_generation,
                             req.attempt_token, nullptr);
    return;
  }
  EnsureProfileManagerObserved();
  std::u16string name16 = base::UTF8ToUTF16(req.display_name);
  base::TrimWhitespace(name16, base::TRIM_ALL, &name16);
  if (name16.empty()) name16 = u"Profile";
  ProfileManager::CreateMultiProfileAsync(
      name16, profiles::GetPlaceholderAvatarIndex(), /*is_hidden=*/false,
      base::BindOnce(&ZanSyncInstallController::OnCreateProfileShellDone,
                     weak_factory_.GetWeakPtr(), req.sync_profile_id,
                     req.auth_generation, req.attempt_token));
}

void ZanSyncInstallController::OnCreateProfileShellDone(
    std::string sync_profile_id,
    uint64_t auth_generation,
    uint64_t attempt_token,
    Profile* created) {
  if (shell_policy_.shutting_down() || !g_browser_process ||
      g_browser_process->IsShuttingDown()) {
    OnProfileManagerDestroying();
    return;
  }
  const bool ok = created != nullptr && !created->ShutdownStarted();
  const std::string local_dir =
      ok ? created->GetPath().BaseName().AsUTF8Unsafe() : std::string();
  const int64_t now_ms = base::Time::Now().InMillisecondsSinceUnixEpoch();
  ApplyProfileShellActions(shell_policy_.OnShellCreateFinished(
      sync_profile_id, auth_generation, attempt_token, ok, local_dir, now_ms));
}

void ZanSyncInstallController::PersistProfileShellBinding(
    const PersistBindingRequest& req) {
  if (shell_policy_.shutting_down() || !g_browser_process ||
      g_browser_process->IsShuttingDown()) {
    OnProfileManagerDestroying();
    return;
  }
  auto committed = std::make_shared<bool>(false);
  core_.EnqueueConfigCommit(
      [this, req, committed](InstallSyncConfig& cand) -> bool {
        if (!g_browser_process || g_browser_process->IsShuttingDown()) {
          *committed = false;
          return false;
        }
        return ApplyPersistBindingMutation(
            cand, req, shell_policy_, core_.has_uncommitted_high_water_generation(),
            committed.get());
      },
      [weak = weak_factory_.GetWeakPtr(), pid = req.sync_profile_id,
       gen = req.auth_generation, tok = req.attempt_token,
       committed](bool ok, std::string /*err*/) {
        if (!weak) return;
        weak->OnPersistProfileShellBindingDone(pid, gen, tok,
                                               ok && *committed);
      });
}

void ZanSyncInstallController::RollbackStaleProfileShellBinding(
    const RollbackBindingRequest& req) {
  if (shell_policy_.shutting_down() || !g_browser_process ||
      g_browser_process->IsShuttingDown()) {
    return;
  }
  core_.EnqueueConfigCommit(
      [req](InstallSyncConfig& cand) -> bool {
        return ApplyRollbackStaleBindingMutation(cand, req);
      });
}

void ZanSyncInstallController::UnlinkRemoteDeletedProfileBinding(
    const UnlinkBindingRequest& req) {
  if (shell_policy_.shutting_down() || !g_browser_process ||
      g_browser_process->IsShuttingDown()) {
    OnProfileManagerDestroying();
    return;
  }
  (void)core_.UnlinkRemoteDeletedBucket(
      req.bucket_id, req.auth_generation,
      [weak = weak_factory_.GetWeakPtr(), bid = req.bucket_id,
       gen = req.auth_generation, tok = req.attempt_token](
          bool ok, std::string /*err*/) {
        if (!weak) return;
        weak->OnUnlinkProfileBindingDone(bid, gen, tok, ok);
      });
}

void ZanSyncInstallController::OnPersistProfileShellBindingDone(
    std::string sync_profile_id,
    uint64_t auth_generation,
    uint64_t attempt_token,
    bool ok) {
  if (shell_policy_.shutting_down() || !g_browser_process ||
      g_browser_process->IsShuttingDown()) {
    OnProfileManagerDestroying();
    return;
  }
  const int64_t now_ms = base::Time::Now().InMillisecondsSinceUnixEpoch();
  ApplyProfileShellActions(shell_policy_.OnBindingPersisted(
      sync_profile_id, auth_generation, attempt_token, ok, now_ms));
  if (ok) NotifyChanged();
}

void ZanSyncInstallController::OnUnlinkProfileBindingDone(
    std::string bucket_id,
    uint64_t auth_generation,
    uint64_t attempt_token,
    bool ok) {
  if (shell_policy_.shutting_down() || !g_browser_process ||
      g_browser_process->IsShuttingDown()) {
    OnProfileManagerDestroying();
    return;
  }
  const int64_t now_ms = base::Time::Now().InMillisecondsSinceUnixEpoch();
  ApplyProfileShellActions(shell_policy_.OnUnlinkPersisted(
      bucket_id, auth_generation, attempt_token, ok, now_ms));
}

void ZanSyncInstallController::ScheduleShellRetryTimer(int64_t delay_ms) {
  if (shell_policy_.shutting_down() || !IsMultiProfileSyncEnabled()) return;
  const int64_t safe_delay = delay_ms > 0 ? delay_ms : 0;
  shell_retry_timer_.Start(
      FROM_HERE, base::Milliseconds(safe_delay),
      base::BindOnce(&ZanSyncInstallController::OnShellRetryTimerFired,
                     weak_factory_.GetWeakPtr()));
}

void ZanSyncInstallController::OnShellRetryTimerFired() {
  if (shell_policy_.shutting_down() || !IsMultiProfileSyncEnabled()) return;
  if (!g_browser_process || g_browser_process->IsShuttingDown()) {
    OnProfileManagerDestroying();
    return;
  }
  if (core_.has_uncommitted_high_water_generation()) return;
  const InstallSyncConfig& cfg = core_.config();
  const bool sync_active =
      cfg.feature_enabled && cfg.enabled && !cfg.explicitly_disabled;
  const int64_t now_ms = base::Time::Now().InMillisecondsSinceUnixEpoch();
  ApplyProfileShellActions(
      shell_policy_.OnRetryTimerFired(cfg, sync_active, now_ms));
}

void ZanSyncInstallController::PersistInstallConfig(
    const InstallSyncConfig& candidate, InstallSyncControllerCore::PersistDoneCallback done) {
  if (shell_policy_.shutting_down() || !g_browser_process ||
      g_browser_process->IsShuttingDown()) {
    if (done) done(false, "shutting_down");
    return;
  }
  if (!core_.hydrated()) { if (done) done(false, "not_hydrated"); return; }
  auto* store = ZanSharedStore::GetInstance();
  if (!store) { if (done) done(false, "sync_store_unavailable"); return; }
  base::DictValue patch;
  patch.Set("installSync", InstallSyncConfigToDict(candidate));
  auto shared_done = std::make_shared<InstallSyncControllerCore::PersistDoneCallback>(std::move(done));
  store->WriteGlobal(
      std::move(patch), kSyncStoreOriginId,
      base::BindOnce(
          [](base::WeakPtr<ZanSyncInstallController> self,
             std::shared_ptr<InstallSyncControllerCore::PersistDoneCallback> cb,
             bool ok, uint64_t, std::string error, base::DictValue) {
            if (!cb || !*cb) return;
            if (!self || self->shell_policy_.shutting_down() ||
                !g_browser_process || g_browser_process->IsShuttingDown()) {
              (*cb)(false, "shutting_down");
              return;
            }
            (*cb)(ok, std::move(error));
          },
          weak_factory_.GetWeakPtr(), std::move(shared_done)));
}

void ZanSyncInstallController::NotifyChanged() {
  const InstallSyncConfig& cfg = core_.config();
  if (!cfg.feature_enabled || !cfg.enabled || cfg.explicitly_disabled) {
    const ProfileShellActions signout_actions =
        shell_policy_.OnSyncSignedOut(core_.effective_auth_generation());
    shell_retry_timer_.Stop();
    for (const RollbackBindingRequest& r : signout_actions.rollback_bindings) {
      RollbackStaleProfileShellBinding(r);
    }
  }
  change_callbacks_.Notify();
}

}  // namespace zan
