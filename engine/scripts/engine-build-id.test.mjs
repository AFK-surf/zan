import assert from "node:assert/strict";
import crypto from "node:crypto";
import { execFileSync, spawnSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";
import { mergeArgs, profileFiles } from "./gen-args.mjs";
import {
  BUILD_FIELDS,
  DIGESTS,
  ENGINE_INPUTS,
  PATCH_INPUTS,
  PLATFORMS,
  RECORD_FIELDS,
  checkArtifact,
  checkRebinding,
  checkRecord,
  computeEngineKey,
  describeBuild,
  engineDrift,
  engineInputs,
  hasCommit,
  recordFor,
} from "./engine-build-id.mjs";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const rootDir = path.resolve(scriptDir, "..", "..");
const ARTIFACT = "a".repeat(64);
const PIN = "c".repeat(40);

function git(repo, ...args) {
  return execFileSync("git", ["-C", repo, ...args], { encoding: "utf8" }).trim();
}

function write(repo, rel, content) {
  fs.mkdirSync(path.dirname(path.join(repo, rel)), { recursive: true });
  fs.writeFileSync(path.join(repo, rel), content);
}

function commitAll(repo, message) {
  git(repo, "add", "-A");
  git(repo, "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-q", "-m", message);
  return git(repo, "rev-parse", "HEAD");
}

function manifestWith(build, extra = {}) {
  return {
    engineVersion: "0.0.1-test",
    chromiumCommit: PIN,
    artifacts: {
      "darwin-arm64": { url: "m", sha256: "d".repeat(64) },
      "win32-x64": { url: "w", sha256: ARTIFACT, ...(build ? { build } : {}) },
    },
    ...extra,
  };
}

function fixtureRepo() {
  const repo = fs.mkdtempSync(path.join(os.tmpdir(), "zan-engine-build-id-"));
  git(repo, "init", "-q");
  write(repo, "engine-manifest.json", JSON.stringify(manifestWith(null)));
  write(repo, "engine/VERSION", "160.0.8195.19\n");
  write(repo, "engine/gn/common.gn", "is_debug = false\nsymbol_level = 0\n\n");
  write(repo, "engine/gn/mac.gn", "target_os = \"mac\"\n");
  write(repo, "engine/gn/win.gn", "target_os = \"win\"\n");
  write(repo, "engine/scripts/gen-args.mjs", "// gen-args\n");
  write(repo, "engine/scripts/apply-patches.mjs", "// patches v1\n");
  write(repo, "engine/patches/manifest.json", "{}\n");
  write(repo, "engine/scripts/patch-manifest.mjs", "// patches v2\n");
  write(repo, "engine/overlay/chrome/browser/ui/zan/zan_hooks.cc", "int a;\n");
  write(repo, "ui/packages/shell_ui/shell_frame.pion", "frame v1\n");
  write(repo, "ui/packages/zan_shell/view.pion", "view v1\n");
  return repo;
}

function withRepo(fn) {
  const repo = fixtureRepo();
  try {
    return fn(repo);
  } finally {
    fs.rmSync(repo, { recursive: true, force: true });
  }
}

test("describeBuild derives every git field and checkRecord accepts the full record", () =>
  withRepo((repo) => {
    const base = commitAll(repo, "base");
    const record = recordFor(repo, base, "win32-x64", ARTIFACT, "backfill");
    assert.deepEqual(Object.keys(record), RECORD_FIELDS);
    assert.equal(record.schemaVersion, 2);
    assert.equal(record.zanTree, git(repo, "rev-parse", `${base}^{tree}`));
    assert.equal(record.overlayDigest, `git-tree:${git(repo, "rev-parse", `${base}:engine/overlay`)}`);
    assert.match(record.patchDigest, /^sha256:[0-9a-f]{64}$/);
    assert.equal(
      record.gnArgsSha256,
      crypto.createHash("sha256").update("is_debug = false\nsymbol_level = 0\ntarget_os = \"win\"\n").digest("hex"),
    );
    assert.deepEqual(checkRecord(repo, manifestWith(record), "win32-x64"), []);
    assert.throws(() => describeBuild(repo, base, "linux-x64"), /unknown platform/);
  }));

test("a rebase-merged commit with the same tree has the same identity apart from zanCommit", () =>
  withRepo((repo) => {
    const base = commitAll(repo, "base");
    git(repo, "-c", "user.name=t", "-c", "user.email=t@t", "commit", "-q", "--allow-empty", "-m", "rebased copy");
    const copy = git(repo, "rev-parse", "HEAD");
    const a = describeBuild(repo, base, "win32-x64");
    const b = describeBuild(repo, copy, "win32-x64");
    assert.deepEqual({ ...a, zanCommit: "" }, { ...b, zanCommit: "" });
    assert.deepEqual(engineDrift(repo, base, copy, "win32-x64"), []);
  }));

test("checkRecord rejects a record bound to another artifact, platform, pin, profile or digest version", () =>
  withRepo((repo) => {
    const base = commitAll(repo, "base");
    const good = recordFor(repo, base, "win32-x64", ARTIFACT, "backfill");
    const fields = (m, platform = "win32-x64") => checkRecord(repo, m, platform).map((p) => p.field);
    assert.deepEqual(fields(manifestWith({ ...good, overlayDigest: "git-tree:0", gnArgsSha256: "f".repeat(64) })), [
      "overlayDigest",
      "gnArgsSha256",
    ]);
    assert.deepEqual(fields(manifestWith({ ...good, gnProfile: "symbols-2" })), ["gnProfile"]);
    assert.deepEqual(fields(manifestWith({ ...good, artifactSha256: "b".repeat(64) })), ["artifactSha256"]);
    assert.deepEqual(fields(manifestWith({ ...good, schemaVersion: 9 })), ["schemaVersion"]);
    assert.deepEqual(fields(manifestWith({ ...good, source: "trust-me" })), ["source"]);
    assert.deepEqual(fields(manifestWith(good, { chromiumCommit: "e".repeat(40) })), ["chromiumCommit"]);
    const cross = manifestWith(null);
    cross.artifacts["darwin-arm64"].build = { ...good, artifactSha256: cross.artifacts["darwin-arm64"].sha256 };
    assert.deepEqual(fields(cross, "darwin-arm64"), ["platform"]);
    const { patchDigest, ...partial } = good;
    assert.deepEqual(fields(manifestWith(partial)), ["patchDigest"]);
    assert.deepEqual(fields(manifestWith({ ...good, note: "x" })), ["build"]);
    const upper = manifestWith({ ...good, artifactSha256: ARTIFACT.toUpperCase() });
    upper.artifacts["win32-x64"].sha256 = ARTIFACT.toUpperCase();
    assert.deepEqual(fields(upper), ["sha256"]);
    for (const sha of ["a".repeat(63), `${"a".repeat(63)}g`, "", undefined, 42, ["a".repeat(64)]]) {
      const m = manifestWith(null);
      m.artifacts["win32-x64"].sha256 = sha;
      assert.deepEqual(checkArtifact(m, "win32-x64").map((p) => p.field), ["sha256"], String(sha));
    }
  }));

test("checkRebinding keeps a published artifact's record fixed and lets a new artifact carry a new one", () =>
  withRepo((repo) => {
    const base = commitAll(repo, "base");
    write(repo, "engine/overlay/chrome/browser/ui/zan/zan_hooks.cc", "int b;\n");
    const later = commitAll(repo, "later");
    const real = recordFor(repo, base, "win32-x64", ARTIFACT, "backfill");
    const relabeled = recordFor(repo, later, "win32-x64", ARTIFACT, "backfill");
    const fields = (before, after) => checkRebinding(before, after, "win32-x64").map((p) => p.field);
    assert.deepEqual(fields(manifestWith(real), manifestWith(relabeled)), ["build"], "same artifact, another commit");
    assert.deepEqual(fields(manifestWith(real), manifestWith(null)), ["build"], "dropping a record");
    assert.deepEqual(fields(manifestWith(real), manifestWith(real)), []);
    assert.deepEqual(fields(manifestWith(null), manifestWith(real)), [], "first backfill");
    assert.deepEqual(fields(manifestWith(null), manifestWith({ ...real, source: "receipt" })), ["source"]);
    const rebuilt = manifestWith(null);
    rebuilt.artifacts["win32-x64"] = { url: "w2", sha256: "b".repeat(64), build: { ...relabeled, source: "receipt", artifactSha256: "b".repeat(64) } };
    assert.deepEqual(fields(manifestWith(real), rebuilt), [], "a new artifact");
    assert.deepEqual(fields(null, manifestWith(real)), []);
    const respelled = manifestWith({ ...relabeled, artifactSha256: ARTIFACT.toUpperCase() });
    respelled.artifacts["win32-x64"].sha256 = ARTIFACT.toUpperCase();
    assert.deepEqual(fields(manifestWith(real), respelled), ["build"], "a respelled sha256 is the same artifact");
    const removed = manifestWith(real);
    delete removed.artifacts["win32-x64"];
    assert.deepEqual(fields(manifestWith(real), removed), ["artifact"], "a published platform cannot disappear");
  }));

test("engineDrift lists the platform's engine inputs changed since the build and nothing else", () =>
  withRepo((repo) => {
    const base = commitAll(repo, "base");
    write(repo, "engine/overlay/chrome/browser/ui/zan/zan_hooks.cc", "int b;\n");
    write(repo, "ui/packages/shell_ui/shell_frame.pion", "frame v2\n");
    write(repo, "ui/packages/zan_shell/view.pion", "view v2\n");
    write(repo, "engine/scripts/sync-engine.mjs", "// not compiled into the host\n");
    write(repo, "engine/scripts/patch-manifest.mjs", "// patches v3\n");
    write(repo, "engine/gn/mac.gn", "# mac only\ntarget_os = \"mac\"\n");
    const head = commitAll(repo, "head");
    // the shell spacing is baked into the patches (shell_inset_patch_test.py holds them together), so it is no input
    assert.deepEqual(engineDrift(repo, base, head, "win32-x64"), [
      "engine/overlay/chrome/browser/ui/zan/zan_hooks.cc",
      "engine/scripts/patch-manifest.mjs",
    ]);
    assert.ok(engineDrift(repo, base, head, "darwin-arm64").includes("engine/gn/mac.gn"));
    assert.equal(describeBuild(repo, base, "win32-x64").gnArgsSha256, describeBuild(repo, head, "win32-x64").gnArgsSha256);
  }));

test("digest version 1 is frozen: its inputs and a known record never change", () => {
  assert.deepEqual(DIGESTS[1].patchInputs, [
    "engine/scripts/apply-patches.mjs",
    "engine/scripts/verify-child-probe-binding.mjs",
    "ui/packages/shell_ui/shell_frame.pion",
    "ui/packages/shell_ui/shell_style.pion",
  ]);
  const ac887be = "ac887be2399af5c83f6947a115bde5c45d4caec7";
  if (hasCommit(rootDir, ac887be)) {
    assert.equal(describeBuild(rootDir, ac887be, "win32-x64", { schemaVersion: 1 }).patchDigest, "sha256:16ade9d07f3685f25a5f2d8024933b1ee9e869d8d38b94a38f985bb4a161af39");
  }
});

test("gnArgsSha256 is the sha256 of what gen-args.mjs writes, for each platform and profile", () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-gen-args-"));
  const clean = execFileSync("git", ["-C", rootDir, "status", "--porcelain", "--", "engine/gn", "engine/scripts/gen-args.mjs"], { encoding: "utf8" }) === "";
  try {
    for (const [plat, platform] of [["mac", "darwin-arm64"], ["win", "win32-x64"]]) {
      for (const profile of ["default", "release"]) {
        const out = path.join(tmp, `${plat}-${profile}.gn`);
        execFileSync(process.execPath, [path.join(scriptDir, "gen-args.mjs"), plat, out, "--profile", profile, "--force"], { stdio: "ignore" });
        const text = fs.readFileSync(out, "utf8");
        assert.match(text, profile === "release" ? /^symbol_level = 1$/m : /^symbol_level = 0$/m);
        if (clean) {
          const sha = crypto.createHash("sha256").update(text).digest("hex");
          assert.equal(describeBuild(rootDir, "HEAD", platform, { gnProfile: profile }).gnArgsSha256, sha, `${plat} ${profile}`);
        }
      }
    }
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("gen-args.mjs: the default profile is the plain merge byte for byte; a profile replaces or appends lines", () => {
  const common = "is_debug = false\nsymbol_level = 0\n\n";
  const plat = "# win\ntarget_os = \"win\"\n";
  assert.equal(mergeArgs(common, plat), `${common.trimEnd()}\n${plat.trimEnd()}\n`);
  assert.equal(
    mergeArgs(common, plat, ["# comment\nsymbol_level = 1\n", "enable_dsyms = true\n"]),
    "is_debug = false\nsymbol_level = 1\n# win\ntarget_os = \"win\"\nenable_dsyms = true\n",
  );
  assert.deepEqual(profileFiles("default", "mac"), []);
  assert.deepEqual(profileFiles("release", "mac"), ["profiles/release.gn", "profiles/release.mac.gn"]);
  const r = spawnSync(process.execPath, [path.join(scriptDir, "gen-args.mjs"), "win", path.join(os.tmpdir(), "x.gn"), "--profile", "nope"], { encoding: "utf8" });
  assert.equal(r.status, 1);
  assert.match(r.stderr, /Unknown GN profile nope/);
});

test("a release host has its own identity and its profile files as inputs", () => {
  const a = describeBuild(rootDir, "HEAD", "win32-x64");
  const b = describeBuild(rootDir, "HEAD", "win32-x64", { gnProfile: "release" });
  assert.notEqual(a.gnArgsSha256, b.gnArgsSha256);
  assert.deepEqual({ ...a, gnProfile: "", gnArgsSha256: "" }, { ...b, gnProfile: "", gnArgsSha256: "" });
  assert.ok(engineInputs("win32-x64", "release").includes("engine/gn/profiles/release.gn"));
  assert.ok(!engineInputs("win32-x64", "release").includes("engine/gn/profiles/release.mac.gn"));
  assert.ok(engineInputs("darwin-arm64", "release").includes("engine/gn/profiles/release.mac.gn"));
  assert.ok(!engineInputs("win32-x64").some((p) => p.includes("profiles/")), "a default host does not depend on profile files");
  assert.throws(() => describeBuild(rootDir, "HEAD", "win32-x64", { gnProfile: "nope" }), /not one of default, release/);
});

test("digest version 2 hashes the patch carrier, and a v1 record keeps verifying with v1", () =>
  withRepo((repo) => {
    assert.deepEqual(DIGESTS[2].patchInputs, ["engine/patches", "engine/scripts/patch-manifest.mjs", "engine/scripts/verify-child-probe-binding.mjs"]);
    const base = commitAll(repo, "base");
    const v1 = { schemaVersion: 1, source: "backfill", artifactSha256: ARTIFACT, ...describeBuild(repo, base, "win32-x64", { schemaVersion: 1 }) };
    write(repo, "engine/patches/0001-zan.patch", "diff\n");
    const head = commitAll(repo, "head");
    assert.notEqual(describeBuild(repo, base, "win32-x64").patchDigest, describeBuild(repo, head, "win32-x64").patchDigest);
    assert.equal(describeBuild(repo, base, "win32-x64", { schemaVersion: 1 }).patchDigest, describeBuild(repo, head, "win32-x64", { schemaVersion: 1 }).patchDigest);
    assert.deepEqual(checkRecord(repo, manifestWith(v1), "win32-x64"), []);
    assert.deepEqual(engineDrift(repo, base, head, "win32-x64"), ["engine/patches/0001-zan.patch"]);
  }));

test("PATCH_INPUTS covers every repository file the patch carrier reads outside engine/overlay", () => {
  const src = fs.readFileSync(path.join(scriptDir, "patch-manifest.mjs"), "utf8");
  for (const m of src.matchAll(/^import .* from "([^"]+)";$/gm)) assert.match(m[1], /^node:/, `patch-manifest.mjs imports ${m[1]}; add it to a new DIGESTS version`);
  for (const m of src.matchAll(/"(engine\/scripts\/[^"]+\.mjs)"/g)) {
    assert.ok(PATCH_INPUTS.includes(m[1]), `patch-manifest.mjs reads ${m[1]}; add it to a new DIGESTS version`);
  }
  assert.ok(src.includes('MANIFEST_REL = "engine/patches/manifest.json"'), "the carrier reads its manifest from engine/patches");
  for (const platform of PLATFORMS) for (const p of PATCH_INPUTS) assert.ok(engineInputs(platform).includes(p));
});

test("engine-manifest.json records are sound when their commit is here", () => {
  const manifest = JSON.parse(fs.readFileSync(path.join(rootDir, "engine-manifest.json"), "utf8"));
  for (const platform of PLATFORMS) {
    const build = manifest.artifacts?.[platform]?.build;
    if (!build) continue;
    assert.deepEqual(Object.keys(build), RECORD_FIELDS, `${platform} record fields`);
    if (hasCommit(rootDir, build.zanCommit)) assert.deepEqual(checkRecord(rootDir, manifest, platform), []);
  }
});

test("ci.yml reports drift from the always-running changes job, so no engine input change escapes it", () => {
  const ci = fs.readFileSync(path.join(rootDir, ".github/workflows/ci.yml"), "utf8");
  const changes = ci.match(/^  changes:\n((?:(?: {4}.*|)\n)+?)(?=^  [a-zA-Z0-9_-]+:)/m)?.[1] ?? "";
  assert.match(changes, /node engine\/scripts\/engine-drift\.mjs --fetch --head "\$\{HEAD_SHA\}" "\$\{baseline\[@\]\}"/);
  // Every step runs unconditionally, except the two cache saves of the merge queue's reach snapshots and the classifier's
  // self-test (pr-redlines.yml runs it on the other events), taken word for word.
  const selfTest = "        if: github.event_name == 'schedule' || github.event_name == 'workflow_dispatch'\n        run: bash .github/scripts/test-classify-ci-changes.sh\n";
  assert.equal(changes.split(selfTest).length, 2, "changes runs the classifier's self-test once, on schedule and workflow_dispatch");
  let held = changes.replace(selfTest, "");
  for (const slot of ["macos", "win"]) {
    const save = `        if: github.ref == 'refs/heads/main' && steps.mq-reach.outputs.${slot}_key != ''\n        uses: actions/cache/save@v4\n`;
    assert.equal(held.split(save).length, 2, `changes saves the ${slot} snapshot once, on main only`);
    held = held.replace(save, "");
  }
  assert.doesNotMatch(held, /^ +if:(?!\s*always\(\)\s*$)/m);
  assert.match(changes, /fetch-depth: 0/);
  assert.equal(ci.split("node engine/scripts/engine-drift.mjs").length - 1, 1, "drift runs once, in changes");
});

const verifyPrior = "      - name: Verify prior release run";
const stageVerified = "      - name: Stage the exact artifacts verified on both desktops";
const manifestOut = '          MANIFEST_OUT="${RUNNER_TEMP}/reused-engine-manifest.json" \\';
const verifySha = "            bash .github/scripts/verify-reuse-run-sha.sh";
const checkDrift = '          node engine/scripts/engine-drift.mjs --fetch --manifest "${RUNNER_TEMP}/reused-engine-manifest.json" --head "${RUN_SHA}"';

function assertReuseDrift(rel) {
  const lines = rel.split("\n");
  const start = lines.indexOf(verifyPrior);
  const end = lines.indexOf(stageVerified);
  assert.ok(start >= 0 && end > start, "verify the prior run before staging its artifacts");
  const reuse = lines.slice(start + 1, end);
  assert.ok(!reuse.some((line) => line.startsWith("      - ")), "drift belongs in the verification step");
  const out = reuse.indexOf(manifestOut);
  const verified = reuse.indexOf(verifySha);
  assert.ok(out >= 0 && verified === out + 1 && reuse.indexOf(checkDrift) > verified,
    "verify-reuse-run-sha.sh must export the manifest before drift checks it against RUN_SHA");
}

test("release.yml checks the reused run's manifest at its own commit, and the dispatch commit otherwise", () => {
  const rel = fs.readFileSync(path.join(rootDir, ".github/workflows/release.yml"), "utf8");
  assert.match(rel, /- name: Engine host provenance and drift\n        if: \$\{\{ steps\.ver\.outputs\.reuse_run_id == '' \}\}\n        run: node engine\/scripts\/engine-drift\.mjs --fetch\n/);
  assertReuseDrift(rel);
});

test("release drift rejects missing or reversed steps, misplaced commands and missing drift", () => {
  const commands = [manifestOut, verifySha, checkDrift];
  for (const lines of [
    [...commands, stageVerified],
    [verifyPrior, ...commands],
    [stageVerified, ...commands, verifyPrior],
    [verifyPrior, checkDrift, manifestOut, verifySha, stageVerified],
    [verifyPrior, verifySha, manifestOut, checkDrift, stageVerified],
    [verifyPrior, manifestOut, verifySha, "      - name: Other", checkDrift, stageVerified],
    [verifyPrior, manifestOut, verifySha, checkDrift.replace("reused-engine-manifest", "other"), stageVerified],
    [verifyPrior, manifestOut, verifySha, checkDrift.replace("RUN_SHA", "TARGET_SHA"), stageVerified],
    [verifyPrior, manifestOut, verifySha, stageVerified],
  ]) {
    assert.throws(() => assertReuseDrift(lines.join("\n")), { code: "ERR_ASSERTION" });
  }
});

test("engine-drift.mjs: drift, unrecorded, rejected and rebound records, bad arguments, pure JSON", () =>
  withRepo((repo) => {
    for (const f of ["engine-drift.mjs", "engine-build-id.mjs", "gen-args.mjs"]) {
      fs.copyFileSync(path.join(scriptDir, f), path.join(repo, "engine/scripts", f));
    }
    const base = commitAll(repo, "base");
    const record = recordFor(repo, base, "win32-x64", ARTIFACT, "backfill");
    write(repo, "engine-manifest.json", JSON.stringify(manifestWith(record)));
    const recorded = commitAll(repo, "record");
    write(repo, "engine/overlay/chrome/browser/ui/zan/zan_hooks.cc", "int c;\n");
    const head = commitAll(repo, "head");
    const run = (extra, env = {}) =>
      spawnSync(process.execPath, [path.join(repo, "engine/scripts/engine-drift.mjs"), ...extra], {
        cwd: repo,
        encoding: "utf8",
        env: { ...process.env, GITHUB_ACTIONS: "", GITHUB_STEP_SUMMARY: "", ...env },
      });

    let r = run([]);
    assert.equal(r.status, 0, r.stderr);
    assert.match(r.stdout, /darwin-arm64 host 0\.0\.1-test: build provenance unrecorded/);
    assert.match(r.stdout, /backfill record matches git: built from .*1 engine input\(s\) changed since and are not in the sources it was built from:\n  engine\/overlay\/chrome\/browser\/ui\/zan\/zan_hooks\.cc/);
    assert.equal(run(["--fail-on-drift"]).status, 3);
    assert.equal(run(["--fail-on-unrecorded"]).status, 4);
    assert.equal(run(["--platform", "win32-x64", "--fail-on-unrecorded"]).status, 0);
    assert.equal(run(["--head", base, "--platform", "win32-x64", "--fail-on-drift"]).status, 0);
    assert.equal(run(["--platform", "win64"]).status, 2);

    write(repo, "engine-manifest.json", JSON.stringify(manifestWith(record, { chromiumCommit: "e".repeat(40) })));
    commitAll(repo, "candidate moves the Chromium pin");
    write(repo, "old.json", JSON.stringify(manifestWith(record)));
    r = run(["--manifest", "old.json", "--platform", "win32-x64", "--fail-on-drift"]);
    assert.equal(r.status, 3, r.stdout);
    assert.ok(r.stdout.includes(`Chromium pin ${PIN} -> ${"e".repeat(40)}`), r.stdout);
    git(repo, "reset", "-q", "--hard", head);

    const out = run(["--json"], { GITHUB_ACTIONS: "true" }).stdout;
    assert.deepEqual(JSON.parse(out).reports.map((x) => x.status), ["unrecorded", "drift"]);

    const summary = path.join(repo, "summary.md");
    run([], { GITHUB_STEP_SUMMARY: summary });
    assert.match(fs.readFileSync(summary, "utf8"), /\*\*1 engine input\(s\) changed since and are not in the sources it was built from\*\*/);

    write(repo, "engine-manifest.json", JSON.stringify(manifestWith(recordFor(repo, head, "win32-x64", ARTIFACT, "backfill"))));
    commitAll(repo, "relabel the same artifact");
    r = run(["--baseline", recorded, "--platform", "win32-x64"]);
    assert.equal(r.status, 1, r.stdout);
    assert.match(r.stdout, /a published record never changes/);
    write(repo, "engine-manifest.json", JSON.stringify(manifestWith(null)));
    commitAll(repo, "drop the record");
    r = run(["--baseline", recorded, "--platform", "win32-x64"]);
    assert.equal(r.status, 1);
    assert.match(r.stdout, /lost its build record/);

    git(repo, "reset", "-q", "--hard", head);
    for (const dangling of [["--baseline"], ["--baseline", "--fetch"], ["--platform"], ["--head"], ["--manifest"]]) {
      r = run(dangling);
      assert.equal(r.status, 2, dangling.join(" "));
      assert.match(r.stderr, /needs a value/);
    }
    r = run(["--baseline", "typo-ac887be"]);
    assert.equal(r.status, 1);
    assert.match(r.stderr, /cannot read the baseline manifest at typo-ac887be/);
    const respelled = manifestWith({ ...recordFor(repo, head, "win32-x64", ARTIFACT.toUpperCase(), "backfill") });
    respelled.artifacts["win32-x64"].sha256 = ARTIFACT.toUpperCase();
    write(repo, "engine-manifest.json", JSON.stringify(respelled));
    commitAll(repo, "respell the sha and relabel");
    r = run(["--fetch", "--baseline", recorded, "--fail-on-drift"]);
    assert.equal(r.status, 1, r.stdout);
    assert.match(r.stdout, /not 64 lowercase hex digits/);
    assert.match(r.stdout, /a published record never changes/);
    const gone = manifestWith(record);
    delete gone.artifacts["win32-x64"];
    write(repo, "engine-manifest.json", JSON.stringify(gone));
    commitAll(repo, "drop the platform");
    r = run(["--baseline", recorded, "--fail-on-drift", "--fail-on-unrecorded"]);
    assert.equal(r.status, 1, r.stdout);
    assert.match(r.stdout, /win32-x64 artifact removed since the baseline/);
    r = run(["--platform", "win32-x64"]);
    assert.equal(r.status, 1);
    assert.match(r.stdout, /no win32-x64 artifact in the manifest/);
    git(repo, "reset", "-q", "--hard", head);

    write(repo, "bad.json", JSON.stringify(manifestWith({ ...record, gnProfile: "symbols-2" })));
    r = run(["--manifest", "bad.json"]);
    assert.equal(r.status, 1);
    assert.match(r.stdout, /gnProfile: symbols-2 is not one of default, release/);
    write(repo, "missing.json", JSON.stringify(manifestWith({ ...record, zanCommit: "b".repeat(40) })));
    r = run(["--manifest", "missing.json"]);
    assert.equal(r.status, 1);
    assert.match(r.stdout, /pass --fetch to fetch it/);
  }));

test("package scripts stamp the manifest host's build record into zan-version.json", () => {
  for (const [file, platform, override] of [
    ["scripts/release/package-mac.mjs", "darwin-arm64", "chromiumAppArg"],
    ["scripts/release/package-win.mjs", "win32-x64", "chromiumDirArg"],
  ]) {
    const src = fs.readFileSync(path.join(rootDir, file), "utf8");
    assert.ok(
      src.includes(`engineBuild: ${override} ? null : (manifest.artifacts?.["${platform}"]?.build ?? null)`),
      `${file} must write engineBuild (null for an override host, whose sources are unknown)`,
    );
  }
  assert.deepEqual(BUILD_FIELDS, RECORD_FIELDS.slice(3));
  assert.ok(ENGINE_INPUTS.includes("engine/gn/mac.gn") && ENGINE_INPUTS.includes("engine/gn/win.gn"));
});

test("computeEngineKey is stable across ui/ commits and changes on any engine input change", () =>
  withRepo((repo) => {
    write(repo, "engine/gn/profiles/release.gn", "symbol_level = 1\n");
    write(repo, "engine/gn/profiles/release.mac.gn", "enable_dsyms = true\n");
    const c1 = commitAll(repo, "base");
    const k1 = computeEngineKey(repo, c1, "darwin-arm64", "default");
    assert.match(k1.key, /^[0-9a-f]{16}$/);
    assert.equal(k1.schemaVersion, 2);
    assert.equal(k1.chromiumVersion, "160.0.8195.19");
    assert.equal(k1.platform, "darwin-arm64");
    assert.equal(k1.gnProfile, "default");

    // UI-only commit must keep exact same engineKey
    write(repo, "ui/packages/zan_shell/view.pion", "view v2\n");
    const cUi = commitAll(repo, "ui change");
    const kUi = computeEngineKey(repo, cUi, "darwin-arm64", "default");
    assert.equal(kUi.key, k1.key);
    assert.notEqual(kUi.zanCommit, k1.zanCommit);
    assert.notEqual(kUi.zanTree, k1.zanTree);

    // Different platform or gnProfile changes key
    assert.notEqual(computeEngineKey(repo, cUi, "win32-x64", "default").key, k1.key);
    assert.notEqual(computeEngineKey(repo, cUi, "darwin-arm64", "release").key, k1.key);

    // Overlay change changes key
    write(repo, "engine/overlay/chrome/browser/ui/zan/zan_hooks.cc", "int b;\n");
    const cOverlay = commitAll(repo, "overlay change");
    const kOverlay = computeEngineKey(repo, cOverlay, "darwin-arm64", "default");
    assert.notEqual(kOverlay.key, k1.key);

    // Patch change changes key
    write(repo, "engine/patches/0001-test.patch", "diff\n");
    const cPatch = commitAll(repo, "patch change");
    const kPatch = computeEngineKey(repo, cPatch, "darwin-arm64", "default");
    assert.notEqual(kPatch.key, kOverlay.key);

    // GN args change changes key
    write(repo, "engine/gn/mac.gn", 'target_os = "mac"\nenable_stripping = true\n');
    const cGn = commitAll(repo, "gn change");
    const kGn = computeEngineKey(repo, cGn, "darwin-arm64", "default");
    assert.notEqual(kGn.key, kPatch.key);

    // chromiumCommit change changes key
    write(repo, "engine-manifest.json", JSON.stringify(manifestWith(null, { chromiumCommit: "e".repeat(40) })));
    const cPin = commitAll(repo, "pin change");
    const kPin = computeEngineKey(repo, cPin, "darwin-arm64", "default");
    assert.notEqual(kPin.key, kGn.key);

    // CLI `key` and `key --json`
    const cliPlain = spawnSync(
      process.execPath,
      [path.join(scriptDir, "engine-build-id.mjs"), "key", "--repo", repo, "--ref", cPin, "--platform", "darwin-arm64"],
      { encoding: "utf8" },
    );
    assert.equal(cliPlain.status, 0, cliPlain.stderr);
    assert.equal(cliPlain.stdout, `${kPin.key}\n`);

    const cliJson = spawnSync(
      process.execPath,
      [path.join(scriptDir, "engine-build-id.mjs"), "key", "--repo", repo, "--ref", cPin, "--json"],
      { encoding: "utf8" },
    );
    assert.equal(cliJson.status, 0, cliJson.stderr);
    assert.deepEqual(JSON.parse(cliJson.stdout), kPin);
  }));
