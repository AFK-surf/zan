#ifndef CHROME_BROWSER_UI_ZAN_ZAN_STANDALONE_SHORTCUT_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_STANDALONE_SHORTCUT_POLICY_H_

#include <string_view>

#include "chrome/browser/ui/zan/zan_toast_policy.h"

namespace zan {

inline constexpr std::string_view kZanCopyUrlToastMessage =
    "Copied current URL!";

// Key codes matching Chromium `ui::VKEY_*` (verified by `static_assert` in
// Little Zan and Peek hosts).
inline constexpr int kStandaloneKeyC = 0x43;
inline constexpr int kStandaloneKeyD = 0x44;
inline constexpr int kStandaloneKeyF = 0x46;
inline constexpr int kStandaloneKeyI = 0x49;
inline constexpr int kStandaloneKeyJ = 0x4A;
inline constexpr int kStandaloneKeyL = 0x4C;
inline constexpr int kStandaloneKeyO = 0x4F;
inline constexpr int kStandaloneKeyP = 0x50;
inline constexpr int kStandaloneKeyR = 0x52;
inline constexpr int kStandaloneKeyS = 0x53;
inline constexpr int kStandaloneKeyW = 0x57;
inline constexpr int kStandaloneKey0 = 0x30;
inline constexpr int kStandaloneKeyNumpad0 = 0x60;
inline constexpr int kStandaloneKeyAdd = 0x6B;
inline constexpr int kStandaloneKeySubtract = 0x6D;
inline constexpr int kStandaloneKeyF5 = 0x74;
inline constexpr int kStandaloneKeyF12 = 0x7B;
inline constexpr int kStandaloneKeyOemPlus = 0xBB;
inline constexpr int kStandaloneKeyOemMinus = 0xBD;
inline constexpr int kStandaloneKeyOem4 = 0xDB;
inline constexpr int kStandaloneKeyOem6 = 0xDD;
inline constexpr int kStandaloneKeyLeft = 0x25;
inline constexpr int kStandaloneKeyRight = 0x27;
inline constexpr int kStandaloneKeyEscape = 0x1B;

enum class StandaloneShortcutAction {
  kNone,
  kClose,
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

constexpr StandaloneShortcutAction ResolveStandaloneShortcut(
    int key_code,
    bool command,
    bool shift,
    bool alt,
    bool other_mod,
    bool mac,
    bool allow_focus_url) noexcept {
  if (other_mod) {
    return StandaloneShortcutAction::kNone;
  }
  if (command && !alt) {
    if (!shift) {
      switch (key_code) {
        case kStandaloneKeyW:
          return StandaloneShortcutAction::kClose;
        case kStandaloneKeyO:
          return StandaloneShortcutAction::kPromote;
        case kStandaloneKeyL:
          return allow_focus_url ? StandaloneShortcutAction::kFocusUrl
                                 : StandaloneShortcutAction::kNone;
        case kStandaloneKeyF:
          return StandaloneShortcutAction::kFind;
        case kStandaloneKeyP:
          return StandaloneShortcutAction::kPrint;
        case kStandaloneKeyS:
          return StandaloneShortcutAction::kSavePage;
        case kStandaloneKeyOem4:
          return StandaloneShortcutAction::kBack;
        case kStandaloneKeyOem6:
          return StandaloneShortcutAction::kForward;
        case kStandaloneKeyR:
          return StandaloneShortcutAction::kReload;
        case kStandaloneKeyOemPlus:
        case kStandaloneKeyAdd:
          return StandaloneShortcutAction::kZoomIn;
        case kStandaloneKeyOemMinus:
        case kStandaloneKeySubtract:
          return StandaloneShortcutAction::kZoomOut;
        case kStandaloneKey0:
        case kStandaloneKeyNumpad0:
          return StandaloneShortcutAction::kZoomReset;
        case kStandaloneKeyF5:
          return !mac ? StandaloneShortcutAction::kReloadBypassCache
                      : StandaloneShortcutAction::kNone;
        default:
          return StandaloneShortcutAction::kNone;
      }
    }
    switch (key_code) {
      case kStandaloneKeyC:
        return StandaloneShortcutAction::kCopyUrl;
      case kStandaloneKeyR:
        return StandaloneShortcutAction::kReloadBypassCache;
      case kStandaloneKeyOemPlus:
        return StandaloneShortcutAction::kZoomIn;
      case kStandaloneKeyOemMinus:
        return StandaloneShortcutAction::kZoomOut;
      case kStandaloneKeyI:
        return !mac ? StandaloneShortcutAction::kDevTools
                    : StandaloneShortcutAction::kNone;
      case kStandaloneKeyJ:
        return !mac ? StandaloneShortcutAction::kDevToolsConsole
                    : StandaloneShortcutAction::kNone;
      case kStandaloneKeyS:
        return mac ? StandaloneShortcutAction::kSavePage
                   : StandaloneShortcutAction::kNone;
      default:
        return StandaloneShortcutAction::kNone;
    }
  }
  if (mac && command && alt && !shift) {
    if (key_code == kStandaloneKeyI) {
      return StandaloneShortcutAction::kDevTools;
    }
    if (key_code == kStandaloneKeyJ) {
      return StandaloneShortcutAction::kDevToolsConsole;
    }
    return StandaloneShortcutAction::kNone;
  }
  if (!mac && !command && !shift) {
    if (alt) {
      switch (key_code) {
        case kStandaloneKeyD:
          return allow_focus_url ? StandaloneShortcutAction::kFocusUrl
                                 : StandaloneShortcutAction::kNone;
        case kStandaloneKeyLeft:
          return StandaloneShortcutAction::kBack;
        case kStandaloneKeyRight:
          return StandaloneShortcutAction::kForward;
        default:
          return StandaloneShortcutAction::kNone;
      }
    }
    if (key_code == kStandaloneKeyF5) {
      return StandaloneShortcutAction::kReload;
    }
    if (key_code == kStandaloneKeyF12) {
      return StandaloneShortcutAction::kDevTools;
    }
  }
  return StandaloneShortcutAction::kNone;
}

inline std::string_view ResolveStandaloneCopyUrl(
    bool sharing_hub_enabled,
    std::string_view visible_url,
    bool visible_valid,
    std::string_view last_committed_url,
    bool last_committed_valid) noexcept {
  if (!sharing_hub_enabled) {
    return {};
  }
  const std::string_view candidate =
      visible_valid ? visible_url
                    : (last_committed_valid ? last_committed_url
                                            : std::string_view{});
  if (!ShouldCopyTabUrl(candidate)) {
    return {};
  }
  return candidate;
}

constexpr bool ShouldShowVerifiedCopyUrlToast(
    bool seq_changed,
    std::string_view expected,
    std::string_view actual) noexcept {
  return seq_changed && !expected.empty() && actual == expected;
}

constexpr bool StandaloneCanOpenUrlEdit(bool tab_fullscreen) noexcept {
  return !tab_fullscreen;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_STANDALONE_SHORTCUT_POLICY_H_
