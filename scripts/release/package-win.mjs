#!/usr/bin/env node
/**
 * Package standalone Windows x64 portable zip + one-click installer (Zan-Setup-<ver>-win32-x64.exe).
 *
 * Downloads the pinned win32-x64 Chromium M159 host from engine-manifest.json (SHA-256 verified,
 * staged on the same volume as .engine/ to avoid cross-drive renameSync failures on Windows),
 * embeds `zan_invar_shell.dll` (Pion + Invar native GPU UI) alongside `chrome.exe`, writes
 * windowless Launch Zan.vbs & zan.cmd launchers with dedicated `%LOCALAPPDATA%\Zan\User Data`,
 * produces `Zan-<version>-win32-x64.zip`, and builds `Zan-Setup-<version>-win32-x64.exe`
 * (the per-machine ZANSFX02 native GPU installer by default, or the NSIS one with `--installer-format nsis`).
 * With the Certum SimplySign credentials of sign-win.mjs in the environment, every unsigned .exe/.dll of the
 * payload is Authenticode-signed before the zip and the installer are built from it, the uninstaller while NSIS
 * compiles (for ZANSFX02: the uninstaller and the embedded UI before they are packed), and Setup.exe before its
 * .sha256 is written; without them the package is unsigned.
 *
 * Usage:
 *   node scripts/release/package-win.mjs [--version 0.3.3] [--out-dir dist/win32-x64]
 *     [--invar-lib ui/out/zan_invar_shell.dll] [--installer-format nsis|sfx] [--sfx-ui <exe>]
 *     [--skip-build] [--skip-installer] [--require-signing | --skip-signing]
 */
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { execFileSync, spawn } from "node:child_process";
import { fileURLToPath } from "node:url";
import { assertNativeGpuHost, assertNativeInvarLib, resolveHostEngineVersion } from "./native-host-check.mjs";
import { packWinSfx } from "./package-win-sfx.mjs";
import { createWinSigner, CREDENTIAL_ENV_KEYS, withoutPsModulePath } from "./sign-win.mjs";
import { buildWinGoExe } from "./win-go-build.mjs";

const SEMVER_RE = /^[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.-]+)?$/;
const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const rootDir = path.resolve(scriptDir, "..", "..");
const manifest = JSON.parse(fs.readFileSync(path.join(rootDir, "engine-manifest.json"), "utf8"));

const args = process.argv.slice(2);
function readFlag(name, fallback = "") {
  const idx = args.indexOf(name);
  if (idx >= 0 && idx + 1 < args.length) return args[idx + 1];
  const prefixed = args.find((a) => a.startsWith(`${name}=`));
  return prefixed ? prefixed.slice(name.length + 1) : fallback;
}

const rawVersion = (readFlag("--version", process.env.ZAN_VERSION || manifest.appVersion || "0.3.3") || "0.3.3").replace(/^v/, "");
if (!SEMVER_RE.test(rawVersion)) {
  console.error(`Invalid version format "${rawVersion}" (expected semver like 0.3.0 or 0.3.0-rc.1)`);
  process.exit(1);
}
const version = rawVersion;
const outDir = path.resolve(rootDir, readFlag("--out-dir", "dist/win32-x64"));
const invarLibPath = path.resolve(
  rootDir,
  readFlag("--invar-lib", process.env.ZAN_INVAR_LIB || "ui/out/zan_invar_shell.dll"),
);
const chromiumDirArg = readFlag("--chromium-dir", process.env.ZAN_CHROMIUM_DIR || "");
const engineVersionOverride = readFlag("--engine-version", process.env.ZAN_ENGINE_VERSION || "");
const installerFormat = readFlag("--installer-format", process.env.ZAN_WIN_INSTALLER_FORMAT || "sfx").toLowerCase();
const sfxUiArg = readFlag("--sfx-ui", process.env.ZAN_SFX_UI || "");
const sfxUiPath = sfxUiArg
  ? path.resolve(rootDir, sfxUiArg)
  : path.join(rootDir, "installer", "ui", "out", "zan-setup-ui.exe");
