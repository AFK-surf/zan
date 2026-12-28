import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { readPatchSurface } from "./build-mac-host.mjs";
import {
  cleanupGcpResources,
  finalizeWinHostArtifacts,
  formatReuseDiskCommand,
  inferPrevWinEngineVersion,
  loadReleaseConfig,
  parseReleaseArgs,
  renderVmStartupScript,
  resolveBuildCommit,
  resourceNames,
  runWinRelease,
  validateBashSyntax,
} from "./gcp-win-release.mjs";

const repoDir = path.resolve(path.dirname(new URL(import.meta.url).pathname), "..", "..");
const headSha = execFileSync("git", ["-C", repoDir, "rev-parse", "HEAD^{commit}"], { encoding: "utf8" }).trim();
const testPioncTmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-gcp-win-pionc-"));
const testPioncBin = path.join(testPioncTmp, process.platform === "win32" ? "pionc.exe" : "pionc2");
fs.writeFileSync(testPioncBin, "#!/bin/sh\nexit 0\n", { mode: 0o755 });
process.on("exit", () => fs.rmSync(testPioncTmp, { recursive: true, force: true }));
const testPioncEnv = { PIONC: testPioncBin };

function makeSampleWinZip(tmp, { full = false, chromiumVersion = "" } = {}) {
  const hostDir = path.join(tmp, `host-stage-${Math.random().toString(36).slice(2)}`, "zan-host-win32-x64");
  fs.mkdirSync(hostDir, { recursive: true });
  const files = full
    ? ["chrome.exe", "chrome.dll", "chrome_elf.dll", "icudtl.dat", "resources.pak", "snapshot_blob.bin"]
    : ["chrome.exe", "chrome.dll", "chrome_elf.dll"];
  for (const fn of files) fs.writeFileSync(path.join(hostDir, fn), `MZ-${fn}`);
  if (full) {
    fs.mkdirSync(path.join(hostDir, "locales"), { recursive: true });
    fs.writeFileSync(path.join(hostDir, "locales", "en-US.pak"), "Customize Zan");
    if (chromiumVersion) fs.writeFileSync(path.join(hostDir, `${chromiumVersion}.manifest`), "<assembly/>");
  }
  const zipPath = path.join(tmp, `sample-${Math.random().toString(36).slice(2)}.zip`);
  execFileSync("python3", [
    "-c",
    `import os, sys, zipfile
root, out = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as zf:
  for dp, _, fns in os.walk(root):
    for fn in sorted(fns):
      fp = os.path.join(dp, fn)
      zf.write(fp, os.path.relpath(fp, os.path.dirname(root)).replace("\\\\", "/"))`,
    hostDir, zipPath,
  ]);
  const sha256 = execFileSync("shasum", ["-a", "256", zipPath], { encoding: "utf8" }).split(/\s+/)[0];
  return { zipPath, sha256, bytes: fs.statSync(zipPath).size };
}

// Tracks live GCP resources (disks, instances, snapshots, nats, routers, gcs) so tests assert resource end-state.
function createFakeGcp({ sampleZip, sampleSha, sampleBytes, runId = "run-1", hooks = {} } = {}) {
  const state = {
    disks: new Set(), instances: new Set(), snapshots: new Set(), nats: new Set(), routers: new Set(),
    createdDisks: [], deletedDisks: [], deletedInstances: [], createdInstances: [],
    createdRouters: [], createdNats: [], uploadedGcs: [], deletedGcs: [],
    events: [], childEnvs: [],
  };
  const zoneOf = (args) => (args.find((a) => a.startsWith("--zone=")) || "--zone=us-central1-c").replace("--zone=", "");
  const run = (cmd, args, runOpts) => {
    if (cmd !== "sentry-cli" && runOpts?.env) state.childEnvs.push({ cmd, hasToken: "SENTRY_AUTH_TOKEN" in runOpts.env });
    if (hooks.before) {
      const r = hooks.before(cmd, args, runOpts, state);
      if (r !== undefined) return r;
    }
    if (cmd === "git" && args.includes("--porcelain")) return "";
    if (cmd === "git" && (args.includes("ls-tree") || args.includes("show"))) return execFileSync(cmd, args, runOpts);
    if (cmd === "git" && args.includes("rev-parse")) return args.includes("HEAD^{commit}") ? `${headSha}\n` : execFileSync(cmd, args, runOpts);
    if (cmd === "git" && args.includes("archive")) { fs.writeFileSync(args[args.indexOf("-o") + 1], "fake-tar-gz"); return ""; }
    if (cmd === "bash" && args[0] === "-n") return execFileSync(cmd, args, runOpts);
    if (cmd === "unzip") return execFileSync(cmd, args, runOpts);
    if (path.basename(String(cmd)) === "pionc") return "";
    if (cmd.endsWith("zan-release-tool") || args[0] === "tree-hash") return `${"a".repeat(64)}\n`;
    if (cmd === "gcloud") {
      if (args[1] === "disks" && args[2] === "create") { state.disks.add(`${zoneOf(args)}:${args[3]}`); state.createdDisks.push(`${zoneOf(args)}:${args[3]}`); return ""; }
      if (args[1] === "disks" && args[2] === "describe") {
        if (hooks.diskDescribe) return hooks.diskDescribe(args, state);
        if (zoneOf(args) === "us-central1-c" || state.disks.has(`${zoneOf(args)}:${args[3]}`)) return "READY\n";
        throw Object.assign(new Error("not found"), { stderr: "ERROR: (gcloud.compute.disks.describe) The resource was not found" });
      }
      if (args[1] === "disks" && args[2] === "delete") { state.disks.delete(`${zoneOf(args)}:${args[3]}`); state.deletedDisks.push(`${zoneOf(args)}:${args[3]}`); state.events.push("disk-delete"); return ""; }
      if (args[1] === "instances" && args[2] === "create") {
        if (hooks.instanceCreate) { const r = hooks.instanceCreate(args, state); if (r !== undefined) return r; }
        state.instances.add(`${zoneOf(args)}:${args[3]}`);
        state.createdInstances.push({ zone: zoneOf(args), name: args[3], args });
        return "";
      }
      if (args[1] === "instances" && args[2] === "delete") { state.instances.delete(`${zoneOf(args)}:${args[3]}`); state.deletedInstances.push(`${zoneOf(args)}:${args[3]}`); return ""; }
      if (args[1] === "snapshots" && args[2] === "create") { state.snapshots.add(args[3]); state.events.push("snapshot-create"); return ""; }
      if (args[1] === "snapshots" && args[2] === "describe") {
        if (hooks.snapshotDescribe) return hooks.snapshotDescribe(args, state);
        if (state.snapshots.has(args[3])) { state.events.push("snapshot-describe-ready"); return "READY\n"; }
        throw Object.assign(new Error("not found"), { stderr: "NOT_FOUND" });
      }
      if (args[1] === "routers" && args[2] === "create") { state.routers.add(args[3]); state.createdRouters.push(args[3]); return ""; }
      if (args[1] === "routers" && args[2] === "delete") { state.routers.delete(args[3]); return ""; }
      if (args[1] === "routers" && args[2] === "nats" && args[3] === "create") { state.nats.add(args[4]); state.createdNats.push(args[4]); return ""; }
      if (args[1] === "routers" && args[2] === "nats" && args[3] === "delete") { state.nats.delete(args[4]); return ""; }
      if (args[0] === "storage" && args[1] === "rm") { state.deletedGcs.push(args[3]); return ""; }
      if (args[0] === "storage" && args[1] === "ls") return "gs://bucket/RESULT.json\n";
      if (args[0] === "storage" && args[1] === "cp" && String(args[3]).startsWith("gs://")) { state.uploadedGcs.push(args[3]); return ""; }
      if (args[0] === "storage" && args[1] === "cp" && args[2].endsWith("/RESULT.json")) {
        fs.writeFileSync(args[3], JSON.stringify({ runId, ok: true, hostSha256: sampleSha, hostBytes: sampleBytes }));
        return "";
      }
      if (args[0] === "storage" && args[1] === "cp" && args[2].endsWith("/host.zip") && sampleZip) {
        fs.copyFileSync(sampleZip, args[3]);
        state.events.push("download-host-zip");
        return "";
      }
      return "";
    }
    return "";
  };
  return { state, run };
}

