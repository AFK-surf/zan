#!/usr/bin/env node
import crypto from "node:crypto";
import fs from "node:fs";
import path from "node:path";
import { Readable } from "node:stream";
import { pipeline } from "node:stream/promises";
import { execFileSync } from "node:child_process";
import { fileURLToPath } from "node:url";

const rootDir = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", "..");
const manifest = JSON.parse(fs.readFileSync(path.join(rootDir, "engine-manifest.json"), "utf8"));

const platformKey = `${process.platform}-${process.arch}`;
const entry = manifest.artifacts?.[platformKey];
if (!entry) {
  console.error(`Unsupported platform: ${platformKey}`);
  process.exit(1);
}
if (!entry.url || !entry.sha256) {
  console.error(`Artifact for ${platformKey} is not published in engine-manifest.json yet.`);
  process.exit(1);
}

const engineRoot = path.join(rootDir, ".engine", manifest.engineVersion);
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

const archiveUrl = entry.url.startsWith("http")
  ? entry.url
  : `${manifest.r2BaseUrl.replace(/\/$/, "")}/${entry.url.replace(/^\//, "")}`;

fs.mkdirSync(engineRoot, { recursive: true });
const stageDir = fs.mkdtempSync(path.join(engineRoot, `.stage-${platformKey}-`));
const ext = archiveUrl.endsWith(".zip") ? ".zip" : archiveUrl.endsWith(".tar.gz") ? ".tar.gz" : ".tar.zst";
const archivePath = path.join(stageDir, `host${ext}`);
const extractDir = path.join(stageDir, "unpacked");
fs.mkdirSync(extractDir, { recursive: true });

try {
  console.log(`Downloading ${archiveUrl} ...`);
  const res = await fetch(archiveUrl, { headers });
  if (!res.ok || !res.body) {
    throw new Error(`Download failed: HTTP ${res.status} ${res.statusText}`);
  }

  const hash = crypto.createHash("sha256");
  const out = fs.createWriteStream(archivePath);
  const readable = Readable.fromWeb(res.body);
  readable.on("data", (chunk) => hash.update(chunk));
  await pipeline(readable, out);

  const actualSha = hash.digest("hex");
  if (actualSha !== entry.sha256) {
    throw new Error(`SHA-256 mismatch: expected ${entry.sha256}, got ${actualSha}`);
  }

  if (ext === ".zip") {
    if (process.platform === "win32") {
      const winTar = path.join(process.env.SystemRoot || "C:\\Windows", "System32", "tar.exe");
      execFileSync(fs.existsSync(winTar) ? winTar : "tar", ["-xf", archivePath, "-C", extractDir], { stdio: "inherit" });
    } else {
      execFileSync("unzip", ["-q", archivePath, "-d", extractDir], { stdio: "inherit" });
    }
  } else if (ext === ".tar.gz") {
    execFileSync("tar", ["-xzf", archivePath, "-C", extractDir], { stdio: "inherit" });
  } else {
    execFileSync("tar", ["--zstd", "-xf", archivePath, "-C", extractDir], { stdio: "inherit" });
  }

  fs.writeFileSync(path.join(extractDir, ".sha256"), `${entry.sha256}\n`);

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
        { stdio: "ignore" }
      );
    } catch {
      console.warn("Warning: failed to grant AppContainer RX ACL on Windows host cache.");
    }
  }
  console.log(`Synced Zan host ${manifest.engineVersion} (${platformKey}) to ${cacheDir}`);
} finally {
  fs.rmSync(stageDir, { recursive: true, force: true });
}
