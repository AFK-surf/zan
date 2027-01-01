#!/usr/bin/env node
// Decoupled parallel release harness for Zan (engine host cuts vs UI-only releases).
// Zero external dependencies; reuses repository SSOT modules. All external commands and HTTP
// probes route through an injectable runner for deterministic offline testing.
import crypto from "node:crypto";
import { execFileSync, spawn } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { StringDecoder } from "node:string_decoder";
import { fileURLToPath } from "node:url";
import {
  ENGINE_INPUTS,
  GN_PROFILES,
  PLATFORMS,
  checkRebinding,
  checkRecord,
  engineDrift,
  ensureCommit,
  showAt,
} from "../../engine/scripts/engine-build-id.mjs";
import { inferPrevEngineVersion, validateSentrySymbolEnv } from "../../engine/scripts/build-mac-host.mjs";
import { inferPrevWinEngineVersion, loadReleaseConfig, resourceNames } from "../../engine/scripts/gcp-win-release.mjs";
import { resolveR2UploadAuth, uploadEngineFilesWithWrangler } from "../../engine/scripts/upload-engine-r2.mjs";
import { detectGitHubRepoSlug, isEngineInputPath } from "./check-changelog-drift.mjs";
import {
  formatEngineFreeze,
  isVersionCutFreeze,
  parseEngineFreeze,
  updateEngineFreezeAllowlist,
} from "./engine-freeze.mjs";
import { requirePionc } from "./pionc-resolve.mjs";
import { parseRolloutPercent } from "./r2-state.mjs";
import { parseAllowance } from "./size-gate.mjs";
import { verifyExtendedSmokeGate } from "./verify-extended-smoke-gate.mjs";

export { formatEngineFreeze, isVersionCutFreeze, parseEngineFreeze, updateEngineFreezeAllowlist };

export const SEMVER_RE = /^\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?$/;
export const DEFAULT_MIN_FREE_GIB = 40;
export const DEFAULT_R2_BASE_URL = "https://engine.zan.bz";
export const RELEASE_WORKFLOW = "release.yml";
export const RELEASE_WORKFLOW_PATH = ".github/workflows/release.yml";
export const PR_REDLINE_WORKFLOW_NAME = "PR Red-Line & Patch Budget Gate";
const UPDATER_JOB_NAME = "Test Pion Updater & R2 Proxy";
const MAC_JOB_NAME = "macOS arm64 (Native GPU UI + DMG + AFK Signing)";
const WIN_JOB_NAME = "Windows x64 (Native GPU UI + Installer + Portable Zip)";
const PUBLISH_JOB_NAME = "Tag & Publish R2 Incremental Feed";
const MAC_REQUIRED_STEPS = [
  "Import AFK Developer ID signing keychain",
  "Build and sign Zan.app",
  "Notarize Zan.app",
  "Staple Zan.app and build Zan.dmg",
  "Notarize Zan.dmg",
  "Staple and verify Zan.dmg",
];
const WIN_SIGN_VERIFY_STEP = "Verify Authenticode signatures of Setup.exe and the installed files";
const RELEASE_CRITICAL_PREFIXES = ["updater/", "installer/", "scripts/release/"];
const RELEASE_CRITICAL_EXACT = new Set([RELEASE_WORKFLOW_PATH]);
const RELEASE_CRITICAL_TITLE_RE = /\b(crash|update|updater|install|installer|release)\b/i;
const SERVICE_ACCOUNT_RE = /(?:^|[@/])[^@\s]+\.gserviceaccount\.com$|^principal(?:Set)?:\/\//i;
const ACTIVE_RUN_STATUSES = ["in_progress", "queued", "waiting", "pending", "requested"];
const FORBIDDEN_GCLOUD_ENV_VARS = [
  "GOOGLE_APPLICATION_CREDENTIALS",
  "CLOUDSDK_AUTH_CREDENTIAL_FILE_OVERRIDE",
  "CLOUDSDK_AUTH_ACCESS_TOKEN_FILE",
  "CLOUDSDK_AUTH_ACCESS_TOKEN",
  "CLOUDSDK_AUTH_IMPERSONATE_SERVICE_ACCOUNT",
  "CLOUDSDK_CORE_IMPERSONATE_SERVICE_ACCOUNT",
];
const VALID_CUT_PLATFORMS = new Set(["all", ...PLATFORMS]);
const ALLOWED_FLAGS = {
  plan: new Set(["--repo", "--head", "--gn-profile", "--json"]),
  "cut-hosts": new Set([
    "--repo", "--version", "--platform", "--out-dir", "--prev-mac", "--prev-win", "--baseline-dir",
    "--min-free-gib", "--allow-open-engine-prs", "--allow-args-change", "--gn-profile", "--deadline-minutes",
    "--no-spot", "--machine-types", "--win-config", "--upload-symbols", "--no-upload-symbols",
    "--skip-freeze", "--external-github-coordination", "--keep-win-disk", "--reuse-win-disk", "--dry-run", "--json",
  ]),
  prepare: new Set([
    "--repo", "--version", "--manifest-dir", "--update-manifest", "--defer-host", "--allow-profile-downgrade",
    "--dispatch-dry-run", "--allow-channel-mismatch", "--allow-size-growth", "--no-rerun-blocked", "--dry-run", "--json",
  ]),
  publish: new Set([
    "--repo", "--run-id", "--allow-channel-mismatch", "--allow-size-growth", "--rollout-percent",
    "--prep-pr", "--waive-issue", "--waive-comment",
    "--extended-smoke-run-id",
    "--confirm-publish", "--revoke-gcloud", "--json",
  ]),
};
const OPEN_PRS_GRAPHQL = `query($owner: String!, $name: String!, $cursor: String) {
  repository(owner: $owner, name: $name) {
    pullRequests(states: OPEN, first: 100, after: $cursor) {
      pageInfo { hasNextPage endCursor }
      nodes {
        number title headRefName isDraft
        files(first: 100) { pageInfo { hasNextPage } nodes { path } }
      }
    }
  }
}`;
const OPEN_PR_REDLINE_RUNS_GRAPHQL = `query($owner: String!, $name: String!, $cursor: String) {
  repository(owner: $owner, name: $name) {
    pullRequests(states: OPEN, first: 100, after: $cursor) {
      pageInfo { hasNextPage endCursor }
      nodes {
        number title headRefName headRefOid isDraft
        commits(last: 1) {
          nodes {
            commit {
              oid
              checkSuites(last: 50) {
                nodes {
                  status
                  conclusion
                  workflowRun {
                    databaseId
                    event
                    workflow { name }
                  }
                }
              }
            }
          }
        }
      }
    }
  }
}`;

