// Standard C++20 ASan/UBSan policy tests for Windows texture key routing
// during Settings shortcut recording (Refs #1629).

#include <cstdio>
#include <cstdlib>
#include <utility>

#include "chrome/browser/ui/zan/zan_texture_embed_policy.h"

namespace {

using zan::RouteTextureKey;
using zan::TextureImeState;
using zan::TextureKey;
using zan::TextureKeyMods;
using zan::TextureKeyRoute;

int g_failures = 0;

void Check(bool cond, const char* msg) {
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    ++g_failures;
  }
}

void TestRecordingModifiersAndSafetyGates() {
  using R = TextureKeyRoute;
  const int kCtrl = TextureKeyMods(false, true, false, false);
  const int kShift = TextureKeyMods(true, false, false, false);
  const int kAlt = TextureKeyMods(false, false, true, false);
  const int kCtrlAlt = TextureKeyMods(false, true, true, false);

  // Pure modifiers remain kModifier so Invar tracks live modifier state.
  Check(RouteTextureKey(0x10, kShift, false, false, false, 0, true).route ==
            R::kModifier,
        "recording Shift stays kModifier");
  Check(RouteTextureKey(0x11, kCtrl, false, false, false, 0, true).route ==
            R::kModifier,
        "recording Ctrl stays kModifier");
  Check(RouteTextureKey(0x12, kAlt, false, false, false, 0, true).route ==
            R::kModifier,
        "recording Alt stays kModifier");

  // AltGr, VK_PROCESSKEY (0xe5), and active IME composition never record.
  Check(RouteTextureKey('Q', kCtrlAlt, false, false, true, 'Q', true).route ==
            R::kCharacter,
        "recording AltGr stays kCharacter");
  Check(RouteTextureKey(0xe5, kCtrl, false, false, false, 0, true).route ==
            R::kCharacter,
        "recording VK_PROCESSKEY stays kCharacter");
  Check(RouteTextureKey('Y', kCtrl, true, true, false, 'Y', true).route ==
            R::kCharacter,
        "recording while composing stays kCharacter");
}

