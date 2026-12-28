#!/usr/bin/env node
/**
 * Publish a signed Zan release (full installers, full archives,
 * Layer B .zdelta binary patches against recent prior releases, and atomic signed latest.json)
 * to the public Cloudflare R2 bucket `zan-releases`.
 *
 * Security invariants enforced:
 * - P1-1: Single-file Ed25519 signed envelope `latest.json` uploaded LAST in one atomic PUT.
 * - P1-2: Immutable `releases/<ver>/*` objects refuse overwrite (checked via documented GET first);
 *         strictly enforces `newVersion > live latest.version`.
 * - P1-7 & P2: `fromTreeSha256` for prior base versions is verified against prior signed manifests.
 * - P1-3: Runs ONLY inside the isolated `publish-release` job (never in build/npm-ci jobs).
 *
 * Usage:
 *   node scripts/release/publish-r2-release.mjs \
 *     --version 0.3.1 \
 *     --assets-dir release-assets \
 *     [--min-binary-version 0.3.1] \
 *     [--key-id zan-rel-2026-01] \
 *     [--priv-key-file /path/to/key] \
 *     [--max-delta-bases 3] \
 *     [--max-cross-engine-bases 3] \
 *     [--summary-file /path/to/summary.json] \
 *     [--rollout-percent 1-100] \
 *     [--dry-run]
 *
 *   Re-sign the live latest.json with a fresh expiry, changing nothing else:
 *     node scripts/release/publish-r2-release.mjs --renew-latest-only
 *
 *   Change who the live release is offered to (the only two fields this can change), then re-sign latest.json:
 *     node scripts/release/publish-r2-release.mjs --set-live-rollout --version 0.3.1 [--rollout-percent 1-100] [--paused true|false]
 */
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { execFile, execFileSync } from "node:child_process";
import { fileURLToPath } from "node:url";
import {
  WIN_INSTALL_LAYOUT,
  drillFullSize,
  ensureR2BucketIdempotent,
  fetchR2JsonObject,
  parseMaxCrossEngineBases,
  parseRolloutPercent,
  probeR2Object,
  selectDeltaBaseVersions,
  shouldGenerateDeltaForBase,
  updaterTakesDelta,
} from "./r2-state.mjs";
import { buildAwsS3CpInvocation, buildAwsS3RmInvocation, resolveS3Credentials, shouldUploadViaS3 } from "./r2-s3.mjs";
import { buildPionTool } from "./win-pion-build.mjs";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const rootDir = path.resolve(scriptDir, "..", "..");

const R2_BUCKET = process.env.ZAN_RELEASES_BUCKET || "zan-releases";
const PUBLIC_BASE_URL = (process.env.ZAN_PUBLIC_RELEASE_BASE_URL || "https://zan.bz/r").replace(/\/$/, "");
const CF_ACCOUNT_ID = process.env.CLOUDFLARE_ACCOUNT_ID || "";
const CF_API_TOKEN = process.env.CLOUDFLARE_API_TOKEN || "";
const WRANGLER_PACKAGE = "wrangler@4.176.2";

// Capture the update signing private key once and strip it from process.env so
// third-party tools (npx/wrangler/aws/curl) can never inherit it; only
// zan-release-tool build-manifest receives it explicitly.
const UPDATE_SIGNING_KEY = process.env.ZAN_UPDATE_SIGNING_KEY || "";
delete process.env.ZAN_UPDATE_SIGNING_KEY;

const STRIPPED_UPLOAD_ENV_KEYS = [
  "ZAN_UPDATE_SIGNING_KEY",
  "SENTRY_AUTH_TOKEN",
  "GH_TOKEN",
  "GITHUB_TOKEN",
];

function buildUploadEnv(baseEnv = process.env) {
  const env = { ...baseEnv };
  for (const key of STRIPPED_UPLOAD_ENV_KEYS) delete env[key];
  for (const key of Object.keys(env)) {
    if (/(?:SIGNING_KEY|PRIVATE_KEY|_CERT_P12|_KEY_B64)$/i.test(key)) {
      delete env[key];
    }
  }
  return env;
}

function buildSigningEnv(baseEnv = process.env) {
  return UPDATE_SIGNING_KEY ? { ...baseEnv, ZAN_UPDATE_SIGNING_KEY: UPDATE_SIGNING_KEY } : { ...baseEnv };
}

const args = process.argv.slice(2);
function readFlag(name, fallback = "") {
  const idx = args.indexOf(name);
  if (idx >= 0 && idx + 1 < args.length) return args[idx + 1];
  const pref = args.find((a) => a.startsWith(`${name}=`));
  return pref ? pref.slice(name.length + 1) : fallback;
}

function readOptionalFlag(name) {
  const idx = args.indexOf(name);
  if (idx >= 0) return idx + 1 < args.length ? args[idx + 1] : "";
  const pref = args.find((a) => a.startsWith(`${name}=`));
  return pref ? pref.slice(name.length + 1) : undefined;
}

