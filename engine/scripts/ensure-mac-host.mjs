#!/usr/bin/env node
// Content-keyed macOS Chromium host ensurer:
//   1. Computes deterministic 16-hex engineKey purely from git inputs (no Chromium tree needed).
//   2. Zero-lock / zero-compile fast paths: local ~/zan-hosts/<key> -> R2 dev/<key>/build.json
//      (still honoring --upload-r2 / --update-main-pointer when requested).
//   3. On miss: acquires zan-chromium-lock ONCE (with --label and -- separator; --nonblock -> exit 75)
//      wrapping double-check + builderRepo checkout + build-mac-host.mjs + atomic materialization.
import crypto from "node:crypto";
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { Readable } from "node:stream";
import { pipeline } from "node:stream/promises";
import { fileURLToPath } from "node:url";
import { GN_PROFILES, SHA256_RE, computeEngineKey } from "./engine-build-id.mjs";
import { hashFile } from "./upload-engine-r2.mjs";

const PLATFORM = "darwin-arm64";
const DEFAULT_R2_BASE_URL = "https://engine.zan.bz";
const DEFAULT_R2_BUCKET = "zan-engine";
const DEFAULT_MAX_LOCAL_HOSTS = 10;
export const LOCK_BUSY_EXIT_CODE = 75;

function expandHome(p, homeDir) {
  if (!p) return "";
  if (p === "~") return homeDir;
  if (p.startsWith("~/")) return path.join(homeDir, p.slice(2));
  return p;
}

export function findInPath(cmd, { env = process.env, existsSync = fs.existsSync } = {}) {
  if (!cmd) return "";
  if (cmd.includes(path.sep) || cmd.includes("/")) return existsSync(cmd) ? cmd : "";
  for (const dir of (env.PATH || "").split(path.delimiter)) {
    if (!dir) continue;
    const full = path.join(dir, cmd);
    if (existsSync(full)) return full;
  }
  return "";
}

export function parseEnsureArgs(
  argv,
  {
    repoDir = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", ".."),
    env = process.env,
    homeDir = os.homedir(),
    existsSync = fs.existsSync,
  } = {},
) {
  const flags = {
    ref: "HEAD",
    repo: "",
    builderRepo: "",
    chromiumSrc: "",
    hostsDir: "",
    r2BaseUrl: DEFAULT_R2_BASE_URL,
    maxLocalHosts: String(DEFAULT_MAX_LOCAL_HOSTS),
    lockCmd: "",
    noLock: false,
    nonblock: false,
    uploadR2: false,
    updateMainPointer: false,
    gnProfile: "default",
    jobs: "",
    resultOut: "",
    dryRun: false,
  };

  const valueFlags = new Map([
    ["--ref", "ref"],
    ["--repo", "repo"],
    ["--builder-repo", "builderRepo"],
    ["--chromium-src", "chromiumSrc"],
    ["--hosts-dir", "hostsDir"],
    ["--r2-base-url", "r2BaseUrl"],
    ["--max-local-hosts", "maxLocalHosts"],
    ["--lock-cmd", "lockCmd"],
    ["--gn-profile", "gnProfile"],
    ["--jobs", "jobs"],
    ["--result-out", "resultOut"],
  ]);

  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a === "--no-lock") flags.noLock = true;
    else if (a === "--nonblock") flags.nonblock = true;
    else if (a === "--upload-r2") flags.uploadR2 = true;
    else if (a === "--update-main-pointer") flags.updateMainPointer = true;
    else if (a === "--dry-run") flags.dryRun = true;
    else if (valueFlags.has(a)) {
      if (i + 1 >= argv.length) throw new Error(`${a} requires a value`);
      flags[valueFlags.get(a)] = argv[++i];
    } else {
      const eq = a.indexOf("=");
      if (eq > 0 && valueFlags.has(a.slice(0, eq))) {
        flags[valueFlags.get(a.slice(0, eq))] = a.slice(eq + 1);
      } else {
        throw new Error(`Unknown argument: ${a}`);
      }
    }
  }

  const maxLocalHosts = Number(flags.maxLocalHosts);
  if (!Number.isSafeInteger(maxLocalHosts) || maxLocalHosts < 1) {
    throw new Error(`Invalid --max-local-hosts value: ${flags.maxLocalHosts}`);
  }
  if (!GN_PROFILES.includes(flags.gnProfile)) {
    throw new Error(`Unsupported --gn-profile "${flags.gnProfile}" (expected ${GN_PROFILES.join(" or ")})`);
  }
  if (flags.jobs !== "") {
    const j = Number(flags.jobs);
    if (!Number.isSafeInteger(j) || j < 1) throw new Error(`Invalid --jobs value: ${flags.jobs}`);
  }

  const resolvedRepo = path.resolve(expandHome(flags.repo || repoDir, homeDir));
  const builderRepo = flags.builderRepo ? path.resolve(expandHome(flags.builderRepo, homeDir)) : "";
  const chromiumSrc = path.resolve(
    expandHome(flags.chromiumSrc || env.ZAN_CHROMIUM_SRC || path.join(homeDir, "zan-chromium", "src"), homeDir),
  );
  const hostsDir = path.resolve(
    expandHome(flags.hostsDir || env.ZAN_LOCAL_HOSTS_DIR || path.join(homeDir, "zan-hosts"), homeDir),
  );
  const detectedLock = flags.noLock
    ? ""
    : flags.lockCmd || findInPath("zan-chromium-lock", { env, existsSync });

  return {
    ref: flags.ref,
    repoDir: resolvedRepo,
    builderRepo,
    chromiumSrc,
    hostsDir,
    r2BaseUrl: flags.r2BaseUrl.trim().replace(/\/+$/, ""),
    maxLocalHosts,
    lockCmd: detectedLock,
    nonblock: flags.nonblock,
    uploadR2: flags.uploadR2,
    updateMainPointer: flags.updateMainPointer,
    gnProfile: flags.gnProfile,
    jobs: flags.jobs ? Number(flags.jobs) : null,
    resultOut: flags.resultOut ? path.resolve(expandHome(flags.resultOut, homeDir)) : "",
    dryRun: flags.dryRun,
  };
}

