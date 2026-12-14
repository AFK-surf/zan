#ifndef CHROME_BROWSER_UI_ZAN_ZAN_EDGE_SIDEBAR_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_EDGE_SIDEBAR_POLICY_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace zan {

inline constexpr int kEdgeSidebarRailWidthDip = 46;
inline constexpr int kEdgeSidebarDefaultPanelWidthDip = 400;
inline constexpr int kEdgeSidebarMinPanelWidthDip = 320;
inline constexpr int kEdgeSidebarMaxPanelWidthDip = 640;
inline constexpr double kEdgeSidebarMaxWindowFraction = 0.45;
inline constexpr size_t kMaxEdgeSidebarApps = 24;
inline constexpr size_t kMaxLiveEdgeSidebarApps = 4;
inline constexpr size_t kMaxEdgeSidebarUrlBytes = 2048;
inline constexpr size_t kMaxEdgeSidebarTitleBytes = 128;
inline constexpr size_t kMaxEdgeSidebarIdBytes = 64;

inline constexpr char kEdgeSidebarEnabledPref[] = "zan.edge_sidebar_enabled";
inline constexpr char kEdgeSidebarAppsPref[] = "zan.edge_sidebar_apps";
inline constexpr char kEdgeSidebarPanelWidthPref[] = "zan.edge_sidebar_panel_width";

struct EdgeSidebarApp {
  std::string id;
  std::string url;
  std::string title;
  std::string favicon_url;
  bool unread_badge = false;
  bool operator==(const EdgeSidebarApp&) const = default;
};

struct EdgeSidebarLruSlot {
  std::string app_id;
  uint64_t last_used_seq = 0;
  bool operator==(const EdgeSidebarLruSlot&) const = default;
};

namespace edge_sidebar_detail {
inline std::string_view TrimAscii(std::string_view s) {
  auto is_sp = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
  while (!s.empty() && is_sp(s.front())) s.remove_prefix(1);
  while (!s.empty() && is_sp(s.back())) s.remove_suffix(1);
  return s;
}
inline char ToAsciiLower(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; }
inline bool HasControlOrSpace(std::string_view s) {
  for (unsigned char c : s) { if (c <= 0x20 || c == 0x7F) return true; }
  return false;
}
inline bool IsValidHostChar(char c) {
  return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '[' || c == ']' || c == ':';
}
inline std::string ExtractHost(std::string_view url) {
  const size_t scheme_pos = url.find("://");
  if (scheme_pos == std::string_view::npos) return {};
  std::string_view rest = url.substr(scheme_pos + 3);
  const size_t delim = rest.find_first_of("/?#");
  std::string_view auth = delim == std::string_view::npos ? rest : rest.substr(0, delim);
  if (auth.empty()) return {};
  if (auth.front() == '[') {
    const size_t close = auth.find(']');
    return close == std::string_view::npos ? std::string() : std::string(auth.substr(0, close + 1));
  }
  const size_t colon = auth.find(':');
  return std::string(colon == std::string_view::npos ? auth : auth.substr(0, colon));
}
}  // namespace edge_sidebar_detail

