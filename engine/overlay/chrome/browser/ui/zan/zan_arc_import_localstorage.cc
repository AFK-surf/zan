#include "chrome/browser/ui/zan/zan_arc_import_localstorage.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/barrier_closure.h"
#include "base/files/file.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/memory/ref_counted.h"
#include "base/strings/cstring_view.h"
#include "base/strings/string_number_conversions.h"
#include "base/task/thread_pool.h"
#include "build/build_config.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/ui/zan/zan_arc_import.h"
#include "chrome/browser/ui/zan/zan_arc_import_extra.h"
#include "chrome/browser/ui/zan/zan_arc_import_firefox.h"
#include "chrome/browser/ui/zan/zan_arc_import_localstorage_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_safari.h"
#include "components/services/storage/public/cpp/compression.h"
#include "components/services/storage/public/mojom/local_storage_control.mojom.h"
#include "components/services/storage/public/mojom/storage_usage_info.mojom.h"
#include "content/public/browser/storage_partition.h"
#include "mojo/public/cpp/bindings/callback_helpers.h"
#include "mojo/public/cpp/bindings/remote.h"
#include "sql/database.h"
#include "sql/statement.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"
#include "third_party/blink/public/mojom/dom_storage/storage_area.mojom.h"
#include "third_party/leveldatabase/env_chromium.h"
#include "third_party/leveldatabase/src/include/leveldb/db.h"
#include "third_party/leveldatabase/src/include/leveldb/iterator.h"
#include "third_party/leveldatabase/src/include/leveldb/options.h"

