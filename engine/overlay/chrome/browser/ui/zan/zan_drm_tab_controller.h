#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DRM_TAB_CONTROLLER_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DRM_TAB_CONTROLLER_H_

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "chrome/browser/ui/zan/zan_drm_container_host.h"
#include "chrome/browser/ui/zan/zan_drm_tab_policy.h"
#include "chrome/browser/ui/zan/zan_drm_tab_state.h"

#if defined(__has_include) && __has_include("base/memory/raw_ptr_exclusion.h")
#include "base/memory/raw_ptr_exclusion.h"
#endif
#ifndef RAW_PTR_EXCLUSION
#define RAW_PTR_EXCLUSION
#endif

namespace zan {

// One tab's Mixed DRM Tab controller (docs/mixed-drm-tab.md). It owns the
// tab's state machine and its system container, and is the only place that
// decides when a container is created, shown, and destroyed. It is the same
// code on every platform and knows neither Chromium nor AppKit nor Win32:
// everything it needs from the browser around it comes through
// `DrmTabControllerClient`.
//
// A tab that never needs the container costs this one object: no host is
// created and no client method that touches a native view is called.
//
// How it acts. What the state machine decides only changes what the tab
// should be: whether it has a container and which, whether Chromium's page
// is parked, whether that page is owed a load, which prompt shows, what the
// tab displays, whether the container is visible, muted, where and at what
// zoom. One function,
// `Reconcile`, compares that with what the browser and the container were
// last told and makes one call for the first difference it finds, then looks
// again from the start, until there is none. A call may come back into the
// controller before it returns (the user closes the tab from a notification,
// new settings are reported, the client deletes the controller): whatever
// that changes is what the tab should be now, and the loop that is already
// running goes on from there. Nothing that was interrupted has anything of
// its own left to finish. A closed tab is
// final: its container is destroyed and nothing else is done, except that a
// choice the user had just made on the prompt is still saved.
//
// The loop ends because each look settles one difference and nothing the
// controller does creates another: a host only moves forward through its
// stages, a failed one is not started again. That holds as long as what comes
// back from a call stops changing the tab at some point. A client that
// answered every call by changing it back would keep the loop going, so the
// loop gives up after `kDrmReconcileMaxSteps` and the next event takes it up
// again: a tab left behind for a moment, never a browser that hangs.
//
// Where Chromium's page is. While a container shows, the tab moves in the
// container and Chromium's page stays parked where it was. When the tab
// leaves a container that has moved on from the address it was started at,
// that page is owed one load of where the tab now is. The debt is made at
// that moment and at no other. It is dropped when the tab gets a container
// again. It is settled by the next page the browser navigates Chromium's
// page to, or by a navigation that is already under way when the load would
// be sent: the user's newer intent wins. Until it is settled, what the old
// page commits by itself (a script, a refresh) is neither the tab moving nor
// the debt paid: it is a page the tab has left. A debt that was sent and
// never committed (the tab went back into a container first) is still owed
// when that container fails. A tab that never had a container never has a
// debt, and nothing is asked of the browser.
//
// The keyboard and the browser's commands. While a container has its page:
//   - the browser's navigation of the tab to an address the container holds,
//     reload and stop, and back and forward as far as the container says it
//     has somewhere to go, are the container's: the entry that reports one
//     says so by returning true, and the browser then does nothing with
//     Chromium's parked page. Back from the container's first page is
//     Chromium's: its page goes back, and the tab is where that page then
//     is, out of the container, or, if that is a page the container's site
//     or film holds too, in a new container started there (the one it had
//     has no such page to go back to). Chromium's page committing again
//     the address it is parked at is not the tab moving: the browser
//     loading the parked page again (a discarded tab coming back), and
//     equally a back that lands on another history entry of that address,
//     or of the address the tab is at. What the container says is its last
//     report, so a press in the moment before a new one arrives may do
//     nothing or leave early;
//   - an address the container was sent to is where the tab is heading until
//     the container reports another page than it was on, the load it was
//     sent on ends where it was, or it is asked for something else: if the
//     tab leaves the container before that, Chromium's page is owed that
//     address, not the one the container was still on;
//   - a browser shortcut a container that shows reports is run by the
//     browser, also when the tab has left that container by the time it is
//     run. One from a container the controller has hidden is not: the tab
//     the key was typed in is no longer the one in front;
//   - the container is given the keyboard when the browser asks the page to
//     take it (`FocusPage`), and when it first shows if the keyboard is in
//     the page area at that moment. Never when the user is typing somewhere
//     else, never before the container has been told to show, and never in
//     a tab that is not shown: whoever shows the tab asks again;
//   - the browser is told whether the container has the keyboard, and told
//     that it has not when the container goes or its tab is hidden. (Not
//     when the tab closes: nothing more is said about a closed tab.)
// Apart from the shortcuts, each of these is for the container the tab has
// at that moment: one that was asked for and not yet made when the tab left
// that container is dropped with it.
//
// The Profile's cookies. A container of a normal Profile starts with the
// Profile's cookies for the site it is for: they are read before it is
// attached, so that its first request is already signed in, and the read
// counts against the activation deadline. They are all the container's
// store then holds for that page: what the Profile no longer has (the user
// signed out in Chromium) the store loses too. What the container then
// reports for the page the tab is on is compared with what its store was
// last known to hold for that page, and the difference goes to the Profile:
// a cookie that is new or changed is set, one that is gone (the user signed
// out in the container) is deleted, one that is as it was is not written
// again. A cookie that was known keeps the `Secure`, `HttpOnly` and
// SameSite it was known with, whatever the store says of them now and
// whether or not its value changed (a store does not give back every
// attribute it was given, and the Profile's sign-in is not rewritten
// weaker over that; a site that changes only those is not followed). A
// report with a record that is not well formed (`IsWellFormedDrmCookie`)
// is dropped whole: it is not evidence that anything is gone. A
// report that says the page has no cookie left, where some were known,
// counts when the next one says so too: a page seldom loses every cookie,
// and a store that could not be read must never pass for an empty one. So
// a sign-out that clears them all reaches the Profile one report later,
// and not at all if the tab closes or leaves its container before that
// report: the Profile keeps the sign-in, and the next container starts
// with it. A report that has cookies, none of them this page's, is one
// with no cookie.
// Each difference goes once, also when the tab closes or the controller is
// destroyed before the browser has been given it. A report for another
// address than the tab is on, its query included, is dropped: it does not
// say what is gone from this one, and dropping one loses less than taking
// it for this page's would. Nothing of another site crosses either way, and
// nothing at all for an incognito tab (`ComputeDrmStoragePolicy`,
// `ShouldSyncCookieForTarget`), nor for a host that reports no cookies:
// that one is given none either, and its store keeps its own sign-in. What
// crosses is less than the site's sign-in in these ways:
//   - only the cookies the first page would be sent go in. One for another
//     path or another host of the site (`/watch`, `help.`) is not read when
//     the container gets there, and one the Profile no longer has is not
//     deleted from the store there: when the container gets to that page
//     it is reported, is new to the controller, and is written back to the
//     Profile. So signing out in Chromium keeps the next container signed
//     out only as far as the first page's cookies go;
//   - of the cookies in a partition (CHIPS), the page's own site's, set
//     with no cross-site ancestor, cross with their partition. The site's
//     cookie in another site's partition, or set under a frame of another
//     site, stays where it is on both sides. WKWebView does not say which
//     cookies were set under a cross-site ancestor: one that was is
//     deleted from the store with the rest the Profile does not have, and
//     set later in the container, reaches the Profile as one that was not;
//   - a cookie deleted in Chromium while a container is open stays in that
//     container until it closes. It is not written back as long as the
//     container leaves it as it was; a site that renews it (a session that
//     rolls) brings it back to the Profile;
//   - two tabs of a Profile share its kept store. A sign-in made in one
//     tab's container and not yet reported is deleted from the store by a
//     container another tab starts on the site in those seconds;
//   - what a container did after its last report never reaches the
//     Profile, and the next container starts with the Profile's copy over
//     it. A host reports when its page finished loading, when its tab is
//     switched away from, and every `kDrmCookieReportMinIntervalSec`
//     otherwise, and none on its way out. So what is lost is what a page
//     did without navigating (a sign-out or a renewed session by script)
//     in the last seconds before its tab, in front, was closed, left its
//     container, or the browser quit.
//
// What this controller does not do yet. Each of these is absent from the
// interfaces below, not half done, and each is a change of its own:
//   - Another parent view for a container that is attached (the tab is
//     dragged to another window). It needs a change to the host contract
//     first.
//   - A real deletion of a cookie in a kept store (Invar exports none;
//     see "Initial cookies" in zan_drm_container_host.h). Until then a
//     store that will not let go of a cookie the Profile no longer has
//     (`kDrmStaleCookieFailure`) costs the site its container, each time
//     the user asks for one.
//   - A last report from a container that is going (see what is lost,
//     above). Reading its store takes longer than `DetachAndDestroy()` may,
//     so the container would have to outlive its tab, silent and out of the
//     window, for 2 seconds at most, and the Profile be written by something
//     that outlives the tab too.
//   - Telling an open container of a cookie deleted in Chromium, and
//     clearing a kept store when the user clears browsing data.
// Wiring this into the browser with the master switch still off needs a
// browser that shows a tab before it asks its page to take the keyboard.
// Turning the switch on also needs:
//   - a host that does all seven of "What the master switch needs of a
//     host" in zan_drm_container_host.h. The switch stays off on a platform
//     whose host leaves out any of them (each platform's host keeps the
//     list of what it does not do yet, and which of those hold the
//     switch); what else a host leaves out is lesser service, said there as
//     what the user then sees;
//   - fullscreen decided (it is "not decided" there): a film is what the
//     container is for;
//   - a way to ask for the container in an incognito window
//     (`OnUserRequestContainer` has no caller there yet): until then
//     "never for this site" chosen in an incognito tab cannot be taken
//     back for as long as the tab lives;
//   - the wiring's report of who navigated Chromium's page, checked on
//     real Chromium. A site that sends a signed-out container to a
//     sign-in page on another host, and is sent back by it, takes the tab
//     in and out of containers; the state machine stops that at
//     `kDrmContainerLeftByItselfLimit`, and to tell it from a user coming
//     back goes by three things the wiring says: `kPage` or not, the
//     navigation and page commands it calls before each of the user's, and
//     `IsChromiumPageNavigating`. A navigation that is not the user's
//     and calls one of those commands, or a page's own redirect reported
//     as not `kPage`, takes the brake away; a user's navigation that calls
//     none brings it early. The five runs that show the wiring has it
//     right are in docs/mixed-drm-tab.md (invariant 4), each also a test
//     of the wiring's. The cookies make
//     the round trip rarer and do not stop it: an incognito tab is given
//     none, and a site may not take them for a sign-in;
//   - the browser giving and taking each cookie's partition from and to
//     Chromium's partition key (the site as its registrable domain, the
//     cross-site ancestor bit), and each host its engine's: shown, on the
//     real stores, for a cookie the site set with `Partitioned`;
//   - on macOS, an answer to the cookies WKWebView cannot tell were set
//     under a cross-site ancestor (the limit above): shown not to be what
//     a site's sign-in is kept in, or told apart some other way;
//   - `LoadUrlInChromium` shown on real Chromium to go out as the leaving
//     site's navigation: a cross-site return carries no `SameSite=Strict`
//     cookie;
//   - an answer to what "clear browsing data" does to a container's kept
//     store (today: nothing; its cookies for a page are replaced by the
//     Profile's at the next start there, the rest of it stays);
//   - a real deletion of a cookie in a kept store, on both platforms:
//     Invar exporting the engine's, or writing an expiry shown, on that
//     platform's kept store, to delete an `HttpOnly` cookie and one in a
//     partition (on macOS it was measured not to delete an `HttpOnly` one
//     in a store that is not kept; the kept store is measured with the
//     macOS host). Without it the user who signs out in Chromium once has
//     no container for the site again;
//   - each platform's host shown, on its real store, to keep to "Initial
//     cookies": cookies of every kind (`HttpOnly`, `Secure`, each SameSite
//     and none, host-only, with a path) are read back and first reported
//     as given, and one the Profile does not have is deleted or fails the
//     activation with `kDrmStaleCookieFailure`;
//   - on Windows, a host that reports its cookies (today it does not, so
//     it is given none and no container of it is signed in) and writes an
//     initial cookie with no SameSite as given.

// What the sidebar and the address bar show for the tab while the container
// has its page, in place of what Chromium's own (parked) page says.
struct DrmTabDisplayState {
  // A container is being started for the tab. Chromium's parked page is
  // still what shows, for as long as a cold system engine takes (seconds),
  // so the browser says that the tab is switching.
  bool activating = false;
  bool in_container = false;
  DrmContainerBackend backend = DrmContainerBackend::kChromiumNative;
  DrmNavigationState navigation;
  DrmFallbackReason last_fallback_reason = DrmFallbackReason::kNone;
  bool can_reenter = false;
  std::string remembered;

