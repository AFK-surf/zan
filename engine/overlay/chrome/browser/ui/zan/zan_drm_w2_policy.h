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
  if (raw == "always_for_site" || raw == "alwaysForSite") {
    return DrmPromptChoice::kAlwaysForSite;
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
//
// Windows WebView2 per-bit status (`docs/mixed-drm-tab.md` section 6):
//   - kHiddenLoad: wired via invar#2708 `prepare_show` + kept-partition probe
//     verified on Real WebView2 131.0.2903.86 CI.
//   - kSilence: wired via `setMuted` + view teardown (`drm_container_surface`).
//   - kKeyboard: wired via `focus` + `onFocusChanged` + deferred focus flush
//     across `prepare_show`; real-window Windows keyboard focus verification
//     (alongside hidden load, silence, crash fallback, and shortcuts) is a
//     mandatory `v0.6.0` pre-release gate after cutting the dual-platform host
//     (per repo policy forbidding GCP builds for PRs and owner decisions on
//     2026-12-26T03:17Z and 2026-12-26T06:08Z).
//   - kHistory: wired via `canGoBack`/`canGoForward` snapshot & nav commands.
//   - kCrashReport: wired via renderer-end error event (verified on Real
//     WebView2 CI `errorAfterRendererEnd=true`).
//   - kShortcuts: wired via 51-row shortcut bridge (`drm_container_surface`).
//   - kCookies: wired via `DrmInitialCookies` + `DRM_CAPS_CKX` (verified on
//     Real WebView2 131.0.2903.86 CI for both kept=false and kept=true), plus
//     10s `PollPeriodicCookieWriteback()` parity with macOS.
// Mixed DRM Tab is enabled by default with no feature flag. On Windows,
// `IsSystemDrmAvailable()` currently checks the Invar UI library and capability
// bits without probing WebView2 Runtime upfront; machines missing WebView2
// Runtime fall back to Chromium on first container activation
// (`no_system_web_view` in `drm_container_surface.pion`, per-attempt fallback
// requiring user reload of the parked page). Latching missing Runtime as
// runtime-unavailable after first failure and restoring/reloading parked pages
// on activation failure are tracked as `v0.6.0` Windows pre-release gate /
// follow-up engine items.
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

// Decides whether the Windows in-process `zan_invar_shell.dll` DRM host is
// available without forcing `LoadLibraryW` during normal tab creation.
// Before any container is requested (`!load_attempted`), returns true so tabs
// that never open a DRM container pay zero DLL load cost; once a load attempt
// has completed, reports the real loaded + capability state.
inline bool IsWinDrmInvarCandidateAvailable(bool has_loader,
                                            bool load_attempted,
                                            bool loaded,
                                            bool caps_ready) {
  if (!has_loader) {
    return false;
  }
  if (!load_attempted) {
    return true;
  }
  return loaded && caps_ready;
}

struct DrmPinnedPageSource {
  std::string_view url;
  std::string_view title;
  bool has_container_title = false;
};

// Resolves the page URL and title fed into `PinnedRowTitle` for a pinned tab.
// Outside a DRM container, Chromium's URL/title are returned untouched so
// normal pinned tabs are bit-for-bit unchanged; inside a container, non-empty
// container URL/title take precedence while leaving user custom pin names to
// `PinnedRowTitle` and flagging `has_container_title` so an empty container
// title never mistakes Chromium's parked title for a live page title.
inline DrmPinnedPageSource ResolveDrmPinnedPageSource(
    bool in_container,
    std::string_view container_url,
    std::string_view container_title,
    std::string_view chromium_url,
    std::string_view chromium_title) {
  if (!in_container) {
    return {chromium_url, chromium_title, false};
  }
  auto has_non_space = [](std::string_view s) noexcept {
    for (char ch : s) {
      if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
        return true;
      }
    }
    return false;
  };
  const bool has_title = has_non_space(container_title);
  return {
      container_url.empty() ? chromium_url : container_url,
      has_title ? container_title : chromium_title,
      has_title,
  };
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