export function isHostReady(hostDir, existsSync = fs.existsSync) {
  return (
    existsSync(path.join(hostDir, ".ready")) &&
    existsSync(path.join(hostDir, "build.json")) &&
    existsSync(path.join(hostDir, "Chromium.app"))
  );
}

export function pruneLocalHosts(hostsDir, maxLocalHosts, keepKey = "") {
  if (!fs.existsSync(hostsDir)) return [];
  const entries = [];
  for (const ent of fs.readdirSync(hostsDir, { withFileTypes: true })) {
    if (!ent.isDirectory() || ent.name.startsWith(".")) continue;
    const full = path.join(hostsDir, ent.name);
    const readyPath = path.join(full, ".ready");
    const statTarget = fs.existsSync(readyPath) ? readyPath : full;
    entries.push({ name: ent.name, full, mtimeMs: fs.statSync(statTarget).mtimeMs });
  }
  entries.sort((a, b) => b.mtimeMs - a.mtimeMs);
  const kept = new Set();
  if (keepKey) kept.add(keepKey);
  for (const e of entries) {
    if (kept.size >= maxLocalHosts) break;
    kept.add(e.name);
  }
  const removed = [];
  for (const e of entries) {
    if (kept.has(e.name)) continue;
    fs.rmSync(e.full, { recursive: true, force: true });
    removed.push(e.name);
  }
  return removed;
}

async function probeRemoteBuildJson(url, fetchImpl) {
  try {
    const res = await fetchImpl(url);
    if (!res.ok) return null;
    const parsed = await res.json();
    if (parsed && typeof parsed === "object" && SHA256_RE.test(parsed.sha256 || "") && typeof parsed.url === "string" && parsed.url) {
      return parsed;
    }
    return null;
  } catch {
    return null;
  }
}

async function downloadAndVerify(url, dstPath, expectedSha, fetchImpl) {
  const res = await fetchImpl(url);
  if (!res.ok || !res.body) {
    throw new Error(`Download failed (${url}): HTTP ${res.status} ${res.statusText || ""}`.trim());
  }
  const hash = crypto.createHash("sha256");
  const out = fs.createWriteStream(dstPath);
  const readable = typeof res.body.getReader === "function" ? Readable.fromWeb(res.body) : res.body;
  readable.on("data", (chunk) => hash.update(chunk));
  await pipeline(readable, out);
  const actualSha = hash.digest("hex");
  if (actualSha !== expectedSha) {
    throw new Error(`SHA-256 mismatch for ${url}: expected ${expectedSha}, got ${actualSha}`);
  }
}

