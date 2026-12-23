# Mixed DRM Tab (System DRM Container Routing)

Status: **PR 1 — Policy, State Machine & Host Interface (0 `.patch`)**  
Target: `v0.5.21+` (`AFK-surf/zan`, 0 GCP)

## 1. Overview & Motivation

Zan keeps Chromium's dynamic Widevine L3 Component Updater baseline (PR #1126 / PDR-009) for everyday encrypted playback (such as Spotify Web) and Linux playback without shipping closed-source CDM binaries or commercial VMP signing.

However, high-protection streaming services (Netflix, Disney+, Prime Video, Apple TV+, Max, Hulu, YouTube Movies, etc.) enforce platform-verified DRM (VMP / PlayReady / FairPlay) on macOS and Windows. **Mixed DRM Tab** routes only eligible playback into an embedded OS-native DRM container inside the same Zan tab while keeping normal browsing in native Chromium:

| Platform | System DRM Container | DRM Stack | Behavior |
|---|---|---|---|
| **macOS** | `WKWebView` | Apple FairPlay / OS media stack | Dedicated streaming auto-route (configurable) + per-film on-demand EME switch |
| **Windows** | `WebView2` | Edge PlayReady / Widevine | Dedicated streaming auto-route (configurable) + per-film on-demand EME switch |
| **Linux** | None (`kChromiumNative`) | Chromium native Widevine L3 | Always stays in native Chromium (no VMP gate on Linux) |

macOS and Windows are equal first-class platforms: both implement the exact same `DrmContainerHost` contract, state machine, cookie isolation model, and Pion + Invar UI prompts.

## 2. Everyday-Path Zero-Intrusion & Fail-Open Invariants (P0 Stability Red Line)

Dual-engine DRM support must **never** destabilize or regress Zan's everyday Chromium browsing path:

1. **Zero Initialization & Zero Hot-Path Perturbation for Non-DRM Tabs**:  
   In `kChromium` (and `kPromptPending`), `ShouldInterceptHotPathForDrmTab(state)` is strictly `false`:
   - **Zero** `WKWebView` / `WebView2` runtime initialization or pre-warming;
   - **Zero** extra native child views attached to the browser window;
   - **Zero** changes to `MultiContentsView`, rounded-corner clipping, split-view drop preview, focus traversal, or keyboard shortcut hot paths;
   - **Zero** extra OS helper processes or memory overhead.
2. **Global Kill Switch + Unconditional Fail-Open to Native Chromium**:  
   - An explicit global Kill Switch (`DrmRoutingConfig::enabled = false`) immediately reverts any active/activating/prompting tab to pure Chromium (`OnPolicyConfigChanged`) and suppresses all future container creation without requiring a restart.
   - Container creation failure, missing OS runtime (e.g., missing Windows WebView2 Runtime), or container process crash/abnormal exit **always** detaches and destroys the container cleanly and fails open to `kChromium` with an explicit `DrmFallbackReason`—never crashing the host window, hanging the tab, leaving a blank view, or leaking background audio.
3. **Strict Single-Tab Isolation**:  
   Each container instance is strictly bound to one tab's lifecycle. Tab switching hides/mutes it synchronously; tab closing or off-site navigation unloads and destroys it immediately without polluting other normal tabs or global window state.

## 3. Routing Policy

`engine/overlay/chrome/browser/ui/zan/zan_drm_tab_policy.h` is the single source of truth for domain classification and per-tab state transitions:

1. **Dedicated Streaming Domains (`kDedicatedStreaming`)**  
   Default set: `netflix.com`, `disneyplus.com`, `primevideo.com`, `tv.apple.com`, `max.com`, `hbomax.com`, `hulu.com`, `spotify.com`, `tidal.com`, `paramountplus.com`, `peacocktv.com`.
   - Configurable via global toggle (`enabled`), auto-switch toggle (`auto_switch_dedicated_domains`), user allowlist, and per-site denylist.
   - HTTPS-only; strict domain boundary matching (e.g., `notnetflix.com` never matches `netflix.com`).

2. **Mixed-Content Sites (`kOnDemandEmeOnly`) — Never Auto-Switched Site-Wide**  
   `youtube.com` (including `www.youtube.com`, `m.youtube.com`, `music.youtube.com`, `tv.youtube.com`) and `youtu.be` are strictly classified as `kOnDemandEmeOnly` and **cannot** be promoted to `kDedicatedStreaming` even via user allowlists.
   - Regular YouTube videos (~99% MSE) remain 100% in native Chromium with full Chrome extension support.
   - Only when the page emits an actual EME playback failure / key-restricted signal on a specific film URL does the tab enter `kPromptPending` and display a lightweight **Pion + Invar** prompt:
     - **This video only** (`kThisFilmOnly`) — switches only the current video scope.
     - **Auto-switch protected videos** (`kAutoSwitchProtectedFilms`) — enables automatic switching for future EME-blocked films.
     - **Dismiss** (`kDismissForSession`) / **Never for this site** (`kNeverForDomain`).
   - Navigating away from the protected video scope (e.g., returning to YouTube Home or clicking a different video) immediately transitions to `kReturningToChromium` and hands the tab back to native Chromium. Seeking within the same video (`&t=...`) preserves the scope and stays in the container.

