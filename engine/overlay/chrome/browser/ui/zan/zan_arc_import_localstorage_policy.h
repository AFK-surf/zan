#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_LOCALSTORAGE_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_LOCALSTORAGE_POLICY_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Chromium-family localStorage import policy: backend selection (SQLite vs LevelDB), LevelDB key parsing
// (VERSION / META: / METAACCESS: / _<StorageKey>\x00<scriptKey>), SQLite schema validation, Blink StorageFormat
// byte validation, scheme/existing/quota/global-cap filtering, and honest error summarization.
// Pure C++20 with no Chromium headers so offline ASan/UBSan tests run across macOS, Linux, and Windows.
namespace zan::arc {

// Matches Chromium M160 components/services/storage/dom_storage/dom_storage_constants.h:14.
inline constexpr size_t kPerStorageAreaQuota = 10u << 20;
inline constexpr size_t kMaxLocalStorageSites = 5'000;
inline constexpr size_t kMaxLocalStorageEntries = 50'000;
inline constexpr size_t kMaxLocalStorageTotalBytes = 100u << 20;
inline constexpr size_t kMaxLocalStorageDirBytes = 256u << 20;
inline constexpr size_t kMaxLocalStorageDirFiles = 2'000;

// Matches local_storage_leveldb.h:42 and local_storage_sqlite.cc:26.
inline constexpr std::string_view kLocalStorageLevelDbVersion = "1";
inline constexpr int kLocalStorageSqliteVersion = 1;

enum class LocalStorageDbStatus {
  kOk,
  kMissing,
  kPermissionDenied,
  kUnsupportedVersion,
  kLegacyFormat,
  kReadFailed,
};

enum class LocalStorageBackend {
  kNone,
  kSqlite,
  kLevelDb,
};

// Matches Chromium M160 dom_storage_database.cc:905-912 & 949-952: during rollout/migration, SQLite
// (`<profile>/LocalStorage`) is atomically promoted from `LocalStorage.Migrating` before LevelDB
// (`<profile>/Local Storage/leveldb`) is removed, so an existing SQLite DB is authoritative over LevelDB.
inline LocalStorageBackend ChooseLocalStorageBackend(bool sqlite_exists, bool leveldb_exists) {
  if (sqlite_exists) return LocalStorageBackend::kSqlite;
  if (leveldb_exists) return LocalStorageBackend::kLevelDb;
  return LocalStorageBackend::kNone;
}

enum class LevelDbKeyKind {
  kVersion,
  kMeta,
  kMetaAccess,
  kEntry,
  kOther,
};

struct ParsedLevelDbKey {
  LevelDbKeyKind kind = LevelDbKeyKind::kOther;
  std::string_view storage_key;
  std::string_view script_key;
};

// Parses a raw LevelDB key per local_storage_leveldb.h:23-60 and .cc:133-156.
// For data entries `_<serialized StorageKey>\x00<script key>`, the separator is the FIRST '\0' after '_';
// any '\0' bytes inside `<script key>` (e.g. UTF-16LE format byte 0x00 or code units) are preserved verbatim.
inline ParsedLevelDbKey ParseLevelDbKey(std::string_view raw) {
  if (raw == "VERSION") return {LevelDbKeyKind::kVersion, {}, {}};
  if (raw.starts_with("METAACCESS:")) return {LevelDbKeyKind::kMetaAccess, raw.substr(11), {}};
  if (raw.starts_with("META:")) return {LevelDbKeyKind::kMeta, raw.substr(5), {}};
  if (raw.size() >= 3 && raw.front() == '_') {
    const size_t sep = raw.find('\0', 1);
    if (sep != std::string_view::npos && sep > 1 && sep + 1 < raw.size()) {
      return {LevelDbKeyKind::kEntry, raw.substr(1, sep - 1), raw.substr(sep + 1)};
    }
  }
  return {LevelDbKeyKind::kOther, {}, {}};
}

// Validates Blink localStorage key/value raw byte encoding per cached_storage_area.cc:35, 721-743, 799-818:
// first byte is StorageFormat (0 = UTF-16LE with even payload length, 1 = Latin-1 with any payload length >= 0).
inline bool IsValidDomStorageBytes(std::string_view bytes) {
  if (bytes.empty()) return false;
  const uint8_t fmt = static_cast<uint8_t>(bytes.front());
  if (fmt == 1u) return true;
  if (fmt == 0u) return ((bytes.size() - 1u) % 2u) == 0u;
  return false;
}

// Only http/https origins are imported (chrome://, chrome-extension://, devtools://, file://, etc. are skipped).
inline bool IsHttpOrHttpsStorageKey(std::string_view serialized_storage_key) {
  return serialized_storage_key.starts_with("http://") || serialized_storage_key.starts_with("https://");
}

// Validates SQLite `value_compression_type` per components/services/storage/public/cpp/compression.h:21-25
// before calling storage::Decompress() (which NOTREACHEDs on unknown enum values).
inline bool IsSupportedCompressionType(int type) {
  return type == 0 || type == 1 || type == 2;
}

// Validates LocalStorage SQLite schema version (1) and required columns of `maps` and `map_entries`
// per local_storage_sqlite.cc:26-50 and map_entries_table.cc:21-27.
inline bool ValidateLocalStorageSqliteSchema(int db_version,
                                             const std::vector<std::string>& maps_cols,
                                             const std::vector<std::string>& entries_cols) {
  if (db_version != kLocalStorageSqliteVersion) return false;
  std::set<std::string_view> mc(maps_cols.begin(), maps_cols.end());
  std::set<std::string_view> ec(entries_cols.begin(), entries_cols.end());
  return mc.contains("row_id") && mc.contains("storage_key") && ec.contains("map_id") &&
         ec.contains("value_compression_type") && ec.contains("key") && ec.contains("value");
}

struct LocalStorageEntry {
  std::string key;
  std::string value;
};

struct LocalStorageSite {
  std::string serialized_key;
  std::vector<LocalStorageEntry> entries;
  size_t total_bytes = 0;
};

struct LocalStorageTally {
  int sites_imported = 0;
  int entries_imported = 0;
  int sites_existing = 0;
  int sites_over_quota = 0;
  int sites_skipped_scheme = 0;
  int sites_invalid_key = 0;
  int entries_invalid = 0;
  int entries_failed = 0;
  bool limit_reached = false;
  int SkippedSites() const { return sites_over_quota + sites_invalid_key; }
};

struct LocalStorageLimits {
  size_t per_site_quota = kPerStorageAreaQuota;
  size_t max_sites = kMaxLocalStorageSites;
  size_t max_entries = kMaxLocalStorageEntries;
  size_t max_total_bytes = kMaxLocalStorageTotalBytes;
};

// Filters parsed raw entries by scheme (http/https only), existing StorageKeys in Zan (whole-site skip),
// Blink byte-format validity, per-site 10 MiB quota (whole-site skip), and global site/entry/byte caps.
inline std::vector<LocalStorageSite> FilterLocalStorageSites(
    std::map<std::string, std::vector<LocalStorageEntry>> raw_by_key,
    const std::set<std::string>& existing_keys,
    LocalStorageTally& tally,
    const LocalStorageLimits& limits = {}) {
  std::vector<LocalStorageSite> out;
  size_t total_entries = 0;
  size_t total_bytes = 0;

  for (auto& [storage_key, raw_entries] : raw_by_key) {
    if (!IsHttpOrHttpsStorageKey(storage_key)) {
      ++tally.sites_skipped_scheme;
      continue;
    }
    if (existing_keys.contains(storage_key)) {
      ++tally.sites_existing;
      continue;
    }
    std::vector<LocalStorageEntry> valid;
    valid.reserve(raw_entries.size());
    size_t site_bytes = 0;
    bool overflow = false;
    for (LocalStorageEntry& e : raw_entries) {
      if (!IsValidDomStorageBytes(e.key) || !IsValidDomStorageBytes(e.value)) {
        ++tally.entries_invalid;
        continue;
      }
      const size_t entry_bytes = e.key.size() + e.value.size();
      if (entry_bytes > limits.per_site_quota || site_bytes > limits.per_site_quota - entry_bytes) {
        overflow = true;
      } else {
        site_bytes += entry_bytes;
      }
      valid.push_back(std::move(e));
    }
    if (valid.empty()) continue;
    if (overflow || site_bytes > limits.per_site_quota) {
      ++tally.sites_over_quota;
      continue;
    }
    if (out.size() >= limits.max_sites || valid.size() > limits.max_entries - total_entries ||
        site_bytes > limits.max_total_bytes - total_bytes) {
      tally.limit_reached = true;
      break;
    }
    total_entries += valid.size();
    total_bytes += site_bytes;
    out.push_back(LocalStorageSite{storage_key, std::move(valid), site_bytes});
  }
  return out;
}

struct LocalStorageResult {
  std::string status;
  std::string error;
};

struct LocalStorageScanDecision {
  bool available = false;
  std::string error;
};

// Scan-time decision from existence probe only (never copies or opens LevelDB/SQLite during scan).
inline LocalStorageScanDecision SummarizeLocalStorageScan(LocalStorageBackend backend,
                                                          LocalStorageDbStatus probe_error) {
  if (backend != LocalStorageBackend::kNone) return {true, ""};
  if (probe_error == LocalStorageDbStatus::kPermissionDenied) return {false, "local_storage_permission_denied"};
  if (probe_error == LocalStorageDbStatus::kReadFailed) return {false, "local_storage_read_failed"};
  return {false, ""};
}

// Honest status and reason code for localStorage import. Neither backend present or legacy webappsstore = 0 sites
// (done, not an error); permission denied, unsupported version, read failure, and total write failure get error codes.
inline LocalStorageResult SummarizeLocalStorage(LocalStorageDbStatus db_status, const LocalStorageTally& t) {
  if (db_status == LocalStorageDbStatus::kMissing || db_status == LocalStorageDbStatus::kLegacyFormat) {
    return {"done", ""};
  }
  if (db_status == LocalStorageDbStatus::kPermissionDenied) return {"error", "local_storage_permission_denied"};
  if (db_status == LocalStorageDbStatus::kUnsupportedVersion) return {"error", "local_storage_unsupported_version"};
  if (db_status == LocalStorageDbStatus::kReadFailed) return {"error", "local_storage_read_failed"};
  if (t.sites_imported == 0 && t.entries_imported == 0 && t.entries_failed > 0) {
    return {"error", "local_storage_write_failed"};
  }
  return {"done", ""};
}

}  // namespace zan::arc

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_LOCALSTORAGE_POLICY_H_
