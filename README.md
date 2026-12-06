# Zan

Arc-inspired desktop browser built on a prebuilt Chromium (`//chrome`) host and a hot-reloadable UI shell.

## Architecture (Host Inversion)

- `engine/` — Chromium version pin (`engine/VERSION`), patch queue, GN profiles, and build/sync scripts. Never stores Chromium source code in Git.
  - Produces a complete, self-contained prebuilt host (`Zan.app` on macOS, `zan.exe` + `chrome.dll` + `chrome_elf.dll` + `chrome_renderer.dll` on Windows) preserving Chromium's native multi-process launcher, sandbox, Helpers, `BrowserView`, `TabStripModel`, native Split View, and Chrome Extension / Autofill subsystems.
  - Exposes a versioned Mojo bridge exclusively to the privileged sidebar WebUI (never to ordinary web pages).
- `shell/` — Arc UI (Sidebar, Spaces, Split View controls, Command Bar) developed as a hot-reloadable WebUI bundle. Teammates sync the prebuilt host from Cloudflare R2 and iterate on `shell/` with zero Chromium compilation.
- `engine-manifest.json` — Locks the prebuilt host version and per-platform SHA-256 checksums.

## Workflow

1. Pull the prebuilt Zan host locally:
   ```bash
   node engine/scripts/sync-engine.mjs
   ```
2. Iterate on `shell/` against the prebuilt host without compiling Chromium.
3. Rebuild `engine/` only on monthly Chromium updates or host Mojo bridge changes (macOS on `default` / cloud Mac, cleaning `out/` after packaging; Windows on an on-demand GCP VM), then upload artifacts to Cloudflare R2 and update `engine-manifest.json`.
