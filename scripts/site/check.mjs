#!/usr/bin/env node
// Static checks for the zero-build Cloudflare Pages site in site/.
// Usage: node scripts/site/check.mjs [siteDir]
import fs from "node:fs";
import path from "node:path";

const siteDir = path.resolve(process.argv[2] || "site");
const errors = [];
const read = (f) => fs.readFileSync(path.join(siteDir, f), "utf8");

for (const f of ["index.html", "style.css", "app.js", "downloads.json", "_headers", "favicon.svg"]) {
  if (!fs.existsSync(path.join(siteDir, f))) errors.push(`missing ${f}`);
}

if (errors.length === 0) {
  const html = read("index.html");
  if (/<script(?![^>]*\bsrc=)[^>]*>/i.test(html)) errors.push("index.html has an inline <script> (CSP is script-src 'self')");
  if (/\sstyle=/i.test(html)) errors.push("index.html has an inline style attribute (CSP is style-src 'self')");

  for (const m of html.matchAll(/\b(?:src|href|srcset)="([^"]+)"/g)) {
    const ref = m[1];
    if (/^(https?:|mailto:|#)/.test(ref) || ref === "/") continue;
    const file = path.join(siteDir, ref.replace(/^\//, "").split(/[?#]/)[0]);
    if (!fs.existsSync(file)) errors.push(`index.html references missing ${ref}`);
  }

  let cfg;
  try {
    cfg = JSON.parse(read("downloads.json"));
  } catch (e) {
    errors.push(`downloads.json is not valid JSON: ${e.message}`);
  }
  if (cfg) {
    if (typeof cfg.version !== "string") errors.push("downloads.json: version must be a string (empty to hide)");
    for (const key of ["macos", "windows"]) {
      const url = cfg[key] && cfg[key].url;
      if (typeof url !== "string" || !url.startsWith("https://")) errors.push(`downloads.json: ${key}.url must be an https:// URL`);
    }
  }

  const css = read("style.css");
  if (!/prefers-color-scheme:\s*dark/.test(css)) errors.push("style.css has no dark scheme");
}

const bytes = fs.readdirSync(siteDir, { recursive: true })
  .map((f) => path.join(siteDir, f))
  .filter((f) => fs.statSync(f).isFile())
  .reduce((n, f) => n + fs.statSync(f).size, 0);
if (bytes > 2 * 1024 * 1024) errors.push(`site/ is ${(bytes / 1048576).toFixed(2)} MB (limit 2 MB)`);

if (errors.length) {
  for (const e of errors) console.error(`site check: ${e}`);
  process.exit(1);
}
console.log(`site check: ok (${(bytes / 1024).toFixed(0)} KB)`);
