#!/usr/bin/env node
// Re-render the site screenshots from the real shell/public bundle.
//
//   PLAYWRIGHT_CORE=/path/to/node_modules/playwright-core \
//   CHROME=/path/to/chrome-headless-shell \
//   node scripts/site/capture-shell.mjs
//
// Writes site/assets/shell-{light,dark}.webp (1280x800 @2x) and
// site/assets/shell-compact-{light,dark}.webp (720x780 @2x, used below 720px).
// Needs `cwebp` on PATH. The preview-only mode dock is hidden, as it is in the app.
import http from "node:http";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { createRequire } from "node:module";
import { execFileSync } from "node:child_process";
import { fileURLToPath } from "node:url";

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "../..");
const shellDir = path.join(root, "shell/public");
const outDir = path.join(root, "site/assets");
const { chromium } = createRequire(import.meta.url)(process.env.PLAYWRIGHT_CORE || "playwright-core");

const types = { ".html": "text/html", ".js": "text/javascript", ".css": "text/css", ".svg": "image/svg+xml", ".png": "image/png" };
const server = http.createServer((req, res) => {
  const rel = decodeURIComponent(new URL(req.url, "http://x").pathname).replace(/^\/+/, "") || "index.html";
  const file = path.join(shellDir, rel);
  if (!file.startsWith(shellDir) || !fs.existsSync(file) || fs.statSync(file).isDirectory()) {
    res.writeHead(404).end();
    return;
  }
  res.writeHead(200, { "content-type": types[path.extname(file)] || "application/octet-stream" });
  fs.createReadStream(file).pipe(res);
});
await new Promise((r) => server.listen(0, "127.0.0.1", r));
const base = `http://127.0.0.1:${server.address().port}/`;

const browser = await chromium.launch(process.env.CHROME ? { executablePath: process.env.CHROME } : {});
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-shot-"));
try {
  for (const [name, width, height] of [["shell", 1280, 800], ["shell-compact", 720, 780]]) {
    for (const scheme of ["light", "dark"]) {
      const ctx = await browser.newContext({ viewport: { width, height }, deviceScaleFactor: 2, colorScheme: scheme });
      const page = await ctx.newPage();
      const errors = [];
      page.on("pageerror", (e) => errors.push(e.message));
      await page.goto(base, { waitUntil: "networkidle" });
      await page.addStyleTag({ content: ".zan-preview-dock{display:none!important}" });
      await page.mouse.move(width - 4, height - 4);
      await page.waitForTimeout(1500);
      if (errors.length) throw new Error(`${name}-${scheme}: ${errors.join("; ")}`);
      const png = path.join(tmp, `${name}-${scheme}.png`);
      await page.screenshot({ path: png });
      execFileSync("cwebp", ["-quiet", "-lossless", "-z", "9", png, "-o", path.join(outDir, `${name}-${scheme}.webp`)]);
      console.log(`wrote site/assets/${name}-${scheme}.webp`);
      await ctx.close();
    }
  }
} finally {
  await browser.close();
  server.close();
  fs.rmSync(tmp, { recursive: true, force: true });
}
