#!/usr/bin/env python3
"""Contract and C++20 runtime tests for ADR-012 Phase B2b-2 Windows remote input/surface/packaging."""

from __future__ import annotations

import pathlib
import unittest

from cpp_host_harness import compile_and_run

ROOT = pathlib.Path(__file__).resolve().parents[2]
ZAN = ROOT / "engine/overlay/chrome/browser/ui/zan"
INPUT_VIEW_CC = (ZAN / "zan_remote_input_view_win.cc").read_text(encoding="utf-8")
SURFACE_WIN_H = (ZAN / "zan_remote_surface_win.h").read_text(encoding="utf-8")
SWITCHES_CC = (ZAN / "zan_switches.cc").read_text(encoding="utf-8")
BUILD_GN = (ZAN / "BUILD.gn").read_text(encoding="utf-8")
PACKAGE_WIN = (ROOT / "scripts/release/package-win.mjs").read_text(encoding="utf-8")
REMOTE_WIN_DLL_CPP = (ROOT / "ui/native/zan_remote_win.cpp").read_text(encoding="utf-8")

CPP_TEST = r"""
#include <cassert>
#include <cstdint>

namespace base {
class RepeatingClosure {};
template <class T>
class RepeatingCallback {};
}  // namespace base

#include "chrome/browser/ui/zan/zan_remote_win_api.h"
#include "chrome/browser/ui/zan/zan_remote_receipt.h"
#include "chrome/browser/ui/zan/zan_remote_win_policy.h"

inline constexpr uintptr_t kMask = uintptr_t{0x5A414E52u} << 32;
inline void* MakeHandle(int32_t sid) {
  return sid > 0 ? reinterpret_cast<void*>(kMask | static_cast<uintptr_t>(static_cast<uint32_t>(sid))) : nullptr;
}
inline bool IsHandle(const void* h) {
  const uintptr_t bits = reinterpret_cast<uintptr_t>(h);
  return (bits & (uintptr_t{0xFFFFFFFFu} << 32)) == kMask && (bits & 0xFFFFFFFFu) != 0u;
}
inline int32_t SidFromHandle(const void* h) {
  return IsHandle(h) ? static_cast<int32_t>(reinterpret_cast<uintptr_t>(h) & 0xFFFFFFFFu) : 0;
}

static int g_order[4] = {};
static int g_order_n = 0;

static uint64_t FakePresented(ZanRemoteLease) {
  g_order[g_order_n++] = 1;
  return 42;
}
static void FakeRetire(ZanRemoteLease, int) {
  g_order[g_order_n++] = 2;
}

int main() {
  assert(MakeHandle(0) == nullptr);
  assert(MakeHandle(-5) == nullptr);
  assert(!IsHandle(nullptr));
  assert(!IsHandle(reinterpret_cast<void*>(uintptr_t{0x00120340u})));
  for (int32_t sid = 1; sid <= 64; ++sid) {
    void* h = MakeHandle(sid);
    assert(h != nullptr && IsHandle(h) && SidFromHandle(h) == sid);
  }

  ZanRemoteWinApi api = {};
  api.struct_size = sizeof(ZanRemoteWinApi);
  api.presented = FakePresented;
  api.retire = FakeRetire;
  zan::RemoteReceipt receipt;
  ZanRemoteLease lease{1, 1, 7, 3, 0};
  receipt.Begin(lease);
  assert(receipt.DeferRelease(lease));
  uint64_t ticket = 42;
  receipt.Finish(api, true, ticket);
  assert(ticket == 0 && g_order_n == 2 && g_order[0] == 1 && g_order[1] == 2);

  ZanRemoteWinInputCallbacks cb = {};
  cb.struct_size = sizeof(cb);
  cb.abi_version = ZAN_REMOTE_WIN_INPUT_ABI_V1;
  assert(cb.struct_size >= 64);

  zan::WinRemoteWinPolicy policy;
  zan::WinRemoteEnvConfig env{};
  env.gpu_compositing_available = true;
  env.dlls_available = true;
  assert(policy.EvaluateStart(env, {0x1234, 0}).action == zan::WinRemoteAction::kFallbackToLegacy);

  zan::WinRemoteWinPolicy policy2;
  env.explicit_enable = true;
  assert(policy2.EvaluateStart(env, {0x1234, 0}).action == zan::WinRemoteAction::kUseRemote);
  assert(policy2.OnAdapterLuid({0x5678, 0}).action == zan::WinRemoteAction::kRebuildRemote);
  return 0;
}
"""


class WinRemoteInputContract(unittest.TestCase):
    def test_input_surface_abi_and_packaging_contracts(self):
        for sym in ("input_capture_lost", "input_pointer", "input_wheel", "input_key", "input_text_utf16", "hit_test"):
            self.assertIn(sym, INPUT_VIEW_CC)
        self.assertIn("RailPresentationWin", SURFACE_WIN_H)
        self.assertIn("SurfaceWin", SURFACE_WIN_H)
        self.assertIn("kZanWinRemoteGpuSwitch", SWITCHES_CC)
        self.assertIn("kDisableZanWinRemoteGpuSwitch", SWITCHES_CC)
        self.assertIn("GetRemoteLibraryPath", SWITCHES_CC)
        self.assertIn("GetGpuReplayLibraryPath", SWITCHES_CC)
        self.assertIn("win_set_input_callbacks", REMOTE_WIN_DLL_CPP)
        self.assertIn("iv_remote_input_capture_lost", REMOTE_WIN_DLL_CPP)
        zan_target = BUILD_GN.split('source_set("zan")', 1)[1]
        win_gn = zan_target.split("} else if (is_win) {", 1)[1].split("} else {", 1)[0]
        for f in ("zan_remote_input_view_win.cc", "zan_remote_input_view_win.h", "zan_remote_surface_win.h", "zan_remote_win_api.h"):
            self.assertIn(f, win_gn)
        self.assertIn("zan_remote.dll", PACKAGE_WIN)
        self.assertIn("zan_invar_gpu.dll", PACKAGE_WIN)
        self.assertLess(PACKAGE_WIN.index("zan_remote.dll"), PACKAGE_WIN.index("signer.signTree"))
        self.assertLess(PACKAGE_WIN.index("zan_invar_gpu.dll"), PACKAGE_WIN.index("signer.signTree"))

    def test_cpp20_handle_receipt_and_policy_runtime(self):
        compile_and_run(CPP_TEST, "win_remote_input_runtime", include_overlay=True)


if __name__ == "__main__":
    unittest.main()
