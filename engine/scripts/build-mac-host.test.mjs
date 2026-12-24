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

test("resolveDeveloperDir follows flag > ZAN_DEVELOPER_DIR > DEVELOPER_DIR > Xcode_27 > Xcode", () => {
  const existsOnly = (...allowed) => (p) => allowed.includes(p);
  assert.equal(
    resolveDeveloperDir({
      flagValue: "/Custom/Xcode/Developer",
      env: { ZAN_DEVELOPER_DIR: "/Env1", DEVELOPER_DIR: "/Env2" },
      existsSync: existsOnly("/Applications/Xcode_27.app/Contents/Developer"),
    }),
    "/Custom/Xcode/Developer",
  );
  assert.equal(
    resolveDeveloperDir({
      env: { ZAN_DEVELOPER_DIR: "/Env1", DEVELOPER_DIR: "/Env2" },
      existsSync: existsOnly("/Applications/Xcode_27.app/Contents/Developer"),
    }),
    "/Env1",
  );
  assert.equal(
    resolveDeveloperDir({
      env: { DEVELOPER_DIR: "/Env2" },
      existsSync: existsOnly("/Applications/Xcode_27.app/Contents/Developer"),
    }),
    "/Env2",
  );
  assert.equal(
    resolveDeveloperDir({
      env: {},
      existsSync: existsOnly(
        "/Applications/Xcode_27.app/Contents/Developer",
        "/Applications/Xcode.app/Contents/Developer",
      ),
    }),
    "/Applications/Xcode_27.app/Contents/Developer",
  );
  assert.equal(
    resolveDeveloperDir({
      env: {},
      existsSync: existsOnly("/Applications/Xcode.app/Contents/Developer"),
    }),
    "/Applications/Xcode.app/Contents/Developer",
  );
  assert.equal(resolveDeveloperDir({ env: {}, existsSync: () => false }), "");
});

test("parseBuildArgs computes dynamic defaults without hardcoded user paths", () => {
  const manifest = JSON.parse(fs.readFileSync(path.join(repoDir, "engine-manifest.json"), "utf8"));
  const ver = fs.readFileSync(path.join(repoDir, "engine", "VERSION"), "utf8").trim();

  const defaults = parseBuildArgs([], {
    repoDir,
    env: {},
    homeDir: "/Users/alice",
    cpuCount: 24,
    existsSync: (p) => p === "/Applications/Xcode_27.app/Contents/Developer",
  });
  assert.equal(defaults.chromiumSrc, "/Users/alice/zan-chromium/src");
  assert.equal(defaults.depotTools, "/Users/alice/depot_tools");
  assert.equal(defaults.developerDir, "/Applications/Xcode_27.app/Contents/Developer");
  assert.equal(defaults.engineVersion, `${manifest.appVersion}-m${ver}`);
  assert.equal(defaults.outDir, path.join(repoDir, "dist", "engine-host"));
  assert.equal(defaults.jobs, 12);
  assert.equal(defaults.expectedChromiumCommit, manifest.chromiumCommit);

  const custom = parseBuildArgs(
    [
      "--chromium-src", "/Volumes/work/chromium/src",
      "--depot-tools=/Volumes/work/depot_tools",
      "--engine-version", "0.5.9-m160.0.8195.45",
      "--jobs", "6",
      "--prev-tarball", "/tmp/zan-engine-0.5.8-m160.0.8195.45-darwin-arm64.tar.gz",
      "--allow-chromium-commit", "0123456789abcdef0123456789abcdef01234567",
      "--skip-compile",
      "--dry-run",
    ],
    { repoDir, env: { ZAN_CHROMIUM_SRC: "/ignored" }, homeDir: "/Users/alice", cpuCount: 4, existsSync: () => false },
  );
  assert.equal(custom.chromiumSrc, "/Volumes/work/chromium/src");
  assert.equal(custom.depotTools, "/Volumes/work/depot_tools");
  assert.equal(custom.engineVersion, "0.5.9-m160.0.8195.45");
  assert.equal(custom.jobs, 6);
  assert.equal(custom.prevEngineVersion, "0.5.8-m160.0.8195.45");
  assert.equal(custom.expectedChromiumCommit, "0123456789abcdef0123456789abcdef01234567");
  assert.equal(custom.skipCompile, true);
  assert.equal(custom.dryRun, true);
});

test("dry-run prints plan without invoking external commands", () => {
  const opts = parseBuildArgs(["--dry-run", "--engine-version", "0.5.9-m160.0.8195.45"], {
    repoDir,
    env: {},
    homeDir: "/Users/bob",
    cpuCount: 8,
    existsSync: () => false,
  });
  let ran = 0;
  const logs = [];
  const res = runMacHostBuild(opts, {
    run: () => { ran++; return ""; },
    log: (m) => logs.push(m),
  });
  assert.equal(ran, 0);
  assert.equal(res.dryRun, true);
  assert.equal(res.plan.jobs, 8);
  assert.match(res.plan.tarballPath, /zan-engine-0\.5\.9-m160\.0\.8195\.45-darwin-arm64\.tar\.gz$/);
  assert.equal(logs.length, 1);
});

test("shouldKeepDelta skips delta when delta.size >= full.size and logs reason", () => {
  const logs = [];
  assert.equal(shouldKeepDelta({ size: 200 }, 200, (m) => logs.push(m)), false);
  assert.equal(shouldKeepDelta({ size: 250 }, 200, (m) => logs.push(m)), false);
  assert.equal(logs.length, 2);
  assert.match(logs[0], /Skipping \.zdelta.*200 bytes >= full tarball 200 bytes/);
  assert.equal(shouldKeepDelta({ size: 199 }, 200, (m) => logs.push(m)), true);
});

test("snapshotTreeFiles and restoreUnchangedMtimes preserve mtime only for unchanged files", (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-mtime-test-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const unchanged = path.join(tmp, "a.cc");
  const changed = path.join(tmp, "b.cc");
  fs.writeFileSync(unchanged, "int a = 1;\n");
  fs.writeFileSync(changed, "int b = 1;\n");
  const oldTime = new Date("2025-01-02T03:04:05.000Z");
  fs.utimesSync(unchanged, oldTime, oldTime);
  fs.utimesSync(changed, oldTime, oldTime);

  const snap = snapshotTreeFiles(tmp, ["a.cc", "b.cc"]);
  // Simulate patch rewrite bumping mtimes to now
  fs.writeFileSync(unchanged, "int a = 1;\n");
  fs.writeFileSync(changed, "int b = 2;\n");

  const stats = restoreUnchangedMtimes(tmp, snap);
  assert.deepEqual(stats, { checked: 2, restored: 1 });
  assert.equal(Math.round(fs.statSync(unchanged).mtimeMs / 1000), Math.round(oldTime.getTime() / 1000));
  assert.notEqual(Math.round(fs.statSync(changed).mtimeMs / 1000), Math.round(oldTime.getTime() / 1000));
});

