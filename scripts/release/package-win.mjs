#!/usr/bin/env node
/**
 * Package standalone Windows x64 portable zip + one-click NSIS installer (Zan-Setup-<ver>-win32-x64.exe).
 *
 * Downloads the pinned win32-x64 Chromium M159 host from engine-manifest.json (SHA-256 verified,
 * staged on the same volume as .engine/ to avoid cross-drive renameSync failures on Windows),
 * embeds shell/public into zan-shell/, writes windowless Launch Zan.vbs & zan.cmd launchers with
 * dedicated %LOCALAPPDATA%\Zan\User Data directory, produces Zan-<version>-win32-x64.zip,
 * and invokes makensis to build Zan-Setup-<version>-win32-x64.exe.
 *
 * Usage:
 *   node scripts/release/package-win.mjs [--version 0.3.0] [--out-dir dist/win32-x64] [--skip-build] [--skip-installer]
 */
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { Readable } from "node:stream";
import { pipeline } from "node:stream/promises";
import { execFileSync } from "node:child_process";
import { fileURLToPath } from "node:url";

const SEMVER_RE = /^[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.-]+)?$/;
const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const rootDir = path.resolve(scriptDir, "..", "..");
const shellDir = path.join(rootDir, "shell");
const shellPublicDir = path.join(shellDir, "public");
const manifest = JSON.parse(fs.readFileSync(path.join(rootDir, "engine-manifest.json"), "utf8"));
const shellPkg = JSON.parse(fs.readFileSync(path.join(shellDir, "package.json"), "utf8"));

const args = process.argv.slice(2);
function readFlag(name, fallback = "") {
  const idx = args.indexOf(name);
  if (idx >= 0 && idx + 1 < args.length) return args[idx + 1];
  const prefixed = args.find((a) => a.startsWith(`${name}=`));
  return prefixed ? prefixed.slice(name.length + 1) : fallback;
}

const rawVersion = (readFlag("--version", process.env.ZAN_VERSION || shellPkg.version || "0.3.0") || "0.3.0").replace(/^v/, "");
if (!SEMVER_RE.test(rawVersion)) {
  console.error(`Invalid version format "${rawVersion}" (expected semver like 0.3.0 or 0.3.0-rc.1)`);
  process.exit(1);
}
const version = rawVersion;
const outDir = path.resolve(rootDir, readFlag("--out-dir", "dist/win32-x64"));
const skipBuild = args.includes("--skip-build");
const skipInstaller = args.includes("--skip-installer");

function run(cmd, cmdArgs, opts = {}) {
  execFileSync(cmd, cmdArgs, { stdio: "inherit", ...opts });
}

function sha256File(filePath) {
  const hash = crypto.createHash("sha256");
  hash.update(fs.readFileSync(filePath));
  return hash.digest("hex");
}

function writeSha256(filePath) {
  const hex = sha256File(filePath);
  fs.writeFileSync(`${filePath}.sha256`, `${hex}  ${path.basename(filePath)}\n`);
  return hex;
}

function copyTree(src, dst) {
  fs.mkdirSync(dst, { recursive: true });
  for (const entry of fs.readdirSync(src, { withFileTypes: true })) {
    const s = path.join(src, entry.name);
    const d = path.join(dst, entry.name);
    if (entry.isDirectory()) copyTree(s, d);
    else fs.copyFileSync(s, d);
  }
}

function findChromeRoot(dir) {
  if (fs.existsSync(path.join(dir, "chrome.exe"))) return dir;
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    if (entry.isDirectory()) {
      const candidate = path.join(dir, entry.name);
      if (fs.existsSync(path.join(candidate, "chrome.exe"))) return candidate;
    }
  }
  return null;
}

function findMakensis() {
  const candidates = [
    process.env.MAKENSIS,
    "makensis",
    "makensis.exe",
    "C:\\Program Files (x86)\\NSIS\\makensis.exe",
    "C:\\Program Files\\NSIS\\makensis.exe",
  ].filter(Boolean);
  for (const bin of candidates) {
    try {
      execFileSync(bin, ["-VERSION"], { stdio: "ignore" });
      return bin;
    } catch {
      // try next
    }
  }
  return null;
}

