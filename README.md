# Zan

An open-source desktop browser inspired by [Arc](https://arc.net) and [Zen Browser](https://zen-browser.app), built on Chromium (`//chrome`) with a native GPU interface written in [Pion](https://github.com/AFK-surf/pion) and [Invar](https://github.com/AFK-surf/invar).

## Download & Release Notes

- Download **macOS (Apple Silicon, signed & notarized DMG)** or **Windows (x64, Authenticode-signed ZANSFX02 installer)** from [zan-surf.pages.dev](https://zan-surf.pages.dev).
- See what changed in every release in [CHANGELOG.md](CHANGELOG.md) or on [zan-surf.pages.dev/changelog](https://zan-surf.pages.dev/changelog).

## Highlights

- **Native GPU UI**: Vertical sidebar, compact auto-hide mode, Spaces, Split View, Command Palette, and Settings rendered directly on Metal / D3D11 with zero WebUI or React overhead.
- **Full Chromium compatibility**: Built directly on upstream `//chrome` with native multi-process sandboxing, Chrome Web Store MV3 extensions, Passkeys, and Autofill.
- **Verified incremental updates**: Ed25519-signed update manifests (`latest.json`) with SHA-256 and size verification for full update archives and `.zdelta` binary patches on macOS and Windows.

## Architecture & Chromium Host

Zan decouples the **prebuilt Chromium (`//chrome`) host** from the **native GPU UI shell** across a versioned C ABI (`zan_invar_abi.h`), so UI and updater changes build and ship in minutes without recompiling Chromium:

```mermaid
flowchart LR
  Host["Chromium Host (engine/ -> .engine/)"]
  UI["Native GPU UI Shell (ui/ -> native host libraries)"]
  Upd["Pion Updater & Launcher (updater/ + installer/)"]
  Pack["Release Packagers (package-mac.mjs / package-win.mjs)"]
  App["Signed Zan App + Ed25519 .zdelta Updates"]

  Host -->|".zdelta / R2 via sync-engine.mjs"| Pack
  UI -->|"C ABI v1 (Metal / D3D11)"| Pack
  Upd --> Pack
  Pack --> App
```

See **[Architecture & Chromium Host Integration](docs/architecture.md)** for full diagrams covering the runtime C ABI boundary, patch-queue & GN build pipeline (macOS Apple Silicon native and Windows x64 native / Linux cross-compilation), provenance receipts, `.zdelta` binary diffs, and local/CI packaging integration.

## Project Structure

- `docs/` — [Architecture & Chromium host build/integration guide](docs/architecture.md).
- `ui/` — Native GPU browser UI (`zan_shell`, `shell_ui`, `proto`) built with Pion + Invar (`libzan_remote.dylib` + `libzan_invar_gpu.dylib` on macOS, `zan_invar_shell.dll` on Windows).
- `engine/` — Chromium version pin (`engine/VERSION`), minimal C++ host overlay (`engine/overlay/chrome/browser/ui/zan/`), and standard patches (`engine/patches/*.patch`, applied with `node engine/scripts/patch-manifest.mjs apply --src <chromium/src>`). Chromium source is never committed to Git.
- `updater/` — Cross-platform Pion auto-updater (`zan-updater`), native launchers, Windows single-file installer (`zan-setup`) and release tool (`updater/pion`).
- `installer/` — Native GPU Windows installer UI.
- `site/` — Static download page and Cloudflare Pages R2 release proxy.

## Development

Prerequisites: **Clang / C++20**, **Node.js 24 LTS**, and the pinned **Pion** toolchain (`ui/deps.env`).

```bash
git clone https://github.com/AFK-surf/zan.git
cd zan

# Fetch pinned Invar dependency and the icon pack (SF Symbols on macOS, Central Icons by Iconists on
# Windows/Linux, never committed; ZAN_ICONS=invar draws Invar's own MIT icons instead, with no network)
bash ui/scripts/fetch-deps.sh

# Run native UI unit tests and build the shared library
bash ui/scripts/verify-native-ui.sh

# Run the updater tests
"$PIONC" test --locked updater/pion
```

## Design & Acknowledgments

Zan's vertical sidebar, Spaces, Essentials, floating Command Bar, and calm workspace ergonomics are deeply inspired by **[Arc](https://arc.net)** (The Browser Company) and **[Zen Browser](https://zen-browser.app)** — reimagined from first principles as a native GPU interface directly on Chromium.

## License

MIT — see [LICENSE](LICENSE).
