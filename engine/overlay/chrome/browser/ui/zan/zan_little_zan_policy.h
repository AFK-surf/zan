#ifndef CHROME_BROWSER_UI_ZAN_ZAN_LITTLE_ZAN_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_LITTLE_ZAN_POLICY_H_

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string_view>
#include <utility>

#include "chrome/browser/ui/zan/zan_standalone_shortcut_policy.h"

namespace zan {

inline constexpr char kLittleZanExternalLinks[] =
    "zan.little_zan_external_links";
inline constexpr int kLittleZanBarHeight = 41;
inline constexpr int kLittleZanCommandId = 50114;

constexpr int LittleZanToastTopInsetDip(bool tab_fullscreen) noexcept {
  return tab_fullscreen ? 0 : kLittleZanBarHeight;
}

// Windows: the bar draws the window's own buttons (Minimize, Maximize or
// Restore, Close; `winCaptionButtons`), so the whole top row is the bar's and
// none of it DWM's: DWM keeps a 1 px top frame alone (Windows 11's corners,
// shadow and top edge), never a caption to draw buttons in or hit-test them.
inline constexpr int kLittleZanDwmTopInset = 1;

struct LittleZanWinInsets {
  int top = 0;
  int left = 0;
  int bottom = 0;
  int right = 0;
  constexpr bool operator==(const LittleZanWinInsets&) const = default;
};

// Windows: fullscreen windows have no non-client frame or DWM top strip;
// maximized windows inset all four sides by `border` to stay on-monitor.
constexpr LittleZanWinInsets LittleZanWinClientAreaInsets(int border,
                                                          bool maximized,
                                                          bool fullscreen) {
  if (fullscreen) {
    return {0, 0, 0, 0};
  }
  return {maximized ? border : 0, border, border, border};
}

constexpr int LittleZanWinDwmTopInset(bool fullscreen) {
  return fullscreen ? 0 : kLittleZanDwmTopInset;
}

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

// Escape priority: dismiss an open overlay first, then exit HTML5 tab
// fullscreen without closing the window, otherwise close Little Zan.
enum class LittleZanEscapeAction {
  kNone,
  kCloseOverlay,
  kExitTabFullscreen,
  kCloseWindow,
};
constexpr LittleZanEscapeAction LittleZanEscapeActionFor(bool overlay_open,
                                                         bool tab_fullscreen) {
  if (overlay_open) {
    return LittleZanEscapeAction::kCloseOverlay;
  }
  if (tab_fullscreen) {
    return LittleZanEscapeAction::kExitTabFullscreen;
  }
  return LittleZanEscapeAction::kCloseWindow;
}

// Pure state machine for HTML5 tab fullscreen inside Little Zan.
// Tracks whether the window was already OS-fullscreen before the page entered
// tab fullscreen, tracks the target display for cross-display fullscreen
// switches, and guards against false external-exit detection during
// asynchronous OS fullscreen enter transitions (macOS).
inline constexpr int64_t kLittleZanInvalidDisplayId = -1;

constexpr int64_t LittleZanFullscreenDisplayId(
    int64_t requested_display_id,
    bool has_window_management_permission) {
  return (has_window_management_permission &&
          requested_display_id != kLittleZanInvalidDisplayId)
             ? requested_display_id
             : kLittleZanInvalidDisplayId;
}

struct LittleZanFullscreenTransition {
  bool enter_os_fullscreen = false;
  bool exit_os_fullscreen = false;
  bool notify_web_contents_exit = false;
  bool layout_changed = false;
  int64_t target_display_id = kLittleZanInvalidDisplayId;
  constexpr bool operator==(const LittleZanFullscreenTransition&) const = default;
};

struct LittleZanFullscreenState {
  bool tab_fullscreen = false;
  bool was_os_fullscreen_before_tab = false;
  bool entering_os_fullscreen = false;
  int64_t target_display_id = kLittleZanInvalidDisplayId;
  int64_t display_id_prior_to_tab_fullscreen = kLittleZanInvalidDisplayId;

  constexpr bool IsTabFullscreen() const { return tab_fullscreen; }

