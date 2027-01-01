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
import { uploadSymbols } from "./upload-symbols.mjs";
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
import { packWinSfx } from "./package-win-sfx.mjs";
import { MAC_SYMBOLS_NOT_FROM_PACKAGING, assertMacSymbolsMatchApp, readDsymUuids } from "./mac-symbols.mjs";
import {
  assertReleaseArchive,
  assertReleaseVersionMetadata,
  buildZanVersionMetadata,
  validateCrashUploadUrl,
  validateGoogleApiKey,
  validateGoogleOAuthClientId,
  validateGoogleOAuthClientSecret,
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

test("Stage 3C-1 release packaging scripts and release.yml have zero shell/public or shell/package.json dependencies and enforce native GPU host contracts", () => {
  const pkgMac = fs.readFileSync(path.join(scriptDir, "package-mac.mjs"), "utf8");
  const pkgWin = fs.readFileSync(path.join(scriptDir, "package-win.mjs"), "utf8");
  const pubR2 = fs.readFileSync(path.join(scriptDir, "publish-r2-release.mjs"), "utf8");
  const releaseYml = fs.readFileSync(path.join(rootDir, ".github/workflows/release.yml"), "utf8");
  for (const [name, src] of [["package-mac.mjs", pkgMac], ["package-win.mjs", pkgWin], ["release.yml", releaseYml]]) {
    assert.ok(!src.includes("shell/package.json"), `${name} must not depend on shell/package.json`);
    assert.ok(!src.includes("shell/public"), `${name} must not depend on shell/public`);
  }
  assert.ok(pkgMac.includes('assertNativeGpuHost(hostAppSrc, "darwin", "ZAN_MAC_REMOTE_ONLY_V1")'));
  assert.ok(pkgMac.includes("Unexpected local Metal library") && !pkgMac.includes('--invar-lib"'));
  assert.ok(pkgWin.includes("zan_remote.dll") && pkgWin.includes("zan_invar_gpu.dll") && !pkgWin.includes("--invar-lib") && pkgWin.includes("assertNativeGpuHost") && !pkgWin.includes("--zan-shell-dir") && pkgWin.includes("package-win-sfx.mjs"));
  assert.ok(releaseYml.includes("zan_remote.dll") && releaseYml.includes("zan_invar_gpu.dll") && !releaseYml.includes("--invar-lib") && !releaseYml.includes("libzan_invar_shell.dylib") && !releaseYml.includes("zan-shell-public"));
  for (const retired of ["shell-pack", "--shell-dir", "zan-shell-"]) {
    assert.ok(!pubR2.includes(retired), `publish-r2-release.mjs must not publish retired ${retired}`);
  }
});

test("macOS packaging writes NSBluetoothAlwaysUsageDescription via atomic plutil -replace", (t) => {
  assert.ok(MAC_BLUETOOTH_USAGE_DESCRIPTION.trim());
  const source = fs.readFileSync(path.join(scriptDir, "package-mac.mjs"), "utf8");
  assert.match(source, /NSBluetoothAlwaysUsageDescription.*MAC_BLUETOOTH_USAGE_DESCRIPTION/);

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

  if (process.platform === "darwin") {
    const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-bluetooth-"));
    t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
    const tmpPlist = path.join(dir, "Info.plist");
    execFileSync("/usr/bin/plutil", ["-create", "xml1", tmpPlist]);
    for (const value of [MAC_BLUETOOTH_USAGE_DESCRIPTION, specialValue, MAC_BLUETOOTH_USAGE_DESCRIPTION]) {
      setMacInfoPlistString(tmpPlist, key, value);
      execFileSync("/usr/bin/plutil", ["-lint", tmpPlist]);
      const actual = execFileSync("/usr/bin/plutil", ["-extract", key, "raw", "-o", "-", tmpPlist], {
        encoding: "utf8",
      }).replace(/\n$/, "");
      assert.equal(actual, value);
    }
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
    "Import AFK Developer ID signing keychain", "Build and sign Zan.app", "Notarize Zan.app",
    "Staple Zan.app and build Zan.dmg", "Notarize Zan.dmg", "Staple and verify Zan.dmg", "Cleanup AFK signing keychain",
  ];
  assert.deepEqual(names.filter((n) => order.includes(n)), order);
  const step = (name) => {
    const at = job.indexOf(`      - name: ${name}\n`);
    assert.ok(at >= 0, `missing step ${name}`);
    const next = job.indexOf("\n      - ", at + 1);
    return job.slice(at, next < 0 ? undefined : next);
  };
  const cond = "github.event_name == 'workflow_dispatch' || startsWith(github.ref, 'refs/tags/')";
  assert.ok(job.includes(`timeout-minutes: \${{ (${cond}) && 45 || 25 }}`));
  for (const [name, file] of [["Notarize Zan.app", "ZAN_APP_NOTARIZE_ZIP"], ["Notarize Zan.dmg", "ZAN_DMG_PATH"]]) {
    const body = step(name);
    assert.ok(body.includes(`if: ${cond}\n`) && !/timeout-minutes|continue-on-error|shell:/.test(body), name);
    const run = body.slice(body.indexOf("run: >-") + 7).trim().split(/\s+/).join(" ");
    assert.equal(run, `xcrun notarytool submit "$${file}" --keychain-profile "$ZAN_MACOS_NOTARY_PROFILE" --keychain "$ZAN_MACOS_KEYCHAIN" --wait`);
  }
  for (const [name, stage] of [["Build and sign Zan.app", "build-app"], ["Staple Zan.app and build Zan.dmg", "build-dmg"], ["Staple and verify Zan.dmg", "finalize-dmg"]]) {
    const body = step(name);
    const args = body.replace(/\\\n/g, " ").split(/\s+/).join(" ");
    assert.ok(args.includes(`package-mac.mjs --stage ${stage} --stage-dir "\${ZAN_MAC_STAGE}"`) && args.includes("--require-signing") && args.includes("--require-notarization"), name);
    assert.match(body, /timeout-minutes: [1-9]\d*\n/, name);
    assert.ok(!/continue-on-error/.test(body), name);
  }
  assert.ok(!yml.includes("REQUIRE_AFK_SIGNING") && !yml.includes("use_afk_signing"));
  assert.ok(job.includes("ZAN_APP_NOTARIZE_ZIP: ${{ runner.temp }}/zan-mac-stage/Zan-notarize.zip"));
  assert.ok(job.includes("ZAN_DMG_PATH: dist/darwin-arm64/Zan-${{ needs.resolve-version.outputs.version }}-darwin-arm64.dmg"));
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
    const peDll = path.join(tmp, "zan_remote.dll");
    const peExe = path.join(tmp, "not_a_dll.exe");
    const machoArm64Dylib = path.join(tmp, "libzan_remote.dylib");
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
    const machoDylib = path.join(tmp, "libzan_remote.dylib");
    const peDll = path.join(tmp, "zan_remote.dll");
    const gpuDll = path.join(tmp, "zan_invar_gpu.dll");
    fs.writeFileSync(machoDylib, makeSyntheticMachOBuf());
    fs.writeFileSync(peDll, makeSyntheticPeBuf({ machine: 0x8664, characteristics: 0x2002 }));
    fs.writeFileSync(gpuDll, makeSyntheticPeBuf({ machine: 0x8664, characteristics: 0x2002 }));

    const badArch = spawnSync(
      process.execPath,
      [path.join(scriptDir, "package-win.mjs"), "--skip-build", "--remote-lib", machoDylib, "--invar-gpu-lib", gpuDll, "--skip-installer"],
      { encoding: "utf8" },
    );
    assert.notEqual(badArch.status, 0);
    assert.match(`${badArch.stdout}\n${badArch.stderr}`, /not a Windows PE binary/);

    const missingSfxUi = spawnSync(
      process.execPath,
      [
        path.join(scriptDir, "package-win.mjs"),
        "--skip-build",
        "--remote-lib",
        peDll,
        "--invar-gpu-lib",
        gpuDll,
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

  // 2. Run installMacAppIcon against a synthetic Zan.app containing upstream CFBundleIconName=AppIcon.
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

function initSyntheticBudgetRepo(prefix, extraCopies = []) {
  const repo = fs.mkdtempSync(path.join(os.tmpdir(), prefix));
  const git = (...args) => execFileSync("git", ["-c", "user.name=Test", "-c", "user.email=test@example.com", ...args], { cwd: repo, encoding: "utf8" }).trim();
  fs.mkdirSync(path.join(repo, "ui/scripts"), { recursive: true });
  fs.mkdirSync(path.join(repo, "engine/scripts"), { recursive: true });
  for (const rel of [
    "ui/scripts/check-pr-budget.sh", "ui/scripts/check_drm_boundary.py", "ui/scripts/check_win_sdk_headers.py",
    "ui/scripts/check_retired_name.py", "ui/scripts/check_contrast_workarounds.py", "ui/scripts/check_macos_platform.py",
    "ui/scripts/check_zan_build_gn.py", "ui/scripts/check_i18n_glossary.py", "ui/scripts/check_engine_ratchet.py", "engine/scripts/patch-manifest.mjs", "engine/scripts/patch-manifest.test.mjs",
    "engine/scripts/verify-child-probe-binding.mjs", "engine/patches", "engine/overlay", ...extraCopies,
  ]) {
    fs.cpSync(path.join(rootDir, rel), path.join(repo, rel), { recursive: true });
  }
  const cxx = path.join(repo, "record-cxx");
  const calls = path.join(repo, "cxx.log");
  fs.writeFileSync(cxx, '#!/bin/sh\nif [ "$1" = --version ]; then echo clang; exit 0; fi\n[ -n "$CXX_CALLS" ] && printf \'%s\\n\' "$*" >> "$CXX_CALLS"\nexit 0\n', { mode: 0o755 });
  return { repo, git, cxx, calls };
}

test("check-pr-budget.sh --require-base fails loud, reports verifier_added, catches stale invar/pion pins, and fetch-deps.sh never overwrites local work", async () => {
  if (process.platform === "win32") return;
  const badBase = spawnSync("bash", [path.join(rootDir, "ui/scripts/check-pr-budget.sh"), "--require-base", "refs/heads/nonexistent-stage3c-base"], { encoding: "utf8" });
  assert.notEqual(badBase.status, 0);
  assert.match(`${badBase.stdout}\n${badBase.stderr}`, /refusing to silently skip PR red-line diff checks/);

  const { repo: tmpRepo, git, cxx, calls } = initSyntheticBudgetRepo("zan-budget-invar-drift-", [
    "ui/scripts/fetch-deps.sh", "ui/scripts/deps-icons.sh", "ui/scripts/gen_icon_pack.py",
    "ui/scripts/icon_map.txt", "ui/scripts/icon_pack_empty", "ui/scripts/icon_pack_invar_icons",
  ]);
  const invarOrigin = fs.mkdtempSync(path.join(os.tmpdir(), "zan-invar-origin-"));
  const invarLocal = fs.mkdtempSync(path.join(os.tmpdir(), "zan-invar-local-"));
  const pionOrigin = fs.mkdtempSync(path.join(os.tmpdir(), "zan-pion-origin-"));
  const initOrigin = (dir) => {
    const g = (...a) => execFileSync("git", ["-c", "user.name=Test", "-c", "user.email=test@example.com", ...a], { cwd: dir, encoding: "utf8" }).trim();
    g("init", "-q"); g("config", "uploadpack.allowAnySHA1InWant", "true");
    return g;
  };
  const gPion = initOrigin(pionOrigin);
  const pionCommit = (v) => {
    fs.mkdirSync(path.join(pionOrigin, "std/os"), { recursive: true });
    fs.mkdirSync(path.join(pionOrigin, "runtime"), { recursive: true });
    fs.writeFileSync(path.join(pionOrigin, "std/os/pion.toml"), `[package]\nname = "os"\nversion = "${v}"\n`);
    fs.writeFileSync(path.join(pionOrigin, "runtime/pion_rt.c"), `/* ${v} */\n`);
    gPion("add", "."); gPion("commit", "-q", "-m", v); return gPion("rev-parse", "HEAD");
  };
  const pionSha = pionCommit("0.1.0");
  const pionShaV2 = pionCommit("0.2.0");
  const fetchEnv = { ...process.env, INVAR_REPO_URL: `file://${invarOrigin}`, PION_REPO_URL: `file://${pionOrigin}`, ZAN_ICONS: "invar" };
  try {
    // Positive check on real tree
    fs.writeFileSync(calls, "");
    const okRes = spawnSync("bash", [path.join(rootDir, "ui/scripts/check-pr-budget.sh"), "--require-base", "HEAD"], {
      encoding: "utf8", env: { ...process.env, CXX: cxx, CXX_CALLS: calls },
    });
    assert.equal(okRes.status, 0, `${okRes.stdout}\n${okRes.stderr}`);
    assert.match(okRes.stdout, /PR_BUDGET_STATS: non_test_added=\d+ \(target <= 1200\) verifier_added=\d+/);
    assertUnsafeBufferCalls(rootDir, fs.readFileSync(calls, "utf8"));

    fs.writeFileSync(path.join(tmpRepo, "engine/scripts/probe-sample.mjs"), "// base\n");
    fs.writeFileSync(path.join(tmpRepo, "ui/deps.env"), `PION_REV=${pionSha}\nINVAR_REV=deadbeef1234567890abcdef1234567890abcdef\n`);
    git("init", "-q"); git("add", "."); git("commit", "-q", "-m", "init");

    const runBudget = () => {
      fs.writeFileSync(calls, "");
      return spawnSync("bash", [path.join(tmpRepo, "ui/scripts/check-pr-budget.sh"), "--require-base", "HEAD"], {
        encoding: "utf8", env: { ...process.env, CXX: cxx, CXX_CALLS: calls },
      });
    };
    const checkOk = () => {
      const r = runBudget();
      assert.equal(r.status, 0, `${r.stdout}\n${r.stderr}`);
      assertUnsafeBufferCalls(tmpRepo, fs.readFileSync(calls, "utf8"));
      return r;
    };

    // Undeclared policy header fails; declared policy header passes
    const fakePolicy = path.join(tmpRepo, "engine/overlay/chrome/browser/ui/zan/zan_fake_policy.h");
    const tmpBuildGn = path.join(tmpRepo, "engine/overlay/chrome/browser/ui/zan/BUILD.gn");
    const origBuildGn = fs.readFileSync(tmpBuildGn, "utf8");
    fs.writeFileSync(fakePolicy, "#pragma once\n");
    const undeclared = runBudget();
    assert.notEqual(undeclared.status, 0);
    assert.match(`${undeclared.stdout}\n${undeclared.stderr}`, /zan_fake_policy\.h.*not declared/);
    fs.writeFileSync(tmpBuildGn, origBuildGn.replace('"zan_switches.h",', '"zan_switches.h",\n    "zan_fake_policy.h",'));
    checkOk();
    fs.writeFileSync(tmpBuildGn, origBuildGn);
    fs.rmSync(fakePolicy);

    // (1) verifier_added counted separately
    fs.appendFileSync(path.join(tmpRepo, "engine/scripts/probe-sample.mjs"), "const a = 1;\nconst b = 2;\nconst c = 3;\n");
    assert.match(checkOk().stdout, /PR_BUDGET_STATS: non_test_added=0 \(target <= 1200\) verifier_added=3/);

    // (2) Source-only ui/deps/invar without .git fails loud
    const invarDir = path.join(tmpRepo, "ui/deps/invar");
    fs.mkdirSync(invarDir, { recursive: true });
    fs.writeFileSync(path.join(invarDir, "README.md"), "untracked\n");
    const noGit = runBudget();
    assert.notEqual(noGit.status, 0);
    assert.match(`${noGit.stdout}\n${noGit.stderr}`, /without git metadata/);
    fs.rmSync(invarDir, { recursive: true, force: true });

    // (3) Real invar origin + linked worktree: drift / 7-char / exact 40-char
    const gInvar = initOrigin(invarOrigin);
    fs.writeFileSync(path.join(invarOrigin, ".gitignore"), "layout-local.pion\n");
    fs.writeFileSync(path.join(invarOrigin, "README.md"), "v1\n");
    gInvar("add", "."); gInvar("commit", "-q", "-m", "v1");
    const invarSha = gInvar("rev-parse", "HEAD");
    fs.writeFileSync(path.join(invarOrigin, "layout-local.pion"), "upstream version\n");
    fs.writeFileSync(path.join(invarOrigin, "README.md"), "v2\n");
    gInvar("add", "-f", "layout-local.pion", "README.md"); gInvar("commit", "-q", "-m", "v2");
    const invarShaV2 = gInvar("rev-parse", "HEAD");
    fs.rmSync(invarLocal, { recursive: true, force: true });
    execFileSync("git", ["clone", "-q", `file://${invarOrigin}`, invarLocal]);
    execFileSync("git", ["worktree", "add", "--detach", "-q", invarDir, invarSha], { cwd: invarLocal });

    assert.match(`${runBudget().stdout}\n${runBudget().stderr}`, /local ui\/deps\/invar HEAD .* does not match ui\/deps\.env INVAR_REV/);
    fs.writeFileSync(path.join(tmpRepo, "ui/deps.env"), `PION_REV=${pionSha}\nINVAR_REV=${invarSha.slice(0, 7)}\n`);
    assert.match(`${runBudget().stdout}\n${runBudget().stderr}`, /full 40-char commit SHA/);
    fs.writeFileSync(path.join(tmpRepo, "ui/deps.env"), `PION_REV=${pionSha}\nINVAR_REV=${invarSha}\n`);
    assert.match(checkOk().stdout, /INVAR_PIN_CHECK_OK:/);

    // (4a/4b) fetch-deps.sh refuses dirty linked worktree and refuses overwriting ignored local file
    const dirtyFile = path.join(invarDir, "LOCAL_UNCOMMITTED.txt");
    fs.writeFileSync(dirtyFile, "keep-my-work\n");
    fs.writeFileSync(path.join(tmpRepo, "ui/deps.env"), `PION_REV=${pionSha}\nINVAR_REV=${invarShaV2}\n`);
    const runFetch = () => spawnSync("bash", [path.join(tmpRepo, "ui/scripts/fetch-deps.sh")], { encoding: "utf8", env: fetchEnv });
    const fetchDirty = runFetch();
    assert.notEqual(fetchDirty.status, 0);
    assert.match(`${fetchDirty.stdout}\n${fetchDirty.stderr}`, /uncommitted changes; refusing to overwrite or delete/);
    assert.equal(fs.readFileSync(dirtyFile, "utf8"), "keep-my-work\n");
    fs.rmSync(dirtyFile);

    const ignoredLocal = path.join(invarDir, "layout-local.pion");
    fs.writeFileSync(ignoredLocal, "local work\n");
    assert.notEqual(runFetch().status, 0, "checkout colliding with ignored local file must fail");
    assert.equal(fs.readFileSync(ignoredLocal, "utf8"), "local work\n");
    assert.equal(execFileSync("git", ["rev-parse", "HEAD"], { cwd: invarDir, encoding: "utf8" }).trim(), invarSha);

    // (4c) Atomic staged fresh clone: failure leaves no partial dir; retries succeed for v1 & v2; icon pack checked
    execFileSync("git", ["worktree", "remove", "--force", invarDir], { cwd: invarLocal });
    fs.writeFileSync(path.join(tmpRepo, "ui/deps.env"), `PION_REV=${pionSha}\nINVAR_REV=0000000000000000000000000000000000000000\n`);
    assert.notEqual(runFetch().status, 0);
    assert.equal(fs.existsSync(invarDir), false);
    assert.deepEqual(fs.readdirSync(path.join(tmpRepo, "ui/deps")).filter((n) => n.startsWith(".fetch-invar.")), []);

    fs.writeFileSync(path.join(tmpRepo, "ui/deps.env"), `PION_REV=${pionSha}\nINVAR_REV=${invarSha}\n`);
    assert.equal(runFetch().status, 0);
    assert.equal(fs.readFileSync(path.join(invarDir, "README.md"), "utf8"), "v1\n");
    for (const dir of ["ui/deps/icon_pack", "installer/deps/icon_pack"]) {
      assert.match(fs.readFileSync(path.join(tmpRepo, dir, "src/pack.pion"), "utf8"), /"invar"/);
    }
    const badIcons = spawnSync("bash", [path.join(tmpRepo, "ui/scripts/deps-icons.sh")], { encoding: "utf8", env: { ...fetchEnv, ZAN_ICONS: "nope" } });
    assert.notEqual(badIcons.status, 0);

    // (4d) Concurrent fresh clones do not nest repo/ and upgrade cleanly to v2
    fs.rmSync(invarDir, { recursive: true, force: true });
    const runAsync = () => new Promise((resolve) => {
      const child = spawn("bash", [path.join(tmpRepo, "ui/scripts/fetch-deps.sh")], { env: fetchEnv, stdio: ["ignore", "pipe", "pipe"] });
      let out = ""; child.stdout.on("data", (d) => (out += d)); child.stderr.on("data", (d) => (out += d));
      child.on("close", (code) => resolve({ code, out }));
    });
    const [rA, rB] = await Promise.all([runAsync(), runAsync()]);
    assert.equal(rA.code, 0, rA.out); assert.equal(rB.code, 0, rB.out);
    assert.equal(fs.existsSync(path.join(invarDir, "repo")), false);
    assert.equal(execFileSync("git", ["rev-parse", "HEAD"], { cwd: invarDir, encoding: "utf8" }).trim(), invarSha);
    assert.deepEqual(fs.readdirSync(path.join(tmpRepo, "ui/deps")).filter((n) => n.startsWith(".fetch-invar.") || n.startsWith(".icon_pack.")), []);

    // (5) ui/deps/pion sparse std/-only checkout, bump, and drift check
    const pionDir = path.join(tmpRepo, "ui/deps/pion");
    const pionHead = () => execFileSync("git", ["rev-parse", "HEAD"], { cwd: pionDir, encoding: "utf8" }).trim();
    assert.equal(pionHead(), pionSha);
    assert.equal(fs.existsSync(path.join(pionDir, "runtime")), false);
    fs.writeFileSync(path.join(tmpRepo, "ui/deps.env"), `PION_REV=${pionShaV2}\nINVAR_REV=${invarShaV2}\n`);
    assert.equal(runFetch().status, 0);
    assert.equal(pionHead(), pionShaV2);
    assert.equal(fs.existsSync(path.join(pionDir, "runtime")), false);
    assert.match(checkOk().stdout, /PION_PIN_CHECK_OK:/);
    fs.writeFileSync(path.join(tmpRepo, "ui/deps.env"), `PION_REV=${pionSha}\nINVAR_REV=${invarShaV2}\n`);
    assert.match(`${runBudget().stdout}\n${runBudget().stderr}`, /local ui\/deps\/pion HEAD .* does not match ui\/deps\.env PION_REV/);
  } finally {
    for (const d of [tmpRepo, invarOrigin, invarLocal, pionOrigin]) fs.rmSync(d, { recursive: true, force: true });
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

test("zan-launcher-mac.c injects --no-first-run (A02) and executes cleanly on macOS", () => {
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

test("R02 anti-cheat: e2e-real-engine enforces post-discovery +1 new-tab attribution, window binding, complete telemetry, late-child residuals without PID-reuse false positives, strict version, and per-run manifest invalidation", async () => {
  const pg = (id, windowId = 1, url = "chrome://newtab/") => ({ id, type: "page", url, windowId });
  const before = [pg("p1", 1, "http://127.0.0.1/?page=docs"), { id: "sw1", type: "service_worker", url: "http://127.0.0.1/sw.js" }];
  assert.deepEqual(assertExactNewTabTransition(before, [...before, pg("p2")], { expectedWindowId: 1 }), {
    before: 1, after: 2, delta: 1, addedTargetId: "p2", windowId: 1,
  });
  assert.throws(() => assertExactNewTabTransition(before, before, { expectedWindowId: 1 }), /NO_NEW_TAB/);
  assert.throws(() => assertExactNewTabTransition(before, [...before, pg("p2"), pg("p3")], { expectedWindowId: 1 }), /DUPLICATE_NEW_TAB/);
  assert.throws(() => assertExactNewTabTransition(before, [pg("p2"), pg("p3")], { expectedWindowId: 1 }), /TAB_LOST_DURING_NEW_TAB/);

  // Transient +2 (poll-observed & CDP-event-observed) and pre-existing target before discovery must all fail
  const transientTimeline = [[pg("a"), pg("b"), pg("c")], [pg("a"), pg("b")]];
  await assert.rejects(() => observeExactNewTabAction({
    beforeTargets: [pg("a")], expectedWindowId: 1, settleMs: 30, pollIntervalMs: 10, trigger: () => {},
    pollTargets: async () => transientTimeline.shift() || [pg("a"), pg("b")],
  }), /DUPLICATE_NEW_TAB/);
  await assert.rejects(() => observeExactNewTabAction({
    beforeTargets: [pg("a")], expectedWindowId: 1, settleMs: 20, pollIntervalMs: 10, trigger: () => {},
    subscribeTargetEvents: ({ onCreated, onDestroyed }) => {
      setTimeout(() => { onCreated({ targetId: "b", type: "page" }); onCreated({ targetId: "c", type: "page" }); onDestroyed("c"); }, 5);
      return () => {};
    },
    pollTargets: async () => [pg("a"), pg("b")],
  }), /DUPLICATE_NEW_TAB/);
  await assert.rejects(() => observeExactNewTabAction({
    beforeTargets: [pg("a")], expectedWindowId: 1, timeoutMs: 40, settleMs: 20, pollIntervalMs: 10, trigger: () => {},
    subscribeTargetEvents: async ({ onCreated }) => {
      onCreated({ targetId: "a", type: "page", url: "about:blank" });
      onCreated({ targetId: "pre", type: "page", url: "about:blank" });
      return () => {};
    },
    pollTargets: async () => [pg("a"), pg("pre")],
  }), /NO_NEW_TAB/);

  // 2. Multi-window binding & native window selection
  const twoWinBefore = [pg("a", 1), pg("b", 2)];
  assert.throws(() => assertExactNewTabTransition(twoWinBefore, [...twoWinBefore, pg("c", 2)]), /AMBIGUOUS_TARGET_WINDOW/);
  assert.throws(() => assertExactNewTabTransition(twoWinBefore, [...twoWinBefore, pg("c", 2)], { expectedWindowId: 1 }), /WRONG_TARGET_WINDOW/);
  assert.deepEqual(assertExactNewTabTimeline({ beforeTargets: twoWinBefore, snapshots: [[...twoWinBefore, pg("c", 1)]], expectedWindowId: 1 }), {
    before: 2, after: 3, delta: 1, addedTargetId: "c", windowId: 1,
  });
  assert.throws(() => selectSingleNativeWindow([{ hwnd: 1, title: "Win A" }, { hwnd: 2, title: "Win B" }]), /AMBIGUOUS_NATIVE_WINDOW/);
  assert.equal(selectSingleNativeWindow([{ hwnd: 1, title: "Zan Native E2E - docs" }, { hwnd: 2, title: "Other" }], { windowTitle: "Zan Native E2E - docs" }).hwnd, 1);
  if (process.platform === "darwin") assert.ok(fs.existsSync(ensureMacAxHelper()));

  // 3. Process-tree telemetry fails loud on 0 MB / 0 proc / missing root / partial CIM / blank Unix RSS
  assert.throws(() => assertValidProcessTreeMetrics({ rootPid: 10, procCount: 0, rssMB: 0, members: [] }), /INVALID_TELEMETRY/);
  assert.throws(() => assertValidProcessTreeMetrics({ rootPid: 10, procCount: 1, rssMB: 0, members: [{ pid: 10, ppid: 1, rssKb: 0, startKey: "Tue Dec 8 19:00:00 2026" }] }), /INVALID_TELEMETRY/);
  assert.throws(() => parseUnixPsSnapshot(""), /INVALID_TELEMETRY/);
  assert.throws(() => parseWinProcessSnapshot("not-json"), /INVALID_TELEMETRY/);
  const partialTree = collectProcessTree(parseWinProcessSnapshot(JSON.stringify([
    { pid: 210, ppid: 1, rssBytes: 16 * 1024 * 1024, startKey: "2026-12-08T19:00:00.0000000Z", name: "chrome.exe" },
    { pid: 211, ppid: 210, startKey: "2026-12-08T19:00:01.0000000Z", name: "chrome.exe" },
  ])), 210);
  assert.equal(partialTree.procCount, 2);
  assert.throws(() => assertValidProcessTreeMetrics(partialTree), /INVALID_TELEMETRY/);
  const blankRssUnix = parseUnixPsSnapshot("40 1 40 1024 Tue Dec 8 12:00:00 2026 chrome\n41 40 40      Tue Dec 8 12:00:01 2026 renderer");
  assert.equal(blankRssUnix[1].pgid, 40); assert.equal(blankRssUnix[1].rssKb, null);
  assert.throws(() => assertValidProcessTreeMetrics(collectProcessTree(blankRssUnix, 40)), /INVALID_TELEMETRY/);

  const unixSnap = parseUnixPsSnapshot([
    "  100     1   100 102400 Tue Dec  8 19:00:00 2026 /Applications/Zan.app/Contents/MacOS/Zan --user-data-dir=/tmp/zan-native-e2e-abc/user-data",
    "  101   100   100  51200 Tue Dec  8 19:00:01 2026 /Applications/Zan.app/Contents/Frameworks/Chromium Framework.framework/Helpers/Chromium Helper --type=renderer",
    "  102   100   100   4096 Tue Dec  8 19:00:01 2026 /Applications/Zan.app/Contents/Frameworks/Chromium Framework.framework/Helpers/chrome_crashpad_handler --monitor-self",
  ].join("\n"), [
    "  100 /Applications/Zan.app/Contents/MacOS/Zan",
    "  101 /Applications/Zan.app/Contents/Frameworks/Chromium Framework.framework/Helpers/Chromium Helper",
    "  102 /Applications/Zan.app/Contents/Frameworks/Chromium Framework.framework/Helpers/chrome_crashpad_handler",
  ].join("\n"));
  const unixTree = assertValidProcessTreeMetrics(collectProcessTree(unixSnap, 100));
  assert.equal(unixTree.procCount, 3); assert.equal(unixTree.rssMB, 154);
  assert.throws(() => collectProcessTree(unixSnap, 999999), /INVALID_TELEMETRY/);

  const winTree = assertValidProcessTreeMetrics(collectProcessTree(parseWinProcessSnapshot(JSON.stringify([
    { pid: 200, ppid: 40, rssBytes: 104857600, startKey: "2026-12-08T19:00:00.0000000Z", name: "chrome.exe", args: '"C:\\Zan\\chrome.exe" --user-data-dir=C:\\Temp\\zan-native-e2e-xyz\\user-data' },
    { pid: 201, ppid: 200, rssBytes: 52428800, startKey: "2026-12-08T19:00:01.0000000Z", name: "chrome.exe", args: '"C:\\Zan\\chrome.exe" --type=gpu-process' },
  ])), 200));
  assert.equal(winTree.procCount, 2); assert.equal(winTree.rssMB, 150);
  const selfTree = measureProcessTree(process.pid);
  assert.ok(selfTree.procCount >= 1 && selfTree.rssMB > 0);

  // 4. Real POSIX PGID residual checks: same-PGID late child rejected until killed; detached-PGID never claims absolute 0
  if (process.platform !== "win32") {
    const runLateChild = async (detachedChild) => {
      const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-late-child-"));
      const code = `const {spawn}=require("node:child_process");process.send("ready");process.once("message",()=>{const c=spawn(process.execPath,["-e","setTimeout(()=>{},15000)","--","--type=renderer"],{stdio:"ignore",detached:${detachedChild}});c.unref();process.send(c.pid);process.once("message",()=>process.exit(0));});`;
      const driver = spawn(process.execPath, ["-e", code, "--", `--user-data-dir=${tmpDir}`], { stdio: ["ignore", "ignore", "ignore", "ipc"], detached: true });
      let childPid = 0;
      try {
        await once(driver, "message");
        const initial = measureProcessTree(driver.pid, { rootPgid: driver.pid });
        const launched = once(driver, "message");
        driver.send("spawn");
        [childPid] = await launched;
        const exited = once(driver, "exit");
        driver.send("finish");
        assert.equal((await exited)[0], 0);
        const check = (timeoutMs) => waitForNoResidualProcesses(initial.members, { profileDir: tmpDir, runnerPid: process.pid, rootPgid: driver.pid, timeoutMs, intervalMs: 50 });
        if (!detachedChild) {
          await assert.rejects(() => check(250), /RESIDUAL_PROCESS_TREE/);
          process.kill(childPid, "SIGTERM");
        }
        const res = await check(detachedChild ? 250 : 2000);
        assert.equal(res.originalProcessGroupCleared, true);
        assert.equal(res.absoluteResidualVerified, false);
        assert.equal(res.status, "ORIGINAL_PGID_CLEARED");
        assert.equal(res.residualCount, null);
      } finally {
        if (childPid) try { process.kill(childPid, "SIGTERM"); } catch {}
        if (driver.exitCode === null) try { process.kill(-driver.pid, "SIGKILL"); } catch {}
        fs.rmSync(tmpDir, { recursive: true, force: true });
      }
    };
    await runLateChild(false);
    await runLateChild(true);
  }

  // Collector failures, missing startKey, Windows UNVERIFIED_NO_JOB_OBJECT, PID reuse, crashpad helper & spoofing
  const cimRow = (pid, ppid, t, args = "chrome.exe") => ({ pid, ppid, startKey: t === null ? "" : `2026-12-09T01:00:0${t}.000Z`, name: args.split(" ")[0], args, rssBytes: 8192 * 1024 });
  const winRootMembers = collectProcessTree(parseWinProcessSnapshot(JSON.stringify([cimRow(40, 1, 0)])), 40).members;
  const winWait = (captureSnapshot) => waitForNoResidualProcesses(winRootMembers, { runnerPid: 99, rootPgid: null, platform: "win32", timeoutMs: 0, captureSnapshot });
  await assert.rejects(() => winWait(() => { throw new Error("CIM sampler unavailable"); }), /INVALID_TELEMETRY/);
  await assert.rejects(() => winWait(() => parseWinProcessSnapshot(JSON.stringify([cimRow(41, 40, null, "chrome.exe --type=renderer")]))), /INVALID_TELEMETRY/);
  const winUnverified = await winWait(() => parseWinProcessSnapshot(JSON.stringify([cimRow(40, 1, 4, "unrelated.exe"), cimRow(42, 40, 5, "unrelated-child.exe")])));
  assert.equal(winUnverified.status, "UNVERIFIED_NO_JOB_OBJECT");
  assert.equal(winUnverified.absoluteResidualVerified, false);
  assert.equal(winUnverified.residualCount, null);
  assert.deepEqual(collectProcessTree(parseWinProcessSnapshot(JSON.stringify([cimRow(40, 1, 4), cimRow(41, 40, 1, "older.exe")])), 40).members.map((m) => m.pid), [40]);

  assert.deepEqual(extractUserDataDirValues('chrome --user-data-dir=/tmp/qa-sibling --user-data-dir="/tmp/my dir/qa" "--user-data-dir=C:\\QA User\\data"'), ["/tmp/qa-sibling", "/tmp/my dir/qa", "C:\\QA User\\data"]);
  assert.equal(findResidualProcesses([{ pid: 10, startKey: "before" }], [{ pid: 11, startKey: "after", name: "chromium", args: "chromium --user-data-dir=/tmp/qa-sibling" }], { profileDir: "/tmp/qa" }).residualBrowser.length, 0);
  assert.throws(() => assertNoResidualProcessTree(winTree.members, [{ pid: 999, ppid: 1, rssKb: 20480, startKey: "2026-12-08T19:00:09.0000000Z", name: "chrome.exe", args: "chrome.exe --user-data-dir=c:\\temp\\zan-native-e2e-xyz\\user-data" }], { profileDir: "C:\\Temp\\zan-native-e2e-xyz\\user-data", runnerPid: 12 }), /RESIDUAL_PROCESS_TREE/);

  const withHelper = assertNoResidualProcessTree(unixTree.members, [
    { pid: 101, ppid: 1, pgid: 99999, rssKb: 1024, startKey: "Tue Dec 8 19:05:00 2026", name: "unrelated", args: "/bin/sleep 5" },
    unixSnap[2],
  ], { rootPgid: 100, runnerPgid: 1 });
  assert.equal(withHelper.status, "ORIGINAL_PGID_HELPERS_ONLY");
  assert.equal(withHelper.originalProcessGroupCleared, false);
  assert.equal(withHelper.residualCount, null);
  assert.equal(assertNoResidualProcessTree(unixTree.members, [{ ...unixSnap[2], pgid: 777 }], { rootPgid: 100, runnerPgid: 1 }).status, "ORIGINAL_PGID_CLEARED");
  assert.equal(assertNoResidualProcessTree(unixTree.members, [], { rootPgid: 100, runnerPgid: 1 }).status, "ORIGINAL_PGID_CLEARED");
  assert.equal(isIgnorableBackgroundHelper({ pid: 500, name: "chrome", args: "/usr/bin/chrome subdir/crashpad_handler" }), false);
  assert.equal(isIgnorableBackgroundHelper({ pid: 501, name: "chrome_crashpad_handler", args: "chrome_crashpad_handler --type=renderer" }), false);

  // 5. Version, switches, distinct shots, and failing rerun manifest invalidation
  const expectedVer = readExpectedEngineVersion();
  const defaultArgs = buildLaunchArgs("/tmp/zan-profile", 9222, "http://127.0.0.1/?page=home");
  assertZeroZanUiSwitches(defaultArgs);
  assert.throws(() => assertZeroZanUiSwitches([...defaultArgs, "--zan-invar-ui"]), /FORBIDDEN_ZAN_UI_SWITCH/);
  assert.equal(assertValidBrowserVersion({ Browser: `Chrome/${expectedVer}` }), `Chrome/${expectedVer}`);
  for (const bad of ["Firefox/100.0.0.1", "Chrome/158.0.0.0", ""]) assert.throws(() => assertValidBrowserVersion({ Browser: bad }), /INVALID_BROWSER_VERSION/);
  const shaA = "a".repeat(64), shaB = "b".repeat(64);
  assertDistinctShots([{ path: "/tmp/01.png", bytes: 1234, sha256: shaA }, { path: "/tmp/02.png", bytes: 2345, sha256: shaB }]);
  assert.throws(() => assertDistinctShots([{ path: "/tmp/01.png", bytes: 1234, sha256: shaA }, { path: "/tmp/02.png", bytes: 1234, sha256: shaA }]), /DUPLICATE_SCREENSHOT_HASH/);
  assert.throws(() => assertDistinctShots([{ path: "/tmp/01.png", bytes: 0, sha256: shaA }]), /INVALID_SHOTS/);

  const tmpShots = fs.mkdtempSync(path.join(os.tmpdir(), "zan-manifest-rerun-"));
  try {
    const manifestPath = path.join(tmpShots, "evidence-manifest.json");
    fs.writeFileSync(manifestPath, JSON.stringify({ ok: true, fixture: "prior-run-only" }));
    const failed = spawnSync(process.execPath, [path.join(rootDir, "engine/scripts/e2e-real-engine.mjs"), "--chromium-bin", path.join(tmpShots, "missing"), "--shots-dir", tmpShots], { encoding: "utf8" });
    assert.equal(failed.status, 1);
    const updated = JSON.parse(fs.readFileSync(manifestPath, "utf8"));
    assert.equal(updated.ok, false); assert.equal(updated.status, "FAILED"); assert.match(updated.runId || "", /^run-/);
  } finally {
    fs.rmSync(tmpShots, { recursive: true, force: true });
  }
});

test("measureProcessTree retries only a transient non-root child snapshot tear and never masks root or collector failures", () => {
  const root = { pid: 500, ppid: 1, pgid: 500, rssKb: 102400, startKey: "2026-12-08T19:00:00.0000000Z" };
  const child = { pid: 501, ppid: 500, pgid: 500, rssKb: 51200, startKey: "2026-12-08T19:00:01.0000000Z" };
  const exited = (f) => ({ pid: 6848, ppid: 500, pgid: 500, rssKb: 2048, startKey: "2026-12-08T19:00:02.0000000Z", ...f });
  const scripted = (snaps) => {
    let calls = 0;
    return {
      captureSnapshot: () => {
        const s = snaps[Math.min(calls++, snaps.length - 1)];
        if (s instanceof Error) throw s;
        return s.map((r) => ({ ...r }));
      },
      calls: () => calls,
    };
  };
  for (const torn of [exited({ startKey: "" }), exited({ rssKb: null })]) {
    const cap = scripted([[root, child, torn], [root, child]]);
    const tree = measureProcessTree(500, { captureSnapshot: cap.captureSnapshot, retryDelayMs: 0 });
    assert.equal(cap.calls(), 2); assert.equal(tree.procCount, 2); assert.equal(tree.rssMB, 150);
  }
  const persist = scripted([[root, child, exited({ startKey: "" })]]);
  assert.throws(() => measureProcessTree(500, { captureSnapshot: persist.captureSnapshot, retryDelayMs: 0 }), /PID 6848 missing startKey/);
  assert.equal(persist.calls(), 3);
  for (const snap of [[{ ...root, startKey: "" }, child], [{ ...root, rssKb: null }, child], [child], new Error("collector crashed")]) {
    const cap = scripted([snap, [root, child]]);
    assert.throws(() => measureProcessTree(500, { captureSnapshot: cap.captureSnapshot, retryDelayMs: 0 }), snap instanceof Error ? /collector crashed/ : /INVALID_TELEMETRY/);
    assert.equal(cap.calls(), 1);
  }
  const noRetry = scripted([[root, child, exited({ startKey: "" })], [root, child]]);
  assert.throws(() => measureProcessTree(500, { captureSnapshot: noRetry.captureSnapshot, retryDelayMs: 0, maxAttempts: 1 }), /PID 6848 missing startKey/);
  assert.equal(noRetry.calls(), 1);
});

test("Windows process snapshots come from win32_process_snapshot.py, fall back to PowerShell only without Python, and never swallow a failed run", () => {
  const rows = [
    { pid: 300, ppid: 4, rssBytes: 2048, startKey: "2026-12-09T01:00:00.1234567Z", name: "chrome.exe", args: "chrome.exe" },
    { pid: 301, ppid: 300, rssBytes: null, startKey: "", name: "chrome.exe", args: "" },
  ];
  const enoent = (exe) => Object.assign(new Error(`spawnSync ${exe} ENOENT`), { code: "ENOENT" });
  const rec = (fn) => { const calls = []; return { calls, execFile: (exe, args, opts) => { calls.push({ exe, args, opts }); return fn(exe, args); } }; };
  const snapshotScript = path.join(rootDir, "engine/scripts/win32_process_snapshot.py");

  const first = rec(() => JSON.stringify(rows));
  const snap = captureWinProcessSnapshot({ execFile: first.execFile });
  assert.deepEqual(first.calls.map((c) => c.exe), ["python"]);
  assert.deepEqual(first.calls[0].args, ["-I", "-B", snapshotScript]);
  assert.equal(first.calls[0].opts.timeout, 15000);
  assert.deepEqual(snap.map((r) => [r.pid, r.ppid, r.rssKb, r.startKey]), [[300, 4, 2, "2026-12-09T01:00:00.1234567Z"], [301, 300, null, ""]]);

  const given = rec(() => JSON.stringify(rows));
  captureWinProcessSnapshot({ python: "C:\\Py\\python.exe", execFile: given.execFile });
  assert.deepEqual(given.calls.map((c) => c.exe), ["C:\\Py\\python.exe"]);

  for (const [opts, allowExe, wantExes] of [
    [{}, "python3", ["python", "python3"]],
    [{}, "powershell", ["python", "python3", "powershell"]],
    [{ python: "C:\\gone\\python.exe" }, "powershell", ["C:\\gone\\python.exe", "powershell"]],
  ]) {
    const r = rec((exe) => { if (exe !== allowExe) throw enoent(exe); return JSON.stringify(rows); });
    assert.equal(captureWinProcessSnapshot({ ...opts, execFile: r.execFile }).length, 2);
    assert.deepEqual(r.calls.map((c) => c.exe), wantExes);
  }
  for (const bad of [
    () => { throw Object.assign(new Error("failed"), { status: 1 }); },
    () => { throw Object.assign(new Error("timeout"), { code: "ETIMEDOUT" }); },
    () => "not-json",
  ]) {
    const r = rec(bad);
    assert.throws(() => captureWinProcessSnapshot({ execFile: r.execFile }), /INVALID_TELEMETRY/);
    assert.deepEqual(r.calls.map((c) => c.exe), ["python"]);
  }

  const pyCheck = String.raw`
import ctypes, json, sys
sys.path.insert(0, sys.argv[1])
import win32_process_snapshot as m
class FakeToolhelp:
    def __init__(self, procs, stop_error): self.procs, self.stop_error, self.next, self.last_error, self.closed = procs, stop_error, 0, 0, []
    def CreateToolhelp32Snapshot(self, flags, pid): assert flags == m.TH32CS_SNAPPROCESS; return 0x1234
    def _fill(self, ref):
        if self.next >= len(self.procs): self.last_error = self.stop_error; return 0
        e = ref._obj; assert e.dwSize == ctypes.sizeof(m.PROCESSENTRY32W)
        pid, ppid, name = self.procs[self.next]; self.next += 1
        e.th32ProcessID, e.th32ParentProcessID = pid, ppid
        for i, ch in enumerate(name + "\0"): e.szExeFile[i] = ord(ch)
        return 1
    Process32FirstW = Process32NextW = lambda self, s, r: self._fill(r)
    def CloseHandle(self, h): self.closed.append(h); return 1
procs = [(4, 0, "System"), (300, 4, "chrome.exe"), (301, 300, "gpu.exe")]
done, broken = FakeToolhelp(procs, m.ERROR_NO_MORE_FILES), FakeToolhelp(procs[:2], 6)
try: m._enumerate(broken, get_last_error=lambda: broken.last_error); enum_broken = "returned"
except OSError as err: enum_broken = [err.errno, str(err)]
HEAD, CMD = ctypes.sizeof(m.UNICODE_STRING), "chrome.exe --type=gpu-process"
def write_cmd(buf, text, length=None, maximum=None, pointer=None):
    data = text.encode("utf-16-le"); us = m.UNICODE_STRING.from_buffer(buf)
    us.Length = len(data) if length is None else length; us.MaximumLength = len(data) + 2 if maximum is None else maximum
    us.Buffer = ctypes.addressof(buf) + HEAD if pointer is None else pointer
    ctypes.memmove(ctypes.addressof(buf) + HEAD, data, len(data)); return HEAD + len(data) + 2
class FakeNt:
    def __init__(self, fn): self.fn, self.sizes = fn, []
    def NtQueryInformationProcess(self, h, cls, buf, size, ret):
        assert cls == m.PROCESS_COMMAND_LINE_INFORMATION and ctypes.sizeof(buf) == size
        self.sizes.append(size); return self.fn(len(self.sizes), buf, size, ret._obj)
run_cmd = lambda fn: (nt := FakeNt(fn)) and [m._command_line(nt, 1), nt.sizes]
ok = lambda **kw: lambda c, b, s, r: (setattr(r, "value", write_cmd(b, CMD, **kw)) or 0)
grow = lambda st, w: lambda c, b, s, r: (setattr(r, "value", w) or st) if c == 1 else (setattr(r, "value", write_cmd(b, CMD)) or 0)
cmd = {
    "ok": run_cmd(ok()),
    **{k: run_cmd(grow(st, 20000)) for k, st in [("mismatch", m.STATUS_INFO_LENGTH_MISMATCH), ("tooSmall", m.STATUS_BUFFER_TOO_SMALL), ("overflow", m.STATUS_BUFFER_OVERFLOW), ("signedMismatch", m.STATUS_INFO_LENGTH_MISMATCH - 2**32)]},
    "atLimit": run_cmd(grow(m.STATUS_BUFFER_TOO_SMALL, m._MAX_CMDLINE_BUFFER)),
    "overLimit": run_cmd(grow(m.STATUS_BUFFER_TOO_SMALL, m._MAX_CMDLINE_BUFFER + 1)),
    "notLarger": run_cmd(grow(m.STATUS_BUFFER_TOO_SMALL, 100)),
    "otherStatus": run_cmd(grow(0xC0000022, 20000)),
    "oddLength": run_cmd(ok(length=len(CMD) * 2 - 1)), "overMaximum": run_cmd(ok(maximum=4)),
    "nullBuffer": run_cmd(ok(pointer=0)), "wildBuffer": run_cmd(ok(pointer=8)),
    "insideHeader": run_cmd(lambda c, b, s, r: setattr(r, "value", write_cmd(b, CMD, pointer=ctypes.addressof(b))) or 0),
    "pastWritten": run_cmd(lambda c, b, s, r: (write_cmd(b, CMD), setattr(r, "value", HEAD + 4)) and 0),
}
print(json.dumps({
    "ft": [m.filetime_to_iso(0, 0), m.filetime_to_iso(116444736000000000 & 0xFFFFFFFF, 116444736000000000 >> 32), m.filetime_to_iso(1, 0), m.filetime_to_iso(2644426375, 31295352), m.filetime_to_iso(3519037439, 617110110), m.filetime_to_iso(3519037440, 617110110), m.filetime_to_iso(0xFFFFFFFF, 0xFFFFFFFF)],
    "json": m.snapshot_json([{"pid": 1, "ppid": 0, "rssBytes": None, "startKey": "", "name": "\u00e9.exe", "args": ""}]),
    "pointer": ctypes.sizeof(ctypes.c_void_p),
    "sizes": [ctypes.sizeof(m.PROCESSENTRY32W), ctypes.sizeof(m.PROCESS_MEMORY_COUNTERS), ctypes.sizeof(m.UNICODE_STRING), ctypes.sizeof(m.FILETIME)],
    "offsets": [m.PROCESSENTRY32W.th32DefaultHeapID.offset, m.PROCESSENTRY32W.th32ParentProcessID.offset, m.PROCESSENTRY32W.szExeFile.offset, m.PROCESS_MEMORY_COUNTERS.WorkingSetSize.offset, m.UNICODE_STRING.Buffer.offset],
    "exeName": m.utf16_units_to_str((m.WCHAR * m.MAX_PATH)(*[ord(c) for c in "chrome.exe"])),
    "enumerated": m._enumerate(done, get_last_error=lambda: done.last_error), "enumClosed": done.closed,
    "enumBroken": enum_broken, "enumBrokenClosed": broken.closed, "cmd": cmd, "maxCmd": m._MAX_CMDLINE_BUFFER,
}))`;
  const python = process.platform === "win32" ? "python" : "python3";
  const py = JSON.parse(execFileSync(python, ["-I", "-B", "-c", pyCheck, path.dirname(snapshotScript)], { encoding: "utf8" }));
  assert.deepEqual(py.ft, ["", "1970-01-01T00:00:00.0000000Z", "1601-01-01T00:00:00.0000001Z", "2026-12-09T01:00:00.1234567Z", "9999-12-31T23:59:59.9999999Z", "", ""]);
  assert.equal(parseWinProcessSnapshot(py.json.replace('"pid":1', '"pid":7'))[0].name, "é.exe");
  assert.equal(py.exeName, "chrome.exe");
  assert.deepEqual(py.enumerated, [[4, 0, "System"], [300, 4, "chrome.exe"], [301, 300, "gpu.exe"]]);
  assert.deepEqual(py.enumClosed, [0x1234]); assert.deepEqual(py.enumBrokenClosed, [0x1234]);
  assert.equal(py.enumBroken[0], 6); assert.match(py.enumBroken[1], /Process32NextW failed/);
  const cmdLine = "chrome.exe --type=gpu-process";
  assert.equal(py.maxCmd, 65536 + 16 + 64);
  assert.deepEqual(py.cmd.ok, [cmdLine, [8192]]);
  for (const k of ["mismatch", "tooSmall", "overflow", "signedMismatch"]) assert.deepEqual(py.cmd[k], [cmdLine, [8192, 20064]], k);
  assert.deepEqual(py.cmd.atLimit, [cmdLine, [8192, py.maxCmd]]);
  for (const k of ["overLimit", "notLarger", "otherStatus", "oddLength", "overMaximum", "nullBuffer", "wildBuffer", "insideHeader", "pastWritten"]) {
    assert.deepEqual(py.cmd[k], ["", [8192]], k);
  }
  if (py.pointer === 8) { assert.deepEqual(py.sizes, [568, 72, 16, 8]); assert.deepEqual(py.offsets, [16, 32, 44, 16, 8]); }
  if (process.platform !== "win32") {
    const offWin = spawnSync(python, ["-I", "-B", snapshotScript], { encoding: "utf8" });
    assert.equal(offWin.status, 2); assert.match(offWin.stderr, /Windows only/);
  }
});

test("pr-redlines.yml runs test-classify-ci-changes.sh, Pion tests, and budget check on every event and propagates any failure", async () => {
  const code = fs.readFileSync(path.join(rootDir, ".github/workflows/pr-redlines.yml"), "utf8").replace(/^ *#.*\n/gm, "");
  assert.doesNotMatch(code, /continue-on-error|\|\| *(?:true|:)|^ *defaults:/m, "no failure is swallowed");
  const m = code.match(/^      - name: Enforce zero-React[^\n]*\n        env:\n(?:          [^\n]*\n)+        run: \|\n((?:          [^\n]*\n|\n)+)(?=      - )/m);
  assert.ok(m, "the red-line step runs unconditionally");
  if (process.platform === "win32") return;

  const repo = fs.mkdtempSync(path.join(os.tmpdir(), "zan-redlines-"));
  try {
    const git = (...args) => execFileSync("git", ["-c", "user.name=t", "-c", "user.email=t@example.com", ...args], { cwd: repo, encoding: "utf8" }).trim();
    fs.mkdirSync(path.join(repo, ".github/scripts"), { recursive: true });
    fs.mkdirSync(path.join(repo, "ui/scripts"), { recursive: true });
    // Explicit FIFO sync (no sleep): CLASSIFY waits for BUDGET to write to $SYNC_FIFO before exiting.
    fs.writeFileSync(path.join(repo, ".github/scripts/test-classify-ci-changes.sh"), 'read -r _ < "$SYNC_FIFO"\necho "CLASSIFY first line"; echo "CLASSIFY last line" >&2\nexit "$CLASSIFY_EXIT"\n');
    fs.writeFileSync(path.join(repo, "ui/scripts/check-pr-budget.sh"), 'echo "BUDGET first line"; echo "BUDGET last line" >&2\necho done > "$SYNC_FIFO"\nexit "$BUDGET_EXIT"\n');
    fs.writeFileSync(path.join(repo, "ui/scripts/run_prebuilt_pion_tests.py"), 'import os, sys\nprint("PION first line", flush=True)\nprint("PION last line", file=sys.stderr)\nsys.exit(int(os.environ["PION_EXIT"]))\n');
    git("init", "-q"); git("add", "-A"); git("commit", "-q", "-m", "base");
    const base = git("rev-parse", "HEAD");
    git("commit", "-q", "--allow-empty", "-m", "head");
    const head = git("rev-parse", "HEAD");
    const script = path.join(repo, "run.sh");
    fs.writeFileSync(script, m[1].replace(/^ {10}/gm, ""));
    const events = {
      pull_request: { PR_BASE_SHA: base },
      merge_group: { MERGE_GROUP_BASE_SHA: base, MERGE_GROUP_HEAD_SHA: head },
      push: { PUSH_BEFORE_SHA: base },
    };
    const cases = [
      ["pull_request", 0, 0, 0], ["merge_group", 0, 0, 0], ["push", 0, 0, 0],
      ["pull_request", 3, 0, 0], ["pull_request", 0, 5, 0], ["pull_request", 0, 0, 4],
    ];
    await Promise.all(cases.map(async ([event, classify, pion, budget]) => {
      const tmp = fs.mkdtempSync(path.join(repo, "case-"));
      const fifo = path.join(repo, `sync-${event}-${classify}-${pion}-${budget}.fifo`);
      execFileSync("mkfifo", [fifo]);
      const child = spawn("bash", ["-e", script], {
        cwd: repo,
        env: { PATH: process.env.PATH, HOME: process.env.HOME, TMPDIR: tmp, SYNC_FIFO: fifo, EVENT_NAME: event, ...events[event], RUN_PREBUILT_PION_TEST: "1", CLASSIFY_EXIT: `${classify}`, PION_EXIT: `${pion}`, BUDGET_EXIT: `${budget}` },
      });
      let out = "";
      child.stdout.on("data", (d) => { out += d; });
      child.stderr.on("data", (d) => { out += d; });
      const [status] = await once(child, "close");
      const label = `${event} [${classify},${pion},${budget}]:\n${out}`;
      assert.equal(status, classify || pion || budget ? 1 : 0, label);
      assert.match(out, /CLASSIFY first line\nCLASSIFY last line\n/, label);
      assert.match(out, /PION first line\nPION last line\n/, label);
      assert.match(out, /BUDGET first line/, label);
      assert.deepEqual(fs.readdirSync(tmp), [], label);
    }));
  } finally {
    fs.rmSync(repo, { recursive: true, force: true });
  }
});

test("pr-redlines.yml wires ZAN_ENGINE_FREEZE and check-pr-budget.sh enforces ENGINE_INPUTS freeze without manifest bypass", () => {
  const prRedlinesYml = fs.readFileSync(path.join(rootDir, ".github/workflows/pr-redlines.yml"), "utf8");
  assert.ok(prRedlinesYml.includes("ZAN_ENGINE_FREEZE: ${{ vars.ZAN_ENGINE_FREEZE }}"));
  assert.ok(prRedlinesYml.includes("ZAN_PR_NUMBER: ${{ github.event.pull_request.number }}"));
  if (process.platform === "win32") return;

  const { repo: tmpRepo, git, cxx } = initSyntheticBudgetRepo("zan-engine-freeze-", [
    "scripts/release/engine-freeze.mjs", "engine/scripts/engine-build-id.mjs",
    "engine/scripts/gen-args.mjs", "engine/gn", "engine/VERSION", "engine-manifest.json",
  ]);
  try {
    fs.writeFileSync(path.join(tmpRepo, "ui/hello.txt"), "base\n", "utf8");
    git("init", "-q"); git("add", "."); git("commit", "-q", "-m", "base");
    const baseSha = git("rev-parse", "HEAD");
    const runBudget = (extraEnv = {}, extraArgs = []) => {
      const res = spawnSync("bash", [path.join(tmpRepo, "ui/scripts/check-pr-budget.sh"), "--require-base", ...extraArgs, baseSha], {
        encoding: "utf8", timeout: 60_000,
        env: { ...process.env, CXX: cxx, ZAN_ENGINE_FREEZE: "", EVENT_NAME: "pull_request", ...extraEnv },
      });
      assert.equal(res.error, undefined, res.error?.message);
      assert.equal(res.signal, null);
      return res;
    };
    const resetBase = () => git("reset", "--hard", "-q", baseSha);

    // (1) Every ENGINE_INPUTS category blocked under ZAN_ENGINE_FREEZE
    for (const [rel, suffix] of [
      ["engine/overlay/chrome/browser/ui/zan/zan_switches.cc", "\n// freeze\n"],
      ["engine/patches/0001-startup-and-crash.patch", "\n# freeze\n"],
      ["engine/gn/common.gn", "\n# freeze\n"],
      ["engine/VERSION", "160.0.8195.45\n"],
      ["engine/scripts/gen-args.mjs", "\n// freeze\n"],
    ]) {
      resetBase();
      if (rel === "engine/VERSION") fs.writeFileSync(path.join(tmpRepo, rel), suffix, "utf8");
      else fs.appendFileSync(path.join(tmpRepo, rel), suffix);
      git("add", rel); git("commit", "-q", "-m", `touch ${rel}`);
      const blocked = runBudget({ ZAN_ENGINE_FREEZE: "0.5.11 release cut in progress" });
      assert.notEqual(blocked.status, 0, rel);
      assert.ok(`${blocked.stdout}\n${blocked.stderr}`.includes(rel), rel);
    }

    // (2) Deleting a frozen ENGINE_INPUTS file is blocked
    resetBase(); git("rm", "-q", "engine/gn/win.gn"); git("commit", "-q", "-m", "del gn");
    assert.notEqual(runBudget({ ZAN_ENGINE_FREEZE: "0.5.11 release cut in progress" }).status, 0);

    // (3) Overlay change: empty/whitespace/push pass; merge_group & manifest piggyback block; allowlist matrix
    resetBase();
    fs.appendFileSync(path.join(tmpRepo, "engine/overlay/chrome/browser/ui/zan/zan_switches.cc"), "\n// freeze test\n");
    git("add", "engine/overlay/chrome/browser/ui/zan/zan_switches.cc"); git("commit", "-q", "-m", "touch overlay");
    assert.equal(runBudget({ ZAN_ENGINE_FREEZE: "" }).status, 0);
    assert.equal(runBudget({ ZAN_ENGINE_FREEZE: "   \t " }).status, 0);
    assert.notEqual(runBudget({ ZAN_ENGINE_FREEZE: "0.5.11 cut", EVENT_NAME: "merge_group" }, ["--merge-group"]).status, 0);
    assert.equal(runBudget({ ZAN_ENGINE_FREEZE: "0.5.11 cut", EVENT_NAME: "push" }).status, 0);

    for (const [label, env, args, wantOk] of [
      ["allow env PR", { ZAN_ENGINE_FREEZE: "Cutting 0.5.29; allow=1406", ZAN_PR_NUMBER: "1406", GITHUB_REF: "" }, [], true],
      ["allow PR ref", { ZAN_ENGINE_FREEZE: "Cutting 0.5.29; ALLOW=1405,1406,1407", ZAN_PR_NUMBER: "", GITHUB_REF: "refs/pull/1406/merge" }, [], true],
      ["allow MQ ref", { ZAN_ENGINE_FREEZE: "Cutting 0.5.29; allow=1406,1407", EVENT_NAME: "merge_group", ZAN_PR_NUMBER: "", GITHUB_REF: "refs/heads/gh-readonly-queue/main/pr-1407-0123456789abcdef" }, ["--merge-group"], true],
      ["non-allowlisted PR", { ZAN_ENGINE_FREEZE: "Cutting 0.5.29; allow=1406,1407", ZAN_PR_NUMBER: "1408", GITHUB_REF: "refs/pull/1408/merge" }, [], false],
      ["prefix allow=140", { ZAN_ENGINE_FREEZE: "Cutting 0.5.29; allow=140", ZAN_PR_NUMBER: "1406", GITHUB_REF: "refs/pull/1406/merge" }, [], false],
      ["no allow=", { ZAN_ENGINE_FREEZE: "Cutting 0.5.29", ZAN_PR_NUMBER: "1406", GITHUB_REF: "refs/pull/1406/merge" }, [], false],
    ]) {
      const r = runBudget(env, args);
      assert.equal(r.status === 0, wantOk, `${label}: ${r.stdout}\n${r.stderr}`);
    }

    // Touching engine-manifest.json does NOT bypass ZAN_ENGINE_FREEZE
    const manifestPath = path.join(tmpRepo, "engine-manifest.json");
    const mObj = JSON.parse(fs.readFileSync(manifestPath, "utf8"));
    mObj.appVersion = `${mObj.appVersion}-freeze-test`;
    fs.writeFileSync(manifestPath, `${JSON.stringify(mObj, null, 2)}\n`, "utf8");
    git("add", "engine-manifest.json"); git("commit", "-q", "-m", "piggyback manifest");
    assert.equal(runBudget({ ZAN_ENGINE_FREEZE: "0.5.11 cut" }).status, 1);

    // (4) Pure ui/ change allowed while frozen
    resetBase();
    fs.appendFileSync(path.join(tmpRepo, "ui/hello.txt"), "ui tweak\n");
    git("add", "ui/hello.txt"); git("commit", "-q", "-m", "ui only");
    assert.equal(runBudget({ ZAN_ENGINE_FREEZE: "0.5.11 cut" }).status, 0);
  } finally {
    fs.rmSync(tmpRepo, { recursive: true, force: true });
  }
});

test("version-metadata.mjs writes optional crashUploadUrl/crashEnvironment only when configured and validates URL strictly", () => {
  const base = { version: "0.5.12", engineVersion: "0.5.12-m159.0.8154.113", hostSource: "manifest", platform: "darwin-arm64", engineBuild: null };
  const dryMeta = buildZanVersionMetadata({ ...base, crashUploadUrl: "", crashEnvironment: "release" });
  assert.equal("crashUploadUrl" in dryMeta, false);
  assert.equal("crashEnvironment" in dryMeta, false);

  const sentryUrl = "https://o12345.ingest.us.sentry.io/api/67890/minidump/?sentry_key=abc123";
  const relMeta = buildZanVersionMetadata({ ...base, platform: "win32-x64", crashUploadUrl: sentryUrl });
  assert.equal(relMeta.crashUploadUrl, sentryUrl);
  assert.equal(relMeta.crashEnvironment, "release");

  for (const ok of ["http://127.0.0.1:8123/api/1/minidump/", "http://localhost:9000/minidump?sentry_key=test"]) {
    assert.equal(validateCrashUploadUrl(ok), ok);
  }
  for (const [bad, re] of [
    ["http://sentry.example.com/api/1/minidump/", /Invalid --crash-upload-url protocol/],
    ["https://user:pass@sentry.example.com/api/1/minidump/", /must not contain userinfo/],
    ["https://sentry.example.com/api/1/minidump/#frag", /must not contain a fragment/],
    ["https://sentry.example.com/api/1/minidump/#", /must not contain a fragment/],
    ["https://sentry.example.com/api/1/minidump/other", /must end with \/minidump\/ or \/minidump/],
    ["https://sentry.example.com/api/1/store/", /must end with \/minidump\/ or \/minidump/],
    ["not a url", /must be a valid URL/],
  ]) {
    assert.throws(() => validateCrashUploadUrl(bad), re);
  }
  const badWin = spawnSync(process.execPath, [path.join(scriptDir, "package-win.mjs"), "--crash-upload-url", "http://evil.example/api/1/minidump/", "--skip-build"], { encoding: "utf8" });
  assert.notEqual(badWin.status, 0);
  assert.match(`${badWin.stdout}\n${badWin.stderr}`, /Invalid --crash-upload-url/);
  if (process.platform === "darwin") {
    const badMac = spawnSync(process.execPath, [path.join(scriptDir, "package-mac.mjs"), "--crash-upload-url", "https://sentry.example.com/api/1/envelope/", "--skip-build"], { encoding: "utf8" });
    assert.notEqual(badMac.status, 0);
    assert.match(`${badMac.stdout}\n${badMac.stderr}`, /Invalid --crash-upload-url/);
  }
});

test("version-metadata.mjs writes googleApiKey and Google OAuth credentials only when configured, never prints them, and a release candidate must carry all release config", () => {
  const base = { version: "0.5.25", engineVersion: "0.5.25-m159.0.8154.113", hostSource: "manifest", platform: "darwin-arm64" };
  const key = `AIza${"x".repeat(35)}`, notAIza = `BIza${"x".repeat(35)}`, other = `AIza${"y".repeat(35)}`;
  const oauthId = "653413179432-abc123def456.apps.googleusercontent.com";
  const otherOAuthId = "653413179432-other999.apps.googleusercontent.com";
  const oauthSecret = "GOCSPX-TestOnlySecretValue123456";
  const otherOAuthSecret = "GOCSPX-OtherSecretValue987654321";

  const emptyMeta = buildZanVersionMetadata({ ...base, googleApiKey: "", googleOAuthClientId: "", googleOAuthClientSecret: "" });
  assert.equal("googleApiKey" in emptyMeta, false);
  assert.equal("googleOAuthClientId" in emptyMeta, false);
  assert.equal("googleOAuthClientSecret" in emptyMeta, false);
  const fullMeta = buildZanVersionMetadata({
    ...base,
    googleApiKey: ` ${key}\n`,
    googleOAuthClientId: ` ${oauthId}\n`,
    googleOAuthClientSecret: ` ${oauthSecret}\n`,
  });
  assert.equal(fullMeta.googleApiKey, key);
  assert.equal(fullMeta.googleOAuthClientId, oauthId);
  assert.equal(fullMeta.googleOAuthClientSecret, oauthSecret);
  assert.throws(() => buildZanVersionMetadata({ ...base, googleOAuthClientId: oauthId }), /requires both googleOAuthClientId and googleOAuthClientSecret/);
  assert.throws(() => buildZanVersionMetadata({ ...base, googleOAuthClientSecret: oauthSecret }), /requires both googleOAuthClientId and googleOAuthClientSecret/);

  for (const bad of [key.slice(0, -1), `${key}x`, key.replace("x", "!"), notAIza, key.toLowerCase()]) {
    assert.throws(() => validateGoogleApiKey(bad), (err) => /expected AIza and 35 more/.test(err.message) && !err.message.includes(bad));
  }
  for (const badId of ["not-an-oauth-id", "123.apps.googleusercontent.com/extra", "bad space.apps.googleusercontent.com"]) {
    assert.throws(() => validateGoogleOAuthClientId(badId), (err) => /Invalid Google OAuth client ID/.test(err.message) && !err.message.includes(badId));
  }
  assert.throws(() => validateGoogleOAuthClientId(".apps.googleusercontent.com"), /Invalid Google OAuth client ID/);
  for (const badSecret of ["short-secret", "GOCSPX-has space in secret", "GOCSPX-has\"quote\"1234567890"]) {
    assert.throws(() => validateGoogleOAuthClientSecret(badSecret), (err) => /Invalid Google OAuth client secret/.test(err.message) && !err.message.includes(badSecret));
  }

  const url = "https://o1.ingest.example.com/api/2/minidump/?sentry_key=0123456789abcdef";
  const text = (googleApiKey, crashUploadUrl = url, googleOAuthClientId = oauthId, googleOAuthClientSecret = oauthSecret) =>
    JSON.stringify({ ...base, crashUploadUrl, googleApiKey, googleOAuthClientId, googleOAuthClientSecret });
  const line = assertReleaseVersionMetadata(text(key), {
    crashUploadUrl: url,
    googleApiKey: key,
    googleOAuthClientId: oauthId,
    googleOAuthClientSecret: oauthSecret,
  });
  assert.equal(
    line,
    `zan-version.json carries crashUploadUrl (${url.length} characters), googleApiKey (39 characters), googleOAuthClientId (${oauthId.length} characters), and googleOAuthClientSecret (${oauthSecret.length} characters)`,
  );
  assert.equal(assertReleaseVersionMetadata(text(key)), line);
  const refused = (jsonText, expected, reason) => assert.throws(
    () => assertReleaseVersionMetadata(jsonText, expected),
    (err) => reason.test(err.message) && ![key, key.slice(0, 8), "xxxx", "example.com", "0123456789abcdef", oauthId, oauthSecret, "TestOnlySecret"].some((s) => err.message.includes(s)),
  );
  refused(JSON.stringify({ ...base, crashUploadUrl: url, googleOAuthClientId: oauthId, googleOAuthClientSecret: oauthSecret }), { googleApiKey: key }, /lacks googleApiKey \(secret ZAN_GOOGLE_API_KEY\)$/);
  refused(JSON.stringify({ ...base, googleApiKey: key, googleOAuthClientId: oauthId, googleOAuthClientSecret: oauthSecret }), { crashUploadUrl: url }, /lacks crashUploadUrl \(secret ZAN_SENTRY_MINIDUMP_URL\)$/);
  refused(JSON.stringify({ ...base, crashUploadUrl: url, googleApiKey: key, googleOAuthClientSecret: oauthSecret }), { googleOAuthClientId: oauthId }, /lacks googleOAuthClientId \(secret ZAN_GOOGLE_OAUTH_CLIENT_ID\)$/);
  refused(JSON.stringify({ ...base, crashUploadUrl: url, googleApiKey: key, googleOAuthClientId: oauthId }), { googleOAuthClientSecret: oauthSecret }, /lacks googleOAuthClientSecret \(secret ZAN_GOOGLE_OAUTH_CLIENT_SECRET\)$/);
  for (const bad of [` ${url}`, `${url}\n`, [url], 1, null, "", url.replace("https:", "http:"), url.replace("/minidump/", "/store/"), "not a url"]) {
    refused(text(key, bad), undefined, /has a crashUploadUrl that is not a release's minidump upload URL$/);
  }
  refused(text(key, url.replace("o1.", "o2.")), { crashUploadUrl: url }, /has a crashUploadUrl other than the one packaged$/);

  const sentry = "https://o1.ingest.us.sentry.io/api/2/minidump/?sentry_key=0123456789abcdef";
  for (const ok of [sentry, url, sentry.replace("sentry.io/", "sentry.io./"), ""]) assert.equal(validateReleaseCrashUploadUrl(ok), ok);
  for (const bad of [
    "http://127.0.0.1:8080/minidump/", "http://localhost/minidump/", "https://localhost/minidump/", "https://127.0.0.1/minidump/",
    "https://[::1]/minidump/", "https://app.localhost/minidump/", "https://0.0.0.0/minidump/", "https://localhost./minidump/",
    sentry.replace("?sentry_key=0123456789abcdef", ""), sentry.replace("0123456789abcdef", ""), sentry.replace("/api/2/", "/"),
    "https://sentry.io/minidump/?sentry_key=0123456789abcdef", sentry.replace("0123456789abcdef", "%20"),
  ]) {
    assert.throws(() => validateReleaseCrashUploadUrl(bad), (err) => /for a release candidate/.test(err.message) && !err.message.includes("0123456789abcdef"), bad);
    refused(text(key, bad), undefined, /has a crashUploadUrl that is not a release's minidump upload URL$/);
  }
  for (const bad of [` ${key}`, `${key}\n`, [key], { key }, 39, null, "", notAIza]) refused(text(bad), undefined, /has a googleApiKey the engine would ignore$/);
  refused(text(other), { googleApiKey: key }, /has a googleApiKey other than the one packaged$/);
  for (const badId of [` ${oauthId}`, `${oauthId}\n`, [oauthId], 1, null, "", "not-an-id"]) {
    refused(text(key, url, badId), undefined, /has a googleOAuthClientId that is not a Google OAuth client ID$/);
  }
  refused(text(key, url, otherOAuthId), { googleOAuthClientId: oauthId }, /has a googleOAuthClientId other than the one packaged$/);
  for (const badSecret of [` ${oauthSecret}`, `${oauthSecret}\n`, [oauthSecret], 1, null, "", "too-short"]) {
    refused(text(key, url, oauthId, badSecret), undefined, /has a googleOAuthClientSecret that is not a valid Google OAuth client secret$/);
  }
  refused(text(key, url, oauthId, otherOAuthSecret), { googleOAuthClientSecret: oauthSecret }, /has a googleOAuthClientSecret other than the one packaged$/);
  for (const broken of [text(key).replace(`"${key}"`, `${key}"`), text(key).slice(0, -1), "", "null"]) refused(broken, { googleApiKey: key }, /is not valid JSON$|lacks crashUploadUrl/);

  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-release-config-"));
  try {
    const archive = (name, inner, json) => {
      const root = fs.mkdtempSync(path.join(tmp, "tree-"));
      fs.mkdirSync(path.dirname(path.join(root, inner)), { recursive: true });
      if (json !== null) fs.writeFileSync(path.join(root, inner), json);
      const out = path.join(tmp, name);
      fs.rmSync(out, { force: true });
      if (name.endsWith(".zip")) execFileSync("zip", ["-qr", out, inner.split("/")[0]], { cwd: root });
      else execFileSync("tar", ["-czf", out, "-C", root, inner.split("/")[0]]);
      return out;
    };
    for (const [name, inner] of [["Zan-0.5.25-darwin-arm64.tar.gz", "Zan.app/Contents/Resources/zan-version.json"], ["Zan-0.5.25-win32-x64.zip", "Zan/zan-version.json"]]) {
      assert.equal(assertReleaseArchive(archive(name, inner, text(key))), line, name);
      assert.throws(() => assertReleaseArchive(archive(name, inner, JSON.stringify(base))), /lacks crashUploadUrl/, name);
      assert.throws(() => assertReleaseArchive(archive(name, inner, JSON.stringify({ ...base, crashUploadUrl: url }))), /lacks googleApiKey/, name);
      assert.throws(() => assertReleaseArchive(archive(name, inner, JSON.stringify({ ...base, crashUploadUrl: url, googleApiKey: key }))), /lacks googleOAuthClientId/, name);
      assert.throws(() => assertReleaseArchive(archive(name, inner, JSON.stringify({ ...base, crashUploadUrl: url, googleApiKey: key, googleOAuthClientId: oauthId }))), /lacks googleOAuthClientSecret/, name);
      assert.throws(() => assertReleaseArchive(archive(name, inner, text(notAIza))), /the engine would ignore/, name);
      assert.throws(() => assertReleaseArchive(archive(name, inner, null)), /Could not read zan-version\.json from /, name);
      const good = spawnSync(process.execPath, [path.join(scriptDir, "version-metadata.mjs"), "--check-archives", archive(name, inner, text(key))], { encoding: "utf8" });
      assert.equal(good.status, 0, good.stderr); assert.equal(good.stdout, `${name}: ${line}\n`);
      const bad = spawnSync(process.execPath, [path.join(scriptDir, "version-metadata.mjs"), "--check-archives", archive(name, inner, JSON.stringify(base))], { encoding: "utf8" });
      assert.equal(bad.status, 1, name); assert.match(bad.stderr, /^::error::.*lacks crashUploadUrl/, name);
    }
    assert.throws(() => assertReleaseArchive(path.join(tmp, "Zan-0.5.25-darwin-arm64.dmg")), /Not a Zan tar\.gz or zip/);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }

  for (const script of process.platform === "darwin" ? ["package-win.mjs", "package-mac.mjs"] : ["package-win.mjs"]) {
    const run = (env, extraArgs = []) => {
      const mergedEnv = {
        PATH: process.env.PATH,
        ZAN_REQUIRE_RELEASE_CONFIG: "1",
        ZAN_SENTRY_MINIDUMP_URL: url,
        ZAN_GOOGLE_API_KEY: key,
        ZAN_GOOGLE_OAUTH_CLIENT_ID: oauthId,
        ZAN_GOOGLE_OAUTH_CLIENT_SECRET: oauthSecret,
        ...env,
      };
      const res = spawnSync(process.execPath, [path.join(scriptDir, script), "--skip-build", ...extraArgs], {
        encoding: "utf8",
        env: mergedEnv,
      });
      return { res, mergedEnv };
    };
    for (const [env, re, extraArgs = []] of [
      [{ ZAN_SENTRY_MINIDUMP_URL: "" }, /a release candidate needs the crash upload URL/],
      [{ ZAN_SENTRY_MINIDUMP_URL: "http://127.0.0.1:8080/minidump/" }, /Invalid crash upload URL for a release candidate/],
      [{ ZAN_GOOGLE_API_KEY: "" }, /a release candidate needs the Google API key/],
      [{ ZAN_GOOGLE_API_KEY: "not-a-key" }, /expected AIza.*got 9 characters/],
      [{ ZAN_GOOGLE_API_KEY: notAIza }, /expected AIza.*got 39 characters/],
      [{ ZAN_GOOGLE_OAUTH_CLIENT_ID: "" }, /a release candidate needs the Google OAuth client ID/],
      [{ ZAN_GOOGLE_OAUTH_CLIENT_ID: "bad-oauth-id" }, /Invalid Google OAuth client ID/],
      [{ ZAN_GOOGLE_OAUTH_CLIENT_SECRET: "" }, /a release candidate needs the Google OAuth client secret/],
      [{ ZAN_GOOGLE_OAUTH_CLIENT_SECRET: "short" }, /Invalid Google OAuth client secret/],
      [{ ZAN_REQUIRE_RELEASE_CONFIG: "", ZAN_GOOGLE_OAUTH_CLIENT_SECRET: "" }, /requires both ZAN_GOOGLE_OAUTH_CLIENT_ID and ZAN_GOOGLE_OAUTH_CLIENT_SECRET/],
      [
        { ZAN_GOOGLE_OAUTH_CLIENT_ID: "", ZAN_GOOGLE_OAUTH_CLIENT_SECRET: "" },
        /a release candidate needs the Google OAuth client ID/,
        ["--google-oauth-client-id", oauthId, "--google-oauth-client-secret", oauthSecret],
      ],
    ]) {
      const { res: r, mergedEnv } = run(env, extraArgs);
      assert.equal(r.status, 1, script);
      assert.match(r.stderr, re, script);
      const out = `${r.stdout}${r.stderr}`;
      for (const secretVal of [
        mergedEnv.ZAN_SENTRY_MINIDUMP_URL,
        mergedEnv.ZAN_GOOGLE_API_KEY,
        mergedEnv.ZAN_GOOGLE_OAUTH_CLIENT_ID,
        mergedEnv.ZAN_GOOGLE_OAUTH_CLIENT_SECRET,
        oauthId,
        oauthSecret,
      ]) {
        if (secretVal) assert.equal(out.includes(secretVal), false, `${script} leaked secret value`);
      }
    }
  }
  for (const script of ["package-win.mjs", "package-mac.mjs"]) {
    const src = fs.readFileSync(path.join(scriptDir, script), "utf8");
    assert.equal(src.includes('"--google-api-key"'), false, script);
    const written = src.indexOf("fs.writeFileSync(versionMetaPath,");
    assert.ok(written >= 0 && src.indexOf("assertReleaseVersionMetadata(", written) > written);
    for (const name of ["ZAN_GOOGLE_API_KEY", "ZAN_GOOGLE_API_KEY_SECRET", "ZAN_SENTRY_MINIDUMP_URL", "ZAN_SENTRY_MINIDUMP_URL_SECRET"]) {
      const m = new RegExp(`^\\s*delete process\\.env\\.${name};$`, "m").exec(src);
      assert.ok(m && m.index < written, `${script} must scrub ${name}`);
    }
  }
});

test("release.yml gates crash/Google secrets, checks archives and uploads symbols before R2 publish, and disables crash upload in tests", () => {
  const yml = fs.readFileSync(path.join(rootDir, ".github/workflows/release.yml"), "utf8");
  const browserDesktopsYml = fs.readFileSync(path.join(rootDir, ".github/workflows/browser-desktops.yml"), "utf8");
  const pubJob = yml.slice(yml.indexOf("\n  publish-release:\n"));
  assert.equal(/^\s+(?:ZAN_SENTRY_MINIDUMP_URL|ZAN_GOOGLE_API_KEY):/m.test(yml), false, "never expose raw secret env names");
  assert.equal(yml.includes("--crash-upload-url"), false, "pass crash URL via env, not CLI argv");
  const r2Idx = pubJob.indexOf("      - name: Publish R2 release artifacts");
  const checkIdx = pubJob.indexOf("node scripts/release/version-metadata.mjs --check-archives");
  const symIdx = pubJob.indexOf("      - name: Upload debug symbols to Sentry\n");
  assert.ok(checkIdx >= 0 && checkIdx < r2Idx, "check packaged key before R2 publish");
  assert.ok(symIdx >= 0 && symIdx < r2Idx, "upload debug symbols before R2 publish");
  assert.ok(yml.includes('ZAN_DISABLE_CRASH_UPLOAD: "1"') && browserDesktopsYml.includes('ZAN_DISABLE_CRASH_UPLOAD: "1"'));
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
  else if (/\\.dSYM\\/Contents\\/Resources\\/DWARF\\/[^/]+$/.test(p) || /\\.(pdb|dll|exe)$/.test(p)) found.push({ name: e.name, debugId: fs.readFileSync(p, "utf8").trim() });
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

    const buildWinZip = (destZip, entries) => {
      const stage = path.join(path.dirname(destZip), "_zip_stage");
      fs.mkdirSync(stage, { recursive: true });
      for (const [rel, body] of Object.entries(entries)) {
        const target = path.join(stage, rel);
        fs.mkdirSync(path.dirname(target), { recursive: true });
        fs.writeFileSync(target, body);
      }
      const r = spawnSync("zip", ["-q", "-r", destZip, ...Object.keys(entries)], { cwd: stage, encoding: "utf8" });
      assert.equal(r.status, 0, r.stderr || r.stdout);
    };
    const defaultWinZipEntries = {
      "Zan/chrome.dll": "44444444-4444-3444-8444-444444444444",
      "Zan/chrome.exe": "55555555-5555-3555-8555-555555555555",
      "Zan/chrome_elf.dll": "66666666-6666-3666-8666-666666666666",
    };

    let n = 0;
    const go = ({ artifacts = [mac], fixture = "good", sentry = "ok", gh = "ok", env = {}, winZipEntries = defaultWinZipEntries } = {}) => {
      const runnerTemp = path.join(tmp, `runner-${++n}`);
      const workDir = path.join(runnerTemp, "work");
      fs.mkdirSync(path.join(workDir, "scripts", "release"), { recursive: true });
      fs.copyFileSync(
        path.join(rootDir, "scripts", "release", "upload-symbols.mjs"),
        path.join(workDir, "scripts", "release", "upload-symbols.mjs"),
      );
      if (winZipEntries !== null) {
        const assetsDir = path.join(workDir, "release-assets");
        fs.mkdirSync(assetsDir, { recursive: true });
        buildWinZip(path.join(assetsDir, "Zan-0.5.25-win32-x64.zip"), winZipEntries);
      }
      const log = path.join(runnerTemp, "calls.log");
      fs.writeFileSync(log, "");
      const stepFile = path.join(runnerTemp, "step.sh");
      fs.writeFileSync(stepFile, script);
      const res = spawnSync("bash", ["--noprofile", "--norc", "-eo", "pipefail", stepFile], {
        cwd: workDir,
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
        scanOf(r, "darwin-arm64", "--type dsym"), uploadOf(r, "darwin-arm64", "--type dsym"),
        scanOf(r, "win32-x64", "--type pdb --type pe"), uploadOf(r, "win32-x64", "--type pdb --type pe"), ...release,
      ], sentry);
      assert.match(r.out, /INFO: no separate symbol artifact zan-debug-symbols-win32-x64-a2 in run 77/);
      assert.match(r.out, /darwin-arm64: Sentry holds 2 debug file\(s\): 11111111-1111-3111-8111-111111111111, 22222222-2222-3222-8222-222222222222/);
      assert.match(r.out, /win32-x64: Sentry holds 3 debug file\(s\): /);
    }
    {
      const r = go({ artifacts: [mac, win, "zan-debug-symbols-darwin-arm64-a1"] });
      assert.equal(r.status, 0, r.out);
      assert.deepEqual(r.calls, [
        listing, download(r, mac, "darwin-arm64"), download(r, win, "win32-x64"),
        scanOf(r, "darwin-arm64", "--type dsym"), uploadOf(r, "darwin-arm64", "--type dsym"),
        scanOf(r, "win32-x64", "--type pdb --type pe"), uploadOf(r, "win32-x64", "--type pdb --type pe"), ...release,
      ]);
      assert.match(r.out, /win32-x64: Sentry holds 4 debug file\(s\): /);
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
    fails("missing Windows release zip", { winZipEntries: null }, { reason: /::error::missing Windows release zip release-assets\/Zan-0\.5\.25-win32-x64\.zip/, uploads: 0 });
    fails("Windows release zip missing chrome_elf.dll", { winZipEntries: { "Zan/chrome.dll": "4444", "Zan/chrome.exe": "5555" } }, { reason: /chrome_elf\.dll/, uploads: 0 });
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

test("uploadSymbols enforces required Windows PE basenames + debugId receipts (cannot be masked by partial scan or same-debugId PDBs)", () => {
  const makeRunner = (responses) => {
    const calls = [];
    const run = (cli, args) => {
      calls.push({ cli, args });
      const next = responses.shift();
      if (!next) throw new Error(`Unexpected CLI call: ${cli} ${args.join(" ")}`);
      return { status: 0, stdout: JSON.stringify(next.json), error: null, ...next };
    };
    return { calls, run };
  };

  // Passing: all 3 required PEs + optional PDB scanned and reported state === "ok" by exact (name, debugId).
  {
    const { calls, run } = makeRunner([
      {
        json: {
          files: [
            { name: "chrome.dll", debugId: "pe-dll" },
            { name: "chrome.exe", debugId: "pe-exe" },
            { name: "chrome_elf.dll", debugId: "pe-elf" },
            { name: "chrome.dll.pdb", debugId: "pe-dll" },
          ],
        },
      },
      {
        json: {
          uploaded: true,
          files: [
            { name: "chrome.dll", debugId: "pe-dll", state: "ok" },
            { name: "chrome.exe", debugId: "pe-exe", state: "ok" },
            { name: "chrome_elf.dll", debugId: "pe-elf", state: "ok" },
            { name: "chrome.dll.pdb", debugId: "pe-dll", state: "ok" },
          ],
        },
      },
    ]);
    const res = uploadSymbols({ cli: "/bin/sentry-cli", platform: "win32-x64", dir: "/tmp/win-syms", run, log: () => {} });
    assert.deepEqual(res, { platform: "win32-x64", debugIds: ["pe-dll", "pe-exe", "pe-elf"] });
    assert.equal(calls.length, 2);
  }

  // Counterexample 1: partial scan (only 1 PE scanned) fails before upload.
  {
    const { calls, run } = makeRunner([{ json: { files: [{ name: "chrome.exe", debugId: "pe-exe" }] } }]);
    assert.throws(
      () => uploadSymbols({ cli: "/bin/sentry-cli", platform: "win32-x64", dir: "/tmp/win-partial", run, log: () => {} }),
      /Missing required win32-x64 debug symbol file\(s\).*chrome\.dll.*chrome_elf\.dll/,
    );
    assert.equal(calls.length, 1);
  }

  // Counterexample 2: 3 PDBs only (no PEs) fails before upload.
  {
    const { calls, run } = makeRunner([
      {
        json: {
          files: [
            { name: "chrome.dll.pdb", debugId: "pe-dll" },
            { name: "chrome.exe.pdb", debugId: "pe-exe" },
            { name: "chrome_elf.dll.pdb", debugId: "pe-elf" },
          ],
        },
      },
    ]);
    assert.throws(
      () => uploadSymbols({ cli: "/bin/sentry-cli", platform: "win32-x64", dir: "/tmp/win-pdb-only", run, log: () => {} }),
      /Missing required win32-x64 debug symbol file\(s\).*chrome\.dll.*chrome\.exe.*chrome_elf\.dll/,
    );
    assert.equal(calls.length, 1);
  }

  // Counterexample 3a: all 3 PDBs return "ok" with the same debugIds, but chrome.dll PE receipt is omitted -> fails!
  {
    const { run } = makeRunner([
      {
        json: {
          files: [
            { name: "chrome.dll", debugId: "pe-dll" },
            { name: "chrome.exe", debugId: "pe-exe" },
            { name: "chrome_elf.dll", debugId: "pe-elf" },
            { name: "chrome.dll.pdb", debugId: "pe-dll" },
            { name: "chrome.exe.pdb", debugId: "pe-exe" },
            { name: "chrome_elf.dll.pdb", debugId: "pe-elf" },
          ],
        },
      },
      {
        json: {
          uploaded: true,
          files: [
            { name: "chrome.exe", debugId: "pe-exe", state: "ok" },
            { name: "chrome_elf.dll", debugId: "pe-elf", state: "ok" },
            { name: "chrome.dll.pdb", debugId: "pe-dll", state: "ok" },
            { name: "chrome.exe.pdb", debugId: "pe-exe", state: "ok" },
            { name: "chrome_elf.dll.pdb", debugId: "pe-elf", state: "ok" },
          ],
        },
      },
    ]);
    assert.throws(
      () => uploadSymbols({ cli: "/bin/sentry-cli", platform: "win32-x64", dir: "/tmp/win-syms", run, log: () => {} }),
      /chrome\.dll \(pe-dll\): not reported/,
    );
  }

  // Counterexample 3b: chrome.dll.pdb is "ok" with same debugId, but chrome.dll PE is "error" -> fails!
  {
    const { run } = makeRunner([
      {
        json: {
          files: [
            { name: "chrome.dll", debugId: "pe-dll" },
            { name: "chrome.exe", debugId: "pe-exe" },
            { name: "chrome_elf.dll", debugId: "pe-elf" },
            { name: "chrome.dll.pdb", debugId: "pe-dll" },
          ],
        },
      },
      {
        json: {
          uploaded: true,
          files: [
            { name: "chrome.dll", debugId: "pe-dll", state: "error" },
            { name: "chrome.exe", debugId: "pe-exe", state: "ok" },
            { name: "chrome_elf.dll", debugId: "pe-elf", state: "ok" },
            { name: "chrome.dll.pdb", debugId: "pe-dll", state: "ok" },
          ],
        },
      },
    ]);
    assert.throws(
      () => uploadSymbols({ cli: "/bin/sentry-cli", platform: "win32-x64", dir: "/tmp/win-syms", run, log: () => {} }),
      /chrome\.dll \(pe-dll\): error/,
    );
  }

  // Counterexample 3c: all 3 PEs return "ok", but scanned chrome.dll.pdb sharing pe-dll is omitted -> fails!
  {
    const { run } = makeRunner([
      {
        json: {
          files: [
            { name: "chrome.dll", debugId: "pe-dll" },
            { name: "chrome.exe", debugId: "pe-exe" },
            { name: "chrome_elf.dll", debugId: "pe-elf" },
            { name: "chrome.dll.pdb", debugId: "pe-dll" },
          ],
        },
      },
      {
        json: {
          uploaded: true,
          files: [
            { name: "chrome.dll", debugId: "pe-dll", state: "ok" },
            { name: "chrome.exe", debugId: "pe-exe", state: "ok" },
            { name: "chrome_elf.dll", debugId: "pe-elf", state: "ok" },
          ],
        },
      },
    ]);
    assert.throws(
      () => uploadSymbols({ cli: "/bin/sentry-cli", platform: "win32-x64", dir: "/tmp/win-syms", run, log: () => {} }),
      /chrome\.dll\.pdb \(pe-dll\): not reported/,
    );
  }

  // Counterexample 3d: scan contains an extra entry without a valid name (even with same debugId) -> fails before upload!
  {
    const { calls, run } = makeRunner([
      {
        json: {
          files: [
            { name: "chrome.dll", debugId: "pe-dll" },
            { name: "chrome.exe", debugId: "pe-exe" },
            { name: "chrome_elf.dll", debugId: "pe-elf" },
            { debugId: "pe-dll" },
          ],
        },
      },
    ]);
    assert.throws(
      () => uploadSymbols({ cli: "/bin/sentry-cli", platform: "win32-x64", dir: "/tmp/win-syms", run, log: () => {} }),
      /without a valid name/,
    );
    assert.equal(calls.length, 1);
  }

  // Counterexample 3e: non-string state ["ok"] (which String() would coerce to "ok") -> fails!
  {
    const { run } = makeRunner([
      {
        json: {
          files: [
            { name: "chrome.dll", debugId: "pe-dll" },
            { name: "chrome.exe", debugId: "pe-exe" },
            { name: "chrome_elf.dll", debugId: "pe-elf" },
            { name: "chrome.dll.pdb", debugId: "pe-dll" },
          ],
        },
      },
      {
        json: {
          uploaded: true,
          files: [
            { name: "chrome.dll", debugId: "pe-dll", state: "ok" },
            { name: "chrome.exe", debugId: "pe-exe", state: "ok" },
            { name: "chrome_elf.dll", debugId: "pe-elf", state: "ok" },
            { name: "chrome.dll.pdb", debugId: "pe-dll", state: ["ok"] },
          ],
        },
      },
    ]);
    assert.throws(
      () => uploadSymbols({ cli: "/bin/sentry-cli", platform: "win32-x64", dir: "/tmp/win-syms", run, log: () => {} }),
      /chrome\.dll\.pdb \(pe-dll\): \["ok"\]/,
    );
  }

  // Empty win32-x64 directory and unknown platform still fail closed.
  {
    const { run } = makeRunner([{ json: { files: [] } }]);
    assert.throws(
      () => uploadSymbols({ cli: "/bin/sentry-cli", platform: "win32-x64", dir: "/tmp/empty", run, log: () => {} }),
      /No win32-x64 debug symbols recognised/,
    );
    assert.throws(
      () => uploadSymbols({ cli: "/bin/sentry-cli", platform: "linux-x64", dir: "/tmp/x", run, log: () => {} }),
      /Unknown symbol platform/,
    );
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
      put(app, "Contents/MacOS/zan-sync", macho("7B312490-4F2A-4D8C-9E61-5A82C3D1F402"));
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
      `${fw}/Chromium Framework`, `${fw}/Helpers/chrome_crashpad_handler`, "Contents/MacOS/Chromium", "Contents/MacOS/zan-setup-ui", "Contents/MacOS/zan-sync", "Contents/MacOS/zan-updater",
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
    for (const stray of ["Contents/MacOS/zan-updater-helper", "Contents/MacOS/zan-sync-helper", "Contents/Resources/Contents/MacOS/Chromium",
      "Contents/MacOS/Chromium Helper", "Contents/Frameworks/Chromium Framework.framework.bak/x"]) {
      refused(build(`app-stray-${stray.replace(/[^a-z]/gi, "")}`, { extra: [[stray, macho(U.other)]] }), good, [`${stray}: no dSYM with its UUID ${U.other}`]);
    }
    // Other letter case likewise (asked of the list itself: the disk these tests run on may fold case).
    const listed = (rel) => MAC_SYMBOLS_NOT_FROM_PACKAGING.some(([re]) => re.test(rel));
    for (const rel of ["Contents/MacOS/zan-updater", "Contents/MacOS/zan-sync", "Contents/MacOS/zan-setup-ui", "Contents/MacOS/Chromium", `${fw}/Chromium Framework`]) assert.equal(listed(rel), true, rel);
    for (const rel of ["Contents/MacOS/Zan-Updater", "Contents/MacOS/Zan-Sync", "contents/macos/zan-setup-ui", "Contents/MacOS/chromium", "Contents/Frameworks/chromium framework.framework/x",
      "Contents/MacOS/ZanLauncher", "Contents/Frameworks/libzan_remote.dylib"]) assert.equal(listed(rel), false, rel);
    refused(build("app-no-uuid", { extra: [["Contents/Resources/helper", macho(U.other, { withUuid: false })]] }), good, ["Contents/Resources/helper: no arm64 LC_UUID"]);
    // Nothing of Zan's own to check is a broken app, not a pass.
    const hostOnly = path.join(tmp, "host-only", "Zan.app");
    put(hostOnly, "Contents/MacOS/Chromium", macho(U.host));
    assert.throws(() => assertMacSymbolsMatchApp({ appPath: hostOnly, dsymDir: good }), /No binary of Zan's own found/);

    // package-mac.mjs runs assertMacSymbolsMatchApp on the signed app whenever it was given a symbol directory.
    const src = fs.readFileSync(path.join(scriptDir, "package-mac.mjs"), "utf8");
    const signed = src.indexOf('run("codesign", ["--verify", "--deep", "--strict", appPath])');
    const call = src.indexOf("assertMacSymbolsMatchApp(", signed);
    assert.ok(signed >= 0 && call > signed, "the symbol check must run on the signed app");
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

test("e2e-real-engine.mjs buildLaunchArgs enables D3D11 WARP on win32 only", () => {
  const winArgs = buildLaunchArgs("C:\\zan-prof", 9222, "http://127.0.0.1/?page=home", { platform: "win32" });
  assert.equal(winArgs.includes("--use-angle=d3d11-warp"), true);
  assert.equal(winArgs.includes("--ignore-gpu-blocklist"), true);
  assert.equal(winArgs.includes("--use-mock-keychain"), false);
  assertZeroZanUiSwitches(winArgs);

  const macArgs = buildLaunchArgs("/tmp/zan-prof", 9222, "http://127.0.0.1/?page=home", { platform: "darwin" });
  assert.equal(macArgs.includes("--use-angle=d3d11-warp"), false);
  assert.equal(macArgs.includes("--ignore-gpu-blocklist"), false);
  assert.equal(macArgs.includes("--use-mock-keychain"), true);
  assertZeroZanUiSwitches(macArgs);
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
    // package-mac.mjs wires both resolveMacHelperEntitlements and fail-closed verifySignedMacHelpersDir.
    const pkgMac = fs.readFileSync(path.join(scriptDir, "package-mac.mjs"), "utf8");
    assert.match(pkgMac, /codesignTarget\(full, \{ entitlements: resolveMacHelperEntitlements\(entry\) \}\)/);
    assert.match(pkgMac, /^\s+verifySignedMacHelpersDir\(signedHelpersDir,/m);
    assert.ok(!/if\s*\(\s*signedHelpersDir\b/.test(pkgMac), "package-mac.mjs must not wrap verifySignedMacHelpersDir in a fail-open guard");
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});
