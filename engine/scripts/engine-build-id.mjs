#!/usr/bin/env node
// Engine build identity: which repository sources a prebuilt Chromium host was compiled from.
//
// engine-manifest.json keeps one `build` record per published artifact:
//   schemaVersion   which digest algorithm (DIGESTS below) produced the digests; a published version never changes
//   source          "backfill": reconstructed after the fact from the build run's evidence, or "receipt": written by
//                   the build job itself. Either way the record says which sources the build was given; it is not
//                   a measurement of the binary's contents.
//   artifactSha256  the artifact the record belongs to (the artifact's own sha256)
//   zanCommit       the commit the host was built from (may be a pull request head that main received by rebase)
//   zanTree         that commit's root tree; a rebase-merged commit with the same tree built the same sources
//   chromiumCommit  the upstream Chromium commit, as engine-manifest.json at zanCommit names it
//   overlayDigest   git tree of engine/overlay (files copied into the Chromium checkout)
//   patchDigest     sha256 over the patch carrier and every file it reads outside engine/overlay
//   gnProfile       the args profile the host was generated with
//   gnArgsSha256    sha256 of the args.gn gen-args.mjs writes for the platform and profile (what the warm tree compares)
//   platform        darwin-arm64 or win32-x64
// The fields from zanCommit on are recomputed from git, so a record is checked against the repository, and
// checkRecord binds it to its artifact and to the manifest that names it.
import crypto from "node:crypto";
import { execFileSync } from "node:child_process";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { mergeArgs, profileFiles } from "./gen-args.mjs";

export const PLATFORMS = ["darwin-arm64", "win32-x64"];
const GN_PLATFORM = { "darwin-arm64": "mac", "win32-x64": "win" };
export const SOURCES = ["backfill", "receipt"];
// Profiles a record may name. A profile becomes allowed together with the gen-args.mjs support that builds it.
export const GN_PROFILES = ["default", "release"];

// Digest algorithms, frozen once published: a new input to the applier gets a new version, so records already in
// engine-manifest.json keep verifying.
export const DIGESTS = {
  1: {
    patchInputs: [
      "engine/scripts/apply-patches.mjs",
      "engine/scripts/verify-child-probe-binding.mjs",
      "ui/packages/shell_ui/shell_frame.pion",
      "ui/packages/shell_ui/shell_style.pion",
    ],
  },
  // standard patches: the engine/patches tree (manifest and .patch files), the applier, the child probe check it runs
  2: {
    patchInputs: [
      "engine/patches",
      "engine/scripts/patch-manifest.mjs",
      "engine/scripts/verify-child-probe-binding.mjs",
    ],
  },
};
export const SCHEMA_VERSION = 2;
export const PATCH_INPUTS = DIGESTS[SCHEMA_VERSION].patchInputs;

// Every path whose change can change the compiled host of `platform` built with GN profile `gnProfile`. A change
// here that is not in the host's build record is engine source the published host was not built from.
export function engineInputs(platform, gnProfile = "default") {
  if (!GN_PLATFORM[platform]) throw new Error(`unknown platform ${platform} (expected ${PLATFORMS.join(" or ")})`);
  return [
    "engine/VERSION",
    "engine/gn/common.gn",
    `engine/gn/${GN_PLATFORM[platform]}.gn`,
    ...profileFiles(gnProfile, GN_PLATFORM[platform]).map((f) => `engine/gn/${f}`),
    "engine/overlay",
    "engine/scripts/gen-args.mjs",
    ...PATCH_INPUTS,
  ];
}
// Union over platforms and profiles: what a bundle for any host carries.
export const ENGINE_INPUTS = [...new Set(PLATFORMS.flatMap((p) => GN_PROFILES.flatMap((g) => engineInputs(p, g))))];

export const BUILD_FIELDS = [
  "zanCommit",
  "zanTree",
  "chromiumCommit",
  "overlayDigest",
  "patchDigest",
  "gnProfile",
  "gnArgsSha256",
  "platform",
];
export const RECORD_FIELDS = ["schemaVersion", "source", "artifactSha256", ...BUILD_FIELDS];

