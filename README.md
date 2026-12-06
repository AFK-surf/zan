# Zan

Arc-inspired desktop browser built on a prebuilt Chromium (`//chrome`) engine base and an independent UI shell.

## Structure

- `engine/` — Chromium version pin, patch queue, pure C ABI bridge (`zan_engine.h`), GN build profiles, and packaging/sync scripts. Never stores Chromium source code in Git.
- `shell/` — Independent UI shell (Sidebar, Spaces, Split View, Command Bar) that links against prebuilt engine artifacts pulled from R2.
- `engine-manifest.json` — Locks the prebuilt engine version and per-platform SHA-256 checksums for zero-build local development.

## Workflow

1. Pull prebuilt engine artifacts locally:
   ```bash
   node engine/scripts/sync-engine.mjs
   ```
2. Develop and iterate in `shell/` without compiling Chromium.
3. Rebuild `engine/` only on monthly Chromium updates or `zan_engine.h` bridge changes (macOS on M-series build host / Scaleway; Windows on on-demand GCP VM), then upload artifacts to Cloudflare R2 and update `engine-manifest.json`.
