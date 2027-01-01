import assert from "node:assert/strict";
import crypto from "node:crypto";
import { execFileSync, spawnSync } from "node:child_process";
import { EventEmitter } from "node:events";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { after, describe, it } from "node:test";
import { recordFor } from "../../engine/scripts/engine-build-id.mjs";
import {
  PR_REDLINE_WORKFLOW_NAME,
  buildReleaseDispatchArgs,
  classifyOpenPrs,
  classifyPrepPrBlockerComments,
  classifyPriorityIssues,
  classifyReleaseBlockerIssues,
  defaultRunAsync,
  discoverBaselines,
  evaluatePublishReleaseGate,
  findPrepPrForVersion,
  formatEngineFreeze,
  formatOwnerDisclosureSummary,
  isPrepPrForVersion,
  isVersionCutFreeze,
  main,
  parseCliArgs,
  parseEngineFreeze,
  parseWaiverEntries,
  rerunFreezeBlockedRedlines,
  runCutHosts,
  runPlan,
  runPrepare,
  runPublish,
  selectFailedRedlineRuns,
  updateEngineFreezeAllowlist,
  verifyRemoteObjectIntegrity,
} from "./release-cut.mjs";

const CHROMIUM_COMMIT = "d5259508ce2741a8a95a777bc5322901f84ffbf2";
const CHROMIUM_VERSION = "159.0.8154.113";
const TEST_PION_REV = "322fddc5850d04ce386855af109b3a73e475ea32";
const SHA_MAC_1 = "1".repeat(64);
const SHA_WIN_1 = "2".repeat(64);
const SHA_MAC_2 = "3".repeat(64);
const SHA_WIN_2 = "4".repeat(64);
const TREE_MAC = "a".repeat(64);
const TREE_WIN = "b".repeat(64);

const sha256Of = (buf) => crypto.createHash("sha256").update(buf).digest("hex");
const git = (repo, args) => execFileSync("git", ["-C", repo, ...args], { encoding: "utf8", stdio: ["ignore", "pipe", "pipe"] }).trim();
const writeFile = (repo, rel, content) => {
  const full = path.join(repo, rel);
  fs.mkdirSync(path.dirname(full), { recursive: true });
  fs.writeFileSync(full, content, "utf8");
};
const encodeContentsManifest = (obj) => JSON.stringify({ encoding: "base64", content: Buffer.from(JSON.stringify(obj), "utf8").toString("base64") });
const graphqlPrsResponse = (prs, { hasNextPage = false, endCursor = null } = {}) => JSON.stringify({
  data: {
    repository: {
      pullRequests: {
        pageInfo: { hasNextPage, endCursor },
        nodes: prs.map((p) => ({
          number: p.number, title: p.title, headRefName: p.headRefName || "feat/x", isDraft: Boolean(p.isDraft),
          files: { pageInfo: { hasNextPage: Boolean(p.filesTruncated) }, nodes: (p.files || []).map((f) => ({ path: typeof f === "string" ? f : f.path })) },
        })),
      },
    },
  },
});

function createFixtureRepo({ driftMode = "none" } = {}) {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-release-cut-test-"));
  const repo = path.join(tmp, "repo");
  fs.mkdirSync(repo, { recursive: true });
  git(repo, ["init", "-q", "-b", "main"]);
  git(repo, ["config", "user.name", "Test User"]);
  git(repo, ["config", "user.email", "test@example.com"]);
  git(repo, ["remote", "add", "origin", "https://github.com/AFK-surf/zan.git"]);

  writeFile(repo, "engine/VERSION", `${CHROMIUM_VERSION}\n`);
  writeFile(repo, "ui/deps.env", `PION_REV=${TEST_PION_REV}\n`);
  writeFile(repo, "engine/gn/common.gn", "is_debug = false\n");
  writeFile(repo, "engine/gn/mac.gn", 'target_cpu = "arm64"\n');
  writeFile(repo, "engine/gn/win.gn", 'target_cpu = "x64"\n');
  writeFile(repo, "engine/overlay/chrome/browser/ui/zan/stub.cc", "// v1\n");
  writeFile(repo, "engine/patches/manifest.json", JSON.stringify({ upstreamPatches: [], overlay: {} }, null, 2));
  writeFile(repo, "engine/scripts/gen-args.mjs", "// stub\n");
  writeFile(repo, "engine/scripts/patch-manifest.mjs", "// stub\n");
  writeFile(repo, "engine/scripts/verify-child-probe-binding.mjs", "// stub\n");
  writeFile(repo, "engine/gcp/win-release.json", JSON.stringify({
    project: "afk-internal", region: "us-central1", zone: "us-central1-a",
    vpc: "zan-vpc", subnet: "zan-subnet", router: "zan-router", nat: "zan-nat",
    gcsBucket: "zan-bucket", gcsPrefix: "win-builds", workerServiceAccount: "worker@afk-internal.iam.gserviceaccount.com",
    snapshot: "zan-warm-snap", diskType: "pd-ssd", machineTypes: ["n2-standard-16"],
    chromiumVersion: CHROMIUM_VERSION, chromiumCommit: CHROMIUM_COMMIT,
  }, null, 2));
  writeFile(repo, "CHANGELOG.md", "# Changelog\n\n## [0.5.14] - 2026-12-21\n\n### UI\n- Polish sidebar spacing (#960)\n\n### Engine\n- Rebuilt hosts.\n");
  writeFile(repo, "site/public/changelog/index.html", '<!doctype html><html><body><article class="cl-entry" id="v0.5.14"></article></body></html>\n');
  const baseManifest = {
    appVersion: "0.5.13", engineVersion: `0.5.13-m${CHROMIUM_VERSION}`,
    chromiumVersion: CHROMIUM_VERSION, chromiumCommit: CHROMIUM_COMMIT, r2BaseUrl: "https://engine.zan.bz", artifacts: {},
  };
  writeFile(repo, "engine-manifest.json", JSON.stringify(baseManifest, null, 2));
  git(repo, ["add", "."]);
  git(repo, ["commit", "-q", "-m", "seed"]);
  const baseSha = git(repo, ["rev-parse", "HEAD"]);

  baseManifest.artifacts = {
    "darwin-arm64": {
      platform: "darwin-arm64", url: `0.5.13-m${CHROMIUM_VERSION}/zan-engine-0.5.13-m${CHROMIUM_VERSION}-darwin-arm64.tar.gz`,
      sha256: SHA_MAC_1, size: 1000, treeSha256: TREE_MAC, symbolsUrl: "",
      build: recordFor(repo, baseSha, "darwin-arm64", SHA_MAC_1, "receipt", "default"), deltas: [],
    },
    "win32-x64": {
      platform: "win32-x64", url: `0.5.13-m${CHROMIUM_VERSION}/zan-engine-0.5.13-m${CHROMIUM_VERSION}-win32-x64.zip`,
      sha256: SHA_WIN_1, size: 2000, treeSha256: TREE_WIN, symbolsUrl: "",
      build: recordFor(repo, baseSha, "win32-x64", SHA_WIN_1, "receipt", "default"), deltas: [],
    },
  };
  writeFile(repo, "engine-manifest.json", JSON.stringify(baseManifest, null, 2));
  git(repo, ["add", "engine-manifest.json"]);
  git(repo, ["commit", "-q", "-m", "chore(release): pin 0.5.13 hosts"]);

  if (driftMode === "both") {
    writeFile(repo, "engine/overlay/chrome/browser/ui/zan/stub.cc", "// v2 engine change\n");
    git(repo, ["add", "engine/overlay/chrome/browser/ui/zan/stub.cc"]);
    git(repo, ["commit", "-q", "-m", "fix(engine): update overlay (#961)"]);
  } else if (driftMode === "win-only") {
    writeFile(repo, "engine/gn/win.gn", 'target_cpu = "x64"\n# win tweak\n');
    git(repo, ["add", "engine/gn/win.gn"]);
    git(repo, ["commit", "-q", "-m", "fix(engine): tweak win gn (#962)"]);
  }
  const headSha = git(repo, ["rev-parse", "HEAD"]);
  git(repo, ["update-ref", "refs/remotes/origin/main", headSha]);
  return { tmp, repo, headSha, cleanup: () => fs.rmSync(tmp, { recursive: true, force: true }) };
}

// Shared read-only baseline repos for non-mutating test matrices (mutating tests call createFixtureRepo directly).
const sharedFx = {
  none: createFixtureRepo({ driftMode: "none" }),
  both: createFixtureRepo({ driftMode: "both" }),
  winOnly: createFixtureRepo({ driftMode: "win-only" }),
};
const testPioncTmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-release-cut-pionc-"));
const testPioncBin = path.join(testPioncTmp, process.platform === "win32" ? "pionc.exe" : "pionc2");
fs.writeFileSync(testPioncBin, "#!/bin/sh\nexit 0\n", { mode: 0o755 });
after(() => {
  for (const fx of Object.values(sharedFx)) fx.cleanup();
  fs.rmSync(testPioncTmp, { recursive: true, force: true });
});

async function withTmp(fn) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-rc-case-"));
  try { return await fn(dir); } finally { fs.rmSync(dir, { recursive: true, force: true }); }
}

const validEnv = { CLOUDFLARE_ACCOUNT_ID: "acct-test", ZAN_ENGINE_CF_API_TOKEN: "tok-test", PIONC: testPioncBin };
const plentyDisk = () => 80 * 1024 ** 3;
const resp = (status, len = null) => ({
  status,
  headers: { get: (k) => (k.toLowerCase() === "content-length" && len !== null ? String(len) : null) },
  body: { cancel: async () => {} },
});
const head200 = async () => resp(200, 123456);
const head404 = async () => resp(404);
const makeStatefulHead = (uploaded) => async (url) => (uploaded.has(url) ? resp(200, uploaded.get(url)) : resp(404));
const mockR2Fetch = (objectsByUrl) => async (url, init = {}) => {
  const entry = objectsByUrl.get(url);
  if (!entry) return resp(404);
  if (init.method === "HEAD") return resp(200, entry.length);
  return { status: 200, arrayBuffer: async () => entry };
};
const prepareStubRun = (remoteMainSha) => (cmd, args) => (cmd === "git" && args.includes("ls-remote") ? `${remoteMainSha}\trefs/heads/main\n` : "");

function makeSnippet(repo, commit, platform, version, sha256, treeSha256, gnProfile = "default") {
  const engineVersion = `${version}-m${CHROMIUM_VERSION}`;
  const ext = platform === "darwin-arm64" ? "tar.gz" : "zip";
  return {
    platform, url: `${engineVersion}/zan-engine-${engineVersion}-${platform}.${ext}`,
    sha256, size: 123456, treeSha256, symbolsUrl: "",
    build: recordFor(repo, commit, platform, sha256, "receipt", gnProfile), deltas: [],
  };
}

function gcloudAuthHandler(account = "operator@example.com", cfg = {}) {
  return (cmd, args) => {
    if (cmd !== "gcloud") return null;
    if (args[0] === "config" && args[1] === "list") {
      return JSON.stringify({
        core: { account: cfg.coreAccount ?? account ?? "" },
        auth: {
          credential_file_override: cfg.credentialFileOverride ?? "",
          impersonate_service_account: cfg.impersonate ?? "",
          access_token_file: cfg.accessTokenFile ?? "",
        },
      });
    }
    if (args[0] === "auth" && args[1] === "list") return JSON.stringify(account ? [{ account, status: "ACTIVE" }] : []);
    if (args[0] === "auth" && args[1] === "print-access-token") {
      if (cfg.tokenExpired) {
        const err = new Error("ERROR: (gcloud.auth.print-access-token) Reauthentication failed. secret-token-SHOULD-NOT-LEAK");
        err.stdout = "ya29.secret-token-SHOULD-NOT-LEAK";
        throw err;
      }
      return "ya29.mock-access-token\n";
    }
    return null;
  };
}

function makeGitRunner(fx, handler) {
  return (cmd, args, opts) => {
    if (cmd === "git") {
      if (args.includes("ls-remote")) return `${fx.headSha}\trefs/heads/main\n`;
      return execFileSync(cmd, args, { encoding: "utf8", ...opts, env: { ...process.env, ...opts?.env, PATH: process.env.PATH } });
    }
    return handler(cmd, args, opts);
  };
}