test("buildManifestSnippet produces canonical darwin-arm64 manifest structure with build receipt", () => {
  const receipt = {
    schemaVersion: 2,
    source: "receipt",
    artifactSha256: "a".repeat(64),
    zanCommit: "1".repeat(40),
    zanTree: "2".repeat(40),
    chromiumCommit: "3".repeat(40),
    overlayDigest: `git-tree:${"4".repeat(40)}`,
    patchDigest: `sha256:${"5".repeat(64)}`,
    gnProfile: "default",
    gnArgsSha256: "6".repeat(64),
    platform: "darwin-arm64",
  };
  const snippet = buildManifestSnippet({
    engineVersion: "0.5.9-m160.0.8195.45",
    tarballPath: "/tmp/out/zan-engine-0.5.9-m160.0.8195.45-darwin-arm64.tar.gz",
    sha256: "a".repeat(64),
    size: 170_000_000,
    treeSha256: "b".repeat(64),
    buildRecord: receipt,
    deltas: [],
  });
  assert.deepEqual(snippet, {
    platform: "darwin-arm64",
    url: "0.5.9-m160.0.8195.45/zan-engine-0.5.9-m160.0.8195.45-darwin-arm64.tar.gz",
    sha256: "a".repeat(64),
    size: 170_000_000,
    treeSha256: "b".repeat(64),
    symbolsUrl: "",
    build: receipt,
    deltas: [],
  });
});

test("skip-compile flow verifies host structure, drops oversized delta, and writes manifest snippet", (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-mac-build-flow-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const ver = fs.readFileSync(path.join(repoDir, "engine", "VERSION"), "utf8").trim();
  const chromiumSrc = path.join(tmp, "chromium", "src");
  const appDir = path.join(chromiumSrc, "out", "Release", "Chromium.app");
  const fwDir = path.join(appDir, "Contents", "Frameworks", "Chromium Framework.framework", "Versions", ver);
  fs.mkdirSync(path.join(appDir, "Contents", "MacOS"), { recursive: true });
  fs.mkdirSync(fwDir, { recursive: true });
  const writeExec = (p, body = "bin") => {
    fs.mkdirSync(path.dirname(p), { recursive: true });
    fs.writeFileSync(p, body);
    fs.chmodSync(p, 0o755);
  };
  writeExec(path.join(appDir, "Contents", "MacOS", "Chromium"));
  writeExec(path.join(fwDir, "Chromium Framework"));
  for (const h of ["Chromium Helper", "Chromium Helper (GPU)", "Chromium Helper (Renderer)", "Chromium Helper (Alerts)"]) {
    writeExec(path.join(fwDir, "Helpers", `${h}.app`, "Contents", "MacOS", h));
  }
  fs.writeFileSync(path.join(chromiumSrc, "out", "Release", "args.gn"), "enable_stripping = true\n");

  const prevTar = path.join(tmp, "zan-engine-0.5.8-m160.0.8195.45-darwin-arm64.tar.gz");
  execFileSync("tar", ["-C", path.join(chromiumSrc, "out", "Release"), "-czf", prevTar, "Chromium.app"]);

  const outDir = path.join(tmp, "out");
  const opts = parseBuildArgs(
    [
      "--chromium-src", chromiumSrc,
      "--out-dir", outDir,
      "--engine-version", "0.5.9-m160.0.8195.45",
      "--prev-tarball", prevTar,
      "--skip-compile",
    ],
    { repoDir, env: {}, homeDir: tmp, cpuCount: 4, existsSync: () => false },
  );

  const logs = [];
  let receiptCalls = 0;
  const res = runMacHostBuild(opts, {
    run: (cmd, args, runOpts) => {
      if (cmd === "git" && args.includes("status") && args.includes("--porcelain")) return "";
      if (cmd === "git" && args.includes("rev-parse") && args.includes("HEAD")) {
        return `${opts.expectedChromiumCommit}\n`;
      }
      if (cmd === "bash" && args[0].endsWith("package-mac.sh")) {
        const rawTar = path.join(args[2], `zan-host-${args[3]}-darwin-arm64.tar.gz`);
        execFileSync("tar", ["-C", path.dirname(args[1]), "-czf", rawTar, path.basename(args[1])]);
        return "";
      }
      return execFileSync(cmd, args, runOpts);
    },
    log: (m) => logs.push(m),
    computeTreeSha256: () => "c".repeat(64),
    buildRecordFn: () => {
      receiptCalls++;
      return { source: "receipt" };
    },
    buildDelta: ({ deltaOut, deltaUrl }) => {
      fs.writeFileSync(deltaOut, Buffer.alloc(999_999));
      return {
        fromEngineVersion: "0.5.8-m160.0.8195.45",
        fromTreeSha256: "d".repeat(64),
        toTreeSha256: "c".repeat(64),
        url: deltaUrl,
        sha256: "e".repeat(64),
        size: 999_999,
        format: "zdelta-v1",
      };
    },
  });

  assert.equal(res.dryRun, false);
  assert.equal(res.snippet.platform, "darwin-arm64");
  assert.equal(res.snippet.treeSha256, "c".repeat(64));
  assert.equal(receiptCalls, 0);
  assert.equal("build" in res.snippet, false);
  assert.ok(logs.some((l) => l.includes("--skip-compile: omitting build receipt (local packaging only)")));
  assert.deepEqual(res.snippet.deltas, []);
  assert.equal(fs.existsSync(path.join(outDir, "darwin-arm64-from-0.5.8-m160.0.8195.45.zdelta")), false);
  assert.equal(fs.existsSync(res.snippetPath), true);
  assert.ok(logs.some((l) => l.includes("Skipping .zdelta")));
});

test("receipt authenticity gate rejects dirty Zan tree and mismatched Chromium HEAD even on --skip-compile", () => {
  assert.throws(
    () => assertCleanZanEngineTree(repoDir, () => " M engine/overlay/chrome/browser/ui/zan/foo.cc\n"),
    /dirty Zan tree/,
  );

  const opts = parseBuildArgs(["--skip-compile", "--chromium-src", "/tmp/fake-chromium/src"], {
    repoDir,
    env: {},
    homeDir: "/tmp",
    cpuCount: 4,
    existsSync: () => false,
  });

  assert.throws(
    () =>
      runMacHostBuild(opts, {
        run: (cmd, args) => {
          if (cmd === "git" && args.includes("--porcelain")) return " M engine-manifest.json\n";
          return "";
        },
        log: () => {},
      }),
    /dirty Zan tree/,
  );

  assert.throws(
    () =>
      runMacHostBuild(opts, {
        run: (cmd, args) => {
          if (cmd === "git" && args.includes("--porcelain")) return "";
          if (cmd === "git" && args.includes("rev-parse")) return `${"f".repeat(40)}\n`;
          return "";
        },
        log: () => {},
      }),
    /Chromium HEAD .* does not match expected commit/,
  );
});

test("readPatchSurface reads all zanOwnedDirs dynamically and collectPatchPaths rejects unexpected Chromium diffs", () => {
  const surface = readPatchSurface(repoDir);
  assert.ok(surface.zanOwnedDirs.length >= 5);
  assert.ok(surface.zanOwnedDirs.includes("gpu/ipc/service/zan"));
  assert.ok(surface.upstreamDirAdditions.length >= 1);

  assert.throws(
    () => collectPatchPaths(repoDir, "/tmp/nonexistent-chromium", () => "chrome/browser/unrelated_local_edit.cc\n"),
    /unexpected local Chromium modifications/,
  );
});

