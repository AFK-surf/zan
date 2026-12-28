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
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <limits>
#include <memory>
#include <set>
#include <string>
#include <string_view>
#include <thread>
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

// Some thirty times what the whole run takes on a slow machine.
constexpr int kProbeDeadlineSec = 300;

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

// Routing is enabled by default with zero flags.
DrmRoutingConfig Enabled() {
  return DrmRoutingConfig{};
}

// Production withdrawal path: denylisting active sites via settings.
DrmRoutingConfig DenyAllKnown() {
  DrmRoutingConfig config;
  config.user_denylist = {"netflix.com", "disneyplus.com", "youtube.com",
                          "youtu.be"};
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
           bool reports_cookies,
           std::shared_ptr<HostLog> log,
           std::function<void(std::string_view)> out)
      : log_(std::move(log)),
        out_(std::move(out)),
        refuse_(refuse),
        reports_cookies_(reports_cookies) {}
  ~FakeHost() override { log_->deleted = true; }

  DrmContainerBackend backend() const override { return params.backend; }
  bool ReportsCookies() const override { return reports_cookies_; }
  bool Attach(void* parent, const DrmContainerCreateParams& p,
              DrmContainerHostDelegate* delegate) override {
    ++attach_calls;
    ++log_->attach_calls;
    if (refuse_ || !parent) {
      return false;
    }
    params = p;
    address = p.initial_url;
    delegate_ = delegate;
    out_("host.Attach");
    if (!delegate_) {
      return false;  // Detached from inside the call.
    }
    visible = p.initially_visible;
    muted = p.initially_muted;
    bounds = p.bounds;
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
    // A hidden view does not have the keyboard, and need not say so.
    says_focused = says_focused && v;
    out_("host.SetVisible");
  }
  void SetBounds(const DrmContainerBounds& b) override {
    check(delegate_ != nullptr && !(b == bounds),
          "A container is moved only while attached, and only somewhere "
          "else");
    bounds = b;
    Set();
  }
  void SetMuted(bool m) override {
    check(delegate_ != nullptr && m != muted,
          "A container is muted or unmuted only while attached, and not "
          "to what it already is");
    muted = m;
    Set();
  }
  void SetZoomFactor(double z) override {
    check(delegate_ != nullptr && z != zoom,
          "A container is zoomed only while attached, and not to the zoom "
          "it already has");
    zoom = z;
    Set();
  }
  void Set() {
    ++sets;
    out_("host.Set");
  }
  void Focus() override {
    check(visible && delegate_ != nullptr,
          "A container is given the keyboard only once it shows");
    ++focus_calls;
    out_("host.Focus");
  }
  void Navigate(std::string_view url) override {
    Did("Navigate " + std::string(url));
  }
  void GoBack() override { Did("GoBack"); }
  void GoForward() override { Did("GoForward"); }
  void Reload(bool hard) override { Did(hard ? "HardReload" : "Reload"); }
  void Stop() override { Did("Stop"); }
  void Did(std::string what) {
    check(delegate_ != nullptr, "A detached container is asked nothing");
    did.push_back(std::move(what));
    out_("host.Command");
  }
  bool IsAlive() const override { return delegate_ != nullptr; }

  bool attached() const { return delegate_ != nullptr; }

  // Events, as the platform's event loop would deliver them.
  void FireActivated() {
    if (delegate_) delegate_->OnDrmContainerActivated(params.generation);
    survived = detach_calls >= 0;
  }
  void FireActivationFailed(std::string_view reason = "load") {
    if (delegate_) {
      delegate_->OnDrmContainerActivationFailed(params.generation, reason);
    }
    survived = detach_calls >= 0;
  }
  void FireCrashed() {
    if (delegate_) delegate_->OnDrmContainerCrashed(params.generation);
    survived = detach_calls >= 0;
  }
  void FireAddress(std::string_view spec, std::string_view title = "t") {
    DrmNavigationState state;
    state.url = address = std::string(spec);
    state.title = std::string(title);
    state.can_go_back = can_back;
    state.can_go_forward = can_forward;
    if (delegate_) delegate_->OnDrmNavigationStateChanged(state);
    survived = detach_calls >= 0;
  }
  void FireNavigated(const DrmUrl& url, std::string_view title = "t") {
    FireAddress(url.spec, title);
  }
  // A report the controller drops.
  void FireTheRest() {
    if (delegate_) delegate_->OnDrmCookiesChanged("https://x/", {});
    survived = detach_calls >= 0;
  }
  // What its store would send to the page it is on, or to `page`.
  void FireCookies(DrmCookieList cookies) {
    FireCookiesFor(std::string(address), std::move(cookies));
  }
  void FireCookiesFor(std::string page, DrmCookieList cookies) {
    if (delegate_) delegate_->OnDrmCookiesChanged(page, std::move(cookies));
    survived = detach_calls >= 0;
  }
  void FireShortcut(DrmHostShortcut shortcut) {
    if (delegate_) delegate_->OnDrmHostShortcut(shortcut);
    survived = detach_calls >= 0;
  }
  void FireFocus(bool focused) {
    says_focused = focused && visible;  // See `SetVisible`.
    if (delegate_) delegate_->OnDrmContainerFocusChanged(focused);
    survived = detach_calls >= 0;
  }
  void FireFullscreen(bool fullscreen) {
    if (delegate_) delegate_->OnDrmContainerFullscreenChanged(fullscreen);
    survived = detach_calls >= 0;
  }

  DrmContainerCreateParams params;
  std::string address;  // Of the page it is on.
  int attach_calls = 0;
  int detach_calls = 0;
  int focus_calls = 0;
  bool visible = false;
  bool survived = false;
  bool says_focused = false;
  bool muted = false;
  DrmContainerBounds bounds;
  double zoom = 1.0;
  int sets = 0;
  // What its next report says of its history.
  bool can_back = false;
  bool can_forward = false;
  std::vector<std::string> did;

 private:
  const std::shared_ptr<HostLog> log_;
  const std::function<void(std::string_view)> out_;
  const bool refuse_;
  const bool reports_cookies_;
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
        refuse_attach, hosts_report_cookies, logs.back(),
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
  bool DrmPageAreaHasKeyboard() override {
    ++calls;
    return page_area_has_keyboard;
  }
  void OnDrmContainerFocusChanged(bool focused) override {
    ++calls;
    container_focused = focused;
    Out("OnDrmContainerFocusChanged");
  }
  void OnDrmContainerFullscreenChanged(bool fullscreen) override {
    ++calls;
    container_fullscreen = fullscreen;
    fullscreen_events.push_back(fullscreen);
    Out("OnDrmContainerFullscreenChanged");
  }
  void ReadProfileCookies(const DrmUrl& url,
                          std::function<void(DrmCookieList)> cb) override {
    ++calls;
    cookie_reads.push_back(url);
    cookie_callbacks.push_back(std::move(cb));
    if (answer_at_once) {
      // Inside the call, and twice.
      DeliverCookies(cookie_callbacks.size() - 1, profile_cookies);
      DeliverCookies(cookie_callbacks.size() - 1, {});
    }
    Out("ReadProfileCookies");
  }
  void WriteProfileCookies(const DrmUrl& url,
                           const DrmCookieList& set,
                           const DrmCookieList& gone) override {
    ++calls;
    written_for = url;
    written.push_back(set);
    deleted.push_back(gone);
    Out("WriteProfileCookies");
    check(written.back() == set && deleted.back() == gone,
          "What a call was given is still what it was given when it returns");
  }
  int64_t NowUnixSec() override {
    ++calls;
    return 1000;
  }
  void DeliverCookies(size_t index, DrmCookieList cookies) {
    // A copy: the answer may start another read.
    const auto callback = cookie_callbacks.at(index);
    callback(std::move(cookies));
  }
  void PersistDrmAutoSwitchOnEme() override {
    ++calls;
    ++saved_auto;
    Out("PersistDrmAutoSwitchOnEme");
  }
  void PersistDrmDenylistDomain(std::string_view domain) override {
    ++calls;
    saved_domains.push_back(std::string(domain));
    Out("PersistDrmDenylistDomain");
    check(saved_domains.back() == domain,
          "What a call was given is still what it was given when it returns");
  }
  void PersistDrmOnDemandAllowlistDomain(std::string_view domain) override {
    ++calls;
    saved_on_demand_domains.push_back(std::string(domain));
    Out("PersistDrmOnDemandAllowlistDomain");
  }
  void RemoveDrmDenylistDomain(std::string_view domain) override {
    ++calls;
    removed_denylist_domains.push_back(std::string(domain));
    Out("RemoveDrmDenylistDomain");
  }
  void RemoveDrmOnDemandAllowlistDomain(std::string_view domain) override {
    ++calls;
    removed_on_demand_domains.push_back(std::string(domain));
    Out("RemoveDrmOnDemandAllowlistDomain");
  }
  void ClearDrmAutoSwitchOnEme() override {
    ++calls;
    ++cleared_auto;
    Out("ClearDrmAutoSwitchOnEme");
  }
  void RunDrmHostShortcut(DrmHostShortcut shortcut) override {
    ++calls;
    shortcuts.push_back(shortcut);
    Out("RunDrmHostShortcut");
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
  bool switched_off = false;
  // Chromium's page: its last commit, the navigation under way if any and
  // whether the user started it, and where the tab's latest move says the
  // tab is (kept only by the tests that say so).
  DrmUrl committed;
  DrmUrl heading;
  bool user_navigating = false;
  bool user_took_over = false;
  bool track_address = false;
  bool page_area_has_keyboard = true;
  // The tab as the browser has it, and has told the controller.
  bool tab_muted = false;
  double tab_zoom = 1.0;
  bool container_focused = false;
  bool container_fullscreen = false;
  std::vector<bool> fullscreen_events;
  int saved_auto = 0;
  int cleared_auto = 0;
  // The Profile answers a cookie read inside the call; a test that wants to
  // answer later, or not at all, turns this off and calls `DeliverCookies`.
  bool answer_at_once = true;
  DrmCookieList profile_cookies;
  DrmUrl written_for;
  std::vector<DrmUrl> cookie_reads;
  std::vector<std::function<void(DrmCookieList)>> cookie_callbacks;
  // Each write to the Profile: what it set, and what it deleted.
  std::vector<DrmCookieList> written;
  std::vector<DrmCookieList> deleted;
  bool hosts_report_cookies = true;
  std::vector<std::string> saved_domains;
  std::vector<std::string> saved_on_demand_domains;
  std::vector<std::string> removed_denylist_domains;
  std::vector<std::string> removed_on_demand_domains;
  std::vector<DrmHostShortcut> shortcuts;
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

DrmCookieRecord Cookie(std::string_view name, std::string_view domain,
                       int64_t expires = 0) {
  DrmCookieRecord c;
  c.name = std::string(name);
  c.value = "v";
  c.domain = std::string(domain);
  c.secure = true;
  c.expires_unix_sec = expires;
  return c;
}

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
  // Default config (zero flags): ordinary HTTPS sites, non-HTTPS schemes,
  // L3 audio sites, and on-demand sites without an EME failure must never
  // create a container, read/write cookies, park/mute, or intercept shortcuts.
  const DrmRoutingConfig default_cfg;
  DrmUrl http_netflix = Url("netflix.com", "/watch/1");
  http_netflix.scheme = "http";
  http_netflix.spec = "http://netflix.com/watch/1";
  DrmUrl chrome_settings;
  chrome_settings.scheme = "chrome";
  chrome_settings.host = "settings";
  chrome_settings.spec = "chrome://settings";
  DrmUrl about_blank;
  about_blank.scheme = "about";
  about_blank.spec = "about:blank";

  for (DrmPlatform platform : {DrmPlatform::kMacOS, DrmPlatform::kWindows}) {
    FakeClient client;
    auto plain = std::make_unique<DrmTabController>(
        &client, platform, /*system_drm_available=*/true, /*is_otr=*/false,
        "profile-a", default_cfg, /*shown=*/true);
    for (const DrmUrl& url :
         {kElsewhere, Url("github.com", "/AFK-surf/zan"),
          Url("google.com", "/search", "q=zan"),
          Url("wikipedia.org", "/wiki/Browser"), http_netflix, chrome_settings,
          about_blank, Url("spotify.com", "/"), Url("open.spotify.com", "/track/1"),
          Url("tidal.com", "/"), Url("youtube.com", "/"), kFilm,
          Url("youtu.be", "/FILM")}) {
      Go(*plain, url);
      plain->OnTabShownChanged(false);
      plain->OnTabShownChanged(true);
      check(plain->state() == DrmTabState::kChromium &&
                !ShouldInterceptHotPathForDrmTab(plain->state()),
            "Default config: everyday/non-HTTPS/L3/on-demand page stays in Chromium");
    }
    plain->OnTabClosed();
    check(client.calls == 0 && client.hosts.empty() && !plain->has_host() &&
              client.cookie_reads.empty() && client.written.empty() &&
              client.park_calls == 0 && client.shortcuts.empty(),
          "Default config: zero containers, cookies, parking, or shortcuts on ordinary pages");
    plain.reset();
    check(client.calls == 0, "...nor when the tab's controller is destroyed");
  }

  // Linux and unavailable runtime fail open even on dedicated streaming sites.
  for (const auto& [platform, avail] :
       std::vector<std::pair<DrmPlatform, bool>>{
           {DrmPlatform::kLinux, true},
           {DrmPlatform::kMacOS, false},
           {DrmPlatform::kWindows, false},
       }) {
    FakeClient client;
    auto tab = std::make_unique<DrmTabController>(
        &client, platform, avail, /*is_otr=*/false, "profile-a", default_cfg,
        /*shown=*/true);
    for (const DrmUrl& url : {kNetflix, Url("tv.apple.com", "/"), kFilm}) {
      Go(*tab, url);
      tab->OnEmePlaybackFailure(tab->navigation_serial());
      tab->OnUserRequestContainer();
      check(tab->state() == DrmTabState::kChromium &&
                !ShouldInterceptHotPathForDrmTab(tab->state()),
            "Linux/unavailable runtime stays in Chromium even on streaming sites");
    }
    tab->OnTabClosed();
    check(client.calls == 0 && client.hosts.empty() && !tab->has_host() &&
              client.cookie_reads.empty() && client.written.empty() &&
              client.park_calls == 0 && client.shortcuts.empty(),
          "Linux/unavailable runtime touches nothing on streaming sites");
    tab.reset();
    check(client.calls == 0, "...nor on teardown");
  }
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

  host->FireTheRest();
  const int calls = client.calls;
  client.bounds.width = 555;
  tab->OnTabShownChanged(true);
  check(client.calls == calls && client.written.empty() &&
            client.bounds_reads == 1 && host->sets == 0 && host->survived,
        "A report for a page the tab is not on writes nothing, and where "
        "the page area is is not asked until the browser says it changed");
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
      first->FireFocus(true);
      first->FireShortcut(DrmHostShortcut::kNewTab);
    };
    first->FireActivated();
    const bool another = next == &kDisney;
    check(!first->attached() &&
              tab->state() == (another ? DrmTabState::kActivating
                                       : DrmTabState::kChromium) &&
              tab->display_state().navigation.title.empty() &&
              tab->display_state().navigation.url ==
                  (another ? kDisney.spec : std::string()) &&
              !tab->display_state().in_container &&
              !client.container_focused && client.shortcuts.empty(),
          "What a container reports after the tab moved on reaches neither "
          "the display nor the state of the tab, nor the browser");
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
      tab->OnConfigChanged(DenyAllKnown());
    } else if (which == 1) {
      tab->OnRuntimeUnavailable();
    } else {
      tab->OnUserSwitchToChromium();
    }
    check(tab->state() == DrmTabState::kChromium && !host->attached() &&
              !client.parked && !tab->display_state().in_container,
          "Denylisting, a system engine that went away, and the user "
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
// What the next film on the site does after `choice` was made on the
// prompt for this one: "asks", "switches" or "plays in Chromium".
std::string NextFilmAfter(FakeClient& client, DrmPromptChoice choice,
                          bool is_otr = false) {
  auto tab = Tab(client, is_otr);
  Go(*tab, kFilm);
  tab->OnEmePlaybackFailure(tab->navigation_serial());
  tab->OnPromptDecision(choice, client.prompt.prompt_id);
  if (tab->has_host()) {
    client.host()->FireActivated();
    tab->OnUserSwitchToChromium();
  }
  const size_t hosts = client.hosts.size();
  Go(*tab, Url("www.youtube.com", "/watch", "v=OTHER"));
  tab->OnEmePlaybackFailure(tab->navigation_serial());
  return client.prompt_shown ? "asks"
         : client.hosts.size() > hosts ? "switches"
         : "plays in Chromium";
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

  for (const bool is_otr : {false, true}) {
    FakeClient film, always, not_now, never;
    check(NextFilmAfter(film, DrmPromptChoice::kThisFilmOnly, is_otr) ==
                  "asks" &&
              NextFilmAfter(not_now, DrmPromptChoice::kDismissForSession,
                            is_otr) == "asks" &&
              film.saved_auto + not_now.saved_auto == 0 &&
              film.saved_domains.empty() && not_now.saved_domains.empty(),
          "\"This film only\" and \"not now\" are for that film: nothing "
          "is saved and the next film asks");
    check(NextFilmAfter(always, DrmPromptChoice::kAutoSwitchProtectedFilms,
                        is_otr) == "switches" &&
              NextFilmAfter(never, DrmPromptChoice::kNeverForDomain, is_otr) ==
                  "plays in Chromium",
          "\"Always\" and \"never for this site\" hold in the tab at once, "
          "before any settings come back");
    check(always.saved_auto == (is_otr ? 0 : 1) && always.saved_domains.empty() &&
              never.saved_auto == 0 &&
              never.saved_domains ==
                  (is_otr ? std::vector<std::string>{}
                          : std::vector<std::string>{"youtube.com"}),
          "...and are saved once, in the Profile's settings; an incognito "
          "tab's choice is not saved");
  }

  for (const DrmPromptChoice choice :
       {DrmPromptChoice::kAutoSwitchProtectedFilms,
        DrmPromptChoice::kNeverForDomain}) {
    for (const bool destroyed : {false, true}) {
      // The user answers from inside the call that shows the prompt, and
      // the tab is closed, or the controller destroyed, in the same breath.
      FakeClient client;
      auto tab = Tab(client);
      client.hook_on = "ShowDrmPrompt";
      client.hook = [&] {
        tab->OnPromptDecision(choice, client.prompt.prompt_id);
        if (destroyed) {
          tab.reset();
        } else {
          client.tab_closed = true;
          tab->OnTabClosed();
        }
      };
      Go(*tab, kFilm);
      tab->OnEmePlaybackFailure(tab->navigation_serial());
      check((choice == DrmPromptChoice::kNeverForDomain
                 ? client.saved_domains ==
                       std::vector<std::string>{"youtube.com"} &&
                       client.saved_auto == 0
                 : client.saved_auto == 1 && client.saved_domains.empty()) &&
                client.hosts.empty() && client.parks == 0,
            "A choice made just before the tab closed or its controller "
            "was destroyed is saved, once, and nothing else is done for a "
            "tab that is gone");
    }
  }
  {
    // "This site" is the list entry, each of its hosts.
    FakeClient client;
    auto tab = Tab(client);
    Go(*tab, kFilm);
    tab->OnEmePlaybackFailure(tab->navigation_serial());
    tab->OnPromptDecision(DrmPromptChoice::kNeverForDomain,
                          client.prompt.prompt_id);
    Go(*tab, Url("music.youtube.com", "/watch", "v=OTHER"));
    tab->OnEmePlaybackFailure(tab->navigation_serial());
    check(!client.prompt_shown && client.hosts.empty(),
          "\"Never for this site\" on one host of the site holds on its "
          "other hosts too");
  }
  for (const DrmPromptChoice choice :
       {DrmPromptChoice::kAutoSwitchProtectedFilms,
        DrmPromptChoice::kNeverForDomain}) {
    // Settings change under an incognito tab that chose: another tab saved
    // a choice, the user edited a list.
    FakeClient client;
    auto tab = Tab(client, /*is_otr=*/true);
    Go(*tab, kFilm);
    tab->OnEmePlaybackFailure(tab->navigation_serial());
    tab->OnPromptDecision(choice, client.prompt.prompt_id);
    const size_t hosts = client.hosts.size();
    tab->OnConfigChanged(Enabled());
    tab->OnConfigChanged(Enabled());
    Go(*tab, Url("www.youtube.com", "/watch", "v=OTHER"));
    tab->OnEmePlaybackFailure(tab->navigation_serial());
    check(!client.prompt_shown &&
              client.hosts.size() ==
                  hosts + (choice == DrmPromptChoice::kNeverForDomain ? 0 : 1),
          "What an incognito tab chose holds until the tab closes, whatever "
          "settings come back meanwhile");
  }
  for (const bool is_otr : {false, true}) {
    // The user asks for the container on a site the tab was told never to
    // ask about.
    FakeClient client;
    DrmRoutingConfig settings = Enabled();
    if (!is_otr) {
      settings.user_denylist.push_back("youtube.com");
    }
    auto tab = Tab(client, is_otr, settings);
    Go(*tab, kFilm);
    if (is_otr) {
      tab->OnEmePlaybackFailure(tab->navigation_serial());
      tab->OnPromptDecision(DrmPromptChoice::kNeverForDomain,
                            client.prompt.prompt_id);
    }
    tab->OnUserRequestContainer();
    const bool given = tab->has_host();
    tab->OnConfigChanged(settings);
    check(given == is_otr && tab->has_host() == is_otr &&
              client.saved_domains.empty(),
          "Asking for the container takes back an incognito tab's \"never "
          "for this site\", and settings that come back do not put it "
          "back; what the Profile's settings refuse is still refused");
  }
  {
    // An incognito tab chose "never" on two sites and asks for the
    // container on one of them.
    FakeClient client;
    auto tab = Tab(client, /*is_otr=*/true);
    const DrmUrl song = Url("open.spotify.com", "/track/1");
    for (const DrmUrl& url : {kFilm, song}) {
      Go(*tab, url);
      tab->OnEmePlaybackFailure(tab->navigation_serial());
      tab->OnPromptDecision(DrmPromptChoice::kNeverForDomain,
                            client.prompt.prompt_id);
    }
    tab->OnUserRequestContainer();
    const bool given = tab->has_host();
    Go(*tab, Url("www.youtube.com", "/watch", "v=OTHER"));
    tab->OnEmePlaybackFailure(tab->navigation_serial());
    check(given && !client.prompt_shown && client.hosts.size() == 1,
          "...and takes back only the site the tab is on: the other one "
          "the tab refused is still not asked about");
  }
  {
    // An incognito tab chose "never", and the Profile's settings then
    // refuse the same site.
    FakeClient client;
    auto tab = Tab(client, /*is_otr=*/true);
    Go(*tab, kFilm);
    tab->OnEmePlaybackFailure(tab->navigation_serial());
    tab->OnPromptDecision(DrmPromptChoice::kNeverForDomain,
                          client.prompt.prompt_id);
    DrmRoutingConfig settings = Enabled();
    settings.user_denylist.push_back("youtube.com");
    tab->OnConfigChanged(settings);
    tab->OnUserRequestContainer();
    check(!tab->has_host(),
          "...also in an incognito tab that had chosen the same itself");
  }
  {
    // Saving "always switch" comes back with the site denylisted.
    FakeClient client;
    auto tab = Tab(client);
    Go(*tab, kFilm);
    tab->OnEmePlaybackFailure(tab->navigation_serial());
    client.hook_on = "PersistDrmAutoSwitchOnEme";
    client.hook = [&] { tab->OnConfigChanged(DenyAllKnown()); };
    tab->OnPromptDecision(DrmPromptChoice::kAutoSwitchProtectedFilms,
                          client.prompt.prompt_id);
    check(client.saved_auto == 1 && tab->state() == DrmTabState::kChromium &&
              client.hosts.empty() && client.parks == 0 &&
              !client.prompt_shown && !tab->display_state().activating,
          "Denylisted while the choice was being saved: the prompt is "
          "hidden and nothing is created, parked, or marked as switching");
  }
  {
    // What the browser's settings say replaces what the tab held.
    FakeClient client;
    auto tab = Tab(client);
    Go(*tab, kFilm);
    tab->OnEmePlaybackFailure(tab->navigation_serial());
    tab->OnPromptDecision(DrmPromptChoice::kAutoSwitchProtectedFilms,
                          client.prompt.prompt_id);
    client.host()->FireActivated();
    tab->OnUserSwitchToChromium();
    tab->OnConfigChanged(Enabled());
    Go(*tab, Url("www.youtube.com", "/watch", "v=OTHER"));
    tab->OnEmePlaybackFailure(tab->navigation_serial());
    check(client.prompt_shown && client.saved_auto == 1,
          "Settings that come back without the choice (the user took it "
          "back) are the tab's settings from then on");

    FakeClient denied;
    auto never = Tab(denied);
    Go(*never, kFilm);
    never->OnEmePlaybackFailure(never->navigation_serial());
    never->OnPromptDecision(DrmPromptChoice::kNeverForDomain,
                            denied.prompt.prompt_id);
    never->OnConfigChanged(Enabled());
    Go(*never, Url("www.youtube.com", "/watch", "v=OTHER"));
    never->OnEmePlaybackFailure(never->navigation_serial());
    check(denied.prompt_shown,
          "...also a site taken back off the denylist: its other films ask "
          "again in the tab that chose");
    never->OnPromptDecision(DrmPromptChoice::kDismissForSession,
                            denied.prompt.prompt_id);
    Go(*never, kFilm);
    never->OnEmePlaybackFailure(never->navigation_serial());
    check(!denied.prompt_shown,
          "...but not the film the tab was asked about: it was taken off "
          "that one");
  }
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
      tab->OnConfigChanged(DenyAllKnown());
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
    // The load is given up (the user stops it, or it turns into a download)
    // and the old page then goes somewhere by itself: that is where
    // Chromium's page now is.
    FakeClient stopped;
    auto adrift = InContainer(stopped);
    stopped.host()->FireNavigated(*left_for);
    stopped.heading = DrmUrl{};
    adrift->OnChromiumNavigationCommitted(kFilm, DrmNavigationSource::kPage);
    adrift->OnEmePlaybackFailure(adrift->navigation_serial());
    check(stopped.prompt_shown,
          "With no load under way any more, what the page commits by itself "
          "is the tab moving");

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

// The user acts after the load the tab asked for was sent: what commits
// next is the user's, whatever the browser calls it.
void TestTheUserOvertakesTheTabsLoad() {
  using Act = void (*)(DrmTabController&);
  const Act acts[] = {
      [](DrmTabController& tab) { tab.OnChromiumNavigationRequested(kNetflix); },
      [](DrmTabController& tab) { tab.GoBack(); },
      [](DrmTabController& tab) { tab.GoForward(); },
      [](DrmTabController& tab) { tab.Reload(false); },
      [](DrmTabController& tab) { tab.Stop(); },
  };
  for (const Act act : acts) {
    for (const DrmNavigationSource said :
         {DrmNavigationSource::kLeavingLoad, DrmNavigationSource::kBrowser}) {
      FakeClient client;
      auto tab = Tab(client);
      Go(*tab, kNetflix);
      for (int round = 0; round < 2 * kDrmContainerLeftByItselfLimit;
           ++round) {
        client.host()->FireActivated();
        client.host()->FireNavigated(kElsewhere);
        check(!tab->has_host() && client.loaded.back() == kElsewhere,
              "setup: the tab left the container and its load was sent");
        act(*tab);
        client.heading = DrmUrl{};
        tab->OnChromiumNavigationCommitted(kNetflix, said);
      }
      check(tab->has_host(),
            "The user who acts before the tab's load commits, and ends up "
            "on the site, starts the count again each time");
    }
  }
  // The browser asking from inside the load it was told to make is not the
  // user.
  FakeClient client;
  auto tab = Tab(client);
  Go(*tab, kNetflix);
  client.hook_on = "LoadUrlInChromium";
  client.hook = [&] { tab->OnChromiumNavigationRequested(kElsewhere); };
  int rounds = 0;
  while (rounds < 2 * kDrmContainerLeftByItselfLimit && tab->has_host()) {
    ++rounds;
    client.host()->FireActivated();
    client.host()->FireNavigated(kElsewhere);
    client.heading = DrmUrl{};
    tab->OnChromiumNavigationCommitted(kNetflix, DrmNavigationSource::kBrowser);
  }
  check(rounds == kDrmContainerLeftByItselfLimit && !tab->has_host(),
        "A browser that reports its own load as a navigation it is about "
        "to make still stops at the limit");

  // ...also when it says so after the call returned (the old page had a
  // `beforeunload` to run first), sent back by a redirect or by a script.
  for (const bool by_script : {false, true}) {
    FakeClient late;
    auto second = Tab(late);
    Go(*second, kNetflix);
    rounds = 0;
    while (rounds < 2 * kDrmContainerLeftByItselfLimit && second->has_host()) {
      ++rounds;
      late.host()->FireActivated();
      late.host()->FireNavigated(kElsewhere);
      check(!second->OnChromiumNavigationRequested(kElsewhere),
            "setup: Chromium's page takes it");
      late.heading = DrmUrl{};
      if (by_script) {
        second->OnChromiumNavigationCommitted(kElsewhere,
                                              DrmNavigationSource::kBrowser);
        second->OnChromiumNavigationCommitted(kNetflix,
                                              DrmNavigationSource::kPage);
      } else {
        second->OnChromiumNavigationCommitted(kNetflix,
                                              DrmNavigationSource::kBrowser);
      }
    }
    check(rounds == kDrmContainerLeftByItselfLimit && !second->has_host(),
          "The tab's own load, reported late as a navigation about to be "
          "made, still stops at the limit");
  }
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

  // The same when the container had not moved before it went.
  FakeClient still;
  auto crashed = InContainer(still);
  still.host()->FireCrashed();
  crashed->OnUserRequestContainer();
  crashed->OnDrmActivationTimeout(still.timeout_generation);
  check(still.loaded == std::vector<DrmUrl>{kNetflix, kNetflix},
        "A crash, the user asking again before Chromium reloaded, and a "
        "container that never came up: the reload is still owed");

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

// The browser's own navigation and page commands, while a container shows.
void TestTheBrowsersCommandsGoToTheContainer() {
  FakeClient client;
  auto tab = Tab(client);
  check(!tab->OnChromiumNavigationRequested(kNetflix) && !tab->GoBack() &&
            !tab->GoForward() && !tab->Reload(false) && !tab->Stop() &&
            !tab->FocusPage() && client.calls == 0,
        "A tab without a container: every command stays Chromium's, and "
        "nothing is asked of the browser");
  Go(*tab, kNetflix);
  FakeHost* host = client.host();
  check(!tab->OnChromiumNavigationRequested(kNetflixWatch) && !tab->Reload(true) &&
            !tab->FocusPage() && host->did.empty(),
        "Before the container has a page, they are still Chromium's");
  host->FireActivated();
  const int quiet = client.calls;
  check(!tab->GoBack() && !tab->GoForward() && host->did.empty() &&
            client.calls == quiet,
        "On the container's first page back and forward are Chromium's: "
        "the container is not asked, and the browser is free to go back out "
        "of it");
  host->can_back = true;
  host->FireNavigated(kNetflix, "Home");
  check(tab->GoBack() && !tab->GoForward() && host->did.size() == 1,
        "Each way is the container's as far as it says it can go");
  host->did.clear();
  host->can_forward = true;
  host->FireNavigated(kNetflix, "Home");
  check(tab->OnChromiumNavigationRequested(kNetflixWatch) && tab->GoBack() &&
            tab->GoForward() && tab->Reload(false) && tab->Reload(true) &&
            tab->Stop() &&
            host->did == std::vector<std::string>{
                             "Navigate " + kNetflixWatch.spec, "GoBack",
                             "GoForward", "Reload", "HardReload", "Stop"} &&
            client.loaded.empty(),
        "With its page, an address inside the site and the page commands "
        "go to the container, in the order they came");
  check(!tab->OnChromiumNavigationRequested(kElsewhere) &&
            !tab->OnChromiumNavigationRequested(kDisney) &&
            host->did.size() == 6 && host->attached(),
        "Another site, dedicated or not, is Chromium's to navigate");
  tab->OnTabShownChanged(false);
  check(tab->Reload(false) && host->did.size() == 7,
        "A tab in the background still reloads its container");

  // Asked from inside a call, and the tab leaves in the same breath.
  FakeClient busy;
  auto leaving = InContainer(busy);
  FakeHost* old = busy.host();
  busy.hook_on = "OnDrmDisplayStateChanged";
  busy.hook = [&] {
    check(leaving->Reload(false), "setup: the container takes the reload");
    leaving->OnUserSwitchToChromium();
  };
  old->FireNavigated(kNetflix, "Home");
  check(old->did.empty() && !old->attached(),
        "Asked of a container the tab left before it was done: dropped");

  FakeClient queue;
  auto queued = InContainer(queue);
  queue.hook_on = "OnDrmDisplayStateChanged";
  queue.host()->can_back = true;
  queue.hook = [&] {
    queued->GoBack();
    queued->Stop();
    queued->Reload(false);
  };
  queue.host()->FireNavigated(kNetflix, "Home");
  check(queue.host()->did ==
            std::vector<std::string>{"GoBack", "Stop", "Reload"},
        "Several asked from inside one call are done in the order asked");
  Go(*leaving, kNetflix);
  leaving->OnUserRequestContainer();
  busy.host()->FireActivated();
  check(busy.host() != old && busy.host()->did.empty(),
        "...and not done to the next one");

  // Back out of the container, as the browser does it after `GoBack` said
  // no: Chromium's page goes back.
  FakeClient first;
  auto out = InContainer(first);
  check(!out->GoBack(), "setup: the container's first page");
  Go(*out, kElsewhere);
  check(out->state() == DrmTabState::kChromium && first.hosts_left() == 0 &&
            first.loaded.empty(),
        "Chromium going back takes the tab out of the container");

  // The page Chromium goes back to is one the container's site holds too:
  // the user browsed the site in Chromium before the film was switched, or
  // the tab moved inside the site while the container was starting.
  for (const bool prompted : {true, false}) {
    DrmRoutingConfig config = Enabled();
    config.auto_switch_dedicated_domains = !prompted;
    FakeClient site;
    auto in = Tab(site, false, config);
    Commit(site, *in, kNetflix);
    Commit(site, *in, kNetflixWatch);
    if (prompted) {
      in->OnEmePlaybackFailure(in->navigation_serial());
      in->OnPromptDecision(DrmPromptChoice::kThisFilmOnly,
                           site.prompt.prompt_id);
    }
    FakeHost* film = site.host();
    film->FireActivated();
    film->FireNavigated(kNetflixWatch, "Film");
    check(in->state() == DrmTabState::kSystemContainer && !in->GoBack(),
          "setup: in the container on its first page, back is Chromium's");
    Commit(site, *in, kNetflix);
    check(in->state() == DrmTabState::kActivating && site.host() != film &&
              !film->attached() && film->did.empty() &&
              site.host()->params.initial_url == kNetflix.spec &&
              in->display_state().navigation.url == kNetflix.spec &&
              site.loaded.empty() && site.hosts_left() == 1,
          "Chromium going back inside the site moves the tab there: that "
          "page gets a container of its own, and Chromium is sent nowhere");
  }
}

// An address the container was sent to and had not reached when it went.
// The browser loads the parked page again where it is parked: a discarded
// background tab coming back, an error page reloading itself.
void TestTheParkedPageLoadedAgain() {
  FakeClient client;
  auto tab = InContainer(client);  // Chromium's page is parked at kNetflix.
  FakeHost* host = client.host();
  host->FireNavigated(kNetflixWatch, "Film");
  const size_t hosts = client.hosts.size();
  Go(*tab, kNetflix);
  check(tab->state() == DrmTabState::kSystemContainer &&
            client.hosts.size() == hosts && host->survived &&
            tab->display_state().navigation.url == kNetflixWatch.spec &&
            client.loaded.empty(),
        "The browser loading the parked page again where it was takes the "
        "tab nowhere: the container and its film stay");
  tab->OnUserSwitchToChromium();
  check(client.loaded == std::vector<DrmUrl>{kNetflixWatch},
        "...and Chromium's page is still owed the address the container "
        "went on to");

  const uint64_t serial = tab->navigation_serial();
  Go(*tab, kNetflixWatch);
  Go(*tab, kNetflixWatch);
  check(tab->navigation_serial() == serial + 2,
        "Out of a container, a page loaded again is a navigation like any "
        "other");

  // Not the same as the browser taking the page somewhere else in the site.
  FakeClient moved;
  auto other = InContainer(moved);
  moved.host()->FireNavigated(kNetflixWatch, "Film");
  Go(*other, Url("www.netflix.com", "/title/2"));
  moved.host()->FireActivated();
  Go(*other, kNetflix);
  check(other->state() == DrmTabState::kActivating && moved.hosts.size() == 3,
        "Each other page of the site the browser takes Chromium's page to "
        "moves the tab, the one it was first parked at included");

  // Where Chromium's page is also when what it committed did not count.
  FakeClient adrift;
  auto drifted = InContainer(adrift);  // Parked at kNetflix.
  adrift.host()->FireNavigated(kNetflixWatch, "Film");
  drifted->OnUserSwitchToChromium();  // Chromium is owed kNetflixWatch...
  drifted->OnChromiumNavigationCommitted(Url("www.netflix.com", "/title/2"),
                                         DrmNavigationSource::kPage);
  adrift.heading = DrmUrl{};  // ...and that load is given up.
  drifted->OnUserRequestContainer();
  adrift.host()->FireActivated();
  const size_t before = adrift.hosts.size();
  check(!drifted->GoBack(), "setup: back is Chromium's");
  Commit(adrift, *drifted, kNetflix);
  check(drifted->state() == DrmTabState::kActivating &&
            adrift.hosts.size() == before + 1,
        "A page the old page went to by itself is where Chromium's page "
        "is: back from there to where it was first parked moves the tab");
}

void TestWhereTheTabWasHeading() {
  // What happens between the address being typed and the container going.
  enum class Then { kNothing, kSameAddress, kStop, kArrivedAndBack, kBrowser,
                    kParkedPageCommits, kNoPage, kLoadEndsThere };
  for (const Then then : {Then::kNothing, Then::kSameAddress, Then::kStop,
                          Then::kArrivedAndBack, Then::kBrowser,
                          Then::kParkedPageCommits, Then::kNoPage,
                          Then::kLoadEndsThere}) {
    FakeClient client;
    auto tab = InContainer(client);
    FakeHost* host = client.host();
    check(tab->OnChromiumNavigationRequested(kNetflixWatch),
          "setup: the container takes the address");
    std::vector<DrmUrl> owed = {kNetflixWatch};
    switch (then) {
      case Then::kNothing:
        break;
      case Then::kSameAddress:  // Its old page's title, or that it loads.
        host->FireNavigated(kNetflix, "Loading");
        break;
      case Then::kStop:
        check(tab->Stop(), "setup: the container takes the stop");
        owed = {kNetflix};
        break;
      case Then::kArrivedAndBack:
        host->FireNavigated(kNetflixWatch);
        host->FireNavigated(kNetflix);
        owed = {kNetflix};
        break;
      case Then::kBrowser:
        Go(*tab, kElsewhere);
        owed.clear();
        break;
      case Then::kParkedPageCommits:  // By itself: a script, a refresh.
        tab->OnChromiumNavigationCommitted(kNetflix,
                                           DrmNavigationSource::kPage);
        break;
      case Then::kNoPage:  // An address that names no site says nothing.
        host->FireAddress("about:blank");
        break;
      case Then::kLoadEndsThere: {
        // The load fails, or becomes a download: over, and no new address.
        DrmNavigationState state;
        state.url = kNetflix.spec;
        state.is_loading = true;
        tab->OnDrmNavigationStateChanged(state);
        state.is_loading = false;
        tab->OnDrmNavigationStateChanged(state);
        owed = {kNetflix};
        break;
      }
    }
    if (then != Then::kBrowser) {
      host->FireCrashed();
    }
    check(!tab->has_host() && client.loaded == owed,
          "A container that goes before it reached the address it was sent "
          "to: Chromium's page is owed that address. Once the container "
          "moved, its load ended where it was, or it was asked for "
          "something else, it is owed where the container is; once the "
          "browser moved the tab itself, nothing");
  }
  FakeClient client;
  auto tab = InContainer(client);
  tab->OnChromiumNavigationRequested(kNetflixWatch);
  client.host()->FireCrashed();
  tab->OnUserRequestContainer();
  client.host()->FireActivated();
  client.host()->FireCrashed();
  check(client.hosts.size() == 2 &&
            client.loaded == (std::vector<DrmUrl>{kNetflixWatch, kNetflix}),
        "Where one container was heading is not where the next one is");
}

void TestShortcuts() {
  FakeClient client;
  auto tab = Tab(client);
  Go(*tab, kNetflix);
  FakeHost* host = client.host();
  host->FireShortcut(DrmHostShortcut::kNewTab);
  check(client.shortcuts.empty(),
        "A container that has no page yet has no shortcuts to report");
  host->FireActivated();
  host->FireShortcut(DrmHostShortcut::kFocusLocation);
  host->FireShortcut(DrmHostShortcut::kReload);
  check(client.shortcuts ==
            std::vector<DrmHostShortcut>{DrmHostShortcut::kFocusLocation,
                                         DrmHostShortcut::kReload} &&
            host->did.empty() && host->survived,
        "A browser shortcut typed into the container is the browser's to "
        "run");

  // Reported from inside a call the controller made, and the tab leaves
  // the container in the same breath.
  client.shortcuts.clear();
  client.hook_on = "OnDrmDisplayStateChanged";
  client.hook = [&] {
    host->FireShortcut(DrmHostShortcut::kNewTab);
    check(client.shortcuts.empty(),
          "A shortcut is not run from inside another call to the browser");
    tab->OnUserSwitchToChromium();
  };
  host->FireNavigated(kNetflix, "Home");
  check(client.shortcuts ==
            std::vector<DrmHostShortcut>{DrmHostShortcut::kNewTab} &&
            !host->attached(),
        "...and is the browser's to run even if the tab left that "
        "container meanwhile");
  Go(*tab, kNetflix);
  tab->OnUserRequestContainer();
  host = client.host();
  host->FireActivated();

  // Typed into a container that the controller has hidden by the time the
  // report arrives.
  client.shortcuts.clear();
  client.tab_shown = false;
  tab->OnTabShownChanged(false);
  host->FireShortcut(DrmHostShortcut::kCloseTab);
  check(client.shortcuts.empty() && !host->visible,
        "A shortcut from a container that is hidden is not run: the tab in "
        "front is another one now");
  client.tab_shown = true;
  tab->OnTabShownChanged(true);

  // The shortcut closes the tab, and with it the controller.
  client.hook_on = "RunDrmHostShortcut";
  client.hook = [&tab] { tab.reset(); };
  host->FireShortcut(DrmHostShortcut::kCloseTab);
  check(!tab && host->survived && !host->attached() &&
            client.graveyard.size() == 2,
        "Closing the tab from its shortcut destroys the controller and "
        "detaches the host, which outlives the call");
}

void TestTheKeyboard() {
  for (const bool typing_elsewhere : {false, true}) {
    FakeClient client;
    client.page_area_has_keyboard = !typing_elsewhere;
    auto tab = Tab(client);
    Go(*tab, kNetflix);
    FakeHost* host = client.host();
    host->FireActivated();
    check(host->visible && host->focus_calls == (typing_elsewhere ? 0 : 1),
          "A container that shows takes the keyboard if the page area has "
          "it, and leaves it alone if the user is typing somewhere else");
    check(tab->FocusPage() && host->focus_calls == (typing_elsewhere ? 1 : 2),
          "The browser giving the keyboard to the page gives it to the "
          "container");
  }
  {
    // Asked while the container is not yet told to show.
    FakeClient client;
    client.page_area_has_keyboard = false;
    auto tab = Tab(client);
    Go(*tab, kNetflix);
    FakeHost* host = client.host();
    bool took = false;
    client.hook_on = "OnDrmDisplayStateChanged";
    client.hook = [&] { took = tab->FocusPage(); };
    host->FireActivated();
    check(took && host->visible && host->focus_calls == 1 &&
              client.trace.back() == "host.Focus",
          "Asked for the keyboard before the container was told to show: "
          "it gets it once it is, not never");
  }
  {
    FakeClient client;
    auto tab = Tab(client, false, Enabled(), /*shown=*/false);
    Go(*tab, kNetflix);
    FakeHost* host = client.host();
    host->FireActivated();
    check(tab->FocusPage() && host->focus_calls == 0,
          "A container in a background tab is not given the keyboard");
    client.page_area_has_keyboard = false;
    client.tab_shown = true;
    tab->OnTabShownChanged(true);
    check(host->visible && host->focus_calls == 0,
          "...nor when the tab is shown, unless the browser then says so");
    check(tab->FocusPage() && host->focus_calls == 1, "...as here");
    // Asked for the keyboard and hidden again before it was given.
    tab->OnTabShownChanged(false);
    client.hook_on = "host.SetVisible";
    client.hook = [&] {
      tab->FocusPage();
      tab->OnTabShownChanged(false);
    };
    tab->OnTabShownChanged(true);
    check(!host->visible && host->focus_calls == 1,
          "setup: hidden again before the keyboard was given");
    tab->OnTabShownChanged(true);
    check(host->visible && host->focus_calls == 1,
          "What a tab was owed when it was hidden is not kept for when it "
          "is shown again");
  }
  {
    FakeClient client;
    auto tab = Tab(client, false, Enabled(), /*shown=*/false);
    Go(*tab, kNetflix);
    client.host()->FireActivated();
    client.page_area_has_keyboard = false;
    client.tab_shown = true;
    tab->OnTabShownChanged(true);
    check(client.host()->visible && client.host()->focus_calls == 0,
          "A container that got its page in the background owes itself "
          "nothing when the tab is shown");
  }
  {
    // The keyboard asked for one container is not given to the next.
    FakeClient client;
    auto tab = InContainer(client);
    client.page_area_has_keyboard = false;
    client.hook_on = "OnDrmDisplayStateChanged";
    client.hook = [&] {
      tab->FocusPage();
      Go(*tab, kDisney);
    };
    client.host()->FireNavigated(kNetflix, "Home");
    client.host()->FireActivated();
    check(client.hosts.size() == 2 && client.host()->visible &&
              client.host()->focus_calls == 0 && client.hosts[0]->focus_calls == 1,
          "Asked for a container the tab then left: the next one is not "
          "given the keyboard for it");
  }
  {
    // What the browser knows of the container's keyboard.
    FakeClient client;
    auto tab = InContainer(client);
    FakeHost* host = client.host();
    host->FireFocus(true);
    check(client.container_focused, "The browser hears that the container "
                                    "took the keyboard");
    host->FireFocus(false);
    host->FireFocus(true);
    check(client.container_focused, "...and each change after");
    const size_t calls = client.trace.size();
    host->FireFocus(true);
    check(client.trace.size() == calls, "...but not the same thing twice");
    host->FireCrashed();
    check(!client.container_focused && !host->attached(),
          "A container that goes with the keyboard: the browser is told it "
          "no longer has it");
    Go(*tab, kNetflix);
    tab->OnUserRequestContainer();
    check(!client.container_focused,
          "...and the next container starts without it");
  }
  {
    // A tab that goes to the background with the keyboard in its container.
    FakeClient client;
    auto tab = InContainer(client);
    FakeHost* host = client.host();
    host->FireFocus(true);
    client.tab_shown = false;
    tab->OnTabShownChanged(false);
    check(!client.container_focused && !host->visible,
          "A container the controller hides no longer has the keyboard, "
          "whether or not it says so");
    client.tab_shown = true;
    tab->OnTabShownChanged(true);
    check(!client.container_focused && host->visible,
          "...and does not have it back by being shown");
    host->FireFocus(true);
    check(client.container_focused, "...until it says it took it");
  }
}

// The Profile's cookies for the site go into the container before its first
// request; what the container reports for the site goes back.
void TestProfileCookies() {
  FakeClient client;
  client.answer_at_once = false;
  auto tab = Tab(client);
  Go(*tab, kNetflix);
  FakeHost* host = client.host();
  check(client.cookie_reads == std::vector<DrmUrl>{kNetflix} &&
            host->attach_calls == 0 && client.parked &&
            tab->display_state().activating &&
            client.timeout_generation != 0,
        "The site's cookies are read before the container is attached, "
        "with the activation's deadline already running");
  client.DeliverCookies(0, {Cookie("id", "netflix.com"),
                            Cookie("id", "netflix.com"),
                            Cookie("other", "example.com"),
                            Cookie("old", "netflix.com", 999)});
  check(host->attach_calls == 1 &&
            host->params.initial_cookies ==
                DrmCookieList{Cookie("id", "netflix.com")},
        "The container starts with only the site's live cookies, each once");
  client.DeliverCookies(0, {Cookie("late", "netflix.com")});
  check(host->attach_calls == 1,
        "A second answer to the same read attaches nothing");

  host->FireCookies({Cookie("id", "netflix.com")});
  check(client.written.empty(),
        "Nothing is written back before the container has its page");
  host->FireActivated();
  const DrmCookieRecord a = Cookie("a", "netflix.com", 5000);
  const DrmCookieRecord b = Cookie("b", "netflix.com", 5000);
  const DrmCookieRecord id = Cookie("id", "netflix.com");
  const DrmCookieRecord ad = Cookie("ad", "tracker.example");
  host->FireCookies({id, a, b, ad});
  check(client.written.size() == 1 && client.written_for == kNetflix &&
            client.written[0] == (DrmCookieList{a, b}) &&
            client.deleted[0].empty(),
        "Only the site's cookies go back to the Profile, and not the ones "
        "the container was started with");
  host->FireCookies({b, id, a});
  host->FireCookies({b, a, b, id, ad});
  check(client.written.size() == 1,
        "The same cookies in another order, or listed twice, are not "
        "written again");
  DrmCookieRecord a2 = a;
  a2.value = "renewed";
  host->FireCookies({id, a2});
  check(client.written.size() == 2 &&
            client.written[1] == DrmCookieList{a2} &&
            client.deleted[1] == DrmCookieList{b},
        "A cookie the container changed is set, one it no longer has is "
        "deleted from the Profile, and one it left alone is not written");
  host->FireCookiesFor(kNetflixWatch.spec, {});
  host->FireCookiesFor("about:blank", {});
  host->FireCookiesFor("", {});
  check(client.written.size() == 2,
        "A report for another page than the tab is on is dropped: it does "
        "not say what is gone from this one");
  DrmCookieRecord watch = Cookie("w", "netflix.com", 5000);
  watch.path = "/watch";
  host->FireNavigated(kNetflixWatch);
  host->FireCookies({id, a2, watch});
  const DrmCookieRecord c = Cookie("c", "netflix.com", 5000);
  host->FireNavigated(kNetflix);
  host->FireCookies({id, a2, c});
  check(client.written.size() == 4 &&
            client.written[2] == DrmCookieList{watch} &&
            client.written[3] == DrmCookieList{c} &&
            client.deleted[2].empty() && client.deleted[3].empty(),
        "A cookie that is not sent to the page the tab is on is not gone");
  host->FireNavigated(kNetflixWatch);
  host->FireCookies({id, a2, c});
  host->FireNavigated(kNetflix);
  check(client.written.size() == 5 && client.written[4].empty() &&
            client.deleted[4] == DrmCookieList{watch},
        "...and is gone when the page it is sent to no longer has it");
  host->FireCookies({});
  check(client.written.size() == 5,
        "A report with no cookie, where some were known, is not taken at "
        "its word the first time");
  host->FireCookies({id, a2, c});
  host->FireCookies({});
  host->FireNavigated(kNetflixWatch);
  host->FireCookies({});
  host->FireNavigated(kNetflix);
  check(client.written.size() == 5,
        "...nor when the cookies were there in between, nor when the one "
        "before it was for another page");
  host->FireCookies({});
  host->FireCookiesFor(kNetflixWatch.spec, {});
  check(client.written.size() == 5, "setup: one for this page, once");
  host->FireCookies({});
  check(client.written.size() == 6 && client.written[5].empty() &&
            client.deleted[5] == (DrmCookieList{a2, c, id}),
        "Two in a row for the page are a store that holds none: each one "
        "it was known to hold for the page is deleted, the ones it started "
        "with included");
  host->FireCookies({});
  host->FireCookies({ad});
  check(client.written.size() == 6,
        "...once; nothing of another site is written or deleted");

  // Reported from inside a call the controller made, and the tab leaves
  // the container in the same breath.
  client.hook_on = "OnDrmDisplayStateChanged";
  client.hook = [&] {
    host->FireCookies({a, c});
    host->FireCookies({c});
    host->FireCookies({a, b});
    check(client.written.size() == 6,
          "Cookies are not written from inside another call to the browser");
    tab->OnUserSwitchToChromium();
  };
  host->FireNavigated(kNetflix, "Home");
  check(client.written.size() == 7 &&
            client.written[6] == (DrmCookieList{a, b}) &&
            client.deleted[6] == DrmCookieList{c} && !host->attached(),
        "...and what the container had reported is still written when the "
        "tab left it meanwhile");

  for (const bool destroyed : {false, true}) {
    // Reported, and the tab closed or its controller destroyed, in the same
    // breath.
    FakeClient last;
    auto leaving = InContainer(last);
    FakeHost* reporting = last.host();
    last.hook_on = "OnDrmDisplayStateChanged";
    last.hook = [&] {
      reporting->FireCookies({a});
      if (destroyed) {
        leaving.reset();
      } else {
        last.tab_closed = true;
        leaving->OnTabClosed();
      }
    };
    reporting->FireNavigated(kNetflix, "Home");
    check(last.written == std::vector<DrmCookieList>{{a}} &&
              last.hosts_left() == 0,
          "What a container reported just before its tab closed or its "
          "controller was destroyed is written, once");
  }

  // Another site: its own read, and the first one's answer is not its.
  Go(*tab, kDisney);
  FakeHost* disney = client.host();
  check(client.cookie_reads.size() == 2 && client.cookie_reads[1] == kDisney &&
            disney->attach_calls == 0,
        "Another site's container reads that site's cookies");
  client.DeliverCookies(0, {Cookie("id", "netflix.com")});
  check(disney->attach_calls == 0,
        "An answer to an older read attaches nothing");
  client.DeliverCookies(1, {Cookie("d", "disneyplus.com"),
                            Cookie("id", "netflix.com")});
  check(disney->attach_calls == 1 &&
            disney->params.initial_cookies ==
                DrmCookieList{Cookie("d", "disneyplus.com")},
        "...and starts with none of the first site's");
  disney->FireActivated();
  disney->FireCookies({a, Cookie("d", "disneyplus.com")});
  check(client.written.size() == 7,
        "...nor writes the first site's back under the second");

  // Out of the container and back in: what was written before the tab left
  // is written again, since the Profile may have changed meanwhile.
  FakeClient back;
  auto returning = InContainer(back);
  back.host()->FireCookies({a});
  returning->OnUserSwitchToChromium();
  returning->OnUserRequestContainer();
  back.host()->FireActivated();
  back.host()->FireCookies({a});
  check(back.written.size() == 2,
        "A new container writes the site's cookies even if the last one "
        "wrote the same");

  // The Profile never answers.
  FakeClient silent;
  silent.answer_at_once = false;
  auto waiting = Tab(silent);
  Go(*waiting, kNetflix);
  waiting->OnDrmActivationTimeout(silent.timeout_generation);
  check(waiting->state() == DrmTabState::kChromium && silent.attaches() == 0 &&
            silent.hosts_left() == 0 && !silent.parked,
        "Cookies that never come are an activation that never happened");
  silent.DeliverCookies(0, {Cookie("id", "netflix.com")});
  check(silent.attaches() == 0 && silent.hosts.size() == 1,
        "...and coming after all, they start nothing");

  FakeClient left;
  left.answer_at_once = false;
  auto leaver = Tab(left);
  Go(*leaver, kNetflix);
  leaver->OnUserSwitchToChromium();
  const int calls_before = left.calls;
  left.DeliverCookies(0, {Cookie("id", "netflix.com")});
  check(left.calls == calls_before && left.hosts_left() == 0,
        "An answer for a container the tab no longer has is dropped: not "
        "even the time is asked");

  FakeClient gone;
  gone.answer_at_once = false;
  auto closing = Tab(gone);
  Go(*closing, kNetflix);
  closing.reset();
  gone.DeliverCookies(0, {Cookie("id", "netflix.com")});
  check(gone.attaches() == 0 && gone.hosts_left() == 0,
        "Cookies that arrive after the tab is gone touch nothing");

  {
    // The Profile no longer has a cookie (the user signed out in Chromium)
    // and the kept store would not let go of it.
    FakeClient stale;
    auto signed_out = Tab(stale);
    Go(*signed_out, kNetflix);
    FakeHost* kept = stale.host();
    kept->FireActivationFailed(kDrmStaleCookieFailure);
    Go(*signed_out, kNetflixWatch);
    check(signed_out->state() == DrmTabState::kChromium &&
              stale.hosts_left() == 0 && stale.hosts.size() == 1 &&
              !stale.parked && stale.written.empty() &&
              signed_out->activation_failure() == kDrmStaleCookieFailure,
          "A store that kept a cookie the Profile no longer has is no "
          "container: the tab stays in Chromium on that site, nothing of "
          "the store is written to the Profile, and the reason is there to "
          "be logged");
    signed_out->OnUserRequestContainer();
    check(signed_out->activation_failure().empty() &&
              stale.hosts.size() == 2,
          "...until the user asks for the container, which tries again");
  }

  // The tab is switched away from: the container is hidden, and what it
  // then reports is written like any other.
  FakeClient hidden;
  auto behind = InContainer(hidden);
  behind->OnTabShownChanged(false);
  hidden.host()->FireCookies({a});
  check(!hidden.host()->visible &&
            hidden.written == std::vector<DrmCookieList>{{a}},
        "What a hidden container reports is written");

  // A host that reports no cookies keeps its store to itself.
  FakeClient mute;
  mute.hosts_report_cookies = false;
  auto unreported = Tab(mute);
  Go(*unreported, kNetflix);
  check(mute.cookie_reads.empty() && mute.attaches() == 1 &&
            mute.host()->params.initial_cookies.empty() &&
            !mute.host()->params.storage.allow_cookie_sync_from_profile &&
            !mute.host()->params.storage.allow_cookie_writeback_to_profile &&
            mute.host()->params.storage.persistent,
        "A host that reports no cookies is given none of the Profile's and "
        "is told so: its store, still the Profile's own, is left as it is");
  mute.host()->FireActivated();
  mute.host()->FireCookies({a});
  check(mute.written.empty(),
        "...and what it reports all the same is not written");

  FakeClient otr;
  auto incognito = Tab(otr, /*is_otr=*/true);
  Go(*incognito, kNetflix);
  otr.host()->FireActivated();
  const int asked = otr.calls;
  otr.host()->FireCookies({Cookie("id", "netflix.com")});
  check(otr.cookie_reads.empty() && otr.written.empty() &&
            otr.calls == asked &&
            otr.host()->params.initial_cookies.empty(),
        "Incognito reads nothing from a Profile and writes nothing to one");
}

// A store does not give back every attribute it was given.
void TestWhatAStoreGivesBackDifferently() {
  FakeClient client;
  DrmCookieRecord session = Cookie("session", "netflix.com", 5000);
  session.http_only = true;
  session.same_site = DrmSameSite::kUnspecified;
  client.profile_cookies = {session};
  auto tab = InContainer(client);
  FakeHost* host = client.host();
  DrmCookieRecord read = session;
  read.same_site = DrmSameSite::kNone;
  read.http_only = false;
  host->FireCookies({read});
  host->FireCookies({read});
  check(client.written.empty() && client.deleted.empty(),
        "The Profile's own cookie coming back with its value and another "
        "SameSite and HttpOnly is not written over the Profile's");
  const DrmCookieRecord fresh = Cookie("fresh", "netflix.com", 5000);
  host->FireCookies({read, fresh});
  check(client.written == std::vector<DrmCookieList>{{fresh}} &&
            client.deleted[0].empty(),
        "...also not along with one that is new");
  read.value = "renewed";
  host->FireCookies({read, fresh});
  DrmCookieRecord renewed = session;
  renewed.value = "renewed";
  check(client.written.size() == 2 &&
            client.written[1] == DrmCookieList{renewed},
        "With another value (a session that rolls) it is written with that "
        "value, and with the SameSite and HttpOnly it was known with: not "
        "as `None`, which the store says of every cookie written with none");
  DrmCookieRecord later = session;
  later.expires_unix_sec = 6000;
  later.value = "renewed";
  later.secure = false;
  host->FireCookies({later, fresh});
  DrmCookieRecord kept = renewed;
  kept.expires_unix_sec = 6000;
  check(client.written.size() == 3 &&
            client.written[2] == DrmCookieList{kept} &&
            client.deleted[1].empty() && client.deleted[2].empty(),
        "A later expiry is written, with the Secure and the rest it was "
        "known with");

  // Known cookies reported with invalid attributes (non-Secure SameSite=None,
  // or a `__Host-` cookie reported as non-Secure) keep their known attributes
  // before filtering so they are not dropped and deleted from the Profile.
  {
    FakeClient misreported;
    DrmCookieRecord plain_lax = Cookie("session", "netflix.com", 5000);
    plain_lax.secure = false;
    plain_lax.same_site = DrmSameSite::kLax;
    DrmCookieRecord other = Cookie("other", "netflix.com", 5000);
    misreported.profile_cookies = {plain_lax, other};
    auto t = InContainer(misreported);
    DrmCookieRecord bad_none = plain_lax;
    bad_none.same_site = DrmSameSite::kNone;
    misreported.host()->FireCookies({bad_none, other});
    check(misreported.written.empty() && misreported.deleted.empty(),
          "A known non-Secure Lax cookie reported as SameSite=None along with "
          "another cookie is not dropped or deleted from the Profile");
  }
  {
    FakeClient host_prefix;
    DrmCookieRecord host_cookie = Cookie("__Host-id", kNetflix.host, 5000);
    host_cookie.host_only = true;
    host_cookie.path = "/";
    host_cookie.secure = true;
    DrmCookieRecord other = Cookie("other", "netflix.com", 5000);
    host_prefix.profile_cookies = {host_cookie, other};
    auto t = InContainer(host_prefix);
    DrmCookieRecord bad_host = host_cookie;
    bad_host.secure = false;
    host_prefix.host()->FireCookies({bad_host, other});
    check(host_prefix.written.empty() && host_prefix.deleted.empty(),
          "A known __Host- cookie reported as non-Secure is not dropped or "
          "deleted from the Profile");
  }

  // A record that is not as the contract has it: the report is no report.
  FakeClient dotted;
  DrmCookieRecord host_only = Cookie("h", kNetflix.host, 5000);
  host_only.host_only = true;
  dotted.profile_cookies = {session, host_only};
  auto third = InContainer(dotted);
  DrmCookieRecord with_dot = session;
  with_dot.domain = ".netflix.com";
  DrmCookieRecord no_path = session;
  no_path.path = "";
  for (const DrmCookieRecord& bad : {with_dot, no_path}) {
    dotted.host()->FireCookies({host_only, bad});
    dotted.host()->FireCookies({host_only, bad});
    dotted.host()->FireCookies({bad});
    dotted.host()->FireCookies({bad});
  }
  check(dotted.written.empty() && dotted.deleted.empty(),
        "A report with a domain cookie given with its leading dot, or a "
        "cookie with no path, deletes nothing and writes nothing, however "
        "often it comes");
  dotted.host()->FireCookies({host_only});
  check(dotted.deleted == std::vector<DrmCookieList>{{session}},
        "...and a well-formed one without the cookie does");

  FakeClient again;
  again.profile_cookies = {session};
  auto second = InContainer(again);
  again.host()->FireCookies({});
  second->OnUserSwitchToChromium();
  second->OnUserRequestContainer();
  again.host()->FireActivated();
  check(again.hosts.size() == 2 && second->display_state().in_container,
        "setup: the tab is in another container on the same page");
  again.host()->FireCookies({});
  check(again.written.empty() && again.deleted.empty(),
        "A report with no cookie from the container before does not make "
        "this one's the second");
}

// The one rule both platforms' hosts check their store by.
// A cookie's partition (CHIPS) is part of which cookie it is, and of the
// partitions only the page's own crosses.
void TestPartitionedCookies() {
  const DrmCookieRecord own = Cookie("session", "netflix.com", 5000);
  DrmCookieRecord in_site = own;
  in_site.partition_site = "netflix.com";
  DrmCookieRecord embedded = own;
  embedded.partition_site = "example.com";
  DrmCookieRecord nested = in_site;
  nested.partition_cross_site_ancestor = true;

  check(DrmCookiesToDelete({own}, {in_site, own, embedded, nested}) ==
            (DrmCookieList{in_site, embedded, nested}) &&
            DrmCookiesToDelete({in_site}, {own, in_site}) ==
                DrmCookieList{own},
        "The site's own cookie and the ones of its name in a partition, or "
        "set under a cross-site ancestor, are each another cookie");
  check(DrmCheckInitialCookies({own, in_site}, {in_site, own}).empty() &&
            DrmCheckInitialCookies({own}, {in_site}) ==
                kDrmStaleCookieFailure &&
            DrmCheckInitialCookies({own, in_site}, {own}) ==
                kDrmCookieNotWrittenFailure &&
            DrmCheckInitialCookies({in_site}, {in_site, nested}) ==
                kDrmStaleCookieFailure,
        "A store that holds the cookie in another partition than was "
        "given does not hold what was given");
  DrmCookieRecord with_scheme = in_site;
  with_scheme.partition_site = "https://netflix.com";
  DrmCookieRecord with_dot = in_site;
  with_dot.partition_site = ".netflix.com";
  DrmCookieRecord ancestor_of_none = own;
  ancestor_of_none.partition_cross_site_ancestor = true;
  check(IsWellFormedDrmCookie(in_site) && IsWellFormedDrmCookie(nested) &&
            IsWellFormedDrmCookie(embedded) &&
            !IsWellFormedDrmCookie(with_scheme) &&
            !IsWellFormedDrmCookie(with_dot) &&
            !IsWellFormedDrmCookie(ancestor_of_none),
        "A record's partition is none or a canonical domain, not the "
        "address an engine gives, and only a partition has an ancestor");

  FakeClient client;
  client.profile_cookies = {own, in_site, embedded, nested};
  auto tab = InContainer(client);
  FakeHost* host = client.host();
  check(host->params.initial_cookies == (DrmCookieList{own, in_site}),
        "Of the Profile's cookies for the site, its own and its own "
        "partition's go in, each with its partition; not the one it has "
        "embedded in another site, nor one set under a cross-site ancestor");
  const size_t calls = client.trace.size();
  host->FireCookies({in_site, own, in_site});
  host->FireCookies({in_site, own});
  check(client.trace.size() == calls,
        "The two reported in another order, or one of them twice, is what "
        "was known: nothing is asked of the browser");
  DrmCookieRecord rolled = in_site;
  rolled.value = "rolled";
  host->FireCookies({own, rolled});
  check(client.written == std::vector<DrmCookieList>{{rolled}} &&
            client.deleted[0].empty(),
        "The partitioned one changing is written to the Profile with its "
        "partition, and the site's own is left as it is");
  host->FireCookies({rolled});
  check(client.deleted.size() == 2 &&
            client.deleted[1] == DrmCookieList{own} &&
            client.written[1].empty(),
        "The site's own going is deleted, not the partitioned one");
  host->FireCookies({rolled, embedded, nested});
  check(client.written.size() == 2,
        "One reported in another site's partition, or under a cross-site "
        "ancestor, is not this page's and is not written to the Profile");
  host->FireCookies({with_scheme});
  host->FireCookies({with_scheme});
  check(client.written.size() == 2 && client.deleted.size() == 2,
        "A report with a partition that is not a canonical domain is "
        "dropped whole");

  // A host must not list cross-site-ancestor partitioned cookies in store
  // reads: if one slips through, OnStoreRead / OnStoreReadBack fails as
  // cookie-store-unread without queuing it for deletion.
  {
    DrmInitialCookies plan({own});
    check(!plan.OnStoreRead(true, {own, nested}) && !plan.passed() &&
              plan.failure() == kDrmCookieStoreUnreadFailure &&
              plan.to_delete().empty() && plan.to_write().empty(),
          "OnStoreRead rejects any cookie with partition_cross_site_ancestor "
          "as cookie-store-unread without adding it to to_delete");
  }
  {
    DrmInitialCookies plan({own});
    check(plan.OnStoreRead(true, {own}) && plan.OnDeleted({}) &&
              plan.OnWritten({DrmCookieWrite::kWritten}) &&
              !plan.OnStoreReadBack(true, {own, nested}) && !plan.passed() &&
              plan.failure() == kDrmCookieStoreUnreadFailure &&
              plan.to_delete().empty() && plan.to_write().empty(),
          "OnStoreReadBack rejects any cookie with "
          "partition_cross_site_ancestor as cookie-store-unread");
  }
  // A known partitioned cookie misreported as non-Secure keeps its known
  // Secure attribute before filtering and is not deleted from the Profile.
  {
    FakeClient misreported_part;
    misreported_part.profile_cookies = {own, in_site};
    auto t = InContainer(misreported_part);
    DrmCookieRecord plain_part = in_site;
    plain_part.secure = false;
    misreported_part.host()->FireCookies({own, plain_part});
    check(misreported_part.written.empty() &&
              misreported_part.deleted.empty(),
          "A known partitioned cookie reported as non-Secure is not dropped "
          "or deleted from the Profile");
  }
}

void TestInitialCookiesRule() {
  const DrmCookieRecord a = Cookie("a", "netflix.com");
  const DrmCookieRecord b = Cookie("b", "netflix.com");
  DrmCookieRecord a_other = a;
  a_other.value = "other";
  DrmCookieRecord a_path = a;
  a_path.path = "/watch";
  DrmCookieRecord a_host = a;
  a_host.host_only = true;
  DrmCookieRecord a_domain = a;
  a_domain.domain = "www.netflix.com";
  DrmCookieRecord a_read = a;
  a_read.same_site = DrmSameSite::kNone;
  a_read.expires_unix_sec = 77;
  DrmCookieRecord a_script = a;
  a_script.http_only = !a.http_only;
  DrmCookieRecord a_plain = a;
  a_plain.secure = !a.secure;

  check(DrmCookiesToDelete({a}, {a_other, b, a_path, a_host, a_domain}) ==
            (DrmCookieList{b, a_path, a_host, a_domain}),
        "What a store holds and was not given is deleted: another name, "
        "path, domain or host-only; not the same cookie with another value");
  check(DrmCookiesToDelete({}, {a, b}) == (DrmCookieList{a, b}) &&
            DrmCookiesToDelete({a, b}, {}).empty(),
        "Given none, all of it; holding none, nothing");

  check(DrmCheckInitialCookies({a, b}, {b, a_read}).empty() &&
            DrmCheckInitialCookies({a}, {a_other}).empty() &&
            DrmCheckInitialCookies({}, {}).empty(),
        "The store holding each cookie given, in any order and whatever "
        "value, SameSite and expiry the read says of it, passes: a read "
        "may come without values");
  check(DrmCheckInitialCookies({a}, {a_script}) ==
                kDrmCookieNotWrittenFailure &&
            DrmCheckInitialCookies({a}, {a_plain}) ==
                kDrmCookieNotWrittenFailure,
        "Holding it with another HttpOnly or Secure fails: a session "
        "cookie a script can read is not the one that was given");
  for (const DrmCookieRecord& extra : {b, a_path, a_host, a_domain}) {
    check(DrmCheckInitialCookies({a}, {a, extra}) == kDrmStaleCookieFailure,
          "One more than was given fails: it was not deleted");
  }
  check(DrmCheckInitialCookies({}, {a}) == kDrmStaleCookieFailure,
        "...also when none was given");
  check(DrmCheckInitialCookies({a}, {a, a}) == kDrmStaleCookieFailure &&
            DrmCheckInitialCookies({a}, {a, a_script}) ==
                kDrmStaleCookieFailure,
        "Duplicate entries for the same cookie in read_back fail as "
        "stale-cookie, whether identical or with another HttpOnly");
  check(DrmCheckInitialCookies({a, b}, {a}) == kDrmCookieNotWrittenFailure &&
            DrmCheckInitialCookies({a}, {}) == kDrmCookieNotWrittenFailure,
        "One fewer fails: it was not written");
  check(kDrmStaleCookieFailure == "stale-cookie" &&
            kDrmCookieNotWrittenFailure == "cookie-not-written" &&
            kDrmCookieStoreUnreadFailure == "cookie-store-unread",
        "The reasons are these words");

  DrmCookieRecord dotted = a;
  dotted.domain = ".netflix.com";
  DrmCookieRecord pathless = a;
  pathless.path = "";
  check(IsWellFormedDrmCookie(a) && !IsWellFormedDrmCookie(dotted) &&
            !IsWellFormedDrmCookie(pathless) &&
            AreWellFormedDrmCookies({}) && AreWellFormedDrmCookies({a, b}) &&
            !AreWellFormedDrmCookies({a, dotted}),
        "A record has a canonical domain with no leading dot and a path "
        "from the root");

  // The steps, in their order.
  const DrmCookieDeletion deleted = DrmCookieDeletion::kDeleted;
  const DrmCookieDeletion absent = DrmCookieDeletion::kWasAbsent;
  const DrmCookieDeletion still = DrmCookieDeletion::kStillThere;
  const DrmCookieWrite written = DrmCookieWrite::kWritten;
  const DrmCookieWrite unwritten = DrmCookieWrite::kNotWritten;
  {
    DrmInitialCookies plan({a, b});
    check(!plan.passed() && plan.failure().empty() &&
              plan.to_delete().empty() && plan.to_write().empty(),
          "Nothing is to be deleted or written before the store was read");
    check(plan.OnStoreRead(true, {a_other, a_path, a_host}) &&
              plan.to_delete() == (DrmCookieList{a_path, a_host}) &&
              plan.to_write().empty() && !plan.passed(),
          "After the first read: what to delete, and nothing to write yet");
    check(plan.OnDeleted({deleted, absent}) && plan.to_delete().empty() &&
              plan.to_write() == (DrmCookieList{a, b}) && !plan.passed(),
          "Each one deleted, or found not to be there: all that was given "
          "is to be written");
    check(plan.OnWritten({written, written}) && plan.to_write().empty() &&
              plan.to_delete().empty() && !plan.passed() &&
              plan.failure().empty(),
          "Each one written: the store is to be read again, and nothing "
          "has passed yet");
    check(plan.OnStoreReadBack(true, {b, a_other}) && plan.passed() &&
              plan.failure().empty() && plan.to_write().empty() &&
              plan.to_delete().empty(),
          "The second read holding exactly the cookies given passes, "
          "whatever it says of their values");
    check(!plan.OnStoreReadBack(true, {b, a}) && !plan.passed() &&
              plan.failure() == kDrmCookieStoreUnreadFailure,
          "A step taken twice fails");
  }
  {
    DrmInitialCookies plan({});
    check(plan.OnStoreRead(true, {}) && plan.OnDeleted({}) &&
              plan.OnWritten({}) && plan.OnStoreReadBack(true, {}) &&
              plan.passed(),
          "Given none and holding none passes, by the same steps");
  }
  const auto fails = [&](int at, std::string_view reason) {
    DrmInitialCookies plan({a});
    const bool read = at > 3 && plan.OnStoreRead(true, {b, a_path});
    const bool went_on =
        at == 0   ? plan.OnStoreRead(false, {})
        : at == 1 ? plan.OnStoreRead(true, {dotted})
        : at == 2 ? plan.OnDeleted({})
        : at == 3 ? plan.OnStoreReadBack(true, {a})
        : at == 4 ? read && plan.OnStoreReadBack(true, {a})
        : at == 5 ? read && plan.OnDeleted({deleted, still})
        : at == 6 ? read && plan.OnDeleted({still, absent})
        : at == 7 ? read && plan.OnDeleted({deleted})
        : at == 8 ? read && plan.OnDeleted({deleted, absent, deleted})
        : at == 9 ? read && plan.OnStoreRead(true, {})
        : at == 15 ? plan.OnWritten({written})
        : at == 16 ? read && plan.OnWritten({written})
        : !(read && plan.OnDeleted({deleted, deleted})) ? false
        : at == 17 ? plan.OnStoreReadBack(true, {a})
        : at == 18 ? plan.OnWritten({unwritten})
        : at == 19 ? plan.OnWritten({})
        : at == 20 ? plan.OnWritten({written, written})
        : at == 14 ? plan.OnDeleted({})
                   : plan.OnWritten({written}) &&
                         (at == 10   ? plan.OnStoreReadBack(false, {a})
                          : at == 11 ? plan.OnStoreReadBack(true, {dotted})
                          : at == 12 ? plan.OnStoreReadBack(true, {a, b})
                          : at == 13 ? plan.OnStoreReadBack(true, {})
                          : at == 21 ? plan.OnStoreReadBack(true, {a_script})
                          : at == 22 ? plan.OnWritten({written})
                                     : plan.OnDeleted({}));
    return !went_on && !plan.passed() && plan.failure() == reason &&
           plan.to_delete().empty() && plan.to_write().empty();
  };
  check(fails(0, kDrmCookieStoreUnreadFailure) &&
            fails(1, kDrmCookieStoreUnreadFailure) &&
            fails(10, kDrmCookieStoreUnreadFailure) &&
            fails(11, kDrmCookieStoreUnreadFailure),
        "A read that failed, or gave a record that is not well formed, "
        "fails as a store that was not read, the first time or the second");
  check(fails(2, kDrmCookieStoreUnreadFailure) &&
            fails(3, kDrmCookieStoreUnreadFailure) &&
            fails(4, kDrmCookieStoreUnreadFailure) &&
            fails(9, kDrmCookieStoreUnreadFailure) &&
            fails(14, kDrmCookieStoreUnreadFailure) &&
            fails(15, kDrmCookieStoreUnreadFailure) &&
            fails(16, kDrmCookieStoreUnreadFailure) &&
            fails(17, kDrmCookieStoreUnreadFailure) &&
            fails(22, kDrmCookieStoreUnreadFailure) &&
            fails(23, kDrmCookieStoreUnreadFailure),
        "A step before the one it follows, or taken twice, fails: no "
        "second read counts before every cookie was said written");
  check(fails(18, kDrmCookieNotWrittenFailure),
        "One that was not written fails: the store may still have the "
        "account the Profile left");
  check(fails(19, kDrmCookieNotWrittenFailure) &&
            fails(20, kDrmCookieNotWrittenFailure),
        "Fewer outcomes than cookies to write, or more, fails: nothing "
        "was said of one");
  check(fails(5, kDrmStaleCookieFailure) && fails(6, kDrmStaleCookieFailure),
        "One that is still there fails: the store would not let go of it");
  check(fails(7, kDrmStaleCookieFailure) && fails(8, kDrmStaleCookieFailure),
        "Fewer outcomes than cookies to delete, or more, fails: nothing "
        "was said of one");
  check(fails(12, kDrmStaleCookieFailure) &&
            fails(13, kDrmCookieNotWrittenFailure) &&
            fails(21, kDrmCookieNotWrittenFailure),
        "The second read decides what the store holds: one too many, one "
        "missing, or one with another HttpOnly");
  {
    DrmInitialCookies plan({a});
    check(plan.OnStoreRead(true, {b}) && !plan.OnDeleted({still}) &&
              plan.failure() == kDrmStaleCookieFailure,
          "setup: failed with stale-cookie on OnDeleted");
    check(!plan.OnWritten({written}) &&
              plan.failure() == kDrmStaleCookieFailure &&
              !plan.OnStoreReadBack(true, {a}) &&
              plan.failure() == kDrmStaleCookieFailure && !plan.passed() &&
              plan.to_delete().empty() && plan.to_write().empty(),
          "Once failed, subsequent out-of-order steps keep the first "
          "failure reason unchanged");
  }
}

// The browser changes the tab's mute, page area and zoom, one after the
// other. Any of the three calls may end with the tab destroyed.
void ChangeTheTab(FakeClient& client, std::unique_ptr<DrmTabController>& tab) {
  client.tab_muted = !client.tab_muted;
  tab->OnTabMutedChanged(client.tab_muted);
  if (tab) {
    client.bounds.width += 7;
    tab->OnTabBoundsChanged();
  }
  if (tab) {
    client.tab_zoom += 0.25;
    tab->OnTabZoomChanged(client.tab_zoom);
  }
}

void TestMuteBoundsAndZoom() {
  FakeClient client;
  auto tab = Tab(client);
  ChangeTheTab(client, tab);
  check(client.calls == 0,
        "Without a container, what the tab is told is only remembered");
  // Zoomed again while the container is starting.
  Go(*tab, kNetflix);
  FakeHost* host = client.host();
  check(host->params.initially_muted && host->params.bounds == client.bounds &&
            host->zoom == 1.25 && host->sets == 1 && client.bounds_reads == 1,
        "A container starts muted if the tab is, where the page area is "
        "now, and is given the tab's zoom as soon as it is attached");
  client.tab_zoom = 1.5;
  tab->OnTabZoomChanged(1.5);
  check(host->zoom == 1.5 && !host->visible,
        "Zoom set while the container is starting is not lost");
  host->FireActivated();
  const int reads = client.bounds_reads;
  const int sets = host->sets;
  tab->OnTabMutedChanged(true);
  tab->OnTabZoomChanged(1.5);
  tab->OnTabBoundsChanged();
  check(host->sets == sets && client.bounds_reads == reads + 1,
        "Told what it already is, the container is told nothing; the page "
        "area is read again only when the browser says it changed");
  ChangeTheTab(client, tab);
  check(!host->muted && host->bounds == client.bounds && host->zoom == 1.75 &&
            host->sets == sets + 3,
        "Each change reaches the container the tab has");
  client.tab_muted = true;
  tab->OnTabMutedChanged(true);
  check(host->muted, "...each by itself, at once");
  client.tab_muted = false;
  tab->OnTabMutedChanged(false);
  client.tab_shown = false;
  tab->OnTabShownChanged(false);
  ChangeTheTab(client, tab);
  check(host->muted && host->bounds == client.bounds && host->zoom == 2.0,
        "...also in a tab that is not shown");

  // The window is resized while the tab is in the background, and nobody
  // says so for a tab that is not shown.
  client.bounds.width += 300;
  std::string shown_at_width;
  client.on_every = [&](std::string_view name) {
    if (name == "host.SetVisible" && host->visible) {
      shown_at_width = std::to_string(host->bounds.width);
    }
  };
  client.tab_shown = true;
  tab->OnTabShownChanged(true);
  client.on_every = nullptr;
  check(host->visible && host->bounds == client.bounds &&
            shown_at_width == std::to_string(client.bounds.width),
        "A tab that is shown again has its container put where the page "
        "area is now before the container shows");
  const int reads_shown = client.bounds_reads;
  tab->OnTabShownChanged(true);
  check(client.bounds_reads == reads_shown,
        "...and a tab that was shown already is not asked again");

  // What is not a zoom.
  const int sets_before = host->sets;
  for (double bad : {std::nan(""), 0.0, -1.5,
                     std::numeric_limits<double>::infinity()}) {
    tab->OnTabZoomChanged(bad);
  }
  tab->OnTabMutedChanged(client.tab_muted);
  check(host->sets == sets_before && host->zoom == client.tab_zoom,
        "A zoom that is not a finite factor above zero is ignored: the "
        "container is told nothing, then or later");

  // The next container is the same tab's.
  Go(*tab, kDisney);
  FakeHost* next = client.host();
  check(next != host && next->params.initially_muted &&
            next->params.bounds == client.bounds && next->zoom == 2.0,
        "The tab's next container starts as the tab is");

  // Changed from inside the call that attaches the container.
  FakeClient busy;
  auto late = Tab(busy);
  busy.hook_on = "host.Attach";
  busy.hook = [&] { ChangeTheTab(busy, late); };
  Go(*late, kNetflix);
  check(busy.host()->muted && busy.host()->bounds == busy.bounds &&
            busy.host()->zoom == 1.25 && !busy.host()->params.initially_muted,
        "What changed while the container was being attached reaches it "
        "afterwards");

  // Before it shows.
  FakeClient order;
  auto shown = Tab(order);
  Go(*shown, kNetflix);
  order.hook_on = "OnDrmDisplayStateChanged";
  order.hook = [&] { ChangeTheTab(order, shown); };
  bool hidden_when_set = true;
  order.on_every = [&](std::string_view name) {
    hidden_when_set = hidden_when_set &&
                      (name != "host.Set" || !order.host()->visible);
  };
  order.host()->FireActivated();
  check(order.host()->visible && order.host()->muted && hidden_when_set,
        "A container that is about to show is muted, placed and zoomed "
        "first");
  order.on_every = nullptr;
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
  check(client.cookie_reads.size() <= client.logs.size(),
        "The Profile's cookies are read at most once per container");
  for (const auto& log : client.logs) {
    check(log->attach_calls <= 1, "No host is attached twice");
  }
  if (closed) {
    return;  // Nothing else of a closed tab is put right.
  }
  check(client.container_focused ==
            (held && client.host()->attached() && client.host()->says_focused),
        "The browser is told the tab's container has the keyboard exactly "
        "while it has one that shows and says so");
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
    check(host->muted == client.tab_muted && host->bounds == client.bounds &&
              host->zoom == client.tab_zoom,
          "The container is muted as the tab is, where the page area is, "
          "at the tab's zoom");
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
    // A browser that answers every change of the container's mute by
    // changing the tab's back never lets the tab settle.
    FakeClient client;
    auto tab = InContainer(client);
    bool muted = true;
    client.on_every = [&](std::string_view name) {
      if (name == "host.Set") {
        muted = !muted;
        tab->OnTabMutedChanged(muted);
      }
    };
    const int before = client.out_calls;
    tab->OnTabMutedChanged(true);
    check(client.out_calls - before == kDrmReconcileMaxSteps,
          "A tab that is never left alone is given up on for now instead of "
          "being reconciled for ever");
    client.on_every = nullptr;
    client.tab_muted = muted;
    client.tab_shown = false;
    tab->OnTabShownChanged(false);
    client.read_display = [&] { return tab->display_state(); };
    client.seen = tab->display_state();
    CheckSettled(client, *tab, false);
  }
  {
    // The prompt is answered, and the site denylisted, from inside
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
      tab->OnConfigChanged(DenyAllKnown());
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
                     kPlaybackFails, kHide, kTimeout, kUserNavigates,
                     kTabChanges };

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
      h->can_back = true;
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
      [&] {
        if (FakeHost* h = live()) {
          h->FireCookies({Cookie("s", "youtube.com", 5000)});
        }
      },
      [&] { if (FakeHost* h = live()) h->FireFocus(true); },
      [&] {
        if (FakeHost* h = live()) h->FireShortcut(DrmHostShortcut::kReload);
      },
      [&] { tab->Reload(true); },
      [&] { tab->FocusPage(); },
      [&] { ChangeTheTab(client, tab); },
      // Another site takes the tab, and with it a container of its own.
      [&] { Commit(client, *tab, kNetflix); },
      [&] { nav(kNetflixWatch); },
      activated,
      [&] { nav(kNetflix); },
      [&] { if (FakeHost* h = live()) h->FireFocus(true); },
      [&] {
        // From the moment the container takes an address the tab is on its
        // way there, wherever the container still is.
        const DrmUrl was = client.tab_at;
        client.tab_at = kNetflixWatch;
        if (!tab->OnChromiumNavigationRequested(kNetflixWatch)) {
          client.tab_at = was;
        } else if (tab) {
          nav(kNetflixWatch);
        }
      },
      [&] { tab->GoBack(); },
      [&] { ChangeTheTab(client, tab); },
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
      // The user takes "always" back in the settings; the next film asks.
      [&] {
        if (!client.switched_off) {
          tab->OnConfigChanged(Enabled());
        }
      },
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
    // The Profile answers every read so far, late ones and repeats included.
    for (int twice = 0; twice < 2; ++twice) {
      for (size_t i = 0; tab && i < client.cookie_callbacks.size(); ++i) {
        client.DeliverCookies(i, {Cookie("id", "youtube.com", 5000)});
      }
    }
    if (tab) {
      CheckSettled(client, *tab, client.tab_closed);
    }
  }
}

// Whatever came back into the controller from a call it made, and whenever,
// the tab settles: see `CheckSettled`.
void TestEveryCallOutMayComeBack() {
  // A Profile that answers a cookie read at once, one that answers later,
  // and incognito, which is not asked.
  for (const int mode : {0, 1, 2}) {
    const bool is_otr = mode == 2;
    FakeClient dry;
    dry.answer_at_once = mode == 0;
    auto untouched = Tab(dry, is_otr);
    dry.read_display = [&] { return untouched->display_state(); };
    Life(dry, untouched);
    const int total = dry.out_calls;
    std::set<std::string> expected = {
        "CreateDrmContainerHost", "DeleteDrmContainerHostSoon",
        "HideDrmPrompt", "LoadUrlInChromium", "OnDrmContainerFocusChanged",
        "OnDrmDisplayStateChanged", "PersistDrmAutoSwitchOnEme",
        "PersistDrmDenylistDomain", "ReadProfileCookies", "RunDrmHostShortcut",
        "ScheduleDrmActivationTimeout", "SetChromiumPageParked",
        "ShowDrmPrompt", "WriteProfileCookies", "host.Attach", "host.Command",
        "host.DetachAndDestroy", "host.Focus", "host.Set", "host.SetVisible"};
    if (is_otr) {  // Its choices are not saved, and no cookie crosses.
      expected.erase("PersistDrmAutoSwitchOnEme");
      expected.erase("PersistDrmDenylistDomain");
      expected.erase("ReadProfileCookies");
      expected.erase("WriteProfileCookies");
    }
    check(dry.out_names == expected,
          "setup: the life goes through every call the controller makes");
    untouched.reset();

    for (const Reenter what :
         {Reenter::kCloseTab, Reenter::kDestroy, Reenter::kOtherSite,
          Reenter::kPlainSite, Reenter::kSwitchOff, Reenter::kEngineGone,
          Reenter::kBackToChromium, Reenter::kAskForContainer,
          Reenter::kPlaybackFails, Reenter::kHide, Reenter::kTimeout,
          Reenter::kUserNavigates, Reenter::kTabChanges}) {
      for (int at = 0; at < total; ++at) {
        FakeClient client;
        client.answer_at_once = dry.answer_at_once;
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
              client.switched_off = true;
              tab->OnConfigChanged(DenyAllKnown());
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
            case Reenter::kTabChanges: ChangeTheTab(client, tab); break;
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

void TestWave4CRememberAndForget() {
  const DrmUrl unlisted = Url("stream.example.com", "/watch/7");
  // 1. Profile + OTR: kAlwaysForSite persists only in Profile, sets remembered="site",
  //    and OnUserForgetChoice clears it cleanly.
  for (const bool is_otr : {false, true}) {
    FakeClient client;
    auto tab = Tab(client, is_otr);
    Go(*tab, kFilm);
    tab->OnEmePlaybackFailure(tab->navigation_serial());
    check(client.prompt_shown && !tab->display_state().can_reenter &&
              tab->display_state().remembered.empty(),
          "Wave 4C: prompt state has can_reenter=false and empty remembered");
    check(tab->OnPromptDecision(DrmPromptChoice::kAlwaysForSite,
                                client.prompt.prompt_id),
          "Wave 4C: kAlwaysForSite accepted");
    check(tab->display_state().remembered == "site",
          "Wave 4C: kAlwaysForSite updates remembered to 'site'");
    check(client.saved_on_demand_domains.size() == (is_otr ? 0u : 1u) &&
              (is_otr || client.saved_on_demand_domains.front() == "youtube.com"),
          "Wave 4C: kAlwaysForSite persists youtube.com in Profile only");
    if (is_otr) {
      tab->OnConfigChanged(Enabled());
      check(tab->display_state().remembered == "site",
            "Wave 4C: OTR 'site' choice survives OnConfigChanged");
    }
    tab->OnUserForgetChoice();
    check(tab->display_state().remembered.empty(),
          "Wave 4C: OnUserForgetChoice clears 'site'");
    check(client.removed_on_demand_domains.size() == (is_otr ? 0u : 1u),
          "Wave 4C: OnUserForgetChoice removes on-demand allowlist in Profile only");
    if (is_otr) {
      DrmRoutingConfig cfg_with_site = Enabled();
      cfg_with_site.user_on_demand_allowlist.push_back("youtube.com");
      tab->OnConfigChanged(cfg_with_site);
      check(tab->display_state().remembered.empty(),
            "Wave 4C: OTR forgotten 'site' stays suppressed across OnConfigChanged");
    }
  }

  // 2. Forget "never" restores can_reenter and removes denylist in Profile; zero writes in OTR.
  for (const bool is_otr : {false, true}) {
    FakeClient client;
    auto tab = Tab(client, is_otr);
    Go(*tab, unlisted);
    tab->OnEmePlaybackFailure(tab->navigation_serial());
    check(client.prompt_shown, "Wave 4C: unlisted HTTPS EME failure shows prompt");
    tab->OnPromptDecision(DrmPromptChoice::kNeverForDomain,
                          client.prompt.prompt_id);
    check(tab->display_state().remembered == "never" &&
              !tab->display_state().can_reenter &&
              tab->display_state().last_fallback_reason ==
                  DrmFallbackReason::kPromptDismissed,
          "Wave 4C: kNeverForDomain sets remembered='never', can_reenter=false, kPromptDismissed");
    check(client.saved_domains.size() == (is_otr ? 0u : 1u) &&
              (is_otr || client.saved_domains.front() == "stream.example.com"),
          "Wave 4C: unlisted kNeverForDomain persists exact host in Profile only");
    tab->OnUserForgetChoice();
    check(tab->display_state().remembered.empty() &&
              tab->display_state().can_reenter,
          "Wave 4C: forgetting 'never' clears remembered and restores can_reenter");
    check(client.removed_denylist_domains.size() == (is_otr ? 0u : 1u),
          "Wave 4C: forgetting 'never' removes denylist in Profile only");
  }

  // 3. Forget "all" clears auto_switch_on_demand_eme (Profile writes pref; OTR stays local).
  for (const bool is_otr : {false, true}) {
    FakeClient client;
    auto tab = Tab(client, is_otr);
    Go(*tab, kFilm);
    tab->OnEmePlaybackFailure(tab->navigation_serial());
    tab->OnPromptDecision(DrmPromptChoice::kAutoSwitchProtectedFilms,
                          client.prompt.prompt_id);
    check(tab->display_state().remembered == "all",
          "Wave 4C: auto_switch reports remembered='all'");
    tab->OnUserForgetChoice();
    check(tab->display_state().remembered.empty(),
          "Wave 4C: forgetting 'all' clears remembered");
    check(client.cleared_auto == (is_otr ? 0 : 1),
          "Wave 4C: forgetting 'all' calls ClearDrmAutoSwitchOnEme in Profile only");
  }

  // 4. H12/H13: OTR forgetting Profile-level 'never' or 'all' survives
  //    subsequent OnConfigChanged(profile_cfg) without writing Profile prefs.
  {
    FakeClient client;
    DrmRoutingConfig base_cfg = Enabled();
    base_cfg.user_denylist.push_back("stream.example.com");
    auto tab = Tab(client, /*is_otr=*/true, base_cfg);
    Go(*tab, unlisted);
    check(tab->display_state().remembered == "never",
          "H12: OTR tab inherits Profile denylist 'never'");
    tab->OnUserForgetChoice();
    check(tab->display_state().remembered.empty() &&
              client.removed_denylist_domains.empty(),
          "H12: OTR forget suppresses denylist locally without Profile write");
    tab->OnConfigChanged(base_cfg);
    check(tab->display_state().remembered.empty(),
          "H12: Profile config reload does not resurrect OTR-forgotten 'never'");
    tab->OnEmePlaybackFailure(tab->navigation_serial());
    check(client.prompt_shown,
          "H12: OTR tab can still prompt after config reload");
  }
  {
    FakeClient client;
    DrmRoutingConfig base_cfg = Enabled();
    base_cfg.auto_switch_on_demand_eme = true;
    auto tab = Tab(client, /*is_otr=*/true, base_cfg);
    Go(*tab, kFilm);
    check(tab->display_state().remembered == "all",
          "H13: OTR tab inherits Profile 'all'");
    tab->OnUserForgetChoice();
    check(tab->display_state().remembered.empty() && client.cleared_auto == 0,
          "H13: OTR forget overrides 'all' locally without Profile write");
    tab->OnConfigChanged(base_cfg);
    check(tab->display_state().remembered.empty(),
          "H13: Profile config reload does not resurrect OTR-forgotten 'all'");
    tab->OnEmePlaybackFailure(tab->navigation_serial());
    check(client.prompt_shown && !tab->has_host(),
          "H13: OTR tab prompts instead of auto-switching after config reload");
  }

  // 5. P2-4: Dedicated streaming site (Netflix) blocked by Profile denylist
  //    becomes immediately re-enterable on OnUserForgetChoice without reload.
  {
    FakeClient client;
    DrmRoutingConfig base_cfg = Enabled();
    base_cfg.user_denylist.push_back("netflix.com");
    auto tab = Tab(client, /*is_otr=*/false, base_cfg);
    Go(*tab, kNetflix);
    check(tab->state() == DrmTabState::kChromium &&
              tab->display_state().remembered == "never" &&
              !tab->display_state().can_reenter,
          "P2-4: denylisted Netflix starts in Chromium with can_reenter=false");
    tab->OnUserForgetChoice();
    check(tab->display_state().remembered.empty() &&
              tab->display_state().can_reenter,
          "P2-4: forgetting Netflix never makes can_reenter=true immediately");
    tab->OnUserRequestContainer();
    check(tab->state() == DrmTabState::kActivating && tab->has_host(),
          "P2-4: OnUserRequestContainer activates Netflix immediately");
  }

  // 6. H18: Forgetting "all" when a site is also in user_on_demand_allowlist
  //    clears BOTH global auto-switch AND the matching site entry so remembered
  //    returns immediately to empty.
  {
    FakeClient client;
    DrmRoutingConfig both_cfg = Enabled();
    both_cfg.auto_switch_on_demand_eme = true;
    both_cfg.user_on_demand_allowlist.push_back("youtube.com");
    auto tab = Tab(client, /*is_otr=*/false, both_cfg);
    Go(*tab, kFilm);
    check(tab->display_state().remembered == "all",
          "H18: global + site allowlist reports remembered='all'");
    tab->OnUserForgetChoice();
    check(tab->display_state().remembered.empty() &&
              client.cleared_auto == 1 &&
              client.removed_on_demand_domains.size() == 1 &&
              client.removed_on_demand_domains.front() ==
                  "youtube.com",
          "H18: forgetting 'all' clears both global auto-switch and per-site entry");
  }

  // 7. P1-A: Fallback retry toast binds to CurrentRetryScopeKey(), surviving
  //    post-crash Chromium reload (Case T) and same-film replaceState seek
  //    (Case U), while rejecting clicks after navigating to another film
  //    (Case V) or empty scope.
  {
    // Case T: Container crashes -> controller reloads Chromium (bumping serial)
    // -> Retry still activates the same film.
    FakeClient client;
    auto tab = Tab(client);
    Go(*tab, kFilm);
    tab->OnEmePlaybackFailure(tab->navigation_serial());
    tab->OnPromptDecision(DrmPromptChoice::kThisFilmOnly,
                          client.prompt.prompt_id);
    client.DeliverCookies(0, {});
    client.host()->FireActivated();
    check(tab->state() == DrmTabState::kSystemContainer,
          "P1-A Case T: film is active in container");
    client.host()->FireCrashed();
    const std::string crash_scope = tab->CurrentRetryScopeKey();
    check(!crash_scope.empty() && tab->display_state().can_reenter &&
              !client.loaded.empty(),
          "P1-A Case T: crash produces non-empty retry scope and reloads Chromium");
    // Simulate Chromium committing the controller's own post-crash reload.
    tab->OnChromiumNavigationCommitted(client.loaded.back(),
                                       DrmNavigationSource::kLeavingLoad);
    check(tab->OnUserRetryFallbackToast(crash_scope) &&
              tab->state() == DrmTabState::kActivating && tab->has_host(),
          "P1-A Case T: Retry succeeds after post-crash Chromium reload");
    check(!tab->OnUserRetryFallbackToast(""),
          "P1-A: empty expected_scope is always rejected");

    // Case U: Activation fails -> page replaceState adds &t=10s -> Retry still works.
    FakeClient u_client;
    auto utab = Tab(u_client);
    const DrmUrl play1 = Url("stream.example.com", "/play", "id=1");
    const DrmUrl play1_seek = Url("stream.example.com", "/play", "id=1&t=10");
    const DrmUrl play2 = Url("stream.example.com", "/play", "id=2");
    Go(*utab, play1);
    utab->OnEmePlaybackFailure(utab->navigation_serial());
    utab->OnPromptDecision(DrmPromptChoice::kThisFilmOnly,
                           u_client.prompt.prompt_id);
    u_client.DeliverCookies(0, {});
    u_client.host()->FireActivationFailed("timeout");
    const std::string fail_scope = utab->CurrentRetryScopeKey();
    check(fail_scope == "stream.example.com/play?id=1",
          "P1-A Case U: activation failure captures unlisted retry scope");
    utab->OnChromiumNavigationCommitted(play1_seek, DrmNavigationSource::kPage);
    check(utab->OnUserRetryFallbackToast(fail_scope) &&
              utab->state() == DrmTabState::kActivating && utab->has_host(),
          "P1-A Case U: Retry succeeds after same-film replaceState ?id=1&t=10");

    // Case V: Activation fails on play1 -> user navigates to play2 -> stale Retry is a no-op.
    u_client.DeliverCookies(1, {});
    u_client.host()->FireActivationFailed("timeout-2");
    const std::string stale_scope = utab->CurrentRetryScopeKey();
    Go(*utab, play2);
    check(!utab->OnUserRetryFallbackToast(stale_scope) &&
              utab->state() == DrmTabState::kChromium && !utab->has_host(),
          "P1-A Case V: stale Retry after navigating to another film is ignored");
  }
}

}  // namespace

void TestFullscreen() {
  // 1. Active visible container enters & exits fullscreen cleanly.
  {
    FakeClient client;
    auto tab = Tab(client);
    Go(*tab, kNetflix);
    FakeHost* host = client.host();
    host->FireActivated();
    host->FireFullscreen(true);
    check(client.container_fullscreen &&
              client.fullscreen_events == std::vector<bool>{true},
          "Active visible container enters tab fullscreen");
    // Duplicate enter does not re-emit.
    host->FireFullscreen(true);
    check(client.fullscreen_events.size() == 1,
          "Duplicate fullscreen=true is deduplicated");
    host->FireFullscreen(false);
    check(!client.container_fullscreen &&
              client.fullscreen_events == std::vector<bool>({true, false}),
          "Container exiting fullscreen exits tab fullscreen");
  }
  // 2. Hiding the tab exits tab fullscreen; hidden container cannot enter.
  {
    FakeClient client;
    auto tab = Tab(client);
    Go(*tab, kNetflix);
    FakeHost* host = client.host();
    host->FireActivated();
    host->FireFullscreen(true);
    check(client.container_fullscreen, "Entered fullscreen before hide");
    client.tab_shown = false;
    tab->OnTabShownChanged(false);
    check(!client.container_fullscreen &&
              client.fullscreen_events == std::vector<bool>({true, false}),
          "Tab hide exits container fullscreen immediately");
    host->FireFullscreen(true);
    check(!client.container_fullscreen && client.fullscreen_events.size() == 2,
          "Hidden container cannot re-enter tab fullscreen");
  }
  // 3. Container crash exits tab fullscreen immediately.
  {
    FakeClient client;
    auto tab = Tab(client);
    Go(*tab, kNetflix);
    FakeHost* host = client.host();
    host->FireActivated();
    host->FireFullscreen(true);
    check(client.container_fullscreen, "Entered fullscreen before crash");
    host->FireCrashed();
    check(!client.container_fullscreen &&
              client.fullscreen_events == std::vector<bool>({true, false}),
          "Container crash exits tab fullscreen");
  }
  // 4. Switching back to Chromium exits tab fullscreen immediately.
  {
    FakeClient client;
    auto tab = Tab(client);
    Go(*tab, kNetflix);
    FakeHost* host = client.host();
    host->FireActivated();
    host->FireFullscreen(true);
    check(client.container_fullscreen, "Entered fullscreen before switch");
    tab->OnUserSwitchToChromium();
    check(!client.container_fullscreen &&
              client.fullscreen_events == std::vector<bool>({true, false}),
          "Switching to Chromium exits tab fullscreen");
  }
  // 5. Detaching the tab from a window while fullscreen exits tab fullscreen cleanly.
  {
    FakeClient client;
    auto tab = Tab(client);
    Go(*tab, kNetflix);
    FakeHost* host = client.host();
    host->FireActivated();
    host->FireFullscreen(true);
    check(client.container_fullscreen, "Entered fullscreen before detach");
    tab->OnTabDetachedFromWindow();
    check(!client.container_fullscreen &&
              client.fullscreen_events == std::vector<bool>({true, false}),
          "Detaching tab while fullscreen exits tab fullscreen");
  }
}

int main() {
  // A controller that never settles (a regression, or a mutant of this file's
  // subject) must not outlive the test: the run ends itself, failed, whether
  // or not whoever started it is still there to stop it.
  std::thread([] {
    std::this_thread::sleep_for(std::chrono::seconds(kProbeDeadlineSec));
    std::cerr << "FAIL: the test did not finish in " << kProbeDeadlineSec
              << " s\n";
    std::_Exit(1);
  }).detach();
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
  TestTheBrowsersCommandsGoToTheContainer();
  TestTheParkedPageLoadedAgain();
  TestShortcuts();
  TestTheKeyboard();
  TestFullscreen();
  TestWhereTheTabWasHeading();
  TestMuteBoundsAndZoom();
  TestASignInRoundTripWithNoEnd();
  TestProfileCookies();
  TestWhatAStoreGivesBackDifferently();
  TestPartitionedCookies();
  TestInitialCookiesRule();
  TestLeavingLoadsTheAddress();
  TestTheUsersNavigationWins();
  TestThePageTheTabLeftDoesNotSpeakForIt();
  TestTheUserOvertakesTheTabsLoad();
  TestALoadThatNeverCommittedIsStillOwed();
  TestSwitchingMark();
  TestTabCloseAndLifetime();
  TestPrompts();
  TestEachActivationStartsClean();
  TestInterruptedActionsSettle();
  TestEveryCallOutMayComeBack();
  TestWave4CRememberAndForget();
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