  bool operator==(const DrmTabDisplayState&) const = default;
};

using DrmCookieList = std::vector<DrmCookieRecord>;

struct DrmPromptRequest {
  uint64_t prompt_id = 0;
  DrmContainerBackend backend = DrmContainerBackend::kChromiumNative;
  DrmUrl url;
};

// How long an activation may take before the tab is given back to Chromium:
// about twice the slowest cold start measured for a system engine (10.2 s,
// WebView2), on both platforms.
inline constexpr int kDrmActivationTimeoutSec = 20;

// More calls than one `Reconcile` can owe: a whole activation or a whole
// leaving is under twenty.
inline constexpr int kDrmReconcileMaxSteps = 256;

// The browser's side of one tab. Whoever owns the controller owns it through
// this object or beside it and destroys the controller first: the controller
// keeps a plain pointer and calls it until its own destructor has returned.
// Every method is called on the browser UI thread. The getters (`GetDrm*`,
// `CanonicalizeDrmUrl`, `IsChromiumPageNavigating`, `DrmPageAreaHasKeyboard`,
// `NowUnixSec`) answer without calling into the controller; every other
// method may, and may delete it.
class DrmTabControllerClient {
 public:
  virtual ~DrmTabControllerClient() = default;

  // --- The platform's container -------------------------------------------
  // A new, unattached host for `backend`; null when the system engine is not
  // there (the tab then stays in Chromium).
  virtual std::unique_ptr<DrmContainerHost> CreateDrmContainerHost(
      DrmContainerBackend backend) = 0;
  // The view to attach under and where, as `DrmContainerHost::Attach` and
  // `DrmContainerBounds` define them for the platform. A null parent fails
  // the activation.
  virtual void* GetDrmNativeParentView() = 0;
  virtual DrmContainerBounds GetDrmContainerBounds() = 0;
  // Empty: the system engine's own.
  virtual std::string GetDrmUserAgent(DrmContainerBackend backend) = 0;
  // A host is never deleted inside one of its own delegate calls. The
  // controller detaches it at once and hands the object here; delete it
  // after the current call stack has unwound.
  virtual void DeleteDrmContainerHostSoon(
      std::unique_ptr<DrmContainerHost> host) = 0;
  // Call `OnDrmActivationTimeout(generation)` after
  // `kDrmActivationTimeoutSec`. One pending call per controller is enough; a
  // later request replaces an earlier one, and one that arrives for an
  // activation the tab has left is ignored, so there is nothing to cancel.
  virtual void ScheduleDrmActivationTimeout(uint64_t generation) = 0;
  // The canonical parts of an address the container reported (GURL).
  virtual DrmUrl CanonicalizeDrmUrl(std::string_view url) = 0;

