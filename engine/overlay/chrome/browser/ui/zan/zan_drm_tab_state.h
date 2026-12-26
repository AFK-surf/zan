#ifndef CHROME_BROWSER_UI_ZAN_ZAN_DRM_TAB_STATE_H_
#define CHROME_BROWSER_UI_ZAN_ZAN_DRM_TAB_STATE_H_

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <utility>

#include "chrome/browser/ui/zan/zan_drm_tab_policy.h"

namespace zan {

// One tab's Mixed DRM Tab state machine (docs/mixed-drm-tab.md). It only
// decides: every method returns the one action its caller must carry out, and
// none of them waits for anything. In particular a tab is back in `kChromium`
// the moment the machine says so, whatever the container does or fails to do
// afterwards.
//
// Three numbers keep late answers from acting on a newer situation:
//   - `generation`: one per container instance. A new activation, and every
//     way of leaving the container, takes a new one; an activation result or
//     a crash carrying an older one is ignored.
//   - `prompt_id`: one per prompt shown, never reused in the tab.
//   - `navigation_serial`: one per navigation Chromium's page commits. An EME
//     failure names the document it came from by it.

enum class DrmTabState {
  kChromium,
  kPromptPending,
  kActivating,
  kSystemContainer,
};

// Everyday-path zero-intrusion invariant: outside these two states nothing of
// the system engine exists for the tab, and no MultiContentsView, clipping,
// split, focus, or shortcut path may ask about it.
inline constexpr bool ShouldInterceptHotPathForDrmTab(DrmTabState state) {
  return state == DrmTabState::kActivating ||
         state == DrmTabState::kSystemContainer;
}

// The brake. A site can send its container away and be brought back with no
// end: a container that is not signed in is sent to a sign-in page on
// another host, Chromium, which is signed in, is sent straight back, and the
// site routes again. So the container a tab has for one site or film may
// leave it by its own page's navigation, and the tab come back to it with
// nobody asking, this many times in a row. The time that reaches it takes
// the tab off that site or film like any other way of being taken off
// (invariant 4): Chromium keeps it until the user asks for the container.
//
// Somebody asking starts the count again. The browser navigating Chromium's
// page (`DrmNavigationSource::kBrowser`) starts every site's and film's.
// Accepting the prompt, or asking for the container, starts that film's or
// site's. What nobody asked for starts none: the load the tab asked for on
// leaving a container (`kLeavingLoad`), and what a page commits by itself
// (`kPage`).
inline constexpr int kDrmContainerLeftByItselfLimit = 3;

enum class DrmPromptChoice {
  kThisFilmOnly,
  kAlwaysForSite,
  kAutoSwitchProtectedFilms,
  kDismissForSession,
  kNeverForDomain,
};

enum class DrmFallbackReason {
  kNone,
  kUserRequested,
  kNavigatedAway,
  // Navigated away by the container's own page once too often; see
  // `kDrmContainerLeftByItselfLimit`.
  kContainerKeptLeaving,
  kContainerCrashed,
  kActivationFailed,
  kPolicyDisabled,
  kPlatformUnsupported,
  kTabClosed,
  kPromptDismissed,
};

enum class DrmTabActionKind {
  kNone,
  kShowPrompt,
  kHidePrompt,
  // Destroy any container the tab still has, then create one for
  // `generation` at `target_url`. A prompt on screen goes away.
  kActivateContainer,
  // Destroy the tab's container; the tab is in Chromium again.
  kLeaveContainer,
};

struct DrmTabAction {
  DrmTabActionKind kind = DrmTabActionKind::kNone;
  DrmContainerBackend backend = DrmContainerBackend::kChromiumNative;
  uint64_t generation = 0;
  uint64_t prompt_id = 0;
  DrmUrl target_url;
  // kActivateContainer: what the container is for. kShowPrompt: what it
  // would be for.
  DrmRoute scope;
  DrmFallbackReason fallback_reason = DrmFallbackReason::kNone;
  // kLeaveContainer: Chromium's own page is somewhere else than the tab now
  // is (the container moved on) and must be loaded at `target_url`. False
  // when Chromium is already there, on its way there, or the tab is closing.
  bool load_in_chromium = false;
  bool persist_auto_switch_eme = false;
  // The list entry the tab was asked about ("youtube.com", which is each of
  // its hosts), not the host it was on (or the exact canonical host for an
  // unlisted HTTPS site). The caller puts it on the denylist or on-demand
  // allowlist it holds in memory before returning to the event loop
  // (persisting may follow later).
  std::string add_to_denylist_domain;
  std::string add_to_on_demand_allowlist_domain;
};

// Who navigated Chromium's page. While a container shows, that page is parked
// underneath and takes no input, so what it commits by itself (a script, a
// refresh) is not the tab moving; the browser navigating the tab is.
// `kLeavingLoad` is the browser's navigation too, and moves the tab like
// one, but nobody asked for it: it is the load of `target_url` that an
// action with `load_in_chromium` asked for, wherever redirects take it. Only
// that navigation is it; one that overtook it, or came in its place when it
// was never sent, is `kBrowser`. The browser's wiring is not asked which
// of the two a navigation is, only whether it is `kPage`: the tab's
// controller knows whether it sent that load and whether the user has
// acted since, and tells the machine. Asking for a container drops a load
// that was sent, so `kLeavingLoad` does not arrive while a container
// shows; what the machine does with one that did is not specified.
enum class DrmNavigationSource { kBrowser, kPage, kLeavingLoad };

class DrmTabStateMachine {
 public:
  DrmTabStateMachine(DrmPlatform platform, bool system_drm_available)
      : platform_(platform), system_drm_available_(system_drm_available) {}

