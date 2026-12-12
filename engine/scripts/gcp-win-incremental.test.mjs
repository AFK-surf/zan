import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";
import { describeBuild, engineInputs, hasCommit } from "./engine-build-id.mjs";
import {
  INPUT_OBJECTS,
  OUTPUT_OBJECTS,
  PHASES,
  resourceNotFound,
  gcsRead,
  gcsUpload,
  overwriteRefused,
  cleanupRun,
  decide,
  gcloudPlan,
  judgeCase,
  judgeResult,
  loadCase,
  loadPin,
  restorePaths,
  snapshotMismatch,
  stageInputs,
  startupScript,
} from "./gcp-win-incremental.mjs";

const WIN_INPUTS = engineInputs("win32-x64");
const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const rootDir = path.resolve(scriptDir, "..", "..");
const cases = JSON.parse(fs.readFileSync(path.join(rootDir, "engine/gcp/cases.json"), "utf8")).cases;
const EXPECTED = { runId: "r1", headSha: "a".repeat(40), inputDigest: "b".repeat(64) };
const result = (extra) => ({ ...EXPECTED, infra: false, ...extra });

test("the pin names a read-only snapshot and a build record of its baseline", () => {
  const pin = loadPin();
  assert.match(pin.snapshot, /^zan-win-m160-/);
  assert.equal(pin.base.platform, "win32-x64");
  assert.ok(pin.maxRunMinutes > 0 && pin.maxRunMinutes <= 60);
  assert.equal(pin.vmServiceAccount, undefined, "the VM runs without a service account");
  const manifest = JSON.parse(fs.readFileSync(path.join(rootDir, "engine-manifest.json"), "utf8"));
  assert.equal(pin.base.chromiumCommit, manifest.chromiumCommit);
  if (hasCommit(rootDir, pin.base.zanCommit)) {
    // the snapshot was built from ac887be with the node applier: its record uses digest version 1
    assert.deepEqual(describeBuild(rootDir, pin.base.zanCommit, "win32-x64", { schemaVersion: 1 }), pin.base);
  }
});

test("a candidate on another Chromium or GN profile is unverified, not compiled", () => {
  const pin = loadPin();
  assert.equal(snapshotMismatch(pin, { ...pin.base }), null);
  assert.match(snapshotMismatch(pin, { ...pin.base, chromiumCommit: "0".repeat(40) }), /bake a new snapshot/);
  assert.match(snapshotMismatch(pin, { ...pin.base, gnArgsSha256: "f".repeat(64) }), /rebuilds every object/);
});

test("gcloud plan only reads the snapshot, gives the VM no credential and tears the VM and disk down", () => {
  const pin = loadPin();
  const plan = gcloudPlan(pin, "r1");
  const all = [plan.disk, plan.vm, plan.deleteVm, plan.deleteDisk].flat().join(" ");
  assert.doesNotMatch(all, /snapshots create|images create|--source-disk|--service-account=|--scopes=/);
  assert.ok(plan.disk.includes(`--source-snapshot=${pin.snapshot}`));
  assert.ok(plan.vm.includes("--no-service-account") && plan.vm.includes("--no-scopes"));
  assert.ok(plan.vm.includes(`--max-run-duration=${pin.maxRunMinutes}m`));
  assert.ok(plan.vm.includes("--instance-termination-action=DELETE"));
  for (const step of [plan.disk, plan.vm]) assert.ok(step.includes("--labels=zan-ci=true,zan-ci-run=r1"));
  assert.ok(plan.deleteVm.includes("--delete-disks=all") && plan.deleteVm.includes("--quiet"));
  assert.match(startupScript(), /zan-ci-urls/);
  assert.doesNotMatch(startupScript(), /gcloud/);
  assert.deepEqual(OUTPUT_OBJECTS.slice(0, PHASES.length), PHASES.map((p, i) => `status-${String(i + 1).padStart(2, "0")}-${p}.json`));
  assert.equal(new Set([...INPUT_OBJECTS, ...OUTPUT_OBJECTS]).size, INPUT_OBJECTS.length + OUTPUT_OBJECTS.length);
});

