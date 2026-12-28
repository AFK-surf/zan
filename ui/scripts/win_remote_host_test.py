#!/usr/bin/env python3
"""Contract and C++20 tests for ADR-012 Phase B2b-2 Windows Browser-process remote host."""

from __future__ import annotations

import pathlib
import re
import unittest

from cpp_host_harness import compile_and_run, extract_slice

ROOT = pathlib.Path(__file__).resolve().parents[2]
ZAN = ROOT / "engine/overlay/chrome/browser/ui/zan"
REMOTE_WIN_CC = (ZAN / "zan_remote_gpu_win.cc").read_text(encoding="utf-8")
VIEW_WIN_CC = (ZAN / "zan_invar_view_win.cc").read_text(encoding="utf-8")
SHELL_VIEW_CC = (ZAN / "zan_shell_view.cc").read_text(encoding="utf-8")
LOADER_CC = (ZAN / "zan_invar_loader.cc").read_text(encoding="utf-8")
SWITCHES_CC = (ZAN / "zan_switches.cc").read_text(encoding="utf-8")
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

  // 4. WinRemoteWinPolicy requires shell_enabled, gpu_compositing_available, and
  //    dlls_available; otherwise disables remote cleanly (ADR-017).
  zan::WinRemoteWinPolicy policy;
  zan::WinRemoteEnvConfig env{};
  env.shell_enabled = false;
  env.gpu_compositing_available = true;
  env.dlls_available = true;
  auto d0 = policy.EvaluateStart(env, {0x1234, 0});
  assert(d0.action == zan::WinRemoteAction::kDisableRemote &&
         d0.reason == zan::WinRemoteFallbackReason::kDisabledBySwitch);

  zan::WinRemoteWinPolicy policy2;
  env.shell_enabled = true;
  auto d1 = policy2.EvaluateStart(env, {0x1234, 0});
  assert(d1.action == zan::WinRemoteAction::kUseRemote && d1.epoch == 1);
  auto d2 = policy2.OnAdapterLuid({0x5678, 0});
  assert(d2.action == zan::WinRemoteAction::kRebuildRemote && d2.epoch == 2);

  zan::WinRemoteWinPolicy policy4;
  auto env_no_dlls = env;
  env_no_dlls.dlls_available = false;
  auto d4 = policy4.EvaluateStart(env_no_dlls, {0x1234, 0});
  assert(d4.action == zan::WinRemoteAction::kDisableRemote &&
         d4.reason == zan::WinRemoteFallbackReason::kMissingDlls);

  zan::WinRemoteWinPolicy policy5;
  auto env_no_gpu = env;
  env_no_gpu.gpu_compositing_available = false;
  auto d5 = policy5.EvaluateStart(env_no_gpu, {0x1234, 0});
  assert(d5.action == zan::WinRemoteAction::kDisableRemote &&
         d5.reason == zan::WinRemoteFallbackReason::kGpuCompositingUnavailable);
  return 0;
}
"""


class WinRemoteHostContract(unittest.TestCase):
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
  void InstallFrameBounds() {}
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
  env.shell_enabled = true;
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

    def test_production_win_switches_resolution(self):
        # Compile the exact #if BUILDFLAG(IS_WIN) switch resolution block from zan_switches.cc.
        win_block_start = SWITCHES_CC.index("#if BUILDFLAG(IS_WIN)\nbool HasExplicitRemoteLibSwitch()")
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
inline constexpr char kZanRemoteLibSwitch[] = "zan-remote-lib";
inline bool IsShellEnabled() {
  const auto* cmd = base::CommandLine::ForCurrentProcess();
  return !cmd || !cmd->HasSwitch("disable-zan-shell");
}
"""
            + win_block
            + r"""
}  // namespace zan

int main() {
  using namespace zan;
  base::CommandLine cmd;
  base::CommandLine::current = &cmd;

  // 1. Default DIR_EXE resolution when no override switch is passed.
  assert(!HasExplicitRemoteLibSwitch());
  assert(GetRemoteLibraryPath().value == "C:/Zan/zan_remote.dll");
  assert(GetGpuReplayLibraryPath().value == "C:/Zan/zan_invar_gpu.dll");
  {
    auto env = BuildWinRemoteEnvConfig(GetRemoteLibraryPath(), GetGpuReplayLibraryPath(), true);
    assert(EvaluateWinRemoteGate(env) == WinRemoteFallbackReason::kNone);
  }

  // 2. --zan-remote-lib overrides default remote path, while GetGpuReplayLibraryPath()
  //    always resolves DIR_EXE/zan_invar_gpu.dll (no --zan-gpu-lib override).
  cmd.switches[kZanRemoteLibSwitch] = "D:/cand/zan_remote.dll";
  cmd.switches["zan-gpu-lib"] = "D:/cand/zan_invar_gpu.dll";
  assert(HasExplicitRemoteLibSwitch());
  assert(GetRemoteLibraryPath().value == "D:/cand/zan_remote.dll");
  assert(GetGpuReplayLibraryPath().value == "C:/Zan/zan_invar_gpu.dll");

  // 3. --disable-zan-shell disables remote cleanly.
  cmd.switches.clear();
  cmd.switches["disable-zan-shell"] = "";
  {
    auto env = BuildWinRemoteEnvConfig(GetRemoteLibraryPath(), GetGpuReplayLibraryPath(), true);
    assert(EvaluateWinRemoteGate(env) == WinRemoteFallbackReason::kDisabledBySwitch);
  }

  // 4. Missing DIR_EXE returns empty path when switch is absent.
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
        # Verify production FinishTrip(), ResetGpu(), EnterFallbackMode(), and OnWinRemoteFallback().
        on_fb_start = SHELL_VIEW_CC.index("bool ZanShellView::ReplacesNativeTabs() const {")
        on_fb_end = SHELL_VIEW_CC.index("\n#endif\n", SHELL_VIEW_CC.index("void ZanShellView::OnWinRemoteFallback() {", on_fb_start)) + 8
        on_fb_src = SHELL_VIEW_CC[on_fb_start:on_fb_end]

        finish_start = REMOTE_WIN_CC.index("  void FinishTrip() {")
        finish_end = REMOTE_WIN_CC.index("  void Rebind(", finish_start)
        finish_src = REMOTE_WIN_CC[finish_start:finish_end]

        reset_gpu_start = REMOTE_WIN_CC.index("  void ResetGpu() {")
        reset_gpu_end = REMOTE_WIN_CC.index("  static int Packet(", reset_gpu_start)
        reset_gpu_src = REMOTE_WIN_CC[reset_gpu_start:reset_gpu_end]

        harness = (
            r"""
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>
#include "chrome/browser/ui/zan/zan_win_layout_policy.h"