const defaultRepoDir = () => path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", "..");
const defaultRun = (cmd, args, opts = {}) =>
  execFileSync(cmd, args, { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"], maxBuffer: 64 * 1024 * 1024, ...opts });

const DEFAULT_TAIL_BUFFER_BYTES = 64 * 1024;
const DEFAULT_KILL_GRACE_MS = 5000;

function appendTailBuffer(state, chunk, limit) {
  if (limit <= 0) return;
  if (chunk.length >= limit) {
    state.chunks = [chunk.subarray(chunk.length - limit)];
    state.bytes = limit;
    return;
  }
  state.chunks.push(chunk);
  state.bytes += chunk.length;
  while (state.bytes > limit && state.chunks.length > 0) {
    const excess = state.bytes - limit;
    const head = state.chunks[0];
    if (head.length <= excess) {
      state.chunks.shift();
      state.bytes -= head.length;
    } else {
      state.chunks[0] = head.subarray(excess);
      state.bytes -= excess;
    }
  }
}

export function defaultRunAsync(cmd, args, opts = {}) {
  const {
    maxBuffer = 64 * 1024 * 1024,
    captureOutput = true,
    tailBytes = DEFAULT_TAIL_BUFFER_BYTES,
    killGraceMs = DEFAULT_KILL_GRACE_MS,
    encoding = "utf8",
    spawnImpl = spawn,
    logPrefix = "",
    logStream = null,
    ...spawnOpts
  } = opts;
  return new Promise((resolve, reject) => {
    const child = spawnImpl(cmd, args, { stdio: ["ignore", "pipe", "pipe"], ...spawnOpts });
    const stdoutState = { chunks: [], bytes: 0 };
    const stderrState = { chunks: [], bytes: 0 };
    const streamTarget = logPrefix ? (logStream || process.stderr) : null;
    const makeLineStreamer = () => {
      if (!streamTarget) return null;
      const decoder = new StringDecoder("utf8");
      let pending = "";
      return {
        push(chunk) {
          pending += decoder.write(chunk);
          let nl;
          while ((nl = pending.indexOf("\n")) !== -1) {
            const line = pending.slice(0, nl).replace(/\r$/, "");
            pending = pending.slice(nl + 1);
            streamTarget.write(`${logPrefix} ${line}\n`);
          }
        },
        flush() {
          pending += decoder.end();
          if (pending.length > 0) {
            const line = pending.replace(/\r$/, "");
            pending = "";
            streamTarget.write(`${logPrefix} ${line}\n`);
          }
        },
      };
    };
    const stdoutStreamer = makeLineStreamer();
    const stderrStreamer = makeLineStreamer();
    let settled = false;
    let overflowError = null;
    let killSignalError = null;
    let killTimer = null;
    const clearKillTimer = () => {
      if (killTimer) {
        clearTimeout(killTimer);
        killTimer = null;
      }
    };
    const finish = (fn, val) => {
      if (settled) return;
      settled = true;
      clearKillTimer();
      fn(val);
    };
    const triggerOverflow = (streamName) => {
      if (overflowError) return;
      overflowError = new Error(`${cmd} ${streamName} maxBuffer (${maxBuffer}) exceeded`);
      try { child.kill("SIGTERM"); } catch {}
      killTimer = setTimeout(() => {
        try { child.kill("SIGKILL"); } catch {}
      }, killGraceMs);
      killTimer.unref?.();
    };
    const handleChunk = (state, chunk, streamName, streamer) => {
      if (streamer) streamer.push(chunk);
      if (!captureOutput) {
        appendTailBuffer(state, chunk, tailBytes);
        return;
      }
      if (overflowError) return;
      state.bytes += chunk.length;
      if (state.bytes > maxBuffer) {
        triggerOverflow(streamName);
        return;
      }
      state.chunks.push(chunk);
    };
    child.stdout?.on("data", (chunk) => handleChunk(stdoutState, Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk), "stdout", stdoutStreamer));
    child.stderr?.on("data", (chunk) => handleChunk(stderrState, Buffer.isBuffer(chunk) ? chunk : Buffer.from(chunk), "stderr", stderrStreamer));
    child.on("error", (err) => {
      if (overflowError) {
        killSignalError ||= err;
        return;
      }
      finish(reject, err);
    });
    child.on("close", (code, signal) => {
      stdoutStreamer?.flush();
      stderrStreamer?.flush();
      const stdoutBuf = Buffer.concat(stdoutState.chunks);
      const stderrBuf = Buffer.concat(stderrState.chunks);
      const stdout = encoding && encoding !== "buffer" ? stdoutBuf.toString(encoding) : stdoutBuf;
      const stderr = encoding && encoding !== "buffer" ? stderrBuf.toString(encoding) : stderrBuf;
      if (overflowError) {
        overflowError.status = code;
        overflowError.signal = signal;
        overflowError.stdout = stdout;
        overflowError.stderr = stderr;
        if (killSignalError) overflowError.killError = killSignalError;
        finish(reject, overflowError);
        return;
      }
      if (code === 0 && !signal) {
        finish(resolve, stdout);
      } else {
        const detail = typeof stderr === "string" && stderr.trim() ? `: ${stderr.trim()}` : "";
        const err = new Error(`Command failed: ${cmd} ${args.join(" ")} (code=${code ?? "null"}, signal=${signal ?? "none"})${detail}`);
        err.status = code;
        err.signal = signal;
        err.stdout = stdout;
        err.stderr = stderr;
        finish(reject, err);
      }
    });
  });
}

function normalizeCutPlatform(raw) {
  if (raw === undefined) return "all";
  if (typeof raw !== "string") {
    throw new Error(`Invalid --platform ${JSON.stringify(raw)} (expected all | darwin-arm64 | win32-x64)`);
  }
  const clean = raw.trim();
  if (!clean || !VALID_CUT_PLATFORMS.has(clean)) {
    throw new Error(`Invalid --platform ${JSON.stringify(raw)} (expected all | darwin-arm64 | win32-x64)`);
  }
  return clean;
}

function normalizeGnProfile(raw) {
  if (raw === undefined) return "default";
  const clean = typeof raw === "string" ? raw.trim() : "";
  if (!GN_PROFILES.includes(clean)) throw new Error(`Unsupported --gn-profile ${JSON.stringify(raw)} (expected ${GN_PROFILES.join(" or ")})`);
  return clean;
}

function normalizeDeadlineMinutes(raw) {
  if (raw === undefined || raw === null) return null;
  const str = String(raw).trim();
  if (!/^[1-9]\d*$/.test(str)) throw new Error(`Invalid --deadline-minutes: ${JSON.stringify(raw)} (must be a positive integer)`);
  return Number(str);
}

function normalizeUploadSymbols(opts) {
  const { uploadSymbols, noUploadSymbols } = opts || {};
  if (uploadSymbols !== undefined && typeof uploadSymbols !== "boolean") {
    throw new Error(`Invalid uploadSymbols ${JSON.stringify(uploadSymbols)} (expected boolean)`);
  }
  if (noUploadSymbols !== undefined && typeof noUploadSymbols !== "boolean") {
    throw new Error(`Invalid noUploadSymbols ${JSON.stringify(noUploadSymbols)} (expected boolean)`);
  }
  if (uploadSymbols !== undefined && noUploadSymbols !== undefined) {
    throw new Error("Cannot specify both --upload-symbols and --no-upload-symbols");
  }
  if (uploadSymbols !== undefined) return uploadSymbols;
  if (noUploadSymbols === true) return false;
  return undefined;
}

export function stripSentryToken(sourceEnv = process.env) {
  const clean = { ...sourceEnv };
  delete clean.SENTRY_AUTH_TOKEN;
  return clean;
}

function normalizePreparePlatformFlag(raw, flagName) {
  if (raw === undefined || raw === null || raw === "") return "";
  const clean = typeof raw === "string" ? raw.trim() : "";
  if (!PLATFORMS.includes(clean)) {
    throw new Error(`Invalid ${flagName} ${JSON.stringify(raw)} (expected ${PLATFORMS.join(" or ")})`);
  }
  return clean;
}

function defaultGetFreeBytes(targetDir) {
  let probe = path.resolve(targetDir);
  while (!fs.existsSync(probe)) {
    const parent = path.dirname(probe);
    if (parent === probe) break;
    probe = parent;
  }
  const st = fs.statfsSync(probe);
  return Number(st.bavail) * Number(st.bsize);
}

const expandHome = (p, homeDir) => (!p ? "" : p === "~" ? homeDir : p.startsWith("~/") ? path.join(homeDir, p.slice(2)) : p);
const readJsonFile = (p) => JSON.parse(fs.readFileSync(p, "utf8"));

function atomicWriteJson(targetPath, obj) {
  fs.mkdirSync(path.dirname(targetPath), { recursive: true });
  const tmpPath = `${targetPath}.tmp.${process.pid}.${Date.now()}`;
  fs.writeFileSync(tmpPath, `${JSON.stringify(obj, null, 2)}\n`, "utf8");
  fs.renameSync(tmpPath, targetPath);
}

export function normalizeVersion(raw) {
  const clean = String(raw || "").trim().replace(/^v/, "");
  if (!SEMVER_RE.test(clean)) throw new Error(`Invalid semver version: ${JSON.stringify(raw)} (expected X.Y.Z)`);
  return clean;
}

export function bumpPatchVersion(version) {
  const [maj, min, pat] = normalizeVersion(version).split("-")[0].split(".").map((n) => Number.parseInt(n, 10));
  return `${maj}.${min}.${pat + 1}`;
}

function validateChannelMismatchReason(raw) {
  const clean = String(raw || "").trim();
  if (clean && /[\r\n]/.test(clean)) throw new Error("--allow-channel-mismatch must be a single-line reason");
  return clean;
}

function validateAllowSizeGrowth(raw) {
  const clean = String(raw || "").trim();
  if (clean) parseAllowance(clean);
  return clean;
}

export function buildReleaseDispatchArgs({
  publishRelease,
  reuseRunId = "",
  expectedSha = "",
  allowChannelMismatch = "",
  allowSizeGrowth = "",
  rolloutPercent = 100,
  extendedSmokeRunId = "",
}) {
  const reason = validateChannelMismatchReason(allowChannelMismatch);
  const sizeGrowth = validateAllowSizeGrowth(allowSizeGrowth);
  const smokeRunId = String(extendedSmokeRunId || "").trim();
  if (smokeRunId && !/^\d+$/.test(smokeRunId)) {
    throw new Error(`Invalid extendedSmokeRunId ${JSON.stringify(extendedSmokeRunId)} (expected numeric run ID)`);
  }
  const args = ["workflow", "run", RELEASE_WORKFLOW, "--ref", "main", "-f", `publish_release=${publishRelease ? "true" : "false"}`];
  if (publishRelease) {
    args.push("-f", `reuse_run_id=${reuseRunId}`);
    if (smokeRunId) args.push("-f", `extended_smoke_run_id=${smokeRunId}`);
  } else {
    args.push("-f", "require_win_signing=true");
    if (expectedSha) args.push("-f", `expected_sha=${expectedSha}`);
  }
  if (reason) args.push("-f", `allow_channel_mismatch=${reason}`);
  if (sizeGrowth) args.push("-f", `allow_size_growth=${sizeGrowth}`);
  if (publishRelease && rolloutPercent !== 100) args.push("-f", `rollout_percent=${rolloutPercent}`);
  return args;
}

function compareSemverDesc(a, b) {
  const parse = (ver) => {
    const m = String(ver || "").match(/^(\d+)\.(\d+)\.(\d+)(?:-r(\d+))?/);
    return m ? [Number(m[1]), Number(m[2]), Number(m[3]), Number(m[4] || 0)] : [0, 0, 0, 0];
  };
  const pa = parse(a), pb = parse(b);
  for (let i = 0; i < 4; i++) if (pa[i] !== pb[i]) return pb[i] - pa[i];
  return String(b).localeCompare(String(a));
}

export function classifyPr(pr, engineInputs = ENGINE_INPUTS) {
  if (!Array.isArray(pr?.files)) throw new Error(`Open PR #${pr?.number ?? "?"} is missing files list (fail-closed)`);
  const files = pr.files.map((f) => (typeof f === "string" ? f : f?.path || "")).filter(Boolean).map((f) => f.replace(/\\/g, "/"));
  const title = String(pr?.title || "");
  const base = { number: pr.number, title, headRefName: pr.headRefName || "", isDraft: Boolean(pr.isDraft) };
  const engineHits = files.filter((f) => isEngineInputPath(f, engineInputs));
  if (engineHits.length > 0) return { ...base, category: "blocks_freeze", reasons: engineHits.map((f) => `ENGINE_INPUTS:${f}`) };
  const critHits = files.filter((f) => RELEASE_CRITICAL_EXACT.has(f) || RELEASE_CRITICAL_PREFIXES.some((p) => f.startsWith(p)));
  const titleHit = RELEASE_CRITICAL_TITLE_RE.exec(title);
  if (critHits.length > 0 || titleHit) {
    return {
      ...base,
      category: "release_critical",
      reasons: [...critHits.map((f) => `path:${f}`), ...(titleHit ? [`title:${titleHit[0].toLowerCase()}`] : [])],
    };
  }
  return { ...base, category: "parallel_safe", reasons: [] };
}

export function classifyOpenPrs(prs, engineInputs = ENGINE_INPUTS) {
  const buckets = { blocks_freeze: [], release_critical: [], parallel_safe: [] };
  for (const pr of prs || []) {
    const item = classifyPr(pr, engineInputs);
    buckets[item.category].push(item);
  }
  return buckets;
}

export function computePlatformDrifts(repo, manifest, head = "HEAD", targetGnProfile = null, { env } = {}) {
  const cleanEnv = stripSentryToken(env || process.env);
  const headPin = JSON.parse(showAt(repo, head, "engine-manifest.json", { env: cleanEnv })).chromiumCommit;
  const results = {};
  for (const platform of PLATFORMS) {
    const build = manifest?.artifacts?.[platform]?.build;
    if (!build || typeof build.zanCommit !== "string" || !build.zanCommit) {
      results[platform] = {
        platform, status: "unrecorded", zanCommit: null, gnProfile: targetGnProfile || "default", drift: [], hasDrift: true,
        problems: [{ field: "build", detail: "missing build record" }],
      };
      continue;
    }
    ensureCommit(repo, build.zanCommit, { fetch: false, env: cleanEnv });
    const problems = checkRecord(repo, manifest, platform, { env: cleanEnv });
    const currentProfile = build.gnProfile || "default";
    const effectiveProfile = targetGnProfile || currentProfile;
    const drift = engineDrift(repo, build.zanCommit, head, platform, effectiveProfile, { env: cleanEnv });
    if (headPin && build.chromiumCommit && headPin !== build.chromiumCommit) {
      drift.unshift(`Chromium pin ${build.chromiumCommit} -> ${headPin}`);
    }
    if (targetGnProfile && currentProfile !== targetGnProfile) {
      drift.unshift(`gnProfile ${currentProfile} -> ${targetGnProfile}`);
    }
    results[platform] = {
      platform, status: problems.length ? "invalid" : drift.length ? "drift" : "current",
      zanCommit: build.zanCommit, gnProfile: effectiveProfile, drift, hasDrift: drift.length > 0, problems,
    };
  }
  return results;
}

export function discoverBaselines(baselineDir, { excludeEngineVersion = "" } = {}) {
  const out = { "darwin-arm64": [], "win32-x64": [] };
  if (!baselineDir || !fs.existsSync(baselineDir)) return out;
  for (const ent of fs.readdirSync(baselineDir, { withFileTypes: true })) {
    if (!ent.isFile() && !ent.isSymbolicLink()) continue;
    const full = path.join(baselineDir, ent.name);
    try {
      if (!fs.statSync(full).isFile()) continue;
    } catch {
      continue;
    }
    const macVer = inferPrevEngineVersion(ent.name);
    if (macVer && macVer !== excludeEngineVersion) { out["darwin-arm64"].push({ engineVersion: macVer, path: full }); continue; }
    const winVer = inferPrevWinEngineVersion(ent.name);
    if (winVer && winVer !== excludeEngineVersion) out["win32-x64"].push({ engineVersion: winVer, path: full });
  }
  for (const p of PLATFORMS) {
    out[p].sort((a, b) => compareSemverDesc(a.engineVersion, b.engineVersion));
    out[p] = out[p].slice(0, 2);
  }
  return out;
}

export function resolveChannel(drifts) {
  const blockedPlatforms = PLATFORMS.filter((p) => drifts[p].status === "invalid" || drifts[p].status === "unrecorded");
  const driftedPlatforms = PLATFORMS.filter((p) => drifts[p].hasDrift);
  const channel = blockedPlatforms.length > 0 ? "Blocked" : driftedPlatforms.length === 0 ? "UI-only" : "Full-Host";
  return { channel, blockedPlatforms, driftedPlatforms };
}

export async function verifyR2Head200(url, fetchImpl = fetch, { expectedSize = null } = {}) {
  const res = await fetchImpl(url, { method: "HEAD", headers: { "Cache-Control": "no-cache" } });
  await res.body?.cancel?.().catch(() => {});
  if (res.status !== 200) {
    const err = new Error(`R2 HEAD liveness check failed for ${url}: HTTP ${res.status}`);
    err.httpStatus = res.status;
    throw err;
  }
  if (expectedSize !== null && expectedSize !== undefined) {
    if (!Number.isSafeInteger(expectedSize) || expectedSize <= 0) {
      throw new Error(`Invalid expectedSize for ${url}: ${expectedSize}`);
    }
    const rawLen = res.headers?.get?.("content-length");
    const trimmed = rawLen === null || rawLen === undefined ? "" : String(rawLen).trim();
    if (!/^\d+$/.test(trimmed) || Number(trimmed) !== expectedSize) {
      throw new Error(
        `R2 HEAD content-length mismatch for ${url}: got ${rawLen === null || rawLen === undefined ? "missing" : JSON.stringify(rawLen)}, expected ${expectedSize}`,
      );
    }
  }
  return { url, status: res.status };
}

async function verifyObjectSha256(url, expectedSha256, fetchImpl = fetch) {
  const res = await fetchImpl(url, { method: "GET", headers: { "Cache-Control": "no-cache" } });
  if (res.status !== 200) {
    await res.body?.cancel?.().catch(() => {});
    throw new Error(`R2 GET digest verification failed for ${url}: HTTP ${res.status}`);
  }
  const hash = crypto.createHash("sha256");
  if (res.body && typeof res.body[Symbol.asyncIterator] === "function") {
    for await (const chunk of res.body) hash.update(chunk);
  } else if (typeof res.arrayBuffer === "function") {
    hash.update(Buffer.from(await res.arrayBuffer()));
  } else {
    throw new Error(`R2 GET response for ${url} has no readable body`);
  }
  const actual = hash.digest("hex");
  if (actual !== expectedSha256) {
    throw new Error(`R2 content SHA-256 mismatch for ${url}: got ${actual}, expected ${expectedSha256}`);
  }
  return actual;
}

async function verifyLocalFileIntegrity(localPath, expectedSize, expectedSha256) {
  const stat = fs.statSync(localPath);
  if (expectedSize !== null && expectedSize !== undefined && stat.size !== expectedSize) {
    throw new Error(`Staged file size mismatch for ${localPath}: got ${stat.size}, expected ${expectedSize}; refusing R2 upload`);
  }
  const hash = crypto.createHash("sha256");
  for await (const chunk of fs.createReadStream(localPath)) hash.update(chunk);
  const actual = hash.digest("hex");
  if (actual !== expectedSha256) {
    throw new Error(`Staged file SHA-256 mismatch for ${localPath}: got ${actual}, expected ${expectedSha256}; refusing R2 upload`);
  }
}

function readRepoVariable(repo, name, run, env) {
  try {
    return String(run("gh", ["variable", "get", name], { cwd: repo, env }) || "").trim();
  } catch (err) {
    if (/not found|404/i.test(`${err.stderr || ""}\n${err.message || ""}`)) return "";
    throw err;
  }
}

function readCurrentFreeze(repo, run, env) {
  return readRepoVariable(repo, "ZAN_ENGINE_FREEZE", run, env);
}

const PUBLISH_LOCK_RE = /^v?(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(-[0-9A-Za-z.-]+)?@([0-9a-f]{40})$/;

function parsePublishLockSpec(rawValue) {
  const trimmed = String(rawValue || "").trim();
  if (!trimmed || trimmed.includes("\n")) return null;
  const m = PUBLISH_LOCK_RE.exec(trimmed);
  if (!m) return null;
  const version = `${m[1]}.${m[2]}.${m[3]}${m[4] || ""}`;
  return { raw: trimmed, version, sha: m[5] };
}

function assertPublishLockCompatible(existingRaw, targetVersion) {
  const trimmed = String(existingRaw || "").trim();
  if (!trimmed) return null;
  const parsed = parsePublishLockSpec(trimmed);
  if (!parsed) {
    throw new Error(
      `Refusing --dispatch-dry-run: ZAN_RELEASE_PUBLISH_LOCK has malformed value "${trimmed}" (cannot overwrite for Zan ${targetVersion}; ZAN_ENGINE_FREEZE preserved)`,
    );
  }
  if (parsed.version !== targetVersion) {
    throw new Error(
      `Refusing --dispatch-dry-run: ZAN_RELEASE_PUBLISH_LOCK is already held for v${parsed.version} ("${parsed.raw}"); cannot overwrite for Zan ${targetVersion} (ZAN_ENGINE_FREEZE preserved)`,
    );
  }
  return parsed;
}

function createRepoVariable(repoSlug, name, value, run, repo, env) {
  run("gh", ["api", "--method", "POST", `repos/${repoSlug}/actions/variables`, "-f", `name=${name}`, "-f", `value=${value}`], { cwd: repo, env });
}

function defaultIsPidAlive(pid) {
  if (!Number.isInteger(pid) || pid <= 0) return false;
  try {
    process.kill(pid, 0);
    return true;
  } catch (err) {
    return err?.code === "EPERM";
  }
}

async function withLocalReleaseCutLock(repo, lockValue, fn, { lockDir = os.tmpdir(), isPidAlive = defaultIsPidAlive } = {}) {
  let canonicalRepo = path.resolve(repo);
  try {
    canonicalRepo = fs.realpathSync(canonicalRepo);
  } catch {}
  const repoHash = crypto.createHash("sha256").update(canonicalRepo).digest("hex").slice(0, 16);
  fs.mkdirSync(lockDir, { recursive: true });
  const lockPath = path.join(lockDir, `zan-release-cut-${repoHash}.lock`);

  let acquired = false;
  for (let attempt = 0; attempt < 2; attempt++) {
    try {
      const fd = fs.openSync(lockPath, fs.constants.O_CREAT | fs.constants.O_EXCL | fs.constants.O_WRONLY, 0o600);
      try {
        fs.writeFileSync(
          fd,
          `${JSON.stringify({ pid: process.pid, lockValue, repo: canonicalRepo, createdAt: new Date().toISOString() })}\n`,
          "utf8",
        );
      } finally {
        fs.closeSync(fd);
      }
      acquired = true;
      break;
    } catch (err) {
      if (err?.code !== "EEXIST") throw err;
      let holder = null;
      try {
        holder = JSON.parse(fs.readFileSync(lockPath, "utf8"));
      } catch {}
      const holderPid = Number(holder?.pid);
      if (attempt === 0 && Number.isInteger(holderPid) && holderPid > 0 && !isPidAlive(holderPid)) {
        try {
          fs.unlinkSync(lockPath);
        } catch (uErr) {
          if (uErr?.code !== "ENOENT") throw uErr;
        }
        continue;
      }
      throw new Error(
        `Refusing concurrent local cut-hosts: local lock ${lockPath} is already held` +
          `${Number.isInteger(holderPid) && holderPid > 0 ? ` by PID ${holderPid}` : ""}` +
          `${holder?.lockValue ? ` (${holder.lockValue})` : ""}.`,
      );
    }
  }
  if (!acquired) {
    throw new Error(`Failed to acquire local lock ${lockPath}`);
  }
  try {
    return await fn();
  } finally {
    try {
      fs.unlinkSync(lockPath);
    } catch (uErr) {
      if (uErr?.code !== "ENOENT") throw uErr;
    }
  }
}

async function withReleaseCutLock(repo, repoSlug, run, env, lockValue, fn) {
  try {
    createRepoVariable(repoSlug, "ZAN_RELEASE_CUT_LOCK", lockValue, run, repo, env);
  } catch (err) {
    if (/409|already exists/i.test(`${err.stderr || ""}\n${err.message || ""}`)) {
      throw new Error("Refusing concurrent release operation: ZAN_RELEASE_CUT_LOCK is already held. Wait for the active run, or if a process crashed verify no active build and delete ZAN_RELEASE_CUT_LOCK manually.");
    }
    throw err;
  }
  let lockReleaseError = null, primaryErr = null, value;
  try { value = await fn(); } catch (err) { primaryErr = err; }
  try {
    run("gh", ["variable", "delete", "ZAN_RELEASE_CUT_LOCK"], { cwd: repo, env });
  } catch (delErr) {
    lockReleaseError = delErr instanceof Error ? delErr.message : String(delErr);
  }
  if (primaryErr) {
    if (lockReleaseError) primaryErr.message = `${primaryErr.message} (WARNING: failed to release ZAN_RELEASE_CUT_LOCK: ${lockReleaseError})`;
    throw primaryErr;
  }
  return { value, lockReleaseError };
}

async function verifyArtifactHead200(r2BaseUrl, artifact, fetchImpl) {
  if (!artifact?.url) throw new Error("Artifact is missing url for R2 HEAD verification");
  if (!Number.isSafeInteger(artifact.size) || artifact.size <= 0) {
    throw new Error(`Artifact ${artifact.url} is missing positive integer size for R2 HEAD verification`);
  }
  const checks = [await verifyR2Head200(`${r2BaseUrl}/${artifact.url}`, fetchImpl, { expectedSize: artifact.size })];
  for (const d of artifact.deltas || []) {
    if (!d?.url) throw new Error("Delta artifact is missing url for R2 HEAD verification");
    if (!Number.isSafeInteger(d.size) || d.size <= 0) {
      throw new Error(`Delta ${d.url} is missing positive integer size for R2 HEAD verification`);
    }
    checks.push(await verifyR2Head200(`${r2BaseUrl}/${d.url}`, fetchImpl, { expectedSize: d.size }));
  }
  return checks;
}

async function uploadReleaseArtifactsToR2({
  repo, r2BaseUrl, files, run, runAsync, env, fetchImpl = fetch, existsSync = fs.existsSync, statSync = fs.statSync,
}) {
  const cleanEnv = stripSentryToken(env);
  const r2Auth = resolveR2UploadAuth({ env: cleanEnv, existsSync });
  if (!r2Auth) {
    throw new Error(
      "Missing R2 upload credentials: set CLOUDFLARE_ACCOUNT_ID and ZAN_ENGINE_CF_API_TOKEN (or CLOUDFLARE_API_TOKEN), or install wrangler in PATH.",
    );
  }
  if (r2Auth.method === "api") {
    const uploadArgs = [path.join(repo, "engine", "scripts", "upload-engine-r2.mjs"), "--r2-base-url", r2BaseUrl];
    for (const { localPath, r2Key } of files) uploadArgs.push("--file", `${localPath}:${r2Key}`);
    if (runAsync) await runAsync(process.execPath, uploadArgs, { cwd: repo, env: cleanEnv, captureOutput: false });
    else run(process.execPath, uploadArgs, { cwd: repo, env: cleanEnv });
    return "api";
  }
  await uploadEngineFilesWithWrangler(
    { files, wranglerBin: r2Auth.wranglerBin, allowOverwrite: false, bucket: r2Auth.bucket, r2BaseUrl },
    { run, fetchImpl, env: cleanEnv, statSync, verify: false, log: () => {} },
  );
  return "wrangler";
}

function listOpenPrs(repo, run, env = process.env, explicitSlug = "") {
  const slug = explicitSlug || detectGitHubRepoSlug(repo, env) || "AFK-surf/zan";
  const [owner, name] = slug.split("/");
  const prs = [];
  let cursor = null;
  for (let page = 0; page < 50; page++) {
    const args = ["api", "graphql", "-f", `query=${OPEN_PRS_GRAPHQL}`, "-f", `owner=${owner}`, "-f", `name=${name}`];
    if (cursor) args.push("-f", `cursor=${cursor}`);
    const payload = JSON.parse(run("gh", args, { cwd: repo, env }) || "{}");
    const conn = payload?.data?.repository?.pullRequests;
    if (!conn || !Array.isArray(conn.nodes)) throw new Error("Failed to paginate open PRs via GitHub GraphQL");
    for (const node of conn.nodes) {
      if (!node?.files || !Array.isArray(node.files.nodes)) {
        throw new Error(`Open PR #${node?.number ?? "?"} returned incomplete files list`);
      }
      if (node.files.pageInfo?.hasNextPage) {
        throw new Error(`Open PR #${node.number} has >100 changed files (truncated); inspect manually before cutting hosts`);
      }
      prs.push({
        number: node.number, title: node.title, headRefName: node.headRefName,
        isDraft: Boolean(node.isDraft), files: node.files.nodes.map((f) => ({ path: f.path })),
      });
    }
    if (!conn.pageInfo?.hasNextPage) return prs;
    cursor = conn.pageInfo.endCursor;
    if (!cursor) throw new Error("Open PR pagination reported hasNextPage without endCursor");
  }
  throw new Error("Open PR pagination exceeded 50 pages (fail-closed)");
}

function listOpenPrRedlineRuns(repo, repoSlug, run, env = process.env) {
  const [owner, name] = repoSlug.split("/");
  if (!owner || !name) throw new Error(`Invalid GitHub repository slug: ${JSON.stringify(repoSlug)}`);
  const nodes = [];
  let cursor = null;
  for (let page = 0; page < 50; page++) {
    const args = ["api", "graphql", "-f", `query=${OPEN_PR_REDLINE_RUNS_GRAPHQL}`, "-f", `owner=${owner}`, "-f", `name=${name}`];
    if (cursor) args.push("-f", `cursor=${cursor}`);
    const payload = JSON.parse(run("gh", args, { cwd: repo, env }) || "{}");
    if (Array.isArray(payload?.errors) && payload.errors.length > 0) {
      throw new Error(`GitHub GraphQL error: ${payload.errors.map((e) => e?.message || JSON.stringify(e)).join("; ")}`);
    }
    const conn = payload?.data?.repository?.pullRequests;
    if (!conn || !Array.isArray(conn.nodes)) {
      throw new Error("Failed to paginate open PR redline runs via GitHub GraphQL");
    }
    for (const node of conn.nodes) {
      if (node) nodes.push(node);
    }
    if (!conn.pageInfo?.hasNextPage) return nodes;
    cursor = conn.pageInfo.endCursor;
    if (!cursor) throw new Error("Open PR redline run pagination reported hasNextPage without endCursor");
  }
  throw new Error("Open PR redline run pagination exceeded 50 pages (fail-closed)");
}

export function selectFailedRedlineRuns(prNodes) {
  const seenRunIds = new Set();
  const candidates = [];
  for (const pr of prNodes || []) {
    const headOid = String(pr?.headRefOid || "").trim();
    const latestCommit = pr?.commits?.nodes?.[0]?.commit;
    if (!latestCommit) continue;
    const commitOid = String(latestCommit.oid || "").trim();
    if (headOid && commitOid && commitOid.toLowerCase() !== headOid.toLowerCase()) continue;
    const suites = Array.isArray(latestCommit?.checkSuites?.nodes) ? latestCommit.checkSuites.nodes : [];
    let latestRedline = null;
    for (const suite of suites) {
      const wfRun = suite?.workflowRun;
      const runId = Number(wfRun?.databaseId);
      if (!Number.isSafeInteger(runId) || runId <= 0) continue;
      if (wfRun?.workflow?.name !== PR_REDLINE_WORKFLOW_NAME) continue;
      if (wfRun?.event && wfRun.event !== "pull_request") continue;
      if (!latestRedline || runId > latestRedline.runId) {
        latestRedline = {
          runId,
          status: String(suite?.status || "").toUpperCase(),
          conclusion: String(suite?.conclusion || "").toUpperCase(),
        };
      }
    }
    if (!latestRedline) continue;
    if (latestRedline.status !== "COMPLETED" || latestRedline.conclusion !== "FAILURE") continue;
    if (seenRunIds.has(latestRedline.runId)) continue;
    seenRunIds.add(latestRedline.runId);
    candidates.push({
      prNumber: pr.number,
      title: String(pr?.title || ""),
      headRefOid: commitOid || headOid,
      isDraft: Boolean(pr?.isDraft),
      runId: latestRedline.runId,
    });
  }
  return candidates;
}

export function rerunFreezeBlockedRedlines(opts = {}, deps = {}) {
  const run = deps.run || defaultRun;
  const env = deps.env || process.env;
  const repo = path.resolve(opts.repo || defaultRepoDir());
  const repoSlug = opts.repoSlug || opts.githubRepo || detectGitHubRepoSlug(repo, env) || "AFK-surf/zan";
  const dryRun = Boolean(opts.dryRun);

  const prNodes = listOpenPrRedlineRuns(repo, repoSlug, run, env);
  const candidates = selectFailedRedlineRuns(prNodes);
  const triggered = [];
  const failed = [];
  const warnings = [];

  if (!dryRun) {
    for (const target of candidates) {
      try {
        run("gh", ["run", "rerun", String(target.runId), "--repo", repoSlug], { cwd: repo, env });
        triggered.push(target);
      } catch (err) {
        const error = err instanceof Error ? err.message : String(err);
        failed.push({ ...target, error });
        warnings.push(`Failed to rerun ${PR_REDLINE_WORKFLOW_NAME} for PR #${target.prNumber} (run ${target.runId}): ${error}`);
      }
    }
  }

  return {
    skipped: false,
    dryRun,
    repoSlug,
    workflowName: PR_REDLINE_WORKFLOW_NAME,
    candidates,
    triggered,
    failed,
    warnings,
  };
}

function assertSyncedWithRemoteMain(repo, run, env) {
  const headSha = String(run("git", ["-C", repo, "rev-parse", "HEAD"], { env }) || "").trim();
  const originMainSha = String(run("git", ["-C", repo, "rev-parse", "origin/main"], { env }) || "").trim();
  if (headSha !== originMainSha) {
    throw new Error(`Repository HEAD (${headSha.slice(0, 12)}) is not synced with origin/main (${originMainSha.slice(0, 12)})`);
  }
  const lsOut = String(run("git", ["-C", repo, "ls-remote", "origin", "refs/heads/main"], { env }) || "").trim();
  const remoteMainSha = lsOut.split(/\s+/)[0] || "";
  if (!/^[0-9a-f]{40}$/i.test(remoteMainSha)) {
    throw new Error(`Failed to resolve remote refs/heads/main via git ls-remote (got ${JSON.stringify(lsOut)})`);
  }
  if (headSha.toLowerCase() !== remoteMainSha.toLowerCase()) {
    throw new Error(`Local HEAD (${headSha.slice(0, 12)}) does not match live remote main (${remoteMainSha.slice(0, 12)}); pull first`);
  }
  return headSha;
}

const PRIORITY_TITLE_RE = /\[(P[01])\]/gi;
const PRIORITY_LABEL_RE = /^(?:\[?(P[01])\]?|priority[:/-](P[01]))$/i;
const OPEN_ISSUES_LIMIT = 200;
const RELEASE_BLOCKER_TITLE_RE = /\[P0\]|\bstop[- ]ship\b|\brelease[- ]blocker\b|(?<!non[- ])\bblocker\b/i;
const RELEASE_BLOCKER_LABEL_RE = /^(?:\[?p0\]?|priority[:/-]p0|release[- ]blocker|stop[- ]ship)$/i;
const RELEASE_COMMENT_BLOCKER_RE = /(?<![A-Za-z0-9])(?:stop[- ]ship|do\s+not\s+publish|release[- ]blocker)(?![A-Za-z0-9])/gi;
const RELEASE_COMMENT_LIFT_LINE_RE =
  /^STOP-SHIP(?:\s+IS)?\s+(?:LIFTED|CLEARED|RESOLVED)(?:\s*\(#\d+(?:\s*,\s*#\d+)*\))?\.?$/i;
const RELEASE_BRANCH_EXACT_RE = /^release\/(?:prepare-)?v?(\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?)$/i;
const RELEASE_BRANCH_ANY_VER_RE = /^release\/(?:.*\/)?(?:prepare-)?v?(\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?)(?![0-9A-Za-z.-])/i;
const PREP_PR_SEARCH_LIMIT = 50;
const PREP_PR_COMMENTS_PAGE_SIZE = 100;
const PREP_PR_COMMENTS_MAX_PAGES = 20;

function checkHumanGcloudAuth(run, env = process.env, { checkToken = true } = {}) {
  for (const key of FORBIDDEN_GCLOUD_ENV_VARS) {
    if (String(env[key] || "").trim()) {
      throw new Error(`Refusing gcloud credential override env var ${key} (human gcloud auth login only; no IAM/WIF/impersonation/tokens)`);
    }
  }
  const gcloudEnv = stripSentryToken(env);
  for (const key of FORBIDDEN_GCLOUD_ENV_VARS) delete gcloudEnv[key];

  let cfg = {};
  try {
    cfg = JSON.parse(String(run("gcloud", ["config", "list", "--format=json"], { env: gcloudEnv }) || "{}"));
  } catch (err) {
    throw new Error(`Failed to inspect gcloud config list: ${err.message}`);
  }
  const isSet = (v) => Boolean(String(v || "").trim() && String(v).trim() !== "(unset)");
  for (const prop of ["credential_file_override", "impersonate_service_account", "access_token_file"]) {
    if (isSet(cfg?.auth?.[prop])) {
      throw new Error(`Refusing gcloud config auth.${prop}=${cfg.auth[prop]} (human gcloud auth login only)`);
    }
  }

  let parsed;
  try {
    const raw = String(run("gcloud", ["auth", "list", "--filter=status:ACTIVE", "--format=json"], { env: gcloudEnv }) || "").trim();
    parsed = JSON.parse(raw || "[]");
  } catch (err) {
    throw new Error(`Active human gcloud login required for Windows GCP build. Run \`gcloud auth login\` manually. (${err.message})`);
  }
  if (!Array.isArray(parsed) || parsed.length !== 1) {
    throw new Error(
      `Expected exactly 1 active human gcloud account (found ${Array.isArray(parsed) ? parsed.length : 0}). Run \`gcloud auth login\` manually.`,
    );
  }
  const entry = parsed[0];
  const account = String(entry?.account || "").trim();
  if (!account || (entry.status && entry.status !== "ACTIVE")) {
    throw new Error("No active human gcloud account found. Run `gcloud auth login` manually.");
  }
  if (SERVICE_ACCOUNT_RE.test(account)) {
    throw new Error(`Refusing non-human gcloud identity "${account}" (IAM/WIF forbidden). Run \`gcloud auth login\` with a human account.`);
  }
  if (isSet(cfg?.core?.account) && String(cfg.core.account).trim() !== account) {
    throw new Error(`gcloud core.account (${cfg.core.account}) does not match active human account (${account})`);
  }
  if (checkToken) {
    try {
      const token = String(run("gcloud", ["auth", "print-access-token"], { env: gcloudEnv }) || "").trim();
      if (!token) {
        throw new Error("empty access token");
      }
    } catch {
      throw new Error(
        `Active gcloud OAuth token for "${account}" is expired or unavailable. Run \`gcloud auth login\` to refresh credentials.`,
      );
    }
  }
  return { account, gcloudEnv };
}

// The boot disks --keep-win-disk left on purpose: one per staged Windows run of this output directory.
function keptWinDisks(keepWinDisk, gcpConfig, outDir, reuseWinDisk = "") {
  const stagingRoot = path.join(outDir, ".staging");
  if (!keepWinDisk) return [];
  const staged = fs.existsSync(stagingRoot) ? fs.readdirSync(stagingRoot).filter((n) => n.startsWith("win-")) : [];
  return [...staged.map((n) => resourceNames(gcpConfig, n.slice(4)).bootDisk), ...(reuseWinDisk ? [reuseWinDisk] : [])];
}

async function auditZeroGcpResources(project, runAsync, env, keptDisks = []) {
  const cleanEnv = stripSentryToken(env);
  const remaining = {};
  for (const kind of ["instances", "disks", "routers"]) {
    const out = String(
      (await runAsync("gcloud", ["compute", kind, "list", `--project=${project}`, "--filter=name~^zan-", "--format=value(name)"], { env: cleanEnv })) || "",
    ).trim();
    remaining[kind] = out ? out.split(/\r?\n/).map((s) => s.trim()).filter(Boolean) : [];
  }
  const kept = remaining.disks.filter((d) => keptDisks.includes(d));
  remaining.disks = remaining.disks.filter((d) => !keptDisks.includes(d));
  return {
    project,
    keptDisks: kept,
    instances: remaining.instances.length,
    disks: remaining.disks.length,
    routers: remaining.routers.length,
    remaining,
    clean: remaining.instances.length === 0 && remaining.disks.length === 0 && remaining.routers.length === 0,
  };
}

function fetchRemoteBranchSha(repoSlug, branch, run, repo, env) {
  const payload = JSON.parse(
    run("gh", ["api", `repos/${repoSlug}/git/ref/heads/${encodeURIComponent(branch)}`], { cwd: repo, env }),
  );
  const sha = String(payload?.object?.sha || "").trim().toLowerCase();
  if (!/^[0-9a-f]{40}$/.test(sha)) {
    throw new Error(`Unable to resolve 40-char commit SHA for ${repoSlug}@${branch} (got ${JSON.stringify(payload?.object?.sha)})`);
  }
  return sha;
}

function fetchRemoteManifest(repoSlug, ref, run, repo, env) {
  const payload = JSON.parse(
    run("gh", ["api", `repos/${repoSlug}/contents/engine-manifest.json?ref=${encodeURIComponent(ref)}`], { cwd: repo, env }),
  );
  if (!payload?.content || payload.encoding !== "base64") {
    throw new Error(`Unable to decode remote engine-manifest.json at ${repoSlug}@${ref}`);
  }
  return JSON.parse(Buffer.from(payload.content.replace(/\s+/g, ""), "base64").toString("utf8"));
}

function listCandidateSnippets(outDir, version, platform) {
  const candidates = [];
  const promoted = path.join(outDir, `${version}-${platform}.manifest.json`);
  if (fs.existsSync(promoted)) candidates.push({ filePath: promoted, staged: false });
  const stagingRoot = path.join(outDir, ".staging");
  if (fs.existsSync(stagingRoot)) {
    const prefix = platform === "darwin-arm64" ? "mac-" : "win-";
    const entries = fs
      .readdirSync(stagingRoot, { withFileTypes: true })
      .filter((d) => d.isDirectory() && d.name.startsWith(prefix))
      .map((d) => path.join(stagingRoot, d.name, `${platform}.manifest.json`))
      .filter((p) => fs.existsSync(p))
      .sort((a, b) => fs.statSync(b).mtimeMs - fs.statSync(a).mtimeMs || b.localeCompare(a));
    for (const filePath of entries) candidates.push({ filePath, staged: true });
  }
  return candidates;
}

function computeTargetR2Keys({ engineVersion, platform, prevArtifactPath = "" }) {
  const ext = platform === "darwin-arm64" ? "tar.gz" : "zip";
  const keys = [`${engineVersion}/zan-engine-${engineVersion}-${platform}.${ext}`];
  const prevEngineVersion =
    platform === "darwin-arm64"
      ? inferPrevEngineVersion(prevArtifactPath)
      : inferPrevWinEngineVersion(prevArtifactPath);
  if (prevEngineVersion) {
    keys.push(`${engineVersion}/deltas/${platform}-from-${prevEngineVersion}.zdelta`);
  }
  return keys;
}

function computeNextVersionSuggestion(requestedVersion, manifestAppVersion) {
  const fromRequested = bumpPatchVersion(requestedVersion);
  const fromManifest =
    manifestAppVersion && SEMVER_RE.test(String(manifestAppVersion).trim())
      ? bumpPatchVersion(manifestAppVersion)
      : fromRequested;
  return compareSemverDesc(fromRequested, fromManifest) <= 0 ? fromRequested : fromManifest;
}

function findEligibleCandidateSnippets(repo, baseManifest, outDir, version, engineVersion, platform, targetGnProfile = "default", { env } = {}) {
  const cleanEnv = stripSentryToken(env || process.env);
  const eligible = [];
  for (const { filePath, staged } of listCandidateSnippets(outDir, version, platform)) {
    let snippet;
    try { snippet = readJsonFile(filePath); } catch { continue; }
    if (snippet?.platform !== platform) continue;
    if (typeof snippet?.url !== "string" || !snippet.url.startsWith(`${engineVersion}/`)) continue;
    if ((snippet?.build?.gnProfile || "default") !== targetGnProfile) continue;
    const candidate = structuredClone(baseManifest);
    candidate.artifacts = { ...(candidate.artifacts || {}), [platform]: snippet };
    if (checkRecord(repo, candidate, platform, { env: cleanEnv }).length > 0) continue;
    if (engineDrift(repo, snippet.build.zanCommit, "HEAD", platform, snippet.build.gnProfile || "default", { env: cleanEnv }).length > 0) continue;

    const objects = [
      { url: snippet.url, sha256: snippet.sha256, size: snippet.size },
      ...(snippet.deltas || []).map((d) => ({ url: d.url, sha256: d.sha256, size: d.size })),
    ];
    for (const obj of objects) {
      if (!Number.isSafeInteger(obj.size) || obj.size <= 0) {
        throw new Error(`Manifest snippet for ${platform} (${obj.url || filePath}) is missing positive integer size: ${JSON.stringify(obj.size)}`);
      }
    }
    eligible.push({ filePath, staged, snippet, objects });
  }
  return eligible;
}

async function probeR2KeyHead(r2BaseUrl, r2Key, fetchImpl = fetch) {
  const url = `${r2BaseUrl}/${r2Key}`;
  let res;
  try {
    res = await fetchImpl(url, { method: "HEAD", headers: { "Cache-Control": "no-cache" } });
  } catch (err) {
    const msg = err instanceof Error ? err.message : String(err);
    const wrapped = new Error(`Pre-build R2 HEAD probe failed for ${r2Key} (${url}): ${msg}`);
    wrapped.cause = err;
    throw wrapped;
  }
  await res.body?.cancel?.().catch(() => {});
  if (res.status === 404) {
    return { r2Key, url, exists: false, status: 404, contentLength: null };
  }
  if (res.status === 200) {
    const rawLen = res.headers?.get?.("content-length");
    const trimmed = rawLen === null || rawLen === undefined ? "" : String(rawLen).trim();
    const contentLength = /^\d+$/.test(trimmed) ? Number(trimmed) : null;
    return { r2Key, url, exists: true, status: 200, contentLength };
  }
  const err = new Error(`Pre-build R2 HEAD probe for ${r2Key} (${url}) returned unexpected HTTP ${res.status}`);
  err.httpStatus = res.status;
  throw err;
}

function selectResumableCandidate(candidates, probesByKey, platformExisting) {
  for (const cand of candidates) {
    const objByKey = new Map(cand.objects.map((o) => [o.url, o]));
    if (!cand.staged) {
      if (!cand.objects.every((o) => probesByKey.get(o.url)?.exists)) continue;
      if (!platformExisting.every((k) => objByKey.has(k))) {
        return { status: "conflict", candidate: cand, reason: "extra-remote-key" };
      }
      const badSize = cand.objects.find((o) => probesByKey.get(o.url).contentLength !== o.size);
      if (badSize) {
        return {
          status: "size-mismatch",
          candidate: cand,
          object: badSize,
          actualSize: probesByKey.get(badSize.url).contentLength,
        };
      }
      return { status: "matched", candidate: cand, presentObjects: cand.objects, missingObjects: [] };
    }

    const presentObjects = cand.objects.filter((o) => probesByKey.get(o.url)?.exists);
    if (presentObjects.length === 0) continue;
    if (!platformExisting.every((k) => objByKey.has(k))) {
      return { status: "conflict", candidate: cand, reason: "extra-remote-key" };
    }
    const badSize = presentObjects.find((o) => probesByKey.get(o.url).contentLength !== o.size);
    if (badSize) {
      return {
        status: "size-mismatch",
        candidate: cand,
        object: badSize,
        actualSize: probesByKey.get(badSize.url).contentLength,
      };
    }
    const missingObjects = cand.objects.filter((o) => !probesByKey.get(o.url)?.exists);
    return { status: "matched", candidate: cand, presentObjects, missingObjects };
  }
  return { status: "none", candidate: null, presentObjects: [], missingObjects: [] };
}

async function probePlatformCandidateKeys(r2BaseUrl, platform, keysToProbe, candidates, fetchImpl) {
  const probesByKey = new Map();
  for (const r2Key of keysToProbe) {
    let probe;
    try {
      probe = await probeR2KeyHead(r2BaseUrl, r2Key, fetchImpl);
    } catch (err) {
      const isStagedKey = candidates.some((c) => c.staged && c.objects.some((o) => o.url === r2Key));
      if (isStagedKey) {
        const detail = err.httpStatus
          ? `R2 HEAD liveness check failed for ${r2BaseUrl}/${r2Key}: HTTP ${err.httpStatus}`
          : err.message;
        throw new Error(
          `Staging verification incomplete for ${platform} (${r2Key}): ${detail}; retry verification instead of rebuilding`,
        );
      }
      throw err;
    }
    probesByKey.set(r2Key, probe);
  }
  return probesByKey;
}

async function checkPreBuildR2Conflicts({
  repo, manifest, version, engineVersion, outDir, r2BaseUrl, platformsToCut, prevPaths, targetGnProfileFor = () => "default", dryRun, fetchImpl, verifiedSha256Cache, env,
}) {
  const plannedRemoteKeys = [];
  const existingRemoteKeys = [];
  const conflictingRemoteKeys = [];
  const resumablePlatforms = [];

  for (const platform of platformsToCut) {
    const plannedKeys = computeTargetR2Keys({
      engineVersion,
      platform,
      prevArtifactPath: prevPaths[platform] || "",
    });
    for (const key of plannedKeys) {
      if (!plannedRemoteKeys.includes(key)) plannedRemoteKeys.push(key);
    }

    const candidates = findEligibleCandidateSnippets(repo, manifest, outDir, version, engineVersion, platform, targetGnProfileFor(platform), { env });
    const keysToProbe = [...plannedKeys];
    for (const cand of candidates) {
      for (const obj of cand.objects) {
        if (!keysToProbe.includes(obj.url)) keysToProbe.push(obj.url);
      }
    }

    const probesByKey = await probePlatformCandidateKeys(r2BaseUrl, platform, keysToProbe, candidates, fetchImpl);

    const platformExisting = keysToProbe.filter((k) => probesByKey.get(k)?.exists);
    for (const key of platformExisting) {
      if (!existingRemoteKeys.includes(key)) existingRemoteKeys.push(key);
    }
    if (platformExisting.length === 0) continue;

    const selection = selectResumableCandidate(candidates, probesByKey, platformExisting);
    if (selection.status === "matched") {
      if (!dryRun) {
        for (const obj of selection.presentObjects) {
          const fullUrl = `${r2BaseUrl}/${obj.url}`;
          const actual = await verifyObjectSha256(fullUrl, obj.sha256, fetchImpl);
          verifiedSha256Cache?.set(fullUrl, actual);
        }
      }
      resumablePlatforms.push(platform);
    } else {
      for (const key of platformExisting) {
        if (!conflictingRemoteKeys.includes(key)) conflictingRemoteKeys.push(key);
      }
    }
  }

  const wouldConflict = conflictingRemoteKeys.length > 0;
  const recommendedNextVersion = wouldConflict ? computeNextVersionSuggestion(version, manifest.appVersion) : null;
  return {
    plannedRemoteKeys,
    existingRemoteKeys,
    conflictingRemoteKeys,
    resumablePlatforms,
    wouldConflict,
    recommendedNextVersion,
  };
}

export async function verifyRemoteObjectIntegrity(r2BaseUrl, obj, fetchImpl, verifiedSha256Cache = null) {
  const fullUrl = `${r2BaseUrl}/${obj.url}`;
  const head = await verifyR2Head200(fullUrl, fetchImpl, { expectedSize: obj.size });
  const cached = verifiedSha256Cache?.get(fullUrl);
  if (cached !== obj.sha256) {
    const actual = await verifyObjectSha256(fullUrl, obj.sha256, fetchImpl);
    verifiedSha256Cache?.set(fullUrl, actual);
  }
  return head;
}

async function tryReuseVerifiedSnippet({
  repo, baseManifest, platform, version, engineVersion, outDir, r2BaseUrl, targetGnProfile = "default", winConfig = "", fetchImpl, run, runAsync, env, gcloudEnv, existsSync, statSync, verifiedSha256Cache = null, deferUpload = false, keptDisks = [],
}) {
  const promotedPath = path.join(outDir, `${version}-${platform}.manifest.json`);
  const candidates = findEligibleCandidateSnippets(repo, baseManifest, outDir, version, engineVersion, platform, targetGnProfile, { env });
  if (candidates.length === 0) return null;

  const keysToProbe = [];
  for (const cand of candidates) {
    for (const obj of cand.objects) {
      if (!keysToProbe.includes(obj.url)) keysToProbe.push(obj.url);
    }
  }
  const probesByKey = await probePlatformCandidateKeys(r2BaseUrl, platform, keysToProbe, candidates, fetchImpl);
  const existingKeys = keysToProbe.filter((k) => probesByKey.get(k)?.exists);
  if (existingKeys.length === 0) return null;

  const selection = selectResumableCandidate(candidates, probesByKey, existingKeys);
  if (selection.status === "size-mismatch") {
    const fullUrl = `${r2BaseUrl}/${selection.object.url}`;
    const actual = selection.actualSize === null || selection.actualSize === undefined ? "missing" : JSON.stringify(String(selection.actualSize));
    throw new Error(`R2 HEAD content-length mismatch for ${fullUrl}: got ${actual}, expected ${selection.object.size}`);
  }
  if (selection.status !== "matched") return null;

  const { filePath, staged, snippet } = selection.candidate;
  const headChecks = [];
  for (const obj of selection.presentObjects) {
    headChecks.push(await verifyRemoteObjectIntegrity(r2BaseUrl, obj, fetchImpl, verifiedSha256Cache));
  }

  if (!staged) {
    return { manifestPath: promotedPath, snippet, headChecks, reused: true, recoveredFromStaging: false };
  }

  const missing = selection.missingObjects;
  const backfillFiles = [];
  if (missing.length > 0) {
    for (const obj of missing) {
      const localPath = path.join(path.dirname(filePath), path.basename(obj.url));
      if (!fs.existsSync(localPath)) {
        throw new Error(`Partial R2 upload for ${platform}: ${obj.url} is missing on R2 and staged file ${localPath} is absent; manual recovery required`);
      }
      await verifyLocalFileIntegrity(localPath, obj.size, obj.sha256);
      backfillFiles.push({ localPath, r2Key: obj.url });
    }
    if (deferUpload) {
      return {
        deferred: true,
        reused: false,
        recoveredFromStaging: true,
        stagedMacManifest: filePath,
        snippet,
        files: backfillFiles,
        missing,
        headChecks,
        backfilled: missing.map((m) => m.url),
      };
    }
    await uploadReleaseArtifactsToR2({ repo, r2BaseUrl, files: backfillFiles, run, runAsync, env, fetchImpl, existsSync, statSync });
    for (const obj of missing) {
      headChecks.push(await verifyRemoteObjectIntegrity(r2BaseUrl, obj, fetchImpl, verifiedSha256Cache));
    }
  }

  if (platform === "win32-x64") {
    const gcpConfig = loadReleaseConfig(repo, winConfig);
    const audit = await auditZeroGcpResources(gcpConfig.project, runAsync || ((c, a, o) => Promise.resolve(run(c, a, o))), gcloudEnv, keptDisks);
    if (!audit.clean) {
      const err = new Error(`Refusing to promote staged win32-x64 snippet: leftover GCP resources ${JSON.stringify(audit.remaining)}`);
      err.cleanupAudit = audit;
      throw err;
    }
  }
  atomicWriteJson(promotedPath, snippet);
  return { manifestPath: promotedPath, snippet, headChecks, reused: true, recoveredFromStaging: true, backfilled: missing.map((m) => m.url) };
}

export function classifyPriorityIssues(issues) {
  const p0 = [];
  const p1 = [];
  for (const issue of issues || []) {
    if (!issue || typeof issue !== "object") continue;
    const title = String(issue.title || "");
    const rawLabels = Array.isArray(issue.labels) ? issue.labels : [];
    const labels = rawLabels
      .map((l) => (typeof l === "string" ? l : String(l?.name || "")))
      .filter(Boolean);
    let priority = "";
    for (const m of title.matchAll(PRIORITY_TITLE_RE)) {
      const tag = m[1].toUpperCase();
      if (tag === "P0") {
        priority = "P0";
        break;
      }
      if (tag === "P1") priority = "P1";
    }
    if (priority !== "P0") {
      for (const label of labels) {
        const lm = PRIORITY_LABEL_RE.exec(label.trim());
        if (!lm) continue;
        const tag = (lm[1] || lm[2] || "").toUpperCase();
        if (tag === "P0") {
          priority = "P0";
          break;
        }
        if (tag === "P1") priority = "P1";
      }
    }
    if (!priority) continue;
    const item = {
      number: issue.number,
      priority,
      title,
      labels,
      url: String(issue.url || ""),
    };
    if (priority === "P0") p0.push(item);
    else p1.push(item);
  }
  const byNumber = (a, b) => Number(a.number || 0) - Number(b.number || 0);
  p0.sort(byNumber);
  p1.sort(byNumber);
  return { p0, p1, total: p0.length + p1.length };
}

function listOpenPriorityIssues(repo, run, env = process.env, explicitSlug = "") {
  const slug = explicitSlug || detectGitHubRepoSlug(repo, env) || "AFK-surf/zan";
  const raw = run(
    "gh",
    ["issue", "list", "--repo", slug, "--state", "open", "--limit", String(OPEN_ISSUES_LIMIT), "--json", "number,title,labels,url"],
    { cwd: repo, env },
  );
  const parsed = JSON.parse(String(raw || "[]").trim() || "[]");
  if (!Array.isArray(parsed)) {
    throw new Error("Failed to list open GitHub issues: expected JSON array");
  }
  if (parsed.length >= OPEN_ISSUES_LIMIT) {
    throw new Error(
      `Open issue scan hit --limit ${OPEN_ISSUES_LIMIT} (truncated); inspect open [P0]/[P1] issues manually before cutting hosts`,
    );
  }
  return classifyPriorityIssues(parsed);
}

function escapeRegExp(str) {
  return String(str).replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
}

function normalizePositiveDecimalId(raw, errorPrefix) {
  let idStr = "";
  if (typeof raw === "number") {
    if (!Number.isSafeInteger(raw) || raw <= 0) {
      throw new Error(`${errorPrefix} (ID must be a positive safe integer or decimal string)`);
    }
    idStr = String(raw);
  } else if (typeof raw === "bigint") {
    if (raw <= 0n) {
      throw new Error(`${errorPrefix} (ID must be a positive integer)`);
    }
    idStr = raw.toString();
  } else {
    idStr = String(raw ?? "").trim();
  }
  if (!/^[1-9]\d*$/.test(idStr)) {
    throw new Error(`${errorPrefix} (ID must be a positive integer)`);
  }
  return idStr;
}

export function parseWaiverEntries(rawEntries, flagName = "--waive-issue") {
  if (rawEntries === undefined || rawEntries === null) return [];
  const list = Array.isArray(rawEntries) ? rawEntries : [rawEntries];
  const seen = new Set();
  const parsed = [];
  for (const item of list) {
    let rawId;
    let reason = "";
    if (item && typeof item === "object") {
      rawId = item.id;
      reason = String(item.reason ?? "").trim();
    } else {
      const text = String(item ?? "");
      const eq = text.indexOf("=");
      if (eq <= 0) {
        throw new Error(`Invalid ${flagName} ${JSON.stringify(item)} (expected <positive-id>=<reason>)`);
      }
      rawId = text.slice(0, eq).trim();
      reason = text.slice(eq + 1).trim();
    }
    const id = normalizePositiveDecimalId(rawId, `Invalid ${flagName} ${JSON.stringify(item)}`);
    if (!reason || /[\r\n]/.test(reason)) {
      throw new Error(`Invalid ${flagName} ${JSON.stringify(item)} (reason must be a non-empty single line)`);
    }
    if (seen.has(id)) {
      throw new Error(`Duplicate ${flagName} entry for #${id}`);
    }
    seen.add(id);
    parsed.push({ id, reason });
  }
  return parsed;
}

export function classifyReleaseBlockerIssues(issues) {
  const blockers = [];
  for (const issue of issues || []) {
    if (!issue || typeof issue !== "object" || issue.pull_request) continue;
    const title = String(issue.title || "");
    const rawLabels = Array.isArray(issue.labels) ? issue.labels : [];
    const labels = rawLabels
      .map((l) => (typeof l === "string" ? l : String(l?.name || "")))
      .filter(Boolean);
    const matchedBy = [];
    const titleMatch = RELEASE_BLOCKER_TITLE_RE.exec(title);
    if (titleMatch) matchedBy.push(`title:${titleMatch[0]}`);
    for (const label of labels) {
      if (RELEASE_BLOCKER_LABEL_RE.test(label.trim())) {
        matchedBy.push(`label:${label.trim()}`);
      }
    }
    if (matchedBy.length === 0) continue;
    blockers.push({
      number: Number(issue.number || 0),
      title,
      labels,
      url: String(issue.url || issue.html_url || ""),
      matchedBy,
    });
  }
  blockers.sort((a, b) => a.number - b.number);
  return blockers;
}

export function isPrepPrForVersion(pr, version) {
  if (!pr || typeof pr !== "object") return false;
  const number = Number(pr.number || 0);
  if (!Number.isSafeInteger(number) || number <= 0) return false;
  const normalized = normalizeVersion(version);
  const title = String(pr.title || "");
  const headRefName = String(pr.headRefName || pr.head?.ref || "").trim();

  const exactBranch = RELEASE_BRANCH_EXACT_RE.exec(headRefName);
  if (exactBranch) {
    return exactBranch[1].toLowerCase() === normalized.toLowerCase();
  }
  const anyReleaseBranch = RELEASE_BRANCH_ANY_VER_RE.exec(headRefName);
  if (anyReleaseBranch && anyReleaseBranch[1].toLowerCase() !== normalized.toLowerCase()) {
    return false;
  }

  const escaped = escapeRegExp(normalized);
  const titleRe = new RegExp(`\\bprepare\\s+(?:zan\\s+)?v?${escaped}(?![0-9A-Za-z.-])`, "i");
  return titleRe.test(title);
}

const ISO_8601_TIMESTAMP_RE = /^(\d{4})-(\d{2})-(\d{2})T(\d{2}):(\d{2}):(\d{2})(?:\.\d+)?(?:Z|([+-])(\d{2}):(\d{2}))$/;

function isValidIsoTimestamp(value) {
  if (typeof value !== "string") return false;
  const m = ISO_8601_TIMESTAMP_RE.exec(value);
  if (!m) return false;
  const year = Number(m[1]), month = Number(m[2]), day = Number(m[3]);
  const hour = Number(m[4]), min = Number(m[5]), sec = Number(m[6]);
  if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || min > 59 || sec > 59) return false;
  if (m[7] && (Number(m[8]) > 23 || Number(m[9]) > 59)) return false;
  const dt = new Date(Date.UTC(year, month - 1, day));
  return dt.getUTCFullYear() === year && dt.getUTCMonth() === month - 1 && dt.getUTCDate() === day && Number.isFinite(Date.parse(value));
}

function normalizePrepPrState(pr) {
  if (!pr || typeof pr !== "object" || typeof pr.state !== "string") return null;
  const rawState = pr.state.trim().toUpperCase();
  if (rawState === "OPEN") return "OPEN";
  if (rawState === "MERGED") return "MERGED";
  if (rawState === "CLOSED") {
    if (pr.merged === false) return "CLOSED";
    if (pr.merged === true) return "MERGED";
    if (pr.merged !== undefined) return null;
    const rawMergedAt = pr.merged_at !== undefined ? pr.merged_at : pr.mergedAt;
    if (rawMergedAt === undefined || rawMergedAt === null) return "CLOSED";
    if (isValidIsoTimestamp(rawMergedAt)) return "MERGED";
    return null;
  }
  return null;
}

function matchPrepPrsForVersion(prs, version) {
  const candidates = [];
  for (const pr of prs || []) {
    if (!isPrepPrForVersion(pr, version)) continue;
    const number = Number(pr.number);
    const state = normalizePrepPrState(pr);
    if (state === null) {
      throw new Error(
        `Invalid state for release prep PR #${number} matching v${normalizeVersion(version)}: state=${JSON.stringify(pr.state)}`,
      );
    }
    if (state === "CLOSED") continue;
    const title = String(pr.title || "");
    const headRefName = String(pr.headRefName || pr.head?.ref || "");
    candidates.push({ number, title, state, headRefName, url: String(pr.url || pr.html_url || "") });
  }
  candidates.sort((a, b) => a.number - b.number);
  return candidates;
}

export function findPrepPrForVersion(prs, version) {
  const matches = matchPrepPrsForVersion(prs, version);
  return matches.length === 1 ? matches[0] : null;
}

function isStructuredStopShipLiftLine(line) {
  const normalized = String(line || "")
    .replace(/^[\s#>*_`~✅✔\uFE0F-]+/, "")
    .replace(/[\s*_`~✅✔\uFE0F]+$/, "")
    .replace(/[*_`~]+/g, "")
    .trim();
  return RELEASE_COMMENT_LIFT_LINE_RE.test(normalized);
}

export function classifyPrepPrBlockerComments(comments) {
  const active = [];
  for (const comment of comments || []) {
    if (!comment || typeof comment !== "object") continue;
    const body = String(comment.body || "");
    if (!body.trim()) continue;
    const lines = body.split(/\r?\n/);
    const firstNonEmpty = lines.find((line) => line.trim().length > 0) || "";
    const matchedSignals = [];
    for (const line of lines) {
      const lineMatches = [...line.matchAll(RELEASE_COMMENT_BLOCKER_RE)].map((m) => m[0]);
      if (lineMatches.length === 0) continue;
      if (isStructuredStopShipLiftLine(line)) continue;
      matchedSignals.push(...lineMatches);
    }
    if (matchedSignals.length === 0) continue;
    const id = normalizePositiveDecimalId(comment.id, `Invalid comment ID ${JSON.stringify(comment.id)}`);
    active.push({
      id,
      author: String(comment.user?.login || comment.author?.login || ""),
      excerpt: firstNonEmpty.trim().slice(0, 140),
      url: String(comment.html_url || comment.url || ""),
      matchedSignals,
    });
  }
  active.sort((a, b) => (BigInt(a.id) < BigInt(b.id) ? -1 : BigInt(a.id) > BigInt(b.id) ? 1 : 0));
  return active;
}

export function formatOwnerDisclosureSummary({ waivedIssues = [], waivedComments = [], prepPr = null } = {}) {
  if (waivedIssues.length === 0 && waivedComments.length === 0) return null;
  const lines = ["OWNER DISCLOSURE SUMMARY"];
  for (const w of waivedIssues) {
    lines.push(`  - issue #${w.id}: ${w.reason}${w.title ? ` (${w.title})` : ""}`);
  }
  for (const w of waivedComments) {
    lines.push(`  - comment #${w.id}: ${w.reason}${prepPr ? ` (PR #${prepPr})` : ""}`);
  }
  return lines.join("\n");
}

export function evaluatePublishReleaseGate({
  issues = [],
  prepPr = null,
  prepPrComments = [],
  waiveIssues = [],
  waiveComments = [],
} = {}) {
  const parsedIssueWaivers = parseWaiverEntries(waiveIssues, "--waive-issue");
  const parsedCommentWaivers = parseWaiverEntries(waiveComments, "--waive-comment");
  const openBlockerIssues = classifyReleaseBlockerIssues(issues);
  const activeStopShipComments = classifyPrepPrBlockerComments(prepPrComments);

  const issueWaiverMap = new Map(parsedIssueWaivers.map((w) => [w.id, w.reason]));
  const commentWaiverMap = new Map(parsedCommentWaivers.map((w) => [w.id, w.reason]));
  const issueTitleMap = new Map(openBlockerIssues.map((i) => [String(i.number), i.title]));

  const unwaivedIssues = openBlockerIssues.filter((i) => !issueWaiverMap.has(String(i.number)));
  const unwaivedComments = activeStopShipComments.filter((c) => !commentWaiverMap.has(c.id));
  const waivedIssues = parsedIssueWaivers.map((w) => ({
    id: w.id,
    reason: w.reason,
    ...(issueTitleMap.has(w.id) ? { title: issueTitleMap.get(w.id) } : {}),
  }));
  const waivedComments = parsedCommentWaivers.map((w) => ({
    id: w.id,
    reason: w.reason,
  }));
  const ownerDisclosureSummary = formatOwnerDisclosureSummary({ waivedIssues, waivedComments, prepPr });

  return {
    ok: unwaivedIssues.length === 0 && unwaivedComments.length === 0,
    prepPr,
    openBlockerIssues,
    activeStopShipComments,
    unwaivedIssues,
    unwaivedComments,
    waivedIssues,
    waivedComments,
    ownerDisclosureSummary,
  };
}

function parseStrictJsonObject(raw, context) {
  const text = String(raw ?? "").trim();
  if (!text) {
    throw new Error(`Failed to ${context}: empty response from GitHub API`);
  }
  let parsed;
  try {
    parsed = JSON.parse(text);
  } catch (err) {
    throw new Error(`Failed to ${context}: invalid JSON (${err instanceof Error ? err.message : String(err)})`);
  }
  if (!parsed || typeof parsed !== "object" || Array.isArray(parsed)) {
    throw new Error(`Failed to ${context}: expected JSON object`);
  }
  return parsed;
}

function parseStrictJsonArray(raw, context) {
  const text = String(raw ?? "").trim();
  if (!text) {
    throw new Error(`Failed to ${context}: empty response from GitHub API`);
  }
  let parsed;
  try {
    parsed = JSON.parse(text);
  } catch (err) {
    throw new Error(`Failed to ${context}: invalid JSON (${err instanceof Error ? err.message : String(err)})`);
  }
  if (!Array.isArray(parsed)) {
    throw new Error(`Failed to ${context}: expected JSON array`);
  }
  return parsed;
}

function fetchOpenIssuesForReleaseGate(repo, repoSlug, run, env) {
  const raw = run(
    "gh",
    ["issue", "list", "--repo", repoSlug, "--state", "open", "--limit", String(OPEN_ISSUES_LIMIT), "--json", "number,title,labels,url"],
    { cwd: repo, env },
  );
  const parsed = parseStrictJsonArray(raw, "list open GitHub issues for publish gate");
  if (parsed.length >= OPEN_ISSUES_LIMIT) {
    throw new Error(
      `Refusing publish: open issue scan hit --limit ${OPEN_ISSUES_LIMIT} (truncated); resolve or narrow open issues before publishing`,
    );
  }
  return parsed;
}

function resolvePrepPrNumber(repo, repoSlug, targetVersion, explicitPrepPr, run, env) {
  if (explicitPrepPr) {
    const raw = run(
      "gh",
      ["api", `repos/${repoSlug}/pulls/${explicitPrepPr}`],
      { cwd: repo, env },
    );
    const pr = parseStrictJsonObject(raw, `verify --prep-pr #${explicitPrepPr}`);
    if (String(pr.number ?? "") !== explicitPrepPr || !pr.head || typeof pr.head.ref !== "string") {
      throw new Error(`Refusing publish for v${targetVersion}: --prep-pr #${explicitPrepPr} is not a valid pull request`);
    }
    if (!isPrepPrForVersion(pr, targetVersion)) {
      throw new Error(
        `Refusing publish for v${targetVersion}: --prep-pr #${explicitPrepPr} (${JSON.stringify(pr.title || "")}, head ${JSON.stringify(pr.head.ref)}) does not match target version ${targetVersion}`,
      );
    }
    const state = normalizePrepPrState(pr);
    if (state !== "OPEN" && state !== "MERGED") {
      throw new Error(
        `Refusing publish for v${targetVersion}: --prep-pr #${explicitPrepPr} is ${state === "CLOSED" ? "closed without merge" : `in invalid state ${JSON.stringify(pr.state)}`} (must be open or merged)`,
      );
    }
    return Number(explicitPrepPr);
  }
  const raw = run(
    "gh",
    [
      "pr", "list", "--repo", repoSlug, "--state", "all",
      "--search", targetVersion, "--limit", String(PREP_PR_SEARCH_LIMIT),
      "--json", "number,title,state,headRefName,url",
    ],
    { cwd: repo, env },
  );
  const parsed = parseStrictJsonArray(raw, `search prep PR for v${targetVersion}`);
  if (parsed.length >= PREP_PR_SEARCH_LIMIT) {
    throw new Error(
      `Refusing publish for v${targetVersion}: prep PR search hit --limit ${PREP_PR_SEARCH_LIMIT} (truncated); pass --prep-pr <num> explicitly`,
    );
  }
  const matches = matchPrepPrsForVersion(parsed, targetVersion);
  if (matches.length === 0) {
    throw new Error(
      `Refusing publish for v${targetVersion}: no release prep PR found matching v${targetVersion} (only open or merged PRs are eligible); pass --prep-pr <num> explicitly`,
    );
  }
  if (matches.length > 1) {
    throw new Error(
      `Refusing publish for v${targetVersion}: ambiguous release prep PRs matching v${targetVersion} (${matches.map((m) => `#${m.number}`).join(", ")}); pass --prep-pr <num> explicitly`,
    );
  }
  return matches[0].number;
}

function fetchPrepPrComments(repo, repoSlug, prepPr, run, env) {
  const all = [];
  for (let page = 1; page <= PREP_PR_COMMENTS_MAX_PAGES; page++) {
    const raw = run(
      "gh",
      ["api", `repos/${repoSlug}/issues/${prepPr}/comments?per_page=${PREP_PR_COMMENTS_PAGE_SIZE}&page=${page}`],
      { cwd: repo, env },
    );
    const items = parseStrictJsonArray(raw, `list comments on prep PR #${prepPr} (page ${page})`);
    all.push(...items);
    if (items.length < PREP_PR_COMMENTS_PAGE_SIZE) return all;
  }
  throw new Error(
    `Refusing publish: prep PR #${prepPr} comments exceeded ${PREP_PR_COMMENTS_MAX_PAGES * PREP_PR_COMMENTS_PAGE_SIZE} items (truncated)`,
  );
}

export async function runPlan(opts, deps = {}) {
  const run = deps.run || defaultRun;
  const env = stripSentryToken(deps.env || process.env);
  const repo = path.resolve(opts.repo || defaultRepoDir());
  const head = opts.head || "HEAD";
  const targetGnProfile = opts.gnProfile !== undefined ? normalizeGnProfile(opts.gnProfile) : null;
  const manifest = readJsonFile(path.join(repo, "engine-manifest.json"));
  const drifts = computePlatformDrifts(repo, manifest, head, targetGnProfile, { env });
  const { channel, blockedPlatforms, driftedPlatforms } = resolveChannel(drifts);
  const prs = classifyOpenPrs(listOpenPrs(repo, run, env, opts.githubRepo), ENGINE_INPUTS);
  const openPriorityIssues = listOpenPriorityIssues(repo, run, env, opts.githubRepo);
  const nextVersion = bumpPatchVersion(manifest.appVersion || "0.0.0");
  const profileFlag = targetGnProfile && targetGnProfile !== "default" ? ` --gn-profile ${targetGnProfile}` : "";

  const recommendedNextCommands =
    channel === "Blocked"
      ? [`# Fix invalid/unrecorded engine-manifest.json build record(s) for: ${blockedPlatforms.join(", ")}`]
      : channel === "UI-only"
        ? [`node scripts/release/release-cut.mjs prepare --version ${nextVersion} --update-manifest`]
        : [
            `node scripts/release/release-cut.mjs cut-hosts --version ${nextVersion}${profileFlag}`,
            ...(driftedPlatforms.includes("darwin-arm64") && driftedPlatforms.includes("win32-x64")
              ? [
                  `# Or overlap while awaiting human gcloud auth login: cut-hosts --version ${nextVersion}${profileFlag} --platform darwin-arm64, then --platform win32-x64`,
                ]
              : []),
            `node scripts/release/release-cut.mjs prepare --version ${nextVersion} --update-manifest`,
          ];

  return {
    command: "plan", repo, head,
    ...(targetGnProfile ? { gnProfile: targetGnProfile } : {}),
    currentAppVersion: manifest.appVersion, currentEngineVersion: manifest.engineVersion,
    channel, blockedPlatforms, driftedPlatforms, platforms: drifts, prs, openPriorityIssues, recommendedNextCommands,
  };
}

export async function runCutHosts(opts, deps = {}) {
  const run = deps.run || defaultRun;
  const runAsync = deps.runAsync || (deps.run ? (cmd, args, o) => Promise.resolve(run(cmd, args, o)) : defaultRunAsync);
  const fetchImpl = deps.fetchImpl || fetch;
  const getFreeBytes = deps.getFreeBytes || defaultGetFreeBytes;
  const env = deps.env || process.env;
  const cleanEnv = stripSentryToken(env);
  const homeDir = deps.homeDir || os.homedir();
  const nowSec = deps.nowSec || (() => Math.floor(Date.now() / 1000));
  const existsSync = deps.existsSync || fs.existsSync;
  const statSync = deps.statSync || fs.statSync;

  const version = normalizeVersion(opts.version);
  const targetPlatform = normalizeCutPlatform(opts.platform);
  const requestedGnProfile = opts.gnProfile === undefined ? null : normalizeGnProfile(opts.gnProfile);
  const explicitUploadSymbols = normalizeUploadSymbols(opts);
  const deadlineMinutes = normalizeDeadlineMinutes(opts.deadlineMinutes);
  if (opts.reuseWinDisk && !opts.keepWinDisk) {
    throw new Error("Refusing --reuse-win-disk without --keep-win-disk: a reused disk is only ever kept, and deleted by hand with --cleanup.");
  }
  const externalGithubCoordination = Boolean(opts.externalGithubCoordination);
  if (externalGithubCoordination) {
    if (!opts.skipFreeze || !String(opts.allowOpenEnginePrs || "").trim()) {
      throw new Error(
        "Refusing --external-github-coordination: requires both --skip-freeze and --allow-open-engine-prs <reason>.",
      );
    }
  }
  const repo = path.resolve(opts.repo || defaultRepoDir());
  const outDir = path.resolve(expandHome(opts.outDir || path.join(repo, "dist", "engine-host"), homeDir));
  const baselineDir = path.resolve(expandHome(opts.baselineDir || path.join(homeDir, ".cache", "zan-release-baselines"), homeDir));
  const minFreeGib = Number.isFinite(opts.minFreeGib) ? opts.minFreeGib : DEFAULT_MIN_FREE_GIB;
  if (minFreeGib < DEFAULT_MIN_FREE_GIB) {
    throw new Error(`Invalid --min-free-gib ${opts.minFreeGib}: must be >= ${DEFAULT_MIN_FREE_GIB} GiB`);
  }

  const dirty = String(run("git", ["-C", repo, "status", "--porcelain"], { env: cleanEnv }) || "").trim();
  if (dirty) throw new Error(`Refusing cut-hosts on dirty repository:\n${dirty}`);
  const headSha = assertSyncedWithRemoteMain(repo, run, cleanEnv);

  const freeGib = getFreeBytes(outDir) / 1024 ** 3;
  if (freeGib < minFreeGib) {
    throw new Error(`Insufficient free disk space at ${outDir}: ${freeGib.toFixed(1)} GiB available, require >= ${minFreeGib} GiB`);
  }

  const manifest = readJsonFile(path.join(repo, "engine-manifest.json"));
  const chromiumVersion = fs.readFileSync(path.join(repo, "engine", "VERSION"), "utf8").trim();
  const engineVersion = `${version}-m${chromiumVersion}`;
  const r2BaseUrl = (cleanEnv.ZAN_ENGINE_R2_BASE_URL || manifest.r2BaseUrl || DEFAULT_R2_BASE_URL).trim().replace(/\/+$/, "");
  const drifts = computePlatformDrifts(repo, manifest, "HEAD", requestedGnProfile, { env: cleanEnv });
  const effectiveGnProfile = (platform) => requestedGnProfile ?? (manifest.artifacts?.[platform]?.build?.gnProfile || "default");
  const shouldUploadSymbols = (platform) =>
    explicitUploadSymbols !== undefined ? explicitUploadSymbols : effectiveGnProfile(platform) === "release";
  const { channel, blockedPlatforms } = resolveChannel(drifts);
  if (channel === "Blocked") {
    throw new Error(`Refusing cut-hosts: engine-manifest.json has invalid/unrecorded build record(s) for ${blockedPlatforms.join(", ")}`);
  }
  const macHasDrift = drifts["darwin-arm64"].hasDrift;
  const winHasDrift = drifts["win32-x64"].hasDrift;

  if (channel === "UI-only") {
    return {
      command: "cut-hosts", version, engineVersion, platform: targetPlatform, channel: "UI-only", dryRun: Boolean(opts.dryRun),
      skipped: true, reason: "Both platforms have 0 engine drift; use `prepare --update-manifest` directly.",
    };
  }

  const needMac = (targetPlatform === "all" || targetPlatform === "darwin-arm64") && macHasDrift;
  const needWin = (targetPlatform === "all" || targetPlatform === "win32-x64") && winHasDrift;

  if (!needMac && !needWin) {
    return {
      command: "cut-hosts", version, engineVersion, platform: targetPlatform, channel: "Full-Host", dryRun: Boolean(opts.dryRun),
      skipped: true, reason: `${targetPlatform} has 0 engine drift; nothing to cut for --platform ${targetPlatform}.`,
    };
  }

  const macUploadSymbols = needMac && shouldUploadSymbols("darwin-arm64");
  const winUploadSymbols = needWin && shouldUploadSymbols("win32-x64");

  if (!externalGithubCoordination) {
    const prs = classifyOpenPrs(listOpenPrs(repo, run, cleanEnv, opts.githubRepo), ENGINE_INPUTS);
    if (prs.blocks_freeze.length > 0 && !String(opts.allowOpenEnginePrs || "").trim()) {
      const list = prs.blocks_freeze.map((p) => `#${p.number} (${p.title})`).join(", ");
      throw new Error(`Refusing cut-hosts with ${prs.blocks_freeze.length} untriaged ENGINE_INPUTS PR(s): ${list}. Pass --allow-open-engine-prs <reason> to override.`);
    }
  }

  let gcloudAccount = null;
  let gcloudEnv = cleanEnv;
  const winConfigPath = opts.winConfig ? path.resolve(opts.winConfig) : "";
  if (needWin) {
    const winCfg = loadReleaseConfig(repo, winConfigPath);
    if (effectiveGnProfile("win32-x64") === "release" && !String(winCfg.releaseSnapshot || "").trim()) {
      throw new Error(`Refusing cut-hosts for win32-x64 with --gn-profile release: ${winConfigPath || "engine/gcp/win-release.json"} "releaseSnapshot" is unset (release 档需要先用 gcp-win-release.mjs 烘 release 暖快照).`);
    }
    const auth = checkHumanGcloudAuth(run, cleanEnv);
    gcloudAccount = auth.account;
    gcloudEnv = auth.gcloudEnv;
  }

  const r2Auth = resolveR2UploadAuth({ env: cleanEnv, existsSync });
  if (!r2Auth) {
    throw new Error(
      "Missing R2 upload credentials: set CLOUDFLARE_ACCOUNT_ID and ZAN_ENGINE_CF_API_TOKEN (or CLOUDFLARE_API_TOKEN), or install wrangler in PATH.",
    );
  }

  const pionToolchain = requirePionc({
    repoDir: repo,
    env: cleanEnv,
    homeDir,
    ...(deps.isExecutable ? { isExecutable: deps.isExecutable } : {}),
  });
  const toolEnv = { ...cleanEnv, PIONC: pionToolchain.pionc, ...pionToolchain.envOverrides };
  const macBuildEnv = macUploadSymbols ? { ...toolEnv, SENTRY_AUTH_TOKEN: env.SENTRY_AUTH_TOKEN } : toolEnv;

  if (!opts.dryRun && (macUploadSymbols || winUploadSymbols)) {
    validateSentrySymbolEnv(env);
  }

  const baselines = discoverBaselines(baselineDir, { excludeEngineVersion: engineVersion });
  const prevMac = opts.prevMac ? path.resolve(expandHome(opts.prevMac, homeDir)) : baselines["darwin-arm64"][0]?.path || "";
  const prevWin = opts.prevWin ? path.resolve(expandHome(opts.prevWin, homeDir)) : baselines["win32-x64"][0]?.path || "";
  const freezeValue = `Cutting Zan ${version} hosts`;
  const macManifestPath = path.join(outDir, `${version}-darwin-arm64.manifest.json`);
  const winManifestPath = path.join(outDir, `${version}-win32-x64.manifest.json`);

  const platformsToProbe = [
    ...(macHasDrift ? ["darwin-arm64"] : []),
    ...(winHasDrift ? ["win32-x64"] : []),
  ];
  const verifiedSha256Cache = new Map();
  const preflight = await checkPreBuildR2Conflicts({
    repo,
    manifest,
    version,
    engineVersion,
    outDir,
    r2BaseUrl,
    platformsToCut: platformsToProbe,
    prevPaths: { "darwin-arm64": prevMac, "win32-x64": prevWin },
    targetGnProfileFor: effectiveGnProfile,
    dryRun: Boolean(opts.dryRun),
    fetchImpl,
    verifiedSha256Cache,
    env: cleanEnv,
  });

  if (opts.dryRun) {
    return {
      command: "cut-hosts", version, engineVersion, platform: targetPlatform, channel: "Full-Host", dryRun: true,
      freeGib: Number(freeGib.toFixed(1)), gcloudAccount, freezeValue: opts.skipFreeze ? null : freezeValue,
      externalGithubCoordination, r2UploadMethod: r2Auth.method,
      pionc: pionToolchain.pionc, pioncSource: pionToolchain.source,
      uploadSymbols: { "darwin-arm64": macUploadSymbols, "win32-x64": winUploadSymbols },
      sentryEnvReady: Boolean((env.SENTRY_AUTH_TOKEN || "").trim() && (env.SENTRY_ORG || "").trim() && (env.SENTRY_PROJECT || "").trim()),
      baselines, selectedPrev: { "darwin-arm64": prevMac || null, "win32-x64": prevWin || null },
      plannedRemoteKeys: preflight.plannedRemoteKeys,
      existingRemoteKeys: preflight.existingRemoteKeys,
      conflictingRemoteKeys: preflight.conflictingRemoteKeys,
      wouldConflict: preflight.wouldConflict,
      recommendedNextVersion: preflight.recommendedNextVersion,
      sha256Verified: false,
    };
  }

  if (preflight.wouldConflict) {
    const prevHints = [
      ...(macHasDrift ? [`--prev-mac ${prevMac || "<path-to-prev-mac-tarball>"}`] : []),
      ...(winHasDrift ? [`--prev-win ${prevWin || "<path-to-prev-win-zip>"}`] : []),
    ].join(" ");
    throw new Error(
      `Refusing cut-hosts for ${version} (${engineVersion}): target immutable R2 object(s) already exist on ${r2BaseUrl} with no matching local manifest to resume: ${preflight.conflictingRemoteKeys.join(", ")}. ` +
        `Use the next version instead (e.g. \`node scripts/release/release-cut.mjs cut-hosts --version ${preflight.recommendedNextVersion}${prevHints ? ` ${prevHints}` : ""}\`).`,
    );
  }

  fs.mkdirSync(outDir, { recursive: true });
  const repoSlug = opts.githubRepo || detectGitHubRepoSlug(repo, cleanEnv) || "AFK-surf/zan";
  let freezeSet = false;
  const outputs = {};

  const assertSnippetCommit = (platform, snippet) => {
    const actual = String(snippet?.build?.zanCommit || "").trim().toLowerCase();
    const expected = String(headSha || "").trim().toLowerCase();
    if (!actual || actual !== expected) {
      throw new Error(
        `Refusing ${platform} R2 upload/promote: manifest snippet build.zanCommit (${actual || "missing"}) does not match expected HEAD (${expected})`,
      );
    }
  };

  const uploadAndPromoteMac = async (staged) => {
    if (staged.recoveredFromStaging) {
      await uploadReleaseArtifactsToR2({ repo, r2BaseUrl, files: staged.files, run, runAsync, env: cleanEnv, fetchImpl, existsSync, statSync });
      const headChecks = [...staged.headChecks];
      for (const obj of staged.missing) {
        headChecks.push(await verifyRemoteObjectIntegrity(r2BaseUrl, obj, fetchImpl, verifiedSha256Cache));
      }
      atomicWriteJson(macManifestPath, staged.snippet);
      outputs["darwin-arm64"] = {
        manifestPath: macManifestPath,
        snippet: staged.snippet,
        headChecks,
        reused: true,
        recoveredFromStaging: true,
        backfilled: staged.backfilled,
      };
      return outputs["darwin-arm64"];
    }
    const { snippet: macSnippet, files: macFiles } = staged;
    assertSnippetCommit("darwin-arm64", macSnippet);
    await uploadReleaseArtifactsToR2({ repo, r2BaseUrl, files: macFiles, run, runAsync, env: cleanEnv, fetchImpl, existsSync, statSync });
    const headChecks = await verifyArtifactHead200(r2BaseUrl, macSnippet, fetchImpl);
    atomicWriteJson(macManifestPath, macSnippet);
    outputs["darwin-arm64"] = { manifestPath: macManifestPath, snippet: macSnippet, headChecks, reused: false };
    return outputs["darwin-arm64"];
  };

  const runMacPhase = async ({ deferUpload = false } = {}) => {
    const macGnProfile = effectiveGnProfile("darwin-arm64");
    const reused = await tryReuseVerifiedSnippet({
      repo, baseManifest: manifest, platform: "darwin-arm64", version, engineVersion, outDir,
      r2BaseUrl, targetGnProfile: macGnProfile, fetchImpl, run, runAsync, env: cleanEnv, gcloudEnv, existsSync, statSync, verifiedSha256Cache, deferUpload,
    });
    if (reused) {
      if (reused.deferred) return reused;
      outputs["darwin-arm64"] = reused;
      return reused;
    }
    const macStage = path.join(outDir, ".staging", `mac-${version}-${nowSec()}`);
    fs.mkdirSync(macStage, { recursive: true });
    const stagedMacManifest = path.join(macStage, "darwin-arm64.manifest.json");
    await runAsync(
      process.execPath,
      [
        path.join(repo, "engine", "scripts", "build-mac-host.mjs"),
        "--engine-version", engineVersion, "--out-dir", macStage, "--manifest-out", stagedMacManifest,
        "--expect-commit", headSha,
        ...(macGnProfile !== "default" ? ["--gn-profile", macGnProfile] : []),
        ...(opts.allowArgsChange ? ["--allow-args-change"] : []),
        ...(macUploadSymbols ? ["--upload-symbols"] : []),
        ...(prevMac ? ["--prev-tarball", prevMac] : []),
      ],
      { cwd: repo, env: macBuildEnv, captureOutput: false, logPrefix: "[mac]", logStream: deps.logStream },
    );
    const macSnippet = readJsonFile(stagedMacManifest);
    assertSnippetCommit("darwin-arm64", macSnippet);
    const macFiles = [
      { localPath: path.join(macStage, path.basename(macSnippet.url)), r2Key: macSnippet.url },
      ...(macSnippet.deltas || []).map((d) => ({
        localPath: path.join(macStage, path.basename(d.url)),
        r2Key: d.url,
      })),
    ];
    if (deferUpload) {
      return { deferred: true, reused: false, macStage, stagedMacManifest, snippet: macSnippet, files: macFiles };
    }
    return await uploadAndPromoteMac({ snippet: macSnippet, files: macFiles });
  };

  const runWinPhase = async () => {
    const gcpConfig = loadReleaseConfig(repo, winConfigPath);
    const winGnProfile = effectiveGnProfile("win32-x64");
    // --keep-win-disk: a retry that reuses a staged snippet expects the boot disks of this output directory's earlier Windows runs;
    // a fresh build expects its own boot disk only. Anything else left on GCP is still an error.
    const stagedRunDisks = () => keptWinDisks(opts.keepWinDisk, gcpConfig, outDir, opts.reuseWinDisk);
    let reused;
    try {
      reused = await tryReuseVerifiedSnippet({
        repo, baseManifest: manifest, platform: "win32-x64", version, engineVersion, outDir,
        r2BaseUrl, targetGnProfile: winGnProfile, winConfig: winConfigPath, fetchImpl, run, runAsync, env: cleanEnv, gcloudEnv, existsSync, statSync, verifiedSha256Cache,
        keptDisks: stagedRunDisks(),
      });
    } catch (err) {
      if (!err.cleanupAudit) {
        try { err.cleanupAudit = await auditZeroGcpResources(gcpConfig.project, runAsync, gcloudEnv, stagedRunDisks()); } catch (aErr) { err.cleanupAudit = { error: aErr.message, clean: false }; }
      }
      throw err;
    }
    if (reused) {
      outputs["win32-x64"] = reused;
      return reused;
    }
    const runId = `rel-${version.toLowerCase().replace(/[^a-z0-9-]+/g, "-")}-${nowSec()}`;
    const winStage = path.join(outDir, ".staging", `win-${runId}`);
    fs.mkdirSync(winStage, { recursive: true });
    const ownDisk = opts.keepWinDisk ? [opts.reuseWinDisk || resourceNames(gcpConfig, runId).bootDisk] : [];
    const winCleanEnv = { ...gcloudEnv, PIONC: pionToolchain.pionc, ...pionToolchain.envOverrides, ZAN_ENGINE_R2_BASE_URL: r2BaseUrl };
    const winBuildEnv = winUploadSymbols ? { ...winCleanEnv, SENTRY_AUTH_TOKEN: env.SENTRY_AUTH_TOKEN } : winCleanEnv;
    try {
      await runAsync(
        process.execPath,
        [
          path.join(repo, "engine", "scripts", "gcp-win-release.mjs"),
          "--engine-version", engineVersion, "--ref", headSha, "--run-id", runId, "--out-dir", winStage, "--upload-r2",
          ...(winConfigPath ? ["--config", winConfigPath] : []),
          ...(opts.noSpot ? ["--no-spot"] : []),
          ...(opts.machineTypes ? ["--machine-types", opts.machineTypes] : []),
          ...(winGnProfile !== "default" ? ["--gn-profile", winGnProfile] : []),
          ...(deadlineMinutes !== null ? ["--deadline-minutes", String(deadlineMinutes)] : []),
          ...(opts.keepWinDisk ? ["--keep-disk"] : []),
          ...(opts.reuseWinDisk ? ["--reuse-disk", opts.reuseWinDisk] : []),
          ...(winUploadSymbols ? ["--upload-symbols"] : []),
          ...(prevWin ? ["--prev-zip", prevWin] : []),
        ],
        { cwd: repo, env: winBuildEnv, captureOutput: false, logPrefix: "[win]", logStream: deps.logStream },
      );
      const winSnippet = readJsonFile(path.join(winStage, "win32-x64.manifest.json"));
      assertSnippetCommit("win32-x64", winSnippet);
      const headChecks = await verifyArtifactHead200(r2BaseUrl, winSnippet, fetchImpl);
      const audit = await auditZeroGcpResources(gcpConfig.project, runAsync, gcloudEnv, ownDisk);
      if (!audit.clean) throw new Error(`Post-build GCP audit found leftover resources: ${JSON.stringify(audit.remaining)}`);
      atomicWriteJson(winManifestPath, winSnippet);
      outputs["win32-x64"] = {
        manifestPath: winManifestPath, snippet: winSnippet, headChecks, runId, audit, reused: false,
        ...(audit.keptDisks.length > 0 ? { keptDisk: { name: audit.keptDisks[0], destroy: `node engine/scripts/gcp-win-release.mjs --cleanup --run-id ${runId} --out-dir ${winStage}${winConfigPath ? ` --config ${winConfigPath}` : ""}${opts.reuseWinDisk ? ` --reuse-disk ${opts.reuseWinDisk}` : ""}` } } : {}),
      };
      return outputs["win32-x64"];
    } catch (err) {
      let cleanupError = null, cleanupAudit;
      // --cleanup deletes the boot disk too, so with --keep-win-disk it is not run: gcp-win-release.mjs has already removed
      // everything but the disk, and the audit below reports whatever else is left.
      if (!opts.keepWinDisk) {
        try {
          await runAsync(
            process.execPath,
            [
              path.join(repo, "engine", "scripts", "gcp-win-release.mjs"),
              "--cleanup", "--run-id", runId, "--out-dir", winStage,
              ...(winConfigPath ? ["--config", winConfigPath] : []),
            ],
            { cwd: repo, env: winCleanEnv, captureOutput: false, logPrefix: "[win]", logStream: deps.logStream },
          );
        } catch (cErr) { cleanupError = cErr.message; }
      }
      try { cleanupAudit = await auditZeroGcpResources(gcpConfig.project, runAsync, gcloudEnv, ownDisk); } catch (aErr) { cleanupAudit = { error: aErr.message, clean: false }; }
      const wrapped = new Error(`Windows GCP phase failed (runId=${runId}); cleanup=${opts.keepWinDisk ? "skipped(--keep-win-disk)" : cleanupError ? `ERR(${cleanupError})` : "ok"}, audit=${JSON.stringify(cleanupAudit)}: ${err.message}`);
      wrapped.cleanupError = cleanupError;
      wrapped.cleanupAudit = cleanupAudit;
      throw wrapped;
    }
  };

  const executeCut = async () => {
    if (!opts.skipFreeze) {
      try {
        createRepoVariable(repoSlug, "ZAN_ENGINE_FREEZE", freezeValue, run, repo, cleanEnv);
      } catch (err) {
        if (!/409|already exists/i.test(`${err.stderr || ""}\n${err.message || ""}`)) throw err;
        const holder = readCurrentFreeze(repo, run, cleanEnv);
        if (!isVersionCutFreeze(holder, version)) {
          throw new Error(`Refusing cut-hosts: ZAN_ENGINE_FREEZE is already held by "${holder || "(unknown)"}" (cannot overwrite for Zan ${version})`);
        }
      }
      freezeSet = true;
      const postFreezeHeadSha = assertSyncedWithRemoteMain(repo, run, cleanEnv);
      if (postFreezeHeadSha.toLowerCase() !== headSha.toLowerCase()) {
        throw new Error(`Repository HEAD changed after freeze (${headSha.slice(0, 12)} -> ${postFreezeHeadSha.slice(0, 12)}); refusing cut-hosts`);
      }
    }

    if (needMac && needWin) {
      const logWriter = deps.logStream || process.stderr;
      const emitFailNow = (tag, err) => {
        const msg = err instanceof Error ? err.message : String(err);
        const firstLine = msg.split(/\r?\n/)[0] || msg;
        logWriter?.write?.(`[${tag}] FAILED: ${firstLine}\n`);
      };
      const [macRes, winRes] = await Promise.allSettled([
        runMacPhase({ deferUpload: true }).catch((err) => {
          emitFailNow("mac", err);
          throw err;
        }),
        runWinPhase().catch((err) => {
          emitFailNow("win", err);
          throw err;
        }),
      ]);
      if (macRes.status === "rejected" && winRes.status === "rejected") {
        const macErr = macRes.reason instanceof Error ? macRes.reason : new Error(String(macRes.reason));
        const winErr = winRes.reason instanceof Error ? winRes.reason : new Error(String(winRes.reason));
        const combined = new Error(`Parallel cut-hosts failed on both platforms (darwin-arm64: ${macErr.message}; win32-x64: ${winErr.message})`);
        combined.cleanupError = winErr.cleanupError;
        combined.cleanupAudit = winErr.cleanupAudit;
        combined.platformStatus = { "darwin-arm64": "failed", "win32-x64": "failed" };
        combined.errors = { "darwin-arm64": macErr, "win32-x64": winErr };
        throw combined;
      }
      if (winRes.status === "rejected") {
        const winErr = winRes.reason instanceof Error ? winRes.reason : new Error(String(winRes.reason));
        const macVal = macRes.value;
        const macDesc = macVal?.deferred
          ? `built and staged locally at ${macVal.stagedMacManifest} (R2 upload skipped)`
          : `succeeded and preserved at ${outputs["darwin-arm64"]?.manifestPath || macManifestPath}`;
        const wrapped = new Error(
          `Parallel cut-hosts partially failed (darwin-arm64: ${macDesc}; win32-x64: failed): ${winErr.message}`,
        );
        wrapped.cleanupError = winErr.cleanupError;
        wrapped.cleanupAudit = winErr.cleanupAudit;
        wrapped.platformStatus = { "darwin-arm64": macVal?.deferred ? "staged" : "succeeded", "win32-x64": "failed" };
        wrapped.artifacts = outputs;
        if (macVal?.deferred) wrapped.stagedMacManifest = macVal.stagedMacManifest;
        throw wrapped;
      }
      if (macRes.status === "rejected") {
        const macErr = macRes.reason instanceof Error ? macRes.reason : new Error(String(macRes.reason));
        const wrapped = new Error(
          `Parallel cut-hosts partially failed (darwin-arm64: failed; win32-x64: succeeded and preserved at ${outputs["win32-x64"]?.manifestPath || winManifestPath}): ${macErr.message}`,
        );
        wrapped.platformStatus = { "darwin-arm64": "failed", "win32-x64": "succeeded" };
        wrapped.artifacts = outputs;
        throw wrapped;
      }
      if (macRes.value?.deferred) {
        try {
          await uploadAndPromoteMac(macRes.value);
        } catch (uploadErr) {
          const macErr = uploadErr instanceof Error ? uploadErr : new Error(String(uploadErr));
          const wrapped = new Error(
            `Parallel cut-hosts partially failed (darwin-arm64: upload failed after build; win32-x64: succeeded and preserved at ${outputs["win32-x64"]?.manifestPath || winManifestPath}): ${macErr.message}`,
          );
          wrapped.platformStatus = { "darwin-arm64": "failed", "win32-x64": "succeeded" };
          wrapped.artifacts = outputs;
          throw wrapped;
        }
      }
      return;
    }

    if (needMac) {
      await runMacPhase();
      return;
    }

    if (needWin) {
      if (!macHasDrift) {
        if (drifts["darwin-arm64"].status !== "current") {
          throw new Error(`Refusing Windows-only GCP cut: darwin-arm64 status is "${drifts["darwin-arm64"].status}" (expected "current")`);
        }
        outputs["darwin-arm64"] = {
          verifiedExisting: true,
          headChecks: await verifyArtifactHead200(r2BaseUrl, manifest.artifacts["darwin-arm64"], fetchImpl),
        };
      } else {
        const reusedMac = await tryReuseVerifiedSnippet({
          repo, baseManifest: manifest, platform: "darwin-arm64", version, engineVersion, outDir,
          r2BaseUrl, targetGnProfile: effectiveGnProfile("darwin-arm64"), fetchImpl, run, runAsync, env: cleanEnv, gcloudEnv, existsSync, statSync, verifiedSha256Cache,
        });
        if (!reusedMac) {
          throw new Error(
            `Refusing --platform win32-x64 GCP cut: darwin-arm64 has engine drift and no verified ${version}-darwin-arm64.manifest.json exists in ${outDir}. Cut darwin-arm64 first or run --platform all.`,
          );
        }
        outputs["darwin-arm64"] = reusedMac;
      }
      await runWinPhase();
    }
  };

  let lockReleaseError = null;
  const lockValue = `cut-hosts:${version}:${targetPlatform}:${process.pid}`;
  if (externalGithubCoordination) {
    await withLocalReleaseCutLock(repo, lockValue, executeCut, {
      lockDir: deps.localLockDir,
      isPidAlive: deps.isPidAlive,
    });
  } else {
    ({ lockReleaseError } = await withReleaseCutLock(repo, repoSlug, run, cleanEnv, lockValue, executeCut));
  }

  return {
    command: "cut-hosts", version, engineVersion, platform: targetPlatform, channel: "Full-Host", dryRun: false,
    freeGib: Number(freeGib.toFixed(1)), gcloudAccount, freezeSet, lockReleaseError,
    externalGithubCoordination, r2UploadMethod: r2Auth.method,
    uploadSymbols: { "darwin-arm64": macUploadSymbols, "win32-x64": winUploadSymbols },
    baselines, artifacts: outputs,
  };
}

export async function runPrepare(opts, deps = {}) {
  const run = deps.run || defaultRun;
  const env = stripSentryToken(deps.env || process.env);
  const homeDir = deps.homeDir || os.homedir();

  const version = normalizeVersion(opts.version);
  const deferHost = opts.deferHost ? normalizePreparePlatformFlag(opts.deferHost, "--defer-host") : "";
  const allowProfileDowngrade = opts.allowProfileDowngrade
    ? normalizePreparePlatformFlag(opts.allowProfileDowngrade, "--allow-profile-downgrade")
    : "";
  if (deferHost && !opts.updateManifest) {
    throw new Error("--defer-host requires --update-manifest");
  }
  if (allowProfileDowngrade && !opts.updateManifest) {
    throw new Error("--allow-profile-downgrade requires --update-manifest");
  }
  const allowChannelMismatch = validateChannelMismatchReason(opts.allowChannelMismatch);
  const allowSizeGrowth = validateAllowSizeGrowth(opts.allowSizeGrowth);
  const repo = path.resolve(opts.repo || defaultRepoDir());
  const manifestPath = path.join(repo, "engine-manifest.json");
  const manifestDir = path.resolve(expandHome(opts.manifestDir || path.join(repo, "dist", "engine-host"), homeDir));
  const gitBaseManifest = JSON.parse(showAt(repo, "HEAD", "engine-manifest.json", { env }));
  const workManifest = readJsonFile(manifestPath);
  const chromiumVersion = fs.readFileSync(path.join(repo, "engine", "VERSION"), "utf8").trim();

  let mode = "UI-only";
  const updatedPlatforms = [];
  const deferredHosts = [];
  const profileDowngrades = [];
  let candidateManifest = null;
  let tmpManifestPath = "";

  if (opts.updateManifest) {
    if (deferHost) {
      const deferredSnipPath = path.join(manifestDir, `${version}-${deferHost}.manifest.json`);
      if (fs.existsSync(deferredSnipPath)) {
        throw new Error(
          `Refusing --defer-host ${deferHost}: manifest snippet ${deferredSnipPath} already exists (cannot both update and defer ${deferHost})`,
        );
      }
    }
    candidateManifest = structuredClone(workManifest);
    candidateManifest.appVersion = version;
    for (const platform of PLATFORMS) {
      const candidatePath = path.join(manifestDir, `${version}-${platform}.manifest.json`);
      if (fs.existsSync(candidatePath)) {
        const snippet = readJsonFile(candidatePath);
        if (snippet.platform && snippet.platform !== platform) {
          throw new Error(`Manifest snippet ${candidatePath} has platform=${snippet.platform}, expected ${platform}`);
        }
        const curProfile = workManifest?.artifacts?.[platform]?.build?.gnProfile || "default";
        const snipProfile = snippet?.build?.gnProfile || "default";
        if (curProfile === "release" && snipProfile === "default") {
          if (allowProfileDowngrade === platform) {
            profileDowngrades.push(platform);
          } else {
            throw new Error(
              `Refusing to downgrade ${platform} gnProfile (${curProfile} -> ${snipProfile}) from ${candidatePath}: pass --allow-profile-downgrade ${platform} if this downgrade is intentional`,
            );
          }
        }
        candidateManifest.artifacts = candidateManifest.artifacts || {};
        candidateManifest.artifacts[platform] = snippet;
        updatedPlatforms.push(platform);
      }
    }
    if (deferHost && (updatedPlatforms.length === 0 || updatedPlatforms.includes(deferHost))) {
      throw new Error(
        `Refusing --defer-host ${deferHost}: at least one other platform must have a new host snippet in ${manifestDir}`,
      );
    }
    if (deferHost) {
      if (JSON.stringify(candidateManifest.artifacts?.[deferHost]) !== JSON.stringify(gitBaseManifest.artifacts?.[deferHost])) {
        throw new Error(
          `Refusing --defer-host ${deferHost}: working tree engine-manifest.json already differs from HEAD for ${deferHost}`,
        );
      }
      const targetPrefix = `${version}-m${chromiumVersion}/`;
      for (const platform of updatedPlatforms) {
        const nextArt = candidateManifest.artifacts?.[platform];
        const baseArt = gitBaseManifest.artifacts?.[platform];
        if (!nextArt?.sha256 || nextArt.sha256 === baseArt?.sha256) {
          throw new Error(
            `Refusing --defer-host ${deferHost}: updated platform ${platform} has the same sha256 as HEAD`,
          );
        }
        if (typeof nextArt.url !== "string" || !nextArt.url.startsWith(targetPrefix)) {
          throw new Error(
            `Refusing --defer-host ${deferHost}: updated platform ${platform} url (${JSON.stringify(nextArt.url)}) must start with "${targetPrefix}"`,
          );
        }
      }
    }
    if (updatedPlatforms.length > 0) {
      mode = "Full-Host";
      candidateManifest.engineVersion = `${version}-m${chromiumVersion}`;
    }

    const gitExecEnv = !env.PATH && process.env.PATH ? { ...env, PATH: process.env.PATH } : env;
    const resolveRefSha = (ref) => {
      try {
        return String(
          execFileSync("git", ["-C", repo, "rev-parse", "--verify", "--quiet", `${ref}^{commit}`], {
            encoding: "utf8",
            stdio: ["ignore", "pipe", "ignore"],
            env: gitExecEnv,
          }) || "",
        ).trim();
      } catch {
        return "";
      }
    };
    const isAncestor = (ancestorRef, descendantRef) => {
      try {
        execFileSync("git", ["-C", repo, "merge-base", "--is-ancestor", ancestorRef, descendantRef], {
          encoding: "utf8",
          stdio: ["ignore", "ignore", "ignore"],
          env: gitExecEnv,
        });
        return true;
      } catch {
        return false;
      }
    };
    const headCommitSha = resolveRefSha("HEAD");
    const lsOut = String(run("git", ["-C", repo, "ls-remote", "origin", "refs/heads/main"], { env }) || "").trim();
    const remoteMainSha = lsOut.split(/\s+/)[0] || "";
    if (!/^[0-9a-f]{40}$/i.test(remoteMainSha)) {
      throw new Error(`Failed to resolve remote refs/heads/main via git ls-remote (got ${JSON.stringify(lsOut)})`);
    }
    const originMainNotAncestor = Boolean(headCommitSha && !isAncestor(remoteMainSha, headCommitSha));
    const originMainRefAvailable = Boolean(originMainNotAncestor && resolveRefSha(remoteMainSha));

    const allProblems = [];
    if (originMainNotAncestor) {
      allProblems.push(
        `origin/main: prepare branch HEAD (${headCommitSha.slice(0, 12)}) is not based on latest origin/main (${remoteMainSha.slice(0, 12)}); fetch and rebase/merge origin/main first`,
      );
    }
    for (const platform of PLATFORMS) {
      const recProblems = checkRecord(repo, candidateManifest, platform, { env });
      const rebindProblems = checkRebinding(gitBaseManifest, candidateManifest, platform);
      for (const p of [...recProblems, ...rebindProblems]) allProblems.push(`${platform}.${p.field}: ${p.detail}`);
      if (recProblems.length === 0) {
        const build = candidateManifest.artifacts[platform].build;
        const gnProfile = build.gnProfile || "default";
        const drift = engineDrift(repo, build.zanCommit, "HEAD", platform, gnProfile, { env });
        const originDrift = originMainRefAvailable
          ? engineDrift(repo, build.zanCommit, remoteMainSha, platform, gnProfile, { env })
          : [];
        if (platform === deferHost) {
          deferredHosts.push({
            platform,
            zanCommit: build.zanCommit,
            gnProfile,
            driftFiles: originDrift.length > 0 ? [...new Set([...drift, ...originDrift])] : drift,
          });
        } else {
          if (drift.length > 0) {
            allProblems.push(`${platform}.engineDrift: ${drift.length} unbuilt file(s): ${drift.join(", ")}`);
          }
          if (originDrift.length > 0) {
            allProblems.push(
              `${platform}.originMainEngineDrift: origin/main (${remoteMainSha.slice(0, 12)}) has advanced past HEAD (${headCommitSha.slice(0, 12)}) with ${originDrift.length} unbuilt file(s): ${originDrift.join(", ")}`,
            );
          }
        }
      }
    }
    if (allProblems.length > 0) {
      throw new Error(`Manifest validation failed (refusing to write engine-manifest.json):\n  - ${allProblems.join("\n  - ")}`);
    }

    tmpManifestPath = path.join(os.tmpdir(), `zan-candidate-manifest-${process.pid}-${Date.now()}.json`);
    fs.writeFileSync(tmpManifestPath, `${JSON.stringify(candidateManifest, null, 2)}\n`, "utf8");
  }

  try {
    const changelogScript = path.join(path.dirname(fileURLToPath(import.meta.url)), "check-changelog-drift.mjs");
    const clArgs = [changelogScript, "--repo", repo, "--version", version];
    if (tmpManifestPath) clArgs.push("--manifest", tmpManifestPath);
    run(process.execPath, clArgs, { cwd: repo, env });

    const siteChangelogPath = path.join(repo, "site", "public", "changelog", "index.html");
    if (!fs.existsSync(siteChangelogPath)) throw new Error(`Missing website changelog: ${siteChangelogPath}`);
    if (!fs.readFileSync(siteChangelogPath, "utf8").includes(`id="v${version}"`)) {
      throw new Error(`Website changelog drift: ${siteChangelogPath} is missing entry id="v${version}"`);
    }

    if (candidateManifest && !opts.dryRun) {
      atomicWriteJson(manifestPath, candidateManifest);
    }
  } finally {
    if (tmpManifestPath) fs.rmSync(tmpManifestPath, { force: true });
  }

  let freezeCleared = false;
  let freezePreserved = null;
  let publishLock = null;
  let publishLockSet = false;
  let publishLockPlanned = null;
  let lockReleaseError = null;
  let dryRunDispatched = false;
  let rerunBlocked = null;

  if (opts.dispatchDryRun) {
    const repoSlug = opts.githubRepo || detectGitHubRepoSlug(repo, env) || "AFK-surf/zan";

    const activeById = new Map();
    for (const st of ACTIVE_RUN_STATUSES) {
      const payload = JSON.parse(
        run("gh", ["api", `repos/${repoSlug}/actions/workflows/${RELEASE_WORKFLOW}/runs?status=${st}&per_page=100`], { cwd: repo, env }) || "{}",
      );
      for (const r of payload.workflow_runs || []) activeById.set(r.id, r);
    }
    const active = [...activeById.values()];
    if (active.length > 0) {
      const desc = active.map((r) => `#${r.id} (${r.status}: ${r.display_title || r.event})`).join(", ");
      throw new Error(
        `Refusing --dispatch-dry-run: active release.yml run(s) detected: ${desc}. Wait for completion or cancel manually (never auto-cancels).`,
      );
    }

    if (opts.dryRun) {
      const candidateSha = fetchRemoteBranchSha(repoSlug, "main", run, repo, env);
      const remoteManifest = fetchRemoteManifest(repoSlug, candidateSha, run, repo, env);
      if (remoteManifest?.appVersion !== version) {
        throw new Error(
          `Refusing --dispatch-dry-run: remote ${repoSlug}@main engine-manifest.json appVersion is "${remoteManifest?.appVersion}", expected "${version}" (merge release PR first; ZAN_ENGINE_FREEZE preserved)`,
        );
      }
      const publishLockValue = `v${version}@${candidateSha}`;
      const existingPublishLock = readRepoVariable(repo, "ZAN_RELEASE_PUBLISH_LOCK", run, env);
      assertPublishLockCompatible(existingPublishLock, version);
      publishLockPlanned = publishLockValue;

      if (opts.noRerunBlocked) {
        rerunBlocked = {
          skipped: true, reason: "disabled by --no-rerun-blocked", dryRun: true,
          repoSlug, workflowName: PR_REDLINE_WORKFLOW_NAME, candidates: [], triggered: [], failed: [], warnings: [],
        };
      } else {
        try {
          const currentFreeze = readCurrentFreeze(repo, run, env);
          if (isVersionCutFreeze(currentFreeze, version)) {
            rerunBlocked = rerunFreezeBlockedRedlines({ repo, repoSlug, dryRun: true }, { run, env });
          } else if (currentFreeze) {
            freezePreserved = currentFreeze;
          }
        } catch (err) {
          const msg = err instanceof Error ? err.message : String(err);
          rerunBlocked = {
            skipped: false, dryRun: true, repoSlug, workflowName: PR_REDLINE_WORKFLOW_NAME,
            candidates: [], triggered: [], failed: [],
            warnings: [`Failed to discover freeze-blocked PR redline runs: ${msg}`],
            error: msg,
          };
        }
      }
    } else {
      let candidateSha = "";
      ({ lockReleaseError } = await withReleaseCutLock(repo, repoSlug, run, env, `prepare:${version}:${process.pid}`, () => {
        candidateSha = fetchRemoteBranchSha(repoSlug, "main", run, repo, env);
        const remoteManifest = fetchRemoteManifest(repoSlug, candidateSha, run, repo, env);
        if (remoteManifest?.appVersion !== version) {
          throw new Error(
            `Refusing --dispatch-dry-run: remote ${repoSlug}@main engine-manifest.json appVersion is "${remoteManifest?.appVersion}", expected "${version}" (merge release PR first; ZAN_ENGINE_FREEZE preserved)`,
          );
        }
        const publishLockValue = `v${version}@${candidateSha}`;
        const existingPublishLock = readRepoVariable(repo, "ZAN_RELEASE_PUBLISH_LOCK", run, env);
        assertPublishLockCompatible(existingPublishLock, version);
        if (existingPublishLock === publishLockValue) {
          publishLock = publishLockValue;
          publishLockSet = false;
        } else if (!existingPublishLock) {
          try {
            createRepoVariable(repoSlug, "ZAN_RELEASE_PUBLISH_LOCK", publishLockValue, run, repo, env);
          } catch (err) {
            if (/409|already exists/i.test(`${err.stderr || ""}\n${err.message || ""}`)) {
              const raced = readRepoVariable(repo, "ZAN_RELEASE_PUBLISH_LOCK", run, env);
              assertPublishLockCompatible(raced, version);
              if (raced !== publishLockValue) {
                run("gh", ["variable", "set", "ZAN_RELEASE_PUBLISH_LOCK", "--body", publishLockValue], { cwd: repo, env });
              }
            } else {
              throw err;
            }
          }
          publishLock = publishLockValue;
          publishLockSet = true;
        } else {
          run("gh", ["variable", "set", "ZAN_RELEASE_PUBLISH_LOCK", "--body", publishLockValue], { cwd: repo, env });
          publishLock = publishLockValue;
          publishLockSet = true;
        }

        const currentFreeze = readCurrentFreeze(repo, run, env);
        if (isVersionCutFreeze(currentFreeze, version)) {
          run("gh", ["variable", "delete", "ZAN_ENGINE_FREEZE"], { cwd: repo, env });
          freezeCleared = true;
        } else if (currentFreeze) {
          freezePreserved = currentFreeze;
        }
      }));
      if (freezeCleared) {
        if (opts.noRerunBlocked) {
          rerunBlocked = {
            skipped: true, reason: "disabled by --no-rerun-blocked", dryRun: false,
            repoSlug, workflowName: PR_REDLINE_WORKFLOW_NAME, candidates: [], triggered: [], failed: [], warnings: [],
          };
        } else {
          try {
            rerunBlocked = rerunFreezeBlockedRedlines({ repo, repoSlug, dryRun: false }, { run, env });
          } catch (err) {
            const msg = err instanceof Error ? err.message : String(err);
            rerunBlocked = {
              skipped: false, dryRun: false, repoSlug, workflowName: PR_REDLINE_WORKFLOW_NAME,
              candidates: [], triggered: [], failed: [],
              warnings: [`Failed to discover freeze-blocked PR redline runs: ${msg}`],
              error: msg,
            };
          }
        }
      }
      try {
        run("gh", buildReleaseDispatchArgs({ publishRelease: false, expectedSha: candidateSha, allowChannelMismatch, allowSizeGrowth }), { cwd: repo, env });
      } catch (dispatchErr) {
        const stateParts = [
          `ZAN_RELEASE_PUBLISH_LOCK=${publishLock || "(unset)"}`,
          `freezeCleared=${freezeCleared}`,
        ];
        if (lockReleaseError) {
          dispatchErr.lockReleaseError = lockReleaseError;
          stateParts.push(`WARNING: failed to release ZAN_RELEASE_CUT_LOCK: ${lockReleaseError}`);
        }
        const recovery =
          `Recovery: check \`gh run list -R ${repoSlug} --workflow ${RELEASE_WORKFLOW} --limit 5\` first; ` +
          `if no dry-run was created, re-run \`node scripts/release/release-cut.mjs prepare --version ${version} --dispatch-dry-run\` ` +
          `or clear manually with \`gh variable delete ZAN_RELEASE_PUBLISH_LOCK -R ${repoSlug}\`.`;
        dispatchErr.message = `${dispatchErr.message} (${stateParts.join(", ")}. ${recovery})`;
        throw dispatchErr;
      }
      dryRunDispatched = true;
    }
  }

  return {
    command: "prepare", version, mode, dryRun: Boolean(opts.dryRun),
    manifestUpdated: Boolean(candidateManifest && !opts.dryRun), updatedPlatforms,
    ...(deferredHosts.length > 0 ? { deferredHosts } : {}),
    ...(profileDowngrades.length > 0 ? { profileDowngrades } : {}),
    changelogVerified: true, siteChangelogVerified: true,
    freezeCleared, freezePreserved, publishLock, publishLockSet,
    ...(publishLockPlanned ? { publishLockPlanned } : {}),
    lockReleaseError, dryRunDispatched, allowChannelMismatch: allowChannelMismatch || null,
    allowSizeGrowth: allowSizeGrowth || null,
    ...(rerunBlocked ? { rerunBlocked } : {}),
  };
}

export async function runPublish(opts, deps = {}) {
  if (opts.dryRun) {
    throw new Error("`publish` does not accept --dry-run (omit --confirm-publish for read-only verification)");
  }
  const run = deps.run || defaultRun;
  const env = stripSentryToken(deps.env || process.env);
  const repo = path.resolve(opts.repo || defaultRepoDir());
  const runId = String(opts.runId || "").trim();
  if (!/^\d+$/.test(runId)) throw new Error(`Invalid --run-id ${JSON.stringify(opts.runId)} (expected numeric run ID)`);
  const allowChannelMismatch = validateChannelMismatchReason(opts.allowChannelMismatch);
  const allowSizeGrowth = validateAllowSizeGrowth(opts.allowSizeGrowth);
  const rolloutPercent = parseRolloutPercent(opts.rolloutPercent);
  const explicitPrepPr = opts.prepPr !== undefined && opts.prepPr !== null && String(opts.prepPr).trim() !== ""
    ? String(opts.prepPr).trim()
    : "";
  if (explicitPrepPr && !/^[1-9]\d*$/.test(explicitPrepPr)) {
    throw new Error(`Invalid --prep-pr ${JSON.stringify(opts.prepPr)} (expected positive integer PR number)`);
  }
  const waiveIssues = parseWaiverEntries(opts.waiveIssues, "--waive-issue");
  const waiveComments = parseWaiverEntries(opts.waiveComments, "--waive-comment");

  const repoSlug = opts.githubRepo || detectGitHubRepoSlug(repo, env) || "AFK-surf/zan";
  const runData = JSON.parse(run("gh", ["api", `repos/${repoSlug}/actions/runs/${runId}`], { cwd: repo, env }));
  if (runData.path !== RELEASE_WORKFLOW_PATH) {
    throw new Error(`Refusing run ${runId}: workflow path is "${runData.path}", expected "${RELEASE_WORKFLOW_PATH}"`);
  }
  if (runData.head_repository?.full_name !== repoSlug) {
    throw new Error(`Refusing run ${runId}: head_repository "${runData.head_repository?.full_name ?? ""}" != "${repoSlug}"`);
  }
  if (runData.head_branch !== "main") throw new Error(`Refusing run ${runId}: head_branch is "${runData.head_branch}", expected "main"`);
  if (runData.event !== "workflow_dispatch") throw new Error(`Refusing run ${runId}: event is "${runData.event}", expected "workflow_dispatch"`);
  if (runData.status !== "completed" || runData.conclusion !== "success") {
    throw new Error(`Refusing run ${runId}: status=${runData.status}, conclusion=${runData.conclusion} (must be completed/success)`);
  }

  const attempt = runData.run_attempt;
  if (!Number.isSafeInteger(attempt) || attempt < 1) throw new Error(`Refusing run ${runId}: invalid run_attempt=${runData.run_attempt}`);

  const jobsData = JSON.parse(
    run("gh", ["api", `repos/${repoSlug}/actions/runs/${runId}/attempts/${attempt}/jobs?per_page=100`], { cwd: repo, env }),
  );
  const jobs = Array.isArray(jobsData?.jobs) ? jobsData.jobs : [];
  const findExactJob = (name) => {
    const matches = jobs.filter((j) => j.name === name);
    return matches.length === 1 ? matches[0] : null;
  };

  const publishJob = findExactJob(PUBLISH_JOB_NAME);
  if (!publishJob || publishJob.conclusion !== "skipped") {
    throw new Error(`Refusing run ${runId}: job "${PUBLISH_JOB_NAME}" must exist with conclusion "skipped" (got "${publishJob?.conclusion ?? "missing"}")`);
  }

  const updaterJob = findExactJob(UPDATER_JOB_NAME);
  if (!updaterJob || updaterJob.conclusion !== "success") {
    throw new Error(`Refusing run ${runId}: job "${UPDATER_JOB_NAME}" did not succeed`);
  }

  const macJob = findExactJob(MAC_JOB_NAME);
  if (!macJob || macJob.conclusion !== "success") {
    throw new Error(`Refusing run ${runId}: job "${MAC_JOB_NAME}" did not succeed`);
  }
  for (const stepName of MAC_REQUIRED_STEPS) {
    const st = (macJob.steps || []).find((s) => s.name === stepName);
    if (!st || st.conclusion !== "success") {
      throw new Error(`Refusing run ${runId}: macOS signing/notarization step "${stepName}" did not succeed`);
    }
  }

  const winJob = findExactJob(WIN_JOB_NAME);
  const winSignStep = (winJob?.steps || []).find((s) => s.name === WIN_SIGN_VERIFY_STEP);
  if (!winJob || winJob.conclusion !== "success" || !winSignStep || winSignStep.conclusion !== "success") {
    throw new Error(`Refusing run ${runId}: Windows Authenticode signing step ("${WIN_SIGN_VERIFY_STEP}") did not succeed (require_win_signing=true is mandatory)`);
  }

  const artifactsData = JSON.parse(
    run("gh", ["api", `repos/${repoSlug}/actions/runs/${runId}/artifacts?per_page=100`], { cwd: repo, env }),
  );
  const wantMac = `zan-release-darwin-arm64-attempt-${attempt}`;
  const wantWin = `zan-release-win32-x64-attempt-${attempt}`;
  const allArts = Array.isArray(artifactsData?.artifacts) ? artifactsData.artifacts : [];
  const artifacts = [wantMac, wantWin].map((name) => {
    const a = allArts.find((x) => x.name === name && !x.expired);
    if (!a) throw new Error(`Refusing run ${runId}: missing unexpired artifact "${name}"`);
    if (!/^sha256:[0-9a-f]{64}$/.test(a.digest || "")) {
      throw new Error(`Refusing run ${runId}: artifact "${name}" has missing/invalid sha256 digest (${JSON.stringify(a.digest)})`);
    }
    return { name: a.name, sizeBytes: a.size_in_bytes, digest: a.digest };
  });

  const runManifest = fetchRemoteManifest(repoSlug, runData.head_sha, run, repo, env);
  const targetVersion = normalizeVersion(runManifest?.appVersion);
  let tagRef = null;
  try {
    tagRef = JSON.parse(run("gh", ["api", `repos/${repoSlug}/git/ref/tags/v${targetVersion}`], { cwd: repo, env }) || "null");
  } catch (err) {
    if (!/not found|404/i.test(`${err.stderr || ""}\n${err.message || ""}`)) throw err;
  }
  if (tagRef) {
    const tagSha = String(tagRef?.object?.sha || "");
    if (tagSha && tagSha.toLowerCase() === String(runData.head_sha || "").toLowerCase()) {
      throw new Error(
        `Refusing run ${runId}: tag v${targetVersion} already exists on ${repoSlug} at same commit ${tagSha.slice(0, 12)} (likely tag succeeded before R2 publish failed — inspect existing publish run to recover)`,
      );
    }
    throw new Error(
      `Refusing run ${runId}: tag v${targetVersion} already exists on ${repoSlug} (commit ${tagSha.slice(0, 12) || "unknown"} conflicts with ${String(runData.head_sha || "").slice(0, 12)})`,
    );
  }

  const openIssues = fetchOpenIssuesForReleaseGate(repo, repoSlug, run, env);
  const prepPrNumber = resolvePrepPrNumber(repo, repoSlug, targetVersion, explicitPrepPr, run, env);
  const prepPrComments = prepPrNumber !== null ? fetchPrepPrComments(repo, repoSlug, prepPrNumber, run, env) : [];
  const releaseGate = evaluatePublishReleaseGate({
    issues: openIssues,
    prepPr: prepPrNumber,
    prepPrComments,
    waiveIssues,
    waiveComments,
  });
  if (!releaseGate.ok) {
    const reasons = [];
    for (const issue of releaseGate.unwaivedIssues) {
      reasons.push(`open blocker issue #${issue.number}: ${issue.title} (waive with --waive-issue ${issue.number}=<reason>)`);
    }
    for (const comment of releaseGate.unwaivedComments) {
      reasons.push(
        `active STOP-SHIP comment #${comment.id} on PR #${prepPrNumber}: ${comment.excerpt} (waive with --waive-comment ${comment.id}=<reason>)`,
      );
    }
    throw new Error(`Refusing publish for v${targetVersion} (run ${runId}):\n  - ${reasons.join("\n  - ")}`);
  }

  const extendedSmokeGate = await verifyExtendedSmokeGate(
    {
      candidateEngineVersion: runManifest?.engineVersion,
      extendedSmokeRunId: opts.extendedSmokeRunId,
      expectedHeadSha: runData.head_sha,
      repoSlug,
      repo,
    },
    { run, fetchImpl: deps.fetchImpl || fetch, env },
  );

  if (!opts.confirmPublish) {
    return {
      command: "publish", runId, attempt, repoSlug, targetVersion, headSha: runData.head_sha || null,
      verified: true, verificationScope: "metadata_only",
      confirmed: false, dispatched: false, published: false, gcloudRevoked: false, rolloutPercent, artifacts,
      releaseGate, extendedSmokeGate, ownerDisclosureSummary: releaseGate.ownerDisclosureSummary,
      message: "Dry-run metadata verified (four-file sidecar verification runs inside release.yml). Re-run with --confirm-publish after owner approval or under ADR-018 when all gates pass.",
    };
  }

  // Validate gcloud account BEFORE dispatching so auth errors never mask an already-dispatched publish.
  // Skip live access-token probe because revoking an already-expired OAuth credential should not block publish.
  let gcloudTarget = null;
  if (opts.revokeGcloud) {
    gcloudTarget = checkHumanGcloudAuth(run, env, { checkToken: false });
  }

  run(
    "gh",
    buildReleaseDispatchArgs({
      publishRelease: true,
      reuseRunId: runId,
      allowChannelMismatch,
      allowSizeGrowth,
      rolloutPercent,
      extendedSmokeRunId: extendedSmokeGate.runId || opts.extendedSmokeRunId || "",
    }),
    { cwd: repo, env },
  );

  let gcloudRevoked = false;
  let revokedAccount = null;
  let revokeError = null;
  if (gcloudTarget) {
    try {
      run("gcloud", ["auth", "revoke", gcloudTarget.account, "--quiet"], { cwd: repo, env: gcloudTarget.gcloudEnv });
      gcloudRevoked = true;
      revokedAccount = gcloudTarget.account;
    } catch (err) {
      revokeError = err.message;
    }
  }

  return {
    command: "publish", runId, attempt, repoSlug, targetVersion, headSha: runData.head_sha || null,
    verified: true, verificationScope: "metadata_only",
    confirmed: true, dispatched: true, published: false,
    allowChannelMismatch: allowChannelMismatch || null, allowSizeGrowth: allowSizeGrowth || null, rolloutPercent,
    gcloudRevoked, revokedAccount, revokeError, artifacts,
    releaseGate, extendedSmokeGate, ownerDisclosureSummary: releaseGate.ownerDisclosureSummary,
  };
}

export function parseCliArgs(argv) {
  const [subcommand, ...rest] = argv;
  if (!subcommand || subcommand === "-h" || subcommand === "--help") return { subcommand: "help", opts: {} };
  const allowed = ALLOWED_FLAGS[subcommand];
  if (!allowed) throw new Error(`Unknown subcommand: ${subcommand} (expected plan | cut-hosts | prepare | publish)`);

  const opts = {
    repo: "", head: "HEAD", version: "", platform: undefined, outDir: "", prevMac: "", prevWin: "", baselineDir: "",
    minFreeGib: DEFAULT_MIN_FREE_GIB, allowOpenEnginePrs: "", allowArgsChange: false, gnProfile: undefined,
    uploadSymbols: undefined,
    deadlineMinutes: null, noSpot: false, machineTypes: "", winConfig: "", skipFreeze: false, keepWinDisk: false, reuseWinDisk: "",
    externalGithubCoordination: false, dryRun: false,
    manifestDir: "", updateManifest: false, deferHost: "", allowProfileDowngrade: "", dispatchDryRun: false, noRerunBlocked: false, runId: "", allowChannelMismatch: "", allowSizeGrowth: "",
    prepPr: "", waiveIssues: [], waiveComments: [],
    extendedSmokeRunId: "",
    confirmPublish: false, revokeGcloud: false, json: false,
  };
  const valueFlags = new Map([
    ["--repo", "repo"], ["--head", "head"], ["--version", "version"], ["--platform", "platform"], ["--out-dir", "outDir"],
    ["--prev-mac", "prevMac"], ["--prev-win", "prevWin"], ["--baseline-dir", "baselineDir"],
    ["--min-free-gib", "minFreeGib"], ["--allow-open-engine-prs", "allowOpenEnginePrs"],
    ["--gn-profile", "gnProfile"], ["--deadline-minutes", "deadlineMinutes"], ["--reuse-win-disk", "reuseWinDisk"],
    ["--manifest-dir", "manifestDir"], ["--defer-host", "deferHost"], ["--allow-profile-downgrade", "allowProfileDowngrade"],
    ["--run-id", "runId"], ["--allow-channel-mismatch", "allowChannelMismatch"], ["--allow-size-growth", "allowSizeGrowth"], ["--rollout-percent", "rolloutPercent"],
    ["--prep-pr", "prepPr"],
    ["--extended-smoke-run-id", "extendedSmokeRunId"],
    ["--machine-types", "machineTypes"], ["--win-config", "winConfig"],
  ]);
  const repeatableValueFlags = new Map([
    ["--waive-issue", "waiveIssues"],
    ["--waive-comment", "waiveComments"],
  ]);
  const boolFlags = new Map([
    ["--allow-args-change", "allowArgsChange"],
    ["--no-spot", "noSpot"],
    ["--skip-freeze", "skipFreeze"], ["--external-github-coordination", "externalGithubCoordination"], ["--keep-win-disk", "keepWinDisk"],
    ["--dry-run", "dryRun"], ["--update-manifest", "updateManifest"],
    ["--dispatch-dry-run", "dispatchDryRun"], ["--no-rerun-blocked", "noRerunBlocked"], ["--confirm-publish", "confirmPublish"],
    ["--revoke-gcloud", "revokeGcloud"], ["--json", "json"],
  ]);

  let sawUploadSymbols = false;
  let sawNoUploadSymbols = false;

  for (let i = 0; i < rest.length; i++) {
    const arg = rest[i];
    const eq = arg.indexOf("=");
    const flagName = eq > 0 ? arg.slice(0, eq) : arg;
    if (!allowed.has(flagName)) throw new Error(`Argument ${flagName} is not allowed for subcommand "${subcommand}"`);
    if (arg === "--upload-symbols") {
      sawUploadSymbols = true;
    } else if (arg === "--no-upload-symbols") {
      sawNoUploadSymbols = true;
    } else if (boolFlags.has(arg)) {
      opts[boolFlags.get(arg)] = true;
    } else if (repeatableValueFlags.has(arg)) {
      if (i + 1 >= rest.length || rest[i + 1].startsWith("--")) {
        throw new Error(`${arg} requires a value`);
      }
      opts[repeatableValueFlags.get(arg)].push(rest[++i]);
    } else if (eq > 0 && repeatableValueFlags.has(flagName)) {
      opts[repeatableValueFlags.get(flagName)].push(arg.slice(eq + 1));
    } else if (valueFlags.has(arg)) {
      if (i + 1 >= rest.length || rest[i + 1].startsWith("--")) {
        throw new Error(`${arg} requires a value`);
      }
      const key = valueFlags.get(arg);
      const val = rest[++i];
      if (key === "platform") opts[key] = normalizeCutPlatform(val);
      else if (key === "gnProfile") opts[key] = normalizeGnProfile(val);
      else if (key === "deadlineMinutes") opts[key] = normalizeDeadlineMinutes(val);
      else if (key === "deferHost") opts[key] = normalizePreparePlatformFlag(val, "--defer-host");
      else if (key === "allowProfileDowngrade") opts[key] = normalizePreparePlatformFlag(val, "--allow-profile-downgrade");
      else opts[key] = key === "minFreeGib" ? Number(val) : val;
    } else if (eq > 0 && valueFlags.has(flagName)) {
      const key = valueFlags.get(flagName);
      const val = arg.slice(eq + 1);
      if (key === "platform") opts[key] = normalizeCutPlatform(val);
      else if (key === "gnProfile") opts[key] = normalizeGnProfile(val);
      else if (key === "deadlineMinutes") opts[key] = normalizeDeadlineMinutes(val);
      else if (key === "deferHost") opts[key] = normalizePreparePlatformFlag(val, "--defer-host");
      else if (key === "allowProfileDowngrade") opts[key] = normalizePreparePlatformFlag(val, "--allow-profile-downgrade");
      else opts[key] = key === "minFreeGib" ? Number(val) : val;
    } else {
      throw new Error(`Unknown argument: ${arg}`);
    }
  }
  if (sawUploadSymbols && sawNoUploadSymbols) {
    throw new Error("Cannot specify both --upload-symbols and --no-upload-symbols");
  }
  if (sawUploadSymbols) opts.uploadSymbols = true;
  else if (sawNoUploadSymbols) opts.uploadSymbols = false;
  if (subcommand === "cut-hosts" && opts.platform === undefined) {
    opts.platform = "all";
  }
  return { subcommand, opts };
}

function formatHuman(result) {
  if (result.command === "plan") {
    const p0 = result.openPriorityIssues?.p0 || [];
    const p1 = result.openPriorityIssues?.p1 || [];
    const issueLines = [
      `  Open P0/P1 issues: P0=${p0.length}, P1=${p1.length}`,
      ...[...p0, ...p1].map((i) => `    - [${i.priority}] #${i.number}: ${i.title}${i.url ? ` (${i.url})` : ""}`),
    ];
    return [
      `Release Plan (channel=${result.channel}, current=${result.currentAppVersion}, engine=${result.currentEngineVersion})`,
      `  darwin-arm64: ${result.platforms["darwin-arm64"].status} (${result.platforms["darwin-arm64"].drift.length} drift file(s))`,
      `  win32-x64:    ${result.platforms["win32-x64"].status} (${result.platforms["win32-x64"].drift.length} drift file(s))`,
      `  Open PRs: blocks_freeze=${result.prs.blocks_freeze.length}, release_critical=${result.prs.release_critical.length}, parallel_safe=${result.prs.parallel_safe.length}`,
      ...issueLines,
      "  Next:", ...result.recommendedNextCommands.map((c) => `    ${c}`),
    ].join("\n");
  }
  if (result.command === "publish") {
    const lines = [
      `Publish Check (run_id=${result.runId}, attempt=${result.attempt}, version=${result.targetVersion}, dispatched=${result.dispatched}, published=${result.published})`,
      ...result.artifacts.map((a) => `  artifact: ${a.name} (${a.sizeBytes} bytes, digest=${a.digest})`),
    ];
    if (result.extendedSmokeGate?.reason) lines.push(`  extended_smoke gate: ${result.extendedSmokeGate.reason}`);
    if (result.ownerDisclosureSummary) lines.push(result.ownerDisclosureSummary);
    if (result.revokeError) lines.push(`  WARNING: gcloud auth revoke failed after dispatch: ${result.revokeError}`);
    if (result.message) lines.push(`  ${result.message}`);
    return lines.join("\n");
  }
  const body = JSON.stringify(result, null, 2);
  const notes = [];
  if (result.command === "prepare" && Array.isArray(result.deferredHosts) && result.deferredHosts.length > 0) {
    notes.push(
      `NOTE: CHANGELOG 必须用 \`node scripts/release/check-changelog-drift.mjs --emit-post-cut\` 列出该平台（${result.deferredHosts.map((d) => d.platform).join(", ")}）未编入的引擎提交`,
    );
  }
  if (result.command === "prepare" && result.publishLockPlanned) {
    notes.push(`Publish window lock (dry-run): would set ZAN_RELEASE_PUBLISH_LOCK=${result.publishLockPlanned}`);
  }
  if (result.command === "prepare" && result.rerunBlocked) {
    const rb = result.rerunBlocked;
    if (rb.skipped) {
      notes.push(`Unfreeze redline rerun: skipped (${rb.reason})`);
    } else if (rb.error) {
      notes.push(`WARNING: unfreeze redline rerun discovery failed: ${rb.error}`);
    } else if (rb.dryRun) {
      if (rb.candidates.length === 0) {
        notes.push(`Unfreeze redline rerun (dry-run): 0 failed "${rb.workflowName}" run(s) on open PRs`);
      } else {
        const list = rb.candidates.map((c) => `PR #${c.prNumber} (run ${c.runId})`).join(", ");
        notes.push(`Unfreeze redline rerun (dry-run): would rerun ${rb.candidates.length} "${rb.workflowName}" run(s): ${list}`);
      }
    } else if (rb.candidates.length === 0) {
      notes.push(`Unfreeze redline rerun: 0 failed "${rb.workflowName}" run(s) on open PRs`);
    } else {
      const triggeredList = rb.triggered.map((c) => `PR #${c.prNumber} (run ${c.runId})`).join(", ");
      notes.push(
        `Unfreeze redline rerun: triggered ${rb.triggered.length}/${rb.candidates.length} "${rb.workflowName}" run(s)${triggeredList ? `: ${triggeredList}` : ""}`,
      );
      for (const f of rb.failed) {
        notes.push(`WARNING: failed to rerun "${rb.workflowName}" for PR #${f.prNumber} (run ${f.runId}): ${f.error}`);
      }
    }
  }
  if (result.lockReleaseError) notes.push(`WARNING: failed to release ZAN_RELEASE_CUT_LOCK: ${result.lockReleaseError}`);
  return notes.length > 0 ? `${body}\n${notes.join("\n")}` : body;
}

export async function main(argv = process.argv.slice(2), deps = {}) {
  const log = deps.log || console.log;
  const { subcommand, opts } = parseCliArgs(argv);
  if (subcommand === "help") {
    log(
      "Usage: node scripts/release/release-cut.mjs <plan|cut-hosts|prepare|publish> [options]\n" +
        "  plan      [--repo PATH] [--head REV] [--gn-profile default|release] [--json]\n" +
        "  cut-hosts --version X.Y.Z [--platform all|darwin-arm64|win32-x64] [--out-dir DIR] [--prev-mac PATH] [--prev-win PATH]\n" +
        "            [--baseline-dir DIR] [--min-free-gib 40] [--allow-open-engine-prs REASON] [--allow-args-change]\n" +
        "            [--gn-profile default|release] [--upload-symbols | --no-upload-symbols] [--deadline-minutes N]\n" +
        "            [--no-spot] [--machine-types LIST] [--win-config PATH] [--skip-freeze]\n" +
        "            [--external-github-coordination] [--keep-win-disk [--reuse-win-disk DISK]] [--dry-run] [--json]\n" +
        "  prepare   --version X.Y.Z [--manifest-dir DIR] [--update-manifest] [--defer-host darwin-arm64|win32-x64]\n" +
        "            [--allow-profile-downgrade darwin-arm64|win32-x64] [--dispatch-dry-run] [--allow-channel-mismatch REASON]\n" +
        "            [--allow-size-growth SPEC] [--no-rerun-blocked] [--dry-run] [--json]\n" +
        "  publish   --run-id ID [--allow-channel-mismatch REASON] [--allow-size-growth SPEC] [--rollout-percent 1-100] [--prep-pr NUM]\n" +
        "            [--extended-smoke-run-id ID] [--waive-issue NUM=REASON]... [--waive-comment ID=REASON]...\n" +
        "            [--confirm-publish] [--revoke-gcloud] [--json]",
    );
    return 0;
  }
  const result =
    subcommand === "plan" ? await runPlan(opts, deps)
      : subcommand === "cut-hosts" ? await runCutHosts(opts, deps)
        : subcommand === "prepare" ? await runPrepare(opts, deps)
          : await runPublish(opts, deps);
  log(opts.json ? JSON.stringify(result, null, 2) : formatHuman(result));
  return 0;
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  try {
    process.exitCode = await main(process.argv.slice(2));
  } catch (err) {
    console.error(`ERROR: ${err instanceof Error ? err.message : String(err)}`);
    process.exitCode = 1;
  }
}