test("cleanup reports deleted only when both deletes succeed or find nothing", () => {
  const pin = loadPin();
  const fake = (answers) => {
    const calls = [];
    return { calls, gcloud: (a) => (calls.push(a.slice(0, 3).join(" ")), answers.shift()) };
  };
  const notFound = (kind) => `ERROR: (gcloud.compute.${kind}.delete) Could not fetch resource:\n - The resource 'projects/code-kitchen-343607/zones/us-central1-a/${kind}/zan-ci-r1' was not found`;
  let f = fake([{ status: 0 }, { status: 1, stderr: notFound("disks") }]);
  assert.deepEqual(cleanupRun(pin, "r1", f.gcloud), []);
  assert.deepEqual(f.calls, ["compute instances delete", "compute disks delete"]);
  f = fake([{ status: 1, stderr: notFound("instances") }, { status: 2, stderr: "PERMISSION_DENIED" }]);
  const failures = cleanupRun(pin, "r1", f.gcloud);
  assert.equal(failures.length, 1);
  assert.match(failures[0], /compute disks delete zan-ci-r1: PERMISSION_DENIED/);
  for (const stderr of ["ERROR: (gcloud.auth) credential file not found", "file not found", "ERROR: The resource 'projects/p/zones/z/instances/someone-else' was not found"]) {
    f = fake([{ status: 1, stderr }, { status: 1, stderr }]);
    assert.equal(cleanupRun(pin, "r1", f.gcloud).length, 2, stderr);
  }
  assert.ok(resourceNotFound("zan-ci-r1").test(notFound("instances")));
  assert.ok(!resourceNotFound("zan-ci-r1").test(notFound("instances").replace("zan-ci-r1", "zan-ci-r12")));
  f = fake([{ status: 1, stderr: notFound("instances").replace("zan-ci-r1", "zan-ci-r2") }, { status: 0 }]);
  assert.equal(cleanupRun(pin, "r1", f.gcloud).length, 1, "another run's not-found is not this run's");
});

test("GCS IO needs only objects.create (create-only) and objects.get", async () => {
  const pin = loadPin();
  const calls = [];
  const fetchImpl = async (url, init = {}) => {
    calls.push({ url, method: init.method ?? "GET", auth: init.headers?.authorization });
    if (url.includes("missing")) return { ok: false, status: 404, text: async () => "" };
    if (url.includes("denied")) return { ok: false, status: 403, text: async () => "forbidden" };
    return { ok: true, status: 200, text: async () => "body" };
  };
  const token = async () => "t0k";
  const file = path.join(os.tmpdir(), `zan-gcs-${process.pid}`);
  fs.writeFileSync(file, "x");
  try {
    await gcsUpload(pin, "r1/in/params.json", file, { fetchImpl, token });
    assert.equal(calls[0].method, "POST");
    assert.match(calls[0].url, /\/upload\/storage\/v1\/b\/zan-build-code-kitchen-343607\/o\?uploadType=media&ifGenerationMatch=0&name=ci%2Fr1%2Fin%2Fparams\.json$/);
    assert.equal(calls[0].auth, "Bearer t0k");
    assert.equal(await gcsRead(pin, "r1/out/RESULT.json", { fetchImpl, token }), "body");
    assert.match(calls[1].url, /\/storage\/v1\/b\/zan-build-code-kitchen-343607\/o\/ci%2Fr1%2Fout%2FRESULT\.json\?alt=media$/);
    assert.equal(await gcsRead(pin, "missing", { fetchImpl, token }), null);
    await assert.rejects(gcsRead(pin, "denied", { fetchImpl, token }), /HTTP 403/);
    await assert.rejects(gcsUpload(pin, "denied", file, { fetchImpl, token }), /HTTP 403/);
  } finally {
    fs.rmSync(file, { force: true });
  }
  const src = fs.readFileSync(path.join(scriptDir, "gcp-win-incremental.mjs"), "utf8");
  assert.doesNotMatch(src, /"storage", "(cp|cat|ls)"/, "gcloud storage cp/cat list the bucket");
});

