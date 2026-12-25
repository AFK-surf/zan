#!/usr/bin/env python3
"""Contract and C++20 tests for ADR-012 Phase B2b-2 Windows Browser-process remote host."""

from __future__ import annotations

import pathlib
import re
import unittest

from cpp_host_harness import compile_and_run, extract_slice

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

  // 4. WinRemoteWinPolicy default_enabled=false requires explicit_enable, while
  //    ADR-012 Phase C Step 1 (default_enabled=true) enables remote by default
  //    and falls back cleanly on explicit_disable, missing DLLs, or no GPU.
  zan::WinRemoteWinPolicy policy;
  zan::WinRemoteEnvConfig env{};
  env.gpu_compositing_available = true;
  env.dlls_available = true;
  auto d0 = policy.EvaluateStart(env, {0x1234, 0});
  assert(d0.action == zan::WinRemoteAction::kFallbackToLegacy);

  zan::WinRemoteWinPolicy policy2;
  env.default_enabled = true;
  auto d1 = policy2.EvaluateStart(env, {0x1234, 0});
  assert(d1.action == zan::WinRemoteAction::kUseRemote && d1.epoch == 1);
  auto d2 = policy2.OnAdapterLuid({0x5678, 0});
  assert(d2.action == zan::WinRemoteAction::kRebuildRemote && d2.epoch == 2);

  zan::WinRemoteWinPolicy policy3;
  auto env_disabled = env;
  env_disabled.explicit_disable = true;
  auto d3 = policy3.EvaluateStart(env_disabled, {0x1234, 0});
  assert(d3.action == zan::WinRemoteAction::kFallbackToLegacy &&
         d3.reason == zan::WinRemoteFallbackReason::kDisabledBySwitch);

  zan::WinRemoteWinPolicy policy4;
  auto env_no_dlls = env;
  env_no_dlls.dlls_available = false;
  auto d4 = policy4.EvaluateStart(env_no_dlls, {0x1234, 0});
  assert(d4.action == zan::WinRemoteAction::kFallbackToLegacy &&
         d4.reason == zan::WinRemoteFallbackReason::kMissingDlls);

  zan::WinRemoteWinPolicy policy5;
  auto env_no_gpu = env;
  env_no_gpu.gpu_compositing_available = false;
  auto d5 = policy5.EvaluateStart(env_no_gpu, {0x1234, 0});
  assert(d5.action == zan::WinRemoteAction::kFallbackToLegacy &&
         d5.reason == zan::WinRemoteFallbackReason::kGpuCompositingUnavailable);
  return 0;
}
"""


class WinRemoteHostContract(unittest.TestCase):
    def test_remote_host_win_invariants(self):
        self.assertIn("WinRemoteWinPolicy", REMOTE_WIN_CC)
        self.assertIn("EvaluateStart(", REMOTE_WIN_CC)
        self.assertIn("BuildWinRemoteEnvConfig(", REMOTE_WIN_CC)
        self.assertIn("BuildWinRemoteEnvConfig(", LOADER_CC)
        self.assertIn("IsWinGpuCompositingDisabled()", LOADER_CC)
        self.assertIn("IsWinGpuCompositingDisabled()", REMOTE_WIN_CC)
        self.assertIn("content::GpuDataManagerObserver", REMOTE_WIN_CC)
        self.assertIn("OnGpuInfoUpdate()", REMOTE_WIN_CC)
        self.assertIn("gpu_data_observation_.Observe(", REMOTE_WIN_CC)
        self.assertIn("gpu_data_observation_.Reset()", REMOTE_WIN_CC)
        self.assertNotIn("IsWinGpuDisabledBySwitch", REMOTE_WIN_CC)
        self.assertNotIn("IsWinGpuDisabledBySwitch", SWITCHES_CC)
        self.assertNotIn("gpu_disabled_by_switch", SWITCHES_CC)
        self.assertIn("env.default_enabled = true;", SWITCHES_CC)
        self.assertNotIn("env.default_enabled = false;", SWITCHES_CC)
        self.assertIn("ZAN_WIN_REMOTE_DEFAULT_V1", SWITCHES_CC)
        self.assertIn("env.explicit_disable = IsWinRemoteGpuExplicitlyDisabled();", SWITCHES_CC)
        self.assertIn("[zan-remote-win] disabled at startup: reason=", REMOTE_WIN_CC)
        self.assertNotIn("CHECK(api_->restart(", REMOTE_WIN_CC)
        self.assertTrue((ZAN / "zan_invar_view_win.cc").is_file())
        self.assertIn("AttachInvarNativeViewPlatform(", VIEW_WIN_CC)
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
        self.assertIn("IsWinRemoteGpuExplicitlyEnabled()", SWITCHES_CC)
        self.assertIn("BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)", LOADER_H)
        self.assertIn("win_set_input_callbacks", REMOTE_WIN_DLL_CPP)
        self.assertIn("iv_remote_input_capture_lost", REMOTE_WIN_DLL_CPP)
        self.assertIn("ZAN_REMOTE_DEVICE_REPORTS", REMOTE_WIN_CC)
        self.assertIn("ZAN_REMOTE_WITH_REPORTS", REMOTE_WIN_CC)
        self.assertIn("api_->report(", REMOTE_WIN_CC)
        self.assertIn("iv_remote_ops_report(", REMOTE_WIN_DLL_CPP)
        self.assertIn("IV_CAP_SHADER | IV_CAP_LAYER | IV_CAP_MESH | IV_CAP_GPU3D", REMOTE_WIN_DLL_CPP)

    def test_view_win_guards_all_hwnd_entries(self):
        remote_branch_entries = (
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
        )
        for fn in remote_branch_entries + ("SetWindowPointerGatePlatform(",):
            m = re.search(rf"^\w+\s+{re.escape(fn)}", VIEW_WIN_CC, re.M)
            self.assertIsNotNone(m, f"definition of {fn} not found")
            body = VIEW_WIN_CC.index("{", m.end())
            end = VIEW_WIN_CC.index("\n}\n", body)
            snippet = VIEW_WIN_CC[body:end]
            self.assertIn(
                "WinNativeSurfaceHandle::FromRaw(",
                snippet,
                f"{fn} must decode surface handle via WinNativeSurfaceHandle",
            )
            if fn == "SetWindowPointerGatePlatform(":
                self.assertIn(
                    ".local_hwnd()",
                    snippet,
                    f"{fn} must extract local_hwnd() to prevent remote handle leakage",
                )
            else:
                self.assertIn(
                    "handle.is_remote()",
                    snippet,
                    f"{fn} must explicitly guard handle.is_remote()",
                )

    def test_remote_gpu_win_header_no_raw_ptr_fields(self):
        # Guard against [chromium-rawptr] regressions in zan_remote_gpu_win.h:
        # Chromium's raw-ptr-plugin rejects raw pointer member fields unless
        # explicitly annotated with RAW_PTR_EXCLUSION.
        stripped = re.sub(r"/\*.*?\*/", "", REMOTE_WIN_H, flags=re.S)
        stripped = re.sub(r"//[^\n]*", "", stripped)
        raw_ptr_field_re = re.compile(
            r"(?:\*|\bHWND\s)\s*(?:const\s+)?[A-Za-z_][A-Za-z0-9_]*\s*;"
        )
        for m in re.finditer(r"\b(?:class|struct)\s+([A-Za-z_][A-Za-z0-9_]*)\s*(?::[^{;]+)?\{", stripped):
            cls_name = m.group(1)
            i = m.end()
            depth = 1
            top_level_chars: list[str] = []
            while i < len(stripped) and depth > 0:
                ch = stripped[i]
                if ch == "{":
                    depth += 1
                elif ch == "}":
                    depth -= 1
                    if depth == 1:
                        # An inline body or brace initializer ends its declaration.
                        top_level_chars.append(";")
                elif depth == 1:
                    top_level_chars.append(ch)
                i += 1
            top_level = "".join(top_level_chars)
            for stmt in top_level.split(";"):
                # Judge the declarator alone: an initializer may call a function.
                s = " ".join(stmt.split("=", 1)[0].split())
                if not s or "(" in s or "operator" in s:
                    continue
                if re.match(r"^(?:public:|private:|protected:)\s*", s):
                    s = re.sub(r"^(?:public:|private:|protected:)\s*", "", s)
                if not s or s.startswith(("using ", "typedef ", "friend ", "static ")):
                    continue
                if "RAW_PTR_EXCLUSION" in s:
                    continue
                self.assertIsNone(
                    raw_ptr_field_re.search(s + ";"),
                    f"zan_remote_gpu_win.h {cls_name} must not store raw pointer field: {s!r}",
                )

    def test_win_native_surface_handle_source_contract(self):
        self.assertIn("class WinNativeSurfaceHandle", REMOTE_WIN_H)
        self.assertIn("WinNativeSurfaceHandle::FromRaw(", VIEW_WIN_CC)
        raw_hwnd_cast_re = re.compile(
            r"(?:static_cast|reinterpret_cast)\s*<\s*HWND\s*>\s*\(\s*(?:native_view|view|nv)\s*\)"
        )
        for name in (
            "zan_invar_view_win.cc",
            "zan_space_tip_widget.cc",
            "zan_toast_widget.cc",
        ):
            src = (ZAN / name).read_text(encoding="utf-8")
            self.assertIsNone(
                raw_hwnd_cast_re.search(src),
                f"{name} must not cast surface native handle directly to HWND",
            )
            self.assertNotIn(
                "IsWinRemoteNativeHandle(",
                src,
                f"{name} must use WinNativeSurfaceHandle instead of IsWinRemoteNativeHandle",
            )
            self.assertNotIn(
                "WinRemoteSurfaceIdFromHandle(",
                src,
                f"{name} must use WinNativeSurfaceHandle instead of WinRemoteSurfaceIdFromHandle",
            )
        for name in ("zan_space_tip_widget.cc", "zan_toast_widget.cc"):
            src = (ZAN / name).read_text(encoding="utf-8")
            self.assertIn("WinNativeSurfaceHandle::FromRaw(nv)", src, f"{name} must wrap nv")
            self.assertIn(".local_hwnd()", src, f"{name} must extract local_hwnd()")

    def test_cpp20_win_native_surface_handle_runtime(self):
        harness = r"""
#include <cassert>
#include <climits>
#include <cstdint>
#include <initializer_list>

#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"

