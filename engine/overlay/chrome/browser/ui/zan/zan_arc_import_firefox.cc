#include "chrome/browser/ui/zan/zan_arc_import_firefox.h"

#include <algorithm>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/files/file_util.h"
#include "chrome/browser/ui/zan/zan_arc_import_extra.h"
#include "sql/database.h"
#include "sql/statement.h"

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
  const base::FilePath places = dir.Append(FILE_PATH_LITERAL("places.sqlite"));
  return !base::IsLink(places) && base::PathExists(places);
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

}  // namespace zan
