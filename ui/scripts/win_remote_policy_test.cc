#include <cassert>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "chrome/browser/ui/zan/zan_remote_win_policy.h"
#include "gpu/ipc/service/zan/zan_submissions.h"

namespace {

int g_checks = 0;

#define CHECK(cond)                                                        \
  do {                                                                     \
    ++g_checks;                                                            \
    if (!(cond)) {                                                         \
      std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
      return 1;                                                            \
    }                                                                      \
  } while (0)

struct FakeWrite {
  std::vector<std::string>* log = nullptr;
  int id = 0;
  int ended = -1;

  ~FakeWrite() {
    if (log) {
      log->push_back("dtor:" + std::to_string(id));
    }
  }

  void End(bool ok) {
    assert(ended == -1);
    ended = ok ? 1 : 0;
    if (log) {
      log->push_back("end:" + std::to_string(id) + ":" + (ok ? "ok" : "fail"));
    }
  }
};

struct FakeClient {
  bool connected = true;
  int* done_calls = nullptr;
  bool* last_deliver = nullptr;
  bool* last_settling = nullptr;
  std::optional<std::vector<uint8_t>>* last_report = nullptr;
  std::vector<std::string>* log = nullptr;
  int id = 0;

  bool is_connected() const { return connected; }
  FakeClient* operator->() { return this; }

