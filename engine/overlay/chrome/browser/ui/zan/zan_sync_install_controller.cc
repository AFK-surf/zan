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
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/ui/zan/zan_shared_store.h"
#include "chrome/browser/ui/zan/zan_sync_bridge.h"
#include "chrome/browser/ui/zan/zan_sync_coordinator.h"
#include "chrome/browser/ui/zan/zan_updater_bridge.h"

namespace zan {

namespace {

bool IsBrowserShuttingDown() {
  return !g_browser_process || g_browser_process->IsShuttingDown();
}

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
  core_.SetUnlinkHelperFn([this](const std::string& slug, const std::string& bid,
                                 const std::string& email, InstallSyncControllerCore::PersistDoneCallback done) {
    RunHelperUnlinkProfile(slug, bid, email, std::move(done));
  });
  core_.SetMoveSpaceHelperFn([this](uint64_t /*move_id*/, uint64_t /*auth_gen*/,
                                    const std::string& slug, const SyncMoveSpaceArgs& move_args,
                                    const std::string& email, std::shared_ptr<std::atomic<bool>> cancel_flag,
                                    InstallSyncControllerCore::MoveSpaceDoneCallback done) {
    RunHelperMoveSpace(slug, move_args, email, std::move(cancel_flag), std::move(done));
  });
  core_.SetMoveSpaceRetryCallback([this](int64_t delay_ms) { ScheduleSpaceMoveRetry(delay_ms); });
  core_.SetMoveSpaceCompletedCallback([this](const std::string& from_dir, const std::string& to_dir) {
    OnSpaceMoveCompleted(from_dir, to_dir);
  });
  core_.SetMoveSpaceStateChangedCallback([this]() { NotifyChanged(); });
  core_.SetMoveSpaceClearedCallback([this]() { space_move_retry_timer_.Stop(); NotifyChanged(); });
  core_.SetCreateLocalProfileFn([this](const MissingLocalProfilePlanItem& item, const std::string& email, uint64_t gen,
                                       std::function<void(bool, std::string, std::string)> done) {
    CreateLocalProfileForSync(item, email, gen, std::move(done));
  });
  core_.SetNowMsFn([]() { return (base::TimeTicks::Now() - base::TimeTicks()).InMilliseconds(); });
  core_.SetProfileProvisionRetryCallback([this](int64_t delay_ms) { ScheduleProfileProvisionRetry(delay_ms); });
  core_.SetProvisionedProfileBoundCallback([this](const std::string& dir, const std::string& bid) { OnProvisionedProfileBound(dir, bid); });
  core_.SetQueueDrainedCallback([this]() {
    core_.PumpMissingLocalProfiles();
    (void)core_.PumpSpaceMoves();
    SyncPendingSwitchViewFromCommitted();
    PumpPendingAuthReconcile();
    NotifyChanged();
  });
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
      const std::string ue = bd->FindString("unlinkedAccountEmail") ? ValidateExpectedSyncEmail(*bd->FindString("unlinkedAccountEmail")) : std::string();
      const bool hp = bd->FindBool("helperUnlinkPending").value_or(false);
      if (!ue.empty() || hp) cfg.remote_unlinks.push_back({*bid, ue, hp});
      cfg.bucket_bindings.push_back(std::move(b));
    }
  }
  if (const base::ListValue* rlist = d->FindList("remoteUnlinks")) {
    for (const base::Value& item : *rlist) {
      const base::DictValue* rd = item.GetIfDict();
      if (!rd) continue;
      const auto* bid = rd->FindString("bucketId");
      if (!bid || !IsValidSyncBucketArg(*bid)) continue;
      const std::string ae = rd->FindString("accountEmail") ? ValidateExpectedSyncEmail(*rd->FindString("accountEmail")) : std::string();
      const bool hp = rd->FindBool("helperUnlinkPending").value_or(false);
      bool dup = false;
      for (auto& ex : cfg.remote_unlinks)
        if (install_sync_detail::BucketIdEqualsIgnoreCase(ex.bucket_id, *bid) && SyncEmailsEqualIgnoreCase(ex.account_email, ae)) {
          ex.helper_unlink_pending = ex.helper_unlink_pending || hp; dup = true; break;
        }
      if (!dup) cfg.remote_unlinks.push_back({*bid, ae, hp});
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
  if (!cfg.remote_unlinks.empty()) {
    base::ListValue rlist;
    for (const auto& ur : cfg.remote_unlinks) {
      base::DictValue rd;
      rd.Set("bucketId", ur.bucket_id);
      if (!ur.account_email.empty()) rd.Set("accountEmail", ur.account_email);
      if (ur.helper_unlink_pending) rd.Set("helperUnlinkPending", true);
      rlist.Append(std::move(rd));
    }
    d.Set("remoteUnlinks", std::move(rlist));
  }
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
  snap.has_pending_auth = (root->FindDict("pending_auth") != nullptr);
  snap.auth_generation = ReadNonNegativeUint64(*root, "auth_generation");
  if (const base::DictValue* sw = root->FindDict("staged_switch")) {
    const std::string fe = sw->FindString("from_email") ? ValidateExpectedSyncEmail(*sw->FindString("from_email")) : std::string();
    const std::string te = sw->FindString("to_email") ? ValidateExpectedSyncEmail(*sw->FindString("to_email")) : std::string();
    const uint64_t eg = ReadNonNegativeUint64(*sw, "expected_generation");
    if (!fe.empty() && !te.empty() && !SyncEmailsEqualIgnoreCase(fe, te)) {
      snap.has_staged_switch = true;
      snap.staged_from_email = fe;
      snap.staged_to_email = te;
      snap.staged_expected_generation = eg;
    }
  }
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
  if (step.action == HelperRefreshAction::kDispatchNow) {
    DispatchHelperSnapshotRead(user_data_dir);
  } else if (step.action == HelperRefreshAction::kScheduleRetry) {
    if (core_.has_pending_auth_on_disk()) ScheduleReconcileRetry(step.retry_delay_ms);
    else ScheduleHelperRefreshRetry(user_data_dir, step.retry_delay_ms);
  } else {
    PumpPendingAuthReconcile();
  }
  SyncPendingSwitchViewFromCommitted();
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
  return IsMultiProfileSyncEnabled() && core_.ShouldBlockUpload(local_profile_dir, observed_profile_email);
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
  (void)core_.SignOutBrowserWide(
      [shared_cb](bool ok, std::string err) {
        if (shared_cb && *shared_cb) std::move(*shared_cb).Run(ok, std::move(err));
      },
      min_target_gen);
  NotifyChanged();
}

void ZanSyncInstallController::ObserveInboxProfileIndex(
    const base::FilePath& user_data_dir, const InboxProfileIndexDoc& index,
    uint64_t observed_auth_gen, std::string_view account_email) {
  if (!IsMultiProfileSyncEnabled() || IsBrowserShuttingDown()) return;
  if (!user_data_dir.empty()) last_user_data_dir_ = user_data_dir;
  if (core_.ObserveProfileIndex(index, observed_auth_gen, account_email).state_mutated) NotifyChanged();
}

bool ZanSyncInstallController::CanApplySyncInboxResult(
    std::string_view local_profile_dir, uint64_t op_auth_generation,
    const InboxProfileIndexDoc* observed_index) const {
  return !IsMultiProfileSyncEnabled() ||
         (!IsBrowserShuttingDown() && core_.CanApplySyncInboxResult(local_profile_dir, op_auth_generation, observed_index));
}

bool ZanSyncInstallController::ShouldHoldRemoteSpace(
    std::string_view local_profile_dir, std::string_view space_id,
    const InboxProfileIndexDoc* observed_index) const {
  if (!IsMultiProfileSyncEnabled()) return false;
  if (IsBrowserShuttingDown()) return true;
  return core_.ShouldHoldRemoteSpace(local_profile_dir, space_id, observed_index);
}

bool ZanSyncInstallController::ShouldFilterRemoteSpacePatchEntry(
    std::string_view local_profile_dir, std::string_view space_id,
    bool is_tombstone, const InboxProfileIndexDoc* observed_index) const {
  if (!IsMultiProfileSyncEnabled()) return false;
  if (is_tombstone || space_id.empty()) return false;
  if (IsBrowserShuttingDown()) return true;
  return core_.ShouldFilterRemoteSpacePatchEntry(local_profile_dir, space_id, false, observed_index);
}

std::map<std::string, int64_t> ZanSyncInstallController::CollectAuthoritativelyOwnedSpaces(
    std::string_view local_profile_dir, const InboxProfileIndexDoc* observed_index) const {
  if (!IsMultiProfileSyncEnabled() || IsBrowserShuttingDown()) return {};
  return core_.CollectAuthoritativelyOwnedSpaces(local_profile_dir, observed_index);
}

void ZanSyncInstallController::OnSpaceMovedAcrossProfiles(
    const base::FilePath& user_data_dir,
    std::string_view space_id,
    std::string_view from_local_profile_dir,
    std::string_view to_local_profile_dir) {
  if (!IsMultiProfileSyncEnabled() || IsBrowserShuttingDown() || user_data_dir.empty()) return;
  last_user_data_dir_ = user_data_dir;
  if (core_.QueueSpaceMove(space_id, from_local_profile_dir, to_local_profile_dir)) {
    NotifyChanged();
  }
}

void ZanSyncInstallController::PumpDueSpaceMovesIfAny() {
  if (!IsMultiProfileSyncEnabled() || IsBrowserShuttingDown()) return;
  if (core_.PumpSpaceMoves()) NotifyChanged();
}

void ZanSyncInstallController::CreateLocalProfileForSync(
    const MissingLocalProfilePlanItem& item, const std::string& /*account_email*/, uint64_t /*auth_generation*/,
    std::function<void(bool ok, std::string local_profile_dir, std::string error)> done) {
  if (IsBrowserShuttingDown()) { core_.MarkShuttingDown(); if (done) done(false, {}, "shutting_down"); return; }
  ProfileManager* pm = g_browser_process ? g_browser_process->profile_manager() : nullptr;
  if (!pm) { if (done) done(false, {}, "profile_manager_unavailable"); return; }
  const std::u16string name16 = base::UTF8ToUTF16(item.display_name.empty() ? item.bucket_id : item.display_name);
  auto shared_done = std::make_shared<std::function<void(bool, std::string, std::string)>>(std::move(done));
  ProfileManager::CreateMultiProfileAsync(
      name16, profiles::GetPlaceholderAvatarIndex(), /*is_hidden=*/false,
      base::BindOnce(
          [](base::WeakPtr<ZanSyncInstallController> self,
             std::shared_ptr<std::function<void(bool, std::string, std::string)>> cb, Profile* created) {
            if (!self || IsBrowserShuttingDown()) {
              if (self) self->core_.MarkShuttingDown();
              if (cb && *cb) (*cb)(false, {}, "shutting_down");
              return;
            }
            if (!created) { if (cb && *cb) (*cb)(false, {}, "create_profile_failed"); return; }
            const std::string local_dir = created->GetBaseName().AsUTF8Unsafe();
            if (cb && *cb) (*cb)(!local_dir.empty(), local_dir, local_dir.empty() ? "invalid_profile_dir" : std::string());
          },
          weak_factory_.GetWeakPtr(), std::move(shared_done)));
}

void ZanSyncInstallController::ScheduleProfileProvisionRetry(int64_t delay_ms) {
  if (IsBrowserShuttingDown()) return;
  const base::TimeDelta d = base::Milliseconds(delay_ms > 0 ? delay_ms : 1000);
  if (profile_provision_retry_timer_.IsRunning() &&
      d >= (profile_provision_retry_timer_.desired_run_time() - base::TimeTicks::Now())) return;
  profile_provision_retry_timer_.Start(
      FROM_HERE, d,
      base::BindOnce(&ZanSyncInstallController::OnProfileProvisionRetryTimer, weak_factory_.GetWeakPtr()));
}

void ZanSyncInstallController::OnProfileProvisionRetryTimer() {
  if (IsBrowserShuttingDown()) { core_.MarkShuttingDown(); return; }
  core_.PumpMissingLocalProfiles();
}

void ZanSyncInstallController::OnProvisionedProfileBound(
    const std::string& local_profile_dir, const std::string& /*bucket_id*/) {
  if (IsBrowserShuttingDown() || last_user_data_dir_.empty()) return;
  ProfileManager* pm = g_browser_process ? g_browser_process->profile_manager() : nullptr;
  if (!pm) return;
  if (Profile* p = pm->GetProfileByPath(last_user_data_dir_.Append(base::FilePath::FromUTF8Unsafe(local_profile_dir)))) {
    (void)ZanSyncCoordinator::ForProfile(p);
  }
  NotifyChanged();
}

void ZanSyncInstallController::RunHelperUnlinkProfile(
    const std::string& profile_slug, const std::string& bucket_id,
    const std::string& account_email, InstallSyncControllerCore::PersistDoneCallback done) {
  if (IsBrowserShuttingDown()) { core_.MarkShuttingDown(); if (done) done(false, "shutting_down"); return; }
  if (last_user_data_dir_.empty()) { if (done) done(false, "missing_install_dir"); return; }
  SyncInstallArgs args{last_user_data_dir_.AsUTF8Unsafe(), bucket_id, core_.config().primary_profile_slug};
  auto shared_done = std::make_shared<InstallSyncControllerCore::PersistDoneCallback>(std::move(done));
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE, base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
      base::BindOnce([](base::FilePath udd, base::FilePath exe, std::string slug, std::string email, SyncInstallArgs a) {
        return RunSyncCommandBlocking("unlink-profile", udd, exe, slug, {}, false, base::TimeDelta(), false, email, nullptr, {}, false, a);
      }, last_user_data_dir_, GetZanExecutableDir(), profile_slug, account_email, std::move(args)),
      base::BindOnce(
          [](base::WeakPtr<ZanSyncInstallController> self,
             std::shared_ptr<InstallSyncControllerCore::PersistDoneCallback> cb, SyncStatusInfo st) {
            if (!self || IsBrowserShuttingDown()) {
              if (self) self->core_.MarkShuttingDown();
              if (cb && *cb) (*cb)(false, "shutting_down");
              return;
            }
            const bool ok = (st.state == "ok");
            if (cb && *cb) (*cb)(ok, ok ? std::string() : st.message);
          },
          weak_factory_.GetWeakPtr(), std::move(shared_done)));
}

