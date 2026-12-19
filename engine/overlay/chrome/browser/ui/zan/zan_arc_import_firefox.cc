#include "chrome/browser/ui/zan/zan_arc_import_firefox.h"

#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/containers/span.h"
#include "base/files/file.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/time/time.h"
#include "chrome/browser/ui/zan/zan_arc_import_cookies.h"
#include "chrome/browser/ui/zan/zan_arc_import_extra.h"
#include "chrome/browser/ui/zan/zan_arc_import_firefox_passwords_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_firefox_sitedata_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_zen_policy.h"
#include "sql/database.h"
#include "sql/statement.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"
#include "third_party/boringssl/src/include/openssl/mem.h"

namespace zan {

namespace {

// Resolves one parsed `profiles.ini` entry to a real local directory without following symlinks.
base::FilePath ResolveProfileEntryPath(const base::FilePath& root, const arc::FirefoxProfile& p) {
  if (p.path.empty()) return {};
  base::FilePath target;
  if (p.is_relative) {
    const base::FilePath rel = base::FilePath::FromUTF8Unsafe(p.path);
    if (rel.IsAbsolute() || rel.ReferencesParent()) return {};
    // Walk components from `root` to reject any symlinked intermediate directory (e.g. `Profiles`).
    target = root;
    for (const auto& comp : rel.GetComponents()) {
      target = target.Append(comp);
      if (base::IsLink(target)) return {};
    }
  } else {
    target = base::FilePath::FromUTF8Unsafe(p.path);
    if (!target.IsAbsolute() || target.ReferencesParent() || base::IsLink(target)) return {};
  }
  return base::DirectoryExists(target) ? target : base::FilePath();
}

std::vector<arc::FirefoxProfile> ReadProfilesIni(const base::FilePath& root) {
  if (root.empty() || base::IsLink(root)) return {};
  const base::FilePath ini = root.Append(FILE_PATH_LITERAL("profiles.ini"));
  if (base::IsLink(ini)) return {};
  std::string text;
  if (!base::ReadFileToStringWithMaxSize(ini, &text, arc::kMaxProfilesIniBytes)) return {};
  return arc::ParseFirefoxProfilesIni(text);
}

bool FirefoxProfileHasData(const base::FilePath& dir) {
  if (dir.empty() || base::IsLink(dir) || !base::DirectoryExists(dir)) return false;
  for (const auto* file : {FILE_PATH_LITERAL("places.sqlite"), FILE_PATH_LITERAL("cookies.sqlite"),
                           FILE_PATH_LITERAL("webappsstore.sqlite"), FILE_PATH_LITERAL("zen-sessions.jsonlz4"),
                           FILE_PATH_LITERAL("sessionstore.jsonlz4")}) {
    const base::FilePath p = dir.Append(file);
    if (!base::IsLink(p) && base::PathExists(p)) return true;
  }
  const base::FilePath backups = dir.Append(FILE_PATH_LITERAL("sessionstore-backups"));
  if (!base::IsLink(backups) && !base::IsLink(backups.Append(FILE_PATH_LITERAL("recovery.jsonlz4"))) &&
      base::PathExists(backups.Append(FILE_PATH_LITERAL("recovery.jsonlz4")))) {
    return true;
  }
  const base::FilePath storage_default =
      dir.Append(FILE_PATH_LITERAL("storage")).Append(FILE_PATH_LITERAL("default"));
  return !base::IsLink(storage_default) && base::DirectoryExists(storage_default);
}

int64_t FirefoxNowChromiumUs() {
  return base::Time::Now().ToDeltaSinceWindowsEpoch().InMicroseconds();
}

arc::CookieDbStatus MapCookieOpenStatus(OpenDbStatus st, bool unsupported_version) {
  if (unsupported_version) return arc::CookieDbStatus::kUnsupportedVersion;
  switch (st) {
    case OpenDbStatus::kOk:
      return arc::CookieDbStatus::kOk;
    case OpenDbStatus::kMissing:
      return arc::CookieDbStatus::kMissing;
    case OpenDbStatus::kPermissionDenied:
      return arc::CookieDbStatus::kPermissionDenied;
    case OpenDbStatus::kError:
      return arc::CookieDbStatus::kReadFailed;
  }
  return arc::CookieDbStatus::kReadFailed;
}

bool ReadUserVersion(sql::Database& db, int& version_out) {
  sql::Statement ver(db.GetUniqueStatement(base::cstring_view(arc::kPlacesUserVersionSql)));
  if (!ver.is_valid() || !ver.Step()) return false;
  version_out = ver.ColumnInt(0);
  return true;
}

struct FirefoxLsProbe {
  bool has_lsng = false;
  bool has_legacy = false;
  arc::LocalStorageDbStatus error = arc::LocalStorageDbStatus::kMissing;
};

// Existence probe only (never opens SQLite): checks for any `<profile>/storage/default/<origin>/ls/data.sqlite`
// or legacy `<profile>/webappsstore.sqlite`.
FirefoxLsProbe ProbeFirefoxLsStorage(const base::FilePath& dir) {
  FirefoxLsProbe out;
  const base::FilePath storage_dir = dir.Append(FILE_PATH_LITERAL("storage"));
  const base::FilePath default_dir = storage_dir.Append(FILE_PATH_LITERAL("default"));
  const base::FilePath legacy_db = dir.Append(FILE_PATH_LITERAL("webappsstore.sqlite"));
  if (!base::IsLink(legacy_db) && base::PathExists(legacy_db)) out.has_legacy = true;

  if (base::IsLink(storage_dir) || base::IsLink(default_dir)) {
    out.error = arc::LocalStorageDbStatus::kReadFailed;
    return out;
  }
  if (!base::DirectoryExists(default_dir)) {
    base::File probe(default_dir, base::File::FLAG_OPEN | base::File::FLAG_READ);
    if (!probe.IsValid() && probe.error_details() == base::File::FILE_ERROR_ACCESS_DENIED) {
      out.error = arc::LocalStorageDbStatus::kPermissionDenied;
    } else if (base::PathExists(default_dir)) {
      out.error = arc::LocalStorageDbStatus::kReadFailed;
    } else {
      out.error = arc::LocalStorageDbStatus::kMissing;
    }
    return out;
  }

  base::FileEnumerator it(default_dir, /*recursive=*/false, base::FileEnumerator::DIRECTORIES,
                          base::FilePath::StringType(), base::FileEnumerator::FolderSearchPolicy::MATCH_ONLY,
                          base::FileEnumerator::ErrorPolicy::STOP_ENUMERATION);
  for (base::FilePath origin_dir = it.Next(); !origin_dir.empty(); origin_dir = it.Next()) {
    if (base::IsLink(origin_dir)) continue;
    const base::FilePath ls_dir = origin_dir.Append(FILE_PATH_LITERAL("ls"));
    if (base::IsLink(ls_dir)) continue;
    const base::FilePath data_db = ls_dir.Append(FILE_PATH_LITERAL("data.sqlite"));
    if (!base::IsLink(data_db) && base::PathExists(data_db)) {
      out.has_lsng = true;
      out.error = arc::LocalStorageDbStatus::kOk;
      return out;
    }
  }
  const base::File::Error err = it.GetError();
  if (err == base::File::FILE_ERROR_ACCESS_DENIED) out.error = arc::LocalStorageDbStatus::kPermissionDenied;
  else if (err == base::File::FILE_ERROR_NOT_FOUND || err == base::File::FILE_OK) out.error = arc::LocalStorageDbStatus::kMissing;
  else out.error = arc::LocalStorageDbStatus::kReadFailed;
  return out;
}

arc::FirefoxPlacesStatus MapOpenStatus(OpenDbStatus st, bool unsupported_version) {
  if (unsupported_version) return arc::FirefoxPlacesStatus::kUnsupportedVersion;
  switch (st) {
    case OpenDbStatus::kOk:
      return arc::FirefoxPlacesStatus::kOk;
    case OpenDbStatus::kMissing:
      return arc::FirefoxPlacesStatus::kMissing;
    case OpenDbStatus::kPermissionDenied:
      return arc::FirefoxPlacesStatus::kPermissionDenied;
    case OpenDbStatus::kError:
      return arc::FirefoxPlacesStatus::kReadFailed;
  }
  return arc::FirefoxPlacesStatus::kReadFailed;
}

bool CheckPlacesSchema(sql::Database& db, bool& unsupported_version) {
  sql::Statement ver(db.GetUniqueStatement(base::cstring_view(arc::kPlacesUserVersionSql)));
  if (!ver.is_valid() || !ver.Step()) return false;
  const int schema_version = ver.ColumnInt(0);
  if (!arc::IsPlacesSchemaVersionSupported(schema_version)) {
    unsupported_version = true;
    return false;
  }
  return true;
}

}  // namespace

std::vector<arc::SourceProfile> ExistingFirefoxProfiles(const base::FilePath& root) {
  std::vector<arc::SourceProfile> out;
  for (const arc::FirefoxProfile& p : ReadProfilesIni(root)) {
    const base::FilePath dir = ResolveProfileEntryPath(root, p);
    if (FirefoxProfileHasData(dir)) {
      out.push_back(arc::SourceProfile{p.id, p.name});
    }
  }
  return out;
}

base::FilePath ResolveFirefoxProfileDir(const base::FilePath& root, std::string_view profile_id) {
  profile_id = arc::StoreProfileSection(profile_id);  // `root` is already the Store package's for its profiles.
  const std::vector<arc::FirefoxProfile> profiles = ReadProfilesIni(root);
  for (const arc::FirefoxProfile& p : profiles) {
    if (!profile_id.empty() && p.id != profile_id) continue;
    const base::FilePath dir = ResolveProfileEntryPath(root, p);
    if (!dir.empty()) return dir;
  }
  return {};
}

FirefoxBookmarksRead ReadFirefoxBookmarks(const base::FilePath& root, std::string_view profile_id) {
  FirefoxBookmarksRead result;
  const base::FilePath dir = ResolveFirefoxProfileDir(root, profile_id);
  if (dir.empty()) return result;
  const base::FilePath places = dir.Append(FILE_PATH_LITERAL("places.sqlite"));
  bool unsupported_version = false;
  std::vector<arc::MozBookmarkRow> rows;
  const OpenDbStatus st = OpenArcDatabase(
      places, "FirefoxImporter", arc::kMaxPlacesBytes, [&](sql::Database& db) -> arc::QueryResult {
        rows.clear();
        unsupported_version = false;
        if (!CheckPlacesSchema(db, unsupported_version)) return {false, 0, 0};
        sql::Statement s(db.GetUniqueStatement(base::cstring_view(arc::kFirefoxBookmarksSql)));
        if (!s.is_valid()) return {false, 0, 0};
        size_t count = 0;
        while (s.Step()) {
          ++count;
          rows.push_back(arc::MozBookmarkRow{
              s.ColumnInt64(0),
              s.ColumnInt(1),
              s.ColumnInt64(2),
              s.ColumnInt(3),
              s.ColumnString(4),
              s.ColumnString(5),
              s.ColumnString(6),
          });
          if (rows.size() >= arc::kMaxHistoryRowsRead) break;
        }
        return {s.Succeeded(), count, 0};
      });
  const arc::FirefoxPlacesStatus status = MapOpenStatus(st, unsupported_version);
  if (status != arc::FirefoxPlacesStatus::kOk) {
    result.error = std::string(arc::FirefoxPlacesErrorCode(status, /*for_history=*/false));
    return result;
  }
  std::set<std::string> seen;
  arc::BuildFirefoxBookmarks(rows, seen, result.bookmarks);
  return result;
}

FirefoxHistoryScan CountFirefoxHistory(const base::FilePath& root,
                                       std::string_view profile_id,
                                       int64_t now_chromium_us) {
  FirefoxHistoryScan scan;
  const base::FilePath dir = ResolveFirefoxProfileDir(root, profile_id);
  if (dir.empty()) return scan;
  const base::FilePath places = dir.Append(FILE_PATH_LITERAL("places.sqlite"));
  const int64_t since_unix_us = arc::ChromiumUsToFirefoxSinceUs(now_chromium_us - arc::kHistoryDays * arc::kDayUs);
  bool unsupported_version = false;
  int64_t count = 0;
  const OpenDbStatus st = OpenArcDatabase(
      places, "FirefoxImporter", arc::kMaxPlacesBytes, [&](sql::Database& db) -> arc::QueryResult {
        count = 0;
        unsupported_version = false;
        if (!CheckPlacesSchema(db, unsupported_version)) return {false, 0, 0};
        sql::Statement s(db.GetUniqueStatement(base::cstring_view(arc::kFirefoxHistoryCountSql)));
        if (!s.is_valid()) return {false, 0, 0};
        s.BindInt64(0, since_unix_us);
        if (!s.Step()) return {s.Succeeded(), 0, 0};
        count = std::max<int64_t>(s.ColumnInt64(0), 0);
        return {true, 1, 0};
      });
  const arc::FirefoxPlacesStatus status = MapOpenStatus(st, unsupported_version);
  if (status != arc::FirefoxPlacesStatus::kOk) {
    scan.error = std::string(arc::FirefoxPlacesErrorCode(status, /*for_history=*/true));
    return scan;
  }
  scan.count = static_cast<int>(std::min<int64_t>(count, arc::kMaxHistory));
  return scan;
}

std::string ReadFirefoxHistory(const base::FilePath& root,
                               std::string_view profile_id,
                               int64_t now_chromium_us,
                               std::vector<arc::Visit>& out) {
  const base::FilePath dir = ResolveFirefoxProfileDir(root, profile_id);
  if (dir.empty()) return "";
  const base::FilePath places = dir.Append(FILE_PATH_LITERAL("places.sqlite"));
  const int64_t since_unix_us = arc::ChromiumUsToFirefoxSinceUs(now_chromium_us - arc::kHistoryDays * arc::kDayUs);
  bool unsupported_version = false;
  const OpenDbStatus st = OpenArcDatabase(
      places, "FirefoxImporter", arc::kMaxPlacesBytes, [&](sql::Database& db) -> arc::QueryResult {
        out.clear();
        unsupported_version = false;
        if (!CheckPlacesSchema(db, unsupported_version)) return {false, 0, 0};
        sql::Statement s(db.GetUniqueStatement(base::cstring_view(arc::kFirefoxHistorySql)));
        if (!s.is_valid()) return {false, 0, 0};
        s.BindInt64(0, since_unix_us);
        size_t rows = 0;
        while (s.Step()) {
          ++rows;
          if (auto v = arc::TakeFirefoxVisit(s.ColumnString(0), s.ColumnString(1), s.ColumnInt64(2),
                                             s.ColumnInt64(3), s.ColumnInt64(4), now_chromium_us)) {
            out.push_back(std::move(*v));
          }
          if (out.size() >= arc::kMaxHistory || rows >= arc::kMaxHistoryRowsRead) break;
        }
        return {s.Succeeded(), rows, 0};
      });
  const arc::FirefoxPlacesStatus status = MapOpenStatus(st, unsupported_version);
  return std::string(arc::FirefoxPlacesErrorCode(status, /*for_history=*/true));
}

CookieScanSummary CountFirefoxCookies(const base::FilePath& root, std::string_view profile_id) {
  const base::FilePath dir = ResolveFirefoxProfileDir(root, profile_id);
  if (dir.empty()) return {0, ""};
  const base::FilePath db_path = dir.Append(FILE_PATH_LITERAL("cookies.sqlite"));
  const int64_t now_us = FirefoxNowChromiumUs();
  int64_t count = 0;
  bool unsupported = false;
  const OpenDbStatus st = OpenArcDatabase(
      db_path, "FirefoxImporter", arc::kMaxCookieDbBytes, [&](sql::Database& db) -> arc::QueryResult {
        count = 0;
        unsupported = false;
        int ver = 0;
        if (!ReadUserVersion(db, ver)) return {false, 0, 0};
        if (!arc::IsFirefoxCookiesSchemaVersionSupported(ver)) {
          unsupported = true;
          return {true, 0, 0};
        }
        sql::Statement s(db.GetUniqueStatement(base::cstring_view(arc::kFirefoxCookiesCountSql)));
        if (!s.is_valid()) return {false, 0, 0};
        s.BindInt64(0, arc::FirefoxNowExpiryThreshold(now_us, ver));
        if (!s.Step()) return {false, 0, 0};
        count = std::max<int64_t>(s.ColumnInt64(0), 0);
        return {s.Succeeded(), 1, 0};
      });
  if (st == OpenDbStatus::kMissing) return {0, ""};
  if (st == OpenDbStatus::kPermissionDenied) return {0, "cookies_permission_denied"};
  if (unsupported) return {0, "cookies_unsupported_version"};
  if (st != OpenDbStatus::kOk) return {0, "cookies_read_failed"};
  return {static_cast<int>(std::min<int64_t>(count, arc::kMaxCookies)), ""};
}

std::unique_ptr<ZanArcImport::CookiesRead> ReadFirefoxCookies(const base::FilePath& root,
                                                              std::string_view profile_id) {
  auto read = std::make_unique<ZanArcImport::CookiesRead>();
  const base::FilePath dir = ResolveFirefoxProfileDir(root, profile_id);
  if (dir.empty()) {
    read->db_status = arc::CookieDbStatus::kMissing;
    return read;
  }
  const base::FilePath db_path = dir.Append(FILE_PATH_LITERAL("cookies.sqlite"));
  int schema_version = 0;
  bool unsupported = false;
  std::vector<arc::MozCookieRow> rows;
  const OpenDbStatus st = OpenArcDatabase(
      db_path, "FirefoxImporter", arc::kMaxCookieDbBytes, [&](sql::Database& db) -> arc::QueryResult {
        rows.clear();
        schema_version = 0;
        unsupported = false;
        if (!ReadUserVersion(db, schema_version)) return {false, 0, 0};
        if (!arc::IsFirefoxCookiesSchemaVersionSupported(schema_version)) {
          unsupported = true;
          return {true, 0, 0};
        }
        const base::cstring_view sql =
            schema_version >= arc::kFirefoxCookiesSchemeMapSchemaVersion
                ? base::cstring_view(arc::kFirefoxCookiesSqlV12)
                : base::cstring_view(arc::kFirefoxCookiesSqlV11);
        sql::Statement s(db.GetUniqueStatement(sql));
        if (!s.is_valid()) return {false, 0, 0};
        size_t n = 0;
        while (s.Step()) {
          ++n;
          rows.push_back(arc::MozCookieRow{
              s.ColumnString(0),
              s.ColumnString(1),
              s.ColumnString(2),
              s.ColumnString(3),
              s.ColumnString(4),
              s.ColumnInt64(5),
              s.ColumnInt64(6),
              s.ColumnInt64(7),
              s.ColumnBool(8),
              s.ColumnBool(9),
              s.ColumnInt(10),
              s.ColumnInt(11),
          });
          if (rows.size() >= arc::kMaxCookieRowsRead) return {true, n, 0};
        }
        return {s.Succeeded(), n, 0};
      });

  read->db_status = MapCookieOpenStatus(st, unsupported);
  read->key = arc::KeyStatus::kOk;
  if (read->db_status != arc::CookieDbStatus::kOk) return read;

  const std::vector<arc::CookieRow> neutral =
      arc::ConvertFirefoxCookies(schema_version, rows, FirefoxNowChromiumUs(), read->tally);
  read->cookies.reserve(neutral.size());
  for (const arc::CookieRow& r : neutral) {
    std::unique_ptr<net::CanonicalCookie> cc = BuildCanonicalCookie(r, r.value);
    if (cc) {
      read->cookies.push_back(std::move(cc));
      ++read->tally.imported;
    } else {
      ++read->tally.failed;
    }
  }
  return read;
}

LocalStorageScanSummary ProbeFirefoxLocalStorage(const base::FilePath& root, std::string_view profile_id) {
  const base::FilePath dir = ResolveFirefoxProfileDir(root, profile_id);
  if (dir.empty()) return {false, ""};
  const FirefoxLsProbe probe = ProbeFirefoxLsStorage(dir);
  const arc::LocalStorageScanDecision dec =
      arc::SummarizeFirefoxLocalStorageProbe(probe.has_lsng, probe.has_legacy, probe.error);
  return {dec.available, dec.error};
}

std::unique_ptr<ZanArcImport::LocalStorageReadData> ReadFirefoxLocalStorage(const base::FilePath& root,
                                                                            std::string profile_id) {
  auto read = std::make_unique<ZanArcImport::LocalStorageReadData>();
  const base::FilePath dir = ResolveFirefoxProfileDir(root, profile_id);
  if (dir.empty()) {
    read->db_status = arc::LocalStorageDbStatus::kMissing;
    return read;
  }
  const FirefoxLsProbe probe = ProbeFirefoxLsStorage(dir);
  if (!probe.has_lsng) {
    if (probe.error == arc::LocalStorageDbStatus::kPermissionDenied) {
      read->db_status = arc::LocalStorageDbStatus::kPermissionDenied;
    } else if (probe.has_legacy) {
      // Only treat `webappsstore.sqlite` as legacy site data when it actually holds rows.
      int64_t legacy_rows = 0;
      const base::FilePath legacy_db = dir.Append(FILE_PATH_LITERAL("webappsstore.sqlite"));
      const OpenDbStatus st = OpenArcDatabase(
          legacy_db, "FirefoxImporter", arc::kMaxFirefoxLsDbBytes, [&](sql::Database& db) -> arc::QueryResult {
            sql::Statement s(db.GetUniqueStatement(base::cstring_view(arc::kFirefoxLegacyWebappsCountSql)));
            if (!s.is_valid() || !s.Step()) return {false, 0, 0};
            legacy_rows = std::max<int64_t>(s.ColumnInt64(0), 0);
            return {s.Succeeded(), 1, 0};
          });
      read->db_status = (st == OpenDbStatus::kOk && legacy_rows > 0) ? arc::LocalStorageDbStatus::kLegacyFormat
                                                                     : arc::LocalStorageDbStatus::kMissing;
    } else {
      read->db_status = probe.error;
    }
    return read;
  }

  const base::FilePath default_dir =
      dir.Append(FILE_PATH_LITERAL("storage")).Append(FILE_PATH_LITERAL("default"));
  std::map<std::string, std::vector<arc::LocalStorageEntry>> raw;
  size_t total_entries_read = 0;
  size_t dirs_checked = 0;
  bool any_db_opened = false;
  bool any_permission_denied = false;
  bool any_unsupported = false;

  base::FileEnumerator it(default_dir, /*recursive=*/false, base::FileEnumerator::DIRECTORIES,
                          base::FilePath::StringType(), base::FileEnumerator::FolderSearchPolicy::MATCH_ONLY,
                          base::FileEnumerator::ErrorPolicy::STOP_ENUMERATION);
  for (base::FilePath origin_dir = it.Next(); !origin_dir.empty(); origin_dir = it.Next()) {
    if (base::IsLink(origin_dir)) continue;
    const arc::FirefoxOriginParseResult parsed = arc::ParseFirefoxOriginDir(origin_dir.BaseName().AsUTF8Unsafe());
    if (parsed.kind == arc::FirefoxOriginKind::kOriginAttributes) {
      ++read->tally.sites_invalid_key;
      continue;
    }
    if (parsed.kind == arc::FirefoxOriginKind::kNonHttpScheme) {
      ++read->tally.sites_skipped_scheme;
      continue;
    }
    if (parsed.kind != arc::FirefoxOriginKind::kOk) {
      ++read->tally.sites_invalid_key;
      continue;
    }
    const base::FilePath ls_dir = origin_dir.Append(FILE_PATH_LITERAL("ls"));
    const base::FilePath data_db = ls_dir.Append(FILE_PATH_LITERAL("data.sqlite"));
    if (base::IsLink(ls_dir) || base::IsLink(data_db) || !base::PathExists(data_db)) continue;
    if (++dirs_checked > arc::kMaxLocalStorageSites * 2 || total_entries_read >= arc::kMaxLocalStorageEntries * 4) {
      read->tally.limit_reached = true;
      break;
    }

    bool unsupported = false;
    std::vector<arc::LocalStorageEntry> site_entries;
    const OpenDbStatus st = OpenArcDatabase(
        data_db, "FirefoxImporter", arc::kMaxFirefoxLsDbBytes, [&](sql::Database& db) -> arc::QueryResult {
          site_entries.clear();
          unsupported = false;
          int ver = 0;
          if (!ReadUserVersion(db, ver)) return {false, 0, 0};
          if (!arc::IsFirefoxLsSchemaVersionSupported(ver)) {
            unsupported = true;
            return {true, 0, 0};
          }
          sql::Statement s(db.GetUniqueStatement(base::cstring_view(arc::kFirefoxLocalStorageSql)));
          if (!s.is_valid()) return {false, 0, 0};
          size_t n = 0;
          while (s.Step()) {
            ++n;
            arc::LocalStorageEntry entry;
            if (arc::DecodeFirefoxLsEntry(s.ColumnString(0), s.ColumnInt(2), s.ColumnInt(3),
                                          s.ColumnBlobAsString(4), entry)) {
              site_entries.push_back(std::move(entry));
            } else {
              ++read->tally.entries_invalid;
            }
            if (total_entries_read + n >= arc::kMaxLocalStorageEntries * 4) return {true, n, 0};
          }
          return {s.Succeeded(), n, 0};
        });
    if (st == OpenDbStatus::kPermissionDenied) {
      any_permission_denied = true;
      continue;
    }
    if (unsupported) {
      any_unsupported = true;
      continue;
    }
    if (st != OpenDbStatus::kOk) continue;
    any_db_opened = true;
    total_entries_read += site_entries.size();
    if (!site_entries.empty()) {
      auto& dst = raw[parsed.origin];
      dst.insert(dst.end(), std::make_move_iterator(site_entries.begin()),
                 std::make_move_iterator(site_entries.end()));
    }
  }

  if (!any_db_opened) {
    if (any_permission_denied) {
      read->db_status = arc::LocalStorageDbStatus::kPermissionDenied;
      return read;
    }
    if (any_unsupported) {
      read->db_status = arc::LocalStorageDbStatus::kUnsupportedVersion;
      return read;
    }
  }

  read->db_status = arc::LocalStorageDbStatus::kOk;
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

namespace {

OpenDbStatus ProbeFirefoxJsonFile(const base::FilePath& path, size_t max_bytes) {
  if (base::IsLink(path) || base::IsLink(path.DirName())) return OpenDbStatus::kError;
  base::File f(path, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!f.IsValid()) {
    if (f.error_details() == base::File::FILE_ERROR_NOT_FOUND) return OpenDbStatus::kMissing;
    if (f.error_details() == base::File::FILE_ERROR_ACCESS_DENIED) return OpenDbStatus::kPermissionDenied;
    return OpenDbStatus::kError;
  }
  base::File::Info info;
  if (!f.GetInfo(&info) || info.is_directory || info.size < 0 || static_cast<size_t>(info.size) > max_bytes) {
    return OpenDbStatus::kError;
  }
  return OpenDbStatus::kOk;
}

}  // namespace

FirefoxPasswordsScan CountFirefoxPasswords(const base::FilePath& root, std::string_view profile_id) {
  const base::FilePath dir = ResolveFirefoxProfileDir(root, profile_id);
  if (dir.empty()) return {};
  const base::FilePath logins_path = dir.Append(FILE_PATH_LITERAL("logins.json"));
  const OpenDbStatus st = ProbeFirefoxJsonFile(logins_path, arc::kMaxFirefoxLoginsJsonBytes);
  if (st == OpenDbStatus::kMissing) return {};
  if (st == OpenDbStatus::kPermissionDenied) return {0, false, "passwords_permission_denied"};
  if (st != OpenDbStatus::kOk) return {0, false, "passwords_read_failed"};
  const std::optional<arc::Json> json = ReadArcJson(logins_path);
  if (!json) return {0, false, "passwords_read_failed"};
  const arc::FirefoxLoginsParsed parsed = arc::ParseFirefoxLoginsJson(*json);
  if (!parsed.ok) return {0, false, "passwords_read_failed"};
  const int count = static_cast<int>(std::min<size_t>(parsed.entries.size(), arc::kMaxPasswords));
  return {count, count > 0, ""};
}

std::unique_ptr<ZanArcImport::Logins> ReadFirefoxLogins(const base::FilePath& root, std::string_view profile_id) {
  auto read = std::make_unique<ZanArcImport::Logins>();
  const base::FilePath dir = ResolveFirefoxProfileDir(root, profile_id);
  if (dir.empty()) return read;

  const base::FilePath logins_path = dir.Append(FILE_PATH_LITERAL("logins.json"));
  const OpenDbStatus json_st = ProbeFirefoxJsonFile(logins_path, arc::kMaxFirefoxLoginsJsonBytes);
  if (json_st == OpenDbStatus::kMissing) return read;
  if (json_st == OpenDbStatus::kPermissionDenied) {
    read->key = arc::KeyStatus::kPermissionDenied;
    return read;
  }
  if (json_st != OpenDbStatus::kOk) {
    read->complete = false;
    return read;
  }
  const std::optional<arc::Json> json = ReadArcJson(logins_path);
  if (!json) {
    read->complete = false;
    return read;
  }
  const arc::FirefoxLoginsParsed parsed = arc::ParseFirefoxLoginsJson(*json);
  if (!parsed.ok) {
    read->complete = false;
    return read;
  }
  if (parsed.entries.empty()) return read;

  const base::FilePath key4_path = dir.Append(FILE_PATH_LITERAL("key4.db"));
  const base::FilePath key3_path = dir.Append(FILE_PATH_LITERAL("key3.db"));
  if (!base::PathExists(key4_path) && base::PathExists(key3_path) && !base::IsLink(key3_path)) {
    read->key = arc::KeyStatus::kLegacyFormat;
    return read;
  }

  std::string global_salt, item2;
  std::vector<arc::Key4PrivateRow> priv_rows;
  const OpenDbStatus db_st =
      OpenArcDatabase(key4_path, "FirefoxImporter", arc::kMaxFirefoxKey4DbBytes, [&](sql::Database& db) -> arc::QueryResult {
        global_salt.clear();
        item2.clear();
        priv_rows.clear();
        {
          sql::Statement s(db.GetUniqueStatement(base::cstring_view(arc::kFirefoxKey4MetaSql)));
          if (!s.is_valid()) return {false, 0, 0};
          if (s.Step()) {
            global_salt = s.ColumnBlobAsString(0);
            item2 = s.ColumnBlobAsString(1);
          }
          if (!s.Succeeded()) return {false, 0, 0};
        }
        {
          sql::Statement s(db.GetUniqueStatement(base::cstring_view(arc::kFirefoxKey4PrivateSql)));
          if (!s.is_valid()) return {false, 0, 0};
          size_t n = 0;
          while (s.Step()) {
            priv_rows.push_back({s.ColumnBlobAsString(0), s.ColumnBlobAsString(1)});
            if (++n >= 64) break;
          }
          return {s.Succeeded(), n, 0};
        }
      });
  if (db_st == OpenDbStatus::kMissing) {
    read->key = arc::KeyStatus::kNotFound;
    return read;
  }
  if (db_st == OpenDbStatus::kPermissionDenied) {
    read->key = arc::KeyStatus::kPermissionDenied;
    return read;
  }
  if (db_st != OpenDbStatus::kOk) {
    read->key = arc::KeyStatus::kFailed;
    return read;
  }

  BsslCipher cipher;
  arc::FirefoxSdrKeys sdr_keys(&OPENSSL_cleanse);
  read->key = arc::UnlockFirefoxKey4(global_salt, item2, priv_rows, &OPENSSL_cleanse, cipher, sdr_keys);
  if (read->key != arc::KeyStatus::kOk) return read;

  // Decrypt usernames first so `KeepNewest` deduplicates on (realm, username, url), then decrypt passwords on demand.
  std::vector<arc::Login> rows;
  rows.reserve(parsed.entries.size());
  arc::Secret user_plain(&OPENSSL_cleanse);
  bool saw_unsupported_oid = false;
  for (const arc::FirefoxLoginEntry& e : parsed.entries) {
    std::string username;
    if (!e.enc_username.empty()) {
      const arc::FirefoxBlobStatus u_st = arc::DecryptFirefoxSdr(e.enc_username, sdr_keys, cipher, user_plain);
      if (u_st == arc::FirefoxBlobStatus::kUnsupportedOid) {
        saw_unsupported_oid = true;
        read->tally.Record(arc::Opened::kFailed);
        continue;
      }
      if (u_st != arc::FirefoxBlobStatus::kOk || !base::IsStringUTF8(user_plain.view())) {
        user_plain.Clear();
        read->tally.Record(arc::Opened::kFailed);
        continue;
      }
      username.assign(user_plain.view());
      user_plain.Clear();
    }
    arc::Login l{.url = e.hostname,
                 .realm = {},
                 .action = e.form_submit_url,
                 .user_element = e.username_field,
                 .user = std::move(username),
                 .password_element = e.password_field,
                 .blob = e.enc_password,
                 .created = e.created_us,
                 .used = e.used_us};
    if (CanonicalizeLogin(l)) rows.push_back(std::move(l));
  }

  const int64_t now = base::Time::Now().ToDeltaSinceWindowsEpoch().InMicroseconds();
  std::vector<arc::Login> kept = arc::KeepNewest(std::move(rows), now);
  arc::Secret pw_plain(&OPENSSL_cleanse);
  for (const arc::Login& l : kept) {
    const arc::FirefoxBlobStatus p_st = arc::DecryptFirefoxSdr(l.blob, sdr_keys, cipher, pw_plain);
    if (p_st == arc::FirefoxBlobStatus::kUnsupportedOid) {
      saw_unsupported_oid = true;
      read->tally.Record(arc::Opened::kFailed);
      continue;
    }
    if (p_st != arc::FirefoxBlobStatus::kOk || pw_plain.view().empty() || !base::IsStringUTF8(pw_plain.view())) {
      pw_plain.Clear();
      read->tally.Record(arc::Opened::kFailed);
      continue;
    }
    read->logins.push_back(BuildStoredCredential(l, base::UTF8ToUTF16(pw_plain.view()), now));
    pw_plain.Clear();
    read->tally.Record(arc::Opened::kOk);
  }
  if (read->tally.imported == 0 && saw_unsupported_oid) {
    read->key = arc::KeyStatus::kUnsupportedVersion;
  }
  return read;
}

ZenWorkspacesRead ReadZenWorkspaces(const base::FilePath& root,
                                    std::string_view profile_id,
                                    arc::assets::Decode decode) {
  ZenWorkspacesRead result;
  const base::FilePath dir = ResolveFirefoxProfileDir(root, profile_id);
  if (dir.empty()) return result;

  const base::FilePath session_path = dir.Append(FILE_PATH_LITERAL("zen-sessions.jsonlz4"));
  if (base::IsLink(session_path)) {
    result.error = std::string(arc::ZenSessionsErrorCode(arc::ZenSessionsStatus::kReadFailed));
    return result;
  }

  base::File file(session_path, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!file.IsValid()) {
    const base::File::Error err = file.error_details();
    if (err == base::File::FILE_ERROR_ACCESS_DENIED) {
      result.error = std::string(arc::ZenSessionsErrorCode(arc::ZenSessionsStatus::kPermissionDenied));
      return result;
    }
    if (err == base::File::FILE_ERROR_NOT_FOUND) {
      // Detect older Zen formats (`zen-workspaces.json` or `places.sqlite` `zen_workspaces`/`zen_pins` tables)
      // and report honestly as unrecognized format rather than silently returning 0.
      const base::FilePath legacy_json = dir.Append(FILE_PATH_LITERAL("zen-workspaces.json"));
      if (!base::IsLink(legacy_json) && base::PathExists(legacy_json)) {
        result.error = std::string(arc::ZenSessionsErrorCode(arc::ZenSessionsStatus::kUnsupportedFormat));
        return result;
      }
      bool has_legacy_tables = false;
      const base::FilePath places = dir.Append(FILE_PATH_LITERAL("places.sqlite"));
      OpenArcDatabase(places, "FirefoxImporter", arc::kMaxPlacesBytes, [&](sql::Database& db) -> arc::QueryResult {
        sql::Statement s(db.GetUniqueStatement(base::cstring_view(arc::kZenLegacyTablesSql)));
        if (!s.is_valid()) return {false, 0, 0};
        has_legacy_tables = s.Step();
        return {s.Succeeded() || has_legacy_tables, has_legacy_tables ? 1u : 0u, 0};
      });
      if (has_legacy_tables) {
        result.error = std::string(arc::ZenSessionsErrorCode(arc::ZenSessionsStatus::kUnsupportedFormat));
      }
      return result;
    }
    result.error = std::string(arc::ZenSessionsErrorCode(arc::ZenSessionsStatus::kReadFailed));
    return result;
  }

  base::File::Info info;
  if (!file.GetInfo(&info) || info.is_directory || info.size < 0 ||
      static_cast<size_t>(info.size) > arc::kMaxZenSessionCompressedBytes) {
    result.error = std::string(arc::ZenSessionsErrorCode(arc::ZenSessionsStatus::kReadFailed));
    return result;
  }
  std::string compressed(static_cast<size_t>(info.size), '\0');
  if (info.size > 0 && !file.ReadAtCurrentPosAndCheck(base::as_writable_byte_span(compressed))) {
    result.error = std::string(arc::ZenSessionsErrorCode(arc::ZenSessionsStatus::kReadFailed));
    return result;
  }

  std::string decompressed;
  if (!arc::DecompressMozLz4(compressed, decompressed) || !base::IsStringUTF8(decompressed)) {
    result.error = std::string(arc::ZenSessionsErrorCode(arc::ZenSessionsStatus::kUnsupportedFormat));
    return result;
  }
  const std::optional<arc::Json> parsed = decode(decompressed);
  if (!parsed || !arc::ParseZenSessions(*parsed, result.plan, result.icons)) {
    result.plan = arc::Plan{};
    result.icons.clear();
    result.error = std::string(arc::ZenSessionsErrorCode(arc::ZenSessionsStatus::kUnsupportedFormat));
    return result;
  }
  return result;
}

}  // namespace zan
