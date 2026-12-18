#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SITE_CONTROLS_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SITE_CONTROLS_POLICY_H_

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace zan {

// Pure C++20 policy for Site Controls real-time site permissions and PWA
// install/open/uninstall actions. Zero Chromium header dependencies so offline
// ASan/UBSan + `-Wunsafe-buffer-usage -Werror` tests exercise exact logic.

inline constexpr size_t kMaxSiteControlsUrlBytes = 4096;

// One-shot profile pref: set once Zan has migrated the Automatic
// Picture-in-Picture default from Ask to Allow (or the user picked a default
// from Settings), so a later explicit choice is never overwritten again.
inline constexpr char kAutoPipDefaultAppliedPref[] =
    "zan.auto_pip_default_applied";

enum class SitePermissionKey {
  kCamera,
  kMicrophone,
  kGeolocation,
  kNotifications,
  kClipboard,
  kAutoPictureInPicture,
};

inline constexpr std::array<SitePermissionKey, 6> kAllSitePermissionKeys = {
    SitePermissionKey::kCamera,
    SitePermissionKey::kMicrophone,
    SitePermissionKey::kGeolocation,
    SitePermissionKey::kNotifications,
    SitePermissionKey::kClipboard,
    SitePermissionKey::kAutoPictureInPicture,
};

constexpr std::string_view SitePermissionKeyToString(
    SitePermissionKey key) noexcept {
  switch (key) {
    case SitePermissionKey::kCamera:
      return "camera";
    case SitePermissionKey::kMicrophone:
      return "microphone";
    case SitePermissionKey::kGeolocation:
      return "geolocation";
    case SitePermissionKey::kNotifications:
      return "notifications";
    case SitePermissionKey::kClipboard:
      return "clipboard";
    case SitePermissionKey::kAutoPictureInPicture:
      return "auto_pip";
  }
  return "";
}

constexpr std::optional<SitePermissionKey> ParseSitePermissionKey(
    std::string_view raw) noexcept {
  if (raw == "camera") {
    return SitePermissionKey::kCamera;
  }
  if (raw == "microphone") {
    return SitePermissionKey::kMicrophone;
  }
  if (raw == "geolocation") {
    return SitePermissionKey::kGeolocation;
  }
  if (raw == "notifications") {
    return SitePermissionKey::kNotifications;
  }
  if (raw == "clipboard") {
    return SitePermissionKey::kClipboard;
  }
  if (raw == "auto_pip") {
    return SitePermissionKey::kAutoPictureInPicture;
  }
  return std::nullopt;
}

constexpr bool IsSupportedPermissionKey(std::string_view raw) noexcept {
  return ParseSitePermissionKey(raw).has_value();
}

enum class SitePermissionSetting {
  kAsk,
  kAllow,
  kBlock,
};

constexpr std::string_view SitePermissionSettingToString(
    SitePermissionSetting setting) noexcept {
  switch (setting) {
    case SitePermissionSetting::kAllow:
      return "allow";
    case SitePermissionSetting::kBlock:
      return "block";
    case SitePermissionSetting::kAsk:
      return "ask";
  }
  return "ask";
}

constexpr std::optional<SitePermissionSetting> ParsePermissionSetting(
    std::string_view raw) noexcept {
  if (raw == "allow") {
    return SitePermissionSetting::kAllow;
  }
  if (raw == "block") {
    return SitePermissionSetting::kBlock;
  }
  if (raw == "ask" || raw == "default") {
    return SitePermissionSetting::kAsk;
  }
  return std::nullopt;
}

// Toggles Allow <-> Block (or Ask -> Allow), or resets to Ask when requested.
constexpr SitePermissionSetting ComputeNextPermissionSetting(
    SitePermissionSetting current,
    bool reset = false) noexcept {
  if (reset) {
    return SitePermissionSetting::kAsk;
  }
  switch (current) {
    case SitePermissionSetting::kAllow:
      return SitePermissionSetting::kBlock;
    case SitePermissionSetting::kBlock:
    case SitePermissionSetting::kAsk:
      return SitePermissionSetting::kAllow;
  }
  return SitePermissionSetting::kAllow;
}

// Zan allows Automatic Picture-in-Picture by default: migrate a regular
// profile's default once, only while it is still Chromium's Ask, so a default
// the user already set to Allow or Block is never overwritten.
constexpr bool ShouldApplyAutoPipDefaultAllow(
    bool is_regular_profile,
    bool already_applied,
    SitePermissionSetting current_default) noexcept {
  return is_regular_profile && !already_applied &&
         current_default == SitePermissionSetting::kAsk;
}

// Settings' global switch reads On only for an Allow default.
constexpr bool IsAutoPipDefaultEnabled(
    bool is_regular_profile,
    SitePermissionSetting current_default) noexcept {
  return is_regular_profile && current_default == SitePermissionSetting::kAllow;
}

constexpr SitePermissionSetting AutoPipDefaultSettingForToggle(
    bool enabled) noexcept {
  return enabled ? SitePermissionSetting::kAllow
                 : SitePermissionSetting::kBlock;
}

struct SitePermissionEntry {
  SitePermissionKey key = SitePermissionKey::kCamera;
  SitePermissionSetting state = SitePermissionSetting::kAsk;
  bool in_use = false;
  bool is_non_default = false;
};

constexpr bool ShouldExposeSitePermissionEntry(
    const SitePermissionEntry& entry) noexcept {
  return entry.in_use || entry.is_non_default;
}

enum class SitePwaState {
  kNone,
  kInstallable,
  kInstalled,
};

constexpr std::string_view SitePwaStateToString(SitePwaState state) noexcept {
  switch (state) {
    case SitePwaState::kInstallable:
      return "installable";
    case SitePwaState::kInstalled:
      return "installed";
    case SitePwaState::kNone:
      return "none";
  }
  return "none";
}

enum class SitePwaAction {
  kInstall,
  kOpen,
  kUninstall,
};

constexpr std::optional<SitePwaAction> ParseSitePwaAction(
    std::string_view raw) noexcept {
  if (raw == "install") {
    return SitePwaAction::kInstall;
  }
  if (raw == "uninstall") {
    return SitePwaAction::kUninstall;
  }
  if (raw == "open") {
    return SitePwaAction::kOpen;
  }
  return std::nullopt;
}

constexpr bool CanTriggerSitePwaAction(SitePwaState state,
                                       SitePwaAction action,
                                       bool can_uninstall = false) noexcept {
  switch (action) {
    case SitePwaAction::kInstall:
      return state == SitePwaState::kInstallable;
    case SitePwaAction::kUninstall:
      return state == SitePwaState::kInstalled && can_uninstall;
    case SitePwaAction::kOpen:
      return state == SitePwaState::kInstalled;
  }
  return false;
}

// Only http:// and https:// URLs with a non-empty host expose Site Controls
// permission toggles and PWA actions; internal pages, file URLs, data URLs,
// and blank tabs are hidden and rejected by RPC handlers.
constexpr bool IsSiteControlsOriginAllowed(std::string_view raw_url) noexcept {
  while (!raw_url.empty() &&
         (raw_url.front() == ' ' || raw_url.front() == '\t' ||
          raw_url.front() == '\r' || raw_url.front() == '\n')) {
    raw_url.remove_prefix(1);
  }
  while (!raw_url.empty() &&
         (raw_url.back() == ' ' || raw_url.back() == '\t' ||
          raw_url.back() == '\r' || raw_url.back() == '\n')) {
    raw_url.remove_suffix(1);
  }
  if (raw_url.empty() || raw_url.size() > kMaxSiteControlsUrlBytes) {
    return false;
  }
  auto eq_ascii_ci = [](std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
      return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
      char ca = a[i];
      if (ca >= 'A' && ca <= 'Z') {
        ca = static_cast<char>(ca - 'A' + 'a');
      }
      if (ca != b[i]) {
        return false;
      }
    }
    return true;
  };
  size_t prefix_len = 0;
  if (raw_url.size() > 7 && eq_ascii_ci(raw_url.substr(0, 7), "http://")) {
    prefix_len = 7;
  } else if (raw_url.size() > 8 &&
             eq_ascii_ci(raw_url.substr(0, 8), "https://")) {
    prefix_len = 8;
  } else {
    return false;
  }
  std::string_view rest = raw_url.substr(prefix_len);
  // Extract authority before '/', '?', or '#'.
  size_t auth_end = rest.size();
  for (size_t i = 0; i < rest.size(); ++i) {
    const char c = rest[i];
    if (c == '/' || c == '?' || c == '#') {
      auth_end = i;
      break;
    }
  }
  std::string_view authority = rest.substr(0, auth_end);
  if (authority.empty()) {
    return false;
  }
  // Strip optional userinfo (`user@host`).
  const size_t at = authority.rfind('@');
  if (at != std::string_view::npos) {
    authority.remove_prefix(at + 1);
  }
  if (authority.empty()) {
    return false;
  }
  // Reject bare port like `:8080` or empty IPv6 brackets `[]`.
  if (authority.front() == ':') {
    return false;
  }
  if (authority.front() == '[') {
    const size_t close = authority.find(']');
    if (close == std::string_view::npos || close <= 1) {
      return false;
    }
    return true;
  }
  // Reject whitespace/control chars in host.
  for (const char c : authority) {
    if (static_cast<unsigned char>(c) <= 0x20) {
      return false;
    }
  }
  return true;
}