#define LOG(sev) std::cerr
#define BUILDFLAG(X) 1
using zan::ShouldZanShellReplaceNativeTabs;
namespace gfx { struct Rect { int w = 0, h = 0; }; }
namespace views { struct View { bool layout_invalidated = false; void InvalidateLayout() { layout_invalidated = true; } }; }

namespace base {
struct CallbackListSubscription {
  std::function<void()> cancel;
  CallbackListSubscription() = default;
  explicit CallbackListSubscription(std::function<void()> c) : cancel(std::move(c)) {}
  CallbackListSubscription(CallbackListSubscription&& o) noexcept : cancel(std::move(o.cancel)) { o.cancel = nullptr; }
  CallbackListSubscription& operator=(CallbackListSubscription&& o) noexcept {
    if (this != &o) { if (cancel) cancel(); cancel = std::move(o.cancel); o.cancel = nullptr; }
    return *this;
  }
  ~CallbackListSubscription() { if (cancel) cancel(); }
};

class RepeatingClosureList {
 public:
  struct Node { std::function<void()> cb; bool alive = true; };
  CallbackListSubscription Add(std::function<void()> cb) {
    auto node = std::make_shared<Node>(Node{std::move(cb), true});
    nodes_.push_back(node);
    std::weak_ptr<Node> weak = node;
    return CallbackListSubscription([weak] { if (auto n = weak.lock()) { n->alive = false; n->cb = nullptr; } });
  }
  void Notify() {
    auto snapshot = nodes_;
    for (auto& n : snapshot) { if (n->alive && n->cb) n->cb(); }
    nodes_.erase(std::remove_if(nodes_.begin(), nodes_.end(), [](const auto& n) { return !n->alive; }), nodes_.end());
  }
 private:
  std::vector<std::shared_ptr<Node>> nodes_;
};
}  // namespace base

