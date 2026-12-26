#!/usr/bin/env python3
"""Offline C++20 test of the Mixed DRM Tab rules in zan_drm_tab_policy.h: domain
classification, per-film scopes, Profile and Incognito storage isolation, the
cookie sync filter, and browser shortcut passthrough.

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
#include "chrome/browser/ui/zan/zan_drm_tab_policy.h"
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

void TestBackends() {
  check(SelectDrmBackend(DrmPlatform::kMacOS, true) ==
            DrmContainerBackend::kWebKitFairPlay,
        "macOS uses WKWebView");
  check(SelectDrmBackend(DrmPlatform::kWindows, true) ==
            DrmContainerBackend::kWebView2,
        "Windows uses WebView2");
  check(SelectDrmBackend(DrmPlatform::kLinux, true) ==
                DrmContainerBackend::kChromiumNative &&
            SelectDrmBackend(DrmPlatform::kOther, true) ==
                DrmContainerBackend::kChromiumNative,
        "Linux and unknown platforms stay in Chromium");
  check(SelectDrmBackend(DrmPlatform::kMacOS, false) ==
                DrmContainerBackend::kChromiumNative &&
            SelectDrmBackend(DrmPlatform::kWindows, false) ==
                DrmContainerBackend::kChromiumNative,
        "No system engine: stay in Chromium");
}

void TestDomainMatching() {
  check(DrmHostMatchesDomain("netflix.com", "netflix.com") &&
            DrmHostMatchesDomain("www.netflix.com", "netflix.com"),
        "A domain matches itself and its subdomains");
  check(!DrmHostMatchesDomain("notnetflix.com", "netflix.com"),
        "A longer label is not a subdomain");
  check(!DrmHostMatchesDomain("netflix.com.evil.example", "netflix.com"),
        "The domain as a prefix of another host does not match");
  check(!DrmHostMatchesDomain("com", "netflix.com"),
        "A host shorter than the domain does not match");
  // Entries that are not canonical never match: nothing repairs them.
  for (const char* rule : {"Netflix.com", ".netflix.com", "netflix.com.",
                           "com", "", "net flix.com", "netflix..com"}) {
    check(!IsCanonicalDrmDomain(rule) &&
              !DrmHostMatchesDomain("www.netflix.com", rule) &&
              !DrmHostMatchesDomain("netflix.com", rule),
          "A non-canonical list entry matches nothing");
  }
}

void TestClassification() {
  DrmRoutingConfig cfg = Enabled();
  for (const char* host :
       {"netflix.com", "www.netflix.com", "www.disneyplus.com",
        "www.primevideo.com", "tv.apple.com", "play.max.com",
        "play.hbomax.com", "www.hulu.com", "www.paramountplus.com",
        "www.peacocktv.com"}) {
    check(ClassifyDrmDomain(Url(host, "/watch/1"), cfg) ==
              DrmDomainClass::kDedicatedStreaming,
          "Default dedicated streaming site");
  }
  DrmUrl http = Url("www.netflix.com", "/watch/1");
  http.scheme = "http";
  check(ClassifyDrmDomain(http, cfg) == DrmDomainClass::kNone,
        "Plain http is never routed");
  check(ClassifyDrmDomain(DrmUrl{}, cfg) == DrmDomainClass::kNone,
        "An empty URL is never routed");
  for (const char* host :
       {"WWW.NETFLIX.COM", "WWW.netflix.com", "www.netflix.com.",
        ".netflix.com", "www..netflix.com", "www netflix.com"}) {
    check(ClassifyDrmDomain(Url(host), cfg) == DrmDomainClass::kNone &&
              !DrmHostMatchesDomain(host, "netflix.com"),
          "A host that is not canonical matches nothing, by suffix either");
  }
  check(ClassifyDrmDomain(Url("notnetflix.com"), cfg) == DrmDomainClass::kNone &&
            ClassifyDrmDomain(Url("netflix.com.evil.example"), cfg) ==
                DrmDomainClass::kNone &&
            ClassifyDrmDomain(Url("myyoutube.com", "/watch", "v=1"), cfg) ==
                DrmDomainClass::kNone,
        "Lookalike hosts are not routed");
  check(ClassifyDrmDomain(Url("apple.com"), cfg) == DrmDomainClass::kNone &&
            ClassifyDrmDomain(Url("music.apple.com"), cfg) ==
                DrmDomainClass::kNone,
        "tv.apple.com does not take the rest of apple.com with it");

  // YouTube is on demand only, whatever the user allowlists.
  cfg.user_allowlist = {"youtube.com", "music.youtube.com", "youtu.be",
                        "custom-cinema.example"};
  for (const char* host : {"www.youtube.com", "m.youtube.com",
                           "music.youtube.com", "tv.youtube.com", "youtu.be"}) {
    check(ClassifyDrmDomain(Url(host, "/watch", "v=abc"), cfg) ==
              DrmDomainClass::kOnDemandEmeOnly,
          "YouTube cannot be promoted to a dedicated site");
  }
  check(ClassifyDrmDomain(Url("play.custom-cinema.example"), cfg) ==
            DrmDomainClass::kDedicatedStreaming,
        "The user allowlist adds a dedicated site");

  // Audio sites Chromium already plays.
  for (const char* host : {"open.spotify.com", "listen.tidal.com"}) {
    DrmRoutingConfig audio = Enabled();
    check(ClassifyDrmDomain(Url(host, "/track/7"), audio) ==
              DrmDomainClass::kOnDemandEmeOnly,
          "L3 audio site is not dedicated by default");
    audio.user_allowlist = {host};
    check(ClassifyDrmDomain(Url(host, "/track/7"), audio) ==
              DrmDomainClass::kDedicatedStreaming,
          "L3 audio site is dedicated once the user allowlists it");
  }

  cfg.user_denylist = {"netflix.com", "youtube.com"};
  check(ClassifyDrmDomain(Url("www.netflix.com"), cfg) == DrmDomainClass::kNone &&
            ClassifyDrmDomain(Url("www.youtube.com", "/watch", "v=1"), cfg) ==
                DrmDomainClass::kNone,
        "The user denylist wins over every list");
  check(ClassifyDrmDomain(Url("www.hulu.com"), cfg) ==
            DrmDomainClass::kDedicatedStreaming,
        "The denylist covers only what it names");

  // Default config (zero flags): ordinary HTTPS sites and non-HTTPS schemes
  // are never classified; L3 audio and on-demand sites are never auto-switched
  // as dedicated streaming sites.
  const DrmRoutingConfig untouched;
  for (const char* host :
       {"example.com", "github.com", "google.com", "wikipedia.org"}) {
    check(MatchDrmRule(Url(host, "/"), untouched).cls ==
                  DrmDomainClass::kNone &&
              !RouteDrmUrl(Url(host, "/"), untouched),
          "Default config: ordinary HTTPS site is never classified or routed");
  }
  {
    DrmUrl http_netflix = Url("netflix.com", "/watch/1");
    http_netflix.scheme = "http";
    DrmUrl chrome_settings;
    chrome_settings.scheme = "chrome";
    chrome_settings.host = "settings";
    chrome_settings.spec = "chrome://settings";
    DrmUrl about_blank;
    about_blank.scheme = "about";
    about_blank.spec = "about:blank";
    for (const DrmUrl& non_https : {http_netflix, chrome_settings, about_blank}) {
      check(MatchDrmRule(non_https, untouched).cls == DrmDomainClass::kNone &&
                !RouteDrmUrl(non_https, untouched),
            "Default config: non-HTTPS URL is never classified or routed");
    }
  }
  for (const char* host : {"spotify.com", "open.spotify.com", "tidal.com"}) {
    check(ClassifyDrmDomain(Url(host, "/track/7"), untouched) ==
              DrmDomainClass::kOnDemandEmeOnly,
          "Default config: L3 audio site stays on-demand EME only");
  }
  for (const char* host : {"youtube.com", "www.youtube.com", "youtu.be"}) {
    check(ClassifyDrmDomain(Url(host, "/watch", "v=1"), untouched) ==
              DrmDomainClass::kOnDemandEmeOnly,
          "Default config: YouTube stays on-demand EME only");
  }
  check(ClassifyDrmDomain(Url("www.netflix.com", "/watch/1"), untouched) ==
            DrmDomainClass::kDedicatedStreaming,
        "Default config: dedicated streaming site is classified by default");
}

void TestMediaScopes() {
  const std::string film =
      ComputeProtectedMediaScope(Url("www.youtube.com", "/watch", "v=FILM1"));
  check(film == "youtube:video:FILM1", "A YouTube watch URL is its video");
  check(ComputeProtectedMediaScope(
            Url("www.youtube.com", "/watch", "v=FILM1&t=125s")) == film &&
            ComputeProtectedMediaScope(
                Url("www.youtube.com", "/watch", "list=PL1&v=FILM1")) == film,
        "Seeking, and other parameters, keep the same film");
  check(ComputeProtectedMediaScope(Url("youtu.be", "/FILM1")) == film &&
            ComputeProtectedMediaScope(Url("youtu.be", "/FILM1/extra")) == film,
        "The short link is the same film");
  check(ComputeProtectedMediaScope(Url("www.youtube.com", "/watch", "v=OTHER")) !=
            film,
        "Another video is another scope");
  check(ComputeProtectedMediaScope(Url("www.youtube.com", "/shorts/SH01")) ==
                "youtube:video:SH01" &&
            ComputeProtectedMediaScope(Url("www.youtube.com", "/live/LV02")) ==
                "youtube:video:LV02" &&
            ComputeProtectedMediaScope(Url("www.youtube.com", "/embed/EM03")) ==
                "youtube:video:EM03",
        "Shorts, live and embed paths carry the video");
  check(ComputeProtectedMediaScope(Url("www.youtube.com")).empty() &&
            ComputeProtectedMediaScope(Url("www.youtube.com", "/watch")).empty() &&
            ComputeProtectedMediaScope(Url("www.youtube.com", "/shorts/")).empty() &&
            ComputeProtectedMediaScope(Url("youtu.be")).empty(),
        "A YouTube page without a video has no scope");
  check(ComputeProtectedMediaScope(Url("open.spotify.com", "/track/7")) ==
            "open.spotify.com/track/7",
        "Elsewhere the scope is the page");
  DrmUrl http = Url("www.youtube.com", "/watch", "v=FILM1");
  http.scheme = "http";
  check(ComputeProtectedMediaScope(http).empty(), "Plain http has no scope");
}

void TestStorageIsolation() {
  const DrmStoragePolicy normal = ComputeDrmStoragePolicy(false, "profile-a");
  check(normal.persistent && normal.allow_cookie_sync_from_profile &&
            normal.allow_cookie_writeback_to_profile &&
            normal.profile_storage_id == "profile-a",
        "A normal Profile gets its own persistent store and cookie sync");
  for (const DrmStoragePolicy& closed :
       {ComputeDrmStoragePolicy(true, "profile-a"),
        ComputeDrmStoragePolicy(true, ""),
        ComputeDrmStoragePolicy(false, "")}) {
    check(!closed.persistent && !closed.allow_cookie_sync_from_profile &&
              !closed.allow_cookie_writeback_to_profile &&
              closed.profile_storage_id.empty(),
          "Incognito, or a Profile without an id, fails closed");
  }
}

DrmCookieRecord SessionCookie() {
  DrmCookieRecord c;
  c.name = "SecureNetflixId";
  c.value = "v";
  c.domain = "netflix.com";
  c.path = "/";
  c.secure = true;
  c.http_only = true;
  c.same_site = DrmSameSite::kNone;
  c.expires_unix_sec = 2000;
  c.host_only = false;
  return c;
}

void TestCookieSync() {
  const DrmUrl page = Url("www.netflix.com", "/watch/1");
  DrmCookieSyncContext same;
  same.source_profile_id = "profile-a";
  same.target_profile_id = "profile-a";
  same.now_unix_sec = 1000;
  const DrmCookieRecord good = SessionCookie();
  check(ShouldSyncCookieForTarget(good, page, same),
        "A site cookie crosses inside one normal Profile");

  // Isolation. Each case differs from the accepted one above in one field.
  DrmCookieSyncContext ctx = same;
  ctx.source_is_otr = true;
  {
    DrmCookieRecord c = good;
    c.partition_site = "netflix.com";
    check(ShouldSyncCookieForTarget(c, page, same) &&
              ShouldSyncCookieForTarget(c, Url("netflix.com", "/"), same),
          "A cookie in the page's own site's partition crosses");
    c.partition_cross_site_ancestor = true;
    check(!ShouldSyncCookieForTarget(c, page, same),
          "One set under a cross-site ancestor is not the page's");
    c.partition_cross_site_ancestor = false;
    c.secure = false;
    c.same_site = DrmSameSite::kLax;
    check(!ShouldSyncCookieForTarget(c, page, same),
          "A partitioned cookie that is not Secure is refused");
    c = good;
    c.partition_site = "example.com";
    check(!ShouldSyncCookieForTarget(c, page, same),
          "The site's cookie in another site's partition stays");
    c.partition_site = "www.netflix.com";
    check(!ShouldSyncCookieForTarget(c, Url("netflix.com", "/"), same),
          "A partition the page is not in is not the page's");
    c.partition_site = "https://netflix.com";
    check(!ShouldSyncCookieForTarget(c, page, same),
          "A partition that is not a canonical domain is refused");
    c = good;
    c.partition_cross_site_ancestor = true;
    check(!ShouldSyncCookieForTarget(c, page, same),
          "An ancestor with no partition is refused");
  }
  check(!ShouldSyncCookieForTarget(good, page, ctx), "Never out of Incognito");
  ctx = same;
  ctx.target_is_otr = true;
  check(!ShouldSyncCookieForTarget(good, page, ctx), "Never into Incognito");
  ctx = same;
  ctx.target_profile_id = "profile-b";
  check(!ShouldSyncCookieForTarget(good, page, ctx), "Never across Profiles");
  ctx = same;
  ctx.source_profile_id = "";
  ctx.target_profile_id = "";
  check(!ShouldSyncCookieForTarget(good, page, ctx),
        "Two Profiles that both lack an id are not the same Profile");
  ctx = same;
  ctx.source_profile_id = "";
  check(!ShouldSyncCookieForTarget(good, page, ctx), "Never from an unknown Profile");

  // Expiry.
  DrmCookieRecord c = good;
  c.expires_unix_sec = 1000;
  check(!ShouldSyncCookieForTarget(c, page, same), "An expired cookie stays");
  c.expires_unix_sec = -5;
  check(!ShouldSyncCookieForTarget(c, page, same), "A negative expiry is refused");
  c.expires_unix_sec = 0;
  check(ShouldSyncCookieForTarget(c, page, same), "A session cookie crosses");
  c = good;
  c.name.clear();
  check(!ShouldSyncCookieForTarget(c, page, same), "A nameless cookie is refused");

  // Only to https pages.
  DrmUrl http = page;
  http.scheme = "http";
  check(!ShouldSyncCookieForTarget(good, http, same), "Never to a plain http page");

  // Domain: host-only is exact, a domain cookie covers subdomains, and a
  // domain that is not canonical is refused rather than repaired.
  c = good;
  c.host_only = true;
  check(!ShouldSyncCookieForTarget(c, page, same),
        "A host-only cookie of netflix.com is not sent to www.netflix.com");
  c.domain = "www.netflix.com";
  check(ShouldSyncCookieForTarget(c, page, same),
        "A host-only cookie goes to its exact host");
  c = good;
  c.domain = "notnetflix.com";
  check(!ShouldSyncCookieForTarget(c, page, same), "Another site's cookie stays");
  c.domain = "flix.com";
  check(!ShouldSyncCookieForTarget(c, page, same),
        "A domain that is only a suffix of the label stays");
  c.domain = ".netflix.com";
  check(!ShouldSyncCookieForTarget(c, page, same),
        "A leading-dot domain is refused, not normalized");
  c.host_only = true;
  check(!ShouldSyncCookieForTarget(c, page, same),
        "A host-only cookie with a leading-dot domain is refused");
  c = good;
  c.domain = "Netflix.com";
  check(!ShouldSyncCookieForTarget(c, page, same), "An upper-case domain is refused");
  c.domain = "com";
  check(!ShouldSyncCookieForTarget(c, Url("netflix.com"), same),
        "A single-label domain cookie is refused");
  c.domain.clear();
  check(!ShouldSyncCookieForTarget(c, page, same), "An empty domain is refused");
  c.host_only = true;
  check(!ShouldSyncCookieForTarget(c, page, same),
        "An empty host-only domain is refused");

  // Path.
  c = good;
  c.path = "/watch";
  check(ShouldSyncCookieForTarget(c, page, same), "A parent path matches");
  c.path = "/wat";
  check(!ShouldSyncCookieForTarget(c, page, same),
        "A path that splits a segment does not match");
  c.path = "/account";
  check(!ShouldSyncCookieForTarget(c, page, same), "Another path does not match");
  c.path = "watch";
  check(!ShouldSyncCookieForTarget(c, page, same), "A relative path is refused");

  // Name prefixes, in any case.
  for (const char* name : {"__Secure-id", "__secure-id", "__SECURE-id"}) {
    c = good;
    c.name = name;
    check(ShouldSyncCookieForTarget(c, page, same),
          "__Secure- with the Secure attribute crosses");
    c.secure = false;
    check(!ShouldSyncCookieForTarget(c, page, same),
          "__Secure- without the Secure attribute is refused in any case");
  }
  for (const char* name : {"__Host-id", "__host-id", "__HOST-id"}) {
    c = good;
    c.name = name;
    c.host_only = true;
    c.domain = "www.netflix.com";
    check(ShouldSyncCookieForTarget(c, page, same), "A well-formed __Host- crosses");
    DrmCookieRecord bad = c;
    bad.secure = false;
    check(!ShouldSyncCookieForTarget(bad, page, same), "__Host- needs Secure");
    bad = c;
    bad.path = "/watch";
    check(!ShouldSyncCookieForTarget(bad, page, same), "__Host- needs path /");
    bad = c;
    bad.host_only = false;
    bad.domain = "netflix.com";
    check(!ShouldSyncCookieForTarget(bad, page, same),
          "__Host- with a Domain attribute is refused");
  }
  // The adapter hands over cookies its own store accepted; an insecure
  // SameSite=None one is not among them, and is refused here all the same.
  c = good;
  c.secure = false;
  check(c.same_site == DrmSameSite::kNone &&
            !ShouldSyncCookieForTarget(c, page, same),
        "SameSite=None without Secure is refused");
  c.same_site = DrmSameSite::kLax;
  check(ShouldSyncCookieForTarget(c, page, same),
        "An insecure Lax cookie of the site crosses");
  c.name = "__Secur";
  check(ShouldSyncCookieForTarget(c, page, same),
        "A name shorter than a prefix is an ordinary name");
}

void TestRoutes() {
  DrmRoutingConfig cfg = Enabled();
  cfg.user_allowlist = {"spotify.com", "example.org"};
  using Kind = DrmRoute::Kind;
  for (const char* host : {"netflix.com", "www.netflix.com", "help.netflix.com"}) {
    const DrmRoute r = RouteDrmUrl(Url(host, "/watch/1"), cfg);
    check(r && r.kind == Kind::kWholeSite && r.key == "netflix.com",
          "Every host of a dedicated site routes to its list entry");
  }
  check(RouteDrmUrl(Url("a.example.org"), cfg) ==
                DrmRoute{Kind::kWholeSite, "example.org"} &&
            RouteDrmUrl(Url("open.spotify.com", "/track/7"), cfg) ==
                DrmRoute{Kind::kWholeSite, "spotify.com"} &&
            MatchDrmRule(Url("tv.apple.com"), cfg).domain == "tv.apple.com",
        "The key is the entry that matched, the user's own included");
  check(RouteDrmUrl(Url("www.netflix.com"), cfg) !=
                RouteDrmUrl(Url("www.disneyplus.com"), cfg) &&
            RouteDrmUrl(Url("www.max.com"), cfg) !=
                RouteDrmUrl(Url("www.hbomax.com"), cfg),
        "Two dedicated sites are two routes");
  const DrmRoute film =
      RouteDrmUrl(Url("www.youtube.com", "/watch", "v=FILM1"), cfg);
  check(film.kind == Kind::kFilm && film.key == "youtube:video:FILM1" &&
            film == RouteDrmUrl(Url("m.youtube.com", "/watch", "v=FILM1&t=9"),
                                cfg) &&
            film == RouteDrmUrl(Url("youtu.be", "/FILM1"), cfg) &&
            film != RouteDrmUrl(Url("youtu.be", "/FILM2"), cfg),
        "A film is one route at every address, and another film another");
  for (const DrmUrl& page :
       {Url("www.youtube.com"), Url("www.youtube.com", "/results", "q=x"),
        Url("www.youtube.com", "/watch"), Url("youtu.be"), Url("example.com"),
        DrmUrl{}}) {
    const DrmRoute r = RouteDrmUrl(page, cfg);
    check(!r && r.kind == Kind::kReject && r == DrmRoute{},
          "A page that is no film, or of no listed site, routes nowhere");
  }
  check(film != DrmRoute{} &&
            RouteDrmUrl(Url("www.netflix.com"), cfg) != DrmRoute{} &&
            DrmRoute{Kind::kWholeSite, "x.com"} != DrmRoute{Kind::kFilm, "x.com"},
        "No route equals the rejection, and kinds do not mix");
  for (const bool parent_first : {true, false}) {
    DrmRoutingConfig nested = Enabled();
    nested.user_allowlist =
        parent_first
            ? std::vector<std::string>{"media.example", "play.media.example"}
            : std::vector<std::string>{"play.media.example", "media.example"};
    check(RouteDrmUrl(Url("play.media.example"), nested).key ==
                  "play.media.example" &&
              RouteDrmUrl(Url("a.play.media.example"), nested).key ==
                  "play.media.example" &&
              RouteDrmUrl(Url("www.media.example"), nested).key ==
                  "media.example",
          "Nested entries: the longest one decides, in either order");
  }
  cfg.user_denylist = {"youtu.be", "netflix.com"};
  check(!RouteDrmUrl(Url("youtu.be", "/FILM1"), cfg) &&
            !RouteDrmUrl(Url("www.netflix.com"), cfg) &&
            RouteDrmUrl(Url("www.youtube.com", "/watch", "v=FILM1"), cfg) == film,
        "The denylist is asked about the address, not the film");
  check(RouteDrmUrl(Url("www.netflix.com"), DrmRoutingConfig{}) ==
                DrmRoute{Kind::kWholeSite, "netflix.com"} &&
            !RouteDrmUrl(Url("example.com"), DrmRoutingConfig{}) &&
            !RouteDrmUrl(Url("github.com"), DrmRoutingConfig{}),
        "Default config routes dedicated sites and rejects ordinary sites");
}

void TestShortcuts() {
  for (DrmPlatform p : {DrmPlatform::kMacOS, DrmPlatform::kWindows}) {
    check(ClassifyDrmHostShortcut(p, 'w', true, false, false) ==
                  DrmHostShortcut::kCloseTab &&
              ClassifyDrmHostShortcut(p, 'T', true, false, false) ==
                  DrmHostShortcut::kNewTab &&
              ClassifyDrmHostShortcut(p, 'l', true, false, false) ==
                  DrmHostShortcut::kFocusLocation,
          "Close tab, new tab and focus location belong to the browser");
    check(ClassifyDrmHostShortcut(p, 'r', true, false, false) ==
                  DrmHostShortcut::kReload &&
              ClassifyDrmHostShortcut(p, 'R', true, true, false) ==
                  DrmHostShortcut::kReloadBypassCache,
          "Reload and hard reload");
    check(ClassifyDrmHostShortcut(p, '\t', true, false, false) ==
                  DrmHostShortcut::kNextTab &&
              ClassifyDrmHostShortcut(p, '\t', true, true, false) ==
                  DrmHostShortcut::kPrevTab,
          "Tab switching");
    check(ClassifyDrmHostShortcut(p, '=', true, false, false) ==
                  DrmHostShortcut::kZoomIn &&
              ClassifyDrmHostShortcut(p, '+', true, true, false) ==
                  DrmHostShortcut::kZoomIn &&
              ClassifyDrmHostShortcut(p, '-', true, false, false) ==
                  DrmHostShortcut::kZoomOut &&
              ClassifyDrmHostShortcut(p, '0', true, false, false) ==
                  DrmHostShortcut::kZoomReset,
          "Zoom");
    check(ClassifyDrmHostShortcut(p, 'w', false, false, false) ==
                  DrmHostShortcut::kNone &&
              ClassifyDrmHostShortcut(p, 'w', true, false, true) ==
                  DrmHostShortcut::kNone &&
              ClassifyDrmHostShortcut(p, 'k', true, false, false) ==
                  DrmHostShortcut::kNone &&
              ClassifyDrmHostShortcut(p, 'w', true, true, false) ==
                  DrmHostShortcut::kNone,
          "Plain keys, Alt chords and page shortcuts stay with the page");
  }
  check(ClassifyDrmHostShortcut(DrmPlatform::kLinux, 'w', true, false, false) ==
            DrmHostShortcut::kNone,
        "No container, no passthrough, on Linux");
}

void TestUnlistedEmeAndRememberedState() {
  DrmRoutingConfig cfg;
  const DrmUrl unlisted = Url("play.example.com", "/watch/42");
  const DrmUrl unlisted_www = Url("www.vimeo.com", "/12345");
  const DrmUrl http_unlisted = {"http://play.example.com/watch/42", "http",
                                "play.example.com", "/watch/42", ""};
  const DrmUrl netflix = Url("www.netflix.com", "/watch/1");
  const DrmUrl yt_home = Url("www.youtube.com", "/");
  const DrmUrl yt_watch = Url("music.youtube.com", "/watch", "v=abc");

  // RouteDrmUrl never matches unlisted sites; RouteUnlistedDrmEmeUrl keeps
  // continuity scope (`host + path`), while ComputeUnlistedDrmAccountingScope
  // isolates same-path different query params and SPA `#/...` hash routes while
  // stripping playback-position and tracking noise (`t`, `utm_*`, `trackId`, `#t=`).
  check(!RouteDrmUrl(unlisted, cfg), "Unlisted site is not statically routed");
  const DrmRoute r = RouteUnlistedDrmEmeUrl(unlisted, cfg);
  check(r.kind == DrmRoute::Kind::kFilm && r.key == "play.example.com/watch/42",
        "Unlisted HTTPS site routes as a film scope on EME failure");
  const DrmUrl q1 = Url("stream.example.com", "/play", "id=1");
  const DrmUrl q1_seek = Url("stream.example.com", "/play", "id=1&t=10");
  const DrmUrl q1_utm = Url("stream.example.com", "/play", "id=1&utm_source=x");
  const DrmUrl q2 = Url("stream.example.com", "/play", "id=2");
  const DrmUrl nf_a = Url("www.netflix.com", "/watch/1", "trackId=a");
  const DrmUrl nf_b = Url("www.netflix.com", "/watch/1", "trackId=b");
  const DrmUrl frag_seek = {"https://play.example.com/watch/42#t=90", "https",
                            "play.example.com", "/watch/42", ""};
  const DrmUrl spa1 = {"https://spa.example.com/#/watch/1", "https",
                       "spa.example.com", "/", ""};
  const DrmUrl spa1_t = {"https://spa.example.com/#/watch/1?t=3", "https",
                         "spa.example.com", "/", ""};
  const DrmUrl spa2 = {"https://spa.example.com/#/watch/2", "https",
                       "spa.example.com", "/", ""};
  check(ComputeProtectedMediaScope(q1) == ComputeProtectedMediaScope(q1_seek) &&
            ComputeProtectedMediaScope(q1) ==
                ComputeProtectedMediaScope(q1_utm) &&
            ComputeProtectedMediaScope(nf_a) ==
                ComputeProtectedMediaScope(nf_b) &&
            ComputeProtectedMediaScope(spa1) ==
                ComputeProtectedMediaScope(spa1_t),
        "Continuity scope ignores query/hash noise for non-YouTube URLs");
  check(ComputeUnlistedDrmAccountingScope(q1) ==
            "stream.example.com/play?id=1" &&
            ComputeUnlistedDrmAccountingScope(q2) ==
                "stream.example.com/play?id=2" &&
            ComputeUnlistedDrmAccountingScope(q1) !=
                ComputeUnlistedDrmAccountingScope(q2),
        "Unlisted accounting scope isolates same-path URLs with different query params");
  check(ComputeUnlistedDrmAccountingScope(q1_seek) ==
            ComputeUnlistedDrmAccountingScope(q1) &&
            ComputeUnlistedDrmAccountingScope(q1_utm) ==
                ComputeUnlistedDrmAccountingScope(q1) &&
            ComputeUnlistedDrmAccountingScope(frag_seek) ==
                "play.example.com/watch/42",
        "Unlisted accounting scope strips timestamp and tracking noise");
  check(ComputeUnlistedDrmAccountingScope(spa1) ==
            ComputeUnlistedDrmAccountingScope(spa1_t) &&
            ComputeUnlistedDrmAccountingScope(spa1) !=
                ComputeUnlistedDrmAccountingScope(spa2),
        "SPA hash routes (#/watch/1 vs #/watch/2) are isolated while ignoring hash query");
  check(!RouteUnlistedDrmEmeUrl(http_unlisted, cfg),
        "HTTP site never routes via unlisted EME");
  check(!RouteUnlistedDrmEmeUrl(netflix, cfg),
        "Dedicated streaming site is excluded from unlisted EME route");
  check(!RouteUnlistedDrmEmeUrl(yt_home, cfg) &&
            !RouteUnlistedDrmEmeUrl(yt_watch, cfg),
        "Built-in on-demand site (home or film) is excluded from unlisted EME");

  // Canonical domain key preserves multi-host rules and exact host for unlisted.
  check(DrmSiteDomainForUrl(netflix, cfg) == "netflix.com",
        "Dedicated site uses canonical rule domain");
  check(DrmSiteDomainForUrl(yt_watch, cfg) == "youtube.com",
        "Multi-host YouTube uses youtube.com");
  check(DrmSiteDomainForUrl(unlisted_www, cfg) == "www.vimeo.com",
        "Unlisted host keeps exact canonical host without stripping www.");

  // DrmRememberedState precedence: never > all > site > empty.
  check(DrmRememberedState(unlisted, cfg).empty(),
        "Default remembered state is empty");
  DrmRoutingConfig site_cfg = cfg;
  site_cfg.user_on_demand_allowlist.push_back("play.example.com");
  check(DrmRememberedState(unlisted, site_cfg) == "site",
        "Per-site on-demand allowlist reports 'site'");
  DrmRoutingConfig all_cfg = site_cfg;
  all_cfg.auto_switch_on_demand_eme = true;
  check(DrmRememberedState(unlisted, all_cfg) == "all",
        "Global auto_switch_on_demand_eme takes precedence over 'site'");
  DrmRoutingConfig deny_cfg = all_cfg;
  deny_cfg.user_denylist.push_back("play.example.com");
  check(DrmRememberedState(unlisted, deny_cfg) == "never",
        "Denylist takes precedence over 'all' and 'site'");
  check(!RouteUnlistedDrmEmeUrl(unlisted, deny_cfg),
        "Denylisted unlisted site is refused by RouteUnlistedDrmEmeUrl");
  check(DrmRememberedState(http_unlisted, deny_cfg).empty(),
        "Non-HTTPS URL clears remembered state");
}

}  // namespace

int main() {
  TestBackends();
  TestDomainMatching();
  TestClassification();
  TestMediaScopes();
  TestStorageIsolation();
  TestCookieSync();
  TestRoutes();
  TestShortcuts();
  TestUnlistedEmeAndRememberedState();
  std::cout << "DRM_TAB_POLICY_PASS checks=" << g_checks << "\n";
  return 0;
}
"""


def main() -> int:
    compiler = cxx_compiler()
    extra_flags = ["-Wunsafe-buffer-usage"] if is_clang(compiler) else []
    name = "drm_tab_policy_probe" + (".exe" if platform.system() == "Windows" else "")
    with tempfile.TemporaryDirectory(prefix="zan_drm_tab_policy_probe_") as tmp:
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
    assert "DRM_TAB_POLICY_PASS" in out, f"unexpected output: {out!r}"
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
