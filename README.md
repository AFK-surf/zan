# Zan

Arc-inspired desktop browser built on Chromium M159 (`//chrome`) and a 100% **Pion + Invar native GPU UI** (zero React / WebUI).

## Quick Start & Local Verification

Prerequisites: **Clang/C++20**, **Go 1.25+**, and the pinned **Pion** toolchain (`ui/deps.env`; macOS Apple Silicon or Windows x64).

> Build-script note: `ui/` builds need **zero Node.js**; legacy Chromium patch/release scripts and offline test harnesses currently use **Node.js 24 LTS** and **Python 3** while being consolidated into Go.

```bash
git clone git@github.com:AFK-surf/zan.git
cd zan

# 1. Fetch pinned Invar dependency (ui/deps.env)
bash ui/scripts/fetch-deps.sh

# 2. Run offline C++20/Python suites, Pion UI tests, build native GPU cdylib, and run AppKit smoke (macOS)
bash ui/scripts/verify-native-ui.sh

# 3. Verify real Chromium M159 native GPU boot (zero --zan-invar-ui flag, 0 legacy WebUI targets)
node engine/scripts/e2e-real-engine.mjs \
  --chromium-bin /path/to/Chromium \
  --invar-lib ui/out/libzan_invar_shell.dylib
```

## Architecture

- `ui/` — 100% Pion + Invar native GPU browser UI (`ui/packages/zan_shell`, self-contained MIT `ui/packages/shell_ui` & `ui/packages/proto`, pinned dependency manifest `ui/deps.env`, and `ui/scripts/verify-native-ui.sh`). Compiles to `libzan_invar_shell.dylib` (macOS arm64) and `zan_invar_shell.dll` (Windows x64) embedded directly inside Chromium's `BrowserView`.
- `installer/` — Standalone Pion + Invar D3D11 Windows single-file installer UI (`installer/ui`, packed into `ZANSFX02` with Go `updater/cmd/zan-setup`).
- `engine/` — Chromium version pin (`engine/VERSION`), minimal C++ overlay (`engine/overlay/chrome/browser/ui/zan/`), idempotent patcher (`engine/scripts/apply-patches.mjs`, budgeted to ≤ 24 upstream Chromium files — currently 21/24 — and verifiable cold/2×-idempotent via `node engine/scripts/verify-m159-patches.mjs`), real-engine E2E (`engine/scripts/e2e-real-engine.mjs`), GN profile generator (`engine/scripts/gen-args.mjs`), and R2 sync (`engine/scripts/sync-engine.mjs`). Chromium source is never committed to Git.
  - Preserves Chromium's native multi-process launcher, sandbox, Helpers, `BrowserView`, `TabStripModel`, native M159 Split View, `ExtensionsToolbarDesktop` (full Chrome Extension MV3 support), and Autofill anchors.
  - Mounts `ZanShellView` (`views::View` + `ZanInvarSidebar`) inside `VerticalTabStripRegionView` alongside window-level `ZanOverlayWidget` (Command Palette, Omnibox, Tab Search, Settings) and `ZanPeekWidget`. Fails open to Chromium's native top toolbar if the native GPU library is unavailable.
- `updater/` — Go auto-updater (`zan-updater`), Windows native launcher (`ZanLauncher.exe`), and `ZANSFX02` single-file installer (`zan-setup`).
- `AGENTS.md` — Repository development, patch-budget, review, and release rules.
- `engine-manifest.json` — Locks the prebuilt host version, `appVersion`, and per-platform SHA-256 checksums.

## Release Packaging (macOS DMG & Windows Installer)

Build standalone double-clickable installers from a Stage 3C+ Chromium M159 host and built Pion + Invar native GPU library (`libzan_invar_shell.dylib` / `zan_invar_shell.dll`):

```bash
# macOS arm64 (Zan.app + drag-to-Applications .dmg + .tar.gz + SHA-256)
# Optional AFK Developer ID signing & notarization (source so ZAN_MACOS_* exports reach package-mac.mjs):
#   KEYCHAIN_PASSWORD_AFK=... source scripts/release/configure-afk-signing.sh
node scripts/release/package-mac.mjs --version 0.3.4 --chromium-app /path/to/Chromium.app --invar-lib ui/out/libzan_invar_shell.dylib

# Windows x64 (NSIS LZMA or ZANSFX02 single-file installer + portable .zip + SHA-256)
node scripts/release/package-win.mjs --version 0.3.4 --chromium-dir /path/to/chrome-win --invar-lib ui/out/zan_invar_shell.dll
```

Tagging `v*` or running **Actions → Release Zan** builds and publishes macOS arm64 (signed & notarized when `KEYCHAIN_PASSWORD_AFK` is configured) and Windows x64 (`Zan-Setup-*.exe` + portable `.zip`) to GitHub Releases with `SHA256SUMS.txt`.

## Website (`site/`)

`site/` is the zero-build, single-screen download page (macOS and Windows buttons only), deployed to Cloudflare Pages by `.github/workflows/pages.yml` on changes to `site/**` (or manually). Set the repo secrets `CLOUDFLARE_API_TOKEN` and `CLOUDFLARE_ACCOUNT_ID` (and optionally the variable `CF_PAGES_PROJECT`, default `zan-browser`); without them the workflow only runs `node scripts/site/check.mjs`.

- Download buttons point at `releases/latest`. To link exact assets, edit `site/downloads.json` (`version`, `macos.url`, `windows.url`); the page reads it at load time.
- Local preview: `npx wrangler pages dev site` or any static server rooted at `site/`.

## Rebuilding the Engine (Maintainers Only)

Only needed when changing `engine/overlay/` C++ bridge code or bumping `engine/VERSION`:

- **macOS arm64**: Apply `node engine/scripts/apply-patches.mjs <chromium/src>`, run `autoninja -C out/Release chrome`, package with `engine/scripts/package-mac.sh`, upload to R2 `zan-engine`, and update `engine-manifest.json`.
- **Windows x64**: Boot an ephemeral `c2d-highcpu-32` VM from the warm GCP snapshot `zan-win-m159-warm-v1`, apply `apply-patches.mjs` (automatically prunes retired overlay files and unpatches legacy WebUI hooks), run `autoninja -C out\Release chrome`, upload zip to R2, and destroy the VM + temp disk.

## Code signing policy

Free code signing provided by [SignPath.io](https://signpath.io/), certificate by [SignPath Foundation](https://signpath.org/). See [CODE_SIGNING_POLICY.md](CODE_SIGNING_POLICY.md) for team roles, build provenance, and privacy terms.

## License

MIT — see [LICENSE](LICENSE).
