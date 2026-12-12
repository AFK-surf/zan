# Zan Engine

Prebuilt Chromium (`//chrome`) host built from upstream `chrome` target with a minimal patch queue.

## Layout

- `VERSION` — Single source of truth for the pinned Chromium Stable version (commit SHA recorded in `engine-manifest.json`).
- `gn/` — Minimal GN profiles (`common.gn`, `mac.gn`, `win.gn`) merged via `scripts/gen-args.mjs` and verified with `gn gen --fail-on-unused-args`.
- `scripts/apply-patches.mjs` — Idempotent Chromium M159 patcher (verified cold/2×-idempotent via `node engine/scripts/verify-m159-patches.mjs`) plus overlay files in `engine/overlay/chrome/browser/ui/zan/`.
- `patches/manifest.json` — The declared upstream surface: every Chromium file Zan patches (`upstreamPatches`), reads without writing (`upstreamReadOnly`), reverts from retired hooks (`legacyUnpatch`), overwrites or adds outside Zan-owned overlay directories, and the retired overlay file names. `apply.kind` names the carrier (`node-entry` today, `git-apply` for standard `.patch` files). `scripts/patch-manifest.mjs check` fails any write the manifest does not declare; the patched-file count is reported as a trend, not capped. Offline tests read Zan's hooks through `ui/scripts/patch_sources.py`, so they follow the carrier.
- `scripts/gen-args.mjs` — Merges `common.gn` + platform `.gn` into an `args.gn` file; `--profile <name>` then applies `gn/profiles/<name>.gn` and `gn/profiles/<name>.<mac|win>.gn` line by line (the default profile is byte-identical to the plain merge).
- `overlay/chrome/app/theme/` — Windows identity without patches: `gn/win.gn` points `branding_file_path` at `theme/zan/BRANDING` (version resource of `chrome.exe` / `chrome.dll`: `Zan`, `AFK-surf`), and `theme/chromium/win/chromium.ico` replaces the upstream application icon with a byte-identical copy of `scripts/release/zan.ico`. macOS keeps upstream branding (bundle, framework and helper names derive from it).
- `scripts/package-mac.sh` — Inside-out ad-hoc codesigns `Chromium.app` (Helpers, `Libraries/`, Framework, outer `.app`), verifies with `codesign --verify --deep --strict`, and emits `.tar.gz` + `.sha256`.
- `scripts/sync-engine.mjs` — Stream-downloads the pinned host archive from R2, verifies SHA-256, and atomically switches `.engine/`.
- `scripts/engine-build-id.mjs` — Build record of a host (`describe --platform <p> --artifact-sha256 <hex> [--commit <rev>] [--source receipt|backfill]`) and `checkRecord`, the one check of a record: its artifact, platform, Chromium pin, allowed `gnProfile`, digest version (`schemaVersion`; `DIGESTS[1]` is frozen) and every git-derived field. `engineInputs(platform)` lists the repository paths that can change that platform's compiled host.
- `scripts/engine-drift.mjs` — Checks each artifact's record (with `--baseline <rev>`, also that a published artifact's record was not changed, dropped or rebound) and lists the platform's engine inputs and Chromium pin changed since the recorded build commit. Runs in CI's always-running `changes` job and in release `resolve-version`; drift is reported, never blocking.

## Build provenance

Every artifact in `engine-manifest.json` carries a `build` record (`engine-build-id.mjs describe`) naming the commit the host was compiled from. The packagers copy it into `zan-version.json` as `engineBuild` (`null` for an override host).

A record says which sources a build was given. It does not measure the binary.
- `source: "receipt"` is written by the build job for the artifact it produced.
- `source: "backfill"` is reconstructed afterwards from the build run's evidence, and is the only kind that may be added to an artifact already published.

A published artifact (same `sha256`) keeps its record exactly: CI rejects a change that rewrites, drops or rebinds it.

Record the commit that was actually built, even a pull request head that main later received by rebase: `zanTree` matches the rebased commit, and `--fetch` fetches an off-main `zanCommit`. A new input to the patch applier gets a new `DIGESTS` version, so published records keep verifying. An artifact without a record is reported as unverified, never as current.

`0.4.9-m160.0.8195.19` win32-x64 is a backfill from its GCP run (`ac887be`, whose uploaded patch bundle hashes to the recorded `overlayDigest` and `apply-patches.mjs` blob). Its darwin-arm64 build commit was not recorded, so that host stays unverified until the next macOS engine build.

## Platform Build Requirements

- **macOS (`darwin-arm64`)**: Requires Xcode + Metal Toolchain (`xcodebuild -downloadComponent MetalToolchain`). Official SDK is `27.0` (`is_official_build = false` allows newer Xcode SDKs such as `27.2` with `treat_warnings_as_errors = false`). Package with `scripts/package-mac.sh` to preserve Framework version directories, symlinks, Helper `.app` bundles, and valid ad-hoc signatures; delete `out/` after packaging and verification.
- **Windows (`win32-x64`)**: Visual Studio 2026 (`>= 18.0.0`, C++ Desktop + ATL/MFC) installed to `C:\Program Files\Microsoft Visual Studio\18\BuildTools` (or set `vs2026_install`), Windows SDK `10.0.28000`, Debugging Tools `>= 10.0.26100.3323`. Set `DEPOT_TOOLS_WIN_TOOLCHAIN=0`, enable `git config --global core.longpaths true`, exclude checkout dir from Defender. Package from upstream release layout (`chrome.exe`, `chrome.dll`, `chrome_elf.dll`, `.pak`, ICU, ANGLE).
- **Symbols**: there are two GN profiles.
  - `default`, with `symbol_level = 0`, builds the published hosts and the warm tree the PR compile gate uses. Symbols change neither whether code compiles nor whether it links, so the gate stays fast.
  - `release` (`gen-args.mjs <mac|win> out/Release/args.gn --profile release`) sets `symbol_level = 1` and, on macOS, `enable_dsyms = true` (stripping stays on). It is for crash-symbolized releases: archive `.pdb` / `.dSYM` apart from the package and record them in the artifact's `symbolsUrl`.

  Switching a tree between profiles changes every object's flags, which means a full rebuild (about 97 min cold on Windows `c2d-highcpu-32`). Keep one warm snapshot per profile, and bake the `release` one at the next Chromium version bump, which is a cold build anyway. A host's build record names its profile (`gnProfile`, `gnArgsSha256`), and drift counts that profile's files as the host's inputs.