  DrmTabState state() const { return state_; }
  uint64_t prompt_id() const { return prompt_id_; }
  DrmContainerBackend active_backend() const { return active_backend_; }
  uint64_t generation() const { return generation_; }
  uint64_t navigation_serial() const { return navigation_serial_; }
  // Where the tab is: the page the user sees, in whichever engine shows it.
  const DrmUrl& current_url() const { return current_url_; }
  const DrmRoute& active_scope() const { return active_scope_; }
  DrmFallbackReason last_fallback_reason() const {
    return last_fallback_reason_;
  }

  // Whether a navigation of the tab to `url` belongs in the container it has
  // (the caller then sends it there, not to Chromium's page): only when `url`
  // routes to exactly what the container holds, the same site or film.
  bool StaysInContainer(const DrmUrl& url,
                        const DrmRoutingConfig& config) const {
    return static_cast<bool>(Admit(Cause::kStay, url, config));
  }

  // Whether the user can re-enter the system container on the current page
  // right now (e.g. after switching back, dismissing a prompt, a container
  // failure/crash, or forgetting "never" on a page where EME already failed).
  // Always false on an untouched Chromium page (including normal YouTube videos
  // with no EME failure) so everyday browsing shows zero badge and makes zero
  // display-change callbacks.
  bool CanReenter(const DrmRoutingConfig& config) const {
    if (state_ != DrmTabState::kChromium) {
      return false;
    }
    const DrmRoute route = Admit(Cause::kUserRequested, current_url_, config);
    if (!route) {
      return false;
    }
    const DrmRoute acct = AccountingRoute(current_url_, route, config);
    return taken_off_.count(acct) > 0 ||
           eme_eligible_scopes_.count(acct) > 0 ||
           reenter_eligible_scopes_.count(acct) > 0;
  }

  // Clears `taken_off_` for the route matching `current_url_` (called when the
  // user explicitly forgets a "never" choice so the site can prompt/re-enter).
  // For dedicated whole-site routes that were previously blocked via prefs
  // (never entered `taken_off_`), marks the route re-enterable so the user can
  // immediately switch into System Playback without reloading.
  void ClearTakenOffForCurrentUrl(const DrmRoutingConfig& config) {
    if (const DrmRoute route = RouteDrmUrl(current_url_, config)) {
      taken_off_.erase(route);
      left_by_itself_.erase(route);
      if (route.kind == DrmRoute::Kind::kWholeSite) {
        reenter_eligible_scopes_.insert(route);
      }
    }
    if (const DrmRoute unlisted = RouteUnlistedDrmEmeUrl(current_url_, config)) {
      const DrmRoute acct = AccountingRoute(current_url_, unlisted, config);
      taken_off_.erase(acct);
      left_by_itself_.erase(acct);
    }
  }