test("a second write through a signed output URL must be refused with 412", async () => {
  const seen = [];
  const answer = (status) => async (url, init) => (seen.push(init.headers["x-goog-if-generation-match"]), { status });
  assert.equal(await overwriteRefused("https://x", answer(412)), true);
  assert.equal(await overwriteRefused("https://x", answer(200)), "HTTP 200");
  assert.equal(await overwriteRefused("https://x", async () => { throw new Error("offline"); }), "offline");
  assert.deepEqual(seen, ["0", "0"]);
});

test("the snapshot check comes before the skip: moving only the pin is unverified, an untouched bundle skips", () => {
  assert.deepEqual(decide({ mismatch: "Chromium x differs", changedSince: [], hasCase: false }).action, "unverified");
  assert.deepEqual(decide({ mismatch: null, changedSince: [], hasCase: false }).action, "skip");
  assert.deepEqual(decide({ mismatch: null, changedSince: [], hasCase: true }).action, "compile");
  assert.deepEqual(decide({ mismatch: null, changedSince: ["engine/patches/0001-startup-and-crash.patch"], hasCase: false }).action, "compile");
  assert.deepEqual(decide({ mismatch: null, changedSince: null, hasCase: false }).action, "compile");
});

test("signed URLs name the bucket region and make every PUT a create-only write", () => {
  const pin = loadPin();
  assert.match(pin.gcsRegion, /^[a-z]+-[a-z]+\d$|^[a-z]+$/);
  const src = fs.readFileSync(path.join(scriptDir, "gcp-win-incremental.mjs"), "utf8");
  assert.ok(src.includes("args.push(`--region=${pin.gcsRegion}`);"));
  assert.ok(src.includes('"--headers=content-type=application/octet-stream,x-goog-if-generation-match=0"'));
  const ps1 = fs.readFileSync(path.join(scriptDir, "gcp-win-incremental.ps1"), "utf8");
  assert.match(ps1, /-Headers @\{ "x-goog-if-generation-match" = "0" \}/);
  assert.match(ps1, /"diff", "--cached", "--name-only"/);
  assert.match(ps1, /"diff", "HEAD", "--name-only"/);
  assert.doesNotMatch(ps1, /--error-unmatch/);
});

test("only a strictly typed, identity-bound, final-phase result is green; infra wins", () => {
  assert.equal(judgeResult(result({ ok: true, phase: "verify" }), EXPECTED).verdict, "green");
  assert.equal(judgeResult(result({ ok: false, phase: "compile", error: "x" }), EXPECTED).verdict, "red");
  for (const bad of [
    result({ ok: "false", phase: "compile" }),
    result({ ok: "true", phase: "verify" }),
    result({ ok: 1, phase: "verify" }),
    result({ ok: true, phase: "compile" }),
    result({ ok: false, phase: "somewhere" }),
    result({ ok: true, phase: "verify", infra: true }),
    result({ ok: false, phase: "compile", infra: true }),
    result({ ok: true, phase: "verify", infra: "false" }),
    { ok: true, phase: "verify", infra: false },
    result({ ok: true, phase: "verify", runId: "r0" }),
    result({ ok: true, phase: "verify", headSha: "c".repeat(40) }),
    result({ ok: true, phase: "verify", inputDigest: "d".repeat(64) }),
    null,
    "green",
  ]) {
    assert.equal(judgeResult(bad, EXPECTED).verdict, "unverified", JSON.stringify(bad));
  }
});

test("a case passes only when the gate turns red where and how it expects", () => {
  const c = loadCase("combined");
  const log = "zan_invar_texture_view_win.cc(157,29): error: [chromium-rawptr] Use raw_ptr\n" +
    "knownfolders.h(29,1): error: unknown type name 'EXTERN_C'\n";
  assert.equal(judgeCase(c, result({ ok: false, phase: "compile" }), log, EXPECTED).blocked, true);
  assert.match(judgeCase(c, result({ ok: true, phase: "verify" }), log, EXPECTED).why, /false green/);
  assert.match(judgeCase(c, result({ ok: false, phase: "compile", infra: true }), log, EXPECTED).why, /unverified/);
  assert.match(judgeCase(c, result({ ok: "false", phase: "compile" }), log, EXPECTED).why, /unverified/);
  assert.match(judgeCase(c, result({ ok: false, phase: "gn_check" }), log, EXPECTED).why, /expected compile/);
  assert.match(judgeCase(c, result({ ok: false, phase: "compile" }), log.split("\n")[0], EXPECTED).why, /no log line matches/);
});

