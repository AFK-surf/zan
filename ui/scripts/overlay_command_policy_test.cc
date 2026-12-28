#include <cassert>

#include "chrome/browser/ui/zan/zan_overlay_command_policy.h"

int main() {
  constexpr int kIdcReload = 33002;
  constexpr int kIdcCloseTab = 34015;
  constexpr int kIdcPrint = 35003;
  constexpr int kIdcFocusSearch = 39002;

  // Non-reserved menu shortcuts that open/retarget Zan overlay bypass AppKit's
  // NSMenu repeat-invocation throttle (~100-180ms synchronous usleep) inside
  // ChromeCommandDispatcherDelegate::postPerformKeyEquivalent:.
  static_assert(zan::ShouldBypassMainMenuThrottleInPostKeyEquivalent(
      zan::kZanIdcFocusLocation));
  static_assert(zan::ShouldBypassMainMenuThrottleInPostKeyEquivalent(
      zan::kZanIdcFocusToolbar));
  static_assert(zan::ShouldBypassMainMenuThrottleInPostKeyEquivalent(
      zan::kZanIdcOptions));
  static_assert(zan::ShouldBypassMainMenuThrottleInPostKeyEquivalent(
      zan::kZanIdcTabSearch));

  // Reserved shortcuts (e.g. Cmd+T) already bypass NSMenu in
  // prePerformKeyEquivalent:, and non-overlay commands must keep standard
  // AppKit main-menu dispatch.
  static_assert(!zan::ShouldBypassMainMenuThrottleInPostKeyEquivalent(
      zan::kZanIdcNewTab));
  static_assert(!zan::ShouldBypassMainMenuThrottleInPostKeyEquivalent(
      zan::kZanIdcFind));
  static_assert(!zan::ShouldBypassMainMenuThrottleInPostKeyEquivalent(
      zan::kZanIdcFindNext));
  static_assert(!zan::ShouldBypassMainMenuThrottleInPostKeyEquivalent(
      zan::kZanIdcFindPrevious));
  static_assert(!zan::ShouldBypassMainMenuThrottleInPostKeyEquivalent(
      kIdcFocusSearch));
  static_assert(!zan::ShouldBypassMainMenuThrottleInPostKeyEquivalent(
      kIdcCloseTab));
  static_assert(!zan::ShouldBypassMainMenuThrottleInPostKeyEquivalent(
      kIdcReload));
  static_assert(!zan::ShouldBypassMainMenuThrottleInPostKeyEquivalent(
      kIdcPrint));
  static_assert(!zan::ShouldBypassMainMenuThrottleInPostKeyEquivalent(0));
  static_assert(!zan::ShouldBypassMainMenuThrottleInPostKeyEquivalent(-1));

  // Policy unit checks: default-dismiss everything except overlay-retargeting commands.
  static_assert(zan::ShouldDismissOverlayBeforeBrowserCommand(zan::kZanIdcFind));
  static_assert(zan::ShouldDismissOverlayBeforeBrowserCommand(zan::kZanIdcFindNext));
  static_assert(zan::ShouldDismissOverlayBeforeBrowserCommand(zan::kZanIdcFindPrevious));
  static_assert(zan::ShouldDismissOverlayBeforeBrowserCommand(kIdcCloseTab));
  static_assert(zan::ShouldDismissOverlayBeforeBrowserCommand(kIdcReload));
  static_assert(zan::ShouldDismissOverlayBeforeBrowserCommand(kIdcPrint));
  static_assert(zan::ShouldDismissOverlayBeforeBrowserCommand(kIdcFocusSearch));
  static_assert(zan::ShouldDismissOverlayBeforeBrowserCommand(0));
  static_assert(!zan::ShouldDismissOverlayBeforeBrowserCommand(zan::kZanIdcNewTab));
  static_assert(!zan::ShouldDismissOverlayBeforeBrowserCommand(zan::kZanIdcFocusToolbar));
  static_assert(!zan::ShouldDismissOverlayBeforeBrowserCommand(zan::kZanIdcFocusLocation));
  static_assert(!zan::ShouldDismissOverlayBeforeBrowserCommand(zan::kZanIdcOptions));
  static_assert(!zan::ShouldDismissOverlayBeforeBrowserCommand(zan::kZanIdcTabSearch));

  // Runtime checks for coverage under ASan/UBSan.
  assert(zan::ShouldBypassMainMenuThrottleInPostKeyEquivalent(
      zan::kZanIdcFocusLocation));
  assert(!zan::ShouldBypassMainMenuThrottleInPostKeyEquivalent(kIdcReload));
  assert(zan::ShouldDismissOverlayBeforeBrowserCommand(zan::kZanIdcFind));
  assert(!zan::ShouldDismissOverlayBeforeBrowserCommand(zan::kZanIdcFocusLocation));
  return 0;
}
