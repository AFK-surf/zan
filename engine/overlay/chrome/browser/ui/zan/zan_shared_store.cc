#include "chrome/browser/ui/zan/zan_shared_store.h"

#include <algorithm>
#include <optional>
#include <set>
#include <utility>
#include <vector>

#include "base/files/file.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/files/important_file_writer.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/task/thread_pool.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/profiles/profile_manager.h"

namespace zan {

namespace {

constexpr size_t kMaxStateFileBytes = 8 * 1024 * 1024;  // 8 MiB read & write cap.
constexpr size_t kMaxFavoritesPerProfile = 8;
constexpr size_t kMaxArchivedTabsPerProfile = 200;

bool WriteJsonAtomicallyOnIo(const base::FilePath& path, std::string json) {
  if (!base::CreateDirectory(path.DirName())) {
    return false;
  }
  return base::ImportantFileWriter::WriteFileAtomically(path, std::move(json));
}

// Unions incoming Spaces into `existing` by `id` (preserving already-persisted
// Spaces when two Profiles migrate concurrently).
base::ListValue UnionSpacesById(const base::ListValue& existing,
                                const base::ListValue& incoming) {
  base::ListValue merged;
  std::set<std::string> seen_ids;
  for (const auto& item : existing) {
    if (const auto* dict = item.GetIfDict()) {
      if (const std::string* id = dict->FindString("id")) {
        seen_ids.insert(*id);
      }
    }
    merged.Append(item.Clone());
  }
  for (const auto& item : incoming) {
    const auto* dict = item.GetIfDict();
    const std::string* id = dict ? dict->FindString("id") : nullptr;
    if (id && seen_ids.contains(*id)) {
      continue;
    }
    if (id) {
      seen_ids.insert(*id);
    }
    merged.Append(item.Clone());
  }
  return merged;
}

const char* CollectionKeyField(const std::string& field) {
  if (field == "favorites" || field == "folders" || field == "archivedTabs" ||
      field == "spaces" || field == "atcRules") {
    return "id";
  }
  if (field == "boosts") {
    return "host";
  }
  return nullptr;
}

// Applies item-level delta operations (`__ops`) on keyed arrays and maps so two
// windows concurrently editing distinct items in the same collection converge
// cleanly on disk without overwriting each other.
// Returns an empty string on success, or an atomic rejection error code (such
// as "folder_not_found" when patching an already-deleted folder, or
// "favorites_full" when two windows race for the last favorite slot).
std::string ApplyCollectionOps(base::DictValue& candidate,
                               const base::DictValue& ops,
                               base::DictValue& effective_patch) {
  for (const auto [field, op_val] : ops) {
    const base::DictValue* op = op_val.GetIfDict();
    if (!op) {
      continue;
    }
    if (field == "tabMetaByUrl") {
      base::DictValue merged;
      if (const base::DictValue* cur = candidate.FindDict(field)) {
        merged = cur->Clone();
      }
      if (const base::ListValue* removes = op->FindList("remove")) {
        for (const auto& k : *removes) {
          if (const std::string* key = k.GetIfString()) {
            merged.Remove(*key);
          }
        }
      }
      if (const base::DictValue* upserts = op->FindDict("upsert")) {
        for (const auto [k, v] : *upserts) {
          merged.Set(k, v.Clone());
        }
      }
      effective_patch.Set(field, merged.Clone());
      candidate.Set(field, std::move(merged));
      continue;
    }

    const char* key_field = CollectionKeyField(field);
    if (!key_field) {
      continue;
    }

    std::set<std::string> removed_keys;
    if (const base::ListValue* removes = op->FindList("remove")) {
      for (const auto& k : *removes) {
        if (const std::string* key = k.GetIfString()) {
          removed_keys.insert(*key);
        }
      }
    }

    base::DictValue upsert_by_key;
    std::vector<std::string> upsert_order;
    if (const base::ListValue* upserts = op->FindList("upsert")) {
      for (const auto& item : *upserts) {
        const auto* dict = item.GetIfDict();
        const std::string* k = dict ? dict->FindString(key_field) : nullptr;
        if (k && !k->empty()) {
          if (!upsert_by_key.contains(*k)) {
            upsert_order.push_back(*k);
          }
          upsert_by_key.Set(*k, item.Clone());
        }
      }
    }

    // Update-only partial field patches: merge specified fields into an
    // existing live item WITHOUT ever resurrecting a deleted item or
    // clobbering concurrent updates to other fields (e.g. DeleteSpace re-home).
    base::DictValue patch_by_key;
    std::vector<std::string> patch_order;
    if (const base::ListValue* patches = op->FindList("patch")) {
      for (const auto& item : *patches) {
        const auto* dict = item.GetIfDict();
        const std::string* k = dict ? dict->FindString(key_field) : nullptr;
        if (k && !k->empty()) {
          if (!patch_by_key.contains(*k)) {
            patch_order.push_back(*k);
          }
          patch_by_key.Set(*k, item.Clone());
        }
      }
    }

    base::ListValue merged;
    base::ListValue actually_removed;
    std::set<std::string> emitted_keys;
    std::set<std::string> patched_keys;
    if (const base::ListValue* cur = candidate.FindList(field)) {
      for (const auto& item : *cur) {
        const auto* dict = item.GetIfDict();
        const std::string* k = dict ? dict->FindString(key_field) : nullptr;
        if (k && removed_keys.contains(*k)) {
          actually_removed.Append(*k);
          continue;
        }
        if (k && upsert_by_key.contains(*k)) {
          merged.Append(upsert_by_key.Find(*k)->Clone());
          emitted_keys.insert(*k);
          continue;
        }
        if (k && patch_by_key.contains(*k)) {
          base::DictValue updated = dict->Clone();
          if (const base::DictValue* pdict = patch_by_key.FindDict(*k)) {
            for (const auto [pk, pv] : *pdict) {
              if (pk != key_field) {
                updated.Set(pk, pv.Clone());
              }
            }
          }
          merged.Append(std::move(updated));
          emitted_keys.insert(*k);
          patched_keys.insert(*k);
          continue;
        }
        if (k) {
          emitted_keys.insert(*k);
        }
        merged.Append(item.Clone());
      }
    }
    for (const std::string& k : patch_order) {
      if (!patched_keys.contains(k)) {
        return field == "folders" ? "folder_not_found" : "item_not_found";
      }
    }
    for (const std::string& k : upsert_order) {
      if (!emitted_keys.contains(k) && !removed_keys.contains(k)) {
        if (field == "favorites" && merged.size() >= kMaxFavoritesPerProfile) {
          return "favorites_full";
        }
        if (const base::Value* v = upsert_by_key.Find(k)) {
          merged.Append(v->Clone());
          emitted_keys.insert(k);
        }
      }
    }

    if (!actually_removed.empty()) {
      effective_patch.Set("__removed_" + field, std::move(actually_removed));
    }
    effective_patch.Set(field, merged.Clone());
    candidate.Set(field, std::move(merged));
  }
  return std::string();
}

// Single authoritative collection-invariant pass applied to EVERY profile
// write (both plain full-field writes and `__ops` incremental writes):
//   - archivedTabs: newest-first (archivedAt descending), capped at 200
//   - favorites: capped at 8 per Profile
void NormalizeProfileCollections(base::DictValue& candidate,
                                 base::DictValue& effective_patch) {
  if (effective_patch.contains("archivedTabs")) {
    if (base::ListValue* list = candidate.FindList("archivedTabs")) {
      std::vector<base::Value> items;
      items.reserve(list->size());
      for (auto& item : *list) {
        items.push_back(std::move(item));
      }
      std::stable_sort(items.begin(), items.end(),
                       [](const base::Value& a, const base::Value& b) {
                         const auto* da = a.GetIfDict();
                         const auto* db = b.GetIfDict();
                         const double ta =
                             da ? da->FindDouble("archivedAt").value_or(0.0)
                                : 0.0;
                         const double tb =
                             db ? db->FindDouble("archivedAt").value_or(0.0)
                                : 0.0;
                         return ta > tb;
                       });
      if (items.size() > kMaxArchivedTabsPerProfile) {
        items.resize(kMaxArchivedTabsPerProfile);
      }
      list->clear();
      for (auto& item : items) {
        list->Append(std::move(item));
      }
      effective_patch.Set("archivedTabs", list->Clone());
    }
  }
  if (effective_patch.contains("favorites")) {
    if (base::ListValue* list = candidate.FindList("favorites")) {
      while (list->size() > kMaxFavoritesPerProfile) {
        list->erase(list->end() - 1);
      }
      effective_patch.Set("favorites", list->Clone());
    }
  }
}

}  // namespace

ZanSharedStore::IoReadResult::IoReadResult() = default;
ZanSharedStore::IoReadResult::IoReadResult(IoReadResult&&) = default;
ZanSharedStore::IoReadResult& ZanSharedStore::IoReadResult::operator=(
    IoReadResult&&) = default;
ZanSharedStore::IoReadResult::~IoReadResult() = default;

ZanSharedStore::IoWriteResult::IoWriteResult() = default;
ZanSharedStore::IoWriteResult::IoWriteResult(IoWriteResult&&) = default;
ZanSharedStore::IoWriteResult& ZanSharedStore::IoWriteResult::operator=(
    IoWriteResult&&) = default;
ZanSharedStore::IoWriteResult::~IoWriteResult() = default;

// static
ZanSharedStore* ZanSharedStore::GetInstance() {
  static base::NoDestructor<ZanSharedStore> instance;
  return instance.get();
}

// static
bool ZanSharedStore::IsSafeProfileId(const std::string& profile_id) {
  if (profile_id.empty() || profile_id.size() > 64) {
    return false;
  }
  if (profile_id == "." || profile_id == ".." ||
      profile_id.find("..") != std::string::npos) {
    return false;
  }
  for (unsigned char ch : profile_id) {
    const bool ok = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                    (ch >= '0' && ch <= '9') || ch == ' ' || ch == '_' ||
                    ch == '.' || ch == '-';
    if (!ok) {
      return false;
    }
  }
  return true;
}

// static
const char* ZanSharedStore::StatusToString(FileStatus status) {
  switch (status) {
    case FileStatus::kOk:
      return "ok";
    case FileStatus::kNotFound:
      return "not_found";
    case FileStatus::kError:
      return "error";
  }
}

ZanSharedStore::ZanSharedStore()
    : io_runner_(base::ThreadPool::CreateSequencedTaskRunner(
          {base::MayBlock(), base::TaskPriority::USER_VISIBLE,
           base::TaskShutdownBehavior::BLOCK_SHUTDOWN})) {}

ZanSharedStore::~ZanSharedStore() = default;

base::FilePath ZanSharedStore::ResolveRootDir() {
  if (!root_dir_.empty()) {
    return root_dir_;
  }
  if (g_browser_process && g_browser_process->profile_manager()) {
    root_dir_ = g_browser_process->profile_manager()
                    ->user_data_dir()
                    .AppendASCII("Zan");
  }
  return root_dir_;
}

void ZanSharedStore::EnsureGlobalLoadedOnIo(const base::FilePath& root) {
  if (io_global_loaded_ && io_global_status_ != FileStatus::kError) {
    return;
  }
  io_global_loaded_ = true;
  base::FilePath path = root.AppendASCII("global.json");
  if (!base::PathExists(path)) {
    io_global_status_ = FileStatus::kNotFound;
    io_global_.clear();
    return;
  }
  std::string raw;
  if (!base::ReadFileToStringWithMaxSize(path, &raw, kMaxStateFileBytes)) {
    io_global_status_ = FileStatus::kError;
    io_global_.clear();
    return;
  }
  auto parsed = base::JSONReader::ReadDict(raw, base::JSON_PARSE_RFC);
  if (!parsed) {
    io_global_status_ = FileStatus::kError;
    io_global_.clear();
    return;
  }
  io_global_status_ = FileStatus::kOk;
  io_global_ = std::move(*parsed);
}

void ZanSharedStore::EnsureProfileLoadedOnIo(const base::FilePath& root,
                                             const std::string& profile_id) {
  auto st_it = io_profile_status_.find(profile_id);
  if (st_it != io_profile_status_.end() && st_it->second != FileStatus::kError) {
    return;
  }
  base::FilePath path =
      root.AppendASCII("profiles").AppendASCII(profile_id + ".json");
  if (!base::PathExists(path)) {
    io_profile_status_[profile_id] = FileStatus::kNotFound;
    io_profiles_.erase(profile_id);
    return;
  }
  std::string raw;
  if (!base::ReadFileToStringWithMaxSize(path, &raw, kMaxStateFileBytes)) {
    io_profile_status_[profile_id] = FileStatus::kError;
    io_profiles_.erase(profile_id);
    return;
  }
  auto parsed = base::JSONReader::ReadDict(raw, base::JSON_PARSE_RFC);
  if (!parsed) {
    io_profile_status_[profile_id] = FileStatus::kError;
    io_profiles_.erase(profile_id);
    return;
  }
  io_profile_status_[profile_id] = FileStatus::kOk;
  io_profiles_[profile_id] = std::move(*parsed);
}

ZanSharedStore::IoReadResult ZanSharedStore::ReadOnIo(
    base::FilePath root,
    std::string profile_id) {
  IoReadResult out;
  out.profile_id = profile_id;
  EnsureGlobalLoadedOnIo(root);
  out.global_status = io_global_status_;
  if (io_global_status_ == FileStatus::kOk) {
    out.global = io_global_.Clone();
  }
  EnsureProfileLoadedOnIo(root, profile_id);
  out.profile_status = io_profile_status_[profile_id];
  if (out.profile_status == FileStatus::kOk) {
    auto it = io_profiles_.find(profile_id);
    if (it != io_profiles_.end()) {
      out.profile = it->second.Clone();
    }
  }
  return out;
}

ZanSharedStore::IoWriteResult ZanSharedStore::WriteGlobalOnIo(
    base::FilePath root,
    base::DictValue patch) {
  IoWriteResult out;
  EnsureGlobalLoadedOnIo(root);
  if (io_global_status_ == FileStatus::kError) {
    out.error = "existing_global_unreadable";
    return out;
  }

  const bool merge_spaces = patch.FindBool("__mergeSpaces").value_or(false);
  patch.Remove("__mergeSpaces");
  std::optional<base::DictValue> ops;
  if (base::DictValue* raw_ops = patch.FindDict("__ops")) {
    ops = std::move(*raw_ops);
    patch.Remove("__ops");
  }

  if (merge_spaces) {
    const base::ListValue* existing_spaces = io_global_.FindList("spaces");
    const base::ListValue* incoming_spaces = patch.FindList("spaces");
    if (existing_spaces && incoming_spaces) {
      patch.Set("spaces", UnionSpacesById(*existing_spaces, *incoming_spaces));
    }
  }

  base::DictValue candidate = io_global_.Clone();
  base::DictValue effective;
  for (const auto [key, value] : patch) {
    if (ops && ops->contains(key)) {
      continue;  // Merged item-by-item via ApplyCollectionOps below.
    }
    candidate.Set(key, value.Clone());
    effective.Set(key, value.Clone());
  }
  if (ops) {
    std::string op_err = ApplyCollectionOps(candidate, *ops, effective);
    if (!op_err.empty()) {
      out.error = std::move(op_err);
      return out;
    }
  }

  auto json = base::WriteJson(candidate);
  if (!json) {
    out.error = "json_serialize_failed";
    return out;
  }
  if (json->size() > kMaxStateFileBytes) {
    out.error = "payload_too_large";
    return out;
  }

  if (!WriteJsonAtomicallyOnIo(root.AppendASCII("global.json"),
                               std::move(*json))) {
    out.error = "disk_write_failed";
    return out;
  }

  io_global_status_ = FileStatus::kOk;
  io_global_ = std::move(candidate);
  out.ok = true;
  out.effective_patch = std::move(effective);
  return out;
}

ZanSharedStore::IoWriteResult ZanSharedStore::WriteProfileOnIo(
    base::FilePath root,
    std::string profile_id,
    base::DictValue patch) {
  IoWriteResult out;
  EnsureProfileLoadedOnIo(root, profile_id);
  if (io_profile_status_[profile_id] == FileStatus::kError) {
    out.error = "existing_profile_unreadable";
    return out;
  }

  std::optional<base::DictValue> ops;
  if (base::DictValue* raw_ops = patch.FindDict("__ops")) {
    ops = std::move(*raw_ops);
    patch.Remove("__ops");
  }

  base::DictValue candidate = io_profiles_.contains(profile_id)
                                  ? io_profiles_[profile_id].Clone()
                                  : base::DictValue();
  base::DictValue effective;
  for (const auto [key, value] : patch) {
    if (ops && ops->contains(key)) {
      continue;  // Merged item-by-item via ApplyCollectionOps below.
    }
    candidate.Set(key, value.Clone());
    effective.Set(key, value.Clone());
  }
  if (ops) {
    std::string op_err = ApplyCollectionOps(candidate, *ops, effective);
    if (!op_err.empty()) {
      out.error = std::move(op_err);
      return out;
    }
  }
  NormalizeProfileCollections(candidate, effective);

  auto json = base::WriteJson(candidate);
  if (!json) {
    out.error = "json_serialize_failed";
    return out;
  }
  if (json->size() > kMaxStateFileBytes) {
    out.error = "payload_too_large";
    return out;
  }

  base::FilePath path =
      root.AppendASCII("profiles").AppendASCII(profile_id + ".json");
  if (!WriteJsonAtomicallyOnIo(path, std::move(*json))) {
    out.error = "disk_write_failed";
    return out;
  }

  io_profile_status_[profile_id] = FileStatus::kOk;
  io_profiles_[profile_id] = std::move(candidate);
  out.ok = true;
  out.effective_patch = std::move(effective);
  return out;
}

ZanSharedStore::IoWriteResult ZanSharedStore::DeleteProfileOnIo(
    base::FilePath root,
    std::string profile_id,
    std::string surviving_profile_id) {
  IoWriteResult out;

  // Step 1: Ensure global.json is readable & update Space + ATC bindings FIRST
  // so DeleteProfile NEVER reports success while leaving dangling Spaces or ATC
  // rules pointing to a deleted Profile. Keep a backup for rollback if Step 2
  // fails.
  EnsureGlobalLoadedOnIo(root);
  if (io_global_status_ == FileStatus::kError) {
    out.error = "existing_global_unreadable";
    return out;
  }

  const bool has_verified_survivor =
      !surviving_profile_id.empty() && IsSafeProfileId(surviving_profile_id) &&
      surviving_profile_id != profile_id;

  // Never allow deleting "Default" unless either Chromium ProfileManager
  // verified another surviving Profile OR global.json proves at least one
  // remaining Space owned by another Profile.
  if (profile_id == "Default" && !has_verified_survivor) {
    bool has_other_owner_space = false;
    if (io_global_status_ == FileStatus::kOk) {
      if (const base::ListValue* spaces = io_global_.FindList("spaces")) {
        for (const auto& item : *spaces) {
          const auto* dict = item.GetIfDict();
          const std::string* owner =
              dict ? dict->FindString("profileId") : nullptr;
          if (owner && !owner->empty() && *owner != "Default") {
            has_other_owner_space = true;
            break;
          }
        }
      }
    }
    if (!has_other_owner_space) {
      out.error = "cannot_delete_sole_default_profile";
      return out;
    }
  }

  std::optional<base::DictValue> prev_global_backup;
  if (io_global_status_ == FileStatus::kOk) {
    base::DictValue candidate = io_global_.Clone();
    bool global_changed = false;
    std::set<std::string> removed_space_ids;

    if (const base::ListValue* spaces = io_global_.FindList("spaces")) {
      base::ListValue remaining;
      bool removed_any = false;
      for (const auto& item : *spaces) {
        const auto* dict = item.GetIfDict();
        const std::string* owner =
            dict ? dict->FindString("profileId") : nullptr;
        const std::string owner_id =
            (owner && !owner->empty()) ? *owner : "Default";
        if (owner_id == profile_id) {
          removed_any = true;
          if (const std::string* sid = dict ? dict->FindString("id") : nullptr;
              sid && !sid->empty()) {
            removed_space_ids.insert(*sid);
          }
          continue;
        }
        remaining.Append(item.Clone());
      }
      if (removed_any) {
        if (remaining.empty()) {
          if (profile_id == "Default" && !has_verified_survivor) {
            out.error = "cannot_delete_sole_default_profile";
            return out;
          }
          const std::string fallback_owner =
              has_verified_survivor ? surviving_profile_id : "Default";
          if (!spaces->empty()) {
            if (const auto* first = (*spaces)[0].GetIfDict()) {
              base::DictValue rebound = first->Clone();
              rebound.Set("profileId", fallback_owner);
              if (const std::string* sid = rebound.FindString("id")) {
                removed_space_ids.erase(*sid);
              }
              remaining.Append(std::move(rebound));
            }
          }
        }
        candidate.Set("spaces", remaining.Clone());
        out.updated_global_patch.Set("spaces", std::move(remaining));
        global_changed = true;
      }
    }

    // Prune orphaned ATC rules targeting the deleted Profile or any of its
    // removed Spaces so external links never target a deleted Profile.
    if (const base::ListValue* atc = io_global_.FindList("atcRules")) {
      base::ListValue kept_rules;
      bool pruned_any = false;
      for (const auto& item : *atc) {
        const auto* dict = item.GetIfDict();
        const std::string* tpid =
            dict ? dict->FindString("targetProfileId") : nullptr;
        const std::string* tsid =
            dict ? dict->FindString("targetSpaceId") : nullptr;
        const bool targets_deleted_profile = (tpid && *tpid == profile_id);
        const bool targets_removed_space =
            (tsid && !tsid->empty() && removed_space_ids.contains(*tsid));
        if (targets_deleted_profile || targets_removed_space) {
          pruned_any = true;
          continue;
        }
        kept_rules.Append(item.Clone());
      }
      if (pruned_any) {
        candidate.Set("atcRules", kept_rules.Clone());
        out.updated_global_patch.Set("atcRules", std::move(kept_rules));
        global_changed = true;
      }
    }

    if (global_changed) {
      prev_global_backup = io_global_.Clone();
      auto json = base::WriteJson(candidate);
      if (!json || json->size() > kMaxStateFileBytes ||
          !WriteJsonAtomicallyOnIo(root.AppendASCII("global.json"),
                                   std::move(*json))) {
        out.error = "global_update_failed";
        out.updated_global_patch.clear();
        return out;
      }
      io_global_ = std::move(candidate);
      out.global_updated = true;
    }
  }

  // Step 2: Delete profiles/<id>.json now that global.json is consistent.
  // If deleting fails after global.json changed, roll global.json back so disk
  // never ends up in a half-committed state.
  base::FilePath path =
      root.AppendASCII("profiles").AppendASCII(profile_id + ".json");
  if (base::PathExists(path) && !base::DeleteFile(path)) {
    if (prev_global_backup) {
      if (auto rollback_json = base::WriteJson(*prev_global_backup)) {
        if (WriteJsonAtomicallyOnIo(root.AppendASCII("global.json"),
                                    std::move(*rollback_json))) {
          io_global_ = std::move(*prev_global_backup);
          out.global_updated = false;
          out.updated_global_patch.clear();
        }
      }
    }
    out.error = "disk_delete_failed";
    return out;
  }
  io_profile_status_[profile_id] = FileStatus::kNotFound;
  io_profiles_.erase(profile_id);

  out.ok = true;
  return out;
}

ZanSharedStore::IoWriteResult ZanSharedStore::ReconcileOrphanedProfilesOnIo(
    base::FilePath root,
    std::set<std::string> live_profile_ids,
    std::string fallback_profile_id) {
  IoWriteResult out;
  if (live_profile_ids.empty()) {
    out.ok = true;
    return out;
  }
  EnsureGlobalLoadedOnIo(root);
  if (io_global_status_ == FileStatus::kError) {
    out.error = "existing_global_unreadable";
    return out;
  }

  std::set<std::string> orphans;
  if (io_global_status_ == FileStatus::kOk) {
    if (const base::ListValue* spaces = io_global_.FindList("spaces")) {
      for (const auto& item : *spaces) {
        const auto* dict = item.GetIfDict();
        const std::string* owner =
            dict ? dict->FindString("profileId") : nullptr;
        const std::string owner_id =
            (owner && !owner->empty()) ? *owner : "Default";
        if (IsSafeProfileId(owner_id) && !live_profile_ids.contains(owner_id)) {
          orphans.insert(owner_id);
        }
      }
    }
    if (const base::ListValue* atc = io_global_.FindList("atcRules")) {
      for (const auto& item : *atc) {
        const auto* dict = item.GetIfDict();
        const std::string* tpid =
            dict ? dict->FindString("targetProfileId") : nullptr;
        if (tpid && IsSafeProfileId(*tpid) &&
            !live_profile_ids.contains(*tpid)) {
          orphans.insert(*tpid);
        }
      }
    }
  }

  // Enumerate `profiles/` directly WITHOUT a `DirectoryExists` pre-check and
  // WITHOUT a `*.json` glob so:
  // 1. An unsearchable parent `Zan/` dir surfaces FILE_ERROR_ACCESS_DENIED
  //    instead of looking missing (`DirectoryExists == false`), keeping retry
  //    armed.
  // 2. An existing empty `profiles/` dir on Windows enumerates `.`/`..` cleanly
  //    (FILE_OK) instead of failing FindFirstFileEx("*.json") with
  //    ERROR_FILE_NOT_FOUND, so orphan global.json spaces/atcRules still clean.
  base::FilePath profiles_dir = root.AppendASCII("profiles");
  base::FileEnumerator iter(
      profiles_dir, /*recursive=*/false, base::FileEnumerator::FILES,
      FILE_PATH_LITERAL(""),
      base::FileEnumerator::FolderSearchPolicy::MATCH_ONLY,
      base::FileEnumerator::ErrorPolicy::STOP_ENUMERATION);
  for (base::FilePath p = iter.Next(); !p.empty(); p = iter.Next()) {
    if (!p.MatchesExtension(FILE_PATH_LITERAL(".json"))) {
      continue;
    }
    const std::string pid = p.RemoveExtension().BaseName().AsUTF8Unsafe();
    if (IsSafeProfileId(pid) && !live_profile_ids.contains(pid)) {
      orphans.insert(pid);
    }
  }
  const base::File::Error scan_err = iter.GetError();
  if (scan_err != base::File::FILE_OK &&
      scan_err != base::File::FILE_ERROR_NOT_FOUND) {
    out.error = "profiles_dir_scan_failed";
    return out;
  }

  const std::string survivor =
      (!fallback_profile_id.empty() &&
       live_profile_ids.contains(fallback_profile_id))
          ? fallback_profile_id
          : *live_profile_ids.begin();

  bool any_global_updated = false;
  for (const std::string& orphan_pid : orphans) {
    IoWriteResult step = DeleteProfileOnIo(root, orphan_pid, survivor);
    if (!step.ok) {
      out.error = std::move(step.error);
      out.global_updated = any_global_updated;
      return out;
    }
    if (step.global_updated) {
      any_global_updated = true;
    }
  }

  if (any_global_updated && io_global_status_ == FileStatus::kOk) {
    out.global_updated = true;
    if (const base::ListValue* spaces = io_global_.FindList("spaces")) {
      out.updated_global_patch.Set("spaces", spaces->Clone());
    }
    if (const base::ListValue* atc = io_global_.FindList("atcRules")) {
      out.updated_global_patch.Set("atcRules", atc->Clone());
    }
  }
  out.ok = true;
  return out;
}

ZanSharedStore::IoWriteResult ZanSharedStore::DeleteSpaceOnIo(
    base::FilePath root,
    std::string space_id) {
  IoWriteResult out;
  if (space_id.empty()) {
    out.error = "missing_id";
    return out;
  }
  EnsureGlobalLoadedOnIo(root);
  if (io_global_status_ == FileStatus::kError) {
    out.error = "existing_global_unreadable";
    return out;
  }
  const base::ListValue* spaces =
      (io_global_status_ == FileStatus::kOk) ? io_global_.FindList("spaces")
                                             : nullptr;
  if (!spaces) {
    out.error = "space_not_found";
    return out;
  }

  bool found_target = false;
  std::string target_owner_pid = "Default";
  base::ListValue remaining;
  for (const auto& item : *spaces) {
    const auto* dict = item.GetIfDict();
    const std::string* sid = dict ? dict->FindString("id") : nullptr;
    if (sid && *sid == space_id) {
      found_target = true;
      if (const std::string* pid = dict->FindString("profileId");
          pid && !pid->empty()) {
        target_owner_pid = *pid;
      }
      continue;
    }
    remaining.Append(item.Clone());
  }
  if (!found_target) {
    out.error = "space_not_found";
    return out;
  }
  if (remaining.empty()) {
    out.error = "cannot_delete_last_space";
    return out;
  }

  std::string fallback_same_profile;
  std::string fallback_any;
  for (const auto& item : remaining) {
    const auto* dict = item.GetIfDict();
    const std::string* sid = dict ? dict->FindString("id") : nullptr;
    if (!sid || sid->empty()) {
      continue;
    }
    if (fallback_any.empty()) {
      fallback_any = *sid;
    }
    const std::string* pid = dict->FindString("profileId");
    const std::string eff_pid = (pid && !pid->empty()) ? *pid : "Default";
    if (fallback_same_profile.empty() && eff_pid == target_owner_pid) {
      fallback_same_profile = *sid;
    }
  }
  // Never delete a Profile's last Space (otherwise its folders & tabs have no
  // valid Space in that Profile and would be orphaned across Profiles).
  if (fallback_same_profile.empty()) {
    out.error = "cannot_delete_last_space";
    return out;
  }
  const std::string& fallback_space_id = fallback_same_profile;

  // Step 1: Re-home folders and tabMetaByUrl in the Space's ACTUAL owner
  // Profile on disk (even when triggered from another Profile).
  std::optional<base::DictValue> prev_profile_backup;
  base::FilePath owner_profile_path;
  if (IsSafeProfileId(target_owner_pid)) {
    EnsureProfileLoadedOnIo(root, target_owner_pid);
    auto st_it = io_profile_status_.find(target_owner_pid);
    if (st_it != io_profile_status_.end() &&
        st_it->second == FileStatus::kError) {
      out.error = "owner_profile_unreadable";
      return out;
    }
    if (st_it != io_profile_status_.end() &&
        st_it->second == FileStatus::kOk) {
      base::DictValue prof_candidate = io_profiles_[target_owner_pid].Clone();
      bool prof_changed = false;
      if (base::ListValue* folders = prof_candidate.FindList("folders")) {
        for (base::Value& fitem : *folders) {
          if (base::DictValue* fd = fitem.GetIfDict()) {
            const std::string* fsp = fd->FindString("spaceId");
            if (fsp && *fsp == space_id) {
              fd->Set("spaceId", fallback_space_id);
              prof_changed = true;
            }
          }
        }
      }
      if (base::DictValue* meta = prof_candidate.FindDict("tabMetaByUrl")) {
        for (auto [k, v] : *meta) {
          if (base::DictValue* md = v.GetIfDict()) {
            const std::string* msp = md->FindString("spaceId");
            if (msp && *msp == space_id) {
              md->Set("spaceId", fallback_space_id);
              prof_changed = true;
            }
          }
        }
      }
      if (base::ListValue* archived = prof_candidate.FindList("archivedTabs")) {
        for (base::Value& aitem : *archived) {
          if (base::DictValue* ad = aitem.GetIfDict()) {
            const std::string* asp = ad->FindString("spaceId");
            if (asp && *asp == space_id) {
              ad->Set("spaceId", fallback_space_id);
              prof_changed = true;
            }
          }
        }
      }
      if (prof_changed) {
        auto pjson = base::WriteJson(prof_candidate);
        owner_profile_path =
            root.AppendASCII("profiles").AppendASCII(target_owner_pid + ".json");
        if (!pjson || pjson->size() > kMaxStateFileBytes ||
            !WriteJsonAtomicallyOnIo(owner_profile_path, std::move(*pjson))) {
          out.error = "owner_profile_update_failed";
          return out;
        }
        prev_profile_backup = io_profiles_[target_owner_pid].Clone();
        io_profiles_[target_owner_pid] = std::move(prof_candidate);
      }
    }
  }

  // Step 2: Commit updated global.json; roll back owner Profile on failure.
  base::DictValue global_candidate = io_global_.Clone();
  global_candidate.Set("spaces", remaining.Clone());
  auto gjson = base::WriteJson(global_candidate);
  if (!gjson || gjson->size() > kMaxStateFileBytes ||
      !WriteJsonAtomicallyOnIo(root.AppendASCII("global.json"),
                               std::move(*gjson))) {
    if (prev_profile_backup && !owner_profile_path.empty()) {
      if (auto rb = base::WriteJson(*prev_profile_backup)) {
        if (WriteJsonAtomicallyOnIo(owner_profile_path, std::move(*rb))) {
          io_profiles_[target_owner_pid] = std::move(*prev_profile_backup);
        }
      }
    }
    out.error = "global_update_failed";
    return out;
  }
  io_global_ = std::move(global_candidate);
  out.ok = true;
  out.global_updated = true;
  out.updated_global_patch.Set("spaces", std::move(remaining));
  out.updated_global_patch.Set("deletedSpaceId", space_id);
  out.updated_global_patch.Set("fallbackSpaceId", fallback_space_id);
  out.updated_global_patch.Set("ownerProfileId", target_owner_pid);
  return out;
}

void ZanSharedStore::ReadState(const std::string& profile_id,
                               ReadCallback callback) {
  if (!IsSafeProfileId(profile_id)) {
    base::DictValue err;
    err.Set("version", static_cast<double>(version_));
    err.Set("hasGlobal", false);
    err.Set("globalStatus", "error");
    err.Set("global", base::DictValue());
    err.Set("profileId", std::string());
    err.Set("hasProfile", false);
    err.Set("profileStatus", "error");
    err.Set("profile", base::DictValue());
    std::move(callback).Run(std::move(err));
    return;
  }

  base::FilePath root = ResolveRootDir();
  if (root.empty()) {
    base::DictValue err;
    err.Set("version", static_cast<double>(version_));
    err.Set("hasGlobal", false);
    err.Set("globalStatus", "error");
    err.Set("global", base::DictValue());
    err.Set("profileId", profile_id);
    err.Set("hasProfile", false);
    err.Set("profileStatus", "error");
    err.Set("profile", base::DictValue());
    std::move(callback).Run(std::move(err));
    return;
  }

  io_runner_->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(&ZanSharedStore::ReadOnIo, base::Unretained(this),
                     std::move(root), profile_id),
      base::BindOnce(
          [](ZanSharedStore* self, ReadCallback cb, IoReadResult res) {
            base::DictValue out;
            out.Set("version", static_cast<double>(self->version_));
            out.Set("hasGlobal", res.global_status == FileStatus::kOk);
            out.Set("globalStatus", StatusToString(res.global_status));
            out.Set("global", std::move(res.global));
            out.Set("profileId", std::move(res.profile_id));
            out.Set("hasProfile", res.profile_status == FileStatus::kOk);
            out.Set("profileStatus", StatusToString(res.profile_status));
            out.Set("profile", std::move(res.profile));
            std::move(cb).Run(std::move(out));
          },
          base::Unretained(this), std::move(callback)));
}

