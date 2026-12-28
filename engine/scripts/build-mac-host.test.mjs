import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import {
  assertCleanZanEngineTree,
  assertExpectedZanCommit,
  buildCompileCommand,
  buildLockedReenterArgs,
  buildManifestSnippet,
  collectPatchPaths,
  inferPrevEngineVersion,
  outSubdirForProfile,
  parseBuildArgs,
  readPatchSurface,
  readWritesRecord,
  resolveChromiumLock,
  resolveDeveloperDir,
  resolveGitCachePath,
  restoreUnchangedMtimes,
  runMacHostBuild,
  shouldKeepDelta,
  snapshotTreeFiles,
  validateSentrySymbolEnv,
} from "./build-mac-host.mjs";

const repoDir = path.resolve(path.dirname(new URL(import.meta.url).pathname), "..", "..");
const ver = fs.readFileSync(path.join(repoDir, "engine", "VERSION"), "utf8").trim();

function makeFakeMacApp(tmp, { withDsym = false } = {}) {
  const chromiumSrc = path.join(tmp, "chromium", "src");
  const releaseDir = path.join(chromiumSrc, "out", "Release");
  const appDir = path.join(releaseDir, "Chromium.app");
  const fwDir = path.join(appDir, "Contents", "Frameworks", "Chromium Framework.framework", "Versions", ver);
  const writeExec = (p) => {
    fs.mkdirSync(path.dirname(p), { recursive: true });
    fs.writeFileSync(p, "bin");
    fs.chmodSync(p, 0o755);
  };
  writeExec(path.join(appDir, "Contents", "MacOS", "Chromium"));
  writeExec(path.join(fwDir, "Chromium Framework"));
  for (const h of ["Chromium Helper", "Chromium Helper (GPU)", "Chromium Helper (Renderer)", "Chromium Helper (Alerts)"]) {
    writeExec(path.join(fwDir, "Helpers", `${h}.app`, "Contents", "MacOS", h));
  }
  fs.writeFileSync(path.join(releaseDir, "args.gn"), "enable_stripping = true\n");
  let dsymBundle = "";
  if (withDsym) {
    dsymBundle = path.join(releaseDir, "Chromium Framework.dSYM");
    fs.mkdirSync(dsymBundle, { recursive: true });
  }
  return { chromiumSrc, releaseDir, dsymBundle };
}

function makePkgStub(opts, extra = () => undefined) {
  return (cmd, args, runOpts) => {
    const custom = extra(cmd, args, runOpts);
    if (custom !== undefined) return custom;
    if (cmd === "git" && args.includes("--porcelain")) return "";
    if (cmd === "git" && args.includes("rev-parse") && args.includes("HEAD")) return `${opts.expectedChromiumCommit}\n`;
    if (cmd === "bash" && args[0].endsWith("package-mac.sh")) {
      const rawTar = path.join(args[2], `zan-host-${args[3]}-darwin-arm64.tar.gz`);
      execFileSync("tar", ["-C", path.dirname(args[1]), "-czf", rawTar, path.basename(args[1])]);
      return "";
    }
    return execFileSync(cmd, args, runOpts);
  };
}