function makeCutStub(fx, {
  uploaded = new Map(),
  version = "0.5.14",
  macProfile = "default",
  winProfile = "default",
  disks = [],
  onGh, onGcloud, onMacBuild, onUpload, onWinBuild, onCleanup, onWrangler,
} = {}) {
  const auth = gcloudAuthHandler("operator@example.com");
  return makeGitRunner(fx, (cmd, args, opts) => {
    if (cmd === "gh") {
      if (onGh) { const r = onGh(args, opts); if (r !== undefined) return r; }
      if (args[1] === "graphql") return graphqlPrsResponse([]);
      if (args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
      if (args[0] === "variable") return "";
    }
    if (cmd === "gcloud") {
      if (onGcloud) { const r = onGcloud(args, opts); if (r !== undefined) return r; }
      const a = auth(cmd, args);
      if (a !== null) return a;
      if (args[0] === "compute" && args[2] === "list") return args[1] === "disks" ? disks.join("\n") : "";
    }
    if (cmd === process.execPath && args[0]?.endsWith("build-mac-host.mjs")) {
      if (onMacBuild) return onMacBuild(args, opts);
      const out = args[args.indexOf("--manifest-out") + 1];
      fs.writeFileSync(out, JSON.stringify(makeSnippet(fx.repo, fx.headSha, "darwin-arm64", version, SHA_MAC_2, TREE_MAC, macProfile)));
      return "";
    }
    if (cmd === process.execPath && args[0]?.endsWith("upload-engine-r2.mjs")) {
      if (onUpload) return onUpload(args, opts);
      for (let i = 0; i < args.length; i++) {
        if (args[i] === "--file" && args[i + 1]) {
          const r2Key = args[i + 1].slice(args[i + 1].lastIndexOf(":") + 1);
          uploaded.set(`https://engine.zan.bz/${r2Key}`, 123456);
        }
      }
      return "[]";
    }
    if (cmd === process.execPath && args[0]?.endsWith("gcp-win-release.mjs")) {
      if (args.includes("--cleanup")) return onCleanup ? onCleanup(args, opts) : "";
      if (onWinBuild) return onWinBuild(args, opts);
      const stageDir = args[args.indexOf("--out-dir") + 1];
      const snip = makeSnippet(fx.repo, fx.headSha, "win32-x64", version, SHA_WIN_2, TREE_WIN, winProfile);
      uploaded.set(`https://engine.zan.bz/${snip.url}`, snip.size);
      fs.writeFileSync(path.join(stageDir, "win32-x64.manifest.json"), JSON.stringify(snip));
      return "";
    }
    if (cmd === process.execPath && args[0]?.endsWith("check-changelog-drift.mjs")) {
      return execFileSync(cmd, args, { encoding: "utf8", ...opts });
    }
    if (cmd === "/fake/bin/wrangler" && onWrangler) return onWrangler(args, opts);
    throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
  });
}

function makeFakeChild(onStart, onKill = () => true) {
  return () => {
    const child = new EventEmitter();
    child.stdout = new EventEmitter();
    child.stderr = new EventEmitter();
    child.kill = (sig) => onKill(child, sig);
    queueMicrotask(() => onStart(child));
    return child;
  };
}

const VALID_TEST_ED25519_SIG_B64 = Buffer.alloc(64, 0x42).toString("base64");

function makeLiveLatestFetch(engineVersion = `0.5.14-m${CHROMIUM_VERSION}`) {
  return async () => new Response(JSON.stringify({
    schemaVersion: 1,
    signed: Buffer.from(JSON.stringify({ schemaVersion: 1, version: "0.5.14", engineVersion }), "utf8").toString("base64"),
    sigs: [{ keyId: "zan-rel-2026-01", sig: VALID_TEST_ED25519_SIG_B64 }],
  }), { status: 200 });
}

function makePublishRunner({
  runId = 999001, workflowPath = ".github/workflows/release.yml", headRepo = "AFK-surf/zan",
  attempt = 2, artifactAttempt = 2, includeUpdaterJob = true, includePublishJob = true,
  publishConclusion = "skipped", macNotarized = true, signed = true, tagExists = false,
  version = "0.5.14", engineVersion, tokenExpired = false, revokeFails = false, ghCalls = [], gcloudCalls = [],
  openIssues = [], prepPrs, prepPrComments = [], prByNumber,
  failIssuesApi = false, failPrListApi = false, failCommentsApi = false,
  extendedSmokeRun = null, extendedSmokeJobs = null,
} = {}) {
  const effectiveEngineVersion = engineVersion || `${version}-m${CHROMIUM_VERSION}`;
  const defaultPrepPr = {
    number: 1339,
    title: `chore(release): prepare Zan ${version}`,
    state: "MERGED",
    headRefName: `release/${version}`,
    url: "https://github.com/AFK-surf/zan/pull/1339",
  };
  const effectivePrepPrs = prepPrs === undefined ? [defaultPrepPr] : prepPrs;
  const prLookup = new Map(effectivePrepPrs.map((pr) => [String(pr.number), pr]));
  if (prByNumber) {
    for (const [k, v] of Object.entries(prByNumber)) prLookup.set(String(k), v);
  }
  const macSteps = [
    "Import AFK Developer ID signing keychain", "Build and sign Zan.app", "Notarize Zan.app",
    "Staple Zan.app and build Zan.dmg", "Notarize Zan.dmg", "Staple and verify Zan.dmg",
  ].map((name) => ({ name, conclusion: "success" }));
  return (cmd, args) => {
    if (cmd === "gh") {
      ghCalls.push(args);
      if (args[0] === "api" && args[1].endsWith(`/runs/${runId}`)) {
        return JSON.stringify({
          id: runId, path: workflowPath, head_branch: "main",
          head_sha: "abcdef1234567890abcdef1234567890abcdef12", event: "workflow_dispatch",
          status: "completed", conclusion: "success",
          ...(attempt !== null ? { run_attempt: attempt } : {}),
          ...(headRepo ? { head_repository: { full_name: headRepo } } : {}),
        });
      }
      if (args[0] === "api" && args[1].includes(`/runs/${runId}/attempts/${attempt}/jobs`)) {
        return JSON.stringify({
          jobs: [
            ...(includeUpdaterJob ? [{ name: "Test Pion Updater & R2 Proxy", conclusion: "success", steps: [] }] : []),
            { name: "macOS arm64 (Native GPU UI + DMG + AFK Signing)", conclusion: "success", steps: macNotarized ? macSteps : macSteps.slice(4) },
            { name: "Windows x64 (Native GPU UI + Installer + Portable Zip)", conclusion: "success", steps: signed ? [{ name: "Verify Authenticode signatures of Setup.exe and the installed files", conclusion: "success" }] : [] },
            ...(includePublishJob ? [{ name: "Tag & Publish R2 Incremental Feed", conclusion: publishConclusion, steps: [] }] : []),
          ],
        });
      }
      if (args[0] === "api" && args[1].includes(`/runs/${runId}/artifacts`)) {
        return JSON.stringify({
          artifacts: [
            { name: `zan-release-darwin-arm64-attempt-${artifactAttempt}`, size_in_bytes: 150000000, digest: `sha256:${SHA_MAC_2}`, expired: false },
            { name: `zan-release-win32-x64-attempt-${artifactAttempt}`, size_in_bytes: 200000000, digest: `sha256:${SHA_WIN_2}`, expired: false },
          ],
        });
      }
      if (extendedSmokeRun && args[0] === "api" && args[1].endsWith(`/runs/${extendedSmokeRun.id}`)) {
        return JSON.stringify(extendedSmokeRun);
      }
      if (extendedSmokeRun && extendedSmokeJobs && args[0] === "api" && args[1].includes(`/runs/${extendedSmokeRun.id}/`) && args[1].includes("/jobs")) {
        return JSON.stringify({ total_count: extendedSmokeJobs.length, jobs: extendedSmokeJobs });
      }
      if (args[0] === "api" && args[1].includes("contents/engine-manifest.json")) return encodeContentsManifest({ appVersion: version, engineVersion: effectiveEngineVersion });
      if (args[0] === "api" && args[1].includes(`/git/ref/tags/v${version}`)) {
        if (tagExists) {
          return JSON.stringify({
            ref: `refs/tags/v${version}`,
            object: { sha: tagExists === "same" ? "abcdef1234567890abcdef1234567890abcdef12" : "9".repeat(40) },
          });
        }
        throw Object.assign(new Error("HTTP 404: Not Found"), { stderr: "Not Found" });
      }
      if (args[0] === "issue" && args[1] === "list") {
        if (failIssuesApi) throw new Error("gh issue list HTTP 500");
        return JSON.stringify(openIssues);
      }
      if (args[0] === "pr" && args[1] === "list") {
        if (failPrListApi) throw new Error("gh pr list HTTP 502");
        return JSON.stringify(effectivePrepPrs);
      }
      if (args[0] === "api" && /\/pulls\/(\d+)$/.test(args[1] || "")) {
        const prNum = args[1].match(/\/pulls\/(\d+)$/)[1];
        const pr = prLookup.get(prNum);
        if (!pr) throw Object.assign(new Error("HTTP 404: Not Found"), { stderr: "Not Found" });
        const hasState = Object.prototype.hasOwnProperty.call(pr, "state");
        const isStringState = typeof pr.state === "string";
        const upperState = isStringState ? pr.state.toUpperCase() : "";
        const payload = {
          number: pr.number,
          title: pr.title,
          head: { ref: pr.headRefName || pr.head?.ref || "" },
          html_url: pr.url || pr.html_url || "",
        };
        if (hasState) {
          payload.state = upperState === "MERGED" ? "closed" : (isStringState ? pr.state.toLowerCase() : pr.state);
        }
        const hasMerged = Object.prototype.hasOwnProperty.call(pr, "merged");
        const hasMergedAt = Object.prototype.hasOwnProperty.call(pr, "merged_at");
        const hasCamelMergedAt = Object.prototype.hasOwnProperty.call(pr, "mergedAt");
        if (hasMerged) {
          payload.merged = pr.merged;
        } else if (upperState === "MERGED") {
          payload.merged = true;
        } else if (!hasMergedAt && !hasCamelMergedAt && (upperState === "CLOSED" || upperState === "OPEN")) {
          payload.merged = false;
        }
        if (hasMergedAt) {
          payload.merged_at = pr.merged_at;
        } else if (hasCamelMergedAt) {
          payload.mergedAt = pr.mergedAt;
        } else if (payload.merged === true) {
          payload.merged_at = "2026-12-26T22:00:00Z";
        } else if (upperState === "CLOSED" || upperState === "OPEN") {
          payload.merged_at = null;
        }
        return JSON.stringify(payload);
      }
      if (args[0] === "api" && /\/issues\/\d+\/comments(?:\?|$)/.test(args[1] || "")) {
        if (failCommentsApi) throw new Error("gh api comments HTTP 503");
        return JSON.stringify(prepPrComments);
      }
      return "";
    }
    if (cmd === "gcloud") {
      gcloudCalls.push(args);
      if (args[0] === "auth" && args[1] === "revoke") {
        if (revokeFails) throw new Error("revoke network error");
        return "";
      }
      const a = gcloudAuthHandler("operator@example.com", { tokenExpired })(cmd, args);
      if (a !== null) return a;
    }
    throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
  };
}

describe("release-cut plan", () => {
  it("classifies UI-only/Full-Host/Blocked channels, paginated PRs, and open [P0]/[P1] issues (fail-closed on truncation)", async () => {
    let pageCalls = 0;
    const mockIssues = [
      { number: 205, title: "[P1] Sidebar scroll jitter", labels: [], url: "https://github.com/AFK-surf/zan/issues/205" },
      { number: 201, title: "[P0] Startup crash on Win11", labels: [{ name: "bug" }], url: "https://github.com/AFK-surf/zan/issues/201" },
      { number: 203, title: "Updater retry fails", labels: [{ name: "P0" }], url: "https://github.com/AFK-surf/zan/issues/203" },
      { number: 204, title: "Theme polish", labels: [{ name: "priority:P1" }], url: "https://github.com/AFK-surf/zan/issues/204" },
      { number: 202, title: "[P2] Minor typo in docs", labels: [{ name: "docs" }], url: "https://github.com/AFK-surf/zan/issues/202" },
    ];
    const run = (cmd, args) => {
      if (cmd === "gh" && args[0] === "api" && args[1] === "graphql") {
        pageCalls++;
        if (pageCalls === 1) {
          return graphqlPrsResponse([
            { number: 970, title: "fix(engine): tweak overlay", files: ["engine/overlay/chrome/browser/ui/zan/stub.cc"] },
            { number: 971, title: "fix(updater): handle retry", files: ["updater/pion/src/main.pion"] },
          ], { hasNextPage: true, endCursor: "cursor-2" });
        }
        return graphqlPrsResponse([
          { number: 972, title: "fix: avoid crash on close", files: ["ui/packages/zan_shell/src/tab.pion"] },
          { number: 973, title: "style(sidebar): tighten padding", files: ["ui/packages/zan_shell/src/sidebar.pion"] },
        ]);
      }
      if (cmd === "gh" && args[0] === "issue" && args[1] === "list") return JSON.stringify(mockIssues);
      throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
    };

    const uiPlan = await runPlan({ repo: sharedFx.none.repo }, { run });
    assert.equal(pageCalls, 2);
    assert.equal(uiPlan.channel, "UI-only");
    assert.deepEqual(uiPlan.prs.blocks_freeze.map((p) => p.number), [970]);
    assert.deepEqual(uiPlan.prs.release_critical.map((p) => p.number), [971, 972]);
    assert.deepEqual(uiPlan.prs.parallel_safe.map((p) => p.number), [973]);
    assert.deepEqual(uiPlan.openPriorityIssues.p0.map((i) => i.number), [201, 203]);
    assert.deepEqual(uiPlan.openPriorityIssues.p1.map((i) => i.number), [204, 205]);

    const lines = [];
    pageCalls = 0;
    await main(["plan", "--repo", sharedFx.none.repo], { run, log: (s) => lines.push(s) });
    assert.match(lines.join("\n"), /Open P0\/P1 issues: P0=2, P1=2[\s\S]*\[P0\] #201/);
    assert.doesNotMatch(lines.join("\n"), /#202/);

    // Full-Host channel + truncated PR & truncated issue lists fail closed
    const emptyGh = (cmd, args) => (args[1] === "graphql" ? graphqlPrsResponse([]) : "[]");
    const fullPlan = await runPlan({ repo: sharedFx.both.repo }, { run: emptyGh });
    assert.equal(fullPlan.channel, "Full-Host");
    assert.deepEqual(fullPlan.driftedPlatforms, ["darwin-arm64", "win32-x64"]);
    await assert.rejects(() => runPlan({ repo: sharedFx.both.repo }, { run: () => graphqlPrsResponse([{ number: 999, title: "big", files: ["a"], filesTruncated: true }]) }), /truncated/);
    const fullIssuePage = JSON.stringify(Array.from({ length: 200 }, (_, i) => ({ number: i + 1, title: `issue ${i + 1}`, labels: [] })));
    await assert.rejects(() => runPlan({ repo: sharedFx.none.repo }, { run: (c, a) => (a[1] === "graphql" ? graphqlPrsResponse([]) : fullIssuePage) }), /truncated/);

    // Blocked channel when build record is invalid even with 0 drift
    const fxBad = createFixtureRepo({ driftMode: "none" });
    try {
      const mPath = path.join(fxBad.repo, "engine-manifest.json");
      const m = JSON.parse(fs.readFileSync(mPath, "utf8"));
      m.artifacts["darwin-arm64"].build.artifactSha256 = "f".repeat(64);
      fs.writeFileSync(mPath, JSON.stringify(m, null, 2));
      const blocked = await runPlan({ repo: fxBad.repo }, { run: emptyGh });
      assert.equal(blocked.channel, "Blocked");
      assert.deepEqual(blocked.blockedPlatforms, ["darwin-arm64"]);
    } finally {
      fxBad.cleanup();
    }

    // Pure classifiers
    const buckets = classifyOpenPrs([
      { number: 1, title: "ci: tune release workflow", files: [{ path: ".github/workflows/release.yml" }] },
      { number: 2, title: "docs: clarify", files: [{ path: "README.md" }] },
    ]);
    assert.deepEqual(buckets.release_critical.map((p) => p.number), [1]);
    assert.deepEqual(buckets.parallel_safe.map((p) => p.number), [2]);
    assert.throws(() => classifyOpenPrs([{ number: 3, title: "no files" }]), /missing files list/);
    assert.deepEqual(classifyPriorityIssues([
      { number: 10, title: "[p0] lowercase", labels: [] },
      { number: 11, title: "label wins", labels: ["P1"] },
      { number: 12, title: "normal", labels: ["enhancement"] },
    ]).total, 2);
  });
});

describe("release-cut cut-hosts", () => {
  it("preflight guards: disk floor, gcloud auth/token/overrides, invalid build record, Mac HEAD 200 on win-only drift, PIONC missing, value flags", async () => {
    const fx = sharedFx.both;
    await withTmp(async (tmp) => {
      const outDir = path.join(tmp, "out");
      const noopGit = makeGitRunner(fx, () => "");
      await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir, minFreeGib: 10 }, { run: noopGit, getFreeBytes: plentyDisk, env: validEnv }), /must be >= 40 GiB/);
      await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir }, { run: noopGit, getFreeBytes: () => 25 * 1024 ** 3, env: validEnv }), /Insufficient free disk space.*25\.0 GiB/);

      // gcloud credential override env vars, config overrides, core.account mismatch, service account, expired OAuth token (no leak)
      for (const badEnv of [{ GOOGLE_APPLICATION_CREDENTIALS: "/tmp/sa.json" }, { CLOUDSDK_AUTH_ACCESS_TOKEN: "ya29.secret" }, { CLOUDSDK_AUTH_ACCESS_TOKEN_FILE: "/tmp/tok" }]) {
        await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir }, {
          run: makeGitRunner(fx, (c, a) => (c === "gh" && a[1] === "graphql" ? graphqlPrsResponse([]) : gcloudAuthHandler("")(c, a) ?? "")),
          getFreeBytes: plentyDisk, env: { ...validEnv, ...badEnv },
        }), /Refusing gcloud credential override env var/);
      }
      for (const [acct, cfg, re] of [
        ["operator@example.com", { credentialFileOverride: "/tmp/cred.json" }, /auth\.credential_file_override/],
        ["operator@example.com", { coreAccount: "other@example.com" }, /core\.account.*does not match/],
        ["bot@afk-internal.iam.gserviceaccount.com", {}, /Refusing non-human gcloud identity/],
        ["operator@example.com", { tokenExpired: true }, /gcloud auth login/i],
      ]) {
        await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir, dryRun: Boolean(cfg.tokenExpired) }, {
          run: makeGitRunner(fx, (c, a) => (c === "gh" && a[1] === "graphql" ? graphqlPrsResponse([]) : gcloudAuthHandler(acct, cfg)(c, a) ?? "")),
          getFreeBytes: plentyDisk, env: validEnv,
        }), (err) => re.test(err.message) && !/SHOULD-NOT-LEAK|ya29\./.test(err.message));
      }

      // Invalid/unrecorded build record blocks before any gh or GCP call
      const fxBad = createFixtureRepo({ driftMode: "none" });
      try {
        const mPath = path.join(fxBad.repo, "engine-manifest.json");
        const m = JSON.parse(fs.readFileSync(mPath, "utf8"));
        delete m.artifacts["win32-x64"].build;
        fs.writeFileSync(mPath, JSON.stringify(m, null, 2));
        git(fxBad.repo, ["add", "engine-manifest.json"]);
        git(fxBad.repo, ["commit", "-q", "-m", "drop win build"]);
        fxBad.headSha = git(fxBad.repo, ["rev-parse", "HEAD"]);
        git(fxBad.repo, ["update-ref", "refs/remotes/origin/main", fxBad.headSha]);
        let ghCalled = false;
        await assert.rejects(() => runCutHosts({ repo: fxBad.repo, version: "0.5.14", outDir }, {
          run: makeGitRunner(fxBad, () => { ghCalled = true; return ""; }), getFreeBytes: plentyDisk, env: validEnv,
        }), /invalid\/unrecorded build record\(s\) for win32-x64/);
        assert.equal(ghCalled, false);
      } finally { fxBad.cleanup(); }

      // Mac HEAD 200 liveness check before GCP on win-only drift
      let winStarted = false;
      const headUrls = [];
      await assert.rejects(() => runCutHosts({ repo: sharedFx.winOnly.repo, version: "0.5.14", outDir }, {
        run: makeCutStub(sharedFx.winOnly, { onWinBuild: () => { winStarted = true; return ""; } }),
        getFreeBytes: plentyDisk, env: validEnv, fetchImpl: async (u) => { headUrls.push(u); return resp(404); },
      }), /R2 HEAD liveness check failed.*darwin-arm64/);
      assert.equal(winStarted, false);
      assert.ok(headUrls.some((u) => u.includes("0.5.13-m") && u.includes("darwin-arm64")));

      // Missing PIONC fails preflight in both dry-run and real run before any build/lock
      const emptyHome = path.join(tmp, "empty-home");
      fs.mkdirSync(emptyHome, { recursive: true });
      let buildOrLockCalls = 0;
      const runNoPion = makeCutStub(fx, {
        onGh: (a) => { if (a[0] === "api" && a.includes("POST")) { buildOrLockCalls++; return ""; } if (a[1] === "graphql") return graphqlPrsResponse([]); },
        onMacBuild: () => { buildOrLockCalls++; throw new Error("must not build"); },
        onWinBuild: () => { buildOrLockCalls++; throw new Error("must not build"); },
      });
      for (const dryRun of [true, false]) {
        await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir, dryRun }, {
          run: runNoPion, getFreeBytes: plentyDisk, fetchImpl: head404,
          env: { CLOUDFLARE_ACCOUNT_ID: "acct", ZAN_ENGINE_CF_API_TOKEN: "tok", PATH: "" }, homeDir: emptyHome,
        }), new RegExp(`Missing usable pionc toolchain[\\s\\S]*${TEST_PION_REV}`));
      }
      assert.equal(buildOrLockCalls, 0);

      // Value flags must not swallow subsequent --flags; invalid --platform rejected with 0 calls
      assert.throws(() => parseCliArgs(["cut-hosts", "--version", "0.5.15", "--external-github-coordination", "--skip-freeze", "--allow-open-engine-prs", "--dry-run"]), /--allow-open-engine-prs requires a value/);
      assert.throws(() => parseCliArgs(["cut-hosts", "--version", "--dry-run"]), /--version requires a value/);
      let extCalls = 0;
      const failCalled = () => { extCalls++; throw new Error("unexpected"); };
      for (const bad of [["cut-hosts", "--version", "0.5.14", "--platform="], ["cut-hosts", "--version", "0.5.14", "--platform", ""], ["cut-hosts", "--version", "0.5.14", "--platform=linux-x64"]]) {
        await assert.rejects(() => main(bad, { run: failCalled }), /Invalid --platform/);
      }
      assert.equal(extCalls, 0);
    });
  });

  it("parallel --platform all overlap, happy-path staging/HEAD/audit/promote, --platform darwin-arm64 without gcloud, and Mac-first guardrail on win32-x64", async () => {
    const fx = sharedFx.both;
    await withTmp(async (tmp) => {
      // 1. True parallel overlap (maxInFlight === 2) + happy path promote
      const outPar = path.join(tmp, "out-par");
      const baselineDir = path.join(tmp, "baselines");
      fs.mkdirSync(baselineDir, { recursive: true });
      fs.writeFileSync(path.join(baselineDir, `zan-engine-0.5.13-m${CHROMIUM_VERSION}-darwin-arm64.tar.gz`), "cur");
      fs.writeFileSync(path.join(baselineDir, `zan-engine-0.5.13-m${CHROMIUM_VERSION}-win32-x64.zip`), "cur");
      let inFlight = 0, maxInFlight = 0, macStarted = false, winStarted = false, releaseBoth;
      const bothStarted = new Promise((r) => { releaseBoth = r; });
      const maybeRelease = () => { if (macStarted && winStarted) releaseBoth(); };
      const uploaded = new Map();
      const baseRun = makeCutStub(fx, { uploaded });
      const runAsync = async (cmd, args) => {
        if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
          inFlight++; maxInFlight = Math.max(maxInFlight, inFlight); macStarted = true; maybeRelease(); await bothStarted; inFlight--;
          assert.ok(args[args.indexOf("--manifest-out") + 1].includes(".staging"));
        } else if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
          inFlight++; maxInFlight = Math.max(maxInFlight, inFlight); winStarted = true; maybeRelease(); await bothStarted; inFlight--;
          assert.ok(args[args.indexOf("--out-dir") + 1].includes(".staging"));
        }
        return baseRun(cmd, args);
      };
      const resPar = await runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: outPar, baselineDir }, {
        run: baseRun, runAsync, getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(uploaded), env: validEnv, nowSec: () => 1700000500,
      });
      assert.equal(maxInFlight, 2);
      assert.equal(resPar.freezeSet, true);
      assert.ok(fs.existsSync(path.join(outPar, "0.5.14-darwin-arm64.manifest.json")));
      assert.ok(fs.existsSync(path.join(outPar, "0.5.14-win32-x64.manifest.json")));
      assert.equal(discoverBaselines(baselineDir)["darwin-arm64"][0].engineVersion, `0.5.13-m${CHROMIUM_VERSION}`);

      // 2. --platform darwin-arm64: 0 gcloud calls, forwards --allow-args-change, skips on 0 Mac drift
      for (const allowArgsChange of [false, true]) {
        const upMac = new Map(), macArgs = [];
        const runMacOnly = makeCutStub(fx, {
          uploaded: upMac,
          onGcloud: () => { throw new Error("gcloud forbidden for darwin-arm64"); },
          onWinBuild: () => { throw new Error("win forbidden for darwin-arm64"); },
          onMacBuild: (a) => {
            macArgs.push(a);
            fs.writeFileSync(a[a.indexOf("--manifest-out") + 1], JSON.stringify(makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC)));
            return "";
          },
        });
        const r = await runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: path.join(tmp, `mac-${allowArgsChange}`), allowArgsChange }, {
          run: runMacOnly, getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(upMac), env: validEnv, nowSec: () => 1700000501,
        });
        assert.equal(r.gcloudAccount, null);
        assert.equal(macArgs[0].includes("--allow-args-change"), allowArgsChange);
      }
      const skipMac = await runCutHosts({ repo: sharedFx.winOnly.repo, version: "0.5.14", platform: "darwin-arm64", outDir: path.join(tmp, "mac-skip") }, {
        run: makeGitRunner(sharedFx.winOnly, () => { throw new Error("must skip"); }), getFreeBytes: plentyDisk, env: validEnv,
      });
      assert.equal(skipMac.skipped, true);

      // 3. Mac-first guardrail on --platform win32-x64 (missing Mac, corrupted main/delta SHA-256 -> 0 GCP calls; verified -> Win cuts)
      const outWin = path.join(tmp, "out-win-decoupled");
      const macBytes = Buffer.from("mac-host-tarball-bytes"), macDeltaBytes = Buffer.from("mac-delta-bytes");
      const macDeltaRel = `0.5.14-m${CHROMIUM_VERSION}/deltas/darwin-arm64-from-0.5.13.zdelta`;
      const macSnip = { ...makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", sha256Of(macBytes), TREE_MAC), size: macBytes.length, deltas: [{ url: macDeltaRel, sha256: sha256Of(macDeltaBytes), size: macDeltaBytes.length }] };
      const r2 = new Map([[`https://engine.zan.bz/${macSnip.url}`, macBytes], [`https://engine.zan.bz/${macDeltaRel}`, macDeltaBytes]]);
      let gcpCalls = 0;
      const runWin = makeCutStub(fx, {
        onMacBuild: () => { throw new Error("must not build mac"); },
        onWinBuild: (a) => {
          gcpCalls++;
          const wb = Buffer.from("win-host-bytes");
          const ws = { ...makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", sha256Of(wb), TREE_WIN), size: wb.length };
          r2.set(`https://engine.zan.bz/${ws.url}`, wb);
          fs.writeFileSync(path.join(a[a.indexOf("--out-dir") + 1], "win32-x64.manifest.json"), JSON.stringify(ws));
          return "";
        },
      });
      await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "win32-x64", outDir: outWin }, {
        run: runWin, getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv, nowSec: () => 1700000502,
      }), /Refusing --platform win32-x64 GCP cut.*darwin-arm64/);
      assert.equal(gcpCalls, 0);

      fs.mkdirSync(outWin, { recursive: true });
      fs.writeFileSync(path.join(outWin, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(macSnip));
      for (const [key, badBuf] of [[macSnip.url, Buffer.from("MAC-HOST-TARBALL-BYTES")], [macDeltaRel, Buffer.from("MAC-DELTA-BYTES")]]) {
        const badR2 = new Map(r2); badR2.set(`https://engine.zan.bz/${key}`, badBuf);
        await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "win32-x64", outDir: outWin }, {
          run: runWin, getFreeBytes: plentyDisk, fetchImpl: mockR2Fetch(badR2), env: validEnv, nowSec: () => 1700000502,
        }), /SHA-256 mismatch/);
        assert.equal(gcpCalls, 0);
      }
      const resWin = await runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "win32-x64", outDir: outWin }, {
        run: runWin, getFreeBytes: plentyDisk, fetchImpl: mockR2Fetch(r2), env: validEnv, nowSec: () => 1700000503,
      });
      assert.equal(gcpCalls, 1);
      assert.equal(resWin.artifacts["darwin-arm64"].reused, true);
      assert.ok(fs.existsSync(path.join(outWin, "0.5.14-win32-x64.manifest.json")));
    });
  });

  it("defaultRunAsync waits for child close after SIGTERM/EPERM on maxBuffer overflow, streams prefixed lines in real time, and reports failed parallel leg immediately", async () => {
    // 1. maxBuffer overflow -> reject strictly after child close (both clean SIGTERM and EPERM error during kill)
    for (const emitEperm of [false, true]) {
      const evs = [];
      let closed = false;
      const spawnImpl = makeFakeChild(
        (c) => c.stdout.emit("data", Buffer.from("0123456789abcdefghijklmnopqrstuvwxyz")),
        (c, sig) => {
          evs.push(`kill:${sig}`);
          if (sig === "SIGTERM") {
            if (emitEperm) { evs.push("error:EPERM"); c.emit("error", Object.assign(new Error("kill EPERM"), { code: "EPERM" })); }
            queueMicrotask(() => { closed = true; evs.push("close"); c.emit("close", emitEperm ? 1 : null, emitEperm ? null : "SIGTERM"); });
          }
        },
      );
      await assert.rejects(() => defaultRunAsync("fake", [], { maxBuffer: 16, killGraceMs: 500, spawnImpl }), (err) => {
        assert.match(err.message, /stdout maxBuffer \(16\) exceeded/);
        assert.equal(closed, true);
        if (emitEperm) assert.equal(err.killError?.code, "EPERM");
        evs.push("rejected");
        return true;
      });
      assert.deepEqual(evs, emitEperm ? ["kill:SIGTERM", "error:EPERM", "close", "rejected"] : ["kill:SIGTERM", "close", "rejected"]);
    }

    // 2. captureOutput: false returns bounded tail without killing; logPrefix streams complete lines in real time
    const tailOut = await defaultRunAsync("fake", [], {
      captureOutput: false, maxBuffer: 16, tailBytes: 16,
      spawnImpl: makeFakeChild((c) => { c.stdout.emit("data", Buffer.from("a".repeat(120))); c.stdout.emit("data", Buffer.from("TAIL-MARKER")); c.emit("close", 0, null); }, () => { throw new Error("must not kill"); }),
    });
    assert.equal(tailOut.length, 16);
    assert.ok(tailOut.endsWith("TAIL-MARKER"));

    const streamed = [];
    const out = await defaultRunAsync("fake-mac", [], {
      logPrefix: "[mac]", logStream: { write: (s) => streamed.push(s) },
      spawnImpl: makeFakeChild((c) => {
        c.stdout.emit("data", Buffer.from("step 1\nstep "));
        assert.deepEqual(streamed, ["[mac] step 1\n"]);
        c.stderr.emit("data", Buffer.from("warn A\n"));
        assert.deepEqual(streamed, ["[mac] step 1\n", "[mac] warn A\n"]);
        c.stdout.emit("data", Buffer.from("2 tail"));
        c.emit("close", 0, null);
      }),
    });
    assert.equal(out, "step 1\nstep 2 tail");
    assert.deepEqual(streamed, ["[mac] step 1\n", "[mac] warn A\n", "[mac] step 2 tail\n"]);

    // 3. Integrated: --cleanup waits for child close on maxBuffer overflow; parallel cut-hosts logs [win] FAILED before Mac finishes
    await withTmp(async (tmp) => {
      const cutEvents = [];
      let winClosed = false;
      const manifestMacUrl = `https://engine.zan.bz/0.5.13-m${CHROMIUM_VERSION}/zan-engine-0.5.13-m${CHROMIUM_VERSION}-darwin-arm64.tar.gz`;
      const baseWin = makeCutStub(sharedFx.winOnly);
      await assert.rejects(() => runCutHosts({ repo: sharedFx.winOnly.repo, version: "0.5.14", outDir: path.join(tmp, "close-order") }, {
        run: baseWin,
        runAsync: (cmd, args, opts) => {
          if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs") && args.includes("--cleanup")) {
            assert.equal(winClosed, true); cutEvents.push("cleanup:start"); return Promise.resolve("");
          }
          if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
            return defaultRunAsync(cmd, args, {
              ...opts, captureOutput: true, maxBuffer: 16, killGraceMs: 500,
              spawnImpl: makeFakeChild((c) => c.stdout.emit("data", Buffer.from("0123456789abcdefghijklmnopqrstuvwxyz")), (c, sig) => {
                cutEvents.push(`win:kill:${sig}`);
                if (sig === "SIGTERM") queueMicrotask(() => { winClosed = true; cutEvents.push("win:close"); c.emit("close", null, "SIGTERM"); });
              }),
            });
          }
          return Promise.resolve(baseWin(cmd, args, opts));
        },
        getFreeBytes: plentyDisk, env: validEnv, nowSec: () => 1700000509,
        fetchImpl: async (u) => (u === manifestMacUrl ? resp(200, 1000) : resp(404)),
      }), /stdout maxBuffer \(16\) exceeded/);
      assert.deepEqual(cutEvents, ["win:kill:SIGTERM", "win:close", "cleanup:start"]);

      // Parallel immediate failure reporting (deterministic promise gate, no polling timer)
      let releaseMac, onFailLogged;
      const macGate = new Promise((r) => { releaseMac = r; });
      const failLogged = new Promise((r) => { onFailLogged = r; });
      const evs = [];
      const baseBoth = makeCutStub(sharedFx.both);
      const cutP = runCutHosts({
        repo: sharedFx.both.repo, version: "0.5.14", outDir: path.join(tmp, "par-fail"),
        externalGithubCoordination: true, skipFreeze: true, allowOpenEnginePrs: "triaged",
      }, {
        run: baseBoth,
        runAsync: async (cmd, args, opts) => {
          if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
            assert.equal(opts?.logPrefix, "[mac]"); await macGate; evs.push("mac-finished"); return baseBoth(cmd, args);
          }
          if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs") && !args.includes("--cleanup")) {
            assert.equal(opts?.logPrefix, "[win]"); throw new Error("simulated win gcp failure");
          }
          return baseBoth(cmd, args);
        },
        logStream: { write: (line) => { evs.push(line); if (/\[win\].*FAILED/i.test(line)) onFailLogged(); } },
        getFreeBytes: plentyDisk, env: validEnv, nowSec: () => 1700000400, fetchImpl: head404,
      });
      await failLogged;
      assert.equal(evs.includes("mac-finished"), false, "[win] FAILED must log before Mac finishes");
      releaseMac();
      await assert.rejects(() => cutP, /simulated win gcp failure/);
    });
  });

  it("partial parallel failure, deferred Mac upload, same-version retry, promoted Win reuse, and dual failure / cleanupError preservation", async () => {
    const fx = sharedFx.both;
    await withTmp(async (tmp) => {
      // 1. Win fails -> Mac staged locally, 0 R2 writes; retry same version -> Mac uploads strictly AFTER Win succeeds
      const outAtomic = path.join(tmp, "out-atomic");
      const uploaded = new Map(), order = [];
      let winShouldFail = true, cleanupCalled = false;
      const makeAtomicRun = (failMacUpload = false, upMap = uploaded) => makeCutStub(fx, {
        uploaded: upMap,
        onMacBuild: (a) => { order.push("mac-build"); fs.writeFileSync(a[a.indexOf("--manifest-out") + 1], JSON.stringify(makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC))); return ""; },
        onUpload: (a) => {
          order.push("mac-upload");
          if (failMacUpload) throw new Error("r2 upload 500");
          for (let i = 0; i < a.length; i++) if (a[i] === "--file") upMap.set(`https://engine.zan.bz/${a[i + 1].slice(a[i + 1].lastIndexOf(":") + 1)}`, 123456);
          return "[]";
        },
        onCleanup: () => { cleanupCalled = true; return ""; },
        onWinBuild: (a) => {
          order.push("win-build");
          if (winShouldFail) throw new Error("spot vm preempted");
          const s = makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN);
          upMap.set(`https://engine.zan.bz/${s.url}`, s.size);
          fs.writeFileSync(path.join(a[a.indexOf("--out-dir") + 1], "win32-x64.manifest.json"), JSON.stringify(s));
          return "";
        },
      });
      let pErr;
      try {
        await runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: outAtomic }, { run: makeAtomicRun(), getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(uploaded), env: validEnv, nowSec: () => 1700000504 });
      } catch (e) { pErr = e; }
      assert.match(pErr.message, /darwin-arm64: built and staged locally[\s\S]*spot vm preempted/);
      assert.equal(uploaded.size, 0);
      assert.equal(cleanupCalled, true);
      assert.equal(pErr.cleanupAudit.clean, true);
      assert.ok(pErr.stagedMacManifest && fs.existsSync(pErr.stagedMacManifest));
      assert.equal(fs.existsSync(path.join(outAtomic, "0.5.14-darwin-arm64.manifest.json")), false);

      order.length = 0; winShouldFail = false;
      await runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: outAtomic }, { run: makeAtomicRun(), getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(uploaded), env: validEnv, nowSec: () => 1700000505 });
      assert.ok(order.indexOf("mac-upload") > order.indexOf("win-build"));
      assert.ok(fs.existsSync(path.join(outAtomic, "0.5.14-darwin-arm64.manifest.json")));
      assert.ok(fs.existsSync(path.join(outAtomic, "0.5.14-win32-x64.manifest.json")));

      // 2. Deferred Mac upload fails after Win succeeds -> Win preserved
      const outMacUpFail = path.join(tmp, "out-mac-up-fail"), up2 = new Map();
      await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: outMacUpFail }, {
        run: makeAtomicRun(true, up2), getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(up2), env: validEnv, nowSec: () => 1700000506,
      }), /darwin-arm64: upload failed after build; win32-x64: succeeded and preserved[\s\S]*r2 upload 500/);
      assert.ok(fs.existsSync(path.join(outMacUpFail, "0.5.14-win32-x64.manifest.json")));
      assert.equal(fs.existsSync(path.join(outMacUpFail, "0.5.14-darwin-arm64.manifest.json")), false);

      // 3. Mac fails + fresh Win succeeds (audit runs) OR reused Win succeeds (0 GCP) OR both fail (retains both errors)
      const outMacFail = path.join(tmp, "out-mac-fail"), up3 = new Map();
      let auditCalls = 0;
      await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: outMacFail }, {
        run: makeCutStub(fx, { uploaded: up3, onMacBuild: () => { throw new Error("mac build broke"); }, onGcloud: (a) => { if (a[0] === "compute" && a[2] === "list") { auditCalls++; return ""; } } }),
        getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(up3), env: validEnv, nowSec: () => 1700000507,
      }), /darwin-arm64: failed; win32-x64: succeeded and preserved[\s\S]*mac build broke/);
      assert.equal(auditCalls, 3);
      assert.ok(fs.existsSync(path.join(outMacFail, "0.5.14-win32-x64.manifest.json")));

      // Reuse promoted Mac on retry + preserve cleanupError on Win failure
      const outRetry = path.join(tmp, "out-retry");
      fs.mkdirSync(outRetry, { recursive: true });
      const macBytes = Buffer.from("verified-mac-tarball");
      const macSnip = { ...makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", sha256Of(macBytes), TREE_MAC), size: macBytes.length };
      fs.writeFileSync(path.join(outRetry, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(macSnip));
      const r2Reuse = new Map([[`https://engine.zan.bz/${macSnip.url}`, macBytes]]);
      let macBuildOnRetry = 0;
      let errCleanup;
      try {
        await runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: outRetry }, {
          run: makeCutStub(fx, { onMacBuild: () => { macBuildOnRetry++; return ""; }, onWinBuild: () => { throw new Error("win gcp boom"); }, onCleanup: () => { throw new Error("cleanup transient"); } }),
          getFreeBytes: plentyDisk, fetchImpl: mockR2Fetch(r2Reuse), env: validEnv, nowSec: () => 1700000508,
        });
      } catch (e) { errCleanup = e; }
      assert.equal(macBuildOnRetry, 0);
      assert.match(errCleanup.message, /win gcp boom/);
      assert.match(String(errCleanup.cleanupError || errCleanup.message), /cleanup transient/);

      // Dual failure preserves both errors
      await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(tmp, "dual") }, {
        run: makeCutStub(fx, { onMacBuild: () => { throw new Error("mac compile error"); }, onWinBuild: () => { throw new Error("win gcp error"); } }),
        getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv, nowSec: () => 1700000509,
      }), /mac compile error[\s\S]*win gcp error/);
    });
  });

  it("serializes concurrent cut-hosts and prepare via ZAN_RELEASE_CUT_LOCK and local lockfile (--external-github-coordination)", async () => {
    const fx = sharedFx.both;
    await withTmp(async (tmp) => {
      const store = new Map(), buildCalls = [];
      const makeAtomicVarRunner = (tag) => makeCutStub(fx, {
        onGh: (args) => {
          if (args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) {
            const name = (args.find((a) => a.startsWith("name=")) || "").slice(5);
            const val = (args.find((a) => a.startsWith("value=")) || "").slice(6);
            if (store.has(name)) throw Object.assign(new Error(`HTTP 409: ${name} Already exists`), { stderr: "Already exists" });
            store.set(name, val);
            return "";
          }
          if (args[0] === "variable" && args[1] === "get") return store.has(args[2]) ? `${store.get(args[2])}\n` : "";
          if (args[0] === "variable" && args[1] === "set") {
            const bodyIdx = args.indexOf("--body");
            store.set(args[2], bodyIdx >= 0 ? args[bodyIdx + 1] : "");
            return "";
          }
          if (args[0] === "variable" && args[1] === "delete") { store.delete(args[2]); return ""; }
          if (args[0] === "api" && args[1].includes("git/ref/heads/main")) return JSON.stringify({ object: { sha: fx.headSha } });
          if (args[0] === "api" && args[1].includes("contents/engine-manifest.json")) return encodeContentsManifest({ appVersion: "0.5.14" });
          if (args[0] === "api" && args[1].includes("/workflows/release.yml/runs?status=")) return JSON.stringify({ workflow_runs: [] });
          if (args[1] === "graphql") return graphqlPrsResponse([]);
          return "";
        },
        onMacBuild: () => { buildCalls.push(tag); throw new Error(`winner-${tag}-entered-build`); },
      });

      // Concurrent same-version, cross-version, and skipFreeze: only 1 enters build, other gets 409
      for (const [v2, extra2] of [["0.5.14", {}], ["0.5.15", {}], ["0.5.14", { skipFreeze: true }]]) {
        store.clear(); buildCalls.length = 0;
        const [r1, r2] = await Promise.allSettled([
          runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(tmp, `s1-${v2}`) }, { run: makeAtomicVarRunner("a"), getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv }),
          runCutHosts({ repo: fx.repo, version: v2, outDir: path.join(tmp, `s2-${v2}`), ...extra2 }, { run: makeAtomicVarRunner("b"), getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv }),
        ]);
        assert.equal(buildCalls.length, 1);
        assert.match(r1.reason.message, /winner-a-entered-build/);
        assert.match(r2.reason.message, /ZAN_RELEASE_CUT_LOCK is already held/);
        assert.equal(store.has("ZAN_RELEASE_CUT_LOCK"), false);
      }

      // Prepare blocked while ZAN_RELEASE_CUT_LOCK held, preserving ZAN_ENGINE_FREEZE
      store.set("ZAN_RELEASE_CUT_LOCK", "cut-hosts:0.5.14:999");
      store.set("ZAN_ENGINE_FREEZE", "Cutting Zan 0.5.14 hosts");
      await assert.rejects(() => runPrepare({ repo: sharedFx.none.repo, version: "0.5.14", dispatchDryRun: true }, { run: makeAtomicVarRunner("prep") }), /ZAN_RELEASE_CUT_LOCK is already held/);
      assert.equal(store.get("ZAN_ENGINE_FREEZE"), "Cutting Zan 0.5.14 hosts");

      // Sequential retry: lock released on build error, freeze kept; other version blocked; same version retries
      store.clear(); buildCalls.length = 0;
      await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(tmp, "r1") }, { run: makeAtomicVarRunner("try1"), getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv }), /winner-try1/);
      assert.equal(store.has("ZAN_RELEASE_CUT_LOCK"), false);
      assert.equal(store.get("ZAN_ENGINE_FREEZE"), "Cutting Zan 0.5.14 hosts");
      await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.15", outDir: path.join(tmp, "r-other") }, { run: makeAtomicVarRunner("other"), getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv }), /ZAN_ENGINE_FREEZE is already held/);
      await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(tmp, "r2") }, { run: makeAtomicVarRunner("try2"), getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv }), /winner-try2/);
      assert.deepEqual(buildCalls, ["try1", "try2"]);

      // Local lockfile for --external-github-coordination: mutual exclusion, finally unlock, stale PID reclaim
      const lockDir = path.join(tmp, "locks");
      fs.mkdirSync(lockDir, { recursive: true });
      let releaseFirst, unblockFirst;
      const firstEntered = new Promise((r) => { releaseFirst = r; });
      const firstHold = new Promise((r) => { unblockFirst = r; });
      const runOpts = { repo: fx.repo, version: "0.5.14", outDir: path.join(tmp, "ext-lock"), platform: "darwin-arm64", externalGithubCoordination: true, skipFreeze: true, allowOpenEnginePrs: "triaged" };
      const baseRun = makeCutStub(fx);
      const p1 = runCutHosts(runOpts, { run: baseRun, runAsync: async () => { releaseFirst(); await firstHold; throw new Error("first fail"); }, localLockDir: lockDir, getFreeBytes: plentyDisk, env: validEnv, fetchImpl: head404 });
      await firstEntered;
      assert.equal(fs.readdirSync(lockDir).length, 1);
      await assert.rejects(() => runCutHosts(runOpts, { run: baseRun, runAsync: async () => "", localLockDir: lockDir, getFreeBytes: plentyDisk, env: validEnv, fetchImpl: head404 }), /local lock.*already held/i);
      unblockFirst();
      await assert.rejects(() => p1, /first fail/);
      assert.deepEqual(fs.readdirSync(lockDir), []);

      const repoHash = crypto.createHash("sha256").update(fs.realpathSync(fx.repo)).digest("hex").slice(0, 16);
      fs.writeFileSync(path.join(lockDir, `zan-release-cut-${repoHash}.lock`), JSON.stringify({ pid: 99999999, lockValue: "stale-run" }));
      let reclaimed = false;
      await assert.rejects(() => runCutHosts(runOpts, { run: baseRun, runAsync: async () => { reclaimed = true; throw new Error("reclaimed"); }, localLockDir: lockDir, isPidAlive: () => false, getFreeBytes: plentyDisk, env: validEnv, fetchImpl: head404 }), /reclaimed/);
      assert.equal(reclaimed, true);
      assert.deepEqual(fs.readdirSync(lockDir), []);
    });
  });

  it("recovers staged receipts across pure-UI commits, backfills missing deltas (including deferred Mac backfill), and rejects SHA-256 / size / commit mismatches", async () => {
    // 1. Staged recovery across pure-UI commit + delta backfill without GCP + transient 503 + R2/local SHA-256 mismatch
    const fxUi = createFixtureRepo({ driftMode: "both" });
    try {
      const engineCommitSha = fxUi.headSha;
      writeFile(fxUi.repo, "README.md", "# ui polish\n");
      git(fxUi.repo, ["add", "README.md"]);
      git(fxUi.repo, ["commit", "-q", "-m", "docs: polish"]);
      fxUi.headSha = git(fxUi.repo, ["rev-parse", "HEAD"]);
      git(fxUi.repo, ["update-ref", "refs/remotes/origin/main", fxUi.headSha]);

      const outDir = path.join(fxUi.tmp, "out");
      const macStage = path.join(outDir, ".staging", "mac-0.5.14-100");
      const winStage = path.join(outDir, ".staging", "win-rel-0.5.14-100");
      fs.mkdirSync(macStage, { recursive: true }); fs.mkdirSync(winStage, { recursive: true });
      const macBytes = Buffer.from("mac-host-tarball-bytes"), winBytes = Buffer.from("win-host-zip-bytes"), deltaBytes = Buffer.from("win-delta-bytes");
      const deltaRel = `0.5.14-m${CHROMIUM_VERSION}/deltas/win32-x64-from-0.5.13.zdelta`;
      const macSnip = { ...makeSnippet(fxUi.repo, engineCommitSha, "darwin-arm64", "0.5.14", sha256Of(macBytes), TREE_MAC), size: macBytes.length };
      const winSnip = { ...makeSnippet(fxUi.repo, engineCommitSha, "win32-x64", "0.5.14", sha256Of(winBytes), TREE_WIN), size: winBytes.length, deltas: [{ url: deltaRel, sha256: sha256Of(deltaBytes), size: deltaBytes.length }] };
      fs.writeFileSync(path.join(macStage, "darwin-arm64.manifest.json"), JSON.stringify(macSnip));
      fs.writeFileSync(path.join(winStage, "win32-x64.manifest.json"), JSON.stringify(winSnip));
      fs.writeFileSync(path.join(winStage, path.basename(deltaRel)), deltaBytes);

      const r2Objects = new Map([[`https://engine.zan.bz/${macSnip.url}`, macBytes], [`https://engine.zan.bz/${winSnip.url}`, winBytes]]);
      let uploadCalls = 0;
      const runRecover = makeCutStub(fxUi, {
        onMacBuild: () => { throw new Error("must not rebuild mac"); },
        onWinBuild: () => { throw new Error("must not rebuild win"); },
        onUpload: () => { uploadCalls++; r2Objects.set(`https://engine.zan.bz/${deltaRel}`, deltaBytes); return "[]"; },
      });
      await assert.rejects(() => runCutHosts({ repo: fxUi.repo, version: "0.5.14", outDir }, { run: runRecover, getFreeBytes: plentyDisk, env: validEnv, fetchImpl: async () => resp(503) }), /HTTP 503/);
      const badR2 = new Map(r2Objects); badR2.set(`https://engine.zan.bz/${macSnip.url}`, Buffer.from("MAC-HOST-TARBALL-BYTES"));
      await assert.rejects(() => runCutHosts({ repo: fxUi.repo, version: "0.5.14", platform: "darwin-arm64", outDir }, { run: runRecover, getFreeBytes: plentyDisk, env: validEnv, fetchImpl: mockR2Fetch(badR2) }), /SHA-256 mismatch/);
      fs.writeFileSync(path.join(winStage, path.basename(deltaRel)), Buffer.from("WIN-DELTA-BYTES"));
      await assert.rejects(() => runCutHosts({ repo: fxUi.repo, version: "0.5.14", outDir }, { run: runRecover, getFreeBytes: plentyDisk, env: validEnv, fetchImpl: mockR2Fetch(r2Objects) }), /Staged file SHA-256 mismatch/);
      assert.equal(uploadCalls, 0);
      fs.writeFileSync(path.join(winStage, path.basename(deltaRel)), deltaBytes);
      const resRec = await runCutHosts({ repo: fxUi.repo, version: "0.5.14", outDir }, { run: runRecover, getFreeBytes: plentyDisk, env: validEnv, fetchImpl: mockR2Fetch(r2Objects) });
      assert.equal(resRec.artifacts["darwin-arm64"].reused, true);
      assert.equal(resRec.artifacts["win32-x64"].recoveredFromStaging, true);
      assert.deepEqual(resRec.artifacts["win32-x64"].backfilled, [deltaRel]);
      assert.equal(uploadCalls, 1);
    } finally { fxUi.cleanup(); }

    // 2. Deferred partial Mac staged backfill (main-only & delta-only) + promoted/staged coexistence + bad size/commit rejection
    const fx = sharedFx.both;
    await withTmp(async (tmp) => {
      const macDeltaRel = `0.5.14-m${CHROMIUM_VERSION}/deltas/darwin-arm64-from-0.5.13-m${CHROMIUM_VERSION}.zdelta`;
      const macBytes = Buffer.from("mac-staged-main-bytes"), deltaBytes = Buffer.from("mac-staged-delta-bytes");
      for (const presentPart of ["main", "delta"]) {
        const outDir = path.join(tmp, `backfill-${presentPart}`);
        const macStage = path.join(outDir, ".staging", "mac-0.5.14-100");
        fs.mkdirSync(macStage, { recursive: true });
        const macSnip = { ...makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", sha256Of(macBytes), TREE_MAC), size: macBytes.length, deltas: [{ url: macDeltaRel, sha256: sha256Of(deltaBytes), size: deltaBytes.length }] };
        fs.writeFileSync(path.join(macStage, "darwin-arm64.manifest.json"), JSON.stringify(macSnip));
        fs.writeFileSync(path.join(macStage, path.basename(macSnip.url)), macBytes);
        fs.writeFileSync(path.join(macStage, path.basename(macDeltaRel)), deltaBytes);
        const r2 = new Map(presentPart === "main" ? [[`https://engine.zan.bz/${macSnip.url}`, macBytes]] : [[`https://engine.zan.bz/${macDeltaRel}`, deltaBytes]]);
        const order = [];
        let upCalls = 0, winFail = true;
        const run = makeCutStub(fx, {
          onMacBuild: () => { throw new Error("must recover"); },
          onUpload: (a) => {
            upCalls++; order.push("mac-put");
            for (let i = 0; i < a.length; i++) if (a[i] === "--file") {
              const sep = a[i + 1].lastIndexOf(":");
              r2.set(`https://engine.zan.bz/${a[i + 1].slice(sep + 1)}`, fs.readFileSync(a[i + 1].slice(0, sep)));
            }
            return "[]";
          },
          onWinBuild: (a) => {
            order.push("win-build");
            if (winFail) throw new Error("win failed");
            const wb = Buffer.from("win-fresh");
            const ws = { ...makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", sha256Of(wb), TREE_WIN), size: wb.length };
            r2.set(`https://engine.zan.bz/${ws.url}`, wb);
            fs.writeFileSync(path.join(a[a.indexOf("--out-dir") + 1], "win32-x64.manifest.json"), JSON.stringify(ws));
            return "";
          },
        });
        await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir }, { run, getFreeBytes: plentyDisk, fetchImpl: mockR2Fetch(r2), env: validEnv, nowSec: () => 1700000900 }), /R2 upload skipped/);
        assert.equal(upCalls, 0);
        order.length = 0; winFail = false;
        const res = await runCutHosts({ repo: fx.repo, version: "0.5.14", outDir }, { run, getFreeBytes: plentyDisk, fetchImpl: mockR2Fetch(r2), env: validEnv, nowSec: () => 1700000901 });
        assert.equal(upCalls, 1);
        assert.ok(order.indexOf("mac-put") > order.indexOf("win-build"));
        assert.deepEqual(res.artifacts["darwin-arm64"].backfilled, [presentPart === "main" ? macDeltaRel : macSnip.url]);
      }

      // Stale promoted + valid staged coexistence -> selects staged consistently
      const outCo = path.join(tmp, "coexist"), stDir = path.join(outCo, ".staging", "mac-0.5.14-200");
      fs.mkdirSync(stDir, { recursive: true });
      const liveBytes = Buffer.from("abcd");
      const goodStaged = { ...makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", sha256Of(liveBytes), TREE_MAC), size: 4 };
      fs.writeFileSync(path.join(outCo, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify({ ...goodStaged, size: 999, deltas: [{ url: macDeltaRel, sha256: SHA_MAC_1, size: 50 }] }));
      fs.writeFileSync(path.join(stDir, "darwin-arm64.manifest.json"), JSON.stringify(goodStaged));
      const coR2 = new Map([[`https://engine.zan.bz/${goodStaged.url}`, liveBytes]]);
      const runCo = makeCutStub(fx, { onMacBuild: () => { throw new Error("must reuse staged"); } });
      assert.equal((await runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: outCo, dryRun: true }, { run: runCo, getFreeBytes: plentyDisk, fetchImpl: mockR2Fetch(coR2), env: validEnv })).wouldConflict, false);
      const resCo = await runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: outCo }, { run: runCo, getFreeBytes: plentyDisk, fetchImpl: mockR2Fetch(coR2), env: validEnv });
      assert.equal(resCo.artifacts["darwin-arm64"].recoveredFromStaging, true);

      // Invalid sizes on promoted/staged snippets fail before HEAD
      for (const [label, staged, mutate] of [
        ["missing-main", false, (s) => { delete s.size; }], ["zero-main", false, (s) => { s.size = 0; }],
        ["neg-delta", false, (s) => { s.deltas = [{ url: macDeltaRel, sha256: SHA_MAC_1, size: -1 }]; }],
        ["missing-delta", true, (s) => { s.deltas = [{ url: macDeltaRel, sha256: SHA_MAC_1 }]; }],
        ["float-main", true, (s) => { s.size = 12.5; }],
      ]) {
        const d = path.join(tmp, `bad-sz-${label}`);
        const s = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC);
        mutate(s);
        const dest = staged ? path.join(d, ".staging", "mac-0.5.14-100", "darwin-arm64.manifest.json") : path.join(d, "0.5.14-darwin-arm64.manifest.json");
        fs.mkdirSync(path.dirname(dest), { recursive: true }); fs.writeFileSync(dest, JSON.stringify(s));
        let heads = 0;
        await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: d }, { run: makeCutStub(fx), getFreeBytes: plentyDisk, env: validEnv, fetchImpl: async () => { heads++; return head200(); } }), /missing positive integer size/, label);
        assert.equal(heads, 0, label);
      }

      // --expect-commit / --ref mismatched build.zanCommit rejected before R2 upload/promote
      const staleCommit = git(fx.repo, ["rev-parse", "HEAD~1"]);
      let macUpBad = 0, winCleanupBad = 0;
      const macSeen = [], winSeen = [];
      await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: path.join(tmp, "bad-mac-c") }, {
        run: makeCutStub(fx, {
          onMacBuild: (a) => { macSeen.push(a); fs.writeFileSync(a[a.indexOf("--manifest-out") + 1], JSON.stringify(makeSnippet(fx.repo, staleCommit, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC))); return ""; },
          onUpload: () => { macUpBad++; return "[]"; },
        }),
        getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv, nowSec: () => 1700000800,
      }), /Refusing darwin-arm64 R2 upload\/promote: manifest snippet build\.zanCommit/);
      assert.equal(macSeen[0][macSeen[0].indexOf("--expect-commit") + 1], fx.headSha);
      assert.equal(macUpBad, 0);

      await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(tmp, "bad-win-c") }, {
        run: makeCutStub(fx, {
          onUpload: () => { macUpBad++; return "[]"; },
          onCleanup: () => { winCleanupBad++; return ""; },
          onWinBuild: (a) => { winSeen.push(a); fs.writeFileSync(path.join(a[a.indexOf("--out-dir") + 1], "win32-x64.manifest.json"), JSON.stringify(makeSnippet(fx.repo, staleCommit, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN))); return ""; },
        }),
        getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv, nowSec: () => 1700000801,
      }), /Refusing win32-x64 R2 upload\/promote: manifest snippet build\.zanCommit/);
      assert.equal(winSeen[0][winSeen[0].indexOf("--ref") + 1], fx.headSha);
      assert.equal(winCleanupBad, 1);
      assert.equal(macUpBad, 0);
    });
  });

  it("wrangler fallback (300 MiB guard, clean cwd, TOCTOU, bad Content-Length, env scrubbing) and --external-github-coordination zero-gh path", async () => {
    const fx = sharedFx.both;
    await withTmp(async (tmp) => {
      const basePath = process.env.PATH || "/usr/bin:/bin";
      const wranglerEnv = { PATH: `/fake/bin:${basePath}`, HOME: "/tmp/test-home", SENTRY_AUTH_TOKEN: "dummy-sentry", PIONC: testPioncBin };
      const fakeExists = (p) => p === "/fake/bin/wrangler";
      const macDeltaRel = `0.5.14-m${CHROMIUM_VERSION}/deltas/darwin-arm64-from-0.5.13.zdelta`;

      // Missing both CF token & wrangler -> fail closed before build
      await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(tmp, "nocreds") }, {
        run: makeCutStub(fx, { onMacBuild: () => { throw new Error("must not build"); } }),
        getFreeBytes: plentyDisk, env: { PATH: basePath }, existsSync: () => false,
      }), /Missing R2 upload credentials.*wrangler/);

      // >= 300 MiB guard before invoking wrangler
      let wranglerCalled = false;
      await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: path.join(tmp, "oversize") }, {
        run: makeCutStub(fx, {
          onMacBuild: (a) => {
            const out = a[a.indexOf("--manifest-out") + 1], s = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC);
            fs.writeFileSync(path.join(path.dirname(out), path.basename(s.url)), "mac"); fs.writeFileSync(out, JSON.stringify(s)); return "";
          },
          onWrangler: () => { wranglerCalled = true; return ""; },
        }),
        getFreeBytes: plentyDisk, fetchImpl: head404, env: wranglerEnv, existsSync: fakeExists,
        statSync: () => ({ isFile: () => true, size: 300 * 1024 * 1024 }), nowSec: () => 1700000200,
      }), /300 MiB.*CLOUDFLARE_ACCOUNT_ID/);
      assert.equal(wranglerCalled, false);

      // Happy path wrangler put with clean temp cwd + headers + env scrubbing + zero-gh external coordination
      const r2State = new Map(), wranglerCalls = [], wranglerCwds = [], wranglerEnvs = [];
      let ghCalls = 0;
      const runExt = makeCutStub(fx, {
        uploaded: r2State,
        onGh: () => { ghCalls++; throw new Error("gh forbidden"); },
        onMacBuild: (a) => {
          const out = a[a.indexOf("--manifest-out") + 1], dir = path.dirname(out);
          const tarBuf = Buffer.from("mac-tarball-data"), deltaBuf = Buffer.from("mac-delta-data");
          const s = { ...makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC), size: tarBuf.length, deltas: [{ url: macDeltaRel, sha256: sha256Of(deltaBuf), size: deltaBuf.length }] };
          fs.writeFileSync(path.join(dir, path.basename(s.url)), tarBuf);
          fs.writeFileSync(path.join(dir, path.basename(macDeltaRel)), deltaBuf);
          fs.writeFileSync(out, JSON.stringify(s));
          return "";
        },
        onWrangler: (a, opts) => {
          wranglerCalls.push(a); wranglerCwds.push({ cwd: opts?.cwd, existed: Boolean(opts?.cwd && fs.existsSync(opts.cwd)) }); wranglerEnvs.push(opts?.env || {});
          const key = a[3].slice("zan-engine/".length);
          r2State.set(`https://engine.zan.bz/${key}`, fs.statSync(a[a.indexOf("--file") + 1]).size);
          return "";
        },
      });
      // External coordination preconditions
      for (const badOpts of [
        { externalGithubCoordination: true, allowOpenEnginePrs: "ok" },
        { externalGithubCoordination: true, skipFreeze: true, allowOpenEnginePrs: "   " },
      ]) {
        await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(tmp, "bad-ext"), ...badOpts }, { run: runExt, getFreeBytes: plentyDisk, env: validEnv }), /--external-github-coordination/);
      }
      const resExt = await runCutHosts({
        repo: fx.repo, version: "0.5.14", outDir: path.join(tmp, "ok-ext"),
        externalGithubCoordination: true, skipFreeze: true, allowOpenEnginePrs: "triaged",
      }, { run: runExt, getFreeBytes: plentyDisk, env: wranglerEnv, existsSync: fakeExists, fetchImpl: makeStatefulHead(r2State), nowSec: () => 1700000201 });
      assert.equal(ghCalls, 0);
      assert.equal(resExt.r2UploadMethod, "wrangler");
      assert.equal(wranglerCalls.length, 2);
      for (const rec of wranglerCwds) { assert.ok(rec.existed && !fs.existsSync(rec.cwd) && path.resolve(rec.cwd) !== path.resolve(fx.repo)); }
      assert.equal("SENTRY_AUTH_TOKEN" in wranglerEnvs[0], false);
      assert.equal(wranglerEnvs[0].HOME, "/tmp/test-home");

      // TOCTOU existing object before wrangler put + bad post-upload Content-Length (null, "", "3e0")
      let builtToctou = false, putToctou = false;
      await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: path.join(tmp, "toctou") }, {
        run: makeCutStub(fx, {
          onMacBuild: (a) => { builtToctou = true; const o = a[a.indexOf("--manifest-out") + 1], s = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC); fs.writeFileSync(path.join(path.dirname(o), path.basename(s.url)), "abc"); fs.writeFileSync(o, JSON.stringify(s)); return ""; },
          onWrangler: () => { putToctou = true; return ""; },
        }),
        getFreeBytes: plentyDisk, env: wranglerEnv, existsSync: fakeExists, nowSec: () => 1700000202,
        fetchImpl: async () => (builtToctou ? head200() : resp(404)),
      }), /Refusing to overwrite existing immutable R2 object/);
      assert.equal(putToctou, false);

      for (const badCl of [null, "", "3e0"]) {
        let up = false;
        const d = path.join(tmp, `bad-cl-${String(badCl)}`);
        await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: d }, {
          run: makeCutStub(fx, {
            onMacBuild: (a) => { const o = a[a.indexOf("--manifest-out") + 1], s = { ...makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC), size: 3 }; fs.writeFileSync(path.join(path.dirname(o), path.basename(s.url)), "abc"); fs.writeFileSync(o, JSON.stringify(s)); return ""; },
            onWrangler: () => { up = true; return ""; },
          }),
          getFreeBytes: plentyDisk, env: wranglerEnv, existsSync: fakeExists, nowSec: () => 1700000400,
          fetchImpl: async () => (up ? resp(200, badCl) : resp(404)),
        }), /R2 HEAD content-length mismatch/);
        assert.equal(fs.existsSync(path.join(d, "0.5.14-darwin-arm64.manifest.json")), false);
      }
    });
  });

  it("pre-build R2 conflict checks (main/delta/stale/size-diff/cross-platform/HTTP/network), dry-run HEAD-only & promoted resume without duplicate GETs", async () => {
    const fx = sharedFx.both;
    await withTmp(async (tmp) => {
      const baselineDir = path.join(tmp, "baselines");
      fs.mkdirSync(baselineDir, { recursive: true });
      fs.writeFileSync(path.join(baselineDir, `zan-engine-0.5.13-m${CHROMIUM_VERSION}-darwin-arm64.tar.gz`), "prev-mac");
      fs.writeFileSync(path.join(baselineDir, `zan-engine-0.5.13-m${CHROMIUM_VERSION}-win32-x64.zip`), "prev-win");
      const macKey = `0.5.14-m${CHROMIUM_VERSION}/zan-engine-0.5.14-m${CHROMIUM_VERSION}-darwin-arm64.tar.gz`;
      const macDeltaKey = `0.5.14-m${CHROMIUM_VERSION}/deltas/darwin-arm64-from-0.5.13-m${CHROMIUM_VERSION}.zdelta`;
      const winKey = `0.5.14-m${CHROMIUM_VERSION}/zan-engine-0.5.14-m${CHROMIUM_VERSION}-win32-x64.zip`;
      const winDeltaKey = `0.5.14-m${CHROMIUM_VERSION}/deltas/win32-x64-from-0.5.13-m${CHROMIUM_VERSION}.zdelta`;

      let forbidden = 0;
      const runNoBuilds = makeGitRunner(fx, (c, a) => {
        if (c === "gh" && a[1] === "graphql") return graphqlPrsResponse([]);
        const g = gcloudAuthHandler("operator@example.com")(c, a);
        if (g !== null) return g;
        forbidden++; throw new Error(`forbidden: ${c} ${a.join(" ")}`);
      });

      // 1. Main/delta/cross-platform/stale/size-diff conflicts fail fast before lock/freeze/builds
      for (const [label, conflictKey, platform] of [["main", macKey, "all"], ["delta", macDeltaKey, "all"], ["cross-win", winKey, "darwin-arm64"]]) {
        await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", platform, outDir: path.join(tmp, `cf-${label}`), baselineDir }, {
          run: runNoBuilds, getFreeBytes: plentyDisk, env: validEnv,
          fetchImpl: async (u) => (u === `https://engine.zan.bz/${conflictKey}` ? resp(200, 9999) : resp(404)),
        }), (err) => err.message.includes(conflictKey) && /Refusing cut-hosts for 0\.5\.14/.test(err.message));
      }
      // Stale commit manifest & size-diff manifest both refused
      const prevCommit = git(fx.repo, ["rev-parse", "HEAD~1"]);
      const outStale = path.join(tmp, "stale"), outDiff = path.join(tmp, "sdiff");
      fs.mkdirSync(outStale); fs.mkdirSync(outDiff);
      const staleWin = makeSnippet(fx.repo, prevCommit, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN);
      const curMac = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC);
      fs.writeFileSync(path.join(outStale, "0.5.14-win32-x64.manifest.json"), JSON.stringify(staleWin));
      fs.writeFileSync(path.join(outDiff, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(curMac));
      await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: outStale }, { run: runNoBuilds, getFreeBytes: plentyDisk, env: validEnv, fetchImpl: async (u) => (u.endsWith(winKey) ? resp(200, staleWin.size) : resp(404)) }), /Refusing cut-hosts/);
      await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: outDiff }, { run: runNoBuilds, getFreeBytes: plentyDisk, env: validEnv, fetchImpl: async (u) => (u.endsWith(macKey) ? resp(200, curMac.size + 1) : resp(404)) }), /Refusing cut-hosts/);

      // Non-200/404 HTTP status and network error include key
      for (const st of [500, 403]) {
        await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: path.join(tmp, `http-${st}`) }, { run: runNoBuilds, getFreeBytes: plentyDisk, env: validEnv, fetchImpl: async () => resp(st) }), new RegExp(`unexpected HTTP ${st}`));
      }
      await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: path.join(tmp, "net-err") }, {
        run: runNoBuilds, getFreeBytes: plentyDisk, env: validEnv, fetchImpl: async () => { throw new TypeError("ECONNRESET"); },
      }), (e) => e.message.includes(macKey) && /ECONNRESET/.test(e.message));
      assert.equal(forbidden, 0);

      // 2. Dry-run HEAD-only reporting + promoted resume with at most 1 GET + verifiedSha256Cache guard
      const methods = [];
      const dryClean = await runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(tmp, "dry-clean"), baselineDir, dryRun: true }, {
        run: runNoBuilds, getFreeBytes: plentyDisk, env: validEnv, fetchImpl: async (u, i = {}) => { methods.push(i.method || "GET"); return resp(404); },
      });
      assert.equal(dryClean.sha256Verified, false);
      assert.equal(dryClean.wouldConflict, false);
      assert.deepEqual(dryClean.plannedRemoteKeys, [macKey, macDeltaKey, winKey, winDeltaKey]);
      assert.ok(methods.every((m) => m === "HEAD"));

      const dryConflict = await runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(tmp, "dry-cf"), baselineDir, dryRun: true }, {
        run: runNoBuilds, getFreeBytes: plentyDisk, env: validEnv,
        fetchImpl: async (u) => (u.endsWith(macKey) || u.endsWith(winDeltaKey) ? resp(200, 1024) : resp(404)),
      });
      assert.equal(dryConflict.wouldConflict, true);
      assert.equal(dryConflict.recommendedNextVersion, "0.5.15");

      const outRes = path.join(tmp, "resume");
      fs.mkdirSync(outRes);
      const macBytes = Buffer.from("resumable-mac-tarball");
      const macSnip = { ...makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", sha256Of(macBytes), TREE_MAC), size: macBytes.length };
      fs.writeFileSync(path.join(outRes, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(macSnip));
      const r2 = new Map([[`https://engine.zan.bz/${macSnip.url}`, macBytes]]);
      const gets = new Map();
      const countFetch = async (u, i = {}) => { if ((i.method || "GET") === "GET") gets.set(u, (gets.get(u) || 0) + 1); return mockR2Fetch(r2)(u, i); };
      assert.equal((await runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: outRes, dryRun: true }, { run: runNoBuilds, getFreeBytes: plentyDisk, env: validEnv, fetchImpl: countFetch })).wouldConflict, false);
      assert.equal(gets.size, 0);

      const res = await runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: outRes }, {
        run: makeCutStub(fx, {
          onMacBuild: () => { throw new Error("must reuse mac"); },
          onWinBuild: (a) => {
            const wb = Buffer.from("fresh-win");
            const ws = { ...makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", sha256Of(wb), TREE_WIN), size: wb.length };
            r2.set(`https://engine.zan.bz/${ws.url}`, wb);
            fs.writeFileSync(path.join(a[a.indexOf("--out-dir") + 1], "win32-x64.manifest.json"), JSON.stringify(ws));
            return "";
          },
        }),
        getFreeBytes: plentyDisk, env: validEnv, fetchImpl: countFetch, nowSec: () => 1700000600,
      });
      assert.equal(res.artifacts["darwin-arm64"].reused, true);
      assert.equal(gets.get(`https://engine.zan.bz/${macSnip.url}`), 1);

      // verifyRemoteObjectIntegrity checks sha256 match in cache rather than mere key presence
      const cache = new Map([[`https://engine.zan.bz/${macSnip.url}`, "0".repeat(64)]]);
      gets.clear();
      await verifyRemoteObjectIntegrity("https://engine.zan.bz", { url: macSnip.url, size: macBytes.length, sha256: macSnip.sha256 }, countFetch, cache);
      assert.equal(gets.get(`https://engine.zan.bz/${macSnip.url}`), 1);
      await verifyRemoteObjectIntegrity("https://engine.zan.bz", { url: macSnip.url, size: macBytes.length, sha256: macSnip.sha256 }, countFetch, cache);
      assert.equal(gets.get(`https://engine.zan.bz/${macSnip.url}`), 1);

      // discoverBaselines follows regular-file symlinks and skips dangling/dir symlinks
      const store = path.join(tmp, "sym-store"), bDir = path.join(tmp, "sym-base"), sub = path.join(store, "sub");
      fs.mkdirSync(bDir); fs.mkdirSync(sub, { recursive: true });
      const mName = `zan-engine-0.5.14-m${CHROMIUM_VERSION}-darwin-arm64.tar.gz`, wName = `zan-engine-0.5.14-m${CHROMIUM_VERSION}-win32-x64.zip`;
      fs.writeFileSync(path.join(store, mName), "m"); fs.writeFileSync(path.join(store, wName), "w");
      fs.symlinkSync(path.join(store, mName), path.join(bDir, mName));
      fs.symlinkSync(path.join(store, wName), path.join(bDir, wName));
      fs.symlinkSync(path.join(store, "missing.tar.gz"), path.join(bDir, `zan-engine-0.5.13-m${CHROMIUM_VERSION}-darwin-arm64.tar.gz`));
      fs.symlinkSync(sub, path.join(bDir, `zan-engine-0.5.12-m${CHROMIUM_VERSION}-darwin-arm64.tar.gz`));
      const found = discoverBaselines(bDir);
      assert.deepEqual(found["darwin-arm64"].map((x) => x.engineVersion), [`0.5.14-m${CHROMIUM_VERSION}`]);
      assert.deepEqual(found["win32-x64"].map((x) => x.engineVersion), [`0.5.14-m${CHROMIUM_VERSION}`]);
    });
  });

  it("--keep-win-disk / --reuse-win-disk / --no-spot / --machine-types / --win-config forwarding, shelf pionc discovery, and '; allow=...' freeze resume", async () => {
    await withTmp(async (tmp) => {
      // 1. --keep-win-disk & --reuse-win-disk audit + cleanup skipping
      const fxW = sharedFx.winOnly;
      const mac = JSON.parse(fs.readFileSync(path.join(fxW.repo, "engine-manifest.json"), "utf8")).artifacts["darwin-arm64"];
      const cutWin = async ({ opts, now, disks }) => {
        const seen = { winArgs: [], cleanup: 0 };
        const uploaded = new Map([[`https://engine.zan.bz/${mac.url}`, mac.size]]);
        const outDir = path.join(tmp, `keep-${now}`);
        let result, error;
        try {
          result = await runCutHosts({ repo: fxW.repo, version: "0.5.14", platform: "win32-x64", outDir, ...opts }, {
            run: makeCutStub(fxW, { uploaded, disks, onCleanup: () => { seen.cleanup++; return ""; }, onWinBuild: (a) => {
              seen.winArgs.push(a);
              const s = makeSnippet(fxW.repo, fxW.headSha, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN);
              uploaded.set(`https://engine.zan.bz/${s.url}`, s.size);
              fs.writeFileSync(path.join(a[a.indexOf("--out-dir") + 1], "win32-x64.manifest.json"), JSON.stringify(s));
              return "";
            } }),
            getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(uploaded), env: validEnv, nowSec: () => now,
          });
        } catch (e) { error = e; }
        return { result, error, seen, outDir };
      };
      const kept = await cutWin({ opts: { keepWinDisk: true }, now: 1700000901, disks: ["zan-win-rel-0-5-14-1700000901-boot"] });
      assert.equal(kept.error, undefined);
      assert.ok(kept.seen.winArgs[0].includes("--keep-disk") && kept.result.artifacts["win32-x64"].audit.clean);
      const stray = await cutWin({ opts: { keepWinDisk: true }, now: 1700000902, disks: ["zan-win-rel-0-5-14-1700000902-boot", "zan-win-old-boot"] });
      assert.match(stray.error.message, /cleanup=skipped\(--keep-win-disk\)[\s\S]*zan-win-old-boot/);
      assert.equal(stray.seen.cleanup, 0);
      const plain = await cutWin({ opts: {}, now: 1700000903, disks: ["zan-win-rel-0-5-14-1700000903-boot"] });
      assert.equal(plain.seen.cleanup, 1);
      const reuse = await cutWin({ opts: { keepWinDisk: true, reuseWinDisk: "zan-win-rel-0-5-14-1700000901-boot" }, now: 1700000904, disks: ["zan-win-rel-0-5-14-1700000901-boot"] });
      assert.equal(reuse.error, undefined);
      assert.match(reuse.result.artifacts["win32-x64"].keptDisk.destroy, / --reuse-disk zan-win-rel-0-5-14-1700000901-boot$/);
      assert.match((await cutWin({ opts: { reuseWinDisk: "zan-win-x-boot" }, now: 1700000905, disks: [] })).error.message, /Refusing --reuse-win-disk without --keep-win-disk/);

      // 2. --no-spot, --machine-types, --win-config forwarded to build AND cleanup
      const customCfg = path.join(tmp, "custom-win.json");
      fs.copyFileSync(path.join(fxW.repo, "engine/gcp/win-release.json"), customCfg);
      const winCalls = [];
      await assert.rejects(() => runCutHosts({
        repo: fxW.repo, version: "0.5.30", platform: "win32-x64", outDir: path.join(tmp, "nospot"),
        noSpot: true, machineTypes: "c2d-highcpu-56,c2d-highcpu-32", winConfig: customCfg,
        skipFreeze: true, allowOpenEnginePrs: "test", externalGithubCoordination: true,
      }, {
        run: makeCutStub(fxW),
        runAsync: async (c, a) => {
          if (String(a[0] || "").endsWith("gcp-win-release.mjs")) { winCalls.push(a); if (!a.includes("--cleanup")) throw new Error("gcp fail"); }
          return "";
        },
        getFreeBytes: plentyDisk, env: validEnv, fetchImpl: async (u) => (u.includes("darwin-arm64") ? resp(200, 1000) : resp(404)),
      }), /gcp fail/);
      assert.equal(winCalls.length, 2);
      assert.ok(winCalls[0].includes("--no-spot") && winCalls[0][winCalls[0].indexOf("--machine-types") + 1] === "c2d-highcpu-56,c2d-highcpu-32");
      assert.equal(winCalls[1][winCalls[1].indexOf("--config") + 1], path.resolve(customCfg));

      // 3. Shelf prebuilt/local pionc discovery
      const fxP = createFixtureRepo({ driftMode: "both" });
      try {
        const fakeHome = path.join(fxP.tmp, "home"), shortSha = TEST_PION_REV.slice(0, 10);
        const preOut = path.join(fakeHome, ".cache/shelf", `pion-${shortSha}-prebuilt/out`);
        const locOut = path.join(fakeHome, ".cache/shelf", `pion-${shortSha}/out`);
        fs.mkdirSync(preOut, { recursive: true }); fs.mkdirSync(locOut, { recursive: true });
        const binName = process.platform === "win32" ? "pionc_win_s3.exe" : "pionc2";
        const preBin = path.join(preOut, binName), preQbe = path.join(preOut, process.platform === "win32" ? "qbe.exe" : "qbe"), preRt = path.join(preOut, "libpionrt.a"), locBin = path.join(locOut, binName);
        fs.writeFileSync(preBin, "#!/bin/sh\nexit 0\n", { mode: 0o755 }); fs.writeFileSync(preQbe, "#!/bin/sh\nexit 0\n", { mode: 0o755 });
        fs.writeFileSync(preRt, "rtlib"); fs.writeFileSync(locBin, "#!/bin/sh\nexit 0\n", { mode: 0o755 });
        const repoPionDir = path.join(fxP.repo, "ui/deps/pion");
        fs.mkdirSync(path.join(repoPionDir, "std/os"), { recursive: true });
        fs.writeFileSync(path.join(repoPionDir, "std/os/pion.toml"), 'name = "os"\n');
        fs.appendFileSync(path.join(fxP.repo, ".git/info/exclude"), "\nui/deps/\n");
        const noPathEnv = { CLOUDFLARE_ACCOUNT_ID: "acct", ZAN_ENGINE_CF_API_TOKEN: "tok", PATH: "" };
        const obs = {}, upP = new Map(), baseP = makeCutStub(fxP, { uploaded: upP });
        const dryPre = await runCutHosts({ repo: fxP.repo, version: "0.5.14", outDir: path.join(fxP.tmp, "out"), dryRun: true }, { run: baseP, getFreeBytes: plentyDisk, fetchImpl: head404, env: noPathEnv, homeDir: fakeHome });
        assert.equal(dryPre.pionc, preBin); assert.equal(dryPre.pioncSource, "shelf:prebuilt");
        await runCutHosts({ repo: fxP.repo, version: "0.5.14", outDir: path.join(fxP.tmp, "out") }, {
          run: baseP, runAsync: async (c, a, o) => { if (a[0]?.endsWith("build-mac-host.mjs")) obs.mac = o?.env; if (a[0]?.endsWith("gcp-win-release.mjs")) obs.win = o?.env; return baseP(c, a, o); },
          getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(upP), env: noPathEnv, homeDir: fakeHome,
        });
        assert.equal(obs.mac?.PIONC, preBin); assert.equal(obs.mac?.PION_QBE, preQbe); assert.equal(obs.mac?.PION_SRC, repoPionDir);
        assert.equal(obs.win?.PIONC, preBin); assert.equal(obs.win?.PION_QBE, preQbe); assert.equal(obs.win?.PION_SRC, repoPionDir);
        if (process.platform !== "win32") {
          assert.equal(obs.mac?.PION_RT_LIB, preRt);
          assert.equal(obs.win?.PION_RT_LIB, preRt);
        }
        fs.rmSync(preBin, { force: true });
        const dryLoc = await runCutHosts({ repo: fxP.repo, version: "0.5.14", outDir: path.join(fxP.tmp, "out2"), dryRun: true }, { run: baseP, getFreeBytes: plentyDisk, fetchImpl: head404, env: noPathEnv, homeDir: fakeHome });
        assert.equal(dryLoc.pionc, locBin); assert.equal(dryLoc.pioncSource, "shelf:local");
      } finally { fxP.cleanup(); }

      // 4. Freeze resume with '; allow=...' suffix vs other version / non-';' suffix
      const fxB = sharedFx.both;
      const makeFreezeRun = (holder, up) => makeCutStub(fxB, {
        uploaded: up,
        onGh: (a) => {
          if (a[0] === "api" && a.includes("POST") && a.some((x) => x.includes("ZAN_ENGINE_FREEZE"))) throw Object.assign(new Error("HTTP 409"), { stderr: "already exists" });
          if (a[0] === "variable" && a[1] === "get" && a[2] === "ZAN_ENGINE_FREEZE") return `${holder}\n`;
        },
      });
      const upAllow = new Map();
      const okAllow = await runCutHosts({ repo: fxB.repo, version: "0.5.14", platform: "darwin-arm64", outDir: path.join(tmp, "allow-ok") }, {
        run: makeFreezeRun("Cutting Zan 0.5.14 hosts; allow=1406,1407", upAllow), getFreeBytes: plentyDisk, env: validEnv, fetchImpl: makeStatefulHead(upAllow), nowSec: () => 1700001001,
      });
      assert.equal(okAllow.freezeSet, true);
      for (const badHolder of ["Cutting Zan 0.5.13 hosts; allow=1406", "Cutting Zan 0.5.14 hosts manual override"]) {
        await assert.rejects(() => runCutHosts({ repo: fxB.repo, version: "0.5.14", platform: "darwin-arm64", outDir: path.join(tmp, "allow-bad") }, {
          run: makeFreezeRun(badHolder, new Map()), getFreeBytes: plentyDisk, env: validEnv, fetchImpl: head404, nowSec: () => 1700001002,
        }), /already held/);
      }
    });
  });

  it("--upload-symbols / --no-upload-symbols: CLI validation, release-profile default matrix, fail-fast Sentry preflight, token isolation, and single-platform scoping", async () => {
    // 1. CLI mutual exclusion, value rejection, subcommand scoping, and programmatic type validation
    assert.throws(
      () => parseCliArgs(["cut-hosts", "--version", "0.5.14", "--upload-symbols", "--no-upload-symbols"]),
      /Cannot specify both --upload-symbols and --no-upload-symbols/,
    );
    assert.throws(
      () => parseCliArgs(["cut-hosts", "--version", "0.5.14", "--upload-symbols=true"]),
      /Unknown argument: --upload-symbols=true/,
    );
    assert.throws(
      () => parseCliArgs(["cut-hosts", "--version", "0.5.14", "--no-upload-symbols=false"]),
      /Unknown argument: --no-upload-symbols=false/,
    );
    assert.throws(
      () => parseCliArgs(["plan", "--upload-symbols"]),
      /not allowed for subcommand "plan"/,
    );
    assert.equal(parseCliArgs(["cut-hosts", "--version", "0.5.14"]).opts.uploadSymbols, undefined);
    assert.equal(parseCliArgs(["cut-hosts", "--version", "0.5.14", "--upload-symbols"]).opts.uploadSymbols, true);
    assert.equal(parseCliArgs(["cut-hosts", "--version", "0.5.14", "--no-upload-symbols"]).opts.uploadSymbols, false);

    const helpLines = [];
    await main(["--help"], { log: (s) => helpLines.push(s) });
    assert.match(helpLines.join("\n"), /--upload-symbols.*--no-upload-symbols/);

    let invalidCalls = 0;
    const failRun = () => { invalidCalls++; throw new Error("must not run"); };
    for (const badOpts of [
      { uploadSymbols: "true" },
      { uploadSymbols: 1 },
      { uploadSymbols: null },
      { noUploadSymbols: "true" },
      { uploadSymbols: true, noUploadSymbols: true },
      { uploadSymbols: false, noUploadSymbols: false },
      { uploadSymbols: false, noUploadSymbols: true },
      { uploadSymbols: true, noUploadSymbols: false },
    ]) {
      await assert.rejects(
        () => runCutHosts({ repo: sharedFx.both.repo, version: "0.5.14", ...badOpts }, { run: failRun, getFreeBytes: plentyDisk, env: validEnv }),
        /Invalid (?:uploadSymbols|noUploadSymbols)|Cannot specify both/,
      );
    }
    assert.equal(invalidCalls, 0);

    // 2. Fixture repo with release profile + releaseSnapshot for full matrix
    const fx = createFixtureRepo({ driftMode: "none" });
    try {
      writeFile(fx.repo, "engine/gn/profiles/release.gn", "is_official_build = true\nsymbol_level = 1\n");
      const winCfgPath = path.join(fx.repo, "engine/gcp/win-release.json");
      const winCfg = JSON.parse(fs.readFileSync(winCfgPath, "utf8"));
      winCfg.releaseSnapshot = "zan-release-warm-snap";
      fs.writeFileSync(winCfgPath, JSON.stringify(winCfg, null, 2));
      git(fx.repo, ["add", "engine/gn/profiles/release.gn", "engine/gcp/win-release.json"]);
      git(fx.repo, ["commit", "-q", "-m", "add release profile & snapshot"]);
      const pinSha = git(fx.repo, ["rev-parse", "HEAD"]);
      const mPath = path.join(fx.repo, "engine-manifest.json");
      const m = JSON.parse(fs.readFileSync(mPath, "utf8"));
      m.artifacts["darwin-arm64"].build = recordFor(fx.repo, pinSha, "darwin-arm64", SHA_MAC_1, "receipt", "release");
      m.artifacts["win32-x64"].build = recordFor(fx.repo, pinSha, "win32-x64", SHA_WIN_1, "receipt", "release");
      fs.writeFileSync(mPath, JSON.stringify(m, null, 2));
      git(fx.repo, ["add", "engine-manifest.json"]);
      git(fx.repo, ["commit", "-q", "-m", "pin release hosts"]);
      writeFile(fx.repo, "engine/overlay/chrome/browser/ui/zan/stub.cc", "// v4 release drift\n");
      git(fx.repo, ["add", "engine/overlay/chrome/browser/ui/zan/stub.cc"]);
      git(fx.repo, ["commit", "-q", "-m", "engine drift"]);
      fx.headSha = git(fx.repo, ["rev-parse", "HEAD"]);
      git(fx.repo, ["update-ref", "refs/remotes/origin/main", fx.headSha]);

      const SECRET = "super-secret-tok";
      const fullSentryEnv = { ...validEnv, SENTRY_AUTH_TOKEN: SECRET, SENTRY_ORG: "afk-surf", SENTRY_PROJECT: "zan-browser" };

      // 2a. Fail-fast preflight before ZAN_ENGINE_FREEZE (0 gh writes), Mac build (0), Win build (0)
      for (const [label, partialEnv] of [
        ["missing token", { SENTRY_ORG: "afk-surf", SENTRY_PROJECT: "zan-browser" }],
        ["missing org", { SENTRY_AUTH_TOKEN: SECRET, SENTRY_PROJECT: "zan-browser" }],
        ["missing project", { SENTRY_AUTH_TOKEN: SECRET, SENTRY_ORG: "afk-surf" }],
        ["whitespace-only token", { SENTRY_AUTH_TOKEN: "   ", SENTRY_ORG: "afk-surf", SENTRY_PROJECT: "zan-browser" }],
        ["whitespace-only org", { SENTRY_AUTH_TOKEN: SECRET, SENTRY_ORG: "\t ", SENTRY_PROJECT: "zan-browser" }],
      ]) {
        let ghWrites = 0, macBuilds = 0, winBuilds = 0;
        const stub = makeCutStub(fx, {
          onGh: (a) => {
            if (a[0] === "api" && a.includes("POST")) { ghWrites++; return ""; }
            if (a[0] === "variable") { ghWrites++; return ""; }
          },
          onMacBuild: () => { macBuilds++; throw new Error("must not build mac"); },
          onWinBuild: () => { winBuilds++; throw new Error("must not build win"); },
        });
        await assert.rejects(
          () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, `ff-${label}`), gnProfile: "release" }, {
            run: stub, getFreeBytes: plentyDisk, fetchImpl: head404, env: { ...validEnv, ...partialEnv },
          }),
          /--upload-symbols requires/,
          label,
        );
        assert.equal(ghWrites, 0, `${label}: 0 gh writes`);
        assert.equal(macBuilds, 0, `${label}: 0 mac builds`);
        assert.equal(winBuilds, 0, `${label}: 0 win builds`);
      }

      // 2b. --dry-run does not throw on missing Sentry env, reports uploadSymbols + sentryEnvReady, never leaks token
      const dryMissing = await runCutHosts(
        { repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "dry-miss"), gnProfile: "release", dryRun: true },
        { run: makeCutStub(fx), getFreeBytes: plentyDisk, fetchImpl: head404, env: { ...validEnv, SENTRY_AUTH_TOKEN: SECRET } },
      );
      assert.deepEqual(dryMissing.uploadSymbols, { "darwin-arm64": true, "win32-x64": true });
      assert.equal(dryMissing.sentryEnvReady, false);
      assert.equal(JSON.stringify(dryMissing).includes(SECRET), false);

      const dryReady = await runCutHosts(
        { repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "dry-ready"), gnProfile: "release", dryRun: true },
        { run: makeCutStub(fx), getFreeBytes: plentyDisk, fetchImpl: head404, env: fullSentryEnv },
      );
      assert.deepEqual(dryReady.uploadSymbols, { "darwin-arm64": true, "win32-x64": true });
      assert.equal(dryReady.sentryEnvReady, true);
      assert.equal(JSON.stringify(dryReady).includes(SECRET), false);

      // 2c. Inherited gnProfile="release" from engine-manifest.json (no explicit --gn-profile) -> both Mac + Win get --upload-symbols + token isolation
      const makeObservingRunner = (upMap, { failWin = false, macProfile = "release", winProfile = "release" } = {}) => {
        const obs = { git: [], gh: [], gcloud: [], upload: [], mac: [], win: [], cleanup: [] };
        const base = makeCutStub(fx, {
          uploaded: upMap,
          macProfile,
          winProfile,
          onGh: (a, o) => { obs.gh.push({ args: a, env: o?.env }); },
          onGcloud: (a, o) => { obs.gcloud.push({ args: a, env: o?.env }); },
          onMacBuild: (a, o) => {
            obs.mac.push({ args: a, env: o?.env });
            fs.writeFileSync(a[a.indexOf("--manifest-out") + 1], JSON.stringify(makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC, macProfile)));
            return "";
          },
          onUpload: (a, o) => {
            obs.upload.push({ args: a, env: o?.env });
            for (let i = 0; i < a.length; i++) {
              if (a[i] === "--file" && a[i + 1]) {
                upMap.set(`https://engine.zan.bz/${a[i + 1].slice(a[i + 1].lastIndexOf(":") + 1)}`, 123456);
              }
            }
            return "[]";
          },
          onWinBuild: (a, o) => {
            obs.win.push({ args: a, env: o?.env });
            if (failWin) throw new Error("simulated win fail for cleanup env check");
            const s = makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN, winProfile);
            upMap.set(`https://engine.zan.bz/${s.url}`, s.size);
            fs.writeFileSync(path.join(a[a.indexOf("--out-dir") + 1], "win32-x64.manifest.json"), JSON.stringify(s));
            return "";
          },
          onCleanup: (a, o) => { obs.cleanup.push({ args: a, env: o?.env }); return ""; },
        });
        const wrappedRun = (cmd, args, opts) => {
          if (cmd === "git") obs.git.push({ args, env: opts?.env });
          return base(cmd, args, opts);
        };
        return { obs, run: wrappedRun };
      };

      const upInh = new Map();
      const { obs: obsInh, run: runInh } = makeObservingRunner(upInh);
      const resInh = await runCutHosts(
        { repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out-inh") },
        { run: runInh, getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(upInh), env: fullSentryEnv, nowSec: () => 1700001100 },
      );
      assert.deepEqual(resInh.uploadSymbols, { "darwin-arm64": true, "win32-x64": true });
      assert.equal(obsInh.mac[0].args.includes("--upload-symbols"), true);
      assert.equal(obsInh.win[0].args.includes("--upload-symbols"), true);
      assert.equal(obsInh.mac[0].env?.SENTRY_AUTH_TOKEN, SECRET);
      assert.equal(obsInh.win[0].env?.SENTRY_AUTH_TOKEN, SECRET);
      assert.ok(obsInh.git.length > 0 && obsInh.git.every((c) => !("SENTRY_AUTH_TOKEN" in (c.env || {}))));
      assert.ok(obsInh.gh.length > 0 && obsInh.gh.every((c) => !("SENTRY_AUTH_TOKEN" in (c.env || {}))));
      assert.ok(obsInh.gcloud.length > 0 && obsInh.gcloud.every((c) => !("SENTRY_AUTH_TOKEN" in (c.env || {}))));
      assert.ok(obsInh.upload.length > 0 && obsInh.upload.every((c) => !("SENTRY_AUTH_TOKEN" in (c.env || {}))));

      // 2d. Win failure triggers --cleanup WITHOUT SENTRY_AUTH_TOKEN
      const upFail = new Map();
      const { obs: obsFail, run: runFail } = makeObservingRunner(upFail, { failWin: true });
      await assert.rejects(
        () => runCutHosts(
          { repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out-cleanup-iso"), gnProfile: "release" },
          { run: runFail, getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(upFail), env: fullSentryEnv, nowSec: () => 1700001101 },
        ),
        /simulated win fail/,
      );
      assert.equal(obsFail.win[0].env?.SENTRY_AUTH_TOKEN, SECRET);
      assert.equal(obsFail.cleanup.length, 1);
      assert.equal("SENTRY_AUTH_TOKEN" in (obsFail.cleanup[0].env || {}), false);

      // 2e. --gn-profile release --no-upload-symbols -> skips Sentry validation, omits --upload-symbols, strips token from Mac & Win too
      const upNoSym = new Map();
      const { obs: obsNoSym, run: runNoSym } = makeObservingRunner(upNoSym);
      const resNoSym = await runCutHosts(
        { repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out-nosym"), gnProfile: "release", uploadSymbols: false },
        { run: runNoSym, getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(upNoSym), env: { ...validEnv, SENTRY_AUTH_TOKEN: SECRET }, nowSec: () => 1700001102 },
      );
      assert.deepEqual(resNoSym.uploadSymbols, { "darwin-arm64": false, "win32-x64": false });
      assert.equal(obsNoSym.mac[0].args.includes("--upload-symbols"), false);
      assert.equal(obsNoSym.win[0].args.includes("--upload-symbols"), false);
      assert.equal("SENTRY_AUTH_TOKEN" in (obsNoSym.mac[0].env || {}), false);
      assert.equal("SENTRY_AUTH_TOKEN" in (obsNoSym.win[0].env || {}), false);

      // 2f. --gn-profile default (no flag) -> neither platform uploads symbols and token is stripped
      const upDef = new Map();
      const { obs: obsDef, run: runDef } = makeObservingRunner(upDef, { macProfile: "default", winProfile: "default" });
      await runCutHosts(
        { repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out-def"), gnProfile: "default" },
        { run: runDef, getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(upDef), env: { ...validEnv, SENTRY_AUTH_TOKEN: SECRET }, nowSec: () => 1700001103 },
      );
      assert.equal(obsDef.mac[0].args.includes("--upload-symbols"), false);
      assert.equal(obsDef.win[0].args.includes("--upload-symbols"), false);
      assert.equal("SENTRY_AUTH_TOKEN" in (obsDef.mac[0].env || {}), false);
      assert.equal("SENTRY_AUTH_TOKEN" in (obsDef.win[0].env || {}), false);

      // 2g. --gn-profile default --upload-symbols -> explicitly enabled, validates Sentry env, forwards --upload-symbols + token
      await assert.rejects(
        () => runCutHosts(
          { repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out-def-sym-fail"), gnProfile: "default", uploadSymbols: true },
          { run: makeCutStub(fx), getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv },
        ),
        /--upload-symbols requires/,
      );
      const upDefSym = new Map();
      const { obs: obsDefSym, run: runDefSym } = makeObservingRunner(upDefSym, { macProfile: "default", winProfile: "default" });
      await runCutHosts(
        { repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out-def-sym-ok"), gnProfile: "default", uploadSymbols: true },
        { run: runDefSym, getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(upDefSym), env: fullSentryEnv, nowSec: () => 1700001104 },
      );
      assert.equal(obsDefSym.mac[0].args.includes("--upload-symbols"), true);
      assert.equal(obsDefSym.win[0].args.includes("--upload-symbols"), true);
      assert.equal(obsDefSym.mac[0].env?.SENTRY_AUTH_TOKEN, SECRET);
      assert.equal(obsDefSym.win[0].env?.SENTRY_AUTH_TOKEN, SECRET);

      // 2h. Single-platform --platform darwin-arm64: only Mac gets uploadSymbols=true
      const dryMacOnly = await runCutHosts(
        { repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: path.join(fx.tmp, "dry-mac-only"), dryRun: true },
        { run: makeCutStub(fx), getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv },
      );
      assert.deepEqual(dryMacOnly.uploadSymbols, { "darwin-arm64": true, "win32-x64": false });

      // 2i. Staged reuse (tryReuseVerifiedSnippet) strips SENTRY_AUTH_TOKEN on backfill R2 upload and GCP audit
      const outReuse = path.join(fx.tmp, "out-reuse-iso");
      const winStage = path.join(outReuse, ".staging", "win-rel-0.5.14-100");
      fs.mkdirSync(winStage, { recursive: true });
      const winBytes = Buffer.from("win-host-bytes"), deltaBytes = Buffer.from("win-delta-bytes");
      const deltaRel = `0.5.14-m${CHROMIUM_VERSION}/deltas/win32-x64-from-0.5.13.zdelta`;
      const winSnip = {
        ...makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", sha256Of(winBytes), TREE_WIN, "release"),
        size: winBytes.length,
        deltas: [{ url: deltaRel, sha256: sha256Of(deltaBytes), size: deltaBytes.length }],
      };
      const macBytes = Buffer.from("mac-host-bytes");
      const macSnip = { ...makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", sha256Of(macBytes), TREE_MAC, "release"), size: macBytes.length };
      fs.writeFileSync(path.join(outReuse, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(macSnip));
      fs.writeFileSync(path.join(winStage, "win32-x64.manifest.json"), JSON.stringify(winSnip));
      fs.writeFileSync(path.join(winStage, path.basename(deltaRel)), deltaBytes);
      const reuseR2 = new Map([
        [`https://engine.zan.bz/${macSnip.url}`, macBytes],
        [`https://engine.zan.bz/${winSnip.url}`, winBytes],
      ]);
      const reuseEnvs = [];
      const runReuseIso = makeCutStub(fx, {
        onMacBuild: () => { throw new Error("must reuse mac"); },
        onWinBuild: () => { throw new Error("must reuse win"); },
        onUpload: (a, o) => {
          reuseEnvs.push({ kind: "upload", env: o?.env });
          reuseR2.set(`https://engine.zan.bz/${deltaRel}`, deltaBytes);
          return "[]";
        },
        onGcloud: (a, o) => { reuseEnvs.push({ kind: "gcloud", env: o?.env }); },
      });
      const resReuse = await runCutHosts(
        { repo: fx.repo, version: "0.5.14", outDir: outReuse },
        { run: runReuseIso, getFreeBytes: plentyDisk, fetchImpl: mockR2Fetch(reuseR2), env: fullSentryEnv },
      );
      assert.equal(resReuse.artifacts["win32-x64"].recoveredFromStaging, true);
      assert.ok(reuseEnvs.some((e) => e.kind === "upload"));
      assert.ok(reuseEnvs.every((e) => !("SENTRY_AUTH_TOKEN" in (e.env || {}))));
    } finally { fx.cleanup(); }

    // 3. Single-platform drift (win-only): Mac has release in manifest (0 drift), Win has default (drifted) -> neither requires Sentry env
    const fxWinOnly = createFixtureRepo({ driftMode: "none" });
    try {
      writeFile(fxWinOnly.repo, "engine/gn/profiles/release.gn", "is_official_build = true\nsymbol_level = 1\n");
      git(fxWinOnly.repo, ["add", "engine/gn/profiles/release.gn"]);
      git(fxWinOnly.repo, ["commit", "-q", "-m", "add release profile"]);
      const pinSha = git(fxWinOnly.repo, ["rev-parse", "HEAD"]);
      const mPath = path.join(fxWinOnly.repo, "engine-manifest.json");
      const m = JSON.parse(fs.readFileSync(mPath, "utf8"));
      m.artifacts["darwin-arm64"].build = recordFor(fxWinOnly.repo, pinSha, "darwin-arm64", SHA_MAC_1, "receipt", "release");
      m.artifacts["win32-x64"].build = recordFor(fxWinOnly.repo, pinSha, "win32-x64", SHA_WIN_1, "receipt", "default");
      fs.writeFileSync(mPath, JSON.stringify(m, null, 2));
      git(fxWinOnly.repo, ["add", "engine-manifest.json"]);
      git(fxWinOnly.repo, ["commit", "-q", "-m", "pin mixed"]);
      writeFile(fxWinOnly.repo, "engine/gn/win.gn", 'target_cpu = "x64"\n# win only drift\n');
      git(fxWinOnly.repo, ["add", "engine/gn/win.gn"]);
      git(fxWinOnly.repo, ["commit", "-q", "-m", "win drift"]);
      fxWinOnly.headSha = git(fxWinOnly.repo, ["rev-parse", "HEAD"]);
      git(fxWinOnly.repo, ["update-ref", "refs/remotes/origin/main", fxWinOnly.headSha]);

      const macUrl = `https://engine.zan.bz/${m.artifacts["darwin-arm64"].url}`;
      const upWo = new Map([[macUrl, m.artifacts["darwin-arm64"].size]]);
      const winArgs = [];
      const resWo = await runCutHosts(
        { repo: fxWinOnly.repo, version: "0.5.14", outDir: path.join(fxWinOnly.tmp, "out-wo") },
        {
          run: makeCutStub(fxWinOnly, {
            uploaded: upWo,
            onMacBuild: () => { throw new Error("mac has 0 drift"); },
            onWinBuild: (a) => {
              winArgs.push(a);
              const s = makeSnippet(fxWinOnly.repo, fxWinOnly.headSha, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN, "default");
              upWo.set(`https://engine.zan.bz/${s.url}`, s.size);
              fs.writeFileSync(path.join(a[a.indexOf("--out-dir") + 1], "win32-x64.manifest.json"), JSON.stringify(s));
              return "";
            },
          }),
          getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(upWo), env: validEnv, nowSec: () => 1700001200,
        },
      );
      assert.deepEqual(resWo.uploadSymbols, { "darwin-arm64": false, "win32-x64": false });
      assert.equal(winArgs[0].includes("--upload-symbols"), false);
    } finally { fxWinOnly.cleanup(); }

    // 4. Real-subprocess env contract: direct execFileSync("git", ...) in plan, cut-hosts --dry-run, prepare, and detectGitHubRepoSlug never inherits SENTRY_AUTH_TOKEN
    await withTmp(async (tmp) => {
      const realGit = execFileSync(process.platform === "win32" ? "where" : "which", ["git"], { encoding: "utf8" })
        .trim()
        .split(/\r?\n/)[0]
        .trim();
      const fakeBinDir = path.join(tmp, "fake-bin");
      fs.mkdirSync(fakeBinDir, { recursive: true });
      const logFile = path.join(tmp, "git-probe.ndjson");
      const fakeGitJs = path.join(tmp, "fake-git.mjs");
      fs.writeFileSync(
        fakeGitJs,
        `import { spawnSync } from "node:child_process";
import fs from "node:fs";
const hasSentryToken = "SENTRY_AUTH_TOKEN" in process.env;
fs.appendFileSync(process.env.GIT_PROBE_LOG, JSON.stringify({ argv: process.argv.slice(2), hasSentryToken }) + "\\n");
if (hasSentryToken) {
  process.stderr.write("LEAKED_SENTRY_AUTH_TOKEN\\n");
  process.exit(99);
}
const res = spawnSync(process.env.REAL_GIT, process.argv.slice(2), { stdio: "inherit" });
process.exit(res.status ?? 1);
`,
        "utf8",
      );
      if (process.platform === "win32") {
        fs.writeFileSync(path.join(fakeBinDir, "git.cmd"), `@echo off\r\n"${process.execPath}" "${fakeGitJs}" %*\r\n`, "utf8");
      } else {
        const wrapper = path.join(fakeBinDir, "git");
        fs.writeFileSync(wrapper, `#!/bin/sh\nexec "${process.execPath}" "${fakeGitJs}" "$@"\n`, { mode: 0o755 });
      }

      const releaseCutUrl = new URL("./release-cut.mjs", import.meta.url).href;
      const changelogUrl = new URL("./check-changelog-drift.mjs", import.meta.url).href;
      const probeScript = `
import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import { runPlan, runCutHosts, runPrepare } from ${JSON.stringify(releaseCutUrl)};
import { detectGitHubRepoSlug } from ${JSON.stringify(changelogUrl)};

const repoBoth = process.env.PROBE_REPO_BOTH;
const repoNone = process.env.PROBE_REPO_NONE;
const headNone = process.env.PROBE_HEAD_NONE;
const outDir = process.env.PROBE_OUT_DIR;
const pioncBin = process.env.PROBE_PIONC;

assert.equal(detectGitHubRepoSlug(repoBoth), "AFK-surf/zan");

const emptyGh = (cmd, args) => {
  if (cmd === "gh" && args[1] === "graphql") {
    return JSON.stringify({ data: { repository: { pullRequests: { pageInfo: { hasNextPage: false, endCursor: null }, nodes: [] } } } });
  }
  if (cmd === "gh" && args[0] === "issue") return "[]";
  throw new Error("unexpected run: " + cmd + " " + args.join(" "));
};
const planRes = await runPlan({ repo: repoBoth }, { run: emptyGh });
assert.equal(planRes.channel, "Full-Host");

const head404 = async () => ({ status: 404, headers: { get: () => null }, body: { cancel: async () => {} } });
const cutRes = await runCutHosts(
  {
    repo: repoBoth, version: "0.5.14", outDir, platform: "darwin-arm64", dryRun: true,
    externalGithubCoordination: true, skipFreeze: true, allowOpenEnginePrs: "probe",
  },
  {
    run: (cmd, args, opts) => {
      if (cmd === "git" && args.includes("ls-remote")) return process.env.PROBE_HEAD_BOTH + "\\trefs/heads/main\\n";
      if (cmd === "git") return execFileSync(cmd, args, { encoding: "utf8", ...opts });
      throw new Error("unexpected run: " + cmd + " " + args.join(" "));
    },
    getFreeBytes: () => 80 * 1024 ** 3,
    fetchImpl: head404,
    env: { ...process.env, CLOUDFLARE_ACCOUNT_ID: "acct", ZAN_ENGINE_CF_API_TOKEN: "tok", PIONC: pioncBin },
  },
);
assert.equal(cutRes.dryRun, true);

const prepRes = await runPrepare(
  { repo: repoNone, version: "0.5.14", updateManifest: true, dryRun: true },
  {
    run: (cmd, args) => {
      if (cmd === "git" && args.includes("ls-remote")) return headNone + "\\trefs/heads/main\\n";
      return "";
    },
  },
);
assert.equal(prepRes.mode, "UI-only");
`;
      const probeEnv = {
        ...process.env,
        PATH: `${fakeBinDir}${path.delimiter}${process.env.PATH || ""}`,
        SENTRY_AUTH_TOKEN: "super-secret-leak-probe",
        GIT_PROBE_LOG: logFile,
        REAL_GIT: realGit,
        PROBE_REPO_BOTH: sharedFx.both.repo,
        PROBE_HEAD_BOTH: sharedFx.both.headSha,
        PROBE_REPO_NONE: sharedFx.none.repo,
        PROBE_HEAD_NONE: sharedFx.none.headSha,
        PROBE_OUT_DIR: path.join(tmp, "out"),
        PROBE_PIONC: testPioncBin,
      };
      delete probeEnv.GITHUB_REPOSITORY;

      const child = spawnSync(process.execPath, ["--input-type=module", "-e", probeScript], {
        env: probeEnv,
        encoding: "utf8",
      });
      assert.equal(child.status, 0, `probe child failed:\nstdout: ${child.stdout}\nstderr: ${child.stderr}`);
      const entries = fs
        .readFileSync(logFile, "utf8")
        .trim()
        .split(/\r?\n/)
        .map((line) => JSON.parse(line));
      assert.ok(entries.length >= 10, `expected >= 10 real git calls, got ${entries.length}`);
      assert.ok(entries.some((e) => e.argv.includes("remote") && e.argv.includes("get-url")), "must exercise detectGitHubRepoSlug git remote get-url");
      assert.ok(entries.some((e) => e.argv.includes("show")), "must exercise engine-build-id showAt");
      assert.ok(entries.some((e) => e.argv.includes("diff")), "must exercise engine-build-id engineDrift");
      assert.ok(entries.some((e) => e.argv.includes("merge-base")), "must exercise runPrepare isAncestor");
      assert.ok(entries.some((e) => e.argv.includes("status")), "must exercise runCutHosts git status");
      assert.equal(
        entries.filter((e) => e.hasSentryToken).length,
        0,
        `expected 0 git invocations with SENTRY_AUTH_TOKEN, saw: ${JSON.stringify(entries.filter((e) => e.hasSentryToken))}`,
      );
    });
  });
});

describe("release-cut prepare, --gn-profile, --defer-host, and origin/main drift", () => {
  it("--update-manifest --dry-run, --dispatch-dry-run freeze ownership, active run guard, and auto-rerun failed PR Red-Lines", async () => {
    // 1. --update-manifest --dry-run validates candidate manifest without mutating engine-manifest.json
    const fxBoth = createFixtureRepo({ driftMode: "both" });
    try {
      writeFile(fxBoth.repo, "CHANGELOG.md", "# Changelog\n\n## [0.5.14] - 2026-12-21\n\n### UI\n- Overlay fix (#961)\n\n### Engine\n- Rebuilt hosts.\n");
      const before = fs.readFileSync(path.join(fxBoth.repo, "engine-manifest.json"), "utf8");
      const mDir = path.join(fxBoth.tmp, "manifests"); fs.mkdirSync(mDir);
      fs.writeFileSync(path.join(mDir, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(makeSnippet(fxBoth.repo, fxBoth.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC)));
      fs.writeFileSync(path.join(mDir, "0.5.14-win32-x64.manifest.json"), JSON.stringify(makeSnippet(fxBoth.repo, fxBoth.headSha, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN)));
      const res = await runPrepare({ repo: fxBoth.repo, version: "0.5.14", manifestDir: mDir, updateManifest: true, dryRun: true }, {
        run: (c, a, o) => (c === "git" && a.includes("ls-remote") ? `${fxBoth.headSha}\trefs/heads/main\n` : execFileSync(c, a, { encoding: "utf8", ...o })),
      });
      assert.equal(res.mode, "Full-Host"); assert.equal(res.manifestUpdated, false);
      assert.equal(fs.readFileSync(path.join(fxBoth.repo, "engine-manifest.json"), "utf8"), before);
    } finally { fxBoth.cleanup(); }

    // 2. --dispatch-dry-run: remote version mismatch / active release.yml run preserve freeze; matching freeze (including '; allow=...') cleared, other version preserved; double-fail surfaces lockReleaseError
    const fx = sharedFx.none;
    const candidateSha = "a".repeat(40);
    const makePrepRun = ({ remoteVer = "0.5.14", remoteSha = candidateSha, activeRun = false, freezeVal = "Cutting Zan 0.5.14 hosts", publishLockVal = "", publishLockPostConflict = null, pages = [[]], failRuns = new Set(), failLockDel = false, failDispatch = false, ghCalls = [] } = {}) => {
      let currentPublishLock = publishLockVal;
      return (cmd, args, opts) => {
        if (cmd === process.execPath) return execFileSync(cmd, args, { encoding: "utf8", ...opts });
        ghCalls.push(args);
        if (args[0] === "api" && args[1].includes("git/ref/heads/main")) return JSON.stringify({ object: { sha: remoteSha } });
        if (args[0] === "api" && args[1].includes("contents/engine-manifest.json")) return encodeContentsManifest({ appVersion: remoteVer });
        if (args[0] === "api" && args[1].includes("/workflows/release.yml/runs?status=")) {
          return JSON.stringify({ workflow_runs: activeRun && args[1].includes("status=in_progress") ? [{ id: 50666, status: "in_progress", event: "workflow_dispatch", display_title: "Release Zan" }] : [] });
        }
        if (args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) {
          const name = (args.find((a) => a.startsWith("name=")) || "").slice(5);
          const val = (args.find((a) => a.startsWith("value=")) || "").slice(6);
          if (name === "ZAN_RELEASE_PUBLISH_LOCK") {
            if (publishLockPostConflict !== null) {
              currentPublishLock = publishLockPostConflict;
              throw Object.assign(new Error("HTTP 409: Already exists"), { stderr: "Already exists" });
            }
            currentPublishLock = val;
          }
          return "";
        }
        if (args[0] === "variable" && args[1] === "get" && args[2] === "ZAN_RELEASE_PUBLISH_LOCK") return currentPublishLock ? `${currentPublishLock}\n` : "";
        if (args[0] === "variable" && args[1] === "set" && args[2] === "ZAN_RELEASE_PUBLISH_LOCK") {
          const bodyIdx = args.indexOf("--body");
          currentPublishLock = bodyIdx >= 0 ? args[bodyIdx + 1] : "";
          return "";
        }
        if (args[0] === "variable" && args[1] === "get") return `${freezeVal}\n`;
        if (args[0] === "variable" && args[1] === "delete" && args[2] === "ZAN_RELEASE_CUT_LOCK" && failLockDel) throw new Error("lock delete 500");
        if (args[0] === "workflow" && args[1] === "run" && failDispatch) throw new Error("dispatch 502");
        if (args[0] === "api" && args[1] === "graphql") {
          const cArg = args.find((a) => a.startsWith("cursor=")), idx = cArg ? Number(cArg.slice("cursor=p".length)) : 0;
          const hasNext = idx + 1 < pages.length;
          return JSON.stringify({ data: { repository: { pullRequests: { pageInfo: { hasNextPage: hasNext, endCursor: hasNext ? `p${idx + 1}` : null }, nodes: pages[idx] || [] } } } });
        }
        if (args[0] === "run" && args[1] === "rerun") { if (failRuns.has(Number(args[2]))) throw new Error(`HTTP 500 rerunning ${args[2]}`); return ""; }
        return "";
      };
    };

    const callsMis = [];
    await assert.rejects(() => runPrepare({ repo: fx.repo, version: "0.5.14", dispatchDryRun: true }, { run: makePrepRun({ remoteVer: "0.5.13", ghCalls: callsMis }) }), /expected "0\.5\.14"/);
    assert.equal(callsMis.some((a) => a[0] === "variable" && a[1] === "delete" && a[2] === "ZAN_ENGINE_FREEZE"), false);
    assert.equal(callsMis.some((a) => a.some((x) => x.includes("ZAN_RELEASE_PUBLISH_LOCK"))), false);
    const callsAct = [];
    await assert.rejects(() => runPrepare({ repo: fx.repo, version: "0.5.14", dispatchDryRun: true }, { run: makePrepRun({ activeRun: true, ghCalls: callsAct }) }), /active release\.yml run\(s\).*#50666/);
    assert.equal(callsAct.some((a) => a[0] === "variable" && a[1] === "delete" && a[2] === "ZAN_ENGINE_FREEZE"), false);
    assert.equal(callsAct.some((a) => a.some((x) => x.includes("ZAN_RELEASE_PUBLISH_LOCK"))), false);

    // Preserves other version freeze; clears own freeze (plain and '; allow=...') AFTER arming ZAN_RELEASE_PUBLISH_LOCK and forwards --allow-channel-mismatch
    for (const otherFreeze of ["Cutting Zan 0.5.15 hosts", "Cutting Zan 0.5.13 hosts; allow=1406"]) {
      const c = [];
      const r = await runPrepare({ repo: fx.repo, version: "0.5.14", dispatchDryRun: true }, { run: makePrepRun({ freezeVal: otherFreeze, ghCalls: c }) });
      assert.equal(r.freezeCleared, false); assert.equal(r.freezePreserved, otherFreeze);
      assert.equal(r.publishLock, `v0.5.14@${candidateSha}`); assert.equal(r.publishLockSet, true);
      assert.equal(c.some((a) => a[0] === "variable" && a[1] === "delete" && a[2] === "ZAN_ENGINE_FREEZE"), false);
    }
    for (const ownFreeze of ["Cutting Zan 0.5.14 hosts", "Cutting Zan 0.5.14 hosts; allow=1406"]) {
      const c = [];
      const r = await runPrepare({ repo: fx.repo, version: "0.5.14", dispatchDryRun: true, allowChannelMismatch: "Dash outage" }, { run: makePrepRun({ freezeVal: ownFreeze, ghCalls: c }) });
      assert.equal(r.freezeCleared, true); assert.equal(r.freezePreserved, null); assert.equal(r.dryRunDispatched, true);
      assert.equal(r.publishLock, `v0.5.14@${candidateSha}`); assert.equal(r.publishLockSet, true);
      const cutLockIdx = c.findIndex((a) => a[0] === "api" && a.includes("POST") && a.includes("name=ZAN_RELEASE_CUT_LOCK"));
      const refIdx = c.findIndex((a) => a[0] === "api" && a[1].includes("git/ref/heads/main"));
      const setPublishLockIdx = c.findIndex((a) => a[0] === "api" && a.includes("POST") && a.includes("name=ZAN_RELEASE_PUBLISH_LOCK") && a.includes(`value=v0.5.14@${candidateSha}`));
      const delFreezeIdx = c.findIndex((a) => a[0] === "variable" && a[1] === "delete" && a[2] === "ZAN_ENGINE_FREEZE");
      assert.ok(cutLockIdx >= 0 && refIdx > cutLockIdx, `expected main SHA lookup (${refIdx}) inside ZAN_RELEASE_CUT_LOCK (${cutLockIdx})`);
      assert.ok(setPublishLockIdx > refIdx, "expected ZAN_RELEASE_PUBLISH_LOCK creation after main SHA lookup");
      assert.ok(delFreezeIdx > setPublishLockIdx, `expected ZAN_RELEASE_PUBLISH_LOCK (${setPublishLockIdx}) to be set BEFORE deleting ZAN_ENGINE_FREEZE (${delFreezeIdx})`);
      assert.deepEqual(c.find((a) => a[0] === "workflow" && a[1] === "run"), ["workflow", "run", "release.yml", "--ref", "main", "-f", "publish_release=false", "-f", "require_win_signing=true", "-f", `expected_sha=${candidateSha}`, "-f", "allow_channel_mismatch=Dash outage"]);
    }

    // Forwards --allow-size-growth on prepare --dispatch-dry-run (and via CLI) and rejects malformed specs before touching GitHub
    {
      const spec = "win32-x64/installer: Chromium 161 adds new codec support";
      const parsed = parseCliArgs(["prepare", "--version", "0.5.14", "--dispatch-dry-run", "--allow-size-growth", spec]);
      assert.equal(parsed.opts.allowSizeGrowth, spec);
      const parsedPub = parseCliArgs(["publish", "--run-id", "999001", "--allow-size-growth", spec]);
      assert.equal(parsedPub.opts.allowSizeGrowth, spec);

      const c = [];
      const r = await runPrepare({ repo: fx.repo, version: "0.5.14", dispatchDryRun: true, allowSizeGrowth: spec }, { run: makePrepRun({ ghCalls: c }) });
      assert.equal(r.dryRunDispatched, true);
      assert.equal(r.allowSizeGrowth, spec);
      assert.deepEqual(c.find((a) => a[0] === "workflow" && a[1] === "run"), [
        "workflow", "run", "release.yml", "--ref", "main",
        "-f", "publish_release=false", "-f", "require_win_signing=true",
        "-f", `expected_sha=${candidateSha}`, "-f", `allow_size_growth=${spec}`,
      ]);

      const cBad = [];
      await assert.rejects(
        () => runPrepare({ repo: fx.repo, version: "0.5.14", dispatchDryRun: true, allowSizeGrowth: "win32-x64/installer: too short" }, { run: makePrepRun({ ghCalls: cBad }) }),
        /Size allowance must be one line/,
      );
      assert.equal(cBad.length, 0);

      const pubGh = [];
      const pubRes = await runPublish(
        { repo: fx.repo, runId: "999001", confirmPublish: true, allowSizeGrowth: spec },
        { run: makePublishRunner({ ghCalls: pubGh }), fetchImpl: makeLiveLatestFetch() },
      );
      assert.equal(pubRes.dispatched, true);
      assert.equal(pubRes.allowSizeGrowth, spec);
      assert.deepEqual(pubGh.find((a) => a[0] === "workflow" && a[1] === "run"), [
        "workflow", "run", "release.yml", "--ref", "main",
        "-f", "publish_release=true", "-f", "reuse_run_id=999001",
        "-f", `allow_size_growth=${spec}`,
      ]);
    }

    // Fail-closed when ZAN_RELEASE_PUBLISH_LOCK is held by another version or malformed (never overwrites, never clears ZAN_ENGINE_FREEZE, both live and --dry-run)
    for (const badLock of [`v0.5.13@${"b".repeat(40)}`, `v0.5.15@${"b".repeat(40)}`, "not-a-valid-lock"]) {
      for (const isDry of [false, true]) {
        const c = [];
        await assert.rejects(
          () => runPrepare({ repo: fx.repo, version: "0.5.14", dispatchDryRun: true, dryRun: isDry }, { run: makePrepRun({ publishLockVal: badLock, ghCalls: c }) }),
          /ZAN_RELEASE_PUBLISH_LOCK/,
        );
        assert.equal(c.some((a) => a[0] === "api" && a.includes("POST") && a.includes("name=ZAN_RELEASE_PUBLISH_LOCK")), false);
        assert.equal(c.some((a) => a[0] === "variable" && a[1] === "set" && a[2] === "ZAN_RELEASE_PUBLISH_LOCK"), false);
        assert.equal(c.some((a) => a[0] === "variable" && a[1] === "delete" && a[2] === "ZAN_ENGINE_FREEZE"), false);
        assert.equal(c.some((a) => a[0] === "workflow" && a[1] === "run"), false);
      }
    }

    // Same-version publish lock: idempotent when identical SHA, updated via `gh variable set` when advancing SHA, and fail-closed on cross-version 409 race
    {
      const cSame = [];
      const rSame = await runPrepare({ repo: fx.repo, version: "0.5.14", dispatchDryRun: true }, { run: makePrepRun({ publishLockVal: `v0.5.14@${candidateSha}`, ghCalls: cSame }) });
      assert.equal(rSame.publishLock, `v0.5.14@${candidateSha}`); assert.equal(rSame.publishLockSet, false);
      assert.equal(cSame.some((a) => a[0] === "variable" && a[1] === "set" && a[2] === "ZAN_RELEASE_PUBLISH_LOCK"), false);

      const cAdv = [];
      const rAdv = await runPrepare({ repo: fx.repo, version: "0.5.14", dispatchDryRun: true }, { run: makePrepRun({ publishLockVal: `v0.5.14@${"b".repeat(40)}`, ghCalls: cAdv }) });
      assert.equal(rAdv.publishLock, `v0.5.14@${candidateSha}`); assert.equal(rAdv.publishLockSet, true);
      const setIdx = cAdv.findIndex((a) => a[0] === "variable" && a[1] === "set" && a[2] === "ZAN_RELEASE_PUBLISH_LOCK" && a[4] === `v0.5.14@${candidateSha}`);
      const delIdx = cAdv.findIndex((a) => a[0] === "variable" && a[1] === "delete" && a[2] === "ZAN_ENGINE_FREEZE");
      assert.ok(setIdx >= 0 && delIdx > setIdx);

      const cRace = [];
      await assert.rejects(
        () => runPrepare({ repo: fx.repo, version: "0.5.14", dispatchDryRun: true }, { run: makePrepRun({ publishLockPostConflict: `v0.5.15@${"c".repeat(40)}`, ghCalls: cRace }) }),
        /ZAN_RELEASE_PUBLISH_LOCK is already held for v0\.5\.15/,
      );
      assert.equal(cRace.some((a) => a[0] === "variable" && a[1] === "delete" && a[2] === "ZAN_ENGINE_FREEZE"), false);
    }
    let dblErr;
    try { await runPrepare({ repo: fx.repo, version: "0.5.14", dispatchDryRun: true }, { run: makePrepRun({ failLockDel: true, failDispatch: true }) }); } catch (e) { dblErr = e; }
    assert.equal(dblErr.lockReleaseError, "lock delete 500");
    assert.match(dblErr.message, new RegExp(`dispatch 502.*ZAN_RELEASE_PUBLISH_LOCK=v0\\.5\\.14@${candidateSha}.*freezeCleared=true.*lock delete 500.*gh run list.*gh variable delete ZAN_RELEASE_PUBLISH_LOCK`));

    // 3. Auto-rerun failed PR Red-Lines (selection, dedup, partial failure continues, --dry-run 0 writes, --no-rerun-blocked, 0-failure)
    const mkPr = (number, oid, suites, { commitOid = oid, isDraft = false } = {}) => ({
      number, title: `PR #${number}`, headRefName: `feat/pr-${number}`, headRefOid: oid, isDraft,
      commits: { nodes: [{ commit: { oid: commitOid, checkSuites: { nodes: suites } } }] },
    });
    const mkS = (name, id, status, conclusion, event = "pull_request") => ({ status, conclusion, workflowRun: id === null ? null : { databaseId: id, event, workflow: { name } } });
    const p1 = [
      mkPr(101, "a".repeat(40), [mkS(PR_REDLINE_WORKFLOW_NAME, 5001, "COMPLETED", "FAILURE"), mkS("CI", 5002, "COMPLETED", "FAILURE")]),
      mkPr(102, "b".repeat(40), [mkS(PR_REDLINE_WORKFLOW_NAME, 5010, "COMPLETED", "CANCELLED"), mkS(PR_REDLINE_WORKFLOW_NAME, 5011, "COMPLETED", "FAILURE")], { isDraft: true }),
      mkPr(103, "c".repeat(40), [mkS(PR_REDLINE_WORKFLOW_NAME, 5020, "COMPLETED", "FAILURE"), mkS(PR_REDLINE_WORKFLOW_NAME, 5021, "COMPLETED", "SUCCESS")]),
      mkPr(104, "d".repeat(40), [mkS(PR_REDLINE_WORKFLOW_NAME, 5030, "IN_PROGRESS", null)]),
    ];
    const p2 = [
      mkPr(105, "e".repeat(40), [mkS("CI", 5040, "COMPLETED", "FAILURE"), mkS(PR_REDLINE_WORKFLOW_NAME, 5041, "COMPLETED", "SUCCESS")]),
      mkPr(106, "f".repeat(40), [mkS(PR_REDLINE_WORKFLOW_NAME, 5050, "COMPLETED", "FAILURE", "merge_group")]),
      mkPr(107, "1".repeat(40), [mkS(PR_REDLINE_WORKFLOW_NAME, null, "QUEUED", null), mkS(PR_REDLINE_WORKFLOW_NAME, 5060, "COMPLETED", "FAILURE")], { commitOid: "2".repeat(40) }),
      mkPr(108, "a".repeat(40), [mkS(PR_REDLINE_WORKFLOW_NAME, 5001, "COMPLETED", "FAILURE")]),
    ];
    assert.deepEqual(selectFailedRedlineRuns([...p1, ...p2]).map((c) => [c.prNumber, c.runId, c.isDraft]), [[101, 5001, false], [102, 5011, true]]);
    const callsPart = [], logsPart = [];
    await main(["prepare", "--repo", fx.repo, "--version", "0.5.14", "--dispatch-dry-run"], { run: makePrepRun({ pages: [p1, p2], failRuns: new Set([5001]), ghCalls: callsPart }), log: (s) => logsPart.push(s) });
    assert.deepEqual(callsPart.filter((a) => a[0] === "run" && a[1] === "rerun"), [["run", "rerun", "5001", "--repo", "AFK-surf/zan"], ["run", "rerun", "5011", "--repo", "AFK-surf/zan"]]);
    assert.match(logsPart.join("\n"), /triggered 1\/2[\s\S]*WARNING: failed to rerun.*5001/);

    const callsDry = [], logsDry = [];
    await main(["prepare", "--repo", fx.repo, "--version", "0.5.14", "--dispatch-dry-run", "--dry-run"], { run: makePrepRun({ pages: [p1, p2], freezeVal: "Cutting Zan 0.5.14 hosts; allow=1406", ghCalls: callsDry }), log: (s) => logsDry.push(s) });
    assert.equal(callsDry.some((a) => ["rerun", "delete", "run", "set"].includes(a[1]) || a.includes("POST")), false);
    assert.match(logsDry.join("\n"), new RegExp(`would set ZAN_RELEASE_PUBLISH_LOCK=v0\\.5\\.14@${candidateSha}`));
    assert.match(logsDry.join("\n"), /would rerun 2/);

    const callsSkip = [];
    assert.equal((await runPrepare({ repo: fx.repo, version: "0.5.14", dispatchDryRun: true, noRerunBlocked: true }, { run: makePrepRun({ pages: [p1], ghCalls: callsSkip }) })).rerunBlocked.skipped, true);
    assert.equal(callsSkip.some((a) => a[1] === "graphql" || a[1] === "rerun"), false);
    const callsZero = [];
    assert.deepEqual(rerunFreezeBlockedRedlines({ repo: fx.repo, repoSlug: "AFK-surf/zan", dryRun: false }, { run: makePrepRun({ pages: [[p1[2], p1[3]]], ghCalls: callsZero }) }).candidates, []);
    assert.equal(callsZero.some((a) => a[1] === "rerun"), false);
  });

  it("--gn-profile, --deadline-minutes, --allow-profile-downgrade, --defer-host, and origin/main advance guardrails", async () => {
    // 1. plan --gn-profile release & CLI validation
    const planRel = await runPlan({ repo: sharedFx.none.repo, gnProfile: "release" }, { run: (c, a) => (a[1] === "graphql" ? graphqlPrsResponse([]) : "[]") });
    assert.equal(planRel.channel, "Full-Host");
    assert.equal(planRel.platforms["darwin-arm64"].drift[0], "gnProfile default -> release");
    assert.throws(() => parseCliArgs(["plan", "--gn-profile", "bogus"]), /Unsupported --gn-profile/);
    assert.throws(() => parseCliArgs(["cut-hosts", "--version", "0.5.14", "--deadline-minutes", "0"]), /Invalid --deadline-minutes/);
    assert.throws(() => parseCliArgs(["cut-hosts", "--version", "0.5.14", "--win-save-snapshot", "x"]), /not allowed/);

    // 2. Mixed manifest (mac=release, win=default): unset releaseSnapshot blocks before gcloud, preserves per-platform profile, guards prepare against silent downgrade, allows --allow-profile-downgrade
    const fx = createFixtureRepo({ driftMode: "none" });
    try {
      writeFile(fx.repo, "engine/gn/profiles/release.gn", "is_official_build = true\nsymbol_level = 1\n");
      git(fx.repo, ["add", "engine/gn/profiles/release.gn"]); git(fx.repo, ["commit", "-q", "-m", "add release profile"]);
      const pinSha = git(fx.repo, ["rev-parse", "HEAD"]);
      const mPath = path.join(fx.repo, "engine-manifest.json");
      const m = JSON.parse(fs.readFileSync(mPath, "utf8"));
      m.artifacts["darwin-arm64"].build = recordFor(fx.repo, pinSha, "darwin-arm64", SHA_MAC_1, "receipt", "release");
      m.artifacts["win32-x64"].build = recordFor(fx.repo, pinSha, "win32-x64", SHA_WIN_1, "receipt", "default");
      fs.writeFileSync(mPath, JSON.stringify(m, null, 2));
      git(fx.repo, ["add", "engine-manifest.json"]); git(fx.repo, ["commit", "-q", "-m", "pin mixed"]);
      writeFile(fx.repo, "engine/overlay/chrome/browser/ui/zan/stub.cc", "// v3\n");
      git(fx.repo, ["add", "engine/overlay/chrome/browser/ui/zan/stub.cc"]); git(fx.repo, ["commit", "-q", "-m", "drift"]);
      fx.headSha = git(fx.repo, ["rev-parse", "HEAD"]);
      git(fx.repo, ["update-ref", "refs/remotes/origin/main", fx.headSha]);

      let gcSnap = 0;
      await assert.rejects(() => runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "win32-x64", gnProfile: "release", outDir: path.join(fx.tmp, "nosnap") }, {
        run: makeCutStub(fx, { onGcloud: () => { gcSnap++; throw new Error("no gcloud"); } }), getFreeBytes: plentyDisk, env: validEnv,
      }), /releaseSnapshot.*unset/);
      assert.equal(gcSnap, 0);

      // Omitting --gn-profile keeps mac=release, win=default; passing --gn-profile release + --deadline-minutes forwards both and refuses default snippet reuse
      const winCfgPath = path.join(fx.repo, "engine/gcp/win-release.json");
      const winCfg = JSON.parse(fs.readFileSync(winCfgPath, "utf8"));
      winCfg.releaseSnapshot = "zan-release-warm-snap";
      fs.writeFileSync(winCfgPath, JSON.stringify(winCfg, null, 2));
      git(fx.repo, ["add", "engine/gcp/win-release.json"]); git(fx.repo, ["commit", "-q", "-m", "set releaseSnapshot"]);
      fx.headSha = git(fx.repo, ["rev-parse", "HEAD"]);
      git(fx.repo, ["update-ref", "refs/remotes/origin/main", fx.headSha]);

      const outMix = path.join(fx.tmp, "out-mix"), upMix = new Map(), macA = [], winA = [];
      const sentryEnv = { ...validEnv, SENTRY_AUTH_TOKEN: "tok-sentry", SENTRY_ORG: "afk-surf", SENTRY_PROJECT: "zan" };
      await runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: outMix }, {
        run: makeCutStub(fx, {
          uploaded: upMix, macProfile: "release", winProfile: "default",
          onMacBuild: (a) => { macA.push(a); fs.writeFileSync(a[a.indexOf("--manifest-out") + 1], JSON.stringify(makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC, "release"))); return ""; },
          onWinBuild: (a) => { winA.push(a); const s = makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN, "default"); upMix.set(`https://engine.zan.bz/${s.url}`, s.size); fs.writeFileSync(path.join(a[a.indexOf("--out-dir") + 1], "win32-x64.manifest.json"), JSON.stringify(s)); return ""; },
        }),
        getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(upMix), env: sentryEnv, nowSec: () => 1700000950,
      });
      assert.equal(macA[0][macA[0].indexOf("--gn-profile") + 1], "release");
      assert.equal(macA[0].includes("--upload-symbols"), true);
      assert.equal(winA[0].includes("--gn-profile"), false);
      assert.equal(winA[0].includes("--upload-symbols"), false);

      // Seed default Mac snippet; requesting --gn-profile release + --deadline-minutes 58 rebuilds Mac and forwards flags
      const outRel = path.join(fx.tmp, "out-rel"), upRel = new Map(), macR = [], winR = [];
      fs.mkdirSync(outRel);
      fs.writeFileSync(path.join(outRel, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC, "default")));
      const resRel = await runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: outRel, gnProfile: "release", deadlineMinutes: 58 }, {
        run: makeCutStub(fx, {
          uploaded: upRel, macProfile: "release", winProfile: "release",
          onMacBuild: (a) => { macR.push(a); fs.writeFileSync(a[a.indexOf("--manifest-out") + 1], JSON.stringify(makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC, "release"))); return ""; },
          onWinBuild: (a) => { winR.push(a); const s = makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN, "release"); upRel.set(`https://engine.zan.bz/${s.url}`, s.size); fs.writeFileSync(path.join(a[a.indexOf("--out-dir") + 1], "win32-x64.manifest.json"), JSON.stringify(s)); return ""; },
        }),
        getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(upRel), env: sentryEnv, nowSec: () => 1700000951,
      });
      assert.equal(resRel.artifacts["darwin-arm64"].reused, false);
      assert.equal(macR[0].includes("--upload-symbols"), true);
      assert.equal(winR[0].includes("--upload-symbols"), true);
      assert.equal(winR[0][winR[0].indexOf("--deadline-minutes") + 1], "58");

      // prepare silent downgrade guard vs --allow-profile-downgrade
      const pDown = path.join(fx.tmp, "p-down"); fs.mkdirSync(pDown);
      fs.writeFileSync(path.join(pDown, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC, "default")));
      fs.writeFileSync(path.join(pDown, "0.5.14-win32-x64.manifest.json"), JSON.stringify(makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN, "default")));
      await assert.rejects(() => runPrepare({ repo: fx.repo, version: "0.5.14", manifestDir: pDown, updateManifest: true, dryRun: true }, { run: () => "" }), /Refusing to downgrade darwin-arm64/);
      await assert.rejects(() => runPrepare({ repo: fx.repo, version: "0.5.14", manifestDir: pDown, updateManifest: true, allowProfileDowngrade: "win32-x64", dryRun: true }, { run: () => "" }), /--allow-profile-downgrade darwin-arm64/);
      const okDown = await runPrepare({ repo: fx.repo, version: "0.5.14", manifestDir: pDown, updateManifest: true, allowProfileDowngrade: "darwin-arm64", dryRun: true }, { run: prepareStubRun(fx.headSha) });
      assert.deepEqual(okDown.profileDowngrades, ["darwin-arm64"]);
    } finally { fx.cleanup(); }

    // 3. --defer-host happy path + real check-changelog-drift --manifest + fail-closed guards
    const fxD = createFixtureRepo({ driftMode: "both" });
    try {
      const mPath = path.join(fxD.repo, "engine-manifest.json");
      const origText = fs.readFileSync(mPath, "utf8");
      const prevWin = JSON.parse(origText).artifacts["win32-x64"];
      const mDir = path.join(fxD.tmp, "staggered"); fs.mkdirSync(mDir);
      fs.writeFileSync(path.join(mDir, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(makeSnippet(fxD.repo, fxD.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC)));
      await assert.rejects(() => runPrepare({ repo: fxD.repo, version: "0.5.14", manifestDir: mDir, updateManifest: true, dryRun: true }, { run: prepareStubRun(fxD.headSha) }), /win32-x64\.engineDrift/);
      await assert.rejects(() => runPrepare({ repo: fxD.repo, version: "0.5.14", deferHost: "win32-x64" }, { run: () => "" }), /--defer-host requires --update-manifest/);

      // Contradictory snippet, same-sha, bad-url, empty dir
      const emptyDir = path.join(fxD.tmp, "empty"); fs.mkdirSync(emptyDir);
      await assert.rejects(() => runPrepare({ repo: fxD.repo, version: "0.5.14", manifestDir: emptyDir, updateManifest: true, deferHost: "win32-x64", dryRun: true }, { run: () => "" }), /at least one other platform/);
      const sameDir = path.join(fxD.tmp, "same-sha"); fs.mkdirSync(sameDir);
      fs.writeFileSync(path.join(sameDir, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(makeSnippet(fxD.repo, fxD.headSha, "darwin-arm64", "0.5.14", SHA_MAC_1, TREE_MAC)));
      await assert.rejects(() => runPrepare({ repo: fxD.repo, version: "0.5.14", manifestDir: sameDir, updateManifest: true, deferHost: "win32-x64", dryRun: true }, { run: () => "" }), /same sha256 as HEAD/);
      const badUrlDir = path.join(fxD.tmp, "bad-url"); fs.mkdirSync(badUrlDir);
      fs.writeFileSync(path.join(badUrlDir, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify({ ...makeSnippet(fxD.repo, fxD.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC), url: `0.5.13-m${CHROMIUM_VERSION}/old.tar.gz` }));
      await assert.rejects(() => runPrepare({ repo: fxD.repo, version: "0.5.14", manifestDir: badUrlDir, updateManifest: true, deferHost: "win32-x64", dryRun: true }, { run: () => "" }), /must start with "0\.5\.14-m/);

      const resDef = await runPrepare({ repo: fxD.repo, version: "0.5.14", manifestDir: mDir, updateManifest: true, deferHost: "win32-x64" }, { run: prepareStubRun(fxD.headSha) });
      assert.deepEqual(resDef.updatedPlatforms, ["darwin-arm64"]);
      assert.deepEqual(JSON.parse(fs.readFileSync(mPath, "utf8")).artifacts["win32-x64"], prevWin);
      writeFile(fxD.repo, "CHANGELOG.md", "# Changelog\n\n## [0.5.14] - 2026-12-21\n\n### UI\n- Polish (#960)\n\n### Engine\n- Rebuilt macOS host (#961)\n\n#### Post-cut engine commits (`win32-x64` only)\n- fix(engine): update overlay (#961)\n");
      const clScript = path.join(path.dirname(new URL(import.meta.url).pathname), "check-changelog-drift.mjs");
      assert.match(execFileSync(process.execPath, [clScript, "--repo", fxD.repo, "--version", "0.5.14", "--manifest", mPath], { encoding: "utf8" }), /PASS:.*unbuilt_engine_commits=1, violations=0/);
    } finally { fxD.cleanup(); }

    // 4. origin/main advance guard (rejects advanced origin/main or unfetched ls-remote SHA; no false positive when local origin/main is behind HEAD)
    const fxAdv = createFixtureRepo({ driftMode: "none" });
    try {
      const oldMain = fxAdv.headSha;
      const manifestBefore = fs.readFileSync(path.join(fxAdv.repo, "engine-manifest.json"), "utf8");
      git(fxAdv.repo, ["checkout", "-q", "-b", "remote-advance"]);
      writeFile(fxAdv.repo, "engine/overlay/chrome/browser/ui/zan/stub.cc", "// v2 on origin/main\n");
      git(fxAdv.repo, ["add", "engine/overlay/chrome/browser/ui/zan/stub.cc"]); git(fxAdv.repo, ["commit", "-q", "-m", "remote advance"]);
      const remoteAdvSha = git(fxAdv.repo, ["rev-parse", "HEAD"]);
      git(fxAdv.repo, ["update-ref", "refs/remotes/origin/main", remoteAdvSha]);
      git(fxAdv.repo, ["checkout", "-q", "main"]);
      await assert.rejects(() => runPrepare({ repo: fxAdv.repo, version: "0.5.14", updateManifest: true }, { run: prepareStubRun(remoteAdvSha) }), /origin\/main[\s\S]*stub\.cc/i);
      assert.equal(fs.readFileSync(path.join(fxAdv.repo, "engine-manifest.json"), "utf8"), manifestBefore);

      // Local HEAD ahead of stale refs/remotes/origin/main -> passes when ls-remote matches ancestor, rejects when ls-remote has unfetched commit
      git(fxAdv.repo, ["checkout", "-q", "remote-advance"]);
      git(fxAdv.repo, ["update-ref", "refs/remotes/origin/main", oldMain]);
      const mDir = path.join(fxAdv.tmp, "ahead-m"); fs.mkdirSync(mDir);
      fs.writeFileSync(path.join(mDir, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(makeSnippet(fxAdv.repo, remoteAdvSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC)));
      fs.writeFileSync(path.join(mDir, "0.5.14-win32-x64.manifest.json"), JSON.stringify(makeSnippet(fxAdv.repo, remoteAdvSha, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN)));
      assert.equal((await runPrepare({ repo: fxAdv.repo, version: "0.5.14", manifestDir: mDir, updateManifest: true, dryRun: true }, { run: prepareStubRun(oldMain) })).mode, "Full-Host");
      await assert.rejects(() => runPrepare({ repo: fxAdv.repo, version: "0.5.14", manifestDir: mDir, updateManifest: true }, { run: prepareStubRun("deadbeef".repeat(5)) }), /origin\/main[\s\S]*deadbeef/i);
    } finally { fxAdv.cleanup(); }
  });
});

describe("release-cut publish and freeze parsing", () => {
  it("enforces --confirm-publish / run provenance / tag guards, dispatches with --rollout-percent, and revokes gcloud tolerantly", async () => {
    let calls = 0;
    const countRun = () => { calls++; return ""; };
    await assert.rejects(() => main(["publish", "--run-id", "999001", "--dry-run", "--confirm-publish"], { run: countRun }), /not allowed for subcommand "publish"/);
    await assert.rejects(() => runPublish({ runId: "999001", dryRun: true, confirmPublish: true }, { run: countRun }), /does not accept --dry-run/);
    assert.equal(calls, 0);

    for (const [opts, re] of [
      [{ workflowPath: ".github/workflows/ci.yml" }, /workflow path/],
      [{ headRepo: "" }, /head_repository/],
      [{ attempt: null }, /invalid run_attempt/],
      [{ includeUpdaterJob: false }, /Test Pion Updater & R2 Proxy/],
      [{ macNotarized: false }, /Import AFK Developer ID signing keychain/],
      [{ attempt: 2, artifactAttempt: 1 }, /zan-release-darwin-arm64-attempt-2/],
      [{ includePublishJob: false }, /Tag & Publish R2 Incremental Feed/],
      [{ tagExists: true }, /tag v0\.5\.14 already exists.*conflicts/],
      [{ tagExists: "same" }, /same commit.*recover/],
    ]) {
      await assert.rejects(() => runPublish({ runId: "999001", githubRepo: "AFK-surf/zan" }, { run: makePublishRunner(opts) }), re);
    }

    // Happy dispatch + single-account revoke + expired OAuth token tolerance + revoke failure preserves dispatched:true
    const expectedDispatch = ["workflow", "run", "release.yml", "--ref", "main", "-f", "publish_release=true", "-f", "reuse_run_id=999001"];
    const sameEngineFetch = makeLiveLatestFetch(`0.5.14-m${CHROMIUM_VERSION}`);
    for (const [tokenExpired, revokeFails, wantRevoked] of [[false, false, true], [true, false, true], [false, true, false]]) {
      const ghCalls = [], gcloudCalls = [];
      const res = await runPublish({ runId: "999001", githubRepo: "AFK-surf/zan", confirmPublish: true, revokeGcloud: true }, { run: makePublishRunner({ tokenExpired, revokeFails, ghCalls, gcloudCalls }), fetchImpl: sameEngineFetch });
      assert.equal(res.verificationScope, "metadata_only");
      assert.equal(res.dispatched, true); assert.equal(res.published, false); assert.equal(res.gcloudRevoked, wantRevoked);
      assert.equal(res.revokedAccount, wantRevoked ? "operator@example.com" : null);
      assert.equal(res.extendedSmokeGate.skipped, true);
      const dispatches = ghCalls.filter((a) => a[0] === "workflow" && a[1] === "run");
      assert.deepEqual(dispatches, [expectedDispatch]);
      const revokes = gcloudCalls.filter((a) => a[0] === "auth" && a[1] === "revoke");
      assert.deepEqual(revokes, [["auth", "revoke", "operator@example.com", "--quiet"]]);
      if (!wantRevoked) assert.equal(res.revokeError, "revoke network error");
    }

    // --rollout-percent forwarded only when != 100; out-of-range rejected with 0 calls
    const gh10 = [];
    const r10 = await runPublish({ runId: "999001", githubRepo: "AFK-surf/zan", confirmPublish: true, rolloutPercent: "10" }, { run: makePublishRunner({ ghCalls: gh10 }), fetchImpl: sameEngineFetch });
    assert.equal(r10.rolloutPercent, 10);
    assert.deepEqual(gh10.filter((a) => a[0] === "workflow" && a[1] === "run"), [[...expectedDispatch, "-f", "rollout_percent=10"]]);
    const gh100 = [];
    await runPublish({ runId: "999001", githubRepo: "AFK-surf/zan", confirmPublish: true, rolloutPercent: "100" }, { run: makePublishRunner({ ghCalls: gh100 }), fetchImpl: sameEngineFetch });
    assert.deepEqual(gh100.filter((a) => a[0] === "workflow" && a[1] === "run"), [expectedDispatch]);
    for (const bad of ["0", "101", "-5", "1.5", "abc", ""]) {
      calls = 0;
      await assert.rejects(() => runPublish({ runId: "999001", githubRepo: "AFK-surf/zan", confirmPublish: true, rolloutPercent: bad }, { run: countRun }), /Invalid rolloutPercent/);
      assert.equal(calls, 0);
    }
  });

  it("blocks publish on open P0/STOP-SHIP issues and active prep-PR STOP-SHIP comments, honors waivers with OWNER DISCLOSURE SUMMARY, ignores lifted comments, and fails closed on GitHub API errors", async () => {
    // Pure classifiers: issues
    const classifiedIssues = classifyReleaseBlockerIssues([
      { number: 1369, title: "[P0] Win11 crash on launch", labels: [], url: "https://github.com/AFK-surf/zan/issues/1369" },
      { number: 1370, title: "STOP-SHIP: broken notarization", labels: [], url: "https://github.com/AFK-surf/zan/issues/1370" },
      { number: 1371, title: "Updater regression (release-blocker)", labels: [], url: "https://github.com/AFK-surf/zan/issues/1371" },
      { number: 1372, title: "Blocker: missing DLL in portable zip", labels: [], url: "https://github.com/AFK-surf/zan/issues/1372" },
      { number: 1373, title: "Silent regression", labels: [{ name: "P0" }], url: "https://github.com/AFK-surf/zan/issues/1373" },
      { number: 1374, title: "Signing issue", labels: [{ name: "release-blocker" }], url: "https://github.com/AFK-surf/zan/issues/1374" },
      { number: 1375, title: "Hold release", labels: [{ name: "stop-ship" }], url: "https://github.com/AFK-surf/zan/issues/1375" },
      { number: 1376, title: "[P1] Non-blocker sidebar polish", labels: [{ name: "P1" }], url: "https://github.com/AFK-surf/zan/issues/1376" },
      { number: 1377, title: "[P0] PR mistaken as issue", labels: [{ name: "P0" }], pull_request: { url: "x" } },
    ]);
    assert.deepEqual(classifiedIssues.map((i) => i.number), [1369, 1370, 1371, 1372, 1373, 1374, 1375]);

    // Pure classifiers: prep PR comments (exact full-line whitelist, zero free trailing text, alphanumeric token boundaries)
    const classifiedComments = classifyPrepPrBlockerComments([
      { id: 1001, body: "STOP-SHIP: Windows crash on startup (#1369)", user: { login: "reviewer" }, html_url: "https://github.com/AFK-surf/zan/pull/1339#issuecomment-1001" },
      { id: 1002, body: "Do not publish 0.5.14 until notarization is verified.", user: { login: "reviewer" } },
      { id: 1003, body: "release-blocker: updater hash mismatch", user: { login: "reviewer" } },
      { id: 1004, body: "## STOP-SHIP LIFTED\n#1369 is fixed and verified.", user: { login: "owner" } },
      { id: 1005, body: "STOP-SHIP Cleared", user: { login: "owner" } },
      { id: 1006, body: "STOP-SHIP resolved (#1378).", user: { login: "owner" } },
      { id: 1007, body: "✅ **STOP-SHIP LIFTED** (#1369).", user: { login: "owner" } },
      { id: 1008, body: "STOP-SHIP is not lifted yet — waiting on Windows.", user: { login: "reviewer" } },
      { id: 1009, body: "STOP-SHIP LIFTED for #1369, but do not publish until #1380 lands.", user: { login: "reviewer" } },
      { id: 1010, body: "STOP-SHIP LIFTED for Mac\nWindows STOP-SHIP is not lifted", user: { login: "reviewer" } },
      { id: 1011, body: "STOP-SHIP LIFTED for Mac\nSTOP-SHIP: still broken on Windows", user: { login: "reviewer" } },
      { id: 1012, body: "STOP-SHIP until the Windows crash is fixed.", user: { login: "reviewer" } },
      { id: 1013, body: "The STOP-SHIP on #1369 is fixed, and STOP-SHIP on #1370 is open.", user: { login: "reviewer" } },
      { id: 1014, body: "STOP-SHIP LIFTED for Mac, but STOP-SHIP on Windows is still open", user: { login: "reviewer" } },
      { id: 1015, body: "__STOP-SHIP__", user: { login: "reviewer" } },
      { id: 1016, body: "__DO NOT PUBLISH__", user: { login: "reviewer" } },
      { id: 1017, body: "__RELEASE-BLOCKER__", user: { login: "reviewer" } },
      { id: 1018, body: "STOP-SHIP LIFTED for Mac, not for Windows", user: { login: "reviewer" } },
      { id: 1019, body: "STOP-SHIP LIFTED for Mac, Windows pending", user: { login: "reviewer" } },
      { id: 1020, body: "STOP-SHIP LIFTED for Mac, Windows blocked", user: { login: "reviewer" } },
    ]);
    assert.deepEqual(
      classifiedComments.map((c) => c.id),
      ["1001", "1002", "1003", "1008", "1009", "1010", "1011", "1012", "1013", "1014", "1015", "1016", "1017", "1018", "1019", "1020"],
    );

    // Pure prep-PR matcher & waiver parser (including prerelease suffix, conflicting release branch, and >MAX_SAFE_INTEGER precision)
    assert.equal(isPrepPrForVersion({ number: 1401, title: "prepare v1.2.3-rc.1", headRefName: "release/v1.2.3-rc.1" }, "1.2.3"), false);
    assert.equal(isPrepPrForVersion({ number: 1402, title: "prepare v1.2.3-rc.1", headRefName: "feat/custom" }, "1.2.3"), false);
    assert.equal(isPrepPrForVersion({ number: 1403, title: "prepare v1.2.4 after v1.2.3", headRefName: "release/v1.2.4" }, "1.2.3"), false);
    assert.equal(isPrepPrForVersion({ number: 1404, title: "prepare v1.2.4 after v1.2.3", headRefName: "feat/custom" }, "1.2.3"), false);
    assert.equal(isPrepPrForVersion({ number: 1405, title: "chore(release): prepare Zan 1.2.3", headRefName: "release/v1.2.4" }, "1.2.3"), false);
    assert.equal(isPrepPrForVersion({ number: 1406, title: "chore(release): prepare Zan 1.2.3", headRefName: "release/prepare-1.2.3" }, "1.2.3"), true);
    assert.equal(findPrepPrForVersion([
      { number: 1330, title: "chore(release): prepare Zan 0.5.1", state: "MERGED", headRefName: "release/prepare-0.5.1" },
      { number: 1339, title: "chore(release): prepare Zan 0.5.14", state: "MERGED", headRefName: "release/0.5.14" },
    ], "0.5.14")?.number, 1339);
    // Closed unmerged prep PRs are ignored; 1 CLOSED + 1 MERGED/OPEN resolves uniquely, 1 CLOSED alone is null, 1 OPEN + 1 MERGED is ambiguous (null)
    assert.equal(findPrepPrForVersion([
      { number: 1471, title: "chore(release): prepare Zan 0.6.1", state: "CLOSED", headRefName: "release/0.6.1" },
      { number: 1480, title: "chore(release): prepare Zan 0.6.1", state: "MERGED", headRefName: "release/0.6.1" },
    ], "0.6.1")?.number, 1480);
    assert.equal(findPrepPrForVersion([
      { number: 1471, title: "chore(release): prepare Zan 0.6.1", state: "CLOSED", headRefName: "release/0.6.1" },
      { number: 1481, title: "chore(release): prepare Zan 0.6.1", state: "OPEN", headRefName: "release/0.6.1" },
    ], "0.6.1")?.number, 1481);
    assert.equal(findPrepPrForVersion([
      { number: 1471, title: "chore(release): prepare Zan 0.6.1", state: "CLOSED", headRefName: "release/0.6.1" },
    ], "0.6.1"), null);
    assert.equal(findPrepPrForVersion([
      { number: 1480, title: "chore(release): prepare Zan 0.6.1", state: "MERGED", headRefName: "release/0.6.1" },
      { number: 1481, title: "chore(release): prepare Zan 0.6.1", state: "OPEN", headRefName: "release/0.6.1" },
    ], "0.6.1"), null);
    assert.deepEqual(parseWaiverEntries(["1369=owner_ts", "1370=owner=approved"], "--waive-issue"), [
      { id: "1369", reason: "owner_ts" },
      { id: "1370", reason: "owner=approved" },
    ]);
    assert.deepEqual(
      parseWaiverEntries(["9007199254740993=owner_ok", "9007199254740992=owner_ok2"], "--waive-comment"),
      [
        { id: "9007199254740993", reason: "owner_ok" },
        { id: "9007199254740992", reason: "owner_ok2" },
      ],
    );
    const bigIntBlocked = evaluatePublishReleaseGate({
      prepPr: 1339,
      prepPrComments: [{ id: "9007199254740993", body: "STOP-SHIP: big id check" }],
      waiveComments: ["9007199254740992=wrong_id_must_not_round"],
    });
    assert.equal(bigIntBlocked.ok, false);
    assert.deepEqual(bigIntBlocked.unwaivedComments.map((c) => c.id), ["9007199254740993"]);
    const bigIntWaived = evaluatePublishReleaseGate({
      prepPr: 1339,
      prepPrComments: [{ id: "9007199254740993", body: "STOP-SHIP: big id check" }],
      waiveComments: ["9007199254740993=owner_exact_id"],
    });
    assert.equal(bigIntWaived.ok, true);
    assert.match(bigIntWaived.ownerDisclosureSummary, /comment #9007199254740993: owner_exact_id/);
    for (const bad of ["1369", "1369=", "0=reason", "abc=reason", "1369=line1\nline2"]) {
      assert.throws(() => parseWaiverEntries([bad], "--waive-issue"), /Invalid --waive-issue/);
    }
    assert.throws(() => parseWaiverEntries(["1369=a", "1369=b"], "--waive-issue"), /Duplicate --waive-issue/);
    assert.equal(formatOwnerDisclosureSummary({ waivedIssues: [], waivedComments: [] }), null);
    const gateEval = evaluatePublishReleaseGate({
      issues: [{ number: 1369, title: "[P0] Crash", labels: [] }],
      waiveIssues: [{ id: "1369", reason: "owner_ts" }],
    });
    assert.equal(gateEval.ok, true);
    assert.match(gateEval.ownerDisclosureSummary, /OWNER DISCLOSURE SUMMARY[\s\S]*#1369[\s\S]*owner_ts/);

    // 1. Unwaived open P0 issue blocks publish with 0 workflow dispatches
    const openP0 = [{ number: 1369, title: "[P0] Startup crash on Win11", labels: [{ name: "P0" }], url: "https://github.com/AFK-surf/zan/issues/1369" }];
    const ghBlocked = [];
    await assert.rejects(
      () => runPublish({ runId: "999001", githubRepo: "AFK-surf/zan", confirmPublish: true }, { run: makePublishRunner({ openIssues: openP0, ghCalls: ghBlocked }) }),
      /Refusing publish[\s\S]*#1369[\s\S]*--waive-issue/,
    );
    assert.equal(ghBlocked.some((a) => a[0] === "workflow" && a[1] === "run"), false);

    // 2. --waive-issue 1369=owner_ts (and repeatable --waive-issue) allows publish via CLI main() and prints OWNER DISCLOSURE SUMMARY
    const ghWaivedIssue = [];
    const logsWaivedIssue = [];
    await main(
      ["publish", "--run-id", "999001", "--waive-issue", "1369=owner_ts", "--waive-issue=1370=owner_ts2", "--confirm-publish"],
      {
        run: makePublishRunner({
          openIssues: [...openP0, { number: 1370, title: "STOP-SHIP: installer glitch", labels: [] }],
          ghCalls: ghWaivedIssue,
        }),
        fetchImpl: makeLiveLatestFetch(`0.5.14-m${CHROMIUM_VERSION}`),
        log: (s) => logsWaivedIssue.push(s),
      },
    );
    assert.equal(ghWaivedIssue.filter((a) => a[0] === "workflow" && a[1] === "run").length, 1);
    assert.match(logsWaivedIssue.join("\n"), /OWNER DISCLOSURE SUMMARY[\s\S]*issue #1369: owner_ts[\s\S]*issue #1370: owner_ts2/);

    // 3. Active STOP-SHIP comment on prep PR blocks publish; STOP-SHIP LIFTED / Cleared do NOT false-positive
    const ghStopComment = [];
    await assert.rejects(
      () => runPublish(
        { runId: "999001", githubRepo: "AFK-surf/zan", prepPr: "1339", confirmPublish: true },
        { run: makePublishRunner({ prepPrComments: [{ id: 55001, body: "STOP-SHIP: Win signing broken", user: { login: "qa" } }], ghCalls: ghStopComment }) },
      ),
      /Refusing publish[\s\S]*comment #55001[\s\S]*--waive-comment/,
    );
    assert.equal(ghStopComment.some((a) => a[0] === "workflow" && a[1] === "run"), false);

    const ghLifted = [];
    const resLifted = await runPublish(
      { runId: "999001", githubRepo: "AFK-surf/zan", confirmPublish: true },
      {
        run: makePublishRunner({
          prepPrs: [{ number: 1339, title: "chore(release): prepare Zan 0.5.14", state: "MERGED", headRefName: "release/0.5.14" }],
          prepPrComments: [
            { id: 55002, body: "## STOP-SHIP LIFTED\nVerified on macOS + Windows.", user: { login: "owner" } },
            { id: 55003, body: "STOP-SHIP Cleared\nSafe to publish.", user: { login: "owner" } },
          ],
          ghCalls: ghLifted,
        }),
        fetchImpl: makeLiveLatestFetch(`0.5.14-m${CHROMIUM_VERSION}`),
      },
    );
    assert.equal(resLifted.dispatched, true);
    assert.equal(resLifted.releaseGate.prepPr, 1339);
    assert.equal(resLifted.ownerDisclosureSummary, null);

    // 4. --waive-comment allows publish and prints OWNER DISCLOSURE SUMMARY
    const ghWaivedComment = [];
    const logsWaivedComment = [];
    await main(
      ["publish", "--run-id", "999001", "--prep-pr", "1339", "--waive-comment", "55001=owner_verified", "--confirm-publish"],
      {
        run: makePublishRunner({
          prepPrComments: [{ id: 55001, body: "STOP-SHIP: Win signing broken", user: { login: "qa" } }],
          ghCalls: ghWaivedComment,
        }),
        fetchImpl: makeLiveLatestFetch(`0.5.14-m${CHROMIUM_VERSION}`),
        log: (s) => logsWaivedComment.push(s),
      },
    );
    assert.equal(ghWaivedComment.filter((a) => a[0] === "workflow" && a[1] === "run").length, 1);
    assert.match(logsWaivedComment.join("\n"), /OWNER DISCLOSURE SUMMARY[\s\S]*comment #55001: owner_verified/);

    // 5. Prep PR resolution: closed unmerged PRs ignored in auto-search & rejected on explicit --prep-pr; REST merged PR (state:"closed", merged:true) accepted
    const ghClosedAndMerged = [];
    const resClosedAndMerged = await runPublish(
      { runId: "999001", githubRepo: "AFK-surf/zan", confirmPublish: true },
      {
        run: makePublishRunner({
          version: "0.6.1",
          prepPrs: [
            { number: 1471, title: "chore(release): prepare Zan 0.6.1", state: "CLOSED", headRefName: "release/0.6.1" },
            { number: 1480, title: "chore(release): prepare Zan 0.6.1", state: "MERGED", headRefName: "release/0.6.1" },
          ],
          ghCalls: ghClosedAndMerged,
        }),
        fetchImpl: makeLiveLatestFetch(`0.6.1-m${CHROMIUM_VERSION}`),
      },
    );
    assert.equal(resClosedAndMerged.dispatched, true);
    assert.equal(resClosedAndMerged.releaseGate.prepPr, 1480);

    const ghExplicitMerged = [];
    const resExplicitMerged = await runPublish(
      { runId: "999001", githubRepo: "AFK-surf/zan", prepPr: "1480", confirmPublish: true },
      {
        run: makePublishRunner({
          version: "0.6.1",
          prByNumber: {
            1480: {
              number: 1480,
              title: "chore(release): prepare Zan 0.6.1",
              state: "closed",
              merged: true,
              merged_at: "2026-12-26T22:00:00Z",
              headRefName: "release/0.6.1",
            },
          },
          ghCalls: ghExplicitMerged,
        }),
        fetchImpl: makeLiveLatestFetch(`0.6.1-m${CHROMIUM_VERSION}`),
      },
    );
    assert.equal(resExplicitMerged.dispatched, true);
    assert.equal(resExplicitMerged.releaseGate.prepPr, 1480);
    assert.equal(ghExplicitMerged.filter((a) => a[0] === "workflow" && a[1] === "run").length, 1);

    for (const [tsLabel, tsPr] of [
      ["leap-year ISO timestamp", { number: 1482, title: "chore(release): prepare Zan 0.6.1", state: "closed", merged_at: "2024-02-29T12:00:00Z", headRefName: "release/0.6.1" }],
      ["timezone-offset ISO timestamp", { number: 1483, title: "chore(release): prepare Zan 0.6.1", state: "closed", mergedAt: "2026-12-26T22:00:00+08:00", headRefName: "release/0.6.1" }],
    ]) {
      const ghTs = [];
      const resTs = await runPublish(
        { runId: "999001", githubRepo: "AFK-surf/zan", prepPr: String(tsPr.number), confirmPublish: true },
        { run: makePublishRunner({ version: "0.6.1", prByNumber: { [tsPr.number]: tsPr }, ghCalls: ghTs }), fetchImpl: makeLiveLatestFetch(`0.6.1-m${CHROMIUM_VERSION}`) },
      );
      assert.equal(resTs.dispatched, true, tsLabel);
      assert.equal(resTs.releaseGate.prepPr, tsPr.number, tsLabel);
    }

    const fullPagePrs = Array.from({ length: 50 }, (_, i) => ({
      number: 1000 + i, title: `chore: unrelated ${i}`, state: "MERGED", headRefName: `chore/x-${i}`,
    }));
    for (const [label, runnerOpts, extraOpts, errRe] of [
      ["zero prep PR match", { prepPrs: [] }, {}, /no release prep PR found.*--prep-pr/i],
      [
        "only closed unmerged prep PR exists",
        {
          version: "0.6.1",
          prepPrs: [
            { number: 1471, title: "chore(release): prepare Zan 0.6.1", state: "CLOSED", headRefName: "release/0.6.1" },
          ],
        },
        {},
        /no release prep PR found.*--prep-pr/i,
      ],
      [
        "ambiguous multi-match prep PRs (OPEN + MERGED)",
        {
          prepPrs: [
            { number: 1338, title: "chore(release): prepare Zan 0.5.14", state: "OPEN", headRefName: "release/prepare-0.5.14" },
            { number: 1339, title: "chore(release): prepare Zan 0.5.14", state: "MERGED", headRefName: "release/0.5.14" },
          ],
        },
        {},
        /ambiguous release prep PRs.*#1338.*#1339.*--prep-pr/i,
      ],
      ["truncated prep PR search", { prepPrs: fullPagePrs }, {}, /truncated.*--prep-pr/i],
      ["explicit --prep-pr non-PR (issue 404)", { prepPrs: [] }, { prepPr: "9999" }, /--prep-pr #9999.*not a valid pull request|HTTP 404/i],
      [
        "explicit --prep-pr closed without merge",
        {
          version: "0.6.1",
          prByNumber: {
            1471: {
              number: 1471,
              title: "chore(release): prepare Zan 0.6.1",
              state: "closed",
              merged: false,
              merged_at: null,
              headRefName: "release/0.6.1",
            },
          },
        },
        { prepPr: "1471" },
        /--prep-pr #1471.*closed without merge/i,
      ],
      [
        "auto-search non-string state ([\"open\"]) fails closed",
        {
          version: "0.6.1",
          prepPrs: [
            { number: 1471, title: "chore(release): prepare Zan 0.6.1", state: ["open"], headRefName: "release/0.6.1" },
          ],
        },
        {},
        /Invalid state for release prep PR #1471/i,
      ],
      [
        "explicit --prep-pr non-string state ([\"open\"]) fails closed",
        {
          version: "0.6.1",
          prByNumber: {
            1471: {
              number: 1471,
              title: "chore(release): prepare Zan 0.6.1",
              state: ["open"],
              headRefName: "release/0.6.1",
            },
          },
        },
        { prepPr: "1471" },
        /--prep-pr #1471.*invalid state/i,
      ],
      [
        "explicit --prep-pr closed with merged:false overrides valid merged_at",
        {
          version: "0.6.1",
          prByNumber: {
            1471: {
              number: 1471,
              title: "chore(release): prepare Zan 0.6.1",
              state: "closed",
              merged: false,
              merged_at: "2026-12-26T22:00:00Z",
              headRefName: "release/0.6.1",
            },
          },
        },
        { prepPr: "1471" },
        /--prep-pr #1471.*closed without merge/i,
      ],
      [
        "explicit --prep-pr closed with merged:false and bogus merged_at rejected",
        {
          version: "0.6.1",
          prByNumber: {
            1471: {
              number: 1471,
              title: "chore(release): prepare Zan 0.6.1",
              state: "closed",
              merged: false,
              merged_at: "bogus",
              headRefName: "release/0.6.1",
            },
          },
        },
        { prepPr: "1471" },
        /--prep-pr #1471.*closed without merge/i,
      ],
      [
        "explicit --prep-pr closed with undefined merged and bogus merged_at fails closed",
        {
          version: "0.6.1",
          prByNumber: {
            1471: {
              number: 1471,
              title: "chore(release): prepare Zan 0.6.1",
              state: "closed",
              merged_at: "bogus",
              headRefName: "release/0.6.1",
            },
          },
        },
        { prepPr: "1471" },
        /--prep-pr #1471.*invalid state/i,
      ],
      [
        "explicit --prep-pr closed with non-leap-year 2026-02-29 merged_at fails closed",
        {
          version: "0.6.1",
          prByNumber: {
            1471: {
              number: 1471,
              title: "chore(release): prepare Zan 0.6.1",
              state: "closed",
              merged_at: "2026-02-29T12:00:00Z",
              headRefName: "release/0.6.1",
            },
          },
        },
        { prepPr: "1471" },
        /--prep-pr #1471.*invalid state/i,
      ],
      [
        "explicit --prep-pr closed with non-leap-year 2026-02-29 mergedAt fails closed",
        {
          version: "0.6.1",
          prByNumber: {
            1471: {
              number: 1471,
              title: "chore(release): prepare Zan 0.6.1",
              state: "closed",
              mergedAt: "2026-02-29T12:00:00Z",
              headRefName: "release/0.6.1",
            },
          },
        },
        { prepPr: "1471" },
        /--prep-pr #1471.*invalid state/i,
      ],
      [
        "auto-search missing state coexisting with MERGED fails closed",
        {
          version: "0.6.1",
          prepPrs: [
            { number: 1471, title: "chore(release): prepare Zan 0.6.1", headRefName: "release/0.6.1" },
            { number: 1480, title: "chore(release): prepare Zan 0.6.1", state: "MERGED", headRefName: "release/0.6.1" },
          ],
        },
        {},
        /Invalid state for release prep PR #1471/i,
      ],
      [
        "explicit --prep-pr missing state fails closed",
        {
          version: "0.6.1",
          prByNumber: {
            1471: {
              number: 1471,
              title: "chore(release): prepare Zan 0.6.1",
              headRefName: "release/0.6.1",
            },
          },
        },
        { prepPr: "1471" },
        /--prep-pr #1471.*invalid state/i,
      ],
      [
        "explicit --prep-pr wrong version",
        { prByNumber: { 1330: { number: 1330, title: "chore(release): prepare Zan 0.5.13", state: "MERGED", headRefName: "release/0.5.13" } } },
        { prepPr: "1330" },
        /--prep-pr #1330.*does not match target version 0\.5\.14/i,
      ],
      [
        "explicit --prep-pr prerelease suffix mismatch (1.2.3-rc.1 for 1.2.3)",
        { version: "1.2.3", prByNumber: { 1401: { number: 1401, title: "prepare v1.2.3-rc.1", state: "MERGED", headRefName: "release/v1.2.3-rc.1" } } },
        { prepPr: "1401" },
        /--prep-pr #1401.*does not match target version 1\.2\.3/i,
      ],
      [
        "explicit --prep-pr conflicting release branch and after-version title (1.2.4 after 1.2.3)",
        { version: "1.2.3", prByNumber: { 1403: { number: 1403, title: "prepare v1.2.4 after v1.2.3", state: "MERGED", headRefName: "release/v1.2.4" } } },
        { prepPr: "1403" },
        /--prep-pr #1403.*does not match target version 1\.2\.3/i,
      ],
    ]) {
      const ghPrepErr = [];
      await assert.rejects(
        () => runPublish({ runId: "999001", githubRepo: "AFK-surf/zan", confirmPublish: true, ...extraOpts }, { run: makePublishRunner({ ...runnerOpts, ghCalls: ghPrepErr }) }),
        errRe,
        label,
      );
      assert.equal(ghPrepErr.some((a) => a[0] === "workflow" && a[1] === "run"), false, label);
    }

    // 6. GitHub API failures fail closed with 0 workflow dispatches
    for (const [label, runnerOpts, extraOpts] of [
      ["issues API failure", { failIssuesApi: true }, {}],
      ["prep PR list API failure", { failPrListApi: true }, {}],
      ["prep PR comments API failure", { failCommentsApi: true }, { prepPr: "1339" }],
    ]) {
      const ghErr = [];
      await assert.rejects(
        () => runPublish({ runId: "999001", githubRepo: "AFK-surf/zan", confirmPublish: true, ...extraOpts }, { run: makePublishRunner({ ...runnerOpts, ghCalls: ghErr }) }),
        /HTTP 50[023]/,
        label,
      );
      assert.equal(ghErr.some((a) => a[0] === "workflow" && a[1] === "run"), false, label);
    }
  });

  it("enforces dual-platform extended_smoke gate in both read-only publish and --confirm-publish when engineVersion changes", async () => {
    const headSha = "abcdef1234567890abcdef1234567890abcdef12";
    const liveEng = `0.5.13-m${CHROMIUM_VERSION}`;
    const nextEng = `0.5.14-m${CHROMIUM_VERSION}`;
    const greenRun = {
      id: 777001,
      name: "CI (Native UI & Updater)",
      path: ".github/workflows/ci.yml",
      head_sha: headSha,
      head_repository: { full_name: "AFK-surf/zan" },
      status: "completed",
      conclusion: "success",
      run_attempt: 1,
    };
    const greenJobs = [
      {
        name: "Browser darwin-arm64 / desktop",
        status: "completed",
        conclusion: "success",
        steps: [{ name: "Extended desktop smoke", status: "completed", conclusion: "success" }],
      },
      {
        name: "Browser win32-x64 / desktop",
        status: "completed",
        conclusion: "success",
        steps: [{ name: "Extended desktop smoke", status: "completed", conclusion: "success" }],
      },
      { name: "Browser win32-x64 / desktop-layout", status: "completed", conclusion: "success" },
      { name: "Integration Required", status: "completed", conclusion: "success" },
      { name: "Mobile iOS (Simulator)", status: "completed", conclusion: "skipped" },
    ];

    // Reject CLI engine-version override flags on production publish with 0 calls
    for (const badFlag of ["--live-engine-version", "--candidate-engine-version"]) {
      let overrideCalls = 0;
      const countRun = () => { overrideCalls++; return ""; };
      assert.throws(() => parseCliArgs(["publish", "--run-id", "999001", badFlag, liveEng]), /not allowed for subcommand "publish"/);
      await assert.rejects(
        () => main(["publish", "--run-id", "999001", badFlag, liveEng, "--confirm-publish"], { run: countRun }),
        /not allowed for subcommand "publish"/,
      );
      assert.equal(overrideCalls, 0);
    }

    // Reject malformed live latest.json envelopes (bare unsigned, missing sigs, illegal base64 '!' prefix) with 0 dispatches
    const validSigned = Buffer.from(JSON.stringify({ schemaVersion: 1, version: "0.5.13", engineVersion: liveEng }), "utf8").toString("base64");
    for (const [label, badBody, errRe] of [
      ["bare unsigned latest.json", JSON.stringify({ engineVersion: nextEng }), /schemaVersion must be 1/],
      ["missing sigs", JSON.stringify({ schemaVersion: 1, signed: validSigned }), /non-empty 'sigs' array/],
      ["illegal base64 ! prefix", JSON.stringify({ schemaVersion: 1, signed: `!${validSigned}`, sigs: [{ keyId: "zan-rel-2026-01", sig: VALID_TEST_ED25519_SIG_B64 }] }), /valid canonical base64/],
    ]) {
      const ghBad = [];
      await assert.rejects(
        () =>
          runPublish(
            { runId: "999001", githubRepo: "AFK-surf/zan", confirmPublish: true },
            { run: makePublishRunner({ engineVersion: nextEng, ghCalls: ghBad }), fetchImpl: async () => new Response(badBody, { status: 200 }) },
          ),
        errRe,
        label,
      );
      assert.equal(ghBad.some((a) => a[0] === "workflow" && a[1] === "run"), false, label);
    }

    // Changed engineVersion without --extended-smoke-run-id fails closed in both read-only and --confirm-publish
    for (const confirmPublish of [false, true]) {
      const ghCalls = [];
      await assert.rejects(
        () =>
          runPublish(
            { runId: "999001", githubRepo: "AFK-surf/zan", confirmPublish },
            { run: makePublishRunner({ engineVersion: nextEng, ghCalls }), fetchImpl: makeLiveLatestFetch(liveEng) },
          ),
        /engineVersion changed.*--extended-smoke-run-id/,
      );
      assert.equal(ghCalls.some((a) => a[0] === "workflow" && a[1] === "run"), false);
    }

    // Changed engineVersion with a full green CI run passes both read-only verify and --confirm-publish
    const readOnlyRes = await runPublish(
      { runId: "999001", githubRepo: "AFK-surf/zan", extendedSmokeRunId: "777001" },
      { run: makePublishRunner({ engineVersion: nextEng, extendedSmokeRun: greenRun, extendedSmokeJobs: greenJobs }), fetchImpl: makeLiveLatestFetch(liveEng) },
    );
    assert.equal(readOnlyRes.verified, true);
    assert.equal(readOnlyRes.dispatched, false);
    assert.equal(readOnlyRes.extendedSmokeGate.required, true);
    assert.equal(readOnlyRes.extendedSmokeGate.passed, true);

    const ghDispatched = [];
    const logs = [];
    await main(
      [
        "publish", "--run-id", "999001",
        "--extended-smoke-run-id", "777001",
        "--confirm-publish",
      ],
      {
        run: makePublishRunner({ engineVersion: nextEng, extendedSmokeRun: greenRun, extendedSmokeJobs: greenJobs, ghCalls: ghDispatched }),
        fetchImpl: makeLiveLatestFetch(liveEng),
        log: (s) => logs.push(s),
      },
    );
    const dispatches = ghDispatched.filter((a) => a[0] === "workflow" && a[1] === "run");
    assert.equal(dispatches.length, 1);
    assert.deepEqual(dispatches[0], [
      "workflow", "run", "release.yml", "--ref", "main",
      "-f", "publish_release=true",
      "-f", "reuse_run_id=999001",
      "-f", "extended_smoke_run_id=777001",
    ]);
    assert.match(logs.join("\n"), /extended_smoke gate: engineVersion changed/);

    // Direct buildReleaseDispatchArgs forwarding & validation for extendedSmokeRunId
    assert.deepEqual(
      buildReleaseDispatchArgs({ publishRelease: true, reuseRunId: "999001", extendedSmokeRunId: "777001" }),
      [
        "workflow", "run", "release.yml", "--ref", "main",
        "-f", "publish_release=true",
        "-f", "reuse_run_id=999001",
        "-f", "extended_smoke_run_id=777001",
      ],
    );
    assert.deepEqual(
      buildReleaseDispatchArgs({ publishRelease: true, reuseRunId: "999001" }),
      [
        "workflow", "run", "release.yml", "--ref", "main",
        "-f", "publish_release=true",
        "-f", "reuse_run_id=999001",
      ],
    );
    assert.throws(
      () => buildReleaseDispatchArgs({ publishRelease: true, reuseRunId: "999001", extendedSmokeRunId: "not-numeric" }),
      /Invalid extendedSmokeRunId/,
    );
  });

  it("parseEngineFreeze / updateEngineFreezeAllowlist / isVersionCutFreeze unify '; allow=<nums>' syntax and preserve manual reasons", () => {
    assert.deepEqual(parseEngineFreeze(""), { raw: "", reason: "", allow: [] });
    assert.deepEqual(parseEngineFreeze("Cutting Zan 0.5.30 hosts; ALLOW=1407, 1406, 1406"), { raw: "Cutting Zan 0.5.30 hosts; ALLOW=1407, 1406, 1406", reason: "Cutting Zan 0.5.30 hosts", allow: ["1406", "1407"] });
    assert.deepEqual(parseEngineFreeze("Manual freeze: do not allow=1406 yet").allow, []);
    const manual = "Manual hold: investigating Windows crash";
    const s1 = updateEngineFreezeAllowlist(manual, { add: [1410] });
    const s2 = updateEngineFreezeAllowlist(s1, { add: ["1406", 1410] });
    assert.equal(s2, `${manual}; allow=1406,1410`);
    assert.equal(updateEngineFreezeAllowlist(updateEngineFreezeAllowlist(s2, { remove: [1410] }), { remove: ["1406"] }), manual);
    assert.equal(formatEngineFreeze("Cutting Zan 0.5.30 hosts", [1409, "1406"]), "Cutting Zan 0.5.30 hosts; allow=1406,1409");
    for (const fn of [() => formatEngineFreeze("", [1406]), () => updateEngineFreezeAllowlist("", { add: [1406] }), () => updateEngineFreezeAllowlist("allow=1406", { remove: [1406] }), () => updateEngineFreezeAllowlist(manual, { add: ["bad"] }), () => updateEngineFreezeAllowlist(manual, { remove: [0] })]) {
      assert.throws(fn);
    }
    assert.equal(isVersionCutFreeze("Cutting Zan 0.5.30 hosts", "0.5.30"), true);
    assert.equal(isVersionCutFreeze("Cutting Zan 0.5.30 hosts; allow=1406,1407", "0.5.30"), true);
    assert.equal(isVersionCutFreeze("Cutting Zan 0.5.30 hosts; manual hold", "0.5.30"), false);
    assert.equal(isVersionCutFreeze("Cutting Zan 0.5.29 hosts; allow=1406", "0.5.30"), false);
  });

  it("release.yml Resolve & validate version fails closed when publish_release=true without reuse_run_id unless single-line allow_fresh_publish_reason is provided", async () => {
    const releaseYmlPath = path.resolve(path.dirname(new URL(import.meta.url).pathname), "../../.github/workflows/release.yml");
    const lines = fs.readFileSync(releaseYmlPath, "utf8").split(/\r?\n/);

    // Extract `Resolve & validate version` step env and run script from release.yml
    const stepIdx = lines.findIndex((l) => /^\s+- name:\s*Resolve & validate version\s*$/.test(l));
    assert.ok(stepIdx >= 0, "Resolve & validate version step not found in release.yml");
    const stepIndent = lines[stepIdx].match(/^(\s*)/)[1].length;
    const stepLines = [];
    for (let i = stepIdx + 1; i < lines.length; i++) {
      if (/^\s*-\s+name:/.test(lines[i]) && lines[i].match(/^(\s*)/)[1].length <= stepIndent) break;
      stepLines.push(lines[i]);
    }
    const envIdx = stepLines.findIndex((l) => /^\s+env:\s*$/.test(l));
    const runIdx = stepLines.findIndex((l) => /^\s+run:\s*\|\s*$/.test(l));
    assert.ok(envIdx >= 0 && runIdx > envIdx, "expected env: and run: | blocks in Resolve & validate version step");

    const envMap = {};
    for (let i = envIdx + 1; i < runIdx; i++) {
      const m = /^\s+([A-Z0-9_]+):\s*(.+?)\s*$/.exec(stepLines[i]);
      if (m) envMap[m[1]] = m[2];
    }
    assert.equal(envMap.INPUT_ALLOW_FRESH_PUBLISH_REASON, "${{ inputs.allow_fresh_publish_reason }}");

    const rawRunLines = stepLines.slice(runIdx + 1);
    const nonEmptyIndents = rawRunLines.filter((l) => l.trim().length > 0).map((l) => l.match(/^(\s*)/)[1].length);
    const minIndent = Math.min(...nonEmptyIndents);
    const stepScript = rawRunLines.map((l) => (l.length >= minIndent ? l.slice(minIndent) : "")).join("\n");

    const runCase = ({ publish, reuseRunId = "", reason = "" }) => {
      const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-release-yml-guard-"));
      try {
        const ghOut = path.join(tmp, "gh_out");
        const stubBin = path.join(tmp, "bin");
        fs.mkdirSync(stubBin, { recursive: true });
        fs.writeFileSync(path.join(tmp, "engine-manifest.json"), JSON.stringify({ appVersion: "0.6.5" }), "utf8");
        const ghStub = path.join(stubBin, "gh");
        fs.writeFileSync(ghStub, `#!/bin/sh\necho '${"a".repeat(40)}'\n`, { mode: 0o755 });
        const res = spawnSync("bash", ["-c", stepScript], {
          cwd: tmp,
          encoding: "utf8",
          env: {
            ...process.env,
            PATH: `${stubBin}${path.delimiter}${process.env.PATH || ""}`,
            GITHUB_EVENT_NAME: "workflow_dispatch",
            GITHUB_REPOSITORY: "AFK-surf/zan",
            GITHUB_OUTPUT: ghOut,
            INPUT_VERSION: "0.6.5",
            INPUT_PUBLISH: publish ? "true" : "false",
            INPUT_REUSE_RUN_ID: reuseRunId,
            INPUT_ALLOW_FRESH_PUBLISH_REASON: reason,
            INPUT_EXPECTED_SHA: "",
            INPUT_ROLLOUT_PERCENT: "100",
            CURRENT_SHA: "a".repeat(40),
          },
        });
        const outputs = fs.existsSync(ghOut) ? fs.readFileSync(ghOut, "utf8") : "";
        return { status: res.status, stdout: res.stdout || "", stderr: res.stderr || "", outputs };
      } finally {
        fs.rmSync(tmp, { recursive: true, force: true });
      }
    };

    // Fail-closed: publish_release=true without reuse_run_id and empty/whitespace reason
    for (const [label, reason] of [
      ["empty", ""],
      ["whitespace-only", "   \t  "],
      ["newline-multiline", "line1\nline2"],
      ["cr-multiline", "line1\rline2"],
      ["leading-newline", "\nemergency hotfix"],
    ]) {
      const r = runCase({ publish: true, reuseRunId: "", reason });
      assert.equal(r.status, 1, `expected failure for ${label}, got status=${r.status} stderr=${r.stderr}`);
      assert.match(r.stderr, /release-cut\.mjs publish --run-id/, `${label} stderr should hint release-cut.mjs`);
      assert.match(r.stderr, /allow_fresh_publish_reason/, `${label} stderr should mention allow_fresh_publish_reason`);
    }

    // Pass: publish_release=true without reuse_run_id + valid single-line emergency reason
    const freshPass = runCase({ publish: true, reuseRunId: "", reason: "Emergency hotfix: dry-run artifacts expired" });
    assert.equal(freshPass.status, 0, `expected single-line reason to pass, stderr=${freshPass.stderr}`);
    assert.match(freshPass.outputs, /version=0\.6\.5/);
    assert.match(freshPass.outputs, /reuse_run_id=\n/);

    // Pass: publish_release=true with valid numeric reuse_run_id and empty reason
    const reusePass = runCase({ publish: true, reuseRunId: "123456789", reason: "" });
    assert.equal(reusePass.status, 0, `expected valid reuse_run_id to pass, stderr=${reusePass.stderr}`);
    assert.match(reusePass.outputs, /reuse_run_id=123456789/);

    // Pass: publish_release=false dry-run with empty reuse_run_id and empty reason
    const dryRunPass = runCase({ publish: false, reuseRunId: "", reason: "" });
    assert.equal(dryRunPass.status, 0, `expected dry-run to pass, stderr=${dryRunPass.stderr}`);
    assert.match(dryRunPass.outputs, /version=0\.6\.5/);
  });

  it("release.yml publish-release runs verify-extended-smoke-gate.mjs on ARTIFACT_SHA before R2 publish and cannot be bypassed by allow_fresh_publish_reason", () => {
    const releaseYmlPath = path.resolve(path.dirname(new URL(import.meta.url).pathname), "../../.github/workflows/release.yml");
    const lines = fs.readFileSync(releaseYmlPath, "utf8").split(/\r?\n/);

    // 1. workflow_dispatch.inputs defines extended_smoke_run_id
    const jobsIdx = lines.findIndex((l) => /^jobs:\s*$/.test(l));
    assert.ok(jobsIdx > 0, "jobs: section not found in release.yml");
    const headerLines = lines.slice(0, jobsIdx);
    assert.ok(
      headerLines.some((l) => /^\s+extended_smoke_run_id:\s*$/.test(l)),
      "workflow_dispatch.inputs must declare extended_smoke_run_id",
    );

    // 2. Locate publish-release job and verify gate step ordering before R2 publish
    const publishJobIdx = lines.findIndex((l) => /^  publish-release:\s*$/.test(l));
    assert.ok(publishJobIdx > jobsIdx, "publish-release job not found in release.yml");
    let publishJobEnd = lines.length;
    for (let i = publishJobIdx + 1; i < lines.length; i++) {
      if (/^  [a-zA-Z0-9_-]+:\s*$/.test(lines[i])) {
        publishJobEnd = i;
        break;
      }
    }
    const jobLines = lines.slice(publishJobIdx, publishJobEnd);
    const gateStepIdx = jobLines.findIndex((l) => /^\s+- name:\s*Verify extended_smoke gate before R2 publish\s*$/.test(l));
    const r2StepIdx = jobLines.findIndex((l) => /^\s+- name:\s*Publish R2 release artifacts/.test(l));
    assert.ok(gateStepIdx >= 0, "Verify extended_smoke gate before R2 publish step not found in publish-release");
    assert.ok(r2StepIdx > gateStepIdx, "Verify extended_smoke gate step must run before Publish R2 release artifacts");

    const stepIndent = jobLines[gateStepIdx].match(/^(\s*)/)[1].length;
    const stepLines = [];
    for (let i = gateStepIdx + 1; i < jobLines.length; i++) {
      if (/^\s*-\s+(name|uses):/.test(jobLines[i]) && jobLines[i].match(/^(\s*)/)[1].length <= stepIndent) break;
      stepLines.push(jobLines[i]);
    }
    // Must not have an `if:` clause (allow_fresh_publish_reason only bypasses dry-run reuse, never extended_smoke gate)
    assert.equal(
      stepLines.some((l) => /^\s+if:\s*/.test(l)),
      false,
      "Verify extended_smoke gate step must not have an if: clause that could bypass the gate",
    );

    const envIdx = stepLines.findIndex((l) => /^\s+env:\s*$/.test(l));
    const runIdx = stepLines.findIndex((l) => /^\s+run:\s*\|\s*$/.test(l));
    assert.ok(envIdx >= 0 && runIdx > envIdx, "expected env: and run: | blocks in Verify extended_smoke gate step");
    const envMap = {};
    for (let i = envIdx + 1; i < runIdx; i++) {
      const m = /^\s+([A-Z0-9_]+):\s*(.+?)\s*$/.exec(stepLines[i]);
      if (m) envMap[m[1]] = m[2];
    }
    assert.equal(envMap.GH_TOKEN, "${{ secrets.GITHUB_TOKEN }}");
    assert.equal(envMap.ARTIFACT_SHA, "${{ steps.reuse.outputs.artifact_sha || github.sha }}");
    assert.equal(envMap.INPUT_EXTENDED_SMOKE_RUN_ID, "${{ inputs.extended_smoke_run_id }}");

    const rawRunLines = stepLines.slice(runIdx + 1);
    const nonEmptyIndents = rawRunLines.filter((l) => l.trim().length > 0).map((l) => l.match(/^(\s*)/)[1].length);
    const minIndent = Math.min(...nonEmptyIndents);
    const stepScript = rawRunLines.map((l) => (l.length >= minIndent ? l.slice(minIndent) : "")).join("\n");

    // 3. Execute extracted bash step against a real temp git commit to verify exact CLI wiring
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-release-smoke-step-"));
    try {
      const stubBin = path.join(tmp, "bin");
      const argsLog = path.join(tmp, "node-args.json");
      fs.mkdirSync(stubBin, { recursive: true });
      fs.writeFileSync(
        path.join(stubBin, "node"),
        `#!/bin/sh\npython3 -c 'import json,sys; open(sys.argv[1],"w").write(json.dumps(sys.argv[2:]))' "${argsLog}" "$@"\n`,
        { mode: 0o755 },
      );

      const git = (args) => execFileSync("git", args, { cwd: tmp, encoding: "utf8" }).trim();
      git(["init", "-q"]);
      git(["config", "user.email", "test@example.com"]);
      git(["config", "user.name", "Test"]);
      fs.writeFileSync(path.join(tmp, "engine-manifest.json"), JSON.stringify({ engineVersion: "0.6.10-m159.0.8154.113" }), "utf8");
      git(["add", "engine-manifest.json"]);
      git(["-c", "commit.gpgsign=false", "-c", "core.hooksPath=/dev/null", "commit", "-q", "-m", "artifact commit"]);
      const artifactSha = git(["rev-parse", "HEAD"]);

      // With extended_smoke_run_id supplied
      const resWithId = spawnSync("bash", ["-c", stepScript], {
        cwd: tmp,
        encoding: "utf8",
        env: {
          ...process.env,
          PATH: `${stubBin}${path.delimiter}${process.env.PATH || ""}`,
          GITHUB_REPOSITORY: "AFK-surf/zan",
          ARTIFACT_SHA: artifactSha,
          INPUT_EXTENDED_SMOKE_RUN_ID: "777999",
        },
      });
      assert.equal(resWithId.status, 0, `expected gate step to succeed, stderr=${resWithId.stderr}`);
      assert.deepEqual(JSON.parse(fs.readFileSync(argsLog, "utf8")), [
        "scripts/release/verify-extended-smoke-gate.mjs",
        "--expected-head-sha", artifactSha,
        "--candidate-engine-version", "0.6.10-m159.0.8154.113",
        "--repo-slug", "AFK-surf/zan",
        "--extended-smoke-run-id", "777999",
      ]);

      // Without extended_smoke_run_id (e.g. unchanged engineVersion or fresh publish without run ID)
      const resNoId = spawnSync("bash", ["-c", stepScript], {
        cwd: tmp,
        encoding: "utf8",
        env: {
          ...process.env,
          PATH: `${stubBin}${path.delimiter}${process.env.PATH || ""}`,
          GITHUB_REPOSITORY: "AFK-surf/zan",
          ARTIFACT_SHA: artifactSha,
          INPUT_EXTENDED_SMOKE_RUN_ID: "",
        },
      });
      assert.equal(resNoId.status, 0, `expected gate step without run id to invoke verifier, stderr=${resNoId.stderr}`);
      assert.deepEqual(JSON.parse(fs.readFileSync(argsLog, "utf8")), [
        "scripts/release/verify-extended-smoke-gate.mjs",
        "--expected-head-sha", artifactSha,
        "--candidate-engine-version", "0.6.10-m159.0.8154.113",
        "--repo-slug", "AFK-surf/zan",
      ]);

      // Fail closed if engine-manifest.json at ARTIFACT_SHA is missing engineVersion
      fs.writeFileSync(path.join(tmp, "engine-manifest.json"), JSON.stringify({ appVersion: "0.6.10" }), "utf8");
      git(["add", "engine-manifest.json"]);
      git(["-c", "commit.gpgsign=false", "-c", "core.hooksPath=/dev/null", "commit", "-q", "-m", "missing engineVersion"]);
      const badSha = git(["rev-parse", "HEAD"]);
      const resBad = spawnSync("bash", ["-c", stepScript], {
        cwd: tmp,
        encoding: "utf8",
        env: {
          ...process.env,
          PATH: `${stubBin}${path.delimiter}${process.env.PATH || ""}`,
          GITHUB_REPOSITORY: "AFK-surf/zan",
          ARTIFACT_SHA: badSha,
          INPUT_EXTENDED_SMOKE_RUN_ID: "777999",
        },
      });
      assert.notEqual(resBad.status, 0, "expected gate step to fail when engineVersion is missing");
    } finally {
      fs.rmSync(tmp, { recursive: true, force: true });
    }
  });
});
