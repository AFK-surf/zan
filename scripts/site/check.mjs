#!/usr/bin/env node
// Static checks for the Cloudflare Pages site in site/public + Functions in site/functions/.
// Usage: node scripts/site/check.mjs [sitePublicDir]
import fs from "node:fs";
import path from "node:path";

import { BEGIN, END, cut, fragment } from "./render-downloads.mjs";
import { extractChangelogReleases } from "./should-deploy.mjs";

// (the pages are read as a browser's document tree: html-dom.mjs, on a pinned HTML5 parser)
let elements, srcsetUrls;
try {
  ({ elements, srcsetUrls } = await import("./html-dom.mjs"));
} catch (e) {
  console.error(`site check: cannot load the HTML parser (${e.code || e.message}); run: npm ci --prefix scripts/site`);
  process.exit(2);
}

const siteDir = path.resolve(process.argv[2] || "site/public");
const siteRoot = path.basename(siteDir) === "public" ? path.dirname(siteDir) : siteDir;
const errors = [];
const read = (f) => fs.readFileSync(path.join(siteDir, f), "utf8");
const SAFE_R2_PATH_RE = /^\/r\/releases\/[A-Za-z0-9._/-]+$/;
// What an address of a release's file holds, however it is written: its folder, an installer's ending, the checksums.
const RELEASE_ADDRESS_RE = /releases\/|\.dmg|\.exe|sha256sums/i;

