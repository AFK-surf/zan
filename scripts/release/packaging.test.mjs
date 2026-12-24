import test from "node:test";
import assert from "node:assert/strict";
import { execFileSync, spawn, spawnSync } from "node:child_process";
import crypto from "node:crypto";
import { once } from "node:events";
import fs from "node:fs";
import http from "node:http";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import {
  NATIVE_GPU_HOST_MARKER,
  assertNativeGpuHost,
  assertNativeInvarLib,
  fileContainsMarker,
  readMachOLoadDylibs,
  readMachOSectionSize,
  readMachOUuid,
  resolveHostEngineVersion,
} from "./native-host-check.mjs";
import {
  EXPECTED_MAC_GPU_EXPORTS,
  EXPECTED_MAC_HELPER_ENTRIES,
  MAC_APP_ICON_ASSETS_PATH,
  MAC_APP_ICON_BUNDLE_PATH,
  MAC_APP_ICON_NAME,
  MAC_APP_ICON_PATH,
  MAC_BLUETOOTH_USAGE_DESCRIPTION,
  MAC_HELPER_ENTITLEMENTS_PATH,
  MAC_HELPER_UTILITY_ENTITLEMENTS_PATH,
  PACKAGE_STAGES,
  assertMacGpuExports,
  assertSignedMacHelperEntitlements,
  compileMacLauncher,
  installMacAppIcon,
  parseMacEntitlementsPlistXml,
  parseStageArgs,
  resolveMacHelperEntitlements,
  setMacInfoPlistString,
  verifySignedMacHelpersDir,
} from "./package-mac.mjs";
import { CdpClient } from "../../engine/scripts/e2e-cdp-client.mjs";
import { ensureMacAxHelper, selectSingleNativeWindow } from "../../engine/scripts/e2e-ax-helper.mjs";
import { WIN_INSTALL_LAYOUT, shouldGenerateDeltaForBase } from "./r2-state.mjs";
import { packWinSfx } from "./package-win-sfx.mjs";
import { MAC_SYMBOLS_NOT_FROM_PACKAGING, assertMacSymbolsMatchApp, readDsymUuids } from "./mac-symbols.mjs";
import {
  assertReleaseArchive,
  assertReleaseVersionMetadata,
  buildZanVersionMetadata,
  validateCrashUploadUrl,
  validateGoogleApiKey,
  validateReleaseCrashUploadUrl,
} from "./version-metadata.mjs";
import {
  assertDistinctShots,
  assertExactNewTabTimeline,
  assertExactNewTabTransition,
  assertNoResidualProcessTree,
  assertValidBrowserVersion,
  assertValidProcessTreeMetrics,
  assertZeroZanUiSwitches,
  buildChromiumSpawnEnv,
  buildLaunchArgs,
  captureWinProcessSnapshot,
  collectProcessTree,
  extractUserDataDirValues,
  findResidualProcesses,
  isIgnorableBackgroundHelper,
  measureProcessTree,
  observeExactNewTabAction,
  parseUnixPsSnapshot,
  parseWinProcessSnapshot,
  readExpectedEngineVersion,
  waitForNoResidualProcesses,
} from "../../engine/scripts/e2e-real-engine.mjs";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const rootDir = path.resolve(scriptDir, "..", "..");

function makeSyntheticPeBuf({ machine = 0x8664, characteristics = 0x2002, payload = "" } = {}) {
  const payloadBuf = Buffer.from(payload, "utf8");
  const buf = Buffer.alloc(256 + payloadBuf.length, 0);
  buf[0] = 0x4d;
  buf[1] = 0x5a;
  buf.writeUInt32LE(0x80, 0x3c);
  buf.write("PE\0\0", 0x80, "ascii");
  buf.writeUInt16LE(machine, 0x84);
  buf.writeUInt16LE(characteristics, 0x80 + 22);
  payloadBuf.copy(buf, 256);
  return buf;
}

function makeSyntheticMachOBuf({ cpuType = 0x0100000c, fileType = 6, loadDylib = "", payload = "" } = {}) {
  const payloadBuf = Buffer.from(payload, "utf8");
  if (!loadDylib) {
    const buf = Buffer.alloc(64 + payloadBuf.length, 0);
    buf.writeUInt32BE(0xcffaedfe, 0);
    buf.writeUInt32LE(cpuType, 4);
    buf.writeUInt32LE(fileType, 12);
    payloadBuf.copy(buf, 64);
    return buf;
  }
  const strBuf = Buffer.from(`${loadDylib}\0`, "utf8");
  const cmdsize = Math.ceil((24 + strBuf.length) / 8) * 8;
  const buf = Buffer.alloc(32 + cmdsize + payloadBuf.length, 0);
  buf.writeUInt32BE(0xcffaedfe, 0);
  buf.writeUInt32LE(cpuType, 4);
  buf.writeUInt32LE(fileType, 12);
  buf.writeUInt32LE(1, 16);
  buf.writeUInt32LE(cmdsize, 20);
  buf.writeUInt32LE(0x0c, 32); // LC_LOAD_DYLIB
  buf.writeUInt32LE(cmdsize, 36);
  buf.writeUInt32LE(24, 40);
  strBuf.copy(buf, 32 + 24);
  payloadBuf.copy(buf, 32 + cmdsize);
  return buf;
}

function makeSyntheticFatMachO(slices) {
  const hdrLen = 8 + slices.length * 20;
  const align = 4096;
  const firstOff = Math.ceil(hdrLen / align) * align;
  let total = firstOff;
  const offsets = [];
  for (const s of slices) {
    offsets.push(total);
    total += Math.ceil(s.buf.length / align) * align;
  }
  const out = Buffer.alloc(total, 0);
  out.writeUInt32BE(0xcafebabe, 0);
  out.writeUInt32BE(slices.length, 4);
  for (let i = 0; i < slices.length; i++) {
    const entry = 8 + i * 20;
    out.writeUInt32BE(slices[i].cpuType, entry);
    out.writeUInt32BE(0, entry + 4);
    out.writeUInt32BE(offsets[i], entry + 8);
    out.writeUInt32BE(slices[i].buf.length, entry + 12);
    out.writeUInt32BE(12, entry + 16);
    slices[i].buf.copy(out, offsets[i]);
  }
  return out;
}

test("Stage 3C-1 release packaging scripts and release.yml have zero shell/public or shell/package.json dependencies", () => {
  const pkgMac = fs.readFileSync(path.join(scriptDir, "package-mac.mjs"), "utf8");
  const pkgWin = fs.readFileSync(path.join(scriptDir, "package-win.mjs"), "utf8");
  const pubR2 = fs.readFileSync(path.join(scriptDir, "publish-r2-release.mjs"), "utf8");
  const releaseYml = fs.readFileSync(path.join(rootDir, ".github/workflows/release.yml"), "utf8");

  for (const [name, src] of [
    ["package-mac.mjs", pkgMac],
    ["package-win.mjs", pkgWin],
    ["release.yml", releaseYml],
  ]) {
    assert.ok(!src.includes("shell/package.json"), `${name} must not depend on shell/package.json`);
    assert.ok(!src.includes("shell/public"), `${name} must not depend on shell/public`);
  }

  assert.match(pkgMac, /legacyPin = !chromiumAppArg && manifest.artifacts/);
  assert.ok(pkgMac.includes('assertNativeGpuHost(hostAppSrc, "darwin", "ZAN_MAC_REMOTE_ONLY_V1")'));
  assert.ok(pkgMac.includes("Unexpected local Metal library"));
  assert.ok(pkgMac.includes("codesignTarget(remoteOut"));
  assert.ok(pkgMac.includes("codesignTarget(gpuDylibOut"));
  assert.ok(!pkgMac.includes('--invar-lib"'));
  assert.ok(pkgMac.includes("assertNativeGpuHost"), "package-mac.mjs must validate Stage 3C native GPU host marker");
  assert.ok(pkgWin.includes("zan_invar_shell.dll"), "package-win.mjs must embed zan_invar_shell.dll");
  assert.ok(pkgWin.includes("assertNativeGpuHost"), "package-win.mjs must validate Stage 3C native GPU host marker");
  assert.ok(!pkgWin.includes("--zan-shell-dir"), "package-win.mjs must not emit legacy --zan-shell-dir");
  assert.ok(pkgWin.includes("package-win-sfx.mjs"), "package-win.mjs must support ZANSFX02 installer packaging");
  assert.ok(!releaseYml.includes("libzan_invar_shell.dylib"));
  assert.equal(releaseYml.split("--remote-lib ui/out/libzan_remote.dylib").length, 2);
  assert.ok(releaseYml.includes("zan_invar_shell.dll"), "release.yml must package zan_invar_shell.dll");
  assert.ok(releaseYml.includes("ui/scripts/build-win-remote.py --out ui\\out\\zan_remote.dll"), "release.yml must build zan_remote.dll");
  assert.ok(releaseYml.includes("ui/scripts/build-win-gpu.py --out ui\\out\\zan_invar_gpu.dll"), "release.yml must build zan_invar_gpu.dll");
  assert.ok(releaseYml.includes("--remote-lib ui/out/zan_remote.dll"), "release.yml must pass --remote-lib to package-win.mjs");
  assert.ok(releaseYml.includes("--invar-gpu-lib ui/out/zan_invar_gpu.dll"), "release.yml must pass --invar-gpu-lib to package-win.mjs");
  assert.ok(releaseYml.includes("Application\\zan_remote.dll"), "release.yml PF64 smoke must verify zan_remote.dll");
  assert.ok(releaseYml.includes("Application\\zan_invar_gpu.dll"), "release.yml PF64 smoke must verify zan_invar_gpu.dll");
  assert.ok(!releaseYml.includes("zan-shell-public"), "release.yml must not upload/download legacy zan-shell-public");
  for (const retired of ["shell-pack", "--shell-dir", "zan-shell-"]) {
    assert.ok(!pubR2.includes(retired), `publish-r2-release.mjs must not publish a retired Layer A ${retired}`);
  }
});

test("macOS packaging writes the Bluetooth usage description to the app plist", () => {
  assert.ok(MAC_BLUETOOTH_USAGE_DESCRIPTION.trim());
  const source = fs.readFileSync(path.join(scriptDir, "package-mac.mjs"), "utf8");
  const start = source.indexOf("// 5. Patch Info.plist");
  const end = source.indexOf("  patchInfoPlistStrings(appPath);");
  assert.ok(start >= 0, "missing '// 5. Patch Info.plist' marker in package-mac.mjs");
  assert.ok(end > start, "missing 'patchInfoPlistStrings(appPath);' marker after section 5");
  const patch = source.slice(start, end);
  assert.ok(patch.includes('setPlist("NSBluetoothAlwaysUsageDescription", MAC_BLUETOOTH_USAGE_DESCRIPTION)'));
});

test("setMacInfoPlistString uses a single atomic plutil -replace call", () => {
  const key = "NSBluetoothAlwaysUsageDescription";
  const plist = "Zan.app/Contents/Info.plist";
  const specialValue = `Zan's "Bluetooth" \\ passkey`;
  for (const value of [MAC_BLUETOOTH_USAGE_DESCRIPTION, specialValue]) {
    const calls = [];
    setMacInfoPlistString(plist, key, value, (cmd, args, opts) => {
      calls.push([cmd, args, opts]);
    });
    assert.deepEqual(calls, [["/usr/bin/plutil", ["-replace", key, "-string", value, plist], { stdio: "ignore" }]]);
  }
});

test("plutil adds and updates the Bluetooth usage description including quotes and backslashes", { skip: process.platform !== "darwin" }, (t) => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-bluetooth-"));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  const plist = path.join(dir, "Info.plist");
  const key = "NSBluetoothAlwaysUsageDescription";
  const specialValue = `Zan's "Bluetooth" \\ passkey`;
  execFileSync("/usr/bin/plutil", ["-create", "xml1", plist]);
  for (const value of [MAC_BLUETOOTH_USAGE_DESCRIPTION, specialValue, MAC_BLUETOOTH_USAGE_DESCRIPTION]) {
    setMacInfoPlistString(plist, key, value);
    execFileSync("/usr/bin/plutil", ["-lint", plist]);
    const actual = execFileSync("/usr/bin/plutil", ["-extract", key, "raw", "-o", "-", plist], {
      encoding: "utf8",
    }).replace(/\n$/, "");
    assert.equal(actual, value);
  }
});

test("package-mac.mjs --stage: all by default, the split stages need --stage-dir, anything else is refused", () => {
  assert.deepEqual(PACKAGE_STAGES, ["all", "build-app", "build-dmg", "finalize-dmg"]);
  assert.deepEqual(parseStageArgs([]), { stage: "all", stageDir: "" });
  assert.deepEqual(parseStageArgs(["--version", "1.2.3", "--skip-build"]), { stage: "all", stageDir: "" });
  for (const stage of ["build-app", "build-dmg", "finalize-dmg"]) {
    assert.deepEqual(parseStageArgs(["--stage", stage, "--stage-dir", "/tmp/s"]), { stage, stageDir: "/tmp/s" });
    assert.deepEqual(parseStageArgs([`--stage=${stage}`, "--stage-dir=/tmp/s"]), { stage, stageDir: "/tmp/s" });
    assert.throws(() => parseStageArgs(["--stage", stage]), new RegExp(`--stage ${stage} needs --stage-dir`));
  }
  assert.throws(
    () => parseStageArgs(["--stage", "notarize", "--stage-dir", "/tmp/s"]),
    /--stage must be one of all, build-app, build-dmg, finalize-dmg, got "notarize"/,
  );
  assert.throws(() => parseStageArgs(["--stage", "--stage-dir", "/tmp/s"]), /--stage needs a value/);
  assert.throws(() => parseStageArgs(["--stage-dir", "/tmp/s"]), /--stage-dir is only for/);
});

test("release.yml macOS job: build the app, notarize it alone, staple and build the DMG, notarize it alone, staple and verify", () => {
  const yml = fs.readFileSync(path.join(rootDir, ".github/workflows/release.yml"), "utf8");
  const job = yml.slice(yml.indexOf("\n  macos-arm64:\n"), yml.indexOf("\n  windows-x64:\n"));
  const names = [...job.matchAll(/^      - name: (.+)$/gm)].map((m) => m[1]);
  const order = [
    "Import AFK Developer ID signing keychain",
    "Build and sign Zan.app",
    "Notarize Zan.app",
    "Staple Zan.app and build Zan.dmg",
    "Notarize Zan.dmg",
    "Staple and verify Zan.dmg",
    "Cleanup AFK signing keychain",
  ];
  assert.deepEqual(names.filter((n) => order.includes(n)), order);
  const step = (name) => {
    const at = job.indexOf(`      - name: ${name}\n`);
    assert.ok(at >= 0, `missing step ${name}`);
    const next = job.indexOf("\n      - ", at + 1);
    return job.slice(at, next < 0 ? undefined : next);
  };
  const cond = "github.event_name == 'workflow_dispatch' || startsWith(github.ref, 'refs/tags/')";
  assert.ok(job.includes(`timeout-minutes: \${{ (${cond}) && 45 || 25 }}`), "45 minutes only on a tag or dispatch");
  for (const [name, file] of [["Notarize Zan.app", "ZAN_APP_NOTARIZE_ZIP"], ["Notarize Zan.dmg", "ZAN_DMG_PATH"]]) {
    const body = step(name);
    assert.ok(body.includes(`if: ${cond}\n`), `${name} runs under the condition that gives the job its 45 minutes`);
    assert.ok(!/timeout-minutes|continue-on-error|shell:/.test(body), `${name}: no step limit, continue-on-error or shell`);
    const run = body.slice(body.indexOf("run: >-") + "run: >-".length).trim().split(/\s+/).join(" ");
    assert.equal(
      run,
      `xcrun notarytool submit "$${file}" --keychain-profile "$ZAN_MACOS_NOTARY_PROFILE" --keychain "$ZAN_MACOS_KEYCHAIN" --wait`,
    );
  }
  for (const [name, stage] of [
    ["Build and sign Zan.app", "build-app"],
    ["Staple Zan.app and build Zan.dmg", "build-dmg"],
    ["Staple and verify Zan.dmg", "finalize-dmg"],
  ]) {
    const body = step(name);
    const args = body.replace(/\\\n/g, " ").split(/\s+/).join(" ");
    assert.ok(args.includes(`package-mac.mjs --stage ${stage} --stage-dir "\${ZAN_MAC_STAGE}"`), `${name} runs --stage ${stage}`);
    assert.ok(args.includes("--require-signing") && args.includes("--require-notarization"), `${name} refuses an unsigned build`);
    assert.match(body, /timeout-minutes: [1-9]\d*\n/, `${name} has a limit of its own`);
  }
  assert.ok(!yml.includes("REQUIRE_AFK_SIGNING") && !yml.includes("use_afk_signing"), "every release signs and notarizes");
  assert.ok(
    job.includes("ZAN_APP_NOTARIZE_ZIP: ${{ runner.temp }}/zan-mac-stage/Zan-notarize.zip"),
    "the app's notarization uploads the zip build-app leaves in the stage directory",
  );
  assert.ok(job.includes("ZAN_DMG_PATH: dist/darwin-arm64/Zan-${{ needs.resolve-version.outputs.version }}-darwin-arm64.dmg"));
});

test("Stage 3C-2 completely removed tracked legacy React shell/ and WebUI C++ registration", () => {
  const trackedShell = execFileSync("git", ["-C", rootDir, "ls-files", "--", "shell"], { encoding: "utf8" }).trim();
  assert.equal(trackedShell, "", `legacy React shell/ must have 0 tracked files (found: ${trackedShell})`);
  for (const rel of [
    "engine/overlay/chrome/browser/ui/zan/zan_shell_ui.cc",
    "engine/overlay/chrome/browser/ui/zan/zan_shell_data_source.cc",
    "engine/overlay/chrome/browser/ui/zan/zan_host_handler.cc",
    "engine/overlay/chrome/browser/ui/zan/zan_shell_tag.cc",
  ]) {
    assert.equal(fs.existsSync(path.join(rootDir, rel)), false, `${rel} must be deleted in Stage 3C-2`);
  }
  const patchedFiles = JSON.parse(fs.readFileSync(path.join(rootDir, "engine/patches/manifest.json"), "utf8")).upstreamPatches;
  assert.ok(!patchedFiles.includes("chrome/browser/ui/webui/chrome_web_ui_configs.cc"), "chrome_web_ui_configs.cc WebUI patch must be removed");
  assert.ok(!patchedFiles.includes("chrome/browser/ui/webui/BUILD.gn"), "chrome/browser/ui/webui/BUILD.gn WebUI patch must be removed");
});

test("zan_switches.cc marker survives real -O2 compilation (arm64/host) via external linkage + base::debug::Alias", () => {
  const manifest = JSON.parse(fs.readFileSync(path.join(rootDir, "engine-manifest.json"), "utf8"));
  assert.match(manifest.appVersion || "", /^[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.-]+)?$/);

  const switchesH = fs.readFileSync(path.join(rootDir, "engine/overlay/chrome/browser/ui/zan/zan_switches.h"), "utf8");
  const switchesCc = fs.readFileSync(path.join(rootDir, "engine/overlay/chrome/browser/ui/zan/zan_switches.cc"), "utf8");
  assert.ok(switchesH.includes("extern const char kZanDefaultNativeGpuMarker[];"));
  assert.ok(switchesCc.includes(`"${NATIVE_GPU_HOST_MARKER}"`));
  assert.ok(switchesCc.includes("base::debug::Alias(kZanDefaultNativeGpuMarker)"));

  const clangCheck = spawnSync("clang++", ["--version"], { encoding: "utf8" });
  if (clangCheck.status === 0) {
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-marker-o2-"));
    try {
      const markerLine = switchesCc.split("\n").find((l) => l.includes("kZanDefaultNativeGpuMarker[] ="));
      const fnMatch = switchesCc.match(/bool IsInvarUiEnabled\(\)\s*\{[\s\S]*?\n\}/);
      assert.ok(markerLine && fnMatch, "Failed to extract marker and IsInvarUiEnabled() from zan_switches.cc");
      const probeCc = path.join(tmp, "probe.cc");
      const probeObj = path.join(tmp, "probe.o");
      fs.writeFileSync(
        probeCc,
        `#define BUILDFLAG(flag) flag\n#define IS_MAC 1\n` +
        `namespace base::debug { void Alias(const void*); }\n` +
          `namespace zan {\nextern const char kZanDefaultNativeGpuMarker[];\nbool IsShellEnabled();\n` +
          `${markerLine}\n${fnMatch[0]}\n}\n`,
      );
      execFileSync("clang++", ["-std=c++20", "-O2", "-c", probeCc, "-o", probeObj], { stdio: "pipe" });
      assert.ok(fileContainsMarker(probeObj, "ZAN_MAC_REMOTE_ONLY_V1"));
      assert.equal(
        fileContainsMarker(probeObj, NATIVE_GPU_HOST_MARKER),
        true,
        "-O2 compiled object must retain ZAN_DEFAULT_NATIVE_GPU_V1 marker",
      );
    } finally {
      fs.rmSync(tmp, { recursive: true, force: true });
    }
  }
});

