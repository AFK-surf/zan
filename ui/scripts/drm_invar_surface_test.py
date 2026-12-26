#!/usr/bin/env python3
"""Offline C++20/ASan/UBSan test of zan_drm_invar_surface.{h,cc} & policy.

Compiles the real production `zan_drm_invar_surface.cc` and
`zan_drm_invar_wire.cc` together with `DrmInvarContainerHost` against
lightweight Chromium stubs (`base/values.h`, `base/json/*`,
`base/task/sequenced_task_runner.h`, `net/.../registry_controlled_domain.h`)
and a mock `ZanInvarLoader` + mock platform hooks.
"""

from __future__ import annotations

import pathlib
import sys
import tempfile

SCRIPT_DIR = pathlib.Path(__file__).resolve().parent
REPO_ROOT = SCRIPT_DIR.parent.parent
sys.path.insert(0, str(SCRIPT_DIR))

from cpp_host_harness import compile_and_run  # noqa: E402
import drm_invar_wire_test as wire_test  # noqa: E402

STUB_BASE_LOCATION_H = r"""#ifndef BASE_LOCATION_H_
#define BASE_LOCATION_H_
namespace base {
struct Location {};
}  // namespace base
#define FROM_HERE ::base::Location{}
#endif
"""

STUB_BASE_LOGGING_H = r"""#ifndef BASE_LOGGING_H_
#define BASE_LOGGING_H_
#include <sstream>
namespace zan_test_log {
struct NullLog {
  template <typename T>
  NullLog& operator<<(const T&) { return *this; }
};
}  // namespace zan_test_log
#define VLOG(n) ::zan_test_log::NullLog()
#endif
"""

STUB_BASE_BIND_H = r"""#ifndef BASE_FUNCTIONAL_BIND_H_
#define BASE_FUNCTIONAL_BIND_H_
#include <functional>
#include <tuple>
#include <utility>
namespace base {
using OnceClosure = std::function<void()>;
template <typename Fn, typename... Args>
OnceClosure BindOnce(Fn fn, Args&&... args) {
  return [fn = std::move(fn),
          tup = std::make_tuple(std::forward<Args>(args)...)]() mutable {
    std::apply(std::move(fn), std::move(tup));
  };
}
}  // namespace base
#endif
"""

STUB_TASK_RUNNER_H = r"""#ifndef BASE_TASK_SEQUENCED_TASK_RUNNER_H_
#define BASE_TASK_SEQUENCED_TASK_RUNNER_H_
#include <deque>
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/time/time.h"
namespace base {
class SequencedTaskRunner {
 public:
  static SequencedTaskRunner* GetCurrentDefault() { return current_; }
  static bool HasCurrentDefault() { return current_ != nullptr; }
  static void SetCurrentForTest(SequencedTaskRunner* r) { current_ = r; }

  void PostDelayedTask(const Location&, OnceClosure task, TimeDelta delay) {
    last_delay_ms_ = delay.ms;
    delayed_queue_.push_back(std::move(task));
  }
  size_t DrainDelayed() {
    size_t ran = 0;
    while (!delayed_queue_.empty()) {
      auto fn = std::move(delayed_queue_.front());
      delayed_queue_.pop_front();
      fn();
      ++ran;
    }
    return ran;
  }
  size_t PendingDelayed() const { return delayed_queue_.size(); }
  int64_t last_delay_ms() const { return last_delay_ms_; }
  void PostTask(const Location&, OnceClosure task) {
    queue_.push_back(std::move(task));
  }
  size_t Drain() {
    size_t ran = 0;
    while (!queue_.empty()) {
      auto fn = std::move(queue_.front());
      queue_.pop_front();
      fn();
      ++ran;
    }
    return ran;
  }
  size_t Pending() const { return queue_.size(); }

 private:
  static inline SequencedTaskRunner* current_ = nullptr;
  std::deque<OnceClosure> queue_;
  std::deque<OnceClosure> delayed_queue_;
  int64_t last_delay_ms_ = 0;
};
}  // namespace base
#endif
"""

STUB_PSL_H = r"""#ifndef NET_BASE_REGISTRY_CONTROLLED_DOMAINS_REGISTRY_CONTROLLED_DOMAIN_H_
#define NET_BASE_REGISTRY_CONTROLLED_DOMAINS_REGISTRY_CONTROLLED_DOMAIN_H_
#include <string>
#include <string_view>
namespace net::registry_controlled_domains {
enum PrivateRegistryFilter { INCLUDE_PRIVATE_REGISTRIES = 0 };
inline std::string GetDomainAndRegistry(std::string_view host,
                                        PrivateRegistryFilter) {
  if (host == "sub.netflix.com" || host == "netflix.com") return "netflix.com";
  if (host == "app.example.co.uk" || host == "example.co.uk") {
    return "example.co.uk";
  }
  return std::string(host);
}
}  // namespace net::registry_controlled_domains
#endif
"""

STUB_LOADER_H = r"""#ifndef CHROME_BROWSER_UI_ZAN_ZAN_INVAR_LOADER_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_INVAR_LOADER_H_
#include <cstdint>
#include <string_view>
#include "chrome/browser/ui/zan/zan_invar_abi.h"

namespace zan {
class ZanInvarLoader {
 public:
  static ZanInvarLoader* Get();

  bool EnsureLoaded() { return loaded_; }
  uint32_t capabilities() const { return capabilities_; }
  zan_invar_attach_ex_fn attach_ex() const { return attach_ex_; }
  zan_invar_detach_fn detach() const { return detach_; }
  zan_invar_push_snapshot_fn push_snapshot() const { return push_snapshot_; }
  bool HasPrepareShowSupport() const {
    return (capabilities_ & ZAN_INVAR_CAP_PREPARE_SHOW) != 0 &&
           set_prepared_callback_ && prepare_show_ && cancel_prepare_;
  }
  zan_invar_set_prepared_callback_fn set_prepared_callback() const { return set_prepared_callback_; }
  zan_invar_prepare_show_fn prepare_show() const { return prepare_show_; }
  zan_invar_cancel_prepare_fn cancel_prepare() const { return cancel_prepare_; }
  zan_invar_native_view_fn native_view() const { return native_view_; }

  bool loaded_ = true;
  uint32_t capabilities_ = ZAN_INVAR_CAP_DRM_CONTAINER;
  zan_invar_attach_ex_fn attach_ex_ = nullptr;
  zan_invar_detach_fn detach_ = nullptr;
  zan_invar_push_snapshot_fn push_snapshot_ = nullptr;
  zan_invar_native_view_fn native_view_ = nullptr;
  zan_invar_set_prepared_callback_fn set_prepared_callback_ = nullptr;
  zan_invar_prepare_show_fn prepare_show_ = nullptr;
  zan_invar_cancel_prepare_fn cancel_prepare_ = nullptr;
};
}  // namespace zan
#endif
"""

