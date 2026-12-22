#!/usr/bin/env python3
"""Contract and C++20 tests for ADR-012 Phase B2b-2 Windows Browser-process remote host."""

from __future__ import annotations

import pathlib
import re
import unittest

from cpp_host_harness import compile_and_run

ROOT = pathlib.Path(__file__).resolve().parents[2]
ZAN = ROOT / "engine/overlay/chrome/browser/ui/zan"
REMOTE_WIN_H = (ZAN / "zan_remote_gpu_win.h").read_text(encoding="utf-8")
REMOTE_WIN_CC = (ZAN / "zan_remote_gpu_win.cc").read_text(encoding="utf-8")
INPUT_VIEW_CC = (ZAN / "zan_remote_input_view_win.cc").read_text(encoding="utf-8")
VIEW_WIN_CC = (ZAN / "zan_invar_view_win.cc").read_text(encoding="utf-8")
SHELL_VIEW_CC = (ZAN / "zan_shell_view.cc").read_text(encoding="utf-8")
TAB_META_CC = (ZAN / "zan_tab_meta.cc").read_text(encoding="utf-8")
LOADER_H = (ZAN / "zan_invar_loader.h").read_text(encoding="utf-8")
LOADER_CC = (ZAN / "zan_invar_loader.cc").read_text(encoding="utf-8")
SWITCHES_CC = (ZAN / "zan_switches.cc").read_text(encoding="utf-8")
BUILD_GN = (ZAN / "BUILD.gn").read_text(encoding="utf-8")
PACKAGE_WIN = (ROOT / "scripts/release/package-win.mjs").read_text(encoding="utf-8")
REMOTE_WIN_DLL_CPP = (ROOT / "ui/native/zan_remote_win.cpp").read_text(encoding="utf-8")

NINE_WIDGETS = [
    "zan_drag_card_widget.cc",
    "zan_empty_ntp_controller.cc",
    "zan_invar_sidebar.cc",
    "zan_invar_split_header.cc",
    "zan_invar_top_toolbar.cc",
    "zan_little_zan.cc",
    "zan_overlay_widget.cc",
    "zan_peek_rail_widget.cc",
    "zan_toast_widget.cc",
]

CPP_TEST = r"""
#include <cassert>
#include <cstdint>
#include <cstring>

namespace base {
class RepeatingClosure {};
template <class T>
class RepeatingCallback {};
}  // namespace base

#include "chrome/browser/ui/zan/zan_remote_win_api.h"
#include "chrome/browser/ui/zan/zan_remote_receipt.h"
#include "chrome/browser/ui/zan/zan_remote_win_policy.h"

// Inline-test tagged handle helpers matching zan_remote_gpu_win.h without pulling base headers.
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

static int g_presented_calls = 0;
static int g_retire_calls = 0;
static uint64_t g_order[4] = {};
static int g_order_n = 0;

static uint64_t FakePresented(ZanRemoteLease) {
  ++g_presented_calls;
  g_order[g_order_n++] = 1;
  return 42;
}
static void FakeRetire(ZanRemoteLease, int) {
  ++g_retire_calls;
  g_order[g_order_n++] = 2;
}

int main() {
  // 1. Tagged opaque native handle never collides with Win32 HWNDs or nullptr.
  assert(MakeHandle(0) == nullptr);
  assert(MakeHandle(-5) == nullptr);
  assert(!IsHandle(nullptr));
  assert(!IsHandle(reinterpret_cast<void*>(uintptr_t{0x00120340u})));
  assert(!IsHandle(reinterpret_cast<void*>(kMask)));
  for (int32_t sid = 1; sid <= 64; ++sid) {
    void* h = MakeHandle(sid);
    assert(h != nullptr && IsHandle(h) && SidFromHandle(h) == sid);
  }

  // 2. RemoteReceipt::Finish works with ZanRemoteWinApi and orders presented() before retire().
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
  assert(ticket == 0);
  assert(g_presented_calls == 1 && g_retire_calls == 1);
  assert(g_order_n == 2 && g_order[0] == 1 && g_order[1] == 2);

  // 3. ZanRemoteWinInputCallbacks ABI v1 struct has all windowless output hooks.
  ZanRemoteWinInputCallbacks cb = {};
  cb.struct_size = sizeof(cb);
  cb.abi_version = ZAN_REMOTE_WIN_INPUT_ABI_V1;
  assert(cb.struct_size >= 64);

  // 4. WinRemoteWinPolicy default_enabled=false requires explicit_enable and valid LUID.
  zan::WinRemoteWinPolicy policy;
  zan::WinRemoteEnvConfig env{};
  env.gpu_compositing_available = true;
  env.dlls_available = true;
  auto d0 = policy.EvaluateStart(env, {0x1234, 0});
  assert(d0.action == zan::WinRemoteAction::kFallbackToLegacy);

  zan::WinRemoteWinPolicy policy2;
  env.explicit_enable = true;
  auto d1 = policy2.EvaluateStart(env, {0x1234, 0});
  assert(d1.action == zan::WinRemoteAction::kUseRemote && d1.epoch == 1);
  auto d2 = policy2.OnAdapterLuid({0x5678, 0});
  assert(d2.action == zan::WinRemoteAction::kRebuildRemote && d2.epoch == 2);
  return 0;
}
"""


