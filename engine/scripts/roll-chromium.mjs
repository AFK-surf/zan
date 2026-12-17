#!/usr/bin/env node
// Keep the durable queue in patches/. Only expand publishes a Chromium branch.
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { parseArgs } from "node:util";
import { MANIFEST_REL, checkManifest, patchBlobs, readManifest } from "./patch-manifest.mjs";

const usage = `roll-chromium.mjs <command> --chromium-dir DIR [--repo ZAN]
  expand --base REF --branch NAME [--check-clean]
  export --base REF --head REF
  roll --from REF --to REF --report FILE [--write]`;
function git(dir, args, { input, index } = {}) {
  const env = { ...process.env, LC_ALL: "C", GIT_TERMINAL_PROMPT: "0" };
  // The caller may be running from a hook. Never stage in its index or redirect its worktree.
  for (const key of ["GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE", "GIT_COMMON_DIR"]) delete env[key];
  if (index) env.GIT_INDEX_FILE = index;
  return execFileSync("git", ["-C", dir, "-c", "core.hooksPath=" + os.devNull,
    "-c", "user.name=Zan patch stack", "-c", "user.email=patch-stack@zan.invalid",
    "-c", "commit.gpgSign=false", "--literal-pathspecs", ...args], {
    input, env, encoding: "utf8", stdio: "pipe", maxBuffer: 256 * 1024 * 1024,
  });
}

const oid = (dir, ref, type = "commit") =>
  git(dir, ["rev-parse", "--verify", "--end-of-options", `${ref}^{${type}}`]).trim();
const names = (out) => out.split("\0").filter(Boolean);

async function validManifest(repo) {
  const errors = await checkManifest(repo);
  if (errors.length) throw new Error(errors.join("\n"));
}

function images(dir, index, blocks, side) {
  const entries = names(git(dir, ["ls-files", "--stage", "-z", "--", ...blocks.map(b => b.target)], { index }));
  const staged = new Set(entries);
  return blocks.every(b => staged.has(`${b.mode} ${b[side]} 0\t${b.target}`));
}

// An isolated Git index represents the entire base tree, without materializing a second Chromium checkout.
// Validate object IDs as well as hunks: git apply on its own can accept a patch at an offset on a stale base.
function applyQueue(dir, scratch, base, queue, { commits = false } = {}) {
  const index = path.join(scratch, commits ? "expand.index" : "cold.index");
  git(dir, ["read-tree", base], { index });
  let head = base;
  function applyPass(cold) {
    for (const { rel, text, blocks } of queue) {
      if (!cold && images(dir, index, blocks, "after")) {
        git(dir, ["apply", "--cached", "--reverse", "--check", "-"], { index, input: text });
        continue;
      }
      if (!images(dir, index, blocks, "before")) throw new Error(`${rel}: base does not match declared pre-images`);
      git(dir, ["apply", "--cached", "--whitespace=nowarn", "-"], { index, input: text });
      if (!images(dir, index, blocks, "after")) throw new Error(`${rel}: applied tree does not match declared post-images`);
      if (commits) {
        const tree = git(dir, ["write-tree"], { index }).trim();
        head = git(dir, ["commit-tree", tree, "-p", head, "-m", `Zan: ${path.basename(rel, ".patch")}`,
          "-m", `Zan-Patch: ${rel}`]).trim();
      }
    }
    return git(dir, ["write-tree"], { index }).trim();
  }
  const tree = applyPass(true);
  if (!commits && applyPass(false) !== tree) throw new Error("warm application changed the tree");
  return { head, tree };
}

function stack(dir, base, head, queue) {
  const commits = git(dir, ["rev-list", "--reverse", `${base}..${head}`]).trim().split("\n").filter(Boolean);
  if (commits.length !== queue.length) throw new Error(`expected ${queue.length} patch commits, found ${commits.length}`);
  let parent = base;
  return commits.map((commit, i) => {
    const { rel, blocks } = queue[i];
    const meta = git(dir, ["show", "-s", "--format=%P%x00%(trailers:key=Zan-Patch,valueonly)", commit]).trimEnd();
    if (meta !== `${parent}\0${rel}`) throw new Error(`${commit}: expected a single parent ${parent} and Zan-Patch: ${rel}`);
    const fields = names(git(dir, ["diff", "--raw", "--no-abbrev", "--no-renames", "-z", parent, commit]));
    // --raw -z emits pairs: ":oldmode newmode oldblob newblob status", then the literal path.
    const changes = new Map();
    for (let j = 0; j < fields.length; j += 2) changes.set(fields[j + 1], fields[j]);
    if (changes.size !== blocks.length || blocks.some(b => !changes.has(b.target))) {
      throw new Error(`${rel}: changed paths differ from the declared domain: ${JSON.stringify([...changes.keys()])}`);
    }
    const unchanged = new Set(blocks
      .filter(b => changes.get(b.target) === `:${b.mode} ${b.mode} ${b.before} ${b.after} M`)
      .map(b => b.target));
    parent = commit;
    return { commit, unchanged };
  });
}