const version = readFlag("--version", "").replace(/^v/, "");
const assetsDir = path.resolve(rootDir, readFlag("--assets-dir", "release-assets"));
const engineManifestFlag = readFlag("--engine-manifest", "");
const engineManifest = JSON.parse(
  fs.readFileSync(
    engineManifestFlag ? path.resolve(rootDir, engineManifestFlag) : path.join(rootDir, "engine-manifest.json"),
    "utf8",
  ),
);
const explicitMinBinaryVersion = readFlag("--min-binary-version", "").replace(/^v/, "");
const keyId = readFlag("--key-id", process.env.ZAN_UPDATE_KEY_ID || "zan-rel-2026-01");
const privKeyFile = readFlag("--priv-key-file", "");
const maxDeltaBases = Number(readFlag("--max-delta-bases", "3")) || 3;
const maxCrossEngineBasesFlag = readOptionalFlag("--max-cross-engine-bases");
let maxCrossEngineBases;
try {
  maxCrossEngineBases = parseMaxCrossEngineBases(
    maxCrossEngineBasesFlag !== undefined ? maxCrossEngineBasesFlag : (process.env.ZAN_MAX_CROSS_ENGINE_BASES || undefined),
  );
} catch (err) {
  console.error(err.message);
  process.exit(1);
}
const rolloutPercentFlag = readOptionalFlag("--rollout-percent");
let rolloutPercent;
try {
  rolloutPercent = parseRolloutPercent(rolloutPercentFlag);
} catch (err) {
  console.error(err.message);
  process.exit(1);
}
const summaryFileFlag = readFlag("--summary-file", "");
const summaryFile = summaryFileFlag ? path.resolve(rootDir, summaryFileFlag) : "";
const dryRun = args.includes("--dry-run");
const allowSameVersion = args.includes("--allow-same-version");
const allowOverwriteDev = args.includes("--allow-overwrite-dev");
const renewLatestOnly = args.includes("--renew-latest-only");

const setLiveRollout = args.includes("--set-live-rollout");
const pausedFlag = readOptionalFlag("--paused");
if (renewLatestOnly && (setLiveRollout || rolloutPercentFlag !== undefined || pausedFlag !== undefined)) {
  console.error("--renew-latest-only re-signs the live manifest as it is; use --set-live-rollout to change --rollout-percent or --paused.");
  process.exit(1);
}
if (pausedFlag !== undefined && (!setLiveRollout || !["true", "false"].includes(pausedFlag))) {
  console.error(`Invalid --paused "${pausedFlag}": expected true or false, together with --set-live-rollout`);
  process.exit(1);
}
if (setLiveRollout && rolloutPercentFlag === undefined && pausedFlag === undefined) {
  console.error("--set-live-rollout needs --rollout-percent, --paused, or both");
  process.exit(1);
}
if (setLiveRollout && (dryRun || allowSameVersion || allowOverwriteDev)) {
  console.error("--set-live-rollout does not take --dry-run, --allow-same-version or --allow-overwrite-dev");
  process.exit(1);
}
if (!renewLatestOnly && !/^[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.-]+)?$/.test(version)) {
  console.error(`Invalid --version "${version}"`);
  process.exit(1);
}

function run(cmd, cmdArgs, opts = {}) {
  return execFileSync(cmd, cmdArgs, { stdio: "inherit", ...opts });
}

function runCapture(cmd, cmdArgs, opts = {}) {
  return execFileSync(cmd, cmdArgs, { encoding: "utf8", stdio: ["ignore", "pipe", "inherit"], ...opts }).trim();
}

function runAsync(cmd, args, { capture = false, ...options } = {}) {
  return new Promise((resolve, reject) => {
    execFile(cmd, args, { encoding: "utf8", maxBuffer: 16 * 1024 * 1024, ...options }, (error, stdout, stderr) => {
      if (!capture && stdout) process.stdout.write(stdout);
      if (stderr) process.stderr.write(stderr);
      if (error) reject(error);
      else resolve(capture ? stdout.trim() : undefined);
    });
  });
}

// Keep input order. On failure stop dispatching and drain active children before workDir cleanup.
async function mapLimited(items, limit, fn) {
  const results = [];
  let next = 0;
  let failure;
  async function worker() {
    while (next < items.length) {
      const i = next++;
      try {
        results[i] = await fn(items[i]);
      } catch (error) {
        failure ??= { error };
        next = items.length;
      }
    }
  }
  await Promise.all(Array.from({ length: Math.min(limit, items.length) }, worker));
  if (failure) throw failure.error;
  return results;
}

const hashes = new Map();
function sha256AndSize(filePath) {
  const { dev, ino, size: bytes, mtimeNs, ctimeNs } = fs.statSync(filePath, { bigint: true });
  const stamp = [dev, ino, bytes, mtimeNs, ctimeNs].join(":");
  const cached = hashes.get(filePath);
  if (cached?.stamp === stamp) return cached.info;
  const h = crypto.createHash("sha256");
  const fd = fs.openSync(filePath, "r");
  const buf = Buffer.alloc(1024 * 1024);
  let size = 0;
  try {
    let n;
    while ((n = fs.readSync(fd, buf, 0, buf.length, null)) > 0) {
      h.update(buf.subarray(0, n));
      size += n;
    }
  } finally {
    fs.closeSync(fd);
  }
  const info = { sha256: h.digest("hex"), size };
  hashes.set(filePath, { stamp, info });
  return info;
}

