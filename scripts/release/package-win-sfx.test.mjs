import test from "node:test";
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { packWinSfx } from "./package-win-sfx.mjs";
import { CREDENTIAL_ENV_KEYS } from "./sign-win.mjs";
import { buildWinPionExe } from "./win-pion-build.mjs";

// These build the real Pion stub and packer: Windows with pionc (the Windows updater CI job).
const skip = process.platform !== "win32" || !process.env.PIONC ? "needs Windows and PIONC" : false;
function writeTestPe(filePath, size) {
  const buf = Buffer.alloc(size, 0x5a);
  buf.fill(0, 0, 0x200);
  buf.writeUInt16LE(0x5a4d, 0);
  buf.writeUInt32LE(0x80, 0x3c);
  buf.writeUInt32LE(0x4550, 0x80);
  buf.writeUInt16LE(240, 0x80 + 20);
  buf.writeUInt16LE(0x20b, 0x80 + 24);
  buf.writeUInt32LE(16, 0x80 + 24 + 108);
  fs.writeFileSync(filePath, buf);
  return filePath;
}

function certificateTable(buf) {
  const opt = buf.readUInt32LE(0x3c) + 24;
  const entry = opt + (buf.readUInt16LE(opt) === 0x20b ? 112 : 96) + 4 * 8;
  return { entry, offset: buf.readUInt32LE(entry), size: buf.readUInt32LE(entry + 4) };
}

// Does to a PE file's layout what Jsign and signtool do: zero padding to an 8-byte boundary, one
// WIN_CERTIFICATE record, and the Certificate Table entry pointing at it. Returns the padding.
function appendCertificateTable(filePath) {
  const image = fs.readFileSync(filePath);
  const pad = Buffer.alloc((8 - (image.length % 8)) % 8);
  const cert = Buffer.alloc(1016, 0x53);
  cert.writeUInt32LE(cert.length, 0);
  cert.writeUInt16LE(0x0200, 4);
  cert.writeUInt16LE(0x0002, 6);
  const { entry } = certificateTable(image);
  image.writeUInt32LE(image.length + pad.length, entry);
  image.writeUInt32LE(cert.length, entry + 4);
  fs.writeFileSync(filePath, Buffer.concat([image, pad, cert]));
  return pad.length;
}

// Runs fn(tmp, src, uiExe) with a staged payload and a UI binary, and without Certum credentials in the
// environment: packWinSfx starts nothing while one is there, and nothing here signs with Certum.
async function withSfxInputs(fn) {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-win-sfx-test-"));
  const savedEnv = Object.fromEntries(CREDENTIAL_ENV_KEYS.map((key) => [key, process.env[key]]));
  for (const key of CREDENTIAL_ENV_KEYS) delete process.env[key];
  try {
    const src = path.join(tmp, "stage");
    fs.mkdirSync(path.join(src, "locales"), { recursive: true });
    fs.writeFileSync(path.join(src, "chrome.exe"), "fake-chromium");
    fs.writeFileSync(path.join(src, "ZanLauncher.exe"), "fake-launcher");
    fs.writeFileSync(path.join(src, "locales", "en-US.pak"), Buffer.alloc(70000, 0x61));
    await fn(tmp, src, writeTestPe(path.join(tmp, "zan-setup-ui.exe"), 4099));
  } finally {
    for (const key of CREDENTIAL_ENV_KEYS) {
      if (savedEnv[key] !== undefined) process.env[key] = savedEnv[key];
    }
    fs.rmSync(tmp, { recursive: true, force: true });
  }
}