void ZanSyncInstallController::RunHelperMoveSpace(
    const std::string& profile_slug,
    const SyncMoveSpaceArgs& move_args,
    const std::string& account_email,
    std::shared_ptr<std::atomic<bool>> cancel_flag,
    InstallSyncControllerCore::MoveSpaceDoneCallback done) {
  if (IsBrowserShuttingDown()) { core_.MarkShuttingDown(); if (done) done(false, "shutting_down", 0); return; }
  if (last_user_data_dir_.empty()) { if (done) done(false, "missing_install_dir", 0); return; }
  SyncInstallArgs install_args{last_user_data_dir_.AsUTF8Unsafe(), {}, core_.config().primary_profile_slug, {}};
  auto shared_done = std::make_shared<InstallSyncControllerCore::MoveSpaceDoneCallback>(std::move(done));
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE, base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
      base::BindOnce([](base::FilePath udd, base::FilePath exe, std::string slug, std::string email,
                        std::shared_ptr<std::atomic<bool>> cancel,
                        SyncInstallArgs ia, SyncMoveSpaceArgs ma) {
        return RunSyncCommandBlocking("move-space", udd, exe, slug, {}, false, base::TimeDelta(), false,
                                      email, std::move(cancel), {}, false, ia, ma);
      }, last_user_data_dir_, GetZanExecutableDir(), profile_slug, account_email,
         std::move(cancel_flag), std::move(install_args), move_args),
      base::BindOnce(
          [](base::WeakPtr<ZanSyncInstallController> self,
             std::shared_ptr<InstallSyncControllerCore::MoveSpaceDoneCallback> cb, SyncStatusInfo st) {
            if (!self || IsBrowserShuttingDown()) {
              if (self) self->core_.MarkShuttingDown();
              if (cb && *cb) (*cb)(false, "shutting_down", 0);
              return;
            }
            const bool ok = (st.state == "ok");
            if (cb && *cb) (*cb)(ok, ok ? std::string() : st.message, ok ? st.move_owner_updated_at_ms : 0);
          },
          weak_factory_.GetWeakPtr(), std::move(shared_done)));
}