  // --- Chromium's own page under the container ----------------------------
  // Parked: muted, loading and media stopped, taking no input; it stays in
  // place and keeps its entry in the tab. A navigation of the page that has
  // not committed is cancelled, and unparking does not start it again.
  // Unparked: as any page.
  virtual void SetChromiumPageParked(bool parked) = 0;
  // Whether that page has a navigation under way that has not committed,
  // whoever started it: the user typed an address, followed a link, went
  // back, or an earlier `LoadUrlInChromium` is still loading. Answered from
  // the navigation requests in flight, not from the pending entry, which a
  // `pushState` of the old page discards while the load goes on.
  virtual bool IsChromiumPageNavigating() = 0;
  // Navigate that page to `url` as what it is: an address the container's
  // page chose (a link, a script, a redirect), so a navigation started by
  // the site the tab is leaving, with no user gesture. Never as one the
  // browser makes for the user (typed, a bookmark): that request would
  // carry `url`'s `SameSite=Strict` cookies, and any open redirect on a
  // listed site would send them where it likes. Its commit is still not
  // `kPage`: that is about what the controller counts, this about how the
  // request goes out. So the browser marks this navigation when it starts
  // it, and does not work out `kPage` from "started by a page, no gesture"
  // for it: reported `kPage`, it is dropped as the old page's own and the
  // tab is taken to be where its page is not.
  virtual void LoadUrlInChromium(const DrmUrl& url) = 0;
  // --- The keyboard ------------------------------------------------------
  // Whether the keyboard is in the tab's page area (the part of the window
  // a container covers), not in the address bar, the sidebar, another
  // window.
  virtual bool DrmPageAreaHasKeyboard() = 0;
  // The tab's container has the keyboard, or no longer has it.
  virtual void OnDrmContainerFocusChanged(bool focused) = 0;
  // The container's page entered or exited HTML5 fullscreen; always reset to
  // false when the container hides, crashes, detaches, or the tab closes.
  virtual void OnDrmContainerFullscreenChanged(bool) {}
  // A browser shortcut typed into the container: run it as if it had been
  // typed into the browser.
  virtual void RunDrmHostShortcut(DrmHostShortcut shortcut) = 0;

  // --- The Profile's cookies (never called for an incognito tab) ----------
  // The Profile's cookies that a request for `url` would carry, and more if
  // that is easier: the controller keeps only those. Each with its
  // partition (CHIPS), from Chromium's partition key: a cookie the Profile
  // holds for the site embedded in another site, given without it, would
  // become the site's own in the container. `callback` may run
  // inside the call or later, and more than once, also after the controller
  // is gone: only the first answer for the container it was asked for is
  // used. A read that failed is not answered (the activation then runs out
  // of time), never with an empty list: the container's store would be
  // cleared of the sign-in the Profile still has.
  virtual void ReadProfileCookies(
      const DrmUrl& url,
      std::function<void(DrmCookieList)> callback) = 0;
  // Set `set` in the Profile and delete `gone` from it (`IsSameDrmCookie`,
  // whatever value the Profile has for it by now); `url` is the page they
  // changed on. May be called from the controller's destructor, and must
  // then not call the controller.
  virtual void WriteProfileCookies(const DrmUrl& url,
                                   const DrmCookieList& set,
                                   const DrmCookieList& gone) = 0;
  virtual int64_t NowUnixSec() = 0;

  // --- What the user chose on the prompt ----------------------------------
  // "Always switch protected films" and "never for this site" (`domain` is
  // the list entry that site is, canonical as the denylist holds them):
  // save it in the Profile's settings. The tab that was asked already acts
  // on it; the others learn of it as of any settings change. Never called
  // for an incognito tab, whose choice lasts as long as the tab and is kept
  // nowhere else.
  // Either may be called from the controller's destructor, and must then
  // not call the controller.
  virtual void PersistDrmAutoSwitchOnEme() = 0;
  virtual void PersistDrmDenylistDomain(std::string_view domain) = 0;
  virtual void PersistDrmOnDemandAllowlistDomain(std::string_view) {}
  virtual void RemoveDrmDenylistDomain(std::string_view) {}
  virtual void RemoveDrmOnDemandAllowlistDomain(std::string_view) {}
  virtual void ClearDrmAutoSwitchOnEme() {}

  // --- Browser UI (Pion + Invar, through the snapshot) --------------------
  virtual void ShowDrmPrompt(const DrmPromptRequest& request) = 0;
  virtual void HideDrmPrompt() = 0;
  // `display_state()` changed: rebuild what shows the tab.
  virtual void OnDrmDisplayStateChanged() = 0;
};

class DrmTabController final : public DrmContainerHostDelegate {
 public:
  // `shown`: whether the tab is the one its window shows, as of now; changes
  // come through `OnTabShownChanged`. A tab created in the background says
  // so here, or its container would be shown over another tab's page.
  DrmTabController(DrmTabControllerClient* client,
                   DrmPlatform platform,
                   bool system_drm_available,
                   bool is_otr,
                   std::string_view profile_id,
                   DrmRoutingConfig config,
                   bool shown)
      : client_(client),
        machine_(platform, system_drm_available),
        is_otr_(is_otr),
        profile_id_(profile_id),
        storage_(ComputeDrmStoragePolicy(is_otr, profile_id)),
        base_config_(config),
        config_(std::move(config)),
        shown_(shown),
        alive_(std::make_shared<bool>(true)) {}

  DrmTabController(const DrmTabController&) = delete;
  DrmTabController& operator=(const DrmTabController&) = delete;

  // Destroys the container the tab has, as closing the tab does, saves a
  // choice the user made that is not saved yet, and tells the browser
  // nothing else.
  ~DrmTabController() override {
    *alive_ = false;  // A `Reconcile` under way stops at its next look.
    while (SaveAChoice() || WriteCookies()) {
    }
    if (host_) {
      Destroy(client_, std::move(host_));
    }
  }

  // --- Queries. None calls out. -------------------------------------------
  DrmTabState state() const { return machine_.state(); }
  // What the tab should display; the client is told whenever it changes.
  const DrmTabDisplayState& display_state() const { return display_; }
  bool has_host() const { return host_ != nullptr; }
  // Why the host said the tab's last activation failed (for the log; one
  // is `kDrmStaleCookieFailure`). Empty since a container was last asked
  // for, until one fails.
  const std::string& activation_failure() const { return activation_failure_; }
  // Names the document Chromium's page is on, for `OnEmePlaybackFailure`.
  uint64_t navigation_serial() const { return machine_.navigation_serial(); }

