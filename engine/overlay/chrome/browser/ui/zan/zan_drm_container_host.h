#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DRM_CONTAINER_HOST_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DRM_CONTAINER_HOST_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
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
// Stores
//   - A store that is kept (`storage.persistent`: a normal Profile's) is
//     never dropped by a host: not by `DetachAndDestroy()`, not when an
//     activation fails, not when the engine dies. It holds the sign-ins of
//     every container of the Profile.
//   - A store that is not kept is one container's alone (see
//     zan_drm_container_partition.h) and goes with it: the host closes the
//     container's view first and then drops the store, in that order (an
//     engine may keep the store's processes for as long as a view holds
//     it). Until then nothing of it is on disk.
//
// Free of Chromium headers and of bare std::min/std::max, so it compiles in
// offline C++20 tests and in Chromium's `zan` source_set alike.

// Per-corner radii (DIP), clockwise from top-left: (tl, tr, br, bl).
struct DrmCornerRadii {
  float top_left = 0.0f;
  float top_right = 0.0f;
  float bottom_right = 0.0f;
  float bottom_left = 0.0f;

  static constexpr DrmCornerRadii Uniform(float r) {
    return DrmCornerRadii{r, r, r, r};
  }
  constexpr bool IsEmpty() const {
    return top_left <= 0.0f && top_right <= 0.0f && bottom_right <= 0.0f &&
           bottom_left <= 0.0f;
  }
  constexpr bool IsUniform() const {
    return top_left == top_right && top_left == bottom_right &&
           top_left == bottom_left;
  }
  constexpr bool operator==(const DrmCornerRadii&) const = default;
};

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
  // Legacy uniform corner radius (DIP) for backward compatibility with older
  // UI libraries and macOS hosts. When `corner_radii_dip` is non-empty,
  // `EffectiveCornerRadii()` prefers `corner_radii_dip`.
  int corner_radius_dip = 0;
  // Top-level widget RootView dimensions in DIP (0 if unavailable). Used on
  // Windows to align trailing/bottom edges to `GetClientRect` when the native
  // client area ends between integral Views DIPs at fractional DPI.
  int root_width_dip = 0;
  int root_height_dip = 0;
  // Native Win32 client area dimensions in physical pixels (0 if unavailable).
  // Included in equality so same-DIP continuous resizes (e.g. 1400 -> 1401 px
  // at 150% DPI where RootView stays 934 DIP) always trigger re-placement.
  int client_width_px = 0;
  int client_height_px = 0;
  // Per-corner visual radii (DIP), clockwise from top-left (tl, tr, br, bl).
  DrmCornerRadii corner_radii_dip{};

  constexpr DrmCornerRadii EffectiveCornerRadii() const {
    if (!corner_radii_dip.IsEmpty()) {
      return corner_radii_dip;
    }
    if (corner_radius_dip > 0) {
      return DrmCornerRadii::Uniform(static_cast<float>(corner_radius_dip));
    }
    return DrmCornerRadii{};
  }
  constexpr bool IsEmpty() const { return width <= 0 || height <= 0; }
  constexpr bool operator==(const DrmContainerBounds&) const = default;
};

