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
const testPioncTmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-gcp-win-pionc-"));
const testPioncBin = path.join(testPioncTmp, process.platform === "win32" ? "pionc.exe" : "pionc2");
fs.writeFileSync(testPioncBin, "#!/bin/sh\nexit 0\n", { mode: 0o755 });
process.on("exit", () => fs.rmSync(testPioncTmp, { recursive: true, force: true }));
const testPioncEnv = { PIONC: testPioncBin };

test("loadReleaseConfig reads company afk-internal config without personal account fields", () => {
  const cfg = loadReleaseConfig(repoDir);
  assert.equal(cfg.project, "afk-internal");
  assert.equal(cfg.region, "us-central1");
  assert.equal(cfg.zone, "us-central1-c");
  assert.equal(cfg.gcsBucket, "zan-build-afk-internal");
  assert.equal(cfg.gcsPrefix, "win-release");
  assert.equal(cfg.workerServiceAccount, "zan-bake-gcs@afk-internal.iam.gserviceaccount.com");
  assert.deepEqual(cfg.machineTypes, ["c2d-highcpu-56", "c2d-highcpu-32"]);
  assert.equal("account" in cfg, false);
});

test("parseReleaseArgs supports dynamic defaults, prev-zip inference, and cleanup validation", () => {
  const manifest = JSON.parse(fs.readFileSync(path.join(repoDir, "engine-manifest.json"), "utf8"));
  const ver = fs.readFileSync(path.join(repoDir, "engine", "VERSION"), "utf8").trim();

  const defaults = parseReleaseArgs([], { repoDir, nowSec: () => 1700000000 });
  assert.equal(defaults.engineVersion, `${manifest.appVersion}-m${ver}`);
  assert.equal(defaults.ref, "HEAD");
  assert.equal(defaults.runId, "rel-1700000000");
  assert.equal(defaults.uploadR2, false);
  assert.equal(defaults.dryRun, false);
  assert.equal(defaults.cleanup, false);
  assert.equal(defaults.keepDiskOnFailure, false);
  assert.equal(defaults.reuseDisk, "");

  const fromPrevVer = parseReleaseArgs(["--prev-engine-version", "0.5.8-m160.0.8195.45", "--upload-r2", "--dry-run"], {
    repoDir,
    nowSec: () => 1700000001,
  });
  assert.equal(fromPrevVer.prevEngineVersion, "0.5.8-m160.0.8195.45");
  assert.equal(
    fromPrevVer.prevZip,
    `${defaults.r2BaseUrl}/0.5.8-m160.0.8195.45/zan-engine-0.5.8-m160.0.8195.45-win32-x64.zip`,
  );
  assert.equal(fromPrevVer.uploadR2, true);
  assert.equal(fromPrevVer.dryRun, true);

  assert.equal(
    inferPrevWinEngineVersion("https://engine.zan.bz/0.5.8-m160.0.8195.45/zan-engine-0.5.8-m160.0.8195.45-win32-x64.zip"),
    "0.5.8-m160.0.8195.45",
  );
  assert.throws(() => parseReleaseArgs(["--cleanup"], { repoDir }), /--cleanup requires --run-id/);
});

test("renderVmStartupScript includes all zanOwnedDirs, passes bash -n, and has no hardcoded v058 or 160.0.8195.45", () => {
  const srcText = fs.readFileSync(path.join(repoDir, "engine", "scripts", "gcp-win-release.mjs"), "utf8");
  assert.equal(/v058/.test(srcText), false, "gcp-win-release.mjs must not hardcode v058");
  assert.equal(/160\.0\.8195\.45/.test(srcText), false, "gcp-win-release.mjs must not hardcode 160.0.8195.45");
  assert.equal(/--account/.test(srcText), false, "gcp-win-release.mjs must not hardcode --account");

  const surface = readPatchSurface(repoDir);
  assert.ok(surface.zanOwnedDirs.length >= 5);
  const rendered = renderVmStartupScript({
    gcsBucket: "zan-build-afk-internal",
    gcsPrefix: "win-release",
    chromiumVersion: "161.0.9999.1",
    expectedChromiumCommit: "a".repeat(40),
    zanOwnedDirs: surface.zanOwnedDirs,
    upstreamDirAdditions: surface.upstreamDirAdditions,
  });

  validateBashSyntax(rendered);
  // The build log records which git the builder used and its line-ending setting, and the gn check verdict whether it passed or not.
  assert.ok(rendered.includes('echo "BUILDER_GIT path=$(command -v git) version=$(git --version)"'));
  assert.ok(rendered.includes('echo "BUILDER_GIT core.autocrlf=$(git config --show-origin core.autocrlf || echo unset)"'));
  // gn check runs right after gn gen and before any compile; a failure prints the verdict and all of its output, then stops the build.
  const gnCheck = 'if gn check out/Release //chrome/browser/ui/zan:* > /tmp/gn_check.log 2>&1; then\n  echo "GN_CHECK_ZAN=ok"\n  head -n 40 /tmp/gn_check.log\nelse\n  echo "GN_CHECK_ZAN=failed"\n  cat /tmp/gn_check.log\n  exit 1\nfi\n';
  assert.ok(rendered.includes(`gn gen out/Release\n${gnCheck}`));
  assert.ok(rendered.indexOf(gnCheck) < rendered.indexOf("autoninja -C out/Release"));
  for (const [status, verdict, compiled] of [[0, "GN_CHECK_ZAN=ok", true], [1, "GN_CHECK_ZAN=failed", false]]) {
    const r = spawnSync("bash", ["-c", `set -euo pipefail\ngn() { echo "gn says $1"; seq 1 60; return ${status}; }\n${gnCheck}echo COMPILE\n`], { encoding: "utf8" });
    assert.equal(r.status, status);
    assert.ok(r.stdout.startsWith(`${verdict}\ngn says check\n`), r.stdout);
    // A pass keeps the log short; a failure is printed whole, since the builder is deleted and this log is all that is left.
    assert.equal(r.stdout.split("\n").includes("60"), status !== 0, r.stdout);
    assert.equal(r.stdout.includes("COMPILE"), compiled);
  }
  for (const dir of surface.zanOwnedDirs) {
    assert.ok(rendered.includes(dir), `rendered startup script missing zanOwnedDir: ${dir}`);
  }
  for (const file of surface.upstreamDirAdditions) {
    assert.ok(rendered.includes(file), `rendered startup script missing upstreamDirAddition: ${file}`);
  }
  assert.ok(rendered.includes("161.0.9999.1"));
  assert.equal(rendered.includes("160.0.8195.45"), false);
  assert.equal(rendered.includes("v058"), false);
  assert.ok(rendered.includes("SetEnv.x64.json"));
  assert.ok(rendered.includes("ZAN_DEFAULT_NATIVE_GPU_V1"));
  assert.ok(rendered.includes("Customize Zan"));
  assert.ok(rendered.includes('if grep -a -q "Customize Chromium"'));
  assert.equal(rendered.includes("! grep"), false, "must not use ! grep under set -e");
  assert.ok(rendered.includes("autoninja -C out/Release -k 0 chrome"), "must pass -k 0 to autoninja to expose all Windows compile errors in one pass");
  const truncateIdx = rendered.indexOf(': > "$LOG"');
  const execLogIdx = rendered.indexOf('exec >> "$LOG" 2>&1');
  assert.ok(truncateIdx > 0 && execLogIdx > truncateIdx, "startup script must truncate $LOG before redirecting output");
  assert.ok(rendered.includes("chrome_renderer.dll"));
});

test("dry-run validates bash -n and outputs plan without calling gcloud", async () => {
  const opts = parseReleaseArgs(
    ["--dry-run", "--engine-version", "0.5.9-m160.0.8195.45", "--run-id", "gh12345-1", "--ref", "HEAD"],
    { repoDir },
  );
  const commands = [];
  const logs = [];
  const res = await runWinRelease(opts, {
    run: (cmd, args, runOpts) => {
      commands.push([cmd, ...args]);
      if (cmd === "gcloud") throw new Error("gcloud must not be invoked during --dry-run");
      if (cmd === "git" && args.includes("--porcelain")) return "";
      if (cmd === "git" && args.includes("rev-parse")) return `${"1".repeat(40)}\n`;
      return execFileSync(cmd, args, runOpts);
    },
    log: (m) => logs.push(m),
  });

  assert.equal(res.dryRun, true);
  assert.equal(res.plan.startupScriptSyntaxOk, true);
  assert.equal(res.plan.vm, "zan-win-gh12345-1");
  assert.equal(res.plan.bootDisk, "zan-win-gh12345-1-boot");
  assert.equal(res.plan.gcsUri, "gs://zan-build-afk-internal/win-release/gh12345-1");
  assert.ok(commands.some(([cmd, flag]) => cmd === "bash" && flag === "-n"));
  assert.equal(commands.some(([cmd]) => cmd === "gcloud"), false);
  assert.equal(logs.length, 1);
});

test("resolveBuildCommit rejects dirty engine/ or engine-manifest.json when --ref HEAD", () => {
  const opts = parseReleaseArgs(["--ref", "HEAD"], { repoDir });
  assert.throws(
    () =>
      resolveBuildCommit(opts, (cmd, args) => {
        if (cmd === "git" && args.includes("--porcelain")) return " M engine/VERSION\n";
        return `${"2".repeat(40)}\n`;
      }),
    /dirty Zan tree/,
  );

  // Explicit commit ref skips working-tree dirty check.
  const explicitOpts = parseReleaseArgs(["--ref", "3".repeat(40)], { repoDir });
  const sha = resolveBuildCommit(explicitOpts, (cmd, args) => {
    if (cmd === "git" && args.includes("--porcelain")) throw new Error("should not check working tree for explicit ref");
    return `${"3".repeat(40)}\n`;
  });
  assert.equal(sha, "3".repeat(40));
});

test("cleanupGcpResources skips shared router/NAT without markers, deletes them with markers, and fails --cleanup on real errors", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-gcp-cleanup-test-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const opts = parseReleaseArgs(["--cleanup", "--run-id", "GH_999-2", "--out-dir", tmp], { repoDir });
  const expected = resourceNames(opts.config, "GH_999-2");
  const notFoundRun = (calls) => (cmd, args) => {
    assert.equal(cmd, "gcloud");
    assert.equal(args.some((a) => a.startsWith("--account")), false);
    calls.push(args);
    if (args.includes("delete")) {
      const err = new Error("not found");
      err.stderr = "ERROR: The resource was not found";
      throw err;
    }
    return "";
  };

  // Without markers: must NOT touch shared router or NAT.
  const callsNoMark = [];
  const resNoMark = cleanupGcpResources(opts, { run: notFoundRun(callsNoMark), log: () => {}, sleep: () => {} });
  assert.equal(resNoMark.errors.length, 0);
  assert.equal(fs.existsSync(resNoMark.auditPath), true);
  assert.ok(callsNoMark.some((a) => a[1] === "instances" && a[2] === "delete" && a[3] === expected.vm));
  assert.ok(callsNoMark.some((a) => a[1] === "disks" && a[2] === "delete" && a[3] === expected.bootDisk));
  assert.equal(
    callsNoMark.some((a) => a[1] === "routers" && a.includes("delete")),
    false,
    "must not delete shared router/NAT without markers",
  );
  assert.ok(callsNoMark.some((a) => a[0] === "storage" && a[1] === "rm" && a[3] === expected.gcsUri));

  // With markers: deletes NAT and router and removes markers.
  const routerMark = path.join(tmp, `.created-router-${expected.safeId}`);
  const natMark = path.join(tmp, `.created-nat-${expected.safeId}`);
  fs.writeFileSync(routerMark, "", "utf8");
  fs.writeFileSync(natMark, "", "utf8");
  const callsMarked = [];
  const resMarked = cleanupGcpResources(opts, { run: notFoundRun(callsMarked), log: () => {}, sleep: () => {} });
  assert.equal(resMarked.errors.length, 0);
  assert.ok(callsMarked.some((a) => a[1] === "routers" && a[2] === "nats" && a[3] === "delete" && a[4] === opts.config.nat));
  assert.ok(callsMarked.some((a) => a[1] === "routers" && a[2] === "delete" && a[3] === opts.config.router));
  assert.equal(fs.existsSync(routerMark), false);
  assert.equal(fs.existsSync(natMark), false);

  // Non-NOT_FOUND error during --cleanup must reject rather than silently exiting 0.
  await assert.rejects(
    () =>
      runWinRelease(opts, {
        run: (cmd, args) => {
          if (args[1] === "instances" && args[2] === "delete") {
            const err = new Error("permission denied");
            err.stderr = "ERROR: PERMISSION_DENIED";
            throw err;
          }
          return "";
        },
        log: () => {},
        sleep: () => {},
      }),
    /GCP cleanup failed/,
  );
});

