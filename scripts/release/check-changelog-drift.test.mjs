import assert from "node:assert/strict";
import { execFileSync, spawn } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";
import {
  collectUnbuiltCommits,
  evaluateChangelogDrift,
  extractPrNumbers,
  findCommitMentions,
  formatPostCutMarkdown,
  isEngineInputPath,
  isFileApplicableToPlatform,
  isRuntimeNonEnginePath,
  parseChangelogVersionSection,
  parseGitHubRepoSlug,
  resolveCommitPrNumbers,
  runCheck,
} from "./check-changelog-drift.mjs";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const rootDir = path.resolve(scriptDir, "..", "..");
const scriptPath = path.join(scriptDir, "check-changelog-drift.mjs");

function git(repo, args) {
  return execFileSync("git", ["-C", repo, ...args], {
    encoding: "utf8",
    stdio: ["ignore", "pipe", "pipe"],
  }).trim();
}

function writeRel(repo, rel, content) {
  const full = path.join(repo, rel);
  fs.mkdirSync(path.dirname(full), { recursive: true });
  fs.writeFileSync(full, content, "utf8");
}

function commitAll(repo, message) {
  git(repo, ["add", "-A"]);
  git(repo, ["commit", "-q", "-m", message]);
  return git(repo, ["rev-parse", "HEAD"]);
}

function makeTempGitRepo() {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-changelog-drift-"));
  git(dir, ["init", "-q", "-b", "main"]);
  git(dir, ["config", "user.name", "Test User"]);
  git(dir, ["config", "user.email", "test@example.com"]);

  // Minimal engineInputs skeleton matching engine-build-id.mjs.
  writeRel(dir, "engine/VERSION", "159.0.8154.113\n");
  writeRel(dir, "engine/gn/common.gn", "is_debug = false\n");
  writeRel(dir, "engine/gn/mac.gn", 'target_cpu = "arm64"\n');
  writeRel(dir, "engine/gn/win.gn", 'target_cpu = "x64"\n');
  writeRel(dir, "engine/overlay/chrome/browser/ui/zan/base.cc", "// base v1\n");
  writeRel(dir, "engine/patches/manifest.json", '{"patches":[]}\n');
  writeRel(dir, "engine/scripts/gen-args.mjs", "export default {};\n");
  writeRel(dir, "engine/scripts/patch-manifest.mjs", "export default {};\n");
  writeRel(dir, "engine/scripts/verify-child-probe-binding.mjs", "export default {};\n");
  writeRel(dir, "ui/packages/zan_shell/src/main.pion", "// ui v1\n");
  writeRel(dir, "CHANGELOG.md", "# Changelog\n\n## [0.6.0] - 2026-12-20\n\n### Added & Improved\n- Initial release\n\n### Engine\n- Rebuilt hosts.\n");
  const baseSha = commitAll(dir, "chore: initial repo");

  return { dir, baseSha };
}

function writeManifest(repo, { appVersion = "0.6.0", macCommit, winCommit }) {
  const manifest = {
    appVersion,
    engineVersion: `${appVersion}-m159.0.8154.113`,
    chromiumVersion: "159.0.8154.113",
    chromiumCommit: "d5259508ce2741a8a95a777bc5322901f84ffbf2",
    artifacts: {
      "darwin-arm64": {
        platform: "darwin-arm64",
        sha256: "a".repeat(64),
        build: { zanCommit: macCommit, gnProfile: "default" },
      },
      "win32-x64": {
        platform: "win32-x64",
        sha256: "b".repeat(64),
        build: { zanCommit: winCommit, gnProfile: "default" },
      },
    },
  };
  const manifestPath = path.join(repo, "engine-manifest.json");
  fs.writeFileSync(manifestPath, `${JSON.stringify(manifest, null, 2)}\n`, "utf8");
  return manifestPath;
}

