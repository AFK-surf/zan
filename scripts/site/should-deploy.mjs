#!/usr/bin/env node
// Release deploy gate for Cloudflare Pages (.github/workflows/pages.yml).
//
// Prevents release-prep PRs (which add the upcoming release to CHANGELOG.md and
// site/public/changelog/index.html while site/public/downloads.json still points
// at the previous release) from publishing the unreleased changelog early.
//
// Usage:
//   node scripts/site/should-deploy.mjs [--changelog CHANGELOG.md] [--downloads site/public/downloads.json] [--force-deploy] [--github-output <file>]
//
// Exit codes:
//   0  Valid state; prints DEPLOY_ALLOWED / FORCE_DEPLOY / SKIP_DEPLOY.
//   1  Fail-closed error (missing/invalid files, unparseable version, or downloads.json > CHANGELOG.md).
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const SEMVER_RE = /^v?(\d+)\.(\d+)\.(\d+)(?:-([0-9A-Za-z.-]+))?$/;
const H2_HEADING_RE = /^##[ \t]+([^\r\n]*)/gm;
const UNRELEASED_HEADING_RE = /^\[?unreleased\]?(?:[ \t]|$)/i;
const BRACKETED_RELEASE_RE = /^\[v?(\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?)\]/;
const BARE_RELEASE_RE = /^v?(\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?)(?:[ \t]|$)/;

export function parseVersion(raw, label = "version") {
  if (typeof raw !== "string") {
    throw new Error(`${label} must be a string, got ${typeof raw}`);
  }
  const trimmed = raw.trim();
  const m = SEMVER_RE.exec(trimmed);
  if (!m) {
    throw new Error(`invalid ${label}: ${JSON.stringify(raw)}`);
  }
  const major = Number(m[1]);
  const minor = Number(m[2]);
  const patch = Number(m[3]);
  const prerelease = m[4] ? m[4].split(".") : [];
  if (prerelease.some((id) => id.length === 0)) {
    throw new Error(`invalid ${label} prerelease identifier: ${JSON.stringify(raw)}`);
  }
  const normalized = `${major}.${minor}.${patch}${m[4] ? `-${m[4]}` : ""}`;
  return { major, minor, patch, prerelease, normalized };
}

export function compareVersions(aRaw, bRaw) {
  const a = typeof aRaw === "string" ? parseVersion(aRaw, "left version") : aRaw;
  const b = typeof bRaw === "string" ? parseVersion(bRaw, "right version") : bRaw;
  if (a.major !== b.major) return a.major > b.major ? 1 : -1;
  if (a.minor !== b.minor) return a.minor > b.minor ? 1 : -1;
  if (a.patch !== b.patch) return a.patch > b.patch ? 1 : -1;

  const aPre = a.prerelease;
  const bPre = b.prerelease;
  if (aPre.length === 0 && bPre.length === 0) return 0;
  if (aPre.length === 0) return 1;
  if (bPre.length === 0) return -1;

  const len = Math.min(aPre.length, bPre.length);
  for (let i = 0; i < len; i++) {
    const ai = aPre[i];
    const bi = bPre[i];
    if (ai === bi) continue;
    const aNum = /^\d+$/.test(ai);
    const bNum = /^\d+$/.test(bi);
    if (aNum && bNum) {
      const diff = Number(ai) - Number(bi);
      if (diff !== 0) return diff > 0 ? 1 : -1;
    } else if (aNum !== bNum) {
      return aNum ? -1 : 1;
    } else {
      return ai > bi ? 1 : -1;
    }
  }
  if (aPre.length !== bPre.length) return aPre.length > bPre.length ? 1 : -1;
  return 0;
}

export function parseChangelogHeading(headingText) {
  if (typeof headingText !== "string") return null;
  const trimmed = headingText.trim();
  const match = BRACKETED_RELEASE_RE.exec(trimmed) || BARE_RELEASE_RE.exec(trimmed);
  if (!match) return null;
  return parseVersion(match[1], "CHANGELOG.md version");
}

export function extractChangelogReleases(changelogText) {
  if (typeof changelogText !== "string") {
    throw new Error("CHANGELOG.md content must be a string");
  }
  const releases = [];
  H2_HEADING_RE.lastIndex = 0;
  for (const match of changelogText.matchAll(H2_HEADING_RE)) {
    const heading = match[1].trim();
    if (UNRELEASED_HEADING_RE.test(heading)) continue;
    const parsed = parseChangelogHeading(heading);
    if (parsed) releases.push(parsed.normalized);
  }
  return releases;
}

