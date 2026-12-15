#!/usr/bin/env node
// The home page's links to a release's files are not written by hand. They are one fragment of site/public/index.html,
// between two marker lines, made here from site/public/downloads.json: the fallback app.js reads when /r/latest.json
// cannot be had, so that what the page shows before any script runs and what the script falls back to are one thing.
//
//   node scripts/site/render-downloads.mjs [sitePublicDir]    writes the fragment into index.html
//
// check.mjs makes the fragment again and compares it byte for byte with what the page holds, and lets no address of a
// release's file stand anywhere else on the page. To change the links, change downloads.json and run this.
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

export const BEGIN = "    <!-- downloads: made from downloads.json by scripts/site/render-downloads.mjs, not edited by hand -->\n";
export const END = "    <!-- /downloads -->\n";

const esc = (s) => String(s).replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;").replace(/"/g, "&quot;");

// The fragment for a downloads.json (its version, two urls, two labels and checksums, each a string: check.mjs sees to
// that). The version is written in too, so that the page says which release its links are before any script runs.
export function fragment(cfg) {
  return `    <div class="downloads" role="group" aria-label="Download Zan">
      <a class="dl" data-platform="macos" href="${esc(cfg.macos.url)}">
        <span class="dl-title">Download for macOS</span>
        <span class="dl-sub" data-label>${esc(cfg.macos.label)}</span>
      </a>
      <a class="dl" data-platform="windows" href="${esc(cfg.windows.url)}">
        <span class="dl-title">Download for Windows</span>
        <span class="dl-sub" data-label>${esc(cfg.windows.label)}</span>
      </a>
    </div>
    <p class="dl-meta">
      <span class="version"${cfg.version ? "" : " hidden"}>Version ${esc(cfg.version)}</span>
      <a data-checksums href="${esc(cfg.checksums)}">SHA-256 checksums</a>
    </p>
`;
}

// A page cut at its two marker lines into what is before the fragment, the fragment and what is after it; null when
// either line is not there exactly once, or they are out of order.
export function cut(html) {
  const b = html.indexOf(BEGIN);
  const e = html.indexOf(END);
  if (b < 0 || e < b || html.indexOf(BEGIN, b + 1) >= 0 || html.indexOf(END, e + 1) >= 0) return null;
  return { before: html.slice(0, b), inside: html.slice(b + BEGIN.length, e), after: html.slice(e + END.length) };
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const siteDir = path.resolve(process.argv[2] || "site/public");
  const page = path.join(siteDir, "index.html");
  const parts = cut(fs.readFileSync(page, "utf8"));
  if (!parts) {
    console.error(`render-downloads: ${page} does not hold the two marker lines of the downloads fragment, once each`);
    process.exit(1);
  }
  const cfg = JSON.parse(fs.readFileSync(path.join(siteDir, "downloads.json"), "utf8"));
  fs.writeFileSync(page, parts.before + BEGIN + fragment(cfg) + END + parts.after);
  console.log(`render-downloads: ${page} carries the links of downloads.json (version ${JSON.stringify(cfg.version)})`);
}
