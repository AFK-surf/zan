# Third-party files in site/public

| File | What | Version / source | License |
|---|---|---|---|
| `public/poster.css` | Download button masks, original paths from [Apple](https://github.com/simple-icons/simple-icons/blob/11.15.0/icons/apple.svg) and [Windows 11](https://github.com/simple-icons/simple-icons/blob/11.15.0/icons/windows11.svg) | `simple-icons@11.15.0`, Apple viewBox trimmed to the icon bounds, Windows path at its original proportions | [CC0 1.0 for the collection](https://github.com/simple-icons/simple-icons/blob/11.15.0/LICENSE.md). [Individual rights](https://github.com/simple-icons/simple-icons/blob/11.15.0/DISCLAIMER.md) remain with Apple Inc. and Microsoft Corporation. |
| `public/assets/fonts/anton-latin.woff2` | Anton, the display face for headings | `google/fonts` `ofl/anton/Anton-Regular.ttf` (2026-12-16), subset with fontTools `pyftsubset` to U+0020–007E, U+00A0, U+2014, U+2019, U+201C, U+201D, U+2026, U+2192, `kern`/`liga` kept, WOFF2 | SIL Open Font License 1.1, no Reserved Font Name (`public/assets/fonts/OFL.txt`) |
| `public/assets/fonts/inter-latin-var.woff2` | Inter, the text face for the Comma and Bridge pages in the browser tour, the body text of the interactive scenes and the specifications below | Google Fonts `Inter` v21, its `latin` subset of the variable font (wght 100–900) as the CSS2 API serves it, `https://fonts.gstatic.com/s/inter/v21/UcC73FwrK3iLTeHuS_nVMrMxCp50SjIa1ZL7.woff2` (2026-12-16), unchanged, 48,368 bytes, sha256 `7607354f…caa90`; built by Google Fonts from rsms/inter | SIL Open Font License 1.1, no Reserved Font Name (`public/assets/fonts/OFL-Inter.txt`) |
| `public/assets/vendor/gsap-3.15.1.min.js` | GSAP core | npm `gsap@3.15.1`, `dist/gsap.min.js`, unmodified | GSAP Standard “no charge” license, https://gsap.com/standard-license (notice kept in the file) |
| `public/assets/vendor/ScrollTrigger-3.15.1.min.js` | GSAP ScrollTrigger | npm `gsap@3.15.1`, `dist/ScrollTrigger.min.js`, unmodified | as above |

The logo in `public/assets/zan-logo-*.webp`, `favicon.svg`, `favicon-32.png`, `apple-touch-icon.png` and `og.jpg` uses the
default Icon Composer export of Zan's cat. The layered source lives in `scripts/release/Zan.icon`.

On desktop with motion enabled, `app.js` loads GSAP and ScrollTrigger in parallel. The page works without them.

## Browser tour (upper five scenes): the two sites, redrawn in HTML and CSS

The pages inside the tour's window are not images. The first screen of https://comma.surf/ and of https://bridge.surf/, as served on 2026-12-16 (UTC), is laid out again in `index.html` and `browser.css` (`.cs-*`, `.bs-*`) with the sites' own words, colours, sizes and breakpoints (Comma's hero at 820 pt, Bridge's `sm`/`md` at 640/768 pt), read from their HTML and CSS: comma.surf `/assets/main-DLK5q_Jq.css`, bridge.surf `/_next/static/chunks/df21a862e4f81385.css`. Each site is set at the width it has in the window, in pt of the window (`--u`), so it stays sharp and whole at any size. The three cards under Comma's hero are the "Trips" cards of the same page, as it showed them on that day. Comma's task chips show one state of its rotating headline ("returns the jacket", "sorts 120 emails", "tracks the refund").

Vector marks copied from the pages' inline SVG, unchanged except for ids: Comma's logo mark (`#logo`), the Telegram, iMessage and Signal badges (`#app-telegram`, `#app-imessage`, `#app-signal`, with `#g-tg`/`#g-im`), the Apple mark (`#os-apple`, simple-icons, CC0) and the task icons (`#hero-done`; `#hero-work` drawn as its eight spokes at stepped opacity), the GitHub mark and star of its nav, and the tail of Bridge's prompt bubble. The Bridge logo is `assets/play/bridge-logo.svg`, already in this site (https://bridge.surf/bridgeBlack.svg). Comma sets its pages in Suisse Intl, which is licensed to Comma and not redistributed here; the tour uses Inter (`assets/fonts/inter-latin-var.woff2`, OFL), which is Bridge's own face. Comma, Bridge and their marks belong to their owners and appear only to depict the sites in the browser.

Favicons, original bytes (not re-encoded):

| File | Original URL | Owner |
|---|---|---|
| `assets/comma.png` | https://comma.surf/favicon-32.png (used by the sections below the tour) | Comma |
| `assets/tour/fav/comma.png` | https://comma.surf/favicon-192.png, 192 × 192 PNG, sha256 `d5dfc03cc8a8ecc2…` (the tour's Comma tabs, Essentials and palette rows) | Comma |
| `assets/bridge.png` | https://bridge.surf/favicon.ico (served as 32 × 32 PNG) | Bridge |
| `assets/tour/fav/github.svg` | https://github.githubassets.com/favicons/favicon.svg | GitHub, Inc. (trademark) |
| `assets/tour/fav/figma.png` | https://static.figma.com/app/icon/2/favicon.png | Figma, Inc. (trademark) |
| `assets/tour/fav/notion.svg` | https://www.notion.com/front-static/shared/logos/block-sticker-v2.svg | Notion Labs, Inc. (trademark) |

GitHub, Figma and Notion appear only as Essentials favicons to depict those sites in the browser; they are trademarks of their owners and are used to identify the sites, not to suggest endorsement.

Tab and palette titles are the pages' own `<title>` text as served on 2026-12-16: "Comma Docs" (https://comma.surf/docs), "Comma Blog" (https://comma.surf/blog), "Integrations | Comma" (https://comma.surf/integrations), "Download Comma for Mac, Windows, iPhone and Android" (https://comma.surf/download), "Security | Bridge" (https://bridge.surf/security), "Bridge - Bridge Intent and Done." (https://bridge.surf/), "Bridge Pricing - Individual, Team, and Enterprise Plans" (https://bridge.surf/pricing).

## Peek

All page content is from comma.surf and bridge.surf, captured 2026-12-16 (UTC) with headless Chromium 156 after the pages' own entrance motion settled and lazy images had been scrolled into view; stored as WebP (quality 80–82). Nothing is hot-linked or framed; no third-party scripts.
| File (`/assets/play/`) | Source | How | Change |
|---|---|---|---|
| `peek-comma-101-d.webp` / `-m.webp` | https://comma.surf/blog/comma-101 | 880×650 (desktop) / 360×560 (mobile emulation) viewport, DPR 2, top of page | none |
| `peek-chat-apps-d.webp` / `-m.webp` | https://comma.surf/blog/comma-in-your-chat-apps | same | none |
| `peek-loops-d.webp` / `-m.webp` | https://comma.surf/blog/loops-and-routines | same | none |
| `blog-comma-101.webp` | https://comma.surf/blog | 1032×1100 viewport, DPR 2; the featured post's card | cropped |
| `blog-admins.webp`, `blog-chat-apps.webp`, `blog-loops.webp`, `blog-voice.webp` | https://comma.surf/blog | same capture; first row's thumbnails | cropped |
| `comma-mark.svg` | https://comma.surf/blog (inline `#i-logo-mark`) | path copied | fill set to #111 |

The blog text, thumbnails, GitHub mark and navigation come from comma.surf/blog. The tab titles are from the pages. The lower scenes use the 32 × 32 Comma favicon (`assets/comma.png`). The browser tour uses the 192 × 192 version (`assets/tour/fav/comma.png`). The Peek header follows Zan 1714df5 (peek_rail.pion and shell_style.pion).

## Boost

| File (`/assets/play/`) | Source | How | Change |
|---|---|---|---|
| `bridge-demo-d.webp` / `-m.webp` | https://bridge.surf/ | 1264×1100 / 390×1000 (mobile), DPR 2; the chat cards under the hero | cropped |
| `bridge-logo.svg` | https://bridge.surf/bridgeBlack.svg | file copied | none |

Bridge supplied the homepage text, navigation, prompt and waitlist field. The capture uses the same date and process as Peek. The Boost card follows Zan 1714df5 (boosts.pion).

## Library

| File | Source | Notes |
|---|---|---|
| `assets/lib/comma-download-952.webp` | https://comma.surf/download | Captured 2026-12-16 (UTC), headless Chromium, 952 × 584 window at device pixel ratio 2, run on to 900 tall, after the page's own motion settled; WebP quality 78. SHA-256 (first 16): c50d2fcfb781b64b |
- Download names and sizes are the real files (HEAD, 2026-12-16): Comma-1.0.24.dmg 162,521,929 B (https://comma.surf/download/mac), Bridge-1.2.27.dmg 246,253,058 B (https://bridge.surf/download), comma-android-production-0.2.0-313-arm64-v8a.apk 26,748,025 B (https://comma.surf/download/android); shown as Zan's Library shows a finished download's size (MB to one decimal, 2^20 bytes).
- Library displays the filename stems `Bridge-1.2.27`, `comma-android-production-0.2.0-313-arm64-v8a` and `Comma-1.0.24`. The adjacent DMG or APK badge identifies the file type.
- Archived tab titles are the pages' own `<title>`: comma.surf/pricing, comma.surf/blog/comma-for-design, bridge.surf/pricing, bridge.surf/blog. Favicons are the shared `/assets/comma.png` and `/assets/bridge.png` (not in this delta).

## Space Theme

| File (`/assets/play/`) | Source | How | Change |
|---|---|---|---|
| `comma-home-d.webp` | https://comma.surf/ | 1032×784, DPR 2, first screen (on phones the whole window is shown shrunk) | none |

The Space Theme editor follows Zan 1714df5 (space_theme.pion). The capture uses the same date and process as Peek.

## Import from Arc

- Arc's mark in the Import picture: simple-icons@13.21.0 (CC0), as Zan's arc_import.pion draws it.
- The Arc import's counts are the demo's own; nothing is read from the visitor's computer.
- `assets/zan-logo-256.webp` is the project's existing 512 px Zan icon resized to 256 px and encoded as WebP.
