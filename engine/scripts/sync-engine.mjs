#!/usr/bin/env node
import crypto from "node:crypto";
import fs from "node:fs";
import path from "node:path";
import { execFileSync } from "node:child_process";
import { fileURLToPath } from "node:url";

const rootDir = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", "..");
const manifestPath = path.join(rootDir, "engine-manifest.json");
const manifest = JSON.parse(fs.readFileSync(manifestPath, "utf8"));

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

const cacheDir = path.join(rootDir, ".engine", manifest.engineVersion, platformKey);
const markerPath = path.join(cacheDir, ".sha256");
if (fs.existsSync(markerPath) && fs.readFileSync(markerPath, "utf8").trim() === entry.sha256) {
  console.log(`Zan engine ${manifest.engineVersion} (${platformKey}) is up to date.`);
  process.exit(0);
}

const headers = {};
if (process.env.ZAN_R2_TOKEN) {
  headers.Authorization = `Bearer ${process.env.ZAN_R2_TOKEN}`;
}

const archiveUrl = entry.url.startsWith("http")
  ? entry.url
  : `${manifest.r2BaseUrl.replace(/\/$/, "")}/${entry.url.replace(/^\//, "")}`;

console.log(`Downloading ${archiveUrl} ...`);
const res = await fetch(archiveUrl, { headers });
if (!res.ok) {
  console.error(`Download failed: HTTP ${res.status} ${res.statusText}`);
  process.exit(1);
}

const buf = Buffer.from(await res.arrayBuffer());
const actualSha = crypto.createHash("sha256").update(buf).digest("hex");
if (actualSha !== entry.sha256) {
  console.error(`SHA-256 mismatch: expected ${entry.sha256}, got ${actualSha}`);
  process.exit(1);
}

fs.rmSync(cacheDir, { recursive: true, force: true });
fs.mkdirSync(cacheDir, { recursive: true });
const archivePath = path.join(cacheDir, "engine.tar.zst");
fs.writeFileSync(archivePath, buf);

execFileSync("tar", ["--zstd", "-xf", archivePath, "-C", cacheDir], { stdio: "inherit" });
fs.rmSync(archivePath, { force: true });
fs.writeFileSync(markerPath, `${entry.sha256}\n`);
console.log(`Synced Zan engine ${manifest.engineVersion} (${platformKey}) to ${cacheDir}`);
