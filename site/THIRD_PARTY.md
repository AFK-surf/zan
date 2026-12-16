# Third-party files in site/public

| File | What | Version / source | License |
|---|---|---|---|
| `public/assets/fonts/anton-latin.woff2` | Anton, the display face for headings | `google/fonts` `ofl/anton/Anton-Regular.ttf` (2026-12-16), subset with fontTools `pyftsubset` to U+0020–007E, U+00A0, U+2014, U+2019, U+201C, U+201D, U+2026, U+2192, `kern`/`liga` kept, WOFF2 | SIL Open Font License 1.1, no Reserved Font Name (`public/assets/fonts/OFL.txt`) |
| `public/assets/vendor/gsap-3.15.1.min.js` | GSAP core | npm `gsap@3.15.1`, `dist/gsap.min.js`, unmodified | GSAP Standard “no charge” license, https://gsap.com/standard-license (notice kept in the file) |
| `public/assets/vendor/ScrollTrigger-3.15.1.min.js` | GSAP ScrollTrigger | npm `gsap@3.15.1`, `dist/ScrollTrigger.min.js`, unmodified | as above |

The logo in `public/assets/zan-logo-*.webp`, `favicon.svg`, `favicon-32.png`, `apple-touch-icon.png` and `og.jpg` uses the
default Icon Composer export of Zan's cat. The layered source lives in `scripts/release/Zan.icon`.

On desktop with motion enabled, `app.js` loads GSAP and ScrollTrigger in parallel. The page works without them.

## Browser tour (upper five scenes): page captures and favicons

Captured 2026-12-16 (UTC) with headless Chromium at the CSS width shown, device pixel ratio 2, after the page's entrance animations had settled and no hero transition was running; the window keeps the height in brackets and the capture runs on below it, so every image is taller than the page area it fills. Encoded once to WebP (quality 78). No page was edited.

| File | Source page | Captured at | SHA-256 (first 16) |
|---|---|---|---|
| `assets/tour/comma-1084.webp` | https://comma.surf/ | 1084 × 1100 CSS px (window 1084 × 763) | dbc910d26a29aaab |
| `assets/tour/comma-1324.webp` | https://comma.surf/ | 1324 × 1000 (window 1324 × 763) | 41d89f3e660e7b59 |
| `assets/tour/comma-577.webp` | https://comma.surf/ | 577 × 1100 (window 577 × 763) | 45522886fc3577f0 |
| `assets/tour/comma-353.webp` | https://comma.surf/ | 353 × 1400 (window 353 × 622) | 56fbd29270d98a89 |
| `assets/tour/bridge-499.webp` | https://bridge.surf/ | 499 × 1100 (window 499 × 763) | e067139b3f6777d6 |
| `assets/tour/bridge-353.webp` | https://bridge.surf/ | 353 × 1400 (window 353 × 622) | f815f9c9e8abf41d |

Favicons, original bytes (not re-encoded):

| File | Original URL | Owner |
|---|---|---|
| `assets/comma.png` | https://comma.surf/favicon-32.png | Comma |
| `assets/bridge.png` | https://bridge.surf/favicon.ico (served as 32 × 32 PNG) | Bridge |
| `assets/tour/fav/github.svg` | https://github.githubassets.com/favicons/favicon.svg | GitHub, Inc. (trademark) |
| `assets/tour/fav/figma.png` | https://static.figma.com/app/icon/2/favicon.png | Figma, Inc. (trademark) |
| `assets/tour/fav/notion.svg` | https://www.notion.com/front-static/shared/logos/block-sticker-v2.svg | Notion Labs, Inc. (trademark) |

GitHub, Figma and Notion appear only as Essentials favicons to depict those sites in the browser; they are trademarks of their owners and are used to identify the sites, not to suggest endorsement.

Tab and palette titles are the pages' own `<title>` text as served on 2026-12-16: "Comma Docs" (https://comma.surf/docs), "Comma Blog" (https://comma.surf/blog), "Integrations | Comma" (https://comma.surf/integrations), "Download Comma for Mac, Windows, iPhone and Android" (https://comma.surf/download), "Security | Bridge" (https://bridge.surf/security), "Bridge - Bridge Intent and Done." (https://bridge.surf/), "Bridge Pricing - Individual, Team, and Enterprise Plans" (https://bridge.surf/pricing).
