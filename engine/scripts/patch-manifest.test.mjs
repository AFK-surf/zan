import test from "node:test";
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import {
  budget, checkManifest, chromiumPin, coldApply, gitPatchTargets, legacyDirectWrites, legacyRetired, legacyTargets,
  readManifest, renderDelta, upstreamSource,
} from "./patch-manifest.mjs";

const repoRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "../..");
const COMMIT = "1".repeat(40);

const ENTRY = `import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
const chromiumSrc = process.argv[2];
const RETIRED_ZAN_OVERLAY_FILES = ["zan_old.cc"];
function patchFile(rel, marker, fn) {
  const f = path.join(chromiumSrc, rel);
  fs.writeFileSync(f, fn(fs.readFileSync(f, "utf8")));
}
fs.cpSync(path.join(path.dirname(fileURLToPath(import.meta.url)), "../overlay"), chromiumSrc, { recursive: true });
patchFile("a/x.cc", "ZAN", (s) => s.replace("int x;", "int x;  // ZAN"));
`;

const PATCH = `diff --git a/a/x.cc b/a/x.cc
--- a/a/x.cc
+++ b/a/x.cc
@@ -1,2 +1,2 @@
-int x;
+int x;  // ZAN
 int y;
`;

const PATCH_Y = `diff --git a/b/y.cc b/b/y.cc
--- a/b/y.cc
+++ b/b/y.cc
@@ -1 +1 @@
-int b;
+int b;  // ZAN
`;

function manifest(extra = {}) {
  return {
    schema: 1,
    apply: { kind: "node-entry", entry: "engine/scripts/apply-patches.mjs" },
    upstreamPatches: ["a/x.cc"],
    upstreamReadOnly: ["r/ro.cc"],
    legacyUnpatch: [],
    overlay: { root: "engine/overlay", zanOwnedDirs: ["chrome/browser/ui/zan/"], upstreamOverwrites: [], upstreamDirAdditions: [] },
    retiredZanOverlayFiles: ["zan_old.cc"],
    ...extra,
  };
}
const gitApply = (patches = ["engine/patches/zan.patch"]) => manifest({ apply: { kind: "git-apply", patches } });

function write(dir, files) {
  for (const [rel, text] of Object.entries(files)) {
    if (text === null) {
      fs.rmSync(path.join(dir, rel), { force: true });
      continue;
    }
    fs.mkdirSync(path.dirname(path.join(dir, rel)), { recursive: true });
    fs.writeFileSync(path.join(dir, rel), typeof text === "string" ? text : JSON.stringify(text, null, 2));
  }
}

function fixture(t, files = {}) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-manifest-"));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  write(dir, {
    "engine-manifest.json": { chromiumVersion: "160.0.1.2", chromiumCommit: COMMIT },
    "engine/scripts/apply-patches.mjs": ENTRY,
    "engine/overlay/chrome/browser/ui/zan/zan_new.h": "// new\n",
    "engine/patches/manifest.json": manifest(),
    "upstream/chrome/VERSION": "MAJOR=160\nMINOR=0\nBUILD=1\nPATCH=2\n",
    "upstream/chrome/app/optional.h": "// optional\n",
    "upstream/a/x.cc": "int x;\nint y;\n",
    "upstream/b/y.cc": "int b;\n",
    "upstream/r/ro.cc": "int ro;\n",
    "upstream/chrome/app/icon.ico": "upstream icon",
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

function cold(dir) {
  const work = fs.mkdtempSync(path.join(os.tmpdir(), "zan-cold-"));
  try {
    const pin = chromiumPin(dir);
    return coldApply(dir, readManifest(dir), work, upstreamSource(pin, path.join(dir, "upstream")), pin);
  } finally {
    fs.rmSync(work, { recursive: true, force: true });
  }
}

const errorsOf = async (dir) => (await checkManifest(dir)).join("\n");

test("the repository's declared patch surface matches what apply-patches.mjs and the overlay write", async () => {
  assert.deepEqual(await checkManifest(repoRoot), []);
});

test("legacy entry parsing finds targets, retired names and direct tree writes of one or many segments", () => {
  const src = `${ENTRY}path.join(srcRoot, "chrome/browser/ui/webui/BUILD.gn");\npath.join(chromiumSrc, ".zan-patch-state.json");
path.join(chromiumSrc, "chrome", "VERSION");\npath.join(chromiumSrc, "chrome", "extra.txt");\n`;
  assert.deepEqual(legacyTargets(src), ["a/x.cc"]);
  assert.deepEqual(legacyRetired(src), ["zan_old.cc"]);
  assert.deepEqual(legacyDirectWrites(src), ["chrome/browser/ui/webui/BUILD.gn", "chrome/extra.txt"]);
});

