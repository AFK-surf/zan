#!/usr/bin/env node
/**
 * Package standalone double-clickable macOS arm64 Zan.app, drag-to-Applications .dmg, and .tar.gz.
 *
 * Embeds libzan_remote.dylib and libzan_invar_gpu.dylib in Contents/Frameworks,
 * compiles a native arm64 Mach-O
 * ZanLauncher that injects `--user-data-dir` (dedicated Zan profile root),
 * signs inside-out with scoped entitlements (AFK Developer ID when configured, ad-hoc otherwise),
 * notarizes & staples the DMG when configured, and verifies TeamIdentifier when --require-signing is set.
 *
 * Usage:
 *   node scripts/release/package-mac.mjs [--version 0.3.3] [--out-dir dist/darwin-arm64]
 *     [--remote-lib path] [--invar-gpu-lib path] [--skip-build]
 *     [--require-signing] [--require-notarization]
 *     [--stage all|build-app|build-dmg|finalize-dmg --stage-dir <dir>]
 *
 * `--stage all` (the default) does everything in one run, notarizing through notary-mac.mjs. The other stages split
 * that run around Apple's two notarizations so CI can submit each in a step of its own (org ci-policy,
 * docs/ci-template.md of AFK-surf/pion): build-app leaves the signed Zan.app and Zan-notarize.zip in --stage-dir;
 * build-dmg staples the app, writes the .tar.gz and the signed .dmg; finalize-dmg staples and verifies the .dmg,
 * writes its .sha256 and removes --stage-dir.
 */
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { execFileSync, spawn } from "node:child_process";
import { fileURLToPath } from "node:url";
import {
  binaryHasLauncherTrampoline,
  buildTouchIdBrowserEntitlements,
  decodeProvisionProfileCms,
  EXPECTED_MACOS_BUNDLE_ID,
  EXPECTED_MACOS_TEAM_ID,
  getSigningIdentityCertSha256s,
  ICLOUD_PASSKEY_ENTITLEMENT,
  LAUNCHER_TRAMPOLINE_MARKER,
  validateProvisionProfilePlistXml,
} from "./provision-profile-mac.mjs";
import { assertNativeGpuHost, assertNativeInvarLib, resolveHostEngineVersion } from "./native-host-check.mjs";
import { notarizer, notaryBudgetSec, staple } from "./notary-mac.mjs";
import { buildPionTool } from "./win-pion-build.mjs";
import { assertMacSymbolsMatchApp } from "./mac-symbols.mjs";
import { assertReleaseVersionMetadata, buildZanVersionMetadata, validateCrashUploadUrl,
  validateReleaseCrashUploadUrl, validateGoogleApiKey, validateGoogleOAuthClientId,
  validateGoogleOAuthClientSecret } from "./version-metadata.mjs";

const SEMVER_RE = /^[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.-]+)?$/;
const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const rootDir = path.resolve(scriptDir, "..", "..");
export const MAC_APP_ICON_PATH = path.join(scriptDir, "zan.icns");
export const MAC_APP_ICON_ASSETS_PATH = path.join(scriptDir, "Assets.car");
export const MAC_APP_ICON_BUNDLE_PATH = path.join(scriptDir, "Zan.icon");
export const MAC_APP_ICON_NAME = "Zan";
// Finder window of the DMG (dmg/README.md). DS_Store finds its background through this volume name: change them together.
const MAC_DMG_LAYOUT_DIR = path.join(scriptDir, "dmg");
const MAC_DMG_VOLUME_NAME = "Zan";
export const MAC_HELPER_ENTITLEMENTS_PATH = path.join(scriptDir, "entitlements-mac.plist");
export const MAC_HELPER_UTILITY_ENTITLEMENTS_PATH = path.join(scriptDir, "entitlements-mac-helper-utility.plist");

// Exact 11-entry macOS Helpers/ inventory verified against notarized Chromium M159 build 51450239900.
export const EXPECTED_MAC_HELPER_ENTRIES = Object.freeze([
  "Chromium Helper.app",
  "Chromium Helper (Aperitif).app",
  "Chromium Helper (GPU).app",
  "Chromium Helper (Renderer).app",
  "Chromium Helper (Aperitif GPU).app",
  "Chromium Helper (Aperitif Renderer).app",
  "Chromium Helper (Alerts).app",
  "Chromium Helper (Aperitif Alerts).app",
  "app_mode_loader",
  "chrome_crashpad_handler",
  "web_app_shortcut_copier",
]);

const MAC_UTILITY_HELPER_APP_RE = /^.+ Helper(?: \(Aperitif\))?\.app$/;

// Utility helpers host third-party dynamically loaded CDM modules signed by a different Apple Team ID
// under Hardened Runtime, so they receive only disable-library-validation (never JIT or TCC).
export function resolveMacHelperEntitlements(
  entryName,
  {
    jitEntitlementsPath = MAC_HELPER_ENTITLEMENTS_PATH,
    utilityEntitlementsPath = MAC_HELPER_UTILITY_ENTITLEMENTS_PATH,
  } = {},
) {
  if (typeof entryName !== "string" || !entryName.endsWith(".app")) return "";
  if (entryName.includes("Renderer") || entryName.includes("GPU")) return jitEntitlementsPath;
  if (MAC_UTILITY_HELPER_APP_RE.test(entryName)) return utilityEntitlementsPath;
  return "";
}

function decodeXmlEntities(text) {
  return text.replace(/&(lt|gt|quot|apos|amp);/g, (_, e) => ({ lt: "<", gt: ">", quot: '"', apos: "'", amp: "&" })[e]);
}

export function parseMacEntitlementsPlistXml(entXml) {
  if (entXml != null && typeof entXml !== "string") {
    throw new Error(`Expected macOS entitlements plist XML string, got ${typeof entXml}`);
  }
  const src = String(entXml ?? "").trim();
  if (!src) return {};
  let pos = 0;
  const near = () => JSON.stringify(src.slice(pos, pos + 40));
  const skipWs = () => {
    while (pos < src.length) {
      const ws = /^\s+/.exec(src.slice(pos));
      if (ws) { pos += ws[0].length; continue; }
      if (src.startsWith("<!--", pos)) {
        const end = src.indexOf("-->", pos + 4);
        if (end < 0) throw new Error("Unterminated XML comment in entitlements plist");
        pos = end + 3;
        continue;
      }
      break;
    }
  };
  const eat = (re) => { const m = re.exec(src.slice(pos)); if (m) pos += m[0].length; return m; };
  const readTag = (tag) => {
    const open = `<${tag}>`, close = `</${tag}>`;
    if (!src.startsWith(open, pos)) return null;
    const end = src.indexOf(close, pos + open.length);
    if (end < 0) throw new Error(`Unterminated <${tag}> in entitlements plist`);
    const body = src.slice(pos + open.length, end);
    if (body.includes("<")) throw new Error(`Malformed <${tag}> in entitlements plist`);
    pos = end + close.length;
    return decodeXmlEntities(body);
  };
  const parseValue = () => {
    skipWs();
    if (eat(/^<true\s*\/>/)) return true;
    if (eat(/^<false\s*\/>/)) return false;
    if (eat(/^<string\s*\/>/)) return "";
    const str = readTag("string");
    if (str !== null) return str;
    if (eat(/^<array\s*\/>/)) return [];
    if (src.startsWith("<array>", pos)) {
      pos += 7;
      const arr = [];
      for (;;) {
        skipWs();
        if (src.startsWith("</array>", pos)) { pos += 8; return arr; }
        arr.push(parseValue());
      }
    }
    if (/^<dict(?:\s*\/>|>)/.test(src.slice(pos))) return parseDict();
    throw new Error(`Unsupported or malformed plist value near ${near()}`);
  };
  const parseDict = () => {
    skipWs();
    if (eat(/^<dict\s*\/>/)) return {};
    if (!src.startsWith("<dict>", pos)) throw new Error(`Expected <dict> in entitlements plist near ${near()}`);
    pos += 6;
    const dict = {};
    for (;;) {
      skipWs();
      if (src.startsWith("</dict>", pos)) { pos += 7; return dict; }
      const key = readTag("key");
      if (key === null) throw new Error(`Expected <key> or </dict> in entitlements plist near ${near()}`);
      if (!key) throw new Error("Empty <key> in entitlements plist");
      if (Object.hasOwn(dict, key)) throw new Error(`Duplicate plist <key> ${JSON.stringify(key)}`);
      Object.defineProperty(dict, key, { value: parseValue(), enumerable: true, writable: true, configurable: true });
    }
  };

  skipWs();
  if (src.startsWith("<?", pos)) {
    const end = src.indexOf("?>", pos + 2);
    if (end < 0) throw new Error("Unterminated XML declaration in entitlements plist");
    pos = end + 2;
    skipWs();
  }
  if (src.startsWith("<!DOCTYPE", pos)) {
    const end = src.indexOf(">", pos + 9);
    if (end < 0) throw new Error("Unterminated <!DOCTYPE> in entitlements plist");
    pos = end + 1;
    skipWs();
  }
  const plistOpen = eat(/^<plist(?:\s[^<>]*?)?>/);
  if (!plistOpen || plistOpen[0].endsWith("/>")) throw new Error(`Expected <plist> root element near ${near()}`);
  const rootDict = parseDict();
  skipWs();
  if (!src.startsWith("</plist>", pos)) throw new Error(`Expected </plist> near ${near()}`);
  pos += 8;
  skipWs();
  if (pos !== src.length) throw new Error(`Unexpected trailing content in entitlements plist near ${near()}`);
  return rootDict;
}