namespace cc {
static bool g_frame_observer_bound = true;
void SetZanFrameObserver(void* p) { assert(p == nullptr); g_frame_observer_bound = false; }
}  // namespace cc

struct FakeLayer {
  FakeLayer* parent_layer = nullptr;
  std::vector<FakeLayer*> children;
  FakeLayer* parent() const { return parent_layer; }
  void Add(FakeLayer* child) { child->parent_layer = this; children.push_back(child); }
  void Remove(FakeLayer* child) {
    child->parent_layer = nullptr;
    children.erase(std::remove(children.begin(), children.end(), child), children.end());
  }
};

static std::vector<std::string> g_notify_order;
static std::map<const void*, bool> g_toolbar_hidden, g_native_toolbar, g_toolbar_refreshed;
static std::map<const void*, int> g_unregistered_shortcut, g_unregistered_toast;
static bool g_browser_view_attached = true;
void SetTopToolbarHiddenForBrowser(const void* b, bool h) { if (b) g_toolbar_hidden[b] = h; }
bool IsTopToolbarHiddenForBrowser(const void* b) { auto it = g_toolbar_hidden.find(b); return it != g_toolbar_hidden.end() ? it->second : true; }
void SetNativeTopToolbar(const void* b, bool a) { if (b) g_native_toolbar[b] = a; }
bool IsViewsToolbarHiddenForBrowser(const void* b) { return IsTopToolbarHiddenForBrowser(b) || g_native_toolbar[b]; }
bool SetTopToolbarVisible(void* b, bool v) { assert(v); if (!g_browser_view_attached) return false; SetTopToolbarHiddenForBrowser(b, !v); return true; }
void RefreshTopToolbar(void* b) { if (b) g_toolbar_refreshed[b] = true; }
void UnregisterShortcutHandler(void* b, int t) { if (b) g_unregistered_shortcut[b] = t; }
void UnregisterToastHandler(void* b, int t) { if (b) g_unregistered_toast[b] = t; }

struct ZanOverlayWidget {
  bool sidebar_cleared = false;
  void SetInvarSidebar(void* p) { if (!p) sidebar_cleared = true; }
};
struct ZanEmptyNtpController {};
struct ZanInvarSidebar {
  int32_t sid = 0;
  std::vector<int32_t>* detached = nullptr;
  ZanInvarSidebar(int32_t s, std::vector<int32_t>* d) : sid(s), detached(d) {}
  ~ZanInvarSidebar() { if (detached && sid > 0) detached->push_back(sid); }
};

struct ZanShellView {
  base::CallbackListSubscription win_remote_fallback_sub_;
  std::unique_ptr<ZanInvarSidebar> invar_sidebar_;
  std::unique_ptr<ZanEmptyNtpController> empty_ntp_;
  std::unique_ptr<ZanOverlayWidget> overlay_ = std::make_unique<ZanOverlayWidget>();
  std::unique_ptr<ZanOverlayWidget> mru_switcher_ = std::make_unique<ZanOverlayWidget>();
  void* browser_ = nullptr;
  int shortcut_token_ = 1, toast_handler_token_ = 2;
  bool needs_fallback_toolbar_ = false, visible_ = true;
  gfx::Rect bounds_{240, 800};
  views::View parent_view_;
  bool pre_welcome_unseen = true;

