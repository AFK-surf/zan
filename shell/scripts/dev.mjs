#!/usr/bin/env node
import fs from "node:fs";
import path from "node:path";
import { execFileSync, spawn } from "node:child_process";
import { fileURLToPath } from "node:url";

const rootDir = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", "..");
const manifest = JSON.parse(fs.readFileSync(path.join(rootDir, "engine-manifest.json"), "utf8"));
const platformKey = `${process.platform}-${process.arch}`;
const cacheDir = path.join(rootDir, ".engine", manifest.engineVersion, platformKey);

execFileSync(process.execPath, [path.join(rootDir, "engine", "scripts", "sync-engine.mjs")], {
  stdio: "inherit",
});

function resolveHostBinary() {
  if (process.platform === "darwin") {
    return path.join(cacheDir, "Chromium.app", "Contents", "MacOS", "Chromium");
  }
  if (process.platform === "win32") {
    const nested = path.join(cacheDir, "zan-host-win32-x64", "chrome.exe");
    if (fs.existsSync(nested)) return nested;
    return path.join(cacheDir, "chrome.exe");
  }
  throw new Error(`Unsupported platform: ${platformKey}`);
}

const bin = resolveHostBinary();
if (!fs.existsSync(bin)) {
  console.error(`Host binary not found at ${bin}`);
  process.exit(1);
}

const shellDir = path.resolve(process.env.ZAN_SHELL_DIR || path.join(rootDir, "shell", "public"));
const profileDir = path.join(rootDir, ".zan-dev-profile");
fs.mkdirSync(profileDir, { recursive: true });

const extraArgs = process.argv.slice(2);
const launchArgs = [
  `--zan-shell-dir=${shellDir}`,
  `--user-data-dir=${profileDir}`,
  "--no-first-run",
  "--no-default-browser-check",
  ...extraArgs,
];

console.log(`Launching Zan host: ${bin}`);
console.log(`Shell dir (hot reload): ${shellDir}`);
const child = spawn(bin, launchArgs, { stdio: "inherit" });
child.on("exit", (code) => process.exit(code ?? 0));