test("unit helpers: trailing PR extraction, extended reference matching, path/platform classification, repo slug, and section parsing", () => {
  // Trailing parenthesized PR numbers only (never mid-subject mentions like "close #906").
  assert.deepEqual(extractPrNumbers("fix(little-zan): open links (#829)"), ["829"]);
  assert.deepEqual(extractPrNumbers("feat: combo (#101, #202)"), ["101", "202"]);
  assert.deepEqual(extractPrNumbers("chore(release): add gate and close #906 review nits"), []);
  assert.deepEqual(extractPrNumbers("fix: no pr ref\n\nRelates to #555"), []);

  assert.equal(parseGitHubRepoSlug("AFK-surf/zan"), "AFK-surf/zan");
  assert.equal(parseGitHubRepoSlug("https://github.com/AFK-surf/zan.git"), "AFK-surf/zan");
  assert.equal(parseGitHubRepoSlug("git@github.com:AFK-surf/zan.git"), "AFK-surf/zan");
  assert.equal(parseGitHubRepoSlug("ssh://git@github.com/AFK-surf/zan.git"), "AFK-surf/zan");
  assert.equal(parseGitHubRepoSlug("ssh://git@github.com/AFK-surf/zan"), "AFK-surf/zan");
  assert.equal(parseGitHubRepoSlug("https://example.com/a/b"), "");

  // Platform applicability under engine/overlay/
  assert.equal(isFileApplicableToPlatform("engine/overlay/chrome/browser/ui/zan/zan_remote_gpu_mac.mm", "win32-x64"), false);
  assert.equal(isFileApplicableToPlatform("engine/overlay/chrome/browser/ui/zan/zan_remote_gpu_mac.mm", "darwin-arm64"), true);
  assert.equal(isFileApplicableToPlatform("engine/overlay/chrome/browser/ui/zan/foo_mac.cc", "win32-x64"), false);
  assert.equal(isFileApplicableToPlatform("engine/overlay/chrome/browser/ui/zan/foo_mac.h", "win32-x64"), false);
  assert.equal(isFileApplicableToPlatform("engine/overlay/chrome/browser/ui/zan/helper.mm", "win32-x64"), false);
  assert.equal(isFileApplicableToPlatform("engine/overlay/chrome/browser/ui/zan/zan_window_backdrop_win.cc", "darwin-arm64"), false);
  assert.equal(isFileApplicableToPlatform("engine/overlay/chrome/browser/ui/zan/zan_window_backdrop_win.cc", "win32-x64"), true);
  assert.equal(isFileApplicableToPlatform("engine/overlay/chrome/browser/ui/zan/zan_win.h", "darwin-arm64"), false);
  assert.equal(isFileApplicableToPlatform("engine/overlay/chrome/browser/ui/zan/zan_win.rc", "darwin-arm64"), false);
  assert.equal(isFileApplicableToPlatform("engine/overlay/chrome/browser/ui/zan/zan_little_zan.cc", "win32-x64"), true);
  assert.equal(isFileApplicableToPlatform("engine/patches/0004-mac-only_mac.mm", "win32-x64"), true);

  const inputs = ["engine/VERSION", "engine/overlay", "engine/patches"];
  assert.equal(isEngineInputPath("engine/VERSION", inputs), true);
  assert.equal(isEngineInputPath("engine/overlay/foo.cc", inputs), true);
  assert.equal(isEngineInputPath("ui/packages/zan_shell/src/a.pion", inputs), false);

  assert.equal(isRuntimeNonEnginePath("ui/packages/zan_shell/src/a.pion", inputs), true);
  assert.equal(isRuntimeNonEnginePath("updater/pion/src/main.pion", inputs), true);
  assert.equal(isRuntimeNonEnginePath("installer/ui/src/main.pion", inputs), true);
  assert.equal(isRuntimeNonEnginePath("ui/packages/zan_shell/src/private_window_test.pion", inputs), false);
  assert.equal(isRuntimeNonEnginePath("ui/scripts/remote_resize_test.py", inputs), false);
  assert.equal(isRuntimeNonEnginePath("ui/packages/zan_shell/src/foo_test.cc", inputs), false);
  assert.equal(isRuntimeNonEnginePath("updater/foo_test.mjs", inputs), false);
  assert.equal(isRuntimeNonEnginePath("installer/foo.test.mjs", inputs), false);
  assert.equal(isRuntimeNonEnginePath("engine/overlay/foo.cc", inputs), false);

  // Mutation test #4: ### Engine Notes and ### Engineering must stay non-Engine subsections.
  const md = [
    "# Changelog",
    "",
    "## [0.6.0] - 2026-12-20",
    "",
    "### Added & Improved",
    "- Feature A (#123)",
    "",
    "### Engine Notes",
    "- Not the Engine section (#124)",
    "",
    "### Engineering",
    "- Also not the Engine section (#125)",
    "",
    "### Engine",
    "- Post-cut (#456)",
    "",
    "## [0.5.9] - 2026-12-19",
    "### Added",
    "- Old feature (#999)",
  ].join("\n");

  const sec = parseChangelogVersionSection(md, "0.6.0");
  assert.ok(sec);
  assert.equal(sec.nonEngineLines.some((l) => l.text.includes("#123") && l.lineNumber === 6), true);
  assert.equal(sec.nonEngineLines.some((l) => l.text.includes("#124") && l.subsection === "Engine Notes"), true);
  assert.equal(sec.nonEngineLines.some((l) => l.text.includes("#125") && l.subsection === "Engineering"), true);
  assert.equal(sec.engineLines.some((l) => l.text.includes("#124")), false);
  assert.equal(sec.engineLines.some((l) => l.text.includes("#125")), false);
  assert.equal(sec.nonEngineLines.some((l) => l.text.includes("#999")), false);
  assert.equal(sec.engineLines.some((l) => l.text.includes("#456") && l.lineNumber === 15), true);
  assert.equal(parseChangelogVersionSection(md, "9.9.9"), null);

  // Mutation tests #3 & #5 + P2-3 extended PR refs:
  // - #82 must NOT match #829
  // - PR range #671–#694 / #671-#694, repo-qualified AFK-surf/zan#829, and GitHub PR URL all match
  // - Short SHA matches ONLY prefix (startsWith), NOT middle substring (includes)
  const commit82 = { sha: "0123456789abcdef0123456789abcdef01234567", prNumbers: ["82"] };
  assert.deepEqual(
    findCommitMentions([{ lineNumber: 1, subsection: "Added", text: "- Little Zan (#829) and middle 89abcdef" }], commit82),
    [],
  );
  assert.equal(
    findCommitMentions([{ lineNumber: 2, subsection: "Added", text: "- Prefix 01234567" }], commit82).length,
    1,
  );

  const commit680 = { sha: "abcdef0123456789abcdef0123456789abcdef01", prNumbers: ["680"] };
  assert.equal(
    findCommitMentions([{ lineNumber: 3, subsection: "Added", text: "- Installer (#671–#694)" }], commit680).length,
    1,
  );
  assert.equal(
    findCommitMentions([{ lineNumber: 4, subsection: "Added", text: "- Installer (#671-#694)" }], commit680).length,
    1,
  );
  assert.equal(
    findCommitMentions([{ lineNumber: 5, subsection: "Added", text: "- Fix AFK-surf/zan#680" }], commit680).length,
    1,
  );
  assert.equal(
    findCommitMentions([{ lineNumber: 6, subsection: "Added", text: "- See https://github.com/AFK-surf/zan/pull/680" }], commit680).length,
    1,
  );
  // Outside range or suffix digit must not match.
  assert.deepEqual(
    findCommitMentions(
      [{ lineNumber: 7, subsection: "Added", text: "- Range #681–#694 and https://github.com/AFK-surf/zan/pull/6801" }],
      commit680,
    ),
    [],
  );
});