void ZanSyncInstallController::ScheduleSpaceMoveRetry(int64_t delay_ms) {
  if (IsBrowserShuttingDown()) return;
  const base::TimeDelta d = base::Milliseconds(delay_ms > 0 ? delay_ms : 1000);
  if (space_move_retry_timer_.IsRunning() &&
      d >= (space_move_retry_timer_.desired_run_time() - base::TimeTicks::Now())) return;
  space_move_retry_timer_.Start(
      FROM_HERE, d,
      base::BindOnce(&ZanSyncInstallController::OnSpaceMoveRetryTimer, weak_factory_.GetWeakPtr()));
}

void ZanSyncInstallController::OnSpaceMoveRetryTimer() {
  if (IsBrowserShuttingDown()) { core_.MarkShuttingDown(); return; }
  if (core_.PumpSpaceMoves()) NotifyChanged();
}

void ZanSyncInstallController::OnSpaceMoveCompleted(
    const std::string& from_local_profile_dir,
    const std::string& to_local_profile_dir) {
  NotifyChanged();
  if (IsBrowserShuttingDown() || last_user_data_dir_.empty()) return;
  ProfileManager* pm = g_browser_process ? g_browser_process->profile_manager() : nullptr;
  if (!pm) return;
  for (const std::string& dir : {from_local_profile_dir, to_local_profile_dir}) {
    if (dir.empty()) continue;
    if (Profile* p = pm->GetProfileByPath(
            last_user_data_dir_.Append(base::FilePath::FromUTF8Unsafe(dir)))) {
      if (ZanSyncCoordinator* coord = ZanSyncCoordinator::ForProfile(p)) {
        coord->RequestMoveSpaceRefresh();
      }
    }
  }
}

