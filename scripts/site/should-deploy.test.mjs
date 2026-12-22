import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { fileURLToPath } from "node:url";

import {
  compareVersions,
  evaluateDeployGate,
  extractChangelogReleases,
  extractDownloadsVersion,
  extractTopChangelogVersion,
} from "./should-deploy.mjs";

const root = fileURLToPath(new URL("../..", import.meta.url));
const gateScript = path.join(root, "scripts/site/should-deploy.mjs");

function runGateCli({ changelog, downloads, forceDeploy = false, writeOutput = false }) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-deploy-gate-"));
  try {
    const changelogPath = path.join(dir, "CHANGELOG.md");
    const downloadsPath = path.join(dir, "downloads.json");
    const outputPath = path.join(dir, "github-output.txt");
    if (changelog !== null) fs.writeFileSync(changelogPath, changelog, "utf8");
    if (downloads !== null) fs.writeFileSync(downloadsPath, downloads, "utf8");

    const args = [gateScript, "--changelog", changelogPath, "--downloads", downloadsPath];
    if (forceDeploy) args.push("--force-deploy");
    if (writeOutput) args.push("--github-output", outputPath);

    const proc = spawnSync(process.execPath, args, { encoding: "utf8" });
    const outputs = {};
    if (writeOutput && fs.existsSync(outputPath)) {
      for (const line of fs.readFileSync(outputPath, "utf8").split("\n")) {
        if (!line) continue;
        const eq = line.indexOf("=");
        if (eq > 0) outputs[line.slice(0, eq)] = line.slice(eq + 1);
      }
    }
    return {
      code: proc.status,
      stdout: proc.stdout,
      stderr: proc.stderr,
      outputs,
    };
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
}

function hasGitCommit(rev) {
  const proc = spawnSync("git", ["-C", root, "cat-file", "-e", `${rev}^{commit}`], {
    encoding: "utf8",
  });
  return proc.status === 0;
}

function gitShow(rev, file) {
  const proc = spawnSync("git", ["-C", root, "show", `${rev}:${file}`], {
    encoding: "utf8",
  });
  assert.equal(proc.status, 0, `git show ${rev}:${file} failed: ${proc.stderr}`);
  return proc.stdout;
}

test("matching versions (downloads == changelog) allow deploy", () => {
  const r = runGateCli({
    changelog: "# Changelog\n\n## [Unreleased]\n\n## [0.5.16] - 2026-12-21\n\n- release\n",
    downloads: JSON.stringify({ version: "0.5.16" }),
    writeOutput: true,
  });
  assert.equal(r.code, 0, r.stderr);
  assert.match(r.stdout, /DEPLOY_ALLOWED/);
  assert.equal(r.outputs.deploy, "true");
  assert.equal(r.outputs.code, "DEPLOY_ALLOWED");
  assert.equal(r.outputs.downloads_version, "0.5.16");
  assert.equal(r.outputs.changelog_version, "0.5.16");
});

test("supports unbracketed headings and leading v prefix normalization", () => {
  const res = evaluateDeployGate({
    changelogText: "# Changelog\n\n## v0.5.16 - 2026-12-21\n",
    downloadsText: JSON.stringify({ version: "v0.5.16" }),
  });
  assert.equal(res.deploy, true);
  assert.equal(res.code, "DEPLOY_ALLOWED");
  assert.equal(res.downloadsVersion, "0.5.16");
  assert.equal(res.changelogVersion, "0.5.16");
});

test("release preparation state (changelog > downloads) skips deploy with exit 0", () => {
  const r = runGateCli({
    changelog: "# Changelog\n\n## [Unreleased]\n\n## [0.5.16] - 2026-12-21\n\n## [0.5.15] - 2026-12-21\n",
    downloads: JSON.stringify({ version: "0.5.15" }),
    writeOutput: true,
  });
  assert.equal(r.code, 0, r.stderr);
  assert.match(r.stdout, /SKIP_DEPLOY/);
  assert.match(r.stdout, /0\.5\.16/);
  assert.match(r.stdout, /0\.5\.15/);
  assert.equal(r.outputs.deploy, "false");
  assert.equal(r.outputs.code, "SKIP_DEPLOY");
  assert.equal(r.outputs.downloads_version, "0.5.15");
  assert.equal(r.outputs.changelog_version, "0.5.16");
});

test("semver comparison handles multi-digit minor/patch and prereleases", () => {
  assert.equal(compareVersions("0.5.10", "0.5.9"), 1);
  assert.equal(compareVersions("0.5.9", "0.5.10"), -1);
  assert.equal(compareVersions("0.5.16", "0.5.16-rc.1"), 1);
  assert.equal(compareVersions("0.5.16-rc.2", "0.5.16-rc.10"), -1);
  assert.equal(compareVersions("v0.5.16", "0.5.16"), 0);
});

test("force_deploy overrides release preparation skip", () => {
  const r = runGateCli({
    changelog: "# Changelog\n\n## [0.5.16] - 2026-12-21\n",
    downloads: JSON.stringify({ version: "0.5.15" }),
    forceDeploy: true,
    writeOutput: true,
  });
  assert.equal(r.code, 0, r.stderr);
  assert.match(r.stdout, /FORCE_DEPLOY/);
  assert.equal(r.outputs.deploy, "true");
  assert.equal(r.outputs.code, "FORCE_DEPLOY");
});