test("a fixture that declares everything it writes passes the static and the cold check", async (t) => {
  const dir = fixture(t);
  assert.deepEqual(await checkManifest(dir), []);
  assert.deepEqual(cold(dir), []);
});

test("writing an upstream path the manifest does not declare fails the static check", async (t) => {
  assert.match(await errorsOf(fixture(t, { "engine/scripts/apply-patches.mjs": `${ENTRY}patchFile("b/y.cc", "ZAN", (s) => s);\n` })),
    /writes undeclared upstream path b\/y\.cc/);
  assert.match(await errorsOf(fixture(t, { "engine/patches/manifest.json": manifest({ upstreamPatches: ["a/x.cc", "b/y.cc"] }) })),
    /declares b\/y\.cc, which .* never writes/);
  assert.match(await errorsOf(fixture(t, { "engine/scripts/apply-patches.mjs": `${ENTRY}fs.rmSync(path.join(chromiumSrc, "c/z.cc"));\n` })),
    /touches undeclared upstream path c\/z\.cc/);
  assert.match(await errorsOf(fixture(t, { "engine/scripts/apply-patches.mjs": `${ENTRY}fs.writeFileSync(path.join(chromiumSrc, "chrome", "extra.txt"), "x");\n` })),
    /touches undeclared upstream path chrome\/extra\.txt/);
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
});

test("declared patches may only modify declared files, as git parses them", async (t) => {
  const withPatch = (patch, extra = {}) => fixture(t, { "engine/patches/manifest.json": gitApply(), "engine/patches/zan.patch": patch, ...extra });
  assert.deepEqual(await checkManifest(withPatch(PATCH)), []);
  assert.deepEqual(gitPatchTargets(PATCH), { targets: ["a/x.cc"], forbidden: [] });

  const created = await errorsOf(withPatch(`${PATCH}diff --git a/b/new.cc b/b/new.cc\nnew file mode 100644\n--- /dev/null\n+++ b/b/new.cc\n@@ -0,0 +1 @@\n+int n;\n`));
  assert.match(created, /create mode 100644 b\/new\.cc/);
  assert.match(created, /undeclared upstream path b\/new\.cc/);

  // a quoted non-ASCII header that a naive a/(\S+) b/(\S+) scan skips
  const quoted = `${PATCH}diff --git "a/c/\\346\\226\\207.cc" "b/c/\\346\\226\\207.cc"\ndeleted file mode 100644\n--- "a/c/\\346\\226\\207.cc"\n+++ /dev/null\n@@ -1 +0,0 @@\n-int d;\n`;
  const quotedErrors = await errorsOf(withPatch(quoted));
  assert.match(quotedErrors, /delete mode 100644/);
  assert.match(quotedErrors, /undeclared upstream path c\/文\.cc/);

  assert.match(await errorsOf(withPatch(`${PATCH}diff --git a/a/x.cc\ngarbage\n`)), /unparseable by git apply|diff headers but git parsed/);
  assert.match(await errorsOf(withPatch(`${PATCH}diff --git a/a/x.cc b/a/x.cc\nold mode 100644\nnew mode 100755\n`)), /mode change|twice/);
  assert.match(await errorsOf(withPatch("padding\n".repeat(60) + PATCH)), /61-line preamble/);
  assert.match(await errorsOf(withPatch(PATCH, { "engine/patches/extra.patch": PATCH })), /engine\/patches\/extra\.patch is not listed/);
});