void ZanSyncInstallController::PersistInstallConfig(
    const InstallSyncConfig& candidate, InstallSyncControllerCore::PersistDoneCallback done) {
  if (IsBrowserShuttingDown()) { core_.MarkShuttingDown(); if (done) done(false, "shutting_down"); return; }
  if (!core_.hydrated()) { if (done) done(false, "not_hydrated"); return; }
  auto* store = ZanSharedStore::GetInstance();
  if (!store) { if (done) done(false, "sync_store_unavailable"); return; }
  base::DictValue patch;
  patch.Set("installSync", InstallSyncConfigToDict(candidate));
  auto shared_done = std::make_shared<InstallSyncControllerCore::PersistDoneCallback>(std::move(done));
  store->WriteGlobal(
      std::move(patch), kSyncStoreOriginId,
      base::BindOnce(
          [](std::shared_ptr<InstallSyncControllerCore::PersistDoneCallback> cb,
             bool ok, uint64_t, std::string error, base::DictValue) {
            if (cb && *cb) (*cb)(ok, std::move(error));
          },
          std::move(shared_done)));
}

void ZanSyncInstallController::NotifyChanged() { change_callbacks_.Notify(); }

void ZanSyncInstallController::SyncPendingSwitchViewFromCommitted() {
  const InstallSyncConfig& cfg = core_.config();
  const HelperInstallStateSnapshot& snap = core_.committed_helper_snapshot();
  const PendingSwitchViewAction act = ResolvePendingSwitchViewAction(
      cfg.feature_enabled, cfg.enabled, cfg.auth_generation, cfg.account_email, snap,
      pending_switch_view_ ? std::string_view(pending_switch_view_->kind) : std::string_view(),
      pending_switch_view_ ? std::string_view(pending_switch_view_->from_email) : std::string_view(),
      pending_switch_view_ ? std::string_view(pending_switch_view_->to_email) : std::string_view(),
      pending_switch_view_ ? pending_switch_view_->expected_generation : 0);
  if (act == PendingSwitchViewAction::kClear) {
    if (pending_switch_view_.has_value()) {
      pending_switch_view_.reset();
      NotifyChanged();
    }
  } else if (act == PendingSwitchViewAction::kShowAccount) {
    PendingSwitchView v;
    v.kind = "account";
    v.from_email = snap.staged_from_email;
    v.to_email = snap.staged_to_email;
    v.probe = "checking";
    v.expected_generation = snap.staged_expected_generation;
    pending_switch_view_ = std::move(v);
    NotifyChanged();
    if (!core_.has_in_flight_switch_op() && !last_user_data_dir_.empty()) {
      RetryAccountProbe(last_user_data_dir_);
    }
  }
}