int main() {
  using zan::WinNativeSurfaceHandle;
  using zan::kWinRemoteHandleMask;
  using zan::MakeWinRemoteNativeHandle;
  using zan::IsWinRemoteNativeHandle;
  using zan::WinRemoteSurfaceIdFromHandle;

  // 1. Default-constructed and nullptr handles.
  const WinNativeSurfaceHandle empty_default;
  assert(empty_default.is_null());
  assert(!empty_default.is_remote());
  assert(empty_default.remote_surface_id() == 0);
  assert(empty_default.local_raw_handle() == nullptr);
  assert(empty_default.local_hwnd() == nullptr);

  const auto null_h = WinNativeSurfaceHandle::FromRaw(nullptr);
  assert(null_h.is_null());
  assert(!null_h.is_remote());
  assert(null_h.remote_surface_id() == 0);
  assert(null_h.local_raw_handle() == nullptr);
  assert(null_h.local_hwnd() == nullptr);
  assert(!IsWinRemoteNativeHandle(nullptr));
  assert(WinRemoteSurfaceIdFromHandle(nullptr) == 0);

  // 2. Ordinary local pseudo-HWND handle.
  void* local_raw = reinterpret_cast<void*>(uintptr_t{0x123456u});
  const auto local_h = WinNativeSurfaceHandle::FromRaw(local_raw);
  assert(!local_h.is_null());
  assert(!local_h.is_remote());
  assert(local_h.remote_surface_id() == 0);
  assert(local_h.local_raw_handle() == local_raw);
  assert(local_h.local_hwnd() == static_cast<::HWND__*>(local_raw));
  assert(!IsWinRemoteNativeHandle(local_raw));
  assert(WinRemoteSurfaceIdFromHandle(local_raw) == 0);

  // 3. Valid remote handles (1, 42, INT32_MAX): strict mutual exclusion.
  for (int32_t sid : {int32_t{1}, int32_t{42}, INT32_MAX}) {
    void* raw = MakeWinRemoteNativeHandle(sid);
    assert(raw != nullptr);
    assert(IsWinRemoteNativeHandle(raw));
    assert(WinRemoteSurfaceIdFromHandle(raw) == sid);

    const auto h = WinNativeSurfaceHandle::FromRaw(raw);
    assert(!h.is_null());
    assert(h.is_remote());
    assert(h.remote_surface_id() == sid);
    assert(h.local_raw_handle() == nullptr);
    assert(h.local_hwnd() == nullptr);
  }

  // 4. Invalid remote surface IDs (0, -1) produce nullptr.
  for (int32_t bad_sid : {int32_t{0}, int32_t{-1}}) {
    void* raw = MakeWinRemoteNativeHandle(bad_sid);
    assert(raw == nullptr);
    const auto h = WinNativeSurfaceHandle::FromRaw(raw);
    assert(h.is_null());
    assert(!h.is_remote());
    assert(h.remote_surface_id() == 0);
    assert(h.local_raw_handle() == nullptr);
    assert(h.local_hwnd() == nullptr);
  }

  // 5. Forged mask with zero surface id (kWinRemoteHandleMask | 0) is NOT remote.
  void* forged_zero = reinterpret_cast<void*>(kWinRemoteHandleMask | uintptr_t{0u});
  const auto forged_h = WinNativeSurfaceHandle::FromRaw(forged_zero);
  assert(!forged_h.is_null());
  assert(!forged_h.is_remote());
  assert(forged_h.remote_surface_id() == 0);
  assert(forged_h.local_raw_handle() == forged_zero);
  assert(!IsWinRemoteNativeHandle(forged_zero));
  assert(WinRemoteSurfaceIdFromHandle(forged_zero) == 0);

  // 6. High-bits non-'ZANR' pointer is treated as local, never remote.
  void* other_hi = reinterpret_cast<void*>((uintptr_t{0x5A414E53u} << 32) | 42u);
  const auto other_h = WinNativeSurfaceHandle::FromRaw(other_hi);
  assert(!other_h.is_null());
  assert(!other_h.is_remote());
  assert(other_h.remote_surface_id() == 0);
  assert(other_h.local_raw_handle() == other_hi);
  assert(other_h.local_hwnd() == static_cast<::HWND__*>(other_hi));
  assert(!IsWinRemoteNativeHandle(other_hi));
  assert(WinRemoteSurfaceIdFromHandle(other_hi) == 0);

  return 0;
}
"""
        mock_headers = {
            "base/callback_list.h": (
                "namespace base {\n"
                "class CallbackListSubscription {};\n"
                "}  // namespace base\n"
            ),
            "base/functional/callback_forward.h": (
                "namespace base {\n"
                "class RepeatingClosure {};\n"
                "template <class T> class RepeatingCallback {};\n"
                "}  // namespace base\n"
            ),
        }
        compile_and_run(
            harness,
            "win_native_surface_handle_runtime",
            include_overlay=True,
            mock_headers=mock_headers,
            sanitize=True,
        )

    def test_all_nine_widgets_shell_view_tab_meta_build_and_packaging(self):
        for name in NINE_WIDGETS:
            src = (ZAN / name).read_text(encoding="utf-8")
            self.assertIn("zan_remote_gpu_win.h", src, f"{name} missing zan_remote_gpu_win.h")
            self.assertIn("SyncRemoteLayer(", src, f"{name} missing SyncRemoteLayer")
        self.assertIn("ZanInvarLoader::RemoteIfLoaded()", SHELL_VIEW_CC)
        self.assertIn("BUILDFLAG(IS_MAC) || BUILDFLAG(IS_WIN)", TAB_META_CC)
        zan_target = BUILD_GN.split('source_set("zan")', 1)[1]
        win_gn = zan_target.split("} else if (is_win) {", 1)[1].split("} else {", 1)[0]
        for f in ("zan_remote_gpu_win.cc", "zan_remote_gpu_win.h", "zan_remote_input_view_win.cc", "zan_remote_input_view_win.h", "zan_remote_win_api.h"):
            self.assertIn(f, win_gn)
        win_policies_gn = BUILD_GN.split('source_set("zan_win_policies")', 1)[1].split("}", 1)[0]
        self.assertIn("zan_remote_win_policy.h", win_policies_gn)
        switches_gn = BUILD_GN.split('source_set("zan_switches")', 1)[1].split('source_set("zan_win_policies")', 1)[0]
        self.assertIn(":zan_win_policies", switches_gn)
        self.assertNotIn("if (is_win)", switches_gn)
        # Guard against cross-platform `gn check` breaks: GN ignores #if
        # BUILDFLAG(...), so every chrome/browser/ui/zan/*.h include owned by
        # another target in BUILD.gn must be reachable via deps/public_deps on
        # BOTH macOS and Windows.
        targets = {}
        cur = None
        cond = "all"
        depth = 0
        cond_depth = None
        list_kind = None
        for line in BUILD_GN.splitlines():
            s = line.strip()
            m_ss = re.match(r'^source_set\("([^"]+)"\)\s*\{', s)
            if m_ss:
                cur = m_ss.group(1)
                targets[cur] = {
                    "files": {"all": [], "mac": [], "win": [], "other": []},
                    "public_deps": {"all": [], "mac": [], "win": [], "other": []},
                    "deps": {"all": [], "mac": [], "win": [], "other": []},
                }
                depth = 1
                cond = "all"
                cond_depth = None
                list_kind = None
                continue
            if cur is None:
                continue
            if re.match(r"^if\s*\(is_mac\)\s*\{", s):
                cond = "mac"
                cond_depth = depth
            elif re.match(r"^\}\s*else if\s*\(is_win\)\s*\{", s):
                cond = "win"
            elif re.match(r"^if\s*\(is_win\)\s*\{", s):
                cond = "win"
                cond_depth = depth
            elif re.match(r"^\}\s*else\s*\{", s):
                cond = "other"
            if re.match(r"^public_deps\s*\+?=", s):
                list_kind = "public_deps"
            elif re.match(r"^deps\s*\+?=", s):
                list_kind = "deps"
            elif re.match(r"^(?:public|sources)\s*\+?=", s):
                list_kind = "files"
            for q in re.findall(r'"([^"]+)"', s):
                if list_kind == "files" and q.endswith((".h", ".cc", ".mm")):
                    targets[cur]["files"][cond].append(q)
                elif list_kind in ("public_deps", "deps") and q.startswith((":", "//")):
                    targets[cur][list_kind][cond].append(q)
            if "]" in s:
                list_kind = None
            depth += s.count("{") - s.count("}")
            if cond_depth is not None and depth <= cond_depth:
                cond = "all"
                cond_depth = None
            if depth == 0:
                cur = None
        for plat in ("mac", "win"):
            owner = {}
            for t, info in targets.items():
                for f in info["files"]["all"] + info["files"][plat]:
                    owner.setdefault(f, set()).add(t)
            for t, info in targets.items():
                t_files = set(info["files"]["all"] + info["files"][plat])
                reachable = {
                    d[1:]
                    for d in (
                        info["deps"]["all"]
                        + info["deps"][plat]
                        + info["public_deps"]["all"]
                        + info["public_deps"][plat]
                    )
                    if d.startswith(":")
                }
                changed = True
                while changed:
                    changed = False
                    for d in list(reachable):
                        if d in targets:
                            for nd in (
                                targets[d]["public_deps"]["all"]
                                + targets[d]["public_deps"][plat]
                            ):
                                if nd.startswith(":") and nd[1:] not in reachable:
                                    reachable.add(nd[1:])
                                    changed = True
                for f in sorted(t_files):
                    fp = ZAN / f
                    if not fp.exists():
                        continue
                    for lineno, l in enumerate(fp.read_text(encoding="utf-8").splitlines(), 1):
                        mi = re.match(r'^\s*#include\s+"chrome/browser/ui/zan/([^"]+)"', l)
                        if not mi or "nogncheck" in l:
                            continue
                        hdr = mi.group(1)
                        if hdr in t_files:
                            continue
                        owners = owner.get(hdr, set())
                        if owners:
                            self.assertTrue(
                                bool(owners & reachable),
                                f"[{plat}] {t}/{f}:{lineno} includes {hdr} owned by {owners} not in {reachable}",
                            )
        # Also guard against unconditional sources including a header whose
        # external GN dep is declared only on macOS or only on Windows
        # (e.g. //chrome/browser/ui/views/frame:browser_frame_view on Mac only
        # breaking Windows `gn check`). Allowlist only Windows-only GN targets
        # that do not exist in the macOS GN graph.
        win_only_absent_on_mac = {
            "//chrome/browser/win:jumplist",
            "//chrome/install_static:install_static_util",
            "//ui/aura",
        }
        # Exact target -> header directory overrides where another unconditional
        # dep already owns sibling headers in the same directory (e.g.
        # :browser_view_header owns browser_view.h while :browser_frame_view
        # owns browser_frame_view.h).
        for t, info in targets.items():
            all_ext = {d for d in info["deps"]["all"] + info["public_deps"]["all"] if d.startswith("//")}
            mac_ext = {d for d in info["deps"]["mac"] + info["public_deps"]["mac"] if d.startswith("//")}
            win_ext = {d for d in info["deps"]["win"] + info["public_deps"]["win"] if d.startswith("//")}
            plat_only = (mac_ext - win_ext - all_ext) | ((win_ext - mac_ext - all_ext) - win_only_absent_on_mac)
            uncond_dirs = {d[2:].split(":", 1)[0] for d in all_ext}
            for dep in sorted(plat_only):
                ddir = dep[2:].split(":", 1)[0]
                target_name = dep.split(":", 1)[1] if ":" in dep else ""
                for f in sorted(info["files"]["all"]):
                    fp = ZAN / f
                    if not fp.exists():
                        continue
                    for lineno, l in enumerate(fp.read_text(encoding="utf-8").splitlines(), 1):
                        mi = re.match(r'^\s*#include\s+"([^"]+)"', l)
                        if not mi or "nogncheck" in l:
                            continue
                        hdr = mi.group(1)
                        if not hdr.startswith(ddir + "/"):
                            continue
                        if ddir in uncond_dirs and target_name and not hdr.endswith(f"/{target_name}.h"):
                            continue
                        self.fail(
                            f"{t}/{f}:{lineno} includes {hdr} whose dep {dep} is only declared on one platform"
                        )
        self.assertIn("//gpu/ipc/client", win_gn)
        self.assertIn("//gpu/ipc/common", win_gn)
        self.assertIn("zan_remote.dll", PACKAGE_WIN)
        self.assertIn("zan_invar_gpu.dll", PACKAGE_WIN)
        self.assertLess(PACKAGE_WIN.index("zan_remote.dll"), PACKAGE_WIN.index("signer.signTree"))
        self.assertLess(PACKAGE_WIN.index("zan_invar_gpu.dll"), PACKAGE_WIN.index("signer.signTree"))

    def test_cpp20_handle_receipt_and_policy_runtime(self):
        compile_and_run(CPP_TEST, "win_remote_host_runtime", include_overlay=True)

    def test_production_done_resolve_encode_failure_contract(self):
        start = REMOTE_WIN_CC.index("  void DeliverReport(")
        end = REMOTE_WIN_CC.index("  void Release(uint64_t buffer_id", start)
        extracted = REMOTE_WIN_CC[start:end].replace(" override {", " {")
        harness = (
            r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace base {
class RepeatingClosure {};
template <class T> class RepeatingCallback {};
template <class T> T* Unretained(T* p) { return p; }
template <class Fn, class... Args>
auto BindOnce(Fn, Args...) {
  return [](auto&&...) {};
}
}  // namespace base

namespace gfx {
struct Size { int w = 10, h = 10; };
struct Rect {
  int x = 0, y = 0, w = 10, h = 10;
  Size size() const { return {w, h}; }
  Rect() = default;
  explicit Rect(Size s) : w(s.w), h(s.h) {}
};
}  // namespace gfx

namespace gpu {
struct SyncToken {
  bool verified = true;
  bool verified_flush() const { return verified; }
};
namespace mojom {
enum class ZanFrameAction { kDraw, kRelease, kUnbind };
}
}  // namespace gpu

namespace viz {
struct TransferableResource {
  enum class ResourceSource { kUI };
  enum class SynchronizationType { kGpuCommandsCompleted };
  SynchronizationType synchronization_type = SynchronizationType::kGpuCommandsCompleted;
  static TransferableResource Make(int, ResourceSource, gpu::SyncToken) { return {}; }
};
}  // namespace viz

#include "chrome/browser/ui/zan/zan_remote_win_api.h"
#include "chrome/browser/ui/zan/zan_remote_win_policy.h"

namespace zan {
namespace {

using Action = gpu::mojom::ZanFrameAction;
using Lease = ZanRemoteLease;

struct Reply {
  Lease key = {};
  Action action = Action::kDraw;
  uint64_t buffer_id = 0;
  bool retire_on_release = false;
};

struct DrawVerify {
  Lease key = {};
  uint64_t buffer_id = 0;
  gpu::SyncToken token = {};
  bool active = false, verified = false, done = false, success = false, settling = false;
  bool Matches(Lease k, uint64_t b) const {
    return active && b == buffer_id && key.epoch == k.epoch && key.serial == k.serial;
  }
};

struct FakeBuffer {
  uint64_t id = 1;
  int image = 1;
  gpu::SyncToken token = {true};
  bool in_use = true;
};

struct FakePool {
  FakeBuffer buf;
  int release_calls = 0;
  FakeBuffer* FindInUse(uint64_t id, Lease) { return (buf.in_use && buf.id == id) ? &buf : nullptr; }
  bool ReleaseBuffer(uint64_t id, Lease, gpu::SyncToken) {
    if (!buf.in_use || buf.id != id) return false;
    buf.in_use = false;
    ++release_calls;
    return true;
  }
  void Clear() { buf.in_use = false; }
};

struct FakeFrame {
  uint64_t ticket = 0;
  uint8_t shade = 0;
};

struct FakeFlow {
  bool active = false;
  FakeFrame current;
  bool busy() const { return active; }
  std::optional<FakeFrame> Finish(Lease) {
    if (!active) return std::nullopt;
    active = false;
    return current;
  }
};

struct FakeWatch {
  uint64_t ticket() const { return 0; }
  bool DeferRelease(Lease) { return false; }
  void Begin(Lease, auto&, int, gpu::SyncToken, uint64_t) {}
};

struct FakeLayer {
  void SetBounds(gfx::Rect) {}
  void SetTransferableResource(viz::TransferableResource, auto, gfx::Size) {}
  void SchedulePaint(gfx::Rect) {}
};

struct SurfaceWin {
  Lease binding = {};
  uint64_t parked_serial = 0;
  std::optional<Lease> parked_cancel;
  FakePool pool;
  WinRemoteEncodeRetryState encode_retry;
  FakeFlow flow;
  DrawVerify draw_verify;
  std::unique_ptr<FakeWatch> watch;
  FakeLayer layer;
  gfx::Rect frame_target;
  bool dirty = false, visible = true, parked = false, preparing = false, unbinding = false;
  int show_lock_releases = 0;
  int cloak_arm_calls = 0;
  bool cloaked_waiting_frame = false;
  bool CanProduceFrame() const { return visible && !parked; }
  bool NeedsBind() const { return dirty; }
  bool IsCloakedWaitingForFrame() const { return cloaked_waiting_frame; }
  void ReleaseShowLock(bool keep_cloak = false) {
    ++show_lock_releases;
    if (!keep_cloak) cloaked_waiting_frame = false;
  }
  void ArmPreShowCloakUncloak() { ++cloak_arm_calls; }
  void ResetWatch() {}
  void Shade(uint8_t) {}
};

struct FakeChannel {
  bool lost = false;
  bool IsLost() const { return lost; }
};

struct FakeReplies {
  Reply ctx;
  Reply current_context() const { return ctx; }
  int current_receiver() const { return 1; }
  void Remove(int) {}
};

bool ShouldReleaseShowLockOnUnbindDone(bool, bool) { return true; }
bool ShouldKeepPreShowCloakOnDirtyResolve(bool cloaked, bool dirty, bool can_produce) {
  return cloaked && dirty && can_produce;
}

static std::vector<std::string> g_events;
static std::vector<std::vector<uint8_t>> g_reports;

static void HookRetire(ZanRemoteLease k, int canceled) {
  g_events.push_back(std::string("retire:") + std::to_string(k.serial) + ":" + std::to_string(canceled));
}
static void HookReport(const uint8_t* bytes, size_t len) {
  g_events.push_back("report:" + std::to_string(len));
  g_reports.emplace_back(bytes, bytes + len);
}
static void HookInvalidate(int) { g_events.push_back("invalidate"); }

class RemoteHostWin {
 public:
  FakeReplies replies_;
  WinRemoteWinPolicy policy_;
  const ZanRemoteWinApi* api_ = nullptr;
  FakeChannel chan_;
  FakeChannel* channel_ = &chan_;
  std::map<int, SurfaceWin> surfaces_;
  bool trip_fallback_in_submit_next_ = false;
  bool reports_ = true;
  bool pacing_settling_ = false;
  int64_t now_ms_ = 1000;
  int schedule_calls_ = 0;
  int device_lost_decisions_ = 0;

  SurfaceWin* ForReply(Reply r) {
    auto it = surfaces_.find(r.key.surface);
    return (r.key.epoch == policy_.epoch() && it != surfaces_.end()) ? &it->second : nullptr;
  }
  void Lost() { g_events.push_back("lost"); }
  void StartVerify(Reply, gpu::SyncToken) {}
  void Send(Action, Lease, FakeBuffer*, int, bool = false) {}
  void SubmitNext(SurfaceWin&) {
    g_events.push_back("submit_next");
    if (trip_fallback_in_submit_next_) {
      trip_fallback_in_submit_next_ = false;
      policy_.TripPermanentFailure(WinRemoteFallbackReason::kDeviceLostBudgetExceeded);
      surfaces_.clear();
    }
  }
  void Schedule(int delay) {
    ++schedule_calls_;
    g_events.push_back("schedule:" + std::to_string(delay));
  }
  void SchedulePendingWake(SurfaceWin*) { g_events.push_back("schedule_wake"); }
  void* FindVisibleCompositor(SurfaceWin*) { return nullptr; }
  void ScheduleVsync(void*) {}
  void Release(uint64_t, Lease, int, bool, const gpu::SyncToken&, bool) {}
  int64_t NowMsInt() { now_ms_ += 100; return now_ms_; }
  void ApplyDecision(WinRemoteDecision d) {
    ++device_lost_decisions_;
    g_events.push_back(std::string("decision:") +
                       (d.action == WinRemoteAction::kRebuildRemote ? "rebuild" : "fallback"));
  }
"""
            + extracted
            + r"""
};

}  // namespace
}  // namespace zan

int main() {
  using namespace zan;
  ZanRemoteWinApi api = {};
  api.struct_size = sizeof(api);
  api.retire = HookRetire;
  api.report = HookReport;
  api.invalidate = HookInvalidate;

  RemoteHostWin host;
  host.api_ = &api;
  WinRemoteEnvConfig env{};
  env.explicit_enable = true;
  env.gpu_compositing_available = true;
  env.dlls_available = true;
  assert(host.policy_.EvaluateStart(env, {1, 0}).action == WinRemoteAction::kUseRemote);
  assert(host.policy_.epoch() == 1);

  host.surfaces_[1] = SurfaceWin{};
  auto arm_draw = [&](uint64_t epoch, uint64_t serial) {
    auto& surf = host.surfaces_[1];
    surf.dirty = false;
    surf.pool.buf.in_use = true;
    surf.flow.active = true;
    host.replies_.ctx = {{epoch, 1, serial, 1, 0}, Action::kDraw, 1, false};
  };

  // 1. Ordinary encode failure with non-empty report:
  //    MUST deliver retire(IV_CANCELED) FIRST, then report SECOND (no intervening tick),
  //    schedule exponential backoff (16ms, never 0ms spin), and MUST NOT consume OnDeviceLost budget.
  g_events.clear();
  g_reports.clear();
  arm_draw(1, 10);
  host.Done(false, false, std::vector<uint8_t>{0x52, 0x50, 0x54});
  assert(g_events == (std::vector<std::string>{"retire:10:1", "report:3", "schedule:16"}));
  assert(g_reports.size() == 1 && g_reports[0] == (std::vector<uint8_t>{0x52, 0x50, 0x54}));
  assert(host.surfaces_[1].dirty);
  assert(host.device_lost_decisions_ == 0);
  assert(host.policy_.recent_loss_count() == 0);
  assert(host.policy_.epoch() == 1 && !host.policy_.is_fallen_back());

  // 2. Four more consecutive ordinary encode failures (non-empty + empty engaged reports)
  //    back off exponentially (32, 64, 128, 200ms) and NEVER trigger device loss, restart, or fallback.
  const int expected_backoff[] = {32, 64, 128, 200};
  for (uint64_t s = 11; s <= 14; ++s) {
    g_events.clear();
    arm_draw(1, s);
    std::vector<uint8_t> rep = (s % 2 == 0) ? std::vector<uint8_t>{} : std::vector<uint8_t>{0xAB};
    host.Done(false, false, rep);
    const std::string sched = "schedule:" + std::to_string(expected_backoff[s - 11]);
    if (rep.empty()) {
      assert(g_events == (std::vector<std::string>{"retire:" + std::to_string(s) + ":1", sched}));
    } else {
      assert(g_events == (std::vector<std::string>{"retire:" + std::to_string(s) + ":1", "report:1", sched}));
    }
  }
  assert(host.device_lost_decisions_ == 0 && host.policy_.recent_loss_count() == 0);
  assert(host.policy_.epoch() == 1 && !host.policy_.is_fallen_back());

  // 3. Stale-epoch Done MUST NOT forward reports or cancel leases.
  g_events.clear();
  arm_draw(99, 20);
  host.Done(true, false, std::vector<uint8_t>{0x99});
  host.Done(false, false, std::vector<uint8_t>{0x88});
  assert(g_events.empty());

  // 4. Normal draw success delivers two-phase IV_REPORT_V3 packets in take order BEFORE retire(0).
  g_events.clear();
  g_reports.clear();
  arm_draw(1, 21);
  auto make_v3_report = [](uint32_t count, uint8_t tag) {
    std::vector<uint8_t> pkt(56 + static_cast<size_t>(count) * 16, 0);
    uint32_t ver = 3;
    std::memcpy(pkt.data(), &ver, 4);
    std::memcpy(pkt.data() + 4, &count, 4);
    pkt[16] = tag;
    return pkt;
  };
  auto rep_enc = make_v3_report(0, 0xA1);
  auto rep_ret = make_v3_report(1, 0xB2);
  std::vector<uint8_t> combined = rep_enc;
  combined.insert(combined.end(), rep_ret.begin(), rep_ret.end());
  host.Done(true, false, combined);
  assert(g_events.size() >= 3 && g_events[0] == "report:56" &&
         g_events[1] == "report:72" && g_events[2] == "retire:21:0");
  assert(g_reports.size() == 2 && g_reports[0] == rep_enc && g_reports[1] == rep_ret);
  // Successful present MUST reset per-surface preserved encode failure counter.
  assert(host.surfaces_[1].encode_retry.consecutive_failures == 0);

  // 4b. Repeated deterministic preserved-device encode failures (8 consecutive)
  //     MUST trip permanent fallback instead of spinning indefinitely.
  {
    RemoteHostWin spin_host;
    spin_host.api_ = &api;
    assert(spin_host.policy_.EvaluateStart(env, {1, 0}).action == WinRemoteAction::kUseRemote);
    spin_host.surfaces_[1] = SurfaceWin{};
    const int seq[] = {16, 32, 64, 128, 200, 200, 200};
    for (int i = 0; i < 7; ++i) {
      g_events.clear();
      auto& surf = spin_host.surfaces_[1];
      surf.dirty = false;
      surf.pool.buf.in_use = true;
      surf.flow.active = true;
      spin_host.replies_.ctx = {{1, 1, static_cast<uint64_t>(50 + i), 1, 0}, Action::kDraw, 1, false};
      spin_host.Done(false, false, std::vector<uint8_t>{});
      assert(g_events.back() == "schedule:" + std::to_string(seq[i]));
      assert(!spin_host.policy_.is_fallen_back());
    }
    g_events.clear();
    auto& surf = spin_host.surfaces_[1];
    surf.dirty = false;
    surf.pool.buf.in_use = true;
    surf.flow.active = true;
    spin_host.replies_.ctx = {{1, 1, 57, 1, 0}, Action::kDraw, 1, false};
    spin_host.Done(false, false, std::vector<uint8_t>{});
    assert(spin_host.policy_.is_fallen_back());
    assert(spin_host.policy_.fallback_reason() == WinRemoteFallbackReason::kPermanentHostFailure);
    assert(g_events == (std::vector<std::string>{"retire:57:1", "decision:fallback"}));
  }

  // 5. Device loss (std::nullopt) DOES cancel lease without report and calls OnDeviceLost.
  g_events.clear();
  arm_draw(1, 22);
  host.Done(false, false, std::nullopt);
  assert(g_events == (std::vector<std::string>{"retire:22:1", "decision:rebuild"}));
  assert(host.device_lost_decisions_ == 1 && host.policy_.epoch() == 2);

  // 6. P1 regression: SubmitNext(s) synchronously tripping fallback & clearing surfaces_
  //    inside Resolve() must NOT UAF `s` after SubmitNext(s) returns (ASan/UBSan).
  g_events.clear();
  host.trip_fallback_in_submit_next_ = true;
  arm_draw(2, 23);
  host.Done(true, false, std::vector<uint8_t>{});
  assert(host.policy_.is_fallen_back());
  assert(host.surfaces_.empty());
  assert(std::find(g_events.begin(), g_events.end(), "schedule:0") == g_events.end());
  assert(std::find(g_events.begin(), g_events.end(), "schedule_wake") == g_events.end());
  return 0;
}
"""
        )
        compile_and_run(harness, "win_remote_host_done_resolve", include_overlay=True)

    def test_production_pointer_gate_guards_remote_handle(self):
        timer_start = VIEW_WIN_CC.index("constexpr UINT_PTR kZanOnboardingPointerGateTimerId")
        timer_end = VIEW_WIN_CC.index("std::map<uintptr_t, LONG_PTR>& UnseenSavedExStyles()", timer_start)
        timer_block = VIEW_WIN_CC[timer_start:timer_end]

        fn_start = VIEW_WIN_CC.index("bool SetWindowPointerGatePlatform(")
        fn_end = VIEW_WIN_CC.index("void SetWindowGlassRegionPlatform(", fn_start)
        fn_block = VIEW_WIN_CC[fn_start:fn_end]

        harness = (
            r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <map>
#include <set>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_remote_gpu_win.h"

using HWND = void*;
using UINT = unsigned int;
using UINT_PTR = uintptr_t;
using DWORD = uint32_t;
using LONG = int32_t;
using LONG_PTR = intptr_t;
using WPARAM = uintptr_t;
using LPARAM = intptr_t;
using BOOL = int;
using SHORT = int16_t;
using BYTE = uint8_t;
using COLORREF = uint32_t;
#define CALLBACK

struct POINT {
  LONG x;
  LONG y;
};

struct RECT {
  LONG left;
  LONG top;
  LONG right;
  LONG bottom;
};

constexpr int GWL_EXSTYLE = -20;
constexpr LONG_PTR WS_EX_TRANSPARENT = 0x00000020L;
constexpr LONG_PTR WS_EX_LAYERED = 0x00080000L;
constexpr LONG_PTR WS_EX_NOREDIRECTIONBITMAP = 0x00200000L;
constexpr DWORD LWA_ALPHA = 0x00000002u;
constexpr UINT WM_TIMER = 0x0113u;
constexpr UINT WM_MOUSEMOVE = 0x0200u;
constexpr int VK_LBUTTON = 0x01;

inline LPARAM MAKELPARAM(short x, short y) {
  return static_cast<LPARAM>(
      (static_cast<uint32_t>(static_cast<uint16_t>(y)) << 16) |
      static_cast<uint32_t>(static_cast<uint16_t>(x)));
}

namespace base {
template <class T>
class NoDestructor {
 public:
  T& operator*() { return value_; }
 private:
  T value_{};
};
}  // namespace base

namespace gfx {
struct Rect {
  int x_ = 0, y_ = 0, w_ = 0, h_ = 0;
  Rect(int x, int y, int w, int h) : x_(x), y_(y), w_(w), h_(h) {}
  int x() const { return x_; }
  int y() const { return y_; }
  int right() const { return x_ + w_; }
  int bottom() const { return y_ + h_; }
};
}  // namespace gfx

namespace views {
struct Widget {
  HWND hwnd = nullptr;
};
HWND HWNDForWidget(Widget* widget) { return widget ? widget->hwnd : nullptr; }
}  // namespace views

namespace display::win {
struct ScreenWin {
  gfx::Rect DIPToScreenRect(HWND, gfx::Rect r) { return r; }
};
static ScreenWin g_screen;
ScreenWin* GetScreenWin() { return &g_screen; }
}  // namespace display::win

struct PostedMessage {
  HWND hwnd;
  UINT msg;
  WPARAM wparam;
  LPARAM lparam;
};

static std::set<HWND> g_live_hwnds;
static std::map<HWND, LONG_PTR> g_ex_styles;
static std::vector<HWND> g_is_window_calls;
static std::vector<HWND> g_screen_to_client_calls;
static std::vector<PostedMessage> g_post_message_calls;
static int g_set_timer_calls = 0;
static int g_kill_timer_calls = 0;
static int g_set_layered_calls = 0;
static POINT g_cursor{0, 0};
static bool g_lbutton_down = false;

static BOOL IsWindow(HWND hwnd) {
  g_is_window_calls.push_back(hwnd);
  return g_live_hwnds.count(hwnd) != 0 ? 1 : 0;
}

static LONG_PTR GetWindowLongPtrW(HWND hwnd, int index) {
  assert(index == GWL_EXSTYLE);
  return g_ex_styles[hwnd];
}

static LONG_PTR SetWindowLongPtrW(HWND hwnd, int index, LONG_PTR val) {
  assert(index == GWL_EXSTYLE);
  LONG_PTR prev = g_ex_styles[hwnd];
  g_ex_styles[hwnd] = val;
  return prev;
}

static BOOL SetLayeredWindowAttributes(HWND, COLORREF, BYTE, DWORD) {
  ++g_set_layered_calls;
  return 1;
}

static UINT_PTR SetTimer(HWND, UINT_PTR id, UINT, void (*)(HWND, UINT, UINT_PTR, DWORD)) {
  ++g_set_timer_calls;
  return id;
}

static BOOL KillTimer(HWND, UINT_PTR) {
  ++g_kill_timer_calls;
  return 1;
}

static BOOL GetCursorPos(POINT* pt) {
  *pt = g_cursor;
  return 1;
}

static BOOL PtInRect(const RECT* r, POINT pt) {
  return (pt.x >= r->left && pt.x < r->right && pt.y >= r->top && pt.y < r->bottom) ? 1 : 0;
}

static SHORT GetAsyncKeyState(int vk) {
  assert(vk == VK_LBUTTON);
  return g_lbutton_down ? static_cast<SHORT>(0x8000) : 0;
}

static BOOL ScreenToClient(HWND hwnd, POINT* pt) {
  g_screen_to_client_calls.push_back(hwnd);
  pt->x -= 10;
  pt->y -= 20;
  return 1;
}

static BOOL PostMessageW(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
  g_post_message_calls.push_back({hwnd, msg, wparam, lparam});
  return 1;
}

namespace zan {
namespace {
"""
            + timer_block
            + r"""
}  // namespace
"""
            + fn_block
            + r"""
}  // namespace zan

int main() {
  using namespace zan;
  HWND kOverlay = reinterpret_cast<HWND>(uintptr_t{0x00101000u});
  HWND kLocalChild = reinterpret_cast<HWND>(uintptr_t{0x00202000u});
  void* kRemoteChild = MakeWinRemoteNativeHandle(7);
  assert(IsWinRemoteNativeHandle(kRemoteChild));
  assert(!IsWinRemoteNativeHandle(kLocalChild));
  assert(!IsWinRemoteNativeHandle(kOverlay));

  g_live_hwnds.insert(kOverlay);
  g_live_hwnds.insert(kLocalChild);
  const LONG_PTR kOrigEx = 0x00000008L;
  g_ex_styles[kOverlay] = kOrigEx;
  views::Widget widget{kOverlay};

  // 1. Remote 'ZANR' handle: overlay still toggles click-through, but child
  //    must NEVER be passed to IsWindow / ScreenToClient / PostMessageW.
  g_is_window_calls.clear();
  g_screen_to_client_calls.clear();
  g_post_message_calls.clear();
  g_set_timer_calls = 0;
  g_kill_timer_calls = 0;
  g_set_layered_calls = 0;
  g_cursor = POINT{500, 500};  // outside [100, 300) x [100, 300)
  g_lbutton_down = false;

  assert(SetWindowPointerGatePlatform(&widget, kRemoteChild, 100, 100, 200, 200));
  assert(g_set_timer_calls == 1);
  assert(g_ex_styles[kOverlay] == (kOrigEx | WS_EX_LAYERED | WS_EX_TRANSPARENT));
  assert(g_set_layered_calls == 1);

  // Move cursor outside again and fire timer tick: still zero Win32 calls on kRemoteChild.
  g_cursor = POINT{520, 540};
  OnboardingPointerGateTimerProc(kOverlay, WM_TIMER, kZanOnboardingPointerGateTimerId, 0);
  for (HWND h : g_is_window_calls) {
    assert(!IsWinRemoteNativeHandle(h));
  }
  assert(g_screen_to_client_calls.empty());
  assert(g_post_message_calls.empty());

  // Move cursor inside gate: click-through must turn off.
  g_cursor = POINT{150, 150};
  OnboardingPointerGateTimerProc(kOverlay, WM_TIMER, kZanOnboardingPointerGateTimerId, 0);
  assert(g_ex_styles[kOverlay] == kOrigEx);

  // Clear gate.
  assert(SetWindowPointerGatePlatform(&widget, kRemoteChild, 0, 0, 0, 0));
  assert(g_kill_timer_calls == 1);
  assert(g_ex_styles[kOverlay] == kOrigEx);

  // 2. Real local HWND: preserves click-through AND IsWindow / ScreenToClient / PostMessageW.
  g_is_window_calls.clear();
  g_screen_to_client_calls.clear();
  g_post_message_calls.clear();
  g_set_timer_calls = 0;
  g_kill_timer_calls = 0;
  g_cursor = POINT{500, 500};

  assert(SetWindowPointerGatePlatform(&widget, kLocalChild, 100, 100, 200, 200));
  assert(g_set_timer_calls == 1);
  assert(g_ex_styles[kOverlay] == (kOrigEx | WS_EX_LAYERED | WS_EX_TRANSPARENT));
  bool saw_local_child_is_window = false;
  for (HWND h : g_is_window_calls) {
    if (h == kLocalChild) saw_local_child_is_window = true;
  }
  assert(saw_local_child_is_window);
  assert(g_screen_to_client_calls.size() == 1 && g_screen_to_client_calls[0] == kLocalChild);
  assert(g_post_message_calls.size() == 1);
  assert(g_post_message_calls[0].hwnd == kLocalChild);
  assert(g_post_message_calls[0].msg == WM_MOUSEMOVE);
  assert(g_post_message_calls[0].wparam == 0);
  assert(g_post_message_calls[0].lparam == MAKELPARAM(490, 480));

  // Unchanged cursor does not re-post WM_MOUSEMOVE.
  OnboardingPointerGateTimerProc(kOverlay, WM_TIMER, kZanOnboardingPointerGateTimerId, 0);
  assert(g_post_message_calls.size() == 1);

  // Moved cursor outside forwards updated client coordinates.
  g_cursor = POINT{510, 520};
  OnboardingPointerGateTimerProc(kOverlay, WM_TIMER, kZanOnboardingPointerGateTimerId, 0);
  assert(g_screen_to_client_calls.size() == 2 && g_screen_to_client_calls[1] == kLocalChild);
  assert(g_post_message_calls.size() == 2);
  assert(g_post_message_calls[1].lparam == MAKELPARAM(500, 500));

  // Moving cursor inside restores ex-style and stops forwarding.
  g_cursor = POINT{150, 150};
  OnboardingPointerGateTimerProc(kOverlay, WM_TIMER, kZanOnboardingPointerGateTimerId, 0);
  assert(g_ex_styles[kOverlay] == kOrigEx);
  assert(g_post_message_calls.size() == 2);

  // Clear gate.
  assert(SetWindowPointerGatePlatform(&widget, kLocalChild, 0, 0, 0, 0));
  assert(g_kill_timer_calls == 1);
  return 0;
}
"""
        )
        mock_headers = {
            "base/callback_list.h": (
                "namespace base {\n"
                "class CallbackListSubscription {};\n"
                "}  // namespace base\n"
            ),
            "base/functional/callback_forward.h": (
                "namespace base {\n"
                "class RepeatingClosure {};\n"
                "template <class T> class RepeatingCallback {};\n"
                "}  // namespace base\n"
            ),
        }
        compile_and_run(
            harness,
            "win_remote_pointer_gate_asan",
            include_overlay=True,
            mock_headers=mock_headers,
            sanitize=True,
        )
        compile_and_run(
            harness,
            "win_remote_pointer_gate_nosan",
            include_overlay=True,
            mock_headers=mock_headers,
            sanitize=False,
        )

    def test_remote_fallback_and_switch_contracts(self):
        switches_h = (ZAN / "zan_switches.h").read_text(encoding="utf-8")
        sidebar_cc = (ZAN / "zan_invar_sidebar.cc").read_text(encoding="utf-8")
        # 1. Windows switches and policy helpers are wired (--zan-gpu-lib removed).
        for sym in (
            "kZanRemoteLibSwitch",
            "HasExplicitInvarLibSwitch",
            "HasExplicitRemoteLibSwitch",
        ):
            self.assertIn(sym, switches_h)
            self.assertIn(sym, SWITCHES_CC)
        self.assertNotIn("kZanGpuLibSwitch", switches_h)
        self.assertNotIn("kZanGpuLibSwitch", SWITCHES_CC)
        split_cc = (ZAN / "zan_invar_split_header.cc").read_text(encoding="utf-8")
        toolbar_cc = (ZAN / "zan_invar_top_toolbar.cc").read_text(encoding="utf-8")
        self.assertNotIn("auto* owner = std::exchange(loader_, nullptr)", split_cc)
        self.assertNotIn("auto* owner = std::exchange(loader_, nullptr)", toolbar_cc)
        self.assertIn("ShouldSkipLegacyWinPrewarm(remote_env)", LOADER_CC)
        self.assertIn("ShouldLogWinRemoteStartupDisabled(env)", REMOTE_WIN_CC)
        self.assertIn("RegisterWinRemoteFallbackCallback(", REMOTE_WIN_H)
        self.assertIn("RegisterWinRemoteFallbackCallback(", REMOTE_WIN_CC)
        # 2. All persistent and transient Windows UI hosts subscribe to fallback.
        for name in (
            "zan_shell_view.cc",
            "zan_invar_top_toolbar.cc",
            "zan_invar_split_header.cc",
            "zan_empty_ntp_controller.cc",
            "zan_little_zan.cc",
            "zan_overlay_widget.cc",
            "zan_peek_rail_widget.cc",
            "zan_toast_widget.cc",
            "zan_space_tip_widget.cc",
            "zan_drag_card_widget.cc",
            "zan_download_flight_widget.cc",
        ):
            src = (ZAN / name).read_text(encoding="utf-8")
            self.assertIn(
                "RegisterWinRemoteFallbackCallback(",
                src,
                f"{name} must subscribe to runtime remote fallback",
            )
        # 4. Sidebar uses SurfaceLoader() rather than ForSidebar() for live surface ops.
        self.assertIn("ReattachLocalAfterRemoteFallback()", sidebar_cc)
        self.assertIn("ZanInvarLoader* ZanInvarSidebar::SurfaceLoader() const", sidebar_cc)
        self.assertNotIn("ZanInvarLoader::ForSidebar()->detach()", sidebar_cc)
        self.assertNotIn("ZanInvarLoader::ForSidebar()->push_snapshot()", sidebar_cc)
        self.assertNotIn("ZanInvarLoader::ForSidebar()->set_insets()", sidebar_cc)

    def test_production_win_switches_resolution(self):
        # Compile the exact #if BUILDFLAG(IS_WIN) switch resolution block from zan_switches.cc.
        win_block_start = SWITCHES_CC.index("#if BUILDFLAG(IS_WIN)\nbool HasExplicitInvarLibSwitch()")
        win_block_end = SWITCHES_CC.index("\n#endif\n\n}  // namespace zan", win_block_start)
        win_block = SWITCHES_CC[win_block_start + len("#if BUILDFLAG(IS_WIN)\n"):win_block_end]
        harness = (
            r"""
#include <algorithm>
#include <cassert>
#include <map>
#include <string>

#include "chrome/browser/ui/zan/zan_remote_win_policy.h"

namespace base {
enum { DIR_EXE = 1 };
struct FilePath {
  std::string value;
  FilePath() = default;
  explicit FilePath(std::string v) : value(std::move(v)) {}
  FilePath AppendASCII(const std::string& name) const {
    return FilePath(value + "/" + name);
  }
  bool empty() const { return value.empty(); }
};
struct CommandLine {
  std::map<std::string, std::string> switches;
  static CommandLine* current;
  static const CommandLine* ForCurrentProcess() { return current; }
  bool HasSwitch(const char* name) const { return switches.count(name) != 0; }
  FilePath GetSwitchValuePath(const char* name) const {
    auto it = switches.find(name);
    return it == switches.end() ? FilePath() : FilePath(it->second);
  }
};
CommandLine* CommandLine::current = nullptr;
struct PathService {
  static bool ok;
  static std::string exe_dir;
  static bool Get(int key, FilePath* out) {
    if (!ok || key != DIR_EXE) return false;
    *out = FilePath(exe_dir);
    return true;
  }
};
bool PathService::ok = true;
std::string PathService::exe_dir = "C:/Zan";
bool PathExists(const FilePath& p) { return !p.empty(); }
}  // namespace base

namespace zan {
inline constexpr char kZanInvarLibSwitch[] = "zan-invar-lib";
inline constexpr char kZanRemoteLibSwitch[] = "zan-remote-lib";
inline constexpr char kZanWinRemoteGpuSwitch[] = "zan-win-remote-gpu";
inline constexpr char kDisableZanWinRemoteGpuSwitch[] = "disable-zan-win-remote-gpu";
inline bool IsShellEnabled() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  return !cmd || !cmd->HasSwitch("disable-zan-shell");
}
inline bool IsWinRemoteGpuExplicitlyEnabled() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  return cmd && cmd->HasSwitch(kZanWinRemoteGpuSwitch) &&
         !cmd->HasSwitch(kDisableZanWinRemoteGpuSwitch);
}
inline bool IsWinRemoteGpuExplicitlyDisabled() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  return cmd && cmd->HasSwitch(kDisableZanWinRemoteGpuSwitch);
}
"""
            + win_block
            + r"""
}  // namespace zan

