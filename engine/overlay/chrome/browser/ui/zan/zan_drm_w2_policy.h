#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DRM_W2_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DRM_W2_POLICY_H_

#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "chrome/browser/ui/zan/zan_drm_tab_policy.h"
#include "chrome/browser/ui/zan/zan_drm_tab_state.h"
#include "chrome/browser/ui/zan/zan_drm_wiring_policy.h"

namespace zan {

// Pure C++20 W2 browser-integration helpers (zero Chromium headers, safe under
// Windows min/max macros).

inline constexpr std::string_view DrmShortcutCommandName(
    DrmHostShortcut shortcut) {
  switch (shortcut) {
    case DrmHostShortcut::kNone:
      return "";
    case DrmHostShortcut::kCloseTab:
      return "closeTab";
    case DrmHostShortcut::kNewTab:
      return "newTab";
    case DrmHostShortcut::kFocusLocation:
      return "focusLocation";
    case DrmHostShortcut::kReload:
      return "reload";
    case DrmHostShortcut::kReloadBypassCache:
      return "reloadBypassCache";
    case DrmHostShortcut::kNextTab:
      return "nextTab";
    case DrmHostShortcut::kPrevTab:
      return "prevTab";
    case DrmHostShortcut::kZoomIn:
      return "zoomIn";
    case DrmHostShortcut::kZoomOut:
      return "zoomOut";
    case DrmHostShortcut::kZoomReset:
      return "zoomReset";
  }
  return "";
}

inline std::optional<DrmPromptChoice> ParseDrmPromptChoice(
    std::string_view raw) {
  if (raw == "this_film_only" || raw == "thisFilmOnly") {
    return DrmPromptChoice::kThisFilmOnly;
  }
  if (raw == "auto_switch" || raw == "autoSwitchProtectedFilms") {
    return DrmPromptChoice::kAutoSwitchProtectedFilms;
  }
  if (raw == "dismiss" || raw == "dismissForSession") {
    return DrmPromptChoice::kDismissForSession;
  }
  if (raw == "never_for_domain" || raw == "neverForDomain") {
    return DrmPromptChoice::kNeverForDomain;
  }
  return std::nullopt;
}

// Validates a JSON number `promptId` as a positive JS safe integer [1, 2^53-1].
inline std::optional<uint64_t> ParseDrmPromptId(double raw_id) {
  constexpr double kMaxSafeInt = 9007199254740991.0;
  if (!std::isfinite(raw_id) || raw_id < 1.0 || raw_id > kMaxSafeInt ||
      std::floor(raw_id) != raw_id) {
    return std::nullopt;
  }
  return static_cast<uint64_t>(raw_id);
}

// Returns the Invar capability unsupported_mask for `backend` on the in-process
// `ZanInvarLoader::Get()` route (Windows WebView2). macOS FairPlay containers
// mount through `libzan_remote.dylib` (`ZanWebViewApi`), not `ZanInvarLoader`.
inline std::optional<uint32_t> DrmInvarHostUnsupportedMask(
    DrmContainerBackend backend) {
  switch (backend) {
    case DrmContainerBackend::kWebView2:
      return 0u;
    case DrmContainerBackend::kWebKitFairPlay:
    case DrmContainerBackend::kChromiumNative:
      return std::nullopt;
  }
  return std::nullopt;
}

struct DrmEffectiveTabFields {
  std::string url;
  std::string title;
  std::string favicon_url;
  bool can_go_back = false;
  bool can_go_forward = false;
  bool is_loading = false;
  bool audible = false;
  bool muted = false;

  bool operator==(const DrmEffectiveTabFields&) const = default;
};

// Merges Chromium's tab display fields with the DRM container snapshot.
// While in_container is true, the container owns navigation/media display and
// `muted` reflects the user's mute choice rather than Chromium's parked mute.
inline DrmEffectiveTabFields MergeDrmTabDisplayFields(
    const DrmEffectiveTabFields& chromium,
    const DrmDisplaySnapshot& snap,
    bool user_muted) {
  if (!snap.in_container) {
    if (snap.activating) {
      // Chromium is already parked-muted while activating; keep user's mute.
      DrmEffectiveTabFields out = chromium;
      out.muted = user_muted;
      return out;
    }
    return chromium;
  }
  DrmEffectiveTabFields out = chromium;
  if (!snap.url.empty()) {
    out.url = snap.url;
  }
  if (!snap.title.empty()) {
    out.title = snap.title;
  }
  if (!snap.favicon_url.empty()) {
    out.favicon_url = snap.favicon_url;
  }
  // Back from the container's first page returns to Chromium's history.
  out.can_go_back = snap.can_go_back || chromium.can_go_back;
  out.can_go_forward = snap.can_go_forward;
  out.is_loading = snap.is_loading;
  out.audible = snap.is_audible;
  out.muted = user_muted;
  return out;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DRM_W2_POLICY_H_
