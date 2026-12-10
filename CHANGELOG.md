# Changelog

All notable changes to **Zan** are documented in this file.

The format follows [Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and desktop release notes are published at [zan-surf.pages.dev/changelog](https://zan-surf.pages.dev/changelog).

## [Unreleased]

### Added
- **Zen `Cmd+T` / `Cmd+L` Foundation & Inline Autocomplete Engine**: Window-centered floating Command Bar, decoupled hover, zero-rebuild arrow stepping, pure-function URL prefix autocomplete (`origin-first`, RFC 3986 host/path rules, IDN/UTF-8/IPv6 support), `"Switch to tab"` pill component, and cross-Profile Undo/Redo & Settings filter isolation.
- **Arc-Style Native GPU Blank Page Surface**: Pure Pion + Invar 3-stop Space gradient blank page design-system surface with centered Command Bar, open-tab suggestions, and keyboard hints.
- **Changelog & Design Homage**: Dedicated [Release Notes](https://zan-surf.pages.dev/changelog), root `CHANGELOG.md`, and design acknowledgments to Arc and Zen Browser in `README.md`.

### Improved
- **Zen 1.25.1b Sidebar Parity**: 3×2 Essentials grid, 14pt folder indentation, 2em title fade, hover-revealed Clear controls beside the hairline divider, all-Space bottom switcher, collapsible pinned section, tactile `0.985` row press, and zero-clipped shadows.
- **Synchronous Embedded-Surface IME Isolation**: Immediate native IME marked-text discard across Profile switches and overlay session transitions on macOS, with thread-shared `HIMC` focus-ownership guarding on Windows.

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