  void SetVisible(bool v) { visible_ = v; }
  void SetBoundsRect(gfx::Rect r) { bounds_ = r; }
  views::View* parent() { return &parent_view_; }
  void ClearPreWelcomeUnseen() { pre_welcome_unseen = false; g_notify_order.push_back("shell_fallback"); }
  bool ReplacesNativeTabs() const;
  void EnterFallbackMode();
  void OnWinRemoteFallback();
};
"""
            + on_fb_src
            + r"""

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
  int binding = 0, parked_serial = 0, flow = 0, draw_verify = 0;
  std::optional<int> parked_cancel;
  bool resizing = false, unbinding = false, dirty = false;
  void ReleaseShowLock() {}
  void ResetWatch() {}
  void Clear() {}
  };
  std::map<int, Surf> surfaces_;
  std::map<int, int> top_resize_passthrough_dip_, input_views_, ax_trees_, ime_states_;
  struct { void clear() {} } ax_tree_pending_sync_;
  std::vector<int> detached_input_views;
  base::RepeatingClosureList fallback_callbacks_;
  struct GpuDataObs { void Reset() {} } gpu_data_observation_;
  void DetachVsync(bool = false) {}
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
  std::vector<int32_t> detached_sids;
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

  // ReleaseAllBackdrops is registered first before any window attaches.
  auto backdrop_sub = host.fallback_callbacks_.Add([&] {
    g_notify_order.push_back("release_backdrops");
  });

  // Startup fallback before BrowserView attaches: SetTopToolbarVisible returns false,
  // yet hook state must still unhide the native Views top toolbar.
  {
    ZanShellView startup_win;
    startup_win.browser_ = reinterpret_cast<void*>(0x1001);
    SetTopToolbarHiddenForBrowser(startup_win.browser_, true);
    SetNativeTopToolbar(startup_win.browser_, true);
    g_browser_view_attached = false;
    startup_win.EnterFallbackMode();
    assert(!IsTopToolbarHiddenForBrowser(startup_win.browser_) && !IsViewsToolbarHiddenForBrowser(startup_win.browser_));
    assert(!startup_win.ReplacesNativeTabs() && !startup_win.visible_ && startup_win.shortcut_token_ == 0 && startup_win.toast_handler_token_ == 0);
    assert(g_toolbar_refreshed[startup_win.browser_] && g_unregistered_shortcut[startup_win.browser_] == 1 && g_unregistered_toast[startup_win.browser_] == 2);
    g_browser_view_attached = true;
    g_notify_order.clear();
  }
  auto win_a = std::make_unique<ZanShellView>();
  win_a->browser_ = reinterpret_cast<void*>(0x2001); win_a->shortcut_token_ = 11; win_a->toast_handler_token_ = 12;
  win_a->invar_sidebar_ = std::make_unique<ZanInvarSidebar>(1001, &detached_sids);
  win_a->empty_ntp_ = std::make_unique<ZanEmptyNtpController>();
  auto win_b = std::make_unique<ZanShellView>();
  win_b->browser_ = reinterpret_cast<void*>(0x2002); win_b->shortcut_token_ = 21; win_b->toast_handler_token_ = 22;
  win_b->invar_sidebar_ = std::make_unique<ZanInvarSidebar>(1002, &detached_sids);
  auto win_c = std::make_unique<ZanShellView>();
  win_c->browser_ = reinterpret_cast<void*>(0x2003); win_c->shortcut_token_ = 31; win_c->toast_handler_token_ = 32;
  win_c->invar_sidebar_ = std::make_unique<ZanInvarSidebar>(1003, &detached_sids);
  void* const browser_c = win_c->browser_;
  for (ZanShellView* w : {win_a.get(), win_b.get(), win_c.get()}) {
    SetTopToolbarHiddenForBrowser(w->browser_, true);
    SetNativeTopToolbar(w->browser_, true);
    assert(w->ReplacesNativeTabs());
  }

  win_a->win_remote_fallback_sub_ = host.fallback_callbacks_.Add([&] { win_a->OnWinRemoteFallback(); });
  auto killer_sub = host.fallback_callbacks_.Add([&] { win_c.reset(); });
  win_c->win_remote_fallback_sub_ = host.fallback_callbacks_.Add([raw_c = win_c.get()] {
    assert(false && "Destroyed Window C callback must NEVER fire");
    raw_c->OnWinRemoteFallback();
  });
  win_b->win_remote_fallback_sub_ = host.fallback_callbacks_.Add([&] { win_b->OnWinRemoteFallback(); });

  host.FinishTrip();
  host.FinishTrip();  // Idempotent no-op.

  assert(!g_notify_order.empty() && g_notify_order[0] == "release_backdrops" && root_layer.children.empty());
  assert(host.surfaces_.empty() && host.input_views_.empty() && host.ax_trees_.empty() && host.ime_states_.empty());
  assert(host.detached_input_views.size() == 3 && !cc::g_frame_observer_bound && detached_sids.size() == 3);
  auto check_restored = [](const ZanShellView& w, int s_tok, int t_tok) {
    assert(w.needs_fallback_toolbar_ && !w.invar_sidebar_ && !w.visible_ && w.bounds_.w == 0 && !w.ReplacesNativeTabs());
    assert(w.shortcut_token_ == 0 && w.toast_handler_token_ == 0 && w.overlay_->sidebar_cleared && w.mru_switcher_->sidebar_cleared);
    assert(w.parent_view_.layout_invalidated && !w.pre_welcome_unseen);
    assert(!IsTopToolbarHiddenForBrowser(w.browser_) && !IsViewsToolbarHiddenForBrowser(w.browser_) && g_toolbar_refreshed[w.browser_]);
    assert(g_unregistered_shortcut[w.browser_] == s_tok && g_unregistered_toast[w.browser_] == t_tok);
  };
  check_restored(*win_a, 11, 12);
  check_restored(*win_b, 21, 22);
  assert(!win_a->empty_ntp_);
  assert(win_c == nullptr && IsTopToolbarHiddenForBrowser(browser_c) && IsViewsToolbarHiddenForBrowser(browser_c));
  assert(!g_toolbar_refreshed[browser_c] && !g_unregistered_shortcut.count(browser_c) && !g_unregistered_toast.count(browser_c));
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
        # Compile production fail-open teardown snippets for SplitHeader, TopToolbar,
        # EmptyNtpController, and LittleZan under ASan/UBSan.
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

