import test from "node:test";
import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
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
    await packWinSfx({ src, version: "1.2.3", outPath, uiExe, tools: { buildWinPionExe: reuse, buildPionTool: reuse } });
    assert.deepEqual(built, ["setup", "."], "the user Setup stub and the release tool");

    // The packer and stub handed in (--packer, --stub) pack the very same installer, building nothing.
    const reusedOut = path.join(tmp, "Zan-Setup-1.2.3-reused.exe");
    const fail = () => assert.fail("nothing is built when both are handed in");
    await packWinSfx({ src, version: "1.2.3", outPath: reusedOut, uiExe, packerExe: tool, stubExe: stub, tools: { buildWinPionExe: fail, buildPionTool: fail } });
    assert.ok(fs.readFileSync(reusedOut).equals(fs.readFileSync(reference)), "a reused packer and stub give the same installer");
    assert.ok(fs.existsSync(tool) && fs.existsSync(stub), "the caller's packer and stub are left where they were");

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

// Stands in for the Pion builds and the packer, recording each step; the "installer" is a text file.
function fakePackTools(events) {
  const arg = (args, name) => args[args.indexOf(name) + 1];
  return {
    buildPionTool: ({ pkg, out, version }) => {
      events.push({ step: "build-packer", pkg, version });
      fs.writeFileSync(out, "packer");
    },
    buildWinPionExe: ({ pkg, out, version }) => {
      events.push({ step: "build-stub", pkg, version });
      fs.writeFileSync(out, "stub");
    },
    execFileSync: (cmd, rawArgs) => {
      const args = rawArgs.slice(1);
      if (args[0] === "--verify") {
        events.push({ step: "verify", packer: cmd, args });
        return;
      }
      events.push({ step: "pack", packer: cmd, stub: arg(args, "--stub"), args });
      fs.writeFileSync(arg(args, "--out"), "installer");
    },
  };
}

test("packWinSfx builds the packer with buildPionTool (in place, no version) and the stub with the release version", () =>
  withSfxInputs(async (tmp, src) => {
    const outPath = path.join(tmp, "Zan-Setup.exe");
    const events = [];
    await packWinSfx({ src, version: "1.2.3", outPath, tools: fakePackTools(events) });
    assert.deepEqual(events.map((e) => e.step), ["build-stub", "build-packer", "pack", "verify"]);
    const [stub, packer, pack, verify] = events;
    assert.deepEqual([stub.pkg, stub.version], ["setup", "1.2.3"]);
    assert.deepEqual([packer.pkg, packer.version], [".", undefined]);
    assert.match(path.basename(pack.packer), /^zan-release-tool(?:\.exe)?$/);
    assert.equal(verify.packer, pack.packer, "the installer is read back with the packer that packed it");
    assert.deepEqual(verify.args, ["--verify", outPath, "--version", "1.2.3"]);
    assert.ok(!fs.existsSync(path.dirname(pack.packer)), "the packer built here does not outlive the run");
  }));

test("packWinSfx --packer and --stub reuse the caller's binaries, and still pack and --verify", () =>
  withSfxInputs(async (tmp, src) => {
    const outPath = path.join(tmp, "Zan-Setup.exe");
    const packerExe = path.join(tmp, "prebuilt", "zan-release-tool.exe");
    const stubExe = path.join(tmp, "prebuilt", "zan-setup-1.2.3.exe");
    fs.mkdirSync(path.dirname(packerExe));
    fs.writeFileSync(packerExe, "prebuilt packer");
    fs.writeFileSync(stubExe, "prebuilt stub");

    const packerOnly = [];
    await packWinSfx({ src, version: "1.2.3", outPath, packerExe, tools: fakePackTools(packerOnly) });
    assert.deepEqual(packerOnly.map((e) => e.step), ["build-stub", "pack", "verify"]);
    assert.equal(packerOnly[1].packer, packerExe);
    assert.equal(packerOnly[2].packer, packerExe);

    const stubOnly = [];
    await packWinSfx({ src, version: "1.2.3", outPath, scope: "machine", stubExe, tools: fakePackTools(stubOnly) });
    assert.deepEqual(stubOnly.map((e) => e.step), ["build-packer", "pack", "verify"]);
    assert.equal(stubOnly[1].stub, stubExe);

    const both = [];
    await packWinSfx({ src, version: "1.2.3", outPath, packerExe, stubExe, tools: fakePackTools(both) });
    assert.deepEqual(both.map((e) => e.step), ["pack", "verify"]);
    assert.deepEqual(both[0].args, ["--stub", stubExe, "--src", src, "--version", "1.2.3", "--out", outPath]);
    assert.deepEqual(both[1].args, ["--verify", outPath, "--version", "1.2.3"]);
    assert.equal(fs.readFileSync(outPath, "utf8"), "installer");
    assert.equal(fs.readFileSync(packerExe, "utf8"), "prebuilt packer", "the caller's packer is left as it was");
    assert.equal(fs.readFileSync(stubExe, "utf8"), "prebuilt stub", "the caller's stub is left as it was");
  }));