// A warm tree and two Zan commits with real git: main declares a/y.cc alone; a branch also patches a/x.cc, overlays
// a/z.cc, adds a/added.cc and owns zan/. The applier is stood in for (it writes what the branch's patches would), and
// every build stops right after it, so each case reads the bytes on disk as the applier would find them.
function warmTree(t) {
  const root = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), "zan-left-")));
  t.after(() => fs.rmSync(root, { recursive: true, force: true }));
  const git = (cwd, ...args) =>
    execFileSync("git", ["-c", "user.name=t", "-c", "user.email=t@example.com", "-c", "core.autocrlf=false", ...args], { cwd, encoding: "utf8" }).trim();
  const put = (dir, rel, text) => {
    fs.mkdirSync(path.dirname(path.join(dir, rel)), { recursive: true });
    fs.writeFileSync(path.join(dir, rel), text);
  };
  const src = path.join(root, "src");
  const upstream = { "a/x.cc": "int a;\n", "a/y.cc": "int b;\n", "a/z.cc": "int c;\n", "lib/never.cc": "int d;\n" };
  for (const [rel, text] of Object.entries(upstream)) put(src, rel, text);
  git(src, "init", "-q");
  git(src, "add", "-A");
  git(src, "commit", "-q", "-m", "chromium");
  const head = git(src, "rev-parse", "HEAD");

  const zanAt = (name, upstreamPatches, overlay) => {
    const dir = path.join(root, name);
    put(dir, "engine/patches/manifest.json", `${JSON.stringify({ upstreamPatches, overlay }, null, 2)}\n`);
    git(dir, "init", "-q");
    git(dir, "add", "-A");
    git(dir, "commit", "-q", "-m", name);
    return dir;
  };
  const main = zanAt("zan-main", ["a/y.cc"], { zanOwnedDirs: [], upstreamOverwrites: [], upstreamDirAdditions: [] });
  const branch = zanAt("zan-branch", ["a/y.cc", "a/x.cc"], { zanOwnedDirs: ["zan/"], upstreamOverwrites: ["a/z.cc"], upstreamDirAdditions: ["a/added.cc"] });
  const wrote = { "a/x.cc": "int a;  // ZAN\n", "a/y.cc": "int b;  // ZAN\n", "a/z.cc": "int c;  // ZAN overlay\n", "a/added.cc": "int e;\n", "zan/own.cc": "int f;\n" };

  const read = (rel) => (fs.existsSync(path.join(src, rel)) ? fs.readFileSync(path.join(src, rel), "utf8") : null);
  // Runs a build of `repo` up to the applier. `apply` stands in for it; `git` may stand in for chosen git calls.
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
          if (cmd === process.execPath && args[0].endsWith("patch-manifest.mjs")) {
            if (seen.applied++ === 0) apply();
            return "";
          }
          if (cmd === process.execPath && args[0].endsWith("gen-args.mjs")) throw new Error("STOP_AFTER_APPLY");
          const faked = cmd === "git" ? fake(args) : undefined;
          if (faked !== undefined) return faked;
          return execFileSync(cmd, args, { ...o, stdio: o.stdio === "inherit" ? "pipe" : o.stdio });
        },
        log: (m) => seen.logs.push(m),
        env: { PATH: process.env.PATH, ...env },
      });
    } catch (err) {
      seen.error = err;
    }
    return seen;
  };
  // The tree as a finished build of the branch leaves it, record and all, with main the next commit to build.
  const leave = () => {
    git(src, "reset", "-q", "--hard", head);
    git(src, "clean", "-q", "-fd");
    const done = build(branch, { apply: () => { for (const [rel, text] of Object.entries(wrote)) put(src, rel, text); } });
    assert.match(done.error?.message ?? "", /STOP_AFTER_APPLY/);
    for (const [rel, text] of Object.entries(wrote)) assert.equal(read(rel), text);
  };
  return { root, src, git, put, read, upstream, wrote, main, branch, build, leave };
}

test("a build puts back exactly what the build before it left on record, removes the files it added, and records its own writes", (t) => {
  const w = warmTree(t);
  w.leave();
  const record = readWritesRecord(w.src);
  assert.deepEqual(Object.keys(record.files).sort(), ["a/added.cc", "a/x.cc", "a/y.cc", "a/z.cc", "zan/own.cc"]);
  assert.deepEqual(Object.entries(record.files).filter(([, f]) => !f.tracked).map(([rel]) => rel).sort(), ["a/added.cc", "zan/own.cc"]);
  assert.equal(w.git(w.src, "status", "--porcelain", "--", ".git"), "", "the record is not a file of the tree");

  // main does not declare a/x.cc, a/z.cc, a/added.cc or zan/: by the time its patches are applied, all are as upstream.
  let found = null;
  const seen = w.build(w.main, {
    apply: () => {
      found = Object.fromEntries(["a/x.cc", "a/y.cc", "a/z.cc", "a/added.cc", "zan/own.cc", "lib/never.cc"].map((rel) => [rel, w.read(rel)]));
      w.put(w.src, "a/y.cc", w.wrote["a/y.cc"]);
    },
  });
  assert.match(seen.error?.message ?? "", /STOP_AFTER_APPLY/);
  assert.deepEqual(found, {
    "a/x.cc": w.upstream["a/x.cc"], "a/y.cc": w.upstream["a/y.cc"], "a/z.cc": w.upstream["a/z.cc"],
    "a/added.cc": null, "zan/own.cc": null, "lib/never.cc": w.upstream["lib/never.cc"],
  });
  assert.ok(seen.logs.some((l) => /Putting back[^\n]*: a\/x\.cc, a\/z\.cc$/.test(l)), seen.logs.join("\n"));
  assert.ok(seen.logs.some((l) => /Removing files[^\n]*: a\/added\.cc, zan\/own\.cc$/.test(l)), seen.logs.join("\n"));
  assert.deepEqual(Object.keys(readWritesRecord(w.src).files), ["a/y.cc"], "the record now holds what this build wrote, and nothing of the last");
  assert.equal(w.git(w.src, "status", "--porcelain"), "M a/y.cc");
  assert.equal(fs.existsSync(path.join(w.src, "zan")), false, "a directory that held only the last build's files goes with them");
  assert.equal(fs.existsSync(path.join(w.src, "a")), true);
});

