# Zan

Arc-inspired desktop browser built on a prebuilt Chromium M159 (`//chrome`) host and a hot-reloadable WebUI shell.

## Quick Start (Zero Chromium Compilation)

Prerequisites: **Node.js 20+** (macOS Apple Silicon or Windows x64).

```bash
git clone git@github.com:AFK-surf/zan.git
cd zan
node shell/scripts/dev.mjs
```

`dev.mjs` automatically:
1. Syncs the pinned prebuilt Chromium host from Cloudflare R2 (`engine-manifest.json`, ~185–210 MB, SHA-256 verified, ~10–15s on first run, cached in `.engine/`).
2. Launches Zan with `--zan-shell-dir=shell/public` and an isolated dev profile (`.zan-dev-profile/`).
3. Lets you edit `shell/public/*` (or build any Vite/React/Svelte bundle into a directory) and click **⚡** (or call `window.zan.reloadShell()`) for instant UI hot reload without restarting Chromium.

You can point `--shell-dir` at any local build output:

```bash
node shell/scripts/dev.mjs --shell-dir ./path/to/dist
```

## Architecture

- `engine/` — Chromium version pin (`engine/VERSION`), minimal C++ overlay (`engine/overlay/chrome/browser/ui/zan/`), idempotent patcher (`engine/scripts/apply-patches.mjs`), GN profile generator (`engine/scripts/gen-args.mjs`), and R2 sync (`engine/scripts/sync-engine.mjs`). Chromium source is never committed to Git.
  - Preserves Chromium's native multi-process launcher, sandbox, Helpers, `BrowserView`, `TabStripModel`, native M159 Split View, `ExtensionsToolbarDesktop` (full Chrome Extension MV3 support), and Autofill anchors.
  - Keeps custom C++ logic primarily in `engine/overlay/chrome/browser/ui/zan/` alongside an idempotent patcher (`engine/scripts/apply-patches.mjs`, budgeted to ≤ 22 upstream Chromium files and verifiable cold/2×-idempotent via `node engine/scripts/verify-m159-patches.mjs`) so incremental host rebuilds stay ~1 min on macOS and ~4 min on ephemeral GCP Windows snapshots.
  - Mounts `chrome://zan-shell.top-chrome/` inside `VerticalTabStripRegionView` (plus window-level `ZanOverlayWidget` and `ZanPeekWidget`) and gates all host control via `ZanShellWebContentsTag` (`WebContentsUserData`). Ordinary tabs navigating to that URL receive `"host_unavailable"` with zero tab-strip observation or control.
- `shell/` — Hot-reloadable Arc UI starter (`shell/public/`, TypeScript host contract `shell/host-api.d.ts`, `shell/scripts/dev.mjs`, real-engine E2E harness `shell/scripts/e2e-real-engine.mjs`, `shell/README.md`).
- `AGENTS.md` — Repository development, patch-budget, review, and release rules.
- `engine-manifest.json` — Locks the prebuilt host version and per-platform SHA-256 checksums.

## Host API (`window.zan`, Protocol v1)

Full TypeScript definitions live in [`shell/host-api.d.ts`](./shell/host-api.d.ts):

- `connect()` → `{ hostProtocol, chromiumVersion, shellDir, capabilities }`
- `getSnapshot()` / `on("snapshot", cb)` → live tabs (`id`, `index`, `title`, `url`, `pinned`, `active`, `loading`, `splitId`), `activeTabId`, `sidebar` (`collapsed`, `width`, `captionInset`)
- `activateTab(id)`, `createTab(url?)`, `closeTab(id)`, `moveTab(id, toIndex)`, `setTabPinned(id, pinned)`
- `toggleSplit(id)` — M159 native 2-pane Split View
- `navigate(url, id?)`, `executeCommand(cmd)`, `setSidebarCollapsed(collapsed)`, `reloadShell()`

## Release Packaging (macOS DMG & Windows One-Click Installer)

Build standalone double-clickable installers directly from the pinned R2 Chromium host and built `shell/public` (zero Chromium compilation):

```bash
# macOS arm64 (Zan.app + drag-to-Applications .dmg + .tar.gz + SHA-256)
# Optional AFK Developer ID signing & notarization (source so ZAN_MACOS_* exports reach package-mac.mjs):
#   KEYCHAIN_PASSWORD_AFK=... source scripts/release/configure-afk-signing.sh
node scripts/release/package-mac.mjs --version 0.3.0

# Windows x64 (one-click NSIS Zan-Setup-<ver>-win32-x64.exe + portable .zip + SHA-256)
node scripts/release/package-win.mjs --version 0.3.0
```

Tagging `v*` or running **Actions → Release Zan** builds and publishes macOS arm64 (signed & notarized via AFK's Mac Studio `tartelet` runner when `KEYCHAIN_PASSWORD_AFK` is configured) and Windows x64 (`Zan-Setup-*.exe` + portable `.zip`) to GitHub Releases with `SHA256SUMS.txt`.

## Website (`site/`)

`site/` is the zero-build, single-screen download page (macOS and Windows buttons only), deployed to Cloudflare Pages by `.github/workflows/pages.yml` on changes to `site/**` (or manually). Set the repo secrets `CLOUDFLARE_API_TOKEN` and `CLOUDFLARE_ACCOUNT_ID` (and optionally the variable `CF_PAGES_PROJECT`, default `zan-browser`); without them the workflow only runs `node scripts/site/check.mjs`.

- Download buttons point at `releases/latest`. To link exact assets, edit `site/downloads.json` (`version`, `macos.url`, `windows.url`); the page reads it at load time.
- Local preview: `npx wrangler pages dev site` or any static server rooted at `site/`.

## Rebuilding the Engine (Maintainers Only)

Only needed when changing `engine/overlay/` C++ bridge code or bumping `engine/VERSION`:

- **macOS arm64**: Apply `node engine/scripts/apply-patches.mjs <chromium/src>`, run `autoninja -C out/Release chrome`, package with `engine/scripts/package-mac.sh`, upload to R2 `zan-engine`, and update `engine-manifest.json`.
- **Windows x64**: Boot an ephemeral `c2d-highcpu-32` VM from the warm GCP snapshot `zan-win-m159-warm-v1`, apply `apply-patches.mjs`, run `autoninja -C out\Release chrome`, upload zip to R2, and destroy the VM + temp disk.
