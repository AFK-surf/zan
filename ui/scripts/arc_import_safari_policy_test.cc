// Offline tests of Safari import policy: `Bookmarks.plist` neutral tree parsing (BookmarksBar,
// BookmarksMenu, com.apple.ReadingList, nested folder hierarchy & order, Proxy & ShouldOmitFromUI
// filtering, http(s)-only URL filtering, deduplication), `History.db` Core Data (2001-01-01) timestamp
// conversion & 90-day window bounds, `Cookies.binarycookies` parsing & neutral CookieRow conversion,
// WebKit `WebsiteData/Default` `origin` file decoding & `ItemTable` UTF-16LE decoding, honest reason
// codes, Full Disk Access gating, and synthetic fixtures under `ui/scripts/fixtures/safari_test/`.
//
// NOTE: ALL fixtures under `fixtures/safari_test/` (`Bookmarks.plist`, `History.db`,
// `Cookies.binarycookies`, `WebsiteData/Default/*/origin`, `LocalStorage/localstorage.sqlite3`) are
// SYNTHETIC (generated via Python `plistlib`/`struct`/`sqlite3`), NOT captured from real Safari user data.
// Formats follow:
// - Chromium M160 `chrome/utility/importer/safari_importer.mm:33-130`
// - Mozilla `browser/components/migration/SafariProfileMigrator.sys.mjs:18-19, 140-185, 281-310, 433-450`
// - `libyal/dtformats/documentation/Safari Cookies.asciidoc`
// - WebKit `Source/WebCore/storage/StorageUtilities.cpp`, `WebCorePersistentCoders.cpp:625-670`,
//   `Source/WebKit/NetworkProcess/storage/{NetworkStorageManager,OriginStorageManager,SQLiteStorageArea}.cpp`
#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_safari_policy.h"
#include "chrome/browser/ui/zan/zan_import_sources_policy.h"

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

  // Container access guard (macOS 14+ App Data prompt prevention): only true when non-quiet and neither
  // Bookmarks nor History returned EPERM/EACCES.
  assert(SafariMayReadContainer(/*quiet=*/false, /*bm_denied=*/false, /*hist_denied=*/false));
  assert(!SafariMayReadContainer(/*quiet=*/true, /*bm_denied=*/false, /*hist_denied=*/false));
  assert(!SafariMayReadContainer(/*quiet=*/false, /*bm_denied=*/true, /*hist_denied=*/false));
  assert(!SafariMayReadContainer(/*quiet=*/false, /*bm_denied=*/false, /*hist_denied=*/true));
  assert(!SafariMayReadContainer(/*quiet=*/false, /*bm_denied=*/true, /*hist_denied=*/true));
  assert(!SafariMayReadContainer(/*quiet=*/true, /*bm_denied=*/true, /*hist_denied=*/false));
  assert(!SafariMayReadContainer(/*quiet=*/true, /*bm_denied=*/false, /*hist_denied=*/true));
  assert(!SafariMayReadContainer(/*quiet=*/true, /*bm_denied=*/true, /*hist_denied=*/true));

  assert(std::string_view(kMacFullDiskAccessUrlPrimary).find("Privacy_AllFiles") != std::string_view::npos);
  assert(std::string_view(kMacFullDiskAccessUrlFallback).find("Privacy_AllFiles") != std::string_view::npos);
}

void AppendU32Be(std::string& s, uint32_t v) {
  s.push_back(static_cast<char>((v >> 24) & 0xffu));
  s.push_back(static_cast<char>((v >> 16) & 0xffu));
  s.push_back(static_cast<char>((v >> 8) & 0xffu));
  s.push_back(static_cast<char>(v & 0xffu));
}

void AppendU32Le(std::string& s, uint32_t v) {
  s.push_back(static_cast<char>(v & 0xffu));
  s.push_back(static_cast<char>((v >> 8) & 0xffu));
  s.push_back(static_cast<char>((v >> 16) & 0xffu));
  s.push_back(static_cast<char>((v >> 24) & 0xffu));
}

void AppendU16Le(std::string& s, uint16_t v) {
  s.push_back(static_cast<char>(v & 0xffu));
  s.push_back(static_cast<char>((v >> 8) & 0xffu));
}

void AppendF64Le(std::string& s, double v) {
  const uint64_t bits = std::bit_cast<uint64_t>(v);
  for (size_t i = 0; i < 8u; ++i) s.push_back(static_cast<char>((bits >> (8u * i)) & 0xffu));
}

