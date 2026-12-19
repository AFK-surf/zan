#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_EXTRA_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_EXTRA_POLICY_H_

#include <algorithm>
#include <cmath>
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

namespace zan::arc {

inline constexpr size_t kMaxHistory = 5000;
inline constexpr size_t kMaxHistoryRowsRead = 200'000;
inline constexpr int64_t kHistoryDays = 90;  // what Chromium's history keeps (older visits are dropped on add)
inline constexpr size_t kMaxExtensions = 200;
inline constexpr size_t kMaxExtensionInstalls = 50;
inline constexpr int64_t kDayUs = 86'400'000'000;
inline constexpr int64_t kUnixEpochUs = 11'644'473'600'000'000;  // 1970-01-01 in µs since 1601-01-01 (Chromium's)
inline constexpr std::string_view kWebstoreUpdateUrl = "https://clients2.google.com/service/update2/crx";

// A JSON number as an integer: 0 unless finite and within ±2^53.
inline int64_t Int(const Json* j) {
  const double v = j && j->type == Json::Type::kNumber ? j->number : 0;
  return std::isfinite(v) && std::abs(v) <= 9007199254740992.0 ? static_cast<int64_t>(v) : 0;
}

// Chromium's extension id: 32 letters a-p.
inline bool IsExtensionId(std::string_view id) {
  return id.size() == 32 && std::all_of(id.begin(), id.end(), [](char c) { return c >= 'a' && c <= 'p'; });
}

struct Extension {
  std::string id, name;
  std::string path;  // its folder under the profile's Extensions (for its manifest's name when the prefs have none)
};

inline bool Flag(const Json& e, std::string_view key) {
  const Json* v = e.Get(key);
  return v && v->type == Json::Type::kBool && v->boolean;
}

// `extensions.settings` of a Secure Preferences / Preferences file (Arc keeps them in the first): what the person
// installed from the Chrome Web Store and kept on. Component, unpacked, external, policy, default/OEM, disabled and
// emptied (`{}`) entries are left out. `state` is often missing (on) and `active_bit` is a usage bit, not a switch.
inline void AddExtensions(const Json& prefs, std::vector<Extension>& out) {
  const Json* settings = prefs.Path({"extensions", "settings"});
  for (size_t i = 0; settings && settings->type == Json::Type::kDict && i < settings->items.size(); ++i) {
    const std::string& id = settings->keys.at(i);
    const Json& e = settings->items.at(i);
    const int64_t flags = Int(e.Get("creation_flags"));
    const std::string update = StrOr(&e, {"manifest", "update_url"});
    const bool cws = Int(e.Get("location")) == 1 &&                            // kInternal
                     ((flags & (1 << 3)) != 0 || Flag(e, "from_webstore")) &&  // FROM_WEBSTORE
                     (update == kWebstoreUpdateUrl || update == "http://clients2.google.com/service/update2/crx");
    const bool by_default =
        (flags & ((1 << 7) | (1 << 10))) != 0 || Flag(e, "was_installed_by_default") || Flag(e, "was_installed_by_oem");
    const Json* reasons = e.Get("disable_reasons");
    const Json* state = e.Get("state");  // older Chromium: 0 off, 1 on, 2 uninstalled
    const bool enabled =
        (!reasons || (reasons->type == Json::Type::kList ? reasons->items.empty() : Int(reasons) == 0)) &&
        (!state || (Int(state) != 0 && Int(state) != 2));
    if (!IsExtensionId(id) || !cws || by_default || !enabled) continue;
    std::string name = CleanTitle(StrOr(&e, {"manifest", "name"}));
    out.push_back(Extension{id, name.starts_with("__MSG_") ? std::string() : name, StrOr(&e, {"path"})});
  }
}

// Arc's profile folders, from Local State's `profile.info_cache` ("Default", "Profile 1", ...); "Default" alone when
// it lists none. Only plain folder names.
inline std::vector<std::string> ProfileDirs(const Json* local_state) {
  const Json* cache = local_state ? local_state->Path({"profile", "info_cache"}) : nullptr;
  std::set<std::string> dirs;
  for (size_t i = 0; cache && cache->type == Json::Type::kDict && i < cache->keys.size(); ++i) {
    const std::string& d = cache->keys.at(i);
    if (!d.empty() && d.size() <= 64 && d.front() != '.' && dirs.size() < 32 &&
        std::all_of(d.begin(), d.end(), [](char c) {
          return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ' || c == '_' ||
                 c == '-';
        })) {
      dirs.insert(d);
    }
  }
  return dirs.empty() ? std::vector<std::string>{"Default"} : std::vector<std::string>(dirs.begin(), dirs.end());
}