function stripSentryToken(sourceEnv = process.env) {
  const clean = { ...sourceEnv };
  if (!clean.PATH && process.env.PATH) clean.PATH = process.env.PATH;
  delete clean.SENTRY_AUTH_TOKEN;
  return clean;
}

function git(repo, args, opts = {}) {
  const env = stripSentryToken(opts.env || process.env);
  return execFileSync("git", ["-C", repo, ...args], {
    encoding: "utf8",
    stdio: ["ignore", "pipe", "pipe"],
    maxBuffer: 64 * 1024 * 1024,
    ...opts,
    env,
  });
}

function tryGit(repo, args, opts = {}) {
  try {
    return git(repo, args, opts).trim();
  } catch {
    return null;
  }
}

export function hasCommit(repo, rev, { env } = {}) {
  return tryGit(repo, ["cat-file", "-e", `${rev}^{commit}`], { env }) !== null;
}

export function ensureCommit(repo, rev, { fetch = false, remote = "origin", env } = {}) {
  if (hasCommit(repo, rev, { env })) return;
  if (fetch) {
    tryGit(repo, ["fetch", "--no-tags", "--depth=1", remote, rev], { env });
    if (hasCommit(repo, rev, { env })) return;
  }
  throw new Error(
    `commit ${rev} is not in ${repo}${fetch ? ` and could not be fetched from ${remote}` : " (pass --fetch to fetch it)"}`,
  );
}

function blobAt(repo, commit, file, opts = {}) {
  return tryGit(repo, ["rev-parse", "--verify", "--quiet", `${commit}:${file}`], opts);
}

export function showAt(repo, commit, file, { env } = {}) {
  return git(repo, ["show", `${commit}:${file}`], { env });
}

export function describeBuild(repo, rev, platform, { gnProfile = "default", schemaVersion = SCHEMA_VERSION, env } = {}) {
  if (!GN_PLATFORM[platform]) throw new Error(`unknown platform ${platform} (expected ${PLATFORMS.join(" or ")})`);
  if (!GN_PROFILES.includes(gnProfile)) throw new Error(`GN profile ${gnProfile} is not one of ${GN_PROFILES.join(", ")}`);
  const algo = DIGESTS[schemaVersion];
  if (!algo) throw new Error(`unknown schemaVersion ${schemaVersion}`);
  const gitOpts = { env };
  const zanCommit = git(repo, ["rev-parse", "--verify", `${rev}^{commit}`], gitOpts).trim();
  const zanTree = git(repo, ["rev-parse", `${zanCommit}^{tree}`], gitOpts).trim();
  const overlayTree = blobAt(repo, zanCommit, "engine/overlay", gitOpts);
  if (!overlayTree) throw new Error(`engine/overlay is missing at ${zanCommit}`);
  const patchHash = crypto.createHash("sha256");
  for (const file of algo.patchInputs) {
    patchHash.update(`${file} ${blobAt(repo, zanCommit, file, gitOpts) ?? "absent"}\n`);
  }
  const profile = profileFiles(gnProfile, GN_PLATFORM[platform]).map((f) => `engine/gn/${f}`);
  if (profile.length && !blobAt(repo, zanCommit, profile[0], gitOpts)) throw new Error(`GN profile ${gnProfile} is missing at ${zanCommit}`);
  const gnArgs = mergeArgs(
    showAt(repo, zanCommit, "engine/gn/common.gn", gitOpts),
    showAt(repo, zanCommit, `engine/gn/${GN_PLATFORM[platform]}.gn`, gitOpts),
    profile.filter((f) => blobAt(repo, zanCommit, f, gitOpts)).map((f) => showAt(repo, zanCommit, f, gitOpts)),
  );
  const manifest = JSON.parse(showAt(repo, zanCommit, "engine-manifest.json", gitOpts));
  if (!/^[0-9a-f]{40}$/.test(manifest.chromiumCommit || "")) {
    throw new Error(`engine-manifest.json at ${zanCommit} has no chromiumCommit`);
  }
  return {
    zanCommit,
    zanTree,
    chromiumCommit: manifest.chromiumCommit,
    overlayDigest: `git-tree:${overlayTree}`,
    patchDigest: `sha256:${patchHash.digest("hex")}`,
    gnProfile,
    gnArgsSha256: crypto.createHash("sha256").update(gnArgs).digest("hex"),
    platform,
  };
}

