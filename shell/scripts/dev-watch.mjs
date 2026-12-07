#!/usr/bin/env node
/**
 * One-command frontend + real Chromium host dev loop (`npm run host:dev`):
 * runs `vite build --watch` into `shell/public` and launches the pinned Zan
 * Chromium host pointing at `shell/public` so edits rebuild in ~200ms and can
 * be hot-reloaded with the sidebar ⚡ button (no C++ recompile or restart).
 */
import path from "node:path";
import { spawn } from "node:child_process";
import { fileURLToPath } from "node:url";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const shellDir = path.resolve(scriptDir, "..");
const npmCmd = process.platform === "win32" ? "npm.cmd" : "npm";

let hostProc = null;
let exiting = false;

function shutdown(code = 0) {
  if (exiting) return;
  exiting = true;
  if (hostProc && !hostProc.killed) hostProc.kill("SIGTERM");
  if (!watchProc.killed) watchProc.kill("SIGTERM");
  process.exit(code);
}

const watchProc = spawn(npmCmd, ["exec", "--", "vite", "build", "--watch"], {
  cwd: shellDir,
  stdio: ["ignore", "pipe", "pipe"],
});

function launchHostOnce() {
  if (hostProc || exiting) return;
  hostProc = spawn(process.execPath, [path.join(scriptDir, "dev.mjs"), ...process.argv.slice(2)], {
    cwd: shellDir,
    stdio: "inherit",
  });
  hostProc.on("exit", (code) => shutdown(code ?? 0));
}

watchProc.stdout.on("data", (chunk) => {
  const text = chunk.toString();
  process.stdout.write(text);
  if (text.includes("built in ")) {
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