  // Chromium's own page committed a main-frame navigation (same-document
  // ones included).
  DrmTabAction OnChromiumNavigationCommitted(const DrmUrl& url,
                                             DrmNavigationSource source,
                                             const DrmRoutingConfig& config) {
    eme_serial_ = ++navigation_serial_;
    // See `kDrmContainerLeftByItselfLimit`.
    if (source == DrmNavigationSource::kBrowser) {
      left_by_itself_.clear();
    }
    const DrmRoute stay = Admit(Cause::kStay, url, config);
    // Under a container that has its page, nothing the parked page commits by
    // itself moves the tab. What the browser moved it to does, also inside
    // what the container holds (Chromium's page went back or forward): the
    // tab is at that page, with a container started for it, as below.
    if (state_ == DrmTabState::kSystemContainer &&
        source == DrmNavigationSource::kPage) {
      return DrmTabAction{};
    }
    if (stay && url == current_url_) {
      return DrmTabAction{};  // The address being activated, again.
    }
    const bool had_container = HasContainer();
    const bool had_prompt = state_ == DrmTabState::kPromptPending;
    // A prompt was asked about one host: it survives only there, and for a
    // whole site only at the very address it was asked at.
    const bool keeps_prompt =
        had_prompt && url.host == current_url_.host &&
        (prompt_scope_.kind == DrmRoute::Kind::kFilm || url == current_url_) &&
        Admit(Cause::kPromptAccepted, url, config);
    current_url_ = url;
    if (keeps_prompt) {
      return DrmTabAction{};
    }
    // Still activating, the tab moved inside its scope: start over there.
    if (stay) {
      return BeginActivation(stay, config);
    }
    // A container the tab had goes; the new site gets its own if it routes.
    if (const DrmRoute site = Admit(Cause::kSiteCommitted, url, config)) {
      return BeginActivation(site, config);
    }
    if (had_container) {
      return Leave(DrmFallbackReason::kNavigatedAway, false);
    }
    return had_prompt ? HidePrompt() : DrmTabAction{};
  }

  // The page inside the container of `generation` committed a navigation.
  // Outside what the container holds, the tab goes back to Chromium, which
  // loads the address and is then asked like any other page.
  DrmTabAction OnContainerNavigationCommitted(uint64_t generation,
                                              const DrmUrl& url,
                                              const DrmRoutingConfig& config) {
    if (!HasContainer() || generation != generation_) {
      return DrmTabAction{};
    }
    const bool stays = StaysInContainer(url, config);
    current_url_ = url;
    if (stays) {
      active_accounting_key_ = AccountingRoute(url, active_scope_, config);
      return DrmTabAction{};
    }
    if (++left_by_itself_[active_accounting_key_] <
        kDrmContainerLeftByItselfLimit) {
      return Leave(DrmFallbackReason::kNavigatedAway, true);
    }
    taken_off_.insert(active_accounting_key_);
    return Leave(DrmFallbackReason::kContainerKeptLeaving, true);
  }

  // Protected playback failed in the document Chromium committed as
  // `navigation_serial`. A failure from any other document is dropped: one
  // the tab has left, and also one whose page a container has since replaced.
  DrmTabAction OnEmePlaybackFailure(uint64_t navigation_serial,
                                    const DrmRoutingConfig& config) {
    if (state_ != DrmTabState::kChromium) {
      return DrmTabAction{};
    }
    if (navigation_serial != 0 && navigation_serial == eme_serial_ &&
        current_url_.is_https() && IsCanonicalDrmDomain(current_url_.host)) {
      if (const DrmRoute route = RouteDrmUrl(current_url_, config)) {
        eme_eligible_scopes_.insert(route);
      } else if (std::string unlisted_acct =
                     ComputeUnlistedDrmAccountingScope(current_url_);
                 !unlisted_acct.empty()) {
        eme_eligible_scopes_.insert(
            DrmRoute{DrmRoute::Kind::kFilm, std::move(unlisted_acct)});
      }
    }
    const DrmRoute scope =
        Admit(Cause::kEmeFailed, current_url_, config, navigation_serial);
    if (!scope) {
      return DrmTabAction{};
    }
    if (config.auto_switch_on_demand_eme ||
        DrmMatchingDomain(current_url_.host, config.user_on_demand_allowlist)) {
      return BeginActivation(scope, config);
    }
    state_ = DrmTabState::kPromptPending;
    prompt_id_ = ++last_prompt_id_;
    prompt_scope_ = scope;
    prompt_accounting_key_ = AccountingRoute(current_url_, scope, config);
    DrmTabAction action = Simple(DrmTabActionKind::kShowPrompt);
    action.backend = Backend(config);
    action.prompt_id = prompt_id_;
    action.target_url = current_url_;
    action.scope = scope;
    return action;
  }

