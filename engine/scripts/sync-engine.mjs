#!/usr/bin/env node
import crypto from "node:crypto";
import fs from "node:fs";
import path from "node:path";
import { Readable } from "node:stream";
import { pipeline } from "node:stream/promises";
import { execFileSync } from "node:child_process";
import { fileURLToPath } from "node:url";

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

const headers = {};
if (process.env.ZAN_R2_TOKEN) {
  headers.Authorization = `Bearer ${process.env.ZAN_R2_TOKEN}`;
}

function resolveArtifactUrl(relOrAbs) {
  return relOrAbs.startsWith("http")
    ? relOrAbs
    : `${manifest.r2BaseUrl.replace(/\/$/, "")}/${relOrAbs.replace(/^\//, "")}`;
}

async function downloadAndVerify(url, dstPath, expectedSha) {
  const res = await fetch(url, { headers });
  if (!res.ok || !res.body) {
    throw new Error(`Download failed: HTTP ${res.status} ${res.statusText}`);
  }
  const hash = crypto.createHash("sha256");
  const out = fs.createWriteStream(dstPath);
  const readable = Readable.fromWeb(res.body);
  readable.on("data", (chunk) => hash.update(chunk));
  await pipeline(readable, out);
  const actualSha = hash.digest("hex");
  if (actualSha !== expectedSha) {
    throw new Error(`SHA-256 mismatch: expected ${expectedSha}, got ${actualSha}`);
  }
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
    return false;
  }
  for (const d of entry.deltas) {
    if (!d?.fromEngineVersion || !d?.url || !d?.sha256) continue;
    const baseDir = path.join(engineBaseDir, d.fromEngineVersion, platformKey);
    const baseMarker = path.join(baseDir, ".sha256");
    if (!fs.existsSync(baseMarker)) continue;

    const toolBin = ensureReleaseTool();
    if (!toolBin) {
      console.log("Skipping incremental engine delta (pionc unavailable); falling back to full download.");
      return false;
    }

    if (entry.treeSha256 && d.toTreeSha256 && d.toTreeSha256 !== entry.treeSha256) {
      console.warn(
        `Skipping delta from ${d.fromEngineVersion}: toTreeSha256 (${d.toTreeSha256}) does not match artifact treeSha256 (${entry.treeSha256}).`,
      );
      continue;
    }

    const deltaUrl = resolveArtifactUrl(d.url);
    const deltaPath = path.join(stageDir, "engine.zdelta");
    const sizeNote = typeof d.size === "number" && d.size > 0 ? ` (${(d.size / (1024 * 1024)).toFixed(2)} MB)` : "";
    console.log(
      `Applying incremental engine delta ${d.fromEngineVersion} -> ${manifest.engineVersion}${sizeNote} from ${deltaUrl} ...`,
    );
    try {
      await downloadAndVerify(deltaUrl, deltaPath, d.sha256);
      const applyArgs = ["apply-delta", "--old-dir", baseDir, "--delta", deltaPath, "--out-dir", extractDir];
      const expectedTree = entry.treeSha256 || d.toTreeSha256 || "";
      if (expectedTree) {
        applyArgs.push("--expected-tree-sha256", expectedTree);
      }
      execFileSync(toolBin, applyArgs, { stdio: "inherit" });
      return true;
    } catch (err) {
      console.warn(
        `Incremental engine delta from ${d.fromEngineVersion} failed (${err instanceof Error ? err.message : String(err)}); falling back to full download.`,
      );
      fs.rmSync(extractDir, { recursive: true, force: true });
      fs.mkdirSync(extractDir, { recursive: true });
    }
  }
  return false;
}

fs.mkdirSync(engineRoot, { recursive: true });
const stageDir = fs.mkdtempSync(path.join(engineRoot, `.stage-${platformKey}-`));
const archiveUrl = resolveArtifactUrl(entry.url);
const ext = archiveUrl.endsWith(".zip") ? ".zip" : archiveUrl.endsWith(".tar.gz") ? ".tar.gz" : ".tar.zst";
const archivePath = path.join(stageDir, `host${ext}`);
const extractDir = path.join(stageDir, "unpacked");
fs.mkdirSync(extractDir, { recursive: true });

try {
  const syncedByDelta = await tryIncrementalDeltaSync(stageDir, extractDir);
  if (!syncedByDelta) {
    console.log(`Downloading ${archiveUrl} ...`);
    await downloadAndVerify(archiveUrl, archivePath, entry.sha256);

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
  }

  fs.writeFileSync(path.join(extractDir, ".sha256"), `${entry.sha256}\n`);
  if (syncedByDelta && entry.treeSha256) {
    fs.writeFileSync(path.join(extractDir, ".tree-sha256"), `${entry.treeSha256}\n`);
  }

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
  if (process.platform === "win32") {
    try {
      execFileSync(
        "icacls",
        [cacheDir, "/grant", "*S-1-15-2-1:(OI)(CI)(RX)", "*S-1-15-2-2:(OI)(CI)(RX)", "/T", "/Q"],
        { stdio: "ignore" },
      );
    } catch {
      console.warn("Warning: failed to grant AppContainer RX ACL on Windows host cache.");
    }
  }
  console.log(
    `Synced Zan host ${manifest.engineVersion} (${platformKey}) via ${syncedByDelta ? "incremental delta" : "full archive"} to ${cacheDir}`,
  );
} finally {
  fs.rmSync(stageDir, { recursive: true, force: true });
}