function materializeHostFromTarball(tarballPath, hostsDir, engineKey, buildJson, run) {
  fs.mkdirSync(hostsDir, { recursive: true });
  const hostDir = path.join(hostsDir, engineKey);
  const stageDir = fs.mkdtempSync(path.join(hostsDir, `.stage-${engineKey}-`));
  try {
    run("tar", ["-xzf", tarballPath, "-C", stageDir], { stdio: "inherit" });
    fs.writeFileSync(path.join(stageDir, "build.json"), `${JSON.stringify(buildJson, null, 2)}\n`);
    fs.writeFileSync(path.join(stageDir, ".ready"), `${engineKey}\n`);
    if (isHostReady(hostDir)) {
      return hostDir;
    }
    if (fs.existsSync(hostDir)) {
      fs.rmSync(hostDir, { recursive: true, force: true });
    }
    fs.renameSync(stageDir, hostDir);
    return hostDir;
  } finally {
    if (fs.existsSync(stageDir)) {
      fs.rmSync(stageDir, { recursive: true, force: true });
    }
  }
}

function touchHostMtime(hostDir) {
  const now = new Date();
  for (const p of [hostDir, path.join(hostDir, ".ready")]) {
    try {
      if (fs.existsSync(p)) fs.utimesSync(p, now, now);
    } catch {
      // Best-effort LRU timestamp refresh.
    }
  }
}

function prepareBuilderRepo(opts, zanCommit, run) {
  const hasCommit = () => {
    try {
      run("git", ["-C", opts.builderRepo, "cat-file", "-e", `${zanCommit}^{commit}`], { stdio: "ignore" });
      return true;
    } catch {
      return false;
    }
  };
  if (!hasCommit()) {
    try {
      run("git", ["-C", opts.builderRepo, "fetch", "--no-tags", "origin", zanCommit], { stdio: "inherit" });
    } catch {
      // Fallback to fetching from opts.repoDir when commit is local-only.
    }
  }
  if (!hasCommit() && opts.repoDir !== opts.builderRepo) {
    run("git", ["-C", opts.builderRepo, "fetch", "--no-tags", opts.repoDir, zanCommit], { stdio: "inherit" });
  }
  run("git", ["-C", opts.builderRepo, "checkout", "--detach", zanCommit], { stdio: "inherit" });
}

function buildMainPointer(engineKey, buildJson, keyInfo) {
  const r2TarballKey = `dev/${engineKey}/zan-engine-${PLATFORM}.tar.gz`;
  return {
    engineKey,
    buildJsonUrl: `dev/${engineKey}/build.json`,
    url: r2TarballKey,
    sha256: buildJson.sha256,
    engineVersion: buildJson.engineVersion || `dev-${engineKey}-m${keyInfo.chromiumVersion}`,
    zanCommit: keyInfo.zanCommit,
    chromiumCommit: keyInfo.chromiumCommit,
    updatedAt: new Date().toISOString(),
  };
}

function uploadDevArtifacts(opts, effectiveRepo, fileSpecs, { env = process.env, run, existsSync = fs.existsSync }) {
  const accountId = (env.CLOUDFLARE_ACCOUNT_ID || "").trim();
  const apiToken = (env.ZAN_ENGINE_CF_API_TOKEN || env.CLOUDFLARE_API_TOKEN || "").trim();
  if (accountId && apiToken) {
    const uploadScript = path.join(effectiveRepo, "engine", "scripts", "upload-engine-r2.mjs");
    const args = [uploadScript, "--allow-overwrite", "--r2-base-url", opts.r2BaseUrl];
    for (const { localPath, r2Key } of fileSpecs) {
      args.push("--file", `${localPath}:${r2Key}`);
    }
    run(process.execPath, args, { stdio: "inherit", env });
    return "api";
  }
  const wranglerBin = findInPath("wrangler", { env, existsSync });
  if (wranglerBin) {
    const bucket = (env.ZAN_ENGINE_R2_BUCKET || DEFAULT_R2_BUCKET).trim();
    for (const { localPath, r2Key } of fileSpecs) {
      run(wranglerBin, ["r2", "object", "put", `${bucket}/${r2Key}`, "--file", localPath, "--remote"], {
        stdio: "inherit",
        env,
      });
    }
    return "wrangler";
  }
  throw new Error(
    "Cannot upload to R2: set CLOUDFLARE_ACCOUNT_ID + ZAN_ENGINE_CF_API_TOKEN (or CLOUDFLARE_API_TOKEN), or install wrangler",
  );
}

