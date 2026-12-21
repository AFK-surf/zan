import test from "node:test";
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { buildPionTool, buildWinPionExe, versionRci } from "./win-pion-build.mjs";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const resDir = path.resolve(scriptDir, "..", "..", "updater", "pion", "res");

test("versionRci: FILEVERSION from the numeric core, strings from the whole version", () => {
  assert.equal(versionRci("1.2.3"), '#define ZAN_VERSION_BIN 1,2,3,0\n#define ZAN_VERSION_STR "1.2.3"\n');
  assert.equal(versionRci("0.5.6-rc.1"), '#define ZAN_VERSION_BIN 0,5,6,0\n#define ZAN_VERSION_STR "0.5.6-rc.1"\n');
  assert.equal(versionRci("01.2.3"), '#define ZAN_VERSION_BIN 1,2,3,0\n#define ZAN_VERSION_STR "01.2.3"\n');
  for (const bad of ["", "1.2", "1.2.3.4", "1.2.3+build", "1.2.3-", '1.2.3-"x', "1.2.3-a\\b", "65536.0.0", "v1.2.3"]) {
    assert.throws(() => versionRci(bad), /not semver/, bad);
  }
});

test("the checked-in resources: the release icon, a 0.0.0 version, and every input beside the .rc", () => {
  assert.ok(fs.readFileSync(path.join(resDir, "zan.ico")).equals(fs.readFileSync(path.join(scriptDir, "zan.ico"))),
    "updater/pion/res/zan.ico must stay byte-identical to scripts/release/zan.ico");
  const defines = (text) => text.split("\n").filter((line) => line.startsWith("#define"));
  assert.deepEqual(defines(fs.readFileSync(path.join(resDir, "zan_version.rci"), "utf8")), defines(versionRci("0.0.0")));
  // pionc's cache key covers only the files in the .rc's own directory.
  const rc = fs.readFileSync(path.join(resDir, "launcher.rc"), "utf8");
  const inputs = [...rc.matchAll(/^(?:#include|\d+\s+ICON)\s+"([^"]+)"/gm)].map((m) => m[1]);
  assert.deepEqual(inputs, ["zan_version.rci", "zan.ico"]);
  const toml = fs.readFileSync(path.join(resDir, "..", "launcher", "pion.toml"), "utf8");
  assert.match(toml, /^rc_sources = \["\.\.\/res\/launcher\.rc"\]$/m);
});

test("buildWinPionExe builds a copy with the version written in, replaces the output, and leaves the checkout alone", () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-win-pion-test-"));
  const checkoutRci = fs.readFileSync(path.join(resDir, "zan_version.rci"));
  try {
    const out = path.join(tmp, "ZanLauncher.exe");
    fs.writeFileSync(out, "previous build");
    const calls = [];
    buildWinPionExe({
      pkg: "launcher", out, version: "4.5.6-rc.2", pionc: "pionc-test",
      run(file, args) {
        const pkgDir = args[2];
        calls.push({ file, args, existing: fs.existsSync(out),
          rci: fs.readFileSync(path.join(pkgDir, "..", "res", "zan_version.rci"), "utf8"),
          manifest: fs.existsSync(path.join(pkgDir, "pion.toml")) });
        fs.writeFileSync(args[4], "built");
      },
    });
    assert.equal(calls.length, 1);
    const [call] = calls;
    assert.equal(call.file, "pionc-test");
    assert.deepEqual([call.args[0], call.args[1], path.basename(call.args[2]), call.args[3], call.args[4]],
      ["build", "--locked", "launcher", "-o", out]);
    assert.ok(!call.args[2].startsWith(path.dirname(resDir)), "the build runs outside the checkout");
    assert.ok(call.manifest && !call.existing, "a full package copy, and no output for pionc to refuse");
    assert.equal(call.rci, versionRci("4.5.6-rc.2"));
    assert.ok(!fs.existsSync(path.dirname(path.dirname(call.args[2]))), "the copy is removed");
    assert.equal(fs.readFileSync(out, "utf8"), "built");
    assert.ok(fs.readFileSync(path.join(resDir, "zan_version.rci")).equals(checkoutRci), "the checkout's version file is unchanged");
    assert.throws(() => buildWinPionExe({ pkg: "launcher", out, version: "bad", run() { assert.fail("must not build"); } }), /not semver/);
    // pionc does not create the output's directory.
    const nested = path.join(tmp, "dist", "win32-x64", "ZanLauncher.exe");
    buildWinPionExe({ pkg: "launcher", out: nested, version: "1.0.0", run(file, args) {
      assert.ok(fs.statSync(path.dirname(args[4])).isDirectory(), "the output directory exists before pionc runs");
      fs.writeFileSync(args[4], "built");
    } });
    assert.equal(fs.readFileSync(nested, "utf8"), "built");
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("buildPionTool builds the package in place, after making room for the output", () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-pion-tool-test-"));
  try {
    const out = path.join(tmp, "nested", "zan-release-tool");
    fs.mkdirSync(path.dirname(out));
    fs.writeFileSync(out, "stale");
    const calls = [];
    const built = buildPionTool({ pkg: "updater", out, pionc: "pionc-x", run: (cmd, args, opts) => calls.push([cmd, args, opts]) });
    assert.equal(built, out);
    assert.equal(fs.existsSync(out), false, "pionc creates the output exclusively");
    const pionDir = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", "..", "updater", "pion");
    assert.deepEqual(calls, [["pionc-x", ["build", "--locked", path.join(pionDir, "updater"), "-o", out], { stdio: "inherit" }]]);
    const tool = path.join(tmp, "a", "b", "tool");
    buildPionTool({ out: tool, run: (cmd, args) => calls.push(args) });
    assert.deepEqual(calls.at(-1), ["build", "--locked", "--release", pionDir, "-o", tool]);
    assert.ok(fs.existsSync(path.join(tmp, "a", "b")));
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("the CLI's --tool builds with buildPionTool, in place and without a version", () => {
  const script = path.join(scriptDir, "win-pion-build.mjs");
  for (const argv of [["--tool"], ["--tool", "."], ["--tool", ".", "out", "extra"]]) {
    const res = spawnSync(process.execPath, [script, ...argv], { encoding: "utf8" });
    assert.equal(res.status, 2, `usage error for ${argv.join(" ")}`);
    assert.match(res.stderr, /--tool <package> <out>/);
  }
  if (process.platform === "win32") return;
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-pion-tool-cli-"));
  try {
    // A stand-in pionc that records its arguments.
    const pionc = path.join(tmp, "pionc");
    const log = path.join(tmp, "args.txt");
    fs.writeFileSync(pionc, `#!/bin/sh\nprintf '%s\\n' "$@" > '${log}'\n`, { mode: 0o755 });
    const out = path.join(tmp, "bin", "zan-release-tool");
    const res = spawnSync(process.execPath, [script, "--tool", ".", out], { encoding: "utf8", env: { ...process.env, PIONC: pionc } });
    assert.equal(res.status, 0, res.stderr);
    const pionDir = path.resolve(scriptDir, "..", "..", "updater", "pion");
    assert.deepEqual(fs.readFileSync(log, "utf8").trim().split("\n"), ["build", "--locked", "--release", path.join(pionDir, "."), "-o", out]);
    const debug = spawnSync(process.execPath, [script, "--tool", ".", out, "--debug"], { encoding: "utf8", env: { ...process.env, PIONC: pionc } });
    assert.equal(debug.status, 0, debug.stderr);
    assert.deepEqual(fs.readFileSync(log, "utf8").trim().split("\n"), ["build", "--locked", pionDir, "-o", out]);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});