struct DrmContainerCreateParams {
  DrmContainerBackend backend = DrmContainerBackend::kChromiumNative;
  DrmStoragePolicy storage;
  uint64_t generation = 0;
  std::string initial_url;
  // With `storage.allow_cookie_sync_from_profile`: of the cookies the store
  // would send to `initial_url`, it holds exactly these when `initial_url`
  // is requested, or the activation fails (see "Initial cookies" below).
  // The first request then carries the Profile's sign-in, and none the
  // Profile no longer has (the user signed out in Chromium, changed
  // accounts there, or cleared its cookies, since a container last used the
  // store). Without the flag the list is empty and the store is left as it
  // is.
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

// Initial cookies. A host with `storage.allow_cookie_sync_from_profile` does
// five things before `initial_url` is requested. Their order and what they
// decide are `DrmInitialCookies` below, the same object on every platform;
// a host is its own only in how it reads, writes and deletes, and requests
// `initial_url` only when that object says `passed()`:
//   1. reads what its store would send to `initial_url`. A read that fails
//      fails the activation (`kDrmCookieStoreUnreadFailure`): a store that
//      cannot be read is not an empty one;
//   2. deletes what the store holds and was not given, and says of each
//      one how that went (`DrmCookieDeletion`). "Deleted" is its word that
//      the store was looked at afterwards and no longer has the cookie:
//      the host, or the framework under it, reads again, and where the
//      engine deletes late (WebView2 does) reads a bounded number of times
//      before it says "still there". One that is still there, or one
//      nothing is said of, fails the activation (`kDrmStaleCookieFailure`);
//   3. writes `initial_cookies`, each as given, and says of each one how
//      that went (`DrmCookieWrite`). "Written" is its word that the store
//      was looked at afterwards and has that cookie with the value and the
//      attributes given: the host, or the framework under it, reads that
//      cookie again. What the engine's write returns is not that word
//      (WKWebView has said "written" without looking). One that is not
//      written, or one nothing is said of, fails the activation
//      (`kDrmCookieNotWrittenFailure`);
//   4. reads the store again, the whole of what it would send;
//   5. fails the activation unless that is exactly the cookies given, by
//      name, domain, path and host-only, each with the `Secure` and
//      `HttpOnly` given, and no other.
// The read of steps 1 and 4 need not carry values (Invar's does not): the
// value of a cookie is checked where it is written, in step 3, and step 4
// is what shows that nothing else is there. A host whose read does carry
// them may compare them itself before it says "written".
// "As given" is every attribute. Where an engine cannot keep one, the host
// says so in its list of what it does not do, and what it reports later
// may differ in it: WKWebView gives a `Secure` cookie written with no
// SameSite back as `kNone`. So step 5 goes by the cookie, `Secure` and
// `HttpOnly` (both engines give those back right), not by SameSite; and for
// a cookie the controller knew, what a report says of those three is not
// taken. For one it did not know (a sign-in made in the
// container) the report is all there is: a host on an engine that cannot
// tell "no SameSite" from `None` reports `kUnspecified` for both, the one
// that does not make the cookie cross sites in Chromium.
// Deleting: both engines support real cookie deletion via
// `iv_web_cookies_delete` (landed in invar#2724 and pinned since
// invar@e8603382, with CHIPS partition fields from invar#2899). Hosts on
// `iv_webview.h` (`DrmWebViewContainerHost`) delete directly through
// `cookies_delete` and re-read the store in step 5 to verify the result.
// Only a kept store holds anything before step 3.

// One cookie of a store, whatever its value and its other attributes: its
// name, domain, path, host-only and partition (CHIPS). The site's own
// cookie and the one of the same name in a partition are two cookies.
// Of the partitions a store has, the first page's own request is sent
// one: the page's own site, set with no cross-site ancestor
// (`ShouldSyncCookieForTarget`). Only those are given, so a host lists
// only those in what it reads and reports, each with its partition. An
// engine that does not tell whether a cookie was set under a cross-site
// ancestor (WKWebView reads that as "no" for every cookie) lists such a
// cookie as one that was not: where the Profile does not have it, it is
// deleted with the rest that was not given, and reported, it reaches the
// Profile as the site's own partition's. Verified on macOS 27.3 WebKit /
// CFNetwork: A->B cross-site iframe Partitioned cookies are stored under
// the embedder's `StoragePartition` and completely isolated from top-level B,
// while A->B->A nested iframes store a 1-tuple `StoragePartition = site` with
// no cross-site-ancestor bit in `NSHTTPCookie.properties` (read back with
// `partition_cross_site_ancestor == 0`). A host on an engine that cannot
// read a cookie's partition at all says so in its list of what it does
// not do; its every activation of a site with a partitioned cookie fails.
inline bool IsSameDrmCookie(const DrmCookieRecord& a,
                            const DrmCookieRecord& b) {
  return a.name == b.name && a.domain == b.domain && a.path == b.path &&
         a.host_only == b.host_only && a.partition_site == b.partition_site &&
         a.partition_cross_site_ancestor == b.partition_cross_site_ancestor;
}

// A record as this contract has it: the domain canonical, with no leading
// dot (the engines' own interfaces give a domain cookie with one), a path
// from the root, and a partition that is none or a canonical PSL
// registrable domain (e.g. "netflix.com", never a hostname like
// "www.netflix.com" or the "https://..." an engine gives; normalized by
// both the browser and each host). A list with one that is not is no
// list: not read right, and never evidence that some cookie is gone.
inline bool IsWellFormedDrmCookie(const DrmCookieRecord& cookie) {
  return IsCanonicalDrmDomain(cookie.domain) && !cookie.path.empty() &&
         cookie.path.front() == '/' &&
         (cookie.partition_site.empty()
              ? !cookie.partition_cross_site_ancestor
              : IsCanonicalDrmDomain(cookie.partition_site));
}
inline bool AreWellFormedDrmCookies(
    const std::vector<DrmCookieRecord>& cookies) {
  for (const DrmCookieRecord& cookie : cookies) {
    if (!IsWellFormedDrmCookie(cookie)) {
      return false;
    }
  }
  return true;
}

// The `reason` of an activation that failed over its initial cookies: the
// store could not be read; it still holds a cookie the Profile no longer
// has; one of the Profile's was not written, or the store does not hold
// it, or holds it with another `Secure` or `HttpOnly`.
inline constexpr std::string_view kDrmCookieStoreUnreadFailure =
    "cookie-store-unread";
inline constexpr std::string_view kDrmStaleCookieFailure = "stale-cookie";
inline constexpr std::string_view kDrmCookieNotWrittenFailure =
    "cookie-not-written";

// Of `held`, what the store would send to the first page before anything
// was written, the cookies that are none of `given`.
inline std::vector<DrmCookieRecord> DrmCookiesToDelete(
    const std::vector<DrmCookieRecord>& given,
    const std::vector<DrmCookieRecord>& held) {
  std::vector<DrmCookieRecord> gone;
  for (const DrmCookieRecord& cookie : held) {
    bool wanted = false;
    for (const DrmCookieRecord& other : given) {
      wanted = wanted || IsSameDrmCookie(cookie, other);
    }
    if (!wanted) {
      gone.push_back(cookie);
    }
  }
  return gone;
}

// Empty when `read_back`, what the store would send to the first page after
// the host wrote and deleted, is exactly `given`: every one of them with
// its `Secure` and `HttpOnly`, and no other. Values are not looked at: a
// read may come without them, and `DrmCookieWrite` is what says of them.
// Else the reason the activation fails with.
inline std::string_view DrmCheckInitialCookies(
    const std::vector<DrmCookieRecord>& given,
    const std::vector<DrmCookieRecord>& read_back) {
  if (!DrmCookiesToDelete(given, read_back).empty()) {
    return kDrmStaleCookieFailure;
  }
  for (size_t i = 0; i < read_back.size(); ++i) {
    for (size_t j = i + 1; j < read_back.size(); ++j) {
      if (IsSameDrmCookie(read_back[i], read_back[j])) {
        return kDrmStaleCookieFailure;
      }
    }
  }
  for (const DrmCookieRecord& cookie : given) {
    bool there = false;
    for (const DrmCookieRecord& other : read_back) {
      there = there ||
              (IsSameDrmCookie(cookie, other) &&
               cookie.secure == other.secure &&
               cookie.http_only == other.http_only);
    }
    if (!there) {
      return kDrmCookieNotWrittenFailure;
    }
  }
  return {};
}

// How deleting one cookie went. `kDeleted` and `kWasAbsent` are said only
// after the store was read again and did not have it.
enum class DrmCookieDeletion { kDeleted, kWasAbsent, kStillThere };

// How writing one cookie went. `kWritten` is said only after that cookie
// was read again and had the value and the attributes given.
enum class DrmCookieWrite { kWritten, kNotWritten };

// The steps of "Initial cookies", in their order. A host makes one for an
// activation that has `storage.allow_cookie_sync_from_profile`, reads its
// store and calls `OnStoreRead`, deletes `to_delete()` and calls
// `OnDeleted` with how each went, in that order, writes `to_write()` and
// calls `OnWritten` with how each went, in that order, reads again and
// calls `OnStoreReadBack`, and requests `initial_url` only
// if `passed()`; else it fails the activation with `failure()`. A read
// that failed is `ok` false. A step out of its order fails like a store
// that was not read.
class DrmInitialCookies {
 public:
  explicit DrmInitialCookies(std::vector<DrmCookieRecord> given)
      : given_(std::move(given)) {}