export function extractTopChangelogVersion(changelogText) {
  if (typeof changelogText !== "string") {
    throw new Error("CHANGELOG.md content must be a string");
  }
  H2_HEADING_RE.lastIndex = 0;
  for (const match of changelogText.matchAll(H2_HEADING_RE)) {
    const heading = match[1].trim();
    if (UNRELEASED_HEADING_RE.test(heading)) continue;
    const parsed = parseChangelogHeading(heading);
    if (!parsed) {
      throw new Error(`CHANGELOG.md top release heading is malformed: ${JSON.stringify(`## ${heading}`)}`);
    }
    return parsed;
  }
  throw new Error("CHANGELOG.md has no released version heading");
}

export function extractDownloadsVersion(downloadsText) {
  if (typeof downloadsText !== "string") {
    throw new Error("downloads.json content must be a string");
  }
  let parsed;
  try {
    parsed = JSON.parse(downloadsText);
  } catch (err) {
    throw new Error(`downloads.json is not valid JSON: ${err.message}`);
  }
  if (!parsed || typeof parsed !== "object" || Array.isArray(parsed)) {
    throw new Error("downloads.json must be a JSON object");
  }
  if (typeof parsed.version !== "string" || parsed.version.trim() === "") {
    throw new Error(`downloads.json: missing or empty version (${JSON.stringify(parsed.version)})`);
  }
  return parseVersion(parsed.version, "downloads.json version");
}

export function evaluateDeployGate({ changelogText, downloadsText, forceDeploy = false }) {
  const changelog = extractTopChangelogVersion(changelogText);
  const downloads = extractDownloadsVersion(downloadsText);
  const cmp = compareVersions(changelog, downloads);

  if (cmp < 0) {
    throw new Error(
      `version inversion: site/public/downloads.json (${downloads.normalized}) is ahead of CHANGELOG.md (${changelog.normalized})`,
    );
  }

  if (cmp === 0) {
    return {
      deploy: true,
      code: "DEPLOY_ALLOWED",
      downloadsVersion: downloads.normalized,
      changelogVersion: changelog.normalized,
      message: `DEPLOY_ALLOWED: downloads.json (${downloads.normalized}) matches CHANGELOG.md (${changelog.normalized}).`,
    };
  }

  if (forceDeploy) {
    return {
      deploy: true,
      code: "FORCE_DEPLOY",
      downloadsVersion: downloads.normalized,
      changelogVersion: changelog.normalized,
      message: `FORCE_DEPLOY: workflow_dispatch force_deploy=true overriding version mismatch (downloads.json=${downloads.normalized}, CHANGELOG.md=${changelog.normalized}).`,
    };
  }

  return {
    deploy: false,
    code: "SKIP_DEPLOY",
    downloadsVersion: downloads.normalized,
    changelogVersion: changelog.normalized,
    message: `SKIP_DEPLOY: CHANGELOG.md (${changelog.normalized}) is ahead of downloads.json (${downloads.normalized}); release preparation commit detected, skipping Cloudflare Pages deploy.`,
  };
}

function parseArgs(argv) {
  const opts = {
    changelog: "CHANGELOG.md",
    downloads: "site/public/downloads.json",
    forceDeploy: false,
    githubOutput: "",
  };
  for (let i = 0; i < argv.length; i++) {
    const arg = argv[i];
    if (arg === "--changelog") {
      if (i + 1 >= argv.length) throw new Error("--changelog requires a path");
      opts.changelog = argv[++i];
    } else if (arg === "--downloads") {
      if (i + 1 >= argv.length) throw new Error("--downloads requires a path");
      opts.downloads = argv[++i];
    } else if (arg === "--force-deploy") {
      opts.forceDeploy = true;
    } else if (arg === "--github-output") {
      if (i + 1 >= argv.length) throw new Error("--github-output requires a path");
      opts.githubOutput = argv[++i];
    } else {
      throw new Error(`unknown argument: ${arg}`);
    }
  }
  return opts;
}

function readRequiredFile(filePath, label) {
  const resolved = path.resolve(filePath);
  if (!fs.existsSync(resolved)) {
    throw new Error(`${label} not found at ${resolved}`);
  }
  return fs.readFileSync(resolved, "utf8");
}

function main() {
  const opts = parseArgs(process.argv.slice(2));
  const changelogText = readRequiredFile(opts.changelog, "CHANGELOG.md");
  const downloadsText = readRequiredFile(opts.downloads, "downloads.json");
  const result = evaluateDeployGate({
    changelogText,
    downloadsText,
    forceDeploy: opts.forceDeploy,
  });

  if (opts.githubOutput) {
    const lines = [
      `deploy=${result.deploy ? "true" : "false"}`,
      `code=${result.code}`,
      `downloads_version=${result.downloadsVersion}`,
      `changelog_version=${result.changelogVersion}`,
      `reason=${result.message}`,
    ].join("\n") + "\n";
    fs.appendFileSync(opts.githubOutput, lines, "utf8");
  }

  console.log(result.message);
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  try {
    main();
  } catch (err) {
    console.error(`DEPLOY_GATE_ERROR: ${err.message}`);
    process.exit(1);
  }
}
