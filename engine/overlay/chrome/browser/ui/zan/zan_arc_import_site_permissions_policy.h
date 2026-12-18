#ifndef CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_SITE_PERMISSIONS_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_SITE_PERMISSIONS_POLICY_H_

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_arc_import_policy.h"

// Pure standard C++20 policy for importing Chromium-family site permissions from
// `<profile>/Preferences` (`profile.content_settings.exceptions.<type>`).
// Zero Chromium headers so offline ASan/UBSan tests compile across macOS, Linux, and Windows.
namespace zan::arc {

inline constexpr size_t kMaxSitePermissions = 5000;

// Whitelisted Chromium content setting types (M160 content_settings_registry.cc +
// website_settings_info.cc:18-27, which maps hyphens to underscores under
// `profile.content_settings.exceptions.`).
enum class SitePermissionType {
  kNotifications,
  kGeolocation,
  kMediaStreamCamera,
  kMediaStreamMic,
  kPopups,
  kSound,
  kClipboard,
  kAutomaticDownloads,
  kJavascript,
  kImages,
  kCookies,
};

struct SitePermissionSpec {
  SitePermissionType type;
  std::string_view pref_key;
  // Matches PermissionSettingsInfo::EXCEPTIONS_ON_SECURE_ORIGINS_ONLY in M160 content_settings_registry.cc.
  bool secure_origins_only;
  // False for high-sensitivity hardware/privacy permissions (camera, mic, geolocation, clipboard):
  // only explicit Block decisions are imported; Allow grants are skipped so the user re-confirms in Zan.
  bool import_allow;
};

inline constexpr std::array<SitePermissionSpec, 11> kSitePermissionSpecs = {{
    {SitePermissionType::kNotifications, "notifications", true, true},
    {SitePermissionType::kGeolocation, "geolocation", true, false},
    {SitePermissionType::kMediaStreamCamera, "media_stream_camera", true, false},
    {SitePermissionType::kMediaStreamMic, "media_stream_mic", true, false},
    {SitePermissionType::kPopups, "popups", false, true},
    {SitePermissionType::kSound, "sound", false, true},
    {SitePermissionType::kClipboard, "clipboard", true, false},
    {SitePermissionType::kAutomaticDownloads, "automatic_downloads", true, true},
    {SitePermissionType::kJavascript, "javascript", false, true},
    {SitePermissionType::kImages, "images", false, true},
    {SitePermissionType::kCookies, "cookies", false, true},
}};

enum class SitePermissionDecision {
  kAllow = 1,  // CONTENT_SETTING_ALLOW
  kBlock = 2,  // CONTENT_SETTING_BLOCK
};

enum class SitePermissionsStatus {
  kOk,
  kMissing,
  kPermissionDenied,
  kReadFailed,
  kUnavailable,
};

struct SitePermissionEntry {
  SitePermissionType type = SitePermissionType::kNotifications;
  std::string origin;  // Canonical "scheme://host[:port]" (default ports stripped)
  SitePermissionDecision decision = SitePermissionDecision::kBlock;
  int64_t last_modified_us = 0;  // Windows epoch microseconds, 0 if unknown
};

struct SitePermissionsTally {
  int imported = 0;
  int existing = 0;
  int skipped_pattern = 0;
  int skipped_setting = 0;
  int skipped_expired = 0;
  int skipped_ephemeral = 0;
  int skipped_insecure = 0;
  int skipped_sensitive_allow = 0;
  int skipped_limit = 0;