  // True: go on with `to_delete()`. False: failed.
  bool OnStoreRead(bool ok, const std::vector<DrmCookieRecord>& held) {
    if (step_ != Step::kNew || !ok || !AreWellFormedDrmCookies(held) ||
        HasCrossSiteAncestorCookie(held)) {
      return Fail(kDrmCookieStoreUnreadFailure);
    }
    step_ = Step::kDeleting;
    to_delete_ = DrmCookiesToDelete(given_, held);
    return true;
  }
  // Empty when there is nothing to delete; `OnDeleted` is called all the
  // same.
  const std::vector<DrmCookieRecord>& to_delete() const { return to_delete_; }
  // `outcomes[i]` is how deleting `to_delete()[i]` went. True: go on with
  // `to_write()`. False: failed.
  bool OnDeleted(const std::vector<DrmCookieDeletion>& outcomes) {
    if (step_ != Step::kDeleting) {
      return Fail(kDrmCookieStoreUnreadFailure);
    }
    if (outcomes.size() != to_delete_.size()) {
      return Fail(kDrmStaleCookieFailure);
    }
    for (const DrmCookieDeletion outcome : outcomes) {
      if (outcome == DrmCookieDeletion::kStillThere) {
        return Fail(kDrmStaleCookieFailure);
      }
    }
    step_ = Step::kWriting;
    to_delete_.clear();
    return true;
  }
  // Empty except between `OnDeleted` and `OnWritten`; `OnWritten` is called
  // also when it is empty.
  const std::vector<DrmCookieRecord>& to_write() const {
    return step_ == Step::kWriting ? given_ : nothing_;
  }
  // `outcomes[i]` is how writing `to_write()[i]` went. True: go on and read
  // the store again. False: failed.
  bool OnWritten(const std::vector<DrmCookieWrite>& outcomes) {
    if (step_ != Step::kWriting) {
      return Fail(kDrmCookieStoreUnreadFailure);
    }
    if (outcomes.size() != given_.size()) {
      return Fail(kDrmCookieNotWrittenFailure);
    }
    for (const DrmCookieWrite outcome : outcomes) {
      if (outcome != DrmCookieWrite::kWritten) {
        return Fail(kDrmCookieNotWrittenFailure);
      }
    }
    step_ = Step::kReadingBack;
    return true;
  }
  // True: passed.
  bool OnStoreReadBack(bool ok, const std::vector<DrmCookieRecord>& read_back) {
    if (step_ != Step::kReadingBack || !ok ||
        !AreWellFormedDrmCookies(read_back) ||
        HasCrossSiteAncestorCookie(read_back)) {
      return Fail(kDrmCookieStoreUnreadFailure);
    }
    const std::string_view failure = DrmCheckInitialCookies(given_, read_back);
    if (!failure.empty()) {
      return Fail(failure);
    }
    step_ = Step::kPassed;
    return true;
  }
  bool passed() const { return step_ == Step::kPassed; }
  // Empty until it failed.
  std::string_view failure() const { return failure_; }