void TestRecordingShortcutsAndPreservedMods() {
  using R = TextureKeyRoute;
  const int kNone = TextureKeyMods(false, false, false, false);
  const int kShift = TextureKeyMods(true, false, false, false);
  const int kCtrl = TextureKeyMods(false, true, false, false);
  const int kCtrlShift = TextureKeyMods(true, true, false, false);
  const int kAlt = TextureKeyMods(false, false, true, false);

  auto expect_key = [](int vk, int mods, bool editable, int ch, int want_code,
                       const char* label) {
    const TextureKey key =
        RouteTextureKey(vk, mods, editable, false, false, ch, true);
    Check(key.route == R::kKey, label);
    Check(key.code == want_code, label);
    Check(key.InjectionMods(mods) == mods, label);
  };

  // Regression target: Ctrl+Shift+A..Z (including Ctrl+Shift+Y and Ctrl+Shift+A).
  expect_key('Y', kCtrlShift, false, 'Y', 1000 + 'y', "recording Ctrl+Shift+Y");
  expect_key('A', kCtrlShift, false, 'A', 1000 + 'a', "recording Ctrl+Shift+A");
  expect_key('Z', kCtrlShift, false, 'Z', 1000 + 'z', "recording Ctrl+Shift+Z");

  // Alt+<key> combinations (previously kIgnore, kBrowser, or code 40 stripping mods).
  expect_key('K', kAlt, false, 'K', 1000 + 'k', "recording Alt+K");
  expect_key('D', kAlt, false, 'D', 1000 + 'd', "recording Alt+D");
  expect_key('F', kAlt, false, 'F', 1000 + 'f', "recording Alt+F");
  expect_key('E', kAlt, false, 'E', 1000 + 'e', "recording Alt+E");
  expect_key(0x25, kAlt, false, 0, 3, "recording Alt+Left");
  expect_key(0x27, kAlt, false, 0, 4, "recording Alt+Right keeps Alt mod");
  expect_key(0x73, kAlt, false, 0, 45, "recording Alt+F4");

  // Browser-forwarded Ctrl shortcuts.
  expect_key('T', kCtrl, false, 'T', 1000 + 't', "recording Ctrl+T");
  expect_key('W', kCtrl, false, 'W', 1000 + 'w', "recording Ctrl+W");
  expect_key('R', kCtrl, false, 'R', 1000 + 'r', "recording Ctrl+R");
  expect_key('L', kCtrl, false, 'L', 1000 + 'l', "recording Ctrl+L");
  expect_key('S', kCtrl, false, 'S', 1000 + 's', "recording Ctrl+S");

  // Edit shortcuts must send real key codes instead of kPaste or edit codes 12/13/14.
  expect_key('V', kCtrl, false, 'V', 1000 + 'v', "recording Ctrl+V");
  expect_key('A', kCtrl, false, 'A', 1000 + 'a', "recording Ctrl+A");
  expect_key('C', kCtrl, false, 'C', 1000 + 'c', "recording Ctrl+C");
  expect_key('X', kCtrl, false, 'X', 1000 + 'x', "recording Ctrl+X");
  expect_key(0x2d, kShift, false, 0, 41, "recording Shift+Insert keeps Shift mod");

  // Digits, punctuation, Space, arrows, navigation, Escape, Tab, F1..F12.
  expect_key('5', kCtrl, false, '5', 1000 + '5', "recording Ctrl+5");
  expect_key(0xbc, kCtrl, false, ',', 1000 + ',', "recording Ctrl+,");
  expect_key(0x20, kCtrl, false, ' ', 1032, "recording Ctrl+Space");
  expect_key(0x1b, kNone, false, 0, 17, "recording Escape cancels");
  expect_key(0x09, kNone, false, 0, 18, "recording Tab");
  expect_key(0x08, kNone, false, 0, 1, "recording Backspace");
  expect_key(0x2e, kNone, false, 0, 2, "recording Delete");
  expect_key(0x21, kCtrl, true, 0, 15, "recording Ctrl+PageUp even if editable");
  expect_key(0x22, kCtrl, true, 0, 16, "recording Ctrl+PageDown even if editable");
  expect_key('K', kAlt, true, 'K', 1000 + 'k', "recording Alt+K even if editable");
  for (int i = 0; i < 12; ++i) {
    expect_key(0x70 + i, kCtrl, false, 0, 42 + i, "recording Ctrl+F1..F12");
  }
}