  // --- Chromium's page ----------------------------------------------------
  // The tab's own page committed a main-frame navigation. `source` is
  // `kPage` when the page did it by itself (renderer-initiated, no user
  // gesture) and `kBrowser` for everything the browser or the user started.
  // Which of those is the load the tab asked for on leaving a container
  // (`kLeavingLoad`) is not taken from the caller: a caller that never says
  // so would have a site that keeps leaving its container start one without
  // end. It is the first one after `LoadUrlInChromium` was called; a caller
  // that tells them apart is told nothing different.
  void OnChromiumNavigationCommitted(const DrmUrl& url,
                                     DrmNavigationSource source) {
    if (source != DrmNavigationSource::kPage) {
      source = leaving_load_sent_ ? DrmNavigationSource::kLeavingLoad
                                  : DrmNavigationSource::kBrowser;
      leaving_load_sent_ = false;
    }
    // The page that is parked under a container committing again the
    // address it is parked at (a discarded tab coming back, an error page
    // loading itself again) takes the tab nowhere. Any other address the
    // browser takes it to does; see "The keyboard and the browser's
    // commands".
    const bool again = ContainerHasPage() && url == chromium_at_;
    chromium_at_ = url;
    // See "Where Chromium's page is".
    if (again || (chromium_behind_ && source == DrmNavigationSource::kPage &&
                  client_->IsChromiumPageNavigating())) {
      return;
    }
    chromium_behind_ = load_owed_ = container_moved_ = false;
    Apply(machine_.OnChromiumNavigationCommitted(url, source, config_));
  }
  // The browser is about to navigate the tab to `url` (the address bar, a
  // bookmark, a link opened in this tab). True: the container takes it, and
  // the browser does not navigate Chromium's page. This and the four page
  // commands are called for every navigation and command the user chose,
  // in a container or not, and for no other: not for the load the tab
  // asked for (`LoadUrlInChromium`), not for what a page starts by itself,
  // not for a redirect. After one, what Chromium's page commits is no
  // longer taken for the tab's load. The two ways to get it wrong are not
  // alike: one of the user's that is not called brings the brake on a site
  // that keeps leaving its container early; one that is not the user's and
  // is called (a hook that every navigation passes) takes the brake away.
  bool OnChromiumNavigationRequested(const DrmUrl& url) {
    // The address the tab's load was sent to, asked for while that load is
    // out, is that load coming round (after the old page's `beforeunload`).
    if (!(leaving_load_sent_ && url == owed_url_)) {
      UserActed();
    }
    return machine_.StaysInContainer(url, config_) &&
           Ask(Once{OnceKind::kNavigate, url.spec}, url);
  }
  // The browser's page commands. True: the container takes it. False: it is
  // Chromium's page that goes back, reloads, stops.
  bool GoBack() {
    UserActed();
    return display_.navigation.can_go_back && Ask(Once{OnceKind::kBack});
  }
  bool GoForward() {
    UserActed();
    return display_.navigation.can_go_forward && Ask(Once{OnceKind::kForward});
  }
  bool Reload(bool bypass_cache) {
    UserActed();
    return Ask(Once{bypass_cache ? OnceKind::kHardReload : OnceKind::kReload});
  }
  bool Stop() {
    UserActed();
    return Ask(Once{OnceKind::kStop});
  }
  // The browser gives the keyboard to the tab's page. True: it is the
  // container's and not Chromium's page's to take. The container is given
  // it once it shows; in a tab that is not shown it is given nothing.
  bool FocusPage() {
    if (!ContainerHasPage()) {
      return false;
    }
    focus_owed_ = shown_;
    Reconcile();
    return true;
  }

  // Protected playback failed in the document that was current at
  // `navigation_serial`.
  void OnEmePlaybackFailure(uint64_t navigation_serial) {
    Apply(machine_.OnEmePlaybackFailure(navigation_serial, config_));
  }

  // --- The user -----------------------------------------------------------
  // "Always" and "never for this site" hold in this tab from this call on,
  // and are saved even if the tab closes or the controller is destroyed
  // before the browser has been asked to. Taking one back in the settings
  // makes other tabs ask again. This tab was also taken off what it was
  // asked about (that film, or that whole site), and is not asked about it
  // again whatever the settings say, until the user asks for the container.
  bool OnPromptDecision(DrmPromptChoice choice, uint64_t prompt_id) {
    if (machine_.state() != DrmTabState::kPromptPending ||
        machine_.prompt_id() != prompt_id) {
      return false;
    }
    Apply(machine_.OnPromptDecision(choice, prompt_id, config_));
    return true;
  }
  void OnUserSwitchToChromium() { Apply(machine_.OnUserSwitchToChromium()); }
  // Asking for the container takes back the "never for this site" an
  // incognito tab chose, which is in no settings the user could edit: for
  // the site the tab is on, whether or not a container then starts.
  // Profile-level denylist entries stay enforced until explicitly cleared via
  // `OnUserForgetChoice()`.
  void OnUserRequestContainer() {
    if (is_otr_) {
      const std::string& host = machine_.current_url().host;
      if (std::erase_if(otr_denylist_, [&host](const std::string& domain) {
            return DrmHostMatchesDomain(host, domain);
          }) > 0) {
        config_ = base_config_;
        ApplyOtrOverlays();
      }
    }
    Apply(machine_.OnUserRequestContainer(config_));
  }

  // Scope key for the fallback retry toast: identifies the site or film the
  // user can re-enter on the current page. Empty when the current page is not
  // eligible to re-enter. Survives the controller's own post-crash Chromium
  // reload and same-video timestamp/tracking `replaceState` updates, while
  // rejecting clicks after navigating away to another video or site.
  std::string CurrentRetryScopeKey() const {
    if (!display_.can_reenter) {
      return {};
    }
    if (const DrmRoute route = RouteDrmUrl(machine_.current_url(), config_)) {
      return route.key;
    }
    return ComputeUnlistedDrmAccountingScope(machine_.current_url());
  }

  bool OnUserRetryFallbackToast(std::string_view expected_scope) {
    if (expected_scope.empty() || !display_.can_reenter ||
        CurrentRetryScopeKey() != expected_scope) {
      return false;
    }
    OnUserRequestContainer();
    return true;
  }

  // Forgets whatever choice is currently remembered for the tab's page:
  //   - "never": removes matching domains from denylist and clears `taken_off_`
  //     for the current route so the page can prompt or re-enter again.
  //   - "site": removes matching domains from `user_on_demand_allowlist`.
  //   - "all": clears `auto_switch_on_demand_eme` and any matching site entry
  //     so one click returns `remembered` to empty.
  // Never writes to Profile prefs in an OTR tab.
  void OnUserForgetChoice() {
    const std::string remembered =
        DrmRememberedState(machine_.current_url(), config_);
    if (remembered.empty()) {
      return;
    }
    const std::string& host = machine_.current_url().host;
    if (remembered == "never") {
      RemoveMatchingDomains(config_.user_denylist, host,
                            is_otr_ ? &otr_suppressed_denylist_ : nullptr,
                            is_otr_ ? nullptr : &remove_denylist_,
                            is_otr_ ? &otr_denylist_ : &save_denylist_);
      machine_.ClearTakenOffForCurrentUrl(config_);
    } else if (remembered == "site") {
      RemoveMatchingDomains(
          config_.user_on_demand_allowlist, host,
          is_otr_ ? &otr_suppressed_on_demand_allowlist_ : nullptr,
          is_otr_ ? nullptr : &remove_on_demand_allowlist_,
          is_otr_ ? &otr_on_demand_allowlist_ : &save_on_demand_allowlist_);
    } else if (remembered == "all") {
      config_.auto_switch_on_demand_eme = false;
      if (is_otr_) {
        otr_auto_switch_override_ = false;
      } else {
        save_auto_switch_op_ = AutoSwitchPrefOp::kSetFalse;
      }
      RemoveMatchingDomains(
          config_.user_on_demand_allowlist, host,
          is_otr_ ? &otr_suppressed_on_demand_allowlist_ : nullptr,
          is_otr_ ? nullptr : &remove_on_demand_allowlist_,
          is_otr_ ? &otr_on_demand_allowlist_ : &save_on_demand_allowlist_);
    }
    SyncDisplayMetadata();
    Reconcile();
  }

  // The master switch and every other settings change.
  void OnConfigChanged(DrmRoutingConfig config) {
    base_config_ = config;
    config_ = std::move(config);
    ApplyOtrOverlays();
    Apply(machine_.OnPolicyConfigChanged(config_));
  }
  void OnRuntimeUnavailable() { Apply(machine_.OnRuntimeUnavailable()); }