void ZanSharedStore::WriteGlobal(base::DictValue patch,
                                 uintptr_t origin_id,
                                 WriteCallback callback) {
  base::FilePath root = ResolveRootDir();
  if (root.empty()) {
    std::move(callback).Run(false, version_, "store_root_unavailable",
                            base::DictValue());
    return;
  }

  io_runner_->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(&ZanSharedStore::WriteGlobalOnIo, base::Unretained(this),
                     std::move(root), std::move(patch)),
      base::BindOnce(
          [](ZanSharedStore* self, uintptr_t origin, WriteCallback cb,
             IoWriteResult res) {
            if (!res.ok) {
              std::move(cb).Run(false, self->version_, std::move(res.error),
                                base::DictValue());
              return;
            }
            const uint64_t ver = ++self->version_;
            base::DictValue applied = res.effective_patch.Clone();
            base::DictValue ev;
            ev.Set("version", static_cast<double>(ver));
            ev.Set("scope", "global");
            ev.Set("data", std::move(res.effective_patch));
            self->change_callbacks_.Notify(origin, ev);
            std::move(cb).Run(true, ver, std::string(), std::move(applied));
          },
          base::Unretained(this), origin_id, std::move(callback)));
}

void ZanSharedStore::WriteProfile(const std::string& profile_id,
                                  base::DictValue patch,
                                  uintptr_t origin_id,
                                  WriteCallback callback) {
  if (!IsSafeProfileId(profile_id)) {
    std::move(callback).Run(false, version_, "invalid_profile_id",
                            base::DictValue());
    return;
  }
  base::FilePath root = ResolveRootDir();
  if (root.empty()) {
    std::move(callback).Run(false, version_, "store_root_unavailable",
                            base::DictValue());
    return;
  }

  io_runner_->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(&ZanSharedStore::WriteProfileOnIo, base::Unretained(this),
                     std::move(root), profile_id, std::move(patch)),
      base::BindOnce(
          [](ZanSharedStore* self, std::string pid, uintptr_t origin,
             WriteCallback cb, IoWriteResult res) {
            if (!res.ok) {
              std::move(cb).Run(false, self->version_, std::move(res.error),
                                base::DictValue());
              return;
            }
            const uint64_t ver = ++self->version_;
            base::DictValue applied = res.effective_patch.Clone();
            base::DictValue ev;
            ev.Set("version", static_cast<double>(ver));
            ev.Set("scope", "profile");
            ev.Set("profileId", std::move(pid));
            ev.Set("data", std::move(res.effective_patch));
            self->change_callbacks_.Notify(origin, ev);
            std::move(cb).Run(true, ver, std::string(), std::move(applied));
          },
          base::Unretained(this), profile_id, origin_id, std::move(callback)));
}