HARNESS_CC = r"""
// Include standard headers before simulating Windows min/max macros: libstdc++
// headers (<functional>, <cmath>, etc.) use unqualified std::max internally.
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <iostream>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

// Simulate Windows SDK min/max macros to ensure production headers never break.
#define min(a, b) (((a) < (b)) ? (a) : (b))
#define max(a, b) (((a) > (b)) ? (a) : (b))

#include "chrome/browser/ui/zan/zan_drm_invar_surface.h"
#include "chrome/browser/ui/zan/zan_drm_invar_surface_policy.h"
#include "chrome/browser/ui/zan/zan_drm_invar_wire.h"
#include "chrome/browser/ui/zan/zan_invar_loader.h"

#undef min
#undef max

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>
#include <map>
#include <vector>

#include "base/json/json_reader.h"
#include "base/task/sequenced_task_runner.h"

namespace {

int g_checks = 0;

void Check(bool cond, const char* expr, int line) {
  ++g_checks;
  if (!cond) {
    std::cerr << "FAIL line " << line << ": " << expr << "\n";
    std::exit(1);
  }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

bool BoundsEqual(const zan::DrmContainerBounds& a,
                 const zan::DrmContainerBounds& b) {
  return a.x == b.x && a.y == b.y && a.width == b.width &&
         a.height == b.height &&
         a.device_scale_factor == b.device_scale_factor &&
         a.corner_radius_dip == b.corner_radius_dip;
}

size_t FindEventIndex(const std::vector<std::string>& events,
                      std::string_view name) {
  for (size_t i = 0; i < events.size(); ++i) {
    if (events[i] == name) {
      return i;
    }
  }
  return std::string::npos;
}

struct FakeRuntime {
  zan::ZanInvarLoader loader;
  int get_loader_calls = 0;
  std::string attached_kind;
  int next_surface_id = 7;
  int attach_ex_calls = 0;
  int32_t last_clear_bg = -1;
  int detach_calls = 0;
  int last_detached_id = 0;
  bool fail_attach_ex = false;
  bool null_native_view = false;
  bool fail_platform_attach = false;
  bool fire_invoke_during_attach = false;
  bool fire_focus_during_attach = false;
  bool fire_invoke_during_detach = false;
  bool clear_push_on_attach = false;
  void* fake_native_view =
      reinterpret_cast<void*>(static_cast<uintptr_t>(0xBEEF));
  ZanInvarHostVtable host_vtable{};
  void* host_ctx = nullptr;

  int platform_attach_calls = 0;
  int platform_detach_calls = 0;
  int platform_place_calls = 0;
  std::vector<std::pair<void*, bool>> place_events;
  std::map<int32_t, void*> views_by_sid;
  bool multi_surface_mode = false;
  zan_invar_prepared_fn prepared_cb = nullptr;
  uint64_t next_prepare_ticket = 500;
  int prepare_show_calls = 0;
  int cancel_prepare_calls = 0;
  uint64_t last_cancelled_ticket = 0;
  bool sync_prepare_ready = false;
  zan::DrmContainerBounds last_place_bounds{};
  bool last_place_visible = false;

  std::vector<std::string> pushed_jsons;
  std::vector<std::string> lifecycle_events;
};

FakeRuntime* g_rt = nullptr;

int32_t FakeAttachEx(const char* kind,
                     uint32_t kind_len,
                     int32_t clear_bg,
                     int32_t /*flags*/,
                     const ZanInvarHostVtable* host,
                     void* host_ctx) {
  ++g_rt->attach_ex_calls;
  g_rt->last_clear_bg = clear_bg;
  g_rt->attached_kind.assign(kind, kind_len);
  g_rt->host_vtable = *host;
  g_rt->host_ctx = host_ctx;
  g_rt->lifecycle_events.push_back("attach_ex");
  if (g_rt->fire_invoke_during_attach && host && host->invoke_json) {
    constexpr std::string_view m = "drmActivated";
    constexpr std::string_view payload = R"({"gen":1,"ok":true,"reason":""})";
    host->invoke_json(host_ctx, 0, m.data(), static_cast<uint32_t>(m.size()),
                      payload.data(), static_cast<uint32_t>(payload.size()));
  }
  if (g_rt->fire_focus_during_attach && host && host->invoke_json) {
    constexpr std::string_view m = "drmFocus";
    constexpr std::string_view payload = R"({"gen":1,"value":true})";
    host->invoke_json(host_ctx, 0, m.data(), static_cast<uint32_t>(m.size()),
                      payload.data(), static_cast<uint32_t>(payload.size()));
  }
  if (g_rt->fail_attach_ex) {
    return 0;
  }
  if (g_rt->clear_push_on_attach) {
    g_rt->loader.push_snapshot_ = nullptr;
  }
  const int32_t sid = g_rt->next_surface_id++;
  if (g_rt->multi_surface_mode) {
    g_rt->views_by_sid[sid] = reinterpret_cast<void*>(
        static_cast<uintptr_t>(0x3000 + sid));
  }
  return sid;
}

void FakeDetach(int32_t surface_id) {
  ++g_rt->detach_calls;
  g_rt->last_detached_id = surface_id;
  g_rt->lifecycle_events.push_back("detach");
  if (g_rt->fire_invoke_during_detach && g_rt->host_vtable.invoke_json) {
    constexpr std::string_view m = "drmFailed";
    constexpr std::string_view payload =
        R"({"gen":1,"reason":"renderer_exited"})";
    g_rt->host_vtable.invoke_json(
        g_rt->host_ctx, 0, m.data(), static_cast<uint32_t>(m.size()),
        payload.data(), static_cast<uint32_t>(payload.size()));
  }
}

void FakePushSnapshot(int32_t /*surface_id*/,
                      const char* json,
                      uint32_t len) {
  std::string payload(json, len);
  g_rt->pushed_jsons.push_back(payload);
  auto d = base::JSONReader::ReadDict(payload, base::JSON_PARSE_RFC);
  const std::string* op = d ? d->FindString("op") : nullptr;
  g_rt->lifecycle_events.push_back(std::string("push:") + (op ? *op : "?"));
}

void FakeSetPreparedCallback(zan_invar_prepared_fn fn) {
  g_rt->prepared_cb = fn;
}

uint64_t FakePrepareShow(int32_t surface_id) {
  ++g_rt->prepare_show_calls;
  g_rt->lifecycle_events.push_back("prepare_show");
  const uint64_t ticket = g_rt->next_prepare_ticket++;
  if (g_rt->sync_prepare_ready && g_rt->prepared_cb) {
    g_rt->prepared_cb(surface_id, ticket, ZAN_INVAR_PREPARED_READY);
  }
  return ticket;
}

void FakeCancelPrepare(int32_t /*surface_id*/, uint64_t ticket) {
  ++g_rt->cancel_prepare_calls;
  g_rt->last_cancelled_ticket = ticket;
  g_rt->lifecycle_events.push_back("cancel_prepare");
}

void* FakeNativeView(int32_t surface_id) {
  if (g_rt->null_native_view) return nullptr;
  if (g_rt->multi_surface_mode) {
    auto it = g_rt->views_by_sid.find(surface_id);
    return it != g_rt->views_by_sid.end() ? it->second : nullptr;
  }
  return g_rt->fake_native_view;
}

void InitRuntime(FakeRuntime& rt) {
  g_rt = &rt;
  rt.loader.loaded_ = true;
  rt.loader.capabilities_ = ZAN_INVAR_CAP_DRM_CONTAINER;
  rt.loader.attach_ex_ = &FakeAttachEx;
  rt.loader.detach_ = &FakeDetach;
  rt.loader.push_snapshot_ = &FakePushSnapshot;
  rt.loader.native_view_ = &FakeNativeView;
}

struct RecordingDelegate final : public zan::DrmContainerHostDelegate {
  int activated = 0;
  int activation_failed = 0;
  std::string last_failure_reason;
  int crashed = 0;
  int nav_updates = 0;
  std::string last_title;
  bool last_can_back = false;
  bool last_can_forward = false;
  bool last_audible = false;
  int shortcuts = 0;
  zan::DrmHostShortcut last_shortcut = zan::DrmHostShortcut::kNone;
  int cookie_reports = 0;
  std::string last_cookie_url;
  std::vector<zan::DrmCookieRecord> last_cookies;
  int focus_changes = 0;
  bool last_focused = false;

  void OnDrmContainerActivated(uint64_t /*generation*/) override {
    ++activated;
  }
  void OnDrmContainerActivationFailed(uint64_t /*generation*/,
                                      std::string_view reason) override {
    ++activation_failed;
    last_failure_reason.assign(reason.data(), reason.size());
  }
  void OnDrmContainerCrashed(uint64_t /*generation*/) override { ++crashed; }
  void OnDrmNavigationStateChanged(
      const zan::DrmNavigationState& state) override {
    ++nav_updates;
    last_title = state.title;
    last_can_back = state.can_go_back;
    last_can_forward = state.can_go_forward;
    last_audible = state.is_audible;
  }
  void OnDrmHostShortcut(zan::DrmHostShortcut shortcut) override {
    ++shortcuts;
    last_shortcut = shortcut;
  }
  void OnDrmCookiesChanged(std::string_view page_url,
                           std::vector<zan::DrmCookieRecord> cookies) override {
    ++cookie_reports;
    last_cookie_url.assign(page_url.data(), page_url.size());
    last_cookies = std::move(cookies);
  }
  void OnDrmContainerFocusChanged(bool focused) override {
    ++focus_changes;
    last_focused = focused;
  }
};

void EmitInvokeNoDrain(const std::string& method, const std::string& json) {
  g_rt->host_vtable.invoke_json(g_rt->host_ctx, 0, method.data(),
                                static_cast<uint32_t>(method.size()),
                                json.data(),
                                static_cast<uint32_t>(json.size()));
}

void EmitInvoke(const std::string& method, const std::string& json) {
  EmitInvokeNoDrain(method, json);
  if (auto* r = base::SequencedTaskRunner::GetCurrentDefault()) {
    r->Drain();
  }
}

zan::DrmContainerCreateParams MakeParams(bool persistent) {
  zan::DrmContainerCreateParams p;
  p.backend = zan::DrmContainerBackend::kWebView2;
  p.storage = persistent ? zan::ComputeDrmStoragePolicy(false, "profile-1")
                         : zan::ComputeDrmStoragePolicy(true, "");
  p.generation = 1;
  p.initial_url = "https://www.netflix.com/watch/42";
  p.bounds = zan::DrmContainerBounds{12, 34, 960, 540, 1.0f, 0};
  p.initially_visible = false;
  return p;
}

void TestPolicyMath() {
  // 1. DrmDipToWinPixels: 96, 120, 144, 192, edge-based fractional rounding,
  //    dpi==0 fallback to dsf / 1.0, negative sizes clamp to 0.
  {
    zan::DrmContainerBounds b{10, 20, 800, 600, 1.0f, 0};
    auto r96 = zan::DrmDipToWinPixels(b, 96);
    CHECK((r96 == zan::DrmInvarPixelRect{10, 20, 800, 600}));
    auto r0 = zan::DrmDipToWinPixels(b, 0);
    CHECK(r0 == r96);
    zan::DrmContainerBounds b_dsf{10, 20, 100, 50, 1.5f, 0};
    CHECK((zan::DrmDipToWinPixels(b_dsf, 0) ==
           zan::DrmInvarPixelRect{15, 30, 150, 75}));
    zan::DrmContainerBounds b_bad_dsf{10, 20, 100, 50, 0.0f, 0};
    CHECK((zan::DrmDipToWinPixels(b_bad_dsf, 0) ==
           zan::DrmInvarPixelRect{10, 20, 100, 50}));
    auto r120 = zan::DrmDipToWinPixels(
        zan::DrmContainerBounds{11, 13, 101, 203, 1.0f, 0}, 120);
    CHECK((r120 == zan::DrmInvarPixelRect{14, 16, 126, 254}));
    auto r144 = zan::DrmDipToWinPixels(
        zan::DrmContainerBounds{10, 20, 100, 50, 1.0f, 0}, 144);
    CHECK((r144 == zan::DrmInvarPixelRect{15, 30, 150, 75}));
    // Edge-based fractional rounding: x=13, w=3 @ 150% -> left=20, right=24, w=4 (not 5!).
    auto r144_frac = zan::DrmDipToWinPixels(
        zan::DrmContainerBounds{13, 13, 3, 3, 1.0f, 0}, 144);
    CHECK((r144_frac == zan::DrmInvarPixelRect{20, 20, 4, 4}));
    auto r192 = zan::DrmDipToWinPixels(
        zan::DrmContainerBounds{-5, 4, -10, -20, 1.0f, 0}, 192);
    CHECK((r192 == zan::DrmInvarPixelRect{-10, 8, 0, 0}));
  }

  // 2. Non-finite scale & int overflow clamp.
  {
    const float kNan = std::numeric_limits<float>::quiet_NaN();
    const float kInf = std::numeric_limits<float>::infinity();
    zan::DrmContainerBounds b_nan{10, 20, 100, 50, kNan, 0};
    CHECK((zan::DrmDipToWinPixels(b_nan, 0) ==
           zan::DrmInvarPixelRect{10, 20, 100, 50}));
    zan::DrmContainerBounds b_inf{10, 20, 100, 50, kInf, 0};
    CHECK((zan::DrmDipToWinPixels(b_inf, 0) ==
           zan::DrmInvarPixelRect{10, 20, 100, 50}));
    zan::DrmContainerBounds b_ninf{10, 20, 100, 50, -kInf, 0};
    CHECK((zan::DrmDipToWinPixels(b_ninf, 0) ==
           zan::DrmInvarPixelRect{10, 20, 100, 50}));
    zan::DrmContainerBounds b_huge{
        std::numeric_limits<int>::max(), std::numeric_limits<int>::lowest(),
        std::numeric_limits<int>::max(), 100, 2.0f, 0};
    auto r_huge = zan::DrmDipToWinPixels(b_huge, 192);
    CHECK(r_huge.x == std::numeric_limits<int>::max());
    CHECK(r_huge.y == std::numeric_limits<int>::lowest());
    CHECK(r_huge.width == std::numeric_limits<int>::max());
    CHECK(r_huge.height == 200);
  }

  // 3. ComputeDrmWinPlaceDecision: every Z-order / visibility predicate branch.
  {
    CHECK((zan::ComputeDrmWinPlaceDecision(false, true, true, true, true, true) ==
           zan::DrmWinPlaceDecision{false, false, true}));
    CHECK((zan::ComputeDrmWinPlaceDecision(true, true, true, true, true, true) ==
           zan::DrmWinPlaceDecision{true, true, false}));
    CHECK((zan::ComputeDrmWinPlaceDecision(true, false, true, true, true, true) ==
           zan::DrmWinPlaceDecision{true, false, false}));
    CHECK((zan::ComputeDrmWinPlaceDecision(true, true, false, true, true, true) ==
           zan::DrmWinPlaceDecision{true, false, false}));
    CHECK((zan::ComputeDrmWinPlaceDecision(true, true, true, false, true, true) ==
           zan::DrmWinPlaceDecision{true, false, false}));
    CHECK((zan::ComputeDrmWinPlaceDecision(true, true, true, true, false, true) ==
           zan::DrmWinPlaceDecision{true, false, false}));
    // Hidden flyout sidebar MUST NOT force DRM below it.
    CHECK((zan::ComputeDrmWinPlaceDecision(true, true, true, true, true, false) ==
           zan::DrmWinPlaceDecision{true, false, false}));
  }

  // 4. DrmInvarSurfaceCapsReady: every single prerequisite required.
  CHECK(zan::DrmInvarSurfaceCapsReady(ZAN_INVAR_CAP_DRM_CONTAINER, true, true,
                                      true, true));
  CHECK(!zan::DrmInvarSurfaceCapsReady(0u, true, true, true, true));
  CHECK(!zan::DrmInvarSurfaceCapsReady(ZAN_INVAR_CAP_DRM_CONTAINER, false, true,
                                       true, true));
  CHECK(!zan::DrmInvarSurfaceCapsReady(ZAN_INVAR_CAP_DRM_CONTAINER, true, false,
                                       true, true));
  CHECK(!zan::DrmInvarSurfaceCapsReady(ZAN_INVAR_CAP_DRM_CONTAINER, true, true,
                                       false, true));
  CHECK(!zan::DrmInvarSurfaceCapsReady(ZAN_INVAR_CAP_DRM_CONTAINER, true, true,
                                       true, false));
}

void TestMixedVersionAndRollback() {
  base::SequencedTaskRunner runner;
  base::SequencedTaskRunner::SetCurrentForTest(&runner);
  void* parent = reinterpret_cast<void*>(static_cast<uintptr_t>(0x1234));

  // Missing capability bit -> fail open, never call attach_ex
  {
    FakeRuntime rt;
    InitRuntime(rt);
    rt.loader.capabilities_ = 0;
    auto host = zan::CreateZanDrmInvarContainerHost(
        zan::DrmContainerBackend::kWebView2, 0);
    RecordingDelegate del;
    CHECK(!host->Attach(parent, MakeParams(true), &del));
    CHECK(rt.get_loader_calls == 1);
    CHECK(rt.attach_ex_calls == 0);
  }

  // Missing detach / push_snapshot / native_view / attach_ex symbols at
  // surface layer -> fail open before calling attach_ex.
  {
    for (int missing = 0; missing < 4; ++missing) {
      FakeRuntime rt;
      InitRuntime(rt);
      if (missing == 0) rt.loader.attach_ex_ = nullptr;
      if (missing == 1) rt.loader.detach_ = nullptr;
      if (missing == 2) rt.loader.push_snapshot_ = nullptr;
      if (missing == 3) rt.loader.native_view_ = nullptr;
      auto host = zan::CreateZanDrmInvarContainerHost(
          zan::DrmContainerBackend::kWebView2, 0);
      RecordingDelegate del;
      CHECK(!host->Attach(parent, MakeParams(true), &del));
      CHECK(rt.attach_ex_calls == 0);
    }
  }

  // Platform attach failure -> must call platform_detach BEFORE loader->detach
  // (zan_invar_abi.h Invariant 4).
  {
    FakeRuntime rt;
    InitRuntime(rt);
    rt.fail_platform_attach = true;
    auto host = zan::CreateZanDrmInvarContainerHost(
        zan::DrmContainerBackend::kWebView2, 0);
    RecordingDelegate del;
    CHECK(!host->Attach(parent, MakeParams(true), &del));
    CHECK(rt.attach_ex_calls == 1);
    CHECK(rt.last_clear_bg == 1);
    CHECK(rt.platform_attach_calls == 1);
    CHECK(rt.platform_detach_calls == 1);
    CHECK(rt.detach_calls == 1);
    CHECK(rt.last_detached_id == 7);
    const size_t i_aex = FindEventIndex(rt.lifecycle_events, "attach_ex");
    const size_t i_pa = FindEventIndex(rt.lifecycle_events, "platform_attach");
    const size_t i_pd = FindEventIndex(rt.lifecycle_events, "platform_detach");
    const size_t i_det = FindEventIndex(rt.lifecycle_events, "detach");
    CHECK(i_aex != std::string::npos && i_pa != std::string::npos &&
          i_pd != std::string::npos && i_det != std::string::npos);
    CHECK(i_aex < i_pa);
    CHECK(i_pa < i_pd);
    CHECK(i_pd < i_det);
  }

  // Synchronous invoke during attach_ex against a live host MUST be blocked
  // by `!attached_` before even posting a task to SequencedTaskRunner.
  {
    FakeRuntime rt;
    InitRuntime(rt);
    auto live_host = zan::CreateZanDrmInvarContainerHost(
        zan::DrmContainerBackend::kWebView2, 0);
    RecordingDelegate del;
    CHECK(live_host->Attach(parent, MakeParams(false), &del));
    EmitInvoke("drmActivated", R"({"gen":1,"ok":true,"reason":""})");
    live_host->SetVisible(true);
    CHECK(del.activated == 1);
    CHECK(runner.Pending() == 0);

    // Bind a second unattached surface to the already-active host and fire
    // `drmFocus` synchronously inside `attach_ex`: removing `!attached_` would
    // enqueue a task onto `runner`!
    rt.fire_focus_during_attach = true;
    zan::ZanDrmInvarSurface surf2;
    surf2.BindHost(live_host.get());
    CHECK(surf2.Create(parent));
    CHECK(runner.Pending() == 0);
    CHECK(del.focus_changes == 0);
    surf2.Destroy();
    live_host.reset();
  }

  // Loader EnsureLoaded() == false -> fail open without calling attach_ex.
  {
    FakeRuntime rt;
    InitRuntime(rt);
    rt.loader.loaded_ = false;
    auto host = zan::CreateZanDrmInvarContainerHost(
        zan::DrmContainerBackend::kWebView2, 0);
    RecordingDelegate del;
    CHECK(!host->Attach(parent, MakeParams(false), &del));
    CHECK(rt.attach_ex_calls == 0);
  }

  // attach_ex returns 0 -> fail open without calling platform attach or detach.
  {
    FakeRuntime rt;
    InitRuntime(rt);
    rt.fail_attach_ex = true;
    auto host = zan::CreateZanDrmInvarContainerHost(
        zan::DrmContainerBackend::kWebView2, 0);
    RecordingDelegate del;
    CHECK(!host->Attach(parent, MakeParams(false), &del));
    CHECK(rt.attach_ex_calls == 1);
    CHECK(rt.platform_attach_calls == 0);
    CHECK(rt.detach_calls == 0);
  }

  // native_view returns nullptr -> must roll back via loader->detach(id)
  // without calling platform_detach on a null handle.
  {
    FakeRuntime rt;
    InitRuntime(rt);
    rt.null_native_view = true;
    auto host = zan::CreateZanDrmInvarContainerHost(
        zan::DrmContainerBackend::kWebView2, 0);
    RecordingDelegate del;
    CHECK(!host->Attach(parent, MakeParams(false), &del));
    CHECK(rt.attach_ex_calls == 1);
    CHECK(rt.platform_attach_calls == 0);
    CHECK(rt.platform_detach_calls == 0);
    CHECK(rt.detach_calls == 1);
    CHECK(rt.last_detached_id == 7);
  }

  // Direct surface lifecycle: null parent, double Create, Destroy idempotence,
  // null Invoke with NON-ZERO lengths (kills removing `!method || !params_json`).
  {
    FakeRuntime rt;
    InitRuntime(rt);
    zan::ZanDrmInvarSurface surf;
    CHECK(!surf.Create(parent));
    surf.Place(zan::DrmContainerBounds{1, 2, 3, 4, 1.0f, 0}, true);
    CHECK(rt.platform_place_calls == 0);
    auto host = zan::CreateZanDrmInvarContainerHost(
        zan::DrmContainerBackend::kWebView2, 0);
    surf.BindHost(host.get());
    CHECK(!surf.Create(nullptr));
    CHECK(surf.Create(parent));
    CHECK(!surf.Create(parent));
    rt.host_vtable.invoke_json(nullptr, 0, "drmFocus", 8, "{}", 2);
    rt.host_vtable.invoke_json(rt.host_ctx, 0, nullptr, 8, "{}", 2);
    rt.host_vtable.invoke_json(rt.host_ctx, 0, "drmFocus", 8, nullptr, 2);
    rt.host_vtable.invoke_json(rt.host_ctx, 0, "drmFocus", 65, "{}", 2);
    rt.host_vtable.invoke_json(
        rt.host_ctx, 0, "drmPage", 7, "{}",
        static_cast<uint32_t>(zan::kDrmInvarMaxPagePayloadBytes + 1));
    surf.Unsupported(1u << 0);
    surf.Destroy();
    surf.Destroy();
    CHECK(rt.detach_calls == 1);
    CHECK(rt.platform_detach_calls == 1);
    CHECK(!surf.Create(parent));
    surf.Place(zan::DrmContainerBounds{1, 2, 3, 4, 1.0f, 0}, true);
    CHECK(rt.platform_place_calls == 0);
  }

  // Handle-reuse defensive guard: if Invar closes and recycles `surface_id`
  // to another native_view, PushJson fails open and Destroy does NOT detach
  // the foreign surface.
  {
    FakeRuntime rt;
    InitRuntime(rt);
    auto host = zan::CreateZanDrmInvarContainerHost(
        zan::DrmContainerBackend::kWebView2, 0);
    RecordingDelegate del;
    CHECK(host->Attach(parent, MakeParams(false), &del));
    CHECK(rt.pushed_jsons.size() == 1);
    // Simulate Invar recycling surface_id to a different child view.
    rt.fake_native_view =
        reinterpret_cast<void*>(static_cast<uintptr_t>(0xDEAD));
    host->Reload(false);
    CHECK(rt.pushed_jsons.size() == 1);  // Push suppressed!
    host.reset();
    CHECK(rt.platform_detach_calls == 0);  // Foreign/recycled view NOT touched!
    CHECK(rt.detach_calls == 0);  // Foreign surface NOT detached!
  }
}

void TestPostIsAsyncAndPlaceForwardsBounds() {
  base::SequencedTaskRunner runner;
  base::SequencedTaskRunner::SetCurrentForTest(&runner);
  void* parent = reinterpret_cast<void*>(static_cast<uintptr_t>(0x2468));

  FakeRuntime rt;
  InitRuntime(rt);
  auto host = zan::CreateZanDrmInvarContainerHost(
      zan::DrmContainerBackend::kWebView2, 0);
  RecordingDelegate del;
  auto p = MakeParams(/*persistent=*/false);
  p.bounds = zan::DrmContainerBounds{17, 29, 811, 453, 1.5f, 8};

  CHECK(host->Attach(parent, p, &del));
  CHECK(rt.platform_place_calls == 1);
  CHECK(BoundsEqual(rt.last_place_bounds, p.bounds));
  CHECK(!rt.last_place_visible);

  // `Post` MUST enqueue asynchronously (not invoke inline during `invoke_json`).
  EmitInvokeNoDrain("drmActivated", R"({"gen":1,"ok":true,"reason":""})");
  CHECK(del.activated == 0);
  CHECK(runner.Pending() == 1);
  CHECK(runner.Drain() == 1);
  CHECK(del.activated == 1);
  CHECK(runner.Pending() == 0);

  // `SetBounds` must forward the new bounds verbatim to `Place`.
  const zan::DrmContainerBounds updated{40, 80, 1280, 720, 2.0f, 12};
  host->SetBounds(updated);
  CHECK(rt.platform_place_calls == 2);
  CHECK(BoundsEqual(rt.last_place_bounds, updated));
  host.reset();
}

void TestPersistentReconcileAndWriteback() {
  base::SequencedTaskRunner runner;
  base::SequencedTaskRunner::SetCurrentForTest(&runner);
  void* parent = reinterpret_cast<void*>(static_cast<uintptr_t>(0x5678));

  FakeRuntime rt;
  InitRuntime(rt);
  rt.fire_invoke_during_detach = true;

  auto host = zan::CreateZanDrmInvarContainerHost(
      zan::DrmContainerBackend::kWebView2, 0);
  RecordingDelegate del;
  auto p = MakeParams(/*persistent=*/true);
  zan::DrmCookieRecord c;
  c.name = "sid";
  c.value = "tok42";
  c.domain = "netflix.com";
  c.host_only = false;
  c.path = "/";
  c.secure = true;
  c.http_only = true;
  c.same_site = zan::DrmSameSite::kLax;
  p.initial_cookies.push_back(c);

  CHECK(host->Attach(parent, p, &del));
  CHECK(rt.attached_kind == "drm_container");
  CHECK(rt.platform_attach_calls == 1);
  CHECK(rt.platform_place_calls == 1);
  CHECK(BoundsEqual(rt.last_place_bounds, p.bounds));
  CHECK(!rt.last_place_visible);
  CHECK(rt.pushed_jsons.size() == 1);

  // Step 1: readCookiesForUrl MUST omit secret values (includeValues=false)
  {
    auto d = base::JSONReader::ReadDict(rt.pushed_jsons[0], base::JSON_PARSE_RFC);
    CHECK(d.has_value());
    CHECK(*d->FindString("op") == "readCookiesForUrl");
    CHECK(d->FindBool("includeValues") == false);
    CHECK(d->FindBool("persistent") == true);
  }

  // Reply empty store -> Step 3 writeCookies
  EmitInvoke("drmCookiesRead", R"({"gen":1,"reqId":1,"ok":true,"cookies":[]})");
  CHECK(rt.pushed_jsons.size() == 2);
  {
    auto d = base::JSONReader::ReadDict(rt.pushed_jsons[1], base::JSON_PARSE_RFC);
    CHECK(d.has_value() && *d->FindString("op") == "writeCookies");
  }

  // Reply write ok -> Step 4 readCookiesForUrl (again includeValues=false)
  EmitInvoke("drmCookiesWritten",
             R"({"gen":1,"reqId":2,"ok":true,"statuses":["written"]})");
  CHECK(rt.pushed_jsons.size() == 3);
  {
    auto d = base::JSONReader::ReadDict(rt.pushed_jsons[2], base::JSON_PARSE_RFC);
    CHECK(d.has_value() && *d->FindString("op") == "readCookiesForUrl");
    CHECK(d->FindBool("includeValues") == false);
  }

  // Reply readback matching -> open emitted!
  EmitInvoke(
      "drmCookiesRead",
      R"({"gen":1,"reqId":3,"ok":true,"cookies":[{"name":"sid","value":"","domain":"netflix.com","hostOnly":false,"path":"/","secure":true,"httpOnly":true,"sameSite":"lax","expires":0,"partitionSite":"","partitionCrossSiteAncestor":false}]})");
  CHECK(rt.pushed_jsons.size() == 4);
  {
    auto d = base::JSONReader::ReadDict(rt.pushed_jsons[3], base::JSON_PARSE_RFC);
    CHECK(d.has_value() && *d->FindString("op") == "open");
    CHECK(d->FindBool("reportCookies") == true);
  }

  // Activated + Page (exact wire field names can_back/can_forward) + Shortcut +
  // Focus + Cookie writeback (PSL normalized + partitionCrossSiteAncestor).
  EmitInvoke("drmActivated", R"({"gen":1,"ok":true,"reason":""})");
  CHECK(del.activated == 1);

  EmitInvoke(
      "drmPage",
      R"({"gen":1,"url":"https://www.netflix.com/watch/42","title":"Movie","can_back":true,"can_forward":false,"loading":false,"audible":true})");
  CHECK(del.nav_updates == 1);
  CHECK(del.last_title == "Movie");
  CHECK(del.last_can_back == true);
  CHECK(del.last_can_forward == false);
  CHECK(del.last_audible == true);

  host->SetVisible(true);
  CHECK(rt.platform_place_calls == 2);
  CHECK(rt.last_place_visible);

  EmitInvoke("drmFocus", R"({"gen":1,"value":true})");
  CHECK(del.focus_changes == 1 && del.last_focused);

  EmitInvoke(
      "drmShortcut",
      R"({"gen":1,"key":"w","ctrl":true,"alt":false,"shift":false,"cmd":false})");
  CHECK(del.shortcuts == 1);
  CHECK(del.last_shortcut == zan::DrmHostShortcut::kCloseTab);

  // CHIPS partitionSite from Invar uses subdomain -> production PSL normalizes;
  // partitionCrossSiteAncestor=true is preserved onto the cookie record.
  EmitInvoke(
      "drmCookiesChanged",
      R"({"gen":1,"url":"https://www.netflix.com/watch/42","cookies":[{"name":"ch","value":"v1","domain":"www.netflix.com","hostOnly":true,"path":"/","secure":true,"httpOnly":false,"sameSite":"none","expires":0,"partitionSite":"sub.netflix.com","partitionCrossSiteAncestor":false},{"name":"xs","value":"v2","domain":"www.netflix.com","hostOnly":true,"path":"/","secure":true,"httpOnly":false,"sameSite":"none","expires":0,"partitionSite":"sub.netflix.com","partitionCrossSiteAncestor":true}]})");
  CHECK(del.cookie_reports == 1);
  CHECK(del.last_cookies.size() == 2);
  CHECK(del.last_cookies[0].partition_site == "netflix.com");
  CHECK(del.last_cookies[0].partition_cross_site_ancestor == false);
  CHECK(del.last_cookies[1].partition_site == "netflix.com");
  CHECK(del.last_cookies[1].partition_cross_site_ancestor == true);

  // Detach persistent profile -> attach_ex < platform_attach and
  // platform_detach < detach, NO dropPartition, re-entrant drmFailed dropped!
  host.reset();
  CHECK(runner.Drain() == 0);
  CHECK(del.crashed == 0);
  CHECK(del.activation_failed == 0);
  CHECK(rt.platform_detach_calls == 1);
  CHECK(rt.detach_calls == 1);
  for (const auto& ev : rt.lifecycle_events) {
    CHECK(ev != "push:dropPartition");
  }
  const size_t i_aex = FindEventIndex(rt.lifecycle_events, "attach_ex");
  const size_t i_pa = FindEventIndex(rt.lifecycle_events, "platform_attach");
  const size_t i_pd = FindEventIndex(rt.lifecycle_events, "platform_detach");
  const size_t i_det = FindEventIndex(rt.lifecycle_events, "detach");
  CHECK(i_aex < i_pa);
  CHECK(i_pd < i_det);

  runner.Drain();
}

void TestEphemeralDropPartitionOrdering() {
  base::SequencedTaskRunner runner;
  base::SequencedTaskRunner::SetCurrentForTest(&runner);
  void* parent = reinterpret_cast<void*>(static_cast<uintptr_t>(0x9ABC));

  FakeRuntime rt;
  InitRuntime(rt);
  rt.fire_invoke_during_detach = true;

  auto host = zan::CreateZanDrmInvarContainerHost(
      zan::DrmContainerBackend::kWebView2, 0);
  RecordingDelegate del;
  auto p = MakeParams(/*persistent=*/false);
  CHECK(host->Attach(parent, p, &del));

  // Ephemeral skips cookie sync -> emits open directly with reportCookies=false
  CHECK(rt.pushed_jsons.size() == 1);
  {
    auto d = base::JSONReader::ReadDict(rt.pushed_jsons[0], base::JSON_PARSE_RFC);
    CHECK(d.has_value() && *d->FindString("op") == "open");
    CHECK(d->FindBool("persistent") == false);
    CHECK(d->FindBool("reportCookies") == false);
  }

  // Detach -> push:close -> push:dropPartition -> platform_detach -> detach!
  host.reset();
  CHECK(runner.Drain() == 0);
  CHECK(del.crashed == 0);
  CHECK(del.activation_failed == 0);
  CHECK(rt.platform_detach_calls == 1);
  CHECK(rt.detach_calls == 1);

  const size_t idx_close = FindEventIndex(rt.lifecycle_events, "push:close");
  const size_t idx_drop =
      FindEventIndex(rt.lifecycle_events, "push:dropPartition");
  const size_t idx_pdet =
      FindEventIndex(rt.lifecycle_events, "platform_detach");
  const size_t idx_detach = FindEventIndex(rt.lifecycle_events, "detach");
  CHECK(idx_close != std::string::npos);
  CHECK(idx_drop != std::string::npos);
  CHECK(idx_pdet != std::string::npos);
  CHECK(idx_detach != std::string::npos);
  CHECK(idx_close < idx_drop);
  CHECK(idx_drop < idx_pdet);
  CHECK(idx_pdet < idx_detach);
  {
    auto d = base::JSONReader::ReadDict(rt.pushed_jsons.back(), base::JSON_PARSE_RFC);
    CHECK(d.has_value() && *d->FindString("op") == "dropPartition");
    const std::string* part = d->FindString("partition");
    CHECK(part != nullptr && !part->empty());
  }

  runner.Drain();
}

}  // namespace

namespace zan {

ZanInvarLoader* ZanInvarLoader::Get() {
  ++g_rt->get_loader_calls;
  return &g_rt->loader;
}

bool AttachDrmInvarViewPlatform(void* native_parent_view, void* native_view) {
  ++g_rt->platform_attach_calls;
  g_rt->lifecycle_events.push_back("platform_attach");
  if (!native_parent_view || !native_view || g_rt->fail_platform_attach) {
    return false;
  }
  return true;
}

void PlaceDrmInvarViewPlatform(void* /*native_parent_view*/,
                               void* native_view,
                               const DrmContainerBounds& bounds,
                               bool visible) {
  ++g_rt->platform_place_calls;
  g_rt->last_place_bounds = bounds;
  g_rt->last_place_visible = visible;
  g_rt->place_events.push_back({native_view, visible});
  g_rt->lifecycle_events.push_back(visible ? "platform_place_show"
                                           : "platform_place_hide");
}

void DetachDrmInvarViewPlatform(void* /*native_parent_view*/,
                                void* /*native_view*/) {
  ++g_rt->platform_detach_calls;
  g_rt->lifecycle_events.push_back("platform_detach");
}

}  // namespace zan

void TestCommandForwarding() {
  base::SequencedTaskRunner runner;
  base::SequencedTaskRunner::SetCurrentForTest(&runner);
  void* parent = reinterpret_cast<void*>(static_cast<uintptr_t>(0xD00D));

  FakeRuntime rt;
  InitRuntime(rt);

  auto host = zan::CreateZanDrmInvarContainerHost(
      zan::DrmContainerBackend::kWebView2, 0);
  RecordingDelegate del;
  CHECK(host->Attach(parent, MakeParams(/*persistent=*/false), &del));
  EmitInvoke("drmActivated", R"({"gen":1,"ok":true,"reason":""})");
  CHECK(del.activated == 1);
  host->SetVisible(true);

  const size_t before = rt.pushed_jsons.size();
  host->Navigate("https://www.netflix.com/browse");
  host->Reload(/*bypass_cache=*/true);
  host->GoBack();
  host->GoForward();
  host->Stop();
  host->SetMuted(true);
  host->SetZoomFactor(1.25);
  host->Focus();
  CHECK(rt.pushed_jsons.size() == before + 8);

  auto check_op = [&](size_t idx, const char* expected_op) {
    auto d = base::JSONReader::ReadDict(rt.pushed_jsons[before + idx],
                                        base::JSON_PARSE_RFC);
    CHECK(d.has_value());
    const std::string* op = d->FindString("op");
    CHECK(op != nullptr && *op == expected_op);
    return d;
  };
  auto d_nav = check_op(0, "load");
  CHECK(*d_nav->FindString("url") == "https://www.netflix.com/browse");
  auto d_rel = check_op(1, "reload");
  CHECK(d_rel->FindBool("bypassCache") == true);
  check_op(2, "back");
  check_op(3, "forward");
  check_op(4, "stop");
  auto d_mute = check_op(5, "mute");
  CHECK(d_mute->FindBool("muted") == true);
  auto d_zoom = check_op(6, "zoom");
  CHECK(d_zoom->FindDouble("value") == 1.25);
  check_op(7, "focus");
  host.reset();
}

void TestWireRejectFailsOpenInsteadOfHanging() {
  base::SequencedTaskRunner runner;
  base::SequencedTaskRunner::SetCurrentForTest(&runner);
  void* parent = reinterpret_cast<void*>(static_cast<uintptr_t>(0xCAFE));

  FakeRuntime rt;
  InitRuntime(rt);

  auto host = zan::CreateZanDrmInvarContainerHost(
      zan::DrmContainerBackend::kWebView2, 0);
  RecordingDelegate del;
  auto p = MakeParams(/*persistent=*/true);
  // Leading-dot domain fails wire validation; WriteCookies must fail open
  // cleanly instead of hanging in CookieStep::kWriting forever.
  zan::DrmCookieRecord bad;
  bad.name = "sid";
  bad.value = "tok";
  bad.domain = ".netflix.com";
  bad.path = "/";
  bad.secure = true;
  p.initial_cookies.push_back(bad);

  CHECK(host->Attach(parent, p, &del));
  EmitInvoke("drmCookiesRead",
             R"({"gen":1,"reqId":1,"ok":true,"cookies":[]})");
  runner.Drain();
  CHECK(del.activation_failed == 1);
  CHECK(rt.detach_calls == 1);

  // Open wire-reject (negative corner_radius_dip) -> fails open via
  // OnSurfaceActivated(false, "wire_encode_failed").
  {
    FakeRuntime rt2;
    InitRuntime(rt2);
    auto h2 = zan::CreateZanDrmInvarContainerHost(
        zan::DrmContainerBackend::kWebView2, 0);
    RecordingDelegate del2;
    auto p2 = MakeParams(/*persistent=*/false);
    p2.bounds.corner_radius_dip = -1;
    CHECK(h2->Attach(parent, p2, &del2));
    runner.Drain();
    CHECK(del2.activation_failed == 1);
    CHECK(del2.last_failure_reason == "wire_encode_failed");
    CHECK(!h2->IsAlive());
    h2.reset();
    CHECK(rt2.detach_calls == 1);
  }

  // ReadCookiesForUrl PushJson failure (push_snapshot cleared after attach) ->
  // fails open via OnSurfaceCookiesRead(false).
  {
    FakeRuntime rt3;
    InitRuntime(rt3);
    auto h3 = zan::CreateZanDrmInvarContainerHost(
        zan::DrmContainerBackend::kWebView2, 0);
    RecordingDelegate del3;
    auto p3 = MakeParams(/*persistent=*/true);
    rt3.clear_push_on_attach = true;
    CHECK(h3->Attach(parent, p3, &del3));
    runner.Drain();
    CHECK(del3.activation_failed == 1);
    CHECK(rt3.detach_calls == 1);
  }

  // DeleteCookies valid path + PushJson failure (push_snapshot cleared) ->
  // fails open via OnSurfaceCookiesDeleted(false).
  {
    FakeRuntime rt4;
    InitRuntime(rt4);
    auto h4 = zan::CreateZanDrmInvarContainerHost(
        zan::DrmContainerBackend::kWebView2, 0);
    RecordingDelegate del4;
    auto p4 = MakeParams(/*persistent=*/true);
    CHECK(h4->Attach(parent, p4, &del4));
    EmitInvoke(
        "drmCookiesRead",
        R"({"gen":1,"reqId":1,"ok":true,"cookies":[{"name":"stale","value":"","domain":"netflix.com","hostOnly":false,"path":"/","secure":true,"httpOnly":false,"sameSite":"lax","expires":0,"partitionSite":"","partitionCrossSiteAncestor":false}]})");
    CHECK(rt4.pushed_jsons.size() == 2);
    auto d_del = base::JSONReader::ReadDict(rt4.pushed_jsons[1], base::JSON_PARSE_RFC);
    CHECK(d_del.has_value() && *d_del->FindString("op") == "deleteCookies");
    h4.reset();

    FakeRuntime rt5;
    InitRuntime(rt5);
    auto h5 = zan::CreateZanDrmInvarContainerHost(
        zan::DrmContainerBackend::kWebView2, 0);
    RecordingDelegate del5;
    auto p5 = MakeParams(/*persistent=*/true);
    CHECK(h5->Attach(parent, p5, &del5));
    rt5.loader.push_snapshot_ = nullptr;
    EmitInvoke(
        "drmCookiesRead",
        R"({"gen":1,"reqId":1,"ok":true,"cookies":[{"name":"stale","value":"","domain":"netflix.com","hostOnly":false,"path":"/","secure":true,"httpOnly":false,"sameSite":"lax","expires":0,"partitionSite":"","partitionCrossSiteAncestor":false}]})");
    runner.Drain();
    CHECK(del5.activation_failed == 1);
    CHECK(rt5.detach_calls == 1);
  }
}


void TestPrepareShowSurfaceIntegration() {
  base::SequencedTaskRunner runner;
  base::SequencedTaskRunner::SetCurrentForTest(&runner);
  void* parent = reinterpret_cast<void*>(static_cast<uintptr_t>(0x7777));

  auto EnablePrepare = [](FakeRuntime& rt) {
    rt.loader.capabilities_ |= ZAN_INVAR_CAP_PREPARE_SHOW;
    rt.loader.set_prepared_callback_ = &FakeSetPreparedCallback;
    rt.loader.prepare_show_ = &FakePrepareShow;
    rt.loader.cancel_prepare_ = &FakeCancelPrepare;
  };

  // 1. Happy path: SetVisible(true) places hidden FIRST, asks prepare_show,
  //    stays hidden until READY, reveals at exact bounds, and visible SetBounds
  //    updates bounds immediately.
  {
    FakeRuntime rt;
    InitRuntime(rt);
    EnablePrepare(rt);

    auto host = zan::CreateZanDrmInvarContainerHost(
        zan::DrmContainerBackend::kWebView2, 0);
    RecordingDelegate del;
    auto p = MakeParams(/*persistent=*/false);
    CHECK(host->Attach(parent, p, &del));
    CHECK(rt.platform_place_calls == 1);
    CHECK(!rt.last_place_visible);

    host->SetVisible(true);
    CHECK(rt.platform_place_calls == 2);  // Hidden pre-size Place(visible=false)
    CHECK(!rt.last_place_visible);
    CHECK(BoundsEqual(rt.last_place_bounds, p.bounds));
    CHECK(rt.prepare_show_calls == 1);
    CHECK(runner.PendingDelayed() == 1);
    CHECK(runner.last_delay_ms() == zan::kDrmPrepareShowFailOpenMs);
    const size_t i_ps = FindEventIndex(rt.lifecycle_events, "prepare_show");
    const size_t i_ph = FindEventIndex(rt.lifecycle_events, "platform_place_hide");
    CHECK(i_ph != std::string::npos && i_ps != std::string::npos && i_ph < i_ps);

    // Stale ticket ignored; matching READY reveals.
    CHECK(rt.prepared_cb != nullptr);
    rt.prepared_cb(7, 499, ZAN_INVAR_PREPARED_READY);
    CHECK(!rt.last_place_visible);
    rt.prepared_cb(7, 500, ZAN_INVAR_PREPARED_READY);
    CHECK(rt.platform_place_calls == 3);
    CHECK(rt.last_place_visible);
    CHECK(BoundsEqual(rt.last_place_bounds, p.bounds));

    // Visible resize passes updated bounds immediately (no re-prepare).
    zan::DrmContainerBounds grown{20, 30, 1280, 900, 1.5f, 0};
    host->SetBounds(grown);
    CHECK(rt.prepare_show_calls == 1);
    CHECK(rt.platform_place_calls == 4);
    CHECK(rt.last_place_visible);
    CHECK(BoundsEqual(rt.last_place_bounds, grown));

    // Stale delayed timeout after READY is a safe no-op.
    runner.DrainDelayed();
    CHECK(rt.cancel_prepare_calls == 0);
    host.reset();
  }

  // 2. Local 150ms fail-open timeout reveals WITHOUT cancelling (avoiding
  //    hide-then-show flash); hiding afterward cancels the unreaped late ticket.
  {
    FakeRuntime rt;
    InitRuntime(rt);
    EnablePrepare(rt);

    auto host = zan::CreateZanDrmInvarContainerHost(
        zan::DrmContainerBackend::kWebView2, 0);
    RecordingDelegate del;
    CHECK(host->Attach(parent, MakeParams(false), &del));
    host->SetVisible(true);
    CHECK(!rt.last_place_visible);
    CHECK(runner.PendingDelayed() == 1);
    runner.DrainDelayed();
    CHECK(rt.cancel_prepare_calls == 0);  // Revealed without cancel!
    CHECK(rt.last_place_visible);

    host->SetVisible(false);
    CHECK(!rt.last_place_visible);
    CHECK(rt.cancel_prepare_calls == 1);
    CHECK(rt.last_cancelled_ticket == 500);
    host.reset();
  }

  // 3. Synchronous re-entrancy inside prepare_show reveals immediately with 0 timers.
  {
    FakeRuntime rt;
    InitRuntime(rt);
    EnablePrepare(rt);
    rt.sync_prepare_ready = true;

    auto host = zan::CreateZanDrmInvarContainerHost(
        zan::DrmContainerBackend::kWebView2, 0);
    RecordingDelegate del;
    CHECK(host->Attach(parent, MakeParams(false), &del));
    host->SetVisible(true);
    CHECK(rt.prepare_show_calls == 1);
    CHECK(rt.last_place_visible);
    CHECK(runner.PendingDelayed() == 0);
    host.reset();
  }

  // 4. TIMED_OUT reveals; SetVisible(false) while preparing cancels ticket;
  //    Destroy while preparing cancels ticket BEFORE platform_detach and detach;
  //    delayed timeout after Destroy is a safe no-op (no raw-ptr UAF).
  {
    FakeRuntime rt;
    InitRuntime(rt);
    EnablePrepare(rt);

    auto host = zan::CreateZanDrmInvarContainerHost(
        zan::DrmContainerBackend::kWebView2, 0);
    RecordingDelegate del;
    CHECK(host->Attach(parent, MakeParams(false), &del));
    host->SetVisible(true);
    rt.prepared_cb(7, 500, ZAN_INVAR_PREPARED_TIMED_OUT);
    CHECK(rt.last_place_visible);
    runner.DrainDelayed();

    host->SetVisible(false);
    host->SetVisible(true);  // ticket 501
    CHECK(!rt.last_place_visible);
    host->SetVisible(false);
    CHECK(rt.cancel_prepare_calls == 1);
    CHECK(rt.last_cancelled_ticket == 501);
    runner.DrainDelayed();

    host->SetVisible(true);  // ticket 502
    CHECK(runner.PendingDelayed() == 1);
    host.reset();
    CHECK(rt.cancel_prepare_calls == 2);
    CHECK(rt.last_cancelled_ticket == 502);
    const size_t i_can = FindEventIndex(rt.lifecycle_events, "cancel_prepare");
    const size_t i_pd = FindEventIndex(rt.lifecycle_events, "platform_detach");
    const size_t i_det = FindEventIndex(rt.lifecycle_events, "detach");
    CHECK(i_can != std::string::npos && i_pd != std::string::npos &&
          i_det != std::string::npos);
    CHECK(i_can < i_pd && i_pd < i_det);
    runner.DrainDelayed();
  }

  // 5. Continuous resize during kPreparing updates hidden bounds in place
  //    without re-issuing ticket or resetting timer, and reveals at latest bounds.
  {
    FakeRuntime rt;
    InitRuntime(rt);
    EnablePrepare(rt);

    auto host = zan::CreateZanDrmInvarContainerHost(
        zan::DrmContainerBackend::kWebView2, 0);
    RecordingDelegate del;
    CHECK(host->Attach(parent, MakeParams(false), &del));
    host->SetVisible(true);
    CHECK(rt.prepare_show_calls == 1);
    CHECK(runner.PendingDelayed() == 1);

    zan::DrmContainerBounds latest{10, 10, 1000, 700, 1.25f, 0};
    for (int i = 0; i < 10; ++i) {
      latest.width += 10;
      host->SetBounds(latest);
    }
    CHECK(rt.prepare_show_calls == 1);     // Still single ticket!
    CHECK(rt.cancel_prepare_calls == 0);   // No cancel churn!
    CHECK(runner.PendingDelayed() == 1);   // Deadline not reset!
    CHECK(!rt.last_place_visible);
    CHECK(BoundsEqual(rt.last_place_bounds, latest));

    rt.prepared_cb(7, 500, ZAN_INVAR_PREPARED_READY);
    CHECK(rt.last_place_visible);
    CHECK(BoundsEqual(rt.last_place_bounds, latest));
    runner.DrainDelayed();
    host.reset();
  }

  // 6. Deferred kFocus while kPreparing: NOT pushed while hidden, flushed on reveal;
  //    cleared if hidden before reveal.
  {
    FakeRuntime rt;
    InitRuntime(rt);
    EnablePrepare(rt);

    auto host = zan::CreateZanDrmInvarContainerHost(
        zan::DrmContainerBackend::kWebView2, 0);
    RecordingDelegate del;
    CHECK(host->Attach(parent, MakeParams(false), &del));
    host->OnSurfaceActivated(1, true, "");
    runner.Drain();
    const size_t pushed_before = rt.pushed_jsons.size();

    host->SetVisible(true);
    host->Focus();
    CHECK(rt.pushed_jsons.size() == pushed_before);

    rt.prepared_cb(7, 500, ZAN_INVAR_PREPARED_READY);
    CHECK(rt.last_place_visible);
    CHECK(rt.pushed_jsons.size() == pushed_before + 1);
    CHECK(rt.pushed_jsons.back().find("\"op\":\"focus\"") != std::string::npos);
    runner.DrainDelayed();

    host->SetVisible(false);
    host->SetVisible(true);  // ticket 501
    host->Focus();
    host->SetVisible(false);
    const size_t pushed_after_hide = rt.pushed_jsons.size();
    host->SetVisible(true);  // ticket 502
    rt.prepared_cb(7, 502, ZAN_INVAR_PREPARED_READY);
    CHECK(rt.pushed_jsons.size() == pushed_after_hide);
    runner.DrainDelayed();
    host.reset();
  }

  // 7. Two concurrent surfaces route OnInvarPrepared strictly by surface_id.
  {
    FakeRuntime rt;
    InitRuntime(rt);
    EnablePrepare(rt);
    rt.multi_surface_mode = true;
    rt.next_surface_id = 10;

    auto host1 = zan::CreateZanDrmInvarContainerHost(
        zan::DrmContainerBackend::kWebView2, 0);
    auto host2 = zan::CreateZanDrmInvarContainerHost(
        zan::DrmContainerBackend::kWebView2, 0);
    RecordingDelegate del1, del2;
    CHECK(host1->Attach(parent, MakeParams(false), &del1));  // sid 10
    CHECK(host2->Attach(parent, MakeParams(false), &del2));  // sid 11
    host1->SetVisible(true);  // ticket 500
    host2->SetVisible(true);  // ticket 501
    rt.place_events.clear();

    rt.prepared_cb(11, 501, ZAN_INVAR_PREPARED_READY);
    CHECK(rt.place_events.size() == 1);
    CHECK(rt.place_events[0].first == rt.views_by_sid[11]);
    CHECK(rt.place_events[0].second == true);

    rt.prepared_cb(10, 500, ZAN_INVAR_PREPARED_READY);
    CHECK(rt.place_events.size() == 2);
    CHECK(rt.place_events[1].first == rt.views_by_sid[10]);
    CHECK(rt.place_events[1].second == true);
    runner.DrainDelayed();
    host2.reset();
    host1.reset();
  }

  // 8. !SurfaceStillOwned() (recycled foreign surface_id) skips cancel_prepare,
  //    prepare_show, Place, platform_detach, and detach in BOTH ApplyPrepareAction
  //    and Destroy.
  {
    FakeRuntime rt;
    InitRuntime(rt);
    EnablePrepare(rt);

    auto host = zan::CreateZanDrmInvarContainerHost(
        zan::DrmContainerBackend::kWebView2, 0);
    RecordingDelegate del;
    CHECK(host->Attach(parent, MakeParams(false), &del));
    void* const orig_view = rt.fake_native_view;
    host->SetVisible(true);  // ticket 500
    CHECK(rt.prepare_show_calls == 1);

    rt.fake_native_view = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(orig_view) ^ 0x0F0Fu);
    const int places_before = rt.platform_place_calls;

    host->SetVisible(false);
    CHECK(rt.cancel_prepare_calls == 0);
    CHECK(rt.platform_place_calls == places_before);

    host->SetVisible(true);
    CHECK(rt.prepare_show_calls == 1);
    CHECK(rt.platform_place_calls == places_before);

    rt.fake_native_view = orig_view;
    host->SetVisible(false);
    host->SetVisible(true);  // ticket 501 while owned
    CHECK(rt.prepare_show_calls == 2);
    rt.fake_native_view = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(orig_view) ^ 0xFF00u);
    const int cancels_before_destroy = rt.cancel_prepare_calls;
    host.reset();
    CHECK(rt.cancel_prepare_calls == cancels_before_destroy);
    CHECK(rt.platform_detach_calls == 0);
    CHECK(rt.detach_calls == 0);
    runner.DrainDelayed();
  }

  // 9. Missing one of the 3 symbols OR missing SequencedTaskRunner fails open.
  {
    FakeRuntime rt;
    InitRuntime(rt);
    rt.loader.capabilities_ |= ZAN_INVAR_CAP_PREPARE_SHOW;
    rt.loader.set_prepared_callback_ = &FakeSetPreparedCallback;
    rt.loader.prepare_show_ = &FakePrepareShow;
    rt.loader.cancel_prepare_ = nullptr;  // Missing 1 of 3 symbols!

    auto host = zan::CreateZanDrmInvarContainerHost(
        zan::DrmContainerBackend::kWebView2, 0);
    RecordingDelegate del;
    auto p = MakeParams(false);
    CHECK(host->Attach(parent, p, &del));
    host->SetVisible(true);
    CHECK(rt.prepare_show_calls == 0);
    CHECK(rt.last_place_visible);
    CHECK(BoundsEqual(rt.last_place_bounds, p.bounds));
    zan::DrmContainerBounds b2{5, 6, 700, 500, 1.0f, 0};
    host->SetBounds(b2);
    CHECK(BoundsEqual(rt.last_place_bounds, b2));
    host.reset();
  }
  {
    base::SequencedTaskRunner::SetCurrentForTest(nullptr);
    FakeRuntime rt;
    InitRuntime(rt);
    EnablePrepare(rt);
    auto host = zan::CreateZanDrmInvarContainerHost(
        zan::DrmContainerBackend::kWebView2, 0);
    RecordingDelegate del;
    CHECK(host->Attach(parent, MakeParams(false), &del));
    host->SetVisible(true);
    CHECK(rt.last_place_visible);
    host.reset();
    base::SequencedTaskRunner::SetCurrentForTest(&runner);
  }
}

void TestSameDipResizeAndPerCornerRadii() {
  base::SequencedTaskRunner runner;
  base::SequencedTaskRunner::SetCurrentForTest(&runner);
  void* parent = reinterpret_cast<void*>(static_cast<uintptr_t>(0x5678));

  FakeRuntime rt;
  InitRuntime(rt);
  auto host = zan::CreateZanDrmInvarContainerHost(
      zan::DrmContainerBackend::kWebView2, 0);
  RecordingDelegate del;

  zan::DrmContainerCreateParams params = MakeParams(false);
  params.bounds = zan::DrmContainerBounds{};
  params.bounds.x = 248;
  params.bounds.y = 8;
  params.bounds.width = 1170;
  params.bounds.height = 918;
  params.bounds.device_scale_factor = 1.5f;
  params.bounds.root_width_dip = 1426;
  params.bounds.root_height_dip = 934;
  params.bounds.client_width_px = 2139;
  params.bounds.client_height_px = 1400;
  params.bounds.corner_radii_dip = zan::DrmCornerRadii{0.0f, 0.0f, 6.0f, 6.0f};
  params.bounds.corner_radius_dip = 0;

  CHECK(host->Attach(parent, params, &del));
  CHECK(rt.last_clear_bg == 1);
  // Open payload MUST carry per-corner `cornerRadii: [0, 0, 6, 6]` and legacy `cornerRadius: 0`.
  CHECK(!rt.pushed_jsons.empty());
  CHECK(rt.pushed_jsons.back().find("\"cornerRadii\":[0.0,0.0,6.0,6.0]") !=
            std::string::npos ||
        rt.pushed_jsons.back().find("\"cornerRadii\":[0,0,6,6]") !=
            std::string::npos);

  const int places_before = rt.platform_place_calls;
  // Same-DIP continuous resize via window-level OnWidgetBoundsChanged without
  // extra Layout(): 1400 -> 1401 -> 1400 px @ 150% (identical DIP & root=934).
  // Every step MUST trigger re-placement and land bottom at 1388 -> 1389 -> 1388.
  {
    const auto px0 = zan::DrmDipToWinPixels(params.bounds, 144);
    CHECK(px0.y + px0.height == 1388);
  }
  zan::DrmContainerBounds resized = params.bounds;
  resized.client_height_px = 1401;
  host->SetBounds(resized);
  CHECK(rt.platform_place_calls == places_before + 1);
  CHECK(rt.last_place_bounds.client_height_px == 1401);
  {
    const auto px1 = zan::DrmDipToWinPixels(rt.last_place_bounds, 144);
    CHECK(px1.y + px1.height == 1389);
  }
  zan::DrmContainerBounds reverted = resized;
  reverted.client_height_px = 1400;
  host->SetBounds(reverted);
  CHECK(rt.platform_place_calls == places_before + 2);
  CHECK(rt.last_place_bounds.client_height_px == 1400);
  {
    const auto px2 = zan::DrmDipToWinPixels(rt.last_place_bounds, 144);
    CHECK(px2.y + px2.height == 1388);
  }

  // Transitioning out of split view to uniform 10 DIP sends per-corner update.
  const size_t pushed_before = rt.pushed_jsons.size();
  zan::DrmContainerBounds single = resized;
  single.corner_radii_dip = zan::DrmCornerRadii::Uniform(10.0f);
  single.corner_radius_dip = 10;
  host->SetBounds(single);
  CHECK(rt.pushed_jsons.size() == pushed_before + 1);
  CHECK(rt.pushed_jsons.back().find("\"op\":\"corner\"") != std::string::npos);
  CHECK(rt.pushed_jsons.back().find("\"radii\":[10") != std::string::npos);

  host->DetachAndDestroy();
}

int main() {
  TestPolicyMath();
  TestMixedVersionAndRollback();
  TestPostIsAsyncAndPlaceForwardsBounds();
  TestPersistentReconcileAndWriteback();
  TestEphemeralDropPartitionOrdering();
  TestCommandForwarding();
  TestWireRejectFailsOpenInsteadOfHanging();
  TestPrepareShowSurfaceIntegration();
  TestSameDipResizeAndPerCornerRadii();
  std::cout << "DRM_INVAR_SURFACE_PASS checks=" << g_checks << "\n";
  return 0;
}
"""