  // --- The tab, as the browser has it --------------------------------------
  // Each is remembered whether or not the tab has a container, and is how
  // the next one starts.
  //
  // Muted by the user (the tab's own mute). Not the silence of a parked
  // page: that is `SetDrmChromiumPageParked`, and is Chromium's page's.
  // This is all that mutes a container: one whose tab is not shown, or
  // whose window is minimized, plays on as Chromium's page would there, and
  // no engine stops it for being out of sight.
  void OnTabMutedChanged(bool muted) {
    muted_ = muted;
    Reconcile();
  }
  // The page area moved or changed size: `GetDrmContainerBounds` answers
  // differently now. A tab that is not shown need not say so: the page area
  // is read again when it is next shown, before its container shows.
  void OnTabBoundsChanged() {
    bounds_stale_ = true;
    Reconcile();
  }
  // The tab's zoom, 1.0 for none: what Chromium has for the host of the
  // parked page (its zoom is by host, and the container's sites are that
  // host's). The browser changes it for its zoom commands, also the ones a
  // container reports as shortcuts. Nothing comes back: the container has
  // no zoom of its own to disagree with. Anything but a finite factor above
  // zero is not a zoom and is ignored.
  void OnTabZoomChanged(double factor) {
    if (!std::isfinite(factor) || factor <= 0.0) {
      return;
    }
    zoom_ = factor;
    Reconcile();
  }

  // --- The tab's life -----------------------------------------------------
  // Shown: the selected tab of a window that is not minimized.
  void OnTabShownChanged(bool shown) {
    // What happened to the page area while the tab was not shown was not
    // necessarily said.
    if (shown && !shown_) {
      bounds_stale_ = true;
    }
    shown_ = shown;
    // Whoever shows the tab again says where the keyboard goes then.
    focus_owed_ = focus_owed_ && shown;
    Reconcile();
  }
  // Detaching from a window tears down the container without marking
  // the site user-declined.
  void OnTabDetachedFromWindow() {
    Apply(machine_.OnTabDetachedFromWindow());
  }
  // Final, whatever the state machine still had to say about it.
  void OnTabClosed() {
    closed_ = true;
    Apply(machine_.OnTabClosed());
  }
  // The deadline asked for with `ScheduleDrmActivationTimeout` passed.
  void OnDrmActivationTimeout(uint64_t generation) {
    Apply(machine_.OnContainerActivationFailed(generation));
  }

  // Periodic cookie writeback poll while the container has its page.
  bool NeedsPeriodicCookieWriteback() const {
    return ContainerHasPage() && host_ && host_->ReportsCookies() &&
           host_->NeedsPeriodicCookieWriteback();
  }
  void PollPeriodicCookieWriteback() {
    if (ContainerHasPage() && host_ && host_->ReportsCookies()) {
      host_->PollPeriodicCookieWriteback();
    }
  }

  // --- DrmContainerHostDelegate -------------------------------------------
  // A host the tab should no longer have may still call until `Reconcile`
  // has destroyed it. It is not heard: the state machine knows its
  // generation is over, and its page is not the tab's to display.
  void OnDrmContainerActivated(uint64_t generation) override {
    if (!machine_.OnContainerActivated(generation)) {
      return;
    }
    display_.in_container = true;
    display_.activating = false;
    SyncDisplayMetadata();
    focus_owed_ = shown_ && client_->DrmPageAreaHasKeyboard();
    Reconcile();
  }
  void OnDrmContainerActivationFailed(uint64_t generation,
                                      std::string_view reason) override {
    activation_failure_ = std::string(reason);
    Apply(machine_.OnContainerActivationFailed(generation));
  }
  void OnDrmContainerCrashed(uint64_t generation) override {
    Apply(machine_.OnContainerCrashed(generation));
  }
  void OnDrmNavigationStateChanged(const DrmNavigationState& state) override {
    if (!HostIsCurrent()) {
      return;
    }
    const bool load_ended = display_.navigation.is_loading && !state.is_loading;
    display_.navigation = state;
    // An address that is no page of any site (empty, about:blank) is
    // displayed and says nothing about where the tab is. Any other one off
    // the site takes the tab back to Chromium.
    const DrmUrl url = client_->CanonicalizeDrmUrl(state.url);
    if (url.host.empty()) {
      Apply(DrmTabAction{});
      return;
    }
    // It went somewhere, or the load it was sent on is over and it did not.
    if (load_ended || url != machine_.current_url()) {
      heading_ = DrmUrl{};
    }
    container_moved_ = url != want_.url;
    Apply(machine_.OnContainerNavigationCommitted(want_.generation, url,
                                                  config_));
  }
  void OnDrmHostShortcut(DrmHostShortcut shortcut) override {
    if (ContainerHasPage() && host_visible_) {
      shortcuts_.push_back(shortcut);
      Reconcile();
    }
  }
  void OnDrmContainerFocusChanged(bool focused) override {
    if (HostIsCurrent()) {
      // One that is hidden does not have it, whatever it says.
      container_focused_ = focused && host_visible_;
      Reconcile();
    }
  }
  void OnDrmContainerFullscreenChanged(bool fullscreen) override {
    if (HostIsCurrent()) {
      // One that is hidden does not hold tab fullscreen, whatever it says.
      container_fullscreen_ = fullscreen && host_visible_;
      Reconcile();
    }
  }
  // See "The Profile's cookies".
  void OnDrmCookiesChanged(std::string_view page_url,
                           DrmCookieList cookies) override {
    if (!ContainerHasPage() || !storage_.allow_cookie_writeback_to_profile ||
        !host_->ReportsCookies()) {
      return;
    }
    const DrmUrl url = machine_.current_url();
    if (client_->CanonicalizeDrmUrl(page_url) != url ||
        !AreWellFormedDrmCookies(cookies)) {
      return;
    }
    const DrmCookieList had = FilterForProfile(known_cookies_, url);
    for (DrmCookieRecord& cookie : cookies) {
      for (const DrmCookieRecord& known : had) {
        if (IsSameDrmCookie(cookie, known)) {
          cookie.secure = known.secure;
          cookie.http_only = known.http_only;
          cookie.same_site = known.same_site;
        }
      }
    }
    DrmCookieList has = FilterForProfile(std::move(cookies), url);
    const bool emptied = has.empty() && !had.empty();
    if (emptied && std::exchange(emptied_at_, url) != url) {
      return;  // Said once; see "The Profile's cookies".
    }
    if (!emptied) {
      emptied_at_ = DrmUrl{};
    }
    if (has == had) {
      return;
    }
    // One whose value changed is gone and then set: the later word stays.
    for (const DrmCookieRecord& cookie : had) {
      if (std::find(has.begin(), has.end(), cookie) == has.end()) {
        Owe(&DrmCookieChanges::gone, cookie);
      }
    }
    for (const DrmCookieRecord& cookie : has) {
      if (std::find(had.begin(), had.end(), cookie) == had.end()) {
        Owe(&DrmCookieChanges::set, cookie);
      }
    }
    std::erase_if(known_cookies_, [&had](const DrmCookieRecord& cookie) {
      return std::find(had.begin(), had.end(), cookie) != had.end();
    });
    known_cookies_.insert(known_cookies_.end(), has.begin(), has.end());
    write_url_ = url;
    Reconcile();
  }

