#!/usr/bin/env python3
"""Offline C++20 test of the Mixed DRM Tab per-tab state machine in
zan_drm_tab_state.h (routing, prompts, activation, leaving, runtime availability)
and a compile check of the container contract in zan_drm_container_host.h.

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
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

// What <windows.h> defines without NOMINMAX.
#define min(a, b) (((a) < (b)) ? (a) : (b))
#define max(a, b) (((a) > (b)) ? (a) : (b))
#include "chrome/browser/ui/zan/zan_drm_container_host.h"
#include "chrome/browser/ui/zan/zan_drm_tab_state.h"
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
const DrmUrl kElsewhere = Url("example.com");
const DrmUrl kFilmA = Url("www.youtube.com", "/watch", "v=FILM_A");
const DrmUrl kFilmASeek = Url("www.youtube.com", "/watch", "v=FILM_A&t=90s");
const DrmUrl kFilmB = Url("www.youtube.com", "/watch", "v=FILM_B");
const DrmUrl kYouTubeHome = Url("www.youtube.com");

bool IsNone(const DrmTabAction& a) { return a.kind == DrmTabActionKind::kNone; }

// The browser navigates the tab's Chromium page to `url`.
DrmTabAction Go(DrmTabStateMachine& tab,
                const DrmUrl& url,
                const DrmRoutingConfig& config) {
  return tab.OnChromiumNavigationCommitted(url, DrmNavigationSource::kBrowser,
                                           config);
}

DrmRoute WholeSite(std::string_view domain) {
  return DrmRoute{DrmRoute::Kind::kWholeSite, std::string(domain)};
}
DrmRoute Film(std::string_view id) {
  return DrmRoute{DrmRoute::Kind::kFilm, "youtube:video:" + std::string(id)};
}

// A tab on macOS that is in the container on Netflix.
DrmTabStateMachine InNetflixContainer(const DrmRoutingConfig& cfg) {
  DrmTabStateMachine tab(DrmPlatform::kMacOS, true);
  const DrmTabAction act = Go(tab, kNetflix, cfg);
  check(tab.OnContainerActivated(act.generation) &&
            tab.state() == DrmTabState::kSystemContainer,
        "setup: Netflix tab is in the container");
  return tab;
}

void TestDefaultConfigZeroIntrusion() {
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
    DrmTabStateMachine tab(platform, true);
    for (const DrmUrl& url :
         {kElsewhere, Url("github.com", "/AFK-surf/zan"),
          Url("google.com", "/search", "q=zan"),
          Url("wikipedia.org", "/wiki/Browser"), http_netflix, chrome_settings,
          about_blank, Url("spotify.com", "/"), Url("open.spotify.com", "/track/1"),
          Url("tidal.com", "/"), kYouTubeHome, kFilmA,
          Url("youtu.be", "/FILM_A")}) {
      check(IsNone(Go(tab, url, default_cfg)) &&
                tab.state() == DrmTabState::kChromium &&
                tab.generation() == 0 &&
                !ShouldInterceptHotPathForDrmTab(tab.state()),
            "Default config: ordinary/non-HTTPS/L3/on-demand sites stay in Chromium");
    }
  }

  for (DrmTabStateMachine tab :
       {DrmTabStateMachine(DrmPlatform::kLinux, true),
        DrmTabStateMachine(DrmPlatform::kMacOS, false),
        DrmTabStateMachine(DrmPlatform::kWindows, false)}) {
    for (const DrmUrl& url :
         {kNetflix, Url("tv.apple.com", "/"), kFilmA, kElsewhere}) {
      check(IsNone(Go(tab, url, default_cfg)) &&
                IsNone(tab.OnEmePlaybackFailure(tab.navigation_serial(),
                                                default_cfg)) &&
                IsNone(tab.OnUserRequestContainer(default_cfg)) &&
                tab.state() == DrmTabState::kChromium &&
                tab.generation() == 0 &&
                !ShouldInterceptHotPathForDrmTab(tab.state()),
            "Linux or unavailable runtime stays in Chromium even on streaming sites");
    }
  }
}

void TestDedicatedSiteRoutes() {
  DrmRoutingConfig cfg = Enabled();
  DrmTabStateMachine mac(DrmPlatform::kMacOS, true);
  check(!ShouldInterceptHotPathForDrmTab(mac.state()) && mac.generation() == 0,
        "A new tab is plain Chromium");
  check(IsNone(Go(mac, kElsewhere, cfg)) &&
            mac.state() == DrmTabState::kChromium &&
            !ShouldInterceptHotPathForDrmTab(mac.state()) &&
            mac.generation() == 0,
        "An ordinary site leaves the tab untouched");
  const DrmTabAction act = Go(mac, kNetflix, cfg);
  check(act.kind == DrmTabActionKind::kActivateContainer &&
            act.backend == DrmContainerBackend::kWebKitFairPlay &&
            act.target_url == kNetflix && act.scope == WholeSite("netflix.com") &&
            act.generation == mac.generation() && act.generation != 0 &&
            mac.state() == DrmTabState::kActivating &&
            ShouldInterceptHotPathForDrmTab(mac.state()),
        "Netflix activates the WKWebView container at that address");
  check(!mac.OnContainerActivated(act.generation + 1) &&
            mac.state() == DrmTabState::kActivating,
        "An activation result for another generation is refused");
  check(mac.OnContainerActivated(act.generation) &&
            mac.state() == DrmTabState::kSystemContainer &&
            !mac.OnContainerActivated(act.generation),
        "The matching result is accepted once");

  DrmTabStateMachine win(DrmPlatform::kWindows, true);
  check(Go(win, kDisney, cfg).backend ==
            DrmContainerBackend::kWebView2,
        "Windows activates WebView2");

  for (DrmTabStateMachine tab :
       {DrmTabStateMachine(DrmPlatform::kLinux, true),
        DrmTabStateMachine(DrmPlatform::kMacOS, false)}) {
    check(IsNone(Go(tab, kNetflix, cfg)) &&
              IsNone(tab.OnEmePlaybackFailure(tab.navigation_serial(), cfg)) &&
              IsNone(tab.OnUserRequestContainer(cfg)) &&
              tab.state() == DrmTabState::kChromium,
          "Without a system engine nothing ever leaves Chromium");
  }

  DrmRoutingConfig manual = Enabled();
  manual.auto_switch_dedicated_domains = false;
  DrmTabStateMachine tab(DrmPlatform::kMacOS, true);
  check(IsNone(Go(tab, kNetflixWatch, manual)) &&
            tab.state() == DrmTabState::kChromium,
        "With auto-switch off a dedicated site stays in Chromium");
  const DrmTabAction prompt =
      tab.OnEmePlaybackFailure(tab.navigation_serial(), manual);
  check(prompt.kind == DrmTabActionKind::kShowPrompt, "...and prompts on failure");
  const DrmTabAction yes = tab.OnPromptDecision(DrmPromptChoice::kThisFilmOnly,
                                                prompt.prompt_id, manual);
  check(yes.kind == DrmTabActionKind::kActivateContainer &&
            yes.scope == WholeSite("netflix.com") &&
            tab.OnContainerActivated(yes.generation) &&
            tab.StaysInContainer(kNetflix, manual),
        "...and accepting takes the whole dedicated site, not one page");
}

void TestNavigationInsideAndOutOfContainer() {
  DrmRoutingConfig cfg = Enabled();
  DrmTabStateMachine tab = InNetflixContainer(cfg);
  const uint64_t gen = tab.generation();

  check(IsNone(tab.OnContainerNavigationCommitted(gen, kNetflixWatch, cfg)) &&
            tab.state() == DrmTabState::kSystemContainer &&
            tab.current_url() == kNetflixWatch && tab.generation() == gen,
        "The container navigating inside the site moves the tab with it");
  check(IsNone(tab.OnContainerNavigationCommitted(gen - 1, kElsewhere, cfg)) &&
            tab.current_url() == kNetflixWatch,
        "A commit from an older container is ignored");
  check(IsNone(tab.OnChromiumNavigationCommitted(
            kNetflix, DrmNavigationSource::kPage, cfg)) &&
            tab.current_url() == kNetflixWatch &&
            tab.state() == DrmTabState::kSystemContainer &&
            tab.generation() == gen,
        "The parked Chromium page committing inside the site by itself "
        "moves nothing");
  {
    // The browser takes Chromium's page back to another page of the site.
    DrmTabStateMachine back = InNetflixContainer(cfg);
    back.OnContainerNavigationCommitted(back.generation(), kNetflixWatch, cfg);
    const uint64_t old = back.generation();
    const DrmTabAction again = Go(back, kNetflix, cfg);
    check(again.kind == DrmTabActionKind::kActivateContainer &&
              again.target_url == kNetflix && again.generation != old &&
              again.scope == WholeSite("netflix.com") &&
              back.state() == DrmTabState::kActivating &&
              back.current_url() == kNetflix,
          "The browser moving Chromium's page inside the site moves the tab "
          "there, and the page gets a container of its own");
    back.OnContainerActivated(again.generation);
    back.OnContainerNavigationCommitted(again.generation, kNetflixWatch, cfg);
    check(IsNone(Go(back, kNetflixWatch, cfg)) &&
              back.generation() == again.generation,
          "...but not when that is the page the tab is on already");
  }
  check(tab.StaysInContainer(Url("netflix.com"), cfg) &&
            tab.StaysInContainer(Url("help.netflix.com", "/a"), cfg) &&
            !tab.StaysInContainer(kDisney, cfg) &&
            !tab.StaysInContainer(kElsewhere, cfg) &&
            !tab.StaysInContainer(kFilmA, cfg) &&
            !tab.StaysInContainer(kYouTubeHome, cfg),
        "A whole-site container keeps its own site, on any of its hosts, and "
        "no other site, dedicated or not");

  const DrmTabAction off = tab.OnContainerNavigationCommitted(gen, kElsewhere, cfg);
  check(off.kind == DrmTabActionKind::kLeaveContainer &&
            off.fallback_reason == DrmFallbackReason::kNavigatedAway &&
            off.load_in_chromium && off.target_url == kElsewhere &&
            off.generation != gen && tab.state() == DrmTabState::kChromium &&
            !ShouldInterceptHotPathForDrmTab(tab.state()),
        "The container leaving the site hands the tab to Chromium at that address");
  check(IsNone(Go(tab, kElsewhere, cfg)) &&
            tab.state() == DrmTabState::kChromium,
        "...and Chromium arriving there changes nothing");

  DrmTabStateMachine typed = InNetflixContainer(cfg);
  const DrmTabAction away = Go(typed, kElsewhere, cfg);
  check(away.kind == DrmTabActionKind::kLeaveContainer &&
            !away.load_in_chromium && typed.current_url() == kElsewhere &&
            typed.state() == DrmTabState::kChromium,
        "Chromium itself navigating off the site leaves without a second load");
}

void TestNavigationWhileActivating() {
  DrmRoutingConfig cfg = Enabled();
  DrmTabStateMachine tab(DrmPlatform::kMacOS, true);
  const DrmTabAction first = Go(tab, kNetflix, cfg);
  check(IsNone(Go(tab, kNetflix, cfg)) &&
            tab.generation() == first.generation,
        "Committing the address being activated again restarts nothing");

  const DrmTabAction second = Go(tab, kDisney, cfg);
  check(second.kind == DrmTabActionKind::kActivateContainer &&
            second.target_url == kDisney &&
            second.generation != first.generation &&
            tab.state() == DrmTabState::kActivating &&
            tab.current_url() == kDisney,
        "A new address while activating starts a new activation there");
  check(!tab.OnContainerActivated(first.generation) &&
            tab.state() == DrmTabState::kActivating,
        "The superseded activation's success is refused");
  check(IsNone(tab.OnContainerActivationFailed(first.generation)) &&
            IsNone(tab.OnContainerCrashed(first.generation)) &&
            tab.state() == DrmTabState::kActivating &&
            tab.generation() == second.generation,
        "...and its failure or crash cannot cancel the new one");
  check(tab.OnContainerActivated(second.generation) &&
            tab.current_url() == kDisney,
        "The new activation completes at the new address");

  DrmTabStateMachine gone(DrmPlatform::kMacOS, true);
  const DrmTabAction act = Go(gone, kNetflix, cfg);
  const DrmTabAction leave = Go(gone, kElsewhere, cfg);
  check(leave.kind == DrmTabActionKind::kLeaveContainer &&
            !leave.load_in_chromium && gone.state() == DrmTabState::kChromium &&
            !gone.OnContainerActivated(act.generation) &&
            gone.state() == DrmTabState::kChromium,
        "Leaving the site while activating cancels it; a late success is refused");
}

void TestLeavingStaysLeft() {
  DrmRoutingConfig cfg = Enabled();
  // The user switches back.
  DrmTabStateMachine tab = InNetflixContainer(cfg);
  const uint64_t gen = tab.generation();
  const DrmTabAction back = tab.OnUserSwitchToChromium();
  check(back.kind == DrmTabActionKind::kLeaveContainer &&
            back.fallback_reason == DrmFallbackReason::kUserRequested &&
            back.load_in_chromium && back.target_url == kNetflix &&
            tab.state() == DrmTabState::kChromium,
        "Switching back is complete at once, with no container answer awaited");
  check(IsNone(Go(tab, kNetflix, cfg)) &&
            IsNone(Go(tab, kNetflixWatch, cfg)) &&
            tab.state() == DrmTabState::kChromium,
        "Chromium loading that site again does not pull the tab back");
  check(IsNone(tab.OnContainerCrashed(gen)) &&
            !tab.OnContainerActivated(gen) &&
            IsNone(tab.OnContainerNavigationCommitted(gen, kNetflix, cfg)) &&
            tab.state() == DrmTabState::kChromium,
        "Late events of the container that was left are ignored");
  const DrmRoutingConfig denied = DenyAllKnown();
  check(IsNone(tab.OnPolicyConfigChanged(denied)) &&
            tab.state() == DrmTabState::kChromium,
        "Denylisting after a switch-back finds nothing left to undo");
  check(Go(tab, kDisney, cfg).kind ==
            DrmTabActionKind::kActivateContainer,
        "Another dedicated site still routes");

  // The way back is the user's.
  DrmTabStateMachine again = InNetflixContainer(cfg);
  again.OnUserSwitchToChromium();
  const DrmTabAction request = again.OnUserRequestContainer(cfg);
  check(request.kind == DrmTabActionKind::kActivateContainer &&
            request.target_url == kNetflix &&
            again.OnContainerActivated(request.generation),
        "Asking for the container brings it back");
  again.OnContainerNavigationCommitted(again.generation(), kElsewhere, cfg);
  check(Go(again, kNetflix, cfg).kind ==
            DrmTabActionKind::kActivateContainer,
        "...and the site routes by itself again afterwards");

  // A crash must not loop.
  DrmTabStateMachine crashed = InNetflixContainer(cfg);
  const uint64_t crashed_gen = crashed.generation();
  const DrmTabAction crash = crashed.OnContainerCrashed(crashed_gen);
  check(crash.kind == DrmTabActionKind::kLeaveContainer &&
            crash.fallback_reason == DrmFallbackReason::kContainerCrashed &&
            crash.load_in_chromium && crashed.state() == DrmTabState::kChromium &&
            crashed.last_fallback_reason() == DrmFallbackReason::kContainerCrashed,
        "A crash returns the tab to Chromium");
  check(IsNone(Go(crashed, kNetflix, cfg)) &&
            IsNone(crashed.OnContainerCrashed(crashed_gen)) &&
            crashed.state() == DrmTabState::kChromium,
        "...and Chromium reloading the page does not activate again");

  // Neither must a failed activation.
  DrmTabStateMachine failed(DrmPlatform::kWindows, true);
  const DrmTabAction act = Go(failed, kNetflix, cfg);
  const DrmTabAction fail = failed.OnContainerActivationFailed(act.generation);
  check(fail.kind == DrmTabActionKind::kLeaveContainer &&
            fail.fallback_reason == DrmFallbackReason::kActivationFailed &&
            !fail.load_in_chromium && failed.state() == DrmTabState::kChromium,
        "A failed activation leaves the tab on Chromium's page");
  check(IsNone(failed.OnContainerActivationFailed(act.generation)) &&
            IsNone(Go(failed, kNetflixWatch, cfg)) &&
            failed.state() == DrmTabState::kChromium,
        "...is reported once, and the site is not tried again by itself");

  DrmTabStateMachine early(DrmPlatform::kMacOS, true);
  const DrmTabAction pending = Go(early, kNetflix, cfg);
  const DrmTabAction early_crash = early.OnContainerCrashed(pending.generation);
  check(early_crash.kind == DrmTabActionKind::kLeaveContainer &&
            !early_crash.load_in_chromium &&
            early.state() == DrmTabState::kChromium,
        "A crash before the first page leaves Chromium's page as it is");
}

void TestDenylistAndRuntimeLoss() {
  DrmRoutingConfig cfg = Enabled();
  const DrmRoutingConfig off = DenyAllKnown();

  DrmTabStateMachine in = InNetflixContainer(cfg);
  const DrmTabAction leave = in.OnPolicyConfigChanged(off);
  check(leave.kind == DrmTabActionKind::kLeaveContainer &&
            leave.fallback_reason == DrmFallbackReason::kPolicyDisabled &&
            leave.load_in_chromium && in.state() == DrmTabState::kChromium,
        "Denylisting takes a tab out of the container at once");
  check(IsNone(Go(in, kNetflix, off)) &&
            IsNone(in.OnUserRequestContainer(off)) &&
            IsNone(in.OnEmePlaybackFailure(in.navigation_serial(), off)),
        "...and nothing routes, prompts, or activates while denylisted");

  DrmTabStateMachine activating(DrmPlatform::kMacOS, true);
  const DrmTabAction act = Go(activating, kNetflix, cfg);
  const DrmTabAction cancel = activating.OnPolicyConfigChanged(off);
  check(cancel.kind == DrmTabActionKind::kLeaveContainer &&
            !cancel.load_in_chromium &&
            !activating.OnContainerActivated(act.generation) &&
            activating.state() == DrmTabState::kChromium,
        "Denylisting cancels an activation in flight");

  DrmTabStateMachine prompting(DrmPlatform::kMacOS, true);
  Go(prompting, kFilmA, cfg);
  const DrmTabAction prompt =
      prompting.OnEmePlaybackFailure(prompting.navigation_serial(), cfg);
  check(prompting.OnPolicyConfigChanged(off).kind == DrmTabActionKind::kHidePrompt &&
            prompting.state() == DrmTabState::kChromium &&
            IsNone(prompting.OnPromptDecision(DrmPromptChoice::kThisFilmOnly,
                                              prompt.prompt_id, off)),
        "Denylisting takes a prompt down, and its late answer does nothing");

  DrmRoutingConfig denied = cfg;
  denied.user_denylist = {"netflix.com"};
  DrmTabStateMachine listed = InNetflixContainer(cfg);
  check(listed.OnPolicyConfigChanged(denied).kind ==
                DrmTabActionKind::kLeaveContainer &&
            IsNone(Go(listed, kNetflix, denied)),
        "Denylisting the site the tab is on leaves the container too");
  DrmTabStateMachine kept = InNetflixContainer(cfg);
  denied.user_denylist = {"hulu.com"};
  check(IsNone(kept.OnPolicyConfigChanged(denied)) &&
            kept.state() == DrmTabState::kSystemContainer,
        "A settings change that does not concern the tab leaves it alone");

  DrmTabStateMachine lost = InNetflixContainer(cfg);
  const DrmTabAction gone = lost.OnRuntimeUnavailable();
  check(gone.kind == DrmTabActionKind::kLeaveContainer &&
            gone.fallback_reason == DrmFallbackReason::kPlatformUnsupported &&
            lost.state() == DrmTabState::kChromium &&
            IsNone(Go(lost, kDisney, cfg)),
        "Losing the system engine returns to Chromium and stops routing");
}

void TestOnDemandPrompts() {
  DrmRoutingConfig cfg = Enabled();
  DrmTabStateMachine tab(DrmPlatform::kWindows, true);
  check(IsNone(Go(tab, kYouTubeHome, cfg)) &&
            IsNone(tab.OnEmePlaybackFailure(tab.navigation_serial(), cfg)) &&
            IsNone(tab.OnUserRequestContainer(cfg)) &&
            tab.state() == DrmTabState::kChromium,
        "A YouTube page that is not a film never prompts or switches");
  check(IsNone(Go(tab, kFilmA, cfg)) &&
            tab.state() == DrmTabState::kChromium,
        "A YouTube video plays in Chromium until it fails");
  const uint64_t doc_a = tab.navigation_serial();
  const DrmTabAction prompt_a = tab.OnEmePlaybackFailure(doc_a, cfg);
  check(prompt_a.kind == DrmTabActionKind::kShowPrompt &&
            prompt_a.backend == DrmContainerBackend::kWebView2 &&
            prompt_a.target_url == kFilmA && prompt_a.prompt_id != 0 &&
            tab.state() == DrmTabState::kPromptPending &&
            !ShouldInterceptHotPathForDrmTab(tab.state()),
        "A failed film prompts, and a prompt alone creates nothing");
  check(IsNone(tab.OnEmePlaybackFailure(doc_a, cfg)), "One prompt per failure");
  check(IsNone(Go(tab, kFilmASeek, cfg)) &&
            tab.state() == DrmTabState::kPromptPending,
        "Seeking in the film keeps its prompt");

  // Film A's prompt is replaced by film B's; A's late answer must not
  // approve B.
  check(Go(tab, kFilmB, cfg).kind ==
                DrmTabActionKind::kHidePrompt &&
            tab.state() == DrmTabState::kChromium,
        "Going to another film takes the prompt down");
  check(IsNone(tab.OnEmePlaybackFailure(doc_a, cfg)) &&
            tab.state() == DrmTabState::kChromium &&
            tab.current_url() == kFilmB,
        "A failure from the document the tab left is dropped");
  const DrmTabAction prompt_b =
      tab.OnEmePlaybackFailure(tab.navigation_serial(), cfg);
  check(prompt_b.kind == DrmTabActionKind::kShowPrompt &&
            prompt_b.prompt_id != prompt_a.prompt_id &&
            prompt_b.target_url == kFilmB,
        "The second prompt has its own id");
  check(IsNone(tab.OnPromptDecision(DrmPromptChoice::kThisFilmOnly,
                                    prompt_a.prompt_id, cfg)) &&
            tab.state() == DrmTabState::kPromptPending,
        "The first prompt's late answer does not approve the second film");
  const DrmTabAction yes = tab.OnPromptDecision(DrmPromptChoice::kThisFilmOnly,
                                                prompt_b.prompt_id, cfg);
  check(yes.kind == DrmTabActionKind::kActivateContainer &&
            yes.target_url == kFilmB &&
            yes.scope == Film("FILM_B") &&
            !yes.persist_auto_switch_eme &&
            tab.OnContainerActivated(yes.generation),
        "The second prompt's own answer switches that film only");
  check(IsNone(tab.OnPromptDecision(DrmPromptChoice::kThisFilmOnly,
                                    prompt_b.prompt_id, cfg)),
        "A prompt is answered once");

  const uint64_t gen = tab.generation();
  check(IsNone(tab.OnContainerNavigationCommitted(
            gen, Url("www.youtube.com", "/watch", "v=FILM_B&t=5s"), cfg)) &&
            tab.state() == DrmTabState::kSystemContainer,
        "Seeking in the film stays in the container");
  const DrmTabAction other = tab.OnContainerNavigationCommitted(gen, kFilmA, cfg);
  check(other.kind == DrmTabActionKind::kLeaveContainer &&
            other.load_in_chromium && other.target_url == kFilmA &&
            tab.state() == DrmTabState::kChromium,
        "Another video goes back to Chromium");

  // The other three answers.
  DrmTabStateMachine dismiss(DrmPlatform::kMacOS, true);
  Go(dismiss, kFilmA, cfg);
  DrmTabAction p = dismiss.OnEmePlaybackFailure(dismiss.navigation_serial(), cfg);
  DrmTabAction d = dismiss.OnPromptDecision(DrmPromptChoice::kDismissForSession,
                                            p.prompt_id, cfg);
  check(d.kind == DrmTabActionKind::kHidePrompt &&
            d.add_to_denylist_domain.empty() &&
            IsNone(dismiss.OnEmePlaybackFailure(dismiss.navigation_serial(), cfg)),
        "Dismissing silences that film for the tab");
  Go(dismiss, kFilmB, cfg);
  check(dismiss.OnEmePlaybackFailure(dismiss.navigation_serial(), cfg).kind ==
            DrmTabActionKind::kShowPrompt,
        "...but not another film");

  DrmTabStateMachine never(DrmPlatform::kMacOS, true);
  Go(never, kFilmA, cfg);
  p = never.OnEmePlaybackFailure(never.navigation_serial(), cfg);
  d = never.OnPromptDecision(DrmPromptChoice::kNeverForDomain, p.prompt_id, cfg);
  check(d.kind == DrmTabActionKind::kHidePrompt &&
            d.add_to_denylist_domain == "youtube.com",
        "Never for this site names the list entry to denylist, not the host "
        "the film was on");
  check(IsNone(never.OnEmePlaybackFailure(never.navigation_serial(), cfg)),
        "...and the film stops prompting at once");
  DrmRoutingConfig denied = cfg;
  denied.user_denylist = {d.add_to_denylist_domain};
  Go(never, kFilmB, denied);
  check(IsNone(never.OnEmePlaybackFailure(never.navigation_serial(), denied)),
        "...as does the rest of the host once it is on the denylist");
  Go(never, Url("music.youtube.com", "/watch", "v=B"), denied);
  check(IsNone(never.OnEmePlaybackFailure(never.navigation_serial(), denied)),
        "...and the site's other hosts");

  DrmTabStateMachine always(DrmPlatform::kMacOS, true);
  Go(always, kFilmA, cfg);
  p = always.OnEmePlaybackFailure(always.navigation_serial(), cfg);
  d = always.OnPromptDecision(DrmPromptChoice::kAutoSwitchProtectedFilms,
                              p.prompt_id, cfg);
  check(d.kind == DrmTabActionKind::kActivateContainer &&
            d.persist_auto_switch_eme,
        "Auto-switch protected films switches and asks to remember it");

  DrmRoutingConfig remembered = cfg;
  remembered.auto_switch_on_demand_eme = true;
  DrmTabStateMachine direct(DrmPlatform::kMacOS, true);
  Go(direct, kFilmA, remembered);
  d = direct.OnEmePlaybackFailure(direct.navigation_serial(), remembered);
  check(d.kind == DrmTabActionKind::kActivateContainer &&
            d.scope == Film("FILM_A") &&
            direct.state() == DrmTabState::kActivating,
        "Once remembered, a failed film switches without a prompt");

  DrmTabStateMachine pending(DrmPlatform::kMacOS, true);
  Go(pending, kFilmA, cfg);
  pending.OnEmePlaybackFailure(pending.navigation_serial(), cfg);
  check(pending.OnUserSwitchToChromium().kind == DrmTabActionKind::kHidePrompt &&
            IsNone(pending.OnEmePlaybackFailure(pending.navigation_serial(), cfg)),
        "Choosing Chromium at a prompt dismisses that film");

  DrmTabStateMachine routed(DrmPlatform::kMacOS, true);
  Go(routed, kFilmA, cfg);
  routed.OnEmePlaybackFailure(routed.navigation_serial(), cfg);
  check(Go(routed, kNetflix, cfg).kind ==
                DrmTabActionKind::kActivateContainer &&
            routed.state() == DrmTabState::kActivating,
        "Going from a prompt to a dedicated site activates there");
}

void TestL3AudioSites() {
  DrmRoutingConfig cfg = Enabled();
  const DrmUrl track = Url("open.spotify.com", "/track/7");
  DrmTabStateMachine tab(DrmPlatform::kMacOS, true);
  check(IsNone(Go(tab, track, cfg)) &&
            tab.state() == DrmTabState::kChromium &&
            !ShouldInterceptHotPathForDrmTab(tab.state()),
        "Spotify stays in Chromium by default");
  check(tab.OnEmePlaybackFailure(tab.navigation_serial(), cfg).kind ==
            DrmTabActionKind::kShowPrompt,
        "...and prompts only after a real failure");
  cfg.user_allowlist = {"spotify.com"};
  DrmTabStateMachine listed(DrmPlatform::kWindows, true);
  check(Go(listed, track, cfg).kind ==
            DrmTabActionKind::kActivateContainer,
        "Allowlisted by the user, it routes like a dedicated site");
}

void TestTabClose() {
  DrmRoutingConfig cfg = Enabled();
  DrmTabStateMachine in = InNetflixContainer(cfg);
  const uint64_t gen = in.generation();
  const DrmTabAction close = in.OnTabClosed();
  check(close.kind == DrmTabActionKind::kLeaveContainer &&
            close.fallback_reason == DrmFallbackReason::kTabClosed &&
            !close.load_in_chromium && in.state() == DrmTabState::kChromium &&
            !in.OnContainerActivated(gen) && IsNone(in.OnContainerCrashed(gen)),
        "Closing a tab destroys its container and loads nothing");
  DrmTabStateMachine plain(DrmPlatform::kMacOS, true);
  Go(plain, kElsewhere, cfg);
  check(IsNone(plain.OnTabClosed()), "Closing an ordinary tab does nothing");
  DrmTabStateMachine prompting(DrmPlatform::kMacOS, true);
  Go(prompting, kFilmA, cfg);
  const DrmTabAction p =
      prompting.OnEmePlaybackFailure(prompting.navigation_serial(), cfg);
  check(IsNone(prompting.OnTabClosed()) &&
            IsNone(prompting.OnPromptDecision(DrmPromptChoice::kThisFilmOnly,
                                              p.prompt_id, cfg)),
        "A closed tab's prompt cannot activate anything");
}

// Every way the tab is taken off a host, each followed by every way it could
// come back without the user asking. None may.
void TestNothingBringsATabBackButTheUser() {
  DrmRoutingConfig cfg = Enabled();
  cfg.auto_switch_on_demand_eme = true;
  enum class Off { kUserSwitch, kCrash, kCrashEarly, kFailed, kNever };
  for (const Off off : {Off::kUserSwitch, Off::kCrash, Off::kCrashEarly,
                        Off::kFailed, Off::kNever}) {
    for (const DrmUrl& page : {kNetflixWatch, kFilmA}) {
      DrmRoutingConfig entry = cfg;
      // "Never" is an answer to a prompt, so that path starts from one.
      entry.auto_switch_dedicated_domains = off != Off::kNever;
      entry.auto_switch_on_demand_eme = off != Off::kNever;
      DrmTabStateMachine tab(DrmPlatform::kMacOS, true);
      DrmTabAction act = Go(tab, page, entry);
      if (IsNone(act)) {
        act = tab.OnEmePlaybackFailure(tab.navigation_serial(), entry);
      }
      const uint64_t doc = tab.navigation_serial();
      bool reloads = false;
      switch (off) {
        case Off::kUserSwitch:
          tab.OnContainerActivated(act.generation);
          reloads = tab.OnUserSwitchToChromium().load_in_chromium;
          break;
        case Off::kCrash:
          tab.OnContainerActivated(act.generation);
          reloads = tab.OnContainerCrashed(act.generation).load_in_chromium;
          break;
        case Off::kCrashEarly:
          reloads = tab.OnContainerCrashed(act.generation).load_in_chromium;
          break;
        case Off::kFailed:
          reloads =
              tab.OnContainerActivationFailed(act.generation).load_in_chromium;
          break;
        case Off::kNever:
          check(act.kind == DrmTabActionKind::kShowPrompt, "setup: a prompt");
          tab.OnPromptDecision(DrmPromptChoice::kNeverForDomain, act.prompt_id,
                               entry);
          break;
      }
      check(tab.state() == DrmTabState::kChromium &&
                reloads == (off == Off::kUserSwitch || off == Off::kCrash),
            "setup: the tab is off the host, in Chromium");
      const uint64_t gen = tab.generation();

      check(IsNone(tab.OnEmePlaybackFailure(doc, cfg)),
            "Off a host: a failure from the document under the container");
      check(IsNone(Go(tab, page, cfg)),
            "Off a host: Chromium committing the page");
      check(IsNone(tab.OnEmePlaybackFailure(tab.navigation_serial(), cfg)),
            "Off a host: a failure in the page Chromium now shows");
      check(IsNone(tab.OnPolicyConfigChanged(cfg)) &&
                !tab.StaysInContainer(page, cfg),
            "Off a host: a settings change");
      check(tab.state() == DrmTabState::kChromium && tab.generation() == gen,
            "Off a host: nothing was activated and no prompt is up");

      // Another site's container navigating to the host hands it to Chromium,
      // which then stays put.
      const DrmTabAction other = Go(tab, kDisney, cfg);
      check(other.kind == DrmTabActionKind::kActivateContainer &&
                tab.OnContainerActivated(other.generation) &&
                !tab.StaysInContainer(page, cfg),
            "Off a host: another site still routes, and does not keep the host");
      const DrmTabAction back =
          tab.OnContainerNavigationCommitted(other.generation, page, cfg);
      check(back.kind == DrmTabActionKind::kLeaveContainer &&
                back.load_in_chromium &&
                IsNone(Go(tab, page, cfg)) &&
                IsNone(tab.OnEmePlaybackFailure(tab.navigation_serial(), cfg)) &&
                tab.state() == DrmTabState::kChromium,
            "Off a host: coming back to it through another site's container");

      const DrmTabAction asked = tab.OnUserRequestContainer(cfg);
      check(asked.kind == DrmTabActionKind::kActivateContainer &&
                asked.target_url == page &&
                tab.OnContainerActivated(asked.generation),
            "The user asking is the way back");
      tab.OnContainerNavigationCommitted(asked.generation, kElsewhere, cfg);
      Go(tab, kElsewhere, cfg);
      act = Go(tab, page, cfg);
      if (IsNone(act)) {
        act = tab.OnEmePlaybackFailure(tab.navigation_serial(), cfg);
      }
      check(act.kind == DrmTabActionKind::kActivateContainer,
            "...and afterwards the host routes by itself again");
    }
  }
}

// Between leaving a container for an address and Chromium committing it,
// Chromium's parked document cannot speak for the tab.
void TestStaleDocumentCannotActivate() {
  DrmRoutingConfig cfg = Enabled();
  cfg.auto_switch_on_demand_eme = true;
  DrmTabStateMachine tab(DrmPlatform::kMacOS, true);
  Go(tab, kFilmA, cfg);
  const uint64_t doc_a = tab.navigation_serial();
  const DrmTabAction in = tab.OnEmePlaybackFailure(doc_a, cfg);
  check(in.kind == DrmTabActionKind::kActivateContainer &&
            in.scope == Film("FILM_A") &&
            tab.OnContainerActivated(in.generation),
        "setup: film A plays in the container");
  const DrmTabAction out =
      tab.OnContainerNavigationCommitted(in.generation, kFilmB, cfg);
  check(out.kind == DrmTabActionKind::kLeaveContainer && out.load_in_chromium &&
            out.target_url == kFilmB && tab.current_url() == kFilmB,
        "setup: the container went on to film B, which Chromium is to load");
  const uint64_t gen = tab.generation();
  check(IsNone(tab.OnEmePlaybackFailure(doc_a, cfg)) &&
            IsNone(tab.OnEmePlaybackFailure(0, cfg)) &&
            IsNone(tab.OnEmePlaybackFailure(doc_a + 1, cfg)) &&
            tab.state() == DrmTabState::kChromium && tab.generation() == gen,
        "Film A's parked document cannot activate film B");
  check(IsNone(Go(tab, kFilmB, cfg)) &&
            IsNone(tab.OnEmePlaybackFailure(doc_a, cfg)),
        "...nor once Chromium has committed film B");
  const DrmTabAction b = tab.OnEmePlaybackFailure(tab.navigation_serial(), cfg);
  check(b.kind == DrmTabActionKind::kActivateContainer &&
            b.target_url == kFilmB && b.scope == Film("FILM_B"),
        "Film B's own document can");

  // The same gap after denylist withdrawal, and with a prompt instead of
  // auto-switch.
  DrmRoutingConfig ask = Enabled();
  DrmTabStateMachine killed = InNetflixContainer(ask);
  const uint64_t parked = killed.navigation_serial();
  killed.OnPolicyConfigChanged(DenyAllKnown());
  ask.auto_switch_dedicated_domains = false;
  check(IsNone(killed.OnEmePlaybackFailure(parked, ask)) &&
            killed.state() == DrmTabState::kChromium,
        "After denylist withdrawal the parked document cannot raise a prompt");
  Go(killed, kNetflixWatch, ask);
  check(killed.OnEmePlaybackFailure(killed.navigation_serial(), ask).kind ==
            DrmTabActionKind::kShowPrompt,
        "...the reloaded page can");
}

// The denylist is asked about the address the tab is going to, not the film:
// the same film under a denied host is not the container's.
void TestSameFilmOnADeniedHost() {
  DrmRoutingConfig cfg = Enabled();
  cfg.user_denylist = {"youtu.be"};
  const DrmUrl short_link = Url("youtu.be", "/FILM_A");
  check(ComputeProtectedMediaScope(short_link) ==
                ComputeProtectedMediaScope(kFilmA) &&
            ClassifyDrmDomain(short_link, cfg) == DrmDomainClass::kNone,
        "setup: one film, two hosts, one of them denied");

  DrmTabStateMachine tab(DrmPlatform::kMacOS, true);
  Go(tab, kFilmA, cfg);
  DrmTabAction prompt = tab.OnEmePlaybackFailure(tab.navigation_serial(), cfg);
  const DrmTabAction in = tab.OnPromptDecision(DrmPromptChoice::kThisFilmOnly,
                                               prompt.prompt_id, cfg);
  check(tab.OnContainerActivated(in.generation) &&
            tab.StaysInContainer(kFilmASeek, cfg) &&
            !tab.StaysInContainer(short_link, cfg),
        "In the container: the denied host is not kept");
  const DrmTabAction out =
      tab.OnContainerNavigationCommitted(in.generation, short_link, cfg);
  check(out.kind == DrmTabActionKind::kLeaveContainer && out.load_in_chromium &&
            IsNone(Go(tab, short_link, cfg)) &&
            IsNone(tab.OnEmePlaybackFailure(tab.navigation_serial(), cfg)) &&
            IsNone(tab.OnUserRequestContainer(cfg)) &&
            tab.state() == DrmTabState::kChromium,
        "...navigating there leaves, and nothing activates on it, asked or not");

  DrmTabStateMachine prompting(DrmPlatform::kMacOS, true);
  Go(prompting, kFilmA, cfg);
  prompt = prompting.OnEmePlaybackFailure(prompting.navigation_serial(), cfg);
  check(Go(prompting, short_link, cfg).kind ==
                DrmTabActionKind::kHidePrompt &&
            IsNone(prompting.OnPromptDecision(DrmPromptChoice::kThisFilmOnly,
                                              prompt.prompt_id, cfg)) &&
            prompting.state() == DrmTabState::kChromium,
        "At a prompt: going to the denied host takes it down, and its late "
        "answer activates nothing");

  // Denied while the prompt is up.
  DrmTabStateMachine late(DrmPlatform::kMacOS, true);
  DrmRoutingConfig open = Enabled();
  Go(late, kFilmA, open);
  prompt = late.OnEmePlaybackFailure(late.navigation_serial(), open);
  open.user_denylist = {"youtube.com"};
  check(late.OnPromptDecision(DrmPromptChoice::kThisFilmOnly, prompt.prompt_id,
                              open)
                    .kind == DrmTabActionKind::kHidePrompt &&
            late.state() == DrmTabState::kChromium && late.generation() == 0,
        "An answer given under settings that deny the host activates nothing");
}

// A closed tab is final, whatever is still reported to its state machine.
void TestNothingAfterClose() {
  DrmRoutingConfig cfg = Enabled();
  cfg.auto_switch_on_demand_eme = true;
  for (const bool in_container : {false, true}) {
    DrmTabStateMachine tab(DrmPlatform::kMacOS, true);
    Go(tab, kFilmA, cfg);
    const uint64_t doc = tab.navigation_serial();
    if (in_container) {
      tab.OnContainerActivated(tab.OnEmePlaybackFailure(doc, cfg).generation);
    }
    tab.OnTabClosed();
    const uint64_t gen = tab.generation();
    check(IsNone(tab.OnEmePlaybackFailure(doc, cfg)) &&
              IsNone(Go(tab, kNetflix, cfg)) &&
              IsNone(tab.OnEmePlaybackFailure(tab.navigation_serial(), cfg)) &&
              IsNone(tab.OnUserRequestContainer(cfg)) &&
              IsNone(tab.OnPolicyConfigChanged(cfg)) &&
              IsNone(tab.OnTabClosed()) && !tab.StaysInContainer(kNetflix, cfg) &&
              tab.state() == DrmTabState::kChromium && tab.generation() == gen,
          "After close: no failure, page, request, or setting activates");
  }
}

// A page that routes by itself takes the tab from whatever it had.
void TestRoutedSiteReplacesAFilmContainer() {
  DrmRoutingConfig cfg = Enabled();
  cfg.auto_switch_on_demand_eme = true;
  for (const bool activated : {false, true}) {
    DrmTabStateMachine tab(DrmPlatform::kMacOS, true);
    Go(tab, kFilmA, cfg);
    const DrmTabAction film =
        tab.OnEmePlaybackFailure(tab.navigation_serial(), cfg);
    if (activated) {
      tab.OnContainerActivated(film.generation);
    }
    const DrmTabAction site = Go(tab, kNetflix, cfg);
    check(site.kind == DrmTabActionKind::kActivateContainer &&
              site.scope == WholeSite("netflix.com") && site.target_url == kNetflix &&
              site.generation != film.generation &&
              !tab.OnContainerActivated(film.generation) &&
              tab.OnContainerActivated(site.generation) &&
              tab.active_scope() == site.scope,
          "Chromium going from a film's container to a dedicated site starts "
          "that site's container");
  }
}

// A page of an on-demand site that is no film routes nowhere: it is not "the
// whole site" of anything. Every dedicated site, both platforms.
void TestPageWithoutAFilmIsNoRoute() {
  DrmRoutingConfig cfg = Enabled();
  cfg.auto_switch_on_demand_eme = true;
  const DrmUrl no_film[] = {
      kYouTubeHome, Url("www.youtube.com", "/results", "search_query=x"),
      Url("youtu.be")};
  for (const DrmPlatform platform : {DrmPlatform::kMacOS, DrmPlatform::kWindows}) {
    for (const std::string_view domain : kDefaultDedicatedStreamingDomains) {
      for (const DrmUrl& page : no_film) {
        check(!RouteDrmUrl(page, cfg), "setup: the page routes nowhere");
        DrmTabStateMachine activating(platform, true);
        const DrmTabAction first = Go(activating, Url(domain), cfg);
        DrmTabStateMachine active = activating;
        DrmTabStateMachine typed = activating;
        const DrmTabAction a = Go(activating, page, cfg);
        check(first.scope == WholeSite(domain) &&
                  a.kind == DrmTabActionKind::kLeaveContainer &&
                  !a.load_in_chromium &&
                  activating.state() == DrmTabState::kChromium,
              "While activating: Chromium going to a page without a film "
              "cancels, and starts nothing");
        active.OnContainerActivated(first.generation);
        typed.OnContainerActivated(first.generation);
        const DrmTabAction b =
            active.OnContainerNavigationCommitted(first.generation, page, cfg);
        check(!typed.StaysInContainer(page, cfg) &&
                  b.kind == DrmTabActionKind::kLeaveContainer &&
                  b.load_in_chromium && b.target_url == page &&
                  IsNone(Go(active, page, cfg)) &&
                  IsNone(active.OnEmePlaybackFailure(active.navigation_serial(),
                                                     cfg)) &&
                  IsNone(active.OnUserRequestContainer(cfg)) &&
                  active.state() == DrmTabState::kChromium,
              "In the container: navigating to such a page leaves, and "
              "nothing there activates, asked or not");
        const DrmTabAction c = Go(typed, page, cfg);
        check(c.kind == DrmTabActionKind::kLeaveContainer &&
                  !c.load_in_chromium && typed.state() == DrmTabState::kChromium,
              "In the container: the browser going there leaves too");
      }
    }
  }
}

// A container is for one list entry. Another dedicated site is another
// container, made (or not) by that site's own settings.
void TestEveryDedicatedSiteHasItsOwnContainer() {
  DrmRoutingConfig cfg = Enabled();
  DrmRoutingConfig manual = cfg;
  manual.auto_switch_dedicated_domains = false;
  for (const DrmPlatform platform : {DrmPlatform::kMacOS, DrmPlatform::kWindows}) {
    for (const std::string_view from : kDefaultDedicatedStreamingDomains) {
      DrmTabStateMachine in(platform, true);
      const DrmTabAction first = Go(in, Url(from), cfg);
      in.OnContainerActivated(first.generation);
      for (const std::string_view to : kDefaultDedicatedStreamingDomains) {
        const DrmUrl next = Url(to, "/browse");
        if (from == to) {
          check(in.StaysInContainer(next, cfg) &&
                    in.StaysInContainer(Url("www." + std::string(to)), manual),
                "The same site stays, on any host, auto-switch on or off");
          continue;
        }
        check(!in.StaysInContainer(next, cfg) &&
                  !in.StaysInContainer(next, manual),
              "Another dedicated site is not the container's");
        for (const bool automatic : {true, false}) {
          const DrmRoutingConfig& c = automatic ? cfg : manual;
          DrmTabStateMachine tab = in;
          const DrmTabAction out =
              tab.OnContainerNavigationCommitted(first.generation, next, c);
          check(out.kind == DrmTabActionKind::kLeaveContainer &&
                    out.load_in_chromium && out.target_url == next &&
                    tab.state() == DrmTabState::kChromium,
                "The container going to another dedicated site hands the tab "
                "to Chromium");
          const DrmTabAction there = Go(tab, next, c);
          check(automatic
                    ? there.kind == DrmTabActionKind::kActivateContainer &&
                          there.scope == WholeSite(to) &&
                          there.generation != first.generation
                    : IsNone(there) && tab.state() == DrmTabState::kChromium,
                "...and that site gets its own container only if it routes "
                "by itself");
        }
      }
    }
  }
}

// Being taken off is by what the container was for, not by the host that
// happened to be in the address bar.
void TestTakenOffCoversEveryAddressOfTheSiteOrFilm() {
  DrmRoutingConfig cfg = Enabled();
  cfg.auto_switch_on_demand_eme = true;
  for (const std::string_view domain : kDefaultDedicatedStreamingDomains) {
    for (const bool from_apex : {true, false}) {
      const DrmUrl apex = Url(domain);
      const DrmUrl www = Url("www." + std::string(domain));
      DrmTabStateMachine tab(DrmPlatform::kMacOS, true);
      tab.OnContainerActivated(Go(tab, from_apex ? apex : www, cfg).generation);
      tab.OnUserSwitchToChromium();
      const DrmUrl& other = from_apex ? www : apex;
      check(IsNone(Go(tab, other, cfg)) &&
                IsNone(tab.OnEmePlaybackFailure(tab.navigation_serial(), cfg)) &&
                tab.state() == DrmTabState::kChromium,
            "Taken off a site on one host, its other hosts do not activate");
      check(Go(tab, Url(domain == "max.com" ? "netflix.com" : "max.com"), cfg)
                    .kind == DrmTabActionKind::kActivateContainer,
            "...another site still does");
      Go(tab, other, cfg);
      const DrmTabAction asked = tab.OnUserRequestContainer(cfg);
      tab.OnContainerActivated(asked.generation);
      tab.OnContainerNavigationCommitted(asked.generation, kElsewhere, cfg);
      Go(tab, kElsewhere, cfg);
      check(asked.scope == WholeSite(domain) &&
                Go(tab, from_apex ? apex : www, cfg).kind ==
                    DrmTabActionKind::kActivateContainer,
            "The user asking on one host puts the whole site back");
    }
  }

  const DrmUrl aliases[] = {Url("m.youtube.com", "/watch", "v=FILM_A"),
                            Url("youtu.be", "/FILM_A"),
                            Url("www.youtube.com", "/embed/FILM_A"),
                            kFilmASeek};
  for (const DrmUrl& alias : aliases) {
    DrmTabStateMachine tab(DrmPlatform::kWindows, true);
    Go(tab, kFilmA, cfg);
    const DrmTabAction in = tab.OnEmePlaybackFailure(tab.navigation_serial(), cfg);
    tab.OnContainerActivated(in.generation);
    check(in.scope == Film("FILM_A") && tab.StaysInContainer(alias, cfg),
          "Every address of the film is the film");
    tab.OnUserSwitchToChromium();
    check(IsNone(Go(tab, alias, cfg)) &&
              IsNone(tab.OnEmePlaybackFailure(tab.navigation_serial(), cfg)) &&
              tab.state() == DrmTabState::kChromium,
          "Taken off a film, no address of it activates or prompts");
    DrmTabStateMachine other = tab;
    Go(other, kFilmB, cfg);
    check(other.OnEmePlaybackFailure(other.navigation_serial(), cfg).scope ==
              Film("FILM_B"),
          "...another film still does");
    const DrmTabAction asked = tab.OnUserRequestContainer(cfg);
    check(asked.kind == DrmTabActionKind::kActivateContainer &&
              asked.scope == Film("FILM_A") && asked.target_url == alias,
          "The user asking at any address puts the film back");
  }
}

DrmTabAction PageGo(DrmTabStateMachine& tab,
                    const DrmUrl& url,
                    const DrmRoutingConfig& config) {
  return tab.OnChromiumNavigationCommitted(url, DrmNavigationSource::kPage,
                                           config);
}

// The load the tab asked for on leaving a container commits at `url`.
DrmTabAction LoadGo(DrmTabStateMachine& tab,
                    const DrmUrl& url,
                    const DrmRoutingConfig& config) {
  return tab.OnChromiumNavigationCommitted(
      url, DrmNavigationSource::kLeavingLoad, config);
}

// How Chromium comes back to where the container was, with nobody asking,
// after it loaded the address the container left for.
enum class SentBack {
  kAtOnce,        // The load is redirected: what it commits is back there.
  kByThePage,     // The address loads, and its page goes back by a script.
  kOldPageFirst,  // As kAtOnce, after Chromium's old page committed its own.
  kNotYet,        // Chromium has only loaded the address.
};
const SentBack kEveryWayBack[] = {SentBack::kAtOnce, SentBack::kByThePage,
                                  SentBack::kOldPageFirst};

// The container's own page takes the tab out of what the container is for,
// to `to`, and Chromium is sent back to `home`. Returns what the leaving
// was; `back`, what coming back did.
DrmTabAction LeaveByItself(DrmTabStateMachine& tab,
                           const DrmUrl& home,
                           const DrmRoutingConfig& cfg,
                           SentBack how = SentBack::kAtOnce,
                           DrmTabAction* back = nullptr,
                           const DrmUrl& to = kElsewhere) {
  const DrmTabAction left =
      tab.OnContainerNavigationCommitted(tab.generation(), to, cfg);
  DrmTabAction came;
  switch (how) {
    case SentBack::kOldPageFirst:
      PageGo(tab, Url("old.example"), cfg);
      [[fallthrough]];
    case SentBack::kAtOnce:
      came = LoadGo(tab, home, cfg);
      break;
    case SentBack::kByThePage:
      LoadGo(tab, to, cfg);
      came = PageGo(tab, home, cfg);
      break;
    case SentBack::kNotYet:
      came = LoadGo(tab, to, cfg);
      break;
  }
  if (back) {
    *back = came;
  }
  return left;
}

// As above for a whole site, whose container is started by coming back.
// `with_page`: the new container gets as far as having a page.
DrmTabAction LeaveSiteByItself(DrmTabStateMachine& tab,
                               const DrmUrl& home,
                               const DrmRoutingConfig& cfg,
                               SentBack how = SentBack::kAtOnce,
                               bool with_page = true) {
  DrmTabAction back;
  const DrmTabAction left = LeaveByItself(tab, home, cfg, how, &back);
  if (with_page && back.kind == DrmTabActionKind::kActivateContainer) {
    tab.OnContainerActivated(back.generation);
  }
  return left;
}

// A film's container is started by the playback failure in Chromium, and
// then has a page. Returns what the failure did.
DrmTabAction FilmFails(DrmTabStateMachine& tab, const DrmRoutingConfig& cfg) {
  const DrmTabAction in = tab.OnEmePlaybackFailure(tab.navigation_serial(), cfg);
  if (in.kind == DrmTabActionKind::kActivateContainer) {
    tab.OnContainerActivated(in.generation);
  }
  return in;
}

void TestAContainerThatKeepsLeaving() {
  const DrmRoutingConfig cfg = Enabled();
  for (const SentBack how : kEveryWayBack) {
    for (const bool with_page : {true, false}) {
      DrmTabStateMachine tab = InNetflixContainer(cfg);
      for (int round = 1; round < kDrmContainerLeftByItselfLimit; ++round) {
        // A container moving inside its site is not leaving it.
        tab.OnContainerNavigationCommitted(tab.generation(), kNetflixWatch,
                                           cfg);
        const DrmTabAction left =
            LeaveSiteByItself(tab, kNetflix, cfg, how, with_page);
        check(left.kind == DrmTabActionKind::kLeaveContainer &&
                  left.fallback_reason == DrmFallbackReason::kNavigatedAway &&
                  left.load_in_chromium &&
                  tab.state() != DrmTabState::kChromium,
              "A container that left its site by itself is given the tab "
              "again when Chromium is sent back to the site");
      }
      const DrmTabAction last =
          LeaveSiteByItself(tab, kNetflix, cfg, how, with_page);
      check(last.kind == DrmTabActionKind::kLeaveContainer &&
                last.fallback_reason ==
                    DrmFallbackReason::kContainerKeptLeaving &&
                last.load_in_chromium && last.target_url == kElsewhere &&
                tab.state() == DrmTabState::kChromium &&
                tab.last_fallback_reason() ==
                    DrmFallbackReason::kContainerKeptLeaving,
            "The time that reaches the limit still loads the address in "
            "Chromium, and the site is not given the tab again: however "
            "Chromium was sent back, and also when the site sent each "
            "container away before it had a page");
      check(IsNone(PageGo(tab, kNetflixWatch, cfg)) &&
                IsNone(PageGo(tab, Url("help.netflix.com"), cfg)) &&
                IsNone(Go(tab, kNetflix, cfg)) &&
                tab.state() == DrmTabState::kChromium,
            "...at any address of it, whoever navigates there");
    }
  }

  {
    // The user asks for the container on the site the tab was taken off,
    // with no navigation by the browser in between.
    DrmTabStateMachine tab = InNetflixContainer(cfg);
    for (int round = 0; round < kDrmContainerLeftByItselfLimit; ++round) {
      LeaveSiteByItself(tab, kNetflix, cfg, SentBack::kByThePage);
    }
    check(tab.state() == DrmTabState::kChromium, "setup: taken off");
    const DrmTabAction asked = tab.OnUserRequestContainer(cfg);
    check(asked.kind == DrmTabActionKind::kActivateContainer &&
              asked.scope == WholeSite("netflix.com") &&
              tab.OnContainerActivated(asked.generation),
          "The user asking for the container brings the site back");
    for (int round = 1; round < kDrmContainerLeftByItselfLimit; ++round) {
      check(LeaveSiteByItself(tab, kNetflix, cfg, SentBack::kByThePage)
                        .fallback_reason == DrmFallbackReason::kNavigatedAway &&
                tab.state() == DrmTabState::kSystemContainer,
            "...and starts its count again");
    }
    check(LeaveSiteByItself(tab, kNetflix, cfg, SentBack::kByThePage)
                  .fallback_reason == DrmFallbackReason::kContainerKeptLeaving,
          "...up to the same limit");
  }

  // The user comes back by navigating: a link out of the site that the
  // container followed, read in Chromium, and then the site again.
  DrmTabStateMachine user = InNetflixContainer(cfg);
  for (int round = 0; round < 2 * kDrmContainerLeftByItselfLimit; ++round) {
    const DrmTabAction left =
        LeaveSiteByItself(user, kNetflix, cfg, SentBack::kNotYet);
    const DrmTabAction back = Go(user, kNetflix, cfg);
    check(left.fallback_reason == DrmFallbackReason::kNavigatedAway &&
              back.kind == DrmTabActionKind::kActivateContainer &&
              user.OnContainerActivated(back.generation),
          "A tab the browser navigated back to the site is given the "
          "container every time: only coming back with nobody asking is "
          "counted");
  }
  for (int round = 0; round < 2 * kDrmContainerLeftByItselfLimit; ++round) {
    check(user.OnContainerNavigationCommitted(user.generation(), kNetflixWatch,
                                              cfg)
                  .kind == DrmTabActionKind::kNone &&
              Go(user, kElsewhere, cfg).kind ==
                  DrmTabActionKind::kLeaveContainer,
          "setup: the browser takes the tab out of the container");
    const DrmTabAction back = Go(user, kNetflix, cfg);
    check(back.kind == DrmTabActionKind::kActivateContainer &&
              user.OnContainerActivated(back.generation),
          "The browser navigating the tab away, and a container moving "
          "inside its site, are never counted");
  }
  {
    // The browser's navigation starts the count again in the middle of a
    // run, and only the browser's.
    DrmTabStateMachine tab = InNetflixContainer(cfg);
    for (int round = 1; round < kDrmContainerLeftByItselfLimit; ++round) {
      LeaveSiteByItself(tab, kNetflix, cfg, SentBack::kByThePage);
    }
    Go(tab, kNetflixWatch, cfg);
    for (int round = 1; round < kDrmContainerLeftByItselfLimit; ++round) {
      check(LeaveSiteByItself(tab, kNetflix, cfg, SentBack::kByThePage)
                        .fallback_reason == DrmFallbackReason::kNavigatedAway &&
                tab.state() == DrmTabState::kSystemContainer,
            "The browser navigating the tab, inside the container's site "
            "too, starts the count again");
    }
    check(LeaveSiteByItself(tab, kNetflix, cfg, SentBack::kByThePage)
                  .fallback_reason == DrmFallbackReason::kContainerKeptLeaving,
          "...from the start");
  }

  {
    // The load asked for on leaving never commits: the user navigated first,
    // or Chromium was already navigating and it was never sent.
    DrmTabStateMachine tab = InNetflixContainer(cfg);
    for (int round = 2; round < kDrmContainerLeftByItselfLimit; ++round) {
      LeaveSiteByItself(tab, kNetflix, cfg, SentBack::kByThePage);
    }
    tab.OnContainerNavigationCommitted(tab.generation(), kElsewhere, cfg);
    const DrmTabAction back = Go(tab, kNetflix, cfg);
    check(back.kind == DrmTabActionKind::kActivateContainer &&
              tab.OnContainerActivated(back.generation),
          "setup: the user is back on the site");
    for (int round = 1; round < kDrmContainerLeftByItselfLimit; ++round) {
      check(LeaveSiteByItself(tab, kNetflix, cfg, SentBack::kByThePage)
                        .fallback_reason == DrmFallbackReason::kNavigatedAway &&
                tab.state() == DrmTabState::kSystemContainer,
            "The browser's navigation starts the count again also when the "
            "load the tab asked for on leaving never committed");
    }
  }
  {
    // A container that had no page yet goes when Chromium's page leaves the
    // site by itself: no load is asked, so the browser's next navigation is
    // the user's.
    DrmTabStateMachine tab = InNetflixContainer(cfg);
    for (int round = 1; round < kDrmContainerLeftByItselfLimit; ++round) {
      LeaveSiteByItself(tab, kNetflix, cfg, SentBack::kByThePage,
                        /*with_page=*/false);
    }
    check(PageGo(tab, kElsewhere, cfg).kind ==
                  DrmTabActionKind::kLeaveContainer &&
              Go(tab, kNetflix, cfg).kind ==
                  DrmTabActionKind::kActivateContainer &&
              LeaveSiteByItself(tab, kNetflix, cfg).fallback_reason ==
                  DrmFallbackReason::kNavigatedAway,
          "Only a load asked for on leaving is not the user's navigation");
  }
  {
    // Accepting the prompt for a film starts that film's count, not the
    // site's the tab came from.
    DrmTabStateMachine tab = InNetflixContainer(cfg);
    for (int round = 2; round < kDrmContainerLeftByItselfLimit; ++round) {
      LeaveSiteByItself(tab, kNetflix, cfg, SentBack::kByThePage);
    }
    LeaveByItself(tab, kFilmA, cfg, SentBack::kNotYet, nullptr, kFilmA);
    const DrmTabAction prompt =
        tab.OnEmePlaybackFailure(tab.navigation_serial(), cfg);
    const DrmTabAction in = tab.OnPromptDecision(
        DrmPromptChoice::kThisFilmOnly, prompt.prompt_id, cfg);
    check(in.kind == DrmTabActionKind::kActivateContainer &&
              tab.OnContainerActivated(in.generation),
          "setup: the film's container");
    DrmTabAction netflix;
    LeaveByItself(tab, kNetflix, cfg, SentBack::kNotYet, &netflix, kNetflix);
    check(netflix.kind == DrmTabActionKind::kActivateContainer &&
              tab.OnContainerActivated(netflix.generation) &&
              LeaveSiteByItself(tab, kNetflix, cfg).fallback_reason ==
                  DrmFallbackReason::kContainerKeptLeaving,
          "Accepting the prompt starts the count of what was asked about, "
          "and no other");
  }

  // Films. With "always switch", each film by itself: two films whose
  // containers send the tab to each other, and nobody asks.
  DrmRoutingConfig films = Enabled();
  films.auto_switch_on_demand_eme = true;
  {
    DrmTabStateMachine tab(DrmPlatform::kMacOS, true);
    Go(tab, kFilmA, films);
    check(FilmFails(tab, films).scope == Film("FILM_A"), "setup: film A");
    bool counted_apart = true;
    for (int round = 1; round < kDrmContainerLeftByItselfLimit; ++round) {
      // A's container goes to B, B's goes back to A.
      const DrmTabAction a =
          LeaveByItself(tab, kFilmB, films, SentBack::kNotYet, nullptr, kFilmB);
      const DrmTabAction in_b = FilmFails(tab, films);
      const DrmTabAction b =
          LeaveByItself(tab, kFilmA, films, SentBack::kNotYet, nullptr, kFilmA);
      const DrmTabAction in_a = FilmFails(tab, films);
      counted_apart = counted_apart &&
                      a.fallback_reason == DrmFallbackReason::kNavigatedAway &&
                      b.fallback_reason == DrmFallbackReason::kNavigatedAway &&
                      in_b.scope == Film("FILM_B") &&
                      in_a.scope == Film("FILM_A");
    }
    check(counted_apart, "One film's count is not another's");
    // A reaches its limit; the page it was sent to goes back to it.
    DrmTabAction back;
    const DrmTabAction a_last =
        LeaveByItself(tab, kFilmA, films, SentBack::kByThePage, &back);
    check(a_last.fallback_reason == DrmFallbackReason::kContainerKeptLeaving &&
              IsNone(back) && IsNone(FilmFails(tab, films)),
          "A film that keeps leaving its container stops being switched by "
          "itself");
    const DrmTabAction asked = tab.OnUserRequestContainer(films);
    check(asked.kind == DrmTabActionKind::kActivateContainer &&
              tab.OnContainerActivated(asked.generation),
          "setup: the user asks for film A's container");
    const DrmTabAction a_again =
        LeaveByItself(tab, kFilmB, films, SentBack::kNotYet, nullptr, kFilmB);
    const DrmTabAction in_b = FilmFails(tab, films);
    const DrmTabAction b_last =
        LeaveByItself(tab, kFilmB, films, SentBack::kNotYet);
    check(a_again.fallback_reason == DrmFallbackReason::kNavigatedAway &&
              in_b.scope == Film("FILM_B") &&
              b_last.fallback_reason ==
                  DrmFallbackReason::kContainerKeptLeaving,
          "The user asking for one film's container starts that film's "
          "count again and no other's");
  }
  {
    // The prompt: the user says yes each time the film comes back.
    const DrmRoutingConfig asks = Enabled();
    DrmTabStateMachine tab(DrmPlatform::kMacOS, true);
    Go(tab, kFilmA, asks);
    int asked = 0;
    for (int round = 0; round < 2 * kDrmContainerLeftByItselfLimit; ++round) {
      const DrmTabAction prompt =
          tab.OnEmePlaybackFailure(tab.navigation_serial(), asks);
      if (prompt.kind != DrmTabActionKind::kShowPrompt) {
        break;
      }
      ++asked;
      const DrmTabAction in = tab.OnPromptDecision(
          DrmPromptChoice::kThisFilmOnly, prompt.prompt_id, asks);
      tab.OnContainerActivated(in.generation);
      LeaveByItself(tab, kFilmA, asks, SentBack::kByThePage);
    }
    check(asked == 2 * kDrmContainerLeftByItselfLimit,
          "Accepting the prompt is the user asking: a film the user says "
          "yes to each time is asked about each time");
  }
}

// What the parked page under a visible container commits by itself is not the
// tab moving; the browser navigating the tab is.
void TestParkedPageCannotTakeTheContainer() {
  DrmRoutingConfig cfg = Enabled();
  for (const DrmUrl& to : {kDisney, kElsewhere, kNetflixWatch, kYouTubeHome}) {
    DrmTabStateMachine tab = InNetflixContainer(cfg);
    const uint64_t gen = tab.generation();
    check(IsNone(tab.OnChromiumNavigationCommitted(
              to, DrmNavigationSource::kPage, cfg)) &&
              tab.state() == DrmTabState::kSystemContainer &&
              tab.generation() == gen && tab.current_url() == kNetflix &&
              tab.active_scope() == WholeSite("netflix.com"),
          "The parked page going anywhere by itself leaves the container be");
  }
  DrmTabStateMachine tab = InNetflixContainer(cfg);
  const uint64_t gen = tab.generation();
  const DrmTabAction typed = Go(tab, kDisney, cfg);
  check(typed.kind == DrmTabActionKind::kActivateContainer &&
            typed.scope == WholeSite("disneyplus.com") &&
            typed.generation != gen && !tab.OnContainerActivated(gen) &&
            tab.OnContainerActivated(typed.generation),
        "The browser taking the tab to another dedicated site replaces the "
        "container with that site's");

  // Before the container has a page, Chromium's is still the one on screen:
  // wherever it goes, the tab goes.
  DrmTabStateMachine early(DrmPlatform::kMacOS, true);
  Go(early, kNetflix, cfg);
  check(early
                .OnChromiumNavigationCommitted(kElsewhere,
                                               DrmNavigationSource::kPage, cfg)
                .kind == DrmTabActionKind::kLeaveContainer &&
            early.current_url() == kElsewhere,
        "While activating, the page on screen moving cancels the activation");
}

// A prompt belongs to the host it was asked on. Its answer must neither name
// another host for the denylist nor approve another page.
void TestPromptDoesNotFollowTheTabToAnotherHost() {
  const DrmRoutingConfig cfg = Enabled();
  const DrmUrl film[] = {kFilmA, Url("m.youtube.com", "/watch", "v=FILM_A"),
                         Url("youtu.be", "/FILM_A")};
  for (const DrmUrl& from : film) {
    for (const DrmUrl& to : film) {
      if (from.host == to.host) {
        continue;
      }
      for (const DrmPromptChoice choice :
           {DrmPromptChoice::kNeverForDomain, DrmPromptChoice::kThisFilmOnly}) {
        DrmTabStateMachine tab(DrmPlatform::kMacOS, true);
        Go(tab, from, cfg);
        const DrmTabAction prompt =
            tab.OnEmePlaybackFailure(tab.navigation_serial(), cfg);
        check(prompt.kind == DrmTabActionKind::kShowPrompt &&
                  Go(tab, to, cfg).kind == DrmTabActionKind::kHidePrompt,
              "The same film on another host takes the prompt down");
        const DrmTabAction late =
            tab.OnPromptDecision(choice, prompt.prompt_id, cfg);
        check(IsNone(late) && late.add_to_denylist_domain.empty() &&
                  tab.state() == DrmTabState::kChromium && tab.generation() == 0,
              "...and its late answer denylists and activates nothing");
        check(tab.OnEmePlaybackFailure(tab.navigation_serial(), cfg).target_url ==
                  to,
              "...while the new host can still be asked about");
      }
    }
  }

  DrmRoutingConfig manual = Enabled();
  manual.auto_switch_dedicated_domains = false;
  DrmTabStateMachine site(DrmPlatform::kWindows, true);
  Go(site, kNetflixWatch, manual);
  const DrmTabAction prompt =
      site.OnEmePlaybackFailure(site.navigation_serial(), manual);
  check(prompt.scope == WholeSite("netflix.com") &&
            IsNone(Go(site, kNetflixWatch, manual)) &&
            site.state() == DrmTabState::kPromptPending,
        "A whole-site prompt stays while the page commits the same address");
  check(Go(site, Url("www.netflix.com", "/watch/2"), manual).kind ==
                DrmTabActionKind::kHidePrompt &&
            IsNone(site.OnPromptDecision(DrmPromptChoice::kThisFilmOnly,
                                         prompt.prompt_id, manual)) &&
            site.state() == DrmTabState::kChromium && site.generation() == 0,
        "...and goes with any other address; its old answer activates nothing");

  DrmTabStateMachine seek(DrmPlatform::kMacOS, true);
  Go(seek, kFilmA, cfg);
  const DrmTabAction asked =
      seek.OnEmePlaybackFailure(seek.navigation_serial(), cfg);
  check(IsNone(Go(seek, kFilmASeek, cfg)) &&
            seek.OnPromptDecision(DrmPromptChoice::kNeverForDomain,
                                  asked.prompt_id, cfg)
                    .add_to_denylist_domain == "youtube.com",
        "Seeking in the film on the same host keeps the prompt answerable");
}

// The host contract is an interface: this only proves the header stands on
// its own and can be implemented. What a controller does with a host that
// refuses, answers late, or is destroyed inside a callback is tested with the
// controller.
class NullHost final : public DrmContainerHost {
 public:
  DrmContainerBackend backend() const override {
    return DrmContainerBackend::kChromiumNative;
  }
  bool ReportsCookies() const override { return false; }
  bool Attach(void*, const DrmContainerCreateParams&,
              DrmContainerHostDelegate*) override {
    return false;
  }
  void DetachAndDestroy() override {}
  void SetBounds(const DrmContainerBounds&) override {}
  void SetVisible(bool) override {}
  void SetMuted(bool) override {}
  void Focus() override {}
  void Navigate(std::string_view) override {}
  void GoBack() override {}
  void GoForward() override {}
  void Reload(bool) override {}
  void Stop() override {}
  void SetZoomFactor(double) override {}
  bool IsAlive() const override { return false; }
};

void TestHostContractCompiles() {
  NullHost host;
  DrmContainerCreateParams params;
  params.bounds = DrmContainerBounds{0, 0, 1280, 720, 2.0f, 12};
  check(!host.Attach(nullptr, params, nullptr) && !host.IsAlive(),
        "A host that refuses to attach is not alive");
  check(DrmContainerBounds{}.IsEmpty() && !params.bounds.IsEmpty() &&
            DrmContainerBounds{}.corner_radius_dip == 0 &&
            params.bounds != DrmContainerBounds{0, 0, 1280, 720, 2.0f, 0},
        "Bounds are empty by default, square by default, and compare the radius");
}

void TestUnlistedEmeAndWave4C() {
  const DrmRoutingConfig cfg = Enabled();
  const DrmUrl movie = Url("stream.example.com", "/movie/1");
  const DrmUrl other = Url("stream.example.com", "/other");

  // Unlisted HTTPS site stays in Chromium on commit and cannot re-enter before EME.
  DrmTabStateMachine tab(DrmPlatform::kWindows, true);
  check(tab.OnChromiumNavigationCommitted(movie, DrmNavigationSource::kBrowser, cfg)
            .kind == DrmTabActionKind::kNone,
        "Unlisted HTTPS site never auto-switches on commit");
  check(!tab.CanReenter(cfg),
        "Unlisted HTTPS site has CanReenter=false before EME failure");
  check(tab.OnUserRequestContainer(cfg).kind == DrmTabActionKind::kNone,
        "Manual request on unlisted site without EME failure is a no-op");

  // EME failure prompts on unlisted HTTPS site; dismiss records kPromptDismissed + CanReenter.
  const DrmTabAction prompt = tab.OnEmePlaybackFailure(tab.navigation_serial(), cfg);
  check(prompt.kind == DrmTabActionKind::kShowPrompt &&
            prompt.scope.kind == DrmRoute::Kind::kFilm &&
            prompt.scope.key == "stream.example.com/movie/1",
        "EME failure on unlisted HTTPS site shows a film-scoped prompt");
  check(!tab.CanReenter(cfg), "CanReenter is false while prompt is pending");
  const DrmTabAction dismissed = tab.OnPromptDecision(
      DrmPromptChoice::kDismissForSession, prompt.prompt_id, cfg);
  check(dismissed.kind == DrmTabActionKind::kHidePrompt &&
            dismissed.fallback_reason == DrmFallbackReason::kPromptDismissed &&
            tab.last_fallback_reason() == DrmFallbackReason::kPromptDismissed,
        "Dismissing prompt records kPromptDismissed");
  check(tab.CanReenter(cfg),
        "After dismissing prompt on unlisted EME film, CanReenter is true");

  // User manually enters container on unlisted film, stays on same path, leaves on other path.
  const DrmTabAction enter = tab.OnUserRequestContainer(cfg);
  check(enter.kind == DrmTabActionKind::kActivateContainer &&
            tab.OnContainerActivated(enter.generation),
        "User can manually enter container on EME-eligible unlisted page");
  check(!tab.CanReenter(cfg), "CanReenter is false while in container");
  const DrmUrl movie_seek = Url("stream.example.com", "/movie/1", "t=90");
  const DrmUrl movie_hash_seek = {"https://stream.example.com/movie/1#t=90",
                                  "https", "stream.example.com", "/movie/1", ""};
  check(tab.OnContainerNavigationCommitted(enter.generation, movie_seek, cfg)
            .kind == DrmTabActionKind::kNone,
        "Same unlisted film with ?t=90 seek query stays in container");
  check(tab.OnContainerNavigationCommitted(enter.generation, movie_hash_seek, cfg)
            .kind == DrmTabActionKind::kNone,
        "Same unlisted film with #t=90 timestamp fragment stays in container");
  check(tab.OnContainerNavigationCommitted(enter.generation, other, cfg).kind ==
            DrmTabActionKind::kLeaveContainer,
        "Navigating to another path on unlisted site leaves container");
  check(!tab.CanReenter(cfg),
        "Different path without EME failure has CanReenter=false");

  // P1-1 + P1-B: Unlisted same-path different query params are isolated in
  // accounting (zero intrusion & independent prompts), while in-film query
  // seek/tracking updates (`?id=1 -> ?id=1&t=10`) preserve pending prompts,
  // activation, active container, and CanReenter continuity.
  {
    DrmTabStateMachine qtab(DrmPlatform::kWindows, true);
    const DrmUrl play1 = Url("stream.example.com", "/play", "id=1");
    const DrmUrl play1_seek = Url("stream.example.com", "/play", "id=1&t=10");
    const DrmUrl play2 = Url("stream.example.com", "/play", "id=2");
    qtab.OnChromiumNavigationCommitted(play1, DrmNavigationSource::kBrowser, cfg);
    const DrmTabAction p1 =
        qtab.OnEmePlaybackFailure(qtab.navigation_serial(), cfg);
    check(p1.kind == DrmTabActionKind::kShowPrompt,
          "P1-1: /play?id=1 EME failure prompts");
    check(qtab.OnChromiumNavigationCommitted(play1_seek,
                                             DrmNavigationSource::kPage, cfg)
              .kind == DrmTabActionKind::kNone &&
              qtab.state() == DrmTabState::kPromptPending,
          "P1-B: replaceState ?id=1 -> ?id=1&t=10 keeps pending prompt");
    qtab.OnPromptDecision(DrmPromptChoice::kDismissForSession, p1.prompt_id, cfg);
    check(qtab.CanReenter(cfg), "P1-1: /play?id=1 can re-enter after dismiss");
    qtab.OnChromiumNavigationCommitted(play2, DrmNavigationSource::kBrowser, cfg);
    check(!qtab.CanReenter(cfg),
          "P1-1: /play?id=2 has CanReenter=false before its own EME failure");
    const DrmTabAction p2 =
        qtab.OnEmePlaybackFailure(qtab.navigation_serial(), cfg);
    check(p2.kind == DrmTabActionKind::kShowPrompt,
          "P1-1: /play?id=2 EME failure still prompts independently");
    // Navigating from pending prompt on id=2 back to id=1 hides id=2's prompt.
    check(qtab.OnChromiumNavigationCommitted(play1, DrmNavigationSource::kBrowser,
                                             cfg)
              .kind == DrmTabActionKind::kHidePrompt,
          "P1-1: navigating from pending prompt ?id=2 to ?id=1 hides prompt");
    // Activating and in-container continuity across ?id=1 -> ?id=1&t=10.
    DrmRoutingConfig auto_cfg = cfg;
    auto_cfg.auto_switch_on_demand_eme = true;
    DrmTabStateMachine ctab(DrmPlatform::kWindows, true);
    ctab.OnChromiumNavigationCommitted(play1, DrmNavigationSource::kBrowser,
                                       auto_cfg);
    const DrmTabAction act =
        ctab.OnEmePlaybackFailure(ctab.navigation_serial(), auto_cfg);
    check(act.kind == DrmTabActionKind::kActivateContainer,
          "P1-B: auto-switch activates ?id=1");
    const DrmTabAction act_seek = ctab.OnChromiumNavigationCommitted(
        play1_seek, DrmNavigationSource::kPage, auto_cfg);
    check(act_seek.kind == DrmTabActionKind::kActivateContainer &&
              ctab.state() == DrmTabState::kActivating,
          "P1-B: replaceState ?id=1&t=10 while activating stays activating");
    check(ctab.OnContainerActivated(act_seek.generation),
          "P1-B: activation succeeds after seek replaceState");
    check(ctab.OnContainerNavigationCommitted(act_seek.generation, play1,
                                              auto_cfg)
              .kind == DrmTabActionKind::kNone &&
              ctab.state() == DrmTabState::kSystemContainer,
          "P1-B: container query seek stays in container");
  }

  // N2: Forgetting "never" on a listed kOnDemand site (YouTube) with NO EME
  // failure must NOT set CanReenter (only kWholeSite dedicated domains get
  // immediate re-entry without EME failure).
  {
    DrmTabStateMachine yt_never(DrmPlatform::kWindows, true);
    DrmRoutingConfig denied_yt = cfg;
    denied_yt.user_denylist.push_back("youtube.com");
    const DrmUrl yt_v = Url("www.youtube.com", "/watch", "v=NOEME");
    yt_never.OnChromiumNavigationCommitted(yt_v, DrmNavigationSource::kBrowser,
                                           denied_yt);
    yt_never.ClearTakenOffForCurrentUrl(cfg);
    check(!yt_never.CanReenter(cfg),
          "N2: forgetting 'never' on YouTube without EME failure keeps CanReenter=false");
  }

  // H3: Stale navigation_serial EME failure must never mark current page re-enterable.
  {
    DrmTabStateMachine stale(DrmPlatform::kWindows, true);
    const DrmUrl p1 = Url("stream.example.com", "/v1");
    const DrmUrl p2 = Url("stream.example.com", "/v2");
    stale.OnChromiumNavigationCommitted(p1, DrmNavigationSource::kBrowser, cfg);
    const uint64_t old_serial = stale.navigation_serial();
    stale.OnChromiumNavigationCommitted(p2, DrmNavigationSource::kBrowser, cfg);
    check(stale.OnEmePlaybackFailure(old_serial, cfg).kind ==
              DrmTabActionKind::kNone,
          "H3: stale serial EME failure is ignored");
    check(!stale.CanReenter(cfg),
          "H3: stale serial EME failure does not set CanReenter on new page");
  }

  // P2-4: Dedicated streaming site blocked by prefs denylist becomes immediately
  // re-enterable when "never" is forgotten (no reload dead-end).
  {
    DrmTabStateMachine ded(DrmPlatform::kWindows, true);
    DrmRoutingConfig denied_nf = cfg;
    denied_nf.user_denylist.push_back("netflix.com");
    const DrmUrl nf = Url("www.netflix.com", "/watch/1");
    ded.OnChromiumNavigationCommitted(nf, DrmNavigationSource::kBrowser,
                                      denied_nf);
    check(ded.state() == DrmTabState::kChromium && !ded.CanReenter(denied_nf),
          "P2-4: denylisted Netflix stays in Chromium with CanReenter=false");
    ded.ClearTakenOffForCurrentUrl(cfg);
    check(ded.CanReenter(cfg),
          "P2-4: forgetting prefs denylist on Netflix makes CanReenter=true immediately");
    check(ded.OnUserRequestContainer(cfg).kind ==
              DrmTabActionKind::kActivateContainer,
          "P2-4: user can enter container right after forgetting Netflix never");
  }

  // kAlwaysForSite returns canonical domain and auto-switches future EME failures on that site.
  DrmTabStateMachine site_tab(DrmPlatform::kWindows, true);
  const DrmUrl yt1 = Url("www.youtube.com", "/watch", "v=ONE");
  const DrmUrl yt2 = Url("music.youtube.com", "/watch", "v=TWO");
  const DrmUrl yt_home = Url("www.youtube.com", "/");
  site_tab.OnChromiumNavigationCommitted(yt1, DrmNavigationSource::kBrowser, cfg);
  const DrmTabAction p_yt =
      site_tab.OnEmePlaybackFailure(site_tab.navigation_serial(), cfg);
  const DrmTabAction always_site = site_tab.OnPromptDecision(
      DrmPromptChoice::kAlwaysForSite, p_yt.prompt_id, cfg);
  check(always_site.kind == DrmTabActionKind::kActivateContainer &&
            always_site.add_to_on_demand_allowlist_domain == "youtube.com" &&
            !always_site.persist_auto_switch_eme,
        "kAlwaysForSite activates and records canonical youtube.com");
  DrmRoutingConfig site_cfg = cfg;
  site_cfg.user_on_demand_allowlist.push_back("youtube.com");
  site_tab.OnChromiumNavigationCommitted(yt_home, DrmNavigationSource::kBrowser,
                                         site_cfg);
  check(site_tab.state() == DrmTabState::kChromium,
        "user_on_demand_allowlist never auto-switches YouTube home page");
  site_tab.OnChromiumNavigationCommitted(yt2, DrmNavigationSource::kBrowser,
                                         site_cfg);
  check(site_tab.OnEmePlaybackFailure(site_tab.navigation_serial(), site_cfg)
            .kind == DrmTabActionKind::kActivateContainer,
        "user_on_demand_allowlist auto-switches on EME failure across subdomains");

  // kNeverForDomain on unlisted site records exact host; ClearTakenOffForCurrentUrl restores re-entry.
  DrmTabStateMachine deny_tab(DrmPlatform::kWindows, true);
  deny_tab.OnChromiumNavigationCommitted(movie, DrmNavigationSource::kBrowser, cfg);
  const DrmTabAction p_unlisted =
      deny_tab.OnEmePlaybackFailure(deny_tab.navigation_serial(), cfg);
  const DrmTabAction never = deny_tab.OnPromptDecision(
      DrmPromptChoice::kNeverForDomain, p_unlisted.prompt_id, cfg);
  check(never.add_to_denylist_domain == "stream.example.com" &&
            never.fallback_reason == DrmFallbackReason::kPromptDismissed,
        "kNeverForDomain on unlisted site records exact host and kPromptDismissed");
  DrmRoutingConfig denied_cfg = cfg;
  denied_cfg.user_denylist.push_back("stream.example.com");
  check(!deny_tab.CanReenter(denied_cfg),
        "Denylisted site cannot re-enter while denylisted");
  deny_tab.ClearTakenOffForCurrentUrl(cfg);
  check(deny_tab.OnEmePlaybackFailure(deny_tab.navigation_serial(), cfg).kind ==
            DrmTabActionKind::kShowPrompt,
        "ClearTakenOffForCurrentUrl restores prompting after forgetting never");
}

}  // namespace

int main() {
  TestDefaultConfigZeroIntrusion();
  TestDedicatedSiteRoutes();
  TestNavigationInsideAndOutOfContainer();
  TestNavigationWhileActivating();
  TestLeavingStaysLeft();
  TestDenylistAndRuntimeLoss();
  TestOnDemandPrompts();
  TestL3AudioSites();
  TestTabClose();
  TestNothingBringsATabBackButTheUser();
  TestStaleDocumentCannotActivate();
  TestSameFilmOnADeniedHost();
  TestNothingAfterClose();
  TestRoutedSiteReplacesAFilmContainer();
  TestPageWithoutAFilmIsNoRoute();
  TestEveryDedicatedSiteHasItsOwnContainer();
  TestTakenOffCoversEveryAddressOfTheSiteOrFilm();
  TestAContainerThatKeepsLeaving();
  TestParkedPageCannotTakeTheContainer();
  TestPromptDoesNotFollowTheTabToAnotherHost();
  TestHostContractCompiles();
  TestUnlistedEmeAndWave4C();
  std::cout << "DRM_TAB_STATE_PASS checks=" << g_checks << "\n";
  return 0;
}
"""


def main() -> int:
    compiler = cxx_compiler()
    extra_flags = ["-Wunsafe-buffer-usage"] if is_clang(compiler) else []
    name = "drm_tab_state_probe" + (".exe" if platform.system() == "Windows" else "")
    with tempfile.TemporaryDirectory(prefix="zan_drm_tab_state_probe_") as tmp:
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
    assert "DRM_TAB_STATE_PASS" in out, f"unexpected output: {out!r}"
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