void ZanSyncInstallController::PumpPendingAuthReconcile() {
  if (!IsMultiProfileSyncEnabled() || IsBrowserShuttingDown() ||
      last_user_data_dir_.empty() || reconcile_retry_timer_.IsRunning() ||
      !core_.NeedsPendingAuthReconcile()) {
    return;
  }
  std::string err;
  auto op = core_.BeginSwitchOp(SwitchOpKind::kReconcile, {}, {},
                                core_.config().primary_profile_slug.empty()
                                    ? std::string("Default")
                                    : core_.config().primary_profile_slug,
                                {}, 0, &err);
  if (!op) return;
  RunSwitchHelperOp(std::move(*op), "reconcile", false, {}, {}, {});
}

void ZanSyncInstallController::ScheduleReconcileRetry(int64_t delay_ms) {
  if (IsBrowserShuttingDown()) return;
  const base::TimeDelta d = base::Milliseconds(delay_ms > 0 ? delay_ms : 1000);
  reconcile_retry_timer_.Start(
      FROM_HERE, d,
      base::BindOnce(&ZanSyncInstallController::OnReconcileRetryTimer, weak_factory_.GetWeakPtr()));
}

void ZanSyncInstallController::OnReconcileRetryTimer() {
  if (IsBrowserShuttingDown()) { core_.MarkShuttingDown(); return; }
  PumpPendingAuthReconcile();
}

void ZanSyncInstallController::OnStagedAccountSwitchDetected(
    const base::FilePath& user_data_dir,
    std::string_view from_email,
    std::string_view to_email,
    uint64_t expected_generation) {
  if (!IsMultiProfileSyncEnabled() || IsBrowserShuttingDown() || user_data_dir.empty()) return;
  last_user_data_dir_ = user_data_dir;
  const std::string fe = ValidateExpectedSyncEmail(from_email);
  const std::string te = ValidateExpectedSyncEmail(to_email);
  if (fe.empty() || te.empty() || SyncEmailsEqualIgnoreCase(fe, te)) return;
  pending_switch_view_ = PendingSwitchView{"account", fe, te, {}, {}, "checking", 0, false, expected_generation};
  NotifyChanged();
  RetryAccountProbe(user_data_dir);
}

void ZanSyncInstallController::RetryAccountProbe(
    const base::FilePath& user_data_dir, PersistCallback callback) {
  auto reply_err = [&](std::string e) { if (callback) std::move(callback).Run(false, std::move(e)); };
  if (!IsMultiProfileSyncEnabled() || IsBrowserShuttingDown() || user_data_dir.empty()) return reply_err("sync_unavailable");
  last_user_data_dir_ = user_data_dir;
  if (!pending_switch_view_ || pending_switch_view_->kind != "account") return reply_err("no_pending_account_switch");
  const std::string pdir = core_.config().primary_profile_slug.empty() ? std::string("Default") : core_.config().primary_profile_slug;
  std::string err;
  auto op = core_.BeginSwitchOp(SwitchOpKind::kProbeAccount, pending_switch_view_->from_email,
                                pending_switch_view_->to_email, pdir, {}, pending_switch_view_->expected_generation, &err);
  if (!op) return reply_err(std::move(err));
  pending_switch_view_->probe = "checking";
  NotifyChanged();
  RunSwitchHelperOp(std::move(*op), "probe-account", false, {}, {}, std::move(callback));
}

