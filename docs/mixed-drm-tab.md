# Mixed DRM Tab (System DRM Container Routing)

Status: **Foundation — rules, state machine and container contract (0 `.patch`, no container yet)**  
Decision: PDR-010 in `docs/decisions.md` (`AFK-surf/zan`, 0 GCP)

## 1. Overview & Motivation

Zan keeps Chromium's dynamic Widevine L3 Component Updater baseline (PR #1126 / PDR-009) for everyday encrypted playback (such as Spotify Web) and Linux playback without shipping closed-source CDM binaries or commercial VMP signing.

High-protection streaming services (Netflix, Disney+, Prime Video, Apple TV+, Max, Hulu, YouTube Movies, etc.) require platform-verified DRM on macOS and Windows. **Mixed DRM Tab** shows only those pages in an embedded container backed by the operating system's own engine, inside the same Zan tab, and keeps everything else in Chromium:

| Platform | System DRM Container | DRM Stack | Behavior |
|---|---|---|---|
| **macOS** | `WKWebView` | Apple FairPlay / OS media stack | Dedicated streaming sites switch by themselves (configurable); other sites switch one film at a time, on an EME failure |
| **Windows** | `WebView2` | Edge PlayReady / Widevine | Same |
| **Linux** | None | Chromium native Widevine L3 | Always stays in Chromium |

macOS and Windows are equal first-class platforms: both implement the same `DrmContainerHost` contract under the same controller, state machine, cookie isolation model, and Pion + Invar prompts.

## 2. Everyday-Path Zero-Intrusion & Fail-Open Invariants (P0 Stability Red Line)

