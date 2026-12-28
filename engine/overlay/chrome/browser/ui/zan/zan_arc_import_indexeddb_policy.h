#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_INDEXEDDB_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_INDEXEDDB_POLICY_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_policy.h"
#include "chrome/browser/ui/zan/zan_import_sources_policy.h"

// Chromium-family IndexedDB import policy: first-party origin identifier parsing (matching
// storage/common/database/database_identifier.cc), LevelDB+Blob / SQLite entry classification and merging,
// Zan rollout-stage backend selection (matching content/browser/indexed_db/instance/bucket_context.cc:229-285),
// conservative `Last Version` major-version gating, existing-site skipping, per-site/global byte & file caps,
// atomic staging temp-name generation, and honest reason codes.
// Pure C++20 with no Chromium headers so offline ASan/UBSan tests run across macOS, Linux, and Windows.
namespace zan::arc {

inline constexpr size_t kMaxIndexedDbSites = 1'000;
inline constexpr size_t kMaxIndexedDbSiteBytes = 100u << 20;   // 100 MiB per site
inline constexpr size_t kMaxIndexedDbSiteFiles = 2'000;        // files per site
inline constexpr size_t kMaxIndexedDbTotalBytes = 512u << 20;  // 512 MiB total
inline constexpr size_t kMaxIndexedDbTotalFiles = 20'000;      // total files across all sites

inline constexpr std::string_view kIndexedDbLevelDbSuffix = ".indexeddb.leveldb";
inline constexpr std::string_view kIndexedDbBlobSuffix = ".indexeddb.blob";
inline constexpr std::string_view kIndexedDbTempPrefix = ".zan-import-";

enum class IndexedDbStatus {
  kOk,
  kMissing,
  kPermissionDenied,
  kSourceNewer,
  kSourceVersionUnknown,
  kReadFailed,
  kCopyFailed,
};

enum class IndexedDbBackend {
  kNone,
  kLevelDb,
  kSqlite,
};

// Matches Chromium M160 content/browser/indexed_db/instance/bucket_context.cc:231-285:
// - kLevelDbPrefer: default stage `kUseLevelDbForNewStores` (Zan does not override kIdbSqliteBackingStore or
//   kIdbSqliteOnDiskRollout; both are FEATURE_DISABLED_BY_DEFAULT in content_features.cc:548-550). Zan reads
//   LevelDB whenever `.indexeddb.leveldb` is non-empty, and reads SQLite when LevelDB is absent and a SQLite DB exists.
// - kSqliteOnly: `kIdbSqliteBackingStore` enabled -> Zan reads SQLite only and ignores LevelDB.
// - kLevelDbOnly: `kUseLevelDbOnly` / `kUseLevelDbAsControl` -> Zan reads LevelDB only and ignores SQLite.
enum class IndexedDbTargetMode {
  kLevelDbPrefer,
  kSqliteOnly,
  kLevelDbOnly,
};

enum class IndexedDbEntryKind {
  kTemp,
  kLevelDb,
  kBlob,
  kSqlite,
};

struct ClassifiedIndexedDbEntry {
  IndexedDbEntryKind kind = IndexedDbEntryKind::kSqlite;
  std::string_view origin_id;
};

inline bool IsIndexedDbTempName(std::string_view name) {
  return name.starts_with(kIndexedDbTempPrefix);
}

inline ClassifiedIndexedDbEntry ClassifyIndexedDbEntry(std::string_view name) {
  if (IsIndexedDbTempName(name)) return {IndexedDbEntryKind::kTemp, {}};
  if (name.ends_with(kIndexedDbLevelDbSuffix)) {
    return {IndexedDbEntryKind::kLevelDb, name.substr(0, name.size() - kIndexedDbLevelDbSuffix.size())};
  }
  if (name.ends_with(kIndexedDbBlobSuffix)) {
    return {IndexedDbEntryKind::kBlob, name.substr(0, name.size() - kIndexedDbBlobSuffix.size())};
  }
  return {IndexedDbEntryKind::kSqlite, name};
}

// Matches Chromium M160 content/browser/indexed_db/file_path_util.cc:39-49:
// SQLite database file names are either "0" (empty db name) or unpadded Base32(SHA-256(name)) = 52 chars [A-Z2-7].
inline bool IsSqliteIndexedDbFile(std::string_view name) {
  if (name == "0") return true;
  if (name.size() != 52) return false;
  return std::all_of(name.begin(), name.end(), [](char c) {
    return (c >= 'A' && c <= 'Z') || (c >= '2' && c <= '7');
  });
}

struct ParsedOriginId {
  std::string scheme;
  std::string host;
  int port = 0;
  bool is_http_or_https = false;
  // Canonical origin string matching url::Origin::Serialize() / localStorage origin key (e.g. "https://example.com"
  // or "http://127.0.0.1:45124").
  std::string origin_key;
};

inline bool IsAsciiLowerAlnum(char c) {
  return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9');
}

inline bool IsValidSchemeChar(char c) {
  return IsAsciiLowerAlnum(c) || c == '+' || c == '-' || c == '.';
}

// Parses `<scheme>_<host>_<port>` as produced by `storage::GetIdentifierFromOrigin`
// (storage/common/database/database_identifier.cc:107-190). Returns std::nullopt for malformed names.
// Non-http(s) well-formed identifiers (chrome-extension_..., chrome_..., devtools_..., file__0) return a
// ParsedOriginId with `is_http_or_https = false` so callers count them as scheme-skipped rather than malformed.
inline std::optional<ParsedOriginId> ParseOriginIdentifier(std::string_view id) {
  if (id.empty() || id.size() > 255) return std::nullopt;
  for (unsigned char c : id) {
    if (c < 0x20u || c >= 0x7Fu || c == '/' || c == '\\' || c == ':') return std::nullopt;
  }
  if (id.find("..") != std::string_view::npos) return std::nullopt;

  const size_t first = id.find('_');
  const size_t last = id.rfind('_');
  if (first == std::string_view::npos || first == 0 || last <= first || last + 1 >= id.size()) {
    return std::nullopt;
  }

  const std::string_view scheme = id.substr(0, first);
  if (!(scheme.front() >= 'a' && scheme.front() <= 'z') ||
      !std::all_of(scheme.begin(), scheme.end(), IsValidSchemeChar)) {
    return std::nullopt;
  }

  const std::string_view port_str = id.substr(last + 1);
  if (port_str.size() > 5 || (port_str.size() > 1 && port_str.front() == '0') ||
      !std::all_of(port_str.begin(), port_str.end(), [](char c) { return c >= '0' && c <= '9'; })) {
    return std::nullopt;
  }
  int port = 0;
  for (char c : port_str) port = port * 10 + (c - '0');
  if (port > 65535) return std::nullopt;

  const std::string_view raw_host = id.substr(first + 1, last - first - 1);
  if (scheme == "file" && raw_host.empty() && port == 0) {
    return ParsedOriginId{"file", "", 0, false, "file://"};
  }
  if (scheme != "http" && scheme != "https") {
    if (raw_host.empty()) return std::nullopt;
    return ParsedOriginId{std::string(scheme), std::string(raw_host), port, false, {}};
  }

  if (raw_host.empty()) return std::nullopt;
  std::string host;
  if (raw_host.front() == '[' || raw_host.back() == ']') {
    // Escaped IPv6 literal per EscapeIPv6Hostname: "[1__2_3]" -> "[1::2:3]".
    if (raw_host.size() < 5 || raw_host.front() != '[' || raw_host.back() != ']') return std::nullopt;
    bool has_colon = false;
    host.reserve(raw_host.size());
    host.push_back('[');
    for (size_t i = 1; i + 1 < raw_host.size(); ++i) {
      const char c = raw_host.at(i);
      if (c == '_') {
        host.push_back(':');
        has_colon = true;
      } else if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) {
        host.push_back(c);
      } else {
        return std::nullopt;
      }
    }
    host.push_back(']');
    if (!has_colon) return std::nullopt;
  } else {
    if (raw_host.front() == '.' || raw_host.back() == '.') return std::nullopt;
    for (char c : raw_host) {
      if (!(IsAsciiLowerAlnum(c) || c == '-' || c == '.')) return std::nullopt;
    }
    host.assign(raw_host);
  }

