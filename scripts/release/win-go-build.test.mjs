import test from "node:test";
import assert from "node:assert/strict";
import { execFile, execFileSync } from "node:child_process";
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import { promisify } from "node:util";
import { packWinSfx } from "./package-win-sfx.mjs";
import { CREDENTIAL_ENV_KEYS } from "./sign-win.mjs";
import { buildWinGoExe } from "./win-go-build.mjs";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const rootDir = path.resolve(scriptDir, "..", "..");
const helperUrl = pathToFileURL(path.join(scriptDir, "win-go-build.mjs")).href;

// Reads one VERSIONINFO string out of a PE file: UTF-16 key, NUL, padding, UTF-16 value.
function versionString(exe, key) {
  const buf = fs.readFileSync(exe);
  let p = buf.indexOf(Buffer.from(`${key}\0`, "utf16le"));
  assert.ok(p >= 0, `${path.basename(exe)} has no ${key}`);
  p += (key.length + 1) * 2;
  while (buf.readUInt16LE(p) === 0) p += 2;
  let end = p;
  while (buf.readUInt16LE(end) !== 0) end += 2;
  return buf.toString("utf16le", p, end);
}

function listSyso(dir) {
  return fs.readdirSync(dir, { recursive: true }).filter((f) => String(f).endsWith(".syso"));
}

test("buildWinGoExe: concurrent builds from one checkout stay isolated, deterministic, and never write to it", async () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-win-go-test-"));
  const updaterDir = path.join(rootDir, "updater");
  // Creating and deleting a file changes its directory's mtime, so this also catches write-then-clean-up.
  const pkgDirMtime = () => fs.statSync(path.join(updaterDir, "cmd", "zan-launcher")).mtimeMs;
  const mtimeBefore = pkgDirMtime();
  try {
    const build = (name, version) =>
      promisify(execFile)(process.execPath, [
        "--input-type=module",
        "-e",
        `import { buildWinGoExe } from ${JSON.stringify(helperUrl)};
         buildWinGoExe({ pkg: "./cmd/zan-launcher", out: process.argv[1], ldflags: "-H=windowsgui -s -w",
                         version: process.argv[2], description: "Zan", filename: "ZanLauncher.exe" });`,
        path.join(tmp, name),
        version,
      ]);
    // Two packaging runs of different versions plus a repeat, all overlapping.
    await Promise.all([build("a.exe", "1.2.3"), build("b.exe", "4.5.6-rc.1"), build("a2.exe", "1.2.3")]);

    assert.equal(versionString(path.join(tmp, "a.exe"), "FileVersion"), "1.2.3");
    assert.equal(versionString(path.join(tmp, "b.exe"), "FileVersion"), "4.5.6-rc.1");
    assert.equal(versionString(path.join(tmp, "b.exe"), "ProductVersion"), "4.5.6-rc.1");
    for (const exe of ["a.exe", "b.exe"]) {
      assert.equal(versionString(path.join(tmp, exe), "FileDescription"), "Zan");
      assert.equal(versionString(path.join(tmp, exe), "CompanyName"), "AFK-surf");
      assert.equal(versionString(path.join(tmp, exe), "OriginalFilename"), "ZanLauncher.exe");
    }
    const sha = (f) => crypto.createHash("sha256").update(fs.readFileSync(path.join(tmp, f))).digest("hex");
    assert.equal(sha("a.exe"), sha("a2.exe"), "same inputs must give byte-identical executables (tree hash, deltas)");
    assert.notEqual(sha("a.exe"), sha("b.exe"));
    assert.deepEqual(listSyso(updaterDir), [], "the checkout must never receive a resource object");
    assert.equal(pkgDirMtime(), mtimeBefore, "the package directory in the checkout must not be touched");
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

// A structurally valid, unsigned PE32+ file: enough for a signer (and zan-setup-pack) to find its headers.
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

test("packWinSfx without signing gives, byte for byte, the installer the packer has always built from the same input", () =>
  withSfxInputs(async (tmp, src, uiExe) => {
    // What package-win-sfx.mjs did before it could sign: this stub, and the packer with these five arguments.
    const stub = path.join(tmp, "reference-zan-setup.exe");
    buildWinGoExe({ pkg: "./cmd/zan-setup", out: stub, ldflags: "-H=windowsgui -s -w", version: "1.2.3", description: "Zan Setup", filename: "Zan-Setup.exe" });
    const reference = path.join(tmp, "reference-Zan-Setup.exe");
    execFileSync("go", ["run", "./cmd/zan-setup-pack", "--stub", stub, "--src", src, "--version", "1.2.3", "--out", reference, "--ui", uiExe], {
      cwd: path.join(rootDir, "updater"),
      stdio: "inherit",
    });

    const outPath = path.join(tmp, "Zan-Setup-1.2.3-win32-x64.exe");
    await packWinSfx({ src, version: "1.2.3", outPath, uiExe });

    const got = fs.readFileSync(outPath);
    const want = fs.readFileSync(reference);
    assert.equal(got.length, want.length, "an unsigned installer must not grow: nothing is added to its payload");
    assert.ok(got.equals(want), "an unsigned installer is byte-identical to the one built before signing existed");
    assert.equal(got.toString("latin1", got.length - 144, got.length - 136), "ZANSFX02", "the trailer ends the file");
    assert.ok(got.subarray(0, fs.statSync(stub).size).equals(fs.readFileSync(stub)), "the installer starts with the unmodified stub, which is what gets installed as Uninstall.exe");
  }));

test("packWinSfx: the real stub's reader finds the ZANSFX02 trailer in front of a signature, and refuses a signed installer whose Uninstall.exe is not", () =>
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
