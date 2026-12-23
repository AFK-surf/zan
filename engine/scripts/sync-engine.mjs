#!/usr/bin/env node
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { Readable, Transform } from "node:stream";
import { pipeline } from "node:stream/promises";
import { execFileSync, spawn } from "node:child_process";
import { fileURLToPath } from "node:url";

const entryNow = performance.now();
const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const rootDir = path.resolve(scriptDir, "..", "..");
const argv = process.argv.slice(2);

function readFlag(name, fallback = "") {
  const idx = argv.indexOf(name);
  if (idx >= 0 && idx + 1 < argv.length) return argv[idx + 1];
  const pref = argv.find((a) => a.startsWith(`${name}=`));
  return pref ? pref.slice(name.length + 1) : fallback;
}

const manifestPath = path.resolve(rootDir, readFlag("--manifest", "engine-manifest.json"));
const engineBaseDir = path.resolve(rootDir, readFlag("--engine-dir", ".engine"));
const platformKey = readFlag("--platform", `${process.platform}-${process.arch}`);
const skipDelta = argv.includes("--no-delta") || process.env.ZAN_SYNC_NO_DELTA === "1";
const devMode = argv.includes("--dev");
const devRef = readFlag("--dev-ref", "HEAD");
const repoDir = path.resolve(rootDir, readFlag("--repo", rootDir));

const headers = {};
if (process.env.ZAN_R2_TOKEN) {
  headers.Authorization = `Bearer ${process.env.ZAN_R2_TOKEN}`;
}

function expandHome(p) {
  if (!p) return "";
  if (p === "~") return os.homedir();
  if (p.startsWith("~/")) return path.join(os.homedir(), p.slice(2));
  return p;
}

function resolveHostsDir() {
  const explicit = readFlag("--hosts-dir", "") || process.env.ZAN_LOCAL_HOSTS_DIR || "";
  if (explicit) return path.resolve(expandHome(explicit));
  const defaultDir = path.join(os.homedir(), "zan-hosts");
  return fs.existsSync(defaultDir) ? defaultDir : "";
}

function resolveArtifactUrl(relOrAbs, baseUrl) {
  return relOrAbs.startsWith("http")
    ? relOrAbs
    : `${baseUrl.replace(/\/+$/, "")}/${relOrAbs.replace(/^\/+/, "")}`;
}

function hasCacheBustParam(url) {
  try {
    return new URL(url).searchParams.has("cb");
  } catch {
    return /[?&]cb=/.test(url);
  }
}

async function fetchWith404Retry(url) {
  let fetchUrl = url;
  let res = await fetch(fetchUrl, { headers });
  if (res.status === 404 && !hasCacheBustParam(fetchUrl)) {
    await res.body?.cancel?.().catch(() => {});
    fetchUrl = withCacheBust(url);
    res = await fetch(fetchUrl, { headers });
  }
  if (!res.ok || !res.body) {
    throw new Error(`Download failed: HTTP ${res.status} ${res.statusText}`);
  }
  return res;
}

async function downloadAndVerify(url, dstPath, expectedSha) {
  const t0 = performance.now();
  const res = await fetchWith404Retry(url);
  const hash = crypto.createHash("sha256");
  const out = fs.createWriteStream(dstPath);
  const readable = Readable.fromWeb(res.body);
  const hasher = new Transform({
    transform(chunk, _enc, cb) {
      hash.update(chunk);
      cb(null, chunk);
    },
  });
  await pipeline(readable, hasher, out);
  const actualSha = hash.digest("hex");
  if (actualSha !== expectedSha) {
    throw new Error(`SHA-256 mismatch: expected ${expectedSha}, got ${actualSha}`);
  }
  return Math.round(performance.now() - t0);
}