void ZanSharedStore::DeleteProfile(const std::string& profile_id,
                                   uintptr_t origin_id,
                                   WriteCallback callback,
                                   std::string surviving_profile_id) {
  if (!IsSafeProfileId(profile_id)) {
    std::move(callback).Run(false, version_, "invalid_profile_id",
                            base::DictValue());
    return;
  }
  base::FilePath root = ResolveRootDir();
  if (root.empty()) {
    std::move(callback).Run(false, version_, "store_root_unavailable",
                            base::DictValue());
    return;
  }

  io_runner_->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(&ZanSharedStore::DeleteProfileOnIo, base::Unretained(this),
                     std::move(root), profile_id,
                     std::move(surviving_profile_id)),
      base::BindOnce(
          [](ZanSharedStore* self, std::string pid, uintptr_t origin,
             WriteCallback cb, IoWriteResult res) {
            if (!res.ok) {
              std::move(cb).Run(false, self->version_, std::move(res.error),
                                base::DictValue());
              return;
            }
            const uint64_t ver = ++self->version_;
            base::DictValue applied =
                res.global_updated ? res.updated_global_patch.Clone()
                                   : base::DictValue();
            base::DictValue ev;
            ev.Set("version", static_cast<double>(ver));
            ev.Set("scope", "deleteProfile");
            ev.Set("profileId", std::move(pid));
            if (res.global_updated) {
              ev.Set("data", std::move(res.updated_global_patch));
            }
            self->change_callbacks_.Notify(origin, ev);
            std::move(cb).Run(true, ver, std::string(), std::move(applied));
          },
          base::Unretained(this), profile_id, origin_id, std::move(callback)));
}