const skipBuild = args.includes("--skip-build");
const skipInstaller = args.includes("--skip-installer");

let signer;
try {
  signer = createWinSigner({
    requireSigning: args.includes("--require-signing"),
    skipSigning: args.includes("--skip-signing"),
  });
} catch (err) {
  console.error(`ERROR: ${err.message}`);
  process.exit(1);
}
// The signer keeps the credentials; nothing started from here on (engine sync, Go, tar, makensis) inherits them.
for (const key of CREDENTIAL_ENV_KEYS) {
  delete process.env[key];
}
console.log(
  signer.enabled
    ? "Authenticode signing: enabled (Certum SimplySign through Jsign)."
    : `Authenticode signing: skipped (${signer.reason}); the package will be unsigned.`,
);

function run(cmd, cmdArgs, opts = {}) {
  execFileSync(cmd, cmdArgs, { stdio: "inherit", ...opts });
}

function runAsync(cmd, cmdArgs, opts = {}) {
  return new Promise((resolve, reject) => {
    const child = spawn(cmd, cmdArgs, { stdio: "inherit", ...opts });
    child.on("error", reject);
    child.on("close", (code, signal) => {
      if (code === 0) resolve();
      else reject(new Error(`${cmd} exited with code ${code ?? "null"} (signal ${signal ?? "none"})`));
    });
  });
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
  const cacheDir = path.join(rootDir, ".engine", manifest.engineVersion, "win32-x64");
  run(process.execPath, [
    path.join(rootDir, "engine", "scripts", "sync-engine.mjs"),
    "--platform",
    "win32-x64",
  ]);
  return cacheDir;
}

// 1. Build Pion + Invar native GPU UI DLL unless --skip-build
if (!skipBuild) {
  if (process.platform !== "win32") {
    throw new Error(
      `Cannot build Windows x64 zan_invar_shell.dll on ${process.platform}; pass --skip-build --invar-lib <path/to/zan_invar_shell.dll>.`,
    );
  }
  console.log(`Building native GPU UI DLL (${invarLibPath}) ...`);
  fs.mkdirSync(path.dirname(invarLibPath), { recursive: true });
  const pionc = process.env.PIONC || "pionc";
  // `{ std = true }` dependencies resolve in `$PION_SRC/std`: the std/ fetch-deps.sh pins in ui/deps/pion unless set
  // (as verify-native-ui.sh does).
  const env = { ...process.env };
  if (!env.PION_SRC && fs.existsSync(path.join(rootDir, "ui/deps/pion/std/os/pion.toml"))) {
    env.PION_SRC = path.join(rootDir, "ui/deps/pion");
  }
  run(pionc, ["build", "--no-main", "--emit-cdylib", invarLibPath, "ui/packages/zan_shell"], { cwd: rootDir, env });
}
assertNativeInvarLib(invarLibPath, "win32");

if (installerFormat === "sfx" && !skipInstaller) {
  if (!fs.existsSync(sfxUiPath)) {
    if (!skipBuild && process.platform === "win32") {
      console.log(`Building ZANSFX02 native GPU installer UI (${sfxUiPath}) ...`);
      fs.mkdirSync(path.dirname(sfxUiPath), { recursive: true });
      const pionc = process.env.PIONC || "pionc";
      run(pionc, ["build", "-o", sfxUiPath, "installer/ui"], { cwd: rootDir });
    }
  }
  if (!fs.existsSync(sfxUiPath)) {
    throw new Error(
      `--installer-format sfx requires an embedded UI binary at ${sfxUiPath} ` +
        `(pass --sfx-ui <zan-setup-ui.exe> or set ZAN_SFX_UI); refusing to produce a broken 0-UI installer.`,
    );
  }
}