function contextWidth(block) {
  let width = 3;
  for (const hunk of block.split(/^@@ [^\n]*\n/m).slice(1)) {
    const lines = hunk.replace(/\n$/, "").split("\n").filter(line => !line.startsWith("\\"));
    // Git may omit the prefix space on blank context lines (diff.suppressBlankEmpty).
    const context = line => line === "" || line.startsWith(" ");
    let first = 0;
    let end = lines.length;
    while (first < end && context(lines[first])) first++;
    while (end > first && context(lines[end - 1])) end--;
    width = Math.max(width, first, lines.length - end);
  }
  return width;
}

function renderPatch(dir, { commit, unchanged }, { text, blocks }) {
  if (unchanged.size === blocks.length) return text; // Keep original hunk boundaries, preamble and bytes for untouched domains.
  const sections = text.split(/^(?=diff --git )/m);
  const preamble = text.startsWith("diff --git ") ? "" : sections.shift();
  if (sections.length !== blocks.length) throw new Error(`${commit}: patch section count mismatch`);
  return preamble + blocks.map(({ target }, i) => {
    if (unchanged.has(target)) return sections[i];
    return git(dir, ["-c", "diff.suppressBlankEmpty=false", "diff", "--binary",
      "--full-index", "--no-renames", "--no-ext-diff", "--no-textconv", "--no-color", "--src-prefix=a/",
      "--dst-prefix=b/", "--diff-algorithm=myers", "--indent-heuristic", "--inter-hunk-context=0",
      `-U${contextWidth(sections[i])}`, `${commit}^`, commit, "--", target]);
  }).join("");
}

async function exportQueue(repo, dir, scratch, base, head, queue) {
  const commits = stack(dir, base, head, queue);
  const stage = path.join(scratch, "candidate");
  fs.mkdirSync(path.join(stage, "engine/patches"), { recursive: true });
  fs.copyFileSync(path.join(repo, MANIFEST_REL), path.join(stage, MANIFEST_REL));
  const { overlay } = readManifest(repo);
  if (fs.existsSync(path.join(repo, overlay.root))) {
    fs.cpSync(path.join(repo, overlay.root), path.join(stage, overlay.root), { recursive: true });
  }
  const candidate = queue.map((patch, i) => {
    const { rel } = patch;
    const text = renderPatch(dir, commits[i], patch);
    fs.mkdirSync(path.dirname(path.join(stage, rel)), { recursive: true });
    fs.writeFileSync(path.join(stage, rel), text);
    return { rel, text, blocks: patchBlobs(text) };
  });
  await validManifest(stage);
  const { tree } = applyQueue(dir, scratch, base, candidate);
  const expected = oid(dir, head, "tree");
  if (tree !== expected) throw new Error(`cold tree ${tree} differs from HEAD tree ${expected}`);

  // Validate the whole queue before replacing the first file. Keep same-filesystem backups for rollback.
  const lock = path.join(repo, "engine/.roll-chromium-export");
  fs.mkdirSync(lock);
  const replaced = [];
  let keepBackups = false;
  try {
    if (!fs.readFileSync(path.join(repo, MANIFEST_REL)).equals(fs.readFileSync(path.join(stage, MANIFEST_REL)))) {
      throw new Error("manifest changed during export");
    }
    for (const { rel, text } of queue) {
      if (fs.readFileSync(path.join(repo, rel), "utf8") !== text) throw new Error(`${rel} changed during export`);
    }
    for (const [i, { rel, text }] of candidate.entries()) {
      if (text === queue[i].text) continue;
      const dest = path.join(repo, rel);
      const backup = path.join(lock, String(i));
      const next = path.join(lock, "next");
      fs.copyFileSync(dest, backup);
      fs.writeFileSync(next, text, { mode: fs.statSync(dest).mode });
      fs.renameSync(next, dest);
      replaced.push({ dest, backup });
    }
  } catch (err) {
    const failures = [];
    for (const { dest, backup } of replaced.reverse()) {
      try { fs.renameSync(backup, dest); } catch (undo) { failures.push(undo.message); }
    }
    if (failures.length) {
      keepBackups = true;
      throw new Error(`${err.message}; rollback incomplete, backups in ${lock}: ${failures.join(", ")}`);
    }
    throw err;
  } finally {
    if (!keepBackups) fs.rmSync(lock, { recursive: true, force: true });
  }
  return tree;
}

function upstream(dir, range, paths) {
  const history = git(dir, ["log", "--format=%H%x00%s", range, "--", ...paths]).trimEnd();
  return {
    paths,
    commits: history ? history.split("\n").map(line => {
      const [sha, subject] = line.split("\0");
      return { sha, subject };
    }) : [],
    stat: git(dir, ["log", "--no-color", "--format=oneline", "--stat", "--stat-width=160", range, "--", ...paths]),
  };
}

