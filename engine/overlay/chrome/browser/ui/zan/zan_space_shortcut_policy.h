#ifndef CHROME_BROWSER_UI_ZAN_ZAN_SPACE_SHORTCUT_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_SPACE_SHORTCUT_POLICY_H_

#include <string>
#include <string_view>

namespace zan {

// Pure C++20 policy for the keys of a window's Nth Space, as Arc binds them:
// Ctrl+1..9 on macOS; Alt+1..9 elsewhere, where Ctrl+1..9 are the tabs'.
// One place says which keys they are, what the shell is told when one is
// pressed, and what a Space's tip shows for them.

inline constexpr int kSpaceShortcutCount = 9;

// The one modifier the keys carry, of the two the caller names.
constexpr int SpaceShortcutModifier(bool is_mac, int control, int alt) noexcept {
  return is_mac ? control : alt;
}

// Which Space (0-based) the digit key `key_code` is of, `key_1` being the
// code of `1`; -1 for any other key.
constexpr int SpaceShortcutIndex(int key_code, int key_1) noexcept {
  const int index = key_code - key_1;
  return index >= 0 && index < kSpaceShortcutCount ? index : -1;
}

// What the shell's shortcut handler is told: "select_space_1" for the first.
inline std::string SpaceShortcutAction(int index) {
  if (index < 0 || index >= kSpaceShortcutCount) {
    return std::string();
  }
  return "select_space_" + std::to_string(index + 1);
}

// The Space (0-based) `action` names; -1 when it names none.
constexpr int SpaceIndexFromShortcutAction(std::string_view action) noexcept {
  constexpr std::string_view kPrefix = "select_space_";
  if (!action.starts_with(kPrefix) || action.size() != kPrefix.size() + 1) {
    return -1;
  }
  const int index = action.back() - '1';
  return index >= 0 && index < kSpaceShortcutCount ? index : -1;
}

// What the tip of the Space at `index` shows: "⌃4" on macOS, "Alt+4"
// elsewhere; "" past the ninth, which has no keys.
inline std::string SpaceShortcutLabel(int index, bool is_mac) {
  if (index < 0 || index >= kSpaceShortcutCount) {
    return std::string();
  }
  return std::string(is_mac ? "\xE2\x8C\x83" : "Alt+") +
         std::to_string(index + 1);
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_SPACE_SHORTCUT_POLICY_H_
