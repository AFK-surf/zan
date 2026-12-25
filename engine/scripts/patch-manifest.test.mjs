import test from "node:test";
import assert from "node:assert/strict";
import { execFileSync, spawn, spawnSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import {
  applyToTree, budget, GitTimeout, checkManifest, chromiumPin, coldApply, gitOwnsGroup, gitPatchTargets, patchBlobs, readManifest, renderDelta, runGit,
  upstreamSource, windowsDescendants,
} from "./patch-manifest.mjs";

const repoRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "../..");
const COMMIT = "1".repeat(40);
const blob = (text) => runGit(["hash-object", "--stdin"], { input: text, encoding: "utf8" }).trim();

const X = "int x;\nint y;\n";
// a standard patch as `git diff --full-index` writes it
function diff(rel, before, after, body) {
  return `diff --git a/${rel} b/${rel}\nindex ${blob(before)}..${blob(after)} 100644\n--- a/${rel}\n+++ b/${rel}\n${body}`;
}
const patchX = (line = "int x;  // ZAN") =>
  diff("a/x.cc", X, X.replace("int x;", line), `@@ -1,2 +1,2 @@\n-int x;\n+${line}\n int y;\n`);
const PATCH = patchX();
const PATCH_Y = diff("b/y.cc", "int b;\n", "int b;  // ZAN\n", "@@ -1 +1 @@\n-int b;\n+int b;  // ZAN\n");

function manifest(extra = {}) {
  return {
    schema: 1,
    apply: { kind: "git-apply", patches: ["engine/patches/zan.patch"] },
    upstreamPatches: ["a/x.cc"],
    upstreamReadOnly: ["r/ro.cc"],
    legacyUnpatch: ["chrome/browser/ui/webui/BUILD.gn"],
    overlay: { root: "engine/overlay", zanOwnedDirs: ["chrome/browser/ui/zan/"], upstreamOverwrites: [], upstreamDirAdditions: [] },
    retiredZanOverlayFiles: ["zan_old.cc"],
    ...extra,
  };
}

function write(dir, files) {
  for (const [rel, text] of Object.entries(files)) {
    if (text === null) {
      fs.rmSync(path.join(dir, rel), { force: true });
      continue;
    }
    fs.mkdirSync(path.dirname(path.join(dir, rel)), { recursive: true });
    fs.writeFileSync(path.join(dir, rel), typeof text === "string" || Buffer.isBuffer(text) ? text : JSON.stringify(text, null, 2));
  }
}

const UPSTREAM = {
  "chrome/VERSION": "MAJOR=160\nMINOR=0\nBUILD=1\nPATCH=2\n",
  "chrome/app/icon.ico": "upstream icon",
  "chrome/browser/ui/webui/BUILD.gn": "deps = [\n    \"//base\",\n]\n",
  "a/x.cc": X,
  "b/y.cc": "int b;\n",
  "r/ro.cc": "int ro;\n",
};

function fixture(t, files = {}) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-manifest-"));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  write(dir, {
    "engine-manifest.json": { chromiumVersion: "160.0.1.2", chromiumCommit: COMMIT },
    "engine/overlay/chrome/browser/ui/zan/zan_new.h": "// new\n",
    "engine/patches/manifest.json": manifest(),
    "engine/patches/zan.patch": PATCH,
    ...Object.fromEntries(Object.entries(UPSTREAM).map(([rel, text]) => [`upstream/${rel}`, text])),
    ...files,
  });
  return dir;
}

const run = (dir, ...args) => execFileSync("git", ["-C", dir, ...args], { stdio: "pipe" });
function commit(dir) {
  run(dir, "init", "-q");
  run(dir, "add", "-A");
  run(dir, "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-qm", "base");
}
function stage(dir, files) {
  write(dir, files);
  run(dir, "add", "-A");
}

async function cold(dir) {
  const work = fs.mkdtempSync(path.join(os.tmpdir(), "zan-cold-"));
  try {
    const pin = chromiumPin(dir);
    return await coldApply(dir, readManifest(dir), work, upstreamSource(pin, path.join(dir, "upstream")), pin);
  } finally {
    fs.rmSync(work, { recursive: true, force: true });
  }
}

function chromium(t, files = {}) {
  const tree = fs.mkdtempSync(path.join(os.tmpdir(), "zan-tree-"));
  t.after(() => fs.rmSync(tree, { recursive: true, force: true }));
  write(tree, { ...UPSTREAM, ...files });
  return tree;
}

const errorsOf = async (dir) => (await checkManifest(dir)).join("\n");

test("the repository's declared patch surface is what its patches and overlay write", async () => {
  assert.deepEqual(await checkManifest(repoRoot), []);
  for (const rel of readManifest(repoRoot).apply.patches) {
    for (const b of patchBlobs(fs.readFileSync(path.join(repoRoot, rel), "utf8"))) assert.ok(b.before && b.after, `${rel}: ${b.target}`);
  }
});