class WinRemoteHostContract(unittest.TestCase):
    def test_remote_host_win_invariants(self):
        self.assertIn("WinRemoteWinPolicy", REMOTE_WIN_CC)
        self.assertIn("EvaluateStart(", REMOTE_WIN_CC)
        self.assertIn("OnAdapterLuid(", REMOTE_WIN_CC)
        self.assertIn("OnDeviceLost(", REMOTE_WIN_CC)
        self.assertIn("OnPresentSuccess(", REMOTE_WIN_CC)
        self.assertIn("BelongsToCurrentThread()", REMOTE_WIN_CC)
        self.assertIn("set_input_callbacks", REMOTE_WIN_CC)
        self.assertIn("input_capture_lost", INPUT_VIEW_CC)
        self.assertIn("input_pointer", INPUT_VIEW_CC)
        self.assertIn("input_wheel", INPUT_VIEW_CC)
        self.assertIn("input_key", INPUT_VIEW_CC)
        self.assertIn("input_text_utf16", INPUT_VIEW_CC)
        self.assertIn("hit_test", INPUT_VIEW_CC)
        create_buf_code = "\n".join(
            l for l in REMOTE_WIN_CC.split("bool CreateBuffer(", 1)[1].split("return true;", 1)[0].splitlines()
            if not l.lstrip().startswith("//")
        )
        self.assertIn("SHARED_IMAGE_USAGE_DISPLAY_READ", create_buf_code)
        self.assertIn("SHARED_IMAGE_USAGE_WEBGPU_WRITE", create_buf_code)
        self.assertNotIn("SHARED_IMAGE_USAGE_SCANOUT", create_buf_code)
        self.assertIn("kZanWinRemoteGpuSwitch", SWITCHES_CC)
        self.assertIn("kDisableZanWinRemoteGpuSwitch", SWITCHES_CC)
        self.assertIn("GetRemoteLibraryPath", SWITCHES_CC)
        self.assertIn("GetGpuReplayLibraryPath", SWITCHES_CC)
        self.assertIn("IsWinRemoteGpuExplicitlyEnabled()", LOADER_CC)
        self.assertIn("BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)", LOADER_H)
        self.assertIn("win_set_input_callbacks", REMOTE_WIN_DLL_CPP)
        self.assertIn("iv_remote_input_capture_lost", REMOTE_WIN_DLL_CPP)

    def test_view_win_guards_all_hwnd_entries(self):
        for fn in (
            "SetInvarPopupShortcutTarget(",
            "SetInvarChildBlurCallback(",
            "SetInvarChildTopResizePassthroughDip(",
            "AttachInvarNativeViewPlatform(",
            "SyncInvarNativeViewBoundsPlatform(",
            "SyncEmptyNtpBoundsPlatform(",
            "QueryWinFlyoutPresentStatePlatform(",
            "PrepareHiddenFlyoutChildHwndPlatform(",
            "PeekRailViewMountedPlatform(",
            "DetachInvarNativeViewPlatform(",
            "FocusInvarNativeViewPlatform(",
            "InvarNativeViewHasFocusPlatform(",
            "PointerStartedInSidebarPlatform(",
            "NotePopupPointerRequestPlatform(",
            "FinishPopupPointerPlatform(",
            "ResetPopupPointerPlatform(",
        ):
            m = re.search(rf"^\w+\s+{re.escape(fn)}", VIEW_WIN_CC, re.M)
            self.assertIsNotNone(m, f"definition of {fn} not found")
            body = VIEW_WIN_CC.index("{", m.end())
            snippet = VIEW_WIN_CC[body : body + 350]
            self.assertIn("IsWinRemoteNativeHandle", snippet, f"{fn} must guard remote handles")

    def test_all_nine_widgets_shell_view_tab_meta_build_and_packaging(self):
        for name in NINE_WIDGETS:
            src = (ZAN / name).read_text(encoding="utf-8")
            self.assertIn("zan_remote_gpu_win.h", src, f"{name} missing zan_remote_gpu_win.h")
            self.assertIn("SyncRemoteLayer(", src, f"{name} missing SyncRemoteLayer")
        self.assertIn("ZanInvarLoader::RemoteIfLoaded()", SHELL_VIEW_CC)
        self.assertIn("BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)", TAB_META_CC)
        zan_target = BUILD_GN.split('source_set("zan")', 1)[1]
        win_gn = zan_target.split("} else if (is_win) {", 1)[1].split("} else {", 1)[0]
        for f in ("zan_remote_gpu_win.cc", "zan_remote_gpu_win.h", "zan_remote_input_view_win.cc", "zan_remote_input_view_win.h", "zan_remote_win_api.h", "zan_remote_win_policy.h"):
            self.assertIn(f, win_gn)
        self.assertIn("//gpu/ipc/client", win_gn)
        self.assertIn("//gpu/ipc/common", win_gn)
        self.assertIn("zan_remote.dll", PACKAGE_WIN)
        self.assertIn("zan_invar_gpu.dll", PACKAGE_WIN)
        self.assertLess(PACKAGE_WIN.index("zan_remote.dll"), PACKAGE_WIN.index("signer.signTree"))
        self.assertLess(PACKAGE_WIN.index("zan_invar_gpu.dll"), PACKAGE_WIN.index("signer.signTree"))

    def test_cpp20_handle_receipt_and_policy_runtime(self):
        compile_and_run(CPP_TEST, "win_remote_host_runtime", include_overlay=True)


if __name__ == "__main__":
    unittest.main()
