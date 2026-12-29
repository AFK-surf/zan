#include "chrome/browser/ui/zan/zan_sync_extensions.h"

#include <cmath>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/auto_reset.h"
#include "base/files/file.h"
#include "base/files/file_util.h"
#include "base/files/important_file_writer.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/location.h"
#include "base/no_destructor.h"
#include "base/one_shot_event.h"
#include "base/strings/string_util.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/task_traits.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"
#include "base/version.h"
#include "chrome/browser/extensions/sync/extension_sync_util.h"
#include "chrome/browser/extensions/updater/extension_updater.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/zan/zan_sync_policy.h"
#include "extensions/browser/disable_reason.h"
#include "extensions/browser/extension_prefs.h"
#include "extensions/browser/extension_registrar.h"
#include "extensions/browser/extension_system.h"
#include "extensions/browser/install_prefs_helper.h"
#include "extensions/browser/management_policy.h"
#include "extensions/browser/pending_extension_info.h"
#include "extensions/browser/pending_extension_manager.h"
#include "extensions/browser/unloaded_extension_reason.h"
#include "extensions/common/extension.h"
#include "extensions/common/extension_urls.h"
#include "extensions/common/manifest.h"
#include "extensions/common/mojom/manifest.mojom-shared.h"
#include "url/gurl.h"