test("arg parsing, developer dir, git cache, compile command, and lock re-entry forwarding", () => {
  const existsOnly = (...allowed) => (p) => allowed.includes(p);
  for (const [args, want] of [
    [{ flagValue: "/Custom", env: { ZAN_DEVELOPER_DIR: "/E1", DEVELOPER_DIR: "/E2" }, existsSync: existsOnly("/Applications/Xcode_27.app/Contents/Developer") }, "/Custom"],
    [{ env: { ZAN_DEVELOPER_DIR: "/E1", DEVELOPER_DIR: "/E2" }, existsSync: existsOnly("/Applications/Xcode_27.app/Contents/Developer") }, "/E1"],
    [{ env: { DEVELOPER_DIR: "/E2" }, existsSync: existsOnly("/Applications/Xcode_27.app/Contents/Developer") }, "/E2"],
    [{ env: {}, existsSync: existsOnly("/Applications/Xcode_27.app/Contents/Developer", "/Applications/Xcode.app/Contents/Developer") }, "/Applications/Xcode_27.app/Contents/Developer"],
    [{ env: {}, existsSync: existsOnly("/Applications/Xcode.app/Contents/Developer") }, "/Applications/Xcode.app/Contents/Developer"],
    [{ env: {}, existsSync: () => false }, ""],
  ]) assert.equal(resolveDeveloperDir(args), want);

  assert.equal(resolveGitCachePath({ env: { GIT_CACHE_PATH: "/ssd/cache" }, homeDir: "/Users/a", existsSync: () => true }), "/ssd/cache");
  assert.equal(resolveGitCachePath({ env: {}, homeDir: "/Users/a", existsSync: (p) => p === "/Users/a/zan-git-cache" }), "/Users/a/zan-git-cache");
  assert.equal(resolveGitCachePath({ env: {}, homeDir: "/Users/a", existsSync: () => false }), "");
  assert.equal(inferPrevEngineVersion("/tmp/zan-engine-0.5.8-m160.0.8195.45-darwin-arm64.tar.gz"), "0.5.8-m160.0.8195.45");
  assert.equal(inferPrevEngineVersion("/tmp/custom-prev.tar.gz"), "");
  assert.equal(outSubdirForProfile(), "out/Release");
  assert.equal(outSubdirForProfile("default"), "out/Release");
  assert.equal(outSubdirForProfile("release"), "out/Release-release");

  const manifest = JSON.parse(fs.readFileSync(path.join(repoDir, "engine-manifest.json"), "utf8"));
  const defaults = parseBuildArgs([], {
    repoDir, env: {}, homeDir: "/Users/alice", cpuCount: 24,
    existsSync: (p) => p === "/Applications/Xcode_27.app/Contents/Developer",
  });
  assert.equal(defaults.chromiumSrc, "/Users/alice/zan-chromium/src");
  assert.equal(defaults.depotTools, "/Users/alice/depot_tools");
  assert.equal(defaults.developerDir, "/Applications/Xcode_27.app/Contents/Developer");
  assert.equal(defaults.engineVersion, `${manifest.appVersion}-m${ver}`);
  assert.equal(defaults.jobs, 12);
  assert.equal(defaults.allowArgsChange, false);
  assert.equal(defaults.uploadSymbols, false);
  assert.equal(defaults.expectCommit, "");
  assert.equal(buildLockedReenterArgs(defaults).includes("--allow-args-change"), false);

  const wantSha = "a".repeat(40);
  const custom = parseBuildArgs(
    [
      "--chromium-src", "/Volumes/work/chromium/src", "--depot-tools=/Volumes/work/depot_tools",
      "--engine-version", "0.5.9-m160.0.8195.45", "--jobs", "6",
      "--prev-tarball", "/tmp/zan-engine-0.5.8-m160.0.8195.45-darwin-arm64.tar.gz",
      "--allow-chromium-commit", "0123456789abcdef0123456789abcdef01234567",
      "--gn-profile", "release", "--upload-symbols", "--allow-args-change",
      "--expect-commit", wantSha.toUpperCase(), "--skip-compile", "--dry-run",
    ],
    { repoDir, env: { ZAN_CHROMIUM_SRC: "/ignored" }, homeDir: "/Users/alice", cpuCount: 4, existsSync: () => false },
  );
  assert.equal(custom.chromiumSrc, "/Volumes/work/chromium/src");
  assert.equal(custom.prevEngineVersion, "0.5.8-m160.0.8195.45");
  assert.equal(custom.expectCommit, wantSha);
  assert.deepEqual(buildCompileCommand(custom), { bin: "nice", args: ["-n", "10", "autoninja", "-j", "6", "-C", "out/Release-release", "chrome"] });
  const reenter = buildLockedReenterArgs(custom);
  assert.ok(reenter.includes("--no-lock") && reenter.includes("--upload-symbols") && reenter.includes("--allow-args-change"));
  assert.equal(reenter[reenter.indexOf("--expect-commit") + 1], wantSha);

  let ran = 0;
  const dry = runMacHostBuild({ ...custom, skipCompile: false }, { run: () => { ran++; return ""; }, log: () => {}, env: {} });
  assert.equal(ran, 0);
  assert.equal(dry.dryRun, true);
  assert.equal(dry.plan.outSubdir, "out/Release-release");
  assert.equal(dry.plan.expectCommit, wantSha);
  assert.ok(dry.plan.steps.some((s) => s.includes("sentry-cli debug-files upload out/Release-release/*.dSYM")));
  assert.ok(dry.plan.steps.indexOf("ensure-pgo-profile.mjs --platform darwin-arm64") > 0 && dry.plan.steps.indexOf("ensure-pgo-profile.mjs --platform darwin-arm64") < dry.plan.steps.indexOf("gn gen out/Release-release"));
});