// Validates and normalizes http:// / https:// URLs; rejects dangerous schemes.
inline std::string NormalizeEdgeSidebarUrl(std::string_view raw) {
  std::string_view trimmed = edge_sidebar_detail::TrimAscii(raw);
  if (trimmed.empty() || trimmed.size() > kMaxEdgeSidebarUrlBytes ||
      edge_sidebar_detail::HasControlOrSpace(trimmed)) return {};
  const size_t scheme_end = trimmed.find("://");
  if (scheme_end == std::string_view::npos || scheme_end == 0) return {};
  std::string scheme;
  for (size_t i = 0; i < scheme_end; ++i) scheme.push_back(edge_sidebar_detail::ToAsciiLower(trimmed[i]));
  if (scheme != "http" && scheme != "https") return {};

  std::string_view rest = trimmed.substr(scheme_end + 3);
  const size_t path_pos = rest.find_first_of("/?#");
  std::string_view auth = path_pos == std::string_view::npos ? rest : rest.substr(0, path_pos);
  std::string_view suffix = path_pos == std::string_view::npos ? std::string_view() : rest.substr(path_pos);
  if (auth.empty() || auth.find('@') != std::string_view::npos) return {};

  std::string_view host_part = auth, port_part;
  if (auth.front() == '[') {
    const size_t close = auth.find(']');
    if (close == std::string_view::npos || close <= 1) return {};
    host_part = auth.substr(0, close + 1);
    if (close + 1 < auth.size()) {
      if (auth[close + 1] != ':') return {};
      port_part = auth.substr(close + 2);
      if (port_part.empty()) return {};
    }
  } else if (const size_t colon = auth.find(':'); colon != std::string_view::npos) {
    host_part = auth.substr(0, colon);
    port_part = auth.substr(colon + 1);
    if (port_part.empty() || port_part.find(':') != std::string_view::npos) return {};
  }
  if (host_part.empty() || host_part.size() > 253) return {};

  std::string lower_host;
  lower_host.reserve(host_part.size());
  for (char c : host_part) {
    const char lc = edge_sidebar_detail::ToAsciiLower(c);
    if (!edge_sidebar_detail::IsValidHostChar(lc)) return {};
    lower_host.push_back(lc);
  }
  if (lower_host.front() != '[' &&
      (lower_host.front() == '.' || lower_host.back() == '.' ||
       lower_host.front() == '-' || lower_host.back() == '-' ||
       lower_host.find("..") != std::string::npos)) return {};
  if (!port_part.empty()) {
    if (port_part.size() > 5) return {};
    int port_val = 0;
    for (char c : port_part) {
      if (c < '0' || c > '9') return {};
      port_val = port_val * 10 + (c - '0');
    }
    if (port_val <= 0 || port_val > 65535) return {};
  }

  std::string out = scheme + "://" + lower_host;
  if (!port_part.empty()) { out.push_back(':'); out.append(port_part); }
  out.append(suffix);
  return out;
}

inline bool IsAllowedEdgeSidebarUrl(std::string_view raw) { return !NormalizeEdgeSidebarUrl(raw).empty(); }

// The calls the rail surface may make: the Edge sidebar's own, nothing else of the window's. Never turning the
// sidebar off (Settings' switch does that): that would detach the rail's surface inside its own press.
inline bool IsEdgeSidebarRailMethod(std::string_view method) {
  for (std::string_view m : {"addEdgeSidebarApp", "removeEdgeSidebarApp",
                             "reorderEdgeSidebarApps", "toggleEdgeSidebarApp", "closeEdgeSidebarPanel",
                             "resizeEdgeSidebarPanel", "reloadEdgeSidebarApp", "openEdgeSidebarAppInTab"}) {
    if (method == m) return true;
  }
  return false;
}

// User-gesture popups (e.g. OAuth/SSO window.open("", name)) may start empty or
// at about:blank before navigating; dangerous schemes remain strictly blocked.
inline bool IsAllowedEdgeSidebarPopupTargetUrl(std::string_view raw) {
  std::string_view t = edge_sidebar_detail::TrimAscii(raw);
  if (t.empty() || t == "about:blank") return true;
  return IsAllowedEdgeSidebarUrl(t);
}

inline std::string NormalizeEdgeSidebarFaviconUrl(std::string_view raw) {
  return edge_sidebar_detail::TrimAscii(raw).empty() ? std::string() : NormalizeEdgeSidebarUrl(raw);
}

inline std::string SanitizeEdgeSidebarId(std::string_view raw_id) {
  std::string out;
  for (char c : edge_sidebar_detail::TrimAscii(raw_id)) {
    if (out.size() >= kMaxEdgeSidebarIdBytes) break;
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
        (c >= '0' && c <= '9') || c == '-' || c == '_') out.push_back(c);
  }
  return out;
}

