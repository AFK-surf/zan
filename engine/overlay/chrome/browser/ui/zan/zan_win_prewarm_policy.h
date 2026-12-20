#ifndef CHROME_BROWSER_UI_ZAN_ZAN_WIN_PREWARM_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_WIN_PREWARM_POLICY_H_

#include <cstdint>

namespace zan {

inline constexpr int32_t kWinWarmStatusIdle = 0;
inline constexpr int32_t kWinWarmStatusRunning = 1;
inline constexpr int32_t kWinWarmStatusReady = 2;
inline constexpr int32_t kWinWarmStatusConsumed = 3;
inline constexpr int32_t kWinWarmStatusShutdown = 4;
inline constexpr int32_t kWinWarmStatusFailed = 5;

struct WinPrewarmLaunchFlags {
  bool is_browser = false;
  bool disable_zan_shell = false;
  bool headless = false;
  bool uninstall = false;
  bool version = false;
  bool dump_dom = false;
  bool screenshot = false;
  bool print_to_pdf = false;
  bool diagnostics = false;
  bool pack_extension = false;
  bool silent_launch = false;
  bool no_startup_window = false;
};

constexpr bool ShouldStartWinInvarPrewarm(WinPrewarmLaunchFlags flags) {
  return flags.is_browser && !flags.disable_zan_shell && !flags.headless &&
         !flags.uninstall && !flags.version && !flags.dump_dom &&
         !flags.screenshot && !flags.print_to_pdf && !flags.diagnostics &&
         !flags.pack_extension && !flags.silent_launch &&
         !flags.no_startup_window;
}

enum class WinDeferredInitDecision {
  kInitNow,
  kDeferUntilPrewarmReady,
};

// Defers initial Windows ZanShellView sidebar initialization only while the
// loader-owned background prewarm is still in flight (including the brief
// LoadLibraryW window before the DLL exports are visible, and while Invar
// reports Idle/Running). Once prewarm finishes (Ready/Failed/Shutdown), or
// when no prewarm is in flight, init runs synchronously with zero latency.
constexpr WinDeferredInitDecision DecideWinDeferredSidebarInit(
    bool loader_attempted_or_loaded,
    bool prewarm_in_flight,
    bool has_warm_status_api,
    int32_t warm_status) {
  if (loader_attempted_or_loaded || !prewarm_in_flight) {
    return WinDeferredInitDecision::kInitNow;
  }
  if (!has_warm_status_api) {
    return WinDeferredInitDecision::kDeferUntilPrewarmReady;
  }
  return (warm_status == kWinWarmStatusIdle ||
          warm_status == kWinWarmStatusRunning)
             ? WinDeferredInitDecision::kDeferUntilPrewarmReady
             : WinDeferredInitDecision::kInitNow;
}

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_WIN_PREWARM_POLICY_H_