namespace zan {
namespace {

using extensions::Extension;
using extensions::ExtensionPrefs;
using extensions::ExtensionRegistrar;
using extensions::ExtensionRegistry;
using extensions::ExtensionSystem;
using extensions::ExtensionUpdater;
using extensions::Manifest;
using extensions::PendingExtensionManager;
using ReadStatus = ExtensionsStateReadResult::Status;

constexpr double kMaxExactJsonInt = 9007199254740991.0;
constexpr const char kStateFileName[] = "zan_sync_extensions_state.json";
constexpr size_t kMaxStateFileBytes = 8 * 1024 * 1024;
constexpr int kMaxPersistRetries = 3;
constexpr auto kUserDisable = extensions::disable_reason::DISABLE_USER_ACTION;
constexpr int kSyncableMask = ExtensionRegistry::ENABLED |
                              ExtensionRegistry::DISABLED |
                              ExtensionRegistry::TERMINATED;

int64_t NowMs() { return base::Time::Now().InMillisecondsSinceUnixEpoch(); }

std::map<Profile*, std::set<std::string>>& CancelledSyncIdsByProfile() {
  static base::NoDestructor<std::map<Profile*, std::set<std::string>>> map;
  return *map;
}
std::map<std::pair<const content::BrowserContext*, std::string>, bool>&
AllowedSyncInstalls() {
  static base::NoDestructor<
      std::map<std::pair<const content::BrowserContext*, std::string>, bool>>
      map;
  return *map;
}
std::optional<int64_t> SafeExactInt64(const base::Value* val) {
  if (!val || (!val->is_int() && !val->is_double())) return std::nullopt;
  const double v = val->GetDouble();
  return (std::isfinite(v) && v >= -kMaxExactJsonInt && v <= kMaxExactJsonInt &&
          std::trunc(v) == v)
             ? std::optional<int64_t>(static_cast<int64_t>(v))
             : std::nullopt;
}
ExtensionsStateReadResult ReadStateFileOnIo(base::FilePath path) {
  if (path.empty()) return {ReadStatus::kNotFound, {}};
  base::File f(path, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!f.IsValid()) {
    return {f.error_details() == base::File::FILE_ERROR_NOT_FOUND
                ? ReadStatus::kNotFound : ReadStatus::kError, {}};
  }
  f.Close();
  std::string raw;
  return (base::ReadFileToStringWithMaxSize(path, &raw, kMaxStateFileBytes) && !raw.empty())
             ? ExtensionsStateReadResult{ReadStatus::kOk, std::move(raw)}
             : ExtensionsStateReadResult{ReadStatus::kError, {}};
}

bool WriteStateFileOnIo(base::FilePath path, std::string payload) {
  return !path.empty() &&
         base::ImportantFileWriter::WriteFileAtomically(path, payload);
}
void WriteStateFileRetryOnceOnIo(base::FilePath path, std::string payload) {
  if (!WriteStateFileOnIo(path, payload))
    WriteStateFileOnIo(std::move(path), std::move(payload));
}
bool CheckUserMayModifyExtension(Profile* profile, const Extension* ext) {
  if (!profile || !ext) return false;
  auto* sys = ExtensionSystem::Get(profile);
  auto* policy = sys ? sys->management_policy() : nullptr;
  return !policy || (policy->UserMayModifySettings(ext, nullptr) &&
                     !policy->MustRemainInstalled(ext, nullptr));
}
bool CheckSyncableExtensionForProfile(Profile* profile, const Extension* ext) {
  if (!profile || !ext) return false;
  const auto loc = ext->location();
  return IsUserWebstoreExtensionSyncable(
      {ext->id(), ext->is_extension(), ext->from_webstore(),
       Manifest::IsComponentLocation(loc), Manifest::IsUnpackedLocation(loc),
       Manifest::IsPolicyLocation(loc), Manifest::IsExternalLocation(loc),
       CheckUserMayModifyExtension(profile, ext),
       extensions::sync_util::ShouldSync(profile, ext)});
}
bool IsPendingOwnedBySyncInternal(const PendingExtensionManager* mgr,
                                  const std::string& id) {
  const auto* info = mgr ? mgr->GetById(id) : nullptr;
  return info && IsPendingInstallOwnedBySync(
                     info->is_from_sync(),
                     info->install_source() ==
                         extensions::mojom::ManifestLocation::kInternal);
}

bool ShouldAllowSyncedWebstoreExtensionInstall(
    const Extension* ext, content::BrowserContext* ctx) {
  Profile* p = (ext && ctx) ? Profile::FromBrowserContext(ctx) : nullptr;
  if (!p || p->ShutdownStarted() ||
      !ShouldSyncBrowserContext(p->IsOffTheRecord(), p->IsGuestSession(),
                                p->IsSystemProfile())) return false;
  Profile* orig = p->GetOriginalProfile();
  auto& allowed = AllowedSyncInstalls();
  if (auto it = allowed.find({orig, ext->id()});
      it == allowed.end() || !it->second) {
    return false;
  }
  auto& cancelled = CancelledSyncIdsByProfile();
  if (auto it = cancelled.find(orig);
      it != cancelled.end() && it->second.contains(ext->id())) return false;
  return CheckSyncableExtensionForProfile(p, ext);
}
bool ApplyRemoteEnableChecked(ExtensionRegistrar* registrar, ExtensionPrefs* prefs,
                              ExtensionRegistry* registry, const std::string& id) {
  if (!registrar || !prefs || !registry) return false;
  const auto reasons = prefs->GetDisableReasons(id);
  const bool has_user = reasons.contains(kUserDisable);
  const auto act = PlanRemoteEnableAction(
      has_user, reasons.size() > (has_user ? 1u : 0u),
      registry->enabled_extensions().GetByID(id) != nullptr);
  if (act == RemoteEnableAction::kEnableExtension) registrar->EnableExtension(id);
  else if (act == RemoteEnableAction::kRemoveUserDisableReasonOnly)
    prefs->RemoveDisableReason(id, kUserDisable);
  return !prefs->HasDisableReason(id, kUserDisable);
}
std::optional<SyncExtensionsDoc> ParseExtensionsDocDict(const base::DictValue& dict) {
  const auto top_upd = SafeExactInt64(dict.Find("updated_at_ms"));
  const base::ListValue* list = dict.FindList("extensions");
  if (!top_upd || *top_upd < 0 || !list) return std::nullopt;
  std::map<std::string, SyncExtensionEntry> winners;
  for (const base::Value& item : *list) {
    const base::DictValue* d = item.GetIfDict();
    const std::string* id = d ? d->FindString("id") : nullptr;
    if (!id || !base::IsStringUTF8(*id) ||
        base::TrimWhitespaceASCII(*id, base::TRIM_ALL).empty()) return std::nullopt;
    int64_t upd_ms = 0, del_ms = 0;
    if (const auto* uv = d->Find("updated_at_ms")) {
      const auto n = SafeExactInt64(uv);
      if (!n || *n < 0) return std::nullopt;
      upd_ms = *n;
    }
    if (const auto* dv = d->Find("deleted_at_ms"); dv && !dv->is_none()) {
      const auto n = SafeExactInt64(dv);
      if (!n || *n <= 0) return std::nullopt;
      del_ms = *n;
    }
    bool enabled = true;
    if (const auto* ev = d->Find("enabled")) {
      if (!ev->is_bool()) return std::nullopt;
      enabled = ev->GetBool();
    }
    if (IsValidCrxExtensionId(*id))
      sync_extensions_detail::FoldLwwEntry(
          winners, {*id, del_ms > 0 ? false : enabled, upd_ms, del_ms});
  }
  SyncExtensionsDoc out{*top_upd, {}};
  out.extensions.reserve(winners.size());
  for (auto& [_, e] : winners) out.extensions.push_back(std::move(e));
  return out;
}
base::ListValue EntriesToDictList(const std::vector<SyncExtensionEntry>& entries) {
  base::ListValue list;
  for (const auto& e : entries) {
    if (!IsValidCrxExtensionId(e.id)) continue;
    base::DictValue item;
    item.Set("id", e.id);
    item.Set("updated_at_ms", static_cast<double>(e.updated_at_ms));
    if (e.IsDeleted()) item.Set("deleted_at_ms", static_cast<double>(e.deleted_at_ms));
    else item.Set("enabled", e.enabled);
    list.Append(std::move(item));
  }
  return list;
}
std::optional<std::string> SerializeEntriesJson(
    const std::vector<SyncExtensionEntry>& entries, int64_t now_ms) {
  base::DictValue root;
  root.Set("updated_at_ms",
           static_cast<double>(sync_extensions_detail::ClampSafeNonNegMs(now_ms)));
  root.Set("extensions", EntriesToDictList(entries));
  return base::WriteJsonWithOptions(root, base::OPTIONS_OMIT_DOUBLE_TYPE_PRESERVATION);
}
void FlushMergeAndWriteOnIo(base::FilePath path,
                            std::vector<SyncExtensionEntry> mem_entries,
                            int64_t now_ms) {
  if (path.empty()) return;
  const auto rd = ReadStateFileOnIo(path);
  if (rd.status == ReadStatus::kError) return;
  std::vector<SyncExtensionEntry> disk_entries;
  if (rd.status == ReadStatus::kOk) {
    auto dict = base::JSONReader::ReadDict(rd.raw, base::JSON_PARSE_RFC);
    auto parsed = dict ? ParseExtensionsDocDict(*dict) : std::nullopt;
    if (!parsed) return;
    disk_entries = std::move(parsed->extensions);
  }
  SyncExtensionLocalTracker merged;
  for (const auto& e : mem_entries)
    (e.IsDeleted() ? merged.tombstones : merged.live_entries)[e.id] = e;
  merged.MergePersistedEntries(disk_entries, now_ms);
  if (auto json = SerializeEntriesJson(merged.ExportPersistedEntries(), now_ms))
    WriteStateFileRetryOnceOnIo(std::move(path), std::move(*json));
}

}  // namespace

ZanSyncExtensionsAdapter::ZanSyncExtensionsAdapter(
    Profile* profile, base::RepeatingClosure on_structural_changed,
    base::FilePath state_file_path,
    scoped_refptr<base::SequencedTaskRunner> io_task_runner)
    : on_structural_changed_(std::move(on_structural_changed)),
      state_file_path_(std::move(state_file_path)) {
  if (!profile || profile->ShutdownStarted() ||
      !ShouldSyncBrowserContext(profile->IsOffTheRecord(),
                                profile->IsGuestSession(),
                                profile->IsSystemProfile())) {
    return;
  }
  Profile* original = profile->GetOriginalProfile();
  auto* registry = (original && !original->ShutdownStarted())
                       ? ExtensionRegistry::Get(original)
                       : nullptr;
  if (!registry) return;
  profile_ = original;
  registry_ = registry;
  if (state_file_path_.empty())
    state_file_path_ = original->GetPath().AppendASCII(kStateFileName);
  io_task_runner_ =
      io_task_runner
          ? std::move(io_task_runner)
          : base::ThreadPool::CreateSequencedTaskRunner(
                {base::MayBlock(), base::TaskPriority::USER_VISIBLE,
                 base::TaskShutdownBehavior::BLOCK_SHUTDOWN});
  registry_observation_.Observe(registry_);
  SeedObservedStateFromRegistry();
  io_task_runner_->PostTaskAndReplyWithResult(
      FROM_HERE, base::BindOnce(&ReadStateFileOnIo, state_file_path_),
      base::BindOnce(&ZanSyncExtensionsAdapter::OnStateLoaded,
                     weak_factory_.GetWeakPtr()));
}

ZanSyncExtensionsAdapter::~ZanSyncExtensionsAdapter() {
  FlushPendingPersistForShutdown();
  RevokeQueuedPendingInstalls();
  while (!pre_disabled_by_us_.empty())
    RollbackPreDisableIfUninstalled(std::string(*pre_disabled_by_us_.begin()));
  if (profile_) CancelledSyncIdsByProfile().erase(profile_);
  registry_observation_.Reset();
}
bool ZanSyncExtensionsAdapter::IsActive() const {
  return !shutting_down_ && profile_ != nullptr && registry_ != nullptr &&
         !profile_->ShutdownStarted();
}
std::optional<base::DictValue> ZanSyncExtensionsAdapter::ExportExtensionsDoc(
    int64_t now_ms) {
  if (!IsActive() || !state_loaded_ || state_load_failed_) return std::nullopt;
  const auto local_syncable = CollectLocalSnapshots(kSyncableMask, true);
  const bool added = tracker_.EnsureLocalBaselines(local_syncable, now_ms);
  const SyncExtensionsDoc doc = tracker_.BuildExportDoc(local_syncable, now_ms);
  if (added) SchedulePersistState();
  base::DictValue root;
  root.Set("updated_at_ms", static_cast<double>(doc.updated_at_ms));
  root.Set("extensions", EntriesToDictList(doc.extensions));
  return root;
}
bool ZanSyncExtensionsAdapter::ApplyExtensionsDoc(const base::DictValue& doc,
                                                  int64_t now_ms) {
  if (!IsActive() || state_load_failed_) return false;
  auto parsed = ParseExtensionsDocDict(doc);
  if (!parsed) return false;
  if (!state_loaded_) { deferred_apply_doc_.emplace(doc.Clone(), now_ms); return true; }
  tracker_.PruneExpiredCancelGuards(now_ms);
  const auto local_installed = CollectLocalSnapshots(ExtensionRegistry::EVERYTHING, false);
  const auto local_syncable = CollectLocalSnapshots(kSyncableMask, true);
  bool state_mutated = tracker_.EnsureLocalBaselines(local_syncable, now_ms);
  std::set<std::string> installed_ids, already_pending;
  for (const auto& loc : local_installed) installed_ids.insert(loc.id);
  auto* pending_mgr = PendingExtensionManager::Get(profile_);
  if (pending_mgr) {
    for (const auto& r : parsed->extensions)
      if (pending_mgr->IsIdPending(r.id)) already_pending.insert(r.id);
    std::vector<std::string> taken_over;
    for (const auto& [pid, _] : tracker_.pending_remote_intents) {
      if (pending_mgr->IsIdPending(pid)) {
        already_pending.insert(pid);
        if (!IsPendingOwnedBySyncInternal(pending_mgr, pid)) taken_over.push_back(pid);
      }
    }
    for (const auto& pid : taken_over) {
      tracker_.ClearPendingRemoteIntent(pid);
      RollbackPreDisableIfUninstalled(pid);
    }
  }
  for (const auto& id : tracker_.ReconcileDroppedPendingInstalls(installed_ids, already_pending))
    RollbackPreDisableIfUninstalled(id);
  const ExtensionSyncPlan plan = ComputeExtensionSyncPlan(
      local_installed, tracker_, parsed->extensions, already_pending);
  auto* prefs = ExtensionPrefs::Get(profile_);
  for (const auto& r : parsed->extensions) {
    if (tracker_.UpdatePendingRemoteIntent(r) && prefs) {
      if (!r.enabled && !prefs->HasDisableReason(r.id, kUserDisable)) {
        prefs->AddDisableReason(r.id, kUserDisable);
        pre_disabled_by_us_.insert(r.id);
      } else if (r.enabled && pre_disabled_by_us_.erase(r.id) > 0) {
        prefs->RemoveDisableReason(r.id, kUserDisable);
      }
    }
  }
  base::AutoReset<bool> guard(&applying_remote_, true);
  for (const auto& tomb : plan.to_cancel_pending_install) {
    AllowedSyncInstalls().erase({profile_, tomb.id});
    if (IsPendingOwnedBySyncInternal(pending_mgr, tomb.id)) {
      tracker_.RecordPendingInstallCancelled(tomb, now_ms);
      SyncCancelledPredicateSet();
    } else {
      tracker_.ClearPendingRemoteIntent(tomb.id);
    }
    pending_added_by_us_.erase(tomb.id);
    RollbackPreDisableIfUninstalled(tomb.id);
    if (!installed_ids.contains(tomb.id)) {
      tracker_.RecordRemoteApplied(tomb, now_ms);
      state_mutated = true;
    }
  }
  auto commit_remote = [&](const SyncExtensionEntry& r, std::optional<bool> obs) {
    if (obs) observed_enabled_state_[r.id] = *obs;
    else observed_enabled_state_.erase(r.id);
    tracker_.RecordRemoteApplied(r, now_ms);
    state_mutated = true;
  };
  if (auto* registrar = ExtensionRegistrar::Get(profile_); registrar && prefs) {
    for (const auto& r : plan.to_enable)
      if (ApplyRemoteEnableChecked(registrar, prefs, registry_, r.id)) commit_remote(r, true);
    for (const auto& r : plan.to_disable) {
      registrar->DisableExtension(r.id, {kUserDisable});
      if (prefs->HasDisableReason(r.id, kUserDisable)) commit_remote(r, false);
    }
    for (const auto& r : plan.to_uninstall) {
      const auto* ext = registry_->GetExtensionById(r.id, ExtensionRegistry::EVERYTHING);
      if (ext && CheckSyncableExtensionForProfile(profile_, ext) &&
          CheckUserMayModifyExtension(profile_, ext) &&
          registrar->UninstallExtension(r.id, extensions::UNINSTALL_REASON_SYNC, nullptr)) {
        tracker_.ClearPendingRemoteIntent(r.id);
        commit_remote(r, std::nullopt);
      }
    }
  }
  for (const auto& conv : plan.already_converged_entries) {
    tracker_.RecordRemoteApplied(conv, now_ms);
    state_mutated = true;
  }
  if (pending_mgr && !plan.to_install_from_webstore.empty()) {
    auto* sys = ExtensionSystem::Get(profile_);
    auto* updater = ExtensionUpdater::Get(profile_);
    if (sys && sys->ready().is_signaled() && updater && updater->enabled()) {
      ExtensionUpdater::CheckParams params;
      const GURL webstore_url = extension_urls::GetWebstoreUpdateUrl();
      for (const auto& r : plan.to_install_from_webstore) {
        tracker_.ClearPendingRemoteIntent(r.id);
        SyncCancelledPredicateSet();
        AllowedSyncInstalls()[{profile_, r.id}] = true;
        if (pending_mgr->AddFromSync(r.id, webstore_url, base::Version(),
                                     &ShouldAllowSyncedWebstoreExtensionInstall, false)) {
          pending_added_by_us_.insert(r.id);
          tracker_.RecordPendingInstallQueued(r);
          if (!r.enabled && prefs && !prefs->HasDisableReason(r.id, kUserDisable)) {
            prefs->AddDisableReason(r.id, kUserDisable);
            pre_disabled_by_us_.insert(r.id);
          }
          params.ids.push_back(r.id);
        } else {
          AllowedSyncInstalls().erase({profile_, r.id});
        }
      }
      if (!params.ids.empty()) { params.install_immediately = true; updater->CheckNow(std::move(params)); }
    }
  }
  SyncCancelledPredicateSet();
  if (state_mutated) SchedulePersistState();
  return true;
}

void ZanSyncExtensionsAdapter::OnExtensionInstalled(
    content::BrowserContext*, const Extension* extension, bool is_update) {
  if (!IsActive() || applying_remote_ ||
      !CheckSyncableExtensionForProfile(profile_, extension)) return;
  const int64_t now_ms = NowMs();
  tracker_.PruneExpiredCancelGuards(now_ms);
  const std::string& id = extension->id();
  if (tracker_.HasPendingRemoteIntent(id)) {
    const auto completion = tracker_.PlanPendingInstallCompletion(id);
    base::AutoReset<bool> guard(&applying_remote_, true);
    auto* registrar = ExtensionRegistrar::Get(profile_);
    auto* prefs = ExtensionPrefs::Get(profile_);
    bool committed = false;
    auto commit = [&](std::optional<bool> obs) {
      if (obs) observed_enabled_state_[id] = *obs;
      else observed_enabled_state_.erase(id);
      tracker_.RecordRemoteApplied(completion.intent, now_ms);
      committed = true;
    };
    if (completion.action == PendingInstallCompletionAction::kUninstallSync) {
      if (registrar && CheckUserMayModifyExtension(profile_, extension) &&
          registrar->UninstallExtension(id, extensions::UNINSTALL_REASON_SYNC, nullptr))
        commit(std::nullopt);
    } else if (completion.action == PendingInstallCompletionAction::kDisableUserAction) {
      if (prefs && prefs->HasDisableReason(id, kUserDisable)) commit(false);
      else
        base::SequencedTaskRunner::GetCurrentDefault()->PostTask(
            FROM_HERE, base::BindOnce(&ZanSyncExtensionsAdapter::DisablePendingExtensionAsync,
                                      weak_factory_.GetWeakPtr(), id, completion.intent));
    } else if (completion.action == PendingInstallCompletionAction::kKeepEnabled &&
               ApplyRemoteEnableChecked(registrar, prefs, registry_, id)) {
      commit(true);
    }
    tracker_.ClearPendingRemoteIntent(id);
    AllowedSyncInstalls().erase({profile_, id});
    pending_added_by_us_.erase(id);
    pre_disabled_by_us_.erase(id);
    SyncCancelledPredicateSet();
    if (committed) SchedulePersistState();
    return;
  }
  pre_disabled_by_us_.erase(id);
  const bool user_enabled = GetUserIntentEnabled(
      id, registry_->enabled_extensions().GetByID(id) != nullptr);
  if (is_update) {
    if (auto it = observed_enabled_state_.find(id);
        it != observed_enabled_state_.end() && it->second == user_enabled) return;
  }
  RecordLocalToggle(id, user_enabled);
  SyncCancelledPredicateSet();
}

void ZanSyncExtensionsAdapter::OnExtensionUninstalled(
    content::BrowserContext*, const Extension* ext,
    extensions::UninstallReason reason) {
  if (!IsActive() || !ext) return;
  const std::string& id = ext->id();
  observed_enabled_state_.erase(id);
  AllowedSyncInstalls().erase({profile_, id});
  pending_added_by_us_.erase(id);
  pre_disabled_by_us_.erase(id);
  tracker_.ClearPendingRemoteIntent(id);
  SyncCancelledPredicateSet();
  if (applying_remote_ || reason == extensions::UNINSTALL_REASON_SYNC ||
      !CheckSyncableExtensionForProfile(profile_, ext)) return;
  tracker_.RecordUninstalled(id, NowMs());
  SchedulePersistState();
  if (on_structural_changed_) on_structural_changed_.Run();
}
void ZanSyncExtensionsAdapter::OnExtensionLoaded(content::BrowserContext*,
                                                 const Extension* ext) {
  if (!IsActive() || applying_remote_ ||
      !CheckSyncableExtensionForProfile(profile_, ext)) return;
  tracker_.PruneExpiredCancelGuards(NowMs());
  const std::string& id = ext->id();
  if (tracker_.HasPendingRemoteIntent(id)) return;
  if (auto it = observed_enabled_state_.find(id);
      it != observed_enabled_state_.end() && it->second) return;
  RecordLocalToggle(id, true);
}
void ZanSyncExtensionsAdapter::OnExtensionUnloaded(
    content::BrowserContext*, const Extension* ext,
    extensions::UnloadedExtensionReason reason) {
  if (!IsActive() || applying_remote_ ||
      reason != extensions::UnloadedExtensionReason::DISABLE ||
      !CheckSyncableExtensionForProfile(profile_, ext)) return;
  const std::string& id = ext->id();
  if (tracker_.HasPendingRemoteIntent(id)) return;
  auto* prefs = ExtensionPrefs::Get(profile_);
  if (prefs && !prefs->HasDisableReason(id, kUserDisable)) return;
  if (auto it = observed_enabled_state_.find(id);
      it != observed_enabled_state_.end() && !it->second) return;
  RecordLocalToggle(id, false);
}
void ZanSyncExtensionsAdapter::OnShutdown(ExtensionRegistry*) {
  FlushPendingPersistForShutdown();
  RevokeQueuedPendingInstalls();
  while (!pre_disabled_by_us_.empty())
    RollbackPreDisableIfUninstalled(std::string(*pre_disabled_by_us_.begin()));
  if (profile_) CancelledSyncIdsByProfile().erase(profile_);
  shutting_down_ = true;
  weak_factory_.InvalidateWeakPtrs();
  deferred_apply_doc_.reset();
  registry_observation_.Reset();
  registry_ = nullptr;
  profile_ = nullptr;
  observed_enabled_state_.clear();
}
bool ZanSyncExtensionsAdapter::GetUserIntentEnabled(const std::string& id,
                                                    bool fallback) const {
  auto* prefs = profile_ ? ExtensionPrefs::Get(profile_) : nullptr;
  return prefs ? !prefs->HasDisableReason(id, kUserDisable) : fallback;
}
int64_t ZanSyncExtensionsAdapter::GetFirstInstallMs(const std::string& id) const {
  auto* prefs = profile_ ? ExtensionPrefs::Get(profile_) : nullptr;
  if (!prefs) return 0;
  const base::Time t = extensions::GetFirstInstallTime(prefs, id);
  return (!t.is_null() && t.InMillisecondsSinceUnixEpoch() > 0)
             ? t.InMillisecondsSinceUnixEpoch()
             : 0;
}
std::vector<LocalExtensionSnapshot>
ZanSyncExtensionsAdapter::CollectLocalSnapshots(int include_mask,
                                                bool syncable_only) const {
  std::vector<LocalExtensionSnapshot> out;
  if (!IsActive()) return out;
  for (const auto& ext : registry_->GenerateInstalledExtensionsSet(include_mask)) {
    if (!IsValidCrxExtensionId(ext->id())) continue;
    const bool syncable = CheckSyncableExtensionForProfile(profile_, ext.get());
    if (syncable_only && !syncable) continue;
    const bool in_enabled = registry_->enabled_extensions().GetByID(ext->id()) != nullptr;
    out.push_back({ext->id(), GetUserIntentEnabled(ext->id(), in_enabled),
                   syncable && CheckUserMayModifyExtension(profile_, ext.get()),
                   GetFirstInstallMs(ext->id())});
  }
  return out;
}
void ZanSyncExtensionsAdapter::OnStateLoaded(ExtensionsStateReadResult result) {
  if (!IsActive()) return;
  const int64_t now_ms = NowMs();
  const bool had_mem = !tracker_.live_entries.empty() || !tracker_.tombstones.empty();
  if (result.status == ReadStatus::kError) { state_load_failed_ = true; return; }
  if (result.status == ReadStatus::kOk) {
    auto dict = base::JSONReader::ReadDict(result.raw, base::JSON_PARSE_RFC);
    auto parsed = dict ? ParseExtensionsDocDict(*dict) : std::nullopt;
    if (!parsed) { state_load_failed_ = true; return; }
    tracker_.MergePersistedEntries(parsed->extensions, now_ms);
  }
  state_loaded_ = true;
  if (tracker_.EnsureLocalBaselines(CollectLocalSnapshots(kSyncableMask, true), now_ms))
    persist_dirty_ = true;
  if (deferred_apply_doc_) {
    auto pending = std::move(*deferred_apply_doc_);
    deferred_apply_doc_.reset();
    ApplyExtensionsDoc(pending.first, pending.second);
  }
  if (persist_dirty_) SchedulePersistState();
  if ((had_mem || !tracker_.tombstones.empty()) && on_structural_changed_)
    on_structural_changed_.Run();
}
void ZanSyncExtensionsAdapter::SchedulePersistState(bool is_retry) {
  if (state_load_failed_) return;
  persist_dirty_ = true;
  if (!is_retry) persist_retry_count_ = 0;
  if (!state_loaded_ || state_file_path_.empty() || persist_in_flight_ ||
      !io_task_runner_) return;
  persist_retry_timer_.Stop();
  auto json = SerializeEntriesJson(tracker_.ExportPersistedEntries(), NowMs());
  if (!json) return;
  persist_dirty_ = false;
  persist_in_flight_ = true;
  io_task_runner_->PostTaskAndReplyWithResult(
      FROM_HERE, base::BindOnce(&WriteStateFileOnIo, state_file_path_, std::move(*json)),
      base::BindOnce(&ZanSyncExtensionsAdapter::OnStatePersisted, weak_factory_.GetWeakPtr()));
}
void ZanSyncExtensionsAdapter::OnStatePersisted(bool ok) {
  persist_in_flight_ = false;
  if (ok) {
    persist_retry_count_ = 0;
    if (persist_dirty_ && IsActive()) SchedulePersistState();
    return;
  }
  persist_dirty_ = true;
  if (IsActive() && persist_retry_count_ < kMaxPersistRetries) {
    ++persist_retry_count_;
    persist_retry_timer_.Start(
        FROM_HERE, base::Seconds(persist_retry_count_ * 2),
        base::BindOnce(&ZanSyncExtensionsAdapter::SchedulePersistState,
                       base::Unretained(this), true));
  }
}
void ZanSyncExtensionsAdapter::FlushPendingPersistForShutdown() {
  persist_retry_timer_.Stop();
  if (state_load_failed_ || (!persist_dirty_ && !persist_in_flight_) ||
      state_file_path_.empty() || !io_task_runner_) return;
  persist_dirty_ = false;
  const int64_t now_ms = NowMs();
  if (!state_loaded_) {
    io_task_runner_->PostTask(
        FROM_HERE, base::BindOnce(&FlushMergeAndWriteOnIo, state_file_path_,
                                  tracker_.ExportPersistedEntries(), now_ms));
  } else if (auto json = SerializeEntriesJson(tracker_.ExportPersistedEntries(), now_ms)) {
    io_task_runner_->PostTask(
        FROM_HERE, base::BindOnce(&WriteStateFileRetryOnceOnIo,
                                  state_file_path_, std::move(*json)));
  }
}
void ZanSyncExtensionsAdapter::DisablePendingExtensionAsync(
    std::string id, SyncExtensionEntry intent) {
  if (!IsActive() || tracker_.HasNewerRecordedEntry(id, intent.EffectiveTs()))
    return;
  const auto* ext = registry_->GetExtensionById(id, ExtensionRegistry::EVERYTHING);
  if (!ext || !CheckSyncableExtensionForProfile(profile_, ext)) return;
  auto* registrar = ExtensionRegistrar::Get(profile_);
  auto* prefs = ExtensionPrefs::Get(profile_);
  if (!registrar || !prefs) return;
  base::AutoReset<bool> guard(&applying_remote_, true);
  registrar->DisableExtension(id, {kUserDisable});
  if (prefs->HasDisableReason(id, kUserDisable)) {
    observed_enabled_state_[id] = false;
    tracker_.RecordRemoteApplied(intent, NowMs());
    SchedulePersistState();
  }
}
void ZanSyncExtensionsAdapter::RollbackPreDisableIfUninstalled(const std::string& id) {
  if (pre_disabled_by_us_.erase(id) == 0 || !profile_ || !registry_) return;
  if (registry_->GetExtensionById(id, ExtensionRegistry::EVERYTHING) != nullptr) return;
  if (auto* prefs = ExtensionPrefs::Get(profile_))
    prefs->RemoveDisableReason(id, kUserDisable);
}
void ZanSyncExtensionsAdapter::RevokeQueuedPendingInstalls() {
  if (profile_) {
    auto& allowed = AllowedSyncInstalls();
    for (const std::string& id : pending_added_by_us_) {
      allowed.erase({profile_, id});
    }
  }
  pending_added_by_us_.clear();
}
void ZanSyncExtensionsAdapter::SyncCancelledPredicateSet() {
  if (!profile_) return;
  std::set<std::string> ids;
  for (const auto& [id, e] : tracker_.pending_remote_intents)
    if (e.IsDeleted()) ids.insert(id);
  if (ids.empty()) CancelledSyncIdsByProfile().erase(profile_);
  else CancelledSyncIdsByProfile()[profile_] = std::move(ids);
}
void ZanSyncExtensionsAdapter::SeedObservedStateFromRegistry() {
  if (!IsActive()) return;
  for (const auto& loc : CollectLocalSnapshots(kSyncableMask, true))
    observed_enabled_state_[loc.id] = loc.enabled;
}
void ZanSyncExtensionsAdapter::RecordLocalToggle(const std::string& id, bool enabled) {
  observed_enabled_state_[id] = enabled;
  tracker_.RecordInstalledOrStateChanged(id, enabled, NowMs());
  SchedulePersistState();
  if (on_structural_changed_) on_structural_changed_.Run();
}

}  // namespace zan
