#ifndef CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_BACKDROP_POLICY_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_BACKDROP_POLICY_H_

#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <string_view>

namespace zan {

inline constexpr int kWinRemoteBackdropMaxSides = 16;
inline constexpr float kWinRemoteBackdropBlurStdDev = 30.0f;
inline constexpr float kWinRemoteBackdropSaturation = 1.0f;
inline constexpr uint32_t kWinMsBasicRenderVendorId = 0x1414u;
inline constexpr uint32_t kWinMsBasicRenderDeviceId = 0x008cu;
inline constexpr uint64_t kWinRemoteBackdropEnvCacheTtlMs = 2000u;

struct WinRemoteBackdropSupportInput {
  bool os_supported = false;
  bool hwnd_valid = false;
  bool hwnd_no_redirection = false;
  bool software_renderer = true;
  bool remote_session = false;
  bool battery_saver = false;
  bool reduce_transparency = false;
};

struct WinRemoteBackdropEnvState {
  bool os_supported = false, primary_adapter_software = true, remote_session = false,
       battery_saver = false, reduce_transparency = false;
};

struct WinRemoteBackdropEnvCache {
  bool valid = false;
  uint64_t sampled_ms = 0;
  WinRemoteBackdropEnvState state;

  bool IsFresh(uint64_t now_ms) const {
    return valid && now_ms >= sampled_ms && (now_ms - sampled_ms) < kWinRemoteBackdropEnvCacheTtlMs;
  }
  void Store(const WinRemoteBackdropEnvState& next, uint64_t now_ms) {
    valid = true; sampled_ms = now_ms; state = next;
  }
  void Invalidate() { valid = false; sampled_ms = 0; state = {}; }
};

inline constexpr WinRemoteBackdropSupportInput ComposeWinRemoteBackdropSupport(
    const WinRemoteBackdropEnvState& env, bool hwnd_valid, bool hwnd_no_redirection,
    bool gpu_software_renderer) {
  return {env.os_supported, hwnd_valid, hwnd_no_redirection,
          gpu_software_renderer || env.primary_adapter_software,
          env.remote_session, env.battery_saver, env.reduce_transparency};
}

inline constexpr bool ShouldAllowWinRemoteBackdrop(const WinRemoteBackdropSupportInput& in) {
  return in.os_supported && in.hwnd_valid && in.hwnd_no_redirection && !in.software_renderer &&
         !in.remote_session && !in.battery_saver && !in.reduce_transparency;
}

inline constexpr bool IsWinRemoteBackdropSoftwareAdapter(uint32_t vendor_id,
                                                         uint32_t device_id,
                                                         bool uses_swiftshader,
                                                         bool hardware_accel_enabled,
                                                         bool gpu_compositing_disabled,
                                                         std::string_view angle_switch) {
  if (gpu_compositing_disabled || !hardware_accel_enabled || uses_swiftshader) return true;
  if (vendor_id == kWinMsBasicRenderVendorId && device_id == kWinMsBasicRenderDeviceId) return true;
  return angle_switch == "d3d11-warp" || angle_switch == "swiftshader" ||
         angle_switch == "swiftshader-webgl";
}

struct WinRemoteBackdropRectDip {
  double x = 0.0, y = 0.0, w = 0.0, h = 0.0, radius = 0.0;
  constexpr bool operator==(const WinRemoteBackdropRectDip&) const = default;
};

struct WinRemoteBackdropRectPx {
  bool valid = false;
  int surface_w = 0, surface_h = 0;
  float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f, radius = 0.0f;
  constexpr bool operator==(const WinRemoteBackdropRectPx&) const = default;
};

enum class WinRemoteBackdropAction { kReject, kClearSide, kApplyRect };

inline WinRemoteBackdropAction ClassifyWinRemoteBackdropRect(
    int side, const WinRemoteBackdropRectDip& rect) {
  if (side < 0 || side >= kWinRemoteBackdropMaxSides || !std::isfinite(rect.x) ||
      !std::isfinite(rect.y) || !std::isfinite(rect.w) || !std::isfinite(rect.h) ||
      !std::isfinite(rect.radius)) {
    return WinRemoteBackdropAction::kReject;
  }
  return (rect.w > 0.0 && rect.h > 0.0) ? WinRemoteBackdropAction::kApplyRect
                                        : WinRemoteBackdropAction::kClearSide;
}

inline WinRemoteBackdropRectPx ComputeWinRemoteBackdropRectPx(
    const WinRemoteBackdropRectDip& rect, double scale, int client_w_px, int client_h_px) {
  if (!std::isfinite(rect.x) || !std::isfinite(rect.y) || !std::isfinite(rect.w) ||
      !std::isfinite(rect.h) || !std::isfinite(rect.radius) || !std::isfinite(scale) ||
      !(scale > 0.0 && scale <= 16.0) || !(rect.w > 0.0 && rect.h > 0.0) || client_w_px <= 0 ||
      client_h_px <= 0) {
    return {};
  }
  const double max_x = static_cast<double>(client_w_px);
  const double max_y = static_cast<double>(client_h_px);
  auto clamp = [](double v, double hi) { return v < 0.0 ? 0.0 : (v > hi ? hi : v); };
  const double cx0 = clamp(rect.x * scale, max_x);
  const double cy0 = clamp(rect.y * scale, max_y);
  const double cx1 = clamp((rect.x + rect.w) * scale, max_x);
  const double cy1 = clamp((rect.y + rect.h) * scale, max_y);
  const double cw = cx1 - cx0;
  const double ch = cy1 - cy0;
  if (!(cw > 0.0 && ch > 0.0)) return {};
  const double raw_r = rect.radius > 0.0 ? rect.radius * scale : 0.0;
  const double max_r = 0.5 * (cw < ch ? cw : ch);
  return {.valid = true,
          .surface_w = client_w_px,
          .surface_h = client_h_px,
          .x = static_cast<float>(cx0),
          .y = static_cast<float>(cy0),
          .w = static_cast<float>(cw),
          .h = static_cast<float>(ch),
          .radius = static_cast<float>(raw_r < max_r ? raw_r : max_r)};
}

inline std::optional<float> ClampWinRemoteBackdropOpacity(double opacity) {
  if (!std::isfinite(opacity)) return std::nullopt;
  return static_cast<float>(opacity < 0.0 ? 0.0 : (opacity > 1.0 ? 1.0 : opacity));
}

struct WinRemoteBackdropSurfaceState {
  uintptr_t hwnd_key = 0;
  double scale = 1.0;
  float opacity = 1.0f;
  bool target_attached = false;
  bool root_connected = false;
  std::map<int, WinRemoteBackdropRectDip> sides;

  bool HasActiveSides() const { return !sides.empty(); }
  bool NeedsTargetReleaseForHwnd(uintptr_t next_hwnd_key) const {
    return target_attached && hwnd_key != next_hwnd_key;
  }
  bool ShouldConnectRoot(bool supported, bool client_non_empty) const {
    return supported && target_attached && client_non_empty && !sides.empty();
  }
  bool ShouldDisconnectRoot() const { return root_connected && sides.empty(); }
  void ClearSides() { sides.clear(); }
  void ResetTarget() {
    hwnd_key = 0;
    target_attached = false;
    root_connected = false;
  }
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_REMOTE_BACKDROP_POLICY_H_