function verifyEnvelopeWithTool(toolBin, envPath, { allowExpired = false } = {}) {
  const verifyArgs = ["verify-envelope", "--in", envPath];
  if (allowExpired) verifyArgs.push("--allow-expired");
  return JSON.parse(runCapture(toolBin, verifyArgs));
}

function stripTimestamps(manifestObj) {
  const clone = structuredClone(manifestObj);
  delete clone.publishedAt;
  delete clone.expiresAt;
  return JSON.stringify(clone);
}

// What the live latest.json must share, field for field, with the signed immutable manifest of its version: everything
// but the two timestamps (renewal moves them) and the two rollout controls (--set-live-rollout moves them).
function stripLiveOnlyFields(manifestObj) {
  const clone = structuredClone(manifestObj);
  delete clone.publishedAt;
  delete clone.expiresAt;
  delete clone.rolloutPercent;
  delete clone.paused;
  return JSON.stringify(clone);
}

const r2StateOpts = {
  dryRun,
  accountId: CF_ACCOUNT_ID,
  apiToken: CF_API_TOKEN,
  bucket: R2_BUCKET,
  publicBaseUrl: PUBLIC_BASE_URL,
};

function r2BucketExists(bucket) {
  try {
    execFileSync("npx", ["--yes", WRANGLER_PACKAGE, "r2", "bucket", "info", bucket], {
      stdio: "ignore",
      env: buildUploadEnv(),
    });
    return true;
  } catch {
    return false;
  }
}

function ensureR2Bucket() {
  const outcome = ensureR2BucketIdempotent(R2_BUCKET, {
    dryRun,
    bucketExists: r2BucketExists,
    createBucket: (bucket) =>
      run("npx", ["--yes", WRANGLER_PACKAGE, "r2", "bucket", "create", bucket], { env: buildUploadEnv() }),
  });
  if (outcome === "dry-run") {
    console.log(`[dry-run] ensure R2 bucket ${R2_BUCKET}`);
  } else if (outcome === "created-concurrently") {
    console.log(`R2 bucket ${R2_BUCKET} created concurrently in target account; continuing.`);
  }
}

async function downloadFile(url, dstPath, expectedSha) {
  await runAsync(
    "curl",
    [
      "-fSL",
      "--retry",
      "5",
      "--retry-delay",
      "2",
      "--retry-all-errors",
      "--connect-timeout",
      "20",
      "--max-time",
      "600",
      "-o",
      dstPath,
      url,
    ],
    { env: buildUploadEnv() },
  );
  const { sha256: got } = sha256AndSize(dstPath);
  if (expectedSha && got !== expectedSha) {
    throw new Error(`SHA-256 mismatch downloading ${url}: got ${got} want ${expectedSha}`);
  }
}

let s3Credentials = null;
let credentialsPromise;
function getS3Credentials() {
  return credentialsPromise ??= resolveS3Credentials({ env: process.env, apiToken: CF_API_TOKEN, accountId: CF_ACCOUNT_ID });
}

function s3Target(relKey) {
  return { accountId: CF_ACCOUNT_ID, bucket: R2_BUCKET, relKey, ...s3Credentials, baseEnv: buildUploadEnv() };
}

async function s3PutAndVerify(relKey, localPath, contentType, cacheControl, localInfo) {
  // The preflight covers the four main assets; any other large object (a .zdelta) resolves here.
  if (!s3Credentials) {
    s3Credentials = await getS3Credentials();
  }
  const inv = buildAwsS3CpInvocation({ ...s3Target(relKey), localPath, contentType, cacheControl });
  console.log(`R2 PUT ${R2_BUCKET}/${relKey} via S3 endpoint (${localInfo.size} B)`);
  await runAsync(inv.cmd, inv.args, { env: inv.env });
  const probe = await probeR2Object(relKey, r2StateOpts);
  if (!probe.found || probe.sha256 !== localInfo.sha256 || probe.size !== localInfo.size) {
    throw new Error(
      `R2 object ${relKey} does not match the local file after S3 upload (remote ${probe.found ? `${probe.sha256}/${probe.size}` : "absent"} != local ${localInfo.sha256}/${localInfo.size})`,
    );
  }
}

/**
 * Objects wrangler cannot take (it stops at 300 MiB) go through R2's S3 endpoint with the AWS CLI.
 * Run before the minutes of delta building: resolves the credentials and proves them with one small
 * object written, read back through the documented GET and removed again.
 */
