#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_POLICY_H_

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_pinned_tab_policy.h"
#include "chrome/browser/ui/zan/zan_space_theme_policy.h"

namespace zan::arc {

// "Import from Arc": what Zan takes from Arc's files and how it maps onto Zan's store; no Chromium header (the
// offline ASan/UBSan test runs it). Shapes as Arc writes them (and Zen's ZenMigrationUtils reads them): Swift
// dictionaries as flat `[key, value, ...]` lists, the tree from `childrenIds` (else `parentID`).

inline constexpr size_t kMaxSourceBytes = 32u << 20;
inline constexpr size_t kMaxJsonDepth = 128;
inline constexpr size_t kMaxJsonNodes = 2'000'000;
inline constexpr size_t kMaxTreeDepth = 32;
inline constexpr size_t kMaxImportedUrls = 5000;
inline constexpr size_t kMaxTitleBytes = 256;
inline constexpr char kDefaultSpaceId[] = "thebrowser.company.defaultPersonalSpaceID";
inline constexpr double kCocoaEpochSeconds = 978307200.0;  // 2001-01-01, Foundation's reference date
inline constexpr std::string_view kMozLz4Magic("mozLz40\0", 8);

struct Json {
  enum class Type { kNull, kBool, kNumber, kString, kList, kDict };
  Type type = Type::kNull;
  bool boolean = false;
  double number = 0;
  std::string string;
  std::vector<std::string> keys;  // kDict: parallel to `items`
  std::vector<Json> items;        // kList elements or kDict values
  const Json* Get(std::string_view key) const {
    for (size_t i = 0; type == Type::kDict && i < keys.size(); ++i) {
      if (keys.at(i) == key) return &items.at(i);
    }
    return nullptr;
  }
  const Json* Path(std::initializer_list<std::string_view> path) const {
    const Json* at = this;
    for (std::string_view key : path) at = at ? at->Get(key) : nullptr;
    return at;
  }
  const std::string* Str() const { return type == Type::kString ? &string : nullptr; }
};

inline std::string StrOr(const Json* j, std::initializer_list<std::string_view> path) {
  const Json* at = j ? j->Path(path) : nullptr;
  return at && at->Str() ? *at->Str() : std::string();
}

// A `[key, value, key, value]` list as pairs (a trailing odd key is dropped).
inline std::vector<std::pair<const Json*, const Json*>> Pairs(const Json* list) {
  std::vector<std::pair<const Json*, const Json*>> out;
  for (size_t i = 0; list && list->type == Json::Type::kList && i + 1 < list->items.size(); i += 2) {
    out.emplace_back(&list->items.at(i), &list->items.at(i + 1));
  }
  return out;
}

// The objects of an `[id, object, ...]` list or of an object keyed by id.
inline std::vector<const Json*> Objects(const Json* v) {
  std::vector<const Json*> out;
  for (size_t i = 0; v && i < v->items.size(); ++i) {
    if (v->items.at(i).type == Json::Type::kDict) out.push_back(&v->items.at(i));
  }
  return out;
}

// `"pinned"`, `{"pinned": {}}`, `{"default": true}`, or a custom profile
// `{"custom": {"_0": {"directoryBasename": "Profile 1"}}}` (its directory).
inline std::string MarkerKey(const Json* m) {
  const std::string dir = StrOr(m, {"custom", "_0", "directoryBasename"});
  if (m && m->Str()) return *m->Str();
  if (!dir.empty()) return dir;
  return m && m->type == Json::Type::kDict && !m->keys.empty() ? m->keys.front() : "";
}

// The http(s) URL Zan keeps, or "" (javascript:, file:, data:, chrome: ...).
inline std::string SafeUrl(const std::string& raw) {
  return std::string(NormalizePinnedTabUrl(raw));
}

// `prefix` + Arc's id where it is a plain token, else + its FNV-1a in hex (as FavoriteIdForUrl): the same ids on
// every import, so a second one updates in place.
inline std::string StableId(std::string_view prefix, std::string_view raw) {
  bool plain = !raw.empty() && raw.size() <= 64;
  uint64_t h = 14695981039346656037ULL;
  for (const char c : raw) {
    plain = plain && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.');
    h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ULL;
  }
  std::string out(prefix);
  if (plain) return out.append(raw);
  for (int shift = 60; shift >= 0; shift -= 4) {
    out.push_back(std::string_view("0123456789abcdef").at((h >> shift) & 0xFu));
  }
  return out;
}

// Control characters dropped, trimmed, cut to kMaxTitleBytes on a UTF-8 lead.
inline std::string CleanTitle(std::string_view raw) {
  std::string out;
  for (const char c : raw) {
    if (static_cast<unsigned char>(c) >= 0x20u && c != 0x7f) out.push_back(c);
  }
  const size_t b = out.find_first_not_of(' ');
  out = b == std::string::npos ? "" : out.substr(b, out.find_last_not_of(' ') - b + 1);
  size_t cut = std::min(out.size(), kMaxTitleBytes);
  while (cut < out.size() && cut > 0 && (static_cast<unsigned char>(out.at(cut)) & 0xC0u) == 0x80u) --cut;
  out.resize(cut);
  return out;
}

// An item's own title, else the tab's saved one, else its URL.
inline std::string TitleOf(const Json* item, const Json* tab, const std::string& url) {
  std::string title = CleanTitle(StrOr(item, {"title"}));
  title = title.empty() ? CleanTitle(StrOr(tab, {"savedTitle"})) : title;
  return title.empty() ? url : title;
}

// A Foundation time (seconds since 2001) as ms since 1970; 0 unless it is a finite time before 2102.
inline double CocoaMs(const Json* t) {
  const double s = t && t->type == Json::Type::kNumber ? t->number : -1;
  return std::isfinite(s) && s >= 0 && s < 3.2e9 ? (s + kCocoaEpochSeconds) * 1000.0 : 0;
}

struct Tab {
  std::string id, url, title;
  double at_ms = 0;      // archived / last active, ms since 1970; 0 = unknown
  std::string space_id;  // archived tabs: the Zan space they came from
};

struct Folder {
  std::string id, name, parent_id;
  std::vector<Tab> tabs;
};

struct Space {
  std::string id, arc_id, name;  // id: "arc-" + Arc's
  SpaceTheme theme;  // no points: Arc had no colors (the Space keeps Zan's own)
  std::vector<Folder> folders;  // loose pinned tabs in "Pinned"; nested folders keep parent_id
  std::vector<Tab> today;
};

struct Plan {
  std::vector<Space> spaces;
  std::vector<Tab> favorites, archived;
  size_t pinned = 0, today = 0;
};

inline double Unit(const Json* j, std::string_view key, double fallback) {
  const Json* v = j ? j->Get(key) : nullptr;
  return v && v->type == Json::Type::kNumber && std::isfinite(v->number) ? std::clamp(v->number, 0.0, 1.0)
                                                                          : fallback;
}

// Arc's window theme as a Zan Space theme: up to 3 colors placed where Zan's editor puts their hue and lightness
// (`space_theme_position_of`), intensity and noise as intensity and grain; unset when none or invalid.
inline SpaceTheme ThemeOf(const Json* space) {
  const Json* style = space->Path({"customInfo", "windowTheme", "background", "single", "_0",
                                   "style", "color", "_0"});
  const Json* single = style ? style->Path({"blendedSingleColor", "_0"}) : nullptr;
  const Json* blend = style ? style->Path({"blendedGradient", "_0"}) : nullptr;
  std::vector<const Json*> colors = Objects(blend ? blend->Get("baseColors") : nullptr);
  for (const Json* c : Objects(blend ? blend->Get("overlayColors") : nullptr)) colors.push_back(c);
  if (single && single->Get("color")) colors = {single->Get("color")};
  const Json* info = single ? single : blend;
  const Json* modifiers = info ? info->Get("modifiers") : nullptr;
  SpaceTheme theme{{}, "auto", Unit(modifiers, "noiseFactor", 0), Unit(modifiers, "intensityFactor", 0.4)};
  for (const Json* c : colors) {
    const double r = Unit(c, "red", -1), g = Unit(c, "green", -1), b = Unit(c, "blue", -1);
    if (r < 0 || g < 0 || b < 0 || Unit(c, "alpha", 1) <= 0 || theme.points.size() >= kMaxSpaceThemePoints) {
      continue;
    }
    std::string hex = "#";
    for (const double v : {r, g, b}) {
      const int byte = static_cast<int>(v * 255.0 + 0.5);
      hex.push_back(std::string_view("0123456789ABCDEF").at(static_cast<size_t>(byte >> 4)));
      hex.push_back(std::string_view("0123456789ABCDEF").at(static_cast<size_t>(byte & 15)));
    }
    const double hi = std::max({r, g, b}), lo = std::min({r, g, b}), d = hi - lo, l = (hi + lo) / 2;
    double h = d <= 0 ? 0 : hi == r ? (g - b) / d + (g < b ? 6 : 0) : hi == g ? (b - r) / d + 2 : (r - g) / d + 4;
    if (std::none_of(theme.points.begin(), theme.points.end(),
                     [&](const SpaceThemePoint& p) { return p.color == hex; })) {
      theme.points.push_back(SpaceThemePoint{h / 6, std::clamp((0.90 - l) / 0.56, 0.0, 1.0), hex});
    }
  }
  return !theme.points.empty() && ValidateSpaceTheme(theme).empty() ? theme : SpaceTheme{{}, "auto", 0, 0};
}

namespace internal {

class Walker {
 public:
  explicit Walker(const Json& container) {
    for (const Json* item : Objects(container.Get("items"))) {
      const std::string id = StrOr(item, {"id"}), parent = StrOr(item, {"parentID"});
      if (!id.empty()) items_.emplace(id, item);
      if (!id.empty() && !parent.empty()) by_parent_[parent].push_back(item);
    }
  }
  // The pinned tree under `id` preserving nested folder parent_id, loose tabs first in "Pinned".
  // Empty leaf folders are dropped, while empty parent folders that hold non-empty descendants stay.
  std::vector<Folder> Folders(const std::string& id, const std::string& space_key) {
    std::vector<Folder> out = {Folder{StableId("arc-pinned-", space_key), "Pinned", "", {}}};
    Walk(id, 0, "", 0, out);
    std::vector<bool> keep(out.size(), false);
    std::set<std::string> kept_parents;
    for (size_t i = out.size(); i-- > 0;) {
      if (!out.at(i).tabs.empty() || kept_parents.contains(out.at(i).id)) {
        keep.at(i) = true;
        if (!out.at(i).parent_id.empty()) kept_parents.insert(out.at(i).parent_id);
      }
    }
    std::vector<Folder> kept;
    kept.reserve(out.size());
    for (size_t i = 0; i < out.size(); ++i) {
      if (keep.at(i)) kept.push_back(std::move(out.at(i)));
    }
    return kept;
  }
  std::vector<Tab> Tabs(const std::string& id) {
    std::vector<Folder> out(1);
    Walk(id, 0, "", 0, out);
    return std::move(out.front().tabs);
  }

