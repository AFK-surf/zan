#!/usr/bin/env node
// Static checks for the Cloudflare Pages site in site/public + Functions in site/functions/.
// Usage: node scripts/site/check.mjs [sitePublicDir]
import fs from "node:fs";
import path from "node:path";

const siteDir = path.resolve(process.argv[2] || "site/public");
const siteRoot = path.basename(siteDir) === "public" ? path.dirname(siteDir) : siteDir;
const errors = [];
const read = (f) => fs.readFileSync(path.join(siteDir, f), "utf8");
const SAFE_R2_PATH_RE = /^\/r\/releases\/[A-Za-z0-9._/-]+$/;

for (const f of ["index.html", "changelog/index.html", "style.css", "app.js", "downloads.json", "_headers", "favicon.svg", "404.html"]) {
  if (!fs.existsSync(path.join(siteDir, f))) errors.push(`missing ${f}`);
}
for (const f of ["wrangler.toml", "functions/r/[[path]].js"]) {
  if (!fs.existsSync(path.join(siteRoot, f))) errors.push(`missing ${f} under ${siteRoot}`);
}

function isValidDownloadUrl(url) {
  if (typeof url !== "string" || url.includes("..")) return false;
  return SAFE_R2_PATH_RE.test(url) || url.startsWith("https://");
}

function checkHtmlPage(relPath) {
  const html = read(relPath);
  if (/<script(?![^>]*\bsrc=)[^>]*>/i.test(html)) errors.push(`${relPath} has an inline <script> (CSP is script-src 'self')`);
  if (/<style\b/i.test(html)) errors.push(`${relPath} has an inline <style> (CSP is style-src 'self')`);
  if (/\sstyle=/i.test(html)) errors.push(`${relPath} has an inline style attribute (CSP is style-src 'self')`);

  const pageDir = path.dirname(path.join(siteDir, relPath));
  for (const m of html.matchAll(/\b(?:src|href|srcset)="([^"]+)"/g)) {
    const ref = m[1];
    if (/^(https?:|mailto:|#)/.test(ref) || ref === "/" || SAFE_R2_PATH_RE.test(ref)) continue;
    const cleanRef = ref.split(/[?#]/)[0];
    const target = cleanRef.startsWith("/")
      ? path.resolve(siteDir, cleanRef.slice(1))
      : path.resolve(pageDir, cleanRef);
    const insideSite = target === siteDir || target.startsWith(siteDir + path.sep);
    const ok =
      insideSite &&
      ((fs.existsSync(target) && fs.statSync(target).isFile()) ||
        (fs.existsSync(target) &&
          fs.statSync(target).isDirectory() &&
          fs.existsSync(path.join(target, "index.html")) &&
          fs.statSync(path.join(target, "index.html")).isFile()));
    if (!ok) errors.push(`${relPath} references missing ${ref}`);
  }
}

if (errors.length === 0) {
  for (const page of ["index.html", "changelog/index.html", "404.html"]) {
    checkHtmlPage(page);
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
      if (!isValidDownloadUrl(url)) {
        errors.push(`downloads.json: ${key}.url must be a same-origin /r/releases/... path or https:// URL`);
      }
    }
  }

  // The changelog page is written by hand: it must list the releases of CHANGELOG.md, in the same order.
  const released = [...fs.readFileSync(path.join(siteRoot, "..", "CHANGELOG.md"), "utf8").matchAll(/^## \[(\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?)\]/gm)].map((m) => m[1]);
  const onPage = [...read("changelog/index.html").replace(/<!--[\s\S]*?-->/g, "").matchAll(/<article\b[^>]*>/g)]
    .filter((m) => /\bclass="[^"]*\bcl-entry\b/.test(m[0]))
    .map((m) => (/\bid="v([^"]+)"/.exec(m[0]) || [])[1]);
  if (released.length === 0) errors.push("CHANGELOG.md has no released version");
  if (released.join(" ") !== onPage.join(" ")) {
    errors.push(`changelog/index.html lists [${onPage.join(", ")}], CHANGELOG.md has [${released.join(", ")}]`);
  }

  const css = read("style.css");
  if (!/prefers-color-scheme:\s*dark/.test(css)) errors.push("style.css has no dark scheme");
}

const bytes = fs.readdirSync(siteDir, { recursive: true })
  .map((f) => path.join(siteDir, f))
  .filter((f) => fs.statSync(f).isFile())
  .reduce((n, f) => n + fs.statSync(f).size, 0);
if (bytes > 2 * 1024 * 1024) errors.push(`site/public is ${(bytes / 1048576).toFixed(2)} MB (limit 2 MB)`);

if (errors.length) {
  for (const e of errors) console.error(`site check: ${e}`);
  process.exit(1);
}
console.log(`site check: ok (${(bytes / 1024).toFixed(0)} KB)`);