test("loadReleaseConfig, parseReleaseArgs, and formatReuseDiskCommand validate all flags and defaults", (t) => {
  const cfg = loadReleaseConfig(repoDir);
  assert.equal(cfg.project, "afk-internal");
  assert.equal(cfg.zone, "us-central1-c");
  assert.equal(cfg.gcsBucket, "zan-build-afk-internal");
  assert.equal("account" in cfg, false);

  const manifest = JSON.parse(fs.readFileSync(path.join(repoDir, "engine-manifest.json"), "utf8"));
  const ver = fs.readFileSync(path.join(repoDir, "engine", "VERSION"), "utf8").trim();
  const defaults = parseReleaseArgs([], { repoDir, nowSec: () => 1700000000 });
  assert.equal(defaults.engineVersion, `${manifest.appVersion}-m${ver}`);
  assert.equal(defaults.runId, "rel-1700000000");
  assert.equal(defaults.deadlineMinutes, defaults.config.maxRunMinutes);
  assert.equal(defaults.gnProfile, "default");
  assert.equal(defaults.uploadR2, false);
  assert.equal(defaults.keepDiskOnFailure, false);

  const prev = parseReleaseArgs(["--prev-engine-version", "0.5.8-m160.0.8195.45", "--upload-r2", "--dry-run", "--deadline-minutes=12", "--keep-disk-on-failure", "--reuse-disk=zan-win-a-boot"], { repoDir });
  assert.equal(prev.prevZip, `${defaults.r2BaseUrl}/0.5.8-m160.0.8195.45/zan-engine-0.5.8-m160.0.8195.45-win32-x64.zip`);
  assert.equal(prev.deadlineMinutes, 12);
  assert.equal(prev.reuseDisk, "zan-win-a-boot");
  assert.equal(inferPrevWinEngineVersion("https://engine.zan.bz/0.5.8-m160.0.8195.45/zan-engine-0.5.8-m160.0.8195.45-win32-x64.zip"), "0.5.8-m160.0.8195.45");

  for (const [argv, err] of [
    [["--cleanup"], /--cleanup requires --run-id/],
    [["--deadline-minutes", "0"], /Invalid --deadline-minutes/],
    [["--deadline-minutes", "1.5"], /Invalid --deadline-minutes/],
    [["--reuse-disk", "prod-db-data"], /Invalid --reuse-disk/],
    [["--reuse-disk", `zan-win-${"a".repeat(51)}-boot`], /Invalid --reuse-disk/],
    [["--gn-profile", "bogus"], /Unsupported --gn-profile/],
    [["--cold-from-default-snapshot"], /only valid with --gn-profile release/],
    [["--save-snapshot", "zan-linux-win-m159-release-warm-t1"], /only valid with --gn-profile release/],
    [["--gn-profile", "release", "--save-snapshot", "bad-snap"], /Invalid --save-snapshot/],
    [["--machine-types", "bad_type"], /Invalid --machine-types/],
    [["--zones", "us-east1-b"], /Invalid --zones: us-east1-b/],
  ]) assert.throws(() => parseReleaseArgs(argv, { repoDir }), err);

  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-gcp-reuse-cmd-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const badCfgPath = path.join(tmp, "bad.json");
  fs.writeFileSync(badCfgPath, JSON.stringify({ ...cfg, fallbackZones: ["us-east1-b"] }));
  assert.throws(() => loadReleaseConfig(repoDir, badCfgPath), /Invalid "fallbackZones"/);

  const customOut = path.join(tmp, "out dir");
  const fullOpts = parseReleaseArgs([
    "--engine-version", "0.5.11-m159.0.8154.113", "--ref", "0".repeat(40), "--run-id", "orig-1",
    "--out-dir", customOut, "--deadline-minutes", "17", "--upload-r2", "--keep-disk-on-failure", "--gn-profile", "release", "--upload-symbols",
  ], { repoDir });
  const cmd = formatReuseDiskCommand(fullOpts, "zan-win-orig-1-boot");
  assert.ok(cmd.includes(`--out-dir '${customOut}'`) && cmd.includes("--gn-profile release") && cmd.includes("--upload-symbols") && cmd.includes("--reuse-disk zan-win-orig-1-boot") && !cmd.includes("--run-id"));
  assert.equal(formatReuseDiskCommand(defaults, "zan-win-rel-1700000000-boot"), `node engine/scripts/gcp-win-release.mjs --engine-version ${defaults.engineVersion} --reuse-disk zan-win-rel-1700000000-boot`);
});