std::string MakeCookieRecord(std::string_view domain,
                             std::string_view name,
                             std::string_view path,
                             std::string_view value,
                             uint32_t flags,
                             double exp_cocoa,
                             double cre_cocoa) {
  const uint32_t url_off = 56u;
  const uint32_t name_off = url_off + static_cast<uint32_t>(domain.size() + 1u);
  const uint32_t path_off = name_off + static_cast<uint32_t>(name.size() + 1u);
  const uint32_t val_off = path_off + static_cast<uint32_t>(path.size() + 1u);
  const uint32_t total = val_off + static_cast<uint32_t>(value.size() + 1u);
  std::string rec;
  AppendU32Le(rec, total);
  AppendU32Le(rec, 0u);
  AppendU32Le(rec, flags);
  AppendU32Le(rec, 0u);
  AppendU32Le(rec, url_off);
  AppendU32Le(rec, name_off);
  AppendU32Le(rec, path_off);
  AppendU32Le(rec, val_off);
  AppendU32Le(rec, 0u);
  AppendU32Le(rec, 0u);
  AppendF64Le(rec, exp_cocoa);
  AppendF64Le(rec, cre_cocoa);
  rec.append(domain);
  rec.push_back('\0');
  rec.append(name);
  rec.push_back('\0');
  rec.append(path);
  rec.push_back('\0');
  rec.append(value);
  rec.push_back('\0');
  return rec;
}

std::string MakeBinaryCookies(const std::vector<std::vector<std::string>>& pages_recs) {
  std::vector<std::string> pages;
  for (const auto& recs : pages_recs) {
    std::string pg(kSafariCookiePageMagic);
    AppendU32Le(pg, static_cast<uint32_t>(recs.size()));
    uint32_t cur = 8u + static_cast<uint32_t>(recs.size()) * 4u + 4u;
    for (const std::string& r : recs) {
      AppendU32Le(pg, cur);
      cur += static_cast<uint32_t>(r.size());
    }
    AppendU32Le(pg, 0u);
    for (const std::string& r : recs) pg.append(r);
    pages.push_back(std::move(pg));
  }
  std::string out(kSafariBinaryCookiesMagic);
  AppendU32Be(out, static_cast<uint32_t>(pages.size()));
  for (const std::string& pg : pages) AppendU32Be(out, static_cast<uint32_t>(pg.size()));
  for (const std::string& pg : pages) out.append(pg);
  AppendU32Be(out, 0u);
  AppendU32Be(out, 0x07172005u);
  return out;
}

std::string EncodeWtfStr(std::string_view s, bool is8bit) {
  std::string out;
  AppendU32Le(out, static_cast<uint32_t>(s.size()));
  out.push_back(is8bit ? '\x01' : '\x00');
  if (is8bit) {
    out.append(s);
  } else {
    for (char c : s) AppendU16Le(out, static_cast<uint16_t>(static_cast<uint8_t>(c)));
  }
  return out;
}

std::string EncodeOriginData(std::string_view proto,
                             std::string_view host,
                             std::optional<uint16_t> port,
                             bool is8bit = true) {
  std::string out = EncodeWtfStr(proto, is8bit) + EncodeWtfStr(host, is8bit);
  if (port.has_value()) {
    out.push_back('\x01');
    AppendU16Le(out, *port);
  } else {
    out.push_back('\x00');
  }
  return out;
}

