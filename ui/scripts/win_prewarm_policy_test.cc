#include <cassert>

#include "chrome/browser/ui/zan/zan_win_prewarm_policy.h"

int main() {
  using zan::DecideWinDeferredSidebarInit;
  using zan::ShouldStartWinInvarPrewarm;
  using zan::WinDeferredInitDecision;
  using zan::WinPrewarmLaunchFlags;

  WinPrewarmLaunchFlags base;
  base.is_browser = true;
  assert(ShouldStartWinInvarPrewarm(base));

  {
    auto f = base;
    f.is_browser = false;
    assert(!ShouldStartWinInvarPrewarm(f));
  }
  {
    auto f = base;
    f.disable_zan_shell = true;
    assert(!ShouldStartWinInvarPrewarm(f));
  }
  {
    auto f = base;
    f.headless = true;
    assert(!ShouldStartWinInvarPrewarm(f));
  }
  {
    auto f = base;
    f.uninstall = true;
    assert(!ShouldStartWinInvarPrewarm(f));
  }
  {
    auto f = base;
    f.version = true;
    assert(!ShouldStartWinInvarPrewarm(f));
  }
  {
    auto f = base;
    f.dump_dom = true;
    assert(!ShouldStartWinInvarPrewarm(f));
  }
  {
    auto f = base;
    f.screenshot = true;
    assert(!ShouldStartWinInvarPrewarm(f));
  }
  {
    auto f = base;
    f.print_to_pdf = true;
    assert(!ShouldStartWinInvarPrewarm(f));
  }
  {
    auto f = base;
    f.diagnostics = true;
    assert(!ShouldStartWinInvarPrewarm(f));
  }
  {
    auto f = base;
    f.pack_extension = true;
    assert(!ShouldStartWinInvarPrewarm(f));
  }
  {
    auto f = base;
    f.silent_launch = true;
    assert(!ShouldStartWinInvarPrewarm(f));
  }
  {
    auto f = base;
    f.no_startup_window = true;
    assert(!ShouldStartWinInvarPrewarm(f));
  }

  // Defer while the loader-owned prewarm is in flight: both during the brief
  // LoadLibraryW window (before status API is resolved) and while Invar reports
  // Idle or Running.
  assert(DecideWinDeferredSidebarInit(false, true, false,
                                      zan::kWinWarmStatusIdle) ==
         WinDeferredInitDecision::kDeferUntilPrewarmReady);
  assert(DecideWinDeferredSidebarInit(false, true, true,
                                      zan::kWinWarmStatusIdle) ==
         WinDeferredInitDecision::kDeferUntilPrewarmReady);
  assert(DecideWinDeferredSidebarInit(false, true, true,
                                      zan::kWinWarmStatusRunning) ==
         WinDeferredInitDecision::kDeferUntilPrewarmReady);

  // Ready, consumed, shutdown, failed, already loaded, or no prewarm in flight
  // must all initialize synchronously with zero extra latency.
  assert(DecideWinDeferredSidebarInit(false, true, true,
                                      zan::kWinWarmStatusReady) ==
         WinDeferredInitDecision::kInitNow);
  assert(DecideWinDeferredSidebarInit(false, true, true,
                                      zan::kWinWarmStatusConsumed) ==
         WinDeferredInitDecision::kInitNow);
  assert(DecideWinDeferredSidebarInit(false, true, true,
                                      zan::kWinWarmStatusShutdown) ==
         WinDeferredInitDecision::kInitNow);
  assert(DecideWinDeferredSidebarInit(false, true, true,
                                      zan::kWinWarmStatusFailed) ==
         WinDeferredInitDecision::kInitNow);
  assert(DecideWinDeferredSidebarInit(true, true, true,
                                      zan::kWinWarmStatusRunning) ==
         WinDeferredInitDecision::kInitNow);
  assert(DecideWinDeferredSidebarInit(false, false, true,
                                      zan::kWinWarmStatusRunning) ==
         WinDeferredInitDecision::kInitNow);
  assert(DecideWinDeferredSidebarInit(false, false, false,
                                      zan::kWinWarmStatusIdle) ==
         WinDeferredInitDecision::kInitNow);
  return 0;
}