int main() {
  using namespace zan;
  base::CommandLine cmd;
  base::CommandLine::current = &cmd;

  // 1. Default DIR_EXE resolution when no override switches are passed.
  assert(!HasExplicitInvarLibSwitch());
  assert(!HasExplicitRemoteLibSwitch());
  assert(GetRemoteLibraryPath().value == "C:/Zan/zan_remote.dll");
  assert(GetGpuReplayLibraryPath().value == "C:/Zan/zan_invar_gpu.dll");

  // 2. --zan-remote-lib overrides default remote path, while GetGpuReplayLibraryPath()
  //    always resolves DIR_EXE/zan_invar_gpu.dll (no --zan-gpu-lib override).
  cmd.switches[kZanRemoteLibSwitch] = "D:/cand/zan_remote.dll";
  cmd.switches["zan-gpu-lib"] = "D:/cand/zan_invar_gpu.dll";
  assert(HasExplicitRemoteLibSwitch());
  assert(GetRemoteLibraryPath().value == "D:/cand/zan_remote.dll");
  assert(GetGpuReplayLibraryPath().value == "C:/Zan/zan_invar_gpu.dll");

  // 3. --zan-invar-lib alone sets local_lib_override = true and disables default remote.
  cmd.switches.clear();
  cmd.switches[kZanInvarLibSwitch] = "D:/cand/zan_invar_shell.dll";
  assert(HasExplicitInvarLibSwitch());
  assert(!HasExplicitRemoteLibSwitch());
  {
    WinRemoteEnvConfig env;
    env.default_enabled = true;
    env.gpu_compositing_available = true;
    env.dlls_available = true;
    env.explicit_enable = IsWinRemoteGpuExplicitlyEnabled();
    env.local_lib_override = HasExplicitInvarLibSwitch() &&
                             !HasExplicitRemoteLibSwitch() &&
                             !env.explicit_enable;
    assert(env.local_lib_override);
    assert(EvaluateWinRemoteGate(env) == WinRemoteFallbackReason::kDisabledBySwitch);
    assert(!ShouldSkipLegacyWinPrewarm(env));
  }

  // 4. --zan-invar-lib + --zan-remote-lib clears local_lib_override.
  cmd.switches[kZanRemoteLibSwitch] = "D:/cand/zan_remote.dll";
  {
    WinRemoteEnvConfig env;
    env.default_enabled = true;
    env.gpu_compositing_available = true;
    env.dlls_available = true;
    env.explicit_enable = IsWinRemoteGpuExplicitlyEnabled();
    env.local_lib_override = HasExplicitInvarLibSwitch() &&
                             !HasExplicitRemoteLibSwitch() &&
                             !env.explicit_enable;
    assert(!env.local_lib_override);
    assert(EvaluateWinRemoteGate(env) == WinRemoteFallbackReason::kNone);
    assert(ShouldSkipLegacyWinPrewarm(env));
  }

  // 5. Missing DIR_EXE returns empty path when switch is absent.
  cmd.switches.clear();
  base::PathService::ok = false;
  assert(GetRemoteLibraryPath().empty());
  assert(GetGpuReplayLibraryPath().empty());
  return 0;
}
"""
        )
        compile_and_run(
            harness,
            "win_remote_switches_asan",
            include_overlay=True,
            sanitize=True,
        )

    def test_production_runtime_trip_fallback_remount(self):
        # Extract production FinishTrip(), ResetGpu() fallback layer cleanup,
        # ZanInvarSidebar::ReattachLocalAfterRemoteFallback(), and
        # ZanShellView::OnWinRemoteFallback() and run under ASan/UBSan with:
        # - Separate remote (sid >= 1000) and local (sid < 1000) loaders asserting
        #   ZERO cross-DLL surface ID mixups
        # - Multi-window persistent hosts + window destroyed inside callback (no UAF)
        # - Lazy invar_texture_view_ creation when IsWinTextureEmbedEnabled()
        # - Transient popups detaching on their original remote loader
        sidebar_cc = (ZAN / "zan_invar_sidebar.cc").read_text(encoding="utf-8")
        reattach_start = sidebar_cc.index("bool ZanInvarSidebar::ReattachLocalAfterRemoteFallback() {")
        reattach_end = sidebar_cc.index("\n#endif\n\nvoid ZanInvarSidebar::OnHostBoundsChanged()", reattach_start)
        reattach_src = sidebar_cc[reattach_start:reattach_end]

        on_fb_start = SHELL_VIEW_CC.index("void ZanShellView::OnWinRemoteFallback() {")
        on_fb_end = SHELL_VIEW_CC.index("\n}\n", on_fb_start) + 2
        on_fb_src = SHELL_VIEW_CC[on_fb_start:on_fb_end]

        finish_start = REMOTE_WIN_CC.index("  void FinishTrip() {")
        finish_end = REMOTE_WIN_CC.index("  void Rebind(", finish_start)
        finish_src = REMOTE_WIN_CC[finish_start:finish_end]

        reset_gpu_start = REMOTE_WIN_CC.index("  void ResetGpu() {")
        reset_gpu_end = REMOTE_WIN_CC.index("  static int Packet(", reset_gpu_start)
        reset_gpu_src = REMOTE_WIN_CC[reset_gpu_start:reset_gpu_end]

        reply_start = sidebar_cc.index("void ZanInvarSidebar::Reply(")
        reply_end = sidebar_cc.index("\nnamespace {\n// Whether the window's chrome is dark", reply_start)
        reply_src = sidebar_cc[reply_start:reply_end]

        harness = (
            r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <functional>
#include <iostream>
#include <list>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#define LOG(sev) std::cerr
#define BUILDFLAG(x) 0
#define IS_MAC 0

namespace base {
struct CallbackListSubscription {
  std::function<void()> cancel;
  CallbackListSubscription() = default;
  explicit CallbackListSubscription(std::function<void()> c) : cancel(std::move(c)) {}
  CallbackListSubscription(CallbackListSubscription&& o) noexcept : cancel(std::move(o.cancel)) {
    o.cancel = nullptr;
  }
  CallbackListSubscription& operator=(CallbackListSubscription&& o) noexcept {
    if (this != &o) {
      if (cancel) cancel();
      cancel = std::move(o.cancel);
      o.cancel = nullptr;
    }
    return *this;
  }
  ~CallbackListSubscription() {
    if (cancel) cancel();
  }
};

// Matches Chromium base::RepeatingClosureList semantics: safe against
// unsubscribing self OR other entries (including destroying another subscriber)
// during Notify().
class RepeatingClosureList {
 public:
  struct Node {
    std::function<void()> cb;
    bool alive = true;
  };
  CallbackListSubscription Add(std::function<void()> cb) {
    auto node = std::make_shared<Node>(Node{std::move(cb), true});
    nodes_.push_back(node);
    std::weak_ptr<Node> weak = node;
    return CallbackListSubscription([weak] {
      if (auto n = weak.lock()) {
        n->alive = false;
        n->cb = nullptr;
      }
    });
  }
  void Notify() {
    std::vector<std::shared_ptr<Node>> snapshot = nodes_;
    for (auto& n : snapshot) {
      if (n->alive && n->cb) {
        n->cb();
      }
    }
    nodes_.erase(
        std::remove_if(nodes_.begin(), nodes_.end(),
                       [](const std::shared_ptr<Node>& n) { return !n->alive; }),
        nodes_.end());
  }

 private:
  std::vector<std::shared_ptr<Node>> nodes_;
};

template <class T>
struct WeakPtr {
  T* ptr = nullptr;
  explicit operator bool() const { return ptr != nullptr; }
  T* operator->() const { return ptr; }
};
template <class T>
struct WeakPtrFactory {
  T* owner;
  explicit WeakPtrFactory(T* o) : owner(o) {}
  WeakPtr<T> GetWeakPtr() { return WeakPtr<T>{owner}; }
};
template <class R, class T, class... Args>
std::function<void()> BindRepeating(R (T::*fn)(Args...), WeakPtr<T> self) {
  return [fn, self] {
    if (self) (self.operator->()->*fn)();
  };
}
}  // namespace base

namespace cc {
static int g_frame_observer_clears = 0;
void SetZanFrameObserver(void* p) {
  assert(p == nullptr);
  ++g_frame_observer_clears;
}
}  // namespace cc

struct FakeLayer {
  FakeLayer* parent_layer = nullptr;
  std::vector<FakeLayer*> children;
  FakeLayer* parent() const { return parent_layer; }
  void Add(FakeLayer* child) {
    child->parent_layer = this;
    children.push_back(child);
  }
  void Remove(FakeLayer* child) {
    child->parent_layer = nullptr;
    children.erase(std::remove(children.begin(), children.end(), child), children.end());
  }
};

namespace base {
struct Value {
  std::string text;
  explicit Value(std::string s = "true") : text(std::move(s)) {}
  explicit Value(bool b) : text(b ? "true" : "false") {}
};
std::optional<std::string> WriteJson(const Value& v) { return v.text; }
}  // namespace base

struct ZanInvarLoader {
  bool is_remote = false;
  bool loaded = true;
  int32_t next_sid = 1;
  std::vector<int32_t> attached_sids;
  std::vector<int32_t> detached_sids;
  std::vector<int32_t> insets_sids;
  std::vector<int32_t> snapshot_sids;
  std::vector<int32_t> native_view_sids;
  std::vector<std::pair<int32_t, uint64_t>> reply_calls;

  static ZanInvarLoader* g_local;
  static ZanInvarLoader* g_remote;
  static bool g_remote_active;

  static ZanInvarLoader* Get() { return g_local; }
  static ZanInvarLoader* RemoteIfLoaded() {
    return (g_remote_active && g_remote && g_remote->loaded) ? g_remote : nullptr;
  }

  void AssertSidOwnership(int32_t sid) const {
    if (is_remote) {
      assert(sid >= 1000 && "LOCAL surface ID passed to REMOTE loader!");
    } else {
      assert(sid > 0 && sid < 1000 && "REMOTE surface ID passed to LOCAL loader!");
    }
  }

  bool is_loaded() const { return loaded; }
  bool EnsureLoaded() {
    loaded = true;
    return true;
  }
  bool HasCompositedSidebarSupport() const { return false; }

  auto attach() {
    return [this](const char*, size_t, int, const void*, void*) -> int32_t {
      int32_t sid = next_sid++;
      AssertSidOwnership(sid);
      attached_sids.push_back(sid);
      return sid;
    };
  }
  auto attach_composited() {
    return [this](const char*, size_t, const void*, void*, void (*)()) -> int32_t {
      return attach()("sidebar", 7, 0, nullptr, nullptr);
    };
  }
  auto detach() {
    return [this](int32_t sid) {
      AssertSidOwnership(sid);
      detached_sids.push_back(sid);
    };
  }
  auto native_view() {
    return [this](int32_t sid) -> void* {
      AssertSidOwnership(sid);
      native_view_sids.push_back(sid);
      return reinterpret_cast<void*>(static_cast<uintptr_t>(sid));
    };
  }
  auto set_insets() {
    return [this](int32_t sid, double, double) {
      AssertSidOwnership(sid);
      insets_sids.push_back(sid);
    };
  }
  auto set_sidebar_corners() {
    return [this](int32_t sid, float, float) { AssertSidOwnership(sid); };
  }
  auto push_snapshot() {
    return [this](int32_t sid) {
      AssertSidOwnership(sid);
      snapshot_sids.push_back(sid);
    };
  }
  auto invoke_reply() {
    return [this](int32_t sid, uint64_t rid, int, const char*, uint32_t) {
      AssertSidOwnership(sid);
      reply_calls.emplace_back(sid, rid);
    };
  }
};

ZanInvarLoader* ZanInvarLoader::g_local = nullptr;
ZanInvarLoader* ZanInvarLoader::g_remote = nullptr;
bool ZanInvarLoader::g_remote_active = true;

static int g_sync_remote_layer_clears = 0;
static int g_detach_native_view_calls = 0;
static bool g_texture_embed_enabled = true;
static void* g_focused_native_view = nullptr;
static std::vector<void*> g_focus_restored_views;

bool InvarNativeViewHasFocusPlatform(void* nv) {
  return nv != nullptr && nv == g_focused_native_view;
}
void FocusInvarNativeViewPlatform(void*, void* nv) {
  g_focused_native_view = nv;
  g_focus_restored_views.push_back(nv);
}

struct FakeWidget {
  bool active = true;
  bool IsActive() const { return active; }
};
struct FakeHostView {
  FakeWidget widget;
  FakeWidget* GetWidget() { return &widget; }
};

void SyncRemoteLayer(ZanInvarLoader* loader, int32_t sid, void* layer, int) {
  if (layer == nullptr) {
    loader->AssertSidOwnership(sid);
    ++g_sync_remote_layer_clears;
  }
}
void DetachInvarNativeViewPlatform(void*, void*) { ++g_detach_native_view_calls; }
bool IsWinTextureEmbedEnabled() { return g_texture_embed_enabled; }

struct ZanWinVsyncPump {
  int unregister_calls = 0;
  static ZanWinVsyncPump* Get() {
    static ZanWinVsyncPump pump;
    return &pump;
  }
  void UnregisterSurface(uint64_t) { ++unregister_calls; }
};

struct ZanOverlayWidget {
  static bool ReclaimHiddenFor(ZanInvarLoader*) { return false; }
  void SetInvarSidebar(void*) {}
};
struct ZanToastWidget {
  static bool ReclaimOneToast() { return false; }
};
struct SnapshotGate {
  int resets = 0;
  void Reset() { ++resets; }
};

static const int g_vtable = 0;
const int& GetHostVtable() { return g_vtable; }

struct ZanInvarSidebar {
  ZanInvarLoader* owner_ = nullptr;
  int32_t surface_id_ = -1;
  bool attached_to_host_view_ = true;
  FakeHostView host_view_storage_;
  FakeHostView* host_view_ = &host_view_storage_;
  bool composited_corners_ = false;
  std::optional<int> composed_;
  bool flyout_visual_cleared_ = false;
  uint64_t surface_instance_ = 1;
  uint64_t mount_gen_ = 1;
  std::string window_id_ = "win";
  float flyout_top_corner_radius_dip_ = 0.f;
  float flyout_bottom_corner_radius_dip_ = 0.f;
  double top_inset_ = 10.0;
  double leading_inset_ = 4.0;
  SnapshotGate snapshot_gate_;
  int on_added_calls = 0;
  int host_bounds_calls = 0;
  int push_snapshot_calls = 0;
  bool attach_should_fail = false;

  static void OnComposedThunk() {}
  bool OnAddedToWidget() {
    ++on_added_calls;
    attached_to_host_view_ = true;
    return !attach_should_fail;
  }
  void SyncAllOpenTabFavicons() {}
  void PrefetchStoredFavicons() {}
  void OnHostBoundsChanged() { ++host_bounds_calls; }
  void PushSnapshot() {
    ++push_snapshot_calls;
    if (owner_ && surface_id_ > 0) owner_->push_snapshot()(surface_id_);
  }
  void Reply(int32_t target_surface_id, uint64_t req_id, bool ok, const base::Value& value);
  void ReplyForMount(int32_t target_surface_id, uint64_t expected_mount_gen,
                     uint64_t req_id, bool ok, const base::Value& value);
  bool ReattachLocalAfterRemoteFallback();
};
"""
            + reattach_src
            + "\n"
            + reply_src
            + r"""

struct TextureViewStub {
  bool bounds_set = false;
  bool blur_cb_set = false;
  void SetBoundsRect(int) { bounds_set = true; }
  void SetBlurCallback(std::function<void()>) { blur_cb_set = true; }
};

static int g_refresh_toolbar_calls = 0;
static int g_set_top_toolbar_visible_calls = 0;
void RefreshTopToolbar(void*) { ++g_refresh_toolbar_calls; }
void SetTopToolbarVisible(void*, bool) { ++g_set_top_toolbar_visible_calls; }
void UnregisterShortcutHandler(void*, int) {}
void UnregisterToastHandler(void*, int) {}

struct ZanShellView {
  base::CallbackListSubscription win_remote_fallback_sub_;
  std::unique_ptr<TextureViewStub> invar_texture_view_;
  std::unique_ptr<ZanInvarSidebar> invar_sidebar_;
  std::unique_ptr<ZanOverlayWidget> overlay_;
  std::unique_ptr<ZanOverlayWidget> mru_switcher_;
  void* browser_ = reinterpret_cast<void*>(0xBEEF);
  int shortcut_token_ = 0;
  int toast_handler_token_ = 0;
  bool needs_fallback_toolbar_ = false;
  int sync_insets_calls = 0;
  int sync_flyout_calls = 0;
  base::WeakPtrFactory<ZanShellView> weak_factory_{this};
  std::function<void()> on_extra_fallback_side_effect;

  void EnsureWinTextureView() {
    if (!invar_texture_view_ && IsWinTextureEmbedEnabled()) {
      invar_texture_view_ = std::make_unique<TextureViewStub>();
    }
  }
  int GetContentsBounds() const { return 1; }
  void* GetWidget() const { return reinterpret_cast<void*>(0xCAFE); }
  void DismissSidebarInlinePopovers() {}
  void DismissSidebarTransientPopovers() {}
  void SyncInsets() { ++sync_insets_calls; }
  void SyncWinFlyoutTextureHost() { ++sync_flyout_calls; }
  void OnWinRemoteFallback();
};
"""
            + on_fb_src
            + r"""

struct TransientPopup {
  ZanInvarLoader* owner_ = nullptr;
  int32_t sid_ = -1;
  base::CallbackListSubscription sub_;
  bool closed = false;
  void OnWinRemoteFallback() {
    sub_ = {};
    if (sid_ > 0 && owner_ && owner_->is_loaded()) {
      owner_->detach()(sid_);
    }
    sid_ = -1;
    owner_ = nullptr;
    closed = true;
  }
};

struct FakeRemoteHost {
  bool trip_notified_ = false;
  bool receipts_ = true;
  bool in_tick_ = false, pacing_settling_ = false, wake_pending_ = false;
  bool wake_immediate_ = false, connecting_ = false;
  std::optional<uint64_t> deferred_rebuild_epoch_;
  struct Timer { void Stop() {} } timer_;
  struct Replies { void Clear() {} } replies_;
  struct Provider { void RemoveObserver(void*) {} };
  std::unique_ptr<Provider> provider_;
  struct Channel { void RemoveObserver(void*) {} };
  std::unique_ptr<Channel> channel_;
  std::unique_ptr<int> images_;
  std::vector<int> skipped_;
  struct Policy { bool fallen_back = true; bool is_fallen_back() const { return fallen_back; } } policy_;
  struct Surf {
    FakeLayer layer;
    struct Watch { void reset() {} } watch;
    struct Vis { void Reset() {} } visibility;
    struct Pool { void Clear() {} } pool;
    struct EncodeRetry { void Reset() {} } encode_retry;
    int binding = 0;
    int parked_serial = 0;
    std::optional<int> parked_cancel;
    int flow = 0;
    int draw_verify = 0;
    bool resizing = false, unbinding = false, dirty = false;
    void ReleaseShowLock() {}
    void ResetWatch() {}
    void Clear() {}
  };
  std::map<int, Surf> surfaces_;
  std::map<int, int> top_resize_passthrough_dip_;
  std::map<int, int> input_views_;
  std::map<int, int> ax_trees_;
  struct { void clear() {} } ax_tree_pending_sync_;
  std::map<int, int> ime_states_;
  std::vector<int> detached_input_views;
  base::RepeatingClosureList fallback_callbacks_;
  struct GpuDataObs { void Reset() {} } gpu_data_observation_;
  void DetachVsync() {}
"""
            + reset_gpu_src
            + r"""
  void DetachView(int id) {
    detached_input_views.push_back(id);
    input_views_.erase(id);
  }
"""
            + finish_src
            + r"""
};

int main() {
  ZanInvarLoader local;
  local.is_remote = false;
  local.loaded = false;
  local.next_sid = 1;
  ZanInvarLoader remote;
  remote.is_remote = true;
  remote.loaded = true;
  remote.next_sid = 1001;
  ZanInvarLoader::g_local = &local;
  ZanInvarLoader::g_remote = &remote;
  ZanInvarLoader::g_remote_active = true;

  FakeRemoteHost host;
  FakeLayer root_layer;
  host.surfaces_[1001] = FakeRemoteHost::Surf{};
  host.surfaces_[1002] = FakeRemoteHost::Surf{};
  root_layer.Add(&host.surfaces_[1001].layer);
  root_layer.Add(&host.surfaces_[1002].layer);
  host.input_views_[1001] = 1;
  host.input_views_[1002] = 1;
  host.input_views_[1003] = 1;
  host.ax_trees_[1001] = 1;
  host.ime_states_[1001] = 1;

  // Window A: starts in remote mode (invar_texture_view_ == nullptr, sidebar on remote sid 1001)
  // and currently holds focus.
  auto win_a = std::make_unique<ZanShellView>();
  win_a->invar_sidebar_ = std::make_unique<ZanInvarSidebar>();
  win_a->invar_sidebar_->owner_ = &remote;
  win_a->invar_sidebar_->surface_id_ = remote.attach()("sidebar", 7, 0, nullptr, nullptr);
  assert(win_a->invar_sidebar_->surface_id_ == 1001);
  const uint64_t win_a_remote_gen = win_a->invar_sidebar_->mount_gen_;
  g_focused_native_view = remote.native_view()(1001);

  // Window B: second persistent window on remote sid 1002 (NOT focused).
  auto win_b = std::make_unique<ZanShellView>();
  win_b->invar_sidebar_ = std::make_unique<ZanInvarSidebar>();
  win_b->invar_sidebar_->owner_ = &remote;
  win_b->invar_sidebar_->surface_id_ = remote.attach()("sidebar", 7, 0, nullptr, nullptr);
  assert(win_b->invar_sidebar_->surface_id_ == 1002);

  // Window C: third persistent window that gets DESTROYED during callback notification
  // (verifying safe unsubscription & zero UAF under ASan/UBSan).
  auto win_c = std::make_unique<ZanShellView>();
  win_c->invar_sidebar_ = std::make_unique<ZanInvarSidebar>();
  win_c->invar_sidebar_->owner_ = &remote;
  win_c->invar_sidebar_->surface_id_ = remote.attach()("sidebar", 7, 0, nullptr, nullptr);
  assert(win_c->invar_sidebar_->surface_id_ == 1003);

  // Transient popup on remote sid 1004.
  auto popup = std::make_unique<TransientPopup>();
  popup->owner_ = &remote;
  popup->sid_ = remote.attach()("overlay", 7, 0, nullptr, nullptr);
  assert(popup->sid_ == 1004);

  // Register callbacks: Window A runs, then a closer destroys Window C before Window C's
  // callback fires, then Window B and popup run.
  win_a->win_remote_fallback_sub_ = host.fallback_callbacks_.Add(
      [&] { win_a->OnWinRemoteFallback(); });
  auto killer_sub = host.fallback_callbacks_.Add([&] {
    // Destroy Window C mid-notification! Must detach its remote surface cleanly
    // and cancel its subscription so Window C's callback does NOT UAF.
    if (win_c) {
      remote.detach()(win_c->invar_sidebar_->surface_id_);
      win_c.reset();
    }
  });
  win_c->win_remote_fallback_sub_ = host.fallback_callbacks_.Add([raw_c = win_c.get()] {
    assert(false && "Destroyed Window C callback must NEVER fire (UAF guard)");
    raw_c->OnWinRemoteFallback();
  });
  win_b->win_remote_fallback_sub_ = host.fallback_callbacks_.Add(
      [&] { win_b->OnWinRemoteFallback(); });
  popup->sub_ = host.fallback_callbacks_.Add(
      [&] { popup->OnWinRemoteFallback(); });

  // Simulate runtime TripFallback -> RemoteIfLoaded() becomes nullptr, then FinishTrip().
  ZanInvarLoader::g_remote_active = false;
  host.FinishTrip();

  // Second FinishTrip() must be an idempotent no-op.
  host.FinishTrip();

  // Assertions:
  // 1. Remote layers were removed from root_layer and surfaces_/input_views_ cleared.
  assert(root_layer.children.empty());
  assert(host.surfaces_.empty());
  assert(host.input_views_.empty());
  assert(host.ax_trees_.empty());
  assert(host.ime_states_.empty());
  assert(host.detached_input_views.size() == 3);
  assert(cc::g_frame_observer_clears == 1);

  // 2. Original remote loader received exact detach for all 4 remote surface IDs.
  assert(remote.detached_sids.size() == 4);
  for (int32_t expected : {1001, 1002, 1003, 1004}) {
    assert(std::find(remote.detached_sids.begin(), remote.detached_sids.end(), expected) !=
           remote.detached_sids.end());
  }

  // 3. Local loader was loaded on demand and received exact attach + set_insets + push_snapshot
  //    for the 2 surviving persistent windows (A and B), with ZERO remote IDs ever passed.
  assert(local.loaded);
  assert(local.attached_sids.size() == 2);
  assert(local.insets_sids.size() == 2);
  assert(local.snapshot_sids.size() == 2);
  assert(local.detached_sids.empty());
  assert(win_a->invar_sidebar_->owner_ == &local);
  assert(win_a->invar_sidebar_->surface_id_ == 1);
  assert(win_b->invar_sidebar_->owner_ == &local);
  assert(win_b->invar_sidebar_->surface_id_ == 2);

  // 4. invar_texture_view_ was lazily created on both surviving windows.
  assert(win_a->invar_texture_view_ && win_a->invar_texture_view_->bounds_set &&
         win_a->invar_texture_view_->blur_cb_set);
  assert(win_b->invar_texture_view_ && win_b->invar_texture_view_->bounds_set &&
         win_b->invar_texture_view_->blur_cb_set);
  assert(win_a->sync_insets_calls == 1 && win_a->sync_flyout_calls == 1);
  assert(win_b->sync_insets_calls == 1 && win_b->sync_flyout_calls == 1);
  assert(win_a->invar_sidebar_->on_added_calls == 1);
  assert(win_a->invar_sidebar_->host_bounds_calls == 1);
  assert(win_a->invar_sidebar_->push_snapshot_calls == 1);
  assert(g_refresh_toolbar_calls == 2);

  // 5. Window C was destroyed cleanly with no UAF; transient popup closed cleanly.
  assert(win_c == nullptr);
  assert(popup->closed && popup->owner_ == nullptr && popup->sid_ == -1);

  // 6. Focus preservation: ONLY Window A (which had focus before fallback) restored focus
  //    to its new local native view (sid 1); unfocused Window B did NOT steal focus.
  assert(g_focus_restored_views.size() == 1);
  assert(g_focus_restored_views[0] == reinterpret_cast<void*>(uintptr_t{1}));

  // 7. Non-macOS Reply + stale async reply guard (P0 + P1):
  //    (a) Stale reply from old remote mount_gen is DROPPED for all surfaces (0/4).
  for (int32_t sid : {1, 2, 3, 4}) {
    win_a->invar_sidebar_->ReplyForMount(sid, win_a_remote_gen, 70 + sid, true, base::Value(true));
  }
  assert(local.reply_calls.empty());
  //    (b) Default local mode (!IS_MAC): sidebar (sid=1) + overlay (sid=2) +
  //        Empty NTP (sid=3) + flyout texture (sid=4) ALL deliver 4/4 via Reply().
  for (int32_t sid : {1, 2, 3, 4}) {
    win_a->invar_sidebar_->Reply(sid, 80 + sid, true, base::Value(true));
  }
  assert(local.reply_calls.size() == 4);
  for (size_t i = 0; i < 4; ++i) {
    assert(local.reply_calls[i].first == static_cast<int32_t>(i + 1));
    assert(local.reply_calls[i].second == 81 + i);
  }
  local.reply_calls.clear();
  //    (c) Current mount_gen via ReplyForMount delivers 4/4 on local loader.
  for (int32_t sid : {1, 2, 3, 4}) {
    win_a->invar_sidebar_->ReplyForMount(sid, win_a->invar_sidebar_->mount_gen_, 90 + sid, true, base::Value(true));
  }
  assert(local.reply_calls.size() == 4);
  return 0;
}
"""
        )
        compile_and_run(
            harness,
            "win_remote_trip_fallback_remount_asan",
            include_overlay=True,
            sanitize=True,
        )
        compile_and_run(
            harness,
            "win_remote_trip_fallback_remount_nosan",
            include_overlay=True,
            sanitize=False,
        )

    def test_production_r2_regressions_raw_ptr_top_toolbar_little_zan_empty_ntp(self):
        # Compile production snippets for:
        # 1. P0: ZanInvarSplitHeader::Release with a non-pointer raw_ptr<T> class
        #    (verifies no `auto* owner = std::exchange(loader_, nullptr)` regression).
        # 2. P1/P2: LittleZan::NativeBar/ReplyIfCurrent/DetachBar/OnWinRemoteFallback
        #    (verifies mount_gen_ drops stale queued tasks & replies, null owner_ never
        #    derefs on failed local attach, and focus is restored only when had_focus).
        # 3. P2: ZanInvarTopToolbar::OnWinRemoteFallback with separate weak_ & alive_weak_
        #    (verifies Release(false) invalidating weak_ does NOT kill fallback recovery).
        # 4. P2: ZanEmptyNtpController::OnWinRemoteFallback
        #    (verifies cached snapshot is preserved across SyncMount->Unmount and focus
        #    is never stolen when NTP did not hold focus before fallback).
        split_cc = (ZAN / "zan_invar_split_header.cc").read_text(encoding="utf-8")
        split_rel_start = split_cc.index("  void Release() {")
        split_rel_end = split_cc.index("\n#if BUILDFLAG(IS_WIN)\n  void OnWinRemoteFallback()", split_rel_start)
        split_rel_src = split_cc[split_rel_start:split_rel_end]

        toolbar_cc = (ZAN / "zan_invar_top_toolbar.cc").read_text(encoding="utf-8")
        tb_fb_start = toolbar_cc.index("  void OnWinRemoteFallback() {")
        tb_fb_end = toolbar_cc.index("\n#endif\n\n  base::WeakPtr<BrowserWindowInterface>", tb_fb_start)
        tb_fb_src = toolbar_cc[tb_fb_start:tb_fb_end]

        ntp_cc = (ZAN / "zan_empty_ntp_controller.cc").read_text(encoding="utf-8")
        ntp_fb_start = ntp_cc.index("void ZanEmptyNtpController::OnWinRemoteFallback() {")
        ntp_fb_end = ntp_cc.index("\n#endif\n\nbool ZanEmptyNtpController::OwnsView()", ntp_fb_start)
        ntp_fb_src = ntp_cc[ntp_fb_start:ntp_fb_end]
        # Extract production pending_initial_focus_ expressions independently from
        # AttachTexture()'s body and SyncMount()'s body (kills M7a if either is broken).
        attach_body = ntp_cc[
            ntp_cc.index("bool ZanEmptyNtpController::AttachTexture()") : ntp_cc.index(
                "void ZanEmptyNtpController::RemoveTexture("
            )
        ]
        ntp_attach_focus_start = attach_body.index("  pending_initial_focus_ =")
        ntp_attach_focus_end = attach_body.index(";\n", ntp_attach_focus_start) + 2
        ntp_attach_focus_src = attach_body[ntp_attach_focus_start:ntp_attach_focus_end]

        sync_body = ntp_cc[
            ntp_cc.index("void ZanEmptyNtpController::SyncMount()") : ntp_cc.index(
                "bool ZanEmptyNtpController::Unmount("
            )
        ]
        ntp_sync_focus_start = sync_body.index("  pending_initial_focus_ =")
        ntp_sync_focus_end = sync_body.index(";\n", ntp_sync_focus_start) + 2
        ntp_sync_focus_src = sync_body[ntp_sync_focus_start:ntp_sync_focus_end]

        # Q1-Q7 contract checks: remaining sidebar async reply paths bind mount_gen_ and use ReplyForMount.
        sidebar_cc = (ZAN / "zan_invar_sidebar.cc").read_text(encoding="utf-8")
        arc_block = sidebar_cc[
            sidebar_cc.index("arc_import_->Handle(") : sidebar_cc.index("std::move(open_tabs_writer));")
        ]
        self.assertIn("&ZanInvarSidebar::ReplyForMount", arc_block)
        self.assertIn("mount_gen_", arc_block)
        copy_call_start = sidebar_cc.index('if (method == "copyCurrentUrl")')
        copy_call = sidebar_cc[copy_call_start : copy_call_start + 320]
        self.assertIn("OnCopyCurrentUrlFinished", copy_call)
        self.assertIn("mount_gen_", copy_call)
        copy_fn = sidebar_cc[
            sidebar_cc.index("void ZanInvarSidebar::OnCopyCurrentUrlFinished(") : sidebar_cc.index(
                "void ZanInvarSidebar::CancelPendingArchive("
            )
        ]
        self.assertIn("ReplyForMount(", copy_fn)
        self.assertNotIn("\n  Reply(", copy_fn)
        cancel_fn = sidebar_cc[
            sidebar_cc.index("void ZanInvarSidebar::CancelPendingArchive(") : sidebar_cc.index(
                "void ZanInvarSidebar::EnsurePendingModelObserved("
            )
        ]
        self.assertIn("ReplyForMount(pending.reply_surface_id, pending.mount_gen", cancel_fn)
        self.assertNotIn("\n  Reply(", cancel_fn)
        upd_fn = sidebar_cc[
            sidebar_cc.index("void ZanInvarSidebar::OnCheckForUpdatesFinished(") : sidebar_cc.index(
                "void ZanInvarSidebar::HandleSetDragRects("
            )
        ]
        self.assertIn("ReplyForMount(reply_surface_id, expected_mount_gen, req_id, true,", upd_fn)
        self.assertIn("ReplyForMount(reply_surface_id, expected_mount_gen, req_id, false,", upd_fn)
        self.assertNotIn("\n  Reply(", upd_fn)
        self.assertNotIn("\n    Reply(", upd_fn)
        self.assertIn("if (self->is_fallen_back()) return;", (ZAN / "zan_remote_gpu_win.cc").read_text(encoding="utf-8"))

        lz_cc = (ZAN / "zan_little_zan.cc").read_text(encoding="utf-8")
        lz_helpers_start = lz_cc.index("  uint64_t SurfaceKey() const {")
        lz_helpers_end = lz_cc.index("\n  void Layout() {", lz_helpers_start)
        lz_helpers_src = lz_cc[lz_helpers_start:lz_helpers_end]
        lz_handle_start = lz_cc.index("  void Handle(uint64_t mount_gen,")
        lz_handle_end = lz_cc.index("    Kick();\n", lz_handle_start) + len("    Kick();\n")
        lz_handle_guard_src = (
            lz_cc[lz_handle_start:lz_handle_end]
            + "    (void)method;\n    (void)json;\n    ++handle_calls;\n    ReplyIfCurrent(mount_gen, sid, request, true);\n  }\n"
        )

        harness = (
            r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#define BUILDFLAG(x) BUILDFLAG_##x
#define BUILDFLAG_IS_WIN 1
#define BUILDFLAG_IS_MAC 0
#define ZAN_INVAR_HOST_FLAG_UNHANDLED_KEY_CONSUMES 1

// Real non-pointer raw_ptr<T> model: `auto* x = std::exchange(ptr, nullptr)`
// MUST fail to compile, catching P0 regressions at compile time.
template <class T>
class raw_ptr {
 public:
  raw_ptr() = default;
  raw_ptr(std::nullptr_t) : ptr_(nullptr) {}
  raw_ptr(T* p) : ptr_(p) {}
  raw_ptr& operator=(T* p) { ptr_ = p; return *this; }
  raw_ptr& operator=(std::nullptr_t) { ptr_ = nullptr; return *this; }
  T* get() const { return ptr_; }
  T* operator->() const { return ptr_; }
  operator T*() const { return ptr_; }
  explicit operator bool() const { return ptr_ != nullptr; }
 private:
  T* ptr_ = nullptr;
};

namespace base {
struct CallbackListSubscription {};
struct DictValue {
  std::string payload;
  DictValue Clone() const { return *this; }
};
template <class T>
struct WeakPtr {
  T* ptr = nullptr;
  std::shared_ptr<bool> alive;
  explicit operator bool() const { return ptr != nullptr && alive && *alive; }
  T* get() const { return *this ? ptr : nullptr; }
};
template <class T>
struct WeakPtrFactory {
  T* owner;
  std::shared_ptr<bool> alive = std::make_shared<bool>(true);
  explicit WeakPtrFactory(T* o) : owner(o) {}
  ~WeakPtrFactory() { *alive = false; }
  WeakPtr<T> GetWeakPtr() { return WeakPtr<T>{owner, alive}; }
  void InvalidateWeakPtrs() {
    *alive = false;
    alive = std::make_shared<bool>(true);
  }
};
}  // namespace base

struct ZanInvarHostVtable {
  size_t struct_size;
  uint32_t flags;
  void (*invoke)(void*, uint64_t, const char*, uint32_t, const char*, uint32_t);
  void* drag_rects;
  int32_t (*unhandled_key)(void*, uint32_t, uint32_t);
};

struct ZanInvarLoader {
  bool loaded = true;
  bool fail_attach = false;
  int32_t next_sid = 1;
  int detach_calls = 0;
  int reply_calls = 0;
  static ZanInvarLoader* g_local;
  static ZanInvarLoader* Get() { return g_local; }
  bool is_loaded() const { return loaded; }
  auto attach_ex() {
    return [this](const char*, size_t, int, int, const void*, void*) -> int32_t {
      return fail_attach ? -1 : next_sid++;
    };
  }
  auto native_view() {
    return [](int32_t sid) -> void* {
      return reinterpret_cast<void*>(static_cast<uintptr_t>(sid));
    };
  }
  auto detach() {
    return [this](int32_t) { ++detach_calls; };
  }
  auto invoke_reply() {
    return [this](int32_t, uint64_t, int, const char*, uint32_t) { ++reply_calls; };
  }
};
ZanInvarLoader* ZanInvarLoader::g_local = nullptr;

static int g_focus_calls = 0;
static void* g_focused_nv = nullptr;
bool InvarNativeViewHasFocusPlatform(void* nv) { return nv != nullptr && nv == g_focused_nv; }
void FocusInvarNativeViewPlatform(void*, void* nv) {
  ++g_focus_calls;
  g_focused_nv = nv;
}
bool AttachInvarNativeViewPlatform(void*, void*, bool, uint64_t) { return true; }
void DetachInvarNativeViewPlatform(void*, void*) {}
void SyncRemoteLayer(ZanInvarLoader*, int, void*, int) {}
void SetInvarChildTopResizePassthroughDip(void*, int) {}
void SetWinChildHwndTopObstruction(const void*, const void*, bool) {}

struct ZanWinVsyncPump {
  static ZanWinVsyncPump* Get() { static ZanWinVsyncPump p; return &p; }
  void RegisterSurface(uint64_t, void*) {}
  void UnregisterSurface(uint64_t) {}
  void Kick(uint64_t) {}
};

// 1. P0 test: ZanInvarSplitHeader::Release with real non-pointer raw_ptr<ZanInvarLoader>.
namespace views {
struct NonClient { void InvalidateLayout() {} };
struct Widget {
  NonClient nc;
  void* GetNativeWindow() { return nullptr; }
  NonClient* non_client_view() { return &nc; }
};
}  // namespace views
struct BrowserView {
  static BrowserView* GetBrowserViewForNativeWindow(void*) { return nullptr; }
  void InvalidateLayout() {}
};

struct SplitHeaderHarness {
  struct BrowserWindowInterface {};
  views::Widget w;
  raw_ptr<ZanInvarLoader> loader_ = nullptr;
  base::CallbackListSubscription remote_fallback_sub_;
  uintptr_t obstruction_browser_key_ = 0;
  int surface_ = 1;
  void* host_ = reinterpret_cast<void*>(1);
  std::string last_;
  bool carried_ = false;
  base::WeakPtrFactory<SplitHeaderHarness> weak_{this};
  bool mounted() const { return surface_ > 0; }
  void EndPaneDrag() {}
  uint64_t Key() const { return 1; }
  views::Widget* GetWidget() { return &w; }
  void ResetSampling() {}
"""
            + split_rel_src
            + r"""
};

// 2. P2 test: ZanInvarTopToolbar::OnWinRemoteFallback with separate weak_ & alive_weak_.
static int g_toolbar_refresh_calls = 0;
void RefreshTopToolbar(void*) { ++g_toolbar_refresh_calls; }

struct TopToolbarHarness {
  struct Parent {
    int invalidates = 0;
    void InvalidateLayout() { ++invalidates; }
  } p;
  int browser_obj = 1;
  base::WeakPtrFactory<int> browser_factory{&browser_obj};
  base::WeakPtr<int> browser_ = browser_factory.GetWeakPtr();
  raw_ptr<ZanInvarLoader> loader_ = nullptr;
  base::CallbackListSubscription remote_fallback_sub_;
  int surface_ = 1001;
  base::WeakPtrFactory<TopToolbarHarness> weak_{this};
  base::WeakPtrFactory<TopToolbarHarness> alive_weak_{this};
  bool mounted() const { return surface_ > 0; }
  Parent* parent() { return &p; }
  void Release(bool) {
    surface_ = -1;
    loader_ = nullptr;
    // Matches production Release(): invalidates mount-scoped weak_, NOT alive_weak_!
    weak_.InvalidateWeakPtrs();
  }
"""
            + tb_fb_src
            + r"""
};

// 3. P2 test: ZanEmptyNtpController::OnWinRemoteFallback snapshot & focus.
struct ZanEmptyNtpController {
  base::CallbackListSubscription remote_fallback_sub_;
  raw_ptr<ZanInvarLoader> owner_ = nullptr;
  int32_t surface_id_ = 1001;
  uintptr_t native_view_ = 1001;
  std::optional<base::DictValue> cached_snapshot_;
  bool pending_initial_focus_ = false;
  bool remounting_after_fallback_ = false;
  bool fallback_had_focus_ = false;
  int push_forced_calls = 0;
  std::string last_pushed_payload;
  struct Host {
    struct W { bool active = true; bool IsActive() const { return active; } } w;
    W* GetWidget() { return &w; }
  } host_obj;
  Host* host_ = &host_obj;
  base::WeakPtrFactory<ZanEmptyNtpController> weak_factory_{this};
  base::WeakPtrFactory<ZanEmptyNtpController> alive_weak_{this};

  bool Unmount() {
    // Matches production Unmount(): invalidates mount-scoped weak_factory_, NOT alive_weak_!
    weak_factory_.InvalidateWeakPtrs();
    owner_ = nullptr;
    surface_id_ = -1;
    native_view_ = 0;
    cached_snapshot_.reset();
    return true;
  }
  void SyncMount() {
    // Production SyncMount() calls Unmount() first (wiping cached_snapshot_ and
    // invalidating weak_factory_), then sets pending_initial_focus_ using the
    // production expression extracted from AttachTexture()/SyncMount().
    if (!Unmount()) return;
    owner_ = ZanInvarLoader::Get();
    surface_id_ = 1;
    native_view_ = 1;
"""
            + ntp_sync_focus_src
            + r"""
  }
  void EvalAttachTextureFocus() {
"""
            + ntp_attach_focus_src
            + r"""
  }
  void PushCachedSnapshotLocked(bool force_push) {
    if (force_push && cached_snapshot_) {
      ++push_forced_calls;
      last_pushed_payload = cached_snapshot_->payload;
    }
  }
  void OnWinRemoteFallback();
};
"""
            + ntp_fb_src
            + r"""

// 4. P1/P2 test: LittleZan mount_gen_ + null owner_ + focus preservation.
static constexpr char kBarKind[] = "little_zan";
static constexpr int kLittleZanTopResizeDip = 4;
struct LittleZanHarness {
  struct Widget {
    bool closed = false;
    bool active = true;
    bool IsClosed() const { return closed; }
    bool IsActive() const { return active; }
  };
  std::unique_ptr<Widget> widget_ = std::make_unique<Widget>();
  void* bar_ = reinterpret_cast<void*>(0x10);
  raw_ptr<ZanInvarLoader> owner_ = nullptr;
  int32_t surface_ = -1;
  uint64_t mount_gen_ = 1;
  int url_edit_open_seq_ = 0;
  bool mounted_ = false;
  base::CallbackListSubscription remote_fallback_sub_;
  int layout_calls = 0;
  int push_calls = 0;
  int handle_calls = 0;
  int contents_obj = 1;
  int* contents_ = &contents_obj;
  bool BarAvailable() const { return ZanInvarLoader::Get()->is_loaded(); }
  bool ReclaimBarSlot() const { return false; }
  void Layout() { ++layout_calls; }
  void Push() { ++push_calls; }
  static void Invoke(void*, uint64_t, const char*, uint32_t, const char*, uint32_t) {}
  static int32_t UnhandledKey(void*, uint32_t, uint32_t) { return 0; }
"""
            + lz_helpers_src
            + "\n"
            + lz_handle_guard_src
            + r"""
};

int main() {
  ZanInvarLoader local;
  ZanInvarLoader remote;
  remote.next_sid = 1001;
  ZanInvarLoader::g_local = &local;

  // Test 1 (P0): SplitHeader::Release compiles with real raw_ptr<ZanInvarLoader> and detaches.
  {
    SplitHeaderHarness sh;
    sh.loader_ = &remote;
    sh.Release();
    assert(sh.loader_.get() == nullptr && remote.detach_calls == 1);
  }

  // Test 2 (P2): TopToolbar::OnWinRemoteFallback reaches InvalidateLayout + RefreshTopToolbar
  // even though Release(false) invalidates weak_.
  {
    TopToolbarHarness tb;
    tb.loader_ = &remote;
    tb.OnWinRemoteFallback();
    assert(tb.p.invalidates == 1);
    assert(g_toolbar_refresh_calls == 1);
  }

  // Test 3 (P2): Empty NTP preserves cached_snapshot_ across SyncMount->Unmount and
  // does NOT steal focus when window is active but NTP was unfocused.
  {
    g_focused_nv = nullptr;  // NTP NOT focused
    ZanEmptyNtpController ntp;
    ntp.owner_ = &remote;
    ntp.cached_snapshot_ = base::DictValue{"{\"spaces\":[1]}"};
    ntp.OnWinRemoteFallback();
    assert(ntp.owner_.get() == &local);
    assert(!ntp.pending_initial_focus_);
    assert(!ntp.remounting_after_fallback_);
    assert(!ntp.fallback_had_focus_);
    assert(ntp.push_forced_calls == 1 && ntp.last_pushed_payload == "{\"spaces\":[1]}");

    // When NTP DID have focus before fallback, pending_initial_focus_ IS restored.
    ZanEmptyNtpController ntp2;
    ntp2.owner_ = &remote;
    ntp2.native_view_ = 1002;
    g_focused_nv = reinterpret_cast<void*>(uintptr_t{1002});
    ntp2.cached_snapshot_ = base::DictValue{"{\"spaces\":[2]}"};
    ntp2.OnWinRemoteFallback();
    assert(ntp2.pending_initial_focus_);
    assert(!ntp2.remounting_after_fallback_);
    assert(!ntp2.fallback_had_focus_);
    assert(ntp2.push_forced_calls == 1 && ntp2.last_pushed_payload == "{\"spaces\":[2]}");

    // Independently verify AttachTexture()'s extracted pending_initial_focus_ expression
    // (kills M7a if AttachTexture() diverges from SyncMount()).
    ZanEmptyNtpController ntp_tex;
    ntp_tex.remounting_after_fallback_ = true;
    ntp_tex.fallback_had_focus_ = false;
    ntp_tex.EvalAttachTextureFocus();
    assert(!ntp_tex.pending_initial_focus_);
    ntp_tex.fallback_had_focus_ = true;
    ntp_tex.EvalAttachTextureFocus();
    assert(ntp_tex.pending_initial_focus_);
  }

  // Test 4 (P1/P2): LittleZan mount_gen_ + null owner_ + focus preservation + Handle() guard.
  {
    // (a) Local attach fails -> owner_ is nullptr -> NativeBar() returns nullptr (no crash),
    //     stale ReplyIfCurrent and queued Handle() from old mount_gen_ are dropped.
    g_focus_calls = 0;
    g_focused_nv = reinterpret_cast<void*>(uintptr_t{1001});
    local.fail_attach = true;
    LittleZanHarness lz;
    lz.owner_ = &remote;
    lz.surface_ = 1001;
    lz.mounted_ = true;
    const uint64_t old_gen = lz.mount_gen_;
    lz.OnWinRemoteFallback();
    assert(lz.owner_.get() == nullptr && lz.surface_ == -1 && !lz.mounted_);
    assert(lz.NativeBar() == nullptr);
    lz.ReplyIfCurrent(old_gen, 1001, 55, true);
    lz.Handle(old_gen, 1001, 55, "copyUrl", "{}");
    assert(lz.handle_calls == 0 && local.reply_calls == 0 && remote.reply_calls == 0);

    // (b) Local attach succeeds & reuses surface_ == 1: stale mount_gen_ Handle()/ReplyIfCurrent
    //     are dropped, mismatched sid is dropped, and current mount_gen_ + sid executes.
    local.fail_attach = false;
    LittleZanHarness lz2;
    lz2.owner_ = &remote;
    lz2.surface_ = 1;  // Same numeric ID as local will allocate!
    lz2.mounted_ = true;
    lz2.url_edit_open_seq_ = 3;
    const uint64_t old_gen2 = lz2.mount_gen_;
    g_focused_nv = reinterpret_cast<void*>(uintptr_t{1});
    lz2.OnWinRemoteFallback();
    assert(lz2.owner_.get() == &local && lz2.surface_ == 1 && lz2.mounted_);
    assert(lz2.mount_gen_ != old_gen2);
    assert(lz2.url_edit_open_seq_ == 0);
    assert(g_focus_calls == 1);
    lz2.Handle(old_gen2, 1, 56, "copyUrl", "{}");
    lz2.Handle(lz2.mount_gen_, 99, 57, "copyUrl", "{}");
    assert(lz2.handle_calls == 0 && local.reply_calls == 0);
    lz2.Handle(lz2.mount_gen_, 1, 58, "copyUrl", "{}");
    assert(lz2.handle_calls == 1 && local.reply_calls == 1);
  }
  return 0;
}
"""
        )
        compile_and_run(
            harness,
            "win_remote_r2_regressions_asan",
            include_overlay=True,
            sanitize=True,
        )

    def test_production_on_set_ime_cache_and_attach_replay(self):
        attach_start = REMOTE_WIN_CC.index("  bool AttachView(")
        attach_end = REMOTE_WIN_CC.index("  void SyncViewBounds(", attach_start)
        attach_src = REMOTE_WIN_CC[attach_start:attach_end]

        detach_start = REMOTE_WIN_CC.index("  void OnSurfaceDetached(")
        detach_end = REMOTE_WIN_CC.index("  void SetTopResizePassthroughDip(", detach_start)
        detach_src = REMOTE_WIN_CC[detach_start:detach_end]

        on_ime_start = REMOTE_WIN_CC.index("  static void OnSetIme(")
        on_ime_end = REMOTE_WIN_CC.index("  static int OnSetClipboard(", on_ime_start)
        on_ime_src = REMOTE_WIN_CC[on_ime_start:on_ime_end]

        harness = (
            r"""
#include <cassert>
#include <cstdint>
#include <map>
#include <memory>
#include <utility>

namespace base {
struct RepeatingClosure {};
template <class Fn, class Obj, class Arg>
RepeatingClosure BindRepeating(Fn, Obj, Arg) { return {}; }
template <class T> T* Unretained(T* p) { return p; }
}  // namespace base

namespace views {
struct Layer {
  void SetFillsBoundsOpaquely(bool) {}
};
struct NativeViewHost {
  Layer l;
  bool has_layer = false;
  std::unique_ptr<void, void(*)(void*)> owned{nullptr, +[](void*){}};
  Layer* layer() { return has_layer ? &l : nullptr; }
  void SetPaintToLayer() { has_layer = true; }
  int GetLocalBounds() const { return 0; }
  template <class T>
  T* AddChildView(std::unique_ptr<T> v) {
    T* raw = v.get();
    owned = {v.release(), +[](void* p) { delete static_cast<T*>(p); }};
    return raw;
  }
};
}  // namespace views

struct ZanRemoteWinApi {
  void (*detach)(int) = nullptr;
};

struct RemoteAxTree {
  bool empty() const { return true; }
};

struct ZanRemoteInputViewWin {
  int32_t sid;
  int ime_calls = 0;
  bool last_active = false;
  double last_x = 0, last_y = 0, last_w = 0, last_h = 0;
  ZanRemoteInputViewWin(int32_t s, const ZanRemoteWinApi*, bool, base::RepeatingClosure) : sid(s) {}
  void SetTopResizePassthroughDip(int) {}
  void SetBoundsRect(int) {}
  void SyncAxTree(const RemoteAxTree&) {}
  void SetImeState(bool active, double x, double y, double w, double h) {
    ++ime_calls;
    last_active = active;
    last_x = x; last_y = y; last_w = w; last_h = h;
  }
};

struct FakeApiPtr {
  ZanRemoteWinApi* ptr = nullptr;
  ZanRemoteWinApi* get() const { return ptr; }
  ZanRemoteWinApi* operator->() const { return ptr; }
  explicit operator bool() const { return ptr != nullptr; }
};

static int g_api_detach_calls = 0;
static void FakeApiDetach(int) { ++g_api_detach_calls; }

class RemoteHostWin {
 public:
  struct Policy {
    bool fallen_back = false;
    bool is_fallen_back() const { return fallen_back; }
  } policy_;
  struct RemoteImeState {
    bool active = false;
    double x = 0.0, y = 0.0, w = 0.0, h = 0.0;
  };
  FakeApiPtr api_;
  std::map<int32_t, ZanRemoteInputViewWin*> input_views_;
  std::map<int32_t, views::NativeViewHost*> input_hosts_;
  std::map<int32_t, int> top_resize_passthrough_dip_;
  std::map<int32_t, RemoteAxTree> ax_trees_;
  struct { void insert(int32_t) {} void erase(int32_t) {} } ax_tree_pending_sync_;
  std::map<int32_t, RemoteImeState> ime_states_;

  bool CanSyncAxTreeForSurface(int32_t) const { return true; }
  bool is_fallen_back() const { return policy_.is_fallen_back(); }
  void Schedule(int) {}
  void DetachView(int32_t sid) {
    input_views_.erase(sid);
    input_hosts_.erase(sid);
    top_resize_passthrough_dip_.erase(sid);
  }
  ZanRemoteInputViewWin* FindInputView(int32_t sid) const {
    auto it = input_views_.find(sid);
    return it != input_views_.end() ? it->second : nullptr;
  }
"""
            + attach_src
            + detach_src
            + on_ime_src
            + r"""
};

int main() {
  ZanRemoteWinApi api{FakeApiDetach};
  RemoteHostWin host;
  host.api_.ptr = &api;

  // 1. OnSetIme arrives BEFORE AttachView: cached and replayed on mount.
  RemoteHostWin::OnSetIme(&host, 2, 1, 56.0, 51.5, 2.0, 21.0, "", 0, 0, 0);
  assert(host.ime_states_.count(2) == 1 && host.ime_states_[2].active);
  views::NativeViewHost nvh;
  assert(host.AttachView(&nvh, 2, false));
  auto* v = host.FindInputView(2);
  assert(v && v->ime_calls == 1 && v->last_active && v->last_x == 56.0 && v->last_y == 51.5);

  // 2. Re-attaching (DetachView + AttachView) replays cached IME state onto new view.
  views::NativeViewHost nvh2;
  assert(host.AttachView(&nvh2, 2, false));
  auto* v2 = host.FindInputView(2);
  assert(v2 && v2->ime_calls == 1 && v2->last_active && v2->last_h == 21.0);

  // 3. OnSurfaceDetached clears ime_states_ so a reused sid never sees stale IME state.
  host.OnSurfaceDetached(2);
  assert(host.ime_states_.empty() && g_api_detach_calls == 1);
  views::NativeViewHost nvh3;
  assert(host.AttachView(&nvh3, 2, false));
  auto* v3 = host.FindInputView(2);
  assert(v3 && v3->ime_calls == 0);

  // 4. After fallback, OnSetIme ignores updates.
  host.policy_.fallen_back = true;
  RemoteHostWin::OnSetIme(&host, 3, 1, 1, 2, 3, 4, "", 0, 0, 0);
  assert(host.ime_states_.empty());
  return 0;
}
"""
        )
        compile_and_run(
            harness,
            "win_remote_on_set_ime_cache_replay",
            include_overlay=True,
            sanitize=True,
        )

    def test_production_tick_backoff_gate_and_reset_gpu(self):
        sched_start = REMOTE_WIN_CC.index("  void Schedule(int delay = 8) {")
        sched_end = REMOTE_WIN_CC.index("  ui::Compositor* FindVisibleCompositor(", sched_start)
        sched_src = REMOTE_WIN_CC[sched_start:sched_end]

        tick_start = REMOTE_WIN_CC.index("  void Tick() {")
        tick_end = REMOTE_WIN_CC.index("  void Connected(", tick_start)
        tick_src = REMOTE_WIN_CC[tick_start:tick_end]

        reset_start = REMOTE_WIN_CC.index("  void ResetGpu() {")
        reset_end = REMOTE_WIN_CC.index("  static int Packet(", reset_start)
        reset_src = REMOTE_WIN_CC[reset_start:reset_end]

        harness = (
            r"""
#include <cassert>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_remote_flow.h"
#include "chrome/browser/ui/zan/zan_remote_win_policy.h"

#define FROM_HERE 0

namespace base {
static int Milliseconds(int ms) { return ms; }
template <class... A>
int BindOnce(A&&...) { return 0; }
template <class T>
T* Unretained(T* p) { return p; }
}  // namespace base

namespace content {
struct GpuChannelFactory {
  void EstablishGpuChannel(int) {}
};
static GpuChannelFactory* GetGpuChannelEstablishFactory() {
  static GpuChannelFactory f;
  return &f;
}
}  // namespace content

namespace zan {
namespace {

static int64_t g_now = 1000;
static int64_t NowMsInt() { return g_now; }
static double NowMs() { return static_cast<double>(g_now); }

struct WinGpuState {
  bool compositing_available = true;
  WinAdapterLuid luid{1, 0};
};
struct Channel {
  bool IsLost() const { return false; }
  template <class T>
  void RemoveObserver(T*) {}
};
struct ChannelPtr {
  Channel c;
  bool on = true;
  explicit operator bool() const { return on; }
  Channel* operator->() { return &c; }
  Channel* get() { return &c; }
  void reset() { on = false; }
};
static WinGpuState QueryWinGpuState(Channel*) { return {}; }

struct Provider {
  template <class T>
  void AddObserver(T*) {}
  template <class T>
  void RemoveObserver(T*) {}
};
struct ProviderPtr {
  Provider p;
  bool on = true;
  explicit operator bool() const { return on; }
  Provider* operator->() { return &p; }
  void reset() { on = false; }
};
struct ImagesPtr {
  void reset() {}
};
struct Replies {
  void Clear() {}
};
struct Factory {
  ProviderPtr SharedMainThreadRasterContextProvider() { return {}; }
};
struct Compositor {
  Factory f;
  Factory* context_factory() { return &f; }
};
struct Lease {
  uint64_t serial = 0;
};
struct Api {
  int ticks = 0;
  void (*on_tick)() = nullptr;
  int tick(double) {
    ++ticks;
    if (on_tick) on_tick();
    return 1;
  }
  void retire(Lease, int) {}
};
struct Layer;
struct LayerParent {
  int removes = 0;
  void Remove(Layer*) { ++removes; }
};
struct Layer {
  Compositor comp;
  LayerParent parent_obj;
  bool has_parent = true;
  double dsf = 1.0;
  Compositor* GetCompositor() { return &comp; }
  LayerParent* parent() { return has_parent ? &parent_obj : nullptr; }
  double device_scale_factor() const { return dsf; }
};
struct Layout {
  bool empty = false;
  bool IsEmpty() const { return empty; }
};
struct Flow {
  bool b = false;
  bool busy() const { return b; }
};
struct Pool {
  void Clear() {}
};
struct Visibility {
  void Reset() {}
};
struct DrawVerify {};

struct SurfaceWin {
  Layer layer;
  Layout layout;
  Flow flow;
  Pool pool;
  Visibility visibility;
  DrawVerify draw_verify;
  std::unique_ptr<int> watch;
  Lease binding{1};
  uint64_t parked_serial = 0;
  std::optional<Lease> parked_cancel;
  WinRemoteEncodeRetryState encode_retry;
  bool can_show = true, visible = true, parked = false, dirty = false,
       resizing = false, preparing = false, unbinding = false;
  double scale = 1.0;
  void ObserveVisibility() {}
  bool CanProduceFrame() { return can_show; }
  bool NeedsBind() const { return dirty || resizing; }
  bool IsCloakedWaitingForFrame() const { return false; }
  void ReleaseShowLock(bool = false) {}
  void ReleasePreShowCloak() {}
  void ResetWatch() {}
  void Clear() {}
};

struct Timer {
  bool running = false;
  int64_t fire_at = 0;
  int starts = 0;
  int last_delay = -1;
  bool IsRunning() const { return running; }
  void Stop() { running = false; }
  template <class... A>
  void Start(int, int delay, A&&...) {
    running = true;
    fire_at = g_now + delay;
    last_delay = delay;
    ++starts;
  }
};

class RemoteHostWin {
 public:
  WinRemoteWinPolicy policy_;
  ChannelPtr channel_;
  ProviderPtr provider_;
  ImagesPtr images_;
  Replies replies_;
  Api api_s;
  Api* api_ = &api_s;
  Timer timer_;
  std::map<int, SurfaceWin> surfaces_;
  std::map<int32_t, int> top_resize_passthrough_dip_;
  std::vector<Lease> skipped_;
  bool retry_pending_ = false, connecting_ = false, wake_pending_ = false,
       wake_immediate_ = false, in_tick_ = false, pacing_settling_ = false,
       deferred_trip_reset_ = false;
  std::optional<uint64_t> deferred_rebuild_epoch_;
  std::map<int, int> rebinds_;
  int tick_calls = 0;

  void DetachVsync() {}
  void Lost() { assert(false); }
  void ApplyDecision(WinRemoteDecision) { assert(false); }
  void FinishRebuild(uint64_t) { assert(false); }
  void FinishTrip() {}
  void Connected(uint64_t, int) {}
  void Rebind(SurfaceWin& s, int id, bool show) {
    ++rebinds_[id];
    if (show) s.dirty = false;
  }
  void FlushDeferredAxTree(int32_t) {}
  void SubmitNext(SurfaceWin&) {}
  void SchedulePendingWake(SurfaceWin* = nullptr) {
    if (policy_.is_fallen_back() || !wake_pending_) return;
    Schedule(wake_immediate_ ? 0 : 16);
  }
"""
            + sched_src
            + tick_src.replace("  void Tick() {", "  void Tick() {\n    ++tick_calls;", 1)
            + reset_src
            + r"""
};

static RemoteHostWin* g_host = nullptr;

static int RunUntil(RemoteHostWin& h, int64_t until) {
  int fires = 0;
  while (h.timer_.running && h.timer_.fire_at <= until) {
    g_now = h.timer_.fire_at;
    h.timer_.running = false;
    h.Tick();
    ++fires;
    assert(fires < 100000 && "0ms spin");
  }
  g_now = until;
  return fires;
}

static void Arm(RemoteHostWin& h) {
  WinRemoteEnvConfig env{};
  env.explicit_enable = true;
  env.gpu_compositing_available = true;
  env.dlls_available = true;
  assert(h.policy_.EvaluateStart(env, {1, 0}).action == WinRemoteAction::kUseRemote);
}

}  // namespace
}  // namespace zan

int main() {
  using namespace zan;

  // S1: Lone failing surface; external Schedule(0) preempts the shared timer
  //     before Schedule(d). Tick() must NOT retry early, and must re-arm via
  //     the early (!can_tick) path for the remaining backoff delay.
  {
    g_now = 1000;
    RemoteHostWin h;
    Arm(h);
    auto& a = h.surfaces_[1];
    a.dirty = true;
    const int d = a.encode_retry.RecordFailure(g_now);
    assert(d == 16);
    h.Schedule(0);
    h.Schedule(d);
    assert(h.timer_.fire_at == 1000);
    assert(RunUntil(h, 1000) == 1);
    assert(h.rebinds_[1] == 0 && h.api_s.ticks == 0);
    assert(h.timer_.running && h.timer_.fire_at == 1016);
    assert(RunUntil(h, 1015) == 0 && h.rebinds_[1] == 0);
    RunUntil(h, 1016);
    assert(h.rebinds_[1] == 1);
  }

  // S2a: Failing surface at 200ms backoff while a healthy sibling refreshes at
  //      ~60fps: failing surface is never retried during the window, and retries
  //      once on schedule after expiry.
  {
    g_now = 5000;
    RemoteHostWin h;
    Arm(h);
    g_host = &h;
    auto& a = h.surfaces_[1];
    h.surfaces_[2];
    for (int i = 0; i < 5; ++i) a.encode_retry.RecordFailure(g_now);
    a.dirty = true;
    assert(a.encode_retry.DelayRemainingMs(g_now) == 200);
    h.api_s.on_tick = [] { g_host->wake_pending_ = true; };
    h.Schedule(0);
    const int fires = RunUntil(h, 5199);
    assert(h.rebinds_[1] == 0);
    assert(h.api_s.ticks == fires && fires >= 12 && fires <= 14);
    RunUntil(h, 5216);
    assert(h.rebinds_[1] == 1);
    g_host = nullptr;
  }

  // S2b: Failing surface in backoff + healthy sibling that ticks once and goes
  //      idle (wake_pending_ == false): bypasses (!can_tick) and relies strictly
  //      on the end-of-Tick() re-arm to schedule the failing surface's retry.
  {
    g_now = 7000;
    RemoteHostWin h;
    Arm(h);
    auto& a = h.surfaces_[1];
    h.surfaces_[2];
    for (int i = 0; i < 5; ++i) a.encode_retry.RecordFailure(g_now);
    a.dirty = true;
    assert(a.encode_retry.DelayRemainingMs(g_now) == 200);
    h.Schedule(0);
    assert(RunUntil(h, 7000) == 1);
    assert(h.api_s.ticks == 1);
    assert(h.rebinds_[1] == 0);
    assert(h.timer_.running && h.timer_.fire_at == 7200);
    assert(RunUntil(h, 7199) == 0 && h.rebinds_[1] == 0);
    RunUntil(h, 7200);
    assert(h.rebinds_[1] == 1);
  }

  // S3: Hidden failing surface bypasses backoff gate so unbind runs promptly.
  {
    g_now = 9000;
    RemoteHostWin h;
    Arm(h);
    auto& a = h.surfaces_[1];
    a.dirty = true;
    a.can_show = false;
    a.visible = false;
    a.encode_retry.RecordFailure(g_now);
    h.Schedule(0);
    RunUntil(h, 9000);
    assert(h.rebinds_[1] == 1 && !h.timer_.running);
  }

  // S4: Full 8-failure ladder driven by virtual timer: bounded total delay and
  //     exactly one retry per backoff window before breaker trips.
  {
    g_now = 20000;
    RemoteHostWin h;
    Arm(h);
    auto& a = h.surfaces_[1];
    const int64_t t0 = g_now;
    int retries = 0;
    for (;;) {
      a.dirty = true;
      const int d = a.encode_retry.RecordFailure(g_now);
      if (d == 0) break;
      h.Schedule(0);
      h.Schedule(d);
      const int before = h.rebinds_[1];
      RunUntil(h, g_now + d);
      assert(h.rebinds_[1] == before + 1);
      ++retries;
    }
    assert(retries == 7 && g_now - t0 == 16 + 32 + 64 + 128 + 200 * 3);
  }

  // S5: ResetGpu() clears encode_retry so a GPU rebuild does not inherit stale
  //     backoff or failure count from the previous device.
  {
    g_now = 30000;
    RemoteHostWin h;
    Arm(h);
    auto& a = h.surfaces_[1];
    for (int i = 0; i < 5; ++i) a.encode_retry.RecordFailure(g_now);
    assert(a.encode_retry.consecutive_failures == 5);
    assert(a.encode_retry.DelayRemainingMs(g_now) == 200);
    h.ResetGpu();
    assert(a.encode_retry.consecutive_failures == 0);
    assert(a.encode_retry.retry_after_ms == 0);
    assert(a.encode_retry.DelayRemainingMs(g_now) == 0);
    assert(a.dirty);
    h.channel_.on = true;
    h.Schedule(0);
    assert(RunUntil(h, 30000) == 1);
    assert(h.rebinds_[1] == 1);
    assert(a.encode_retry.RecordFailure(g_now) == 16);
  }

  return 0;
}
"""
        )
        compile_and_run(
            harness,
            "win_remote_tick_backoff_gate_reset_gpu_asan",
            include_overlay=True,
            sanitize=True,
        )

    def test_space_tip_and_remote_prewarm_cold_start(self):
        # Verify production kWinRemoteSurfaces includes ZAN_REMOTE_SPACE_TIP,
        # ZanInvarLoader::ForSurface grants ZAN_INVAR_CAP_SPACE_TIP (preventing
        # cold-start synchronous zan_invar_shell.dll load), and
        # StartWinPrewarmIfEligible() prewarms zan_remote.dll in remote mode
        # while gating child/headless launches before PathExists.
        k_surfaces = extract_slice(
            REMOTE_WIN_CC,
            "constexpr uint32_t kWinRemoteSurfaces =",
            "\nusing Action =",
        )
        for_surface_fn = extract_slice(
            REMOTE_WIN_CC,
            "ZanInvarLoader* ZanInvarLoader::ForSurface(std::string_view kind) {",
            "\nvoid PrepareRemoteLayer(",
        )
        is_gpu_disabled_fn = extract_slice(
            LOADER_CC,
            "bool IsWinGpuCompositingDisabled() {",
            "\nvoid MaybeStartWinInvarPrewarm()",
        )
        start_prewarm_fn = extract_slice(
            LOADER_CC,
            "void ZanInvarLoader::StartWinPrewarmIfEligible() {",
            "\nvoid ZanInvarLoader::RunWinPrewarmWorker(",
        )
        build_env_fn = extract_slice(
            SWITCHES_CC,
            "WinRemoteEnvConfig BuildWinRemoteEnvConfig(",
            "\nbase::FilePath GetRemoteLibraryPath()",
        )
        self.assertIn("ZAN_REMOTE_SPACE_TIP", k_surfaces)
        self.assertIn("ZAN_INVAR_CAP_SPACE_TIP", for_surface_fn)
        self.assertIn("BuildWinRemoteEnvConfig(", start_prewarm_fn)
        self.assertIn("IsWinGpuCompositingDisabled()", start_prewarm_fn)
        self.assertLess(
            start_prewarm_fn.index("ShouldStartWinInvarPrewarm(flags)"),
            start_prewarm_fn.index("ShouldSkipLegacyWinPrewarm(remote_env)"),
        )

        harness = (
            r"""
#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <map>
#include <memory>
#include <ranges>
#include <set>
#include <string>
#include <string_view>

#include "chrome/browser/ui/zan/zan_invar_abi.h"
#include "chrome/browser/ui/zan/zan_remote_api.h"
#include "chrome/browser/ui/zan/zan_remote_win_api.h"
#include "chrome/browser/ui/zan/zan_remote_win_policy.h"
#include "chrome/browser/ui/zan/zan_win_prewarm_policy.h"

using HANDLE = void*;
using BOOL = int;
static HANDLE g_fake_event = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(0x1234));
static HANDLE CreateEventW(void*, BOOL, BOOL, void*) { return g_fake_event; }
static void SetEvent(HANDLE) {}
#define TRUE 1
#define FALSE 0

