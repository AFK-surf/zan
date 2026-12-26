#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DRM_TAB_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DRM_TAB_POLICY_H_

#include <array>
#include <compare>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace zan {

// Header-only rules of Mixed DRM Tabs (docs/mixed-drm-tab.md): which sites go
// to the system DRM container (macOS WKWebView, Windows WebView2; Linux stays
// in Chromium), how a container's storage is kept apart per Profile, and which
// cookies may cross between a Profile and its container. The per-tab state
// machine is in zan_drm_tab_state.h.
//
// Input contract: nothing here parses or repairs. A URL, a host, or a cookie
// comes in the canonical form the browser's own URL and cookie code produces
// (`DrmUrl`, `DrmCookieRecord`); anything else matches no rule, which leaves
// the tab in Chromium.
//
// Free of Chromium headers and of bare std::min/std::max, so it compiles in
// offline C++20 tests and in Windows translation units without NOMINMAX.

enum class DrmPlatform {
  kMacOS,
  kWindows,
  kLinux,
  kOther,
};

enum class DrmContainerBackend {
  kChromiumNative,
  kWebKitFairPlay,
  kWebView2,
};

inline constexpr DrmContainerBackend SelectDrmBackend(
    DrmPlatform platform,
    bool system_drm_available) {
  if (!system_drm_available) {
    return DrmContainerBackend::kChromiumNative;
  }
  switch (platform) {
    case DrmPlatform::kMacOS:
      return DrmContainerBackend::kWebKitFairPlay;
    case DrmPlatform::kWindows:
      return DrmContainerBackend::kWebView2;
    case DrmPlatform::kLinux:
    case DrmPlatform::kOther:
      return DrmContainerBackend::kChromiumNative;
  }
  return DrmContainerBackend::kChromiumNative;
}

// A page address as the browser canonicalized it (the parts of a valid GURL).
struct DrmUrl {
  std::string spec;    // The whole URL; handed back as it came.
  std::string scheme;  // Lower case, without "://".
  std::string host;    // Lower-case ASCII (an IDN as punycode), no final dot.
  std::string path = "/";
  std::string query;   // Without the "?".

  bool is_https() const { return scheme == "https" && !host.empty(); }
  bool operator==(const DrmUrl&) const = default;
};

// A registrable-looking domain in canonical form: lower-case letters, digits,
// "-" and inner dots, at least two labels. A list entry that is not one never
// matches.
inline constexpr bool IsCanonicalDrmDomain(std::string_view domain) {
  if (domain.empty() || domain.front() == '.' || domain.back() == '.' ||
      domain.find('.') == std::string_view::npos ||
      domain.find("..") != std::string_view::npos) {
    return false;
  }
  for (char c : domain) {
    if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
          c == '.')) {
      return false;
    }
  }
  return true;
}

// `host` is `domain` or a subdomain of it, on a label boundary:
// "notnetflix.com" and "netflix.com.evil.example" are not "netflix.com".
// Both sides must already be canonical: "WWW.netflix.com" matches nothing.
inline constexpr bool DrmHostMatchesDomain(std::string_view host,
                                           std::string_view domain) {
  if (!IsCanonicalDrmDomain(host) || !IsCanonicalDrmDomain(domain) ||
      host.size() < domain.size()) {
    return false;
  }
  if (host.size() == domain.size()) {
    return host == domain;
  }
  const size_t prefix_len = host.size() - domain.size();
  return host[prefix_len - 1] == '.' && host.substr(prefix_len) == domain;
}

enum class DrmDomainClass {
  kNone,
  kDedicatedStreaming,
  kOnDemandEmeOnly,
};

// `user_allowlist` and `user_denylist` hold canonical domains (see
// `IsCanonicalDrmDomain`): whoever stores a user's entry canonicalizes it.
struct DrmRoutingConfig {
  // The master switch, off by default: until it is turned on no site is
  // classified, so no tab routes, prompts, or creates a container (PDR-010).
  bool enabled = false;
  bool auto_switch_dedicated_domains = true;
  bool auto_switch_on_demand_eme = false;
  std::vector<std::string> user_allowlist;
  // Canonical domains where protected videos switch automatically when EME
  // fails, without switching the rest of the site on navigation commit.
  std::vector<std::string> user_on_demand_allowlist;
  std::vector<std::string> user_denylist;
};

inline constexpr std::array<std::string_view, 9>
    kDefaultDedicatedStreamingDomains = {
        "netflix.com",  "disneyplus.com",    "primevideo.com",
        "tv.apple.com", "max.com",           "hbomax.com",
        "hulu.com",     "paramountplus.com", "peacocktv.com",
};