void TestBinaryCookiesPolicy() {
  // Invalid / truncated inputs rejected cleanly.
  assert(!ParseSafariBinaryCookies("").ok);
  assert(!ParseSafariBinaryCookies("nope").ok);
  assert(!ParseSafariBinaryCookies("cook\x00\x00\x00\x01").ok);

  const double now_cocoa = 819244800.0;  // 2026-12-18T00:00:00Z
  const int64_t now_us = SafariTimeToChromiumUs(now_cocoa);
  const std::string blob = MakeBinaryCookies({
      {
          MakeCookieRecord(".example.com", "sid", "/", "old_val", kSafariCookieFlagSecure, now_cocoa + 3600.0,
                           now_cocoa - 100.0),
          MakeCookieRecord(".example.com", "sid", "/", "new_val", kSafariCookieFlagSecure | kSafariCookieFlagHttpOnly,
                           now_cocoa + 7200.0, now_cocoa - 10.0),
          MakeCookieRecord("expired.example", "e", "/", "x", 0u, now_cocoa - 10.0, now_cocoa - 100.0),
      },
      {
          MakeCookieRecord("sess.example", "s", "", "v", 0u, 0.0, now_cocoa - 5.0),
      },
  });

  const SafariBinaryCookiesParseResult parsed = ParseSafariBinaryCookies(blob);
  assert(parsed.ok && parsed.records.size() == 4 && parsed.bad_records == 0);
  assert(CountSafariNonExpiredCookies(parsed.records, now_us) == 2);

  CookieTally tally;
  const std::vector<CookieRow> rows = ConvertSafariCookies(parsed.records, now_us, tally);
  assert(rows.size() == 2);
  assert(tally.expired == 1 && tally.bad_rows == 0);
  // Deduplicated keeping newer creation timestamp, Chromium defaults for SameSite & partition.
  assert(rows[0].host_key == ".example.com" && rows[0].name == "sid" && rows[0].value == "new_val");
  assert(rows[0].is_secure && rows[0].is_httponly && rows[0].has_expires && rows[0].is_persistent);
  assert(rows[0].samesite == -1 && rows[0].priority == 1 && rows[0].top_frame_site_key.empty() &&
         !rows[0].has_cross_site_ancestor && rows[0].source_scheme == 2);
  // Session cookie (expiration_cocoa == 0.0), empty path normalized to "/".
  assert(rows[1].host_key == "sess.example" && rows[1].path == "/" && !rows[1].has_expires && !rows[1].is_persistent &&
         rows[1].source_scheme == 1);

  // Far-future expiration (year 9999 = 252423993599s since 2001-01-01) and huge finite overflow
  // must be preserved (never dropped as expired); pre-2001 negative expiration stays expired.
  const double year_9999_cocoa = 252423993599.0;
  const int64_t expected_9999_us =
      static_cast<int64_t>((year_9999_cocoa + kCocoaEpochSeconds) * 1'000'000.0) + kUnixEpochUs;
  assert(SafariCookieExpiryToChromiumUs(year_9999_cocoa) == expected_9999_us);
  assert(SafariCookieExpiryToChromiumUs(1e20) == std::numeric_limits<int64_t>::max());
  assert(SafariCookieExpiryToChromiumUs(-100.0) == 0);

  const std::string far_blob = MakeBinaryCookies({{
      MakeCookieRecord(".far.example", "y9999", "/", "keep", kSafariCookieFlagSecure, year_9999_cocoa, now_cocoa - 10.0),
      MakeCookieRecord(".huge.example", "huge", "/", "clamp", 0u, 1e20, now_cocoa - 10.0),
      MakeCookieRecord(".old.example", "pre2001", "/", "drop", 0u, -100.0, now_cocoa - 10.0),
  }});
  const SafariBinaryCookiesParseResult far_parsed = ParseSafariBinaryCookies(far_blob);
  assert(far_parsed.ok && far_parsed.records.size() == 3);
  assert(CountSafariNonExpiredCookies(far_parsed.records, now_us) == 2);
  CookieTally far_tally;
  const std::vector<CookieRow> far_rows = ConvertSafariCookies(far_parsed.records, now_us, far_tally);
  assert(far_rows.size() == 2 && far_tally.expired == 1 && far_tally.bad_rows == 0);
  assert(far_rows[0].name == "y9999" && far_rows[0].expires_utc == expected_9999_us && far_rows[0].expires_utc > now_us);
  assert(far_rows[1].name == "huge" && far_rows[1].expires_utc == std::numeric_limits<int64_t>::max());
}