  constexpr LittleZanFullscreenTransition EnterFromTab(
      bool widget_is_fullscreen,
      int64_t current_display_id = kLittleZanInvalidDisplayId,
      int64_t requested_target_display_id = kLittleZanInvalidDisplayId) {
    LittleZanFullscreenTransition out;
    if (!tab_fullscreen) {
      was_os_fullscreen_before_tab = widget_is_fullscreen;
      display_id_prior_to_tab_fullscreen =
          widget_is_fullscreen ? current_display_id : kLittleZanInvalidDisplayId;
      tab_fullscreen = true;
      out.layout_changed = true;
    }
    const int64_t effective_target =
        requested_target_display_id != kLittleZanInvalidDisplayId
            ? requested_target_display_id
            : current_display_id;
    const bool pending_same_target =
        entering_os_fullscreen &&
        ((effective_target != kLittleZanInvalidDisplayId &&
          target_display_id == effective_target) ||
         (requested_target_display_id == kLittleZanInvalidDisplayId &&
          target_display_id == kLittleZanInvalidDisplayId));
    if (pending_same_target) {
      return out;
    }
    const bool switching_display =
        widget_is_fullscreen &&
        requested_target_display_id != kLittleZanInvalidDisplayId &&
        current_display_id != kLittleZanInvalidDisplayId &&
        requested_target_display_id != current_display_id;
    if (!widget_is_fullscreen || switching_display) {
      entering_os_fullscreen = true;
      out.enter_os_fullscreen = true;
      out.target_display_id = requested_target_display_id;
    } else {
      entering_os_fullscreen = false;
    }
    target_display_id = effective_target;
    return out;
  }

  constexpr LittleZanFullscreenTransition ExitFromTab(
      bool widget_is_fullscreen,
      int64_t current_display_id = kLittleZanInvalidDisplayId) {
    LittleZanFullscreenTransition out;
    if (!tab_fullscreen) {
      was_os_fullscreen_before_tab = false;
      entering_os_fullscreen = false;
      target_display_id = kLittleZanInvalidDisplayId;
      display_id_prior_to_tab_fullscreen = kLittleZanInvalidDisplayId;
      return out;
    }
    const bool restore_os = !was_os_fullscreen_before_tab;
    const int64_t prior_display = display_id_prior_to_tab_fullscreen;
    const int64_t active_display =
        (entering_os_fullscreen &&
         target_display_id != kLittleZanInvalidDisplayId)
            ? target_display_id
            : current_display_id;
    tab_fullscreen = false;
    was_os_fullscreen_before_tab = false;
    entering_os_fullscreen = false;
    target_display_id = kLittleZanInvalidDisplayId;
    display_id_prior_to_tab_fullscreen = kLittleZanInvalidDisplayId;
    out.layout_changed = true;
    if (restore_os && widget_is_fullscreen) {
      out.exit_os_fullscreen = true;
    } else if (!restore_os && widget_is_fullscreen &&
               prior_display != kLittleZanInvalidDisplayId &&
               active_display != kLittleZanInvalidDisplayId &&
               prior_display != active_display) {
      out.enter_os_fullscreen = true;
      out.target_display_id = prior_display;
    }
    return out;
  }

