<p align="center">
  <a href="https://zan.bz"><img src="site/public/og.jpg" width="880" alt="Zan, an open-source browser on Chromium with a GPU-rendered interface"></a>
</p>

<p align="center">
  A browser to open first thing and leave open all day: fast, complete and quiet.<br>
  No account. No built-in AI.
</p>

<p align="center">
  <a href="https://zan.bz"><b>Download</b></a>
  &nbsp;·&nbsp; <a href="https://zan.bz/about">About</a>
  &nbsp;·&nbsp; <a href="CHANGELOG.md">Changelog</a>
  &nbsp;·&nbsp; <a href="docs/architecture.md">Architecture</a>
  <br>
  <sub>macOS on Apple Silicon, signed and notarized &nbsp;·&nbsp; Windows x64, Authenticode-signed single-file installer</sub>
</p>

<br>

## Everything a daily browser needs

Your day lives in a sidebar instead of a tab strip, with the tools to arrange it.

<table>
  <tr>
    <td width="50%" valign="top"><b>Sidebar</b><br>Pinned tabs, Favorites and nested folders in one column that can hide until you need it.</td>
    <td width="50%" valign="top"><b>Spaces</b><br>A set of tabs for each part of your day, each with a Space Theme of its own.</td>
  </tr>
  <tr>
    <td width="50%" valign="top"><b>Split view</b><br>Two pages side by side in one window.</td>
    <td width="50%" valign="top"><b>Peek</b><br>Open a link over the page you are on, and close it without losing your place.</td>
  </tr>
  <tr>
    <td width="50%" valign="top"><b>Command palette</b><br>Find a tab in any Space, open a site or run a command from the keyboard.</td>
    <td width="50%" valign="top"><b>Boosts</b><br>Restyle any site with colors, fonts, Zap to hide what you don't want, and custom CSS.</td>
  </tr>
  <tr>
    <td width="50%" valign="top"><b>Library</b><br>Downloads, Spaces, Boosts and archived tabs in one searchable drawer.</td>
    <td width="50%" valign="top"><b>Import from Arc</b><br>Bring over Spaces, pinned tabs, Favorites, Boosts and saved passwords in one step.</td>
  </tr>
</table>

System Playback is on by default. On supported streaming sites, Zan can play protected video in the same tab using WKWebView with FairPlay on macOS or WebView2 with PlayReady or Widevine on Windows. Playback depends on the service, device, and available system runtime (`v0.6.1` verified dynamic Widevine L3 on both platforms, macOS WKWebView FairPlay/HLS playback, and Windows WebView2 container routing, controls, and recovery on real hardware). Chromium can also download Widevine L3 on demand through its Component Updater. Zan does not bundle a proprietary CDM or provide commercial VMP.

Zan leaves some things out on purpose. It never asks you to sign in, and there is no assistant panel or chatbot inside it; add the AI tools you choose as extensions. It also has no built-in ad blocker. Optional Google Drive sync (off by default; see [PDR-012](docs/decisions.md#pdr-012--optional-google-drive-sync-driveappdata-with-pluggable-minimal-zan-sync-core)) and the iOS/Android mobile workspace are in development in this repository and are not yet enabled in stable releases.

## Two programs, one window

<p align="center">
  <img src="docs/assets/two-programs.svg" width="880" alt="The Zan interface, written in Pion and drawn by Invar, meets Chromium's own //chrome at a small, versioned C ABI">
</p>

The parts you touch all day are not a web page running inside the browser. There is no React and no WebUI in them: they are written in [Pion](https://github.com/AFK-surf/pion) and drawn by [Invar](https://github.com/AFK-surf/invar) straight on the GPU, with Metal on macOS and Direct3D on Windows.

Underneath is Chromium's own browser, `//chrome` at the version pinned in [`engine/VERSION`](engine/VERSION), not an Electron or CEF shell around a web view. Pages, Chrome Web Store extensions, Passkeys, Autofill and the multi-process sandbox behave the way they do in Chrome.

The two meet at a small, versioned C ABI ([`zan_invar_abi.h`](engine/overlay/chrome/browser/ui/zan/zan_invar_abi.h)), so the interface and the updater ship in small, fast releases without a Chromium rebuild. Updates arrive as `.zdelta` patches or full archives. Zan verifies the Ed25519 signature on the update manifest and checks each download against its size and SHA-256 digest. [docs/architecture.md](docs/architecture.md) walks through the whole pipeline.

## Repository

| Path | What lives there |
| :-- | :-- |
| [`ui/`](ui) | The GPU-rendered interface (`zan_shell`, `shell_ui`, `proto`), built with Pion and Invar |
| [`engine/`](engine) | Chromium version pin, a small C++ host overlay and the patch queue. Chromium source is never committed |
| [`updater/`](updater) | Pion auto-updater, launchers, the `ZANSFX02` single-file Windows installer and the release tool |
| [`installer/`](installer) | The Windows installer's GPU-rendered interface |
| [`sync/`](sync) | Optional off-by-default Google Drive sync helper (`zan-sync`, in development; see [PDR-012](docs/decisions.md#pdr-012--optional-google-drive-sync-driveappdata-with-pluggable-minimal-zan-sync-core)) |
| [`mobile/`](mobile) | Independent Pion + Invar iOS/Android workspace (in development, isolated from desktop `ENGINE_INPUTS`) |
| [`site/`](site) | The download site and its Cloudflare Pages release proxy |
| [`docs/`](docs) | [Architecture](docs/architecture.md), [decision log](docs/decisions.md), [System Playback](docs/mixed-drm-tab.md), and [release policy](docs/release-policy.md) |

## Build from source

You need **Clang with C++20**, **Node.js 24 LTS** and the **Pion** toolchain pinned in [`ui/deps.env`](ui/deps.env). Set `PIONC` to the compiler executable.

```bash
git clone https://github.com/AFK-surf/zan.git
cd zan

# Fetch Invar, the Pion standard library and the icon pack (Central Icons by Iconists, licensed to AFK and never
# committed; ZAN_ICONS=invar draws Invar's own MIT icons instead, with no network)
bash ui/scripts/fetch-deps.sh

# Run the native UI tests. On macOS this also builds the UI and GPU libraries.
bash ui/scripts/verify-native-ui.sh

# Run the updater tests
PION_SRC="$PWD/ui/deps/pion" "$PIONC" test --locked updater/pion
```

`bash ui/scripts/check-pr-budget.sh` runs on every pull request. Read [AGENTS.md](AGENTS.md) and [docs/decisions.md](docs/decisions.md) before sending one.

## License

MIT. See [LICENSE](LICENSE).

<p align="center"><br><img src="site/public/assets/zan-logo-96.webp" width="40" alt=""></p>