test("finalizeWinHostArtifacts verifies zip, skips oversized delta (delta >= full), and emits win32-x64 manifest snippet", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-win-finalize-test-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));

  const hostDir = path.join(tmp, "stage", "zan-host-win32-x64");
  fs.mkdirSync(hostDir, { recursive: true });
  fs.writeFileSync(path.join(hostDir, "chrome.exe"), "MZ-chrome-exe");
  fs.writeFileSync(path.join(hostDir, "chrome.dll"), "MZ-chrome-dll");
  fs.writeFileSync(path.join(hostDir, "chrome_elf.dll"), "MZ-chrome-elf");

  const zipPath = path.join(tmp, "out", "zan-engine-0.5.9-m160.0.8195.45-win32-x64.zip");
  const prevZip = path.join(tmp, "zan-engine-0.5.8-m160.0.8195.45-win32-x64.zip");
  fs.mkdirSync(path.dirname(zipPath), { recursive: true });
  execFileSync("python3", [
    "-c",
    `import os, sys, zipfile
root, out = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as zf:
  for fn in sorted(os.listdir(root)):
    zf.write(os.path.join(root, fn), f"zan-host-win32-x64/{fn}")`,
    hostDir,
    zipPath,
  ]);
  fs.copyFileSync(zipPath, prevZip);

  const opts = parseReleaseArgs(
    [
      "--engine-version",
      "0.5.9-m160.0.8195.45",
      "--out-dir",
      path.join(tmp, "out"),
      "--prev-zip",
      prevZip,
    ],
    { repoDir },
  );

  const logs = [];
  const fakeReceipt = {
    schemaVersion: 2,
    source: "receipt",
    artifactSha256: "a".repeat(64),
    zanCommit: "1".repeat(40),
    zanTree: "2".repeat(40),
    chromiumCommit: opts.expectedChromiumCommit,
    overlayDigest: `git-tree:${"3".repeat(40)}`,
    patchDigest: `sha256:${"4".repeat(64)}`,
    gnProfile: "default",
    gnArgsSha256: "5".repeat(64),
    platform: "win32-x64",
  };

  const res = await finalizeWinHostArtifacts(opts, {
    zipPath,
    resolvedSha: "1".repeat(40),
    log: (m) => logs.push(m),
    buildDelta: ({ deltaOut, deltaUrl }) => {
      fs.writeFileSync(deltaOut, Buffer.alloc(999_999));
      return {
        fromEngineVersion: "0.5.8-m160.0.8195.45",
        fromTreeSha256: "d".repeat(64),
        toTreeSha256: "c".repeat(64),
        url: deltaUrl,
        sha256: "e".repeat(64),
        size: 999_999,
        format: "zdelta-v1",
      };
    },
    buildRecordFn: (sha256) => ({ ...fakeReceipt, artifactSha256: sha256 }),
  });

  assert.equal(res.snippet.platform, "win32-x64");
  assert.equal(res.snippet.url, "0.5.9-m160.0.8195.45/zan-engine-0.5.9-m160.0.8195.45-win32-x64.zip");
  assert.equal(res.snippet.treeSha256, "c".repeat(64));
  assert.equal(res.snippet.symbolsUrl, "");
  assert.equal(res.snippet.build.source, "receipt");
  assert.equal(res.snippet.build.artifactSha256, res.snippet.sha256);
  assert.deepEqual(res.snippet.deltas, []);
  assert.equal(fs.existsSync(path.join(tmp, "out", "win32-x64-from-0.5.8-m160.0.8195.45.zdelta")), false);
  assert.equal(fs.existsSync(res.snippetPath), true);
  assert.ok(logs.some((l) => l.includes("Skipping .zdelta")));
});

test("parseReleaseArgs parses --deadline-minutes and rejects non-positive integers", () => {
  const defaults = parseReleaseArgs([], { repoDir });
  assert.equal(defaults.deadlineMinutes, defaults.config.maxRunMinutes);

  const custom = parseReleaseArgs(["--deadline-minutes", "17"], { repoDir });
  assert.equal(custom.deadlineMinutes, 17);

  const eqForm = parseReleaseArgs(["--deadline-minutes=12"], { repoDir });
  assert.equal(eqForm.deadlineMinutes, 12);

  for (const bad of ["0", "-5", "1.5", "abc", ""]) {
    assert.throws(() => parseReleaseArgs(["--deadline-minutes", bad], { repoDir }), /Invalid --deadline-minutes/);
  }
});

test("retired WIF workflow engine-release-win.yml stays deleted and no workflow uses GCP WIF", () => {
  const workflowsDir = path.join(repoDir, ".github", "workflows");
  assert.equal(
    fs.existsSync(path.join(workflowsDir, "engine-release-win.yml")),
    false,
    "retired WIF workflow engine-release-win.yml must stay deleted",
  );
  const workflowFiles = fs.readdirSync(workflowsDir).filter((name) => name.endsWith(".yml")).sort();
  assert.ok(workflowFiles.length > 0, "expected workflow files under .github/workflows");
  for (const name of workflowFiles) {
    const content = fs.readFileSync(path.join(workflowsDir, name), "utf8");
    assert.equal(
      content.includes("google-github-actions/auth"),
      false,
      `${name} must not use google-github-actions/auth (WIF is permanently rejected)`,
    );
    assert.equal(
      /id-token:\s*write/.test(content),
      false,
      `${name} must not request id-token: write (WIF is permanently rejected)`,
    );
  }
});

test("runWinRelease fails fast (including --dry-run) on snapshot mismatch and before GCP on missing R2 env", async () => {
  const baseRun = (cmd, args, runOpts) => {
    if (cmd === "gcloud") throw new Error("gcloud must not be called on fail-fast");
    if (cmd === "git" && args.includes("archive")) throw new Error("git archive must not be called on fail-fast");
    if (cmd === "git" && args.includes("--porcelain")) return "";
    if (cmd === "git" && args.includes("rev-parse")) return `${"1".repeat(40)}\n`;
    return execFileSync(cmd, args, runOpts);
  };

  const verMismatch = parseReleaseArgs(["--ref", "HEAD", "--dry-run"], { repoDir });
  verMismatch.config = { ...verMismatch.config, chromiumVersion: "161.0.9999.0" };
  await assert.rejects(() => runWinRelease(verMismatch, { run: baseRun, log: () => {}, env: {} }), /Warm snapshot config mismatch/);

  const commitMismatch = parseReleaseArgs(["--ref", "HEAD"], { repoDir });
  commitMismatch.config = { ...commitMismatch.config, chromiumCommit: "f".repeat(40) };
  await assert.rejects(() => runWinRelease(commitMismatch, { run: baseRun, log: () => {}, env: {} }), /Warm snapshot config mismatch/);

  const missingR2 = parseReleaseArgs(["--ref", "HEAD", "--upload-r2"], { repoDir });
  await assert.rejects(
    () => runWinRelease(missingR2, { run: baseRun, log: () => {}, env: { CLOUDFLARE_ACCOUNT_ID: "acct" } }),
    /--upload-r2 requires CLOUDFLARE_ACCOUNT_ID/,
  );
  await assert.rejects(
    () => runWinRelease(missingR2, { run: baseRun, log: () => {}, env: { ZAN_ENGINE_CF_API_TOKEN: "tok" } }),
    /--upload-r2 requires CLOUDFLARE_ACCOUNT_ID/,
  );
});

test("runWinRelease exits poll loop immediately when Spot VM returns NOT_FOUND and runs cleanup", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-gcp-preempt-test-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));

  const opts = parseReleaseArgs(["--ref", "HEAD", "--run-id", "preempt-1", "--out-dir", tmp, "--deadline-minutes", "17"], { repoDir });
  let describeCalls = 0;
  let buildLogCpCalls = 0;
  let cleanupDeleteCalled = false;
  let createInstanceArgs = null;

  const mockRun = (cmd, args, runOpts) => {
    if (cmd === "git" && args.includes("--porcelain")) return "";
    if (cmd === "git" && args.includes("rev-parse")) return `${"1".repeat(40)}\n`;
    if (cmd === "git" && args.includes("archive")) {
      const outIdx = args.indexOf("-o");
      fs.writeFileSync(args[outIdx + 1], "fake-tar-gz");
      return "";
    }
    if (cmd === "bash" && args[0] === "-n") return execFileSync(cmd, args, runOpts);
    if (cmd === "gcloud") {
      if (args[0] === "compute" && args[1] === "instances" && args[2] === "create") {
        createInstanceArgs = args;
        return "";
      }
      if (args[0] === "compute" && args[1] === "disks" && args[2] === "describe") {
        if (args.includes("--zone=us-central1-c")) return "READY\n";
        const err = new Error("not found");
        err.stderr = "ERROR: (gcloud.compute.disks.describe) The resource was not found";
        throw err;
      }
      if (args[0] === "compute" && args[1] === "instances" && args[2] === "describe") {
        describeCalls++;
        const err = new Error("Command failed");
        err.stderr = "ERROR: (gcloud.compute.instances.describe) Could not fetch resource: The resource was not found (NOT_FOUND)";
        throw err;
      }
      if (args[0] === "storage" && args[1] === "ls") throw new Error("matched no objects");
      if (args[0] === "storage" && args[1] === "cp" && args[2].endsWith("/build.log")) {
        buildLogCpCalls++;
        throw new Error("not found");
      }
      if (args[0] === "storage" && args[1] === "cp" && args[2].endsWith("/RESULT.json")) {
        throw new Error("not found");
      }
      if (args[0] === "compute" && args[1] === "instances" && args[2] === "delete") {
        cleanupDeleteCalled = true;
      }
      return "";
    }
    return "";
  };

  await assert.rejects(
    () => runWinRelease(opts, { run: mockRun, log: () => {}, sleep: () => {}, env: testPioncEnv }),
    /vmState=DELETED \(preempted\/deleted\)/,
  );
  assert.equal(describeCalls, 1, "poll loop must exit on first NOT_FOUND without looping until deadline");
  assert.ok(createInstanceArgs?.includes("--max-run-duration=1320s"), "Spot VM must set --max-run-duration=(deadline+5)*60s");
  assert.ok(buildLogCpCalls >= 1, "must attempt best-effort build.log download on VM deletion");
  assert.equal(cleanupDeleteCalled, true, "finally block must still run cleanupGcpResources");
  assert.equal(fs.existsSync(path.join(tmp, "gcp-audit.txt")), true);
});

test("parseReleaseArgs validates --keep-disk-on-failure and --reuse-disk", () => {
  const keepOpts = parseReleaseArgs(["--keep-disk-on-failure", "--reuse-disk", "zan-win-prev-1-boot"], { repoDir });
  assert.equal(keepOpts.keepDiskOnFailure, true);
  assert.equal(keepOpts.reuseDisk, "zan-win-prev-1-boot");

  const eqOpts = parseReleaseArgs(["--reuse-disk=zan-win-a-boot"], { repoDir });
  assert.equal(eqOpts.reuseDisk, "zan-win-a-boot");

  const maxLenOk = `zan-win-${"a".repeat(50)}-boot`;
  assert.equal(maxLenOk.length, 63);
  assert.equal(parseReleaseArgs(["--reuse-disk", maxLenOk], { repoDir }).reuseDisk, maxLenOk);

  const tooLong = `zan-win-${"a".repeat(51)}-boot`;
  assert.equal(tooLong.length, 64);
  for (const bad of ["", "a", "prod-db-data", "zan-win-Upper-boot", "zan-win-bad_1-boot", "zan-win-prev-1", tooLong]) {
    assert.throws(() => parseReleaseArgs(["--reuse-disk", bad], { repoDir }), /Invalid --reuse-disk/);
    assert.throws(() => parseReleaseArgs([`--reuse-disk=${bad}`], { repoDir }), /Invalid --reuse-disk/);
  }
});