async function ensureWinHostCache() {
  const entry = manifest.artifacts?.["win32-x64"];
  if (!entry?.url || !entry?.sha256) {
    throw new Error("win32-x64 artifact is missing in engine-manifest.json");
  }
  const engineRoot = path.join(rootDir, ".engine", manifest.engineVersion);
  const cacheDir = path.join(engineRoot, "win32-x64");
  const marker = path.join(cacheDir, ".sha256");
  if (fs.existsSync(marker) && fs.readFileSync(marker, "utf8").trim() === entry.sha256) {
    console.log(`Using cached win32-x64 host ${manifest.engineVersion}`);
    return cacheDir;
  }

  const archiveUrl = entry.url.startsWith("http")
    ? entry.url
    : `${manifest.r2BaseUrl.replace(/\/$/, "")}/${entry.url.replace(/^\//, "")}`;
  const headers = {};
  if (process.env.ZAN_R2_TOKEN) headers.Authorization = `Bearer ${process.env.ZAN_R2_TOKEN}`;

  // Stage inside engineRoot (same volume as cacheDir) so renameSync never fails across drives on Windows.
  fs.mkdirSync(engineRoot, { recursive: true });
  const tmpStage = fs.mkdtempSync(path.join(engineRoot, ".stage-win32-x64-"));
  const zipPath = path.join(tmpStage, "host.zip");
  const unpackDir = path.join(tmpStage, "unpacked");
  fs.mkdirSync(unpackDir, { recursive: true });
  try {
    console.log(`Downloading ${archiveUrl} ...`);
    const res = await fetch(archiveUrl, { headers });
    if (!res.ok || !res.body) {
      throw new Error(`Download failed: HTTP ${res.status} ${res.statusText}`);
    }
    const hash = crypto.createHash("sha256");
    const out = fs.createWriteStream(zipPath);
    const readable = Readable.fromWeb(res.body);
    readable.on("data", (chunk) => hash.update(chunk));
    await pipeline(readable, out);

    const actual = hash.digest("hex");
    if (actual !== entry.sha256) {
      throw new Error(`SHA-256 mismatch for win32-x64 host: expected ${entry.sha256}, got ${actual}`);
    }

    if (process.platform === "win32") {
      // Git Bash puts GNU tar before System32; GNU tar treats "D:\..." as a remote host and cannot unzip .zip.
      const winTar = path.join(process.env.SystemRoot || "C:\\Windows", "System32", "tar.exe");
      run(fs.existsSync(winTar) ? winTar : "tar", ["-xf", zipPath, "-C", unpackDir]);
    } else {
      run("unzip", ["-q", zipPath, "-d", unpackDir]);
    }
    fs.writeFileSync(path.join(unpackDir, ".sha256"), `${entry.sha256}\n`);

    const backupDir = `${cacheDir}.old-${process.pid}`;
    if (fs.existsSync(cacheDir)) {
      fs.renameSync(cacheDir, backupDir);
    }
    try {
      fs.renameSync(unpackDir, cacheDir);
    } catch (err) {
      if (fs.existsSync(backupDir) && !fs.existsSync(cacheDir)) {
        fs.renameSync(backupDir, cacheDir);
      }
      throw err;
    }
    fs.rmSync(backupDir, { recursive: true, force: true });
    return cacheDir;
  } finally {
    fs.rmSync(tmpStage, { recursive: true, force: true });
  }
}

// 1. Build shell/public unless --skip-build
if (!skipBuild) {
  console.log("Building shell/public ...");
  run(process.platform === "win32" ? "npm.cmd" : "npm", ["run", "build"], { cwd: shellDir });
}
if (!fs.existsSync(path.join(shellPublicDir, "index.html"))) {
  throw new Error(`Missing built shell at ${shellPublicDir}/index.html`);
}

// 2. Sync pinned win32-x64 host
const hostCacheDir = await ensureWinHostCache();
const chromeRoot = findChromeRoot(hostCacheDir);
if (!chromeRoot) {
  throw new Error(`Could not locate chrome.exe inside ${hostCacheDir}`);
}