// A full record for an artifact: the git-derived fields plus what binds them to the artifact.
export function recordFor(repo, rev, platform, artifactSha256, source, gnProfile = "default") {
  return { schemaVersion: SCHEMA_VERSION, source, artifactSha256, ...describeBuild(repo, rev, platform, { gnProfile }) };
}

// Deterministic 16-hex content key derived solely from git inputs that determine the compiled host binary
// (no Chromium checkout required).
export function computeEngineKey(repoDir, ref = "HEAD", platform = "darwin-arm64", gnProfile = "default") {
  const desc = describeBuild(repoDir, ref, platform, { gnProfile, schemaVersion: SCHEMA_VERSION });
  const chromiumVersion = showAt(repoDir, desc.zanCommit, "engine/VERSION").trim();
  const payload = {
    schemaVersion: SCHEMA_VERSION,
    chromiumCommit: desc.chromiumCommit,
    overlayDigest: desc.overlayDigest,
    patchDigest: desc.patchDigest,
    gnArgsSha256: desc.gnArgsSha256,
    platform: desc.platform,
    gnProfile: desc.gnProfile,
  };
  const key = crypto.createHash("sha256").update(JSON.stringify(payload)).digest("hex").slice(0, 16);
  return {
    key,
    schemaVersion: SCHEMA_VERSION,
    zanCommit: desc.zanCommit,
    zanTree: desc.zanTree,
    chromiumVersion,
    chromiumCommit: desc.chromiumCommit,
    overlayDigest: desc.overlayDigest,
    patchDigest: desc.patchDigest,
    gnProfile: desc.gnProfile,
    gnArgsSha256: desc.gnArgsSha256,
    platform: desc.platform,
  };
}

// Every reason the record of `platform`'s artifact in `manifest` cannot be trusted as written: its shape, its binding
// to the artifact, platform and Chromium pin, an allowed profile and digest version, and every git-derived field.
// Returns [] for a sound record. The CLI and the tests both go through here.
export function checkRecord(repo, manifest, platform, { env } = {}) {
  const artifact = manifest.artifacts?.[platform];
  const record = artifact?.build;
  const problems = [];
  const want = (field, ok, detail) => {
    if (!ok) problems.push({ field, detail });
  };
  const bad = checkArtifact(manifest, platform);
  if (bad.length) return bad;
  if (!record || typeof record !== "object") return [{ field: "build", detail: "no build record" }];
  for (const k of RECORD_FIELDS) {
    want(k, k === "schemaVersion" ? Number.isInteger(record[k]) : typeof record[k] === "string" && record[k] !== "", "missing");
  }
  const extra = Object.keys(record).filter((k) => !RECORD_FIELDS.includes(k));
  want("build", extra.length === 0, `unknown fields ${extra.join(", ")}`);
  if (problems.length) return problems;
  want("schemaVersion", Boolean(DIGESTS[record.schemaVersion]), `unknown digest version ${record.schemaVersion}`);
  want("source", SOURCES.includes(record.source), `must be one of ${SOURCES.join(", ")}`);
  want("artifactSha256", record.artifactSha256 === artifact.sha256, `belongs to artifact ${record.artifactSha256}, not ${artifact.sha256}`);
  want("platform", record.platform === platform, `recorded ${record.platform} under ${platform}`);
  want("chromiumCommit", record.chromiumCommit === manifest.chromiumCommit, `recorded ${record.chromiumCommit}, manifest pins ${manifest.chromiumCommit}`);
  want("gnProfile", GN_PROFILES.includes(record.gnProfile), `${record.gnProfile} is not one of ${GN_PROFILES.join(", ")}`);
  if (problems.length) return problems;
  const actual = describeBuild(repo, record.zanCommit, platform, { gnProfile: record.gnProfile, schemaVersion: record.schemaVersion, env });
  for (const k of BUILD_FIELDS) want(k, actual[k] === record[k], `recorded ${record[k]}, git says ${actual[k]}`);
  return problems;
}

