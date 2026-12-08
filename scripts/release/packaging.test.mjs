import test from "node:test";
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import crypto from "node:crypto";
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
  resolveHostEngineVersion,
} from "./native-host-check.mjs";
import { CdpClient } from "../../engine/scripts/e2e-cdp-client.mjs";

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

  assert.ok(pkgMac.includes("libzan_invar_shell.dylib"), "package-mac.mjs must embed libzan_invar_shell.dylib");
  assert.ok(pkgMac.includes("codesignTarget(invarDylibOut"), "package-mac.mjs must codesign libzan_invar_shell.dylib inside-out");
  assert.ok(pkgMac.includes("assertNativeGpuHost"), "package-mac.mjs must validate Stage 3C native GPU host marker");
  assert.ok(pkgWin.includes("zan_invar_shell.dll"), "package-win.mjs must embed zan_invar_shell.dll");
  assert.ok(pkgWin.includes("assertNativeGpuHost"), "package-win.mjs must validate Stage 3C native GPU host marker");
  assert.ok(!pkgWin.includes("--zan-shell-dir"), "package-win.mjs must not emit legacy --zan-shell-dir");
  assert.ok(pkgWin.includes("package-win-sfx.mjs"), "package-win.mjs must support ZANSFX02 installer packaging");
  assert.ok(releaseYml.includes("libzan_invar_shell.dylib"), "release.yml must package libzan_invar_shell.dylib");
  assert.ok(releaseYml.includes("zan_invar_shell.dll"), "release.yml must package zan_invar_shell.dll");
  assert.ok(!releaseYml.includes("zan-shell-public"), "release.yml must not upload/download legacy zan-shell-public");
  assert.ok(pubR2.includes("Native GPU release: omitting legacy Layer A shell archive"), "publish-r2-release.mjs must support shell-less native GPU releases");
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
  const applySrc = fs.readFileSync(path.join(rootDir, "engine/scripts/apply-patches.mjs"), "utf8");
  const patchedFiles = [...applySrc.matchAll(/patchFile\(\s*"([^"]+)"/g)].map((m) => m[1]);
  assert.ok(!patchedFiles.includes("chrome/browser/ui/webui/chrome_web_ui_configs.cc"), "chrome_web_ui_configs.cc WebUI patch must be removed");
  assert.ok(!patchedFiles.includes("chrome/browser/ui/webui/BUILD.gn"), "chrome/browser/ui/webui/BUILD.gn WebUI patch must be removed");
  assert.ok(patchedFiles.length <= 24, `Expected <= 24 authorized upstream patches, got ${patchedFiles.length}`);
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
        `namespace base::debug { void Alias(const void*); }\n` +
          `namespace zan {\nextern const char kZanDefaultNativeGpuMarker[];\nbool IsShellEnabled();\n` +
          `${markerLine}\n${fnMatch[0]}\n}\n`,
      );
      execFileSync("clang++", ["-std=c++20", "-O2", "-c", probeCc, "-o", probeObj], { stdio: "pipe" });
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
        "--installer-format",
        "sfx",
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

test("pr-redlines.yml runs unconditionally with zero paths filter and check-pr-budget.sh --require-base fails loud", () => {
  const prRedlinesYml = fs.readFileSync(path.join(rootDir, ".github/workflows/pr-redlines.yml"), "utf8");
  assert.ok(!/^\s*paths\s*:/m.test(prRedlinesYml), "pr-redlines.yml must NOT have a paths: filter");
  assert.ok(prRedlinesYml.includes("check-pr-budget.sh --require-base"));

  if (process.platform === "win32") return;
  const res = spawnSync("bash", [path.join(rootDir, "ui/scripts/check-pr-budget.sh"), "--require-base", "refs/heads/nonexistent-stage3c-base"], {
    encoding: "utf8",
  });
  assert.notEqual(res.status, 0);
  assert.match(`${res.stdout}\n${res.stderr}`, /refusing to silently skip PR red-line diff checks/);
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

test("zan-launcher-mac.c skips legacy --zan-shell-dir when bundled zan-shell is absent and compiles cleanly on macOS", () => {
  const launcherC = fs.readFileSync(path.join(scriptDir, "zan-launcher-mac.c"), "utf8");
  assert.ok(
    launcherC.includes('!has_flag(argc, argv, "--zan-shell-dir") && file_exists(bundled_shell)'),
    "zan-launcher-mac.c must only inject --zan-shell-dir when bundled zan-shell exists",
  );
  if (process.platform === "darwin") {
    const tmpOut = path.join(os.tmpdir(), `zan-launcher-test-${process.pid}`);
    try {
      execFileSync("clang", ["-O2", "-Wall", "-Wextra", "-Werror", path.join(scriptDir, "zan-launcher-mac.c"), "-o", tmpOut], {
        stdio: "pipe",
      });
    } finally {
      fs.rmSync(tmpOut, { force: true });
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
