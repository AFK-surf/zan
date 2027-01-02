// Pure C++20 offline tests for `zan_standalone_shortcut_policy.h` (Mock host).
#include "chrome/browser/ui/zan/zan_standalone_shortcut_policy.h"

#include <cassert>
#include <cstdio>
#include <string_view>

int main() {
  using zan::ResolveStandaloneCopyUrl;
  using zan::ResolveStandaloneShortcut;
  using zan::ShouldShowVerifiedCopyUrlToast;
  using zan::StandaloneCanOpenUrlEdit;
  using zan::StandaloneShortcutAction;

  static_assert(zan::kZanCopyUrlToastMessage == "Copied current URL!");
  static_assert(zan::kStandaloneKeyC == 0x43);
  static_assert(zan::kStandaloneKeyD == 0x44);
  static_assert(zan::kStandaloneKeyF == 0x46);
  static_assert(zan::kStandaloneKeyI == 0x49);
  static_assert(zan::kStandaloneKeyJ == 0x4A);
  static_assert(zan::kStandaloneKeyL == 0x4C);
  static_assert(zan::kStandaloneKeyO == 0x4F);
  static_assert(zan::kStandaloneKeyP == 0x50);
  static_assert(zan::kStandaloneKeyR == 0x52);
  static_assert(zan::kStandaloneKeyS == 0x53);
  static_assert(zan::kStandaloneKeyW == 0x57);
  static_assert(zan::kStandaloneKey0 == 0x30);
  static_assert(zan::kStandaloneKeyNumpad0 == 0x60);
  static_assert(zan::kStandaloneKeyAdd == 0x6B);
  static_assert(zan::kStandaloneKeySubtract == 0x6D);
  static_assert(zan::kStandaloneKeyF5 == 0x74);
  static_assert(zan::kStandaloneKeyF12 == 0x7B);
  static_assert(zan::kStandaloneKeyOemPlus == 0xBB);
  static_assert(zan::kStandaloneKeyOemMinus == 0xBD);
  static_assert(zan::kStandaloneKeyOem4 == 0xDB);
  static_assert(zan::kStandaloneKeyOem6 == 0xDD);
  static_assert(zan::kStandaloneKeyLeft == 0x25);
  static_assert(zan::kStandaloneKeyRight == 0x27);
  static_assert(zan::kStandaloneKeyEscape == 0x1B);

  // Cross-platform Cmd/Ctrl shortcuts.
  for (bool mac : {true, false}) {
    for (bool allow_focus : {true, false}) {
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeyW, true, false, false,
                                       false, mac, allow_focus) ==
             StandaloneShortcutAction::kClose);
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeyO, true, false, false,
                                       false, mac, allow_focus) ==
             StandaloneShortcutAction::kPromote);
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeyC, true, true, false,
                                       false, mac, allow_focus) ==
             StandaloneShortcutAction::kCopyUrl);
      // Plain Cmd/Ctrl+C must never be hijacked as Copy URL.
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeyC, true, false, false,
                                       false, mac, allow_focus) ==
             StandaloneShortcutAction::kNone);
      // Cmd/Ctrl+L obeys allow_focus_url.
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeyL, true, false, false,
                                       false, mac, allow_focus) ==
             (allow_focus ? StandaloneShortcutAction::kFocusUrl
                          : StandaloneShortcutAction::kNone));
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeyL, true, true, false,
                                       false, mac, allow_focus) ==
             StandaloneShortcutAction::kNone);
      // History Cmd/Ctrl+[ and Cmd/Ctrl+].
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeyOem4, true, false,
                                       false, false, mac, allow_focus) ==
             StandaloneShortcutAction::kBack);
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeyOem6, true, false,
                                       false, false, mac, allow_focus) ==
             StandaloneShortcutAction::kForward);
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeyOem4, true, true,
                                       false, false, mac, allow_focus) ==
             StandaloneShortcutAction::kNone);
      // Reload Cmd/Ctrl+R and Cmd/Ctrl+Shift+R.
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeyR, true, false, false,
                                       false, mac, allow_focus) ==
             StandaloneShortcutAction::kReload);
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeyR, true, true, false,
                                       false, mac, allow_focus) ==
             StandaloneShortcutAction::kReloadBypassCache);
      // Zoom in / out / reset (OEM +/- allow shift true or false; numpad +/-/0
      // require !shift).
      for (bool shift : {false, true}) {
        assert(ResolveStandaloneShortcut(zan::kStandaloneKeyOemPlus, true,
                                         shift, false, false, mac,
                                         allow_focus) ==
               StandaloneShortcutAction::kZoomIn);
        assert(ResolveStandaloneShortcut(zan::kStandaloneKeyOemMinus, true,
                                         shift, false, false, mac,
                                         allow_focus) ==
               StandaloneShortcutAction::kZoomOut);
      }
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeyAdd, true, false,
                                       false, false, mac, allow_focus) ==
             StandaloneShortcutAction::kZoomIn);
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeyAdd, true, true,
                                       false, false, mac, allow_focus) ==
             StandaloneShortcutAction::kNone);
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeySubtract, true, false,
                                       false, false, mac, allow_focus) ==
             StandaloneShortcutAction::kZoomOut);
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeySubtract, true, true,
                                       false, false, mac, allow_focus) ==
             StandaloneShortcutAction::kNone);
      assert(ResolveStandaloneShortcut(zan::kStandaloneKey0, true, false, false,
                                       false, mac, allow_focus) ==
             StandaloneShortcutAction::kZoomReset);
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeyNumpad0, true, false,
                                       false, false, mac, allow_focus) ==
             StandaloneShortcutAction::kZoomReset);
      assert(ResolveStandaloneShortcut(zan::kStandaloneKey0, true, true, false,
                                       false, mac, allow_focus) ==
             StandaloneShortcutAction::kNone);
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeyNumpad0, true, true,
                                       false, false, mac, allow_focus) ==
             StandaloneShortcutAction::kNone);

      // Cmd/Ctrl+F, Cmd/Ctrl+P, Cmd/Ctrl+S (exact primary modifier only).
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeyF, true, false, false,
                                       false, mac, allow_focus) ==
             StandaloneShortcutAction::kFind);
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeyP, true, false, false,
                                       false, mac, allow_focus) ==
             StandaloneShortcutAction::kPrint);
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeyS, true, false, false,
                                       false, mac, allow_focus) ==
             StandaloneShortcutAction::kSavePage);
      for (int key : {zan::kStandaloneKeyF, zan::kStandaloneKeyP}) {
        assert(ResolveStandaloneShortcut(key, true, true, false, false, mac,
                                         allow_focus) ==
               StandaloneShortcutAction::kNone);
        assert(ResolveStandaloneShortcut(key, true, false, true, false, mac,
                                         allow_focus) ==
               StandaloneShortcutAction::kNone);
        assert(ResolveStandaloneShortcut(key, true, false, false, true, mac,
                                         allow_focus) ==
               StandaloneShortcutAction::kNone);
      }
      // Cmd+Shift+S saves on macOS (matching Zan's File menu); Ctrl+Shift+S is
      // reserved on Win/Linux and must return kNone.
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeyS, true, true, false,
                                       false, mac, allow_focus) ==
             (mac ? StandaloneShortcutAction::kSavePage
                  : StandaloneShortcutAction::kNone));
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeyS, true, false, true,
                                       false, mac, allow_focus) ==
             StandaloneShortcutAction::kNone);
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeyS, true, false, false,
                                       true, mac, allow_focus) ==
             StandaloneShortcutAction::kNone);
      assert(ResolveStandaloneShortcut(zan::kStandaloneKeyS, true, true, true,
                                       false, mac, allow_focus) ==
             StandaloneShortcutAction::kNone);

      // Stray other_mod always returns kNone.
      for (int key : {zan::kStandaloneKeyW, zan::kStandaloneKeyO,
                      zan::kStandaloneKeyC, zan::kStandaloneKeyL,
                      zan::kStandaloneKeyR, zan::kStandaloneKeyOemPlus,
                      zan::kStandaloneKeyOemMinus, zan::kStandaloneKey0,
                      zan::kStandaloneKeyI, zan::kStandaloneKeyJ,
                      zan::kStandaloneKeyF12}) {
        assert(ResolveStandaloneShortcut(key, true, false, false, true, mac,
                                         allow_focus) ==
               StandaloneShortcutAction::kNone);
        assert(ResolveStandaloneShortcut(key, true, true, false, true, mac,
                                         allow_focus) ==
               StandaloneShortcutAction::kNone);
      }
      // Stray alt with command always returns kNone.
      for (int key : {zan::kStandaloneKeyW, zan::kStandaloneKeyO,
                      zan::kStandaloneKeyC, zan::kStandaloneKeyL,
                      zan::kStandaloneKeyR, zan::kStandaloneKeyOemPlus,
                      zan::kStandaloneKeyOemMinus, zan::kStandaloneKey0}) {
        assert(ResolveStandaloneShortcut(key, true, false, true, false, mac,
                                         allow_focus) ==
               StandaloneShortcutAction::kNone);
      }
    }
  }

  // Windows-only shortcuts: Alt+D, Alt+Left, Alt+Right, F5, Ctrl+F5.
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyD, false, false,
                                          true, false, false, true) ==
                StandaloneShortcutAction::kFocusUrl);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyD, false, false,
                                          true, false, false, false) ==
                StandaloneShortcutAction::kNone);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyD, false, false,
                                          true, false, true, true) ==
                StandaloneShortcutAction::kNone);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyD, true, false,
                                          true, false, false, true) ==
                StandaloneShortcutAction::kNone);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyLeft, false, false,
                                          true, false, false, false) ==
                StandaloneShortcutAction::kBack);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyRight, false,
                                          false, true, false, false, false) ==
                StandaloneShortcutAction::kForward);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyLeft, false, false,
                                          true, false, true, true) ==
                StandaloneShortcutAction::kNone);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyRight, false,
                                          false, true, false, true, true) ==
                StandaloneShortcutAction::kNone);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyF5, false, false,
                                          false, false, false, false) ==
                StandaloneShortcutAction::kReload);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyF5, true, false,
                                          false, false, false, false) ==
                StandaloneShortcutAction::kReloadBypassCache);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyF5, false, true,
                                          false, false, false, false) ==
                StandaloneShortcutAction::kNone);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyF5, false, false,
                                          false, false, true, false) ==
                StandaloneShortcutAction::kNone);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyF5, true, false,
                                          false, false, true, false) ==
                StandaloneShortcutAction::kNone);

  // DevTools: macOS Cmd+Opt+I; Win/Linux Ctrl+Shift+I and unmodified F12.
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyI, true, false,
                                          true, false, true, false) ==
                StandaloneShortcutAction::kDevTools);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyI, true, false,
                                          true, false, false, false) ==
                StandaloneShortcutAction::kNone);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyI, true, true,
                                          true, false, true, false) ==
                StandaloneShortcutAction::kNone);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyI, true, false,
                                          true, true, true, false) ==
                StandaloneShortcutAction::kNone);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyI, true, true,
                                          false, false, false, false) ==
                StandaloneShortcutAction::kDevTools);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyI, true, true,
                                          false, false, true, false) ==
                StandaloneShortcutAction::kNone);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyI, true, true,
                                          true, false, false, false) ==
                StandaloneShortcutAction::kNone);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyF12, false, false,
                                          false, false, false, false) ==
                StandaloneShortcutAction::kDevTools);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyF12, false, false,
                                          false, false, true, false) ==
                StandaloneShortcutAction::kNone);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyF12, true, false,
                                          false, false, false, false) ==
                StandaloneShortcutAction::kNone);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyF12, false, true,
                                          false, false, false, false) ==
                StandaloneShortcutAction::kNone);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyF12, false, false,
                                          true, false, false, false) ==
                StandaloneShortcutAction::kNone);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyF12, false, false,
                                          false, true, false, false) ==
                StandaloneShortcutAction::kNone);

  // DevTools Console: macOS Cmd+Opt+J; Win/Linux Ctrl+Shift+J.
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyJ, true, false,
                                          true, false, true, false) ==
                StandaloneShortcutAction::kDevToolsConsole);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyJ, true, false,
                                          true, false, false, false) ==
                StandaloneShortcutAction::kNone);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyJ, true, true,
                                          true, false, true, false) ==
                StandaloneShortcutAction::kNone);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyJ, true, false,
                                          true, true, true, false) ==
                StandaloneShortcutAction::kNone);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyJ, true, true,
                                          false, false, false, false) ==
                StandaloneShortcutAction::kDevToolsConsole);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyJ, true, true,
                                          false, false, true, false) ==
                StandaloneShortcutAction::kNone);
  static_assert(ResolveStandaloneShortcut(zan::kStandaloneKeyJ, true, true,
                                          true, false, false, false) ==
                StandaloneShortcutAction::kNone);

  // ResolveStandaloneCopyUrl: respects sharing_hub_enabled, prefers visible
  // over last_committed, rejects blank/internal NTP URLs.
  assert(ResolveStandaloneCopyUrl(true, "https://example.com/a", true,
                                  "https://fallback.com", true) ==
         "https://example.com/a");
  assert(ResolveStandaloneCopyUrl(true, "", false, "https://fallback.com",
                                  true) == "https://fallback.com");
  assert(ResolveStandaloneCopyUrl(false, "https://example.com/a", true,
                                  "https://fallback.com", true)
             .empty());
  assert(ResolveStandaloneCopyUrl(true, "about:blank", true,
                                  "https://fallback.com", true)
             .empty());
  assert(ResolveStandaloneCopyUrl(true, "chrome://newtab/", true, "", false)
             .empty());
  assert(ResolveStandaloneCopyUrl(true, "chrome-native://newtab", true, "",
                                  false)
             .empty());
  assert(ResolveStandaloneCopyUrl(true, "", false, "", false).empty());

  // ShouldShowVerifiedCopyUrlToast.
  static_assert(ShouldShowVerifiedCopyUrlToast(true, "https://a.com",
                                               "https://a.com"));
  static_assert(!ShouldShowVerifiedCopyUrlToast(false, "https://a.com",
                                                "https://a.com"));
  static_assert(!ShouldShowVerifiedCopyUrlToast(true, "", ""));
  static_assert(!ShouldShowVerifiedCopyUrlToast(true, "https://a.com",
                                                "https://b.com"));

  // StandaloneCanOpenUrlEdit.
  static_assert(StandaloneCanOpenUrlEdit(false));
  static_assert(!StandaloneCanOpenUrlEdit(true));

  std::puts("standalone_shortcut_policy_test: PASS");
  return 0;
}
