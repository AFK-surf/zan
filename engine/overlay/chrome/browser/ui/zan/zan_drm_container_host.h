#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DRM_CONTAINER_HOST_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DRM_CONTAINER_HOST_H_

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

#include "chrome/browser/ui/zan/zan_drm_tab_policy.h"

namespace zan {

// Cross-platform abstract host contract for an embedded OS-native DRM
// container (macOS WKWebView in PR 2; Windows WebView2 in PR 3).
//
// Everyday-path zero-intrusion contract:
//   - Implementations MUST be lazily instantiated only when a tab enters
//     `DrmTabState::kActivating`; `kChromium` tabs incur zero native view,
//     runtime, process, or hot-path overhead.
//   - `DetachAndDestroy()` MUST be idempotent, synchronous, mute/hide any
//     native view immediately, and fail open so container crashes or missing
//     runtimes never destabilize the host window or other tabs.
//
// Kept free of Chromium heavy headers and bare std::min/std::max so it can be
// compiled and verified in offline C++20 harnesses as well as Chromium's `zan`
// source_set with zero upstream `.patch` edits.

struct DrmContainerBounds {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  float device_scale_factor = 1.0f;

  constexpr bool IsEmpty() const { return width <= 0 || height <= 0; }
  constexpr bool operator==(const DrmContainerBounds&) const = default;
};

struct DrmContainerCreateParams {
  DrmContainerBackend backend = DrmContainerBackend::kChromiumNative;
  DrmStoragePolicy storage;
  uint64_t generation = 0;
  std::string initial_url;
  std::string user_agent;
  DrmContainerBounds bounds;
  bool initially_muted = false;
  bool initially_visible = true;
};

struct DrmNavigationState {
  std::string url;
  std::string title;
  std::string favicon_url;
  bool can_go_back = false;
  bool can_go_forward = false;
  bool is_loading = false;
  bool is_audible = false;

  bool operator==(const DrmNavigationState&) const = default;
};

class DrmContainerHostDelegate {
 public:
  virtual ~DrmContainerHostDelegate() = default;

  virtual void OnDrmContainerActivated(uint64_t generation) = 0;
  virtual void OnDrmContainerActivationFailed(uint64_t generation,
                                              std::string_view reason) = 0;
  virtual void OnDrmContainerCrashed(uint64_t generation) = 0;
  virtual void OnDrmNavigationStateChanged(const DrmNavigationState& state) = 0;
  virtual void OnDrmHostShortcut(DrmHostShortcut shortcut) = 0;
  virtual void OnDrmCookiesChanged(
      std::string_view origin_url,
      std::vector<DrmCookieRecord> cookies) = 0;
};

class DrmContainerHost {
 public:
  virtual ~DrmContainerHost() = default;

  virtual DrmContainerBackend backend() const = 0;
  virtual bool Attach(void* native_parent_view,
                      const DrmContainerCreateParams& params,
                      DrmContainerHostDelegate* delegate) = 0;
  virtual void DetachAndDestroy() = 0;

  // Synchronized tab lifecycle & geometry controls.
  virtual void SetBounds(const DrmContainerBounds& bounds) = 0;
  virtual void SetVisible(bool visible) = 0;
  virtual void SetMuted(bool muted) = 0;

  // Navigation & zoom controls preserving Chromium tab semantics.
  virtual void Navigate(std::string_view url) = 0;
  virtual void GoBack() = 0;
  virtual void GoForward() = 0;
  virtual void Reload(bool bypass_cache) = 0;
  virtual void Stop() = 0;
  virtual void SetZoomFactor(double zoom_factor) = 0;

  // Profile-isolated cookie bridge (no-op / refused for OTR profiles).
  virtual void InjectCookies(const std::vector<DrmCookieRecord>& cookies) = 0;
  virtual void ExportCookies(
      std::string_view target_url,
      std::function<void(std::vector<DrmCookieRecord>)> callback) = 0;

  virtual bool IsAlive() const = 0;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DRM_CONTAINER_HOST_H_