void ZanSharedStore::ReconcileOrphanedProfiles(
    std::set<std::string> live_profile_ids,
    std::string fallback_profile_id,
    WriteCallback callback) {
  if (live_profile_ids.empty()) {
    std::move(callback).Run(true, version_, std::string(), base::DictValue());
    return;
  }
  base::FilePath root = ResolveRootDir();
  if (root.empty()) {
    std::move(callback).Run(false, version_, "store_root_unavailable",
                            base::DictValue());
    return;
  }
  io_runner_->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(&ZanSharedStore::ReconcileOrphanedProfilesOnIo,
                     base::Unretained(this), std::move(root),
                     std::move(live_profile_ids),
                     std::move(fallback_profile_id)),
      base::BindOnce(
          [](ZanSharedStore* self, WriteCallback cb, IoWriteResult res) {
            if (!res.ok) {
              std::move(cb).Run(false, self->version_, std::move(res.error),
                                base::DictValue());
              return;
            }
            if (res.global_updated) {
              const uint64_t ver = ++self->version_;
              base::DictValue applied = res.updated_global_patch.Clone();
              base::DictValue ev;
              ev.Set("version", static_cast<double>(ver));
              ev.Set("scope", "global");
              ev.Set("data", std::move(res.updated_global_patch));
              self->change_callbacks_.Notify(0, ev);
              std::move(cb).Run(true, ver, std::string(), std::move(applied));
              return;
            }
            std::move(cb).Run(true, self->version_, std::string(),
                              base::DictValue());
          },
          base::Unretained(this), std::move(callback)));
}