test("renderVmStartupScript passes bash -n, covers patch surface, enforces gn check, orders release PGO, and embeds zero Sentry secrets", () => {
  const srcText = fs.readFileSync(path.join(repoDir, "engine", "scripts", "gcp-win-release.mjs"), "utf8");
  assert.equal(/v058|160\.0\.8195\.45|--account/.test(srcText), false);
  const surface = readPatchSurface(repoDir);
  const baseArgs = { gcsBucket: "zan-build-afk-internal", gcsPrefix: "win-release", chromiumVersion: "161.0.9999.1", expectedChromiumCommit: "a".repeat(40), zanOwnedDirs: surface.zanOwnedDirs, upstreamDirAdditions: surface.upstreamDirAdditions };

  const def = renderVmStartupScript({ ...baseArgs, gnProfile: "default", uploadSymbols: false });
  validateBashSyntax(def);
  assert.equal(def.includes("ensure-pgo-profile.mjs"), false);
  for (const p of [...surface.zanOwnedDirs, ...surface.upstreamDirAdditions]) assert.ok(def.includes(p), p);
  assert.ok(def.includes("autoninja -C out/Release -k 0 chrome") && def.includes("chrome_renderer.dll") && !def.includes("! grep"));
  assert.ok(def.indexOf(': > "$LOG"') > 0 && def.indexOf('exec >> "$LOG" 2>&1') > def.indexOf(': > "$LOG"'));

  const gnCheck = 'if gn check out/Release //chrome/browser/ui/zan:* > /tmp/gn_check.log 2>&1; then\n  echo "GN_CHECK_ZAN=ok"\n  head -n 40 /tmp/gn_check.log\nelse\n  echo "GN_CHECK_ZAN=failed"\n  cat /tmp/gn_check.log\n  exit 1\nfi\n';
  assert.ok(def.includes(`gn gen out/Release\n${gnCheck}`) && def.indexOf(gnCheck) < def.indexOf("autoninja -C out/Release"));
  for (const [status, verdict, compiled] of [[0, "GN_CHECK_ZAN=ok", true], [1, "GN_CHECK_ZAN=failed", false]]) {
    const r = spawnSync("bash", ["-c", `set -euo pipefail\ngn() { echo "gn says $1"; seq 1 60; return ${status}; }\n${gnCheck}echo COMPILE\n`], { encoding: "utf8" });
    assert.equal(r.status, status);
    assert.ok(r.stdout.startsWith(`${verdict}\ngn says check\n`));
    assert.equal(r.stdout.split("\n").includes("60"), status !== 0);
    assert.equal(r.stdout.includes("COMPILE"), compiled);
  }

  const rel = renderVmStartupScript({ ...baseArgs, gnProfile: "release", uploadSymbols: true });
  validateBashSyntax(rel);
  const genIdx = rel.indexOf('--profile "release" --force');
  const pgoIdx = rel.indexOf("ensure-pgo-profile.mjs --src /b/c/src --platform win32-x64");
  const gnIdx = rel.indexOf("gn gen out/Release");
  assert.ok(genIdx > 0 && pgoIdx > genIdx && gnIdx > pgoIdx);
  assert.ok(rel.indexOf('OK="true"') < rel.indexOf('phase "package_host_symbols"'));
  assert.equal(/sentry-token|sentry-cli|SENTRY_AUTH_TOKEN/.test(rel), false);
});

test("no GitHub workflow uses GCP WIF or id-token: write", () => {
  const workflowsDir = path.join(repoDir, ".github", "workflows");
  const files = fs.readdirSync(workflowsDir).filter((n) => n.endsWith(".yml")).sort();
  assert.ok(files.length > 0);
  for (const name of files) {
    const content = fs.readFileSync(path.join(workflowsDir, name), "utf8");
    assert.equal(content.includes("google-github-actions/auth"), false, `${name} must not use WIF`);
    assert.equal(/id-token:\s*write/.test(content), false, `${name} must not request id-token: write`);
  }
});

test("dry-run, resolveBuildCommit, and pre-GCP fail-fast guards make zero gcloud calls", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-gcp-failfast-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const noGcloud = (cmd, args, runOpts) => {
    if (cmd === "gcloud") throw new Error("gcloud must not be called");
    if (cmd === "git" && args.includes("--porcelain")) return "";
    if (cmd === "git" && args.includes("rev-parse")) return `${"1".repeat(40)}\n`;
    return execFileSync(cmd, args, runOpts);
  };

  const dryRes = await runWinRelease(parseReleaseArgs(["--dry-run", "--engine-version", "0.5.9-m160.0.8195.45", "--run-id", "gh12345-1", "--gn-profile", "release", "--upload-symbols"], { repoDir }), {
    run: noGcloud, log: () => {}, env: { SENTRY_AUTH_TOKEN: "sntrys_secret", SENTRY_ORG: "afk", SENTRY_PROJECT: "zan" },
  });
  assert.equal(dryRes.dryRun, true);
  assert.equal(dryRes.plan.startupScriptSyntaxOk, true);
  assert.equal(dryRes.plan.vm, "zan-win-gh12345-1");
  assert.equal(dryRes.startupScript.includes("sntrys_secret"), false);

  assert.throws(() => resolveBuildCommit(parseReleaseArgs(["--ref", "HEAD"], { repoDir }), (cmd, args) => (args.includes("--porcelain") ? " M engine/VERSION\n" : "")), /dirty Zan tree/);
  assert.equal(resolveBuildCommit(parseReleaseArgs(["--ref", "3".repeat(40)], { repoDir }), () => `${"3".repeat(40)}\n`), "3".repeat(40));

  const verBad = parseReleaseArgs(["--ref", "HEAD", "--dry-run"], { repoDir });
  verBad.config = { ...verBad.config, chromiumVersion: "161.0.9999.0" };
  await assert.rejects(() => runWinRelease(verBad, { run: noGcloud, log: () => {}, env: {} }), /Warm snapshot config mismatch/);

  const noRelSnap = parseReleaseArgs(["--gn-profile", "release", "--run-id", "nosnap"], { repoDir });
  noRelSnap.config = { ...noRelSnap.config, releaseSnapshot: "" };
  await assert.rejects(() => runWinRelease(noRelSnap, { run: noGcloud, log: () => {}, env: testPioncEnv }), /releaseSnapshot|release 档需要先烘 release 暖快照/);

  await assert.rejects(() => runWinRelease(parseReleaseArgs(["--ref", "HEAD", "--upload-r2"], { repoDir }), { run: noGcloud, log: () => {}, env: { CLOUDFLARE_ACCOUNT_ID: "acct" } }), /--upload-r2 requires CLOUDFLARE_ACCOUNT_ID/);
  await assert.rejects(() => runWinRelease(parseReleaseArgs(["--gn-profile", "release", "--upload-symbols"], { repoDir }), { run: noGcloud, log: () => {}, env: { SENTRY_ORG: "afk" } }), /--upload-symbols requires SENTRY_AUTH_TOKEN, SENTRY_PROJECT/);
  await assert.rejects(() => runWinRelease(parseReleaseArgs(["--ref", "HEAD", "--run-id", "nopionc", "--out-dir", tmp], { repoDir }), { run: noGcloud, log: () => {}, sleep: () => {}, env: { PATH: "/empty" }, homeDir: tmp, isExecutable: () => false }), /Missing usable pionc toolchain/);
});