inline std::string Lower(std::string_view s) {
  std::string out(s);
  for (char& c : out) c = (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
  return out;
}

// A manifest's name, a `__MSG_key__` one looked up (case-insensitively) in its default locale's messages.json.
inline std::string LocalizedName(const Json& manifest, const Json* messages) {
  const std::string name = StrOr(&manifest, {"name"});
  if (!name.starts_with("__MSG_") || !name.ends_with("__") || name.size() <= 8) return CleanTitle(name);
  const std::string key = Lower(std::string_view(name).substr(6, name.size() - 8));
  for (size_t i = 0; messages && messages->type == Json::Type::kDict && i < messages->keys.size(); ++i) {
    if (Lower(messages->keys.at(i)) == key) return CleanTitle(StrOr(&messages->items.at(i), {"message"}));
  }
  return "";
}

// A folder name Chromium gives a locale ("en", "pt_BR"), safe as a path part.
inline bool IsLocaleDir(std::string_view s) {
  return s.size() >= 2 && s.size() <= 16 && std::all_of(s.begin(), s.end(), [](char c) {
           return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c == '-';
         });
}

// One entry per id (the first seen), named (else by id), sorted by name, at most kMaxExtensions.
inline std::vector<Extension> FinishExtensions(std::vector<Extension> in) {
  std::set<std::string> seen;
  std::vector<Extension> out;
  for (Extension& e : in) {
    if (!seen.insert(e.id).second) continue;
    if (e.name.empty()) e.name = e.id;
    out.push_back(std::move(e));
  }
  std::sort(out.begin(), out.end(), [](const Extension& a, const Extension& b) {
    const std::string x = Lower(a.name), y = Lower(b.name);
    return x != y ? x < y : a.id < b.id;
  });
  if (out.size() > kMaxExtensions) out.resize(kMaxExtensions);
  return out;
}

// The ids `arcImportExtensions` may queue: every one valid, repeats dropped, at most kMaxExtensionInstalls.
inline std::string CheckInstallIds(std::vector<std::string>& ids) {
  std::set<std::string> seen;
  std::vector<std::string> out;
  for (std::string& id : ids) {
    if (!IsExtensionId(id)) return "invalid_extension_id";
    if (seen.insert(id).second) out.push_back(std::move(id));
  }
  ids = std::move(out);
  return ids.size() > kMaxExtensionInstalls ? "too_many_extensions" : "";
}

struct Visit {
  std::string url, title;
  int visits = 1, typed = 0;
  int64_t time_us = 0;  // µs since 1601-01-01
};

// A row of Arc's `urls` table Zan keeps: http(s), last visited within kHistoryDays and not after tomorrow.
inline std::optional<Visit> TakeVisit(std::string_view url,
                                      std::string_view title,
                                      int64_t visits,
                                      int64_t typed,
                                      int64_t time_us,
                                      int64_t now_us) {
  const std::string safe = SafeUrl(std::string(url));
  if (safe.empty() || now_us <= kUnixEpochUs || time_us < now_us - kHistoryDays * kDayUs || time_us > now_us + kDayUs) {
    return std::nullopt;
  }
  const std::string clean = CleanTitle(title);
  return Visit{safe, clean.empty() ? safe : clean, static_cast<int>(std::clamp<int64_t>(visits, 1, 1'000'000)),
               static_cast<int>(std::clamp<int64_t>(typed, 0, 1'000'000)), time_us};
}

// Only JSON booleans count. Preserve the five original defaults for old callers.
struct Selection {
  Kinds core;
  bool history, passwords, cookies = false, local_storage = false, indexed_db = false, site_permissions = false,
       addresses = false, form_history = false, open_tabs = false;
};

template <class FindBool>
Selection Select(FindBool get) {
  const bool cookies = get("cookies").value_or(false);
  return {{get("spaces").value_or(true), get("favorites").value_or(true), get("bookmarks").value_or(true),
           get("archive").value_or(true), get("settings").value_or(true), get("boosts").value_or(false),
           get("atcRules").value_or(false), get("searchEngines").value_or(false)},
          get("history").value_or(false),
          get("passwords").value_or(false),
          cookies,
          get("localStorage").value_or(cookies),
          get("indexedDb").value_or(cookies),
          get("sitePermissions").value_or(false),
          get("addresses").value_or(false),
          get("formHistory").value_or(false),
          get("openTabs").value_or(false)};
}

// The three pointers are resolved from weak references at delivery time. A
// replacement profile can share the old profile ID without owning its result.
template <class Profile>
bool CanReply(bool run, Profile* active, Profile* source, Profile* target) {
  Profile* owner = run ? target : source;
  return owner && owner == active && !owner->ShutdownStarted();
}

struct QueryResult {
  bool complete;
  size_t rows;
  int code;
  bool Retry() const {
    const int primary = code & 0xff;
    // SQLITE_BUSY / SQLITE_LOCKED, or a read-only open that cannot recover, lock or roll back Arc's live journal
    // (SQLITE_READONLY_RECOVERY / _CANTLOCK / _ROLLBACK / _CANTINIT).
    return !complete && rows == 0 &&
           (primary == 5 || primary == 6 || code == 264 || code == 520 || code == 776 || code == 1288);
  }
};

template <class Run, class Copy>
bool ReadWithFallback(Run run, Copy copy) {
  const QueryResult first = run(false);
  return first.complete || (first.Retry() && copy() && run(true).complete);
}

// The target's most recent visit is the persistent per-URL watermark. Read it and
// verify new visits on the same history sequence as the write, across windows.
template <class Rows, class Latest, class Write>
int ImportVisits(const Rows& rows, Latest latest, Write write, std::string& error) {
  Rows fresh;
  for (const auto& row : rows) {
    const auto time = latest(row);
    if (!time)
      error = "history_lookup_failed";
    else if (*time < row.last_visit())
      fresh.push_back(row);
  }
  if (fresh.empty()) return 0;
  write(fresh);
  int count = 0;
  for (const auto& row : fresh) {
    if (latest(row) == row.last_visit())
      ++count;
    else
      error = "history_write_failed";
  }
  return count;
}

// Bound manifest and locale reads across all profiles and both preference files.
template <class Resolve>
void AppendUnique(std::vector<Extension>& found, std::vector<Extension>& out, Resolve resolve) {
  for (auto& e : found) {
    if (out.size() >= kMaxExtensions) break;
    if (std::ranges::any_of(out, [&](const Extension& x) { return x.id == e.id; })) continue;
    if (e.name.empty() && !e.path.empty()) resolve(e);
    out.push_back(std::move(e));
  }
}

inline bool Offered(const std::set<std::string>& preview, const std::vector<std::string>& ids) {
  return std::ranges::all_of(ids, [&](const auto& id) { return preview.contains(id); });
}

struct Outcome {
  bool done = false, failed = false, changed = false;
  void Record(std::string_view status, int count) {
    done |= status == "done";
    failed |= status == "error";
    changed |= count > 0;
  }
  bool Partial() const { return failed && (done || changed); }
  bool Dismiss() const { return done && !failed; }
};

// Terminal statuses a category may end an import run with.
inline bool IsTerminalProgressStatus(std::string_view status) {
  return status == "done" || status == "error" || status == "skipped" || status == "denied";
}

// Returns categories from `expected` that have no terminal status in `statuses` (missing or still "running"),
// preserving `expected`'s order. Used by `FinishRun()` so no category is dereferenced missing or left hanging.
inline std::vector<std::string_view> MissingTerminalCategories(
    const std::vector<std::string_view>& expected,
    const std::map<std::string, std::string>& statuses) {
  std::vector<std::string_view> missing;
  for (std::string_view cat : expected) {
    const auto it = statuses.find(std::string(cat));
    if (it == statuses.end() || !IsTerminalProgressStatus(it->second)) {
      missing.push_back(cat);
    }
  }
  return missing;
}

}  // namespace zan::arc

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_EXTRA_POLICY_H_
