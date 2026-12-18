#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_ZEN_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_ZEN_POLICY_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_extra_policy.h"
#include "chrome/browser/ui/zan/zan_arc_import_policy.h"
#include "chrome/browser/ui/zan/zan_space_theme_policy.h"

// Pure C++20 Zen Browser workspace, Essentials, pinned tab, and mozLz4 decompression policy.
// Verified against zen-browser/desktop tag 1.27b:
// - Storage: `<profile>/zen-sessions.jsonlz4` (`ZenSessionManager.sys.mjs:48`, mozLz40\0 + LE u32 + raw LZ4 block).
// - Spaces: `spaces[]` with `uuid`, `name`, `icon` (emoji or `chrome://browser/skin/zen-icons/selectable/<name>.svg`),
//   `theme.{gradientColors[].c, opacity, texture}` (`ZenSpaceManager.mjs`, `ZenEmojiPicker.mjs:301-303`).
// - Tabs: `tabs[]` with `zenSyncId`, `zenWorkspace`, `pinned`, `zenEssential`, `zenIsEmpty`, `zenStaticLabel`,
//   `groupId`, `index` (1-based), `entries[].{url,title}`, `_zenPinnedInitialState.entry.{url,title}`
//   (`TabState-sys-mjs.patch:110-123`, `ZenPinnedTabManager.mjs:286-288`).
// - Folders: `folders[]` with `id`, `name`, `pinned`, `essential`, `splitViewGroup`, `parentId`, `workspaceId`
//   (`ZenFolders.mjs:1443-1459`).
// No Chromium headers so offline ASan/UBSan tests compile and run across macOS, Linux, and Windows.
namespace zan::arc {

inline constexpr size_t kMaxZenSessionCompressedBytes = 16u << 20;    // 16 MiB
inline constexpr size_t kMaxZenSessionDecompressedBytes = 32u << 20;  // 32 MiB
inline constexpr size_t kMaxZenSpaces = 128;
inline constexpr size_t kMaxZenFolders = 1024;
inline constexpr std::string_view kMozLz4Magic("mozLz40\0", 8);
inline constexpr std::string_view kZenSelectableIconPrefix = "chrome://browser/skin/zen-icons/selectable/";

// Used to detect older Zen profiles that still store workspaces/pins in `places.sqlite` without `zen-sessions.jsonlz4`.
inline constexpr char kZenLegacyTablesSql[] =
    "SELECT 1 FROM sqlite_master WHERE type = 'table' AND name IN ('zen_workspaces', 'zen_pins') LIMIT 1";

enum class ZenSessionsStatus {
  kOk,
  kMissing,
  kPermissionDenied,
  kUnsupportedFormat,
  kReadFailed,
};

inline std::string_view ZenSessionsErrorCode(ZenSessionsStatus status) {
  switch (status) {
    case ZenSessionsStatus::kOk:
    case ZenSessionsStatus::kMissing:
      return "";
    case ZenSessionsStatus::kPermissionDenied:
      return "spaces_permission_denied";
    case ZenSessionsStatus::kUnsupportedFormat:
      return "spaces_unsupported_format";
    case ZenSessionsStatus::kReadFailed:
      return "spaces_read_failed";
  }
  return "spaces_read_failed";
}

// Decompresses Mozilla's `mozLz4` format (`"mozLz40\0"` + uint32_t LE uncompressed size + raw LZ4 block).
// Rejects bad magic, oversized output, truncated input, zero/OOB match offsets, and size mismatches.
inline bool DecompressMozLz4(std::string_view input, std::string& out) {
  out.clear();
  if (input.size() < 12 || input.size() > kMaxZenSessionCompressedBytes) return false;
  if (input.substr(0, 8) != kMozLz4Magic) return false;
  const auto byte_at = [&](size_t idx) -> uint8_t { return static_cast<uint8_t>(input.at(idx)); };
  const uint32_t expected_size = static_cast<uint32_t>(byte_at(8)) | (static_cast<uint32_t>(byte_at(9)) << 8) |
                                 (static_cast<uint32_t>(byte_at(10)) << 16) |
                                 (static_cast<uint32_t>(byte_at(11)) << 24);
  if (expected_size > kMaxZenSessionDecompressedBytes) return false;
  out.reserve(expected_size);

  size_t pos = 12;
  const size_t end = input.size();
  while (pos < end) {
    const uint8_t token = byte_at(pos++);
    size_t lit_len = token >> 4;
    if (lit_len == 15) {
      while (true) {
        if (pos >= end) {
          out.clear();
          return false;
        }
        const uint8_t extra = byte_at(pos++);
        if (extra > expected_size - out.size() || lit_len > expected_size - out.size() - extra) {
          out.clear();
          return false;
        }
        lit_len += extra;
        if (extra != 255) break;
      }
    }
    if (lit_len > end - pos || lit_len > expected_size - out.size()) {
      out.clear();
      return false;
    }
    out.append(input.substr(pos, lit_len));
    pos += lit_len;
    if (pos == end) break;

    if (end - pos < 2) {
      out.clear();
      return false;
    }
    const size_t offset = static_cast<size_t>(byte_at(pos)) | (static_cast<size_t>(byte_at(pos + 1)) << 8);
    pos += 2;
    if (offset == 0 || offset > out.size()) {
      out.clear();
      return false;
    }

    size_t match_len = static_cast<size_t>(token & 0x0Fu) + 4;
    if ((token & 0x0Fu) == 15) {
      while (true) {
        if (pos >= end) {
          out.clear();
          return false;
        }
        const uint8_t extra = byte_at(pos++);
        if (extra > expected_size - out.size() || match_len > expected_size - out.size() - extra) {
          out.clear();
          return false;
        }
        match_len += extra;
        if (extra != 255) break;
      }
    }
    if (match_len > expected_size - out.size()) {
      out.clear();
      return false;
    }
    for (size_t i = 0; i < match_len; ++i) {
      out.push_back(out.at(out.size() - offset));
    }
  }
  if (out.size() != expected_size) {
    out.clear();
    return false;
  }
  return true;
}

// Maps a Zen workspace icon (emoji or `chrome://browser/skin/zen-icons/selectable/<name>.svg`) to Zan's Space icon
// format (`<emoji>` or `"icon:<zan_name>"` from `SHELL_SPACE_ICONS`). Returns `""` when unmapped (uses Zan default).
inline std::string ZenSpaceIcon(std::string_view raw) {
  if (raw.empty()) return {};
  if (!raw.starts_with("icon:")) {
    const std::string emoji = NormalizeSpaceIcon(raw);
    if (!emoji.empty()) return emoji;
  }
  if (!raw.starts_with(kZenSelectableIconPrefix) || !raw.ends_with(".svg")) return {};
  const std::string_view stem =
      raw.substr(kZenSelectableIconPrefix.size(), raw.size() - kZenSelectableIconPrefix.size() - 4);
  constexpr std::pair<std::string_view, std::string_view> kIconMap[] = {
      {"airplane", "plane"},     {"basket", "bag"},         {"bed", "bed"},
      {"bell", "bell"},          {"book", "book"},          {"bookmark", "bookmark"},
      {"briefcase", "briefcase"}, {"brush", "brush"},       {"bug", "bug"},
      {"cafe", "coffee"},        {"call", "phone"},         {"card", "card"},
      {"chat", "chat"},          {"checkbox", "checklist"}, {"cloud", "cloud"},
      {"code", "code"},          {"cutlery", "food"},       {"extension-puzzle", "puzzle"},
      {"fast-food", "food"},     {"flag", "flag"},          {"flame", "fire"},
      {"flask", "flask"},        {"folder", "folder"},      {"game-controller", "gamepad"},
      {"globe", "globe"},        {"globe-1", "globe"},      {"heart", "heart"},
      {"image", "image"},        {"inbox", "inbox"},        {"key", "key"},
      {"layers", "layers"},      {"leaf", "tree"},          {"lightning", "zap"},
      {"location", "location"},  {"lock-closed", "lock"},   {"mail", "mail"},
      {"map", "map"},            {"megaphone", "megaphone"}, {"moon", "moon"},
      {"music", "headphones"},   {"navigate", "send"},      {"page", "note"},
      {"palette", "palette"},    {"paw", "pets"},           {"people", "users"},
      {"pizza", "food"},         {"present", "gift"},       {"rocket", "rocket"},
      {"school", "school"},      {"star", "star"},          {"star-1", "star"},
      {"stats-chart", "chart"},  {"sun", "sun"},            {"terminal", "terminal"},
      {"time", "clock"},         {"video", "video"},        {"volume-high", "headphones"},
      {"wallet", "wallet"},      {"weight", "dumbbell"},
  };
  for (const auto& [zen_name, zan_name] : kIconMap) {
    if (stem == zen_name) return "icon:" + std::string(zan_name);
  }
  return {};
}

// Converts Zen's `space.theme` (`gradientColors[].c = [r, g, b]` in 0..255, `opacity`, `texture`) into a Zan
// `SpaceTheme`, using the same HSL position mapping as Arc's `ThemeOf`. Returns an unset theme when empty/invalid.
inline SpaceTheme ZenSpaceTheme(const Json* theme) {
  if (!theme || theme->type != Json::Type::kDict) return SpaceTheme{{}, "auto", 0, 0};
  const Json* colors = theme->Get("gradientColors");
  if (!colors || colors->type != Json::Type::kList || colors->items.empty()) return SpaceTheme{{}, "auto", 0, 0};
  SpaceTheme out{{}, "auto", Unit(theme, "texture", 0.0), Unit(theme, "opacity", 0.5)};
  for (const Json& entry : colors->items) {
    if (out.points.size() >= kMaxSpaceThemePoints) break;
    const Json* rgb = entry.Get("c");
    if (!rgb || rgb->type != Json::Type::kList || rgb->items.size() < 3) continue;
    std::array<double, 3> ch = {0, 0, 0};
    bool ok = true;
    for (size_t i = 0; i < 3; ++i) {
      const Json& v = rgb->items.at(i);
      if (v.type != Json::Type::kNumber || !std::isfinite(v.number) || v.number < 0.0 || v.number > 255.0) {
        ok = false;
        break;
      }
      ch.at(i) = v.number / 255.0;
    }
    if (!ok) continue;
    std::string hex = "#";
    for (const double v : ch) {
      const int byte = static_cast<int>(v * 255.0 + 0.5);
      hex.push_back(std::string_view("0123456789ABCDEF").at(static_cast<size_t>((byte >> 4) & 15)));
      hex.push_back(std::string_view("0123456789ABCDEF").at(static_cast<size_t>(byte & 15)));
    }
    const double r = ch[0], g = ch[1], b = ch[2];
    const double hi = std::max({r, g, b}), lo = std::min({r, g, b}), d = hi - lo, l = (hi + lo) / 2.0;
    const double h =
        d <= 0 ? 0 : hi == r ? (g - b) / d + (g < b ? 6 : 0) : hi == g ? (b - r) / d + 2 : (r - g) / d + 4;
    if (std::none_of(out.points.begin(), out.points.end(),
                     [&](const SpaceThemePoint& p) { return p.color == hex; })) {
      out.points.push_back(SpaceThemePoint{h / 6.0, std::clamp((0.90 - l) / 0.56, 0.0, 1.0), hex});
    }
  }
  return !out.points.empty() && ValidateSpaceTheme(out).empty() ? out : SpaceTheme{{}, "auto", 0, 0};
}

// Parses a decompressed `zen-sessions.jsonlz4` root JSON into the shared neutral `Plan` and Space `icons` map.
// Returns false when the JSON does not match the Zen 1.27b session schema (caller reports `spaces_unsupported_format`).
inline bool ParseZenSessions(const Json& root, Plan& plan, std::map<std::string, std::string>& icons) {
  plan = Plan{};
  icons.clear();
  if (root.type != Json::Type::kDict) return false;
  const Json* spaces_json = root.Get("spaces");
  if (!spaces_json || spaces_json->type != Json::Type::kList) return false;
  const Json* tabs_json = root.Get("tabs");
  if (tabs_json && tabs_json->type != Json::Type::kList) return false;
  const Json* folders_json = root.Get("folders");
  if (folders_json && folders_json->type != Json::Type::kList) return false;

  // 1. Workspaces in file order.
  std::map<std::string, size_t> space_index;
  for (const Json& sp : spaces_json->items) {
    if (plan.spaces.size() >= kMaxZenSpaces) break;
    if (sp.type != Json::Type::kDict) continue;
    const std::string uuid = StrOr(&sp, {"uuid"});
    if (uuid.empty() || !space_index.emplace(uuid, plan.spaces.size()).second) continue;
    std::string name = CleanTitle(StrOr(&sp, {"name"}));
    if (name.empty()) name = "Space " + std::to_string(plan.spaces.size() + 1);
    Space s{StableId("zen-", uuid), uuid, std::move(name), ZenSpaceTheme(sp.Get("theme")), {}, {}};
    s.folders.push_back(Folder{StableId("zen-pinned-", uuid), "Pinned", "", {}});
    const std::string icon = ZenSpaceIcon(StrOr(&sp, {"icon"}));
    if (!icon.empty()) icons.emplace(uuid, icon);
    plan.spaces.push_back(std::move(s));
  }

  // 2. Pinned folders per workspace (skip split-view pseudo-groups and unpinned groups).
  struct RawFolder {
    std::string raw_id;
    std::string stable_id;
    std::string name;
    std::string raw_parent;
    size_t space_idx;
  };
  std::vector<RawFolder> raw_folders;
  std::map<std::string, size_t> raw_folder_idx;
  if (folders_json) {
    for (const Json& f : folders_json->items) {
      if (raw_folders.size() >= kMaxZenFolders) break;
      if (f.type != Json::Type::kDict) continue;
      if (Flag(f, "splitViewGroup") || Flag(f, "essential") || !Flag(f, "pinned")) continue;
      const std::string fid = StrOr(&f, {"id"});
      const std::string ws_id = StrOr(&f, {"workspaceId"});
      const auto sp_it = space_index.find(ws_id);
      if (fid.empty() || sp_it == space_index.end() || raw_folder_idx.contains(fid)) continue;
      std::string fname = CleanTitle(StrOr(&f, {"name"}));
      if (fname.empty()) fname = "Folder";
      raw_folder_idx.emplace(fid, raw_folders.size());
      raw_folders.push_back(RawFolder{fid, StableId("zen-f-", fid), std::move(fname), StrOr(&f, {"parentId"}),
                                      sp_it->second});
    }
  }
  // Resolve non-cyclic parent_id within the same workspace and register folders on each space.
  std::map<std::string, std::pair<size_t, size_t>> folder_slot;
  for (const RawFolder& rf : raw_folders) {
    std::string parent_stable;
    if (!rf.raw_parent.empty()) {
      std::set<std::string> chain{rf.raw_id};
      std::string cur = rf.raw_parent;
      size_t depth = 0;
      bool valid_parent = false;
      while (!cur.empty() && depth < kMaxTreeDepth) {
        const auto pit = raw_folder_idx.find(cur);
        if (pit == raw_folder_idx.end() || raw_folders.at(pit->second).space_idx != rf.space_idx ||
            !chain.insert(cur).second) {
          valid_parent = false;
          break;
        }
        valid_parent = true;
        cur = raw_folders.at(pit->second).raw_parent;
        ++depth;
      }
      if (valid_parent) parent_stable = raw_folders.at(raw_folder_idx.at(rf.raw_parent)).stable_id;
    }
    Space& sp = plan.spaces.at(rf.space_idx);
    folder_slot.emplace(rf.raw_id, std::pair<size_t, size_t>(rf.space_idx, sp.folders.size()));
    sp.folders.push_back(Folder{rf.stable_id, rf.name, std::move(parent_stable), {}});
  }

  // 3. Essentials (-> Favorites) and Workspace pinned tabs (-> Space pinned folders).
  std::set<std::string> fav_urls;
  std::set<std::string> seen_tab_ids;
  size_t total_urls = 0;
  if (tabs_json) {
    for (const Json& t : tabs_json->items) {
      if (total_urls >= kMaxImportedUrls) break;
      if (t.type != Json::Type::kDict || Flag(t, "zenIsEmpty")) continue;
      const bool is_essential = Flag(t, "zenEssential");
      const bool is_pinned = Flag(t, "pinned") || is_essential;
      if (!is_pinned) continue;

      const std::string pinned_url = SafeUrl(StrOr(&t, {"_zenPinnedInitialState", "entry", "url"}));
      const Json* entries = t.Get("entries");
      const Json* active_entry = nullptr;
      if (entries && entries->type == Json::Type::kList && !entries->items.empty()) {
        const int64_t idx = Int(t.Get("index"));
        if (idx >= 1 && static_cast<size_t>(idx) <= entries->items.size()) {
          active_entry = &entries->items.at(static_cast<size_t>(idx - 1));
        } else {
          active_entry = &entries->items.back();
        }
      }
      const std::string active_url = active_entry ? SafeUrl(StrOr(active_entry, {"url"})) : std::string();
      const std::string url = !pinned_url.empty() ? pinned_url : active_url;
      if (url.empty()) continue;

      std::string title = CleanTitle(StrOr(&t, {"zenStaticLabel"}));
      if (title.empty() && !pinned_url.empty()) {
        title = CleanTitle(StrOr(&t, {"_zenPinnedInitialState", "entry", "title"}));
      }
      if (title.empty() && active_entry) title = CleanTitle(StrOr(active_entry, {"title"}));
      if (title.empty()) title = url;

      std::string raw_id = StrOr(&t, {"zenSyncId"});
      if (raw_id.empty()) raw_id = StrOr(&t, {"zenPinnedId"});
      if (raw_id.empty()) raw_id = StrOr(&t, {"zenWorkspace"}) + "\n" + url;
      const std::string tab_id = StableId("zen-", raw_id);

      if (is_essential) {
        if (fav_urls.insert(url).second) {
          plan.favorites.push_back(Tab{tab_id, url, std::move(title), 0, ""});
          ++total_urls;
        }
        continue;
      }

      const std::string group_id = StrOr(&t, {"groupId"});
      size_t sp_idx = plan.spaces.size();
      size_t fd_idx = 0;
      if (const auto fit = folder_slot.find(group_id); fit != folder_slot.end()) {
        sp_idx = fit->second.first;
        fd_idx = fit->second.second;
      } else if (const auto sit = space_index.find(StrOr(&t, {"zenWorkspace"})); sit != space_index.end()) {
        sp_idx = sit->second;
        fd_idx = 0;
      } else {
        continue;
      }
      if (!seen_tab_ids.insert(tab_id).second) continue;
      plan.spaces.at(sp_idx).folders.at(fd_idx).tabs.push_back(Tab{tab_id, url, std::move(title), 0, ""});
      ++total_urls;
    }
  }

  // 4. Prune empty leaf folders (keep non-empty folders and ancestors of kept folders) and count pinned tabs.
  for (Space& sp : plan.spaces) {
    std::vector<bool> keep(sp.folders.size(), false);
    std::set<std::string> kept_parents;
    for (size_t i = sp.folders.size(); i-- > 0;) {
      if (!sp.folders.at(i).tabs.empty() || kept_parents.contains(sp.folders.at(i).id)) {
        keep.at(i) = true;
        if (!sp.folders.at(i).parent_id.empty()) kept_parents.insert(sp.folders.at(i).parent_id);
      }
    }
    std::vector<Folder> kept;
    kept.reserve(sp.folders.size());
    for (size_t i = 0; i < sp.folders.size(); ++i) {
      if (keep.at(i)) {
        plan.pinned += sp.folders.at(i).tabs.size();
        kept.push_back(std::move(sp.folders.at(i)));
      }
    }
    sp.folders = std::move(kept);
  }
  return true;
}

}  // namespace zan::arc

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_ZEN_POLICY_H_