test("--keep-disk-on-failure preserves boot disk on failure (while deleting VM, self-created NAT/router, GCS) and still deletes disk on success", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-gcp-keep-disk-test-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));

  // 1) Failure path: VM/NAT/router/GCS deleted, boot disk preserved with reuse & cleanup commands in log and audit.
  const failOut = path.join(tmp, "fail");
  const failOpts = parseReleaseArgs(
    ["--ref", "HEAD", "--run-id", "keepfail-1", "--out-dir", failOut, "--keep-disk-on-failure"],
    { repoDir },
  );
  const failGcloudCalls = [];
  const failLogs = [];

  const failRun = (cmd, args, runOpts) => {
    if (cmd === "git" && args.includes("--porcelain")) return "";
    if (cmd === "git" && args.includes("rev-parse")) return `${"1".repeat(40)}\n`;
    if (cmd === "git" && args.includes("archive")) {
      fs.writeFileSync(args[args.indexOf("-o") + 1], "fake-tar-gz");
      return "";
    }
    if (cmd === "bash" && args[0] === "-n") return execFileSync(cmd, args, runOpts);
    if (cmd === "gcloud") {
      failGcloudCalls.push(args);
      if (args[0] === "compute" && args[1] === "routers" && (args[2] === "describe" || args[3] === "describe")) {
        throw new Error("not found");
      }
      if (args[0] === "compute" && args[1] === "disks" && args[2] === "describe") {
        if (args.includes("--zone=us-central1-c")) return "READY\n";
        const err = new Error("not found");
        err.stderr = "ERROR: (gcloud.compute.disks.describe) The resource was not found";
        throw err;
      }
      if (args[0] === "storage" && args[1] === "ls") return "gs://bucket/RESULT.json\n";
      if (args[0] === "storage" && args[1] === "cp" && args[2].endsWith("/RESULT.json")) {
        fs.writeFileSync(
          args[3],
          JSON.stringify({ runId: "keepfail-1", ok: false, phase: "gn_gen_and_incremental_compile", error: "compile failed" }),
        );
        return "";
      }
      return "";
    }
    return "";
  };

  await assert.rejects(
    () => runWinRelease(failOpts, { run: failRun, log: (m) => failLogs.push(m), sleep: () => {}, env: testPioncEnv }),
    /GCP Windows host build failed/,
  );

  assert.ok(failGcloudCalls.some((a) => a[1] === "instances" && a[2] === "delete" && a[3] === "zan-win-keepfail-1"));
  assert.equal(
    failGcloudCalls.some((a) => a[1] === "disks" && a[2] === "delete"),
    false,
    "must not delete boot disk when build fails with --keep-disk-on-failure",
  );
  assert.ok(failGcloudCalls.some((a) => a[1] === "routers" && a[2] === "nats" && a[3] === "delete"));
  assert.ok(failGcloudCalls.some((a) => a[1] === "routers" && a[2] === "delete"));
  assert.ok(failGcloudCalls.some((a) => a[0] === "storage" && a[1] === "rm" && a[3].endsWith("/keepfail-1")));

  const auditText = fs.readFileSync(path.join(failOut, "gcp-audit.txt"), "utf8");
  for (const text of [auditText, failLogs.join("\n")]) {
    assert.ok(text.includes("zan-win-keepfail-1-boot"));
    assert.ok(text.includes("--reuse-disk zan-win-keepfail-1-boot"));
    assert.ok(text.includes("--cleanup --run-id keepfail-1"));
    assert.ok(text.includes("gcloud compute disks delete zan-win-keepfail-1-boot"));
  }

  // 2) Success path: even with --keep-disk-on-failure, boot disk MUST be deleted.
  const okOut = path.join(tmp, "ok");
  const okOpts = parseReleaseArgs(
    ["--ref", "HEAD", "--run-id", "keepok-1", "--out-dir", okOut, "--keep-disk-on-failure"],
    { repoDir },
  );
  const hostStage = path.join(tmp, "host-stage", "zan-host-win32-x64");
  fs.mkdirSync(hostStage, { recursive: true });
  fs.writeFileSync(path.join(hostStage, "chrome.exe"), "MZ-exe");
  fs.writeFileSync(path.join(hostStage, "chrome.dll"), "MZ-dll");
  fs.writeFileSync(path.join(hostStage, "chrome_elf.dll"), "MZ-elf");
  const sampleZip = path.join(tmp, "sample-host.zip");
  execFileSync("python3", [
    "-c",
    `import os, sys, zipfile
root, out = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as zf:
  for fn in sorted(os.listdir(root)):
    zf.write(os.path.join(root, fn), f"zan-host-win32-x64/{fn}")`,
    hostStage,
    sampleZip,
  ]);
  const sampleSha = execFileSync("shasum", ["-a", "256", sampleZip], { encoding: "utf8" }).split(/\s+/)[0];
  const sampleBytes = fs.statSync(sampleZip).size;

  const okGcloudCalls = [];
  const okRun = (cmd, args, runOpts) => {
    if (cmd === "git" && args.includes("--porcelain")) return "";
    if (cmd === "git" && args.includes("rev-parse")) return `${"1".repeat(40)}\n`;
    if (cmd === "git" && args.includes("archive")) {
      fs.writeFileSync(args[args.indexOf("-o") + 1], "fake-tar-gz");
      return "";
    }
    if (cmd === "bash" && args[0] === "-n") return execFileSync(cmd, args, runOpts);
    if (cmd === "unzip") return execFileSync(cmd, args, runOpts);
    if (cmd === "gcloud") {
      okGcloudCalls.push(args);
      if (args[0] === "compute" && args[1] === "disks" && args[2] === "describe") {
        if (args.includes("--zone=us-central1-c")) return "READY\n";
        const err = new Error("not found");
        err.stderr = "ERROR: (gcloud.compute.disks.describe) The resource was not found";
        throw err;
      }
      if (args[0] === "storage" && args[1] === "ls") return "gs://bucket/RESULT.json\n";
      if (args[0] === "storage" && args[1] === "cp" && args[2].endsWith("/RESULT.json")) {
        fs.writeFileSync(
          args[3],
          JSON.stringify({ runId: "keepok-1", ok: true, hostSha256: sampleSha, hostBytes: sampleBytes }),
        );
        return "";
      }
      if (args[0] === "storage" && args[1] === "cp" && args[2].endsWith("/host.zip")) {
        fs.copyFileSync(sampleZip, args[3]);
        return "";
      }
      return "";
    }
    if (cmd.endsWith("zan-release-tool")) return `${"a".repeat(64)}\n`;
    return "";
  };

  const okRes = cleanupGcpResources(okOpts, {
    run: (cmd, args) => {
      okGcloudCalls.push(args);
      return "";
    },
    log: () => {},
    sleep: () => {},
    keepDisk: false,
  });
  assert.equal(okRes.keptDisk, null);
  assert.ok(okGcloudCalls.some((a) => a[1] === "disks" && a[2] === "delete" && a[3] === "zan-win-keepok-1-boot"));

  const okRunCalls2 = [];
  const resSuccess = await runWinRelease(okOpts, {
    run: (cmd, args, runOpts) => {
      if (cmd === "gcloud") okRunCalls2.push(args);
      if (cmd === "git" && args.includes("ls-tree")) return execFileSync(cmd, args, runOpts);
      if (cmd === "git" && args.includes("show")) return execFileSync(cmd, args, runOpts);
      if (cmd === "git" && args.includes("rev-parse")) {
        if (args.includes("HEAD^{commit}")) return execFileSync("git", ["-C", repoDir, "rev-parse", "HEAD"], { encoding: "utf8" });
        return execFileSync(cmd, args, runOpts);
      }
      if (path.basename(String(cmd)) === "pionc") return "";
      return okRun(cmd, args, runOpts);
    },
    log: () => {},
    sleep: () => {},
    env: testPioncEnv,
  });
  assert.equal(resSuccess.snippet.platform, "win32-x64");
  assert.ok(
    okRunCalls2.some((a) => a[1] === "disks" && a[2] === "delete" && a[3] === "zan-win-keepok-1-boot"),
    "successful runWinRelease must delete boot disk even when --keep-disk-on-failure is set",
  );

  // 3) --keep-disk: a successful build keeps the boot disk (and only the disk), and says how to delete it.
  const keepOut = path.join(tmp, "keep-ok");
  const keepOpts = parseReleaseArgs(["--ref", "HEAD", "--run-id", "keepok-1", "--out-dir", keepOut, "--keep-disk"], { repoDir });
  assert.equal(keepOpts.keepDisk, true);
  assert.equal(okOpts.keepDisk, false);
  const keepCalls = [];
  const keepLogs = [];
  const resKeep = await runWinRelease(keepOpts, {
    run: (cmd, args, runOpts) => {
      if (cmd === "gcloud") keepCalls.push(args);
      if (cmd === "git" && args.includes("ls-tree")) return execFileSync(cmd, args, runOpts);
      if (cmd === "git" && args.includes("show")) return execFileSync(cmd, args, runOpts);
      if (cmd === "git" && args.includes("rev-parse")) {
        if (args.includes("HEAD^{commit}")) return execFileSync("git", ["-C", repoDir, "rev-parse", "HEAD"], { encoding: "utf8" });
        return execFileSync(cmd, args, runOpts);
      }
      if (path.basename(String(cmd)) === "pionc") return "";
      return okRun(cmd, args, runOpts);
    },
    log: (line) => keepLogs.push(String(line)),
    sleep: () => {},
    env: testPioncEnv,
  });
  assert.equal(resKeep.snippet.platform, "win32-x64");
  assert.equal(keepCalls.some((a) => a[1] === "disks" && a[2] === "delete"), false, "--keep-disk must not delete the boot disk after a successful build");
  assert.ok(keepCalls.some((a) => a[1] === "instances" && a[2] === "delete" && a[3] === "zan-win-keepok-1"), "--keep-disk must still delete the VM");
  for (const text of [keepLogs.join("\n"), fs.readFileSync(path.join(keepOut, "gcp-audit.txt"), "utf8")]) {
    assert.ok(text.includes("=== [KEPT DISK] Boot disk preserved (--keep-disk) ==="));
    assert.ok(text.includes("cleanup: node engine/scripts/gcp-win-release.mjs --cleanup --run-id keepok-1"));
    assert.match(text, /reuse: node engine\/scripts\/gcp-win-release\.mjs .*--keep-disk --reuse-disk zan-win-keepok-1-boot/);
  }
  // An explicit --cleanup deletes the kept disk even when --keep-disk is passed again.
  const delCalls = [];
  const delRes = cleanupGcpResources(
    parseReleaseArgs(["--cleanup", "--run-id", "keepok-1", "--out-dir", keepOut, "--keep-disk"], { repoDir }),
    { run: (cmd, args) => { delCalls.push(args); return ""; }, log: () => {}, sleep: () => {}, keepDisk: true },
  );
  assert.equal(delRes.keptDisk, null);
  assert.ok(delCalls.some((a) => a[1] === "disks" && a[2] === "delete" && a[3] === "zan-win-keepok-1-boot"));
});

