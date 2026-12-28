import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import os from "node:os";
import test from "node:test";
import { fileURLToPath } from "node:url";
import { compare, inventory, markdown } from "./verify-host-artifacts.mjs";

const script = fileURLToPath(new URL("./verify-host-artifacts.mjs", import.meta.url));
const MiB = 1024 ** 2;
const win = { platform: "win32-x64", profile: "default", role: "host" };
const mac = { ...win, platform: "darwin-arm64" };
const binary = (path, bytes = 8192) => ({ path, bytes, executable: true });
const inv = (id, files, compressedBytes = 100 * MiB) => ({ schema: 1, ...id, compressedBytes, files });
const core = ["chrome.exe", "chrome.dll", "chrome_elf.dll"].map(p => binary(p));
const baseline = inv(win, core);
function bundle(version, size, compressed) {
  const dir = "Contents/Frameworks/Chromium Framework.framework/Versions/" + version + "/";
  return inv(mac, [
    binary("Contents/MacOS/Chromium"), binary(dir + "Chromium Framework", size),
    ...["", " (Renderer)", " (GPU)", " (Alerts)"].map(s => "Chromium Helper" + s)
      .map(h => binary(dir + "Helpers/" + h + ".app/Contents/MacOS/" + h)),
    { path: "Resources/data", bytes: 200 * MiB, executable: false },
  ], compressed);
}

test("cade40e7: block a second renderer even if it shrinks or the baseline already has it", () => {
  const dual = inv(win, [...core, binary("sUb/CHROME_RENDERER.DLL", 244_000_000)]);
  for (const base of [baseline, dual]) assert.match(compare(dual, base).errors.join("\n"), /Separate renderer/);
  assert.equal(compare(baseline, dual).passed, true);
  assert.equal(compare(baseline, baseline).passed, true);
});

test("2860914d: +1.81% compressed hides 176.1 MB of extra local symbols after a Chromium roll", () => {
  const prev = bundle("159.0.1.0", 274_500_000, 170_000_000);
  const red = bundle("160.0.1.0", 450_600_000, 173_077_000);
  const r = compare(red, prev);
  assert.equal(r.totals.compressed.percent, 1.81);
  assert.equal(r.growth[0].delta, 176_100_000);
  assert.deepEqual(r.added, []);
  assert.match(r.errors.join("\n"), /Chromium Framework exceeds file growth budget/);
  assert.match(compare(red, red).errors.join("\n"), /350 MiB/);
  const green = bundle("160.0.1.0", 275_000_000, 173_077_000);
  assert.equal(compare(green, prev).passed, true);
  green.files = green.files.filter(f => !f.path.endsWith("Chromium Helper (GPU)"));
  assert.match(compare(green, prev).errors.join("\n"), /Missing.*Helper \(GPU\)/);
});

test("core binaries, same role and profile, and unregistered large binaries are mandatory", () => {
  for (const file of core) {
    assert.equal(compare(inv(win, core.filter(f => f !== file)), baseline).passed, false);
  }
  const full = { ...baseline, role: "full" };
  assert.match(compare(full, full).errors.join("\n"), /zan_remote.dll/);
  assert.match(compare(full, full).errors.join("\n"), /zan_invar_gpu.dll/);
  for (const diff of [{ role: "full" }, { platform: "darwin-arm64" }, { profile: "release" }]) {
    assert.throws(() => compare(baseline, { ...baseline, ...diff }), /mismatch/);
  }
  const green = inv(win, [...core, binary("new.dll", 5 * MiB)]);
  assert.equal(compare(green, baseline).passed, true);
  green.files.at(-1).bytes++;
  assert.match(compare(green, baseline).errors.join("\n"), /New large binary/);
  const prev = bundle("160.0.0.0", 280_000_000, 170_000_000);
  for (const p of ["libX.dylib", "nested/X.framework/Versions/A/X", "helpers/tool"]) {
    const red = { ...prev, files: [...prev.files, { path: p, bytes: 6 * MiB, executable: p === "helpers/tool" }] };
    assert.match(compare(red, prev).errors.join("\n"), /New large binary/);
  }
});

test("same-role growth requires both thresholds, and effective GN cannot waive structure", () => {
  const run = (previous, next) => compare({ ...baseline, compressedBytes: next }, { ...baseline, compressedBytes: previous });
  for (const [prev, extra] of [[100 * MiB, 10 * MiB], [200 * MiB, 15 * MiB], [50 * MiB, 6 * MiB]]) {
    assert.equal(run(prev, prev + extra).passed, true);
  }
  assert.equal(run(100 * MiB, 111 * MiB).passed, false);
  const gn = "enable_separate_renderer_binary = false  # actual";
  assert.equal(compare(baseline, baseline, { gnArgs: gn }).passed, true);
  for (const gnArgs of ["", "# " + gn, gn + "\nenable_separate_renderer_binary = true"]) {
    assert.equal(compare(baseline, baseline, { gnArgs }).passed, false);
  }
  assert.throws(() => compare(baseline, { ...baseline, files: [...core, binary("CHROME.EXE")] }), /Ambiguous/);
});