test("anything in the tree that is not exactly what a build left on record is refused, and nothing is written", (t) => {
  const w = warmTree(t);
  // Each case starts from the tree a branch build left, changes something, and builds main: the build must stop before
  // the applier runs, with every byte, mode and index entry as the case left it.
  const refused = (name, change, pattern, buildOpts = {}) => {
    w.leave();
    change();
    const before = { status: w.git(w.src, "status", "--porcelain"), staged: w.git(w.src, "diff", "--cached"), tree: w.git(w.src, "ls-files", "-s", "-o", "--exclude-standard") };
    const bytes = Object.fromEntries([...Object.keys(w.wrote), "lib/never.cc"].map((rel) => [rel, w.read(rel)]));
    const modes = Object.fromEntries(Object.keys(bytes).filter((rel) => bytes[rel] !== null).map((rel) => [rel, fs.statSync(path.join(w.src, rel)).mode]));
    const seen = w.build(w.main, buildOpts);
    assert.match(seen.error?.message ?? "", pattern, name);
    assert.equal(seen.applied, 0, `${name}: the applier must not run`);
    assert.deepEqual(Object.fromEntries(Object.keys(bytes).map((rel) => [rel, w.read(rel)])), bytes, `${name}: bytes`);
    assert.deepEqual(Object.fromEntries(Object.keys(modes).map((rel) => [rel, fs.statSync(path.join(w.src, rel)).mode])), modes, `${name}: modes`);
    assert.deepEqual({ status: w.git(w.src, "status", "--porcelain"), staged: w.git(w.src, "diff", "--cached"), tree: w.git(w.src, "ls-files", "-s", "-o", "--exclude-standard") }, before, `${name}: index`);
  };
  const notOnRecord = (rel) => new RegExp(`unexpected local Chromium modifications outside engine/patches/manifest\\.json: ${rel.replace(/[.]/g, "\\.")} \\(`);

  refused("a recorded build's bytes written by hand into a path no manifest ever declared",
    () => w.put(w.src, "lib/never.cc", w.wrote["a/x.cc"]), notOnRecord("lib/never.cc"));
  refused("an edit on top of what the build left", () => w.put(w.src, "a/x.cc", `${w.wrote["a/x.cc"]}int mine;\n`), notOnRecord("a/x.cc"));
  refused("the build's bytes with their line endings rewritten",
    () => w.put(w.src, "a/x.cc", w.wrote["a/x.cc"].replace(/\n/g, "\r\n")), notOnRecord("a/x.cc"));
  if (process.platform !== "win32") {
    refused("the build's bytes made executable", () => fs.chmodSync(path.join(w.src, "a/x.cc"), 0o755), notOnRecord("a/x.cc"));
  }
  refused("a recorded file deleted", () => fs.rmSync(path.join(w.src, "a/z.cc")), notOnRecord("a/z.cc"));
  refused("a tree with no record (built by an older script)",
    () => fs.rmSync(path.join(w.src, ".git", "zan-mac-host-writes.json")), notOnRecord("a/x.cc, a/z.cc"));
  refused("a record that does not parse",
    () => fs.writeFileSync(path.join(w.src, ".git", "zan-mac-host-writes.json"), "{"), notOnRecord("a/x.cc, a/z.cc"));
  refused("a record that names a path outside the tree", () => {
    const file = path.join(w.src, ".git", "zan-mac-host-writes.json");
    const rec = JSON.parse(fs.readFileSync(file, "utf8"));
    rec.files["../zan-main/engine/patches/manifest.json"] = { blob: "0".repeat(40), mode: "644", tracked: false };
    fs.writeFileSync(file, JSON.stringify(rec));
  }, notOnRecord("a/x.cc, a/z.cc"));
  refused("a build outside the shared lock", () => {}, notOnRecord("a/x.cc, a/z.cc"), { noLock: false });

  // A staged change would survive `git checkout -- a/x.cc` and be compiled: refused before the record is even read.
  refused("a staged edit under the build's bytes", () => {
    w.put(w.src, "a/x.cc", "int mine;\n");
    w.git(w.src, "add", "a/x.cc");
    w.put(w.src, "a/x.cc", w.wrote["a/x.cc"]);
  }, /staged or unmerged changes \(a\/x\.cc\); nothing was written/);
  refused("a staged edit of a file the manifest declares", () => w.git(w.src, "add", "a/y.cc"), /staged or unmerged changes \(a\/y\.cc\)/);
  for (const name of ["MERGE_HEAD", "CHERRY_PICK_HEAD", "REVERT_HEAD"]) {
    refused(`${name} present`, () => fs.writeFileSync(path.join(w.src, ".git", name), `${"0".repeat(40)}\n`), /a merge or rebase is under way/);
    fs.rmSync(path.join(w.src, ".git", name));
  }
  for (const name of ["rebase-merge", "rebase-apply"]) {
    refused(`${name} present`, () => fs.mkdirSync(path.join(w.src, ".git", name)), /a merge or rebase is under way/);
    fs.rmSync(path.join(w.src, ".git", name), { recursive: true });
  }

  // Inside the lock as the lock tool marks it, the record is acted on without --no-lock.
  w.leave();
  assert.match(w.build(w.main, { noLock: false, env: { ZAN_CHROMIUM_LOCK_HELD: "1" } }).error?.message ?? "", /STOP_AFTER_APPLY/);
});

test("a file the last build added and someone changed since is left where it is", (t) => {
  const w = warmTree(t);
  w.leave();
  w.put(w.src, "a/added.cc", "int mine;\n");
  const seen = w.build(w.main);
  assert.match(seen.error?.message ?? "", /STOP_AFTER_APPLY/);
  assert.equal(w.read("a/added.cc"), "int mine;\n");
  assert.equal(w.read("zan/own.cc"), null);
  assert.ok(seen.logs.some((l) => /Leaving files[^\n]*: a\/added\.cc$/.test(l)), seen.logs.join("\n"));
});

test("patches are not applied over a tree that did not go back to the pinned commit", (t) => {
  const w = warmTree(t);
  // The reset reports success and does nothing.
  w.leave();
  let seen = w.build(w.main, { fake: (args) => (args.includes("checkout") ? "" : undefined) });
  assert.match(seen.error?.message ?? "", /Chromium files did not go back to [0-9a-f]{40}, not applying patches: a\/x\.cc, a\/y\.cc, a\/z\.cc/);
  assert.equal(seen.applied, 0);
  assert.equal(w.read("a/added.cc"), w.wrote["a/added.cc"], "nothing is removed before the tracked files are known to be back");
  // The reset fails.
  w.leave();
  seen = w.build(w.main, { fake: (args) => { if (args.includes("checkout")) throw new Error("CHECKOUT_FAILED"); } });
  assert.match(seen.error?.message ?? "", /CHECKOUT_FAILED/);
  assert.equal(seen.applied, 0);
  // The applier fails after writing: what it wrote is on record all the same, so the next build can put it back.
  w.leave();
  seen = w.build(w.main, { apply: () => { w.put(w.src, "a/y.cc", w.wrote["a/y.cc"]); throw new Error("APPLY_FAILED"); } });
  assert.match(seen.error?.message ?? "", /APPLY_FAILED/);
  assert.deepEqual(Object.keys(readWritesRecord(w.src).files), ["a/y.cc"]);
});

test("inferPrevEngineVersion returns empty string for non-standard tarball names without silent fallback", () => {
  assert.equal(inferPrevEngineVersion("/tmp/zan-engine-0.5.8-m160.0.8195.45-darwin-arm64.tar.gz"), "0.5.8-m160.0.8195.45");
  assert.equal(inferPrevEngineVersion("/tmp/custom-prev.tar.gz"), "");

  const opts = parseBuildArgs(["--prev-tarball", "/tmp/custom-prev.tar.gz"], {
    repoDir,
    env: {},
    homeDir: "/tmp",
    cpuCount: 4,
    existsSync: () => false,
  });
  assert.equal(opts.prevEngineVersion, "");
});

test("buildCompileCommand runs autoninja with requested jobs", () => {
  const defaultOpts = parseBuildArgs(["--jobs", "10"], {
    repoDir,
    env: {},
    homeDir: "/Users/alice",
    cpuCount: 16,
    existsSync: () => false,
  });
  assert.deepEqual(buildCompileCommand(defaultOpts), {
    bin: "nice",
    args: ["-n", "10", "autoninja", "-j", "10", "-C", "out/Release", "chrome"],
  });
});

test("resolveGitCachePath preserves GIT_CACHE_PATH and falls back to ~/zan-git-cache when present", () => {
  assert.equal(
    resolveGitCachePath({
      env: { GIT_CACHE_PATH: "/Volumes/ssd/git-cache" },
      homeDir: "/Users/alice",
      existsSync: () => true,
    }),
    "/Volumes/ssd/git-cache",
  );
  assert.equal(
    resolveGitCachePath({
      env: {},
      homeDir: "/Users/alice",
      existsSync: (p) => p === "/Users/alice/zan-git-cache",
    }),
    "/Users/alice/zan-git-cache",
  );
  assert.equal(
    resolveGitCachePath({
      env: {},
      homeDir: "/Users/alice",
      existsSync: () => false,
    }),
    "",
  );
});

