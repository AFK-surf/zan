#!/usr/bin/env node
// The home page's links to a release's files are not written by hand. They are one fragment of site/public/index.html,
// between two marker lines, made here. In the repository the fragment names no real release (PLACEHOLDER): nothing in
// it has to follow a release. A deploy writes the live release (/r/latest.json) into its own checkout instead, as the
// fragment and as downloads.json, the fallback app.js reads when /r/latest.json cannot be had: so what the page shows
// before any script runs and what the script falls back to are one thing, and neither is kept by hand.
//
//   node scripts/site/render-downloads.mjs [sitePublicDir]                    writes the placeholder fragment into index.html
//   node scripts/site/render-downloads.mjs [sitePublicDir] --release <file>   the deploy: the release the gate read
//                                                                             (should-deploy.mjs --release-out), and downloads.json
//
// check.mjs makes the placeholder fragment again and compares it byte for byte with what the repository's page holds,
// and lets no address of a release's file stand anywhere else on the page.
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

import { downloads } from "../../site/public/release.js";

export const BEGIN = "    <!-- downloads: made by scripts/site/render-downloads.mjs, not edited by hand -->\n";
export const END = "    <!-- /downloads -->\n";

export const PLACEHOLDER = {
  version: "0.0.0",
  macos: { url: "/r/releases/0.0.0/Zan-0.0.0-darwin-arm64.dmg", label: "Apple Silicon, DMG" },
  windows: { url: "/r/releases/0.0.0/Zan-Setup-0.0.0-win32-x64.exe", label: "x64, Installer" },
  checksums: "/r/releases/0.0.0/SHA256SUMS.txt",
};

// A release as the page takes it (site/public/release.js: one version, its two installers and its checksums), or an
// error: the placeholder's version is reserved, so that a deploy can never put the placeholder online as a release.
export function takenRelease(cfg) {
  const release = downloads(cfg ?? undefined);
  if (!release) throw new Error("it is no release the page takes (one version, its two installers, its checksums)");
  if (release.version === PLACEHOLDER.version) throw new Error(`${PLACEHOLDER.version} is the placeholder, not a release`);
  return release;
}

const esc = (s) => String(s).replace(/&/g, "&amp;").replace(/</g, "&lt;").replace(/>/g, "&gt;").replace(/"/g, "&quot;");

// The fragment for a release (its version, two urls, two labels and checksums, each a string). The version is written
// in too, so that the page says which release its links are before any script runs.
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
  const args = process.argv.slice(2);
  const at = args.indexOf("--release");
  const [file] = at < 0 ? [] : args.splice(at, 2).slice(1);
  const siteDir = path.resolve(args[0] || "site/public");
  const page = path.join(siteDir, "index.html");
  const parts = cut(fs.readFileSync(page, "utf8"));
  if (!parts) {
    console.error(`render-downloads: ${page} does not hold the two marker lines of the downloads fragment, once each`);
    process.exit(1);
  }
  let cfg = PLACEHOLDER;
  if (at >= 0) {
    try {
      if (!file) throw new Error("--release requires a file");
      cfg = takenRelease(JSON.parse(fs.readFileSync(file, "utf8")));
    } catch (err) {
      console.error(`render-downloads: ${file}: ${err.message}`);
      process.exit(1);
    }
    // (a feed that says no words for a button leaves the page's own)
    for (const key of ["macos", "windows"]) cfg[key].label ||= PLACEHOLDER[key].label;
    fs.writeFileSync(path.join(siteDir, "downloads.json"), JSON.stringify(cfg, null, 2) + "\n");
  }
  fs.writeFileSync(page, parts.before + BEGIN + fragment(cfg) + END + parts.after);
  console.log(`render-downloads: ${page} carries the links of ${at < 0 ? "no release (the placeholder)" : `the live release ${cfg.version}`}`);
}