function entitlementValuesEqual(a, b) {
  if (a === b) return true;
  if (Array.isArray(a) && Array.isArray(b)) {
    return a.length === b.length && a.every((v, i) => entitlementValuesEqual(v, b[i]));
  }
  if (a && b && typeof a === "object" && typeof b === "object" && !Array.isArray(a) && !Array.isArray(b)) {
    const ak = Object.keys(a).sort(), bk = Object.keys(b).sort();
    return ak.length === bk.length && ak.every((k, i) => k === bk[i] && entitlementValuesEqual(a[k], b[k]));
  }
  return false;
}

export function assertSignedMacHelperEntitlements(
  entryName,
  entXml,
  { isStandaloneBinary = false, jitEntitlements = null, utilityEntitlements = null } = {},
) {
  if (typeof entryName !== "string" || !entryName.trim()) {
    throw new Error(`Expected macOS helper name, got ${JSON.stringify(entryName)}`);
  }
  const actual = parseMacEntitlementsPlistXml(entXml);
  let expected = {};
  if (!isStandaloneBinary && entryName.endsWith(".app")) {
    if (entryName.includes("Renderer") || entryName.includes("GPU")) {
      expected = jitEntitlements ?? parseMacEntitlementsPlistXml(fs.readFileSync(MAC_HELPER_ENTITLEMENTS_PATH, "utf8"));
    } else if (MAC_UTILITY_HELPER_APP_RE.test(entryName)) {
      expected = utilityEntitlements ?? parseMacEntitlementsPlistXml(fs.readFileSync(MAC_HELPER_UTILITY_ENTITLEMENTS_PATH, "utf8"));
    }
  }
  for (const reqKey of Object.keys(expected).sort()) {
    if (!Object.hasOwn(actual, reqKey)) throw new Error(`Signed ${entryName} is missing required entitlement ${reqKey}`);
    if (!entitlementValuesEqual(actual[reqKey], expected[reqKey])) {
      throw new Error(`Signed ${entryName} entitlement ${reqKey} expected ${JSON.stringify(expected[reqKey])}, got ${JSON.stringify(actual[reqKey])}`);
    }
  }
  for (const actualKey of Object.keys(actual).sort()) {
    if (!Object.hasOwn(expected, actualKey)) throw new Error(`Signed ${entryName} has unexpected entitlement ${actualKey}`);
  }
  return actual;
}

export function verifySignedMacHelpersDir(
  helpersDir,
  {
    appTeam,
    readTeam,
    readEntitlementsXml,
    isDeveloperId = true,
    jitEntitlements = null,
    utilityEntitlements = null,
    expectedEntries = EXPECTED_MAC_HELPER_ENTRIES,
  } = {},
) {
  if (!isDeveloperId) {
    return { checkedUtilityHelpers: 0, checkedRendererGpuHelpers: 0, checkedOtherAppHelpers: 0, checkedStandaloneBinaries: 0 };
  }
  if (!helpersDir || !fs.existsSync(helpersDir) || !fs.statSync(helpersDir).isDirectory()) {
    throw new Error(`Missing signed macOS Helpers directory: ${JSON.stringify(helpersDir || "")}`);
  }
  const expectedSet = expectedEntries === null ? null : new Set(expectedEntries);
  const entries = fs.readdirSync(helpersDir).sort();
  const actualSet = new Set(entries);
  let checkedUtilityHelpers = 0, checkedRendererGpuHelpers = 0, checkedOtherAppHelpers = 0, checkedStandaloneBinaries = 0;
  for (const entry of entries) {
    const helperFull = path.join(helpersDir, entry);
    const st = fs.lstatSync(helperFull);
    if (st.isSymbolicLink()) {
      throw new Error(`Unexpected symlink in signed macOS Helpers directory: ${helperFull}`);
    }
    if (st.isDirectory()) {
      if (!entry.endsWith(".app")) {
        throw new Error(`Unexpected non-.app directory in signed macOS Helpers directory: ${helperFull}`);
      }
      if (expectedSet && !expectedSet.has(entry)) {
        throw new Error(`Unexpected helper .app in signed macOS Helpers directory: ${entry}`);
      }
      if (!appTeam || readTeam(helperFull) !== appTeam) throw new Error(`Signing team mismatch: ${helperFull}`);
      assertSignedMacHelperEntitlements(entry, readEntitlementsXml(helperFull), { jitEntitlements, utilityEntitlements });
      if (entry.includes("Renderer") || entry.includes("GPU")) checkedRendererGpuHelpers += 1;
      else if (MAC_UTILITY_HELPER_APP_RE.test(entry)) checkedUtilityHelpers += 1;
      else checkedOtherAppHelpers += 1;
    } else if (st.isFile()) {
      if (entry.endsWith(".app")) {
        throw new Error(`Expected .app helper to be a directory in signed macOS Helpers directory: ${helperFull}`);
      }
      if ((st.mode & 0o111) === 0) {
        throw new Error(`Unexpected non-executable file in signed macOS Helpers directory: ${helperFull}`);
      }
      if (expectedSet && !expectedSet.has(entry)) {
        throw new Error(`Unexpected standalone binary in signed macOS Helpers directory: ${entry}`);
      }
      if (!appTeam || readTeam(helperFull) !== appTeam) throw new Error(`Signing team mismatch: ${helperFull}`);
      assertSignedMacHelperEntitlements(entry, readEntitlementsXml(helperFull), { isStandaloneBinary: true });
      checkedStandaloneBinaries += 1;
    } else {
      throw new Error(`Unexpected filesystem entry in signed macOS Helpers directory: ${helperFull}`);
    }
  }
  if (expectedSet) {
    const missing = [...expectedSet].filter((e) => !actualSet.has(e)).sort();
    if (missing.length > 0) {
      throw new Error(`Missing expected macOS helper(s) in ${helpersDir}: ${missing.join(", ")}`);
    }
  }
  if (checkedUtilityHelpers < 1) throw new Error(`Expected at least one utility helper .app in ${helpersDir}`);
  if (checkedRendererGpuHelpers < 1) throw new Error(`Expected at least one Renderer/GPU helper .app in ${helpersDir}`);
  return { checkedUtilityHelpers, checkedRendererGpuHelpers, checkedOtherAppHelpers, checkedStandaloneBinaries };
}