  DrmTabAction OnPromptDecision(DrmPromptChoice choice,
                                uint64_t prompt_id,
                                const DrmRoutingConfig& config) {
    if (state_ != DrmTabState::kPromptPending || prompt_id != prompt_id_) {
      return DrmTabAction{};
    }
    const DrmRoute asked_acct = prompt_accounting_key_;
    const DrmRoute scope = Admit(Cause::kPromptAccepted, current_url_, config);
    DrmTabAction action = HidePrompt();
    switch (choice) {
      case DrmPromptChoice::kThisFilmOnly:
      case DrmPromptChoice::kAlwaysForSite:
      case DrmPromptChoice::kAutoSwitchProtectedFilms:
        if (!scope) {
          return action;
        }
        left_by_itself_.erase(AccountingRoute(current_url_, scope, config));
        action = BeginActivation(scope, config);
        action.persist_auto_switch_eme =
            choice == DrmPromptChoice::kAutoSwitchProtectedFilms;
        if (choice == DrmPromptChoice::kAlwaysForSite) {
          action.add_to_on_demand_allowlist_domain =
              DrmSiteDomainForUrl(current_url_, config);
        }
        return action;
      case DrmPromptChoice::kNeverForDomain:
        action.add_to_denylist_domain =
            DrmSiteDomainForUrl(current_url_, config);
        [[fallthrough]];
      case DrmPromptChoice::kDismissForSession:
        taken_off_.insert(asked_acct);
        last_fallback_reason_ = DrmFallbackReason::kPromptDismissed;
        action.fallback_reason = DrmFallbackReason::kPromptDismissed;
        return action;
    }
    return action;
  }

  // The container of `generation` has its first page. False: that container
  // is not the tab's any more and the caller destroys it.
  bool OnContainerActivated(uint64_t generation) {
    if (state_ != DrmTabState::kActivating || generation != generation_) {
      return false;
    }
    state_ = DrmTabState::kSystemContainer;
    return true;
  }

  // Also what the caller reports when an activation it started gives no
  // result in time.
  DrmTabAction OnContainerActivationFailed(uint64_t generation) {
    if (state_ != DrmTabState::kActivating || generation != generation_) {
      return DrmTabAction{};
    }
    return TakeOff(DrmFallbackReason::kActivationFailed);
  }

  DrmTabAction OnContainerCrashed(uint64_t generation) {
    if (!HasContainer() || generation != generation_) {
      return DrmTabAction{};
    }
    return TakeOff(DrmFallbackReason::kContainerCrashed);
  }

  DrmTabAction OnUserSwitchToChromium() {
    if (state_ == DrmTabState::kPromptPending) {
      taken_off_.insert(prompt_accounting_key_);
      return HidePrompt();
    }
    return HasContainer() ? TakeOff(DrmFallbackReason::kUserRequested)
                          : DrmTabAction{};
  }

  // The user asks for the container on the page the tab is on. This is the
  // only way back to a site or film the tab was taken off (`taken_off_`).
  DrmTabAction OnUserRequestContainer(const DrmRoutingConfig& config) {
    const DrmRoute scope = Admit(Cause::kUserRequested, current_url_, config);
    if (HasContainer() || !scope) {
      return DrmTabAction{};
    }
    const DrmRoute acct = AccountingRoute(current_url_, scope, config);
    taken_off_.erase(acct);
    left_by_itself_.erase(acct);
    return BeginActivation(scope, config);
  }

  // The tab is detaching from its top-level window (`kInsertedIntoOtherTabStrip`
  // / `kInsertedIntoSidePanel`). Tear down any active or activating container
  // so its native child view is never stranded under the old window, without
  // recording `taken_off_` or `left_by_itself_` so it can re-enter seamlessly.
  DrmTabAction OnTabDetachedFromWindow() {
    if (!HasContainer()) {
      return DrmTabAction{};
    }
    return Leave(DrmFallbackReason::kNone,
                 state_ == DrmTabState::kSystemContainer);
  }

  // Final: nothing reported afterwards moves the tab again.
  DrmTabAction OnTabClosed() {
    const bool had_container = HasContainer();
    closed_ = true;
    HidePrompt();
    return had_container ? Leave(DrmFallbackReason::kTabClosed, false)
                         : DrmTabAction{};
  }

