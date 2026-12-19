#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_SAFARI_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_SAFARI_POLICY_H_

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_cookies_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_extra_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_localstorage_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_policy.h"

// Pure C++20 Safari import policy: `Bookmarks.plist` neutral tree parsing (folder hierarchy,
// BookmarksBar / BookmarksMenu / com.apple.ReadingList mapping, http(s)-only filtering),
// `History.db` SQL statements & Core Data (2001-01-01) timestamp conversion,
// `Cookies.binarycookies` binary parser & neutral CookieRow conversion,
// WebKit `WebsiteData/Default/<top>/<opening>/{origin,LocalStorage/localstorage.sqlite3}`
// origin-file decoding & UTF-16LE ItemTable conversion, and honest error codes.
// No Chromium or Foundation headers so offline ASan/UBSan tests compile across macOS, Linux, and Windows.
namespace zan::arc {

// `Bookmarks.plist` size cap (32 MiB, matching kMaxSourceBytes), `History.db` cap (256 MiB),
// `origin` file cap (64 KiB), and per-origin `localstorage.sqlite3` cap (64 MiB).
inline constexpr size_t kMaxSafariBookmarksBytes = kMaxSourceBytes;
inline constexpr size_t kMaxSafariHistoryBytes = 256u << 20;
inline constexpr size_t kMaxSafariOriginFileBytes = 64u << 10;
inline constexpr size_t kMaxSafariLsDbBytes = 64u << 20;
inline constexpr size_t kMaxSafariCookiePages = 4096;
inline constexpr size_t kSafariLsProbeDirBudget = 256u;

// `Cookies.binarycookies` format constants (`libyal/dtformats/documentation/Safari Cookies.asciidoc`):
// - File header: 4-byte magic "cook", BE uint32 num_pages, BE uint32 page_sizes[num_pages]
// - Page header: 4-byte magic "\x00\x00\x01\x00", LE uint32 num_cookies, LE uint32 offsets[num_cookies], 4-byte 0
// - Cookie record (>= 56 bytes): LE size, LE version, LE flags (0x01 Secure, 0x04 HttpOnly), LE unknown,
//   LE url/name/path/value offsets, 8 bytes comment offsets, LE double expiration & creation (Core Data seconds).
inline constexpr std::string_view kSafariBinaryCookiesMagic = "cook";
inline constexpr std::string_view kSafariCookiePageMagic("\x00\x00\x01\x00", 4);
inline constexpr uint32_t kSafariCookieFlagSecure = 0x01u;
inline constexpr uint32_t kSafariCookieFlagHttpOnly = 0x04u;
inline constexpr size_t kMinSafariCookieRecordBytes = 56u;

// WebKit `SQLiteStorageArea.cpp:48-65`: `ItemTable (key TEXT UNIQUE, value BLOB NOT NULL)` where `value` is UTF-16LE.
inline constexpr char kSafariLocalStorageSql[] = "SELECT key, value FROM ItemTable";

// Safari `Bookmarks.plist` keys and node types:
// - Chromium M160 `chrome/utility/importer/safari_importer.mm:41-129`
// - Mozilla `browser/components/migration/SafariProfileMigrator.sys.mjs:140-185, 281-310`
inline constexpr std::string_view kSafariTypeList = "WebBookmarkTypeList";
inline constexpr std::string_view kSafariTypeLeaf = "WebBookmarkTypeLeaf";
inline constexpr std::string_view kSafariTypeProxy = "WebBookmarkTypeProxy";
inline constexpr std::string_view kSafariBookmarksBarTitle = "BookmarksBar";
inline constexpr std::string_view kSafariBookmarksMenuTitle = "BookmarksMenu";
inline constexpr std::string_view kSafariReadingListTitle = "com.apple.ReadingList";

// Shared `History.db` SQL statements used by both production (`zan_arc_import_safari_mac.mm`) and offline tests.
// Schema source: Mozilla `browser/components/migration/SafariProfileMigrator.sys.mjs:433-450`:
// - `history_items(id, url, visit_count, ...)`
// - `history_visits(id, history_item, visit_time, title, ...)` where `visit_time` is Core Data seconds since 2001-01-01.
inline constexpr char kSafariHistoryCountSql[] =
    "SELECT COUNT(DISTINCT i.id) FROM history_items i "
    "JOIN history_visits v ON v.history_item = i.id "
    "WHERE v.visit_time >= ? AND (i.url LIKE 'http://%' OR i.url LIKE 'https://%')";

inline constexpr char kSafariHistorySql[] =
    "SELECT i.url, "
    "COALESCE((SELECT v2.title FROM history_visits v2 "
    "WHERE v2.history_item = i.id AND v2.title IS NOT NULL AND v2.title != '' "
    "ORDER BY v2.visit_time DESC LIMIT 1), ''), "
    "MAX(COALESCE(i.visit_count, 0), COUNT(v.id)), "
    "MAX(v.visit_time) "
    "FROM history_items i "
    "JOIN history_visits v ON v.history_item = i.id "
    "WHERE v.visit_time >= ? AND (i.url LIKE 'http://%' OR i.url LIKE 'https://%') "
    "GROUP BY i.id "
    "ORDER BY MAX(v.visit_time) DESC";

// URL schemes to open macOS System Settings -> Privacy & Security -> Full Disk Access.
// Primary (macOS 13-27 ExtensionKit bundle ID, per Chromium M160 `base/mac/mac_util.mm:458-541` and
// macOS 27 `/System/Library/ExtensionKit/Extensions/SecurityPrivacyExtension.appex/Contents/Info.plist`):
inline constexpr char kMacFullDiskAccessUrlPrimary[] =
    "x-apple.systempreferences:com.apple.settings.PrivacySecurity.extension?Privacy_AllFiles";
// Legacy fallback (`legacyBundleIdentifier` in SecurityPrivacyExtension Info.plist):
inline constexpr char kMacFullDiskAccessUrlFallback[] =
    "x-apple.systempreferences:com.apple.preference.security?Privacy_AllFiles";

enum class SafariReadStatus {
  kOk,
  kMissing,
  kPermissionDenied,
  kReadFailed,
};

inline std::string_view SafariErrorCode(SafariReadStatus status, bool for_history) {
  switch (status) {
    case SafariReadStatus::kOk:
    case SafariReadStatus::kMissing:
      return "";
    case SafariReadStatus::kPermissionDenied:
      return for_history ? "history_permission_denied" : "bookmarks_permission_denied";
    case SafariReadStatus::kReadFailed:
      return for_history ? "history_read_failed" : "bookmarks_read_failed";
  }
  return for_history ? "history_read_failed" : "bookmarks_read_failed";
}

// Whether a Safari scan requires guiding the user to grant Full Disk Access:
// true when at least one Safari store returned EPERM/EACCES and neither bookmarks nor history could be read.
inline bool SafariNeedsFullDiskAccess(bool bm_denied, bool hist_denied, size_t bm_count, int hist_count) {
  return (bm_denied || hist_denied) && bm_count == 0 && hist_count <= 0;
}

// Whether a Safari scan may touch `~/Library/Containers/com.apple.Safari/...` (Cookies / localStorage).
// On macOS 14+, App Data protection prompts `"Zan" would like to access data from other apps` when an
// unsandboxed app accesses another app's container without Full Disk Access, whereas `~/Library/Safari`
// (`Bookmarks.plist`, `History.db`) quietly returns EPERM. Conservative guard (not verified on a real
// macOS machine without FDA): never touch the container during quiet NTP probes or whenever Bookmarks
// or History returned EPERM/EACCES.
inline bool SafariMayReadContainer(bool quiet, bool bm_denied, bool hist_denied) {
  return !quiet && !bm_denied && !hist_denied;
}

// Decides Safari localStorage scan availability from the bounded directory probe.
// Preserves permission errors; when the probe budget is exhausted without finding a readable DB or
// permission error, returns available=true so the run phase can scan with its own limits.
inline LocalStorageScanDecision SummarizeSafariLocalStorageProbe(bool found_db,
                                                                 bool budget_reached,
                                                                 bool any_denied) {
  if (found_db) return {true, ""};
  if (any_denied) return {false, "local_storage_permission_denied"};
  if (budget_reached) return {true, ""};
  return {false, ""};
}

// Walks a neutral `arc::Json` tree converted from Safari's `Bookmarks.plist`, preserving folder hierarchy
// and order under `Other bookmarks > Imported from Safari`.
// - `BookmarksBar` -> "Bookmarks Bar", `BookmarksMenu` -> "Bookmarks Menu",
//   `com.apple.ReadingList` -> "Reading List" (even when marked `ShouldOmitFromUI = true`).
// - Skips `WebBookmarkTypeProxy`, other `ShouldOmitFromUI = true` containers, and non-http(s) URLs.
// - Deduplicates by normalized URL via `seen`, and enforces `kMaxTreeDepth` and `kMaxImportedUrls`.
inline void AddSafariBookmarks(const Json& root, std::set<std::string>& seen, std::vector<Bookmark>& out) {
  if (root.type != Json::Type::kDict) return;
  const Json* top_children = root.Get("Children");
  if (!top_children || top_children->type != Json::Type::kList) return;

  std::vector<std::tuple<const Json*, std::vector<std::string>, bool>> stack;
  for (size_t i = top_children->items.size(); i > 0; --i) {
    stack.emplace_back(&top_children->items.at(i - 1), std::vector<std::string>{}, true);
  }

  while (!stack.empty() && out.size() < kMaxImportedUrls) {
    auto [node, path, is_top_level] = std::move(stack.back());
    stack.pop_back();
    if (!node || node->type != Json::Type::kDict) continue;

    const std::string type = StrOr(node, {"WebBookmarkType"});
    if (type == kSafariTypeProxy) continue;

    if (type == kSafariTypeLeaf) {
      const std::string url = SafeUrl(StrOr(node, {"URLString"}));
      if (url.empty() || !seen.insert(url).second) continue;
      std::string title = CleanTitle(StrOr(node, {"URIDictionary", "title"}));
      if (title.empty()) title = CleanTitle(StrOr(node, {"Title"}));
      out.push_back(Bookmark{std::move(path), title.empty() ? url : title, url});
      continue;
    }

    if (type != kSafariTypeList) continue;
    const Json* children = node->Get("Children");
    if (!children || children->type != Json::Type::kList) continue;

    const std::string raw_title = StrOr(node, {"Title"});
    const bool is_reading_list = is_top_level && raw_title == kSafariReadingListTitle;
    if (!is_reading_list && Flag(*node, "ShouldOmitFromUI")) continue;
    if (path.size() >= kMaxTreeDepth) continue;

    std::string folder_name;
    if (is_top_level && raw_title == kSafariBookmarksBarTitle) {
      folder_name = "Bookmarks Bar";
    } else if (is_top_level && raw_title == kSafariBookmarksMenuTitle) {
      folder_name = "Bookmarks Menu";
    } else if (is_reading_list) {
      folder_name = "Reading List";
    } else {
      folder_name = CleanTitle(raw_title);
      if (folder_name.empty()) folder_name = "Folder";
    }

    path.push_back(std::move(folder_name));
    for (size_t i = children->items.size(); i > 0; --i) {
      stack.emplace_back(&children->items.at(i - 1), path, false);
    }
  }
}

// Converts Safari Core Data timestamp (seconds since 2001-01-01T00:00:00Z) to Chromium Windows-epoch µs.
// Returns 0 for NaN/Inf/negative or timestamps past year ~2102.
inline int64_t SafariTimeToChromiumUs(double cocoa_seconds) {
  if (!std::isfinite(cocoa_seconds) || cocoa_seconds < 0.0 || cocoa_seconds >= 3.2e9) return 0;
  const double unix_us = (cocoa_seconds + kCocoaEpochSeconds) * 1'000'000.0;
  if (!std::isfinite(unix_us) || unix_us <= 0.0) return 0;
  const int64_t unix_us_int = static_cast<int64_t>(unix_us);
  if (unix_us_int > std::numeric_limits<int64_t>::max() - kUnixEpochUs) return 0;
  return unix_us_int + kUnixEpochUs;
}

// Converts a finite positive Safari cookie expiration (Core Data seconds since 2001-01-01) to Chromium
// Windows-epoch µs. Uses the same full int64_t ceiling as Chromium/Firefox (covering year 9999 etc.)
// and clamps overflow to INT64_MAX (`base::Time::Max()`) instead of dropping far-future cookies as expired.
inline int64_t SafariCookieExpiryToChromiumUs(double cocoa_seconds) {
  if (!std::isfinite(cocoa_seconds) || cocoa_seconds <= 0.0) return 0;
  const double unix_us = (cocoa_seconds + kCocoaEpochSeconds) * 1'000'000.0;
  const double max_unix_us =
      std::nextafter(static_cast<double>(std::numeric_limits<int64_t>::max() - kUnixEpochUs), 0.0);
  if (!std::isfinite(unix_us) || unix_us >= max_unix_us) {
    return std::numeric_limits<int64_t>::max();
  }
  return static_cast<int64_t>(unix_us) + kUnixEpochUs;
}

// Converts Chromium Windows-epoch µs to Safari Core Data seconds (for SQL `WHERE visit_time >= ?`).
inline double ChromiumUsToSafariSinceSec(int64_t chromium_us) {
  if (chromium_us <= kUnixEpochUs) return 0.0;
  const double unix_sec = static_cast<double>(chromium_us - kUnixEpochUs) / 1'000'000.0;
  return std::max(0.0, unix_sec - kCocoaEpochSeconds);
}

// Normalizes and validates one Safari `History.db` row using Chromium's 90-day window & http(s) URL rules.
inline std::optional<Visit> TakeSafariVisit(std::string_view url,
                                            std::string_view title,
                                            int64_t visits,
                                            double cocoa_seconds,
                                            int64_t now_chromium_us) {
  const int64_t chromium_us = SafariTimeToChromiumUs(cocoa_seconds);
  if (chromium_us <= 0) return std::nullopt;
  return TakeVisit(url, title, visits, /*typed=*/0, chromium_us, now_chromium_us);
}

namespace safari_internal {

inline uint32_t ReadU32Be(std::string_view s, size_t off) {
  return (static_cast<uint32_t>(static_cast<uint8_t>(s.at(off))) << 24) |
         (static_cast<uint32_t>(static_cast<uint8_t>(s.at(off + 1u))) << 16) |
         (static_cast<uint32_t>(static_cast<uint8_t>(s.at(off + 2u))) << 8) |
         static_cast<uint32_t>(static_cast<uint8_t>(s.at(off + 3u)));
}

inline uint32_t ReadU32Le(std::string_view s, size_t off) {
  return static_cast<uint32_t>(static_cast<uint8_t>(s.at(off))) |
         (static_cast<uint32_t>(static_cast<uint8_t>(s.at(off + 1u))) << 8) |
         (static_cast<uint32_t>(static_cast<uint8_t>(s.at(off + 2u))) << 16) |
         (static_cast<uint32_t>(static_cast<uint8_t>(s.at(off + 3u))) << 24);
}

inline uint16_t ReadU16Le(std::string_view s, size_t off) {
  return static_cast<uint16_t>(static_cast<uint16_t>(static_cast<uint8_t>(s.at(off))) |
                               (static_cast<uint16_t>(static_cast<uint8_t>(s.at(off + 1u))) << 8));
}

inline double ReadF64Le(std::string_view s, size_t off) {
  uint64_t bits = 0;
  for (size_t i = 0; i < 8u; ++i) {
    bits |= static_cast<uint64_t>(static_cast<uint8_t>(s.at(off + i))) << (8u * i);
  }
  return std::bit_cast<double>(bits);
}

inline bool ReadNulString(std::string_view rec, uint32_t off, std::string& out) {
  if (off < kMinSafariCookieRecordBytes || off >= rec.size()) return false;
  const size_t nul = rec.find('\0', off);
  if (nul == std::string_view::npos) return false;
  out.assign(rec.substr(off, nul - off));
  return true;
}

// Decodes one WTF::Persistence::Coder<String> (`Source/WTF/wtf/persistence/PersistentCoders.cpp:53-106`):
// uint32 length (0xFFFFFFFF = null string), uint8 is8Bit, then `length` Latin-1 bytes or `length` UTF-16LE code units.
// Only ASCII origin components (protocol/host) are needed; non-ASCII code units are rejected cleanly.
inline bool ReadWtfPersistAsciiString(std::string_view buf, size_t& pos, std::string& out, bool& is_null) {
  out.clear();
  is_null = false;
  if (buf.size() - pos < 4u) return false;
  const uint32_t len = ReadU32Le(buf, pos);
  pos += 4u;
  if (len == std::numeric_limits<uint32_t>::max()) {
    is_null = true;
    return true;
  }
  if (len > 2048u || buf.size() - pos < 1u) return false;
  const uint8_t is8bit = static_cast<uint8_t>(buf.at(pos++));
  if (is8bit != 0u && is8bit != 1u) return false;
  if (is8bit == 1u) {
    if (buf.size() - pos < len) return false;
    out.reserve(len);
    for (uint32_t i = 0; i < len; ++i) {
      const uint8_t ch = static_cast<uint8_t>(buf.at(pos + i));
      if (ch == 0u || ch >= 0x80u) return false;
      out.push_back(static_cast<char>(ch));
    }
    pos += len;
    return true;
  }
  const size_t byte_len = static_cast<size_t>(len) * 2u;
  if (buf.size() - pos < byte_len) return false;
  out.reserve(len);
  for (uint32_t i = 0; i < len; ++i) {
    const uint16_t u = ReadU16Le(buf, pos + static_cast<size_t>(i) * 2u);
    if (u == 0u || u >= 0x80u) return false;
    out.push_back(static_cast<char>(u));
  }
  pos += byte_len;
  return true;
}

struct WebKitOriginData {
  std::string protocol;
  std::string host;
  std::optional<uint16_t> port;
};

// Decodes WebCore::SecurityOriginData (`Source/WebCore/platform/WebCorePersistentCoders.cpp:645-670`):
// String protocol, String host, std::optional<uint16_t> port (`PersistentCoders.h:68-98`).
inline bool ReadWebKitOriginData(std::string_view buf, size_t& pos, WebKitOriginData& out) {
  bool proto_null = false;
  bool host_null = false;
  if (!ReadWtfPersistAsciiString(buf, pos, out.protocol, proto_null)) return false;
  if (!ReadWtfPersistAsciiString(buf, pos, out.host, host_null)) return false;
  if (proto_null || host_null) return false;
  if (buf.size() - pos < 1u) return false;
  const uint8_t has_port = static_cast<uint8_t>(buf.at(pos++));
  if (has_port != 0u && has_port != 1u) return false;
  if (has_port == 1u) {
    if (buf.size() - pos < 2u) return false;
    out.port = ReadU16Le(buf, pos);
    pos += 2u;
  } else {
    out.port = std::nullopt;
  }
  return true;
}

inline std::optional<uint16_t> NormalizedPort(std::string_view proto, std::optional<uint16_t> port) {
  if (!port.has_value() || *port == 0u) return std::nullopt;
  if ((proto == "http" && *port == 80u) || (proto == "https" && *port == 443u)) return std::nullopt;
  return port;
}

inline bool IsValidOriginHost(std::string_view host) {
  if (host.empty() || host.size() > 253u) return false;
  if (host.front() == '[') {
    if (host.back() != ']' || host.size() < 4u) return false;
    for (size_t i = 1u; i + 1u < host.size(); ++i) {
      const char c = host.at(i);
      const bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F') || c == ':' ||
                      c == '.';
      if (!ok) return false;
    }
    return true;
  }
  for (char c : host) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (u <= 0x20u || u >= 0x7fu) return false;
    if (c == '/' || c == '\\' || c == '?' || c == '#' || c == '@' || c == ':') return false;
  }
  return true;
}

}  // namespace safari_internal

