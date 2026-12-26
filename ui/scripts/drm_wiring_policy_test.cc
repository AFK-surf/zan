// Offline C++20 test of the Mixed DRM Tab wiring policy in
// zan_drm_wiring_policy.h, including end-to-end integration with the real
// DrmTabController across all 5 paths of docs/mixed-drm-tab.md invariant 4
// plus adversarial navigation, beforeunload, and scheme-restriction checks.

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

// What <windows.h> defines without NOMINMAX.
#define min(a, b) (((a) < (b)) ? (a) : (b))
#define max(a, b) (((a) > (b)) ? (a) : (b))
#include "chrome/browser/ui/zan/zan_drm_wiring_policy.h"
#undef min
#undef max

static int g_checks = 0;

static void check(bool cond, const char* msg) {
  ++g_checks;
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    std::exit(1);
  }
}

namespace {

using namespace zan;

DrmUrl Url(std::string_view host,
           std::string_view path = "/",
           std::string_view query = {},
           std::string_view scheme = "https") {
  DrmUrl u;
  u.scheme = std::string(scheme);
  u.host = std::string(host);
  u.path = std::string(path);
  u.query = std::string(query);
  u.spec = u.scheme + "://" + u.host + u.path +
           (u.query.empty() ? std::string() : "?" + u.query);
  return u;
}

DrmRoutingConfig EnabledConfig() {
  DrmRoutingConfig cfg;
  cfg.enabled = true;
  return cfg;
}

const DrmUrl kNetflix = Url("www.netflix.com", "/browse");
const DrmUrl kNetflixHome = Url("www.netflix.com", "/");
const DrmUrl kLogin = Url("auth.example.com", "/login");
const DrmUrl kOtherSite = Url("news.example.org", "/top");

// Minimal fake DrmContainerHost for real DrmTabController integration.
class WiringFakeHost final : public DrmContainerHost {
 public:
  explicit WiringFakeHost(DrmContainerBackend backend) : backend_(backend) {}

  DrmContainerBackend backend() const override { return backend_; }
  bool ReportsCookies() const override { return false; }

  bool Attach(void*,
              const DrmContainerCreateParams& params,
              DrmContainerHostDelegate* delegate) override {
    attached_ = true;
    alive_ = true;
    generation_ = params.generation;
    delegate_ = delegate;
    return true;
  }

  void DetachAndDestroy() override {
    attached_ = false;
    alive_ = false;
    delegate_ = nullptr;
  }

  void SetBounds(const DrmContainerBounds&) override {}
  void SetVisible(bool) override {}
  void SetMuted(bool) override {}
  void Focus() override {}
  void Navigate(std::string_view url) override {
    ++navigate_calls_;
    last_navigated_url_ = std::string(url);
  }
  void GoBack() override { ++go_back_calls_; }
  void GoForward() override { ++go_forward_calls_; }
  void Reload(bool bypass_cache) override {
    ++reload_calls_;
    last_reload_bypass_cache_ = bypass_cache;
  }
  void Stop() override { ++stop_calls_; }
  void SetZoomFactor(double) override {}
  bool IsAlive() const override { return alive_; }

  int navigate_calls() const { return navigate_calls_; }
  int go_back_calls() const { return go_back_calls_; }
  int go_forward_calls() const { return go_forward_calls_; }
  int reload_calls() const { return reload_calls_; }
  bool last_reload_bypass_cache() const { return last_reload_bypass_cache_; }
  int stop_calls() const { return stop_calls_; }
  const std::string& last_navigated_url() const { return last_navigated_url_; }

  void FireActivated() {
    if (attached_ && delegate_) {
      delegate_->OnDrmContainerActivated(generation_);
    }
  }
  void FireNavState(const DrmUrl& url,
                    bool can_go_back = false,
                    bool can_go_forward = false) {
    if (attached_ && delegate_) {
      DrmNavigationState st;
      st.url = url.spec;
      st.can_go_back = can_go_back;
      st.can_go_forward = can_go_forward;
      delegate_->OnDrmNavigationStateChanged(st);
    }
  }

 private:
  DrmContainerBackend backend_;
  bool attached_ = false;
  bool alive_ = false;
  uint64_t generation_ = 0;
  int navigate_calls_ = 0;
  int go_back_calls_ = 0;
  int go_forward_calls_ = 0;
  int reload_calls_ = 0;
  bool last_reload_bypass_cache_ = false;
  int stop_calls_ = 0;
  std::string last_navigated_url_;
  DrmContainerHostDelegate* delegate_ = nullptr;
};

// Simulates Chromium's WebContents + NavigationThrottle + ZanDrmTabHelper
// wired to the real DrmTabController via DrmInFlightNavTracker,
// PlanDrmLeavingLoad, and DrmParkingMuteState.
class SimulatedWiring final : public DrmTabControllerClient {
 public:
  SimulatedWiring()
      : controller_(this,
                    DrmPlatform::kMacOS,
                    /*system_drm_available=*/true,
                    /*is_otr=*/false,
                    "Default",
                    EnabledConfig(),
                    /*shown=*/true) {}

  DrmTabController& controller() { return controller_; }
  DrmInFlightNavTracker& tracker() { return tracker_; }
  WiringFakeHost* host() { return last_host_; }
  int containers_created() const { return containers_created_; }
  int leaving_loads() const { return leaving_loads_; }
  const DrmLeavingLoadPlan& last_leaving_plan() const {
    return last_leaving_plan_;
  }
  uint64_t last_leaving_nav_id() const { return last_leaving_nav_id_; }

  // Controls how LoadUrlInChromium behaves to test synchronous re-entry
  // and beforeunload deferred throttle / unstarted-handle ordering.
  bool defer_leaving_throttle = false;
  bool defer_leaving_unstarted = false;
  bool leaving_load_fires_sync_commit = false;
  DrmUrl sync_commit_override;

  void CancelPendingUnstartedLeavingLoad() {
    pending_leaving_unstarted_ = false;
  }

  uint64_t NextNavId() { return ++next_nav_id_; }

  // Simulates Chromium's DidStartNavigation + WillStartRequest.
  // Returns true if the throttle cancelled the navigation (container took it).
  bool StartAndThrottle(uint64_t nav_id,
                        const DrmUrl& url,
                        bool is_renderer_initiated,
                        bool is_history = false,
                        bool is_reload = false,
                        bool is_restore = false) {
    tracker_.OnNavigationStarted(nav_id);
    return RunThrottle(nav_id, url, is_renderer_initiated, is_history,
                       is_reload, is_restore);
  }

  bool RunThrottle(uint64_t nav_id,
                   const DrmUrl& url,
                   bool is_renderer_initiated,
                   bool is_history = false,
                   bool is_reload = false,
                   bool is_restore = false) {
    if (!tracker_.ShouldThrottleAskController(nav_id, is_renderer_initiated,
                                              is_history, is_reload,
                                              is_restore)) {
      return false;
    }
    const bool taken = controller_.OnChromiumNavigationRequested(url);
    if (taken) {
      tracker_.OnNavigationFinished(nav_id);
    }
    return taken;
  }