test("cleanupGcpResources respects router/NAT ownership markers, scans all candidate zones, and fails --cleanup on real errors", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-gcp-cleanup-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const opts = parseReleaseArgs(["--cleanup", "--run-id", "GH_999-2", "--out-dir", tmp], { repoDir });
  const expected = resourceNames(opts.config, "GH_999-2");

  const deleted = [];
  const notFoundRun = (cmd, args) => {
    assert.equal(cmd, "gcloud");
    assert.equal(args.some((a) => a.startsWith("--account")), false);
    if (args.includes("delete") || args[1] === "rm") deleted.push(args.join(" "));
    if (args.includes("delete")) throw Object.assign(new Error("not found"), { stderr: "ERROR: The resource was not found" });
    return "";
  };

  // Without markers: deletes VM/disk across all zones + GCS, never touches shared router/NAT.
  const resNoMark = cleanupGcpResources(opts, { run: notFoundRun, log: () => {}, sleep: () => {} });
  assert.equal(resNoMark.errors.length, 0);
  assert.equal(deleted.some((c) => c.includes("routers")), false);
  for (const z of ["us-central1-c", "us-central1-a", "us-central1-b", "us-central1-f"]) {
    assert.ok(deleted.some((c) => c.includes(`instances delete ${expected.vm}`) && c.includes(`--zone=${z}`)));
    assert.ok(deleted.some((c) => c.includes(`disks delete ${expected.bootDisk}`) && c.includes(`--zone=${z}`)));
  }
  assert.ok(deleted.some((c) => c.includes(`storage rm`) && c.includes(expected.gcsUri)));

  // With markers: deletes NAT + router and removes markers.
  const routerMark = path.join(tmp, `.created-router-${expected.safeId}`);
  const natMark = path.join(tmp, `.created-nat-${expected.safeId}`);
  fs.writeFileSync(routerMark, ""); fs.writeFileSync(natMark, "");
  deleted.length = 0;
  cleanupGcpResources(opts, { run: notFoundRun, log: () => {}, sleep: () => {} });
  assert.ok(deleted.some((c) => c.includes(`nats delete ${opts.config.nat}`)) && deleted.some((c) => c.includes(`routers delete ${opts.config.router}`)));
  assert.equal(fs.existsSync(routerMark) || fs.existsSync(natMark), false);

  // Real permission error fails --cleanup.
  await assert.rejects(() => runWinRelease(opts, {
    run: (_c, args) => { if (args[1] === "instances" && args[2] === "delete") throw Object.assign(new Error("denied"), { stderr: "PERMISSION_DENIED" }); return ""; },
    log: () => {}, sleep: () => {},
  }), /GCP cleanup failed/);
});