 private:
  std::vector<const Json*> Children(const std::string& id) const {
    std::vector<const Json*> out;
    const auto it = items_.find(id);
    const Json* ids = it == items_.end() ? nullptr : it->second->Get("childrenIds");
    for (size_t i = 0; ids && ids->type == Json::Type::kList && i < ids->items.size(); ++i) {
      const std::string* child = ids->items.at(i).Str();
      if (const auto c = child ? items_.find(*child) : items_.end(); c != items_.end()) out.push_back(c->second);
    }
    const auto p = by_parent_.find(id);
    return out.empty() && p != by_parent_.end() ? p->second : out;
  }
  void Walk(const std::string& id, size_t folder, const std::string& parent_folder_id, size_t depth,
            std::vector<Folder>& out) {
    if (depth > kMaxTreeDepth) return;
    for (const Json* item : Children(id)) {
      const std::string item_id = StrOr(item, {"id"});
      if (!seen_.insert(item_id).second) continue;  // a cycle, or one item under two parents
      const Json* data = item->Get("data");
      if (const Json* tab = data ? data->Get("tab") : nullptr) {
        std::string url = SafeUrl(StrOr(tab, {"savedURL"}));
        url = url.empty() ? SafeUrl(StrOr(tab, {"currentURL"})) : url;
        if (!url.empty() && urls_++ < kMaxImportedUrls) {  // unsafe URLs and what is past the cap left out
          out.at(folder).tabs.push_back(Tab{StableId("arc-", item_id), url, TitleOf(item, tab, url),
                                            CocoaMs(tab->Get("timeLastActiveAt")), ""});
        }
        Walk(item_id, folder, parent_folder_id, depth + 1, out);  // a tab's own children follow it
      } else if (data && data->Get("list")) {
        const std::string name = CleanTitle(StrOr(item, {"title"}));
        const std::string fid = StableId("arc-", item_id);
        out.push_back(Folder{fid, name.empty() ? "Folder" : name, parent_folder_id, {}});
        Walk(item_id, out.size() - 1, fid, depth + 1, out);
      } else {
        Walk(item_id, folder, parent_folder_id, depth + 1, out);  // split views and the like
      }
    }
  }
  std::map<std::string, const Json*> items_;
  std::map<std::string, std::vector<const Json*>> by_parent_;
  std::set<std::string> seen_;
  size_t urls_ = 0;
};

inline std::string ContainerOf(const Json* space, std::string_view kind) {
  for (const char* field : {"containerIDs", "newContainerIDs"}) {
    for (const auto& [key, value] : Pairs(space->Get(field))) {
      if (MarkerKey(key) == kind && value->Str()) return *value->Str();
    }
  }
  return {};
}

}  // namespace internal

// StorableSidebar.json -> plan: the container after the `{"global": {}}` marker (Little Arc's are skipped).
inline Plan ParseSidebar(const Json& root) {
  Plan plan;
  const Json* containers = root.Path({"sidebar", "containers"});
  const Json* main = nullptr;
  for (size_t i = 0; containers && i + 1 < containers->items.size() && !main; ++i) {
    main = containers->items.at(i).Get("global") ? &containers->items.at(i + 1) : nullptr;
  }
  if (!main || !main->Get("spaces")) return plan;
  internal::Walker walker(*main);
  const Json* top_apps = main->Get("topAppsContainerIDs");
  if (Pairs(top_apps).empty()) top_apps = root.Path({"sidebarSyncState", "container", "value", "topAppsContainerIDs"});
  std::set<std::string> fav_urls;
  for (const auto& [profile, id] : Pairs(top_apps)) {  // every Arc profile's
    for (Tab& tab : walker.Tabs(id->Str() ? *id->Str() : "")) {
      if (fav_urls.insert(tab.url).second) plan.favorites.push_back(std::move(tab));
    }
  }
  for (const Json* space : Objects(main->Get("spaces"))) {
    const std::string arc_id = StrOr(space, {"id"});
    if (arc_id.empty()) continue;
    Space s{StableId("arc-", arc_id), arc_id, CleanTitle(StrOr(space, {"title"})), ThemeOf(space), {}, {}};
    if (s.name.empty()) {
      s.name = arc_id == kDefaultSpaceId ? "Personal" : "Space " + std::to_string(plan.spaces.size() + 1);
    }
    s.folders = walker.Folders(internal::ContainerOf(space, "pinned"), arc_id);
    s.today = walker.Tabs(internal::ContainerOf(space, "unpinned"));
    for (const Folder& f : s.folders) plan.pinned += f.tabs.size();
    plan.today += s.today.size();
    plan.spaces.push_back(std::move(s));
  }
  return plan;
}

// StorableArchiveItems.json: tabs Arc archived out of the spaces in `plan`, and out of Little Arc (in no Space).
inline void AddArchive(const Json& root, Plan& plan) {
  std::map<std::string, std::string> spaces;
  for (const Space& s : plan.spaces) spaces.emplace(s.arc_id, s.id);
  for (const Json* item : Objects(root.Get("items"))) {
    const auto s = spaces.find(StrOr(item, {"source", "space", "_0"}));
    const bool little = item->Path({"source", "littleArc"}) != nullptr;  // Little Arc's: in no Space
    const double ms = CocoaMs(item->Get("archivedAt"));
    const Json* tab = item->Path({"sidebarItem", "data", "tab"});
    const std::string url = SafeUrl(StrOr(tab, {"savedURL"}));
    if ((s == spaces.end() && !little) || ms <= 0 || url.empty() || plan.archived.size() >= kMaxImportedUrls) continue;
    plan.archived.push_back(Tab{StableId("arc-a-", url + "\n" + std::to_string(ms)), url,
                                TitleOf(item->Get("sidebarItem"), tab, url), ms, s == spaces.end() ? "" : s->second});
  }
}

struct Bookmark {
  std::vector<std::string> path;  // folder names under "Imported from Arc"
  std::string title, url;
};

// A Chromium `Bookmarks` file: each http(s) bookmark with its folders; a URL already `seen` is skipped.
inline void AddBookmarks(const Json& root, std::set<std::string>& seen, std::vector<Bookmark>& out) {
  std::vector<std::pair<const Json*, std::vector<std::string>>> stack;
  const Json* roots = root.Get("roots");
  for (size_t i = roots && roots->type == Json::Type::kDict ? roots->items.size() : 0; i > 0; --i) {
    stack.emplace_back(&roots->items.at(i - 1), std::vector<std::string>());
  }
  while (!stack.empty() && out.size() < kMaxImportedUrls) {
    auto [node, path] = std::move(stack.back());
    stack.pop_back();
    const std::string name = CleanTitle(StrOr(node, {"name"}));
    const Json* children = node->Get("children");
    if (StrOr(node, {"type"}) == "url") {
      const std::string url = SafeUrl(StrOr(node, {"url"}));
      if (!url.empty() && seen.insert(url).second) out.push_back(Bookmark{path, name.empty() ? url : name, url});
    } else if (children && children->type == Json::Type::kList && path.size() < kMaxTreeDepth) {
      path.push_back(name.empty() ? "Folder" : name);
      for (size_t i = children->items.size(); i > 0; --i) stack.emplace_back(&children->items.at(i - 1), path);
    }
  }
}

// The preferences taken from Arc's Chromium profile, each value checked (applied only over a default value).
enum class PrefKind { kBool, kFontSize, kLanguages, kDictionaries, kDirectory };
inline constexpr std::pair<const char*, PrefKind> kPrefRules[] = {
    {"download.default_directory", PrefKind::kDirectory}, {"download.prompt_for_download", PrefKind::kBool},
    {"intl.accept_languages", PrefKind::kLanguages}, {"spellcheck.dictionaries", PrefKind::kDictionaries},
    {"browser.enable_spellchecking", PrefKind::kBool}, {"translate.enabled", PrefKind::kBool},
    {"enable_do_not_track", PrefKind::kBool}, {"webkit.webprefs.default_font_size", PrefKind::kFontSize},
    {"webkit.webprefs.default_fixed_font_size", PrefKind::kFontSize},
};

inline bool IsLanguageCode(std::string_view s) {
  bool ok = s.size() >= 2 && s.size() <= 35;
  for (const char c : s) {
    ok = ok && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-');
  }
  return ok;
}

inline bool PrefValueOk(PrefKind kind, const Json& v) {
  bool ok = false;
  switch (kind) {
    case PrefKind::kBool:
      return v.type == Json::Type::kBool;
    case PrefKind::kFontSize:
      return v.type == Json::Type::kNumber && v.number >= 6 && v.number <= 72 &&
             v.number == static_cast<int>(v.number);
    case PrefKind::kDirectory: {  // local absolute ("/..." or "C:\..."): no UNC host, no "..", no controls
      const std::string_view s = v.string;
      const bool drive = s.size() >= 3 && (s.at(0) | 0x20) >= 'a' && (s.at(0) | 0x20) <= 'z' &&
                         s.at(1) == ':' && (s.at(2) == '\\' || s.at(2) == '/');
      const auto sep = [&s](size_t i) { return s.size() > i && (s.at(i) == '/' || s.at(i) == '\\'); };
      ok = v.Str() && s.size() <= 4096 && !(sep(0) && sep(1)) &&
           (s.starts_with("/") || drive);
      for (size_t i = 0, start = 0; ok && i <= s.size(); ++i) {
        if (i == s.size() || s.at(i) == '/' || s.at(i) == '\\') {
          ok = s.substr(start, i - start) != "..";
          start = i + 1;
        } else {
          ok = static_cast<unsigned char>(s.at(i)) >= 0x20u && s.at(i) != 0x7f;
        }
      }
      return ok;
    }
    case PrefKind::kDictionaries:
      ok = v.type == Json::Type::kList && v.items.size() <= 32;
      for (const Json& d : v.items) ok = ok && d.Str() && IsLanguageCode(d.string);
      return ok;
    case PrefKind::kLanguages:
      ok = v.Str() && !v.string.empty() && v.string.size() <= 512;
      for (std::string_view rest = v.string; ok && !rest.empty();) {
        const size_t comma = rest.find(',');
        ok = IsLanguageCode(rest.substr(0, comma));
        rest = comma == std::string_view::npos ? "" : rest.substr(comma + 1);
      }
      return ok && v.string.back() != ',';
  }
  return false;
}

struct Pref {
  std::string path;
  PrefKind kind;
  Json value;
};

inline std::vector<Pref> ParsePreferences(const Json& root) {
  std::vector<Pref> out;
  for (const auto& [path, kind] : kPrefRules) {
    const Json* at = &root;
    for (std::string_view rest(path); at && !rest.empty();) {
      const size_t dot = rest.find('.');
      at = at->Get(rest.substr(0, dot));
      rest = dot == std::string_view::npos ? "" : rest.substr(dot + 1);
    }
    if (at && PrefValueOk(kind, *at)) out.push_back(Pref{path, kind, *at});
  }
  return out;
}

// Preserve the five original defaults. New categories require an explicit opt-in.
struct Kinds {
  bool spaces = true, favorites = true, bookmarks = true, archive = true, settings = true;
  bool boosts = false, atc_rules = false, search_engines = false;
};

// Keeps only the kinds asked for. Today tabs go with the archive (to Zan's Archive); without Spaces no Space or folder
// is written and archived tabs name none.
inline void KeepOnly(const Kinds& k, Plan& plan, std::vector<Bookmark>& marks, std::vector<Pref>& prefs) {
  for (Space& s : plan.spaces) {
    for (const Tab& t : s.today) plan.archived.push_back(Tab{t.id, t.url, t.title, t.at_ms, s.id});
    s.today.clear();
  }
  if (!k.archive) plan.archived.clear();
  if (!k.spaces) {
    for (Tab& t : plan.archived) t.space_id.clear();
    plan.spaces.clear();
  }
  if (!k.favorites) plan.favorites.clear();
  if (!k.bookmarks) marks.clear();
  if (!k.settings) prefs.clear();
}

}  // namespace zan::arc

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_POLICY_H_