inline std::string DeriveEdgeSidebarTitle(std::string_view normalized_url, std::string_view raw_title) {
  std::string cleaned;
  for (unsigned char c : raw_title) {
    if (c < 0x20 || c == 0x7F) continue;
    if (cleaned.size() >= kMaxEdgeSidebarTitleBytes) break;
    cleaned.push_back(static_cast<char>(c));
  }
  const std::string_view trimmed = edge_sidebar_detail::TrimAscii(cleaned);
  return trimmed.empty() ? edge_sidebar_detail::ExtractHost(normalized_url) : std::string(trimmed);
}

inline std::string AllocateEdgeSidebarAppId(const std::vector<EdgeSidebarApp>& existing) {
  for (size_t n = 1; n <= existing.size() + kMaxEdgeSidebarApps + 16; ++n) {
    const std::string candidate = "app-" + std::to_string(n);
    if (std::none_of(existing.begin(), existing.end(),
                     [&](const EdgeSidebarApp& a) { return a.id == candidate; })) return candidate;
  }
  return "app-overflow";
}

inline std::vector<EdgeSidebarApp> NormalizeEdgeSidebarApps(const std::vector<EdgeSidebarApp>& raw) {
  std::vector<EdgeSidebarApp> out;
  for (const EdgeSidebarApp& item : raw) {
    if (out.size() >= kMaxEdgeSidebarApps) break;
    const std::string url = NormalizeEdgeSidebarUrl(item.url);
    if (url.empty() ||
        std::any_of(out.begin(), out.end(), [&](const EdgeSidebarApp& e) { return e.url == url; })) continue;
    std::string id = SanitizeEdgeSidebarId(item.id);
    if (id.empty() ||
        std::any_of(out.begin(), out.end(), [&](const EdgeSidebarApp& e) { return e.id == id; })) {
      id = AllocateEdgeSidebarAppId(out);
    }
    out.push_back(EdgeSidebarApp{
        std::move(id), url, DeriveEdgeSidebarTitle(url, item.title),
        NormalizeEdgeSidebarFaviconUrl(item.favicon_url), item.unread_badge});
  }
  return out;
}

inline std::optional<EdgeSidebarApp> AddEdgeSidebarApp(
    std::vector<EdgeSidebarApp>& apps, std::string_view raw_url, std::string_view raw_title,
    std::string_view raw_favicon_url = {}, std::string* error_out = nullptr) {
  const std::string url = NormalizeEdgeSidebarUrl(raw_url);
  if (url.empty()) { if (error_out) *error_out = "invalid_url"; return std::nullopt; }
  if (std::any_of(apps.begin(), apps.end(), [&](const EdgeSidebarApp& a) { return a.url == url; })) {
    if (error_out) *error_out = "duplicate_url";
    return std::nullopt;
  }
  if (apps.size() >= kMaxEdgeSidebarApps) {
    if (error_out) *error_out = "max_apps_reached";
    return std::nullopt;
  }
  EdgeSidebarApp added{AllocateEdgeSidebarAppId(apps), url, DeriveEdgeSidebarTitle(url, raw_title),
                       NormalizeEdgeSidebarFaviconUrl(raw_favicon_url), false};
  apps.push_back(added);
  return added;
}

inline bool RemoveEdgeSidebarApp(std::vector<EdgeSidebarApp>& apps, std::string_view app_id) {
  const auto it = std::find_if(apps.begin(), apps.end(), [&](const EdgeSidebarApp& a) { return a.id == app_id; });
  if (it == apps.end()) return false;
  apps.erase(it);
  return true;
}

inline bool ReorderEdgeSidebarApps(std::vector<EdgeSidebarApp>& apps,
                                   const std::vector<std::string>& ordered_ids) {
  if (apps.empty() || ordered_ids.empty()) return false;
  std::vector<EdgeSidebarApp> reordered;
  reordered.reserve(apps.size());
  std::vector<bool> placed(apps.size(), false);
  bool matched = false;
  for (const std::string& id : ordered_ids) {
    for (size_t i = 0; i < apps.size(); ++i) {
      if (!placed[i] && apps[i].id == id) {
        reordered.push_back(apps[i]);
        placed[i] = true;
        matched = true;
        break;
      }
    }
  }
  if (!matched) return false;
  for (size_t i = 0; i < apps.size(); ++i) { if (!placed[i]) reordered.push_back(apps[i]); }
  apps = std::move(reordered);
  return true;
}