test("Spot preemption exits poll immediately; --keep-disk-on-failure, --keep-disk, and --reuse-disk maintain exact disk ownership", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-gcp-lifecycle-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const sample = makeSampleWinZip(tmp);

  // 1) Spot preemption: NOT_FOUND exits poll loop on first check and cleans up VM + disk.
  let describeCalls = 0;
  const preemptGcp = createFakeGcp({
    hooks: {
      before: (cmd, args) => {
        if (cmd === "gcloud" && args[1] === "instances" && args[2] === "describe") { describeCalls++; throw Object.assign(new Error("gone"), { stderr: "NOT_FOUND" }); }
        if (cmd === "gcloud" && args[0] === "storage" && (args[1] === "ls" || (args[1] === "cp" && String(args[2]).startsWith("gs://")))) throw new Error("not found");
      },
    },
  });
  await assert.rejects(() => runWinRelease(parseReleaseArgs(["--ref", "HEAD", "--run-id", "preempt-1", "--out-dir", path.join(tmp, "preempt"), "--deadline-minutes", "17"], { repoDir }), { run: preemptGcp.run, log: () => {}, sleep: () => {}, env: testPioncEnv }), /vmState=DELETED/);
  assert.equal(describeCalls, 1);
  assert.ok(preemptGcp.state.createdInstances[0].args.includes("--max-run-duration=1320s"));
  assert.equal(preemptGcp.state.instances.size, 0);
  assert.equal(preemptGcp.state.disks.size, 0);

  // 2) --keep-disk-on-failure: preserves disk on build failure while cleaning self-created router/NAT/GCS prefix; deletes disk on success; never reports [KEPT DISK] on pre-disk failure.
  const failOut = path.join(tmp, "keepfail");
  const failGcp = createFakeGcp({
    hooks: {
      before: (cmd, args) => {
        if (cmd === "gcloud" && args[1] === "routers" && (args[2] === "describe" || (args[2] === "nats" && args[3] === "describe"))) {
          throw Object.assign(new Error("not found"), { stderr: "NOT_FOUND" });
        }
        if (cmd === "gcloud" && args[0] === "storage" && args[1] === "cp" && args[2].endsWith("/RESULT.json")) {
          fs.writeFileSync(args[3], JSON.stringify({ runId: "keepfail-1", ok: false, error: "compile failed" }));
          return "";
        }
      },
    },
  });
  const failOpts = parseReleaseArgs(["--ref", "HEAD", "--run-id", "keepfail-1", "--out-dir", failOut, "--keep-disk-on-failure"], { repoDir });
  const expectedGcsUri = resourceNames(failOpts.config, "keepfail-1").gcsUri;
  await assert.rejects(() => runWinRelease(failOpts, { run: failGcp.run, log: () => {}, sleep: () => {}, env: testPioncEnv }), /GCP Windows host build failed/);
  assert.equal(failGcp.state.instances.size, 0);
  assert.ok(failGcp.state.disks.has("us-central1-c:zan-win-keepfail-1-boot"));
  assert.equal(failGcp.state.createdRouters.length, 1);
  assert.equal(failGcp.state.createdNats.length, 1);
  assert.equal(failGcp.state.routers.size, 0);
  assert.equal(failGcp.state.nats.size, 0);
  assert.ok(failGcp.state.uploadedGcs.some((u) => u.startsWith(`${expectedGcsUri}/`)));
  assert.ok(failGcp.state.deletedGcs.includes(expectedGcsUri));
  assert.equal(fs.existsSync(path.join(failOut, ".created-router-keepfail-1")) || fs.existsSync(path.join(failOut, ".created-nat-keepfail-1")), false);
  assert.ok(fs.readFileSync(path.join(failOut, "gcp-audit.txt"), "utf8").includes("--reuse-disk zan-win-keepfail-1-boot"));

  const okGcp = createFakeGcp({ sampleZip: sample.zipPath, sampleSha: sample.sha256, sampleBytes: sample.bytes, runId: "keepok-1" });
  const okRes = await runWinRelease(parseReleaseArgs(["--ref", "HEAD", "--run-id", "keepok-1", "--out-dir", path.join(tmp, "keepok"), "--keep-disk-on-failure"], { repoDir }), { run: okGcp.run, log: () => {}, sleep: () => {}, env: testPioncEnv });
  assert.equal(okRes.snippet.platform, "win32-x64");
  assert.equal(okGcp.state.disks.size, 0);

  const preDiskOut = path.join(tmp, "predisk");
  await assert.rejects(() => runWinRelease(parseReleaseArgs(["--ref", "HEAD", "--run-id", "predisk-1", "--out-dir", preDiskOut, "--keep-disk-on-failure"], { repoDir }), {
    run: (cmd, args, o) => { if (cmd === "git" && args.includes("archive")) throw new Error("archive failed"); if (cmd === "bash" && args[0] === "-n") return execFileSync(cmd, args, o); return cmd === "git" && args.includes("rev-parse") ? `${headSha}\n` : ""; },
    log: () => {}, sleep: () => {}, env: testPioncEnv,
  }), /archive failed/);
  assert.equal(fs.readFileSync(path.join(preDiskOut, "gcp-audit.txt"), "utf8").includes("[KEPT DISK]"), false);

  // 3) --keep-disk: keeps boot disk on success, explicit --cleanup deletes it.
  const keepOut = path.join(tmp, "keep-ok");
  const keepGcp = createFakeGcp({ sampleZip: sample.zipPath, sampleSha: sample.sha256, sampleBytes: sample.bytes, runId: "keepok-2" });
  await runWinRelease(parseReleaseArgs(["--ref", "HEAD", "--run-id", "keepok-2", "--out-dir", keepOut, "--keep-disk"], { repoDir }), { run: keepGcp.run, log: () => {}, sleep: () => {}, env: testPioncEnv });
  assert.equal(keepGcp.state.instances.size, 0);
  assert.ok(keepGcp.state.disks.has("us-central1-c:zan-win-keepok-2-boot"));
  assert.ok(fs.readFileSync(path.join(keepOut, "gcp-audit.txt"), "utf8").includes("=== [KEPT DISK] Boot disk preserved (--keep-disk) ==="));
  cleanupGcpResources(parseReleaseArgs(["--cleanup", "--run-id", "keepok-2", "--out-dir", keepOut, "--keep-disk"], { repoDir }), { run: keepGcp.run, log: () => {}, sleep: () => {}, keepDisk: true });
  assert.equal(keepGcp.state.disks.size, 0);

  // 4) --reuse-disk: preserves reused disk on describe/stockout failures even without --keep-disk-on-failure; explicit --cleanup deletes reused disk.
  const reuseDisk = "zan-win-existing-1-boot";
  for (const [label, hook] of [
    ["describe", { diskDescribe: () => { throw new Error("disk unavailable"); } }],
    ["stockout", { instanceCreate: () => { throw new Error("ZONE_RESOURCE_POOL_EXHAUSTED"); } }],
  ]) {
    const gcp = createFakeGcp({ hooks: hook });
    gcp.state.disks.add(`us-central1-c:${reuseDisk}`);
    await assert.rejects(() => runWinRelease(parseReleaseArgs(["--ref", "HEAD", "--run-id", `reuse-${label}`, "--out-dir", path.join(tmp, `reuse-${label}`), "--reuse-disk", reuseDisk], { repoDir }), { run: gcp.run, log: () => {}, sleep: () => {}, env: testPioncEnv }));
    assert.ok(gcp.state.disks.has(`us-central1-c:${reuseDisk}`), `must preserve reused disk on ${label}`);
  }
  const cleanReuseGcp = createFakeGcp();
  cleanReuseGcp.state.disks.add(`us-central1-c:${reuseDisk}`);
  await runWinRelease(parseReleaseArgs(["--cleanup", "--run-id", "retry-2", "--out-dir", path.join(tmp, "clean-reuse"), "--reuse-disk", reuseDisk, "--keep-disk-on-failure"], { repoDir }), { run: cleanReuseGcp.run, log: () => {}, sleep: () => {} });
  assert.equal(cleanReuseGcp.state.disks.size, 0);
  assert.equal(cleanReuseGcp.state.deletedDisks.some((d) => d.includes("zan-win-retry-2-boot")), false);
});