void ZanSyncInstallController::CancelAccountSwitch(
    const base::FilePath& user_data_dir, PersistCallback callback) {
  auto reply_err = [&](std::string e) { if (callback) std::move(callback).Run(false, std::move(e)); };
  if (!IsMultiProfileSyncEnabled() || IsBrowserShuttingDown() || user_data_dir.empty()) return reply_err("sync_unavailable");
  last_user_data_dir_ = user_data_dir;
  if (const auto& cur = core_.in_flight_switch_op();
      cur && (cur->kind == SwitchOpKind::kProbeAccount || cur->kind == SwitchOpKind::kProbeProfile)) {
    if (deferred_switch_action_) return reply_err("switch_action_busy");
    core_.CancelInFlightSwitchOpIfAny();
    deferred_switch_action_ = base::BindOnce(&ZanSyncInstallController::CancelAccountSwitch,
                                             weak_factory_.GetWeakPtr(), user_data_dir, std::move(callback));
    return;
  }
  const std::string pdir = core_.config().primary_profile_slug.empty() ? std::string("Default") : core_.config().primary_profile_slug;
  std::string err;
  auto op = core_.BeginSwitchOp(SwitchOpKind::kCancelAccountSwitch, {}, {}, pdir, {}, 0, &err);
  if (!op) return reply_err(std::move(err));
  RunSwitchHelperOp(std::move(*op), "cancel-account-switch", false, {}, {}, std::move(callback));
}

void ZanSyncInstallController::ConfirmAccountSwitch(
    const base::FilePath& user_data_dir, std::string_view requesting_profile_dir,
    bool confirm, std::string_view from_email, std::string_view to_email, PersistCallback callback) {
  auto reply_err = [&](std::string e) { if (callback) std::move(callback).Run(false, std::move(e)); };
  if (!IsMultiProfileSyncEnabled() || IsBrowserShuttingDown() || user_data_dir.empty()) return reply_err("sync_unavailable");
  last_user_data_dir_ = user_data_dir;
  const std::string fe = ValidateExpectedSyncEmail(from_email), te = ValidateExpectedSyncEmail(to_email);
  if (!confirm || fe.empty() || te.empty() || SyncEmailsEqualIgnoreCase(fe, te) ||
      !pending_switch_view_ || pending_switch_view_->kind != "account" ||
      !SyncEmailsEqualIgnoreCase(pending_switch_view_->from_email, fe) ||
      !SyncEmailsEqualIgnoreCase(pending_switch_view_->to_email, te)) {
    return reply_err("confirm_account_switch_mismatch");
  }
  if (const auto& cur = core_.in_flight_switch_op();
      cur && (cur->kind == SwitchOpKind::kProbeAccount || cur->kind == SwitchOpKind::kProbeProfile)) {
    if (deferred_switch_action_) return reply_err("switch_action_busy");
    core_.CancelInFlightSwitchOpIfAny();
    deferred_switch_action_ = base::BindOnce(&ZanSyncInstallController::ConfirmAccountSwitch, weak_factory_.GetWeakPtr(),
                                             user_data_dir, std::string(requesting_profile_dir), confirm, fe, te, std::move(callback));
    return;
  }
  const std::string pdir = !MapProfileDirToSyncSlug(requesting_profile_dir).empty() ? std::string(requesting_profile_dir) : std::string("Default");
  std::string err;
  auto op = core_.BeginSwitchOp(SwitchOpKind::kConfirmAccountSwitch, fe, te, pdir, {}, pending_switch_view_->expected_generation, &err);
  if (!op) return reply_err(std::move(err));
  SyncStagedSwitchArgs staged; staged.from_email = fe;
  RunSwitchHelperOp(std::move(*op), "confirm-account-switch", true, te, std::move(staged), std::move(callback));
}

void ZanSyncInstallController::ProbeProfileCombine(
    const base::FilePath& user_data_dir, std::string_view profile_dir,
    std::string_view profile_name, PersistCallback callback) {
  auto reply_err = [&](std::string e) { if (callback) std::move(callback).Run(false, std::move(e)); };
  if (!IsMultiProfileSyncEnabled() || IsBrowserShuttingDown() || user_data_dir.empty()) return reply_err("sync_unavailable");
  last_user_data_dir_ = user_data_dir;
  const InstallSyncConfig& cfg = core_.config();
  if (!cfg.enabled || cfg.account_email.empty()) return reply_err("sync_not_enabled");
  if (pending_switch_view_ && pending_switch_view_->kind == "account") return reply_err("account_switch_pending");
  const ProfileBucketBinding* b = FindProfileBucketBinding(cfg, profile_dir);
  if (!b || !b->foreign_account_paused || MapProfileDirToSyncSlug(profile_dir).empty()) return reply_err("profile_not_paused_mismatch");
  const std::string valid_name = profile_name.empty() ? std::string() : ValidateSyncProfileNameArg(profile_name);
  std::string err;
  auto op = core_.BeginSwitchOp(SwitchOpKind::kProbeProfile, b->foreign_account_email, cfg.account_email,
                                profile_dir, valid_name, cfg.auth_generation, &err);
  if (!op) return reply_err(std::move(err));
  pending_switch_view_ = PendingSwitchView{
      "profile", b->foreign_account_email, cfg.account_email, std::string(profile_dir),
      valid_name.empty() ? std::string(profile_dir) : valid_name, "checking", 0, false, cfg.auth_generation};
  NotifyChanged();
  SyncStagedSwitchArgs staged; staged.profile_name = valid_name;
  RunSwitchHelperOp(std::move(*op), "probe-profile", false, {}, std::move(staged), std::move(callback));
}