struct SafariCookieRecord {
  std::string domain;
  std::string name;
  std::string path;
  std::string value;
  double expiration_cocoa = 0.0;
  double creation_cocoa = 0.0;
  bool is_secure = false;
  bool is_httponly = false;
};

struct SafariBinaryCookiesParseResult {
  bool ok = false;
  std::vector<SafariCookieRecord> records;
  int bad_records = 0;
};

// Parses Apple CFNetwork `Cookies.binarycookies` (`libyal/dtformats/documentation/Safari Cookies.asciidoc`).
// Accepts optional trailing checksum/footer/bplist after the last page. Enforces bounds and `kMaxCookieRowsRead`.
inline SafariBinaryCookiesParseResult ParseSafariBinaryCookies(std::string_view bytes) {
  SafariBinaryCookiesParseResult out;
  if (bytes.size() < 8u || bytes.substr(0, 4u) != kSafariBinaryCookiesMagic) return out;
  const uint32_t num_pages = safari_internal::ReadU32Be(bytes, 4u);
  if (num_pages > kMaxSafariCookiePages) return out;
  const size_t header_bytes = 8u + static_cast<size_t>(num_pages) * 4u;
  if (header_bytes > bytes.size()) return out;

  std::vector<uint32_t> page_sizes;
  page_sizes.reserve(num_pages);
  size_t total_pages_bytes = 0;
  for (uint32_t i = 0; i < num_pages; ++i) {
    const uint32_t sz = safari_internal::ReadU32Be(bytes, 8u + static_cast<size_t>(i) * 4u);
    if (sz < 12u || sz > bytes.size() - header_bytes - total_pages_bytes) return out;
    page_sizes.push_back(sz);
    total_pages_bytes += sz;
  }

  size_t page_pos = header_bytes;
  for (uint32_t p = 0; p < num_pages; ++p) {
    const std::string_view page = bytes.substr(page_pos, page_sizes.at(p));
    page_pos += page_sizes.at(p);

    if (page.size() < 12u || page.substr(0, 4u) != kSafariCookiePageMagic) return SafariBinaryCookiesParseResult{};
    const uint32_t num_cookies = safari_internal::ReadU32Le(page, 4u);
    const size_t table_end = 8u + static_cast<size_t>(num_cookies) * 4u;
    if (static_cast<size_t>(num_cookies) > (page.size() - 8u) / 4u || table_end + 4u > page.size()) {
      return SafariBinaryCookiesParseResult{};
    }

    for (uint32_t c = 0; c < num_cookies; ++c) {
      if (out.records.size() >= kMaxCookieRowsRead) break;
      const uint32_t rec_off = safari_internal::ReadU32Le(page, 8u + static_cast<size_t>(c) * 4u);
      if (rec_off < table_end + 4u || rec_off > page.size() || page.size() - rec_off < kMinSafariCookieRecordBytes) {
        ++out.bad_records;
        continue;
      }
      const uint32_t rec_size = safari_internal::ReadU32Le(page, rec_off);
      if (rec_size < kMinSafariCookieRecordBytes || rec_size > page.size() - rec_off) {
        ++out.bad_records;
        continue;
      }
      const std::string_view rec = page.substr(rec_off, rec_size);
      const uint32_t flags = safari_internal::ReadU32Le(rec, 8u);
      const uint32_t url_off = safari_internal::ReadU32Le(rec, 16u);
      const uint32_t name_off = safari_internal::ReadU32Le(rec, 20u);
      const uint32_t path_off = safari_internal::ReadU32Le(rec, 24u);
      const uint32_t value_off = safari_internal::ReadU32Le(rec, 28u);

      SafariCookieRecord item;
      if (!safari_internal::ReadNulString(rec, url_off, item.domain) ||
          !safari_internal::ReadNulString(rec, name_off, item.name) ||
          !safari_internal::ReadNulString(rec, path_off, item.path) ||
          !safari_internal::ReadNulString(rec, value_off, item.value)) {
        ++out.bad_records;
        continue;
      }
      item.expiration_cocoa = safari_internal::ReadF64Le(rec, 40u);
      item.creation_cocoa = safari_internal::ReadF64Le(rec, 48u);
      item.is_secure = (flags & kSafariCookieFlagSecure) != 0u;
      item.is_httponly = (flags & kSafariCookieFlagHttpOnly) != 0u;
      out.records.push_back(std::move(item));
    }
    if (out.records.size() >= kMaxCookieRowsRead) break;
  }

  out.ok = true;
  return out;
}

