#!/usr/bin/env node
// One-command incremental macOS Chromium engine host builder, packager, optional .zdelta
// generator, artifact verifier, and engine-manifest.json `darwin-arm64` snippet emitter.
// Zero hardcoded user paths or hostnames: works on sf-00 or any AFK macOS workstation.
import { execFileSync } from "node:child_process";
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { buildPionTool } from "../../scripts/release/win-pion-build.mjs";
import { GN_PROFILES, recordFor } from "./engine-build-id.mjs";
import { hashFile } from "./upload-engine-r2.mjs";
import { compare, inventory, markdown } from "./verify-host-artifacts.mjs";

const PLATFORM = "darwin-arm64";
const XCODE_CANDIDATES = [
  "/Applications/Xcode_27.app/Contents/Developer",
  "/Applications/Xcode.app/Contents/Developer",
];

function expandHome(p, homeDir) {
  if (!p) return "";
  if (p === "~") return homeDir;
  if (p.startsWith("~/")) return path.join(homeDir, p.slice(2));
  return p;
}

export function resolveDeveloperDir({ flagValue = "", env = process.env, existsSync = fs.existsSync } = {}) {
  const explicit = (flagValue || env.ZAN_DEVELOPER_DIR || env.DEVELOPER_DIR || "").trim();
  if (explicit) return explicit;
  for (const candidate of XCODE_CANDIDATES) {
    if (existsSync(candidate)) return candidate;
  }
  return "";
}

export function inferPrevEngineVersion(prevTarball) {
  if (!prevTarball) return "";
  const m = path.basename(prevTarball).match(/^zan-engine-(.+)-darwin-arm64\.tar\.gz$/);
  return m ? m[1] : "";
}

function isExecutableFile(p, existsSync = fs.existsSync) {
  if (!p) return false;
  if (existsSync !== fs.existsSync) return Boolean(existsSync(p));
  try {
    fs.accessSync(p, fs.constants.X_OK);
    return true;
  } catch {
    return false;
  }
}

function findExecutableInPath(cmd, { env = process.env, existsSync = fs.existsSync } = {}) {
  if (!cmd) return "";
  if (cmd.includes(path.sep) || cmd.includes("/")) {
    return isExecutableFile(cmd, existsSync) ? cmd : "";
  }
  for (const dir of (env.PATH || "").split(path.delimiter)) {
    if (!dir) continue;
    const full = path.join(dir, cmd);
    if (isExecutableFile(full, existsSync)) return full;
  }
  return "";
}

export function resolveChromiumLock({ env = process.env, homeDir = os.homedir(), existsSync = fs.existsSync } = {}) {
  if (env.ZAN_CHROMIUM_LOCK_HELD === "1") return "";
  const explicit = (env.ZAN_CHROMIUM_LOCK || "").trim();
  if (explicit) {
    const hasPathSep = explicit.includes(path.sep) || explicit.includes("/") || explicit === "~" || explicit.startsWith("~/");
    const resolved = hasPathSep
      ? (isExecutableFile(expandHome(explicit, homeDir), existsSync) ? expandHome(explicit, homeDir) : "")
      : findExecutableInPath(explicit, { env, existsSync });
    if (!resolved) {
      throw new Error(`Configured ZAN_CHROMIUM_LOCK is not an executable file: ${explicit}`);
    }
    return resolved;
  }
  const inPath = findExecutableInPath("zan-chromium-lock", { env, existsSync });
  if (inPath) return inPath;
  const fallback = path.join(homeDir, ".local", "bin", "zan-chromium-lock");
  return isExecutableFile(fallback, existsSync) ? fallback : "";
}

export function buildLockedReenterArgs(
  opts,
  { scriptPath = fileURLToPath(import.meta.url), nodePath = process.execPath } = {},
) {
  const innerArgs = [
    scriptPath,
    "--no-lock",
    "--chromium-src",
    opts.chromiumSrc,
    "--depot-tools",
    opts.depotTools,
    ...(opts.developerDir ? ["--developer-dir", opts.developerDir] : []),
    "--engine-version",
    opts.engineVersion,
    "--out-dir",
    opts.outDir,
    "--jobs",
    String(opts.jobs),
    "--gn-profile",
    opts.gnProfile,
    ...(opts.prevTarball ? ["--prev-tarball", opts.prevTarball] : []),
    ...(opts.prevEngineVersion ? ["--prev-engine-version", opts.prevEngineVersion] : []),
    ...(opts.expectedChromiumCommit ? ["--allow-chromium-commit", opts.expectedChromiumCommit] : []),
    ...(opts.expectCommit ? ["--expect-commit", opts.expectCommit] : []),
    ...(opts.manifestOut ? ["--manifest-out", opts.manifestOut] : []),
    ...(opts.allowArgsChange ? ["--allow-args-change"] : []),
    ...(opts.skipCompile ? ["--skip-compile"] : []),
    ...(opts.uploadSymbols ? ["--upload-symbols"] : []),
  ];
  return ["--label", `build-mac-host:${opts.engineVersion}`, "--", nodePath, ...innerArgs];
}