test("--reuse-disk skips disks create, attaches reused disk to Spot VM, and --cleanup --reuse-disk deletes it even with --keep-disk-on-failure", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-gcp-reuse-disk-test-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));

  const reuseDisk = "zan-win-prev-warm-boot";
  const opts = parseReleaseArgs(
    ["--ref", "HEAD", "--run-id", "retry-2", "--out-dir", tmp, "--reuse-disk", reuseDisk, "--keep-disk-on-failure"],
    { repoDir },
  );

  const gcloudCalls = [];
  const mockRun = (cmd, args, runOpts) => {
    if (cmd === "git" && args.includes("--porcelain")) return "";
    if (cmd === "git" && args.includes("rev-parse")) return `${"1".repeat(40)}\n`;
    if (cmd === "git" && args.includes("archive")) {
      fs.writeFileSync(args[args.indexOf("-o") + 1], "fake-tar-gz");
      return "";
    }
    if (cmd === "bash" && args[0] === "-n") return execFileSync(cmd, args, runOpts);
    if (cmd === "gcloud") {
      gcloudCalls.push(args);
      if (args[0] === "compute" && args[1] === "disks" && args[2] === "describe") {
        if (args.includes("--zone=us-central1-c")) return "READY\n";
        const err = new Error("not found");
        err.stderr = "ERROR: (gcloud.compute.disks.describe) The resource was not found";
        throw err;
      }
      if (args[0] === "compute" && args[1] === "instances" && args[2] === "describe") {
        const err = new Error("not found");
        err.stderr = "NOT_FOUND";
        throw err;
      }
      if (args[0] === "storage" && args[1] === "ls") throw new Error("matched no objects");
      if (args[0] === "storage" && args[1] === "cp" && (args[2].endsWith("/RESULT.json") || args[2].endsWith("/build.log"))) {
        throw new Error("not found");
      }
      return "";
    }
    return "";
  };

  await assert.rejects(
    () => runWinRelease(opts, { run: mockRun, log: () => {}, sleep: () => {}, env: testPioncEnv }),
    /vmState=DELETED/,
  );

  assert.equal(
    gcloudCalls.some((a) => a[1] === "disks" && a[2] === "create"),
    false,
    "--reuse-disk must skip gcloud compute disks create",
  );
  assert.ok(
    gcloudCalls.some((a) => a[1] === "disks" && a[2] === "describe" && a[3] === reuseDisk),
    "--reuse-disk must check reused disk status",
  );
  const createInst = gcloudCalls.find((a) => a[1] === "instances" && a[2] === "create");
  assert.ok(createInst, "must create Spot VM");
  assert.ok(
    createInst.includes(`--disk=name=${reuseDisk},boot=yes,auto-delete=no`),
    "Spot VM must attach reused disk",
  );
  assert.equal(
    gcloudCalls.some((a) => a[1] === "disks" && a[2] === "delete"),
    false,
    "failed run with --keep-disk-on-failure must keep reused disk",
  );
  const auditAfterFail = fs.readFileSync(path.join(tmp, "gcp-audit.txt"), "utf8");
  assert.ok(auditAfterFail.includes(`--cleanup --run-id retry-2 --reuse-disk ${reuseDisk}`));

  // Explicit --cleanup with --reuse-disk (even if --keep-disk-on-failure is also passed) must delete the reused disk.
  const cleanupOpts = parseReleaseArgs(
    ["--cleanup", "--run-id", "retry-2", "--out-dir", tmp, "--reuse-disk", reuseDisk, "--keep-disk-on-failure"],
    { repoDir },
  );
  const cleanupCalls = [];
  await runWinRelease(cleanupOpts, {
    run: (cmd, args) => {
      assert.equal(cmd, "gcloud");
      cleanupCalls.push(args);
      return "";
    },
    log: () => {},
    sleep: () => {},
  });
  assert.ok(cleanupCalls.some((a) => a[1] === "instances" && a[2] === "delete" && a[3] === "zan-win-retry-2"));
  assert.ok(cleanupCalls.some((a) => a[1] === "disks" && a[2] === "delete" && a[3] === reuseDisk));
  assert.equal(
    cleanupCalls.some((a) => a[1] === "disks" && a[2] === "delete" && a[3] === "zan-win-retry-2-boot"),
    false,
    "--cleanup --reuse-disk must target the reused disk rather than default bootDisk",
  );
});

test("--reuse-disk without --keep-disk-on-failure preserves disk on describe/stockout failures, and pre-disk failure does not report [KEPT DISK]", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-gcp-reuse-guard-test-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));

  const reuseDisk = "zan-win-existing-1-boot";

  // 1) --reuse-disk WITHOUT --keep-disk-on-failure: disks describe error must not delete the reused disk.
  const descOut = path.join(tmp, "desc-fail");
  const descOpts = parseReleaseArgs(
    ["--ref", "HEAD", "--run-id", "reuse-desc", "--out-dir", descOut, "--reuse-disk", reuseDisk],
    { repoDir },
  );
  const descCalls = [];
  await assert.rejects(
    () =>
      runWinRelease(descOpts, {
        run: (cmd, args, runOpts) => {
          if (cmd === "git" && args.includes("--porcelain")) return "";
          if (cmd === "git" && args.includes("rev-parse")) return `${"1".repeat(40)}\n`;
          if (cmd === "git" && args.includes("archive")) {
            fs.writeFileSync(args[args.indexOf("-o") + 1], "fake-tar-gz");
            return "";
          }
          if (cmd === "bash" && args[0] === "-n") return execFileSync(cmd, args, runOpts);
          if (cmd === "gcloud") {
            descCalls.push(args);
            if (args[1] === "disks" && args[2] === "describe") throw new Error("disk temporarily unavailable");
            return "";
          }
          return "";
        },
        log: () => {},
        sleep: () => {},
        env: testPioncEnv,
      }),
    /disk temporarily unavailable/,
  );
  assert.equal(
    descCalls.some((a) => a[1] === "disks" && a[2] === "delete"),
    false,
    "--reuse-disk must preserve disk on describe failure even without --keep-disk-on-failure",
  );
  assert.ok(fs.readFileSync(path.join(descOut, "gcp-audit.txt"), "utf8").includes("[KEPT DISK]"));

  // 2) --reuse-disk WITHOUT --keep-disk-on-failure: Spot VM stockout must not delete the reused disk.
  const stockOut = path.join(tmp, "stockout");
  const stockOpts = parseReleaseArgs(
    ["--ref", "HEAD", "--run-id", "reuse-stock", "--out-dir", stockOut, "--reuse-disk", reuseDisk],
    { repoDir },
  );
  const stockCalls = [];
  await assert.rejects(
    () =>
      runWinRelease(stockOpts, {
        run: (cmd, args, runOpts) => {
          if (cmd === "git" && args.includes("--porcelain")) return "";
          if (cmd === "git" && args.includes("rev-parse")) return `${"1".repeat(40)}\n`;
          if (cmd === "git" && args.includes("archive")) {
            fs.writeFileSync(args[args.indexOf("-o") + 1], "fake-tar-gz");
            return "";
          }
          if (cmd === "bash" && args[0] === "-n") return execFileSync(cmd, args, runOpts);
          if (cmd === "gcloud") {
            stockCalls.push(args);
            if (args[1] === "disks" && args[2] === "describe") {
              if (args.includes("--zone=us-central1-c")) return "READY\n";
              const err = new Error("not found");
              err.stderr = "ERROR: (gcloud.compute.disks.describe) The resource was not found";
              throw err;
            }
            if (args[1] === "instances" && args[2] === "create") throw new Error("ZONE_RESOURCE_POOL_EXHAUSTED");
            return "";
          }
          return "";
        },
        log: () => {},
        sleep: () => {},
        env: testPioncEnv,
      }),
    /Failed to create Spot VM/,
  );
  assert.equal(
    stockCalls.some((a) => a[1] === "disks" && a[2] === "delete"),
    false,
    "--reuse-disk must preserve disk on Spot VM stockout even without --keep-disk-on-failure",
  );

  // 3) --keep-disk-on-failure failing before disks create (git archive failure) must NOT report [KEPT DISK].
  const preDiskOut = path.join(tmp, "pre-disk");
  const preDiskOpts = parseReleaseArgs(
    ["--ref", "HEAD", "--run-id", "predisk-1", "--out-dir", preDiskOut, "--keep-disk-on-failure"],
    { repoDir },
  );
  await assert.rejects(
    () =>
      runWinRelease(preDiskOpts, {
        run: (cmd, args, runOpts) => {
          if (cmd === "git" && args.includes("--porcelain")) return "";
          if (cmd === "git" && args.includes("rev-parse")) return `${"1".repeat(40)}\n`;
          if (cmd === "git" && args.includes("archive")) throw new Error("git archive failed");
          if (cmd === "bash" && args[0] === "-n") return execFileSync(cmd, args, runOpts);
          return "";
        },
        log: () => {},
        sleep: () => {},
        env: testPioncEnv,
      }),
    /git archive failed/,
  );
  const preDiskAudit = fs.readFileSync(path.join(preDiskOut, "gcp-audit.txt"), "utf8");
  assert.equal(
    preDiskAudit.includes("[KEPT DISK]"),
    false,
    "pre-disk failure must not report [KEPT DISK] in gcp-audit.txt",
  );
});

test("formatReuseDiskCommand preserves all non-default invocation options and cleanupGcpResources logs it", (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-gcp-reuse-cmd-test-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));

  const customOut = path.join(tmp, "out dir");
  const customConfig = path.join(repoDir, "engine", "gcp", "win-release.json");
  const fullOpts = parseReleaseArgs(
    [
      "--config",
      customConfig,
      "--engine-version",
      "0.5.11-m159.0.8154.113",
      "--ref",
      "0123456789abcdef0123456789abcdef01234567",
      "--run-id",
      "orig-run-1",
      "--out-dir",
      customOut,
      "--prev-zip",
      "https://engine.zan.bz/0.5.10-m159.0.8154.113/zan-engine-0.5.10-m159.0.8154.113-win32-x64.zip",
      "--prev-engine-version",
      "0.5.10-m159.0.8154.113",
      "--deadline-minutes",
      "17",
      "--upload-r2",
      "--keep-disk-on-failure",
    ],
    { repoDir },
  );

  const cmd = formatReuseDiskCommand(fullOpts, "zan-win-orig-run-1-boot");
  assert.ok(cmd.startsWith("node engine/scripts/gcp-win-release.mjs "));
  assert.ok(cmd.includes(`--config ${customConfig}`));
  assert.ok(cmd.includes("--engine-version 0.5.11-m159.0.8154.113"));
  assert.ok(cmd.includes("--ref 0123456789abcdef0123456789abcdef01234567"));
  assert.ok(cmd.includes(`--out-dir '${customOut}'`), "paths with spaces must be shell-quoted");
  assert.ok(
    cmd.includes("--prev-zip https://engine.zan.bz/0.5.10-m159.0.8154.113/zan-engine-0.5.10-m159.0.8154.113-win32-x64.zip"),
  );
  assert.ok(cmd.includes("--prev-engine-version 0.5.10-m159.0.8154.113"));
  assert.ok(cmd.includes("--deadline-minutes 17"));
  assert.ok(cmd.includes("--upload-r2"));
  assert.ok(cmd.includes("--keep-disk-on-failure"));
  assert.ok(cmd.includes("--reuse-disk zan-win-orig-run-1-boot"));
  assert.equal(cmd.includes("--run-id"), false, "reuse command must not pin the failed run-id");

  // Default options omit default-valued flags while still preserving --engine-version and --reuse-disk.
  const defaultOpts = parseReleaseArgs([], { repoDir, nowSec: () => 1700000000 });
  const defaultCmd = formatReuseDiskCommand(defaultOpts, "zan-win-rel-1700000000-boot");
  assert.equal(
    defaultCmd,
    `node engine/scripts/gcp-win-release.mjs --engine-version ${defaultOpts.engineVersion} --reuse-disk zan-win-rel-1700000000-boot`,
  );

  // cleanupGcpResources with keepDisk=true writes the full reuse command into gcp-audit.txt.
  const res = cleanupGcpResources(fullOpts, {
    run: () => "",
    log: () => {},
    sleep: () => {},
    keepDisk: true,
  });
  assert.ok(res.auditText.includes(`reuse: ${cmd}`), `expected gcp-audit.txt to contain full reuse command:\n${res.auditText}`);
});