export const MAC_BLUETOOTH_USAGE_DESCRIPTION =
  "Zan uses Bluetooth to connect to passkeys and security keys on nearby devices.";

export const PACKAGE_STAGES = ["all", "build-app", "build-dmg", "finalize-dmg"];
export const EXPECTED_MAC_GPU_EXPORTS = Object.freeze(["_zan_gpu_v1", "_zan_gpu_v2"]);

export function parseMacDylibExports(rawExports) {
  return [...new Set(String(rawExports ?? "").trim().split(/\s+/).filter(Boolean))].sort();
}

export function assertMacGpuExports(rawExports, gpuLibPath = "<gpu-dylib>") {
  const actual = parseMacDylibExports(rawExports);
  const expected = [...EXPECTED_MAC_GPU_EXPORTS].sort();
  if (actual.length !== expected.length || actual.some((sym, i) => sym !== expected[i])) {
    throw new Error(
      `Invalid GPU library at ${gpuLibPath}: expected exports [${expected.join(", ")}], got [${actual.join(", ")}] (raw: ${JSON.stringify(String(rawExports ?? "").trim())})`,
    );
  }
  return actual;
}

// `--stage <name>` and `--stage-dir <dir>` (or `--flag=value`): every stage but `all` works in a directory that
// outlives the run, so it must be named.
export function parseStageArgs(args) {
  const read = (name) => {
    const idx = args.indexOf(name);
    if (idx >= 0) {
      if (idx + 1 >= args.length || args[idx + 1].startsWith("--")) throw new Error(`${name} needs a value`);
      return args[idx + 1];
    }
    const prefixed = args.find((a) => a.startsWith(`${name}=`));
    return prefixed === undefined ? "" : prefixed.slice(name.length + 1);
  };
  const stage = read("--stage") || "all";
  if (!PACKAGE_STAGES.includes(stage)) {
    throw new Error(`--stage must be one of ${PACKAGE_STAGES.join(", ")}, got "${stage}"`);
  }
  const stageDir = read("--stage-dir");
  if (stage !== "all" && !stageDir) throw new Error(`--stage ${stage} needs --stage-dir`);
  if (stage === "all" && stageDir) throw new Error("--stage-dir is only for --stage build-app, build-dmg or finalize-dmg");
  return { stage, stageDir };
}

function run(cmd, cmdArgs, opts = {}) {
  execFileSync(cmd, cmdArgs, { stdio: "inherit", ...opts });
}

export function setMacInfoPlistString(plistPath, key, value, runFn = run) {
  runFn("/usr/bin/plutil", ["-replace", key, "-string", value, plistPath], { stdio: "ignore" });
}

// Compile ZanLauncher in two steps (compile .o in a temp dir, then link) so Apple Clang never
// emits a stray ZanLauncher.dSYM next to the binary inside Zan.app/Contents/MacOS/ and keeps
// the .o alive long enough for dsymutil to extract real DWARF line tables before strip -S.
export function compileMacLauncher({ launcherSrc, launcherOut, dsymDir = "", runFn = run } = {}) {
  const objDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-launcher-obj-"));
  try {
    const objectRoot = fs.realpathSync(objDir);
    const objOut = path.join(objectRoot, "zan-launcher-mac.o");
    runFn("clang", ["-c", "-O2", "-gline-tables-only", "-fdebug-compilation-dir=.",
      `-fdebug-prefix-map=${path.dirname(launcherSrc)}=.`, "-Wall", "-Wextra", "-arch", "arm64", launcherSrc, "-o", objOut]);
    runFn("clang", ["-arch", "arm64", "-Xlinker", "-oso_prefix", "-Xlinker", objectRoot + "/", objOut, "-o", launcherOut],
      { env: { ...process.env, ZERO_AR_DATE: "1" } });
    if (dsymDir) {
      fs.mkdirSync(dsymDir, { recursive: true });
      runFn("dsymutil", ["--oso-prepend-path", objectRoot, launcherOut, "-o", path.join(dsymDir, "ZanLauncher.dSYM")]);
    }
    runFn("strip", ["-S", launcherOut]);
    fs.chmodSync(launcherOut, 0o755);
  } finally {
    fs.rmSync(objDir, { recursive: true, force: true });
  }
}

// installer/ui on the shell's pinned Invar (ui/deps.env), as release.yml's
// Windows job links it, with the icon pack fetch-deps.sh writes to installer/deps/icon_pack.
function buildSetupUi(out) {
  const invar = path.join(rootDir, "installer", "deps", "invar");
  if (!fs.existsSync(path.join(rootDir, "ui", "deps", "invar", "packages"))) {
    throw new Error("zan-setup-ui needs the pinned Invar in ui/deps/invar (bash ui/scripts/fetch-deps.sh)");
  }
  // (a link left dangling by an earlier checkout is replaced, never kept: existsSync follows links)
  const linked = (() => { try { return fs.lstatSync(invar).isSymbolicLink(); } catch { return false; } })();
  if (linked && !fs.existsSync(invar)) fs.rmSync(invar, { force: true });
  if (!fs.existsSync(invar)) {
    fs.mkdirSync(path.dirname(invar), { recursive: true });
    fs.symlinkSync(path.join("..", "..", "ui", "deps", "invar"), invar, "dir");
  }
  const env = { ...process.env };
  if (!env.PION_SRC && fs.existsSync(path.join(rootDir, "ui/deps/pion/std/os/pion.toml"))) {
    env.PION_SRC = path.join(rootDir, "ui/deps/pion");
  }
  fs.rmSync(out, { force: true });
  run(process.env.PIONC || "pionc", ["build", "-o", out, "installer/ui"], { cwd: rootDir, env });
  fs.chmodSync(out, 0o755);
}

function readHeaderAscii(filePath, len) {
  const buf = Buffer.alloc(len);
  const fd = fs.openSync(filePath, "r");
  try {
    fs.readSync(fd, buf, 0, len, 0);
  } finally {
    fs.closeSync(fd);
  }
  return buf.toString("ascii");
}

/**
 * Install Zan's native macOS icons into `<appPath>/Contents/Resources/`:
 * - `app.icns` (`CFBundleIconFile = "app.icns"`) for macOS 15 and earlier,
 * - `Assets.car` (`CFBundleIconName = "Zan"`, compiled from `Zan.icon`) for
 *   macOS 26+ Liquid Glass Default / Dark / Clear / Tinted appearances (also
 *   replacing Chromium's upstream blue `Assets.car`),
 * and validate `Info.plist` with `plutil -lint` on macOS.
 */
export function installMacAppIcon(
  appPath,
  {
    iconSrcPath = MAC_APP_ICON_PATH,
    assetsCarSrcPath = MAC_APP_ICON_ASSETS_PATH,
    iconName = MAC_APP_ICON_NAME,
  } = {},
) {
  if (!fs.existsSync(iconSrcPath)) {
    throw new Error(`Missing macOS app icon at ${iconSrcPath}`);
  }
  if (readHeaderAscii(iconSrcPath, 4) !== "icns") {
    throw new Error(`Invalid macOS .icns header in ${iconSrcPath} (expected "icns")`);
  }
  if (!fs.existsSync(assetsCarSrcPath)) {
    throw new Error(`Missing macOS Assets.car at ${assetsCarSrcPath}`);
  }
  if (readHeaderAscii(assetsCarSrcPath, 8) !== "BOMStore") {
    throw new Error(`Invalid macOS Assets.car header in ${assetsCarSrcPath} (expected "BOMStore")`);
  }

  const plistPath = path.join(appPath, "Contents", "Info.plist");
  if (!fs.existsSync(plistPath)) {
    throw new Error(`Missing Info.plist at ${plistPath}`);
  }

  const resourcesDir = path.join(appPath, "Contents", "Resources");
  fs.mkdirSync(resourcesDir, { recursive: true });
  const iconDestPath = path.join(resourcesDir, "app.icns");
  fs.copyFileSync(iconSrcPath, iconDestPath);
  fs.chmodSync(iconDestPath, 0o644);

  const assetsCarDestPath = path.join(resourcesDir, "Assets.car");
  fs.copyFileSync(assetsCarSrcPath, assetsCarDestPath);
  fs.chmodSync(assetsCarDestPath, 0o644);

  run("python3", [
    "-c",
    `
import plistlib, sys
p, icon_name = sys.argv[1], sys.argv[2]
with open(p, "rb") as f:
    data = plistlib.load(f)
data["CFBundleIconFile"] = "app.icns"
data["CFBundleIconName"] = icon_name
with open(p, "wb") as f:
    plistlib.dump(data, f, fmt=plistlib.FMT_XML)
`,
    plistPath,
    iconName,
  ]);
  if (process.platform === "darwin") {
    run("/usr/bin/plutil", ["-lint", plistPath], { stdio: "ignore" });
  }
  return { iconDestPath, assetsCarDestPath, plistPath };
}