namespace base {
struct FilePath {
  std::string v;
  FilePath() = default;
  explicit FilePath(std::string s) : v(std::move(s)) {}
  bool empty() const { return v.empty(); }
  const std::string& value() const { return v; }
};
struct CommandLine {
  std::map<std::string, std::string> switches;
  static CommandLine* current;
  static const CommandLine* ForCurrentProcess() { return current; }
  bool HasSwitch(const char* name) const { return switches.count(name) != 0; }
};
CommandLine* CommandLine::current = nullptr;
struct Lock {};
struct AutoLock { explicit AutoLock(Lock&) {} };
struct PlatformThreadHandle { int id = 0; };
struct PlatformThread {
  struct Delegate { virtual ~Delegate() = default; virtual void ThreadMain() = 0; };
  static int create_calls;
  static bool Create(size_t, Delegate*, PlatformThreadHandle* out) {
    ++create_calls;
    out->id = create_calls;
    return true;
  }
};
int PlatformThread::create_calls = 0;
static int g_path_exists_calls = 0;
static std::set<std::string> g_existing_paths;
bool PathExists(const FilePath& p) {
  ++g_path_exists_calls;
  return g_existing_paths.count(p.value()) != 0;
}
}  // namespace base

namespace content {
struct GpuDataManager {
  static bool initialized;
  static bool compositing_disabled;
  static bool Initialized() { return initialized; }
  static GpuDataManager* GetInstance() {
    static GpuDataManager inst;
    return &inst;
  }
  bool IsGpuCompositingDisabled() const { return compositing_disabled; }
};
bool GpuDataManager::initialized = false;
bool GpuDataManager::compositing_disabled = false;
}  // namespace content