test("corrupted host-symbols.tar.gz is non-fatal and never leaks SENTRY_AUTH_TOKEN; --cold-from-default-snapshot + --save-snapshot handles dup/ok/fail", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-gcp-sym-snap-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const ver = fs.readFileSync(path.join(repoDir, "engine", "VERSION"), "utf8").trim();
  const sample = makeSampleWinZip(tmp, { full: true, chromiumVersion: ver });
  const secretTok = "sntrys_corrupt_sym_secret_token_42";

  // 1) Corrupted symbols archive: host.zip still published, token stripped from child envs and redacted in logs.
  const symLogs = [];
  const symGcp = createFakeGcp({
    sampleZip: sample.zipPath, sampleSha: sample.sha256, sampleBytes: sample.bytes, runId: "corruptsym-1",
    hooks: {
      before: (cmd, args) => {
        if (cmd === "tar") throw Object.assign(new Error(`tar failed (${secretTok})`), { stderr: `not gzip (${secretTok})` });
        if (cmd === "sentry-cli") throw new Error("sentry-cli must not run on corrupt archive");
        if (cmd === "gcloud" && args[0] === "storage" && args[1] === "cp" && args[2].endsWith("/host-symbols.tar.gz")) { fs.writeFileSync(args[3], "BAD"); return ""; }
      },
    },
  });
  const symOpts = parseReleaseArgs(["--ref", "HEAD", "--run-id", "corruptsym-1", "--out-dir", path.join(tmp, "sym"), "--gn-profile", "release", "--upload-symbols"], { repoDir });
  symOpts.config = { ...symOpts.config, releaseSnapshot: "zan-linux-win-m159-release-warm-test" };
  const symRes = await runWinRelease(symOpts, {
    run: symGcp.run, log: (m) => symLogs.push(m), sleep: () => {},
    env: { PATH: process.env.PATH, PIONC: testPioncBin, SENTRY_AUTH_TOKEN: secretTok, SENTRY_ORG: "afk-surf", SENTRY_PROJECT: "zan" },
  });
  assert.equal(symRes.symbolsUploaded, false);
  assert.equal(symRes.snippet.sha256, sample.sha256);
  assert.equal(symLogs.join("\n").includes(secretTok), false);
  assert.equal(symGcp.state.childEnvs.some((e) => e.hasToken), false);

  // 2) --save-snapshot: existing snapshot fails before disk/VM; happy path saves snapshot -> READY -> deletes disk; snapshot error preserves disk.
  const snapName = "zan-linux-win-m159-release-warm-t1";
  const dupGcp = createFakeGcp({ hooks: { snapshotDescribe: () => `${snapName}\n` } });
  const dupOpts = parseReleaseArgs(["--ref", "HEAD", "--run-id", "cold-dup", "--out-dir", path.join(tmp, "dup"), "--gn-profile", "release", "--cold-from-default-snapshot", "--save-snapshot", snapName], { repoDir });
  dupOpts.config = { ...dupOpts.config, releaseSnapshot: "" };
  await assert.rejects(() => runWinRelease(dupOpts, { run: dupGcp.run, log: () => {}, sleep: () => {}, env: testPioncEnv }), /already exists/);
  assert.equal(dupGcp.state.disks.size, 0);
  assert.equal(dupGcp.state.createdInstances.length, 0);

  const okGcp = createFakeGcp({ sampleZip: sample.zipPath, sampleSha: sample.sha256, sampleBytes: sample.bytes, runId: "cold-ok-1" });
  const okOpts = parseReleaseArgs(["--ref", "HEAD", "--run-id", "cold-ok-1", "--out-dir", path.join(tmp, "cold-ok"), "--gn-profile", "release", "--cold-from-default-snapshot", "--save-snapshot", snapName, "--no-spot", "--machine-types", "c2d-highcpu-112,c2d-highcpu-56", "--deadline-minutes", "300"], { repoDir });
  okOpts.config = { ...okOpts.config, releaseSnapshot: "" };
  const okRes = await runWinRelease(okOpts, { run: okGcp.run, log: () => {}, sleep: () => {}, env: testPioncEnv });
  assert.equal(okRes.savedSnapshot, snapName);
  assert.ok(okGcp.state.snapshots.has(snapName));
  assert.equal(okGcp.state.disks.size, 0);
  const idx = (ev) => okGcp.state.events.indexOf(ev);
  assert.ok(
    idx("download-host-zip") >= 0 &&
    idx("download-host-zip") < idx("snapshot-create") &&
    idx("snapshot-create") < idx("snapshot-describe-ready") &&
    idx("snapshot-describe-ready") < idx("disk-delete"),
    `expected download -> snapshot-create -> READY -> disk-delete order, got: ${okGcp.state.events.join(" -> ")}`,
  );
  assert.equal(okGcp.state.createdInstances[0].args.includes("--provisioning-model=SPOT"), false);
  assert.ok(okGcp.state.createdInstances[0].args.includes("--max-run-duration=18300s"));

  const snapFailGcp = createFakeGcp({
    sampleZip: sample.zipPath, sampleSha: sample.sha256, sampleBytes: sample.bytes, runId: "cold-snapfail-1",
    hooks: { before: (cmd, args) => { if (cmd === "gcloud" && args[1] === "snapshots" && args[2] === "create") throw new Error("QUOTA_EXCEEDED"); } },
  });
  const snapFailOpts = parseReleaseArgs(["--ref", "HEAD", "--run-id", "cold-snapfail-1", "--out-dir", path.join(tmp, "snapfail"), "--gn-profile", "release", "--cold-from-default-snapshot", "--save-snapshot", snapName, "--no-spot"], { repoDir });
  snapFailOpts.config = { ...snapFailOpts.config, releaseSnapshot: "" };
  const snapFailRes = await runWinRelease(snapFailOpts, { run: snapFailGcp.run, log: () => {}, sleep: () => {}, env: testPioncEnv });
  assert.equal(snapFailRes.savedSnapshot, null);
  assert.ok(snapFailGcp.state.disks.has("us-central1-c:zan-win-cold-snapfail-1-boot"));
});

