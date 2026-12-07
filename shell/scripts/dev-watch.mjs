#!/usr/bin/env node
/**
 * One-command frontend + real Chromium host dev loop (`npm run host:dev`):
 * runs `vite build --watch --emptyOutDir false` into `shell/public` and launches
 * the pinned Zan Chromium host pointing at `shell/public` so edits rebuild in
 * ~200ms without emptying `shell/public` mid-reload (works on macOS & Windows).
 */
import fs from "node:fs";
import path from "node:path";
import { spawn } from "node:child_process";
import { fileURLToPath } from "node:url";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const shellDir = path.resolve(scriptDir, "..");
const viteBin = path.join(shellDir, "node_modules", "vite", "bin", "vite.js");

if (!fs.existsSync(viteBin)) {
  console.error(`vite binary not found at ${viteBin}; run 'npm ci' inside shell/ first.`);
  process.exit(1);
}

let hostProc = null;
let exiting = false;
let stdoutBuf = "";

function shutdown(code = 0) {
  if (exiting) return;
  exiting = true;
  if (hostProc && !hostProc.killed) hostProc.kill("SIGTERM");
  if (!watchProc.killed) watchProc.kill("SIGTERM");
  process.exit(code);
}

// Invoke Vite directly via Node (never `npm.cmd` without shell, which fails with EINVAL on Node 20+ Windows).
const watchProc = spawn(
  process.execPath,
  [viteBin, "build", "--watch", "--emptyOutDir", "false"],
  {
    cwd: shellDir,
    stdio: ["ignore", "pipe", "pipe"],
  },
);

watchProc.on("error", (err) => {
  console.error(`Failed to start vite watch: ${err.message}`);
  shutdown(1);
});

function launchHostOnce() {
  if (hostProc || exiting) return;
  hostProc = spawn(process.execPath, [path.join(scriptDir, "dev.mjs"), ...process.argv.slice(2)], {
    cwd: shellDir,
    stdio: "inherit",
  });
  hostProc.on("error", (err) => {
    console.error(`Failed to start Zan host: ${err.message}`);
    shutdown(1);
  });
  hostProc.on("exit", (code) => shutdown(code ?? 0));
}

watchProc.stdout.on("data", (chunk) => {
  const text = chunk.toString();
  process.stdout.write(text);
  stdoutBuf = (stdoutBuf + text).slice(-4096);
  if (stdoutBuf.includes("built in ")) {
    launchHostOnce();
  }
});

watchProc.stderr.on("data", (chunk) => {
  process.stderr.write(chunk);
});

watchProc.on("exit", (code) => {
  if (!exiting) shutdown(code ?? 1);
});

process.on("SIGINT", () => shutdown(0));
process.on("SIGTERM", () => shutdown(0));