void TestLocalStorageOriginAndEntryPolicy() {
  // First-party https (8-bit) with explicit default port 443 normalized away.
  const std::string fp_https =
      EncodeOriginData("https", "example.com", 443) + EncodeOriginData("https", "example.com", std::nullopt);
  const SafariOriginParseResult r1 = ParseSafariOriginFile(fp_https);
  assert(r1.kind == SafariOriginKind::kOk && r1.origin == "https://example.com");

  // First-party http with non-default port (16-bit UTF-16LE).
  const std::string fp_port =
      EncodeOriginData("http", "local.example", 8080, false) + EncodeOriginData("http", "local.example", 8080, false);
  const SafariOriginParseResult r2 = ParseSafariOriginFile(fp_port);
  assert(r2.kind == SafariOriginKind::kOk && r2.origin == "http://local.example:8080");

  // Third-party partitioned origin (top != client) skipped cleanly.
  const std::string tp =
      EncodeOriginData("https", "top.example", std::nullopt) + EncodeOriginData("https", "frame.example", std::nullopt);
  assert(ParseSafariOriginFile(tp).kind == SafariOriginKind::kThirdPartyPartition);

  // Non-http(s) scheme skipped cleanly.
  const std::string file_orig =
      EncodeOriginData("file", "", std::nullopt) + EncodeOriginData("file", "", std::nullopt);
  assert(ParseSafariOriginFile(file_orig).kind == SafariOriginKind::kNonHttpScheme);

  // Truncated / empty / invalid bytes rejected.
  assert(ParseSafariOriginFile("").kind == SafariOriginKind::kInvalid);
  assert(ParseSafariOriginFile("short").kind == SafariOriginKind::kInvalid);

  // ItemTable decoding: ASCII key + UTF-16LE value; odd-length blob rejected; invalid UTF-8 key rejected.
  LocalStorageEntry e;
  const std::string utf16_hi("h\x00i\x00", 4);
  assert(DecodeSafariLsEntry("k1", utf16_hi, e));
  assert(e.key == std::string("\x01k1", 3) && e.value == std::string("\x00h\x00i\x00", 5));
  assert(IsValidDomStorageBytes(e.key) && IsValidDomStorageBytes(e.value));
  assert(!DecodeSafariLsEntry("k1", std::string("odd", 3), e));
  assert(!DecodeSafariLsEntry("\xff\xfe", utf16_hi, e));

  // Safari localStorage probe decision: budget exhaustion returns available=true unless permission denied.
  const LocalStorageScanDecision d_found = SummarizeSafariLocalStorageProbe(/*found_db=*/true, false, false);
  assert(d_found.available && d_found.error.empty());
  const LocalStorageScanDecision d_budget = SummarizeSafariLocalStorageProbe(/*found_db=*/false, /*budget_reached=*/true, /*any_denied=*/false);
  assert(d_budget.available && d_budget.error.empty());
  const LocalStorageScanDecision d_budget_denied = SummarizeSafariLocalStorageProbe(/*found_db=*/false, /*budget_reached=*/true, /*any_denied=*/true);
  assert(!d_budget_denied.available && d_budget_denied.error == "local_storage_permission_denied");
  const LocalStorageScanDecision d_denied = SummarizeSafariLocalStorageProbe(/*found_db=*/false, /*budget_reached=*/false, /*any_denied=*/true);
  assert(!d_denied.available && d_denied.error == "local_storage_permission_denied");
  const LocalStorageScanDecision d_empty = SummarizeSafariLocalStorageProbe(/*found_db=*/false, /*budget_reached=*/false, /*any_denied=*/false);
  assert(!d_empty.available && d_empty.error.empty());
}