// Both inputs are serialized origins. Never compare by suffix, strip ports,
// or let an empty/missing confirmation authorize deletion.
constexpr bool MatchesSiteDataOrigin(std::string_view committed,
                                     std::string_view confirmed) noexcept {
  return IsSiteControlsOriginAllowed(committed) && committed == confirmed;
}

// The network service canonicalizes Domain cookies with a leading dot.
// Match CookieBase::IsDomainMatch, including the label boundary. Cookies
// follow domain and partition rules, even if source metadata is missing.
constexpr bool MatchesSiteCookie(std::string_view host,
                                 std::string_view domain,
                                 bool same_partition) noexcept {
  if (!same_partition || host.empty() || domain.empty()) {
    return false;
  }
  return host == domain ||
         (domain.starts_with('.') && domain.size() > 1 &&
          (host == domain.substr(1) || host.ends_with(domain)));
}

// Input is decoded UTF-16 from Chromium. Remove controls, bidi overrides and
// line breaks, and never truncate between surrogate halves.
inline std::u16string SiteCertificateName(std::u16string_view name) {
  constexpr size_t kLimit = 128;
  std::u16string out;
  bool space = false;
  for (size_t i = 0; i < name.size() && out.size() < kLimit; ++i) {
    const char16_t c = name[i];
    if (c <= u' ' || (c >= 0x7f && c <= 0xa0) || c == 0x061c ||
        (c >= 0x200b && c <= 0x200f) || (c >= 0x2028 && c <= 0x202e) ||
        (c >= 0x2060 && c <= 0x206f) || c == 0xfeff) {
      space = !out.empty();
      continue;
    }
    const bool pair = c >= 0xd800 && c <= 0xdbff;
    if ((c >= 0xdc00 && c <= 0xdfff) ||
        (pair && (i + 1 == name.size() || name[i + 1] < 0xdc00 ||
                  name[i + 1] > 0xdfff))) {
      continue;
    }
    if (out.size() + space + 1 + pair > kLimit) {
      break;
    }
    if (space) {
      out.push_back(u' ');
      space = false;
    }
    out.push_back(c);
    if (pair) {
      out.push_back(name[++i]);
    }
  }
  return out;
}

