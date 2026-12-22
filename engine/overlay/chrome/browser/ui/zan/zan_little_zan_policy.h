#ifndef CHROME_BROWSER_UI_ZAN_ZAN_LITTLE_ZAN_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_LITTLE_ZAN_POLICY_H_

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string_view>
#include <utility>

namespace zan {

inline constexpr char kLittleZanExternalLinks[] =
    "zan.little_zan_external_links";
inline constexpr int kLittleZanBarHeight = 41;
inline constexpr int kLittleZanCommandId = 50114;

// Windows: the bar draws the window's own buttons (Minimize, Maximize or
// Restore, Close; `winCaptionButtons`), so the whole top row is the bar's and
// none of it DWM's: DWM keeps a 1 px top frame alone (Windows 11's corners,
// shadow and top edge), never a caption to draw buttons in or hit-test them.
inline constexpr int kLittleZanDwmTopInset = 1;

// Windows top-edge resize band (aligned with Chromium's kResizeInsideBoundsSize
// = 5 DIP and kResizeAreaCornerSize = 16 DIP).
inline constexpr int kLittleZanTopResizeDip = 5;
inline constexpr int kLittleZanTopResizeCornerDip = 16;

constexpr int LittleZanWinNonClientHit(int x,
                                       int y,
                                       int width,
                                       int bar_px,
                                       int top_resize_px,
                                       int corner_px,
                                       bool maximized,
                                       bool fullscreen,
                                       bool can_resize,
                                       int ht_top,
                                       int ht_top_left,
                                       int ht_top_right,
                                       int ht_caption,
                                       int ht_nowhere) {
  if (!maximized && !fullscreen && can_resize && top_resize_px > 0 && y >= 0 &&
      y < top_resize_px) {
    const int eff_corner =
        corner_px > top_resize_px ? corner_px : top_resize_px;
    if (width > 0 && x >= 0 && x < eff_corner) {
      return ht_top_left;
    }
    if (width > 0 && x >= width - eff_corner && x < width) {
      return ht_top_right;
    }
    return ht_top;
  }
  if (y >= 0 && y < bar_px) {
    return ht_caption;
  }
  return ht_nowhere;
}

constexpr bool LittleZanChildShouldPassTopResizeHitTest(int y_in_root_px,
                                                        int top_resize_px,
                                                        bool maximized,
                                                        bool fullscreen,
                                                        bool can_resize) {
  return !maximized && !fullscreen && can_resize && top_resize_px > 0 &&
         y_in_root_px >= 0 && y_in_root_px < top_resize_px;
}

// LastFrame and in-flight bar replies can describe the previous backdrop.
// Leave Acrylic clear until the bar supplies this Space's tint alpha.
constexpr double LittleZanFrameAlpha(bool window_translucent,
                                     bool bar_translucent,
                                     double bar_alpha) {
  return !window_translucent ? 1.0 : bar_translucent ? bar_alpha : 0.0;
}

// The narrowest a Windows Little Zan may be: its three 46 DIP window buttons
// and, beside them, the Open in capsule.
inline constexpr int kLittleZanMinWidth = 240;

// What the bar's window buttons ask of the window (`minimize`,
// `toggleMaximize`); kNone for any other method.
enum class LittleZanWindowAct { kNone, kMinimize, kMaximize, kRestore };
constexpr LittleZanWindowAct LittleZanWindowActFor(std::string_view method,
                                                   bool maximized) {
  return method == "minimize" ? LittleZanWindowAct::kMinimize
         : method != "toggleMaximize" ? LittleZanWindowAct::kNone
         : maximized                  ? LittleZanWindowAct::kRestore
                                      : LittleZanWindowAct::kMaximize;
}

constexpr std::pair<int, int> LittleZanInsets(int width, bool right) {
  return {right ? 0 : width, right ? width : 0};
}

constexpr bool ValidLittleZanMenu(bool open, int height) {
  return open ? height > 0 && height <= 284 : height == 0;
}

constexpr bool LittleZanOverlayOpen(bool menu_open, bool url_edit_open) {
  return menu_open || url_edit_open;
}

// A user-selected menu action is independent of the external-link preference.
// Launchers must not turn a shortcut, search or custom protocol into a trusted
// HTTP navigation, even when Chromium resolves it to an HTTP URL.
enum class LittleZanSource { kMenu, kExternal, kIndirect };
constexpr bool AllowLittleZan(std::string_view scheme,
                              LittleZanSource source,
                              bool external_enabled) {
  return (scheme == "http" || scheme == "https") &&
         (source == LittleZanSource::kMenu ||
          (source == LittleZanSource::kExternal && external_enabled));
}

// History keys: Cmd/Ctrl+[ goes back and Cmd/Ctrl+] forward (the US-layout
// bracket keys, VKEY_OEM_4 and VKEY_OEM_6). The bar draws Back only; forward
// has these keys alone. Steps through the session history, 0 for any other key.
inline constexpr int kLittleZanBackKey = 0xDB;
inline constexpr int kLittleZanForwardKey = 0xDD;
constexpr int LittleZanHistoryStep(int key_code) {
  return key_code == kLittleZanBackKey      ? -1
         : key_code == kLittleZanForwardKey ? 1
                                            : 0;
}

// Reload keys: Cmd/Ctrl+R (and F5 on Windows) reloads the page; with Shift
// (or Ctrl+F5 on Windows) it bypasses the cache.
inline constexpr int kLittleZanReloadKey = 0x52;
inline constexpr int kLittleZanF5Key = 0x74;
inline constexpr int kLittleZanPromoteKey = 0x4F;
inline constexpr int kLittleZanCloseKey = 0x57;
inline constexpr int kLittleZanEscapeKey = 0x1B;
enum class LittleZanReload { kNone, kNormal, kBypassCache };
constexpr LittleZanReload LittleZanReloadFor(int key_code,
                                             bool command,
                                             bool shift,
                                             bool mac) {
  if (key_code == kLittleZanReloadKey && command) {
    return shift ? LittleZanReload::kBypassCache : LittleZanReload::kNormal;
  }
  if (!mac && key_code == kLittleZanF5Key && !shift) {
    return command ? LittleZanReload::kBypassCache : LittleZanReload::kNormal;
  }
  return LittleZanReload::kNone;
}

// Actions mapped from Invar's unhandled-key callback while the top bar holds
// native focus. macOS sends NSEvent hardware key codes (Shift=1, Ctrl=2,
// Opt=4, Cmd=8); Windows embed (`win_app.c`) sends Win32 VK_* codes and remote
// (`remote_win.cpp`) sends 1000+char codes (Shift=1, Ctrl=2, Alt=4, Win=8).
enum class LittleZanUnhandledKey {
  kNone,
  kClose,
  kPromote,
  kBack,
  kForward,
  kReload,
  kReloadBypassCache,
};
constexpr LittleZanUnhandledKey LittleZanUnhandledKeyFor(bool mac,
                                                         uint32_t code,
                                                         uint32_t mods,
                                                         bool overlay_open) {
  constexpr uint32_t kShift = 1u;
  const uint32_t primary = mac ? 8u : 2u;
  if (mods == primary) {
    if (code == (mac ? 31u : static_cast<uint32_t>(kLittleZanPromoteKey)) ||
        (!mac && code == 1111u)) {
      return LittleZanUnhandledKey::kPromote;
    }
    if (code == (mac ? 13u : static_cast<uint32_t>(kLittleZanCloseKey)) ||
        (!mac && code == 1119u)) {
      return LittleZanUnhandledKey::kClose;
    }
    if (code == (mac ? 33u : static_cast<uint32_t>(kLittleZanBackKey)) ||
        (!mac && code == 1091u)) {
      return LittleZanUnhandledKey::kBack;
    }
    if (code == (mac ? 30u : static_cast<uint32_t>(kLittleZanForwardKey)) ||
        (!mac && code == 1093u)) {
      return LittleZanUnhandledKey::kForward;
    }
    if (code == (mac ? 15u : static_cast<uint32_t>(kLittleZanReloadKey)) ||
        (!mac && code == 1114u)) {
      return LittleZanUnhandledKey::kReload;
    }
    if (!mac && code == static_cast<uint32_t>(kLittleZanF5Key)) {
      return LittleZanUnhandledKey::kReloadBypassCache;
    }
    return LittleZanUnhandledKey::kNone;
  }
  if (mods == (primary | kShift)) {
    if (code == (mac ? 15u : static_cast<uint32_t>(kLittleZanReloadKey)) ||
        (!mac && code == 1114u)) {
      return LittleZanUnhandledKey::kReloadBypassCache;
    }
    return LittleZanUnhandledKey::kNone;
  }
  if (mods == 0u) {
    if (!overlay_open &&
        (code == (mac ? 53u : static_cast<uint32_t>(kLittleZanEscapeKey)) ||
         (!mac && code == 17u))) {
      return LittleZanUnhandledKey::kClose;
    }
    if (!mac && code == static_cast<uint32_t>(kLittleZanF5Key)) {
      return LittleZanUnhandledKey::kReload;
    }
  }
  return LittleZanUnhandledKey::kNone;
}

// In-window URL editing uses the same http/https gate as opening Little Zan.
constexpr bool AllowLittleZanNavigation(std::string_view scheme) {
  return AllowLittleZan(scheme, LittleZanSource::kMenu, false);
}

// Little Zan has one page and no tab strip: a link that asks for a new tab or
// window (target=_blank, Cmd/Ctrl+click, middle click, window.open) opens in
// the window itself. There is no popup blocker here, so only when a person
// clicked. Every other disposition (save to disk, off the record) is refused.
enum class LittleZanTarget { kCurrent, kNewTabOrWindow, kOther };
constexpr bool AllowLittleZanOpen(std::string_view scheme,
                                  LittleZanTarget target,
                                  bool user_gesture) {
  return AllowLittleZanNavigation(scheme) &&
         (target == LittleZanTarget::kCurrent ||
          (target == LittleZanTarget::kNewTabOrWindow && user_gesture));
}

// Older Space records without an owner belong to the Default profile.
// A live WebContents cannot cross BrowserContexts.
constexpr bool LittleZanSpaceMatches(std::string_view profile,
                                     std::string_view owner,
                                     std::string_view id) {
  return !id.empty() && profile == (owner.empty() ? "Default" : owner);
}

// The page is a rounded card inset in the Space-colored frame, as in the main
// window (kPageFrameInsetDip, kZanInsetCornerRadius): the bar above it, the
// frame on the other three sides. A window too small for the frame keeps the
// page edge to edge.
struct LittleZanCard {
  int x = 0, y = 0, w = 0, h = 0;
  float radius = 0;
  constexpr bool operator==(const LittleZanCard&) const = default;
};
constexpr LittleZanCard LittleZanCardBounds(int width,
                                            int height,
                                            int inset,
                                            float radius) {
  const int top = std::min(kLittleZanBarHeight, std::max(height, 0));
  const bool framed = inset > 0 && width > 4 * inset && height - top > 4 * inset;
  const int pad = framed ? inset : 0;
  return {pad, top, std::max(width, 0) - 2 * pad,
          std::max(height, 0) - top - pad, framed ? radius : 0.0f};
}

// Opening: the window grows out of the place of the link that opened it. Time
// in ms, places in screen DIP. The curve and its length are Peek's
// (zan_peek_motion_policy.cc): a critically damped step that lands at 240 ms.
inline constexpr double kLittleZanZoomMs = 240;
inline constexpr double kLittleZanZoomStartScale = 0.22;
inline constexpr double kLittleZanZoomFadeMs = 85;
struct LittleZanZoom {
  // The window is drawn `scale` times its size with its middle at (cx, cy).
  double scale = 1, cx = 0, cy = 0, opacity = 1;
};
inline LittleZanZoom LittleZanZoomAt(double t_ms,
                                     double link_x,
                                     double link_y,
                                     double mid_x,
                                     double mid_y) {
  const double u = 8 * std::clamp(t_ms / kLittleZanZoomMs, 0.0, 1.0);
  const double p = (1 - (1 + u) * std::exp(-u)) / (1 - 9 * std::exp(-8.0));
  const double fade = std::clamp(t_ms / kLittleZanZoomFadeMs, 0.0, 1.0);
  return {std::lerp(kLittleZanZoomStartScale, 1.0, p),
          std::lerp(link_x, mid_x, p), std::lerp(link_y, mid_y, p),
          1 - (1 - fade) * (1 - fade)};
}

// Closing: back into the link, as Peek closes (zan_peek_motion_policy.cc):
// from where the window is drawn when it starts, over 180 ms eased out
// (cubic-bezier(0, 0, 0.58, 1), applied by the caller as `p`), fading as it
// goes.
inline constexpr double kLittleZanShrinkMs = 180;
inline constexpr double kLittleZanShrinkEase[4] = {0, 0, 0.58, 1};
constexpr LittleZanZoom LittleZanShrinkAt(double p,
                                          const LittleZanZoom& from,
                                          double link_x,
                                          double link_y) {
  p = std::clamp(p, 0.0, 1.0);
  return {from.scale + (kLittleZanZoomStartScale - from.scale) * p,
          from.cx + (link_x - from.cx) * p, from.cy + (link_y - from.cy) * p,
          from.opacity * (1 - p)};
}

// How far the shrink has gone `t_ms` after it began: kLittleZanShrinkEase
// solved for its y at x = t / kLittleZanShrinkMs.
constexpr double LittleZanShrinkProgress(double t_ms) {
  const double x = std::clamp(t_ms / kLittleZanShrinkMs, 0.0, 1.0);
  const auto bezier = [](double a, double b, double s) {
    return 3 * (1 - s) * (1 - s) * s * a + 3 * (1 - s) * s * s * b + s * s * s;
  };
  double low = 0, high = 1;
  for (int i = 0; i < 32; ++i) {
    const double mid = (low + high) / 2;
    (bezier(kLittleZanShrinkEase[0], kLittleZanShrinkEase[2], mid) < x ? low
                                                                       : high) =
        mid;
  }
  return bezier(kLittleZanShrinkEase[1], kLittleZanShrinkEase[3],
                (low + high) / 2);
}

// A link that starts Zan opens Little Zan first and the browser window after
// it, which would cover it. While Zan starts, Little Zan takes the front back
// from a window that took it by itself; a window the person chose keeps it.
inline constexpr double kLittleZanFrontHoldMs = 5000;
enum class LittleZanFront { kReclaim, kRelease };
constexpr LittleZanFront LittleZanFrontLost(double held_ms,
                                            bool by_person,
                                            bool app_active) {
  return held_ms >= 0 && held_ms <= kLittleZanFrontHoldMs && !by_person &&
                 app_active
             ? LittleZanFront::kReclaim
             : LittleZanFront::kRelease;
}

// A link another app opens makes a running Zan the active app, and the system
// brings every window of an app it makes active to the front: the browser
// window would come up behind Little Zan, over the app the person is in.
// Zan's other windows go back behind that app's when Zan became the active
// app with the link (within kLittleZanActivationMs of it, before or after),
// and stay where they are when Zan was in front already (a link from a
// launcher's panel over Zan).
inline constexpr double kLittleZanActivationMs = 1000;
constexpr bool LittleZanActivatedByLink(double link_ms_after_active) {
  return link_ms_after_active >= -kLittleZanActivationMs &&
         link_ms_after_active <= kLittleZanActivationMs;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_LITTLE_ZAN_POLICY_H_