// 2. Locate win32-x64 Chromium host (explicit --chromium-dir or synced engine-manifest.json)
let chromeRoot = null;
if (chromiumDirArg) {
  const explicitDir = path.resolve(rootDir, chromiumDirArg);
  chromeRoot = findChromeRoot(explicitDir);
  if (!chromeRoot) {
    throw new Error(`Could not locate chrome.exe inside --chromium-dir=${explicitDir}`);
  }
} else {
  const hostCacheDir = await ensureWinHostCache();
  chromeRoot = findChromeRoot(hostCacheDir);
  if (!chromeRoot) {
    throw new Error(`Could not locate chrome.exe inside ${hostCacheDir}`);
  }
}
// Refuse to package a native GPU bundle on top of a pre-3C or plain Chromium host.
assertNativeGpuHost(chromeRoot, "win32");
const resolvedEngineVersion = resolveHostEngineVersion(chromeRoot, "win32", {
  explicitVersion: engineVersionOverride,
  isOverride: Boolean(chromiumDirArg),
  manifestEngineVersion: manifest.engineVersion,
});

const stageRoot = fs.mkdtempSync(path.join(os.tmpdir(), "zan-win-release-"));
try {
  const payloadDir = path.join(stageRoot, "Zan");
  console.log("Staging Windows payload ...");
  copyTree(chromeRoot, payloadDir);
  fs.rmSync(path.join(payloadDir, "zan-shell"), { recursive: true, force: true });
  fs.copyFileSync(invarLibPath, path.join(payloadDir, "zan_invar_shell.dll"));
  fs.writeFileSync(
    path.join(payloadDir, "zan-version.json"),
    `${JSON.stringify({ version, engineVersion: resolvedEngineVersion, hostSource: chromiumDirArg ? "override" : "manifest", platform: "win32-x64", engineBuild: chromiumDirArg ? null : (manifest.artifacts?.["win32-x64"]?.build ?? null) }, null, 2)}\n`,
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
    buildWinGoExe({
      pkg: "./cmd/zan-launcher",
      out: path.join(payloadDir, "ZanLauncher.exe"),
      ldflags: "-H=windowsgui -s -w",
      version,
      description: "Zan",
      filename: "ZanLauncher.exe",
    });
    buildWinGoExe({
      pkg: "./cmd/zan-updater",
      out: path.join(payloadDir, "zan-updater.exe"),
      ldflags: "-s -w",
      version,
      description: "Zan Updater",
      filename: "zan-updater.exe",
    });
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
      '  sh.Run """" & dir & "\\chrome.exe"" --user-data-dir=""" & userData & """", 1, False',
      'End If',
      "",
    ].join("\r\n"),
  );
  fs.writeFileSync(
    path.join(payloadDir, "zan.cmd"),
    '@echo off\r\nif exist "%~dp0ZanLauncher.exe" (\r\n  start "" "%~dp0ZanLauncher.exe" %*\r\n) else (\r\n  start "" "%~dp0chrome.exe" --user-data-dir="%LOCALAPPDATA%\\Zan\\User Data" %*\r\n)\r\n',
  );

  // The tree hash, the zip and the installer below must all be made from the signed files.
  await signer.signTree(payloadDir);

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

  // 3 & 4. Create portable zip and one-click NSIS installer (.exe) concurrently.
  // Both read from the immutable payloadDir, so running them in parallel takes the zip off the critical path.
  const zipOut = path.join(outDir, `Zan-${version}-win32-x64.zip`);
  fs.rmSync(zipOut, { force: true });
  const zipPromise = (async () => {
    if (process.platform === "win32") {
      const winTar = path.join(process.env.SystemRoot || "C:\\Windows", "System32", "tar.exe");
      if (fs.existsSync(winTar)) {
        // Native libarchive tar.exe is 3-5x faster than PowerShell Compress-Archive.
        await runAsync(winTar, ["-a", "-cf", zipOut, "-C", stageRoot, "Zan"]);
      } else {
        await runAsync(
          "powershell",
          [
            "-NoProfile",
            "-Command",
            "Compress-Archive -Path (Join-Path $env:ZAN_ZIP_SRC '*') -DestinationPath $env:ZAN_ZIP_DST -Force",
          ],
          { env: { ...withoutPsModulePath(process.env), ZAN_ZIP_SRC: payloadDir, ZAN_ZIP_DST: zipOut } },
        );
      }
    } else {
      await runAsync("zip", ["-rq", zipOut, "Zan"], { cwd: stageRoot });
    }
    const zipSha = writeSha256(zipOut);
    console.log(`Packaged portable zip: ${zipOut}`);
    console.log(`SHA-256:               ${zipSha}`);
  })();

  const nsisPromise = (async () => {
    if (skipInstaller) return;
    const exeOut = path.join(outDir, `Zan-Setup-${version}-win32-x64.exe`);
    fs.rmSync(exeOut, { force: true });
    if (installerFormat === "sfx") {
      console.log(`Building ZANSFX02 native GPU installer (${path.basename(exeOut)}) ...`);
      // Signs the uninstaller and the UI it packs, then the installer, and reads the signed installer back.
      // The release installer is the per-machine one: %ProgramFiles%\Zan, the layout zan-installer.nsi installs.
      await packWinSfx({ src: payloadDir, version, outPath: exeOut, uiExe: sfxUiPath, scope: "machine", signer });
      const exeSha = writeSha256(exeOut);
      console.log(`Packaged installer:    ${exeOut}`);
      console.log(`SHA-256:               ${exeSha}`);
      return;
    }
    const makensis = findMakensis();
    if (!makensis) {
      throw new Error("makensis not found (install NSIS 3.x or pass --skip-installer for portable zip only)");
    }

    const nsiFile = path.join(scriptDir, "zan-installer.nsi");
    const nsiLines = fs.readFileSync(nsiFile, "utf8").split(/\r?\n/);
    for (let i = 0; i < nsiLines.length; i++) {
      const t = nsiLines[i].trim();
      if ((t.startsWith(";") || t.startsWith("#")) && /\\\s*$/.test(nsiLines[i])) {
        throw new Error(
          `NSIS script ${nsiFile}:${i + 1} has a comment ending with '\\' (swallows next instruction)`,
        );
      }
    }
    console.log(`Building Windows one-click installer (${path.basename(exeOut)}) ...`);
    const nsisArgs = [
      `-DVERSION=${version}`,
      `-DVERSION_NUM=${version.split("-")[0]}.0`,
      `-DSTAGEDIR=${payloadDir}`,
      `-DOUTFILE=${exeOut}`,
    ];
    if (process.env.ZAN_NSIS_SOLID_LZMA === "1") {
      nsisArgs.push("-DZAN_SOLID_LZMA");
    }
    if (signer.enabled) {
      nsisArgs.push(`-DUNINST_SIGN_CMD="${process.execPath}" "${path.join(scriptDir, "sign-win.mjs")}" --require-signing`);
    }
    nsisArgs.push(nsiFile);
    // makensis alone gets the credentials back, to hand them to the uninstaller hook it runs.
    await runAsync(makensis, nsisArgs, { env: { ...process.env, ...signer.credentialEnv } });
    await signer.signFiles([exeOut]);
    const exeSha = writeSha256(exeOut);
    console.log(`Packaged installer:    ${exeOut}`);
    console.log(`SHA-256:               ${exeSha}`);
  })();

  const results = await Promise.allSettled([zipPromise, nsisPromise]);
  const firstErr = results.find((r) => r.status === "rejected");
  if (firstErr) {
    throw firstErr.reason;
  }
} finally {
  fs.rmSync(stageRoot, { recursive: true, force: true });
}