  // `transition_complete` is true when the OS reports the fullscreen transition
  // finished (macOS OnWindowFullscreenTransitionComplete) or after a
  // synchronous platform SetFullscreen call.
  constexpr LittleZanFullscreenTransition OnWidgetFullscreenObserved(
      bool widget_is_fullscreen,
      bool transition_complete,
      int64_t current_display_id = kLittleZanInvalidDisplayId) {
    LittleZanFullscreenTransition out;
    if (!tab_fullscreen) {
      entering_os_fullscreen = false;
      target_display_id = kLittleZanInvalidDisplayId;
      display_id_prior_to_tab_fullscreen = kLittleZanInvalidDisplayId;
      return out;
    }
    if (widget_is_fullscreen) {
      const bool arrived_on_target =
          transition_complete ||
          target_display_id == kLittleZanInvalidDisplayId ||
          current_display_id == kLittleZanInvalidDisplayId ||
          current_display_id == target_display_id;
      if (arrived_on_target) {
        entering_os_fullscreen = false;
      }
      return out;
    }
    if (entering_os_fullscreen && !transition_complete) {
      return out;
    }
    tab_fullscreen = false;
    was_os_fullscreen_before_tab = false;
    entering_os_fullscreen = false;
    target_display_id = kLittleZanInvalidDisplayId;
    display_id_prior_to_tab_fullscreen = kLittleZanInvalidDisplayId;
    out.notify_web_contents_exit = true;
    out.layout_changed = true;
    return out;
  }
};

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

inline constexpr int kLittleZanBackKey = 0xDB;
inline constexpr int kLittleZanForwardKey = 0xDD;
inline constexpr int kLittleZanReloadKey = 0x52;
inline constexpr int kLittleZanF5Key = 0x74;
inline constexpr int kLittleZanPromoteKey = 0x4F;
inline constexpr int kLittleZanCloseKey = 0x57;
inline constexpr int kLittleZanEscapeKey = 0x1B;

// Actions mapped from Invar's unhandled-key callback while the top bar holds
// native focus. macOS sends NSEvent hardware key codes (Shift=1, Ctrl=2,
// Opt=4, Cmd=8); Windows embed (`win_app.c`) sends Win32 VK_* codes and remote
// (`remote_win.cpp`) sends 1000+char codes (Shift=1, Ctrl=2, Alt=4, Win=8).
enum class LittleZanUnhandledKey {
  kNone,
  kClose,
  kExitFullscreen,
  kPromote,
  kCopyUrl,
  kFocusUrl,
  kBack,
  kForward,
  kReload,
  kReloadBypassCache,
  kZoomIn,
  kZoomOut,
  kZoomReset,
  kFind,
  kPrint,
  kSavePage,
  kDevTools,
  kDevToolsConsole,
};
constexpr LittleZanUnhandledKey LittleZanUnhandledKeyFor(
    bool mac,
    uint32_t code,
    uint32_t mods,
    bool overlay_open,
    bool tab_fullscreen = false) {
  constexpr uint32_t kShift = 1u;
  constexpr uint32_t kAlt = 4u;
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
    if (code == (mac ? 37u : static_cast<uint32_t>(kStandaloneKeyL)) ||
        (!mac && code == 1108u)) {
      return StandaloneCanOpenUrlEdit(tab_fullscreen)
                 ? LittleZanUnhandledKey::kFocusUrl
                 : LittleZanUnhandledKey::kNone;
    }
    if (code == (mac ? 3u : static_cast<uint32_t>(kStandaloneKeyF)) ||
        (!mac && code == 1102u)) {
      return LittleZanUnhandledKey::kFind;
    }
    if (code == (mac ? 35u : static_cast<uint32_t>(kStandaloneKeyP)) ||
        (!mac && code == 1112u)) {
      return LittleZanUnhandledKey::kPrint;
    }
    if (code == (mac ? 1u : static_cast<uint32_t>(kStandaloneKeyS)) ||
        (!mac && code == 1115u)) {
      return LittleZanUnhandledKey::kSavePage;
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
    if (mac) {
      if (code == 24u || code == 69u) {
        return LittleZanUnhandledKey::kZoomIn;
      }
      if (code == 27u || code == 78u) {
        return LittleZanUnhandledKey::kZoomOut;
      }
      if (code == 29u || code == 82u) {
        return LittleZanUnhandledKey::kZoomReset;
      }
    } else {
      if (code == static_cast<uint32_t>(kStandaloneKeyOemPlus) ||
          code == static_cast<uint32_t>(kStandaloneKeyAdd) || code == 1061u ||
          code == 1043u) {
        return LittleZanUnhandledKey::kZoomIn;
      }
      if (code == static_cast<uint32_t>(kStandaloneKeyOemMinus) ||
          code == static_cast<uint32_t>(kStandaloneKeySubtract) ||
          code == 1045u || code == 1095u) {
        return LittleZanUnhandledKey::kZoomOut;
      }
      if (code == static_cast<uint32_t>(kStandaloneKey0) ||
          code == static_cast<uint32_t>(kStandaloneKeyNumpad0) ||
          code == 1048u) {
        return LittleZanUnhandledKey::kZoomReset;
      }
    }
    return LittleZanUnhandledKey::kNone;
  }
  if (mods == (primary | kShift)) {
    if (code == (mac ? 8u : static_cast<uint32_t>(kStandaloneKeyC)) ||
        (!mac && code == 1099u)) {
      return LittleZanUnhandledKey::kCopyUrl;
    }
    if (code == (mac ? 15u : static_cast<uint32_t>(kLittleZanReloadKey)) ||
        (!mac && code == 1114u)) {
      return LittleZanUnhandledKey::kReloadBypassCache;
    }
    if (!mac && (code == static_cast<uint32_t>(kStandaloneKeyI) ||
                 code == 1105u)) {
      return LittleZanUnhandledKey::kDevTools;
    }
    if (!mac && (code == static_cast<uint32_t>(kStandaloneKeyJ) ||
                 code == 1106u)) {
      return LittleZanUnhandledKey::kDevToolsConsole;
    }
    if (mac && code == 1u) {
      return LittleZanUnhandledKey::kSavePage;
    }
    if (mac) {
      if (code == 24u) {
        return LittleZanUnhandledKey::kZoomIn;
      }
      if (code == 27u) {
        return LittleZanUnhandledKey::kZoomOut;
      }
    } else {
      if (code == static_cast<uint32_t>(kStandaloneKeyOemPlus) ||
          code == 1061u || code == 1043u) {
        return LittleZanUnhandledKey::kZoomIn;
      }
      if (code == static_cast<uint32_t>(kStandaloneKeyOemMinus) ||
          code == 1045u || code == 1095u) {
        return LittleZanUnhandledKey::kZoomOut;
      }
    }
    return LittleZanUnhandledKey::kNone;
  }
  if (mac && mods == (primary | kAlt)) {
    if (code == 34u) {
      return LittleZanUnhandledKey::kDevTools;
    }
    if (code == 38u) {
      return LittleZanUnhandledKey::kDevToolsConsole;
    }
    return LittleZanUnhandledKey::kNone;
  }
  if (!mac && mods == kAlt) {
    if (code == static_cast<uint32_t>(kStandaloneKeyD) || code == 1100u) {
      return StandaloneCanOpenUrlEdit(tab_fullscreen)
                 ? LittleZanUnhandledKey::kFocusUrl
                 : LittleZanUnhandledKey::kNone;
    }
    if (code == static_cast<uint32_t>(kStandaloneKeyLeft)) {
      return LittleZanUnhandledKey::kBack;
    }
    if (code == static_cast<uint32_t>(kStandaloneKeyRight)) {
      return LittleZanUnhandledKey::kForward;
    }
    return LittleZanUnhandledKey::kNone;
  }
  if (mods == 0u) {
    if (code == (mac ? 53u : static_cast<uint32_t>(kLittleZanEscapeKey)) ||
        (!mac && code == 17u)) {
      switch (LittleZanEscapeActionFor(overlay_open, tab_fullscreen)) {
        case LittleZanEscapeAction::kCloseOverlay:
        case LittleZanEscapeAction::kNone:
          return LittleZanUnhandledKey::kNone;
        case LittleZanEscapeAction::kExitTabFullscreen:
          return LittleZanUnhandledKey::kExitFullscreen;
        case LittleZanEscapeAction::kCloseWindow:
          return LittleZanUnhandledKey::kClose;
      }
    }
    if (!mac && code == static_cast<uint32_t>(kLittleZanF5Key)) {
      return LittleZanUnhandledKey::kReload;
    }
    if (!mac && code == static_cast<uint32_t>(kStandaloneKeyF12)) {
      return LittleZanUnhandledKey::kDevTools;
    }
  }
  return LittleZanUnhandledKey::kNone;
}

// In-window URL editing uses the same http/https gate as opening Little Zan.
constexpr bool AllowLittleZanNavigation(std::string_view scheme) {
  return AllowLittleZan(scheme, LittleZanSource::kMenu, false);
}

// Little Zan has one page and no tab strip: ordinary links asking for a new
// tab or window (target=_blank without opener, Cmd/Ctrl+click, middle click)
// open in place. Popups, opener-retaining windows (OAuth / Google Sign-In
// relying on window.opener and window.close()), and cross-window POST forms
// must open in a real popup window so the opener page and WindowProxy survive.
// There is no popup blocker here, so every non-current target requires a user
// gesture; every other disposition (save to disk, off the record) is refused.
enum class LittleZanTarget { kCurrent, kNewTabOrWindow, kPopup, kOther };
enum class LittleZanOpenAction { kDeny, kLoadInPlace, kOpenPopup };

constexpr LittleZanOpenAction ResolveLittleZanOpenUrl(
    std::string_view scheme,
    LittleZanTarget target,
    bool user_gesture) noexcept {
  if (!AllowLittleZanNavigation(scheme)) {
    return LittleZanOpenAction::kDeny;
  }
  switch (target) {
    case LittleZanTarget::kCurrent:
      return LittleZanOpenAction::kLoadInPlace;
    case LittleZanTarget::kNewTabOrWindow:
      return user_gesture ? LittleZanOpenAction::kLoadInPlace
                          : LittleZanOpenAction::kDeny;
    case LittleZanTarget::kPopup:
      return user_gesture ? LittleZanOpenAction::kOpenPopup
                          : LittleZanOpenAction::kDeny;
    case LittleZanTarget::kOther:
      return LittleZanOpenAction::kDeny;
  }
}

struct LittleZanNewContentsRequest {
  std::string_view scheme;
  bool is_empty_or_about_blank = false;
  LittleZanTarget target = LittleZanTarget::kOther;
  bool user_gesture = false;
  bool has_opener = false;
  bool has_popup_features = false;
  bool has_post_data = false;
};

constexpr LittleZanOpenAction ResolveLittleZanAddNewContents(
    const LittleZanNewContentsRequest& req) noexcept {
  if (!req.user_gesture) {
    return LittleZanOpenAction::kDeny;
  }
  if (req.target != LittleZanTarget::kNewTabOrWindow &&
      req.target != LittleZanTarget::kPopup) {
    return LittleZanOpenAction::kDeny;
  }
  const bool preserve_window = req.target == LittleZanTarget::kPopup ||
                               req.has_opener || req.has_popup_features ||
                               req.has_post_data;
  if (preserve_window) {
    const bool allowed_url = AllowLittleZanNavigation(req.scheme) ||
                             (req.has_opener && req.is_empty_or_about_blank);
    return allowed_url ? LittleZanOpenAction::kOpenPopup
                       : LittleZanOpenAction::kDeny;
  }
  return AllowLittleZanNavigation(req.scheme)
             ? LittleZanOpenAction::kLoadInPlace
             : LittleZanOpenAction::kDeny;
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

constexpr LittleZanCard LittleZanCardBoundsForState(int width,
                                                    int height,
                                                    int inset,
                                                    float radius,
                                                    bool tab_fullscreen) {
  if (tab_fullscreen) {
    return {0, 0, width > 0 ? width : 0, height > 0 ? height : 0, 0.0f};
  }
  return LittleZanCardBounds(width, height, inset, radius);
}

constexpr bool LittleZanBarVisible(bool tab_fullscreen) {
  return !tab_fullscreen;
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

// When Little Zan opened alone over another app (leaving Zan's other windows
// behind that app), closing it yields activation back to that app so AppKit
// does not pull Zan's main browser window to the front over it.
inline constexpr double kLittleZanReturnTimeoutMs = 150;
constexpr bool LittleZanShouldReturnToOrigin(bool has_origin,
                                             bool app_active,
                                             bool has_other_little_zan,
                                             bool released) {
  return has_origin && app_active && !has_other_little_zan && !released;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_LITTLE_ZAN_POLICY_H_
