import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawn, spawnSync } from "node:child_process";
import http from "node:http";
import { once } from "node:events";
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
function envelope(version) {
  const manifest = {
    version,
    platforms: {
      "darwin-arm64": { installer: { url: `releases/${version}/Zan-${version}-darwin-arm64.dmg` } },
      "win32-x64": { installer: { url: `releases/${version}/Zan-Setup-${version}-win32-x64.exe` } },
    },
  };
  return JSON.stringify({ signed: Buffer.from(JSON.stringify(manifest)).toString("base64") });
}
const feed = (version) => "data:application/json;base64," + Buffer.from(envelope(version)).toString("base64");

function runGateCli({ changelog, latest, forceDeploy = false, writeOutput = false, more = [] }) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-deploy-gate-"));
  try {
    const changelogPath = path.join(dir, "CHANGELOG.md");
    const outputPath = path.join(dir, "github-output.txt");
    if (changelog !== null) fs.writeFileSync(changelogPath, changelog, "utf8");

    const args = [gateScript, "--changelog", changelogPath, "--latest", latest];
    if (forceDeploy) args.push("--force-deploy");
    if (writeOutput) args.push("--github-output", outputPath);

    args.push(...more);
    // (the gate looks again after a pause when the feed cannot be read or is behind: no pause here)
    const proc = spawnSync(process.execPath, args, { encoding: "utf8", env: { ...process.env, SHOULD_DEPLOY_RETRY_MS: "1" } });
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
    assert.match(empty.stderr, /DEPLOY_GATE_ERROR: cannot read the live release at data:.*is no release the page takes/);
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

test("a live release ahead of CHANGELOG.md deploys with a warning; one that matches has none", () => {
  const changelog = "# Changelog\n\n## [0.5.15] - 2026-12-21\n";
  const ahead = runGateCli({ changelog, latest: feed("0.5.16") });
  assert.equal(ahead.code, 0, ahead.stderr);
  assert.match(ahead.stdout, /^::warning::the live release \(0\.5\.16\) is ahead of CHANGELOG\.md \(0\.5\.15\)/m);
  const same = runGateCli({ changelog, latest: feed("0.5.15") });
  assert.doesNotMatch(same.stdout, /::warning::/);
});

test("the reserved placeholder release 0.0.0 is no live release", () => {
  const r = runGateCli({ changelog: "# Changelog\n\n## [0.5.16] - 2026-12-21\n", latest: feed("0.0.0"), forceDeploy: true });
  assert.notEqual(r.code, 0);
  assert.match(r.stderr, /DEPLOY_GATE_ERROR: cannot read the live release at data:.*0\.0\.0 is the placeholder/);
});

test("the release the gate read is handed on in a file, only when it says deploy", () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-deploy-gate-out-"));
  try {
    const changelog = "# Changelog\n\n## [0.5.16] - 2026-12-21\n";
    const out = path.join(dir, "release.json");
    const skip = runGateCli({ changelog, latest: feed("0.5.15"), more: ["--release-out", out] });
    assert.match(skip.stdout, /SKIP_DEPLOY/);
    assert.equal(fs.existsSync(out), false);
    const go = runGateCli({ changelog, latest: feed("0.5.16"), more: ["--release-out", out] });
    assert.match(go.stdout, /DEPLOY_ALLOWED/);
    const release = JSON.parse(fs.readFileSync(out, "utf8"));
    assert.equal(release.version, "0.5.16");
    assert.equal(release.windows.url, "/r/releases/0.5.16/Zan-Setup-0.5.16-win32-x64.exe");
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

// A feed that answers with each of `versions` in turn, then keeps answering the last.
async function withFeed(versions, fn) {
  let asked = 0;
  const server = http.createServer((req, res) => {
    res.setHeader("Content-Type", "application/json");
    res.end(envelope(versions[Math.min(asked++, versions.length - 1)]));
  });
  server.listen(0, "127.0.0.1");
  await once(server, "listening");
  try {
    return await fn(`http://127.0.0.1:${server.address().port}/r/latest.json`, () => asked);
  } finally {
    server.close();
  }
}

async function runGateAsync(changelog, args) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-deploy-gate-"));
  try {
    fs.writeFileSync(path.join(dir, "CHANGELOG.md"), changelog);
    const child = spawn(process.execPath, [gateScript, "--changelog", path.join(dir, "CHANGELOG.md"), ...args], { env: { ...process.env, SHOULD_DEPLOY_RETRY_MS: "1" } });
    let out = "";
    child.stdout.on("data", (d) => { out += d; });
    child.stderr.on("data", (d) => { out += d; });
    const [code] = await once(child, "close");
    return { code, out };
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
}

test("a deploy asked for by a release waits for the feed to name that release, and fails when it never does", async () => {
  const changelog = "# Changelog\n\n## [0.5.16] - 2026-12-21\n\n## [0.5.15] - 2026-12-21\n";
  // (a feed still on the release before, twice, then the new one: the gate looks again and deploys)
  await withFeed(["0.5.15", "0.5.15", "0.5.16"], async (url, asked) => {
    const r = await runGateAsync(changelog, ["--latest", url, "--expected-version", "0.5.16"]);
    assert.equal(r.code, 0, r.out);
    assert.match(r.out, /DEPLOY_ALLOWED: CHANGELOG\.md \(0\.5\.16\)/);
    assert.equal(asked(), 3);
  });
  // (a feed that stays behind: without the release's word this is a release preparation and skips; with it, a failure)
  await withFeed(["0.5.15"], async (url, asked) => {
    const plain = await runGateAsync(changelog, ["--latest", url]);
    assert.equal(plain.code, 0, plain.out);
    assert.match(plain.out, /SKIP_DEPLOY/);
    assert.equal(asked(), 1);
    const r = await runGateAsync(changelog, ["--latest", url, "--expected-version", "0.5.16"]);
    assert.equal(r.code, 1, r.out);
    assert.match(r.out, /DEPLOY_GATE_ERROR: the live release at \S+ is 0\.5\.15 after 4 looks; release 0\.5\.16 was expected/);
    assert.equal(asked(), 1 + 4);
  });
});