// Sites where most pages play in Chromium and only some films need the
// container: never switched as a whole site, not even by `user_allowlist`.
inline constexpr std::array<std::string_view, 2> kDefaultOnDemandEmeDomains = {
    "youtube.com",
    "youtu.be",
};

// Audio services that Chromium's own L3 already plays (PDR-009). They stay in
// Chromium with extensions by default and prompt only on an actual EME
// failure; unlike the sites above, a user may allowlist them.
inline constexpr std::array<std::string_view, 2> kDefaultL3AudioDomains = {
    "spotify.com",
    "tidal.com",
};

// The longest entry of `domains` that `host` falls under, whatever their
// order.
template <typename Domains>
inline std::optional<std::string> DrmMatchingDomain(std::string_view host,
                                                    const Domains& domains) {
  std::optional<std::string> best;
  for (const auto& domain : domains) {
    if (DrmHostMatchesDomain(host, domain) &&
        (!best || best->size() < std::string_view(domain).size())) {
      best = std::string(domain);
    }
  }
  return best;
}

// The list entry that decides `url`: its class and the entry itself.
struct DrmRule {
  DrmDomainClass cls = DrmDomainClass::kNone;
  std::string domain;
};

inline DrmRule MatchDrmRule(const DrmUrl& url, const DrmRoutingConfig& config) {
  if (!config.enabled || !url.is_https() ||
      DrmMatchingDomain(url.host, config.user_denylist)) {
    return {};
  }
  if (auto d = DrmMatchingDomain(url.host, kDefaultOnDemandEmeDomains)) {
    return {DrmDomainClass::kOnDemandEmeOnly, *d};
  }
  if (auto d = DrmMatchingDomain(url.host, kDefaultDedicatedStreamingDomains)) {
    return {DrmDomainClass::kDedicatedStreaming, *d};
  }
  if (auto d = DrmMatchingDomain(url.host, config.user_allowlist)) {
    return {DrmDomainClass::kDedicatedStreaming, *d};
  }
  if (auto d = DrmMatchingDomain(url.host, kDefaultL3AudioDomains)) {
    return {DrmDomainClass::kOnDemandEmeOnly, *d};
  }
  return {};
}

inline DrmDomainClass ClassifyDrmDomain(const DrmUrl& url,
                                        const DrmRoutingConfig& config) {
  return MatchDrmRule(url, config).cls;
}

inline std::string ExtractDrmQueryParam(std::string_view query,
                                        std::string_view key) {
  size_t pos = 0;
  while (pos < query.size()) {
    const size_t amp = query.find('&', pos);
    const std::string_view pair =
        amp == std::string_view::npos ? query.substr(pos)
                                      : query.substr(pos, amp - pos);
    const size_t eq = pair.find('=');
    if (eq != std::string_view::npos && pair.substr(0, eq) == key) {
      return std::string(pair.substr(eq + 1));
    }
    if (amp == std::string_view::npos) {
      break;
    }
    pos = amp + 1;
  }
  return {};
}

// What "this film" means on an on-demand site: seeking inside the film keeps
// the scope, the home page or another film is a different one. Empty when the
// URL is not a film.
inline std::string ComputeProtectedMediaScope(const DrmUrl& url) {
  if (!url.is_https()) {
    return {};
  }
  const auto first_segment_after = [&url](std::string_view prefix) {
    std::string_view path(url.path);
    if (path.size() <= prefix.size() ||
        path.substr(0, prefix.size()) != prefix) {
      return std::string_view();
    }
    path.remove_prefix(prefix.size());
    return path.substr(0, path.find('/'));
  };
  std::string_view video_id;
  std::string from_query;
  if (DrmHostMatchesDomain(url.host, "youtu.be")) {
    video_id = first_segment_after("/");
  } else if (DrmHostMatchesDomain(url.host, "youtube.com")) {
    if (url.path == "/watch") {
      from_query = ExtractDrmQueryParam(url.query, "v");
      video_id = from_query;
    }
    for (std::string_view prefix :
         std::array<std::string_view, 3>{"/shorts/", "/live/", "/embed/"}) {
      if (video_id.empty()) {
        video_id = first_segment_after(prefix);
      }
    }
  } else {
    return url.host + url.path;
  }
  return video_id.empty() ? std::string()
                          : "youtube:video:" + std::string(video_id);
}