1. **A tab that never needs the container pays nothing.** In `kChromium` and `kPromptPending`, `ShouldInterceptHotPathForDrmTab(state)` is `false`: no `WKWebView` / `WebView2` is created or warmed, no native view is attached to the window, no helper process starts, and nothing in `MultiContentsView`, rounded-corner clipping, split view, focus traversal, or shortcut handling asks about DRM.
2. **Master switch, off by default.** `DrmRoutingConfig::enabled` is `false` until the open items of PDR-010 are decided: no site is classified, so nothing routes, prompts, or activates, and merged code changes nothing a user can see. Turned off while in use, it returns every tab to Chromium at once (`OnPolicyConfigChanged`), without a restart.
3. **Fail open, never wait.** A container that cannot be created, fails to load, crashes, or loses its runtime is destroyed and the tab is back in Chromium with a `DrmFallbackReason`. The state machine reaches `kChromium` in the same call that decides to leave: no state waits for the container to answer, so nothing a container does or fails to do can hold a tab.
4. **No loop back.** A tab taken off a site or a film (the user switched back or declined the prompt, the container crashed, activation failed, or the container kept leaving) stays in Chromium for that site or film until the user asks for the container again. It is keyed by what the container was for, so `netflix.com` covers `www.netflix.com` and every other host of the list entry, and a film every address of it. Nothing else brings it back: not Chromium reloading the page, not a playback failure there, not a container for another site navigating to it. **The brake**: a site can send its container away and be brought back with no end (a signed-out container is sent to a sign-in page on another host; Chromium, signed in, is sent straight back; the site routes again), and an incognito tab, which is given no Profile cookie, has nothing else to stop it. The container a tab has for one site or film may therefore leave it by its own page's navigation, and the tab come back with nobody asking, `kDrmContainerLeftByItselfLimit` (3) times in a row; the third takes the tab off that site or film with `kContainerKeptLeaving`. Somebody asking starts the count again: the browser navigating Chromium's page (`kBrowser`: the address bar, back, a bookmark) starts every count; accepting the prompt or asking for the container starts that film's or site's. What nobody asked for starts none: the load the tab asked for on leaving the container (`kLeavingLoad`, that navigation only, wherever redirects take it) and what a page commits by itself (`kPage`: a redirecting script). The count is the tab's, per site or film, the same for normal and incognito tabs, and kept in memory only. Known limits: a round trip that waits for the user's click in Chromium each time (a sign-in page with "continue as…") is not stopped, since each round is the user's; and with "always switch", two films the user clicks between inside their containers, with nothing done in Chromium, stop being switched after 3 times each, because a container does not say whether its page or the user navigated. Which navigation is `kLeavingLoad` is worked out by the tab's controller (the first one after it sent that load, unless the user has acted since), not reported. The brake is then only as good as three things the browser's wiring does say: whether a commit is `kPage`; the navigation and page commands (navigate, back, forward, reload, stop) it calls before each of the user's; and whether Chromium's page has a navigation under way. Where it errs matters: a user's navigation that reaches none of those commands (a bookmark, session restore, an extension) is taken for the tab's load and the brake comes early, which is the safe side; a navigation that is not the user's and calls one (the wiring's own load coming round as "about to navigate", at once or after the old page's `beforeunload`), or a page's own redirect reported as not `kPage`, starts the count again each time and the brake never comes. Turning the master switch on needs five runs on real Chromium, each also a test of the wiring's own: (1) the tab's load is redirected (302) straight back to the site: the tab stops at 3 containers; (2) that load lands on a sign-in page that sends the tab back with nobody acting, once each by `location.assign`, `<meta http-equiv=refresh>`, a form a script submits, and `history.back()` (whether Chromium calls the last the page's own is not known, so it is run first): 3 containers; (3) the user navigates before that load commits, once by each of the five commands: the count starts again; and once by something that is none of them (a bookmark): the brake comes early; (4) the page the tab left, unparked, commits by itself before that load does (a timer's `pushState`): it is reported `kPage` and the tab does not move; (5) the page the tab left has a `beforeunload` handler: the loop still stops at 3 containers, and no "leave this page" dialog holds the load.
5. **One container, one tab, one site.** A container belongs to one tab and one `generation`, and is for one list entry or one film; closing the tab, or navigating to anything else (another dedicated site included), destroys it. The other site gets a container of its own only by its own settings, after Chromium committed it.

## 3. Routing Policy

`zan_drm_tab_policy.h` holds the rules. It parses and repairs nothing: a URL arrives as the browser canonicalized it (`DrmUrl`, the parts of a valid `GURL`), list entries are canonical domains, and anything else matches no rule and stays in Chromium. Matching is on label boundaries (`notnetflix.com` and `netflix.com.evil.example` are not `netflix.com`) and HTTPS only.

1. **Dedicated streaming sites (`kDedicatedStreaming`)** switch as a whole site.  
   Default set: `netflix.com`, `disneyplus.com`, `primevideo.com`, `tv.apple.com`, `max.com`, `hbomax.com`, `hulu.com`, `paramountplus.com`, `peacocktv.com`.
   - Settings: the master switch (`enabled`), `auto_switch_dedicated_domains`, a user allowlist, and a user denylist that wins over every list.
2. **On-demand sites (`kOnDemandEmeOnly`)** stay in Chromium, with extensions, and switch one film at a time.
   - `youtube.com` (all subdomains) and `youtu.be`: never a whole-site switch, not even through the user allowlist.
   - `spotify.com` and `tidal.com`: Chromium's own L3 already plays them (PDR-009), so they are not in the dedicated set; a user may allowlist them.
   - Only an actual EME playback failure on a film opens a lightweight **Pion + Invar** prompt: **This video only**, **Auto-switch protected videos**, **Dismiss**, **Never for this site**.
   - A page of such a site that is not a film (the home page, a search) routes nowhere, like a page of any ordinary site.
   - The container then holds that film only (`ComputeProtectedMediaScope`): seeking keeps it, the home page or another video returns the tab to Chromium.

## 4. Single-Tab State Machine

`zan_drm_tab_state.h`. Every method returns the one action the controller carries out; none waits.

```text
            dedicated site committed / user asks
  kChromium ───────────────────────────────────────► kActivating ──(activated)──► kSystemContainer
     │  ▲                                              │   ▲                            │
     │  │ answered / navigated away                    │   └─ new address: new          │
     ▼  │                                              │      generation, start over    │
  kPromptPending ──(user approves)──► kActivating      │                                │
                                                       ▼                                ▼
  kChromium ◄──── leave: failed, crashed, navigated away, user, kill switch, tab closed ┘
```

**What a container is for** is one of three answers, never an empty string (`DrmRoute`, from `RouteDrmUrl`): nothing, a whole site (keyed by the list entry that matched), or one film (keyed by the film). The tab stays in a container only while the address routes to exactly what the container is for.

**One gate.** Every way into the container (a dedicated site committing, a playback failure, an accepted prompt, a new address while activating, the user's request) and every way of staying in it (a navigation inside the container, a settings change) asks one function, `Admit`, and activation takes nothing but its answer. It answers only if, in this order: the settings as they are now route the target URL (master switch, denylist, a system engine to use); the tab has not been taken off that site or film (invariant 4; the user's explicit request alone skips and lifts this); and, for a playback failure, the failure comes from the document Chromium is showing.

**The parked page.** While a container shows, Chromium's page sits parked underneath. What it commits by itself (`DrmNavigationSource::kPage`) never moves the tab; the browser navigating the tab (`kBrowser`) does. A container's page going to another site is reported after it committed, so that one request went out without the other site's Profile cookies; preventing it needs a before-navigation hook the contract does not have yet. When a tab leaves its container for an address the container's page went to, Chromium's page is navigated there as what that is: a navigation started by the site the tab is leaving, with no user gesture, never as one the browser makes for the user (that request would carry the target's `SameSite=Strict` cookies, and an open redirect on a listed site would send them where it likes). Turning the master switch on needs that shown on real Chromium: a cross-site return carries no Strict cookie.

