#include <cassert>
#include <cmath>
#include <iostream>
#include <string_view>

#include "chrome/browser/ui/zan/zan_context_menu_filter_policy.h"
#include "chrome/browser/ui/zan/zan_context_menu_policy.h"
#include "chrome/browser/ui/zan/zan_little_zan_policy.h"

int main() {
  static_assert(zan::LittleZanFrameAlpha(true, false, 1.0) == 0.0);
  static_assert(zan::LittleZanFrameAlpha(true, true, 0.45) == 0.45);
  static_assert(zan::LittleZanFrameAlpha(false, true, 0.45) == 1.0);
  static_assert(zan::LittleZanFrameAlpha(false, false, 1.0) == 1.0);

  using zan::AllowLittleZan;
  using zan::LittleZanSource;
  using zan::LittleZanSpaceMatches;

  static_assert(zan::LittleZanInsets(82, false) == std::pair{82, 0});
  static_assert(zan::LittleZanInsets(82, true) == std::pair{0, 82});
  static_assert(zan::ValidLittleZanMenu(true, 128));
  static_assert(zan::ValidLittleZanMenu(true, 284));
  static_assert(zan::ValidLittleZanMenu(false, 0));
  static_assert(!zan::ValidLittleZanMenu(true, 0));
  static_assert(!zan::ValidLittleZanMenu(true, 285));
  static_assert(!zan::ValidLittleZanMenu(false, 1));
  static_assert(!zan::ValidLittleZanMenu(false, -1));
  static_assert(zan::kLittleZanCommandId == 50114);
  static_assert(!zan::IsGoogleOnlyContextMenuCommand(zan::kLittleZanCommandId));
  assert(zan::GlyphForContextMenuCommand(zan::kLittleZanCommandId) == "zap");
  assert(zan::GlyphForContextMenuCommand(50110) == "eye");
  assert(zan::GlyphForContextMenuCommand(50111).empty());

  for (auto scheme : {"http", "https"}) {
    for (bool enabled : {false, true}) {
      assert(AllowLittleZan(scheme, LittleZanSource::kMenu, enabled));
      assert(AllowLittleZan(scheme, LittleZanSource::kExternal, enabled) ==
             enabled);
      assert(!AllowLittleZan(scheme, LittleZanSource::kIndirect, enabled));
    }
  }
  for (auto scheme : {"", "file", "chrome", "data", "javascript", "mailto",
                      "blob", "chrome-extension", "httpsx"}) {
    assert(!AllowLittleZan(scheme, LittleZanSource::kMenu, true));
    assert(!AllowLittleZan(scheme, LittleZanSource::kExternal, true));
  }

  // Zan's other windows go back behind the app the link came from only when
  // the link is what made Zan the active app.
  static_assert(zan::LittleZanActivatedByLink(0));
  static_assert(zan::LittleZanActivatedByLink(zan::kLittleZanActivationMs));
  static_assert(zan::LittleZanActivatedByLink(-zan::kLittleZanActivationMs));
  static_assert(!zan::LittleZanActivatedByLink(zan::kLittleZanActivationMs + 1));
  static_assert(
      !zan::LittleZanActivatedByLink(-zan::kLittleZanActivationMs - 1));
  static_assert(!zan::LittleZanActivatedByLink(3600e3));

  // Closing a Little Zan opened over another app yields activation back to it
  // only while Zan is active, no other Little Zan sits above it, and the user
  // has not promoted or switched to another Zan window.
  static_assert(zan::LittleZanShouldReturnToOrigin(true, true, false, false));
  static_assert(!zan::LittleZanShouldReturnToOrigin(false, true, false, false));
  static_assert(!zan::LittleZanShouldReturnToOrigin(true, false, false, false));
  static_assert(!zan::LittleZanShouldReturnToOrigin(true, true, true, false));
  static_assert(!zan::LittleZanShouldReturnToOrigin(true, true, false, true));

  // OpenURLFromTab routing: current tab loads in place without needing a
  // gesture; new tab/window links load in place on user gesture; popups open
  // in a real popup window on user gesture; other dispositions are denied.
  using zan::LittleZanNewContentsRequest;
  using zan::LittleZanOpenAction;
  using zan::LittleZanTarget;
  using zan::ResolveLittleZanAddNewContents;
  using zan::ResolveLittleZanOpenUrl;
  for (auto scheme : {"http", "https"}) {
    for (bool gesture : {false, true}) {
      assert(ResolveLittleZanOpenUrl(scheme, LittleZanTarget::kCurrent,
                                     gesture) ==
             LittleZanOpenAction::kLoadInPlace);
      assert(ResolveLittleZanOpenUrl(scheme, LittleZanTarget::kNewTabOrWindow,
                                     gesture) ==
             (gesture ? LittleZanOpenAction::kLoadInPlace
                      : LittleZanOpenAction::kDeny));
      assert(ResolveLittleZanOpenUrl(scheme, LittleZanTarget::kPopup,
                                     gesture) ==
             (gesture ? LittleZanOpenAction::kOpenPopup
                      : LittleZanOpenAction::kDeny));
      assert(ResolveLittleZanOpenUrl(scheme, LittleZanTarget::kOther,
                                     gesture) == LittleZanOpenAction::kDeny);
    }
  }
  for (auto scheme : {"", "about", "file", "chrome", "data", "javascript",
                      "blob"}) {
    assert(ResolveLittleZanOpenUrl(scheme, LittleZanTarget::kCurrent, true) ==
           LittleZanOpenAction::kDeny);
    assert(ResolveLittleZanOpenUrl(scheme, LittleZanTarget::kNewTabOrWindow,
                                   true) == LittleZanOpenAction::kDeny);
    assert(ResolveLittleZanOpenUrl(scheme, LittleZanTarget::kPopup, true) ==
           LittleZanOpenAction::kDeny);
  }

  // AddNewContents routing:
  // 1) Ordinary opener-suppressed target=_blank http(s) link loads in place.
  static_assert(
      ResolveLittleZanAddNewContents(LittleZanNewContentsRequest{
          .scheme = "https",
          .target = LittleZanTarget::kNewTabOrWindow,
          .user_gesture = true,
      }) == LittleZanOpenAction::kLoadInPlace);
  static_assert(
      ResolveLittleZanAddNewContents(LittleZanNewContentsRequest{
          .scheme = "http",
          .target = LittleZanTarget::kNewTabOrWindow,
          .user_gesture = true,
      }) == LittleZanOpenAction::kLoadInPlace);
  // 2) Google Sign-In / OAuth popups (kNewPopup with opener) open as real
  //    popups, including window.open("", ...) / about:blank before redirect.
  static_assert(
      ResolveLittleZanAddNewContents(LittleZanNewContentsRequest{
          .scheme = "https",
          .target = LittleZanTarget::kPopup,
          .user_gesture = true,
          .has_opener = true,
          .has_popup_features = true,
      }) == LittleZanOpenAction::kOpenPopup);
  static_assert(
      ResolveLittleZanAddNewContents(LittleZanNewContentsRequest{
          .scheme = "",
          .is_empty_or_about_blank = true,
          .target = LittleZanTarget::kPopup,
          .user_gesture = true,
          .has_opener = true,
          .has_popup_features = true,
      }) == LittleZanOpenAction::kOpenPopup);
  static_assert(
      ResolveLittleZanAddNewContents(LittleZanNewContentsRequest{
          .scheme = "about",
          .is_empty_or_about_blank = true,
          .target = LittleZanTarget::kPopup,
          .user_gesture = true,
          .has_opener = true,
      }) == LittleZanOpenAction::kOpenPopup);
  // 3) Opener-retaining window.open(url, "_blank") without popup features
  //    still opens a real popup to preserve window.opener and WindowProxy.
  static_assert(
      ResolveLittleZanAddNewContents(LittleZanNewContentsRequest{
          .scheme = "https",
          .target = LittleZanTarget::kNewTabOrWindow,
          .user_gesture = true,
          .has_opener = true,
      }) == LittleZanOpenAction::kOpenPopup);
  static_assert(
      ResolveLittleZanAddNewContents(LittleZanNewContentsRequest{
          .scheme = "",
          .is_empty_or_about_blank = true,
          .target = LittleZanTarget::kNewTabOrWindow,
          .user_gesture = true,
          .has_opener = true,
      }) == LittleZanOpenAction::kOpenPopup);
  // 4) Opener-suppressed popups (noopener + popup features) and cross-window
  //    POST forms preserve their dedicated popup WebContents for http(s),
  //    while refusing dead opener-less blank popups.
  static_assert(
      ResolveLittleZanAddNewContents(LittleZanNewContentsRequest{
          .scheme = "https",
          .target = LittleZanTarget::kPopup,
          .user_gesture = true,
          .has_opener = false,
          .has_popup_features = true,
      }) == LittleZanOpenAction::kOpenPopup);
  static_assert(
      ResolveLittleZanAddNewContents(LittleZanNewContentsRequest{
          .scheme = "https",
          .target = LittleZanTarget::kNewTabOrWindow,
          .user_gesture = true,
          .has_opener = false,
          .has_popup_features = true,
      }) == LittleZanOpenAction::kOpenPopup);
  static_assert(
      ResolveLittleZanAddNewContents(LittleZanNewContentsRequest{
          .scheme = "https",
          .target = LittleZanTarget::kNewTabOrWindow,
          .user_gesture = true,
          .has_opener = false,
          .has_post_data = true,
      }) == LittleZanOpenAction::kOpenPopup);
  static_assert(
      ResolveLittleZanAddNewContents(LittleZanNewContentsRequest{
          .scheme = "",
          .is_empty_or_about_blank = true,
          .target = LittleZanTarget::kPopup,
          .user_gesture = true,
          .has_opener = false,
      }) == LittleZanOpenAction::kDeny);
  static_assert(
      ResolveLittleZanAddNewContents(LittleZanNewContentsRequest{
          .scheme = "about",
          .is_empty_or_about_blank = true,
          .target = LittleZanTarget::kPopup,
          .user_gesture = true,
          .has_opener = false,
      }) == LittleZanOpenAction::kDeny);
  // 5) No user gesture, disallowed targets (kCurrent / kOther), or disallowed
  //    schemes are always denied even with opener or popup features.
  static_assert(
      ResolveLittleZanAddNewContents(LittleZanNewContentsRequest{
          .scheme = "https",
          .target = LittleZanTarget::kPopup,
          .user_gesture = false,
          .has_opener = true,
          .has_popup_features = true,
      }) == LittleZanOpenAction::kDeny);
  static_assert(
      ResolveLittleZanAddNewContents(LittleZanNewContentsRequest{
          .scheme = "https",
          .target = LittleZanTarget::kNewTabOrWindow,
          .user_gesture = false,
          .has_opener = true,
      }) == LittleZanOpenAction::kDeny);
  static_assert(
      ResolveLittleZanAddNewContents(LittleZanNewContentsRequest{
          .scheme = "https",
          .target = LittleZanTarget::kCurrent,
          .user_gesture = true,
          .has_opener = true,
      }) == LittleZanOpenAction::kDeny);
  static_assert(
      ResolveLittleZanAddNewContents(LittleZanNewContentsRequest{
          .scheme = "https",
          .target = LittleZanTarget::kOther,
          .user_gesture = true,
          .has_opener = true,
      }) == LittleZanOpenAction::kDeny);
  for (auto scheme : {"file", "chrome", "data", "javascript", "blob",
                      "chrome-extension", "about"}) {
    assert(ResolveLittleZanAddNewContents(LittleZanNewContentsRequest{
               .scheme = scheme,
               .is_empty_or_about_blank = false,
               .target = LittleZanTarget::kPopup,
               .user_gesture = true,
               .has_opener = true,
               .has_popup_features = true,
           }) == LittleZanOpenAction::kDeny);
    assert(ResolveLittleZanAddNewContents(LittleZanNewContentsRequest{
               .scheme = scheme,
               .is_empty_or_about_blank = false,
               .target = LittleZanTarget::kNewTabOrWindow,
               .user_gesture = true,
           }) == LittleZanOpenAction::kDeny);
  }

  assert(LittleZanSpaceMatches("Default", "", "legacy"));
  assert(!LittleZanSpaceMatches("Profile 2", "", "legacy"));
  assert(!LittleZanSpaceMatches("Default", "Profile 2", "work"));
  assert(LittleZanSpaceMatches("Profile 2", "Profile 2", "work"));
  assert(!LittleZanSpaceMatches("Profile 2", "Profile 2", ""));
  // The page: a rounded card inset on three sides under the bar.
  static_assert(zan::LittleZanCardBounds(1080, 760, 8, 10.0f) ==
                zan::LittleZanCard{8, 41, 1064, 711, 10.0f});
  static_assert(zan::LittleZanCardBounds(1080, 760, 0, 10.0f) ==
                zan::LittleZanCard{0, 41, 1080, 719, 0.0f});
  // Too small for a frame: edge to edge, never a negative size.
  static_assert(zan::LittleZanCardBounds(30, 760, 8, 10.0f) ==
                zan::LittleZanCard{0, 41, 30, 719, 0.0f});
  static_assert(zan::LittleZanCardBounds(1080, 60, 8, 10.0f) ==
                zan::LittleZanCard{0, 41, 1080, 19, 0.0f});
  static_assert(zan::LittleZanCardBounds(1080, 20, 8, 10.0f) ==
                zan::LittleZanCard{0, 20, 1080, 0, 0.0f});
  // Tab fullscreen fills the entire window with zero radius and hides the bar.
  static_assert(zan::LittleZanCardBoundsForState(1080, 760, 8, 10.0f, false) ==
                zan::LittleZanCard{8, 41, 1064, 711, 10.0f});
  static_assert(zan::LittleZanCardBoundsForState(1920, 1080, 8, 10.0f, true) ==
                zan::LittleZanCard{0, 0, 1920, 1080, 0.0f});
  static_assert(zan::LittleZanCardBoundsForState(0, -10, 8, 10.0f, true) ==
                zan::LittleZanCard{0, 0, 0, 0, 0.0f});
  static_assert(zan::LittleZanBarVisible(false));
  static_assert(!zan::LittleZanBarVisible(true));

  // Windows client-area & DWM insets drop to zero in fullscreen.
  static_assert(zan::LittleZanWinClientAreaInsets(8, false, false) ==
                zan::LittleZanWinInsets{0, 8, 8, 8});
  static_assert(zan::LittleZanWinClientAreaInsets(8, true, false) ==
                zan::LittleZanWinInsets{8, 8, 8, 8});
  static_assert(zan::LittleZanWinClientAreaInsets(8, false, true) ==
                zan::LittleZanWinInsets{0, 0, 0, 0});
  static_assert(zan::LittleZanWinClientAreaInsets(8, true, true) ==
                zan::LittleZanWinInsets{0, 0, 0, 0});
  static_assert(zan::LittleZanWinDwmTopInset(false) ==
                zan::kLittleZanDwmTopInset);
  static_assert(zan::LittleZanWinDwmTopInset(true) == 0);

  // Escape priority: overlay > tab_fullscreen > close.
  using zan::LittleZanEscapeAction;
  using zan::LittleZanEscapeActionFor;
  static_assert(LittleZanEscapeActionFor(true, true) ==
                LittleZanEscapeAction::kCloseOverlay);
  static_assert(LittleZanEscapeActionFor(true, false) ==
                LittleZanEscapeAction::kCloseOverlay);
  static_assert(LittleZanEscapeActionFor(false, true) ==
                LittleZanEscapeAction::kExitTabFullscreen);
  static_assert(LittleZanEscapeActionFor(false, false) ==
                LittleZanEscapeAction::kCloseWindow);

  // HTML5 tab fullscreen state machine.
  {
    // 1. Normal window -> enter tab fullscreen -> steady -> exit restores OS.
    zan::LittleZanFullscreenState fs;
    assert(!fs.IsTabFullscreen());
    auto t = fs.EnterFromTab(/*widget_is_fullscreen=*/false);
    assert(fs.IsTabFullscreen() && !fs.was_os_fullscreen_before_tab &&
           fs.entering_os_fullscreen);
    assert(t == (zan::LittleZanFullscreenTransition{
                    .enter_os_fullscreen = true,
                    .exit_os_fullscreen = false,
                    .notify_web_contents_exit = false,
                    .layout_changed = true}));
    // Async macOS enter transition: intermediate bounds with !IsFullscreen()
    // must NOT falsely exit tab fullscreen.
    t = fs.OnWidgetFullscreenObserved(/*widget_is_fullscreen=*/false,
                                      /*transition_complete=*/false);
    assert(fs.IsTabFullscreen() && fs.entering_os_fullscreen);
    assert(t == zan::LittleZanFullscreenTransition{});
    // OS finishes entering fullscreen.
    t = fs.OnWidgetFullscreenObserved(/*widget_is_fullscreen=*/true,
                                      /*transition_complete=*/true);
    assert(fs.IsTabFullscreen() && !fs.entering_os_fullscreen);
    assert(t == zan::LittleZanFullscreenTransition{});
    // Duplicate EnterFromTab while already fullscreen keeps original pre-state.
    t = fs.EnterFromTab(/*widget_is_fullscreen=*/true);
    assert(fs.IsTabFullscreen() && !fs.was_os_fullscreen_before_tab);
    assert(t == zan::LittleZanFullscreenTransition{});
    // Renderer exits tab fullscreen -> restores OS fullscreen off.
    t = fs.ExitFromTab(/*widget_is_fullscreen=*/true);
    assert(!fs.IsTabFullscreen() && !fs.was_os_fullscreen_before_tab);
    assert(t == (zan::LittleZanFullscreenTransition{
                    .enter_os_fullscreen = false,
                    .exit_os_fullscreen = true,
                    .notify_web_contents_exit = false,
                    .layout_changed = true}));
    // Idempotent second exit.
    t = fs.ExitFromTab(/*widget_is_fullscreen=*/false);
    assert(t == zan::LittleZanFullscreenTransition{});

    // 2. Window already OS-fullscreen before tab fullscreen: exiting tab
    // fullscreen keeps the window in OS fullscreen.
    t = fs.EnterFromTab(/*widget_is_fullscreen=*/true);
    assert(fs.IsTabFullscreen() && fs.was_os_fullscreen_before_tab &&
           !fs.entering_os_fullscreen);
    assert(t == (zan::LittleZanFullscreenTransition{
                    .enter_os_fullscreen = false,
                    .exit_os_fullscreen = false,
                    .notify_web_contents_exit = false,
                    .layout_changed = true}));
    t = fs.ExitFromTab(/*widget_is_fullscreen=*/true);
    assert(!fs.IsTabFullscreen() && !fs.was_os_fullscreen_before_tab);
    assert(t == (zan::LittleZanFullscreenTransition{
                    .enter_os_fullscreen = false,
                    .exit_os_fullscreen = false,
                    .notify_web_contents_exit = false,
                    .layout_changed = true}));

    // 3. External OS exit after reaching steady fullscreen notifies WebContents.
    fs.EnterFromTab(/*widget_is_fullscreen=*/false);
    fs.OnWidgetFullscreenObserved(/*widget_is_fullscreen=*/true, false);
    t = fs.OnWidgetFullscreenObserved(/*widget_is_fullscreen=*/false, false);
    assert(!fs.IsTabFullscreen());
    assert(t == (zan::LittleZanFullscreenTransition{
                    .enter_os_fullscreen = false,
                    .exit_os_fullscreen = false,
                    .notify_web_contents_exit = true,
                    .layout_changed = true}));

    // 4. Failed OS enter transition (transition_complete=true, !IsFullscreen)
    // cleanly rolls back tab fullscreen and notifies WebContents.
    fs.EnterFromTab(/*widget_is_fullscreen=*/false);
    t = fs.OnWidgetFullscreenObserved(/*widget_is_fullscreen=*/false,
                                      /*transition_complete=*/true);
    assert(!fs.IsTabFullscreen());
    assert(t == (zan::LittleZanFullscreenTransition{
                    .enter_os_fullscreen = false,
                    .exit_os_fullscreen = false,
                    .notify_web_contents_exit = true,
                    .layout_changed = true}));

    // 5. Display permission gate & cross-display fullscreen switch.
    static_assert(zan::LittleZanFullscreenDisplayId(42, true) == 42);
    static_assert(zan::LittleZanFullscreenDisplayId(42, false) ==
                  zan::kLittleZanInvalidDisplayId);
    static_assert(zan::LittleZanFullscreenDisplayId(
                      zan::kLittleZanInvalidDisplayId, true) ==
                  zan::kLittleZanInvalidDisplayId);
    // Enter on display 10, then request same display 10 -> no OS re-enter.
    t = fs.EnterFromTab(/*widget_is_fullscreen=*/false, /*current=*/10,
                        /*target=*/10);
    assert(t.enter_os_fullscreen && fs.target_display_id == 10);
    fs.OnWidgetFullscreenObserved(/*widget_is_fullscreen=*/true, true);
    t = fs.EnterFromTab(/*widget_is_fullscreen=*/true, /*current=*/10,
                        /*target=*/10);
    assert(!t.enter_os_fullscreen && !t.layout_changed &&
           fs.target_display_id == 10);
    // Switch from display 10 to display 20 -> triggers OS fullscreen switch.
    t = fs.EnterFromTab(/*widget_is_fullscreen=*/true, /*current=*/10,
                        /*target=*/20);
    assert(t.enter_os_fullscreen && t.target_display_id == 20 &&
           fs.entering_os_fullscreen && fs.target_display_id == 20 &&
           !fs.was_os_fullscreen_before_tab);
    // Repeated request for same pending target 20 while macOS async switch is
    // still in flight (window still reports display 10) is deduplicated.
    fs.OnWidgetFullscreenObserved(/*widget_is_fullscreen=*/true,
                                  /*transition_complete=*/false,
                                  /*current=*/10);
    assert(fs.entering_os_fullscreen);
    t = fs.EnterFromTab(/*widget_is_fullscreen=*/true, /*current=*/10,
                        /*target=*/20);
    assert(!t.enter_os_fullscreen && !t.layout_changed &&
           fs.entering_os_fullscreen && fs.target_display_id == 20);
    fs.OnWidgetFullscreenObserved(/*widget_is_fullscreen=*/true,
                                  /*transition_complete=*/true,
                                  /*current=*/20);
    assert(!fs.entering_os_fullscreen);
    // No-permission / invalid target while already fullscreen is a no-op.
    t = fs.EnterFromTab(/*widget_is_fullscreen=*/true, /*current=*/20,
                        /*target=*/zan::kLittleZanInvalidDisplayId);
    assert(!t.enter_os_fullscreen && !t.layout_changed);
    // Exit restores OS fullscreen off and clears target_display_id.
    t = fs.ExitFromTab(/*widget_is_fullscreen=*/true, /*current=*/20);
    assert(t.exit_os_fullscreen && !t.enter_os_fullscreen &&
           !fs.IsTabFullscreen() &&
           fs.target_display_id == zan::kLittleZanInvalidDisplayId);

    // 6. Already OS-fullscreen on display A (10) -> page enters tab fullscreen
    // on display B (20) -> exit restores OS fullscreen back to display A (10).
    t = fs.EnterFromTab(/*widget_is_fullscreen=*/true, /*current=*/10,
                        /*target=*/20);
    assert(t.enter_os_fullscreen && t.target_display_id == 20 &&
           fs.was_os_fullscreen_before_tab &&
           fs.display_id_prior_to_tab_fullscreen == 10 &&
           fs.entering_os_fullscreen);
    // Repeated target 20 while still in flight on display 10 is deduplicated.
    t = fs.EnterFromTab(/*widget_is_fullscreen=*/true, /*current=*/10,
                        /*target=*/20);
    assert(!t.enter_os_fullscreen && fs.entering_os_fullscreen);
    fs.OnWidgetFullscreenObserved(/*widget_is_fullscreen=*/true, true, 20);
    t = fs.ExitFromTab(/*widget_is_fullscreen=*/true, /*current=*/20);
    assert(!t.exit_os_fullscreen && t.enter_os_fullscreen &&
           t.target_display_id == 10 && t.layout_changed &&
           !fs.IsTabFullscreen() && !fs.was_os_fullscreen_before_tab &&
           fs.display_id_prior_to_tab_fullscreen ==
               zan::kLittleZanInvalidDisplayId);
    // If display B disconnects (current_display_id becomes invalid) before exit,
    // exit does not emit a bogus cross-display switch.
    fs.EnterFromTab(/*widget_is_fullscreen=*/true, /*current=*/10,
                    /*target=*/20);
    fs.OnWidgetFullscreenObserved(/*widget_is_fullscreen=*/true, true, 20);
    t = fs.ExitFromTab(/*widget_is_fullscreen=*/true,
                       /*current=*/zan::kLittleZanInvalidDisplayId);
    assert(!t.exit_os_fullscreen && !t.enter_os_fullscreen && t.layout_changed);
  }

  // Opening: from the link, small and clear, to the window's own place.
  const auto near = [](double a, double b) { return std::abs(a - b) < 1e-9; };
  const auto first = zan::LittleZanZoomAt(0, 100, 900, 800, 500);
  assert(near(first.scale, zan::kLittleZanZoomStartScale) &&
         near(first.cx, 100) && near(first.cy, 900) && near(first.opacity, 0));
  for (double late : {zan::kLittleZanZoomMs, zan::kLittleZanZoomMs + 500}) {
    const auto last = zan::LittleZanZoomAt(late, 100, 900, 800, 500);
    assert(near(last.scale, 1) && near(last.cx, 800) && near(last.cy, 500) &&
           near(last.opacity, 1));
  }
  double scale = 0, opacity = -1;
  for (int ms = 0; ms <= 240; ++ms) {
    const auto at = zan::LittleZanZoomAt(ms, 100, 900, 800, 500);
    assert(at.scale >= scale && at.scale <= 1 && at.opacity >= opacity);
    assert(at.cx >= 100 && at.cx <= 800 && at.cy <= 900 && at.cy >= 500);
    scale = at.scale;
    opacity = at.opacity;
  }
  assert(near(zan::LittleZanZoomAt(zan::kLittleZanZoomFadeMs, 0, 0, 1, 1).opacity, 1));
  assert(near(zan::LittleZanZoomAt(-5, 100, 900, 800, 500).scale,
              zan::kLittleZanZoomStartScale));

  // Closing: from where it is drawn back into the link, gone at the end.
  {
    const zan::LittleZanZoom rest{1, 800, 500, 1};
    const auto start = zan::LittleZanShrinkAt(0, rest, 100, 900);
    assert(near(start.scale, 1) && near(start.cx, 800) && near(start.cy, 500) &&
           near(start.opacity, 1));
    for (double p : {1.0, 1.5}) {
      const auto end = zan::LittleZanShrinkAt(p, rest, 100, 900);
      assert(near(end.scale, zan::kLittleZanZoomStartScale) && near(end.cx, 100) &&
             near(end.cy, 900) && near(end.opacity, 0));
    }
    // Mid-zoom it starts where the zoom had got to.
    const auto mid = zan::LittleZanZoomAt(60, 100, 900, 800, 500);
    const auto half = zan::LittleZanShrinkAt(0.5, mid, 100, 900);
    assert(near(half.scale, (mid.scale + zan::kLittleZanZoomStartScale) / 2) &&
           near(half.opacity, mid.opacity / 2));
    static_assert(zan::kLittleZanShrinkMs == 180);
    // The ease-out it runs on: all the way in its time, ahead of the clock.
    assert(near(zan::LittleZanShrinkProgress(-5), 0) &&
           near(zan::LittleZanShrinkProgress(zan::kLittleZanShrinkMs), 1) &&
           near(zan::LittleZanShrinkProgress(900), 1));
    static_assert(zan::LittleZanShrinkProgress(90) > 0.6 &&
                  zan::LittleZanShrinkProgress(90) < 0.8);
    for (double ms = 0, last = 0; ms <= zan::kLittleZanShrinkMs; ms += 10) {
      assert(zan::LittleZanShrinkProgress(ms) >= last);
      last = zan::LittleZanShrinkProgress(ms);
    }
  }

  // The link that starts Zan: Little Zan takes the front back from the
  // browser window that opens by itself, and from nothing the person chose.
  using zan::LittleZanFront;
  using zan::LittleZanFrontLost;
  static_assert(LittleZanFrontLost(0, false, true) == LittleZanFront::kReclaim);
  static_assert(LittleZanFrontLost(zan::kLittleZanFrontHoldMs, false, true) ==
                LittleZanFront::kReclaim);
  static_assert(LittleZanFrontLost(zan::kLittleZanFrontHoldMs + 1, false,
                                   true) == LittleZanFront::kRelease);
  static_assert(LittleZanFrontLost(300, true, true) == LittleZanFront::kRelease);
  static_assert(LittleZanFrontLost(300, false, false) ==
                LittleZanFront::kRelease);
  static_assert(LittleZanFrontLost(-1, false, true) == LittleZanFront::kRelease);

  // Invar bar unhandled-key routing: Windows embed passes Win32 VK_* codes and
  // Windows remote passes 1000+char codes; macOS passes NSEvent key codes.
  using zan::LittleZanUnhandledKey;
  using zan::LittleZanUnhandledKeyFor;
  // Windows embed (Win32 VK_*)
  static_assert(LittleZanUnhandledKeyFor(false, 0x4Fu, 2u, false) ==
                LittleZanUnhandledKey::kPromote);
  static_assert(LittleZanUnhandledKeyFor(false, 0x4Fu, 2u, true) ==
                LittleZanUnhandledKey::kPromote);
  static_assert(LittleZanUnhandledKeyFor(false, 0x57u, 2u, false) ==
                LittleZanUnhandledKey::kClose);
  static_assert(LittleZanUnhandledKeyFor(false, 0x57u, 2u, true) ==
                LittleZanUnhandledKey::kClose);
  static_assert(LittleZanUnhandledKeyFor(false, 0xDBu, 2u, false) ==
                LittleZanUnhandledKey::kBack);
  static_assert(LittleZanUnhandledKeyFor(false, 0xDDu, 2u, false) ==
                LittleZanUnhandledKey::kForward);
  static_assert(LittleZanUnhandledKeyFor(false, 0x52u, 2u, false) ==
                LittleZanUnhandledKey::kReload);
  static_assert(LittleZanUnhandledKeyFor(false, 0x52u, 3u, false) ==
                LittleZanUnhandledKey::kReloadBypassCache);
  static_assert(LittleZanUnhandledKeyFor(false, 0x74u, 0u, false) ==
                LittleZanUnhandledKey::kReload);
  static_assert(LittleZanUnhandledKeyFor(false, 0x74u, 2u, false) ==
                LittleZanUnhandledKey::kReloadBypassCache);
  static_assert(LittleZanUnhandledKeyFor(false, 0x1Bu, 0u, false) ==
                LittleZanUnhandledKey::kClose);
  static_assert(LittleZanUnhandledKeyFor(false, 0x1Bu, 0u, false, true) ==
                LittleZanUnhandledKey::kExitFullscreen);
  static_assert(LittleZanUnhandledKeyFor(false, 0x1Bu, 0u, true) ==
                LittleZanUnhandledKey::kNone);
  static_assert(LittleZanUnhandledKeyFor(false, 0x1Bu, 0u, true, true) ==
                LittleZanUnhandledKey::kNone);
  // Windows remote (1000+char / Pion Escape)
  static_assert(LittleZanUnhandledKeyFor(false, 1111u, 2u, false) ==
                LittleZanUnhandledKey::kPromote);
  static_assert(LittleZanUnhandledKeyFor(false, 1119u, 2u, false) ==
                LittleZanUnhandledKey::kClose);
  static_assert(LittleZanUnhandledKeyFor(false, 1091u, 2u, false) ==
                LittleZanUnhandledKey::kBack);
  static_assert(LittleZanUnhandledKeyFor(false, 1093u, 2u, false) ==
                LittleZanUnhandledKey::kForward);
  static_assert(LittleZanUnhandledKeyFor(false, 1114u, 2u, false) ==
                LittleZanUnhandledKey::kReload);
  static_assert(LittleZanUnhandledKeyFor(false, 1114u, 3u, false) ==
                LittleZanUnhandledKey::kReloadBypassCache);
  static_assert(LittleZanUnhandledKeyFor(false, 17u, 0u, false) ==
                LittleZanUnhandledKey::kClose);
  static_assert(LittleZanUnhandledKeyFor(false, 17u, 0u, false, true) ==
                LittleZanUnhandledKey::kExitFullscreen);
  static_assert(LittleZanUnhandledKeyFor(false, 17u, 0u, true) ==
                LittleZanUnhandledKey::kNone);
  // Windows negatives: editing shortcuts, Ctrl+Delete (0x2E==46), AltGr, Win, Shift+F5
  for (uint32_t vk : {0x41u, 0x43u, 0x56u, 0x58u, 0x5Au, 0x59u, 0x2Eu}) {
    assert(LittleZanUnhandledKeyFor(false, vk, 2u, false) ==
           LittleZanUnhandledKey::kNone);
  }
  static_assert(LittleZanUnhandledKeyFor(false, 0x57u, 6u, false) ==
                LittleZanUnhandledKey::kNone);
  static_assert(LittleZanUnhandledKeyFor(false, 0x57u, 8u, false) ==
                LittleZanUnhandledKey::kNone);
  static_assert(LittleZanUnhandledKeyFor(false, 0x57u, 3u, false) ==
                LittleZanUnhandledKey::kNone);
  static_assert(LittleZanUnhandledKeyFor(false, 0x4Fu, 3u, false) ==
                LittleZanUnhandledKey::kNone);
  static_assert(LittleZanUnhandledKeyFor(false, 0x74u, 1u, false) ==
                LittleZanUnhandledKey::kNone);
  static_assert(LittleZanUnhandledKeyFor(false, 0x74u, 3u, false) ==
                LittleZanUnhandledKey::kNone);
  // macOS (NSEvent hardware key codes)
  static_assert(LittleZanUnhandledKeyFor(true, 31u, 8u, false) ==
                LittleZanUnhandledKey::kPromote);
  static_assert(LittleZanUnhandledKeyFor(true, 13u, 8u, false) ==
                LittleZanUnhandledKey::kClose);
  static_assert(LittleZanUnhandledKeyFor(true, 33u, 8u, false) ==
                LittleZanUnhandledKey::kBack);
  static_assert(LittleZanUnhandledKeyFor(true, 30u, 8u, false) ==
                LittleZanUnhandledKey::kForward);
  static_assert(LittleZanUnhandledKeyFor(true, 15u, 8u, false) ==
                LittleZanUnhandledKey::kReload);
  static_assert(LittleZanUnhandledKeyFor(true, 15u, 9u, false) ==
                LittleZanUnhandledKey::kReloadBypassCache);
  static_assert(LittleZanUnhandledKeyFor(true, 53u, 0u, false) ==
                LittleZanUnhandledKey::kClose);
  static_assert(LittleZanUnhandledKeyFor(true, 53u, 0u, false, true) ==
                LittleZanUnhandledKey::kExitFullscreen);
  static_assert(LittleZanUnhandledKeyFor(true, 53u, 0u, true) ==
                LittleZanUnhandledKey::kNone);
  static_assert(LittleZanUnhandledKeyFor(true, 13u, 2u, false) ==
                LittleZanUnhandledKey::kNone);
  static_assert(LittleZanUnhandledKeyFor(true, 0x74u, 0u, false) ==
                LittleZanUnhandledKey::kNone);
  static_assert(LittleZanUnhandledKeyFor(true, 0x74u, 8u, false) ==
                LittleZanUnhandledKey::kNone);
  // Toast top inset tracks bar visibility (bar height when normal, 0 in tab fullscreen).
  static_assert(zan::LittleZanToastTopInsetDip(false) ==
                zan::kLittleZanBarHeight);
  static_assert(zan::LittleZanToastTopInsetDip(true) == 0);
  // New unhandled-key actions: Copy URL, Focus URL, Alt+Left/Right, Zoom in/out/reset.
  // macOS:
  static_assert(LittleZanUnhandledKeyFor(true, 8u, 9u, false) ==
                LittleZanUnhandledKey::kCopyUrl);
  static_assert(LittleZanUnhandledKeyFor(true, 8u, 8u, false) ==
                LittleZanUnhandledKey::kNone);
  static_assert(LittleZanUnhandledKeyFor(true, 37u, 8u, false, false) ==
                LittleZanUnhandledKey::kFocusUrl);
  static_assert(LittleZanUnhandledKeyFor(true, 37u, 8u, false, true) ==
                LittleZanUnhandledKey::kNone);
  static_assert(LittleZanUnhandledKeyFor(true, 24u, 8u, false) ==
                LittleZanUnhandledKey::kZoomIn);
  static_assert(LittleZanUnhandledKeyFor(true, 24u, 9u, false) ==
                LittleZanUnhandledKey::kZoomIn);
  static_assert(LittleZanUnhandledKeyFor(true, 69u, 8u, false) ==
                LittleZanUnhandledKey::kZoomIn);
  static_assert(LittleZanUnhandledKeyFor(true, 69u, 9u, false) ==
                LittleZanUnhandledKey::kNone);
  static_assert(LittleZanUnhandledKeyFor(true, 27u, 8u, false) ==
                LittleZanUnhandledKey::kZoomOut);
  static_assert(LittleZanUnhandledKeyFor(true, 27u, 9u, false) ==
                LittleZanUnhandledKey::kZoomOut);
  static_assert(LittleZanUnhandledKeyFor(true, 78u, 8u, false) ==
                LittleZanUnhandledKey::kZoomOut);
  static_assert(LittleZanUnhandledKeyFor(true, 29u, 8u, false) ==
                LittleZanUnhandledKey::kZoomReset);
  static_assert(LittleZanUnhandledKeyFor(true, 82u, 8u, false) ==
                LittleZanUnhandledKey::kZoomReset);
  static_assert(LittleZanUnhandledKeyFor(true, 29u, 9u, false) ==
                LittleZanUnhandledKey::kNone);
  // macOS Find / Print / Save (Cmd+S & Cmd+Shift+S) / DevTools (Cmd+Opt+I/J).
  static_assert(LittleZanUnhandledKeyFor(true, 3u, 8u, false) ==
                LittleZanUnhandledKey::kFind);
  static_assert(LittleZanUnhandledKeyFor(true, 35u, 8u, false) ==
                LittleZanUnhandledKey::kPrint);
  static_assert(LittleZanUnhandledKeyFor(true, 1u, 8u, false) ==
                LittleZanUnhandledKey::kSavePage);
  static_assert(LittleZanUnhandledKeyFor(true, 1u, 9u, false) ==
                LittleZanUnhandledKey::kSavePage);
  static_assert(LittleZanUnhandledKeyFor(true, 34u, 12u, false) ==
                LittleZanUnhandledKey::kDevTools);
  static_assert(LittleZanUnhandledKeyFor(true, 38u, 12u, false) ==
                LittleZanUnhandledKey::kDevToolsConsole);
  static_assert(LittleZanUnhandledKeyFor(true, 34u, 9u, false) ==
                LittleZanUnhandledKey::kNone);
  static_assert(LittleZanUnhandledKeyFor(true, 38u, 9u, false) ==
                LittleZanUnhandledKey::kNone);
  static_assert(LittleZanUnhandledKeyFor(true, 0x7Bu, 0u, false) ==
                LittleZanUnhandledKey::kNone);
  // Windows embed + remote:
  static_assert(LittleZanUnhandledKeyFor(false, 0x43u, 3u, false) ==
                LittleZanUnhandledKey::kCopyUrl);
  static_assert(LittleZanUnhandledKeyFor(false, 1099u, 3u, false) ==
                LittleZanUnhandledKey::kCopyUrl);
  static_assert(LittleZanUnhandledKeyFor(false, 0x4Cu, 2u, false, false) ==
                LittleZanUnhandledKey::kFocusUrl);
  static_assert(LittleZanUnhandledKeyFor(false, 1108u, 2u, false, false) ==
                LittleZanUnhandledKey::kFocusUrl);
  static_assert(LittleZanUnhandledKeyFor(false, 0x4Cu, 2u, false, true) ==
                LittleZanUnhandledKey::kNone);
  static_assert(LittleZanUnhandledKeyFor(false, 0x44u, 4u, false, false) ==
                LittleZanUnhandledKey::kFocusUrl);
  static_assert(LittleZanUnhandledKeyFor(false, 1100u, 4u, false, false) ==
                LittleZanUnhandledKey::kFocusUrl);
  static_assert(LittleZanUnhandledKeyFor(false, 0x44u, 4u, false, true) ==
                LittleZanUnhandledKey::kNone);
  static_assert(LittleZanUnhandledKeyFor(false, 0x25u, 4u, false) ==
                LittleZanUnhandledKey::kBack);
  static_assert(LittleZanUnhandledKeyFor(false, 0x27u, 4u, false) ==
                LittleZanUnhandledKey::kForward);
  static_assert(LittleZanUnhandledKeyFor(false, 0xBBu, 2u, false) ==
                LittleZanUnhandledKey::kZoomIn);
  static_assert(LittleZanUnhandledKeyFor(false, 0xBBu, 3u, false) ==
                LittleZanUnhandledKey::kZoomIn);
  static_assert(LittleZanUnhandledKeyFor(false, 1061u, 2u, false) ==
                LittleZanUnhandledKey::kZoomIn);
  static_assert(LittleZanUnhandledKeyFor(false, 1043u, 3u, false) ==
                LittleZanUnhandledKey::kZoomIn);
  static_assert(LittleZanUnhandledKeyFor(false, 0x6Bu, 2u, false) ==
                LittleZanUnhandledKey::kZoomIn);
  static_assert(LittleZanUnhandledKeyFor(false, 0xBDu, 2u, false) ==
                LittleZanUnhandledKey::kZoomOut);
  static_assert(LittleZanUnhandledKeyFor(false, 0xBDu, 3u, false) ==
                LittleZanUnhandledKey::kZoomOut);
  static_assert(LittleZanUnhandledKeyFor(false, 1045u, 2u, false) ==
                LittleZanUnhandledKey::kZoomOut);
  static_assert(LittleZanUnhandledKeyFor(false, 1095u, 3u, false) ==
                LittleZanUnhandledKey::kZoomOut);
  static_assert(LittleZanUnhandledKeyFor(false, 0x6Du, 2u, false) ==
                LittleZanUnhandledKey::kZoomOut);
  static_assert(LittleZanUnhandledKeyFor(false, 0x30u, 2u, false) ==
                LittleZanUnhandledKey::kZoomReset);
  static_assert(LittleZanUnhandledKeyFor(false, 0x60u, 2u, false) ==
                LittleZanUnhandledKey::kZoomReset);
  static_assert(LittleZanUnhandledKeyFor(false, 1048u, 2u, false) ==
                LittleZanUnhandledKey::kZoomReset);
  // Windows Find / Print / Save / DevTools (Ctrl+Shift+I/J & F12); rejects Ctrl+Shift+S.
  static_assert(LittleZanUnhandledKeyFor(false, 0x46u, 2u, false) ==
                LittleZanUnhandledKey::kFind);
  static_assert(LittleZanUnhandledKeyFor(false, 1102u, 2u, false) ==
                LittleZanUnhandledKey::kFind);
  static_assert(LittleZanUnhandledKeyFor(false, 0x50u, 2u, false) ==
                LittleZanUnhandledKey::kPrint);
  static_assert(LittleZanUnhandledKeyFor(false, 1112u, 2u, false) ==
                LittleZanUnhandledKey::kPrint);
  static_assert(LittleZanUnhandledKeyFor(false, 0x53u, 2u, false) ==
                LittleZanUnhandledKey::kSavePage);
  static_assert(LittleZanUnhandledKeyFor(false, 1115u, 2u, false) ==
                LittleZanUnhandledKey::kSavePage);
  static_assert(LittleZanUnhandledKeyFor(false, 0x53u, 3u, false) ==
                LittleZanUnhandledKey::kNone);
  static_assert(LittleZanUnhandledKeyFor(false, 1115u, 3u, false) ==
                LittleZanUnhandledKey::kNone);
  static_assert(LittleZanUnhandledKeyFor(false, 0x49u, 3u, false) ==
                LittleZanUnhandledKey::kDevTools);
  static_assert(LittleZanUnhandledKeyFor(false, 1105u, 3u, false) ==
                LittleZanUnhandledKey::kDevTools);
  static_assert(LittleZanUnhandledKeyFor(false, 0x4Au, 3u, false) ==
                LittleZanUnhandledKey::kDevToolsConsole);
  static_assert(LittleZanUnhandledKeyFor(false, 1106u, 3u, false) ==
                LittleZanUnhandledKey::kDevToolsConsole);
  static_assert(LittleZanUnhandledKeyFor(false, 0x7Bu, 0u, false) ==
                LittleZanUnhandledKey::kDevTools);
  static_assert(LittleZanUnhandledKeyFor(false, 0x7Bu, 2u, false) ==
                LittleZanUnhandledKey::kNone);
  static_assert(LittleZanUnhandledKeyFor(false, 0x49u, 6u, false) ==
                LittleZanUnhandledKey::kNone);
  static_assert(LittleZanUnhandledKeyFor(false, 0x4Au, 6u, false) ==
                LittleZanUnhandledKey::kNone);
  // Must not collide with VK_DOWN (40) or VK_DELETE (46).
  static_assert(LittleZanUnhandledKeyFor(false, 40u, 0u, false) ==
                LittleZanUnhandledKey::kNone);
  static_assert(LittleZanUnhandledKeyFor(false, 46u, 0u, false) ==
                LittleZanUnhandledKey::kNone);
  static_assert(LittleZanUnhandledKeyFor(false, 46u, 2u, false) ==
                LittleZanUnhandledKey::kNone);
  static_assert(zan::AllowLittleZanNavigation("http"));
  static_assert(zan::AllowLittleZanNavigation("https"));
  for (auto scheme : {"", "file", "chrome", "data", "javascript", "mailto",
                      "blob", "chrome-extension", "httpsx"}) {
    assert(!zan::AllowLittleZanNavigation(scheme));
  }
  static_assert(!zan::LittleZanOverlayOpen(false, false));
  static_assert(zan::LittleZanOverlayOpen(true, false));
  static_assert(zan::LittleZanOverlayOpen(false, true));
  static_assert(zan::LittleZanOverlayOpen(true, true));

  // Windows: the bar's window buttons. Minimize puts the window away; the
  // middle button maximizes, or restores a maximized window; nothing else acts.
  using zan::LittleZanWindowAct;
  using zan::LittleZanWindowActFor;
  for (bool maximized : {false, true}) {
    assert(LittleZanWindowActFor("minimize", maximized) ==
           LittleZanWindowAct::kMinimize);
    for (auto method : {"", "close", "copyUrl", "maximize", "restore",
                        "togglemaximize", "toggleMaximize "}) {
      assert(LittleZanWindowActFor(method, maximized) ==
             LittleZanWindowAct::kNone);
    }
  }
  static_assert(LittleZanWindowActFor("toggleMaximize", false) ==
                LittleZanWindowAct::kMaximize);
  static_assert(LittleZanWindowActFor("toggleMaximize", true) ==
                LittleZanWindowAct::kRestore);
  // DWM keeps a 1 px top frame and none of the bar's row; the narrowest window
  // holds the three 46 DIP buttons, their edge pads and the capsule.
  static_assert(zan::kLittleZanDwmTopInset == 1);
  static_assert(zan::kLittleZanDwmTopInset < zan::kLittleZanBarHeight);
  static_assert(zan::kLittleZanMinWidth >= 3 * 46 + 2 * 10 + 48);

  // Windows top-edge resize band (5 DIP top, 16 DIP corners) & child HWND
  // WM_NCHITTEST passthrough across 100% / 150% / 200% DPI.
  static_assert(zan::kLittleZanTopResizeDip == 5);
  static_assert(zan::kLittleZanTopResizeCornerDip == 16);
  constexpr int kTop = 12;
  constexpr int kTopLeft = 13;
  constexpr int kTopRight = 14;
  constexpr int kCaption = 2;
  constexpr int kNowhere = 0;

  // 100% (96 DPI): top=5, corner=16, bar=41
  // 150% (144 DPI): top=8, corner=24, bar=62
  // 200% (192 DPI): top=10, corner=32, bar=82
  struct DpiCase {
    int width;
    int bar_px;
    int top_px;
    int corner_px;
  };
  for (const auto& c : {DpiCase{1080, 41, 5, 16}, DpiCase{1620, 62, 8, 24},
                        DpiCase{2160, 82, 10, 32}}) {
    const auto hit = [&](int x, int y, bool max = false, bool fs = false,
                         bool resize = true) {
      return zan::LittleZanWinNonClientHit(x, y, c.width, c.bar_px, c.top_px,
                                           c.corner_px, max, fs, resize, kTop,
                                           kTopLeft, kTopRight, kCaption,
                                           kNowhere);
    };
    // Top resize band y in [0, top_px)
    for (int y : {0, c.top_px - 1}) {
      assert(hit(0, y) == kTopLeft);
      assert(hit(c.corner_px - 1, y) == kTopLeft);
      assert(hit(c.corner_px, y) == kTop);
      assert(hit(c.width / 2, y) == kTop);
      assert(hit(c.width - c.corner_px - 1, y) == kTop);
      assert(hit(c.width - c.corner_px, y) == kTopRight);
      assert(hit(c.width - 1, y) == kTopRight);
      // Out-of-range x still falls back to HTTOP inside top band.
      assert(hit(-1, y) == kTop);
      assert(hit(c.width, y) == kTop);
      // Maximized, fullscreen, or non-resizable falls back to HTCAPTION.
      assert(hit(0, y, /*max=*/true, false, true) == kCaption);
      assert(hit(c.width / 2, y, /*max=*/true, false, true) == kCaption);
      assert(hit(c.width - 1, y, /*max=*/true, false, true) == kCaption);
      assert(hit(c.width / 2, y, false, /*fs=*/true, true) == kCaption);
      assert(hit(c.width / 2, y, false, false, /*resize=*/false) == kCaption);
      // Child passthrough agrees with top resize band.
      assert(zan::LittleZanChildShouldPassTopResizeHitTest(y, c.top_px, false,
                                                           false, true));
      assert(!zan::LittleZanChildShouldPassTopResizeHitTest(y, c.top_px, true,
                                                            false, true));
      assert(!zan::LittleZanChildShouldPassTopResizeHitTest(y, c.top_px, false,
                                                            true, true));
      assert(!zan::LittleZanChildShouldPassTopResizeHitTest(y, c.top_px, false,
                                                            false, false));
    }
    // Caption region y in [top_px, bar_px)
    for (int y : {c.top_px, c.bar_px - 1}) {
      assert(hit(0, y) == kCaption);
      assert(hit(c.width / 2, y) == kCaption);
      assert(hit(c.width - 1, y) == kCaption);
      assert(!zan::LittleZanChildShouldPassTopResizeHitTest(y, c.top_px, false,
                                                            false, true));
    }
    // Outside bar: y = -1 and y = bar_px fall through to HTNOWHERE.
    for (int y : {-1, c.bar_px, c.bar_px + 50}) {
      assert(hit(c.width / 2, y) == kNowhere);
      assert(hit(c.width / 2, y, true, false, true) == kNowhere);
      assert(!zan::LittleZanChildShouldPassTopResizeHitTest(y, c.top_px, false,
                                                            false, true));
    }
  }
  // Edge cases: corner_px < top_resize_px clamps to top_resize_px;
  // top_resize_px <= 0 disables top resize; width <= 0 avoids corner hits.
  static_assert(zan::LittleZanWinNonClientHit(9, 0, 500, 41, 10, 4, false,
                                              false, true, kTop, kTopLeft,
                                              kTopRight, kCaption,
                                              kNowhere) == kTopLeft);
  static_assert(zan::LittleZanWinNonClientHit(10, 0, 500, 41, 10, 4, false,
                                              false, true, kTop, kTopLeft,
                                              kTopRight, kCaption,
                                              kNowhere) == kTop);
  static_assert(zan::LittleZanWinNonClientHit(490, 0, 500, 41, 10, 4, false,
                                              false, true, kTop, kTopLeft,
                                              kTopRight, kCaption,
                                              kNowhere) == kTopRight);
  static_assert(zan::LittleZanWinNonClientHit(100, 0, 500, 41, 0, 16, false,
                                              false, true, kTop, kTopLeft,
                                              kTopRight, kCaption,
                                              kNowhere) == kCaption);
  static_assert(zan::LittleZanWinNonClientHit(0, 0, 0, 41, 5, 16, false, false,
                                              true, kTop, kTopLeft, kTopRight,
                                              kCaption, kNowhere) == kTop);
  static_assert(!zan::LittleZanChildShouldPassTopResizeHitTest(0, 0, false,
                                                               false, true));
  static_assert(!zan::LittleZanChildShouldPassTopResizeHitTest(-1, 5, false,
                                                               false, true));

  std::cout << "Little Zan routing, menu and profile isolation passed\n";
}
