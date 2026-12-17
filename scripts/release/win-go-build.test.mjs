import test from "node:test";
import assert from "node:assert/strict";
import { execFile } from "node:child_process";
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";
import { promisify } from "node:util";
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