test("shouldKeepDelta, mtime restoration, and manifest snippet structure", (t) => {
  const logs = [];
  assert.equal(shouldKeepDelta({ size: 200 }, 200, (m) => logs.push(m)), false);
  assert.equal(shouldKeepDelta({ size: 250 }, 200, (m) => logs.push(m)), false);
  assert.match(logs[0], /Skipping \.zdelta.*200 bytes >= full tarball 200 bytes/);
  assert.equal(shouldKeepDelta({ size: 199 }, 200, (m) => logs.push(m)), true);

  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-mtime-test-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const unchanged = path.join(tmp, "a.cc"), changed = path.join(tmp, "b.cc");
  fs.writeFileSync(unchanged, "int a = 1;\n");
  fs.writeFileSync(changed, "int b = 1;\n");
  const oldTime = new Date("2025-01-02T03:04:05.000Z");
  fs.utimesSync(unchanged, oldTime, oldTime);
  fs.utimesSync(changed, oldTime, oldTime);
  const snap = snapshotTreeFiles(tmp, ["a.cc", "b.cc"]);
  fs.writeFileSync(unchanged, "int a = 1;\n");
  fs.writeFileSync(changed, "int b = 2;\n");
  assert.deepEqual(restoreUnchangedMtimes(tmp, snap), { checked: 2, restored: 1 });
  assert.equal(Math.round(fs.statSync(unchanged).mtimeMs / 1000), Math.round(oldTime.getTime() / 1000));
  assert.notEqual(Math.round(fs.statSync(changed).mtimeMs / 1000), Math.round(oldTime.getTime() / 1000));

  const receipt = {
    schemaVersion: 2, source: "receipt", artifactSha256: "a".repeat(64),
    zanCommit: "1".repeat(40), zanTree: "2".repeat(40), chromiumCommit: "3".repeat(40),
    overlayDigest: `git-tree:${"4".repeat(40)}`, patchDigest: `sha256:${"5".repeat(64)}`,
    gnProfile: "default", gnArgsSha256: "6".repeat(64), platform: "darwin-arm64",
  };
  assert.deepEqual(buildManifestSnippet({
    engineVersion: "0.5.9-m160.0.8195.45",
    tarballPath: "/tmp/out/zan-engine-0.5.9-m160.0.8195.45-darwin-arm64.tar.gz",
    sha256: "a".repeat(64), size: 170_000_000, treeSha256: "b".repeat(64), buildRecord: receipt, deltas: [],
  }), {
    platform: "darwin-arm64",
    url: "0.5.9-m160.0.8195.45/zan-engine-0.5.9-m160.0.8195.45-darwin-arm64.tar.gz",
    sha256: "a".repeat(64), size: 170_000_000, treeSha256: "b".repeat(64),
    symbolsUrl: "", build: receipt, deltas: [],
  });
});

test("skip-compile flow drops oversized delta, omits receipt, writes --manifest-out, and forwards GIT_CACHE_PATH", (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-mac-build-flow-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const { chromiumSrc, releaseDir } = makeFakeMacApp(tmp);
  const prevTar = path.join(tmp, "zan-engine-0.5.8-m160.0.8195.45-darwin-arm64.tar.gz");
  execFileSync("tar", ["-C", releaseDir, "-czf", prevTar, "Chromium.app"]);
  const gitCacheDir = path.join(tmp, "zan-git-cache");
  fs.mkdirSync(gitCacheDir, { recursive: true });
  const outDir = path.join(tmp, "out");
  const manifestOut = path.join(tmp, "nested", "darwin-arm64.json");
  const opts = parseBuildArgs(
    ["--chromium-src", chromiumSrc, "--out-dir", outDir, "--manifest-out", manifestOut, "--engine-version", "0.5.9-m160.0.8195.45", "--prev-tarball", prevTar, "--skip-compile"],
    { repoDir, env: {}, homeDir: tmp, cpuCount: 4, existsSync: fs.existsSync },
  );
  assert.equal(opts.gitCachePath, gitCacheDir);

  const logs = [];
  let receiptCalls = 0, seenGitCacheEnv = "";
  const res = runMacHostBuild(opts, {
    run: makePkgStub(opts, (cmd, args, runOpts) => {
      if (cmd === "bash" && args[0].endsWith("package-mac.sh")) seenGitCacheEnv = runOpts?.env?.GIT_CACHE_PATH || "";
    }),
    log: (m) => logs.push(m),
    computeTreeSha256: () => "c".repeat(64),
    buildRecordFn: () => { receiptCalls++; return { source: "receipt" }; },
    buildDelta: ({ deltaOut, deltaUrl }) => {
      fs.writeFileSync(deltaOut, Buffer.alloc(999_999));
      return { fromEngineVersion: "0.5.8-m160.0.8195.45", fromTreeSha256: "d".repeat(64), toTreeSha256: "c".repeat(64), url: deltaUrl, sha256: "e".repeat(64), size: 999_999, format: "zdelta-v1" };
    },
  });

  assert.equal(seenGitCacheEnv, gitCacheDir);
  assert.equal(receiptCalls, 0);
  assert.equal("build" in res.snippet, false);
  assert.deepEqual(res.snippet.deltas, []);
  assert.equal(fs.existsSync(path.join(outDir, "darwin-arm64-from-0.5.8-m160.0.8195.45.zdelta")), false);
  assert.deepEqual(JSON.parse(fs.readFileSync(manifestOut, "utf8")), res.snippet);
  assert.ok(logs.some((l) => l.includes("Skipping .zdelta")));
});