test("a fixture that declares everything it writes passes the static and the cold check", async (t) => {
  const dir = fixture(t);
  assert.deepEqual(await checkManifest(dir), []);
  assert.deepEqual(await cold(dir), []);
});

test("writing an upstream path the manifest does not declare fails the static check", async (t) => {
  assert.match(await errorsOf(fixture(t, { "engine/patches/zan.patch": PATCH + PATCH_Y })), /writes undeclared upstream path b\/y\.cc/);
  assert.match(await errorsOf(fixture(t, { "engine/patches/manifest.json": manifest({ upstreamPatches: ["a/x.cc", "b/y.cc"] }) })),
    /declares b\/y\.cc, which .* never writes/);
  assert.match(await errorsOf(fixture(t, { "engine/overlay/base/check.cc": "x" })), /base\/check\.cc writes an upstream path missing/);
  assert.match(await errorsOf(fixture(t, {
    "engine/overlay/a/x.cc": "x",
    "engine/patches/manifest.json": manifest({ overlay: { ...manifest().overlay, upstreamOverwrites: ["a/x.cc"] } }),
  })), /a\/x\.cc overwrites a path in upstreamPatches/);
  assert.match(await errorsOf(fixture(t, {
    "engine/overlay/chrome/app/icon.ico": "x",
    "engine/patches/manifest.json": manifest({ overlay: { ...manifest().overlay, upstreamOverwrites: ["chrome/app/icon.ico"], upstreamDirAdditions: ["chrome/app/icon.ico"] } }),
  })), /icon\.ico is in both overlay\.upstreamOverwrites and overlay\.upstreamDirAdditions/);
  assert.match(await errorsOf(fixture(t, { "engine/overlay/chrome/browser/ui/zan/zan_old.cc": "x" })), /reuses a retired overlay file name/);
  const linked = fixture(t);
  fs.symlinkSync("zan_new.h", path.join(linked, "engine/overlay/chrome/browser/ui/zan/zan_alias.h"));
  assert.match(await errorsOf(linked), /zan_alias\.h is not a regular file/);
  assert.match(await errorsOf(fixture(t, { "engine/patches/manifest.json": manifest({ upstreamPatches: ["../a/x.cc"] }) })), /invalid path/);
  assert.match(await errorsOf(fixture(t, { "engine/patches/manifest.json": manifest({ apply: { kind: "node-entry", entry: "x.mjs" } }) })),
    /unknown apply\.kind "node-entry"/);
});

test("a git that hangs is killed: check and apply fail in time, naming the step", { skip: process.platform === "win32" }, (t) => {
  const dir = fixture(t);
  const bin = path.join(dir, "bin");
  const real = execFileSync("sh", ["-c", "command -v git"], { encoding: "utf8" }).trim();
  const script = path.join(path.dirname(fileURLToPath(import.meta.url)), "patch-manifest.mjs");
  const src = path.join(dir, "upstream");
  for (const [flagName, args] of [["--numstat", ["check"]], ["--summary", ["apply", "--src", src]], ["--whitespace=nowarn", ["apply", "--src", src]]]) {
    write(bin, { git: `#!/bin/sh\n[ "$1 $2" = "apply ${flagName}" ] && exec sleep 60\nexec "${real}" "$@"\n` });
    fs.chmodSync(path.join(bin, "git"), 0o755);
    const r = spawnSync(process.execPath, [script, ...args, "--repo", dir],
      { encoding: "utf8", timeout: 30_000, env: { ...process.env, PATH: `${bin}:${process.env.PATH}`, ZAN_GIT_TIMEOUT_MS: "1000" } });
    assert.equal(r.status, 1, `${args[0]} at ${flagName}: ${r.error || r.stderr}`);
    assert.match(r.stderr, new RegExp(`git apply ${flagName}.* did not finish in 1s and was killed`));
  }
  assert.equal(fs.readFileSync(path.join(src, "a/x.cc"), "utf8"), X, "nothing written");
});

const PS_LIST_MAX_BUFFER = 16 * 1024 * 1024;
function listMatchingProcesses(mark, { platform = process.platform, spawnSyncImpl = spawnSync, maxBuffer = PS_LIST_MAX_BUFFER } = {}) {
  const [cmd, args] = platform === "win32"
    ? ["powershell", ["-NoProfile", "-NonInteractive", "-Command",
      `Get-CimInstance Win32_Process | Where-Object { $_.Name -ne 'powershell.exe' -and $_.CommandLine -and $_.CommandLine.Contains('${mark.replace(/'/g, "''")}') } | ForEach-Object { $_.CommandLine }`]]
    : ["ps", ["-xo", "command="]];
  const r = spawnSyncImpl(cmd, args, { encoding: "utf8", maxBuffer });
  if (r.error) {
    throw new Error(`process listing failed (${cmd} ${args.join(" ")}): ${r.error.message || r.error}`, { cause: r.error });
  }
  if (r.status !== 0) {
    const detail = String(r.stderr || "").trim();
    throw new Error(`process listing exited ${r.status} (${cmd} ${args.join(" ")})${detail ? `: ${detail}` : ""}`);
  }
  return String(r.stdout || "").split(/\r?\n/).filter((l) => l.includes(mark));
}

