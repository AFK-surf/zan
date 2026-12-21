#include <cassert>
#include <cstdio>
#include <string>

#include "chrome/browser/ui/zan/zan_essentials_policy.h"

int main() {
  using namespace zan;

  // 1. Capacity and ID validation.
  static_assert(kMaxEssentialsPerProfile == 12);
  assert(!IsValidEssentialId(""));
  assert(IsValidEssentialId("fav-1"));
  assert(IsValidEssentialId("0123456789abcdef0123456789abcdef"));
  assert(!IsValidEssentialId(std::string(kMaxEssentialIdBytes + 1, 'a')));
  assert(!IsValidEssentialId("bad\nid"));
  assert(!IsValidEssentialId("bad\x1fid"));
  assert(!IsValidEssentialId("bad\x7fid"));

  // 2. URL scheme allowlist (strict http:// and https:// only).
  assert(NormalizeEssentialUrl("").empty());
  assert(NormalizeEssentialUrl("   ").empty());
  assert(NormalizeEssentialUrl("javascript:alert(1)").empty());
  assert(NormalizeEssentialUrl("JAVASCRIPT:alert(1)").empty());
  assert(NormalizeEssentialUrl("data:text/html,<h1>x</h1>").empty());
  assert(NormalizeEssentialUrl("file:///etc/passwd").empty());
  assert(NormalizeEssentialUrl("chrome://crash").empty());
  assert(NormalizeEssentialUrl("chrome://newtab/").empty());
  assert(NormalizeEssentialUrl("about:blank").empty());
  assert(NormalizeEssentialUrl("  https://mail.example.com/inbox  ") ==
         "https://mail.example.com/inbox");
  assert(NormalizeEssentialUrl("HTTP://docs.example.com/") ==
         "HTTP://docs.example.com/");

  // 3. Click decision matrix.
  assert(DecideEssentialClickAction(true, false, "https://a.test/") ==
         EssentialTabAction::kActivateBoundTab);
  assert(DecideEssentialClickAction(true, true, "https://a.test/") ==
         EssentialTabAction::kWakeAndActivateBoundTab);
  assert(DecideEssentialClickAction(false, false, "https://a.test/") ==
         EssentialTabAction::kCreatePinnedTabAndBind);
  assert(DecideEssentialClickAction(false, false, "http://a.test/x") ==
         EssentialTabAction::kCreatePinnedTabAndBind);
  assert(DecideEssentialClickAction(false, false, "javascript:alert(1)") ==
         EssentialTabAction::kIgnoreInvalid);
  assert(DecideEssentialClickAction(false, false, "data:text/plain,hi") ==
         EssentialTabAction::kIgnoreInvalid);
  assert(DecideEssentialClickAction(false, false, "file:///etc/passwd") ==
         EssentialTabAction::kIgnoreInvalid);
  assert(DecideEssentialClickAction(false, false, "chrome://crash") ==
         EssentialTabAction::kIgnoreInvalid);
  assert(DecideEssentialClickAction(false, false, "") ==
         EssentialTabAction::kIgnoreInvalid);

  // 4. Space-list hiding invariant.
  assert(ShouldHideTabFromSpaceLists(true));
  assert(!ShouldHideTabFromSpaceLists(false));

  // 5. Close decision matrix (reuses #422 unload-switch; never deletes tile).
  assert(DecideEssentialCloseAction(true, true, false,
                                    PinnedCloseTrigger::kShortcut) ==
         PinnedTabCloseAction::kUnloadAndSwitch);
  assert(DecideEssentialCloseAction(true, true, true,
                                    PinnedCloseTrigger::kShortcut) ==
         PinnedTabCloseAction::kSwitchOrNoop);
  // Even if unpinned transiently, an essential-bound tab still unloads on Cmd+W.
  assert(DecideEssentialCloseAction(true, false, false,
                                    PinnedCloseTrigger::kShortcut) ==
         PinnedTabCloseAction::kUnloadAndSwitch);
  assert(DecideEssentialCloseAction(true, true, false,
                                    PinnedCloseTrigger::kSidebarRowClose) ==
         PinnedTabCloseAction::kUnloadAndSwitch);
  assert(DecideEssentialCloseAction(false, false, false,
                                    PinnedCloseTrigger::kShortcut) ==
         PinnedTabCloseAction::kCloseTab);

  assert(DecideEssentialCloseAction(true, true, true,
                                    PinnedCloseTrigger::kSidebarRowClose) ==
         PinnedTabCloseAction::kSwitchOrNoop);
  assert(DecideEssentialCloseAction(false, true, false,
                                    PinnedCloseTrigger::kSidebarRowClose) ==
         PinnedTabCloseAction::kCloseTab);

  // 6. Reset Essential execution guard.
  assert(!ShouldExecuteResetEssential("https://a.test/", false, "", false));
  assert(!ShouldExecuteResetEssential("javascript:alert(1)", true,
                                      "https://b.test/", false));
  assert(!ShouldExecuteResetEssential("https://a.test/", true,
                                      "https://a.test/", false));
  assert(ShouldExecuteResetEssential("https://a.test/", true,
                                     "https://a.test/thread/9", false));
  assert(ShouldExecuteResetEssential("https://a.test/", true,
                                     "https://a.test/", true));

  std::puts("ESSENTIALS_POLICY_TEST_OK");
  return 0;
}