void ZanSharedStore::DeleteSpace(const std::string& space_id,
                                 uintptr_t origin_id,
                                 WriteCallback callback) {
  if (space_id.empty()) {
    std::move(callback).Run(false, version_, "missing_id", base::DictValue());
    return;
  }
  base::FilePath root = ResolveRootDir();
  if (root.empty()) {
    std::move(callback).Run(false, version_, "store_root_unavailable",
                            base::DictValue());
    return;
  }
  io_runner_->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(&ZanSharedStore::DeleteSpaceOnIo, base::Unretained(this),
                     std::move(root), space_id),
      base::BindOnce(
          [](ZanSharedStore* self, std::string sid, uintptr_t origin,
             WriteCallback cb, IoWriteResult res) {
            if (!res.ok) {
              std::move(cb).Run(false, self->version_, std::move(res.error),
                                base::DictValue());
              return;
            }
            const uint64_t ver = ++self->version_;
            base::DictValue applied = res.updated_global_patch.Clone();
            base::DictValue ev;
            ev.Set("version", static_cast<double>(ver));
            ev.Set("scope", "deleteSpace");
            ev.Set("spaceId", std::move(sid));
            ev.Set("data", std::move(res.updated_global_patch));
            self->change_callbacks_.Notify(origin, ev);
            std::move(cb).Run(true, ver, std::string(), std::move(applied));
          },
          base::Unretained(this), space_id, origin_id, std::move(callback)));
}

base::CallbackListSubscription ZanSharedStore::RegisterChangeCallback(
    ChangeCallbackList::CallbackType callback) {
  return change_callbacks_.Add(std::move(callback));
}

}  // namespace zan