test("packWinSfx without signing gives, byte for byte, the installer the packer builds from the same input", { skip }, () =>
  withSfxInputs(async (tmp, src, uiExe) => {
    // What package-win-sfx.mjs does unsigned: this stub, and the packer with these five arguments.
    // Not "reference-zan-setup.exe": on Windows that is the installer's own name below, which would overwrite it.
    const stub = path.join(tmp, "reference-stub.exe");
    buildWinPionExe({ pkg: "setup", out: stub, version: "1.2.3" });
    const tool = path.join(tmp, "zan-release-tool.exe");
    buildWinPionExe({ pkg: ".", out: tool, version: "1.2.3" });
    const reference = path.join(tmp, "reference-Zan-Setup.exe");
    execFileSync(tool, ["setup-pack", "--stub", stub, "--src", src, "--version", "1.2.3", "--out", reference, "--ui", uiExe], { stdio: "inherit" });

    const outPath = path.join(tmp, "Zan-Setup-1.2.3-win32-x64.exe");
    // The same two binaries: two Windows links of one package differ in bytes (seen on the runner), and
    // what is compared here is the packing.
    const built = [];
    const reuse = ({ pkg, out }) => {
      built.push(pkg);
      fs.copyFileSync(pkg === "." ? tool : stub, out);
    };
    await packWinSfx({ src, version: "1.2.3", outPath, uiExe, tools: { buildWinPionExe: reuse } });
    assert.deepEqual(built, ["setup", "."], "the user Setup stub and the release tool");

    const got = fs.readFileSync(outPath);
    const want = fs.readFileSync(reference);
    assert.equal(got.length, want.length, "an unsigned installer must not grow: nothing is added to its payload");
    assert.ok(got.equals(want), "an unsigned installer is byte-identical to the one built before signing existed");
    assert.equal(got.toString("latin1", got.length - 144, got.length - 136), "ZANSFX02", "the trailer ends the file");
    assert.ok(got.subarray(0, fs.statSync(stub).size).equals(fs.readFileSync(stub)), "the installer starts with the unmodified stub, which is what gets installed as Uninstall.exe");
  }));

test("packWinSfx: the real stub's reader finds the ZANSFX02 trailer in front of a signature, and refuses a signed installer whose Uninstall.exe is not", { skip }, () =>
  withSfxInputs(async (tmp, src, uiExe) => {
    const signed = [];
    const signer = {
      enabled: true,
      async signFiles(files) {
        for (const file of files) signed.push([path.basename(file), appendCertificateTable(file)]);
      },
    };

    const outPath = path.join(tmp, "Zan-Setup-1.2.3-win32-x64.exe");
    // Resolves only after `zan-setup-pack --verify --require-signature` read the signed file back with
    // installer.ReadTrailer and re-hashed the UI and the payload from the offsets it found.
    await packWinSfx({ src, version: "1.2.3", outPath, uiExe, signer });

    assert.deepEqual(signed.map(([name]) => name), ["Uninstall.exe", "zan-setup-ui.exe", path.basename(outPath)]);
    const installer = fs.readFileSync(outPath);
    const table = certificateTable(installer);
    assert.equal(table.offset + table.size, installer.length, "the certificate table ends the file");
    const pad = signed[2][1];
    const trailer = table.offset - pad - 144;
    assert.equal(installer.toString("latin1", trailer, trailer + 8), "ZANSFX02", "the trailer sits in front of the padding and the signature");
    assert.ok(installer.subarray(table.offset - pad, table.offset).every((b) => b === 0));
    assert.equal(installer.readUInt16LE(0), 0x5a4d);
    assert.deepEqual(certificateTable(fs.readFileSync(uiExe)).offset, 0, "the caller's UI build is not modified");

    // A signer that skips the uninstaller: the installer would be signed, its Uninstall.exe not.
    const partial = {
      enabled: true,
      async signFiles(files) {
        for (const file of files) if (path.basename(file) !== "Uninstall.exe") appendCertificateTable(file);
      },
    };
    const refusedOut = path.join(tmp, "Zan-Setup-refused.exe");
    await assert.rejects(packWinSfx({ src, version: "1.2.3", outPath: refusedOut, uiExe, signer: partial }), /--verify/);
    assert.ok(!fs.existsSync(refusedOut), "an installer that would install an unsigned Uninstall.exe is not kept");
  }));