Three numbers keep late answers from acting on a newer situation:

- **`generation`** — one per container instance. A new activation and every way of leaving take a new one; an activation result, crash, or navigation carrying an older one is ignored. A navigation that arrives while a container is still activating cancels that activation and starts a new one at the new address.
- **`prompt_id`** — one per prompt shown, never reused in the tab, so the answer to a prompt that was replaced cannot approve its successor.
- **`navigation_serial`** — one per navigation Chromium's page commits. An EME failure names the document it came from; one from a document the tab has left is dropped. When the tab leaves a container for an address Chromium has yet to load, no document is eligible until Chromium commits one, so the page Chromium had parked cannot speak for the new address; a closed tab accepts nothing.

## 5. Multi-Profile & Incognito (OTR) Isolation (P0 Security Invariant)

| Profile Kind | Container Data Store | Cookies | Lifetime |
|---|---|---|---|
| **Normal Profile** | One store per Profile (`WKWebsiteDataStore` for the Profile's id on macOS; a per-Profile user data folder on Windows) | The current site's only, both ways: from the Profile into the container before its first request, as all the store then holds for that page (what the Profile no longer has, the store loses), and from the container back as the container reports them (when a navigation completes and then periodically): what is new or changed is set in the Profile, what is gone is deleted from it. A cookie that was known keeps the `Secure`, `HttpOnly` and SameSite it was known with, whether or not its value changed (a store does not give every attribute back: WKWebView says `None` of a `Secure` cookie written with no SameSite, and a session that rolls must not turn the Profile's cookie into one sent across sites); for a cookie that is new, a host on such an engine reports "no SameSite". A report with a record that is not well formed (a domain with its leading dot, no path) is dropped whole. A report of no cookie at all, where some were known, counts when the next one says so too (a store that could not be read must never pass for an empty one). Known limits: a sign-out that clears every cookie of the page, followed within one report (10 s) by the tab closing or leaving its container, leaves the Profile signed in, and the next container starts with that sign-in; a report that has cookies, none of them this page's, counts as one with no cookie. A host that cannot read cookie values reports none and is given none: no container of it is signed in, and its platform's master switch stays off | Persists with the Profile; a host never drops it |
| **Incognito / OTR** | Non-persistent (`WKWebsiteDataStore.nonPersistent()`; WebView2 InPrivate) | **None**, in either direction | One store per container, dropped with it (the view is closed first, then the store) |

- A normal Profile whose id is unknown fails closed to the Incognito row.
- `ShouldSyncCookieForTarget` refuses anything across Incognito, across Profiles, or between two Profiles that both lack an id.
- A cookie crosses as the browser's own store validated it (`CanonicalCookie`, `NSHTTPCookie`), with every attribute kept (`HttpOnly`, `Secure`, `SameSite`, host-only, expiry). The filter passes only what the target page itself would be sent, re-checks the `__Secure-` / `__Host-` prefixes without regard to case, refuses `SameSite=None` without `Secure`, and refuses a domain that is not canonical instead of repairing it.

## 6. Container Contract, Lifecycle, Shortcuts & UI

`zan_drm_container_host.h` is the contract both platforms implement; its header comment is normative. In short:

- **Ownership**: the controller owns the host and is its delegate. The host never calls its delegate from inside a call the controller makes, and never after `DetachAndDestroy()` returns. A delegate call may close the tab; an implementation re-checks that it is still attached after every delegate call.
- **Activation**: `Attach` returning false means nothing was created and no call follows; returning true means exactly one activation result follows unless the controller detaches first. Timing out an activation that reports nothing is the controller's job.
- **Geometry**: `DrmContainerBounds` is in DIP from the top-left of the parent's content area, y downward. Only an implementation that positions in physical pixels multiplies by `device_scale_factor`; macOS positions in points and does not. `corner_radius_dip` is for an implementation its parent does not clip. The parent is the `NSView` hosting the tab's page on macOS (the container is its topmost subview) and the top-level browser window `HWND` on Windows.
- **Lifecycle**: tab selection, window minimize, mute, and close reach the container synchronously (`SetVisible`, `SetMuted`, `DetachAndDestroy`): no view and no sound outlives its tab.
- **What the master switch needs of a host** (normative list in the header): while a platform's host leaves out any of these seven, the Mixed DRM Tab stays off on that platform. Each platform's host keeps the list of what it does not do yet and which of those hold the switch (the mask of these seven).
  1. *Loading while hidden*: a container created in a background tab still loads and activates.
  2. *Silence*: mute really mutes, and nothing is audible once the container is destroyed. There is no backstop behind the host: a container that is not visible (window minimized or hidden included) plays on like a background tab, since the engine does not stop it (Invar since invar#2658 does not either), and it is silent only when the controller mutes or destroys it.
  3. *Keyboard*: it really takes the keyboard when given it, reports taking and losing it, window deactivation included, and reports taking it again after it was hidden. Every host's tests include that case.
  4. *History*: it reports whether its page can go back and forward.
  5. *Crashes*: it reports its web content process going away; otherwise the tab stays on a dead page.
  6. *Shortcuts*: it hands browser shortcuts typed in its page back to the browser.
  7. *The Profile's cookies*: the host reports its cookies, and starts with the initial cookies and no other for that page, written as given, whatever their SameSite. One rule, written once in `zan_drm_container_host.h` (`DrmInitialCookies`: the steps and their order; a host supplies only the reading, writing and deleting, and both platforms' hosts go through it): read the store (a failed read fails the activation, `cookie-store-unread`), delete what was not given and say of each one whether it is deleted, was not there, or is still there ("deleted" only after the store was read again without it, by the host or the framework under it, with a bounded number of reads where the engine deletes late; one still there, or one nothing is said of, fails the activation with `stale-cookie`), write what was given and say of each one whether it is written ("written" only after that cookie was read again with the value and attributes given, by the host or the framework under it; what the engine's write returns is not that word; one not written, or one nothing is said of, fails the activation with `cookie-not-written`), read the whole again, and fail the activation unless the store then holds exactly the cookies given (name, domain, path, host-only), each with its `Secure` and `HttpOnly` (`stale-cookie` for one too many, `cookie-not-written` for one missing or not as given). The whole-store reads need not carry values (Invar's does not): a value is checked where it is written. Deleting is, for now, writing the cookie back with its expiry set to 1: a way around Invar exporting no deletion (both engines have one), marked `INFRA-WORKAROUND(invar)` where it is done and replaced when Invar exports it. The switch needs a real deletion on both platforms: Invar's, or that write shown on the platform's kept store to delete an `HttpOnly` cookie and one in a partition; without it, signing out in Chromium once leaves the site with no container.
- **Lesser service a host may ship with**, and what the user then sees: the address the browser sent it to, reported before it committed (the rule is that a host reports only the address of the document on screen, empty before the first commit, which Invar's view does from invar `bd02546b` on Windows and macOS; such a host may show, and take the tab out of its container for, an address its page never reached; an address the page is going to by itself is never reported early by any host); no audible state (no sound indicator on the tab); no cache-bypassing reload (a hard reload is a plain one).
- **Not decided** (in neither list until it is; fullscreen must be decided before the switch is turned on): a page's request for fullscreen, a page opening a new window, downloads, permission requests, dialogs the page raises.
- **Keyboard focus**: the controller calls `Focus()` when the tab is selected again or the user clicks back into the page (ignored while hidden), and the container reports gaining and losing focus so the browser can settle its own, such as closing a sidebar flyout.
- **Shortcuts**: browser accelerators (`Cmd/Ctrl+W`, `T`, `L`, `R`, `Shift+R`, tab switching, zoom) are classified by `ClassifyDrmHostShortcut` and handed to the browser instead of the page.
- **Navigation parity**: URL, title, favicon, back/forward and loading state come back through `DrmContainerHostDelegate` for the sidebar and the Top Address Toolbar.
- **100% Pion + Invar UI (zero React / WebUI / Views custom drawing)**: prompts and the active-container indicator go through the existing capability-gated `zan_invar_abi.h` snapshot/command protocol.

## 7. Rollout

1. **Rules** (0 `.patch`): this document, PDR-010, `zan_drm_tab_policy.h`, `ui/scripts/drm_tab_policy_test.py`.
2. **State machine and container contract** (0 `.patch`): `zan_drm_tab_state.h`, `zan_drm_container_host.h`, `ui/scripts/drm_tab_state_test.py`.
3. **Tab controller** (platform-neutral): owns the state machine and the host, orders cookie sync, observes navigation, tab lifecycle and EME failures, and drives the Pion + Invar prompt and indicator.
4. **macOS container**: `WKWebView` implementation of `DrmContainerHost`, verified on a real M159 window.
5. **Windows container**: `WebView2` implementation of `DrmContainerHost`, verified on a real window.