test("gcp-win-release supports --gn-profile release and --upload-symbols (offline parsing, bash -n, dry-run, fail-fast without token leak)", async () => {
  const defaults = parseReleaseArgs([], { repoDir });
  assert.equal(defaults.gnProfile, "default");
  assert.equal(defaults.uploadSymbols, false);
  assert.equal(defaults.deadlineMinutes, defaults.config.maxRunMinutes || 40);

  const relOpts = parseReleaseArgs(["--gn-profile", "release", "--upload-symbols", "--dry-run", "--run-id", "sym-1"], {
    repoDir,
  });
  assert.equal(relOpts.gnProfile, "release");
  assert.equal(relOpts.uploadSymbols, true);
  assert.equal(relOpts.deadlineMinutes, relOpts.config.maxRunMinutes || 40);

  const relCustomDeadline = parseReleaseArgs(["--gn-profile", "release", "--deadline-minutes", "55"], { repoDir });
  assert.equal(relCustomDeadline.deadlineMinutes, 55);

  assert.throws(
    () => parseReleaseArgs(["--gn-profile", "bogus"], { repoDir }),
    /Unsupported --gn-profile "bogus"/,
  );

  // Explicit empty releaseSnapshot fixture must fail fast with 0 gcloud calls for --gn-profile release (both dry-run and live).
  let gcloudCallsOnMissingSnap = 0;
  const noGcloudRun = (cmd, args, runOpts) => {
    if (cmd === "gcloud") {
      gcloudCallsOnMissingSnap++;
      throw new Error("gcloud must not be called when releaseSnapshot is missing");
    }
    if (cmd === "git" && args.includes("--porcelain")) return "";
    if (cmd === "git" && args.includes("rev-parse")) return `${"1".repeat(40)}\n`;
    return execFileSync(cmd, args, runOpts);
  };
  const emptySnapDryOpts = { ...relOpts, config: { ...relOpts.config, releaseSnapshot: "" } };
  await assert.rejects(
    () => runWinRelease(emptySnapDryOpts, { run: noGcloudRun, log: () => {}, env: testPioncEnv }),
    /releaseSnapshot|release 档需要先烘 release 暖快照/,
  );
  const liveMissingSnapOpts = parseReleaseArgs(["--gn-profile", "release", "--run-id", "no-rel-snap"], { repoDir });
  liveMissingSnapOpts.config = { ...liveMissingSnapOpts.config, releaseSnapshot: "" };
  await assert.rejects(
    () => runWinRelease(liveMissingSnapOpts, { run: noGcloudRun, log: () => {}, env: testPioncEnv }),
    /releaseSnapshot|release 档需要先烘 release 暖快照/,
  );
  assert.equal(gcloudCallsOnMissingSnap, 0);

  // Configured releaseSnapshot in repo win-release.json succeeds in dry-run without needing override.
  assert.ok(relOpts.config.releaseSnapshot && relOpts.config.releaseSnapshot.length > 0, "win-release.json should register releaseSnapshot");
  const repoSnapDry = await runWinRelease(relOpts, { run: noGcloudRun, log: () => {}, env: {} });
  assert.equal(repoSnapDry.dryRun, true);
  assert.equal(repoSnapDry.plan.snapshot, relOpts.config.releaseSnapshot);

  const reuseCmd = formatReuseDiskCommand(relOpts, "zan-win-sym-1-boot");
  assert.ok(reuseCmd.includes("--gn-profile release"));
  assert.ok(reuseCmd.includes("--upload-symbols"));
  assert.equal(reuseCmd.includes("--deadline-minutes"), false);

  const surface = readPatchSurface(repoDir);
  const secretTok = "sntrys_super_secret_win_token_999";
  const renderedDefault = renderVmStartupScript({
    gcsBucket: "zan-build-afk-internal",
    gcsPrefix: "win-release",
    chromiumVersion: "161.0.9999.1",
    expectedChromiumCommit: "a".repeat(40),
    zanOwnedDirs: surface.zanOwnedDirs,
    upstreamDirAdditions: surface.upstreamDirAdditions,
    gnProfile: "default",
    uploadSymbols: false,
  });
  validateBashSyntax(renderedDefault);
  assert.equal(renderedDefault.includes("ensure-pgo-profile.mjs"), false, "default profile must not fetch PGO profile");

  const rendered = renderVmStartupScript({
    gcsBucket: "zan-build-afk-internal",
    gcsPrefix: "win-release",
    chromiumVersion: "161.0.9999.1",
    expectedChromiumCommit: "a".repeat(40),
    zanOwnedDirs: surface.zanOwnedDirs,
    upstreamDirAdditions: surface.upstreamDirAdditions,
    gnProfile: "release",
    uploadSymbols: true,
  });
  validateBashSyntax(rendered);
  assert.ok(rendered.includes('--profile "release" --force'));
  const genArgsIdx = rendered.indexOf('/b/zan/engine/scripts/gen-args.mjs win /tmp/zan-args.gn --profile "release" --force');
  const pgoIdx = rendered.indexOf('"$NODE_BIN" /b/zan/engine/scripts/ensure-pgo-profile.mjs --src /b/c/src --platform win32-x64');
  const gnGenIdx = rendered.indexOf("gn gen out/Release");
  assert.ok(genArgsIdx > 0 && pgoIdx > genArgsIdx && gnGenIdx > pgoIdx, "release startup script must run ensure-pgo-profile between gen-args and gn gen");
  assert.ok(rendered.includes('phase "package_host_symbols"'));
  assert.ok(
    rendered.indexOf('OK="true"') < rendered.indexOf('phase "package_host_symbols"'),
    "VM startup script must set OK=true right after host.zip upload so optional symbol packaging cannot fail the build",
  );
  assert.ok(rendered.includes("chrome.dll.pdb chrome.exe.pdb chrome_elf.dll.pdb"));
  assert.ok(rendered.includes("host-symbols.tar.gz"));
  assert.equal(rendered.includes("sentry-token"), false, "VM script must never fetch or handle Sentry tokens");
  assert.equal(rendered.includes("sentry-cli"), false, "VM script must not run sentry-cli; upload runs locally");
  assert.equal(rendered.includes("SENTRY_AUTH_TOKEN"), false, "VM script must never reference SENTRY_AUTH_TOKEN");
  assert.equal(rendered.includes(secretTok), false, "startup script must never embed SENTRY_AUTH_TOKEN");

  // Dry-run succeeds with --gn-profile release and --upload-symbols when releaseSnapshot is configured, without invoking gcloud or leaking secrets.
  const relOptsWithSnap = {
    ...relOpts,
    config: { ...relOpts.config, releaseSnapshot: "zan-linux-win-m159-release-warm-test" },
  };
  const dryLogs = [];
  const dryRes = await runWinRelease(relOptsWithSnap, {
    run: (cmd, args, runOpts) => {
      if (cmd === "gcloud") throw new Error("gcloud must not be invoked during --dry-run");
      if (cmd === "git" && args.includes("--porcelain")) return "";
      if (cmd === "git" && args.includes("rev-parse")) return `${"1".repeat(40)}\n`;
      return execFileSync(cmd, args, runOpts);
    },
    log: (m) => dryLogs.push(m),
    env: { SENTRY_AUTH_TOKEN: secretTok, SENTRY_ORG: "afk-surf", SENTRY_PROJECT: "zan" },
  });
  assert.equal(dryRes.dryRun, true);
  assert.equal(dryRes.plan.gnProfile, "release");
  assert.equal(dryRes.plan.snapshot, "zan-linux-win-m159-release-warm-test");
  assert.equal(dryRes.plan.uploadSymbols, true);
  assert.equal(dryRes.startupScript.includes(secretTok), false);
  assert.equal(dryLogs.join("\n").includes(secretTok), false);

  // Non-dry-run with --upload-symbols fails fast before GCP when Sentry env vars are missing.
  const liveOpts = parseReleaseArgs(["--gn-profile", "release", "--upload-symbols", "--run-id", "sym-2"], {
    repoDir,
  });
  liveOpts.config = { ...liveOpts.config, releaseSnapshot: "zan-linux-win-m159-release-warm-test" };
  const failFastRun = (cmd, args, runOpts) => {
    if (cmd === "gcloud") throw new Error("gcloud must not be called on fail-fast");
    if (cmd === "git" && args.includes("--porcelain")) return "";
    if (cmd === "git" && args.includes("rev-parse")) return `${"1".repeat(40)}\n`;
    return execFileSync(cmd, args, runOpts);
  };
  await assert.rejects(
    () => runWinRelease(liveOpts, { run: failFastRun, log: () => {}, env: { SENTRY_ORG: "afk-surf" } }),
    /--upload-symbols requires SENTRY_AUTH_TOKEN, SENTRY_PROJECT/,
  );
});

test("runWinRelease still publishes valid host.zip & manifest when optional host-symbols.tar.gz is corrupted, without leaking SENTRY_AUTH_TOKEN", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-gcp-corrupt-sym-test-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));

  const outDir = path.join(tmp, "out");
  const opts = parseReleaseArgs(
    ["--ref", "HEAD", "--run-id", "corruptsym-1", "--out-dir", outDir, "--gn-profile", "release", "--upload-symbols"],
    { repoDir },
  );
  opts.config = { ...opts.config, releaseSnapshot: "zan-linux-win-m159-release-warm-test" };

  // Build a valid minimal Windows host.zip matching verify-host-artifacts / finalizeWinHostArtifacts.
  const hostStage = path.join(tmp, "host-stage", "zan-host-win32-x64");
  fs.mkdirSync(path.join(hostStage, "locales"), { recursive: true });
  for (const fn of ["chrome.exe", "chrome.dll", "chrome_elf.dll", "icudtl.dat", "resources.pak", "snapshot_blob.bin"]) {
    fs.writeFileSync(path.join(hostStage, fn), `fake-${fn}`);
  }
  fs.writeFileSync(path.join(hostStage, "locales", "en-US.pak"), "Customize Zan");
  fs.writeFileSync(path.join(hostStage, `${opts.chromiumVersion}.manifest`), "<assembly/>");

  const sampleZip = path.join(tmp, "sample-host.zip");
  execFileSync("python3", [
    "-c",
    `import os, sys, zipfile
root, out = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as zf:
  for dp, _, fns in os.walk(root):
    for fn in sorted(fns):
      fp = os.path.join(dp, fn)
      rel = os.path.relpath(fp, os.path.dirname(root)).replace("\\\\", "/")
      zf.write(fp, rel)`,
    hostStage,
    sampleZip,
  ]);
  const sampleSha = execFileSync("shasum", ["-a", "256", sampleZip], { encoding: "utf8" }).split(/\s+/)[0];
  const sampleBytes = fs.statSync(sampleZip).size;
  const secretTok = "sntrys_corrupt_sym_secret_token_42";
  const logs = [];
  const childEnvs = [];

  const headSha = execFileSync("git", ["-C", repoDir, "rev-parse", "HEAD"], { encoding: "utf8" }).trim();
  const mockRun = (cmd, args, runOpts) => {
    if (cmd !== "sentry-cli" && runOpts?.env) {
      childEnvs.push({ cmd, hasToken: "SENTRY_AUTH_TOKEN" in runOpts.env });
    }
    if (cmd === "git" && args.includes("--porcelain")) return "";
    if (cmd === "git" && args.includes("rev-parse")) return `${headSha}\n`;
    if (cmd === "git" && args.includes("archive")) {
      fs.writeFileSync(args[args.indexOf("-o") + 1], "fake-tar-gz");
      return "";
    }
    if (cmd === "bash" && args[0] === "-n") return execFileSync(cmd, args, runOpts);
    if (cmd === "tar") {
      // Simulate real tar failing on corrupted host-symbols.tar.gz while echoing the token to verify redaction.
      const err = new Error(`tar failed for corrupted archive (${secretTok})`);
      err.stderr = `gzip: stdin: not in gzip format (${secretTok})`;
      throw err;
    }
    if (cmd === "python3" && args[0] === "-c") {
      return execFileSync(cmd, args, runOpts);
    }
    if (cmd.endsWith("zan-release-tool") || args[0] === "tree-hash") {
      return `${"a".repeat(64)}\n`;
    }
    if (cmd === "gcloud") {
      if (args[0] === "compute" && args[1] === "disks" && args[2] === "describe") {
        if (args.includes("--zone=us-central1-c")) return "READY\n";
        const err = new Error("not found");
        err.stderr = "ERROR: (gcloud.compute.disks.describe) The resource was not found";
        throw err;
      }
      if (args[0] === "storage" && args[1] === "ls") return "gs://bucket/ok\n";
      if (args[0] === "storage" && args[1] === "cp" && args[2].endsWith("/RESULT.json")) {
        fs.writeFileSync(
          args[3],
          JSON.stringify({
            runId: "corruptsym-1",
            ok: true,
            phase: "complete",
            hostSha256: sampleSha,
            hostBytes: sampleBytes,
          }),
        );
        return "";
      }
      if (args[0] === "storage" && args[1] === "cp" && args[2].endsWith("/host.zip")) {
        fs.copyFileSync(sampleZip, args[3]);
        return "";
      }
      if (args[0] === "storage" && args[1] === "cp" && args[2].endsWith("/host-symbols.tar.gz")) {
        fs.writeFileSync(args[3], "NOT-A-VALID-GZIP-ARCHIVE");
        return "";
      }
      return "";
    }
    if (cmd === "sentry-cli") {
      throw new Error("sentry-cli must not be invoked when host-symbols.tar.gz fails to extract");
    }
    return "";
  };

  const res = await runWinRelease(opts, {
    run: mockRun,
    log: (m) => logs.push(m),
    sleep: () => {},
    env: {
      PATH: process.env.PATH,
      PIONC: testPioncBin,
      SENTRY_AUTH_TOKEN: secretTok,
      SENTRY_ORG: "afk-surf",
      SENTRY_PROJECT: "zan",
    },
  });

  assert.equal(res.symbolsUploaded, false);
  assert.equal(fs.existsSync(res.snippetPath), true, "host manifest must still be generated");
  assert.equal(res.snippet.sha256, sampleSha);
  assert.equal(res.snippet.size, sampleBytes);
  const joinedLogs = logs.join("\n");
  assert.match(joinedLogs, /WARNING: optional Windows symbol upload failed \(non-fatal; host zip still published\)/);
  assert.equal(joinedLogs.includes(secretTok), false, "logs must never leak SENTRY_AUTH_TOKEN");
  assert.ok(childEnvs.length > 0, "non-sentry child processes must receive stripped env");
  assert.equal(
    childEnvs.some((e) => e.hasToken),
    false,
    "non-sentry child processes must never receive SENTRY_AUTH_TOKEN",
  );
});