void ZanSyncInstallController::CancelProfileCombine(
    std::string_view profile_dir, PersistCallback callback) {
  if (const auto& cur = core_.in_flight_switch_op(); cur) {
    if (cur->kind == SwitchOpKind::kConfirmProfileCombine) {
      if (callback) std::move(callback).Run(false, "confirm_in_flight");
      return;
    }
    if (cur->kind == SwitchOpKind::kProbeProfile) core_.CancelInFlightSwitchOpIfAny();
  }
  if (pending_switch_view_ && pending_switch_view_->kind == "profile" &&
      (profile_dir.empty() || pending_switch_view_->profile_id == profile_dir)) {
    pending_switch_view_.reset();
    NotifyChanged();
  }
  if (callback) std::move(callback).Run(true, {});
}

void ZanSyncInstallController::ConfirmProfileCombine(
    const base::FilePath& user_data_dir,
    std::string_view profile_dir,
    bool confirm,
    std::string_view expected_email,
    PersistCallback callback) {
  if (!IsMultiProfileSyncEnabled() || IsBrowserShuttingDown() || user_data_dir.empty()) {
    if (callback) std::move(callback).Run(false, "sync_unavailable");
    return;
  }
  auto reply_err = [&](std::string e) { if (callback) std::move(callback).Run(false, std::move(e)); };
  last_user_data_dir_ = user_data_dir;
  const std::string ve = ValidateExpectedSyncEmail(expected_email);
  const InstallSyncConfig& cfg = core_.config();
  const ProfileBucketBinding* b = FindProfileBucketBinding(cfg, profile_dir);
  if (!confirm || MapProfileDirToSyncSlug(profile_dir).empty() || ve.empty() ||
      cfg.account_email.empty() || !SyncEmailsEqualIgnoreCase(ve, cfg.account_email) ||
      !pending_switch_view_ || pending_switch_view_->kind != "profile" ||
      pending_switch_view_->profile_id != profile_dir || !b || !b->foreign_account_paused) {
    return reply_err("confirm_profile_combine_invalid_args");
  }
  if (const auto& cur = core_.in_flight_switch_op(); cur && cur->kind == SwitchOpKind::kProbeProfile) {
    if (deferred_switch_action_) return reply_err("switch_action_busy");
    core_.CancelInFlightSwitchOpIfAny();
    deferred_switch_action_ = base::BindOnce(&ZanSyncInstallController::ConfirmProfileCombine, weak_factory_.GetWeakPtr(),
                                             user_data_dir, std::string(profile_dir), confirm, ve, std::move(callback));
    return;
  }
  std::string err;
  auto op = core_.BeginSwitchOp(SwitchOpKind::kConfirmProfileCombine, {}, ve, profile_dir, {}, cfg.auth_generation, &err);
  if (!op) return reply_err(std::move(err));
  RunSwitchHelperOp(std::move(*op), "confirm-profile-combine", true, ve, {}, std::move(callback));
}

void ZanSyncInstallController::RunSwitchHelperOp(
    InFlightSwitchOp op, std::string subcommand, bool confirm, std::string expected_email,
    SyncStagedSwitchArgs staged_args, PersistCallback rpc_cb) {
  const std::string slug = op.profile_slug.empty() ? std::string("default") : op.profile_slug;
  SyncInstallArgs install_args{last_user_data_dir_.AsUTF8Unsafe(), {}, core_.config().primary_profile_slug, {}};
  auto cancel = op.cancel_flag;
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE, base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
      base::BindOnce([](std::string sub, base::FilePath udd, base::FilePath exe, std::string pslug,
                        bool conf, std::string exp_email, std::shared_ptr<std::atomic<bool>> cancel_flag,
                        SyncInstallArgs ia, SyncStagedSwitchArgs sa) {
        return RunSyncCommandBlocking(sub, udd, exe, pslug, {}, conf, base::TimeDelta(),
                                      false, exp_email, std::move(cancel_flag), {}, false, ia, {}, sa);
      }, std::move(subcommand), last_user_data_dir_, GetZanExecutableDir(), slug,
         confirm, std::move(expected_email), std::move(cancel), std::move(install_args), std::move(staged_args)),
      base::BindOnce(&ZanSyncInstallController::OnSwitchHelperOpFinished,
                     weak_factory_.GetWeakPtr(), std::move(op), std::move(rpc_cb)));
}