def verify_static_invariants() -> None:
    zan_dir = REPO_ROOT / "engine" / "overlay" / "chrome" / "browser" / "ui" / "zan"
    hdr = (zan_dir / "zan_drm_invar_surface.h").read_text(encoding="utf-8")
    for member in (
        "DrmInvarContainerHost* host_",
        "ZanInvarLoader* loader_",
        "void* native_parent_view_",
        "void* native_view_",
    ):
        expected = f"ZAN_DRM_RAW_PTR_EXCLUSION {member}"
        if expected not in hdr:
            raise AssertionError(
                f"zan_drm_invar_surface.h missing `{expected}` (Chromium raw-ptr plugin)"
            )
    cc = (zan_dir / "zan_drm_invar_surface.cc").read_text(encoding="utf-8")
    if "ZanInvarLoader::ForSurface" in cc:
        raise AssertionError(
            "zan_drm_invar_surface.cc must use ZanInvarLoader::Get() (never remote texture handle)"
        )
    if "ZanInvarLoader::Get()" not in cc:
        raise AssertionError(
            "zan_drm_invar_surface.cc must resolve ZanInvarLoader::Get()"
        )
    if (zan_dir / "zan_drm_invar_surface_mac.mm").exists():
        raise AssertionError(
            "Dead zan_drm_invar_surface_mac.mm must not exist while macOS Get() never loads"
        )
    win_view = (zan_dir / "zan_invar_view_win.cc").read_text(encoding="utf-8")
    pol = (zan_dir / "zan_drm_invar_surface_policy.h").read_text(encoding="utf-8")
    if 'L"Zan.FlyoutSidebar"' not in win_view or 'L"Zan.FlyoutSidebar"' not in pol:
        raise AssertionError("kDrmWinFlyoutSidebarProp drifted from zan_invar_view_win.cc")
    abi = (zan_dir / "zan_invar_abi.h").read_text(encoding="utf-8")
    bridge = (
        REPO_ROOT / "ui" / "packages" / "zan_shell" / "src" / "zan_invar_bridge.c"
    ).read_text(encoding="utf-8")
    loader_h = (zan_dir / "zan_invar_loader.h").read_text(encoding="utf-8")
    loader_cc = (zan_dir / "zan_invar_loader.cc").read_text(encoding="utf-8")
    if "#define ZAN_INVAR_CAP_PREPARE_SHOW (1u << 24)" not in abi:
        raise AssertionError("zan_invar_abi.h missing ZAN_INVAR_CAP_PREPARE_SHOW (1u << 24)")
    if "#define ZAN_INVAR_CAP_PREPARE_SHOW (1u << 24)" not in bridge:
        raise AssertionError("zan_invar_bridge.c missing ZAN_INVAR_CAP_PREPARE_SHOW (1u << 24)")
    for sym in (
        "zan_invar_set_prepared_callback",
        "zan_invar_prepare_show",
        "zan_invar_cancel_prepare",
    ):
        if sym not in bridge or sym not in loader_cc:
            raise AssertionError(f"missing {sym} in bridge or loader")
    if "HasPrepareShowSupport()" not in loader_h:
        raise AssertionError("missing HasPrepareShowSupport() in zan_invar_loader.h")



