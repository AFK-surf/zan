# Zan

An open-source desktop browser inspired by [Arc](https://arc.net) and [Zen Browser](https://zen-browser.app), built on Chromium (`//chrome`) with a native GPU interface written in [Pion](https://github.com/AFK-surf/pion) and [Invar](https://github.com/AFK-surf/invar).

## Download & Release Notes

- Download **macOS (Apple Silicon, signed & notarized DMG)** or **Windows (x64, SHA-256 verified NSIS installer)** from [zan-surf.pages.dev](https://zan-surf.pages.dev).
- See what changed in every release in [CHANGELOG.md](CHANGELOG.md) or on [zan-surf.pages.dev/changelog](https://zan-surf.pages.dev/changelog).

## Highlights

- **Native GPU UI**: Vertical sidebar, compact auto-hide mode, Spaces, Split View, Command Palette, and Settings rendered directly on Metal / D3D11 with zero WebUI or React overhead.
- **Full Chromium compatibility**: Built directly on upstream `//chrome` with native multi-process sandboxing, Chrome Web Store MV3 extensions, Passkeys, and Autofill.
- **Verified incremental updates**: Ed25519-signed update manifests (`latest.json`) with SHA-256 and size verification for full update archives and `.zdelta` binary patches on macOS and Windows.

## Project Structure

- `ui/` — Native GPU browser UI (`zan_shell`, `shell_ui`, `proto`) built with Pion + Invar (`libzan_invar_shell.dylib` / `zan_invar_shell.dll`).
- `engine/` — Chromium version pin (`engine/VERSION`), minimal C++ host overlay (`engine/overlay/chrome/browser/ui/zan/`), and standard patches (`engine/patches/*.patch`, applied with `node engine/scripts/patch-manifest.mjs apply --src <chromium/src>`). Chromium source is never committed to Git.
- `updater/` — Cross-platform Go auto-updater (`zan-updater`), native launchers, and Windows single-file installer (`zan-setup`).
- `installer/` — Native GPU Windows installer UI.
- `site/` — Static download page and Cloudflare Pages R2 release proxy.

## Development

Prerequisites: **Clang / C++20**, **Go 1.25+**, **Node.js 24 LTS**, and the pinned **Pion** toolchain (`ui/deps.env`).

```bash
git clone https://github.com/AFK-surf/zan.git
cd zan

# Fetch pinned Invar dependency and the icon pack (Central Icons by Iconists, licensed to AFK and never
# committed; ZAN_ICONS=invar draws Invar's own MIT icons instead, with no network)
bash ui/scripts/fetch-deps.sh

# Run native UI unit tests and build the shared library
bash ui/scripts/verify-native-ui.sh

# Run Go updater tests
(cd updater && go test ./...)
```

## Design & Acknowledgments

Zan's vertical sidebar, Spaces, Essentials, floating Command Bar, and calm workspace ergonomics are deeply inspired by **[Arc](https://arc.net)** (The Browser Company) and **[Zen Browser](https://zen-browser.app)** — reimagined from first principles as a native GPU interface directly on Chromium.

## License

MIT — see [LICENSE](LICENSE).
