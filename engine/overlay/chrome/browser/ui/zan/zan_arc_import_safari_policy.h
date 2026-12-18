#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_SAFARI_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_SAFARI_POLICY_H_

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_extra_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_policy.h"

// Pure C++20 Safari import policy: `Bookmarks.plist` neutral tree parsing (folder hierarchy,
// BookmarksBar / BookmarksMenu / com.apple.ReadingList mapping, http(s)-only filtering),
// `History.db` SQL statements & Core Data (2001-01-01) timestamp conversion, and honest error codes.
// No Chromium or Foundation headers so offline ASan/UBSan tests compile across macOS, Linux, and Windows.
namespace zan::arc {

// `Bookmarks.plist` size cap (32 MiB, matching kMaxSourceBytes) and `History.db` cap (256 MiB).
inline constexpr size_t kMaxSafariBookmarksBytes = kMaxSourceBytes;
inline constexpr size_t kMaxSafariHistoryBytes = 256u << 20;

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

  struct Frame {
    const Json* node;
    std::vector<std::string> path;
    bool is_top_level;
  };

  std::vector<Frame> stack;
  for (size_t i = top_children->items.size(); i > 0; --i) {
    stack.push_back(Frame{&top_children->items.at(i - 1), {}, true});
  }

  while (!stack.empty() && out.size() < kMaxImportedUrls) {
    Frame f = std::move(stack.back());
    stack.pop_back();
    if (!f.node || f.node->type != Json::Type::kDict) continue;

    const std::string type = StrOr(f.node, {"WebBookmarkType"});
    if (type == kSafariTypeProxy) continue;

    if (type == kSafariTypeLeaf) {
      const std::string url = SafeUrl(StrOr(f.node, {"URLString"}));
      if (url.empty() || !seen.insert(url).second) continue;
      std::string title = CleanTitle(StrOr(f.node, {"URIDictionary", "title"}));
      if (title.empty()) title = CleanTitle(StrOr(f.node, {"Title"}));
      out.push_back(Bookmark{std::move(f.path), title.empty() ? url : title, url});
      continue;
    }

    if (type != kSafariTypeList) continue;
    const Json* children = f.node->Get("Children");
    if (!children || children->type != Json::Type::kList) continue;

    const std::string raw_title = StrOr(f.node, {"Title"});
    const bool is_reading_list = f.is_top_level && raw_title == kSafariReadingListTitle;
    if (!is_reading_list && Flag(*f.node, "ShouldOmitFromUI")) continue;
    if (f.path.size() >= kMaxTreeDepth) continue;

    std::string folder_name;
    if (f.is_top_level && raw_title == kSafariBookmarksBarTitle) {
      folder_name = "Bookmarks Bar";
    } else if (f.is_top_level && raw_title == kSafariBookmarksMenuTitle) {
      folder_name = "Bookmarks Menu";
    } else if (is_reading_list) {
      folder_name = "Reading List";
    } else {
      folder_name = CleanTitle(raw_title);
      if (folder_name.empty()) folder_name = "Folder";
    }

    f.path.push_back(std::move(folder_name));
    for (size_t i = children->items.size(); i > 0; --i) {
      stack.push_back(Frame{&children->items.at(i - 1), f.path, false});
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

}  // namespace zan::arc

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_SAFARI_POLICY_H_