test("what a hung git started dies with it, on Windows too", () => {
  const mark = `sleep ${30_000 + process.pid}`;
  const t0 = Date.now();
  assert.throws(() => runGit(["-c", `alias.zanhang=!${mark}`, "zanhang"], { limitMs: 2000, ownGroup: process.platform !== "win32" }), GitTimeout);
  assert.ok(Date.now() - t0 < 60_000, "in time");
  assert.deepEqual(listMatchingProcesses(mark), []);
});

test("process listing handles >1 MiB output without ENOBUFS and surfaces spawn errors explicitly", () => {
  const mark = "sleep 999999";
  const seen = [];
  const bigOutputRunner = (cmd, args, opts) => {
    seen.push({ cmd, args, opts });
    return spawnSync(process.execPath, [
      "-e",
      `process.stdout.write("x".repeat(1500000) + "\\n" + ${JSON.stringify(mark)} + "\\n");`,
    ], opts);
  };
  assert.deepEqual(listMatchingProcesses(mark, { platform: "linux", spawnSyncImpl: bigOutputRunner }), [mark]);
  assert.deepEqual(seen[0].args, ["-xo", "command="]);
  assert.ok(seen[0].opts.maxBuffer >= 16 * 1024 * 1024);

  // Too-small maxBuffer hits real ENOBUFS and must throw explicitly instead of returning [].
  assert.throws(
    () => listMatchingProcesses(mark, { platform: "linux", spawnSyncImpl: bigOutputRunner, maxBuffer: 1024 }),
    /process listing failed \(ps -xo command=\):.*ENOBUFS/,
  );

  // Non-zero exit code must throw explicitly instead of returning [].
  assert.throws(
    () => listMatchingProcesses(mark, {
      platform: "linux",
      spawnSyncImpl: () => ({ status: 1, stdout: "", stderr: "ps denied", error: undefined }),
    }),
    /process listing exited 1 \(ps -xo command=\): ps denied/,
  );
});

test("at a terminal git stays in our process group, so that Ctrl-C reaches it", { skip: process.platform === "win32" }, () => {
  assert.equal(gitOwnsGroup(true, "darwin"), false);
  assert.equal(gitOwnsGroup(false, "linux"), true);
  assert.equal(gitOwnsGroup(undefined, "darwin"), true);
  assert.equal(gitOwnsGroup(false, "win32"), false);
  const group = (pid) => execFileSync("ps", ["-o", "pgid=", "-p", String(pid)], { encoding: "utf8" }).trim();
  const gitGroup = (ownGroup) => runGit(["-c", "alias.zangroup=!ps -o pgid= -p $$", "zangroup"], { ownGroup, encoding: "utf8" }).trim();
  assert.equal(gitGroup(false), group(process.pid));
  assert.notEqual(gitGroup(true), group(process.pid));
});

test("on Windows only what the hung git itself started is killed, whatever ids were reused", () => {
  const [started, killed] = [10_000, 13_000];
  const rows = [
    [50, 7, 10_010], [51, 50, 10_020], [52, 51, 10_500], // the real git under the launcher 7, its sh, its sleep
    [60, 7, 9_000],                                       // a child of whoever had id 7 before the launcher
    [7, 1, 13_400], [61, 7, 13_500],                      // id 7 taken again after the kill, and that process's child
    [70, 51, 10_005],                                     // a child of whoever had id 51 before git's sh
    [80, 2, 10_100],                                      // someone else altogether
  ];
  assert.deepEqual(windowsDescendants(rows, 7, started, killed).sort(), [50, 51, 52]);
  assert.deepEqual(windowsDescendants([[80, 2, 10_100]], 7, started, killed), []);
});

test("a bad ZAN_GIT_TIMEOUT_MS is named, not reported as a bad patch", (t) => {
  const dir = fixture(t);
  const script = path.join(path.dirname(fileURLToPath(import.meta.url)), "patch-manifest.mjs");
  for (const bad of ["-1", "1.5", "soon"]) {
    const r = spawnSync(process.execPath, [script, "check", "--repo", dir], { encoding: "utf8", timeout: 30_000, env: { ...process.env, ZAN_GIT_TIMEOUT_MS: bad } });
    assert.equal(r.status, 1, bad);
    assert.match(r.stderr, /ZAN_GIT_TIMEOUT_MS must be a whole number of milliseconds above 0/);
    assert.doesNotMatch(r.stderr + r.stdout, /unparseable/);
  }
});

