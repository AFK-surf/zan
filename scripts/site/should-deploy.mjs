#!/usr/bin/env node
// Release deploy gate for Cloudflare Pages (.github/workflows/pages.yml).
//
// Prevents release-prep PRs (which add the upcoming release to CHANGELOG.md and
// site/public/changelog/index.html before that release is published) from
// publishing the unreleased changelog early: the site deploys only when the live
// feed (/r/latest.json) already names CHANGELOG.md's latest release, or a later one.
//
// Usage:
//   node scripts/site/should-deploy.mjs --latest <url of /r/latest.json> [--changelog CHANGELOG.md] [--force-deploy]
//     [--expected-version X.Y.Z] [--release-out <file>] [--github-output <file>]
//
// --expected-version: the release whose publishing asked for this deploy (release.yml). A feed still behind it is a
// stale answer, not a release preparation: the gate looks again, and fails if the feed never names it.
// --release-out: when the answer is to deploy, the release read from the feed is written there for
// render-downloads.mjs --release, so that the page carries the very release the gate judged.
//
// Exit codes:
//   0  Valid state; prints DEPLOY_ALLOWED / FORCE_DEPLOY / SKIP_DEPLOY.
//   1  Fail-closed error (missing/invalid CHANGELOG.md, a live feed that cannot be read, or one behind --expected-version).
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

import { fromLatestEnvelope } from "../../site/public/release.js";
import { takenRelease } from "./render-downloads.mjs";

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

export function evaluateDeployGate({ changelogText, liveVersion, forceDeploy = false }) {
  const changelog = extractTopChangelogVersion(changelogText);
  const live = parseVersion(liveVersion, "live release version");
  const versions = { liveVersion: live.normalized, changelogVersion: changelog.normalized };

  const cmp = compareVersions(changelog, live);
  if (cmp <= 0) {
    return {
      deploy: true,
      code: "DEPLOY_ALLOWED",
      ...versions,
      // (nothing unpublished can leak, but a release is online that CHANGELOG.md, and so the changelog page, does not have)
      warning: cmp < 0 ? `the live release (${live.normalized}) is ahead of CHANGELOG.md (${changelog.normalized}): the changelog page will not list it` : "",
      message: `DEPLOY_ALLOWED: CHANGELOG.md (${changelog.normalized}) is published (live release ${live.normalized}).`,
    };
  }

  if (forceDeploy) {
    return {
      deploy: true,
      code: "FORCE_DEPLOY",
      ...versions,
      message: `FORCE_DEPLOY: workflow_dispatch force_deploy=true overriding version mismatch (live release=${live.normalized}, CHANGELOG.md=${changelog.normalized}).`,
    };
  }

  return {
    deploy: false,
    code: "SKIP_DEPLOY",
    ...versions,
    message: `SKIP_DEPLOY: CHANGELOG.md (${changelog.normalized}) is ahead of the live release (${live.normalized}); release preparation commit detected, skipping Cloudflare Pages deploy.`,
  };
}
const LOOKS = 4;

// The release the feed at `url` names, as the page takes it. The feed is looked at up to LOOKS times, a pause apart,
// while it cannot be read or is behind `expected`; then that is an error.
export async function liveRelease(url, { expected = "", pauseMs = 10000 } = {}) {
  let failure;
  for (let look = 1; look <= LOOKS; look++) {
    if (look > 1) await new Promise((resolve) => setTimeout(resolve, pauseMs));
    try {
      const response = await fetch(url, { signal: AbortSignal.timeout(15000) });
      if (!response.ok) throw new Error(`HTTP ${response.status}`);
      const release = takenRelease(fromLatestEnvelope(await response.json()));
      if (!expected || compareVersions(release.version, expected) >= 0) return release;
      failure = `the live release at ${url} is ${release.version} after ${look} looks; release ${parseVersion(expected, "--expected-version").normalized} was expected`;
    } catch (err) {
      failure = `cannot read the live release at ${url}: ${err.cause?.message || err.message}`;
    }
  }
  throw new Error(failure);
}

function parseArgs(argv) {
  const opts = {
    changelog: "CHANGELOG.md",
    latest: "",
    expectedVersion: "",
    releaseOut: "",
    forceDeploy: false,
    githubOutput: "",
  };
  for (let i = 0; i < argv.length; i++) {
    const arg = argv[i];
    if (arg === "--changelog") {
      if (i + 1 >= argv.length) throw new Error("--changelog requires a path");
      opts.changelog = argv[++i];
    } else if (arg === "--latest") {
      if (i + 1 >= argv.length) throw new Error("--latest requires a URL");
      opts.latest = argv[++i];
    } else if (arg === "--expected-version") {
      if (i + 1 >= argv.length) throw new Error("--expected-version requires a version");
      opts.expectedVersion = parseVersion(argv[++i], "--expected-version").normalized;
    } else if (arg === "--release-out") {
      if (i + 1 >= argv.length) throw new Error("--release-out requires a path");
      opts.releaseOut = argv[++i];
    } else if (arg === "--force-deploy") {
      opts.forceDeploy = true;
    } else if (arg === "--github-output") {
      if (i + 1 >= argv.length) throw new Error("--github-output requires a path");
      opts.githubOutput = argv[++i];
    } else {
      throw new Error(`unknown argument: ${arg}`);
    }
  }
  if (!opts.latest) throw new Error("--latest <url of /r/latest.json> is required");
  return opts;
}

function readRequiredFile(filePath, label) {
  const resolved = path.resolve(filePath);
  if (!fs.existsSync(resolved)) {
    throw new Error(`${label} not found at ${resolved}`);
  }
  return fs.readFileSync(resolved, "utf8");
}

async function main() {
  const opts = parseArgs(process.argv.slice(2));
  const changelogText = readRequiredFile(opts.changelog, "CHANGELOG.md");
  const release = await liveRelease(opts.latest, {
    expected: opts.expectedVersion,
    pauseMs: Number(process.env.SHOULD_DEPLOY_RETRY_MS || 10000),
  });
  const result = evaluateDeployGate({ changelogText, liveVersion: release.version, forceDeploy: opts.forceDeploy });
  if (result.deploy && opts.releaseOut) fs.writeFileSync(opts.releaseOut, JSON.stringify(release) + "\n");

  if (opts.githubOutput) {
    const lines = [
      `deploy=${result.deploy ? "true" : "false"}`,
      `code=${result.code}`,
      `live_version=${result.liveVersion}`,
      `changelog_version=${result.changelogVersion}`,
      `reason=${result.message}`,
    ].join("\n") + "\n";
    fs.appendFileSync(opts.githubOutput, lines, "utf8");
  }

  if (result.warning) console.log(`::warning::${result.warning}`);
  console.log(result.message);
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  main().catch((err) => {
    console.error(`DEPLOY_GATE_ERROR: ${err.message}`);
    process.exit(1);
  });
}