test("receipt authenticity gate rejects dirty Zan tree, mismatched Chromium HEAD, and unexpected Chromium diffs", () => {
  assert.throws(() => assertCleanZanEngineTree(repoDir, () => " M engine/overlay/chrome/browser/ui/zan/foo.cc\n"), /dirty Zan tree/);
  const opts = parseBuildArgs(["--skip-compile", "--chromium-src", "/tmp/fake-chromium/src"], {
    repoDir, env: {}, homeDir: "/tmp", cpuCount: 4, existsSync: () => false,
  });
  assert.throws(() => runMacHostBuild(opts, { run: (cmd, args) => (cmd === "git" && args.includes("--porcelain") ? " M engine-manifest.json\n" : ""), log: () => {} }), /dirty Zan tree/);
  assert.throws(() => runMacHostBuild(opts, { run: (cmd, args) => (cmd === "git" && args.includes("rev-parse") ? `${"f".repeat(40)}\n` : ""), log: () => {} }), /Chromium HEAD .* does not match expected commit/);

  const surface = readPatchSurface(repoDir);
  assert.ok(surface.zanOwnedDirs.length >= 5 && surface.zanOwnedDirs.includes("gpu/ipc/service/zan") && surface.upstreamDirAdditions.length >= 1);
  assert.throws(() => collectPatchPaths(repoDir, "/tmp/nonexistent-chromium", () => "chrome/browser/unrelated_local_edit.cc\n"), /unexpected local Chromium modifications/);
});

function warmTree(t) {
  const root = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), "zan-left-")));
  t.after(() => fs.rmSync(root, { recursive: true, force: true }));
  const git = (cwd, ...args) =>
    execFileSync("git", ["-c", "user.name=t", "-c", "user.email=t@example.com", "-c", "core.autocrlf=false", ...args], { cwd, encoding: "utf8" }).trim();
  const put = (dir, rel, text) => { fs.mkdirSync(path.dirname(path.join(dir, rel)), { recursive: true }); fs.writeFileSync(path.join(dir, rel), text); };
  const src = path.join(root, "src");
  const upstream = { "a/x.cc": "int a;\n", "a/y.cc": "int b;\n", "a/z.cc": "int c;\n", "lib/never.cc": "int d;\n" };
  for (const [rel, text] of Object.entries(upstream)) put(src, rel, text);
  git(src, "init", "-q"); git(src, "add", "-A"); git(src, "commit", "-q", "-m", "chromium");
  const head = git(src, "rev-parse", "HEAD");
  const zanAt = (name, upstreamPatches, overlay) => {
    const dir = path.join(root, name);
    put(dir, "engine/patches/manifest.json", `${JSON.stringify({ upstreamPatches, overlay }, null, 2)}\n`);
    git(dir, "init", "-q"); git(dir, "add", "-A"); git(dir, "commit", "-q", "-m", name);
    return dir;
  };
  const main = zanAt("zan-main", ["a/y.cc"], { zanOwnedDirs: [], upstreamOverwrites: [], upstreamDirAdditions: [] });
  const branch = zanAt("zan-branch", ["a/y.cc", "a/x.cc"], { zanOwnedDirs: ["zan/"], upstreamOverwrites: ["a/z.cc"], upstreamDirAdditions: ["a/added.cc"] });
  const wrote = { "a/x.cc": "int a;  // ZAN\n", "a/y.cc": "int b;  // ZAN\n", "a/z.cc": "int c;  // ZAN overlay\n", "a/added.cc": "int e;\n", "zan/own.cc": "int f;\n" };
  const read = (rel) => (fs.existsSync(path.join(src, rel)) ? fs.readFileSync(path.join(src, rel), "utf8") : null);
  const build = (repo, { apply = () => {}, fake = () => undefined, noLock = true, env = {} } = {}) => {
    const seen = { applied: 0, logs: [], error: null };
    const opts = {
      repoDir: repo, chromiumSrc: src, depotTools: path.join(root, "depot_tools"), developerDir: "", engineVersion: "0.0.0-test",
      chromiumVersion: "1.2.3.4", expectedChromiumCommit: head, expectCommit: "", gnProfile: "default", jobs: 1,
      outDir: path.join(root, "out"), prevTarball: "", prevEngineVersion: "", manifestOut: "", gitCachePath: "", lockCmd: "",
      allowArgsChange: false, noLock, skipCompile: false, uploadSymbols: false, dryRun: false,
    };
    try {
      runMacHostBuild(opts, {
        run: (cmd, args, o = {}) => {
          if (cmd === process.execPath && args[0].endsWith("patch-manifest.mjs")) { if (seen.applied++ === 0) apply(); return ""; }
          if (cmd === process.execPath && args[0].endsWith("gen-args.mjs")) throw new Error("STOP_AFTER_APPLY");
          const faked = cmd === "git" ? fake(args) : undefined;
          return faked !== undefined ? faked : execFileSync(cmd, args, { ...o, stdio: o.stdio === "inherit" ? "pipe" : o.stdio });
        },
        log: (m) => seen.logs.push(m),
        env: { PATH: process.env.PATH, ...env },
      });
    } catch (err) { seen.error = err; }
    return seen;
  };
  const leave = () => {
    git(src, "reset", "-q", "--hard", head); git(src, "clean", "-q", "-fd");
    const done = build(branch, { apply: () => { for (const [rel, text] of Object.entries(wrote)) put(src, rel, text); } });
    assert.match(done.error?.message ?? "", /STOP_AFTER_APPLY/);
  };
  return { src, git, put, read, upstream, wrote, main, branch, build, leave };
}