 private:
  // The container the tab should have.
  struct Wanted {
    bool host = false;
    uint64_t generation = 0;
    DrmContainerBackend backend = DrmContainerBackend::kChromiumNative;
    DrmUrl url;
  };
  // Something asked of the container the tab has, to be done once.
  enum class OnceKind {
    kNavigate, kBack, kForward, kReload, kHardReload, kStop
  };
  struct Once {
    OnceKind kind = OnceKind::kStop;
    std::string url = {};
  };
  // How far the host the tab has was taken.
  struct DrmCookieChanges {
    DrmCookieList set;
    DrmCookieList gone;
  };
  // The latest that is owed about one cookie is all that is owed about it.
  void Owe(DrmCookieList DrmCookieChanges::* to,
           const DrmCookieRecord& cookie) {
    const auto same = [&cookie](const DrmCookieRecord& other) {
      return IsSameDrmCookie(cookie, other);
    };
    std::erase_if(owed_.set, same);
    std::erase_if(owed_.gone, same);
    (owed_.*to).push_back(cookie);
  }

  enum class HostStage {
    kCreated, kDeadlineSet, kReadingCookies, kReadyToAttach, kAttached
  };

  // `host_` is the one the tab should have.
  bool HostIsCurrent() const {
    return host_ && !closed_ && want_.host &&
           host_generation_ == want_.generation;
  }
  bool ContainerHasPage() const {
    return HostIsCurrent() && machine_.state() == DrmTabState::kSystemContainer;
  }

  // True: it is the container's to do, and it will be done. `heading`: the
  // address it sends the container to, if it does.
  bool Ask(Once once, DrmUrl heading = {}) {
    if (!ContainerHasPage()) {
      return false;
    }
    heading_ = std::move(heading);
    asked_.push_back(std::move(once));
    Reconcile();
    return true;
  }

  // Of `cookies`, those that may cross between the Profile and the
  // container for `url`, as a set: a store may list them in any order, or
  // twice.
  DrmCookieList FilterForProfile(DrmCookieList cookies,
                                 const DrmUrl& url) const {
    DrmCookieSyncContext context;
    context.source_is_otr = context.target_is_otr = is_otr_;
    context.source_profile_id = profile_id_;
    context.target_profile_id = storage_.profile_storage_id;
    context.now_unix_sec = client_->NowUnixSec();
    DrmCookieList kept;
    for (DrmCookieRecord& cookie : cookies) {
      if (ShouldSyncCookieForTarget(cookie, url, context)) {
        kept.push_back(std::move(cookie));
      }
    }
    const auto key = [](const DrmCookieRecord& c) {
      return std::tie(c.domain, c.path, c.name, c.value, c.secure,
                      c.http_only, c.same_site, c.expires_unix_sec,
                      c.host_only, c.partition_site,
                      c.partition_cross_site_ancestor);
    };
    std::sort(kept.begin(), kept.end(),
              [&key](const DrmCookieRecord& a, const DrmCookieRecord& b) {
                return key(a) < key(b);
              });
    kept.erase(std::unique(kept.begin(), kept.end()), kept.end());
    return kept;
  }

  enum class AutoSwitchPrefOp { kNone, kSetTrue, kSetFalse };

  static void AppendUnique(std::vector<std::string>& list,
                           const std::string& value) {
    if (std::find(list.begin(), list.end(), value) == list.end()) {
      list.push_back(value);
    }
  }
  static bool EraseValue(std::vector<std::string>& list,
                         const std::string& value) {
    return std::erase(list, value) > 0;
  }
  static void ApplyOtrListOverlay(
      std::vector<std::string>& target,
      const std::vector<std::string>& added,
      const std::vector<std::string>& suppressed) {
    std::erase_if(target, [&suppressed](const std::string& d) {
      return std::find(suppressed.begin(), suppressed.end(), d) !=
             suppressed.end();
    });
    for (const std::string& d : added) {
      AppendUnique(target, d);
    }
  }
  static void RemoveMatchingDomains(
      std::vector<std::string>& active_list,
      std::string_view host,
      std::vector<std::string>* otr_suppressed,
      std::vector<std::string>* save_remove_list,
      std::vector<std::string>* companion_add_list) {
    std::vector<std::string> matched;
    for (const std::string& d : active_list) {
      if (DrmHostMatchesDomain(host, d)) {
        AppendUnique(matched, d);
      }
    }
    if (companion_add_list) {
      for (const std::string& d : *companion_add_list) {
        if (DrmHostMatchesDomain(host, d)) {
          AppendUnique(matched, d);
        }
      }
    }
    for (const std::string& d : matched) {
      EraseValue(active_list, d);
      if (companion_add_list) {
        EraseValue(*companion_add_list, d);
      }
      if (otr_suppressed) {
        AppendUnique(*otr_suppressed, d);
      }
      if (save_remove_list) {
        AppendUnique(*save_remove_list, d);
      }
    }
  }

  void SyncDisplayMetadata() {
    display_.can_reenter = machine_.CanReenter(config_);
    display_.remembered = DrmRememberedState(machine_.current_url(), config_);
  }

  void Apply(const DrmTabAction& action) {
    Take(action);
    SyncDisplayMetadata();
    Reconcile();
  }

  // What the state machine decided becomes what the tab should be. Nothing
  // is called from here.
  void Take(const DrmTabAction& action) {
    if (action.persist_auto_switch_eme) {
      config_.auto_switch_on_demand_eme = true;
      if (is_otr_) {
        otr_auto_switch_override_ = true;
      } else {
        save_auto_switch_op_ = AutoSwitchPrefOp::kSetTrue;
      }
    }
    if (!action.add_to_on_demand_allowlist_domain.empty()) {
      const std::string& d = action.add_to_on_demand_allowlist_domain;
      AppendUnique(config_.user_on_demand_allowlist, d);
      const bool had_denied = EraseValue(config_.user_denylist, d);
      if (is_otr_) {
        AppendUnique(otr_on_demand_allowlist_, d);
        EraseValue(otr_suppressed_on_demand_allowlist_, d);
        EraseValue(otr_denylist_, d);
        if (had_denied) AppendUnique(otr_suppressed_denylist_, d);
      } else {
        AppendUnique(save_on_demand_allowlist_, d);
        EraseValue(remove_on_demand_allowlist_, d);
        EraseValue(save_denylist_, d);
        if (had_denied) AppendUnique(remove_denylist_, d);
      }
    }
    if (!action.add_to_denylist_domain.empty()) {
      const std::string& d = action.add_to_denylist_domain;
      AppendUnique(config_.user_denylist, d);
      const bool had_allowed = EraseValue(config_.user_on_demand_allowlist, d);
      if (is_otr_) {
        AppendUnique(otr_denylist_, d);
        EraseValue(otr_suppressed_denylist_, d);
        EraseValue(otr_on_demand_allowlist_, d);
        if (had_allowed) AppendUnique(otr_suppressed_on_demand_allowlist_, d);
      } else {
        AppendUnique(save_denylist_, d);
        EraseValue(remove_denylist_, d);
        EraseValue(save_on_demand_allowlist_, d);
        if (had_allowed) AppendUnique(remove_on_demand_allowlist_, d);
      }
    }
    switch (action.kind) {
      case DrmTabActionKind::kNone:
        return;
      case DrmTabActionKind::kShowPrompt:
        prompt_ = DrmPromptRequest{action.prompt_id, action.backend,
                                   action.target_url};
        return;
      case DrmTabActionKind::kHidePrompt:
        prompt_ = DrmPromptRequest{};
        if (action.fallback_reason != DrmFallbackReason::kNone) {
          display_.last_fallback_reason = action.fallback_reason;
        }
        return;
      case DrmTabActionKind::kActivateContainer:
        ForgetContainer();
        prompt_ = DrmPromptRequest{};
        // Not under a container, and parking stops one that was sent.
        load_owed_ = leaving_load_sent_ = false;
        activation_failure_.clear();
        want_ = Wanted{true, action.generation, action.backend,
                       action.target_url};
        // Nothing an earlier container reported carries over; until this
        // one reports its own page, the tab is at the address it was sent
        // to.
        display_ = DrmTabDisplayState{};
        display_.activating = true;
        display_.backend = action.backend;
        display_.navigation.url = action.target_url.spec;
        return;
      case DrmTabActionKind::kLeaveContainer:
        // Chromium's page is where it was parked. If the tab is somewhere
        // else, now or since an earlier leaving, that page is owed the
        // tab's address: where it was heading, if it was (the state machine
        // then asks for a load, as it does whenever the tab leaves a
        // container that had its page other than by Chromium's own commit).
        chromium_behind_ = chromium_behind_ || action.load_in_chromium ||
                           container_moved_;
        load_owed_ = chromium_behind_;
        owed_url_ = heading_.spec.empty() ? action.target_url : heading_;
        ForgetContainer();
        want_ = Wanted{};
        display_ = DrmTabDisplayState{};
        display_.last_fallback_reason = action.fallback_reason;
        return;
    }
  }