// Converts parsed Safari cookies to the shared neutral `CookieRow` model (matching Chromium/Firefox rules:
// expired skipped, empty domain/name counted as bad_rows, deduped by CookieDedupKey keeping newest).
// SameSite and CHIPS partition metadata are absent from the public binarycookies spec, so Chromium defaults
// are used: samesite = -1 (UNSPECIFIED), priority = 1 (MEDIUM), unpartitioned (top_frame_site_key = "").
inline std::vector<CookieRow> ConvertSafariCookies(const std::vector<SafariCookieRecord>& records,
                                                   int64_t now_chromium_us,
                                                   CookieTally& tally) {
  std::map<CookieDedupKey, size_t> seen;
  std::vector<CookieRow> unique;
  unique.reserve(std::min(records.size(), kMaxCookies));
  auto freshness = [](const CookieRow& r) { return std::pair(r.last_update_utc, r.creation_utc); };

  for (const SafariCookieRecord& src : records) {
    if (src.domain.empty() || src.name.empty()) {
      ++tally.bad_rows;
      continue;
    }
    if (!std::isfinite(src.expiration_cocoa)) {
      ++tally.bad_rows;
      continue;
    }

    CookieRow r;
    r.creation_utc = SafariTimeToChromiumUs(src.creation_cocoa);
    r.host_key = src.domain;
    r.name = src.name;
    r.value = src.value;
    r.path = src.path.empty() ? "/" : src.path;
    if (src.expiration_cocoa == 0.0) {
      r.has_expires = false;
      r.is_persistent = false;
      r.expires_utc = 0;
    } else {
      r.has_expires = true;
      r.is_persistent = true;
      r.expires_utc = SafariCookieExpiryToChromiumUs(src.expiration_cocoa);
      if (r.expires_utc <= 0 || IsCookieExpired(r, now_chromium_us)) {
        ++tally.expired;
        continue;
      }
    }
    r.is_secure = src.is_secure;
    r.is_httponly = src.is_httponly;
    r.last_access_utc = r.creation_utc;
    r.last_update_utc = r.creation_utc;
    r.priority = 1;                               // COOKIE_PRIORITY_MEDIUM
    r.samesite = -1;                              // CookieSameSite::UNSPECIFIED
    r.source_scheme = src.is_secure ? 2 : 1;      // kSecure : kNonSecure
    r.source_port = -1;
    r.source_type = 0;                            // kOther
    r.has_cross_site_ancestor = false;

    const CookieDedupKey k = KeyOf(r);
    const auto [it, fresh] = seen.try_emplace(k, unique.size());
    if (fresh) {
      if (unique.size() < kMaxCookies) unique.push_back(std::move(r));
    } else if (freshness(r) > freshness(unique.at(it->second))) {
      unique.at(it->second) = std::move(r);
    }
  }
  return unique;
}