test("warm-tree record restores previous writes, removes added files, leaves user-edited additions, and refuses unrecorded/staged/rebase state", (t) => {
  const w = warmTree(t);
  w.leave();
  assert.deepEqual(Object.keys(readWritesRecord(w.src).files).sort(), ["a/added.cc", "a/x.cc", "a/y.cc", "a/z.cc", "zan/own.cc"]);
  assert.equal(w.git(w.src, "status", "--porcelain", "--", ".git"), "");

  let found = null;
  const seen = w.build(w.main, {
    apply: () => {
      found = Object.fromEntries(["a/x.cc", "a/y.cc", "a/z.cc", "a/added.cc", "zan/own.cc", "lib/never.cc"].map((rel) => [rel, w.read(rel)]));
      w.put(w.src, "a/y.cc", w.wrote["a/y.cc"]);
    },
  });
  assert.match(seen.error?.message ?? "", /STOP_AFTER_APPLY/);
  assert.deepEqual(found, { "a/x.cc": w.upstream["a/x.cc"], "a/y.cc": w.upstream["a/y.cc"], "a/z.cc": w.upstream["a/z.cc"], "a/added.cc": null, "zan/own.cc": null, "lib/never.cc": w.upstream["lib/never.cc"] });
  assert.deepEqual(Object.keys(readWritesRecord(w.src).files), ["a/y.cc"]);
  assert.equal(fs.existsSync(path.join(w.src, "zan")), false);

  const refused = (name, change, pattern, buildOpts = {}) => {
    w.leave();
    change();
    const before = { status: w.git(w.src, "status", "--porcelain"), staged: w.git(w.src, "diff", "--cached") };
    const bytes = Object.fromEntries([...Object.keys(w.wrote), "lib/never.cc"].map((rel) => [rel, w.read(rel)]));
    const res = w.build(w.main, buildOpts);
    assert.match(res.error?.message ?? "", pattern, name);
    assert.equal(res.applied, 0, `${name}: applier must not run`);
    assert.deepEqual(Object.fromEntries(Object.keys(bytes).map((rel) => [rel, w.read(rel)])), bytes, `${name}: bytes`);
    assert.deepEqual({ status: w.git(w.src, "status", "--porcelain"), staged: w.git(w.src, "diff", "--cached") }, before, `${name}: index`);
  };
  const notOnRecord = (rel) => new RegExp(`unexpected local Chromium modifications outside engine/patches/manifest\\.json: ${rel.replace(/[.]/g, "\\.")} \\(`);
  refused("untracked path", () => w.put(w.src, "lib/never.cc", w.wrote["a/x.cc"]), notOnRecord("lib/never.cc"));
  refused("edited recorded file", () => w.put(w.src, "a/x.cc", `${w.wrote["a/x.cc"]}int mine;\n`), notOnRecord("a/x.cc"));
  refused("CRLF rewrite", () => w.put(w.src, "a/x.cc", w.wrote["a/x.cc"].replace(/\n/g, "\r\n")), notOnRecord("a/x.cc"));
  if (process.platform !== "win32") refused("chmod +x", () => fs.chmodSync(path.join(w.src, "a/x.cc"), 0o755), notOnRecord("a/x.cc"));
  refused("deleted recorded file", () => fs.rmSync(path.join(w.src, "a/z.cc")), notOnRecord("a/z.cc"));
  refused("missing record", () => fs.rmSync(path.join(w.src, ".git", "zan-mac-host-writes.json")), notOnRecord("a/x.cc, a/z.cc"));
  refused("corrupt record", () => fs.writeFileSync(path.join(w.src, ".git", "zan-mac-host-writes.json"), "{"), notOnRecord("a/x.cc, a/z.cc"));
  refused("escaping record path", () => {
    const f = path.join(w.src, ".git", "zan-mac-host-writes.json");
    const rec = JSON.parse(fs.readFileSync(f, "utf8"));
    rec.files["../zan-main/engine/patches/manifest.json"] = { blob: "0".repeat(40), mode: "644", tracked: false };
    fs.writeFileSync(f, JSON.stringify(rec));
  }, notOnRecord("a/x.cc, a/z.cc"));
  refused("outside shared lock", () => {}, notOnRecord("a/x.cc, a/z.cc"), { noLock: false });
  refused("staged edit", () => { w.put(w.src, "a/x.cc", "int mine;\n"); w.git(w.src, "add", "a/x.cc"); w.put(w.src, "a/x.cc", w.wrote["a/x.cc"]); }, /staged or unmerged changes \(a\/x\.cc\); nothing was written/);
  for (const marker of ["MERGE_HEAD", "CHERRY_PICK_HEAD", "REVERT_HEAD"]) {
    refused(marker, () => fs.writeFileSync(path.join(w.src, ".git", marker), `${"0".repeat(40)}\n`), /a merge or rebase is under way/);
    fs.rmSync(path.join(w.src, ".git", marker));
  }
  for (const dir of ["rebase-merge", "rebase-apply"]) {
    refused(dir, () => fs.mkdirSync(path.join(w.src, ".git", dir)), /a merge or rebase is under way/);
    fs.rmSync(path.join(w.src, ".git", dir), { recursive: true });
  }

  // Inside lock with ZAN_CHROMIUM_LOCK_HELD=1 works without --no-lock.
  w.leave();
  assert.match(w.build(w.main, { noLock: false, env: { ZAN_CHROMIUM_LOCK_HELD: "1" } }).error?.message ?? "", /STOP_AFTER_APPLY/);

  // User-modified added file is preserved.
  w.leave();
  w.put(w.src, "a/added.cc", "int mine;\n");
  assert.match(w.build(w.main).error?.message ?? "", /STOP_AFTER_APPLY/);
  assert.equal(w.read("a/added.cc"), "int mine;\n");
  assert.equal(w.read("zan/own.cc"), null);

  // Unreset tree or failed checkout refuses to apply; failed applier still records its writes.
  w.leave();
  let r = w.build(w.main, { fake: (args) => (args.includes("checkout") ? "" : undefined) });
  assert.match(r.error?.message ?? "", /Chromium files did not go back to [0-9a-f]{40}/);
  assert.equal(r.applied, 0);
  w.leave();
  r = w.build(w.main, { fake: (args) => { if (args.includes("checkout")) throw new Error("CHECKOUT_FAILED"); } });
  assert.match(r.error?.message ?? "", /CHECKOUT_FAILED/);
  assert.equal(r.applied, 0);
  w.leave();
  r = w.build(w.main, { apply: () => { w.put(w.src, "a/y.cc", w.wrote["a/y.cc"]); throw new Error("APPLY_FAILED"); } });
  assert.match(r.error?.message ?? "", /APPLY_FAILED/);
  assert.deepEqual(Object.keys(readWritesRecord(w.src).files), ["a/y.cc"]);
});

