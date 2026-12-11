# Changelog

All notable changes to **Zan** are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and desktop release notes are published at [zan-surf.pages.dev/changelog](https://zan-surf.pages.dev/changelog).

## [Unreleased]

## [0.4.5] - 2026-12-11

### Engine
- Chromium `160.0.8195.19` Stable (`22/24` minimal patches), rebuilt.

### Fixed
- **Add Profile Crash**: Adding a profile in Settings no longer makes the browser quit (`0.4.0` through `0.4.3`). Tried in the app on macOS on this release's engine, where a new profile is created; not verified on a Windows machine.
- **Internal Checks**: When certain internal checks of Chromium fail, the ones Chromium itself does not yet treat as fatal in release builds, the whole browser no longer quits.
- **Floating Sidebar Corners on Windows**: The floating sidebar's panel and its shadow are given the same corner radius, 12, so that the page does not show through outside the rounded corners. What was tried, on a Windows test machine at 100% display scaling, was the old panel cut to the old shadow's radius of 8; the pairing at 12 that ships is still to be confirmed there, and on a physical display at 150%.
- **Sidebar Menus**: The keyboard focus ring is drawn whole (it was cut down to four corner arcs); separators line up with the menu rows; a menu opened with the mouse no longer highlights its first row, and shows the focus once you move with the keyboard; the tab's context menu can be walked with the arrow keys; in More Spaces the keyboard reaches the Spaces below the visible ones; Escape returns the focus to where the menu was opened from. Checked in the interface's own tests and offscreen renders; not yet exercised in the running Windows browser.
- **Return in an Empty New Tab Panel**: Return with nothing typed, or only spaces (full-width ones too), keeps the new tab address panel open with its field focused; it opened an empty tab and closed the panel.
- **Settings Switches**: A switch that is on is drawn in its full color; it was a pale, greyish wash.

### Changed
- **New Tab Row**: The New Tab row in the sidebar opens the address panel first and adds the tab once a new address is confirmed; it added an empty tab at once.
- **Address Panel**: The floating address panel (address-bar focus, `Cmd+L`, `Cmd+T`) is centered in the browser window and follows its width: about 90% of a narrow window, and at most 750 wide, where it stopped at 640. Its corners are rounder (15, were 12) and its results have a wider margin (16, was 12).
- **About**: The project card in Settings → About lists the License and the Source.

### Known Issues
- **Tabs After an Unexpected Quit**: After the browser quits unexpectedly, the next start does not restore its tabs by itself. A fix is in review.
- **Floating Sidebar**: Its right margin is too small, its width does not follow the pinned sidebar's, and it cannot be resized by dragging its edge while it floats. A fix is in the works for the next release.
- **Floating Sidebar Corners on Windows**: The rounded corners are still jagged.
- **Early Keys After `Cmd+T`**: Keys pressed before the Command Bar has become the active window can still miss it.
- **First Key in the Command Bar on Windows**: The `0.4.3` fix is still covered by automated tests only.

## [0.4.3] - 2026-12-10

### Engine
- Chromium `160.0.8195.19` Stable (`21/24` minimal patches), same engine build as `0.4.2`.

### Fixed
- **Reduced Memory Growth After Closing a Window or After the Command Bar Is Reclaimed**: In `0.4.2` memory grew each time a window was closed and each time the Command Bar (`Cmd+T`) was reclaimed after being hidden for about 30 seconds, adding up over a long session. Measured in the released macOS apps, on one machine with one script: opening and closing a window 50 times added about 27 MB in `0.4.2` and about 0.01 MB in `0.4.3`; over 6 reclaims of the idle Command Bar, `0.4.2` grew each time and `0.4.3` showed no continued growth. Not measured on Windows.
- **First Key in the Command Bar on Windows**: A key pressed as soon as the Command Bar becomes active is no longer dropped. Covered by automated tests only; not yet confirmed by hand on a Windows PC.

### Known Issues
- **Early Keys After `Cmd+T`**: Keys pressed before the Command Bar has become the active window can still miss it.

## [0.4.2] - 2026-12-10

### Engine
- Chromium `160.0.8195.19` Stable (`21/24` minimal patches), rebuilt: Windows without the separate renderer DLL, macOS with local symbols stripped from the framework.

### Added
- **Update Progress**: Settings → About shows the download's percent with its version and size (or "Downloading…" when the size is not known), then "Preparing update…", in place of a long "Checking…". It takes effect for updates downloaded by a build that has it: the update after `0.4.2`, not the update to it.
- **Windows Identity of the Browser Process**: The browser's own executable carries Zan's product name and icon, with AFK-surf as the company name, in its file properties. Its file name and taskbar grouping do not change.

### Changed
- **Download Size**: The Windows installer is 164.6 MB (240.3 MB in `0.4.1`) and the Windows zip 223.5 MB (331.9 MB); the macOS DMG is 189.5 MB (219.4 MB). From `0.4.1`, the updater normally downloads a 16.8 MB patch on Windows or an 11.0 MB patch on macOS. Versions `0.3.5` through `0.4.0` use the full update archive. Users on older releases can download the current installer.

### Fixed
- **Hover Sidebar on Windows**: The floating sidebar no longer collapses when the pointer is thrown to the screen edge beside it, no longer shifts its content off the window edge at the moment it is pinned, and can be revealed again after it is collapsed from its own button.

### Known Issues
- **Early Keys After `Cmd+T`**: as in `0.4.1`.

## [0.4.1] - 2026-12-10

### Engine
- Chromium `160.0.8195.19` Stable (`21/24` minimal patches), same engine build as `0.4.0`.

### Fixed
- **First Key After `Cmd+T` on macOS**: Once the Command Bar is active, the first character reaches the field even before its first frame (typing `check` entered `heck`).

### Known Issues
- **Early Keys After `Cmd+T`**: Keys pressed before the Command Bar has become the active window can still miss it. On Windows, a key that arrives before the bar's first frame can still be lost even when it is active.
- **Update Status**, **Browser Process Identity on Windows** and **Windows Download Size**: as in `0.4.0`.

## [0.4.0] - 2026-12-10

### Engine
- Chromium `160.0.8195.19` Stable (`21/24` minimal patches).

### Added
- **Address-Bar Security State**: The address-bar icon reflects the site's live security state.
- **Windows File Identity**: The launcher, updater, and installers carry Zan's name, company, version, and icon in their file properties.

### Fixed
- **Address-Bar Copy URL Button**: The hover copy button copies the current URL.
- **Toast Shadow & Theme**: Toasts get their full soft shadow and follow the light/dark theme of the window they are anchored to.
- **Command Bar Caret**: The caret in `Cmd+T` / `Cmd+L` is as tall as the text, not the whole input row.
- **Settings Search Focus**: Opening Settings at a section (About, from "Check for Updates") no longer lights the search field; opening Settings itself still puts the caret there.
- **Input Method Candidate List on Windows**: Windows input methods can position their candidate list below the line being composed.

### Known Issues
- **Update Status**: While an update downloads, Settings → About shows "Checking…" until it is ready, up to date, or failed.
- **First Key After `Cmd+T`**: The first character typed right after the Command Bar opens can be lost.
- **Browser Process Identity on Windows**: The browser's own executable still shows Chromium's name and icon in its file properties.
- **Windows Download Size**: The installer is 240 MB (161 MB in `0.3.8`) because Chromium 160 ships its renderer a second time as `chrome_renderer.dll`.

## [0.3.8] - 2026-12-10

### Engine
- Chromium `159.0.8154.59` Stable (`21/24` minimal patches), same engine build as `0.3.5`.

### Added
- **App Menu**: A `...` button at the start of the sidebar's top row on Windows opens the browser's main menu (new tab, reopen closed tab, find, save, history, downloads, bookmarks, extensions, developer tools, settings), with arrow-key navigation. It shows wherever the top row has room for it.

### Changed
- **About Page**: Plain descriptions of Zan and of automatic updates, without build or storage internals; the page fits its dialog, with its last row no longer cut off at the bottom.

### Known Issues
- **First Key After `Cmd+T`**: The first character typed right after the Command Bar opens can be lost (typing `check` enters `heck`).
- Carried over from `0.3.6` on this engine build: the address-bar hover copy button does not copy (use `Cmd/Ctrl+Shift+C`), and a toast may not match its window's theme.

## [0.3.7] - 2026-12-10

### Engine
- Chromium `159.0.8154.59` Stable (`21/24` minimal patches), same engine build as `0.3.5`.

### Added
- **Inline URL Autocomplete in `Cmd+T` / `Cmd+L`**: Typed prefixes complete to the best matching URL, arrow keys preview a suggestion in the field, a `"Switch to tab"` pill marks open tabs in the field, and Undo/Redo steps through the typed draft.

## [0.3.6] - 2026-12-10

### Engine
- Chromium `159.0.8154.59` Stable (`21/24` minimal patches), same engine build as `0.3.5`.

### Added
- **Sidebar Entry Points**: Library button at the bottom of the sidebar, a `+` menu to create a Space, Folder, or Tab, and site settings from the address bar.
- **Release Notes**: Dedicated [Release Notes](https://zan-surf.pages.dev/changelog) page, root `CHANGELOG.md`, a What's New link in Settings → About, and design acknowledgments to Arc and Zen Browser.

### Improved
- **Zen 1.25.1b Sidebar Parity**: Adaptive Essentials grid (3×2 with six items), 14pt folder indentation, 2em title fade, hover-revealed Clear controls beside the hairline divider, all-Space bottom switcher, collapsible pinned section, tactile `0.985` row press, and wider shadow clearance around sidebar rows and menus.
- **Window-Centered Command Bar**: `Cmd+T` / `Cmd+L` open a floating bar centered in the window, pointer hover is kept apart from keyboard selection, and arrow keys step through the suggestion list without rebuilding it.
- **Profile Isolation in the Command Bar and Settings**: After switching Profile, Undo no longer brings back the previous Profile's draft, and the Settings filter resets.
- **Sidebar Scale**: Pinned tabs, folders, folder tabs, and saved bookmarks are virtualized together with Today tabs, so mounted rows follow the viewport height, not the tab count.
- **Per-Window Light/Dark Theming**: The sidebar and overlays follow the theme of the window they belong to.
- **Synchronous Embedded-Surface IME Isolation**: Immediate native IME marked-text discard across Profile switches and overlay session transitions on macOS, with thread-shared `HIMC` focus-ownership guarding on Windows.

### Known Issues
- **Address-Bar Copy URL Button**: The hover copy button is visible but does not copy on this engine build; use `Cmd/Ctrl+Shift+C`.
- **Toast Theme**: With windows in different themes, a toast may not match the window it belongs to.

## [0.3.5] - 2026-12-10

### Engine
- Chromium `159.0.8154.59` Stable (`21/24` minimal patches).

### Changed
- **Cloudflare R2 & `zan-surf.pages.dev` Distribution**: Migrated the download site and update feed to [zan-surf.pages.dev](https://zan-surf.pages.dev) with tag-only GitHub releases (`v0.3.5`). Ships signed and notarized macOS Apple Silicon DMGs (`darwin-arm64.dmg`), SHA-256 verified Windows x64 NSIS installers (`win32-x64.exe`, published in `SHA256SUMS.txt`), and Ed25519-signed update manifests (`latest.json`) whose SHA-256 and size metadata verify downloaded archives and incremental `.zdelta` updates.
- **Release Pipeline Reliability**: Switched R2 bucket state checks to documented GET-only Cloudflare API probing with idempotent retry, CI artifact reuse (`reuse_run_id`), and retried package downloads.

## [0.3.4] - 2026-12-10

### Engine
- Chromium `159.0.8154.59` Stable (`21/24` minimal patches).

### Added
- **Pure Pion + Invar Native GPU Shell (Default)**: Replaced the legacy React/WebUI shell with native Metal (macOS) and D3D11 (Windows) GPU rendering across the sidebar, floating Command Bar (`Cmd+T` / `Cmd+L` backed by Chromium `AutocompleteController`, and `Cmd+K` for browser commands), Tab Search (`Cmd+Shift+A`), Settings, Space-tinted Toast widget, and Zen-style sidebar right-click context menus.
- **Native Extensions Toolbar & In-App Updater UI**: Pinned MV3 extension actions with live badges and overflow tray, Settings → About Software Update card, sidebar Restart pill, `zan-updater` relaunch handoff, and `Ctrl/Cmd+Shift+C` quick copy current URL.
- **Packaging**: Signed and notarized macOS DMG and Windows NSIS installer (with an optional experimental Pion + Invar single-file Windows setup build).

### Improved
- **100+ Tab Performance & 240Hz Windows**: Virtualized Today tab list, bounded per-site favicon shards, streaming JSON snapshot decoder, warm-parked overlays (`pick_kept`), 240Hz single-leader VSync frame pump, and Windows 11 150% DPI corner-seam and Compact Mode flyout fixes.

### Removed
- **Tab Tear-Off & PWA Install Entry Points**: The drag-out-of-sidebar tear-off and the menu's Install App shipped in `0.3.3`'s WebUI shell; Zan's native shell has no entry point for them yet.

## [0.3.3] - 2026-12-07

### Added
- **Arc Inset Frame & Workspace Controls**: Inset rounded frame, Split View swap/ratio, configurable global shortcuts, tab tear-off, PWA install, Today 12h idle auto-archive with 30-day archive drawer, and redesigned two-column Zan Settings.
- **Passkey & Keychain Support**: Automatic macOS iCloud Keychain Passkey entitlement when present in the provisioning profile, plus Zan Safe Storage keychain support.

### Improved
- **Updater & Stability**: 31× faster `.zdelta` patch application via block caching, buffered writes, and parallel copy/hash; compact `.zdelta` generation with Gear CDC anchors; plus fixes for crash-restart loops and active-tab-close stability.

## [0.3.1] - 2026-12-07

### Added
- **Ed25519-Verified Auto-Updater & Public Download Site**: Cross-platform `zan-updater` with dual-layer incremental `.zdelta` patches and Cloudflare R2 release proxy site.
- **Compact Chrome & Branding**: Default compact chrome, Windows auto-reveal topbar, smooth tab pointer dragging, and Zan UI rebranding across Chromium locales.

## [0.3.0] - 2026-12-07

### Added
- **Initial Chromium 159 Desktop Shell**: Vertical sidebar, Spaces, Favorites, Folders, pinned tabs, Split View, native Arc Peek widget, window-level `Cmd+K` overlay, macOS hardware entitlements, and Windows default-browser registration.
