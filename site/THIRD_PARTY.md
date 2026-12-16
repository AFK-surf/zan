# Third-party files in site/public

| File | What | Version / source | License |
|---|---|---|---|
| `public/assets/fonts/bagel-fat-one-latin.woff2` | Bagel Fat One, the display face (wordmark and headings) | `google/fonts` `ofl/bagelfatone/BagelFatOne-Regular.ttf` (2026-12-15), subset with fontTools `pyftsubset` to U+0020–007E, U+00A0, U+2014, U+2019, U+201C, U+201D, U+2026, U+2192, `kern`/`liga` kept, WOFF2 | SIL Open Font License 1.1, no Reserved Font Name (`public/assets/fonts/OFL.txt`) |
| `public/assets/vendor/gsap-3.15.1.min.js` | GSAP core | npm `gsap@3.15.1`, `dist/gsap.min.js`, unmodified | GSAP Standard “no charge” license, https://gsap.com/standard-license (notice kept in the file) |
| `public/assets/vendor/ScrollTrigger-3.15.1.min.js` | GSAP ScrollTrigger | npm `gsap@3.15.1`, `dist/ScrollTrigger.min.js`, unmodified | as above |

The logo in `public/assets/zan-logo-*.webp`, `favicon.svg`, `favicon-32.png`, `apple-touch-icon.png` and `og.jpg` uses the
default Icon Composer export of Zan's cat. The layered source lives in `scripts/release/Zan.icon`.

GSAP is loaded by `app.js` after the page's `load` event and only without `prefers-reduced-motion`; the page is whole
without it.