test("resolveChromiumLock and runMacHostBuild lock wrapping / ZAN_CHROMIUM_LOCK_HELD / non-executable handling", (t) => {
  const existsOnly = (...allowed) => (p) => allowed.includes(p);
  assert.equal(resolveChromiumLock({ env: { ZAN_CHROMIUM_LOCK_HELD: "1", ZAN_CHROMIUM_LOCK: "/opt/lock" }, homeDir: "/Users/sf-00", existsSync: existsOnly("/opt/lock") }), "");
  assert.equal(resolveChromiumLock({ env: { ZAN_CHROMIUM_LOCK: "~/custom/lock" }, homeDir: "/Users/sf-00", existsSync: existsOnly("/Users/sf-00/custom/lock") }), "/Users/sf-00/custom/lock");
  assert.equal(resolveChromiumLock({ env: { ZAN_CHROMIUM_LOCK: "custom-lock", PATH: "/usr/bin:/opt/locks" }, homeDir: "/Users/sf-00", existsSync: existsOnly("/opt/locks/custom-lock") }), "/opt/locks/custom-lock");
  assert.throws(() => resolveChromiumLock({ env: { ZAN_CHROMIUM_LOCK: "/missing" }, homeDir: "/Users/sf-00", existsSync: () => false }), /Configured ZAN_CHROMIUM_LOCK is not an executable file/);
  assert.equal(resolveChromiumLock({ env: { PATH: "/usr/bin" }, homeDir: "/Users/sf-00", existsSync: existsOnly("/Users/sf-00/.local/bin/zan-chromium-lock") }), "/Users/sf-00/.local/bin/zan-chromium-lock");
  assert.equal(resolveChromiumLock({ env: { PATH: "/usr/bin" }, homeDir: "/Users/ci", existsSync: () => false }), "");

  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-mac-lock-test-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const lockBin = path.join(tmp, ".local", "bin", "zan-chromium-lock");
  fs.mkdirSync(path.dirname(lockBin), { recursive: true });
  fs.writeFileSync(lockBin, "#!/bin/sh\nexit 0\n");
  fs.chmodSync(lockBin, 0o755);

  const buildOpts = parseBuildArgs(["--out-dir", path.join(tmp, "out"), "--engine-version", "0.5.11-m159.0.8154.113", "--jobs", "6"], { repoDir, env: {}, homeDir: tmp, cpuCount: 8, existsSync: fs.existsSync });
  const calls = [];
  const lockedRes = runMacHostBuild(buildOpts, { run: (cmd, args) => { calls.push({ cmd, args }); return ""; }, log: () => {}, env: {} });
  assert.equal(lockedRes.locked, true);
  assert.equal(calls.length, 1);
  assert.equal(calls[0].cmd, lockBin);
  assert.deepEqual(calls[0].args, buildLockedReenterArgs(buildOpts));

  const heldOpts = parseBuildArgs(["--out-dir", path.join(tmp, "out")], { repoDir, env: { ZAN_CHROMIUM_LOCK_HELD: "1" }, homeDir: tmp, cpuCount: 8, existsSync: fs.existsSync });
  assert.equal(heldOpts.lockCmd, "");
  assert.throws(() => runMacHostBuild(heldOpts, { run: (cmd, args) => (cmd === lockBin ? (() => { throw new Error("re-locked"); })() : args.includes("--porcelain") ? " M engine/VERSION\n" : ""), log: () => {}, env: { ZAN_CHROMIUM_LOCK_HELD: "1" } }), /dirty Zan tree/);

  fs.chmodSync(lockBin, 0o644);
  assert.equal(resolveChromiumLock({ env: {}, homeDir: tmp, existsSync: fs.existsSync }), "");
});