test("packWinSfx refuses a --packer or --stub that is not a file before building or packing anything", () =>
  withSfxInputs(async (tmp, src) => {
    const outPath = path.join(tmp, "Zan-Setup.exe");
    const missing = path.join(tmp, "no-such-zan-release-tool.exe");
    const cases = [[{ packerExe: missing }, "--packer"], [{ stubExe: missing }, "--stub"], [{ stubExe: tmp }, "--stub"]];
    for (const [key, flag] of [["packerExe", "--packer"], ["stubExe", "--stub"]]) {
      // Given as nothing is not the same as not given.
      cases.push([{ [key]: "" }, flag], [{ [key]: null }, flag], [{ [key]: 0 }, flag]);
    }
    for (const [opts, flag] of cases) {
      fs.writeFileSync(outPath, "stale installer of an earlier run");
      const events = [];
      await assert.rejects(packWinSfx({ src, version: "1.2.3", outPath, ...opts, tools: fakePackTools(events) }), new RegExp(`${flag} .* is not a file`));
      assert.deepEqual(events, [], `${flag}: nothing is built, packed or verified`);
      assert.ok(!fs.existsSync(outPath), `${flag}: no installer of an earlier run is left at --out`);
    }

    // The same from the command line: exit 1 with the reason, and nothing left at --out.
    const env = { ...process.env };
    for (const key of CREDENTIAL_ENV_KEYS) delete env[key];
    const script = fileURLToPath(new URL("./package-win-sfx.mjs", import.meta.url));
    fs.writeFileSync(outPath, "stale installer of an earlier run");
    const res = spawnSync(process.execPath, [script, "--src", src, "--version", "1.2.3", "--out", outPath, "--packer", missing, "--skip-signing"], { env, encoding: "utf8" });
    assert.equal(res.status, 1, res.stderr);
    assert.match(res.stderr, /ERROR: packWinSfx: --packer .*no-such-zan-release-tool\.exe is not a file/);
    assert.ok(!fs.existsSync(outPath));

    // A --packer or --stub without a file: empty, last, or with the next option in its place (which is still
    // read, so the --out of an earlier run is cleared). Nothing is built: PIONC names nothing runnable.
    const base = ["--src", src, "--version", "1.2.3", "--skip-signing"];
    for (const flag of ["--packer", "--stub"]) {
      for (const argv of [
        [...base, "--out", outPath, flag, ""],
        [...base, "--out", outPath, flag],
        [...base, flag, "--out", outPath],
        [...base, flag, "", "--out", outPath],
      ]) {
        fs.writeFileSync(outPath, "stale installer of an earlier run");
        const cli = spawnSync(process.execPath, [script, ...argv], { env: { ...env, PIONC: path.join(tmp, "no-pionc") }, encoding: "utf8" });
        assert.equal(cli.status, 1, `${argv.join(" ")}: ${cli.stderr}`);
        assert.match(cli.stderr, new RegExp(`ERROR: ${flag} needs a file`), argv.join(" "));
        assert.doesNotMatch(`${cli.stdout}${cli.stderr}`, /Authenticode signing|Packed|Verified/, `${argv.join(" ")}: stopped before signing or packing`);
        assert.ok(!fs.existsSync(outPath), `${argv.join(" ")}: the --out of an earlier run is removed`);
      }
    }
  }));