test("manifest-out writes manifest JSON to nested path and buildEnv forwards GIT_CACHE_PATH", (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-mac-manifest-out-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const ver = fs.readFileSync(path.join(repoDir, "engine", "VERSION"), "utf8").trim();
  const chromiumSrc = path.join(tmp, "chromium", "src");
  const appDir = path.join(chromiumSrc, "out", "Release", "Chromium.app");
  const fwDir = path.join(appDir, "Contents", "Frameworks", "Chromium Framework.framework", "Versions", ver);
  fs.mkdirSync(path.join(appDir, "Contents", "MacOS"), { recursive: true });
  fs.mkdirSync(fwDir, { recursive: true });
  const writeExec = (p, body = "bin") => {
    fs.mkdirSync(path.dirname(p), { recursive: true });
    fs.writeFileSync(p, body);
    fs.chmodSync(p, 0o755);
  };
  writeExec(path.join(appDir, "Contents", "MacOS", "Chromium"));
  writeExec(path.join(fwDir, "Chromium Framework"));
  for (const h of ["Chromium Helper", "Chromium Helper (GPU)", "Chromium Helper (Renderer)", "Chromium Helper (Alerts)"]) {
    writeExec(path.join(fwDir, "Helpers", `${h}.app`, "Contents", "MacOS", h));
  }
  fs.writeFileSync(path.join(chromiumSrc, "out", "Release", "args.gn"), "enable_stripping = true\n");
  const gitCacheDir = path.join(tmp, "zan-git-cache");
  fs.mkdirSync(gitCacheDir, { recursive: true });

  const outDir = path.join(tmp, "out");
  const manifestOut = path.join(tmp, "nested", "dir", "darwin-arm64.json");
  const opts = parseBuildArgs(
    [
      "--chromium-src",
      chromiumSrc,
      "--out-dir",
      outDir,
      "--manifest-out",
      manifestOut,
      "--engine-version",
      "0.5.9-m160.0.8195.45",
      "--skip-compile",
    ],
    { repoDir, env: {}, homeDir: tmp, cpuCount: 4, existsSync: fs.existsSync },
  );
  assert.equal(opts.gitCachePath, gitCacheDir);

  let seenGitCacheEnv = "";
  const res = runMacHostBuild(opts, {
    run: (cmd, args, runOpts) => {
      if (cmd === "git" && args.includes("status") && args.includes("--porcelain")) return "";
      if (cmd === "git" && args.includes("rev-parse") && args.includes("HEAD")) {
        return `${opts.expectedChromiumCommit}\n`;
      }
      if (cmd === "bash" && args[0].endsWith("package-mac.sh")) {
        seenGitCacheEnv = runOpts?.env?.GIT_CACHE_PATH || "";
        const rawTar = path.join(args[2], `zan-host-${args[3]}-darwin-arm64.tar.gz`);
        execFileSync("tar", ["-C", path.dirname(args[1]), "-czf", rawTar, path.basename(args[1])]);
        return "";
      }
      return execFileSync(cmd, args, runOpts);
    },
    log: () => {},
    computeTreeSha256: () => "c".repeat(64),
  });

  assert.equal(seenGitCacheEnv, gitCacheDir);
  assert.equal(res.manifestOut, manifestOut);
  assert.equal(fs.existsSync(manifestOut), true);
  assert.deepEqual(JSON.parse(fs.readFileSync(manifestOut, "utf8")), res.snippet);
});

test("resolveChromiumLock respects ZAN_CHROMIUM_LOCK_HELD, ZAN_CHROMIUM_LOCK, PATH, and ~/.local/bin fallback", () => {
  const existsOnly = (...allowed) => (p) => allowed.includes(p);

  assert.equal(
    resolveChromiumLock({
      env: { ZAN_CHROMIUM_LOCK_HELD: "1", ZAN_CHROMIUM_LOCK: "/opt/bin/zan-chromium-lock" },
      homeDir: "/Users/sf-00",
      existsSync: existsOnly("/opt/bin/zan-chromium-lock", "/Users/sf-00/.local/bin/zan-chromium-lock"),
    }),
    "",
    "must not re-acquire lock when ZAN_CHROMIUM_LOCK_HELD=1",
  );

  assert.equal(
    resolveChromiumLock({
      env: { ZAN_CHROMIUM_LOCK: "~/custom/zan-chromium-lock" },
      homeDir: "/Users/sf-00",
      existsSync: existsOnly("/Users/sf-00/custom/zan-chromium-lock"),
    }),
    "/Users/sf-00/custom/zan-chromium-lock",
  );

  assert.equal(
    resolveChromiumLock({
      env: { ZAN_CHROMIUM_LOCK: "custom-lock", PATH: "/usr/bin:/opt/locks" },
      homeDir: "/Users/sf-00",
      existsSync: existsOnly("/opt/locks/custom-lock"),
    }),
    "/opt/locks/custom-lock",
    "explicit bare ZAN_CHROMIUM_LOCK command name must resolve via PATH",
  );

  assert.throws(
    () =>
      resolveChromiumLock({
        env: { ZAN_CHROMIUM_LOCK: "/nonexistent/zan-chromium-lock" },
        homeDir: "/Users/sf-00",
        existsSync: () => false,
      }),
    /Configured ZAN_CHROMIUM_LOCK is not an executable file/,
    "explicit invalid ZAN_CHROMIUM_LOCK path must fail closed instead of silently running unlocked",
  );

  assert.throws(
    () =>
      resolveChromiumLock({
        env: { ZAN_CHROMIUM_LOCK: "missing-lock-cmd", PATH: "/usr/bin" },
        homeDir: "/Users/sf-00",
        existsSync: () => false,
      }),
    /Configured ZAN_CHROMIUM_LOCK is not an executable file/,
    "explicit missing bare ZAN_CHROMIUM_LOCK command must fail closed",
  );

  assert.equal(
    resolveChromiumLock({
      env: { PATH: "/usr/bin:/Users/sf-00/.local/bin" },
      homeDir: "/Users/sf-00",
      existsSync: existsOnly("/Users/sf-00/.local/bin/zan-chromium-lock"),
    }),
    "/Users/sf-00/.local/bin/zan-chromium-lock",
  );

  assert.equal(
    resolveChromiumLock({
      env: { PATH: "/usr/bin" },
      homeDir: "/Users/sf-00",
      existsSync: existsOnly("/Users/sf-00/.local/bin/zan-chromium-lock"),
    }),
    "/Users/sf-00/.local/bin/zan-chromium-lock",
  );

  assert.equal(
    resolveChromiumLock({
      env: { PATH: "/usr/bin" },
      homeDir: "/Users/ci",
      existsSync: () => false,
    }),
    "",
    "must be transparent on machines without zan-chromium-lock (e.g. CI)",
  );
});