namespace zan {
static void* MakeWinRemoteNativeHandleThunk(int32_t) { return nullptr; }
static void DetachWinRemoteSurfaceThunk(int32_t) {}

struct RemoteHostWin {
  bool started = true;
  bool fallen_back = false;
  ZanRemoteWinApi api = {};
  static RemoteHostWin& Get() { static RemoteHostWin inst; return inst; }
  const ZanRemoteWinApi* Start() { return started ? &api : nullptr; }
  bool is_fallen_back() const { return fallen_back; }
  bool receipts() const { return true; }
  bool lazy_boost_css() const { return true; }
  bool omnibox_delta() const { return true; }
  bool split_header() const { return true; }
  uint32_t ui_capabilities() const { return ZAN_INVAR_CAP_COLLAPSED_ICON_RAIL; }
};

class ZanInvarLoader {
 public:
  class WinPrewarmThreadDelegate : public base::PlatformThread::Delegate {
   public:
    WinPrewarmThreadDelegate(ZanInvarLoader* loader, base::FilePath path)
        : loader_(loader), path_(std::move(path)) {
      last_prewarm_path = path_.value();
    }
    void ThreadMain() override {}
    ZanInvarLoader* loader_;
    base::FilePath path_;
  };
  static std::string last_prewarm_path;
  static ZanInvarLoader* Get() { static ZanInvarLoader inst; return &inst; }
  static ZanInvarLoader* Remote() { static ZanInvarLoader inst; return &inst; }
  static ZanInvarLoader* ForSurface(std::string_view kind);
  void StartWinPrewarmIfEligible();
  bool is_loaded() const { return loaded_; }
  uint32_t capabilities() const { return capabilities_; }
  void ResetForTest() {
    attempted_ = loaded_ = false;
    capabilities_ = 0;
    prewarm_started_.store(false);
    prewarm_finished_.store(false);
    prewarm_cancel_requested_ = false;
    prewarm_done_event_ = nullptr;
    prewarm_thread_delegate_.reset();
  }

