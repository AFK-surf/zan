#!/usr/bin/env python3
"""Offline C++20 regression test for Mixed DRM Tab policy, state machine,
profile/OTR storage isolation, RFC 6265 cookie sync filtering, host shortcut
passthrough, and DrmContainerHost interface contract.

Compiles and runs under `-std=c++20 -Wall -Wextra -Werror -Wunsafe-buffer-usage`
(with ASan/UBSan on POSIX) and simulated Windows `<windows.h>` `min`/`max`
macros to guarantee cross-platform cleanliness.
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
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

// Simulate Windows headers without NOMINMAX to verify zero min/max macro clashes
// in Zan's own headers.
#define min(a, b) (((a) < (b)) ? (a) : (b))
#define max(a, b) (((a) > (b)) ? (a) : (b))
#include "chrome/browser/ui/zan/zan_drm_container_host.h"
#include "chrome/browser/ui/zan/zan_drm_tab_policy.h"
#undef min
#undef max

static int g_checks = 0;

static void check(bool cond, const char* msg) {
  ++g_checks;
  if (!cond) {
    std::fprintf(stderr, "FAIL: %s\n", msg);
    std::exit(1);
  }
}

namespace {

class MockDrmContainerHost final : public zan::DrmContainerHost {
 public:
  zan::DrmContainerBackend backend() const override { return backend_; }

  bool Attach(void* native_parent_view,
              const zan::DrmContainerCreateParams& params,
              zan::DrmContainerHostDelegate* delegate) override {
    if (!native_parent_view || !delegate) {
      return false;
    }
    backend_ = params.backend;
    delegate_ = delegate;
    storage_ = params.storage;
    bounds_ = params.bounds;
    visible_ = params.initially_visible;
    muted_ = params.initially_muted;
    url_ = params.initial_url;
    alive_ = true;
    delegate_->OnDrmContainerActivated(params.generation);
    return true;
  }

  void DetachAndDestroy() override {
    alive_ = false;
    visible_ = false;
    delegate_ = nullptr;
  }

  void SetBounds(const zan::DrmContainerBounds& bounds) override {
    bounds_ = bounds;
  }
  void SetVisible(bool visible) override { visible_ = visible; }
  void SetMuted(bool muted) override { muted_ = muted; }
  void Navigate(std::string_view url) override { url_ = std::string(url); }
  void GoBack() override { ++back_calls_; }
  void GoForward() override { ++forward_calls_; }
  void Reload(bool bypass_cache) override {
    ++reload_calls_;
    last_bypass_cache_ = bypass_cache;
  }
  void Stop() override { ++stop_calls_; }
  void SetZoomFactor(double zoom_factor) override { zoom_ = zoom_factor; }
  void InjectCookies(const std::vector<zan::DrmCookieRecord>& cookies) override {
    if (!storage_.allow_cookie_sync_from_profile) {
      return;
    }
    injected_cookies_ = cookies;
  }
  void ExportCookies(
      std::string_view,
      std::function<void(std::vector<zan::DrmCookieRecord>)> callback) override {
    if (!storage_.allow_cookie_writeback_to_profile) {
      callback({});
      return;
    }
    callback(injected_cookies_);
  }
  bool IsAlive() const override { return alive_; }

  bool visible_ = false;
  bool muted_ = false;
  bool alive_ = false;
  int back_calls_ = 0;
  int forward_calls_ = 0;
  int reload_calls_ = 0;
  int stop_calls_ = 0;
  bool last_bypass_cache_ = false;
  double zoom_ = 1.0;
  std::string url_;
  zan::DrmContainerBounds bounds_;
  zan::DrmStoragePolicy storage_;
  std::vector<zan::DrmCookieRecord> injected_cookies_;

 private:
  zan::DrmContainerBackend backend_ = zan::DrmContainerBackend::kChromiumNative;
  zan::DrmContainerHostDelegate* delegate_ = nullptr;
};

class MockDelegate final : public zan::DrmContainerHostDelegate {
 public:
  void OnDrmContainerActivated(uint64_t generation) override {
    activated_gen = generation;
  }
  void OnDrmContainerActivationFailed(uint64_t generation,
                                      std::string_view) override {
    failed_gen = generation;
  }
  void OnDrmContainerCrashed(uint64_t generation) override {
    crashed_gen = generation;
  }
  void OnDrmNavigationStateChanged(const zan::DrmNavigationState& s) override {
    last_nav = s;
  }
  void OnDrmHostShortcut(zan::DrmHostShortcut shortcut) override {
    last_shortcut = shortcut;
  }
  void OnDrmCookiesChanged(std::string_view,
                           std::vector<zan::DrmCookieRecord> cookies) override {
    exported_count = cookies.size();
  }

  uint64_t activated_gen = 0;
  uint64_t failed_gen = 0;
  uint64_t crashed_gen = 0;
  zan::DrmNavigationState last_nav;
  zan::DrmHostShortcut last_shortcut = zan::DrmHostShortcut::kNone;
  size_t exported_count = 0;
};

void TestPlatformBackends() {
  using namespace zan;
  check(SelectDrmBackend(DrmPlatform::kMacOS, true) ==
            DrmContainerBackend::kWebKitFairPlay,
        "macOS selects WKWebView FairPlay backend");
  check(SelectDrmBackend(DrmPlatform::kWindows, true) ==
            DrmContainerBackend::kWebView2,
        "Windows selects WebView2 backend");
  check(SelectDrmBackend(DrmPlatform::kLinux, true) ==
            DrmContainerBackend::kChromiumNative,
        "Linux always stays on Chromium native L3");
  check(SelectDrmBackend(DrmPlatform::kOther, true) ==
            DrmContainerBackend::kChromiumNative,
        "Other platform stays on Chromium native");
  check(SelectDrmBackend(DrmPlatform::kMacOS, false) ==
            DrmContainerBackend::kChromiumNative,
        "macOS without system DRM falls back to Chromium native");
  check(SelectDrmBackend(DrmPlatform::kWindows, false) ==
            DrmContainerBackend::kChromiumNative,
        "Windows without WebView2 falls back to Chromium native");
}

void TestUrlParsingAndDomainClassification() {
  using namespace zan;
  const ParsedDrmUrl p1 =
      ParseDrmUrl("  HTTPS://WWW.Netflix.COM.:443/watch/80057281?trackId=1#t=9 ");
  check(p1.valid && p1.scheme == "https" && p1.host == "www.netflix.com" &&
            p1.port == 443 && p1.path == "/watch/80057281" &&
            p1.query == "trackId=1",
        "URL parser normalizes scheme, host, trailing dot, port, path, query, fragment");

  const ParsedDrmUrl idn = ParseDrmUrl("https://XN--BCHER-KVA.example/video");
  check(idn.valid && idn.host == "xn--bcher-kva.example",
        "Punycode IDN host lowercased cleanly");

  const ParsedDrmUrl ipv6 = ParseDrmUrl("https://[::1]:8443/stream");
  check(ipv6.valid && ipv6.host == "::1" && ipv6.port == 8443,
        "IPv6 bracketed host with port parsed");

  check(!ParseDrmUrl("chrome://settings").valid, "chrome:// rejected");
  check(!ParseDrmUrl("file:///tmp/movie.mp4").valid, "file:// rejected");
  check(!ParseDrmUrl("javascript:alert(1)").valid, "javascript: rejected");
  check(!ParseDrmUrl("https://netflix.com:0/").valid, "port 0 rejected");
  check(!ParseDrmUrl("https://netflix.com:99999/").valid, "port > 65535 rejected");

  DrmRoutingConfig cfg;
  for (const char* url : {
           "https://netflix.com/browse",
           "https://www.netflix.com/watch/123",
           "https://www.disneyplus.com/video/abc",
           "https://www.primevideo.com/detail/xyz",
           "https://tv.apple.com/us/episode/foo",
           "https://play.max.com/video/watch/1",
           "https://play.hbomax.com/page/urn",
           "https://www.hulu.com/watch/42",
           "https://open.spotify.com/track/7",
           "https://listen.tidal.com/album/9",
           "https://www.paramountplus.com/shows/a",
           "https://www.peacocktv.com/watch/playback",
       }) {
    check(ClassifyDrmDomain(url, cfg) == DrmDomainClass::kDedicatedStreaming,
          "Dedicated streaming domain classified as kDedicatedStreaming");
  }

  // HTTP (non-HTTPS) must never route to DRM container.
  check(ClassifyDrmDomain("http://www.netflix.com/watch/1", cfg) ==
            DrmDomainClass::kNone,
        "Plain HTTP never classified for DRM routing");

  // Lookalike / suffix spoofing domains must not match.
  check(ClassifyDrmDomain("https://notnetflix.com/watch/1", cfg) ==
            DrmDomainClass::kNone,
        "Prefix-spoofed domain notnetflix.com rejected");
  check(ClassifyDrmDomain("https://netflix.com.evil.example/watch/1", cfg) ==
            DrmDomainClass::kNone,
        "Suffix-spoofed domain netflix.com.evil.example rejected");
  check(ClassifyDrmDomain("https://myyoutube.com/watch?v=1", cfg) ==
            DrmDomainClass::kNone,
        "Prefix-spoofed myyoutube.com rejected");

  // YouTube family is strictly kOnDemandEmeOnly, even if added to allowlist.
  cfg.user_allowlist.push_back("youtube.com");
  cfg.user_allowlist.push_back("music.youtube.com");
  cfg.user_allowlist.push_back("youtu.be");
  cfg.user_allowlist.push_back("custom-cinema.example");
  for (const char* yt_url : {
           "https://www.youtube.com/watch?v=dQw4w9WgXcQ",
           "https://m.youtube.com/watch?v=abc123",
           "https://music.youtube.com/watch?v=def456",
           "https://tv.youtube.com/watch/ghi789",
           "https://youtu.be/dQw4w9WgXcQ",
       }) {
    check(ClassifyDrmDomain(yt_url, cfg) == DrmDomainClass::kOnDemandEmeOnly,
          "YouTube family strictly stays kOnDemandEmeOnly even when in user_allowlist");
  }
  check(ClassifyDrmDomain("https://play.custom-cinema.example/film/1", cfg) ==
            DrmDomainClass::kDedicatedStreaming,
        "User allowlist adds custom dedicated streaming domain");

  // User denylist exempts both dedicated and on-demand domains.
  cfg.user_denylist.push_back("netflix.com");
  cfg.user_denylist.push_back("youtube.com");
  check(ClassifyDrmDomain("https://www.netflix.com/watch/1", cfg) ==
            DrmDomainClass::kNone,
        "User denylist exempts dedicated streaming domain");
  check(ClassifyDrmDomain("https://www.youtube.com/watch?v=1", cfg) ==
            DrmDomainClass::kNone,
        "User denylist exempts on-demand EME domain");

  // Global disable switch turns off all routing.
  DrmRoutingConfig disabled_cfg;
  disabled_cfg.enabled = false;
  check(ClassifyDrmDomain("https://www.netflix.com/watch/1", disabled_cfg) ==
            DrmDomainClass::kNone,
        "Global enabled=false disables all DRM classification");
}

void TestProtectedMediaScopes() {
  using namespace zan;
  const std::string s1 =
      ComputeProtectedMediaScope("https://www.youtube.com/watch?v=PAID_FILM_1");
  const std::string s2 = ComputeProtectedMediaScope(
      "https://www.youtube.com/watch?v=PAID_FILM_1&t=125s");
  const std::string s3 = ComputeProtectedMediaScope("https://youtu.be/PAID_FILM_1");
  const std::string s4 =
      ComputeProtectedMediaScope("https://www.youtube.com/watch?v=NORMAL_VID_2");
  const std::string home = ComputeProtectedMediaScope("https://www.youtube.com/");

  check(s1 == "youtube:video:PAID_FILM_1", "YouTube watch extracts video ID scope");
  check(s1 == s2, "Timestamp seek preserves same YouTube video scope");
  check(s1 == s3, "youtu.be shortlink maps to same YouTube video scope");
  check(s1 != s4, "Different YouTube video has different scope");
  check(home.empty(), "YouTube homepage has empty protected media scope");
  check(ComputeProtectedMediaScope("https://www.youtube.com/shorts/SH01") ==
            "youtube:video:SH01",
        "YouTube shorts extracts video ID scope");
}

void TestStateMachineDedicatedAndYouTubeFlows() {
  using namespace zan;
  DrmRoutingConfig cfg;

  // 1. Dedicated streaming auto-switch on macOS.
  DrmTabStateMachine mac_tab(DrmPlatform::kMacOS, /*system_drm_available=*/true,
                             /*is_otr=*/false);
  auto act = mac_tab.OnNavigationCommitted("https://www.netflix.com/watch/1", cfg);
  check(act.kind == DrmTabActionKind::kActivateContainer &&
            act.backend == DrmContainerBackend::kWebKitFairPlay &&
            mac_tab.state() == DrmTabState::kActivating,
        "Netflix auto-activates WKWebView on macOS");
  const uint64_t g1 = act.generation;
  check(!mac_tab.OnContainerActivated(g1 + 99),
        "Stale/mismatched generation rejected on activation");
  check(mac_tab.OnContainerActivated(g1) &&
            mac_tab.state() == DrmTabState::kSystemContainer,
        "Matching generation transitions to kSystemContainer");

  // Navigating within Netflix stays in container without re-activating.
  auto stay = mac_tab.OnNavigationCommitted("https://www.netflix.com/watch/2", cfg);
  check(stay.kind == DrmTabActionKind::kNone &&
            mac_tab.state() == DrmTabState::kSystemContainer,
        "In-site navigation on dedicated streaming domain stays in container");

  // Navigating to non-streaming site returns to Chromium.
  auto leave = mac_tab.OnNavigationCommitted("https://example.com/", cfg);
  check(leave.kind == DrmTabActionKind::kReturnToChromium &&
            leave.fallback_reason == DrmFallbackReason::kNavigatedAway &&
            mac_tab.state() == DrmTabState::kReturningToChromium,
        "Leaving Netflix initiates return to Chromium");
  check(!mac_tab.OnReturnedToChromium(g1),
        "Old generation rejected on return completion");
  check(mac_tab.OnReturnedToChromium(leave.generation) &&
            mac_tab.state() == DrmTabState::kChromium,
        "Return completion settles back in kChromium");

  // 2. YouTube mixed-content flow on Windows (WebView2).
  DrmTabStateMachine win_tab(DrmPlatform::kWindows, true, false);
  auto yt_regular = win_tab.OnNavigationCommitted(
      "https://www.youtube.com/watch?v=REGULAR1", cfg);
  check(yt_regular.kind == DrmTabActionKind::kNone &&
            win_tab.state() == DrmTabState::kChromium,
        "Regular YouTube video stays in native Chromium with zero prompt");

  // EME failure on YouTube homepage (no video scope) is ignored.
  auto yt_home_eme =
      win_tab.OnEmePlaybackFailure("https://www.youtube.com/", cfg);
  check(yt_home_eme.kind == DrmTabActionKind::kNone &&
            win_tab.state() == DrmTabState::kChromium,
        "EME signal on YouTube homepage does not prompt");

  // EME failure on paid movie prompts user.
  auto prompt = win_tab.OnEmePlaybackFailure(
      "https://www.youtube.com/watch?v=PAIDMOVIE1", cfg);
  check(prompt.kind == DrmTabActionKind::kShowPrompt &&
            prompt.backend == DrmContainerBackend::kWebView2 &&
            win_tab.state() == DrmTabState::kPromptPending,
        "EME failure on paid YouTube movie enters kPromptPending");

  // Stale prompt decision ignored.
  auto stale_dec = win_tab.OnPromptDecision(DrmPromptChoice::kThisFilmOnly,
                                            prompt.generation + 1);
  check(stale_dec.kind == DrmTabActionKind::kNone &&
            win_tab.state() == DrmTabState::kPromptPending,
        "Stale prompt generation ignored");

  // User accepts for this film only.
  auto accept = win_tab.OnPromptDecision(DrmPromptChoice::kThisFilmOnly,
                                         prompt.generation);
  check(accept.kind == DrmTabActionKind::kActivateContainer &&
            !accept.persist_auto_switch_eme &&
            win_tab.state() == DrmTabState::kActivating,
        "Accepting kThisFilmOnly activates WebView2 without persisting auto-switch");
  check(win_tab.OnContainerActivated(accept.generation) &&
            win_tab.state() == DrmTabState::kSystemContainer,
        "WebView2 container becomes active for paid movie");

  // Seeking within the same movie stays in container.
  auto seek = win_tab.OnNavigationCommitted(
      "https://www.youtube.com/watch?v=PAIDMOVIE1&t=300s", cfg);
  check(seek.kind == DrmTabActionKind::kNone &&
            win_tab.state() == DrmTabState::kSystemContainer,
        "Seeking within same YouTube film keeps container active");

  // Clicking a regular video immediately returns to native Chromium.
  auto next_vid = win_tab.OnNavigationCommitted(
      "https://www.youtube.com/watch?v=NORMAL2", cfg);
  check(next_vid.kind == DrmTabActionKind::kReturnToChromium &&
            next_vid.fallback_reason == DrmFallbackReason::kNavigatedAway &&
            win_tab.state() == DrmTabState::kReturningToChromium,
        "Leaving paid YouTube film for normal video immediately returns to Chromium");
  check(win_tab.OnReturnedToChromium(next_vid.generation) &&
            win_tab.state() == DrmTabState::kChromium,
        "Tab settles back in Chromium");

  // 3. Session dismissal & Never-for-domain & Auto-switch protected films.
  auto p2 = win_tab.OnEmePlaybackFailure(
      "https://www.youtube.com/watch?v=PAIDMOVIE2", cfg);
  check(p2.kind == DrmTabActionKind::kShowPrompt, "Second paid film prompts");
  auto dismiss =
      win_tab.OnPromptDecision(DrmPromptChoice::kDismissForSession, p2.generation);
  check(dismiss.kind == DrmTabActionKind::kHidePrompt &&
            win_tab.state() == DrmTabState::kChromium,
        "Dismiss hides prompt and returns to kChromium");
  check(win_tab.OnEmePlaybackFailure(
            "https://www.youtube.com/watch?v=PAIDMOVIE2", cfg)
                .kind == DrmTabActionKind::kNone,
        "Dismissed film does not re-prompt in same session");

  // Different film still prompts; choosing auto-switch persists preference flag.
  auto p3 = win_tab.OnEmePlaybackFailure(
      "https://www.youtube.com/watch?v=PAIDMOVIE3", cfg);
  check(p3.kind == DrmTabActionKind::kShowPrompt, "New film still prompts");
  auto auto_ok = win_tab.OnPromptDecision(
      DrmPromptChoice::kAutoSwitchProtectedFilms, p3.generation);
  check(auto_ok.kind == DrmTabActionKind::kActivateContainer &&
            auto_ok.persist_auto_switch_eme,
        "kAutoSwitchProtectedFilms activates and requests pref persistence");

  // Container crash degrades cleanly back to Chromium.
  check(win_tab.OnContainerActivated(auto_ok.generation), "Activated");
  auto crash = win_tab.OnContainerCrashed(auto_ok.generation);
  check(crash.kind == DrmTabActionKind::kReturnToChromium &&
            crash.fallback_reason == DrmFallbackReason::kContainerCrashed &&
            win_tab.state() == DrmTabState::kChromium,
        "Container crash degrades cleanly back to kChromium");

  // With auto_switch_on_demand_eme enabled, EME failure switches immediately.
  cfg.auto_switch_on_demand_eme = true;
  auto auto_eme = win_tab.OnEmePlaybackFailure(
      "https://www.youtube.com/watch?v=PAIDMOVIE4", cfg);
  check(auto_eme.kind == DrmTabActionKind::kActivateContainer &&
            win_tab.state() == DrmTabState::kActivating,
        "auto_switch_on_demand_eme skips prompt on EME failure");

  // Activation failure cleans up container and returns to kChromium.
  auto act_fail = win_tab.OnContainerActivationFailed(auto_eme.generation);
  check(act_fail.kind == DrmTabActionKind::kDestroyContainer &&
            act_fail.fallback_reason == DrmFallbackReason::kActivationFailed &&
            win_tab.state() == DrmTabState::kChromium,
        "Activation failure destroys container and settles in kChromium");

  // User manual switch back to Chromium suppresses immediate re-prompt on same film.
  auto auto_eme2 = win_tab.OnEmePlaybackFailure(
      "https://www.youtube.com/watch?v=PAIDMOVIE5", cfg);
  check(win_tab.OnContainerActivated(auto_eme2.generation), "Activated 5");
  auto user_back = win_tab.OnUserSwitchToChromium();
  check(user_back.kind == DrmTabActionKind::kReturnToChromium &&
            user_back.fallback_reason == DrmFallbackReason::kUserRequested,
        "User switch-back requests return to Chromium");
  check(win_tab.OnReturnedToChromium(user_back.generation), "Returned");
  check(win_tab.OnEmePlaybackFailure(
            "https://www.youtube.com/watch?v=PAIDMOVIE5", cfg)
                .kind == DrmTabActionKind::kNone,
        "User-exited film does not immediately re-enter container");

  // Tab close while activating destroys container and invalidates generation.
  auto act_close = win_tab.OnNavigationCommitted("https://www.netflix.com/watch/9", cfg);
  check(act_close.kind == DrmTabActionKind::kActivateContainer, "Activating Netflix");
  auto closed = win_tab.OnTabClosed();
  check(closed.kind == DrmTabActionKind::kDestroyContainer &&
            win_tab.state() == DrmTabState::kChromium &&
            !win_tab.OnContainerActivated(act_close.generation),
        "Tab close destroys container and invalidates in-flight activation");

  // Linux never activates system container.
  DrmTabStateMachine linux_tab(DrmPlatform::kLinux, true, false);
  check(linux_tab.OnNavigationCommitted("https://www.netflix.com/watch/1", cfg)
                .kind == DrmTabActionKind::kNone,
        "Linux keeps Netflix in Chromium native");
  check(linux_tab.OnEmePlaybackFailure("https://www.youtube.com/watch?v=PAID1", cfg)
                .kind == DrmTabActionKind::kNone,
        "Linux never prompts for system DRM container");
}

void TestProfileOtrIsolationAndCookies() {
  using namespace zan;

  // Normal profile storage policy.
  const DrmStoragePolicy normal = ComputeDrmStoragePolicy(false, "profile-work");
  check(normal.persistent && normal.allow_cookie_sync_from_profile &&
            normal.allow_cookie_writeback_to_profile &&
            !normal.destroy_on_tab_close &&
            normal.profile_storage_id == "profile-work",
        "Normal profile gets isolated persistent storage and bidirectional cookie sync");

  // OTR / Incognito storage policy (P0 red line).
  const DrmStoragePolicy otr = ComputeDrmStoragePolicy(true, "profile-work");
  check(!otr.persistent && !otr.allow_cookie_sync_from_profile &&
            !otr.allow_cookie_writeback_to_profile &&
            otr.destroy_on_tab_close && otr.profile_storage_id.empty(),
        "OTR profile strictly non-persistent, zero profile cookie sharing, destroy on close");

  // Missing profile ID fails closed.
  const DrmStoragePolicy empty_id = ComputeDrmStoragePolicy(false, "");
  check(!empty_id.persistent && !empty_id.allow_cookie_sync_from_profile,
        "Empty profile_id fails closed to non-persistent zero-sync");

  const DrmCookieSyncContext ok_ctx{
      .source_is_otr = false,
      .target_is_otr = false,
      .source_profile_id = "profile-a",
      .target_profile_id = "profile-a",
      .now_unix_sec = 1'700'000'000,
  };

  DrmCookieRecord valid_session;
  valid_session.name = "NetflixId";
  valid_session.value = "tok_123";
  valid_session.domain = ".netflix.com";
  valid_session.path = "/";
  valid_session.secure = true;
  valid_session.http_only = true;
  valid_session.same_site = DrmSameSite::kLax;
  valid_session.expires_unix_sec = 0;  // session cookie

  check(ShouldSyncCookieForTarget(
            valid_session, "https://www.netflix.com/watch/42", ok_ctx),
        "Valid HttpOnly Secure session cookie syncs for matching origin");

  // Cross-profile barrier.
  DrmCookieSyncContext cross_profile = ok_ctx;
  cross_profile.target_profile_id = "profile-b";
  check(!ShouldSyncCookieForTarget(
            valid_session, "https://www.netflix.com/watch/42", cross_profile),
        "Cross-profile cookie sync strictly rejected");

  // OTR barrier in both directions.
  DrmCookieSyncContext normal_to_otr = ok_ctx;
  normal_to_otr.target_is_otr = true;
  check(!ShouldSyncCookieForTarget(
            valid_session, "https://www.netflix.com/watch/42", normal_to_otr),
        "Normal -> OTR cookie sync strictly rejected");

  DrmCookieSyncContext otr_to_normal = ok_ctx;
  otr_to_normal.source_is_otr = true;
  check(!ShouldSyncCookieForTarget(
            valid_session, "https://www.netflix.com/watch/42", otr_to_normal),
        "OTR -> Normal cookie writeback strictly rejected");

  // Expiry checks.
  DrmCookieRecord expired = valid_session;
  expired.expires_unix_sec = 1'699'999'999;
  check(!ShouldSyncCookieForTarget(
            expired, "https://www.netflix.com/watch/42", ok_ctx),
        "Expired cookie rejected");
  DrmCookieRecord future = valid_session;
  future.expires_unix_sec = 1'700'003'600;
  check(ShouldSyncCookieForTarget(
            future, "https://www.netflix.com/watch/42", ok_ctx),
        "Non-expired persistent cookie accepted");

  // Domain & host-only boundaries.
  check(!ShouldSyncCookieForTarget(
            valid_session, "https://notnetflix.com/watch/42", ok_ctx),
        "Domain cookie never leaks to notnetflix.com");
  DrmCookieRecord tld_cookie = valid_session;
  tld_cookie.domain = "com";
  check(!ShouldSyncCookieForTarget(
            tld_cookie, "https://www.netflix.com/watch/42", ok_ctx),
        "Bare TLD domain cookie rejected");
  DrmCookieRecord host_only = valid_session;
  host_only.domain = "netflix.com";
  host_only.host_only = true;
  check(!ShouldSyncCookieForTarget(
            host_only, "https://www.netflix.com/watch/42", ok_ctx),
        "Host-only cookie does not match subdomain");
  check(ShouldSyncCookieForTarget(
            host_only, "https://netflix.com/watch/42", ok_ctx),
        "Host-only cookie matches exact host");

  // Path boundaries.
  DrmCookieRecord watch_path = valid_session;
  watch_path.path = "/watch";
  check(ShouldSyncCookieForTarget(
            watch_path, "https://www.netflix.com/watch/42", ok_ctx),
        "Path /watch matches /watch/42");
  check(!ShouldSyncCookieForTarget(
            watch_path, "https://www.netflix.com/watchdog", ok_ctx),
        "Path /watch does not match /watchdog");

  // Secure, SameSite=None, __Secure-, __Host-.
  check(!ShouldSyncCookieForTarget(
            valid_session, "http://www.netflix.com/watch/42", ok_ctx),
        "Secure cookie rejected for http:// target");
  DrmCookieRecord bad_samesite = valid_session;
  bad_samesite.secure = false;
  bad_samesite.same_site = DrmSameSite::kNone;
  check(!ShouldSyncCookieForTarget(
            bad_samesite, "https://www.netflix.com/watch/42", ok_ctx),
        "SameSite=None without Secure rejected");
  DrmCookieRecord host_prefix = valid_session;
  host_prefix.name = "__Host-sid";
  host_prefix.host_only = false;
  check(!ShouldSyncCookieForTarget(
            host_prefix, "https://www.netflix.com/watch/42", ok_ctx),
        "__Host- cookie without host_only rejected");
  host_prefix.host_only = true;
  host_prefix.domain = "www.netflix.com";
  check(ShouldSyncCookieForTarget(
            host_prefix, "https://www.netflix.com/watch/42", ok_ctx),
        "Valid __Host- cookie accepted");
}

void TestEverydayPathZeroIntrusionAndKillSwitch() {
  using namespace zan;
  // 1. Everyday-path hot-path guard strictly false in kChromium & kPromptPending.
  check(!ShouldInterceptHotPathForDrmTab(DrmTabState::kChromium) &&
            !IsDrmContainerActiveOrPending(DrmTabState::kChromium),
        "kChromium never intercepts hot path or allocates container");
  check(!ShouldInterceptHotPathForDrmTab(DrmTabState::kPromptPending) &&
            !IsDrmContainerActiveOrPending(DrmTabState::kPromptPending),
        "kPromptPending never intercepts hot path or allocates container");
  check(ShouldInterceptHotPathForDrmTab(DrmTabState::kActivating) &&
            ShouldInterceptHotPathForDrmTab(DrmTabState::kSystemContainer) &&
            ShouldInterceptHotPathForDrmTab(DrmTabState::kReturningToChromium),
        "Hot-path interception active only while container is activating/active/returning");

  // 2. Everyday browsing triggers zero container init and leaves generation == 0.
  DrmRoutingConfig cfg;
  DrmTabStateMachine normal_tab(DrmPlatform::kMacOS, true, false);
  for (const char* url : {
           "https://github.com/AFK-surf/zan",
           "https://www.google.com/search?q=zan",
           "https://www.youtube.com/watch?v=REGULAR_MSE_VIDEO",
           "chrome://settings",
       }) {
    auto a = normal_tab.OnNavigationCommitted(url, cfg);
    check(a.kind == DrmTabActionKind::kNone &&
              normal_tab.state() == DrmTabState::kChromium &&
              normal_tab.generation() == 0 &&
              !ShouldInterceptHotPathForDrmTab(normal_tab.state()),
          "Everyday browsing causes zero container activation or generation bump");
  }

  // 3. Live Kill Switch immediately reverts active container to native Chromium.
  DrmTabStateMachine drm_tab(DrmPlatform::kWindows, true, false);
  auto act = drm_tab.OnNavigationCommitted("https://www.netflix.com/watch/10", cfg);
  check(act.kind == DrmTabActionKind::kActivateContainer &&
            drm_tab.OnContainerActivated(act.generation) &&
            drm_tab.state() == DrmTabState::kSystemContainer,
        "DRM tab active on Windows WebView2");

  cfg.enabled = false;
  auto kill_act = drm_tab.OnPolicyConfigChanged(cfg);
  check(kill_act.kind == DrmTabActionKind::kReturnToChromium &&
            kill_act.fallback_reason == DrmFallbackReason::kPolicyDisabled &&
            drm_tab.state() == DrmTabState::kReturningToChromium,
        "Global kill switch immediately initiates return to native Chromium");
  check(drm_tab.OnReturnedToChromium(kill_act.generation) &&
            drm_tab.state() == DrmTabState::kChromium &&
            !ShouldInterceptHotPathForDrmTab(drm_tab.state()),
        "After kill switch completes, tab is back in zero-intrusion kChromium");

  // Kill switch while prompt pending dismisses prompt cleanly.
  cfg.enabled = true;
  auto prompt = drm_tab.OnEmePlaybackFailure(
      "https://www.youtube.com/watch?v=PAID_KILL_TEST", cfg);
  check(prompt.kind == DrmTabActionKind::kShowPrompt &&
            drm_tab.state() == DrmTabState::kPromptPending,
        "Prompt pending");
  cfg.enabled = false;
  auto hide = drm_tab.OnPolicyConfigChanged(cfg);
  check(hide.kind == DrmTabActionKind::kHidePrompt &&
            drm_tab.state() == DrmTabState::kChromium,
        "Kill switch dismisses pending prompt immediately");

  // 4. Missing OS runtime (e.g. Windows without WebView2) fails open cleanly.
  cfg.enabled = true;
  DrmTabStateMachine no_rt(DrmPlatform::kWindows, /*system_drm_available=*/false,
                           false);
  check(no_rt.OnNavigationCommitted("https://www.disneyplus.com/video/1", cfg)
                .kind == DrmTabActionKind::kNone &&
            no_rt.state() == DrmTabState::kChromium,
        "Missing WebView2 runtime stays cleanly in kChromium");

  // Dynamic runtime loss during activation fails open and destroys container.
  DrmTabStateMachine rt_loss(DrmPlatform::kWindows, true, false);
  auto act2 = rt_loss.OnNavigationCommitted("https://www.hulu.com/watch/1", cfg);
  check(act2.kind == DrmTabActionKind::kActivateContainer, "Activating Hulu");
  auto lost = rt_loss.OnRuntimeUnavailable();
  check(lost.kind == DrmTabActionKind::kDestroyContainer &&
            lost.fallback_reason == DrmFallbackReason::kPlatformUnsupported &&
            rt_loss.state() == DrmTabState::kChromium &&
            !rt_loss.OnContainerActivated(act2.generation),
        "Runtime loss destroys container, settles in kChromium, invalidates generation");
  check(rt_loss.OnNavigationCommitted("https://www.netflix.com/watch/1", cfg)
                .kind == DrmTabActionKind::kNone,
        "After runtime loss, future navigations stay in kChromium");

  // 5. Single-tab isolation: normal_tab remains completely untouched.
  check(normal_tab.state() == DrmTabState::kChromium &&
            normal_tab.generation() == 0,
        "DRM tab transitions and failures never pollute other normal tabs");
}

void TestShortcutsAndHostInterface() {
  using namespace zan;
  check(ClassifyDrmHostShortcut(DrmPlatform::kMacOS, 'w', true, false, false) ==
            DrmHostShortcut::kCloseTab,
        "Cmd+W maps to kCloseTab");
  check(ClassifyDrmHostShortcut(DrmPlatform::kWindows, 't', true, false, false) ==
            DrmHostShortcut::kNewTab,
        "Ctrl+T maps to kNewTab");
  check(ClassifyDrmHostShortcut(DrmPlatform::kWindows, 'l', true, false, false) ==
            DrmHostShortcut::kFocusLocation,
        "Ctrl+L maps to kFocusLocation");
  check(ClassifyDrmHostShortcut(DrmPlatform::kMacOS, 'r', true, false, false) ==
            DrmHostShortcut::kReload,
        "Cmd+R maps to kReload");
  check(ClassifyDrmHostShortcut(DrmPlatform::kMacOS, 'r', true, true, false) ==
            DrmHostShortcut::kReloadBypassCache,
        "Shift+Cmd+R maps to kReloadBypassCache");
  check(ClassifyDrmHostShortcut(DrmPlatform::kWindows, '\t', true, false, false) ==
            DrmHostShortcut::kNextTab,
        "Ctrl+Tab maps to kNextTab");
  check(ClassifyDrmHostShortcut(DrmPlatform::kWindows, '\t', true, true, false) ==
            DrmHostShortcut::kPrevTab,
        "Ctrl+Shift+Tab maps to kPrevTab");
  check(ClassifyDrmHostShortcut(DrmPlatform::kMacOS, '=', true, false, false) ==
            DrmHostShortcut::kZoomIn,
        "Cmd+= maps to kZoomIn");
  check(ClassifyDrmHostShortcut(DrmPlatform::kMacOS, '-', true, false, false) ==
            DrmHostShortcut::kZoomOut,
        "Cmd+- maps to kZoomOut");
  check(ClassifyDrmHostShortcut(DrmPlatform::kMacOS, '0', true, false, false) ==
            DrmHostShortcut::kZoomReset,
        "Cmd+0 maps to kZoomReset");
  check(ClassifyDrmHostShortcut(DrmPlatform::kLinux, 'w', true, false, false) ==
            DrmHostShortcut::kNone,
        "Linux returns kNone for container shortcut classifier");

  // Exercise DrmContainerHost interface with mock host & delegate.
  MockDrmContainerHost host;
  MockDelegate delegate;
  int dummy_parent = 1;
  DrmContainerCreateParams params;
  params.backend = DrmContainerBackend::kWebKitFairPlay;
  params.storage = ComputeDrmStoragePolicy(true, "profile-a");
  params.generation = 7;
  params.initial_url = "https://www.netflix.com/watch/1";
  params.bounds = {0, 0, 1280, 720, 2.0f};
  params.initially_muted = true;
  params.initially_visible = true;

  check(host.Attach(&dummy_parent, params, &delegate) && host.IsAlive() &&
            delegate.activated_gen == 7 && host.muted_ && host.visible_,
        "MockDrmContainerHost attaches and notifies delegate");
  // OTR storage blocks cookie injection/export.
  DrmCookieRecord c;
  c.name = "sid";
  c.value = "1";
  host.InjectCookies({c});
  size_t exported = 99;
  host.ExportCookies("https://www.netflix.com/",
                     [&](std::vector<DrmCookieRecord> out) {
                       exported = out.size();
                     });
  check(exported == 0, "OTR host refuses cookie injection/export");
  host.SetVisible(false);
  host.SetMuted(true);
  host.DetachAndDestroy();
  check(!host.IsAlive() && !host.visible_, "DetachAndDestroy clears live state");
}

}  // namespace

int main() {
  TestPlatformBackends();
  TestUrlParsingAndDomainClassification();
  TestProtectedMediaScopes();
  TestStateMachineDedicatedAndYouTubeFlows();
  TestProfileOtrIsolationAndCookies();
  TestEverydayPathZeroIntrusionAndKillSwitch();
  TestShortcutsAndHostInterface();
  std::printf("DRM_TAB_POLICY_PASS checks=%d\n", g_checks);
  return 0;
}
"""


def main() -> int:
    compiler = cxx_compiler()
    extra_flags = ["-Wunsafe-buffer-usage"] if is_clang(compiler) else []
    exe_name = (
        "drm_tab_policy_probe.exe"
        if platform.system() == "Windows"
        else "drm_tab_policy_probe"
    )
    with tempfile.TemporaryDirectory(prefix="zan_drm_policy_") as tmp:
        out = _compile_and_run(
            PROBE_SRC,
            exe_name,
            tmp_dir=pathlib.Path(tmp),
            include_overlay=True,
            include_dirs=[ZAN_DIR],
            extra_flags=extra_flags,
            capture_output=True,
            cxx=compiler,
        ).strip()
    print(out)
    assert "DRM_TAB_POLICY_PASS" in out, f"unexpected output: {out!r}"
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