test("restore covers every non-Zan-owned overlay path of the snapshot base and the candidate manifest", () => {
  const pin = loadPin();
  if (!hasCommit(rootDir, pin.base.zanCommit)) return;
  const paths = restorePaths(rootDir, pin.base.zanCommit, "HEAD");
  for (const p of [
    "chrome/app/theme/chromium/win/chromium.ico",
    "chrome/browser/ui/tabs/zan_tab_lifecycle.cc",
    "chrome/browser/ui/tabs/zan_tab_lifecycle.h",
  ]) assert.ok(paths.includes(p), p);
  assert.ok(!paths.some((p) => p.startsWith("chrome/browser/ui/zan/") || p.startsWith("chrome/app/theme/zan/")));
});

test("every acceptance case stages on this tree and changes what it says", () => {
  assert.deepEqual(
    cases.map((c) => c.id),
    ["raw-ptr-plugin", "win-header-order", "missing-gn-dep", "undefined-symbol", "missing-read-only-input", "combined"],
  );
  const head = fs.mkdtempSync(path.join(os.tmpdir(), "zan-case-head-"));
  try {
    stageInputs(rootDir, "HEAD", head);
    for (const c of cases) {
      for (const e of c.expect) new RegExp(e.pattern);
      if (!c.apply.every((s) => !s.revert || hasCommit(rootDir, s.revert))) continue;
      const stage = fs.mkdtempSync(path.join(os.tmpdir(), `zan-case-${c.id}-`));
      try {
        stageInputs(rootDir, "HEAD", stage, loadCase(c.id));
        assert.equal(spawnSync("diff", ["-r", "-q", head, stage], { encoding: "utf8" }).status, 1, `${c.id} must change the staged inputs`);
        for (const s of c.apply) {
          if (s.drop) assert.equal(fs.existsSync(path.join(stage, s.drop)), false);
          if (s.edit) assert.notEqual(fs.readFileSync(path.join(stage, s.edit), "utf8"), fs.readFileSync(path.join(head, s.edit), "utf8"));
        }
      } finally {
        fs.rmSync(stage, { recursive: true, force: true });
      }
    }
    for (const p of WIN_INPUTS) assert.ok(fs.existsSync(path.join(head, p)), `${p} is staged`);
    assert.equal(fs.existsSync(path.join(head, "ui/packages/zan_shell")), false, "only engine inputs travel");
    assert.equal(fs.existsSync(path.join(head, "engine/gn/mac.gn")), false, "only win32-x64 inputs travel");
    for (const p of ["engine/patches/manifest.json", "engine/scripts/patch-manifest.mjs"]) {
      if (fs.existsSync(path.join(rootDir, p))) assert.ok(fs.existsSync(path.join(head, p)), `${p} travels for the patch carrier`);
    }
  } finally {
    fs.rmSync(head, { recursive: true, force: true });
  }
});

