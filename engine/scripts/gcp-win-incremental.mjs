#!/usr/bin/env node
// Windows engine compile gate: compile the candidate's engine sources incrementally on a throwaway GCP VM.
//
// The VM boots from a disk derived from the read-only warm snapshot in engine/gcp/win-warm.json (a Chromium M160 tree
// last built at `base`). Only the win32-x64 engine inputs travel, as a bundle; the VM restores the warm tree, applies
// them, regenerates and checks the GN graph, runs `autoninja -k 0 chrome` (header reverse dependencies, generated
// headers, the raw-ptr plugin and the link run as in a release build) and verifies the binaries.
//
// Nothing is written back and the VM holds no credential: it runs without a service account and reaches GCS only
// through V4 signed URLs for this run's objects (GET for its inputs, PUT for fresh output names it never overwrites).
// The disk and the VM carry the run's labels; they are deleted in `finally`, on SIGTERM/SIGINT, by the workflow's
// always() cleanup step, by GCE after maxRunMinutes (the VM), and by `--sweep` for anything older (cron).
//
//   node engine/scripts/gcp-win-incremental.mjs [--head REV] [--since REV] [--case ID] [--run-id ID] [--plan]
//   node engine/scripts/gcp-win-incremental.mjs --cleanup --run-id ID
//   node engine/scripts/gcp-win-incremental.mjs --sweep [--older-than-minutes N]
//   ZAN_GCP_CI_SA=<ci account> node engine/scripts/gcp-win-incremental.mjs --bake --snapshot-name NAME [--head REV]
//                                                                          [--bake-minutes N]
//
// --bake (project owner, locally, never in CI: it creates a snapshot, which the CI account cannot) runs the same
// build without the CI deadline (the VM's own max run duration becomes --bake-minutes, default 150). Only when it is
// green, the run's create-only check holds and the VM has shut down, it snapshots the disk as the new warm tree and
// writes engine/gcp/win-warm.json (snapshot, base = the build record of --head) for a pull request; the VM and disk
// are deleted either way, and the old snapshot is left alone.
//
// --since: the PR, merge group or push base; when nothing in the bundle changed since it (and the candidate still
// fits the snapshot), there is nothing for this gate. --plan prints what would run without touching GCP. --case applies one of engine/gcp/cases.json and
// succeeds only if the gate turns red as the case expects.
// Exit: 0 green, nothing to compile, or the case blocked as expected; 1 red, or the case not blocked; 2 unverified
// (infrastructure, no or mismatched result, cleanup failure, or a candidate that needs a new snapshot).
import { execFileSync, spawn, spawnSync } from "node:child_process";
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { describeBuild, engineDrift, engineInputs, ensureCommit } from "./engine-build-id.mjs";

const WIN_INPUTS = engineInputs("win32-x64");
// What the VM needs to apply the patches whichever carrier engine/patches/manifest.json names (git-apply with the
// standard .patch files; node-entry at older candidates): the bundle carries these too, when they exist there.
export const CARRIER_FILES = ["engine/patches", "engine/scripts/patch-manifest.mjs", "engine/scripts/verify-child-probe-binding.mjs"];
const BUNDLE_PATHS = [...new Set([...WIN_INPUTS, ...CARRIER_FILES])];
const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const repo = path.resolve(scriptDir, "..", "..");

export const PHASES = ["params", "restore", "bundle", "apply", "args", "gn_gen", "gn_check", "compile", "verify"];
export const INPUT_OBJECTS = ["gcp-win-incremental.ps1", "params.json", "bundle.tar.gz"];
export const OUTPUT_OBJECTS = [
  ...PHASES.map((p, i) => `status-${String(i + 1).padStart(2, "0")}-${p}.json`),
  "build.log",
  "RESULT.json",
];
const OWNED_OVERLAY_DIRS = ["chrome/browser/ui/zan/", "chrome/app/theme/zan/"];

export function loadPin(file = path.join(repo, "engine/gcp/win-warm.json")) {
  return JSON.parse(fs.readFileSync(file, "utf8"));
}

export function loadCase(id, file = path.join(repo, "engine/gcp/cases.json")) {
  const found = JSON.parse(fs.readFileSync(file, "utf8")).cases.find((c) => c.id === id);
  if (!found) throw new Error(`unknown case ${id}`);
  return found;
}

// Why a candidate cannot be judged on this snapshot, or null when it can.
export function snapshotMismatch(pin, head) {
  if (head.chromiumCommit !== pin.base.chromiumCommit) {
    return `Chromium ${head.chromiumCommit} differs from the snapshot's ${pin.base.chromiumCommit}: bake a new snapshot`;
  }
  if (head.gnArgsSha256 !== pin.base.gnArgsSha256) {
    return `args.gn ${head.gnArgsSha256.slice(0, 12)} differs from the snapshot's ${pin.base.gnArgsSha256.slice(0, 12)}: a new GN profile rebuilds every object; bake a new snapshot`;
  }
  return null;
}