for (const f of ["index.html", "changelog/index.html", "about/index.html", "about.css", "style.css", "app.js", "downloads.json", "_headers", "favicon.svg", "404.html"]) {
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
  const all = elements(read(relPath), "*");
  if (all.some((e) => e.tagName === "script" && !e.has("src"))) errors.push(`${relPath} has an inline <script> (CSP is script-src 'self')`);
  if (all.some((e) => e.tagName === "style")) errors.push(`${relPath} has an inline <style> (CSP is style-src 'self')`);
  if (all.some((e) => e.has("style"))) errors.push(`${relPath} has an inline style attribute (CSP is style-src 'self')`);
  // The addresses are checked as they are written, in the tree a browser builds with scripts on. A <base> would send
  // them elsewhere, and what a <noscript> holds is text in that tree: its addresses would go unchecked.
  if (all.some((e) => e.tagName === "base")) errors.push(`${relPath} has a <base> (links are checked as written)`);
  if (all.some((e) => e.tagName === "noscript")) errors.push(`${relPath} has a <noscript> (what it holds is not checked)`);

  // What the page refers to on this site is there. (Whether a download link is the right one is not this check's:
  // that is the downloads fragment's, below.) An attribute is taken by the last part of its name, so that SVG's
  // `xlink:href` counts beside `href`.
  const pageDir = path.dirname(path.join(siteDir, relPath));
  const refs = all.flatMap((e) =>
    [...e].flatMap(([name, value]) => {
      const local = name.slice(name.lastIndexOf(":") + 1);
      if (!value) return [];
      if (local === "srcset") return srcsetUrls(value);
      return ["src", "href", "action", "formaction", "poster"].includes(local) ? [value] : [];
    }),
  );
  for (const ref of refs) {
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
  for (const page of ["index.html", "changelog/index.html", "about/index.html", "404.html"]) {
    checkHtmlPage(page);
  }

  let cfg;
  try {
    cfg = JSON.parse(read("downloads.json"));
  } catch (e) {
    errors.push(`downloads.json is not valid JSON: ${e.message}`);
  }
  if (cfg !== undefined && (cfg === null || typeof cfg !== "object" || Array.isArray(cfg))) {
    errors.push(`downloads.json must be a JSON object, it is ${JSON.stringify(cfg)}`);
    cfg = undefined;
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
  const released = extractChangelogReleases(fs.readFileSync(path.join(siteRoot, "..", "CHANGELOG.md"), "utf8"));
  const onPage = elements(read("changelog/index.html"), "article")
    .filter((a) => (a.get("class") || "").split(/[ \t\n\f\r]+/).includes("cl-entry"))
    .map((a) => (/^v(.+)$/.exec(a.get("id") || "") || [])[1]);
  if (released.length === 0) errors.push("CHANGELOG.md has no released version");
  if (released.join(" ") !== onPage.join(" ")) {
    errors.push(`changelog/index.html lists [${onPage.join(", ")}], CHANGELOG.md has [${released.join(", ")}]`);
  }

  // What the page falls back to when /r/latest.json cannot be read (downloads.json) is written by hand. It must name
  // CHANGELOG.md's latest release or the one before it. The one before is allowed because a release's changelog change
  // can merge before that release's files are online: it then leaves the fallback on the release before, whose files
  // are there. It cannot leave it further back: with the new release on top, an untouched fallback is two behind and
  // fails.
  const allowed = released.slice(0, 2);
  if (cfg && allowed.length) {
    const v = cfg.version;
    if (!allowed.includes(v)) {
      errors.push(`downloads.json: version is ${JSON.stringify(v)}; it must be CHANGELOG.md's latest release or the one before it (${allowed.join(" or ")})`);
    } else {
      const want = {
        macos: `/r/releases/${v}/Zan-${v}-darwin-arm64.dmg`,
        windows: `/r/releases/${v}/Zan-Setup-${v}-win32-x64.exe`,
        checksums: `/r/releases/${v}/SHA256SUMS.txt`,
      };
      // Each of the three is that very string (app.js takes nothing else).
      const json = { macos: cfg.macos && cfg.macos.url, windows: cfg.windows && cfg.windows.url, checksums: cfg.checksums };
      for (const key of Object.keys(want)) {
        if (json[key] !== want[key]) errors.push(`downloads.json: ${key} link is ${JSON.stringify(json[key])}, downloads.json's version ${v} needs ${want[key]}`);
      }
    }
    for (const key of ["macos", "windows"]) {
      const label = cfg[key] && cfg[key].label;
      if (typeof label !== "string" || !label) errors.push(`downloads.json: ${key}.label is ${JSON.stringify(label)}; it must be the words under the button`);
    }
  }

  // The links index.html carries before any script runs are not written by hand: they are one fragment, between two
  // marker lines, made from downloads.json (render-downloads.mjs). Made again here, it must be what the page holds,
  // byte for byte; and nothing else on the page may address a release's file, in any element, attribute or text, so
  // that there is one place a download link can be and one thing it can say.
  const home = read("index.html");
  const parts = cut(home);
  if (!parts) {
    errors.push(`index.html: the downloads fragment's two marker lines are not there, once each (${BEGIN.trim()} ... ${END.trim()})`);
  } else {
    const strings = cfg && [cfg.version, cfg.macos && cfg.macos.url, cfg.macos && cfg.macos.label, cfg.windows && cfg.windows.url, cfg.windows && cfg.windows.label, cfg.checksums];
    if (strings && strings.every((x) => typeof x === "string") && parts.inside !== fragment(cfg)) {
      const made = fragment(cfg).split("\n");
      const held = parts.inside.split("\n");
      const at = made.findIndex((line, k) => line !== held[k]);
      errors.push(`index.html: the downloads fragment is not what downloads.json makes (line ${at + 1} of it is ${JSON.stringify(held[at])}, made ${JSON.stringify(made[at])}); run: node scripts/site/render-downloads.mjs`);
    }
    // The fragment's bytes being right does not put its links in the page: the two marker lines and all between them
    // can sit inside a <template>, a comment or a <textarea>, where a browser makes no link of them. So the page's own
    // document tree (what a <template> holds left out, as a browser leaves it) must hold each of the three exactly once,
    // with the address downloads.json gives it.
    if (strings && strings.every((x) => typeof x === "string")) {
      const anchors = elements(home, "a");
      for (const [key, found, href] of [
        ["macos", anchors.filter((a) => a.get("data-platform") === "macos"), cfg.macos.url],
        ["windows", anchors.filter((a) => a.get("data-platform") === "windows"), cfg.windows.url],
        ["checksums", anchors.filter((a) => a.has("data-checksums")), cfg.checksums],
      ]) {
        if (found.length !== 1) errors.push(`index.html: the page's document tree holds ${found.length} ${key} links, not 1 (the downloads fragment must be in the page itself, not in a <template> or a comment)`);
        else if (found[0].get("href") !== href) errors.push(`index.html: the page's ${key} link is ${JSON.stringify(found[0].get("href"))}, downloads.json gives ${href}`);
      }
    }
    const outside = parts.before + parts.after;
    const said = RELEASE_ADDRESS_RE.exec(outside);
    if (said) {
      errors.push(`index.html: a release's file is addressed outside the downloads fragment: ${JSON.stringify(outside.slice(Math.max(0, said.index - 30), said.index + 40))}`);
    } else {
      for (const e of elements(outside, "*", { templates: true })) {
        for (const [name, value] of e) {
          if (RELEASE_ADDRESS_RE.test(value)) errors.push(`index.html: a release's file is addressed outside the downloads fragment: <${e.tagName} ${name}=${JSON.stringify(value)}>`);
        }
      }
    }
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