test("build-mac-host --upload-symbols validates env, isolates SENTRY_AUTH_TOKEN, and redacts token on failure", (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-mac-symbols-test-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  assert.throws(() => validateSentrySymbolEnv({ SENTRY_ORG: "afk", SENTRY_PROJECT: "zan" }), /--upload-symbols requires SENTRY_AUTH_TOKEN/);
  assert.throws(() => validateSentrySymbolEnv({ SENTRY_AUTH_TOKEN: "tok" }), /--upload-symbols requires SENTRY_ORG, SENTRY_PROJECT/);

  const failOpts = parseBuildArgs(["--upload-symbols", "--skip-compile"], { repoDir, env: {}, homeDir: tmp, cpuCount: 4, existsSync: () => false });
  assert.throws(() => runMacHostBuild(failOpts, { run: () => { throw new Error("should not run"); }, log: () => {}, env: {} }), /--upload-symbols requires SENTRY_AUTH_TOKEN/);

  const { chromiumSrc, dsymBundle } = makeFakeMacApp(tmp, { withDsym: true });
  const runOpts = parseBuildArgs(["--chromium-src", chromiumSrc, "--out-dir", path.join(tmp, "out"), "--engine-version", "0.5.9-m160.0.8195.45", "--skip-compile", "--upload-symbols"], { repoDir, env: {}, homeDir: tmp, cpuCount: 4, existsSync: () => false });
  const secretTok = "sntrys_fake_secret_token_12345";
  const env = { SENTRY_AUTH_TOKEN: secretTok, SENTRY_ORG: "afk-surf", SENTRY_PROJECT: "zan" };
  const sentryCalls = [];
  let sawTokenInPackageEnv = false;
  const resOk = runMacHostBuild(runOpts, {
    run: makePkgStub(runOpts, (cmd, args, rOpts) => {
      if (cmd === "bash" && args[0].endsWith("package-mac.sh") && rOpts?.env?.SENTRY_AUTH_TOKEN) sawTokenInPackageEnv = true;
      if (cmd === "sentry-cli") { sentryCalls.push({ args, env: rOpts?.env, stdio: rOpts?.stdio }); return `ok (${secretTok})\n`; }
    }),
    log: () => {}, env, computeTreeSha256: () => "c".repeat(64),
  });
  assert.equal(sawTokenInPackageEnv, false);
  assert.equal(resOk.symbolsUploaded, true);
  assert.deepEqual(sentryCalls[0].args, ["debug-files", "upload", dsymBundle]);
  assert.deepEqual(sentryCalls[0].stdio, ["ignore", "pipe", "pipe"]);

  const failLogs = [];
  const resFail = runMacHostBuild(runOpts, {
    run: makePkgStub(runOpts, (cmd) => { if (cmd === "sentry-cli") throw new Error(`net err ${secretTok}`); }),
    log: (m) => failLogs.push(m), env, computeTreeSha256: () => "c".repeat(64),
  });
  assert.equal(resFail.symbolsUploaded, false);
  assert.ok(failLogs.some((l) => l.includes("WARNING: sentry-cli debug-files upload failed") && l.includes("***")));
  assert.equal(failLogs.some((l) => l.includes(secretTok)), false);
});