inline void TouchEdgeSidebarLru(std::vector<EdgeSidebarLruSlot>& slots,
                                std::string_view app_id, uint64_t next_seq) {
  if (app_id.empty()) return;
  for (EdgeSidebarLruSlot& slot : slots) {
    if (slot.app_id == app_id) { slot.last_used_seq = next_seq; return; }
  }
  slots.push_back(EdgeSidebarLruSlot{std::string(app_id), next_seq});
}

inline void RemoveEdgeSidebarLruSlot(std::vector<EdgeSidebarLruSlot>& slots, std::string_view app_id) {
  slots.erase(std::remove_if(slots.begin(), slots.end(),
                             [&](const EdgeSidebarLruSlot& s) { return s.app_id == app_id; }),
              slots.end());
}

inline std::vector<std::string> SelectEdgeSidebarEvictions(
    const std::vector<EdgeSidebarLruSlot>& slots, std::string_view active_app_id,
    size_t max_live = kMaxLiveEdgeSidebarApps) {
  if (slots.size() <= max_live) return {};
  std::vector<EdgeSidebarLruSlot> candidates;
  for (const EdgeSidebarLruSlot& slot : slots) {
    if (max_live == 0 || slot.app_id != active_app_id) candidates.push_back(slot);
  }
  std::stable_sort(candidates.begin(), candidates.end(),
                   [](const EdgeSidebarLruSlot& a, const EdgeSidebarLruSlot& b) {
                     return a.last_used_seq < b.last_used_seq;
                   });
  const size_t count = std::min(slots.size() - max_live, candidates.size());
  std::vector<std::string> evict;
  evict.reserve(count);
  for (size_t i = 0; i < count; ++i) evict.push_back(candidates[i].app_id);
  return evict;
}

inline bool HasUnreadBadgeInTitle(std::string_view title) {
  std::string_view s = edge_sidebar_detail::TrimAscii(title);
  if (s.empty()) return false;
  if (s.front() == '(' || s.front() == '[') {
    const char close = (s.front() == '(') ? ')' : ']';
    size_t i = 1;
    bool has_digit = false, has_nonzero = false;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
      has_digit = true;
      if (s[i] != '0') has_nonzero = true;
      ++i;
    }
    if (has_digit && i < s.size() && s[i] == '+') ++i;
    if (has_digit && has_nonzero && i < s.size() && s[i] == close) return true;
  }
  return s.front() == '*' || s.starts_with("\xE2\x80\xA2") ||
         s.starts_with("\xE2\x97\x8F") || s.starts_with("\xF0\x9F\x94\xB4") ||
         s.starts_with("\xF0\x9F\x94\xB5");
}

inline bool ResolveEdgeSidebarUnreadState(bool current_unread, bool is_panel_open_for_app,
                                          std::string_view old_title, std::string_view new_title) {
  if (is_panel_open_for_app) return false;
  if (HasUnreadBadgeInTitle(new_title)) return true;
  if (new_title != old_title && HasUnreadBadgeInTitle(old_title)) return false;
  return current_unread;
}

inline int ClampEdgeSidebarPanelWidth(int requested_dip, int window_width_dip) {
  int max_w = kEdgeSidebarMaxPanelWidthDip;
  if (window_width_dip > 0) {
    max_w = std::min(max_w, static_cast<int>(window_width_dip * kEdgeSidebarMaxWindowFraction));
  }
  if (max_w <= 0) return 0;
  return std::clamp(requested_dip, std::min(kEdgeSidebarMinPanelWidthDip, max_w), max_w);
}

inline int ComputeEdgeSidebarReservedWidth(bool enabled, bool panel_open,
                                           int panel_width_dip, int window_width_dip) {
  if (!enabled) return 0;
  return panel_open ? kEdgeSidebarRailWidthDip + ClampEdgeSidebarPanelWidth(panel_width_dip, window_width_dip)
                    : kEdgeSidebarRailWidthDip;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_EDGE_SIDEBAR_POLICY_H_
