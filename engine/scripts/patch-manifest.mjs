#!/usr/bin/env node
// The declared Chromium patch surface (engine/patches/manifest.json) and the gates that read it.
// Node builtins only: check-pr-budget.sh runs the base ref's copy of this file from a temp dir, so a
// PR never measures itself with a ruler it changed.
//
//   apply --src CHROMIUM_SRC [--repo DIR]  apply the declared patches and overlay to a (warm) Chromium checkout
//   check [--repo DIR] [--base REF]        manifest red lines + patch surface trend (no network)
//   cold-check [--repo DIR] [--upstream-dir DIR]
//                                          cold-apply on the pinned Chromium commit, hold the full write set to the manifest
//   render-delta --base REF [--head REF] [--repo DIR] [--upstream-dir DIR]
//                                          render both refs on the same pin, print the shipped diff as JSON
//   budget --base REF [--repo DIR] [--merge-group] [--upstream-dir DIR]
//                                          the 1,200-line cap, with declared .patch lines counted as what they render
import { execFileSync } from "node:child_process";
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath, pathToFileURL } from "node:url";

export const MANIFEST_REL = "engine/patches/manifest.json";
// what the retired node-entry applier left in warm trees
const PATCH_STATE = ".zan-patch-state.json";
const VERSION_REL = "chrome/VERSION";
// Room for a format-patch header; anything longer is text the render-delta budget would not see.
const MAX_PREAMBLE_LINES = 40;
export const DIFF_CAP = 1200;

function gitEnv(cwd = os.tmpdir()) {
  return { ...process.env, GIT_CEILING_DIRECTORIES: path.dirname(path.resolve(cwd)) };
}

// Runs git so that it ends: killed after `limitMs`, for a git that hangs would keep the one Chromium build lock with it,
// and given its `input` as a file. (Through node's pipe, git was seen waiting for an end of input that never came.)
export class GitRunError extends Error {}
export class GitTimeout extends GitRunError {}