  // The kill switch and every other settings change take effect at once: a
  // tab whose page the new settings no longer route is back in Chromium when
  // this returns.
  DrmTabAction OnPolicyConfigChanged(const DrmRoutingConfig& config) {
    const Cause cause = HasContainer() ? Cause::kStay : Cause::kPromptAccepted;
    return Admit(cause, current_url_, config)
               ? DrmTabAction{}
               : LeaveOrHidePrompt(DrmFallbackReason::kPolicyDisabled);
  }

  // The system engine went away (the WebView2 Runtime was removed).
  DrmTabAction OnRuntimeUnavailable() {
    system_drm_available_ = false;
    return LeaveOrHidePrompt(DrmFallbackReason::kPlatformUnsupported);
  }

 private:
  // Why the tab would enter the container, or stay in it.
  enum class Cause {
    kSiteCommitted,   // Chromium committed a page of a whole-site domain.
    kEmeFailed,       // Protected playback failed in Chromium's document.
    kPromptAccepted,  // The prompt on screen is, or would be, accepted.
    kStay,            // The container the tab has keeps the page.
    kUserRequested,   // The user asked for the container on this page.
  };

  bool HasContainer() const { return ShouldInterceptHotPathForDrmTab(state_); }

  DrmContainerBackend Backend(const DrmRoutingConfig& config) const {
    return config.enabled && !closed_
               ? SelectDrmBackend(platform_, system_drm_available_)
               : DrmContainerBackend::kChromiumNative;
  }

  // The one gate. Every way into the container, and every way of staying in
  // it, asks here and nowhere else what the tab may be in the container for
  // at `url`: a whole site, one film, or nothing. For every cause alike:
  //   1. the settings as they are now route `url` (the master switch, the
  //      denylist, a system engine to use, a film on an on-demand site);
  //   2. the tab has not been taken off that site or film (the user switched
  //      back or declined, a crash, a failed activation, a container that
  //      kept leaving). Keyed by the route:
  //      every host of the list entry, every address of the film. Only the
  //      user's explicit request puts it back;
  //   3. a playback failure comes from the document Chromium is showing.
  // Only then does what the cause itself needs count.
  DrmRoute AccountingRoute(const DrmUrl& url,
                           const DrmRoute& route,
                           const DrmRoutingConfig& config) const {
    if (RouteDrmUrl(url, config)) {
      return route;
    }
    std::string unlisted = ComputeUnlistedDrmAccountingScope(url);
    return unlisted.empty() ? route
                            : DrmRoute{DrmRoute::Kind::kFilm, std::move(unlisted)};
  }

  DrmRoute Admit(Cause cause,
                 const DrmUrl& url,
                 const DrmRoutingConfig& config,
                 uint64_t eme_serial = 0) const {
    DrmRoute route = RouteDrmUrl(url, config);
    DrmRoute acct = route;
    if (!route && cause != Cause::kSiteCommitted) {
      if (DrmRoute unlisted = RouteUnlistedDrmEmeUrl(url, config)) {
        const DrmRoute unlisted_acct = AccountingRoute(url, unlisted, config);
        if (cause == Cause::kEmeFailed ||
            eme_eligible_scopes_.count(unlisted_acct) > 0 ||
            (cause == Cause::kUserRequested &&
             taken_off_.count(unlisted_acct) > 0) ||
            (cause == Cause::kStay && unlisted == active_scope_) ||
            (cause == Cause::kPromptAccepted && unlisted == prompt_scope_ &&
             unlisted_acct == prompt_accounting_key_)) {
          route = std::move(unlisted);
          acct = unlisted_acct;
        }
      }
    }
    if (Backend(config) == DrmContainerBackend::kChromiumNative || !route ||
        (cause != Cause::kUserRequested && taken_off_.count(acct) > 0) ||
        (cause == Cause::kEmeFailed &&
         (eme_serial == 0 || eme_serial != eme_serial_))) {
      return {};
    }
    bool admitted = true;
    switch (cause) {
      case Cause::kSiteCommitted:
        admitted = route.kind == DrmRoute::Kind::kWholeSite &&
                   config.auto_switch_dedicated_domains;
        break;
      case Cause::kPromptAccepted:
        admitted = state_ == DrmTabState::kPromptPending &&
                   route == prompt_scope_ && acct == prompt_accounting_key_;
        break;
      case Cause::kStay:
        admitted = HasContainer() && Backend(config) == active_backend_ &&
                   route == active_scope_;
        break;
      case Cause::kEmeFailed:
      case Cause::kUserRequested:
        break;
    }
    return admitted ? route : DrmRoute{};
  }