async function downloadAndUnpackTarGz(url, expectedSha, extractDir) {
  const t0 = performance.now();
  const res = await fetchWith404Retry(url);
  const hash = crypto.createHash("sha256");
  const readable = Readable.fromWeb(res.body);
  const hasher = new Transform({
    transform(chunk, _enc, cb) {
      hash.update(chunk);
      cb(null, chunk);
    },
  });
  const tar = spawn("tar", ["-xzf", "-", "-C", extractDir], {
    stdio: ["pipe", "inherit", "inherit"],
  });
  const tarExit = new Promise((resolve, reject) => {
    tar.once("error", reject);
    tar.once("close", (code, signal) => {
      if (code === 0) resolve();
      else reject(new Error(`tar exited with code ${code ?? "null"}${signal ? ` (signal ${signal})` : ""}`));
    });
  });
  tarExit.catch(() => {});
  try {
    await Promise.all([pipeline(readable, hasher, tar.stdin), tarExit]);
    const actualSha = hash.digest("hex");
    if (actualSha !== expectedSha) {
      throw new Error(`SHA-256 mismatch: expected ${expectedSha}, got ${actualSha}`);
    }
    return Math.round(performance.now() - t0);
  } catch (err) {
    readable.destroy();
    if (tar.exitCode === null && tar.signalCode === null) {
      tar.kill("SIGKILL");
    }
    await tarExit.catch(() => {});
    fs.rmSync(extractDir, { recursive: true, force: true });
    throw err;
  }
}

function unpackArchive(archivePath, ext, extractDir) {
  const t0 = performance.now();
  if (ext === ".zip") {
    if (process.platform === "win32") {
      // Git Bash puts GNU tar before System32; GNU tar treats "D:\..." as a remote host and cannot unzip .zip.
      const winTar = path.join(process.env.SystemRoot || "C:\\Windows", "System32", "tar.exe");
      execFileSync(fs.existsSync(winTar) ? winTar : "tar", ["-xf", archivePath, "-C", extractDir], {
        stdio: "inherit",
      });
    } else {
      execFileSync("unzip", ["-q", archivePath, "-d", extractDir], { stdio: "inherit" });
    }
  } else if (ext === ".tar.gz") {
    execFileSync("tar", ["-xzf", archivePath, "-C", extractDir], { stdio: "inherit" });
  } else {
    execFileSync("tar", ["--zstd", "-xf", archivePath, "-C", extractDir], { stdio: "inherit" });
  }
  return Math.round(performance.now() - t0);
}

function swapIntoCache(extractDir, cacheDir) {
  const t0 = performance.now();
  const oldDir = `${cacheDir}.old-${process.pid}`;
  if (fs.existsSync(cacheDir)) {
    fs.renameSync(cacheDir, oldDir);
  }
  try {
    fs.renameSync(extractDir, cacheDir);
  } catch (err) {
    if (fs.existsSync(oldDir) && !fs.existsSync(cacheDir)) {
      fs.renameSync(oldDir, cacheDir);
    }
    throw err;
  }
  fs.rmSync(oldDir, { recursive: true, force: true });
  const swapMs = Math.round(performance.now() - t0);
  let icaclsMs = 0;
  if (process.platform === "win32") {
    const tIcacls = performance.now();
    try {
      execFileSync(
        "icacls",
        [cacheDir, "/grant", "*S-1-15-2-1:(OI)(CI)(RX)", "*S-1-15-2-2:(OI)(CI)(RX)", "/T", "/Q"],
        { stdio: "ignore" },
      );
    } catch {
      console.warn("Warning: failed to grant AppContainer RX ACL on Windows host cache.");
    }
    icaclsMs = Math.round(performance.now() - tIcacls);
  }
  return { swapMs, icaclsMs };
}

