import assert from "node:assert/strict";
import { execFileSync, spawnSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";
import { applyToTree, checkManifest, patchBlobs } from "./patch-manifest.mjs";

const cli = fileURLToPath(new URL("./roll-chromium.mjs", import.meta.url));
const vts = "chrome/browser/ui/views/frame/vertical_tab_strip_region_view.cc";
const menu = "chrome/browser/ui/cocoa/renderer_context_menu/render_view_context_menu_mac_cocoa.mm";
const guard = "ui/menu.cc";
const domains = ["engine/patches/z-frame.patch", "engine/patches/a-menu.patch"];
const source = Array.from({ length: 80 }, (_, i) => i === 16 ? "show();" : `// line ${i}`).join("\n") + "\n";
const git = (dir, ...args) => execFileSync("git", ["-C", dir, ...args], { encoding: "utf8", stdio: "pipe" });
const read = (dir, rel) => fs.readFileSync(path.join(dir, rel), "utf8");
function put(dir, rel, bytes) {
  fs.mkdirSync(path.dirname(path.join(dir, rel)), { recursive: true });
  fs.writeFileSync(path.join(dir, rel), bytes);
}

function fixture(t) {
  const root = fs.mkdtempSync(path.join(os.tmpdir(), "roll-chromium-test-"));
  t.after(() => fs.rmSync(root, { force: true, recursive: true }));
  const src = path.join(root, "src");
  fs.mkdirSync(src);
  git(src, "init", "-q", "-b", "upstream");
  git(src, "config", "user.email", "dev@example.com");
  git(src, "config", "user.name", "Dev");
  put(src, "chrome/VERSION", "MAJOR=1\n");
  for (const file of [vts, guard, menu]) put(src, file, source);
  const commit = (subject) => {
    git(src, "add", "-A");
    git(src, "commit", "-qm", subject);
    return git(src, "rev-parse", "HEAD").trim();
  };
  const base = commit("upstream base");
  fs.mkdirSync(path.join(root, "engine/overlay"), { recursive: true });
  put(root, "engine/patches/manifest.json", JSON.stringify({
    schema: 1, apply: { kind: "git-apply", patches: domains }, upstreamPatches: [guard, vts, menu],
    upstreamReadOnly: [], legacyUnpatch: [], retiredZanOverlayFiles: ["old.h"],
    overlay: { root: "engine/overlay", zanOwnedDirs: [], upstreamOverwrites: [], upstreamDirAdditions: [] },
  }));
  for (const [i, files] of [[[vts, 8]], [[guard, 3], [menu, 5]]].entries()) {
    let patch = "";
    for (const [file, lines] of files) {
      put(src, file, source.replace("show();", "if (visible) show();"));
      patch += git(src, "diff", "--full-index", `-U${lines}`, "--", file);
    }
    put(root, domains[i], patch);
  }
  git(src, "restore", ".");
  const report = path.join(root, "reports", "chromium", "roll.json");
  const trace = path.join(root, "git-trace.jsonl");
  const run = (args, expected = 0, dir = src) => {
    const r = spawnSync(process.execPath, [cli, ...args, "--repo", root, "--chromium-dir", dir], {
      encoding: "utf8", env: { ...process.env, GIT_TRACE2_EVENT: trace },
    });
    assert.equal(r.status, expected, r.stderr || r.stdout);
    return (expected ? r.stderr : r.stdout).trim();
  };
  const roll = (to, args = [], exit = 0) => {
    run(["roll", "--from", base, "--to", to, "--report", report, ...args], exit);
    return JSON.parse(fs.readFileSync(report, "utf8"));
  };
  return { src, root, base, commit, run, roll, trace, report, patches: () => domains.map(p => read(root, p)) };
}

test("edit an expanded commit and export twice, keeping domain/file order, full IDs and per-file context", async t => {
  const { src, root, base, run, patches } = fixture(t);
  const initial = patches();
  const flags = ["export", "--base", base, "--head", "edit"];
  const head = run(["expand", "--base", base, "--branch", "edit", "--check-clean"]);
  assert.equal(git(src, "rev-parse", "HEAD").trim(), base);
  assert.equal(git(src, "rev-parse", "edit").trim(), head);
  assert.deepEqual(git(src, "log", "--reverse", "--format=%(trailers:key=Zan-Patch,valueonly)", base + "..edit")
    .trim().split(/\n+/), domains);
  run(flags);
  assert.deepEqual(patches(), initial);
  git(src, "switch", "edit");
  put(src, guard, read(src, guard).replace("if (visible)", "if (menu_visible)"));
  git(src, "commit", "-a", "--amend", "--no-edit");
  const headTree = git(src, "rev-parse", "HEAD^{tree}").trim();
  git(src, "switch", "upstream");
  assert.equal(run(flags), headTree);
  const changed = patches();
  assert.equal(changed[0], initial[0]);
  assert.notEqual(changed[1], initial[1]);
  assert.deepEqual(patchBlobs(changed[1]).map(b => b.target), [guard, menu]);
  assert.deepEqual(await checkManifest(root), []);
  assert.equal(run(flags), headTree);
  assert.deepEqual(patches(), changed);

  // Independent oracle: the shipping applier against a real checkout on base, then again warm.
  await applyToTree(root, src, () => {});
  git(src, "add", "-A");
  assert.equal(git(src, "write-tree").trim(), headTree);
  const notes = [];
  await applyToTree(root, src, line => notes.push(line));
  assert.equal(git(src, "diff"), "");
  assert.equal(notes.filter(s => s.startsWith("already applied:")).length, 2);
});

test("export preserves a sibling's mixed U3/U26 hunks and the domain preamble", async t => {
  const { src, root, base, run, patches } = fixture(t);
  put(src, guard, source.replace("show();", "guard();").replace("// line 72", "close();"));
  const hunks = width => git(src, "diff", "--full-index", `-U${width}`, "--", guard).split(/^(?=@@ )/m);
  const [header, first] = hunks(3);
  const original = "Menu changes.\n\n" + header + first + hunks(26)[2];
  const menuBlock = patches()[1].split(/^(?=diff --git )/m)[1];
  put(root, domains[1], original + menuBlock);
  git(src, "restore", ".");
  run(["expand", "--base", base, "--branch", "edit"]);
  git(src, "switch", "edit");
  put(src, menu, source.replace("show();", "openMenu();"));
  git(src, "commit", "-a", "--amend", "--no-edit");
  const refreshed = git(src, "diff", "--full-index", "-U5", "HEAD^", "HEAD", "--", menu);
  const tree = git(src, "rev-parse", "HEAD^{tree}").trim();
  git(src, "switch", "upstream");
  for (let i = 0; i < 2; i++) {
    assert.equal(run(["export", "--base", base, "--head", "edit"]), tree);
    assert.equal(patches()[1], original + refreshed);
    await applyToTree(root, src, () => {});
    git(src, "add", "-A");
    assert.equal(git(src, "write-tree").trim(), tree);
  }
});

test("3-way replay merges a change inside the old hunk context, writes and cold-verifies the target tree", async t => {
  const { src, root, base, roll, commit, patches } = fixture(t);
  const before = patches();
  put(src, guard, "// new preface\n" + source.replace("// line 14", "// upstream comment"));
  const to = commit("Move the menu and revise its context");
  assert.notEqual(spawnSync("git", ["-C", src, "apply", "--check", path.join(root, domains[1])]).status, 0);
  const r = roll(to, ["--write"]);
  assert.equal(r.status, "clean");
  assert.equal(r.from, base);
  assert.equal(r.to, to);
  assert.match(r.rangeDiff, /Zan: a-menu/);
  assert.deepEqual(r.upstream.commits, [{ sha: to, subject: "Move the menu and revise its context" }]);
  assert.notDeepEqual(patches(), before);
  assert.equal(git(src, "status", "--porcelain"), "");
  await applyToTree(root, src, () => {});
  git(src, "add", "-A");
  assert.equal(git(src, "write-tree").trim(), r.coldTree);
  assert.equal(r.coldTree, git(src, "rev-parse", r.head + "^{tree}").trim());
  assert.match(read(src, guard), /^\/\/ new preface/);
  assert.match(read(src, guard), /upstream comment\n\/\/ line 15\nif \(visible\) show\(\);/);
});

test("a conflict names its exact domain and files and includes commits touching its sibling files", t => {
  const { src, base, roll, commit, trace, patches } = fixture(t);
  const before = patches();
  put(src, menu, "// upstream\n" + source);
  const related = commit("Cocoa menu plumbing");
  put(src, guard, source.replace("show();", "launch();"));
  put(src, "ui/shortcut.cc", "show();\n");
  const to = commit("Replace menu entry point");
  put(src, "scratch", "uncommitted\n");
  git(src, "add", "scratch");
  put(src, "scratch", "also unstaged\n");
  const status = git(src, "status", "--porcelain=v1");
  const index = git(src, "write-tree");
  const worktrees = git(src, "worktree", "list", "--porcelain");
  const r = roll(to, ["--write"], 2);
  const commands = fs.readFileSync(trace, "utf8").trim().split("\n").map(l => JSON.parse(l))
    .filter(event => event.event === "cmd_name").map(event => event.name);
  assert.ok(commands.includes("merge-tree"));
  assert.ok(!commands.includes("worktree"));
  assert.equal(r.status, "conflict");
  assert.deepEqual(r.addedPaths, ["ui/shortcut.cc"]);
  assert.equal(r.from, base);
  assert.equal(r.conflict.patch, domains[1]);
  assert.deepEqual(r.conflict.files, [guard]);
  assert.deepEqual(r.upstream.paths, [guard, menu]);
  assert.deepEqual(r.upstream.commits.map(c => c.sha), [to, related]);
  assert.match(r.upstream.stat, /Replace menu entry point/);
  assert.match(r.upstream.stat, /Cocoa menu plumbing/);
  assert.deepEqual(patches(), before);
  assert.equal(git(src, "worktree", "list", "--porcelain"), worktrees);
  assert.equal(git(src, "status", "--porcelain=v1"), status);
  assert.equal(git(src, "write-tree"), index);
  assert.equal(read(src, "scratch"), "also unstaged\n");
});

test("a clean dry run exposes a new unguarded entry point and upstream-only added paths", t => {
  const { src, roll, commit, patches } = fixture(t);
  const before = patches();
  put(src, guard, source + "\nvoid keyboardEntry() { show(); }\n");
  const call = commit("Add a keyboard menu entry");
  put(src, "ui/shortcut.cc", "void alternateEntry() { show(); }\n");
  const to = commit("Add a separate caller");
  const r = roll(to);
  assert.equal(r.status, "clean");
  assert.deepEqual(r.upstream.commits, [{ sha: call, subject: "Add a keyboard menu entry" }]);
  assert.ok(r.upstream.stat.includes(guard));
  assert.deepEqual(r.addedPaths, ["ui/shortcut.cc"]);
  assert.ok(r.rangeDiff);
  assert.deepEqual(patches(), before);
});

test("dirty and stale inputs, an invalid stack, and an undeclared write leave the queue and refs intact", t => {
  const { src, base, run, patches } = fixture(t);
  const before = patches();
  const expand = ["expand", "--base", base, "--branch", "edit"];
  put(src, "untracked", "keep");
  assert.match(run([...expand, "--check-clean"], 1), /dirty/);
  run(expand);
  git(src, "switch", "edit");
  put(src, "untracked", "keep!");
  git(src, "add", "untracked");
  git(src, "commit", "--amend", "--no-edit");
  const flags = ["export", "--base", base, "--head", "HEAD"];
  assert.match(run(flags, 1), /changed paths differ/);
  git(src, "commit", "--amend", "-qm", "missing trailer");
  assert.match(run(flags, 1), /Zan-Patch/);
  assert.match(run(["expand", "--branch", "stale", "--base", "edit"], 1), /pre-images/);
  assert.equal(git(src, "branch", "--list", "stale"), "");
  assert.deepEqual(patches(), before);
});

test("an upstream-absorbed domain stops for review instead of silently dropping an empty commit", t => {
  const { src, root, roll, commit, patches } = fixture(t);
  const before = patches();
  git(src, "apply", path.join(root, domains[0]));
  put(src, "ui/shortcut.cc", "show();\n");
  const to = commit("Adopt frame visibility upstream");
  const worktrees = git(src, "worktree", "list", "--porcelain");
  const r = roll(to, ["--write"], 2);
  assert.equal(r.status, "empty");
  assert.deepEqual(r.addedPaths, ["ui/shortcut.cc"]);
  assert.equal(r.conflict.patch, domains[0]);
  assert.deepEqual(r.conflict.files, []);
  assert.equal(r.upstream.commits[0].sha, to);
  assert.deepEqual(patches(), before);
  assert.equal(git(src, "worktree", "list", "--porcelain"), worktrees);
});

test("edited domains retain observed U26/U10 contexts and untouched domains keep their exact bytes", t => {
  const { src, root, base, run } = fixture(t);
  const diff = (file, width, ...refs) => git(src, "-c", "diff.suppressBlankEmpty=false", "diff",
    "--full-index", `-U${width}`, ...refs, "--", file);
  for (const file of [vts, guard, menu]) put(src, file, source.replace("show();", "if (visible) show();"));
  const original = "Domain note retained verbatim.\n\n" + diff(vts, 26);
  put(root, domains[0], original);
  put(root, domains[1], diff(guard, 26) + diff(menu, 10));
  git(src, "restore", ".");
  run(["expand", "--base", base, "--branch", "edit"]);
  git(src, "switch", "edit");
  for (const file of [guard, menu]) put(src, file, read(src, file).replace("if (visible)", "if (menu_visible)"));
  git(src, "commit", "-a", "--amend", "--no-edit");
  git(src, "config", "diff.suppressBlankEmpty", "true");
  run(["export", "--base", base, "--head", "edit"]);
  assert.equal(read(root, domains[0]), original);
  assert.equal(read(root, domains[1]), diff(guard, 26, "HEAD^", "HEAD") + diff(menu, 10, "HEAD^", "HEAD"));
});

test("a subdirectory is rejected before applying paths relative to the wrong root", t => {
  const { src, base, run } = fixture(t);
  assert.match(run(["expand", "--base", base, "--branch", "wrong"], 1, path.join(src, "ui")), /Git worktree root/);
  assert.equal(git(src, "branch", "--list", "wrong"), "");
});

test("a merge-tree usage error retains Git's exit status and diagnostic", t => {
  const { src, root, base, report } = fixture(t);
  // Inject an unsupported option only when the CLI invokes merge-tree. Git itself produces status 129 and stderr.
  const preload = path.join(root, "inject.cjs");
  put(root, "inject.cjs", `
    const cp = require("node:child_process");
    const exec = cp.execFileSync;
    cp.execFileSync = function (file, args, opts) {
      if (file === "git" && args.includes("merge-tree")) args = [...args, "--roll-test-unknown-option"];
      return exec(file, args, opts);
    };
    require("node:module").syncBuiltinESMExports();
  `);
  const r = spawnSync(process.execPath, ["--require", preload, cli, "roll", "--repo", root,
    "--chromium-dir", src, "--from", base, "--to", base, "--report", report], { encoding: "utf8" });
  const direct = spawnSync("git", ["-C", src, "merge-tree", "--write-tree", "--name-only", "--no-messages",
    "-z", `--merge-base=${base}`, base, base, "--roll-test-unknown-option"], {
    encoding: "utf8", env: { ...process.env, LC_ALL: "C" },
  });
  assert.equal(direct.status, 129, direct.stderr);
  assert.match(direct.stderr, /merge-tree/i);
  assert.equal(r.status, direct.status, r.stderr);
  assert.ok(r.stderr.includes(direct.stderr.trimEnd()), r.stderr);
  const result = JSON.parse(fs.readFileSync(report, "utf8"));
  assert.equal(result.status, "error");
  assert.ok(result.error.includes(direct.stderr.trimEnd()), result.error);
});