struct SiteSecurity {
  std::string_view state = "internal";
  std::string_view summary = "Internal page";
  std::u16string issuer;
  std::u16string subject;
  double valid_from_ms = 0;
  double valid_to_ms = 0;
  bool has_certificate = false;
  bool mixed = false;
};

inline SiteSecurity DescribeSiteSecurity(std::string_view scheme,
                                         std::string_view level,
                                         bool mixed,
                                         bool has_certificate,
                                         std::u16string_view issuer,
                                         std::u16string_view subject,
                                         double from_ms,
                                         double to_ms,
                                         double now_ms) {
  SiteSecurity info;
  if (scheme != "https" && scheme != "http") {
    return info;
  }
  info.mixed = mixed;
  if (has_certificate) {
    info.has_certificate = true;
    info.issuer = SiteCertificateName(issuer);
    info.subject = SiteCertificateName(subject);
    info.valid_from_ms = from_ms;
    info.valid_to_ms = to_ms;
  }
  info.state = "warning";
  if (level == "dangerous") {
    info.summary = "Dangerous connection";
  } else if (mixed) {
    info.summary = "Mixed content";
  } else if (has_certificate && to_ms > 0 && now_ms > to_ms) {
    info.summary = "Certificate expired";
  } else if (has_certificate && from_ms > 0 && now_ms < from_ms) {
    info.summary = "Certificate not yet valid";
  } else if (level == "warning") {
    info.summary = "Connection warning";
  } else if (scheme == "https" && level == "secure" && has_certificate) {
    info.state = "secure";
    info.summary = "Connection is secure";
  } else {
    info.state = "insecure";
    info.summary = "Connection is not secure";
  }
  return info;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SITE_CONTROLS_POLICY_H_