export function resolveGitCachePath({ env = process.env, homeDir = os.homedir(), existsSync = fs.existsSync } = {}) {
  const explicit = (env.GIT_CACHE_PATH || "").trim();
  if (explicit) return explicit;
  const candidate = path.join(homeDir, "zan-git-cache");
  return existsSync(candidate) ? candidate : "";
}

export function outSubdirForProfile(gnProfile = "default") {
  return gnProfile === "default" ? "out/Release" : `out/Release-${gnProfile}`;
}

export function buildCompileCommand(opts) {
  return {
    bin: "nice",
    args: ["-n", "10", "autoninja", "-j", String(opts.jobs), "-C", outSubdirForProfile(opts.gnProfile), "chrome"],
  };
}

export function parseBuildArgs(
  argv,
  {
    repoDir = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", ".."),
    env = process.env,
    homeDir = os.homedir(),
    cpuCount = os.cpus().length,
    existsSync = fs.existsSync,
  } = {},
) {
  const manifest = JSON.parse(fs.readFileSync(path.join(repoDir, "engine-manifest.json"), "utf8"));
  const chromiumVersion = fs.readFileSync(path.join(repoDir, "engine", "VERSION"), "utf8").trim();
  const defaultJobs = Math.min(12, Math.max(1, cpuCount));

  const flags = {
    chromiumSrc: "",
    depotTools: "",
    developerDir: "",
    engineVersion: "",
    outDir: "",
    jobs: String(defaultJobs),
    prevTarball: "",
    prevEngineVersion: "",
    allowChromiumCommit: "",
    expectCommit: null,
    gnProfile: "default",
    manifestOut: "",
    allowArgsChange: false,
    noLock: false,
    skipCompile: false,
    uploadSymbols: false,
    dryRun: false,
  };

  const valueFlags = new Map([
    ["--chromium-src", "chromiumSrc"],
    ["--depot-tools", "depotTools"],
    ["--developer-dir", "developerDir"],
    ["--engine-version", "engineVersion"],
    ["--out-dir", "outDir"],
    ["--jobs", "jobs"],
    ["--prev-tarball", "prevTarball"],
    ["--prev-engine-version", "prevEngineVersion"],
    ["--allow-chromium-commit", "allowChromiumCommit"],
    ["--expect-commit", "expectCommit"],
    ["--gn-profile", "gnProfile"],
    ["--manifest-out", "manifestOut"],
  ]);

  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a === "--no-lock") {
      flags.noLock = true;
    } else if (a === "--allow-args-change") {
      flags.allowArgsChange = true;
    } else if (a === "--skip-compile") {
      flags.skipCompile = true;
    } else if (a === "--upload-symbols") {
      flags.uploadSymbols = true;
    } else if (a === "--dry-run") {
      flags.dryRun = true;
    } else if (valueFlags.has(a)) {
      if (i + 1 >= argv.length) throw new Error(`${a} requires a value`);
      flags[valueFlags.get(a)] = argv[++i];
    } else {
      const eq = a.indexOf("=");
      if (eq > 0 && valueFlags.has(a.slice(0, eq))) {
        flags[valueFlags.get(a.slice(0, eq))] = a.slice(eq + 1);
      } else {
        throw new Error(`Unknown argument: ${a}`);
      }
    }
  }

  const jobs = Number(flags.jobs);
  if (!Number.isSafeInteger(jobs) || jobs < 1) {
    throw new Error(`Invalid --jobs value: ${flags.jobs}`);
  }
  if (!GN_PROFILES.includes(flags.gnProfile)) {
    throw new Error(`Unsupported --gn-profile "${flags.gnProfile}" (expected ${GN_PROFILES.join(" or ")})`);
  }
  if (flags.allowChromiumCommit && !/^[0-9a-f]{40}$/i.test(flags.allowChromiumCommit)) {
    throw new Error(`Invalid --allow-chromium-commit: ${flags.allowChromiumCommit}`);
  }
  if (flags.expectCommit !== null && !/^[0-9a-f]{40}$/i.test(flags.expectCommit)) {
    throw new Error(`Invalid --expect-commit: ${JSON.stringify(flags.expectCommit)}`);
  }

  const chromiumSrc = path.resolve(
    expandHome(flags.chromiumSrc || env.ZAN_CHROMIUM_SRC || path.join(homeDir, "zan-chromium", "src"), homeDir),
  );
  const depotTools = path.resolve(
    expandHome(flags.depotTools || env.ZAN_DEPOT_TOOLS || path.join(homeDir, "depot_tools"), homeDir),
  );
  const developerDir = resolveDeveloperDir({ flagValue: flags.developerDir, env, existsSync });
  const engineVersion = flags.engineVersion || `${manifest.appVersion}-m${chromiumVersion}`;
  const outDir = path.resolve(expandHome(flags.outDir || path.join(repoDir, "dist", "engine-host"), homeDir));
  const prevTarball = flags.prevTarball ? path.resolve(expandHome(flags.prevTarball, homeDir)) : "";
  const prevEngineVersion = flags.prevEngineVersion || inferPrevEngineVersion(prevTarball);
  const manifestOut = flags.manifestOut ? path.resolve(expandHome(flags.manifestOut, homeDir)) : "";
  const gitCachePath = resolveGitCachePath({ env, homeDir, existsSync });
  const lockCmd = flags.noLock ? "" : resolveChromiumLock({ env, homeDir, existsSync });

  return {
    repoDir,
    chromiumSrc,
    depotTools,
    developerDir,
    engineVersion,
    chromiumVersion,
    expectedChromiumCommit: (flags.allowChromiumCommit || manifest.chromiumCommit || "").toLowerCase(),
    expectCommit: flags.expectCommit ? flags.expectCommit.toLowerCase() : "",
    outDir,
    jobs,
    prevTarball,
    prevEngineVersion,
    gnProfile: flags.gnProfile,
    manifestOut,
    gitCachePath,
    lockCmd,
    allowArgsChange: flags.allowArgsChange,
    noLock: flags.noLock,
    skipCompile: flags.skipCompile,
    uploadSymbols: flags.uploadSymbols,
    dryRun: flags.dryRun,
  };
}