test("finalizeWinHostArtifacts verifies zip before upload, skips oversized delta, enforces immutable R2 / 300 MiB / wrangler fallback", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-win-finalize-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const sample = makeSampleWinZip(tmp);
  const outDir = path.join(tmp, "out");
  fs.mkdirSync(outDir, { recursive: true });
  const zipPath = path.join(outDir, "zan-engine-0.5.14-m159.0.8154.113-win32-x64.zip");
  const prevZip = path.join(tmp, "zan-engine-0.5.13-m159.0.8154.113-win32-x64.zip");
  fs.copyFileSync(sample.zipPath, zipPath);
  fs.copyFileSync(sample.zipPath, prevZip);

  const opts = parseReleaseArgs(["--engine-version", "0.5.14-m159.0.8154.113", "--out-dir", outDir, "--prev-zip", prevZip], { repoDir });
  const fakeReceipt = { schemaVersion: 2, source: "receipt", artifactSha256: "a".repeat(64), zanCommit: "1".repeat(40), zanTree: "2".repeat(40), chromiumCommit: opts.expectedChromiumCommit, overlayDigest: `git-tree:${"3".repeat(40)}`, patchDigest: `sha256:${"4".repeat(64)}`, gnProfile: "default", gnArgsSha256: "5".repeat(64), platform: "win32-x64" };

  // 1) Oversized delta is dropped; manifest snippet emitted with receipt.
  const noUpRes = await finalizeWinHostArtifacts(opts, {
    zipPath, resolvedSha: "1".repeat(40), log: () => {},
    buildDelta: ({ deltaOut, deltaUrl }) => { fs.writeFileSync(deltaOut, Buffer.alloc(999_999)); return { fromEngineVersion: "0.5.13-m159.0.8154.113", fromTreeSha256: "d".repeat(64), toTreeSha256: "c".repeat(64), url: deltaUrl, sha256: "e".repeat(64), size: 999_999, format: "zdelta-v1" }; },
    buildRecordFn: (sha256) => ({ ...fakeReceipt, artifactSha256: sha256 }),
  });
  assert.deepEqual(noUpRes.snippet.deltas, []);
  assert.equal(noUpRes.snippet.build.artifactSha256, noUpRes.snippet.sha256);
  assert.equal(fs.existsSync(path.join(outDir, "win32-x64-from-0.5.13-m159.0.8154.113.zdelta")), false);

  // 2) --upload-r2 wrangler fallback: pre-upload HEAD 404 -> upload .zip & .zdelta -> post-upload HEAD 200; blocks overwrite, missing creds, and >=300 MiB.
  const upOpts = parseReleaseArgs(["--engine-version", "0.5.14-m159.0.8154.113", "--out-dir", outDir, "--prev-zip", prevZip, "--upload-r2"], { repoDir });
  const makeTinyDelta = ({ deltaOut, deltaUrl }) => { const b = Buffer.from("tiny"); fs.writeFileSync(deltaOut, b); return { fromEngineVersion: "0.5.13-m159.0.8154.113", fromTreeSha256: "d".repeat(64), toTreeSha256: "c".repeat(64), url: deltaUrl, sha256: "e".repeat(64), size: b.length, format: "zdelta-v1" }; };
  const uploaded = new Map(), wranglerCalls = [];
  const fakeExists = (p) => p === "/fake/bin/wrangler";
  const upRes = await finalizeWinHostArtifacts(upOpts, {
    zipPath, resolvedSha: "1".repeat(40), log: () => {}, env: { PATH: "/fake/bin" }, existsSync: fakeExists,
    run: (cmd, args, o) => {
      if (cmd === "unzip") return execFileSync(cmd, args, o);
      wranglerCalls.push(args);
      uploaded.set(`https://engine.zan.bz/${args[3].slice("zan-engine/".length)}`, fs.statSync(args[args.indexOf("--file") + 1]).size);
      return "";
    },
    fetchImpl: async (url) => uploaded.has(url)
      ? { status: 200, headers: { get: (k) => (k.toLowerCase() === "content-length" ? String(uploaded.get(url)) : null) }, body: { cancel: async () => {} } }
      : { status: 404, body: { cancel: async () => {} } },
    buildDelta: makeTinyDelta, buildRecordFn: (sha256) => ({ ...fakeReceipt, artifactSha256: sha256 }),
    uploadFn: () => { throw new Error("API uploadFn must not run"); },
  });
  assert.equal(upRes.uploadResults.length, 2);
  assert.equal(wranglerCalls.length, 2);

  let calledOnBad = false;
  await assert.rejects(() => finalizeWinHostArtifacts(upOpts, {
    zipPath, resolvedSha: "1".repeat(40), log: () => {}, env: { PATH: "/fake/bin" }, existsSync: fakeExists,
    run: (cmd, args, o) => (cmd === "unzip" ? execFileSync(cmd, args, o) : (calledOnBad = true, "")),
    fetchImpl: async () => ({ status: 200, headers: { get: () => "10" }, body: { cancel: async () => {} } }),
    buildDelta: makeTinyDelta, buildRecordFn: (sha256) => ({ ...fakeReceipt, artifactSha256: sha256 }),
  }), /Refusing to overwrite existing immutable R2 object/);
  await assert.rejects(() => finalizeWinHostArtifacts(upOpts, {
    zipPath, resolvedSha: "1".repeat(40), log: () => {}, env: { PATH: "/empty" }, existsSync: () => false,
    buildDelta: makeTinyDelta, buildRecordFn: (sha256) => ({ ...fakeReceipt, artifactSha256: sha256 }),
  }), /--upload-r2 requires CLOUDFLARE_ACCOUNT_ID.*wrangler/);
  await assert.rejects(() => finalizeWinHostArtifacts(upOpts, {
    zipPath, resolvedSha: "1".repeat(40), log: () => {}, env: { PATH: "/fake/bin" }, existsSync: fakeExists,
    statSync: () => ({ isFile: () => true, size: 300 * 1024 * 1024 }),
    run: (cmd, args, o) => (cmd === "unzip" ? execFileSync(cmd, args, o) : (calledOnBad = true, "")),
    buildDelta: makeTinyDelta, buildRecordFn: (sha256) => ({ ...fakeReceipt, artifactSha256: sha256 }),
  }), /300 MiB.*CLOUDFLARE_ACCOUNT_ID/);
  const badZipPath = path.join(outDir, "corrupt-host.zip");
  fs.writeFileSync(badZipPath, "not-a-valid-zip-archive");
  await assert.rejects(() => finalizeWinHostArtifacts(upOpts, {
    zipPath: badZipPath, resolvedSha: "1".repeat(40), log: () => {}, env: { PATH: "/fake/bin" }, existsSync: fakeExists,
    run: (cmd, args, o) => (cmd === "unzip" ? execFileSync(cmd, args, o) : (calledOnBad = true, "")),
    buildDelta: makeTinyDelta, buildRecordFn: (sha256) => ({ ...fakeReceipt, artifactSha256: sha256 }),
    uploadFn: () => { calledOnBad = true; },
  }), /unzip|End-of-central-directory|zip|archive/i);
  assert.equal(calledOnBad, false);
});