struct ZanInvarLoader {
  bool loaded = true;
  int detach_calls = 0;
  int reply_calls = 0;
  static ZanInvarLoader* g_local;
  static ZanInvarLoader* Get() { return g_local; }
  bool is_loaded() const { return loaded; }
  auto native_view() {
    return [](int32_t sid) -> void* {
      return reinterpret_cast<void*>(static_cast<uintptr_t>(sid));
    };
  }
  auto detach() { return [this](int32_t) { ++detach_calls; }; }
  auto invoke_reply() {
    return [this](int32_t, uint64_t, int, const char*, uint32_t) { ++reply_calls; };
  }
};
ZanInvarLoader* ZanInvarLoader::g_local = nullptr;

void DetachInvarNativeViewPlatform(void*, void*) {}
void SyncRemoteLayer(ZanInvarLoader*, int, void*, int) {}

struct SplitHeaderHarness {
  raw_ptr<ZanInvarLoader> loader_ = nullptr;
  base::CallbackListSubscription remote_fallback_sub_;
  int surface_ = 1;
  void* host_ = reinterpret_cast<void*>(1);
  std::string last_;
  bool carried_ = false;
  base::WeakPtrFactory<SplitHeaderHarness> weak_{this};
  bool mounted() const { return surface_ > 0; }
  void EndPaneDrag() {}
  void ResetSampling() {}
"""
            + split_rel_src
            + r"""
};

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
    weak_.InvalidateWeakPtrs();
  }
"""
            + tb_fb_src
            + r"""
};

struct ZanEmptyNtpController {
  base::CallbackListSubscription remote_fallback_sub_;
  raw_ptr<ZanInvarLoader> owner_ = nullptr;
  int32_t surface_id_ = 1001;
  int unmount_calls = 0;
  bool Unmount() {
    ++unmount_calls;
    owner_ = nullptr;
    surface_id_ = -1;
    return true;
  }
  void OnWinRemoteFallback();
};
"""
            + ntp_fb_src
            + r"""

struct LittleZanBar {
  bool visible = true;
  void SetVisible(bool v) { visible = v; }
};
struct LittleZanHarness {
  struct Widget { bool IsClosed() const { return false; } };
  std::unique_ptr<Widget> widget_ = std::make_unique<Widget>();
  LittleZanBar bar_storage_;
  LittleZanBar* bar_ = &bar_storage_;
  raw_ptr<ZanInvarLoader> owner_ = nullptr;
  int32_t surface_ = -1;
  uint64_t mount_gen_ = 1;
  int url_edit_open_seq_ = 0;
  bool mounted_ = false;
  base::CallbackListSubscription remote_fallback_sub_;
  int handle_calls = 0;
  int contents_obj = 1;
  int* contents_ = &contents_obj;
"""
            + lz_helpers_src
            + "\n"
            + lz_handle_guard_src
            + r"""
};

