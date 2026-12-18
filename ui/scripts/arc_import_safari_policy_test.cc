// Offline tests of Safari import policy: `Bookmarks.plist` neutral tree parsing (BookmarksBar,
// BookmarksMenu, com.apple.ReadingList, nested folder hierarchy & order, Proxy & ShouldOmitFromUI
// filtering, http(s)-only URL filtering, deduplication), `History.db` Core Data (2001-01-01) timestamp
// conversion & 90-day window bounds, honest reason codes, Full Disk Access gating, and synthetic
// binary `Bookmarks.plist` + `History.db` fixtures under `ui/scripts/fixtures/safari_test/`.
//
// NOTE: The fixtures under `fixtures/safari_test/` are SYNTHETIC (generated via Python `plistlib`
// FMT_BINARY verified with `plutil -lint`, and `sqlite3`), NOT captured from real Safari user data.
// Formats follow:
// - Chromium M160 `chrome/utility/importer/safari_importer.mm:33-130`
// - Mozilla `browser/components/migration/SafariProfileMigrator.sys.mjs:18-19, 140-185, 281-310, 433-450`
#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_safari_policy.h"

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <fstream>
#include <sqlite3.h>
#endif

using namespace zan::arc;

namespace {

Json Str(std::string s) {
  Json j;
  j.type = Json::Type::kString;
  j.string = std::move(s);
  return j;
}

Json Bool(bool b) {
  Json j;
  j.type = Json::Type::kBool;
  j.boolean = b;
  return j;
}

Json List(std::initializer_list<Json> items) {
  Json j;
  j.type = Json::Type::kList;
  for (const Json& it : items) j.items.push_back(it);
  return j;
}

Json Dict(std::initializer_list<std::pair<std::string, Json>> pairs) {
  Json j;
  j.type = Json::Type::kDict;
  for (const auto& [k, v] : pairs) {
    j.keys.push_back(k);
    j.items.push_back(v);
  }
  return j;
}

void TestBookmarkTreeParsing() {
  const Json root = Dict({
      {"WebBookmarkFileVersion", Str("1")},
      {"WebBookmarkType", Str("WebBookmarkTypeList")},
      {"Children",
       List({
           Dict({{"WebBookmarkType", Str("WebBookmarkTypeProxy")}, {"Title", Str("History")}}),
           Dict({
               {"WebBookmarkType", Str("WebBookmarkTypeList")},
               {"Title", Str("BookmarksBar")},
               {"Children",
                List({
                    Dict({{"WebBookmarkType", Str("WebBookmarkTypeLeaf")},
                          {"URLString", Str("https://first.example/")},
                          {"URIDictionary", Dict({{"title", Str("First")}})}}),
                    Dict({{"WebBookmarkType", Str("WebBookmarkTypeLeaf")},
                          {"URLString", Str("javascript:alert(1)")},
                          {"URIDictionary", Dict({{"title", Str("JS")}})}}),
                    Dict({
                        {"WebBookmarkType", Str("WebBookmarkTypeList")},
                        {"Title", Str("Dev")},
                        {"Children",
                         List({
                             Dict({{"WebBookmarkType", Str("WebBookmarkTypeLeaf")},
                                   {"URLString", Str("https://docs.example/")},
                                   {"URIDictionary", Dict({{"title", Str("Docs")}})}}),
                         })},
                    }),
                })},
           }),
           Dict({
               {"WebBookmarkType", Str("WebBookmarkTypeList")},
               {"Title", Str("BookmarksMenu")},
               {"Children",
                List({
                    Dict({{"WebBookmarkType", Str("WebBookmarkTypeLeaf")},
                          {"URLString", Str("https://menu.example/")},
                          {"URIDictionary", Dict({{"title", Str("Menu")}})}}),
                    Dict({{"WebBookmarkType", Str("WebBookmarkTypeLeaf")},
                          {"URLString", Str("https://first.example/")},
                          {"URIDictionary", Dict({{"title", Str("Dup")}})}}),
                })},
           }),
           Dict({
               {"WebBookmarkType", Str("WebBookmarkTypeList")},
               {"Title", Str("com.apple.ReadingList")},
               {"ShouldOmitFromUI", Bool(true)},
               {"Children",
                List({
                    Dict({{"WebBookmarkType", Str("WebBookmarkTypeLeaf")},
                          {"URLString", Str("https://read.example/a")},
                          {"URIDictionary", Dict({{"title", Str("Article")}})}}),
                })},
           }),
           Dict({
               {"WebBookmarkType", Str("WebBookmarkTypeList")},
               {"Title", Str("Omitted")},
               {"ShouldOmitFromUI", Bool(true)},
               {"Children",
                List({
                    Dict({{"WebBookmarkType", Str("WebBookmarkTypeLeaf")},
                          {"URLString", Str("https://hidden.example/")},
                          {"URIDictionary", Dict({{"title", Str("Hidden")}})}}),
                })},
           }),
           Dict({{"WebBookmarkType", Str("WebBookmarkTypeLeaf")},
                 {"URLString", Str("https://loose.example/")}}),
       })},
  });

  std::set<std::string> seen;
  std::vector<Bookmark> out;
  AddSafariBookmarks(root, seen, out);

  assert(out.size() == 5);
  assert(out[0].title == "First" && out[0].url == "https://first.example/" &&
         out[0].path == std::vector<std::string>({"Bookmarks Bar"}));
  assert(out[1].title == "Docs" && out[1].url == "https://docs.example/" &&
         out[1].path == std::vector<std::string>({"Bookmarks Bar", "Dev"}));
  assert(out[2].title == "Menu" && out[2].url == "https://menu.example/" &&
         out[2].path == std::vector<std::string>({"Bookmarks Menu"}));
  assert(out[3].title == "Article" && out[3].url == "https://read.example/a" &&
         out[3].path == std::vector<std::string>({"Reading List"}));
  assert(out[4].title == "https://loose.example/" && out[4].url == "https://loose.example/" && out[4].path.empty());
}

void TestHistoryTimeAndStatusPolicy() {
  // 2026-12-18T00:00:00Z in Core Data seconds since 2001-01-01T00:00:00Z.
  const double now_cocoa = 819244800.0;
  const int64_t now_chromium_us = SafariTimeToChromiumUs(now_cocoa);
  const int64_t expected_unix_us = 1'797'552'000'000'000LL;
  assert(now_chromium_us == expected_unix_us + kUnixEpochUs);
  assert(std::abs(ChromiumUsToSafariSinceSec(now_chromium_us) - now_cocoa) < 1e-3);

  assert(SafariTimeToChromiumUs(-1.0) == 0);
  assert(SafariTimeToChromiumUs(std::numeric_limits<double>::quiet_NaN()) == 0);
  assert(SafariTimeToChromiumUs(std::numeric_limits<double>::infinity()) == 0);
  assert(SafariTimeToChromiumUs(4.0e9) == 0);

  const auto ok_visit = TakeSafariVisit("https://ok.example/", "OK", 4, now_cocoa - 3600.0, now_chromium_us);
  assert(ok_visit.has_value() && ok_visit->url == "https://ok.example/" && ok_visit->visits == 4 &&
         ok_visit->typed == 0 && ok_visit->title == "OK");

  assert(!TakeSafariVisit("https://old.example/", "Old", 1, now_cocoa - 91.0 * 86400.0, now_chromium_us).has_value());
  assert(!TakeSafariVisit("https://future.example/", "Future", 1, now_cocoa + 2.0 * 86400.0, now_chromium_us)
              .has_value());
  assert(!TakeSafariVisit("file:///Users/lin/a.html", "Local", 1, now_cocoa - 60.0, now_chromium_us).has_value());

  assert(SafariErrorCode(SafariReadStatus::kOk, false).empty());
  assert(SafariErrorCode(SafariReadStatus::kMissing, true).empty());
  assert(SafariErrorCode(SafariReadStatus::kPermissionDenied, false) == "bookmarks_permission_denied");
  assert(SafariErrorCode(SafariReadStatus::kPermissionDenied, true) == "history_permission_denied");
  assert(SafariErrorCode(SafariReadStatus::kReadFailed, false) == "bookmarks_read_failed");
  assert(SafariErrorCode(SafariReadStatus::kReadFailed, true) == "history_read_failed");

  assert(SafariNeedsFullDiskAccess(true, true, 0, 0));
  assert(SafariNeedsFullDiskAccess(true, false, 0, 0));
  assert(SafariNeedsFullDiskAccess(false, true, 0, 0));
  assert(!SafariNeedsFullDiskAccess(true, false, 0, 5));
  assert(!SafariNeedsFullDiskAccess(false, true, 3, 0));
  assert(!SafariNeedsFullDiskAccess(false, false, 0, 0));

  assert(std::string_view(kMacFullDiskAccessUrlPrimary).find("Privacy_AllFiles") != std::string_view::npos);
  assert(std::string_view(kMacFullDiskAccessUrlFallback).find("Privacy_AllFiles") != std::string_view::npos);
}

#if defined(__APPLE__)
std::string FixturePath(std::string_view rel) {
  std::string base(__FILE__);
  const size_t slash = base.find_last_of("/\\");
  const std::string dir = slash == std::string::npos ? "" : base.substr(0, slash + 1);
  return dir + "fixtures/" + std::string(rel);
}

std::string CFStringToUtf8(CFStringRef s) {
  if (!s) return "";
  const CFIndex len = CFStringGetLength(s);
  const CFIndex max_size = CFStringGetMaximumSizeForEncoding(len, kCFStringEncodingUTF8) + 1;
  std::string buf(static_cast<size_t>(max_size), '\0');
  if (!CFStringGetCString(s, buf.data(), max_size, kCFStringEncodingUTF8)) return "";
  buf.resize(std::char_traits<char>::length(buf.c_str()));
  return buf;
}

bool CFPropertyListToJson(CFTypeRef obj, Json& out, size_t depth, size_t& budget) {
  if (!obj || depth > kMaxJsonDepth || budget == 0) return false;
  --budget;
  const CFTypeID tid = CFGetTypeID(obj);
  if (tid == CFDictionaryGetTypeID()) {
    CFDictionaryRef dict = static_cast<CFDictionaryRef>(obj);
    const CFIndex count = CFDictionaryGetCount(dict);
    std::vector<const void*> keys(static_cast<size_t>(count));
    std::vector<const void*> vals(static_cast<size_t>(count));
    CFDictionaryGetKeysAndValues(dict, keys.data(), vals.data());
    out.type = Json::Type::kDict;
    for (CFIndex i = 0; i < count; ++i) {
      if (!keys[static_cast<size_t>(i)] || CFGetTypeID(keys[static_cast<size_t>(i)]) != CFStringGetTypeID()) continue;
      out.keys.push_back(CFStringToUtf8(static_cast<CFStringRef>(keys[static_cast<size_t>(i)])));
      if (!CFPropertyListToJson(vals[static_cast<size_t>(i)], out.items.emplace_back(), depth + 1, budget)) {
        return false;
      }
    }
    return true;
  }
  if (tid == CFArrayGetTypeID()) {
    CFArrayRef arr = static_cast<CFArrayRef>(obj);
    const CFIndex count = CFArrayGetCount(arr);
    out.type = Json::Type::kList;
    for (CFIndex i = 0; i < count; ++i) {
      if (!CFPropertyListToJson(CFArrayGetValueAtIndex(arr, i), out.items.emplace_back(), depth + 1, budget)) {
        return false;
      }
    }
    return true;
  }
  if (tid == CFStringGetTypeID()) {
    out.type = Json::Type::kString;
    out.string = CFStringToUtf8(static_cast<CFStringRef>(obj));
    return true;
  }
  if (tid == CFBooleanGetTypeID()) {
    out.type = Json::Type::kBool;
    out.boolean = CFBooleanGetValue(static_cast<CFBooleanRef>(obj));
    return true;
  }
  if (tid == CFNumberGetTypeID()) {
    out.type = Json::Type::kNumber;
    double v = 0.0;
    CFNumberGetValue(static_cast<CFNumberRef>(obj), kCFNumberDoubleType, &v);
    out.number = v;
    return true;
  }
  out.type = Json::Type::kNull;
  return true;
}

void TestSyntheticFixturesOnMac() {
  // 1. Binary `Bookmarks.plist` parsed via Apple CoreFoundation API.
  const std::string plist_path = FixturePath("safari_test/Bookmarks.plist");
  std::ifstream in(plist_path, std::ios::binary);
  assert(in.is_open());
  const std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  assert(raw.size() >= 8 && raw.starts_with("bplist00"));

  CFDataRef data = CFDataCreateWithBytesNoCopy(
      kCFAllocatorDefault, reinterpret_cast<const UInt8*>(raw.data()), static_cast<CFIndex>(raw.size()),
      kCFAllocatorNull);
  assert(data != nullptr);
  CFErrorRef err = nullptr;
  CFPropertyListRef plist =
      CFPropertyListCreateWithData(kCFAllocatorDefault, data, kCFPropertyListImmutable, nullptr, &err);
  assert(plist != nullptr && err == nullptr);

  Json root;
  size_t budget = kMaxJsonNodes;
  assert(CFPropertyListToJson(plist, root, 0, budget));
  CFRelease(plist);
  CFRelease(data);

  std::set<std::string> seen;
  std::vector<Bookmark> marks;
  AddSafariBookmarks(root, seen, marks);
  assert(marks.size() == 4);
  assert(marks[0].title == "Bar One" && marks[0].url == "https://bar-one.example/" &&
         marks[0].path == std::vector<std::string>({"Bookmarks Bar"}));
  assert(marks[1].title == "Work Docs" && marks[1].url == "https://work.example/docs" &&
         marks[1].path == std::vector<std::string>({"Bookmarks Bar", "Work"}));
  assert(marks[2].title == "Menu Guide" && marks[2].url == "https://menu.example/guide" &&
         marks[2].path == std::vector<std::string>({"Bookmarks Menu"}));
  assert(marks[3].title == "Saved Article" && marks[3].url == "https://read.example/article" &&
         marks[3].path == std::vector<std::string>({"Reading List"}));

  // 2. Synthetic `History.db` queried via shared production SQL constants.
  const std::string db_path = FixturePath("safari_test/History.db");
  sqlite3* db = nullptr;
  assert(sqlite3_open_v2(db_path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK);

  const int64_t fixture_now_chromium_us = SafariTimeToChromiumUs(819244800.0);
  const double since_cocoa = ChromiumUsToSafariSinceSec(fixture_now_chromium_us - kHistoryDays * kDayUs);

  sqlite3_stmt* st = nullptr;
  assert(sqlite3_prepare_v2(db, kSafariHistoryCountSql, -1, &st, nullptr) == SQLITE_OK);
  assert(sqlite3_bind_double(st, 1, since_cocoa) == SQLITE_OK);
  assert(sqlite3_step(st) == SQLITE_ROW && sqlite3_column_int64(st, 0) == 3);
  sqlite3_finalize(st);

  assert(sqlite3_prepare_v2(db, kSafariHistorySql, -1, &st, nullptr) == SQLITE_OK);
  assert(sqlite3_bind_double(st, 1, since_cocoa) == SQLITE_OK);
  std::vector<Visit> visits;
  size_t sql_rows = 0;
  while (sqlite3_step(st) == SQLITE_ROW) {
    ++sql_rows;
    auto col_str = [&](int idx) -> std::string {
      const unsigned char* s = sqlite3_column_text(st, idx);
      return s ? std::string(reinterpret_cast<const char*>(s)) : std::string();
    };
    const std::string raw_url = col_str(0);
    assert(raw_url != "file:///Users/lin/local.html");
    if (auto v = TakeSafariVisit(raw_url, col_str(1), sqlite3_column_int64(st, 2),
                                 sqlite3_column_double(st, 3), fixture_now_chromium_us)) {
      visits.push_back(std::move(*v));
    }
  }
  sqlite3_finalize(st);
  sqlite3_close(db);

  assert(sql_rows == 3);
  assert(visits.size() == 3);
  assert(visits[0].url == "https://gamma.example/page" && visits[0].title == "Gamma Page" && visits[0].visits == 3);
  assert(visits[1].url == "https://beta.example/page" && visits[1].title == "Beta Page" && visits[1].visits == 2);
  assert(visits[2].url == "https://alpha.example/page" && visits[2].title == "Alpha Page" && visits[2].visits == 1);
}
#endif

}  // namespace

int main() {
  TestBookmarkTreeParsing();
  TestHistoryTimeAndStatusPolicy();
#if defined(__APPLE__)
  TestSyntheticFixturesOnMac();
#endif
  std::cout << "arc_import_safari_policy_test: ok\n";
  return 0;
}
