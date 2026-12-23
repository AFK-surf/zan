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
        self.assertIn("ZAN_REMOTE_DEVICE_REPORTS", REMOTE_WIN_CC)
        self.assertIn("ZAN_REMOTE_WITH_REPORTS", REMOTE_WIN_CC)
        self.assertIn("api_->report(", REMOTE_WIN_CC)
        self.assertIn("iv_remote_ops_report(", REMOTE_WIN_DLL_CPP)
        self.assertIn("IV_CAP_SHADER | IV_CAP_LAYER | IV_CAP_MESH | IV_CAP_GPU3D", REMOTE_WIN_DLL_CPP)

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
            "SetWindowPointerGatePlatform(",
        ):
            m = re.search(rf"^\w+\s+{re.escape(fn)}", VIEW_WIN_CC, re.M)
            self.assertIsNotNone(m, f"definition of {fn} not found")
            body = VIEW_WIN_CC.index("{", m.end())
            end = VIEW_WIN_CC.index("\n}\n", body)
            snippet = VIEW_WIN_CC[body:end]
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

    def test_production_done_resolve_encode_failure_contract(self):
        start = REMOTE_WIN_CC.index("  void DeliverReport(")
        end = REMOTE_WIN_CC.index("  void Release(uint64_t buffer_id", start)
        extracted = REMOTE_WIN_CC[start:end].replace(" override {", " {")
        harness = (
            r"""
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
  FakeFlow flow;
  DrawVerify draw_verify;
  std::unique_ptr<FakeWatch> watch;
  FakeLayer layer;
  gfx::Rect frame_target;
  bool dirty = false, visible = true, parked = false, preparing = false, unbinding = false;
  int show_lock_releases = 0;
  bool CanProduceFrame() const { return visible && !parked; }
  bool NeedsBind() const { return dirty; }
  void ReleaseShowLock() { ++show_lock_releases; }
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
  SurfaceWin surface_;
  bool reports_ = true;
  bool pacing_settling_ = false;
  int64_t now_ms_ = 1000;
  int schedule_calls_ = 0;
  int device_lost_decisions_ = 0;

  SurfaceWin* ForReply(Reply r) {
    return (r.key.epoch == policy_.epoch() && r.key.surface == 1) ? &surface_ : nullptr;
  }
  void Lost() { g_events.push_back("lost"); }
  void StartVerify(Reply, gpu::SyncToken) {}
  void Send(Action, Lease, FakeBuffer*, int, bool = false) {}
  void SubmitNext(SurfaceWin&) { g_events.push_back("submit_next"); }
  void Schedule(int) {
    ++schedule_calls_;
    g_events.push_back("schedule");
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

  auto arm_draw = [&](uint64_t epoch, uint64_t serial) {
    host.surface_.dirty = false;
    host.surface_.pool.buf.in_use = true;
    host.surface_.flow.active = true;
    host.replies_.ctx = {{epoch, 1, serial, 1, 0}, Action::kDraw, 1, false};
  };

  // 1. Ordinary encode failure with non-empty report:
  //    MUST deliver retire(IV_CANCELED) FIRST, then report SECOND (no intervening tick),
  //    and MUST NOT consume OnDeviceLost budget.
  g_events.clear();
  g_reports.clear();
  arm_draw(1, 10);
  host.Done(false, false, std::vector<uint8_t>{0x52, 0x50, 0x54});
  assert(g_events == (std::vector<std::string>{"retire:10:1", "report:3", "schedule"}));
  assert(g_reports.size() == 1 && g_reports[0] == (std::vector<uint8_t>{0x52, 0x50, 0x54}));
  assert(host.surface_.dirty);
  assert(host.device_lost_decisions_ == 0);
  assert(host.policy_.recent_loss_count() == 0);
  assert(host.policy_.epoch() == 1 && !host.policy_.is_fallen_back());

  // 2. Four consecutive ordinary encode failures (non-empty + empty engaged reports)
  //    NEVER trigger device loss, restart, or fallback.
  for (uint64_t s = 11; s <= 14; ++s) {
    g_events.clear();
    arm_draw(1, s);
    std::vector<uint8_t> rep = (s % 2 == 0) ? std::vector<uint8_t>{} : std::vector<uint8_t>{0xAB};
    host.Done(false, false, rep);
    if (rep.empty()) {
      assert(g_events == (std::vector<std::string>{"retire:" + std::to_string(s) + ":1", "schedule"}));
    } else {
      assert(g_events == (std::vector<std::string>{"retire:" + std::to_string(s) + ":1", "report:1", "schedule"}));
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

  // 5. Device loss (std::nullopt) DOES cancel lease without report and calls OnDeviceLost.
  g_events.clear();
  arm_draw(1, 22);
  host.Done(false, false, std::nullopt);
  assert(g_events == (std::vector<std::string>{"retire:22:1", "decision:rebuild"}));
  assert(host.device_lost_decisions_ == 1 && host.policy_.epoch() == 2);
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


if __name__ == "__main__":
    unittest.main()