test("1. Pre-cut commits touching a later-drifted file do NOT enter unbuiltCommits; zero drift skips GraphQL", async () => {
  const { dir } = makeTempGitRepo();
  try {
    // Pre-cut commit touching shared.cc (built into both hosts).
    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/shared.cc", "// pre-cut v1\n");
    const preCutSha = commitAll(dir, "fix(engine): pre-cut change (#700)");

    // Cut both hosts at preCutSha.
    const manifestPath = writeManifest(dir, { macCommit: preCutSha, winCommit: preCutSha });

    // Post-cut commit touching the SAME file shared.cc.
    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/shared.cc", "// post-cut v2\n");
    const postCutSha = commitAll(dir, "fix(engine): post-cut change (#701)");

    const collected = collectUnbuiltCommits(dir, JSON.parse(fs.readFileSync(manifestPath, "utf8")), "HEAD");
    // Mutation test #1: preCutSha must NOT appear in unbuiltCommits even though shared.cc drifted later.
    assert.deepEqual(
      collected.unbuiltCommits.map((c) => c.sha),
      [postCutSha],
    );

    // Zero drift skips GraphQL even under --strict-github with no token.
    const zeroManifest = writeManifest(dir, { macCommit: postCutSha, winCommit: postCutSha });
    let fetchCalled = false;
    const rc = await runCheck(
      { repo: dir, manifestPath: zeroManifest, changelogPath: path.join(dir, "CHANGELOG.md"), head: "HEAD", strictGithub: true, githubToken: "" },
      {
        log: () => {},
        err: () => {},
        githubActions: false,
        fetchImpl: async () => {
          fetchCalled = true;
          throw new Error("should not call fetch");
        },
      },
    );
    assert.equal(rc, 0);
    assert.equal(fetchCalled, false);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("2. Side-branch host-landing squash commit is excluded when clean, but caught if it piggybacks an extra engine file (P1-1)", async () => {
  const { dir, baseSha } = makeTempGitRepo();
  try {
    // Side branch for Mac host (m159 port + mac fix)
    git(dir, ["checkout", "-q", "-b", "side-mac", baseSha]);
    writeRel(dir, "engine/VERSION", "159.0.8154.113\n");
    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/port.cc", "// m159 port\n");
    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/gpu_mac.mm", "// mac fix\n");
    const macSideSha = commitAll(dir, "fix(mac): m159 mac host");

    // Side branch for Win host (m159 port + win fix)
    git(dir, ["checkout", "-q", "-b", "side-win", baseSha]);
    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/port.cc", "// m159 port\n");
    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/backdrop_win.cc", "// win fix\n");
    const winSideSha = commitAll(dir, "fix(win): m159 win host");

    // Back to main: a post-cut commit lands before the release squash commit, touching port.cc too.
    git(dir, ["checkout", "-q", "main"]);
    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/postcut.cc", "// postcut\n");
    const postCutSha = commitAll(dir, "fix(engine): post-cut on main (#880)");

    // (a) Clean host-landing release squash commit on main: brings in side-mac + side-win + engine-manifest.json
    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/port.cc", "// m159 port\n");
    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/gpu_mac.mm", "// mac fix\n");
    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/backdrop_win.cc", "// win fix\n");
    const manifestPath = writeManifest(dir, { appVersion: "0.5.10", macCommit: macSideSha, winCommit: winSideSha });
    const landingSha = commitAll(dir, "chore(release): prepare Zan 0.5.10 (#894)");

    // Even if another commit later modifies port.cc, landingSha itself must NOT be reported as unbuilt.
    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/port.cc", "// later tweak to port.cc\n");
    const laterSha = commitAll(dir, "fix(engine): later tweak (#899)");

    const cleanCollected = collectUnbuiltCommits(dir, JSON.parse(fs.readFileSync(manifestPath, "utf8")), "HEAD");
    const cleanShas = cleanCollected.unbuiltCommits.map((c) => c.sha);
    assert.equal(cleanShas.includes(landingSha), false, "clean host-landing commit must not be flagged as unbuilt");
    assert.equal(cleanShas.includes(postCutSha), true);
    assert.equal(cleanShas.includes(laterSha), true);

    // (b) Piggyback attack: host-landing commit sneaks in a brand-new engine file NOT in side-mac or side-win -> MUST be caught!
    git(dir, ["reset", "--hard", "-q", postCutSha]);
    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/port.cc", "// m159 port\n");
    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/gpu_mac.mm", "// mac fix\n");
    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/backdrop_win.cc", "// win fix\n");
    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/sneaky_extra.cc", "// piggybacked unbuilt file\n");
    writeManifest(dir, { appVersion: "0.5.10", macCommit: macSideSha, winCommit: winSideSha });
    const sneakyLandingSha = commitAll(dir, "chore(release): prepare Zan 0.5.10 (#894)");

    const sneakyCollected = collectUnbuiltCommits(dir, JSON.parse(fs.readFileSync(manifestPath, "utf8")), "HEAD");
    assert.equal(
      sneakyCollected.unbuiltCommits.some((c) => c.sha === sneakyLandingSha),
      true,
      "host-landing commit piggybacking an extra engine file outside side branches MUST be caught",
    );
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("3. Shallow/graft host commit or missing merge-base fails closed (P1-2)", () => {
  const { dir, baseSha } = makeTempGitRepo();
  try {
    // Create an orphan commit (no merge-base with main) to simulate a grafted/unrelated host commit.
    git(dir, ["checkout", "-q", "--orphan", "graft-branch"]);
    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/base.cc", "// orphan\n");
    const orphanSha = commitAll(dir, "orphan host commit");

    git(dir, ["checkout", "-q", "main"]);
    const manifestPath = writeManifest(dir, { macCommit: orphanSha, winCommit: baseSha });
    assert.throws(
      () => collectUnbuiltCommits(dir, JSON.parse(fs.readFileSync(manifestPath, "utf8")), "HEAD"),
      /cannot compute git merge-base/,
    );

    // Also test explicit .git/shallow graft detection.
    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/base.cc", "// v2\n");
    const c2 = commitAll(dir, "fix: v2");
    const shallowManifest = writeManifest(dir, { macCommit: baseSha, winCommit: c2 });
    const shallowFile = path.join(dir, ".git", "shallow");
    fs.writeFileSync(shallowFile, `${baseSha}\n`, "utf8");
    assert.throws(
      () => collectUnbuiltCommits(dir, JSON.parse(fs.readFileSync(shallowManifest, "utf8")), "HEAD"),
      /shallow-truncated/,
    );
    fs.rmSync(shallowFile, { force: true });
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("4 & 5. Pure engine/ unbuilt commit (including *_test.pion) and Mixed commit Rule A/B enforcement", async () => {
  const { dir, baseSha } = makeTempGitRepo();
  try {
    // Win built at baseSha. Commit 1 lands -> Mac built here (so Win misses #829, Mac has it).
    // Also touches *_test.pion which must NOT downgrade Rule A into Rule B (mixed).
    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/little_zan.cc", "// little zan v1\n");
    writeRel(dir, "ui/packages/zan_shell/src/little_zan_test.pion", "// unit test only\n");
    const macCutSha = commitAll(dir, "fix(little-zan): open links in window (#829)");

    // Commit 2: mixed (engine + runtime UI)
    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/spaces.cc", "// undo delete space\n");
    writeRel(dir, "ui/packages/zan_shell/src/spaces.pion", "// toast UI\n");
    const mixedSha = commitAll(dir, "feat(spaces): undo deleting a Space (#895)");

    const manifestPath = writeManifest(dir, { macCommit: macCutSha, winCommit: baseSha });

    // Both Rule A (#829) and Rule B (#895 without ### Engine disclosure) fail.
    writeRel(
      dir,
      "CHANGELOG.md",
      [
        "# Changelog",
        "",
        "## [0.6.0] - 2026-12-20",
        "",
        "### Added & Improved",
        "- **Little Zan (#829)**: Opens links inside Little Zan.",
        "- **Undo Space (#895)**: Restores deleted Space.",
        "",
        "### Engine",
        "- Even mentioning #829 in Engine must NOT forgive pure-engine Rule A.",
      ].join("\n"),
    );

    const errs = [];
    const rcFail = await runCheck(
      { repo: dir, manifestPath, changelogPath: path.join(dir, "CHANGELOG.md"), head: "HEAD", githubToken: "" },
      { log: () => {}, err: (m) => errs.push(m), githubActions: false },
    );
    assert.equal(rcFail, 1);
    const errText = errs.join("\n");
    assert.match(errText, /\[Rule A\].*#829.*missing from \[win32-x64\].*line 6/);
    assert.match(errText, /\[Rule B\].*#895.*without disclosure in ### Engine/);

    // Moving #829 strictly to ### Engine and disclosing #895's short SHA in ### Engine -> exit 0.
    writeRel(
      dir,
      "CHANGELOG.md",
      [
        "# Changelog",
        "",
        "## [0.6.0] - 2026-12-20",
        "",
        "### Added & Improved",
        "- **Undo Space (#895)**: Restores deleted Space.",
        "",
        "### Engine",
        `- Post-cut: #829 and host side of \`${mixedSha.slice(0, 8)}\` ship in the next host rebuild.`,
      ].join("\n"),
    );

    const rcPass = await runCheck(
      { repo: dir, manifestPath, changelogPath: path.join(dir, "CHANGELOG.md"), head: "HEAD", githubToken: "" },
      { log: () => {}, err: () => {}, githubActions: false },
    );
    assert.equal(rcPass, 0);

    // Missing ## [<version>] section -> exit 1.
    const missingVerManifest = writeManifest(dir, { appVersion: "0.7.0", macCommit: baseSha, winCommit: baseSha });
    const missingErrs = [];
    const rcMissing = await runCheck(
      { repo: dir, manifestPath: missingVerManifest, changelogPath: path.join(dir, "CHANGELOG.md"), head: "HEAD", githubToken: "" },
      { log: () => {}, err: (m) => missingErrs.push(m), githubActions: false },
    );
    assert.equal(rcMissing, 1);
    assert.match(missingErrs.join("\n"), /CHANGELOG section ## \[0\.7\.0\] not found/);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("6. --emit-post-cut groups unbuilt commits by both / darwin-arm64 only / win32-x64 only", async () => {
  const { dir } = makeTempGitRepo();
  try {
    const cutSha = git(dir, ["rev-parse", "HEAD"]);

    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/backdrop_win.cc", "// win only\n");
    const winOnlySha = commitAll(dir, "fix(win): acrylic backdrop (#910)");

    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/remote_gpu_mac.mm", "// mac only\n");
    const macOnlySha = commitAll(dir, "perf(mac): vsync wake (#911)");

    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/shared.cc", "// shared\n");
    const bothSha = commitAll(dir, "fix(engine): shared fix (#912)");

    const manifestPath = writeManifest(dir, { macCommit: cutSha, winCommit: cutSha });
    const logs = [];
    const rc = await runCheck(
      { repo: dir, manifestPath, changelogPath: path.join(dir, "CHANGELOG.md"), head: "HEAD", emitPostCut: true, githubToken: "" },
      { log: (m) => logs.push(m), err: () => {}, githubActions: false },
    );
    assert.equal(rc, 0);
    const out = logs.join("\n");
    assert.match(out, /\*\*Both \(`darwin-arm64`, `win32-x64`\)\*\*:/);
    assert.match(out, new RegExp(bothSha.slice(0, 8)));
    assert.match(out, /\*\*`darwin-arm64` only\*\*:/);
    assert.match(out, new RegExp(macOnlySha.slice(0, 8)));
    assert.match(out, /\*\*`win32-x64` only\*\*:/);
    assert.match(out, new RegExp(winOnlySha.slice(0, 8)));

    const emptyMd = formatPostCutMarkdown([], { version: "0.6.0", head: cutSha });
    assert.match(emptyMd, /none/);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("7. GraphQL PR resolution: batching, strict per-commit validation (P2-2), --strict-github failures, and --pr-map", async () => {
  // Batching 52 SHAs -> 2 GraphQL requests
  const shas = Array.from({ length: 52 }, (_, i) => i.toString(16).padStart(40, "0"));
  const requests = [];
  const batchFetch = async (_url, init) => {
    const body = JSON.parse(init.body);
    requests.push(body);
    const matches = [...body.query.matchAll(/c(\d+): object\(oid: "([0-9a-f]{40})"\)/g)];
    const repository = {};
    for (const [, idx, sha] of matches) {
      const prNum = Number.parseInt(sha.slice(-4), 16) + 100;
      repository[`c${idx}`] = { associatedPullRequests: { nodes: [{ number: prNum }] } };
    }
    return new Response(JSON.stringify({ data: { repository } }), { status: 200 });
  };
  const resolved = await resolveCommitPrNumbers({
    repoSlug: "AFK-surf/zan",
    token: "ghp_test",
    shas,
    strict: true,
    fetchImpl: batchFetch,
  });
  assert.equal(requests.length, 2, "52 SHAs must be split into 2 GraphQL batches (50 + 2)");
  assert.deepEqual(resolved.get(shas[0]), ["100"]);
  assert.deepEqual(resolved.get(shas[51]), ["151"]);

  // P2-2: strict mode rejects missing alias, null object, null associatedPullRequests, or non-array nodes.
  const oneSha = "a".repeat(40);
  for (const [label, repoPayload, pattern] of [
    ["missing alias", {}, /missing\/null commit object/],
    ["null object", { c0: null }, /missing\/null commit object/],
    ["null associatedPullRequests", { c0: { associatedPullRequests: null } }, /missing\/null associatedPullRequests/],
    ["non-array nodes", { c0: { associatedPullRequests: { nodes: null } } }, /non-array associatedPullRequests\.nodes/],
  ]) {
    await assert.rejects(
      () =>
        resolveCommitPrNumbers({
          repoSlug: "AFK-surf/zan",
          token: "ghp_test",
          shas: [oneSha],
          strict: true,
          fetchImpl: async () => new Response(JSON.stringify({ data: { repository: repoPayload } }), { status: 200 }),
        }),
      pattern,
      `strict mode must reject ${label}`,
    );
  }

  // End-to-end runCheck with rebase commit lacking (#NNN) in message:
  const { dir, baseSha } = makeTempGitRepo();
  try {
    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/little_zan.cc", "// rebase commit without PR in message\n");
    const macCut = commitAll(dir, "fix(little-zan): open new-tab links in window itself");
    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/zan_remote_gpu_mac.mm", "// mac only\n");
    const macCut2 = commitAll(dir, "perf(mac): eliminate 8ms wake delay");

    const manifestPath = writeManifest(dir, { appVersion: "0.5.9", macCommit: macCut2, winCommit: baseSha });
    const changelogPath = path.join(dir, "CHANGELOG.md");
    fs.writeFileSync(
      changelogPath,
      [
        "# Changelog",
        "",
        "## [0.5.9] - 2026-12-19",
        "",
        "### Added & Improved",
        "- **macOS UI (#823)**: Eliminates 8ms wake delay.",
        "- **Little Zan (#829)**: Opens links inside Little Zan.",
        "",
        "### Engine",
        "- Rebuilt hosts.",
      ].join("\n"),
      "utf8",
    );

    const graphqlFetch = async () =>
      new Response(
        JSON.stringify({
          data: {
            repository: {
              c0: { associatedPullRequests: { nodes: [{ number: 829 }] } },
            },
          },
        }),
        { status: 200 },
      );
    const gqlErrs = [];
    const rcGql = await runCheck(
      {
        repo: dir,
        manifestPath,
        changelogPath,
        head: "HEAD",
        githubRepo: "AFK-surf/zan",
        githubToken: "ghp_mock",
        strictGithub: true,
      },
      { log: () => {}, err: (m) => gqlErrs.push(m), githubActions: false, fetchImpl: graphqlFetch },
    );
    assert.equal(rcGql, 1);
    assert.match(gqlErrs.join("\n"), /\[Rule A\].*#829.*missing from \[win32-x64\]/);
    assert.doesNotMatch(gqlErrs.join("\n"), /#823/);

    // --pr-map resolves offline without calling fetchImpl.
    const prMapFile = path.join(dir, "pr-map.json");
    fs.writeFileSync(prMapFile, JSON.stringify({ [macCut.slice(0, 8)]: [829] }), "utf8");
    const mapErrs = [];
    const rcMap = await runCheck(
      { repo: dir, manifestPath, changelogPath, head: "HEAD", prMap: prMapFile, strictGithub: true, githubToken: "" },
      {
        log: () => {},
        err: (m) => mapErrs.push(m),
        githubActions: false,
        fetchImpl: async () => {
          throw new Error("network must not be called when --pr-map is provided");
        },
      },
    );
    assert.equal(rcMap, 1);
    assert.match(mapErrs.join("\n"), /#829/);

    // --strict-github fails closed on missing token, HTTP 500 (escaped), and GraphQL errors.
    const noTokErrs = [];
    assert.equal(
      await runCheck(
        { repo: dir, manifestPath, changelogPath, head: "HEAD", githubRepo: "AFK-surf/zan", githubToken: "", strictGithub: true },
        { log: () => {}, err: (m) => noTokErrs.push(m), githubActions: false },
      ),
      1,
    );
    assert.match(noTokErrs.join("\n"), /Missing GitHub token/);

    const http500Errs = [];
    assert.equal(
      await runCheck(
        { repo: dir, manifestPath, changelogPath, head: "HEAD", githubRepo: "AFK-surf/zan", githubToken: "tok", strictGithub: true },
        {
          log: () => {},
          err: (m) => http500Errs.push(m),
          githubActions: false,
          fetchImpl: async () => new Response("server\n::error::injected", { status: 500 }),
        },
      ),
      1,
    );
    assert.equal(http500Errs.length, 1);
    assert.ok(!http500Errs[0].includes("\n"), "error output must be single-line escaped");
    assert.match(http500Errs[0], /HTTP 500.*%0A::error::injected/);

    const gqlErrorLogs = [];
    assert.equal(
      await runCheck(
        { repo: dir, manifestPath, changelogPath, head: "HEAD", githubRepo: "AFK-surf/zan", githubToken: "tok", strictGithub: true },
        {
          log: () => {},
          err: (m) => gqlErrorLogs.push(m),
          githubActions: false,
          fetchImpl: async () => new Response(JSON.stringify({ errors: [{ message: "Bad credentials" }] }), { status: 200 }),
        },
      ),
      1,
    );
    assert.match(gqlErrorLogs.join("\n"), /Bad credentials/);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("8. release.yml and ci.yml wire check-changelog-drift.mjs with pull-requests: read, GH_TOKEN, --strict-github, and --version", () => {
  const releaseYml = fs.readFileSync(path.join(rootDir, ".github/workflows/release.yml"), "utf8");
  const ciYml = fs.readFileSync(path.join(rootDir, ".github/workflows/ci.yml"), "utf8");

  const resolveJob = releaseYml.slice(releaseYml.indexOf("\n  resolve-version:\n"), releaseYml.indexOf("\n  test-updater:\n"));
  assert.ok(resolveJob.includes("pull-requests: read"), "resolve-version must grant pull-requests: read");
  assert.ok(resolveJob.includes("fetch-depth: 0"), "resolve-version must checkout full history");
  assert.ok(resolveJob.includes("scripts/release/check-changelog-drift.test.mjs"), "resolve-version must run check-changelog-drift.test.mjs");
  assert.ok(resolveJob.includes("GH_TOKEN: ${{ secrets.GITHUB_TOKEN }}"), "resolve-version must pass GH_TOKEN");
  assert.ok(
    resolveJob.includes('node scripts/release/check-changelog-drift.mjs --fetch --strict-github --version "${{ steps.ver.outputs.version }}"'),
    "resolve-version must run check-changelog-drift.mjs --fetch --strict-github --version",
  );

  const publishJob = releaseYml.slice(releaseYml.indexOf("\n  publish-release:\n"));
  assert.ok(publishJob.includes("pull-requests: read"), "publish-release must grant pull-requests: read");
  const verifyPriorStep = publishJob.slice(
    publishJob.indexOf("      - name: Verify prior release run\n"),
    publishJob.indexOf("      - name: Stage the exact artifacts verified on both desktops\n"),
  );
  assert.ok(verifyPriorStep.includes("GH_TOKEN: ${{ secrets.GITHUB_TOKEN }}"), "publish-release reuse path must pass GH_TOKEN");
  assert.ok(verifyPriorStep.includes("VERSION: ${{ needs.resolve-version.outputs.version }}"), "publish-release reuse path must pass VERSION");
  assert.ok(
    verifyPriorStep.includes('git show "${RUN_SHA}:CHANGELOG.md" > "${RUNNER_TEMP}/reused-CHANGELOG.md"'),
    "publish-release reuse path must extract reused CHANGELOG.md",
  );
  assert.ok(
    verifyPriorStep.includes("node scripts/release/check-changelog-drift.mjs --fetch --strict-github"),
    "publish-release reuse path must run check-changelog-drift.mjs --fetch --strict-github",
  );
  assert.ok(
    verifyPriorStep.includes('--version "${VERSION}"'),
    "publish-release reuse path must pass --version",
  );
  assert.ok(
    verifyPriorStep.includes('--changelog "${RUNNER_TEMP}/reused-CHANGELOG.md"'),
    "publish-release reuse path must pass reused CHANGELOG.md",
  );

  assert.ok(ciYml.includes("scripts/release/check-changelog-drift.mjs"), "ci.yml must syntax-check check-changelog-drift.mjs");
  assert.ok(ciYml.includes("scripts/release/check-changelog-drift.test.mjs"), "ci.yml must run check-changelog-drift.test.mjs");
});

test("9. Real repo v0.5.10 (when full commits + merge-base exist locally) excludes aee9d02d and passes; offline v0.5.9 #829 fixture always runs", async () => {
  let hasFull0510 = false;
  try {
    git(rootDir, ["cat-file", "-e", "aee9d02d^{commit}"]);
    git(rootDir, ["cat-file", "-e", "3a9a2240^{commit}"]);
    git(rootDir, ["cat-file", "-e", "cb40f0f4^{commit}"]);
    const mbMac = git(rootDir, ["merge-base", "3a9a2240", "aee9d02d"]);
    const mbWin = git(rootDir, ["merge-base", "cb40f0f4", "aee9d02d"]);
    hasFull0510 = Boolean(mbMac && mbWin);
  } catch {
    hasFull0510 = false;
  }
  if (hasFull0510) {
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-0510-check-"));
    try {
      const manifestPath = path.join(tmp, "engine-manifest.json");
      const changelogPath = path.join(tmp, "CHANGELOG.md");
      fs.writeFileSync(manifestPath, git(rootDir, ["show", "aee9d02d:engine-manifest.json"]), "utf8");
      fs.writeFileSync(changelogPath, git(rootDir, ["show", "aee9d02d:CHANGELOG.md"]), "utf8");

      const collected = collectUnbuiltCommits(rootDir, JSON.parse(fs.readFileSync(manifestPath, "utf8")), "aee9d02d");
      assert.equal(
        collected.unbuiltCommits.some((c) => c.sha.startsWith("aee9d02d")),
        false,
        "host-landing commit aee9d02d must not be listed as unbuilt",
      );

      const logs = [];
      const errs = [];
      const rc = await runCheck(
        { repo: rootDir, manifestPath, changelogPath, head: "aee9d02d", githubToken: "" },
        { log: (m) => logs.push(m), err: (m) => errs.push(m), githubActions: false },
      );
      assert.equal(rc, 0, errs.join("\n"));
      assert.match(logs.join("\n"), /version=0\.5\.10.*violations=0/);
    } finally {
      fs.rmSync(tmp, { recursive: true, force: true });
    }
  }

  // Deterministic offline v0.5.9 incident fixture: darwin-arm64 built after #829, win32-x64 built before #829.
  const { dir, baseSha } = makeTempGitRepo();
  try {
    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/zan_little_zan.cc", "// #829\n");
    const macCut = commitAll(dir, "fix(little-zan): open new-tab and new-window links in the window itself (#829)");
    const manifestPath = writeManifest(dir, { appVersion: "0.5.9", macCommit: macCut, winCommit: baseSha });
    const changelogPath = path.join(dir, "CHANGELOG.md");
    fs.writeFileSync(
      changelogPath,
      [
        "# Changelog",
        "",
        "## [0.5.9] - 2026-12-19",
        "",
        "### Added & Improved",
        "- **Little Zan (#829)**: Opens new-tab and new-window links inside the Little Zan window itself.",
        "",
        "### Engine",
        "- Rebuilt hosts.",
      ].join("\n"),
      "utf8",
    );
    const collected = collectUnbuiltCommits(dir, JSON.parse(fs.readFileSync(manifestPath, "utf8")), "HEAD");
    const section = parseChangelogVersionSection(fs.readFileSync(changelogPath, "utf8"), "0.5.9");
    const violations = evaluateChangelogDrift({ unbuiltCommits: collected.unbuiltCommits, section });
    assert.equal(violations.length, 1);
    assert.equal(violations[0].rule, "A");
    assert.deepEqual(violations[0].missingPlatforms, ["win32-x64"]);
    assert.deepEqual(violations[0].prNumbers, ["829"]);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("CLI subprocess returns exit codes 0 (pass), 1 (drift violation), and 2 (bad usage) with --json and --pr-map", async () => {
  const { dir, baseSha } = makeTempGitRepo();
  const runCli = (args) =>
    new Promise((resolve, reject) => {
      const child = spawn(process.execPath, [scriptPath, ...args], {
        stdio: ["ignore", "pipe", "pipe"],
        env: { ...process.env, GH_TOKEN: "", GITHUB_TOKEN: "" },
      });
      let stdout = "";
      let stderr = "";
      child.stdout.on("data", (d) => { stdout += d; });
      child.stderr.on("data", (d) => { stderr += d; });
      child.on("error", reject);
      child.on("close", (status) => resolve({ status, stdout, stderr }));
    });
  try {
    writeRel(dir, "engine/overlay/chrome/browser/ui/zan/foo.cc", "// drift\n");
    const sha = commitAll(dir, "fix(engine): unbuilt rebase commit");
    const manifestPath = writeManifest(dir, { macCommit: baseSha, winCommit: baseSha });
    const changelogPath = path.join(dir, "CHANGELOG.md");

    const r0 = await runCli(["--repo", dir, "--manifest", manifestPath, "--changelog", changelogPath, "--json"]);
    assert.equal(r0.status, 0, `${r0.stdout}\n${r0.stderr}`);
    const parsed0 = JSON.parse(r0.stdout);
    assert.equal(parsed0.ok, true);
    assert.equal(parsed0.unbuiltCommits.length, 1);

    fs.writeFileSync(
      changelogPath,
      "# Changelog\n\n## [0.6.0] - 2026-12-20\n\n### Added & Improved\n- Shipped #999.\n\n### Engine\n- Reused.\n",
      "utf8",
    );
    const r1 = await runCli([
      "--repo",
      dir,
      "--manifest",
      manifestPath,
      "--changelog",
      changelogPath,
      "--pr-map",
      JSON.stringify({ [sha.slice(0, 8)]: [999] }),
      "--json",
    ]);
    assert.equal(r1.status, 1, `${r1.stdout}\n${r1.stderr}`);
    const parsed1 = JSON.parse(r1.stdout);
    assert.equal(parsed1.ok, false);
    assert.equal(parsed1.violations.length, 1);

    const r2 = await runCli(["--unknown-flag"]);
    assert.equal(r2.status, 2);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});