  const int norm_port =
      ((scheme == "http" && port == 80) || (scheme == "https" && port == 443)) ? 0 : port;
  std::string key = std::string(scheme) + "://" + host;
  if (norm_port != 0) key += ":" + std::to_string(norm_port);
  return ParsedOriginId{std::string(scheme), std::move(host), norm_port, true, std::move(key)};
}

// Parses Chromium `Last Version` file contents (e.g. "159.0.8154.108") into the major milestone int.
inline std::optional<int> ParseChromiumMajorVersion(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t' || text.front() == '\r' || text.front() == '\n')) {
    text.remove_prefix(1);
  }
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n')) {
    text.remove_suffix(1);
  }
  if (text.empty() || text.size() > 64) return std::nullopt;

  int components = 0;
  int major = 0;
  size_t pos = 0;
  while (pos < text.size()) {
    const size_t dot = text.find('.', pos);
    const std::string_view part = dot == std::string_view::npos ? text.substr(pos) : text.substr(pos, dot - pos);
    if (part.empty() || part.size() > 9 ||
        !std::all_of(part.begin(), part.end(), [](char c) { return c >= '0' && c <= '9'; })) {
      return std::nullopt;
    }
    if (components == 0) {
      if (part.size() > 1 && part.front() == '0') return std::nullopt;
      for (char c : part) major = major * 10 + (c - '0');
    }
    ++components;
    if (dot == std::string_view::npos) break;
    pos = dot + 1;
    if (pos == text.size()) return std::nullopt;  // trailing dot
  }
  if (components < 2 || components > 4 || major < 1 || major > 10'000) return std::nullopt;
  return major;
}