test("finalizeWinHostArtifacts --upload-r2 supports wrangler fallback, 300 MiB guard, and fail-closed when neither token nor wrangler exists", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-win-wrangler-test-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));

  const hostDir = path.join(tmp, "stage", "zan-host-win32-x64");
  fs.mkdirSync(hostDir, { recursive: true });
  fs.writeFileSync(path.join(hostDir, "chrome.exe"), "MZ-chrome-exe");
  fs.writeFileSync(path.join(hostDir, "chrome.dll"), "MZ-chrome-dll");
  fs.writeFileSync(path.join(hostDir, "chrome_elf.dll"), "MZ-chrome-elf");

  const outDir = path.join(tmp, "out");
  const zipPath = path.join(outDir, "zan-engine-0.5.14-m159.0.8154.113-win32-x64.zip");
  const prevZip = path.join(tmp, "zan-engine-0.5.13-m159.0.8154.113-win32-x64.zip");
  fs.mkdirSync(outDir, { recursive: true });
  execFileSync("python3", [
    "-c",
    `import os, sys, zipfile
root, out = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as zf:
  for fn in sorted(os.listdir(root)):
    zf.write(os.path.join(root, fn), f"zan-host-win32-x64/{fn}")`,
    hostDir,
    zipPath,
  ]);
  fs.copyFileSync(zipPath, prevZip);
  const zipSize = fs.statSync(zipPath).size;

  const opts = parseReleaseArgs(
    ["--engine-version", "0.5.14-m159.0.8154.113", "--out-dir", outDir, "--prev-zip", prevZip, "--upload-r2"],
    { repoDir },
  );
  const fakeReceipt = {
    schemaVersion: 2,
    source: "receipt",
    artifactSha256: "a".repeat(64),
    zanCommit: "1".repeat(40),
    zanTree: "2".repeat(40),
    chromiumCommit: opts.expectedChromiumCommit,
    overlayDigest: `git-tree:${"3".repeat(40)}`,
    patchDigest: `sha256:${"4".repeat(64)}`,
    gnProfile: "default",
    gnArgsSha256: "5".repeat(64),
    platform: "win32-x64",
  };
  const makeDelta = ({ deltaOut, deltaUrl }) => {
    const buf = Buffer.from("tiny-delta");
    fs.writeFileSync(deltaOut, buf);
    return {
      fromEngineVersion: "0.5.13-m159.0.8154.113",
      fromTreeSha256: "d".repeat(64),
      toTreeSha256: "c".repeat(64),
      url: deltaUrl,
      sha256: "e".repeat(64),
      size: buf.length,
      format: "zdelta-v1",
    };
  };

  // 1) No CF token + wrangler in PATH -> pre-upload HEAD 404, uploads .zip and .zdelta via wrangler, then post-upload HEAD 200 + content-length.
  const wranglerCalls = [];
  const headCalls = [];
  const uploadedUrls = new Map();
  const wranglerEnv = { PATH: "/fake/bin" };
  const fakeExists = (p) => p === "/fake/bin/wrangler";
  const res = await finalizeWinHostArtifacts(opts, {
    zipPath,
    resolvedSha: "1".repeat(40),
    log: () => {},
    env: wranglerEnv,
    existsSync: fakeExists,
    run: (cmd, args, runOpts) => {
      if (cmd === "unzip") return execFileSync(cmd, args, runOpts);
      wranglerCalls.push([cmd, ...args]);
      const bucketKey = args[3];
      const key = bucketKey.slice("zan-engine/".length);
      const localFile = args[args.indexOf("--file") + 1];
      uploadedUrls.set(`https://engine.zan.bz/${key}`, fs.statSync(localFile).size);
      return "";
    },
    fetchImpl: async (url, init = {}) => {
      headCalls.push({ url, method: init.method });
      if (!uploadedUrls.has(url)) {
        return { status: 404, body: { cancel: async () => {} } };
      }
      return {
        status: 200,
        headers: { get: (k) => (k.toLowerCase() === "content-length" ? String(uploadedUrls.get(url)) : null) },
        body: { cancel: async () => {} },
      };
    },
    buildDelta: makeDelta,
    buildRecordFn: (sha256) => ({ ...fakeReceipt, artifactSha256: sha256 }),
    uploadFn: () => {
      throw new Error("CF API uploadFn must not be called when using wrangler fallback");
    },
  });

  assert.equal(wranglerCalls.length, 2);
  assert.deepEqual(wranglerCalls[0], [
    "/fake/bin/wrangler",
    "r2",
    "object",
    "put",
    "zan-engine/0.5.14-m159.0.8154.113/zan-engine-0.5.14-m159.0.8154.113-win32-x64.zip",
    "--file",
    zipPath,
    "--remote",
    "--content-type",
    "application/zip",
    "--cache-control",
    "public, max-age=31536000, immutable",
  ]);
  assert.deepEqual(wranglerCalls[1], [
    "/fake/bin/wrangler",
    "r2",
    "object",
    "put",
    "zan-engine/0.5.14-m159.0.8154.113/deltas/win32-x64-from-0.5.13-m159.0.8154.113.zdelta",
    "--file",
    path.join(outDir, "win32-x64-from-0.5.13-m159.0.8154.113.zdelta"),
    "--remote",
    "--content-type",
    "application/octet-stream",
    "--cache-control",
    "public, max-age=31536000, immutable",
  ]);
  assert.equal(headCalls.length, 4);
  assert.ok(headCalls.every((c) => c.method === "HEAD" && c.url.startsWith("https://engine.zan.bz/")));
  assert.equal(res.uploadResults.length, 2);
  assert.equal(res.uploadResults[0].method, "wrangler");

  // 2) Existing immutable R2 object (pre-upload HEAD 200) -> fail closed with 0 wrangler calls.
  let wranglerCalledOnExisting = false;
  await assert.rejects(
    () =>
      finalizeWinHostArtifacts(opts, {
        zipPath,
        resolvedSha: "1".repeat(40),
        log: () => {},
        env: wranglerEnv,
        existsSync: fakeExists,
        run: (cmd, args, runOpts) => {
          if (cmd === "unzip") return execFileSync(cmd, args, runOpts);
          wranglerCalledOnExisting = true;
          return "";
        },
        fetchImpl: async () => ({
          status: 200,
          headers: { get: (k) => (k.toLowerCase() === "content-length" ? String(zipSize) : null) },
          body: { cancel: async () => {} },
        }),
        buildDelta: makeDelta,
        buildRecordFn: (sha256) => ({ ...fakeReceipt, artifactSha256: sha256 }),
      }),
    /Refusing to overwrite existing immutable R2 object/,
  );
  assert.equal(wranglerCalledOnExisting, false);

  // 3) No CF token + no wrangler -> fail closed.
  await assert.rejects(
    () =>
      finalizeWinHostArtifacts(opts, {
        zipPath,
        resolvedSha: "1".repeat(40),
        log: () => {},
        env: { PATH: "/empty/bin" },
        existsSync: () => false,
        buildDelta: makeDelta,
        buildRecordFn: (sha256) => ({ ...fakeReceipt, artifactSha256: sha256 }),
      }),
    /--upload-r2 requires CLOUDFLARE_ACCOUNT_ID.*wrangler/,
  );

  // 4) wrangler + file >= 300 MiB -> fail closed before calling wrangler.
  let wranglerCalledOnOversize = false;
  await assert.rejects(
    () =>
      finalizeWinHostArtifacts(opts, {
        zipPath,
        resolvedSha: "1".repeat(40),
        log: () => {},
        env: wranglerEnv,
        existsSync: fakeExists,
        statSync: () => ({ isFile: () => true, size: 300 * 1024 * 1024 }),
        run: (cmd, args, runOpts) => {
          if (cmd === "unzip") return execFileSync(cmd, args, runOpts);
          wranglerCalledOnOversize = true;
          return "";
        },
        buildDelta: makeDelta,
        buildRecordFn: (sha256) => ({ ...fakeReceipt, artifactSha256: sha256 }),
      }),
    /300 MiB.*CLOUDFLARE_ACCOUNT_ID/,
  );
  assert.equal(wranglerCalledOnOversize, false);
});