  DrmTabAction Simple(DrmTabActionKind kind) const {
    DrmTabAction action;
    action.kind = kind;
    action.generation = generation_;
    return action;
  }

  DrmTabAction HidePrompt() {
    prompt_id_ = 0;
    prompt_scope_ = {};
    prompt_accounting_key_ = {};
    if (state_ != DrmTabState::kPromptPending) {
      return DrmTabAction{};
    }
    state_ = DrmTabState::kChromium;
    return Simple(DrmTabActionKind::kHidePrompt);
  }

  // `scope` is always what `Admit` returned, passed on as it is.
  DrmTabAction BeginActivation(DrmRoute scope, const DrmRoutingConfig& config) {
    HidePrompt();
    ++generation_;
    state_ = DrmTabState::kActivating;
    active_backend_ = Backend(config);
    active_accounting_key_ = AccountingRoute(current_url_, scope, config);
    active_scope_ = std::move(scope);
    last_fallback_reason_ = DrmFallbackReason::kNone;
    DrmTabAction action = Simple(DrmTabActionKind::kActivateContainer);
    action.backend = active_backend_;
    action.target_url = current_url_;
    action.scope = active_scope_;
    return action;
  }

  DrmTabAction Leave(DrmFallbackReason reason, bool load_in_chromium) {
    // Chromium's page is about to be replaced: whatever its old document
    // still reports is not about the page the tab is on. The navigation that
    // follows commits a new document and a new serial.
    if (load_in_chromium) {
      eme_serial_ = 0;
    }
    ++generation_;
    state_ = DrmTabState::kChromium;
    active_backend_ = DrmContainerBackend::kChromiumNative;
    active_scope_ = {};
    active_accounting_key_ = {};
    last_fallback_reason_ = reason;
    DrmTabAction action = Simple(DrmTabActionKind::kLeaveContainer);
    action.target_url = current_url_;
    action.fallback_reason = reason;
    action.load_in_chromium = load_in_chromium;
    return action;
  }

  // Chromium's page is where the tab is until the container has had one.
  DrmTabAction TakeOff(DrmFallbackReason reason) {
    taken_off_.insert(active_accounting_key_);
    return Leave(reason, state_ == DrmTabState::kSystemContainer);
  }

  DrmTabAction LeaveOrHidePrompt(DrmFallbackReason reason) {
    if (HasContainer()) {
      return Leave(reason, state_ == DrmTabState::kSystemContainer);
    }
    return HidePrompt();
  }

  const DrmPlatform platform_;
  bool system_drm_available_;
  bool closed_ = false;
  DrmTabState state_ = DrmTabState::kChromium;
  DrmContainerBackend active_backend_ = DrmContainerBackend::kChromiumNative;
  uint64_t generation_ = 0;
  uint64_t navigation_serial_ = 0;
  // The serial of the document Chromium is showing, 0 while it shows none
  // the tab is on (between leaving a container for an address and Chromium
  // committing it).
  uint64_t eme_serial_ = 0;
  uint64_t last_prompt_id_ = 0;
  uint64_t prompt_id_ = 0;
  DrmUrl current_url_;
  // What the container the tab has is for; `kReject` without one.
  DrmRoute active_scope_;
  DrmRoute active_accounting_key_;
  DrmRoute prompt_scope_;
  DrmRoute prompt_accounting_key_;
  std::set<DrmRoute> taken_off_;
  // Unlisted HTTPS film scopes where EME playback actually failed in this tab,
  // enabling prompt acceptance, stay, and manual re-entry without widening
  // `kSiteCommitted` or non-EME pages.
  std::set<DrmRoute> eme_eligible_scopes_;
  // Dedicated whole-site routes whose "never" denylist was explicitly forgotten
  // on the current tab so the user can immediately re-enter without reloading.
  std::set<DrmRoute> reenter_eligible_scopes_;
  // How many times in a row the tab's container for a site or film left it
  // by its own page's navigation; see `kDrmContainerLeftByItselfLimit`.
  std::map<DrmRoute, int> left_by_itself_;
  DrmFallbackReason last_fallback_reason_ = DrmFallbackReason::kNone;
};

}  // namespace zan

#endif  // CHROME_BROWSER_UI_ZAN_ZAN_DRM_TAB_STATE_H_