  bool attempted_ = false;
  bool loaded_ = false;
  uint32_t capabilities_ = 0;
  zan_invar_attach_fn attach_ = nullptr;
  zan_invar_attach_ex_fn attach_ex_ = nullptr;
  zan_invar_native_view_fn native_view_ = nullptr;
  zan_invar_push_snapshot_fn push_snapshot_ = nullptr;
  zan_invar_invoke_reply_fn invoke_reply_ = nullptr;
  zan_invar_set_insets_fn set_insets_ = nullptr;
  zan_invar_put_site_icon_fn put_site_icon_ = nullptr;
  zan_invar_detach_fn detach_ = nullptr;
  base::Lock prewarm_lock_;
  std::atomic<bool> prewarm_started_{false};
  std::atomic<bool> prewarm_finished_{false};
  bool prewarm_cancel_requested_ = false;
  base::PlatformThreadHandle prewarm_thread_handle_;
  std::unique_ptr<WinPrewarmThreadDelegate> prewarm_thread_delegate_;
  void* prewarm_done_event_ = nullptr;
};
std::string ZanInvarLoader::last_prewarm_path;

static bool IsShellEnabled() {
  return !base::CommandLine::ForCurrentProcess()->HasSwitch("disable-zan-shell");
}
static bool IsWinRemoteGpuExplicitlyEnabled() {
  const auto* c = base::CommandLine::ForCurrentProcess();
  return c->HasSwitch("zan-win-remote-gpu") && !c->HasSwitch("disable-zan-win-remote-gpu");
}
static bool IsWinRemoteGpuExplicitlyDisabled() {
  return base::CommandLine::ForCurrentProcess()->HasSwitch("disable-zan-win-remote-gpu");
}
static bool HasExplicitInvarLibSwitch() {
  return base::CommandLine::ForCurrentProcess()->HasSwitch("zan-invar-lib");
}
static bool HasExplicitRemoteLibSwitch() {
  return base::CommandLine::ForCurrentProcess()->HasSwitch("zan-remote-lib");
}
static base::FilePath GetRemoteLibraryPath() { return base::FilePath("C:/Zan/zan_remote.dll"); }
static base::FilePath GetGpuReplayLibraryPath() { return base::FilePath("C:/Zan/zan_invar_gpu.dll"); }
static base::FilePath GetInvarLibraryPath() { return base::FilePath("C:/Zan/zan_invar_shell.dll"); }
"""
            + is_gpu_disabled_fn
            + "\n"
            + build_env_fn
            + "\n"
            + k_surfaces
            + "\n"
            + for_surface_fn
            + "\n"
            + start_prewarm_fn
            + r"""
}  // namespace zan

