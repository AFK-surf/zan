#!/usr/bin/env python3
"""Offline C++20 test of the Mixed DRM Tab controller in zan_drm_tab_controller.h
against a container and a browser that keep the contract of
zan_drm_container_host.h: what it asks of them, in which order, and what it
does when they refuse, answer late, crash, or call back while it is leaving.

Compiles and runs under `-std=c++20 -Wall -Wextra -Werror -Wunsafe-buffer-usage`
(with ASan/UBSan on POSIX) and with `<windows.h>`-style `min`/`max` macros
defined, so the headers stay clean in Windows translation units.
"""

from __future__ import annotations

import pathlib
import platform
import tempfile

from cpp_host_harness import (
    ZAN_DIR,
    compile_and_run as _compile_and_run,
    cxx_compiler,
    is_clang,
)

PROBE_SRC = r"""
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// What <windows.h> defines without NOMINMAX. The standard headers above come
// first, as they do in a Windows translation unit: libstdc++'s own headers do
// not survive these macros.
#define min(a, b) (((a) < (b)) ? (a) : (b))
#define max(a, b) (((a) > (b)) ? (a) : (b))
#include "chrome/browser/ui/zan/zan_drm_tab_controller.h"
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

// A canonical https URL, as the browser would hand it over.
DrmUrl Url(std::string_view host,
           std::string_view path = "/",
           std::string_view query = {}) {
  DrmUrl url;
  url.scheme = "https";
  url.host = std::string(host);
  url.path = std::string(path);
  url.query = std::string(query);
  url.spec = "https://" + url.host + url.path +
             (query.empty() ? std::string() : "?" + url.query);
  return url;
}

// Routing is off until someone turns it on; the tests of what it then does
// start from here.
DrmRoutingConfig Enabled() {
  DrmRoutingConfig config;
  config.enabled = true;
  return config;
}

const DrmUrl kNetflix = Url("www.netflix.com", "/browse");
const DrmUrl kNetflixWatch = Url("www.netflix.com", "/watch/1");
const DrmUrl kDisney = Url("www.disneyplus.com", "/home");
const DrmUrl kDisneyFilm = Url("www.disneyplus.com", "/video/1");
const DrmUrl kElsewhere = Url("example.com");
const DrmUrl kFilm = Url("www.youtube.com", "/watch", "v=FILM");

// What became of a host, kept apart from it so that it can be read after
// the host is deleted.
struct HostLog {
  int attach_calls = 0;
  int detach_calls = 0;
  // Calls this controller has no reason to make yet.
  int other_calls = 0;
  bool deleted = false;
  bool gone() const { return detach_calls > 0 || deleted; }
};

// A container that keeps the contract: it calls its delegate only when the
// test fires an event (never from inside a call made into it), never after
// DetachAndDestroy, and reads its own state after every delegate call
// returns, which the sanitizer turns into a failure if the controller deleted
// it inside that call.
class FakeHost final : public DrmContainerHost {
 public:
  FakeHost(bool refuse,
           std::shared_ptr<HostLog> log,
           std::function<void(std::string_view)> out)
      : log_(std::move(log)), out_(std::move(out)), refuse_(refuse) {}
  ~FakeHost() override { log_->deleted = true; }

  DrmContainerBackend backend() const override { return params.backend; }
  bool Attach(void* parent, const DrmContainerCreateParams& p,
              DrmContainerHostDelegate* delegate) override {
    ++attach_calls;
    ++log_->attach_calls;
    if (refuse_ || !parent) {
      return false;
    }
    params = p;
    delegate_ = delegate;
    out_("host.Attach");
    if (!delegate_) {
      return false;  // Detached from inside the call.
    }
    visible = p.initially_visible;
    return true;
  }
  void DetachAndDestroy() override {
    ++detach_calls;
    ++log_->detach_calls;
    delegate_ = nullptr;
    visible = false;
    out_("host.DetachAndDestroy");
  }
  void SetVisible(bool v) override {
    visible = v;
    out_("host.SetVisible");
  }
  void SetBounds(const DrmContainerBounds&) override { ++log_->other_calls; }
  void SetMuted(bool) override { ++log_->other_calls; }
  void Focus() override { ++log_->other_calls; }
  void Navigate(std::string_view) override { ++log_->other_calls; }
  void GoBack() override { ++log_->other_calls; }
  void GoForward() override { ++log_->other_calls; }
  void Reload(bool) override { ++log_->other_calls; }
  void Stop() override { ++log_->other_calls; }
  void SetZoomFactor(double) override { ++log_->other_calls; }
  bool IsAlive() const override { return delegate_ != nullptr; }

  bool attached() const { return delegate_ != nullptr; }

  // Events, as the platform's event loop would deliver them.
  void FireActivated() {
    if (delegate_) delegate_->OnDrmContainerActivated(params.generation);
    survived = detach_calls >= 0;
  }
  void FireActivationFailed() {
    if (delegate_) {
      delegate_->OnDrmContainerActivationFailed(params.generation, "load");
    }
    survived = detach_calls >= 0;
  }
  void FireCrashed() {
    if (delegate_) delegate_->OnDrmContainerCrashed(params.generation);
    survived = detach_calls >= 0;
  }
  void FireAddress(std::string_view spec, std::string_view title = "t") {
    DrmNavigationState state;
    state.url = std::string(spec);
    state.title = std::string(title);
    if (delegate_) delegate_->OnDrmNavigationStateChanged(state);
    survived = detach_calls >= 0;
  }
  void FireNavigated(const DrmUrl& url, std::string_view title = "t") {
    FireAddress(url.spec, title);
  }
  // What a container reports and this controller does not pass on yet.
  void FireTheRest() {
    if (delegate_) delegate_->OnDrmHostShortcut(DrmHostShortcut::kCloseTab);
    if (delegate_) delegate_->OnDrmContainerFocusChanged(true);
    if (delegate_) delegate_->OnDrmCookiesChanged("https://x/", {});
    survived = detach_calls >= 0;
  }

  DrmContainerCreateParams params;
  int attach_calls = 0;
  int detach_calls = 0;
  bool visible = false;
  bool survived = false;

 private:
  const std::shared_ptr<HostLog> log_;
  const std::function<void(std::string_view)> out_;
  const bool refuse_;
  DrmContainerHostDelegate* delegate_ = nullptr;
};

class FakeClient final : public DrmTabControllerClient {
 public:
  std::unique_ptr<DrmContainerHost> CreateDrmContainerHost(
      DrmContainerBackend) override {
    ++calls;
    if (no_engine) {
      Out("CreateDrmContainerHost");
      return nullptr;
    }
    logs.push_back(std::make_shared<HostLog>());
    auto host = std::make_unique<FakeHost>(
        refuse_attach, logs.back(),
        [this](std::string_view name) { Out(name); });
    hosts.push_back(host.get());
    Out("CreateDrmContainerHost");
    return host;
  }
  void* GetDrmNativeParentView() override {
    ++calls;
    return no_parent ? nullptr : &parent_token_;
  }
  DrmContainerBounds GetDrmContainerBounds() override {
    ++calls;
    ++bounds_reads;
    return bounds;
  }
  std::string GetDrmUserAgent(DrmContainerBackend) override {
    ++calls;
    return "UA";
  }
  void DeleteDrmContainerHostSoon(
      std::unique_ptr<DrmContainerHost> host) override {
    ++calls;
    graveyard.push_back(std::move(host));
    Out("DeleteDrmContainerHostSoon");
  }
  void ScheduleDrmActivationTimeout(uint64_t generation) override {
    ++calls;
    timeout_generation = generation;
    Out("ScheduleDrmActivationTimeout");
  }
  DrmUrl CanonicalizeDrmUrl(std::string_view url) override {
    ++calls;
    for (const DrmUrl* known :
         {&kNetflix, &kNetflixWatch, &kDisney, &kDisneyFilm, &kElsewhere,
          &kFilm}) {
      if (known->spec == url) {
        return *known;
      }
    }
    // As GURL does for an address that names no site.
    DrmUrl other;
    other.spec = std::string(url);
    return other;
  }
  void SetChromiumPageParked(bool p) override {
    ++calls;
    ++park_calls;
    parked = p;
    parks += p ? 1 : 0;
    if (p) {
      heading = DrmUrl{};  // A parked page stops loading.
      user_navigating = false;
    }
    Out("SetChromiumPageParked");
  }
  bool IsChromiumPageNavigating() override {
    ++calls;
    return !heading.spec.empty();
  }
  void LoadUrlInChromium(const DrmUrl& url) override {
    ++calls;
    check(!parked, "Chromium's page is sent nowhere while it is parked");
    loaded.push_back(url);
    heading = url;
    Out("LoadUrlInChromium");
    check(url == loaded.back(),
          "What a call was given is still what it was given when it returns");
  }
  // The user starts a navigation of Chromium's page that has not committed.
  void UserNavigates(const DrmUrl& url) {
    heading = url;
    user_navigating = user_took_over = true;
  }
  // Where Chromium's page is, or is on its way to.
  const DrmUrl& chromium_at() const {
    return heading.spec.empty() ? committed : heading;
  }
  void ShowDrmPrompt(const DrmPromptRequest& request) override {
    ++calls;
    prompt = request;
    prompt_shown = true;
    Out("ShowDrmPrompt");
    // The controller handed over a copy, not something a call back into it
    // can change under the browser.
    check(request.prompt_id == prompt.prompt_id && request.url == prompt.url,
          "What a call was given is still what it was given when it returns");
  }
  void HideDrmPrompt() override {
    ++calls;
    prompt_shown = false;
    Out("HideDrmPrompt");
  }
  void OnDrmDisplayStateChanged() override {
    ++calls;
    ++display_changes;
    if (read_display) {
      seen = read_display();
    }
    Out("OnDrmDisplayStateChanged");
  }

  FakeHost* host() const { return hosts.empty() ? nullptr : hosts.back(); }
  // Every call that may come back into the controller ends here. The
  // `hook_at`-th one runs `hook`, once.
  void Out(std::string_view name) {
    out_names.insert(std::string(name));
    trace.push_back(std::string(name));
    if (on_every) {
      on_every(name);
    }
    const bool now = out_calls++ == hook_at || name == hook_on;
    if (now && hook) {
      const auto run = std::move(hook);
      hook = nullptr;
      run();
    }
  }
  int attaches() const {
    int n = 0;
    for (const auto& log : logs) {
      n += log->attach_calls;
    }
    return n;
  }
  int hosts_left() const {
    int n = 0;
    for (const auto& log : logs) {
      n += log->gone() ? 0 : 1;
    }
    return n;
  }

  int out_calls = 0;
  int hook_at = -1;
  std::string hook_on;
  // What the tab displayed when the browser was last told to look.
  std::function<DrmTabDisplayState()> read_display;
  DrmTabDisplayState seen;
  // What the tab was last told about itself.
  bool tab_shown = true;
  bool tab_closed = false;
  // Chromium's page: its last commit, the navigation under way if any and
  // whether the user started it, and where the tab's latest move says the
  // tab is (kept only by the tests that say so).
  DrmUrl committed;
  DrmUrl heading;
  bool user_navigating = false;
  bool user_took_over = false;
  bool track_address = false;
  DrmUrl tab_at;
  std::vector<DrmUrl> loaded;
  int parks = 0;
  std::function<void()> hook;
  std::function<void(std::string_view)> on_every;
  std::set<std::string> out_names;
  std::vector<std::string> trace;
  std::vector<std::shared_ptr<HostLog>> logs;

  bool no_engine = false;
  bool no_parent = false;
  bool refuse_attach = false;
  DrmContainerBounds bounds{10, 20, 1280, 720, 2.0f, 12};
  int calls = 0;
  int bounds_reads = 0;
  int park_calls = 0;
  int display_changes = 0;
  bool parked = false;
  bool prompt_shown = false;
  uint64_t timeout_generation = 0;
  DrmPromptRequest prompt;
  std::vector<FakeHost*> hosts;
  std::vector<std::unique_ptr<DrmContainerHost>> graveyard;

 private:
  int parent_token_ = 0;
};

std::unique_ptr<DrmTabController> Tab(FakeClient& client,
                                      bool is_otr = false,
                                      DrmRoutingConfig config = Enabled(),
                                      bool shown = true) {
  client.tab_shown = shown;
  return std::make_unique<DrmTabController>(&client, DrmPlatform::kMacOS, true,
                                            is_otr, "profile-a",
                                            std::move(config), shown);
}

// The browser navigates the tab's Chromium page to `url`.
void Go(DrmTabController& tab, const DrmUrl& url) {
  tab.OnChromiumNavigationCommitted(url, DrmNavigationSource::kBrowser);
}

// Chromium's page commits `url` in a tab whose addresses the test follows.
void Commit(FakeClient& client, DrmTabController& tab, const DrmUrl& url) {
  client.committed = client.tab_at = url;
  client.heading = DrmUrl{};
  client.user_navigating = client.user_took_over = false;
  Go(tab, url);
}

// A normal-Profile tab that is in the container on Netflix.
std::unique_ptr<DrmTabController> InContainer(FakeClient& client) {
  auto tab = Tab(client);
  Go(*tab, kNetflix);
  client.host()->FireActivated();
  check(tab->state() == DrmTabState::kSystemContainer &&
            tab->display_state().in_container && client.host()->attached(),
        "setup: the tab is in the container");
  return tab;
}

void TestOrdinaryTabsTouchNothing() {
  FakeClient off;
  auto untouched = Tab(off, false, DrmRoutingConfig{});
  for (const DrmUrl& url : {kNetflix, kFilm, kElsewhere}) {
    Go(*untouched, url);
    untouched->OnEmePlaybackFailure(untouched->navigation_serial());
    untouched->OnUserRequestContainer();
    untouched->OnTabShownChanged(false);
    untouched->OnTabShownChanged(true);
  }
  untouched->OnTabClosed();
  check(off.calls == 0 && off.hosts.empty() && !untouched->has_host(),
        "Off by default: not one call reaches the browser or a container");
  untouched.reset();
  check(off.calls == 0, "...nor when the tab's controller is destroyed");

  FakeClient on;
  auto plain = Tab(on);
  Go(*plain, kElsewhere);
  plain->OnTabShownChanged(false);
  plain->OnTabClosed();
  plain.reset();
  check(on.calls == 0 && on.hosts.empty(),
        "Turned on: a tab on an ordinary site still touches nothing");
}

void TestActivation() {
  FakeClient client;
  auto tab = Tab(client);
  Go(*tab, kNetflix);
  FakeHost* host = client.host();
  check(host && tab->has_host() && tab->state() == DrmTabState::kActivating &&
            client.parked && client.park_calls == 1 &&
            client.timeout_generation != 0,
        "Activation parks Chromium's page and sets a deadline");
  check(!tab->display_state().in_container &&
            tab->display_state().activating &&
            tab->display_state().backend ==
                DrmContainerBackend::kWebKitFairPlay &&
            client.display_changes == 1,
        "Until the container has a page the tab still shows Chromium's, "
        "marked as switching");

  check(host->attach_calls == 1 && host->attached() &&
            host->params.initial_url == kNetflix.spec &&
            host->params.initial_cookies.empty() &&
            host->params.storage.persistent &&
            host->params.storage.profile_storage_id == "profile-a" &&
            host->params.user_agent == "UA" &&
            host->params.bounds == client.bounds &&
            !host->params.initially_muted && !host->params.initially_visible &&
            host->params.generation == client.timeout_generation,
        "The container starts hidden and unmuted, in the Profile's own "
        "store, with no cookie of the Profile's");

  host->FireNavigated(kNetflix, "");
  check(client.display_changes == 1 && !host->visible &&
            !tab->display_state().in_container,
        "The first address alone does not show the container");
  host->FireActivated();
  check(tab->state() == DrmTabState::kSystemContainer && host->visible &&
            tab->display_state().in_container &&
            tab->display_state().backend ==
                DrmContainerBackend::kWebKitFairPlay &&
            !tab->display_state().activating &&
            tab->display_state().navigation.url == kNetflix.spec &&
            client.display_changes == 2 && host->survived,
        "Activated: shown, and the tab shows the container's page");
  host->FireNavigated(kNetflix, "Home");
  check(tab->display_state().navigation.title == "Home" &&
            client.display_changes == 3,
        "A new title reaches the tab's display");

  const int calls = client.calls;
  host->FireTheRest();
  client.bounds.width = 555;
  tab->OnTabShownChanged(true);
  check(client.calls == calls && client.bounds_reads == 1 &&
            client.logs[0]->other_calls == 0 && host->survived,
        "Shortcuts, focus and cookies a container reports go nowhere yet; "
        "the container is never focused, muted, moved, or navigated");
}

// A tab that is created in the background says so when it is created.
void TestBackgroundTab() {
  FakeClient client;
  auto tab = Tab(client, false, Enabled(), /*shown=*/false);
  Go(*tab, kNetflix);
  client.host()->FireActivated();
  check(!client.host()->visible && tab->display_state().in_container &&
            client.out_names.count("host.SetVisible") == 0,
        "A container activated in a background tab is never shown");
  client.tab_shown = true;
  tab->OnTabShownChanged(true);
  check(client.host()->visible, "...until the tab is");
  tab->OnTabShownChanged(false);
  check(!client.host()->visible, "A tab that is not shown hides it again");
}

void TestIncognitoStore() {
  FakeClient client;
  auto tab = Tab(client, /*is_otr=*/true);
  Go(*tab, kNetflix);
  FakeHost* host = client.host();
  check(host->attach_calls == 1 &&
            host->params.initial_cookies.empty() &&
            !host->params.storage.persistent &&
            host->params.storage.profile_storage_id.empty(),
        "Incognito gets no Profile cookie and no persistent store");
}

void TestActivationThatNeverHappens() {
  {
    FakeClient client;
    client.no_engine = true;
    auto tab = Tab(client);
    Go(*tab, kNetflix);
    check(tab->state() == DrmTabState::kChromium && !tab->has_host() &&
              client.park_calls == 0 &&
              tab->display_state().last_fallback_reason ==
                  DrmFallbackReason::kActivationFailed,
          "No system engine: the tab stays in Chromium, its page untouched");
    Go(*tab, kNetflixWatch);
    check(client.hosts.empty() && tab->state() == DrmTabState::kChromium,
          "...and the site is not tried again on the next page");
  }
  for (const bool no_parent : {false, true}) {
    FakeClient client;
    client.refuse_attach = !no_parent;
    client.no_parent = no_parent;
    auto tab = Tab(client);
    Go(*tab, kNetflix);
    FakeHost* host = client.host();
    check(tab->state() == DrmTabState::kChromium && !tab->has_host() &&
              host->attach_calls == (no_parent ? 0 : 1) &&
              host->detach_calls == 1 && client.graveyard.size() == 1 &&
              !client.parked && client.park_calls == 2,
          "A refused attach, or no parent view, is settled at once: the host "
          "is released and Chromium's page is back");
    Go(*tab, kNetflix);
    check(client.hosts.size() == 1, "...with no retry loop");
  }
  {
    FakeClient client;
    auto tab = Tab(client);
    Go(*tab, kNetflix);
    FakeHost* host = client.host();
    tab->OnDrmActivationTimeout(client.timeout_generation - 1);
    check(tab->state() == DrmTabState::kActivating && host->attached(),
          "A timeout for an older activation is ignored");
    tab->OnDrmActivationTimeout(client.timeout_generation);
    check(tab->state() == DrmTabState::kChromium && !host->attached() &&
              !client.parked,
          "A container that reports nothing in time is given up on");
    host->FireActivated();
    tab->OnDrmContainerActivated(host->params.generation);
    check(tab->state() == DrmTabState::kChromium && !tab->has_host(),
          "Its late success changes nothing");
  }
  {
    FakeClient client;
    auto tab = Tab(client);
    Go(*tab, kNetflix);
    client.host()->FireActivationFailed();
    check(tab->state() == DrmTabState::kChromium && !client.parked &&
              client.host()->survived && client.host()->detach_calls == 1,
          "A failure reported by the container ends the same way");
    tab->OnDrmActivationTimeout(client.timeout_generation);
    check(client.host()->detach_calls == 1 && client.graveyard.size() == 1,
          "...and the timeout that follows finds nothing to do");
  }
}

void TestLeavingFromInsideACallback() {
  FakeClient client;
  auto tab = InContainer(client);
  FakeHost* host = client.host();
  const int changes = client.display_changes;
  host->FireNavigated(kNetflixWatch);
  check(tab->state() == DrmTabState::kSystemContainer &&
            client.display_changes == changes + 1,
        "Navigating inside the site stays in the container");
  host->FireNavigated(kElsewhere);
  check(tab->state() == DrmTabState::kChromium && !tab->has_host() &&
            !host->attached() && host->detach_calls == 1 && host->survived &&
            client.graveyard.size() == 1 && !client.parked &&
            !tab->display_state().in_container &&
            tab->display_state().navigation == DrmNavigationState{} &&
            tab->display_state().last_fallback_reason ==
                DrmFallbackReason::kNavigatedAway,
        "Leaving the site inside the container's own callback detaches it "
        "there, deletes it later, and gives Chromium's page back");
  host->FireNavigated(kNetflix);
  host->FireCrashed();
  DrmNavigationState late;
  late.url = kNetflix.spec;
  late.title = "late";
  tab->OnDrmNavigationStateChanged(late);
  check(tab->state() == DrmTabState::kChromium &&
            tab->display_state().navigation == DrmNavigationState{},
        "A detached container is never heard again");

  // The tab's controller destroyed from inside a callback.
  FakeClient closer;
  auto doomed = InContainer(closer);
  FakeHost* doomed_host = closer.host();
  closer.hook_on = "OnDrmDisplayStateChanged";
  closer.hook = [&doomed] { doomed.reset(); };
  doomed_host->FireNavigated(kNetflix, "Home");
  check(!doomed && doomed_host->survived && !doomed_host->attached() &&
            closer.graveyard.size() == 1,
        "Destroying the controller from a notification detaches the host, "
        "which outlives the call");
}

// A container the tab should no longer have is not heard, even before it
// has been destroyed.
void TestAHostThatIsNoLongerTheTabsIsNotHeard() {
  for (const DrmUrl* next : {&kElsewhere, &kDisney}) {
    FakeClient client;
    auto tab = Tab(client);
    Go(*tab, kNetflix);
    FakeHost* first = client.host();
    // While the container is being shown the tab is taken elsewhere, and
    // the container, not destroyed yet, reports a page of its own.
    client.hook_on = "host.SetVisible";
    client.hook = [&] {
      Go(*tab, *next);
      check(first->attached(), "setup: the first container is still there");
      first->FireNavigated(kNetflixWatch, "late");
      first->FireActivated();
    };
    first->FireActivated();
    const bool another = next == &kDisney;
    check(!first->attached() &&
              tab->state() == (another ? DrmTabState::kActivating
                                       : DrmTabState::kChromium) &&
              tab->display_state().navigation.title.empty() &&
              tab->display_state().navigation.url ==
                  (another ? kDisney.spec : std::string()) &&
              !tab->display_state().in_container,
          "What a container reports after the tab moved on reaches neither "
          "the display nor the state of the tab");
  }
}

// An address that names no site says nothing about where the tab is.
void TestAnAddressThatIsNoPage() {
  for (const char* spec : {"", "about:blank"}) {
    FakeClient client;
    auto tab = InContainer(client);
    const int changes = client.display_changes;
    client.host()->FireAddress(spec);
    check(tab->state() == DrmTabState::kSystemContainer &&
              client.host()->attached() && client.host()->visible &&
              tab->display_state().navigation.url == spec &&
              client.display_changes == changes + 1,
          "An empty or blank address is displayed and the tab stays in its "
          "container");
    client.host()->FireNavigated(kNetflixWatch);
    check(tab->state() == DrmTabState::kSystemContainer,
          "...and the site's next page is still the container's");
  }
}

void TestCrashDoesNotLoop() {
  FakeClient client;
  auto tab = InContainer(client);
  FakeHost* host = client.host();
  host->FireNavigated(kNetflixWatch);
  host->FireCrashed();
  check(tab->state() == DrmTabState::kChromium && !host->attached() &&
            host->survived && !client.parked &&
            tab->display_state().last_fallback_reason ==
                DrmFallbackReason::kContainerCrashed,
        "A crash returns the tab to Chromium's page");
  Go(*tab, kNetflixWatch);
  Go(*tab, kNetflix);
  check(client.hosts.size() == 1 && tab->state() == DrmTabState::kChromium,
        "Chromium loading the page creates no second container");
  tab->OnUserRequestContainer();
  check(client.hosts.size() == 2 && tab->state() == DrmTabState::kActivating,
        "The user can ask for it again");
}

// Another dedicated site is another container: the tab goes through Chromium
// and the new container starts at that site.
void TestAnotherSiteGetsItsOwnContainer() {
  FakeClient client;
  auto tab = InContainer(client);
  FakeHost* netflix = client.host();
  tab->OnChromiumNavigationCommitted(kDisney, DrmNavigationSource::kPage);
  tab->OnChromiumNavigationCommitted(kElsewhere, DrmNavigationSource::kPage);
  check(netflix->attached() && client.hosts.size() == 1 &&
            tab->display_state().in_container,
        "The parked page going somewhere by itself leaves the container be");

  netflix->FireNavigated(kDisney);
  check(!netflix->attached() && !tab->has_host() && !client.parked &&
            tab->state() == DrmTabState::kChromium,
        "The container going to another dedicated site hands the tab back "
        "to Chromium");
  const size_t calls = client.trace.size();
  Go(*tab, kDisney);
  FakeHost* disney = client.host();
  disney->FireActivated();
  check(disney != netflix && client.parked && disney->visible &&
            disney->params.initial_url == kDisney.spec &&
            std::count(client.trace.begin() + static_cast<std::ptrdiff_t>(calls),
                       client.trace.end(), "host.SetVisible") == 1,
        "Chromium committing it starts that site's container, which is told "
        "once to show, when it has its page");

  Go(*tab, kElsewhere);
  check(tab->state() == DrmTabState::kChromium && !disney->attached() &&
            !client.parked,
        "The browser committing an ordinary page takes the tab out");
}

void TestSwitches() {
  for (const int which : {0, 1, 2}) {
    FakeClient client;
    auto tab = InContainer(client);
    FakeHost* host = client.host();
    if (which == 0) {
      tab->OnConfigChanged(DrmRoutingConfig{});
    } else if (which == 1) {
      tab->OnRuntimeUnavailable();
    } else {
      tab->OnUserSwitchToChromium();
    }
    check(tab->state() == DrmTabState::kChromium && !host->attached() &&
              !client.parked && !tab->display_state().in_container,
          "The master switch, a system engine that went away, and the user "
          "each take the tab out at once");
  }
}

void TestSwitchingMark() {
  check(kDrmActivationTimeoutSec >= 20,
        "The activation deadline outlasts a cold system engine");
  FakeClient client;
  auto tab = Tab(client);
  Go(*tab, kNetflix);
  check(tab->display_state().activating && client.display_changes == 1,
        "A switch is announced once");
  Go(*tab, kDisney);
  check(tab->display_state().activating && client.display_changes == 2 &&
            tab->display_state().navigation.url == kDisney.spec,
        "Starting over at a new address keeps the mark and says only that "
        "the address changed");
  tab->OnDrmActivationTimeout(client.timeout_generation);
  check(!tab->display_state().activating &&
            !tab->display_state().in_container &&
            tab->display_state().last_fallback_reason ==
                DrmFallbackReason::kActivationFailed &&
            client.display_changes == 3,
        "A switch that times out takes the mark down and says why");

  FakeClient none;
  none.no_engine = true;
  auto stays = Tab(none);
  Go(*stays, kNetflix);
  check(!stays->display_state().activating && none.display_changes == 1,
        "Without a system engine the tab is never marked as switching");
}

// The browser's side outlives the controller, which calls it for the last
// time from its own destructor.
void TestTabCloseAndLifetime() {
  FakeClient client;
  auto tab = InContainer(client);
  FakeHost* host = client.host();
  const int changes = client.display_changes;
  tab->OnTabClosed();
  check(!host->attached() && !tab->has_host() && client.graveyard.size() == 1 &&
            client.parked && client.display_changes == changes,
        "Closing the tab destroys the container and touches nothing else");
  tab.reset();
  check(host->detach_calls == 1, "...once");

  FakeClient owner;
  auto owned = InContainer(owner);
  FakeHost* last = owner.host();
  const int parks = owner.park_calls;
  const int shown = owner.display_changes;
  owned.reset();
  check(last->detach_calls == 1 && owner.graveyard.size() == 1 &&
            owner.trace.back() == "DeleteDrmContainerHostSoon" &&
            owner.park_calls == parks && owner.display_changes == shown,
        "Destroyed without being closed: the container is detached and "
        "handed to the browser, which is told nothing else");
  const int calls = owner.calls;
  last->FireNavigated(kElsewhere);
  last->FireCrashed();
  check(owner.calls == calls,
        "...and nothing reaches the browser once the controller is gone");
}

// What the browser is asked to do after `choice` is made on a film's prompt
// and the tab then goes on to a second film that fails.
std::vector<std::string> AfterChoice(DrmPromptChoice choice, DrmTabState* state) {
  FakeClient client;
  auto tab = Tab(client);
  Go(*tab, kFilm);
  tab->OnEmePlaybackFailure(tab->navigation_serial());
  tab->OnPromptDecision(choice, client.prompt.prompt_id);
  *state = tab->state();
  if (tab->has_host()) {
    client.host()->FireActivated();
    tab->OnUserSwitchToChromium();
  }
  Go(*tab, Url("www.youtube.com", "/watch", "v=OTHER"));
  tab->OnEmePlaybackFailure(tab->navigation_serial());
  client.trace.push_back(client.prompt_shown ? "asks again" : "silent");
  return client.trace;
}

void TestPrompts() {
  FakeClient client;
  auto tab = Tab(client);
  Go(*tab, kFilm);
  check(client.calls == 0, "A YouTube video in Chromium touches nothing");
  tab->OnEmePlaybackFailure(tab->navigation_serial() - 1);
  check(!client.prompt_shown, "A failure from an older document is dropped");
  tab->OnEmePlaybackFailure(tab->navigation_serial());
  check(client.prompt_shown && client.prompt.url == kFilm &&
            client.prompt.prompt_id != 0 && client.hosts.empty() &&
            tab->state() == DrmTabState::kPromptPending,
        "A failed film shows the prompt and creates nothing");
  tab->OnPromptDecision(DrmPromptChoice::kThisFilmOnly,
                        client.prompt.prompt_id + 1);
  check(client.prompt_shown && client.hosts.empty(),
        "An answer to another prompt is ignored");
  tab->OnPromptDecision(DrmPromptChoice::kThisFilmOnly,
                        client.prompt.prompt_id);
  check(!client.prompt_shown && client.hosts.size() == 1 &&
            tab->state() == DrmTabState::kActivating,
        "Accepting hides the prompt and activates");

  DrmTabState film, always, not_now, never;
  const auto this_film = AfterChoice(DrmPromptChoice::kThisFilmOnly, &film);
  check(AfterChoice(DrmPromptChoice::kAutoSwitchProtectedFilms, &always) ==
                this_film &&
            always == film && film == DrmTabState::kActivating &&
            this_film.back() == "asks again",
        "Nothing is saved yet: \"always\" is \"this film only\", and the "
        "next film asks again");
  const auto dismissed =
      AfterChoice(DrmPromptChoice::kDismissForSession, &not_now);
  check(AfterChoice(DrmPromptChoice::kNeverForDomain, &never) == dismissed &&
            never == not_now && not_now == DrmTabState::kChromium,
        "...and \"never for this site\" is \"not now\"");
}

// Leaving a container for an address Chromium's page is not at.
void TestLeavingLoadsTheAddress() {
  for (const int how : {0, 1, 2, 3, 4}) {
    FakeClient client;
    auto tab = InContainer(client);
    client.host()->FireNavigated(kNetflixWatch);
    const DrmUrl* to = &kNetflixWatch;
    if (how == 0) {
      client.host()->FireNavigated(kElsewhere);
      to = &kElsewhere;
    } else if (how == 1) {
      client.host()->FireCrashed();
    } else if (how == 2) {
      tab->OnUserSwitchToChromium();
    } else if (how == 3) {
      tab->OnConfigChanged(DrmRoutingConfig{});
    } else {
      tab->OnRuntimeUnavailable();
    }
    const auto unpark = std::find(client.trace.rbegin(), client.trace.rend(),
                                  "SetChromiumPageParked");
    check(client.loaded == std::vector<DrmUrl>{*to} && !client.parked &&
              client.trace.back() != "SetChromiumPageParked" &&
              std::find(client.trace.rbegin(), unpark, "LoadUrlInChromium") !=
                  unpark,
          "Walking off the site, a crash, the user, the switch, and a system "
          "engine that went away each send Chromium's page, once it is "
          "unparked, to where the container was");
    Go(*tab, *to);
    tab->OnTabShownChanged(true);
    check(client.loaded.size() == 1, "...once");
  }
  {
    FakeClient client;
    auto tab = InContainer(client);
    Go(*tab, kElsewhere);
    check(tab->state() == DrmTabState::kChromium && client.loaded.empty(),
          "Chromium committing another page takes the tab out with no load: "
          "its page is already there");
  }
  {
    FakeClient client;
    auto tab = InContainer(client);
    client.host()->FireNavigated(kNetflixWatch);
    tab->OnTabClosed();
    tab.reset();
    FakeClient other;
    auto failing = Tab(other);
    Go(*failing, kNetflix);
    other.host()->FireNavigated(kNetflixWatch);
    other.host()->FireNavigated(kNetflix);
    failing->OnDrmActivationTimeout(other.timeout_generation);
    check(client.loaded.empty() && other.loaded.empty() &&
              other.calls > 0 && !other.parked,
          "A closed tab loads nothing, and neither does a container that "
          "fails at the address it was started at: Chromium's page is there");
  }
  {
    FakeClient client;
    auto tab = Tab(client);
    Go(*tab, kNetflix);
    client.host()->FireNavigated(kNetflixWatch);
    tab->OnDrmActivationTimeout(client.timeout_generation);
    check(client.loaded == std::vector<DrmUrl>{kNetflixWatch},
          "A container that moved on before it had shown a page and then "
          "failed: Chromium's page is sent to where it had got to");
    FakeClient moved;
    auto gone = Tab(moved);
    Go(*gone, kNetflix);
    moved.host()->FireNavigated(kNetflixWatch);
    Go(*gone, kElsewhere);
    check(gone->state() == DrmTabState::kChromium && moved.loaded.empty(),
          "...but not when Chromium committing another page is what took "
          "the tab out");
  }
}

// Between leaving a container and Chromium's page getting to where the tab
// went, that page is still the one the tab left.
void TestThePageTheTabLeftDoesNotSpeakForIt() {
  for (const DrmUrl* left_for : {&kDisney, &kElsewhere}) {
    FakeClient client;
    auto tab = InContainer(client);
    client.host()->FireNavigated(*left_for);
    // The Netflix page, unparked a moment ago, replaces its own address.
    tab->OnChromiumNavigationCommitted(kNetflixWatch,
                                       DrmNavigationSource::kPage);
    tab->OnChromiumNavigationCommitted(kNetflix, DrmNavigationSource::kPage);
    check(tab->state() == DrmTabState::kChromium && client.hosts.size() == 1 &&
              !client.parked && client.loaded == std::vector<DrmUrl>{*left_for},
          "What the old page commits by itself while Chromium is on its way "
          "elsewhere does not take the tab back into a container, and does "
          "not stop the load");
    if (left_for == &kDisney) {
      tab->OnUserRequestContainer();
      check(client.hosts.size() == 2 &&
                client.host()->params.initial_url == kDisney.spec,
            "...the tab is still where it went");
      tab->OnDrmActivationTimeout(client.timeout_generation);
      check(client.loaded == std::vector<DrmUrl>{kDisney, kDisney},
            "...and the load is still owed");
    }
    Go(*tab, *left_for);
    tab->OnChromiumNavigationCommitted(kFilm, DrmNavigationSource::kPage);
    tab->OnEmePlaybackFailure(tab->navigation_serial());
    check(client.prompt_shown,
          "Once Chromium has got there, what the page commits by itself is "
          "the tab moving again");
  }
}

// The user's own navigation of Chromium's page is newer than what a
// container left behind.
void TestTheUsersNavigationWins() {
  {
    // Typed in the address bar, not committed yet, and the container crashes.
    FakeClient client;
    auto tab = InContainer(client);
    client.host()->FireNavigated(kNetflixWatch);
    client.UserNavigates(Url("example.org"));
    client.host()->FireCrashed();
    check(tab->state() == DrmTabState::kChromium && !client.parked &&
              client.loaded.empty(),
          "A navigation of the user's under way when the tab leaves its "
          "container is not replaced");
    client.user_navigating = false;  // Stopped before it committed.
    tab->OnTabShownChanged(false);
    tab->OnTabShownChanged(true);
    check(client.loaded.empty(),
          "...and when it is given up, nothing is loaded in its place later");
  }
  for (const char* during : {"host.DetachAndDestroy", "SetChromiumPageParked"}) {
    // Committed while the container was being taken down.
    FakeClient client;
    auto tab = InContainer(client);
    client.hook_on = during;
    client.hook = [&] { Go(*tab, Url("example.org")); };
    client.host()->FireNavigated(kElsewhere);
    check(tab->state() == DrmTabState::kChromium && client.loaded.empty(),
          "Chromium committed somewhere newer before the address the "
          "container left for was loaded: the older one is not loaded over "
          "it");
  }
  {
    // Sent to a third site's container while the second was being left.
    FakeClient client;
    auto tab = InContainer(client);
    client.hook_on = "host.DetachAndDestroy";
    client.hook = [&] { Go(*tab, Url("www.max.com")); };
    client.host()->FireNavigated(kDisney);
    check(tab->state() == DrmTabState::kActivating && client.loaded.empty(),
          "In a container again before the address was loaded: Chromium is "
          "not sent anywhere under it");
  }
}

// A site whose container is never signed in: it is sent to a sign-in page
// on another host, Chromium loads that page, and the tab is sent back to
// the site, by a redirect or by the page's script. Whatever the browser
// calls the load the tab asked for, it stops at the limit.
void TestASignInRoundTripWithNoEnd() {
  const auto commit = [](FakeClient& client, DrmTabController& tab,
                         const DrmUrl& url, DrmNavigationSource source) {
    client.heading = DrmUrl{};
    client.user_navigating = false;
    tab.OnChromiumNavigationCommitted(url, source);
  };
  for (const bool is_otr : {false, true}) {
    for (const DrmNavigationSource said :
         {DrmNavigationSource::kLeavingLoad, DrmNavigationSource::kBrowser}) {
      for (const int way : {0, 1, 2}) {
        const bool by_script = way == 1;
        const bool old_page_first = way == 2;
        FakeClient client;
        auto tab = Tab(client, is_otr);
        Go(*tab, kNetflix);
        int rounds = 0;
        while (rounds < 2 * kDrmContainerLeftByItselfLimit &&
               tab->has_host()) {
          ++rounds;
          client.host()->FireActivated();
          client.host()->FireNavigated(kElsewhere);
          check(!tab->has_host() && client.loaded.back() == kElsewhere,
                "setup: the tab left the container for the sign-in page");
          if (old_page_first) {
            // The page the tab left, unparked, commits by itself (a timer's
            // `pushState`) before the load does.
            tab->OnChromiumNavigationCommitted(kNetflix,
                                               DrmNavigationSource::kPage);
          }
          if (by_script) {
            commit(client, *tab, kElsewhere, said);
            commit(client, *tab, kNetflix, DrmNavigationSource::kPage);
          } else {
            commit(client, *tab, kNetflix, said);
          }
        }
        check(rounds == kDrmContainerLeftByItselfLimit &&
                  client.hosts.size() == kDrmContainerLeftByItselfLimit &&
                  tab->state() == DrmTabState::kChromium &&
                  client.hosts_left() == 0 && !client.parked &&
                  tab->display_state().last_fallback_reason ==
                      DrmFallbackReason::kContainerKeptLeaving,
              "A sign-in round trip with no end stops at the limit: the tab "
              "stays in Chromium on the site, in a normal and an incognito "
              "tab, also when the browser does not say which load was the "
              "tab's");
        Go(*tab, kElsewhere);
        Go(*tab, kNetflix);
        check(!tab->has_host(), "...also when the user navigates back to it");
        tab->OnUserRequestContainer();
        check(tab->has_host(), "...until the user asks for the container");
      }
    }
  }
  // The user's own navigation was under way each time, so no load was sent
  // for the tab: what commits is the user's, whatever the browser calls it.
  FakeClient client;
  auto tab = Tab(client);
  Go(*tab, kNetflix);
  for (int round = 0; round < 2 * kDrmContainerLeftByItselfLimit; ++round) {
    client.host()->FireActivated();
    client.UserNavigates(kNetflix);
    client.host()->FireNavigated(kElsewhere);
    check(!tab->has_host() && client.loaded.empty(),
          "setup: the tab left the container and nothing was loaded for it");
    commit(client, *tab, kNetflix, DrmNavigationSource::kLeavingLoad);
  }
  check(tab->has_host() &&
            client.hosts.size() == 2 * kDrmContainerLeftByItselfLimit + 1,
        "A navigation is not the tab's own load when none was sent: the "
        "user who goes back to the site each time has the container each "
        "time");

  // A browser that reports the tab's own load as the page's (it goes out
  // as a page's navigation would) has it dropped. The loop does not run on.
  FakeClient wrong;
  auto misreported = Tab(wrong);
  Go(*misreported, kNetflix);
  for (int round = 0;
       round < 2 * kDrmContainerLeftByItselfLimit && misreported->has_host();
       ++round) {
    wrong.host()->FireActivated();
    wrong.host()->FireNavigated(kElsewhere);
    commit(wrong, *misreported, kElsewhere, DrmNavigationSource::kPage);
    commit(wrong, *misreported, kNetflix, DrmNavigationSource::kPage);
  }
  check(!misreported->has_host() &&
            wrong.hosts.size() <= kDrmContainerLeftByItselfLimit,
        "The tab's load reported as the page's own does not make the round "
        "trip endless");

  // Only the first navigation after the load was sent is taken for it.
  FakeClient other;
  auto second = Tab(other);
  Go(*second, kNetflix);
  for (int round = 0; round < 2 * kDrmContainerLeftByItselfLimit; ++round) {
    other.host()->FireActivated();
    other.host()->FireNavigated(kElsewhere);
    commit(other, *second, kElsewhere, DrmNavigationSource::kBrowser);
    commit(other, *second, kNetflix, DrmNavigationSource::kBrowser);
  }
  check(second->has_host(),
        "The user who navigates back after the tab's load committed starts "
        "the count again");
}

// A load that was sent and never committed is still owed.
void TestALoadThatNeverCommittedIsStillOwed() {
  FakeClient client;
  auto tab = InContainer(client);
  client.host()->FireNavigated(kDisney);
  check(client.loaded == std::vector<DrmUrl>{kDisney} &&
            tab->state() == DrmTabState::kChromium,
        "setup: the container walked to another site and Chromium was sent "
        "there");
  // Before Chromium commits it, the user asks for the container on the page
  // the tab is on: that site's, not the one Chromium still shows.
  tab->OnUserRequestContainer();
  check(tab->state() == DrmTabState::kActivating && client.parked &&
            client.host()->params.initial_url == kDisney.spec &&
            client.loaded.size() == 1,
        "Asked for before the load committed: the container is the one of "
        "the site the tab went to");
  tab->OnDrmActivationTimeout(client.timeout_generation);
  check(tab->state() == DrmTabState::kChromium && !client.parked &&
            client.loaded == std::vector<DrmUrl>{kDisney, kDisney},
        "It never came up: Chromium's page, whose load parking stopped, is "
        "sent there again");
  Go(*tab, kDisney);
  tab->OnUserRequestContainer();
  tab->OnDrmActivationTimeout(client.timeout_generation);
  check(client.loaded.size() == 2,
        "Once Chromium has committed, a container that fails owes nothing");

  // Owed again, and this time the container that fails had moved on.
  FakeClient again;
  auto moving = InContainer(again);
  again.host()->FireNavigated(kDisney);
  moving->OnUserRequestContainer();
  again.host()->FireNavigated(kDisneyFilm);
  moving->OnDrmActivationTimeout(again.timeout_generation);
  check(again.loaded == std::vector<DrmUrl>{kDisney, kDisneyFilm},
        "What is owed is where the tab is when it leaves, each time");

  // Owed from one leaving and never sent, and the next container goes
  // without having moved.
  FakeClient owing_client;
  auto owing = InContainer(owing_client);
  owing_client.host()->FireNavigated(kNetflixWatch);
  owing_client.UserNavigates(Url("example.org"));
  owing_client.host()->FireCrashed();
  check(owing->state() == DrmTabState::kChromium &&
            owing_client.loaded.empty(),
        "setup: the container crashed on another page of the site while "
        "the user's navigation was under way, so nothing was loaded");
  owing->OnUserRequestContainer();
  check(owing_client.host()->params.initial_url == kNetflixWatch.spec &&
            owing_client.heading.spec.empty(),
        "setup: asked for again where the tab is; parking stopped the "
        "user's navigation");
  // It reports the address it was started at, and then fails.
  owing_client.host()->FireNavigated(kNetflixWatch);
  owing_client.host()->FireActivationFailed();
  check(owing_client.loaded == std::vector<DrmUrl>{kNetflixWatch},
        "What one leaving owed and did not send, the next one sends");
}

// What the browser was last told is what the state the tab is in calls for.
void CheckSettled(FakeClient& client, DrmTabController& tab, bool closed) {
  const DrmTabState state = tab.state();
  const bool held = state == DrmTabState::kActivating ||
                    state == DrmTabState::kSystemContainer;
  check(tab.has_host() == (held && !closed) &&
            client.hosts_left() == (held && !closed ? 1 : 0),
        "The tab has a container exactly while it is switching to one or in "
        "one, and none once it is closed");
  for (const auto& log : client.logs) {
    check(log->attach_calls <= 1, "No host is attached twice");
    check(log->other_calls == 0,
          "No host is focused, muted, moved, or navigated");
  }
  if (closed) {
    return;  // Nothing else of a closed tab is put right.
  }
  check(client.parked == held,
        "Chromium's page is parked exactly while the tab has a container");
  check(client.prompt_shown == (state == DrmTabState::kPromptPending),
        "The prompt shows exactly while the tab waits for its answer");
  const DrmTabDisplayState& display = tab.display_state();
  check(display.activating == (state == DrmTabState::kActivating) &&
            display.in_container == (state == DrmTabState::kSystemContainer) &&
            (held || display.navigation == DrmNavigationState{}),
        "The tab displays where it is, and nothing of a container it left");
  check(client.seen == display || client.display_changes == 0,
        "...and the browser was told to look after the last change");
  check(held || !client.track_address || client.user_took_over ||
            client.chromium_at() == client.tab_at,
        "Out of a container, Chromium's page is at the tab's address or on "
        "its way there, unless the user has sent it somewhere since");
  if (FakeHost* host = held ? client.host() : nullptr) {
    check(host->attach_calls == 1 && host->attached() &&
              host->visible == (client.tab_shown &&
                                state == DrmTabState::kSystemContainer),
          "The container is attached once and shown only with its page, in "
          "a tab that is shown");
  }
}

// The page a container reported belongs to that container alone.
void TestEachActivationStartsClean() {
  FakeClient client;
  auto tab = Tab(client);
  Go(*tab, kNetflix);
  FakeHost* first = client.host();
  first->FireNavigated(kNetflix, "A");
  check(tab->display_state().navigation.title == "A",
        "setup: the first container reported its page before it was ready");
  const int changes = client.display_changes;
  Go(*tab, kDisney);
  check(tab->display_state().activating &&
            tab->display_state().navigation.url == kDisney.spec &&
            tab->display_state().navigation.title.empty() &&
            client.display_changes == changes + 1,
        "A new activation shows its own address and nothing the container "
        "before it reported");
  client.host()->FireActivated();
  check(client.host()->params.initial_url == kDisney.spec &&
            tab->display_state().in_container &&
            tab->display_state().navigation.url == kDisney.spec &&
            tab->display_state().navigation.title.empty(),
        "...and still does once it is in the container, until that one "
        "reports");
}

// The ways an interrupted action used to leave the tab in pieces.
void TestInterruptedActionsSettle() {
  {
    // In Netflix's container; Chromium commits a film; destroying the
    // container reports the new document's failed playback at once.
    FakeClient client;
    auto tab = InContainer(client);
    client.read_display = [&] { return tab->display_state(); };
    client.hook_on = "host.DetachAndDestroy";
    client.hook = [&] { tab->OnEmePlaybackFailure(tab->navigation_serial()); };
    Go(*tab, kFilm);
    check(tab->state() == DrmTabState::kPromptPending && client.prompt_shown &&
              !client.parked && !tab->display_state().in_container,
          "A prompt raised while the container was being destroyed: the "
          "page is still unparked and the display still cleared");
    CheckSettled(client, *tab, false);
    tab->OnPromptDecision(DrmPromptChoice::kDismissForSession,
                          client.prompt.prompt_id);
    Go(*tab, kElsewhere);
    check(tab->state() == DrmTabState::kChromium && !client.parked &&
              !client.prompt_shown && client.hosts_left() == 0,
          "...and dismissing it and going elsewhere leaves a plain tab");
    CheckSettled(client, *tab, false);
  }
  {
    // The tab closes while its container is being destroyed on the way out.
    FakeClient client;
    auto tab = InContainer(client);
    const int parks = client.park_calls;
    const int changes = client.display_changes;
    client.hook_on = "host.DetachAndDestroy";
    client.hook = [&] { tab->OnTabClosed(); };
    client.host()->FireNavigated(kElsewhere);
    check(client.park_calls == parks && client.display_changes == changes &&
              client.hosts_left() == 0,
          "Closed while leaving: nothing is unparked or announced in a tab "
          "that is gone");
    CheckSettled(client, *tab, true);
  }
  {
    // The container left for another dedicated site; while it is being
    // destroyed, Chromium commits a third one.
    FakeClient client;
    auto tab = InContainer(client);
    client.read_display = [&] { return tab->display_state(); };
    const int parks = client.park_calls;
    client.hook_on = "host.DetachAndDestroy";
    client.hook = [&] { Go(*tab, Url("www.max.com")); };
    client.host()->FireNavigated(kDisney);
    check(tab->state() == DrmTabState::kActivating &&
              client.park_calls == parks && client.logs.size() == 2 &&
              client.host()->params.initial_url == "https://www.max.com/",
          "Sent to a container again while the last one was being "
          "destroyed: one new container, at the new address, over a page "
          "that stayed parked");
    CheckSettled(client, *tab, false);
  }
  {
    // The user sends the tab back to Chromium and, while the container is
    // being destroyed, asks for it again.
    FakeClient client;
    auto tab = InContainer(client);
    client.read_display = [&] { return tab->display_state(); };
    client.hook_on = "host.DetachAndDestroy";
    client.hook = [&] { tab->OnUserRequestContainer(); };
    tab->OnUserSwitchToChromium();
    check(tab->state() == DrmTabState::kActivating && client.logs.size() == 2 &&
              client.loaded.empty(),
          "Asked for again while the last container was being destroyed: "
          "the tab gets a new one, and Chromium is sent nowhere under it");
    CheckSettled(client, *tab, false);
  }
  for (const char* during :
       {"host.Attach", "CreateDrmContainerHost", "OnDrmDisplayStateChanged"}) {
    // Sent to the background while the container is being started.
    FakeClient client;
    auto tab = Tab(client);
    client.read_display = [&] { return tab->display_state(); };
    client.hook_on = during;
    client.hook = [&] {
      client.tab_shown = false;
      tab->OnTabShownChanged(false);
    };
    Go(*tab, kNetflix);
    CheckSettled(client, *tab, false);
    client.host()->FireActivated();
    check(!client.host()->visible,
          "Hidden while its container was being started: it stays hidden");
    CheckSettled(client, *tab, false);
    client.tab_shown = true;
    tab->OnTabShownChanged(true);
    CheckSettled(client, *tab, false);
  }
  {
    // A browser that answers every change of visibility by changing it
    // back never lets the tab settle.
    FakeClient client;
    auto tab = InContainer(client);
    bool shown = false;
    client.on_every = [&](std::string_view name) {
      if (name == "host.SetVisible") {
        shown = !shown;
        tab->OnTabShownChanged(shown);
      }
    };
    const int before = client.out_calls;
    tab->OnTabShownChanged(false);
    check(client.out_calls - before == kDrmReconcileMaxSteps,
          "A tab that is never left alone is given up on for now instead of "
          "being reconciled for ever");
    client.on_every = nullptr;
    client.tab_shown = false;
    tab->OnTabShownChanged(false);
    client.read_display = [&] { return tab->display_state(); };
    client.seen = tab->display_state();
    CheckSettled(client, *tab, false);
  }
  {
    // The prompt is answered, and the master switch turned off, from inside
    // the call that shows it.
    FakeClient client;
    auto tab = Tab(client);
    client.read_display = [&] { return tab->display_state(); };
    client.hook_on = "ShowDrmPrompt";
    client.hook = [&] {
      tab->OnPromptDecision(DrmPromptChoice::kThisFilmOnly,
                            tab->state() == DrmTabState::kPromptPending
                                ? client.prompt.prompt_id
                                : 0);
      tab->OnConfigChanged(DrmRoutingConfig{});
    };
    Go(*tab, kFilm);
    tab->OnEmePlaybackFailure(tab->navigation_serial());
    check(tab->state() == DrmTabState::kChromium && client.hosts.empty() &&
              client.parks == 0 && !client.prompt_shown &&
              !tab->display_state().activating,
          "Accepted and switched off while the prompt was being shown: the "
          "prompt is hidden and nothing is created, parked, or marked as "
          "switching");
    CheckSettled(client, *tab, false);
  }
  {
    // Incognito, sent to another site from the "switching" notification.
    FakeClient client;
    auto tab = Tab(client, true);
    client.read_display = [&] { return tab->display_state(); };
    client.hook_on = "OnDrmDisplayStateChanged";
    client.hook = [&] { Go(*tab, kDisney); };
    Go(*tab, kNetflix);
    check(client.logs.size() == 2 && client.logs[0]->attach_calls == 0 &&
              client.logs[0]->detach_calls == 1 &&
              client.host()->params.initial_url == kDisney.spec &&
              client.parks == 1,
          "Sent elsewhere from the notification: the first container is "
          "never attached, the second once, at the new address");
    CheckSettled(client, *tab, false);
  }
}

enum class Reenter { kCloseTab, kDestroy, kOtherSite, kPlainSite, kSwitchOff,
                     kEngineGone, kBackToChromium, kAskForContainer,
                     kPlaybackFails, kHide, kTimeout, kUserNavigates };

// A tab's whole life through every call the controller makes out: a film
// that fails, the prompt accepted, the container's page, another site's
// container, hidden and shown, leaving, and a second film refused. The tab
// is settled after every step of it.
void Life(FakeClient& client, std::unique_ptr<DrmTabController>& tab) {
  const auto live = [&]() -> FakeHost* {
    return tab && tab->has_host() && client.host() &&
                   client.host()->attached()
               ? client.host()
               : nullptr;
  };
  const DrmUrl other_film = Url("www.youtube.com", "/watch", "v=OTHER");
  bool blink = false;
  // The container the tab has commits `url`.
  const auto nav = [&](const DrmUrl& url) {
    if (FakeHost* h = live()) {
      client.tab_at = url;
      h->FireNavigated(url, "W");
    }
  };
  // The load Chromium's page was sent on commits.
  const auto arrive = [&] {
    if (!client.heading.spec.empty() && !client.user_navigating) {
      Commit(client, *tab, DrmUrl(client.heading));
    }
  };
  const auto activated = [&] { if (FakeHost* h = live()) h->FireActivated(); };
  client.track_address = true;
  const std::function<void()> steps[] = {
      [&] { Commit(client, *tab, kFilm); },
      [&] { tab->OnEmePlaybackFailure(tab->navigation_serial()); },
      [&] {
        tab->OnPromptDecision(DrmPromptChoice::kAutoSwitchProtectedFilms,
                              client.prompt.prompt_id);
      },
      activated,
      [&] { if (FakeHost* h = live()) h->FireTheRest(); },
      // Another site takes the tab, and with it a container of its own.
      [&] { Commit(client, *tab, kNetflix); },
      [&] { nav(kNetflixWatch); },
      activated,
      [&] { nav(kNetflix); },
      [&] {
        // Unless what came back hid the tab for good.
        if ((blink = client.tab_shown)) {
          client.tab_shown = false;
          tab->OnTabShownChanged(false);
        }
      },
      [&] {
        if (blink) {
          client.tab_shown = true;
          tab->OnTabShownChanged(true);
        }
      },
      [&] { if (FakeHost* h = live()) h->FireAddress("about:blank"); },
      // The container walks to another site: Chromium is sent there, and
      // committing it starts that site's container.
      [&] { nav(kDisney); },
      [&] {
        // The page the tab left commits something by itself meanwhile.
        if (!client.heading.spec.empty() && !client.user_navigating &&
            !tab->has_host()) {
          tab->OnChromiumNavigationCommitted(kNetflix,
                                             DrmNavigationSource::kPage);
        }
      },
      arrive,
      activated,
      // It crashes; before Chromium has loaded where it was, the user asks
      // for it again, and it never comes up.
      [&] { if (FakeHost* h = live()) h->FireCrashed(); },
      [&] { tab->OnUserRequestContainer(); },
      [&] {
        if (tab->state() == DrmTabState::kActivating) {
          tab->OnDrmActivationTimeout(client.timeout_generation);
        }
      },
      arrive,
      // In a container again, the user types an address that has not
      // committed when the container crashes, and then stops it.
      [&] { Commit(client, *tab, kNetflix); },
      activated,
      [&] { client.UserNavigates(Url("example.net")); },
      [&] { if (FakeHost* h = live()) h->FireCrashed(); },
      [&] { client.heading = DrmUrl{}; client.user_navigating = false; },
      [&] { Commit(client, *tab, other_film); },
      [&] { tab->OnEmePlaybackFailure(tab->navigation_serial()); },
      [&] {
        tab->OnPromptDecision(DrmPromptChoice::kNeverForDomain,
                              client.prompt.prompt_id);
      },
  };
  for (const auto& step : steps) {
    if (!tab) {
      return;
    }
    step();
    if (tab) {
      CheckSettled(client, *tab, client.tab_closed);
    }
  }
}

// Whatever came back into the controller from a call it made, and whenever,
// the tab settles: see `CheckSettled`.
void TestEveryCallOutMayComeBack() {
  for (const bool is_otr : {false, true}) {
    FakeClient dry;
    auto untouched = Tab(dry, is_otr);
    dry.read_display = [&] { return untouched->display_state(); };
    Life(dry, untouched);
    const int total = dry.out_calls;
    const std::set<std::string> expected = {
        "CreateDrmContainerHost", "DeleteDrmContainerHostSoon",
        "HideDrmPrompt", "LoadUrlInChromium", "OnDrmDisplayStateChanged",
        "ScheduleDrmActivationTimeout", "SetChromiumPageParked",
        "ShowDrmPrompt", "host.Attach", "host.DetachAndDestroy",
        "host.SetVisible"};
    check(dry.out_names == expected,
          "setup: the life goes through every call the controller makes");
    untouched.reset();

    for (const Reenter what :
         {Reenter::kCloseTab, Reenter::kDestroy, Reenter::kOtherSite,
          Reenter::kPlainSite, Reenter::kSwitchOff, Reenter::kEngineGone,
          Reenter::kBackToChromium, Reenter::kAskForContainer,
          Reenter::kPlaybackFails, Reenter::kHide, Reenter::kTimeout,
          Reenter::kUserNavigates}) {
      for (int at = 0; at < total; ++at) {
        FakeClient client;
        auto tab = Tab(client, is_otr);
        client.read_display = [&] {
          return tab ? tab->display_state() : DrmTabDisplayState{};
        };
        size_t hosts_then = 0;
        int attaches_then = 0;
        int parks_then = 0;
        int calls_then = 0;
        size_t loads_then = 0;
        bool ran = false;
        client.hook_at = at;
        client.hook = [&] {
          ran = true;
          if (!tab) {
            return;  // From inside the controller's own destructor.
          }
          switch (what) {
            case Reenter::kCloseTab:
              client.tab_closed = true;
              tab->OnTabClosed();
              break;
            case Reenter::kDestroy: tab.reset(); break;
            case Reenter::kOtherSite: Commit(client, *tab, kDisney); break;
            case Reenter::kPlainSite:
              Commit(client, *tab, Url("example.org"));
              break;
            case Reenter::kUserNavigates:
              client.UserNavigates(Url("example.org"));
              break;
            case Reenter::kSwitchOff:
              tab->OnConfigChanged(DrmRoutingConfig{});
              break;
            case Reenter::kEngineGone: tab->OnRuntimeUnavailable(); break;
            case Reenter::kBackToChromium:
              tab->OnUserSwitchToChromium();
              break;
            case Reenter::kAskForContainer:
              tab->OnUserRequestContainer();
              break;
            case Reenter::kPlaybackFails:
              tab->OnEmePlaybackFailure(tab->navigation_serial());
              break;
            case Reenter::kHide:
              client.tab_shown = false;
              tab->OnTabShownChanged(false);
              break;
            case Reenter::kTimeout:
              tab->OnDrmActivationTimeout(client.timeout_generation);
              break;
          }
          hosts_then = client.logs.size();
          attaches_then = client.attaches();
          parks_then = client.parks;
          calls_then = client.calls;
          loads_then = client.loaded.size();
        };
        Life(client, tab);
        check(ran, "setup: the call was reached");
        if (what == Reenter::kCloseTab || what == Reenter::kDestroy ||
            what == Reenter::kSwitchOff || what == Reenter::kEngineGone) {
          check(client.logs.size() == hosts_then &&
                    client.attaches() == attaches_then &&
                    client.parks == parks_then && client.hosts_left() == 0,
                "After the tab closed, was destroyed, was switched off, or "
                "lost its system engine, nothing more is created, attached, "
                "or parked, and no host is left");
        }
        if (what == Reenter::kCloseTab || what == Reenter::kDestroy) {
          check(client.loaded.size() == loads_then,
                "...and a tab that is gone loads nothing");
        }
        if (!tab) {
          // At most the host that was being detached is still handed over.
          check(client.calls - calls_then <= 1 &&
                    (client.calls == calls_then ||
                     client.trace.back() == "DeleteDrmContainerHostSoon"),
                "A controller that is gone asks nothing more of the browser");
          continue;
        }
        if (tab->state() == DrmTabState::kActivating) {
          tab->OnDrmActivationTimeout(client.timeout_generation);
          CheckSettled(client, *tab, client.tab_closed);
        }
        tab.reset();
        check(client.hosts_left() == 0, "...and nothing outlives the tab");
      }
    }
  }
}

}  // namespace

int main() {
  TestOrdinaryTabsTouchNothing();
  TestActivation();
  TestBackgroundTab();
  TestIncognitoStore();
  TestActivationThatNeverHappens();
  TestLeavingFromInsideACallback();
  TestAHostThatIsNoLongerTheTabsIsNotHeard();
  TestAnAddressThatIsNoPage();
  TestCrashDoesNotLoop();
  TestAnotherSiteGetsItsOwnContainer();
  TestSwitches();
  TestLeavingLoadsTheAddress();
  TestTheUsersNavigationWins();
  TestThePageTheTabLeftDoesNotSpeakForIt();
  TestASignInRoundTripWithNoEnd();
  TestALoadThatNeverCommittedIsStillOwed();
  TestSwitchingMark();
  TestTabCloseAndLifetime();
  TestPrompts();
  TestEachActivationStartsClean();
  TestInterruptedActionsSettle();
  TestEveryCallOutMayComeBack();
  std::cout << "DRM_TAB_CONTROLLER_PASS checks=" << g_checks << "\n";
  return 0;
}
"""


def main() -> int:
    compiler = cxx_compiler()
    extra_flags = ["-Wunsafe-buffer-usage"] if is_clang(compiler) else []
    name = "drm_tab_controller_probe" + (".exe" if platform.system() == "Windows" else "")
    with tempfile.TemporaryDirectory(prefix="zan_drm_tab_controller_probe_") as tmp:
        out = _compile_and_run(
            PROBE_SRC,
            name,
            tmp_dir=pathlib.Path(tmp),
            include_overlay=True,
            include_dirs=[ZAN_DIR],
            extra_flags=extra_flags,
            capture_output=True,
            cxx=compiler,
        ).strip()
    print(out)
    assert "DRM_TAB_CONTROLLER_PASS" in out, f"unexpected output: {out!r}"
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
