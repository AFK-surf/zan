#!/usr/bin/env node
/**
 * Package standalone Windows x64 portable zip + one-click installer (Zan-Setup-<ver>-win32-x64.exe).
 *
 * Downloads the pinned win32-x64 Chromium host from engine-manifest.json (SHA-256 verified,
 * staged on the same volume as .engine/ to avoid cross-drive renameSync failures on Windows),
 * places `zan_remote.dll` and `zan_invar_gpu.dll` beside `chrome.exe`, writes
 * windowless Launch Zan.vbs & zan.cmd launchers with dedicated `%LOCALAPPDATA%\Zan\User Data`,
 * produces `Zan-<version>-win32-x64.zip`, and builds `Zan-Setup-<version>-win32-x64.exe`
 * (the per-machine ZANSFX02 native GPU installer).
 * With the Certum SimplySign credentials of sign-win.mjs in the environment, every unsigned .exe/.dll of the
 * payload is Authenticode-signed before the zip and the installer are built from it, the uninstaller and the
 * embedded UI before they are packed by ZANSFX02, and Setup.exe before its .sha256 is written; without them
 * the package is unsigned.
 *
 * Usage:
 *   node scripts/release/package-win.mjs [--version X.Y.Z] [--out-dir dist/win32-x64]
 *     [--remote-lib ui/out/zan_remote.dll] [--invar-gpu-lib ui/out/zan_invar_gpu.dll]
 *     [--sfx-ui <exe>]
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
import { createWinSigner, CREDENTIAL_ENV_KEYS } from "./sign-win.mjs";
import { buildPionTool, buildWinPionExe } from "./win-pion-build.mjs";
import { assertReleaseVersionMetadata, buildZanVersionMetadata, validateCrashUploadUrl,
  validateReleaseCrashUploadUrl, validateGoogleApiKey, validateGoogleOAuthClientId,
  validateGoogleOAuthClientSecret } from "./version-metadata.mjs";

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
const remoteLibArg = readFlag("--remote-lib", process.env.ZAN_REMOTE_LIB || "");
const invarGpuLibArg = readFlag("--invar-gpu-lib", process.env.ZAN_INVAR_GPU_LIB || "");
const remoteLibPath = path.resolve(rootDir, remoteLibArg || "ui/out/zan_remote.dll");
const invarGpuLibPath = path.resolve(rootDir, invarGpuLibArg || "ui/out/zan_invar_gpu.dll");
const chromiumDirArg = readFlag("--chromium-dir", process.env.ZAN_CHROMIUM_DIR || "");
const engineVersionOverride = readFlag("--engine-version", process.env.ZAN_ENGINE_VERSION || "");
const sfxUiArg = readFlag("--sfx-ui", process.env.ZAN_SFX_UI || "");
const sfxUiPath = sfxUiArg
  ? path.resolve(rootDir, sfxUiArg)
  : path.join(rootDir, "installer", "ui", "out", "zan-setup-ui.exe");
const skipBuild = args.includes("--skip-build");
const skipInstaller = args.includes("--skip-installer");
let crashUploadUrl = "";
// From the environment only, so keys and OAuth credentials are never on a command line.
let googleApiKey = "";
let googleOAuthClientId = "";
let googleOAuthClientSecret = "";
try {
  crashUploadUrl = validateCrashUploadUrl(readFlag("--crash-upload-url", process.env.ZAN_SENTRY_MINIDUMP_URL || ""));
  googleApiKey = validateGoogleApiKey(process.env.ZAN_GOOGLE_API_KEY || "");
  googleOAuthClientId = validateGoogleOAuthClientId(process.env.ZAN_GOOGLE_OAUTH_CLIENT_ID || "");
  googleOAuthClientSecret = validateGoogleOAuthClientSecret(process.env.ZAN_GOOGLE_OAUTH_CLIENT_SECRET || "");
  if (process.env.ZAN_REQUIRE_RELEASE_CONFIG === "1" && !crashUploadUrl) {
    throw new Error("a release candidate needs the crash upload URL (secret ZAN_SENTRY_MINIDUMP_URL)");
  }
  if (process.env.ZAN_REQUIRE_RELEASE_CONFIG === "1") validateReleaseCrashUploadUrl(crashUploadUrl);
  if (process.env.ZAN_REQUIRE_RELEASE_CONFIG === "1" && !googleApiKey) {
    throw new Error("a release candidate needs the Google API key (secret ZAN_GOOGLE_API_KEY)");
  }
  if (process.env.ZAN_REQUIRE_RELEASE_CONFIG === "1" && !googleOAuthClientId) {
    throw new Error("a release candidate needs the Google OAuth client ID (secret ZAN_GOOGLE_OAUTH_CLIENT_ID)");
  }
  if (process.env.ZAN_REQUIRE_RELEASE_CONFIG === "1" && !googleOAuthClientSecret) {
    throw new Error("a release candidate needs the Google OAuth client secret (secret ZAN_GOOGLE_OAUTH_CLIENT_SECRET)");
  }
  if (Boolean(googleOAuthClientId) !== Boolean(googleOAuthClientSecret)) {
    throw new Error("Google OAuth config requires both ZAN_GOOGLE_OAUTH_CLIENT_ID and ZAN_GOOGLE_OAUTH_CLIENT_SECRET");
  }
} catch (err) {
  console.error(`ERROR: ${err.message}`);
  process.exit(1);
}
const crashEnvironment = readFlag("--crash-environment", process.env.ZAN_CRASH_ENVIRONMENT || "");
// A release candidate (release.yml sets this for signed dry runs, releases and tags) must ship the key.
const requireReleaseConfig = process.env.ZAN_REQUIRE_RELEASE_CONFIG === "1";
// Nothing this script starts (pionc, signing, notarization) needs any of these.
delete process.env.ZAN_GOOGLE_API_KEY;
delete process.env.ZAN_GOOGLE_API_KEY_SECRET;
delete process.env.ZAN_GOOGLE_OAUTH_CLIENT_ID;
delete process.env.ZAN_GOOGLE_OAUTH_CLIENT_ID_SECRET;
delete process.env.ZAN_GOOGLE_OAUTH_CLIENT_SECRET;
delete process.env.ZAN_GOOGLE_OAUTH_CLIENT_SECRET_SECRET;
delete process.env.ZAN_SENTRY_MINIDUMP_URL;
delete process.env.ZAN_SENTRY_MINIDUMP_URL_SECRET;
delete process.env.ZAN_REQUIRE_RELEASE_CONFIG;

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
// The signer keeps the credentials; nothing started from here on (engine sync, pionc, tar) inherits them.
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

// 1. Build Pion + Invar Windows Remote GPU UI DLLs unless --skip-build
if (!skipBuild) {
  if (process.platform !== "win32") {
    throw new Error(
      `Cannot build Windows x64 Remote GPU DLLs on ${process.platform}; pass --skip-build --remote-lib <path/to/zan_remote.dll> --invar-gpu-lib <path/to/zan_invar_gpu.dll>.`,
    );
  }
  fs.mkdirSync(path.dirname(remoteLibPath), { recursive: true });
  fs.mkdirSync(path.dirname(invarGpuLibPath), { recursive: true });
  // `{ std = true }` dependencies resolve in `$PION_SRC/std`: the std/ fetch-deps.sh pins in ui/deps/pion unless set
  // (as verify-native-ui.sh does).
  const env = { ...process.env };
  if (!env.PION_SRC && fs.existsSync(path.join(rootDir, "ui/deps/pion/std/os/pion.toml"))) {
    env.PION_SRC = path.join(rootDir, "ui/deps/pion");
  }
  const py = process.env.PYTHON || "python";
  console.log(`Building Windows remote UI DLL (${remoteLibPath}) ...`);
  run(py, [path.join(rootDir, "ui/scripts/build-win-remote.py"), "--out", remoteLibPath], { cwd: rootDir, env });
  console.log(`Building Windows D3D11 replay DLL (${invarGpuLibPath}) ...`);
  run(py, [path.join(rootDir, "ui/scripts/build-win-gpu.py"), "--out", invarGpuLibPath], { cwd: rootDir, env });
}
assertNativeInvarLib(remoteLibPath, "win32");
assertNativeInvarLib(invarGpuLibPath, "win32");

if (!skipInstaller) {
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
      `ZANSFX02 installer packaging requires an embedded UI binary at ${sfxUiPath} ` +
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
  fs.rmSync(path.join(payloadDir, "zan_invar_shell.dll"), { force: true });
  fs.copyFileSync(remoteLibPath, path.join(payloadDir, "zan_remote.dll"));
  fs.copyFileSync(invarGpuLibPath, path.join(payloadDir, "zan_invar_gpu.dll"));
  const versionMeta = buildZanVersionMetadata({
    version,
    engineVersion: resolvedEngineVersion,
    hostSource: chromiumDirArg ? "override" : "manifest",
    platform: "win32-x64",
    engineBuild: chromiumDirArg ? null : (manifest.artifacts?.["win32-x64"]?.build ?? null),
    crashUploadUrl,
    crashEnvironment,
    googleApiKey,
    googleOAuthClientId,
    googleOAuthClientSecret,
  });
  const versionMetaPath = path.join(payloadDir, "zan-version.json");
  fs.writeFileSync(versionMetaPath, `${JSON.stringify(versionMeta, null, 2)}\n`);
  if (requireReleaseConfig) console.log(assertReleaseVersionMetadata(fs.readFileSync(versionMetaPath, "utf8"), { crashUploadUrl, googleApiKey, googleOAuthClientId, googleOAuthClientSecret }));
  // P1-6: Embed stable zan.ico so Windows shortcuts & ProgID icons survive app-* version rotation.
  const zanIcoSrc = path.join(scriptDir, "zan.ico");
  if (fs.existsSync(zanIcoSrc)) {
    fs.copyFileSync(zanIcoSrc, path.join(payloadDir, "zan.ico"));
  }

  // Compile the Pion ZanLauncher.exe (GUI subsystem, zero console flash), zan-updater.exe, and zan-sync.exe
  console.log("Compiling win32-x64 ZanLauncher.exe, zan-updater.exe & zan-sync.exe ...");
  buildWinPionExe({ pkg: "launcher", out: path.join(payloadDir, "ZanLauncher.exe"), version });
  buildWinPionExe({ pkg: "updater", out: path.join(payloadDir, "zan-updater.exe"), version });
  buildPionTool({ pkgDir: path.join(rootDir, "sync", "pion"), out: path.join(payloadDir, "zan-sync.exe") });
  const releaseTool = buildPionTool({ out: path.join(stageRoot, process.platform === "win32" ? "zan-release-tool.exe" : "zan-release-tool") });
  // The Setup's own interface is also the "Updating Zan" window zan-updater relaunch shows (from a copy of its own:
  // run in place it would lock Application\). Signed with the tree; without one, updates go on windowless.
  if (fs.existsSync(sfxUiPath)) {
    fs.copyFileSync(sfxUiPath, path.join(payloadDir, "zan-setup-ui.exe"));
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

  const treeHash = execFileSync(releaseTool, ["tree-hash", "--platform", "win32-x64", "--dir", payloadDir], {
    encoding: "utf8",
  }).trim();
  fs.writeFileSync(path.join(outDir, `Zan-${version}-win32-x64.tree-sha256`), `${treeHash}\n`);
  console.log(`Tree SHA-256: ${treeHash}`);

  // 3 & 4. Create portable zip and one-click ZANSFX02 installer (.exe) concurrently.
  // Both read from the immutable payloadDir, so running them in parallel takes the zip off the critical path.
  const zipOut = path.join(outDir, `Zan-${version}-win32-x64.zip`);
  fs.rmSync(zipOut, { force: true });
  const zipPromise = (async () => {
    await runAsync(releaseTool, ["pack-archive", "--dir", payloadDir, "--archive", zipOut]);
    const zipSha = writeSha256(zipOut);
    console.log(`Packaged portable zip: ${zipOut}`);
    console.log(`SHA-256:               ${zipSha}`);
  })();

  const sfxPromise = (async () => {
    if (skipInstaller) return;
    const exeOut = path.join(outDir, `Zan-Setup-${version}-win32-x64.exe`);
    fs.rmSync(exeOut, { force: true });
    console.log(`Building ZANSFX02 native GPU installer (${path.basename(exeOut)}) ...`);
    // Signs the uninstaller and the UI it packs, then the installer, and reads the signed installer back.
    // The release installer is the per-machine one (%ProgramFiles%\Zan).
    await packWinSfx({ src: payloadDir, version, outPath: exeOut, uiExe: sfxUiPath, scope: "machine", signer, packerExe: releaseTool });
    const exeSha = writeSha256(exeOut);
    console.log(`Packaged installer:    ${exeOut}`);
    console.log(`SHA-256:               ${exeSha}`);
  })();

  const results = await Promise.allSettled([zipPromise, sfxPromise]);
  const firstErr = results.find((r) => r.status === "rejected");
  if (firstErr) {
    throw firstErr.reason;
  }
} finally {
  fs.rmSync(stageRoot, { recursive: true, force: true });
}