test("runMacHostBuild wraps non-dry-run builds with zan-chromium-lock unless already held or --no-lock", (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-mac-lock-test-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));

  const lockBin = path.join(tmp, ".local", "bin", "zan-chromium-lock");
  fs.mkdirSync(path.dirname(lockBin), { recursive: true });
  fs.writeFileSync(lockBin, "#!/bin/sh\nexit 0\n");
  fs.chmodSync(lockBin, 0o755);

  const outDir = path.join(tmp, "out");
  fs.mkdirSync(outDir, { recursive: true });

  // 1) --dry-run skips lock invocation but surfaces lockCmd in plan.
  const dryOpts = parseBuildArgs(["--dry-run", "--out-dir", outDir, "--engine-version", "0.5.11-m159.0.8154.113"], {
    repoDir,
    env: {},
    homeDir: tmp,
    cpuCount: 8,
    existsSync: fs.existsSync,
  });
  assert.equal(dryOpts.lockCmd, lockBin);
  let dryRuns = 0;
  const dryRes = runMacHostBuild(dryOpts, {
    run: () => {
      dryRuns++;
      return "";
    },
    log: () => {},
    env: {},
  });
  assert.equal(dryRuns, 0);
  assert.equal(dryRes.plan.lockCmd, lockBin);

  // 2) Direct run without ZAN_CHROMIUM_LOCK_HELD wraps entire build via zan-chromium-lock --label ... -- node build-mac-host.mjs --no-lock ...
  const buildOpts = parseBuildArgs(["--out-dir", outDir, "--engine-version", "0.5.11-m159.0.8154.113", "--jobs", "6"], {
    repoDir,
    env: {},
    homeDir: tmp,
    cpuCount: 8,
    existsSync: fs.existsSync,
  });
  const calls = [];
  const lockedRes = runMacHostBuild(buildOpts, {
    run: (cmd, args) => {
      calls.push({ cmd, args });
      return "";
    },
    log: () => {},
    env: {},
  });
  assert.equal(lockedRes.locked, true);
  assert.equal(calls.length, 1);
  assert.equal(calls[0].cmd, lockBin);
  assert.deepEqual(calls[0].args, buildLockedReenterArgs(buildOpts));
  assert.equal(calls[0].args[0], "--label");
  assert.equal(calls[0].args[1], "build-mac-host:0.5.11-m159.0.8154.113");
  assert.equal(calls[0].args[2], "--");
  assert.ok(calls[0].args.includes("--no-lock"), "re-entered command must pass --no-lock to prevent recursion");

  // 3) When ZAN_CHROMIUM_LOCK_HELD=1 (e.g. called from ensure-mac-host.mjs), do NOT invoke lockBin.
  const heldOpts = parseBuildArgs(["--out-dir", outDir, "--engine-version", "0.5.11-m159.0.8154.113"], {
    repoDir,
    env: { ZAN_CHROMIUM_LOCK_HELD: "1" },
    homeDir: tmp,
    cpuCount: 8,
    existsSync: fs.existsSync,
  });
  assert.equal(heldOpts.lockCmd, "");
  assert.throws(
    () =>
      runMacHostBuild(heldOpts, {
        run: (cmd, args) => {
          if (cmd === lockBin) throw new Error("must not re-invoke zan-chromium-lock when ZAN_CHROMIUM_LOCK_HELD=1");
          if (cmd === "git" && args.includes("--porcelain")) return " M engine/VERSION\n";
          return "";
        },
        log: () => {},
        env: { ZAN_CHROMIUM_LOCK_HELD: "1" },
      }),
    /dirty Zan tree/,
  );

  // 4) Non-executable lock file is ignored.
  fs.chmodSync(lockBin, 0o644);
  assert.equal(
    resolveChromiumLock({ env: {}, homeDir: tmp, existsSync: fs.existsSync }),
    "",
    "non-executable zan-chromium-lock must be ignored",
  );
});

test("build-mac-host --upload-symbols parses, forwards through lock re-entry, validates env, and uploads out/Release/*.dSYM without leaking tokens", (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-mac-symbols-test-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));

  const defaultOpts = parseBuildArgs([], { repoDir, env: {}, homeDir: tmp, cpuCount: 4, existsSync: () => false });
  assert.equal(defaultOpts.uploadSymbols, false);

  const symOpts = parseBuildArgs(["--gn-profile", "release", "--upload-symbols", "--dry-run"], {
    repoDir,
    env: {},
    homeDir: tmp,
    cpuCount: 4,
    existsSync: () => false,
  });
  assert.equal(symOpts.gnProfile, "release");
  assert.equal(symOpts.uploadSymbols, true);
  assert.ok(buildLockedReenterArgs(symOpts).includes("--upload-symbols"));

  const dryRes = runMacHostBuild(symOpts, { run: () => { throw new Error("dry-run must not run"); }, log: () => {}, env: {} });
  assert.equal(dryRes.dryRun, true);
  assert.equal(dryRes.plan.uploadSymbols, true);
  assert.ok(dryRes.plan.steps.some((s) => s.includes("sentry-cli debug-files upload out/Release-release/*.dSYM")));

  assert.throws(
    () => validateSentrySymbolEnv({ SENTRY_ORG: "afk", SENTRY_PROJECT: "zan" }),
    /--upload-symbols requires SENTRY_AUTH_TOKEN/,
  );
  assert.throws(
    () => validateSentrySymbolEnv({ SENTRY_AUTH_TOKEN: "tok" }),
    /--upload-symbols requires SENTRY_ORG, SENTRY_PROJECT/,
  );

  // Non-dry-run missing Sentry env fails fast before invoking git/build.
  const failOpts = parseBuildArgs(["--upload-symbols", "--skip-compile"], {
    repoDir,
    env: {},
    homeDir: tmp,
    cpuCount: 4,
    existsSync: () => false,
  });
  assert.throws(
    () => runMacHostBuild(failOpts, { run: () => { throw new Error("must fail before running commands"); }, log: () => {}, env: {} }),
    /--upload-symbols requires SENTRY_AUTH_TOKEN, SENTRY_ORG, SENTRY_PROJECT/,
  );

  // Full skip-compile flow with fake out/Release/*.dSYM invokes sentry-cli and redacts token on failure.
  const ver = fs.readFileSync(path.join(repoDir, "engine", "VERSION"), "utf8").trim();
  const chromiumSrc = path.join(tmp, "chromium", "src");
  const releaseDir = path.join(chromiumSrc, "out", "Release");
  const appDir = path.join(releaseDir, "Chromium.app");
  const fwDir = path.join(appDir, "Contents", "Frameworks", "Chromium Framework.framework", "Versions", ver);
  fs.mkdirSync(path.join(appDir, "Contents", "MacOS"), { recursive: true });
  fs.mkdirSync(fwDir, { recursive: true });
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
  const dsymBundle = path.join(releaseDir, "Chromium Framework.dSYM");
  fs.mkdirSync(dsymBundle, { recursive: true });

  const outDir = path.join(tmp, "out");
  const runOpts = parseBuildArgs(
    ["--chromium-src", chromiumSrc, "--out-dir", outDir, "--engine-version", "0.5.9-m160.0.8195.45", "--skip-compile", "--upload-symbols"],
    { repoDir, env: {}, homeDir: tmp, cpuCount: 4, existsSync: () => false },
  );
  const secretTok = "sntrys_fake_secret_token_12345";
  const sentryCalls = [];
  let sawTokenInPackageEnv = false;
  const resOk = runMacHostBuild(runOpts, {
    run: (cmd, args, rOpts) => {
      if (cmd === "git" && args.includes("--porcelain")) return "";
      if (cmd === "git" && args.includes("rev-parse")) return `${runOpts.expectedChromiumCommit}\n`;
      if (cmd === "bash" && args[0].endsWith("package-mac.sh")) {
        if (rOpts?.env?.SENTRY_AUTH_TOKEN) sawTokenInPackageEnv = true;
        const rawTar = path.join(args[2], `zan-host-${args[3]}-darwin-arm64.tar.gz`);
        execFileSync("tar", ["-C", path.dirname(args[1]), "-czf", rawTar, path.basename(args[1])]);
        return "";
      }
      if (cmd === "sentry-cli") {
        sentryCalls.push({ args, env: rOpts?.env, stdio: rOpts?.stdio });
        return `uploaded ok (${secretTok})\n`;
      }
      return execFileSync(cmd, args, rOpts);
    },
    log: () => {},
    env: { SENTRY_AUTH_TOKEN: secretTok, SENTRY_ORG: "afk-surf", SENTRY_PROJECT: "zan" },
    computeTreeSha256: () => "c".repeat(64),
  });
  assert.equal(sawTokenInPackageEnv, false, "buildEnv must not expose SENTRY_AUTH_TOKEN to non-sentry-cli steps");
  assert.equal(resOk.symbolsUploaded, true);
  assert.equal(sentryCalls.length, 1);
  assert.deepEqual(sentryCalls[0].args, ["debug-files", "upload", dsymBundle]);
  assert.deepEqual(sentryCalls[0].stdio, ["ignore", "pipe", "pipe"], "sentry-cli must capture output for token redaction instead of stdio: inherit");
  assert.equal(sentryCalls[0].env.SENTRY_ORG, "afk-surf");
  assert.equal(sentryCalls[0].env.SENTRY_PROJECT, "zan");

  // Failure path must be non-fatal and redact SENTRY_AUTH_TOKEN.
  const failLogs = [];
  const resFail = runMacHostBuild(runOpts, {
    run: (cmd, args, rOpts) => {
      if (cmd === "git" && args.includes("--porcelain")) return "";
      if (cmd === "git" && args.includes("rev-parse")) return `${runOpts.expectedChromiumCommit}\n`;
      if (cmd === "bash" && args[0].endsWith("package-mac.sh")) {
        const rawTar = path.join(args[2], `zan-host-${args[3]}-darwin-arm64.tar.gz`);
        execFileSync("tar", ["-C", path.dirname(args[1]), "-czf", rawTar, path.basename(args[1])]);
        return "";
      }
      if (cmd === "sentry-cli") {
        throw new Error(`network error with token ${secretTok}`);
      }
      return execFileSync(cmd, args, rOpts);
    },
    log: (m) => failLogs.push(m),
    env: { SENTRY_AUTH_TOKEN: secretTok, SENTRY_ORG: "afk-surf", SENTRY_PROJECT: "zan" },
    computeTreeSha256: () => "c".repeat(64),
  });
  assert.equal(resFail.symbolsUploaded, false);
  assert.ok(failLogs.some((l) => l.includes("WARNING: sentry-cli debug-files upload failed") && l.includes("***")));
  assert.equal(failLogs.some((l) => l.includes(secretTok)), false, "token must never appear in logs");
});