export function validateSentrySymbolEnv(env = process.env) {
  const missing = ["SENTRY_AUTH_TOKEN", "SENTRY_ORG", "SENTRY_PROJECT"].filter((k) => !(env[k] || "").trim());
  if (missing.length > 0) {
    throw new Error(`--upload-symbols requires ${missing.join(", ")} in the environment`);
  }
  return {
    authToken: env.SENTRY_AUTH_TOKEN.trim(),
    org: env.SENTRY_ORG.trim(),
    project: env.SENTRY_PROJECT.trim(),
  };
}

function walkRegularFiles(dir, prefix, out) {
  if (!fs.existsSync(dir)) return;
  for (const ent of fs.readdirSync(dir, { withFileTypes: true })) {
    const rel = prefix ? `${prefix}/${ent.name}` : ent.name;
    const full = path.join(dir, ent.name);
    if (ent.isDirectory()) walkRegularFiles(full, rel, out);
    else if (ent.isFile()) out.add(rel);
  }
}

export function snapshotTreeFiles(chromiumSrc, relPaths) {
  const snap = new Map();
  for (const rel of relPaths) {
    const full = path.join(chromiumSrc, rel);
    if (!fs.existsSync(full)) continue;
    const st = fs.statSync(full, { bigint: true });
    if (!st.isFile()) continue;
    snap.set(rel, {
      bytes: fs.readFileSync(full),
      atimeNs: st.atimeNs,
      mtimeNs: st.mtimeNs,
    });
  }
  return snap;
}

export function restoreUnchangedMtimes(chromiumSrc, snapshot) {
  let restored = 0;
  for (const [rel, saved] of snapshot) {
    const full = path.join(chromiumSrc, rel);
    if (!fs.existsSync(full)) continue;
    const cur = fs.readFileSync(full);
    if (Buffer.compare(cur, saved.bytes) === 0) {
      fs.utimesSync(full, Number(saved.atimeNs) / 1e9, Number(saved.mtimeNs) / 1e9);
      restored++;
    }
  }
  return { checked: snapshot.size, restored };
}

export function shouldKeepDelta(deltaEntry, fullSize, log = console.log) {
  if (!deltaEntry || !Number.isSafeInteger(deltaEntry.size) || deltaEntry.size <= 0) {
    log("Skipping .zdelta: invalid delta size");
    return false;
  }
  if (deltaEntry.size >= fullSize) {
    log(
      `Skipping .zdelta (${deltaEntry.size} bytes >= full tarball ${fullSize} bytes): not writing to deltas[]`,
    );
    return false;
  }
  return true;
}

export function buildManifestSnippet({ engineVersion, tarballPath, sha256, size, treeSha256, buildRecord, deltas = [] }) {
  return {
    platform: PLATFORM,
    url: `${engineVersion}/${path.basename(tarballPath)}`,
    sha256,
    size,
    treeSha256,
    symbolsUrl: "",
    ...(buildRecord ? { build: buildRecord } : {}),
    deltas,
  };
}

export function readPatchSurface(repoDir) {
  const pmPath = path.join(repoDir, "engine", "patches", "manifest.json");
  const pm = JSON.parse(fs.readFileSync(pmPath, "utf8"));
  const zanOwnedDirs = (pm.overlay?.zanOwnedDirs ?? []).map((d) => d.replace(/\/+$/, "")).filter(Boolean);
  const upstreamDirAdditions = (pm.overlay?.upstreamDirAdditions ?? []).filter(Boolean);
  const allowedModified = new Set([
    ...(pm.upstreamPatches ?? []).map((p) => (typeof p === "string" ? p : p.target)).filter(Boolean),
    ...(pm.overlay?.upstreamOverwrites ?? []).filter(Boolean),
  ]);
  return { zanOwnedDirs, upstreamDirAdditions, allowedModified };
}