test("the cold check holds the real write set, overlay claims included, against pinned Chromium", (t) => {
  const appended = (code) => fixture(t, { "engine/scripts/apply-patches.mjs": `${ENTRY}${code}\n` });
  // computed paths the static scan cannot read
  assert.match(cold(appended('fs.writeFileSync(path.join(chromiumSrc, ["chrome", "extra.txt"].join("/")), "x");')).join("\n"),
    /chrome\/extra\.txt was created but is not an overlay file/);
  assert.match(cold(appended('fs.rmSync(path.join(chromiumSrc, ["a", "x.cc"].join("/")));')).join("\n"), /a\/x\.cc was deleted/);
  assert.match(cold(appended('fs.appendFileSync(path.join(chromiumSrc, ["r", "ro.cc"].join("/")), "x");')).join("\n"),
    /r\/ro\.cc changed but is not a declared patch target/);
  assert.match(cold(appended('fs.chmodSync(path.join(chromiumSrc, ["a", "x.cc"].join("/")), 0o755);')).join("\n"), /a\/x\.cc changed mode/);
  assert.match(cold(appended('fs.appendFileSync(path.join(chromiumSrc, ["chrome/browser/ui/zan", "zan_new.h"].join("/")), "x");')).join("\n"),
    /zan_new\.h differs from engine\/overlay/);
  // a probe of an unseeded path that would write on a full tree, and a binary drift in a text target
  const optional = cold(appended('const o = path.resolve(chromiumSrc, "chrome/app/optional.h"); if (fs.existsSync(o)) fs.appendFileSync(o, "// hook\\n");'));
  assert.match(optional.join("\n"), /probed or touched undeclared tree path chrome\/app\/optional\.h/);
  assert.match(cold(appended('fs.promises.stat(path.join(chromiumSrc, ["chrome", "app", "optional.h"].join("/"))).catch(() => {});')).join("\n"),
    /undeclared tree path chrome\/app\/optional\.h/);
  assert.match(cold(appended('fs.appendFileSync(path.join(chromiumSrc, ["a", "x.cc"].join("/")), Buffer.from([0]));')).join("\n"), /a\/x\.cc now holds NUL bytes/);
  assert.match(cold(appended('for (const f of fs.readdirSync(path.resolve(chromiumSrc, "chrome/app"))) fs.appendFileSync(path.join(chromiumSrc, "chrome/app", f), "x");')).join("\n"),
    /enumerated tree directory chrome\/app/);
  assert.match(cold(appended('fs.promises.opendir(path.join(chromiumSrc, "chrome")).catch(() => {});')).join("\n"), /enumerated tree directory chrome$/m);
  assert.match(cold(appended('fs.appendFileSync(path.join(chromiumSrc, ["chrome", "VERSION"].join("/")), "x");')).join("\n"),
    /chrome\/VERSION changed but is not a declared patch target/);

  const claim = (overlay) => fixture(t, {
    "engine/overlay/chrome/app/icon.ico": "zan icon",
    "engine/patches/manifest.json": manifest({ overlay: { ...manifest().overlay, ...overlay } }),
  });
  assert.deepEqual(cold(claim({ upstreamOverwrites: ["chrome/app/icon.ico"] })), []);
  assert.match(cold(claim({ upstreamDirAdditions: ["chrome/app/icon.ico"] })).join("\n"), /upstreamDirAdditions chrome\/app\/icon\.ico already exists/);
  const absent = fixture(t, {
    "engine/overlay/chrome/app/new.ico": "zan icon",
    "engine/patches/manifest.json": manifest({ overlay: { ...manifest().overlay, upstreamOverwrites: ["chrome/app/new.ico"] } }),
  });
  assert.match(cold(absent).join("\n"), /upstreamOverwrites chrome\/app\/new\.ico does not exist/);
  assert.match(cold(fixture(t, { "upstream/chrome/browser/ui/zan/zan_new.h": "x" })).join("\n"), /zanOwnedDir chrome\/browser\/ui\/zan\/ exists/);
});

test("render-delta measures what ships and refuses a deleted target", async (t) => {
  const dir = fixture(t);
  commit(dir);
  const upstream = path.join(dir, "upstream");
  write(dir, { "engine/patches/manifest.json": gitApply(), "engine/patches/zan.patch": PATCH });
  const same = await renderDelta(dir, "HEAD", undefined, upstream);
  assert.equal(same.identicalTargets, "1/1");
  assert.deepEqual([same.added, same.removed, same.binary, same.changed, same.created, same.deleted], [0, 0, 0, [], [], []]);

  write(dir, { "engine/patches/zan.patch": PATCH.replace("@@ -1,2 +1,2 @@", "@@ -1,2 +1,3 @@").replace(" int y;", "+// more\n int y;") });
  const more = await renderDelta(dir, "HEAD", undefined, upstream);
  assert.equal(more.identicalTargets, "0/1");
  assert.deepEqual([more.added, more.removed, more.changed], [1, 0, ["a/x.cc"]]);

  write(dir, { "engine/patches/manifest.json": manifest(), "engine/patches/zan.patch": null,
    "engine/scripts/apply-patches.mjs": `${ENTRY}fs.rmSync(path.join(chromiumSrc, ["a", "x.cc"].join("/")));\n` });
  await assert.rejects(renderDelta(dir, "HEAD", undefined, upstream), /head cold apply: a\/x\.cc was deleted/);
});