async function roll(repo, dir, scratch, from, to, queue, reportFile, write) {
  const { head: oldHead } = applyQueue(dir, scratch, from, queue, { commits: true });
  fs.mkdirSync(path.dirname(reportFile), { recursive: true });
  const range = `${from}..${to}`;
  const report = { from, to, oldHead, status: "error" };
  const save = () => fs.writeFileSync(reportFile, JSON.stringify(report, null, 2) + "\n");
  try {
    // Include new files even if the commit introducing a new entry point never touched a patched path.
    report.addedPaths = names(git(dir, ["diff", "--no-renames", "--name-only", "--diff-filter=A", "-z", from, to]));
    const commits = git(dir, ["rev-list", "--reverse", `${from}..${oldHead}`]).trim().split("\n");
    let oldParent = from;
    let newParent = to;
    for (const [i, commit] of commits.entries()) {
      const domain = queue[i];
      let tree;
      let files = [];
      let conflict = false;
      try {
        [tree] = names(git(dir, ["merge-tree", "--write-tree", "--name-only", "--no-messages", "-z",
          `--merge-base=${oldParent}`, newParent, commit]));
      } catch (err) {
        if (err.status !== 1) throw err;
        // With --no-messages -z the conflict output is tree NUL, then each unmerged path NUL.
        [tree, ...files] = names(err.stdout);
        if (!/^[0-9a-f]{40}$/.test(tree)) throw err;
        conflict = true;
      }
      if (conflict || tree === oid(dir, newParent, "tree")) {
        report.status = conflict ? "conflict" : "empty";
        report.conflict = { patch: domain.rel, commit, files };
        report.upstream = upstream(dir, range, [...new Set([...files, ...domain.blocks.map(b => b.target)])]);
        save();
        return 2;
      }
      const message = git(dir, ["show", "-s", "--format=format:%B", commit]);
      newParent = git(dir, ["commit-tree", tree, "-p", newParent, "-F", "-"], { input: message }).trim();
      oldParent = commit;
    }
    report.head = newParent;
    report.rangeDiff = git(dir, ["range-diff", "--no-color", `${from}..${oldHead}`, `${to}..${report.head}`]);
    report.upstream = upstream(dir, range, queue.flatMap(p => p.blocks.map(b => b.target)));
    if (write) report.coldTree = await exportQueue(repo, dir, scratch, to, report.head, queue);
    else stack(dir, to, report.head, queue);
    report.status = "clean";
  } catch (err) {
    report.status = "error";
    report.error = err.message;
    try { save(); } catch (io) { console.error(`Could not write ${reportFile}: ${io.message}`); }
    throw err;
  }
  save();
  return 0;
}

async function main() {
  const [command, ...args] = process.argv.slice(2);
  const required = { expand: ["base", "branch"], export: ["base", "head"], roll: ["from", "to", "report"] };
  if (!Object.hasOwn(required, command)) throw new Error(usage);
  const keys = ["chromium-dir", ...required[command]];
  const options = Object.fromEntries(["repo", ...keys].map(k => [k, { type: "string" }]));
  if (command === "roll") options.write = { type: "boolean" };
  if (command === "expand") options["check-clean"] = { type: "boolean" };
  const { values } = parseArgs({ args, options });
  for (const k of keys) if (!values[k]) throw new Error(`missing --${k}\n${usage}`);
  const repo = path.resolve(values.repo ?? fileURLToPath(new URL("../../", import.meta.url)));
  const dir = path.resolve(values["chromium-dir"]);
  if (git(dir, ["rev-parse", "--show-prefix"]) !== "\n") throw new Error("--chromium-dir must be a Git worktree root");
  await validManifest(repo);
  const queue = readManifest(repo).apply.patches.map(rel => {
    const text = fs.readFileSync(path.join(repo, rel), "utf8");
    return { rel, text, blocks: patchBlobs(text) };
  });
  const scratch = fs.mkdtempSync(path.join(os.tmpdir(), "zan-roll-"));
  try {
    if (command === "roll") return await roll(repo, dir, scratch, oid(dir, values.from), oid(dir, values.to),
      queue, path.resolve(values.report), values.write);
    const base = oid(dir, values.base);
    if (command === "export") {
      console.log(await exportQueue(repo, dir, scratch, base, oid(dir, values.head), queue));
    } else {
      if (values["check-clean"] && git(dir, ["status", "--porcelain", "--untracked-files=normal"])) {
        throw new Error("Chromium checkout is dirty (--check-clean)");
      }
      const { head } = applyQueue(dir, scratch, base, queue, { commits: true });
      git(dir, ["branch", "--no-track", "--", values.branch, head]);
      console.log(head);
    }
    return 0;
  } finally {
    fs.rmSync(scratch, { recursive: true, force: true });
  }
}

try {
  process.exitCode = await main();
} catch (err) {
  console.error(err.message);
  process.exitCode = err.status || 1;
}