 private:
  static bool HasCrossSiteAncestorCookie(
      const std::vector<DrmCookieRecord>& cookies) {
    for (const DrmCookieRecord& cookie : cookies) {
      if (cookie.partition_cross_site_ancestor) {
        return true;
      }
    }
    return false;
  }
  enum class Step {
    kNew,
    kDeleting,
    kWriting,
    kReadingBack,
    kPassed,
    kFailed
  };
  bool Fail(std::string_view reason) {
    if (step_ != Step::kFailed) {
      step_ = Step::kFailed;
      failure_ = reason;
      to_delete_.clear();
    }
    return false;
  }

  const std::vector<DrmCookieRecord> given_;
  const std::vector<DrmCookieRecord> nothing_;
  std::vector<DrmCookieRecord> to_delete_;
  Step step_ = Step::kNew;
  std::string_view failure_;
};

// What runtime readiness requires of a host. The controller acts on these and
// has no other way to learn or to do them. While a platform's host leaves
// out any of the seven, that platform fails open to Chromium. Each
// platform's host keeps the list of what it does not do yet, and which of
// those block runtime readiness (the mask of these seven).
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
//   7. The Profile's cookies: it reports its cookies (`ReportsCookies()`
//      is true; one that does not is given none, so its container is never
//      signed in, which for a site that plays only to its subscribers is
//      no container), and it starts with the initial cookies and no other
//      for that address, written as given, every `DrmSameSite` included,
//      each one said written only after it was read again, and the whole
//      checked by a second read (see "Initial cookies"). A host that
//      fails the activation over one it cannot write (SameSite unspecified,
//      which most streaming sites' cookies are) fails every activation of
//      that site: the site does not work at all. Never written as another
//      cookie. And a real deletion: the engine's own, through Invar, or
//      writing an expiry shown on the platform's kept store to delete an
//      `HttpOnly` cookie and one in a partition. Without it, signing out in
//      Chromium once leaves the site with no container and no way to one.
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
  // completes, when `SetVisible(false)` hides a container that has
  // activated (the tab was switched away from: the last moment the store is
  // sure to be read before the tab closes), and, while the page stays, at
  // most once every `kDrmCookieReportMinIntervalSec`; reporting the same
  // cookies again is fine. The list is whole: a cookie an earlier report
  // for the page had, or `initial_cookies`, and this one has not, is taken
  // as deleted in the container and is deleted from the Profile. So a read
  // of the store that failed (the engine's own process went away) is no
  // report: nothing is called for it, never an empty or a shorter list, and
  // it is not tried again. Every record is well formed
  // (`IsWellFormedDrmCookie`): a list with one that is not is dropped whole.
  // Never called when
  // `storage.allow_cookie_writeback_to_profile` is false, nor by a host
  // whose `ReportsCookies()` is false.
  virtual void OnDrmCookiesChanged(std::string_view page_url,
                                   std::vector<DrmCookieRecord> cookies) = 0;
  // The container took keyboard focus (a click into its page, `Focus()`), or
  // lost it to anything else.
  virtual void OnDrmContainerFocusChanged(bool focused) = 0;
  // The container's page entered or exited HTML5 element fullscreen (used on
  // Windows WebView2 so the host browser enters/exits tab fullscreen).
  virtual void OnDrmContainerFullscreenChanged(bool) {}
};

class DrmContainerHost {
 public:
  // Destroying an attached host detaches it first.
  virtual ~DrmContainerHost() = default;

  virtual DrmContainerBackend backend() const = 0;
  // Whether this host calls `OnDrmCookiesChanged`. The same answer for the
  // host's whole life, asked before `Attach`. One that says no is given no
  // `initial_cookies` and neither cookie flag, its store keeps its own
  // sign-in, and its platform fails open to Chromium (the seventh item).
  virtual bool ReportsCookies() const = 0;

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

  // Periodic cookie writeback poll while the container is active.
  virtual bool NeedsPeriodicCookieWriteback() const { return false; }
  virtual void PollPeriodicCookieWriteback() {}
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DRM_CONTAINER_HOST_H_