## 4. Single-Tab State Machine

```text
  kChromium ──(dedicated auto-route)──────────────────────────────► kActivating
     │ ▲                                                               │   │
     │ │ (EME fail, prompt)                    (activated, gen match)  │   │ (activation failed)
     ▼ │                                                               ▼   │
  kPromptPending ──(user approves)──► kActivating               kSystemContainer
                                                                       │
                  (navigated away / user switch / crash)               │
     kChromium ◄──(returned, gen match)── kReturningToChromium ◄───────┘
```

- **Monotonic Generation Counter (`generation`)**: Every async transition (`kActivating`, `kReturningToChromium`, crash, tab close) increments `generation`. Stale async callbacks from an earlier generation are ignored so rapid navigations or tab closes never re-attach an orphan native view.
- **Fail-Open Degradation**: Activation failures and container crashes always fall back cleanly to `kChromium` with an explicit `DrmFallbackReason`.

## 5. Multi-Profile & Incognito (OTR) Isolation (P0 Security Invariant)

| Profile Kind | Container Data Store | Cookie Sync | Lifetime |
|---|---|---|---|
| **Normal Profile** | Dedicated per-Profile store (`WKWebsiteDataStore` bound to Profile UUID on macOS; per-Profile user data dir on Windows) | Bidirectional sync for current target origin only (`HttpOnly`, `Secure`, `SameSite`, expiry, RFC 6265 domain/path & `__Secure-`/`__Host-` checks) | Persists per Profile |
| **Incognito / OTR** | Non-persistent (`WKWebsiteDataStore.nonPersistent()` on macOS; `WebView2` InPrivate on Windows) | **Strictly forbidden** to read from or write back to any normal Profile store | Destroyed immediately on tab close |

- Normal profiles with an empty/missing `profile_id` fail closed to non-persistent, zero-sync mode.
- Cross-profile cookie sync (`source_profile_id != target_profile_id`) and OTR↔Normal sync are unconditionally rejected by `ShouldSyncCookieForTarget`.

## 6. Lifecycle, Shortcuts & UI Boundaries

- **Lifecycle Synchronization**: Tab switch, hide, close, mute, and window minimize propagate synchronously to `DrmContainerHost` (`SetVisible`, `SetMuted`, `DetachAndDestroy`) so no ghost native views or background audio remain.
- **Host Shortcut Passthrough**: Browser-level accelerators (`Cmd/Ctrl+W`, `Cmd/Ctrl+T`, `Cmd/Ctrl+L`, `Cmd/Ctrl+R`, `Shift+Cmd/Ctrl+R`, tab switching, zoom `+/-`/`0`) are classified by `ClassifyDrmHostShortcut` and forwarded to the host browser rather than swallowed by the embedded container.
- **Navigation Parity**: Back/forward/reload/URL/title/favicon updates flow through `DrmContainerHostDelegate` to keep the Zan sidebar and Top Address Toolbar synchronized.
- **100% Pion + Invar UI (Zero React / WebUI / Views Custom Drawing)**: All user-facing prompts ("Switch to system DRM container for this video") and active-container indicators render purely in Pion + Invar via the existing `zan_invar_abi.h` capability-gated snapshot/command protocol.

## 7. Three-PR Rollout Plan

1. **PR 1 (this PR, 0 `.patch`)**: `docs/mixed-drm-tab.md`, `zan_drm_tab_policy.h`, `zan_drm_container_host.h`, `BUILD.gn` wiring, and `ui/scripts/drm_tab_policy_test.py` (C++20 `-Wall -Wextra -Werror -Wunsafe-buffer-usage` + ASan/UBSan + Windows macro checks).
2. **PR 2 (macOS)**: `WKWebView` FairPlay `DrmContainerHost` implementation, `CookieManager` ↔ `WKHTTPCookieStore` bidirectional sync, EME failure observer, Pion + Invar soft prompt & status indicator, and real M159 window verification on `sf-00`.
3. **PR 3 (Windows)**: `WebView2` PlayReady/Widevine `DrmContainerHost` implementation, `ICoreWebView2CookieManager` bidirectional sync, and Windows real-window verification.
