// Offline C++20 unit tests for Windows Remote GPU popup backdrop policy
// (`zan_remote_backdrop_policy.h`): hardware/WARP/RDP/battery/transparency
// support gates, concentric fractional-DPI rounded-rect projection, opacity
// clamping, and per-surface / multi-side lifecycle transitions.
// Evidence tier: Mock host.

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <optional>

#include "chrome/browser/ui/zan/zan_remote_backdrop_policy.h"

namespace {

int g_checks = 0;

void Check(bool ok, const char* what) {
  ++g_checks;
  if (!ok) {
    std::cerr << "WIN_REMOTE_BACKDROP_POLICY_FAIL: " << what << '\n';
    std::exit(1);
  }
}

bool Near(float a, float b) {
  return std::fabs(a - b) < 1e-4f;
}

void TestSupportGate() {
  zan::WinRemoteBackdropSupportInput base;
  base.os_supported = true;
  base.hwnd_valid = true;
  base.hwnd_no_redirection = true;
  base.software_renderer = false;
  base.remote_session = false;
  base.battery_saver = false;
  base.reduce_transparency = false;
  Check(zan::ShouldAllowWinRemoteBackdrop(base),
        "Win11 hardware non-redirected popup allows HostBackdropBrush");

  auto flip = [&](auto mutator, const char* label) {
    zan::WinRemoteBackdropSupportInput copy = base;
    mutator(copy);
    Check(!zan::ShouldAllowWinRemoteBackdrop(copy), label);
  };
  flip([](auto& s) { s.os_supported = false; }, "pre-Win11 refuses backdrop");
  flip([](auto& s) { s.hwnd_valid = false; }, "invalid HWND refuses backdrop");
  flip([](auto& s) { s.hwnd_no_redirection = false; },
       "redirected HWND without WS_EX_NOREDIRECTIONBITMAP refuses backdrop");
  flip([](auto& s) { s.software_renderer = true; },
       "WARP/software renderer refuses backdrop");
  flip([](auto& s) { s.remote_session = true; }, "RDP refuses backdrop");
  flip([](auto& s) { s.battery_saver = true; },
       "battery saver refuses backdrop");
  flip([](auto& s) { s.reduce_transparency = true; },
       "disabled transparency refuses backdrop");

  // Software adapter classification (WARP, SwiftShader, Basic Render Driver).
  Check(!zan::IsWinRemoteBackdropSoftwareAdapter(
            0x10DEu, 0x2C02u, /*uses_swiftshader=*/false,
            /*hardware_accel_enabled=*/true, /*gpu_compositing_disabled=*/false,
            "d3d11"),
        "NVIDIA hardware GPU is not software");
  Check(zan::IsWinRemoteBackdropSoftwareAdapter(
            0x1414u, 0x008cu, false, true, false, ""),
        "Microsoft Basic Render Driver (0x1414:0x008c) is software");
  Check(zan::IsWinRemoteBackdropSoftwareAdapter(
            0x10DEu, 0x2C02u, false, true, false, "d3d11-warp"),
        "--use-angle=d3d11-warp is software");
  Check(zan::IsWinRemoteBackdropSoftwareAdapter(
            0x10DEu, 0x2C02u, false, true, false, "swiftshader"),
        "--use-angle=swiftshader is software");
  Check(zan::IsWinRemoteBackdropSoftwareAdapter(
            0x10DEu, 0x2C02u, false, true, false, "swiftshader-webgl"),
        "--use-angle=swiftshader-webgl is software");
  Check(zan::IsWinRemoteBackdropSoftwareAdapter(
            0x10DEu, 0x2C02u, /*uses_swiftshader=*/true, true, false, ""),
        "GPUInfo::UsesSwiftShader is software");
  Check(zan::IsWinRemoteBackdropSoftwareAdapter(
            0x10DEu, 0x2C02u, false, /*hardware_accel_enabled=*/false, false,
            ""),
        "disabled hardware acceleration is software");
  Check(zan::IsWinRemoteBackdropSoftwareAdapter(
            0x10DEu, 0x2C02u, false, true, /*gpu_compositing_disabled=*/true,
            ""),
        "disabled GPU compositing is software");
}

void TestClassifyAndOpacity() {
  using Act = zan::WinRemoteBackdropAction;
  const double nan_v = std::numeric_limits<double>::quiet_NaN();
  const double inf_v = std::numeric_limits<double>::infinity();

  Check(zan::ClassifyWinRemoteBackdropRect(0, {8, 8, 220, 284, 10}) ==
            Act::kApplyRect,
        "side 0 positive rect applies");
  Check(zan::ClassifyWinRemoteBackdropRect(15, {8, 8, 220, 284, 10}) ==
            Act::kApplyRect,
        "max valid cascade side 15 applies");
  Check(zan::ClassifyWinRemoteBackdropRect(-1, {8, 8, 220, 284, 10}) ==
            Act::kReject,
        "negative side rejected");
  Check(zan::ClassifyWinRemoteBackdropRect(16, {8, 8, 220, 284, 10}) ==
            Act::kReject,
        "side >= kWinRemoteBackdropMaxSides rejected");
  Check(zan::ClassifyWinRemoteBackdropRect(0, {0, 0, 0, 0, 0}) ==
            Act::kClearSide,
        "zero rect clears side");
  Check(zan::ClassifyWinRemoteBackdropRect(2, {8, 8, 220, -1, 10}) ==
            Act::kClearSide,
        "non-positive height clears side");
  Check(zan::ClassifyWinRemoteBackdropRect(0, {nan_v, 8, 220, 284, 10}) ==
            Act::kReject,
        "NaN x rejected");
  Check(zan::ClassifyWinRemoteBackdropRect(0, {8, 8, inf_v, 284, 10}) ==
            Act::kReject,
        "Inf width rejected");
  Check(zan::ClassifyWinRemoteBackdropRect(0, {8, 8, 220, 284, nan_v}) ==
            Act::kReject,
        "NaN radius rejected");

  Check(zan::ClampWinRemoteBackdropOpacity(0.5).value() == 0.5f,
        "in-range opacity preserved");
  Check(zan::ClampWinRemoteBackdropOpacity(-0.2).value() == 0.0f,
        "negative opacity clamped to 0");
  Check(zan::ClampWinRemoteBackdropOpacity(1.8).value() == 1.0f,
        "opacity above 1 clamped to 1");
  Check(!zan::ClampWinRemoteBackdropOpacity(nan_v).has_value(),
        "NaN opacity rejected");
  Check(!zan::ClampWinRemoteBackdropOpacity(inf_v).has_value(),
        "Inf opacity rejected");
}

void TestConcentricDpiProjection() {
  const zan::WinRemoteBackdropRectDip card{8.0, 8.0, 220.0, 284.0, 10.0};

  // 100% DPI (1.0x): 236x300 client px.
  const auto p100 = zan::ComputeWinRemoteBackdropRectPx(card, 1.0, 236, 300);
  Check(p100.valid && Near(p100.x, 8.0f) && Near(p100.y, 8.0f) &&
            Near(p100.w, 220.0f) && Near(p100.h, 284.0f) &&
            Near(p100.radius, 10.0f),
        "100% DPI exact concentric rect");

  // 125% DPI (1.25x): 295x375 client px.
  const auto p125 = zan::ComputeWinRemoteBackdropRectPx(card, 1.25, 295, 375);
  Check(p125.valid && Near(p125.x, 10.0f) && Near(p125.y, 10.0f) &&
            Near(p125.w, 275.0f) && Near(p125.h, 355.0f) &&
            Near(p125.radius, 12.5f),
        "125% DPI exact concentric rect");

  // 150% DPI (1.5x): 354x450 client px.
  const auto p150 = zan::ComputeWinRemoteBackdropRectPx(card, 1.5, 354, 450);
  Check(p150.valid && Near(p150.x, 12.0f) && Near(p150.y, 12.0f) &&
            Near(p150.w, 330.0f) && Near(p150.h, 426.0f) &&
            Near(p150.radius, 15.0f),
        "150% DPI exact concentric rect");

  // 175% DPI (1.75x): 413x525 client px.
  const auto p175 = zan::ComputeWinRemoteBackdropRectPx(card, 1.75, 413, 525);
  Check(p175.valid && Near(p175.x, 14.0f) && Near(p175.y, 14.0f) &&
            Near(p175.w, 385.0f) && Near(p175.h, 497.0f) &&
            Near(p175.radius, 17.5f),
        "175% DPI exact concentric rect");

  // 200% DPI (2.0x): 472x600 client px.
  const auto p200 = zan::ComputeWinRemoteBackdropRectPx(card, 2.0, 472, 600);
  Check(p200.valid && Near(p200.x, 16.0f) && Near(p200.y, 16.0f) &&
            Near(p200.w, 440.0f) && Near(p200.h, 568.0f) &&
            Near(p200.radius, 20.0f),
        "200% DPI exact concentric rect");

  // Radius clamped to half the shorter dimension (pill capsule Space Tip).
  const auto pill = zan::ComputeWinRemoteBackdropRectPx(
      {12.0, 12.0, 180.0, 32.0, 99.0}, 1.5, 306, 84);
  Check(pill.valid && Near(pill.w, 270.0f) && Near(pill.h, 48.0f) &&
            Near(pill.radius, 24.0f),
        "oversized radius clamps to 0.5 * min(w, h) at 150%");

  // Clamping to client bounds never extends outside the HWND.
  const auto clipped = zan::ComputeWinRemoteBackdropRectPx(
      {-4.0, 8.0, 300.0, 400.0, 10.0}, 1.0, 250, 300);
  Check(clipped.valid && Near(clipped.x, 0.0f) && Near(clipped.y, 8.0f) &&
            Near(clipped.w, 250.0f) && Near(clipped.h, 292.0f),
        "out-of-bounds rect clamps strictly inside client area");

  // Completely outside or zero client size or invalid scale fails cleanly.
  Check(!zan::ComputeWinRemoteBackdropRectPx(
             {500.0, 0.0, 100.0, 100.0, 8.0}, 1.0, 200, 200)
             .valid,
        "rect past client edge rejected");
  Check(!zan::ComputeWinRemoteBackdropRectPx(card, 1.5, 0, 450).valid,
        "zero client width rejected");
  Check(!zan::ComputeWinRemoteBackdropRectPx(card, 0.0, 354, 450).valid,
        "zero scale rejected");
  Check(!zan::ComputeWinRemoteBackdropRectPx(card, 20.0, 354, 450).valid,
        "out-of-range scale rejected");
}

void TestSurfaceStateLifecycle() {
  zan::WinRemoteBackdropSurfaceState st;
  Check(!st.HasActiveSides(), "starts with no active sides");
  Check(!st.NeedsTargetReleaseForHwnd(0x1000),
        "detached surface needs no target release");
  Check(!st.ShouldConnectRoot(true, true),
        "cannot connect root without target or sides");

  // Attach target on HWND 0x1000 and add main card (side 0) + cascade (side 1).
  st.hwnd_key = 0x1000;
  st.target_attached = true;
  st.sides[0] = {8, 8, 220, 284, 10};
  Check(st.ShouldConnectRoot(true, true),
        "attached target + side 0 + non-empty client connects root");
  Check(!st.ShouldConnectRoot(true, false),
        "0x0 client defers root connection");
  Check(!st.ShouldConnectRoot(false, true),
        "unsupported environment never connects root");
  st.root_connected = true;

  st.sides[1] = {236, 40, 180, 140, 10};
  Check(st.sides.size() == 2, "supports independent main + side cascade rects");

  // Clearing side 1 keeps root connected because side 0 is still active.
  st.sides.erase(1);
  Check(!st.ShouldDisconnectRoot(),
        "clearing side 1 keeps root while side 0 remains");

  // Clearing side 0 disconnects root (0 GPU blur when menu hides).
  st.sides.erase(0);
  Check(st.ShouldDisconnectRoot(),
        "clearing last side disconnects target root");
  st.root_connected = false;

  // Parking warm surface clears all sides immediately.
  st.sides[0] = {8, 8, 220, 284, 10};
  st.sides[1] = {236, 40, 180, 140, 10};
  st.root_connected = true;
  st.ClearSides();
  Check(!st.HasActiveSides() && st.ShouldDisconnectRoot(),
        "ClearSides on Park empties sides and flags root disconnect");
  st.root_connected = false;

  // HWND change forces target release before re-attaching.
  Check(!st.NeedsTargetReleaseForHwnd(0x1000),
        "same HWND reuses lower target");
  Check(st.NeedsTargetReleaseForHwnd(0x2000),
        "different HWND requires releasing old lower target first");
  st.ResetTarget();
  Check(!st.target_attached && !st.root_connected && st.hwnd_key == 0,
        "ResetTarget clears target and root flags");
}

}  // namespace