test("no script feeds git through a pipe: runGit gives it a file", () => {
  for (const base of ["engine/scripts", "scripts/release", "ui/scripts"]) {
    // check-pr-budget's fixture repo carries engine/scripts only; that one must always be there.
    if (base !== "engine/scripts" && !fs.existsSync(path.join(repoRoot, base))) continue;
    for (const rel of fs.readdirSync(path.join(repoRoot, base)).filter((n) => n.endsWith(".mjs"))) {
      const calls = fs.readFileSync(path.join(repoRoot, base, rel), "utf8").match(/(?:exec|spawn)(?:File)?(?:Sync)?\("git",[^;]*;/g) ?? [];
      for (const call of calls) assert.doesNotMatch(call, /\binput\b/, `${base}/${rel}: use runGit`);
    }
  }
});

test("declared patches may only modify declared files, as git parses them, with full index lines", async (t) => {
  const withPatch = (patch, extra = {}) => fixture(t, { "engine/patches/zan.patch": patch, ...extra });
  assert.deepEqual(gitPatchTargets(PATCH), { targets: ["a/x.cc"], forbidden: [] });

  const created = await errorsOf(withPatch(`${PATCH}diff --git a/b/new.cc b/b/new.cc\nnew file mode 100644\nindex ${"0".repeat(40)}..${blob("int n;\n")}\n--- /dev/null\n+++ b/b/new.cc\n@@ -0,0 +1 @@\n+int n;\n`));
  assert.match(created, /create mode 100644 b\/new\.cc/);
  assert.match(created, /undeclared upstream path b\/new\.cc/);

  // a quoted non-ASCII header that a naive a/(\S+) b/(\S+) scan skips
  const quoted = `${PATCH}diff --git "a/c/\\346\\226\\207.cc" "b/c/\\346\\226\\207.cc"\ndeleted file mode 100644\n--- "a/c/\\346\\226\\207.cc"\n+++ /dev/null\n@@ -1 +0,0 @@\n-int d;\n`;
  const quotedErrors = await errorsOf(withPatch(quoted));
  assert.match(quotedErrors, /delete mode 100644/);
  assert.match(quotedErrors, /undeclared upstream path c\/文\.cc/);

  assert.match(await errorsOf(withPatch(`${PATCH}diff --git a/a/x.cc\ngarbage\n`)), /unparseable by git apply|diff headers but git parsed/);
  assert.match(await errorsOf(withPatch(`${PATCH}diff --git a/a/x.cc b/a/x.cc\nold mode 100644\nnew mode 100755\n`)), /mode change|twice/);
  assert.match(await errorsOf(withPatch(PATCH.replace(/^index .*\n/m, ""))), /without a full index line/);
  assert.match(await errorsOf(withPatch("padding\n".repeat(60) + PATCH)), /61-line preamble/);
  assert.match(await errorsOf(withPatch(PATCH, { "engine/patches/extra.patch": PATCH })), /engine\/patches\/extra\.patch is not listed/);
});

test("the cold check holds the write set and the overlay claims against pinned Chromium", async (t) => {
  // a hunk whose new side carries a NUL byte into a text target
  const nul = fixture(t, { "engine/patches/zan.patch": Buffer.from(patchX("int x;  // ZAN\0")) });
  assert.match((await cold(nul)).join("\n"), /a\/x\.cc now holds NUL bytes|carrier failed/);
  // a patch written against another Chromium
  const stale = fixture(t, { "upstream/a/x.cc": "int x;\nint y;\nint z;\n" });
  assert.match((await cold(stale)).join("\n"), /the carrier failed on the cold tree: patch preflight failed/);

  const claim = (overlay) => fixture(t, {
    "engine/overlay/chrome/app/icon.ico": "zan icon",
    "engine/patches/manifest.json": manifest({ overlay: { ...manifest().overlay, ...overlay } }),
  });
  assert.deepEqual(await cold(claim({ upstreamOverwrites: ["chrome/app/icon.ico"] })), []);
  assert.match((await cold(claim({ upstreamDirAdditions: ["chrome/app/icon.ico"] }))).join("\n"), /upstreamDirAdditions chrome\/app\/icon\.ico already exists/);
  const absent = fixture(t, {
    "engine/overlay/chrome/app/new.ico": "zan icon",
    "engine/patches/manifest.json": manifest({ overlay: { ...manifest().overlay, upstreamOverwrites: ["chrome/app/new.ico"] } }),
  });
  assert.match((await cold(absent)).join("\n"), /upstreamOverwrites chrome\/app\/new\.ico does not exist/);
  assert.match((await cold(fixture(t, { "upstream/chrome/browser/ui/zan/zan_new.h": "x" }))).join("\n"), /zanOwnedDir chrome\/browser\/ui\/zan\/ exists/);
});

test("apply: preflights every target, applies once, and clears what the WebUI shell and the node-entry applier left", async (t) => {
  const dir = fixture(t);
  const quiet = () => {};
  const tree = chromium(t, {
    "chrome/browser/ui/zan/zan_old.cc": "// retired\n",
    "chrome/browser/ui/webui/BUILD.gn": "deps = [\n    \"//base\",\n    \"//chrome/browser/ui/zan\",\n]\n",
    ".zan-patch-state.json": "{}\n",
  });
  const lines = [];
  await applyToTree(dir, tree, (l) => lines.push(l));
  assert.equal(fs.readFileSync(path.join(tree, "a/x.cc"), "utf8"), "int x;  // ZAN\nint y;\n");
  assert.equal(fs.readFileSync(path.join(tree, "chrome/browser/ui/zan/zan_new.h"), "utf8"), "// new\n");
  assert.ok(!fs.existsSync(path.join(tree, "chrome/browser/ui/zan/zan_old.cc")));
  assert.ok(!fs.existsSync(path.join(tree, ".zan-patch-state.json")));
  assert.equal(fs.readFileSync(path.join(tree, "chrome/browser/ui/webui/BUILD.gn"), "utf8"), UPSTREAM["chrome/browser/ui/webui/BUILD.gn"]);
  assert.deepEqual(lines.filter((l) => l.startsWith("applied")), ["applied: engine/patches/zan.patch"]);

  const again = [];
  await applyToTree(dir, tree, (l) => again.push(l));
  assert.deepEqual(again, ["already applied: engine/patches/zan.patch"]);

  // an edited target (outside the hunk, too) stops the run before anything is written
  fs.appendFileSync(path.join(tree, "a/x.cc"), "// local edit\n");
  fs.rmSync(path.join(tree, "chrome/browser/ui/zan/zan_new.h"));
  await assert.rejects(applyToTree(dir, tree, quiet), /patch preflight failed for engine\/patches\/zan\.patch \(no files modified\)[\s\S]*git checkout -- a\/x\.cc/);
  assert.ok(!fs.existsSync(path.join(tree, "chrome/browser/ui/zan/zan_new.h")));

  // a half-applied group names the targets to revert
  const two = fixture(t, { "engine/patches/zan.patch": PATCH + PATCH_Y, "engine/patches/manifest.json": manifest({ upstreamPatches: ["a/x.cc", "b/y.cc"] }) });
  const half = chromium(t, { "a/x.cc": "int x;  // ZAN\nint y;\n" });
  await assert.rejects(applyToTree(two, half, quiet), /git checkout -- a\/x\.cc$/m);
  await assert.rejects(applyToTree(dir, fs.mkdtempSync(path.join(os.tmpdir(), "zan-empty-")), quiet), /not a Chromium src checkout/);
});

test("apply writes nothing unless every patch renders exactly its index, every path is safe, and rolls back a failed write", async (t) => {
  const quiet = () => {};
  const snap = (dir) => {
    const out = {};
    const visit = (sub) => {
      for (const e of fs.readdirSync(path.join(dir, sub), { withFileTypes: true })) {
        const rel = path.join(sub, e.name);
        const st = fs.lstatSync(path.join(dir, rel));
        if (e.isDirectory()) visit(rel);
        else out[rel] = `${st.mode}:${st.isSymbolicLink() ? fs.readlinkSync(path.join(dir, rel)) : fs.readFileSync(path.join(dir, rel), "hex")}`;
      }
    };
    visit("");
    return out;
  };
  const two = (second) => fixture(t, {
    "engine/patches/a.patch": PATCH,
    "engine/patches/b.patch": second,
    "engine/patches/zan.patch": null,
    "engine/patches/manifest.json": manifest({ upstreamPatches: ["a/x.cc", "b/y.cc"], apply: { kind: "git-apply", patches: ["engine/patches/a.patch", "engine/patches/b.patch"] } }),
  });
  const untouched = async (dir, tree, pattern) => {
    const before = snap(tree);
    await assert.rejects(applyToTree(dir, tree, quiet), pattern);
    assert.deepEqual(snap(tree), before);
  };

  // the second patch's context does not match: the first is not written either, nor the old state removed
  await untouched(two(PATCH_Y.replace(" int b;", " int c;").replace("-int b;", "-int c;")), chromium(t, { ".zan-patch-state.json": "{}\n" }),
    /patch preflight failed/);
  // a post-image edited without refreshing the full index renders to another blob
  const edited = PATCH_Y.replace("+int b;  // ZAN", "+int b;  // ZAN, edited");
  await untouched(two(edited), chromium(t), /b\/y\.cc renders to [0-9a-f]{40}, its index line says/);
  assert.match((await cold(fixture(t, { "engine/patches/zan.patch": PATCH.replace("+int x;  // ZAN", "+int x;  // ZAN, edited") }))).join("\n"), /renders to/);
  // a target whose mode differs from the patch's
  const exec = chromium(t);
  fs.chmodSync(path.join(exec, "a/x.cc"), 0o755);
  await untouched(fixture(t), exec, /a\/x\.cc has mode 755, the patch says 100644/);
  // a symbolic link on the way to a written path, to a file or through a directory, outside the tree
  const outside = fs.mkdtempSync(path.join(os.tmpdir(), "zan-outside-"));
  t.after(() => fs.rmSync(outside, { recursive: true, force: true }));
  fs.writeFileSync(path.join(outside, "keep.h"), "untouched\n");
  const linkedFile = chromium(t);
  fs.mkdirSync(path.join(linkedFile, "chrome/browser/ui/zan"), { recursive: true });
  fs.symlinkSync(path.join(outside, "keep.h"), path.join(linkedFile, "chrome/browser/ui/zan/zan_new.h"));
  await untouched(fixture(t), linkedFile, /chrome\/browser\/ui\/zan\/zan_new\.h is a symbolic link/);
  const linkedDir = chromium(t);
  fs.symlinkSync(outside, path.join(linkedDir, "chrome/browser/ui/zan"), "dir");
  await untouched(fixture(t), linkedDir, /chrome\/browser\/ui\/zan is a symbolic link/);
  assert.equal(fs.readFileSync(path.join(outside, "keep.h"), "utf8"), "untouched\n");
  assert.deepEqual(fs.readdirSync(outside), ["keep.h"]);

  // a write that fails after others succeeded puts every byte and mode back
  const locked = chromium(t);
  fs.mkdirSync(path.join(locked, "chrome/browser/ui/zan"), { recursive: true });
  fs.chmodSync(path.join(locked, "chrome/browser/ui/zan"), 0o555);
  if (process.getuid?.() !== 0) await untouched(fixture(t), locked, /writing the tree failed and was rolled back/);
  fs.chmodSync(path.join(locked, "chrome/browser/ui/zan"), 0o755);

  // the last write (removing the old state file from a read-only tree root) fails after the patch target, itself
  // read-only, and the overlay were swapped in: every one goes back by rename, bytes and modes intact, and a file
  // named like a temp that this run did not create survives
  const late = chromium(t, { ".zan-patch-state.json": "{}\n", "a/x.cc.zan-apply-1": "KEEP" });
  fs.mkdirSync(path.join(late, "chrome/browser/ui/zan"));
  fs.chmodSync(path.join(late, "a/x.cc"), 0o444);
  fs.chmodSync(late, 0o555);
  try {
    if (process.getuid?.() !== 0) await untouched(fixture(t), late, /writing the tree failed and was rolled back: EACCES/);
  } finally {
    fs.chmodSync(late, 0o755);
  }
  const ok = chromium(t, { "a/x.cc.zan-apply-1": "KEEP" });
  await applyToTree(fixture(t), ok, quiet);
  assert.equal(fs.readFileSync(path.join(ok, "a/x.cc.zan-apply-1"), "utf8"), "KEEP");
  assert.deepEqual(fs.readdirSync(path.join(ok, "a")).sort(), ["x.cc", "x.cc.zan-apply-1"]);
});

test("render-delta measures what ships", async (t) => {
  const dir = fixture(t);
  commit(dir);
  const upstream = path.join(dir, "upstream");
  const same = await renderDelta(dir, "HEAD", undefined, upstream);
  assert.equal(same.identicalTargets, "1/1");
  assert.deepEqual([same.added, same.removed, same.binary, same.changed, same.created, same.deleted], [0, 0, 0, [], [], []]);

  write(dir, { "engine/patches/zan.patch": diff("a/x.cc", X, "int x;  // ZAN\n// more\nint y;\n", "@@ -1,2 +1,3 @@\n-int x;\n+int x;  // ZAN\n+// more\n int y;\n") });
  const more = await renderDelta(dir, "HEAD", undefined, upstream);
  assert.equal(more.identicalTargets, "0/1");
  assert.deepEqual([more.added, more.removed, more.changed], [1, 0, ["a/x.cc"]]);
});

test("budget: every path in one class, a carrier change fails closed, merge groups only report the cap", async (t) => {
  const big = (n) => "x\n".repeat(n);
  const opts = (dir, extra = {}) => ({ upstreamDir: path.join(dir, "upstream"), ...extra });

  // a declared patch named like a probe smuggling 1,250 production lines elsewhere
  const smuggle = fixture(t);
  commit(smuggle);
  stage(smuggle, { "engine/patches/zan.patch": null, "engine/patches/probe.patch": PATCH,
    "engine/patches/manifest.json": manifest({ apply: { kind: "git-apply", patches: ["engine/patches/probe.patch"] } }), "lib/feature.js": big(1250) });
  const s = await budget(smuggle, "HEAD", opts(smuggle));
  assert.ok(s.effective >= 1250, s.lines.join("\n"));
  assert.match(s.errors.join("\n"), /exceeds AGENTS\.md §4 1200-line/);

  // .patch lines count as the diff they render
  const grown = fixture(t);
  commit(grown);
  stage(grown, { "engine/patches/zan.patch": patchX("int x;  // ZAN, grown"), "lib/a.js": big(1199) });
  const g1 = await budget(grown, "HEAD", opts(grown));
  assert.deepEqual(g1.errors, [], g1.lines.join("\n"));
  assert.equal(g1.effective, 1199 + 1);

  // a pin change (same version, new commit) cannot be rendered: .patch lines count in full
  const repinned = fixture(t);
  commit(repinned);
  stage(repinned, { "engine-manifest.json": { chromiumVersion: "160.0.1.2", chromiumCommit: "2".repeat(40) },
    "engine/patches/zan.patch": patchX("int x;  // ZAN!"), "lib/a.js": big(1199) });
  const rp = await budget(repinned, "HEAD", opts(repinned));
  assert.match(rp.lines.join("\n"), /unavailable \(Chromium pin changed/);
  assert.match(rp.errors.join("\n"), /exceeds/);

  // any change of carrier must be proven byte-identical; this ruler renders no other carrier, so it fails closed
  const switched = fixture(t);
  commit(switched);
  stage(switched, { "engine/patches/manifest.json": manifest({ apply: { kind: "other", patches: ["engine/patches/zan.patch"] } }) });
  assert.match((await budget(switched, "HEAD", opts(switched))).errors.join("\n"), /carrier switch git-apply -> other could not be rendered/);
  assert.match((await budget(switched, "HEAD", opts(switched, { mergeGroup: true }))).errors.join("\n"), /carrier switch/);

  // merge group: the cap only reports
  const wide = fixture(t);
  commit(wide);
  stage(wide, { "lib/a.js": big(1300) });
  const g = await budget(wide, "HEAD", opts(wide, { mergeGroup: true }));
  assert.deepEqual(g.errors, []);
  assert.match(g.lines.join("\n"), /NOTE: merge group diff \(\+1300 lines\)/);
  assert.match((await budget(wide, "HEAD", opts(wide))).errors.join("\n"), /\+1300 lines/);
});

test("upstreamSource handles Gitiles 429->GitHub fallback, Contents API dir check, authoritative 404, and blob self-healing", async (t) => {
  const hitsFile = path.join(os.tmpdir(), `zan-upstream-hits-${process.pid}-${Date.now()}.log`);
  t.after(() => fs.rmSync(hitsFile, { force: true }));
  const goodVersion = "MAJOR=160\nMINOR=0\nBUILD=8195\nPATCH=19\n";
  const goodBlob = blob(goodVersion);
  const serverScript = `
    import fs from "node:fs";
    import http from "node:http";
    const [commit, hitsFile] = process.argv.slice(1);
    const server = http.createServer((req, res) => {
      fs.appendFileSync(hitsFile, req.method + " " + req.url + "\\n");
      if (req.url === "/gitiles/" + commit + "/missing/file.cc?format=TEXT") {
        res.writeHead(404, { "Content-Type": "text/plain" });
        res.end("Not Found");
        return;
      }
      if (req.url.startsWith("/gitiles/")) {
        res.writeHead(429, { "Content-Type": "text/plain" });
        res.end("Too Many Requests");
        return;
      }
      if (req.url === "/github/" + commit + "/chrome/VERSION") {
        res.writeHead(200, { "Content-Type": "text/plain" });
        res.end("MAJOR=160\\nMINOR=0\\nBUILD=8195\\nPATCH=19\\n");
        return;
      }
      if (req.url === "/github/" + commit + "/dirty/file.cc") {
        res.writeHead(200, { "Content-Type": "text/plain" });
        res.end("CORRUPTED_MIRROR_BODY\\n");
        return;
      }
      if (req.url === "/api/repos/chromium/chromium/contents/chrome/browser/ui?ref=" + commit) {
        res.writeHead(200, { "Content-Type": "application/json" });
        res.end("[]");
        return;
      }
      if (req.url === "/api/repos/chromium/chromium/contents/chrome/browser/ui/zan?ref=" + commit) {
        res.writeHead(404, { "Content-Type": "application/json" });
        res.end("{}");
        return;
      }
      if (req.url === "/api/repos/chromium/chromium/contents/rate/limited?ref=" + commit) {
        res.writeHead(403, { "Content-Type": "application/json" });
        res.end("{}");
        return;
      }
      res.writeHead(404);
      res.end("Not Found");
    });
    server.listen(0, "127.0.0.1", () => process.stdout.write(String(server.address().port) + "\\n"));
  `;
  const child = spawn(process.execPath, ["--input-type=module", "-e", serverScript, COMMIT, hitsFile], { stdio: ["ignore", "pipe", "inherit"] });
  t.after(() => child.kill());
  const port = await new Promise((resolve, reject) => {
    let buf = "";
    child.stdout.on("data", (d) => {
      buf += d.toString("utf8");
      const nl = buf.indexOf("\n");
      if (nl >= 0) resolve(Number(buf.slice(0, nl).trim()));
    });
    child.on("error", reject);
    child.on("exit", (code) => reject(new Error(`mock server exited early: ${code}`)));
  });
  const cacheDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-upstream-test-"));
  t.after(() => fs.rmSync(cacheDir, { recursive: true, force: true }));

  const envKeys = ["ZAN_UPSTREAM_CACHE", "ZAN_GITILES_BASE", "ZAN_GITHUB_RAW_BASE", "ZAN_GITHUB_API_BASE", "ZAN_UPSTREAM_BACKOFF_MS"];
  const prev = Object.fromEntries(envKeys.map((k) => [k, process.env[k]]));
  process.env.ZAN_UPSTREAM_CACHE = cacheDir;
  process.env.ZAN_GITILES_BASE = `http://127.0.0.1:${port}/gitiles`;
  process.env.ZAN_GITHUB_RAW_BASE = `http://127.0.0.1:${port}/github`;
  process.env.ZAN_GITHUB_API_BASE = `http://127.0.0.1:${port}/api`;
  process.env.ZAN_UPSTREAM_BACKOFF_MS = "0";
  t.after(() => {
    for (const k of envKeys) {
      if (prev[k] === undefined) delete process.env[k]; else process.env[k] = prev[k];
    }
  });

  const readHits = () => (fs.existsSync(hitsFile) ? fs.readFileSync(hitsFile, "utf8").trim().split("\n").filter(Boolean) : []);
  const src = upstreamSource({ version: "160.0.8195.19", commit: COMMIT });

  // 1. Seed a dirty cached file with wrong blob SHA-1 -> fetch() must self-heal from mirror and cache verified bytes.
  const cachedVer = path.join(src.dir, "chrome/VERSION");
  fs.mkdirSync(path.dirname(cachedVer), { recursive: true });
  fs.writeFileSync(cachedVer, "STALE_DIRTY_CACHE\n");
  src.fetch(["chrome/VERSION"], new Map([["chrome/VERSION", goodBlob]]));
  assert.equal(fs.readFileSync(cachedVer, "utf8"), goodVersion);
  const hitsAfterFetch = readHits().length;

  // 2. Second fetch with matching blob SHA-1 hits cache with zero network calls.
  src.fetch(["chrome/VERSION"], new Map([["chrome/VERSION", goodBlob]]));
  assert.equal(readHits().length, hitsAfterFetch);

  // 3. Dirty mirror response (wrong blob SHA-1) must fail and NOT pollute cache.
  assert.throws(
    () => src.fetch(["dirty/file.cc"], new Map([["dirty/file.cc", goodBlob]])),
    /blob SHA-1 mismatch/,
  );
  assert.equal(fs.existsSync(path.join(src.dir, "dirty/file.cc")), false);

  // 4. Authoritative Gitiles 404 must fail immediately with zero retry and zero GitHub fallback.
  const before404 = readHits().length;
  assert.throws(() => src.fetch(["missing/file.cc"]), /gitiles returned 404/);
  const hits404 = readHits().slice(before404);
  assert.equal(hits404.length, 1);
  assert.ok(hits404[0].includes("/gitiles/"));

  // 5. has() uses GitHub Contents API on Gitiles 429: directory returns true, missing returns false, 403 throws.
  assert.equal(src.has("chrome/VERSION"), true);
  assert.equal(src.has("chrome/browser/ui"), true);
  assert.equal(src.has("chrome/browser/ui/zan"), false);
  assert.throws(() => src.has("rate/limited"), /github_api=403/);

  // 6. No leftover .part-* temp files anywhere in cache dir.
  const leftover = [];
  const walk = (d) => {
    for (const e of fs.readdirSync(d, { withFileTypes: true })) {
      if (e.isDirectory()) walk(path.join(d, e.name));
      else if (e.name.includes(".part-")) leftover.push(e.name);
    }
  };
  walk(src.dir);
  assert.deepEqual(leftover, []);
});

test("optional behavior contracts bind each protected file to its own carrier and test IDs", async t => {
  const rel = "engine/patches/zan.patch";
  const dir = fixture(t);
  const c = { id: "x", guardSymbol: "X", sideEffect: "suppress X", writes: { [rel]: ["a/x.cc"] },
    positiveTestIds: ["case.test.mjs#positive"], negativeTestIds: ["case.test.mjs"] };
  for (const [contracts, ok] of [
    [undefined, true], [[c], true], [null, false], [[c, c], false],
    [[{ ...c, guardSymbol: "" }], false], [[{ ...c, sideEffect: undefined }], false],
    [[{ ...c, extra: 1 }], false], [[{ ...c, positiveTestIds: [] }], false],
    [[{ ...c, negativeTestIds: ["../case.test.mjs#missing"] }], false],
    [[{ ...c, writes: { "missing.patch": ["a/x.cc"] } }], false],
    [[{ ...c, writes: { [rel]: ["chrome/browser/ui/zan/zan_new.h"] } }], false],
  ]) {
    write(dir, { "engine/patches/manifest.json": manifest({ contracts }) });
    const errors = await checkManifest(dir);
    assert.equal(errors.length === 0, ok, JSON.stringify({ contracts, errors }));
  }
});