export function assertCleanZanEngineTree(repoDir, run = execFileSync, env = undefined) {
  const dirty = run("git", ["-C", repoDir, "status", "--porcelain", "--", "engine", "engine-manifest.json"], {
    encoding: "utf8",
    ...(env ? { env } : {}),
  }).trim();
  if (dirty) {
    throw new Error(
      `Refusing to build receipt from dirty Zan tree (uncommitted changes in engine/ or engine-manifest.json):\n${dirty}`,
    );
  }
}

export function assertExpectedZanCommit(repoDir, expectCommit, run = execFileSync, env = undefined, phase = "build") {
  if (!expectCommit) return;
  const expected = String(expectCommit).trim().toLowerCase();
  if (!/^[0-9a-f]{40}$/.test(expected)) {
    throw new Error(`Invalid --expect-commit: ${expectCommit}`);
  }
  const actual = String(
    run("git", ["-C", repoDir, "rev-parse", "HEAD"], {
      encoding: "utf8",
      ...(env ? { env } : {}),
    }),
  )
    .trim()
    .toLowerCase();
  if (actual !== expected) {
    throw new Error(
      `Zan repository HEAD (${actual || "unknown"}) does not match --expect-commit (${expected}) (${phase}); refusing to continue`,
    );
  }
}

// The warm tree is shared, and the build before this one may have been of a Zan commit that writes Chromium paths this
// one does not declare (a branch that adds a patch, built before or beside the commit it is not in). A build cannot
// tell such a file from someone's work by looking at it, so every build keeps a record, in the tree's own .git, of
// each path it may have written and exactly what it left there: the raw bytes' blob id and the file mode. The next
// build puts back a path it does not declare only when the record lists it and it still holds exactly that; any other
// modification is someone's, and is refused. A tree with no record (one built only by older scripts) gets no benefit
// of the doubt.
const WRITES_RECORD = "zan-mac-host-writes.json";
const GIT_IN_PROGRESS = ["MERGE_HEAD", "CHERRY_PICK_HEAD", "REVERT_HEAD", "rebase-merge", "rebase-apply"];

function writesRecordPath(chromiumSrc) {
  const gitDir = path.join(chromiumSrc, ".git");
  return fs.statSync(gitDir, { throwIfNoEntry: false })?.isDirectory() ? path.join(gitDir, WRITES_RECORD) : "";
}

// What is at a path, as the record holds it: null when nothing is, and a state no record matches for anything but a
// regular file. The bytes are read raw, so a rewrite git would normalise away (line endings) is a different state.
function fileState(full) {
  const st = fs.lstatSync(full, { throwIfNoEntry: false });
  if (!st) return null;
  if (!st.isFile()) return { blob: "", mode: "not-a-file" };
  const bytes = fs.readFileSync(full);
  return {
    blob: crypto.createHash("sha1").update(`blob ${bytes.length}\0`).update(bytes).digest("hex"),
    mode: (st.mode & 0o7777).toString(8),
  };
}

function sameState(now, recorded) {
  return Boolean(now && recorded && /^[0-9a-f]{40}$/.test(now.blob) && now.blob === recorded.blob && now.mode === recorded.mode);
}

export function readWritesRecord(chromiumSrc, log = console.log) {
  const file = writesRecordPath(chromiumSrc);
  if (!file || !fs.existsSync(file)) return null;
  try {
    const rec = JSON.parse(fs.readFileSync(file, "utf8"));
    if (rec?.schemaVersion !== 1 || typeof rec.files !== "object" || rec.files === null || Array.isArray(rec.files)) {
      throw new Error("not a schemaVersion 1 record");
    }
    const outside = Object.keys(rec.files).find(
      (rel) => path.isAbsolute(rel) || rel.includes("\\") || rel.split("/").some((seg, i) => seg === "" || seg === "." || seg === ".." || (i === 0 && seg === ".git")),
    );
    if (outside !== undefined) throw new Error(`it names ${JSON.stringify(outside)}, which is not a file of the tree`);
    return rec;
  } catch (err) {
    log(`Ignoring ${file} (${err.message}): nothing is put back on its word`);
    return null;
  }
}

// Called once the tree is back at the pinned commit and only the applier has written to it since, whether the applier
// finished or not: whatever the commit's surface holds now is this build's doing.
export function writeWritesRecord(chromiumSrc, surface, meta = {}, log = console.log) {
  const file = writesRecordPath(chromiumSrc);
  if (!file) {
    log(`No record of this build's writes is kept: ${path.join(chromiumSrc, ".git")} is not a directory`);
    return null;
  }
  const files = {};
  const note = (rel, tracked) => {
    const state = fileState(path.join(chromiumSrc, rel));
    if (state) files[rel] = { ...state, tracked };
  };
  for (const rel of [...surface.allowedModified].sort()) note(rel, true);
  const added = new Set(surface.upstreamDirAdditions);
  for (const dir of surface.zanOwnedDirs) walkRegularFiles(path.join(chromiumSrc, dir), dir, added);
  for (const rel of [...added].sort()) if (!(rel in files)) note(rel, false);
  const tmp = `${file}.${process.pid}.tmp`;
  fs.writeFileSync(tmp, `${JSON.stringify({ schemaVersion: 1, ...meta, files }, null, 1)}\n`);
  fs.renameSync(tmp, file);
  return file;
}