function archiveExtForUrl(url) {
  let pathname = url;
  try {
    pathname = new URL(url).pathname;
  } catch {
    pathname = url.split(/[?#]/)[0];
  }
  return pathname.endsWith(".zip") ? ".zip" : pathname.endsWith(".tar.gz") ? ".tar.gz" : ".tar.zst";
}

function withCacheBust(url) {
  const token = `${Date.now()}-${crypto.randomBytes(6).toString("hex")}`;
  try {
    const parsed = new URL(url);
    parsed.searchParams.set("cb", token);
    return parsed.toString();
  } catch {
    const hashIdx = url.indexOf("#");
    const base = hashIdx >= 0 ? url.slice(0, hashIdx) : url;
    const hash = hashIdx >= 0 ? url.slice(hashIdx) : "";
    const sep = base.includes("?") ? "&" : "?";
    return `${base}${sep}cb=${token}${hash}`;
  }
}

async function runDevSync() {
  const { SHA256_RE, computeEngineKey } = await import("./engine-build-id.mjs");
  const manifest = fs.existsSync(manifestPath) ? JSON.parse(fs.readFileSync(manifestPath, "utf8")) : {};
  const r2BaseUrl = (readFlag("--r2-base-url", "") || manifest.r2BaseUrl || "https://engine.zan.bz").replace(/\/+$/, "");
  const keyInfo = computeEngineKey(repoDir, devRef, platformKey);
  const engineKey = keyInfo.key;
  const devVersion = `dev-${engineKey}`;
  const engineRoot = path.join(engineBaseDir, devVersion);
  const cacheDir = path.join(engineRoot, platformKey);
  const markerPath = path.join(cacheDir, ".sha256");

  if (fs.existsSync(markerPath) && SHA256_RE.test(fs.readFileSync(markerPath, "utf8").trim())) {
    console.log(`Zan dev host ${devVersion} (${platformKey}) is up to date.`);
    return 0;
  }

  fs.mkdirSync(engineRoot, { recursive: true });
  const stageDir = fs.mkdtempSync(path.join(engineRoot, `.stage-${platformKey}-`));
  const extractDir = path.join(stageDir, "unpacked");
  fs.mkdirSync(extractDir, { recursive: true });

  try {
    const hostsDir = resolveHostsDir();
    const localHostDir = hostsDir ? path.join(hostsDir, engineKey) : "";
    const localBuildJsonPath = localHostDir ? path.join(localHostDir, "build.json") : "";
    if (
      localHostDir &&
      fs.existsSync(path.join(localHostDir, ".ready")) &&
      fs.existsSync(localBuildJsonPath) &&
      fs.existsSync(path.join(localHostDir, "Chromium.app"))
    ) {
      const localBuild = JSON.parse(fs.readFileSync(localBuildJsonPath, "utf8"));
      if (!SHA256_RE.test(localBuild?.sha256 || "")) {
        throw new Error(`Invalid sha256 in local host build.json: ${localBuildJsonPath}`);
      }
      fs.cpSync(path.join(localHostDir, "Chromium.app"), path.join(extractDir, "Chromium.app"), {
        recursive: true,
        verbatimSymlinks: true,
      });
      fs.copyFileSync(localBuildJsonPath, path.join(extractDir, "build.json"));
      fs.writeFileSync(path.join(extractDir, ".sha256"), `${localBuild.sha256}\n`);
      swapIntoCache(extractDir, cacheDir);
      console.log(`Synced Zan dev host ${devVersion} (${platformKey}) from local hosts ${localHostDir} to ${cacheDir}`);
      return 0;
    }

    const buildJsonUrl = `${r2BaseUrl}/dev/${engineKey}/build.json`;
    const metaRes = await fetch(withCacheBust(buildJsonUrl), { headers });
    if (!metaRes.ok) {
      console.error(
        `Dev host for engineKey ${engineKey} (${platformKey}, ref=${devRef}) not found at ${buildJsonUrl} (HTTP ${metaRes.status}).\n` +
          `Build and upload it first:\n` +
          `  node engine/scripts/ensure-mac-host.mjs --ref ${devRef} --upload-r2`,
      );
      return 1;
    }
    const buildJson = await metaRes.json();
    if (!buildJson?.url || !SHA256_RE.test(buildJson?.sha256 || "")) {
      throw new Error(`Invalid dev host build.json at ${buildJsonUrl}: missing valid url or sha256`);
    }

    const archiveUrl = resolveArtifactUrl(buildJson.url, r2BaseUrl);
    const ext = archiveExtForUrl(archiveUrl);
    const archivePath = path.join(stageDir, `host${ext}`);
    console.log(`Downloading ${archiveUrl} ...`);
    if (ext === ".tar.gz" && process.platform !== "win32") {
      await downloadAndUnpackTarGz(archiveUrl, buildJson.sha256, extractDir);
    } else {
      await downloadAndVerify(archiveUrl, archivePath, buildJson.sha256);
      unpackArchive(archivePath, ext, extractDir);
    }
    fs.writeFileSync(path.join(extractDir, "build.json"), `${JSON.stringify(buildJson, null, 2)}\n`);
    fs.writeFileSync(path.join(extractDir, ".sha256"), `${buildJson.sha256}\n`);
    swapIntoCache(extractDir, cacheDir);
    console.log(`Synced Zan dev host ${devVersion} (${platformKey}) from R2 to ${cacheDir}`);
    return 0;
  } finally {
    fs.rmSync(stageDir, { recursive: true, force: true });
  }
}

if (devMode) {
  process.exit(await runDevSync());
}

const manifest = JSON.parse(fs.readFileSync(manifestPath, "utf8"));
const entry = manifest.artifacts?.[platformKey];
if (!entry) {
  console.error(`Unsupported platform: ${platformKey}`);
  process.exit(1);
}
if (!entry.url || !entry.sha256) {
  console.error(`Artifact for ${platformKey} is not published in engine-manifest.json yet.`);
  process.exit(1);
}

const engineRoot = path.join(engineBaseDir, manifest.engineVersion);
const cacheDir = path.join(engineRoot, platformKey);
const markerPath = path.join(cacheDir, ".sha256");
if (fs.existsSync(markerPath) && fs.readFileSync(markerPath, "utf8").trim() === entry.sha256) {
  console.log(`Zan host ${manifest.engineVersion} (${platformKey}) is up to date.`);
  process.exit(0);
}

function newestPionMtime(dir) {
  let max = 0;
  for (const ent of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, ent.name);
    if (ent.isDirectory()) {
      max = Math.max(max, newestPionMtime(full));
    } else if (ent.isFile() && (ent.name.endsWith(".pion") || ent.name === "pion.toml" || ent.name === "pion.lock")) {
      max = Math.max(max, fs.statSync(full).mtimeMs);
    }
  }
  return max;
}

function ensureReleaseTool() {
  const pionDir = path.join(rootDir, "updater", "pion");
  if (!fs.existsSync(path.join(pionDir, "pion.toml"))) {
    return null;
  }
  const toolsDir = path.join(engineBaseDir, ".tools");
  const binName = process.platform === "win32" ? "zan-release-tool.exe" : "zan-release-tool";
  const toolBin = path.join(toolsDir, binName);
  const newestSrc = newestPionMtime(pionDir);
  if (fs.existsSync(toolBin) && fs.statSync(toolBin).mtimeMs >= newestSrc) {
    return toolBin;
  }
  fs.mkdirSync(toolsDir, { recursive: true });
  const tmpBin = `${toolBin}.tmp-${process.pid}-${Date.now()}`;
  try {
    // The updater's Pion package, run as zan-release-tool. Built here with no release helper: the real browser
    // cases sync with --no-delta and read nothing of the updater's.
    execFileSync(process.env.PIONC || "pionc", ["build", "--locked", pionDir, "-o", tmpBin], { stdio: "pipe" });
    fs.renameSync(tmpBin, toolBin);
    return toolBin;
  } catch {
    fs.rmSync(tmpBin, { force: true });
    return null;
  }
}

async function tryIncrementalDeltaSync(stageDir, extractDir) {
  if (skipDelta || !Array.isArray(entry.deltas) || entry.deltas.length === 0) {
    return null;
  }
  for (const d of entry.deltas) {
    if (!d?.fromEngineVersion || !d?.url || !d?.sha256) continue;
    const baseDir = path.join(engineBaseDir, d.fromEngineVersion, platformKey);
    const baseMarker = path.join(baseDir, ".sha256");
    if (!fs.existsSync(baseMarker)) continue;

    const toolBin = ensureReleaseTool();
    if (!toolBin) {
      console.log("Skipping incremental engine delta (pionc unavailable); falling back to full download.");
      return null;
    }

    if (entry.treeSha256 && d.toTreeSha256 && d.toTreeSha256 !== entry.treeSha256) {
      console.warn(
        `Skipping delta from ${d.fromEngineVersion}: toTreeSha256 (${d.toTreeSha256}) does not match artifact treeSha256 (${entry.treeSha256}).`,
      );
      continue;
    }

    const deltaUrl = resolveArtifactUrl(d.url, manifest.r2BaseUrl);
    const deltaPath = path.join(stageDir, "engine.zdelta");
    const sizeNote = typeof d.size === "number" && d.size > 0 ? ` (${(d.size / (1024 * 1024)).toFixed(2)} MB)` : "";
    console.log(
      `Applying incremental engine delta ${d.fromEngineVersion} -> ${manifest.engineVersion}${sizeNote} from ${deltaUrl} ...`,
    );
    try {
      const downloadMs = await downloadAndVerify(deltaUrl, deltaPath, d.sha256);
      const tUnpack = performance.now();
      const applyArgs = ["apply-delta", "--old-dir", baseDir, "--delta", deltaPath, "--out-dir", extractDir];
      const expectedTree = entry.treeSha256 || d.toTreeSha256 || "";
      if (expectedTree) {
        applyArgs.push("--expected-tree-sha256", expectedTree);
      }
      execFileSync(toolBin, applyArgs, { stdio: "inherit" });
      return { mode: "delta", downloadMs, unpackMs: Math.round(performance.now() - tUnpack) };
    } catch (err) {
      console.warn(
        `Incremental engine delta from ${d.fromEngineVersion} failed (${err instanceof Error ? err.message : String(err)}); falling back to full download.`,
      );
      fs.rmSync(extractDir, { recursive: true, force: true });
      fs.mkdirSync(extractDir, { recursive: true });
    }
  }
  return null;
}

const syncStart = performance.now();
const syncStartWall = Date.now();
fs.mkdirSync(engineRoot, { recursive: true });
const stageDir = fs.mkdtempSync(path.join(engineRoot, `.stage-${platformKey}-`));
const archiveUrl = resolveArtifactUrl(entry.url, manifest.r2BaseUrl);
const ext = archiveExtForUrl(archiveUrl);
const archivePath = path.join(stageDir, `host${ext}`);
const extractDir = path.join(stageDir, "unpacked");
fs.mkdirSync(extractDir, { recursive: true });

try {
  let timing = await tryIncrementalDeltaSync(stageDir, extractDir);
  const syncedByDelta = timing !== null;
  if (!syncedByDelta) {
    console.log(`Downloading ${archiveUrl} ...`);
    if (ext === ".tar.gz" && process.platform !== "win32") {
      const streamMs = await downloadAndUnpackTarGz(archiveUrl, entry.sha256, extractDir);
      timing = { mode: "stream", downloadUnpackMs: streamMs };
    } else {
      const downloadMs = await downloadAndVerify(archiveUrl, archivePath, entry.sha256);
      const unpackMs = unpackArchive(archivePath, ext, extractDir);
      timing = { mode: "full", downloadMs, unpackMs };
    }
  }

  fs.writeFileSync(path.join(extractDir, ".sha256"), `${entry.sha256}\n`);
  if (syncedByDelta && entry.treeSha256) {
    fs.writeFileSync(path.join(extractDir, ".tree-sha256"), `${entry.treeSha256}\n`);
  }

  const { swapMs, icaclsMs } = swapIntoCache(extractDir, cacheDir);
  const totalMs = Math.round(performance.now() - syncStart);
  const transferTiming =
    timing.mode === "stream"
      ? `download_unpack_ms=${timing.downloadUnpackMs}`
      : `download_ms=${timing.downloadMs} unpack_ms=${timing.unpackMs}`;
  console.log(
    `[timing] sync-engine platform=${platformKey} mode=${timing.mode} ${transferTiming} swap_ms=${swapMs} icacls_ms=${icaclsMs} total_ms=${totalMs}`,
  );
  console.log(
    `Synced Zan host ${manifest.engineVersion} (${platformKey}) via ${syncedByDelta ? "incremental delta" : "full archive"} to ${cacheDir}`,
  );
} finally {
  const tCleanup = performance.now();
  fs.rmSync(stageDir, { recursive: true, force: true });
  const cleanupMs = Math.round(performance.now() - tCleanup);
  const spawnMs = Number(process.env.ZAN_SYNC_SPAWN_MS);
  const preSync = Number.isFinite(spawnMs) && spawnMs > 0 ? ` pre_sync_ms=${Math.round(syncStartWall - spawnMs)}` : "";
  const entryMs = Math.round(syncStart - entryNow);
  console.log(
    `[timing] sync-engine-exit platform=${platformKey}${preSync} entry_ms=${entryMs} cleanup_ms=${cleanupMs} total_with_cleanup_ms=${Math.round(performance.now() - syncStart)}`,
  );
}
