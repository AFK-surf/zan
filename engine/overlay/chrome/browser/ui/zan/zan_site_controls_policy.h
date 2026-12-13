#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SITE_CONTROLS_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SITE_CONTROLS_POLICY_H_

#include <array>
#include <cstddef>
#include <optional>
#include <string_view>

namespace zan {

// Pure C++20 policy for Site Controls real-time site permissions and PWA
// install/open actions. Zero Chromium header dependencies so offline
// ASan/UBSan + `-Wunsafe-buffer-usage -Werror` tests exercise exact logic.

inline constexpr size_t kMaxSiteControlsUrlBytes = 4096;

enum class SitePermissionKey {
  kCamera,
  kMicrophone,
  kGeolocation,
  kNotifications,
  kClipboard,
};

inline constexpr std::array<SitePermissionKey, 5> kAllSitePermissionKeys = {
    SitePermissionKey::kCamera,
    SitePermissionKey::kMicrophone,
    SitePermissionKey::kGeolocation,
    SitePermissionKey::kNotifications,
    SitePermissionKey::kClipboard,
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
};

constexpr std::optional<SitePwaAction> ParseSitePwaAction(
    std::string_view raw) noexcept {
  if (raw == "install") {
    return SitePwaAction::kInstall;
  }
  if (raw == "open") {
    return SitePwaAction::kOpen;
  }
  return std::nullopt;
}

constexpr bool CanTriggerSitePwaAction(SitePwaState state,
                                       SitePwaAction action) noexcept {
  switch (action) {
    case SitePwaAction::kInstall:
      return state == SitePwaState::kInstallable;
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

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SITE_CONTROLS_POLICY_H_
