#ifndef CHROME_BROWSER_UI_ZAN_ZAN_PEEK_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_PEEK_POLICY_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

namespace zan {

// Pure C++20 policy for the Peek entry points (link context menu item and
// Alt/Option+click). Zero Chromium header dependencies so offline ASan/UBSan
// tests exercise the exact production decisions.

// "Open link in Peek" command id, unused in M160 chrome_command_ids.h. The
// render_view_context_menu.cc patch embeds it (apply-patches.test.mjs checks).
inline constexpr int kZanOpenLinkInPeekCommandId = 50110;

// How long after the click/release (`input_start`) an Alt-armed link download
// is still fresh: Blink delays it 500 ms after the click
// (html_anchor_element.cc), plus IPC.
inline constexpr int64_t kZanPeekArmWindowMs = 1500;

// Maximum hold time between trusted Alt+mousedown and click/release so a slow
// press-and-hold (e.g. >1 s) still opens Peek while an ancient unconsumed
// press can never match a later request.
inline constexpr int64_t kZanPeekMaxHoldMs = 10000;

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
};

// Whether `event` is the start of an activation Blink turns into a DOWNLOAD
// navigation policy (navigation_policy.cc): Alt alone with a single primary
// click or Return. Alt+Shift (new window), Alt+Ctrl/Cmd and middle click
// (split view / new tab) are never armed.
constexpr bool IsPeekArmingInput(const PeekInputEvent& event) noexcept {
  if (!event.alt || event.shift || event.ctrl || event.meta) {
    return false;
  }
  switch (event.kind) {
    case PeekInputKind::kMouseDown:
      return event.button == PeekMouseButton::kLeft && event.click_count <= 1;
    case PeekInputKind::kRawKeyDown:
      return event.is_return_key;
    case PeekInputKind::kOther:
      return false;
  }
  return false;
}

// Whether an arm taken `elapsed_ms` ago still covers a download request.
constexpr bool IsPeekArmFresh(int64_t elapsed_ms) noexcept {
  return elapsed_ms >= 0 && elapsed_ms <= kZanPeekArmWindowMs;
}

// What `DownloadUrlParameters` says about a download request.
struct PeekDownloadRequest {
  std::string_view scheme;
  std::string_view method;
  bool content_initiated = false;
  bool from_renderer = false;
  // RedirectMode::kFollow (Alt+click); `<a download>` clicks use kManual.
  bool follows_cross_origin_redirects = false;
  // `<a download="name">` sets a suggested file name; Alt+click never does.
  bool has_suggested_name = false;
  // Zan's DownloadURLParams.is_hyperlink_navigation: a followed link, never a
  // form (whose method and body never reach the browser), script or save.
  bool is_hyperlink_navigation = false;
};

// Whether a download is an Alt+clicked http(s) link (not `<a download>`, a
// form, a blob/data URL or a browser-initiated download).
constexpr bool IsPeekCandidateDownload(const PeekDownloadRequest& r) noexcept {
  return r.content_initiated && r.from_renderer && r.is_hyperlink_navigation &&
         r.follows_cross_origin_redirects && !r.has_suggested_name &&
         r.method == "GET" && IsPeekEligibleScheme(r.scheme);
}

// Per-source recent trusted Alt presses. A delayed Alt+click download carries
// its click time and belongs to the latest Alt press at or before it: fresh
// and live -> Peek; invalidated (plain click, switch-away, new page, Peek
// closed) or inactive -> deny only. A prevented Alt click sends nothing.
enum class PeekClaimKind {
  kNone,     // Not ours: Chrome's default download.
  kPeek,     // Open Peek and deny the download.
  kSwallow,  // Deny the download, open nothing.
};

struct PeekClaim {
  PeekClaimKind kind = PeekClaimKind::kNone;
  // Generation a kPeek claim is bound to.
  uint64_t token = 0;
};

// Browser and renderer stamp the same event; allow rounding only.
inline constexpr int64_t kZanPeekInputMatchToleranceUs = 1000;

class PeekIntentTracker {
 public:
  // A trusted mouse press, or an Alt+Return, at the event's own time.
  void OnInput(int64_t time_us, bool alt_arming) {
    if (!alt_arming) {
      // A plain click supersedes pending Alt presses and posted opens; clicks
      // at or after `time_us` belong to this later interaction, not an earlier
      // Alt press.
      Invalidate(time_us);
      return;
    }
    presses_[next_++ % presses_.size()] = {.time_us = time_us, .used = true};
  }

  // Source deactivated (tab switched away, Peek closed or handed off) or its
  // primary page changed. When `at_us > 0`, clicks at or after `at_us` are
  // never attributed to earlier invalidated Alt presses.
  void Invalidate(int64_t at_us = 0) {
    InvalidatePresses(at_us);
    ++generation_;
  }

  // Claims the press a download with `input_start_us` came from.
  PeekClaim Claim(int64_t input_start_us, int64_t now_us, bool source_active) {
    // An exact predecessor wins over one within rounding after the click.
    Press* own = Latest(input_start_us);
    own = own ? own : Latest(input_start_us + kZanPeekInputMatchToleranceUs);
    if (input_start_us <= 0 || !own || own->consumed) {
      return {};
    }
    if (own->invalidated_at_us > 0 &&
        input_start_us >= own->invalidated_at_us) {
      return {};
    }
    const int64_t hold_us = input_start_us - own->time_us;
    if (hold_us < -kZanPeekInputMatchToleranceUs ||
        hold_us > kZanPeekMaxHoldMs * 1000 || now_us < input_start_us ||
        !IsPeekArmFresh((now_us - input_start_us) / 1000)) {
      return {};
    }
    own->consumed = true;
    if (own->invalidated || !source_active) {
      return {PeekClaimKind::kSwallow, 0};
    }
    return {PeekClaimKind::kPeek, generation_};
  }

  // Whether a kPeek claim bound to `token` may still open Peek.
  bool IsCurrent(uint64_t token, bool source_active) const {
    return source_active && token == generation_;
  }

 private:
  struct Press {
    int64_t time_us = 0;
    int64_t invalidated_at_us = 0;
    bool used = false;
    bool invalidated = false;
    bool consumed = false;
  };

  Press* Latest(int64_t at_or_before_us) {
    Press* latest = nullptr;
    for (Press& press : presses_) {
      if (press.used && press.time_us <= at_or_before_us &&
          (!latest || press.time_us > latest->time_us)) {
        latest = &press;
      }
    }
    return latest;
  }

  void InvalidatePresses(int64_t at_us) {
    for (Press& press : presses_) {
      if (press.used && press.invalidated_at_us == 0 && at_us > 0) {
        press.invalidated_at_us = at_us;
      }
      press.invalidated = true;
    }
  }

  std::array<Press, 8> presses_{};
  size_t next_ = 0;
  uint64_t generation_ = 0;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_PEEK_POLICY_H_