function sh(cmd, args, opts = {}) {
  return execFileSync(cmd, args, { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"], maxBuffer: 256 << 20, ...opts });
}

function existingInputs(repoDir, head) {
  return BUNDLE_PATHS.filter((p) => spawnSync("git", ["-C", repoDir, "rev-parse", "--verify", "--quiet", `${head}:${p}`]).status === 0);
}

// Writes the candidate's win32-x64 engine inputs at `head` into `stage`, then applies the case's edits.
export function stageInputs(repoDir, head, stage, testCase = null) {
  fs.mkdirSync(stage, { recursive: true });
  const tar = sh("git", ["-C", repoDir, "archive", "--format=tar", head, "--", ...existingInputs(repoDir, head)], {
    encoding: "buffer",
  });
  sh("tar", ["-xf", "-", "-C", stage], { input: tar, stdio: ["pipe", "pipe", "pipe"] });
  for (const step of testCase?.apply ?? []) {
    if (step.revert) {
      const diff = sh("git", ["-C", repoDir, "show", "--format=", "--binary", step.revert, "--", ...WIN_INPUTS]);
      if (!diff.trim()) throw new Error(`case revert ${step.revert} touches no engine input`);
      const r = spawnSync("git", ["apply", "-R", "--whitespace=nowarn", "-"], { cwd: stage, input: diff, encoding: "utf8" });
      if (r.status !== 0) throw new Error(`case revert ${step.revert} does not apply on ${head}: ${r.stderr.trim()}`);
    } else if (step.edit) {
      const file = path.join(stage, step.edit);
      fs.writeFileSync(file, `${step.prepend ?? ""}${fs.readFileSync(file, "utf8")}${step.append ?? ""}`);
    } else if (step.drop) {
      fs.rmSync(path.join(stage, step.drop));
    } else {
      throw new Error(`unknown case step ${JSON.stringify(step)}`);
    }
  }
}

// Chromium paths outside the Zan-owned dirs that an overlay wrote on the snapshot (its base commit) or may write now
// (the candidate's patch manifest): the VM restores each tracked one and deletes each untracked one before applying,
// so a file the candidate dropped cannot linger on the warm disk.
export function restorePaths(repoDir, baseCommit, head) {
  const out = new Set();
  const listed = sh("git", ["-C", repoDir, "ls-tree", "-r", "--name-only", baseCommit, "engine/overlay"]).split("\n");
  for (const p of listed) {
    const rel = p.replace(/^engine\/overlay\//, "");
    if (rel && !OWNED_OVERLAY_DIRS.some((d) => rel.startsWith(d))) out.add(rel);
  }
  const manifest = spawnSync("git", ["-C", repoDir, "show", `${head}:engine/patches/manifest.json`], { encoding: "utf8" });
  if (manifest.status === 0) {
    const overlay = JSON.parse(manifest.stdout).overlay ?? {};
    for (const p of [...(overlay.upstreamDirAdditions ?? []), ...(overlay.upstreamOverwrites ?? [])]) out.add(p);
  }
  return [...out].sort();
}

// Files of the bundle (win32-x64 engine inputs and the patch carrier) changed between `since` and `head`.
export function bundleChanges(repoDir, since, head) {
  return sh("git", ["-C", repoDir, "diff", "--no-renames", "--name-only", since, head, "--", ...BUNDLE_PATHS]).split("\n").filter(Boolean);
}

// What a run does before any GCP call. The snapshot check comes first, so a candidate that only moves the Chromium
// pin or the GN args is unverified, never skipped; then a PR, group or push that changes nothing in the bundle skips.
export function decide({ mismatch, changedSince, hasCase }) {
  if (mismatch) return { action: "unverified", why: mismatch };
  if (!hasCase && Array.isArray(changedSince) && changedSince.length === 0) return { action: "skip", why: "no bundled engine input changed" };
  return { action: "compile", why: "" };
}

export function resourceName(runId) {
  return `zan-ci-${runId}`;
}

export function gcloudPlan(pin, runId) {
  const name = resourceName(runId);
  const run = `${pin.gcsPrefix}/${runId}`;
  const labels = `zan-ci=true,zan-ci-run=${runId}`;
  const scope = [`--project=${pin.project}`, `--zone=${pin.zone}`];
  return {
    name,
    run,
    disk: ["compute", "disks", "create", name, ...scope, `--source-snapshot=${pin.snapshot}`, `--type=${pin.diskType}`, `--labels=${labels}`],
    vm: [
      "compute", "instances", "create", name, ...scope,
      `--machine-type=${pin.machineType}`,
      `--disk=name=${name},boot=yes,auto-delete=yes`,
      "--no-service-account",
      "--no-scopes",
      `--labels=${labels}`,
      `--max-run-duration=${pin.maxRunMinutes}m`,
      "--instance-termination-action=DELETE",
      "--metadata-from-file=windows-startup-script-ps1=<out>/startup.ps1,zan-ci-urls=<out>/urls.json",
    ],
    deleteVm: ["compute", "instances", "delete", name, ...scope, "--delete-disks=all", "--quiet"],
    deleteDisk: ["compute", "disks", "delete", name, ...scope, "--quiet"],
  };
}

export function startupScript() {
  return [
    "$ErrorActionPreference = 'Stop'",
    "[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12",
    "New-Item -ItemType Directory -Force -Path 'C:\\b\\ci' | Out-Null",
    "$md = 'http://metadata.google.internal/computeMetadata/v1/instance/attributes/zan-ci-urls'",
    "Invoke-WebRequest -UseBasicParsing -Headers @{ 'Metadata-Flavor' = 'Google' } -Uri $md -OutFile 'C:\\b\\ci\\urls.json'",
    "$urls = Get-Content -Raw 'C:\\b\\ci\\urls.json' | ConvertFrom-Json",
    "Invoke-WebRequest -UseBasicParsing -Uri $urls.get.'gcp-win-incremental.ps1' -OutFile 'C:\\b\\ci\\gcp-win-incremental.ps1'",
    "& powershell.exe -NoProfile -ExecutionPolicy Bypass -File 'C:\\b\\ci\\gcp-win-incremental.ps1' -Urls 'C:\\b\\ci\\urls.json'",
    "",
  ].join("\r\n");
}

// The verdict on a RESULT.json, typed strictly: only `ok === true` with `infra === false`, the last phase and this
// run's identity (run id, candidate commit, bundle digest) is green; `infra` other than false is unverified first.
export function judgeResult(result, expected) {
  if (!result || typeof result !== "object") return { verdict: "unverified", why: "no RESULT.json" };
  for (const k of ["runId", "headSha", "inputDigest"]) {
    if (result[k] !== expected[k]) return { verdict: "unverified", why: `RESULT.json ${k} is ${JSON.stringify(result[k])}, expected ${expected[k]}` };
  }
  if (result.infra !== false) return { verdict: "unverified", why: `infrastructure failure in ${result.phase}: ${result.error}` };
  if (result.ok === true && result.phase === PHASES.at(-1)) return { verdict: "green", why: "compiled, linked and verified the binaries" };
  if (result.ok === false && PHASES.includes(result.phase)) return { verdict: "red", why: `red in ${result.phase}: ${result.error}` };
  return { verdict: "unverified", why: `malformed RESULT.json (ok ${JSON.stringify(result.ok)}, phase ${JSON.stringify(result.phase)})` };
}

// Whether an acceptance case was blocked: the run must be red (not unverified) where and how the case expects.
export function judgeCase(testCase, result, log, expected) {
  const v = judgeResult(result, expected);
  if (v.verdict === "green") return { blocked: false, why: "the gate came back green: a false green" };
  if (v.verdict !== "red") return { blocked: false, why: `unverified: ${v.why}` };
  for (const e of testCase.expect) {
    if (result.phase !== e.phase) return { blocked: false, why: `red in ${result.phase}, expected ${e.phase}` };
    if (!new RegExp(e.pattern).test(log)) return { blocked: false, why: `no log line matches ${e.pattern}` };
  }
  return { blocked: true, why: `red in ${result.phase} as expected` };
}

// Gone means deleted now, or GCE says this very resource does not exist; any other error (credentials, permission,
// quota, a typo) is a failure.
export const SSD_QUOTA = /Quota 'SSD_TOTAL_GB' exceeded/;

export function resourceNotFound(name) {
  return new RegExp(`The resource '[^']*/(?:instances|disks)/${name}' was not found`);
}
const gone = (r, name) => r.status === 0 || resourceNotFound(name).test(r.stderr ?? "");

// Deletes this run's VM and disk; returns the failures (empty when both are gone).
export function cleanupRun(pin, runId, gcloud = (a) => spawnSync("gcloud", a, { encoding: "utf8" })) {
  const plan = gcloudPlan(pin, runId);
  const failures = [];
  for (const step of [plan.deleteVm, plan.deleteDisk]) {
    const r = gcloud(step);
    if (!gone(r, plan.name)) failures.push(`${step.slice(0, 3).join(" ")} ${plan.name}: ${(r.stderr ?? "").trim()}`);
  }
  return failures;
}

// Whether GCE confirms that a run's VM and disk do not exist (null runId: that no zan-ci resource exists at all). Any
// answer other than a clear "not found" or an empty list counts as "still there".
export function resourcesGone(pin, runId, run = spawnSync) {
  const scope = [`--project=${pin.project}`];
  if (runId === null) {
    for (const kind of ["instances", "disks"]) {
      const r = run("gcloud", ["compute", kind, "list", ...scope, "--filter=labels.zan-ci=true", "--format=value(name)"], { encoding: "utf8" });
      if (r.status !== 0 || r.stdout.trim()) return false;
    }
    return true;
  }
  const name = resourceName(runId);
  for (const kind of ["instances", "disks"]) {
    const r = run("gcloud", ["compute", kind, "describe", name, ...scope, `--zone=${pin.zone}`, "--format=value(name)"], { encoding: "utf8" });
    if (!(r.status !== 0 && resourceNotFound(name).test(r.stderr ?? ""))) return false;
  }
  return true;
}

// The run id a live (unexpired) lease protects: null when there is no lease or it has expired (its resources are then
// orphans), "*" when it cannot be read or is malformed (protect everything).
export async function liveLeaseHolder(pin, { fetchImpl = fetch, token = gcsToken, now = Date.now } = {}) {
  try {
    const { bucket, name } = gcsObject(pin, LEASE);
    const meta = await fetchImpl(`${GCS}/storage/v1/b/${bucket}/o/${encodeURIComponent(name)}`, { headers: { authorization: `Bearer ${await token()}` }, signal: AbortSignal.timeout(FETCH_TIMEOUT_MS) });
    if (meta.status === 404) return null;
    if (!meta.ok) return "*";
    const created = Date.parse((await meta.json())?.timeCreated);
    const holder = parseLease(await gcsRead(pin, LEASE, { fetchImpl, token }));
    if (!holder || !Number.isFinite(created)) return "*";
    return now() > created + holder.ttlMinutes * 60_000 ? null : holder.runId;
  } catch {
    return "*";
  }
}

async function sweep(pin, olderThanMinutes) {
  const cutoff = new Date(Date.now() - olderThanMinutes * 60_000).toISOString();
  const failures = [];
  // A live lease's holder may be a long bake: never sweep its resources; an unreadable or malformed lease protects all.
  const protect = await liveLeaseHolder(pin);
  if (protect === "*") return ["the build lease is unreadable or malformed; nothing swept"];
  for (const kind of ["instances", "disks"]) {
    const list = spawnSync("gcloud", ["compute", kind, "list", `--project=${pin.project}`, `--filter=labels.zan-ci=true AND creationTimestamp<'${cutoff}'`, "--format=value(name,zone.basename())"], { encoding: "utf8" });
    if (list.status !== 0) {
      failures.push(`list ${kind}: ${list.stderr.trim()}`);
      continue;
    }
    for (const line of list.stdout.split("\n").filter(Boolean)) {
      const [name, zone] = line.split(/\s+/);
      if (protect && name === resourceName(protect)) {
        console.log(`kept ${kind} ${name}: it belongs to the live lease holder`);
        continue;
      }
      const r = spawnSync("gcloud", ["compute", kind, "delete", name, `--project=${pin.project}`, `--zone=${zone}`, "--quiet", ...(kind === "instances" ? ["--delete-disks=all"] : [])], { encoding: "utf8" });
      console.log(`${gone(r, name) ? "deleted" : "FAILED to delete"} ${kind} ${name} (${zone})`);
      if (!gone(r, name)) failures.push(`${kind} ${name}: ${r.stderr.trim()}`);
    }
  }
  return failures;
}

// GCS through its JSON API with the CI account's token: an upload needs storage.objects.create only (and
// ifGenerationMatch=0 makes it create-only), a read storage.objects.get only. `gcloud storage cp/cat` also list the
// bucket, which the CI account may not.
export function gcsObject(pin, rel) {
  const m = pin.gcsPrefix.match(/^gs:\/\/([^/]+)\/(.+)$/);
  if (!m) throw new Error(`bad gcsPrefix ${pin.gcsPrefix}`);
  return { bucket: m[1], name: `${m[2]}/${rel}` };
}

const GCS = process.env.ZAN_GCS_ENDPOINT || "https://storage.googleapis.com";
const FETCH_TIMEOUT_MS = 30_000;

async function gcsToken() {
  const r = spawnSync("gcloud", ["auth", "print-access-token"], { encoding: "utf8" });
  if (r.status !== 0) throw new Error(`gcloud auth print-access-token: ${r.stderr.trim()}`);
  return r.stdout.trim();
}

export async function gcsUpload(pin, rel, file, { fetchImpl = fetch, token = gcsToken } = {}) {
  const { bucket, name } = gcsObject(pin, rel);
  const url = `${GCS}/upload/storage/v1/b/${bucket}/o?uploadType=media&ifGenerationMatch=0&name=${encodeURIComponent(name)}`;
  const res = await fetchImpl(url, { method: "POST", headers: { authorization: `Bearer ${await token()}`, "content-type": "application/octet-stream" }, body: fs.readFileSync(file), signal: AbortSignal.timeout(FETCH_TIMEOUT_MS) });
  if (!res.ok) throw new Error(`upload gs://${bucket}/${name}: HTTP ${res.status}`);
}

// One build at a time across the repository (the project's SSD quota holds one warm disk): a run holds the lease
// object ci/lease.json from before it creates its disk until its VM and disk are gone. The lease is taken with a
// create-only write (ifGenerationMatch=0), so two runs cannot both hold it; a lease past its own ttl (a run that died
// without releasing) is deleted by generation and taken over; a run that cannot get it in time is unverified.
export const LEASE = "lease.json";

// The lease holder as written, or null when the content is not a well-formed lease (empty, corrupt, a missing run id,
// a ttl that is not a positive number of minutes). A malformed lease still blocks: it expires after MAX_LEASE_MINUTES.
export const MAX_LEASE_MINUTES = 300;
export function parseLease(text) {
  let v;
  try {
    v = JSON.parse(text ?? "");
  } catch {
    return null;
  }
  if (!v || typeof v !== "object" || typeof v.runId !== "string" || !/^[a-z0-9-]{1,40}$/.test(v.runId)) return null;
  if (typeof v.ttlMinutes !== "number" || !Number.isFinite(v.ttlMinutes) || v.ttlMinutes <= 0 || v.ttlMinutes > MAX_LEASE_MINUTES) return null;
  return { runId: v.runId, ttlMinutes: v.ttlMinutes };
}

// Only `{ acquired: true, generation }` lets a run create a disk; anything else is `{ busy }`. An expired lease is taken
// over only after predecessorGone(runId) confirms its VM and disk no longer exist (for a malformed lease, that no
// zan-ci resource exists at all); otherwise the run stays blocked.
export async function acquireLease(pin, runId, { ttlMinutes, until, fetchImpl = fetch, token = gcsToken, now = Date.now, sleep = (ms) => new Promise((r) => setTimeout(r, ms)), log = console.log, predecessorGone }) {
  const { bucket, name } = gcsObject(pin, LEASE);
  const enc = encodeURIComponent(name);
  const auth = async () => ({ authorization: `Bearer ${await token()}` });
  let lastWho = null;
  try {
    for (;;) {
      if (now() >= until) return { busy: lastWho ?? "the lease wait budget ran out" };
      const body = JSON.stringify({ runId, ttlMinutes, at: new Date(now()).toISOString() });
      let put;
      let createdGeneration = null;
      try {
        put = await fetchImpl(`${GCS}/upload/storage/v1/b/${bucket}/o?uploadType=media&ifGenerationMatch=0&name=${enc}`, { method: "POST", headers: { ...(await auth()), "content-type": "application/json" }, body, signal: budgetSignal(until, now) });
        // The answer's body is part of the same uncertain step: a 200 whose body stalls or breaks leaves the outcome
        // unknown just like a request that never answered.
        if (put.ok) createdGeneration = (await put.json())?.generation ?? null;
      } catch (err) {
        if (!["TimeoutError", "AbortError", "SyntaxError", "TypeError"].includes(err.name)) throw err;
        // The create may have landed after we stopped waiting: if the lease is ours, hand back its generation so the
        // caller releases it and creates nothing.
        const probe = { headers: await auth(), signal: AbortSignal.timeout(10_000) };
        const meta = await fetchImpl(`${GCS}/storage/v1/b/${bucket}/o/${enc}`, probe).catch(() => null);
        const generation = meta?.ok ? (await meta.json())?.generation : null;
        const holder = generation ? parseLease(await gcsRead(pin, LEASE, { fetchImpl, token, until: now() + 10_000, now }).catch(() => null)) : null;
        if (generation && holder?.runId === runId) return { late: true, generation: String(generation) };
        return { busy: lastWho ?? "the lease wait budget ran out" };
      }
      if (put.ok) {
        const generation = createdGeneration;
        if (!generation) throw new Error("lease created without a generation");
        // Taken, but after the budget: the caller releases it by generation and creates nothing.
        if (now() > until) return { late: true, generation: String(generation) };
        return { acquired: true, generation: String(generation) };
      }
      if (put.status !== 412) throw new Error(`lease: HTTP ${put.status}`);
      const meta = await fetchImpl(`${GCS}/storage/v1/b/${bucket}/o/${enc}`, { headers: await auth(), signal: budgetSignal(until, now) });
      if (meta.status === 404) continue;
      if (!meta.ok) throw new Error(`lease metadata: HTTP ${meta.status}`);
      const { generation, timeCreated } = (await meta.json()) ?? {};
      const holder = parseLease(await gcsRead(pin, LEASE, { fetchImpl, token, until, now }));
      const who = holder?.runId ?? "a malformed lease";
      lastWho = who;
      const created = Date.parse(timeCreated);
      const expires = Number.isFinite(created) ? created + (holder?.ttlMinutes ?? MAX_LEASE_MINUTES) * 60_000 : Infinity;
      if (generation && now() > expires) {
        if (!(await predecessorGone(holder?.runId ?? null))) {
          return { busy: `${who} (expired, but its VM or disk still exists)` };
        }
        log(`lease held by ${who} expired at ${new Date(expires).toISOString()} and its resources are gone; taking it over`);
        const del = await fetchImpl(`${GCS}/storage/v1/b/${bucket}/o/${enc}?ifGenerationMatch=${generation}`, { method: "DELETE", headers: await auth(), signal: budgetSignal(until, now) });
        if (!del.ok && del.status !== 404 && del.status !== 412) throw new Error(`lease takeover: HTTP ${del.status}`);
        continue;
      }
      if (now() >= until) return { busy: who };
      log(`waiting for the build lease held by ${who}`);
      await sleep(Math.max(0, Math.min(20_000, until - now())));
    }
  } catch (err) {
    if (err.name === "DeadlineError" || err.name === "TimeoutError") return { busy: lastWho ?? "the lease wait budget ran out" };
    throw err;
  }
}

// Synchronous, so a signal handler can release it too; only our own generation is deleted.
export function releaseLeaseSync(pin, generation, run = spawnSync) {
  const { bucket, name } = gcsObject(pin, LEASE);
  const tok = run("gcloud", ["auth", "print-access-token"], { encoding: "utf8" });
  if (tok.status !== 0) return `token: ${tok.stderr?.trim()}`;
  // The token goes through curl's config on stdin, never argv.
  const r = run("curl", ["-sS", "-K", "-", "-o", "/dev/null", "-w", "%{http_code}", "-X", "DELETE", `${GCS}/storage/v1/b/${bucket}/o/${encodeURIComponent(name)}?ifGenerationMatch=${generation}`], {
    encoding: "utf8",
    input: `header = "authorization: Bearer ${tok.stdout.trim()}"\n`,
  });
  const code = (r.stdout ?? "").trim();
  return ["204", "200", "404", "412"].includes(code) ? null : `HTTP ${code || "?"}`;
}

// gcsRead that rides out transient failures (network errors, 408, 429, 5xx) with a bounded backoff; 403, 404 and
// other answers are returned or thrown at once.
export function isTransient(err) {
  if (err.name === "DeadlineError") return false;
  return !/HTTP \d+/.test(err.message) || /HTTP (408|429|5\d\d)\b/.test(err.message);
}

export async function gcsReadPatiently(pin, rel, { attempts = 6, until = Infinity, now = Date.now, sleep = (ms) => new Promise((r) => setTimeout(r, ms)), ...io } = {}) {
  for (let i = 1; ; i++) {
    try {
      return await gcsRead(pin, rel, { ...io, until, now });
    } catch (err) {
      const wait = Math.min(30_000, 2_000 * 2 ** i);
      if (!isTransient(err) || i >= attempts || now() + wait >= until) throw err;
      console.log(`transient GCS read failure (${err.message.match(/HTTP \d+/)?.[0] ?? err.name}); retry ${i}/${attempts - 1}`);
      await sleep(wait);
    }
  }
}

// The object's text, or null when it does not exist yet; any other failure throws.
// A fetch timeout no longer than what is left of `until`; past it, a DeadlineError (never retried).
export function budgetSignal(until = Infinity, now = Date.now) {
  const left = until - now();
  if (left <= 0) {
    const err = new Error("deadline passed");
    err.name = "DeadlineError";
    throw err;
  }
  return AbortSignal.timeout(Math.max(1, Math.min(FETCH_TIMEOUT_MS, left)));
}

export async function gcsRead(pin, rel, { fetchImpl = fetch, token = gcsToken, until = Infinity, now = Date.now } = {}) {
  const { bucket, name } = gcsObject(pin, rel);
  const signal = budgetSignal(until, now);
  const res = await fetchImpl(`${GCS}/storage/v1/b/${bucket}/o/${encodeURIComponent(name)}?alt=media`, { headers: { authorization: `Bearer ${await token()}` }, signal });
  if (res.status === 404) return null;
  if (!res.ok) throw new Error(`read gs://${bucket}/${name}: HTTP ${res.status}`);
  return res.text();
}

// Why a bake request is refused, or null. A bake creates a snapshot: the owner runs it locally, never CI.
export function bakeRefusal({ bake, ci, testCase, snapshotName }) {
  if (!bake) return null;
  if (ci) return "--bake creates a snapshot and runs only locally with the project owner's credentials, never in CI";
  if (testCase) return "--bake builds the candidate as is; it takes no --case";
  if (!/^zan-win-m\d+(?:-[a-z0-9]+)+$/.test(snapshotName) || snapshotName.length > 63) return "--bake needs --snapshot-name zan-win-m<milestone>-<suffix> (lowercase, no trailing hyphen, at most 63 characters)";
  return null;
}

// After a green bake run: wait until the VM has shut itself down (a consistent disk), snapshot the disk, and point
// win-warm.json at it. Returns the new pin, or null with the reason printed.
async function bakeSnapshot(pin, plan, snapshotName, headBuild, gcloud, gcloudAsync) {
  const scope = [`--project=${pin.project}`, `--zone=${pin.zone}`];
  for (let i = 0; i < 40; i++) {
    const r = await gcloudAsync(["compute", "instances", "describe", plan.name, ...scope, "--format=value(status)"], { quiet: true });
    if (r.status === 0 && r.stdout.trim() === "TERMINATED") {
      await gcloud(["compute", "snapshots", "create", snapshotName, `--project=${pin.project}`, `--source-disk=${plan.name}`, `--source-disk-zone=${pin.zone}`, `--labels=zan-warm=true,zan-base=${headBuild.zanCommit.slice(0, 12)}`]);
      const next = { ...pin, snapshot: snapshotName, base: headBuild };
      fs.writeFileSync(path.join(repo, "engine/gcp/win-warm.json"), `${JSON.stringify(next, null, 2)}\n`);
      return next;
    }
    await new Promise((res) => setTimeout(res, 15_000));
  }
  console.log(`::error::${plan.name} did not shut down within 10 minutes; no snapshot`);
  return null;
}

// A result is accepted only while the run's deadline has not passed.
export function resultInTime(now, deadline) {
  return now <= deadline;
}

// Every run proves its outputs are create-only: a second write to RESULT.json through its own signed URL must get
// 412. Returns true, or what happened instead.
export async function overwriteRefused(url, fetchImpl = fetch, until = Infinity) {
  try {
    const res = await fetchImpl(url, { method: "PUT", headers: { "content-type": "application/octet-stream", "x-goog-if-generation-match": "0" }, body: "{}", signal: budgetSignal(until) });
    return res.status === 412 ? true : `HTTP ${res.status}`;
  } catch (err) {
    return err.message;
  }
}

function signUrls(pin, run, names, verb, minutes) {
  const args = ["storage", "sign-url", ...names.map((n) => `${run}/${verb === "GET" ? "in" : "out"}/${n}`), `--http-verb=${verb}`, `--duration=${minutes}m`, "--format=json"];
  if (process.env.ZAN_GCP_CI_SA) args.push(`--impersonate-service-account=${process.env.ZAN_GCP_CI_SA}`);
  // An explicit region spares the bucket metadata lookup (storage.buckets.get, which the CI account lacks); PUTs are
  // signed with if-generation-match 0, so GCS refuses a second write to the same name (412).
  args.push(`--region=${pin.gcsRegion}`);
  if (verb === "PUT") args.push("--headers=content-type=application/octet-stream,x-goog-if-generation-match=0");
  const rows = JSON.parse(sh("gcloud", args));
  const byName = {};
  for (const row of rows) byName[row.resource.split("/").at(-1)] = row.signed_url;
  for (const n of names) if (!byName[n]) throw new Error(`gcloud storage sign-url returned no URL for ${n}`);
  return byName;
}

async function main() {
  const args = process.argv.slice(2);
  const flag = (n, d) => (args.indexOf(n) >= 0 ? args[args.indexOf(n) + 1] : d);
  const pin = loadPin();
  if (args.includes("--sweep")) {
    const failures = await sweep(pin, Number(flag("--older-than-minutes", "120")));
    for (const f of failures) console.log(`::error::${f}`);
    process.exit(failures.length ? 2 : 0);
  }
  const runId = flag("--run-id", `${Date.now().toString(36)}-${crypto.randomBytes(3).toString("hex")}`).toLowerCase();
  if (!/^[a-z0-9-]{1,40}$/.test(runId)) throw new Error(`bad --run-id ${runId}`);
  if (args.includes("--cleanup")) {
    const failures = cleanupRun(pin, runId);
    for (const f of failures) console.log(`::error::could not delete: ${f}`);
    console.log(failures.length ? `cleanup of ${resourceName(runId)} FAILED` : `${resourceName(runId)}: no VM or disk left`);
    process.exit(failures.length ? 2 : 0);
  }

  const head = flag("--head", "HEAD");
  const bake = args.includes("--bake");
  const since = bake ? "" : flag("--since", "");
  const testCase = flag("--case") ? loadCase(flag("--case")) : null;
  const snapshotName = flag("--snapshot-name", "");
  const bakeProblem = bakeRefusal({ bake, ci: Boolean(process.env.GITHUB_ACTIONS), testCase, snapshotName });
  if (bakeProblem) {
    console.error(bakeProblem);
    process.exit(2);
  }
  const runPin = bake ? { ...pin, maxRunMinutes: Number(flag("--bake-minutes", "150")) } : pin;
  const leaseWaitMinutes = Number(flag("--lease-wait-minutes", bake ? "60" : "4"));
  const deadlineMinutes = bake ? runPin.maxRunMinutes : Math.min(Number(flag("--deadline-minutes", "20")), pin.maxRunMinutes);
  const summary = [];
  const say = (line) => {
    console.log(line);
    summary.push(line);
  };
  const finish = (code) => {
    if (process.env.GITHUB_STEP_SUMMARY) {
      fs.appendFileSync(process.env.GITHUB_STEP_SUMMARY, `### Engine compile (win32-x64)\n\n${summary.join("\n\n")}\n\n`);
    }
    process.exit(code);
  };

  ensureCommit(repo, pin.base.zanCommit, { fetch: true });
  const headBuild = describeBuild(repo, head, "win32-x64");
  let changedSince = null;
  if (since && !/^0+$/.test(since)) {
    ensureCommit(repo, since, { fetch: true });
    changedSince = bundleChanges(repo, since, head);
  }
  const decision = decide({ mismatch: snapshotMismatch(pin, headBuild), changedSince, hasCase: Boolean(testCase) });
  if (decision.action === "compile" && args.includes("--no-gcp")) {
    say("**failed**: this change needs a Windows engine compile, but the GCP credentials (ZAN_GCP_WIF_PROVIDER, ZAN_GCP_CI_SA) are not configured.");
    finish(1);
  }
  if (decision.action !== "compile") {
    say(decision.action === "skip" ? `No bundled engine input changed since \`${since.slice(0, 12)}\`: nothing for this gate.` : `**unverified**: ${decision.why}.`);
    finish(decision.action === "skip" ? 0 : 2);
  }
  const changed = engineDrift(repo, pin.base.zanCommit, head, "win32-x64");
  say(`${changed.length} engine input file(s) differ from the snapshot baseline \`${pin.base.zanCommit.slice(0, 12)}\`${testCase ? `; acceptance case \`${testCase.id}\` applied on top` : ""}.`);

  const work = fs.mkdtempSync(path.join(os.tmpdir(), "zan-gcp-win-"));
  const out = path.join(work, "out");
  fs.mkdirSync(out);
  stageInputs(repo, head, path.join(work, "stage"), testCase);
  // macOS tar would add AppleDouble ._* entries, which the patch manifest check rejects as undeclared files.
  sh("tar", ["-czf", path.join(out, "bundle.tar.gz"), "-C", path.join(work, "stage"), "."], { env: { ...process.env, COPYFILE_DISABLE: "1" } });
  const inputDigest = crypto.createHash("sha256").update(fs.readFileSync(path.join(out, "bundle.tar.gz"))).digest("hex");
  fs.copyFileSync(path.join(scriptDir, "gcp-win-incremental.ps1"), path.join(out, "gcp-win-incremental.ps1"));
  const expected = { runId, headSha: headBuild.zanCommit, inputDigest };
  const params = {
    ...expected,
    chromiumCommit: pin.base.chromiumCommit,
    gnArgsSha256: pin.base.gnArgsSha256,
    restorePaths: restorePaths(repo, pin.base.zanCommit, head),
    phases: PHASES,
    case: testCase?.id ?? "",
  };
  fs.writeFileSync(path.join(out, "params.json"), `${JSON.stringify(params, null, 2)}\n`);
  fs.writeFileSync(path.join(out, "startup.ps1"), startupScript());
  const plan = gcloudPlan(runPin, runId);
  plan.vm = plan.vm.map((a) => a.replaceAll("<out>", out));
  if (args.includes("--plan")) {
    console.log(JSON.stringify({ runId, changed, params, plan }, null, 2));
    process.exit(0);
  }

  let lease = null;
  let leasePending = null;
  let inflight = null;
  let cancelled = false;
  let cleanupPromise = null;
  const inflightWaitMs = Number(process.env.ZAN_INFLIGHT_WAIT_MS || 120_000);
  // Deletes our VM and disk, then releases the lease only when GCE confirms both are gone. One cleanup per run: every
  // signal and the `finally` await the same promise. A create still in flight is waited for first; if it does not
  // settle in time its outcome is unknown, so the run reports a failure and keeps the lease.
  const cleanup = () =>
    (cleanupPromise ??= (async () => {
      let unknown = false;
      // A signal while the lease is being taken: learn whether it was, so it is released (or kept) like any other.
      if (leasePending) {
        const got = await Promise.race([leasePending.catch(() => null), new Promise((r) => setTimeout(() => r(undefined), inflightWaitMs))]);
        if (got === undefined) unknown = true;
        else if (got?.acquired === true && got.generation) lease = got;
      }
      if (inflight) {
        const settled = await Promise.race([inflight.then(() => true, () => true), new Promise((r) => setTimeout(() => r(false), inflightWaitMs))]);
        unknown = !settled;
      }
      const failures = cleanupRun(pin, runId);
      if (unknown) failures.push(`a lease or create step for ${plan.name} was still in flight after ${inflightWaitMs / 1000}s; its outcome is unknown`);
      else if (!failures.length && !resourcesGone(pin, runId)) failures.push(`${plan.name} still exists after delete`);
      if (lease?.generation && !failures.length) {
        const err = releaseLeaseSync(pin, lease.generation);
        if (err) console.log(`::warning::could not release the build lease (it expires by itself): ${err}`);
      } else if (lease?.generation) {
        console.log("::warning::keeping the build lease: this run's resources are not confirmed gone");
      }
      return failures;
    })());
  // After every await of the main flow: once a signal arrived, never start another step (the handler cleans up and
  // exits; this promise never settles).
  const stopIfCancelled = async () => {
    if (cancelled) await new Promise(() => {});
  };
  for (const sig of ["SIGTERM", "SIGINT"]) {
    process.on(sig, async () => {
      cancelled = true;
      const failures = await cleanup();
      console.log(failures.length ? `::error::cancelled; could not delete: ${failures.join("; ")}` : `cancelled; ${plan.name} deleted`);
      process.exit(sig === "SIGTERM" ? 143 : 130);
    });
  }

  // Asynchronous, so SIGTERM/SIGINT reach the cleanup handler while a gcloud call is running.
  const gcloudAsync = (a, { quiet = false } = {}) =>
    new Promise((resolve) => {
      const child = spawn("gcloud", a, { stdio: ["ignore", "pipe", quiet ? "pipe" : "inherit"] });
      let stdout = "";
      let stderr = "";
      child.stdout.on("data", (d) => (stdout += d));
      child.stderr?.on("data", (d) => (stderr += d));
      child.on("close", (status) => resolve({ status, stdout, stderr }));
      child.on("error", (err) => resolve({ status: -1, stdout, stderr: err.message }));
    });
  const gcloud = async (a) => {
    const r = await gcloudAsync(a);
    if (r.status !== 0) throw new Error(`gcloud ${a.slice(0, 3).join(" ")} exited ${r.status}`);
    return r.stdout;
  };
  let result = null;
  let log = "";
  let rewrite = null;
  let urls = null;
  let baked = null;
  let busy = null;
  let late = false;
  let failures = [];
  const started = Date.now();
  const deadlineAt = started + deadlineMinutes * 60_000;
  let waitUntil = deadlineAt;
  try {
    for (const n of INPUT_OBJECTS) {
      await gcsUpload(pin, `${runId}/in/${n}`, path.join(out, n));
      await stopIfCancelled();
    }
    const minutes = runPin.maxRunMinutes + 10;
    urls = { get: signUrls(pin, plan.run, INPUT_OBJECTS, "GET", minutes), put: signUrls(pin, plan.run, OUTPUT_OBJECTS, "PUT", minutes) };
    fs.writeFileSync(path.join(out, "urls.json"), JSON.stringify(urls));
    // The lease wait and quota wait share a budget starting after input upload and signing.
    // The run's deadline still includes that preparation.
    waitUntil = Math.min(Date.now() + leaseWaitMinutes * 60_000, deadlineAt);
    leasePending = acquireLease(pin, runId, {
      ttlMinutes: runPin.maxRunMinutes + 10,
      until: waitUntil,
      predecessorGone: async (holder) => resourcesGone(pin, holder),
    });
    const got = await leasePending;
    leasePending = null;
    if (got?.acquired === true && got.generation) lease = got;
    else if (got?.late === true && got.generation) {
      lease = { generation: got.generation };
      busy = "the lease, taken only after the wait budget ran out";
    } else busy = got?.busy || "a malformed lease answer";
    await stopIfCancelled();
  } finally {
    if (busy) fs.rmSync(work, { recursive: true, force: true });
  }
  if (busy) {
    // Nothing was created; a lease taken late is released by its generation once GCE confirms that.
    const failures = await cleanup();
    say(`**unverified**: no build lease within the budget (${busy}; one GCP build at a time); no VM was created${failures.length ? `, but cleanup reported: ${failures.join("; ")}` : ""}. Rerun when it is free.`);
    finish(2);
  }
  let quotaBusy = null;
  try {
    // Defense in depth: a disk the lease does not know about (a run of older code, a manual one) can still hold the
    // SSD quota. Wait for it within the lease budget instead of failing on it.
    for (let attempt = 0; ; attempt++) {
      await stopIfCancelled();
      if (Date.now() >= (attempt ? waitUntil : deadlineAt)) {
        quotaBusy = attempt ? "the SSD quota is held by another disk" : "the run's deadline passed before the disk was created";
        break;
      }
      inflight = gcloudAsync(plan.disk, { quiet: true });
      const r = await inflight;
      inflight = null;
      await stopIfCancelled();
      if (r.status === 0) break;
      if (!SSD_QUOTA.test(r.stderr)) {
        process.stderr.write(r.stderr);
        throw new Error(`gcloud compute disks create exited ${r.status}`);
      }
      if (Date.now() >= waitUntil) {
        quotaBusy = "the SSD quota is held by another disk";
        break;
      }
      console.log("SSD quota held by another disk; waiting");
      await new Promise((res) => setTimeout(res, Math.max(0, Math.min(30_000, waitUntil - Date.now()))));
    }
    if (!quotaBusy && Date.now() >= deadlineAt) quotaBusy = "the run's deadline passed before the VM was created";
    if (!quotaBusy) {
      await stopIfCancelled();
      inflight = gcloud(plan.vm).catch((err) => err);
      const vm = await inflight;
      inflight = null;
      await stopIfCancelled();
      if (vm instanceof Error) throw vm;
      const deadline = deadlineAt;
      let next = 0;
      // A bake polls for an hour or more from a workstation: its network may drop for minutes, which says nothing
      // about the build, so it keeps polling until the deadline. CI gives up after the patient read's retries.
      let readFailures = 0;
      while (Date.now() < deadline) {
        await new Promise((r) => setTimeout(r, Math.max(0, Math.min(15_000, deadline - Date.now()))));
        await stopIfCancelled();
        try {
          while (next < PHASES.length) {
            if ((await gcsReadPatiently(pin, `${runId}/out/${OUTPUT_OBJECTS[next]}`, { until: deadline })) === null) break;
            console.log(`[${Math.round((Date.now() - started) / 1000)}s] phase ${PHASES[next]}`);
            next++;
          }
          const text = await gcsReadPatiently(pin, `${runId}/out/RESULT.json`, { until: deadline });
          await stopIfCancelled();
          if (text !== null && !resultInTime(Date.now(), deadline)) {
            late = true;
            break;
          }
          if (text !== null) {
            try {
              result = JSON.parse(text.replace(/^\uFEFF/, ""));
            } catch {
              result = { malformed: text.slice(0, 200) };
            }
            break;
          }
          readFailures = 0;
        } catch (err) {
          if (err.name === "DeadlineError") break;
          if (!bake || !isTransient(err) || ++readFailures > 40) throw err;
          console.log(`polling failed (${err.message.match(/HTTP \d+/)?.[0] ?? err.name}); still waiting (${readFailures}/40)`);
        }
      }
      // Diagnostics after the deadline get a short budget of their own; the verdict never waits on them.
      const postUntil = Date.now() + 60_000;
      log = (await gcsReadPatiently(pin, `${runId}/out/build.log`, { until: postUntil }).catch(() => null)) ?? "";
      if (result) rewrite = await overwriteRefused(urls.put["RESULT.json"], fetch, postUntil);
      await stopIfCancelled();
      if (bake && rewrite === true && judgeResult(result, expected).verdict === "green") {
        baked = await bakeSnapshot(pin, plan, snapshotName, headBuild, gcloud, gcloudAsync);
      }
    }
  } finally {
    failures = await cleanup();
    fs.rmSync(work, { recursive: true, force: true });
  }

  const elapsed = ((Date.now() - started) / 60_000).toFixed(1);
  if (quotaBusy && !failures.length) {
    say(`**unverified**: ${quotaBusy}; no VM was created (one GCP build at a time). Rerun when it is free.`);
    finish(2);
  }
  if (late && !failures.length) {
    say(`**unverified**: RESULT.json arrived after the ${deadlineMinutes}-min deadline and was not accepted.`);
    finish(2);
  }
  if (failures.length) {
    for (const f of failures) console.log(`::error::could not delete: ${f}`);
    say(`**unverified**: run \`${runId}\` (${elapsed} min) could not delete its resources: ${failures.join("; ")}. The workflow's cleanup step and \`--sweep\` retry.`);
    finish(2);
  }
  if (result && rewrite !== true) {
    say(`**unverified**: a second PUT to this run's RESULT.json was not refused (${rewrite}); the signed outputs are not create-only.`);
    finish(2);
  }
  const verdict = judgeResult(result, expected);
  const errors = (Array.isArray(result?.errors) ? result.errors : []).map((e) => `    ${e}`).join("\n");
  say(
    `Run \`${runId}\` (${elapsed} min, compile ${result?.compileSeconds ?? "-"} s, ${result?.actions ?? "?"} ninja actions; VM and disk deleted): ` +
      `**${verdict.verdict}** — ${verdict.why}` +
      (errors ? `\n\n\`\`\`\n${errors}\n\`\`\`` : ""),
  );
  if (bake) {
    say(baked ? `Baked snapshot \`${snapshotName}\` from \`${headBuild.zanCommit.slice(0, 12)}\`; engine/gcp/win-warm.json now points at it (open a PR).` : `**not baked**: no snapshot was created.`);
    finish(baked ? 0 : 2);
  }
  if (testCase) {
    const c = judgeCase(testCase, result, log, expected);
    say(`Acceptance case \`${testCase.id}\`: ${c.blocked ? "**blocked**" : "**NOT blocked**"} (${c.why}).`);
    finish(c.blocked ? 0 : 1);
  }
  finish({ green: 0, red: 1 }[verdict.verdict] ?? 2);
}

const isMain = process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url);
if (isMain) {
  main().catch((err) => {
    console.error(err.stack || String(err));
    process.exit(2);
  });
}