test("directory, ZIP, tar.gz and saved inventory use the same tree through the CLI", t => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-artifact-test-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const wrapper = "zan-host-win32-x64";
  const dir = path.join(tmp, wrapper);
  fs.mkdirSync(dir);
  for (const f of core) fs.writeFileSync(path.join(dir, f.path), "bin");
  const zip = path.join(tmp, "host.zip"), tar = path.join(tmp, "host.tar.gz"), saved = path.join(tmp, "inventory.json");
  if (process.platform === "win32") execFileSync("tar.exe", ["-a", "-cf", zip, "-C", tmp, wrapper]);
  else execFileSync("zip", ["-qr", zip, wrapper], { cwd: tmp });
  execFileSync("tar", ["-czf", tar, "-C", tmp, wrapper]);
  const md = path.join(tmp, "diff.md");
  const run = (...args) => spawnSync(process.execPath, [script, "--platform", win.platform, ...args], { encoding: "utf8" });
  const green = run("--candidate", zip, "--baseline", tar, "--write-inventory", saved, "--markdown", md);
  assert.equal(green.status, 0, green.stderr);
  assert.deepEqual(inventory(dir, win).files.map(f => f.path), JSON.parse(fs.readFileSync(saved)).files.map(f => f.path));
  assert.match(fs.readFileSync(md, "utf8"), /PASS/);
  fs.renameSync(path.join(dir, "chrome.dll"), path.join(dir, "chrome_renderer.dll"));
  const rejected = path.join(tmp, "bad-inventory.json");
  const red = run("--candidate", dir, "--baseline", saved, "--write-inventory", rejected, "--top", "1");
  assert.equal(red.status, 1);
  const report = JSON.parse(red.stdout);
  assert.match(markdown(report), /added \| chrome_renderer.dll/);
  assert.deepEqual(report.removed, ["chrome.dll"]);
  assert.equal(report.growth.length, 1);
  assert.equal(report.totals.compressed.after, null);
  assert.equal(fs.existsSync(rejected), false);
});

test("promotion checks the changed pin against the previous host (same-profile and cross-profile)", async () => {
  const { verifyPins } = await import("./verify-host-pins.mjs");
  const old = { artifacts: Object.fromEntries([win, mac].map(id => [id.platform, { sha256: "prev", build: { gnProfile: "default" } }])) };
  const next = structuredClone(old);
  let calls = 0;
  const read = async (manifest, id) => {
    calls++;
    assert.equal(id.platform, win.platform);
    return manifest === old ? inv(id, core) : inv(id, [...core, binary("chrome_renderer.dll")]);
  };
  assert.deepEqual(await verifyPins(old, next, read), []);
  assert.equal(calls, 0);
  next.artifacts[win.platform].sha256 = "new";
  assert.equal((await verifyPins(old, next, read))[0].passed, false);
  assert.equal(calls, 2);

  // Missing pin.build.gnProfile still throws.
  delete next.artifacts[win.platform].build.gnProfile;
  await assert.rejects(verifyPins(old, next, read), /Missing host gnProfile/);
});

test("compare allowProfileChange permits default <-> release while keeping platform, role, core binaries, and budgets strict", () => {
  const winRelease = { ...win, profile: "release" };
  const relInv = inv(winRelease, core);

  // Without allowProfileChange -> throws Baseline profile mismatch.
  assert.throws(() => compare(relInv, baseline), /Baseline profile mismatch/);
  assert.throws(() => compare(baseline, relInv), /Baseline profile mismatch/);

  // With allowProfileChange: default -> release and release -> default both pass with profileChange + markdown header.
  const up = compare(relInv, baseline, { allowProfileChange: true });
  assert.equal(up.passed, true);
  assert.deepEqual(up.profileChange, { from: "default", to: "release" });
  assert.match(markdown(up), /^## win32-x64 \/ default -> release \/ host — PASS/m);

  const down = compare(baseline, relInv, { allowProfileChange: true });
  assert.equal(down.passed, true);
  assert.deepEqual(down.profileChange, { from: "release", to: "default" });
  assert.match(markdown(down), /^## win32-x64 \/ release -> default \/ host — PASS/m);

  // platform and role mismatches still throw even with allowProfileChange.
  assert.throws(() => compare(inv(mac, core), baseline, { allowProfileChange: true }), /Baseline platform mismatch/);
  assert.throws(() => compare({ ...relInv, role: "full" }, baseline, { allowProfileChange: true }), /Baseline role mismatch/);

  // Cross-profile missing core binary still fails.
  const missingCore = inv(winRelease, core.slice(1));
  const bad = compare(missingCore, baseline, { allowProfileChange: true });
  assert.equal(bad.passed, false);
  assert.match(bad.errors.join("\n"), /Missing or invalid core binary/);
});