async function preflightS3Upload() {
  run("aws", ["--version"], { env: buildUploadEnv() });
  s3Credentials = await getS3Credentials();
  console.log(`R2 S3 credentials: ${s3Credentials.source}`);
  const relKey = `_probe/s3-preflight-${version}-${crypto.randomBytes(6).toString("hex")}.txt`;
  const probePath = path.join(workDir, "s3-preflight.txt");
  fs.writeFileSync(probePath, `zan release ${version} s3 preflight\n`);
  try {
    await s3PutAndVerify(relKey, probePath, "text/plain; charset=utf-8", "no-store", sha256AndSize(probePath));
  } finally {
    const rm = buildAwsS3RmInvocation(s3Target(relKey));
    try {
      run(rm.cmd, rm.args, { env: rm.env });
    } catch {
      console.warn(`Could not remove S3 preflight object ${relKey}`);
    }
  }
  console.log("R2 S3 upload preflight passed.");
}

let wrangler;
async function r2Put(relKey, localPath, contentType, cacheControl) {
  if (dryRun) {
    console.log(`[dry-run] R2 PUT ${R2_BUCKET}/${relKey} (${contentType}, ${cacheControl})`);
    return;
  }
  const localInfo = sha256AndSize(localPath);
  if (shouldUploadViaS3(localInfo.size)) {
    await s3PutAndVerify(relKey, localPath, contentType, cacheControl, localInfo);
    return;
  }
  const args = [
    "r2",
    "object",
    "put",
    `${R2_BUCKET}/${relKey}`,
    "--file",
    localPath,
    "--content-type",
    contentType,
    "--cache-control",
    cacheControl,
    "--remote",
  ];
  // Never run concurrent npx installs. Resolve once on the Linux publisher after bucket setup.
  const uploadEnv = buildUploadEnv();
  if (process.platform === "win32") return run("npx", ["--yes", WRANGLER_PACKAGE, ...args], { env: uploadEnv });
  wrangler ??= runCapture("npx", ["--yes", `--package=${WRANGLER_PACKAGE}`, "-c", "command -v wrangler"], {
    env: uploadEnv,
  });
  if (!path.isAbsolute(wrangler)) throw new Error("Expected an absolute Wrangler executable path");
  await runAsync(wrangler, args, { env: uploadEnv });
}

async function extractArchive(toolBin, archivePath, outDir) {
  fs.mkdirSync(outDir, { recursive: true });
  await runAsync(toolBin, ["extract-archive", "--archive", archivePath, "--out-dir", outDir]);
  return outDir;
}

const workDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-r2-publish-"));
let toolBuildPromise;
try {
  publish: {
  // 1. Start building zan-release-tool asynchronously so it overlaps R2 bucket setup / metadata fetch.
  const toolBin = path.join(workDir, process.platform === "win32" ? "zan-release-tool.exe" : "zan-release-tool");
  console.log("Building zan-release-tool ...");
  buildPionTool({
    out: toolBin,
    run: (cmd, cmdArgs) => {
      toolBuildPromise = runAsync(cmd, cmdArgs);
      // Prevent unhandled rejection if an earlier step throws before toolBuildPromise is awaited.
      toolBuildPromise.catch(() => {});
    },
  });

  // P1-2 + Review P1: Renewal mode — cryptographically verifies live latest.json AND cross-checks
  // against immutable releases/<ver>/manifest.json BEFORE re-signing a fresh TTL (prevents R2 signing oracle).
  if (renewLatestOnly || setLiveRollout) {
    ensureR2Bucket();
    const [liveRes] = await Promise.all([fetchR2JsonObject("latest.json", r2StateOpts), toolBuildPromise]);
    if (!liveRes.found) {
      throw new Error(`Could not fetch live latest.json from R2 bucket ${R2_BUCKET}`);
    }
    const prevEnvPath = path.join(workDir, "prev-latest.json");
    fs.writeFileSync(prevEnvPath, liveRes.rawText);

    // 1. Verify Ed25519 signature against pinned keys (allows expired TTL only, rejects any tamper).
    const liveManifest = verifyEnvelopeWithTool(toolBin, prevEnvPath, { allowExpired: true });
    if (Array.isArray(liveManifest.revokedKeyIds) && liveManifest.revokedKeyIds.length > 0) {
      throw new Error(
        "Refusing automated release-key renewal for manifest with revokedKeyIds; renew manually with offline root key.",
      );
    }

    // 2. Cross-check against immutable signed releases/<ver>/manifest.json (non-timestamp fields must match).
    const immRes = await fetchR2JsonObject(`releases/${liveManifest.version}/manifest.json`, r2StateOpts);
    if (!immRes.found) {
      throw new Error(`Missing immutable releases/${liveManifest.version}/manifest.json for renewal verification`);
    }
    const immEnvPath = path.join(workDir, "immutable-manifest.json");
    fs.writeFileSync(immEnvPath, immRes.rawText);
    const immManifest = verifyEnvelopeWithTool(toolBin, immEnvPath, { allowExpired: true });
    if (stripLiveOnlyFields(liveManifest) !== stripLiveOnlyFields(immManifest)) {
      throw new Error(
        `Refusing renewal: latest.json payload diverges from signed immutable releases/${liveManifest.version}/manifest.json`,
      );
    }

    if (setLiveRollout) {
      // The operator names the release they mean, so a release published in between is never the one changed.
      if (liveManifest.version !== version) {
        throw new Error(`Refusing --set-live-rollout: the live release is ${liveManifest.version}, not ${version}`);
      }
      const before = `rolloutPercent=${liveManifest.rolloutPercent ?? 100} paused=${liveManifest.paused === true}`;
      if (rolloutPercentFlag !== undefined) liveManifest.rolloutPercent = rolloutPercent;
      if (pausedFlag === "true") liveManifest.paused = true;
      if (pausedFlag === "false") delete liveManifest.paused;
      console.log(`Zan ${version}: ${before} -> rolloutPercent=${liveManifest.rolloutPercent ?? 100} paused=${liveManifest.paused === true}`);
    } else {
      // A renewal re-signs whatever rollout the live manifest carries, a pause included: say so in the run's log.
      console.log(`Renewing Zan ${liveManifest.version} as it is: rolloutPercent=${liveManifest.rolloutPercent ?? 100} paused=${liveManifest.paused === true}`);
    }
    delete liveManifest.publishedAt;
    delete liveManifest.expiresAt;
    const unsignedPath = path.join(workDir, "renew-unsigned.json");
    const signedPath = path.join(workDir, "latest.json");
    fs.writeFileSync(unsignedPath, JSON.stringify(liveManifest, null, 2));
    const signArgs = [
      "build-manifest",
      "--in",
      unsignedPath,
      "--prev-envelope",
      prevEnvPath,
      "--allow-same-version",
      "--key-id",
      keyId,
      "--out",
      signedPath,
    ];
    if (privKeyFile) signArgs.push("--priv-key-file", privKeyFile);
    run(toolBin, signArgs, { env: buildSigningEnv() });
    await r2Put("latest.json", signedPath, "application/json; charset=utf-8", "no-cache");
    console.log(`${setLiveRollout ? "Re-signed latest.json with the new rollout" : "Renewed latest.json TTL"} for Zan ${liveManifest.version} successfully.`);
    break publish;
  }

  // 2. Locate release assets
  const macDmg = path.join(assetsDir, `Zan-${version}-darwin-arm64.dmg`);
  const macTar = path.join(assetsDir, `Zan-${version}-darwin-arm64.tar.gz`);
  const winExe = path.join(assetsDir, `Zan-Setup-${version}-win32-x64.exe`);
  const winZip = path.join(assetsDir, `Zan-${version}-win32-x64.zip`);
  const sumsTxt = path.join(assetsDir, "SHA256SUMS.txt");

  for (const required of [macDmg, macTar, winExe, winZip, sumsTxt]) {
    if (!fs.existsSync(required)) {
      throw new Error(`Missing required release asset: ${required}`);
    }
  }

  // Overlap R2 bucket setup (and wrangler bootstrap) with the in-flight zan-release-tool compilation.
  ensureR2Bucket();
  await toolBuildPromise;

  const prevEnvPath = path.join(workDir, "prev-latest.json");
  async function currentTree(platform, archive, dir) {
    await extractArchive(toolBin, archive, dir);
    return runAsync(toolBin, ["tree-hash", "--platform", platform, "--dir", dir], { capture: true });
  }

  async function loadBases() {
    // 5. Fetch & cryptographically verify live latest.json directly from R2.
    // Fail before the minutes of delta building if an asset needs the S3 path and it is not usable.
    if (!dryRun && [macDmg, macTar, winExe, winZip].some((f) => shouldUploadViaS3(fs.statSync(f).size))) {
      await preflightS3Upload();
    }
    const prevRes = await fetchR2JsonObject("latest.json", r2StateOpts);
    const baseVersions = [];
    let prevManifest = null;
    if (prevRes.found) {
      fs.writeFileSync(prevEnvPath, prevRes.rawText);
      prevManifest = verifyEnvelopeWithTool(toolBin, prevEnvPath, { allowExpired: true });
      if (prevManifest && prevManifest.version && prevManifest.version !== version) {
        baseVersions.push(prevManifest);
        // Also collect recent ancestors from prior signed manifests (up to maxDeltaBases)
        const macDeltas = prevManifest.platforms?.["darwin-arm64"]?.deltas || [];
        for (const d of macDeltas) {
          if (baseVersions.length >= maxDeltaBases) break;
          if (d.fromVersion && d.fromVersion !== version && !baseVersions.some((b) => b.version === d.fromVersion)) {
            const oldRes = await fetchR2JsonObject(`releases/${d.fromVersion}/manifest.json`, r2StateOpts);
            if (oldRes.found) {
              const oldPath = path.join(workDir, `old-manifest-${d.fromVersion}.json`);
              fs.writeFileSync(oldPath, oldRes.rawText);
              const oldM = verifyEnvelopeWithTool(toolBin, oldPath, { allowExpired: true });
              if (oldM && oldM.version === d.fromVersion) baseVersions.push(oldM);
            }
          }
        }
      }
    }

    return { baseVersions, prevManifest };
  }

  // 4–5. Overlap two independent archive trees with bucket setup and verified history.
  const curMacDir = path.join(workDir, "cur-mac");
  const curWinDir = path.join(workDir, "cur-win");
  const [curMacTree, curWinTree, { baseVersions, prevManifest }] = await mapLimited([
    () => currentTree("darwin-arm64", macTar, curMacDir),
    () => currentTree("win32-x64", winZip, curWinDir),
    loadBases,
  ], 3, (task) => task());
  console.log(`Current treeSha256 darwin-arm64: ${curMacTree}`);
  console.log(`Current treeSha256 win32-x64:    ${curWinTree}`);

  // Every release ships native binaries, so clients need at least this version's bundle.
  const minBinaryVersion = explicitMinBinaryVersion || version;

  // 6. Generate Layer B .zdelta patches against recent prior releases
  const macDeltas = [];
  const winDeltas = [];
  const deltaUploads = [];
  const macTarInfo = sha256AndSize(macTar);
  const winZipInfo = sha256AndSize(winZip);
  const winExeInfo = sha256AndSize(winExe);

  // Measured on v0.5.23: the entire release publish step (delta build + signing + R2 upload) now
  // completes in 96s (no longer ~7 min per cross-engine base). Default to retaining the latest 3
  // cross-engine bases so back-to-back releases (e.g. v0.5.24 serving both from-0.5.23 and
  // from-0.5.22) still deliver incremental updates; same-engine bases remain uncapped.
  const jobs = [];
  // What became of each base's delta, per platform, for the post-publish upgrade drills (release.yml): "published";
  // "published-not-for-drill" (per-user Windows installs take it, the machine install a drill runs does not);
  // "too-large" and "layout-change" (left out on purpose); "failed" (could not be built). A drill accepts the full
  // package only for the three in the middle: a failure, or a base with no outcome, keeps it demanding the delta.
  const deltaOutcomes = { "darwin-arm64": {}, "win32-x64": {} };
  const { selected: deltaBaseVersions, skipped: skippedCrossEngineBases } = selectDeltaBaseVersions(
    baseVersions, engineManifest.engineVersion, maxCrossEngineBases,
  );
  for (const baseM of skippedCrossEngineBases) {
    console.log(`Skipping .zdelta from ${baseM.version}: older base across an engine change (${baseM.engineVersion} -> ${engineManifest.engineVersion}, max ${maxCrossEngineBases})`);
  }
  for (const baseM of deltaBaseVersions) {
    const baseVer = baseM.version;
    for (const [platKey, isMac, curDir, curTree, archiveSize, installerSize, targetList] of [
      ["darwin-arm64", true, curMacDir, curMacTree, macTarInfo.size, 0, macDeltas],
      ["win32-x64", false, curWinDir, curWinTree, winZipInfo.size, winExeInfo.size, winDeltas],
    ]) {
      if (!shouldGenerateDeltaForBase(baseM, platKey)) {
        console.log(`Skipping .zdelta (${platKey}) from ${baseVer}: base winInstallLayout=${baseM.winInstallLayout || "legacy"} != ${WIN_INSTALL_LAYOUT}`);
        deltaOutcomes[platKey][baseVer] = "layout-change";
        continue;
      }
      const basePlat = baseM.platforms?.[platKey];
      if (!basePlat?.archive?.url || !basePlat?.archive?.sha256) {
        console.warn(`::warning::Skipping .zdelta (${platKey}) from ${baseVer}: its manifest names no archive`);
        deltaOutcomes[platKey][baseVer] = "failed";
        continue;
      }
      const drillSize = drillFullSize(platKey, { archiveSize, installerSize });
      jobs.push({ platKey, isMac, curDir, curTree, archiveSize, drillSize, targetList, basePlat, baseVer });
    }
  }

  const patches = await mapLimited(jobs, 2, async (job) => {
    const { platKey, isMac, curDir, curTree, archiveSize, drillSize, targetList, basePlat, baseVer } = job;
    console.log(`Building Layer B .zdelta (${platKey}): ${baseVer} -> ${version} ...`);
    const deltaFileName = `${platKey}-from-${baseVer}.zdelta`;
    const deltaOut = path.join(workDir, deltaFileName);
    let baseExtract;
    let baseTree;
    let stats;
    try {
      const baseArchPath = path.join(workDir, `base-${platKey}-${baseVer}${isMac ? ".tar.gz" : ".zip"}`);
      await downloadFile(`${PUBLIC_BASE_URL}/${basePlat.archive.url}`, baseArchPath, basePlat.archive.sha256);
      baseExtract = await extractArchive(toolBin, baseArchPath, path.join(workDir, `base-dir-${platKey}-${baseVer}`));
      baseTree = await runAsync(toolBin, ["tree-hash", "--platform", platKey, "--dir", baseExtract], { capture: true });
      if (basePlat.treeSha256 && baseTree !== basePlat.treeSha256) {
        console.warn(`::warning::Skipping delta for ${platKey} ${baseVer}: extracted treeSha256 mismatch`);
        return { outcome: "failed", platKey, baseVer };
      }
      stats = JSON.parse(
        await runAsync(toolBin, [
          "delta",
          "--old-dir",
          baseExtract,
          "--new-dir",
          curDir,
          "--platform",
          platKey,
          "--from-version",
          baseVer,
          "--to-version",
          version,
          "--out",
          deltaOut,
        ], { capture: true }),
      );
      if (!Number.isSafeInteger(stats?.DeltaSize) || stats.DeltaSize <= 0) {
        throw new Error(`the delta tool reported DeltaSize ${JSON.stringify(stats?.DeltaSize)}`);
      }
    } catch (err) {
      console.warn(`::warning::Delta generation failed for ${platKey} from ${baseVer}: ${err.message}`);
      return { outcome: "failed", platKey, baseVer };
    }

    // Self-replay verification before any R2 upload: apply the generated .zdelta onto the extracted
    // base tree and assert the reconstructed tree-hash equals the target release treeSha256.
    // Fail closed so a corrupt or incompatible patch can never be published.
    const replayDir = fs.mkdtempSync(path.join(workDir, `replay-${platKey}-${baseVer}-`));
    try {
      await runAsync(toolBin, [
        "apply-delta",
        "--old-dir",
        baseExtract,
        "--delta",
        deltaOut,
        "--out-dir",
        replayDir,
      ], { capture: true });
      const replayedTree = await runAsync(toolBin, [
        "tree-hash",
        "--platform",
        platKey,
        "--dir",
        replayDir,
      ], { capture: true });
      if (replayedTree !== curTree) {
        throw new Error(
          `tree-hash mismatch for ${platKey} (${baseVer} -> ${version}): got ${replayedTree}, expected ${curTree}`,
        );
      }
    } catch (err) {
      throw new Error(
        `Delta replay verification failed for ${platKey} (${baseVer} -> ${version}): ${err.message}`,
        { cause: err },
      );
    } finally {
      fs.rmSync(replayDir, { recursive: true, force: true });
    }

    if (updaterTakesDelta(stats.DeltaSize, archiveSize)) {
      const relKey = `releases/${version}/deltas/${deltaFileName}`;
      const delta = {
        fromVersion: baseVer,
        fromTreeSha256: baseTree,
        url: relKey,
        sha256: stats.DeltaSHA256,
        size: stats.DeltaSize,
        format: "zdelta-v1",
      };
      const pct = ((1 - stats.DeltaSize / archiveSize) * 100).toFixed(1);
      console.log(`  -> ${deltaFileName}: ${stats.DeltaSize} B (${pct}% smaller than the ${archiveSize} B archive)`);
      const drillTakes = updaterTakesDelta(stats.DeltaSize, drillSize);
      if (!drillTakes) console.log(`     (not under 4/5 of the ${drillSize} B Setup.exe: machine installs take the full Setup)`);
      const outcome = drillTakes ? "published" : "published-not-for-drill";
      return { outcome, platKey, baseVer, targetList, delta, upload: { relKey, localPath: deltaOut } };
    }
    console.log(`  -> skipping ${deltaFileName} (${stats.DeltaSize} B is not under 4/5 of the ${archiveSize} B archive)`);
    return { outcome: "too-large", platKey, baseVer };
  });
  for (const patch of patches) {
    deltaOutcomes[patch.platKey][patch.baseVer] = patch.outcome;
    if (!patch.delta) continue;
    patch.targetList.push(patch.delta);
    deltaUploads.push(patch.upload);
  }

  // 7. Build & Ed25519-sign single-file manifest envelope (enforces monotonic version > live)
  const macDmgInfo = sha256AndSize(macDmg);
  const unsignedManifest = {
    schemaVersion: 1,
    channel: "stable",
    version,
    engineVersion: engineManifest.engineVersion,
    minBinaryVersion,
    winInstallLayout: WIN_INSTALL_LAYOUT,
    rolloutPercent,
    platforms: {
      "darwin-arm64": {
        installer: {
          url: `releases/${version}/Zan-${version}-darwin-arm64.dmg`,
          sha256: macDmgInfo.sha256,
          size: macDmgInfo.size,
          label: "Apple Silicon, DMG",
        },
        archive: {
          url: `releases/${version}/Zan-${version}-darwin-arm64.tar.gz`,
          sha256: macTarInfo.sha256,
          size: macTarInfo.size,
        },
        treeSha256: curMacTree,
        deltas: macDeltas,
      },
      "win32-x64": {
        installer: {
          url: `releases/${version}/Zan-Setup-${version}-win32-x64.exe`,
          sha256: winExeInfo.sha256,
          size: winExeInfo.size,
          label: "x64, Installer",
        },
        archive: {
          url: `releases/${version}/Zan-${version}-win32-x64.zip`,
          sha256: winZipInfo.sha256,
          size: winZipInfo.size,
        },
        treeSha256: curWinTree,
        deltas: winDeltas,
      },
    },
  };

  const unsignedPath = path.join(workDir, "unsigned-manifest.json");
  const signedPath = path.join(workDir, "latest.json");
  fs.writeFileSync(unsignedPath, JSON.stringify(unsignedManifest, null, 2));

  const signArgs = [
    "build-manifest",
    "--in",
    unsignedPath,
    "--key-id",
    keyId,
    "--out",
    signedPath,
  ];
  if (privKeyFile) signArgs.push("--priv-key-file", privKeyFile);
  if (fs.existsSync(prevEnvPath)) signArgs.push("--prev-envelope", prevEnvPath);
  if (allowSameVersion) signArgs.push("--allow-same-version");
  run(toolBin, signArgs, { env: buildSigningEnv() });

  // 8. P1-2: Probe each immutable object via documented GET; skip identical bytes on retry, fail loud on mismatch.
  const immutableObjects = [
    { key: `releases/${version}/Zan-${version}-darwin-arm64.dmg`, file: macDmg, ct: "application/x-apple-diskimage" },
    { key: `releases/${version}/Zan-${version}-darwin-arm64.tar.gz`, file: macTar, ct: "application/gzip" },
    { key: `releases/${version}/Zan-Setup-${version}-win32-x64.exe`, file: winExe, ct: "application/vnd.microsoft.portable-executable" },
    { key: `releases/${version}/Zan-${version}-win32-x64.zip`, file: winZip, ct: "application/zip" },
    { key: `releases/${version}/SHA256SUMS.txt`, file: sumsTxt, ct: "text/plain; charset=utf-8" },
    ...deltaUploads.map((d) => ({ key: d.relKey, file: d.localPath, ct: "application/octet-stream" })),
    { key: `releases/${version}/manifest.json`, file: signedPath, ct: "application/json; charset=utf-8", isManifest: true },
  ];

  let latestUploadPath = signedPath;
  const toUpload = [];
  if (!dryRun && !allowOverwriteDev) {
    const localManifest = verifyEnvelopeWithTool(toolBin, signedPath, { allowExpired: false });
    const probes = await mapLimited(immutableObjects, 4, (obj) =>
      probeR2Object(obj.key, { ...r2StateOpts, wantText: !!obj.isManifest }),
    );
    for (const [i, obj] of immutableObjects.entries()) {
      const probe = probes[i];
      if (!probe.found) {
        toUpload.push(obj);
        continue;
      }
      if (obj.isManifest) {
        const remoteEnvPath = path.join(workDir, "existing-version-manifest.json");
        fs.writeFileSync(remoteEnvPath, probe.rawText);
        const remoteManifest = verifyEnvelopeWithTool(toolBin, remoteEnvPath, { allowExpired: false });
        if (stripTimestamps(remoteManifest) !== stripTimestamps(localManifest)) {
          throw new Error(`Refusing to overwrite existing immutable R2 manifest with differing payload: ${obj.key}`);
        }
        console.log(`Reusing identical verified immutable manifest ${obj.key}`);
        latestUploadPath = remoteEnvPath;
        continue;
      }
      const localInfo = sha256AndSize(obj.file);
      if (probe.sha256 !== localInfo.sha256 || probe.size !== localInfo.size) {
        throw new Error(
          `Refusing to overwrite existing immutable R2 object with differing bytes: ${obj.key} (remote ${probe.sha256}/${probe.size} != local ${localInfo.sha256}/${localInfo.size})`,
        );
      }
      console.log(`Skipping already-uploaded identical immutable object ${obj.key}`);
    }
  } else {
    toUpload.push(...immutableObjects);
  }

  await mapLimited(toUpload, 4, async (obj) => {
    await r2Put(obj.key, obj.file, obj.ct, "public, max-age=31536000, immutable");
  });

  // 9. P1-1: Single atomic PUT flipping live latest.json LAST after all immutable assets exist.
  await r2Put("latest.json", latestUploadPath, "application/json; charset=utf-8", "no-cache");
  if (summaryFile && !dryRun) {
    const previousVersion =
      prevManifest && prevManifest.version && prevManifest.version !== version ? prevManifest.version : "";
    const deltaBases = Array.from(new Set([...macDeltas, ...winDeltas].map((d) => d.fromVersion)));
    const summary = {
      version,
      previousVersion,
      deltaBases,
      deltaOutcomes,
    };
    const tmpSummary = `${summaryFile}.tmp.${process.pid}.${crypto.randomBytes(4).toString("hex")}`;
    try {
      fs.mkdirSync(path.dirname(summaryFile), { recursive: true });
      fs.writeFileSync(tmpSummary, `${JSON.stringify(summary, null, 2)}\n`, "utf8");
      fs.renameSync(tmpSummary, summaryFile);
    } catch (err) {
      try {
        fs.rmSync(tmpSummary, { force: true });
      } catch {
        // Best-effort cleanup of temporary summary file.
      }
      try {
        if (fs.lstatSync(summaryFile).isFile()) {
          fs.rmSync(summaryFile, { force: true });
        }
      } catch {
        // Best-effort removal of stale summary file (leave directories untouched).
      }
      console.warn(
        `::warning::Published Zan ${version} to R2, but failed to write summary file ${summaryFile}: ${err.message}`,
      );
    }
  }
  console.log(`Published Zan ${version} to R2 (${R2_BUCKET}) successfully.`);
  }
} finally {
  await toolBuildPromise?.catch(() => {});
  fs.rmSync(workDir, { recursive: true, force: true });
}