  int Skipped() const {
    return skipped_pattern + skipped_setting + skipped_expired + skipped_ephemeral + skipped_insecure +
           skipped_sensitive_allow + skipped_limit;
  }
};

struct SitePermissionsScanDecision {
  int count = 0;
  std::string error;
};

struct SitePermissionsResult {
  std::string status;  // "done" or "error"
  std::string error;
};

namespace site_perms_internal {

inline bool IsAsciiAlpha(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

inline bool IsAsciiDigit(char c) {
  return c >= '0' && c <= '9';
}

inline bool IsAsciiHex(char c) {
  return IsAsciiDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

inline char ToAsciiLower(char c) {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

inline std::optional<int> ParsePort(std::string_view s) {
  if (s.empty() || s.size() > 5 || s.front() == '0') return std::nullopt;
  int v = 0;
  for (char c : s) {
    if (!IsAsciiDigit(c)) return std::nullopt;
    v = v * 10 + (c - '0');
  }
  if (v < 1 || v > 65535) return std::nullopt;
  return v;
}

inline bool IsLoopbackHost(std::string_view host_lower) {
  return host_lower == "localhost" || host_lower == "127.0.0.1" || host_lower == "[::1]" ||
         host_lower.ends_with(".localhost");
}

inline bool ValidateRegularHost(std::string_view host_lower) {
  if (host_lower.empty() || host_lower.size() > 253) return false;
  if (host_lower.front() == '.' || host_lower.back() == '.' || host_lower.front() == '-' ||
      host_lower.back() == '-') {
    return false;
  }
  bool prev_dot = false;
  for (char c : host_lower) {
    const bool ok = (c >= 'a' && c <= 'z') || IsAsciiDigit(c) || c == '.' || c == '-';
    if (!ok) return false;
    if (c == '.') {
      if (prev_dot) return false;
      prev_dot = true;
    } else {
      prev_dot = false;
    }
  }
  return true;
}

inline bool ValidateIpv6Host(std::string_view host_lower) {
  if (host_lower.size() < 4 || host_lower.front() != '[' || host_lower.back() != ']') return false;
  const std::string_view inner = host_lower.substr(1, host_lower.size() - 2);
  bool has_colon = false;
  for (char c : inner) {
    if (c == ':') {
      has_colon = true;
    } else if (!IsAsciiHex(c) && c != '.') {
      return false;
    }
  }
  return has_colon;
}

inline std::optional<int64_t> ParseInt64(const Json* j) {
  if (!j) return std::nullopt;
  if (j->type == Json::Type::kNumber) {
    if (!std::isfinite(j->number) || std::floor(j->number) != j->number ||
        std::abs(j->number) > 9007199254740992.0) {
      return std::nullopt;
    }
    return static_cast<int64_t>(j->number);
  }
  if (j->type == Json::Type::kString) {
    const std::string_view s = j->string;
    if (s.empty() || s.size() > 20) return std::nullopt;
    size_t i = 0;
    bool neg = false;
    if (s.front() == '-') {
      neg = true;
      i = 1;
      if (i == s.size()) return std::nullopt;
    }
    uint64_t acc = 0;
    const uint64_t limit = neg ? static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) + 1ULL
                               : static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
    for (; i < s.size(); ++i) {
      const char c = s.at(i);
      if (!IsAsciiDigit(c)) return std::nullopt;
      const uint64_t digit = static_cast<uint64_t>(c - '0');
      if (acc > (limit - digit) / 10ULL) return std::nullopt;
      acc = acc * 10ULL + digit;
    }
    if (neg) {
      if (acc == static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) + 1ULL) {
        return std::numeric_limits<int64_t>::min();
      }
      return -static_cast<int64_t>(acc);
    }
    return static_cast<int64_t>(acc);
  }
  return std::nullopt;
}

}  // namespace site_perms_internal

// Parses a Chromium `profile.content_settings.exceptions` key `"<primary>,<secondary>"`.
// Accepts ONLY concrete http/https origins with secondary pattern `"*"` (rejects wildcards,
// `[*.]` domain patterns, extensions, chrome://, file://, paths, queries, fragments, userinfo).
inline bool ParseConcreteOriginPattern(std::string_view pattern_key, std::string& out_origin, bool& out_is_secure) {
  out_origin.clear();
  out_is_secure = false;
  const size_t comma = pattern_key.find(',');
  if (comma == std::string_view::npos || pattern_key.find(',', comma + 1) != std::string_view::npos) {
    return false;
  }
  const std::string_view primary = pattern_key.substr(0, comma);
  const std::string_view secondary = pattern_key.substr(comma + 1);
  if (secondary != "*" || primary.empty()) return false;

  for (char c : primary) {
    if (static_cast<unsigned char>(c) <= 0x20u || c == 0x7f || c == '*' || c == '@' || c == '?' || c == '#') {
      return false;
    }
  }

  std::string_view scheme;
  std::string_view rest;
  if (primary.size() > 8 && site_perms_internal::ToAsciiLower(primary.at(0)) == 'h' &&
      site_perms_internal::ToAsciiLower(primary.at(1)) == 't' &&
      site_perms_internal::ToAsciiLower(primary.at(2)) == 't' &&
      site_perms_internal::ToAsciiLower(primary.at(3)) == 'p' &&
      site_perms_internal::ToAsciiLower(primary.at(4)) == 's' && primary.substr(5, 3) == "://") {
    scheme = "https";
    rest = primary.substr(8);
  } else if (primary.size() > 7 && site_perms_internal::ToAsciiLower(primary.at(0)) == 'h' &&
             site_perms_internal::ToAsciiLower(primary.at(1)) == 't' &&
             site_perms_internal::ToAsciiLower(primary.at(2)) == 't' &&
             site_perms_internal::ToAsciiLower(primary.at(3)) == 'p' && primary.substr(4, 3) == "://") {
    scheme = "http";
    rest = primary.substr(7);
  } else {
    return false;
  }

  // Allow at most a single trailing '/' (no non-empty path).
  const size_t slash = rest.find('/');
  if (slash != std::string_view::npos) {
    if (slash + 1 != rest.size()) return false;
    rest = rest.substr(0, slash);
  }
  if (rest.empty()) return false;

  std::string host_lower;
  std::optional<int> port;
  if (rest.front() == '[') {
    const size_t close = rest.find(']');
    if (close == std::string_view::npos) return false;
    const std::string_view raw_host = rest.substr(0, close + 1);
    host_lower.reserve(raw_host.size());
    for (char c : raw_host) host_lower.push_back(site_perms_internal::ToAsciiLower(c));
    if (!site_perms_internal::ValidateIpv6Host(host_lower)) return false;
    const std::string_view after = rest.substr(close + 1);
    if (!after.empty()) {
      if (after.front() != ':') return false;
      port = site_perms_internal::ParsePort(after.substr(1));
      if (!port) return false;
    }
  } else {
    const size_t colon = rest.find(':');
    const std::string_view raw_host = colon == std::string_view::npos ? rest : rest.substr(0, colon);
    host_lower.reserve(raw_host.size());
    for (char c : raw_host) host_lower.push_back(site_perms_internal::ToAsciiLower(c));
    if (!site_perms_internal::ValidateRegularHost(host_lower)) return false;
    if (colon != std::string_view::npos) {
      port = site_perms_internal::ParsePort(rest.substr(colon + 1));
      if (!port) return false;
    }
  }

  const int default_port = (scheme == "https") ? 443 : 80;
  out_origin = std::string(scheme) + "://" + host_lower;
  if (port && *port != default_port) {
    out_origin += ":" + std::to_string(*port);
  }
  out_is_secure = (scheme == "https") || site_perms_internal::IsLoopbackHost(host_lower);
  return true;
}

// Extracts eligible site permissions from Chromium `Preferences` JSON.
// Only whitelisted types, explicit Allow (1) / Block (2), durable (`model == 0` or omitted),
// non-expired, concrete http/https origin rules (and secure/loopback for secure-only types) are returned.
inline std::vector<SitePermissionEntry> ParseSitePermissions(const Json& prefs_root,
                                                             int64_t now_us,
                                                             SitePermissionsTally& tally,
                                                             size_t max_entries = kMaxSitePermissions) {
  std::vector<SitePermissionEntry> out;
  const Json* exceptions = prefs_root.Path({"profile", "content_settings", "exceptions"});
  if (!exceptions || exceptions->type != Json::Type::kDict) return out;

  std::map<std::pair<SitePermissionType, std::string>, size_t> index_by_key;

  for (const SitePermissionSpec& spec : kSitePermissionSpecs) {
    const Json* bucket = exceptions->Get(spec.pref_key);
    if (!bucket || bucket->type != Json::Type::kDict) continue;
    for (size_t i = 0; i < bucket->keys.size() && i < bucket->items.size(); ++i) {
      const std::string& pattern_key = bucket->keys.at(i);
      const Json& entry = bucket->items.at(i);
      if (entry.type != Json::Type::kDict) {
        ++tally.skipped_setting;
        continue;
      }

      // 1. Only explicit Allow (1) or Block (2) decisions.
      const auto setting_val = site_perms_internal::ParseInt64(entry.Get("setting"));
      if (!setting_val || (*setting_val != 1 && *setting_val != 2)) {
        ++tally.skipped_setting;
        continue;
      }

      // 2. Skip one-time / session-scoped / RWS grants (content_settings_pref.cc:131-140, 355-362).
      if (const Json* model = entry.Get("model")) {
        const auto m = site_perms_internal::ParseInt64(model);
        if (!m || *m != 0) {
          ++tally.skipped_ephemeral;
          continue;
        }
      }
      if (const Json* rws = entry.Get("decided_by_related_website_sets");
          rws && rws->type == Json::Type::kBool && rws->boolean) {
        ++tally.skipped_ephemeral;
        continue;
      }

      // 3. Skip expired entries (`expiration == "0"` or omitted means durable / no expiry).
      if (const Json* exp = entry.Get("expiration")) {
        const auto exp_us = site_perms_internal::ParseInt64(exp);
        if (!exp_us) {
          ++tally.skipped_expired;
          continue;
        }
        if (*exp_us > 0 && *exp_us <= now_us) {
          ++tally.skipped_expired;
          continue;
        }
      }

      // 4. Concrete http(s) origin with secondary pattern "*".
      std::string origin;
      bool is_secure = false;
      if (!ParseConcreteOriginPattern(pattern_key, origin, is_secure)) {
        ++tally.skipped_pattern;
        continue;
      }
      if (spec.secure_origins_only && !is_secure) {
        ++tally.skipped_insecure;
        continue;
      }

      // 5. Block-only policy for high-sensitivity types (camera, mic, geolocation, clipboard).
      if (*setting_val == 1 && !spec.import_allow) {
        ++tally.skipped_sensitive_allow;
        continue;
      }

      const int64_t last_mod = site_perms_internal::ParseInt64(entry.Get("last_modified")).value_or(0);
      const SitePermissionDecision decision =
          (*setting_val == 1) ? SitePermissionDecision::kAllow : SitePermissionDecision::kBlock;

      const auto dedup_key = std::pair(spec.type, origin);
      if (const auto it = index_by_key.find(dedup_key); it != index_by_key.end()) {
        if (last_mod > out.at(it->second).last_modified_us) {
          out.at(it->second).decision = decision;
          out.at(it->second).last_modified_us = last_mod;
        }
        continue;
      }
      if (out.size() >= max_entries) {
        ++tally.skipped_limit;
        continue;
      }
      index_by_key.emplace(dedup_key, out.size());
      out.push_back(SitePermissionEntry{spec.type, std::move(origin), decision, last_mod});
    }
  }
  return out;
}

inline SitePermissionsScanDecision SummarizeSitePermissionsScan(int count, SitePermissionsStatus status) {
  switch (status) {
    case SitePermissionsStatus::kOk:
      return {count, ""};
    case SitePermissionsStatus::kMissing:
      return {0, ""};
    case SitePermissionsStatus::kPermissionDenied:
      return {0, "site_permissions_permission_denied"};
    case SitePermissionsStatus::kReadFailed:
      return {0, "site_permissions_read_failed"};
    case SitePermissionsStatus::kUnavailable:
      return {0, "site_permissions_unavailable"};
  }
  return {0, "site_permissions_read_failed"};
}

inline SitePermissionsResult SummarizeSitePermissions(SitePermissionsStatus status,
                                                      const SitePermissionsTally& /*tally*/) {
  switch (status) {
    case SitePermissionsStatus::kOk:
    case SitePermissionsStatus::kMissing:
      return {"done", ""};
    case SitePermissionsStatus::kPermissionDenied:
      return {"error", "site_permissions_permission_denied"};
    case SitePermissionsStatus::kReadFailed:
      return {"error", "site_permissions_read_failed"};
    case SitePermissionsStatus::kUnavailable:
      return {"error", "site_permissions_unavailable"};
  }
  return {"error", "site_permissions_read_failed"};
}

}  // namespace zan::arc

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_ARC_IMPORT_SITE_PERMISSIONS_POLICY_H_