int main() {
  TestSupportGate();
  TestClassifyAndOpacity();
  TestConcentricDpiProjection();
  TestSurfaceStateLifecycle();
  // 5. Environment probe cache TTL, wraparound, invalidation, and live overrides.
  {
    zan::WinRemoteBackdropEnvCache cache;
    Check(!cache.IsFresh(0), "initial env cache is not fresh at t=0");
    Check(!cache.IsFresh(100), "initial env cache is not fresh at t=100");
    zan::WinRemoteBackdropEnvState ok_env;
    ok_env.os_supported = true;
    ok_env.primary_adapter_software = false;
    cache.Store(ok_env, 1000);
    Check(cache.IsFresh(1000), "env cache fresh at sample time");
    Check(cache.IsFresh(1000 + zan::kWinRemoteBackdropEnvCacheTtlMs - 1),
          "env cache fresh just before TTL");
    Check(!cache.IsFresh(1000 + zan::kWinRemoteBackdropEnvCacheTtlMs),
          "env cache expires at exact TTL boundary");
    Check(!cache.IsFresh(999), "clock wraparound forces re-probe");
    Check(zan::ShouldAllowWinRemoteBackdrop(
              zan::ComposeWinRemoteBackdropSupport(cache.state, true, true, false)),
          "composed cached env + valid HWND allows backdrop");
    Check(!zan::ShouldAllowWinRemoteBackdrop(
              zan::ComposeWinRemoteBackdropSupport(cache.state, false, true, false)),
          "live invalid HWND overrides cached env immediately");
    Check(!zan::ShouldAllowWinRemoteBackdrop(
              zan::ComposeWinRemoteBackdropSupport(cache.state, true, false, false)),
          "live redirected HWND overrides cached env immediately");
    Check(!zan::ShouldAllowWinRemoteBackdrop(
              zan::ComposeWinRemoteBackdropSupport(cache.state, true, true, true)),
          "live GPU software renderer overrides cached env immediately");
    cache.Invalidate();
    Check(!cache.IsFresh(1000), "explicit invalidation clears freshness");
    Check(!zan::ShouldAllowWinRemoteBackdrop(
              zan::ComposeWinRemoteBackdropSupport(cache.state, true, true, false)),
          "invalidated env state fails closed");
  }

  std::printf("WIN_REMOTE_BACKDROP_POLICY_OK: %d checks\n", g_checks);
  return 0;
}