// Per-video accounting key for unlisted HTTPS pages (used for re-entry,
// taken-off, and EME-eligibility sets so same-path URLs with different video
// query params like `/play?id=1` vs `/play?id=2` or SPA `#/watch/1` vs
// `#/watch/2` stay isolated, while playback-position/tracking noise such as
// `t=`, `start=`, `time=`, `trackId=`, `utm_*`, `fbclid=`, `gclid=`, and
// `#t=90` normalize to the same key). Continuity checks (EME serial, active
// container, activation) still use `ComputeProtectedMediaScope` (`host + path`)
// so in-page `replaceState` query tweaks never drop EME signals or kick a tab
// out of its container.
inline bool IsDrmNoiseQueryParamKey(std::string_view key) {
  return key == "t" || key == "time" || key == "start" || key == "trackId" ||
         key == "fbclid" || key == "gclid" || key.starts_with("utm_");
}

inline std::string ComputeUnlistedDrmAccountingScope(const DrmUrl& url) {
  if (!url.is_https()) {
    return {};
  }
  std::string scope = url.host + url.path;
  if (!url.query.empty()) {
    std::string kept;
    size_t pos = 0;
    while (pos < url.query.size()) {
      const size_t amp = url.query.find('&', pos);
      const std::string_view pair =
          amp == std::string_view::npos
              ? std::string_view(url.query).substr(pos)
              : std::string_view(url.query).substr(pos, amp - pos);
      if (!pair.empty()) {
        const size_t eq = pair.find('=');
        const std::string_view key =
            eq == std::string_view::npos ? pair : pair.substr(0, eq);
        if (!IsDrmNoiseQueryParamKey(key)) {
          if (!kept.empty()) {
            kept.push_back('&');
          }
          kept.append(pair);
        }
      }
      if (amp == std::string_view::npos) {
        break;
      }
      pos = amp + 1;
    }
    if (!kept.empty()) {
      scope.push_back('?');
      scope += kept;
    }
  }
  const size_t hash_pos = url.spec.find('#');
  if (hash_pos != std::string::npos && hash_pos + 1 < url.spec.size() &&
      url.spec[hash_pos + 1] == '/') {
    std::string_view hash_route = std::string_view(url.spec).substr(hash_pos);
    const size_t hash_q = hash_route.find('?');
    if (hash_q != std::string_view::npos) {
      hash_route = hash_route.substr(0, hash_q);
    }
    scope.append(hash_route);
  }
  return scope;
}

// What a container would hold for a URL: nothing, a whole site, or one film;
// never an empty string. A page of an on-demand site that is not a film (its
// home page, a search) is `kReject`, like a page of an ordinary site.
struct DrmRoute {
  enum class Kind { kReject, kWholeSite, kFilm };
  Kind kind = Kind::kReject;
  // kWholeSite: the list entry that matched ("netflix.com" for all its
  // hosts). kFilm: `ComputeProtectedMediaScope`. Never empty for either.
  std::string key;

  explicit operator bool() const { return kind != Kind::kReject; }
  auto operator<=>(const DrmRoute&) const = default;
};

inline DrmRoute RouteDrmUrl(const DrmUrl& url, const DrmRoutingConfig& config) {
  DrmRule rule = MatchDrmRule(url, config);
  if (rule.cls == DrmDomainClass::kDedicatedStreaming) {
    return {DrmRoute::Kind::kWholeSite, std::move(rule.domain)};
  }
  std::string film = rule.cls == DrmDomainClass::kOnDemandEmeOnly
                         ? ComputeProtectedMediaScope(url)
                         : std::string();
  return film.empty() ? DrmRoute{}
                      : DrmRoute{DrmRoute::Kind::kFilm, std::move(film)};
}

// Routes an unlisted HTTPS page (one not classified as dedicated or built-in
// on-demand, and not denylisted) as a single-page film scope when EME playback
// actually fails there. Never matches non-film pages of built-in on-demand
// sites (e.g. YouTube home/search) because MatchDrmRule classifies them as
// kOnDemandEmeOnly rather than kNone.
inline DrmRoute RouteUnlistedDrmEmeUrl(const DrmUrl& url,
                                       const DrmRoutingConfig& config) {
  if (!config.enabled || !url.is_https() || !IsCanonicalDrmDomain(url.host) ||
      DrmMatchingDomain(url.host, config.user_denylist)) {
    return {};
  }
  if (MatchDrmRule(url, config).cls != DrmDomainClass::kNone) {
    return {};
  }
  std::string scope = ComputeProtectedMediaScope(url);
  return scope.empty() ? DrmRoute{}
                       : DrmRoute{DrmRoute::Kind::kFilm, std::move(scope)};
}

