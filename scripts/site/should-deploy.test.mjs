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
  extractTopChangelogVersion,
} from "./should-deploy.mjs";

const root = fileURLToPath(new URL("../..", import.meta.url));
const gateScript = path.join(root, "scripts/site/should-deploy.mjs");

// The feed as it is served at /r/latest.json, naming `version`; a data: URL, so that the gate fetches it with no server.
function feed(version) {
  const manifest = {
    version,
    platforms: {
      "darwin-arm64": { installer: { url: `releases/${version}/Zan-${version}-darwin-arm64.dmg` } },
      "win32-x64": { installer: { url: `releases/${version}/Zan-Setup-${version}-win32-x64.exe` } },
    },
  };
  const envelope = JSON.stringify({ signed: Buffer.from(JSON.stringify(manifest)).toString("base64") });
  return "data:application/json;base64," + Buffer.from(envelope).toString("base64");
}

function runGateCli({ changelog, latest, forceDeploy = false, writeOutput = false }) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-deploy-gate-"));
  try {
    const changelogPath = path.join(dir, "CHANGELOG.md");
    const outputPath = path.join(dir, "github-output.txt");
    if (changelog !== null) fs.writeFileSync(changelogPath, changelog, "utf8");

    const args = [gateScript, "--changelog", changelogPath, "--latest", latest];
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

test("the live release is CHANGELOG.md's latest: deploy", () => {
  const r = runGateCli({
    changelog: "# Changelog\n\n## [Unreleased]\n\n## [0.5.16] - 2026-12-21\n\n- release\n",
    latest: feed("0.5.16"),
    writeOutput: true,
  });
  assert.equal(r.code, 0, r.stderr);
  assert.match(r.stdout, /DEPLOY_ALLOWED/);
  assert.equal(r.outputs.deploy, "true");
  assert.equal(r.outputs.code, "DEPLOY_ALLOWED");
  assert.equal(r.outputs.live_version, "0.5.16");
  assert.equal(r.outputs.changelog_version, "0.5.16");
});

test("supports unbracketed headings and leading v prefix normalization", () => {
  const res = evaluateDeployGate({
    changelogText: "# Changelog\n\n## v0.5.16 - 2026-12-21\n",
    liveVersion: "v0.5.16",
  });
  assert.equal(res.deploy, true);
  assert.equal(res.code, "DEPLOY_ALLOWED");
  assert.equal(res.liveVersion, "0.5.16");
  assert.equal(res.changelogVersion, "0.5.16");
});

test("release preparation (CHANGELOG.md ahead of the live release) skips deploy with exit 0", () => {
  const r = runGateCli({
    changelog: "# Changelog\n\n## [Unreleased]\n\n## [0.5.16] - 2026-12-21\n\n## [0.5.15] - 2026-12-21\n",
    latest: feed("0.5.15"),
    writeOutput: true,
  });
  assert.equal(r.code, 0, r.stderr);
  assert.match(r.stdout, /SKIP_DEPLOY/);
  assert.match(r.stdout, /0\.5\.16/);
  assert.match(r.stdout, /0\.5\.15/);
  assert.equal(r.outputs.deploy, "false");
  assert.equal(r.outputs.code, "SKIP_DEPLOY");
  assert.equal(r.outputs.live_version, "0.5.15");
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
    latest: feed("0.5.15"),
    forceDeploy: true,
    writeOutput: true,
  });
  assert.equal(r.code, 0, r.stderr);
  assert.match(r.stdout, /FORCE_DEPLOY/);
  assert.equal(r.outputs.deploy, "true");
  assert.equal(r.outputs.code, "FORCE_DEPLOY");
});

test("a live release ahead of CHANGELOG.md deploys: what the page would say is already published", () => {
  const r = runGateCli({
    changelog: "# Changelog\n\n## [0.5.15] - 2026-12-21\n",
    latest: feed("0.5.16"),
    writeOutput: true,
  });
  assert.equal(r.code, 0, r.stderr);
  assert.equal(r.outputs.code, "DEPLOY_ALLOWED");
});

test("a live release that cannot be read fails, with or without force_deploy", () => {
  const changelog = "# Changelog\n\n## [0.5.16] - 2026-12-21\n";
  const noRelease = "data:application/json," + encodeURIComponent(JSON.stringify({ signed: Buffer.from("{}").toString("base64") }));
  for (const forceDeploy of [false, true]) {
    // (nothing listens on port 1: the connection is refused at once)
    const unreachable = runGateCli({ changelog, latest: "http://127.0.0.1:1/r/latest.json", forceDeploy, writeOutput: true });
    assert.notEqual(unreachable.code, 0, `expected non-zero exit (forceDeploy=${forceDeploy})`);
    assert.match(unreachable.stderr, /DEPLOY_GATE_ERROR: cannot read the live release at http:\/\/127\.0\.0\.1:1\/r\/latest\.json/);
    assert.deepEqual(unreachable.outputs, {});

    const empty = runGateCli({ changelog, latest: noRelease, forceDeploy });
    assert.notEqual(empty.code, 0);
    assert.match(empty.stderr, /DEPLOY_GATE_ERROR: cannot read the live release at data:.*names no release/);
  }
});

test("a missing or malformed CHANGELOG.md fails closed", () => {
  const missingChangelog = runGateCli({ changelog: null, latest: feed("0.5.16") });
  assert.notEqual(missingChangelog.code, 0);
  assert.match(missingChangelog.stderr, /CHANGELOG\.md not found/);

  const noReleaseHeading = runGateCli({
    changelog: "# Changelog\n\n## [Unreleased]\n\n- WIP\n",
    latest: feed("0.5.16"),
  });
  assert.notEqual(noReleaseHeading.code, 0);
  assert.match(noReleaseHeading.stderr, /has no released version heading/);

  assert.throws(() => extractTopChangelogVersion("## [0.5.16 - broken\n"), /top release heading is malformed/);
});

test("bracketed top heading without space after closing bracket still parses as top release (no fallthrough)", () => {
  const changelog = "# Changelog\n\n## [Unreleased]\n\n## [0.5.16]- 2026-12-21\n\n## [0.5.15] - 2026-12-21\n";
  assert.deepEqual(extractChangelogReleases(changelog), ["0.5.16", "0.5.15"]);

  const r = runGateCli({
    changelog,
    latest: feed("0.5.15"),
    writeOutput: true,
  });
  assert.equal(r.code, 0, r.stderr);
  assert.match(r.stdout, /SKIP_DEPLOY/);
  assert.equal(r.outputs.deploy, "false");
  assert.equal(r.outputs.code, "SKIP_DEPLOY");
  assert.equal(r.outputs.live_version, "0.5.15");
  assert.equal(r.outputs.changelog_version, "0.5.16");
});

test("malformed first release heading fails closed instead of falling back to an older release", () => {
  const r = runGateCli({
    changelog: "# Changelog\n\n## [Unreleased]\n\n## [0.5.16 - broken\n\n## [0.5.15] - 2026-12-21\n",
    latest: feed("0.5.15"),
    writeOutput: true,
  });
  assert.notEqual(r.code, 0, "expected non-zero exit for malformed first release heading");
  assert.match(r.stderr, /DEPLOY_GATE_ERROR:.*top release heading is malformed/);
});