// Before anything in the tree is written: a staged change would survive `git checkout -- <file>` and be built, and a
// merge or rebase under way means the tree is in someone's hands.
export function assertTreeTakesWrites(chromiumSrc, run = execFileSync, env = undefined) {
  const staged = String(
    run("git", ["-C", chromiumSrc, "diff", "--cached", "--name-only"], { encoding: "utf8", ...(env ? { env } : {}) }) ?? "",
  )
    .split(/\r?\n/)
    .filter(Boolean);
  if (staged.length > 0) {
    throw new Error(
      `Refusing to build: the Chromium index holds staged or unmerged changes (${staged.slice(0, 20).join(", ")}${staged.length > 20 ? ", …" : ""}); nothing was written`,
    );
  }
  const underway = GIT_IN_PROGRESS.filter((name) => fs.existsSync(path.join(chromiumSrc, ".git", name)));
  if (underway.length > 0) {
    throw new Error(`Refusing to build: a merge or rebase is under way in ${chromiumSrc} (.git/${underway.join(", .git/")}); nothing was written`);
  }
}

export function collectPatchPaths(repoDir, chromiumSrc, run = execFileSync, env = undefined, { record = null } = {}) {
  const surface = readPatchSurface(repoDir);
  const modified = run("git", ["-C", chromiumSrc, "diff", "--name-only"], {
    encoding: "utf8",
    ...(env ? { env } : {}),
  })
    .split(/\r?\n/)
    .filter(Boolean);
  const recorded = record?.files ?? {};
  const wrote = (rel, tracked) =>
    Object.hasOwn(recorded, rel) && recorded[rel]?.tracked === tracked && sameState(fileState(path.join(chromiumSrc, rel)), recorded[rel]);
  const undeclared = modified.filter((p) => !surface.allowedModified.has(p));
  const left = undeclared.filter((p) => wrote(p, true));
  const unexpected = undeclared.filter((p) => !left.includes(p));
  if (unexpected.length > 0) {
    throw new Error(
      `Refusing to reset unexpected local Chromium modifications outside engine/patches/manifest.json: ${unexpected.join(", ")}` +
        ` (no earlier build is on record as having left exactly these bytes and modes there; check they are nobody's work, then put them back by hand)`,
    );
  }
  // Untracked files an earlier build added that this commit does not own: removed when untouched since, else left alone.
  const owned = (rel) =>
    surface.upstreamDirAdditions.includes(rel) || surface.zanOwnedDirs.some((dir) => rel === dir || rel.startsWith(`${dir}/`));
  const added = Object.keys(recorded).filter((rel) => recorded[rel]?.tracked === false && !owned(rel));
  const stray = added.filter((rel) => wrote(rel, false));
  const kept = added.filter((rel) => !stray.includes(rel) && fileState(path.join(chromiumSrc, rel)));
  const paths = new Set([...modified, ...surface.allowedModified, ...surface.upstreamDirAdditions]);
  for (const dir of surface.zanOwnedDirs) {
    walkRegularFiles(path.join(chromiumSrc, dir), dir, paths);
  }
  return { paths: [...paths].filter(Boolean), modified, left, stray, kept, surface };
}