// Canonical domain key used when remembering a per-site choice ("always for
// this site" or "never for this site"): prefers a matched rule/list entry so
// built-in multi-host sites keep one entry ("youtube.com"), and falls back to
// the page's exact canonical host for unlisted HTTPS sites.
inline std::string DrmSiteDomainForUrl(const DrmUrl& url,
                                       const DrmRoutingConfig& config) {
  if (DrmRule rule = MatchDrmRule(url, config); !rule.domain.empty()) {
    return rule.domain;
  }
  if (auto d = DrmMatchingDomain(url.host, config.user_on_demand_allowlist)) {
    return *d;
  }
  if (auto d = DrmMatchingDomain(url.host, config.user_denylist)) {
    return *d;
  }
  if (url.is_https() && IsCanonicalDrmDomain(url.host)) {
    return url.host;
  }
  return {};
}

// What the browser remembers for `url` under `config`:
//   - "never": site is in `user_denylist`
//   - "all": `auto_switch_on_demand_eme` is enabled
//   - "site": site is in `user_on_demand_allowlist`
//   - "": nothing remembered (or master switch off / non-HTTPS)
inline std::string DrmRememberedState(const DrmUrl& url,
                                      const DrmRoutingConfig& config) {
  if (!config.enabled || !url.is_https() || !IsCanonicalDrmDomain(url.host)) {
    return {};
  }
  if (DrmMatchingDomain(url.host, config.user_denylist)) {
    return "never";
  }
  if (config.auto_switch_on_demand_eme) {
    return "all";
  }
  if (DrmMatchingDomain(url.host, config.user_on_demand_allowlist)) {
    return "site";
  }
  return {};
}

// ---------------------------------------------------------------------------
// Profile and Incognito storage isolation
// ---------------------------------------------------------------------------

struct DrmStoragePolicy {
  bool persistent = false;
  bool allow_cookie_sync_from_profile = false;
  bool allow_cookie_writeback_to_profile = false;
  std::string profile_storage_id;
};

// Incognito, or a Profile whose id is unknown, fails closed: a store that is
// never written to disk, shares no cookie with any Profile, and dies with the
// tab.
inline DrmStoragePolicy ComputeDrmStoragePolicy(bool is_otr,
                                                std::string_view profile_id) {
  if (is_otr || profile_id.empty()) {
    return DrmStoragePolicy{};
  }
  return DrmStoragePolicy{
      .persistent = true,
      .allow_cookie_sync_from_profile = true,
      .allow_cookie_writeback_to_profile = true,
      .profile_storage_id = std::string(profile_id),
  };
}

// ---------------------------------------------------------------------------
// Cookies between a Profile and its container
// ---------------------------------------------------------------------------

enum class DrmSameSite { kUnspecified, kNone, kLax, kStrict };

// A cookie as a browser's cookie store holds it, after that store's own
// validation (Chromium's CanonicalCookie, WebKit's NSHTTPCookie): the store
// has already refused public-suffix domains and malformed names. Both ends
// keep every attribute as it is; nothing here rewrites one.
struct DrmCookieRecord {
  std::string name;
  std::string value;
  // Canonical host, no leading dot. Whether it covers subdomains is
  // `host_only`, never a dot.
  std::string domain;
  std::string path = "/";
  bool secure = false;
  bool http_only = false;
  DrmSameSite same_site = DrmSameSite::kLax;
  // 0: a session cookie. Positive: Unix time in seconds.
  int64_t expires_unix_sec = 0;
  bool host_only = false;
  // The partition (CHIPS) the cookie is in. Empty: none, it is the site's
  // own cookie. Else the top-level site it was set under, normalized by
  // both the browser and each host via the PSL to the registrable domain
  // in canonical form (e.g. "netflix.com", never a hostname like
  // "www.netflix.com"; the site is an https one, a cookie in any other
  // partition is never made a record), and whether the frame that set it
  // had a cross-site ancestor. Whoever makes the record (the browser from
  // Chromium's partition key, a host from its engine's) vouches for both.
  std::string partition_site;
  bool partition_cross_site_ancestor = false;

  bool operator==(const DrmCookieRecord&) const = default;
};

struct DrmCookieSyncContext {
  bool source_is_otr = false;
  bool target_is_otr = false;
  std::string_view source_profile_id;
  std::string_view target_profile_id;
  int64_t now_unix_sec = 0;
};

