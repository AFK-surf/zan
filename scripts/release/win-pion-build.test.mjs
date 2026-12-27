import test from "node:test";
import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { buildPionTool, buildWinPionExe, versionRci } from "./win-pion-build.mjs";
import { readPinnedPionRev, requirePionc, resolvePionc } from "./pionc-resolve.mjs";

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

test("the checked-in resources: SSOT release icon, a 0.0.0 version, and valid .rc inputs", () => {
  assert.equal(fs.existsSync(path.join(resDir, "zan.ico")), false,
    "updater/pion/res/zan.ico duplicate must stay deleted (SSOT is scripts/release/zan.ico)");
  assert.equal(fs.existsSync(path.join(scriptDir, "zan.ico")), true,
    "scripts/release/zan.ico SSOT must exist");
  const defines = (text) => text.split("\n").filter((line) => line.startsWith("#define"));
  assert.deepEqual(defines(fs.readFileSync(path.join(resDir, "zan_version.rci"), "utf8")), defines(versionRci("0.0.0")));
  const rc = fs.readFileSync(path.join(resDir, "launcher.rc"), "utf8");
  const inputs = [...rc.matchAll(/^(?:#include|\d+\s+ICON)\s+"([^"]+)"/gm)].map((m) => m[1]);
  assert.deepEqual(inputs, ["zan_version.rci", "../../../scripts/release/zan.ico"]);
  assert.equal(path.resolve(resDir, inputs[1]), path.join(scriptDir, "zan.ico"));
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
          ico: fs.existsSync(path.resolve(pkgDir, "..", "res", "../../../scripts/release/zan.ico")),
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
    assert.ok(call.manifest && call.ico && !call.existing, "a full package copy with SSOT icon, and no output for pionc to refuse");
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
    const syncPkgDir = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", "..", "sync", "pion");
    const syncOut = path.join(tmp, "sync", "zan-sync");
    buildPionTool({ pkgDir: syncPkgDir, out: syncOut, pionc: "pionc-sync", run: (cmd, args, opts) => calls.push([cmd, args, opts]) });
    assert.deepEqual(calls.at(-1), ["pionc-sync", ["build", "--locked", syncPkgDir, "-o", syncOut], { stdio: "inherit" }]);
    assert.ok(fs.existsSync(path.join(tmp, "sync")));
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

test("resolvePionc / requirePionc follow precedence (PIONC > shelf prebuilt > shelf local > PATH) and fail clearly", () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-resolve-pionc-test-"));
  const rev = "322fddc5850d04ce386855af109b3a73e475ea32";
  const shortSha = rev.slice(0, 10);
  try {
    const fakeRepo = path.join(tmp, "repo");
    fs.mkdirSync(path.join(fakeRepo, "ui"), { recursive: true });
    fs.writeFileSync(path.join(fakeRepo, "ui", "deps.env"), `PION_REV=${rev}\n`);
    assert.equal(readPinnedPionRev(fakeRepo), rev);

    const homeDir = path.join(tmp, "home");
    const prebuiltDir = path.join(homeDir, ".cache", "shelf", `pion-${shortSha}-prebuilt`, "out");
    const localDir = path.join(homeDir, ".cache", "shelf", `pion-${shortSha}`, "out");
    const pathBinDir = path.join(tmp, "path-bin");
    fs.mkdirSync(prebuiltDir, { recursive: true });
    fs.mkdirSync(localDir, { recursive: true });
    fs.mkdirSync(pathBinDir, { recursive: true });

    const prebuiltBin = path.join(prebuiltDir, "pionc2");
    const prebuiltQbe = path.join(prebuiltDir, "qbe");
    const prebuiltRt = path.join(prebuiltDir, "libpionrt.a");
    const localBin = path.join(localDir, "pionc2");
    const pathBin = path.join(pathBinDir, "pionc");
    const envBin = path.join(tmp, "custom-pionc");
    for (const f of [prebuiltBin, prebuiltQbe, localBin, pathBin, envBin]) {
      fs.writeFileSync(f, "#!/bin/sh\nexit 0\n", { mode: 0o755 });
    }
    fs.writeFileSync(prebuiltRt, "rt");

    // 1. Explicit PIONC wins over shelf and PATH
    const rEnv = resolvePionc({ repoDir: fakeRepo, homeDir, env: { PIONC: envBin, PATH: pathBinDir }, platform: "linux" });
    assert.equal(rEnv.pionc, envBin);
    assert.equal(rEnv.source, "env:PIONC");

    // 2. Explicit PIONC pointing to missing binary fails without silently falling back to shelf/PATH
    assert.throws(
      () => requirePionc({ repoDir: fakeRepo, homeDir, env: { PIONC: path.join(tmp, "missing-pionc"), PATH: pathBinDir }, platform: "linux" }),
      /does not point to an executable file/,
    );

    // 3. Shelf prebuilt wins over shelf local and PATH, collects companion env overrides,
    // and falls back to repo ui/deps/pion for PION_SRC when shelf std is absent
    const repoPionDir = path.join(fakeRepo, "ui", "deps", "pion");
    fs.mkdirSync(path.join(repoPionDir, "std", "os"), { recursive: true });
    fs.writeFileSync(path.join(repoPionDir, "std", "os", "pion.toml"), 'name = "os"\n');

    const rPrebuilt = resolvePionc({ repoDir: fakeRepo, homeDir, env: { PATH: pathBinDir }, platform: "linux" });
    assert.equal(rPrebuilt.pionc, prebuiltBin);
    assert.equal(rPrebuilt.source, "shelf:prebuilt");
    assert.equal(rPrebuilt.envOverrides.PION_QBE, prebuiltQbe);
    assert.equal(rPrebuilt.envOverrides.PION_RT_LIB, prebuiltRt);
    assert.equal(rPrebuilt.envOverrides.PION_SRC, repoPionDir);

    // Caller's explicit PION_STD_DIR or PION_SRC is preserved (no PION_SRC override injected)
    const rKeepStdDir = resolvePionc({ repoDir: fakeRepo, homeDir, env: { PATH: pathBinDir, PION_STD_DIR: "/custom/std" }, platform: "linux" });
    assert.equal("PION_SRC" in rKeepStdDir.envOverrides, false);
    const rKeepSrc = resolvePionc({ repoDir: fakeRepo, homeDir, env: { PATH: pathBinDir, PION_SRC: "/custom/src" }, platform: "linux" });
    assert.equal("PION_SRC" in rKeepSrc.envOverrides, false);

    // When shelf std exists, shelfRoot wins over repoStd
    const shelfRoot = path.dirname(prebuiltDir);
    fs.mkdirSync(path.join(shelfRoot, "std", "os"), { recursive: true });
    fs.writeFileSync(path.join(shelfRoot, "std", "os", "pion.toml"), 'name = "os"\n');
    const rShelfStd = resolvePionc({ repoDir: fakeRepo, homeDir, env: { PATH: pathBinDir }, platform: "linux" });
    assert.equal(rShelfStd.envOverrides.PION_SRC, shelfRoot);
    fs.rmSync(path.join(shelfRoot, "std"), { recursive: true, force: true });

    // 4. Removing prebuilt falls back to shelf local
    fs.rmSync(prebuiltBin);
    const rLocal = resolvePionc({ repoDir: fakeRepo, homeDir, env: { PATH: pathBinDir }, platform: "linux" });
    assert.equal(rLocal.pionc, localBin);
    assert.equal(rLocal.source, "shelf:local");

    // 5. Removing shelf local falls back to PATH (and resolves relative PATH entries to absolute paths)
    fs.rmSync(localBin);
    const rPath = resolvePionc({ repoDir: fakeRepo, homeDir, env: { PATH: pathBinDir }, platform: "linux" });
    assert.equal(rPath.pionc, pathBin);
    assert.equal(rPath.source, "PATH");

    const relPathBinDir = path.relative(process.cwd(), pathBinDir) || ".";
    const rRelPath = resolvePionc({ repoDir: fakeRepo, homeDir, env: { PATH: relPathBinDir }, platform: "linux" });
    assert.equal(path.isAbsolute(rRelPath.pionc), true);
    assert.equal(rRelPath.pionc, pathBin);
    assert.equal(rRelPath.source, "PATH");

    const rRelExplicit = resolvePionc({ repoDir: fakeRepo, homeDir, env: { PIONC: "pionc", PATH: relPathBinDir }, platform: "linux" });
    assert.equal(path.isAbsolute(rRelExplicit.pionc), true);
    assert.equal(rRelExplicit.pionc, pathBin);
    assert.equal(rRelExplicit.source, "env:PIONC");

    // 6. Missing everywhere fails with out-of-repo recovery command
    assert.throws(
      () => requirePionc({ repoDir: fakeRepo, homeDir, env: { PATH: "" }, platform: "darwin" }),
      (err) => {
        assert.match(err.message, /Recover outside the repo checkout/);
        assert.match(err.message, /mktemp -d/);
        assert.match(err.message, /fetch-prebuilt-pion\.sh" darwin-arm64/);
        assert.match(err.message, /mv "\$tmp\/\.pion"/);
        return true;
      },
    );

    // 7. buildPionTool honors env.PIONC and forwards companion env overrides when pionc is omitted
    fs.writeFileSync(prebuiltBin, "#!/bin/sh\nexit 0\n", { mode: 0o755 });
    const rTool = resolvePionc({ repoDir: fakeRepo, homeDir, env: { PATH: "" }, platform: "linux" });
    const calls = [];
    buildPionTool({
      out: path.join(tmp, "tool-out"),
      env: { PATH: "", PIONC: rTool.pionc, ...rTool.envOverrides },
      run: (cmd, args, opts) => calls.push({ cmd, args, opts }),
    });
    assert.equal(calls.length, 1);
    assert.equal(calls[0].cmd, prebuiltBin);
    assert.equal(calls[0].opts.env?.PIONC, prebuiltBin);
    assert.equal(calls[0].opts.env?.PION_QBE, prebuiltQbe);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});