function defaultComputeTreeSha256(extractedDir, run) {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-tree-hash-"));
  try {
    const toolBin = path.join(tmp, "zan-release-tool");
    buildPionTool({ out: toolBin, run, stdio: "pipe" });
    return run(toolBin, ["tree-hash", "--platform", PLATFORM, "--dir", extractedDir], { encoding: "utf8" }).trim();
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
}

export function runMacHostBuild(
  opts,
  {
    run = execFileSync,
    log = console.log,
    existsSync = fs.existsSync,
    env = process.env,
    computeTreeSha256 = (dir) => defaultComputeTreeSha256(dir, run),
    buildDelta = null,
    buildRecordFn = (sha256) => recordFor(opts.repoDir, "HEAD", PLATFORM, sha256, "receipt", opts.gnProfile),
    ensurePgoProfileFn = null,
  } = {},
) {
  const outSubdir = outSubdirForProfile(opts.gnProfile);
  const outAbsDir = path.join(opts.chromiumSrc, outSubdir);
  const tarballName = `zan-engine-${opts.engineVersion}-${PLATFORM}.tar.gz`;
  const tarballPath = path.join(opts.outDir, tarballName);
  const compileCmd = buildCompileCommand(opts);
  const gitCachePath =
    opts.gitCachePath !== undefined ? opts.gitCachePath : resolveGitCachePath({ env, existsSync });
  const lockCmd =
    opts.noLock || env.ZAN_CHROMIUM_LOCK_HELD === "1"
      ? ""
      : opts.lockCmd !== undefined
        ? opts.lockCmd
        : resolveChromiumLock({ env, existsSync });
  const plan = {
    platform: PLATFORM,
    repoDir: opts.repoDir,
    chromiumSrc: opts.chromiumSrc,
    depotTools: opts.depotTools,
    developerDir: opts.developerDir,
    engineVersion: opts.engineVersion,
    chromiumVersion: opts.chromiumVersion,
    expectedChromiumCommit: opts.expectedChromiumCommit,
    expectCommit: opts.expectCommit || null,
    gnProfile: opts.gnProfile,
    outSubdir,
    jobs: opts.jobs,
    manifestOut: opts.manifestOut || null,
    gitCachePath: gitCachePath || null,
    lockCmd: lockCmd || null,
    allowArgsChange: Boolean(opts.allowArgsChange),
    skipCompile: opts.skipCompile,
    uploadSymbols: Boolean(opts.uploadSymbols),
    prevTarball: opts.prevTarball || null,
    prevEngineVersion: opts.prevEngineVersion || null,
    outDir: opts.outDir,
    tarballPath,
    steps: [
      ...(opts.skipCompile
        ? [`reuse existing ${outSubdir}/Chromium.app (--skip-compile)`]
        : [
            `verify Chromium HEAD === ${opts.expectedChromiumCommit}`,
            "refuse a staged or mid-merge tree, snapshot mtimes, reset tree (the last build's recorded leavings too), apply patch-manifest.mjs twice, record what was written, restore unchanged mtimes",
            `gen-args.mjs mac --profile ${opts.gnProfile}${opts.allowArgsChange ? " --force" : ""}`,
            ...(opts.gnProfile === "release" ? [`ensure-pgo-profile.mjs --platform ${PLATFORM}`] : []),
            `gn gen ${outSubdir}`,
            `gn check ${outSubdir} //chrome/browser/ui/zan:*`,
            `${compileCmd.bin} ${compileCmd.args.join(" ")}`,
          ]),
      `package-mac.sh -> ${tarballName}`,
      "compute sha256, size, treeSha256 & verify-host-artifacts",
      ...(opts.prevTarball ? [`build-engine-delta.mjs from ${opts.prevEngineVersion} (drop if delta >= full)`] : []),
      ...(opts.uploadSymbols ? [`sentry-cli debug-files upload ${outSubdir}/*.dSYM`] : []),
      opts.skipCompile
        ? "emit engine-manifest.json darwin-arm64 snippet (omitting build receipt under --skip-compile)"
        : "emit engine-manifest.json darwin-arm64 snippet with build receipt",
    ],
  };

  if (opts.dryRun) {
    log(JSON.stringify({ dryRun: true, plan }, null, 2));
    return { dryRun: true, plan };
  }

  const sentry = opts.uploadSymbols ? validateSentrySymbolEnv(env) : null;

  if (lockCmd) {
    const lockArgs = buildLockedReenterArgs(opts);
    log(`Acquiring Chromium build lock via ${lockCmd} ...`);
    run(lockCmd, lockArgs, { stdio: "inherit", env });
    const snippetPath = path.join(opts.outDir, `${PLATFORM}.manifest.json`);
    const snippet = fs.existsSync(snippetPath) ? JSON.parse(fs.readFileSync(snippetPath, "utf8")) : null;
    return {
      dryRun: false,
      locked: true,
      tarballPath,
      snippetPath,
      manifestOut: opts.manifestOut || null,
      snippet,
    };
  }

  const cleanEnv = { ...env };
  delete cleanEnv.SENTRY_AUTH_TOKEN;

  const buildEnv = {
    ...cleanEnv,
    PATH: `${opts.depotTools}:${cleanEnv.PATH || ""}`,
    DEPOT_TOOLS_UPDATE: "0",
    ...(opts.developerDir ? { DEVELOPER_DIR: opts.developerDir } : {}),
    ...(gitCachePath ? { GIT_CACHE_PATH: gitCachePath } : {}),
  };

  assertCleanZanEngineTree(opts.repoDir, run, cleanEnv);
  assertExpectedZanCommit(opts.repoDir, opts.expectCommit, run, cleanEnv, "before build");

  const head = run("git", ["-C", opts.chromiumSrc, "rev-parse", "HEAD"], { encoding: "utf8", env: cleanEnv }).trim().toLowerCase();
  if (head !== opts.expectedChromiumCommit) {
    throw new Error(
      `Chromium HEAD (${head}) does not match expected commit (${opts.expectedChromiumCommit}); pass --allow-chromium-commit <sha> to override`,
    );
  }

  if (!opts.skipCompile) {
    assertTreeTakesWrites(opts.chromiumSrc, run, cleanEnv);
    // The record is acted on only inside the shared build lock (held by this process's caller, or waived by it).
    const record = opts.noLock || env.ZAN_CHROMIUM_LOCK_HELD === "1" ? readWritesRecord(opts.chromiumSrc, log) : null;
    const { paths, modified, left, stray, kept, surface } = collectPatchPaths(opts.repoDir, opts.chromiumSrc, run, cleanEnv, { record });
    if (left.length > 0) log(`Putting back what an earlier build left in the tree, untouched since: ${left.join(", ")}`);
    if (stray.length > 0) log(`Removing files an earlier build added, untouched since: ${stray.join(", ")}`);
    if (kept.length > 0) log(`Leaving files an earlier build added, changed since: ${kept.join(", ")}`);
    const snap = snapshotTreeFiles(opts.chromiumSrc, paths);

    if (modified.length > 0) {
      run("git", ["-C", opts.chromiumSrc, "checkout", "--", ...modified], { stdio: "inherit", env: cleanEnv });
      const still = String(
        run("git", ["-C", opts.chromiumSrc, "diff", "--name-only", "HEAD", "--", ...modified], { encoding: "utf8", env: cleanEnv }) ?? "",
      )
        .split(/\r?\n/)
        .filter(Boolean);
      if (still.length > 0) {
        throw new Error(`Chromium files did not go back to ${head}, not applying patches: ${still.join(", ")}`);
      }
    }
    for (const rel of stray) {
      fs.rmSync(path.join(opts.chromiumSrc, rel));
      // and the directories that held nothing else (rmdir refuses one that still holds something)
      for (let dir = path.dirname(rel); dir !== "."; dir = path.dirname(dir)) {
        try {
          fs.rmdirSync(path.join(opts.chromiumSrc, dir));
        } catch {
          break;
        }
      }
    }
    for (const rel of [...surface.zanOwnedDirs, ...surface.upstreamDirAdditions, ".zan-patch-state.json"]) {
      fs.rmSync(path.join(opts.chromiumSrc, rel), { recursive: true, force: true });
    }

    const patchScript = path.join(opts.repoDir, "engine", "scripts", "patch-manifest.mjs");
    try {
      for (let pass = 1; pass <= 2; pass++) {
        run(process.execPath, [patchScript, "apply", "--src", opts.chromiumSrc, "--repo", opts.repoDir], {
          stdio: "inherit",
          env: cleanEnv,
        });
      }
    } finally {
      writeWritesRecord(opts.chromiumSrc, surface, { chromiumCommit: head, zanCommit: opts.expectCommit || null }, log);
    }
    const { checked, restored } = restoreUnchangedMtimes(opts.chromiumSrc, snap);
    log(`Preserved mtime on ${restored}/${checked} unchanged files`);

    const argsGnPath = path.join(outAbsDir, "args.gn");
    run(
      process.execPath,
      [
        path.join(opts.repoDir, "engine", "scripts", "gen-args.mjs"),
        "mac",
        argsGnPath,
        "--profile",
        opts.gnProfile,
        ...(opts.allowArgsChange ? ["--force"] : []),
      ],
      { stdio: "inherit", env: buildEnv },
    );
    if (opts.gnProfile === "release") {
      if (ensurePgoProfileFn) {
        ensurePgoProfileFn({ chromiumSrc: opts.chromiumSrc, platform: PLATFORM });
      } else {
        run(
          process.execPath,
          [
            path.join(opts.repoDir, "engine", "scripts", "ensure-pgo-profile.mjs"),
            "--src",
            opts.chromiumSrc,
            "--platform",
            PLATFORM,
          ],
          { stdio: "inherit", env: buildEnv },
        );
      }
    }
    run("gn", ["gen", outSubdir], { cwd: opts.chromiumSrc, stdio: "inherit", env: buildEnv });
    run("gn", ["check", outSubdir, "//chrome/browser/ui/zan:*"], {
      cwd: opts.chromiumSrc,
      stdio: "inherit",
      env: buildEnv,
    });
    run(compileCmd.bin, compileCmd.args, {
      cwd: opts.chromiumSrc,
      stdio: "inherit",
      env: buildEnv,
    });
    assertExpectedZanCommit(opts.repoDir, opts.expectCommit, run, cleanEnv, "before packaging");
  }

  const appSrc = path.join(outAbsDir, "Chromium.app");
  if (!fs.existsSync(appSrc)) {
    throw new Error(`Built app not found: ${appSrc}`);
  }

  fs.mkdirSync(opts.outDir, { recursive: true });
  run(
    "bash",
    [path.join(opts.repoDir, "engine", "scripts", "package-mac.sh"), appSrc, opts.outDir, opts.chromiumVersion],
    { stdio: "inherit", env: buildEnv },
  );
  const rawTar = path.join(opts.outDir, `zan-host-${opts.chromiumVersion}-${PLATFORM}.tar.gz`);
  if (fs.existsSync(rawTar) && rawTar !== tarballPath) {
    fs.renameSync(rawTar, tarballPath);
    if (fs.existsSync(`${rawTar}.sha256`)) fs.renameSync(`${rawTar}.sha256`, `${tarballPath}.sha256`);
  }

  const { sha256, size } = hashFile(tarballPath);
  const stage = fs.mkdtempSync(path.join(os.tmpdir(), "zan-mac-host-verify-"));
  let treeSha256 = "";
  const deltas = [];
  try {
    const newDir = path.join(stage, "new");
    fs.mkdirSync(newDir, { recursive: true });
    run("tar", ["-xzf", tarballPath, "-C", newDir], { stdio: "inherit", env: cleanEnv });

    const id = { platform: PLATFORM, profile: opts.gnProfile, role: "host" };
    const candInv = inventory(tarballPath, id);
    const baseInv = opts.prevTarball ? inventory(opts.prevTarball, id) : candInv;
    const argsGnPath = path.join(outAbsDir, "args.gn");
    const gnArgs = fs.existsSync(argsGnPath) ? fs.readFileSync(argsGnPath, "utf8") : undefined;
    const report = compare(candInv, baseInv, { gnArgs });
    process.stderr.write(markdown(report));
    if (!report.passed) {
      throw new Error(`verify-host-artifacts failed: ${report.errors.join("; ")}`);
    }

    treeSha256 = computeTreeSha256(newDir);
    if (!/^[0-9a-f]{64}$/.test(treeSha256)) {
      throw new Error(`Invalid treeSha256: ${treeSha256}`);
    }

    if (opts.prevTarball) {
      if (!opts.prevEngineVersion) {
        throw new Error("--prev-engine-version is required when it cannot be inferred from --prev-tarball");
      }
      const oldDir = path.join(stage, "old");
      fs.mkdirSync(oldDir, { recursive: true });
      run("tar", ["-xzf", opts.prevTarball, "-C", oldDir], { stdio: "inherit", env: cleanEnv });
      const deltaName = `${PLATFORM}-from-${opts.prevEngineVersion}.zdelta`;
      const deltaOut = path.join(opts.outDir, deltaName);
      const deltaUrl = `${opts.engineVersion}/deltas/${deltaName}`;
      const deltaEntry = buildDelta
        ? buildDelta({ oldDir, newDir, deltaOut, deltaUrl })
        : JSON.parse(
            run(
              process.execPath,
              [
                path.join(opts.repoDir, "engine", "scripts", "build-engine-delta.mjs"),
                "--from-dir",
                oldDir,
                "--to-dir",
                newDir,
                "--platform",
                PLATFORM,
                "--from-version",
                opts.prevEngineVersion,
                "--to-version",
                opts.engineVersion,
                "--out",
                deltaOut,
                "--url",
                deltaUrl,
              ],
              { encoding: "utf8", env: buildEnv },
            ),
          );
      if (shouldKeepDelta(deltaEntry, size, log)) {
        deltas.push(deltaEntry);
      } else {
        fs.rmSync(deltaOut, { force: true });
      }
    }
  } finally {
    fs.rmSync(stage, { recursive: true, force: true });
  }

  let symbolsUploaded = false;
  if (sentry) {
    const releaseDir = outAbsDir;
    const dsyms = fs.existsSync(releaseDir)
      ? fs
          .readdirSync(releaseDir)
          .filter((name) => name.endsWith(".dSYM"))
          .sort()
          .map((name) => path.join(releaseDir, name))
      : [];
    if (dsyms.length === 0) {
      log(`WARNING: no *.dSYM bundles found in ${releaseDir} (expected --gn-profile release); skipping symbol upload`);
    } else {
      const redact = (text) => (sentry.authToken ? String(text || "").split(sentry.authToken).join("***") : String(text || ""));
      log(`Uploading ${dsyms.length} macOS dSYM bundle(s) to Sentry (${sentry.org}/${sentry.project})...`);
      try {
        const out = run("sentry-cli", ["debug-files", "upload", ...dsyms], {
          encoding: "utf8",
          stdio: ["ignore", "pipe", "pipe"],
          env: {
            ...buildEnv,
            SENTRY_AUTH_TOKEN: sentry.authToken,
            SENTRY_ORG: sentry.org,
            SENTRY_PROJECT: sentry.project,
          },
        });
        if (out && String(out).trim()) log(redact(String(out).trim()));
        symbolsUploaded = true;
      } catch (err) {
        const rawMsg = `${err instanceof Error ? err.message : String(err)}\n${err?.stdout || ""}\n${err?.stderr || ""}`.trim();
        log(`WARNING: sentry-cli debug-files upload failed (non-fatal): ${redact(rawMsg)}`);
      }
    }
  }

  assertExpectedZanCommit(opts.repoDir, opts.expectCommit, run, cleanEnv, "before receipt");
  let buildRecord;
  if (opts.skipCompile) {
    log("--skip-compile: omitting build receipt (local packaging only)");
  } else {
    buildRecord = buildRecordFn(sha256);
  }
  const snippet = buildManifestSnippet({
    engineVersion: opts.engineVersion,
    tarballPath,
    sha256,
    size,
    treeSha256,
    buildRecord,
    deltas,
  });
  const snippetPath = path.join(opts.outDir, `${PLATFORM}.manifest.json`);
  const snippetJson = `${JSON.stringify(snippet, null, 2)}\n`;
  fs.writeFileSync(snippetPath, snippetJson);
  if (opts.manifestOut) {
    fs.mkdirSync(path.dirname(opts.manifestOut), { recursive: true });
    fs.writeFileSync(opts.manifestOut, snippetJson);
  }
  log(JSON.stringify(snippet, null, 2));
  return { dryRun: false, tarballPath, snippetPath, manifestOut: opts.manifestOut || null, snippet, symbolsUploaded };
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  try {
    const opts = parseBuildArgs(process.argv.slice(2));
    runMacHostBuild(opts);
  } catch (err) {
    console.error(err instanceof Error ? err.message : String(err));
    process.exitCode = 1;
  }
}