test("build-mac-host --allow-args-change defaults false and forwards --force to gen-args.mjs when set", (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-mac-allow-args-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));

  const defaultOpts = parseBuildArgs(["--dry-run"], { repoDir, env: {}, homeDir: tmp, cpuCount: 4, existsSync: () => false });
  assert.equal(defaultOpts.allowArgsChange, false);
  assert.equal(buildLockedReenterArgs(defaultOpts).includes("--allow-args-change"), false);
  const dryDefault = runMacHostBuild(defaultOpts, { run: () => { throw new Error("dry-run must not run"); }, log: () => {}, env: {} });
  assert.equal(dryDefault.plan.allowArgsChange, false);
  assert.ok(dryDefault.plan.steps.includes("gen-args.mjs mac --profile default"));

  const forceOpts = parseBuildArgs(["--allow-args-change", "--dry-run"], { repoDir, env: {}, homeDir: tmp, cpuCount: 4, existsSync: () => false });
  assert.equal(forceOpts.allowArgsChange, true);
  assert.ok(buildLockedReenterArgs(forceOpts).includes("--allow-args-change"));
  const dryForce = runMacHostBuild(forceOpts, { run: () => { throw new Error("dry-run must not run"); }, log: () => {}, env: {} });
  assert.equal(dryForce.plan.allowArgsChange, true);
  assert.ok(dryForce.plan.steps.includes("gen-args.mjs mac --profile default --force"));

  // Verify live compile invocation omits --force by default and passes --force with --allow-args-change.
  for (const allowArgsChange of [false, true]) {
    const chromiumSrc = path.join(tmp, `chromium-${allowArgsChange ? "force" : "default"}`, "src");
    fs.mkdirSync(chromiumSrc, { recursive: true });
    const genArgsCalls = [];
    const opts = parseBuildArgs(
      ["--no-lock", "--chromium-src", chromiumSrc, "--out-dir", path.join(tmp, "out"), ...(allowArgsChange ? ["--allow-args-change"] : [])],
      { repoDir, env: {}, homeDir: tmp, cpuCount: 4, existsSync: () => false },
    );
    assert.throws(
      () =>
        runMacHostBuild(opts, {
          run: (cmd, args) => {
            if (cmd === "git" && args.includes("--porcelain")) return "";
            if (cmd === "git" && args.includes("rev-parse")) return `${opts.expectedChromiumCommit}\n`;
            if (cmd === "git" && args.includes("diff")) return "";
            if (cmd === "git" && args.includes("checkout")) return "";
            if (cmd === process.execPath && args[0].endsWith("patch-manifest.mjs")) return "";
            if (cmd === process.execPath && args[0].endsWith("gen-args.mjs")) {
              genArgsCalls.push(args);
              throw new Error("STOP_AFTER_GEN_ARGS");
            }
            return "";
          },
          log: () => {},
          env: {},
        }),
      /STOP_AFTER_GEN_ARGS/,
    );
    assert.equal(genArgsCalls.length, 1);
    assert.equal(genArgsCalls[0].includes("--force"), allowArgsChange);
  }
});

