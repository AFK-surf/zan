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

// What the master switch needs of a host. The controller acts on these and
// has no other way to learn or to do them. While a platform's host leaves
// out any of the seven, the Mixed DRM Tab stays off on that platform. Each
// platform's host keeps the list of what it does not do yet, and which of
// those hold the switch (the mask of these seven).
//   1. Loading while hidden: with `initially_visible` false the first page
//      still loads and activates (see "Activation"). Without it every
//      activation in a tab that is not in front times out.
//   2. Silence: `initially_muted` and `SetMuted(true)` really mute, and
//      nothing is audible once `DetachAndDestroy` returns. Nobody stands
//      behind the host here: a container that is not visible, its window
//      minimized or hidden included, plays on as a background tab does (the
//      engine does not stop it; Invar since invar#2658 does not either), and
//      is silent only when it is told so by one of these.
//   3. The keyboard: `Focus()` really gives its page the keyboard, and it
//      reports `OnDrmContainerFocusChanged(true)` each time its page takes
//      the keyboard, and `(false)` each time it loses it to anything else,
//      its window being deactivated included. After `SetVisible(false)` it
//      is taken to have lost it without saying so, and reports `true` again
//      when it next takes it, also if that is the last thing it reported.
//      (A host's tests include that one: hidden, shown, given the keyboard
//      again, it says so again.)
//   4. History: `DrmNavigationState::can_go_back` and `can_go_forward` as
//      its page's history has them. Back and forward are the container's
//      only as far as these say; without them every back is Chromium's.
//   5. Crashes: `OnDrmContainerCrashed` when the web content process goes
//      away at any time after `Attach`. Without it the tab stays on a dead
//      page.
//   6. Shortcuts: `OnDrmHostShortcut` for every browser shortcut typed
//      while its page has the keyboard. Without it new tab, close tab, the
//      address bar and tab switching do nothing while the user is in the
//      container.
//   7. Initial cookies written as given, every `DrmSameSite` included. A
//      host that fails the activation over one it cannot write (Windows:
//      SameSite unspecified, which most streaming sites' cookies are) fails
//      every activation of that site once the Profile's cookies are carried
//      in: the site does not work at all. Never written as another cookie.
//
// What a host may leave out with the switch on, and what its user then
// sees:
//   - `DrmNavigationState::url` after `Navigate`, before it committed. The
//     rule: a host reports only the address of the document on screen,
//     empty before the first commit, unchanged by a load that is under way,
//     failed, cancelled or turned into a download (the address the user
//     typed is the browser's to show meanwhile). Invar's view does so from
//     invar bd02546b (invar#2604) on Windows and macOS. The one lesser
//     service allowed is a host that reports the address the browser sent
//     it to with `Navigate` before that committed: the tab may show, and
//     leave its container for, an address its page never reached. An
//     address its page is going to by itself is never reported before it
//     commits, by any host: the address bar would name a page that is not
//     the one below it.
//   - `is_audible` always false: the tab shows no sound indicator while its
//     container plays. (Muting the tab must then not depend on that
//     indicator.)
//   - `Reload(true)` not bypassing the cache: a hard reload is a plain one.
//   - `OnDrmCookiesChanged` never called: what the user signs in to inside
//     the container stays in the container; Chromium's page for that site
//     is not signed in by it. Lesser service only for a host that is given
//     no `initial_cookies`: one that is has the Profile's copy written over
//     that sign-in at every start, and holds the switch (see "Turning the
//     switch on" in zan_drm_tab_controller.h).
//
// Not decided, and in neither list until it is: a page's request for
// fullscreen; a page opening a new window (a link meant for a new tab);
// downloads; permission requests (camera, notifications); dialogs the page
// raises (alert, confirm, a file chooser).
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

  // Geometry and the tab's life. All are no-ops on a detached host. From
  // `Attach` returning true on, each takes effect whether or not the
  // container has activated or is visible: what is set before the container
  // shows is how it shows.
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
  // `zoom_factor` is finite and above zero; a host starts at 1.0 and, like
  // the three above, takes it from `Attach` returning true on. The zoom is
  // the browser's: a host never changes it by itself (pinch, Ctrl+wheel and
  // its engine's own zoom keys are off or come back as shortcuts).
  virtual void SetZoomFactor(double zoom_factor) = 0;

  virtual bool IsAlive() const = 0;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DRM_CONTAINER_HOST_H_