test("build-mac-host --expect-commit guards HEAD before build, packaging, and receipt", (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-mac-expect-commit-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const wantSha = "a".repeat(40), otherSha = "b".repeat(40);
  for (const bad of [["--expect-commit", "not-a-sha"], ["--expect-commit="], ["--expect-commit", "   "]]) {
    assert.throws(() => parseBuildArgs(bad, { repoDir, env: {}, homeDir: tmp, cpuCount: 4, existsSync: () => false }), /Invalid --expect-commit/);
  }
  assert.doesNotThrow(() => assertExpectedZanCommit(repoDir, wantSha, () => `${wantSha}\n`, undefined, "direct"));

  const { chromiumSrc } = makeFakeMacApp(tmp);
  const runDrift = (outSub, extraArgs, revSeq, wantErr) => {
    const outDir = path.join(tmp, outSub);
    const opts = parseBuildArgs(["--no-lock", "--chromium-src", chromiumSrc, "--out-dir", outDir, "--expect-commit", wantSha, ...extraArgs], { repoDir, env: {}, homeDir: tmp, cpuCount: 4, existsSync: () => false });
    let idx = 0;
    assert.throws(() => runMacHostBuild(opts, {
      run: makePkgStub(opts, (cmd, args) => {
        if (cmd === "git" && args[1] === repoDir && args.includes("rev-parse")) return `${revSeq[Math.min(idx++, revSeq.length - 1)]}\n`;
        if (cmd === "git" && args[1] === chromiumSrc && args.includes("rev-parse")) return `${opts.expectedChromiumCommit}\n`;
        if (!extraArgs.includes("--skip-compile") && cmd !== "bash") return "";
      }),
      log: () => {}, env: {}, computeTreeSha256: () => "c".repeat(64),
    }), wantErr);
    assert.equal(fs.existsSync(path.join(outDir, "darwin-arm64.manifest.json")), false);
  };
  runDrift("out-before", [], [otherSha], /does not match --expect-commit.*before build/);
  runDrift("out-mid-compile", [], [wantSha, otherSha], /does not match --expect-commit.*before packaging/);
  runDrift("out-mid-pkg", ["--skip-compile"], [wantSha, otherSha], /does not match --expect-commit.*before receipt/);
});

test("live compile forwards --force on --allow-args-change and runs ensurePgoProfileFn only on release profile", (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-mac-live-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  for (const [gnProfile, allowArgsChange] of [["default", false], ["default", true], ["release", false]]) {
    const chromiumSrc = path.join(tmp, `chromium-${gnProfile}-${allowArgsChange}`, "src");
    fs.mkdirSync(chromiumSrc, { recursive: true });
    const events = [];
    const opts = parseBuildArgs(
      ["--no-lock", "--chromium-src", chromiumSrc, "--out-dir", path.join(tmp, `out-${gnProfile}-${allowArgsChange}`), "--gn-profile", gnProfile, ...(allowArgsChange ? ["--allow-args-change"] : [])],
      { repoDir, env: {}, homeDir: tmp, cpuCount: 4, existsSync: () => false },
    );
    assert.throws(() => runMacHostBuild(opts, {
      run: (cmd, args) => {
        if (cmd === "git" && args.includes("rev-parse")) return `${opts.expectedChromiumCommit}\n`;
        if (cmd === process.execPath && args[0].endsWith("gen-args.mjs")) {
          events.push(`gen-args:${path.relative(chromiumSrc, args[2])}:${args.includes("--force")}`);
          return "";
        }
        if (cmd === "gn" && args[0] === "gen") { events.push(`gn-gen:${args[1]}`); throw new Error("STOP_AFTER_GN_GEN"); }
        return "";
      },
      ensurePgoProfileFn: (pgoArgs) => events.push(`ensure-pgo:${pgoArgs.platform}`),
      log: () => {}, env: {},
    }), /STOP_AFTER_GN_GEN/);
    const expected = gnProfile === "release"
      ? ["gen-args:out/Release-release/args.gn:false", "ensure-pgo:darwin-arm64", "gn-gen:out/Release-release"]
      : [`gen-args:out/Release/args.gn:${allowArgsChange}`, "gn-gen:out/Release"];
    assert.deepEqual(events, expected);
  }
});