def main() -> int:
    verify_static_invariants()
    with tempfile.TemporaryDirectory(prefix="zan_drm_invar_surface_test_") as td:
        tp = pathlib.Path(td)
        (tp / "base" / "json").mkdir(parents=True, exist_ok=True)
        (tp / "base" / "functional").mkdir(parents=True, exist_ok=True)
        (tp / "base" / "task").mkdir(parents=True, exist_ok=True)
        (tp / "net" / "base" / "registry_controlled_domains").mkdir(
            parents=True, exist_ok=True
        )
        (tp / "chrome" / "browser" / "ui" / "zan").mkdir(
            parents=True, exist_ok=True
        )

        (tp / "base" / "values.h").write_text(
            wire_test.STUB_BASE_VALUES_H, encoding="utf-8"
        )
        (tp / "base" / "json" / "json_reader.h").write_text(
            wire_test.STUB_BASE_JSON_READER_H, encoding="utf-8"
        )
        (tp / "base" / "json" / "json_writer.h").write_text(
            wire_test.STUB_BASE_JSON_WRITER_H, encoding="utf-8"
        )
        (tp / "base" / "location.h").write_text(
            STUB_BASE_LOCATION_H, encoding="utf-8"
        )
        (tp / "base" / "logging.h").write_text(
            STUB_BASE_LOGGING_H, encoding="utf-8"
        )
        (tp / "base" / "time").mkdir(parents=True, exist_ok=True)
        (tp / "base" / "time" / "time.h").write_text(
            "#pragma once\nnamespace base { struct TimeDelta { int ms = 0; }; "
            "inline TimeDelta Milliseconds(int ms) { return {ms}; } }\n",
            encoding="utf-8",
        )
        (tp / "base" / "functional" / "bind.h").write_text(
            STUB_BASE_BIND_H, encoding="utf-8"
        )
        (tp / "base" / "task" / "sequenced_task_runner.h").write_text(
            STUB_TASK_RUNNER_H, encoding="utf-8"
        )
        (
            tp
            / "net"
            / "base"
            / "registry_controlled_domains"
            / "registry_controlled_domain.h"
        ).write_text(STUB_PSL_H, encoding="utf-8")
        (tp / "chrome" / "browser" / "ui" / "zan" / "zan_invar_loader.h").write_text(
            STUB_LOADER_H, encoding="utf-8"
        )

        wire_cc = (
            REPO_ROOT
            / "engine"
            / "overlay"
            / "chrome"
            / "browser"
            / "ui"
            / "zan"
            / "zan_drm_invar_wire.cc"
        )
        surface_cc = (
            REPO_ROOT
            / "engine"
            / "overlay"
            / "chrome"
            / "browser"
            / "ui"
            / "zan"
            / "zan_drm_invar_surface.cc"
        )

        compile_and_run(
            HARNESS_CC,
            "drm_invar_surface_test",
            tmp_dir=tp,
            include_dirs=[tp],
            extra_sources=[wire_cc, surface_cc],
            extra_flags=["-Wall", "-Wextra", "-Werror"],
            sanitize=True,
            unsafe_buffer_usage=True,
            capture_output=False,
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
