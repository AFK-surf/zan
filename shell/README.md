# Zan Shell

Hot-reloadable Arc-style sidebar UI running inside the prebuilt Zan Chromium host (`chrome://zan-shell.top-chrome/`).

## Zero-Compile UI Iteration

```bash
node shell/scripts/dev.mjs
```

`dev.mjs` automatically syncs the pinned prebuilt host from Cloudflare R2 (about 10 seconds on first run, instant on subsequent runs) and launches Zan with `--zan-shell-dir=shell/public`.

Edit `shell/public/index.html`, `style.css`, or `app.js` and click the `⚡` reload button in the sidebar (or call `window.zan.reloadShell()`) to reload immediately without rebuilding Chromium.

## Host API

See [`host-api.d.ts`](./host-api.d.ts) for the full `window.zan` protocol contract served by the host at `/host-api.js`.