  void Commit(uint64_t nav_id,
              const DrmUrl& url,
              bool is_renderer_initiated,
              bool has_user_gesture) {
    const DrmNavigationSource src = tracker_.ClassifyCommittedNavigation(
        nav_id, is_renderer_initiated, has_user_gesture);
    chromium_url_ = url;
    controller_.OnChromiumNavigationCommitted(url, src);
  }

  void Cancel(uint64_t nav_id) { tracker_.OnNavigationFinished(nav_id); }

  // DrmTabControllerClient:
  std::unique_ptr<DrmContainerHost> CreateDrmContainerHost(
      DrmContainerBackend backend) override {
    ++containers_created_;
    auto h = std::make_unique<WiringFakeHost>(backend);
    last_host_ = h.get();
    return h;
  }
  void* GetDrmNativeParentView() override { return &dummy_parent_; }
  DrmContainerBounds GetDrmContainerBounds() override {
    return {0, 0, 1280, 720, 2.0f, 0};
  }
  std::string GetDrmUserAgent(DrmContainerBackend) override { return {}; }
  void DeleteDrmContainerHostSoon(
      std::unique_ptr<DrmContainerHost> host) override {
    if (host.get() == last_host_) {
      last_host_ = nullptr;
    }
    graveyard_.push_back(std::move(host));
  }
  void ScheduleDrmActivationTimeout(uint64_t) override {}
  DrmUrl CanonicalizeDrmUrl(std::string_view raw) override {
    if (raw == kNetflix.spec) return kNetflix;
    if (raw == kNetflixHome.spec) return kNetflixHome;
    if (raw == kLogin.spec) return kLogin;
    if (raw == kOtherSite.spec) return kOtherSite;
    return DrmUrl{};
  }
  void SetChromiumPageParked(bool parked) override {
    const DrmParkMuteAction act = mute_state_.SetParked(parked);
    if (act.apply_chromium_mute) {
      DrmParkingMuteState::ScopedApply guard(&mute_state_);
      chromium_muted_ = act.chromium_muted;
    }
  }
  bool IsChromiumPageNavigating() override {
    return tracker_.IsNavigating() || pending_leaving_unstarted_;
  }
  void LoadUrlInChromium(const DrmUrl& url) override {
    ++leaving_loads_;
    last_leaving_plan_ = PlanDrmLeavingLoad(url, last_container_url_);
    check(last_leaving_plan_.valid, "leaving load plan must be valid");
    const uint64_t nav_id = NextNavId();
    last_leaving_nav_id_ = nav_id;
    if (defer_leaving_unstarted) {
      pending_leaving_unstarted_ = true;
      tracker_.MarkLeavingLoad(nav_id);
      return;
    }
    {
      // Simulate LoadURLWithParams synchronously firing DidStartNavigation
      // (and WillStartRequest unless deferred by beforeunload).
      DrmInFlightNavTracker::ScopedLeavingLoad scope(&tracker_);
      tracker_.OnNavigationStarted(nav_id);
      if (!defer_leaving_throttle) {
        const bool cancelled = RunThrottle(
            nav_id, url, last_leaving_plan_.is_renderer_initiated);
        check(!cancelled, "leaving load must never be cancelled by throttle");
      }
    }
    if (leaving_load_fires_sync_commit) {
      const DrmUrl target =
          sync_commit_override.spec.empty() ? url : sync_commit_override;
      Commit(nav_id, target, last_leaving_plan_.is_renderer_initiated,
             last_leaving_plan_.has_user_gesture);
    }
  }
  bool DrmPageAreaHasKeyboard() override { return true; }
  void OnDrmContainerFocusChanged(bool) override {}
  void RunDrmHostShortcut(DrmHostShortcut) override {}
  void ReadProfileCookies(const DrmUrl&,
                          std::function<void(DrmCookieList)> cb) override {
    cb({});
  }
  void WriteProfileCookies(const DrmUrl&,
                           const DrmCookieList&,
                           const DrmCookieList&) override {}
  int64_t NowUnixSec() override { return 1700000000; }
  void PersistDrmAutoSwitchOnEme() override {}
  void PersistDrmDenylistDomain(std::string_view) override {}
  void ShowDrmPrompt(const DrmPromptRequest&) override {}
  void HideDrmPrompt() override {}
  void OnDrmDisplayStateChanged() override {
    if (controller_.display_state().in_container) {
      const DrmUrl u =
          CanonicalizeDrmUrl(controller_.display_state().navigation.url);
      if (u.is_https()) {
        last_container_url_ = u;
      }
    }
  }

