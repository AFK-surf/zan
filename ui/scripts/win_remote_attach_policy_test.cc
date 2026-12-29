// Copyright 2026 The Zan Authors. All rights reserved.
// Standalone C++20 unit test for Windows Remote sidebar clear_bg upgrade policy.
// Auto-discovered by verify-native-ui.sh (--offline-only) and run_win_tests.py.
#include <cassert>
#include <iostream>

#include "../native/zan_remote_win_attach_policy.h"

namespace {

int g_checks = 0;

void Check(bool cond, const char* expr, int line) {
  ++g_checks;
  if (!cond) {
    std::cerr << "FAIL win_remote_attach_policy_test.cc:" << line << ": " << expr << '\n';
    assert(cond);
  }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

}  // namespace

int main() {
  // 1. Legacy host sidebar attach (clear=0) upgrades to transparent clear_bg=1
  //    and enables backdrop rects for shadowRoom / unpin-collapse composition.
  {
    const int eff = zan::ResolveWinRemoteEffectiveClearBg("sidebar", 0);
    const int flag = zan::NormalizeWinRemoteClearBgFlag(eff);
    CHECK(eff == 1);
    CHECK(flag == 1);
    CHECK(zan::WinRemoteAllowsBackdropRect(flag, 250.0, 720.0));
  }

  // 2. Explicit sidebar clear=1 stays 1; clear=2 also upgrades to 1.
  {
    CHECK(zan::ResolveWinRemoteEffectiveClearBg("sidebar", 1) == 1);
    CHECK(zan::NormalizeWinRemoteClearBgFlag(
              zan::ResolveWinRemoteEffectiveClearBg("sidebar", 1)) == 1);
    CHECK(zan::ResolveWinRemoteEffectiveClearBg("sidebar", 2) == 1);
    CHECK(zan::NormalizeWinRemoteClearBgFlag(
              zan::ResolveWinRemoteEffectiveClearBg("sidebar", 2)) == 1);
  }

  // 3. Non-sidebar kinds with clear=0 preserve clear_bg=0 and block non-empty
  //    backdrop rects (while still permitting zero-rect clears).
  for (const char* kind : {"overlay", "ntp", "toast", "context_menu",
                           "top_toolbar", "split_header", "little_zan"}) {
    const int eff0 = zan::ResolveWinRemoteEffectiveClearBg(kind, 0);
    const int flag0 = zan::NormalizeWinRemoteClearBgFlag(eff0);
    CHECK(eff0 == 0);
    CHECK(flag0 == 0);
    CHECK(!zan::WinRemoteAllowsBackdropRect(flag0, 320.0, 200.0));
    CHECK(zan::WinRemoteAllowsBackdropRect(flag0, 0.0, 0.0));

    // Non-sidebar kinds requesting clear=1 remain transparent and allow backdrop rects.
    const int eff1 = zan::ResolveWinRemoteEffectiveClearBg(kind, 1);
    const int flag1 = zan::NormalizeWinRemoteClearBgFlag(eff1);
    CHECK(eff1 == 1);
    CHECK(flag1 == 1);
    CHECK(zan::WinRemoteAllowsBackdropRect(flag1, 196.0, 140.0));
  }

  // 4. Prefix/suffix lookalikes are NOT treated as "sidebar".
  CHECK(zan::ResolveWinRemoteEffectiveClearBg("sideba", 0) == 0);
  CHECK(zan::ResolveWinRemoteEffectiveClearBg("sidebar2", 0) == 0);
  CHECK(zan::ResolveWinRemoteEffectiveClearBg("", 0) == 0);

  std::cout << "win_remote_attach_policy_test: OK (" << g_checks << " checks passed)\n";
  return 0;
}