test("release cold-from-default-snapshot, save-snapshot, no-spot, machine-types, and 300m deadline", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-gcp-release-cold-test-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));

  // Validation: --cold-from-default-snapshot and --save-snapshot require --gn-profile release; invalid snapshot/machine-types fail closed.
  assert.throws(
    () => parseReleaseArgs(["--cold-from-default-snapshot"], { repoDir }),
    /--cold-from-default-snapshot is only valid with --gn-profile release/,
  );
  assert.throws(
    () => parseReleaseArgs(["--save-snapshot", "zan-linux-win-m159-release-warm-t1"], { repoDir }),
    /--save-snapshot is only valid with --gn-profile release/,
  );
  assert.throws(
    () => parseReleaseArgs(["--gn-profile", "release", "--save-snapshot", "bad-snap-name"], { repoDir }),
    /Invalid --save-snapshot/,
  );
  assert.throws(
    () => parseReleaseArgs(["--machine-types", "bad_type"], { repoDir }),
    /Invalid --machine-types/,
  );

  // Missing pionc fails fast before any gcloud call.
  const noPioncOpts = parseReleaseArgs(["--ref", "HEAD", "--run-id", "no-pionc-1", "--out-dir", path.join(tmp, "nopionc")], { repoDir });
  let gcloudCallsOnMissingPionc = 0;
  await assert.rejects(
    () =>
      runWinRelease(noPioncOpts, {
        run: (cmd, args, runOpts) => {
          if (cmd === "gcloud") {
            gcloudCallsOnMissingPionc++;
            throw new Error("gcloud must not be called when pionc is missing");
          }
          if (cmd === "git" && args.includes("--porcelain")) return "";
          if (cmd === "git" && args.includes("rev-parse")) return `${"1".repeat(40)}\n`;
          return execFileSync(cmd, args, runOpts);
        },
        log: () => {},
        sleep: () => {},
        env: { PATH: "/nonexistent/empty" },
        homeDir: path.join(tmp, "empty-home"),
        isExecutable: () => false,
      }),
    /Missing usable pionc toolchain/,
  );
  assert.equal(gcloudCallsOnMissingPionc, 0);

  // Build minimal valid Windows host zip for mock GCS downloads.
  const hostStage = path.join(tmp, "host-stage", "zan-host-win32-x64");
  fs.mkdirSync(hostStage, { recursive: true });
  fs.writeFileSync(path.join(hostStage, "chrome.exe"), "MZ-exe");
  fs.writeFileSync(path.join(hostStage, "chrome.dll"), "MZ-dll");
  fs.writeFileSync(path.join(hostStage, "chrome_elf.dll"), "MZ-elf");
  const sampleZip = path.join(tmp, "sample-host.zip");
  execFileSync("python3", [
    "-c",
    `import os, sys, zipfile
root, out = sys.argv[1], sys.argv[2]
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as zf:
  for fn in sorted(os.listdir(root)):
    zf.write(os.path.join(root, fn), f"zan-host-win32-x64/{fn}")`,
    hostStage,
    sampleZip,
  ]);
  const sampleSha = execFileSync("shasum", ["-a", "256", sampleZip], { encoding: "utf8" }).split(/\s+/)[0];
  const sampleBytes = fs.statSync(sampleZip).size;
  const headSha = execFileSync("git", ["-C", repoDir, "rev-parse", "HEAD"], { encoding: "utf8" }).trim();
  const snapName = "zan-linux-win-m159-release-warm-t1";

  // 1) Existing snapshot with same name fails before creating disk/VM.
  const existsOpts = parseReleaseArgs(
    [
      "--ref", "HEAD", "--run-id", "cold-dup-1", "--out-dir", path.join(tmp, "dup"),
      "--gn-profile", "release", "--cold-from-default-snapshot", "--save-snapshot", snapName,
    ],
    { repoDir },
  );
  existsOpts.config = { ...existsOpts.config, releaseSnapshot: "" };
  let diskOrVmCalled = false;
  await assert.rejects(
    () =>
      runWinRelease(existsOpts, {
        run: (cmd, args, runOpts) => {
          if (cmd === "git" && args.includes("--porcelain")) return "";
          if (cmd === "git" && args.includes("rev-parse")) return `${headSha}\n`;
          if (cmd === "bash" && args[0] === "-n") return execFileSync(cmd, args, runOpts);
          if (cmd === "gcloud") {
            if (args[1] === "snapshots" && args[2] === "describe") return `${snapName}\n`;
            diskOrVmCalled = true;
            return "";
          }
          return "";
        },
        log: () => {},
        sleep: () => {},
        env: testPioncEnv,
      }),
    /already exists/,
  );
  assert.equal(diskOrVmCalled, false, "must fail before creating disk or VM when snapshot already exists");

  // 2) Happy path: cold from default snapshot, --no-spot, custom machine-types, 300m deadline, save snapshot -> READY -> delete disk.
  const okOpts = parseReleaseArgs(
    [
      "--ref", "HEAD", "--run-id", "cold-ok-1", "--out-dir", path.join(tmp, "ok"),
      "--gn-profile", "release", "--cold-from-default-snapshot", "--save-snapshot", snapName,
      "--no-spot", "--machine-types", "c2d-highcpu-112,c2d-highcpu-56", "--deadline-minutes", "300",
    ],
    { repoDir },
  );
  okOpts.config = { ...okOpts.config, releaseSnapshot: "" };
  assert.equal(okOpts.deadlineMinutes, 300);
  const events = [];
  let createDiskArgs = null;
  let createInstArgs = null;
  let snapCreateArgs = null;
  let snapDescribeCount = 0;

  const makeMockRun = ({ failSnapCreate = false } = {}) => (cmd, args, runOpts) => {
    if (cmd === "git" && args.includes("--porcelain")) return "";
    if (cmd === "git" && args.includes("ls-tree")) return execFileSync(cmd, args, runOpts);
    if (cmd === "git" && args.includes("show")) return execFileSync(cmd, args, runOpts);
    if (cmd === "git" && args.includes("rev-parse")) {
      if (args.includes("HEAD^{commit}")) return `${headSha}\n`;
      return execFileSync(cmd, args, runOpts);
    }
    if (cmd === "git" && args.includes("archive")) {
      fs.writeFileSync(args[args.indexOf("-o") + 1], "fake-tar-gz");
      return "";
    }
    if (cmd === "bash" && args[0] === "-n") return execFileSync(cmd, args, runOpts);
    if (cmd === "unzip") return execFileSync(cmd, args, runOpts);
    if (path.basename(String(cmd)) === "pionc") return "";
    if (cmd.endsWith("zan-release-tool")) return `${"a".repeat(64)}\n`;
    if (cmd === "gcloud") {
      if (args[1] === "snapshots" && args[2] === "describe") {
        snapDescribeCount++;
        if (snapDescribeCount === 1) {
          const err = new Error("not found");
          err.stderr = "NOT_FOUND";
          throw err;
        }
        events.push("snapshots:describe:READY");
        return "READY\n";
      }
      if (args[1] === "disks" && args[2] === "create") {
        createDiskArgs = args;
        return "";
      }
      if (args[1] === "disks" && args[2] === "describe") return "READY\n";
      if (args[1] === "instances" && args[2] === "create") {
        createInstArgs = args;
        return "";
      }
      if (args[0] === "storage" && args[1] === "ls") return "gs://bucket/RESULT.json\n";
      if (args[0] === "storage" && args[1] === "cp" && args[2].endsWith("/RESULT.json")) {
        fs.writeFileSync(
          args[3],
          JSON.stringify({ runId: okOpts.runId, ok: true, hostSha256: sampleSha, hostBytes: sampleBytes }),
        );
        return "";
      }
      if (args[0] === "storage" && args[1] === "cp" && args[2].endsWith("/host.zip")) {
        events.push("storage:cp:host.zip");
        fs.copyFileSync(sampleZip, args[3]);
        return "";
      }
      if (args[1] === "snapshots" && args[2] === "create") {
        snapCreateArgs = args;
        events.push("snapshots:create");
        if (failSnapCreate) throw new Error("QUOTA_EXCEEDED");
        return "";
      }
      if (args[1] === "disks" && args[2] === "delete") {
        events.push("disks:delete");
        return "";
      }
      return "";
    }
    return "";
  };

  const okRes = await runWinRelease(okOpts, { run: makeMockRun(), log: () => {}, sleep: () => {}, env: testPioncEnv });
  assert.equal(okRes.savedSnapshot, snapName);
  assert.ok(createDiskArgs.includes(`--source-snapshot=projects/afk-internal/global/snapshots/${okOpts.config.snapshot}`));
  assert.ok(createInstArgs.includes("--machine-type=c2d-highcpu-112"));
  assert.equal(createInstArgs.includes("--provisioning-model=SPOT"), false, "--no-spot must omit --provisioning-model=SPOT");
  assert.ok(createInstArgs.includes("--max-run-duration=18300s"), "300m deadline -> (300+5)*60 = 18300s");
  assert.ok(snapCreateArgs.includes("--labels=zan-ci=true,zan-purpose=win-release-warm"));
  assert.deepEqual(events, ["storage:cp:host.zip", "snapshots:create", "snapshots:describe:READY", "disks:delete"]);

  // 3) Snapshot creation failure is non-fatal: result still ok with savedSnapshot=null, boot disk preserved, disk name logged.
  snapDescribeCount = 0;
  events.length = 0;
  const failLogs = [];
  const snapFailOpts = parseReleaseArgs(
    [
      "--ref", "HEAD", "--run-id", "cold-snapfail-1", "--out-dir", path.join(tmp, "snapfail"),
      "--gn-profile", "release", "--cold-from-default-snapshot", "--save-snapshot", snapName, "--no-spot",
    ],
    { repoDir },
  );
  snapFailOpts.config = { ...snapFailOpts.config, releaseSnapshot: "" };
  const failRun = (cmd, args, runOpts) => {
    if (cmd === "gcloud" && args[0] === "storage" && args[1] === "cp" && args[2].endsWith("/RESULT.json")) {
      fs.writeFileSync(
        args[3],
        JSON.stringify({ runId: "cold-snapfail-1", ok: true, hostSha256: sampleSha, hostBytes: sampleBytes }),
      );
      return "";
    }
    return makeMockRun({ failSnapCreate: true })(cmd, args, runOpts);
  };
  const snapFailRes = await runWinRelease(snapFailOpts, {
    run: failRun,
    log: (m) => failLogs.push(m),
    sleep: () => {},
    env: testPioncEnv,
  });
  assert.equal(snapFailRes.savedSnapshot, null);
  assert.equal(snapFailRes.snippet.sha256, sampleSha);
  assert.equal(events.includes("disks:delete"), false, "boot disk must be preserved when snapshot creation fails");
  assert.ok(failLogs.join("\n").includes("zan-win-cold-snapfail-1-boot"), "logs must include preserved boot disk name");
});