async function syncHitToR2({ cacheHit, opts, engineKey, hostDir, buildJson, keyInfo, remoteBuildJsonUrl, env, run, fetchImpl, existsSync }) {
  if (!opts.uploadR2) return { uploadMethod: null, buildJson };
  const stage = fs.mkdtempSync(path.join(os.tmpdir(), `zan-ensure-upload-${engineKey}-`));
  try {
    const files = [];
    let effectiveBuild = buildJson;
    if (cacheHit === "local") {
      const existingRemote = await probeRemoteBuildJson(remoteBuildJsonUrl, fetchImpl);
      if (existingRemote) {
        effectiveBuild = existingRemote;
      } else {
        const tarPath = path.join(stage, `zan-engine-${PLATFORM}.tar.gz`);
        run("tar", ["-C", hostDir, "-czf", tarPath, "Chromium.app"], { stdio: "inherit" });
        const { sha256, size } = hashFile(tarPath);
        const r2TarballKey = `dev/${engineKey}/zan-engine-${PLATFORM}.tar.gz`;
        effectiveBuild = { ...buildJson, engineKey, url: r2TarballKey, sha256, size };
        const buildJsonPath = path.join(stage, "build.json");
        fs.writeFileSync(buildJsonPath, `${JSON.stringify(effectiveBuild, null, 2)}\n`);
        files.push({ localPath: tarPath, r2Key: r2TarballKey });
        files.push({ localPath: buildJsonPath, r2Key: `dev/${engineKey}/build.json` });
      }
    }
    if (opts.updateMainPointer) {
      const mainPtrPath = path.join(stage, "main.json");
      fs.writeFileSync(mainPtrPath, `${JSON.stringify(buildMainPointer(engineKey, effectiveBuild, keyInfo), null, 2)}\n`);
      files.push({ localPath: mainPtrPath, r2Key: "dev/main.json" });
    }
    if (files.length === 0) return { uploadMethod: null, buildJson: effectiveBuild };
    const uploadMethod = uploadDevArtifacts(opts, opts.repoDir, files, { env, run, existsSync });
    return { uploadMethod, buildJson: effectiveBuild };
  } finally {
    fs.rmSync(stage, { recursive: true, force: true });
  }
}

export function buildLockedReenterArgs(opts, engineKey, resultOutPath) {
  const innerArgs = [
    fileURLToPath(import.meta.url),
    "--no-lock",
    "--ref",
    opts.ref,
    "--repo",
    opts.repoDir,
    ...(opts.builderRepo ? ["--builder-repo", opts.builderRepo] : []),
    "--chromium-src",
    opts.chromiumSrc,
    "--hosts-dir",
    opts.hostsDir,
    "--r2-base-url",
    opts.r2BaseUrl,
    "--max-local-hosts",
    String(opts.maxLocalHosts),
    "--gn-profile",
    opts.gnProfile,
    ...(opts.jobs ? ["--jobs", String(opts.jobs)] : []),
    ...(opts.uploadR2 ? ["--upload-r2"] : []),
    ...(opts.updateMainPointer ? ["--update-main-pointer"] : []),
    "--result-out",
    resultOutPath,
  ];
  return [
    ...(opts.nonblock ? ["--nonblock"] : []),
    "--label",
    `ensure-${engineKey}`,
    "--",
    process.execPath,
    ...innerArgs,
  ];
}

function finalizeResult(opts, res) {
  if (opts.resultOut) {
    fs.mkdirSync(path.dirname(opts.resultOut), { recursive: true });
    fs.writeFileSync(opts.resultOut, `${JSON.stringify(res, null, 2)}\n`);
  }
  return res;
}

