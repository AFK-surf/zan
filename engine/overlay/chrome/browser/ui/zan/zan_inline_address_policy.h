#ifndef CHROME_BROWSER_UI_ZAN_ZAN_INLINE_ADDRESS_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_INLINE_ADDRESS_POLICY_H_

namespace zan {

// Pure C++20 policy deciding whether `focus_location` (Cmd/Ctrl+L) focuses the
// sidebar address capsule inline (Zen-aligned) or opens the centered floating
// command overlay. Zero Chromium header dependencies so offline ASan/UBSan
// tests compile and exercise the exact production logic.

enum class FocusLocationTarget {
  kInlineSidebarAddress,
  kFloatingOverlay,
};

struct FocusLocationInput {
  bool has_sidebar = false;
  bool sidebar_attached = false;
  bool sidebar_collapsed = false;
  bool sidebar_hover_revealed = false;
  bool top_toolbar_visible = false;
  bool overlay_open = false;
  bool in_fullscreen = false;
  bool sidebar_supports_inline_keyboard = true;
};

// Selects inline sidebar address editing when the sidebar is mounted, supports
// inline keyboard/IME input, is visible (expanded in normal mode, or
// hover-revealed in collapsed/fullscreen mode), the top toolbar is hidden, and
// no floating overlay is currently open. Otherwise falls back to the centered
// floating command overlay.
constexpr FocusLocationTarget DecideFocusLocationTarget(
    const FocusLocationInput& input) noexcept {
  if (!input.has_sidebar || !input.sidebar_attached ||
      !input.sidebar_supports_inline_keyboard) {
    return FocusLocationTarget::kFloatingOverlay;
  }
  if (input.top_toolbar_visible || input.overlay_open) {
    return FocusLocationTarget::kFloatingOverlay;
  }
  const bool sidebar_visible =
      input.in_fullscreen
          ? input.sidebar_hover_revealed
          : (!input.sidebar_collapsed || input.sidebar_hover_revealed);
  return sidebar_visible ? FocusLocationTarget::kInlineSidebarAddress
                         : FocusLocationTarget::kFloatingOverlay;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_INLINE_ADDRESS_POLICY_H_
