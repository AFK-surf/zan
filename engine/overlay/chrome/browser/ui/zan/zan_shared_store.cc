#include "chrome/browser/ui/zan/zan_shared_store.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <utility>
#include <vector>

#include "base/files/file.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/files/important_file_writer.h"
#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/logging.h"
#include "base/task/thread_pool.h"
#include "build/build_config.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/ui/zan/zan_boost_policy.h"
#include "chrome/browser/ui/zan/zan_live_folder_sync_policy.h"
#include "chrome/browser/ui/zan/zan_pinned_tab_policy.h"
#include "chrome/browser/ui/zan/zan_sync_bridge.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>
#else
#include <cerrno>
#include <sys/stat.h>
#include <time.h>
#endif

#include "chrome/browser/ui/zan/zan_sync_boost_policy.h"
#include "chrome/browser/ui/zan/zan_sync_policy.h"

namespace zan {

namespace {

constexpr size_t kMaxStateFileBytes = 8 * 1024 * 1024;  // 8 MiB read & write cap.
constexpr size_t kMaxFavoritesPerProfile = 12;
constexpr size_t kMaxArchivedTabsPerProfile = 200;

bool WriteJsonAtomicallyOnIo(const base::FilePath& path, std::string json) {
  if (!base::CreateDirectory(path.DirName())) {
    return false;
  }
  return base::ImportantFileWriter::WriteFileAtomically(path, std::move(json));
}

enum class FileIdentityStatus { kFound, kNotFound, kError };

struct FileIdentity {
  FileIdentityStatus status = FileIdentityStatus::kNotFound;
  uint64_t dev = 0;
  uint64_t ino_hi = 0;
  uint64_t ino_lo = 0;