test("cross-zone retry deletes disk in exhausted zone, succeeds in fallback zone, preserves raw gcloud errors, and keeps fallback zone on --keep-disk", async () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-gcp-zone-retry-"));
  const headSha = execFileSync("git", ["-C", repoDir, "rev-parse", "HEAD^{commit}"], { encoding: "utf8" }).trim();
  const sampleZip = path.join(tmp, "sample-host.zip");
  const sampleDir = path.join(tmp, "sample-tree");
  fs.mkdirSync(sampleDir, { recursive: true });
  for (const name of ["chrome.exe", "chrome.dll", "chrome_elf.dll", "icudtl.dat", "resources.pak", "snapshot_blob.bin"]) {
    fs.writeFileSync(path.join(sampleDir, name), `dummy-${name}`);
  }
  const chromiumVersion = fs.readFileSync(path.join(repoDir, "engine", "VERSION"), "utf8").trim();
  fs.writeFileSync(path.join(sampleDir, `${chromiumVersion}.manifest`), "<assembly/>");
  execFileSync("zip", ["-q", "-r", sampleZip, "."], { cwd: sampleDir });
  const sampleBytes = fs.statSync(sampleZip).size;
  const sampleSha = execFileSync("shasum", ["-a", "256", sampleZip], { encoding: "utf8" }).trim().split(/\s+/)[0];

  // 1) --zones and config fallbackZones reject cross-region zones.
  assert.throws(
    () => parseReleaseArgs(["--zones", "us-east1-b"], { repoDir }),
    /Invalid --zones: us-east1-b/,
  );
  const badCfgPath = path.join(tmp, "bad-fallback-zones.json");
  const baseCfg = JSON.parse(fs.readFileSync(path.join(repoDir, "engine", "gcp", "win-release.json"), "utf8"));
  fs.writeFileSync(badCfgPath, JSON.stringify({ ...baseCfg, fallbackZones: ["us-east1-b"] }, null, 2));
  assert.throws(
    () => loadReleaseConfig(repoDir, badCfgPath),
    /Invalid "fallbackZones"/,
  );

  // 2) Zone 1 (us-central1-c) stockout on all machine types -> deletes disk in us-central1-c -> succeeds in us-central1-a -> cleans up in us-central1-a.
  const opts = parseReleaseArgs(
    [
      "--ref", "HEAD", "--run-id", "zone-retry-ok", "--out-dir", path.join(tmp, "out-ok"),
      "--zones", "us-central1-c,us-central1-a", "--machine-types", "c2d-highcpu-56,c2d-highcpu-32",
    ],
    { repoDir },
  );
  const zoneEvents = [];
  const makeRun = ({ failAllZones = false, runId = opts.runId } = {}) => (cmd, args, runOpts) => {
    if (cmd === "git" && args.includes("--porcelain")) return "";
    if (cmd === "git" && (args.includes("ls-tree") || args.includes("show"))) return execFileSync(cmd, args, runOpts);
    if (cmd === "git" && args.includes("rev-parse")) {
      if (args.includes("HEAD^{commit}")) return `${headSha}\n`;
      return execFileSync(cmd, args, runOpts);
    }
    if (cmd === "git" && args.includes("archive")) {
      fs.writeFileSync(args[args.indexOf("-o") + 1], "fake-tar-gz");
      return "";
    }
    if (cmd === "bash" && args[0] === "-n") return execFileSync(cmd, args, runOpts);
    if (cmd === "unzip") return execFileSync(cmd, args, runOpts);
    if (path.basename(String(cmd)) === "pionc") return "";
    if (cmd.endsWith("zan-release-tool")) return `${"b".repeat(64)}\n`;
    if (cmd === "gcloud") {
      const zArg = args.find((a) => a.startsWith("--zone=")) || "";
      if (args[1] === "disks" && args[2] === "create") {
        zoneEvents.push(`disks:create:${zArg}`);
        return "";
      }
      if (args[1] === "disks" && args[2] === "describe") return "READY\n";
      if (args[1] === "disks" && args[2] === "delete") {
        zoneEvents.push(`disks:delete:${zArg}`);
        return "";
      }
      if (args[1] === "instances" && args[2] === "create") {
        const mArg = args.find((a) => a.startsWith("--machine-type=")) || "";
        zoneEvents.push(`instances:create:${zArg}:${mArg}`);
        if (failAllZones || zArg === "--zone=us-central1-c") {
          const err = new Error("Command failed");
          err.stderr = "ERROR: (gcloud.compute.instances.create) Could not fetch resource: ZONE_RESOURCE_POOL_EXHAUSTED_WITH_DETAILS (state:STOCKOUT)";
          throw err;
        }
        return "";
      }
      if (args[1] === "instances" && args[2] === "delete") {
        zoneEvents.push(`instances:delete:${zArg}`);
        return "";
      }
      if (args[0] === "storage" && args[1] === "ls") return "gs://bucket/RESULT.json\n";
      if (args[0] === "storage" && args[1] === "cp" && args[2].endsWith("/RESULT.json")) {
        fs.writeFileSync(
          args[3],
          JSON.stringify({ runId, ok: true, hostSha256: sampleSha, hostBytes: sampleBytes }),
        );
        return "";
      }
      if (args[0] === "storage" && args[1] === "cp" && args[2].endsWith("/host.zip")) {
        fs.copyFileSync(sampleZip, args[3]);
        return "";
      }
      return "";
    }
    return "";
  };

  const res = await runWinRelease(opts, { run: makeRun(), log: () => {}, sleep: () => {}, env: testPioncEnv });
  assert.equal(res.snippet.sha256, sampleSha);
  assert.deepEqual(zoneEvents, [
    "disks:create:--zone=us-central1-c",
    "instances:create:--zone=us-central1-c:--machine-type=c2d-highcpu-56",
    "instances:create:--zone=us-central1-c:--machine-type=c2d-highcpu-32",
    "disks:delete:--zone=us-central1-c",
    "disks:create:--zone=us-central1-a",
    "instances:create:--zone=us-central1-a:--machine-type=c2d-highcpu-56",
    "instances:delete:--zone=us-central1-a",
    "disks:delete:--zone=us-central1-a",
  ]);

  // 3) --keep-disk succeeding in fallback zone records the actual zone in gcloud delete command without forcing --zones in reuse command,
  //    and --reuse-disk without --zones auto-locates the disk in fallback zone us-central1-a (and errors on 0 or >1 matches).
  zoneEvents.length = 0;
  const keepLogs = [];
  const keepOpts = parseReleaseArgs(
    [
      "--ref", "HEAD", "--run-id", "zone-retry-keep", "--out-dir", path.join(tmp, "out-keep"),
      "--machine-types", "c2d-highcpu-56", "--keep-disk",
    ],
    { repoDir },
  );
  await runWinRelease(keepOpts, { run: makeRun({ runId: "zone-retry-keep" }), log: (m) => keepLogs.push(m), sleep: () => {}, env: testPioncEnv });
  const keepLogText = keepLogs.join("\n");
  assert.match(keepLogText, /reuse: node engine\/scripts\/gcp-win-release\.mjs .*--reuse-disk zan-win-zone-retry-keep-boot/);
  assert.equal(keepLogText.includes("--zones us-central1-a"), false, "reuse command should not force --zones when --reuse-disk auto-probes candidate zones");
  assert.match(keepLogText, /gcloud: gcloud compute disks delete zan-win-zone-retry-keep-boot --zone=us-central1-a/);

  const reuseEvents = [];
  const makeReuseRun = ({ presentZones, runId }) => (cmd, args, runOpts) => {
    if (cmd === "gcloud" && args[1] === "disks" && args[2] === "describe") {
      const zArg = args.find((a) => a.startsWith("--zone=")) || "";
      const z = zArg.replace("--zone=", "");
      reuseEvents.push(`disks:describe:${z}`);
      if (presentZones.includes(z)) return "READY\n";
      const err = new Error("not found");
      err.stderr = `ERROR: (gcloud.compute.disks.describe) The resource '${args[3]}' was not found`;
      throw err;
    }
    if (cmd === "gcloud" && args[1] === "instances" && args[2] === "create") {
      const zArg = args.find((a) => a.startsWith("--zone=")) || "";
      reuseEvents.push(`instances:create:${zArg}`);
      return "";
    }
    return makeRun({ runId })(cmd, args, runOpts);
  };
  const reuseOkOpts = parseReleaseArgs(
    [
      "--ref", "HEAD", "--run-id", "reuse-fallback-ok", "--out-dir", path.join(tmp, "out-reuse-ok"),
      "--reuse-disk", "zan-win-zone-retry-keep-boot",
    ],
    { repoDir },
  );
  const reuseRes = await runWinRelease(reuseOkOpts, {
    run: makeReuseRun({ presentZones: ["us-central1-a"], runId: "reuse-fallback-ok" }),
    log: () => {},
    sleep: () => {},
    env: testPioncEnv,
  });
  assert.equal(reuseRes.snippet.sha256, sampleSha);
  assert.ok(reuseEvents.includes("instances:create:--zone=us-central1-a"), "reused disk must boot VM in auto-discovered fallback zone");

  const reuseZeroOpts = parseReleaseArgs(
    [
      "--ref", "HEAD", "--run-id", "reuse-fallback-zero", "--out-dir", path.join(tmp, "out-reuse-zero"),
      "--reuse-disk", "zan-win-missing-boot",
    ],
    { repoDir },
  );
  await assert.rejects(
    () => runWinRelease(reuseZeroOpts, {
      run: makeReuseRun({ presentZones: [], runId: "reuse-fallback-zero" }),
      log: () => {},
      sleep: () => {},
      env: testPioncEnv,
    }),
    /Reused boot disk zan-win-missing-boot not found in any candidate zone/,
  );

  const reuseMultiOpts = parseReleaseArgs(
    [
      "--ref", "HEAD", "--run-id", "reuse-fallback-multi", "--out-dir", path.join(tmp, "out-reuse-multi"),
      "--reuse-disk", "zan-win-dup-boot",
    ],
    { repoDir },
  );
  await assert.rejects(
    () => runWinRelease(reuseMultiOpts, {
      run: makeReuseRun({ presentZones: ["us-central1-c", "us-central1-a"], runId: "reuse-fallback-multi" }),
      log: () => {},
      sleep: () => {},
      env: testPioncEnv,
    }),
    /found in multiple candidate zones \(us-central1-c, us-central1-a\)/,
  );

  // 4) Non-stockout error (realistic 2-line PERMISSION_DENIED) preserves second-line reason and fails fast after zone 1 without creating disk in zone 2.
  zoneEvents.length = 0;
  const permOpts = parseReleaseArgs(
    [
      "--ref", "HEAD", "--run-id", "zone-perm-fail", "--out-dir", path.join(tmp, "out-perm"),
      "--zones", "us-central1-c,us-central1-a", "--machine-types", "c2d-highcpu-56,c2d-highcpu-32",
    ],
    { repoDir },
  );
  await assert.rejects(
    () =>
      runWinRelease(permOpts, {
        run: (cmd, args, runOpts) => {
          if (cmd === "gcloud" && args[1] === "instances" && args[2] === "create") {
            const zArg = args.find((a) => a.startsWith("--zone=")) || "";
            const mArg = args.find((a) => a.startsWith("--machine-type=")) || "";
            zoneEvents.push(`instances:create:${zArg}:${mArg}`);
            const err = new Error("Command failed: gcloud compute instances create ... --metadata=zan-tar-sha=deadbeef503cafe");
            err.stderr =
              "ERROR: (gcloud.compute.instances.create) Could not fetch resource:\n" +
              " - Required 'compute.instances.create' permission for 'projects/afk-internal/zones/us-central1-c/instances/zan-win-zone-perm-fail'";
            throw err;
          }
          return makeRun({ runId: "zone-perm-fail" })(cmd, args, runOpts);
        },
        log: () => {},
        sleep: () => {},
        env: testPioncEnv,
      }),
    (err) => {
      assert.match(err.message, /non-retryable/);
      assert.match(err.message, /Required 'compute\.instances\.create' permission/);
      return true;
    },
  );
  assert.deepEqual(zoneEvents, [
    "disks:create:--zone=us-central1-c",
    "instances:create:--zone=us-central1-c:--machine-type=c2d-highcpu-56",
    "instances:create:--zone=us-central1-c:--machine-type=c2d-highcpu-32",
    "instances:delete:--zone=us-central1-c",
    "disks:delete:--zone=us-central1-c",
  ]);

  // 4b) Large machine type quota exceeded still falls back to smaller machine type in the SAME zone and succeeds.
  zoneEvents.length = 0;
  const quotaFallbackOpts = parseReleaseArgs(
    [
      "--ref", "HEAD", "--run-id", "quota-same-zone", "--out-dir", path.join(tmp, "out-quota-ok"),
      "--zones", "us-central1-c,us-central1-a", "--machine-types", "c2d-highcpu-56,c2d-highcpu-32",
    ],
    { repoDir },
  );
  const quotaRes = await runWinRelease(quotaFallbackOpts, {
    run: (cmd, args, runOpts) => {
      if (cmd === "gcloud" && args[1] === "instances" && args[2] === "create") {
        const zArg = args.find((a) => a.startsWith("--zone=")) || "";
        const mArg = args.find((a) => a.startsWith("--machine-type=")) || "";
        zoneEvents.push(`instances:create:${zArg}:${mArg}`);
        if (mArg === "--machine-type=c2d-highcpu-56") {
          const err = new Error("Command failed");
          err.stderr =
            "ERROR: (gcloud.compute.instances.create) Could not fetch resource:\n" +
            " - Quota 'C2D_CPUS' exceeded.  Limit: 48.0 in region us-central1.";
          throw err;
        }
        return "";
      }
      return makeRun({ runId: "quota-same-zone" })(cmd, args, runOpts);
    },
    log: () => {},
    sleep: () => {},
    env: testPioncEnv,
  });
  assert.equal(quotaRes.snippet.sha256, sampleSha);
  assert.deepEqual(zoneEvents, [
    "disks:create:--zone=us-central1-c",
    "instances:create:--zone=us-central1-c:--machine-type=c2d-highcpu-56",
    "instances:create:--zone=us-central1-c:--machine-type=c2d-highcpu-32",
    "instances:delete:--zone=us-central1-c",
    "disks:delete:--zone=us-central1-c",
  ]);

  // 5) Standalone --cleanup scans all candidate zones to delete VM and disk.
  const cleanupOpts = parseReleaseArgs(
    ["--cleanup", "--run-id", "zone-cleanup-all", "--out-dir", path.join(tmp, "out-cleanup")],
    { repoDir },
  );
  const cleanupDeletes = [];
  await runWinRelease(cleanupOpts, {
    run: (cmd, args) => {
      if (cmd === "gcloud" && args[0] === "compute" && args[2] === "delete") {
        const zArg = args.find((a) => a.startsWith("--zone=")) || "";
        cleanupDeletes.push(`${args[1]}:${zArg}`);
      }
      return "";
    },
    log: () => {},
    sleep: () => {},
  });
  assert.deepEqual(cleanupDeletes, [
    "instances:--zone=us-central1-c",
    "disks:--zone=us-central1-c",
    "instances:--zone=us-central1-a",
    "disks:--zone=us-central1-a",
    "instances:--zone=us-central1-b",
    "disks:--zone=us-central1-b",
    "instances:--zone=us-central1-f",
    "disks:--zone=us-central1-f",
  ]);

  // 6) All zones fail with leading 350-char WARNING -> thrown Error & logs preserve trailing real gcloud ERROR per zone/machine type.
  const warnPrefix = `WARNING: ${"w".repeat(350)} deprecation notice`;
  const failLogs = [];
  const failOpts = parseReleaseArgs(
    [
      "--ref", "HEAD", "--run-id", "zone-retry-fail", "--out-dir", path.join(tmp, "out-fail"),
      "--zones", "us-central1-c,us-central1-a", "--machine-types", "c2d-highcpu-56", "--no-spot",
    ],
    { repoDir },
  );
  await assert.rejects(
    () =>
      runWinRelease(failOpts, {
        run: (cmd, args, runOpts) => {
          if (cmd === "gcloud" && args[1] === "instances" && args[2] === "create") {
            const err = new Error("Command failed");
            err.stderr = `${warnPrefix}\nERROR: (gcloud.compute.instances.create) Could not fetch resource: ZONE_RESOURCE_POOL_EXHAUSTED_WITH_DETAILS (state:STOCKOUT)`;
            throw err;
          }
          return makeRun({ failAllZones: true, runId: "zone-retry-fail" })(cmd, args, runOpts);
        },
        log: (m) => failLogs.push(m),
        sleep: () => {},
        env: testPioncEnv,
      }),
    (err) => {
      assert.match(err.message, /Failed to create Standard VM zan-win-zone-retry-fail in us-central1-c,us-central1-a/);
      assert.match(err.message, /us-central1-c\/c2d-highcpu-56:.*ZONE_RESOURCE_POOL_EXHAUSTED_WITH_DETAILS/);
      assert.match(err.message, /us-central1-a\/c2d-highcpu-56:.*ZONE_RESOURCE_POOL_EXHAUSTED_WITH_DETAILS/);
      return true;
    },
  );
  assert.match(failLogs.join("\n"), /ZONE_RESOURCE_POOL_EXHAUSTED_WITH_DETAILS/);
});
