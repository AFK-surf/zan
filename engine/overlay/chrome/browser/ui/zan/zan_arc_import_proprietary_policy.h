#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_PROPRIETARY_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_PROPRIETARY_POLICY_H_

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_policy.h"
#include "chrome/browser/ui/zan/zan_boost_policy.h"

namespace zan::arc::assets {

inline constexpr size_t kMaxBoostDirs = 256;
inline constexpr size_t kMaxBoostFile = 256 * 1024;
inline constexpr size_t kMaxBoostBytes = 4 * 1024 * 1024;
inline constexpr size_t kMaxSearchEngines = 500;

inline bool Clean(std::string_view s, size_t limit) {
  return !s.empty() && s.size() <= limit && boost_detail::Trim(s) == s &&
         std::none_of(s.begin(), s.end(), [](unsigned char c) { return c < 32 || c == 127; });
}

// Never resolve paths supplied by a manifest, even if they look relative.
inline bool BoostFile(std::string_view leaf, bool link, int64_t size) {
  return !link && size > 0 && size <= static_cast<int64_t>(kMaxBoostFile) &&
         (leaf == "boost.config.json" || leaf == "manifest.json" || leaf == "styles.css");
}

inline bool Stylesheet(std::string_view path) {
  return path == "styles.css" || path == "./styles.css";
}

inline std::string BoostHost(std::string_view match) {
  if (match.size() > kMaxBoostUrlBytes || match.find_first_of("@\\") != match.npos) return {};
  // Zan can represent only a single host, never a wildcard across sites.
  if (match.starts_with("*://")) return NormalizeBoostHost("https" + std::string(match.substr(1)));
  return HasHttpOrHttpsScheme(match) ? NormalizeBoostHost(match) : std::string();
}

using Boosts = std::map<std::string, BoostConfig>;

inline void AddBoost(const Json& config, const Json& manifest, std::string_view css,
                     Boosts& out, size_t& bytes) {
  const Json* style = config.Path({"components", "contentStylesheet"});
  const Json* scripts = manifest.Get("content_scripts");
  if (!Stylesheet(StrOr(style, {"path"})) || !scripts || scripts->type != Json::Type::kList) return;
  auto enabled = [](const Json* v) { return v && v->type == Json::Type::kBool && v->boolean; };
  BoostConfig boost;
  boost.enabled = enabled(config.Get("extensionEnabled")) && enabled(style->Get("enabled"));
  boost.custom_css = boost_detail::TruncateUtf8Safe(css, kMaxBoostCustomCssBytes);
  if (boost.custom_css.empty()) return;
  for (const Json& script : scripts->items) {
    const Json* files = script.Get("css");
    const Json* matches = script.Get("matches");
    if (!files || files->type != Json::Type::kList || !matches || matches->type != Json::Type::kList ||
        !std::any_of(files->items.begin(), files->items.end(),
                     [](const Json& file) { return file.Str() && Stylesheet(file.string); })) continue;
    for (const Json& match : matches->items) {
      if (out.size() >= kMaxBoostDirs || bytes + boost.custom_css.size() > kMaxBoostBytes) return;
      if (!match.Str()) continue;
      boost.host = BoostHost(match.string);
      if (!boost.host.empty() && out.try_emplace(boost.host, boost).second) bytes += boost.custom_css.size();
    }
  }
}

struct Route {
  std::string id, space;
  struct Component { std::string id, pattern; };
  std::vector<Component> components;
};

// Keep a rule whole. Dropping an unsupported condition could broaden it.
inline std::vector<Route> Routes(const Json& root) {
  std::vector<Route> out;
  std::set<std::string> ids;
  const Json* rules = root.Get("rules");
  if (!rules || rules->type != Json::Type::kList) return out;
  for (const Json& rule : rules->items) {
    if (out.size() >= 500) break;
    const std::string id = StrOr(&rule, {"id"});
    const std::string dest = StrOr(&rule, {"destination", "space", "_0", "space", "_0"});
    const Json* src = rule.Get("sourceComponents");
    if (!Clean(id, 256) || !Clean(dest, 256) || !src || src->type != Json::Type::kList ||
        src->items.empty() || src->items.size() > 32) continue;
    Route r{StableId("arc-atc-", id), StableId("arc-", dest), {}};
    for (const Json& c : src->items) {
      const Json* match = c.Path({"componentType", "urlMatch"});
      const Json* contains = match ? match->Path({"_0", "contains"}) : nullptr;
      const std::string cid = StrOr(&c, {"id"}), pattern = StrOr(match, {"_1"});
      if (!contains || contains->type != Json::Type::kDict || !Clean(cid, 256) ||
          !Clean(pattern, 2048)) break;
      r.components.push_back({cid, pattern});
    }
    if (r.components.size() == src->items.size() && ids.insert(r.id).second) out.push_back(std::move(r));
  }
  return out;
}

inline std::set<std::string> Profiles(const Json* state) {
  const Json* cache = state ? state->Path({"profile", "info_cache"}) : nullptr;
  std::set<std::string> out;
  if (cache && cache->type == Json::Type::kDict) {
    for (const auto& name : cache->keys) {
      if (Clean(name, 128) && name.front() != '.' && name.back() != '.' &&
          name.find("..") == name.npos && name.find_first_of("/\\:*?\"<>|") == name.npos) out.insert(name);
    }
  }
  if (out.empty()) out.insert("Default");
  return out;
}

struct Engine {
  std::string keyword, name, url;
};

inline bool CustomSearch(int64_t prepopulate_id, const Engine& e, int64_t is_active) {
  if (prepopulate_id != 0 || is_active != 1 || !Clean(e.keyword, 256) || !Clean(e.url, kMaxPinnedTabUrlBytes) ||
      !HasHttpOrHttpsScheme(e.url) || e.url.find_first_of(" \\") != e.url.npos) return false;
  const std::string_view rest = std::string_view(e.url).substr(e.url.find("://") + 3);
  return rest.find_first_of("/?#") != 0 && rest.substr(0, rest.find_first_of("/?#")).find('@') == rest.npos;
}

// A site search saved as `%s` is a fixed URL to Chromium, which substitutes
// only `{searchTerms}`: typing its keyword (often the host) would open the
// literal template instead of the site.
inline std::string SearchUrlTemplate(std::string url) {
  constexpr std::string_view kTerms = "{searchTerms}";
  if (url.find(kTerms) != url.npos) return url;
  for (size_t at = url.find("%s"); at != url.npos; at = url.find("%s", at + kTerms.size()))
    url.replace(at, 2, kTerms);
  return url;
}

inline bool CanAddSearch(size_t count, bool exists) {
  return !exists && count < kMaxSearchEngines;
}

// Decode a scalar only in its shortest UTF-8 form. Permit one emoji cluster,
// including flags, skin tones, keycaps and joined family/profession glyphs.
inline bool Emoji(std::string_view s) {
  if (s.empty() || s.size() > 64) return false;
  int count = 0;
  bool need_base = true, flag = false, key = false;
  while (!s.empty()) {
    const auto b = static_cast<unsigned char>(s.front());
    s.remove_prefix(1);
    int n = b < 128 ? 0 : b < 194 ? -1 : b < 224 ? 1 : b < 240 ? 2 : b < 245 ? 3 : -1;
    if (++count > 16 || n < 0 || s.size() < static_cast<size_t>(n)) return false;
    int cp = n == 0 ? b : b & (63 >> n);
    for (int i = 0; i < n; ++i) {
      const auto c = static_cast<unsigned char>(s.front());
      if ((c & 192) != 128) return false;
      cp = (cp << 6) | (c & 63);
      s.remove_prefix(1);
    }
    if ((n == 2 && cp < 2048) || (n == 3 && cp < 65536)) return false;
    if (flag) return cp >= 0x1f1e6 && cp <= 0x1f1ff && s.empty();
    if (key && cp != 0xfe0f) return cp == 0x20e3 && s.empty();
    if (cp == 0x200d && !need_base) {
      need_base = true;
    } else if (cp == 0xfe0f || cp == 0xfe0e || (cp >= 0x1f3fb && cp <= 0x1f3ff)) {
      if (need_base) return false;
    } else {
      if (!need_base) return false;
      key = (cp >= '0' && cp <= '9') || cp == '#' || cp == '*';
      flag = cp >= 0x1f1e6 && cp <= 0x1f1ff;
      if (!key && !(cp >= 0x1f000 && cp <= 0x1faff) && !(cp >= 0x2190 && cp <= 0x2bff) &&
          cp != 0xa9 && cp != 0xae && cp != 0x203c && cp != 0x2049 && cp != 0x2122 &&
          cp != 0x2139 && cp != 0x3030 && cp != 0x303d && cp != 0x3297 && cp != 0x3299) return false;
      need_base = false;
    }
  }
  return !need_base && !key && !flag;
}

inline std::string SpaceIcon(const Json& space) {
  const Json* type = space.Path({"customInfo", "iconType"});
  const std::string emoji = StrOr(type, {"emoji_v2"});
  if (Emoji(emoji)) return emoji;
  std::string name = StrOr(type, {"icon"});
  for (std::string_view suffix : {".fill", ".circle"}) {
    if (name.ends_with(suffix)) name.resize(name.size() - suffix.size());
  }
  constexpr std::pair<std::string_view, std::string_view> names[] = {
      {"house", "home"}, {"heart", "heart"}, {"star", "star"}, {"bolt", "zap"}, {"bell", "bell"},
      {"bookmark", "bookmark"}, {"folder", "folder"}, {"globe", "globe"}, {"moon", "moon"},
      {"sun.max", "sun"}, {"code", "code"}, {"chevron.left.forwardslash.chevron.right", "code"},
      {"camera", "camera"}, {"square.stack", "layers"}, {"sparkles", "sparkles"}, {"tray", "inbox"},
      {"clock", "clock"}, {"envelope", "mail"}, {"bubble.left", "chat"}, {"message", "chat"},
      {"calendar", "calendar"}, {"server.rack", "server"}, {"key", "key"}, {"tag", "tag"},
      {"person.2", "users"}, {"person.3", "users"}, {"video", "video"}, {"photo", "image"},
      {"mic", "mic"}, {"terminal", "terminal"}, {"paintbrush", "palette"}, {"paintpalette", "palette"},
      {"paperplane", "send"}, {"lock", "lock"}};
  for (auto [symbol, icon] : names) {
    if (name == symbol) return "icon:" + std::string(icon);
  }
  return {};
}

inline std::map<std::string, std::string> Icons(const Json& root) {
  std::map<std::string, std::string> out;
  const Json* list = root.Path({"sidebar", "containers"});
  for (size_t i = 0; list && i + 1 < list->items.size(); ++i) {
    if (!list->items.at(i).Get("global")) continue;
    for (const Json* space : Objects(list->items.at(i + 1).Get("spaces"))) {
      const std::string id = StrOr(space, {"id"}), icon = SpaceIcon(*space);
      if (!id.empty() && !icon.empty()) out.emplace(id, icon);
    }
    break;
  }
  return out;
}

// Arc stores multiple window snapshots. Take the first usable width in file
// order. "noChrome" means no top bar and says nothing about Zan's icon rail.
inline std::optional<int> Width(const Json& node, int minimum, int maximum) {
  const Json* width = node.Path({"sidebarViewPreferences", "sidebarWidth"});
  if (width && width->type == Json::Type::kNumber && std::isfinite(width->number)) {
    return static_cast<int>(std::clamp(std::round(width->number), double(minimum), double(maximum)));
  }
  for (const Json& child : node.items) {
    if (auto value = Width(child, minimum, maximum)) return value;
  }
  return std::nullopt;
}

}  // namespace zan::arc::assets

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_PROPRIETARY_POLICY_H_