// Extracts the Chromium version string from a parsed `<profile>/Preferences` JSON according to `source`.
inline std::optional<std::string_view> ExtractPreferencesChromiumVersion(const Json* prefs,
                                                                         IndexedDbVersionSource source) {
  if (!prefs) return std::nullopt;
  if (source == IndexedDbVersionSource::kPreferencesLastOperaVersion) {
    const Json* node = prefs->Path({"extensions", "last_opera_version"});
    if (node && node->Str() && !node->Str()->empty()) return *node->Str();
  }
  return std::nullopt;
}

// Conservative version gate: skip all IndexedDB when the source browser has no verified Chromium version source,
// when the version text is missing/malformed, or when source major > Zan's Chromium major.
inline IndexedDbStatus CheckIndexedDbSourceVersion(IndexedDbVersionSource source,
                                                   std::optional<std::string_view> version_text,
                                                   int zan_chromium_major) {
  if (zan_chromium_major < 1 || source == IndexedDbVersionSource::kNone || !version_text) {
    return IndexedDbStatus::kSourceVersionUnknown;
  }
  const std::optional<int> src_major = ParseChromiumMajorVersion(*version_text);
  if (!src_major) return IndexedDbStatus::kSourceVersionUnknown;
  if (*src_major > zan_chromium_major) return IndexedDbStatus::kSourceNewer;
  return IndexedDbStatus::kOk;
}

struct IndexedDbDirStats {
  std::string name;
  bool has_files = false;
  bool has_sqlite_db_file = false;
  size_t file_count = 0;
  size_t total_bytes = 0;
};

struct IndexedDbDirCopy {
  std::string src_name;
  std::string temp_name;
  std::string final_name;
};

struct IndexedDbSitePlan {
  std::string origin_key;
  std::string origin_id;
  IndexedDbBackend backend = IndexedDbBackend::kNone;
  std::vector<IndexedDbDirCopy> dirs;
  size_t file_count = 0;
  size_t total_bytes = 0;
};

struct IndexedDbLimits {
  size_t max_sites = kMaxIndexedDbSites;
  size_t max_site_bytes = kMaxIndexedDbSiteBytes;
  size_t max_site_files = kMaxIndexedDbSiteFiles;
  size_t max_total_bytes = kMaxIndexedDbTotalBytes;
  size_t max_total_files = kMaxIndexedDbTotalFiles;
};

