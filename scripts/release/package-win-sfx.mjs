#!/usr/bin/env node
// Builds a single-file self-extracting ZANSFX02 Windows installer
// (`Zan-Setup-<version>-win32-x64.exe`) containing:
//   - Go stub (`zan-setup.exe`, -H=windowsgui)
//   - Optional embedded Pion + Invar native GPU UI (`zan-setup-ui.exe`)
//   - Solid tar.zst Zan application payload + SHA-256 verified ZANSFX02 trailer
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { buildWinGoExe } from "./win-go-build.mjs";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const repoDir = path.resolve(scriptDir, "..", "..");

function parseArgs(argv) {
  const out = { src: "", version: "", outPath: "", uiExe: "" };
  for (let i = 2; i < argv.length; i++) {
    const a = argv[i];
    if (a === "--src" && argv[i + 1]) out.src = path.resolve(argv[++i]);
    else if (a === "--version" && argv[i + 1]) out.version = argv[++i];
    else if (a === "--out" && argv[i + 1]) out.outPath = path.resolve(argv[++i]);
    else if (a === "--ui" && argv[i + 1]) out.uiExe = path.resolve(argv[++i]);
  }
  if (!out.src || !out.version || !out.outPath) {
    throw new Error("Usage: node scripts/release/package-win-sfx.mjs --src <stagedDir> --version <ver> --out <out.exe> [--ui <zan-setup-ui.exe>]");
  }
  return out;
}

const opts = parseArgs(process.argv);
const updaterDir = path.join(repoDir, "updater");
const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-sfx-pack-"));

try {
  const stubExe = path.join(tmpDir, "zan-setup.exe");
  const packBin = path.join(tmpDir, process.platform === "win32" ? "zan-setup-pack.exe" : "zan-setup-pack");

  // The stub is both Zan-Setup-<ver>.exe and the installed Uninstall.exe.
  buildWinGoExe({
    pkg: "./cmd/zan-setup",
    out: stubExe,
    ldflags: "-H=windowsgui -s -w",
    version: opts.version,
    description: "Zan Setup",
    filename: "Zan-Setup.exe",
  });
  execFileSync("go", ["build", "-trimpath", "-ldflags", "-s -w", "-o", packBin, "./cmd/zan-setup-pack"], {
    cwd: updaterDir,
    stdio: "inherit",
  });

  const packArgs = [
    "--stub", stubExe,
    "--src", opts.src,
    "--version", opts.version,
    "--out", opts.outPath,
  ];
  if (opts.uiExe) {
    packArgs.push("--ui", opts.uiExe);
  }
  execFileSync(packBin, packArgs, { stdio: "inherit" });
} finally {
  fs.rmSync(tmpDir, { recursive: true, force: true });
}