  void Done(bool deliver,
            bool settling,
            std::optional<std::vector<uint8_t>> report) {
    if (done_calls)
      ++(*done_calls);
    if (last_deliver)
      *last_deliver = deliver;
    if (last_settling)
      *last_settling = settling;
    if (last_report)
      *last_report = std::move(report);
    if (log) {
      log->push_back("done:" + std::to_string(id) + ":" +
                     (deliver ? "1" : "0"));
    }
  }
};

struct FakeMetalSlot {
  ZanLease key;
  std::unique_ptr<FakeWrite> write;
  bool cmd_completed = false;
  int id = 0;
  FakeClient client;
  bool cancelled = false;
};

struct FakeD3D11Slot {
  ZanLease key;
  std::unique_ptr<FakeWrite> write;
  FakeClient client;
  bool cancelled = false;
};

// Compile-time type safety: Finish's `completed` parameter MUST accept only
// `bool` or a predicate invocable as `bool(const Slot&)`. A wrong-signature
// captureless lambda `[](FakeMetalSlot&) { return false; }` must NOT decay to
// a function pointer and convert to `bool(true)`!
template <class Subs, class Completed>
concept CanCallFinish =
    requires(Subs& s, Completed&& c) {
      s.Finish(1,
               std::forward<Completed>(c),
               [](ZanLease) { return true; },
               [](uint32_t) { return false; },
               [] { return std::optional<std::vector<uint8_t>>(); });
    };

using MetalSubs = gpu::ZanSubmissions<int, FakeMetalSlot>;
using BadMutLambda = decltype([](FakeMetalSlot&) { return false; });
using GoodConstLambda = decltype([](const FakeMetalSlot&) { return false; });
static_assert(CanCallFinish<MetalSubs, bool>);
static_assert(CanCallFinish<MetalSubs, GoodConstLambda>);
static_assert(!CanCallFinish<MetalSubs, BadMutLambda>);
static_assert(!CanCallFinish<MetalSubs, int>);
static_assert(!CanCallFinish<MetalSubs, void*>);

int TestSubmissionsMetalAsync() {
  std::vector<std::string> log;
  gpu::ZanSubmissions<int, FakeMetalSlot> subs;

  // 1. Happy path: async completion predicate returns true -> deliver=true,
  //    mailbox stays busy until exact-key Release.
  subs.Register(1);
  CHECK(subs.Available(1));
  const ZanLease k1{1, 10, 1, 100, 0};
  auto w1 = std::make_unique<FakeWrite>();
  w1->log = &log;
  w1->id = 1;
  FakeWrite* w1_raw = w1.get();
  int c1_done = 0;
  bool c1_deliver = false;
  bool c1_settling = false;
  std::optional<std::vector<uint8_t>> c1_report;
  FakeClient c1;
  c1.done_calls = &c1_done;
  c1.last_deliver = &c1_deliver;
  c1.last_settling = &c1_settling;
  c1.last_report = &c1_report;
  c1.log = &log;
  c1.id = 1;
  subs.Add(1, FakeMetalSlot{k1, std::move(w1), true, 1, c1, false});
  CHECK(!subs.Available(1));

  // Wrong-key Release while in flight must be rejected.
  ZanLease wrong_k1 = k1;
  wrong_k1.serial = 999;
  CHECK(!subs.Release(1, wrong_k1));

  int retires = 0;
  bool finished = subs.Finish(
      1,
      [](const FakeMetalSlot& s) { return s.cmd_completed; },
      [&](ZanLease k) {
        log.push_back("retire:1");
        ++retires;
        return k == k1;
      },
      [](uint32_t surface) { return surface == 100u; },
      [] {
        return std::optional<std::vector<uint8_t>>(
            std::vector<uint8_t>{7u, 9u});
      });
  CHECK(finished);
  CHECK(retires == 1);
  CHECK(!subs.Available(1));
  CHECK(c1_done == 1 && c1_deliver && c1_settling);
  CHECK(c1_report.has_value() && c1_report->size() == 2 &&
        (*c1_report)[0] == 7u && (*c1_report)[1] == 9u);
  // Order must be: write->End(true) -> ~FakeWrite() -> retire -> client->Done(true).
  CHECK(log.size() == 4);
  CHECK(log[0] == "end:1:ok");
  CHECK(log[1] == "dtor:1");
  CHECK(log[2] == "retire:1");
  CHECK(log[3] == "done:1:1");
  (void)w1_raw;

  // Exact-key Release makes mailbox available again; wrong key still rejected.
  CHECK(!subs.Release(1, wrong_k1));
  CHECK(subs.Release(1, k1));
  CHECK(subs.Available(1));

  // 2. Anti-fake-green #1: Metal command buffer error (completed == false)
  //    must end write with false, NOT deliver, and forget mailbox.
  log.clear();
  subs.Register(2);
  const ZanLease k2{1, 10, 2, 100, 1};
  auto w2 = std::make_unique<FakeWrite>();
  w2->log = &log;
  w2->id = 2;
  FakeClient c2;
  c2.log = &log;
  c2.id = 2;
  subs.Add(2, FakeMetalSlot{k2, std::move(w2), false, 2, c2, false});
  bool ok2 = subs.Finish(
      2,
      [](const FakeMetalSlot& s) { return s.cmd_completed; },
      [&](ZanLease) {
        log.push_back("retire:2");
        return true;
      },
      [](uint32_t) { return true; },
      [] { return std::optional<std::vector<uint8_t>>(); });
  CHECK(ok2);
  CHECK(!subs.Available(2));
  CHECK(log.size() == 4);
  CHECK(log[0] == "end:2:fail");
  CHECK(log[1] == "dtor:2");
  CHECK(log[2] == "retire:2");
  CHECK(log[3] == "done:2:0");

  // Short-circuit check: after Forget(box), Finish MUST NOT evaluate `completed`.
  log.clear();
  subs.Register(22);
  const ZanLease k22{1, 10, 22, 100, 1};
  auto w22 = std::make_unique<FakeWrite>();
  w22->log = &log;
  w22->id = 22;
  FakeClient c22;
  c22.log = &log;
  c22.id = 22;
  subs.Add(22, FakeMetalSlot{k22, std::move(w22), true, 22, c22, false});
  subs.Forget(22);
  int predicate_calls = 0;
  CHECK(subs.Finish(
      22,
      [&](const FakeMetalSlot& s) {
        ++predicate_calls;
        return s.cmd_completed;
      },
      [&](ZanLease) {
        log.push_back("retire:22");
        return true;
      },
      [](uint32_t) { return true; },
      [] { return std::optional<std::vector<uint8_t>>(); }));
  CHECK(predicate_calls == 0);
  CHECK(log.size() == 4);
  CHECK(log[0] == "end:22:fail");
  CHECK(log[1] == "dtor:22");
  CHECK(log[2] == "retire:22");
  CHECK(log[3] == "done:22:0");

  // 3. Anti-fake-green #2: Cancel via Release(box, key) while in flight ->
  //    write ends ok, retired once, deliver=false, mailbox returns available.
  log.clear();
  subs.Register(3);
  const ZanLease k3{1, 10, 3, 100, 2};
  auto w3 = std::make_unique<FakeWrite>();
  w3->log = &log;
  w3->id = 3;
  FakeClient c3;
  c3.log = &log;
  c3.id = 3;
  subs.Add(3, FakeMetalSlot{k3, std::move(w3), true, 3, c3, false});
  CHECK(subs.Release(3, k3));
  CHECK(subs.Finish(
      3,
      [](const FakeMetalSlot& s) { return s.cmd_completed; },
      [&](ZanLease) {
        log.push_back("retire:3");
        return true;
      },
      [](uint32_t) { return true; },
      [] { return std::optional<std::vector<uint8_t>>(); }));
  CHECK(subs.Available(3));
  CHECK(log.size() == 4);
  CHECK(log[0] == "end:3:ok");
  CHECK(log[1] == "dtor:3");
  CHECK(log[2] == "retire:3");
  CHECK(log[3] == "done:3:0");

  // 4. Anti-fake-green #3: Disconnected client -> deliver=false, report still
  //    taken, mailbox remains available; retire failure -> Forget(box) & false.
  log.clear();
  subs.Register(4);
  const ZanLease k4{1, 10, 4, 100, 0};
  auto w4 = std::make_unique<FakeWrite>();
  w4->log = &log;
  w4->id = 4;
  FakeClient c4;
  c4.connected = false;
  c4.log = &log;
  c4.id = 4;
  subs.Add(4, FakeMetalSlot{k4, std::move(w4), true, 4, c4, false});
  int report_calls = 0;
  CHECK(subs.Finish(
      4,
      [](const FakeMetalSlot& s) { return s.cmd_completed; },
      [&](ZanLease) {
        log.push_back("retire:4");
        return true;
      },
      [](uint32_t) { return true; },
      [&] {
        ++report_calls;
        return std::optional<std::vector<uint8_t>>();
      }));
  CHECK(report_calls == 1);
  CHECK(subs.Available(4));
  CHECK(log[3] == "done:4:0");

  // Retire returning false must return false and Forget(box).
  log.clear();
  const ZanLease k4b{1, 10, 5, 100, 1};
  auto w4b = std::make_unique<FakeWrite>();
  w4b->log = &log;
  w4b->id = 41;
  FakeClient c4b;
  c4b.log = &log;
  c4b.id = 41;
  subs.Add(4, FakeMetalSlot{k4b, std::move(w4b), true, 41, c4b, false});
  CHECK(!subs.Finish(
      4,
      [](const FakeMetalSlot& s) { return s.cmd_completed; },
      [&](ZanLease) {
        log.push_back("retire:41");
        return false;
      },
      [](uint32_t) { return true; },
      [] { return std::optional<std::vector<uint8_t>>(); }));
  CHECK(!subs.Available(4));
  CHECK(log[3] == "done:41:0");

  // 5. Anti-fake-green #4: Drain(retire, wait) waits BEFORE End(false) BEFORE
  //    retire on every in-flight slot, destroys writes at slots_.clear() after
  //    the loop (matching original Metal Drain order), and propagates retire
  //    failure.
  log.clear();
  subs.Register(5);
  subs.Register(6);
  const ZanLease k5{1, 10, 6, 100, 0};
  const ZanLease k6{1, 10, 7, 100, 1};
  auto w5 = std::make_unique<FakeWrite>();
  w5->log = &log;
  w5->id = 5;
  auto w6 = std::make_unique<FakeWrite>();
  w6->log = &log;
  w6->id = 6;
  subs.Add(5, FakeMetalSlot{k5, std::move(w5), false, 5, FakeClient{}, false});
  subs.Add(6, FakeMetalSlot{k6, std::move(w6), false, 6, FakeClient{}, false});
  bool drain_ok = subs.Drain(
      [&](ZanLease k) {
        log.push_back("retire:" + std::to_string(k.serial));
        return k.serial != 7;  // Fail retire on k6.
      },
      [&](FakeMetalSlot& s) {
        log.push_back("wait:" + std::to_string(s.id));
        s.cmd_completed = true;
      });
  CHECK(!drain_ok);
  CHECK(!subs.Available(5));
  CHECK(!subs.Available(6));
  CHECK(log.size() == 8);
  CHECK(log[0] == "wait:5");
  CHECK(log[1] == "end:5:fail");
  CHECK(log[2] == "retire:6");
  CHECK(log[3] == "wait:6");
  CHECK(log[4] == "end:6:fail");
  CHECK(log[5] == "retire:7");
  // std::map::clear() node destruction order varies between libc++ and
  // libstdc++; both destructors MUST run after all retire() calls.
  CHECK((log[6] == "dtor:5" && log[7] == "dtor:6") ||
        (log[6] == "dtor:6" && log[7] == "dtor:5"));

  // Missing box Finish returns false cleanly.
  CHECK(!subs.Finish(
      999,
      [](const FakeMetalSlot&) { return true; },
      [](ZanLease) { return true; },
      [](uint32_t) { return false; },
      [] { return std::optional<std::vector<uint8_t>>(); }));
  return 0;
}

int TestSubmissionsD3D11Sync() {
  std::vector<std::string> log;
  gpu::ZanSubmissions<int, FakeD3D11Slot> subs;

  // 1. Synchronous immediate-context completion using bool overload.
  subs.Register(10);
  const ZanLease k10{2, 1, 1, 7, 0};
  auto w10 = std::make_unique<FakeWrite>();
  w10->log = &log;
  w10->id = 10;
  FakeClient c10;
  c10.log = &log;
  c10.id = 10;
  subs.Add(10, FakeD3D11Slot{k10, std::move(w10), c10, false});
  CHECK(subs.Finish(
      10,
      /*completed=*/true,
      [&](ZanLease k) {
        log.push_back("retire:10");
        return k == k10;
      },
      [](uint32_t) { return false; },
      [] { return std::optional<std::vector<uint8_t>>(); }));
  CHECK(!subs.Available(10));
  CHECK(log.size() == 4);
  CHECK(log[0] == "end:10:ok");
  CHECK(log[1] == "dtor:10");
  CHECK(log[2] == "retire:10");
  CHECK(log[3] == "done:10:1");
  CHECK(subs.Release(10, k10));
  CHECK(subs.Available(10));

  // 2. IV_DEVICE_LOST during D3D11 encode: completed=false forgets mailbox.
  log.clear();
  const ZanLease k11{2, 1, 2, 7, 1};
  auto w11 = std::make_unique<FakeWrite>();
  w11->log = &log;
  w11->id = 11;
  FakeClient c11;
  c11.log = &log;
  c11.id = 11;
  subs.Add(10, FakeD3D11Slot{k11, std::move(w11), c11, false});
  CHECK(subs.Finish(
      10,
      /*completed=*/false,
      [&](ZanLease) {
        log.push_back("retire:11");
        return true;
      },
      [](uint32_t) { return false; },
      [] { return std::optional<std::vector<uint8_t>>(); }));
  CHECK(!subs.Available(10));
  CHECK(log[0] == "end:11:fail");
  CHECK(log[1] == "dtor:11");
  CHECK(log[3] == "done:11:0");

  // 3. IV_DEVICE_LOST fast Drain (1-arg overload, no async wait callback).
  log.clear();
  subs.Register(20);
  const ZanLease k20{2, 1, 3, 7, 2};
  auto w20 = std::make_unique<FakeWrite>();
  w20->log = &log;
  w20->id = 20;
  subs.Add(20, FakeD3D11Slot{k20, std::move(w20), FakeClient{}, false});
  CHECK(subs.Drain([&](ZanLease k) {
    log.push_back("retire:" + std::to_string(k.serial));
    return k == k20;
  }));
  CHECK(!subs.Available(20));
  CHECK(log.size() == 3);
  CHECK(log[0] == "end:20:fail");
  CHECK(log[1] == "retire:3");
  CHECK(log[2] == "dtor:20");
  return 0;
}

int TestWinRemotePolicy() {
  using zan::EvaluateWinRemoteGate;
  using zan::WinAdapterLuid;
  using zan::WinRemoteAction;
  using zan::WinRemoteDecision;
  using zan::WinRemoteEnvConfig;
  using zan::WinRemoteFallbackReason;
  using zan::WinRemoteFallbackReasonName;
  using zan::WinRemotePolicyConfig;
  using zan::WinRemoteWinPolicy;

  // 1. Feature switch & environment gate.
  {
    WinRemoteEnvConfig env;
    env.shell_enabled = false;
    env.explicit_enable = true;
    env.gpu_compositing_available = true;
    CHECK(EvaluateWinRemoteGate(env) ==
          WinRemoteFallbackReason::kDisabledBySwitch);

    // Explicit disable overrides explicit enable and default_enabled.
    env.shell_enabled = true;
    env.explicit_disable = true;
    env.default_enabled = true;
    CHECK(EvaluateWinRemoteGate(env) ==
          WinRemoteFallbackReason::kDisabledBySwitch);

    // Neither explicit_enable nor default_enabled -> disabled.
    env.explicit_disable = false;
    env.explicit_enable = false;
    env.default_enabled = false;
    CHECK(EvaluateWinRemoteGate(env) ==
          WinRemoteFallbackReason::kDisabledBySwitch);

    // GPU compositing unavailable -> kGpuCompositingUnavailable.
    env.explicit_enable = true;
    env.gpu_compositing_available = false;
    CHECK(EvaluateWinRemoteGate(env) ==
          WinRemoteFallbackReason::kGpuCompositingUnavailable);

    // Missing DLLs -> kMissingDlls.
    env.gpu_compositing_available = true;
    env.dlls_available = false;
    CHECK(EvaluateWinRemoteGate(env) == WinRemoteFallbackReason::kMissingDlls);

    // All satisfied -> kNone.
    env.dlls_available = true;
    CHECK(EvaluateWinRemoteGate(env) == WinRemoteFallbackReason::kNone);
  }

  // 1a. ADR-012 Phase C Step 1 default-on matrix (default_enabled = true,
  //     explicit_enable = false): activates remote when DLLs + GPU + LUID are
  //     valid, and falls back cleanly on --disable-zan-win-remote-gpu,
  //     --zan-invar-lib override, missing DLLs, or unavailable GPU compositing.
  {
    const WinAdapterLuid valid_luid{0x2468u, 0};

    WinRemoteEnvConfig default_on;
    default_on.default_enabled = true;
    default_on.gpu_compositing_available = true;
    default_on.dlls_available = true;
    WinRemoteWinPolicy p_ok;
    const WinRemoteDecision d_ok = p_ok.EvaluateStart(default_on, valid_luid);
    CHECK(d_ok.action == WinRemoteAction::kUseRemote);
    CHECK(d_ok.reason == WinRemoteFallbackReason::kNone);
    CHECK(p_ok.is_active() && !p_ok.is_fallen_back());

    WinRemoteEnvConfig escaped = default_on;
    escaped.explicit_disable = true;
    WinRemoteWinPolicy p_escaped;
    const WinRemoteDecision d_escaped =
        p_escaped.EvaluateStart(escaped, valid_luid);
    CHECK(d_escaped.action == WinRemoteAction::kFallbackToLegacy);
    CHECK(d_escaped.reason == WinRemoteFallbackReason::kDisabledBySwitch);
    CHECK(p_escaped.is_fallen_back() && !p_escaped.is_active());

    WinRemoteEnvConfig local_override = default_on;
    local_override.local_lib_override = true;
    WinRemoteWinPolicy p_override;
    const WinRemoteDecision d_override =
        p_override.EvaluateStart(local_override, valid_luid);
    CHECK(d_override.action == WinRemoteAction::kFallbackToLegacy);
    CHECK(d_override.reason == WinRemoteFallbackReason::kDisabledBySwitch);
    CHECK(p_override.is_fallen_back() && !p_override.is_active());

    WinRemoteEnvConfig no_dlls = default_on;
    no_dlls.dlls_available = false;
    WinRemoteWinPolicy p_no_dlls;
    const WinRemoteDecision d_no_dlls =
        p_no_dlls.EvaluateStart(no_dlls, valid_luid);
    CHECK(d_no_dlls.action == WinRemoteAction::kFallbackToLegacy);
    CHECK(d_no_dlls.reason == WinRemoteFallbackReason::kMissingDlls);
    CHECK(p_no_dlls.is_fallen_back() && !p_no_dlls.is_active());

    WinRemoteEnvConfig no_gpu = default_on;
    no_gpu.gpu_compositing_available = false;
    WinRemoteWinPolicy p_no_gpu;
    const WinRemoteDecision d_no_gpu =
        p_no_gpu.EvaluateStart(no_gpu, valid_luid);
    CHECK(d_no_gpu.action == WinRemoteAction::kFallbackToLegacy);
    CHECK(d_no_gpu.reason == WinRemoteFallbackReason::kGpuCompositingUnavailable);
    CHECK(p_no_gpu.is_fallen_back() && !p_no_gpu.is_active());
  }

  // 1b. P1: EvaluateStart is the sole activation entry. Pre-start calls to
  //     OnAdapterLuid / OnDeviceLost MUST return kIgnore with zero state
  //     mutation, and must not bypass gate or consume recovery budget.
  {
    WinRemoteWinPolicy policy;
    const WinAdapterLuid luid{1u, 0};
    for (int i = 0; i < 5; ++i) {
      const WinRemoteDecision dl = policy.OnAdapterLuid(luid);
      CHECK(dl.action == WinRemoteAction::kIgnore);
      CHECK(dl.epoch == 1u);
      CHECK(dl.reason == WinRemoteFallbackReason::kNone);
      const WinRemoteDecision d0 = policy.OnAdapterLuid(WinAdapterLuid{0u, 0});
      CHECK(d0.action == WinRemoteAction::kIgnore);
      const WinRemoteDecision dloss = policy.OnDeviceLost(i * 100);
      CHECK(dloss.action == WinRemoteAction::kIgnore);
      CHECK(dloss.epoch == 1u);
      CHECK(dloss.reason == WinRemoteFallbackReason::kNone);
    }
    CHECK(!policy.is_active());
    CHECK(!policy.is_fallen_back());
    CHECK(policy.epoch() == 1u);
    CHECK(!policy.bound_luid().IsValid());
    CHECK(policy.recent_loss_count() == 0u);
    CHECK(policy.total_recoveries() == 0u);

    // Normal EvaluateStart still activates cleanly at epoch 1.
    WinRemoteEnvConfig env;
    env.explicit_enable = true;
    env.gpu_compositing_available = true;
    const WinRemoteDecision started = policy.EvaluateStart(env, luid);
    CHECK(started.action == WinRemoteAction::kUseRemote);
    CHECK(started.epoch == 1u);
    CHECK(policy.is_active());
  }
  {
    WinRemoteWinPolicy policy;
    CHECK(policy.OnAdapterLuid(WinAdapterLuid{9u, 0}).action ==
          WinRemoteAction::kIgnore);
    WinRemoteEnvConfig disabled_env;
    disabled_env.explicit_disable = true;
    disabled_env.gpu_compositing_available = true;
    const WinRemoteDecision rejected =
        policy.EvaluateStart(disabled_env, WinAdapterLuid{9u, 0});
    CHECK(rejected.action == WinRemoteAction::kFallbackToLegacy);
    CHECK(rejected.reason == WinRemoteFallbackReason::kDisabledBySwitch);
    CHECK(policy.is_fallen_back());
  }

  // 2. Invalid LUID rejected at start without activating remote path.
  {
    WinRemoteWinPolicy policy;
    WinRemoteEnvConfig env;
    env.explicit_enable = true;
    env.gpu_compositing_available = true;
    const WinAdapterLuid zero_luid{0u, 0};
    CHECK(!zero_luid.IsValid());
    const WinRemoteDecision d = policy.EvaluateStart(env, zero_luid);
    CHECK(d.action == WinRemoteAction::kFallbackToLegacy);
    CHECK(d.reason == WinRemoteFallbackReason::kInvalidAdapterLuid);
    CHECK(policy.is_fallen_back());
    CHECK(!policy.is_active());
    CHECK(std::string(WinRemoteFallbackReasonName(d.reason)) ==
          "invalid_adapter_luid");
  }

  // 3. LUID matching, adapter switch -> rebuild at epoch + 1 (not a device loss),
  //    and subsequent invalid LUID -> fallback.
  {
    WinRemoteWinPolicy policy;
    WinRemoteEnvConfig env;
    env.default_enabled = true;
    env.gpu_compositing_available = true;
    const WinAdapterLuid luid_a{0x1234u, 0};
    const WinAdapterLuid luid_b{0x5678u, 1};
    CHECK(luid_a.IsValid() && luid_b.IsValid() && luid_a != luid_b);

    const WinRemoteDecision d0 = policy.EvaluateStart(env, luid_a);
    CHECK(d0.action == WinRemoteAction::kUseRemote);
    CHECK(d0.epoch == 1u);
    CHECK(d0.reason == WinRemoteFallbackReason::kNone);
    CHECK(policy.bound_luid() == luid_a);

    // Same LUID -> no rebuild, epoch unchanged.
    const WinRemoteDecision d1 = policy.OnAdapterLuid(luid_a);
    CHECK(d1.action == WinRemoteAction::kUseRemote);
    CHECK(d1.epoch == 1u);

    // LUID changes -> rebuild with epoch + 1, does NOT count as device loss.
    const WinRemoteDecision d2 = policy.OnAdapterLuid(luid_b);
    CHECK(d2.action == WinRemoteAction::kRebuildRemote);
    CHECK(d2.epoch == 2u);
    CHECK(policy.bound_luid() == luid_b);
    CHECK(policy.recent_loss_count() == 0u);
    CHECK(policy.total_recoveries() == 0u);

    // Invalid LUID after active -> fallback with epoch advance.
    const WinRemoteDecision d3 = policy.OnAdapterLuid(WinAdapterLuid{0u, 0});
    CHECK(d3.action == WinRemoteAction::kFallbackToLegacy);
    CHECK(d3.epoch == 3u);
    CHECK(d3.reason == WinRemoteFallbackReason::kInvalidAdapterLuid);
    CHECK(policy.is_fallen_back());
  }

  // 4. IV_DEVICE_LOST: strict epoch + 1, recovery below threshold, automatic
  //    circuit-breaker fallback to ADR-007 at threshold (sticky).
  {
    WinRemotePolicyConfig cfg;
    cfg.max_losses_before_fallback = 3;
    cfg.loss_window_ms = 60'000;
    cfg.stable_presents_to_reset = 30;
    cfg.initial_epoch = 1;
    WinRemoteWinPolicy policy(cfg);

    WinRemoteEnvConfig env;
    env.explicit_enable = true;
    env.gpu_compositing_available = true;
    const WinAdapterLuid luid{0xABCDu, 0};
    CHECK(policy.EvaluateStart(env, luid).action == WinRemoteAction::kUseRemote);

    const WinRemoteDecision l1 = policy.OnDeviceLost(10'000);
    CHECK(l1.action == WinRemoteAction::kRebuildRemote);
    CHECK(l1.epoch == 2u);
    CHECK(l1.reason == WinRemoteFallbackReason::kNone);
    CHECK(policy.recent_loss_count() == 1u);
    CHECK(policy.total_recoveries() == 1u);

    const WinRemoteDecision l2 = policy.OnDeviceLost(25'000);
    CHECK(l2.action == WinRemoteAction::kRebuildRemote);
    CHECK(l2.epoch == 3u);
    CHECK(policy.recent_loss_count() == 2u);
    CHECK(policy.total_recoveries() == 2u);

    // 3rd loss within 60s window trips circuit breaker -> ADR-007 fallback.
    const WinRemoteDecision l3 = policy.OnDeviceLost(40'000);
    CHECK(l3.action == WinRemoteAction::kFallbackToLegacy);
    CHECK(l3.epoch == 4u);
    CHECK(l3.reason == WinRemoteFallbackReason::kDeviceLostBudgetExceeded);
    CHECK(policy.is_fallen_back());
    CHECK(!policy.is_active());
    CHECK(std::string(WinRemoteFallbackReasonName(l3.reason)) ==
          "device_lost_budget_exceeded");

    // Sticky fallback: later calls cannot re-enter remote mode.
    CHECK(policy.EvaluateStart(env, luid).action ==
          WinRemoteAction::kFallbackToLegacy);
    CHECK(policy.OnAdapterLuid(luid).action ==
          WinRemoteAction::kFallbackToLegacy);
    CHECK(policy.OnDeviceLost(200'000).action ==
          WinRemoteAction::kFallbackToLegacy);
    CHECK(!policy.OnPresentSuccess());
  }

  // 5. Sliding window expiry, exact boundary, out-of-order timestamps,
  //    INT64_MIN->0 unsigned diff, and loss_window_ms <= 0 lifetime mode.
  {
    // Out-of-order 60000 -> 0 -> 60001 with 60000ms window:
    // At 0, `60000 - 0 >= 60000` so the stale out-of-order `0` is pruned
    // immediately (count stays 1); at 60001, both 60000 and 60001 remain (2).
    WinRemotePolicyConfig cfg;
    cfg.max_losses_before_fallback = 3;
    cfg.loss_window_ms = 60'000;
    WinRemoteWinPolicy policy(cfg);
    WinRemoteEnvConfig env;
    env.explicit_enable = true;
    env.gpu_compositing_available = true;
    CHECK(policy.EvaluateStart(env, WinAdapterLuid{1u, 0}).action ==
          WinRemoteAction::kUseRemote);

    CHECK(policy.OnDeviceLost(60'000).action ==
          WinRemoteAction::kRebuildRemote);
    CHECK(policy.OnDeviceLost(0).action == WinRemoteAction::kRebuildRemote);
    CHECK(policy.recent_loss_count() == 1u);
    const WinRemoteDecision d3 = policy.OnDeviceLost(60'001);
    CHECK(d3.action == WinRemoteAction::kRebuildRemote);
    CHECK(d3.epoch == 4u);
    CHECK(policy.recent_loss_count() == 2u);
  }
  {
    // Out-of-order 60000 -> 60001 -> 0 with 60000ms window:
    // The late-arriving expired `0` MUST NOT be counted as a 3rd in-window
    // loss and falsely trip fallback (epoch still advances to 4, count stays 2).
    WinRemotePolicyConfig cfg;
    cfg.max_losses_before_fallback = 3;
    cfg.loss_window_ms = 60'000;
    WinRemoteWinPolicy policy(cfg);
    WinRemoteEnvConfig env;
    env.explicit_enable = true;
    env.gpu_compositing_available = true;
    CHECK(policy.EvaluateStart(env, WinAdapterLuid{1u, 0}).action ==
          WinRemoteAction::kUseRemote);

    CHECK(policy.OnDeviceLost(60'000).action ==
          WinRemoteAction::kRebuildRemote);
    CHECK(policy.OnDeviceLost(60'001).action ==
          WinRemoteAction::kRebuildRemote);
    const WinRemoteDecision late = policy.OnDeviceLost(0);
    CHECK(late.action == WinRemoteAction::kRebuildRemote);
    CHECK(late.epoch == 4u);
    CHECK(policy.recent_loss_count() == 2u);
    CHECK(!policy.is_fallen_back());
  }
  {
    // INT64_MIN -> 0 with 60000ms window: unsigned subtraction avoids signed
    // overflow and prunes INT64_MIN cleanly.
    WinRemotePolicyConfig cfg;
    cfg.max_losses_before_fallback = 3;
    cfg.loss_window_ms = 60'000;
    WinRemoteWinPolicy policy(cfg);
    WinRemoteEnvConfig env;
    env.explicit_enable = true;
    env.gpu_compositing_available = true;
    CHECK(policy.EvaluateStart(env, WinAdapterLuid{1u, 0}).action ==
          WinRemoteAction::kUseRemote);

    CHECK(policy.OnDeviceLost(std::numeric_limits<int64_t>::min()).action ==
          WinRemoteAction::kRebuildRemote);
    CHECK(policy.OnDeviceLost(0).action == WinRemoteAction::kRebuildRemote);
    CHECK(policy.recent_loss_count() == 1u);
  }
  {
    // Exact `== loss_window_ms` (60000 ms) boundary prunes the entry at 1000.
    WinRemotePolicyConfig cfg;
    cfg.max_losses_before_fallback = 3;
    cfg.loss_window_ms = 60'000;
    WinRemoteWinPolicy policy(cfg);
    WinRemoteEnvConfig env;
    env.explicit_enable = true;
    env.gpu_compositing_available = true;
    CHECK(policy.EvaluateStart(env, WinAdapterLuid{1u, 0}).action ==
          WinRemoteAction::kUseRemote);

    CHECK(policy.OnDeviceLost(1'000).action == WinRemoteAction::kRebuildRemote);
    CHECK(policy.OnDeviceLost(2'000).action == WinRemoteAction::kRebuildRemote);
    // 61000 - 1000 == 60000 (exact boundary) -> 1000 pruned, 2000 kept.
    const WinRemoteDecision d = policy.OnDeviceLost(61'000);
    CHECK(d.action == WinRemoteAction::kRebuildRemote);
    CHECK(d.epoch == 4u);
    CHECK(policy.recent_loss_count() == 2u);
  }
  {
    // loss_window_ms <= 0 means lifetime counting (never expires).
    WinRemotePolicyConfig cfg;
    cfg.max_losses_before_fallback = 3;
    cfg.loss_window_ms = 0;
    WinRemoteWinPolicy policy(cfg);
    WinRemoteEnvConfig env;
    env.explicit_enable = true;
    env.gpu_compositing_available = true;
    CHECK(policy.EvaluateStart(env, WinAdapterLuid{1u, 0}).action ==
          WinRemoteAction::kUseRemote);

    CHECK(policy.OnDeviceLost(0).action == WinRemoteAction::kRebuildRemote);
    CHECK(policy.OnDeviceLost(10'000'000).action ==
          WinRemoteAction::kRebuildRemote);
    const WinRemoteDecision d3 = policy.OnDeviceLost(99'000'000);
    CHECK(d3.action == WinRemoteAction::kFallbackToLegacy);
    CHECK(d3.reason == WinRemoteFallbackReason::kDeviceLostBudgetExceeded);
  }
  {
    // Active-state second EvaluateStart with disabled gate advances epoch.
    WinRemoteWinPolicy policy;
    WinRemoteEnvConfig env;
    env.explicit_enable = true;
    env.gpu_compositing_available = true;
    CHECK(policy.EvaluateStart(env, WinAdapterLuid{1u, 0}).epoch == 1u);
    env.explicit_disable = true;
    const WinRemoteDecision exit_d =
        policy.EvaluateStart(env, WinAdapterLuid{1u, 0});
    CHECK(exit_d.action == WinRemoteAction::kFallbackToLegacy);
    CHECK(exit_d.reason == WinRemoteFallbackReason::kDisabledBySwitch);
    CHECK(exit_d.epoch == 2u);
  }
  {
    // initial_epoch = UINT64_MAX: must NEVER wrap to 0; trips fallback cleanly.
    WinRemotePolicyConfig cfg;
    cfg.initial_epoch = UINT64_MAX;
    WinRemoteWinPolicy policy(cfg);
    WinRemoteEnvConfig env;
    env.explicit_enable = true;
    env.gpu_compositing_available = true;
    const WinRemoteDecision start =
        policy.EvaluateStart(env, WinAdapterLuid{1u, 0});
    CHECK(start.action == WinRemoteAction::kUseRemote);
    CHECK(start.epoch == UINT64_MAX);
    const WinRemoteDecision lost = policy.OnDeviceLost(1'000);
    CHECK(lost.action == WinRemoteAction::kFallbackToLegacy);
    CHECK(lost.epoch == UINT64_MAX);
    CHECK(lost.reason == WinRemoteFallbackReason::kPermanentHostFailure);
    CHECK(policy.is_fallen_back());
  }

  // 6. Stable presentations reset the loss budget.
  {
    WinRemotePolicyConfig cfg;
    cfg.max_losses_before_fallback = 3;
    cfg.loss_window_ms = 60'000;
    cfg.stable_presents_to_reset = 5;
    cfg.stable_duration_ms_to_reset = 0;
    WinRemoteWinPolicy policy(cfg);
    WinRemoteEnvConfig env;
    env.explicit_enable = true;
    env.gpu_compositing_available = true;
    CHECK(policy.EvaluateStart(env, WinAdapterLuid{42u, 0}).action ==
          WinRemoteAction::kUseRemote);

    CHECK(policy.OnDeviceLost(1'000).action == WinRemoteAction::kRebuildRemote);
    CHECK(policy.OnDeviceLost(2'000).action == WinRemoteAction::kRebuildRemote);
    CHECK(policy.recent_loss_count() == 2u);

    for (int i = 0; i < 4; ++i) {
      CHECK(!policy.OnPresentSuccess());
      CHECK(policy.recent_loss_count() == 2u);
    }
    // 5th consecutive present resets the loss budget!
    CHECK(policy.OnPresentSuccess());
    CHECK(policy.recent_loss_count() == 0u);
    CHECK(policy.consecutive_presents() == 5u);

    // Subsequent 2 losses within the same 60s window now recover cleanly.
    CHECK(policy.OnDeviceLost(3'000).action == WinRemoteAction::kRebuildRemote);
    CHECK(policy.consecutive_presents() == 0u);
    CHECK(policy.OnDeviceLost(4'000).action == WinRemoteAction::kRebuildRemote);
    CHECK(!policy.is_fallen_back());
    CHECK(policy.epoch() == 5u);
  }

  // Sixty good frames between crashes must not erase the prior loss.
  {
    WinRemoteEnvConfig env;
    env.explicit_enable = true;
    env.gpu_compositing_available = true;
    WinRemoteWinPolicy burst;
    CHECK(burst.EvaluateStart(env, {42u, 0}).action == WinRemoteAction::kUseRemote);
    for (int loss : {1000, 3000}) {
      CHECK(burst.OnDeviceLost(loss).action == WinRemoteAction::kRebuildRemote);
      for (int i = 1; i <= 60; ++i)
        CHECK(!burst.OnPresentSuccess(loss + i * 16));
    }
    CHECK(burst.OnDeviceLost(5000).action == WinRemoteAction::kFallbackToLegacy);

    WinRemoteWinPolicy stable;
    CHECK(stable.EvaluateStart(env, {42u, 0}).action == WinRemoteAction::kUseRemote);
    CHECK(stable.OnDeviceLost(1000).action == WinRemoteAction::kRebuildRemote);
    for (int i = 0; i < 30; ++i)
      CHECK(!stable.OnPresentSuccess());
    CHECK(!stable.OnPresentSuccess(999));
    CHECK(!stable.OnPresentSuccess(30'999));
    CHECK(stable.OnPresentSuccess(31'000));
    CHECK(stable.recent_loss_count() == 0u);
    CHECK(stable.OnDeviceLost(32'000).action == WinRemoteAction::kRebuildRemote);
    for (int i = 0; i < 29; ++i)
      CHECK(!stable.OnPresentSuccess(62'000 + i));
    CHECK(stable.OnPresentSuccess(62'029));
  }

  // 7. Explicit permanent host failure trips fallback cleanly.
  {
    WinRemoteWinPolicy policy;
    const WinRemoteDecision d =
        policy.TripPermanentFailure(WinRemoteFallbackReason::kPermanentHostFailure);
    CHECK(d.action == WinRemoteAction::kFallbackToLegacy);
    CHECK(d.epoch == 2u);
    CHECK(d.reason == WinRemoteFallbackReason::kPermanentHostFailure);
    CHECK(policy.is_fallen_back());
  }

  return 0;
}

int TestWinRemotePrewarmAndLocalLibOverrideMatrix() {
  using namespace zan;
  // Exhaustive 2^8 = 256-state truth table for EvaluateWinRemoteGate,
  // ShouldSkipLegacyWinPrewarm, and ShouldLogWinRemoteStartupDisabled.
  for (int mask = 0; mask < 256; ++mask) {
    WinRemoteEnvConfig env;
    env.shell_enabled = (mask & 1) != 0;
    env.explicit_enable = (mask & 2) != 0;
    env.explicit_disable = (mask & 4) != 0;
    env.default_enabled = (mask & 8) != 0;
    env.local_lib_override = (mask & 16) != 0;
    env.gpu_compositing_available = (mask & 32) != 0;
    env.dlls_available = (mask & 64) != 0;
    env.gpu_disabled_by_switch = (mask & 128) != 0;

    // 1. EvaluateWinRemoteGate precedence:
    //    shell/disable > local_lib_override (unless explicit_enable) >
    //    enable/default > gpu_disabled_by_switch/gpu_compositing > dlls.
    WinRemoteFallbackReason expected_gate = WinRemoteFallbackReason::kNone;
    if (!env.shell_enabled || env.explicit_disable) {
      expected_gate = WinRemoteFallbackReason::kDisabledBySwitch;
    } else if (env.local_lib_override && !env.explicit_enable) {
      expected_gate = WinRemoteFallbackReason::kDisabledBySwitch;
    } else if (!env.explicit_enable && !env.default_enabled) {
      expected_gate = WinRemoteFallbackReason::kDisabledBySwitch;
    } else if (env.gpu_disabled_by_switch || !env.gpu_compositing_available) {
      expected_gate = WinRemoteFallbackReason::kGpuCompositingUnavailable;
    } else if (!env.dlls_available) {
      expected_gate = WinRemoteFallbackReason::kMissingDlls;
    }
    CHECK(EvaluateWinRemoteGate(env) == expected_gate);

    // 2. ShouldSkipLegacyWinPrewarm must match EvaluateWinRemoteGate with
    //    gpu_compositing_available forced true, while still honoring
    //    gpu_disabled_by_switch (--disable-gpu / --disable-gpu-compositing).
    const bool expected_skip =
        env.shell_enabled && !env.explicit_disable &&
        (!env.local_lib_override || env.explicit_enable) &&
        (env.explicit_enable || env.default_enabled) &&
        !env.gpu_disabled_by_switch && env.dlls_available;
    CHECK(ShouldSkipLegacyWinPrewarm(env) == expected_skip);

    // 3. ShouldLogWinRemoteStartupDisabled must NEVER log when !shell_enabled
    //    or explicit_disable is set.
    const bool expected_log = env.shell_enabled &&
                              (env.explicit_enable || env.default_enabled) &&
                              !env.explicit_disable;
    CHECK(ShouldLogWinRemoteStartupDisabled(env) == expected_log);
    if (!env.shell_enabled) {
      CHECK(!ShouldLogWinRemoteStartupDisabled(env));
    }
  }

  // Spot-check key scenarios explicitly:
  // (a) default_enabled=true + --zan-invar-lib (local_lib_override=true) without
  //     --zan-win-remote-gpu must fall back to local and NOT skip prewarm.
  {
    WinRemoteEnvConfig env;
    env.default_enabled = true;
    env.local_lib_override = true;
    env.gpu_compositing_available = true;
    env.dlls_available = true;
    CHECK(EvaluateWinRemoteGate(env) ==
          WinRemoteFallbackReason::kDisabledBySwitch);
    CHECK(!ShouldSkipLegacyWinPrewarm(env));
  }
  // (b) default_enabled=true + --zan-invar-lib + --zan-win-remote-gpu
  //     (explicit_enable=true) uses remote and skips legacy prewarm.
  {
    WinRemoteEnvConfig env;
    env.default_enabled = true;
    env.local_lib_override = true;
    env.explicit_enable = true;
    env.gpu_compositing_available = true;
    env.dlls_available = true;
    CHECK(EvaluateWinRemoteGate(env) == WinRemoteFallbackReason::kNone);
    CHECK(ShouldSkipLegacyWinPrewarm(env));
  }
  // (c) default_enabled=true + missing remote DLLs -> must NOT skip legacy prewarm.
  {
    WinRemoteEnvConfig env;
    env.default_enabled = true;
    env.dlls_available = false;
    CHECK(!ShouldSkipLegacyWinPrewarm(env));
  }
  // (d) --disable-zan-shell + default_enabled=true -> no startup log, no skip.
  {
    WinRemoteEnvConfig env;
    env.shell_enabled = false;
    env.default_enabled = true;
    env.gpu_compositing_available = true;
    env.dlls_available = true;
    CHECK(EvaluateWinRemoteGate(env) ==
          WinRemoteFallbackReason::kDisabledBySwitch);
    CHECK(!ShouldSkipLegacyWinPrewarm(env));
    CHECK(!ShouldLogWinRemoteStartupDisabled(env));
  }
  // (e) --disable-gpu / --disable-gpu-compositing -> prewarms legacy DLL directly.
  {
    WinRemoteEnvConfig env;
    env.default_enabled = true;
    env.gpu_disabled_by_switch = true;
    env.gpu_compositing_available = false;
    env.dlls_available = true;
    CHECK(EvaluateWinRemoteGate(env) ==
          WinRemoteFallbackReason::kGpuCompositingUnavailable);
    CHECK(!ShouldSkipLegacyWinPrewarm(env));
  }
  // (f) Prewarm selected remote (no CLI switch), then runtime GPU check sees
  //     gpu_compositing_available=false (e.g. prefs hardware accel off / blocklist)
  //     -> EvaluateStart falls back cleanly to legacy host.
  {
    WinRemoteEnvConfig env;
    env.default_enabled = true;
    env.gpu_disabled_by_switch = false;
    env.gpu_compositing_available = false;
    env.dlls_available = true;
    CHECK(ShouldSkipLegacyWinPrewarm(env));
    WinRemoteWinPolicy policy;
    const WinRemoteDecision d = policy.EvaluateStart(env, WinAdapterLuid{1u, 0});
    CHECK(d.action == WinRemoteAction::kFallbackToLegacy);
    CHECK(d.reason == WinRemoteFallbackReason::kGpuCompositingUnavailable);
    CHECK(policy.is_fallen_back());
  }
  return 0;
}

int TestWinRemoteEncodeRetryState() {
  using namespace zan;
  WinRemoteEncodeRetryState retry;
  CHECK(retry.consecutive_failures == 0);
  CHECK(retry.DelayRemainingMs(1000) == 0);

  const int expected_delays[] = {16, 32, 64, 128, 200, 200, 200};
  int64_t now = 1000;
  for (int i = 0; i < 7; ++i) {
    const int d = retry.RecordFailure(now);
    CHECK(d == expected_delays[i]);
    CHECK(retry.consecutive_failures == static_cast<uint32_t>(i + 1));
    CHECK(retry.DelayRemainingMs(now) == d);
    CHECK(retry.DelayRemainingMs(now + d - 1) == 1);
    CHECK(retry.DelayRemainingMs(now + d) == 0);
    now += d;
  }

  // 8th consecutive preserved-device failure trips the circuit breaker (returns 0).
  CHECK(retry.RecordFailure(now) == 0);
  CHECK(retry.consecutive_failures ==
        WinRemoteEncodeRetryState::kMaxConsecutiveFailures);
  CHECK(retry.DelayRemainingMs(now) == 0);

  // Successful present resets the full retry budget.
  retry.Reset();
  CHECK(retry.consecutive_failures == 0);
  CHECK(retry.DelayRemainingMs(now) == 0);
  CHECK(retry.RecordFailure(now) == WinRemoteEncodeRetryState::kInitialDelayMs);
  return 0;
}

}  // namespace

int main() {
  if (TestSubmissionsMetalAsync() != 0)
    return 1;
  if (TestSubmissionsD3D11Sync() != 0)
    return 1;
  if (TestWinRemotePolicy() != 0)
    return 1;
  if (TestWinRemotePrewarmAndLocalLibOverrideMatrix() != 0)
    return 1;
  if (TestWinRemoteEncodeRetryState() != 0)
    return 1;
  std::printf("win_remote_policy_test: OK (%d checks passed)\n", g_checks);
  return 0;
}