int main() {
  using namespace zan;
  base::CommandLine cmd;
  base::CommandLine::current = &cmd;
  base::g_existing_paths = {"C:/Zan/zan_remote.dll", "C:/Zan/zan_invar_gpu.dll"};

  // 1. ForSurface("space_tip") routes to Remote() with ZAN_INVAR_CAP_SPACE_TIP,
  //    never touching legacy Get() when remote is active.
  ZanInvarLoader::Get()->ResetForTest();
  ZanInvarLoader::Remote()->ResetForTest();
  auto* tip_loader = ZanInvarLoader::ForSurface("space_tip");
  assert(tip_loader == ZanInvarLoader::Remote());
  assert((tip_loader->capabilities() & ZAN_INVAR_CAP_SPACE_TIP) != 0u);
  assert(!ZanInvarLoader::Get()->attempted_);

  // 2. Default browser launch (default_enabled=true) with DLLs present prewarms zan_remote.dll
  //    and BuildWinRemoteEnvConfig approves remote start.
  ZanInvarLoader::Get()->ResetForTest();
  ZanInvarLoader::last_prewarm_path.clear();
  base::PlatformThread::create_calls = 0;
  ZanInvarLoader::Get()->StartWinPrewarmIfEligible();
  assert(base::PlatformThread::create_calls == 1);
  assert(ZanInvarLoader::last_prewarm_path == "C:/Zan/zan_remote.dll");
  {
    WinRemoteWinPolicy p;
    auto env = BuildWinRemoteEnvConfig(GetRemoteLibraryPath(), GetGpuReplayLibraryPath(), true);
    assert(p.EvaluateStart(env, {1, 0}).action == WinRemoteAction::kUseRemote);
  }

  // 3. Explicit --zan-invar-lib override (without --zan-win-remote-gpu) prewarms zan_invar_shell.dll.
  cmd.switches.clear();
  cmd.switches["zan-invar-lib"] = "C:/Zan/zan_invar_shell.dll";
  ZanInvarLoader::Get()->ResetForTest();
  ZanInvarLoader::last_prewarm_path.clear();
  ZanInvarLoader::Get()->StartWinPrewarmIfEligible();
  assert(base::PlatformThread::create_calls == 2);
  assert(ZanInvarLoader::last_prewarm_path == "C:/Zan/zan_invar_shell.dll");

  // 3b. Explicit --zan-win-remote-gpu overrides --zan-invar-lib and prewarms zan_remote.dll.
  cmd.switches["zan-win-remote-gpu"] = "";
  ZanInvarLoader::Get()->ResetForTest();
  ZanInvarLoader::last_prewarm_path.clear();
  ZanInvarLoader::Get()->StartWinPrewarmIfEligible();
  assert(base::PlatformThread::create_calls == 3);
  assert(ZanInvarLoader::last_prewarm_path == "C:/Zan/zan_remote.dll");

  // 3c. Single-predicate check: before GpuDataManager initializes (prewarm),
  //     --disable-gpu / --disable-gpu-compositing force legacy prewarm; once
  //     GpuDataManager initializes, IsGpuCompositingDisabled() is the single
  //     source of truth even with zero CLI switches.
  content::GpuDataManager::initialized = false;
  content::GpuDataManager::compositing_disabled = false;
  for (const char* gpu_off : {"disable-gpu", "disable-gpu-compositing"}) {
    cmd.switches.clear();
    cmd.switches[gpu_off] = "";
    assert(IsWinGpuCompositingDisabled());
    ZanInvarLoader::Get()->ResetForTest();
    ZanInvarLoader::last_prewarm_path.clear();
    const int before = base::PlatformThread::create_calls;
    ZanInvarLoader::Get()->StartWinPrewarmIfEligible();
    assert(base::PlatformThread::create_calls == before + 1);
    assert(ZanInvarLoader::last_prewarm_path == "C:/Zan/zan_invar_shell.dll");
    WinRemoteWinPolicy p;
    auto env = BuildWinRemoteEnvConfig(GetRemoteLibraryPath(), GetGpuReplayLibraryPath(),
                                       !IsWinGpuCompositingDisabled());
    auto d = p.EvaluateStart(env, {1, 0});
    assert(d.action == WinRemoteAction::kFallbackToLegacy &&
           d.reason == WinRemoteFallbackReason::kGpuCompositingUnavailable);
  }
  cmd.switches.clear();
  content::GpuDataManager::initialized = true;
  content::GpuDataManager::compositing_disabled = true;
  assert(IsWinGpuCompositingDisabled());
  {
    ZanInvarLoader::Get()->ResetForTest();
    ZanInvarLoader::last_prewarm_path.clear();
    const int before = base::PlatformThread::create_calls;
    ZanInvarLoader::Get()->StartWinPrewarmIfEligible();
    assert(base::PlatformThread::create_calls == before + 1);
    assert(ZanInvarLoader::last_prewarm_path == "C:/Zan/zan_invar_shell.dll");
    WinRemoteWinPolicy p;
    auto env = BuildWinRemoteEnvConfig(GetRemoteLibraryPath(), GetGpuReplayLibraryPath(),
                                       !IsWinGpuCompositingDisabled());
    auto d = p.EvaluateStart(env, {1, 0});
    assert(d.action == WinRemoteAction::kFallbackToLegacy &&
           d.reason == WinRemoteFallbackReason::kGpuCompositingUnavailable);
  }
  content::GpuDataManager::initialized = false;
  content::GpuDataManager::compositing_disabled = false;

  // 4. --disable-zan-win-remote-gpu falls back to prewarming zan_invar_shell.dll.
  cmd.switches.clear();
  cmd.switches["disable-zan-win-remote-gpu"] = "";
  ZanInvarLoader::Get()->ResetForTest();
  ZanInvarLoader::last_prewarm_path.clear();
  const int before_disable = base::PlatformThread::create_calls;
  ZanInvarLoader::Get()->StartWinPrewarmIfEligible();
  assert(base::PlatformThread::create_calls == before_disable + 1);
  assert(ZanInvarLoader::last_prewarm_path == "C:/Zan/zan_invar_shell.dll");

  // 5. Missing remote DLLs falls back to prewarming zan_invar_shell.dll.
  cmd.switches.clear();
  base::g_existing_paths.clear();
  ZanInvarLoader::Get()->ResetForTest();
  ZanInvarLoader::last_prewarm_path.clear();
  const int before_missing = base::PlatformThread::create_calls;
  ZanInvarLoader::Get()->StartWinPrewarmIfEligible();
  assert(base::PlatformThread::create_calls == before_missing + 1);
  assert(ZanInvarLoader::last_prewarm_path == "C:/Zan/zan_invar_shell.dll");

  // 6. Child/headless/disabled-shell launches never touch PathExists or spawn prewarm.
  base::g_existing_paths = {"C:/Zan/zan_remote.dll", "C:/Zan/zan_invar_gpu.dll"};
  for (const char* blocker : {"type", "headless", "disable-zan-shell"}) {
    cmd.switches.clear();
    cmd.switches["zan-win-remote-gpu"] = "";
    cmd.switches[blocker] = "1";
    ZanInvarLoader::Get()->ResetForTest();
    const int before_create = base::PlatformThread::create_calls;
    const int before_exists = base::g_path_exists_calls;
    ZanInvarLoader::Get()->StartWinPrewarmIfEligible();
    assert(base::PlatformThread::create_calls == before_create);
    assert(base::g_path_exists_calls == before_exists);
  }

  // 7. Prewarm chose zan_remote.dll (no --disable-gpu), then Start() returns nullptr
  //    at runtime (e.g. hardware acceleration disabled in prefs / blocklisted GPU) ->
  //    ForSurface() falls back cleanly to legacy ZanInvarLoader::Get().
  cmd.switches.clear();
  ZanInvarLoader::Get()->ResetForTest();
  ZanInvarLoader::Remote()->ResetForTest();
  ZanInvarLoader::last_prewarm_path.clear();
  ZanInvarLoader::Get()->StartWinPrewarmIfEligible();
  assert(ZanInvarLoader::last_prewarm_path == "C:/Zan/zan_remote.dll");
  RemoteHostWin::Get().started = false;
  auto* fallback_loader = ZanInvarLoader::ForSurface("sidebar");
  assert(fallback_loader == ZanInvarLoader::Get());
  assert(ZanInvarLoader::Remote()->attempted_ && !ZanInvarLoader::Remote()->is_loaded());
  RemoteHostWin::Get().started = true;
  return 0;
}
"""
        )
        compile_and_run(
            harness,
            "win_remote_space_tip_prewarm_asan",
            include_overlay=True,
            sanitize=True,
        )

    def test_preshow_cloak_lifecycle(self):
        # Verify production SurfaceWin pre-show DWMWA_CLOAK helpers and
        # RemoteHostWin::Prepare / Park / Tick / Resolve / ResetGpu keep a
        # reused hidden HWND cloaked until Viz confirms presentation of a fresh
        # frame, while releasing fail-open on every abort/error/timeout path.
        surface_h = (ZAN / "zan_remote_surface_win.h").read_text(encoding="utf-8")
        cloak_helper = extract_slice(
            surface_h,
            "inline void SetWindowCloakedWin(",
            "\n// Per-surface layer,",
        )
        cloak_methods = extract_slice(
            surface_h,
            "  bool IsCloakedWaitingForFrame() const {",
            "\n  void OnCompositorVisibilityChanged(",
        )
        park_prepare_src = extract_slice(
            REMOTE_WIN_CC,
            "  void Park(int id) {",
            "\n  void Sync(int id,",
        )
        tick_src = extract_slice(
            REMOTE_WIN_CC,
            "  void Tick() {",
            "\n  void Connected(",
        )
        resolve_src = extract_slice(
            REMOTE_WIN_CC,
            "  void Resolve(Reply reply,",
            "\n  void Release(uint64_t buffer_id,",
        )
        reset_src = extract_slice(
            REMOTE_WIN_CC,
            "  void ResetGpu() {",
            "\n  static int Packet(",
        )

        self.assertIn("DWMWA_CLOAK", cloak_helper)
        self.assertIn("RequestSuccessfulPresentationTimeForNextFrame", cloak_methods)
        self.assertIn("EngagePreShowCloak", park_prepare_src)
        self.assertIn("ArmPreShowCloakUncloak", resolve_src)

        harness = (
            r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_remote_flow.h"
#include "chrome/browser/ui/zan/zan_remote_win_api.h"
#include "chrome/browser/ui/zan/zan_remote_win_policy.h"
#include "chrome/browser/ui/zan/zan_win_occlusion_policy.h"

using zan::kWinRemotePreShowCloakTimeoutMs;
using zan::ShouldEngageWinPreShowCloak;
using zan::ShouldHoldShowLockOnPrepare;
using zan::ShouldKeepPreShowCloakOnDirtyResolve;
using zan::ShouldReleasePreShowCloakAfterTick;
using zan::ShouldReleaseShowLockAfterPrepareTick;
using zan::ShouldReleaseShowLockOnUnbindDone;
using zan::WinRemoteAction;
using zan::WinRemoteDecision;
using zan::WinRemoteEncodeRetryState;
using zan::WinRemoteFallbackReason;
using zan::WinRemoteWinPolicy;

struct HWND__ { int id = 0; };
using HWND = HWND__*;
using BOOL = int;
using DWORD = uint32_t;
#define TRUE 1
#define FALSE 0
constexpr DWORD DWMWA_CLOAK = 13u;

static std::map<HWND, bool> g_valid_hwnds;
static std::map<HWND, bool> g_visible_hwnds;
static std::map<HWND, bool> g_iconic_hwnds;
static std::map<HWND, bool> g_cloaked;
static std::vector<std::string> g_cloak_log;
static std::vector<HWND> g_wake_log;

static BOOL IsWindow(HWND h) {
  auto it = g_valid_hwnds.find(h);
  return (it != g_valid_hwnds.end() && it->second) ? TRUE : FALSE;
}
static BOOL IsWindowVisible(HWND h) {
  auto it = g_visible_hwnds.find(h);
  return (it != g_visible_hwnds.end() && it->second) ? TRUE : FALSE;
}
static BOOL IsIconic(HWND h) {
  auto it = g_iconic_hwnds.find(h);
  return (it != g_iconic_hwnds.end() && it->second) ? TRUE : FALSE;
}
namespace zan {
inline void WakeNativeWindowOcclusionWin(HWND h) {
  g_wake_log.push_back(h);
}
}  // namespace zan
static long DwmSetWindowAttribute(HWND h, DWORD attr, const void* pv, size_t cb) {
  assert(attr == DWMWA_CLOAK && cb == sizeof(BOOL));
  const bool on = (*static_cast<const BOOL*>(pv) != 0);
  g_cloaked[h] = on;
  g_cloak_log.push_back("hwnd" + std::to_string(h->id) + ":" + (on ? "cloak" : "uncloak"));
  return 0;
}

#define FROM_HERE 0
namespace base {
inline int Milliseconds(int ms) { return ms; }
template <class T>
class WeakPtr {
 public:
  WeakPtr() = default;
  WeakPtr(std::shared_ptr<bool> alive, T* ptr) : alive_(std::move(alive)), ptr_(ptr) {}
  explicit operator bool() const { return alive_ && *alive_ && ptr_ != nullptr; }
  T* get() const { return (*this) ? ptr_ : nullptr; }
 private:
  std::shared_ptr<bool> alive_;
  T* ptr_ = nullptr;
};
template <class T>
class WeakPtrFactory {
 public:
  explicit WeakPtrFactory(T* ptr) : alive_(std::make_shared<bool>(true)), ptr_(ptr) {}
  ~WeakPtrFactory() { *alive_ = false; }
  WeakPtr<T> GetWeakPtr() { return WeakPtr<T>(alive_, ptr_); }
 private:
  std::shared_ptr<bool> alive_;
  T* ptr_ = nullptr;
};
template <class Fn, class Obj, class... Args>
std::function<void()> BindOnce(Fn fn, WeakPtr<Obj> weak, Args... args) {
  return [fn, weak, args...]() mutable {
    if (Obj* p = weak.get()) (p->*fn)(args...);
  };
}
template <class Obj, class Arg1, class Arg2>
auto BindOnce(void (Obj::*fn)(Arg1, const Arg2&), WeakPtr<Obj> weak, Arg1 a1) {
  return [fn, weak, a1](const Arg2& a2) {
    if (Obj* p = weak.get()) (p->*fn)(a1, a2);
  };
}
template <class Fn, class Obj, class... Args>
std::function<void()> BindOnce(Fn, Obj*, Args...) { return [] {}; }
template <class T> T* Unretained(T* p) { return p; }
struct OneShotTimer {
  bool running = false;
  int last_delay_ms = 0;
  std::function<void()> cb;
  bool IsRunning() const { return running; }
  void Stop() { running = false; cb = nullptr; }
  void Start(int, int delay_ms, std::function<void()> f) {
    running = true;
    last_delay_ms = delay_ms;
    cb = std::move(f);
  }
  void Fire() {
    if (!running) return;
    running = false;
    auto f = std::move(cb);
    if (f) f();
  }
};
}  // namespace base

namespace viz {
struct FrameTimingDetails {};
struct TransferableResource {
  enum class ResourceSource { kUI };
  enum class SynchronizationType { kGpuCommandsCompleted };
  SynchronizationType synchronization_type{};
  static TransferableResource Make(int, ResourceSource, auto) { return {}; }
};
}  // namespace viz

namespace gfx {
struct Size { int w = 100, h = 100; bool IsEmpty() const { return w <= 0 || h <= 0; } };
struct Rect {
  int x = 0, y = 0, w = 100, h = 100;
  Rect() = default;
  explicit Rect(Size s) : w(s.w), h(s.h) {}
  Size size() const { return {w, h}; }
};
}  // namespace gfx

namespace gpu {
struct SyncToken {
  bool verified = true;
  bool verified_flush() const { return verified; }
};
namespace mojom {
enum class ZanFrameAction { kDraw, kRelease, kUnbind };
}
}  // namespace gpu

namespace ui {
struct CompositorLock {
  int* active = nullptr;
  explicit CompositorLock(int* a) : active(a) { if (active) ++(*active); }
  ~CompositorLock() { if (active) --(*active); }
};
struct Compositor {
  bool visible = false;
  int active_locks = 0;
  std::vector<std::function<void(const viz::FrameTimingDetails&)>> present_cbs;
  bool IsVisible() const { return visible; }
  std::unique_ptr<CompositorLock> GetCompositorLock(void*, int) {
    return std::make_unique<CompositorLock>(&active_locks);
  }
  void RequestSuccessfulPresentationTimeForNextFrame(
      std::function<void(const viz::FrameTimingDetails&)> cb) {
    present_cbs.push_back(std::move(cb));
  }
  void FireNextPresent() {
    assert(!present_cbs.empty());
    auto cb = std::move(present_cbs.front());
    present_cbs.erase(present_cbs.begin());
    cb(viz::FrameTimingDetails{});
  }
};
}  // namespace ui

namespace views {
struct Widget { HWND hwnd = nullptr; };
inline HWND HWNDForWidget(Widget* w) { return w ? w->hwnd : nullptr; }
struct NativeViewHost {
  Widget* widget = nullptr;
  Widget* GetWidget() { return widget; }
};
}  // namespace views

using Action = gpu::mojom::ZanFrameAction;
using Lease = ZanRemoteLease;

struct Reply {
  Lease key;
  Action action;
  uint64_t buffer_id;
  bool retire_on_release;
};

struct FakeBuffer {
  uint64_t id = 1;
  Lease lease{};
  int image = 1;
  gpu::SyncToken token{true};
};

struct FakePool {
  FakeBuffer buf;
  FakeBuffer* FindInUse(uint64_t id, Lease) { return id == buf.id ? &buf : nullptr; }
  bool ReleaseBuffer(uint64_t, Lease, gpu::SyncToken) { return true; }
  void Clear() {}
};

struct FakeFlow {
  bool b = false;
  bool p = false;
  uint64_t ticket = 0;
  struct DoneFrame { uint8_t shade = 0; uint64_t ticket = 0; };
  bool busy() const { return b; }
  bool has_pending() const { return p; }
  void DiscardPending(auto) { p = false; }
  std::optional<DoneFrame> Finish(Lease) {
    if (!b) return std::nullopt;
    b = false;
    return DoneFrame{0, ticket};
  }
};

struct FakeParent {
  void Remove(void*) {}
};

struct FakeLayer {
  ui::Compositor* comp = nullptr;
  FakeParent parent_obj;
  FakeParent* parent_ptr = &parent_obj;
  bool layer_visible = false;
  float scale = 1.0f;
  int resource_sets = 0;
  ui::Compositor* GetCompositor() { return comp; }
  FakeParent* parent() { return parent_ptr; }
  bool IsVisible() const { return layer_visible; }
  float device_scale_factor() const { return scale; }
  void SetBounds(gfx::Rect) {}
  void SetTransferableResource(viz::TransferableResource, auto, gfx::Size) { ++resource_sets; }
  void SchedulePaint(gfx::Rect) {}
};

struct FakeWatch {
  uint64_t ticket() const { return 0; }
  bool DeferRelease(Lease) { return false; }
  void Begin(Lease, auto&, int, gpu::SyncToken, uint64_t) {}
};

struct FakeVisibility { void Reset() {} };
struct DrawVerify {};

"""
            + cloak_helper
            + r"""
struct SurfaceWin {
  SurfaceWin() = default;
  SurfaceWin(const SurfaceWin&) = delete;
  SurfaceWin& operator=(const SurfaceWin&) = delete;
  ~SurfaceWin() { ReleasePreShowCloak(); }

  FakeLayer layer;
  gfx::Size layout{100, 100};
  gfx::Rect frame_target{gfx::Size{100, 100}};
  float scale = 1.0f;
  bool dirty = false, visible = false, parked = false, preparing = false,
       unbinding = false, resizing = false;
  std::unique_ptr<ui::CompositorLock> show_lock;
  HWND cloak_hwnd = nullptr;
  uint64_t cloak_generation = 0;
  bool cloak_waiting_present = false;
  base::OneShotTimer cloak_timeout;
  Lease binding = {};
  uint64_t parked_serial = 0;
  std::optional<Lease> parked_cancel;
  FakeFlow flow;
  FakePool pool;
  WinRemoteEncodeRetryState encode_retry;
  std::unique_ptr<FakeWatch> watch;
  DrawVerify draw_verify;
  FakeVisibility visibility;

  void ObserveVisibility() {}
  bool Showing() {
    auto* c = layer.GetCompositor();
    return !parked && layer.parent() && !layout.IsEmpty() && c &&
           c->IsVisible() && layer.IsVisible();
  }
  bool CanProduceFrame() {
    auto* c = layer.GetCompositor();
    return zan::CanRemoteSurfaceProduceFrame(
        parked, layer.parent() != nullptr, layout.IsEmpty(), c != nullptr,
        c && c->IsVisible(), layer.IsVisible(), preparing);
  }
  bool NeedsBind() const { return dirty || resizing; }
  void Clear() {}
  void ResetWatch() {}
  void Shade(uint8_t) {}
"""
            + cloak_methods
            + r"""
  base::WeakPtrFactory<SurfaceWin> weak_factory_{this};
};

struct FakeChannel {
  bool lost = false;
  bool IsLost() const { return lost; }
  void RemoveObserver(void*) {}
};
struct FakeProvider { void RemoveObserver(void*) {} };
struct FakeReplies { void Clear() {} };
struct FakeApi {
  void (*retire)(Lease, int) = +[](Lease, int) {};
  void (*invalidate)(int) = +[](int) {};
  int (*tick)(double) = +[](double) { return 1; };
};

class RemoteHostWin {
 public:
  WinRemoteWinPolicy policy_;
  FakeApi api_s;
  FakeApi* api_ = &api_s;
  std::shared_ptr<FakeChannel> channel_ = std::make_shared<FakeChannel>();
  std::shared_ptr<FakeProvider> provider_ = std::make_shared<FakeProvider>();
  std::shared_ptr<int> images_ = std::make_shared<int>(1);
  FakeReplies replies_;
  std::map<int, SurfaceWin> surfaces_;
  std::map<int32_t, int> top_resize_passthrough_dip_;
  std::vector<Lease> skipped_;
  base::OneShotTimer timer_;
  bool connecting_ = false, pacing_settling_ = false, in_tick_ = false,
       wake_pending_ = false, wake_immediate_ = false, retry_pending_ = false,
       deferred_trip_reset_ = false;
  std::optional<uint64_t> deferred_rebuild_epoch_;
  bool start_draw_on_tick = true;
  bool start_unbind_on_rebind = false;
  int64_t now_ms_ = 1000;

  double NowMs() { return static_cast<double>(now_ms_); }
  int64_t NowMsInt() { return now_ms_; }
  void DetachVsync() {}
  void Schedule(int = 8) {}
  void SchedulePendingWake(SurfaceWin* = nullptr) {}
  void ScheduleVsync(ui::Compositor*) {}
  ui::Compositor* FindVisibleCompositor(SurfaceWin* s = nullptr) { return s ? s->layer.GetCompositor() : nullptr; }
  void Lost() {}
  void ApplyDecision(WinRemoteDecision) {}
  void FinishRebuild(uint64_t) {}
  void FinishTrip() {}
  void FlushDeferredAxTree(int32_t) {}
  void DeliverReport(const std::optional<std::vector<uint8_t>>&) {}
  void Release(uint64_t, Lease, int, bool, const gpu::SyncToken&, bool) {}
  void Send(Action, Lease, FakeBuffer*, int, bool = false) {}
  void SubmitNext(SurfaceWin& s) {
    if (!s.parked && !s.NeedsBind() && start_draw_on_tick && !s.flow.busy() && draw_queued) {
      draw_queued = false;
      s.flow.b = true;
      s.binding.epoch = policy_.epoch();
      s.binding.generation = 1;
      s.binding.surface = 1;
      ++s.binding.serial;
    }
  }
  bool draw_queued = false;
  void Rebind(SurfaceWin& s, int, bool show) {
    if (!show) { s.ReleaseShowLock(); return; }
    if (start_unbind_on_rebind && s.binding.serial) {
      s.unbinding = true;
      return;
    }
    s.dirty = false;
    s.resizing = false;
  }
  bool ConfigureSurface(SurfaceWin& s, views::NativeViewHost* host, int) {
    const bool unpark = host && s.parked;
    s.parked = false;
    if (!host) s.ReleaseShowLock();
    return unpark && s.binding.serial != 0 && !s.NeedsBind();
  }
  SurfaceWin* ForReply(Reply r) {
    auto it = surfaces_.find(r.key.surface);
    return (it != surfaces_.end() && r.key.epoch == policy_.epoch()) ? &it->second : nullptr;
  }
  struct FakeGpu { struct Luid { uint32_t low = 1; int32_t high = 0; } luid; };
  static FakeGpu QueryWinGpuState(FakeChannel*) { return {}; }
"""
            + park_prepare_src
            + r"""
  void Tick() {
    if (policy_.is_fallen_back()) return;
    for (auto& [id, s] : surfaces_) {
      bool show = s.CanProduceFrame();
      s.visible = show;
      if (s.NeedsBind()) Rebind(s, id, show);
      if (!s.NeedsBind() && show && channel_) {
        if (start_draw_on_tick && !s.flow.busy()) draw_queued = true;
        SubmitNext(s);
      }
      if (ShouldReleaseShowLockAfterPrepareTick(s.preparing, s.flow.busy(), s.unbinding, s.NeedsBind()))
        s.ReleaseShowLock();
      else if (ShouldReleasePreShowCloakAfterTick(s.IsCloakedWaitingForFrame(),
                                                  s.NeedsBind(), s.flow.busy(), s.unbinding))
        s.ReleasePreShowCloak();
    }
  }
"""
            + reset_src
            + resolve_src
            + r"""
};

int main() {
  HWND__ h1{1}, h2{2};
  g_valid_hwnds[&h1] = true;
  g_valid_hwnds[&h2] = true;
  views::Widget w1{&h1}, w2{&h2};
  views::NativeViewHost host1{&w1}, host2{&w2};
  ui::Compositor comp;

  RemoteHostWin r;
  auto& s = r.surfaces_[1];
  s.layer.comp = &comp;
  s.binding = {1, 1, 5, 1, 0};

  // 1. Warm reopen: Park -> Prepare cloaks HWND -> ShowInactive -> Resolve installs
  //    fresh frame, releases show_lock while KEEPING cloak -> Viz present uncloaks.
  r.Park(1);
  assert(s.parked && s.parked_serial == 5);
  assert(!g_cloaked[&h1]);

  r.Prepare(1, &host1, 0);
  assert(g_cloaked[&h1] && s.IsCloakedWaitingForFrame());
  assert(comp.active_locks == 1 && s.preparing && s.flow.busy());
  // Simulate widget_->ShowInactive() making compositor/layer visible while still cloaked.
  comp.visible = true;
  s.layer.layer_visible = true;
  assert(g_cloaked[&h1]);

  // 1a. Stale pre-hide serial <= parked_serial is discarded without uncloaking.
  Lease stale_key{1, 1, 5, 1, 0};
  r.Resolve({stale_key, Action::kDraw, 1, false}, true, false, gpu::SyncToken{true});
  assert(g_cloaked[&h1] && s.IsCloakedWaitingForFrame());
  assert(comp.active_locks == 1 && comp.present_cbs.empty());

  // 1b. Fresh post-reopen draw resolves: installs texture, releases show_lock so Viz
  //     can composite, keeps HWND cloaked until Viz confirms presentation.
  s.flow.b = true;
  Lease fresh_key{1, 1, 6, 1, 0};
  s.binding = fresh_key;
  r.Resolve({fresh_key, Action::kDraw, 1, false}, true, false, gpu::SyncToken{true});
  assert(s.layer.resource_sets == 1);
  assert(comp.active_locks == 0 && !s.preparing);
  assert(g_cloaked[&h1] && s.cloak_waiting_present);
  assert(comp.present_cbs.size() == 1);

  // 1c. Viz presents the fresh frame -> HWND uncloaks.
  comp.FireNextPresent();
  assert(!g_cloaked[&h1] && s.cloak_hwnd == nullptr && !s.cloak_waiting_present);

  // 2. Generation guard: late presentation callback from Open #1 never uncloaks Open #2.
  comp.visible = false;
  s.layer.layer_visible = false;
  r.Park(1);
  r.Prepare(1, &host1, 0);
  comp.visible = true;
  s.layer.layer_visible = true;
  Lease k7{1, 1, 7, 1, 0};
  s.binding = k7;
  r.Resolve({k7, Action::kDraw, 1, false}, true, false, gpu::SyncToken{true});
  assert(comp.present_cbs.size() == 1 && g_cloaked[&h1]);
  // Re-park and reopen before Open #1's presentation callback fires.
  comp.visible = false;
  s.layer.layer_visible = false;
  r.Park(1);
  assert(!g_cloaked[&h1]);
  r.Prepare(1, &host1, 0);
  assert(g_cloaked[&h1] && s.IsCloakedWaitingForFrame());
  // Stale callback from Open #1 fires now -> must be ignored!
  comp.FireNextPresent();
  assert(g_cloaked[&h1] && s.IsCloakedWaitingForFrame());

  // 3. Fail-open 120ms watchdog timeout uncloaks cleanly and wakes occlusion tracker.
  assert(s.cloak_timeout.IsRunning() && s.cloak_timeout.last_delay_ms == kWinRemotePreShowCloakTimeoutMs);
  const size_t wakes_before_timeout = g_wake_log.size();
  s.cloak_timeout.Fire();
  assert(!g_cloaked[&h1] && s.cloak_hwnd == nullptr);
  assert(g_wake_log.size() == wakes_before_timeout + 1 && g_wake_log.back() == &h1);

  // 4. Fail-open when Prepare() starts no draw (e.g. channel disconnected).
  s.flow.b = false;
  r.Park(1);
  r.start_draw_on_tick = false;
  r.Prepare(1, &host1, 0);
  assert(!g_cloaked[&h1] && s.cloak_hwnd == nullptr && comp.active_locks == 0);
  r.start_draw_on_tick = true;

  // 5. Dirty resolve + kUnbind keeps cloak until rebound fresh frame resolves & presents.
  r.Prepare(1, &host1, 0);
  comp.visible = true;
  s.layer.layer_visible = true;
  s.dirty = true;
  r.Resolve({s.binding, Action::kDraw, 1, false}, true, false, gpu::SyncToken{true});
  assert(g_cloaked[&h1] && s.IsCloakedWaitingForFrame());
  s.unbinding = true;
  r.Resolve({s.binding, Action::kUnbind, 0, false}, true, false, gpu::SyncToken{true});
  assert(g_cloaked[&h1] && s.IsCloakedWaitingForFrame());
  r.Tick();
  assert(s.flow.busy() && g_cloaked[&h1]);
  r.Resolve({s.binding, Action::kDraw, 1, false}, true, false, gpu::SyncToken{true});
  assert(g_cloaked[&h1] && s.cloak_waiting_present);
  const size_t wakes_before_present = g_wake_log.size();
  comp.FireNextPresent();
  assert(!g_cloaked[&h1]);
  assert(g_wake_log.size() == wakes_before_present + 1 && g_wake_log.back() == &h1);

  // 6. GPU error (!success) and ResetGpu() and HWND switch and ~SurfaceWin() all uncloak & wake.
  comp.visible = false;
  s.layer.layer_visible = false;
  r.Park(1);
  r.Prepare(1, &host1, 0);
  assert(g_cloaked[&h1]);
  const size_t wakes_before_err = g_wake_log.size();
  r.Resolve({s.binding, Action::kDraw, 1, false}, false, false, gpu::SyncToken{true});
  assert(!g_cloaked[&h1]);
  assert(g_wake_log.size() == wakes_before_err + 1 && g_wake_log.back() == &h1);

  r.Prepare(1, &host1, 0);
  assert(g_cloaked[&h1]);
  const size_t wakes_before_switch = g_wake_log.size();
  s.EngagePreShowCloak(&h2);
  assert(!g_cloaked[&h1] && g_cloaked[&h2]);
  assert(g_wake_log.size() == wakes_before_switch + 1 && g_wake_log.back() == &h1);
  r.ResetGpu();
  assert(!g_cloaked[&h2]);
  assert(g_wake_log.size() == wakes_before_switch + 2 && g_wake_log.back() == &h2);

  // 7. Already-visible or minimized HWND must NOT be cloaked on EngagePreShowCloak.
  g_visible_hwnds[&h2] = true;
  s.EngagePreShowCloak(&h2);
  assert(!g_cloaked[&h2] && s.cloak_hwnd == nullptr);
  g_visible_hwnds[&h2] = false;
  g_iconic_hwnds[&h2] = true;
  s.EngagePreShowCloak(&h2);
  assert(!g_cloaked[&h2] && s.cloak_hwnd == nullptr);
  g_iconic_hwnds[&h2] = false;

  r.channel_ = std::make_shared<FakeChannel>();
  r.Prepare(1, &host2, 0);
  assert(g_cloaked[&h2]);
  const size_t wakes_before_dtor = g_wake_log.size();
  r.surfaces_.erase(1);
  assert(!g_cloaked[&h2]);
  assert(g_wake_log.size() == wakes_before_dtor + 1 && g_wake_log.back() == &h2);
  return 0;
}
"""
        )
        compile_and_run(
            harness,
            "win_remote_preshow_cloak_asan",
            include_overlay=True,
            sanitize=True,
        )

    def test_production_rebuild_deferred_in_tick_and_restart_failure_fallback(self):
        # P1-2 + F1: Extract verbatim IsWinGpuCompositingDisabled, QueryWinGpuState,
        # ApplyDecision, FinishRebuild, TripFallback, Tick, OnGpuInfoUpdate, and
        # ResetGpu from production sources and prove:
        #   1. restart() failure outside tick() falls back to legacy instead of CHECK-crashing.
        #   2. kRebuildRemote triggered inside api_->tick() defers ResetGpu+restart until after tick() returns.
        #   3. Deferred restart() failure after tick() falls back cleanly to legacy and runs FinishTrip().
        #   4. If kFallbackToLegacy also occurs during the same tick(), FinishTrip() wins and restart() is skipped.
        #   5. Transient GPU loss with GPU compositing still enabled rebuilds in Remote and preserves 60s/3-loss budget.
        #   6. F1 (red-first): async SetGpuCompositingDisabled() AFTER a valid provider_ is already held
        #      trips permanent fallback via OnGpuInfoUpdate() even with zero Tick() calls (idle window), exactly once.
        #   7. F1 (Tick path): if SetGpuCompositingDisabled() happens before gpu_feature_info_.IsInitialized()
        #      (no OnGpuInfoUpdate), next Tick() sees !QueryWinGpuState().compositing_available -> kGpuCompositingUnavailable.
        is_gpu_disabled_src = extract_slice(
            LOADER_CC,
            "bool IsWinGpuCompositingDisabled() {",
            "\nvoid MaybeStartWinInvarPrewarm()",
        )
        query_gpu_src = extract_slice(
            REMOTE_WIN_CC,
            "struct WinGpuState {",
            "\nvoid* MakeWinRemoteNativeHandleThunk(",
        )
        # Drop Win32 DisplayConfig body; stub QueryPrimaryDisplayAdapterLuid in harness.
        query_gpu_src = (
            query_gpu_src.split("WinAdapterLuid QueryPrimaryDisplayAdapterLuid()", 1)[0]
            + "WinAdapterLuid QueryPrimaryDisplayAdapterLuid() { return {1, 0}; }\n\n"
            + "WinGpuState QueryWinGpuState("
            + query_gpu_src.split("WinGpuState QueryWinGpuState(", 1)[1]
        )
        apply_src = extract_slice(
            REMOTE_WIN_CC,
            "  void ApplyDecision(WinRemoteDecision decision) {",
            "  void FinishTrip() {",
        )
        tick_src = extract_slice(
            REMOTE_WIN_CC,
            "  void Tick() {",
            "  void Connected(",
        )
        on_gpu_update_src = extract_slice(
            REMOTE_WIN_CC,
            "  void OnGpuInfoUpdate() override {",
            "  void OnContextLost() override {",
        ).replace(" override {", " {")
        reset_src = extract_slice(
            REMOTE_WIN_CC,
            "  void ResetGpu() {",
            "  static int Packet(",
        )
        harness = (
            r"""
#include <cassert>
#include <cstdint>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_remote_win_policy.h"

#define FROM_HERE 0
#define LOG(level) std::cerr

namespace base {
static int Milliseconds(int ms) { return ms; }
template <class Fn>
std::function<void()> BindOnce(Fn fn) { return std::function<void()>(std::move(fn)); }
template <class... A>
int BindOnce(A&&...) { return 0; }
template <class T>
T* Unretained(T* p) { return p; }
struct CommandLine {
  static const CommandLine* ForCurrentProcess() { return nullptr; }
  bool HasSwitch(const char*) const { return false; }
};
}  // namespace base

namespace gpu {
struct Luid { uint32_t LowPart = 1; int32_t HighPart = 0; };
struct GPUDevice { Luid luid; };
struct GPUInfo {
  bool swiftshader = false;
  GPUDevice dev;
  bool UsesSwiftShader() const { return swiftshader; }
  const GPUDevice& active_gpu() const { return dev; }
};
struct GpuChannelHost {
  bool lost = false;
  GPUInfo info;
  bool IsLost() const { return lost; }
  const GPUInfo& gpu_info() const { return info; }
  template <class T> void RemoveObserver(T*) {}
};
}  // namespace gpu

namespace content {
struct GpuChannelFactory { void EstablishGpuChannel(int) {} };
static GpuChannelFactory* GetGpuChannelEstablishFactory() {
  static GpuChannelFactory f;
  return &f;
}
struct GpuDataManager {
  static bool initialized;
  static bool compositing_disabled;
  gpu::GPUInfo info;
  static bool Initialized() { return initialized; }
  static GpuDataManager* GetInstance() {
    static GpuDataManager inst;
    return &inst;
  }
  bool IsGpuCompositingDisabled() const { return compositing_disabled; }
  gpu::GPUInfo GetGPUInfo() const { return info; }
};
bool GpuDataManager::initialized = true;
bool GpuDataManager::compositing_disabled = false;
}  // namespace content

namespace zan {
namespace {

constexpr int kRetryBackoffMs = 200;
static int64_t g_now = 1000;
static int64_t NowMsInt() { return g_now; }
static double NowMs() { return static_cast<double>(g_now); }

"""
            + is_gpu_disabled_src
            + "\n"
            + query_gpu_src
            + r"""

struct ChannelPtr {
  gpu::GpuChannelHost c;
  bool on = true;
  explicit operator bool() const { return on; }
  gpu::GpuChannelHost* operator->() { return &c; }
  gpu::GpuChannelHost* get() { return on ? &c : nullptr; }
  void reset() { on = false; }
};

struct Provider {
  template <class T> void AddObserver(T*) {}
  template <class T> void RemoveObserver(T*) {}
};
struct ProviderPtr {
  Provider p;
  bool on = true;
  explicit operator bool() const { return on; }
  Provider* operator->() { return &p; }
  void reset() { on = false; }
};
struct ImagesPtr { void reset() {} };
struct Replies { void Clear() {} };
struct Factory {
  ProviderPtr SharedMainThreadRasterContextProvider() { return {}; }
};
struct Compositor { Factory f; Factory* context_factory() { return &f; } };
struct Lease { uint64_t serial = 0; };

struct Layer;
struct LayerParent { void Remove(Layer*) {} };
struct Layer {
  Compositor comp;
  LayerParent parent_obj;
  Compositor* GetCompositor() { return &comp; }
  LayerParent* parent() { return &parent_obj; }
  double device_scale_factor() const { return 1.0; }
};
struct Layout { bool IsEmpty() const { return false; } };
struct Flow { bool busy() const { return false; } };
struct Pool { void Clear() {} };
struct Visibility { void Reset() {} };
struct DrawVerify {};

struct SurfaceWin {
  Layer layer;
  Layout layout;
  Flow flow;
  Pool pool;
  Visibility visibility;
  DrawVerify draw_verify;
  std::unique_ptr<int> watch;
  Lease binding{1};
  uint64_t parked_serial = 0;
  std::optional<Lease> parked_cancel;
  WinRemoteEncodeRetryState encode_retry;
  bool visible = true, parked = false, dirty = false, resizing = false,
       preparing = false, unbinding = false;
  double scale = 1.0;
  void ObserveVisibility() {}
  bool CanProduceFrame() { return true; }
  bool NeedsBind() const { return dirty || resizing; }
  bool IsCloakedWaitingForFrame() const { return false; }
  void ReleaseShowLock(bool = false) {}
  void ReleasePreShowCloak() {}
  void ResetWatch() {}
  void Clear() {}
};

struct Timer {
  bool running = false;
  int last_delay = -1;
  int starts = 0;
  void Stop() { running = false; }
  template <class... A>
  void Start(int, int delay, A&&...) { running = true; last_delay = delay; ++starts; }
};

struct UiTaskRunner {
  std::vector<std::function<void()>> tasks;
  void PostTask(int, std::function<void()> fn) { tasks.push_back(std::move(fn)); }
  void Drain() {
    while (!tasks.empty()) {
      auto fn = std::move(tasks.front());
      tasks.erase(tasks.begin());
      fn();
    }
  }
};

class RemoteHostWin;
struct Api {
  RemoteHostWin* host = nullptr;
  bool inside_tick = false;
  bool restart_should_succeed = true;
  bool restart_called_inside_tick = false;
  int restart_calls = 0;
  uint64_t last_restart_epoch = 0;
  void (*on_tick)(RemoteHostWin&) = nullptr;
  int tick(double) {
    inside_tick = true;
    if (on_tick) on_tick(*host);
    inside_tick = false;
    return 1;
  }
  int restart(uint64_t epoch) {
    ++restart_calls;
    last_restart_epoch = epoch;
    if (inside_tick) restart_called_inside_tick = true;
    return restart_should_succeed ? 1 : 0;
  }
  void retire(Lease, int) {}
};

static bool ShouldReleaseShowLockAfterPrepareTick(bool, bool, bool, bool) { return false; }
static bool ShouldReleasePreShowCloakAfterTick(bool, bool, bool, bool) { return false; }

class RemoteHostWin {
 public:
  static RemoteHostWin* current_host;
  static RemoteHostWin& Get() { return *current_host; }

  UiTaskRunner ui_s;
  UiTaskRunner* ui_ = &ui_s;
  WinRemoteWinPolicy policy_;
  ChannelPtr channel_;
  ProviderPtr provider_;
  ImagesPtr images_;
  Replies replies_;
  Api api_s;
  Api* api_ = &api_s;
  Timer timer_;
  std::map<int, SurfaceWin> surfaces_;
  std::map<int32_t, int> top_resize_passthrough_dip_;
  std::vector<Lease> skipped_;
  bool retry_pending_ = false, connecting_ = false, wake_pending_ = false,
       wake_immediate_ = false, in_tick_ = false, pacing_settling_ = false,
       deferred_trip_reset_ = false, trip_notified_ = false;
  std::optional<uint64_t> deferred_rebuild_epoch_;
  int finish_trip_calls = 0;
  int gpu_obs_resets = 0;

  RemoteHostWin() {
    api_s.host = this;
    current_host = this;
  }
  void DetachVsync() {}
  void Lost() { assert(false); }
  void Connected(uint64_t, int) {}
  void Rebind(SurfaceWin&, int, bool) {}
  void FlushDeferredAxTree(int32_t) {}
  void SubmitNext(SurfaceWin&) {}
  void Schedule(int = 8) {}
  void SchedulePendingWake(SurfaceWin* = nullptr) {}
  void FinishTrip() {
    if (trip_notified_) return;
    trip_notified_ = true;
    ++gpu_obs_resets;
    ++finish_trip_calls;
    ResetGpu();
  }
"""
            + apply_src
            + tick_src
            + on_gpu_update_src
            + reset_src
            + r"""
};
RemoteHostWin* RemoteHostWin::current_host = nullptr;

static void Arm(RemoteHostWin& h) {
  content::GpuDataManager::initialized = true;
  content::GpuDataManager::compositing_disabled = false;
  WinRemoteEnvConfig env{};
  env.default_enabled = true;
  env.gpu_compositing_available = true;
  env.dlls_available = true;
  assert(h.policy_.EvaluateStart(env, {1, 0}).action == WinRemoteAction::kUseRemote);
  h.surfaces_[1] = SurfaceWin{};
}

}  // namespace
}  // namespace zan

int main() {
  using namespace zan;

  // 1. Outside tick(): api_->restart() failure must trip permanent fallback (no crash).
  {
    RemoteHostWin h;
    Arm(h);
    h.api_s.restart_should_succeed = false;
    h.ApplyDecision(h.policy_.OnDeviceLost(1000));
    assert(h.api_s.restart_calls == 1);
    assert(h.api_s.last_restart_epoch == 2);
    assert(h.policy_.is_fallen_back());
    assert(h.policy_.fallback_reason() == WinRemoteFallbackReason::kPermanentHostFailure);
    assert(h.finish_trip_calls == 1);
    assert(!h.timer_.running);
  }

  // 2. Inside tick(): CreateBuffer/OnDeviceLost kRebuildRemote defers restart() until
  //    api_->tick() returns (never calling iv_remote_restart while ticking==true).
  {
    RemoteHostWin h;
    Arm(h);
    h.api_s.restart_should_succeed = true;
    h.api_s.on_tick = [](RemoteHostWin& host) {
      assert(host.in_tick_);
      host.ApplyDecision(host.policy_.OnDeviceLost(2000));
      assert(host.api_s.restart_calls == 0);
      assert(host.deferred_rebuild_epoch_.has_value() && *host.deferred_rebuild_epoch_ == 2);
      assert(host.retry_pending_);
    };
    h.Tick();
    assert(!h.in_tick_);
    assert(!h.api_s.restart_called_inside_tick);
    assert(h.api_s.restart_calls == 1);
    assert(h.api_s.last_restart_epoch == 2);
    assert(!h.deferred_rebuild_epoch_.has_value());
    assert(!h.policy_.is_fallen_back());
    assert(h.timer_.running && h.timer_.last_delay == kRetryBackoffMs);
  }

  // 3. Inside tick(): deferred restart() returns 0 -> falls back cleanly to legacy.
  {
    RemoteHostWin h;
    Arm(h);
    h.api_s.restart_should_succeed = false;
    h.api_s.on_tick = [](RemoteHostWin& host) {
      host.ApplyDecision(host.policy_.OnDeviceLost(3000));
      assert(host.api_s.restart_calls == 0);
    };
    h.Tick();
    assert(!h.api_s.restart_called_inside_tick);
    assert(h.api_s.restart_calls == 1);
    assert(h.policy_.is_fallen_back());
    assert(h.policy_.fallback_reason() == WinRemoteFallbackReason::kPermanentHostFailure);
    assert(h.finish_trip_calls == 1);
    assert(!h.timer_.running);
  }

  // 4. Inside tick(): kRebuildRemote followed by kFallbackToLegacy in same tick ->
  //    FinishTrip() wins and restart() is never invoked.
  {
    RemoteHostWin h;
    Arm(h);
    h.api_s.on_tick = [](RemoteHostWin& host) {
      host.ApplyDecision(host.policy_.OnDeviceLost(4000));
      host.ApplyDecision(host.policy_.OnDeviceLost(4010));
      host.ApplyDecision(host.policy_.OnDeviceLost(4020));
      assert(host.policy_.is_fallen_back());
      assert(host.finish_trip_calls == 0);
    };
    h.Tick();
    assert(h.api_s.restart_calls == 0);
    assert(!h.deferred_rebuild_epoch_.has_value());
    assert(h.policy_.is_fallen_back());
    assert(h.finish_trip_calls == 1);
  }

  // 5. Transient GPU loss / rebuild (losses 1 & 2 within 60s): when GPU
  //    compositing stays enabled, OnGpuInfoUpdate() is a no-op and Remote
  //    rebuilds cleanly while preserving the 3-loss/60s budget.
  {
    RemoteHostWin h;
    Arm(h);
    h.OnGpuInfoUpdate();
    h.ui_s.Drain();
    assert(!h.policy_.is_fallen_back() && h.finish_trip_calls == 0);
    h.ApplyDecision(h.policy_.OnDeviceLost(5000));
    assert(!h.policy_.is_fallen_back() && h.policy_.epoch() == 2);
    h.channel_.on = true;
    h.Tick();
    assert(!h.policy_.is_fallen_back());
    assert(static_cast<bool>(h.provider_));
    assert(h.finish_trip_calls == 0);
  }

  // 6. F1 red-first: valid provider_ is ALREADY held (idle window, zero Tick()
  //    scheduled), then Chromium asynchronously flips IsGpuCompositingDisabled()
  //    to true (e.g. output surface failure / second-window fatal channel error)
  //    and notifies GpuDataManagerObserver::OnGpuInfoUpdate() -> immediately
  //    trips kGpuCompositingUnavailable -> FinishTrip() exactly once.
  {
    RemoteHostWin h;
    Arm(h);
    assert(static_cast<bool>(h.provider_));
    content::GpuDataManager::compositing_disabled = true;
    h.OnGpuInfoUpdate();
    assert(h.ui_s.tasks.size() == 1);
    h.ui_s.Drain();
    assert(h.policy_.is_fallen_back());
    assert(h.policy_.fallback_reason() == WinRemoteFallbackReason::kGpuCompositingUnavailable);
    assert(h.finish_trip_calls == 1 && h.gpu_obs_resets == 1);
    // Second OnGpuInfoUpdate() after fallback is a no-op.
    h.OnGpuInfoUpdate();
    h.ui_s.Drain();
    assert(h.finish_trip_calls == 1);
    content::GpuDataManager::compositing_disabled = false;
  }

  // 7. F1 Tick() safety net: valid provider_ is ALREADY held, and
  //    SetGpuCompositingDisabled() ran before gpu_feature_info_.IsInitialized()
  //    (so NotifyGpuInfoUpdate() was not sent) -> next Tick() catches
  //    !QueryWinGpuState().compositing_available -> kGpuCompositingUnavailable.
  {
    RemoteHostWin h;
    Arm(h);
    assert(static_cast<bool>(h.provider_));
    content::GpuDataManager::compositing_disabled = true;
    h.Tick();
    assert(h.policy_.is_fallen_back());
    assert(h.policy_.fallback_reason() == WinRemoteFallbackReason::kGpuCompositingUnavailable);
    assert(h.finish_trip_calls == 1);
    content::GpuDataManager::compositing_disabled = false;
  }

  return 0;
}
"""
        )
        compile_and_run(
            harness,
            "win_remote_rebuild_defer_asan",
            include_overlay=True,
            sanitize=True,
        )


if __name__ == "__main__":
    unittest.main()