test("engine-compile-win.yml: every PR, merge groups, cleanup always, never a pass for an unverified lane", () => {
  const wf = fs.readFileSync(path.join(rootDir, ".github/workflows/engine-compile-win.yml"), "utf8");
  assert.doesNotMatch(wf, /^\s+paths(-ignore)?:/m, "no path filters: a required check must always start");
  assert.match(wf, /\n  pull_request:\n  push:\n    branches: \[main\]\n/);
  assert.match(wf, /\n  merge_group:\n    types: \[checks_requested\]\n/);
  assert.match(wf, /github\.event\.merge_group\.base_sha/);
  assert.match(wf, /- name: Delete this run's VM and disk\n        if: always\(\)\n/);
  assert.match(wf, /--cleanup --run-id "gh\$\{GITHUB_RUN_ID\}-\$\{GITHUB_RUN_ATTEMPT\}"/);
  assert.match(wf, /--deadline-minutes 18/);
  assert.match(wf, /macOS host compile\|unverified \(runner not provisioned\)/);
  assert.match(wf, /unverified \(GCP credentials not configured\)/);
  assert.match(wf, /conclusion=neutral/);
  assert.doesNotMatch(wf, /conclusion=success/);
  assert.match(wf, /vars\.ZAN_GCP_WIF_PROVIDER != '' && vars\.ZAN_GCP_CI_SA != ''/);
});

test("a cancelled run deletes its VM and disk, and a failed delete is never reported as deleted", { skip: process.platform === "win32" }, async () => {
  const bin = fs.mkdtempSync(path.join(os.tmpdir(), "zan-fake-gcloud-"));
  const log = path.join(bin, "calls.log");
  fs.writeFileSync(
    path.join(bin, "gcloud"),
    `#!/bin/bash
echo "$*" >> "${log}"
case "$*" in
  *"sign-url"*) node -e 'console.log(JSON.stringify(process.argv.slice(1).filter((a) => a.startsWith("gs://")).map((a) => ({ resource: a, signed_url: "https://x/" + a }))))' -- "$@";;
  *"instances create"*) touch "${bin}/creating"; sleep 30;;
  *"disks delete"*) [ -n "$DISK_DENY" ] && { echo PERMISSION_DENIED >&2; exit 2; }; exit 0;;
  *) exit 0;;
esac
`,
    { mode: 0o755 },
  );
  const http = await import("node:http");
  const server = http.createServer((req, res) => {
    req.resume();
    req.on("end", () => {
      res.statusCode = req.method === "POST" ? 200 : 404;
      res.end("{}");
    });
  });
  await new Promise((r) => server.listen(0, "127.0.0.1", r));
  const env = { ...process.env, PATH: `${bin}:${process.env.PATH}`, GITHUB_STEP_SUMMARY: "", ZAN_GCS_ENDPOINT: `http://127.0.0.1:${server.address().port}` };
  try {
    const { spawn } = await import("node:child_process");
    const child = spawn(process.execPath, [path.join(scriptDir, "gcp-win-incremental.mjs"), "--run-id", "cancel1"], { env, stdio: ["ignore", "pipe", "pipe"] });
    let out = "";
    child.stdout.on("data", (d) => (out += d));
    for (let i = 0; i < 200 && !fs.existsSync(path.join(bin, "creating")); i++) await new Promise((r) => setTimeout(r, 100));
    child.kill("SIGTERM");
    const code = await new Promise((r) => child.on("close", r));
    assert.equal(code, 143, out);
    const calls = fs.readFileSync(log, "utf8");
    assert.match(calls, /compute instances delete zan-ci-cancel1 /);
    assert.match(calls, /compute disks delete zan-ci-cancel1 /);
    assert.match(out, /cancelled; zan-ci-cancel1 deleted/);

    const denied = spawnSync(process.execPath, [path.join(scriptDir, "gcp-win-incremental.mjs"), "--cleanup", "--run-id", "deny1"], { env: { ...env, DISK_DENY: "1" }, encoding: "utf8" });
    assert.equal(denied.status, 2);
    assert.match(denied.stdout, /cleanup of zan-ci-deny1 FAILED/);
    assert.doesNotMatch(denied.stdout, /no VM or disk left|deleted/);
  } finally {
    server.close();
    fs.rmSync(bin, { recursive: true, force: true });
  }
});

test("the VM applies the patches with the carrier engine/patches/manifest.json names", () => {
  const ps1 = fs.readFileSync(path.join(scriptDir, "gcp-win-incremental.ps1"), "utf8");
  assert.match(ps1, /if \(\$kind -eq "git-apply"\) \{\r?\n\s+\$carrier = .*patch-manifest\.mjs`" apply --src `"\$SRC`" --repo `"\$WORK\\in`""/);
  assert.match(ps1, /elseif \(\$kind -eq "node-entry"\)/);
  assert.match(ps1, /throw "unknown patch carrier/);
  assert.match(ps1, /Must \$carrier\r?\n\s+Must \$carrier/);
});