struct IndexedDbTally {
  int sites_imported = 0;
  int sites_existing = 0;
  int sites_skipped_scheme = 0;
  int sites_malformed = 0;
  int sites_skipped_backend = 0;
  int sites_over_limit = 0;
  int sites_changed = 0;
  int sites_failed = 0;
  int non_default_buckets_skipped = 0;
  bool limit_reached = false;
  int SkippedSites() const {
    return sites_malformed + sites_skipped_backend + sites_over_limit + sites_changed;
  }
};

inline std::string MakeIndexedDbTempName(uint64_t run_tag, size_t site_index, std::string_view part) {
  return std::string(kIndexedDbTempPrefix) + std::to_string(run_tag) + "-" + std::to_string(site_index) + "-" +
         std::string(part);
}

// Groups source IndexedDB directories by origin, filters by scheme/malformed/existing-in-Zan/target-backend/limits,
// and emits atomic copy plans (src -> same-FS `.zan-import-*` temp -> final).
inline std::vector<IndexedDbSitePlan> PlanIndexedDbSites(const std::vector<IndexedDbDirStats>& source_dirs,
                                                         const std::vector<std::string>& existing_target_dirs,
                                                         IndexedDbTargetMode target_mode,
                                                         uint64_t run_tag,
                                                         IndexedDbTally& tally,
                                                         const IndexedDbLimits& limits = {}) {
  // Any presence of `.leveldb`, `.blob`, or SQLite dir for an origin in Zan marks it as existing (skip whole site).
  std::set<std::string> existing_origins;
  for (const std::string& name : existing_target_dirs) {
    const ClassifiedIndexedDbEntry c = ClassifyIndexedDbEntry(name);
    if (c.kind == IndexedDbEntryKind::kTemp) continue;
    if (const auto parsed = ParseOriginIdentifier(c.origin_id); parsed && parsed->is_http_or_https) {
      existing_origins.insert(parsed->origin_key);
    }
  }

  struct Group {
    std::string origin_id;
    std::optional<IndexedDbDirStats> leveldb;
    std::optional<IndexedDbDirStats> blob;
    std::optional<IndexedDbDirStats> sqlite;
  };
  std::map<std::string, Group> groups;
  std::set<std::string> skipped_scheme_ids;
  std::set<std::string> malformed_ids;

  for (const IndexedDbDirStats& d : source_dirs) {
    const ClassifiedIndexedDbEntry c = ClassifyIndexedDbEntry(d.name);
    if (c.kind == IndexedDbEntryKind::kTemp) continue;
    const auto parsed = ParseOriginIdentifier(c.origin_id);
    if (!parsed) {
      malformed_ids.insert(std::string(c.origin_id));
      continue;
    }
    if (!parsed->is_http_or_https) {
      skipped_scheme_ids.insert(std::string(c.origin_id));
      continue;
    }
    Group& g = groups[parsed->origin_key];
    if (g.origin_id.empty()) g.origin_id = std::string(c.origin_id);
    if (c.kind == IndexedDbEntryKind::kLevelDb) {
      g.leveldb = d;
    } else if (c.kind == IndexedDbEntryKind::kBlob) {
      g.blob = d;
    } else {
      g.sqlite = d;
    }
  }
  tally.sites_skipped_scheme += static_cast<int>(skipped_scheme_ids.size());
  tally.sites_malformed += static_cast<int>(malformed_ids.size());

  std::vector<IndexedDbSitePlan> out;
  size_t total_bytes = 0;
  size_t total_files = 0;
  size_t plan_idx = 0;

  for (const auto& [origin_key, g] : groups) {
    const bool has_ldb = g.leveldb && g.leveldb->has_files;
    const bool has_sq = g.sqlite && g.sqlite->has_sqlite_db_file;
    if (!has_ldb && !has_sq) continue;  // orphan blob or empty directory

    if (existing_origins.contains(origin_key)) {
      ++tally.sites_existing;
      continue;
    }

    IndexedDbBackend chosen = IndexedDbBackend::kNone;
    if (target_mode == IndexedDbTargetMode::kLevelDbPrefer) {
      chosen = has_ldb ? IndexedDbBackend::kLevelDb : IndexedDbBackend::kSqlite;
    } else if (target_mode == IndexedDbTargetMode::kSqliteOnly) {
      if (has_sq) {
        chosen = IndexedDbBackend::kSqlite;
      } else {
        ++tally.sites_skipped_backend;
        continue;
      }
    } else {
      if (has_ldb) {
        chosen = IndexedDbBackend::kLevelDb;
      } else {
        ++tally.sites_skipped_backend;
        continue;
      }
    }

    IndexedDbSitePlan plan;
    plan.origin_key = origin_key;
    plan.origin_id = g.origin_id;
    plan.backend = chosen;
    if (chosen == IndexedDbBackend::kLevelDb) {
      plan.file_count = g.leveldb->file_count;
      plan.total_bytes = g.leveldb->total_bytes;
      plan.dirs.push_back({g.leveldb->name, MakeIndexedDbTempName(run_tag, plan_idx, "leveldb"), g.leveldb->name});
      if (g.blob && g.blob->has_files) {
        if (g.blob->file_count > limits.max_site_files ||
            plan.file_count > limits.max_site_files - g.blob->file_count ||
            g.blob->total_bytes > limits.max_site_bytes ||
            plan.total_bytes > limits.max_site_bytes - g.blob->total_bytes) {
          ++tally.sites_over_limit;
          continue;
        }
        plan.file_count += g.blob->file_count;
        plan.total_bytes += g.blob->total_bytes;
        plan.dirs.push_back({g.blob->name, MakeIndexedDbTempName(run_tag, plan_idx, "blob"), g.blob->name});
      }
    } else {
      plan.file_count = g.sqlite->file_count;
      plan.total_bytes = g.sqlite->total_bytes;
      plan.dirs.push_back({g.sqlite->name, MakeIndexedDbTempName(run_tag, plan_idx, "sqlite"), g.sqlite->name});
    }

    if (plan.file_count > limits.max_site_files || plan.total_bytes > limits.max_site_bytes) {
      ++tally.sites_over_limit;
      continue;
    }
    if (out.size() >= limits.max_sites || plan.file_count > limits.max_total_files - total_files ||
        plan.total_bytes > limits.max_total_bytes - total_bytes) {
      tally.limit_reached = true;
      break;
    }
    total_files += plan.file_count;
    total_bytes += plan.total_bytes;
    ++plan_idx;
    out.push_back(std::move(plan));
  }
  return out;
}