 private:
  int dummy_parent_ = 0;
  uint64_t next_nav_id_ = 0;
  int containers_created_ = 0;
  int leaving_loads_ = 0;
  uint64_t last_leaving_nav_id_ = 0;
  bool chromium_muted_ = false;
  bool pending_leaving_unstarted_ = false;
  DrmUrl chromium_url_;
  DrmUrl last_container_url_;
  DrmLeavingLoadPlan last_leaving_plan_;
  DrmInFlightNavTracker tracker_;
  DrmParkingMuteState mute_state_;
  WiringFakeHost* last_host_ = nullptr;
  std::vector<std::unique_ptr<DrmContainerHost>> graveyard_;
  DrmTabController controller_;
};

// ---------------------------------------------------------------------------
// 1. Invariant 4: all 5 paths with real DrmTabController + nav tracker
// ---------------------------------------------------------------------------

void TestInvariant4Path1_302RedirectBack() {
  SimulatedWiring w;
  w.leaving_load_fires_sync_commit = true;
  w.sync_commit_override = kNetflix;

  const uint64_t first_nav = w.NextNavId();
  check(!w.StartAndThrottle(first_nav, kNetflix, false),
        "initial nav proceeds");
  w.Commit(first_nav, kNetflix, false, true);
  check(w.containers_created() == 1, "path1: 1st container created");
  w.host()->FireActivated();
  check(w.controller().state() == DrmTabState::kSystemContainer,
        "path1: 1st container active");

  w.host()->FireNavState(kLogin);
  check(w.containers_created() == 2, "path1: 2nd container created");
  w.host()->FireActivated();

  w.host()->FireNavState(kLogin);
  check(w.containers_created() == 3, "path1: 3rd container created");
  w.host()->FireActivated();

  w.host()->FireNavState(kLogin);
  check(w.containers_created() == 3, "path1: brake stops at 3 containers");
  check(w.controller().state() == DrmTabState::kChromium,
        "path1: stays in Chromium after brake");
  check(w.controller().display_state().last_fallback_reason ==
            DrmFallbackReason::kContainerKeptLeaving,
        "path1: fallback reason is kContainerKeptLeaving");
}

void TestInvariant4Path2_PageInitiatedBounceBack() {
  SimulatedWiring w;
  const uint64_t n0 = w.NextNavId();
  w.StartAndThrottle(n0, kNetflix, false);
  w.Commit(n0, kNetflix, false, true);

  for (int i = 1; i <= 3; ++i) {
    check(w.containers_created() == i, "path2: container count matches round");
    w.host()->FireActivated();
    w.host()->FireNavState(kLogin);
    w.Commit(w.last_leaving_nav_id(), kLogin, true, false);
    check(w.controller().state() == DrmTabState::kChromium,
          "path2: landed on login in Chromium");
    const uint64_t bounce = w.NextNavId();
    check(!w.StartAndThrottle(bounce, kNetflix, true),
          "path2: script redirect must not trigger user throttle");
    w.Commit(bounce, kNetflix, true, false);
  }
  check(w.containers_created() == 3, "path2: brake stops at 3 containers");
  check(w.controller().state() == DrmTabState::kChromium,
        "path2: remains in Chromium after 3rd bounce");
}

void TestInvariant4Path3_UserCommandResetsBrakeAndUntrackedComesEarly() {
  {
    SimulatedWiring w;
    const uint64_t n0 = w.NextNavId();
    w.StartAndThrottle(n0, kNetflix, false);
    w.Commit(n0, kNetflix, false, true);

    w.host()->FireActivated();
    w.host()->FireNavState(kLogin);
    w.Commit(w.last_leaving_nav_id(), kNetflix, true, false);
    check(w.containers_created() == 2, "path3a: 2nd container after bounce 1");

    w.host()->FireActivated();
    w.host()->FireNavState(kLogin);
    const uint64_t user_nav = w.NextNavId();
    check(!w.StartAndThrottle(user_nav, kNetflix, false),
          "path3a: user nav in Chromium asks controller & resets brake");
    w.Cancel(w.last_leaving_nav_id());
    w.Commit(user_nav, kNetflix, false, true);
    check(w.containers_created() == 3, "path3a: 3rd container after user nav");

    w.host()->FireActivated();
    w.host()->FireNavState(kLogin);
    w.Commit(w.last_leaving_nav_id(), kNetflix, true, false);
    check(w.containers_created() == 4,
          "path3a: user nav reset brake and allowed 4th container");
  }

  {
    SimulatedWiring w;
    const uint64_t n0 = w.NextNavId();
    w.StartAndThrottle(n0, kNetflix, false);
    w.Commit(n0, kNetflix, false, true);

    w.host()->FireActivated();
    w.host()->FireNavState(kLogin);
    w.Commit(w.last_leaving_nav_id(), kNetflix, true, false);

    w.host()->FireActivated();
    w.host()->FireNavState(kLogin);
    const uint64_t bookmark_nav = w.NextNavId();
    w.tracker().OnNavigationStarted(bookmark_nav);
    w.Cancel(w.last_leaving_nav_id());
    w.Commit(bookmark_nav, kNetflix, false, false);
    check(w.containers_created() == 3, "path3b: 3rd container created");

    w.host()->FireActivated();
    w.host()->FireNavState(kLogin);
    w.Commit(w.last_leaving_nav_id(), kNetflix, true, false);
    check(w.containers_created() == 3,
          "path3b: untracked nav fails safe and brake holds at 3");
    check(w.controller().display_state().last_fallback_reason ==
              DrmFallbackReason::kContainerKeptLeaving,
          "path3b: fallback reason is kContainerKeptLeaving");
  }
}

void TestInvariant4Path4_PushStateWhileLeavingLoadInFlight() {
  SimulatedWiring w;
  const uint64_t n0 = w.NextNavId();
  w.StartAndThrottle(n0, kNetflix, false);
  w.Commit(n0, kNetflix, false, true);
  w.host()->FireActivated();

  w.host()->FireNavState(kLogin);
  check(w.IsChromiumPageNavigating(),
        "path4: leaving load is in flight in tracker");

  const uint64_t push_nav = w.NextNavId();
  w.tracker().OnNavigationStarted(push_nav);
  w.Commit(push_nav, kNetflix, true, false);
  check(w.IsChromiumPageNavigating(),
        "path4: leaving load STILL in flight after pushState");
  check(w.controller().state() == DrmTabState::kChromium,
        "path4: pushState did not re-enter Netflix container");
  check(w.containers_created() == 1,
        "path4: pushState did not create a new container");

  const uint64_t concurrent_nav = w.NextNavId();
  w.tracker().OnNavigationStarted(concurrent_nav);
  const uint64_t leaving_id = w.last_leaving_nav_id();
  const DrmNavigationSource leaving_src =
      w.tracker().ClassifyCommittedNavigation(leaving_id, true, false);
  check(leaving_src == DrmNavigationSource::kBrowser,
        "path4: leaving load classifies as kBrowser despite script nav");
  w.controller().OnChromiumNavigationCommitted(kLogin, leaving_src);
  w.Cancel(concurrent_nav);
  check(!w.IsChromiumPageNavigating(),
        "path4: tracker empty once concurrent nav cancels");
  check(w.controller().navigation_serial() >= 2,
        "path4: leaving load commit was accepted by controller");
}

void TestInvariant4Path5_BeforeUnloadDeferredThrottle() {
  SimulatedWiring w;
  w.defer_leaving_throttle = true;

  const uint64_t n0 = w.NextNavId();
  w.StartAndThrottle(n0, kNetflix, false);
  w.Commit(n0, kNetflix, false, true);

  for (int i = 1; i <= 3; ++i) {
    check(w.containers_created() == i, "path5: container count matches round");
    w.host()->FireActivated();
    w.host()->FireNavState(kLogin);
    const uint64_t leaving_id = w.last_leaving_nav_id();
    check(w.tracker().IsLeavingLoad(leaving_id),
          "path5: leaving nav marked synchronously inside scope");
    check(!w.tracker().ShouldThrottleAskController(leaving_id, false, false,
                                                   false, false),
          "path5: deferred leaving throttle blocked by leaving_loads_");
    check(!w.RunThrottle(leaving_id, kLogin, false),
          "path5: deferred throttle proceeds without resetting brake");
    w.Commit(leaving_id, kNetflix, true, false);
  }
  check(w.containers_created() == 3, "path5: beforeunload loop stops at 3");
  check(w.controller().state() == DrmTabState::kChromium,
        "path5: remains in Chromium after 3 containers");
}

// ---------------------------------------------------------------------------
// 2. Adversarial tests (history back, reload/restore, async beforeunload,
//    and non-http(s) leaving-load scheme rejection)
// ---------------------------------------------------------------------------

void TestAdversarialHistoryBackFromContainerFirstPage() {
  // Container is on its first page (can_go_back=false). User clicks Back:
  // controller.GoBack() returns false so Chromium initiates a history back
  // navigation to a previous same-site entry (kNetflixHome). Throttle MUST NOT
  // intercept is_history=true, so Chromium's history back commits normally.
  SimulatedWiring w;
  const uint64_t n0 = w.NextNavId();
  w.StartAndThrottle(n0, kNetflix, false);
  w.Commit(n0, kNetflix, false, true);
  w.host()->FireActivated();
  w.host()->FireNavState(kNetflix, /*can_go_back=*/false);
  check(!w.controller().GoBack(),
        "adv1: GoBack returns false on container first page");

  const int navs_before = w.host()->navigate_calls();
  const uint64_t back_nav = w.NextNavId();
  check(!w.StartAndThrottle(back_nav, kNetflixHome,
                            /*is_renderer_initiated=*/false,
                            /*is_history=*/true,
                            /*is_reload=*/false,
                            /*is_restore=*/false),
        "adv1: history back must not be cancelled by throttle");
  check(w.host()->navigate_calls() == navs_before,
        "adv1: container was not hijacked with Navigate()");
  w.Commit(back_nav, kNetflixHome, false, true);
  check(w.containers_created() == 2,
        "adv1: Chromium history back committed and opened fresh container");
}

void TestAdversarialDiscardedReloadAndRestoreDoNotInterruptContainer() {
  // Background tab discarded while in container; Chromium reloads or restores
  // the parked URL. Neither is_reload nor is_restore may ask the controller or
  // interrupt container playback.
  SimulatedWiring w;
  const uint64_t n0 = w.NextNavId();
  w.StartAndThrottle(n0, kNetflix, false);
  w.Commit(n0, kNetflix, false, true);
  w.host()->FireActivated();
  w.host()->FireNavState(kNetflix);
  WiringFakeHost* active_host = w.host();
  const int navs_before = active_host->navigate_calls();

  // Reload of parked URL:
  const uint64_t reload_nav = w.NextNavId();
  check(!w.StartAndThrottle(reload_nav, kNetflix,
                            /*is_renderer_initiated=*/false,
                            /*is_history=*/false,
                            /*is_reload=*/true,
                            /*is_restore=*/false),
        "adv2: reload must not be intercepted by throttle");
  check(active_host->navigate_calls() == navs_before,
        "adv2: reload did not call Navigate() on active container");
  w.Commit(reload_nav, kNetflix, false, false);
  check(w.controller().state() == DrmTabState::kSystemContainer &&
            w.host() == active_host && w.containers_created() == 1,
        "adv2: container playback uninterrupted by parked reload");

  // Restore of parked URL:
  const uint64_t restore_nav = w.NextNavId();
  check(!w.StartAndThrottle(restore_nav, kNetflix,
                            /*is_renderer_initiated=*/false,
                            /*is_history=*/false,
                            /*is_reload=*/false,
                            /*is_restore=*/true),
        "adv2: restore must not be intercepted by throttle");
  check(active_host->navigate_calls() == navs_before,
        "adv2: restore did not call Navigate() on active container");
  w.Commit(restore_nav, kNetflix, false, false);
  check(w.controller().state() == DrmTabState::kSystemContainer &&
            w.host() == active_host && w.containers_created() == 1,
        "adv2: container playback uninterrupted by parked restore");
}

void TestAdversarialAsyncBeforeUnloadMarkLeavingLoad() {
  // When beforeunload delays DidStartNavigation, LoadUrlInChromium calls
  // MarkLeavingLoad(id) directly before DidStartNavigation fires.
  // MarkLeavingLoad records leaving_loads_ without wedging in_flight_ (the
  // helper tracks the pending handle via WeakPtr); once DidStartNavigation
  // fires, in_flight_ tracks it and OnNavigationFinished clears both sets.
  DrmInFlightNavTracker tracker;
  const uint64_t async_id = 777;
  check(!tracker.IsNavigating(), "adv3: starts idle");
  tracker.MarkLeavingLoad(async_id);
  check(!tracker.IsNavigating(),
        "adv3: MarkLeavingLoad does not wedge in_flight_ before DidStart");
  check(tracker.IsLeavingLoad(async_id), "adv3: marked as leaving load");
  check(!tracker.ShouldThrottleAskController(async_id, false, false, false,
                                             false),
        "adv3: throttle will not ask controller for async leaving load");
  tracker.OnNavigationStarted(async_id);
  check(tracker.IsNavigating(), "adv3: in_flight_ active once DidStart fires");
  tracker.OnNavigationFinished(async_id);
  check(!tracker.IsNavigating(), "adv3: cleared after OnNavigationFinished");
  check(!tracker.IsLeavingLoad(async_id),
        "adv3: leaving flag cleared after OnNavigationFinished");
}

void TestAdversarialBeforeUnloadCancelledLeavingLoadDoesNotWedge() {
  // User cancels beforeunload dialog on a leaving load: LoadURLWithParams
  // returned a handle (so MarkLeavingLoad was called), then the request is
  // destroyed without ever firing DidStartNavigation or DidFinishNavigation.
  // Re-entering the container and leaving again must not wedge.
  SimulatedWiring w;
  const uint64_t n0 = w.NextNavId();
  w.StartAndThrottle(n0, kNetflix, false);
  w.Commit(n0, kNetflix, false, true);
  w.host()->FireActivated();

  const uint64_t cancelled_id = w.NextNavId();
  w.tracker().MarkLeavingLoad(cancelled_id);
  check(!w.tracker().IsNavigating(),
        "adv3b: cancelled beforeunload leaving load never wedges IsNavigating");

  const int loads_before = w.leaving_loads();
  w.host()->FireNavState(kLogin);
  check(w.leaving_loads() == loads_before + 1,
        "adv3b: subsequent leaving load still sends LoadUrlInChromium");
  w.Commit(w.last_leaving_nav_id(), kLogin, true, false);
  check(!w.tracker().IsNavigating(),
        "adv3b: tracker returns idle after subsequent leaving load commits");
}

void TestAdversarialLeavingLoadRejectsNonHttpSchemes() {
  const DrmUrl chrome_url = Url("settings", "/", {}, "chrome");
  check(!PlanDrmLeavingLoad(chrome_url, kNetflix).valid,
        "adv4: chrome:// rejected");

  DrmUrl js_url;
  js_url.scheme = "javascript";
  js_url.spec = "javascript:void(0)";
  check(!PlanDrmLeavingLoad(js_url, kNetflix).valid,
        "adv4: javascript: rejected");

  const DrmUrl file_url = Url("", "/etc/passwd", {}, "file");
  check(!PlanDrmLeavingLoad(file_url, kNetflix).valid,
        "adv4: file:// rejected");

  DrmUrl about_url;
  about_url.scheme = "about";
  about_url.spec = "about:blank";
  check(!PlanDrmLeavingLoad(about_url, kNetflix).valid,
        "adv4: about: rejected");

  const DrmUrl http_url = Url("example.com", "/watch", {}, "http");
  const DrmLeavingLoadPlan http_plan = PlanDrmLeavingLoad(http_url, kNetflix);
  check(http_plan.valid && http_plan.target_spec == http_url.spec,
        "adv4: http:// accepted");
}

// ---------------------------------------------------------------------------
// 3. PlanDrmLeavingLoad
// ---------------------------------------------------------------------------

void TestPlanDrmLeavingLoad() {
  const DrmLeavingLoadPlan cross = PlanDrmLeavingLoad(kOtherSite, kNetflix);
  check(cross.valid, "leaving plan: valid for non-empty https target");
  check(cross.target_spec == kOtherSite.spec, "leaving plan: target spec");
  check(cross.is_renderer_initiated, "leaving plan: renderer-initiated");
  check(!cross.has_user_gesture, "leaving plan: no user gesture");
  check(cross.initiator_spec == kNetflix.spec,
        "leaving plan: https leaving_from used as initiator");

  const DrmUrl http_from = Url("insecure.example", "/p", {}, "http");
  const DrmLeavingLoadPlan opaque_http =
      PlanDrmLeavingLoad(kOtherSite, http_from);
  check(opaque_http.valid, "leaving plan: valid even with http leaving_from");
  check(opaque_http.initiator_spec.empty(),
        "leaving plan: non-https leaving_from falls back to opaque origin");

  const DrmLeavingLoadPlan opaque_empty =
      PlanDrmLeavingLoad(kOtherSite, DrmUrl{});
  check(opaque_empty.valid && opaque_empty.initiator_spec.empty(),
        "leaving plan: empty leaving_from falls back to opaque origin");

  const DrmLeavingLoadPlan invalid = PlanDrmLeavingLoad(DrmUrl{}, kNetflix);
  check(!invalid.valid, "leaving plan: empty target is invalid");
}

// ---------------------------------------------------------------------------
// 4. DrmParkingMuteState
// ---------------------------------------------------------------------------

void TestParkingMuteState() {
  {
    DrmParkingMuteState s(/*initial_user_muted=*/false);
    check(s.SetParked(false) == DrmParkMuteAction{},
          "mute: false->false is no-op");
    const DrmParkMuteAction p1 = s.SetParked(true);
    check(p1.apply_chromium_mute && p1.chromium_muted && p1.stop_and_suspend,
          "mute: false->true mutes and suspends");
    check(s.SetParked(true) == DrmParkMuteAction{},
          "mute: true->true is idempotent no-op");
    {
      DrmParkingMuteState::ScopedApply guard(&s);
      check(s.OnChromiumMuteChanged(true) == DrmMuteEventAction{},
            "mute: own park mute callback ignored");
    }
    const DrmParkMuteAction u1 = s.SetParked(false);
    check(u1.apply_chromium_mute && !u1.chromium_muted && !u1.stop_and_suspend,
          "mute: true->false restores unmuted");
  }

  {
    DrmParkingMuteState s(/*initial_user_muted=*/true);
    s.SetParked(true);
    const DrmParkMuteAction u = s.SetParked(false);
    check(u.apply_chromium_mute && u.chromium_muted && !u.stop_and_suspend,
          "mute: pre-parked user mute preserved on unpark");
  }

  {
    DrmParkingMuteState s(/*initial_user_muted=*/false);
    s.SetParked(true);
    s.SetUserMutedWhileParked(true);
    const DrmParkMuteAction u = s.SetParked(false);
    check(u.apply_chromium_mute && u.chromium_muted,
          "mute: sidebar mute while parked preserved on unpark");
  }

  {
    DrmParkingMuteState s(/*initial_user_muted=*/true);
    s.SetParked(true);
    const DrmMuteEventAction ev = s.OnChromiumMuteChanged(false);
    check(ev.forward_to_controller && !ev.controller_muted &&
              ev.reassert_park_mute,
          "mute: external unmute while parked reasserts park mute");
    check(!s.user_muted(), "mute: user_muted updated to false");
    const DrmParkMuteAction u = s.SetParked(false);
    check(u.apply_chromium_mute && !u.chromium_muted,
          "mute: unpark restores latest user_muted=false");
  }

  {
    DrmParkingMuteState s(/*initial_user_muted=*/false);
    const DrmMuteEventAction ev = s.OnChromiumMuteChanged(true);
    check(ev.forward_to_controller && ev.controller_muted &&
              !ev.reassert_park_mute,
          "mute: unparked mute forwarded");
    check(s.user_muted(), "mute: user_muted updated to true");
  }
}

// ---------------------------------------------------------------------------
// 5. Cookie bidirectional conversion & DrmCookieMatchesAny
// ---------------------------------------------------------------------------

void TestCookieConversion() {
  const std::vector<DrmSameSite> same_sites = {
      DrmSameSite::kUnspecified,
      DrmSameSite::kNone,
      DrmSameSite::kLax,
      DrmSameSite::kStrict,
  };
  for (const DrmSameSite ss : same_sites) {
    DrmRawCookieFields raw;
    raw.name = "sid";
    raw.value = "tok123";
    raw.raw_domain = ".netflix.com";
    raw.path = "/watch";
    raw.is_persistent = true;
    raw.expires_unix_sec = 1900000000;
    raw.secure = true;
    raw.http_only = true;
    raw.same_site = ss;
    const auto rec = DrmCookieFromChromiumFields(raw);
    check(rec.has_value(), "cookie: valid dot-domain persistent parses");
    check(rec->domain == "netflix.com" && !rec->host_only,
          "cookie: leading dot stripped and host_only=false");
    check(rec->same_site == ss, "cookie: SameSite preserved");
    check(rec->secure && rec->http_only, "cookie: Secure and HttpOnly kept");
    check(rec->expires_unix_sec == 1900000000, "cookie: expiry preserved");

    const auto back = DrmChromiumFieldsFromCookie(*rec);
    check(back.has_value() && *back == raw,
          "cookie: dot-domain persistent round-trips identically");
  }

  {
    DrmRawCookieFields raw;
    raw.name = "__Host-csrf";
    raw.value = "abc";
    raw.raw_domain = "www.netflix.com";
    raw.path = "/";
    raw.is_persistent = false;
    raw.expires_unix_sec = 0;
    raw.secure = true;
    raw.http_only = false;
    raw.same_site = DrmSameSite::kLax;
    const auto rec = DrmCookieFromChromiumFields(raw);
    check(rec.has_value() && rec->host_only && rec->expires_unix_sec == 0,
          "cookie: host-only session cookie");
    const auto back = DrmChromiumFieldsFromCookie(*rec);
    check(back.has_value() && *back == raw,
          "cookie: host-only session round-trips");
  }

  {
    DrmRawCookieFields expired;
    expired.name = "old";
    expired.value = "v";
    expired.raw_domain = "www.netflix.com";
    expired.path = "/";
    expired.is_persistent = true;
    expired.expires_unix_sec = 0;
    check(!DrmCookieFromChromiumFields(expired).has_value(),
          "cookie: persistent with expires=0 rejected");
    expired.expires_unix_sec = -10;
    check(!DrmCookieFromChromiumFields(expired).has_value(),
          "cookie: persistent with negative expires rejected");
  }

  {
    DrmRawCookieFields bad;
    bad.name = "";
    bad.raw_domain = "www.netflix.com";
    bad.path = "/";
    check(!DrmCookieFromChromiumFields(bad).has_value(),
          "cookie: empty name rejected");
    bad.name = "a";
    bad.raw_domain = "WWW.NETFLIX.COM";
    check(!DrmCookieFromChromiumFields(bad).has_value(),
          "cookie: non-canonical domain rejected");
    bad.raw_domain = "www.netflix.com";
    bad.path = "relative";
    check(!DrmCookieFromChromiumFields(bad).has_value(),
          "cookie: relative path rejected");
  }

  for (const bool cross_site : {false, true}) {
    DrmRawCookieFields raw;
    raw.name = "chip";
    raw.value = "1";
    raw.raw_domain = "www.netflix.com";
    raw.path = "/";
    raw.secure = true;
    raw.same_site = DrmSameSite::kNone;
    raw.has_partition = true;
    raw.partition_scheme = "https";
    raw.partition_registrable_domain = "netflix.com";
    raw.partition_cross_site_ancestor = cross_site;
    raw.partition_is_opaque = false;

    const auto rec = DrmCookieFromChromiumFields(raw);
    check(rec.has_value(), "cookie: valid https CHIPS partition accepted");
    check(rec->partition_site == "netflix.com" &&
              rec->partition_cross_site_ancestor == cross_site,
          "cookie: CHIPS partition fields preserved");
    const auto back = DrmChromiumFieldsFromCookie(*rec);
    check(back.has_value() && *back == raw,
          "cookie: CHIPS partition round-trips identically");
  }

  {
    DrmRawCookieFields raw;
    raw.name = "chip";
    raw.value = "1";
    raw.raw_domain = "www.netflix.com";
    raw.path = "/";
    raw.secure = true;
    raw.has_partition = true;
    raw.partition_scheme = "http";
    raw.partition_registrable_domain = "netflix.com";
    check(!DrmCookieFromChromiumFields(raw).has_value(),
          "cookie: http partition rejected");

    raw.partition_scheme = "https";
    raw.partition_is_opaque = true;
    check(!DrmCookieFromChromiumFields(raw).has_value(),
          "cookie: opaque partition rejected");

    raw.partition_is_opaque = false;
    raw.partition_registrable_domain = "localhost";
    check(!DrmCookieFromChromiumFields(raw).has_value(),
          "cookie: non-canonical partition domain rejected");
  }

  {
    DrmCookieRecord a;
    a.name = "sid";
    a.value = "v1";
    a.domain = "netflix.com";
    a.path = "/";
    a.host_only = false;

    DrmCookieRecord same_diff_val = a;
    same_diff_val.value = "v2";

    DrmCookieRecord diff_partition = a;
    diff_partition.partition_site = "netflix.com";

    DrmCookieList gone = {a};
    check(DrmCookieMatchesAny(same_diff_val, gone),
          "cookie: matches same identity with different value");
    check(!DrmCookieMatchesAny(diff_partition, gone),
          "cookie: partitioned cookie does not match unpartitioned");
  }
}

// ---------------------------------------------------------------------------
// 6. DrmProfileIdFromKey & BuildDrmDisplaySnapshot
// ---------------------------------------------------------------------------

void TestProfileIdAndSnapshot() {
  check(DrmProfileIdFromKey(true, "Default").empty(),
        "profile_id: OTR always returns empty");
  check(DrmProfileIdFromKey(false, "").empty(),
        "profile_id: empty key returns empty");
  check(DrmProfileIdFromKey(false, "   ").empty(),
        "profile_id: whitespace-only returns empty");
  check(DrmProfileIdFromKey(false, "Default\n").empty(),
        "profile_id: control char returns empty");
  check(DrmProfileIdFromKey(false, "Profile\x7f").empty(),
        "profile_id: DEL char returns empty");
  check(DrmProfileIdFromKey(false, "Profile 1") == "Profile 1",
        "profile_id: valid normal key preserved");

  DrmTabDisplayState disp;
  disp.activating = false;
  disp.in_container = true;
  disp.backend = DrmContainerBackend::kWebKitFairPlay;
  disp.last_fallback_reason = DrmFallbackReason::kContainerKeptLeaving;
  disp.navigation.url = kNetflix.spec;
  disp.navigation.title = "Netflix";
  disp.navigation.favicon_url = "https://www.netflix.com/favicon.ico";
  disp.navigation.can_go_back = true;
  disp.navigation.can_go_forward = false;
  disp.navigation.is_loading = true;
  disp.navigation.is_audible = true;

  DrmPromptRequest prompt;
  prompt.prompt_id = 42;
  prompt.backend = DrmContainerBackend::kWebView2;
  prompt.url = kNetflix;

  const DrmDisplaySnapshot snap = BuildDrmDisplaySnapshot(disp, prompt);
  check(!snap.activating && snap.in_container, "snapshot: container flags");
  check(snap.backend == "webkit-fairplay", "snapshot: backend name");
  check(snap.fallback_reason == "container-kept-leaving",
        "snapshot: fallback reason name");
  check(snap.url == kNetflix.spec && snap.title == "Netflix" &&
            snap.can_go_back && !snap.can_go_forward && snap.is_loading &&
            snap.is_audible,
        "snapshot: navigation fields");
  check(snap.has_prompt && snap.prompt_id == 42 &&
            snap.prompt_backend == "webview2" &&
            snap.prompt_url == kNetflix.spec,
        "snapshot: prompt fields");

  const DrmDisplaySnapshot no_prompt =
      BuildDrmDisplaySnapshot(disp, std::nullopt);
  check(!no_prompt.has_prompt && no_prompt.prompt_id == 0,
        "snapshot: empty prompt");

  // Wave 4C fields: kPromptDismissed, can_reenter, remembered.
  disp.last_fallback_reason = DrmFallbackReason::kPromptDismissed;
  disp.can_reenter = true;
  disp.remembered = "site";
  const DrmDisplaySnapshot w4c = BuildDrmDisplaySnapshot(disp, std::nullopt);
  check(w4c.fallback_reason == "prompt-dismissed" && w4c.can_reenter &&
            w4c.remembered == "site",
        "snapshot: Wave 4C fallback_reason, can_reenter, remembered");

  // Edge-triggered fallback toast helper.
  check(ShouldEmitDrmFallbackToast(true, false,
                                   DrmFallbackReason::kContainerCrashed),
        "fallback_toast: active->chromium crash emits");
  check(ShouldEmitDrmFallbackToast(true, false,
                                   DrmFallbackReason::kActivationFailed),
        "fallback_toast: activating->chromium failure emits");
  check(!ShouldEmitDrmFallbackToast(false, false,
                                    DrmFallbackReason::kContainerCrashed),
        "fallback_toast: repeated refresh in chromium does not re-emit");
  check(!ShouldEmitDrmFallbackToast(true, true,
                                    DrmFallbackReason::kContainerCrashed),
        "fallback_toast: staying active does not emit");
  check(!ShouldEmitDrmFallbackToast(true, false,
                                    DrmFallbackReason::kUserRequested) &&
            !ShouldEmitDrmFallbackToast(true, false,
                                        DrmFallbackReason::kNavigatedAway) &&
            !ShouldEmitDrmFallbackToast(true, false,
                                        DrmFallbackReason::kPromptDismissed) &&
            !ShouldEmitDrmFallbackToast(true, false,
                                        DrmFallbackReason::kTabClosed) &&
            !ShouldEmitDrmFallbackToast(true, false,
                                        DrmFallbackReason::kPlatformUnsupported) &&
            !ShouldEmitDrmFallbackToast(true, false,
                                        DrmFallbackReason::kPolicyDisabled) &&
            !ShouldEmitDrmFallbackToast(
                true, false, DrmFallbackReason::kContainerKeptLeaving) &&
            !ShouldEmitDrmFallbackToast(true, false, DrmFallbackReason::kNone),
        "fallback_toast: non-error/close/policy/unsupported fallbacks never emit");

  // Split-header forward & copy-URL resolution helpers (W4D P2-4).
  check(ResolveSplitHeaderForwardAction(true, false) ==
            SplitHeaderForwardAction::kDrmContainer,
        "split_forward: container with forward uses container");
  check(ResolveSplitHeaderForwardAction(false, true) ==
            SplitHeaderForwardAction::kNone,
        "split_forward: container without forward never falls back to Chromium");
  check(ResolveSplitHeaderForwardAction(std::nullopt, true) ==
            SplitHeaderForwardAction::kChromium,
        "split_forward: non-container with Chromium forward uses Chromium");
  check(ResolveSplitHeaderForwardAction(std::nullopt, false) ==
            SplitHeaderForwardAction::kNone,
        "split_forward: non-container without forward is kNone");

  check(ResolveDrmCopyUrl("https://drm.example/watch", "https://vis.example/",
                          "https://com.example/") ==
            "https://drm.example/watch",
        "copy_url: prefers non-empty DRM URL");
  check(ResolveDrmCopyUrl(std::string_view(""), "https://vis.example/",
                          "https://com.example/") == "https://vis.example/",
        "copy_url: empty DRM URL falls back to visible URL");
  check(ResolveDrmCopyUrl(std::nullopt, "", "https://com.example/") ==
            "https://com.example/",
        "copy_url: empty visible URL falls back to committed URL");
}

// ---------------------------------------------------------------------------
// 7. DrmTabShownTracker (OCCLUDED != hidden, minimize + tab switch)
// ---------------------------------------------------------------------------

void TestTabShownTracker() {
  DrmTabShownTracker t(/*active_in_strip=*/true, /*window_hidden=*/false);
  check(t.shown(), "shown_tracker: starts shown");
  check(!t.SetVisibilityHidden(false).has_value(),
        "shown_tracker: OCCLUDED (hidden=false) is no-op, stays shown");
  check(t.shown(), "shown_tracker: still shown after OCCLUDED");

  const auto hid = t.SetVisibilityHidden(true);
  check(hid.has_value() && !*hid && !t.shown(),
        "shown_tracker: HIDDEN transitions shown true->false");
  check(!t.SetVisibilityHidden(true).has_value(),
        "shown_tracker: repeat HIDDEN is no-op");

  check(!t.SetActiveInStrip(false).has_value() && !t.shown(),
        "shown_tracker: deactivating hidden tab is no-op");
  check(!t.SetActiveInStrip(true).has_value() && !t.shown(),
        "shown_tracker: activating tab in hidden window does NOT emit shown");

  const auto restored = t.SetVisibilityHidden(false);
  check(restored.has_value() && *restored && t.shown(),
        "shown_tracker: window restore emits shown=true for active tab");

  const auto deactivated = t.SetActiveInStrip(false);
  check(deactivated.has_value() && !*deactivated && !t.shown(),
        "shown_tracker: deactivating visible tab emits shown=false");
  check(!t.SetVisibilityHidden(true).has_value() && !t.shown(),
        "shown_tracker: hiding inactive tab is no-op");
  check(!t.SetVisibilityHidden(false).has_value() && !t.shown(),
        "shown_tracker: restoring window does not show inactive tab");

  DrmTabShownTracker dragged(/*active_in_strip=*/true, /*window_hidden=*/false);
  const auto detached = dragged.SetActiveInStrip(false);
  check(detached.has_value() && !*detached && !dragged.shown(),
        "shown_tracker: drag out of window A emits shown=false");
  const auto reattached = dragged.SetActiveInStrip(true);
  check(reattached.has_value() && *reattached && dragged.shown(),
        "shown_tracker: attach in window B emits shown=true");
}

void TestAdversarialPendingUnstartedBeforeUnloadCancelAndRetry() {
  // Real-order sequence: container leaves -> LoadUrlInChromium returns an
  // unstarted handle held by beforeunload (pending_leaving_unstarted_=true) ->
  // parked page fires spontaneous commit (dropped while leaving load is
  // pending) -> user cancels beforeunload -> user returns to in-site page ->
  // 2nd leaving load succeeds cleanly.
  SimulatedWiring w;
  const uint64_t n0 = w.NextNavId();
  w.StartAndThrottle(n0, kNetflix, false);
  w.Commit(n0, kNetflix, false, true);
  w.host()->FireActivated();
  check(w.containers_created() == 1, "adv5: 1st container active");

  w.defer_leaving_unstarted = true;
  w.host()->FireNavState(kLogin);
  check(w.leaving_loads() == 1, "adv5: 1st leaving load sent");
  check(w.IsChromiumPageNavigating(),
        "adv5: pending_unstarted keeps IsChromiumPageNavigating true");
  check(!w.tracker().IsNavigating(),
        "adv5: tracker in_flight_ stays empty before DidStartNavigation");

  // Parked page fires a spontaneous script commit while beforeunload is open.
  const uint64_t parked_commit = w.NextNavId();
  w.tracker().OnNavigationStarted(parked_commit);
  w.Commit(parked_commit, kNetflix, /*is_renderer_initiated=*/true,
           /*has_user_gesture=*/false);
  check(w.controller().state() == DrmTabState::kChromium,
        "adv5: parked spontaneous commit dropped, stays in Chromium");
  check(w.containers_created() == 1,
        "adv5: parked spontaneous commit did not spawn a 2nd container");

  // User cancels beforeunload: pending handle dies without DidStart/DidFinish.
  w.CancelPendingUnstartedLeavingLoad();
  check(!w.IsChromiumPageNavigating(),
        "adv5: IsChromiumPageNavigating clears after beforeunload cancel");

  // User navigates back to in-site page; container re-enters and leaves again.
  w.defer_leaving_unstarted = false;
  const uint64_t reenter = w.NextNavId();
  check(!w.StartAndThrottle(reenter, kNetflix, false),
        "adv5: user nav back to in-site proceeds");
  w.Commit(reenter, kNetflix, false, true);
  check(w.containers_created() == 2, "adv5: 2nd container created");
  w.host()->FireActivated();

  w.host()->FireNavState(kLogin);
  check(w.leaving_loads() == 2, "adv5: 2nd leaving load sent");
  w.Commit(w.last_leaving_nav_id(), kLogin, true, false);
  check(w.controller().state() == DrmTabState::kChromium,
        "adv5: 2nd leaving load committed cleanly in Chromium");
  check(!w.IsChromiumPageNavigating(),
        "adv5: idle after 2nd leaving load commit");
}

void TestAdversarialContainerNavigationPriorityVsRootFallback() {
  // Verifies production DrmTabSnapshotCanGoBack/Forward + GoBack/GoForward/
  // Reload/Stop semantics: in_container with internal history prioritizes
  // container; container root page falls back to Chromium back history
  // (std::nullopt) while explicitly returning false for forward (never
  // leaking parked Chromium page forward history), and Reload & Stop stay
  // routed to the active container.
  SimulatedWiring w;
  auto snapshot = [&]() -> DrmDisplaySnapshot {
    return BuildDrmDisplaySnapshot(w.controller().display_state(),
                                   std::nullopt);
  };

  // Outside container (kChromium): everything defers to Chromium.
  {
    const DrmDisplaySnapshot snap = snapshot();
    check(!DrmTabSnapshotCanGoBack(snap).has_value() &&
              !DrmTabSnapshotCanGoForward(snap).has_value(),
          "adv6: outside container can_go_back/forward return nullopt");
  }
  check(!w.controller().GoBack() && !w.controller().GoForward() &&
            !w.controller().Reload(false) && !w.controller().Stop(),
        "adv6: outside container commands return false");

  // Activate container with internal back & forward history.
  const uint64_t n0 = w.NextNavId();
  w.StartAndThrottle(n0, kNetflix, false);
  w.Commit(n0, kNetflix, false, true);
  w.host()->FireActivated();
  w.host()->FireNavState(kNetflix, /*can_go_back=*/true,
                         /*can_go_forward=*/true);
  {
    const DrmDisplaySnapshot snap = snapshot();
    check(DrmTabSnapshotCanGoBack(snap) == std::optional<bool>(true),
          "adv6: in_container with history can_go_back=true");
    check(DrmTabSnapshotCanGoForward(snap) == std::optional<bool>(true),
          "adv6: in_container with history can_go_forward=true");
  }
  check(w.controller().GoBack() && w.host()->go_back_calls() == 1,
        "adv6: GoBack handled inside container");
  check(w.controller().GoForward() && w.host()->go_forward_calls() == 1,
        "adv6: GoForward handled inside container");
  check(w.controller().Reload(true) && w.host()->reload_calls() == 1 &&
            w.host()->last_reload_bypass_cache(),
        "adv6: Reload(bypass_cache=true) handled inside container");
  check(w.controller().Stop() && w.host()->stop_calls() == 1,
        "adv6: Stop handled inside container");

  // Container root page (can_go_back=false, can_go_forward=false):
  // back falls back to Chromium history (nullopt), while forward explicitly
  // returns false so parked Chromium forward history never leaks; reload/stop
  // stay in container.
  w.host()->FireNavState(kNetflix, /*can_go_back=*/false,
                         /*can_go_forward=*/false);
  {
    const DrmDisplaySnapshot snap = snapshot();
    check(!DrmTabSnapshotCanGoBack(snap).has_value(),
          "adv6: container root page can_go_back returns nullopt for Chromium fallback");
    check(DrmTabSnapshotCanGoForward(snap) == std::optional<bool>(false),
          "adv6: container root page can_go_forward returns explicit false");
  }
  check(!w.controller().GoBack() && w.host()->go_back_calls() == 1,
        "adv6: root GoBack returns false for Chromium history fallback");
  check(!w.controller().GoForward() && w.host()->go_forward_calls() == 1,
        "adv6: root GoForward returns false for Chromium history fallback");
  check(w.controller().Reload(false) && w.host()->reload_calls() == 2 &&
            !w.host()->last_reload_bypass_cache(),
        "adv6: root Reload still handled by container");
  check(w.controller().Stop() && w.host()->stop_calls() == 2,
        "adv6: root Stop still handled by container");
}

void TestDisplaySnapshotCanGoBackForwardTruthTable() {
  // Full 2x2 truth table on directly constructed DrmDisplaySnapshot:
  // (in_container in {false, true}) x (can_go_back/forward in {false, true}).
  for (const bool in_container : {false, true}) {
    for (const bool can_nav : {false, true}) {
      DrmDisplaySnapshot snap;
      snap.in_container = in_container;
      snap.can_go_back = can_nav;
      snap.can_go_forward = can_nav;

      const std::optional<bool> back = DrmTabSnapshotCanGoBack(snap);
      const std::optional<bool> fwd = DrmTabSnapshotCanGoForward(snap);

      if (!in_container) {
        check(!back.has_value(),
              "truth table: in_container=false always returns nullopt for back");
        check(!fwd.has_value(),
              "truth table: in_container=false always returns nullopt for forward");
      } else {
        if (can_nav) {
          check(back == std::optional<bool>(true),
                "truth table: in_container=true, can_go_back=true -> true");
          check(fwd == std::optional<bool>(true),
                "truth table: in_container=true, can_go_forward=true -> true");
        } else {
          check(!back.has_value(),
                "truth table: in_container=true, can_go_back=false -> nullopt");
          check(fwd == std::optional<bool>(false),
                "truth table: in_container=true, can_go_forward=false -> false");
        }
      }
    }
  }
}

}  // namespace

