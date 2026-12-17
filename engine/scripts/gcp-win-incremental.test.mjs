import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test, { before, describe } from "node:test";
import { fileURLToPath } from "node:url";
import { describeBuild, engineInputs, ensureCommit, hasCommit } from "./engine-build-id.mjs";
import {
  INPUT_OBJECTS,
  OUTPUT_OBJECTS,
  PHASES,
  resourceNotFound,
  gcsRead,
  gcsReadPatiently,
  gcsUpload,
  overwriteRefused,
  resultInTime,
  budgetSignal,
  bakeRefusal,
  acquireLease,
  parseLease,
  resourcesGone,
  liveLeaseHolder,
  SSD_QUOTA,
  releaseLeaseSync,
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

// Each CLI run below drives the real driver against its own fake gcloud, temp dir and loopback GCS, and
// mostly waits on fake `sleep`s and timers. They share no state, so they run concurrently in one suite.
const cliTests = [];
const cliTest = (...args) => cliTests.push(args);

test("the pin names a read-only snapshot and a build record of its baseline", () => {
  const pin = loadPin();
  assert.match(pin.snapshot, /^zan-win-m160-/);
  assert.equal(pin.base.platform, "win32-x64");
  assert.ok(pin.maxRunMinutes > 0 && pin.maxRunMinutes <= 60);
  assert.equal(pin.vmServiceAccount, undefined, "the VM runs without a service account");
  const manifest = JSON.parse(fs.readFileSync(path.join(rootDir, "engine-manifest.json"), "utf8"));
  assert.equal(pin.base.chromiumCommit, manifest.chromiumCommit);
  if (hasCommit(rootDir, pin.base.zanCommit)) {
    // baked from 544a7ad with the standard patches: its record uses the current digest version
    assert.deepEqual(describeBuild(rootDir, pin.base.zanCommit, "win32-x64"), pin.base);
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

test("engine-compile-win.yml: manual workflow_dispatch only, cleanup always, never a pass for an unverified lane", () => {
  const wf = fs.readFileSync(path.join(rootDir, ".github/workflows/engine-compile-win.yml"), "utf8");
  const onBlock = wf.match(/^on:\n([\s\S]*?)(?=^\S)/m)?.[1] ?? "";
  const onTriggers = [...onBlock.matchAll(/^  ([a-z_]+):/gm)].map((m) => m[1]);
  assert.deepEqual(onTriggers, ["workflow_dispatch"], "only manual workflow_dispatch trigger is allowed");
  assert.doesNotMatch(wf, /^\s*merge_group:/m, "GCP must never auto-trigger on merge_group");
  assert.doesNotMatch(wf, /^\s*pull_request(_target)?:/m, "GCP must never auto-trigger on pull_request");
  assert.doesNotMatch(wf, /^\s*push:/m, "GCP must never auto-trigger on push");
  assert.doesNotMatch(wf, /^\s*schedule:/m, "GCP must never auto-trigger on schedule");
  assert.doesNotMatch(wf, /github\.event\.merge_group\./, "no leftover merge_group event references");
  assert.doesNotMatch(wf, /deferred to the merge queue/, "no leftover merge queue deferral lane");
  assert.match(wf, /- name: Delete this run's VM and disk\n        if: always\(\) && vars\.ZAN_GCP_WIF_PROVIDER != '' && vars\.ZAN_GCP_CI_SA != ''\n/);
  assert.match(wf, /--cleanup --run-id "gh\$\{GITHUB_RUN_ID\}-\$\{GITHUB_RUN_ATTEMPT\}"/);
  assert.match(wf, /--deadline-minutes 18/);
  assert.match(wf, /macOS host compile\|unverified \(runner not provisioned\)/);
  assert.match(wf, /unverified \(GCP credentials not configured\)/);
  assert.match(wf, /conclusion=neutral/);
  assert.doesNotMatch(wf, /conclusion=success/);
  assert.match(wf, /vars\.ZAN_GCP_WIF_PROVIDER != '' && vars\.ZAN_GCP_CI_SA != ''/);
});

cliTest("a cancelled run deletes its VM and disk, and a failed delete is never reported as deleted", { skip: process.platform === "win32" }, async () => {
  const bin = fs.mkdtempSync(path.join(os.tmpdir(), "zan-fake-gcloud-"));
  const log = path.join(bin, "calls.log");
  fs.writeFileSync(
    path.join(bin, "gcloud"),
    `#!/bin/bash
echo "$*" >> "${log}"
case "$*" in
  *"sign-url"*) node -e 'console.log(JSON.stringify(process.argv.slice(1).filter((a) => a.startsWith("gs://")).map((a) => ({ resource: a, signed_url: "https://x/" + a }))))' -- "$@";;
  *"instances create"*) touch "${bin}/creating"; sleep 3;;
  *"describe"*) echo "ERROR: The resource 'projects/p/zones/z/$2/$4' was not found" >&2; exit 1;;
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
      res.end('{"generation":"1"}');
    });
  });
  await new Promise((r) => server.listen(0, "127.0.0.1", r));
  const env = { ...process.env, PATH: `${bin}:${process.env.PATH}`, GITHUB_STEP_SUMMARY: "", ZAN_GCS_ENDPOINT: `http://127.0.0.1:${server.address().port}` };
  try {
    const { spawn } = await import("node:child_process");
    // Exercise cancellation even when the checkout's GN args differ from the warm snapshot.
    const child = spawn(process.execPath, [path.join(scriptDir, "gcp-win-incremental.mjs"), "--head", loadPin().base.zanCommit, "--run-id", "cancel1"], { env, stdio: ["ignore", "pipe", "pipe"] });
    const exited = new Promise((r) => child.once("exit", r));
    let out = "";
    let err = "";
    child.stdout.on("data", (d) => (out += d));
    child.stderr.on("data", (d) => (err += d));
    const creating = path.join(bin, "creating");
    for (let i = 0; i < 200 && child.exitCode === null && child.signalCode === null && !fs.existsSync(creating); i++) {
      await new Promise((r) => setTimeout(r, 100));
    }
    try {
      assert.ok(fs.existsSync(creating), `instances create never started\n${out}${err}`);
    } finally {
      if (child.exitCode === null && child.signalCode === null) child.kill("SIGTERM");
      await exited;
    }
    assert.equal(child.exitCode, 143, out + err);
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

test("--bake runs only locally for the owner, never with a case, and only under a warm-snapshot name", () => {
  const ok = { bake: true, ci: false, testCase: null, snapshotName: "zan-win-m160-slim-warm-20261212-main-4c36a88" };
  assert.equal(bakeRefusal({ ...ok, bake: false, ci: true }), null);
  assert.equal(bakeRefusal(ok), null);
  assert.match(bakeRefusal({ ...ok, ci: true }), /never in CI/);
  assert.match(bakeRefusal({ ...ok, testCase: { id: "x" } }), /takes no --case/);
  for (const bad of ["", "prod-disk", "zan-win-m160-UPPER", "zan-win-m160-", "zan-win-m160-a-", `zan-win-m160-${"a".repeat(60)}`]) assert.match(bakeRefusal({ ...ok, snapshotName: bad }), /--snapshot-name/);
  const r = spawnSync(process.execPath, [path.join(scriptDir, "gcp-win-incremental.mjs"), "--bake", "--snapshot-name", ok.snapshotName, "--plan"], {
    encoding: "utf8",
    env: { ...process.env, GITHUB_ACTIONS: "true" },
  });
  assert.equal(r.status, 2);
  assert.match(r.stderr, /never in CI/);
  const wf = fs.readFileSync(path.join(rootDir, ".github/workflows/engine-compile-win.yml"), "utf8");
  assert.doesNotMatch(wf, /--bake|snapshots create/);
});

test("the build lease: create-only acquire, strict holder, takeover only when the predecessor is gone", async () => {
  const pin = loadPin();
  let clock = Date.parse("2026-12-12T10:00:00Z");
  const now = () => clock;
  const sleep = async (ms) => {
    clock += ms;
  };
  const make = (state) => {
    const calls = [];
    const fetchImpl = async (url, init = {}) => {
      const method = init.method ?? "GET";
      calls.push(`${method} ${url.replace(/^.*\/b\/zan-build-code-kitchen-343607\/o/, "")}`);
      if (method === "POST") {
        if (!url.includes("ifGenerationMatch=0")) throw new Error("lease writes must be create-only");
        if (state.text !== undefined) return { ok: false, status: 412, text: async () => "" };
        state.text = init.body;
        state.generation = "7";
        return { ok: true, status: 200, json: async () => ({ generation: "7" }) };
      }
      if (method === "DELETE") {
        assert.match(url, new RegExp(`ifGenerationMatch=${state.generation}$`));
        state.text = undefined;
        return { ok: true, status: 204, text: async () => "" };
      }
      if (url.includes("alt=media")) return { ok: true, status: 200, text: async () => state.text };
      return { ok: true, status: 200, json: async () => ({ generation: state.generation, timeCreated: state.created }) };
    };
    return { calls, fetchImpl, state };
  };
  const gone = [];
  const opts = (f, predecessorGone = async (who) => (gone.push(who), true)) => ({
    ttlMinutes: 50, until: clock + 4 * 60_000, fetchImpl: f.fetchImpl, token: async () => "t", now, sleep, log: () => {}, predecessorGone,
  });
  const lease = (v) => JSON.stringify(v);

  const free = make({});
  assert.deepEqual(await acquireLease(pin, "r1", opts(free)), { acquired: true, generation: "7" });
  assert.match(free.calls[0], /^POST \?uploadType=media&ifGenerationMatch=0&name=ci%2Flease\.json$/);

  const held = make({ text: lease({ runId: "gh1-1", ttlMinutes: 50 }), generation: "3", created: new Date(clock).toISOString() });
  assert.deepEqual(await acquireLease(pin, "r2", opts(held)), { busy: "gh1-1" });
  assert.ok(!held.calls.some((c) => c.startsWith("DELETE")), "a live lease is never taken");

  for (const bad of [lease({ runId: "", ttlMinutes: 50 }), lease({ runId: "x", ttlMinutes: -5 }), "null", "", "{", lease({ runId: "x", ttlMinutes: "50" }), lease({ runId: "x", ttlMinutes: 9999 })]) {
    clock = Date.parse("2026-12-12T10:00:00Z");
    const m = make({ text: bad, generation: "3", created: new Date(clock - 120 * 60_000).toISOString() });
    const r = await acquireLease(pin, "r4", opts(m));
    assert.equal(r.acquired, undefined, `${bad} must block`);
    assert.match(r.busy, /malformed/);
    assert.ok(!m.calls.some((c) => c.startsWith("DELETE")), `${bad} is not taken over before ${300} min`);
  }

  clock = Date.parse("2026-12-12T10:00:00Z");
  const stillThere = make({ text: lease({ runId: "dead", ttlMinutes: 50 }), generation: "3", created: new Date(clock - 51 * 60_000).toISOString() });
  const blocked = await acquireLease(pin, "r5", opts(stillThere, async () => false));
  assert.match(blocked.busy, /dead \(expired, but its VM or disk still exists\)/);
  assert.ok(!stillThere.calls.some((c) => c.startsWith("DELETE")));

  const stale = make({ text: lease({ runId: "dead", ttlMinutes: 50 }), generation: "3", created: new Date(clock - 51 * 60_000).toISOString() });
  assert.deepEqual(await acquireLease(pin, "r3", opts(stale)), { acquired: true, generation: "7" });
  assert.ok(stale.calls.some((c) => c === "DELETE /ci%2Flease.json?ifGenerationMatch=3"));
  assert.equal(gone.at(-1), "dead");

  const malformedOld = make({ text: "{", generation: "4", created: new Date(clock - 301 * 60_000).toISOString() });
  assert.deepEqual(await acquireLease(pin, "r6", opts(malformedOld)), { acquired: true, generation: "7" });
  assert.equal(gone.at(-1), null, "a malformed expired lease is taken only when no zan-ci resource exists");

  const runs = [];
  const fakeRun = (cmd, args, o) => (runs.push({ argv: [cmd, ...args].join(" "), input: o?.input }), cmd === "gcloud" ? { status: 0, stdout: "secret-token\n" } : { status: 0, stdout: "204" });
  assert.equal(releaseLeaseSync(pin, "7", fakeRun), null);
  assert.match(runs[1].argv, /curl -sS -K - .*-X DELETE .*ci%2Flease\.json\?ifGenerationMatch=7$/);
  assert.doesNotMatch(runs[1].argv, /secret-token/, "the token never reaches argv");
  assert.match(runs[1].input, /header = "authorization: Bearer secret-token"/);
  assert.equal(releaseLeaseSync(pin, "7", (cmd) => (cmd === "gcloud" ? { status: 0, stdout: "t" } : { status: 0, stdout: "403", stderr: "body with secrets" })), "HTTP 403");
});

test("parseLease, resourcesGone and liveLeaseHolder treat anything unclear as held", async () => {
  assert.deepEqual(parseLease('{"runId":"gh1-1","ttlMinutes":50,"at":"x"}'), { runId: "gh1-1", ttlMinutes: 50 });
  for (const bad of ["null", "[]", '{"runId":"","ttlMinutes":5}', '{"runId":"A","ttlMinutes":5}', '{"runId":"a","ttlMinutes":0}']) assert.equal(parseLease(bad), null, bad);
  const pin = loadPin();
  const nf = (kind) => ({ status: 1, stderr: `ERROR: The resource 'projects/p/zones/z/${kind}/zan-ci-old' was not found` });
  assert.equal(resourcesGone(pin, "old", (c, a) => nf(a[1])), true);
  assert.equal(resourcesGone(pin, "old", (c, a) => (a[1] === "instances" ? nf("instances") : { status: 0, stdout: "zan-ci-old" })), false);
  assert.equal(resourcesGone(pin, "old", () => ({ status: 1, stderr: "ERROR: (gcloud) credential file not found" })), false);
  assert.equal(resourcesGone(pin, null, () => ({ status: 0, stdout: "" })), true);
  assert.equal(resourcesGone(pin, null, (c, a) => ({ status: 0, stdout: a[1] === "disks" ? "zan-ci-x" : "" })), false);
  const t0 = Date.parse("2026-12-12T10:00:00Z");
  const io = (meta, text) => ({
    token: async () => "t",
    now: () => t0,
    fetchImpl: async (url) => (url.includes("alt=media") ? { ok: true, status: 200, text: async () => text } : meta),
  });
  const metaAt = (min) => ({ ok: true, status: 200, json: async () => ({ timeCreated: new Date(t0 - min * 60_000).toISOString() }) });
  assert.equal(await liveLeaseHolder(pin, io({ ok: false, status: 404 }, null)), null);
  assert.equal(await liveLeaseHolder(pin, io(metaAt(10), '{"runId":"bake-1","ttlMinutes":160}')), "bake-1");
  assert.equal(await liveLeaseHolder(pin, io(metaAt(200), '{"runId":"bake-1","ttlMinutes":160}')), null);
  assert.equal(await liveLeaseHolder(pin, io(metaAt(10), "{")), "*");
  assert.equal(await liveLeaseHolder(pin, io({ ok: false, status: 403 }, null)), "*");
});

test("manual dispatches never skip the compile job; without GCP a due compile fails", () => {
  const wf = fs.readFileSync(path.join(rootDir, ".github/workflows/engine-compile-win.yml"), "utf8");
  const job = wf.slice(wf.indexOf("  compile:"));
  assert.doesNotMatch(job, /^\s{4}if:/m, "compile job must not be conditionally skipped");
  assert.match(job, /if \[\[ "\$\{GCP_CONFIGURED\}" != true \]\]; then args\+=\(--no-gcp\); fi/);
  const src = fs.readFileSync(path.join(scriptDir, "gcp-win-incremental.mjs"), "utf8");
  assert.match(src, /decision\.action === "compile" && args\.includes\("--no-gcp"\)\) \{\n\s+say\("\*\*failed\*\*/);
  assert.match(src, /if \(got\?\.acquired === true && got\.generation\) lease = got;/);
});

test("the bundle carries no AppleDouble ._* entries when built on macOS", () => {
  const src = fs.readFileSync(path.join(scriptDir, "gcp-win-incremental.mjs"), "utf8");
  assert.match(src, /sh\("tar", \["-czf", path\.join\(out, "bundle\.tar\.gz"\)[^\n]*COPYFILE_DISABLE: "1"/);
});

test("polling reads ride out network errors, 429 and 5xx, but not 403", async () => {
  const pin = loadPin();
  const seq = (answers) => async () => {
    const a = answers.shift();
    if (a === "net") throw new TypeError("fetch failed");
    return { ok: a === 200, status: a, text: async () => (a === 200 ? "ok" : "err") };
  };
  const quiet = { sleep: async () => {}, token: async () => "t" };
  assert.equal(await gcsReadPatiently(pin, "x", { ...quiet, fetchImpl: seq(["net", 503, 429, 200]) }), "ok");
  assert.equal(await gcsReadPatiently(pin, "x", { ...quiet, fetchImpl: seq(["net", 404]) }), null);
  await assert.rejects(gcsReadPatiently(pin, "x", { ...quiet, fetchImpl: seq([403]) }), /HTTP 403/);
  await assert.rejects(gcsReadPatiently(pin, "x", { ...quiet, attempts: 3, fetchImpl: seq(["net", "net", "net"]) }), /fetch failed/);
  const src = fs.readFileSync(path.join(scriptDir, "gcp-win-incremental.mjs"), "utf8");
});

test("a disk the lease does not know about makes a run wait for the SSD quota, then report unverified", () => {
  assert.ok(SSD_QUOTA.test("ERROR: (gcloud.compute.disks.create) Could not fetch resource:\n - Quota 'SSD_TOTAL_GB' exceeded.  Limit: 500.0 in region us-central1."));
  const src = fs.readFileSync(path.join(scriptDir, "gcp-win-incremental.mjs"), "utf8");
  assert.match(src, /if \(!SSD_QUOTA\.test\(r\.stderr\)\)/);
  assert.match(src, /quotaBusy = "the SSD quota is held by another disk"/);
  assert.match(src, /\*\*unverified\*\*: \$\{quotaBusy\}/);
});

// A driver run against a fake gcloud (each call logged with its time) and a fake GCS that records lease deletes.
async function harness({ diskSleep = 0, vmSleep = 0, env: extra = {}, args = [], postDelayMs = 0, stallBody = false, advancePostMs = 0 }) {
  const bin = fs.mkdtempSync(path.join(os.tmpdir(), "zan-fake-gcloud-"));
  const log = path.join(bin, "calls.log");
  fs.writeFileSync(
    path.join(bin, "gcloud"),
    `#!/bin/bash
echo "$(node -e 'process.stdout.write(String(Date.now()))') $*" >> "${log}"
case "$*" in
  *"sign-url"*) node -e 'console.log(JSON.stringify(process.argv.slice(1).filter((a) => a.startsWith("gs://")).map((a) => ({ resource: a, signed_url: "https://x/" + a }))))' -- "$@";;
  *"auth print-access-token"*) echo t;;
  *"disks create"*) touch "${bin}/disk"; sleep ${diskSleep}; echo "$(node -e 'process.stdout.write(String(Date.now()))') DONE disks create" >> "${log}";;
  *"instances create"*) touch "${bin}/vm"; sleep ${vmSleep};;
  *"describe"*) echo "ERROR: The resource 'projects/p/zones/z/$2/$4' was not found" >&2; exit 1;;
  *) exit 0;;
esac
`,
    { mode: 0o755 },
  );
  const http = await import("node:http");
  const gcs = [];
  let lease = null;
  const server = http.createServer((req, res) => {
    gcs.push(`${req.method} ${req.url}`);
    let body = "";
    req.on("data", (d) => (body += d));
    req.on("end", () => {
      const isLease = req.url.includes("lease.json");
      if (isLease && req.method === "POST") {
        // The object lands at once; the answer may come late.
        if (lease) {
          res.statusCode = 412;
          return res.end("{}");
        }
        lease = { body, generation: "1", timeCreated: new Date().toISOString() };
        if (stallBody) {
          // 200 and half a body, then nothing: the client must treat the outcome as unknown.
          res.writeHead(200, { "content-type": "application/json" });
          res.write('{"generat');
          return;
        }
        return setTimeout(() => {
          res.statusCode = 200;
          res.end('{"generation":"1"}');
        }, postDelayMs);
      }
      if (isLease && req.method === "DELETE") {
        lease = null;
        res.statusCode = 204;
        return res.end();
      }
      if (isLease && req.method === "GET" && lease) {
        res.statusCode = 200;
        return res.end(req.url.includes("alt=media") ? lease.body : JSON.stringify({ generation: lease.generation, timeCreated: lease.timeCreated }));
      }
      res.statusCode = req.method === "POST" ? 200 : 404;
      res.end('{"generation":"1"}');
    });
  });
  await new Promise((r) => server.listen(0, "127.0.0.1", r));
  const env = { ...process.env, PATH: `${bin}:${process.env.PATH}`, GITHUB_STEP_SUMMARY: "", ZAN_GCS_ENDPOINT: `http://127.0.0.1:${server.address().port}`, ...extra };
  const { spawn } = await import("node:child_process");
  const nodeArgs = [];
  if (advancePostMs) {
    // Charge the last input and lease responses to the CLI's clock only. Keep the real
    // loopback requests and response bodies, independent of scheduling on a busy runner.
    const clock = path.join(bin, "clock.mjs");
    fs.writeFileSync(clock, `
      let elapsed = 0;
      const now = Date.now;
      Date.now = () => now() + elapsed;
      const request = globalThis.fetch;
      globalThis.fetch = async (url, init) => {
        const response = await request(url, init);
        if (init?.method === "POST" && (url.endsWith("bundle.tar.gz") || url.endsWith("lease.json"))) elapsed += ${advancePostMs};
        return response;
      };
    `);
    nodeArgs.push("--import", clock);
  }
  const child = spawn(process.execPath, [...nodeArgs, path.join(scriptDir, "gcp-win-incremental.mjs"), "--head", loadPin().base.zanCommit, "--run-id", "h1", ...args], { env, stdio: ["ignore", "pipe", "pipe"] });
  const exited = new Promise((r) => child.once("exit", r));
  let out = "";
  let err = "";
  child.stdout.on("data", (d) => (out += d));
  child.stderr.on("data", (d) => (err += d));
  const waitFor = async (file) => {
    for (let i = 0; i < 300 && child.exitCode === null && child.signalCode === null && !fs.existsSync(path.join(bin, file)); i++) {
      await new Promise((r) => setTimeout(r, 50));
    }
  };
  return {
    child,
    waitFor,
    done: async () => {
      const code = await exited;
      await new Promise((r) => setTimeout(r, 200));
      const calls = fs.existsSync(log) ? fs.readFileSync(log, "utf8") : "";
      server.close();
      fs.rmSync(bin, { recursive: true, force: true });
      return { code, out: out + err, calls, gcs };
    },
  };
}

cliTest("late: a signal during disks create never lets the run start instances create", { skip: process.platform === "win32" }, async () => {
  const h = await harness({ diskSleep: 2 });
  await h.waitFor("disk");
  h.child.kill("SIGTERM");
  const { code, out, calls, gcs } = await h.done();
  assert.equal(code, 143, out);
  assert.doesNotMatch(calls, /instances create/, "no step starts after the signal");
  const doneAt = Number(calls.match(/(\d+) DONE disks create/)?.[1]);
  const delAt = Number(calls.match(/(\d+) compute disks delete zan-ci-h1/)?.[1]);
  assert.ok(doneAt && delAt && delAt >= doneAt, "the disk delete waits for the create in flight");
  assert.match(out, /cancelled; zan-ci-h1 deleted/);
  assert.ok(gcs.some((g) => g.startsWith("DELETE") && g.includes("lease.json")), "the lease is released once both are confirmed gone");
});

cliTest("timeout: a create that outlives the in-flight wait keeps the lease and is never reported deleted", { skip: process.platform === "win32" }, async () => {
  const h = await harness({ diskSleep: 3, env: { ZAN_INFLIGHT_WAIT_MS: "300" } });
  await h.waitFor("disk");
  h.child.kill("SIGTERM");
  const { code, out, gcs } = await h.done();
  assert.equal(code, 143, out);
  assert.match(out, /outcome is unknown/);
  assert.match(out, /keeping the build lease/);
  assert.doesNotMatch(out, /cancelled; zan-ci-h1 deleted/);
  assert.ok(!gcs.some((g) => g.startsWith("DELETE") && g.includes("lease.json")), "the lease is kept");
});

cliTest("double: SIGTERM then SIGINT share one cleanup and exit only after it finished", { skip: process.platform === "win32" }, async () => {
  const h = await harness({ diskSleep: 2 });
  await h.waitFor("disk");
  h.child.kill("SIGTERM");
  await new Promise((r) => setTimeout(r, 150));
  h.child.kill("SIGINT");
  const { code, out, calls } = await h.done();
  assert.ok(code === 143 || code === 130, `exit ${code}`);
  assert.equal(calls.match(/compute instances delete zan-ci-h1/g)?.length, 1, "one cleanup");
  assert.equal(calls.match(/compute disks delete zan-ci-h1/g)?.length, 1, "one cleanup");
  assert.match(calls, /compute disks describe zan-ci-h1/, "the exit came after the cleanup confirmed the resources gone");
  assert.doesNotMatch(calls, /instances create/);
});

test("deadline: results past it are refused, and no request starts once it has passed", () => {
  assert.equal(resultInTime(60_000, 60_000), true);
  assert.equal(resultInTime(62_000, 60_000), false);
  assert.throws(() => budgetSignal(1_000, () => 1_000), (e) => e.name === "DeadlineError");
  const sig = budgetSignal(10_500, () => 10_000);
  assert.ok(sig instanceof AbortSignal);
});

test("lease budget: checked at the top of every round, and a lease granted after it is released and creates nothing", async () => {
  const pin = loadPin();
  let clock = 1_000_000;
  const calls = [];
  const base = { ttlMinutes: 50, token: async () => "t", now: () => clock, sleep: async (ms) => (clock += ms), log: () => {}, predecessorGone: async () => true };
  const spent = await acquireLease(pin, "r1", { ...base, until: clock, fetchImpl: async (u) => (calls.push(u), { ok: true, json: async () => ({ generation: "1" }) }) });
  assert.match(spent.busy, /budget ran out/);
  assert.equal(calls.length, 0, "no request once the budget is spent");
  const late = await acquireLease(pin, "r2", {
    ...base,
    until: clock + 1_000,
    fetchImpl: async (u, init) => {
      assert.ok(init.signal instanceof AbortSignal, "every lease request is bounded");
      clock += 2_000;
      return { ok: true, status: 200, json: async () => ({ generation: "9" }) };
    },
  });
  assert.deepEqual(late, { late: true, generation: "9" });
  clock = 1_000_000;
  const aborted = await acquireLease(pin, "r3", {
    ...base,
    until: clock + 1_000,
    fetchImpl: async (u, init) => {
      if (init.method === "POST") {
        const err = new Error("timed out");
        err.name = "TimeoutError";
        throw err;
      }
      if (u.includes("alt=media")) return { ok: true, status: 200, text: async () => '{"runId":"r3","ttlMinutes":50}' };
      return { ok: true, status: 200, json: async () => ({ generation: "11", timeCreated: new Date(clock).toISOString() }) };
    },
  });
  assert.deepEqual(aborted, { late: true, generation: "11" }, "a create that landed after the abort is recognised as ours");
});

cliTest("late 200 on the CLI: zero disks, zero VMs, the lease released by its generation, exit 2", { skip: process.platform === "win32" }, async () => {
  const h = await harness({ args: ["--lease-wait-minutes", "0.06"], postDelayMs: 6000 });
  const { code, out, calls, gcs } = await h.done();
  assert.equal(code, 2, out);
  assert.doesNotMatch(calls, /disks create|instances create/);
  assert.ok(gcs.some((g) => g.startsWith("DELETE") && g.includes("lease.json") && g.includes("ifGenerationMatch=1")), gcs.join("\n"));
  assert.match(out, /\*\*unverified\*\*: no build lease within the budget \(the lease, taken only after the wait budget ran out/);
});

cliTest("a 200 whose body stalls is an unknown outcome: zero disks, zero VMs, the lease released by generation, exit 2", { skip: process.platform === "win32" }, async () => {
  const h = await harness({ args: ["--lease-wait-minutes", "0.06"], stallBody: true });
  const { code, out, calls, gcs } = await h.done();
  assert.equal(code, 2, out);
  assert.doesNotMatch(calls, /disks create|instances create/);
  assert.ok(gcs.some((g) => g.startsWith("DELETE") && g.includes("lease.json") && g.includes("ifGenerationMatch=1")), gcs.join("\n"));
});

cliTest("slow input upload counts against the run deadline but leaves the lease wait intact", { skip: process.platform === "win32" }, async () => {
  for (const deadline of ["10", "2"]) {
    const h = await harness({ args: ["--lease-wait-minutes", "1", "--deadline-minutes", deadline], advancePostMs: 120_000 });
    const { code, out, calls, gcs } = await h.done();
    assert.equal(code, 2, out);
    assert.doesNotMatch(calls, /disks create|instances create/);
    assert.equal(gcs.filter((g) => g.startsWith("POST") && !g.includes("lease.json")).length, INPUT_OBJECTS.length);
    const leaseCalls = gcs.filter((g) => g.includes("lease.json"));
    if (deadline === "2") {
      assert.deepEqual(leaseCalls, [], "the upload used the entire run deadline");
      assert.match(out, /the lease wait budget ran out/);
    } else {
      assert.deepEqual(leaseCalls.map((g) => g.split(" ")[0]), ["POST", "DELETE"]);
      assert.ok(leaseCalls[1].endsWith("lease.json?ifGenerationMatch=1"), leaseCalls[1]);
      assert.match(out, /the lease, taken only after the wait budget ran out/);
    }
  }
});

describe("CLI runs against a fake gcloud and GCS", { concurrency: true }, () => {
  // Every run fetches the pin's base commit into this checkout when a shallow clone lacks it. Fetch it once here,
  // as the first run did when they ran one after another, so concurrent fetches do not race on the shallow file.
  if (process.platform !== "win32") before(() => ensureCommit(rootDir, loadPin().base.zanCommit, { fetch: true }));
  for (const args of cliTests) test(...args);
});