struct IndexedDbResult {
  std::string status;
  std::string error;
};

struct IndexedDbScanDecision {
  bool available = false;
  std::string error;
};

inline IndexedDbScanDecision SummarizeIndexedDbScan(bool has_dir_entries, IndexedDbStatus probe_status) {
  if (has_dir_entries) return {true, ""};
  if (probe_status == IndexedDbStatus::kPermissionDenied) return {false, "indexed_db_permission_denied"};
  if (probe_status == IndexedDbStatus::kReadFailed) return {false, "indexed_db_read_failed"};
  return {false, ""};
}

inline IndexedDbResult SummarizeIndexedDb(IndexedDbStatus status, const IndexedDbTally& t) {
  if (status == IndexedDbStatus::kMissing) return {"done", ""};
  if (status == IndexedDbStatus::kPermissionDenied) return {"error", "indexed_db_permission_denied"};
  // Intentional conservative version skips are reported as "skipped" (not "error") so FinishRun does not
  // surface an internal error code in the generic receipt `error` field; `indexedDbError` carries the reason.
  if (status == IndexedDbStatus::kSourceNewer) return {"skipped", "indexed_db_source_newer"};
  if (status == IndexedDbStatus::kSourceVersionUnknown) return {"skipped", "indexed_db_source_version_unknown"};
  if (status == IndexedDbStatus::kReadFailed) return {"error", "indexed_db_read_failed"};
  if (status == IndexedDbStatus::kCopyFailed) return {"error", "indexed_db_copy_failed"};
  if (t.sites_imported == 0 && t.sites_failed > 0) return {"error", "indexed_db_copy_failed"};
  return {"done", ""};
}

}  // namespace zan::arc

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_INDEXEDDB_POLICY_H_