// Counts non-expired valid Safari cookies for the scan preview (capped at `kMaxCookies`).
inline int CountSafariNonExpiredCookies(const std::vector<SafariCookieRecord>& records, int64_t now_chromium_us) {
  CookieTally dummy;
  return static_cast<int>(ConvertSafariCookies(records, now_chromium_us, dummy).size());
}

enum class SafariOriginKind {
  kOk,
  kThirdPartyPartition,
  kNonHttpScheme,
  kInvalid,
};

struct SafariOriginParseResult {
  SafariOriginKind kind = SafariOriginKind::kInvalid;
  std::string origin;  // canonical "http(s)://<host>[:<port>]" when kind == kOk
};

// Parses WebKit's `origin` file under `WebsiteData/Default/<topHash>/<openingHash>/origin`
// (`Source/WebCore/storage/StorageUtilities.cpp:42-57`, `WebCorePersistentCoders.cpp:625-670`).
// Only first-party (`topOrigin == clientOrigin`) http/https origins return `kOk`; third-party
// partitioned origins return `kThirdPartyPartition` so callers can skip & count them.
inline SafariOriginParseResult ParseSafariOriginFile(std::string_view bytes) {
  if (bytes.empty() || bytes.size() > kMaxSafariOriginFileBytes) return {SafariOriginKind::kInvalid, ""};
  size_t pos = 0;
  safari_internal::WebKitOriginData top;
  safari_internal::WebKitOriginData client;
  if (!safari_internal::ReadWebKitOriginData(bytes, pos, top) ||
      !safari_internal::ReadWebKitOriginData(bytes, pos, client)) {
    return {SafariOriginKind::kInvalid, ""};
  }
  if (top.protocol.empty() || client.protocol.empty()) return {SafariOriginKind::kInvalid, ""};

  const std::optional<uint16_t> top_port = safari_internal::NormalizedPort(top.protocol, top.port);
  const std::optional<uint16_t> client_port = safari_internal::NormalizedPort(client.protocol, client.port);
  if (top.protocol != client.protocol || top.host != client.host || top_port != client_port) {
    return {SafariOriginKind::kThirdPartyPartition, ""};
  }
  if (client.protocol != "http" && client.protocol != "https") {
    return {SafariOriginKind::kNonHttpScheme, ""};
  }
  if (!safari_internal::IsValidOriginHost(client.host)) {
    return {SafariOriginKind::kInvalid, ""};
  }

  std::string origin = client.protocol + "://" + client.host;
  if (client_port.has_value()) {
    origin.push_back(':');
    origin.append(std::to_string(*client_port));
  }
  return {SafariOriginKind::kOk, std::move(origin)};
}

// Converts one WebKit `localstorage.sqlite3` `ItemTable` row (`key` UTF-8 TEXT, `value` UTF-16LE BLOB)
// into a Blink DOMStorage `LocalStorageEntry`. Rejects invalid UTF-8 keys, odd-length blobs, or oversized values.
inline bool DecodeSafariLsEntry(std::string_view key_utf8,
                                std::string_view value_utf16le,
                                LocalStorageEntry& out,
                                size_t max_value_bytes = kPerStorageAreaQuota) {
  if (!EncodeDomStorageFromUtf8(key_utf8, out.key)) return false;
  if (value_utf16le.size() > max_value_bytes || (value_utf16le.size() % 2u) != 0u) return false;
  out.value.clear();
  out.value.reserve(1u + value_utf16le.size());
  out.value.push_back('\x00');
  out.value.append(value_utf16le);
  return true;
}

}  // namespace zan::arc

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_SAFARI_POLICY_H_