test("build-mac-host --expect-commit validates 40-hex, forwards through lock re-entry, and guards HEAD before build, packaging, and receipt", (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-mac-expect-commit-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));

  const wantSha = "a".repeat(40);
  const otherSha = "b".repeat(40);

  for (const badArgv of [
    ["--expect-commit", "not-a-sha"],
    ["--expect-commit="],
    ["--expect-commit", ""],
    ["--expect-commit", "   "],
  ]) {
    assert.throws(
      () => parseBuildArgs(badArgv, { repoDir, env: {}, homeDir: tmp, cpuCount: 4, existsSync: () => false }),
      /Invalid --expect-commit/,
      `must reject ${JSON.stringify(badArgv)}`,
    );
  }
  assert.equal(
    parseBuildArgs(["--dry-run"], { repoDir, env: {}, homeDir: tmp, cpuCount: 4, existsSync: () => false }).expectCommit,
    "",
  );

  const opts = parseBuildArgs(["--expect-commit", wantSha.toUpperCase(), "--dry-run"], {
    repoDir, env: {}, homeDir: tmp, cpuCount: 4, existsSync: () => false,
  });
  assert.equal(opts.expectCommit, wantSha);
  const reenter = buildLockedReenterArgs(opts);
  const idx = reenter.indexOf("--expect-commit");
  assert.ok(idx >= 0 && reenter[idx + 1] === wantSha, "lock re-entry must forward --expect-commit");

  const dryRes = runMacHostBuild(opts, { run: () => { throw new Error("dry-run must not run"); }, log: () => {}, env: {} });
  assert.equal(dryRes.plan.expectCommit, wantSha);

  // 1) HEAD mismatch before build -> fails immediately before checking Chromium HEAD or compiling.
  const outBefore = path.join(tmp, "out-before");
  let chromiumChecked = false;
  const beforeOpts = parseBuildArgs(["--no-lock", "--out-dir", outBefore, "--expect-commit", wantSha], {
    repoDir, env: {}, homeDir: tmp, cpuCount: 4, existsSync: () => false,
  });
  assert.throws(
    () =>
      runMacHostBuild(beforeOpts, {
        run: (cmd, args) => {
          if (cmd === "git" && args.includes("--porcelain")) return "";
          if (cmd === "git" && args[1] === repoDir && args.includes("rev-parse")) return `${otherSha}\n`;
          chromiumChecked = true;
          return `${beforeOpts.expectedChromiumCommit}\n`;
        },
        log: () => {},
        env: {},
      }),
    /does not match --expect-commit.*before build/,
  );
  assert.equal(chromiumChecked, false);
  assert.equal(fs.existsSync(path.join(outBefore, "darwin-arm64.manifest.json")), false);

  // 2) HEAD matches before build, drifts during compile -> fails before packaging, 0 manifest written.
  const chromiumSrc = path.join(tmp, "chromium", "src");
  const ver = fs.readFileSync(path.join(repoDir, "engine", "VERSION"), "utf8").trim();
  const releaseDir = path.join(chromiumSrc, "out", "Release");
  const appDir = path.join(releaseDir, "Chromium.app");
  const fwDir = path.join(appDir, "Contents", "Frameworks", "Chromium Framework.framework", "Versions", ver);
  fs.mkdirSync(path.join(appDir, "Contents", "MacOS"), { recursive: true });
  fs.mkdirSync(fwDir, { recursive: true });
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

  const outMidCompile = path.join(tmp, "out-mid-compile");
  let zanRevCalls = 0;
  let packageCalled = false;
  const compileOpts = parseBuildArgs(
    ["--no-lock", "--chromium-src", chromiumSrc, "--out-dir", outMidCompile, "--expect-commit", wantSha],
    { repoDir, env: {}, homeDir: tmp, cpuCount: 4, existsSync: () => false },
  );
  assert.throws(
    () =>
      runMacHostBuild(compileOpts, {
        run: (cmd, args) => {
          if (cmd === "git" && args.includes("--porcelain")) return "";
          if (cmd === "git" && args[1] === repoDir && args.includes("rev-parse")) {
            zanRevCalls++;
            return zanRevCalls === 1 ? `${wantSha}\n` : `${otherSha}\n`;
          }
          if (cmd === "git" && args[1] === chromiumSrc && args.includes("rev-parse")) return `${compileOpts.expectedChromiumCommit}\n`;
          if (cmd === "bash" && args[0].endsWith("package-mac.sh")) {
            packageCalled = true;
            return "";
          }
          return "";
        },
        log: () => {},
        env: {},
      }),
    /does not match --expect-commit.*before packaging/,
  );
  assert.equal(packageCalled, false);
  assert.equal(fs.existsSync(path.join(outMidCompile, "darwin-arm64.manifest.json")), false);

  // 3) HEAD drifts during packaging (--skip-compile) -> fails before receipt/manifest write.
  const outMidPkg = path.join(tmp, "out-mid-pkg");
  const manifestOut = path.join(outMidPkg, "custom.manifest.json");
  let skipRevCalls = 0;
  const skipOpts = parseBuildArgs(
    ["--no-lock", "--skip-compile", "--chromium-src", chromiumSrc, "--out-dir", outMidPkg, "--manifest-out", manifestOut, "--expect-commit", wantSha],
    { repoDir, env: {}, homeDir: tmp, cpuCount: 4, existsSync: () => false },
  );
  assert.throws(
    () =>
      runMacHostBuild(skipOpts, {
        run: (cmd, args, rOpts) => {
          if (cmd === "git" && args.includes("--porcelain")) return "";
          if (cmd === "git" && args[1] === repoDir && args.includes("rev-parse")) {
            skipRevCalls++;
            return skipRevCalls === 1 ? `${wantSha}\n` : `${otherSha}\n`;
          }
          if (cmd === "git" && args[1] === chromiumSrc && args.includes("rev-parse")) return `${skipOpts.expectedChromiumCommit}\n`;
          if (cmd === "bash" && args[0].endsWith("package-mac.sh")) {
            const rawTar = path.join(args[2], `zan-host-${args[3]}-darwin-arm64.tar.gz`);
            execFileSync("tar", ["-C", path.dirname(args[1]), "-czf", rawTar, path.basename(args[1])]);
            return "";
          }
          return execFileSync(cmd, args, rOpts);
        },
        log: () => {},
        env: {},
        computeTreeSha256: () => "c".repeat(64),
      }),
    /does not match --expect-commit.*before receipt/,
  );
  assert.equal(fs.existsSync(path.join(outMidPkg, "darwin-arm64.manifest.json")), false);
  assert.equal(fs.existsSync(manifestOut), false);

  // 4) Direct helper sanity check.
  assert.doesNotThrow(() =>
    assertExpectedZanCommit(repoDir, wantSha, () => `${wantSha}\n`, undefined, "direct"),
  );
});

test("outSubdirForProfile isolates non-default profiles and release invokes ensurePgoProfileFn while default does not", (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-mac-profile-out-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));

  assert.equal(outSubdirForProfile(), "out/Release");
  assert.equal(outSubdirForProfile("default"), "out/Release");
  assert.equal(outSubdirForProfile("release"), "out/Release-release");

  const relOpts = parseBuildArgs(["--gn-profile", "release", "--jobs", "8", "--dry-run"], {
    repoDir,
    env: {},
    homeDir: tmp,
    cpuCount: 12,
    existsSync: () => false,
  });
  assert.deepEqual(buildCompileCommand(relOpts), {
    bin: "nice",
    args: ["-n", "10", "autoninja", "-j", "8", "-C", "out/Release-release", "chrome"],
  });
  const relDry = runMacHostBuild(relOpts, { run: () => { throw new Error("dry-run must not run"); }, log: () => {}, env: {} });
  assert.equal(relDry.plan.outSubdir, "out/Release-release");
  const pgoIdx = relDry.plan.steps.indexOf("ensure-pgo-profile.mjs --platform darwin-arm64");
  const gnGenIdx = relDry.plan.steps.indexOf("gn gen out/Release-release");
  assert.ok(pgoIdx > 0 && gnGenIdx > pgoIdx, "release plan must run ensure-pgo-profile before gn gen out/Release-release");

  // Live compile sequence: release calls ensurePgoProfileFn before gn gen out/Release-release; default does not.
  for (const gnProfile of ["default", "release"]) {
    const chromiumSrc = path.join(tmp, `chromium-${gnProfile}`, "src");
    fs.mkdirSync(chromiumSrc, { recursive: true });
    const events = [];
    const opts = parseBuildArgs(
      ["--no-lock", "--chromium-src", chromiumSrc, "--out-dir", path.join(tmp, `out-${gnProfile}`), "--gn-profile", gnProfile],
      { repoDir, env: {}, homeDir: tmp, cpuCount: 4, existsSync: () => false },
    );
    assert.throws(
      () =>
        runMacHostBuild(opts, {
          run: (cmd, args) => {
            if (cmd === "git" && args.includes("--porcelain")) return "";
            if (cmd === "git" && args.includes("rev-parse")) return `${opts.expectedChromiumCommit}\n`;
            if (cmd === "git" && args.includes("diff")) return "";
            if (cmd === "git" && args.includes("checkout")) return "";
            if (cmd === process.execPath && args[0].endsWith("patch-manifest.mjs")) return "";
            if (cmd === process.execPath && args[0].endsWith("gen-args.mjs")) {
              events.push(`gen-args:${path.relative(chromiumSrc, args[2])}`);
              return "";
            }
            if (cmd === "gn" && args[0] === "gen") {
              events.push(`gn-gen:${args[1]}`);
              throw new Error("STOP_AFTER_GN_GEN");
            }
            return "";
          },
          ensurePgoProfileFn: (pgoArgs) => {
            events.push(`ensure-pgo:${pgoArgs.platform}`);
          },
          log: () => {},
          env: {},
        }),
      /STOP_AFTER_GN_GEN/,
    );
    if (gnProfile === "release") {
      assert.deepEqual(events, [
        "gen-args:out/Release-release/args.gn",
        "ensure-pgo:darwin-arm64",
        "gn-gen:out/Release-release",
      ]);
    } else {
      assert.deepEqual(events, [
        "gen-args:out/Release/args.gn",
        "gn-gen:out/Release",
      ]);
    }
  }
});