const stageRoot = fs.mkdtempSync(path.join(os.tmpdir(), "zan-win-release-"));
try {
  const payloadDir = path.join(stageRoot, "Zan");
  console.log("Staging Windows payload ...");
  copyTree(chromeRoot, payloadDir);
  copyTree(shellPublicDir, path.join(payloadDir, "zan-shell"));
  fs.writeFileSync(
    path.join(payloadDir, "zan-version.json"),
    `${JSON.stringify({ version, engineVersion: manifest.engineVersion, platform: "win32-x64" }, null, 2)}\n`,
  );
  // P1-6: Embed stable zan.ico so Windows shortcuts & ProgID icons survive app-* version rotation.
  const zanIcoSrc = path.join(scriptDir, "zan.ico");
  if (fs.existsSync(zanIcoSrc)) {
    fs.copyFileSync(zanIcoSrc, path.join(payloadDir, "zan.ico"));
  }

  // Compile Windows native GUI ZanLauncher.exe (-H=windowsgui, zero console flash) and zan-updater.exe
  const updaterDir = path.join(rootDir, "updater");
  if (fs.existsSync(path.join(updaterDir, "go.mod"))) {
    console.log("Compiling win32-x64 ZanLauncher.exe & zan-updater.exe ...");
    run(
      "go",
      ["build", "-trimpath", "-ldflags", "-H=windowsgui -s -w", "-o", path.join(payloadDir, "ZanLauncher.exe"), "./cmd/zan-launcher"],
      { cwd: updaterDir, env: { ...process.env, GOOS: "windows", GOARCH: "amd64", CGO_ENABLED: "0" } },
    );
    run(
      "go",
      ["build", "-trimpath", "-ldflags", "-s -w", "-o", path.join(payloadDir, "zan-updater.exe"), "./cmd/zan-updater"],
      { cwd: updaterDir, env: { ...process.env, GOOS: "windows", GOARCH: "amd64", CGO_ENABLED: "0" } },
    );
  }

  // Windowless launcher for portable zip users (delegates to ZanLauncher.exe when present)
  fs.writeFileSync(
    path.join(payloadDir, "Launch Zan.vbs"),
    [
      'Set fso = CreateObject("Scripting.FileSystemObject")',
      'dir = fso.GetParentFolderName(WScript.ScriptFullName)',
      'Set sh = CreateObject("WScript.Shell")',
      'If fso.FileExists(dir & "\\ZanLauncher.exe") Then',
      '  sh.Run """" & dir & "\\ZanLauncher.exe""", 1, False',
      'Else',
      '  localApp = sh.ExpandEnvironmentStrings("%LOCALAPPDATA%")',
      '  userData = localApp & "\\Zan\\User Data"',
      '  sh.Run """" & dir & "\\chrome.exe"" --zan-shell-dir=""" & dir & "\\zan-shell"" --user-data-dir=""" & userData & """", 1, False',
      'End If',
      "",
    ].join("\r\n"),
  );
  fs.writeFileSync(
    path.join(payloadDir, "zan.cmd"),
    '@echo off\r\nif exist "%~dp0ZanLauncher.exe" (\r\n  start "" "%~dp0ZanLauncher.exe" %*\r\n) else (\r\n  start "" "%~dp0chrome.exe" --zan-shell-dir="%~dp0zan-shell" --user-data-dir="%LOCALAPPDATA%\\Zan\\User Data" %*\r\n)\r\n',
  );

  fs.mkdirSync(outDir, { recursive: true });

  if (fs.existsSync(path.join(updaterDir, "go.mod"))) {
    const treeHash = execFileSync(
      "go",
      ["run", "./cmd/zan-release-tool", "tree-hash", "--platform", "win32-x64", "--dir", payloadDir],
      { cwd: updaterDir, encoding: "utf8" },
    ).trim();
    fs.writeFileSync(path.join(outDir, `Zan-${version}-win32-x64.tree-sha256`), `${treeHash}\n`);
    console.log(`Tree SHA-256: ${treeHash}`);
  }

  // 3. Create portable zip (pass paths via env to avoid any PowerShell string interpolation)
  const zipOut = path.join(outDir, `Zan-${version}-win32-x64.zip`);
  fs.rmSync(zipOut, { force: true });
  if (process.platform === "win32") {
    run(
      "powershell",
      [
        "-NoProfile",
        "-Command",
        "Compress-Archive -Path (Join-Path $env:ZAN_ZIP_SRC '*') -DestinationPath $env:ZAN_ZIP_DST -Force",
      ],
      { env: { ...process.env, ZAN_ZIP_SRC: payloadDir, ZAN_ZIP_DST: zipOut } },
    );
  } else {
    run("zip", ["-rq", zipOut, "Zan"], { cwd: stageRoot });
  }
  const zipSha = writeSha256(zipOut);
  console.log(`Packaged portable zip: ${zipOut}`);
  console.log(`SHA-256:               ${zipSha}`);

  // 4. Build one-click NSIS installer (.exe) with Squirrel-style versioned layout (app-<version>\)
  if (!skipInstaller) {
    const makensis = findMakensis();
    if (!makensis) {
      throw new Error("makensis not found (install NSIS 3.x or pass --skip-installer for portable zip only)");
    }

    const exeOut = path.join(outDir, `Zan-Setup-${version}-win32-x64.exe`);
    fs.rmSync(exeOut, { force: true });
    console.log(`Building Windows one-click installer (${path.basename(exeOut)}) ...`);
    run(makensis, [
      `-DVERSION=${version}`,
      `-DSTAGEDIR=${payloadDir}`,
      `-DOUTFILE=${exeOut}`,
      path.join(scriptDir, "zan-installer.nsi"),
    ]);
    const exeSha = writeSha256(exeOut);
    console.log(`Packaged installer:    ${exeOut}`);
    console.log(`SHA-256:               ${exeSha}`);
  }
} finally {
  fs.rmSync(stageRoot, { recursive: true, force: true });
}