int main() {
  TestInvariant4Path1_302RedirectBack();
  TestInvariant4Path2_PageInitiatedBounceBack();
  TestInvariant4Path3_UserCommandResetsBrakeAndUntrackedComesEarly();
  TestInvariant4Path4_PushStateWhileLeavingLoadInFlight();
  TestInvariant4Path5_BeforeUnloadDeferredThrottle();
  TestAdversarialHistoryBackFromContainerFirstPage();
  TestAdversarialDiscardedReloadAndRestoreDoNotInterruptContainer();
  TestAdversarialAsyncBeforeUnloadMarkLeavingLoad();
  TestAdversarialBeforeUnloadCancelledLeavingLoadDoesNotWedge();
  TestAdversarialLeavingLoadRejectsNonHttpSchemes();
  TestAdversarialPendingUnstartedBeforeUnloadCancelAndRetry();
  TestAdversarialContainerNavigationPriorityVsRootFallback();
  TestDisplaySnapshotCanGoBackForwardTruthTable();
  TestPlanDrmLeavingLoad();
  TestParkingMuteState();
  TestCookieConversion();
  TestProfileIdAndSnapshot();
  TestTabShownTracker();
  std::cout << "DRM_WIRING_POLICY_PASS checks=" << g_checks << "\n";
  return 0;
}