test("assertNativeGpuHost enforces target arch/slice (rejecting Intel-only, Universal wrong-slice, Win ARM64, backup/, spoofed Current)", () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-host-check-"));
  try {
    // 1. Windows backup/ negative control: old root x64 chrome.dll + marker only in backup/chrome.dll -> MUST FAIL.
    const winWithBackup = path.join(tmp, "win-backup-trap");
    fs.mkdirSync(path.join(winWithBackup, "backup"), { recursive: true });
    fs.writeFileSync(path.join(winWithBackup, "chrome.exe"), makeSyntheticPeBuf({ characteristics: 0x0002 }));
    fs.writeFileSync(path.join(winWithBackup, "chrome.dll"), makeSyntheticPeBuf({ payload: "old-pre3c" }));
    fs.writeFileSync(path.join(winWithBackup, "backup", "chrome.dll"), makeSyntheticPeBuf({ payload: NATIVE_GPU_HOST_MARKER }));
    assert.throws(() => assertNativeGpuHost(winWithBackup, "win32"), /ZAN_DEFAULT_NATIVE_GPU_V1/);

    // 2. Astra R4 Windows ARM64 host negative control: PE ARM64 (0xaa64) chrome.exe/chrome.dll with marker -> MUST FAIL!
    const winArm64 = path.join(tmp, "win-arm64-host");
    fs.mkdirSync(winArm64, { recursive: true });
    fs.writeFileSync(path.join(winArm64, "chrome.exe"), makeSyntheticPeBuf({ machine: 0xaa64, characteristics: 0x0002 }));
    fs.writeFileSync(path.join(winArm64, "chrome.dll"), makeSyntheticPeBuf({ machine: 0xaa64, payload: NATIVE_GPU_HOST_MARKER }));
    assert.throws(() => assertNativeGpuHost(winArm64, "win32"), /not a Windows x64 PE binary/);

    // 3. Windows active x64 root chrome.dll + chrome.exe passes.
    const winActive = path.join(tmp, "win-active");
    fs.mkdirSync(winActive, { recursive: true });
    fs.writeFileSync(path.join(winActive, "chrome.exe"), makeSyntheticPeBuf({ characteristics: 0x0002 }));
    fs.writeFileSync(path.join(winActive, "chrome.dll"), makeSyntheticPeBuf({ payload: `...${NATIVE_GPU_HOST_MARKER}...` }));
    assert.equal(assertNativeGpuHost(winActive, "win32"), path.join(winActive, "chrome.dll"));

    // 4. Windows versioned manifest layout checks ONLY manifest-named x64 chrome.dll.
    const winVer = path.join(tmp, "win-manifest-ver");
    fs.mkdirSync(path.join(winVer, "159.0.8154.59"), { recursive: true });
    fs.writeFileSync(path.join(winVer, "159.0.8154.59.manifest"), "<assembly/>");
    fs.writeFileSync(
      path.join(winVer, "159.0.8154.59", "chrome.dll"),
      makeSyntheticPeBuf({ payload: `...${NATIVE_GPU_HOST_MARKER}...` }),
    );
    assert.equal(assertNativeGpuHost(winVer, "win32"), path.join(winVer, "159.0.8154.59", "chrome.dll"));
    assert.equal(
      resolveHostEngineVersion(winVer, "win32", { isOverride: true, manifestEngineVersion: "0.3.4-old" }),
      "override-m159.0.8154.59",
    );

    // 5. Astra R3 macOS spoofed Versions/Current negative control: launcher links 159 (no marker), Current -> 999 (has marker) -> MUST FAIL.
    const macSpoof = path.join(tmp, "ChromiumSpoof.app");
    const fwVersions = path.join(macSpoof, "Contents", "Frameworks", "Chromium Framework.framework", "Versions");
    fs.mkdirSync(path.join(macSpoof, "Contents", "MacOS"), { recursive: true });
    fs.mkdirSync(path.join(fwVersions, "159.0.8154.59"), { recursive: true });
    fs.mkdirSync(path.join(fwVersions, "999.0.0.0"), { recursive: true });
    const linkedPath = "@executable_path/../Frameworks/Chromium Framework.framework/Versions/159.0.8154.59/Chromium Framework";
    const launcherBin = path.join(macSpoof, "Contents", "MacOS", "Chromium");
    fs.writeFileSync(launcherBin, makeSyntheticMachOBuf({ fileType: 2, loadDylib: linkedPath }));
    assert.deepEqual(readMachOLoadDylibs(launcherBin), [linkedPath]);
    fs.writeFileSync(
      path.join(fwVersions, "159.0.8154.59", "Chromium Framework"),
      makeSyntheticMachOBuf({ payload: "old-159-no-marker" }),
    );
    fs.writeFileSync(
      path.join(fwVersions, "999.0.0.0", "Chromium Framework"),
      makeSyntheticMachOBuf({ payload: NATIVE_GPU_HOST_MARKER }),
    );
    fs.symlinkSync("999.0.0.0", path.join(fwVersions, "Current"));
    fs.writeFileSync(
      path.join(macSpoof, "Contents", "Info.plist"),
      `<plist><dict><key>CFBundleShortVersionString</key><string>159.0.8154.59</string></dict></plist>`,
    );
    assert.throws(() => assertNativeGpuHost(macSpoof, "darwin"), /ZAN_DEFAULT_NATIVE_GPU_V1/);

    // 6. Astra R4 Universal Fat Mach-O negative control: arm64 slice has NO marker, x86_64 slice HAS marker -> MUST FAIL!
    const fatWrongSlice = makeSyntheticFatMachO([
      { cpuType: 0x0100000c, buf: makeSyntheticMachOBuf({ cpuType: 0x0100000c, payload: "legacy-arm64" }) },
      { cpuType: 0x01000007, buf: makeSyntheticMachOBuf({ cpuType: 0x01000007, payload: NATIVE_GPU_HOST_MARKER }) },
    ]);
    fs.writeFileSync(path.join(fwVersions, "159.0.8154.59", "Chromium Framework"), fatWrongSlice);
    assert.throws(() => assertNativeGpuHost(macSpoof, "darwin"), /ZAN_DEFAULT_NATIVE_GPU_V1/);

    // 7. Astra R4 Intel-only x86_64 host negative control (even with marker) -> MUST FAIL!
    fs.writeFileSync(
      path.join(fwVersions, "159.0.8154.59", "Chromium Framework"),
      makeSyntheticMachOBuf({ cpuType: 0x01000007, payload: NATIVE_GPU_HOST_MARKER }),
    );
    assert.throws(() => assertNativeGpuHost(macSpoof, "darwin"), /lacks a macOS arm64 Mach-O slice/);

    // 8. Universal Fat Mach-O with marker inside the arm64 slice PASSES and returns the linked 159 path.
    const fatRightSlice = makeSyntheticFatMachO([
      { cpuType: 0x01000007, buf: makeSyntheticMachOBuf({ cpuType: 0x01000007, payload: "intel-no-marker" }) },
      { cpuType: 0x0100000c, buf: makeSyntheticMachOBuf({ cpuType: 0x0100000c, payload: NATIVE_GPU_HOST_MARKER }) },
    ]);
    fs.writeFileSync(path.join(fwVersions, "159.0.8154.59", "Chromium Framework"), fatRightSlice);
    assert.equal(
      assertNativeGpuHost(macSpoof, "darwin"),
      fs.realpathSync(path.join(fwVersions, "159.0.8154.59", "Chromium Framework")),
    );
    assert.equal(
      resolveHostEngineVersion(macSpoof, "darwin", { isOverride: true, manifestEngineVersion: "0.3.4-old" }),
      "override-m159.0.8154.59",
    );

    // 9. Binary library format checks: Windows PE x64 DLL vs EXE vs Mach-O, macOS arm64 MH_DYLIB vs MH_EXECUTE vs x86_64.
    const peDll = path.join(tmp, "zan_invar_shell.dll");
    const peExe = path.join(tmp, "not_a_dll.exe");
    const machoArm64Dylib = path.join(tmp, "libzan_invar_shell.dylib");
    const machoX64Dylib = path.join(tmp, "libzan_x64.dylib");
    const machoArm64Exe = path.join(tmp, "arm64_exec");
    fs.writeFileSync(peDll, makeSyntheticPeBuf({ machine: 0x8664, characteristics: 0x2002 }));
    fs.writeFileSync(peExe, makeSyntheticPeBuf({ machine: 0x8664, characteristics: 0x0002 }));
    fs.writeFileSync(machoArm64Dylib, makeSyntheticMachOBuf({ cpuType: 0x0100000c, fileType: 6 }));
    fs.writeFileSync(machoX64Dylib, makeSyntheticMachOBuf({ cpuType: 0x01000007, fileType: 6 }));
    fs.writeFileSync(machoArm64Exe, makeSyntheticMachOBuf({ cpuType: 0x0100000c, fileType: 2 }));

    assert.equal(assertNativeInvarLib(peDll, "win32"), peDll);
    assert.throws(() => assertNativeInvarLib(machoArm64Dylib, "win32"), /not a Windows PE binary/);
    assert.throws(() => assertNativeInvarLib(peExe, "win32"), /not a DLL/);
    assert.equal(assertNativeInvarLib(machoArm64Dylib, "darwin"), machoArm64Dylib);
    assert.throws(() => assertNativeInvarLib(machoX64Dylib, "darwin"), /arm64 MH_DYLIB/);
    assert.throws(() => assertNativeInvarLib(machoArm64Exe, "darwin"), /arm64 MH_DYLIB/);
    assert.throws(() => assertNativeInvarLib(peDll, "darwin"), /arm64 MH_DYLIB/);
    if (process.platform === "darwin") {
      assert.throws(() => assertNativeInvarLib(process.execPath, "darwin"), /arm64 MH_DYLIB/);
    }
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("e2e-real-engine.mjs negative control rejects plain non-Zan binaries before spawn", () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-e2e-neg-"));
  try {
    const fakePlainChrome = path.join(tmp, "headless-chrome");
    fs.writeFileSync(fakePlainChrome, "#!/bin/sh\nexit 0\n");
    fs.chmodSync(fakePlainChrome, 0o755);
    const res = spawnSync(
      process.execPath,
      [path.join(rootDir, "engine/scripts/e2e-real-engine.mjs"), "--chromium-bin", fakePlainChrome],
      { encoding: "utf8" },
    );
    assert.notEqual(res.status, 0);
    assert.match(`${res.stdout}\n${res.stderr}`, /ZAN_DEFAULT_NATIVE_GPU_V1|arm64 Mach-O|x64 PE/);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("package-win.mjs refuses cross-arch Mach-O DLL and refuses 0-UI SFX packaging", () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-pkgwin-neg-"));
  try {
    const machoDylib = path.join(tmp, "libzan_invar_shell.dylib");
    const peDll = path.join(tmp, "zan_invar_shell.dll");
    fs.writeFileSync(machoDylib, makeSyntheticMachOBuf());
    fs.writeFileSync(peDll, makeSyntheticPeBuf({ machine: 0x8664, characteristics: 0x2002 }));

    const badArch = spawnSync(
      process.execPath,
      [path.join(scriptDir, "package-win.mjs"), "--skip-build", "--invar-lib", machoDylib, "--skip-installer"],
      { encoding: "utf8" },
    );
    assert.notEqual(badArch.status, 0);
    assert.match(`${badArch.stdout}\n${badArch.stderr}`, /not a Windows PE binary/);

    const missingSfxUi = spawnSync(
      process.execPath,
      [
        path.join(scriptDir, "package-win.mjs"),
        "--skip-build",
        "--invar-lib",
        peDll,
        "--sfx-ui",
        path.join(tmp, "does-not-exist-ui.exe"),
      ],
      { encoding: "utf8" },
    );
    assert.notEqual(missingSfxUi.status, 0);
    assert.match(`${missingSfxUi.stdout}\n${missingSfxUi.stderr}`, /refusing to produce a broken 0-UI installer/);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("Windows packaging links the Zan icon + version resource into every shipped executable", () => {
  const pkgWin = fs.readFileSync(path.join(scriptDir, "package-win.mjs"), "utf8");
  const pkgSfx = fs.readFileSync(path.join(scriptDir, "package-win-sfx.mjs"), "utf8");

  // Every shipped executable goes through buildWinPionExe with the release version; an executable
  // built without it has an empty version resource and the generic icon (the 0.3.6 ZanLauncher.exe defect).
  const builds = [...`${pkgWin}\n${pkgSfx}`.matchAll(/buildWinPionExe\(\{ pkg: ([^,]+), out: ([^}]+?), version \}\)/g)].map((m) => m[1]);
  assert.deepEqual(builds, ['"launcher"', '"updater"', 'scope === "machine" ? "setup/machine" : "setup"']);
  // (the packer, which ships nothing of its own, is the release tool built in place)
  assert.ok(pkgSfx.includes('run.buildPionTool({ pkg: ".", out: packBin })'), "the packer is built with buildPionTool");
  assert.ok(!/buildPionTool\(\{ pkg: "(launcher|updater|setup)/.test(pkgWin + pkgSfx), "no shipped executable without resources");
  const res = path.join(scriptDir, "..", "..", "updater", "pion", "res");
  for (const [rc, description, filename] of [["launcher.rc", "Zan", "ZanLauncher.exe"], ["updater.rc", "Zan Updater", "zan-updater.exe"], ["setup.rc", "Zan Setup", "Zan-Setup.exe"]]) {
    const text = fs.readFileSync(path.join(res, rc), "utf8");
    for (const line of [`"FileDescription", "${description}"`, `"OriginalFilename", "${filename}"`, 'ICON "zan.ico"']) {
      assert.ok(text.includes(line), `${rc}: ${line}`);
    }
  }
});

test("macOS packaging ships layered Zan.icon + Assets.car + HIG zan.icns, installs before codesign, and sets CFBundleIconName", () => {
  assert.equal(MAC_APP_ICON_PATH, path.join(scriptDir, "zan.icns"));
  assert.equal(MAC_APP_ICON_ASSETS_PATH, path.join(scriptDir, "Assets.car"));
  assert.equal(MAC_APP_ICON_BUNDLE_PATH, path.join(scriptDir, "Zan.icon"));
  assert.equal(fs.existsSync(MAC_APP_ICON_PATH), true, "scripts/release/zan.icns must exist");
  assert.equal(fs.existsSync(MAC_APP_ICON_ASSETS_PATH), true, "scripts/release/Assets.car must exist");
  assert.equal(fs.existsSync(path.join(MAC_APP_ICON_BUNDLE_PATH, "icon.json")), true, "scripts/release/Zan.icon/icon.json must exist");

  const iconManifest = JSON.parse(fs.readFileSync(path.join(MAC_APP_ICON_BUNDLE_PATH, "icon.json"), "utf8"));
  assert.ok(Array.isArray(iconManifest.groups) && iconManifest.groups.length >= 1 && iconManifest.groups.length <= 4,
    "Zan.icon must stay within Apple Icon Composer's 4-group limit");

  const assetsBuf = fs.readFileSync(MAC_APP_ICON_ASSETS_PATH);
  assert.equal(assetsBuf.subarray(0, 8).toString("ascii"), "BOMStore", "Assets.car must have a valid BOMStore header");

  // 1. Validate ICNS binary header and required high-resolution PNG chunks.
  const icnsBuf = fs.readFileSync(MAC_APP_ICON_PATH);
  assert.ok(icnsBuf.length >= 8, "zan.icns must be larger than the 8-byte ICNS header");
  assert.equal(icnsBuf.subarray(0, 4).toString("ascii"), "icns", "zan.icns must start with ICNS magic");
  assert.equal(icnsBuf.readUInt32BE(4), icnsBuf.length, "ICNS header length must match file size");

  const pngSig = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);
  const chunks = new Map();
  let off = 8;
  while (off < icnsBuf.length) {
    assert.ok(off + 8 <= icnsBuf.length, `truncated ICNS chunk header at offset ${off}`);
    const type = icnsBuf.subarray(off, off + 4).toString("ascii");
    const len = icnsBuf.readUInt32BE(off + 4);
    assert.ok(len >= 8 && off + len <= icnsBuf.length, `invalid ICNS chunk ${type} length ${len}`);
    chunks.set(type, icnsBuf.subarray(off + 8, off + len));
    off += len;
  }
  assert.equal(off, icnsBuf.length);

  for (const requiredType of ["ic10", "ic09", "ic08", "ic07", "ic11", "ic12", "ic13", "ic14"]) {
    const payload = chunks.get(requiredType);
    assert.ok(payload, `zan.icns is missing required chunk ${requiredType}`);
    assert.ok(payload.length > 8, `zan.icns chunk ${requiredType} payload is empty`);
    assert.equal(payload.subarray(0, 8).equals(pngSig), true, `zan.icns chunk ${requiredType} must be PNG-encoded`);
  }

  // 2. Verify package-mac.mjs installs the icon BEFORE codesigning Zan.app.
  const pkgMac = fs.readFileSync(path.join(scriptDir, "package-mac.mjs"), "utf8");
  const installIdx = pkgMac.indexOf("installMacAppIcon(appPath);");
  const signCallMatch = pkgMac.match(/\n\s+codesignTarget\(/);
  assert.ok(installIdx > 0, "package-mac.mjs must call installMacAppIcon(appPath)");
  assert.ok(signCallMatch && signCallMatch.index > installIdx, "installMacAppIcon(appPath) must run before codesignTarget()");

  // 3. Run installMacAppIcon against a synthetic Zan.app containing upstream CFBundleIconName=AppIcon.
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-mac-icon-test-"));
  try {
    const appPath = path.join(tmp, "Zan.app");
    const contentsDir = path.join(appPath, "Contents");
    const resourcesDir = path.join(contentsDir, "Resources");
    fs.mkdirSync(resourcesDir, { recursive: true });
    fs.writeFileSync(path.join(resourcesDir, "app.icns"), Buffer.from("upstream-chromium-icon"));
    fs.writeFileSync(path.join(resourcesDir, "Assets.car"), Buffer.from("upstream-chromium-car"));

    const plistPath = path.join(contentsDir, "Info.plist");
    fs.writeFileSync(
      plistPath,
      `<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleIdentifier</key>
  <string>surf.afk.zan</string>
  <key>CFBundleIconFile</key>
  <string>chromium.icns</string>
  <key>CFBundleIconName</key>
  <string>AppIcon</string>
</dict>
</plist>
`,
    );

    const res = installMacAppIcon(appPath);
    assert.equal(res.iconDestPath, path.join(resourcesDir, "app.icns"));
    assert.equal(res.assetsCarDestPath, path.join(resourcesDir, "Assets.car"));
    assert.equal(res.plistPath, plistPath);

    const installedIcon = fs.readFileSync(res.iconDestPath);
    assert.equal(installedIcon.equals(icnsBuf), true, "Contents/Resources/app.icns must be byte-identical to zan.icns");
    const installedAssets = fs.readFileSync(res.assetsCarDestPath);
    assert.equal(installedAssets.equals(assetsBuf), true, "Contents/Resources/Assets.car must be byte-identical to scripts/release/Assets.car");

    const parsedPlist = JSON.parse(
      execFileSync(
        "python3",
        ["-c", 'import json, plistlib, sys; print(json.dumps(plistlib.load(open(sys.argv[1], "rb"))))', plistPath],
        { encoding: "utf8" },
      ),
    );
    assert.equal(parsedPlist.CFBundleIconFile, "app.icns");
    assert.equal(parsedPlist.CFBundleIconName, MAC_APP_ICON_NAME);
    assert.equal(parsedPlist.CFBundleIdentifier, "surf.afk.zan");

    if (process.platform === "darwin") {
      execFileSync("/usr/bin/plutil", ["-lint", plistPath], { stdio: "pipe" });

      // macOS 26 (Darwin 25) and later use the layered catalog for light, dark and glass icons.
      if (Number.parseInt(os.release(), 10) >= 25) {
        const catalog = JSON.parse(execFileSync("/usr/bin/assetutil", ["--info", res.assetsCarDestPath], { encoding: "utf8" }));
        const stacks = catalog.filter((entry) => entry.AssetType === "IconImageStack" && entry.Name === parsedPlist.CFBundleIconName);
        for (const appearance of ["NSAppearanceNameAqua", "NSAppearanceNameDarkAqua", "ISAppearanceTintable"]) {
          assert.ok(stacks.some((stack) => stack.Appearance === appearance), `Missing ${appearance} icon stack in Assets.car`);
        }
      }
    }

    // Negative controls: refuse non-icns and non-car files.
    const badIcon = path.join(tmp, "bad.icns");
    fs.writeFileSync(badIcon, Buffer.from("not-an-icns"));
    assert.throws(() => installMacAppIcon(appPath, { iconSrcPath: badIcon }), /Invalid macOS \.icns header/);
    const badCar = path.join(tmp, "bad.car");
    fs.writeFileSync(badCar, Buffer.from("not-a-car-file"));
    assert.throws(() => installMacAppIcon(appPath, { assetsCarSrcPath: badCar }), /Invalid macOS Assets\.car header/);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

// check-pr-budget.sh discovers every zan_*_policy.h by glob (single source of truth) plus a few
// fixed pure modules; each must get its own -Wunsafe-buffer-usage -Werror translation unit.
function assertUnsafeBufferCalls(repo, log) {
  const overlay = path.join(repo, "engine/overlay");
  const zanDir = path.join(overlay, "chrome/browser/ui/zan");
  const calls = log.trim().split("\n").filter(Boolean);
  const compiled = new Set();
  for (const line of calls) {
    const m = line.match(/^-std=c\+\+20 -Wunsafe-buffer-usage -Werror( -x c\+\+)? -fsyntax-only -I(\S+) (\S+)$/);
    assert.ok(m, `unexpected compiler invocation: ${line}`);
    const [, language, include, file] = m;
    assert.equal(include, overlay);
    assert.equal(path.dirname(file), zanDir);
    assert.equal(Boolean(language), file.endsWith(".h"), `-x c++ must be set for headers only: ${line}`);
    assert.ok(fs.existsSync(file), `compiled input missing: ${file}`);
    assert.ok(!compiled.has(file), `compiled twice: ${file}`);
    compiled.add(file);
  }
  const policies = fs.readdirSync(zanDir).filter((f) => /^zan_.+_policy\.h$/.test(f));
  assert.ok(policies.length > 0);
  for (const f of policies) {
    assert.ok(compiled.has(path.join(zanDir, f)), `${f} is not compiled by check-pr-budget.sh`);
  }
  assert.ok(compiled.size > policies.length, "fixed non-policy modules must be compiled too");
}

test("pr-redlines.yml runs unconditionally with zero paths filter and check-pr-budget.sh --require-base fails loud, reports verifier_added, and catches stale local invar checkout", async () => {
  const prRedlinesYml = fs.readFileSync(path.join(rootDir, ".github/workflows/pr-redlines.yml"), "utf8");
  assert.ok(!/^\s*paths\s*:/m.test(prRedlinesYml), "pr-redlines.yml must NOT have a paths: filter");
  assert.ok(prRedlinesYml.includes("check-pr-budget.sh --require-base"));

  if (process.platform === "win32") return;
  const res = spawnSync("bash", [path.join(rootDir, "ui/scripts/check-pr-budget.sh"), "--require-base", "refs/heads/nonexistent-stage3c-base"], {
    encoding: "utf8",
  });
  assert.notEqual(res.status, 0);
  assert.match(`${res.stdout}\n${res.stderr}`, /refusing to silently skip PR red-line diff checks/);

  // Positive check: current tree prints both non_test_added and verifier_added, and invokes
  // every independent -Wunsafe-buffer-usage translation unit (real clang++ runs unconditionally in pr-redlines.yml).
  const okCxxDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-budget-ok-cxx-"));
  try {
    const okCxx = path.join(okCxxDir, "record-cxx");
    const okCalls = path.join(okCxxDir, "cxx.log");
    fs.writeFileSync(okCxx, `#!/bin/sh
if [ "$1" = --version ]; then echo clang; exit 0; fi
printf '%s\\n' "$*" >> "$CXX_CALLS"
`, { mode: 0o755 });
    fs.writeFileSync(okCalls, "");
    const okRes = spawnSync("bash", [path.join(rootDir, "ui/scripts/check-pr-budget.sh"), "--require-base", "HEAD"], {
      encoding: "utf8",
      env: { ...process.env, CXX: okCxx, CXX_CALLS: okCalls },
    });
    assert.equal(okRes.status, 0, `${okRes.stdout}\n${okRes.stderr}`);
    assert.match(okRes.stdout, /PR_BUDGET_STATS: non_test_added=\d+ \(target <= 1200\) verifier_added=\d+/);
    assert.match(okRes.stdout, /UNSAFE_BUFFER_CHECK_OK/);
    assertUnsafeBufferCalls(rootDir, fs.readFileSync(okCalls, "utf8"));
  } finally {
    fs.rmSync(okCxxDir, { recursive: true, force: true });
  }

  // Synthetic repo checks:
  //   (1) verifier_added counts executable probe/e2e additions separately,
  //   (2) ui/deps/invar directory WITHOUT .git metadata fails loud (unverified provenance),
  //   (3) exact 40-char match passes, 7-char truncated INVAR_REV fails, mismatched 40-char SHA fails,
  //   (4) fetch-deps.sh preserves uncommitted files inside a linked git worktree (never rm -rf).
  const tmpRepo = fs.mkdtempSync(path.join(os.tmpdir(), "zan-budget-invar-drift-"));
  const invarOrigin = fs.mkdtempSync(path.join(os.tmpdir(), "zan-invar-origin-"));
  const invarLocal = fs.mkdtempSync(path.join(os.tmpdir(), "zan-invar-local-"));
  // A local pion origin: fetch-deps.sh sparse-checks out only its std/ (never runtime/) into ui/deps/pion.
  const pionOrigin = fs.mkdtempSync(path.join(os.tmpdir(), "zan-pion-origin-"));
  const pionCommit = (version) => {
    fs.mkdirSync(path.join(pionOrigin, "std/os"), { recursive: true });
    fs.mkdirSync(path.join(pionOrigin, "runtime"), { recursive: true });
    fs.writeFileSync(path.join(pionOrigin, "std/os/pion.toml"), `[package]\nname = "os"\nversion = "${version}"\n`);
    fs.writeFileSync(path.join(pionOrigin, "runtime/pion_rt.c"), `/* ${version} */\n`);
    execFileSync("git", ["add", "."], { cwd: pionOrigin });
    execFileSync("git", ["commit", "-q", "-m", version], { cwd: pionOrigin });
    return execFileSync("git", ["rev-parse", "HEAD"], { cwd: pionOrigin, encoding: "utf8" }).trim();
  };
  execFileSync("git", ["init", "-q"], { cwd: pionOrigin });
  execFileSync("git", ["config", "user.email", "test@example.com"], { cwd: pionOrigin });
  execFileSync("git", ["config", "user.name", "Test"], { cwd: pionOrigin });
  execFileSync("git", ["config", "uploadpack.allowAnySHA1InWant", "true"], { cwd: pionOrigin });
  const pionSha = pionCommit("0.1.0");
  const pionShaV2 = pionCommit("0.2.0");
  const fetchEnv = { ...process.env, INVAR_REPO_URL: `file://${invarOrigin}`, PION_REPO_URL: `file://${pionOrigin}`, ZAN_ICONS: "invar" };
  try {
    fs.mkdirSync(path.join(tmpRepo, "ui/scripts"), { recursive: true });
    fs.mkdirSync(path.join(tmpRepo, "engine/scripts"), { recursive: true });
    fs.copyFileSync(path.join(rootDir, "ui/scripts/check-pr-budget.sh"), path.join(tmpRepo, "ui/scripts/check-pr-budget.sh"));
    fs.copyFileSync(path.join(rootDir, "ui/scripts/check_drm_boundary.py"), path.join(tmpRepo, "ui/scripts/check_drm_boundary.py"));
    fs.copyFileSync(path.join(rootDir, "ui/scripts/check_win_sdk_headers.py"), path.join(tmpRepo, "ui/scripts/check_win_sdk_headers.py"));
    fs.copyFileSync(path.join(rootDir, "ui/scripts/check_retired_name.py"), path.join(tmpRepo, "ui/scripts/check_retired_name.py"));
    fs.copyFileSync(path.join(rootDir, "ui/scripts/check_contrast_workarounds.py"), path.join(tmpRepo, "ui/scripts/check_contrast_workarounds.py"));
    fs.copyFileSync(path.join(rootDir, "ui/scripts/check_macos_platform.py"), path.join(tmpRepo, "ui/scripts/check_macos_platform.py"));
    fs.copyFileSync(path.join(rootDir, "ui/scripts/fetch-deps.sh"), path.join(tmpRepo, "ui/scripts/fetch-deps.sh"));
    // fetch-deps.sh ends with deps-icons.sh: the offline empty pack here (ZAN_ICONS=invar), Central needs npm.
    for (const rel of ["ui/scripts/deps-icons.sh", "ui/scripts/gen_icon_pack.py", "ui/scripts/icon_map.txt", "ui/scripts/icon_pack_empty", "ui/scripts/icon_pack_invar_icons"]) {
      fs.cpSync(path.join(rootDir, rel), path.join(tmpRepo, rel), { recursive: true });
    }
    for (const rel of ["engine/scripts/patch-manifest.mjs", "engine/scripts/patch-manifest.test.mjs",
      "engine/scripts/verify-child-probe-binding.mjs", "engine/patches", "engine/overlay"]) {
      fs.cpSync(path.join(rootDir, rel), path.join(tmpRepo, rel), { recursive: true });
    }
    fs.writeFileSync(path.join(tmpRepo, "engine/scripts/probe-sample.mjs"), "// base\n");
    fs.writeFileSync(path.join(tmpRepo, "ui/deps.env"), `PION_REV=${pionSha}\nINVAR_REV=deadbeef1234567890abcdef1234567890abcdef\n`);
    execFileSync("git", ["init", "-q"], { cwd: tmpRepo });
    execFileSync("git", ["config", "user.email", "test@example.com"], { cwd: tmpRepo });
    execFileSync("git", ["config", "user.name", "Test"], { cwd: tmpRepo });
    execFileSync("git", ["add", "."], { cwd: tmpRepo });
    execFileSync("git", ["commit", "-q", "-m", "init"], { cwd: tmpRepo });

    // okRes compiled the real tree. For the identical copies, verify every independent
    // compiler invocation and its flags while exercising the real diff and dependency checks.
    const cxx = path.join(tmpRepo, "record-cxx");
    const calls = path.join(tmpRepo, "cxx.log");
    fs.writeFileSync(cxx, `#!/bin/sh
if [ "$1" = --version ]; then echo clang; exit 0; fi
printf '%s\\n' "$*" >> "$CXX_CALLS"
`, { mode: 0o755 });
    const checkSyntheticBudget = () => {
      fs.writeFileSync(calls, "");
      const result = spawnSync("bash", [path.join(tmpRepo, "ui/scripts/check-pr-budget.sh"), "--require-base", "HEAD"], {
        encoding: "utf8", env: { ...process.env, CXX: cxx, CXX_CALLS: calls },
      });
      assert.equal(result.status, 0, `${result.stdout}\n${result.stderr}`);
      assert.match(result.stdout, /UNSAFE_BUFFER_CHECK_OK/);
      assertUnsafeBufferCalls(tmpRepo, fs.readFileSync(calls, "utf8"));
      return result;
    };

    // A newly added policy header is compiled without editing check-pr-budget.sh.
    const fakePolicy = path.join(tmpRepo, "engine/overlay/chrome/browser/ui/zan/zan_fake_policy.h");
    fs.writeFileSync(fakePolicy, "#pragma once\n");
    checkSyntheticBudget();
    fs.rmSync(fakePolicy);

    // (1) Add 3 lines to probe-sample.mjs -> non_test_added=0, verifier_added=3
    fs.appendFileSync(path.join(tmpRepo, "engine/scripts/probe-sample.mjs"), "const a = 1;\nconst b = 2;\nconst c = 3;\n");
    const verRes = checkSyntheticBudget();
    assert.match(verRes.stdout, /PR_BUDGET_STATS: non_test_added=0 \(target <= 1200\) verifier_added=3/);

    // (2) Source-only ui/deps/invar directory WITHOUT .git metadata -> MUST fail loud
    const invarDir = path.join(tmpRepo, "ui/deps/invar");
    fs.mkdirSync(invarDir, { recursive: true });
    fs.writeFileSync(path.join(invarDir, "README.md"), "untracked-source-copy\n");
    const noGitRes = spawnSync("bash", [path.join(tmpRepo, "ui/scripts/check-pr-budget.sh"), "--require-base", "HEAD"], {
      encoding: "utf8",
    });
    assert.notEqual(noGitRes.status, 0);
    assert.match(`${noGitRes.stdout}\n${noGitRes.stderr}`, /without git metadata/);
    fs.rmSync(invarDir, { recursive: true, force: true });

    // (3) Create a real invar origin (with v1 ignoring layout-local.pion, v2 tracking it) + linked git worktree at ui/deps/invar
    execFileSync("git", ["init", "-q"], { cwd: invarOrigin });
    execFileSync("git", ["config", "user.email", "test@example.com"], { cwd: invarOrigin });
    execFileSync("git", ["config", "user.name", "Test"], { cwd: invarOrigin });
    execFileSync("git", ["config", "uploadpack.allowAnySHA1InWant", "true"], { cwd: invarOrigin });
    fs.writeFileSync(path.join(invarOrigin, ".gitignore"), "layout-local.pion\n");
    fs.writeFileSync(path.join(invarOrigin, "README.md"), "v1\n");
    execFileSync("git", ["add", "."], { cwd: invarOrigin });
    execFileSync("git", ["commit", "-q", "-m", "v1"], { cwd: invarOrigin });
    const invarSha = execFileSync("git", ["rev-parse", "HEAD"], { cwd: invarOrigin, encoding: "utf8" }).trim();
    fs.writeFileSync(path.join(invarOrigin, "layout-local.pion"), "upstream version\n");
    fs.writeFileSync(path.join(invarOrigin, "README.md"), "v2\n");
    execFileSync("git", ["add", "-f", "layout-local.pion", "README.md"], { cwd: invarOrigin });
    execFileSync("git", ["commit", "-q", "-m", "v2"], { cwd: invarOrigin });
    const invarShaV2 = execFileSync("git", ["rev-parse", "HEAD"], { cwd: invarOrigin, encoding: "utf8" }).trim();
    // Clone origin into a separate local repo, then attach ui/deps/invar as a linked worktree of that clone
    // (so fetching from origin never self-fetches into invarOrigin's own object store).
    fs.rmSync(invarLocal, { recursive: true, force: true });
    execFileSync("git", ["clone", "-q", `file://${invarOrigin}`, invarLocal]);
    execFileSync("git", ["worktree", "add", "--detach", "-q", invarDir, invarSha], { cwd: invarLocal });

    // 3a: mismatched 40-char SHA -> MUST fail loud
    const driftRes = spawnSync("bash", [path.join(tmpRepo, "ui/scripts/check-pr-budget.sh"), "--require-base", "HEAD"], {
      encoding: "utf8",
    });
    assert.notEqual(driftRes.status, 0);
    assert.match(`${driftRes.stdout}\n${driftRes.stderr}`, /local ui\/deps\/invar HEAD .* does not match ui\/deps\.env INVAR_REV/);

    // 3b: truncated 7-char INVAR_REV -> MUST fail loud (fetch-deps.sh requires full 40-char SHA)
    fs.writeFileSync(path.join(tmpRepo, "ui/deps.env"), `PION_REV=${pionSha}\nINVAR_REV=${invarSha.slice(0, 7)}\n`);
    const truncRes = spawnSync("bash", [path.join(tmpRepo, "ui/scripts/check-pr-budget.sh"), "--require-base", "HEAD"], {
      encoding: "utf8",
    });
    assert.notEqual(truncRes.status, 0);
    assert.match(`${truncRes.stdout}\n${truncRes.stderr}`, /full 40-char commit SHA/);

    // 3c: exact 40-char match -> PASS with INVAR_PIN_CHECK_OK
    fs.writeFileSync(path.join(tmpRepo, "ui/deps.env"), `PION_REV=${pionSha}\nINVAR_REV=${invarSha}\n`);
    const exactRes = checkSyntheticBudget();
    assert.match(exactRes.stdout, /INVAR_PIN_CHECK_OK:/);

    // (4a) fetch-deps.sh with a linked worktree containing uncommitted local edits MUST refuse to delete/overwrite
    const dirtyFile = path.join(invarDir, "LOCAL_UNCOMMITTED.txt");
    fs.writeFileSync(dirtyFile, "keep-my-work\n");
    fs.writeFileSync(path.join(tmpRepo, "ui/deps.env"), `PION_REV=${pionSha}\nINVAR_REV=${invarShaV2}\n`);
    const fetchDirtyRes = spawnSync("bash", [path.join(tmpRepo, "ui/scripts/fetch-deps.sh")], {
      encoding: "utf8",
      env: fetchEnv,
    });
    assert.notEqual(fetchDirtyRes.status, 0);
    assert.match(`${fetchDirtyRes.stdout}\n${fetchDirtyRes.stderr}`, /uncommitted changes; refusing to overwrite or delete/);
    assert.equal(fs.readFileSync(dirtyFile, "utf8"), "keep-my-work\n");
    fs.rmSync(dirtyFile);

    // (4b) fetch-deps.sh MUST NOT silently overwrite an ignored local file newly tracked in target rev (--no-overwrite-ignore)
    const ignoredLocal = path.join(invarDir, "layout-local.pion");
    fs.writeFileSync(ignoredLocal, "local work\n");
    const fetchIgnoreRes = spawnSync("bash", [path.join(tmpRepo, "ui/scripts/fetch-deps.sh")], {
      encoding: "utf8",
      env: fetchEnv,
    });
    assert.notEqual(fetchIgnoreRes.status, 0, "checkout colliding with ignored local file must fail");
    assert.equal(fs.readFileSync(ignoredLocal, "utf8"), "local work\n");
    assert.equal(execFileSync("git", ["rev-parse", "HEAD"], { cwd: invarDir, encoding: "utf8" }).trim(), invarSha);

    // (4c) Atomic staged fresh clone: failed initial fetch leaves ui/deps/invar absent (no half-checked-out repo)
    // and clean retries succeed for BOTH rev < remote HEAD (v1) and rev == remote HEAD (v2).
    execFileSync("git", ["worktree", "remove", "--force", invarDir], { cwd: invarLocal });
    fs.writeFileSync(path.join(tmpRepo, "ui/deps.env"), `PION_REV=${pionSha}\nINVAR_REV=0000000000000000000000000000000000000000\n`);
    const badFresh = spawnSync("bash", [path.join(tmpRepo, "ui/scripts/fetch-deps.sh")], {
      encoding: "utf8",
      env: fetchEnv,
    });
    assert.notEqual(badFresh.status, 0);
    assert.equal(fs.existsSync(invarDir), false, "failed fresh clone must not leave partial ui/deps/invar behind");
    const leftoverStages = fs.readdirSync(path.join(tmpRepo, "ui/deps")).filter((n) => n.startsWith(".fetch-invar."));
    assert.deepEqual(leftoverStages, [], "failed fresh clone must clean up temporary staging directory");

    // Retry with rev < remote HEAD (invarSha = v1) -> succeeds with v1 files checked out
    fs.writeFileSync(path.join(tmpRepo, "ui/deps.env"), `PION_REV=${pionSha}\nINVAR_REV=${invarSha}\n`);
    const retryV1 = spawnSync("bash", [path.join(tmpRepo, "ui/scripts/fetch-deps.sh")], {
      encoding: "utf8",
      env: fetchEnv,
    });
    assert.equal(retryV1.status, 0, `${retryV1.stdout}\n${retryV1.stderr}`);
    assert.equal(fs.readFileSync(path.join(invarDir, "README.md"), "utf8"), "v1\n");
    // The icon pack: the empty one (invar's own icons) in both packages' deps/, and an unknown ZAN_ICONS fails loud.
    for (const dir of ["ui/deps/icon_pack", "installer/deps/icon_pack"]) {
      assert.match(fs.readFileSync(path.join(tmpRepo, dir, "src/pack.pion"), "utf8"), /"invar"/);
      assert.match(fs.readFileSync(path.join(tmpRepo, dir, "pion.toml"), "utf8"), /license = "MIT"/);
    }
    const badIcons = spawnSync("bash", [path.join(tmpRepo, "ui/scripts/deps-icons.sh")], {
      encoding: "utf8",
      env: { ...fetchEnv, ZAN_ICONS: "nope" },
    });
    assert.notEqual(badIcons.status, 0);
    assert.match(`${badIcons.stdout}\n${badIcons.stderr}`, /ZAN_ICONS must be invar-icons, central, or invar/);

    // Clean fresh clone with rev == remote HEAD (invarShaV2 = v2) -> succeeds with v2 files checked out
    fs.rmSync(invarDir, { recursive: true, force: true });
    fs.writeFileSync(path.join(tmpRepo, "ui/deps.env"), `PION_REV=${pionSha}\nINVAR_REV=${invarShaV2}\n`);
    const retryV2 = spawnSync("bash", [path.join(tmpRepo, "ui/scripts/fetch-deps.sh")], {
      encoding: "utf8",
      env: fetchEnv,
    });
    assert.equal(retryV2.status, 0, `${retryV2.stdout}\n${retryV2.stderr}`);
    assert.equal(fs.readFileSync(path.join(invarDir, "README.md"), "utf8"), "v2\n");
    assert.equal(fs.readFileSync(path.join(invarDir, "layout-local.pion"), "utf8"), "upstream version\n");

    // (4d) Concurrent fresh clones against the same empty target MUST NOT nest a second repo inside ui/deps/invar/repo
    // and MUST leave a clean checkout that upgrades cleanly to the next SHA.
    for (let round = 0; round < 3; round++) {
      fs.rmSync(invarDir, { recursive: true, force: true });
      fs.writeFileSync(path.join(tmpRepo, "ui/deps.env"), `PION_REV=${pionSha}\nINVAR_REV=${invarSha}\n`);
      const runAsync = () =>
        new Promise((resolve) => {
          const child = spawn("bash", [path.join(tmpRepo, "ui/scripts/fetch-deps.sh")], {
            env: fetchEnv,
            stdio: ["ignore", "pipe", "pipe"],
          });
          let out = "";
          child.stdout.on("data", (d) => (out += d));
          child.stderr.on("data", (d) => (out += d));
          child.on("close", (code) => resolve({ code, out }));
        });
      const [rA, rB] = await Promise.all([runAsync(), runAsync()]);
      assert.equal(rA.code, 0, `concurrent fetch A failed (round ${round}): ${rA.out}`);
      assert.equal(rB.code, 0, `concurrent fetch B failed (round ${round}): ${rB.out}`);
      assert.equal(fs.existsSync(path.join(invarDir, "repo")), false, "concurrent fetch must not nest repo/ inside dest");
      assert.equal(execFileSync("git", ["rev-parse", "HEAD"], { cwd: invarDir, encoding: "utf8" }).trim(), invarSha);
      assert.equal(execFileSync("git", ["status", "--porcelain"], { cwd: invarDir, encoding: "utf8" }).trim(), "");
      const stagesAfter = fs.readdirSync(path.join(tmpRepo, "ui/deps")).filter((n) => n.startsWith(".fetch-invar.") || n.startsWith(".icon_pack.") || n.startsWith("icon_pack."));
      assert.deepEqual(stagesAfter, []);
      // Next upgrade to v2 must succeed cleanly.
      fs.writeFileSync(path.join(tmpRepo, "ui/deps.env"), `PION_REV=${pionSha}\nINVAR_REV=${invarShaV2}\n`);
      const upRes = spawnSync("bash", [path.join(tmpRepo, "ui/scripts/fetch-deps.sh")], {
        encoding: "utf8",
        env: fetchEnv,
      });
      assert.equal(upRes.status, 0, `upgrade after concurrent fetch failed (round ${round}): ${upRes.stdout}\n${upRes.stderr}`);
      assert.equal(execFileSync("git", ["rev-parse", "HEAD"], { cwd: invarDir, encoding: "utf8" }).trim(), invarShaV2);
    }

    // (5) ui/deps/pion: only std/ is checked out, at PION_REV; a PION_REV bump moves it; check-pr-budget.sh holds it
    // to PION_REV like ui/deps/invar; no staging directory is left behind.
    const pionDir = path.join(tmpRepo, "ui/deps/pion");
    const pionHead = () => execFileSync("git", ["rev-parse", "HEAD"], { cwd: pionDir, encoding: "utf8" }).trim();
    assert.equal(pionHead(), pionSha);
    assert.match(fs.readFileSync(path.join(pionDir, "std/os/pion.toml"), "utf8"), /version = "0.1.0"/);
    assert.equal(fs.existsSync(path.join(pionDir, "runtime")), false, "only std/ of pion is checked out");
    fs.writeFileSync(path.join(tmpRepo, "ui/deps.env"), `PION_REV=${pionShaV2}\nINVAR_REV=${invarShaV2}\n`);
    const pionUp = spawnSync("bash", [path.join(tmpRepo, "ui/scripts/fetch-deps.sh")], {
      encoding: "utf8",
      env: fetchEnv,
    });
    assert.equal(pionUp.status, 0, `${pionUp.stdout}\n${pionUp.stderr}`);
    assert.equal(pionHead(), pionShaV2);
    assert.match(fs.readFileSync(path.join(pionDir, "std/os/pion.toml"), "utf8"), /version = "0.2.0"/);
    assert.equal(fs.existsSync(path.join(pionDir, "runtime")), false, "a PION_REV bump keeps the std/-only checkout");
    assert.deepEqual(fs.readdirSync(path.join(tmpRepo, "ui/deps")).filter((n) => n.startsWith(".fetch-")), []);
    const pionOk = checkSyntheticBudget();
    assert.match(pionOk.stdout, /PION_PIN_CHECK_OK:/);
    fs.writeFileSync(path.join(tmpRepo, "ui/deps.env"), `PION_REV=${pionSha}\nINVAR_REV=${invarShaV2}\n`);
    const pionDrift = spawnSync("bash", [path.join(tmpRepo, "ui/scripts/check-pr-budget.sh"), "--require-base", "HEAD"], {
      encoding: "utf8",
    });
    assert.notEqual(pionDrift.status, 0);
    assert.match(`${pionDrift.stdout}\n${pionDrift.stderr}`, /local ui\/deps\/pion HEAD .* does not match ui\/deps\.env PION_REV/);
  } finally {
    fs.rmSync(tmpRepo, { recursive: true, force: true });
    fs.rmSync(invarOrigin, { recursive: true, force: true });
    fs.rmSync(invarLocal, { recursive: true, force: true });
    fs.rmSync(pionOrigin, { recursive: true, force: true });
  }
});

test("CdpClient works with zero-dependency RFC 6455 WS and respects enablePageDomains=false (Node 20 compatible)", async () => {
  const receivedMethods = [];
  const server = http.createServer();
  server.on("upgrade", (req, socket) => {
    const key = req.headers["sec-websocket-key"];
    const accept = crypto
      .createHash("sha1")
      .update(`${key}258EAFA5-E914-47DA-95CA-C5AB0DC85B11`)
      .digest("base64");
    socket.write(
      `HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${accept}\r\n\r\n`,
    );
    socket.on("data", (buf) => {
      if (buf.length < 6) return;
      const len = buf[1] & 0x7f;
      const mask = buf.subarray(2, 6);
      const data = Buffer.allocUnsafe(len);
      for (let i = 0; i < len; i++) data[i] = buf[6 + i] ^ mask[i & 3];
      const msg = JSON.parse(data.toString("utf8"));
      receivedMethods.push(msg.method);
      const reply = Buffer.from(JSON.stringify({ id: msg.id, result: { ok: true } }), "utf8");
      socket.write(Buffer.concat([Buffer.from([0x81, reply.length]), reply]));
    });
  });

  await new Promise((resolve) => server.listen(0, "127.0.0.1", resolve));
  try {
    const { port } = server.address();
    const browserCdp = new CdpClient(`ws://127.0.0.1:${port}/devtools/browser/test`);
    await browserCdp.connect({ enablePageDomains: false });
    const res = await browserCdp.send("Browser.close");
    assert.deepEqual(res, { ok: true });
    assert.deepEqual(receivedMethods, ["Browser.close"]);
    browserCdp.close();
  } finally {
    server.close();
  }
});

test("zan-launcher-mac.c never injects the retired --zan-shell-dir, injects --no-first-run (A02), and executes cleanly on macOS", () => {
  const launcherC = fs.readFileSync(path.join(scriptDir, "zan-launcher-mac.c"), "utf8");
  for (const retired of ["--zan-shell-dir", "prepare-shell", "verify-boot", "zan-shell"]) {
    assert.ok(!launcherC.includes(retired), `zan-launcher-mac.c must not reference retired Layer A ${retired}`);
  }
  if (process.platform === "darwin") {
    const tmpApp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-launcher-mac-test-"));
    try {
      const macosDir = path.join(tmpApp, "Zan.app", "Contents", "MacOS");
      fs.mkdirSync(macosDir, { recursive: true });
      const launcherBin = path.join(macosDir, "ZanLauncher");
      const chromiumStub = path.join(macosDir, "Chromium");
      execFileSync("clang", ["-O2", "-Wall", "-Wextra", "-Werror", path.join(scriptDir, "zan-launcher-mac.c"), "-o", launcherBin], {
        stdio: "pipe",
      });
      fs.writeFileSync(chromiumStub, "#!/bin/sh\nprintf '%s\\n' \"$@\"\n", { mode: 0o755 });

      const runWith = (args) =>
        execFileSync(launcherBin, args, {
          encoding: "utf8",
          env: { ...process.env, HOME: tmpApp },
        })
          .trim()
          .split("\n")
          .filter(Boolean);

      const defaultArgs = runWith(["https://example.com/a02"]);
      assert.ok(defaultArgs.includes("--no-first-run"), `expected --no-first-run in ${JSON.stringify(defaultArgs)}`);
      assert.ok(defaultArgs.indexOf("--no-first-run") < defaultArgs.indexOf("https://example.com/a02"));
      assert.ok(!defaultArgs.some((a) => a.startsWith("--zan-shell-dir")), "native GPU bundle must omit --zan-shell-dir");

      const dedupArgs = runWith(["--no-first-run", "https://example.com/"]);
      assert.equal(dedupArgs.filter((a) => a === "--no-first-run").length, 1);

      const forcedArgs = runWith(["--force-first-run", "https://example.com/"]);
      assert.ok(!forcedArgs.includes("--no-first-run"), "--force-first-run must suppress --no-first-run");
      assert.ok(forcedArgs.includes("--force-first-run"), "must forward --force-first-run");
      assert.ok(forcedArgs.includes("https://example.com/"), "must forward URL");
      assert.ok(forcedArgs.indexOf("--force-first-run") < forcedArgs.indexOf("https://example.com/"));

      const afterDashArgs = runWith(["--", "--force-first-run"]);
      assert.ok(afterDashArgs.includes("--no-first-run"), "args after -- must not suppress --no-first-run");
      assert.ok(afterDashArgs.includes("--"), "must preserve -- terminator");
      assert.ok(afterDashArgs.includes("--force-first-run"), "must preserve positional arg after --");
      assert.ok(afterDashArgs.indexOf("--no-first-run") < afterDashArgs.indexOf("--"));
      assert.equal(afterDashArgs.indexOf("--force-first-run"), afterDashArgs.indexOf("--") + 1);
    } finally {
      fs.rmSync(tmpApp, { recursive: true, force: true });
    }
  }
});

test("R01 SSOT: installer/deps.env pins match ui/deps.env", () => {
  const parsePins = (rel) => {
    const out = {};
    for (const line of fs.readFileSync(path.join(rootDir, rel), "utf8").split(/\r?\n/)) {
      const m = line.match(/^(PION_REV|INVAR_REV)=(.+)$/);
      if (m) out[m[1]] = m[2].trim();
    }
    return out;
  };
  const uiPins = parsePins("ui/deps.env");
  const instPins = parsePins("installer/deps.env");
  assert.ok(uiPins.PION_REV && uiPins.INVAR_REV, "ui/deps.env must define PION_REV and INVAR_REV");
  assert.deepEqual(instPins, uiPins, "installer/deps.env must stay in lockstep with ui/deps.env");
});

test("R02 anti-cheat: e2e-real-engine enforces post-discovery +1 new-tab attribution, window binding, complete telemetry, late-child residuals without PID-reuse false positives, strict version, and per-run manifest invalidation", async () => {
  // 1. Exact +1 new-tab timeline: rejects +0, +2, close-1+open-2, AND [a]->[a,b,c]->[a,b] transient +2!
  const before = [
    { id: "p1", type: "page", url: "http://127.0.0.1/?page=docs", windowId: 1 },
    { id: "sw1", type: "service_worker", url: "http://127.0.0.1/sw.js" },
  ];
  const afterExact = [
    ...before,
    { id: "p2", type: "page", url: "chrome://newtab/", windowId: 1 },
  ];
  assert.deepEqual(assertExactNewTabTransition(before, afterExact, { expectedWindowId: 1 }), {
    before: 1,
    after: 2,
    delta: 1,
    addedTargetId: "p2",
    windowId: 1,
  });
  assert.throws(() => assertExactNewTabTransition(before, before, { expectedWindowId: 1 }), /NO_NEW_TAB/);
  assert.throws(
    () =>
      assertExactNewTabTransition(
        before,
        [
          ...before,
          { id: "p2", type: "page", url: "chrome://newtab/", windowId: 1 },
          { id: "p3", type: "page", url: "chrome://newtab/", windowId: 1 },
        ],
        { expectedWindowId: 1 },
      ),
    /DUPLICATE_NEW_TAB/,
  );
  assert.throws(
    () =>
      assertExactNewTabTransition(
        before,
        [
          { id: "p2", type: "page", url: "chrome://newtab/", windowId: 1 },
          { id: "p3", type: "page", url: "chrome://newtab/", windowId: 1 },
        ],
        { expectedWindowId: 1 },
      ),
    /TAB_LOST_DURING_NEW_TAB/,
  );

  // Transient +2 then close 1 during settle ([a] -> [a,b,c] -> [a,b]) MUST FAIL!
  const transientTimeline = [
    [{ id: "a", type: "page", windowId: 1 }, { id: "b", type: "page", windowId: 1 }, { id: "c", type: "page", windowId: 1 }],
    [{ id: "a", type: "page", windowId: 1 }, { id: "b", type: "page", windowId: 1 }],
  ];
  await assert.rejects(
    () =>
      observeExactNewTabAction({
        beforeTargets: [{ id: "a", type: "page", windowId: 1 }],
        expectedWindowId: 1,
        settleMs: 30,
        pollIntervalMs: 10,
        trigger: () => {},
        pollTargets: async () => transientTimeline.shift() || [{ id: "a", type: "page", windowId: 1 }, { id: "b", type: "page", windowId: 1 }],
      }),
    /DUPLICATE_NEW_TAB/,
  );
  // CDP event-observed transient +2 even if polls only saw +1 MUST FAIL!
  await assert.rejects(
    () =>
      observeExactNewTabAction({
        beforeTargets: [{ id: "a", type: "page", windowId: 1 }],
        expectedWindowId: 1,
        settleMs: 20,
        pollIntervalMs: 10,
        subscribeTargetEvents: ({ onCreated, onDestroyed }) => {
          setTimeout(() => {
            onCreated({ targetId: "b", type: "page" });
            onCreated({ targetId: "c", type: "page" });
            onDestroyed("c");
          }, 5);
          return () => {};
        },
        trigger: () => {},
        pollTargets: async () => [
          { id: "a", type: "page", windowId: 1 },
          { id: "b", type: "page", windowId: 1 },
        ],
      }),
    /DUPLICATE_NEW_TAB/,
  );

  // Pre-existing target opened BEFORE discovery completes MUST NOT be attributed to a no-op trigger!
  await assert.rejects(
    () =>
      observeExactNewTabAction({
        beforeTargets: [{ id: "a", type: "page", windowId: 1 }],
        expectedWindowId: 1,
        timeoutMs: 40,
        settleMs: 20,
        pollIntervalMs: 10,
        subscribeTargetEvents: async ({ onCreated }) => {
          // Initial Target.setDiscoverTargets replay synchronously reports already-open target "pre".
          onCreated({ targetId: "a", type: "page", url: "about:blank" });
          onCreated({ targetId: "pre", type: "page", url: "about:blank" });
          return () => {};
        },
        trigger: () => {},
        pollTargets: async () => [
          { id: "a", type: "page", windowId: 1 },
          { id: "pre", type: "page", windowId: 1 },
        ],
      }),
    /NO_NEW_TAB/,
  );

  // 2. Multi-window binding: rejects wrong window AND rejects ambiguous multi-window without expectedWindowId.
  const twoWinBefore = [
    { id: "a", type: "page", windowId: 1 },
    { id: "b", type: "page", windowId: 2 },
  ];
  const wrongWinAfter = [...twoWinBefore, { id: "c", type: "page", windowId: 2 }];
  assert.throws(() => assertExactNewTabTransition(twoWinBefore, wrongWinAfter), /AMBIGUOUS_TARGET_WINDOW/);
  assert.throws(
    () => assertExactNewTabTransition(twoWinBefore, wrongWinAfter, { expectedWindowId: 1 }),
    /WRONG_TARGET_WINDOW/,
  );
  assert.deepEqual(
    assertExactNewTabTimeline({
      beforeTargets: twoWinBefore,
      snapshots: [[...twoWinBefore, { id: "c", type: "page", windowId: 1 }]],
      expectedWindowId: 1,
    }),
    { before: 2, after: 3, delta: 1, addedTargetId: "c", windowId: 1 },
  );
  // Window-scoped AX/UIA helper rejects ambiguous multi-window selection and binds single window by title/hwnd.
  assert.throws(
    () => selectSingleNativeWindow([{ hwnd: 1, title: "Win A" }, { hwnd: 2, title: "Win B" }]),
    /AMBIGUOUS_NATIVE_WINDOW/,
  );
  assert.equal(
    selectSingleNativeWindow(
      [{ hwnd: 1, title: "Zan Native E2E - docs" }, { hwnd: 2, title: "Other" }],
      { windowTitle: "Zan Native E2E - docs" },
    ).hwnd,
    1,
  );
  if (process.platform === "darwin") {
    assert.ok(fs.existsSync(ensureMacAxHelper()), "macOS window-scoped AX helper must compile cleanly with -Werror");
  }

  // 3. Process-tree telemetry fails loud on 0 MB / 0 proc / missing root / partial Windows CIM member!
  assert.throws(() => assertValidProcessTreeMetrics({ rootPid: 10, procCount: 0, rssMB: 0, members: [] }), /INVALID_TELEMETRY/);
  assert.throws(
    () =>
      assertValidProcessTreeMetrics({
        rootPid: 10,
        procCount: 1,
        rssMB: 0,
        members: [{ pid: 10, ppid: 1, rssKb: 0, startKey: "Tue Dec 8 19:00:00 2026" }],
      }),
    /INVALID_TELEMETRY/,
  );
  assert.throws(() => parseUnixPsSnapshot(""), /INVALID_TELEMETRY/);
  assert.throws(() => parseWinProcessSnapshot("not-json"), /INVALID_TELEMETRY/);

  // Partial CIM telemetry (child PID 211 present in tree, missing rssBytes) MUST NOT be silently dropped!
  const partialCimRows = [
    { pid: 210, ppid: 1, rssBytes: 16 * 1024 * 1024, startKey: "2026-12-08T19:00:00.0000000Z", name: "chrome.exe" },
    { pid: 211, ppid: 210, startKey: "2026-12-08T19:00:01.0000000Z", name: "chrome.exe" },
  ];
  const partialTree = collectProcessTree(parseWinProcessSnapshot(JSON.stringify(partialCimRows)), 210);
  assert.equal(partialTree.procCount, 2);
  assert.throws(() => assertValidProcessTreeMetrics(partialTree), /INVALID_TELEMETRY/);

  // Strict 4-col POSIX ps schema: blank child RSS MUST NOT misread pgid as rssKb!
  const blankRssUnix = parseUnixPsSnapshot(
    "40 1 40 1024 Tue Dec 8 12:00:00 2026 chrome\n41 40 40      Tue Dec 8 12:00:01 2026 renderer",
  );
  assert.equal(blankRssUnix[1].pgid, 40);
  assert.equal(blankRssUnix[1].rssKb, null);
  assert.throws(() => assertValidProcessTreeMetrics(collectProcessTree(blankRssUnix, 40)), /INVALID_TELEMETRY/);

  const unixSnap = parseUnixPsSnapshot(
    [
      "  100     1   100 102400 Tue Dec  8 19:00:00 2026 /Applications/Zan.app/Contents/MacOS/Zan --user-data-dir=/tmp/zan-native-e2e-abc/user-data",
      "  101   100   100  51200 Tue Dec  8 19:00:01 2026 /Applications/Zan.app/Contents/Frameworks/Chromium Framework.framework/Helpers/Chromium Helper --type=renderer",
      "  102   100   100   4096 Tue Dec  8 19:00:01 2026 /Applications/Zan.app/Contents/Frameworks/Chromium Framework.framework/Helpers/chrome_crashpad_handler --monitor-self",
    ].join("\n"),
    [
      "  100 /Applications/Zan.app/Contents/MacOS/Zan",
      "  101 /Applications/Zan.app/Contents/Frameworks/Chromium Framework.framework/Helpers/Chromium Helper",
      "  102 /Applications/Zan.app/Contents/Frameworks/Chromium Framework.framework/Helpers/chrome_crashpad_handler",
    ].join("\n"),
  );
  const unixTree = assertValidProcessTreeMetrics(collectProcessTree(unixSnap, 100));
  assert.equal(unixTree.procCount, 3);
  assert.equal(unixTree.rssMB, 154);
  assert.throws(() => collectProcessTree(unixSnap, 999999), /INVALID_TELEMETRY/);

  const winSnap = parseWinProcessSnapshot(
    JSON.stringify([
      {
        pid: 200,
        ppid: 40,
        rssBytes: 104857600,
        startKey: "2026-12-08T19:00:00.0000000Z",
        name: "chrome.exe",
        args: "\"C:\\Zan\\chrome.exe\" --user-data-dir=C:\\Temp\\zan-native-e2e-xyz\\user-data",
      },
      {
        pid: 201,
        ppid: 200,
        rssBytes: 52428800,
        startKey: "2026-12-08T19:00:01.0000000Z",
        name: "chrome.exe",
        args: "\"C:\\Zan\\chrome.exe\" --type=gpu-process",
      },
    ]),
  );
  const winTree = assertValidProcessTreeMetrics(collectProcessTree(winSnap, 200));
  assert.equal(winTree.procCount, 2);
  assert.equal(winTree.rssMB, 150);

  // Live OS smoke against our own Node process verifies real ps/PowerShell collector works end-to-end.
  const selfTree = measureProcessTree(process.pid);
  assert.ok(selfTree.procCount >= 1 && selfTree.rssMB > 0);

  // 4. Residual checks:
  //    - POSIX kernel PGID catches real late-spawned child without --user-data-dir after parent exits 0,
  //      and returns verified=true / residualCount=0 once it exits.
  if (process.platform !== "win32") {
    const tmpLate = fs.mkdtempSync(path.join(os.tmpdir(), "zan-late-child-"));
    const parentCode = `
      const { spawn } = require("node:child_process");
      process.send("ready");
      process.once("message", () => {
        const child = spawn(process.execPath, ["-e", "setTimeout(() => {}, 15000)", "--", "--type=renderer"], { stdio: "ignore" });
        child.unref();
        process.send(child.pid);
        process.once("message", () => process.exit(0));
      });
    `;
    const driver = spawn(process.execPath, ["-e", parentCode, "--", `--user-data-dir=${tmpLate}`], {
      stdio: ["ignore", "ignore", "ignore", "ipc"],
      detached: true,
    });
    let latePid = 0;
    try {
      await once(driver, "message");
      const initial = measureProcessTree(driver.pid, { rootPgid: driver.pid });
      const launched = once(driver, "message");
      driver.send("spawn");
      [latePid] = await launched;
      const exited = once(driver, "exit");
      driver.send("finish");
      const [code] = await exited;
      assert.equal(code, 0);
      await assert.rejects(
        () =>
          waitForNoResidualProcesses(initial.members, {
            profileDir: tmpLate,
            runnerPid: process.pid,
            rootPgid: driver.pid,
            timeoutMs: 250,
            intervalMs: 50,
          }),
        /RESIDUAL_PROCESS_TREE/,
      );
      process.kill(latePid, "SIGTERM");
      const cleanRes = await waitForNoResidualProcesses(initial.members, {
        profileDir: tmpLate,
        runnerPid: process.pid,
        rootPgid: driver.pid,
        timeoutMs: 2000,
        intervalMs: 50,
      });
      assert.equal(cleanRes.originalProcessGroupCleared, true);
      assert.equal(cleanRes.absoluteResidualVerified, false);
      assert.equal(cleanRes.status, "ORIGINAL_PGID_CLEARED");
      assert.equal(cleanRes.residualCount, null);
      assert.equal(cleanRes.knownResidualCount, 0);
    } finally {
      if (latePid) {
        try {
          process.kill(latePid, "SIGTERM");
        } catch {}
      }
      if (driver.exitCode === null) {
        try {
          process.kill(-driver.pid, "SIGKILL");
        } catch {}
      }
      fs.rmSync(tmpLate, { recursive: true, force: true });
    }

    // Real-process POSIX contrast: a late child that detaches into its own PGID (setsid/detached:true)
    // clears the original PGID but MUST NEVER be reported as absoluteResidualVerified:true or residualCount:0!
    const tmpDetached = fs.mkdtempSync(path.join(os.tmpdir(), "zan-detached-pgid-"));
    const detachedParentCode = `
      const { spawn } = require("node:child_process");
      process.send("ready");
      process.once("message", () => {
        const child = spawn(process.execPath, ["-e", "setTimeout(() => {}, 15000)"], { stdio: "ignore", detached: true });
        child.unref();
        process.send(child.pid);
        process.once("message", () => process.exit(0));
      });
    `;
    const detachedDriver = spawn(process.execPath, ["-e", detachedParentCode, "--", `--user-data-dir=${tmpDetached}`], {
      stdio: ["ignore", "ignore", "ignore", "ipc"],
      detached: true,
    });
    let detachedChildPid = 0;
    try {
      await once(detachedDriver, "message");
      const initialDet = measureProcessTree(detachedDriver.pid, { rootPgid: detachedDriver.pid });
      const launchedDet = once(detachedDriver, "message");
      detachedDriver.send("spawn");
      [detachedChildPid] = await launchedDet;
      const exitedDet = once(detachedDriver, "exit");
      detachedDriver.send("finish");
      assert.equal((await exitedDet)[0], 0);
      const detRes = await waitForNoResidualProcesses(initialDet.members, {
        profileDir: tmpDetached,
        runnerPid: process.pid,
        rootPgid: detachedDriver.pid,
        timeoutMs: 250,
        intervalMs: 50,
      });
      assert.equal(detRes.originalProcessGroupCleared, true);
      assert.equal(detRes.absoluteResidualVerified, false);
      assert.equal(detRes.status, "ORIGINAL_PGID_CLEARED");
      assert.equal(detRes.residualCount, null);
    } finally {
      if (detachedChildPid) {
        try {
          process.kill(detachedChildPid, "SIGTERM");
        } catch {}
      }
      if (detachedDriver.exitCode === null) {
        try {
          process.kill(-detachedDriver.pid, "SIGKILL");
        } catch {}
      }
      fs.rmSync(tmpDetached, { recursive: true, force: true });
    }
  }

  // Collector failures and missing CreationDate/startKey on direct children MUST fail loud as INVALID_TELEMETRY!
  const cimRow = (pid, ppid, t, args = "chrome.exe") => ({
    pid,
    ppid,
    startKey: t === null ? "" : `2026-12-09T01:00:0${t}.000Z`,
    name: args.split(" ")[0],
    args,
    rssBytes: 8192 * 1024,
  });
  const winRootMembers = collectProcessTree(parseWinProcessSnapshot(JSON.stringify([cimRow(40, 1, 0)])), 40).members;
  await assert.rejects(
    () =>
      waitForNoResidualProcesses(winRootMembers, {
        runnerPid: 99,
        rootPgid: null,
        platform: "win32",
        timeoutMs: 0,
        captureSnapshot: () => {
          throw new Error("CIM sampler unavailable");
        },
      }),
    /INVALID_TELEMETRY/,
  );
  await assert.rejects(
    () =>
      waitForNoResidualProcesses(winRootMembers, {
        runnerPid: 99,
        rootPgid: null,
        platform: "win32",
        timeoutMs: 0,
        captureSnapshot: () => parseWinProcessSnapshot(JSON.stringify([cimRow(41, 40, null, "chrome.exe --type=renderer")])),
      }),
    /INVALID_TELEMETRY/,
  );

  // Windows without a Job Object MUST report UNVERIFIED_NO_JOB_OBJECT / residualCount=null (never falsely claim absolute 0),
  // while avoiding root PID-reuse false positives and still excluding older stale creating PPIDs.
  const winUnverifiedRes = await waitForNoResidualProcesses(winRootMembers, {
    runnerPid: 99,
    rootPgid: null,
    platform: "win32",
    timeoutMs: 0,
    captureSnapshot: () =>
      parseWinProcessSnapshot(
        JSON.stringify([cimRow(40, 1, 4, "unrelated.exe"), cimRow(42, 40, 5, "unrelated-child.exe")]),
      ),
  });
  assert.equal(winUnverifiedRes.originalProcessGroupCleared, false);
  assert.equal(winUnverifiedRes.absoluteResidualVerified, false);
  assert.equal(winUnverifiedRes.status, "UNVERIFIED_NO_JOB_OBJECT");
  assert.equal(winUnverifiedRes.residualCount, null);
  assert.equal(winUnverifiedRes.knownResidualCount, 0);

  const olderSnap = parseWinProcessSnapshot(
    JSON.stringify([cimRow(40, 1, 4), cimRow(41, 40, 1, "older-unrelated.exe")]),
  );
  assert.deepEqual(collectProcessTree(olderSnap, 40).members.map((m) => m.pid), [40]);

  // Exact --user-data-dir path equality: sibling prefix MUST NOT false-positive, and Windows whole-arg quoting works!
  assert.deepEqual(
    extractUserDataDirValues(
      'chrome --user-data-dir=/tmp/qa-sibling --user-data-dir="/tmp/my dir/qa" "--user-data-dir=C:\\QA User\\data"',
    ),
    ["/tmp/qa-sibling", "/tmp/my dir/qa", "C:\\QA User\\data"],
  );
  assert.equal(
    findResidualProcesses(
      [{ pid: 10, startKey: "before" }],
      [{ pid: 11, startKey: "after", name: "chromium", args: "chromium --user-data-dir=/tmp/qa-sibling" }],
      { profileDir: "/tmp/qa" },
    ).residualBrowser.length,
    0,
  );
  assert.throws(
    () =>
      assertNoResidualProcessTree(
        winTree.members,
        [
          {
            pid: 999,
            ppid: 1,
            rssKb: 20480,
            startKey: "2026-12-08T19:00:09.0000000Z",
            name: "chrome.exe",
            args: "chrome.exe --user-data-dir=c:\\temp\\zan-native-e2e-xyz\\user-data",
          },
        ],
        { profileDir: "C:\\Temp\\zan-native-e2e-xyz\\user-data", runnerPid: 12 },
      ),
    /RESIDUAL_PROCESS_TREE/,
  );
  const afterCleanWithCrashpadInOriginalPgid = assertNoResidualProcessTree(
    unixTree.members,
    [
      {
        pid: 101,
        ppid: 1,
        pgid: 99999,
        rssKb: 1024,
        startKey: "Tue Dec 8 19:05:00 2026", // different startKey + different pgid -> OS PID reuse
        name: "unrelated",
        args: "/bin/sleep 5",
      },
      unixSnap[2], // chrome_crashpad_handler still in original PGID 100 -> allowed, but original PGID NOT cleared!
    ],
    { rootPgid: 100, runnerPgid: 1 },
  );
  assert.equal(afterCleanWithCrashpadInOriginalPgid.originalProcessGroupCleared, false);
  assert.equal(afterCleanWithCrashpadInOriginalPgid.absoluteResidualVerified, false);
  assert.equal(afterCleanWithCrashpadInOriginalPgid.status, "ORIGINAL_PGID_HELPERS_ONLY");
  assert.equal(afterCleanWithCrashpadInOriginalPgid.residualCount, null);
  assert.equal(afterCleanWithCrashpadInOriginalPgid.knownResidualCount, 0);
  assert.equal(afterCleanWithCrashpadInOriginalPgid.residualHelpers.length, 1);
  assert.equal(afterCleanWithCrashpadInOriginalPgid.residualHelpers[0].pid, 102);

  // When the allowed helper runs in a separate PGID (or has exited), original PGID IS cleared!
  const afterCleanWithHelperOtherPgid = assertNoResidualProcessTree(
    unixTree.members,
    [{ ...unixSnap[2], pgid: 777 }],
    { rootPgid: 100, runnerPgid: 1 },
  );
  assert.equal(afterCleanWithHelperOtherPgid.originalProcessGroupCleared, true);
  assert.equal(afterCleanWithHelperOtherPgid.status, "ORIGINAL_PGID_CLEARED");
  assert.equal(afterCleanWithHelperOtherPgid.residualHelpers.length, 1);

  const afterFullyEmptyOriginalPgid = assertNoResidualProcessTree(unixTree.members, [], {
    rootPgid: 100,
    runnerPgid: 1,
  });
  assert.equal(afterFullyEmptyOriginalPgid.originalProcessGroupCleared, true);
  assert.equal(afterFullyEmptyOriginalPgid.status, "ORIGINAL_PGID_CLEARED");
  assert.equal(afterFullyEmptyOriginalPgid.residualHelpers.length, 0);

  // Adversarial spoofing of crashpad filename in browser CLI arguments MUST NOT be ignored.
  assert.equal(
    isIgnorableBackgroundHelper({ pid: 500, name: "chrome", args: "/usr/bin/chrome subdir/crashpad_handler" }),
    false,
  );
  assert.equal(
    isIgnorableBackgroundHelper({ pid: 501, name: "chrome_crashpad_handler", args: "chrome_crashpad_handler --type=renderer" }),
    false,
  );

  // 5. Strict Chromium/Zan product + engine/VERSION match, zero Zan UI switches, distinct shots.
  const expectedVer = readExpectedEngineVersion();
  const defaultArgs = buildLaunchArgs("/tmp/zan-profile", 9222, "http://127.0.0.1/?page=home");
  assertZeroZanUiSwitches(defaultArgs);
  assert.throws(() => assertZeroZanUiSwitches([...defaultArgs, "--zan-invar-ui"]), /FORBIDDEN_ZAN_UI_SWITCH/);
  assert.throws(() => assertZeroZanUiSwitches([...defaultArgs, "--zan-shell-dir=/tmp/x"]), /FORBIDDEN_ZAN_UI_SWITCH/);

  assert.equal(assertValidBrowserVersion({ Browser: `Chrome/${expectedVer}` }), `Chrome/${expectedVer}`);
  assert.throws(() => assertValidBrowserVersion({ Browser: "Firefox/100.0.0.1" }), /INVALID_BROWSER_VERSION/);
  assert.throws(() => assertValidBrowserVersion({ Browser: "Chrome/158.0.0.0" }), /INVALID_BROWSER_VERSION/);
  assert.throws(() => assertValidBrowserVersion({ Browser: "" }), /INVALID_BROWSER_VERSION/);

  const shaA = "a".repeat(64);
  const shaB = "b".repeat(64);
  assertDistinctShots([
    { path: "/tmp/01_home.png", bytes: 1234, sha256: shaA },
    { path: "/tmp/02_docs.png", bytes: 2345, sha256: shaB },
  ]);
  assert.throws(
    () =>
      assertDistinctShots([
        { path: "/tmp/01_home.png", bytes: 1234, sha256: shaA },
        { path: "/tmp/02_docs.png", bytes: 1234, sha256: shaA },
      ]),
    /DUPLICATE_SCREENSHOT_HASH/,
  );
  assert.throws(
    () => assertDistinctShots([{ path: "/tmp/01_home.png", bytes: 0, sha256: shaA }]),
    /INVALID_SHOTS/,
  );

  // 7. Failing rerun into same --shots-dir MUST overwrite stale ok:true manifest with ok:false FAILED!
  const tmpShots = fs.mkdtempSync(path.join(os.tmpdir(), "zan-manifest-rerun-"));
  try {
    const manifestPath = path.join(tmpShots, "evidence-manifest.json");
    fs.writeFileSync(manifestPath, JSON.stringify({ ok: true, fixture: "prior-run-only" }));
    const failed = spawnSync(
      process.execPath,
      [path.join(rootDir, "engine/scripts/e2e-real-engine.mjs"), "--chromium-bin", path.join(tmpShots, "missing"), "--shots-dir", tmpShots],
      { encoding: "utf8" },
    );
    assert.equal(failed.status, 1);
    const updatedManifest = JSON.parse(fs.readFileSync(manifestPath, "utf8"));
    assert.equal(updatedManifest.ok, false);
    assert.equal(updatedManifest.status, "FAILED");
    assert.match(updatedManifest.runId || "", /^run-/);
  } finally {
    fs.rmSync(tmpShots, { recursive: true, force: true });
  }
});

test("measureProcessTree retries only a transient non-root child snapshot tear and never masks root or collector failures", () => {
  const root = { pid: 500, ppid: 1, pgid: 500, rssKb: 102400, startKey: "2026-12-08T19:00:00.0000000Z" };
  const child = { pid: 501, ppid: 500, pgid: 500, rssKb: 51200, startKey: "2026-12-08T19:00:01.0000000Z" };
  const exitedChild = (fields) => ({ pid: 6848, ppid: 500, pgid: 500, rssKb: 2048, startKey: "2026-12-08T19:00:02.0000000Z", ...fields });
  const scripted = (snaps) => {
    let calls = 0;
    const captureSnapshot = () => {
      const snap = snaps[Math.min(calls, snaps.length - 1)];
      calls += 1;
      if (snap instanceof Error) throw snap;
      return snap.map((row) => ({ ...row }));
    };
    return { captureSnapshot, calls: () => calls };
  };
  const opts = (captureSnapshot, extra = {}) => ({ captureSnapshot, retryDelayMs: 0, ...extra });

  // 1. Child torn on first snapshot (missing startKey, then missing rssKb), gone on the second -> passes on attempt 2.
  for (const torn of [exitedChild({ startKey: "" }), exitedChild({ rssKb: null })]) {
    const cap = scripted([[root, child, torn], [root, child]]);
    const tree = measureProcessTree(500, opts(cap.captureSnapshot));
    assert.equal(cap.calls(), 2);
    assert.equal(tree.procCount, 2);
    assert.equal(tree.rssMB, 150);
  }

  // 2. Child persistently missing startKey -> still INVALID_TELEMETRY after all 3 attempts.
  {
    const cap = scripted([[root, child, exitedChild({ startKey: "" })]]);
    assert.throws(() => measureProcessTree(500, opts(cap.captureSnapshot)), /INVALID_TELEMETRY: process tree member PID 6848 missing startKey/);
    assert.equal(cap.calls(), 3);
  }

  // 3. Root itself incomplete or absent -> fails on the first attempt, no retry.
  for (const snap of [[{ ...root, startKey: "" }, child], [{ ...root, rssKb: null }, child], [child]]) {
    const cap = scripted([snap, [root, child]]);
    assert.throws(() => measureProcessTree(500, opts(cap.captureSnapshot)), /INVALID_TELEMETRY/);
    assert.equal(cap.calls(), 1);
  }

  // 4. Collector failure -> thrown immediately, no retry.
  {
    const cap = scripted([new Error("snapshot collector crashed"), [root, child]]);
    assert.throws(() => measureProcessTree(500, opts(cap.captureSnapshot)), /snapshot collector crashed/);
    assert.equal(cap.calls(), 1);
  }

  // 5. maxAttempts: 1 disables retry even for a non-root tear.
  {
    const cap = scripted([[root, child, exitedChild({ startKey: "" })], [root, child]]);
    assert.throws(() => measureProcessTree(500, opts(cap.captureSnapshot, { maxAttempts: 1 })), /PID 6848 missing startKey/);
    assert.equal(cap.calls(), 1);
  }
});

test("Windows process snapshots come from win32_process_snapshot.py, fall back to PowerShell only without Python, and never swallow a failed run", () => {
  const rows = [
    { pid: 300, ppid: 4, rssBytes: 2048, startKey: "2026-12-09T01:00:00.1234567Z", name: "chrome.exe", args: "chrome.exe" },
    { pid: 301, ppid: 300, rssBytes: null, startKey: "", name: "chrome.exe", args: "" },
  ];
  const enoent = (exe) => Object.assign(new Error(`spawnSync ${exe} ENOENT`), { code: "ENOENT" });
  const recorder = (behaviour) => {
    const calls = [];
    const execFile = (exe, args, opts) => {
      calls.push({ exe, args, opts });
      return behaviour(exe, args);
    };
    return { calls, execFile };
  };
  const snapshotScript = path.join(rootDir, "engine/scripts/win32_process_snapshot.py");

  // (1) default: `python` runs the Win32 snapshot script, its JSON parses as a CIM snapshot, the 15 s timeout stays.
  const first = recorder(() => JSON.stringify(rows));
  const snap = captureWinProcessSnapshot({ execFile: first.execFile });
  assert.deepEqual(first.calls.map((c) => c.exe), ["python"]);
  assert.deepEqual(first.calls[0].args, ["-I", "-B", snapshotScript]);
  assert.equal(first.calls[0].opts.timeout, 15000);
  assert.deepEqual(snap.map((r) => [r.pid, r.ppid, r.rssKb, r.startKey]), [
    [300, 4, 2, "2026-12-09T01:00:00.1234567Z"],
    [301, 300, null, ""],
  ]);

  // (2) --input-python is used as given, with no other interpreter tried.
  const given = recorder(() => JSON.stringify(rows));
  captureWinProcessSnapshot({ python: "C:\\Py\\python.exe", execFile: given.execFile });
  assert.deepEqual(given.calls.map((c) => c.exe), ["C:\\Py\\python.exe"]);

  // (3) only a missing interpreter moves on: python3 next, then the PowerShell/CIM query.
  const python3 = recorder((exe) => {
    if (exe === "python") throw enoent(exe);
    return JSON.stringify(rows);
  });
  assert.equal(captureWinProcessSnapshot({ execFile: python3.execFile }).length, 2);
  assert.deepEqual(python3.calls.map((c) => c.exe), ["python", "python3"]);
  const noPython = recorder((exe, args) => {
    if (exe !== "powershell") throw enoent(exe);
    assert.equal(args[0], "-NoProfile");
    return JSON.stringify(rows);
  });
  assert.equal(captureWinProcessSnapshot({ execFile: noPython.execFile }).length, 2);
  assert.deepEqual(noPython.calls.map((c) => c.exe), ["python", "python3", "powershell"]);
  const missingGiven = recorder((exe) => {
    if (exe !== "powershell") throw enoent(exe);
    return JSON.stringify(rows);
  });
  captureWinProcessSnapshot({ python: "C:\\gone\\python.exe", execFile: missingGiven.execFile });
  assert.deepEqual(missingGiven.calls.map((c) => c.exe), ["C:\\gone\\python.exe", "powershell"]);

  // (4) a script that ran and failed, or timed out, throws INVALID_TELEMETRY with no slow-path retry.
  for (const failure of [
    Object.assign(new Error("Command failed: python win32_process_snapshot.py"), { status: 1 }),
    Object.assign(new Error("spawnSync python ETIMEDOUT"), { code: "ETIMEDOUT" }),
  ]) {
    const failing = recorder(() => {
      throw failure;
    });
    assert.throws(() => captureWinProcessSnapshot({ execFile: failing.execFile }), /INVALID_TELEMETRY: Win32 process snapshot via python failed/);
    assert.deepEqual(failing.calls.map((c) => c.exe), ["python"]);
  }
  const garbage = recorder(() => "not-json");
  assert.throws(() => captureWinProcessSnapshot({ execFile: garbage.execFile }), /INVALID_TELEMETRY/);
  assert.deepEqual(garbage.calls.map((c) => c.exe), ["python"]);

  // The script's pure parts on this host: FILETIME -> PowerShell 'o' UTC text, Win64 structure layouts, the JSON shape,
  // and a refusal to run off Windows.
  const pyCheck = String.raw`
import ctypes, json, sys
sys.path.insert(0, sys.argv[1])
import win32_process_snapshot as m
out = {
  "zero": m.filetime_to_iso(0, 0),
  "unixEpoch": m.filetime_to_iso(116444736000000000 & 0xFFFFFFFF, 116444736000000000 >> 32),
  "oneTick": m.filetime_to_iso(1, 0),
  "sample": m.filetime_to_iso(2644426375, 31295352),
  "max": m.filetime_to_iso(3519037439, 617110110),
  "overflow": m.filetime_to_iso(3519037440, 617110110),
  "allOnes": m.filetime_to_iso(0xFFFFFFFF, 0xFFFFFFFF),
  "json": m.snapshot_json([{"pid": 1, "ppid": 0, "rssBytes": None, "startKey": "", "name": "\u00e9.exe", "args": ""}]),
  "pointer": ctypes.sizeof(ctypes.c_void_p),
  "sizes": [ctypes.sizeof(m.PROCESSENTRY32W), ctypes.sizeof(m.PROCESS_MEMORY_COUNTERS), ctypes.sizeof(m.UNICODE_STRING), ctypes.sizeof(m.FILETIME)],
  "offsets": [m.PROCESSENTRY32W.th32DefaultHeapID.offset, m.PROCESSENTRY32W.th32ParentProcessID.offset, m.PROCESSENTRY32W.szExeFile.offset, m.PROCESS_MEMORY_COUNTERS.WorkingSetSize.offset, m.UNICODE_STRING.Buffer.offset],
}
units = (m.WCHAR * m.MAX_PATH)(*[ord(c) for c in "chrome.exe"])
out["exeName"] = m.utf16_units_to_str(units)
# _enumerate against an in-memory kernel32: ERROR_NO_MORE_FILES ends the walk, any other error fails it, and the
# snapshot handle is closed either way.
class FakeToolhelp:
    def __init__(self, procs, stop_error):
        self.procs, self.stop_error, self.next, self.last_error, self.closed = procs, stop_error, 0, 0, []
    def CreateToolhelp32Snapshot(self, flags, pid):
        assert flags == m.TH32CS_SNAPPROCESS
        return 0x1234
    def _fill(self, ref):
        if self.next >= len(self.procs):
            self.last_error = self.stop_error
            return 0
        entry = ref._obj
        assert entry.dwSize == ctypes.sizeof(m.PROCESSENTRY32W)
        pid, ppid, name = self.procs[self.next]
        self.next += 1
        entry.th32ProcessID, entry.th32ParentProcessID = pid, ppid
        for i, ch in enumerate(name + "\0"):
            entry.szExeFile[i] = ord(ch)
        return 1
    def Process32FirstW(self, snap, ref):
        return self._fill(ref)
    def Process32NextW(self, snap, ref):
        return self._fill(ref)
    def CloseHandle(self, h):
        self.closed.append(h)
        return 1
procs = [(4, 0, "System"), (300, 4, "chrome.exe"), (301, 300, "gpu.exe")]
done = FakeToolhelp(procs, m.ERROR_NO_MORE_FILES)
out["enumerated"] = m._enumerate(done, get_last_error=lambda: done.last_error)
out["enumClosed"] = done.closed
broken = FakeToolhelp(procs[:2], 6)  # ERROR_INVALID_HANDLE after two rows
try:
    m._enumerate(broken, get_last_error=lambda: broken.last_error)
    out["enumBroken"] = "returned"
except OSError as err:
    out["enumBroken"] = [err.errno, str(err)]
out["enumBrokenClosed"] = broken.closed

# _command_line against an in-memory ntdll: bounded regrow on the three length statuses, and the UNICODE_STRING is
# read only when it lies inside what was written (a wild Buffer would crash this process if it were read).
HEAD = ctypes.sizeof(m.UNICODE_STRING)
def write_cmd(buf, text, length=None, maximum=None, pointer=None):
    data = text.encode("utf-16-le")
    us = m.UNICODE_STRING.from_buffer(buf)
    us.Length = len(data) if length is None else length
    us.MaximumLength = len(data) + 2 if maximum is None else maximum
    us.Buffer = ctypes.addressof(buf) + HEAD if pointer is None else pointer
    ctypes.memmove(ctypes.addressof(buf) + HEAD, data, len(data))
    return HEAD + len(data) + 2
class FakeNt:
    def __init__(self, behaviour):
        self.behaviour, self.sizes = behaviour, []
    def NtQueryInformationProcess(self, h, cls, buf, size, ret_ref):
        assert cls == m.PROCESS_COMMAND_LINE_INFORMATION and ctypes.sizeof(buf) == size
        self.sizes.append(size)
        return self.behaviour(len(self.sizes), buf, size, ret_ref._obj)
def run_cmd(behaviour):
    nt = FakeNt(behaviour)
    return [m._command_line(nt, 1), nt.sizes]
CMD = "chrome.exe --type=gpu-process"
def ok(**kw):
    def behaviour(call, buf, size, ret):
        ret.value = write_cmd(buf, CMD, **kw)
        return 0
    return behaviour
def grow_then_ok(status, want):
    def behaviour(call, buf, size, ret):
        if call == 1:
            ret.value = want
            return status
        ret.value = write_cmd(buf, CMD)
        return 0
    return behaviour
cmd = {"ok": run_cmd(ok())}
for name, status in [("mismatch", m.STATUS_INFO_LENGTH_MISMATCH), ("tooSmall", m.STATUS_BUFFER_TOO_SMALL),
                     ("overflow", m.STATUS_BUFFER_OVERFLOW), ("signedMismatch", m.STATUS_INFO_LENGTH_MISMATCH - 2**32)]:
    cmd[name] = run_cmd(grow_then_ok(status, 20000))
cmd["atLimit"] = run_cmd(grow_then_ok(m.STATUS_BUFFER_TOO_SMALL, m._MAX_CMDLINE_BUFFER))
cmd["overLimit"] = run_cmd(grow_then_ok(m.STATUS_BUFFER_TOO_SMALL, m._MAX_CMDLINE_BUFFER + 1))
cmd["notLarger"] = run_cmd(grow_then_ok(m.STATUS_BUFFER_TOO_SMALL, 100))
cmd["otherStatus"] = run_cmd(grow_then_ok(0xC0000022, 20000))  # STATUS_ACCESS_DENIED
cmd["oddLength"] = run_cmd(ok(length=len(CMD) * 2 - 1))
cmd["overMaximum"] = run_cmd(ok(maximum=4))
cmd["nullBuffer"] = run_cmd(ok(pointer=0))
cmd["wildBuffer"] = run_cmd(ok(pointer=8))
def inside_header(call, buf, size, ret):
    ret.value = write_cmd(buf, CMD, pointer=ctypes.addressof(buf))  # text would overlap the header itself
    return 0
cmd["insideHeader"] = run_cmd(inside_header)
def past_written(call, buf, size, ret):
    write_cmd(buf, CMD)
    ret.value = HEAD + 4  # claims fewer bytes than Length covers
    return 0
cmd["pastWritten"] = run_cmd(past_written)
out["cmd"] = cmd
out["maxCmd"] = m._MAX_CMDLINE_BUFFER
print(json.dumps(out))
`;
  const python = process.platform === "win32" ? "python" : "python3";
  const py = JSON.parse(execFileSync(python, ["-I", "-B", "-c", pyCheck, path.dirname(snapshotScript)], { encoding: "utf8" }));
  assert.equal(py.zero, "");
  assert.equal(py.unixEpoch, "1970-01-01T00:00:00.0000000Z");
  assert.equal(py.oneTick, "1601-01-01T00:00:00.0000001Z");
  assert.equal(py.sample, "2026-12-09T01:00:00.1234567Z");
  assert.equal(py.max, "9999-12-31T23:59:59.9999999Z");
  assert.equal(py.overflow, "");
  assert.equal(py.allOnes, "");
  assert.equal(py.json, '[{"pid":1,"ppid":0,"rssBytes":null,"startKey":"","name":"\\u00e9.exe","args":""}]');
  assert.equal(parseWinProcessSnapshot(py.json.replace('"pid":1', '"pid":7'))[0].name, "é.exe");
  assert.equal(py.exeName, "chrome.exe");
  assert.deepEqual(py.enumerated, [[4, 0, "System"], [300, 4, "chrome.exe"], [301, 300, "gpu.exe"]]);
  assert.deepEqual(py.enumClosed, [0x1234]);
  assert.equal(py.enumBroken[0], 6);
  assert.match(py.enumBroken[1], /Process32NextW failed/);
  assert.deepEqual(py.enumBrokenClosed, [0x1234]);
  const cmdLine = "chrome.exe --type=gpu-process";
  assert.equal(py.maxCmd, 65536 + 16 + 64);
  assert.deepEqual(py.cmd.ok, [cmdLine, [8192]]);
  for (const grown of ["mismatch", "tooSmall", "overflow", "signedMismatch"]) {
    assert.deepEqual(py.cmd[grown], [cmdLine, [8192, 20064]], grown);
  }
  assert.deepEqual(py.cmd.atLimit, [cmdLine, [8192, py.maxCmd]]);
  for (const refused of ["overLimit", "notLarger", "otherStatus"]) {
    assert.deepEqual(py.cmd[refused], ["", [8192]], refused);
  }
  for (const bad of ["oddLength", "overMaximum", "nullBuffer", "wildBuffer", "insideHeader", "pastWritten"]) {
    assert.deepEqual(py.cmd[bad], ["", [8192]], bad);
  }
  if (py.pointer === 8) {
    // Windows x64/ARM64: sizeof(PROCESSENTRY32W)=568, PROCESS_MEMORY_COUNTERS=72, UNICODE_STRING=16, FILETIME=8.
    assert.deepEqual(py.sizes, [568, 72, 16, 8]);
    assert.deepEqual(py.offsets, [16, 32, 44, 16, 8]);
  }
  if (process.platform !== "win32") {
    const offWindows = spawnSync(python, ["-I", "-B", snapshotScript], { encoding: "utf8" });
    assert.equal(offWindows.status, 2);
    assert.match(offWindows.stderr, /Windows only/);
  }
});

// test-classify-ci-changes.sh in turn holds ci.yml's updater job to running this file.
test("pr-redlines.yml runs test-classify-ci-changes.sh on every pull request, merge group and push to main, and fails with it", async () => {
  const yml = fs.readFileSync(path.join(rootDir, ".github/workflows/pr-redlines.yml"), "utf8");
  const code = yml.replace(/^ *#.*\n/gm, "");
  assert.match(code, /^on:\n  pull_request:\n  push:\n    branches: \[main\]\n  merge_group:\n    types: \[checks_requested\]\n\npermissions:/m, "the three events, with no filter");
  assert.match(code, /^jobs:\n  pr-redlines:\n    name: [^\n]+\n    runs-on: ubuntu-latest\n    timeout-minutes: \d+\n    steps:\n/m, "one job, with no if: of its own");
  assert.doesNotMatch(code, /continue-on-error|\|\| *(?:true|:)|^ *defaults:/m, "no failure is swallowed");
  // The whole step is a name, an env and a run block: no if:, shell: or anything else.
  const steps = [...code.matchAll(/^      - name: Enforce zero-React[^\n]*\n        env:\n(?:          [^\n]*\n)+        run: \|\n((?:          [^\n]*\n|\n)+)(?=      - )/gm)];
  assert.equal(steps.length, 1, "the red-line step runs unconditionally");
  assert.match(steps[0][0], /^          RUN_PREBUILT_PION_TEST: "1"\n/m, "the Pion installer tests run beside it");
  if (process.platform === "win32") return;

  // The block run as it is written, on each event, with stubs of what it calls.
  const repo = fs.mkdtempSync(path.join(os.tmpdir(), "zan-redlines-"));
  try {
    const git = (...args) => execFileSync("git", ["-c", "user.name=t", "-c", "user.email=t@example.com", ...args], { cwd: repo, encoding: "utf8" }).trim();
    for (const [rel, name] of [[".github/scripts/test-classify-ci-changes.sh", "CLASSIFY"], ["ui/scripts/check-pr-budget.sh", "BUDGET"]]) {
      fs.mkdirSync(path.dirname(path.join(repo, rel)), { recursive: true });
      // The slower one is the self-test: a block that does not wait for it cannot see its exit code.
      fs.writeFileSync(path.join(repo, rel), `${name === "CLASSIFY" ? "sleep 0.3\n" : ""}echo "${name} first line"; echo "${name} last line" >&2\nexit "$${name}_EXIT"\n`);
    }
    fs.writeFileSync(path.join(repo, "ui/scripts/run_prebuilt_pion_tests.py"), 'import os, sys\nprint("PION first line", flush=True)\nprint("PION last line", file=sys.stderr)\nsys.exit(int(os.environ["PION_EXIT"]))\n');
    git("init", "-q");
    git("add", "-A");
    git("commit", "-q", "-m", "base");
    const base = git("rev-parse", "HEAD");
    git("commit", "-q", "--allow-empty", "-m", "head");
    const head = git("rev-parse", "HEAD");
    const script = path.join(repo, "run.sh");
    fs.writeFileSync(script, steps[0][1].replace(/^ {10}/gm, ""));
    const events = {
      pull_request: { PR_BASE_SHA: base },
      merge_group: { MERGE_GROUP_BASE_SHA: base, MERGE_GROUP_HEAD_SHA: head },
      push: { PUSH_BEFORE_SHA: base },
    };
    await Promise.all(Object.entries(events).flatMap(([event, shas]) => [[0, 0, 0], [3, 0, 0], [0, 5, 0], [0, 0, 4], [3, 5, 4]].map(async ([classify, pion, budget]) => {
      const tmp = fs.mkdtempSync(path.join(repo, "case-"));
      const child = spawn("bash", ["-e", script], {
        cwd: repo,
        env: { PATH: process.env.PATH, HOME: process.env.HOME, TMPDIR: tmp, EVENT_NAME: event, ...shas, RUN_PREBUILT_PION_TEST: "1", CLASSIFY_EXIT: `${classify}`, PION_EXIT: `${pion}`, BUDGET_EXIT: `${budget}` },
      });
      let out = "";
      child.stdout.on("data", (d) => { out += d; });
      child.stderr.on("data", (d) => { out += d; });
      const [status] = await once(child, "close");
      const label = `${event}, self-test exits ${classify}, Pion ${pion}, red lines ${budget}:\n${out}`;
      assert.equal(status, classify || pion || budget ? 1 : 0, label);
      assert.match(out, /CLASSIFY first line\nCLASSIFY last line\n/, `the whole log is shown: ${label}`);
      assert.match(out, /PION first line\nPION last line\n/, `the whole Pion log is shown: ${label}`);
      assert.match(out, /BUDGET first line/, label);
      assert.deepEqual(fs.readdirSync(tmp), [], `the log files are removed: ${label}`);
    })));
  } finally {
    fs.rmSync(repo, { recursive: true, force: true });
  }
});

test("pr-redlines.yml wires ZAN_ENGINE_FREEZE and check-pr-budget.sh enforces ENGINE_INPUTS freeze without manifest bypass", () => {
  const prRedlinesYml = fs.readFileSync(path.join(rootDir, ".github/workflows/pr-redlines.yml"), "utf8");
  assert.ok(
    prRedlinesYml.includes("ZAN_ENGINE_FREEZE: ${{ vars.ZAN_ENGINE_FREEZE }}"),
    "pr-redlines.yml must pass vars.ZAN_ENGINE_FREEZE to check-pr-budget.sh",
  );

  if (process.platform === "win32") return;

  const tmpRepo = fs.mkdtempSync(path.join(os.tmpdir(), "zan-engine-freeze-"));
  try {
    fs.mkdirSync(path.join(tmpRepo, "ui/scripts"), { recursive: true });
    fs.mkdirSync(path.join(tmpRepo, "engine/scripts"), { recursive: true });
    for (const rel of [
      "ui/scripts/check-pr-budget.sh",
      "ui/scripts/check_drm_boundary.py",
      "ui/scripts/check_win_sdk_headers.py",
      "ui/scripts/check_retired_name.py",
      "ui/scripts/check_contrast_workarounds.py",
      "ui/scripts/check_macos_platform.py",
      "engine/scripts/patch-manifest.mjs",
      "engine/scripts/patch-manifest.test.mjs",
      "engine/scripts/verify-child-probe-binding.mjs",
      "engine/scripts/engine-build-id.mjs",
      "engine/scripts/gen-args.mjs",
      "engine/patches",
      "engine/overlay",
      "engine/gn",
      "engine/VERSION",
      "engine-manifest.json",
    ]) {
      fs.cpSync(path.join(rootDir, rel), path.join(tmpRepo, rel), { recursive: true });
    }
    fs.writeFileSync(path.join(tmpRepo, "ui/hello.txt"), "base\n", "utf8");

    const stubCxx = path.join(tmpRepo, "stub-cxx");
    fs.writeFileSync(stubCxx, '#!/bin/sh\nif [ "$1" = --version ]; then echo clang; exit 0; fi\nexit 0\n', { mode: 0o755 });

    execFileSync("git", ["init", "-q"], { cwd: tmpRepo });
    execFileSync("git", ["config", "user.email", "test@example.com"], { cwd: tmpRepo });
    execFileSync("git", ["config", "user.name", "Test"], { cwd: tmpRepo });
    execFileSync("git", ["add", "."], { cwd: tmpRepo });
    execFileSync("git", ["commit", "-q", "-m", "base"], { cwd: tmpRepo });
    const baseSha = execFileSync("git", ["rev-parse", "HEAD"], { cwd: tmpRepo, encoding: "utf8" }).trim();

    const runBudget = (extraEnv = {}, extraArgs = []) => {
      const res = spawnSync("bash", [path.join(tmpRepo, "ui/scripts/check-pr-budget.sh"), "--require-base", ...extraArgs, baseSha], {
        encoding: "utf8",
        timeout: 60_000,
        env: { ...process.env, CXX: stubCxx, ZAN_ENGINE_FREEZE: "", EVENT_NAME: "pull_request", ...extraEnv },
      });
      const diag = `stdout:\n${res.stdout}\nstderr:\n${res.stderr}`;
      assert.notEqual(
        res.error?.code,
        "ETIMEDOUT",
        `check-pr-budget.sh timed out after 60000ms\n${diag}`,
      );
      assert.equal(res.error, undefined, `check-pr-budget.sh failed to spawn: ${res.error?.message}\n${diag}`);
      assert.equal(res.signal, null, `check-pr-budget.sh terminated by signal ${res.signal}\n${diag}`);
      assert.notEqual(res.status, null, `check-pr-budget.sh exited with null status\n${diag}`);
      return res;
    };

    const resetBase = () => execFileSync("git", ["reset", "--hard", "-q", baseSha], { cwd: tmpRepo });

    // (1) Every ENGINE_INPUTS category must be blocked under ZAN_ENGINE_FREEZE:
    //     engine/overlay/*, engine/patches/*, engine/gn/*, engine/VERSION, engine/scripts/gen-args.mjs
    const frozenMutations = [
      ["engine/overlay/chrome/browser/ui/zan/zan_switches.cc", "\n// freeze gate mutation\n"],
      ["engine/patches/0001-startup-and-crash.patch", "\n# freeze gate mutation\n"],
      ["engine/gn/common.gn", "\n# freeze gate mutation\n"],
      ["engine/VERSION", ""],
      ["engine/scripts/gen-args.mjs", "\n// freeze gate mutation\n"],
    ];
    for (const [rel, suffix] of frozenMutations) {
      resetBase();
      if (rel === "engine/VERSION") {
        fs.writeFileSync(path.join(tmpRepo, rel), "160.0.8195.45\n", "utf8");
      } else {
        fs.appendFileSync(path.join(tmpRepo, rel), suffix);
      }
      execFileSync("git", ["add", rel], { cwd: tmpRepo });
      execFileSync("git", ["commit", "-q", "-m", `touch ${rel}`], { cwd: tmpRepo });

      const blocked = runBudget({ ZAN_ENGINE_FREEZE: "0.5.11 release cut in progress" });
      assert.notEqual(blocked.status, 0, `${rel} must be blocked while ZAN_ENGINE_FREEZE is active`);
      assert.match(`${blocked.stdout}\n${blocked.stderr}`, /ZAN_ENGINE_FREEZE is active \(0\.5\.11 release cut in progress\)/);
      assert.ok(`${blocked.stdout}\n${blocked.stderr}`.includes(rel), `output must name ${rel}`);
    }

    // (2) Deleting a file inside ENGINE_INPUTS is also blocked.
    resetBase();
    execFileSync("git", ["rm", "-q", "engine/gn/win.gn"], { cwd: tmpRepo });
    execFileSync("git", ["commit", "-q", "-m", "delete gn file"], { cwd: tmpRepo });
    const delBlocked = runBudget({ ZAN_ENGINE_FREEZE: "0.5.11 release cut in progress" });
    assert.notEqual(delBlocked.status, 0, "deleting a frozen ENGINE_INPUTS file must be blocked");
    assert.match(`${delBlocked.stdout}\n${delBlocked.stderr}`, /engine\/gn\/win\.gn/);

    // (3) Overlay change tests: unset/whitespace freeze passes, merge_group blocks, manifest piggyback STILL blocks, push passes.
    resetBase();
    fs.appendFileSync(path.join(tmpRepo, "engine/overlay/chrome/browser/ui/zan/zan_switches.cc"), "\n// freeze gate test\n");
    execFileSync("git", ["add", "engine/overlay/chrome/browser/ui/zan/zan_switches.cc"], { cwd: tmpRepo });
    execFileSync("git", ["commit", "-q", "-m", "touch overlay"], { cwd: tmpRepo });

    assert.equal(runBudget({ ZAN_ENGINE_FREEZE: "" }).status, 0);
    assert.equal(runBudget({ ZAN_ENGINE_FREEZE: "   \t " }).status, 0);

    const mergeGroupBlocked = runBudget(
      { ZAN_ENGINE_FREEZE: "0.5.11 release cut in progress", EVENT_NAME: "merge_group" },
      ["--merge-group"],
    );
    assert.notEqual(mergeGroupBlocked.status, 0, "merge_group must be blocked while ZAN_ENGINE_FREEZE is active");
    assert.match(`${mergeGroupBlocked.stdout}\n${mergeGroupBlocked.stderr}`, /ZAN_ENGINE_FREEZE is active/);

    // Post-merge push event is allowed.
    const pushAllowed = runBudget({ ZAN_ENGINE_FREEZE: "0.5.11 release cut in progress", EVENT_NAME: "push" });
    assert.equal(pushAllowed.status, 0, `${pushAllowed.stdout}\n${pushAllowed.stderr}`);

    // Touching engine-manifest.json does NOT bypass ZAN_ENGINE_FREEZE (no merge-queue piggyback loophole).
    const manifestPath = path.join(tmpRepo, "engine-manifest.json");
    const manifestObj = JSON.parse(fs.readFileSync(manifestPath, "utf8"));
    manifestObj.appVersion = `${manifestObj.appVersion}-freeze-test`;
    fs.writeFileSync(manifestPath, `${JSON.stringify(manifestObj, null, 2)}\n`, "utf8");
    execFileSync("git", ["add", "engine-manifest.json"], { cwd: tmpRepo });
    execFileSync("git", ["commit", "-q", "-m", "piggyback engine-manifest.json"], { cwd: tmpRepo });
    const piggybackBlocked = runBudget({ ZAN_ENGINE_FREEZE: "0.5.11 release cut in progress", EVENT_NAME: "pull_request" });
    assert.equal(piggybackBlocked.status, 1, "engine-manifest.json must not exempt ENGINE_INPUTS changes");
    assert.match(`${piggybackBlocked.stdout}\n${piggybackBlocked.stderr}`, /ZAN_ENGINE_FREEZE is active/);
    assert.ok(
      `${piggybackBlocked.stdout}\n${piggybackBlocked.stderr}`.includes("engine/overlay/chrome/browser/ui/zan/zan_switches.cc"),
      "piggyback output must name engine/overlay/chrome/browser/ui/zan/zan_switches.cc",
    );

    // (4) Pure ui/ change is allowed even while ZAN_ENGINE_FREEZE is active.
    resetBase();
    fs.appendFileSync(path.join(tmpRepo, "ui/hello.txt"), "ui tweak\n");
    execFileSync("git", ["add", "ui/hello.txt"], { cwd: tmpRepo });
    execFileSync("git", ["commit", "-q", "-m", "ui only"], { cwd: tmpRepo });
    const uiOnly = runBudget({ ZAN_ENGINE_FREEZE: "0.5.11 release cut in progress", EVENT_NAME: "pull_request" });
    assert.equal(uiOnly.status, 0, `${uiOnly.stdout}\n${uiOnly.stderr}`);
  } finally {
    fs.rmSync(tmpRepo, { recursive: true, force: true });
  }
});

test("gcp-win-release.mjs runs chrome/browser/ui/zan:zan preflight with -k 0 before full chrome compile under pipefail", () => {
  const src = fs.readFileSync(path.join(rootDir, "engine/scripts/gcp-win-release.mjs"), "utf8");
  assert.match(src, /set -euo pipefail/, "gcp-win-release.mjs startup script must preserve pipefail");
  const preflightCmd = "autoninja -C out/Release -k 0 chrome/browser/ui/zan:zan";
  const fullCmd = "autoninja -C out/Release -k 0 chrome ";
  const preflightIdx = src.indexOf(preflightCmd);
  const fullIdx = src.indexOf(fullCmd);
  assert.ok(preflightIdx >= 0, `gcp-win-release.mjs must run "${preflightCmd}"`);
  assert.ok(fullIdx >= 0, `gcp-win-release.mjs must run "${fullCmd.trim()}"`);
  assert.ok(preflightIdx < fullIdx, "chrome/browser/ui/zan:zan preflight must run before full chrome compile");
});

test("version-metadata.mjs writes optional crashUploadUrl/crashEnvironment only when configured and validates URL strictly", () => {
  // Dry-run / local build: empty crashUploadUrl omits both fields completely.
  const dryMeta = buildZanVersionMetadata({
    version: "0.5.12",
    engineVersion: "0.5.12-m159.0.8154.113",
    hostSource: "manifest",
    platform: "darwin-arm64",
    engineBuild: null,
    crashUploadUrl: "",
    crashEnvironment: "release",
  });
  assert.equal("crashUploadUrl" in dryMeta, false);
  assert.equal("crashEnvironment" in dryMeta, false);

  // Live release with valid HTTPS Sentry minidump URL writes both fields and defaults environment to "release".
  const sentryUrl = "https://o12345.ingest.us.sentry.io/api/67890/minidump/?sentry_key=abc123";
  const relMeta = buildZanVersionMetadata({
    version: "0.5.12",
    engineVersion: "0.5.12-m159.0.8154.113",
    hostSource: "manifest",
    platform: "win32-x64",
    engineBuild: null,
    crashUploadUrl: sentryUrl,
  });
  assert.equal(relMeta.crashUploadUrl, sentryUrl);
  assert.equal(relMeta.crashEnvironment, "release");

  // Local loopback test endpoints and trailing-slash-free /minidump are permitted and canonicalized.
  assert.equal(
    validateCrashUploadUrl("http://127.0.0.1:8123/api/1/minidump/"),
    "http://127.0.0.1:8123/api/1/minidump/",
  );
  assert.equal(
    validateCrashUploadUrl("http://localhost:9000/minidump?sentry_key=test"),
    "http://localhost:9000/minidump?sentry_key=test",
  );

  // Invalid URLs (non-HTTPS remote, userinfo, fragment, trailing segment after /minidump/, missing /minidump/, malformed) are rejected.
  assert.throws(() => validateCrashUploadUrl("http://sentry.example.com/api/1/minidump/"), /Invalid --crash-upload-url protocol/);
  assert.throws(() => validateCrashUploadUrl("https://user:pass@sentry.example.com/api/1/minidump/"), /must not contain userinfo/);
  assert.throws(() => validateCrashUploadUrl("https://sentry.example.com/api/1/minidump/#frag"), /must not contain a fragment/);
  assert.throws(() => validateCrashUploadUrl("https://sentry.example.com/api/1/minidump/#"), /must not contain a fragment/);
  assert.throws(() => validateCrashUploadUrl("https://sentry.example.com/api/1/minidump/other"), /must end with \/minidump\/ or \/minidump/);
  assert.throws(() => validateCrashUploadUrl("https://sentry.example.com/api/1/store/"), /must end with \/minidump\/ or \/minidump/);
  assert.throws(() => validateCrashUploadUrl("not a url"), /must be a valid URL/);

  // package-win.mjs rejects invalid --crash-upload-url immediately before building/syncing.
  const badWin = spawnSync(
    process.execPath,
    [path.join(scriptDir, "package-win.mjs"), "--crash-upload-url", "http://evil.example/api/1/minidump/", "--skip-build"],
    { encoding: "utf8" },
  );
  assert.notEqual(badWin.status, 0);
  assert.match(`${badWin.stdout}\n${badWin.stderr}`, /Invalid --crash-upload-url/);

  if (process.platform === "darwin") {
    const badMac = spawnSync(
      process.execPath,
      [path.join(scriptDir, "package-mac.mjs"), "--crash-upload-url", "https://sentry.example.com/api/1/envelope/", "--skip-build"],
      { encoding: "utf8" },
    );
    assert.notEqual(badMac.status, 0);
    assert.match(`${badMac.stdout}\n${badMac.stderr}`, /Invalid --crash-upload-url/);
  }
});

test("version-metadata.mjs writes googleApiKey only when configured, never prints it, and a release candidate must carry it and the crash upload URL", () => {
  const base = { version: "0.5.25", engineVersion: "0.5.25-m159.0.8154.113", hostSource: "manifest", platform: "darwin-arm64" };
  const key = `AIza${"x".repeat(35)}`;
  assert.equal("googleApiKey" in buildZanVersionMetadata({ ...base, googleApiKey: "" }), false);
  assert.equal(buildZanVersionMetadata({ ...base, googleApiKey: ` ${key}\n` }).googleApiKey, key);
  const notAIza = `BIza${"x".repeat(35)}`;
  for (const bad of [key.slice(0, -1), `${key}x`, key.replace("x", "!"), notAIza, key.toLowerCase()]) {
    assert.throws(() => validateGoogleApiKey(bad), (err) => /expected AIza and 35 more/.test(err.message) && !err.message.includes(bad));
  }

  // The check of a written zan-version.json: the key as the engine accepts it, and the very one packaged. No
  // message carries the value or any of the file's text.
  const url = "https://o1.ingest.example.com/api/2/minidump/?sentry_key=0123456789abcdef";
  const text = (googleApiKey, crashUploadUrl = url) => JSON.stringify({ ...base, crashUploadUrl, googleApiKey });
  const other = `AIza${"y".repeat(35)}`;
  const line = assertReleaseVersionMetadata(text(key), { crashUploadUrl: url, googleApiKey: key });
  assert.equal(line, `zan-version.json carries crashUploadUrl (${url.length} characters) and googleApiKey (39 characters)`);
  assert.equal(assertReleaseVersionMetadata(text(key)), line);
  const refused = (jsonText, expected, reason) => assert.throws(
    () => assertReleaseVersionMetadata(jsonText, expected),
    (err) => reason.test(err.message) && !err.message.includes(key) && !err.message.includes(key.slice(0, 8)) && !err.message.includes("xxxx")
      && !err.message.includes("example.com") && !err.message.includes("0123456789abcdef"),
    `${reason}`,
  );
  refused(JSON.stringify({ ...base, crashUploadUrl: url }), { googleApiKey: key }, /lacks googleApiKey \(secret ZAN_GOOGLE_API_KEY\)$/);
  refused(JSON.stringify({ ...base, googleApiKey: key }), { crashUploadUrl: url }, /lacks crashUploadUrl \(secret ZAN_SENTRY_MINIDUMP_URL\)$/);
  for (const bad of [` ${url}`, `${url}\n`, [url], 1, null, "", url.replace("https:", "http:"), url.replace("/minidump/", "/store/"), "not a url"]) {
    refused(text(key, bad), undefined, /has a crashUploadUrl that is not a release's minidump upload URL$/);
  }
  refused(text(key, url.replace("o1.", "o2.")), { crashUploadUrl: url }, /has a crashUploadUrl other than the one packaged$/);
  // What tests point a build at (a collector on this machine) is not what a release may ship, and an address at
  // Sentry itself needs its project path and key.
  const sentry = "https://o1.ingest.us.sentry.io/api/2/minidump/?sentry_key=0123456789abcdef";
  assert.equal(validateReleaseCrashUploadUrl(sentry), sentry);
  assert.equal(validateReleaseCrashUploadUrl(url), url);
  assert.equal(validateReleaseCrashUploadUrl(sentry.replace("sentry.io/", "sentry.io./")), sentry.replace("sentry.io/", "sentry.io./"));
  assert.equal(validateReleaseCrashUploadUrl(""), "");
  for (const local of ["http://127.0.0.1:8080/minidump/", "http://localhost/minidump/"]) {
    assert.equal(validateCrashUploadUrl(local), local, "the local test entry stays");
  }
  for (const bad of [
    "http://127.0.0.1:8080/minidump/", "http://localhost/minidump/", "https://localhost/minidump/", "https://127.0.0.1/minidump/",
    "https://[::1]/minidump/", "https://app.localhost/minidump/", "https://0.0.0.0/minidump/",
    sentry.replace("?sentry_key=0123456789abcdef", ""), sentry.replace("0123456789abcdef", ""), sentry.replace("/api/2/", "/"),
    "https://sentry.io/minidump/?sentry_key=0123456789abcdef",
    "https://localhost./minidump/", "https://app.localhost./minidump/",
    sentry.replace("sentry.io/", "sentry.io./").replace("?sentry_key=0123456789abcdef", ""), sentry.replace("sentry.io/", "sentry.io./").replace("/api/2/", "/"),
    sentry.replace("0123456789abcdef", "%20"), sentry.replace("0123456789abcdef", "+%09"),
  ]) {
    assert.throws(() => validateReleaseCrashUploadUrl(bad), (err) => /for a release candidate/.test(err.message) && !err.message.includes("0123456789abcdef"), bad);
    refused(text(key, bad), undefined, /has a crashUploadUrl that is not a release's minidump upload URL$/);
  }
  for (const bad of [` ${key}`, `${key}\n`, [key], { key }, 39, null, "", notAIza]) {
    refused(text(bad), undefined, /has a googleApiKey the engine would ignore$/);
  }
  refused(text(other), { googleApiKey: key }, /has a googleApiKey other than the one packaged$/);
  for (const broken of [text(key).replace(`"${key}"`, `${key}"`), text(key).slice(0, -1), "", "null"]) {
    refused(broken, { googleApiKey: key }, /is not valid JSON$|lacks crashUploadUrl/);
  }

  // The same on built archives, which is what a release that reuses an earlier run's packages has to go by.
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-release-config-"));
  try {
    const archive = (name, inner, json) => {
      const root = fs.mkdtempSync(path.join(tmp, "tree-"));
      fs.mkdirSync(path.dirname(path.join(root, inner)), { recursive: true });
      if (json !== null) fs.writeFileSync(path.join(root, inner), json);
      fs.writeFileSync(path.join(root, inner.split("/")[0], "other.txt"), "x");
      const out = path.join(tmp, name);
      fs.rmSync(out, { force: true });
      if (name.endsWith(".zip")) execFileSync("zip", ["-qr", out, inner.split("/")[0]], { cwd: root });
      else execFileSync("tar", ["-czf", out, "-C", root, inner.split("/")[0]]);
      return out;
    };
    for (const [name, inner] of [
      ["Zan-0.5.25-darwin-arm64.tar.gz", "Zan.app/Contents/Resources/zan-version.json"],
      ["Zan-0.5.25-win32-x64.zip", "Zan/zan-version.json"],
    ]) {
      assert.equal(assertReleaseArchive(archive(name, inner, text(key))), line, name);
      assert.throws(() => assertReleaseArchive(archive(name, inner, JSON.stringify(base))), /lacks crashUploadUrl/, name);
      assert.throws(() => assertReleaseArchive(archive(name, inner, JSON.stringify({ ...base, crashUploadUrl: url }))), /lacks googleApiKey/, name);
      assert.throws(() => assertReleaseArchive(archive(name, inner, text(notAIza))), /the engine would ignore/, name);
      assert.throws(() => assertReleaseArchive(archive(name, inner, null)), /Could not read zan-version\.json from /, name);
      // The command line the publish job runs: exit 1 and an ::error:: line when any archive fails.
      const cli = (json) => spawnSync(process.execPath, [path.join(scriptDir, "version-metadata.mjs"), "--check-archives", archive(name, inner, json)], { encoding: "utf8" });
      const good = cli(text(key));
      assert.equal(good.status, 0, good.stderr);
      assert.equal(good.stdout, `${name}: ${line}\n`);
      const bad = cli(JSON.stringify(base));
      assert.equal(bad.status, 1, name);
      assert.match(bad.stderr, /^::error::.*lacks crashUploadUrl/, name);
    }
    assert.throws(() => assertReleaseArchive(path.join(tmp, "Zan-0.5.25-darwin-arm64.dmg")), /Not a Zan tar\.gz or zip/);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }

  // Both packagers refuse a release candidate without the key before building anything, take it from the
  // environment only, and check the file they wrote against the key they were given.
  const packagers = process.platform === "darwin" ? ["package-win.mjs", "package-mac.mjs"] : ["package-win.mjs"];
  for (const script of packagers) {
    const run = (env) => spawnSync(process.execPath, [path.join(scriptDir, script), "--skip-build"], {
      encoding: "utf8", env: { PATH: process.env.PATH, ZAN_REQUIRE_RELEASE_CONFIG: "1", ZAN_SENTRY_MINIDUMP_URL: url, ...env },
    });
    const noUrl = run({ ZAN_SENTRY_MINIDUMP_URL: "", ZAN_GOOGLE_API_KEY: key });
    assert.equal(noUrl.status, 1, script);
    assert.match(noUrl.stderr, /a release candidate needs the crash upload URL \(secret ZAN_SENTRY_MINIDUMP_URL\)/, script);
    const localUrl = run({ ZAN_SENTRY_MINIDUMP_URL: "http://127.0.0.1:8080/minidump/", ZAN_GOOGLE_API_KEY: key });
    assert.equal(localUrl.status, 1, script);
    assert.match(localUrl.stderr, /Invalid crash upload URL for a release candidate: must be https and not this machine/, script);
    const noKey = run({});
    assert.equal(noKey.status, 1, script);
    assert.match(noKey.stderr, /a release candidate needs the Google API key \(secret ZAN_GOOGLE_API_KEY\)/, script);
    for (const [bad, length] of [["not-a-key", 9], [notAIza, 39]]) {
      const badKey = run({ ZAN_GOOGLE_API_KEY: bad });
      assert.equal(badKey.status, 1, script);
      assert.match(badKey.stderr, new RegExp(`expected AIza.*got ${length} characters`), script);
      assert.equal(`${badKey.stdout}${badKey.stderr}`.includes(bad), false, script);
    }
  }
  for (const script of ["package-win.mjs", "package-mac.mjs"]) {
    const src = fs.readFileSync(path.join(scriptDir, script), "utf8");
    assert.equal(src.includes('"--google-api-key"'), false, script);
    const written = src.indexOf("fs.writeFileSync(versionMetaPath,");
    const readBack = src.indexOf('if (requireReleaseConfig) console.log(assertReleaseVersionMetadata(fs.readFileSync(versionMetaPath, "utf8"), { crashUploadUrl, googleApiKey }));');
    assert.ok(written >= 0 && readBack > written, `${script} must check the zan-version.json it wrote against what it packaged`);
    // Neither under its own name nor under the one release.yml hands it over by.
    for (const name of ["ZAN_GOOGLE_API_KEY", "ZAN_GOOGLE_API_KEY_SECRET", "ZAN_SENTRY_MINIDUMP_URL", "ZAN_SENTRY_MINIDUMP_URL_SECRET"]) {
      const dropped = src.indexOf(`\ndelete process.env.${name};\n`);
      assert.ok(dropped >= 0 && dropped < src.indexOf("fs.writeFileSync(versionMetaPath,"), `${script} must not pass ${name} on to what it starts`);
    }
  }
});

test("release.yml wires Sentry crash config via env (reuse_run_id & tag safe), stages symbol artifacts, uploads in publish-release before the tag, the GitHub Release and R2, and disables crash upload in smoke/browser tests", () => {
  const yml = fs.readFileSync(path.join(rootDir, ".github/workflows/release.yml"), "utf8");
  const browserDesktopsYml = fs.readFileSync(path.join(rootDir, ".github/workflows/browser-desktops.yml"), "utf8");
  const macJob = yml.slice(yml.indexOf("\n  macos-arm64:\n"), yml.indexOf("\n  windows-x64:\n"));
  const winJob = yml.slice(yml.indexOf("\n  windows-x64:\n"), yml.indexOf("\n  browser-mac:\n"));
  const pubJob = yml.slice(yml.indexOf("\n  publish-release:\n"));

  const candidateGate = "inputs.publish_release == true || inputs.require_win_signing == true || startsWith(github.ref, 'refs/tags/')";

  // Pass ZAN_SENTRY_MINIDUMP_URL via env (never CLI argv) and gate on signed release candidates / live releases / tags.
  assert.equal(/^\s+ZAN_SENTRY_MINIDUMP_URL:/m.test(yml), false, "use ZAN_SENTRY_MINIDUMP_URL_SECRET so un-gated runs cannot inherit it");
  assert.equal(yml.includes("--crash-upload-url"), false, "release.yml must pass ZAN_SENTRY_MINIDUMP_URL via env, not CLI argv");
  const gatedSecretLine = `ZAN_SENTRY_MINIDUMP_URL_SECRET: \${{ (${candidateGate}) && secrets.ZAN_SENTRY_MINIDUMP_URL || '' }}`;
  assert.ok(macJob.includes(gatedSecretLine), "macos-arm64 must gate ZAN_SENTRY_MINIDUMP_URL_SECRET on candidateGate");
  const gatedKeyLine = `ZAN_GOOGLE_API_KEY_SECRET: \${{ (${candidateGate}) && secrets.ZAN_GOOGLE_API_KEY || '' }}`;
  assert.equal(/^\s+ZAN_GOOGLE_API_KEY:/m.test(yml), false, "use ZAN_GOOGLE_API_KEY_SECRET so un-gated runs cannot inherit it");
  for (const [job, text] of [["macos-arm64", macJob], ["windows-x64", winJob]]) {
    assert.ok(text.includes(gatedKeyLine), `${job} must gate ZAN_GOOGLE_API_KEY_SECRET on candidateGate`);
    assert.ok(/unset ZAN_GOOGLE_API_KEY ZAN_REQUIRE_RELEASE_CONFIG\n|Remove-Item Env:ZAN_GOOGLE_API_KEY /.test(text), `${job} must not inherit the key`);
  }
  // What sets them, as statements of the packaging step (a name in a comment or in the clean-up does not count).
  const statements = (job) => job.split("\n").map((l) => l.trim()).filter((l) => l && !l.startsWith("#"));
  for (const want of ["export ZAN_REQUIRE_RELEASE_CONFIG=1", 'export ZAN_GOOGLE_API_KEY="${ZAN_GOOGLE_API_KEY_SECRET}"']) {
    assert.ok(statements(macJob).includes(want), `macos-arm64 must run: ${want}`);
  }
  for (const want of ['$env:ZAN_REQUIRE_RELEASE_CONFIG = "1"', "$env:ZAN_GOOGLE_API_KEY = $env:ZAN_GOOGLE_API_KEY_SECRET"]) {
    assert.ok(statements(winJob).includes(want), `windows-x64 must run: ${want}`);
  }
  // A release reads the key from inside the archives it is about to publish, before anything goes to R2.
  {
    const check = pubJob.indexOf("node scripts/release/version-metadata.mjs --check-archives \\\n");
    assert.ok(check >= 0 && check < pubJob.indexOf("      - name: Publish R2 release artifacts"), "publish-release must check the packaged key before publishing");
    const stepText = pubJob.slice(pubJob.lastIndexOf("\n      - name: ", check), pubJob.indexOf("\n      - name: ", check));
    assert.equal(/continue-on-error|\n        if:/.test(stepText), false, "the packaged key check must always run and must fail the job");
    for (const file of ['"release-assets/Zan-${VER}-darwin-arm64.tar.gz"', '"release-assets/Zan-${VER}-win32-x64.zip"']) {
      assert.ok(stepText.includes(file), `the packaged key check must read ${file}`);
    }
  }
  assert.ok(macJob.includes("unset ZAN_SENTRY_MINIDUMP_URL ZAN_CRASH_ENVIRONMENT"));
  assert.ok(statements(macJob).includes('export ZAN_SENTRY_MINIDUMP_URL="${ZAN_SENTRY_MINIDUMP_URL_SECRET}"'));
  assert.equal(/ZAN_CRASH_CONFIG_ENABLED[^\n]*ZAN_SENTRY_MINIDUMP_URL_SECRET/.test(yml), false, "an unset crash upload URL must reach the packager, which fails on it");
  assert.ok(macJob.includes("          if-no-files-found: error\n          name: zan-debug-symbols-darwin-arm64-a${{ github.run_attempt }}"), "a macOS build without symbols must fail");
  assert.equal(macJob.includes("sentry-cli"), false, "macos-arm64 must not upload symbols to Sentry directly");

  assert.ok(winJob.includes(gatedSecretLine), "windows-x64 must gate ZAN_SENTRY_MINIDUMP_URL_SECRET on candidateGate");
  assert.ok(winJob.includes("Remove-Item Env:ZAN_SENTRY_MINIDUMP_URL"));
  assert.ok(winJob.includes('$env:ZAN_SENTRY_MINIDUMP_URL = $env:ZAN_SENTRY_MINIDUMP_URL_SECRET'));
  assert.ok(winJob.includes("name: zan-debug-symbols-win32-x64-a${{ github.run_attempt }}"));
  assert.equal(winJob.includes("sentry-cli"), false, "windows-x64 must not upload symbols to Sentry directly");

  // Single unified Sentry symbol upload in publish-release, supporting both current run and reuse_run_id + attempt-pinned artifacts + pinned @sentry/cli.
  const start = pubJob.indexOf("      - name: Upload debug symbols to Sentry\n");
  assert.ok(start >= 0, "publish-release missing unified Upload debug symbols to Sentry step");
  const next = pubJob.indexOf("\n      - ", start + 1);
  const pubSymStep = pubJob.slice(start, next < 0 ? undefined : next);
  // It runs before this run writes any of a release (the tag, the GitHub Release, R2), always, and fails the job.
  // What its script does is run for real in the next test; here, where it stands.
  const at = (name) => {
    const i = pubJob.indexOf(`      - name: ${name}`);
    assert.ok(i >= 0, `publish-release has no step ${name}`);
    return i;
  };
  for (const later of ["Ensure Git tag v<version>", "Create or update GitHub Release (opt-in)", "Publish R2 release artifacts"]) {
    assert.ok(start < at(later), `symbols must reach Sentry before: ${later}`);
    const laterStep = pubJob.slice(at(later), pubJob.indexOf("\n      - ", at(later) + 1));
    assert.equal(/always\(\)|failure\(\)|cancelled\(\)|continue-on-error/.test(laterStep), false, `${later} must not run after a failed step`);
  }
  assert.ok(pubSymStep.includes("        if: ${{ inputs.publish_release == true || startsWith(github.ref, 'refs/tags/') }}\n"));
  assert.equal(/continue-on-error|vars\.SENTRY_ORG != ''/.test(pubSymStep), false, "the symbol upload must fail the release, not skip");
  assert.match(pubSymStep, /timeout-minutes: [1-9]\d*\n/);
  assert.ok(pubSymStep.includes("SOURCE_RUN: ${{ needs.resolve-version.outputs.reuse_run_id || github.run_id }}"));
  assert.ok(pubSymStep.includes("SOURCE_ATTEMPT: ${{ steps.reuse.outputs.attempt || github.run_attempt }}"));
  assert.ok(pubSymStep.includes('ART="zan-debug-symbols-${PLAT}-a${SOURCE_ATTEMPT}"'));
  assert.ok(pubSymStep.includes("gh api --paginate"));
  assert.ok(pubSymStep.includes('SENTRY_CLI_VERSION="4.9.0"') && pubSymStep.includes('"@sentry/cli@${SENTRY_CLI_VERSION}"'), "must pin exact @sentry/cli version");
  assert.ok(pubSymStep.includes('"${SENTRY_CLI_BIN}" releases new "zan@${VER}"'));

  // Smoke & real browser tests disable crash uploads via ZAN_DISABLE_CRASH_UPLOAD=1 (zero Chromium visual side effects).
  assert.ok(winJob.includes('ZAN_DISABLE_CRASH_UPLOAD: "1"'));
  assert.ok(browserDesktopsYml.includes('ZAN_DISABLE_CRASH_UPLOAD: "1"'));

  // macOS GPU/remote build scripts emit -gline-tables-only, write dSYM only when ZAN_DSYM_OUT_DIR is set, and strip debug info.
  for (const rel of ["ui/scripts/build-mac-gpu.sh", "ui/scripts/build-mac-remote.sh"]) {
    const script = fs.readFileSync(path.join(rootDir, rel), "utf8");
    assert.ok(script.includes("-gline-tables-only"), `${rel} must pass -gline-tables-only`);
    assert.ok(script.includes("ZAN_DSYM_OUT_DIR") && script.includes("dsymutil"), `${rel} must conditionally run dsymutil`);
    assert.ok(script.includes('strip -S "$out"'), `${rel} must strip debug info from runtime dylib`);
  }
  const remoteScript = fs.readFileSync(path.join(rootDir, "ui/scripts/build-mac-remote.sh"), "utf8");
  assert.ok(remoteScript.includes('pkg="ui/packages/.remote"'), "build-mac-remote.sh must use deterministic ui/packages/.remote directory");
  assert.equal(remoteScript.includes("PION_NO_PROVENANCE"), false, "build-mac-remote.sh must preserve __PIONPROV provenance");
});

test("release.yml's symbol step, run for real against stand-ins: only symbols Sentry reports assembled let a release go on, and a failure starts nothing", () => {
  if (process.platform === "win32") return;
  const yml = fs.readFileSync(path.join(rootDir, ".github/workflows/release.yml"), "utf8");
  const stepAt = yml.indexOf("      - name: Upload debug symbols to Sentry\n");
  const runAt = yml.indexOf("        run: |\n", stepAt) + "        run: |\n".length;
  const script = yml.slice(runAt, yml.indexOf("\n      - name: ", runAt)).split("\n").map((l) => l.replace(/^ {10}/, "")).join("\n");
  assert.ok(stepAt >= 0 && script.startsWith("set -euo pipefail\n"));

  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-symbol-step-"));
  try {
    const bin = path.join(tmp, "bin");
    fs.mkdirSync(bin);
    const tool = (name, body) => fs.writeFileSync(path.join(bin, name), body, { mode: 0o755 });
    // gh: lists the artifact names it is told to, and "downloads" by copying a fixture of that name.
    tool("gh", `#!/usr/bin/env bash
echo "gh $*" >> "$STUB_LOG"
if [[ "$1" == api && "$2" == --paginate ]]; then
  [[ "$STUB_GH" == list-fails ]] && exit 1
  printf '%s\\n' $STUB_ARTIFACTS
  exit 0
fi
if [[ "$1 $2" == "run download" ]]; then
  [[ "$STUB_GH" == download-fails ]] && exit 1
  cp -R "$STUB_FIXTURES/$5/." "$7/"
  exit 0
fi
exit 1
`);
    tool("npm", `#!/usr/bin/env bash\necho "npm $*" >> "$STUB_LOG"\nexit 1\n`);
    // sentry-cli 4.9.0 as measured: the scan names what it recognises (a dSYM's DWARF file; here its content is
    // the debug id), the upload reports each file's state on the server, and exits 1 only when one is "error".
    tool("sentry-cli", `#!/usr/bin/env node
const fs = require("fs"), path = require("path");
const args = process.argv.slice(2);
if (args[0] === "--version") { console.log("sentry-cli 4.9.0"); process.exit(0); }
fs.appendFileSync(process.env.STUB_LOG, "sentry-cli " + args.join(" ") + "\\n");
const mode = process.env.STUB_SENTRY || "ok";
if (args[0] === "releases") process.exit(mode === "release-fails" ? 1 : 0);
const found = [];
const walk = (dir) => { for (const e of fs.readdirSync(dir, { withFileTypes: true })) {
  const p = path.join(dir, e.name);
  if (e.isDirectory()) walk(p);
  else if (/\\.dSYM\\/Contents\\/Resources\\/DWARF\\/[^/]+$/.test(p) || /\\.pdb$/.test(p)) found.push({ name: e.name, debugId: fs.readFileSync(p, "utf8").trim() });
} };
walk(args[args.length - 1]);
const out = (o, code) => { console.log(JSON.stringify(o)); process.exit(code); };
if (args.includes("--no-upload")) out({ uploaded: false, files: found, filesUploaded: 0 }, mode === "scan-fails" ? 1 : 0);
if (mode === "upload-fails") process.exit(1);
if (mode === "not-sent") out({ uploaded: false, files: found, filesUploaded: 0 }, 0);
if (mode === "unreported") out({ org: "o", project: "p", uploaded: true, files: found.slice(1).map((f) => ({ ...f, state: "ok", detail: null })), filesUploaded: found.length - 1 }, 0);
if (mode === "conflict") out({ org: "o", project: "p", uploaded: true, files: [{ ...found[0], state: "error", detail: "x" }, ...found.map((f) => ({ ...f, state: "ok", detail: null }))], filesUploaded: found.length }, 0);
if (mode === "conflict-ok-last") out({ org: "o", project: "p", uploaded: true, files: [...found.map((f) => ({ ...f, state: "ok", detail: null })), { ...found[0], state: "error", detail: "x" }], filesUploaded: found.length }, 0);
const state = mode === "server-error" || mode === "server-error-exit-0" ? "error" : mode === "pending" ? "created" : "ok";
out({ org: "o", project: "p", uploaded: mode !== "ok-but-not-sent", files: found.map((f) => ({ ...f, state, detail: null })), filesUploaded: state !== "ok" ? 0 : found.length }, mode === "server-error" || mode === "ok-but-exit-1" ? 1 : 0);
`);
    const fixtures = path.join(tmp, "fixtures");
    const mac = "zan-debug-symbols-darwin-arm64-a2";
    const win = "zan-debug-symbols-win32-x64-a2";
    const put = (rel, text) => {
      fs.mkdirSync(path.dirname(path.join(fixtures, rel)), { recursive: true });
      fs.writeFileSync(path.join(fixtures, rel), text);
    };
    put(`good/${mac}/ZanLauncher.dSYM/Contents/Resources/DWARF/ZanLauncher`, "11111111-1111-3111-8111-111111111111");
    put(`good/${mac}/ZanLauncher.dSYM/Contents/Info.plist`, "<plist/>");
    put(`good/${mac}/libzan_invar_gpu.dylib.dSYM/Contents/Resources/DWARF/libzan_invar_gpu.dylib`, "22222222-2222-3222-8222-222222222222");
    put(`good/${win}/ZanLauncher.pdb`, "33333333-3333-3333-8333-333333333333");
    put(`plist-only/${mac}/ZanLauncher.dSYM/Contents/Info.plist`, "<plist/>");
    put(`win-empty/${mac}/ZanLauncher.dSYM/Contents/Resources/DWARF/ZanLauncher`, "11111111-1111-3111-8111-111111111111");
    put(`win-empty/${win}/readme.txt`, "nothing to symbolicate with");

    let n = 0;
    const go = ({ artifacts = [mac], fixture = "good", sentry = "ok", gh = "ok", env = {} } = {}) => {
      const runnerTemp = path.join(tmp, `runner-${++n}`);
      fs.mkdirSync(runnerTemp);
      const log = path.join(runnerTemp, "calls.log");
      fs.writeFileSync(log, "");
      const stepFile = path.join(runnerTemp, "step.sh");
      fs.writeFileSync(stepFile, script);
      const res = spawnSync("bash", ["--noprofile", "--norc", "-eo", "pipefail", stepFile], {
        cwd: rootDir,
        encoding: "utf8",
        env: {
          PATH: `${bin}${path.delimiter}${path.dirname(process.execPath)}${path.delimiter}/usr/bin${path.delimiter}/bin`,
          RUNNER_TEMP: runnerTemp, GITHUB_REPOSITORY: "example/zan", GH_TOKEN: "t", SOURCE_RUN: "77", SOURCE_ATTEMPT: "2", VER: "0.5.25",
          SENTRY_AUTH_TOKEN: "t", SENTRY_ORG: "o", SENTRY_PROJECT: "p",
          STUB_LOG: log, STUB_FIXTURES: path.join(fixtures, fixture), STUB_ARTIFACTS: artifacts.join(" "), STUB_SENTRY: sentry, STUB_GH: gh,
          ...env,
        },
      });
      return { status: res.status, out: `${res.stdout}${res.stderr}`, calls: fs.readFileSync(log, "utf8").split("\n").filter(Boolean), runnerTemp };
    };
    const symDir = (r, plat) => path.join(r.runnerTemp, "zan-sentry-symbols", plat);
    const scanOf = (r, plat, types) => `sentry-cli debug-files upload --no-upload ${types} --json ${symDir(r, plat)}`;
    const uploadOf = (r, plat, types) => `sentry-cli debug-files upload ${types} --wait --json ${symDir(r, plat)}`;
    const release = ["sentry-cli releases new zan@0.5.25", "sentry-cli releases finalize zan@0.5.25"];
    const listing = "gh api --paginate repos/example/zan/actions/runs/77/artifacts --jq .artifacts[] | select(.expired | not) | .name";
    const download = (r, art, plat) => `gh run download 77 --name ${art} --dir ${symDir(r, plat)}`;

    // Passing: every call, in order. Symbols Sentry already holds pass too (nothing new uploaded).
    for (const sentry of ["ok", "already-there"]) {
      const r = go({ sentry });
      assert.equal(r.status, 0, r.out);
      assert.deepEqual(r.calls, [
        listing, download(r, mac, "darwin-arm64"),
        scanOf(r, "darwin-arm64", "--type dsym"), uploadOf(r, "darwin-arm64", "--type dsym"), ...release,
      ], sentry);
      assert.match(r.out, /::warning::no symbol artifact zan-debug-symbols-win32-x64-a2 in run 77/);
      assert.match(r.out, /darwin-arm64: Sentry holds 2 debug file\(s\): 11111111-1111-3111-8111-111111111111, 22222222-2222-3222-8222-222222222222/);
    }
    {
      const r = go({ artifacts: [mac, win, "zan-debug-symbols-darwin-arm64-a1"] });
      assert.equal(r.status, 0, r.out);
      assert.deepEqual(r.calls, [
        listing, download(r, mac, "darwin-arm64"), download(r, win, "win32-x64"),
        scanOf(r, "darwin-arm64", "--type dsym"), uploadOf(r, "darwin-arm64", "--type dsym"),
        scanOf(r, "win32-x64", "--type pdb --type pe"), uploadOf(r, "win32-x64", "--type pdb --type pe"), ...release,
      ]);
    }
    {
      // A Windows artifact with nothing recognisable in it is the one thing let through, with a warning.
      const r = go({ artifacts: [mac, win], fixture: "win-empty" });
      assert.equal(r.status, 0, r.out);
      assert.match(r.out, /::warning::no win32-x64 debug symbols recognised in /);
      assert.deepEqual(r.calls.slice(3), [
        scanOf(r, "darwin-arm64", "--type dsym"), uploadOf(r, "darwin-arm64", "--type dsym"), scanOf(r, "win32-x64", "--type pdb --type pe"), ...release,
      ]);
    }

    // Failing: exit 1, the Sentry release is never created, and nothing but the listing and downloads was asked of
    // GitHub (the steps after this one tag, release and publish; a failed step is where the job ends).
    const fails = (name, opts, { reason, uploads }) => {
      const r = go(opts);
      assert.notEqual(r.status, 0, `${name} must fail the step\n${r.out}`);
      assert.match(r.out, reason, name);
      assert.equal(r.calls.some((c) => c.startsWith("sentry-cli releases")), false, `${name}: no Sentry release`);
      assert.equal(r.calls.some((c) => c.startsWith("gh ") && c !== listing && !c.startsWith("gh run download 77 ")), false, `${name}: nothing else on GitHub`);
      assert.equal(r.calls.some((c) => c.startsWith("npm ")), false, name);
      assert.equal(r.calls.filter((c) => c.includes(" --wait ")).length, uploads, `${name}: uploads attempted`);
    };
    for (const missing of ["SENTRY_AUTH_TOKEN", "SENTRY_ORG", "SENTRY_PROJECT"]) {
      fails(`no ${missing}`, { env: { [missing]: "" } }, { reason: new RegExp(`::error::${missing} is not configured`), uploads: 0 });
    }
    fails("artifact listing fails", { gh: "list-fails" }, { reason: /[^]*/, uploads: 0 });
    fails("no macOS artifact", { artifacts: [win] }, { reason: /::error::symbol artifact zan-debug-symbols-darwin-arm64-a2 is missing from run 77 \(attempt 2\)/, uploads: 0 });
    fails("another attempt's macOS artifact", { artifacts: ["zan-debug-symbols-darwin-arm64-a1"] }, { reason: /is missing from run 77/, uploads: 0 });
    fails("download fails", { gh: "download-fails" }, { reason: /[^]*/, uploads: 0 });
    fails("macOS artifact holds only an Info.plist", { fixture: "plist-only" }, { reason: /::error::No darwin-arm64 debug symbols recognised in /, uploads: 0 });
    fails("scan fails", { sentry: "scan-fails" }, { reason: /::error::Could not scan darwin-arm64 symbols/, uploads: 0 });
    fails("upload exits 1", { sentry: "upload-fails" }, { reason: /::error::Sentry did not take the darwin-arm64 debug symbols \(exit 1; 11111111-[^)]*not reported/, uploads: 1 });
    fails("server rejects a file", { sentry: "server-error" }, { reason: /::error::Sentry did not take the darwin-arm64 debug symbols \(exit 1; 11111111-1111-3111-8111-111111111111: error, 22222222/, uploads: 1 });
    fails("server rejects a file and the CLI exits 0", { sentry: "server-error-exit-0" }, { reason: /Sentry did not take the darwin-arm64 debug symbols \(exit 0; 11111111-1111-3111-8111-111111111111: error/, uploads: 1 });
    fails("server has not finished a file", { sentry: "pending" }, { reason: /11111111-1111-3111-8111-111111111111: created/, uploads: 1 });
    fails("a scanned file is not in the result", { sentry: "unreported" }, { reason: /\(exit 0; 11111111-1111-3111-8111-111111111111: not reported\)/, uploads: 1 });
    for (const sentry of ["conflict", "conflict-ok-last"]) {
      fails(`one debug id reported both ok and error (${sentry})`, { sentry }, { reason: /\(exit 0; 11111111-1111-3111-8111-111111111111: (error\/ok|ok\/error)\)/, uploads: 1 });
    }
    fails("nothing was sent", { sentry: "not-sent" }, { reason: /Sentry did not take the darwin-arm64 debug symbols/, uploads: 1 });
    fails("all reported ok but the CLI exits 1", { sentry: "ok-but-exit-1" }, { reason: /Sentry did not take the darwin-arm64 debug symbols \(exit 1\)/, uploads: 1 });
    fails("all reported ok in a run that sent nothing", { sentry: "ok-but-not-sent" }, { reason: /Sentry did not take the darwin-arm64 debug symbols \(exit 0\)/, uploads: 1 });
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("the macOS packager holds each of Zan's own binaries to a dSYM of the same UUID and fails on any other", () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-mac-symbols-"));
  try {
    // A thin arm64 Mach-O of LC_UUID and, for a dSYM's DWARF file, a __DWARF segment whose __debug_line section
    // states `lines` bytes: all the check reads.
    const macho = (uuid, { cpu = 0x0100000c, withUuid = true, lines = null, bigEndian = false } = {}) => {
      const seg = lines === null ? 0 : 72 + 2 * 80;
      const b = Buffer.alloc(32 + 24 + seg);
      const u32 = (v, off) => (bigEndian ? b.writeUInt32BE(v, off) : b.writeUInt32LE(v, off));
      const u64 = (v, off) => (bigEndian ? b.writeBigUInt64BE(BigInt(v), off) : b.writeBigUInt64LE(BigInt(v), off));
      u32(0xfeedfacf, 0);
      u32(cpu, 4);
      u32(lines === null ? 2 : 10, 12);
      u32(lines === null ? 1 : 2, 16);
      u32(24 + seg, 20);
      u32(withUuid ? 0x1b : 0x32, 32);
      u32(24, 36);
      Buffer.from(uuid.replaceAll("-", ""), "hex").copy(b, 40);
      if (lines !== null) {
        u32(0x19, 56);
        u32(seg, 60);
        b.write("__DWARF", 64, "latin1");
        u32(2, 56 + 64);
        b.write("__debug_info", 56 + 72, "latin1");
        b.write("__DWARF", 56 + 72 + 16, "latin1");
        u64(4096, 56 + 72 + 40);
        b.write("__debug_line", 56 + 72 + 80, "latin1");
        b.write("__DWARF", 56 + 72 + 80 + 16, "latin1");
        u64(lines, 56 + 72 + 80 + 40);
      }
      return b;
    };
    const fat = (uuid) => {
      const thin = macho(uuid);
      const head = Buffer.alloc(4096);
      head.writeUInt32BE(0xcafebabe, 0);
      head.writeUInt32BE(2, 4);
      head.writeUInt32BE(0x01000007, 8);
      head.writeUInt32BE(8192, 16);
      head.writeUInt32BE(thin.length, 20);
      head.writeUInt32BE(0x0100000c, 28);
      head.writeUInt32BE(4096, 36);
      head.writeUInt32BE(thin.length, 40);
      return Buffer.concat([head, thin, Buffer.alloc(4096 - thin.length), macho("99999999-9999-3999-8999-999999999999", { cpu: 0x01000007 })]);
    };
    const U = { launcher: "E65F890B-94A5-3CC0-AB98-797E2AE6570D", gpu: "F841FC0F-CE9C-38CE-8AF5-983F7D340727", remote: "A79BB9AB-32C2-355B-AA3D-1E83E9CB61B6",
      other: "22FB30D5-D7CF-33A2-9A63-9D3FDE5CAEB5", host: "4C4C446A-5555-3144-A168-C32C146FB818" };
    const put = (root, rel, data) => {
      fs.mkdirSync(path.dirname(path.join(root, rel)), { recursive: true });
      fs.writeFileSync(path.join(root, rel), data);
    };
    const one = path.join(tmp, "one");
    put(one, "thin", macho(U.launcher));
    put(one, "fat", fat(U.gpu));
    put(one, "x86", macho(U.other, { cpu: 0x01000007 }));
    put(one, "no-uuid", macho(U.other, { withUuid: false }));
    put(one, "text", "#!/bin/sh\n");
    put(one, "tiny", "ab");
    assert.equal(readMachOUuid(path.join(one, "thin")), U.launcher);
    assert.equal(readMachOUuid(path.join(one, "fat")), U.gpu, "the arm64 slice of a universal file");
    assert.equal(readMachOUuid(path.join(one, "x86")), "");
    assert.equal(readMachOUuid(path.join(one, "no-uuid")), "");
    assert.equal(readMachOUuid(path.join(one, "text")), null);
    assert.equal(readMachOUuid(path.join(one, "tiny")), null);
    // fat64 is Mach-O too. Its slices are not read, so a binary of Zan's own in that form fails for want of a UUID
    // instead of passing as "not a binary".
    for (const magic of [0xcafebabf, 0xbfbafeca]) {
      const b = Buffer.alloc(64);
      b.writeUInt32BE(magic, 0);
      put(one, "fat64", b);
      assert.equal(readMachOUuid(path.join(one, "fat64")), "", magic.toString(16));
    }
    put(one, "lines", macho(U.launcher, { lines: 2324 }));
    put(one, "lines-be", macho(U.launcher, { lines: 2324, bigEndian: true }));
    put(one, "no-lines", macho(U.launcher, { lines: 0 }));
    assert.equal(readMachOUuid(path.join(one, "lines")), U.launcher);
    assert.equal(readMachOSectionSize(path.join(one, "lines"), "__DWARF", "__debug_line"), 2324);
    assert.equal(readMachOSectionSize(path.join(one, "lines-be"), "__DWARF", "__debug_line"), 2324);
    assert.equal(readMachOSectionSize(path.join(one, "lines"), "__DWARF", "__debug_info"), 4096);
    assert.equal(readMachOSectionSize(path.join(one, "lines"), "__TEXT", "__debug_line"), 0, "the segment counts, not only the section");
    assert.equal(readMachOSectionSize(path.join(one, "no-lines"), "__DWARF", "__debug_line"), 0);
    assert.equal(readMachOSectionSize(path.join(one, "thin"), "__DWARF", "__debug_line"), 0);
    assert.equal(readMachOSectionSize(path.join(one, "text"), "__DWARF", "__debug_line"), null);

    // The app as 0.5.24 shipped it: three binaries of Zan's own, the Chromium host, two Pion programs.
    const fw = "Contents/Frameworks/Chromium Framework.framework/Versions/159.0.8154.113";
    const build = (name, { launcher = U.launcher, extra = [] } = {}) => {
      const app = path.join(tmp, name, "Zan.app");
      put(app, "Contents/MacOS/ZanLauncher", macho(launcher));
      put(app, "Contents/Frameworks/libzan_invar_gpu.dylib", macho(U.gpu));
      put(app, "Contents/Frameworks/libzan_remote.dylib", macho(U.remote));
      put(app, "Contents/MacOS/Chromium", macho("4C4C4453-5555-3144-A153-3E49BB4D6495"));
      put(app, "Contents/MacOS/zan-updater", macho("9A864425-A0F5-3643-B3FA-C411D57E9FC3"));
      put(app, "Contents/MacOS/zan-setup-ui", macho("C88E54B7-E896-32E0-9F88-1BE371247489"));
      put(app, `${fw}/Chromium Framework`, macho(U.host));
      put(app, `${fw}/Helpers/chrome_crashpad_handler`, macho("4C4C44C1-5555-3144-A1F6-7A47471E1991"));
      put(app, "Contents/Resources/zan-version.json", "{}");
      put(app, "Contents/Info.plist", "<plist/>");
      fs.symlinkSync("Versions/159.0.8154.113/Chromium Framework", path.join(app, "Contents/Frameworks/Chromium Framework.framework/Chromium Framework"));
      for (const [rel, data] of extra) put(app, rel, data);
      return app;
    };
    const symbols = (name, entries) => {
      const dir = path.join(tmp, name);
      fs.mkdirSync(dir, { recursive: true });
      for (const [bundle, uuid, lines = 2324] of entries) {
        put(dir, `${bundle}.dSYM/Contents/Resources/DWARF/${bundle}`, macho(uuid, { lines }));
        put(dir, `${bundle}.dSYM/Contents/Info.plist`, "<plist/>");
      }
      return dir;
    };
    const good = symbols("sym-good", [["ZanLauncher", U.launcher], ["libzan_invar_gpu.dylib", U.gpu], ["libzan_remote.dylib", U.remote]]);
    assert.deepEqual([...readDsymUuids(good).withoutLines], []);
    assert.deepEqual([...readDsymUuids(good).byUuid].sort(), [[U.remote, "libzan_remote.dylib.dSYM"], [U.launcher, "ZanLauncher.dSYM"], [U.gpu, "libzan_invar_gpu.dylib.dSYM"]].sort());

    const app = build("app");
    const ok = assertMacSymbolsMatchApp({ appPath: app, dsymDir: good });
    assert.deepEqual(ok.matched, [
      { file: "Contents/Frameworks/libzan_invar_gpu.dylib", uuid: U.gpu, dsym: "libzan_invar_gpu.dylib.dSYM" },
      { file: "Contents/Frameworks/libzan_remote.dylib", uuid: U.remote, dsym: "libzan_remote.dylib.dSYM" },
      { file: "Contents/MacOS/ZanLauncher", uuid: U.launcher, dsym: "ZanLauncher.dSYM" },
    ]);
    assert.deepEqual(ok.exempt.map((e) => e.file), [
      `${fw}/Chromium Framework`, `${fw}/Helpers/chrome_crashpad_handler`, "Contents/MacOS/Chromium", "Contents/MacOS/zan-setup-ui", "Contents/MacOS/zan-updater",
    ]);
    assert.ok(MAC_SYMBOLS_NOT_FROM_PACKAGING.every(([re, reason]) => re instanceof RegExp && reason.length > 20), "every exemption says why");

    const refused = (appPath, dsymDir, lines) => assert.throws(
      () => assertMacSymbolsMatchApp({ appPath, dsymDir }),
      (err) => lines.every((l) => err.message.includes(l)) && /do not match the packaged app/.test(err.message),
      lines.join(" | "),
    );
    // A dSYM of the same name from another build: the UUID decides, not the name.
    refused(app, symbols("sym-other-build", [["ZanLauncher", U.launcher], ["libzan_invar_gpu.dylib", U.other], ["libzan_remote.dylib", U.remote]]), [
      `Contents/Frameworks/libzan_invar_gpu.dylib: no dSYM with its UUID ${U.gpu}`, `libzan_invar_gpu.dylib.dSYM ${U.other}`,
    ]);
    refused(app, symbols("sym-one-missing", [["ZanLauncher", U.launcher], ["libzan_remote.dylib", U.remote]]), [`libzan_invar_gpu.dylib: no dSYM with its UUID ${U.gpu}`]);
    // Same UUID, no line table: what dsymutil makes from a binary that was stripped before it ran.
    const hollow = symbols("sym-no-lines", [["ZanLauncher", U.launcher, 0], ["libzan_invar_gpu.dylib", U.gpu], ["libzan_remote.dylib", U.remote]]);
    assert.deepEqual([...readDsymUuids(hollow).withoutLines], [[U.launcher, "ZanLauncher.dSYM"]]);
    refused(app, hollow, [`Contents/MacOS/ZanLauncher: ZanLauncher.dSYM has its UUID ${U.launcher} but an empty line table (__DWARF,__debug_line)`]);
    refused(app, symbols("sym-empty", []), ["ZanLauncher: no dSYM", "libzan_remote.dylib: no dSYM", "dSYMs present: none"]);
    refused(app, path.join(tmp, "sym-absent"), ["dSYMs present: none"]);
    fs.mkdirSync(path.join(tmp, "sym-plist-only", "ZanLauncher.dSYM", "Contents"), { recursive: true });
    refused(app, path.join(tmp, "sym-plist-only"), [`ZanLauncher: no dSYM with its UUID ${U.launcher}`]);
    // The binary was rebuilt after its dSYM was made.
    refused(build("app-rebuilt", { launcher: U.other }), good, [`Contents/MacOS/ZanLauncher: no dSYM with its UUID ${U.other}`]);
    // A binary nobody listed is held to the rule, wherever it sits; the host's symbols do not excuse it.
    refused(build("app-new-binary", { extra: [["Contents/MacOS/zan-new-tool", macho(U.other)]] }), good, [`Contents/MacOS/zan-new-tool: no dSYM with its UUID ${U.other}`]);
    // The list names exact places: a longer name, the same path deeper in the app, or other letter case is not on it.
    for (const stray of ["Contents/MacOS/zan-updater-helper", "Contents/Resources/Contents/MacOS/Chromium",
      "Contents/MacOS/Chromium Helper", "Contents/Frameworks/Chromium Framework.framework.bak/x"]) {
      refused(build(`app-stray-${stray.replace(/[^a-z]/gi, "")}`, { extra: [[stray, macho(U.other)]] }), good, [`${stray}: no dSYM with its UUID ${U.other}`]);
    }
    // Other letter case likewise (asked of the list itself: the disk these tests run on may fold case).
    const listed = (rel) => MAC_SYMBOLS_NOT_FROM_PACKAGING.some(([re]) => re.test(rel));
    for (const rel of ["Contents/MacOS/zan-updater", "Contents/MacOS/zan-setup-ui", "Contents/MacOS/Chromium", `${fw}/Chromium Framework`]) assert.equal(listed(rel), true, rel);
    for (const rel of ["Contents/MacOS/Zan-Updater", "contents/macos/zan-setup-ui", "Contents/MacOS/chromium", "Contents/Frameworks/chromium framework.framework/x",
      "Contents/MacOS/ZanLauncher", "Contents/Frameworks/libzan_remote.dylib"]) assert.equal(listed(rel), false, rel);
    refused(build("app-no-uuid", { extra: [["Contents/Resources/helper", macho(U.other, { withUuid: false })]] }), good, ["Contents/Resources/helper: no arm64 LC_UUID"]);
    // Nothing of Zan's own to check is a broken app, not a pass.
    const hostOnly = path.join(tmp, "host-only", "Zan.app");
    put(hostOnly, "Contents/MacOS/Chromium", macho(U.host));
    assert.throws(() => assertMacSymbolsMatchApp({ appPath: hostOnly, dsymDir: good }), /No binary of Zan's own found/);

    // package-mac.mjs runs it on the signed app whenever it was given a symbol directory.
    const src = fs.readFileSync(path.join(scriptDir, "package-mac.mjs"), "utf8");
    const call = src.indexOf("  if (dsymDir && !legacyPin) {\n    const { matched, exempt } = assertMacSymbolsMatchApp({ appPath, dsymDir });");
    const signed = src.indexOf('  run("codesign", ["--verify", "--deep", "--strict", appPath]);');
    assert.ok(signed >= 0 && call > signed, "the symbol check must run on the signed app");
    assert.ok(src.includes("    for (const e of exempt) console.log(`Symbols: not from packaging: ${e.file} (${e.reason})`);"), "the log names every binary left out, not a count");
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("macOS two-step compile produces matching-UUID non-empty DWARF line-table dSYMs with zero stray .dSYM next to binaries", () => {
  if (process.platform !== "darwin") return;
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-dsym-verify-"));
  try {
    const parseUuid = (targetPath) => {
      const out = execFileSync("dwarfdump", ["--uuid", targetPath], { encoding: "utf8" });
      const m = out.match(/UUID:\s+([0-9A-F-]+)\s+\(arm64\)/i);
      assert.ok(m, `Expected arm64 UUID from dwarfdump for ${targetPath}, got:\n${out}`);
      return m[1].toUpperCase();
    };

    // 1. ZanLauncher via compileMacLauncher
    const launcherDir = path.join(tmp, "launcher-bin");
    const launcherDsymDir = path.join(tmp, "launcher-dsyms");
    fs.mkdirSync(launcherDir, { recursive: true });
    const launcherOut = path.join(launcherDir, "ZanLauncher");
    compileMacLauncher({
      launcherSrc: path.join(scriptDir, "zan-launcher-mac.c"),
      launcherOut,
      dsymDir: launcherDsymDir,
    });
    assert.deepEqual(fs.readdirSync(launcherDir), ["ZanLauncher"], "must not leave stray .dSYM next to ZanLauncher");
    const launcherDsym = path.join(launcherDsymDir, "ZanLauncher.dSYM");
    assert.equal(fs.existsSync(launcherDsym), true);
    assert.equal(parseUuid(launcherOut), parseUuid(launcherDsym), "ZanLauncher UUID must match ZanLauncher.dSYM");
    const launcherLines = execFileSync("dwarfdump", ["--debug-line", launcherDsym], {
      encoding: "utf8",
      maxBuffer: 16 * 1024 * 1024,
    });
    assert.ok(launcherLines.includes("zan-launcher-mac.c"), "ZanLauncher.dSYM must contain non-empty DWARF line table for zan-launcher-mac.c");

    // 2. libzan_invar_gpu.dylib via ui/scripts/build-mac-gpu.sh (when invar host headers are checked out)
    if (fs.existsSync(path.join(rootDir, "ui/deps/invar/packages/host/remote/iv_metal.m"))) {
      const gpuDir = path.join(tmp, "gpu-bin");
      const gpuDsymDir = path.join(tmp, "gpu-dsyms");
      const gpuOut = path.join(gpuDir, "libzan_invar_gpu.dylib");
      execFileSync("bash", [path.join(rootDir, "ui/scripts/build-mac-gpu.sh"), gpuOut], {
        cwd: rootDir,
        env: { ...process.env, ZAN_DSYM_OUT_DIR: gpuDsymDir },
        stdio: "pipe",
      });
      assert.deepEqual(fs.readdirSync(gpuDir), ["libzan_invar_gpu.dylib"], "must not leave stray .dSYM next to libzan_invar_gpu.dylib");
      const gpuDsym = path.join(gpuDsymDir, "libzan_invar_gpu.dylib.dSYM");
      assert.equal(fs.existsSync(gpuDsym), true);
      assert.equal(parseUuid(gpuOut), parseUuid(gpuDsym), "libzan_invar_gpu.dylib UUID must match its .dSYM");
      const gpuLines = execFileSync("dwarfdump", ["--debug-line", gpuDsym], {
        encoding: "utf8",
        maxBuffer: 16 * 1024 * 1024,
      });
      assert.ok(gpuLines.includes("zan_gpu.c"), "libzan_invar_gpu.dylib.dSYM must contain line table for zan_gpu.c");
      assert.ok(gpuLines.includes("iv_metal.m"), "libzan_invar_gpu.dylib.dSYM must contain line table for iv_metal.m");
    }
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("macOS build-mac-remote.sh produces reproducible dylibs with matching-UUID dSYMs and __PIONPROV", (t) => {
  if (process.platform !== "darwin") {
    t.skip("macOS-only test");
    return;
  }
  if (!fs.existsSync(path.join(rootDir, "ui/deps/invar/packages/host_remote/native")) ||
      !fs.existsSync(path.join(rootDir, "ui/deps/icon_pack/pion.toml"))) {
    t.skip("ui/deps/invar/packages/host_remote/native or ui/deps/icon_pack not checked out");
    return;
  }
  const pionc = process.env.PIONC || "pionc";
  const hasPionc = spawnSync("sh", ["-c", 'command -v "$1" >/dev/null 2>&1', "_", pionc], {
    stdio: "ignore",
  }).status === 0;
  if (!hasPionc) {
    t.skip(`pionc not available (${pionc})`);
    return;
  }

  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-remote-repro-"));
  try {
    const parseUuid = (targetPath) => {
      const out = execFileSync("dwarfdump", ["--uuid", targetPath], { encoding: "utf8" });
      const m = out.match(/UUID:\s+([0-9A-F-]+)\s+\(arm64\)/i);
      assert.ok(m, `Expected arm64 UUID from dwarfdump for ${targetPath}, got:\n${out}`);
      return m[1].toUpperCase();
    };
    const sha256File = (filePath) => crypto.createHash("sha256").update(fs.readFileSync(filePath)).digest("hex");

    const runs = [];
    for (const label of ["run1", "run2"]) {
      const binDir = path.join(tmp, `${label}-bin`);
      const dsymDir = path.join(tmp, `${label}-dsym`);
      const dylibPath = path.join(binDir, "libzan_remote.dylib");
      execFileSync("bash", [path.join(rootDir, "ui/scripts/build-mac-remote.sh"), dylibPath], {
        cwd: rootDir,
        env: { ...process.env, PIONC: pionc, ZAN_DSYM_OUT_DIR: dsymDir },
        stdio: "pipe",
      });
      assert.deepEqual(fs.readdirSync(binDir), ["libzan_remote.dylib"], `${label}: must not leave stray .dSYM next to libzan_remote.dylib`);
      const dsymPath = path.join(dsymDir, "libzan_remote.dylib.dSYM");
      assert.equal(fs.existsSync(dsymPath), true, `${label}: expected ${dsymPath}`);
      const dylibUuid = parseUuid(dylibPath);
      const dsymUuid = parseUuid(dsymPath);
      assert.equal(dylibUuid, dsymUuid, `${label}: libzan_remote.dylib UUID must match its .dSYM`);
      const debugLine = execFileSync("dwarfdump", ["--debug-line", dsymPath], {
        encoding: "utf8",
        maxBuffer: 16 * 1024 * 1024,
      });
      assert.ok(debugLine.includes("zan_remote.m"), `${label}: libzan_remote.dylib.dSYM must contain line table for zan_remote.m`);
      const loadCmds = execFileSync("otool", ["-l", dylibPath], {
        encoding: "utf8",
        maxBuffer: 16 * 1024 * 1024,
      });
      assert.ok(loadCmds.includes("__PIONPROV"), `${label}: libzan_remote.dylib must retain __PIONPROV segment`);
      runs.push({ uuid: dylibUuid, sha256: sha256File(dylibPath) });
    }

    assert.equal(runs[0].uuid, runs[1].uuid, "consecutive libzan_remote.dylib builds must produce identical LC_UUID");
    assert.equal(runs[0].sha256, runs[1].sha256, "consecutive libzan_remote.dylib builds must be byte-for-byte identical (SHA-256)");
    assert.equal(fs.existsSync(path.join(rootDir, "ui/packages/.remote")), false, "ui/packages/.remote must be cleaned up");
    assert.equal(fs.statSync(path.join(rootDir, "ui/packages/.remote.lock")).isFile(), true, "ui/packages/.remote.lock must remain a stable flock file");
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("build-mac-remote.sh kernel flock serializes concurrent callers, preserves live locks on timeout, and stays held across parent SIGKILL while child lives", { skip: process.platform === "win32" }, async () => {
  const scriptPath = path.join(rootDir, "ui/scripts/build-mac-remote.sh");
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-remote-lock-test-"));
  const lockFile = path.join(tmp, "ui/packages/.remote.lock");
  const pkgDir = path.join(tmp, "ui/packages/.remote");

  const waitForStdoutToken = (child, childExit, token) => new Promise((resolve, reject) => {
    let out = "";
    let err = "";
    const onData = (d) => {
      out += d;
      if (out.includes(token)) {
        cleanup();
        resolve(out);
      }
    };
    const onErr = (d) => { err += d; };
    const cleanup = () => {
      child.stdout.off("data", onData);
      child.stderr.off("data", onErr);
    };
    child.stdout.on("data", onData);
    child.stderr.on("data", onErr);
    childExit.then(([code, signal]) => {
      cleanup();
      reject(new Error(`child exited before ${token} (code=${code}, signal=${signal}): ${err}`));
    }, (e) => {
      cleanup();
      reject(e);
    });
  });

  try {
    // 1. Deterministic barrier: worker B must block while worker A holds the kernel flock, then enter only after A exits
    const traceFile = path.join(tmp, "trace.log");
    const workerA = spawn(
      "bash",
      [
        "-c",
        'set -euo pipefail; source "$1"; run_with_remote_lock "$2" bash -c \'set -euo pipefail; trap "rm -rf \\"$1\\"" EXIT; mkdir -p "$1"; printf "enter A\\n" >>"$2"; echo A_LOCKED; cat >/dev/null; printf "exit A\\n" >>"$2"\' _ "$3" "$4"',
        "_",
        scriptPath,
        lockFile,
        pkgDir,
        traceFile,
      ],
      { stdio: ["pipe", "pipe", "pipe"] },
    );
    const workerAExit = once(workerA, "exit");
    let workerB;
    let workerBExit;
    try {
      await waitForStdoutToken(workerA, workerAExit, "A_LOCKED");

      workerB = spawn(
        "bash",
        [
          "-c",
          'set -euo pipefail; source "$1"; run_with_remote_lock "$2" bash -c \'set -euo pipefail; trap "rm -rf \\"$1\\"" EXIT; mkdir -p "$1"; printf "enter B\\n" >>"$2"; printf "exit B\\n" >>"$2"\' _ "$3" "$4"',
          "_",
          scriptPath,
          lockFile,
          pkgDir,
          traceFile,
        ],
        {
          stdio: ["ignore", "pipe", "pipe"],
          env: { ...process.env, ZAN_REMOTE_LOCK_TIMEOUT_SECS: "10", ZAN_REMOTE_LOCK_POLL_SECS: "0.02" },
        },
      );
      workerBExit = once(workerB, "exit");

      // While A holds the lock, B must remain blocked and not write to traceFile.
      await new Promise((r) => setTimeout(r, 150));
      assert.deepEqual(fs.readFileSync(traceFile, "utf8").trim().split("\n"), ["enter A"]);

      workerA.stdin.end();
      const [codeA] = await workerAExit;
      const [codeB] = await workerBExit;
      assert.equal(codeA, 0);
      assert.equal(codeB, 0);
    } finally {
      if (workerA.exitCode === null && workerA.signalCode === null) {
        workerA.stdin.end();
        await workerAExit;
      }
      if (workerB && workerB.exitCode === null && workerB.signalCode === null) {
        await workerBExit;
      }
    }
    assert.deepEqual(fs.readFileSync(traceFile, "utf8").trim().split("\n"), ["enter A", "exit A", "enter B", "exit B"]);
    assert.equal(fs.existsSync(pkgDir), false, "pkg dir must be removed after concurrent callers finish");
    assert.equal(fs.statSync(lockFile).isFile(), true, "lock file must stay on disk as a stable flock inode");

    // 2. Timeout against a live holder exits non-zero without touching the holder's pkg dir
    const holder = spawn(
      "bash",
      [
        "-c",
        'set -euo pipefail; source "$1"; run_with_remote_lock "$2" bash -c \'set -euo pipefail; trap "rm -rf \\"$1\\"" EXIT; mkdir -p "$1"; printf "keep" >"$1/keep.txt"; echo READY; cat >/dev/null\' _ "$3"',
        "_",
        scriptPath,
        lockFile,
        pkgDir,
      ],
      { stdio: ["pipe", "pipe", "pipe"] },
    );
    const holderExit = once(holder, "exit");
    try {
      await waitForStdoutToken(holder, holderExit, "READY");

      const waiterRes = spawnSync(
        "bash",
        [
          "-c",
          'set -euo pipefail; source "$1"; run_with_remote_lock "$2" bash -c \'rm -rf "$1"\' _ "$3"',
          "_",
          scriptPath,
          lockFile,
          pkgDir,
        ],
        { encoding: "utf8", env: { ...process.env, ZAN_REMOTE_LOCK_TIMEOUT_SECS: "0.4", ZAN_REMOTE_LOCK_POLL_SECS: "0.02" } },
      );
      assert.notEqual(waiterRes.status, 0, "waiter must fail on lock timeout");
      assert.match(waiterRes.stderr, /timed out/i);
      assert.equal(fs.readFileSync(path.join(pkgDir, "keep.txt"), "utf8"), "keep", "holder pkg dir must remain intact");
    } finally {
      if (holder.exitCode === null && holder.signalCode === null) {
        holder.stdin.end();
      }
      await holderExit;
    }
    assert.equal(fs.existsSync(pkgDir), false, "holder must clean up pkg dir on exit");

    // 3. Parent SIGKILL while child lives: kernel flock stays held and protects .remote until child exits
    const stopFlag = path.join(tmp, "stop-child");
    const childScript = path.join(tmp, "orphan-child.sh");
    const parentScript = path.join(tmp, "locked-parent.sh");
    fs.writeFileSync(
      childScript,
      '#!/usr/bin/env bash\nset -euo pipefail\nwhile [ ! -f "$1" ]; do sleep 0.05; done\n',
      { mode: 0o755 },
    );
    fs.writeFileSync(
      parentScript,
      '#!/usr/bin/env bash\nset -euo pipefail\nmkdir -p "$1"\nprintf "alive" >"$1/from-parent.txt"\n"$2" "$3" </dev/null >/dev/null 2>&1 &\nchild_pid=$!\nprintf "CHILD_PID=%s\\n" "$child_pid"\nwait "$child_pid"\n',
      { mode: 0o755 },
    );
    const parent = spawn(
      "bash",
      [
        "-c",
        'set -euo pipefail; source "$1"; run_with_remote_lock "$2" "$3" "$4" "$5" "$6"',
        "_",
        scriptPath,
        lockFile,
        parentScript,
        pkgDir,
        childScript,
        stopFlag,
      ],
      { stdio: ["ignore", "pipe", "pipe"] },
    );
    const parentExit = once(parent, "exit");
    let childPid = 0;
    try {
      const out = await waitForStdoutToken(parent, parentExit, "CHILD_PID=");
      const m = out.match(/CHILD_PID=(\d+)/);
      assert.ok(m, `expected CHILD_PID in stdout, got: ${out}`);
      childPid = Number(m[1]);
      assert.ok(parent.pid > 0 && childPid > 0, "parent and child PIDs must be positive");

      // Kill ONLY the lock-holding parent bash process; the child inherited the flock FD.
      process.kill(parent.pid, "SIGKILL");
      const [, parentSignal] = await parentExit;
      assert.equal(parentSignal, "SIGKILL");

      // While the child is still alive, a new caller must still be blocked and must not touch .remote.
      const blockedRes = spawnSync(
        "bash",
        [
          "-c",
          'set -euo pipefail; source "$1"; run_with_remote_lock "$2" bash -c \'rm -rf "$1"\' _ "$3"',
          "_",
          scriptPath,
          lockFile,
          pkgDir,
        ],
        { encoding: "utf8", env: { ...process.env, ZAN_REMOTE_LOCK_TIMEOUT_SECS: "0.4", ZAN_REMOTE_LOCK_POLL_SECS: "0.02" } },
      );
      assert.notEqual(blockedRes.status, 0, "new caller must remain blocked while child still holds inherited flock FD");
      assert.match(blockedRes.stderr, /timed out/i);
      assert.equal(fs.readFileSync(path.join(pkgDir, "from-parent.txt"), "utf8"), "alive", "blocked caller must not delete .remote");

      // Let the child exit cleanly; kernel must automatically release flock so next caller acquires immediately.
      fs.writeFileSync(stopFlag, "stop");
      const acquiredRes = spawnSync(
        "bash",
        [
          "-c",
          'set -euo pipefail; source "$1"; run_with_remote_lock "$2" bash -c \'rm -rf "$1"\' _ "$3"',
          "_",
          scriptPath,
          lockFile,
          pkgDir,
        ],
        { encoding: "utf8", env: { ...process.env, ZAN_REMOTE_LOCK_TIMEOUT_SECS: "5", ZAN_REMOTE_LOCK_POLL_SECS: "0.02" } },
      );
      assert.equal(acquiredRes.status, 0, `expected lock acquisition after child exit: ${acquiredRes.stderr}`);
      assert.equal(fs.existsSync(pkgDir), false, "new caller must clean up stale .remote after acquiring lock");
    } finally {
      fs.writeFileSync(stopFlag, "stop");
      if (parent.exitCode === null && parent.signalCode === null && parent.pid > 0) {
        process.kill(parent.pid, "SIGKILL");
        await parentExit;
      }
      if (childPid > 0) {
        const deadline = Date.now() + 2000;
        while (Date.now() < deadline) {
          try {
            process.kill(childPid, 0);
            await new Promise((r) => setTimeout(r, 30));
          } catch {
            break;
          }
        }
      }
    }
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("e2e-real-engine.mjs buildChromiumSpawnEnv enforces ZAN_DISABLE_CRASH_UPLOAD=1 without touching CHROME_HEADLESS and allows explicit override", () => {
  const defEnv = buildChromiumSpawnEnv("run-1", "/tmp/zan-prof", { baseEnv: { PATH: "/usr/bin" } });
  assert.equal(defEnv.ZAN_DISABLE_CRASH_UPLOAD, "1");
  assert.equal("CHROME_HEADLESS" in defEnv, false, "must not inject CHROME_HEADLESS");
  assert.equal(defEnv.BREAKPAD_DUMP_LOCATION, path.join("/tmp/zan-prof", "Crashpad"));
  assert.equal(defEnv.ZAN_E2E_RUN_ID, "run-1");

  const unsetEnv = buildChromiumSpawnEnv("run-2", "/tmp/zan-prof", {
    baseEnv: { ZAN_DISABLE_CRASH_UPLOAD: "1" },
    disableCrashUpload: false,
  });
  assert.equal("ZAN_DISABLE_CRASH_UPLOAD" in unsetEnv, false);

  const nullEnv = buildChromiumSpawnEnv("run-3", "/tmp/zan-prof", {
    baseEnv: { ZAN_DISABLE_CRASH_UPLOAD: "1" },
    disableCrashUpload: null,
  });
  assert.equal("ZAN_DISABLE_CRASH_UPLOAD" in nullEnv, false);
});

test("ADR-011: publish-r2-release skips win32-x64 .zdelta for legacy bases without winInstallLayout while keeping darwin-arm64 and v1 bases", () => {
  const legacyBase0514 = { version: "0.5.14", platforms: { "darwin-arm64": {}, "win32-x64": {} } };
  const v2Base = { version: "0.5.14", winInstallLayout: "machine-versioned-v2" };
  const fixedBase0515 = { version: "0.5.15", winInstallLayout: WIN_INSTALL_LAYOUT };

  assert.equal(shouldGenerateDeltaForBase(legacyBase0514, "win32-x64"), false);
  assert.equal(shouldGenerateDeltaForBase(legacyBase0514, "darwin-arm64"), true);
  assert.equal(shouldGenerateDeltaForBase(v2Base, "win32-x64"), false);
  assert.equal(shouldGenerateDeltaForBase(v2Base, "darwin-arm64"), true);
  assert.equal(shouldGenerateDeltaForBase(fixedBase0515, "win32-x64"), true);
  assert.equal(shouldGenerateDeltaForBase(fixedBase0515, "darwin-arm64"), true);

  const pubSrc = fs.readFileSync(path.join(scriptDir, "publish-r2-release.mjs"), "utf8");
  assert.ok(pubSrc.includes("winInstallLayout: WIN_INSTALL_LAYOUT"), "publish-r2-release.mjs must emit winInstallLayout");
  assert.ok(pubSrc.includes("shouldGenerateDeltaForBase(baseM, platKey)"), "publish-r2-release.mjs must gate delta bases");
});

test("packWinSfx runs both setup-pack and --verify asynchronously without blocking the event loop", { skip: process.platform === "win32" }, async () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-sfx-async-test-"));
  const seen = [];
  const server = http.createServer((req, res) => {
    seen.push(req.url);
    res.writeHead(200, { "Content-Type": "text/plain" });
    res.end("ok");
  });
  try {
    server.listen(0, "127.0.0.1");
    await once(server, "listening");
    const { port } = server.address();
    const srcDir = path.join(tmp, "payload");
    fs.mkdirSync(srcDir, { recursive: true });
    fs.writeFileSync(path.join(srcDir, "app.txt"), "payload");
    const fakeStub = path.join(tmp, "zan-setup.exe");
    fs.writeFileSync(fakeStub, "stub");
    const fakePacker = path.join(tmp, "fake-packer.mjs");
    // Each phase performs an HTTP handshake with this test's in-process server; if either setup-pack
    // or --verify blocked the parent Node event loop synchronously, the handshake would time out and fail.
    fs.writeFileSync(
      fakePacker,
      `#!${process.execPath}
import fs from "node:fs";
const args = process.argv.slice(2);
const isVerify = args.includes("--verify");
const phase = isVerify ? "/verify" : "/pack";
const res = await fetch(\`http://127.0.0.1:${port}\${phase}\`, { signal: AbortSignal.timeout(1500) });
if (!res.ok) process.exit(3);
if (isVerify) {
  const out = args[args.indexOf("--verify") + 1];
  if (!fs.existsSync(out)) process.exit(2);
  process.exit(0);
}
const out = args[args.indexOf("--out") + 1];
fs.writeFileSync(out, "fake-installer");
`,
      { mode: 0o755 },
    );
    const outPath = path.join(tmp, "Zan-Setup-1.2.3-win32-x64.exe");
    await packWinSfx({ src: srcDir, version: "1.2.3", outPath, packerExe: fakePacker, stubExe: fakeStub });
    assert.deepEqual(seen, ["/pack", "/verify"], "parent event loop must serve handshakes during both setup-pack and --verify");
    assert.equal(fs.readFileSync(outPath, "utf8"), "fake-installer");
  } finally {
    server.close();
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("package-mac.mjs GPU dylib export check matches build-mac-gpu.sh and enforces exact export set", () => {
  const buildMacGpu = fs.readFileSync(path.join(rootDir, "ui/scripts/build-mac-gpu.sh"), "utf8");
  const scriptExports = [...buildMacGpu.matchAll(/-Wl,-exported_symbol,([^\s"'\\]+)/g)].map((m) => m[1]).sort();
  assert.ok(scriptExports.length > 0, "ui/scripts/build-mac-gpu.sh must declare -Wl,-exported_symbol flags");
  assert.deepEqual(scriptExports, [...EXPECTED_MAC_GPU_EXPORTS].sort());

  const pkgMac = fs.readFileSync(path.join(scriptDir, "package-mac.mjs"), "utf8");
  assert.ok(pkgMac.includes("assertMacGpuExports(gpuExports, gpuLibPath)"), "package-mac.mjs must validate GPU exports via assertMacGpuExports");

  assert.deepEqual(assertMacGpuExports("_zan_gpu_v1\n_zan_gpu_v2\n", "/tmp/libzan_invar_gpu.dylib"), [
    "_zan_gpu_v1",
    "_zan_gpu_v2",
  ]);
  assert.deepEqual(assertMacGpuExports("  _zan_gpu_v2\r\n\n_zan_gpu_v1  ", "/tmp/libzan_invar_gpu.dylib"), [
    "_zan_gpu_v1",
    "_zan_gpu_v2",
  ]);

  assert.throws(
    () => assertMacGpuExports("_zan_gpu_v1\n", "/tmp/libzan_invar_gpu.dylib"),
    /Invalid GPU library at \/tmp\/libzan_invar_gpu\.dylib:.*got \[_zan_gpu_v1\]/,
  );
  assert.throws(
    () => assertMacGpuExports("_zan_gpu_v2\n", "/tmp/libzan_invar_gpu.dylib"),
    /Invalid GPU library at \/tmp\/libzan_invar_gpu\.dylib:.*got \[_zan_gpu_v2\]/,
  );
  assert.throws(
    () => assertMacGpuExports("", "/tmp/libzan_invar_gpu.dylib"),
    /Invalid GPU library at \/tmp\/libzan_invar_gpu\.dylib:.*got \[\]/,
  );
  assert.throws(
    () => assertMacGpuExports("_zan_gpu_v1\n_zan_gpu_v2\n_zan_gpu_v3\n", "/tmp/libzan_invar_gpu.dylib"),
    /Invalid GPU library at \/tmp\/libzan_invar_gpu\.dylib:.*got \[_zan_gpu_v1, _zan_gpu_v2, _zan_gpu_v3\]/,
  );
});

test("entitlements-mac.plist and entitlements-mac-helper-utility.plist match SSOT via parseMacEntitlementsPlistXml", () => {
  assert.equal(MAC_HELPER_ENTITLEMENTS_PATH, path.join(scriptDir, "entitlements-mac.plist"));
  assert.equal(
    MAC_HELPER_UTILITY_ENTITLEMENTS_PATH,
    path.join(scriptDir, "entitlements-mac-helper-utility.plist"),
  );
  assert.equal(fs.existsSync(MAC_HELPER_ENTITLEMENTS_PATH), true);
  assert.equal(fs.existsSync(MAC_HELPER_UTILITY_ENTITLEMENTS_PATH), true);

  const jitRawXml = fs.readFileSync(MAC_HELPER_ENTITLEMENTS_PATH, "utf8");
  const utilityRawXml = fs.readFileSync(MAC_HELPER_UTILITY_ENTITLEMENTS_PATH, "utf8");

  assert.deepEqual(parseMacEntitlementsPlistXml(jitRawXml), {
    "com.apple.security.cs.allow-jit": true,
    "com.apple.security.cs.allow-unsigned-executable-memory": true,
    "com.apple.security.cs.disable-library-validation": true,
  });
  assert.deepEqual(parseMacEntitlementsPlistXml(utilityRawXml), {
    "com.apple.security.cs.disable-library-validation": true,
  });

  const parsedByPython = JSON.parse(
    execFileSync(
      "python3",
      ["-c", 'import json, plistlib, sys; print(json.dumps(plistlib.load(open(sys.argv[1], "rb"))))', MAC_HELPER_UTILITY_ENTITLEMENTS_PATH],
      { encoding: "utf8" },
    ),
  );
  assert.deepEqual(parsedByPython, { "com.apple.security.cs.disable-library-validation": true });
  assert.ok(!utilityRawXml.includes("com.apple.security.cs.allow-jit"));
  assert.ok(!utilityRawXml.includes("com.apple.security.cs.allow-unsigned-executable-memory"));
  assert.ok(!/com\.apple\.security\.(device|personal-information)\./.test(utilityRawXml));
});

test("parseMacEntitlementsPlistXml parses valid codesign XML and rejects malformed/duplicate/unsupported plists", () => {
  const wrapPlist = (dictInner) =>
    `<?xml version="1.0" encoding="UTF-8"?>\n<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "https://www.apple.com/DTDs/PropertyList-1.0.dtd">\n<plist version="1.0">\n${dictInner}\n</plist>\n`;

  assert.deepEqual(parseMacEntitlementsPlistXml(""), {});
  assert.deepEqual(parseMacEntitlementsPlistXml("   \n\t "), {});
  assert.deepEqual(parseMacEntitlementsPlistXml(wrapPlist("<dict/>")), {});
  assert.deepEqual(parseMacEntitlementsPlistXml(wrapPlist("<dict></dict>")), {});
  assert.deepEqual(
    parseMacEntitlementsPlistXml(
      wrapPlist(
        `<dict><key>a</key><true/><key>b</key><false/><key>c</key><string>x&amp;y</string><key>d</key><array><string>g1</string><string>g2</string></array></dict>`,
      ),
    ),
    { a: true, b: false, c: "x&y", d: ["g1", "g2"] },
  );

  // Reject bare <dict> without <plist>, top-level non-<dict>, truncated tags, orphan/duplicate keys, unsupported values.
  assert.throws(
    () => parseMacEntitlementsPlistXml("<dict><key>com.apple.security.cs.disable-library-validation</key><true/></dict>"),
    /Expected <plist>/,
  );
  assert.throws(() => parseMacEntitlementsPlistXml(wrapPlist("<array/>")), /Expected <dict>/);
  assert.throws(() => parseMacEntitlementsPlistXml('<plist version="1.0"><dict><key>a</key><true/>'), /Expected <key> or <\/dict>/);
  assert.throws(
    () => parseMacEntitlementsPlistXml(wrapPlist("<dict><key>a</key></dict>")),
    /Unsupported or malformed plist value/,
  );
  assert.throws(
    () => parseMacEntitlementsPlistXml(wrapPlist("<dict><key>a</key><key>b</key><true/></dict>")),
    /Unsupported or malformed plist value/,
  );
  assert.throws(
    () => parseMacEntitlementsPlistXml(wrapPlist("<dict><key>a</key><true/><key>a</key><false/></dict>")),
    /Duplicate plist <key>/,
  );
  assert.throws(
    () => parseMacEntitlementsPlistXml(wrapPlist("<dict><key>a</key><integer>1</integer></dict>")),
    /Unsupported or malformed plist value/,
  );
});

test("resolveMacHelperEntitlements maps M159 helper bundles with least privilege and fails closed", () => {
  for (const utilityApp of ["Chromium Helper.app", "Chromium Helper (Aperitif).app"]) {
    assert.equal(resolveMacHelperEntitlements(utilityApp), MAC_HELPER_UTILITY_ENTITLEMENTS_PATH);
  }
  for (const jitApp of [
    "Chromium Helper (Renderer).app",
    "Chromium Helper (GPU).app",
    "Chromium Helper (Aperitif Renderer).app",
    "Chromium Helper (Aperitif GPU).app",
  ]) {
    assert.equal(resolveMacHelperEntitlements(jitApp), MAC_HELPER_ENTITLEMENTS_PATH);
  }
  for (const unprivileged of [
    "Chromium Helper (Alerts).app",
    "Chromium Helper (Aperitif Alerts).app",
    "Chromium Helper (Plugin).app",
    "Chromium Helper (Unknown).app",
    "chrome_crashpad_handler",
    "app_mode_loader",
    "web_app_shortcut_copier",
    "",
    null,
    undefined,
  ]) {
    assert.equal(resolveMacHelperEntitlements(unprivileged), "");
  }
});

test("assertSignedMacHelperEntitlements enforces exact entitlement dictionaries for Utility, Renderer/GPU, Alerts, and standalone binaries", () => {
  const wrapPlist = (body) =>
    `<?xml version="1.0" encoding="UTF-8"?><!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "https://www.apple.com/DTDs/PropertyList-1.0.dtd"><plist version="1.0">${body}</plist>`;
  const jitXml = fs.readFileSync(MAC_HELPER_ENTITLEMENTS_PATH, "utf8");
  const utilityXml = fs.readFileSync(MAC_HELPER_UTILITY_ENTITLEMENTS_PATH, "utf8");

  for (const utilityApp of ["Chromium Helper.app", "Chromium Helper (Aperitif).app"]) {
    assert.doesNotThrow(() => assertSignedMacHelperEntitlements(utilityApp, utilityXml));
    assert.throws(
      () => assertSignedMacHelperEntitlements(utilityApp, ""),
      /missing required entitlement com\.apple\.security\.cs\.disable-library-validation/,
    );
    // Reject <false/> toggle on required key.
    assert.throws(
      () =>
        assertSignedMacHelperEntitlements(
          utilityApp,
          wrapPlist("<dict><key>com.apple.security.cs.disable-library-validation</key><false/></dict>"),
        ),
      /expected true, got false/,
    );
    // Reject extra unauthorized keys (JIT, camera, get-task-allow, even with <false/>).
    for (const extraKey of [
      "com.apple.security.cs.allow-jit",
      "com.apple.security.cs.allow-unsigned-executable-memory",
      "com.apple.security.device.camera",
      "com.apple.security.get-task-allow",
    ]) {
      assert.throws(
        () =>
          assertSignedMacHelperEntitlements(
            utilityApp,
            wrapPlist(
              `<dict><key>com.apple.security.cs.disable-library-validation</key><true/><key>${extraKey}</key><true/></dict>`,
            ),
          ),
        new RegExp(`unexpected entitlement ${extraKey.replace(/\./g, "\\.")}`),
      );
      assert.throws(
        () =>
          assertSignedMacHelperEntitlements(
            utilityApp,
            wrapPlist(
              `<dict><key>com.apple.security.cs.disable-library-validation</key><true/><key>${extraKey}</key><false/></dict>`,
            ),
          ),
        new RegExp(`unexpected entitlement ${extraKey.replace(/\./g, "\\.")}`),
      );
    }
  }

  for (const jitApp of [
    "Chromium Helper (Renderer).app",
    "Chromium Helper (GPU).app",
    "Chromium Helper (Aperitif Renderer).app",
    "Chromium Helper (Aperitif GPU).app",
  ]) {
    assert.doesNotThrow(() => assertSignedMacHelperEntitlements(jitApp, jitXml));
    assert.throws(
      () => assertSignedMacHelperEntitlements(jitApp, utilityXml),
      /missing required entitlement com\.apple\.security\.cs\.allow-jit/,
    );
    // Missing allow-unsigned-executable-memory must fail.
    assert.throws(
      () =>
        assertSignedMacHelperEntitlements(
          jitApp,
          wrapPlist(
            "<dict><key>com.apple.security.cs.allow-jit</key><true/><key>com.apple.security.cs.disable-library-validation</key><true/></dict>",
          ),
        ),
      /missing required entitlement com\.apple\.security\.cs\.allow-unsigned-executable-memory/,
    );
    // <false/> on allow-jit must fail.
    assert.throws(
      () =>
        assertSignedMacHelperEntitlements(
          jitApp,
          wrapPlist(
            "<dict><key>com.apple.security.cs.allow-jit</key><false/><key>com.apple.security.cs.allow-unsigned-executable-memory</key><true/><key>com.apple.security.cs.disable-library-validation</key><true/></dict>",
          ),
        ),
      /expected true, got false/,
    );
    // Extra unauthorized key on Renderer/GPU must fail.
    assert.throws(
      () =>
        assertSignedMacHelperEntitlements(
          jitApp,
          wrapPlist(
            "<dict><key>com.apple.security.cs.allow-jit</key><true/><key>com.apple.security.cs.allow-unsigned-executable-memory</key><true/><key>com.apple.security.cs.disable-library-validation</key><true/><key>com.apple.security.device.camera</key><true/></dict>",
          ),
        ),
      /unexpected entitlement com\.apple\.security\.device\.camera/,
    );
  }

  for (const noEntApp of [
    "Chromium Helper (Alerts).app",
    "Chromium Helper (Aperitif Alerts).app",
    "Chromium Helper (Unknown).app",
  ]) {
    assert.doesNotThrow(() => assertSignedMacHelperEntitlements(noEntApp, ""));
    assert.doesNotThrow(() => assertSignedMacHelperEntitlements(noEntApp, "   \n"));
    assert.doesNotThrow(() => assertSignedMacHelperEntitlements(noEntApp, wrapPlist("<dict/>")));
    assert.throws(() => assertSignedMacHelperEntitlements(noEntApp, utilityXml), /unexpected entitlement/);
    assert.throws(
      () => assertSignedMacHelperEntitlements(noEntApp, wrapPlist("<dict><key>com.apple.security.get-task-allow</key><false/></dict>")),
      /unexpected entitlement com\.apple\.security\.get-task-allow/,
    );
  }

  for (const bin of ["app_mode_loader", "chrome_crashpad_handler", "web_app_shortcut_copier"]) {
    assert.doesNotThrow(() => assertSignedMacHelperEntitlements(bin, "", { isStandaloneBinary: true }));
    assert.doesNotThrow(() => assertSignedMacHelperEntitlements(bin, wrapPlist("<dict/>"), { isStandaloneBinary: true }));
    assert.doesNotThrow(() => assertSignedMacHelperEntitlements(bin, ""));
    assert.throws(
      () => assertSignedMacHelperEntitlements(bin, utilityXml, { isStandaloneBinary: true }),
      /unexpected entitlement com\.apple\.security\.cs\.disable-library-validation/,
    );
    assert.throws(
      () =>
        assertSignedMacHelperEntitlements(
          bin,
          wrapPlist("<dict><key>com.apple.security.cs.allow-jit</key><false/></dict>"),
          { isStandaloneBinary: true },
        ),
      /unexpected entitlement com\.apple\.security\.cs\.allow-jit/,
    );
  }

  assert.throws(() => assertSignedMacHelperEntitlements("", ""), /Expected macOS helper name/);
});

test("verifySignedMacHelpersDir validates exact 11-entry M159 Helpers/ set and fails closed on missing, rogue, symlink, non-exec, or role violations", () => {
  const wrapPlist = (body) =>
    `<?xml version="1.0" encoding="UTF-8"?><!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "https://www.apple.com/DTDs/PropertyList-1.0.dtd"><plist version="1.0">${body}</plist>`;
  const jitXml = fs.readFileSync(MAC_HELPER_ENTITLEMENTS_PATH, "utf8");
  const utilityXml = fs.readFileSync(MAC_HELPER_UTILITY_ENTITLEMENTS_PATH, "utf8");
  const emptyDictXml = wrapPlist("<dict/>");

  assert.equal(EXPECTED_MAC_HELPER_ENTRIES.length, 11);
  assert.deepEqual([...EXPECTED_MAC_HELPER_ENTRIES].sort(), [
    "Chromium Helper (Alerts).app",
    "Chromium Helper (Aperitif Alerts).app",
    "Chromium Helper (Aperitif GPU).app",
    "Chromium Helper (Aperitif Renderer).app",
    "Chromium Helper (Aperitif).app",
    "Chromium Helper (GPU).app",
    "Chromium Helper (Renderer).app",
    "Chromium Helper.app",
    "app_mode_loader",
    "chrome_crashpad_handler",
    "web_app_shortcut_copier",
  ].sort());

  // 1. Fail-closed on empty or nonexistent helpersDir.
  assert.throws(
    () => verifySignedMacHelpersDir("", { appTeam: "D9AAN3VJK8", readTeam: () => "D9AAN3VJK8", readEntitlementsXml: () => "" }),
    /Missing signed macOS Helpers directory/,
  );
  assert.throws(
    () =>
      verifySignedMacHelpersDir("/nonexistent/path/Helpers", {
        appTeam: "D9AAN3VJK8",
        readTeam: () => "D9AAN3VJK8",
        readEntitlementsXml: () => "",
      }),
    /Missing signed macOS Helpers directory/,
  );

  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-helpers-verify-"));
  try {
    const helpersDir = path.join(tmp, "Helpers");
    fs.mkdirSync(helpersDir, { recursive: true });

    const utilityApps = ["Chromium Helper.app", "Chromium Helper (Aperitif).app"];
    const jitApps = [
      "Chromium Helper (Renderer).app",
      "Chromium Helper (GPU).app",
      "Chromium Helper (Aperitif Renderer).app",
      "Chromium Helper (Aperitif GPU).app",
    ];
    const alertsApps = ["Chromium Helper (Alerts).app", "Chromium Helper (Aperitif Alerts).app"];
    const standaloneBins = ["app_mode_loader", "chrome_crashpad_handler", "web_app_shortcut_copier"];

    for (const app of [...utilityApps, ...jitApps, ...alertsApps]) {
      fs.mkdirSync(path.join(helpersDir, app), { recursive: true });
    }
    for (const bin of standaloneBins) {
      const binPath = path.join(helpersDir, bin);
      fs.writeFileSync(binPath, "#!/bin/sh\n");
      fs.chmodSync(binPath, 0o755);
    }

    const xmlByName = new Map([
      ["Chromium Helper.app", utilityXml],
      ["Chromium Helper (Aperitif).app", utilityXml],
      ["Chromium Helper (Renderer).app", jitXml],
      ["Chromium Helper (GPU).app", jitXml],
      ["Chromium Helper (Aperitif Renderer).app", jitXml],
      ["Chromium Helper (Aperitif GPU).app", jitXml],
      ["Chromium Helper (Alerts).app", ""],
      ["Chromium Helper (Aperitif Alerts).app", emptyDictXml],
      ["app_mode_loader", ""],
      ["chrome_crashpad_handler", emptyDictXml],
      ["web_app_shortcut_copier", "   \n"],
    ]);

    const verify = (dir, extra = {}) =>
      verifySignedMacHelpersDir(dir, {
        appTeam: "D9AAN3VJK8",
        readTeam: () => "D9AAN3VJK8",
        readEntitlementsXml: (p) => xmlByName.get(path.basename(p)) ?? "",
        ...extra,
      });

    // Exact 11 entries pass.
    const summary = verify(helpersDir);
    assert.deepEqual(summary, {
      checkedUtilityHelpers: 2,
      checkedRendererGpuHelpers: 4,
      checkedOtherAppHelpers: 2,
      checkedStandaloneBinaries: 3,
    });

    // Standalone binary with unexpected entitlement must fail.
    assert.throws(
      () =>
        verify(helpersDir, {
          readEntitlementsXml: (p) =>
            path.basename(p) === "chrome_crashpad_handler" ? utilityXml : (xmlByName.get(path.basename(p)) ?? ""),
        }),
      /Signed chrome_crashpad_handler has unexpected entitlement/,
    );

    // Standalone binary with wrong Team ID must fail.
    assert.throws(
      () =>
        verify(helpersDir, {
          readTeam: (p) => (path.basename(p) === "app_mode_loader" ? "WRONGTEAM1" : "D9AAN3VJK8"),
        }),
      /Signing team mismatch:.*app_mode_loader/,
    );

    // Missing 1 of the 11 expected entries must fail.
    const missingDir = path.join(tmp, "MissingOne");
    fs.cpSync(helpersDir, missingDir, { recursive: true });
    fs.rmSync(path.join(missingDir, "web_app_shortcut_copier"));
    assert.throws(() => verify(missingDir), /Missing expected macOS helper\(s\).*web_app_shortcut_copier/);

    // Extra rogue .app must fail.
    const rogueAppDir = path.join(tmp, "RogueApp");
    fs.cpSync(helpersDir, rogueAppDir, { recursive: true });
    fs.mkdirSync(path.join(rogueAppDir, "Chromium Helper (Rogue).app"), { recursive: true });
    assert.throws(() => verify(rogueAppDir), /Unexpected helper \.app.*Chromium Helper \(Rogue\)\.app/);

    // Extra rogue standalone binary must fail.
    const rogueBinDir = path.join(tmp, "RogueBin");
    fs.cpSync(helpersDir, rogueBinDir, { recursive: true });
    const rogueBin = path.join(rogueBinDir, "rogue_helper");
    fs.writeFileSync(rogueBin, "#!/bin/sh\n");
    fs.chmodSync(rogueBin, 0o755);
    assert.throws(() => verify(rogueBinDir), /Unexpected standalone binary.*rogue_helper/);

    // Symlink in Helpers/ must fail (even when replacing an expected entry name).
    const symlinkDir = path.join(tmp, "SymlinkHelper");
    fs.cpSync(helpersDir, symlinkDir, { recursive: true });
    fs.rmSync(path.join(symlinkDir, "app_mode_loader"));
    fs.symlinkSync("/bin/sh", path.join(symlinkDir, "app_mode_loader"));
    assert.throws(() => verify(symlinkDir), /Unexpected symlink.*app_mode_loader/);

    // Non-executable regular file must fail (both extra file and chmod 0o644 on expected binary).
    const nonExecExtraDir = path.join(tmp, "NonExecExtra");
    fs.cpSync(helpersDir, nonExecExtraDir, { recursive: true });
    fs.writeFileSync(path.join(nonExecExtraDir, "README.txt"), "non-exec");
    assert.throws(() => verify(nonExecExtraDir), /Unexpected non-executable file.*README\.txt/);

    const nonExecExpectedDir = path.join(tmp, "NonExecExpected");
    fs.cpSync(helpersDir, nonExecExpectedDir, { recursive: true });
    fs.chmodSync(path.join(nonExecExpectedDir, "app_mode_loader"), 0o644);
    assert.throws(() => verify(nonExecExpectedDir), /Unexpected non-executable file.*app_mode_loader/);

    // Non-.app directory must fail.
    const nonAppSubdir = path.join(tmp, "NonAppSubdir");
    fs.cpSync(helpersDir, nonAppSubdir, { recursive: true });
    fs.mkdirSync(path.join(nonAppSubdir, "extra_dir"), { recursive: true });
    assert.throws(() => verify(nonAppSubdir), /Unexpected non-\.app directory.*extra_dir/);

    // Regular executable file masquerading as a .app bundle must fail.
    const fileAsAppDir = path.join(tmp, "FileAsApp");
    fs.cpSync(helpersDir, fileAsAppDir, { recursive: true });
    fs.rmSync(path.join(fileAsAppDir, "Chromium Helper.app"), { recursive: true, force: true });
    fs.writeFileSync(path.join(fileAsAppDir, "Chromium Helper.app"), "#!/bin/sh\n");
    fs.chmodSync(path.join(fileAsAppDir, "Chromium Helper.app"), 0o755);
    assert.throws(() => verify(fileAsAppDir), /Expected \.app helper to be a directory.*Chromium Helper\.app/);

    // Missing utility helper .app must fail (custom fixture with expectedEntries: null).
    const noUtilityDir = path.join(tmp, "NoUtilityHelpers");
    fs.mkdirSync(path.join(noUtilityDir, "Chromium Helper (Renderer).app"), { recursive: true });
    assert.throws(
      () =>
        verifySignedMacHelpersDir(noUtilityDir, {
          appTeam: "D9AAN3VJK8",
          readTeam: () => "D9AAN3VJK8",
          readEntitlementsXml: () => jitXml,
          expectedEntries: null,
        }),
      /Expected at least one utility helper \.app/,
    );

    // Missing Renderer/GPU helper .app must fail (custom fixture with expectedEntries: null).
    const noJitDir = path.join(tmp, "NoJitHelpers");
    fs.mkdirSync(path.join(noJitDir, "Chromium Helper.app"), { recursive: true });
    assert.throws(
      () =>
        verifySignedMacHelpersDir(noJitDir, {
          appTeam: "D9AAN3VJK8",
          readTeam: () => "D9AAN3VJK8",
          readEntitlementsXml: () => utilityXml,
          expectedEntries: null,
        }),
      /Expected at least one Renderer\/GPU helper \.app/,
    );
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("package-mac.mjs wires resolveMacHelperEntitlements and fail-closed verifySignedMacHelpersDir into buildApp", () => {
  const pkgMac = fs.readFileSync(path.join(scriptDir, "package-mac.mjs"), "utf8");
  const helpersStart = pkgMac.indexOf('const helpersDir = path.join(versionDir, "Helpers");');
  const xpcStart = pkgMac.indexOf('const xpcDir = path.join(versionDir, "XPCServices");');
  assert.ok(helpersStart > 0 && xpcStart > helpersStart, "missing Helpers signing block in package-mac.mjs");
  const helpersBlock = pkgMac.slice(helpersStart, xpcStart);
  assert.ok(
    helpersBlock.includes("codesignTarget(full, { entitlements: resolveMacHelperEntitlements(entry) });"),
    "Helpers signing loop must pass resolveMacHelperEntitlements(entry) to codesignTarget",
  );
  assert.ok(
    helpersBlock.includes("codesignTarget(full, { withJitEntitlements: false });"),
    "Standalone helper executables must remain without entitlements",
  );

  const devIdVerifyStart = pkgMac.indexOf("  if (isDeveloperId) {\n    const team = (file) =>");
  const devIdVerifyEnd = pkgMac.indexOf('  console.log("Verified Zan.app signature (--deep --strict).");');
  assert.ok(devIdVerifyStart > 0 && devIdVerifyEnd > devIdVerifyStart, "missing Developer ID verification block in package-mac.mjs");
  const verifyBlock = pkgMac.slice(devIdVerifyStart, devIdVerifyEnd);
  assert.ok(
    verifyBlock.includes("verifySignedMacHelpersDir(signedHelpersDir,"),
    "Developer ID verification must directly call verifySignedMacHelpersDir(signedHelpersDir, ...)",
  );
  assert.ok(
    !/if\s*\(\s*signedHelpersDir\b/.test(verifyBlock),
    "Developer ID verification must NOT wrap verifySignedMacHelpersDir in a fail-open if (signedHelpersDir ...) guard",
  );
});