void TestNonRecordingBehaviorUnchanged() {
  using R = TextureKeyRoute;
  const int kShift = TextureKeyMods(true, false, false, false);
  const int kCtrl = TextureKeyMods(false, true, false, false);
  const int kCtrlShift = TextureKeyMods(true, true, false, false);
  const int kAlt = TextureKeyMods(false, false, true, false);

  Check(RouteTextureKey('Y', kCtrlShift, false, false, false, 'Y').route ==
            R::kIgnore,
        "non-recording Ctrl+Shift+Y stays kIgnore");
  Check(RouteTextureKey('A', kCtrlShift, false, false, false, 'A').route ==
            R::kBrowser,
        "non-recording Ctrl+Shift+A stays kBrowser");
  const TextureKey redo =
      RouteTextureKey('Z', kCtrlShift, false, false, false, 'Z');
  Check(redo.route == R::kKey && redo.code == 1000 + 'z',
        "non-recording Ctrl+Shift+Z stays local redo");

  Check(RouteTextureKey('K', kAlt, false, false, false, 'K').route == R::kIgnore,
        "non-recording Alt+K stays kIgnore");
  Check(RouteTextureKey('D', kAlt, false, false, false, 'D').route == R::kBrowser,
        "non-recording Alt+D stays kBrowser");
  Check(RouteTextureKey(0x25, kAlt, false, false, false, 0).route == R::kBrowser,
        "non-recording Alt+Left stays kBrowser");
  const TextureKey alt_right =
      RouteTextureKey(0x27, kAlt, false, false, false, 0);
  Check(alt_right.route == R::kKey && alt_right.code == 40 &&
            alt_right.InjectionMods(kAlt) == 0,
        "non-recording Alt+Right stays code 40 with 0 mods");

  Check(RouteTextureKey('T', kCtrl, false, false, false, 'T').route == R::kBrowser,
        "non-recording Ctrl+T stays kBrowser");
  Check(RouteTextureKey('W', kCtrl, false, false, false, 'W').route == R::kBrowser,
        "non-recording Ctrl+W stays kBrowser");
  Check(RouteTextureKey('R', kCtrl, false, false, false, 'R').route == R::kBrowser,
        "non-recording Ctrl+R stays kBrowser");
  Check(RouteTextureKey('L', kCtrl, false, false, false, 'L').route == R::kBrowser,
        "non-recording Ctrl+L stays kBrowser");
  Check(RouteTextureKey('S', kCtrl, false, false, false, 'S').route == R::kBrowser,
        "non-recording Ctrl+S stays kBrowser");

  const TextureKey ctrl_v = RouteTextureKey('V', kCtrl, false, false, false, 'V');
  Check(ctrl_v.route == R::kPaste && ctrl_v.InjectionMods(kCtrl) == kCtrl,
        "non-recording Ctrl+V stays kPaste");
  const TextureKey shift_ins =
      RouteTextureKey(0x2d, kShift, false, false, false, 0);
  Check(shift_ins.route == R::kPaste && shift_ins.InjectionMods(kShift) == 2,
        "non-recording Shift+Insert stays kPaste with Ctrl mod");
  Check(RouteTextureKey('A', kCtrl, false, false, false, 'A').code == 12,
        "non-recording Ctrl+A stays code 12");
  Check(RouteTextureKey('C', kCtrl, false, false, false, 'C').code == 13,
        "non-recording Ctrl+C stays code 13");
  Check(RouteTextureKey('X', kCtrl, false, false, false, 'X').code == 14,
        "non-recording Ctrl+X stays code 14");
  Check(RouteTextureKey('A', 0, true, false, false, 'A').route == R::kCharacter,
        "non-recording editable A stays kCharacter");
}

void TestHeldKeyReleaseAcrossRecordingEnd() {
  using R = TextureKeyRoute;
  const int kCtrl = TextureKeyMods(false, true, false, false);
  const int kCtrlShift = TextureKeyMods(true, true, false, false);
  const int kAlt = TextureKeyMods(false, false, true, false);
  TextureImeState ime;

  auto verify_down_then_up_after_recording_ends = [&](int vk, int mods, int ch,
                                                      int want_code,
                                                      const char* label) {
    const TextureKey down =
        RouteTextureKey(vk, mods, false, false, false, ch, true);
    Check(down.route == R::kKey && down.code == want_code, label);
    ime.held[static_cast<size_t>(vk)] = down.code;

    // Recording ends before the key is released (e.g. modifier released first).
    const TextureKey up =
        RouteTextureKey(vk, mods, false, false, false, ch, false);
    Check(up.route != R::kModifier, label);
    const int released_code = std::exchange(ime.held[static_cast<size_t>(vk)], 0);
    Check(released_code == want_code, label);
    Check(ime.held[static_cast<size_t>(vk)] == 0, label);
  };

  verify_down_then_up_after_recording_ends('Y', kCtrlShift, 'Y', 1000 + 'y',
                                           "held Ctrl+Shift+Y releases cleanly");
  verify_down_then_up_after_recording_ends('V', kCtrl, 'V', 1000 + 'v',
                                           "held Ctrl+V releases cleanly");
  verify_down_then_up_after_recording_ends(0x27, kAlt, 0, 4,
                                           "held Alt+Right releases cleanly");
}

}  // namespace

int main() {
  TestRecordingModifiersAndSafetyGates();
  TestRecordingShortcutsAndPreservedMods();
  TestNonRecordingBehaviorUnchanged();
  TestHeldKeyReleaseAcrossRecordingEnd();
  if (g_failures != 0) {
    std::fprintf(stderr, "TOTAL FAILURES: %d\n", g_failures);
    return 1;
  }
  std::printf("zan_texture_embed_policy_test PASS\n");
  return 0;
}