export const SHA256_RE = /^[0-9a-f]{64}$/;

// The artifact entry itself: a strict lowercase sha256, so one artifact has exactly one spelling.
export function checkArtifact(manifest, platform) {
  const artifact = manifest?.artifacts?.[platform];
  if (!artifact) return [{ field: "artifact", detail: `no ${platform} artifact` }];
  if (typeof artifact.sha256 !== "string" || !SHA256_RE.test(artifact.sha256)) return [{ field: "sha256", detail: `${JSON.stringify(artifact.sha256)} is not 64 lowercase hex digits` }];
  return [];
}

// What a change from `base` (the manifest before) to `head` may not do to a record: an artifact that stays (same
// sha256, compared case-insensitively so a respelling is the same artifact) keeps its record exactly; it cannot lose
// one, nor gain one except as a backfill. A platform the base published cannot disappear.
export function checkRebinding(base, head, platform) {
  const before = base?.artifacts?.[platform];
  const after = head?.artifacts?.[platform];
  if (before && !after) return [{ field: "artifact", detail: `${platform} artifact removed since the baseline` }];
  const same = (a, b) => typeof a === "string" && typeof b === "string" && a.toLowerCase() === b.toLowerCase();
  if (!before?.sha256 || !after || !same(before.sha256, after.sha256)) return [];
  if (before.build) {
    if (!after.build) return [{ field: "build", detail: `artifact ${after.sha256.slice(0, 12)} lost its build record` }];
    if (JSON.stringify(before.build) !== JSON.stringify(after.build)) {
      return [{ field: "build", detail: `artifact ${after.sha256.slice(0, 12)} already has a build record; a published record never changes` }];
    }
    return [];
  }
  if (after.build && after.build.source !== "backfill") {
    return [{ field: "source", detail: `a record added to already-published artifact ${after.sha256.slice(0, 12)} must say source "backfill"` }];
  }
  return [];
}

// Engine input files of `platform` that differ between the commit a host was built from and `head`.
export function engineDrift(repo, fromCommit, head = "HEAD", platform = "win32-x64", gnProfile = "default", { env } = {}) {
  const out = git(repo, ["diff", "--no-renames", "--name-only", "-z", fromCommit, head, "--", ...engineInputs(platform, gnProfile)], { env });
  return out.split("\0").filter(Boolean).sort();
}

const isMain = process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url);
if (isMain) {
  const args = process.argv.slice(2);
  const flag = (name, fallback) => {
    const i = args.indexOf(name);
    if (i >= 0 && i + 1 < args.length) return args[i + 1];
    const eq = args.find((a) => a.startsWith(`${name}=`));
    return eq ? eq.slice(name.length + 1) : fallback;
  };
  const defaultRepo = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", "..");
  const repo = path.resolve(flag("--repo", defaultRepo));
  const gnProfile = flag("--gn-profile", "default");
  if (args[0] === "key") {
    const platform = flag("--platform", "darwin-arm64");
    const ref = flag("--ref", "HEAD");
    if (!GN_PROFILES.includes(gnProfile) || !PLATFORMS.includes(platform)) {
      console.error(
        "Usage: node engine/scripts/engine-build-id.mjs key [--ref HEAD] [--platform darwin-arm64|win32-x64] [--gn-profile default|release] [--repo PATH] [--json]",
      );
      process.exit(2);
    }
    const info = computeEngineKey(repo, ref, platform, gnProfile);
    process.stdout.write(args.includes("--json") ? `${JSON.stringify(info, null, 2)}\n` : `${info.key}\n`);
  } else {
    const platform = flag("--platform");
    const source = flag("--source", "receipt");
    if (!GN_PROFILES.includes(gnProfile) || args[0] !== "describe" || !PLATFORMS.includes(platform) || !SOURCES.includes(source) || !flag("--artifact-sha256")) {
      console.error(
        "Usage: node engine/scripts/engine-build-id.mjs <describe|key> ...",
      );
      process.exit(2);
    }
    const record = recordFor(repo, flag("--commit", "HEAD"), platform, flag("--artifact-sha256"), source, gnProfile);
    process.stdout.write(`${JSON.stringify(record, null, 2)}\n`);
  }
}