test("budget: every path in one class, a carrier switch must be byte-identical, merge groups only report the cap", async (t) => {
  const big = (n) => "x\n".repeat(n);
  const opts = (dir, extra = {}) => ({ upstreamDir: path.join(dir, "upstream"), ...extra });

  // a declared patch named like a probe smuggling 1,250 production lines elsewhere
  const smuggle = fixture(t, { "engine/patches/manifest.json": gitApply(), "engine/patches/zan.patch": PATCH });
  commit(smuggle);
  stage(smuggle, { "engine/patches/zan.patch": null, "engine/patches/probe.patch": PATCH,
    "engine/patches/manifest.json": gitApply(["engine/patches/probe.patch"]), "lib/feature.js": big(1250) });
  const s = await budget(smuggle, "HEAD", opts(smuggle));
  assert.ok(s.effective >= 1250, s.lines.join("\n"));
  assert.match(s.errors.join("\n"), /exceeds AGENTS\.md §4 1200-line/);

  const switched = (patch, extra = {}) => {
    const dir = fixture(t);
    commit(dir);
    stage(dir, { "engine/patches/manifest.json": gitApply(), "engine/patches/zan.patch": patch, ...extra });
    return dir;
  };
  // the format migration itself: 0 rendered lines, under the cap whatever the patch size
  const ok = switched(PATCH, { "lib/runner.js": big(10) });
  const r = await budget(ok, "HEAD", opts(ok));
  assert.deepEqual(r.errors, []);
  assert.equal(r.effective, r.sums.prod);
  assert.match(r.lines.join("\n"), /"identicalTargets":"1\/1"/);

  // any rendered difference during a switch fails, however small
  const drift = switched(PATCH.replace("int x;  // ZAN", "int x;  // ZAN!"));
  assert.match((await budget(drift, "HEAD", opts(drift))).errors.join("\n"), /must render byte-identical/);
  const sameVersionNewCommit = switched(PATCH, { "engine-manifest.json": { chromiumVersion: "160.0.1.2", chromiumCommit: "2".repeat(40) } });
  assert.match((await budget(sameVersionNewCommit, "HEAD", opts(sameVersionNewCommit))).errors.join("\n"), /Chromium pin changed/);
  const moreTargets = switched(PATCH + PATCH_Y, { "engine/patches/manifest.json": { ...gitApply(), upstreamPatches: ["a/x.cc", "b/y.cc"] } });
  const mt = await budget(moreTargets, "HEAD", opts(moreTargets));
  assert.match(mt.errors.join("\n"), /must render byte-identical/);
  assert.match(mt.lines.join("\n"), /"sameTargets":false/);

  // a base entry with an optional hook on an unseeded path cannot be proven equivalent
  const hooked = fixture(t, { "engine/scripts/apply-patches.mjs": `${ENTRY}const o = path.resolve(chromiumSrc, "chrome/app/optional.h"); if (fs.existsSync(o)) fs.appendFileSync(o, "x");\n` });
  commit(hooked);
  stage(hooked, { "engine/patches/manifest.json": gitApply(), "engine/patches/zan.patch": PATCH });
  assert.match((await budget(hooked, "HEAD", opts(hooked))).errors.join("\n"), /could not be rendered: base cold apply: .*undeclared tree path chrome\/app\/optional\.h/);

  // merge group: the cap only reports, the carrier equivalence still fails
  assert.match((await budget(drift, "HEAD", opts(drift, { mergeGroup: true }))).errors.join("\n"), /must render byte-identical/);
  const wide = fixture(t);
  commit(wide);
  stage(wide, { "lib/a.js": big(1300) });
  const g = await budget(wide, "HEAD", opts(wide, { mergeGroup: true }));
  assert.deepEqual(g.errors, []);
  assert.match(g.lines.join("\n"), /NOTE: merge group diff \(\+1300 lines\)/);
  assert.match((await budget(wide, "HEAD", opts(wide))).errors.join("\n"), /\+1300 lines/);
});