test("version inversion (downloads > changelog) fails closed even with force_deploy", () => {
  for (const forceDeploy of [false, true]) {
    const r = runGateCli({
      changelog: "# Changelog\n\n## [0.5.15] - 2026-12-21\n",
      downloads: JSON.stringify({ version: "0.5.16" }),
      forceDeploy,
    });
    assert.notEqual(r.code, 0, `expected non-zero exit (forceDeploy=${forceDeploy})`);
    assert.match(r.stderr, /DEPLOY_GATE_ERROR:.*version inversion/);
  }
});

test("missing files or malformed versions fail closed", () => {
  const missingDownloads = runGateCli({
    changelog: "# Changelog\n\n## [0.5.16] - 2026-12-21\n",
    downloads: null,
  });
  assert.notEqual(missingDownloads.code, 0);
  assert.match(missingDownloads.stderr, /downloads\.json not found/);

  const missingChangelog = runGateCli({
    changelog: null,
    downloads: JSON.stringify({ version: "0.5.16" }),
  });
  assert.notEqual(missingChangelog.code, 0);
  assert.match(missingChangelog.stderr, /CHANGELOG\.md not found/);

  const badJson = runGateCli({
    changelog: "# Changelog\n\n## [0.5.16] - 2026-12-21\n",
    downloads: "{not-json",
  });
  assert.notEqual(badJson.code, 0);
  assert.match(badJson.stderr, /not valid JSON/);

  const emptyVersion = runGateCli({
    changelog: "# Changelog\n\n## [0.5.16] - 2026-12-21\n",
    downloads: JSON.stringify({ version: "" }),
  });
  assert.notEqual(emptyVersion.code, 0);
  assert.match(emptyVersion.stderr, /missing or empty version/);

  const badVersion = runGateCli({
    changelog: "# Changelog\n\n## [0.5.16] - 2026-12-21\n",
    downloads: JSON.stringify({ version: "latest" }),
  });
  assert.notEqual(badVersion.code, 0);
  assert.match(badVersion.stderr, /invalid downloads\.json version/);

  const noReleaseHeading = runGateCli({
    changelog: "# Changelog\n\n## [Unreleased]\n\n- WIP\n",
    downloads: JSON.stringify({ version: "0.5.16" }),
  });
  assert.notEqual(noReleaseHeading.code, 0);
  assert.match(noReleaseHeading.stderr, /has no released version heading/);

  assert.throws(() => extractTopChangelogVersion("## [0.5.16 - broken\n"), /top release heading is malformed/);
  assert.throws(() => extractDownloadsVersion("[]"), /must be a JSON object/);
});

test("bracketed top heading without space after closing bracket still parses as top release (no fallthrough)", () => {
  const changelog = "# Changelog\n\n## [Unreleased]\n\n## [0.5.16]- 2026-12-21\n\n## [0.5.15] - 2026-12-21\n";
  assert.deepEqual(extractChangelogReleases(changelog), ["0.5.16", "0.5.15"]);

  const r = runGateCli({
    changelog,
    downloads: JSON.stringify({ version: "0.5.15" }),
    writeOutput: true,
  });
  assert.equal(r.code, 0, r.stderr);
  assert.match(r.stdout, /SKIP_DEPLOY/);
  assert.equal(r.outputs.deploy, "false");
  assert.equal(r.outputs.code, "SKIP_DEPLOY");
  assert.equal(r.outputs.downloads_version, "0.5.15");
  assert.equal(r.outputs.changelog_version, "0.5.16");
});

test("malformed first release heading fails closed instead of falling back to an older release", () => {
  const r = runGateCli({
    changelog: "# Changelog\n\n## [Unreleased]\n\n## [0.5.16 - broken\n\n## [0.5.15] - 2026-12-21\n",
    downloads: JSON.stringify({ version: "0.5.15" }),
    writeOutput: true,
  });
  assert.notEqual(r.code, 0, "expected non-zero exit for malformed first release heading");
  assert.match(r.stderr, /DEPLOY_GATE_ERROR:.*top release heading is malformed/);
});

test("historical commit replay: 28f12b7d (prepare Zan 0.5.16) skips deploy, e81865bc (update website downloads) allows deploy", (t) => {
  if (!hasGitCommit("28f12b7d") || !hasGitCommit("e81865bc")) {
    // Shallow CI checkouts (fetch-depth: 1) do not contain historical commits;
    // the exact state transitions are still covered by unit tests above.
    t.skip("historical commits 28f12b7d / e81865bc not present in shallow checkout");
    return;
  }

  const prep = runGateCli({
    changelog: gitShow("28f12b7d", "CHANGELOG.md"),
    downloads: gitShow("28f12b7d", "site/public/downloads.json"),
    writeOutput: true,
  });
  assert.equal(prep.code, 0, prep.stderr);
  assert.equal(prep.outputs.deploy, "false");
  assert.equal(prep.outputs.code, "SKIP_DEPLOY");
  assert.equal(prep.outputs.downloads_version, "0.5.15");
  assert.equal(prep.outputs.changelog_version, "0.5.16");

  const post = runGateCli({
    changelog: gitShow("e81865bc", "CHANGELOG.md"),
    downloads: gitShow("e81865bc", "site/public/downloads.json"),
    writeOutput: true,
  });
  assert.equal(post.code, 0, post.stderr);
  assert.equal(post.outputs.deploy, "true");
  assert.equal(post.outputs.code, "DEPLOY_ALLOWED");
  assert.equal(post.outputs.downloads_version, "0.5.16");
  assert.equal(post.outputs.changelog_version, "0.5.16");
});
