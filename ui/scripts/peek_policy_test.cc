// Mock host. Exercise the exact policy used by NavigateImpl.
#include "chrome/browser/ui/zan/zan_peek_policy.h"

#include <cstdio>
#include <cstdlib>
#include <initializer_list>

namespace {
using namespace zan;

void Check(bool ok, const char* what) {
  if (!ok) {
    std::fprintf(stderr, "PEEK_POLICY_FAIL: %s\n", what);
    std::exit(1);
  }
}

constexpr PeekNavigation kLink{"https", true, true, true, false, false, false, false};
constexpr PeekInputEvent kClick{PeekInputKind::kMouseDown, PeekMouseButton::kLeft,
                                1, false, true, false, false, false, false};
constexpr PeekInputEvent kEnter{PeekInputKind::kRawKeyDown, PeekMouseButton::kNone,
                                0, true, true, false, false, false, false};
constexpr PeekInputEvent kShiftRepeat{PeekInputKind::kRawKeyDown, PeekMouseButton::kNone,
                                      0, false, true, false, false, false, true};
constexpr PeekInputEvent kCtrlRepeat{PeekInputKind::kRawKeyDown, PeekMouseButton::kNone,
                                     0, false, false, true, false, false, true};
constexpr PeekInputEvent kPlainClick{PeekInputKind::kMouseDown, PeekMouseButton::kLeft,
                                     1, false, false, false, false, false, false};
constexpr PeekInputEvent kPlainEnter{PeekInputKind::kRawKeyDown, PeekMouseButton::kNone,
                                     0, true, false, false, false, false, false};
constexpr PinnedAutoPeekNavigation kPinnedBlankLink{
    "https", "https", PinnedAutoPeekDisposition::kNewForegroundTab,
    true, false, true, true, true, false, true, false, false, true, true,
    false, false, false, false, false};
constexpr PinnedAutoPeekNavigation kPinnedCurrentLink{
    "https", "https", PinnedAutoPeekDisposition::kCurrentTab,
    true, false, true, true, true, true, true, false, false, false, true,
    false, false, false, false, false};

void TestInput() {
  for (int mask = 0; mask < 16; ++mask) {
    for (auto event : {kClick, kEnter}) {
      event.shift = mask & 1;
      event.ctrl = mask & 2;
      event.meta = mask & 4;
      event.alt = mask & 8;
      Check(IsPeekArmingInput(event) == (mask == 1), "Shift only");
      Check(IsPlainLinkClickInput(event) == (mask == 0), "Unmodified plain click/Enter only");
      event.is_return_key = false;
      event.click_count = 2;
      Check(!IsPeekArmingInput(event), "other key or double click");
      Check(!IsPlainLinkClickInput(event), "plain: other key or double click");
    }
  }
  Check(!IsPeekArmingInput(kShiftRepeat), "modifier repeat alone never arms");
  Check(!IsPlainLinkClickInput(kShiftRepeat), "modifier repeat never arms plain click");
  Check(!IsPlainLinkClickInput(kCtrlRepeat), "ctrl repeat never arms plain click");
  for (auto button : {PeekMouseButton::kMiddle, PeekMouseButton::kRight,
                      PeekMouseButton::kNone, PeekMouseButton::kOther}) {
    auto event = kClick;
    event.button = button;
    Check(!IsPeekArmingInput(event), "non-primary press");
    event.shift = false;
    Check(!IsPlainLinkClickInput(event), "plain: non-primary press");
  }
}

void TestIntent() {
  PeekIntentTracker tracker;
  for (auto event : {kClick, kEnter}) {
    for (int mask = 0; mask < 256; ++mask) {
      PeekNavigation nav{"http", bool(mask & 1), bool(mask & 2), bool(mask & 4),
                         bool(mask & 8), bool(mask & 16), bool(mask & 32),
                         bool(mask & 64)};
      tracker.OnInput(101, event);
      Check(tracker.Claim(nav, 101, mask & 128) == (mask == 135),
            "active renderer GET link only, never menu or window.open");
      tracker.Invalidate();
    }
    for (auto scheme : {"file", "chrome", "blob", "javascript", "data", ""}) {
      tracker.OnInput(10, event);
      auto nav = kLink;
      nav.scheme = scheme;
      Check(!tracker.Claim(nav, 11, true), "unsupported scheme");
      Check(!tracker.Claim(kLink, 12, true), "spent even if ineligible");
    }
    for (int64_t dt : {-1, 0, 1, 1000000, 1000001}) {
      tracker.OnInput(100, event);
      Check(tracker.Claim(kLink, 100 + dt, true) == (dt >= 0 && dt <= 1000000),
            "fresh and monotonic");
      Check(!tracker.Claim(kLink, 101, true), "single consumption");
    }
    // Windows key-repeat of held Shift (or other pure modifier keys) after
    // MouseDown must NOT disarm the pending Shift+click intent.
    tracker.OnInput(100, event);
    tracker.OnInput(110, kShiftRepeat);
    tracker.OnInput(120, kShiftRepeat);
    tracker.OnInput(130, kCtrlRepeat);
    Check(tracker.Claim(kLink, 140, true), "held modifier repeat keeps arm");

    // Non-modifier key press still disarms.
    tracker.OnInput(100, event);
    PeekInputEvent letter{PeekInputKind::kRawKeyDown, PeekMouseButton::kNone,
                          0, false, true, false, false, false, false};
    tracker.OnInput(110, letter);
    Check(!tracker.Claim(kLink, 120, true), "non-modifier key disarms");

    tracker.OnInput(100, event);
    auto plain = kClick;
    plain.shift = false;
    tracker.OnInput(101, plain);
    Check(!tracker.Claim(kLink, 102, true), "plain click disarms");
    tracker.OnInput(100, event);
    tracker.Invalidate();
    Check(!tracker.Claim(kLink, 105, true), "page change or tab switch");

    // Four real-world Shift+Click entry cases (Chromium M159):
    // 1) Normal Shift+Click link (including <a target="_blank" rel="opener">,
    //    which takes OpenURL with kNewWindow and no contents_to_insert): hits.
    tracker.OnInput(100, event);
    Check(tracker.Claim(kLink, 101, true), "normal Shift+Click link enters Peek");

    // 2) Script window.open(url) inside Shift+Click handler (contents_to_insert):
    //    rejected without stealing the link's activation.
    tracker.OnInput(100, event);
    PeekNavigation script_open{"https", true, true, false, false, true, false, false};
    Check(!tracker.Claim(script_open, 101, true) && tracker.Claim(kLink, 102, true),
          "script window.open insertion is rejected and does not steal arm");

    // 3) kNewPopup (new_window == false): rejected without stealing arm.
    tracker.OnInput(100, event);
    PeekNavigation popup{"https", false, true, true, false, false, false, false};
    Check(!tracker.Claim(popup, 101, true) && tracker.Claim(kLink, 102, true),
          "kNewPopup is rejected and does not steal arm");

    // 4) Script form.submit() POST with target="_blank" (contents_to_insert,
    //    post may be false at AddNewContents time or true on OpenURL): rejected.
    tracker.OnInput(100, event);
    PeekNavigation form_insert{"https", true, true, false, false, true, true, false};
    Check(!tracker.Claim(form_insert, 101, true),
          "script form.submit insertion is rejected");
    tracker.OnInput(100, event);
    PeekNavigation form_post{"https", true, true, true, false, false, true, false};
    Check(!tracker.Claim(form_post, 101, true),
          "POST link navigation is rejected");

    // 5) Opener-suppressed CreateNewWindow insertion (SPA window.open(..., "_blank",
    //    "noopener") or target="_blank" routed via AddNewContents) with Shift+Click:
    //    accepted into Peek when !form_submission && !has_popup_features.
    tracker.OnInput(100, event);
    PeekNavigation blank_noopener{"https", true, true, true, false, true, false, false,
                                  /*opener_suppressed=*/true,
                                  /*form_submission=*/false,
                                  /*has_popup_features=*/false};
    Check(tracker.Claim(blank_noopener, 101, true),
          "Shift+Click opener-suppressed CreateNewWindow insertion enters Peek");

    // Opener-bearing, form-submission, popup-featured, or subframe insertions
    // stay rejected without stealing the pending Shift+Click arm.
    for (auto bad : {
             PeekNavigation{"https", true, true, true, false, true, false, false, false, false, false, true},
             PeekNavigation{"https", true, true, true, false, true, false, false, true, true, false, true},
             PeekNavigation{"https", true, true, true, false, true, false, false, true, false, true, true},
             PeekNavigation{"https", true, true, true, false, true, false, false, true, false, false, false},
         }) {
      tracker.OnInput(100, event);
      Check(!tracker.Claim(bad, 101, true) && tracker.Claim(kLink, 102, true),
            "opener-bearing/form/popup/subframe insertion rejected without stealing arm");
    }
  }
}

void TestPinnedAutoPeek() {
  PeekIntentTracker tracker;

  // Exhaustive truth table over core gating flags + active bit (2^12 = 4096)
  // for both kNewForegroundTab (target="_blank" with opener_suppressed &
  // inserting_contents) and kCurrentTab (same-tab <a href>).
  for (auto disposition : {PinnedAutoPeekDisposition::kNewForegroundTab,
                           PinnedAutoPeekDisposition::kCurrentTab}) {
    const bool inserting =
        disposition == PinnedAutoPeekDisposition::kNewForegroundTab;
    for (auto event : {kPlainClick, kPlainEnter}) {
      for (int mask = 0; mask < (1 << 12); ++mask) {
        const PinnedAutoPeekNavigation nav{
            "https",
            "http",
            disposition,
            bool(mask & (1 << 0)),   // source_is_pinned_tab
            bool(mask & (1 << 1)),   // source_is_peek_contents
            bool(mask & (1 << 2)),   // cross_site
            bool(mask & (1 << 3)),   // user_gesture
            bool(mask & (1 << 4)),   // renderer_link
            true,                    // initiated_by_link_click
            true,                    // from_primary_main_frame
            bool(mask & (1 << 5)),   // redirect
            bool(mask & (1 << 6)),   // context_menu
            inserting,               // inserting_contents
            true,                    // opener_suppressed
            bool(mask & (1 << 7)),   // form_submission
            false,                   // has_popup_features
            bool(mask & (1 << 8)),   // post
            bool(mask & (1 << 9)),   // service_worker
            bool(mask & (1 << 10)),  // same_document
        };
        const bool active = bool(mask & (1 << 11));
        const bool expect =
            nav.source_is_pinned_tab && !nav.source_is_peek_contents &&
            nav.cross_site && nav.user_gesture && nav.renderer_link &&
            !nav.redirect && !nav.context_menu && !nav.form_submission &&
            !nav.post && !nav.service_worker && !nav.same_document && active;
        tracker.OnInput(100, event);
        Check(tracker.ClaimPinnedAutoPeek(nav, 101, active) == expect,
              "pinned auto-peek full truth table");
        tracker.Invalidate();
      }
    }
  }

  // Real Chromium M159 kNewForegroundTab cases:
  for (auto event : {kPlainClick, kPlainEnter}) {
    // 1) Default <a href="https://other.com" target="_blank"> (implicit or
    //    explicit rel="noopener") and opener-suppressed
    //    window.open(url, "_blank", "noopener"): CreateNewWindow sets
    //    opener_suppressed=true and passes contents_to_insert via
    //    AddNewContents (without Blink WasInitiatedByLinkClick) -> hits Peek.
    tracker.OnInput(100, event);
    Check(tracker.ClaimPinnedAutoPeek(kPinnedBlankLink, 101, true),
          "M159 default target=_blank / noopener window.open hits Peek");

    // 2) Script window.open(url) with opener (opener_suppressed=false,
    //    contents_to_insert=true): rejected without stealing arm.
    tracker.OnInput(100, event);
    auto window_open_with_opener = kPinnedBlankLink;
    window_open_with_opener.opener_suppressed = false;
    Check(!tracker.ClaimPinnedAutoPeek(window_open_with_opener, 101, true) &&
              tracker.ClaimPinnedAutoPeek(kPinnedBlankLink, 102, true),
          "M159 window.open with opener rejected without stealing arm");

    // 3) kNewPopup (disposition=kOther or has_popup_features=true): rejected
    //    without stealing arm.
    tracker.OnInput(100, event);
    auto popup_disp = kPinnedBlankLink;
    popup_disp.disposition = PinnedAutoPeekDisposition::kOther;
    Check(!tracker.ClaimPinnedAutoPeek(popup_disp, 101, true) &&
              tracker.ClaimPinnedAutoPeek(kPinnedBlankLink, 102, true),
          "M159 kNewPopup disposition rejected without stealing arm");

    tracker.OnInput(100, event);
    auto popup_features = kPinnedBlankLink;
    popup_features.has_popup_features = true;
    Check(!tracker.ClaimPinnedAutoPeek(popup_features, 101, true) &&
              tracker.ClaimPinnedAutoPeek(kPinnedBlankLink, 102, true),
          "M159 popup window features rejected without stealing arm");

    // 4) target="_blank" POST form.submit() (form_submission=true, post=true):
    //    rejected without stealing arm.
    tracker.OnInput(100, event);
    auto form_blank_post = kPinnedBlankLink;
    form_blank_post.form_submission = true;
    form_blank_post.post = true;
    Check(!tracker.ClaimPinnedAutoPeek(form_blank_post, 101, true) &&
              tracker.ClaimPinnedAutoPeek(kPinnedBlankLink, 102, true),
          "M159 target=_blank POST form.submit rejected without stealing arm");

    // 5) Same-tab <a href> vs button onclick location.assign() (P1-2):
    //    location.assign produces LINK + user_gesture + !redirect, but
    //    WasInitiatedByLinkClick() == false -> rejected without stealing arm.
    tracker.OnInput(100, event);
    auto location_assign = kPinnedCurrentLink;
    location_assign.initiated_by_link_click = false;
    Check(!tracker.ClaimPinnedAutoPeek(location_assign, 101, true) &&
              tracker.ClaimPinnedAutoPeek(kPinnedCurrentLink, 102, true),
          "M159 button location.assign (initiated_by_link_click=false) rejected");

    // 6) Subframe / iframe target="_top" or target="_blank" (P2):
    //    from_primary_main_frame == false -> rejected without stealing arm.
    for (const auto& nav : {kPinnedCurrentLink, kPinnedBlankLink}) {
      tracker.OnInput(100, event);
      auto iframe_nav = nav;
      iframe_nav.from_primary_main_frame = false;
      Check(!tracker.ClaimPinnedAutoPeek(iframe_nav, 101, true) &&
                tracker.ClaimPinnedAutoPeek(nav, 102, true),
            "M159 iframe target=_top / target=_blank rejected");
    }
  }

  for (auto event : {kPlainClick, kPlainEnter}) {
    for (const auto& base_nav : {kPinnedBlankLink, kPinnedCurrentLink}) {
      // Unsupported source or target scheme is rejected and consumes the arm.
      for (auto scheme : {"file", "chrome", "blob", "javascript", "data", ""}) {
        tracker.OnInput(10, event);
        auto bad_target = base_nav;
        bad_target.target_scheme = scheme;
        Check(!tracker.ClaimPinnedAutoPeek(bad_target, 11, true),
              "pinned auto-peek rejects unsupported target scheme");
        Check(!tracker.ClaimPinnedAutoPeek(base_nav, 12, true),
              "pinned auto-peek arm spent after ineligible target scheme");

        tracker.OnInput(10, event);
        auto bad_source = base_nav;
        bad_source.source_scheme = scheme;
        Check(!tracker.ClaimPinnedAutoPeek(bad_source, 11, true),
              "pinned auto-peek rejects unsupported source scheme");
        Check(!tracker.ClaimPinnedAutoPeek(base_nav, 12, true),
              "pinned auto-peek arm spent after ineligible source scheme");
      }

      // Same-site navigation is rejected and consumes the arm so a later
      // unrelated event cannot reuse it.
      tracker.OnInput(100, event);
      auto same_site = base_nav;
      same_site.cross_site = false;
      Check(!tracker.ClaimPinnedAutoPeek(same_site, 101, true),
            "same-site link stays in pinned tab");
      Check(!tracker.ClaimPinnedAutoPeek(base_nav, 102, true),
            "same-site navigation consumes plain click arm");

      // Non-pinned tab never triggers auto-peek.
      tracker.OnInput(100, event);
      auto unpinned = base_nav;
      unpinned.source_is_pinned_tab = false;
      Check(!tracker.ClaimPinnedAutoPeek(unpinned, 101, true),
            "unpinned tab never triggers auto-peek");

      // Timing window: fresh, monotonic, and single-consumption.
      for (int64_t dt : {-1, 0, 1, 1000000, 1000001}) {
        tracker.OnInput(100, event);
        Check(tracker.ClaimPinnedAutoPeek(base_nav, 100 + dt, true) ==
                  (dt >= 0 && dt <= 1000000),
              "pinned auto-peek fresh and monotonic");
        Check(!tracker.ClaimPinnedAutoPeek(base_nav, 101, true),
              "pinned auto-peek single consumption");
      }

      // Background tab / popup (kOther) is rejected without stealing the arm.
      tracker.OnInput(100, event);
      auto bg_tab = base_nav;
      bg_tab.disposition = PinnedAutoPeekDisposition::kOther;
      Check(!tracker.ClaimPinnedAutoPeek(bg_tab, 101, true) &&
                tracker.ClaimPinnedAutoPeek(base_nav, 102, true),
            "kOther disposition rejected without stealing arm");

      // Script window.open (inserting_contents without opener_suppressed)
      // rejected without stealing arm.
      tracker.OnInput(100, event);
      auto script_open = base_nav;
      script_open.inserting_contents = true;
      script_open.opener_suppressed = false;
      Check(!tracker.ClaimPinnedAutoPeek(script_open, 101, true) &&
                tracker.ClaimPinnedAutoPeek(base_nav, 102, true),
            "script inserting_contents rejected without stealing arm");

      // Redirect / address bar / context menu / POST / inactive rejected.
      tracker.OnInput(100, event);
      auto redirect_nav = base_nav;
      redirect_nav.redirect = true;
      Check(!tracker.ClaimPinnedAutoPeek(redirect_nav, 101, true),
            "redirect rejected");

      tracker.OnInput(100, event);
      auto address_bar = base_nav;
      address_bar.renderer_link = false;
      Check(!tracker.ClaimPinnedAutoPeek(address_bar, 101, true),
            "address bar / non-link rejected");

      tracker.OnInput(100, event);
      auto menu_nav = base_nav;
      menu_nav.context_menu = true;
      Check(!tracker.ClaimPinnedAutoPeek(menu_nav, 101, true),
            "context menu rejected");

      tracker.OnInput(100, event);
      auto post_nav = base_nav;
      post_nav.post = true;
      Check(!tracker.ClaimPinnedAutoPeek(post_nav, 101, true),
            "POST rejected");

      tracker.OnInput(100, event);
      Check(!tracker.ClaimPinnedAutoPeek(base_nav, 101, false),
            "inactive tab rejected");

      // Modifier-key clicks (Cmd/Ctrl/Alt/Shift) or middle click never arm
      // plain click auto-peek.
      for (int mask = 1; mask < 16; ++mask) {
        auto mod_click = kPlainClick;
        mod_click.shift = mask & 1;
        mod_click.ctrl = mask & 2;
        mod_click.meta = mask & 4;
        mod_click.alt = mask & 8;
        tracker.OnInput(100, mod_click);
        Check(!tracker.ClaimPinnedAutoPeek(base_nav, 101, true),
              "modifier click never arms pinned auto-peek");
      }
      auto middle_click = kPlainClick;
      middle_click.button = PeekMouseButton::kMiddle;
      tracker.OnInput(100, middle_click);
      Check(!tracker.ClaimPinnedAutoPeek(base_nav, 101, true),
            "middle click never arms pinned auto-peek");

      // Page change / tab switch invalidates plain click arm.
      tracker.OnInput(100, event);
      tracker.Invalidate();
      Check(!tracker.ClaimPinnedAutoPeek(base_nav, 105, true),
            "invalidate clears pinned auto-peek arm");
    }
  }

  // Mutual independence with Shift+Click:
  // 1) Shift+Click arms Shift only, never plain pinned auto-peek.
  tracker.OnInput(100, kClick);
  Check(!tracker.ClaimPinnedAutoPeek(kPinnedBlankLink, 101, true),
        "Shift+Click does not trigger pinned auto-peek");
  Check(tracker.Claim(kLink, 102, true),
        "Shift+Click arm remains intact after pinned auto-peek check");

  // 2) Plain click arms pinned auto-peek only, never Shift+Click.
  tracker.OnInput(200, kPlainClick);
  Check(!tracker.Claim(kLink, 201, true),
        "plain click does not trigger Shift+Click");
  Check(tracker.ClaimPinnedAutoPeek(kPinnedCurrentLink, 202, true),
        "plain click arm remains intact after Shift+Click check");

  // 3) Shift+Click after plain click disarms plain click and arms Shift.
  tracker.OnInput(300, kPlainClick);
  tracker.OnInput(305, kClick);
  Check(!tracker.ClaimPinnedAutoPeek(kPinnedBlankLink, 306, true),
        "Shift+Click disarms prior plain click");
  Check(tracker.Claim(kLink, 307, true),
        "Shift+Click arm works after plain click");
}
}  // namespace

int main() {
  static_assert(zan::kZanOpenLinkInPeekCommandId == 50110);
  static_assert(zan::CanRunPeekPageShortcut(true, true, false));
  static_assert(!zan::CanRunPeekPageShortcut(false, true, false));
  static_assert(!zan::CanRunPeekPageShortcut(true, false, false));
  static_assert(!zan::CanRunPeekPageShortcut(true, true, true));
  TestInput();
  TestIntent();
  TestPinnedAutoPeek();
  std::puts("peek_policy_test: PASS");
}