int main() {
  ZanInvarLoader local;
  local.loaded = false;
  ZanInvarLoader remote;
  ZanInvarLoader::g_local = &local;

  // 1. SplitHeader::Release compiles with real raw_ptr<ZanInvarLoader> and detaches.
  {
    SplitHeaderHarness sh;
    sh.loader_ = &remote;
    sh.Release();
    assert(sh.loader_.get() == nullptr && remote.detach_calls == 1);
  }

  // 2. TopToolbar::OnWinRemoteFallback reaches InvalidateLayout + RefreshTopToolbar
  //    even though Release(false) invalidates weak_.
  {
    TopToolbarHarness tb;
    tb.loader_ = &remote;
    tb.OnWinRemoteFallback();
    assert(tb.p.invalidates == 1 && g_toolbar_refresh_calls == 1);
  }

  // 3. EmptyNtpController::OnWinRemoteFallback cleanly unmounts without remounting.
  {
    ZanEmptyNtpController ntp;
    ntp.owner_ = &remote;
    ntp.OnWinRemoteFallback();
    assert(ntp.unmount_calls == 1 && ntp.owner_.get() == nullptr && ntp.surface_id_ == -1);
  }

  // 4. LittleZan::OnWinRemoteFallback detaches remote bar, hides bar view, and drops
  //    stale mount_gen_ callbacks without dereferencing null owner_.
  {
    LittleZanHarness lz;
    lz.owner_ = &remote;
    lz.surface_ = 1001;
    lz.mounted_ = true;
    lz.url_edit_open_seq_ = 3;
    const uint64_t old_gen = lz.mount_gen_;
    lz.OnWinRemoteFallback();
    assert(lz.owner_.get() == nullptr && lz.surface_ == -1 && !lz.mounted_);
    assert(!lz.bar_storage_.visible && lz.url_edit_open_seq_ == 0);
    assert(lz.NativeBar() == nullptr);
    lz.ReplyIfCurrent(old_gen, 1001, 55, true);
    lz.Handle(old_gen, 1001, 55, "copyUrl", "{}");
    assert(lz.handle_calls == 0 && remote.reply_calls == 0);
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

  void DetachVsync(bool = false) {}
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
  env.shell_enabled = true;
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
        # ZanInvarLoader::ForSurface grants ZAN_INVAR_CAP_SPACE_TIP, and
        # StartWinPrewarmIfEligible() prewarms zan_remote.dll only when
        # EvaluateWinRemoteGate() passes (never loading a legacy shell).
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
            start_prewarm_fn.index("EvaluateWinRemoteGate(remote_env)"),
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
    prewarm_cancel_requested_ = false;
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
  bool prewarm_cancel_requested_ = false;
  base::PlatformThreadHandle prewarm_thread_handle_;
  std::unique_ptr<WinPrewarmThreadDelegate> prewarm_thread_delegate_;
};
std::string ZanInvarLoader::last_prewarm_path;

static bool IsShellEnabled() {
  return !base::CommandLine::ForCurrentProcess()->HasSwitch("disable-zan-shell");
}
static base::FilePath GetRemoteLibraryPath() { return base::FilePath("C:/Zan/zan_remote.dll"); }
static base::FilePath GetGpuReplayLibraryPath() { return base::FilePath("C:/Zan/zan_invar_gpu.dll"); }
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

  // 1. ForSurface("space_tip") routes to Remote() with ZAN_INVAR_CAP_SPACE_TIP.
  ZanInvarLoader::Get()->ResetForTest();
  ZanInvarLoader::Remote()->ResetForTest();
  auto* tip_loader = ZanInvarLoader::ForSurface("space_tip");
  assert(tip_loader == ZanInvarLoader::Remote());
  assert((tip_loader->capabilities() & ZAN_INVAR_CAP_SPACE_TIP) != 0u);
  assert(!ZanInvarLoader::Get()->attempted_);

  // 2. Default browser launch with DLLs present prewarms zan_remote.dll.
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

  // 3. Disabled GPU compositing (--disable-gpu / --disable-gpu-compositing / GpuDataManager)
  //    skips prewarm completely and disables remote cleanly.
  content::GpuDataManager::initialized = false;
  content::GpuDataManager::compositing_disabled = false;
  for (const char* gpu_off : {"disable-gpu", "disable-gpu-compositing"}) {
    cmd.switches.clear();
    cmd.switches[gpu_off] = "";
    assert(IsWinGpuCompositingDisabled());
    ZanInvarLoader::Get()->ResetForTest();
    const int before = base::PlatformThread::create_calls;
    ZanInvarLoader::Get()->StartWinPrewarmIfEligible();
    assert(base::PlatformThread::create_calls == before);
    WinRemoteWinPolicy p;
    auto env = BuildWinRemoteEnvConfig(GetRemoteLibraryPath(), GetGpuReplayLibraryPath(),
                                       !IsWinGpuCompositingDisabled());
    auto d = p.EvaluateStart(env, {1, 0});
    assert(d.action == WinRemoteAction::kDisableRemote &&
           d.reason == WinRemoteFallbackReason::kGpuCompositingUnavailable);
  }
  cmd.switches.clear();
  content::GpuDataManager::initialized = true;
  content::GpuDataManager::compositing_disabled = true;
  assert(IsWinGpuCompositingDisabled());
  {
    ZanInvarLoader::Get()->ResetForTest();
    const int before = base::PlatformThread::create_calls;
    ZanInvarLoader::Get()->StartWinPrewarmIfEligible();
    assert(base::PlatformThread::create_calls == before);
  }
  content::GpuDataManager::initialized = false;
  content::GpuDataManager::compositing_disabled = false;

  // 4. Missing remote DLLs skips prewarm cleanly.
  cmd.switches.clear();
  base::g_existing_paths.clear();
  ZanInvarLoader::Get()->ResetForTest();
  const int before_missing = base::PlatformThread::create_calls;
  ZanInvarLoader::Get()->StartWinPrewarmIfEligible();
  assert(base::PlatformThread::create_calls == before_missing);

  // 5. Child/headless/disabled-shell launches never touch PathExists or spawn prewarm.
  base::g_existing_paths = {"C:/Zan/zan_remote.dll", "C:/Zan/zan_invar_gpu.dll"};
  for (const char* blocker : {"type", "headless", "disable-zan-shell"}) {
    cmd.switches.clear();
    cmd.switches[blocker] = "1";
    ZanInvarLoader::Get()->ResetForTest();
    const int before_create = base::PlatformThread::create_calls;
    const int before_exists = base::g_path_exists_calls;
    ZanInvarLoader::Get()->StartWinPrewarmIfEligible();
    assert(base::PlatformThread::create_calls == before_create);
    assert(base::g_path_exists_calls == before_exists);
  }

  // 6. When Start() returns nullptr at runtime, ForSurface() returns unloaded Get()
  //    (fail-open to Chromium native chrome, never loading a legacy shell).
  cmd.switches.clear();
  ZanInvarLoader::Get()->ResetForTest();
  ZanInvarLoader::Remote()->ResetForTest();
  RemoteHostWin::Get().started = false;
  auto* fallback_loader = ZanInvarLoader::ForSurface("sidebar");
  assert(fallback_loader == ZanInvarLoader::Get() && !fallback_loader->is_loaded());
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
  void InstallFrameBounds() {}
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
  void DetachVsync(bool = false) {}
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
  void DetachVsync(bool = false) {}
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
  env.shell_enabled = true;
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

  // 6. OnGpuInfoUpdate() immediately trips on compositing_disabled or SwiftShader (zero Tick()).
  for (bool swiftshader_case : {false, true}) {
    RemoteHostWin h;
    Arm(h);
    assert(static_cast<bool>(h.provider_));
    content::GpuDataManager::compositing_disabled = !swiftshader_case;
    content::GpuDataManager::GetInstance()->info.swiftshader = swiftshader_case;
    h.OnGpuInfoUpdate();
    assert(h.ui_s.tasks.size() == 1);
    h.ui_s.Drain();
    assert(h.policy_.is_fallen_back() && h.finish_trip_calls == 1 && h.gpu_obs_resets == 1);
    assert(h.policy_.fallback_reason() == WinRemoteFallbackReason::kGpuCompositingUnavailable);
    h.OnGpuInfoUpdate();
    h.ui_s.Drain();
    assert(h.finish_trip_calls == 1);
    content::GpuDataManager::compositing_disabled = false;
    content::GpuDataManager::GetInstance()->info.swiftshader = false;
  }

  // 7. Tick() safety net when SetGpuCompositingDisabled() runs without OnGpuInfoUpdate().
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
