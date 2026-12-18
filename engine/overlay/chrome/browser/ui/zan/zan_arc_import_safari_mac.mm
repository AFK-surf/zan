#include "chrome/browser/ui/zan/zan_arc_import_safari.h"

#import <Cocoa/Cocoa.h>
#include <CoreFoundation/CoreFoundation.h>

#include <algorithm>
#include <cstdint>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "base/files/file.h"
#include "base/files/file_util.h"
#include "base/strings/cstring_view.h"
#include "base/strings/sys_string_conversions.h"
#include "chrome/browser/ui/zan/zan_arc_import_extra.h"
#include "chrome/browser/ui/zan/zan_arc_import_safari_policy.h"
#include "sql/database.h"
#include "sql/statement.h"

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
