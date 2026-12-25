#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PEEK_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PEEK_POLICY_H_

#include <cstdint>
#include <string_view>

#include "chrome/browser/ui/zan/zan_standalone_shortcut_policy.h"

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

constexpr bool CanRunPeekPageShortcut(bool is_open,
                                      bool has_contents,
                                      bool beforeunload_pending) noexcept {
  return is_open && has_contents && !beforeunload_pending;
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

// Unmodified primary single-click or Enter (for Pinned/Favorite auto-Peek on
// cross-site links). Mutually exclusive with `IsPeekArmingInput`.
constexpr bool IsPlainLinkClickInput(const PeekInputEvent& event) noexcept {
  if (event.shift || event.alt || event.ctrl || event.meta ||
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
  bool opener_suppressed = false;
  bool form_submission = false;
  bool has_popup_features = false;
  bool from_primary_main_frame = true;
};

enum class PinnedAutoPeekDisposition {
  kOther,
  kNewForegroundTab,
  kCurrentTab,
};

struct PinnedAutoPeekNavigation {
  std::string_view source_scheme;
  std::string_view target_scheme;
  PinnedAutoPeekDisposition disposition = PinnedAutoPeekDisposition::kOther;
  bool source_is_pinned_tab = false;
  bool source_is_peek_contents = false;
  bool cross_site = false;
  bool user_gesture = false;
  bool renderer_link = false;
  bool initiated_by_link_click = false;
  bool from_primary_main_frame = false;
  bool redirect = false;
  bool context_menu = false;
  bool inserting_contents = false;
  bool opener_suppressed = false;
  bool form_submission = false;
  bool has_popup_features = false;
  bool post = false;
  bool service_worker = false;
  bool same_document = false;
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
    plain_click_at_ = IsPlainLinkClickInput(event) ? time_us : 0;
  }
  void Invalidate() {
    armed_at_ = 0;
    plain_click_at_ = 0;
  }

  bool Claim(const PeekNavigation& nav, int64_t now_us, bool active) {
    if (!nav.new_window || !nav.renderer_link || nav.context_menu ||
        nav.form_submission || nav.has_popup_features || nav.service_worker) {
      return false;
    }
    if (nav.inserting_contents &&
        (!nav.opener_suppressed || !nav.from_primary_main_frame)) {
      return false;
    }
    const int64_t press = armed_at_;
    armed_at_ = 0;
    return active && press > 0 && now_us >= press &&
           now_us - press <= kZanPeekArmWindowUs && nav.user_gesture &&
           !nav.post && IsPeekEligibleScheme(nav.scheme);
  }

  bool ClaimPinnedAutoPeek(const PinnedAutoPeekNavigation& nav,
                           int64_t now_us,
                           bool active) {
    if (nav.disposition == PinnedAutoPeekDisposition::kOther ||
        !nav.from_primary_main_frame || nav.redirect || nav.context_menu ||
        nav.form_submission || nav.has_popup_features || nav.service_worker ||
        nav.same_document || !nav.source_is_pinned_tab ||
        nav.source_is_peek_contents) {
      return false;
    }
    if (nav.disposition == PinnedAutoPeekDisposition::kCurrentTab) {
      if (nav.inserting_contents || !nav.renderer_link ||
          !nav.initiated_by_link_click) {
        return false;
      }
    } else if (nav.inserting_contents) {
      // kNewForegroundTab via CreateNewWindow -> AddNewContents: deliberately
      // covers both default `<a target="_blank">` (rel="noopener") and
      // opener-suppressed `window.open(..., "_blank", "noopener")` without
      // adding Blink patches; rejects opener-bearing windows, popups, and forms.
      if (!nav.opener_suppressed || !nav.renderer_link) {
        return false;
      }
    } else if (!nav.renderer_link) {
      return false;
    }
    const int64_t press = plain_click_at_;
    plain_click_at_ = 0;
    return active && press > 0 && now_us >= press &&
           now_us - press <= kZanPeekArmWindowUs && nav.user_gesture &&
           !nav.post && nav.cross_site &&
           IsPeekEligibleScheme(nav.source_scheme) &&
           IsPeekEligibleScheme(nav.target_scheme);
  }

 private:
  int64_t armed_at_ = 0;
  int64_t plain_click_at_ = 0;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PEEK_POLICY_H_