  // What was for the container the tab had goes with it.
  void ForgetContainer() {
    asked_.clear();
    heading_ = DrmUrl{};
    focus_owed_ = false;
    container_focused_ = false;
    container_fullscreen_ = false;
  }

  // Reached from inside a call the controller is making, it is the browser
  // doing what it was asked (loading the address), not the user.
  void UserActed() {
    if (!reconciling_) {
      leaving_load_sent_ = false;
    }
  }

  // See "How it acts". The only place the controller calls out from.
  void Reconcile() {
    if (reconciling_) {
      return;  // The loop that is running sees whatever changed.
    }
    reconciling_ = true;
    const std::shared_ptr<bool> alive = alive_;
    for (int steps = 0;
         *alive && steps < kDrmReconcileMaxSteps && Step(); ++steps) {
    }
    if (*alive) {
      reconciling_ = false;
    }
  }

  // Makes the call for the first difference there is and returns true, or
  // returns false when there is none. What the call puts right is recorded
  // before it is made, what is passed to it is a copy, and nothing of the
  // controller is touched after it (the two calls that answer check `alive_`
  // first).
  bool Step() {
    // Also for a closed tab: they are the user's, not the tab's.
    if (SaveAChoice() || WriteCookies()) {
      return true;
    }
    if (host_ && !HostIsCurrent()) {
      Destroy(client_, std::move(host_));
      return true;
    }
    if (closed_) {
      return false;  // Nothing of the tab is left to put right.
    }
    if (prompt_shown_ != prompt_.prompt_id) {
      prompt_shown_ = prompt_.prompt_id;
      if (prompt_shown_ != 0) {
        const DrmPromptRequest request = prompt_;
        client_->ShowDrmPrompt(request);
      } else {
        client_->HideDrmPrompt();
      }
      return true;
    }
    if (want_.host && !host_) {
      return CreateHost();
    }
    // Chromium's page stays in view until the container has its own, but it
    // must not play or move on meanwhile.
    if (parked_ != want_.host) {
      parked_ = want_.host;
      client_->SetChromiumPageParked(parked_);
      return true;
    }
    if (load_owed_) {
      load_owed_ = false;
      if (!client_->IsChromiumPageNavigating()) {
        const DrmUrl url = owed_url_;
        leaving_load_sent_ = true;
        client_->LoadUrlInChromium(url);
      }
      return true;
    }
    if (host_ && stage_ == HostStage::kCreated) {
      stage_ = HostStage::kDeadlineSet;
      client_->ScheduleDrmActivationTimeout(host_generation_);
      return true;
    }
    if (display_told_ != display_) {
      display_told_ = display_;
      client_->OnDrmDisplayStateChanged();
      return true;
    }
    if (focus_told_ != container_focused_) {
      focus_told_ = container_focused_;
      client_->OnDrmContainerFocusChanged(focus_told_);
      return true;
    }
    if (fullscreen_told_ != container_fullscreen_) {
      fullscreen_told_ = container_fullscreen_;
      client_->OnDrmContainerFullscreenChanged(fullscreen_told_);
      return true;
    }
    if (!shortcuts_.empty()) {
      const DrmHostShortcut shortcut = shortcuts_.front();
      shortcuts_.erase(shortcuts_.begin());
      client_->RunDrmHostShortcut(shortcut);
      return true;
    }
    if (host_ && stage_ == HostStage::kDeadlineSet) {
      if (storage_.allow_cookie_sync_from_profile &&
          host_->ReportsCookies()) {
        stage_ = HostStage::kReadingCookies;
        ReadCookies();
      } else {
        stage_ = HostStage::kReadyToAttach;
      }
      return true;
    }
    if (host_ && stage_ == HostStage::kReadyToAttach) {
      return AttachHost();
    }
    if (host_ && stage_ == HostStage::kAttached) {
      // Before it shows: silent if the tab is, where the page area is now,
      // at the tab's zoom.
      if (host_muted_ != muted_) {
        host_muted_ = muted_;
        host_->SetMuted(host_muted_);
        return true;
      }
      if (bounds_stale_) {
        bounds_stale_ = false;
        const DrmContainerBounds bounds = client_->GetDrmContainerBounds();
        if (host_bounds_ != bounds) {
          host_bounds_ = bounds;
          host_->SetBounds(bounds);
        }
        return true;
      }
      if (host_zoom_ != zoom_) {
        host_zoom_ = zoom_;
        host_->SetZoomFactor(host_zoom_);
        return true;
      }
      // Shown once it has a page, in a tab that is shown.
      const bool visible = shown_ && ContainerHasPage();
      if (host_visible_ != visible) {
        host_visible_ = visible;
        container_focused_ = container_focused_ && visible;
        container_fullscreen_ = container_fullscreen_ && visible;
        host_->SetVisible(visible);
        return true;
      }
      // Owed only to a container that shows: see where it is set.
      if (focus_owed_) {
        focus_owed_ = false;
        host_->Focus();
        return true;
      }
      if (!asked_.empty()) {
        const Once once = std::move(asked_.front());
        asked_.erase(asked_.begin());
        Do(once);
        return true;
      }
    }
    return false;
  }

  // Asks the browser to save one choice that is not saved yet, if there is
  // one.
  bool SaveAChoice() {
    if (save_auto_switch_op_ == AutoSwitchPrefOp::kSetTrue) {
      save_auto_switch_op_ = AutoSwitchPrefOp::kNone;
      client_->PersistDrmAutoSwitchOnEme();
      return true;
    }
    if (save_auto_switch_op_ == AutoSwitchPrefOp::kSetFalse) {
      save_auto_switch_op_ = AutoSwitchPrefOp::kNone;
      client_->ClearDrmAutoSwitchOnEme();
      return true;
    }
    if (!save_denylist_.empty()) {
      const std::string domain = std::move(save_denylist_.back());
      save_denylist_.pop_back();
      client_->PersistDrmDenylistDomain(domain);
      return true;
    }
    if (!remove_denylist_.empty()) {
      const std::string domain = std::move(remove_denylist_.back());
      remove_denylist_.pop_back();
      client_->RemoveDrmDenylistDomain(domain);
      return true;
    }
    if (!save_on_demand_allowlist_.empty()) {
      const std::string domain = std::move(save_on_demand_allowlist_.back());
      save_on_demand_allowlist_.pop_back();
      client_->PersistDrmOnDemandAllowlistDomain(domain);
      return true;
    }
    if (!remove_on_demand_allowlist_.empty()) {
      const std::string domain = std::move(remove_on_demand_allowlist_.back());
      remove_on_demand_allowlist_.pop_back();
      client_->RemoveDrmOnDemandAllowlistDomain(domain);
      return true;
    }
    return false;
  }

  // Gives the Profile what a container's reports changed and it was not
  // yet given, if there is any.
  bool WriteCookies() {
    if (owed_.set.empty() && owed_.gone.empty()) {
      return false;
    }
    const DrmUrl url = write_url_;
    const DrmCookieChanges changes = std::exchange(owed_, {});
    client_->WriteProfileCookies(url, changes.set, changes.gone);
    return true;
  }

