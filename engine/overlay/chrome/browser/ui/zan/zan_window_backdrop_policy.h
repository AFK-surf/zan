#ifndef CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_BACKDROP_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_BACKDROP_POLICY_H_

#include <optional>

namespace zan {

// Pure decision input for native OS translucent window backdrop
// (macOS NSVisualEffectView behind-window vibrancy / Windows 11 DWM Acrylic).
struct WindowBackdropInput {
  bool shell_enabled = false;
  bool is_normal = false;
  bool is_fullscreen = false;
  bool is_off_the_record = false;
  bool is_member = false;
  bool os_supported = false;
  bool reduce_transparency = false;
  bool software_renderer = false;
};

// Translucent OS backdrop is active only for standard non-private, non-member,
// windowed Zan browsers on supported hardware-accelerated OSes with system
// transparency enabled. Every other case falls back cleanly to opaque chrome.
inline constexpr bool ResolveWindowBackdropTranslucent(
    const WindowBackdropInput& in) noexcept {
  return in.shell_enabled && in.is_normal && !in.is_fullscreen &&
         !in.is_off_the_record && !in.is_member && in.os_supported &&
         !in.reduce_transparency && !in.software_renderer;
}

enum class BackdropAppearance {
  kAuto,
  kLight,
  kDark,
};

inline constexpr BackdropAppearance ResolveBackdropAppearance(
    std::optional<bool> forced_dark) noexcept {
  if (!forced_dark.has_value()) {
    return BackdropAppearance::kAuto;
  }
  return *forced_dark ? BackdropAppearance::kDark : BackdropAppearance::kLight;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_WINDOW_BACKDROP_POLICY_H_
