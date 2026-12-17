# Zan Architecture & Chromium Host Integration

Zan separates the **browser engine** from the **browser interface**:

- **Chromium Host (`engine/`)** — a prebuilt upstream `//chrome` binary with a small, manifest-checked patch queue and C++ overlay. It owns web rendering, V8, multi-process sandboxing, Chrome Web Store MV3 extensions, Passkeys, Autofill, and DevTools.
- **Native GPU UI Shell (`ui/`)** — native UI written in [Pion](https://github.com/AFK-surf/pion) and [Invar](https://github.com/AFK-surf/invar). On macOS the browser loads `libzan_remote.dylib` for input and frame encoding. Only the GPU process loads `libzan_invar_gpu.dylib` for Metal replay. Windows uses `zan_invar_shell.dll`. The UI renders Zan's vertical sidebar, compact top bar, Command Bar, Settings, Empty NTP, Peek rail/header, toasts, context menus, and drag cards directly on Metal / D3D11 with zero WebUI or React overhead.
- **Updater & Packaging (`updater/`, `installer/`, `scripts/release/`)** — combines the pinned prebuilt Chromium host from `.engine/` with a freshly built UI library and the Pion updater/installer into signed macOS and Windows distributions.

Because the host and UI shell communicate across a versioned C ABI (`ZAN_INVAR_ABI_VERSION = 1`), UI and updater PRs iterate in minutes without ever compiling Chromium. Chromium host builds only run when `engine/` patches, overlays, GN args, or `engine/VERSION` change.

---

## 1. Runtime Architecture (Host + Native GPU Shell)

```mermaid
flowchart TB
  subgraph Host["Prebuilt Chromium Host (//chrome)"]
    Launcher["Native Launcher (ZanLauncher / zan.cmd)"]
    BrowserMain["Browser Process (BrowserView + MultiContentsView)"]
    WebPanes["WebContents Panes (Tabs, Split View, Peek WebView)"]
    Bridge["Zan C++ Overlay (zan_window_bridge, zan_shared_store, zan_hooks)"]
    Loader["ZanInvarLoader (dlopen / LoadLibrary, never unloaded)"]
    PlatformMount["Platform Native View Mount (zan_invar_view_mac.mm / zan_invar_view_win.cc / zan_invar_texture_view_win.cc)"]
    SubProcs["Chromium Subprocesses (Renderer, GPU, Network, Utility)"]
  end

  subgraph ABI["Versioned C ABI Boundary (zan_invar_abi.h · v1)"]
    Cap["zan_invar_capabilities() Bitmask"]
    VTable["ZanInvarHostVtable (invoke_json, state & lifecycle callbacks)"]
    SurfaceOps["Surface Attach / Detach / Snapshot / Present Calls"]
  end

  subgraph Shell["Native GPU UI Shell (macOS remote host + GPU / zan_invar_shell.dll)"]
    PionRuntime["Pion + Invar Reactive UI Runtime (zan_shell + shell_ui)"]
    Surfaces["7 Native GPU Surfaces (sidebar, overlay, ntp, toast, context_menu, peek_rail, drag_card)"]
    GpuRender["Native GPU Renderer (Metal on macOS / D3D11 on Windows)"]
  end

  Launcher --> BrowserMain
  BrowserMain --> WebPanes
  BrowserMain --> SubProcs
  BrowserMain <--> Bridge
  Bridge --> Loader
  Loader --> Cap
  Bridge <--> VTable
  PlatformMount <--> SurfaceOps
  Cap --> PionRuntime
  VTable <--> PionRuntime
  SurfaceOps <--> PionRuntime
  PionRuntime --> Surfaces
  Surfaces --> GpuRender
```

### Runtime Invariants (`engine/overlay/chrome/browser/ui/zan/zan_invar_abi.h`)

- **Main-thread boundary**: Every exported C ABI function and host vtable callback runs strictly on Chromium's Browser UI/main thread.
- **Borrowed pointers**: `const char*` and `const ZanInvarRect*` arguments are valid only for the synchronous duration of the call; callees copy any retained data.
- **Process lifetime**: `ZanInvarLoader` never unloads (`dlclose` / `FreeLibrary`) the UI shared library during the browser process lifetime.
- **Detach ordering**: The host detaches each native view from its Views container (`NativeViewHost::Detach()`) before calling `zan_invar_detach(surface_id)`.
- **Forward-compatible capabilities**: The host queries `zan_invar_capabilities()` (e.g. `ZAN_INVAR_CAP_OVERLAY_DELTA`, `ZAN_INVAR_CAP_PRESENTED`, `ZAN_INVAR_CAP_PEEK_RAIL`, `ZAN_INVAR_CAP_DRAG_CARD`, `ZAN_INVAR_CAP_EMPTY_NTP`, `ZAN_INVAR_CAP_FRAME_DEMAND`, `ZAN_INVAR_CAP_PEEK_HEADER`) so a prebuilt host safely adapts to older or newer shell libraries.

### Startup & Interaction Lifecycle

```mermaid
sequenceDiagram
  participant L as Native Launcher
  participant C as Chromium Host (//chrome)
  participant B as Zan Overlay (Bridge & Loader)
  participant S as Native GPU Shell (Invar)

  L->>C: Launch with dedicated Zan user-data-dir
  C->>B: Initialize BrowserView & MultiContentsView
  B->>S: dlopen/LoadLibrary + zan_invar_capabilities()
  B->>S: Register ZanInvarHostVtable (invoke_json, callbacks)
  B->>S: Attach native surfaces (sidebar, overlay, ntp, ...)
  loop State updates & user interaction
    B->>S: Push tab/space/theme/download snapshots
    S->>S: Reactive layout & Metal/D3D11 frame render
    S->>B: invoke_json(req_id, method, payload)
    B->>C: Execute tab/space/command/navigation action
  end
```

---

## 2. Chromium Patch Queue & Overlay Boundary

Zan never commits Chromium source code to Git. All engine changes live in `engine/` and are applied mechanically onto a clean upstream checkout pinned by `engine/VERSION` (currently Chromium `160.0.8195.19`) and `engine-manifest.json` (`chromiumCommit`).

```mermaid
flowchart LR
  Upstream["Upstream Chromium Checkout (pinned commit in engine-manifest.json)"]
  Patches["engine/patches/*.patch (10 domain patches)"]
  Manifest["engine/patches/manifest.json (declared write surface)"]
  Overlay["engine/overlay/ (chrome/browser/ui/zan/ + Win branding/icon)"]
  Gn["engine/gn/ (common.gn + mac.gn / win.gn + profiles/)"]

  Applier["node engine/scripts/patch-manifest.mjs apply"]
  GenArgs["node engine/scripts/gen-args.mjs"]
  PatchedTree["Patched Chromium Tree (ready for gn gen / gn check / autoninja)"]

  Upstream --> Applier
  Patches --> Applier
  Manifest --> Applier
  Overlay --> Applier
  Applier --> PatchedTree
  Gn --> GenArgs
  GenArgs --> PatchedTree
```

- **Atomic idempotent apply**: `patch-manifest.mjs apply --src <chromium/src> --repo <zan>` verifies every patch target against the pinned pre-image or post-image hash in a scratch directory before writing anything, then syncs `engine/overlay/`. Running it twice is a no-op.
- **Manifest enforcement**: `patch-manifest.mjs check` and `cold-check` reject undeclared writes to upstream files.
- **GN profiles**: `gen-args.mjs` merges `common.gn` + `<mac|win>.gn` (plus optional `--profile release` for `symbol_level = 1` / `.dSYM` / `.pdb`). Refuses to overwrite an existing `args.gn` with a different hash unless `--force` is passed so warm trees are not accidentally invalidated.
- **Windows-specific GN settings (`engine/gn/win.gn`)**:
  - `branding_file_path = "//chrome/app/theme/zan/BRANDING"` stamps `Zan` version metadata without patching upstream branding files.
  - `enable_separate_renderer_binary = false` keeps a single renderer inside `chrome.dll` instead of duplicating `chrome_renderer.dll` (~244 MB unpacked).
- **macOS-specific GN settings (`engine/gn/mac.gn`)**:
  - `enable_stripping = true` strips local symbols from the framework (reducing size by ~176 MB while keeping `is_official_build = false`).

---

## 3. Building the Chromium Host

```mermaid
flowchart LR
  subgraph Prep["1. Prepare Patched Tree"]
    Apply["patch-manifest.mjs apply"]
    Args["gen-args.mjs mac|win out/Release/args.gn"]
    GnCheck["gn gen + gn check //chrome/browser/ui/zan:*"]
    Apply --> Args --> GnCheck
  end

  subgraph Compile["2. Compile //chrome"]
    MacBuild["macOS arm64 Native (Xcode + MetalToolchain, autoninja chrome)"]
    WinCross["Windows x64 (Native MSVC/clang-cl OR Linux x64 Cross-Compile + casefold WinSDK)"]
  end

  subgraph Pack["3. Package, Prove & Diff"]
    MacPkg["engine/scripts/package-mac.sh (.tar.gz + ad-hoc deep sign)"]
    WinPkg["Host Archive (.zip incl. chrome.exe/dll, pak, ICU, ANGLE, snapshot_blob.bin)"]
    Receipt["engine-build-id.mjs describe (schemaVersion 2 provenance receipt)"]
    Delta["build-engine-delta.mjs (.zdelta + zan-release-tool apply-delta roundtrip)"]
  end

  GnCheck --> MacBuild --> MacPkg --> Receipt
  GnCheck --> WinCross --> WinPkg --> Receipt
  Receipt --> Delta
```

### macOS (`darwin-arm64`)

1. **Prerequisites**: Apple Silicon Mac, Xcode + Metal Toolchain (`xcodebuild -downloadComponent MetalToolchain`), `depot_tools`, Node.js 24+.
2. **Apply patches & generate GN args**:
   ```bash
   node engine/scripts/patch-manifest.mjs apply --src "$CHROMIUM_SRC" --repo .
   node engine/scripts/gen-args.mjs mac "$CHROMIUM_SRC/out/Release/args.gn"
   ```
3. **Verify & compile**:
   ```bash
   (cd "$CHROMIUM_SRC" && gn gen out/Release && gn check out/Release '//chrome/browser/ui/zan:*')
   (cd "$CHROMIUM_SRC" && autoninja -C out/Release chrome)
   ```
   > **Warm-tree note**: Chromium's `build/config/mac/BUILD.gn` embeds `CR_XCODE_BUILD` into compiler flags. Upgrading Xcode on a build host invalidates cached objects and triggers a full rebuild (~45k–60k steps) to refresh the warm tree.
4. **Package host archive**:
   ```bash
   bash engine/scripts/package-mac.sh \
     "$CHROMIUM_SRC/out/Release/Chromium.app" \
     dist/host \
     "$(cat engine/VERSION)"
   ```
   `package-mac.sh` signs inside-out (Helpers, `Libraries/`, `XPCServices/`, Framework, outer `.app`), checks `codesign --verify --deep --strict`, and emits `zan-host-<version>-darwin-arm64.tar.gz` (published to R2 as `zan-engine-<engineVersion>-darwin-arm64.tar.gz`).

### Windows (`win32-x64`)

Two equivalent build setups produce the `win32-x64` host archive:

- **Option A — Linux x64 → Windows x64 cross-compilation (recommended for fast, low-cost cloud builds)**:
  - Runs upstream Chromium's `clang-cl` + `lld-link` cross toolchain on high-core Linux x64 Spot VMs using a warm disk snapshot containing the Chromium checkout and an ext4 `casefold` (case-insensitive) mount of the official Windows SDK (`10.0.28000.0`) + Visual Studio BuildTools headers/libs.
  - Cold build takes ~49 min on 56 vCPU; incremental host rebuilds from a warm snapshot take ~1–8 min depending on touched headers.
  - **V8 snapshot packaging note**: Linux cross-builds emit `snapshot_blob.bin` instead of `v8_context_snapshot.bin`. Host packaging manifests must accept and include `snapshot_blob.bin` alongside `chrome.exe`, `chrome.dll`, `chrome_elf.dll`, `icudtl.dat`, `resources.pak`, `chrome_*.pak`, `locales/`, and ANGLE/DXIL DLLs.
- **Option B — Native Windows x64**:
  - Visual Studio 2026 (`>= 18.0.0`, C++ Desktop + ATL/MFC), Windows SDK `10.0.28000`, Debugging Tools (`>= 10.0.26100.3323`), `DEPOT_TOOLS_WIN_TOOLCHAIN=0`, `git config --global core.longpaths true`.
  - Apply patches, run `node engine/scripts/gen-args.mjs win "$CHROMIUM_SRC/out/Release/args.gn"`, then `gn gen`, `gn check //chrome/browser/ui/zan:*`, and `autoninja -C out/Release chrome`.

### Build Provenance & Incremental `.zdelta` Patches

1. **Generate the provenance receipt**:
   ```bash
   node engine/scripts/engine-build-id.mjs describe \
     --platform darwin-arm64 \
     --commit HEAD \
     --artifact-sha256 "<sha256-of-archive>"
   ```
   This produces the `schemaVersion: 2` `build` record (`zanCommit`, `zanTree`, `chromiumCommit`, `overlayDigest`, `patchDigest`, `gnProfile`, `gnArgsSha256`, `artifactSha256`) stored in `engine-manifest.json` and audited on every PR by `engine/scripts/engine-drift.mjs`.
2. **Generate & roundtrip-verify `.zdelta` against the previous host**:
   ```bash
   node engine/scripts/build-engine-delta.mjs \
     --from-dir /tmp/prev-host-tree \
     --to-dir   /tmp/new-host-tree \
     --platform darwin-arm64 \
     --from-version "<prev-engineVersion>" \
     --to-version   "<new-engineVersion>" \
     --out dist/darwin-arm64-from-<prev-engineVersion>.zdelta
   ```
   Then verify `zan-release-tool apply-delta --old-dir /tmp/prev-host-tree --delta <zdelta> --out-dir /tmp/restored --expected-tree-sha256 <toTreeSha256>` before uploading.

---

## 4. Integrating the Prebuilt Host into Dev, CI & Releases

Once the host archives and `.zdelta` patches are uploaded to the R2 engine bucket and pinned in `engine-manifest.json`, every downstream developer machine, CI job, and release packager consumes them without touching Chromium source:

```mermaid
flowchart TD
  Manifest["engine-manifest.json (pinned engineVersion, SHA-256, treeSha256, build receipt, deltas)"]
  R2["R2 Engine Bucket (full .tar.gz / .zip + .zdelta patches)"]
  Sync["node engine/scripts/sync-engine.mjs"]
  Cache[".engine/<engineVersion>/<platform>/ (verified local host cache)"]

  UI["ui/ (Pion + Invar -> macOS remote host + GPU / zan_invar_shell.dll)"]
  Updater["updater/ & installer/ (Pion zan-updater, zan-setup, ZanLauncher)"]

  PackMac["scripts/release/package-mac.mjs"]
  PackWin["scripts/release/package-win.mjs"]

  OutMac["Zan.app + DMG + .tar.gz (Developer ID signed & notarized, zan-version.json)"]
  OutWin["Zan-<ver>-win32-x64.zip + Zan-Setup-<ver>-win32-x64.exe (Authenticode signed, ZANSFX02 / NSIS)"]
  ReleaseR2["Release R2 + Ed25519-signed latest.json (full + .zdelta end-user auto-updates)"]

  Manifest --> Sync
  R2 --> Sync
  Sync --> Cache

  Cache --> PackMac
  UI --> PackMac
  Updater --> PackMac

  Cache --> PackWin
  UI --> PackWin
  Updater --> PackWin

  PackMac --> OutMac --> ReleaseR2
  PackWin --> OutWin --> ReleaseR2
```

### How Each Layer Connects

| Stage | Command / Entry Point | What Happens |
|---|---|---|
| **Fetch / upgrade host cache** | `node engine/scripts/sync-engine.mjs --platform <darwin-arm64\|win32-x64>` | Checks `.engine/`; if an earlier `fromTreeSha256` matches a `.zdelta`, downloads only the small delta (~10–20 MB) instead of the ~170–220 MB full archive, verifies SHA-256 + `treeSha256`, and atomically activates `.engine/`. |
| **Build native GPU UI** | `bash ui/scripts/verify-native-ui.sh` | Compiles `zan_shell` + `shell_ui` with pinned Pion & Invar (`ui/deps.env`), runs unit/snapshot/leak tests, and outputs `ui/out/libzan_remote.dylib` and `ui/out/libzan_invar_gpu.dylib` or `ui/out/zan_invar_shell.dll`. |
| **Test local UI against pinned host** | `python3 ui/scripts/real_browser/profiles.py --ui ui/out/$(python3 ui/scripts/real_browser/mac_candidate.py)` on macOS | The current 0.5.3 engine pin still needs its local test ABI. Remote engines use a disposable copy with the candidate UI and GPU libraries in Frameworks. Windows uses `--zan-invar-lib=<path-to-dll>`. |
| **Package macOS app** | `node scripts/release/package-mac.mjs` | Combines `.engine/` host + `Contents/Frameworks/libzan_remote.dylib` + `Contents/Frameworks/libzan_invar_gpu.dylib` + native arm64 `ZanLauncher` + `zan-version.json` (`engineBuild` receipt), signs inside-out with scoped entitlements, optionally notarizes & staples DMG. |
| **Package Windows app** | `node scripts/release/package-win.mjs` | Combines `.engine/` host + `zan_invar_shell.dll` alongside `chrome.exe` + Pion updater/installers (`zan-setup` ZANSFX02 or NSIS) + `zan-version.json`, Authenticode-signs payload & installer when configured. |
| **Test an unpublished host locally** | Pass `--chromium-dir <path>` to `package-mac.mjs` / `package-win.mjs` | Packages directly from a local `out/Release` build without needing R2 upload first (`engineBuild` is marked `null` for override hosts). |
| **End-user auto-update** | `updater/` (`zan-updater`) + `scripts/release/publish-r2-release.mjs` | Verifies Ed25519 signature on `latest.json`, checks SHA-256 & byte size, applies `.zdelta` binary patches or full archives cleanly across releases. |

### Further Reading

- [`engine/README.md`](../engine/README.md) — Detailed patch-manifest workflow, `engine-drift.mjs`, and build provenance schema rules.
- [`engine/gcp/README.md`](../engine/gcp/README.md) — Ephemeral cloud VM compile gate architecture and security boundary.
