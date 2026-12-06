# Zan Engine

Prebuilt Chromium (`//chrome`) host built from upstream `chrome` target with a minimal patch queue.

## Layout

- `VERSION` — Single source of truth for the pinned Chromium Stable version (commit SHA recorded in `engine-manifest.json`).
- `gn/` — Minimal GN profiles (`common.gn`, `mac.gn`, `win.gn`) merged via `scripts/gen-args.mjs` and verified with `gn gen --fail-on-unused-args`.
- `patches/` — Ordered patch queue applied cleanly on top of upstream Chromium `src/`.
- `scripts/gen-args.mjs` — Merges `common.gn` + platform `.gn` into an `args.gn` file.
- `scripts/sync-engine.mjs` — Stream-downloads the pinned host archive from R2, verifies SHA-256, and atomically switches `.engine/`.

## Platform Build Requirements (M159)

- **macOS (`darwin-arm64`)**: Official SDK is `27.0` (`is_official_build = false` allows newer Xcode SDKs such as `27.2` with `treat_warnings_as_errors = false`). Preserve Framework version directories, symlinks, Helper `.app` bundles, `librenderer.dylib`, and per-helper entitlements; sign inside-out; delete `out/` after packaging and verification.
- **Windows (`win32-x64`)**: Visual Studio 2026 (`>= 18.0.0`, C++ Desktop + ATL/MFC), Windows SDK `10.0.28000.2270`, Debugging Tools `>= 10.0.26100.3323`. Set `DEPOT_TOOLS_WIN_TOOLCHAIN=0`, enable `git config --global core.longpaths true`, exclude checkout dir from Defender. Package from upstream release layout (`chrome.exe`, `chrome.dll`, `chrome_elf.dll`, `chrome_renderer.dll`, `.pak`, ICU, ANGLE).
- **Symbols**: Step 1 PoC uses `symbol_level = 0` for fast build verification. For crash-symbolized team releases, build with `symbol_level = 1` and archive `.dSYM` / `.pdb` separately.