  bool SameAs(const FileIdentity& other) const {
    return status == FileIdentityStatus::kFound &&
           other.status == FileIdentityStatus::kFound && dev == other.dev &&
           ino_hi == other.ino_hi && ino_lo == other.ino_lo;
  }
};

// Resolves OS file or directory identity without collapsing permission or
// traversal failures into "not found", so case-insensitive volumes (APFS /
// NTFS) never confuse a case-variant filename or profile directory with an
// orphan and unreadable directories fail closed.
FileIdentity GetFileIdentityOnIo(const base::FilePath& path) {
#if BUILDFLAG(IS_WIN)
  // FILE_FLAG_BACKUP_SEMANTICS allows opening both regular files and
  // directories (e.g. <User Data>/Profile 1/) with FILE_READ_ATTRIBUTES only.
  HANDLE handle = ::CreateFileW(
      path.value().c_str(), FILE_READ_ATTRIBUTES,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (handle == INVALID_HANDLE_VALUE) {
    DWORD err = ::GetLastError();
    if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
      return {FileIdentityStatus::kNotFound, 0, 0, 0};
    }
    return {FileIdentityStatus::kError, 0, 0, 0};
  }
  BY_HANDLE_FILE_INFORMATION info{};
  const BOOL ok = ::GetFileInformationByHandle(handle, &info);
  ::CloseHandle(handle);
  if (!ok) {
    return {FileIdentityStatus::kError, 0, 0, 0};
  }
  return {FileIdentityStatus::kFound,
          static_cast<uint64_t>(info.dwVolumeSerialNumber),
          static_cast<uint64_t>(info.nFileIndexHigh),
          static_cast<uint64_t>(info.nFileIndexLow)};
#else
  struct stat st {};
  if (stat(path.value().c_str(), &st) == 0) {
    return {FileIdentityStatus::kFound, static_cast<uint64_t>(st.st_dev), 0,
            static_cast<uint64_t>(st.st_ino)};
  }
  if (errno == ENOENT) {
    return {FileIdentityStatus::kNotFound, 0, 0, 0};
  }
  return {FileIdentityStatus::kError, 0, 0, 0};
#endif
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

std::string SyncItemKey(std::string_view collection, const base::DictValue& d) {
  if (collection == "boosts") {
    std::string raw_host;
    if (const std::string* host = d.FindString("host");
        host && !host->empty()) {
      raw_host = *host;
    } else if (const std::string* dom = d.FindString("domain");
               dom && !dom->empty()) {
      raw_host = *dom;
    }
    if (!raw_host.empty()) {
      if (const std::string hid = BoostSyncIdForHost(raw_host); !hid.empty()) {
        return hid;
      }
    }
  }
  if (const std::string* id = d.FindString("id"); id && !id->empty()) {
    if (collection == "boosts") {
      if (const std::string cid = CanonicalizeBoostTombstoneId(*id);
          !cid.empty()) {
        return cid;
      }
    }
    return *id;
  }
  return std::string();
}

const char* CollectionKeyField(const std::string& field) {
  if (field == "favorites" || field == "folders" || field == "archivedTabs" ||
      field == "pinnedTabs" || field == "spaces" || field == "atcRules") {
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
bool ReadOptionalStringField(const base::DictValue& d,
                             const char* key,
                             std::string* out) {
  if (!d.contains(key)) {
    out->clear();
    return true;
  }
  if (const std::string* s = d.FindString(key)) {
    *out = *s;
    return true;
  }
  return false;
}

std::map<std::string, std::string> BuildFolderSpaceMap(
    const base::ListValue* folders) {
  std::map<std::string, std::string> out;
  if (!folders) return out;
  for (const base::Value& fv : *folders) {
    const base::DictValue* fd = fv.GetIfDict();
    const std::string* fid = fd ? fd->FindString("id") : nullptr;
    if (!fid || fid->empty()) continue;
    std::string sid;
    if (!ReadOptionalStringField(*fd, "spaceId", &sid)) continue;
    out[*fid] = std::move(sid);
  }
  return out;
}

bool FolderBelongsToSpace(
    const std::map<std::string, std::string>& folder_spaces,
    const std::string& folder_id,
    const std::string& space_id) {
  if (folder_id.empty()) return true;
  auto it = folder_spaces.find(folder_id);
  if (it == folder_spaces.end()) return false;
  return it->second.empty() || it->second == space_id;
}

void SanitizeFolderParents(base::ListValue& folders) {
  std::map<std::string, std::string> space_by_id = BuildFolderSpaceMap(&folders);
  std::map<std::string, std::string> parent_by_id;
  for (const base::Value& fv : folders) {
    const base::DictValue* fd = fv.GetIfDict();
    const std::string* fid = fd ? fd->FindString("id") : nullptr;
    if (!fid || fid->empty()) continue;
    const std::string* pid = fd->FindString("parentId");
    if (pid && !pid->empty()) parent_by_id[*fid] = *pid;
  }
  auto is_valid_parent = [&](const std::string& id) -> bool {
    auto pit = parent_by_id.find(id);
    if (pit == parent_by_id.end()) return true;
    const std::string& direct_p = pit->second;
    auto my_it = space_by_id.find(id);
    auto p_it = space_by_id.find(direct_p);
    if (direct_p == id || my_it == space_by_id.end() ||
        p_it == space_by_id.end()) {
      return false;
    }
    if (!p_it->second.empty() && my_it->second != p_it->second) return false;
    std::set<std::string> seen{id};
    std::string cur = direct_p;
    while (!cur.empty()) {
      if (cur == id) return false;
      if (!seen.insert(cur).second) break;
      auto next = parent_by_id.find(cur);
      if (next == parent_by_id.end()) break;
      const std::string& np = next->second;
      auto np_it = space_by_id.find(np);
      auto cur_it = space_by_id.find(cur);
      if (np_it == space_by_id.end() || cur_it == space_by_id.end() ||
          (!np_it->second.empty() && cur_it->second != np_it->second)) {
        break;
      }
      cur = np;
    }
    return true;
  };
  for (base::Value& fv : folders) {
    base::DictValue* fd = fv.GetIfDict();
    const std::string* fid = fd ? fd->FindString("id") : nullptr;
    if (!fid || fid->empty()) continue;
    const std::string* pid = fd->FindString("parentId");
    if (pid && !pid->empty() && !is_valid_parent(*fid)) {
      fd->Remove("parentId");
    }
  }
}

bool IsSafeTombstoneInt(double v, bool positive) {
  const double max_safe = static_cast<double>(kSyncMaxSafeJsonInt);
  return std::isfinite(v) && (positive ? v > 0.0 : v >= 0.0) &&
         v <= max_safe && std::trunc(v) == v;
}

bool ParseIfTombstoneOption(const base::DictValue& op,
                            std::optional<double>* out_del,
                            std::optional<double>* out_upd) {
  if (!op.contains("ifTombstone")) {
    return true;
  }
  const base::DictValue* td = op.FindDict("ifTombstone");
  const auto d = td ? td->FindDouble("deleted_at_ms") : std::nullopt;
  const auto u = td ? td->FindDouble("updated_at_ms") : std::nullopt;
  if (!d || !u || !IsSafeTombstoneInt(*d, true) ||
      !IsSafeTombstoneInt(*u, false)) {
    return false;
  }
  if (out_del) *out_del = *d;
  if (out_upd) *out_upd = *u;
  return true;
}

bool TombstoneMatchesExact(const base::DictValue& candidate,
                           const char* coll,
                           const std::string& id,
                           double req_del,
                           double req_upd) {
  const auto* st = candidate.FindDict("syncTombstones");
  const auto* tl = st ? st->FindList(coll) : nullptr;
  if (!tl) return false;
  int matches = 0;
  bool exact = false;
  for (const auto& tv : *tl) {
    const auto* td = tv.GetIfDict();
    const auto* tid = td ? td->FindString("id") : nullptr;
    if (!tid || *tid != id) continue;
    if (++matches > 1) return false;
    const auto del = td->FindDouble("deleted_at_ms");
    if (!del || !IsSafeTombstoneInt(*del, true)) return false;
    double u_val = 0.0;
    if (td->contains("updated_at_ms")) {
      const auto upd = td->FindDouble("updated_at_ms");
      if (!upd || !IsSafeTombstoneInt(*upd, false)) return false;
      u_val = *upd;
    }
    exact = (*del == req_del && u_val == req_upd);
  }
  return matches == 1 && exact;
}

std::string ApplyCollectionOps(
    base::DictValue& candidate,
    const base::DictValue& ops,
    base::DictValue& effective_patch,
    const std::set<std::string>* live_profile_spaces = nullptr) {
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

    if (op->contains("insert")) {
      bool ok_opts = op->size() == 1;
      if (field == "pinnedTabs" && op->size() >= 1 && op->size() <= 5) {
        if (!ParseIfTombstoneOption(*op, nullptr, nullptr)) {
          return "invalid_if_tombstone";
        }
        if (op->contains("failOnSkip") &&
            !op->FindBool("failOnSkip").has_value()) {
          return "invalid_fail_on_skip";
        }
        ok_opts = true;
        for (const auto [ok_k, ok_v] : *op) {
          if (ok_k == "insert" || ok_k == "ifTombstone") continue;
          if ((ok_k == "skipTombstoned" || ok_k == "requireLiveSpace" ||
               ok_k == "failOnSkip") &&
              ok_v.GetIfBool().has_value())
            continue;
          ok_opts = false;
          break;
        }
        if (ok_opts && op->contains("ifTombstone") &&
            !op->FindBool("skipTombstoned").value_or(false)) {
          ok_opts = false;
        }
      }
      if ((field != "boosts" && field != "atcRules" &&
           field != "pinnedTabs") ||
          !op->FindList("insert") || !ok_opts)
        return "invalid_insert";
      continue;  // Resolve these against the final Spaces below, regardless of key order.
    }
    auto norm_key = [&](const std::string& raw) -> std::string {
      return field == "boosts" ? NormalizeBoostHost(raw) : raw;
    };
    std::set<std::string> removed_keys;
    if (const base::ListValue* removes = op->FindList("remove")) {
      for (const auto& k : *removes) {
        if (const std::string* key = k.GetIfString()) {
          if (const std::string nk = norm_key(*key); !nk.empty())
            removed_keys.insert(nk);
        }
      }
    }

    std::set<std::string> required_removed;
    if (field == "favorites" && op->contains("requireRemoved")) {
      const base::ListValue* rr = op->FindList("requireRemoved");
      if (!rr) return "invalid_require_removed";
      for (const auto& v : *rr) {
        const std::string* s = v.GetIfString();
        if (!s || s->empty()) return "invalid_require_removed";
        required_removed.insert(*s);
      }
    }
    std::string restore_order_id;
    std::string restore_order_prev_id;
    size_t restore_order_index = 0;
    if (field == "favorites" && op->contains("restoreOrder")) {
      const base::DictValue* ro = op->FindDict("restoreOrder");
      const std::string* rid = ro ? ro->FindString("id") : nullptr;
      const std::string* rprev = ro ? ro->FindString("prevId") : nullptr;
      const std::optional<double> ridx = ro ? ro->FindDouble("index") : std::nullopt;
      if (!ro || !rid || rid->empty() || !rprev || !ridx ||
          !std::isfinite(*ridx) || *ridx < 0.0 || std::trunc(*ridx) != *ridx ||
          *ridx > static_cast<double>(INT_MAX)) {
        return "invalid_restore_order";
      }
      restore_order_id = *rid;
      restore_order_prev_id = *rprev;
      restore_order_index = static_cast<size_t>(*ridx);
    }

    base::DictValue upsert_by_key;
    std::vector<std::string> upsert_order;
    std::optional<double> req_tomb_del;
    std::optional<double> req_tomb_upd;
    bool req_arch_live_space = false;
    if (field == "archivedTabs" || field == "favorites") {
      if (!ParseIfTombstoneOption(*op, &req_tomb_del, &req_tomb_upd)) {
        return "invalid_if_tombstone";
      }
      if (field == "archivedTabs" && op->contains("requireLiveSpace")) {
        const auto b = op->FindBool("requireLiveSpace");
        if (!b.has_value()) return "invalid_require_live_space";
        req_arch_live_space = *b;
      }
    }
    auto tomb_matches = [&](const std::string& id) -> bool {
      if (!req_tomb_del.has_value()) return true;
      const double max_safe = static_cast<double>(kSyncMaxSafeJsonInt);
      if (*req_tomb_del >= max_safe || *req_tomb_upd >= max_safe) return false;
      return TombstoneMatchesExact(candidate, field.c_str(), id, *req_tomb_del,
                                   *req_tomb_upd);
    };
    if (const base::ListValue* upserts = op->FindList("upsert")) {
      for (const auto& item : *upserts) {
        const auto* dict = item.GetIfDict();
        const std::string* k = dict ? dict->FindString(key_field) : nullptr;
        if (k && !k->empty()) {
          const std::string nk = norm_key(*k);
          if (req_arch_live_space && live_profile_spaces) {
            std::string sp;
            if (!ReadOptionalStringField(*dict, "spaceId", &sp)) {
              return "invalid_archived_space";
            }
            if (!sp.empty() && !live_profile_spaces->contains(sp))
              continue;
          }
          if (!nk.empty() && tomb_matches(nk)) {
            if (!upsert_by_key.contains(nk)) {
              upsert_order.push_back(nk);
            }
            upsert_by_key.Set(nk, item.Clone());
          }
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
          const std::string nk = norm_key(*k);
          if (!nk.empty()) {
            if (!patch_by_key.contains(nk)) {
              patch_order.push_back(nk);
            }
            patch_by_key.Set(nk, item.Clone());
          }
        }
      }
    }
    if ((req_tomb_del.has_value() || req_arch_live_space) &&
        upsert_order.empty() && removed_keys.empty() && patch_order.empty() &&
        required_removed.empty()) {
      continue;
    }
    if (field == "folders" && op->contains("expectLivePagesWinnerId")) {
      const auto* expect_winner = op->FindString("expectLivePagesWinnerId");
      if (!expect_winner || expect_winner->empty())
        return "invalid_live_pages_winner";
      std::string disk_winner;
      double disk_winner_ts = -1.0;
      std::set<std::string> live_pages_true_ids;
      if (const base::ListValue* cur = candidate.FindList("folders")) {
        for (const auto& item : *cur) {
          const auto* d = item.GetIfDict();
          const auto* id = d ? d->FindString("id") : nullptr;
          if (!id || id->empty() || !d->FindBool("livePages").value_or(false))
            continue;
          const auto* live_s = d->FindString("live");
          if (d->FindDict("live") || (live_s && !live_s->empty())) continue;
          live_pages_true_ids.insert(*id);
          const double ts = d->FindDouble("updated_at_ms").value_or(0.0);
          if (disk_winner.empty() || ts > disk_winner_ts ||
              (ts == disk_winner_ts && *id < disk_winner)) {
            disk_winner = *id;
            disk_winner_ts = ts;
          }
        }
      }
      if (disk_winner != *expect_winner || patch_by_key.contains(disk_winner))
        return "stale_live_pages_winner";
      for (const std::string& cid : patch_order) {
        if (!live_pages_true_ids.contains(cid))
          return "stale_live_pages_winner";
      }
    }

    bool req_pin_live_space = false;
    if (field == "pinnedTabs" && op->contains("requireLiveSpace")) {
      const auto b = op->FindBool("requireLiveSpace");
      if (!b.has_value()) return "invalid_require_live_space";
      req_pin_live_space = *b;
    }
    const std::map<std::string, std::string> pin_folder_spaces =
        (field == "pinnedTabs" && req_pin_live_space)
            ? BuildFolderSpaceMap(candidate.FindList("folders"))
            : std::map<std::string, std::string>();
    auto validate_pin_loc = [&](const base::DictValue& row,
                                bool touches_loc) -> std::string {
      if (field != "pinnedTabs" || !req_pin_live_space || !touches_loc)
        return std::string();
      std::string sp;
      if (!ReadOptionalStringField(row, "spaceId", &sp))
        return "invalid_pin_space";
      if (!sp.empty() && live_profile_spaces &&
          !live_profile_spaces->contains(sp))
        return "invalid_pin_space";
      std::string fid;
      if (!ReadOptionalStringField(row, "folderId", &fid))
        return "invalid_pin_folder";
      if (!fid.empty() && !FolderBelongsToSpace(pin_folder_spaces, fid, sp))
        return "invalid_pin_folder";
      return std::string();
    };

    base::ListValue merged;
    base::ListValue actually_removed;
    std::set<std::string> actually_removed_keys;
    base::ListValue actually_removed_items;
    base::DictValue removed_prev_ids;
    base::DictValue removed_indices;
    std::set<std::string> emitted_keys;
    std::set<std::string> patched_keys;
    if (const base::ListValue* cur = candidate.FindList(field)) {
      std::string prev_surviving_id;
      size_t cur_index = 0;
      for (const auto& item : *cur) {
        const size_t item_index = cur_index++;
        const auto* dict = item.GetIfDict();
        const std::string* k = dict ? dict->FindString(key_field) : nullptr;
        const std::string nk = (k && !k->empty()) ? norm_key(*k) : std::string();
        if (!nk.empty() && removed_keys.contains(nk)) {
          actually_removed.Append(*k);
          actually_removed_keys.insert(*k);
          if (field == "archivedTabs" || field == "pinnedTabs" ||
              field == "favorites") {
            actually_removed_items.Append(item.Clone());
          }
          if (field == "favorites") {
            removed_prev_ids.Set(*k, prev_surviving_id);
            removed_indices.Set(*k, static_cast<int>(item_index));
          }
          continue;
        }
        if (k && !k->empty()) prev_surviving_id = *k;
        if (!nk.empty() && upsert_by_key.contains(nk)) {
          auto updated = upsert_by_key.FindDict(nk)->Clone();
          if (std::string loc_err = validate_pin_loc(
                  updated,
                  updated.contains("spaceId") || updated.contains("folderId"));
              !loc_err.empty()) {
            return loc_err;
          }
          // An edit of style or zaps leaves the latest saved CSS and protocol
          // `id` intact, even when another window changed them after this
          // window's last read.
          if (field == "boosts") {
            if (!updated.contains("customCss")) {
              if (const auto* css = dict->FindString("customCss"))
                updated.Set("customCss", *css);
            }
            const std::string* new_id = updated.FindString("id");
            if (!new_id || new_id->empty()) {
              if (const std::string* old_id = dict->FindString("id");
                  old_id && !old_id->empty()) {
                updated.Set("id", *old_id);
              }
            }
          }
          merged.Append(std::move(updated));
          emitted_keys.insert(nk);
          continue;
        }
        if (!nk.empty() && patch_by_key.contains(nk)) {
          if (field == "spaces") {
            // Profile deletion may have rebound this same id since dispatch.
            const auto* expected = op->FindString("expectedProfileId");
            const auto* owner = dict->FindString("profileId");
            const std::string owner_id =
                owner && !owner->empty() ? *owner : "Default";
            if (!expected || *expected != owner_id) {
              return "space_not_found";
            }
          }
          base::DictValue updated = dict->Clone();
          bool touches_loc = false;
          if (const base::DictValue* pdict = patch_by_key.FindDict(nk)) {
            const std::string* expected_title_url =
                field == "pinnedTabs" ? op->FindString("expectedTitleUrl")
                                      : nullptr;
            const std::string* current_url =
                field == "pinnedTabs" ? dict->FindString("url") : nullptr;
            for (const auto [pk, pv] : *pdict) {
              if (pk == key_field) {
                continue;
              }
              if (pk == "spaceId" || pk == "folderId") touches_loc = true;
              if (pk == "title" && expected_title_url &&
                  !ShouldApplyPinnedTitlePatch(
                      *expected_title_url,
                      current_url ? std::string_view(*current_url)
                                  : std::string_view())) {
                continue;
              }
              updated.Set(pk, pv.Clone());
            }
          }
          if (std::string loc_err = validate_pin_loc(updated, touches_loc);
              !loc_err.empty()) {
            return loc_err;
          }
          merged.Append(std::move(updated));
          emitted_keys.insert(nk);
          patched_keys.insert(nk);
          continue;
        }
        if (!nk.empty()) emitted_keys.insert(nk);
        merged.Append(item.Clone());
      }
    }
    for (const std::string& rk : required_removed) {
      if (!actually_removed_keys.contains(rk)) return "favorite_not_found";
    }
    for (const std::string& k : patch_order) {
      if (!patched_keys.contains(k)) {
        if (field == "spaces") {
          return "space_not_found";
        }
        return field == "folders" ? "folder_not_found" : "item_not_found";
      }
    }
    for (const std::string& k : upsert_order) {
      if (!emitted_keys.contains(k) && !removed_keys.contains(k)) {
        if (field == "favorites" && merged.size() >= kMaxFavoritesPerProfile) {
          return "favorites_full";
        }
        if (const base::Value* v = upsert_by_key.Find(k)) {
          if (const base::DictValue* vd = v->GetIfDict()) {
            if (std::string loc_err = validate_pin_loc(
                    *vd, vd->contains("spaceId") || vd->contains("folderId"));
                !loc_err.empty()) {
              return loc_err;
            }
          }
          merged.Append(v->Clone());
          emitted_keys.insert(k);
        }
      }
    }

    if (!restore_order_id.empty() &&
        (!req_tomb_del.has_value() ||
         upsert_by_key.contains(restore_order_id))) {
      std::optional<base::Value> target;
      base::ListValue rest;
      for (const auto& item : merged) {
        const auto* d = item.GetIfDict();
        const std::string* k = d ? d->FindString(key_field) : nullptr;
        if (!target && k && *k == restore_order_id) {
          target = item.Clone();
        } else {
          rest.Append(item.Clone());
        }
      }
      if (target) {
        size_t pos = restore_order_index > rest.size() ? rest.size()
                                                       : restore_order_index;
        if (restore_order_prev_id.empty()) {
          pos = 0;
        } else {
          for (size_t j = 0; j < rest.size(); ++j) {
            const auto* d = rest[j].GetIfDict();
            const std::string* k = d ? d->FindString(key_field) : nullptr;
            if (k && *k == restore_order_prev_id) {
              pos = j + 1;
              break;
            }
          }
        }
        base::ListValue reordered;
        for (size_t j = 0; j < rest.size(); ++j) {
          if (j == pos) reordered.Append(target->Clone());
          reordered.Append(rest[j].Clone());
        }
        if (pos == rest.size()) reordered.Append(target->Clone());
        merged = std::move(reordered);
      }
    }

    // A new order (`order`): the items named take, in the order named, the
    // places they hold among themselves now. An item not named (made by
    // another window meanwhile, another Profile's) keeps its place, and a
    // name no longer there is passed over. Spaces are only ordered among the
    // expected Profile's own.
    if (const base::ListValue* order = op->FindList("order")) {
      std::vector<std::string> wanted;
      std::set<std::string> named;
      for (const auto& k : *order) {
        const std::string* key = k.GetIfString();
        if (key && !key->empty() && named.insert(*key).second) {
          wanted.push_back(*key);
        }
      }
      std::map<std::string, base::Value> held;
      for (const auto& item : merged) {
        const auto* dict = item.GetIfDict();
        const std::string* k = dict ? dict->FindString(key_field) : nullptr;
        if (!k || !named.contains(*k)) {
          continue;
        }
        if (field == "spaces") {
          const auto* expected = op->FindString("expectedProfileId");
          const auto* owner = dict->FindString("profileId");
          const std::string owner_id =
              owner && !owner->empty() ? *owner : "Default";
          if (!expected || *expected != owner_id) {
            return "space_not_found";
          }
        }
        held.emplace(*k, item.Clone());
      }
      std::vector<std::string> sequence;
      for (const std::string& k : wanted) {
        if (held.contains(k)) {
          sequence.push_back(k);
        }
      }
      base::ListValue ordered;
      size_t next = 0;
      for (const auto& item : merged) {
        const auto* dict = item.GetIfDict();
        const std::string* k = dict ? dict->FindString(key_field) : nullptr;
        if (k && held.contains(*k) && next < sequence.size()) {
          ordered.Append(held.at(sequence[next++]).Clone());
        } else {
          ordered.Append(item.Clone());
        }
      }
      // If `__ops.order` actually changed positions within the affected group,
      // normalize the group's `order` to `0..n-1` (writing only when an item's
      // value differs from its new slot so unchanged slots keep their ts).
      const std::string* expected_space_pid =
          field == "spaces" ? op->FindString("expectedProfileId") : nullptr;
      auto in_order_group = [&](const base::DictValue& d) -> bool {
        const std::string* k = d.FindString(key_field);
        if (!k || k->empty()) return false;
        if (field != "spaces") return true;
        if (!expected_space_pid) return false;
        const std::string* owner = d.FindString("profileId");
        const std::string owner_id =
            (owner && !owner->empty()) ? *owner : std::string("Default");
        return owner_id == *expected_space_pid;
      };
      std::vector<std::string> old_group;
      for (const auto& item : merged) {
        if (const auto* d = item.GetIfDict(); d && in_order_group(*d)) {
          old_group.push_back(*d->FindString(key_field));
        }
      }
      std::vector<std::string> new_group;
      for (const auto& item : ordered) {
        if (const auto* d = item.GetIfDict(); d && in_order_group(*d)) {
          new_group.push_back(*d->FindString(key_field));
        }
      }
      if (old_group != new_group) {
        int64_t idx = 0;
        for (auto& item : ordered) {
          auto* d = item.GetIfDict();
          if (!d || !in_order_group(*d)) continue;
          const auto cur = d->FindDouble("order");
          if (!cur || !std::isfinite(*cur) || std::trunc(*cur) != *cur ||
              *cur != static_cast<double>(idx)) {
            d->Set("order", static_cast<double>(idx));
          }
          ++idx;
        }
      }
      merged = std::move(ordered);
    }

    if (!actually_removed.empty()) {
      effective_patch.Set("__removed_" + field, std::move(actually_removed));
    }
    if (!actually_removed_items.empty()) {
      effective_patch.Set("__removedItems_" + field,
                          std::move(actually_removed_items));
    }
    if (!removed_prev_ids.empty()) {
      effective_patch.Set("__removedPrevId_" + field,
                          std::move(removed_prev_ids));
    }
    if (!removed_indices.empty()) {
      effective_patch.Set("__removedIndex_" + field,
                          std::move(removed_indices));
    }
    effective_patch.Set(field, merged.Clone());
    candidate.Set(field, std::move(merged));
  }
  // Only the FIFO writer can decide that a host is still free, a target still
  // exists, or a pin id has not been claimed by another window. Return receipts
  // to the caller without persisting them.
  for (const std::string field : {"boosts", "atcRules", "pinnedTabs"}) {
    const auto* op = ops.FindDict(field);
    const auto* insert = op ? op->FindList("insert") : nullptr;
    if (!insert) continue;
    const auto* cur = candidate.FindList(field);
    if (!cur && candidate.contains(field)) return "invalid_collection";
    const char* key = CollectionKeyField(field);
    auto norm = [&](const std::string& s) {
      return field == "boosts" ? NormalizeBoostHost(s) : s;
    };
    base::ListValue merged = cur ? cur->Clone() : base::ListValue();
    std::set<std::string> seen;
    for (const auto& item : merged) {
      const auto* dict = item.GetIfDict();
      if (const auto* k = dict ? dict->FindString(key) : nullptr) {
        if (const std::string nk = norm(*k); !nk.empty()) seen.insert(nk);
      }
    }
    std::map<std::string, std::string> owners;
    if (field == "atcRules") {
      if (const auto* spaces = candidate.FindList("spaces")) {
        for (const auto& item : *spaces) {
          const auto* space = item.GetIfDict();
          const auto* id = space ? space->FindString("id") : nullptr;
          const auto* pid = space ? space->FindString("profileId") : nullptr;
          if (id && !id->empty()) owners.emplace(*id, pid && !pid->empty() ? *pid : "Default");
        }
      }
    }
    std::set<std::string> tombstoned_ids;
    std::optional<double> req_pin_tomb_del;
    std::optional<double> req_pin_tomb_upd;
    if (field == "pinnedTabs" &&
        op->FindBool("skipTombstoned").value_or(false)) {
      ParseIfTombstoneOption(*op, &req_pin_tomb_del, &req_pin_tomb_upd);
      if (const auto* st = candidate.FindDict("syncTombstones")) {
        if (const auto* tl = st->FindList("pinnedTabs")) {
          for (const auto& tv : *tl) {
            const auto* td = tv.GetIfDict();
            const auto* tid = td ? td->FindString("id") : nullptr;
            if (tid && !tid->empty() &&
                td->FindDouble("deleted_at_ms").value_or(0.0) > 0.0)
              tombstoned_ids.insert(*tid);
          }
        }
      }
    }
    const bool has_if_pin_tomb = req_pin_tomb_del.has_value();
    const bool fail_on_skip =
        field == "pinnedTabs" && op->FindBool("failOnSkip").value_or(false);
    const bool req_live_space =
        field == "pinnedTabs" &&
        op->FindBool("requireLiveSpace").value_or(false);
    if (req_live_space) {
      for (const auto& item : *insert) {
        const auto* dict = item.GetIfDict();
        const auto* k = dict ? dict->FindString(key) : nullptr;
        if (!dict || !k || k->empty() || norm(*k).empty()) {
          if (fail_on_skip) return "invalid_insert";
          continue;
        }
        std::string sp, fid;
        if (!ReadOptionalStringField(*dict, "spaceId", &sp)) {
          return "invalid_pin_space";
        }
        if (!ReadOptionalStringField(*dict, "folderId", &fid)) {
          return "invalid_pin_folder";
        }
      }
    }
    const std::map<std::string, std::string> live_folder_spaces =
        req_live_space ? BuildFolderSpaceMap(candidate.FindList("folders"))
                       : std::map<std::string, std::string>();
    base::ListValue inserted, skipped, tombstoned_skipped, existing_skipped;
    for (const auto& item : *insert) {
      const auto* dict = item.GetIfDict();
      const auto* k = dict ? dict->FindString(key) : nullptr;
      if (!dict || !k || k->empty()) {
        if (fail_on_skip) return "invalid_insert";
        continue;
      }
      const std::string nk = norm(*k);
      if (nk.empty()) {
        if (fail_on_skip) return "invalid_insert";
        continue;
      }
      if (seen.contains(nk)) {
        if (fail_on_skip) return "pin_already_exists";
        skipped.Append(*k);
        if (field == "pinnedTabs") {
          for (const auto& cur_item : merged) {
            const auto* cd = cur_item.GetIfDict();
            const auto* ck = cd ? cd->FindString(key) : nullptr;
            if (ck && *ck == *k) {
              existing_skipped.Append(cd->Clone());
              break;
            }
          }
        }
        continue;
      }
      if (tombstoned_ids.contains(nk)) {
        const double max_safe = static_cast<double>(kSyncMaxSafeJsonInt);
        const bool saturated = has_if_pin_tomb &&
                               (*req_pin_tomb_del >= max_safe ||
                                *req_pin_tomb_upd >= max_safe);
        if (!has_if_pin_tomb || saturated ||
            !TombstoneMatchesExact(candidate, "pinnedTabs", nk,
                                   *req_pin_tomb_del, *req_pin_tomb_upd)) {
          if (fail_on_skip) return "pin_tombstoned";
          skipped.Append(*k);
          tombstoned_skipped.Append(*k);
          continue;
        }
      } else if (has_if_pin_tomb) {
        if (fail_on_skip) return "pin_tombstone_mismatch";
        skipped.Append(*k);
        continue;
      }
      if (req_live_space && live_profile_spaces) {
        std::string sp, fid;
        ReadOptionalStringField(*dict, "spaceId", &sp);
        if (!sp.empty() && !live_profile_spaces->contains(sp)) {
          if (fail_on_skip) return "invalid_pin_space";
          skipped.Append(*k);
          continue;
        }
        ReadOptionalStringField(*dict, "folderId", &fid);
        if (!fid.empty() &&
            !FolderBelongsToSpace(live_folder_spaces, fid, sp)) {
          if (fail_on_skip) return "invalid_pin_folder";
          skipped.Append(*k);
          continue;
        }
      }
      auto row = dict->Clone();
      if (field == "atcRules") {
        const auto* target = row.FindString("targetSpaceId");
        if (!target || !owners.contains(*target)) continue;
        row.Set("targetProfileId", owners.at(*target));
      }
      seen.insert(nk);
      inserted.Append(*k);
      merged.Append(std::move(row));
    }
    if (!inserted.empty()) {
      effective_patch.Set(field, merged.Clone());
      candidate.Set(field, std::move(merged));
    }
    effective_patch.Set("__inserted_" + field, std::move(inserted));
    if (!skipped.empty()) effective_patch.Set("__skipped_" + field, std::move(skipped));
    if (!tombstoned_skipped.empty()) {
      effective_patch.Set("__tombstoned_" + field,
                          std::move(tombstoned_skipped));
    }
    if (!existing_skipped.empty()) {
      effective_patch.Set("__existing_" + field, std::move(existing_skipped));
    }
  }
  return std::string();
}

// Puts a Profile's archived tabs in their order, the newest first (archivedAt),
// and keeps as many of them as it may have.
void KeepNewestArchived(base::ListValue* list) {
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
                         da ? da->FindDouble("archivedAt").value_or(0.0) : 0.0;
                     const double tb =
                         db ? db->FindDouble("archivedAt").value_or(0.0) : 0.0;
                     if (ta > tb) return true;
                     if (tb > ta) return false;
                     const std::string* ia = da ? da->FindString("id") : nullptr;
                     const std::string* ib = db ? db->FindString("id") : nullptr;
                     const std::string_view sa = ia ? std::string_view(*ia) : std::string_view();
                     const std::string_view sb = ib ? std::string_view(*ib) : std::string_view();
                     if (sa != sb) return sa < sb;
                     return false;
                   });
  if (items.size() > kMaxArchivedTabsPerProfile) {
    items.resize(kMaxArchivedTabsPerProfile);
  }
  list->clear();
  for (auto& item : items) {
    list->Append(std::move(item));
  }
}

// Single authoritative collection-invariant pass applied to EVERY profile
// write (both plain full-field writes and `__ops` incremental writes):
//   - archivedTabs: newest-first (archivedAt descending), capped at 200
//   - favorites: capped at 12 per Profile
// (A Space put into a Profile whole keeps the first: PutSpaceIntoProfile.)
void NormalizeProfileCollections(base::DictValue& candidate,
                                 base::DictValue& effective_patch) {
  if (effective_patch.contains("archivedTabs")) {
    if (base::ListValue* list = candidate.FindList("archivedTabs")) {
      KeepNewestArchived(list);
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

// Only receipts remain when every insert was skipped. The caller still
// needs its counts, but there is no new state to write, version or publish.
bool OnlyInsertReceipts(const base::DictValue& patch) {
  if (patch.empty()) return false;
  for (const auto [key, value] : patch) {
    if (key != "__inserted_boosts" && key != "__skipped_boosts" &&
        key != "__inserted_atcRules" && key != "__skipped_atcRules" &&
        key != "__inserted_pinnedTabs" && key != "__skipped_pinnedTabs" &&
        key != "__tombstoned_pinnedTabs" && key != "__existing_pinnedTabs")
      return false;
  }
  return true;
}

// Takes out of a Profile's state all that belongs to Space `space_id`: its
// folders with their nested subfolders, its tabMetaByUrl entries, archivedTabs
// and pinnedTabs, set in `snapshot` as RestoreSpace reads them. Favorites are
// the Profile's own and stay. True if anything went.
bool TakeSpaceOutOfProfile(const std::string& space_id,
                           base::DictValue& prof_candidate,
                           base::DictValue* snapshot) {
  base::ListValue snap_folders;
  base::DictValue snap_tab_meta;
  bool prof_changed = false;
  std::set<std::string> removed_folder_ids;
  if (base::ListValue* folders = prof_candidate.FindList("folders")) {
    for (const base::Value& fitem : *folders) {
      if (const base::DictValue* fd = fitem.GetIfDict()) {
        const std::string* fsp = fd->FindString("spaceId");
        const std::string* fid = fd->FindString("id");
        if (fsp && *fsp == space_id && fid && !fid->empty()) {
          removed_folder_ids.insert(*fid);
        }
      }
    }
    bool added_child = true;
    while (added_child) {
      added_child = false;
      for (const base::Value& fitem : *folders) {
        if (const base::DictValue* fd = fitem.GetIfDict()) {
          const std::string* fid = fd->FindString("id");
          const std::string* pid = fd->FindString("parentId");
          if (fid && !fid->empty() && pid && !pid->empty() &&
              removed_folder_ids.contains(*pid) &&
              removed_folder_ids.insert(*fid).second) {
            added_child = true;
          }
        }
      }
    }
    base::ListValue keep_folders;
    int folder_at = -1;
    for (const base::Value& fitem : *folders) {
      ++folder_at;
      const base::DictValue* fd = fitem.GetIfDict();
      const std::string* fsp = fd ? fd->FindString("spaceId") : nullptr;
      const std::string* fid = fd ? fd->FindString("id") : nullptr;
      const bool drop =
          (fsp && *fsp == space_id) ||
          (fid && !fid->empty() && removed_folder_ids.contains(*fid));
      if (drop) {
        prof_changed = true;
        // (its place in the whole list: put back in this order, each lands
        // where it was while the list is otherwise as it was)
        base::DictValue kept;
        kept.Set("index", folder_at);
        kept.Set("folder", fitem.Clone());
        snap_folders.Append(std::move(kept));
      } else {
        keep_folders.Append(fitem.Clone());
      }
    }
    if (keep_folders.size() != folders->size()) {
      prof_candidate.Set("folders", std::move(keep_folders));
    }
  }
  if (base::DictValue* meta = prof_candidate.FindDict("tabMetaByUrl")) {
    std::vector<std::string> remove_keys;
    for (auto [k, v] : *meta) {
      if (const base::DictValue* md = v.GetIfDict()) {
        const std::string* msp = md->FindString("spaceId");
        const std::string* mfid = md->FindString("folderId");
        if ((msp && *msp == space_id) ||
            (mfid && !mfid->empty() &&
             removed_folder_ids.contains(*mfid))) {
          remove_keys.push_back(k);
        }
      }
    }
    for (const std::string& k : remove_keys) {
      if (std::optional<base::Value> gone = meta->Extract(k)) {
        snap_tab_meta.Set(k, std::move(*gone));
      }
      prof_changed = true;
    }
  }
  for (const char* field : {"archivedTabs", "pinnedTabs"}) {
    const base::ListValue* items = prof_candidate.FindList(field);
    if (!items) {
      continue;
    }
    base::ListValue keep;
    base::ListValue gone;
    for (const base::Value& item : *items) {
      const base::DictValue* dict = item.GetIfDict();
      const std::string* sp = dict ? dict->FindString("spaceId") : nullptr;
      (sp && *sp == space_id ? gone : keep).Append(item.Clone());
    }
    if (!gone.empty()) {
      prof_changed = true;
      prof_candidate.Set(field, std::move(keep));
      snapshot->Set(field, std::move(gone));
    }
  }
  snapshot->Set("folders", std::move(snap_folders));
  snapshot->Set("tabMetaByUrl", std::move(snap_tab_meta));
  return prof_changed;
}

// What a TakeSpaceOutOfProfile took (`snapshot`), as the keys to set in a
// Profile's state (`prof_candidate`) for it to hold that too: each only where
// nothing with that id (or address) is there already.
base::DictValue PutSpaceIntoProfile(const base::DictValue& snapshot,
                                    const base::DictValue& prof_candidate) {
  base::DictValue prof_patch;
  if (const base::ListValue* gone = snapshot.FindList("folders");
      gone && !gone->empty()) {
    base::ListValue folders;
    if (const base::ListValue* live = prof_candidate.FindList("folders")) {
      folders = live->Clone();
    }
    std::set<std::string> have;
    for (const base::Value& fitem : folders) {
      const base::DictValue* fd = fitem.GetIfDict();
      const std::string* fid = fd ? fd->FindString("id") : nullptr;
      if (fid) {
        have.insert(*fid);
      }
    }
    // (in the order they were taken out, each at the place it had in the whole
    // list, the ones before it already back)
    for (const base::Value& entry : *gone) {
      const base::DictValue* ed = entry.GetIfDict();
      const base::DictValue* folder = ed ? ed->FindDict("folder") : nullptr;
      const std::string* fid = folder ? folder->FindString("id") : nullptr;
      if (!fid || fid->empty() || !have.insert(*fid).second) {
        continue;
      }
      const int was_at = ed->FindInt("index").value_or(0);
      const size_t want = was_at > 0 ? static_cast<size_t>(was_at) : 0;
      const size_t at = want < folders.size() ? want : folders.size();
      folders.Insert(folders.begin() + static_cast<ptrdiff_t>(at),
                     base::Value(folder->Clone()));
    }
    prof_patch.Set("folders", std::move(folders));
  }
  if (const base::DictValue* gone = snapshot.FindDict("tabMetaByUrl");
      gone && !gone->empty()) {
    base::DictValue meta;
    if (const base::DictValue* live = prof_candidate.FindDict("tabMetaByUrl")) {
      meta = live->Clone();
    }
    for (const auto [k, v] : *gone) {
      if (!meta.contains(k)) {
        meta.Set(k, v.Clone());
      }
    }
    prof_patch.Set("tabMetaByUrl", std::move(meta));
  }
  for (const char* field : {"archivedTabs", "pinnedTabs"}) {
    const base::ListValue* gone = snapshot.FindList(field);
    if (!gone || gone->empty()) {
      continue;
    }
    base::ListValue items;
    std::set<std::string> have;
    if (const base::ListValue* live = prof_candidate.FindList(field)) {
      items = live->Clone();
    }
    for (const base::Value& item : items) {
      const base::DictValue* dict = item.GetIfDict();
      if (const std::string* id = dict ? dict->FindString("id") : nullptr) {
        have.insert(*id);
      }
    }
    for (const base::Value& item : *gone) {
      const base::DictValue* dict = item.GetIfDict();
      const std::string* id = dict ? dict->FindString("id") : nullptr;
      if (!id || have.insert(*id).second) {
        items.Append(item.Clone());
      }
    }
    prof_patch.Set(field, std::move(items));
  }
  if (base::ListValue* archived = prof_patch.FindList("archivedTabs")) {
    KeepNewestArchived(archived);
  }
  return prof_patch;
}

std::string TextOf(const base::DictValue& dict, const char* key) {
  const std::string* value = dict.FindString(key);
  return value ? *value : std::string();
}

// (what a state file holds is not all this version's own: an entry of another
// kind says nothing)
std::string TextOf(const base::Value& value, const char* key) {
  const base::DictValue* dict = value.GetIfDict();
  return dict ? TextOf(*dict, key) : std::string();
}

// What a TakeSpaceOutOfProfile took, as a new folder `folder_id` named `name`
// in Space `to_space_id` holds it: its folders that were in none are in this
// one, as are its pins and tab records; its archive is that Space's.
base::DictValue SpaceSnapshotAsFolder(const base::DictValue& snapshot,
                                      const std::string& name,
                                      const std::string& to_space_id,
                                      const std::string& folder_id) {
  base::DictValue out;
  const auto place = [&](base::DictValue& dict, const char* parent_key) {
    dict.Set("spaceId", to_space_id);
    if (TextOf(dict, parent_key).empty()) {
      dict.Set(parent_key, folder_id);
    }
  };
  base::ListValue folders;
  if (const base::ListValue* gone = snapshot.FindList("folders")) {
    std::set<std::string> ids;
    for (const base::Value& entry : *gone) {
      ids.insert(TextOf(*entry.GetDict().FindDict("folder"), "id"));
    }
    for (const base::Value& entry : *gone) {
      base::DictValue moved = entry.GetDict().Clone();
      base::DictValue& folder = *moved.FindDict("folder");
      // (one whose parent is not there is shown at the top: it was in none)
      if (!ids.contains(TextOf(folder, "parentId"))) {
        folder.Remove("parentId");
      }
      place(folder, "parentId");
      folders.Append(std::move(moved));
    }
  }
  base::DictValue made;
  made.Set("id", folder_id);
  made.Set("name", name);
  made.Set("spaceId", to_space_id);
  made.Set("collapsed", false);
  base::DictValue made_entry;
  made_entry.Set("index", (std::numeric_limits<int>::max)());
  made_entry.Set("folder", std::move(made));
  folders.Append(std::move(made_entry));
  out.Set("folders", std::move(folders));
  base::DictValue metas;
  if (const base::DictValue* gone = snapshot.FindDict("tabMetaByUrl")) {
    for (const auto [url, value] : *gone) {
      base::DictValue meta = value.GetDict().Clone();
      place(meta, "folderId");
      metas.Set(url, std::move(meta));
    }
  }
  out.Set("tabMetaByUrl", std::move(metas));
  for (const char* field : {"archivedTabs", "pinnedTabs"}) {
    const base::ListValue* gone = snapshot.FindList(field);
    if (!gone) {
      continue;
    }
    base::ListValue items;
    for (const base::Value& item : *gone) {
      base::DictValue moved = item.GetDict().Clone();
      if (std::string_view(field) == "pinnedTabs") {
        place(moved, "folderId");
      } else {
        moved.Set("spaceId", to_space_id);
      }
      items.Append(std::move(moved));
    }
    out.Set(field, std::move(items));
  }
  return out;
}

// `snapshot` (MoveSpaceIntoFolder's) as its folder stands now, for the Space to
// be put back with what was done there since: each thing taken from the Space
// that is still in the folder as it is now, where the Space had it; one closed
// or moved out of the folder left as it is. False with the folder not there.
bool KeepWhatIsStillInMadeFolder(const base::DictValue& prof,
                                 base::DictValue* snapshot) {
  const std::string made_id = TextOf(*snapshot, "madeFolderId");
  const std::string space_id = TextOf(*snapshot->FindDict("space"), "id");
  const auto live_by_id = [&](const char* field) {
    std::map<std::string, const base::DictValue*> live;
    if (const base::ListValue* items = prof.FindList(field)) {
      for (const base::Value& item : *items) {
        if (const std::string id = TextOf(item, "id"); !id.empty()) {
          live[id] = item.GetIfDict();
        }
      }
    }
    return live;
  };
  std::set<std::string> taken;
  if (const base::ListValue* gone = snapshot->FindList("folders")) {
    for (const base::Value& entry : *gone) {
      taken.insert(TextOf(*entry.GetDict().FindDict("folder"), "id"));
    }
  }
  // `now` put where the Space had it (`was`), when it is right in the folder:
  // in none, unless it was in one that is not among those taken. (Out of one
  // that was, it was moved since, and that one may be elsewhere now.)
  const auto as_in_space = [&](const base::DictValue& now,
                               const base::DictValue& was,
                               const char* parent_key) {
    base::DictValue out = now.Clone();
    out.Set("spaceId", space_id);
    if (TextOf(out, parent_key) == made_id) {
      if (const base::Value* parent = was.Find(parent_key);
          parent && !taken.contains(TextOf(was, parent_key))) {
        out.Set(parent_key, parent->Clone());
      } else {
        out.Remove(parent_key);
      }
    }
    return out;
  };

  const auto folders = live_by_id("folders");
  if (!folders.contains(made_id)) {
    return false;
  }
  // The folders that go back: the Space's own still in it, and any made in
  // those since. (One made right in it since stays: TakeMadeFolderOutOfProfile)
  std::set<std::string> back;
  for (bool more = true; more;) {
    more = false;
    for (const auto& [id, folder] : folders) {
      const std::string parent = TextOf(*folder, "parentId");
      if (back.contains(parent) || (parent == made_id && taken.contains(id))) {
        more |= back.insert(id).second;
      }
    }
  }
  const auto still_in = [&](const base::DictValue& item) {
    const std::string folder = TextOf(item, "folderId");
    return folder == made_id || back.contains(folder);
  };

  if (const base::ListValue* gone = snapshot->FindList("folders")) {
    base::ListValue keep;
    for (const base::Value& entry : *gone) {
      const base::DictValue& was = *entry.GetDict().FindDict("folder");
      const std::string id = TextOf(was, "id");
      if (!back.contains(id)) {
        continue;
      }
      base::DictValue kept = entry.GetDict().Clone();
      kept.Set("folder", as_in_space(*folders.at(id), was, "parentId"));
      keep.Append(std::move(kept));
    }
    snapshot->Set("folders", std::move(keep));
  }
  for (const char* field : {"pinnedTabs", "archivedTabs"}) {
    const base::ListValue* gone = snapshot->FindList(field);
    if (!gone) {
      continue;
    }
    const bool pins = std::string_view(field) == "pinnedTabs";
    const auto live = live_by_id(field);
    base::ListValue keep;
    for (const base::Value& was : *gone) {
      const auto now = live.find(TextOf(was, "id"));
      if (now != live.end() && (!pins || still_in(*now->second))) {
        keep.Append(as_in_space(*now->second, was.GetDict(), "folderId"));
      }
    }
    snapshot->Set(field, std::move(keep));
  }
  if (const base::DictValue* gone = snapshot->FindDict("tabMetaByUrl")) {
    const base::DictValue* live = prof.FindDict("tabMetaByUrl");
    base::DictValue keep;
    for (const auto [url, was] : *gone) {
      const base::DictValue* now = live ? live->FindDict(url) : nullptr;
      if (now && still_in(*now)) {
        keep.Set(url, as_in_space(*now, was.GetDict(), "folderId"));
      }
    }
    snapshot->Set("tabMetaByUrl", std::move(keep));
  }
  return true;
}

// The folder a Space was turned into (`madeFolderId` of `snapshot`) taken out
// of its Profile's state again, with all that went into it, for the Space to
// be put back; the keys it changed. What was put in it since is left in no
// folder; what was put in a folder the Space had goes back with that.
base::DictValue TakeMadeFolderOutOfProfile(const base::DictValue& snapshot,
                                           base::DictValue& prof_candidate) {
  const std::string made_id = TextOf(snapshot, "madeFolderId");
  const std::string space_id = TextOf(*snapshot.FindDict("space"), "id");
  base::DictValue changed;
  const auto ids_in = [&](const char* field) {
    std::set<std::string> ids;
    if (const base::ListValue* gone = snapshot.FindList(field)) {
      for (const base::Value& item : *gone) {
        const base::DictValue* inner = item.GetDict().FindDict("folder");
        ids.insert(TextOf(inner ? *inner : item.GetDict(), "id"));
      }
    }
    return ids;
  };
  // The folders that go back with the Space: its own, and any made in those
  // since.
  std::set<std::string> back = ids_in("folders");
  if (const base::ListValue* live = prof_candidate.FindList("folders")) {
    for (bool more = true; more;) {
      more = false;
      for (const base::Value& item : *live) {
        more |= back.contains(TextOf(item, "parentId")) &&
                back.insert(TextOf(item, "id")).second;
      }
    }
  }
  for (const auto& [field, parent_key] :
       {std::pair{"folders", "parentId"}, std::pair{"pinnedTabs", "folderId"},
        std::pair{"archivedTabs", ""}}) {
    const base::ListValue* live = prof_candidate.FindList(field);
    if (!live) {
      continue;
    }
    std::set<std::string> gone = ids_in(field);
    gone.insert(made_id);
    base::ListValue keep;
    for (const base::Value& item : *live) {
      if (gone.contains(TextOf(item, "id"))) {
        continue;
      }
      base::Value kept = item.Clone();
      if (*parent_key && TextOf(kept, parent_key) == made_id) {
        kept.GetDict().Remove(parent_key);
      } else if (*parent_key && back.contains(TextOf(kept, parent_key))) {
        kept.GetDict().Set("spaceId", space_id);
      }
      keep.Append(std::move(kept));
    }
    changed.Set(field, keep.Clone());
    prof_candidate.Set(field, std::move(keep));
  }
  if (base::DictValue* live = prof_candidate.FindDict("tabMetaByUrl")) {
    if (const base::DictValue* gone = snapshot.FindDict("tabMetaByUrl")) {
      for (const auto [url, value] : *gone) {
        live->Remove(url);
      }
    }
    for (auto [url, value] : *live) {
      if (TextOf(value, "folderId") == made_id) {
        value.GetDict().Remove("folderId");
      } else if (back.contains(TextOf(value, "folderId"))) {
        value.GetDict().Set("spaceId", space_id);
      }
    }
    changed.Set("tabMetaByUrl", live->Clone());
  }
  return changed;
}

constexpr int64_t kMaxSafeIntMs = kSyncMaxSafeJsonInt;

int64_t NowSyncEpochMs() {
#if BUILDFLAG(IS_WIN)
  FILETIME ft{};
  ::GetSystemTimeAsFileTime(&ft);
  const uint64_t ticks =
      (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
  constexpr uint64_t kEpochDiff = 116444736000000000ULL;
  return ticks > kEpochDiff
             ? static_cast<int64_t>((ticks - kEpochDiff) / 10000ULL)
             : 1;
#else
  struct timespec ts {};
  if (::clock_gettime(CLOCK_REALTIME, &ts) == 0) {
    const int64_t ms = static_cast<int64_t>(ts.tv_sec) * 1000LL +
                       static_cast<int64_t>(ts.tv_nsec / 1000000LL);
    if (ms > 0) return ms;
  }
  return 1;
#endif
}

int64_t SafeIntMs(const base::DictValue& d, const char* key) {
  const auto v = d.FindDouble(key);
  if (!v || !std::isfinite(*v) || std::trunc(*v) != *v || *v < 0.0 ||
      *v > static_cast<double>(kMaxSafeIntMs)) {
    return 0;
  }
  return static_cast<int64_t>(*v);
}

int64_t NextMonotonicMs(int64_t ts_ms, int64_t max_prior) {
  if (max_prior >= kSyncMaxSafeJsonInt) {
    LOG(WARNING) << "zan sync: updated_at_ms saturated at 2^53-1";
  }
  return SyncSafeNextMonotonicMs(ts_ms, max_prior);
}

std::string NormalizeSpaceProfileId(const base::DictValue& d) {
  const std::string* owner = d.FindString("profileId");
  return (owner && !owner->empty()) ? *owner : std::string("Default");
}

bool SyncValueEqual(const base::Value& a, const base::Value& b);

bool SyncDictEqual(const base::DictValue& a,
                   const base::DictValue& b,
                   bool ignore_top_updated_at) {
  size_t count_a = 0;
  for (const auto [k, va] : a) {
    if (ignore_top_updated_at && k == "updated_at_ms") continue;
    ++count_a;
    const base::Value* vb = b.Find(k);
    if (!vb || !SyncValueEqual(va, *vb)) return false;
  }
  size_t count_b = 0;
  for (const auto [k, vb] : b) {
    if (ignore_top_updated_at && k == "updated_at_ms") continue;
    ++count_b;
  }
  return count_a == count_b;
}

bool SyncValueEqual(const base::Value& a, const base::Value& b) {
  if (a.is_none() || b.is_none()) return a.is_none() && b.is_none();
  if (const auto ba = a.GetIfBool(), bb = b.GetIfBool(); ba || bb) {
    return ba && bb && *ba == *bb;
  }
  if (const auto na = a.GetIfDouble(), nb = b.GetIfDouble(); na || nb) {
    if (!na || !nb) return false;
    if (std::isnan(*na) || std::isnan(*nb)) return false;
    return *na == *nb;
  }
  if (const auto* sa = a.GetIfString(), *sb = b.GetIfString(); sa || sb) {
    return sa && sb && *sa == *sb;
  }
  if (const auto* da = a.GetIfDict(), *db = b.GetIfDict(); da || db) {
    return da && db && SyncDictEqual(*da, *db, /*ignore_top_updated_at=*/false);
  }
  if (const auto* la = a.GetIfList(), *lb = b.GetIfList(); la || lb) {
    if (!la || !lb || la->size() != lb->size()) return false;
    for (size_t i = 0; i < la->size(); ++i) {
      if (!SyncValueEqual((*la)[i], (*lb)[i])) return false;
    }
    return true;
  }
  return false;
}

bool DictContentEqualIgnoringUpdatedAt(const base::DictValue& a,
                                       const base::DictValue& b) {
  return SyncDictEqual(a, b, /*ignore_top_updated_at=*/true);
}

bool BoostDictContentEqualIgnoringUpdatedAtAndMigratedId(
    const base::DictValue& cur,
    const base::DictValue& prev) {
  const std::string cur_key = SyncItemKey("boosts", cur);
  const std::string prev_key = SyncItemKey("boosts", prev);
  if (cur_key == prev_key && IsValidBoostSyncId(cur_key)) {
    base::DictValue cur_n = cur.Clone();
    base::DictValue prev_n = prev.Clone();
    cur_n.Set("id", cur_key);
    prev_n.Set("id", prev_key);
    return DictContentEqualIgnoringUpdatedAt(cur_n, prev_n);
  }
  return DictContentEqualIgnoringUpdatedAt(cur, prev);
}

using SyncIdentity = std::pair<std::string, std::string>;

std::map<SyncIdentity, int64_t> ComputeEffectiveOrders(
    const base::ListValue* list,
    const std::map<SyncIdentity, base::DictValue>& tombs,
    std::string_view key,
    bool is_spaces) {
  std::map<SyncIdentity, int64_t> out;
  if (!list) return out;
  struct Win { int64_t eff = 0; bool is_tomb = false; std::optional<int64_t> ord; };
  std::map<std::string, std::vector<SyncIdentity>> group_order;
  std::map<SyncIdentity, Win> winners;
  auto upsert = [&](const SyncIdentity& id, int64_t eff, bool is_tomb, std::optional<int64_t> ord) {
    auto it = winners.find(id);
    if (it == winners.end()) { group_order[id.first].push_back(id); winners[id] = Win{eff, is_tomb, ord}; }
    else if (eff > it->second.eff || (eff == it->second.eff && is_tomb && !it->second.is_tomb))
      it->second = Win{eff, is_tomb, ord};
  };
  for (const base::Value& v : *list) {
    const base::DictValue* d = v.GetIfDict();
    const std::string ik = d ? SyncItemKey(key, *d) : std::string();
    if (ik.empty()) continue;
    const SyncIdentity id{is_spaces ? NormalizeSpaceProfileId(*d) : std::string(), ik};
    const int64_t del = SafeIntMs(*d, "deleted_at_ms"), upd = SafeIntMs(*d, "updated_at_ms");
    if (del > 0) { upsert(id, upd > del ? upd : del, true, std::nullopt); continue; }
    if (key == "favorites" || key == "pinnedTabs" || key == "archivedTabs") {
      const std::string* url = d->FindString("url");
      if (!url || !ShouldSyncUrl(*url)) continue;
    }
    if (key == "pinnedTabs") {
      std::optional<std::string> wire_sp;
      if (const base::Value* sv = d->Find("spaceId")) {
        const std::string* s = sv->GetIfString();
        if (!s) continue;
        wire_sp = EncodeSyncPinnedTabSpaceId(*s);
      } else {
        const std::string* s = d->FindString("space_id");
        if (!s || s->empty()) continue;
        wire_sp = EncodeSyncPinnedTabSpaceId(*s);
      }
      if (!wire_sp) continue;
    }
    std::optional<int64_t> ord;
    if (const auto r = d->FindDouble("order"); r && std::isfinite(*r) && std::trunc(*r) == *r &&
        *r >= -static_cast<double>(kMaxSafeIntMs) && *r <= static_cast<double>(kMaxSafeIntMs))
      ord = static_cast<int64_t>(*r);
    upsert(id, upd, false, ord);
  }
  for (const auto& [id, td] : tombs) {
    const int64_t del = SafeIntMs(td, "deleted_at_ms"), upd = SafeIntMs(td, "updated_at_ms");
    if (del > 0) upsert(id, upd > del ? upd : del, true, std::nullopt);
  }
  for (const auto& [g, ids] : group_order) {
    std::vector<SyncIdentity> live_ids;
    std::vector<std::optional<int64_t>> explicit_orders;
    for (const SyncIdentity& id : ids) {
      if (const Win& w = winners[id]; !w.is_tomb) { live_ids.push_back(id); explicit_orders.push_back(w.ord); }
    }
    const std::vector<int64_t> eff = ComputeSyncEffectiveOrderIndices(explicit_orders);
    for (size_t i = 0; i < live_ids.size(); ++i) out[live_ids[i]] = eff[i];
  }
  return out;
}

// Stamps per-item `updated_at_ms` on changed/added/reordered items and persists
// bounded `syncTombstones` (30d / 500 FIFO per collection). Never called for sync writes.
void ApplySyncMetadataOnDiff(const base::DictValue* prev,
                             base::DictValue& candidate,
                             const std::vector<const char*>& keys,
                             int64_t now_ms,
                             std::string_view exclude_space_profile_id = "") {
  const int64_t ts_ms = now_ms > 0 ? now_ms : 1;
  base::DictValue tombstones_root;
  if (const base::DictValue* existing_tombs =
          prev ? prev->FindDict("syncTombstones") : nullptr) {
    tombstones_root = existing_tombs->Clone();
  }
  bool any_tombstones = false;
  for (const char* key : keys) {
    const bool is_spaces = std::string_view(key) == "spaces";
    const bool ordered_col = is_spaces || std::string_view(key) == "folders" ||
                             std::string_view(key) == "favorites" ||
                             std::string_view(key) == "pinnedTabs";
    const base::ListValue* prev_list = prev ? prev->FindList(key) : nullptr;
    base::ListValue* cur_list = candidate.FindList(key);
    if (!prev_list && !cur_list && !tombstones_root.FindList(key)) continue;

    using Identity = SyncIdentity;
    auto make_id = [is_spaces](const base::DictValue& d,
                               const std::string& id) -> Identity {
      return is_spaces ? Identity{NormalizeSpaceProfileId(d), id}
                       : Identity{std::string(), id};
    };

    std::map<Identity, const base::DictValue*> prev_by_id;
    if (prev_list) {
      for (const base::Value& v : *prev_list) {
        const base::DictValue* d = v.GetIfDict();
        const std::string item_key = d ? SyncItemKey(key, *d) : std::string();
        if (!item_key.empty()) prev_by_id[make_id(*d, item_key)] = d;
      }
    }

    auto tomb_eff = [](const base::DictValue& td) -> int64_t {
      const int64_t u = SafeIntMs(td, "updated_at_ms");
      const int64_t del = SafeIntMs(td, "deleted_at_ms");
      return u > del ? u : del;
    };

    std::vector<Identity> tomb_order;
    std::map<Identity, base::DictValue> tomb_by_id;
    if (const base::ListValue* tl = tombstones_root.FindList(key)) {
      for (const base::Value& tv : *tl) {
        const base::DictValue* td = tv.GetIfDict();
        const std::string item_key = td ? SyncItemKey(key, *td) : std::string();
        const int64_t del = td ? SafeIntMs(*td, "deleted_at_ms") : 0;
        if (item_key.empty() || del <= 0) continue;
        const Identity ident = make_id(*td, item_key);
        if (is_spaces && !exclude_space_profile_id.empty() &&
            ident.first == exclude_space_profile_id) {
          continue;
        }
        base::DictValue td_copy = td->Clone();
        if (std::string_view(key) == "boosts" &&
            IsValidBoostSyncId(item_key)) {
          td_copy.Set("id", item_key);
        }
        auto existing = tomb_by_id.find(ident);
        if (existing == tomb_by_id.end()) {
          tomb_order.push_back(ident);
          tomb_by_id[ident] = std::move(td_copy);
        } else {
          const int64_t cand_eff = tomb_eff(*td);
          const int64_t prev_eff = tomb_eff(existing->second);
          if (cand_eff > prev_eff ||
              (cand_eff == prev_eff &&
               del > SafeIntMs(existing->second, "deleted_at_ms"))) {
            existing->second = std::move(td_copy);
            if (cand_eff > prev_eff) {
              tomb_order.erase(
                  std::remove(tomb_order.begin(), tomb_order.end(), ident),
                  tomb_order.end());
              tomb_order.push_back(ident);
            }
          }
        }
      }
    }

    const std::map<Identity, int64_t> prev_eff_orders =
        ordered_col ? ComputeEffectiveOrders(prev_list, tomb_by_id, key, is_spaces)
                    : std::map<Identity, int64_t>();

    auto max_prior_for = [&](const Identity& ident) -> int64_t {
      int64_t mp = 0;
      if (auto pit = prev_by_id.find(ident); pit != prev_by_id.end()) {
        const int64_t pu = SafeIntMs(*pit->second, "updated_at_ms");
        const int64_t pd = SafeIntMs(*pit->second, "deleted_at_ms");
        if (pu > mp) mp = pu;
        if (pd > mp) mp = pd;
      }
      if (auto tit = tomb_by_id.find(ident); tit != tomb_by_id.end()) {
        const int64_t te = tomb_eff(tit->second);
        if (te > mp) mp = te;
      }
      return mp;
    };

    std::set<Identity> live_ids, bumped_ids, suppressed_ids;
    if (cur_list) {
      for (base::Value& v : *cur_list) {
        base::DictValue* d = v.GetIfDict();
        const std::string item_key = d ? SyncItemKey(key, *d) : std::string();
        if (item_key.empty()) continue;
        const Identity ident = make_id(*d, item_key);
        live_ids.insert(ident);
        const int64_t prior = max_prior_for(ident);
        auto pit = prev_by_id.find(ident);
        const bool same_content =
            pit != prev_by_id.end() &&
            (std::string_view(key) == "boosts"
                 ? BoostDictContentEqualIgnoringUpdatedAtAndMigratedId(
                       *d, *pit->second)
                 : DictContentEqualIgnoringUpdatedAt(*d, *pit->second));
        if (!same_content) {
          tomb_by_id.erase(ident);
          suppressed_ids.erase(ident);
          d->Set("updated_at_ms",
                 static_cast<double>(NextMonotonicMs(ts_ms, prior)));
          bumped_ids.insert(ident);
        } else {
          if (const base::Value* old_ts = pit->second->Find("updated_at_ms"))
            d->Set("updated_at_ms", old_ts->Clone());
          else
            d->Remove("updated_at_ms");
          if (auto tit = tomb_by_id.find(ident); tit != tomb_by_id.end()) {
            if (SafeIntMs(*pit->second, "updated_at_ms") > tomb_eff(tit->second)) tomb_by_id.erase(tit);
            else suppressed_ids.insert(ident);
          }
        }
      }
      if (!suppressed_ids.empty()) {
        base::ListValue filtered;
        for (base::Value& v : *cur_list) {
          const base::DictValue* d = v.GetIfDict();
          const std::string ik = d ? SyncItemKey(key, *d) : std::string();
          if (!ik.empty() && suppressed_ids.contains(make_id(*d, ik)) && !bumped_ids.contains(make_id(*d, ik))) continue;
          filtered.Append(std::move(v));
        }
        *cur_list = std::move(filtered);
      }
      if (ordered_col) {
        const auto cur_eff_orders =
            ComputeEffectiveOrders(cur_list, tomb_by_id, key, is_spaces);
        for (base::Value& v : *cur_list) {
          base::DictValue* d = v.GetIfDict();
          const std::string ik = d ? SyncItemKey(key, *d) : std::string();
          if (ik.empty()) continue;
          const Identity ident = make_id(*d, ik);
          if (bumped_ids.contains(ident)) continue;
          const auto po = prev_eff_orders.find(ident), co = cur_eff_orders.find(ident);
          const bool in_p = po != prev_eff_orders.end(), in_c = co != cur_eff_orders.end();
          if (in_p != in_c || (in_p && in_c && po->second != co->second)) {
            d->Set("updated_at_ms",
                   static_cast<double>(NextMonotonicMs(ts_ms, max_prior_for(ident))));
            bumped_ids.insert(ident);
          }
        }
      }
    }

    std::vector<Identity> new_tomb_order;
    std::set<Identity> newly_deleted_ids;
    for (const auto& [ident, prev_d] : prev_by_id) {
      if (live_ids.contains(ident)) continue;
      if (is_spaces && !exclude_space_profile_id.empty() &&
          ident.first == exclude_space_profile_id) {
        continue;
      }
      const int64_t prior = max_prior_for(ident);
      const int64_t del_ts = NextMonotonicMs(ts_ms, prior);
      base::DictValue tomb;
      tomb.Set("id", ident.second);
      tomb.Set("deleted_at_ms", static_cast<double>(del_ts));
      if (is_spaces) {
        tomb.Set("profileId", ident.first);
      }
      tomb_by_id[ident] = std::move(tomb);
      newly_deleted_ids.insert(ident);
      new_tomb_order.push_back(ident);
    }

    std::vector<base::DictValue> existing_kept;
    std::vector<int64_t> existing_del_ms;
    for (const Identity& ident : tomb_order) {
      if (newly_deleted_ids.contains(ident)) continue;
      auto it = tomb_by_id.find(ident);
      if (it == tomb_by_id.end()) continue;
      existing_del_ms.push_back(SafeIntMs(it->second, "deleted_at_ms"));
      existing_kept.push_back(std::move(it->second));
    }
    std::vector<base::DictValue> new_kept;
    std::vector<int64_t> new_del_ms;
    for (const Identity& ident : new_tomb_order) {
      auto it = tomb_by_id.find(ident);
      if (it != tomb_by_id.end()) {
        new_del_ms.push_back(SafeIntMs(it->second, "deleted_at_ms"));
        new_kept.push_back(std::move(it->second));
      }
    }
    base::ListValue tlist;
    if (is_spaces) {
      // Bound `spaces` tombstones to 500 per normalized `profileId`, preserving
      // cross-profile relative order.
      std::vector<base::DictValue> live_t;
      std::map<std::string, size_t> prof_counts;
      auto push_unexpired = [&](std::vector<base::DictValue>& src) {
        for (auto& td : src) {
          if (IsSyncTombstoneExpired(SafeIntMs(td, "deleted_at_ms"), ts_ms)) continue;
          ++prof_counts[NormalizeSpaceProfileId(td)];
          live_t.push_back(std::move(td));
        }
      };
      push_unexpired(existing_kept);
      push_unexpired(new_kept);
      for (auto& td : live_t) {
        const std::string p = NormalizeSpaceProfileId(td);
        if (prof_counts[p] > kSyncMaxTombstonesPerCollection) {
          --prof_counts[p];
          continue;
        }
        tlist.Append(std::move(td));
      }
    } else {
      for (size_t idx : ComputeRetainedTombstoneIndices(existing_del_ms, new_del_ms, ts_ms)) {
        tlist.Append(idx < existing_kept.size()
                         ? std::move(existing_kept[idx])
                         : std::move(new_kept[idx - existing_kept.size()]));
      }
    }
    if (!tlist.empty()) {
      tombstones_root.Set(key, std::move(tlist));
      any_tombstones = true;
    } else {
      tombstones_root.Remove(key);
    }
  }
  if (any_tombstones || !tombstones_root.empty()) {
    candidate.Set("syncTombstones", std::move(tombstones_root));
  } else {
    candidate.Remove("syncTombstones");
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
  // Open directly instead of calling base::PathExists(), which collapses
  // EACCES / ENOTDIR on unreadable parent directories into false and would
  // poison the cache as kNotFound (causing the next write to wipe global.json).
  base::File probe(path, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!probe.IsValid()) {
    io_global_status_ =
        (probe.error_details() == base::File::FILE_ERROR_NOT_FOUND)
            ? FileStatus::kNotFound
            : FileStatus::kError;
    io_global_.clear();
    return;
  }
  probe.Close();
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
  base::File probe(path, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!probe.IsValid()) {
    io_profile_status_[profile_id] =
        (probe.error_details() == base::File::FILE_ERROR_NOT_FOUND)
            ? FileStatus::kNotFound
            : FileStatus::kError;
    io_profiles_.erase(profile_id);
    return;
  }
  probe.Close();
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
  out.sync_rev = io_sync_rev_;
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

  const bool skip_sync_meta = patch.FindBool("__skipSyncMeta").value_or(false);
  patch.Remove("__skipSyncMeta");
  if (!skip_sync_meta) {
    patch.Remove("syncTombstones");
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
    if (OnlyInsertReceipts(effective)) {
      out.ok = true;
      out.effective_patch = std::move(effective);
      return out;
    }
  }

  if (!skip_sync_meta) {
    ApplySyncMetadataOnDiff(&io_global_, candidate, {"spaces"},
                            NowSyncEpochMs());
    if (effective.contains("spaces")) {
      if (const base::ListValue* sp = candidate.FindList("spaces")) {
        effective.Set("spaces", sp->Clone());
      } else {
        effective.Remove("spaces");
      }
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
  if (effective.contains("spaces")) BumpSyncRevOnIo("", "spaces");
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

  const bool skip_sync_meta = patch.FindBool("__skipSyncMeta").value_or(false);
  patch.Remove("__skipSyncMeta");
  if (!skip_sync_meta) {
    patch.Remove("syncTombstones");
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
    if ((key == "favorites" || key == "folders" || key == "pinnedTabs" ||
         key == "archivedTabs" || key == "boosts") &&
        !value.GetIfList()) {
      out.error = "invalid_collection_type";
      return out;
    }
    candidate.Set(key, value.Clone());
    effective.Set(key, value.Clone());
  }
  if (ops) {
    std::set<std::string> live_profile_spaces;
    const std::set<std::string>* live_spaces_ptr = nullptr;
    const auto* pin_op = ops->FindDict("pinnedTabs");
    const auto* arch_op = ops->FindDict("archivedTabs");
    if ((pin_op && pin_op->FindBool("requireLiveSpace").value_or(false)) ||
        (arch_op && arch_op->FindBool("requireLiveSpace").value_or(false))) {
      EnsureGlobalLoadedOnIo(root);
      if (io_global_status_ == FileStatus::kError) {
        out.error = "existing_global_unreadable";
        return out;
      }
      if (io_global_status_ == FileStatus::kOk) {
        if (const base::ListValue* gs = io_global_.FindList("spaces")) {
          for (const base::Value& sv : *gs) {
            const base::DictValue* sd = sv.GetIfDict();
            if (!sd || NormalizeSpaceProfileId(*sd) != profile_id) continue;
            if (const std::string* sid = sd->FindString("id");
                sid && !sid->empty())
              live_profile_spaces.insert(*sid);
          }
        }
      }
      live_spaces_ptr = &live_profile_spaces;
    }
    std::string op_err =
        ApplyCollectionOps(candidate, *ops, effective, live_spaces_ptr);
    if (!op_err.empty()) {
      out.error = std::move(op_err);
      return out;
    }
  }
  if (effective.empty() || OnlyInsertReceipts(effective)) {
    out.ok = true;
    out.effective_patch = std::move(effective);
    return out;
  }
  NormalizeProfileCollections(candidate, effective);
  const base::DictValue* prev_prof = io_profiles_.contains(profile_id)
                                         ? &io_profiles_[profile_id]
                                         : nullptr;
  // Single-funnel canonical Boost sync ID assignment (`h-<sha256(norm_host)>`)
  // and cross-host sync-key conflict gate covering all WriteProfileOnIo paths.
  if (base::ListValue* boosts = candidate.FindList("boosts")) {
    std::map<std::string, std::string> sync_key_to_host;
    for (base::Value& bv : *boosts) {
      base::DictValue* bd = bv.GetIfDict();
      std::string raw_host;
      if (bd) {
        if (const std::string* bh = bd->FindString("host");
            bh && !bh->empty()) {
          raw_host = *bh;
        } else if (const std::string* dom = bd->FindString("domain");
                   dom && !dom->empty()) {
          raw_host = *dom;
        }
      }
      const std::string nh =
          raw_host.empty() ? std::string() : NormalizeBoostHost(raw_host);
      if (bd && !nh.empty()) {
        bd->Set("id", BoostSyncIdForHost(nh));
      }
      const std::string sk = bd ? SyncItemKey("boosts", *bd) : std::string();
      if (!nh.empty() && !sk.empty()) {
        auto [it, ins] = sync_key_to_host.emplace(sk, nh);
        if (!ins && it->second != nh) {
          out.error = "boost_id_conflict";
          return out;
        }
      }
    }
  }
  if (!skip_sync_meta) {
    ApplySyncMetadataOnDiff(
        prev_prof, candidate,
        {"favorites", "folders", "pinnedTabs", "archivedTabs", "boosts"},
        NowSyncEpochMs());
    for (const char* k :
         {"favorites", "folders", "pinnedTabs", "archivedTabs", "boosts"}) {
      if (effective.contains(k)) {
        if (const base::ListValue* lst = candidate.FindList(k)) {
          effective.Set(k, lst->Clone());
        } else {
          effective.Remove(k);
        }
      }
    }
    for (const char* k : {"archivedTabs", "pinnedTabs", "favorites"}) {
      const base::ListValue* rem =
          effective.FindList(std::string("__removed_") + k);
      if (!rem) continue;
      const base::DictValue* st = candidate.FindDict("syncTombstones");
      const base::ListValue* tl = st ? st->FindList(k) : nullptr;
      if (!tl) continue;
      base::DictValue tomb_map;
      for (const base::Value& rv : *rem) {
        const std::string* rid = rv.GetIfString();
        if (!rid || rid->empty()) continue;
        for (const base::Value& tv : *tl) {
          const base::DictValue* td = tv.GetIfDict();
          const std::string* tid = td ? td->FindString("id") : nullptr;
          if (tid && *tid == *rid) {
            if (const auto del = td->FindDouble("deleted_at_ms")) {
              base::DictValue rec;
              rec.Set("deleted_at_ms", *del);
              rec.Set("updated_at_ms",
                      td->FindDouble("updated_at_ms").value_or(0.0));
              tomb_map.Set(*rid, std::move(rec));
            }
            break;
          }
        }
      }
      if (!tomb_map.empty()) {
        effective.Set(std::string("__removedTombstone_") + k,
                      std::move(tomb_map));
      }
    }
  }

  if (!CommitProfileOnIo(root, profile_id, std::move(candidate), &out.error)) {
    return out;
  }
  out.wrote_profile = true;
  for (const char* k :
       {"favorites", "folders", "pinnedTabs", "archivedTabs", "boosts"})
    if (effective.contains(k)) BumpSyncRevOnIo(profile_id, k);
  out.ok = true;
  out.effective_patch = std::move(effective);
  return out;
}

void ZanSharedStore::BumpSyncRevOnIo(std::string_view scope,
                                     std::string_view col) {
  const uint64_t rev = ++io_sync_rev_;
  io_col_sync_rev_[{std::string(scope), std::string(col)}] = rev;
}

void ZanSharedStore::RollbackProfileOnIo(const base::FilePath& root,
                                         const std::string& profile_id,
                                         FileStatus prev_status,
                                         const base::DictValue* prev_prof,
                                         const char* op_name,
                                         IoWriteResult* out) {
  bool rb_ok = false;
  if (prev_status == FileStatus::kOk && prev_prof) {
    std::string ignored;
    rb_ok = CommitProfileOnIo(root, profile_id, prev_prof->Clone(), &ignored);
  } else if ((rb_ok = base::DeleteFile(root.AppendASCII("profiles")
                                           .AppendASCII(profile_id + ".json")))) {
    io_profile_status_[profile_id] = FileStatus::kNotFound;
    io_profiles_.erase(profile_id);
  }
  if (!rb_ok) {
    LOG(ERROR) << "ZanSharedStore::" << op_name
               << " rollback failed for profile=" << profile_id
               << "; invalidating caches";
    io_profile_status_.erase(profile_id);
    io_profiles_.erase(profile_id);
    io_global_loaded_ = false;
    io_global_status_ = FileStatus::kError;
    out->left_changed = true;
    io_invalidated_rev_ = ++io_sync_rev_;
  }
}

ZanSharedStore::IoWriteResult ZanSharedStore::MergeSyncedSpacesOnIo(
    base::FilePath root,
    std::string profile_id,
    base::DictValue incoming,
    std::shared_ptr<std::atomic<bool>> cancel_flag,
    std::optional<uint64_t> export_sync_rev,
    std::map<std::string, int64_t> owned_space_min_ts) {
  IoWriteResult out;
  auto col_changed_since_export = [&](std::string_view scope,
                                      std::string_view col) {
    if (!export_sync_rev.has_value()) return false;
    if (io_invalidated_rev_ > *export_sync_rev) return true;
    auto hit = [&](std::string_view s) {
      auto it = io_col_sync_rev_.find({std::string(s), std::string(col)});
      return it != io_col_sync_rev_.end() && it->second > *export_sync_rev;
    };
    return hit(scope) || hit("");
  };
  auto is_cancelled = [&]() { return cancel_flag && cancel_flag->load(std::memory_order_acquire); };
  if (is_cancelled()) { out.error = "cancelled"; return out; }
  if (export_sync_rev.has_value()) {
    if (auto dit = io_profile_deleted_rev_.find(profile_id);
        dit != io_profile_deleted_rev_.end() && *export_sync_rev < dit->second) {
      out.error = "profile_deleted";
      return out;
    }
  }
  EnsureGlobalLoadedOnIo(root);
  if (io_global_status_ == FileStatus::kError) { out.error = "existing_global_unreadable"; return out; }
  EnsureProfileLoadedOnIo(root, profile_id);
  const FileStatus prev_prof_status = io_profile_status_[profile_id];
  if (prev_prof_status == FileStatus::kError) { out.error = "existing_profile_unreadable"; return out; }

  const int64_t now_ms = NowSyncEpochMs();
  const base::DictValue prev_global =
      io_global_status_ == FileStatus::kOk ? io_global_.Clone()
                                           : base::DictValue();
  const base::DictValue prev_prof =
      prev_prof_status == FileStatus::kOk ? io_profiles_[profile_id].Clone()
                                          : base::DictValue();
  base::DictValue global_cand = prev_global.Clone();
  base::DictValue prof_cand = prev_prof.Clone();

  auto opt_order = [](const base::DictValue& d) -> std::optional<int64_t> {
    if (const auto r = d.FindDouble("order");
        r && std::isfinite(*r) && std::trunc(*r) == *r &&
        *r >= -static_cast<double>(kSyncMaxSafeJsonInt) &&
        *r <= static_cast<double>(kSyncMaxSafeJsonInt)) {
      return static_cast<int64_t>(*r);
    }
    return std::nullopt;
  };
  auto is_syncable_url = [](std::string_view col, const base::DictValue& d) {
    if (col != "favorites" && col != "pinnedTabs" && col != "archivedTabs") {
      return true;
    }
    const std::string* u = d.FindString("url");
    return u && ShouldSyncUrl(*u);
  };
  auto dict_eff_ts = [](const base::DictValue& d) {
    return SyncLwwEffectiveTs(SafeIntMs(d, "updated_at_ms"),
                              SafeIntMs(d, "deleted_at_ms"));
  };
  auto remote_beats = [](const base::DictValue& cur,
                         const base::DictValue& cand) {
    return CompareSyncLww(SafeIntMs(cur, "updated_at_ms"),
                          SafeIntMs(cur, "deleted_at_ms"),
                          SafeIntMs(cand, "updated_at_ms"),
                          SafeIntMs(cand, "deleted_at_ms")) ==
           SyncLwwWinner::kRemote;
  };
  auto retain_tombs =
      [&](std::map<std::string, base::DictValue>& tmap) -> base::ListValue {
    std::vector<base::DictValue> vec;
    std::vector<int64_t> effs, dels;
    std::vector<std::string> ids;
    vec.reserve(tmap.size());
    for (auto& [id, td] : tmap) {
      effs.push_back(dict_eff_ts(td));
      dels.push_back(SafeIntMs(td, "deleted_at_ms"));
      ids.push_back(id);
      vec.push_back(std::move(td));
    }
    base::ListValue out_tl;
    for (size_t idx :
         ComputeRetainedTombstoneIndicesForMerge(effs, ids, dels, now_ms)) {
      out_tl.Append(std::move(vec[idx]));
    }
    return out_tl;
  };
  auto dedup_inc = [&](const base::ListValue* list, auto accept_fn) {
    std::vector<std::string> order;
    std::map<std::string, const base::DictValue*> by_id;
    if (!list) return std::make_pair(std::move(order), std::move(by_id));
    for (const base::Value& iv : *list) {
      const base::DictValue* d = iv.GetIfDict();
      const std::string* id = d ? d->FindString("id") : nullptr;
      if (!d || !id || id->empty()) continue;
      const int64_t rd = SafeIntMs(*d, "deleted_at_ms");
      if (rd > 0 && IsSyncTombstoneExpired(rd, now_ms)) continue;
      if (!accept_fn(*id, *d, rd)) continue;
      auto it = by_id.find(*id);
      if (it == by_id.end()) {
        order.push_back(*id);
        by_id[*id] = d;
      } else if (remote_beats(*it->second, *d)) {
        it->second = d;
      }
    }
    return std::make_pair(std::move(order), std::move(by_id));
  };
  auto apply_lww_inc = [&](const std::string& id, const base::DictValue& d,
                           std::map<std::string, base::DictValue>& live_map,
                           std::map<std::string, base::DictValue>& tomb_map,
                           std::set<std::string>& remote_won_set,
                           const std::string* stamp_prof, bool col_changed,
                           bool is_folder = false) {
    const int64_t ru = SafeIntMs(d, "updated_at_ms");
    const int64_t rd = SafeIntMs(d, "deleted_at_ms");
    const bool has_local = live_map.contains(id) || tomb_map.contains(id);
    int64_t lu = live_map.contains(id) ? SafeIntMs(live_map[id], "updated_at_ms")
                                       : 0;
    int64_t ld = 0;
    if (auto tit = tomb_map.find(id);
        tit != tomb_map.end() &&
        CompareSyncLww(lu, ld, SafeIntMs(tit->second, "updated_at_ms"),
                       SafeIntMs(tit->second, "deleted_at_ms")) ==
            SyncLwwWinner::kRemote) {
      lu = SafeIntMs(tit->second, "updated_at_ms");
      ld = SafeIntMs(tit->second, "deleted_at_ms");
    }
    const bool prefer_local = has_local && col_changed;
    if (CompareSyncLww(lu, ld, ru, rd, prefer_local) !=
        SyncLwwWinner::kRemote) {
      if (prefer_local &&
          SyncLwwEffectiveTs(lu, ld) == SyncLwwEffectiveTs(ru, rd)) {
        out.resync_needed = true;
      }
      return false;
    }
    if (rd > 0) {
      live_map.erase(id);
      remote_won_set.erase(id);
      base::DictValue td;
      td.Set("id", id);
      if (stamp_prof) td.Set("profileId", *stamp_prof);
      td.Set("updated_at_ms", static_cast<double>(ru > 0 ? ru : rd));
      td.Set("deleted_at_ms", static_cast<double>(rd));
      tomb_map[id] = std::move(td);
    } else {
      tomb_map.erase(id);
      base::DictValue nl = d.Clone();
      if (is_folder) {
        if (auto local = live_map.find(id); local != live_map.end()) {
          KeepLocalLiveFolderCache(local->second, nl);
        }
      }
      if (stamp_prof) nl.Set("profileId", *stamp_prof);
      nl.Remove("deleted_at_ms");
      live_map[id] = std::move(nl);
      remote_won_set.insert(id);
    }
    return true;
  };

  // 1) Merge `spaces` strictly scoped to `profile_id`: splice `profile_id`
  // items in-place so other profiles' spaces and tombstones stay untouched.
  auto splice_profile_items = [&](const base::ListValue* orig,
                                  std::vector<base::DictValue>&& repl) {
    base::ListValue out_list;
    size_t ri = 0;
    if (orig) {
      for (const base::Value& v : *orig) {
        const base::DictValue* d = v.GetIfDict();
        if (!d) continue;
        if (NormalizeSpaceProfileId(*d) != profile_id) {
          out_list.Append(d->Clone());
        } else if (ri < repl.size()) {
          out_list.Append(std::move(repl[ri++]));
        }
      }
    }
    while (ri < repl.size()) out_list.Append(std::move(repl[ri++]));
    return out_list;
  };
  std::vector<base::DictValue> local_prof_spaces;
  std::set<std::string> other_prof_live_space_ids;
  if (const base::ListValue* gs = prev_global.FindList("spaces")) {
    for (const base::Value& v : *gs) {
      const base::DictValue* d = v.GetIfDict();
      if (!d) continue;
      if (NormalizeSpaceProfileId(*d) == profile_id) {
        local_prof_spaces.push_back(d->Clone());
      } else if (const std::string* oid = d->FindString("id");
                 oid && !oid->empty()) {
        other_prof_live_space_ids.insert(*oid);
      }
    }
  }
  base::DictValue g_tombs =
      prev_global.FindDict("syncTombstones")
          ? prev_global.FindDict("syncTombstones")->Clone()
          : base::DictValue();
  std::vector<const base::DictValue*> raw_sp_tombs;
  std::map<std::string, base::DictValue> sp_tombs;
  std::map<std::string, int64_t> other_prof_tomb_ts;
  if (const base::ListValue* tl = g_tombs.FindList("spaces")) {
    for (const base::Value& tv : *tl) {
      const base::DictValue* td = tv.GetIfDict();
      const std::string* id = td ? td->FindString("id") : nullptr;
      if (!id || id->empty()) continue;
      if (NormalizeSpaceProfileId(*td) != profile_id) {
        const int64_t eff = dict_eff_ts(*td);
        auto [it, ins] = other_prof_tomb_ts.emplace(*id, eff);
        if (!ins && eff > it->second) it->second = eff;
        continue;
      }
      const int64_t del = SafeIntMs(*td, "deleted_at_ms");
      if (del <= 0) continue;
      raw_sp_tombs.push_back(td);
      if (IsSyncTombstoneExpired(del, now_ms)) continue;
      auto it = sp_tombs.find(*id);
      if (it == sp_tombs.end() || remote_beats(it->second, *td)) {
        sp_tombs[*id] = td->Clone();
      }
    }
  }
  std::map<std::string, base::DictValue> live_spaces;
  std::vector<std::string> local_live_sp_ids;
  std::vector<std::optional<int64_t>> local_live_sp_exp;
  std::set<std::string> orig_local_space_ids;
  for (const auto& sp : local_prof_spaces) {
    const std::string* id = sp.FindString("id");
    if (!id || id->empty()) continue;
    orig_local_space_ids.insert(*id);
    bool suppressed = false;
    for (const base::DictValue* td : raw_sp_tombs) {
      if (TextOf(*td, "id") == *id && remote_beats(sp, *td)) {
        suppressed = true;
        break;
      }
    }
    if (suppressed) continue;
    if (auto tit = sp_tombs.find(*id); tit != sp_tombs.end()) {
      sp_tombs.erase(tit);
    }
    if (!live_spaces.contains(*id)) {
      local_live_sp_ids.push_back(*id);
      local_live_sp_exp.push_back(opt_order(sp));
    }
    live_spaces[*id] = sp.Clone();
  }
  std::map<std::string, int64_t> local_sp_eff_order;
  {
    const auto eff = ComputeSyncEffectiveOrderIndices(local_live_sp_exp);
    for (size_t i = 0; i < local_live_sp_ids.size(); ++i) {
      local_sp_eff_order[local_live_sp_ids[i]] = eff[i];
    }
  }
  std::set<std::string> remote_won_sp;
  const bool sp_col_changed =
      col_changed_since_export("global:" + profile_id, "spaces");
  {
    auto [inc_order, inc_dedup] = dedup_inc(
        incoming.FindList("spaces"),
        [&](const std::string& id, const base::DictValue& d, int64_t rd) {
          std::optional<int64_t> ot_ts;
          if (auto it = other_prof_tomb_ts.find(id); it != other_prof_tomb_ts.end()) {
            ot_ts = it->second;
          }
          std::optional<int64_t> auth_ts;
          if (auto it = owned_space_min_ts.find(id); it != owned_space_min_ts.end()) {
            auth_ts = it->second;
          }
          return ShouldAcceptIncomingSpaceAcrossProfiles(
              other_prof_live_space_ids.contains(id), ot_ts,
              orig_local_space_ids.contains(id), rd > 0,
              SafeIntMs(d, "updated_at_ms"), auth_ts);
        });
    for (const std::string& id : inc_order) {
      apply_lww_inc(id, *inc_dedup[id], live_spaces, sp_tombs, remote_won_sp,
                    &profile_id, sp_col_changed);
    }
  }
  if (live_spaces.empty() && !local_prof_spaces.empty()) {
    const base::DictValue* fb = nullptr;
    for (int pass = 0; pass < 2 && !fb; ++pass) {
      for (auto it = local_prof_spaces.rbegin();
           it != local_prof_spaces.rend(); ++it) {
        const std::string* fid = it->FindString("id");
        if (fid && !fid->empty() &&
            (pass == 1 || local_sp_eff_order.contains(*fid))) {
          fb = &(*it);
          break;
        }
      }
    }
    if (fb) {
      const std::string fid = *fb->FindString("id");
      live_spaces[fid] = fb->Clone();
      sp_tombs.erase(fid);
    }
  }
  std::set<std::string> valid_prof_space_ids;
  std::vector<base::DictValue> prof_spaces_vec;
  std::vector<SyncOrderEntry> sp_orders;
  for (auto& [id, sp] : live_spaces) {
    valid_prof_space_ids.insert(id);
    std::optional<int64_t> ord =
        (!remote_won_sp.contains(id) && local_sp_eff_order.contains(id))
            ? std::optional<int64_t>(local_sp_eff_order[id])
            : opt_order(sp);
    sp_orders.push_back({id, ord, 0});
    prof_spaces_vec.push_back(std::move(sp));
  }
  std::vector<base::DictValue> ordered_prof_spaces;
  for (size_t idx : ComputeMergedOrderIndices(sp_orders)) {
    ordered_prof_spaces.push_back(std::move(prof_spaces_vec[idx]));
  }
  base::ListValue final_spaces = splice_profile_items(
      prev_global.FindList("spaces"), std::move(ordered_prof_spaces));
  if (!final_spaces.empty() || prev_global.contains("spaces")) {
    global_cand.Set("spaces", std::move(final_spaces));
  }

  std::map<std::string, int64_t> deleted_space_del_ms;
  for (const std::string& oid : orig_local_space_ids) {
    if (!valid_prof_space_ids.contains(oid)) {
      int64_t sp_del = now_ms;
      if (auto tit = sp_tombs.find(oid); tit != sp_tombs.end()) {
        const int64_t td = SafeIntMs(tit->second, "deleted_at_ms");
        if (td > 0) sp_del = td;
      }
      deleted_space_del_ms[oid] = sp_del;
    }
  }
  if (!deleted_space_del_ms.empty()) {
    const std::string fallback_sid = valid_prof_space_ids.empty()
                                         ? std::string()
                                         : *valid_prof_space_ids.begin();
    if (base::ListValue* rules = global_cand.FindList("atcRules")) {
      base::ListValue kept_rules;
      for (base::Value& rv : *rules) {
        base::DictValue* rd = rv.GetIfDict();
        const std::string* rp = rd ? rd->FindString("targetProfileId") : nullptr;
        const std::string rprof =
            (rp && !rp->empty()) ? *rp : std::string("Default");
        if (rd && rprof == profile_id &&
            deleted_space_del_ms.contains(TextOf(*rd, "targetSpaceId"))) {
          if (!fallback_sid.empty()) {
            rd->Set("targetSpaceId", fallback_sid);
            kept_rules.Append(std::move(rv));
          }
          continue;
        }
        kept_rules.Append(std::move(rv));
      }
      global_cand.Set("atcRules", std::move(kept_rules));
    }
  }
  std::vector<base::DictValue> retained_prof_sp_tombs;
  for (base::Value& tv : retain_tombs(sp_tombs)) {
    if (auto* td = tv.GetIfDict()) {
      retained_prof_sp_tombs.push_back(std::move(*td));
    }
  }
  base::ListValue final_sp_tombs = splice_profile_items(
      g_tombs.FindList("spaces"), std::move(retained_prof_sp_tombs));
  if (!final_sp_tombs.empty()) {
    g_tombs.Set("spaces", std::move(final_sp_tombs));
  } else {
    g_tombs.Remove("spaces");
  }
  if (!g_tombs.empty()) {
    global_cand.Set("syncTombstones", std::move(g_tombs));
  } else {
    global_cand.Remove("syncTombstones");
  }

  // 2) Merge profile LWW collections (`favorites`, `folders`, `pinnedTabs`,
  // `archivedTabs`). `favorites` are profile-scoped and never cascade on space
  // deletion; `boosts` are merged right below via `ResolveSyncBoostMerge`.
  base::DictValue p_tombs =
      prof_cand.FindDict("syncTombstones")
          ? prof_cand.FindDict("syncTombstones")->Clone()
          : base::DictValue();
  std::map<std::string, std::string> valid_folder_spaces;

  auto merge_lww_col = [&](const char* col, bool ordered, bool enforce_fav_cap,
                           bool require_valid_space) {
    const base::ListValue* inc_list = incoming.FindList(col);
    const base::ListValue* cur_list = prof_cand.FindList(col);
    if (!inc_list && !cur_list && !p_tombs.FindList(col)) return;

    std::vector<std::pair<size_t, base::DictValue>> local_unsyncable;
    std::set<std::string> unsyncable_ids, orig_local_ids, remote_won;
    std::map<std::string, std::string> orig_local_space_by_id;
    std::map<std::string, base::DictValue> live, tombs;
    std::vector<const base::DictValue*> raw_tombs;
    std::map<std::string, size_t> rank_map;
    std::vector<std::string> local_live_ids;
    std::vector<std::optional<int64_t>> local_live_exp;
    size_t r = 0;

    if (const base::ListValue* tl = p_tombs.FindList(col)) {
      for (const base::Value& tv : *tl) {
        const base::DictValue* td = tv.GetIfDict();
        const std::string* id = td ? td->FindString("id") : nullptr;
        const int64_t del = td ? SafeIntMs(*td, "deleted_at_ms") : 0;
        if (!id || id->empty() || del <= 0) continue;
        raw_tombs.push_back(td);
        if (IsSyncTombstoneExpired(del, now_ms)) continue;
        auto it = tombs.find(*id);
        if (it == tombs.end() || remote_beats(it->second, *td)) {
          tombs[*id] = td->Clone();
        }
      }
    }
    if (cur_list) {
      size_t cur_idx = 0;
      for (const base::Value& v : *cur_list) {
        const base::DictValue* d = v.GetIfDict();
        if (!d) continue;
        const size_t pos = cur_idx++;
        if (!is_syncable_url(col, *d)) {
          if (const std::string* uid = d->FindString("id");
              uid && !uid->empty()) {
            unsyncable_ids.insert(*uid);
          }
          local_unsyncable.emplace_back(pos, d->Clone());
          continue;
        }
        const std::string* id = d->FindString("id");
        if (!id || id->empty()) continue;
        bool suppressed = false;
        for (const base::DictValue* td : raw_tombs) {
          if (TextOf(*td, "id") == *id && remote_beats(*d, *td)) {
            suppressed = true;
            break;
          }
        }
        if (suppressed) continue;
        if (auto tit = tombs.find(*id); tit != tombs.end()) tombs.erase(tit);
        orig_local_ids.insert(*id);
        if (require_valid_space) {
          const std::string lsid = TextOf(*d, "spaceId");
          if (!lsid.empty()) orig_local_space_by_id[*id] = lsid;
        }
        if (!live.contains(*id)) {
          local_live_ids.push_back(*id);
          local_live_exp.push_back(ordered ? opt_order(*d) : std::nullopt);
          rank_map[*id] = r++;
        }
        live[*id] = d->Clone();
      }
    }
    std::map<std::string, int64_t> local_eff_order;
    if (ordered) {
      const auto eff = ComputeSyncEffectiveOrderIndices(local_live_exp);
      for (size_t i = 0; i < local_live_ids.size(); ++i) {
        local_eff_order[local_live_ids[i]] = eff[i];
      }
    }
    const bool col_changed = col_changed_since_export(profile_id, col);
    {
      auto [inc_order, inc_dedup] = dedup_inc(
          inc_list,
          [&](const std::string& id, const base::DictValue& d, int64_t rd) {
            if (unsyncable_ids.contains(id)) return false;
            if (rd > 0) return true;
            if (!is_syncable_url(col, d)) return false;
            if (require_valid_space) {
              const std::string sid = TextOf(d, "spaceId");
              if (!sid.empty() && !valid_prof_space_ids.contains(sid)) {
                return false;
              }
            }
            return true;
          });
      for (const std::string& id : inc_order) {
        if (apply_lww_inc(id, *inc_dedup[id], live, tombs, remote_won, nullptr,
                          col_changed, std::string_view(col) == "folders") &&
            live.contains(id) && !rank_map.contains(id)) {
          rank_map[id] = r++;
        }
      }
    }
    // Post-LWW space-deletion cascade: newer local items in a deleted space
    // beat stale remote copies in LWW above, then cascade out with a
    // lower-bound tombstone so replayed stale copies cannot resurrect. Also
    // raise tombstones for local items in a deleted space that were deleted by
    // an earlier remote tombstone in the same batch.
    if (require_valid_space && !deleted_space_del_ms.empty()) {
      auto raise_cascade_tomb = [&](const std::string& id, int64_t min_del) {
        int64_t del_ts = min_del;
        int64_t upd_ts = del_ts;
        if (auto tit = tombs.find(id); tit != tombs.end()) {
          const int64_t prev_del = SafeIntMs(tit->second, "deleted_at_ms");
          const int64_t prev_upd = SafeIntMs(tit->second, "updated_at_ms");
          if (prev_del > del_ts) del_ts = prev_del;
          upd_ts = prev_upd > del_ts ? prev_upd : del_ts;
        }
        base::DictValue td;
        td.Set("id", id);
        td.Set("updated_at_ms", static_cast<double>(upd_ts));
        td.Set("deleted_at_ms", static_cast<double>(del_ts));
        tombs[id] = std::move(td);
      };
      for (auto it = live.begin(); it != live.end();) {
        const std::string sid = TextOf(it->second, "spaceId");
        auto dit = deleted_space_del_ms.find(sid);
        if (dit != deleted_space_del_ms.end()) {
          const int64_t item_eff = dict_eff_ts(it->second);
          raise_cascade_tomb(it->first,
                             item_eff > dit->second ? item_eff : dit->second);
          it = live.erase(it);
        } else {
          ++it;
        }
      }
      for (const auto& [oid, osid] : orig_local_space_by_id) {
        if (live.contains(oid)) continue;
        if (auto dit = deleted_space_del_ms.find(osid);
            dit != deleted_space_del_ms.end()) {
          raise_cascade_tomb(oid, dit->second);
        }
      }
      std::erase_if(local_unsyncable, [&](const auto& pair) {
        return deleted_space_del_ms.contains(TextOf(pair.second, "spaceId"));
      });
    }

    auto ord_with = [&](const std::string& id, const base::DictValue& d)
        -> std::optional<int64_t> {
      if (!ordered) return std::nullopt;
      if (!remote_won.contains(id) && local_eff_order.contains(id)) {
        return local_eff_order[id];
      }
      return opt_order(d);
    };
    std::vector<base::DictValue> syncable_out;
    if (enforce_fav_cap) {
      std::vector<std::string> local_ids_v, remote_ids_v, sel_ids;
      std::vector<SyncOrderEntry> lo, ro;
      for (const auto& [id, d] : live) {
        if (orig_local_ids.contains(id)) {
          lo.push_back({id, ord_with(id, d), 0});
          local_ids_v.push_back(id);
        } else {
          ro.push_back({id, opt_order(d), 0});
          remote_ids_v.push_back(id);
        }
      }
      if (local_unsyncable.size() > kMaxFavoritesPerProfile) {
        local_unsyncable.resize(kMaxFavoritesPerProfile);
      }
      const size_t slots = kMaxFavoritesPerProfile - local_unsyncable.size();
      std::vector<base::DictValue> selected;
      auto take_sorted = [&](const auto& ords, const auto& ids) {
        for (size_t idx : ComputeMergedOrderIndices(ords)) {
          if (selected.size() >= slots) break;
          const std::string& id = ids[idx];
          sel_ids.push_back(id);
          selected.push_back(std::move(live[id]));
        }
      };
      take_sorted(lo, local_ids_v);
      take_sorted(ro, remote_ids_v);
      std::vector<SyncOrderEntry> sel_ords;
      for (size_t i = 0; i < sel_ids.size(); ++i) {
        sel_ords.push_back(
            {sel_ids[i], ord_with(sel_ids[i], selected[i]), 0});
      }
      for (size_t idx : ComputeMergedOrderIndices(sel_ords)) {
        syncable_out.push_back(std::move(selected[idx]));
      }
    } else {
      std::vector<base::DictValue> vec;
      std::vector<SyncOrderEntry> ords;
      for (auto& [id, d] : live) {
        ords.push_back({id, ord_with(id, d), ordered ? 0 : rank_map[id]});
        vec.push_back(std::move(d));
      }
      for (size_t idx : ComputeMergedOrderIndices(ords)) {
        syncable_out.push_back(std::move(vec[idx]));
      }
    }
    base::ListValue out_list;
    for (size_t si = 0, ui = 0;
         si < syncable_out.size() || ui < local_unsyncable.size();) {
      if (ui < local_unsyncable.size() &&
          (si >= syncable_out.size() ||
           out_list.size() >= local_unsyncable[ui].first)) {
        out_list.Append(std::move(local_unsyncable[ui++].second));
      } else {
        out_list.Append(std::move(syncable_out[si++]));
      }
    }
    if (std::string_view(col) == "archivedTabs") KeepNewestArchived(&out_list);
    if (std::string_view(col) == "folders") {
      SanitizeFolderParents(out_list);
      valid_folder_spaces = BuildFolderSpaceMap(&out_list);
    }
    if (std::string_view(col) == "pinnedTabs") {
      for (base::Value& pv : out_list) {
        if (base::DictValue* pd = pv.GetIfDict()) {
          const std::string fid = TextOf(*pd, "folderId");
          if (!fid.empty() &&
              !FolderBelongsToSpace(valid_folder_spaces, fid,
                                    TextOf(*pd, "spaceId"))) {
            pd->Set("folderId", "");
          }
        }
      }
    }
    if (!out_list.empty() || prof_cand.contains(col)) {
      prof_cand.Set(col, std::move(out_list));
    }

    base::ListValue tl_out = retain_tombs(tombs);
    if (!tl_out.empty()) {
      p_tombs.Set(col, std::move(tl_out));
    } else {
      p_tombs.Remove(col);
    }
  };

  merge_lww_col("favorites", /*ordered=*/true, /*enforce_fav_cap=*/true,
                /*require_valid_space=*/false);
  merge_lww_col("folders", /*ordered=*/true, /*enforce_fav_cap=*/false,
                /*require_valid_space=*/true);
  merge_lww_col("pinnedTabs", /*ordered=*/true, /*enforce_fav_cap=*/false,
                /*require_valid_space=*/true);
  merge_lww_col("archivedTabs", /*ordered=*/false, /*enforce_fav_cap=*/false,
                /*require_valid_space=*/true);
  bool tab_meta_changed = false;
  if (!deleted_space_del_ms.empty()) {
    if (base::DictValue* meta = prof_cand.FindDict("tabMetaByUrl")) {
      std::vector<std::string> drop_urls;
      for (const auto [url, mv] : *meta) {
        if (const base::DictValue* md = mv.GetIfDict();
            md && deleted_space_del_ms.contains(TextOf(*md, "spaceId"))) {
          drop_urls.push_back(url);
        }
      }
      for (const std::string& u : drop_urls) {
        meta->Remove(u);
        tab_meta_changed = true;
      }
    }
  }

  constexpr const char* kBoostsCol = "boosts";
  constexpr const char* kBoostLegacyTombstonesKey = "__boost_legacy_tombstones";
  const base::ListValue* inc_boosts = incoming.FindList(kBoostsCol);
  const base::ListValue* inc_legacy_boost_tombs =
      incoming.FindList(kBoostLegacyTombstonesKey);
  const base::ListValue* cur_boosts = prof_cand.FindList(kBoostsCol);
  if (inc_boosts || inc_legacy_boost_tombs || cur_boosts ||
      p_tombs.FindList(kBoostsCol)) {
    // Align `css`/`customCss` precedence with `zan_sync_data.cc`:
    // incoming prefers authoritative protocol `css` (fallback `customCss`),
    // while local desktop prefers persisted `customCss` (fallback `css`).
    auto boost_tie_key = [](const base::DictValue& d, bool is_incoming) {
      const std::string* css =
          is_incoming ? d.FindString("css") : d.FindString("customCss");
      if (!css) {
        css = is_incoming ? d.FindString("customCss") : d.FindString("css");
      }
      return MakeSyncBoostStableTieKey(
          TextOf(d, "name"), d.FindBool("enabled").value_or(true),
          css ? std::string_view(*css) : std::string_view(), TextOf(d, "js"));
    };
    // Aligned with `zan_sync_data.cc`: local uses `host -> domain`, incoming
    // uses `domain -> host`; neither falls back to `id` (no `id -> domain`
    // fallback in `schema.pion`).
    auto boost_local_raw_host = [](const base::DictValue& d) {
      if (const std::string* h = d.FindString("host"); h && !h->empty())
        return *h;
      if (const std::string* dom = d.FindString("domain"); dom && !dom->empty())
        return *dom;
      return std::string();
    };
    auto boost_incoming_raw_host = [](const base::DictValue& d) {
      if (const std::string* dom = d.FindString("domain"); dom && !dom->empty())
        return *dom;
      if (const std::string* h = d.FindString("host"); h && !h->empty())
        return *h;
      return std::string();
    };
    auto boost_extra_tie_key = [](const base::DictValue& d) {
      base::DictValue rem = d.Clone();
      for (const char* k :
           {"id", "updated_at_ms", "deleted_at_ms", "host", "domain",
            "customCss", "css", "name", "enabled", "js"}) {
        rem.Remove(k);
      }
      if (rem.empty()) return std::string();
      return base::WriteJson(rem).value_or(std::string());
    };
    std::vector<std::pair<size_t, base::DictValue>> local_unsyncable_boosts;
    std::vector<SyncBoostEntry> local_live_b;
    std::vector<const base::DictValue*> local_live_dicts;
    if (cur_boosts) {
      size_t cur_idx = 0;
      for (const base::Value& v : *cur_boosts) {
        const base::DictValue* d = v.GetIfDict();
        if (!d) continue;
        const size_t pos = cur_idx++;
        const std::string nh = NormalizeBoostHost(boost_local_raw_host(*d));
        if (nh.empty()) {
          local_unsyncable_boosts.emplace_back(pos, d->Clone());
          continue;
        }
        SyncBoostEntry entry;
        entry.id = BoostSyncIdForHost(nh);
        entry.raw_id = TextOf(*d, "id");
        entry.norm_host = nh;
        entry.stable_tie_key = boost_tie_key(*d, /*is_incoming=*/false);
        entry.extra_tie_key = boost_extra_tie_key(*d);
        entry.updated_at_ms = SafeIntMs(*d, "updated_at_ms");
        entry.source_index = local_live_dicts.size();
        entry.from_remote = false;
        local_live_dicts.push_back(d);
        local_live_b.push_back(std::move(entry));
      }
    }
    std::vector<SyncBoostEntry> local_tombs_b;
    if (const base::ListValue* tl = p_tombs.FindList(kBoostsCol)) {
      for (const base::Value& tv : *tl) {
        const base::DictValue* td = tv.GetIfDict();
        const std::string id = td ? SyncItemKey(kBoostsCol, *td) : std::string();
        const int64_t del = td ? SafeIntMs(*td, "deleted_at_ms") : 0;
        if (id.empty() || del <= 0) continue;
        SyncBoostEntry entry;
        entry.id = id;
        entry.raw_id = id;
        entry.updated_at_ms = SafeIntMs(*td, "updated_at_ms");
        entry.deleted_at_ms = del;
        local_tombs_b.push_back(std::move(entry));
      }
    }
    std::vector<SyncBoostEntry> inc_entries_b;
    std::vector<const base::DictValue*> inc_dicts_b;
    if (inc_boosts) {
      for (const base::Value& iv : *inc_boosts) {
        const base::DictValue* d = iv.GetIfDict();
        if (!d) continue;
        const int64_t rd = SafeIntMs(*d, "deleted_at_ms");
        SyncBoostEntry entry;
        entry.updated_at_ms = SafeIntMs(*d, "updated_at_ms");
        entry.deleted_at_ms = rd;
        entry.source_index = inc_dicts_b.size();
        entry.from_remote = true;
        if (rd > 0) {
          const std::string raw_id = TextOf(*d, "id");
          const std::string cid = CanonicalizeBoostTombstoneId(raw_id);
          if (!cid.empty()) {
            entry.id = cid;
          } else if (IsSingleLabelLegacyBoostHostCandidate(raw_id)) {
            entry.id = raw_id;
          } else {
            continue;
          }
          entry.raw_id = raw_id;
        } else {
          entry.norm_host = NormalizeBoostHost(boost_incoming_raw_host(*d));
          if (entry.norm_host.empty()) continue;
          entry.id = BoostSyncIdForHost(entry.norm_host);
          entry.raw_id = TextOf(*d, "id");
          entry.stable_tie_key = boost_tie_key(*d, /*is_incoming=*/true);
          entry.extra_tie_key = boost_extra_tie_key(*d);
        }
        inc_dicts_b.push_back(d);
        inc_entries_b.push_back(std::move(entry));
      }
    }
    if (inc_legacy_boost_tombs) {
      for (const base::Value& iv : *inc_legacy_boost_tombs) {
        const base::DictValue* d = iv.GetIfDict();
        if (!d) continue;
        const int64_t rd = SafeIntMs(*d, "deleted_at_ms");
        const std::string raw_id = TextOf(*d, "id");
        if (rd <= 0 || !IsSingleLabelLegacyBoostHostCandidate(raw_id)) continue;
        SyncBoostEntry entry;
        entry.id = raw_id;
        entry.raw_id = raw_id;
        entry.updated_at_ms = SafeIntMs(*d, "updated_at_ms");
        entry.deleted_at_ms = rd;
        entry.source_index = inc_dicts_b.size();
        entry.from_remote = true;
        inc_dicts_b.push_back(d);
        inc_entries_b.push_back(std::move(entry));
      }
    }
    const SyncBoostMergeResult bres = ResolveSyncBoostMerge(
        local_live_b, local_tombs_b, inc_entries_b, now_ms,
        col_changed_since_export(profile_id, kBoostsCol));
    if (bres.resync_needed) out.resync_needed = true;

    std::vector<base::DictValue> syncable_boosts_out;
    syncable_boosts_out.reserve(bres.winners.size());
    for (const SyncBoostEntry& w : bres.winners) {
      const base::DictValue* src = w.from_remote
                                       ? inc_dicts_b[w.source_index]
                                       : local_live_dicts[w.source_index];
      base::DictValue nl = src->Clone();
      nl.Remove("deleted_at_ms");
      nl.Set("id", w.id);
      nl.Set("host", w.norm_host);
      if (w.from_remote) {
        nl.Set("domain", w.norm_host);
        if (const std::string* css = nl.FindString("css")) {
          nl.Set("customCss", *css);
        }
      } else {
        if (nl.contains("domain") && TextOf(nl, "domain") != w.norm_host)
          nl.Set("domain", w.norm_host);
      }
      syncable_boosts_out.push_back(std::move(nl));
    }
    base::ListValue out_boosts;
    for (size_t si = 0, ui = 0; si < syncable_boosts_out.size() ||
                                ui < local_unsyncable_boosts.size();) {
      if (ui < local_unsyncable_boosts.size() &&
          (si >= syncable_boosts_out.size() ||
           out_boosts.size() >= local_unsyncable_boosts[ui].first)) {
        out_boosts.Append(std::move(local_unsyncable_boosts[ui++].second));
      } else {
        out_boosts.Append(std::move(syncable_boosts_out[si++]));
      }
    }
    if (!out_boosts.empty() || prof_cand.contains(kBoostsCol)) {
      prof_cand.Set(kBoostsCol, std::move(out_boosts));
    }
    base::ListValue bt_out;
    for (const SyncBoostEntry& td : bres.tombstones) {
      base::DictValue d;
      d.Set("id", td.id);
      d.Set("updated_at_ms",
            static_cast<double>(td.updated_at_ms > 0 ? td.updated_at_ms
                                                     : td.deleted_at_ms));
      d.Set("deleted_at_ms", static_cast<double>(td.deleted_at_ms));
      bt_out.Append(std::move(d));
    }
    if (!bt_out.empty()) p_tombs.Set(kBoostsCol, std::move(bt_out));
    else p_tombs.Remove(kBoostsCol);
  }

  if (!p_tombs.empty()) {
    prof_cand.Set("syncTombstones", std::move(p_tombs));
  } else {
    prof_cand.Remove("syncTombstones");
  }
  if (is_cancelled()) {
    out.error = "cancelled";
    return out;
  }

  const bool global_changed = !SyncDictEqual(global_cand, prev_global, false);
  const bool prof_changed = !SyncDictEqual(prof_cand, prev_prof, false);
  if (!global_changed && !prof_changed) {
    out.ok = true;
    return out;
  }

  auto rollback_profile = [&]() {
    if (prof_changed) {
      RollbackProfileOnIo(
          root, profile_id, prev_prof_status,
          prev_prof_status == FileStatus::kOk ? &prev_prof : nullptr,
          "MergeSyncedSpacesOnIo", &out);
    }
  };
  if (prof_changed &&
      !CommitProfileOnIo(root, profile_id, prof_cand.Clone(), &out.error)) {
    return out;
  }
  if (global_changed) {
    if (is_cancelled()) {
      rollback_profile();
      out.error = out.left_changed ? "rollback_failed" : "cancelled";
      return out;
    }
    auto gjson = base::WriteJson(global_cand);
    if (!gjson || gjson->size() > kMaxStateFileBytes ||
        !WriteJsonAtomicallyOnIo(root.AppendASCII("global.json"),
                                 std::move(*gjson))) {
      rollback_profile();
      out.error = "global_update_failed";
      return out;
    }
    io_global_status_ = FileStatus::kOk;
    io_global_ = std::move(global_cand);
    out.global_updated = true;
    if (const base::ListValue* sp = io_global_.FindList("spaces")) {
      out.updated_global_patch.Set("spaces", sp->Clone());
    }
    if (const base::ListValue* r = io_global_.FindList("atcRules")) {
      out.updated_global_patch.Set("atcRules", r->Clone());
    }
  }
  if (prof_changed) {
    auto list_changed = [&](const char* key) {
      const base::Value* a = prev_prof.Find(key);
      const base::Value* b = prof_cand.Find(key);
      if (!a && !b) return false;
      if (!a || !b) return true;
      return !SyncValueEqual(*a, *b);
    };
    for (const char* k :
         {"favorites", "folders", "pinnedTabs", "archivedTabs", kBoostsCol}) {
      if (list_changed(k)) {
        if (const base::ListValue* lst = prof_cand.FindList(k)) {
          out.effective_patch.Set(k, lst->Clone());
        }
      }
    }
    if (tab_meta_changed) {
      if (const base::DictValue* meta = prof_cand.FindDict("tabMetaByUrl")) {
        out.effective_patch.Set("tabMetaByUrl", meta->Clone());
      }
    }
    base::DictValue changed_tombs;
    const base::DictValue* prev_st = prev_prof.FindDict("syncTombstones");
    const base::DictValue* cur_st = prof_cand.FindDict("syncTombstones");
    for (const char* tk :
         {"favorites", "folders", "pinnedTabs", "archivedTabs", kBoostsCol}) {
      const base::Value* a = prev_st ? prev_st->Find(tk) : nullptr;
      const base::Value* b = cur_st ? cur_st->Find(tk) : nullptr;
      const bool same = (!a && !b) || (a && b && SyncValueEqual(*a, *b));
      if (!same) {
        if (b) changed_tombs.Set(tk, b->Clone());
        else changed_tombs.Set(tk, base::ListValue());
      }
    }
    if (!changed_tombs.empty() || out.effective_patch.empty()) {
      out.effective_patch.Set("syncTombstones", std::move(changed_tombs));
    }
  }
  out.ok = true;
  return out;
}

ZanSharedStore::IoWriteResult ZanSharedStore::ClearSyncTombstonesOnIo(
    base::FilePath root,
    std::string profile_id) {
  IoWriteResult out;
  EnsureGlobalLoadedOnIo(root);
  if (io_global_status_ == FileStatus::kError) {
    out.error = "existing_global_unreadable";
    return out;
  }
  EnsureProfileLoadedOnIo(root, profile_id);
  const FileStatus prev_prof_status = io_profile_status_[profile_id];
  if (prev_prof_status == FileStatus::kError) {
    out.error = "existing_profile_unreadable";
    return out;
  }

  const base::DictValue prev_global =
      io_global_status_ == FileStatus::kOk ? io_global_.Clone()
                                           : base::DictValue();
  const base::DictValue prev_prof =
      prev_prof_status == FileStatus::kOk ? io_profiles_[profile_id].Clone()
                                          : base::DictValue();
  base::DictValue global_cand = prev_global.Clone();
  base::DictValue prof_cand = prev_prof.Clone();

  static constexpr const char* kProfileSyncCols[] = {
      "favorites", "folders", "pinnedTabs", "archivedTabs", "boosts"};

  bool prof_tombstones_removed = false;
  std::set<std::string> changed_prof_cols;
  if (prev_prof_status == FileStatus::kOk) {
    prof_tombstones_removed = prof_cand.contains("syncTombstones");
    prof_cand.Remove("syncTombstones");
    if (prof_tombstones_removed) {
      if (const base::DictValue* prev_st = prev_prof.FindDict("syncTombstones")) {
        for (const char* col : kProfileSyncCols) {
          if (prev_st->Find(col)) changed_prof_cols.insert(col);
        }
      }
    }
    for (const char* col : kProfileSyncCols) {
      base::ListValue* lst = prof_cand.FindList(col);
      if (!lst) continue;
      base::ListValue kept;
      bool removed_any = false;
      for (const base::Value& v : *lst) {
        if (const base::DictValue* d = v.GetIfDict();
            d && SafeIntMs(*d, "deleted_at_ms") > 0) {
          removed_any = true;
          continue;
        }
        kept.Append(v.Clone());
      }
      if (removed_any) {
        *lst = std::move(kept);
        changed_prof_cols.insert(col);
      }
    }
  }

  auto resolve_space_owner = [](const base::DictValue& d,
                                std::string* owner_out) -> bool {
    if (const base::Value* raw_owner = d.Find("profileId");
        raw_owner && !raw_owner->is_string()) {
      return false;
    }
    *owner_out = NormalizeSpaceProfileId(d);
    return true;
  };

  bool global_space_tombs_changed = false;
  bool global_spaces_changed = false;
  if (io_global_status_ == FileStatus::kOk) {
    if (const base::Value* st_val = global_cand.Find("syncTombstones")) {
      if (!st_val->is_dict()) {
        out.error = "global_sync_tombstones_corrupt";
        return out;
      }
      base::DictValue* st = global_cand.FindDict("syncTombstones");
      if (const base::Value* sp_val = st->Find("spaces")) {
        const base::ListValue* sp_list_tombs = sp_val->GetIfList();
        if (!sp_list_tombs) {
          out.error = "global_sync_tombstones_corrupt";
          return out;
        }
        base::ListValue kept_tombs;
        for (const base::Value& tv : *sp_list_tombs) {
          const base::DictValue* td = tv.GetIfDict();
          if (!td) {
            out.error = "global_sync_tombstones_corrupt";
            return out;
          }
          std::string owner;
          if (!resolve_space_owner(*td, &owner)) {
            out.error = "global_sync_tombstones_corrupt";
            return out;
          }
          if (owner == profile_id) {
            global_space_tombs_changed = true;
            continue;
          }
          kept_tombs.Append(tv.Clone());
        }
        if (global_space_tombs_changed) {
          if (kept_tombs.empty()) {
            st->Remove("spaces");
            if (st->empty()) {
              global_cand.Remove("syncTombstones");
            }
          } else {
            st->Set("spaces", std::move(kept_tombs));
          }
        }
      }
    }
    if (base::ListValue* sp_list = global_cand.FindList("spaces")) {
      base::ListValue kept_spaces;
      for (const base::Value& sv : *sp_list) {
        if (const base::DictValue* sd = sv.GetIfDict();
            sd && SafeIntMs(*sd, "deleted_at_ms") > 0) {
          std::string owner;
          if (!resolve_space_owner(*sd, &owner)) {
            out.error = "global_spaces_corrupt";
            return out;
          }
          if (owner == profile_id) {
            global_spaces_changed = true;
            continue;
          }
        }
        kept_spaces.Append(sv.Clone());
      }
      if (global_spaces_changed) {
        *sp_list = std::move(kept_spaces);
      }
    }
  }

  const bool prof_changed = prev_prof_status == FileStatus::kOk &&
                            !SyncDictEqual(prof_cand, prev_prof, false);
  const bool global_changed = io_global_status_ == FileStatus::kOk &&
                              !SyncDictEqual(global_cand, prev_global, false);
  if (!prof_changed && !global_changed) {
    out.ok = true;
    return out;
  }

  if (prof_changed &&
      !CommitProfileOnIo(root, profile_id, prof_cand.Clone(), &out.error)) {
    return out;
  }
  if (prof_changed) out.wrote_profile = true;
  if (global_changed) {
    auto gjson = base::WriteJson(global_cand);
    if (!gjson || gjson->size() > kMaxStateFileBytes ||
        !WriteJsonAtomicallyOnIo(root.AppendASCII("global.json"),
                                 std::move(*gjson))) {
      if (prof_changed) {
        RollbackProfileOnIo(
            root, profile_id, prev_prof_status,
            prev_prof_status == FileStatus::kOk ? &prev_prof : nullptr,
            "ClearSyncTombstonesOnIo", &out);
      }
      out.error =
          out.left_changed ? "rollback_failed" : "global_update_failed";
      return out;
    }
    io_global_status_ = FileStatus::kOk;
    io_global_ = std::move(global_cand);
    out.global_updated = true;
    if (global_spaces_changed) {
      if (const base::ListValue* sp = io_global_.FindList("spaces")) {
        out.updated_global_patch.Set("spaces", sp->Clone());
      }
    }
    if (global_space_tombs_changed) {
      if (const base::DictValue* st = io_global_.FindDict("syncTombstones")) {
        out.updated_global_patch.Set("syncTombstones", st->Clone());
      } else {
        out.updated_global_patch.Set("syncTombstones", base::DictValue());
      }
    }
  }

  for (const std::string& col : changed_prof_cols) {
    BumpSyncRevOnIo(profile_id, col);
  }
  if (global_spaces_changed || global_space_tombs_changed) {
    BumpSyncRevOnIo("global:" + profile_id, "spaces");
  }

  if (prof_changed) {
    for (const char* col : kProfileSyncCols) {
      if (!changed_prof_cols.contains(col)) continue;
      const base::Value* a = prev_prof.Find(col);
      const base::Value* b = prof_cand.Find(col);
      const bool same = (!a && !b) || (a && b && SyncValueEqual(*a, *b));
      if (!same) {
        if (const base::ListValue* lst = prof_cand.FindList(col)) {
          out.effective_patch.Set(col, lst->Clone());
        }
      }
    }
    if (prof_tombstones_removed) {
      base::DictValue changed_tombs;
      const base::DictValue* prev_st = prev_prof.FindDict("syncTombstones");
      for (const char* tk : kProfileSyncCols) {
        if (prev_st && prev_st->Find(tk)) {
          changed_tombs.Set(tk, base::ListValue());
        }
      }
      if (!changed_tombs.empty() || out.effective_patch.empty()) {
        out.effective_patch.Set("syncTombstones", std::move(changed_tombs));
      }
    }
  }
  out.ok = true;
  return out;
}

ZanSharedStore::IoWriteResult ZanSharedStore::DeleteProfileOnIo(
    base::FilePath root,
    std::string profile_id,
    std::string fallback_profile_id) {
  IoWriteResult out;

  // Step 1: Ensure global.json is readable & update Space/ATC bindings FIRST so
  // DeleteProfile NEVER reports success while leaving dangling Spaces or ATC
  // rules pointing to a deleted Profile. Keep a backup for rollback if Step 2
  // fails.
  EnsureGlobalLoadedOnIo(root);
  if (io_global_status_ == FileStatus::kError) {
    out.error = "existing_global_unreadable";
    return out;
  }

  const bool has_valid_fallback = !fallback_profile_id.empty() &&
                                  fallback_profile_id != profile_id &&
                                  IsSafeProfileId(fallback_profile_id);

  // Never allow deleting "Default" unless either caller provided a distinct
  // surviving Profile fallback OR global.json explicitly proves at least one
  // remaining Space owned by another Profile.
  if (profile_id == "Default" && !has_valid_fallback) {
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
    bool rebound_survivor_space = false;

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
          continue;
        }
        remaining.Append(item.Clone());
      }
      if (removed_any) {
        if (remaining.empty()) {
          const std::string rebind_target =
              has_valid_fallback
                  ? fallback_profile_id
                  : (profile_id == "Default" ? std::string() : "Default");
          if (rebind_target.empty()) {
            out.error = "cannot_delete_sole_default_profile";
            return out;
          }
          if (!spaces->empty()) {
            if (const auto* first = (*spaces)[0].GetIfDict()) {
              base::DictValue rebound = first->Clone();
              rebound.Set("profileId", rebind_target);
              remaining.Append(std::move(rebound));
              rebound_survivor_space = true;
            }
          }
        }
        candidate.Set("spaces", remaining.Clone());
        out.updated_global_patch.Set("spaces", std::move(remaining));
        global_changed = true;
      }
    }

    if (const base::ListValue* atc_rules = io_global_.FindList("atcRules")) {
      base::ListValue remaining_atc;
      bool removed_atc = false;
      for (const auto& item : *atc_rules) {
        const auto* dict = item.GetIfDict();
        const std::string* target_pid =
            dict ? dict->FindString("targetProfileId") : nullptr;
        if (target_pid && *target_pid == profile_id) {
          removed_atc = true;
          continue;
        }
        remaining_atc.Append(item.Clone());
      }
      if (removed_atc) {
        candidate.Set("atcRules", remaining_atc.Clone());
        out.updated_global_patch.Set("atcRules", std::move(remaining_atc));
        global_changed = true;
      }
    }

    bool has_profile_space_tombs = false;
    if (const base::DictValue* tombs = io_global_.FindDict("syncTombstones")) {
      if (const base::ListValue* st = tombs->FindList("spaces")) {
        for (const base::Value& tv : *st) {
          if (const base::DictValue* td = tv.GetIfDict();
              td && NormalizeSpaceProfileId(*td) == profile_id) {
            has_profile_space_tombs = true;
            global_changed = true;
            break;
          }
        }
      }
    }

    if (global_changed) {
      prev_global_backup = io_global_.Clone();
      // Exclude `profile_id` before 500-cap pruning so the deleted Profile
      // neither keeps stale tombstones nor consumes surviving Profiles' cap;
      // rebound surviving Spaces still get their `updated_at_ms` bumped.
      if (rebound_survivor_space || has_profile_space_tombs) {
        ApplySyncMetadataOnDiff(&io_global_, candidate, {"spaces"},
                                NowSyncEpochMs(), profile_id);
        if (rebound_survivor_space) {
          if (const base::ListValue* sp = candidate.FindList("spaces")) {
            out.updated_global_patch.Set("spaces", sp->Clone());
          }
        }
      }
      auto json = base::WriteJson(candidate);
      if (!json || json->size() > kMaxStateFileBytes ||
          !WriteJsonAtomicallyOnIo(root.AppendASCII("global.json"),
                                   std::move(*json))) {
        out.error = "global_update_failed";
        out.updated_global_patch.clear();
        return out;
      }
      io_global_ = std::move(candidate);
      BumpSyncRevOnIo("", "spaces");
      out.global_updated = true;
    }
  }

  // Step 2: Delete profiles/<id>.json directly (NEVER guard with PathExists(),
  // which returns false on EACCES and would silently report success while
  // leaving the file on disk). base::DeleteFile() returns true on ENOENT /
  // ERROR_FILE_NOT_FOUND / ERROR_PATH_NOT_FOUND and false on EACCES / errors.
  base::FilePath path =
      root.AppendASCII("profiles").AppendASCII(profile_id + ".json");
  if (!base::DeleteFile(path)) {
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
  for (const char* k :
       {"favorites", "folders", "pinnedTabs", "archivedTabs", "boosts"})
    BumpSyncRevOnIo(profile_id, k);
  io_profile_deleted_rev_[profile_id] = io_sync_rev_;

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

  base::FilePath profiles_dir = root.AppendASCII("profiles");
  base::FilePath user_data_dir = root.DirName();
  const bool check_profile_dirs =
      !user_data_dir.empty() && user_data_dir != root;

  // Record OS identities of BOTH optional `Zan/profiles/<live>.json` files AND
  // the actual registered Chromium profile directories `<User Data>/<live>/`.
  // Checking profile directories protects live Profiles whose per-Profile JSON
  // has not been written yet from losing Spaces/ATC rules under case-variant
  // references on APFS/NTFS, while still cleaning genuinely distinct orphans on
  // case-sensitive volumes.
  std::vector<FileIdentity> live_file_identities;
  std::vector<FileIdentity> live_dir_identities;
  for (const std::string& live_id : live_profile_ids) {
    if (!IsSafeProfileId(live_id)) {
      continue;
    }
    FileIdentity fid =
        GetFileIdentityOnIo(profiles_dir.AppendASCII(live_id + ".json"));
    if (fid.status == FileIdentityStatus::kError) {
      out.error = "profiles_dir_scan_failed";
      return out;
    }
    if (fid.status == FileIdentityStatus::kFound) {
      live_file_identities.push_back(fid);
    }
    if (check_profile_dirs) {
      FileIdentity did = GetFileIdentityOnIo(user_data_dir.AppendASCII(live_id));
      if (did.status == FileIdentityStatus::kError) {
        out.error = "profiles_dir_scan_failed";
        return out;
      }
      if (did.status == FileIdentityStatus::kFound) {
        live_dir_identities.push_back(did);
      }
    }
  }

  auto aliases_live_profile = [&](const std::string& candidate_pid,
                                  const base::FilePath& candidate_file_path,
                                  bool* io_error) -> bool {
    FileIdentity cid = GetFileIdentityOnIo(candidate_file_path);
    if (cid.status == FileIdentityStatus::kError) {
      *io_error = true;
      return false;
    }
    if (cid.status == FileIdentityStatus::kFound) {
      for (const auto& lid : live_file_identities) {
        if (cid.SameAs(lid)) {
          return true;
        }
      }
    }
    if (check_profile_dirs && !live_dir_identities.empty()) {
      FileIdentity cdid =
          GetFileIdentityOnIo(user_data_dir.AppendASCII(candidate_pid));
      if (cdid.status == FileIdentityStatus::kError) {
        *io_error = true;
        return false;
      }
      if (cdid.status == FileIdentityStatus::kFound) {
        for (const auto& ldid : live_dir_identities) {
          if (cdid.SameAs(ldid)) {
            return true;
          }
        }
      }
    }
    return false;
  };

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
          bool io_err = false;
          if (aliases_live_profile(
                  owner_id, profiles_dir.AppendASCII(owner_id + ".json"),
                  &io_err)) {
            continue;
          }
          if (io_err) {
            out.error = "profiles_dir_scan_failed";
            return out;
          }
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
          bool io_err = false;
          if (aliases_live_profile(
                  *tpid, profiles_dir.AppendASCII(*tpid + ".json"), &io_err)) {
            continue;
          }
          if (io_err) {
            out.error = "profiles_dir_scan_failed";
            return out;
          }
          orphans.insert(*tpid);
        }
      }
    }
  }

  // Enumerate `profiles/` directly WITHOUT DirectoryExists() and WITHOUT a
  // `*.json` glob so unreadable parent dirs surface FILE_ERROR_ACCESS_DENIED
  // and existing empty `profiles/` dirs on Windows return FILE_OK instead of
  // ERROR_FILE_NOT_FOUND. Only accept exact lowercase `.json` files that
  // round-trip to `profiles/<pid>.json` on both case-sensitive and
  // case-insensitive volumes.
  base::FileEnumerator iter(
      profiles_dir, /*recursive=*/false, base::FileEnumerator::FILES,
      FILE_PATH_LITERAL(""),
      base::FileEnumerator::FolderSearchPolicy::MATCH_ONLY,
      base::FileEnumerator::ErrorPolicy::STOP_ENUMERATION);
  for (base::FilePath p = iter.Next(); !p.empty(); p = iter.Next()) {
    if (p.FinalExtension() != FILE_PATH_LITERAL(".json")) {
      continue;
    }
    const std::string pid = p.RemoveExtension().BaseName().AsUTF8Unsafe();
    if (!IsSafeProfileId(pid) || live_profile_ids.contains(pid)) {
      continue;
    }
    bool io_err = false;
    if (aliases_live_profile(pid, p, &io_err)) {
      continue;
    }
    if (io_err) {
      out.error = "profiles_dir_scan_failed";
      return out;
    }
    orphans.insert(pid);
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
  auto populate_global_patch = [&]() {
    if (any_global_updated && io_global_status_ == FileStatus::kOk) {
      out.global_updated = true;
      if (const base::ListValue* spaces = io_global_.FindList("spaces")) {
        out.updated_global_patch.Set("spaces", spaces->Clone());
      }
      if (const base::ListValue* atc = io_global_.FindList("atcRules")) {
        out.updated_global_patch.Set("atcRules", atc->Clone());
      }
    }
  };
  for (const std::string& orphan_pid : orphans) {
    IoWriteResult step = DeleteProfileOnIo(root, orphan_pid, survivor);
    if (step.global_updated) {
      any_global_updated = true;
    }
    if (!step.ok) {
      out.error = std::move(step.error);
      populate_global_patch();
      return out;
    }
  }

  populate_global_patch();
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
  std::set<std::string> matched_pids;
  base::ListValue remaining;
  // What this delete removes, for ZanSharedStore::RestoreSpace to put back.
  base::DictValue snapshot;
  base::ListValue snap_atc_rules;
  for (const auto& item : *spaces) {
    const auto* dict = item.GetIfDict();
    const std::string* sid = dict ? dict->FindString("id") : nullptr;
    if (sid && *sid == space_id) {
      found_target = true;
      const std::string owner_pid = NormalizeSpaceProfileId(*dict);
      matched_pids.insert(owner_pid);
      if (matched_pids.size() > 1) {
        out.error = "ambiguous_space_id";
        return out;
      }
      snapshot.Set("space", dict->Clone());
      snapshot.Set("index", static_cast<int>(remaining.size()));
      target_owner_pid = owner_pid;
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

  // Step 1: Remove folders (including nested subfolders), tabMetaByUrl entries,
  // and archivedTabs belonging to the deleted Space in its ACTUAL owner Profile
  // on disk (even when triggered from another Profile). Global Favorites are
  // profile-scoped and remain untouched.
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
      const bool prof_changed =
          TakeSpaceOutOfProfile(space_id, prof_candidate, &snapshot);
      if (prof_changed) {
        ApplySyncMetadataOnDiff(
            &io_profiles_[target_owner_pid], prof_candidate,
            {"favorites", "folders", "pinnedTabs", "archivedTabs", "boosts"},
            NowSyncEpochMs());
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
  if (const auto* rules = io_global_.FindList("atcRules")) {
    base::ListValue keep;
    for (const auto& rule : *rules) {
      const auto* dict = rule.GetIfDict();
      const auto* target = dict ? dict->FindString("targetSpaceId") : nullptr;
      if (!target || *target != space_id) {
        keep.Append(rule.Clone());
      } else {
        snap_atc_rules.Append(rule.Clone());
      }
    }
    if (keep.size() != rules->size()) {
      global_candidate.Set("atcRules", keep.Clone());
      out.updated_global_patch.Set("atcRules", std::move(keep));
    }
  }
  ApplySyncMetadataOnDiff(&io_global_, global_candidate, {"spaces"},
                          NowSyncEpochMs());
  auto gjson = base::WriteJson(global_candidate);
  if (!gjson || gjson->size() > kMaxStateFileBytes ||
      !WriteJsonAtomicallyOnIo(root.AppendASCII("global.json"),
                               std::move(*gjson))) {
    if (prev_profile_backup && !owner_profile_path.empty()) {
      RollbackProfileOnIo(root, target_owner_pid, FileStatus::kOk,
                          &*prev_profile_backup, "DeleteSpaceOnIo", &out);
    }
    out.error = "global_update_failed";
    return out;
  }
  io_global_ = std::move(global_candidate);
  BumpSyncRevOnIo("global:" + target_owner_pid, "spaces");
  for (const char* k : {"folders", "pinnedTabs", "archivedTabs"})
    BumpSyncRevOnIo(target_owner_pid, k);
  out.ok = true;
  out.global_updated = true;
  out.updated_global_patch.Set("spaces", std::move(remaining));
  out.updated_global_patch.Set("deletedSpaceId", space_id);
  out.updated_global_patch.Set("fallbackSpaceId", fallback_space_id);
  out.updated_global_patch.Set("ownerProfileId", target_owner_pid);
  snapshot.Set("ownerProfileId", target_owner_pid);
  snapshot.Set("atcRules", std::move(snap_atc_rules));
  out.deleted_snapshot = std::move(snapshot);
  return out;
}

ZanSharedStore::IoWriteResult ZanSharedStore::RestoreSpaceOnIo(
    base::FilePath root,
    base::DictValue snapshot) {
  IoWriteResult out;
  const base::DictValue* space = snapshot.FindDict("space");
  const std::string* space_id = space ? space->FindString("id") : nullptr;
  const std::string* owner = snapshot.FindString("ownerProfileId");
  if (!space_id || space_id->empty() || !owner || !IsSafeProfileId(*owner)) {
    out.error = "invalid_snapshot";
    return out;
  }
  EnsureGlobalLoadedOnIo(root);
  if (io_global_status_ != FileStatus::kOk) {
    out.error = "existing_global_unreadable";
    return out;
  }
  const base::ListValue* spaces = io_global_.FindList("spaces");
  if (!spaces) {
    out.error = "existing_global_unreadable";
    return out;
  }
  for (const auto& item : *spaces) {
    const auto* dict = item.GetIfDict();
    const std::string* sid = dict ? dict->FindString("id") : nullptr;
    if (sid && *sid == *space_id) {
      out.error = "space_exists";
      return out;
    }
  }
  // The Space comes back to the Profile it was in. A Profile with no state file
  // yet (nothing of it was ever saved) had nothing taken from it either; one
  // whose file cannot be read is left alone.
  EnsureProfileLoadedOnIo(root, *owner);
  auto st_it = io_profile_status_.find(*owner);
  if (st_it != io_profile_status_.end() && st_it->second == FileStatus::kError) {
    out.error = "owner_profile_unreadable";
    return out;
  }
  const bool has_profile_file =
      st_it != io_profile_status_.end() && st_it->second == FileStatus::kOk;

  // Step 1: the owner Profile's folders, tabMetaByUrl and archivedTabs.
  base::DictValue prof_candidate =
      has_profile_file ? io_profiles_[*owner].Clone() : base::DictValue();
  base::DictValue prof_patch;
  if (const std::string made = TextOf(snapshot, "madeFolderId");
      !made.empty()) {
    out.updated_global_patch.Set("spaceId", *space_id);
    out.updated_global_patch.Set("folderId", made);
    out.updated_global_patch.Set("ownerProfileId", *owner);
    // (gone with the Space that held it to another Profile, or deleted: what
    // was in it is there, or in that deletion's undo, and not to be had twice)
    if (!KeepWhatIsStillInMadeFolder(prof_candidate, &snapshot)) {
      out.error = "folder_not_found";
      return out;
    }
    prof_patch = TakeMadeFolderOutOfProfile(snapshot, prof_candidate);
  }
  base::DictValue put = PutSpaceIntoProfile(snapshot, prof_candidate);
  for (const auto [k, v] : put) {
    prof_patch.Set(k, v.Clone());
  }
  std::optional<base::DictValue> prev_profile_backup;
  base::FilePath owner_profile_path;
  if (!prof_patch.empty()) {
    for (const auto [k, v] : prof_patch) {
      prof_candidate.Set(k, v.Clone());
    }
    ApplySyncMetadataOnDiff(
        has_profile_file ? &io_profiles_[*owner] : nullptr, prof_candidate,
        {"favorites", "folders", "pinnedTabs", "archivedTabs", "boosts"},
        NowSyncEpochMs());
    auto pjson = base::WriteJson(prof_candidate);
    owner_profile_path =
        root.AppendASCII("profiles").AppendASCII(*owner + ".json");
    if (!pjson || pjson->size() > kMaxStateFileBytes ||
        !WriteJsonAtomicallyOnIo(owner_profile_path, std::move(*pjson))) {
      out.error = "owner_profile_update_failed";
      return out;
    }
    if (has_profile_file) {
      prev_profile_backup = io_profiles_[*owner].Clone();
    }
    io_profile_status_[*owner] = FileStatus::kOk;
    io_profiles_[*owner] = std::move(prof_candidate);
  }

  // Step 2: global.json; the owner Profile rolled back on failure.
  base::ListValue restored_spaces = spaces->Clone();
  const int was_at = snapshot.FindInt("index").value_or(0);
  const size_t want = was_at > 0 ? static_cast<size_t>(was_at) : 0;
  const size_t at =
      want < restored_spaces.size() ? want : restored_spaces.size();
  restored_spaces.Insert(restored_spaces.begin() + static_cast<ptrdiff_t>(at),
                         base::Value(space->Clone()));
  base::DictValue global_candidate = io_global_.Clone();
  global_candidate.Set("spaces", restored_spaces.Clone());
  out.updated_global_patch.Set("spaces", std::move(restored_spaces));
  if (const base::ListValue* gone = snapshot.FindList("atcRules");
      gone && !gone->empty()) {
    base::ListValue rules;
    if (const base::ListValue* live = io_global_.FindList("atcRules")) {
      rules = live->Clone();
    }
    for (const base::Value& rule : *gone) {
      // (turned into a folder, the Space left it to the one that holds it)
      const std::string id = TextOf(rule, "id");
      const auto same = std::ranges::find_if(rules, [&](const base::Value& it) {
        return !id.empty() && TextOf(it, "id") == id;
      });
      if (same != rules.end()) {
        *same = rule.Clone();
      } else {
        rules.Append(rule.Clone());
      }
    }
    global_candidate.Set("atcRules", rules.Clone());
    out.updated_global_patch.Set("atcRules", std::move(rules));
  }
  ApplySyncMetadataOnDiff(&io_global_, global_candidate, {"spaces"},
                          NowSyncEpochMs());
  auto gjson = base::WriteJson(global_candidate);
  if (!gjson || gjson->size() > kMaxStateFileBytes ||
      !WriteJsonAtomicallyOnIo(root.AppendASCII("global.json"),
                               std::move(*gjson))) {
    if (!owner_profile_path.empty()) {
      RollbackProfileOnIo(root, *owner,
                          has_profile_file ? FileStatus::kOk : FileStatus::kNotFound,
                          prev_profile_backup ? &*prev_profile_backup : nullptr,
                          "RestoreSpaceOnIo", &out);
    }
    out.error = "global_update_failed";
    return out;
  }
  io_global_ = std::move(global_candidate);
  BumpSyncRevOnIo("global:" + *owner, "spaces");
  for (const char* k : {"folders", "pinnedTabs", "archivedTabs"})
    BumpSyncRevOnIo(*owner, k);
  out.ok = true;
  out.global_updated = true;
  out.restored_profile_id = *owner;
  out.restored_profile_patch = std::move(prof_patch);
  return out;
}

ZanSharedStore::IoWriteResult ZanSharedStore::SetSpaceProfileOnIo(
    base::FilePath root,
    std::string space_id,
    std::string profile_id) {
  IoWriteResult out;
  EnsureGlobalLoadedOnIo(root);
  const base::ListValue* spaces = io_global_status_ == FileStatus::kOk
                                      ? io_global_.FindList("spaces")
                                      : nullptr;
  if (!spaces) {
    out.error = io_global_status_ == FileStatus::kError
                    ? "existing_global_unreadable"
                    : "space_not_found";
    return out;
  }
  const auto owner_of = [](const base::DictValue& space) {
    const std::string* pid = space.FindString("profileId");
    return pid && !pid->empty() ? *pid : std::string("Default");
  };
  std::string from;
  std::string fallback_space_id;
  for (const base::Value& item : *spaces) {
    const base::DictValue* dict = item.GetIfDict();
    const std::string* sid = dict ? dict->FindString("id") : nullptr;
    if (sid && *sid == space_id) {
      from = owner_of(*dict);
    }
  }
  if (from.empty() || !IsSafeProfileId(from)) {
    out.error = "space_not_found";
    return out;
  }
  if (from == profile_id) {
    out.error = "same_profile";
    return out;
  }
  for (const base::Value& item : *spaces) {
    const base::DictValue* dict = item.GetIfDict();
    const std::string* sid = dict ? dict->FindString("id") : nullptr;
    if (sid && !sid->empty() && *sid != space_id && owner_of(*dict) == from) {
      fallback_space_id = *sid;
      break;
    }
  }
  // (as DeleteSpaceOnIo: a Profile keeps a Space, for its tabs to be in)
  if (fallback_space_id.empty()) {
    out.error = "cannot_move_last_space";
    return out;
  }
  for (const std::string& pid : {from, profile_id}) {
    EnsureProfileLoadedOnIo(root, pid);
    if (io_profile_status_[pid] == FileStatus::kError) {
      out.error = "owner_profile_unreadable";
      return out;
    }
  }

  const FileStatus prev_to_status = io_profile_status_[profile_id];
  const bool from_has_file = io_profile_status_[from] == FileStatus::kOk;
  const bool to_had_file = prev_to_status == FileStatus::kOk;
  base::DictValue from_state =
      from_has_file ? io_profiles_[from].Clone() : base::DictValue();
  base::DictValue to_state =
      to_had_file ? io_profiles_[profile_id].Clone() : base::DictValue();
  base::DictValue snapshot;
  const bool took = TakeSpaceOutOfProfile(space_id, from_state, &snapshot);
  if (const base::ListValue* moving_pins = snapshot.FindList("pinnedTabs")) {
    if (const base::ListValue* dest_pins = to_state.FindList("pinnedTabs")) {
      auto str_field = [](const base::DictValue* d, const char* k) {
        const std::string* s = d ? d->FindString(k) : nullptr;
        return s ? std::string_view(*s) : std::string_view();
      };
      std::map<std::string_view, const base::DictValue*> dest_by_id;
      for (const base::Value& dv : *dest_pins) {
        const base::DictValue* dd = dv.GetIfDict();
        const std::string_view did = str_field(dd, "id");
        if (!did.empty()) {
          dest_by_id[did] = dd;
        }
      }
      for (const base::Value& mv : *moving_pins) {
        const base::DictValue* md = mv.GetIfDict();
        const std::string_view mid = str_field(md, "id");
        if (mid.empty()) continue;
        auto dit = dest_by_id.find(mid);
        if (dit == dest_by_id.end()) continue;
        const base::DictValue* dd = dit->second;
        if (str_field(dd, "spaceId") != str_field(md, "spaceId") ||
            str_field(dd, "folderId") != str_field(md, "folderId") ||
            str_field(dd, "url") != str_field(md, "url") ||
            str_field(dd, "name") != str_field(md, "name") ||
            str_field(dd, "title") != str_field(md, "title")) {
          out.error = "pin_id_conflict";
          return out;
        }
      }
    }
  }
  base::DictValue to_patch = PutSpaceIntoProfile(snapshot, to_state);

  base::DictValue global_candidate = io_global_.Clone();
  for (base::Value& item : *global_candidate.FindList("spaces")) {
    base::DictValue* dict = item.GetIfDict();
    const std::string* sid = dict ? dict->FindString("id") : nullptr;
    if (sid && *sid == space_id) {
      dict->Set("profileId", profile_id);
    }
  }
  if (base::ListValue* rules = global_candidate.FindList("atcRules")) {
    for (base::Value& item : *rules) {
      base::DictValue* dict = item.GetIfDict();
      const std::string* sid = dict ? dict->FindString("targetSpaceId") : nullptr;
      if (sid && *sid == space_id) {
        dict->Set("targetProfileId", profile_id);
      }
    }
  }

  // Added where it goes before it is taken from where it was, so that a write
  // cut short in between leaves it twice and never nowhere. One that fails is
  // rolled back.
  const base::DictValue to_before = to_state.Clone();
  const bool wrote_to = !to_patch.empty();
  if (wrote_to) {
    for (const auto [k, v] : to_patch) {
      to_state.Set(k, v.Clone());
    }
    ApplySyncMetadataOnDiff(
        to_had_file ? &io_profiles_[profile_id] : nullptr, to_state,
        {"favorites", "folders", "pinnedTabs", "archivedTabs", "boosts"},
        NowSyncEpochMs());
    if (!CommitProfileOnIo(root, profile_id, std::move(to_state),
                           &out.error)) {
      return out;
    }
  }
  const auto put_back = [&] {
    if (wrote_to) {
      RollbackProfileOnIo(root, profile_id, prev_to_status,
                          to_had_file ? &to_before : nullptr,
                          "SetSpaceProfileOnIo", &out);
    }
  };
  const auto write_global = [&](const base::DictValue& state) {
    auto json = base::WriteJson(state);
    return json && json->size() <= kMaxStateFileBytes &&
           WriteJsonAtomicallyOnIo(root.AppendASCII("global.json"),
                                   std::move(*json));
  };
  ApplySyncMetadataOnDiff(&io_global_, global_candidate, {"spaces"},
                          NowSyncEpochMs());
  if (!write_global(global_candidate)) {
    put_back();
    out.error = "global_update_failed";
    return out;
  }
  if (took) {
    ApplySyncMetadataOnDiff(
        from_has_file ? &io_profiles_[from] : nullptr, from_state,
        {"favorites", "folders", "pinnedTabs", "archivedTabs", "boosts"},
        NowSyncEpochMs());
  }
  if (took &&
      !CommitProfileOnIo(root, from, std::move(from_state), &out.error)) {
    if (write_global(io_global_)) {
      put_back();
    } else {
      io_global_ = std::move(global_candidate);
      out.left_changed = true;
      io_invalidated_rev_ = ++io_sync_rev_;
    }
    return out;
  }
  io_global_ = std::move(global_candidate);
  BumpSyncRevOnIo("", "spaces");
  for (const char* k : {"folders", "pinnedTabs", "archivedTabs"}) {
    BumpSyncRevOnIo(from, k);
    BumpSyncRevOnIo(profile_id, k);
  }
  out.ok = true;
  out.global_updated = true;
  out.updated_global_patch.Set("spaces", io_global_.FindList("spaces")->Clone());
  out.updated_global_patch.Set("spaceId", space_id);
  out.updated_global_patch.Set("fallbackSpaceId", fallback_space_id);
  out.updated_global_patch.Set("fromProfileId", from);
  out.updated_global_patch.Set("toProfileId", profile_id);
  if (const base::ListValue* pins = snapshot.FindList("pinnedTabs")) {
    out.updated_global_patch.Set("movedPins", pins->Clone());
  }
  return out;
}

ZanSharedStore::IoWriteResult ZanSharedStore::MoveSpaceIntoFolderOnIo(
    base::FilePath root,
    std::string space_id,
    std::string to_space_id,
    std::string folder_id) {
  IoWriteResult out;
  EnsureGlobalLoadedOnIo(root);
  const base::ListValue* spaces = io_global_status_ == FileStatus::kOk
                                      ? io_global_.FindList("spaces")
                                      : nullptr;
  if (!spaces) {
    out.error = io_global_status_ == FileStatus::kError
                    ? "existing_global_unreadable"
                    : "space_not_found";
    return out;
  }
  const auto owner_of = [](const base::DictValue& space) {
    const std::string pid = TextOf(space, "profileId");
    return pid.empty() ? std::string("Default") : pid;
  };
  base::DictValue snapshot;
  base::ListValue remaining;
  std::string name;
  std::string owner;
  std::string to_owner;
  for (const base::Value& item : *spaces) {
    const base::DictValue* dict = item.GetIfDict();
    const std::string sid = TextOf(item, "id");
    if (!sid.empty() && sid == space_id && owner.empty()) {
      snapshot.Set("space", dict->Clone());
      snapshot.Set("index", static_cast<int>(remaining.size()));
      name = TextOf(*dict, "name");
      owner = owner_of(*dict);
      continue;
    }
    if (!sid.empty() && sid == to_space_id) {
      to_owner = owner_of(*dict);
    }
    remaining.Append(item.Clone());
  }
  if (owner.empty() || to_owner.empty() || !IsSafeProfileId(owner)) {
    out.error = "space_not_found";
    return out;
  }
  if (owner != to_owner) {
    out.error = "space_of_another_profile";
    return out;
  }
  EnsureProfileLoadedOnIo(root, owner);
  if (io_profile_status_[owner] == FileStatus::kError) {
    out.error = "owner_profile_unreadable";
    return out;
  }
  const FileStatus prev_owner_status = io_profile_status_[owner];
  const base::DictValue before = prev_owner_status == FileStatus::kOk
                                     ? io_profiles_[owner].Clone()
                                     : base::DictValue();
  base::DictValue prof_candidate = before.Clone();
  TakeSpaceOutOfProfile(space_id, prof_candidate, &snapshot);
  base::DictValue prof_patch = PutSpaceIntoProfile(
      SpaceSnapshotAsFolder(snapshot, name, to_space_id, folder_id),
      prof_candidate);
  for (const auto [k, v] : prof_patch) {
    prof_candidate.Set(k, v.Clone());
  }

  base::DictValue global_candidate = io_global_.Clone();
  global_candidate.Set("spaces", remaining.Clone());
  base::ListValue snap_rules;
  if (base::ListValue* rules = global_candidate.FindList("atcRules")) {
    for (base::Value& rule : *rules) {
      base::DictValue* dict = rule.GetIfDict();
      if (dict && TextOf(*dict, "targetSpaceId") == space_id) {
        snap_rules.Append(dict->Clone());
        dict->Set("targetSpaceId", to_space_id);
      }
    }
    if (!snap_rules.empty()) {
      out.updated_global_patch.Set("atcRules", rules->Clone());
    }
  }

  ApplySyncMetadataOnDiff(
      &before, prof_candidate,
      {"favorites", "folders", "pinnedTabs", "archivedTabs", "boosts"},
      NowSyncEpochMs());
  if (!CommitProfileOnIo(root, owner, std::move(prof_candidate),
                         &out.error)) {
    return out;
  }
  ApplySyncMetadataOnDiff(&io_global_, global_candidate, {"spaces"},
                          NowSyncEpochMs());
  auto gjson = base::WriteJson(global_candidate);
  if (!gjson || gjson->size() > kMaxStateFileBytes ||
      !WriteJsonAtomicallyOnIo(root.AppendASCII("global.json"),
                               std::move(*gjson))) {
    RollbackProfileOnIo(root, owner, prev_owner_status,
                        prev_owner_status == FileStatus::kOk ? &before : nullptr,
                        "MoveSpaceIntoFolderOnIo", &out);
    out.error = "global_update_failed";
    return out;
  }
  io_global_ = std::move(global_candidate);
  BumpSyncRevOnIo("global:" + owner, "spaces");
  for (const char* k : {"folders", "pinnedTabs", "archivedTabs"})
    BumpSyncRevOnIo(owner, k);
  out.ok = true;
  out.global_updated = true;
  out.updated_global_patch.Set("spaces", std::move(remaining));
  out.updated_global_patch.Set("spaceId", space_id);
  out.updated_global_patch.Set("toSpaceId", to_space_id);
  out.updated_global_patch.Set("folderId", folder_id);
  out.updated_global_patch.Set("ownerProfileId", owner);
  out.updated_global_patch.Set("profile", std::move(prof_patch));
  snapshot.Set("ownerProfileId", owner);
  snapshot.Set("madeFolderId", folder_id);
  snapshot.Set("atcRules", std::move(snap_rules));
  out.deleted_snapshot = std::move(snapshot);
  return out;
}

bool ZanSharedStore::CommitProfileOnIo(const base::FilePath& root,
                                       const std::string& profile_id,
                                       base::DictValue candidate,
                                       std::string* error) {
  auto json = base::WriteJson(candidate);
  if (!json) {
    *error = "json_serialize_failed";
    return false;
  }
  if (json->size() > kMaxStateFileBytes) {
    *error = "payload_too_large";
    return false;
  }
  if (!WriteJsonAtomicallyOnIo(
          root.AppendASCII("profiles").AppendASCII(profile_id + ".json"),
          std::move(*json))) {
    *error = "disk_write_failed";
    return false;
  }
  io_profile_status_[profile_id] = FileStatus::kOk;
  io_profiles_[profile_id] = std::move(candidate);
  return true;
}

ZanSharedStore::IoWriteResult ZanSharedStore::DeleteFolderOnIo(
    base::FilePath root,
    std::string profile_id,
    std::string folder_id,
    bool only_if_empty) {
  IoWriteResult out;
  if (folder_id.empty()) {
    out.error = "missing_id";
    return out;
  }
  EnsureProfileLoadedOnIo(root, profile_id);
  auto st_it = io_profile_status_.find(profile_id);
  if (st_it != io_profile_status_.end() && st_it->second == FileStatus::kError) {
    out.error = "existing_profile_unreadable";
    return out;
  }
  auto prof_it = io_profiles_.find(profile_id);
  const base::ListValue* folders =
      prof_it != io_profiles_.end() ? prof_it->second.FindList("folders")
                                    : nullptr;
  // The folder and, under it, every subfolder down.
  std::set<std::string> removed_ids;
  bool holds_saved = false;
  if (folders) {
    for (const base::Value& fitem : *folders) {
      const base::DictValue* fd = fitem.GetIfDict();
      const std::string* fid = fd ? fd->FindString("id") : nullptr;
      if (fid && *fid == folder_id) {
        removed_ids.insert(folder_id);
        const base::ListValue* items = fd->FindList("items");
        holds_saved = items && !items->empty();
        break;
      }
    }
  }
  if (removed_ids.empty()) {
    out.error = "folder_not_found";
    return out;
  }
  bool added_child = true;
  while (added_child) {
    added_child = false;
    for (const base::Value& fitem : *folders) {
      if (const base::DictValue* fd = fitem.GetIfDict()) {
        const std::string* fid = fd->FindString("id");
        const std::string* parent = fd->FindString("parentId");
        if (fid && !fid->empty() && parent && removed_ids.contains(*parent) &&
            removed_ids.insert(*fid).second) {
          added_child = true;
        }
      }
    }
  }
  // (as it is saved now, not as the caller last saw it)
  if (only_if_empty && (holds_saved || removed_ids.size() > 1)) {
    out.error = "folder_not_empty";
    return out;
  }
  // What this delete removes, for ZanSharedStore::RestoreFolder to put back.
  base::ListValue keep_folders;
  base::ListValue snap_folders;
  int folder_at = -1;
  for (const base::Value& fitem : *folders) {
    ++folder_at;
    const base::DictValue* fd = fitem.GetIfDict();
    const std::string* fid = fd ? fd->FindString("id") : nullptr;
    if (fid && removed_ids.contains(*fid)) {
      // (its place in the whole list: put back in this order, each lands where
      // it was while the list is otherwise as it was)
      base::DictValue gone;
      gone.Set("index", folder_at);
      gone.Set("folder", fitem.Clone());
      snap_folders.Append(std::move(gone));
    } else {
      keep_folders.Append(fitem.Clone());
    }
  }
  base::DictValue candidate = prof_it->second.Clone();
  base::DictValue effective;
  // (a tab's record filed in one of them stays, in no folder: by address, and
  // which folder it was in)
  base::DictValue snap_tab_meta;
  if (base::DictValue* meta = candidate.FindDict("tabMetaByUrl")) {
    std::vector<std::pair<std::string, std::string>> filed;
    for (const auto [url, value] : *meta) {
      const base::DictValue* md = value.GetIfDict();
      const std::string* fid = md ? md->FindString("folderId") : nullptr;
      if (fid && removed_ids.contains(*fid)) {
        filed.emplace_back(url, *fid);
      }
    }
    for (const auto& [url, fid] : filed) {
      if (base::DictValue* md = meta->FindDict(url)) {
        md->Set("folderId", std::string());
        snap_tab_meta.Set(url, fid);
      }
    }
    if (!snap_tab_meta.empty()) {
      effective.Set("tabMetaByUrl", meta->Clone());
    }
  }
  candidate.Set("folders", keep_folders.Clone());
  effective.Set("folders", std::move(keep_folders));
  ApplySyncMetadataOnDiff(
      &io_profiles_[profile_id], candidate,
      {"favorites", "folders", "pinnedTabs", "archivedTabs", "boosts"},
      NowSyncEpochMs());
  if (!CommitProfileOnIo(root, profile_id, std::move(candidate), &out.error)) {
    return out;
  }
  BumpSyncRevOnIo(profile_id, "folders");
  out.ok = true;
  out.effective_patch = std::move(effective);
  out.deleted_snapshot.Set("folderId", folder_id);
  out.deleted_snapshot.Set("folders", std::move(snap_folders));
  out.deleted_snapshot.Set("tabMetaFolders", std::move(snap_tab_meta));
  return out;
}

ZanSharedStore::IoWriteResult ZanSharedStore::RestoreFolderOnIo(
    base::FilePath root,
    std::string profile_id,
    base::DictValue snapshot) {
  IoWriteResult out;
  const std::string* folder_id = snapshot.FindString("folderId");
  const base::ListValue* gone = snapshot.FindList("folders");
  const base::DictValue* top = nullptr;
  if (folder_id && !folder_id->empty() && gone) {
    for (const base::Value& entry : *gone) {
      const base::DictValue* ed = entry.GetIfDict();
      const base::DictValue* folder = ed ? ed->FindDict("folder") : nullptr;
      const std::string* fid = folder ? folder->FindString("id") : nullptr;
      if (fid && *fid == *folder_id) {
        top = folder;
        break;
      }
    }
  }
  if (!top) {
    out.error = "invalid_snapshot";
    return out;
  }
  // The folder comes back to the state it was taken from. A Profile whose
  // state is gone since, or cannot be read, is left alone (and no state file is
  // made for it).
  EnsureProfileLoadedOnIo(root, profile_id);
  auto prof_it = io_profiles_.find(profile_id);
  if (prof_it == io_profiles_.end()) {
    auto st_it = io_profile_status_.find(profile_id);
    out.error =
        st_it != io_profile_status_.end() && st_it->second == FileStatus::kError
            ? "existing_profile_unreadable"
            : "profile_not_found";
    return out;
  }
  base::DictValue candidate = prof_it->second.Clone();
  base::ListValue folders;
  if (const base::ListValue* live = candidate.FindList("folders")) {
    folders = live->Clone();
  }
  std::set<std::string> have;
  for (const base::Value& fitem : folders) {
    const base::DictValue* fd = fitem.GetIfDict();
    if (const std::string* fid = fd ? fd->FindString("id") : nullptr) {
      have.insert(*fid);
    }
  }
  if (have.contains(*folder_id)) {
    out.error = "folder_exists";
    return out;
  }
  // (as it was saved, whatever became of its Space since: the sidebar shows a
  // folder whose Space is not one of the Profile's in every Space of it, as
  // it does one made in a Profile that has no Space of its own, so none is
  // put back out of sight)
  const std::string* parent_id = top->FindString("parentId");
  const bool parent_gone =
      parent_id && !parent_id->empty() && !have.contains(*parent_id);
  // (in the order they were taken out, each at the place it had in the whole
  // list, the ones before it already back)
  std::set<std::string> restored_ids;
  for (const base::Value& entry : *gone) {
    const base::DictValue* ed = entry.GetIfDict();
    const base::DictValue* folder = ed ? ed->FindDict("folder") : nullptr;
    const std::string* fid = folder ? folder->FindString("id") : nullptr;
    if (!fid || fid->empty() || !have.insert(*fid).second) {
      continue;
    }
    restored_ids.insert(*fid);
    base::DictValue back = folder->Clone();
    if (parent_gone && folder == top) {
      back.Remove("parentId");
    }
    const int was_at = ed->FindInt("index").value_or(0);
    const size_t want = was_at > 0 ? static_cast<size_t>(was_at) : 0;
    const size_t at = want < folders.size() ? want : folders.size();
    folders.Insert(folders.begin() + static_cast<ptrdiff_t>(at),
                   base::Value(std::move(back)));
  }
  base::DictValue effective;
  const base::DictValue* filed = snapshot.FindDict("tabMetaFolders");
  if (base::DictValue* meta = candidate.FindDict("tabMetaByUrl");
      meta && filed) {
    bool refiled = false;
    for (const auto [url, was_in] : *filed) {
      const std::string* fid = was_in.GetIfString();
      base::DictValue* md = meta->FindDict(url);
      if (!fid || !restored_ids.contains(*fid) || !md) {
        continue;
      }
      const std::string* now_in = md->FindString("folderId");
      if (!now_in || now_in->empty()) {
        md->Set("folderId", *fid);
        refiled = true;
      }
    }
    if (refiled) {
      effective.Set("tabMetaByUrl", meta->Clone());
    }
  }
  candidate.Set("folders", folders.Clone());
  effective.Set("folders", std::move(folders));
  ApplySyncMetadataOnDiff(
      io_profiles_.contains(profile_id) ? &io_profiles_[profile_id] : nullptr,
      candidate,
      {"favorites", "folders", "pinnedTabs", "archivedTabs", "boosts"},
      NowSyncEpochMs());
  if (!CommitProfileOnIo(root, profile_id, std::move(candidate), &out.error)) {
    return out;
  }
  BumpSyncRevOnIo(profile_id, "folders");
  out.ok = true;
  out.effective_patch = std::move(effective);
  return out;
}

void ZanSharedStore::OnFolderWriteDone(std::string profile_id,
                                       uintptr_t origin_id,
                                       WriteCallback callback,
                                       IoWriteResult result) {
  if (!result.ok) {
    std::move(callback).Run(false, version_, std::move(result.error),
                            base::DictValue());
    return;
  }
  const uint64_t ver = ++version_;
  base::DictValue applied = result.effective_patch.Clone();
  // (to the window that asked alone: what its undo puts back)
  if (!result.deleted_snapshot.empty()) {
    applied.Set("deletedSnapshot", std::move(result.deleted_snapshot));
  }
  base::DictValue ev;
  ev.Set("version", static_cast<double>(ver));
  ev.Set("scope", "profile");
  ev.Set("profileId", std::move(profile_id));
  ev.Set("data", std::move(result.effective_patch));
  change_callbacks_.Notify(origin_id, ev);
  std::move(callback).Run(true, ver, std::string(), std::move(applied));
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
            out.Set("syncRev", static_cast<double>(res.sync_rev));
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

  patch.Remove("__skipSyncMeta");
  if (origin_id == kSyncStoreOriginId) {
    patch.Set("__skipSyncMeta", true);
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
            if (OnlyInsertReceipts(res.effective_patch)) {
              std::move(cb).Run(true, self->version_, std::string(), std::move(res.effective_patch));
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

  patch.Remove("__skipSyncMeta");
  if (origin_id == kSyncStoreOriginId) {
    patch.Set("__skipSyncMeta", true);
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
            if (!res.wrote_profile) {
              std::move(cb).Run(true, self->version_, std::string(),
                                std::move(res.effective_patch));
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
                                   const std::string& fallback_profile_id,
                                   bool permanent_profile_removal) {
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
                     std::move(root), profile_id, fallback_profile_id),
      base::BindOnce(
          [](ZanSharedStore* self, std::string pid, uintptr_t origin,
             bool permanent, WriteCallback cb, IoWriteResult res) {
            if (!res.ok) {
              if (res.global_updated) {
                // Disk delete failed AND rollback write also failed, so
                // global.json was already committed on disk: advance version
                // and broadcast the committed global patch so all windows stay
                // consistent with disk while still reporting failure to caller.
                const uint64_t ver = ++self->version_;
                base::DictValue applied = res.updated_global_patch.Clone();
                base::DictValue ev;
                ev.Set("version", static_cast<double>(ver));
                ev.Set("scope", "global");
                ev.Set("data", std::move(res.updated_global_patch));
                // Broadcast with origin=0 so BOTH the originating host (whose
                // write callback rejects on !res.ok) and peer hosts receive the
                // already-committed global.json patch.
                self->change_callbacks_.Notify(0, ev);
                std::move(cb).Run(false, ver, std::move(res.error),
                                  std::move(applied));
                return;
              }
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
            ev.Set("permanent", permanent);
            if (res.global_updated) {
              ev.Set("data", std::move(res.updated_global_patch));
            }
            self->change_callbacks_.Notify(origin, ev);
            std::move(cb).Run(true, ver, std::string(), std::move(applied));
          },
          base::Unretained(this), profile_id, origin_id,
          permanent_profile_removal, std::move(callback)));
}

void ZanSharedStore::ReconcileOrphanedProfiles(
    std::set<std::string> live_profile_ids,
    std::string fallback_profile_id,
    uintptr_t origin_id,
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
          [](ZanSharedStore* self, uintptr_t origin, WriteCallback cb,
             IoWriteResult res) {
            if (res.global_updated) {
              const uint64_t ver = ++self->version_;
              base::DictValue applied = res.updated_global_patch.Clone();
              base::DictValue ev;
              ev.Set("version", static_cast<double>(ver));
              ev.Set("scope", "global");
              ev.Set("data", std::move(res.updated_global_patch));
              // Use origin=0 on partial failure (!res.ok) so the originating
              // caller (whose callback receives ok=false) also syncs the
              // committed global.json delta.
              self->change_callbacks_.Notify(res.ok ? origin : 0, ev);
              if (res.ok) {
                std::move(cb).Run(true, ver, std::string(), std::move(applied));
              } else {
                std::move(cb).Run(false, ver, std::move(res.error),
                                  std::move(applied));
              }
              return;
            }
            if (!res.ok) {
              std::move(cb).Run(false, self->version_, std::move(res.error),
                                base::DictValue());
              return;
            }
            std::move(cb).Run(true, self->version_, std::string(),
                              base::DictValue());
          },
          base::Unretained(this), origin_id, std::move(callback)));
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
              self->TellIfLeftChanged(origin, res);
              std::move(cb).Run(false, self->version_, std::move(res.error),
                                base::DictValue());
              return;
            }
            const uint64_t ver = ++self->version_;
            base::DictValue applied = res.updated_global_patch.Clone();
            // (to the window that asked alone: what its undo puts back)
            applied.Set("deletedSnapshot", std::move(res.deleted_snapshot));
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

void ZanSharedStore::TellIfLeftChanged(uintptr_t origin_id,
                                       const IoWriteResult& res) {
  if (!res.left_changed) {
    return;
  }
  base::DictValue ev;
  ev.Set("version", static_cast<double>(++version_));
  ev.Set("scope", "global");
  ev.Set("data", base::DictValue());
  change_callbacks_.Notify(origin_id, ev);
}

void ZanSharedStore::RestoreSpace(base::DictValue snapshot,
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
      base::BindOnce(&ZanSharedStore::RestoreSpaceOnIo, base::Unretained(this),
                     std::move(root), std::move(snapshot)),
      base::BindOnce(
          [](ZanSharedStore* self, uintptr_t origin, WriteCallback cb,
             IoWriteResult res) {
            if (!res.ok) {
              self->TellIfLeftChanged(origin, res);
              std::move(cb).Run(false, self->version_, std::move(res.error),
                                base::DictValue());
              return;
            }
            base::DictValue wrote = res.restored_profile_patch.Clone();
            // (the Profile's folders before the Space that shows them)
            if (!res.restored_profile_patch.empty()) {
              base::DictValue pev;
              pev.Set("version", static_cast<double>(++self->version_));
              pev.Set("scope", "profile");
              pev.Set("profileId", res.restored_profile_id);
              pev.Set("data", std::move(res.restored_profile_patch));
              self->change_callbacks_.Notify(origin, pev);
            }
            const uint64_t ver = ++self->version_;
            base::DictValue applied = res.updated_global_patch.Clone();
            applied.Set("profile", std::move(wrote));
            base::DictValue ev;
            ev.Set("version", static_cast<double>(ver));
            // (back from the folder it was turned into: each window has tabs of
            // its own to put back)
            const bool out_of_folder = applied.FindString("folderId");
            ev.Set("scope", out_of_folder ? "spaceOutOfFolder" : "global");
            ev.Set("data", out_of_folder
                               ? applied.Clone()
                               : std::move(res.updated_global_patch));
            self->change_callbacks_.Notify(origin, ev);
            std::move(cb).Run(true, ver, std::string(), std::move(applied));
          },
          base::Unretained(this), origin_id, std::move(callback)));
}

void ZanSharedStore::MoveSpaceIntoFolder(const std::string& space_id,
                                         const std::string& to_space_id,
                                         const std::string& folder_id,
                                         uintptr_t origin_id,
                                         WriteCallback callback) {
  base::FilePath root = ResolveRootDir();
  if (space_id.empty() || to_space_id.empty() || folder_id.empty() ||
      root.empty()) {
    std::move(callback).Run(
        false, version_, root.empty() ? "store_root_unavailable" : "missing_id",
        base::DictValue());
    return;
  }
  io_runner_->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(&ZanSharedStore::MoveSpaceIntoFolderOnIo,
                     base::Unretained(this), std::move(root), space_id,
                     to_space_id, folder_id),
      base::BindOnce(
          [](ZanSharedStore* self, uintptr_t origin, WriteCallback cb,
             IoWriteResult res) {
            if (!res.ok) {
              self->TellIfLeftChanged(origin, res);
              std::move(cb).Run(false, self->version_, std::move(res.error),
                                base::DictValue());
              return;
            }
            const uint64_t ver = ++self->version_;
            base::DictValue applied = res.updated_global_patch.Clone();
            applied.Set("deletedSnapshot", std::move(res.deleted_snapshot));
            base::DictValue ev;
            ev.Set("version", static_cast<double>(ver));
            ev.Set("scope", "spaceIntoFolder");
            ev.Set("data", std::move(res.updated_global_patch));
            self->change_callbacks_.Notify(origin, ev);
            std::move(cb).Run(true, ver, std::string(), std::move(applied));
          },
          base::Unretained(this), origin_id, std::move(callback)));
}

void ZanSharedStore::SetSpaceProfile(const std::string& space_id,
                                     const std::string& profile_id,
                                     uintptr_t origin_id,
                                     WriteCallback callback) {
  if (space_id.empty() || !IsSafeProfileId(profile_id)) {
    std::move(callback).Run(
        false, version_, space_id.empty() ? "missing_id" : "invalid_profile_id",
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
      base::BindOnce(&ZanSharedStore::SetSpaceProfileOnIo,
                     base::Unretained(this), std::move(root), space_id,
                     profile_id),
      base::BindOnce(
          [](ZanSharedStore* self, uintptr_t origin, WriteCallback cb,
             IoWriteResult res) {
            if (!res.ok) {
              self->TellIfLeftChanged(origin, res);
              std::move(cb).Run(false, self->version_, std::move(res.error),
                                base::DictValue());
              return;
            }
            const uint64_t ver = ++self->version_;
            base::DictValue applied = res.updated_global_patch.Clone();
            base::DictValue ev;
            ev.Set("version", static_cast<double>(ver));
            ev.Set("scope", "spaceProfile");
            ev.Set("data", std::move(res.updated_global_patch));
            self->change_callbacks_.Notify(origin, ev);
            std::move(cb).Run(true, ver, std::string(), std::move(applied));
          },
          base::Unretained(this), origin_id, std::move(callback)));
}

void ZanSharedStore::DeleteFolder(const std::string& profile_id,
                                  const std::string& folder_id,
                                  bool only_if_empty,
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
      base::BindOnce(&ZanSharedStore::DeleteFolderOnIo, base::Unretained(this),
                     std::move(root), profile_id, folder_id, only_if_empty),
      base::BindOnce(&ZanSharedStore::OnFolderWriteDone, base::Unretained(this),
                     profile_id, origin_id, std::move(callback)));
}

void ZanSharedStore::RestoreFolder(const std::string& profile_id,
                                   base::DictValue snapshot,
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
      base::BindOnce(&ZanSharedStore::RestoreFolderOnIo, base::Unretained(this),
                     std::move(root), profile_id, std::move(snapshot)),
      base::BindOnce(&ZanSharedStore::OnFolderWriteDone, base::Unretained(this),
                     profile_id, origin_id, std::move(callback)));
}

void ZanSharedStore::NotifyDualWriteResult(const std::string& profile_id,
                                           uintptr_t origin_id,
                                           IoWriteResult& res) {
  if (res.global_updated) {
    ++version_;
    base::DictValue ev;
    ev.Set("scope", "global");
    ev.Set("version", static_cast<double>(version_));
    ev.Set("data", std::move(res.updated_global_patch));
    change_callbacks_.Notify(origin_id, ev);
  }
  if (!res.effective_patch.empty()) {
    ++version_;
    base::DictValue ev;
    ev.Set("scope", "profile");
    ev.Set("profileId", profile_id);
    ev.Set("version", static_cast<double>(version_));
    ev.Set("data", std::move(res.effective_patch));
    change_callbacks_.Notify(origin_id, ev);
  }
}

void ZanSharedStore::MergeSyncedSpaces(
    const std::string& profile_id,
    base::DictValue normalized_spaces_patch,
    uintptr_t origin_id,
    std::shared_ptr<std::atomic<bool>> cancel_flag,
    std::optional<uint64_t> export_sync_rev,
    MergeCallback callback,
    std::map<std::string, int64_t> owned_space_min_ts) {
  if (!IsSafeProfileId(profile_id)) {
    std::move(callback).Run(false, version_, "invalid_profile_id",
                            base::DictValue(), false);
    return;
  }
  base::FilePath root = ResolveRootDir();
  if (root.empty()) {
    std::move(callback).Run(false, version_, "store_root_unavailable",
                            base::DictValue(), false);
    return;
  }
  io_runner_->PostTaskAndReplyWithResult(
      FROM_HERE,
      base::BindOnce(&ZanSharedStore::MergeSyncedSpacesOnIo,
                     base::Unretained(this), std::move(root), profile_id,
                     std::move(normalized_spaces_patch),
                     std::move(cancel_flag), export_sync_rev,
                     std::move(owned_space_min_ts)),
      base::BindOnce(
          [](ZanSharedStore* self, std::string pid, uintptr_t origin,
             MergeCallback cb, IoWriteResult res) {
            if (!res.ok) {
              self->TellIfLeftChanged(origin, res);
              std::move(cb).Run(false, self->version_, std::move(res.error),
                                base::DictValue(), false);
              return;
            }
            base::DictValue applied = res.effective_patch.Clone();
            self->NotifyDualWriteResult(pid, origin, res);
            std::move(cb).Run(true, self->version_, std::string(),
                              std::move(applied), res.resync_needed);
          },
          base::Unretained(this), profile_id, origin_id, std::move(callback)));
}

void ZanSharedStore::ClearSyncTombstones(const std::string& profile_id,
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
      base::BindOnce(&ZanSharedStore::ClearSyncTombstonesOnIo,
                     base::Unretained(this), std::move(root), profile_id),
      base::BindOnce(
          [](ZanSharedStore* self, std::string pid, uintptr_t origin,
             WriteCallback cb, IoWriteResult res) {
            if (!res.ok) {
              self->TellIfLeftChanged(origin, res);
              std::move(cb).Run(false, self->version_, std::move(res.error),
                                base::DictValue());
              return;
            }
            base::DictValue applied = res.effective_patch.Clone();
            self->NotifyDualWriteResult(pid, origin, res);
            std::move(cb).Run(true, self->version_, std::string(),
                              std::move(applied));
          },
          base::Unretained(this), profile_id, origin_id, std::move(callback)));
}

base::CallbackListSubscription ZanSharedStore::RegisterChangeCallback(
    ChangeCallbackList::CallbackType callback) {
  return change_callbacks_.Add(std::move(callback));
}

ZanFileIdentity GetZanFileIdentityOnIo(const base::FilePath& path) {
  const FileIdentity id = GetFileIdentityOnIo(path);
  const auto st = id.status == FileIdentityStatus::kFound
                      ? ZanFileIdentity::Status::kFound
                      : (id.status == FileIdentityStatus::kNotFound
                             ? ZanFileIdentity::Status::kNotFound
                             : ZanFileIdentity::Status::kError);
  return {st, id.dev, id.ino_hi, id.ino_lo};
}

}  // namespace zan