test("cross-zone retry leaves zero orphan disks, auto-discovers reused disk zone, fails fast on non-stockout, falls back on quota, and preserves raw gcloud errors", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-gcp-zone-retry-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const ver = fs.readFileSync(path.join(repoDir, "engine", "VERSION"), "utf8").trim();
  const sample = makeSampleWinZip(tmp, { full: true, chromiumVersion: ver });
  const stockoutErr = () => Object.assign(new Error("Command failed"), { stderr: "ERROR: (gcloud.compute.instances.create) Could not fetch resource: ZONE_RESOURCE_POOL_EXHAUSTED_WITH_DETAILS (state:STOCKOUT)" });

  // 1) Zone 1 stockout -> deletes zone 1 disk -> succeeds in zone 2 -> cleans up zone 2 (0 disks/instances left).
  const retryGcp = createFakeGcp({
    sampleZip: sample.zipPath, sampleSha: sample.sha256, sampleBytes: sample.bytes, runId: "zone-retry-ok",
    hooks: { instanceCreate: (args) => { if (args.includes("--zone=us-central1-c")) throw stockoutErr(); } },
  });
  const res = await runWinRelease(parseReleaseArgs(["--ref", "HEAD", "--run-id", "zone-retry-ok", "--out-dir", path.join(tmp, "ok"), "--zones", "us-central1-c,us-central1-a", "--machine-types", "c2d-highcpu-56,c2d-highcpu-32"], { repoDir }), { run: retryGcp.run, log: () => {}, sleep: () => {}, env: testPioncEnv });
  assert.equal(res.snippet.sha256, sample.sha256);
  assert.equal(retryGcp.state.disks.size, 0);
  assert.equal(retryGcp.state.instances.size, 0);
  assert.ok(retryGcp.state.deletedDisks.includes("us-central1-c:zan-win-zone-retry-ok-boot"));
  assert.ok(retryGcp.state.deletedDisks.includes("us-central1-a:zan-win-zone-retry-ok-boot"));

  // 2) --reuse-disk auto-discovers disk in fallback zone; rejects 0 or >1 matches.
  const mkReuseGcp = (presentZones, runId) => createFakeGcp({
    sampleZip: sample.zipPath, sampleSha: sample.sha256, sampleBytes: sample.bytes, runId,
    hooks: {
      diskDescribe: (args) => {
        const z = (args.find((a) => a.startsWith("--zone=")) || "").replace("--zone=", "");
        if (presentZones.includes(z)) return "READY\n";
        throw Object.assign(new Error("not found"), { stderr: `ERROR: The resource '${args[3]}' was not found` });
      },
    },
  });
  const reuseOk = mkReuseGcp(["us-central1-a"], "reuse-ok");
  await runWinRelease(parseReleaseArgs(["--ref", "HEAD", "--run-id", "reuse-ok", "--out-dir", path.join(tmp, "r-ok"), "--reuse-disk", "zan-win-prev-boot"], { repoDir }), { run: reuseOk.run, log: () => {}, sleep: () => {}, env: testPioncEnv });
  assert.equal(reuseOk.state.createdDisks.length, 0);
  assert.equal(reuseOk.state.createdInstances[0].zone, "us-central1-a");
  assert.ok(reuseOk.state.createdInstances[0].args.includes("--disk=name=zan-win-prev-boot,boot=yes,auto-delete=no"));
  await assert.rejects(() => runWinRelease(parseReleaseArgs(["--ref", "HEAD", "--run-id", "r-zero", "--out-dir", path.join(tmp, "r-0"), "--reuse-disk", "zan-win-missing-boot"], { repoDir }), { run: mkReuseGcp([], "r-zero").run, log: () => {}, sleep: () => {}, env: testPioncEnv }), /not found in any candidate zone/);
  await assert.rejects(() => runWinRelease(parseReleaseArgs(["--ref", "HEAD", "--run-id", "r-multi", "--out-dir", path.join(tmp, "r-2"), "--reuse-disk", "zan-win-dup-boot"], { repoDir }), { run: mkReuseGcp(["us-central1-c", "us-central1-a"], "r-multi").run, log: () => {}, sleep: () => {}, env: testPioncEnv }), /found in multiple candidate zones/);

  // 3) Non-stockout PERMISSION_DENIED fails fast after zone 1 without touching zone 2.
  const permGcp = createFakeGcp({
    hooks: { instanceCreate: () => { throw Object.assign(new Error("failed"), { stderr: "ERROR: (gcloud.compute.instances.create) Could not fetch resource:\n - Required 'compute.instances.create' permission" }); } },
  });
  await assert.rejects(() => runWinRelease(parseReleaseArgs(["--ref", "HEAD", "--run-id", "perm-1", "--out-dir", path.join(tmp, "perm"), "--zones", "us-central1-c,us-central1-a", "--machine-types", "c2d-highcpu-56,c2d-highcpu-32"], { repoDir }), { run: permGcp.run, log: () => {}, sleep: () => {}, env: testPioncEnv }), /non-retryable.*compute\.instances\.create/);
  assert.equal(permGcp.state.disks.size, 0);
  assert.equal(permGcp.state.deletedDisks.some((d) => d.startsWith("us-central1-a:")), false);

  // 4) Large machine type quota exceeded falls back to smaller machine type in the same zone.
  const quotaGcp = createFakeGcp({
    sampleZip: sample.zipPath, sampleSha: sample.sha256, sampleBytes: sample.bytes, runId: "quota-1",
    hooks: { instanceCreate: (args) => { if (args.includes("--machine-type=c2d-highcpu-56")) throw Object.assign(new Error("quota"), { stderr: "ERROR:\n - Quota 'C2D_CPUS' exceeded." }); } },
  });
  const qRes = await runWinRelease(parseReleaseArgs(["--ref", "HEAD", "--run-id", "quota-1", "--out-dir", path.join(tmp, "quota"), "--zones", "us-central1-c,us-central1-a", "--machine-types", "c2d-highcpu-56,c2d-highcpu-32"], { repoDir }), { run: quotaGcp.run, log: () => {}, sleep: () => {}, env: testPioncEnv });
  assert.equal(qRes.snippet.sha256, sample.sha256);
  assert.equal(quotaGcp.state.createdInstances[0].zone, "us-central1-c");

  // 5) Leading 350-char WARNING still preserves trailing real gcloud ERROR per zone.
  const warnGcp = createFakeGcp({
    hooks: { instanceCreate: () => { throw Object.assign(new Error("failed"), { stderr: `WARNING: ${"w".repeat(350)}\nERROR: ZONE_RESOURCE_POOL_EXHAUSTED_WITH_DETAILS (state:STOCKOUT)` }); } },
  });
  await assert.rejects(() => runWinRelease(parseReleaseArgs(["--ref", "HEAD", "--run-id", "warn-1", "--out-dir", path.join(tmp, "warn"), "--zones", "us-central1-c,us-central1-a", "--machine-types", "c2d-highcpu-56", "--no-spot"], { repoDir }), { run: warnGcp.run, log: () => {}, sleep: () => {}, env: testPioncEnv }), /us-central1-c\/c2d-highcpu-56:.*ZONE_RESOURCE_POOL_EXHAUSTED_WITH_DETAILS[\s\S]*us-central1-a\/c2d-highcpu-56:.*ZONE_RESOURCE_POOL_EXHAUSTED_WITH_DETAILS/);
});
