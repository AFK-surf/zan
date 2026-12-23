#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DRM_TAB_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DRM_TAB_POLICY_H_

#include <array>
#include <cstdint>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace zan {

// Pure header-only routing policy, per-tab state machine, profile/OTR storage
// isolation, cookie sync filter, and host shortcut classifier for Mixed DRM
// Tabs (system DRM container routing on macOS WKWebView and Windows WebView2;
// native Chromium L3 EME on Linux).
//
// Kept free of Chromium headers and bare std::min/std::max calls so it compiles
// cleanly in offline C++20 unit tests and Windows translation units without
// NOMINMAX.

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

inline constexpr char AsciiToLower(char c) {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

inline constexpr bool IsAsciiSpace(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

inline constexpr bool IsAsciiDigit(char c) {
  return c >= '0' && c <= '9';
}

inline std::string_view TrimAsciiSpaces(std::string_view s) {
  while (!s.empty() && IsAsciiSpace(s.front())) s.remove_prefix(1);
  while (!s.empty() && IsAsciiSpace(s.back())) s.remove_suffix(1);
  return s;
}

inline std::string NormalizeDrmHost(std::string_view raw_host) {
  std::string_view s = TrimAsciiSpaces(raw_host);
  while (!s.empty() && s.back() == '.') s.remove_suffix(1);
  if (s.empty() || s.front() == '.') return {};
  std::string out;
  out.reserve(s.size());
  for (char c : s) {
    const unsigned char uc = static_cast<unsigned char>(c);
    if (uc <= 0x20 || uc >= 0x7F || c == '/' || c == '\\' || c == '?' ||
        c == '#' || c == '@') {
      return {};
    }
    out.push_back(AsciiToLower(c));
  }
  return out;
}

// Strict domain boundary match: `host` equals `rule` or ends with `.` + `rule`.
inline bool DrmDomainMatchesRule(std::string_view normalized_host,
                                 std::string_view raw_rule) {
  std::string_view trimmed = TrimAsciiSpaces(raw_rule);
  while (!trimmed.empty() && trimmed.front() == '.') trimmed.remove_prefix(1);
  const std::string rule = NormalizeDrmHost(trimmed);
  if (normalized_host.empty() || rule.empty()) return false;
  if (normalized_host == rule) return true;
  if (normalized_host.size() <= rule.size()) return false;
  const size_t prefix_len = normalized_host.size() - rule.size();
  return normalized_host[prefix_len - 1] == '.' &&
         normalized_host.substr(prefix_len) == rule;
}

struct ParsedDrmUrl {
  std::string scheme;
  std::string host;
  uint16_t port = 0;
  std::string path;
  std::string query;
  bool valid = false;
};

inline ParsedDrmUrl ParseDrmUrl(std::string_view raw_url) {
  ParsedDrmUrl out;
  std::string_view s = TrimAsciiSpaces(raw_url);
  const size_t scheme_sep = s.find("://");
  if (scheme_sep == std::string_view::npos || scheme_sep == 0) return out;

  std::string scheme;
  scheme.reserve(scheme_sep);
  for (size_t i = 0; i < scheme_sep; ++i) {
    const char c = s[i];
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (i > 0 && (IsAsciiDigit(c) || c == '+' || c == '-' || c == '.'));
    if (!ok) return out;
    scheme.push_back(AsciiToLower(c));
  }
  if (scheme != "https" && scheme != "http") return out;

  std::string_view rest = s.substr(scheme_sep + 3);
  if (const size_t frag = rest.find('#'); frag != std::string_view::npos) {
    rest = rest.substr(0, frag);
  }
  const size_t auth_end = rest.find_first_of("/?");
  std::string_view authority =
      auth_end == std::string_view::npos ? rest : rest.substr(0, auth_end);
  std::string_view tail =
      auth_end == std::string_view::npos ? std::string_view{} : rest.substr(auth_end);
  if (const size_t at = authority.rfind('@'); at != std::string_view::npos) {
    authority = authority.substr(at + 1);
  }
  if (authority.empty()) return out;

  std::string_view host_part;
  std::string_view port_part;
  if (authority.front() == '[') {
    const size_t close = authority.find(']');
    if (close == std::string_view::npos || close == 1) return out;
    host_part = authority.substr(1, close - 1);
    std::string_view after = authority.substr(close + 1);
    if (!after.empty()) {
      if (after.front() != ':') return out;
      port_part = after.substr(1);
    }
  } else if (const size_t colon = authority.rfind(':');
             colon != std::string_view::npos) {
    host_part = authority.substr(0, colon);
    port_part = authority.substr(colon + 1);
  } else {
    host_part = authority;
  }

  uint16_t port = 0;
  if (!port_part.empty()) {
    uint32_t acc = 0;
    for (char c : port_part) {
      if (!IsAsciiDigit(c)) return out;
      acc = acc * 10u + static_cast<uint32_t>(c - '0');
      if (acc > 65535u) return out;
    }
    if (acc == 0u) return out;
    port = static_cast<uint16_t>(acc);
  }

  const std::string host = NormalizeDrmHost(host_part);
  if (host.empty()) return out;

  std::string_view path_part = "/";
  std::string_view query_part;
  if (!tail.empty()) {
    const size_t q = tail.find('?');
    if (q == std::string_view::npos) {
      path_part = tail;
    } else {
      path_part = q == 0 ? std::string_view("/") : tail.substr(0, q);
      query_part = tail.substr(q + 1);
    }
  }
  out.scheme = std::move(scheme);
  out.host = host;
  out.port = port;
  out.path = std::string(path_part);
  out.query = std::string(query_part);
  out.valid = true;
  return out;
}

enum class DrmDomainClass {
  kNone,
  kDedicatedStreaming,
  kOnDemandEmeOnly,
};

struct DrmRoutingConfig {
  bool enabled = true;
  bool auto_switch_dedicated_domains = true;
  bool auto_switch_on_demand_eme = false;
  std::vector<std::string> user_allowlist;
  std::vector<std::string> user_denylist;
};

inline constexpr std::array<std::string_view, 11>
    kDefaultDedicatedStreamingDomains = {
        "netflix.com",       "disneyplus.com",  "primevideo.com",
        "tv.apple.com",      "max.com",         "hbomax.com",
        "hulu.com",          "spotify.com",     "tidal.com",
        "paramountplus.com", "peacocktv.com",
};

// Mixed-content sites that must NEVER be auto-switched site-wide; regular MSE
// playback stays in native Chromium with full extension support, and only
// individual protected films that emit EME failures prompt/switch on demand.
inline constexpr std::array<std::string_view, 2> kDefaultOnDemandEmeDomains = {
    "youtube.com",
    "youtu.be",
};

inline bool IsBuiltInOnDemandEmeHost(std::string_view normalized_host) {
  for (std::string_view domain : kDefaultOnDemandEmeDomains) {
    if (DrmDomainMatchesRule(normalized_host, domain)) {
      return true;
    }
  }
  return false;
}

inline DrmDomainClass ClassifyDrmDomain(std::string_view raw_url,
                                        const DrmRoutingConfig& config) {
  if (!config.enabled) {
    return DrmDomainClass::kNone;
  }
  const ParsedDrmUrl parsed = ParseDrmUrl(raw_url);
  if (!parsed.valid || parsed.scheme != "https") {
    return DrmDomainClass::kNone;
  }
  for (const std::string& denied : config.user_denylist) {
    if (DrmDomainMatchesRule(parsed.host, denied)) {
      return DrmDomainClass::kNone;
    }
  }
  // Built-in mixed-content hosts (e.g. youtube.com, music.youtube.com) are
  // strictly kOnDemandEmeOnly and cannot be promoted by user_allowlist.
  if (IsBuiltInOnDemandEmeHost(parsed.host)) {
    return DrmDomainClass::kOnDemandEmeOnly;
  }
  for (std::string_view domain : kDefaultDedicatedStreamingDomains) {
    if (DrmDomainMatchesRule(parsed.host, domain)) {
      return DrmDomainClass::kDedicatedStreaming;
    }
  }
  for (const std::string& allowed : config.user_allowlist) {
    if (DrmDomainMatchesRule(parsed.host, allowed)) {
      return DrmDomainClass::kDedicatedStreaming;
    }
  }
  return DrmDomainClass::kNone;
}

inline std::string ExtractQueryParam(std::string_view query,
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

// Extracts the per-film identity scope for on-demand mixed-content sites so
// that seeking within the same film keeps the container active while leaving
// to the homepage or another video immediately returns to Chromium.
// Returns empty string when the URL is not a playable film/media path.
inline std::string ComputeProtectedMediaScope(std::string_view raw_url) {
  const ParsedDrmUrl parsed = ParseDrmUrl(raw_url);
  if (!parsed.valid || parsed.scheme != "https") {
    return {};
  }
  if (DrmDomainMatchesRule(parsed.host, "youtu.be")) {
    if (parsed.path.size() <= 1) {
      return {};
    }
    std::string_view id = std::string_view(parsed.path).substr(1);
    const size_t slash = id.find('/');
    if (slash != std::string_view::npos) {
      id = id.substr(0, slash);
    }
    if (id.empty()) {
      return {};
    }
    return "youtube:video:" + std::string(id);
  }
  if (DrmDomainMatchesRule(parsed.host, "youtube.com")) {
    if (parsed.path == "/watch") {
      const std::string vid = ExtractQueryParam(parsed.query, "v");
      if (vid.empty()) {
        return {};
      }
      return "youtube:video:" + vid;
    }
    for (std::string_view prefix :
         std::array<std::string_view, 3>{"/shorts/", "/live/", "/embed/"}) {
      if (parsed.path.size() > prefix.size() &&
          std::string_view(parsed.path).substr(0, prefix.size()) == prefix) {
        std::string_view id = std::string_view(parsed.path).substr(prefix.size());
        const size_t slash = id.find('/');
        if (slash != std::string_view::npos) {
          id = id.substr(0, slash);
        }
        if (!id.empty()) {
          return "youtube:video:" + std::string(id);
        }
      }
    }
    return {};
  }
  return parsed.host + parsed.path;
}

// ---------------------------------------------------------------------------
// Single-tab Mixed DRM container state machine
// ---------------------------------------------------------------------------

enum class DrmTabState {
  kChromium,
  kPromptPending,
  kActivating,
  kSystemContainer,
  kReturningToChromium,
};

inline constexpr bool IsDrmContainerActiveOrPending(DrmTabState state) {
  return state == DrmTabState::kActivating ||
         state == DrmTabState::kSystemContainer ||
         state == DrmTabState::kReturningToChromium;
}

// Everyday-path zero-intrusion invariant: in kChromium and kPromptPending,
// Zan must perform ZERO WKWebView/WebView2 initialization, attach ZERO extra
// native views, and NEVER intercept MultiContentsView, rounded-corner
// clipping, split-view drop preview, focus, or shortcut hot paths.
inline constexpr bool ShouldInterceptHotPathForDrmTab(DrmTabState state) {
  return IsDrmContainerActiveOrPending(state);
}

enum class DrmPromptChoice {
  kThisFilmOnly,
  kAutoSwitchProtectedFilms,
  kDismissForSession,
  kNeverForDomain,
};

enum class DrmFallbackReason {
  kNone,
  kUserRequested,
  kNavigatedAway,
  kContainerCrashed,
  kActivationFailed,
  kPolicyDisabled,
  kPlatformUnsupported,
};

enum class DrmTabActionKind {
  kNone,
  kShowPrompt,
  kHidePrompt,
  kActivateContainer,
  kReturnToChromium,
  kDestroyContainer,
};

struct DrmTabAction {
  DrmTabActionKind kind = DrmTabActionKind::kNone;
  DrmContainerBackend backend = DrmContainerBackend::kChromiumNative;
  uint64_t generation = 0;
  std::string target_url;
  std::string media_scope;
  DrmFallbackReason fallback_reason = DrmFallbackReason::kNone;
  bool persist_auto_switch_eme = false;
  std::string add_to_denylist_host;
};

class DrmTabStateMachine {
 public:
  DrmTabStateMachine(DrmPlatform platform,
                     bool system_drm_available,
                     bool is_otr)
      : platform_(platform),
        system_drm_available_(system_drm_available),
        is_otr_(is_otr) {}

  DrmTabState state() const { return state_; }
  DrmPlatform platform() const { return platform_; }
  bool is_otr() const { return is_otr_; }
  DrmContainerBackend active_backend() const { return active_backend_; }
  uint64_t generation() const { return generation_; }
  const std::string& current_url() const { return current_url_; }
  const std::string& active_scope() const { return active_scope_; }
  DrmFallbackReason last_fallback_reason() const {
    return last_fallback_reason_;
  }

  DrmTabAction OnNavigationCommitted(std::string_view raw_url,
                                     const DrmRoutingConfig& config) {
    current_url_ = std::string(raw_url);
    const DrmContainerBackend preferred =
        SelectDrmBackend(platform_, system_drm_available_);
    const DrmDomainClass cls = ClassifyDrmDomain(raw_url, config);

    if (preferred == DrmContainerBackend::kChromiumNative || !config.enabled) {
      return TransitionAwayIfNeeded(
          !config.enabled ? DrmFallbackReason::kPolicyDisabled
                          : DrmFallbackReason::kPlatformUnsupported);
    }

    if (cls == DrmDomainClass::kDedicatedStreaming &&
        config.auto_switch_dedicated_domains) {
      if (state_ == DrmTabState::kSystemContainer ||
          state_ == DrmTabState::kActivating) {
        if (active_backend_ == preferred) {
          active_scope_.clear();
          return DrmTabAction{};
        }
      }
      return BeginActivation(preferred, raw_url, /*scope=*/{});
    }

    if (cls == DrmDomainClass::kOnDemandEmeOnly ||
        (cls == DrmDomainClass::kDedicatedStreaming &&
         !config.auto_switch_dedicated_domains)) {
      const std::string new_scope = ComputeProtectedMediaScope(raw_url);
      if (state_ == DrmTabState::kSystemContainer ||
          state_ == DrmTabState::kActivating) {
        if (!active_scope_.empty() && new_scope == active_scope_) {
          return DrmTabAction{};
        }
        return BeginReturnToChromium(DrmFallbackReason::kNavigatedAway);
      }
      if (state_ == DrmTabState::kPromptPending &&
          new_scope != pending_prompt_scope_) {
        return DismissPromptOnly();
      }
      return DrmTabAction{};
    }

    return TransitionAwayIfNeeded(DrmFallbackReason::kNavigatedAway);
  }

  DrmTabAction OnEmePlaybackFailure(std::string_view raw_url,
                                    const DrmRoutingConfig& config) {
    if (state_ != DrmTabState::kChromium) {
      return DrmTabAction{};
    }
    const DrmContainerBackend preferred =
        SelectDrmBackend(platform_, system_drm_available_);
    if (preferred == DrmContainerBackend::kChromiumNative || !config.enabled) {
      return DrmTabAction{};
    }
    const DrmDomainClass cls = ClassifyDrmDomain(raw_url, config);
    if (cls == DrmDomainClass::kNone) {
      return DrmTabAction{};
    }
    const ParsedDrmUrl parsed = ParseDrmUrl(raw_url);
    if (!parsed.valid || dismissed_hosts_.count(parsed.host) > 0) {
      return DrmTabAction{};
    }
    const std::string scope = ComputeProtectedMediaScope(raw_url);
    if (scope.empty() || dismissed_scopes_.count(scope) > 0) {
      return DrmTabAction{};
    }

    current_url_ = std::string(raw_url);
    if (config.auto_switch_on_demand_eme) {
      return BeginActivation(preferred, raw_url, scope);
    }

    state_ = DrmTabState::kPromptPending;
    pending_prompt_url_ = std::string(raw_url);
    pending_prompt_scope_ = scope;
    pending_prompt_host_ = parsed.host;
    DrmTabAction action;
    action.kind = DrmTabActionKind::kShowPrompt;
    action.backend = preferred;
    action.generation = generation_;
    action.target_url = pending_prompt_url_;
    action.media_scope = pending_prompt_scope_;
    return action;
  }

  DrmTabAction OnPromptDecision(DrmPromptChoice choice, uint64_t generation) {
    if (state_ != DrmTabState::kPromptPending || generation != generation_) {
      return DrmTabAction{};
    }
    const std::string url = pending_prompt_url_;
    const std::string scope = pending_prompt_scope_;
    const std::string host = pending_prompt_host_;
    ClearPendingPrompt();

    switch (choice) {
      case DrmPromptChoice::kThisFilmOnly:
      case DrmPromptChoice::kAutoSwitchProtectedFilms: {
        const DrmContainerBackend preferred =
            SelectDrmBackend(platform_, system_drm_available_);
        if (preferred == DrmContainerBackend::kChromiumNative) {
          state_ = DrmTabState::kChromium;
          return DrmTabAction{};
        }
        DrmTabAction action = BeginActivation(preferred, url, scope);
        action.persist_auto_switch_eme =
            (choice == DrmPromptChoice::kAutoSwitchProtectedFilms);
        return action;
      }
      case DrmPromptChoice::kDismissForSession: {
        if (!scope.empty()) {
          dismissed_scopes_.insert(scope);
        }
        state_ = DrmTabState::kChromium;
        DrmTabAction action;
        action.kind = DrmTabActionKind::kHidePrompt;
        action.generation = generation_;
        return action;
      }
      case DrmPromptChoice::kNeverForDomain: {
        if (!host.empty()) {
          dismissed_hosts_.insert(host);
        }
        state_ = DrmTabState::kChromium;
        DrmTabAction action;
        action.kind = DrmTabActionKind::kHidePrompt;
        action.generation = generation_;
        action.add_to_denylist_host = host;
        return action;
      }
    }
    return DrmTabAction{};
  }

  bool OnContainerActivated(uint64_t generation) {
    if (state_ != DrmTabState::kActivating || generation != generation_) {
      return false;
    }
    state_ = DrmTabState::kSystemContainer;
    return true;
  }

  DrmTabAction OnContainerActivationFailed(uint64_t generation) {
    if (state_ != DrmTabState::kActivating || generation != generation_) {
      return DrmTabAction{};
    }
    return ResetToChromium(DrmTabActionKind::kDestroyContainer,
                           DrmFallbackReason::kActivationFailed,
                           /*include_url=*/false);
  }

  DrmTabAction OnContainerCrashed(uint64_t generation) {
    if ((state_ != DrmTabState::kSystemContainer &&
         state_ != DrmTabState::kActivating) ||
        generation != generation_) {
      return DrmTabAction{};
    }
    return ResetToChromium(DrmTabActionKind::kReturnToChromium,
                           DrmFallbackReason::kContainerCrashed,
                           /*include_url=*/true);
  }

  DrmTabAction OnUserSwitchToChromium() {
    if (state_ == DrmTabState::kPromptPending) {
      if (!pending_prompt_scope_.empty()) {
        dismissed_scopes_.insert(pending_prompt_scope_);
      }
      return DismissPromptOnly();
    }
    if (state_ == DrmTabState::kSystemContainer ||
        state_ == DrmTabState::kActivating) {
      if (!active_scope_.empty()) {
        dismissed_scopes_.insert(active_scope_);
      }
      return BeginReturnToChromium(DrmFallbackReason::kUserRequested);
    }
    return DrmTabAction{};
  }

  bool OnReturnedToChromium(uint64_t generation) {
    if (state_ != DrmTabState::kReturningToChromium ||
        generation != generation_) {
      return false;
    }
    state_ = DrmTabState::kChromium;
    active_backend_ = DrmContainerBackend::kChromiumNative;
    active_scope_.clear();
    return true;
  }

  DrmTabAction OnTabClosed() {
    const DrmTabActionKind kind = IsDrmContainerActiveOrPending(state_)
                                      ? DrmTabActionKind::kDestroyContainer
                                      : DrmTabActionKind::kNone;
    return ResetToChromium(kind, last_fallback_reason_, /*include_url=*/false);
  }

  // Live Kill Switch / policy update: turning `config.enabled` off (or adding
  // the current site to `user_denylist`) immediately reverts to native Chromium
  // without requiring a restart.
  DrmTabAction OnPolicyConfigChanged(const DrmRoutingConfig& config) {
    if (!config.enabled ||
        (!current_url_.empty() &&
         ClassifyDrmDomain(current_url_, config) == DrmDomainClass::kNone)) {
      return TransitionAwayIfNeeded(DrmFallbackReason::kPolicyDisabled);
    }
    return DrmTabAction{};
  }

  // Runtime availability loss (e.g., Windows WebView2 Runtime missing or
  // invalidated): fails open cleanly to native Chromium.
  DrmTabAction OnRuntimeUnavailable() {
    system_drm_available_ = false;
    if (state_ == DrmTabState::kPromptPending) {
      return DismissPromptOnly();
    }
    if (IsDrmContainerActiveOrPending(state_)) {
      return ResetToChromium(DrmTabActionKind::kDestroyContainer,
                             DrmFallbackReason::kPlatformUnsupported,
                             /*include_url=*/true);
    }
    return DrmTabAction{};
  }

 private:
  void ClearPendingPrompt() {
    pending_prompt_url_.clear();
    pending_prompt_scope_.clear();
    pending_prompt_host_.clear();
  }

  DrmTabAction ResetToChromium(DrmTabActionKind kind,
                               DrmFallbackReason reason,
                               bool include_url) {
    ++generation_;
    ClearPendingPrompt();
    state_ = DrmTabState::kChromium;
    active_backend_ = DrmContainerBackend::kChromiumNative;
    active_scope_.clear();
    last_fallback_reason_ = reason;
    DrmTabAction action;
    action.kind = kind;
    action.generation = generation_;
    if (include_url) {
      action.target_url = current_url_;
    }
    if (kind != DrmTabActionKind::kNone) {
      action.fallback_reason = reason;
    }
    return action;
  }

  DrmTabAction DismissPromptOnly() {
    ClearPendingPrompt();
    state_ = DrmTabState::kChromium;
    DrmTabAction action;
    action.kind = DrmTabActionKind::kHidePrompt;
    action.generation = generation_;
    return action;
  }

  DrmTabAction BeginActivation(DrmContainerBackend backend,
                               std::string_view url,
                               std::string_view scope) {
    ClearPendingPrompt();
    ++generation_;
    state_ = DrmTabState::kActivating;
    active_backend_ = backend;
    active_scope_ = std::string(scope);
    last_fallback_reason_ = DrmFallbackReason::kNone;
    DrmTabAction action;
    action.kind = DrmTabActionKind::kActivateContainer;
    action.backend = backend;
    action.generation = generation_;
    action.target_url = std::string(url);
    action.media_scope = active_scope_;
    return action;
  }

  DrmTabAction BeginReturnToChromium(DrmFallbackReason reason) {
    ClearPendingPrompt();
    ++generation_;
    state_ = DrmTabState::kReturningToChromium;
    last_fallback_reason_ = reason;
    DrmTabAction action;
    action.kind = DrmTabActionKind::kReturnToChromium;
    action.backend = active_backend_;
    action.generation = generation_;
    action.target_url = current_url_;
    action.fallback_reason = reason;
    return action;
  }

  DrmTabAction TransitionAwayIfNeeded(DrmFallbackReason reason) {
    if (state_ == DrmTabState::kPromptPending) {
      return DismissPromptOnly();
    }
    if (state_ == DrmTabState::kSystemContainer ||
        state_ == DrmTabState::kActivating) {
      return BeginReturnToChromium(reason);
    }
    return DrmTabAction{};
  }

  DrmPlatform platform_ = DrmPlatform::kOther;
  bool system_drm_available_ = false;
  bool is_otr_ = false;
  DrmTabState state_ = DrmTabState::kChromium;
  DrmContainerBackend active_backend_ = DrmContainerBackend::kChromiumNative;
  uint64_t generation_ = 0;
  std::string current_url_;
  std::string active_scope_;
  std::string pending_prompt_url_;
  std::string pending_prompt_scope_;
  std::string pending_prompt_host_;
  std::set<std::string> dismissed_scopes_;
  std::set<std::string> dismissed_hosts_;
  DrmFallbackReason last_fallback_reason_ = DrmFallbackReason::kNone;
};

// ---------------------------------------------------------------------------
// Multi-Profile & Incognito (OTR) Storage Isolation + Cookie Sync Policy
// ---------------------------------------------------------------------------

struct DrmStoragePolicy {
  bool persistent = false;
  bool allow_cookie_sync_from_profile = false;
  bool allow_cookie_writeback_to_profile = false;
  bool destroy_on_tab_close = true;
  std::string profile_storage_id;
};

inline DrmStoragePolicy ComputeDrmStoragePolicy(bool is_otr,
                                                std::string_view profile_id) {
  if (is_otr || profile_id.empty()) {
    // Incognito / OTR (or missing profile ID) strictly fails closed:
    // non-persistent store, zero profile cookie sharing, destroy on tab close.
    return DrmStoragePolicy{};
  }
  return DrmStoragePolicy{
      .persistent = true,
      .allow_cookie_sync_from_profile = true,
      .allow_cookie_writeback_to_profile = true,
      .destroy_on_tab_close = false,
      .profile_storage_id = std::string(profile_id),
  };
}

enum class DrmSameSite { kUnspecified, kNone, kLax, kStrict };

struct DrmCookieRecord {
  std::string name;
  std::string value;
  std::string domain;
  std::string path = "/";
  bool secure = false;
  bool http_only = false;
  DrmSameSite same_site = DrmSameSite::kLax;
  // 0 indicates a session cookie; positive values are Unix timestamps (sec).
  int64_t expires_unix_sec = 0;
  bool host_only = false;
};

struct DrmCookieSyncContext {
  bool source_is_otr = false;
  bool target_is_otr = false;
  std::string_view source_profile_id;
  std::string_view target_profile_id;
  int64_t now_unix_sec = 0;
};

inline bool HasCookieControlChars(std::string_view s) {
  for (char c : s) {
    const unsigned char uc = static_cast<unsigned char>(c);
    if (uc < 0x20 || uc == 0x7F) return true;
  }
  return false;
}

inline bool DrmCookiePathMatches(std::string_view request_path,
                                 std::string_view cookie_path) {
  if (cookie_path.empty() || cookie_path.front() != '/') return false;
  if (request_path == cookie_path) return true;
  if (request_path.size() <= cookie_path.size() ||
      request_path.substr(0, cookie_path.size()) != cookie_path) {
    return false;
  }
  return cookie_path.back() == '/' || request_path[cookie_path.size()] == '/';
}

inline bool ShouldSyncCookieForTarget(const DrmCookieRecord& cookie,
                                      std::string_view target_url,
                                      const DrmCookieSyncContext& ctx) {
  // P0 Security Red Line: never bridge cookies across OTR/Normal or Profiles.
  if (ctx.source_is_otr || ctx.target_is_otr) return false;
  if (ctx.source_profile_id.empty() || ctx.target_profile_id.empty() ||
      ctx.source_profile_id != ctx.target_profile_id) {
    return false;
  }
  if (cookie.name.empty() || HasCookieControlChars(cookie.name) ||
      HasCookieControlChars(cookie.value)) {
    return false;
  }
  if (cookie.expires_unix_sec < 0 ||
      (cookie.expires_unix_sec > 0 &&
       cookie.expires_unix_sec <= ctx.now_unix_sec)) {
    return false;
  }

  const ParsedDrmUrl parsed = ParseDrmUrl(target_url);
  if (!parsed.valid) return false;
  if (cookie.secure && parsed.scheme != "https") return false;
  if (cookie.same_site == DrmSameSite::kNone && !cookie.secure) return false;

  // RFC 6265bis cookie name prefixes.
  const std::string_view name_sv(cookie.name);
  if (name_sv.starts_with("__Secure-") &&
      (!cookie.secure || parsed.scheme != "https")) {
    return false;
  }
  if (name_sv.starts_with("__Host-") &&
      (!cookie.secure || parsed.scheme != "https" || !cookie.host_only ||
       cookie.path != "/")) {
    return false;
  }

  std::string_view raw_domain = TrimAsciiSpaces(cookie.domain);
  while (!raw_domain.empty() && raw_domain.front() == '.') {
    raw_domain.remove_prefix(1);
  }
  const std::string cookie_domain = NormalizeDrmHost(raw_domain);
  if (cookie_domain.empty()) return false;
  if (!cookie.host_only && cookie_domain.find('.') == std::string::npos) {
    return false;  // Reject bare TLD / single-label domain cookies.
  }
  const bool domain_ok = cookie.host_only
                             ? (parsed.host == cookie_domain)
                             : DrmDomainMatchesRule(parsed.host, cookie_domain);
  return domain_ok && DrmCookiePathMatches(parsed.path, cookie.path);
}

// ---------------------------------------------------------------------------
// Host Browser Shortcut Passthrough Classification
// ---------------------------------------------------------------------------

enum class DrmHostShortcut {
  kNone, kCloseTab, kNewTab, kFocusLocation, kReload, kReloadBypassCache,
  kNextTab, kPrevTab, kZoomIn, kZoomOut, kZoomReset,
};

// Classifies ASCII key equivalents with primary modifier (Cmd on macOS, Ctrl
// on Windows) that must pass through the embedded system DRM container back to
// the host browser.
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
  const char k = AsciiToLower(ascii_key);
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