void TestSafariSelectionFilter() {
  const BrowserSource* safari = FindSource("safari");
  assert(safari != nullptr);
  Selection all;
  all.core = Kinds{true, true, true, true, true, true, true, true};
  all.history = true;
  all.passwords = true;
  all.cookies = true;
  all.local_storage = true;
  all.indexed_db = true;
  all.site_permissions = true;
  all.addresses = true;
  all.open_tabs = true;
  const Selection filtered = FilterSelectionForSource(*safari, all);
  assert(filtered.core.bookmarks && filtered.history && filtered.cookies && filtered.local_storage);
  assert(!filtered.core.spaces && !filtered.core.favorites && !filtered.core.archive && !filtered.core.settings &&
         !filtered.core.boosts && !filtered.core.atc_rules && !filtered.core.search_engines && !filtered.passwords &&
         !filtered.indexed_db && !filtered.site_permissions && !filtered.addresses && !filtered.open_tabs);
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

  // 3. Synthetic `Cookies.binarycookies` fixture (2 pages, trailing checksum + 0x07172005 + bplist00).
  {
    std::ifstream cin(FixturePath("safari_test/Cookies.binarycookies"), std::ios::binary);
    assert(cin.is_open());
    const std::string cbytes((std::istreambuf_iterator<char>(cin)), std::istreambuf_iterator<char>());
    const SafariBinaryCookiesParseResult parsed = ParseSafariBinaryCookies(cbytes);
    assert(parsed.ok && parsed.records.size() == 4 && parsed.bad_records == 0);
    assert(CountSafariNonExpiredCookies(parsed.records, fixture_now_chromium_us) == 3);
    CookieTally ct;
    const std::vector<CookieRow> rows = ConvertSafariCookies(parsed.records, fixture_now_chromium_us, ct);
    assert(rows.size() == 3 && ct.expired == 1 && ct.bad_rows == 0);
    assert(rows[0].host_key == ".example.com" && rows[0].name == "sid" && rows[0].value == "abc123" &&
           rows[0].is_secure && rows[0].is_httponly && rows[0].samesite == -1);
    assert(rows[1].host_key == "app.example.org" && rows[1].name == "theme" && rows[1].path == "/app" &&
           !rows[1].has_expires);
    assert(rows[2].host_key == "sub.example.net" && rows[2].name == "pref" && rows[2].is_secure && !rows[2].is_httponly);
  }

  // 4. Synthetic `WebsiteData/Default/<top>/<opening>/{origin,LocalStorage/localstorage.sqlite3}` fixtures.
  {
    const std::vector<std::string> dirs = {
        "hash_https_example/hash_https_example",
        "hash_http_port/hash_http_port",
        "hash_https_example/hash_third_party",
        "hash_file/hash_file",
    };
    std::map<std::string, std::vector<LocalStorageEntry>> raw_ls;
    LocalStorageTally ls_tally;
    for (const std::string& rel : dirs) {
      const std::string dir = FixturePath("safari_test/WebsiteData/Default/" + rel);
      std::ifstream oin(dir + "/origin", std::ios::binary);
      assert(oin.is_open());
      const std::string obytes((std::istreambuf_iterator<char>(oin)), std::istreambuf_iterator<char>());
      const SafariOriginParseResult orig = ParseSafariOriginFile(obytes);
      if (orig.kind == SafariOriginKind::kThirdPartyPartition) {
        ++ls_tally.sites_third_party_skipped;
        continue;
      }
      if (orig.kind == SafariOriginKind::kNonHttpScheme) {
        ++ls_tally.sites_skipped_scheme;
        continue;
      }
      assert(orig.kind == SafariOriginKind::kOk);

      sqlite3* ldb = nullptr;
      assert(sqlite3_open_v2((dir + "/LocalStorage/localstorage.sqlite3").c_str(), &ldb, SQLITE_OPEN_READONLY,
                             nullptr) == SQLITE_OK);
      sqlite3_stmt* lst = nullptr;
      assert(sqlite3_prepare_v2(ldb, kSafariLocalStorageSql, -1, &lst, nullptr) == SQLITE_OK);
      while (sqlite3_step(lst) == SQLITE_ROW) {
        const unsigned char* ktxt = sqlite3_column_text(lst, 0);
        const void* vblob = sqlite3_column_blob(lst, 1);
        const int vlen = sqlite3_column_bytes(lst, 1);
        assert(ktxt != nullptr && vlen >= 0);
        const std::string_view key_sv(reinterpret_cast<const char*>(ktxt));
        const std::string_view val_sv(vblob ? static_cast<const char*>(vblob) : "", static_cast<size_t>(vlen));
        LocalStorageEntry entry;
        assert(DecodeSafariLsEntry(key_sv, val_sv, entry));
        raw_ls[orig.origin].push_back(std::move(entry));
      }
      sqlite3_finalize(lst);
      sqlite3_close(ldb);
    }
    assert(ls_tally.sites_third_party_skipped == 1);
    assert(ls_tally.sites_skipped_scheme == 1);
    const std::vector<LocalStorageSite> sites = FilterLocalStorageSites(std::move(raw_ls), {}, ls_tally);
    assert(sites.size() == 2);
    assert(sites[0].serialized_key == "http://local.example:8080" && sites[0].entries.size() == 1);
    assert(sites[1].serialized_key == "https://example.com" && sites[1].entries.size() == 2);
  }
}
#endif

}  // namespace

int main() {
  TestBookmarkTreeParsing();
  TestHistoryTimeAndStatusPolicy();
  TestBinaryCookiesPolicy();
  TestLocalStorageOriginAndEntryPolicy();
  TestSafariSelectionFilter();
#if defined(__APPLE__)
  TestSyntheticFixturesOnMac();
#endif
  std::cout << "arc_import_safari_policy_test: ok\n";
  return 0;
}
