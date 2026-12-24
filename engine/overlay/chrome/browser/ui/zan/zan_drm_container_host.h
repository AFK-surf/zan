#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DRM_CONTAINER_HOST_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DRM_CONTAINER_HOST_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "chrome/browser/ui/zan/zan_drm_tab_policy.h"

namespace zan {

// The contract between a tab's controller and the system DRM container it
// shows the tab's page in (macOS WKWebView, Windows WebView2). One
// implementation per platform; the controller is the same on both.
//
// Ownership and lifetime
//   - The controller owns the host, and outlives it as its delegate. A tab in
//     `DrmTabState::kChromium` has no host: nothing of the system engine is
//     created, warmed, or attached for it.
//   - Every call in either direction is on the browser UI thread.
//
// Calls from the host to its delegate
//   - Never from inside a call the controller makes into the host (`Attach`
//     included): results arrive from the platform's own event loop.
//   - None after `DetachAndDestroy()` returns: whatever was in flight is
//     dropped, not delivered late.
//   - A delegate method may close the tab, which detaches the host inside
//     the call. The controller never deletes a host inside one of its own
//     delegate calls (the object is deleted once that call has returned), so
//     after any delegate call returns an implementation checks that it is
//     still attached before going on.
//
// Activation
//   - `Attach` returning false: nothing was created, no delegate call ever
//     follows, and the controller settles the failure itself.
//   - `Attach` returning true: exactly one of `OnDrmContainerActivated` or
//     `OnDrmContainerActivationFailed` follows for `params.generation`,
//     unless `DetachAndDestroy()` comes first. A host need not time itself
//     out: the controller gives up on an activation that reports nothing and
//     calls `DetachAndDestroy()`.
//   - A host activates while it is hidden. The controller attaches every
//     host with `initially_visible` false and shows it only after it has
//     reported `OnDrmContainerActivated`: created, loaded and reported, all
//     of it hidden. `SetVisible(true)` changes what the user sees and is
//     never what a host waits for.
//   - After `OnDrmContainerCrashed` the host is dead (`IsAlive()` is false);
//     the controller calls `DetachAndDestroy()`.
//
// Free of Chromium headers and of bare std::min/std::max, so it compiles in
// offline C++20 tests and in Chromium's `zan` source_set alike.

// Where the container sits, in DIP, relative to the top-left corner of the
// content area of the `native_parent_view` given to `Attach`, y growing
// downward on every platform. `device_scale_factor` is for an implementation
// that must position in physical pixels (a Windows child window) and
// multiplies by it itself; one that positions in points (macOS) ignores it.
struct DrmContainerBounds {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
  float device_scale_factor = 1.0f;
  // Radius of the four corners of the page area, for an implementation whose
  // native view is not clipped by its parent. 0: square corners, or the
  // parent already clips.
  int corner_radius_dip = 0;

  constexpr bool IsEmpty() const { return width <= 0 || height <= 0; }
  constexpr bool operator==(const DrmContainerBounds&) const = default;
};

struct DrmContainerCreateParams {
  DrmContainerBackend backend = DrmContainerBackend::kChromiumNative;
  DrmStoragePolicy storage;
  uint64_t generation = 0;
  std::string initial_url;
  // In the container's store before `initial_url` is requested, so the first
  // request already carries the Profile's sign-in. Empty whenever
  // `storage.allow_cookie_sync_from_profile` is false.
  // For `initial_url` only: a container's page going to another site is
  // reported after it committed, so that one request left without the other
  // site's Profile cookies. Stopping it needs a before-navigation hook, which
  // this contract does not have yet.
  std::vector<DrmCookieRecord> initial_cookies;
  // Empty: the system engine's own.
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

inline constexpr int kDrmCookieReportMinIntervalSec = 10;

class DrmContainerHostDelegate {
 public:
  virtual ~DrmContainerHostDelegate() = default;

  // The container committed its first page and can be shown.
  virtual void OnDrmContainerActivated(uint64_t generation) = 0;
  virtual void OnDrmContainerActivationFailed(uint64_t generation,
                                              std::string_view reason) = 0;
  // The container's web content process went away at any time after
  // `Attach`.
  virtual void OnDrmContainerCrashed(uint64_t generation) = 0;
  // Anything in `state` changed. A new `url` is a committed navigation of the
  // container's page, a same-document one included.
  virtual void OnDrmNavigationStateChanged(const DrmNavigationState& state) = 0;
  // A browser shortcut was typed while the container had the keyboard; the
  // container did not act on it.
  virtual void OnDrmHostShortcut(DrmHostShortcut shortcut) = 0;
  // What the container's store would now send to `page_url`, its current
  // page, for writing back to the Profile. This is a report, not a change
  // event (WebView2 has none): an implementation reports when a navigation
  // completes and, while the page stays, at most once every
  // `kDrmCookieReportMinIntervalSec`; reporting the same cookies again is
  // fine. An implementation that cannot read cookie values never calls it,
  // and the controller must work without: what the user signs in to inside
  // the container then stays in the container. Never called when
  // `storage.allow_cookie_writeback_to_profile` is false.
  virtual void OnDrmCookiesChanged(std::string_view page_url,
                                   std::vector<DrmCookieRecord> cookies) = 0;
  // The container took keyboard focus (a click into its page, `Focus()`), or
  // lost it to anything else.
  virtual void OnDrmContainerFocusChanged(bool focused) = 0;
};

class DrmContainerHost {
 public:
  // Destroying an attached host detaches it first.
  virtual ~DrmContainerHost() = default;

  virtual DrmContainerBackend backend() const = 0;

  // `native_parent_view` per platform:
  //   - macOS: the `NSView*` that hosts the tab's page (the native view of the
  //     tab's own WebContents). The container becomes its topmost subview, so
  //     it follows that view's geometry, clipping, and show/hide.
  //   - Windows: the top-level browser window's `HWND`; `bounds` are relative
  //     to its client area.
  // At most once per host. See "Activation" above for what each result means.
  virtual bool Attach(void* native_parent_view,
                      const DrmContainerCreateParams& params,
                      DrmContainerHostDelegate* delegate) = 0;
  // Synchronous and idempotent: when it returns, the native view is out of
  // the window, nothing of the container is audible, and the delegate is
  // never called again. Safe to call from inside a delegate method, and on a
  // host that was never attached or has crashed.
  virtual void DetachAndDestroy() = 0;

  // Geometry and the tab's life. All are no-ops on a detached host.
  virtual void SetBounds(const DrmContainerBounds& bounds) = 0;
  virtual void SetVisible(bool visible) = 0;
  virtual void SetMuted(bool muted) = 0;
  // Gives keyboard focus to the container's page (the tab is selected again,
  // the user clicks back from the sidebar): page keys such as Space reach it
  // only after this. Does nothing, and reports nothing, while the container
  // is hidden or has not activated.
  virtual void Focus() = 0;

  // Navigation and zoom, with Chromium's tab semantics.
  virtual void Navigate(std::string_view url) = 0;
  virtual void GoBack() = 0;
  virtual void GoForward() = 0;
  virtual void Reload(bool bypass_cache) = 0;
  virtual void Stop() = 0;
  virtual void SetZoomFactor(double zoom_factor) = 0;

  virtual bool IsAlive() const = 0;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DRM_CONTAINER_HOST_H_