async function main() {
// Match the pinned Chromium bundle's LSMinimumSystemVersion across build hosts.
process.env.MACOSX_DEPLOYMENT_TARGET ||= "13.0";
if (process.platform !== "darwin") {
  console.error("package-mac.mjs must run on macOS.");
  process.exit(1);
}

const manifest = JSON.parse(fs.readFileSync(path.join(rootDir, "engine-manifest.json"), "utf8"));

const args = process.argv.slice(2);
let stage;
let stageDir;
try {
  ({ stage, stageDir } = parseStageArgs(args));
} catch (err) {
  console.error(`ERROR: ${err.message}`);
  process.exit(1);
}
const buildsApp = stage === "all" || stage === "build-app";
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
const outDir = path.resolve(rootDir, readFlag("--out-dir", "dist/darwin-arm64"));
const gpuLibPath = path.resolve(rootDir, readFlag("--invar-gpu-lib", "ui/out/libzan_invar_gpu.dylib"));
const remoteLibPath = path.resolve(rootDir, readFlag("--remote-lib", "ui/out/libzan_remote.dylib"));
const chromiumAppArg = readFlag("--chromium-app", process.env.ZAN_CHROMIUM_APP || "");
const legacyName = "libzan_invar_shell.dylib";
const engineVersionOverride = readFlag("--engine-version", process.env.ZAN_ENGINE_VERSION || "");
const skipBuild = args.includes("--skip-build");
const skipDmg = args.includes("--skip-dmg");
const requireSigning = args.includes("--require-signing") || process.env.ZAN_REQUIRE_SIGNING === "1";
const requireNotarization = args.includes("--require-notarization") || process.env.ZAN_REQUIRE_NOTARIZATION === "1";
const requireTouchId = args.includes("--require-touchid") || process.env.ZAN_REQUIRE_TOUCHID === "1";
const provisionProfileArg = readFlag("--provision-profile", process.env.ZAN_MACOS_PROVISION_PROFILE || "");
const provisionProfilePath = provisionProfileArg ? path.resolve(provisionProfileArg) : "";
const dsymDirArg = readFlag("--dsym-dir", process.env.ZAN_DSYM_OUT_DIR || "");
const dsymDir = dsymDirArg ? path.resolve(rootDir, dsymDirArg) : "";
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
const expectedBundleId = EXPECTED_MACOS_BUNDLE_ID;

const signIdentity = process.env.ZAN_MACOS_SIGN_IDENTITY || "-";
const signKeychain = process.env.ZAN_MACOS_KEYCHAIN || "";
const notaryProfile = process.env.ZAN_MACOS_NOTARY_PROFILE || "";
// Seconds the run's two notarizations (Zan.app, then the DMG) may take together, counted from the first upload; the
// one in flight when they are used up fails with its submission id. Apple reports 98% of submissions done in 15
// minutes; the release job's timeout-minutes (45) is this plus the rest of the job, see release.yml.
let notarizeFile;
try {
  notarizeFile = notarizer({
    profile: notaryProfile,
    keychain: signKeychain,
    budgetSec: notaryBudgetSec(process.env.ZAN_MACOS_NOTARY_BUDGET_SEC),
  });
} catch (err) {
  console.error(`ERROR: ${err.message}`);
  process.exit(1);
}
const isDeveloperId = signIdentity !== "-";
const helperEntitlementsPath = MAC_HELPER_ENTITLEMENTS_PATH;
const browserEntitlementsPath = path.join(scriptDir, "entitlements-mac-browser.plist");
const launcherEntitlementsPath = path.join(scriptDir, "entitlements-mac-launcher.plist");

if (requireSigning && !isDeveloperId) {
  console.error("ERROR: --require-signing set, but ZAN_MACOS_SIGN_IDENTITY is not configured (refusing ad-hoc build).");
  process.exit(1);
}
if (requireNotarization && (!isDeveloperId || !notaryProfile || !signKeychain)) {
  console.error("ERROR: --require-notarization set, but Developer ID / notary profile / keychain are not configured.");
  process.exit(1);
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

function codesignTarget(targetPath, { entitlements = "", withJitEntitlements = false, hardenedRuntime = true } = {}) {
  const resolvedEntitlements = entitlements || (withJitEntitlements ? helperEntitlementsPath : "");
  const signArgs = ["--force", "--sign", signIdentity];
  if (isDeveloperId) {
    if (hardenedRuntime) signArgs.push("--options", "runtime");
    signArgs.push("--timestamp");
    if (signKeychain) signArgs.push("--keychain", signKeychain);
    if (resolvedEntitlements) signArgs.push("--entitlements", resolvedEntitlements);
  }
  signArgs.push(targetPath);
  run("codesign", signArgs);
}

function patchInfoPlistStrings(appPath) {
  const resourcesDir = path.join(appPath, "Contents", "Resources");
  if (!fs.existsSync(resourcesDir)) return;
  // Preserve CFBundleGetInfoString ("The Chromium Authors") attribution; only update display name and TCC prompts.
  const brandKeys = new Set(["CFBundleName", "CFBundleDisplayName"]);
  for (const entry of fs.readdirSync(resourcesDir, { withFileTypes: true })) {
    if (!entry.isDirectory() || !entry.name.endsWith(".lproj")) continue;
    const stringsPath = path.join(resourcesDir, entry.name, "InfoPlist.strings");
    if (!fs.existsSync(stringsPath)) continue;
    let parsed;
    try {
      const rawJson = execFileSync("/usr/bin/plutil", ["-convert", "json", "-o", "-", stringsPath], {
        encoding: "utf8",
      });
      parsed = JSON.parse(rawJson);
    } catch {
      continue;
    }
    let changed = false;
    for (const [k, v] of Object.entries(parsed)) {
      if (typeof v !== "string") continue;
      if (brandKeys.has(k)) {
        const next = v.replace(/\bChromium\b/g, "Zan");
        if (next !== v) {
          parsed[k] = next;
          changed = true;
        }
      } else if (k.startsWith("NS") && k.endsWith("UsageDescription")) {
        // Match Chromium even with inflected suffixes (e.g. Estonian/Hungarian/Finnish Chromiumi/Chromiumin).
        const next = v.replace(/Chromium/g, "Zan");
        if (next !== v) {
          parsed[k] = next;
          changed = true;
        }
      }
    }
    if (!changed) continue;
    const tmpJson = `${stringsPath}.tmp.json`;
    fs.writeFileSync(tmpJson, JSON.stringify(parsed));
    try {
      run("/usr/bin/plutil", ["-convert", "binary1", "-o", stringsPath, tmpJson], { stdio: "ignore" });
      run("/usr/bin/plutil", ["-lint", stringsPath], { stdio: "ignore" });
    } finally {
      fs.rmSync(tmpJson, { force: true });
    }
  }
}

function stripUpstreamUrlSchemes(plistPath) {
  run("python3", [
    "-c",
    `
import plistlib, sys
p = sys.argv[1]
with open(p, "rb") as f:
    data = plistlib.load(f)
url_types = data.get("CFBundleURLTypes")
if not isinstance(url_types, list):
    sys.exit(0)
blocked = {"chromium", "chrome"}
next_types = []
for item in url_types:
    if not isinstance(item, dict) or not isinstance(item.get("CFBundleURLSchemes"), list):
        next_types.append(item)
        continue
    filtered = [s for s in item["CFBundleURLSchemes"] if str(s).lower() not in blocked]
    if filtered:
        updated = dict(item)
        updated["CFBundleURLSchemes"] = filtered
        next_types.append(updated)
data["CFBundleURLTypes"] = next_types
with open(p, "wb") as f:
    plistlib.dump(data, f, fmt=plistlib.FMT_XML)
`,
    plistPath,
  ]);
  run("/usr/bin/plutil", ["-lint", plistPath], { stdio: "ignore" });
}

function sleepSync(seconds) {
  if (seconds <= 0) return;
  execFileSync("/bin/sleep", [String(seconds)], { stdio: "ignore" });
}

const shouldNotarize = isDeveloperId && Boolean(notaryProfile) && Boolean(signKeychain);
if (requireNotarization && !shouldNotarize) {
  throw new Error("Notarization required, but Developer ID / notary profile / keychain missing.");
}
// Every stage reads and writes these; only `all` works in a directory of its own.
const stageRoot = stage === "all" ? fs.mkdtempSync(path.join(os.tmpdir(), "zan-mac-release-")) : path.resolve(stageDir);
const appPath = path.join(stageRoot, "Zan.app");
const appZipPath = path.join(stageRoot, "Zan-notarize.zip");
const releaseToolPath = path.join(stageRoot, "zan-release-tool");
const dmgPath = path.join(outDir, `Zan-${version}-darwin-arm64.dmg`);
if (stage === "build-app") {
  if (fs.existsSync(stageRoot) && fs.readdirSync(stageRoot).length > 0) {
    throw new Error(`--stage-dir ${stageRoot} must be empty or absent for --stage build-app`);
  }
  fs.mkdirSync(stageRoot, { recursive: true });
} else if (stage !== "all" && !fs.existsSync(appPath)) {
  throw new Error(`--stage ${stage}: no Zan.app in ${stageRoot} (run --stage build-app first)`);
}

// Steps 1-6 and the notarization upload: assemble, sign and check Zan.app in stageRoot.
function buildApp() {
// 1. Build Pion + Invar native GPU shell library unless --skip-build
if (!skipBuild) {
  if (process.platform !== "darwin") {
    throw new Error(
      `Cannot build macOS UI libraries on ${process.platform}.`,
    );
  }
  fs.mkdirSync(path.join(rootDir, "ui/out"), { recursive: true });
  const pionc = process.env.PIONC || "pionc";
  // `{ std = true }` dependencies resolve in `$PION_SRC/std`: the std/ fetch-deps.sh pins in ui/deps/pion unless set
  // (as verify-native-ui.sh does).
  const env = { ...process.env };
  if (!env.PION_SRC && fs.existsSync(path.join(rootDir, "ui/deps/pion/std/os/pion.toml"))) {
    env.PION_SRC = path.join(rootDir, "ui/deps/pion");
  }
  const dsymEnv = dsymDir ? { ...env, ZAN_DSYM_OUT_DIR: dsymDir } : env;
  run("bash", ["ui/scripts/build-mac-gpu.sh", gpuLibPath], { cwd: rootDir, env: dsymEnv });
  run("bash", ["ui/scripts/build-mac-remote.sh", remoteLibPath], { cwd: rootDir, env: { ...dsymEnv, PIONC: pionc } });
}
assertNativeInvarLib(gpuLibPath, "darwin");
assertNativeInvarLib(remoteLibPath, "darwin");
const remoteExports = execFileSync("nm", ["-gjU", remoteLibPath], { encoding: "utf8" }).trim();
if (remoteExports !== "_zan_remote_v1") throw new Error(`Invalid remote library at ${remoteLibPath}`);
const gpuExports = execFileSync("nm", ["-gjU", gpuLibPath], { encoding: "utf8" }).trim();
assertMacGpuExports(gpuExports, gpuLibPath);
if (fs.readFileSync(remoteLibPath).includes("ZAN_TEST_ACTION_TRACE_FILE")) {
  throw new Error("Refusing to package a trace library");
}

// 2. Locate Chromium host (.app via explicit --chromium-app or synced engine-manifest.json)
let hostAppSrc = "";
if (chromiumAppArg) {
  hostAppSrc = path.resolve(rootDir, chromiumAppArg);
  if (!fs.existsSync(hostAppSrc) || !fs.statSync(hostAppSrc).isDirectory()) {
    throw new Error(`Missing --chromium-app bundle at ${hostAppSrc}`);
  }
} else {
  console.log("Syncing pinned Chromium host ...");
  run(process.execPath, [path.join(rootDir, "engine", "scripts", "sync-engine.mjs")]);

  const hostCacheDir = path.join(rootDir, ".engine", manifest.engineVersion, "darwin-arm64");
  hostAppSrc = fs
    .readdirSync(hostCacheDir)
    .map((n) => path.join(hostCacheDir, n))
    .find((p) => p.endsWith(".app") && fs.statSync(p).isDirectory());
  if (!hostAppSrc) {
    throw new Error(`No .app found inside ${hostCacheDir}`);
  }
}
// Refuse to package a native GPU bundle on top of a pre-3C or plain Chromium host.
assertNativeGpuHost(hostAppSrc, "darwin");
assertNativeGpuHost(hostAppSrc, "darwin", "ZAN_MAC_REMOTE_ONLY_V1");
const resolvedEngineVersion = resolveHostEngineVersion(hostAppSrc, "darwin", {
  explicitVersion: engineVersionOverride,
  isOverride: Boolean(chromiumAppArg),
  manifestEngineVersion: manifest.engineVersion,
});

  console.log(`Cloning ${path.basename(hostAppSrc)} -> Zan.app ...`);
  run("ditto", [hostAppSrc, appPath]);

  const resources = path.join(appPath, "Contents", "Resources");
  fs.rmSync(path.join(resources, "zan-shell"), { recursive: true, force: true });
  const gpuDylibOut = path.join(appPath, "Contents", "Frameworks", "libzan_invar_gpu.dylib");
  const remoteOut = path.join(appPath, "Contents", "Frameworks", "libzan_remote.dylib");
  const libraries = [[gpuLibPath, gpuDylibOut], [remoteLibPath, remoteOut]];
  for (const [src, dest] of libraries) {
    fs.copyFileSync(src, dest);
    fs.chmodSync(dest, 0o755);
  }
  if (fs.readdirSync(appPath, { recursive: true }).some(file => path.basename(file) === legacyName)) {
    throw new Error("Unexpected local Metal library in remote macOS bundle");
  }
  const versionMeta = buildZanVersionMetadata({
    version,
    engineVersion: resolvedEngineVersion,
    hostSource: chromiumAppArg ? "override" : "manifest",
    platform: "darwin-arm64",
    engineBuild: chromiumAppArg ? null : (manifest.artifacts?.["darwin-arm64"]?.build ?? null),
    crashUploadUrl,
    crashEnvironment,
    googleApiKey,
    googleOAuthClientId,
    googleOAuthClientSecret,
  });
  const versionMetaPath = path.join(appPath, "Contents", "Resources", "zan-version.json");
  fs.writeFileSync(versionMetaPath, `${JSON.stringify(versionMeta, null, 2)}\n`);
  if (requireReleaseConfig) console.log(assertReleaseVersionMetadata(fs.readFileSync(versionMetaPath, "utf8"), { crashUploadUrl, googleApiKey, googleOAuthClientId, googleOAuthClientSecret }));

  // 4. Compile native arm64 Mach-O ZanLauncher and the Pion zan-updater
  const launcherSrc = path.join(scriptDir, "zan-launcher-mac.c");
  const launcherOut = path.join(appPath, "Contents", "MacOS", "ZanLauncher");
  console.log("Compiling native arm64 ZanLauncher ...");
  compileMacLauncher({ launcherSrc, launcherOut, dsymDir });

  const updaterOut = path.join(appPath, "Contents", "MacOS", "zan-updater");
  const syncOut = path.join(appPath, "Contents", "MacOS", "zan-sync");
  const setupUiOut = path.join(appPath, "Contents", "MacOS", "zan-setup-ui");
  console.log("Compiling arm64 zan-updater ...");
  buildPionTool({ pkg: "updater", out: updaterOut });
  fs.chmodSync(updaterOut, 0o755);
  console.log("Compiling arm64 zan-sync ...");
  buildPionTool({ pkgDir: path.join(rootDir, "sync", "pion"), out: syncOut });
  fs.chmodSync(syncOut, 0o755);
  // The release tool hashes the stapled bundle below.
  buildPionTool({ out: releaseToolPath });
  // The "Updating Zan" window zan-updater relaunch shows while it applies an update: the Setup's own interface.
  console.log("Compiling arm64 zan-setup-ui ...");
  buildSetupUi(setupUiOut);

  // 5. Patch Info.plist for Zan branding, executable selection, and dedicated CrProductDirName.
  // When the pinned Chromium binary contains ZAN_LAUNCHER_TRAMPOLINE_V1, Chromium itself is
  // CFBundleExecutable (and trampolines once to ZanLauncher for updater/shell setup) so macOS AMFI
  // binds Contents/embedded.provisionprofile directly to the browser executable (Apple TN3125).
  const chromiumBin = path.join(appPath, "Contents", "MacOS", "Chromium");
  const chromiumHasTrampoline = binaryHasLauncherTrampoline(chromiumBin);
  const plistPath = path.join(appPath, "Contents", "Info.plist");
  const setPlist = (key, value) => setMacInfoPlistString(plistPath, key, value);
  setPlist("CFBundleExecutable", chromiumHasTrampoline ? "Chromium" : "ZanLauncher");
  setPlist("CFBundleName", "Zan");
  setPlist("CFBundleDisplayName", "Zan");
  setPlist("CFBundleIdentifier", expectedBundleId);
  setPlist("CrProductDirName", "Zan");
  setPlist("CFBundleShortVersionString", version);
  setPlist("NSBluetoothAlwaysUsageDescription", MAC_BLUETOOTH_USAGE_DESCRIPTION);
  stripUpstreamUrlSchemes(plistPath);
  patchInfoPlistStrings(appPath);
  installMacAppIcon(appPath);

  // 5b. Optional Touch ID provisioning profile: ONLY attach restricted keychain-access-groups
  // when (a) a Developer ID build has a matching provisioning profile AND (b) Chromium is
  // CFBundleExecutable via ZAN_LAUNCHER_TRAMPOLINE_V1 (macOS AMFI rejects restricted entitlements
  // on secondary non-CFBundleExecutable Mach-O binaries in Contents/MacOS).
  let effectiveBrowserEntitlementsPath = browserEntitlementsPath;
  let embeddedTouchIdKeychainGroup = "";
  let embeddedICloudPasskey = false;
  if (requireTouchId && (!provisionProfilePath || !isDeveloperId)) {
    throw new Error("--require-touchid requires Developer ID signing and --provision-profile.");
  }
  if (provisionProfilePath) {
    if (!fs.existsSync(provisionProfilePath)) {
      throw new Error(`Provisioning profile not found: ${provisionProfilePath}`);
    }
    if (!isDeveloperId) {
      console.warn("Skipping --provision-profile on ad-hoc build (requires Developer ID signing).");
    } else if (!chromiumHasTrampoline) {
      const msg =
        `Engine ${manifest.engineVersion} predates ${LAUNCHER_TRAMPOLINE_MARKER} ` +
        `(CFBundleExecutable is ZanLauncher, not Chromium). Per Apple TN3125, skipping ` +
        `restricted Touch ID entitlements to prevent AMFI SIGKILL until engine is rebuilt.`;
      if (requireTouchId) {
        throw new Error(msg);
      }
      console.warn(`WARNING: ${msg}`);
    } else {
      const expectedTeam = process.env.ZAN_MACOS_TEAM_ID || EXPECTED_MACOS_TEAM_ID;
      const cmsXml = decodeProvisionProfileCms(provisionProfilePath);
      const signingCertSha256s = getSigningIdentityCertSha256s(signIdentity, signKeychain);
      const verified = validateProvisionProfilePlistXml(cmsXml, {
        expectedTeam,
        expectedBundleId,
        signingCertSha256s,
      });
      const embeddedDest = path.join(appPath, "Contents", "embedded.provisionprofile");
      fs.copyFileSync(provisionProfilePath, embeddedDest);
      fs.chmodSync(embeddedDest, 0o644);

      const mergedPlistPath = path.join(stageRoot, "entitlements-mac-browser-touchid.plist");
      buildTouchIdBrowserEntitlements(browserEntitlementsPath, mergedPlistPath, {
        appId: verified.appId,
        group: verified.group,
        hasICloudPasskey: verified.hasICloudPasskey,
      });
      effectiveBrowserEntitlementsPath = mergedPlistPath;
      embeddedTouchIdKeychainGroup = verified.group;
      embeddedICloudPasskey = Boolean(verified.hasICloudPasskey);
      console.log(
        `Embedded verified Developer ID provisioning profile "${verified.name}" (expires ${verified.expirationDate}) -> ` +
          `Touch ID group=${verified.group}, iCloud Keychain Passkeys=${embeddedICloudPasskey ? "enabled" : "not-in-profile"}.`,
      );
    }
  }


  // 6. Sign inside-out with role-scoped entitlements (no JIT exception on launcher / crashpad / tools)
  console.log(`Signing Zan.app (${isDeveloperId ? "Developer ID" : "ad-hoc"}) ...`);
  const fwContainer = path.join(appPath, "Contents", "Frameworks");
  const fwBundle = fs
    .readdirSync(fwContainer)
    .map((n) => path.join(fwContainer, n))
    .find((p) => p.endsWith(".framework"));
  let signedHelpersDir = "";

  if (fwBundle) {
    const versionDir = fs.existsSync(path.join(fwBundle, "Versions", manifest.chromiumVersion))
      ? path.join(fwBundle, "Versions", manifest.chromiumVersion)
      : path.join(fwBundle, "Versions", "Current");

    const libDir = path.join(versionDir, "Libraries");
    if (fs.existsSync(libDir)) {
      for (const entry of fs.readdirSync(libDir)) {
        const full = path.join(libDir, entry);
        const st = fs.lstatSync(full);
        if (st.isFile() && (entry.endsWith(".dylib") || (st.mode & 0o111) !== 0)) {
          codesignTarget(full, { withJitEntitlements: false });
        }
      }
    }

    const helpersDir = path.join(versionDir, "Helpers");
    if (fs.existsSync(helpersDir)) {
      signedHelpersDir = helpersDir;
      for (const entry of fs.readdirSync(helpersDir)) {
        const full = path.join(helpersDir, entry);
        const st = fs.lstatSync(full);
        if (st.isDirectory() && entry.endsWith(".app")) {
          codesignTarget(full, { entitlements: resolveMacHelperEntitlements(entry) });
        } else if (st.isFile() && (st.mode & 0o111) !== 0) {
          codesignTarget(full, { withJitEntitlements: false });
        }
      }
    }

    const xpcDir = path.join(versionDir, "XPCServices");
    if (fs.existsSync(xpcDir)) {
      for (const entry of fs.readdirSync(xpcDir)) {
        const full = path.join(xpcDir, entry);
        if (entry.endsWith(".xpc") && fs.lstatSync(full).isDirectory()) {
          codesignTarget(full, { withJitEntitlements: false });
        }
      }
    }

    // Sign any standalone executables or dylibs directly inside the versioned framework dir
    // (e.g. app_mode_loader) before sealing the framework bundle itself.
    const fwName = path.basename(fwBundle, ".framework");
    for (const entry of fs.readdirSync(versionDir)) {
      if (entry === fwName) continue;
      const full = path.join(versionDir, entry);
      const st = fs.lstatSync(full);
      if (st.isFile() && (entry.endsWith(".dylib") || entry.endsWith(".so") || (st.mode & 0o111) !== 0)) {
        codesignTarget(full, { withJitEntitlements: false });
      }
    }

    codesignTarget(fwBundle, { withJitEntitlements: false });
  }

  codesignTarget(remoteOut, { withJitEntitlements: false, hardenedRuntime: true });
  codesignTarget(gpuDylibOut, { withJitEntitlements: false, hardenedRuntime: true });

  // P1-11: Sign zan-updater with the same AFK TeamID + Hardened Runtime (no JIT entitlements)
  // so macOS App Management permits atomic swap of /Applications/Zan.app.
  if (fs.existsSync(updaterOut)) {
    codesignTarget(updaterOut, { withJitEntitlements: false, hardenedRuntime: true });
  }
  // Sign zan-sync with the same AFK TeamID + Hardened Runtime (no JIT entitlements).
  codesignTarget(syncOut, { withJitEntitlements: false, hardenedRuntime: true });
  // The update window it starts, signed the same way (the apply counts it as its own, never as Zan running).
  if (fs.existsSync(setupUiOut)) {
    codesignTarget(setupUiOut, { withJitEntitlements: false, hardenedRuntime: true });
  }
  // ZanLauncher only resolves paths and execv's Chromium — hardware TCC entitlements only, no JIT/unsigned-memory.
  codesignTarget(launcherOut, { entitlements: launcherEntitlementsPath });
  if (chromiumHasTrampoline) {
    // Chromium is CFBundleExecutable: signing Zan.app seals Chromium as the bundle's main executable
    // with identifier "surf.afk.zan" and binds Contents/embedded.provisionprofile directly to it.
    codesignTarget(appPath, { entitlements: effectiveBrowserEntitlementsPath });
  } else {
    if (fs.existsSync(chromiumBin)) {
      codesignTarget(chromiumBin, { entitlements: effectiveBrowserEntitlementsPath });
    }
    codesignTarget(appPath, { entitlements: launcherEntitlementsPath });
  }
  run("codesign", ["--verify", "--deep", "--strict", appPath]);
  // Signing rewrites the binaries but not their LC_UUID. Checked on what ships: each of Zan's own binaries has
  // its dSYM from this very build in the symbol directory release.yml uploads (the 0.5.3 pin ships a library
  // built back then, without one).
  if (dsymDir) {
    const { matched, exempt } = assertMacSymbolsMatchApp({ appPath, dsymDir });
    for (const m of matched) console.log(`Symbols: ${m.file} ${m.uuid} <- ${m.dsym}`);
    for (const e of exempt) console.log(`Symbols: not from packaging: ${e.file} (${e.reason})`);
  }
  if (isDeveloperId && fs.existsSync(chromiumBin)) {
    const binEnt = execFileSync("sh", ["-c", 'codesign -d --entitlements - --xml "$1" 2>/dev/null', "--", chromiumBin], {
      encoding: "utf8",
    });
    for (const reqKey of [
      "com.apple.security.device.camera",
      "com.apple.security.device.audio-input",
      "com.apple.security.personal-information.location",
      "com.apple.security.device.bluetooth",
    ]) {
      if (!binEnt.includes(reqKey)) {
        throw new Error(`Signed Chromium binary is missing required entitlement ${reqKey}`);
      }
    }
    if (embeddedTouchIdKeychainGroup) {
      if (!binEnt.includes(embeddedTouchIdKeychainGroup)) {
        throw new Error(
          `Signed Chromium binary is missing Touch ID keychain-access-group ${embeddedTouchIdKeychainGroup}`,
        );
      }
      if (embeddedICloudPasskey && !binEnt.includes(ICLOUD_PASSKEY_ENTITLEMENT)) {
        throw new Error(`Signed Chromium binary is missing iCloud Passkey entitlement ${ICLOUD_PASSKEY_ENTITLEMENT}`);
      }
      // Post-sign AMFI launch smoke test: catches any restricted-entitlement / profile mismatch
      // that would cause macOS AMFI to SIGKILL the browser on launch.
      const verOut = execFileSync(chromiumBin, ["--version"], { encoding: "utf8", timeout: 15000 }).trim();
      console.log(`AMFI post-sign launch smoke passed (${verOut}).`);
    }
  }
  if (requireSigning) {
    const expectedTeam = process.env.ZAN_MACOS_TEAM_ID || "";
    if (!/^[A-Z0-9]{10}$/.test(expectedTeam)) {
      throw new Error(`Expected 10-char ZAN_MACOS_TEAM_ID when --require-signing is set, got "${expectedTeam}"`);
    }
    const details = execFileSync("sh", ["-c", 'codesign -dvv "$1" 2>&1', "--", appPath], { encoding: "utf8" });
    if (!details.includes(`TeamIdentifier=${expectedTeam}`)) {
      throw new Error(`Expected TeamIdentifier=${expectedTeam} on Zan.app, got:\n${details}`);
    }
    // P1-11: Assert stable Designated Requirement across versions so TCC & Keychain ACLs survive upgrades.
    // Note: Apple's `codesign -d -r-` prints alphanumeric OU values unquoted (`subject.OU] = D9AAN3VJK8`).
    const dr = execFileSync("sh", ["-c", 'codesign -d -r- "$1" 2>&1', "--", appPath], { encoding: "utf8" });
    const teamOuRe = new RegExp(`certificate leaf\\[subject\\.OU\\]\\s*=\\s*"?${expectedTeam}"?\\b`);
    if (!dr.includes('identifier "surf.afk.zan"') || !teamOuRe.test(dr) || /\bcdhash\b/.test(dr)) {
      throw new Error(`Unstable Designated Requirement on Zan.app (expected surf.afk.zan + ${expectedTeam}):\n${dr}`);
    }
  }
  if (isDeveloperId) {
    const team = (file) => execFileSync("sh", ["-c", 'codesign -dvv "$1" 2>&1', "--", file],
      { encoding: "utf8" }).match(/^TeamIdentifier=([A-Z0-9]{10})$/m)?.[1];
    const appTeam = team(appPath);
    for (const [, file] of libraries) {
      if (!appTeam || team(file) !== appTeam) throw new Error(`Signing team mismatch: ${file}`);
      const ent = execFileSync("codesign", ["-d", "--entitlements", "-", "--xml", file], { encoding: "utf8" });
      if (ent.trim()) throw new Error(`Unexpected entitlements: ${file}`);
    }
    verifySignedMacHelpersDir(signedHelpersDir, {
      appTeam,
      readTeam: team,
      readEntitlementsXml: (helperFull) =>
        execFileSync("codesign", ["-d", "--entitlements", "-", "--xml", helperFull], {
          encoding: "utf8",
          stdio: ["ignore", "pipe", "pipe"],
        }),
    });
  }
  console.log("Verified Zan.app signature (--deep --strict).");

  // 7. Stage-1 notarization upload: Zan.app is notarized (and stapled in buildDmg) BEFORE the .tar.gz and .dmg are
  // built, so both the dragged-out Zan.app and the archive carry an offline Gatekeeper ticket.
  if (shouldNotarize) {
    run("ditto", ["-c", "-k", "--sequesterRsrc", "--keepParent", appPath, appZipPath]);
  }
}

// Steps 8-9 up to the DMG signature: staple the notarized app, hash it, and start the .tar.gz (tarPromise; it runs
// beside the DMG's notarization in `all`).
let tarChild = null;
let tarPromise = null;
function buildDmg() {
  // The upload copy has served its purpose (notarized, or never made): keep it out of the stage from here on.
  fs.rmSync(appZipPath, { force: true });
  if (shouldNotarize) {
    staple(appPath);
    run("spctl", ["--assess", "--type", "execute", "-vv", appPath]);
  }

  fs.mkdirSync(outDir, { recursive: true });

  // 8. Compute canonical treeSha256 from stapled Zan.app (P1-7), then run .tar.gz archive creation
  // concurrently with the DMG (Zan.app is read-only after Stage-1 staple).
  const treeHash = execFileSync(releaseToolPath, ["tree-hash", "--platform", "darwin-arm64", "--dir", appPath], {
    encoding: "utf8",
  }).trim();
  fs.writeFileSync(path.join(outDir, `Zan-${version}-darwin-arm64.tree-sha256`), `${treeHash}\n`);
  console.log(`Tree SHA-256: ${treeHash}`);
  const tarPath = path.join(outDir, `Zan-${version}-darwin-arm64.tar.gz`);
  fs.rmSync(tarPath, { force: true });
  tarPromise = new Promise((resolve, reject) => {
    // The release tool writes the sorted bundle tree with canonical modes and timestamps.
    tarChild = spawn(releaseToolPath, [
      "pack-archive", "--dir", appPath, "--archive", tarPath,
      "--gzip-level", process.env.ZAN_TAR_GZIP_LEVEL || "4",
    ], { stdio: "inherit" });
    tarChild.on("error", reject);
    tarChild.on("close", (code, signal) => {
      if (code !== 0) {
        fs.rmSync(tarPath, { force: true });
        reject(new Error(`pack-archive exited with code ${code ?? "null"} (signal ${signal ?? "none"})`));
        return;
      }
      const tarSha = writeSha256(tarPath);
      console.log(`Packaged: ${tarPath}`);
      console.log(`SHA-256:  ${tarSha}`);
      resolve();
    });
  });
  // An error below must not leave the tar running.
  tarPromise.catch(() => {});

  // 9. Stage-2 DMG: package stapled Zan.app + /Applications and sign it
  if (!skipDmg) {
    const dmgStage = path.join(stageRoot, "dmg-root");
    fs.rmSync(dmgStage, { recursive: true, force: true });
    fs.mkdirSync(dmgStage, { recursive: true });
    try {
      // APFS copy-on-write clone is near-instant (~50ms) and avoids duplicating ~500 MB on disk.
      run("cp", ["-cR", appPath, path.join(dmgStage, "Zan.app")]);
    } catch {
      run("ditto", [appPath, path.join(dmgStage, "Zan.app")]);
    }
    fs.symlinkSync("/Applications", path.join(dmgStage, "Applications"));
    fs.copyFileSync(path.join(MAC_DMG_LAYOUT_DIR, "DS_Store"), path.join(dmgStage, ".DS_Store"));
    fs.copyFileSync(path.join(MAC_DMG_LAYOUT_DIR, "background.tiff"), path.join(dmgStage, ".background.tiff"));

    const dmgZlibLevel = process.env.ZAN_DMG_ZLIB_LEVEL || "4";
    let dmgCreated = false;
    for (const waitSec of [0, 5, 10, 15]) {
      sleepSync(waitSec);
      fs.rmSync(dmgPath, { force: true });
      try {
        run("hdiutil", [
          "create",
          "-volname",
          MAC_DMG_VOLUME_NAME,
          "-srcfolder",
          dmgStage,
          "-ov",
          "-format",
          "UDZO",
          "-imagekey",
          `zlib-level=${dmgZlibLevel}`,
          dmgPath,
        ]);
        dmgCreated = true;
        break;
      } catch {
        console.warn("hdiutil create failed (often transient Resource busy on macOS CI); retrying...");
      }
    }
    fs.rmSync(dmgStage, { recursive: true, force: true });
    if (!dmgCreated) {
      throw new Error(`hdiutil create failed after retries for ${path.basename(dmgPath)}`);
    }
    // `hdiutil verify` right after `create` can hit EAGAIN ("Resource temporarily
    // unavailable"; seen 32 ms after create on a CI runner, holder not identified).
    // Retrying never skips verification: the last attempt's failure still fails the build.
    const verifyWaits = [0, 3, 6, 12];
    for (const [i, waitSec] of verifyWaits.entries()) {
      sleepSync(waitSec);
      try {
        run("hdiutil", ["verify", dmgPath]);
        break;
      } catch (err) {
        if (i === verifyWaits.length - 1) throw err;
        console.warn("hdiutil verify failed (often transient right after create); retrying...");
      }
    }

    if (isDeveloperId) {
      codesignTarget(dmgPath, { withJitEntitlements: false, hardenedRuntime: false });
      run("codesign", ["--verify", "--strict", "-vv", dmgPath]);
    }
  }
}

// After the DMG's notarization: staple and Gatekeeper-verify it, check the app inside, and write its .sha256.
function finalizeDmg() {
  if (skipDmg) return;
  if (isDeveloperId && shouldNotarize) {
    staple(dmgPath);
    run("spctl", ["--assess", "--type", "open", "--context", "context:primary-signature", "-vv", dmgPath]);

    // Mount final DMG and confirm the inner Zan.app carries its offline ticket and passes Gatekeeper.
    const verifyMount = path.join(stageRoot, "dmg-verify-mnt");
    fs.mkdirSync(verifyMount, { recursive: true });
    run("hdiutil", ["attach", dmgPath, "-nobrowse", "-readonly", "-mountpoint", verifyMount]);
    try {
      const mountedApp = path.join(verifyMount, "Zan.app");
      run("xcrun", ["stapler", "validate", mountedApp], { timeout: 30_000, killSignal: "SIGKILL" });
      run("codesign", ["--verify", "--deep", "--strict", mountedApp]);
      run("spctl", ["--assess", "--type", "execute", "-vv", mountedApp]);
    } finally {
      try {
        run("hdiutil", ["detach", verifyMount, "-force"]);
      } catch {
        // ignore
      }
    }
  }

  const dmgSha = writeSha256(dmgPath);
  console.log(`Packaged: ${dmgPath}`);
  console.log(`SHA-256:  ${dmgSha}`);
}

let finished = false;
try {
  if (buildsApp) buildApp();
  if (stage === "all" && shouldNotarize) {
    console.log("Stage 1: submitting Zan.app for Apple notarization ...");
    notarizeFile(appZipPath);
    fs.rmSync(appZipPath, { force: true });
  }
  if (stage === "all" || stage === "build-dmg") {
    buildDmg();
    if (stage === "all" && shouldNotarize && !skipDmg) {
      console.log(`Stage 2: submitting ${path.basename(dmgPath)} for Apple notarization ...`);
      notarizeFile(dmgPath);
    }
  }
  if (stage === "all" || stage === "finalize-dmg") finalizeDmg();
  if (tarPromise) await tarPromise;
  finished = true;
} finally {
  if (!finished && tarChild && tarChild.exitCode === null) {
    tarChild.kill("SIGTERM");
  }
  if (tarPromise) await tarPromise.catch(() => {});
  // `all` always cleans up; a staged run keeps stageRoot for the next stage (or a look after a failure) until
  // finalize-dmg has finished.
  if (stage === "all" || (stage === "finalize-dmg" && finished)) {
    fs.rmSync(stageRoot, { recursive: true, force: true });
  }
}
}

const isMainModule = process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url);
if (isMainModule) {
  await main();
}
