#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PEEK_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PEEK_POLICY_H_

#include <cstdint>
#include <string_view>

namespace zan {

// Pure C++20 policy for the Peek entry points (link context menu item and
// Shift+click). Zero Chromium header dependencies so offline ASan/UBSan
// tests exercise the exact production decisions.

// "Open link in Peek" command id, unused in M160 chrome_command_ids.h. The
// render_view_context_menu.cc patch embeds it (apply-patches.test.mjs checks).
inline constexpr int kZanOpenLinkInPeekCommandId = 50110;

// Measured from the press. No delayed renderer download or posted action.
inline constexpr int64_t kZanPeekArmWindowUs = 1000000;

// Only http(s) links may be previewed (same trust boundary as
// `ZanPeekWidget::IsAllowedUrl`).
constexpr bool IsPeekEligibleScheme(std::string_view scheme) noexcept {
  return scheme == "http" || scheme == "https";
}

enum class PeekInputKind { kOther, kMouseDown, kRawKeyDown };
enum class PeekMouseButton { kNone, kLeft, kMiddle, kRight, kOther };

// A trusted (browser-side, never script-dispatched) `blink::WebInputEvent`.
struct PeekInputEvent {
  PeekInputKind kind = PeekInputKind::kOther;
  PeekMouseButton button = PeekMouseButton::kNone;
  int click_count = 0;
  bool is_return_key = false;
  bool shift = false;
  bool ctrl = false;
  bool alt = false;
  bool meta = false;
  bool is_modifier_key = false;
};

constexpr bool IsPeekArmingInput(const PeekInputEvent& event) noexcept {
  if (!event.shift || event.alt || event.ctrl || event.meta ||
      event.is_modifier_key) {
    return false;
  }
  return (event.kind == PeekInputKind::kMouseDown &&
          event.button == PeekMouseButton::kLeft && event.click_count == 1) ||
         (event.kind == PeekInputKind::kRawKeyDown && event.is_return_key);
}

struct PeekNavigation {
  std::string_view scheme;
  bool new_window;
  bool user_gesture;
  bool renderer_link;
  bool context_menu;
  bool inserting_contents;
  bool post;
  bool service_worker;
};

// One trusted press per source. Resolve it before calling into the widget,
// which may synchronously change focus, navigate or destroy the source.
class PeekIntentTracker {
 public:
  void OnInput(int64_t time_us, const PeekInputEvent& event) {
    if (event.kind == PeekInputKind::kOther ||
        (event.kind == PeekInputKind::kRawKeyDown && event.is_modifier_key)) {
      return;
    }
    armed_at_ = IsPeekArmingInput(event) ? time_us : 0;
  }
  void Invalidate() { armed_at_ = 0; }

  bool Claim(const PeekNavigation& nav, int64_t now_us, bool active) {
    if (!nav.new_window || !nav.renderer_link || nav.context_menu ||
        nav.inserting_contents || nav.service_worker) {
      return false;
    }
    const int64_t press = armed_at_;
    Invalidate();
    return active && press > 0 && now_us >= press &&
           now_us - press <= kZanPeekArmWindowUs && nav.user_gesture &&
           !nav.post && IsPeekEligibleScheme(nav.scheme);
  }

 private:
  int64_t armed_at_ = 0;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PEEK_POLICY_H_
