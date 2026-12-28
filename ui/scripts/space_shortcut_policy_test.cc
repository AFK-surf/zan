// The keys of a window's Nth Space (`zan_space_shortcut_policy.h`): which keys
// they are, what the shell is told, and what a Space's tip shows.
// Evidence tier: Mock host (the policy alone; not Real Chromium 160).

#include <cassert>
#include <cstdio>
#include <string>

#include "chrome/browser/ui/zan/zan_space_shortcut_policy.h"

int main() {
  using namespace zan;
  constexpr int kControl = 4, kAlt = 8, kKey1 = 0x31;

  // Ctrl on macOS, Alt elsewhere (Ctrl+1..9 are the tabs' there).
  static_assert(SpaceShortcutModifier(true, kControl, kAlt) == kControl);
  static_assert(SpaceShortcutModifier(false, kControl, kAlt) == kAlt);

  // The digits 1..9 and no other key.
  static_assert(SpaceShortcutIndex(kKey1 - 1, kKey1) == -1);  // 0
  static_assert(SpaceShortcutIndex(kKey1, kKey1) == 0);
  static_assert(SpaceShortcutIndex(kKey1 + 8, kKey1) == 8);
  static_assert(SpaceShortcutIndex(kKey1 + 9, kKey1) == -1);
  static_assert(SpaceShortcutIndex('A', kKey1) == -1);

  // Every key names its Space to the shell and back, and shows on its tip.
  for (int i = 0; i < kSpaceShortcutCount; ++i) {
    const std::string action = SpaceShortcutAction(i);
    assert(action == "select_space_" + std::to_string(i + 1));
    assert(SpaceIndexFromShortcutAction(action) == i);
    assert(SpaceShortcutLabel(i, true) == "\xE2\x8C\x83" + std::to_string(i + 1));
    assert(SpaceShortcutLabel(i, false) == "Alt+" + std::to_string(i + 1));
  }

  // Past the ninth there are no keys, so nothing to show or to answer.
  for (int i : {-1, kSpaceShortcutCount, 100}) {
    assert(SpaceShortcutAction(i).empty());
    assert(SpaceShortcutLabel(i, true).empty());
    assert(SpaceShortcutLabel(i, false).empty());
  }
  static_assert(SpaceIndexFromShortcutAction("select_space_0") == -1);
  static_assert(SpaceIndexFromShortcutAction("select_space_10") == -1);
  static_assert(SpaceIndexFromShortcutAction("select_space_") == -1);
  static_assert(SpaceIndexFromShortcutAction("select_space_x") == -1);
  static_assert(SpaceIndexFromShortcutAction("close_tab") == -1);
  static_assert(SpaceIndexFromShortcutAction("") == -1);

  std::puts("space_shortcut_policy_test: PASS");
  return 0;
}