  void Do(const Once& once) {
    switch (once.kind) {
      case OnceKind::kNavigate: host_->Navigate(once.url); return;
      case OnceKind::kBack: host_->GoBack(); return;
      case OnceKind::kForward: host_->GoForward(); return;
      case OnceKind::kReload: host_->Reload(false); return;
      case OnceKind::kHardReload: host_->Reload(true); return;
      case OnceKind::kStop: host_->Stop(); return;
    }
  }

  bool CreateHost() {
    const std::shared_ptr<bool> alive = alive_;
    const uint64_t generation = want_.generation;
    std::unique_ptr<DrmContainerHost> host =
        client_->CreateDrmContainerHost(want_.backend);
    if (!*alive) {
      return false;
    }
    if (!host) {
      // Ignored by the state machine if the tab has moved on meanwhile.
      Take(machine_.OnContainerActivationFailed(generation));
      return true;
    }
    // If the tab has moved on meanwhile, the next look destroys this host as
    // it would any other that is not the one the tab should have.
    host_ = std::move(host);
    host_generation_ = generation;
    stage_ = HostStage::kCreated;
    return true;
  }

  // The answer is for the host it was asked for and counts once: later,
  // twice, or for a host the tab no longer has, it is dropped.
  void ReadCookies() {
    const DrmUrl url = want_.url;
    client_->ReadProfileCookies(
        url, [this, alive = alive_, generation = host_generation_](
                 DrmCookieList cookies) {
          if (!*alive || !HostIsCurrent() || host_generation_ != generation ||
              stage_ != HostStage::kReadingCookies) {
            return;
          }
          stage_ = HostStage::kReadyToAttach;
          initial_cookies_ = FilterForProfile(std::move(cookies), want_.url);
          Reconcile();
        });
  }

  // Once per host. It is attached hidden and loads its first page hidden.
  bool AttachHost() {
    stage_ = HostStage::kAttached;
    DrmContainerCreateParams params;
    params.backend = want_.backend;
    params.storage = storage_;
    params.generation = host_generation_;
    params.initial_url = want_.url.spec;
    if (!host_->ReportsCookies()) {
      // Its store is its own: nothing of the Profile's goes in or comes out.
      params.storage.allow_cookie_sync_from_profile =
          params.storage.allow_cookie_writeback_to_profile = false;
    }
    known_cookies_ = params.initial_cookies =
        std::exchange(initial_cookies_, {});
    emptied_at_ = DrmUrl{};
    params.user_agent = client_->GetDrmUserAgent(params.backend);
    bounds_stale_ = false;
    host_bounds_ = params.bounds = client_->GetDrmContainerBounds();
    host_muted_ = params.initially_muted = muted_;
    host_zoom_ = 1.0;  // A host starts unzoomed; the contract has no other.
    host_visible_ = params.initially_visible = false;
    void* parent = client_->GetDrmNativeParentView();
    const std::shared_ptr<bool> alive = alive_;
    const bool attached = parent && host_->Attach(parent, params, this);
    if (!*alive) {
      return false;
    }
    if (!attached) {
      // Ignored by the state machine if the tab has moved on meanwhile.
      Take(machine_.OnContainerActivationFailed(params.generation));
    }
    return true;
  }

  // A host is never deleted inside one of its own calls, and may be the
  // last thing a controller that is being deleted hands over.
  static void Destroy(DrmTabControllerClient* client,
                      std::unique_ptr<DrmContainerHost> host) {
    host->DetachAndDestroy();
    client->DeleteDrmContainerHostSoon(std::move(host));
  }

  void ApplyOtrOverlays() {
    if (!is_otr_) {
      return;
    }
    if (otr_auto_switch_override_.has_value()) {
      config_.auto_switch_on_demand_eme = *otr_auto_switch_override_;
    }
    ApplyOtrListOverlay(config_.user_denylist, otr_denylist_,
                        otr_suppressed_denylist_);
    ApplyOtrListOverlay(config_.user_on_demand_allowlist,
                        otr_on_demand_allowlist_,
                        otr_suppressed_on_demand_allowlist_);
  }

  // See `DrmTabControllerClient` for who keeps it alive.
  RAW_PTR_EXCLUSION DrmTabControllerClient* const client_;
  DrmTabStateMachine machine_;
  const bool is_otr_;
  const std::string profile_id_;
  const DrmStoragePolicy storage_;
  DrmRoutingConfig base_config_;
  DrmRoutingConfig config_;

  // --- What the tab should be ---------------------------------------------
  Wanted want_;
  DrmPromptRequest prompt_;  // `prompt_id` 0: none.
  DrmTabDisplayState display_;
  bool shown_;
  bool closed_ = false;
  bool muted_ = false;
  double zoom_ = 1.0;
  // The page area may not be where the container was last put.
  bool bounds_stale_ = false;
  // The container the tab has is not at the address it was started at.
  bool container_moved_ = false;
  // The address Chromium's page last committed.
  DrmUrl chromium_at_;
  // Chromium's page has not committed since the tab left a container for
  // somewhere else, and `owed_url_` is still to be loaded in it.
  bool chromium_behind_ = false;
  bool load_owed_ = false;
  DrmUrl owed_url_;
  // `LoadUrlInChromium` was called and nothing the browser or the user
  // started has committed since.
  bool leaving_load_sent_ = false;
  // For the container the tab has: what it was asked to do and has not yet
  // done, the address it was last sent to and has not reported a page since
  // (empty: none), whether it is owed the keyboard, whether it has it.
  std::vector<Once> asked_;
  DrmUrl heading_;
  bool focus_owed_ = false;
  bool container_focused_ = false;
  bool container_fullscreen_ = false;
  // What the user chose on a prompt and the browser was not yet asked to
  // save.
  AutoSwitchPrefOp save_auto_switch_op_ = AutoSwitchPrefOp::kNone;
  std::vector<std::string> save_denylist_;
  std::vector<std::string> remove_denylist_;
  std::vector<std::string> save_on_demand_allowlist_;
  std::vector<std::string> remove_on_demand_allowlist_;
  // An incognito tab's, kept here for as long as the tab.
  std::optional<bool> otr_auto_switch_override_;
  std::vector<std::string> otr_denylist_;
  std::vector<std::string> otr_suppressed_denylist_;
  std::vector<std::string> otr_on_demand_allowlist_;
  std::vector<std::string> otr_suppressed_on_demand_allowlist_;
  // What containers' reports changed and the Profile was not yet given.
  DrmUrl write_url_;
  DrmCookieChanges owed_;
  // Browser shortcuts a container reported, for the browser to run.
  std::vector<DrmHostShortcut> shortcuts_;

  // --- What the browser and the container were last told -------------------
  std::unique_ptr<DrmContainerHost> host_;
  uint64_t host_generation_ = 0;
  HostStage stage_ = HostStage::kCreated;
  // What the host that is waiting to be attached starts with.
  DrmCookieList initial_cookies_;
  std::string activation_failure_;
  // What the store of the container the tab has was last known to hold:
  // what it started with, and what it reported since.
  DrmCookieList known_cookies_;
  // The page whose last report had no cookie where some were known.
  DrmUrl emptied_at_;
  bool host_visible_ = false;
  bool host_muted_ = false;
  double host_zoom_ = 1.0;
  DrmContainerBounds host_bounds_;
  bool parked_ = false;
  uint64_t prompt_shown_ = 0;
  bool focus_told_ = false;
  bool fullscreen_told_ = false;
  DrmTabDisplayState display_told_;

  bool reconciling_ = false;
  // Outlives the controller in a `Reconcile` that it was deleted from.
  std::shared_ptr<bool> alive_;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DRM_TAB_CONTROLLER_H_