export async function ensureMacHost(
  opts,
  {
    run = execFileSync,
    fetchImpl = fetch,
    log = console.log,
    env = process.env,
    existsSync = fs.existsSync,
    computeKey = computeEngineKey,
  } = {},
) {
  const keyInfo = computeKey(opts.repoDir, opts.ref, PLATFORM, opts.gnProfile);
  const engineKey = keyInfo.key;
  const hostDir = path.join(opts.hostsDir, engineKey);
  const r2Base = opts.r2BaseUrl.replace(/\/+$/, "");
  const remoteBuildJsonUrl = `${r2Base}/dev/${engineKey}/build.json`;

  if (opts.dryRun) {
    const plan = {
      dryRun: true,
      engineKey,
      keyInfo,
      hostDir,
      remoteBuildJsonUrl,
      lockCmd: opts.lockCmd || null,
      nonblock: opts.nonblock,
      uploadR2: opts.uploadR2,
      updateMainPointer: opts.updateMainPointer,
      maxLocalHosts: opts.maxLocalHosts,
    };
    log(JSON.stringify(plan, null, 2));
    return finalizeResult(opts, { status: "dry-run", ...plan });
  }

  // Fast path 1: local immutable host store (0 lock, 0 compile; double-check when re-entered under lock).
  if (isHostReady(hostDir, existsSync)) {
    touchHostMtime(hostDir);
    const localBuild = JSON.parse(fs.readFileSync(path.join(hostDir, "build.json"), "utf8"));
    const { uploadMethod, buildJson } = await syncHitToR2({
      cacheHit: "local",
      opts,
      engineKey,
      hostDir,
      buildJson: localBuild,
      keyInfo,
      remoteBuildJsonUrl,
      env,
      run,
      fetchImpl,
      existsSync,
    });
    return finalizeResult(opts, { status: "ready", cacheHit: "local", engineKey, hostDir, buildJson, uploadMethod });
  }

  // Fast path 2: R2 dev/<key>/build.json (0 lock, 0 compile; fail-open on probe failure).
  const remoteBuild = await probeRemoteBuildJson(remoteBuildJsonUrl, fetchImpl);
  if (remoteBuild) {
    const tarUrl = remoteBuild.url.startsWith("http")
      ? remoteBuild.url
      : `${r2Base}/${remoteBuild.url.replace(/^\/+/, "")}`;
    const dlStage = fs.mkdtempSync(path.join(os.tmpdir(), `zan-r2-host-${engineKey}-`));
    try {
      const tarPath = path.join(dlStage, `zan-engine-${PLATFORM}.tar.gz`);
      await downloadAndVerify(tarUrl, tarPath, remoteBuild.sha256, fetchImpl);
      materializeHostFromTarball(tarPath, opts.hostsDir, engineKey, remoteBuild, run);
      pruneLocalHosts(opts.hostsDir, opts.maxLocalHosts, engineKey);
      const { uploadMethod } = await syncHitToR2({
        cacheHit: "r2",
        opts,
        engineKey,
        hostDir,
        buildJson: remoteBuild,
        keyInfo,
        remoteBuildJsonUrl,
        env,
        run,
        fetchImpl,
        existsSync,
      });
      return finalizeResult(opts, { status: "ready", cacheHit: "r2", engineKey, hostDir, buildJson: remoteBuild, uploadMethod });
    } finally {
      fs.rmSync(dlStage, { recursive: true, force: true });
    }
  }

  // Miss with lock enabled: acquire zan-chromium-lock ONCE and re-enter --no-lock so double-check,
  // builderRepo checkout, build-mac-host.mjs, and materialization share one atomic critical section.
  if (opts.lockCmd) {
    const lockStage = fs.mkdtempSync(path.join(os.tmpdir(), `zan-ensure-lock-${engineKey}-`));
    const resultOutPath = path.join(lockStage, "result.json");
    try {
      run(opts.lockCmd, buildLockedReenterArgs(opts, engineKey, resultOutPath), { stdio: "inherit", env });
      if (fs.existsSync(resultOutPath)) {
        return finalizeResult(opts, JSON.parse(fs.readFileSync(resultOutPath, "utf8")));
      }
      const buildJson = isHostReady(hostDir, existsSync)
        ? JSON.parse(fs.readFileSync(path.join(hostDir, "build.json"), "utf8"))
        : null;
      return finalizeResult(opts, { status: "ready", cacheHit: "miss", engineKey, hostDir, buildJson, uploadMethod: null });
    } catch (err) {
      if (err?.status === LOCK_BUSY_EXIT_CODE) {
        return finalizeResult(opts, { status: "busy", cacheHit: null, engineKey, hostDir });
      }
      throw err;
    } finally {
      fs.rmSync(lockStage, { recursive: true, force: true });
    }
  }

  // Miss inside locked critical section (or --no-lock): checkout builderRepo, build, materialize, prune, upload.
  const effectiveRepo = opts.builderRepo || opts.repoDir;
  const engineVersion = `dev-${engineKey}-m${keyInfo.chromiumVersion}`;
  const buildStage = fs.mkdtempSync(path.join(os.tmpdir(), `zan-ensure-build-${engineKey}-`));
  try {
    if (opts.builderRepo) {
      prepareBuilderRepo(opts, keyInfo.zanCommit, run);
    }

    const buildOutDir = path.join(buildStage, "out");
    const manifestOutPath = path.join(buildStage, "darwin-arm64.manifest.json");
    const buildArgs = [
      path.join(effectiveRepo, "engine", "scripts", "build-mac-host.mjs"),
      "--chromium-src",
      opts.chromiumSrc,
      "--gn-profile",
      opts.gnProfile,
      "--engine-version",
      engineVersion,
      "--out-dir",
      buildOutDir,
      "--manifest-out",
      manifestOutPath,
      ...(opts.jobs ? ["--jobs", String(opts.jobs)] : []),
    ];
    run(process.execPath, buildArgs, { stdio: "inherit", env });

    const snippet = JSON.parse(fs.readFileSync(manifestOutPath, "utf8"));
    const tarballPath = path.join(buildOutDir, `zan-engine-${engineVersion}-${PLATFORM}.tar.gz`);
    const r2TarballKey = `dev/${engineKey}/zan-engine-${PLATFORM}.tar.gz`;
    const buildJson = {
      ...snippet,
      engineKey,
      engineVersion,
      chromiumVersion: keyInfo.chromiumVersion,
      url: r2TarballKey,
      keyInfo,
      builtAt: new Date().toISOString(),
    };

    materializeHostFromTarball(tarballPath, opts.hostsDir, engineKey, buildJson, run);
    pruneLocalHosts(opts.hostsDir, opts.maxLocalHosts, engineKey);

    let uploadMethod = null;
    if (opts.uploadR2) {
      const buildJsonPath = path.join(hostDir, "build.json");
      const files = [
        { localPath: tarballPath, r2Key: r2TarballKey },
        { localPath: buildJsonPath, r2Key: `dev/${engineKey}/build.json` },
      ];
      if (opts.updateMainPointer) {
        const mainPtrPath = path.join(buildStage, "main.json");
        fs.writeFileSync(mainPtrPath, `${JSON.stringify(buildMainPointer(engineKey, buildJson, keyInfo), null, 2)}\n`);
        files.push({ localPath: mainPtrPath, r2Key: "dev/main.json" });
      }
      uploadMethod = uploadDevArtifacts(opts, effectiveRepo, files, { env, run, existsSync });
    }

    return finalizeResult(opts, { status: "ready", cacheHit: "miss", engineKey, hostDir, buildJson, uploadMethod });
  } finally {
    fs.rmSync(buildStage, { recursive: true, force: true });
  }
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  try {
    const opts = parseEnsureArgs(process.argv.slice(2));
    const res = await ensureMacHost(opts);
    if (res.status === "busy") {
      console.log(JSON.stringify({ status: "busy", engineKey: res.engineKey }));
      process.exitCode = LOCK_BUSY_EXIT_CODE;
    } else if (!opts.dryRun) {
      console.log(JSON.stringify(res, null, 2));
    }
  } catch (err) {
    console.error(err instanceof Error ? err.message : String(err));
    process.exitCode = 1;
  }
}