// What git started dies with it. The time limit only kills the process node started, and on Windows that is Git for
// Windows' launcher: the real git.exe and its sh.exe lived on. Returns why it could not, or "".
function killTree(pid, ownGroup, startedMs, killedMs) {
  if (process.platform !== "win32") {
    if (ownGroup) try { process.kill(-pid, "SIGKILL"); } catch { /* the group is already gone */ }
    return "";
  }
  try {
    const rows = execFileSync("powershell", ["-NoProfile", "-NonInteractive", "-Command",
      'Get-CimInstance Win32_Process | ForEach-Object { "$($_.ProcessId) $($_.ParentProcessId) $(([DateTimeOffset]$_.CreationDate).ToUnixTimeMilliseconds())" }'],
      { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"], timeout: 60_000 }).split(/\r?\n/).map((l) => l.trim().split(" ").map(Number));
    const doomed = windowsDescendants(rows, pid, startedMs, killedMs);
    if (doomed.length) execFileSync("taskkill", ["/F", ...doomed.flatMap((id) => ["/PID", String(id)])], { stdio: ["ignore", "pipe", "pipe"], timeout: 60_000 });
    return "";
  } catch (err) {
    return String(err.stderr || err.message).trim().split("\n")[0];
  }
}

// From [id, parent id, created ms] rows: what the process `pid`, alive from `startedMs` to `killedMs`, left behind.
// A dead parent's id stays on its children and Windows reuses ids, so a child counts only if it was created while its
// parent was there: the root's between the two times, anyone else's no earlier than the parent itself.
export function windowsDescendants(rows, pid, startedMs, killedMs) {
  const born = new Map(rows.map(([id, , at]) => [id, at]));
  const doomed = new Set();
  for (let grew = true; grew;) {
    grew = false;
    for (const [id, parent, at] of rows) {
      if (id === pid || doomed.has(id)) continue;
      const mine = parent === pid ? at >= startedMs && at <= killedMs : doomed.has(parent) && at >= born.get(parent);
      if (mine) { doomed.add(id); grew = true; }
    }
  }
  return [...doomed];
}

// Off Windows git gets its own process group, so that the whole group can be killed. Not at a terminal: there Ctrl-C
// must still reach git, and it only reaches the terminal's own group.
export function gitOwnsGroup(stdinIsTTY = process.stdin.isTTY, platform = process.platform) {
  return platform !== "win32" && !stdinIsTTY;
}

export function runGit(args, { input, limitMs = 120_000, ownGroup = gitOwnsGroup(), stdio = ["ignore", "pipe", "pipe"], ...opts } = {}) {
  const set = process.env.ZAN_GIT_TIMEOUT_MS;
  const timeout = set ? Number(set) : limitMs;
  if (!Number.isInteger(timeout) || timeout <= 0) throw new GitRunError(`ZAN_GIT_TIMEOUT_MS must be a whole number of milliseconds above 0, not "${set}"`);
  const dir = input === undefined ? null : fs.mkdtempSync(path.join(os.tmpdir(), "zan-git-in-"));
  let fd;
  const startedMs = Date.now();
  try {
    if (dir) {
      fs.writeFileSync(path.join(dir, "in"), input);
      fd = fs.openSync(path.join(dir, "in"), "r");
    }
    return execFileSync("git", args, { timeout, killSignal: "SIGKILL", detached: ownGroup, stdio: dir ? [fd, "pipe", "pipe"] : stdio, ...opts });
  } catch (err) {
    if (err.code === "ETIMEDOUT") {
      const left = err.pid ? killTree(err.pid, ownGroup, startedMs, Date.now()) : "";
      throw new GitTimeout(`git ${args.join(" ")} did not finish in ${timeout / 1000}s and was killed${left ? `; what it started could not be killed (${left})` : ""}`);
    }
    throw err;
  } finally {
    if (fd !== undefined) fs.closeSync(fd);
    if (dir) fs.rmSync(dir, { recursive: true, force: true });
  }
}

// The files a unified diff touches, as git itself parses them, and what a declared patch may not do.
export function gitPatchTargets(text) {
  const forbidden = [];
  const first = text.search(/^diff --git /m);
  const preamble = first < 0 ? text : text.slice(0, first);
  if (preamble.split("\n").length > MAX_PREAMBLE_LINES) forbidden.push(`a ${preamble.split("\n").length}-line preamble`);
  const headers = (text.match(/^diff --git /gm) ?? []).length;
  const run = (args) => runGit(["apply", ...args], { input: text, cwd: os.tmpdir(), env: gitEnv(), encoding: "utf8" });
  let numstat;
  let summary;
  try {
    numstat = run(["--numstat", "-z", "-"]);
    summary = run(["--summary", "-"]);
  } catch (err) {
    if (err instanceof GitRunError) throw err;
    return { targets: [], forbidden: [...forbidden, `unparseable by git apply (${String(err.stderr || err.message).trim().split("\n")[0]})`] };
  }
  const targets = [];
  const fields = numstat.split("\0");
  for (let i = 0; i < fields.length - 1; i++) {
    const [added, deleted, name] = fields[i].split("\t");
    if (name === "") {
      forbidden.push(`${fields[i + 1]} -> ${fields[i + 2]} (rename)`);
      targets.push(fields[i + 2]);
      i += 2;
      continue;
    }
    if (added === "-" || deleted === "-") forbidden.push(`${name} (binary)`);
    targets.push(name);
  }
  for (const line of summary.split("\n").filter((l) => l.trim())) forbidden.push(`${line.trim()}`);
  if (targets.length !== headers) forbidden.push(`${headers} diff headers but git parsed ${targets.length} files`);
  return { targets, forbidden };
}

// Each file of a patch with the full pre- and post-image blob ids `git diff --full-index` records.
export function patchBlobs(text) {
  return text.split(/^(?=diff --git )/m).filter((b) => b.startsWith("diff --git ")).map((block) => {
    const target = block.match(/^diff --git a\/(\S+) b\/\S+/)?.[1];
    const index = block.match(/^index ([0-9a-f]{40})\.\.([0-9a-f]{40}) (100644|100755)$/m);
    return { target, before: index?.[1], after: index?.[2], mode: index?.[3] };
  });
}

function readJson(file) {
  return JSON.parse(fs.readFileSync(file, "utf8"));
}

export function readManifest(repoDir) {
  return readJson(path.join(repoDir, MANIFEST_REL));
}

function walk(dir, base = dir) {
  if (!fs.existsSync(dir)) return [];
  return fs.readdirSync(dir, { withFileTypes: true }).flatMap((e) => {
    const full = path.join(dir, e.name);
    return e.isDirectory() ? walk(full, base) : [path.relative(base, full).split(path.sep).join("/")];
  });
}

export function overlayFiles(repoDir, manifest) {
  return walk(path.join(repoDir, manifest.overlay.root));
}

function badRel(rel) {
  return typeof rel !== "string" || rel === "" || rel.startsWith("/") || rel.includes("\\") ||
    rel.split("/").some((part) => part === ".." || part === "." || part === "");
}

// Each carrier owns its own files. Membership in the union of all patches is insufficient.
function contractErrors(contracts, carriers) {
  if (contracts === undefined) return [];
  if (!Array.isArray(contracts)) return ["contracts must be an array"];
  const errors = [];
  const ids = new Set();
  const fields = ["id", "guardSymbol", "sideEffect", "writes", "positiveTestIds", "negativeTestIds"];
  const strings = xs => Array.isArray(xs) && xs.length > 0 && new Set(xs).size === xs.length &&
    xs.every(x => typeof x === "string" && x.trim().length);
  for (const c of contracts) {
    if (!c || typeof c !== "object" || Object.keys(c).some(k => !fields.includes(k)) ||
        ![c.id, c.guardSymbol, c.sideEffect].every(s => typeof s === "string" && s.trim()) ||
        !c.writes || typeof c.writes !== "object" || Array.isArray(c.writes) || !Object.keys(c.writes).length ||
        !strings(c.positiveTestIds) || !strings(c.negativeTestIds)) {
      errors.push("invalid contract fields: " + JSON.stringify(c));
      continue;
    }
    if (ids.has(c.id)) errors.push("duplicate contract id: " + c.id);
    ids.add(c.id);
    for (const [source, files] of Object.entries(c.writes)) {
      const owned = carriers.get(source);
      if (!owned || !strings(files)) errors.push(`${c.id}: unknown carrier or invalid protected files: ${source}`);
      else for (const rel of files) if (!owned.has(rel)) errors.push(`${c.id}: ${source} does not write ${rel}`);
    }
    for (const id of [...c.positiveTestIds, ...c.negativeTestIds]) {
      const [rel, title, ...rest] = id.split("#");
      if (badRel(rel) || !/test/.test(path.basename(rel)) || rest.length || title === "") {
        errors.push(`${c.id}: invalid test id ${id}`);
      }
    }
  }
  return errors;
}

// Returns the red-line violations of a repo snapshot's declared patch surface (no network).
export async function checkManifest(repoDir) {
  const errors = [];
  let m;
  try {
    m = readManifest(repoDir);
  } catch (err) {
    return [`cannot read ${MANIFEST_REL}: ${err.message}`];
  }
  if (m.schema !== 1) errors.push(`${MANIFEST_REL}: unsupported schema ${m.schema}`);
  const lists = {
    upstreamPatches: m.upstreamPatches,
    upstreamReadOnly: m.upstreamReadOnly,
    legacyUnpatch: m.legacyUnpatch,
    "overlay.upstreamOverwrites": m.overlay?.upstreamOverwrites,
    "overlay.upstreamDirAdditions": m.overlay?.upstreamDirAdditions,
  };
  for (const [name, list] of Object.entries(lists)) {
    if (!Array.isArray(list)) {
      errors.push(`${MANIFEST_REL}: ${name} must be an array`);
      continue;
    }
    for (const rel of list) if (badRel(rel)) errors.push(`${MANIFEST_REL}: ${name} has an invalid path ${JSON.stringify(rel)}`);
    if (new Set(list).size !== list.length) errors.push(`${MANIFEST_REL}: ${name} lists a path twice`);
  }
  if (errors.length) return errors;
  if (m.upstreamPatches.length === 0) errors.push(`${MANIFEST_REL}: upstreamPatches is empty`);
  const owned = m.overlay.zanOwnedDirs ?? [];
  if (!Array.isArray(owned) || owned.some((d) => badRel(d.replace(/\/$/, "")) || !d.endsWith("/")))
    errors.push(`${MANIFEST_REL}: overlay.zanOwnedDirs must be relative directories ending in /`);
  if (!Array.isArray(m.retiredZanOverlayFiles) || m.retiredZanOverlayFiles.length === 0 ||
      m.retiredZanOverlayFiles.some((n) => typeof n !== "string" || n.includes("/")))
    errors.push(`${MANIFEST_REL}: retiredZanOverlayFiles must be a non-empty list of file names`);
  if (errors.length) return errors;

  const sets = Object.fromEntries(Object.entries(lists).map(([k, v]) => [k, new Set(v)]));
  const pairs = [["upstreamPatches", "upstreamReadOnly"], ["upstreamPatches", "legacyUnpatch"], ["upstreamReadOnly", "legacyUnpatch"],
    ["overlay.upstreamOverwrites", "overlay.upstreamDirAdditions"]];
  for (const [a, b] of pairs) {
    for (const rel of sets[a]) if (sets[b].has(rel)) errors.push(`${MANIFEST_REL}: ${rel} is in both ${a} and ${b}`);
  }

  const carriers = new Map();
  const apply = m.apply ?? {};
  const declared = sets.upstreamPatches;
  const compare = (written, source) => {
    for (const rel of written) if (!declared.has(rel)) errors.push(`${source} writes undeclared upstream path ${rel}`);
    const seen = new Set(written);
    for (const rel of declared) if (!seen.has(rel)) errors.push(`${MANIFEST_REL} declares ${rel}, which ${source} never writes`);
    if (seen.size !== written.length) errors.push(`${source} patches one upstream path twice`);
  };
  if (apply.kind === "git-apply") {
    if (!Array.isArray(apply.patches) || apply.patches.length === 0) return [...errors, `${MANIFEST_REL}: apply.patches is empty`];
    const written = [];
    for (const rel of apply.patches) {
      const file = path.join(repoDir, rel);
      if (badRel(rel) || !rel.startsWith("engine/patches/") || !rel.endsWith(".patch") || !fs.existsSync(file)) {
        errors.push(`${MANIFEST_REL}: apply.patches entry ${rel} is not an existing engine/patches/*.patch`);
        continue;
      }
      const text = fs.readFileSync(file, "utf8");
      const { targets, forbidden } = gitPatchTargets(text);
      for (const b of patchBlobs(text)) if (!b.target || !b.before) forbidden.push(`${b.target ?? "a block"} without a full index line and mode (git diff --full-index)`);
      for (const f of forbidden) errors.push(`${rel}: ${f} is not allowed in a patch (new files belong in the overlay)`);
      carriers.set(rel, new Set(targets));
      written.push(...targets);
    }
    compare(written, "engine/patches");
    const stray = walk(path.join(repoDir, "engine/patches")).filter(
      (f) => f !== "manifest.json" && !apply.patches.includes(`engine/patches/${f}`));
    for (const f of stray) errors.push(`engine/patches/${f} is not listed in apply.patches`);
  } else {
    errors.push(`${MANIFEST_REL}: unknown apply.kind ${JSON.stringify(apply.kind)}`);
  }

  const probe = path.join(repoDir, "engine/scripts/verify-child-probe-binding.mjs");
  if (fs.existsSync(probe)) {
    const { childProbeSources } = await import(pathToFileURL(probe).href);
    for (const rel of childProbeSources ?? []) {
      if (!sets.upstreamReadOnly.has(rel)) errors.push(`${MANIFEST_REL}: upstreamReadOnly is missing ${rel} (verify-child-probe-binding.mjs reads it)`);
    }
  }

  const files = overlayFiles(repoDir, m);
  const listed = new Set([...sets["overlay.upstreamOverwrites"], ...sets["overlay.upstreamDirAdditions"]]);
  const fileSet = new Set(files);
  carriers.set(m.overlay.root, fileSet);
  errors.push(...contractErrors(m.contracts, carriers));
  for (const rel of files) {
    if (!fs.lstatSync(path.join(repoDir, m.overlay.root, rel)).isFile()) errors.push(`${m.overlay.root}/${rel} is not a regular file`);
    if (!owned.some((d) => rel.startsWith(d)) && !listed.has(rel))
      errors.push(`${m.overlay.root}/${rel} writes an upstream path missing from overlay.upstreamOverwrites/upstreamDirAdditions`);
    for (const name of ["upstreamPatches", "upstreamReadOnly", "legacyUnpatch"]) {
      if (sets[name].has(rel)) errors.push(`${m.overlay.root}/${rel} overwrites a path in ${name}`);
    }
  }
  for (const rel of listed) {
    if (owned.some((d) => rel.startsWith(d))) errors.push(`${MANIFEST_REL}: ${rel} is already under a zanOwnedDir`);
    if (!fileSet.has(rel)) errors.push(`${MANIFEST_REL}: overlay declares ${rel}, which ${m.overlay.root} does not ship`);
  }
  for (const name of m.retiredZanOverlayFiles) {
    if (fileSet.has(`chrome/browser/ui/zan/${name}`))
      errors.push(`${m.overlay.root}/chrome/browser/ui/zan/${name} reuses a retired overlay file name`);
  }
  return errors;
}

function git(repoDir, args, opts = {}) {
  return runGit(["-C", repoDir, ...args], { encoding: "utf8", maxBuffer: 1 << 28, ...opts });
}

export function manifestAt(repoDir, ref) {
  return JSON.parse(git(repoDir, ["show", `${ref}:${MANIFEST_REL}`]));
}

export function surfaceTrend(repoDir, baseRef) {
  const head = readManifest(repoDir).upstreamPatches;
  const base = manifestAt(repoDir, baseRef).upstreamPatches;
  const added = head.filter((f) => !base.includes(f));
  const removed = base.filter((f) => !head.includes(f));
  let plus = 0;
  let minus = 0;
  for (const line of git(repoDir, ["diff", "--numstat", baseRef, "--", ":(glob)engine/patches/**/*.patch"]).split("\n")) {
    const [a, d] = line.split("\t");
    if (/^\d+$/.test(a)) plus += Number(a);
    if (/^\d+$/.test(d)) minus += Number(d);
  }
  return { base: base.length, head: head.length, added, removed, plus, minus };
}

// The full pin: a version alone does not name the bytes.
export function chromiumPin(repoDir) {
  const { chromiumVersion: version, chromiumCommit: commit } = readJson(path.join(repoDir, "engine-manifest.json"));
  if (typeof version !== "string" || !/^[0-9a-f]{40}$/.test(commit ?? "")) throw new Error("engine-manifest.json needs chromiumVersion and a 40-char chromiumCommit");
  return { version, commit };
}

const GITILES = "https://chromium.googlesource.com/chromium/src/+";
const GITHUB_RAW = "https://raw.githubusercontent.com/chromium/chromium";
const GITHUB_API = "https://api.github.com";

function sleepMs(ms) {
  if (ms > 0) Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, ms);
}

function uniquePartPath(cached) {
  return `${cached}.part-${process.pid}-${crypto.randomBytes(6).toString("hex")}`;
}

// Pinned Chromium sources: a local snapshot (tests, offline trees) or gitiles at the pinned commit
// with fallback to the official GitHub chromium/chromium mirror at the same 40-char commit SHA.
export function upstreamSource(pin, upstreamDir) {
  if (upstreamDir) {
    return { dir: upstreamDir, fetch() {}, has: (rel) => fs.existsSync(path.join(upstreamDir, rel)) };
  }
  // ZAN_UPSTREAM_CACHE: a <commit>/<path> cache shared across cold-check runs
  const dir = process.env.ZAN_UPSTREAM_CACHE ? path.join(process.env.ZAN_UPSTREAM_CACHE, pin.commit) : path.join(os.tmpdir(), `zan-upstream-${pin.commit}`);
  const gitiles = (process.env.ZAN_GITILES_BASE || GITILES).replace(/\/+$/, "");
  const githubRaw = (process.env.ZAN_GITHUB_RAW_BASE || GITHUB_RAW).replace(/\/+$/, "");
  const githubApi = (process.env.ZAN_GITHUB_API_BASE || GITHUB_API).replace(/\/+$/, "");
  const backoff = process.env.ZAN_UPSTREAM_BACKOFF_MS !== undefined ? Number(process.env.ZAN_UPSTREAM_BACKOFF_MS) : 1000;
  fs.mkdirSync(dir, { recursive: true });
  return {
    dir,
    fetch(rels, expectedBlobs) {
      const checkBlob = (rel, bytes) => {
        const want = expectedBlobs?.get(rel);
        if (!want) return;
        const got = gitBlobId(bytes);
        if (got !== want) throw new Error(`upstream blob SHA-1 mismatch for ${rel}: got ${got}, expected ${want}`);
      };
      for (const rel of rels) {
        const cached = path.join(dir, rel);
        if (fs.existsSync(cached) && fs.statSync(cached).size > 0) {
          const want = expectedBlobs?.get(rel);
          if (!want || gitBlobId(fs.readFileSync(cached)) === want) continue;
          // Self-heal a corrupted/dirty cached entry before re-fetching.
          fs.rmSync(cached, { force: true });
        }
        fs.mkdirSync(path.dirname(cached), { recursive: true });
        // a dropped connection can still end in exit 0 with an empty or cut body: only a whole verified body is kept
        let bytes = null;
        let lastErr = null;
        for (let attempt = 0; attempt < 2; attempt++) {
          const part = uniquePartPath(cached);
          try {
            const code = execFileSync("curl", ["-sSL", "--max-time", "30", "-o", part, "-w", "%{http_code}", `${gitiles}/${pin.commit}/${rel}?format=TEXT`], { encoding: "utf8" }).trim();
            if (code === "404") {
              const err = new Error(`gitiles returned 404 for ${rel} at ${pin.commit}`);
              err.authoritative404 = true;
              throw err;
            }
            if (code !== "200") throw new Error(`gitiles answered ${code} for ${rel} at ${pin.commit}`);
            const body = fs.readFileSync(part, "utf8").replace(/\s+/g, "");
            if (!body || body.length % 4 !== 0 || !/^[A-Za-z0-9+/]+={0,2}$/.test(body)) {
              throw new Error(`gitiles sent ${body.length ? "a malformed" : "an empty"} body for ${rel}`);
            }
            const decoded = Buffer.from(body, "base64");
            checkBlob(rel, decoded);
            bytes = decoded;
            break;
          } catch (err) {
            if (err?.authoritative404) throw err;
            lastErr = err;
            if (attempt < 1) sleepMs(backoff * 2 ** attempt);
          } finally {
            fs.rmSync(part, { force: true });
          }
        }
        if (!bytes) {
          for (let attempt = 0; attempt < 3; attempt++) {
            const part = uniquePartPath(cached);
            try {
              const code = execFileSync("curl", ["-sSL", "--max-time", "30", "-o", part, "-w", "%{http_code}", `${githubRaw}/${pin.commit}/${rel}`], { encoding: "utf8" }).trim();
              if (code !== "200") throw new Error(`github mirror answered ${code} for ${rel} at ${pin.commit}`);
              const raw = fs.readFileSync(part);
              if (raw.length === 0) throw new Error(`github mirror sent an empty body for ${rel}`);
              checkBlob(rel, raw);
              bytes = raw;
              break;
            } catch (err) {
              lastErr = err;
              if (attempt < 2) sleepMs(backoff * 2 ** attempt);
            } finally {
              fs.rmSync(part, { force: true });
            }
          }
        }
        if (!bytes) throw lastErr;
        const part = uniquePartPath(cached);
        try {
          fs.writeFileSync(part, bytes);
          fs.renameSync(part, cached);
        } finally {
          fs.rmSync(part, { force: true });
        }
      }
    },
    has(rel) {
      const cleanRel = rel.replace(/^\/+|\/+$/g, "");
      const cached = path.join(dir, cleanRel);
      if (fs.existsSync(cached)) {
        const st = fs.statSync(cached);
        if (st.isFile() && st.size > 0) return true;
      }
      let gitilesCode = "err";
      try {
        gitilesCode = execFileSync("curl", ["-sS", "--max-time", "20", "-o", "/dev/null", "-w", "%{http_code}", `${gitiles}/${pin.commit}/${cleanRel}?format=TEXT`], { encoding: "utf8" }).trim();
        if (gitilesCode === "200") return true;
        if (gitilesCode === "404") return false;
      } catch {}
      // GitHub raw returns 404 for directories; Contents API returns 200 for both files and directories.
      const headers = ["-H", "Accept: application/vnd.github+json", "-H", "User-Agent: zan-ci"];
      const token = process.env.GITHUB_TOKEN || process.env.GH_TOKEN;
      if (token) headers.push("-H", `Authorization: Bearer ${token}`);
      let apiCode = "err";
      for (let attempt = 0; attempt < 3; attempt++) {
        try {
          apiCode = execFileSync("curl", ["-sS", "--max-time", "20", ...headers, "-o", "/dev/null", "-w", "%{http_code}", `${githubApi}/repos/chromium/chromium/contents/${cleanRel}?ref=${pin.commit}`], { encoding: "utf8" }).trim();
          if (apiCode === "200") return true;
          if (apiCode === "404") return false;
        } catch {
          apiCode = "err";
        }
        if (attempt < 2) sleepMs(backoff * 2 ** attempt);
      }
      throw new Error(`upstream check failed for ${cleanRel} at ${pin.commit} (gitiles=${gitilesCode}, github_api=${apiCode})`);
    },
  };
}

export function seedTree(work, upstreamDir, rels) {
  for (const rel of rels) {
    fs.mkdirSync(path.dirname(path.join(work, rel)), { recursive: true });
    fs.copyFileSync(path.join(upstreamDir, rel), path.join(work, rel));
  }
}

// Type, permission bits and content digest of one path, without following links.
function describe(full) {
  const st = fs.lstatSync(full);
  const body = st.isSymbolicLink() ? Buffer.from(fs.readlinkSync(full)) : st.isFile() ? fs.readFileSync(full) : Buffer.alloc(0);
  return { type: st.isSymbolicLink() ? "link" : st.isFile() ? "file" : "other", mode: st.mode & 0o777,
    hash: crypto.createHash("sha256").update(body).digest("hex") };
}

function snapshot(dir) {
  const out = new Map();
  const visit = (sub) => {
    for (const e of fs.readdirSync(path.join(dir, sub), { withFileTypes: true })) {
      const rel = sub ? `${sub}/${e.name}` : e.name;
      if (e.isDirectory()) visit(rel);
      else out.set(rel, describe(path.join(dir, rel)));
    }
  };
  visit("");
  return out;
}

// Hooks the pre-3C-2 WebUI shell left in two upstream files of warm trees (manifest legacyUnpatch).
const LEGACY_HOOKS = {
  "chrome/browser/ui/webui/chrome_web_ui_configs.cc": [
    /\n#include "chrome\/browser\/ui\/zan\/zan_shell_ui\.h"/g,
    /\n  map\.AddWebUIConfig\(std::make_unique<zan::ZanShellUIConfig>\(\)\);/g,
  ],
  "chrome/browser/ui/webui/BUILD.gn": [/\n    "\/\/chrome\/browser\/ui\/zan",/g],
};

async function verifyChildProbe(repoDir, tree) {
  const probe = path.join(repoDir, "engine/scripts/verify-child-probe-binding.mjs");
  if (fs.existsSync(probe)) (await import(pathToFileURL(probe).href)).verifyChildProbeBinding(tree);
}

// git's blob id of some bytes, as the full index lines of a patch name them.
export function gitBlobId(bytes) {
  return crypto.createHash("sha1").update(`blob ${bytes.length}\0`).update(bytes).digest("hex");
}

function lstatOrNull(full) {
  try {
    return fs.lstatSync(full);
  } catch (err) {
    if (err.code === "ENOENT") return null;
    throw err;
  }
}

// A path the applier may write or delete reaches its file through real directories inside the tree, and the file
// is a regular file or absent: no symbolic link or other file type anywhere on the way.
function unsafeTreePath(tree, rel) {
  if (badRel(rel)) return `${rel} is not a relative tree path`;
  const parts = rel.split("/");
  for (let i = 0; i < parts.length; i++) {
    const st = lstatOrNull(path.join(tree, ...parts.slice(0, i + 1)));
    if (!st) return null;
    const at = parts.slice(0, i + 1).join("/");
    if (st.isSymbolicLink()) return `${at} is a symbolic link`;
    if (i < parts.length - 1 && !st.isDirectory()) return `${at} is not a directory`;
    if (i === parts.length - 1 && !st.isFile()) return `${at} is not a regular file`;
  }
  return null;
}

// Writes every planned change (bytes, or null to delete) or none. Every new file is first created beside its target
// under a name only this run uses; then each original is renamed to a backup slot and the new file renamed in. Renames
// need no write access to the files themselves, so a read-only original restores the same way. On a failure every
// step taken is undone in reverse, every undo step is tried, and an incomplete rollback is reported as such. Only
// files this run created are ever removed.
function commitWrites(tree, writes) {
  const id = `${process.pid}-${crypto.randomBytes(6).toString("hex")}`;
  const temps = new Set();
  const swapped = [];
  try {
    const staged = [];
    for (const [rel, next] of writes) {
      const full = path.join(tree, rel);
      if (next === null) {
        staged.push({ full, tmp: null });
        continue;
      }
      fs.mkdirSync(path.dirname(full), { recursive: true });
      const tmp = `${full}.zan-apply-${id}`;
      const fd = fs.openSync(tmp, "wx");
      temps.add(tmp);
      try {
        fs.writeFileSync(fd, next);
      } finally {
        fs.closeSync(fd);
      }
      const st = lstatOrNull(full);
      if (st) fs.chmodSync(tmp, st.mode & 0o7777);
      staged.push({ full, tmp });
    }
    for (const { full, tmp } of staged) {
      const step = { full, backup: null, placed: false };
      if (lstatOrNull(full)) {
        const backup = `${full}.zan-backup-${id}`;
        fs.renameSync(full, backup);
        step.backup = backup;
      }
      swapped.push(step);
      if (tmp) {
        fs.renameSync(tmp, full);
        temps.delete(tmp);
        step.placed = true;
      }
    }
  } catch (err) {
    const failed = [];
    for (const step of swapped.reverse()) {
      try {
        if (step.placed) fs.unlinkSync(step.full);
        if (step.backup) fs.renameSync(step.backup, step.full);
      } catch (undo) {
        failed.push(`${path.relative(tree, step.full)}: ${undo.message}`);
      }
    }
    for (const tmp of temps) {
      try {
        fs.unlinkSync(tmp);
      } catch (undo) {
        failed.push(`${path.relative(tree, tmp)}: ${undo.message}`);
      }
    }
    if (failed.length) throw new Error(`writing the tree failed (${err.message}) and the rollback is INCOMPLETE:\n  ${failed.join("\n  ")}`);
    throw new Error(`writing the tree failed and was rolled back: ${err.message}`);
  }
  const left = [];
  for (const { backup } of swapped) {
    if (!backup) continue;
    try {
      fs.unlinkSync(backup);
    } catch (err) {
      left.push(`${path.relative(tree, backup)}: ${err.message}`);
    }
  }
  if (left.length) throw new Error(`the tree is written, but these backups could not be removed:\n  ${left.join("\n  ")}`);
}

// Applies the declared surface to a Chromium checkout, cold or warm, all or nothing. Every target must be the pinned
// pre-image or the patched post-image its patch's full index line names, with the patch's mode; each patch still to
// apply is rendered in a scratch copy and must give exactly its post-images, each applied one must reverse to its
// pre-images; every path written or removed (targets, overlay, retired files, legacy hooks, old applier state) must
// be safe. Only then is the tree written, in one rolled-back-on-failure step.
export async function applyToTree(repoDir, tree, log = console.log) {
  const errors = await checkManifest(repoDir);
  if (errors.length) throw new Error(`declared patch surface violations:\n  ${errors.join("\n  ")}`);
  if (!fs.existsSync(path.join(tree, VERSION_REL))) throw new Error(`${tree} is not a Chromium src checkout (no ${VERSION_REL})`);
  const m = readManifest(repoDir);
  const retired = m.retiredZanOverlayFiles.map((name) => `chrome/browser/ui/zan/${name}`);
  const overlay = overlayFiles(repoDir, m);
  const unsafe = [...new Set([...m.upstreamPatches, ...overlay, ...retired, ...m.legacyUnpatch, PATCH_STATE])]
    .map((rel) => unsafeTreePath(tree, rel)).filter((v, i, all) => v && all.indexOf(v) === i);
  if (unsafe.length) throw new Error(`unsafe tree paths (no files modified):\n  ${unsafe.join("\n  ")}`);
  await verifyChildProbe(repoDir, tree);

  const writes = new Map();
  const notes = [];
  const scratch = fs.mkdtempSync(path.join(os.tmpdir(), "zan-apply-"));
  try {
    const stale = [];
    const wrong = [];
    for (const [n, rel] of m.apply.patches.entries()) {
      const file = path.join(repoDir, rel);
      const blobs = patchBlobs(fs.readFileSync(file, "utf8"));
      const state = blobs.map((b) => {
        const full = path.join(tree, b.target);
        const st = lstatOrNull(full);
        if (!st) return "drift";
        if (((st.mode & 0o111) !== 0) !== (b.mode === "100755")) {
          wrong.push(`${b.target} has mode ${(st.mode & 0o777).toString(8)}, the patch says ${b.mode}`);
          return "drift";
        }
        const id = gitBlobId(fs.readFileSync(full));
        return id === b.after ? "done" : id === b.before ? "todo" : "drift";
      });
      if (state.includes("drift") || new Set(state).size > 1) {
        stale.push({ rel, targets: blobs.filter((b, i) => state[i] !== "todo").map((b) => b.target) });
        continue;
      }
      // render (or, applied, reverse) the patch on a scratch copy of its targets and hold the result to the index
      const done = state[0] === "done";
      const work = path.join(scratch, String(n));
      for (const b of blobs) {
        fs.mkdirSync(path.dirname(path.join(work, b.target)), { recursive: true });
        fs.copyFileSync(path.join(tree, b.target), path.join(work, b.target));
      }
      try {
        runGit(["apply", "--whitespace=nowarn", ...(done ? ["--reverse"] : []), file], { cwd: work, env: gitEnv(work) });
      } catch (err) {
        if (err instanceof GitRunError) throw err;
        wrong.push(`${rel} does not ${done ? "reverse" : "apply"} on its targets: ${String(err.stderr || err.message).trim().split("\n")[0]}`);
        continue;
      }
      for (const b of blobs) {
        const out = fs.readFileSync(path.join(work, b.target));
        const want = done ? b.before : b.after;
        if (gitBlobId(out) !== want) wrong.push(`${rel}: ${b.target} ${done ? "reverses" : "renders"} to ${gitBlobId(out)}, its index line says ${want} (regenerate with git diff --full-index)`);
        else if (!done) writes.set(b.target, out);
      }
      notes.push(done ? `already applied: ${rel}` : `applied: ${rel}`);
    }
    if (stale.length) {
      throw new Error(`patch preflight failed for ${stale.map((x) => x.rel).join(", ")} (no files modified): ` +
        `targets are neither pinned Chromium nor patched; revert them and re-run:\n  git checkout -- ${stale.flatMap((x) => x.targets).join(" ")}` +
        (wrong.length ? `\n  ${wrong.join("\n  ")}` : ""));
    }
    if (wrong.length) throw new Error(`patch preflight failed (no files modified):\n  ${wrong.join("\n  ")}`);
  } finally {
    fs.rmSync(scratch, { recursive: true, force: true });
  }

  const overlayRoot = path.join(repoDir, m.overlay.root);
  const cleanup = [];
  for (const rel of overlay) {
    const next = fs.readFileSync(path.join(overlayRoot, rel));
    const dst = path.join(tree, rel);
    if (fs.existsSync(dst) && fs.readFileSync(dst).equals(next)) continue;
    writes.set(rel, next);
    cleanup.push(`overlay: ${rel}`);
  }
  for (const rel of retired) {
    if (!fs.existsSync(path.join(tree, rel))) continue;
    writes.set(rel, null);
    cleanup.push(`pruned retired overlay: ${rel}`);
  }
  for (const rel of m.legacyUnpatch) {
    const file = path.join(tree, rel);
    if (!LEGACY_HOOKS[rel] || !fs.existsSync(file)) continue;
    const orig = fs.readFileSync(file, "utf8");
    const next = LEGACY_HOOKS[rel].reduce((text, hook) => text.replace(hook, ""), orig);
    if (next === orig) continue;
    writes.set(rel, Buffer.from(next));
    cleanup.push(`unpatched legacy WebUI: ${rel}`);
  }
  if (fs.existsSync(path.join(tree, PATCH_STATE))) {
    writes.set(PATCH_STATE, null);
    cleanup.push(`removed ${PATCH_STATE} (state of the retired node-entry applier)`);
  }
  commitWrites(tree, writes);
  for (const line of [...cleanup, ...notes]) log(line);
}

// Cold-apply a snapshot's carrier and hold everything it did to the manifest: declared patch targets change content
// only, overlay files appear byte-for-byte, nothing else is created, deleted, retyped or rechmodded, and the overlay's
// overwrite/addition/owned-dir claims hold against the pinned commit.
export async function coldApply(snapDir, manifest, work, src, pin) {
  // the real VERSION and the warm-tree cleanup targets are seeded too: the cold run must leave them as Chromium has them
  const inputs = [...new Set([...manifest.upstreamPatches, ...manifest.upstreamReadOnly, ...manifest.legacyUnpatch, VERSION_REL])];
  const expectedBlobs = new Map();
  if (manifest.apply?.kind === "git-apply") {
    for (const rel of manifest.apply.patches ?? []) {
      const file = path.join(snapDir, rel);
      if (!fs.existsSync(file)) continue;
      for (const b of patchBlobs(fs.readFileSync(file, "utf8"))) {
        if (b.target && b.before && !expectedBlobs.has(b.target)) expectedBlobs.set(b.target, b.before);
      }
    }
  }
  src.fetch(inputs, expectedBlobs);
  seedTree(work, src.dir, inputs);
  const before = snapshot(work);
  try {
    await applyToTree(snapDir, work, () => {});
  } catch (err) {
    return [`the carrier failed on the cold tree: ${err.message}`];
  }
  const after = snapshot(work);
  const patched = new Set(manifest.upstreamPatches);
  const overlayRoot = path.join(snapDir, manifest.overlay.root);
  const overlay = new Map(overlayFiles(snapDir, manifest).map((rel) => [rel, describe(path.join(overlayRoot, rel))]));
  const errors = [];
  for (const rel of patched) {
    if (after.has(rel) && fs.readFileSync(path.join(work, rel)).includes(0) && !fs.readFileSync(path.join(src.dir, rel)).includes(0))
      errors.push(`${rel} now holds NUL bytes`);
  }
  for (const [rel, was] of before) {
    const now = after.get(rel);
    if (!now) errors.push(`${rel} was deleted`);
    else if (now.type !== was.type || now.mode !== was.mode) errors.push(`${rel} changed ${now.type !== was.type ? "type" : "mode"}`);
    else if (now.hash !== was.hash && !patched.has(rel)) errors.push(`${rel} changed but is not a declared patch target`);
    else if (now.hash === was.hash && patched.has(rel)) errors.push(`${rel} is declared but the carrier left it unchanged`);
  }
  for (const [rel, now] of after) {
    if (before.has(rel)) continue;
    const ship = overlay.get(rel);
    if (!ship) errors.push(`${rel} was created but is not an overlay file`);
    else if (ship.hash !== now.hash || now.type !== "file" || ship.type !== "file") errors.push(`${rel} differs from ${manifest.overlay.root}/${rel} after the apply`);
  }
  for (const rel of overlay.keys()) if (!after.has(rel)) errors.push(`${manifest.overlay.root}/${rel} is missing from the applied tree`);
  for (const dir of manifest.overlay.zanOwnedDirs) if (src.has(dir.replace(/\/$/, ""))) errors.push(`zanOwnedDir ${dir} exists in Chromium ${pin.commit}`);
  for (const rel of manifest.overlay.upstreamOverwrites) if (!src.has(rel)) errors.push(`upstreamOverwrites ${rel} does not exist in Chromium ${pin.commit}`);
  for (const rel of manifest.overlay.upstreamDirAdditions) if (src.has(rel)) errors.push(`upstreamDirAdditions ${rel} already exists in Chromium ${pin.commit}`);
  return errors;
}

function compareTrees(a, b) {
  const [x, y] = [snapshot(a), snapshot(b)];
  const out = { created: [], deleted: [], changed: [], modeChanged: [] };
  for (const [rel, was] of x) {
    const now = y.get(rel);
    if (!now) out.deleted.push(rel);
    else if (now.type !== was.type || now.mode !== was.mode) out.modeChanged.push(rel);
    else if (now.hash !== was.hash) out.changed.push(rel);
  }
  for (const rel of y.keys()) if (!x.has(rel)) out.created.push(rel);
  return out;
}

// Renders base and head on the same pinned Chromium files and measures what actually ships.
export async function renderDelta(repoDir, baseRef, headRef, upstreamDir) {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-render-delta-"));
  try {
    const snap = (ref, name) => {
      if (!ref) return repoDir;
      const dir = path.join(tmp, name);
      fs.mkdirSync(dir);
      git(repoDir, ["archive", "-o", `${dir}.tar`, ref]);
      execFileSync("tar", ["-xf", `${name}.tar`, "-C", name], { cwd: tmp, stdio: ["ignore", "pipe", "pipe"], timeout: 120_000, killSignal: "SIGKILL" });
      return dir;
    };
    const sides = [];
    for (const [name, dir] of [["base", snap(baseRef, "base-src")], ["head", snap(headRef, "head-src")]]) {
      const errors = await checkManifest(dir);
      if (errors.length) throw new Error(`${name} manifest: ${errors.join("; ")}`);
      sides.push({ name, dir, manifest: readManifest(dir), pin: chromiumPin(dir) });
    }
    const [base, head] = sides;
    if (base.pin.commit !== head.pin.commit || base.pin.version !== head.pin.version)
      throw new Error(`Chromium pin changed (${base.pin.version}@${base.pin.commit} -> ${head.pin.version}@${head.pin.commit})`);
    const src = upstreamSource(base.pin, upstreamDir);
    for (const side of sides) {
      side.work = path.join(tmp, `${side.name}-tree`);
      const errors = await coldApply(side.dir, side.manifest, side.work, src, side.pin);
      if (errors.length) throw new Error(`${side.name} cold apply: ${errors.join("; ")}`);
    }
    let out = "";
    try {
      out = git(tmp, ["diff", "--no-index", "--numstat", "-z", "base-tree", "head-tree"]);
    } catch (err) {
      if (err.status !== 1) throw err;
      out = err.stdout;
    }
    let added = 0;
    let removed = 0;
    let binary = 0;
    for (const entry of out.split("\0")) {
      const [a, d] = entry.split("\t");
      if (a === "-") binary++;
      else if (/^\d+$/.test(a)) {
        added += Number(a);
        removed += Number(d);
      }
    }
    const tree = compareTrees(base.work, head.work);
    const targets = base.manifest.upstreamPatches;
    const headTargets = new Set(head.manifest.upstreamPatches);
    const sameTargets = targets.length === headTargets.size && targets.every((t) => headTargets.has(t));
    const touched = new Set([...tree.changed, ...tree.modeChanged, ...tree.deleted]);
    return {
      pin: base.pin, base: baseRef, head: headRef || "worktree", kinds: [base.manifest.apply.kind, head.manifest.apply.kind],
      sameTargets, identicalTargets: `${targets.filter((t) => !touched.has(t)).length}/${targets.length}`,
      added, removed, binary, ...tree,
    };
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
}

export function identical(r) {
  return r.sameTargets && r.binary === 0 && r.added === 0 && r.removed === 0 &&
    [r.created, r.deleted, r.changed, r.modeChanged].every((l) => l.length === 0);
}

// One numstat of base..worktree; every path falls in exactly one class, declared patch files first.
export function classifyDiff(repoDir, baseRef, patchFiles) {
  const patches = new Set(patchFiles);
  const out = git(repoDir, ["diff", "--numstat", "-z", "--no-renames", baseRef, "--", "."]);
  const sums = { patch: 0, excluded: 0, prod: 0, verifier: 0 };
  for (const entry of out.split("\0")) {
    const [a, , rel] = entry.split("\t");
    if (!rel || !/^\d+$/.test(a)) continue;
    const added = Number(a);
    if (/^engine\/scripts\/(e2e|probe)-.*\.mjs$/.test(rel) && !rel.includes("test")) sums.verifier += added;
    if (patches.has(rel)) sums.patch += added;
    else if (/test|smoke|probe|e2e/.test(rel) || rel.endsWith(".lock") || rel === "package-lock.json") sums.excluded += added;
    else sums.prod += added;
  }
  return sums;
}

// The diff cap and carrier equivalence. Returns the lines to print and whether the gate fails.
export async function budget(repoDir, baseRef, { mergeGroup = false, upstreamDir } = {}) {
  const head = readManifest(repoDir);
  const base = manifestAt(repoDir, baseRef);
  const patchFiles = head.apply.kind === "git-apply" ? head.apply.patches : [];
  const sums = classifyDiff(repoDir, baseRef, patchFiles);
  const lines = [`PR_BUDGET_STATS: non_test_added=${sums.prod + sums.patch} (target <= ${DIFF_CAP}) verifier_added=${sums.verifier}` +
    (sums.patch ? ` (${sums.patch} of them in declared .patch files)` : "")];
  const errors = [];
  let effective = sums.prod + sums.patch;
  if (base.apply.kind !== head.apply.kind) {
    let r;
    try {
      r = await renderDelta(repoDir, baseRef, undefined, upstreamDir);
    } catch (err) {
      errors.push(`carrier switch ${base.apply.kind} -> ${head.apply.kind} could not be rendered: ${err.message}`);
    }
    if (r) {
      lines.push(`PATCH_RENDER_DELTA: ${JSON.stringify(r)}`);
      if (!identical(r)) errors.push(`carrier switch ${base.apply.kind} -> ${head.apply.kind} must render byte-identical on the same pin and targets`);
      else effective = sums.prod;
    }
  } else if (sums.patch > 0 && effective > DIFF_CAP) {
    try {
      const r = await renderDelta(repoDir, baseRef, undefined, upstreamDir);
      lines.push(`PATCH_RENDER_DELTA: ${JSON.stringify(r)}`);
      if (r.binary === 0) effective = sums.prod + r.added;
      else lines.push("PATCH_RENDER_DELTA: binary artifact changes; .patch lines count in full");
    } catch (err) {
      lines.push(`PATCH_RENDER_DELTA: unavailable (${err.message}); .patch lines count in full`);
    }
  }
  if (effective !== sums.prod + sums.patch) lines.push(`PR_BUDGET_STATS: non_test_added=${effective} with declared .patch lines counted as their rendered diff`);
  if (effective > DIFF_CAP) {
    if (mergeGroup) lines.push(`NOTE: merge group diff (+${effective} lines) spans more than the ${DIFF_CAP}-line per-PR cap; each PR is held to it on its own.`);
    else errors.push(`non-test diff (+${effective} lines) exceeds AGENTS.md §4 ${DIFF_CAP}-line single-domain hard limit.`);
  }
  return { lines, errors, effective, sums };
}

function flag(args, name) {
  const i = args.indexOf(name);
  return i >= 0 ? args[i + 1] : undefined;
}

if (process.argv[1] && fs.realpathSync(process.argv[1]) === fs.realpathSync(fileURLToPath(import.meta.url))) {
  const [cmd, ...args] = process.argv.slice(2);
  const repoDir = path.resolve(flag(args, "--repo") || path.join(path.dirname(fileURLToPath(import.meta.url)), "../.."));
  const base = flag(args, "--base");
  const upstreamDir = flag(args, "--upstream-dir");
  const fail = (title, errors) => {
    console.error(`ERROR: ${title}:\n  ${errors.join("\n  ")}`);
    process.exit(1);
  };
  if (cmd === "apply" && flag(args, "--src")) {
    try {
      await applyToTree(repoDir, path.resolve(flag(args, "--src")));
    } catch (err) {
      fail("apply", [err.message]);
    }
    console.log("All Zan patches and overlay files applied.");
  } else if (cmd === "check") {
    const errors = await checkManifest(repoDir);
    if (errors.length) fail("declared patch surface violations", errors);
    const m = readManifest(repoDir);
    console.log(`PATCH_MANIFEST_OK: ${m.upstreamPatches.length} patched, ${m.upstreamReadOnly.length} read-only, ${m.apply.kind}`);
    if (base) {
      const t = surfaceTrend(repoDir, base);
      const list = (xs) => (xs.length ? ` [${xs.join(", ")}]` : "");
      console.log(`PATCH_SURFACE_TREND: files ${t.base} -> ${t.head} (+${t.added.length}${list(t.added)} -${t.removed.length}${list(t.removed)}), patch source +${t.plus} -${t.minus}`);
    }
  } else if (cmd === "cold-check") {
    const errors = await checkManifest(repoDir);
    if (errors.length) fail("declared patch surface violations", errors);
    const m = readManifest(repoDir);
    const pin = chromiumPin(repoDir);
    const work = fs.mkdtempSync(path.join(os.tmpdir(), "zan-cold-check-"));
    try {
      const cold = await coldApply(repoDir, m, work, upstreamSource(pin, upstreamDir), pin);
      if (cold.length) fail(`cold apply on Chromium ${pin.commit} wrote outside the manifest`, cold);
    } finally {
      fs.rmSync(work, { recursive: true, force: true });
    }
    console.log(`PATCH_COLD_WRITES_OK: ${m.upstreamPatches.length} patched, ${overlayFiles(repoDir, m).length} overlay files, ` +
      `${m.upstreamReadOnly.length} read-only unchanged on Chromium ${pin.version}@${pin.commit.slice(0, 12)}`);
  } else if (cmd === "render-delta" && base) {
    console.log(JSON.stringify(await renderDelta(repoDir, base, flag(args, "--head"), upstreamDir)));
  } else if (cmd === "budget" && base) {
    const r = await budget(repoDir, base, { mergeGroup: args.includes("--merge-group"), upstreamDir });
    for (const line of r.lines) console.log(line);
    if (r.errors.length) fail("PR budget", r.errors);
  } else {
    console.error("usage: patch-manifest.mjs apply --src DIR|check|cold-check|render-delta|budget [--repo DIR] [--base REF] [--head REF] [--upstream-dir DIR] [--merge-group]");
    process.exit(2);
  }
}