namespace zan {

namespace {

// Same profile selection rule as Cookies: Arc without explicit profile reads "Default" only.
std::string LocalStorageProfileDir(const arc::BrowserSource& source, const std::string& profile_dir) {
  if (!profile_dir.empty()) return profile_dir;
  if (source.has_arc_proprietary || !source.allow_root_profile) return "Default";
  return "";
}

base::FilePath SqliteLocalStoragePath(const base::FilePath& profile_path) {
  return profile_path.Append(FILE_PATH_LITERAL("LocalStorage"));
}

base::FilePath LevelDbLocalStoragePath(const base::FilePath& profile_path) {
  return profile_path.Append(FILE_PATH_LITERAL("Local Storage")).Append(FILE_PATH_LITERAL("leveldb"));
}

arc::LocalStorageDbStatus MapOpenStatus(OpenDbStatus s) {
  return s == OpenDbStatus::kOk                 ? arc::LocalStorageDbStatus::kOk
         : s == OpenDbStatus::kMissing          ? arc::LocalStorageDbStatus::kMissing
         : s == OpenDbStatus::kPermissionDenied ? arc::LocalStorageDbStatus::kPermissionDenied
                                                : arc::LocalStorageDbStatus::kReadFailed;
}

// Probes whether a file or directory exists, preserving EPERM/EACCES instead of treating it as missing.
OpenDbStatus ProbePath(const base::FilePath& path, bool expect_dir) {
  if (base::IsLink(path)) return OpenDbStatus::kError;
  if (expect_dir) {
    if (base::DirectoryExists(path)) return OpenDbStatus::kOk;
  } else {
    base::File probe(path, base::File::FLAG_OPEN | base::File::FLAG_READ);
    if (probe.IsValid()) return OpenDbStatus::kOk;
    if (probe.error_details() == base::File::FILE_ERROR_ACCESS_DENIED) return OpenDbStatus::kPermissionDenied;
    if (probe.error_details() == base::File::FILE_ERROR_NOT_FOUND) return OpenDbStatus::kMissing;
    return OpenDbStatus::kError;
  }
  base::File probe(path, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!probe.IsValid() && probe.error_details() == base::File::FILE_ERROR_ACCESS_DENIED) {
    return OpenDbStatus::kPermissionDenied;
  }
  return base::PathExists(path) ? OpenDbStatus::kError : OpenDbStatus::kMissing;
}

// Resolves which backend to read per M160 dom_storage_database.cc:905-912 & 949-952.
// Never falls back silently across EPERM/EACCES.
struct BackendProbe {
  arc::LocalStorageBackend backend = arc::LocalStorageBackend::kNone;
  arc::LocalStorageDbStatus error = arc::LocalStorageDbStatus::kOk;
};

// Checks whether a LevelDB directory has at least one regular file (excluding LOCK) without copying or opening it.
OpenDbStatus ProbeLevelDbNonEmpty(const base::FilePath& dir) {
  for (const base::FilePath& p : {dir, dir.DirName(), dir.DirName().DirName()}) {
    if (!p.empty() && base::IsLink(p)) return OpenDbStatus::kError;
  }
  const OpenDbStatus st = ProbePath(dir, /*expect_dir=*/true);
  if (st != OpenDbStatus::kOk) return st;
  base::FileEnumerator it(dir, /*recursive=*/false, base::FileEnumerator::FILES, base::FilePath::StringType(),
                          base::FileEnumerator::FolderSearchPolicy::MATCH_ONLY,
                          base::FileEnumerator::ErrorPolicy::STOP_ENUMERATION);
  for (base::FilePath p = it.Next(); !p.empty(); p = it.Next()) {
    if (base::IsLink(p)) continue;
    if (p.BaseName().value() == FILE_PATH_LITERAL("LOCK")) continue;
    return OpenDbStatus::kOk;
  }
  const base::File::Error err = it.GetError();
  if (err == base::File::FILE_ERROR_ACCESS_DENIED) return OpenDbStatus::kPermissionDenied;
  if (err == base::File::FILE_ERROR_NOT_FOUND) return OpenDbStatus::kMissing;
  if (err != base::File::FILE_OK) return OpenDbStatus::kError;
  return OpenDbStatus::kMissing;
}

BackendProbe ProbeBackend(const base::FilePath& profile_path) {
  const OpenDbStatus sq = ProbePath(SqliteLocalStoragePath(profile_path), /*expect_dir=*/false);
  if (sq == OpenDbStatus::kPermissionDenied) return {arc::LocalStorageBackend::kNone, arc::LocalStorageDbStatus::kPermissionDenied};
  const OpenDbStatus ldb = ProbeLevelDbNonEmpty(LevelDbLocalStoragePath(profile_path));
  if (ldb == OpenDbStatus::kPermissionDenied && sq != OpenDbStatus::kOk) {
    return {arc::LocalStorageBackend::kNone, arc::LocalStorageDbStatus::kPermissionDenied};
  }
  const arc::LocalStorageBackend chosen =
      arc::ChooseLocalStorageBackend(sq == OpenDbStatus::kOk, ldb == OpenDbStatus::kOk);
  if (chosen == arc::LocalStorageBackend::kNone) {
    if (sq == OpenDbStatus::kError || ldb == OpenDbStatus::kError) {
      return {arc::LocalStorageBackend::kNone, arc::LocalStorageDbStatus::kReadFailed};
    }
    return {arc::LocalStorageBackend::kNone, arc::LocalStorageDbStatus::kMissing};
  }
  return {chosen, arc::LocalStorageDbStatus::kOk};
}

// Copies a LevelDB directory into a private 0600 temporary directory before opening (never opens the live source
// directory directly: LevelDB locks, writes LOG, and may compact). Rejects symlinks, enforces size/file caps, and
// verifies the directory file set did not change during copy (matching CopyDatabase in zan_arc_import_extra.cc).
OpenDbStatus CopyLevelDbDir(const base::FilePath& src_dir, const base::FilePath& dst_dir) {
  for (const base::FilePath& p : {src_dir, src_dir.DirName(), src_dir.DirName().DirName(),
                                  src_dir.DirName().DirName().DirName()}) {
    if (!p.empty() && base::IsLink(p)) return OpenDbStatus::kError;
  }
  using Snapshot = std::map<base::FilePath::StringType, std::pair<int64_t, base::Time>>;
  auto inspect = [&](Snapshot& files) -> OpenDbStatus {
    files.clear();
    base::FileEnumerator it(src_dir, /*recursive=*/false,
                            base::FileEnumerator::FILES | base::FileEnumerator::DIRECTORIES,
                            base::FilePath::StringType(), base::FileEnumerator::FolderSearchPolicy::MATCH_ONLY,
                            base::FileEnumerator::ErrorPolicy::STOP_ENUMERATION);
    size_t total_bytes = 0;
    for (base::FilePath p = it.Next(); !p.empty(); p = it.Next()) {
      if (base::IsLink(p)) return OpenDbStatus::kError;
      const base::FilePath::StringType name = p.BaseName().value();
      if (name == FILE_PATH_LITERAL("LOCK")) continue;  // LevelDB creates its own LOCK in the temp copy.
      const base::FileEnumerator::FileInfo fi = it.GetInfo();
      if (fi.IsDirectory()) continue;
      const int64_t sz = fi.GetSize();
      if (sz < 0 || files.size() >= arc::kMaxLocalStorageDirFiles ||
          static_cast<size_t>(sz) > arc::kMaxLocalStorageDirBytes - total_bytes) {
        return OpenDbStatus::kError;
      }
      total_bytes += static_cast<size_t>(sz);
      files.emplace(name, std::pair(sz, fi.GetLastModifiedTime()));
    }
    const base::File::Error err = it.GetError();
    if (err == base::File::FILE_ERROR_ACCESS_DENIED) return OpenDbStatus::kPermissionDenied;
    if (err == base::File::FILE_ERROR_NOT_FOUND) return OpenDbStatus::kMissing;
    if (err != base::File::FILE_OK) return OpenDbStatus::kError;
    return files.empty() ? OpenDbStatus::kMissing : OpenDbStatus::kOk;
  };

  Snapshot before;
  const OpenDbStatus st = inspect(before);
  if (st != OpenDbStatus::kOk) return st;

  for (const auto& [name, stamp] : before) {
    const base::FilePath src = src_dir.Append(name);
    const base::FilePath dst = dst_dir.Append(name);
    if (!base::CopyFile(src, dst) || base::GetFileSize(dst) != stamp.first) return OpenDbStatus::kError;
#if BUILDFLAG(IS_POSIX)
    if (!base::SetPosixFilePermissions(dst, 0600)) return OpenDbStatus::kError;
#endif
  }

  Snapshot after;
  if (inspect(after) != OpenDbStatus::kOk || before != after) return OpenDbStatus::kError;
  return OpenDbStatus::kOk;
}

bool ReadSqliteMetaAndSchema(sql::Database& db, int& version_out, bool& schema_ok) {
  version_out = 0;
  schema_ok = false;
  {
    sql::Statement meta(db.GetUniqueStatement("SELECT value FROM meta WHERE key = 'version'"));
    if (!meta.is_valid() || !meta.Step()) return false;
    if (!base::StringToInt(meta.ColumnString(0), &version_out)) return false;
  }
  auto read_cols = [&](base::cstring_view sql) {
    std::vector<std::string> cols;
    sql::Statement s(db.GetUniqueStatement(sql));
    if (!s.is_valid()) return cols;
    while (s.Step()) cols.push_back(s.ColumnString(1));
    return cols;
  };
  schema_ok = arc::ValidateLocalStorageSqliteSchema(version_out, read_cols("PRAGMA table_info(maps)"),
                                                    read_cols("PRAGMA table_info(map_entries)"));
  return true;
}

arc::LocalStorageDbStatus ReadSqliteEntries(const base::FilePath& sqlite_path,
                                            std::map<std::string, std::vector<arc::LocalStorageEntry>>& out,
                                            arc::LocalStorageTally& tally) {
  bool unsupported = false;
  const OpenDbStatus open = OpenArcDatabase(
      sqlite_path, "LocalStorage", arc::kMaxLocalStorageDirBytes, [&](sql::Database& db) -> arc::QueryResult {
        out.clear();
        int version = 0;
        bool schema_ok = false;
        if (!ReadSqliteMetaAndSchema(db, version, schema_ok)) return {false, 0, 0};
        if (!schema_ok) {
          unsupported = true;
          return {true, 0, 0};
        }
        sql::Statement st(db.GetUniqueStatement(
            "SELECT m.storage_key, e.value_compression_type, e.key, e.value "
            "FROM maps m JOIN map_entries e ON m.row_id = e.map_id"));
        if (!st.is_valid()) return {false, 0, 0};
        size_t n = 0;
        while (st.Step()) {
          ++n;
          std::string storage_key = st.ColumnBlobAsString(0);
          const int comp_type = st.ColumnInt(1);
          std::string key = st.ColumnBlobAsString(2);
          std::vector<uint8_t> raw_val = st.ColumnBlobAsVector(3);
          if (!arc::IsSupportedCompressionType(comp_type)) {
            ++tally.entries_invalid;
            continue;
          }
          std::optional<std::vector<uint8_t>> decompressed = storage::Decompress(
              storage::CompressedValue{static_cast<storage::CompressionType>(comp_type), std::move(raw_val)});
          if (!decompressed) {
            ++tally.entries_invalid;
            continue;
          }
          std::string val(reinterpret_cast<const char*>(decompressed->data()), decompressed->size());
          out[std::move(storage_key)].push_back(arc::LocalStorageEntry{std::move(key), std::move(val)});
          if (n >= arc::kMaxLocalStorageEntries * 4) return {true, n, 0};
        }
        return {st.Succeeded(), n, 0};
      });
  if (unsupported) return arc::LocalStorageDbStatus::kUnsupportedVersion;
  return MapOpenStatus(open);
}

arc::LocalStorageDbStatus ReadLevelDbEntries(const base::FilePath& leveldb_dir,
                                             std::map<std::string, std::vector<arc::LocalStorageEntry>>& out) {
  base::ScopedTempDir temp_dir;
  if (!temp_dir.CreateUniqueTempDir()) return arc::LocalStorageDbStatus::kReadFailed;
  const OpenDbStatus copied = CopyLevelDbDir(leveldb_dir, temp_dir.GetPath());
  if (copied != OpenDbStatus::kOk) return MapOpenStatus(copied);

  leveldb_env::Options options;
  options.create_if_missing = false;
  options.paranoid_checks = false;
  std::unique_ptr<leveldb::DB> db;
  if (!leveldb_env::OpenDB(options, temp_dir.GetPath().AsUTF8Unsafe(), &db).ok() || !db) {
    return arc::LocalStorageDbStatus::kReadFailed;
  }

  std::unique_ptr<leveldb::Iterator> it(db->NewIterator(leveldb::ReadOptions()));
  size_t seen = 0;
  for (it->SeekToFirst(); it->Valid(); it->Next()) {
    const std::string_view k = leveldb_env::MakeStringView(it->key());
    const std::string_view v = leveldb_env::MakeStringView(it->value());
    const arc::ParsedLevelDbKey parsed = arc::ParseLevelDbKey(k);
    if (parsed.kind == arc::LevelDbKeyKind::kVersion) {
      if (v != arc::kLocalStorageLevelDbVersion) return arc::LocalStorageDbStatus::kUnsupportedVersion;
    } else if (parsed.kind == arc::LevelDbKeyKind::kEntry) {
      out[std::string(parsed.storage_key)].push_back(
          arc::LocalStorageEntry{std::string(parsed.script_key), std::string(v)});
      if (++seen >= arc::kMaxLocalStorageEntries * 4) break;
    }
  }
  const bool ok = it->status().ok();
  it.reset();
  db.reset();
  return ok ? arc::LocalStorageDbStatus::kOk : arc::LocalStorageDbStatus::kReadFailed;
}

struct LocalStorageWriteState {
  std::vector<mojo::Remote<blink::mojom::StorageArea>> areas;
  std::vector<std::string> site_origins;
  std::vector<int> site_written;
  int entries_written = 0;
  int entries_failed = 0;
};

}  // namespace

LocalStorageScanSummary ProbeArcLocalStorage(const arc::BrowserSource& source,
                                             const base::FilePath& user_data,
                                             const std::string& profile_dir) {
  const base::FilePath profile_path = SourceProfilePath(user_data, LocalStorageProfileDir(source, profile_dir));
  const BackendProbe probe = ProbeBackend(profile_path);
  const arc::LocalStorageScanDecision decision = arc::SummarizeLocalStorageScan(probe.backend, probe.error);
  return {decision.available, decision.error};
}

std::unique_ptr<ZanArcImport::LocalStorageReadData> ReadArcLocalStorage(const arc::BrowserSource* source,
                                                                        const base::FilePath& root,
                                                                        const std::string& profile_dir) {
  auto read = std::make_unique<ZanArcImport::LocalStorageReadData>();
  const base::FilePath user_data = SourceUserDataDir(*source, root);
  const base::FilePath profile_path = SourceProfilePath(user_data, LocalStorageProfileDir(*source, profile_dir));
  const BackendProbe probe = ProbeBackend(profile_path);
  if (probe.backend == arc::LocalStorageBackend::kNone) {
    read->db_status = probe.error;
    return read;
  }

  std::map<std::string, std::vector<arc::LocalStorageEntry>> raw;
  read->db_status = probe.backend == arc::LocalStorageBackend::kSqlite
                        ? ReadSqliteEntries(SqliteLocalStoragePath(profile_path), raw, read->tally)
                        : ReadLevelDbEntries(LevelDbLocalStoragePath(profile_path), raw);
  if (read->db_status != arc::LocalStorageDbStatus::kOk) return read;

  std::vector<arc::LocalStorageSite> filtered = arc::FilterLocalStorageSites(std::move(raw), {}, read->tally);
  read->sites.reserve(filtered.size());
  for (arc::LocalStorageSite& site : filtered) {
    std::optional<blink::StorageKey> key = blink::StorageKey::DeserializeForLocalStorage(site.serialized_key);
    if (!key.has_value() || key->origin().opaque() ||
        (key->origin().scheme() != "http" && key->origin().scheme() != "https")) {
      ++read->tally.sites_invalid_key;
      continue;
    }
    read->sites.push_back(LocalStorageSitePayload{std::move(*key), std::move(site.entries)});
  }
  return read;
}

void ZanArcImport::LocalStorage() {
  if (!local_storage_) return IndexedDb();
  if (!core_error_.empty()) return LocalStorageDone("error", 0, core_error_);
  Profile* profile = run_profile_.get();
  if (!profile || profile->ShutdownStarted() || profile->IsOffTheRecord()) {
    return LocalStorageDone("error", 0, "profile_not_ready");
  }
  SetProgress("localStorage", "running");
  auto task = arc::IsFirefoxFamily(*run_source_)
                  ? base::BindOnce(&ReadFirefoxLocalStorage, run_root_, run_profile_dir_)
                  : arc::IsSafariFamily(*run_source_)
                        ? base::BindOnce(&ReadSafariLocalStorage, run_root_)
                        : base::BindOnce(&ReadArcLocalStorage, run_source_.get(), run_root_, run_profile_dir_);
  if (!base::ThreadPool::PostTaskAndReplyWithResult(
          FROM_HERE, {base::MayBlock(), base::TaskPriority::USER_VISIBLE, base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
          std::move(task),
          base::BindOnce(&ZanArcImport::LocalStorageRead, weak_factory_.GetWeakPtr()))) {
    LocalStorageDone("error", 0, "local_storage_unavailable");
  }
}

void ZanArcImport::LocalStorageRead(std::unique_ptr<LocalStorageReadData> read) {
  Profile* profile = run_profile_.get();
  if (!profile || profile->ShutdownStarted() || profile->IsOffTheRecord()) {
    return LocalStorageDone("error", 0, "profile_not_ready");
  }
  if (!read) return LocalStorageDone("error", 0, "local_storage_unavailable");

  local_storage_result_.Set("localStorageOverQuota", read->tally.sites_over_quota);
  local_storage_result_.Set("localStorageSkipped", read->tally.SkippedSites() + read->tally.entries_invalid);
  local_storage_result_.Set("localStorageLimitReached", read->tally.limit_reached);
  local_storage_result_.Set("localStorageLegacy", read->db_status == arc::LocalStorageDbStatus::kLegacyFormat);

  if (read->db_status != arc::LocalStorageDbStatus::kOk || read->sites.empty()) {
    const arc::LocalStorageResult res = arc::SummarizeLocalStorage(read->db_status, read->tally);
    if (!res.error.empty()) local_storage_result_.Set("localStorageError", res.error);
    return LocalStorageDone(res.status, 0, res.error);
  }

  auto* partition = profile->GetDefaultStoragePartition();
  auto* control = partition ? partition->GetLocalStorageControl() : nullptr;
  if (!control) {
    local_storage_result_.Set("localStorageError", "local_storage_unavailable");
    return LocalStorageDone("error", 0, "local_storage_unavailable");
  }

  pending_local_storage_ = std::move(read);
  control->GetUsage(mojo::WrapCallbackWithDropHandler(
      base::BindOnce(&ZanArcImport::LocalStorageExisting, weak_factory_.GetWeakPtr()),
      base::BindOnce(&ZanArcImport::LocalStorageDone, weak_factory_.GetWeakPtr(), std::string("error"), 0,
                     std::string("local_storage_unavailable"))));
}

void ZanArcImport::LocalStorageExisting(std::vector<storage::mojom::StorageUsageInfoPtr> usage) {
  std::unique_ptr<LocalStorageReadData> read = std::move(pending_local_storage_);
  Profile* profile = run_profile_.get();
  if (!read || !profile || profile->ShutdownStarted() || profile->IsOffTheRecord()) {
    return LocalStorageDone("error", 0, "profile_not_ready");
  }
  auto* partition = profile->GetDefaultStoragePartition();
  auto* control = partition ? partition->GetLocalStorageControl() : nullptr;
  if (!control) {
    local_storage_result_.Set("localStorageError", "local_storage_unavailable");
    return LocalStorageDone("error", 0, "local_storage_unavailable");
  }

  std::set<blink::StorageKey> existing;
  for (const auto& info : usage) {
    if (info && info->total_size_bytes > 0) existing.insert(info->storage_key);
  }

  std::vector<LocalStorageSitePayload> fresh;
  size_t total_puts = 0;
  for (LocalStorageSitePayload& site : read->sites) {
    if (existing.contains(site.storage_key)) {
      ++read->tally.sites_existing;
      continue;
    }
    total_puts += site.entries.size();
    fresh.push_back(std::move(site));
  }
  local_storage_result_.Set("localStorageExisting", read->tally.sites_existing);

  if (fresh.empty() || total_puts == 0) {
    const arc::LocalStorageResult res = arc::SummarizeLocalStorage(read->db_status, read->tally);
    if (!res.error.empty()) local_storage_result_.Set("localStorageError", res.error);
    return LocalStorageDone(res.status, 0, res.error);
  }

  auto state = base::MakeRefCounted<base::RefCountedData<LocalStorageWriteState>>();
  state->data.areas.resize(fresh.size());
  state->data.site_origins.reserve(fresh.size());
  for (const LocalStorageSitePayload& site : fresh) {
    state->data.site_origins.push_back(site.storage_key.origin().Serialize());
  }
  state->data.site_written.assign(fresh.size(), 0);
  const arc::LocalStorageDbStatus db_status = read->db_status;
  const arc::LocalStorageTally base_tally = read->tally;

  base::RepeatingClosure done = base::BarrierClosure(
      total_puts,
      base::BindOnce(
          [](base::WeakPtr<ZanArcImport> self, scoped_refptr<base::RefCountedData<LocalStorageWriteState>> st,
             arc::LocalStorageDbStatus db_st, arc::LocalStorageTally t) {
            if (!self) return;
            int sites_ok = 0;
            for (size_t i = 0; i < st->data.site_written.size(); ++i) {
              if (st->data.site_written[i] > 0) {
                ++sites_ok;
                self->imported_site_origins_.insert(st->data.site_origins[i]);
              }
            }
            t.sites_imported = sites_ok;
            t.entries_imported = st->data.entries_written;
            t.entries_failed = st->data.entries_failed;
            if (Profile* p = self->run_profile_.get(); p && !p->ShutdownStarted()) {
              if (auto* part = p->GetDefaultStoragePartition()) {
                if (auto* ctrl = part->GetLocalStorageControl()) ctrl->Flush();
              }
            }
            self->local_storage_result_.Set("localStorageSites", sites_ok);
            self->local_storage_result_.Set("localStorageEntries", t.entries_imported);
            self->local_storage_result_.Set("localStorageFailed", t.entries_failed);
            const arc::LocalStorageResult res = arc::SummarizeLocalStorage(db_st, t);
            if (!res.error.empty()) self->local_storage_result_.Set("localStorageError", res.error);
            self->LocalStorageDone(res.status, sites_ok, res.error);
          },
          weak_factory_.GetWeakPtr(), state, db_status, base_tally));

  // Pass client_old_value = std::nullopt (site is absent in Zan) and source = nullptr (browser-initiated
  // mutation per third_party/blink/public/mojom/dom_storage/storage_area.mojom:27-29, 94-95, 105-107).
  for (size_t i = 0; i < fresh.size(); ++i) {
    control->BindStorageArea(fresh[i].storage_key, state->data.areas[i].BindNewPipeAndPassReceiver());
    for (const arc::LocalStorageEntry& entry : fresh[i].entries) {
      std::vector<uint8_t> k(entry.key.begin(), entry.key.end());
      std::vector<uint8_t> v(entry.value.begin(), entry.value.end());
      state->data.areas[i]->Put(
          k, v, /*client_old_value=*/std::nullopt, /*source=*/nullptr,
          mojo::WrapCallbackWithDropHandler(
              base::BindOnce(
                  [](scoped_refptr<base::RefCountedData<LocalStorageWriteState>> st, size_t idx,
                     base::RepeatingClosure barrier, bool success) {
                    if (success) {
                      ++st->data.site_written[idx];
                      ++st->data.entries_written;
                    } else {
                      ++st->data.entries_failed;
                    }
                    barrier.Run();
                  },
                  state, i, done),
              base::BindOnce(
                  [](scoped_refptr<base::RefCountedData<LocalStorageWriteState>> st, base::RepeatingClosure barrier) {
                    ++st->data.entries_failed;
                    barrier.Run();
                  },
                  state, done)));
    }
  }
}

void ZanArcImport::LocalStorageDone(std::string status, int count, std::string error) {
  SetProgress("localStorage", status.c_str(), count, error);
  IndexedDb();
}

}  // namespace zan
