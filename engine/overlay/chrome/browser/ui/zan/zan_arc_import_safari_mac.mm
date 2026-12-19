#include "chrome/browser/ui/zan/zan_arc_import_safari.h"

#import <Cocoa/Cocoa.h>
#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/files/file.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/strings/cstring_view.h"
#include "base/strings/sys_string_conversions.h"
#include "base/time/time.h"
#include "chrome/browser/ui/zan/zan_arc_import_extra.h"
#include "chrome/browser/ui/zan/zan_arc_import_safari_policy.h"
#include "sql/database.h"
#include "sql/statement.h"
#include "third_party/blink/public/common/storage_key/storage_key.h"

namespace zan {

namespace {

bool PlistToJson(id obj, arc::Json& out, size_t depth, size_t& budget) {
  if (depth > arc::kMaxJsonDepth || budget == 0) return false;
  --budget;
  if ([obj isKindOfClass:[NSDictionary class]]) {
    NSDictionary* dict = static_cast<NSDictionary*>(obj);
    out.type = arc::Json::Type::kDict;
    for (id raw_key in dict) {
      if (![raw_key isKindOfClass:[NSString class]]) continue;
      id val = dict[raw_key];
      out.keys.push_back(base::SysNSStringToUTF8(static_cast<NSString*>(raw_key)));
      if (!PlistToJson(val, out.items.emplace_back(), depth + 1, budget)) return false;
    }
    return true;
  }
  if ([obj isKindOfClass:[NSArray class]]) {
    NSArray* arr = static_cast<NSArray*>(obj);
    out.type = arc::Json::Type::kList;
    for (id item in arr) {
      if (!PlistToJson(item, out.items.emplace_back(), depth + 1, budget)) return false;
    }
    return true;
  }
  if ([obj isKindOfClass:[NSString class]]) {
    out.type = arc::Json::Type::kString;
    out.string = base::SysNSStringToUTF8(static_cast<NSString*>(obj));
    return true;
  }
  if ([obj isKindOfClass:[NSNumber class]]) {
    NSNumber* num = static_cast<NSNumber*>(obj);
    if (CFGetTypeID((__bridge CFTypeRef)num) == CFBooleanGetTypeID()) {
      out.type = arc::Json::Type::kBool;
      out.boolean = [num boolValue];
    } else {
      out.type = arc::Json::Type::kNumber;
      out.number = [num doubleValue];
    }
    return true;
  }
  out.type = arc::Json::Type::kNull;
  return true;
}

arc::SafariReadStatus MapOpenStatus(OpenDbStatus st) {
  switch (st) {
    case OpenDbStatus::kOk:
      return arc::SafariReadStatus::kOk;
    case OpenDbStatus::kMissing:
      return arc::SafariReadStatus::kMissing;
    case OpenDbStatus::kPermissionDenied:
      return arc::SafariReadStatus::kPermissionDenied;
    case OpenDbStatus::kError:
      return arc::SafariReadStatus::kReadFailed;
  }
  return arc::SafariReadStatus::kReadFailed;
}

int64_t SafariNowChromiumUs() {
  return base::Time::Now().ToDeltaSinceWindowsEpoch().InMicroseconds();
}

base::FilePath SafariContainerLibraryDir(const base::FilePath& safari_root) {
  return safari_root.DirName()
      .Append(FILE_PATH_LITERAL("Containers"))
      .Append(FILE_PATH_LITERAL("com.apple.Safari"))
      .Append(FILE_PATH_LITERAL("Data"))
      .Append(FILE_PATH_LITERAL("Library"));
}

bool HasSymlinkAncestor(const base::FilePath& path, int levels) {
  base::FilePath cur = path;
  for (int i = 0; i < levels && !cur.empty(); ++i) {
    if (base::IsLink(cur)) return true;
    cur = cur.DirName();
  }
  return false;
}

OpenDbStatus ReadSmallRegularFile(const base::FilePath& path, int symlink_levels, size_t max_bytes, std::string& out) {
  out.clear();
  if (path.empty() || HasSymlinkAncestor(path, symlink_levels)) return OpenDbStatus::kError;
  base::File f(path, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!f.IsValid()) {
    const base::File::Error err = f.error_details();
    if (err == base::File::FILE_ERROR_NOT_FOUND) return OpenDbStatus::kMissing;
    if (err == base::File::FILE_ERROR_ACCESS_DENIED) return OpenDbStatus::kPermissionDenied;
    return OpenDbStatus::kError;
  }
  base::File::Info info;
  if (!f.GetInfo(&info) || info.is_directory || info.size < 0 || static_cast<size_t>(info.size) > max_bytes) {
    return OpenDbStatus::kError;
  }
  f.Close();
  if (!base::ReadFileToStringWithMaxSize(path, &out, max_bytes)) return OpenDbStatus::kError;
  return OpenDbStatus::kOk;
}

// Reads Safari's `Cookies.binarycookies`: modern sandboxed container path first; only falls back to
// `~/Library/Cookies/Cookies.binarycookies` when the container path is missing (never across EPERM/EACCES).
OpenDbStatus ReadSafariCookiesFile(const base::FilePath& root, std::string& raw_out) {
  raw_out.clear();
  if (root.empty() || base::IsLink(root)) return OpenDbStatus::kMissing;
  const base::FilePath container_path =
      SafariContainerLibraryDir(root).Append(FILE_PATH_LITERAL("Cookies")).Append(FILE_PATH_LITERAL("Cookies.binarycookies"));
  const OpenDbStatus st = ReadSmallRegularFile(container_path, /*symlink_levels=*/6, arc::kMaxCookieDbBytes, raw_out);
  if (st != OpenDbStatus::kMissing) return st;
  const base::FilePath legacy_path =
      root.DirName().Append(FILE_PATH_LITERAL("Cookies")).Append(FILE_PATH_LITERAL("Cookies.binarycookies"));
  return ReadSmallRegularFile(legacy_path, /*symlink_levels=*/2, arc::kMaxCookieDbBytes, raw_out);
}

base::FilePath SafariWebsiteDataDefaultDir(const base::FilePath& root) {
  return SafariContainerLibraryDir(root)
      .Append(FILE_PATH_LITERAL("WebKit"))
      .Append(FILE_PATH_LITERAL("WebsiteData"))
      .Append(FILE_PATH_LITERAL("Default"));
}

OpenDbStatus ProbeDirReadable(const base::FilePath& dir, int symlink_levels) {
  if (dir.empty() || HasSymlinkAncestor(dir, symlink_levels)) return OpenDbStatus::kError;
  base::File probe(dir, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!probe.IsValid()) {
    const base::File::Error err = probe.error_details();
    if (err == base::File::FILE_ERROR_NOT_FOUND) return OpenDbStatus::kMissing;
    if (err == base::File::FILE_ERROR_ACCESS_DENIED) return OpenDbStatus::kPermissionDenied;
  }
  return base::DirectoryExists(dir) ? OpenDbStatus::kOk : OpenDbStatus::kMissing;
}

}  // namespace

bool SafariDirExists(const base::FilePath& root) {
  if (root.empty() || base::IsLink(root)) return false;
  if (base::DirectoryExists(root)) return true;
  base::File probe(root, base::File::FLAG_OPEN | base::File::FLAG_READ);
  return !probe.IsValid() && probe.error_details() == base::File::FILE_ERROR_ACCESS_DENIED;
}

SafariBookmarksRead ReadSafariBookmarks(const base::FilePath& root) {
  SafariBookmarksRead result;
  if (root.empty() || base::IsLink(root)) return result;
  const base::FilePath plist_path = root.Append(FILE_PATH_LITERAL("Bookmarks.plist"));
  if (base::IsLink(plist_path)) {
    result.error = std::string(arc::SafariErrorCode(arc::SafariReadStatus::kReadFailed, /*for_history=*/false));
    return result;
  }

  base::File probe(plist_path, base::File::FLAG_OPEN | base::File::FLAG_READ);
  if (!probe.IsValid()) {
    const base::File::Error err = probe.error_details();
    if (err == base::File::FILE_ERROR_NOT_FOUND) return result;
    if (err == base::File::FILE_ERROR_ACCESS_DENIED) {
      result.permission_denied = true;
      result.error =
          std::string(arc::SafariErrorCode(arc::SafariReadStatus::kPermissionDenied, /*for_history=*/false));
      return result;
    }
    result.error = std::string(arc::SafariErrorCode(arc::SafariReadStatus::kReadFailed, /*for_history=*/false));
    return result;
  }
  base::File::Info info;
  if (!probe.GetInfo(&info) || info.is_directory || info.size < 0 ||
      static_cast<size_t>(info.size) > arc::kMaxSafariBookmarksBytes) {
    result.error = std::string(arc::SafariErrorCode(arc::SafariReadStatus::kReadFailed, /*for_history=*/false));
    return result;
  }
  probe.Close();

  std::string raw;
  if (!base::ReadFileToStringWithMaxSize(plist_path, &raw, arc::kMaxSafariBookmarksBytes)) {
    result.error = std::string(arc::SafariErrorCode(arc::SafariReadStatus::kReadFailed, /*for_history=*/false));
    return result;
  }

  @autoreleasepool {
    NSData* data = [NSData dataWithBytesNoCopy:const_cast<char*>(raw.data()) length:raw.size() freeWhenDone:NO];
    NSError* ns_error = nil;
    id plist = [NSPropertyListSerialization propertyListWithData:data
                                                         options:NSPropertyListImmutable
                                                          format:nil
                                                           error:&ns_error];
    arc::Json root_json;
    size_t budget = arc::kMaxJsonNodes;
    if (!plist || ns_error != nil || !PlistToJson(plist, root_json, 0, budget)) {
      result.error = std::string(arc::SafariErrorCode(arc::SafariReadStatus::kReadFailed, /*for_history=*/false));
      return result;
    }
    std::set<std::string> seen;
    arc::AddSafariBookmarks(root_json, seen, result.bookmarks);
  }
  return result;
}

SafariHistoryScan CountSafariHistory(const base::FilePath& root, int64_t now_chromium_us) {
  SafariHistoryScan scan;
  if (root.empty() || base::IsLink(root)) return scan;
  const base::FilePath db_path = root.Append(FILE_PATH_LITERAL("History.db"));
  const double since_cocoa = arc::ChromiumUsToSafariSinceSec(now_chromium_us - arc::kHistoryDays * arc::kDayUs);
  int64_t count = 0;
  const OpenDbStatus st = OpenArcDatabase(
      db_path, "History", arc::kMaxSafariHistoryBytes, [&](sql::Database& db) -> arc::QueryResult {
        count = 0;
        sql::Statement s(db.GetUniqueStatement(base::cstring_view(arc::kSafariHistoryCountSql)));
        if (!s.is_valid()) return {false, 0, 0};
        s.BindDouble(0, since_cocoa);
        if (!s.Step()) return {s.Succeeded(), 0, 0};
        count = std::max<int64_t>(s.ColumnInt64(0), 0);
        return {true, 1, 0};
      });
  const arc::SafariReadStatus status = MapOpenStatus(st);
  if (status != arc::SafariReadStatus::kOk) {
    scan.permission_denied = (status == arc::SafariReadStatus::kPermissionDenied);
    scan.error = std::string(arc::SafariErrorCode(status, /*for_history=*/true));
    return scan;
  }
  scan.count = static_cast<int>(std::min<int64_t>(count, arc::kMaxHistory));
  return scan;
}

std::string ReadSafariHistory(const base::FilePath& root,
                              int64_t now_chromium_us,
                              std::vector<arc::Visit>& out) {
  if (root.empty() || base::IsLink(root)) return "";
  const base::FilePath db_path = root.Append(FILE_PATH_LITERAL("History.db"));
  const double since_cocoa = arc::ChromiumUsToSafariSinceSec(now_chromium_us - arc::kHistoryDays * arc::kDayUs);
  const OpenDbStatus st = OpenArcDatabase(
      db_path, "History", arc::kMaxSafariHistoryBytes, [&](sql::Database& db) -> arc::QueryResult {
        out.clear();
        sql::Statement s(db.GetUniqueStatement(base::cstring_view(arc::kSafariHistorySql)));
        if (!s.is_valid()) return {false, 0, 0};
        s.BindDouble(0, since_cocoa);
        size_t rows = 0;
        while (s.Step()) {
          ++rows;
          if (auto v = arc::TakeSafariVisit(s.ColumnString(0), s.ColumnString(1), s.ColumnInt64(2),
                                            s.ColumnDouble(3), now_chromium_us)) {
            out.push_back(std::move(*v));
          }
          if (out.size() >= arc::kMaxHistory || rows >= arc::kMaxHistoryRowsRead) break;
        }
        return {s.Succeeded(), rows, 0};
      });
  return std::string(arc::SafariErrorCode(MapOpenStatus(st), /*for_history=*/true));
}

CookieScanSummary CountSafariCookies(const base::FilePath& root, int64_t now_chromium_us) {
  std::string raw;
  const OpenDbStatus st = ReadSafariCookiesFile(root, raw);
  if (st == OpenDbStatus::kMissing) return {0, ""};
  if (st == OpenDbStatus::kPermissionDenied) return {0, "cookies_permission_denied"};
  if (st != OpenDbStatus::kOk) return {0, "cookies_read_failed"};
  const arc::SafariBinaryCookiesParseResult parsed = arc::ParseSafariBinaryCookies(raw);
  if (!parsed.ok) return {0, "cookies_read_failed"};
  return {arc::CountSafariNonExpiredCookies(parsed.records, now_chromium_us), ""};
}

std::unique_ptr<ZanArcImport::CookiesRead> ReadSafariCookies(const base::FilePath& root) {
  auto read = std::make_unique<ZanArcImport::CookiesRead>();
  std::string raw;
  const OpenDbStatus st = ReadSafariCookiesFile(root, raw);
  read->key = arc::KeyStatus::kOk;
  if (st == OpenDbStatus::kMissing) {
    read->db_status = arc::CookieDbStatus::kMissing;
    return read;
  }
  if (st == OpenDbStatus::kPermissionDenied) {
    read->db_status = arc::CookieDbStatus::kPermissionDenied;
    return read;
  }
  if (st != OpenDbStatus::kOk) {
    read->db_status = arc::CookieDbStatus::kReadFailed;
    return read;
  }

  const arc::SafariBinaryCookiesParseResult parsed = arc::ParseSafariBinaryCookies(raw);
  if (!parsed.ok) {
    read->db_status = arc::CookieDbStatus::kReadFailed;
    return read;
  }
  read->db_status = arc::CookieDbStatus::kOk;
  read->tally.bad_rows += parsed.bad_records;

  const std::vector<arc::CookieRow> neutral =
      arc::ConvertSafariCookies(parsed.records, SafariNowChromiumUs(), read->tally);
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

LocalStorageScanSummary ProbeSafariLocalStorage(const base::FilePath& root) {
  if (root.empty() || base::IsLink(root)) return {false, ""};
  const base::FilePath default_dir = SafariWebsiteDataDefaultDir(root);
  const OpenDbStatus dir_st = ProbeDirReadable(default_dir, /*symlink_levels=*/7);
  if (dir_st == OpenDbStatus::kMissing) return {false, ""};
  if (dir_st == OpenDbStatus::kPermissionDenied) return {false, "local_storage_permission_denied"};
  if (dir_st != OpenDbStatus::kOk) return {false, "local_storage_read_failed"};

  bool found_db = false;
  bool any_denied = false;
  bool budget_reached = false;
  size_t dirs_checked = 0;
  base::FileEnumerator top_it(default_dir, /*recursive=*/false, base::FileEnumerator::DIRECTORIES,
                              base::FilePath::StringType(), base::FileEnumerator::FolderSearchPolicy::MATCH_ONLY,
                              base::FileEnumerator::ErrorPolicy::STOP_ENUMERATION);
  for (base::FilePath top_dir = top_it.Next(); !top_dir.empty() && !found_db && !budget_reached;
       top_dir = top_it.Next()) {
    if (base::IsLink(top_dir)) continue;
    base::FileEnumerator open_it(top_dir, /*recursive=*/false, base::FileEnumerator::DIRECTORIES,
                                 base::FilePath::StringType(), base::FileEnumerator::FolderSearchPolicy::MATCH_ONLY,
                                 base::FileEnumerator::ErrorPolicy::STOP_ENUMERATION);
    for (base::FilePath open_dir = open_it.Next(); !open_dir.empty(); open_dir = open_it.Next()) {
      if (base::IsLink(open_dir)) continue;
      if (++dirs_checked > arc::kSafariLsProbeDirBudget) {
        budget_reached = true;
        break;
      }
      const base::FilePath ls_dir = open_dir.Append(FILE_PATH_LITERAL("LocalStorage"));
      const base::FilePath db_path = ls_dir.Append(FILE_PATH_LITERAL("localstorage.sqlite3"));
      if (base::IsLink(ls_dir) || base::IsLink(db_path)) continue;
      base::File probe(db_path, base::File::FLAG_OPEN | base::File::FLAG_READ);
      if (probe.IsValid()) {
        found_db = true;
        break;
      }
      if (probe.error_details() == base::File::FILE_ERROR_ACCESS_DENIED) any_denied = true;
    }
    if (open_it.GetError() == base::File::FILE_ERROR_ACCESS_DENIED) any_denied = true;
  }
  if (top_it.GetError() == base::File::FILE_ERROR_ACCESS_DENIED) any_denied = true;
  const arc::LocalStorageScanDecision decision =
      arc::SummarizeSafariLocalStorageProbe(found_db, budget_reached, any_denied);
  return {decision.available, decision.error};
}

std::unique_ptr<ZanArcImport::LocalStorageReadData> ReadSafariLocalStorage(const base::FilePath& root) {
  auto read = std::make_unique<ZanArcImport::LocalStorageReadData>();
  if (root.empty() || base::IsLink(root)) {
    read->db_status = arc::LocalStorageDbStatus::kMissing;
    return read;
  }
  const base::FilePath default_dir = SafariWebsiteDataDefaultDir(root);
  const OpenDbStatus dir_st = ProbeDirReadable(default_dir, /*symlink_levels=*/7);
  if (dir_st == OpenDbStatus::kMissing) {
    read->db_status = arc::LocalStorageDbStatus::kMissing;
    return read;
  }
  if (dir_st == OpenDbStatus::kPermissionDenied) {
    read->db_status = arc::LocalStorageDbStatus::kPermissionDenied;
    return read;
  }
  if (dir_st != OpenDbStatus::kOk) {
    read->db_status = arc::LocalStorageDbStatus::kReadFailed;
    return read;
  }

  std::map<std::string, std::vector<arc::LocalStorageEntry>> raw;
  size_t total_entries_read = 0;
  size_t dirs_checked = 0;
  bool any_db_opened = false;
  bool any_permission_denied = false;

  base::FileEnumerator top_it(default_dir, /*recursive=*/false, base::FileEnumerator::DIRECTORIES,
                              base::FilePath::StringType(), base::FileEnumerator::FolderSearchPolicy::MATCH_ONLY,
                              base::FileEnumerator::ErrorPolicy::STOP_ENUMERATION);
  for (base::FilePath top_dir = top_it.Next(); !top_dir.empty(); top_dir = top_it.Next()) {
    if (base::IsLink(top_dir)) continue;
    base::FileEnumerator open_it(top_dir, /*recursive=*/false, base::FileEnumerator::DIRECTORIES,
                                 base::FilePath::StringType(), base::FileEnumerator::FolderSearchPolicy::MATCH_ONLY,
                                 base::FileEnumerator::ErrorPolicy::STOP_ENUMERATION);
    for (base::FilePath open_dir = open_it.Next(); !open_dir.empty(); open_dir = open_it.Next()) {
      if (base::IsLink(open_dir)) continue;
      const base::FilePath ls_dir = open_dir.Append(FILE_PATH_LITERAL("LocalStorage"));
      const base::FilePath db_path = ls_dir.Append(FILE_PATH_LITERAL("localstorage.sqlite3"));
      if (base::IsLink(ls_dir) || base::IsLink(db_path) || !base::PathExists(db_path)) continue;

      if (++dirs_checked > arc::kMaxLocalStorageSites * 2u || total_entries_read >= arc::kMaxLocalStorageEntries * 4u) {
        read->tally.limit_reached = true;
        break;
      }

      const base::FilePath origin_path = open_dir.Append(FILE_PATH_LITERAL("origin"));
      std::string origin_bytes;
      const OpenDbStatus origin_st =
          ReadSmallRegularFile(origin_path, /*symlink_levels=*/1, arc::kMaxSafariOriginFileBytes, origin_bytes);
      if (origin_st == OpenDbStatus::kPermissionDenied) {
        any_permission_denied = true;
        continue;
      }
      if (origin_st != OpenDbStatus::kOk) {
        ++read->tally.sites_invalid_key;
        continue;
      }

      const arc::SafariOriginParseResult parsed_origin = arc::ParseSafariOriginFile(origin_bytes);
      if (parsed_origin.kind == arc::SafariOriginKind::kThirdPartyPartition) {
        ++read->tally.sites_third_party_skipped;
        continue;
      }
      if (parsed_origin.kind == arc::SafariOriginKind::kNonHttpScheme) {
        ++read->tally.sites_skipped_scheme;
        continue;
      }
      if (parsed_origin.kind != arc::SafariOriginKind::kOk) {
        ++read->tally.sites_invalid_key;
        continue;
      }

      std::vector<arc::LocalStorageEntry> site_entries;
      const OpenDbStatus st = OpenArcDatabase(
          db_path, "LocalStorage", arc::kMaxSafariLsDbBytes, [&](sql::Database& db) -> arc::QueryResult {
            site_entries.clear();
            sql::Statement s(db.GetUniqueStatement(base::cstring_view(arc::kSafariLocalStorageSql)));
            if (!s.is_valid()) return {false, 0, 0};
            size_t n = 0;
            while (s.Step()) {
              ++n;
              arc::LocalStorageEntry entry;
              if (arc::DecodeSafariLsEntry(s.ColumnString(0), s.ColumnBlobAsString(1), entry)) {
                site_entries.push_back(std::move(entry));
              } else {
                ++read->tally.entries_invalid;
              }
              if (total_entries_read + n >= arc::kMaxLocalStorageEntries * 4u) return {true, n, 0};
            }
            return {s.Succeeded(), n, 0};
          });
      if (st == OpenDbStatus::kPermissionDenied) {
        any_permission_denied = true;
        continue;
      }
      if (st != OpenDbStatus::kOk) continue;
      any_db_opened = true;
      total_entries_read += site_entries.size();
      if (!site_entries.empty()) {
        auto& dst = raw[parsed_origin.origin];
        dst.insert(dst.end(), std::make_move_iterator(site_entries.begin()),
                   std::make_move_iterator(site_entries.end()));
      }
    }
    if (open_it.GetError() == base::File::FILE_ERROR_ACCESS_DENIED) any_permission_denied = true;
    if (read->tally.limit_reached) break;
  }
  if (top_it.GetError() == base::File::FILE_ERROR_ACCESS_DENIED) any_permission_denied = true;

  if (!any_db_opened && any_permission_denied) {
    read->db_status = arc::LocalStorageDbStatus::kPermissionDenied;
    return read;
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

bool OpenSafariFullDiskAccessSettings() {
  @autoreleasepool {
    NSWorkspace* ws = [NSWorkspace sharedWorkspace];
    if (!ws) return false;
    NSURL* primary = [NSURL URLWithString:@(arc::kMacFullDiskAccessUrlPrimary)];
    if (primary && [ws openURL:primary]) return true;
    NSURL* fallback = [NSURL URLWithString:@(arc::kMacFullDiskAccessUrlFallback)];
    return fallback && [ws openURL:fallback];
  }
}

}  // namespace zan