void ZanSyncInstallController::OnSwitchHelperOpFinished(
    InFlightSwitchOp op, PersistCallback rpc_cb, SyncStatusInfo st) {
  if (IsBrowserShuttingDown()) {
    core_.MarkShuttingDown();
    (void)core_.FinishSwitchOp(op.op_id, false);
    if (rpc_cb) std::move(rpc_cb).Run(false, "shutting_down");
    return;
  }
  const bool ok = (st.state == "ok");
  if ((op.kind == SwitchOpKind::kConfirmAccountSwitch ||
       op.kind == SwitchOpKind::kConfirmProfileCombine) && ok) {
    // Keep `in_flight_switch_op_` held across tombstone clearing so no external
    // snapshot can unlock uploads before legacy LWW tombstones are purged.
    auto* store = ZanSharedStore::GetInstance();
    const std::string pid = op.profile_dir;
    if (!store || !ZanSharedStore::IsSafeProfileId(pid)) {
      const SwitchOpFinishPlan plan = core_.FinishSwitchOp(op.op_id, false);
      if (plan.should_refresh_now && !last_user_data_dir_.empty()) {
        RefreshHelperSnapshotAsync(last_user_data_dir_, /*force_rerun=*/false);
      }
      NotifyChanged();
      if (rpc_cb) std::move(rpc_cb).Run(false, "tombstone_clear_failed");
      if (deferred_switch_action_) std::move(deferred_switch_action_).Run();
      return;
    }
    store->ClearSyncTombstones(
        pid, kSyncStoreOriginId,
        base::BindOnce(&ZanSyncInstallController::OnConfirmTombstonesCleared,
                       weak_factory_.GetWeakPtr(), std::move(op), std::move(rpc_cb)));
    return;
  }
  const SwitchOpFinishPlan plan =
      (op.kind == SwitchOpKind::kReconcile && ok && st.staged_switch_active)
          ? core_.FinishSwitchOp(op.op_id, ok, st.device_id, st.account_email)
          : core_.FinishSwitchOp(op.op_id, ok);
  if (!plan.matched) {
    if (rpc_cb) std::move(rpc_cb).Run(false, "stale_switch_op");
    return;
  }
  if (op.kind == SwitchOpKind::kProbeAccount) {
    if (pending_switch_view_ && pending_switch_view_->kind == "account" &&
        SyncEmailsEqualIgnoreCase(pending_switch_view_->from_email, op.from_email) &&
        SyncEmailsEqualIgnoreCase(pending_switch_view_->to_email, op.to_email)) {
      pending_switch_view_->probe = ok ? st.probe_state : "failed";
      pending_switch_view_->device_count = ok ? st.probe_device_count : 0;
    }
  } else if (op.kind == SwitchOpKind::kProbeProfile) {
    if (pending_switch_view_ && pending_switch_view_->kind == "profile" &&
        pending_switch_view_->profile_id == op.profile_dir) {
      pending_switch_view_->probe = ok ? st.probe_state : "failed";
      pending_switch_view_->device_count = ok ? st.probe_device_count : 0;
      pending_switch_view_->has_matching_profile = ok && st.probe_has_matching_profile;
    }
  } else if (op.kind == SwitchOpKind::kCancelAccountSwitch && ok) {
    pending_switch_view_.reset();
  } else if (op.kind == SwitchOpKind::kReconcile && plan.retry_delay_ms > 0) {
    ScheduleReconcileRetry(plan.retry_delay_ms);
  }
  if (plan.should_refresh_now && !last_user_data_dir_.empty()) {
    RefreshHelperSnapshotAsync(last_user_data_dir_, /*force_rerun=*/false);
  }
  NotifyChanged();
  if (rpc_cb) std::move(rpc_cb).Run(ok, ok ? std::string() : st.message);
  if (deferred_switch_action_) std::move(deferred_switch_action_).Run();
}

void ZanSyncInstallController::OnConfirmTombstonesCleared(
    InFlightSwitchOp op,
    PersistCallback rpc_cb,
    bool ok,
    uint64_t /*version*/,
    std::string error,
    base::DictValue /*applied_patch*/) {
  if (IsBrowserShuttingDown()) {
    core_.MarkShuttingDown();
    (void)core_.FinishSwitchOp(op.op_id, false);
    if (rpc_cb) std::move(rpc_cb).Run(false, "shutting_down");
    return;
  }
  if (!ok) {
    const SwitchOpFinishPlan plan = core_.FinishSwitchOp(op.op_id, false);
    if (plan.should_refresh_now && !last_user_data_dir_.empty()) {
      RefreshHelperSnapshotAsync(last_user_data_dir_, /*force_rerun=*/false);
    }
    NotifyChanged();
    if (rpc_cb) std::move(rpc_cb).Run(false, error.empty() ? "tombstone_clear_failed" : error);
    if (deferred_switch_action_) std::move(deferred_switch_action_).Run();
    return;
  }
  pending_switch_view_.reset();
  const SwitchOpFinishPlan plan = core_.FinishSwitchOp(op.op_id, true);
  if (plan.should_refresh_now && !last_user_data_dir_.empty()) {
    RefreshHelperSnapshotAsync(last_user_data_dir_, /*force_rerun=*/false);
  }
  NotifyChanged();
  if (op.kind == SwitchOpKind::kConfirmAccountSwitch && !core_.config().enabled) {
    SetSyncEnabled(true, op.auth_generation, std::move(rpc_cb), op.to_email);
  } else if (rpc_cb) {
    std::move(rpc_cb).Run(true, {});
  }
  if (deferred_switch_action_) std::move(deferred_switch_action_).Run();
}

}  // namespace zan
