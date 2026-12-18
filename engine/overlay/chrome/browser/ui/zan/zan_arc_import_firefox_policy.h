#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_FIREFOX_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_FIREFOX_POLICY_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_extra_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_policy.h"
#include "chrome/browser/ui/zan/zan_import_sources_policy.h"

// Pure C++20 Firefox-family profile discovery (`profiles.ini`), `places.sqlite` schema gating,
// bookmark tree reconstruction, and history visit classification/conversion.
// No Chromium headers so offline ASan/UBSan tests compile and run across macOS, Linux, and Windows.
namespace zan::arc {

// `places.sqlite` schema version (`PRAGMA user_version`):
// - `guid` column on `moz_bookmarks` was introduced in schema v11 (Firefox 4).
// - mozilla-central `toolkit/components/places/nsINavHistoryService.idl:912` sets `DATABASE_SCHEMA_VERSION = 89`.
inline constexpr int kMinPlacesSchemaVersion = 11;
inline constexpr int kMaxPlacesSchemaVersion = 120;
inline constexpr size_t kMaxPlacesBytes = 256u << 20;  // 256 MiB cap on places.sqlite
inline constexpr size_t kMaxProfilesIniBytes = 1u << 20;
inline constexpr size_t kMaxFirefoxProfiles = 32;

// `moz_bookmarks.type` constants (mozilla-central `nsINavBookmarksService.idl:53-55`).
inline constexpr int kMozBookmarkTypeBookmark = 1;
inline constexpr int kMozBookmarkTypeFolder = 2;
inline constexpr int kMozBookmarkTypeSeparator = 3;

// Fixed root GUIDs in `moz_bookmarks` (mozilla-central `Bookmarks.sys.mjs:122-130`).
inline constexpr std::string_view kMozRootToolbarGuid = "toolbar_____";
inline constexpr std::string_view kMozRootMenuGuid = "menu________";
inline constexpr std::string_view kMozRootUnfiledGuid = "unfiled_____";
inline constexpr std::string_view kMozRootMobileGuid = "mobile______";
inline constexpr std::string_view kMozRootTagsGuid = "tags________";

// `moz_historyvisits.visit_type` constants (mozilla-central `nsINavHistoryService.idl:929-977`).
// User-initiated transitions kept in SQL: LINK (1), TYPED (2 -> typed_count), BOOKMARK (3), RELOAD (9).
// Non-user transitions excluded: EMBED (4), REDIRECT_PERMANENT (5), REDIRECT_TEMPORARY (6), DOWNLOAD (7), FRAMED_LINK (8).
inline constexpr int kMozTransitionLink = 1;
inline constexpr int kMozTransitionTyped = 2;
inline constexpr int kMozTransitionBookmark = 3;
inline constexpr int kMozTransitionEmbed = 4;
inline constexpr int kMozTransitionRedirectPermanent = 5;
inline constexpr int kMozTransitionRedirectTemporary = 6;
inline constexpr int kMozTransitionDownload = 7;
inline constexpr int kMozTransitionFramedLink = 8;
inline constexpr int kMozTransitionReload = 9;

// Shared `places.sqlite` SQL statements used by both production (`zan_arc_import_firefox.cc`) and offline tests.
inline constexpr char kPlacesUserVersionSql[] = "PRAGMA user_version";
inline constexpr char kFirefoxBookmarksSql[] =
    "SELECT b.id, b.type, COALESCE(b.parent, 0), COALESCE(b.position, 0), COALESCE(b.title, ''), "
    "COALESCE(p.url, ''), COALESCE(b.guid, '') "
    "FROM moz_bookmarks b LEFT JOIN moz_places p ON b.fk = p.id";
inline constexpr char kFirefoxHistoryCountSql[] =
    "SELECT COUNT(DISTINCT p.id) FROM moz_places p "
    "JOIN moz_historyvisits v ON v.place_id = p.id "
    "WHERE p.hidden = 0 AND v.visit_date >= ? AND v.visit_type IN (1, 2, 3, 9) "
    "AND (p.url LIKE 'http://%' OR p.url LIKE 'https://%')";
inline constexpr char kFirefoxHistorySql[] =
    "SELECT p.url, COALESCE(p.title, ''), COUNT(v.id), "
    "SUM(CASE WHEN v.visit_type = 2 THEN 1 ELSE 0 END), MAX(v.visit_date) "
    "FROM moz_places p "
    "JOIN moz_historyvisits v ON v.place_id = p.id "
    "WHERE p.hidden = 0 AND v.visit_date >= ? AND v.visit_type IN (1, 2, 3, 9) "
    "GROUP BY p.id ORDER BY MAX(v.visit_date) DESC";

enum class FirefoxPlacesStatus {
  kOk,
  kMissing,
  kPermissionDenied,
  kUnsupportedVersion,
  kReadFailed,
};

inline bool IsPlacesSchemaVersionSupported(int version) {
  return version >= kMinPlacesSchemaVersion && version <= kMaxPlacesSchemaVersion;
}

inline std::string_view FirefoxPlacesErrorCode(FirefoxPlacesStatus status, bool for_history) {
  switch (status) {
    case FirefoxPlacesStatus::kOk:
    case FirefoxPlacesStatus::kMissing:
      return "";
    case FirefoxPlacesStatus::kPermissionDenied:
      return for_history ? "history_permission_denied" : "bookmarks_permission_denied";
    case FirefoxPlacesStatus::kUnsupportedVersion:
      return for_history ? "history_unsupported_version" : "bookmarks_unsupported_version";
    case FirefoxPlacesStatus::kReadFailed:
      return for_history ? "history_read_failed" : "bookmarks_read_failed";
  }
  return for_history ? "history_read_failed" : "bookmarks_read_failed";
}

struct FirefoxProfile {
  std::string id;    // INI section name (e.g. "Profile0"), validated by IsSafeProfileDir
  std::string name;  // display label (from Name=, else basename of Path, else id)
  std::string path;  // raw Path= value (relative to root when is_relative, else absolute local path)
  bool is_relative = true;
  bool is_default = false;
};

namespace firefox_internal {

inline std::string_view TrimIni(std::string_view s) {
  while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r')) s.remove_prefix(1);
  while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r')) s.remove_suffix(1);
  return s;
}

inline std::string NormalizeSlash(std::string_view s) {
  std::string out(s);
  for (char& c : out) {
    if (c == '\\') c = '/';
  }
  while (out.size() > 1 && out.back() == '/') out.pop_back();
  return out;
}

inline bool HasControlOrParentTraversal(std::string_view s) {
  for (size_t i = 0, start = 0; i <= s.size(); ++i) {
    if (i == s.size() || s.at(i) == '/' || s.at(i) == '\\') {
      if (s.substr(start, i - start) == "..") return true;
      start = i + 1;
    } else if (static_cast<unsigned char>(s.at(i)) < 0x20u || s.at(i) == 0x7f) {
      return true;
    }
  }
  return false;
}

inline bool IsSafeFirefoxRelativePath(std::string_view s) {
  if (s.empty() || s.size() > 512) return false;
  if (s.front() == '/' || s.front() == '\\') return false;
  if (s.size() >= 2 && s.at(1) == ':') return false;
  return !HasControlOrParentTraversal(s);
}

inline bool IsSafeFirefoxAbsolutePath(std::string_view s) {
  if (s.empty() || s.size() > 4096) return false;
  const bool drive = s.size() >= 3 && (s.at(0) | 0x20) >= 'a' && (s.at(0) | 0x20) <= 'z' && s.at(1) == ':' &&
                     (s.at(2) == '\\' || s.at(2) == '/');
  const auto sep = [&s](size_t i) { return s.size() > i && (s.at(i) == '/' || s.at(i) == '\\'); };
  if (sep(0) && sep(1)) return false;  // reject UNC / network paths
  if (!s.starts_with("/") && !drive) return false;
  return !HasControlOrParentTraversal(s);
}

inline std::string PathBasename(std::string_view s) {
  while (!s.empty() && (s.back() == '/' || s.back() == '\\')) s.remove_suffix(1);
  const size_t pos = s.find_last_of("/\\");
  return std::string(pos == std::string_view::npos ? s : s.substr(pos + 1));
}

}  // namespace firefox_internal

// Parses Firefox's `profiles.ini` (mozilla-central `toolkit/profile/nsToolkitProfileService.cpp`):
// - `[ProfileN]` sections provide `Name`, `Path`, `IsRelative` (default 1), and legacy `Default=1`.
// - `[Install<Hash>]` sections provide `Default=<path>` (takes priority over `[ProfileN]` `Default=1`;
//   a locked install section takes priority over an unlocked one).
// Returns valid profiles with the chosen default placed first (marked `is_default = true`).
inline std::vector<FirefoxProfile> ParseFirefoxProfilesIni(std::string_view content) {
  struct RawProfile {
    std::string id;
    std::string name;
    std::string path;
    bool is_relative = true;
    bool legacy_default = false;
  };
  struct RawInstall {
    std::string default_path;
    bool locked = false;
  };

  std::vector<RawProfile> raw_profiles;
  std::vector<RawInstall> raw_installs;
  std::set<std::string> seen_sections;

  enum class SectionKind { kNone, kProfile, kInstall };
  SectionKind kind = SectionKind::kNone;

  // Strip UTF-8 BOM if present.
  if (content.size() >= 3 && static_cast<unsigned char>(content.at(0)) == 0xEFu &&
      static_cast<unsigned char>(content.at(1)) == 0xBBu && static_cast<unsigned char>(content.at(2)) == 0xBFu) {
    content.remove_prefix(3);
  }

  size_t pos = 0;
  while (pos < content.size()) {
    const size_t nl = content.find('\n', pos);
    const std::string_view raw_line =
        nl == std::string_view::npos ? content.substr(pos) : content.substr(pos, nl - pos);
    pos = nl == std::string_view::npos ? content.size() : nl + 1;

    const std::string_view line = firefox_internal::TrimIni(raw_line);
    if (line.empty() || line.front() == ';' || line.front() == '#') continue;

    if (line.front() == '[' && line.back() == ']' && line.size() >= 3) {
      const std::string_view sec = firefox_internal::TrimIni(line.substr(1, line.size() - 2));
      if (sec.starts_with("Profile") && IsSafeProfileDir(sec) && raw_profiles.size() < kMaxFirefoxProfiles &&
          seen_sections.insert(std::string(sec)).second) {
        kind = SectionKind::kProfile;
        raw_profiles.push_back(RawProfile{std::string(sec), "", "", true, false});
      } else if (sec.starts_with("Install") && raw_installs.size() < kMaxFirefoxProfiles) {
        kind = SectionKind::kInstall;
        raw_installs.push_back(RawInstall{"", false});
      } else {
        kind = SectionKind::kNone;
      }
      continue;
    }

    const size_t eq = line.find('=');
    if (eq == std::string_view::npos || eq == 0) continue;
    const std::string_view key = firefox_internal::TrimIni(line.substr(0, eq));
    const std::string_view val = firefox_internal::TrimIni(line.substr(eq + 1));

    if (kind == SectionKind::kProfile && !raw_profiles.empty()) {
      RawProfile& p = raw_profiles.back();
      if (key == "Name") p.name = std::string(val);
      else if (key == "Path") p.path = std::string(val);
      else if (key == "IsRelative") p.is_relative = (val != "0");
      else if (key == "Default") p.legacy_default = (val == "1");
    } else if (kind == SectionKind::kInstall && !raw_installs.empty()) {
      RawInstall& inst = raw_installs.back();
      if (key == "Default") inst.default_path = std::string(val);
      else if (key == "Locked") inst.locked = (val == "1");
    }
  }

  std::vector<FirefoxProfile> out;
  std::vector<bool> legacy_flags;
  out.reserve(raw_profiles.size());
  legacy_flags.reserve(raw_profiles.size());

  for (const RawProfile& r : raw_profiles) {
    const bool path_ok = r.is_relative ? firefox_internal::IsSafeFirefoxRelativePath(r.path)
                                       : firefox_internal::IsSafeFirefoxAbsolutePath(r.path);
    if (!path_ok) continue;
    std::string label = CleanTitle(r.name);
    if (label.empty()) label = CleanTitle(firefox_internal::PathBasename(r.path));
    if (label.empty()) label = r.id;
    out.push_back(FirefoxProfile{r.id, std::move(label), r.path, r.is_relative, false});
    legacy_flags.push_back(r.legacy_default);
  }
  if (out.empty()) return out;

  // Choose default: locked [Install*] Default= > unlocked [Install*] Default= > [ProfileN] Default=1 > first.
  auto find_by_path = [&](std::string_view target) -> std::optional<size_t> {
    if (target.empty()) return std::nullopt;
    const std::string norm = firefox_internal::NormalizeSlash(target);
    for (size_t i = 0; i < out.size(); ++i) {
      if (firefox_internal::NormalizeSlash(out.at(i).path) == norm) return i;
    }
    return std::nullopt;
  };

  std::optional<size_t> chosen;
  for (bool want_locked : {true, false}) {
    for (const RawInstall& inst : raw_installs) {
      if (inst.locked != want_locked) continue;
      if (auto idx = find_by_path(inst.default_path)) {
        chosen = *idx;
        break;
      }
    }
    if (chosen) break;
  }
  if (!chosen) {
    for (size_t i = 0; i < legacy_flags.size(); ++i) {
      if (legacy_flags.at(i)) {
        chosen = i;
        break;
      }
    }
  }
  const size_t def_idx = chosen.value_or(0);
  out.at(def_idx).is_default = true;
  if (def_idx != 0) {
    FirefoxProfile first = std::move(out.at(def_idx));
    out.erase(out.begin() + static_cast<std::ptrdiff_t>(def_idx));
    out.insert(out.begin(), std::move(first));
  }
  return out;
}

struct MozBookmarkRow {
  int64_t id = 0;
  int type = 0;
  int64_t parent = 0;
  int position = 0;
  std::string title;
  std::string url;
  std::string guid;
};

// Rebuilds the bookmark tree from `moz_bookmarks LEFT JOIN moz_places` rows under `Other bookmarks > Imported from
// <Browser>`, matching Chromium's root-folder nesting (`Bookmarks Bar`, `Bookmarks Menu`, `Other Bookmarks`,
// `Mobile Bookmarks`). Drops `tags________`, separators, orphans, cycles, and non-http(s) URLs (`place:`,
// `javascript:`, `data:`, ...). Preserves folder hierarchy and `position` order; reuses `SafeUrl` & `CleanTitle`.
inline void BuildFirefoxBookmarks(const std::vector<MozBookmarkRow>& rows,
                                  std::set<std::string>& seen,
                                  std::vector<Bookmark>& out) {
  std::map<int64_t, const MozBookmarkRow*> by_id;
  std::map<int64_t, std::vector<const MozBookmarkRow*>> children;
  for (const MozBookmarkRow& r : rows) {
    if (r.id <= 0) continue;
    by_id[r.id] = &r;
    if (r.parent > 0) children[r.parent].push_back(&r);
  }
  for (auto& [parent_id, list] : children) {
    std::sort(list.begin(), list.end(), [](const MozBookmarkRow* a, const MozBookmarkRow* b) {
      return a->position != b->position ? a->position < b->position : a->id < b->id;
    });
  }

  auto find_root = [&](std::string_view guid) -> const MozBookmarkRow* {
    for (const MozBookmarkRow& r : rows) {
      if (r.id > 0 && r.guid == guid) return &r;
    }
    return nullptr;
  };

  struct Frame {
    int64_t id;
    std::vector<std::string> path;
  };

  std::set<int64_t> visited;
  if (const MozBookmarkRow* tags = find_root(kMozRootTagsGuid)) {
    visited.insert(tags->id);
  }

  const std::pair<std::string_view, std::string_view> roots[] = {
      {kMozRootToolbarGuid, "Bookmarks Bar"},
      {kMozRootMenuGuid, "Bookmarks Menu"},
      {kMozRootUnfiledGuid, "Other Bookmarks"},
      {kMozRootMobileGuid, "Mobile Bookmarks"},
  };

  for (const auto& [guid, root_name] : roots) {
    const MozBookmarkRow* root = find_root(guid);
    if (!root || !visited.insert(root->id).second) continue;

    std::vector<Frame> stack;
    auto push_children = [&](int64_t parent_id, const std::vector<std::string>& path) {
      const auto it = children.find(parent_id);
      if (it == children.end()) return;
      for (size_t i = it->second.size(); i > 0; --i) {
        stack.push_back(Frame{it->second.at(i - 1)->id, path});
      }
    };
    push_children(root->id, {std::string(root_name)});

    while (!stack.empty() && out.size() < kMaxImportedUrls) {
      Frame f = std::move(stack.back());
      stack.pop_back();
      if (!visited.insert(f.id).second) continue;  // cycle or duplicate reference
      const auto it = by_id.find(f.id);
      if (it == by_id.end()) continue;
      const MozBookmarkRow& node = *it->second;

      if (node.type == kMozBookmarkTypeSeparator) continue;
      if (node.type == kMozBookmarkTypeBookmark) {
        const std::string url = SafeUrl(node.url);
        if (!url.empty() && seen.insert(url).second) {
          const std::string title = CleanTitle(node.title);
          out.push_back(Bookmark{std::move(f.path), title.empty() ? url : title, url});
        }
      } else if (node.type == kMozBookmarkTypeFolder && f.path.size() < kMaxTreeDepth) {
        const std::string name = CleanTitle(node.title);
        f.path.push_back(name.empty() ? "Folder" : name);
        push_children(node.id, f.path);
      }
    }
  }
}

// Converts Firefox Places timestamp (microseconds since 1970-01-01 Unix epoch) to Chromium Windows-epoch microseconds.
inline int64_t FirefoxTimeToChromiumUs(int64_t unix_us) {
  if (unix_us <= 0 || unix_us > std::numeric_limits<int64_t>::max() - kUnixEpochUs) return 0;
  return unix_us + kUnixEpochUs;
}

inline int64_t ChromiumUsToFirefoxSinceUs(int64_t chromium_us) {
  return chromium_us > kUnixEpochUs ? chromium_us - kUnixEpochUs : 0;
}

// Normalizes and validates one Firefox history row using the exact Chromium `TakeVisit` window & URL rules.
inline std::optional<Visit> TakeFirefoxVisit(std::string_view url,
                                             std::string_view title,
                                             int64_t visits,
                                             int64_t typed,
                                             int64_t unix_us,
                                             int64_t now_chromium_us) {
  const int64_t chromium_us = FirefoxTimeToChromiumUs(unix_us);
  if (chromium_us <= 0) return std::nullopt;
  return TakeVisit(url, title, visits, typed, chromium_us, now_chromium_us);
}

}  // namespace zan::arc

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_FIREFOX_POLICY_H_