inline constexpr char DrmAsciiToLower(char c) {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

// Cookie name prefixes compare without regard to case (RFC 6265bis).
inline constexpr bool DrmCookieNameHasPrefix(std::string_view name,
                                             std::string_view lower_prefix) {
  if (name.size() < lower_prefix.size()) {
    return false;
  }
  for (size_t i = 0; i < lower_prefix.size(); ++i) {
    if (DrmAsciiToLower(name[i]) != lower_prefix[i]) {
      return false;
    }
  }
  return true;
}

inline constexpr bool DrmCookiePathMatches(std::string_view request_path,
                                           std::string_view cookie_path) {
  if (cookie_path.empty() || cookie_path.front() != '/') return false;
  if (request_path == cookie_path) return true;
  if (request_path.size() <= cookie_path.size() ||
      request_path.substr(0, cookie_path.size()) != cookie_path) {
    return false;
  }
  return cookie_path.back() == '/' || request_path[cookie_path.size()] == '/';
}

// Whether `cookie` may be copied to the other side for the page at `target`:
// only inside one normal Profile, and only a cookie the target page itself
// would be sent.
inline bool ShouldSyncCookieForTarget(const DrmCookieRecord& cookie,
                                      const DrmUrl& target,
                                      const DrmCookieSyncContext& ctx) {
  // Never across Incognito, never across Profiles, never without an id.
  if (ctx.source_is_otr || ctx.target_is_otr ||
      ctx.source_profile_id.empty() || ctx.target_profile_id.empty() ||
      ctx.source_profile_id != ctx.target_profile_id) {
    return false;
  }
  if (!target.is_https() || cookie.name.empty() ||
      cookie.expires_unix_sec < 0 ||
      (cookie.expires_unix_sec > 0 &&
       cookie.expires_unix_sec <= ctx.now_unix_sec)) {
    return false;
  }
  if (!cookie.secure && (cookie.same_site == DrmSameSite::kNone ||
                         DrmCookieNameHasPrefix(cookie.name, "__secure-"))) {
    return false;
  }
  if (DrmCookieNameHasPrefix(cookie.name, "__host-") &&
      (!cookie.secure || !cookie.host_only || cookie.path != "/")) {
    return false;
  }
  // The page's own request is sent the cookies of one partition only: its
  // own site's, set with no cross-site ancestor (a cookie the site set
  // while it was embedded elsewhere, or under a frame of another site, is
  // not this page's). A partitioned cookie is always `Secure`.
  if (cookie.partition_site.empty()
          ? cookie.partition_cross_site_ancestor
          : (!cookie.secure || cookie.partition_cross_site_ancestor ||
             !DrmHostMatchesDomain(target.host, cookie.partition_site))) {
    return false;
  }
  // A domain that is not in canonical form (a leading dot, upper case) is not
  // repaired into one that matches.
  const bool domain_ok =
      cookie.host_only ? target.host == cookie.domain
                       : DrmHostMatchesDomain(target.host, cookie.domain);
  return domain_ok && DrmCookiePathMatches(target.path, cookie.path);
}

// ---------------------------------------------------------------------------
// Browser shortcuts typed while the container has the keyboard
// ---------------------------------------------------------------------------

enum class DrmHostShortcut {
  kNone, kCloseTab, kNewTab, kFocusLocation, kReload, kReloadBypassCache,
  kNextTab, kPrevTab, kZoomIn, kZoomOut, kZoomReset,
};

// Key equivalents with the primary modifier (Cmd on macOS, Ctrl on Windows)
// that belong to the browser, not to the page in the container.
inline constexpr DrmHostShortcut ClassifyDrmHostShortcut(
    DrmPlatform platform,
    char ascii_key,
    bool primary_mod,
    bool shift_mod,
    bool alt_mod) {
  if ((platform != DrmPlatform::kMacOS && platform != DrmPlatform::kWindows) ||
      !primary_mod || alt_mod) {
    return DrmHostShortcut::kNone;
  }
  const char k = DrmAsciiToLower(ascii_key);
  if (!shift_mod) {
    switch (k) {
      case 'w': return DrmHostShortcut::kCloseTab;
      case 't': return DrmHostShortcut::kNewTab;
      case 'l': return DrmHostShortcut::kFocusLocation;
      case 'r': return DrmHostShortcut::kReload;
      case '\t': return DrmHostShortcut::kNextTab;
      case '+':
      case '=': return DrmHostShortcut::kZoomIn;
      case '-': return DrmHostShortcut::kZoomOut;
      case '0': return DrmHostShortcut::kZoomReset;
      default: return DrmHostShortcut::kNone;
    }
  }
  switch (k) {
    case 'r': return DrmHostShortcut::kReloadBypassCache;
    case '\t': return DrmHostShortcut::kPrevTab;
    case '+':
    case '=': return DrmHostShortcut::kZoomIn;
    default: return DrmHostShortcut::kNone;
  }
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DRM_TAB_POLICY_H_
