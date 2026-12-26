import assert from "node:assert/strict";
import crypto from "node:crypto";
import { execFileSync } from "node:child_process";
import { EventEmitter } from "node:events";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { after, describe, it } from "node:test";
import { recordFor } from "../../engine/scripts/engine-build-id.mjs";
import {
  PR_REDLINE_WORKFLOW_NAME,
  classifyOpenPrs,
  classifyPriorityIssues,
  defaultRunAsync,
  discoverBaselines,
  formatEngineFreeze,
  isVersionCutFreeze,
  main,
  parseCliArgs,
  parseEngineFreeze,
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

function git(repo, args) {
  return execFileSync("git", ["-C", repo, ...args], {
    encoding: "utf8",
    stdio: ["ignore", "pipe", "pipe"],
  }).trim();
}

function writeFile(repo, rel, content) {
  const full = path.join(repo, rel);
  fs.mkdirSync(path.dirname(full), { recursive: true });
  fs.writeFileSync(full, content, "utf8");
}

function graphqlPrsResponse(prs, { hasNextPage = false, endCursor = null } = {}) {
  return JSON.stringify({
    data: {
      repository: {
        pullRequests: {
          pageInfo: { hasNextPage, endCursor },
          nodes: prs.map((p) => ({
            number: p.number,
            title: p.title,
            headRefName: p.headRefName || "feat/x",
            isDraft: Boolean(p.isDraft),
            files: {
              pageInfo: { hasNextPage: Boolean(p.filesTruncated) },
              nodes: (p.files || []).map((f) => ({ path: typeof f === "string" ? f : f.path })),
            },
          })),
        },
      },
    },
  });
}

function encodeContentsManifest(obj) {
  return JSON.stringify({
    encoding: "base64",
    content: Buffer.from(JSON.stringify(obj), "utf8").toString("base64"),
  });
}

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
  writeFile(
    repo,
    "engine/gcp/win-release.json",
    JSON.stringify(
      {
        project: "afk-internal", region: "us-central1", zone: "us-central1-a",
        vpc: "zan-vpc", subnet: "zan-subnet", router: "zan-router", nat: "zan-nat",
        gcsBucket: "zan-bucket", gcsPrefix: "win-builds",
        workerServiceAccount: "worker@afk-internal.iam.gserviceaccount.com",
        snapshot: "zan-warm-snap", diskType: "pd-ssd", machineTypes: ["n2-standard-16"],
        chromiumVersion: CHROMIUM_VERSION, chromiumCommit: CHROMIUM_COMMIT,
      },
      null,
      2,
    ),
  );
  writeFile(
    repo,
    "CHANGELOG.md",
    "# Changelog\n\n## [0.5.14] - 2026-12-21\n\n### UI\n- Polish sidebar spacing (#960)\n\n### Engine\n- Rebuilt hosts.\n",
  );
  writeFile(
    repo,
    "site/public/changelog/index.html",
    '<!doctype html><html><body><article class="cl-entry" id="v0.5.14"></article></body></html>\n',
  );
  writeFile(
    repo,
    "engine-manifest.json",
    JSON.stringify(
      {
        appVersion: "0.5.13",
        engineVersion: `0.5.13-m${CHROMIUM_VERSION}`,
        chromiumVersion: CHROMIUM_VERSION,
        chromiumCommit: CHROMIUM_COMMIT,
        r2BaseUrl: "https://engine.zan.bz",
        artifacts: {},
      },
      null,
      2,
    ),
  );

  git(repo, ["add", "."]);
  git(repo, ["commit", "-q", "-m", "seed"]);
  const baseSha = git(repo, ["rev-parse", "HEAD"]);

  const macRecord = recordFor(repo, baseSha, "darwin-arm64", SHA_MAC_1, "receipt", "default");
  const winRecord = recordFor(repo, baseSha, "win32-x64", SHA_WIN_1, "receipt", "default");
  writeFile(
    repo,
    "engine-manifest.json",
    JSON.stringify(
      {
        appVersion: "0.5.13",
        engineVersion: `0.5.13-m${CHROMIUM_VERSION}`,
        chromiumVersion: CHROMIUM_VERSION,
        chromiumCommit: CHROMIUM_COMMIT,
        r2BaseUrl: "https://engine.zan.bz",
        artifacts: {
          "darwin-arm64": {
            platform: "darwin-arm64",
            url: `0.5.13-m${CHROMIUM_VERSION}/zan-engine-0.5.13-m${CHROMIUM_VERSION}-darwin-arm64.tar.gz`,
            sha256: SHA_MAC_1, size: 1000, treeSha256: TREE_MAC, symbolsUrl: "", build: macRecord, deltas: [],
          },
          "win32-x64": {
            platform: "win32-x64",
            url: `0.5.13-m${CHROMIUM_VERSION}/zan-engine-0.5.13-m${CHROMIUM_VERSION}-win32-x64.zip`,
            sha256: SHA_WIN_1, size: 2000, treeSha256: TREE_WIN, symbolsUrl: "", build: winRecord, deltas: [],
          },
        },
      },
      null,
      2,
    ),
  );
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

  return {
    tmp, repo, headSha,
    cleanup: () => fs.rmSync(tmp, { recursive: true, force: true }),
  };
}

function prepareStubRun(remoteMainSha) {
  return (cmd, args) => {
    if (cmd === "git" && args.includes("ls-remote")) return `${remoteMainSha}\trefs/heads/main\n`;
    return "";
  };
}

function makeSnippet(repo, commit, platform, version, sha256, treeSha256) {
  const engineVersion = `${version}-m${CHROMIUM_VERSION}`;
  const ext = platform === "darwin-arm64" ? "tar.gz" : "zip";
  return {
    platform,
    url: `${engineVersion}/zan-engine-${engineVersion}-${platform}.${ext}`,
    sha256, size: 123456, treeSha256, symbolsUrl: "",
    build: recordFor(repo, commit, platform, sha256, "receipt", "default"),
    deltas: [],
  };
}

describe("release-cut plan", () => {
  it("classifies UI-only channel and paginated open PRs into blocks_freeze, release_critical, and parallel_safe", async () => {
    const fx = createFixtureRepo({ driftMode: "none" });
    try {
      let pageCalls = 0;
      const run = (cmd, args) => {
        if (cmd === "gh" && args[0] === "api" && args[1] === "graphql") {
          pageCalls++;
          if (pageCalls === 1) {
            return graphqlPrsResponse(
              [
                { number: 970, title: "fix(engine): tweak overlay", files: ["engine/overlay/chrome/browser/ui/zan/stub.cc"] },
                { number: 971, title: "fix(updater): handle retry", files: ["updater/pion/src/main.pion"] },
              ],
              { hasNextPage: true, endCursor: "cursor-2" },
            );
          }
          return graphqlPrsResponse([
            { number: 972, title: "fix: avoid crash on close", files: ["ui/packages/zan_shell/src/tab.pion"] },
            { number: 973, title: "style(sidebar): tighten padding", files: ["ui/packages/zan_shell/src/sidebar.pion"] },
          ]);
        }
        if (cmd === "gh" && args[0] === "issue" && args[1] === "list") return "[]";
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      };

      const res = await runPlan({ repo: fx.repo }, { run });
      assert.equal(pageCalls, 2);
      assert.equal(res.channel, "UI-only");
      assert.deepEqual(res.prs.blocks_freeze.map((p) => p.number), [970]);
      assert.deepEqual(res.prs.release_critical.map((p) => p.number), [971, 972]);
      assert.deepEqual(res.prs.parallel_safe.map((p) => p.number), [973]);
    } finally {
      fx.cleanup();
    }
  });

  it("marks channel as Blocked when a platform build record is invalid even with 0 drift", async () => {
    const fx = createFixtureRepo({ driftMode: "none" });
    try {
      const mPath = path.join(fx.repo, "engine-manifest.json");
      const m = JSON.parse(fs.readFileSync(mPath, "utf8"));
      m.artifacts["darwin-arm64"].build.artifactSha256 = "f".repeat(64);
      fs.writeFileSync(mPath, JSON.stringify(m, null, 2));

      const run = (cmd, args) => {
        if (cmd === "gh" && args[0] === "api" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "issue" && args[1] === "list") return "[]";
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      };
      const res = await runPlan({ repo: fx.repo }, { run });
      assert.equal(res.channel, "Blocked");
      assert.deepEqual(res.blockedPlatforms, ["darwin-arm64"]);
    } finally {
      fx.cleanup();
    }
  });

  it("detects Full-Host channel and fails closed on truncated PR files", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const run = (cmd, args) => {
        if (cmd === "gh" && args[0] === "api" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "issue" && args[1] === "list") return "[]";
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      };
      const res = await runPlan({ repo: fx.repo }, { run });
      assert.equal(res.channel, "Full-Host");
      assert.deepEqual(res.driftedPlatforms, ["darwin-arm64", "win32-x64"]);

      const runTrunc = () => graphqlPrsResponse([{ number: 999, title: "big", files: ["a"], filesTruncated: true }]);
      await assert.rejects(() => runPlan({ repo: fx.repo }, { run: runTrunc }), /truncated/);
    } finally {
      fx.cleanup();
    }
  });

  it("classifyOpenPrs handles release workflow path and rejects missing files", () => {
    const buckets = classifyOpenPrs([
      { number: 1, title: "ci: tune release workflow", files: [{ path: ".github/workflows/release.yml" }] },
      { number: 2, title: "docs: clarify architecture", files: [{ path: "README.md" }] },
    ]);
    assert.deepEqual(buckets.release_critical.map((p) => p.number), [1]);
    assert.deepEqual(buckets.parallel_safe.map((p) => p.number), [2]);
    assert.throws(() => classifyOpenPrs([{ number: 3, title: "no files" }]), /missing files list/);
  });
});

describe("release-cut cut-hosts", () => {
  const testPioncTmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-release-cut-pionc-"));
  const testPioncBin = path.join(testPioncTmp, process.platform === "win32" ? "pionc.exe" : "pionc2");
  fs.writeFileSync(testPioncBin, "#!/bin/sh\nexit 0\n", { mode: 0o755 });
  after(() => fs.rmSync(testPioncTmp, { recursive: true, force: true }));
  const validEnv = { CLOUDFLARE_ACCOUNT_ID: "acct-test", ZAN_ENGINE_CF_API_TOKEN: "tok-test", PIONC: testPioncBin };
  const plentyDisk = () => 80 * 1024 ** 3;
  const head200 = async () => ({
    status: 200,
    headers: { get: (k) => (k.toLowerCase() === "content-length" ? "123456" : null) },
    body: { cancel: async () => {} },
  });
  const head404 = async () => ({ status: 404, body: { cancel: async () => {} } });
  const makeStatefulHead = (uploadedUrls) => async (url) => {
    if (!uploadedUrls.has(url)) return { status: 404, body: { cancel: async () => {} } };
    const len = uploadedUrls.get(url);
    return {
      status: 200,
      headers: { get: (k) => (k.toLowerCase() === "content-length" ? String(len) : null) },
      body: { cancel: async () => {} },
    };
  };
  const sha256Of = (buf) => crypto.createHash("sha256").update(buf).digest("hex");
  const mockR2Fetch = (objectsByUrl) => async (url, init = {}) => {
    const entry = objectsByUrl.get(url);
    if (!entry) return { status: 404, body: { cancel: async () => {} } };
    if (init.method === "HEAD") {
      return {
        status: 200,
        headers: { get: (k) => (k.toLowerCase() === "content-length" ? String(entry.length) : null) },
        body: { cancel: async () => {} },
      };
    }
    return { status: 200, arrayBuffer: async () => entry };
  };

  function makeGitRunner(fx, handler) {
    return (cmd, args, opts) => {
      if (cmd === "git") {
        if (args.includes("ls-remote")) return `${fx.headSha}\trefs/heads/main\n`;
        return execFileSync(cmd, args, { encoding: "utf8", ...opts, env: { ...process.env, ...opts?.env, PATH: process.env.PATH } });
      }
      return handler(cmd, args, opts);
    };
  }

  function gcloudAuthHandler(account = "operator@example.com", cfgOverride = {}) {
    return (cmd, args) => {
      if (cmd === "gcloud" && args[0] === "config" && args[1] === "list") {
        return JSON.stringify({
          core: { account: cfgOverride.coreAccount ?? account ?? "" },
          auth: {
            credential_file_override: cfgOverride.credentialFileOverride ?? "",
            impersonate_service_account: cfgOverride.impersonate ?? "",
            access_token_file: cfgOverride.accessTokenFile ?? "",
          },
        });
      }
      if (cmd === "gcloud" && args[0] === "auth" && args[1] === "list") {
        return JSON.stringify(account ? [{ account, status: "ACTIVE" }] : []);
      }
      if (cmd === "gcloud" && args[0] === "auth" && args[1] === "print-access-token") {
        return "ya29.mock-access-token\n";
      }
      return null;
    };
  }

  it("rejects free disk < 40 GiB and rejects --min-free-gib below 40 GiB floor", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const run = makeGitRunner(fx, () => "");
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out"), minFreeGib: 10 }, { run, getFreeBytes: plentyDisk, env: validEnv }),
        /must be >= 40 GiB/,
      );
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out") }, { run, getFreeBytes: () => 25 * 1024 ** 3, env: validEnv }),
        /Insufficient free disk space.*25\.0 GiB.*require >= 40 GiB/,
      );
    } finally {
      fx.cleanup();
    }
  });

  it("rejects gcloud override/token env vars, config overrides, core.account mismatch, and service accounts", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const runEmpty = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        return gcloudAuthHandler("")(cmd, args) ?? "";
      });
      for (const badEnv of [
        { GOOGLE_APPLICATION_CREDENTIALS: "/tmp/sa.json" },
        { CLOUDSDK_AUTH_ACCESS_TOKEN: "ya29.secret" },
        { CLOUDSDK_AUTH_ACCESS_TOKEN_FILE: "/tmp/tok" },
      ]) {
        await assert.rejects(
          () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out") }, {
            run: runEmpty, getFreeBytes: plentyDisk, env: { ...validEnv, ...badEnv },
          }),
          /Refusing gcloud credential override env var/,
        );
      }

      const runCfgOverride = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        return gcloudAuthHandler("operator@example.com", { credentialFileOverride: "/tmp/cred.json" })(cmd, args) ?? "";
      });
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out") }, { run: runCfgOverride, getFreeBytes: plentyDisk, env: validEnv }),
        /auth\.credential_file_override/,
      );

      const runMismatch = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        return gcloudAuthHandler("operator@example.com", { coreAccount: "other@example.com" })(cmd, args) ?? "";
      });
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out") }, { run: runMismatch, getFreeBytes: plentyDisk, env: validEnv }),
        /core\.account.*does not match/,
      );

      const runSa = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        return gcloudAuthHandler("bot@afk-internal.iam.gserviceaccount.com")(cmd, args) ?? "";
      });
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out") }, { run: runSa, getFreeBytes: plentyDisk, env: validEnv }),
        /Refusing non-human gcloud identity/,
      );
    } finally {
      fx.cleanup();
    }
  });

  it("blocks cut-hosts when a platform build record is unrecorded or invalid before freeze or GCP", async () => {
    const fx = createFixtureRepo({ driftMode: "none" });
    try {
      const mPath = path.join(fx.repo, "engine-manifest.json");
      const m = JSON.parse(fs.readFileSync(mPath, "utf8"));
      delete m.artifacts["win32-x64"].build;
      fs.writeFileSync(mPath, JSON.stringify(m, null, 2));
      git(fx.repo, ["add", "engine-manifest.json"]);
      git(fx.repo, ["commit", "-q", "-m", "drop win build record"]);
      fx.headSha = git(fx.repo, ["rev-parse", "HEAD"]);
      git(fx.repo, ["update-ref", "refs/remotes/origin/main", fx.headSha]);

      let ghCalled = false;
      const run = makeGitRunner(fx, () => { ghCalled = true; return ""; });
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out") }, { run, getFreeBytes: plentyDisk, env: validEnv }),
        /Refusing cut-hosts: engine-manifest\.json has invalid\/unrecorded build record\(s\) for win32-x64/,
      );
      assert.equal(ghCalled, false);
    } finally {
      fx.cleanup();
    }
  });

  it("verifies Mac HEAD 200 before GCP on Windows-only drift", async () => {
    const fx = createFixtureRepo({ driftMode: "win-only" });
    try {
      const headUrls = [];
      let winStarted = false;
      const run = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "variable") return "";
        const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
        if (auth !== null) return auth;
        if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
          winStarted = true;
          return "";
        }
        return "";
      });
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out") }, {
          run, getFreeBytes: plentyDisk, env: validEnv,
          fetchImpl: async (url) => { headUrls.push(url); return { status: 404, body: { cancel: async () => {} } }; },
        }),
        /R2 HEAD liveness check failed.*darwin-arm64/,
      );
      assert.equal(winStarted, false);
      assert.equal(headUrls.length, 2);
      assert.ok(headUrls.some((u) => u.includes("0.5.14-m") && u.includes("win32-x64")));
      assert.ok(headUrls.some((u) => u.includes("0.5.13-m") && u.includes("darwin-arm64")));
    } finally {
      fx.cleanup();
    }
  });

  it("runs darwin-arm64 and win32-x64 truly in parallel under --platform all (overlap > 0)", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const outDir = path.join(fx.tmp, "out-parallel");
      let inFlight = 0;
      let maxInFlight = 0;
      let macStarted = false;
      let winStarted = false;
      let releaseBoth;
      const bothStarted = new Promise((resolve, reject) => {
        const timer = setTimeout(() => reject(new Error("Timed out waiting for concurrent Mac + Win overlap")), 2000);
        releaseBoth = () => { clearTimeout(timer); resolve(); };
      });
      const maybeRelease = () => {
        if (macStarted && winStarted) releaseBoth();
      };

      const run = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
        if (cmd === "gh" && args[0] === "variable") return "";
        const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
        if (auth !== null) return auth;
        throw new Error(`Unexpected sync run: ${cmd} ${args.join(" ")}`);
      });

      const uploadedParallel = new Map();
      const runAsync = async (cmd, args) => {
        if (cmd === "gcloud" && args[0] === "compute" && args[2] === "list") return "";
        if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
          inFlight++;
          maxInFlight = Math.max(maxInFlight, inFlight);
          macStarted = true;
          maybeRelease();
          await bothStarted;
          inFlight--;
          const manifestOut = args[args.indexOf("--manifest-out") + 1];
          const snip = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC);
          fs.writeFileSync(manifestOut, JSON.stringify(snip));
          return "";
        }
        if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
          for (let i = 0; i < args.length; i++) {
            if (args[i] === "--file" && args[i + 1]) {
              const r2Key = args[i + 1].slice(args[i + 1].lastIndexOf(":") + 1);
              uploadedParallel.set(`https://engine.zan.bz/${r2Key}`, 123456);
            }
          }
          return "[]";
        }
        if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
          inFlight++;
          maxInFlight = Math.max(maxInFlight, inFlight);
          winStarted = true;
          maybeRelease();
          await bothStarted;
          inFlight--;
          const stageDir = args[args.indexOf("--out-dir") + 1];
          const snip = makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN);
          uploadedParallel.set(`https://engine.zan.bz/${snip.url}`, snip.size);
          fs.writeFileSync(path.join(stageDir, "win32-x64.manifest.json"), JSON.stringify(snip));
          return "";
        }
        throw new Error(`Unexpected async run: ${cmd} ${args.join(" ")}`);
      };

      const res = await runCutHosts({ repo: fx.repo, version: "0.5.14", outDir }, {
        run, runAsync, getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(uploadedParallel), env: validEnv, nowSec: () => 1700000500,
      });
      assert.equal(res.platform, "all");
      assert.equal(maxInFlight, 2, "build-mac-host.mjs and gcp-win-release.mjs must overlap concurrently");
      assert.ok(fs.existsSync(path.join(outDir, "0.5.14-darwin-arm64.manifest.json")));
      assert.ok(fs.existsSync(path.join(outDir, "0.5.14-win32-x64.manifest.json")));
    } finally {
      fx.cleanup();
    }
  });

  it("supports --platform darwin-arm64 without gcloud credentials, skips when Mac has 0 drift, and rejects invalid --platform", async () => {
    const fxBoth = createFixtureRepo({ driftMode: "both" });
    const fxWinOnly = createFixtureRepo({ driftMode: "win-only" });
    try {
      const outDir = path.join(fxBoth.tmp, "out-mac-only");
      let gcloudCalls = 0;
      let winCalls = 0;
      const uploadedMacOnly = new Map();
      const runNoGcloud = makeGitRunner(fxBoth, (cmd, args) => {
        if (cmd === "gcloud") {
          gcloudCalls++;
          throw new Error("gcloud must not be invoked for --platform darwin-arm64");
        }
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
        if (cmd === "gh" && args[0] === "variable") return "";
        if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
          const manifestOut = args[args.indexOf("--manifest-out") + 1];
          fs.writeFileSync(manifestOut, JSON.stringify(makeSnippet(fxBoth.repo, fxBoth.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC)));
          return "";
        }
        if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
          for (let i = 0; i < args.length; i++) {
            if (args[i] === "--file" && args[i + 1]) {
              const r2Key = args[i + 1].slice(args[i + 1].lastIndexOf(":") + 1);
              uploadedMacOnly.set(`https://engine.zan.bz/${r2Key}`, 123456);
            }
          }
          return "[]";
        }
        if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
          winCalls++;
          throw new Error("gcp-win-release.mjs must not be invoked for --platform darwin-arm64");
        }
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      });

      const res = await runCutHosts({ repo: fxBoth.repo, version: "0.5.14", platform: "darwin-arm64", outDir }, {
        run: runNoGcloud, getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(uploadedMacOnly), env: validEnv, nowSec: () => 1700000501,
      });
      assert.equal(res.platform, "darwin-arm64");
      assert.equal(res.gcloudAccount, null);
      assert.equal(gcloudCalls, 0);
      assert.equal(winCalls, 0);
      assert.ok(fs.existsSync(path.join(outDir, "0.5.14-darwin-arm64.manifest.json")));
      assert.equal(fs.existsSync(path.join(outDir, "0.5.14-win32-x64.manifest.json")), false);

      // Verify --allow-args-change defaults false and forwards to build-mac-host.mjs only when set.
      assert.equal(parseCliArgs(["cut-hosts", "--version", "0.5.14"]).opts.allowArgsChange, false);
      assert.equal(parseCliArgs(["cut-hosts", "--version", "0.5.14", "--allow-args-change"]).opts.allowArgsChange, true);
      for (const allowArgsChange of [false, true]) {
        const macBuildArgs = [];
        const uploadedAllowArgs = new Map();
        const outDirArgs = path.join(fxBoth.tmp, `out-allow-args-${allowArgsChange ? "on" : "off"}`);
        const runCapture = makeGitRunner(fxBoth, (cmd, args) => {
          if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
          if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
          if (cmd === "gh" && args[0] === "variable") return "";
          if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
            macBuildArgs.push(args);
            const manifestOut = args[args.indexOf("--manifest-out") + 1];
            fs.writeFileSync(manifestOut, JSON.stringify(makeSnippet(fxBoth.repo, fxBoth.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC)));
            return "";
          }
          if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
            for (let i = 0; i < args.length; i++) {
              if (args[i] === "--file" && args[i + 1]) {
                const r2Key = args[i + 1].slice(args[i + 1].lastIndexOf(":") + 1);
                uploadedAllowArgs.set(`https://engine.zan.bz/${r2Key}`, 123456);
              }
            }
            return "[]";
          }
          throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
        });
        await runCutHosts(
          { repo: fxBoth.repo, version: "0.5.14", platform: "darwin-arm64", outDir: outDirArgs, allowArgsChange },
          { run: runCapture, getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(uploadedAllowArgs), env: validEnv, nowSec: () => 1700000502 },
        );
        assert.equal(macBuildArgs.length, 1);
        assert.equal(macBuildArgs[0].includes("--allow-args-change"), allowArgsChange);
      }

      // Zero Mac drift -> cleanly skipped without calling gcloud.
      const runWinOnly = makeGitRunner(fxWinOnly, (cmd, args) => {
        throw new Error(`Should skip before calling external commands: ${cmd} ${args.join(" ")}`);
      });
      const skipRes = await runCutHosts({ repo: fxWinOnly.repo, version: "0.5.14", platform: "darwin-arm64", outDir: path.join(fxWinOnly.tmp, "out") }, {
        run: runWinOnly, getFreeBytes: plentyDisk, env: validEnv,
      });
      assert.equal(skipRes.skipped, true);
      assert.equal(skipRes.platform, "darwin-arm64");

      // Invalid or explicit empty --platform -> fail closed before any external runner call.
      let externalCalls = 0;
      const failIfCalled = () => {
        externalCalls++;
        throw new Error("External runner must not be called on invalid --platform");
      };
      for (const badArgv of [
        ["cut-hosts", "--version", "0.5.14", "--platform="],
        ["cut-hosts", "--version", "0.5.14", "--platform", ""],
        ["cut-hosts", "--version", "0.5.14", "--platform", "   "],
        ["cut-hosts", "--version", "0.5.14", "--platform=linux-x64"],
      ]) {
        await assert.rejects(() => main(badArgv, { run: failIfCalled }), /Invalid --platform/);
      }
      for (const badPlatform of ["", "   ", null, "linux-x64"]) {
        await assert.rejects(
          () => runCutHosts({ repo: fxBoth.repo, version: "0.5.14", platform: badPlatform, outDir }, {
            run: failIfCalled, getFreeBytes: plentyDisk, env: validEnv,
          }),
          /Invalid --platform/,
        );
      }
      assert.equal(externalCalls, 0);
    } finally {
      fxBoth.cleanup();
      fxWinOnly.cleanup();
    }
  });

  it("enforces Mac-first guardrail on --platform win32-x64 (including SHA-256 verification of promoted Mac objects) and reuses verified Mac manifest once cut", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const outDir = path.join(fx.tmp, "out-win-decoupled");
      let gcpCalls = 0;
      let macBuildCalls = 0;
      const run = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
        if (cmd === "gh" && args[0] === "variable") return "";
        const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
        if (auth !== null) return auth;
        if (cmd === "gcloud" && args[0] === "compute" && args[2] === "list") return "";
        if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
          macBuildCalls++;
          throw new Error("build-mac-host.mjs must not run under --platform win32-x64");
        }
        if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
          gcpCalls++;
          const stageDir = args[args.indexOf("--out-dir") + 1];
          const winBytes = Buffer.from("win-host-bytes");
          const winSnip = makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", sha256Of(winBytes), TREE_WIN);
          winSnip.size = winBytes.length;
          r2Objects.set(`https://engine.zan.bz/${winSnip.url}`, winBytes);
          fs.writeFileSync(path.join(stageDir, "win32-x64.manifest.json"), JSON.stringify(winSnip));
          return "";
        }
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      });

      const macBytes = Buffer.from("mac-host-tarball-bytes");
      const macDeltaBytes = Buffer.from("mac-delta-bytes");
      const macDeltaRel = `0.5.14-m${CHROMIUM_VERSION}/deltas/darwin-arm64-from-0.5.13.zdelta`;
      const macSnip = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", sha256Of(macBytes), TREE_MAC);
      macSnip.size = macBytes.length;
      macSnip.deltas = [{ url: macDeltaRel, sha256: sha256Of(macDeltaBytes), size: macDeltaBytes.length }];
      const r2Objects = new Map([
        [`https://engine.zan.bz/${macSnip.url}`, macBytes],
        [`https://engine.zan.bz/${macDeltaRel}`, macDeltaBytes],
      ]);

      // 1. No verified Mac manifest yet + Mac has drift (and R2 empty) -> fail closed with 0 GCP calls!
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "win32-x64", outDir }, {
          run, getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv, nowSec: () => 1700000502,
        }),
        /Refusing --platform win32-x64 GCP cut.*darwin-arm64/,
      );
      assert.equal(gcpCalls, 0);

      // 2. Promoted Mac manifest exists, Content-Length matches, but R2 content SHA-256 is corrupted -> fail closed with 0 GCP calls!
      fs.mkdirSync(outDir, { recursive: true });
      fs.writeFileSync(path.join(outDir, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(macSnip, null, 2));
      const corruptedMainR2 = new Map(r2Objects);
      corruptedMainR2.set(`https://engine.zan.bz/${macSnip.url}`, Buffer.from("MAC-HOST-TARBALL-BYTES"));
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "win32-x64", outDir }, {
          run, getFreeBytes: plentyDisk, fetchImpl: mockR2Fetch(corruptedMainR2), env: validEnv, nowSec: () => 1700000502,
        }),
        /SHA-256 mismatch/,
      );
      assert.equal(gcpCalls, 0);

      const corruptedDeltaR2 = new Map(r2Objects);
      corruptedDeltaR2.set(`https://engine.zan.bz/${macDeltaRel}`, Buffer.from("MAC-DELTA-BYTES"));
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "win32-x64", outDir }, {
          run, getFreeBytes: plentyDisk, fetchImpl: mockR2Fetch(corruptedDeltaR2), env: validEnv, nowSec: () => 1700000502,
        }),
        /SHA-256 mismatch/,
      );
      assert.equal(gcpCalls, 0);

      // 3. Once Mac manifest objects pass both HEAD content-length and GET SHA-256 -> Win cuts cleanly without rebuilding Mac.
      const res = await runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "win32-x64", outDir }, {
        run, getFreeBytes: plentyDisk, fetchImpl: mockR2Fetch(r2Objects), env: validEnv, nowSec: () => 1700000503,
      });
      assert.equal(res.platform, "win32-x64");
      assert.equal(gcpCalls, 1);
      assert.equal(macBuildCalls, 0);
      assert.equal(res.artifacts["darwin-arm64"].reused, true);
      assert.ok(fs.existsSync(path.join(outDir, "0.5.14-win32-x64.manifest.json")));
    } finally {
      fx.cleanup();
    }
  });

  it("defaultRunAsync waits for child close after SIGTERM on maxBuffer overflow before rejecting or running --cleanup, and streams tail in captureOutput:false", async () => {
    const fx = createFixtureRepo({ driftMode: "win-only" });
    try {
      const events = [];
      let childClosed = false;
      const makeDelayedOverflowSpawn = () => () => {
        const child = new EventEmitter();
        child.stdout = new EventEmitter();
        child.stderr = new EventEmitter();
        child.kill = (sig) => {
          events.push(`kill:${sig}`);
          if (sig === "SIGTERM") {
            setTimeout(() => {
              childClosed = true;
              events.push("child:close");
              child.emit("close", null, "SIGTERM");
            }, 60);
          }
        };
        setTimeout(() => {
          child.stdout.emit("data", Buffer.from("0123456789abcdefghijklmnopqrstuvwxyz"));
        }, 5);
        return child;
      };

      // 1. Direct defaultRunAsync: reject MUST happen strictly after child close.
      await assert.rejects(
        () => defaultRunAsync("fake-cmd", [], { maxBuffer: 16, killGraceMs: 500, spawnImpl: makeDelayedOverflowSpawn() }),
        (err) => {
          assert.match(err.message, /stdout maxBuffer \(16\) exceeded/);
          assert.equal(childClosed, true, "defaultRunAsync must not reject before child emits close");
          events.push("rejected");
          return true;
        },
      );
      assert.deepEqual(events, ["kill:SIGTERM", "child:close", "rejected"]);

      // 1b. Child emits EPERM error during SIGTERM after maxBuffer overflow -> still wait for close before rejecting and attach err.killError.
      const epermEvents = [];
      let epermClosed = false;
      const epermSpawn = () => {
        const child = new EventEmitter();
        child.stdout = new EventEmitter();
        child.stderr = new EventEmitter();
        child.kill = (sig) => {
          epermEvents.push(`kill:${sig}`);
          if (sig === "SIGTERM") {
            const eperm = Object.assign(new Error("kill EPERM"), { code: "EPERM" });
            epermEvents.push("child:error:EPERM");
            child.emit("error", eperm);
            setTimeout(() => {
              epermClosed = true;
              epermEvents.push("child:close");
              child.emit("close", 1, null);
            }, 60);
          }
        };
        setTimeout(() => {
          child.stdout.emit("data", Buffer.from("0123456789abcdefghijklmnopqrstuvwxyz"));
        }, 5);
        return child;
      };
      await assert.rejects(
        () => defaultRunAsync("fake-cmd", [], { maxBuffer: 16, killGraceMs: 500, spawnImpl: epermSpawn }),
        (err) => {
          assert.match(err.message, /stdout maxBuffer \(16\) exceeded/);
          assert.equal(epermClosed, true, "defaultRunAsync must not reject on EPERM error before child emits close");
          assert.equal(err.killError?.code, "EPERM");
          epermEvents.push("rejected");
          return true;
        },
      );
      assert.deepEqual(epermEvents, ["kill:SIGTERM", "child:error:EPERM", "child:close", "rejected"]);

      // 2. captureOutput: false must NOT kill on large output and returns only bounded tail.
      const tailSpawn = () => {
        const child = new EventEmitter();
        child.stdout = new EventEmitter();
        child.stderr = new EventEmitter();
        child.kill = () => { throw new Error("captureOutput:false must not kill on output volume"); };
        setTimeout(() => {
          child.stdout.emit("data", Buffer.from("a".repeat(120)));
          child.stdout.emit("data", Buffer.from("TAIL-MARKER"));
          child.emit("close", 0, null);
        }, 5);
        return child;
      };
      const tailOut = await defaultRunAsync("fake-build", [], { captureOutput: false, maxBuffer: 16, tailBytes: 16, spawnImpl: tailSpawn });
      assert.equal(tailOut.length, 16);
      assert.ok(tailOut.endsWith("TAIL-MARKER"));

      // 3. Integrated with runCutHosts: --cleanup must not start until after gcp-win-release.mjs emits close.
      const cutEvents = [];
      let winChildClosed = false;
      const run = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
        if (cmd === "gh" && args[0] === "variable") return "";
        const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
        if (auth !== null) return auth;
        throw new Error(`Unexpected sync: ${cmd} ${args.join(" ")}`);
      });
      const runAsync = (cmd, args, opts) => {
        if (cmd === "gcloud" && args[0] === "compute" && args[2] === "list") return Promise.resolve("");
        if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs") && args.includes("--cleanup")) {
          assert.equal(winChildClosed, true, "--cleanup must not execute before original child exited");
          cutEvents.push("cleanup:start");
          return Promise.resolve("");
        }
        if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
          return defaultRunAsync(cmd, args, {
            ...opts,
            captureOutput: true,
            maxBuffer: 16,
            killGraceMs: 500,
            spawnImpl: () => {
              const child = new EventEmitter();
              child.stdout = new EventEmitter();
              child.stderr = new EventEmitter();
              child.kill = (sig) => {
                cutEvents.push(`win:kill:${sig}`);
                if (sig === "SIGTERM") {
                  setTimeout(() => {
                    winChildClosed = true;
                    cutEvents.push("win:close");
                    child.emit("close", null, "SIGTERM");
                  }, 60);
                }
              };
              setTimeout(() => child.stdout.emit("data", Buffer.from("0123456789abcdefghijklmnopqrstuvwxyz")), 5);
              return child;
            },
          });
        }
        throw new Error(`Unexpected async: ${cmd} ${args.join(" ")}`);
      };
      const manifestMacUrl = `https://engine.zan.bz/0.5.13-m${CHROMIUM_VERSION}/zan-engine-0.5.13-m${CHROMIUM_VERSION}-darwin-arm64.tar.gz`;
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out-close-order") }, {
          run,
          runAsync,
          getFreeBytes: plentyDisk,
          env: validEnv,
          nowSec: () => 1700000509,
          fetchImpl: async (url) => {
            if (url === manifestMacUrl) {
              return { status: 200, headers: { get: (k) => (k.toLowerCase() === "content-length" ? "1000" : null) }, body: { cancel: async () => {} } };
            }
            return { status: 404, body: { cancel: async () => {} } };
          },
        }),
        /stdout maxBuffer \(16\) exceeded/,
      );
      assert.deepEqual(cutEvents, ["win:kill:SIGTERM", "win:close", "cleanup:start"]);
    } finally {
      fx.cleanup();
    }
  });

  it("preserves succeeded Mac or Win manifest on partial parallel failure (fresh Win build and reused promoted Win), and retains both errors when both fail", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const outDir = path.join(fx.tmp, "out-partial");
      const uploadedPartial = new Map();
      let macUploadCalls = 0;
      let cleanupCalled = false;
      const runPartial = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
        if (cmd === "gh" && args[0] === "variable") return "";
        const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
        if (auth !== null) return auth;
        if (cmd === "gcloud" && args[0] === "compute" && args[2] === "list") return "";
        if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
          const manifestOut = args[args.indexOf("--manifest-out") + 1];
          fs.writeFileSync(manifestOut, JSON.stringify(makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC)));
          return "";
        }
        if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
          macUploadCalls++;
          for (let i = 0; i < args.length; i++) {
            if (args[i] === "--file" && args[i + 1]) {
              const r2Key = args[i + 1].slice(args[i + 1].lastIndexOf(":") + 1);
              uploadedPartial.set(`https://engine.zan.bz/${r2Key}`, 123456);
            }
          }
          return "[]";
        }
        if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
          if (args.includes("--cleanup")) {
            cleanupCalled = true;
            return "";
          }
          throw new Error("spot vm preempted");
        }
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      });

      let partialErr = null;
      try {
        await runCutHosts({ repo: fx.repo, version: "0.5.14", outDir }, {
          run: runPartial, getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(uploadedPartial), env: validEnv, nowSec: () => 1700000504,
        });
      } catch (err) {
        partialErr = err;
      }
      assert.ok(partialErr);
      assert.match(partialErr.message, /darwin-arm64: built and staged locally.*R2 upload skipped/);
      assert.match(partialErr.message, /win32-x64: failed/);
      assert.match(partialErr.message, /spot vm preempted/);
      assert.equal(macUploadCalls, 0, "Mac R2 upload must not run when Win fails under --platform all");
      assert.equal(uploadedPartial.size, 0, "Zero immutable R2 keys must be written when Win fails");
      assert.equal(cleanupCalled, true);
      assert.equal(partialErr.cleanupAudit.clean, true);
      assert.equal(partialErr.platformStatus["darwin-arm64"], "staged");
      assert.ok(partialErr.stagedMacManifest && fs.existsSync(partialErr.stagedMacManifest), "Staged Mac manifest must be preserved on disk");
      assert.equal(fs.existsSync(path.join(outDir, "0.5.14-darwin-arm64.manifest.json")), false, "Promoted Mac manifest must not be written without R2 upload");
      assert.equal(fs.existsSync(path.join(outDir, "0.5.14-win32-x64.manifest.json")), false);

      // Mac fails + fresh Win build succeeds -> Win manifest preserved & post-build GCP audit ran.
      const outDirMacFailWinFresh = path.join(fx.tmp, "out-mac-fail-win-fresh");
      const uploadedMacFailWinFresh = new Map();
      let winAuditCalls = 0;
      const runMacFailWinFresh = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
        if (cmd === "gh" && args[0] === "variable") return "";
        const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
        if (auth !== null) return auth;
        if (cmd === "gcloud" && args[0] === "compute" && args[2] === "list") {
          winAuditCalls++;
          return "";
        }
        if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) throw new Error("mac build broke");
        if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
          const stageDir = args[args.indexOf("--out-dir") + 1];
          const snip = makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN);
          uploadedMacFailWinFresh.set(`https://engine.zan.bz/${snip.url}`, snip.size);
          fs.writeFileSync(path.join(stageDir, "win32-x64.manifest.json"), JSON.stringify(snip));
          return "";
        }
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      });
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: outDirMacFailWinFresh }, {
          run: runMacFailWinFresh, getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(uploadedMacFailWinFresh), env: validEnv, nowSec: () => 1700000506,
        }),
        /darwin-arm64: failed; win32-x64: succeeded and preserved[\s\S]*mac build broke/,
      );
      assert.equal(winAuditCalls, 3, "fresh Win build must run instances/disks/routers zero-resource audit");
      assert.ok(fs.existsSync(path.join(outDirMacFailWinFresh, "0.5.14-win32-x64.manifest.json")));
      assert.equal(fs.existsSync(path.join(outDirMacFailWinFresh, "0.5.14-darwin-arm64.manifest.json")), false);

      // Mac fails + Win reuses already-promoted manifest -> 0 gcp-win-release.mjs calls, Win manifest preserved.
      const outDirMacFailWinReuse = path.join(fx.tmp, "out-mac-fail-win-reuse");
      fs.mkdirSync(outDirMacFailWinReuse, { recursive: true });
      const winReuseBytes = Buffer.from("win-reused-zip-bytes");
      const winReuseSnip = makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", sha256Of(winReuseBytes), TREE_WIN);
      winReuseSnip.size = winReuseBytes.length;
      fs.writeFileSync(path.join(outDirMacFailWinReuse, "0.5.14-win32-x64.manifest.json"), JSON.stringify(winReuseSnip, null, 2));
      const winReuseR2 = new Map([[`https://engine.zan.bz/${winReuseSnip.url}`, winReuseBytes]]);
      let gcpCallsOnReuse = 0;
      const runMacFailWinReuse = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
        if (cmd === "gh" && args[0] === "variable") return "";
        const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
        if (auth !== null) return auth;
        if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) throw new Error("mac compile failed");
        if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
          gcpCallsOnReuse++;
          throw new Error("should not spawn GCP when reusing promoted Win manifest");
        }
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      });
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: outDirMacFailWinReuse }, {
          run: runMacFailWinReuse, getFreeBytes: plentyDisk, fetchImpl: mockR2Fetch(winReuseR2), env: validEnv, nowSec: () => 1700000507,
        }),
        /darwin-arm64: failed; win32-x64: succeeded and preserved[\s\S]*mac compile failed/,
      );
      assert.equal(gcpCallsOnReuse, 0);
      assert.ok(fs.existsSync(path.join(outDirMacFailWinReuse, "0.5.14-win32-x64.manifest.json")));

      // Dual failure preserves both Mac and Win error messages.
      const outDirDual = path.join(fx.tmp, "out-dual-fail");
      const runDualFail = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
        if (cmd === "gh" && args[0] === "variable") return "";
        const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
        if (auth !== null) return auth;
        if (cmd === "gcloud" && args[0] === "compute" && args[2] === "list") return "";
        if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) throw new Error("mac compile error");
        if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
          if (args.includes("--cleanup")) return "";
          throw new Error("win gcp error");
        }
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      });
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: outDirDual }, {
          run: runDualFail, getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv, nowSec: () => 1700000505,
        }),
        /mac compile error[\s\S]*win gcp error/,
      );
    } finally {
      fx.cleanup();
    }
  });

  it("reuses verified Mac snippet on retry without rebuilding or re-uploading Mac, and preserves cleanupError on Win failure", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const outDir = path.join(fx.tmp, "out");
      fs.mkdirSync(outDir, { recursive: true });
      const macBytes = Buffer.from("verified-mac-tarball");
      const macSnip = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", sha256Of(macBytes), TREE_MAC);
      macSnip.size = macBytes.length;
      fs.writeFileSync(path.join(outDir, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(macSnip, null, 2));
      const r2Objects = new Map([[`https://engine.zan.bz/${macSnip.url}`, macBytes]]);

      const calls = [];
      const run = makeGitRunner(fx, (cmd, args) => {
        calls.push([cmd, ...args]);
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
        if (cmd === "gh" && args[0] === "variable") return "";
        const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
        if (auth !== null) return auth;
        if (cmd === "gcloud" && args[0] === "compute" && args[2] === "list") return "";
        if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
          if (args.includes("--cleanup")) throw new Error("cleanup transient");
          throw new Error("spot vm preempted");
        }
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      });

      let caught = null;
      try {
        await runCutHosts({ repo: fx.repo, version: "0.5.14", outDir }, {
          run, getFreeBytes: plentyDisk, fetchImpl: mockR2Fetch(r2Objects), env: validEnv, nowSec: () => 1700000000,
        });
      } catch (err) {
        caught = err;
      }
      assert.ok(caught);
      assert.equal(calls.some((c) => c.some((a) => String(a).includes("build-mac-host.mjs"))), false);
      assert.equal(calls.some((c) => c.some((a) => String(a).includes("upload-engine-r2.mjs"))), false);
      assert.equal(caught.cleanupError, "cleanup transient");
      assert.equal(caught.cleanupAudit.clean, true);
    } finally {
      fx.cleanup();
    }
  });

  it("serializes same-version/cross-version cut-hosts and prepare via ZAN_RELEASE_CUT_LOCK while allowing sequential retry", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const store = new Map();
      const buildCalls = [];
      const makeAtomicVarRunner = (tag, { onBuild } = {}) => makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) {
          const name = (args.find((a) => a.startsWith("name=")) || "").slice("name=".length);
          const val = (args.find((a) => a.startsWith("value=")) || "").slice("value=".length);
          if (store.has(name)) {
            const err = new Error(`HTTP 409: ${name} Already exists`);
            err.stderr = "Already exists";
            throw err;
          }
          store.set(name, val);
          return "";
        }
        if (cmd === "gh" && args[0] === "variable" && args[1] === "get") {
          return store.has(args[2]) ? `${store.get(args[2])}\n` : "";
        }
        if (cmd === "gh" && args[0] === "variable" && args[1] === "delete") {
          store.delete(args[2]);
          return "";
        }
        if (cmd === "gh" && args[0] === "api" && args[1].includes("contents/engine-manifest.json")) {
          return encodeContentsManifest({ appVersion: "0.5.14" });
        }
        if (cmd === "gh" && args[0] === "api" && args[1].includes("/workflows/release.yml/runs?status=")) {
          return JSON.stringify({ workflow_runs: [] });
        }
        const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
        if (auth !== null) return auth;
        if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
          buildCalls.push(tag);
          if (onBuild) onBuild();
          throw new Error(`winner-${tag}-entered-build`);
        }
        if (cmd === process.execPath && args[0].endsWith("check-changelog-drift.mjs")) {
          return execFileSync(cmd, args, { encoding: "utf8" });
        }
        return "";
      });

      // 1. True concurrent same-version cut-hosts (0.5.14 vs 0.5.14): only 1 enters build, other gets 409 on ZAN_RELEASE_CUT_LOCK
      const [s1, s2] = await Promise.allSettled([
        runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out-s1") }, {
          run: makeAtomicVarRunner("0.5.14-a"), getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv,
        }),
        runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out-s2") }, {
          run: makeAtomicVarRunner("0.5.14-b"), getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv,
        }),
      ]);
      assert.equal(buildCalls.length, 1);
      assert.match(s1.reason.message, /winner-0\.5\.14-a-entered-build/);
      assert.match(s2.reason.message, /ZAN_RELEASE_CUT_LOCK is already held/);
      assert.equal(store.has("ZAN_RELEASE_CUT_LOCK"), false);
      store.clear();
      buildCalls.length = 0;

      // 1b. True concurrent cross-version cut-hosts (0.5.14 vs 0.5.15): only 1 winner
      const [c1, c2] = await Promise.allSettled([
        runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out-c1") }, {
          run: makeAtomicVarRunner("0.5.14-x"), getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv,
        }),
        runCutHosts({ repo: fx.repo, version: "0.5.15", outDir: path.join(fx.tmp, "out-c2") }, {
          run: makeAtomicVarRunner("0.5.15-x"), getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv,
        }),
      ]);
      assert.equal(buildCalls.length, 1);
      assert.match(c1.reason.message, /winner-0\.5\.14-x-entered-build/);
      assert.match(c2.reason.message, /ZAN_RELEASE_CUT_LOCK is already held/);
      store.clear();
      buildCalls.length = 0;

      // 1c. Concurrent same-version cut-hosts with skipFreeze: true on 2nd caller still blocked by ZAN_RELEASE_CUT_LOCK
      const [sf1, sf2] = await Promise.allSettled([
        runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out-sf1") }, {
          run: makeAtomicVarRunner("0.5.14-sf-a"), getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv,
        }),
        runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out-sf2"), skipFreeze: true }, {
          run: makeAtomicVarRunner("0.5.14-sf-b"), getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv,
        }),
      ]);
      assert.equal(buildCalls.length, 1);
      assert.match(sf1.reason.message, /winner-0\.5\.14-sf-a-entered-build/);
      assert.match(sf2.reason.message, /ZAN_RELEASE_CUT_LOCK is already held/);
      store.clear();
      buildCalls.length = 0;

      // 2. Concurrent prepare --dispatch-dry-run while ZAN_RELEASE_CUT_LOCK is held -> 409 and freeze preserved
      store.set("ZAN_RELEASE_CUT_LOCK", "cut-hosts:0.5.14:999");
      store.set("ZAN_ENGINE_FREEZE", "Cutting Zan 0.5.14 hosts");
      const fxClean = createFixtureRepo({ driftMode: "none" });
      try {
        await assert.rejects(
          () => runPrepare({ repo: fxClean.repo, version: "0.5.14", dispatchDryRun: true }, {
            run: makeAtomicVarRunner("prep-blocked"),
          }),
          /ZAN_RELEASE_CUT_LOCK is already held/,
        );
        assert.equal(store.get("ZAN_ENGINE_FREEZE"), "Cutting Zan 0.5.14 hosts");
      } finally {
        fxClean.cleanup();
      }
      store.clear();

      // 3. First cut-hosts fails in build -> ZAN_RELEASE_CUT_LOCK released, ZAN_ENGINE_FREEZE kept -> sequential retry succeeds into build
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out-r1") }, {
          run: makeAtomicVarRunner("0.5.14-try1"), getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv,
        }),
        /winner-0\.5\.14-try1-entered-build/,
      );
      assert.equal(store.has("ZAN_RELEASE_CUT_LOCK"), false);
      assert.equal(store.get("ZAN_ENGINE_FREEZE"), "Cutting Zan 0.5.14 hosts");

      // 3b. Different version rejected even after lock released (freeze still held by 0.5.14)
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.15", outDir: path.join(fx.tmp, "out-other") }, {
          run: makeAtomicVarRunner("0.5.15-blocked"), getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv,
        }),
        /ZAN_ENGINE_FREEZE is already held by "Cutting Zan 0\.5\.14 hosts"/,
      );
      assert.equal(store.has("ZAN_RELEASE_CUT_LOCK"), false);

      // 3c. Same-version sequential retry acquires ZAN_RELEASE_CUT_LOCK, reuses ZAN_ENGINE_FREEZE, and enters build
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out-r2") }, {
          run: makeAtomicVarRunner("0.5.14-retry2"), getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv,
        }),
        /winner-0\.5\.14-retry2-entered-build/,
      );
      assert.deepEqual(buildCalls, ["0.5.14-try1", "0.5.14-retry2"]);
      assert.equal(store.has("ZAN_RELEASE_CUT_LOCK"), false);
      assert.equal(store.get("ZAN_ENGINE_FREEZE"), "Cutting Zan 0.5.14 hosts");
    } finally {
      fx.cleanup();
    }
  });

  it("recovers staged receipts across pure-UI commits, backfills missing delta without GCP, and rejects SHA-256 mismatch", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const engineCommitSha = fx.headSha;
      writeFile(fx.repo, "README.md", "# ui polish\n");
      git(fx.repo, ["add", "README.md"]);
      git(fx.repo, ["commit", "-q", "-m", "docs: polish"]);
      fx.headSha = git(fx.repo, ["rev-parse", "HEAD"]);
      git(fx.repo, ["update-ref", "refs/remotes/origin/main", fx.headSha]);

      const outDir = path.join(fx.tmp, "out");
      const macStage = path.join(outDir, ".staging", "mac-0.5.14-100");
      const winStage = path.join(outDir, ".staging", "win-rel-0.5.14-100");
      fs.mkdirSync(macStage, { recursive: true });
      fs.mkdirSync(winStage, { recursive: true });

      const macBytes = Buffer.from("mac-host-tarball-bytes");
      const winBytes = Buffer.from("win-host-zip-bytes");
      const deltaBytes = Buffer.from("win-delta-bytes");
      const macSnip = makeSnippet(fx.repo, engineCommitSha, "darwin-arm64", "0.5.14", sha256Of(macBytes), TREE_MAC);
      macSnip.size = macBytes.length;
      const winSnip = makeSnippet(fx.repo, engineCommitSha, "win32-x64", "0.5.14", sha256Of(winBytes), TREE_WIN);
      winSnip.size = winBytes.length;
      const deltaRel = `0.5.14-m${CHROMIUM_VERSION}/deltas/win32-x64-from-0.5.13.zdelta`;
      winSnip.deltas = [{ url: deltaRel, sha256: sha256Of(deltaBytes), size: deltaBytes.length }];

      fs.writeFileSync(path.join(macStage, "darwin-arm64.manifest.json"), JSON.stringify(macSnip));
      fs.writeFileSync(path.join(winStage, "win32-x64.manifest.json"), JSON.stringify(winSnip));
      fs.writeFileSync(path.join(winStage, path.basename(deltaRel)), deltaBytes);

      const r2Objects = new Map([
        [`https://engine.zan.bz/${macSnip.url}`, macBytes],
        [`https://engine.zan.bz/${winSnip.url}`, winBytes],
      ]);
      const calls = [];
      const run = makeGitRunner(fx, (cmd, args) => {
        calls.push([cmd, ...args]);
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
        if (cmd === "gh" && args[0] === "variable") return "";
        const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
        if (auth !== null) return auth;
        if (cmd === "gcloud" && args[0] === "compute" && args[2] === "list") return "";
        if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
          r2Objects.set(`https://engine.zan.bz/${deltaRel}`, deltaBytes);
          return "[]";
        }
        throw new Error(`Should not rebuild: ${cmd} ${args.join(" ")}`);
      });

      // 1. Transient 503 on staged HEAD must fail closed instead of rebuilding
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir }, {
          run, getFreeBytes: plentyDisk, env: validEnv,
          fetchImpl: async () => ({ status: 503, body: { cancel: async () => {} } }),
        }),
        /Staging verification incomplete.*HTTP 503/,
      );

      // 2. Mismatched SHA-256 on same R2 key (same byte length) must fail closed and NOT promote
      const badR2 = new Map(r2Objects);
      badR2.set(`https://engine.zan.bz/${macSnip.url}`, Buffer.from("MAC-HOST-TARBALL-BYTES"));
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir }, {
          run, getFreeBytes: plentyDisk, env: validEnv, fetchImpl: mockR2Fetch(badR2),
        }),
        /SHA-256 mismatch/,
      );
      assert.equal(fs.existsSync(path.join(outDir, "0.5.14-darwin-arm64.manifest.json")), false);

      // 2b. Corrupted local staged delta must fail closed BEFORE uploading to R2 (0 upload + 0 GCP calls)
      const deltaLocalPath = path.join(winStage, path.basename(deltaRel));
      fs.writeFileSync(deltaLocalPath, Buffer.from("WIN-DELTA-BYTES"));
      calls.length = 0;
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir }, {
          run, getFreeBytes: plentyDisk, env: validEnv, fetchImpl: mockR2Fetch(r2Objects),
        }),
        /Staged file SHA-256 mismatch.*refusing R2 upload/,
      );
      assert.equal(calls.some((c) => c.some((a) => String(a).includes("upload-engine-r2.mjs"))), false);
      assert.equal(calls.some((c) => c.some((a) => String(a).includes("gcp-win-release.mjs"))), false);
      assert.equal(fs.existsSync(path.join(outDir, "0.5.14-win32-x64.manifest.json")), false);
      fs.writeFileSync(deltaLocalPath, deltaBytes);
      calls.length = 0;

      // 3. Win main archive 200+SHA match, delta 404 -> backfill delta via upload-engine-r2.mjs, 0 GCP calls!
      const res = await runCutHosts({ repo: fx.repo, version: "0.5.14", outDir }, {
        run, getFreeBytes: plentyDisk, env: validEnv, fetchImpl: mockR2Fetch(r2Objects),
      });
      assert.equal(res.artifacts["darwin-arm64"].reused, true);
      assert.equal(res.artifacts["win32-x64"].recoveredFromStaging, true);
      assert.deepEqual(res.artifacts["win32-x64"].backfilled, [deltaRel]);
      assert.equal(calls.some((c) => c.some((a) => String(a).includes("gcp-win-release.mjs"))), false);
      assert.equal(calls.filter((c) => c.some((a) => String(a).includes("upload-engine-r2.mjs"))).length, 1);
      assert.ok(fs.existsSync(path.join(outDir, "0.5.14-darwin-arm64.manifest.json")));
      assert.ok(fs.existsSync(path.join(outDir, "0.5.14-win32-x64.manifest.json")));
    } finally {
      fx.cleanup();
    }
  });

  it("stages outputs, verifies HEAD 200, audits 0 GCP resources, and promotes both manifests on happy path", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const outDir = path.join(fx.tmp, "out");
      const baselineDir = path.join(fx.tmp, "baselines");
      fs.mkdirSync(baselineDir, { recursive: true });
      fs.writeFileSync(path.join(baselineDir, `zan-engine-0.5.13-m${CHROMIUM_VERSION}-darwin-arm64.tar.gz`), "cur");
      fs.writeFileSync(path.join(baselineDir, `zan-engine-0.5.13-m${CHROMIUM_VERSION}-win32-x64.zip`), "cur");

      const uploadedHappy = new Map();
      const postUploadHeadUrls = [];
      const run = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
        if (cmd === "gh" && args[0] === "variable") return "";
        const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
        if (auth !== null) return auth;
        if (cmd === "gcloud" && args[0] === "compute" && args[2] === "list") return "";
        if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
          const manifestOut = args[args.indexOf("--manifest-out") + 1];
          assert.ok(manifestOut.includes(".staging"));
          fs.writeFileSync(manifestOut, JSON.stringify(makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC)));
          return "";
        }
        if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
          for (let i = 0; i < args.length; i++) {
            if (args[i] === "--file" && args[i + 1]) {
              const r2Key = args[i + 1].slice(args[i + 1].lastIndexOf(":") + 1);
              uploadedHappy.set(`https://engine.zan.bz/${r2Key}`, 123456);
            }
          }
          return "[]";
        }
        if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
          const stageDir = args[args.indexOf("--out-dir") + 1];
          assert.ok(stageDir.includes(".staging"));
          const snip = makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN);
          uploadedHappy.set(`https://engine.zan.bz/${snip.url}`, snip.size);
          fs.writeFileSync(path.join(stageDir, "win32-x64.manifest.json"), JSON.stringify(snip));
          return "";
        }
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      });

      const res = await runCutHosts({ repo: fx.repo, version: "0.5.14", outDir, baselineDir }, {
        run, getFreeBytes: plentyDisk, env: validEnv, nowSec: () => 1700000123,
        fetchImpl: async (url) => {
          if (!uploadedHappy.has(url)) return { status: 404, body: { cancel: async () => {} } };
          postUploadHeadUrls.push(url);
          return {
            status: 200,
            headers: { get: (k) => (k.toLowerCase() === "content-length" ? String(uploadedHappy.get(url)) : null) },
            body: { cancel: async () => {} },
          };
        },
      });
      assert.equal(res.freezeSet, true);
      assert.equal(postUploadHeadUrls.length, 2);
      assert.ok(fs.existsSync(path.join(outDir, "0.5.14-darwin-arm64.manifest.json")));
      assert.ok(fs.existsSync(path.join(outDir, "0.5.14-win32-x64.manifest.json")));
      assert.equal(discoverBaselines(baselineDir)["darwin-arm64"][0].engineVersion, `0.5.13-m${CHROMIUM_VERSION}`);
    } finally {
      fx.cleanup();
    }
  });

  it("falls back to wrangler for Mac upload and staged recovery backfill, enforces 300 MiB guard, and fails closed without token or wrangler", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const outDir = path.join(fx.tmp, "out");
      const basePath = process.env.PATH || "/usr/bin:/bin";
      const wranglerEnv = { PATH: `/fake/bin:${basePath}`, PIONC: testPioncBin };
      const fakeExists = (p) => p === "/fake/bin/wrangler";

      // 1) Neither CF token nor wrangler -> fail closed before building.
      const runNoCreds = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
        if (auth !== null) return auth;
        throw new Error(`Should not run build/freeze: ${cmd} ${args.join(" ")}`);
      });
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir }, {
          run: runNoCreds, getFreeBytes: plentyDisk, env: { PATH: basePath }, existsSync: () => false,
        }),
        /Missing R2 upload credentials.*wrangler/,
      );

      // 2) wrangler with >= 300 MiB artifact -> fail closed before invoking wrangler.
      let wranglerCalledOversize = false;
      const runOversize = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
        if (cmd === "gh" && args[0] === "variable") return "";
        const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
        if (auth !== null) return auth;
        if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
          const manifestOut = args[args.indexOf("--manifest-out") + 1];
          const snip = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC);
          fs.writeFileSync(path.join(path.dirname(manifestOut), path.basename(snip.url)), "mac-bytes");
          fs.writeFileSync(manifestOut, JSON.stringify(snip));
          return "";
        }
        if (cmd === "/fake/bin/wrangler") {
          wranglerCalledOversize = true;
          return "";
        }
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      });
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir }, {
          run: runOversize,
          getFreeBytes: plentyDisk,
          fetchImpl: head404,
          env: wranglerEnv,
          existsSync: fakeExists,
          statSync: () => ({ isFile: () => true, size: 300 * 1024 * 1024 }),
          nowSec: () => 1700000200,
        }),
        /300 MiB.*CLOUDFLARE_ACCOUNT_ID/,
      );
      assert.equal(wranglerCalledOversize, false);

      // 3) Happy path with wrangler fallback: HEAD 404 before put -> wrangler put -> HEAD 200 + content-length after put.
      const outDir2 = path.join(fx.tmp, "out-wrangler");
      const wranglerCalls = [];
      const wranglerCwds = [];
      const r2State = new Map();
      const macDeltaRel = `0.5.14-m${CHROMIUM_VERSION}/deltas/darwin-arm64-from-0.5.13.zdelta`;
      const runWranglerOk = makeGitRunner(fx, (cmd, args, opts) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
        if (cmd === "gh" && args[0] === "variable") return "";
        const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
        if (auth !== null) return auth;
        if (cmd === "gcloud" && args[0] === "compute" && args[2] === "list") return "";
        if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
          const manifestOut = args[args.indexOf("--manifest-out") + 1];
          const stageDir = path.dirname(manifestOut);
          const snip = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC);
          const tarBuf = Buffer.from("mac-tarball-data");
          const deltaBuf = Buffer.from("mac-delta-data");
          snip.size = tarBuf.length;
          snip.deltas = [{ url: macDeltaRel, sha256: sha256Of(deltaBuf), size: deltaBuf.length }];
          fs.writeFileSync(path.join(stageDir, path.basename(snip.url)), tarBuf);
          fs.writeFileSync(path.join(stageDir, path.basename(macDeltaRel)), deltaBuf);
          fs.writeFileSync(manifestOut, JSON.stringify(snip));
          return "";
        }
        if (cmd === "/fake/bin/wrangler") {
          wranglerCalls.push([cmd, ...args]);
          wranglerCwds.push({ cwd: opts?.cwd, existed: Boolean(opts?.cwd && fs.existsSync(opts.cwd)) });
          const key = args[3].slice("zan-engine/".length);
          const localFile = args[args.indexOf("--file") + 1];
          r2State.set(`https://engine.zan.bz/${key}`, fs.statSync(localFile).size);
          return "";
        }
        if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
          const stageDir = args[args.indexOf("--out-dir") + 1];
          const winSnip = makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN);
          r2State.set(`https://engine.zan.bz/${winSnip.url}`, winSnip.size);
          fs.writeFileSync(path.join(stageDir, "win32-x64.manifest.json"), JSON.stringify(winSnip));
          return "";
        }
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      });

      const statefulFetch = async (url) => {
        if (!r2State.has(url)) return { status: 404, body: { cancel: async () => {} } };
        return {
          status: 200,
          headers: { get: (k) => (k.toLowerCase() === "content-length" ? String(r2State.get(url)) : null) },
          body: { cancel: async () => {} },
        };
      };

      const res = await runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: outDir2 }, {
        run: runWranglerOk,
        getFreeBytes: plentyDisk,
        env: wranglerEnv,
        existsSync: fakeExists,
        nowSec: () => 1700000201,
        fetchImpl: statefulFetch,
      });
      assert.equal(res.r2UploadMethod, "wrangler");
      assert.equal(wranglerCalls.length, 2);
      assert.equal(wranglerCwds.length, 2);
      for (const rec of wranglerCwds) {
        assert.ok(rec.cwd, "wrangler upload must pass a clean cwd");
        assert.notEqual(path.resolve(rec.cwd), path.resolve(fx.repo), "wrangler cwd must not be the git repo");
        assert.equal(rec.existed, true, "wrangler temp cwd must exist during execution");
        assert.equal(fs.existsSync(rec.cwd), false, "wrangler temp cwd must be removed after upload");
      }
      assert.ok(wranglerCalls[0].includes("--remote"));
      assert.equal(wranglerCalls[0][wranglerCalls[0].indexOf("--content-type") + 1], "application/gzip");
      assert.equal(wranglerCalls[0][wranglerCalls[0].indexOf("--cache-control") + 1], "public, max-age=31536000, immutable");
      assert.ok(wranglerCalls[1].includes("--remote"));
      assert.equal(wranglerCalls[1][wranglerCalls[1].indexOf("--content-type") + 1], "application/octet-stream");
      assert.equal(wranglerCalls[1][wranglerCalls[1].indexOf("--cache-control") + 1], "public, max-age=31536000, immutable");

      // 4) Existing immutable R2 object appearing between pre-build check and wrangler put (TOCTOU) -> fail closed with 0 wrangler calls.
      const outDir3 = path.join(fx.tmp, "out-wrangler-exists");
      let wranglerCalledOnExisting = false;
      let macBuiltForToctou = false;
      const runWranglerExisting = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
        if (cmd === "gh" && args[0] === "variable") return "";
        const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
        if (auth !== null) return auth;
        if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
          macBuiltForToctou = true;
          const manifestOut = args[args.indexOf("--manifest-out") + 1];
          const snip = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC);
          fs.writeFileSync(path.join(path.dirname(manifestOut), path.basename(snip.url)), "mac-bytes");
          fs.writeFileSync(manifestOut, JSON.stringify(snip));
          return "";
        }
        if (cmd === "/fake/bin/wrangler") {
          wranglerCalledOnExisting = true;
          return "";
        }
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      });
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: outDir3 }, {
          run: runWranglerExisting,
          getFreeBytes: plentyDisk,
          env: wranglerEnv,
          existsSync: fakeExists,
          nowSec: () => 1700000202,
          fetchImpl: async () => (macBuiltForToctou ? head200() : { status: 404, body: { cancel: async () => {} } }),
        }),
        /Refusing to overwrite existing immutable R2 object/,
      );
      assert.equal(wranglerCalledOnExisting, false);
    } finally {
      fx.cleanup();
    }
  });

  it("enforces --external-github-coordination preconditions and completes cut-hosts with zero gh calls when satisfied", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const outDir = path.join(fx.tmp, "out-ext");
      const failOnGh = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh") throw new Error(`gh must not be called: gh ${args.join(" ")}`);
        return "";
      });

      // Missing --skip-freeze -> fail closed.
      await assert.rejects(
        () => runCutHosts(
          { repo: fx.repo, version: "0.5.14", outDir, externalGithubCoordination: true, allowOpenEnginePrs: "triaged on control host" },
          { run: failOnGh, getFreeBytes: plentyDisk, env: validEnv },
        ),
        /--external-github-coordination.*--skip-freeze.*--allow-open-engine-prs/,
      );

      // Missing --allow-open-engine-prs (and whitespace-only) -> fail closed.
      for (const badReason of ["", "   "]) {
        await assert.rejects(
          () => runCutHosts(
            { repo: fx.repo, version: "0.5.14", outDir, externalGithubCoordination: true, skipFreeze: true, allowOpenEnginePrs: badReason },
            { run: failOnGh, getFreeBytes: plentyDisk, env: validEnv },
          ),
          /--external-github-coordination.*--skip-freeze.*--allow-open-engine-prs/,
        );
      }

      // Both --skip-freeze and --allow-open-engine-prs present -> zero gh calls, completes full cut-hosts.
      const wranglerEnv = { PATH: `/fake/bin:${process.env.PATH || "/usr/bin:/bin"}`, PIONC: testPioncBin };
      const fakeExists = (p) => p === "/fake/bin/wrangler";
      const r2StateExt = new Map();
      let ghCalls = 0;
      const runZeroGh = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh") {
          ghCalls++;
          throw new Error(`gh must not be called: gh ${args.join(" ")}`);
        }
        const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
        if (auth !== null) return auth;
        if (cmd === "gcloud" && args[0] === "compute" && args[2] === "list") return "";
        if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
          const manifestOut = args[args.indexOf("--manifest-out") + 1];
          const snip = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC);
          const buf = Buffer.from("mac-tarball");
          snip.size = buf.length;
          fs.writeFileSync(path.join(path.dirname(manifestOut), path.basename(snip.url)), buf);
          fs.writeFileSync(manifestOut, JSON.stringify(snip));
          return "";
        }
        if (cmd === "/fake/bin/wrangler") {
          const key = args[3].slice("zan-engine/".length);
          const localFile = args[args.indexOf("--file") + 1];
          r2StateExt.set(`https://engine.zan.bz/${key}`, fs.statSync(localFile).size);
          return "";
        }
        if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
          const stageDir = args[args.indexOf("--out-dir") + 1];
          const winSnip = makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN);
          r2StateExt.set(`https://engine.zan.bz/${winSnip.url}`, winSnip.size);
          fs.writeFileSync(path.join(stageDir, "win32-x64.manifest.json"), JSON.stringify(winSnip));
          return "";
        }
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      });

      const res = await runCutHosts(
        {
          repo: fx.repo,
          version: "0.5.14",
          outDir,
          externalGithubCoordination: true,
          skipFreeze: true,
          allowOpenEnginePrs: "triaged & frozen on control host",
        },
        {
          run: runZeroGh,
          getFreeBytes: plentyDisk,
          env: wranglerEnv,
          existsSync: fakeExists,
          nowSec: () => 1700000300,
          fetchImpl: async (url) => {
            if (!r2StateExt.has(url)) return { status: 404, body: { cancel: async () => {} } };
            return {
              status: 200,
              headers: { get: (k) => (k.toLowerCase() === "content-length" ? String(r2StateExt.get(url)) : null) },
              body: { cancel: async () => {} },
            };
          },
        },
      );
      assert.equal(ghCalls, 0);
      assert.equal(res.externalGithubCoordination, true);
      assert.equal(res.freezeSet, false);
      assert.equal(res.lockReleaseError, null);
      assert.equal(res.r2UploadMethod, "wrangler");
      assert.ok(fs.existsSync(path.join(outDir, "0.5.14-darwin-arm64.manifest.json")));
      assert.ok(fs.existsSync(path.join(outDir, "0.5.14-win32-x64.manifest.json")));
    } finally {
      fx.cleanup();
    }
  });

  it("rejects value flags swallowing subsequent --flags (e.g. --allow-open-engine-prs --dry-run)", () => {
    assert.throws(
      () => parseCliArgs([
        "cut-hosts", "--version", "0.5.15", "--external-github-coordination",
        "--skip-freeze", "--allow-open-engine-prs", "--dry-run",
      ]),
      /--allow-open-engine-prs requires a value/,
    );
    assert.throws(
      () => parseCliArgs(["cut-hosts", "--version", "--dry-run"]),
      /--version requires a value/,
    );
  });

  it("fails closed when post-upload HEAD 200 has missing, empty, or non-decimal Content-Length without writing manifest or running GCP", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const basePath = process.env.PATH || "/usr/bin:/bin";
      const wranglerEnv = { PATH: `/fake/bin:${basePath}`, HOME: "/tmp/test-home", SENTRY_AUTH_TOKEN: "dummy-sentry-token", PIONC: testPioncBin };
      const fakeExists = (p) => p === "/fake/bin/wrangler";

      for (const [label, badHeader] of [
        ["missing", null],
        ["empty", ""],
        ["scientific", "3e0"],
      ]) {
        const outDir = path.join(fx.tmp, `out-bad-cl-${label}`);
        let uploaded = false;
        let gcpCalled = false;
        const wranglerEnvs = [];
        const runBadCl = makeGitRunner(fx, (cmd, args, opts) => {
          if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
          if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
          if (cmd === "gh" && args[0] === "variable") return "";
          const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
          if (auth !== null) return auth;
          if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
            const manifestOut = args[args.indexOf("--manifest-out") + 1];
            const snip = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC);
            const buf = Buffer.from("abc"); // 3 bytes so "3e0" equals 3 if parsed loosely
            snip.size = buf.length;
            fs.writeFileSync(path.join(path.dirname(manifestOut), path.basename(snip.url)), buf);
            fs.writeFileSync(manifestOut, JSON.stringify(snip));
            return "";
          }
          if (cmd === "/fake/bin/wrangler") {
            wranglerEnvs.push(opts?.env || {});
            uploaded = true;
            return "";
          }
          if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
            gcpCalled = true;
            return "";
          }
          throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
        });

        await assert.rejects(
          () => runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir }, {
            run: runBadCl,
            getFreeBytes: plentyDisk,
            env: wranglerEnv,
            existsSync: fakeExists,
            nowSec: () => 1700000400,
            fetchImpl: async () => {
              if (!uploaded) return { status: 404, body: { cancel: async () => {} } };
              return {
                status: 200,
                headers: { get: (k) => (k.toLowerCase() === "content-length" ? badHeader : null) },
                body: { cancel: async () => {} },
              };
            },
          }),
          /R2 HEAD content-length mismatch/,
        );
        assert.equal(fs.existsSync(path.join(outDir, "0.5.14-darwin-arm64.manifest.json")), false, `${label}: formal manifest must not be written`);
        assert.equal(gcpCalled, false, `${label}: gcp-win-release.mjs must not be invoked`);
        assert.equal(wranglerEnvs.length, 1);
        assert.equal("SENTRY_AUTH_TOKEN" in wranglerEnvs[0], false, `${label}: SENTRY_AUTH_TOKEN must be stripped from wrangler env`);
        assert.equal(wranglerEnvs[0].HOME, "/tmp/test-home");
      }
    } finally {
      fx.cleanup();
    }
  });

  it("discoverBaselines follows symlinks to regular files and skips dangling or directory symlinks", () => {
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-baselines-symlink-"));
    try {
      const store = path.join(tmp, "store");
      const baselineDir = path.join(tmp, "baselines");
      const subDir = path.join(store, "subdir");
      fs.mkdirSync(store, { recursive: true });
      fs.mkdirSync(baselineDir, { recursive: true });
      fs.mkdirSync(subDir, { recursive: true });

      const macName = `zan-engine-0.5.14-m${CHROMIUM_VERSION}-darwin-arm64.tar.gz`;
      const winName = `zan-engine-0.5.14-m${CHROMIUM_VERSION}-win32-x64.zip`;
      const danglingName = `zan-engine-0.5.13-m${CHROMIUM_VERSION}-darwin-arm64.tar.gz`;
      const dirLinkName = `zan-engine-0.5.12-m${CHROMIUM_VERSION}-darwin-arm64.tar.gz`;

      const macTarget = path.join(store, macName);
      const winTarget = path.join(store, winName);
      fs.writeFileSync(macTarget, "mac-baseline-bytes");
      fs.writeFileSync(winTarget, "win-baseline-bytes");

      fs.symlinkSync(macTarget, path.join(baselineDir, macName));
      fs.symlinkSync(winTarget, path.join(baselineDir, winName));
      fs.symlinkSync(path.join(store, "missing-target.tar.gz"), path.join(baselineDir, danglingName));
      fs.symlinkSync(subDir, path.join(baselineDir, dirLinkName));

      const found = discoverBaselines(baselineDir);
      assert.deepEqual(
        found["darwin-arm64"].map((x) => x.engineVersion),
        [`0.5.14-m${CHROMIUM_VERSION}`],
      );
      assert.equal(found["darwin-arm64"][0].path, path.join(baselineDir, macName));
      assert.deepEqual(
        found["win32-x64"].map((x) => x.engineVersion),
        [`0.5.14-m${CHROMIUM_VERSION}`],
      );
      assert.equal(found["win32-x64"][0].path, path.join(baselineDir, winName));
    } finally {
      fs.rmSync(tmp, { recursive: true, force: true });
    }
  });

  it("rejects reused promoted or staged snippets with missing, zero, or non-integer size on main artifact or delta", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const cases = [
        { label: "promoted-missing-main-size", staged: false, mutate: (s) => { delete s.size; } },
        { label: "promoted-zero-main-size", staged: false, mutate: (s) => { s.size = 0; } },
        { label: "promoted-negative-delta-size", staged: false, mutate: (s) => { s.deltas = [{ url: `0.5.14-m${CHROMIUM_VERSION}/deltas/darwin-arm64-from-0.5.13.zdelta`, sha256: SHA_MAC_1, size: -1 }]; } },
        { label: "staged-missing-delta-size", staged: true, mutate: (s) => { s.deltas = [{ url: `0.5.14-m${CHROMIUM_VERSION}/deltas/darwin-arm64-from-0.5.13.zdelta`, sha256: SHA_MAC_1 }]; } },
        { label: "staged-float-main-size", staged: true, mutate: (s) => { s.size = 12.5; } },
      ];

      for (const tc of cases) {
        const outDir = path.join(fx.tmp, `out-bad-size-${tc.label}`);
        const snip = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC);
        tc.mutate(snip);
        if (tc.staged) {
          const stageDir = path.join(outDir, ".staging", "mac-0.5.14-100");
          fs.mkdirSync(stageDir, { recursive: true });
          fs.writeFileSync(path.join(stageDir, "darwin-arm64.manifest.json"), JSON.stringify(snip));
        } else {
          fs.mkdirSync(outDir, { recursive: true });
          fs.writeFileSync(path.join(outDir, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(snip));
        }

        let headCalls = 0;
        const run = makeGitRunner(fx, (cmd, args) => {
          if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
          if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
          if (cmd === "gh" && args[0] === "variable") return "";
          const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
          if (auth !== null) return auth;
          throw new Error(`Should not build or upload on invalid snippet size (${tc.label}): ${cmd} ${args.join(" ")}`);
        });

        await assert.rejects(
          () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir }, {
            run,
            getFreeBytes: plentyDisk,
            env: validEnv,
            fetchImpl: async () => { headCalls++; return head200(); },
          }),
          /missing positive integer size/,
          tc.label,
        );
        assert.equal(headCalls, 0, `${tc.label}: must fail closed before HEAD verification`);
      }
    } finally {
      fx.cleanup();
    }
  });

  it("blocks cut-hosts before lock, freeze, or Mac/Win builds when target R2 tarball, zip, or delta returns HEAD 200 without matching local manifest", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const baselineDir = path.join(fx.tmp, "baselines");
      fs.mkdirSync(baselineDir, { recursive: true });
      const prevMacPath = path.join(baselineDir, `zan-engine-0.5.13-m${CHROMIUM_VERSION}-darwin-arm64.tar.gz`);
      const prevWinPath = path.join(baselineDir, `zan-engine-0.5.13-m${CHROMIUM_VERSION}-win32-x64.zip`);
      fs.writeFileSync(prevMacPath, "prev-mac");
      fs.writeFileSync(prevWinPath, "prev-win");

      const macKey = `0.5.14-m${CHROMIUM_VERSION}/zan-engine-0.5.14-m${CHROMIUM_VERSION}-darwin-arm64.tar.gz`;
      const macDeltaKey = `0.5.14-m${CHROMIUM_VERSION}/deltas/darwin-arm64-from-0.5.13-m${CHROMIUM_VERSION}.zdelta`;
      const winKey = `0.5.14-m${CHROMIUM_VERSION}/zan-engine-0.5.14-m${CHROMIUM_VERSION}-win32-x64.zip`;

      let forbiddenCalls = 0;
      const runNoBuilds = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
        if (auth !== null) return auth;
        forbiddenCalls++;
        throw new Error(`Must fail before lock/freeze/build: ${cmd} ${args.join(" ")}`);
      });

      // 1) Main tarball HEAD 200 (no local manifest) -> fail fast before lock/freeze/builds, suggest next version & --prev-mac/--prev-win.
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out-conflict-main"), baselineDir }, {
          run: runNoBuilds,
          getFreeBytes: plentyDisk,
          env: validEnv,
          fetchImpl: async (url) => (
            url === `https://engine.zan.bz/${macKey}`
              ? { status: 200, headers: { get: (k) => (k.toLowerCase() === "content-length" ? "9999" : null) }, body: { cancel: async () => {} } }
              : { status: 404, body: { cancel: async () => {} } }
          ),
        }),
        (err) => {
          assert.match(err.message, /Refusing cut-hosts for 0\.5\.14/);
          assert.ok(err.message.includes(macKey), `expected conflicting key in: ${err.message}`);
          assert.match(err.message, /--version 0\.5\.15/);
          assert.match(err.message, /--prev-mac/);
          assert.match(err.message, /--prev-win/);
          return true;
        },
      );
      assert.equal(forbiddenCalls, 0);

      // 2) Main tarball/zip HEAD 404, but target delta key HEAD 200 -> fail fast before lock/freeze/builds!
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out-conflict-delta"), baselineDir }, {
          run: runNoBuilds,
          getFreeBytes: plentyDisk,
          env: validEnv,
          fetchImpl: async (url) => (
            url === `https://engine.zan.bz/${macDeltaKey}`
              ? { status: 200, headers: { get: (k) => (k.toLowerCase() === "content-length" ? "512" : null) }, body: { cancel: async () => {} } }
              : { status: 404, body: { cancel: async () => {} } }
          ),
        }),
        (err) => {
          assert.match(err.message, /Refusing cut-hosts for 0\.5\.14/);
          assert.ok(err.message.includes(macDeltaKey), `expected conflicting delta key in: ${err.message}`);
          return true;
        },
      );
      assert.equal(forbiddenCalls, 0);

      // 3) Stale local manifest from an older engine commit (non-zero drift) + R2 HEAD 200 -> NOT resumable, fails before builds.
      const prevCommit = git(fx.repo, ["rev-parse", "HEAD~1"]);
      const outDirStale = path.join(fx.tmp, "out-stale-manifest");
      fs.mkdirSync(outDirStale, { recursive: true });
      const staleWinSnip = makeSnippet(fx.repo, prevCommit, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN);
      fs.writeFileSync(path.join(outDirStale, "0.5.14-win32-x64.manifest.json"), JSON.stringify(staleWinSnip));
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: outDirStale }, {
          run: runNoBuilds,
          getFreeBytes: plentyDisk,
          env: validEnv,
          fetchImpl: async (url) => (
            url === `https://engine.zan.bz/${winKey}`
              ? { status: 200, headers: { get: (k) => (k.toLowerCase() === "content-length" ? String(staleWinSnip.size) : null) }, body: { cancel: async () => {} } }
              : { status: 404, body: { cancel: async () => {} } }
          ),
        }),
        (err) => {
          assert.match(err.message, /Refusing cut-hosts for 0\.5\.14/);
          assert.ok(err.message.includes(winKey));
          return true;
        },
      );
      assert.equal(forbiddenCalls, 0);

      // 4) Local manifest matches current HEAD, but remote HEAD 200 has different content-length -> fails before builds.
      const outDirSizeDiff = path.join(fx.tmp, "out-size-diff");
      fs.mkdirSync(outDirSizeDiff, { recursive: true });
      const curMacSnip = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC);
      fs.writeFileSync(path.join(outDirSizeDiff, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(curMacSnip));
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: outDirSizeDiff }, {
          run: runNoBuilds,
          getFreeBytes: plentyDisk,
          env: validEnv,
          fetchImpl: async (url) => (
            url === `https://engine.zan.bz/${macKey}`
              ? { status: 200, headers: { get: (k) => (k.toLowerCase() === "content-length" ? String(curMacSnip.size + 1) : null) }, body: { cancel: async () => {} } }
              : { status: 404, body: { cancel: async () => {} } }
          ),
        }),
        /Refusing cut-hosts for 0\.5\.14/,
      );
      assert.equal(forbiddenCalls, 0);
    } finally {
      fx.cleanup();
    }
  });

  it("allows legitimate promoted/staged resume without rebuilding or duplicate GETs, and reports remote key conflicts accurately in --dry-run", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const baselineDir = path.join(fx.tmp, "baselines");
      fs.mkdirSync(baselineDir, { recursive: true });
      fs.writeFileSync(path.join(baselineDir, `zan-engine-0.5.13-m${CHROMIUM_VERSION}-darwin-arm64.tar.gz`), "prev-mac");
      fs.writeFileSync(path.join(baselineDir, `zan-engine-0.5.13-m${CHROMIUM_VERSION}-win32-x64.zip`), "prev-win");

      const macKey = `0.5.14-m${CHROMIUM_VERSION}/zan-engine-0.5.14-m${CHROMIUM_VERSION}-darwin-arm64.tar.gz`;
      const macDeltaKey = `0.5.14-m${CHROMIUM_VERSION}/deltas/darwin-arm64-from-0.5.13-m${CHROMIUM_VERSION}.zdelta`;
      const winKey = `0.5.14-m${CHROMIUM_VERSION}/zan-engine-0.5.14-m${CHROMIUM_VERSION}-win32-x64.zip`;
      const winDeltaKey = `0.5.14-m${CHROMIUM_VERSION}/deltas/win32-x64-from-0.5.13-m${CHROMIUM_VERSION}.zdelta`;

      const runDry = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
        if (auth !== null) return auth;
        throw new Error(`Dry-run must not mutate or build: ${cmd} ${args.join(" ")}`);
      });

      // 1) --dry-run with all HEAD 404 -> no conflict, 0 GET calls.
      const methodsClean = [];
      const dryClean = await runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out-dry-clean"), baselineDir, dryRun: true }, {
        run: runDry,
        getFreeBytes: plentyDisk,
        env: validEnv,
        fetchImpl: async (url, init = {}) => {
          methodsClean.push(init.method || "GET");
          return { status: 404, body: { cancel: async () => {} } };
        },
      });
      assert.equal(dryClean.dryRun, true);
      assert.equal(dryClean.sha256Verified, false);
      assert.equal(dryClean.wouldConflict, false);
      assert.deepEqual(dryClean.existingRemoteKeys, []);
      assert.deepEqual(dryClean.conflictingRemoteKeys, []);
      assert.equal(dryClean.recommendedNextVersion, null);
      assert.deepEqual(dryClean.plannedRemoteKeys, [macKey, macDeltaKey, winKey, winDeltaKey]);
      assert.ok(methodsClean.every((m) => m === "HEAD"), "dry-run must use HEAD only");

      // 2) --dry-run with existing remote tarball & delta and no local manifest -> wouldConflict: true, 0 GET calls.
      const methodsConflict = [];
      const dryConflict = await runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out-dry-conflict"), baselineDir, dryRun: true }, {
        run: runDry,
        getFreeBytes: plentyDisk,
        env: validEnv,
        fetchImpl: async (url, init = {}) => {
          methodsConflict.push(init.method || "GET");
          if (url === `https://engine.zan.bz/${macKey}` || url === `https://engine.zan.bz/${winDeltaKey}`) {
            return { status: 200, headers: { get: (k) => (k.toLowerCase() === "content-length" ? "1024" : null) }, body: { cancel: async () => {} } };
          }
          return { status: 404, body: { cancel: async () => {} } };
        },
      });
      assert.equal(dryConflict.wouldConflict, true);
      assert.deepEqual(dryConflict.existingRemoteKeys, [macKey, winDeltaKey]);
      assert.deepEqual(dryConflict.conflictingRemoteKeys, [macKey, winDeltaKey]);
      assert.equal(dryConflict.recommendedNextVersion, "0.5.15");
      assert.ok(methodsConflict.every((m) => m === "HEAD"), "dry-run must use HEAD only");

      // 3) --dry-run with existing remote Mac tarball matching local promoted manifest -> existingRemoteKeys lists it, wouldConflict: false!
      const outDirResume = path.join(fx.tmp, "out-resume");
      fs.mkdirSync(outDirResume, { recursive: true });
      const macBytes = Buffer.from("resumable-mac-tarball");
      const macSnip = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", sha256Of(macBytes), TREE_MAC);
      macSnip.size = macBytes.length;
      fs.writeFileSync(path.join(outDirResume, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(macSnip));

      const r2Objects = new Map([[`https://engine.zan.bz/${macSnip.url}`, macBytes]]);
      const getCounts = new Map();
      const countingFetch = async (url, init = {}) => {
        if ((init.method || "GET") === "GET") {
          getCounts.set(url, (getCounts.get(url) || 0) + 1);
        }
        return mockR2Fetch(r2Objects)(url, init);
      };

      const dryResume = await runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: outDirResume, dryRun: true }, {
        run: runDry,
        getFreeBytes: plentyDisk,
        env: validEnv,
        fetchImpl: countingFetch,
      });
      assert.deepEqual(dryResume.existingRemoteKeys, [macKey]);
      assert.deepEqual(dryResume.conflictingRemoteKeys, []);
      assert.equal(dryResume.wouldConflict, false);
      assert.equal(dryResume.recommendedNextVersion, null);
      assert.equal(getCounts.size, 0, "dry-run must not issue GET requests");

      // 4) Real cut-hosts with same promoted Mac manifest + Win 404 -> reuses Mac (0 Mac builds, at most 1 GET) and builds Win.
      let macBuildCalls = 0;
      let winBuildCalls = 0;
      const runResume = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
        if (cmd === "gh" && args[0] === "variable") return "";
        const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
        if (auth !== null) return auth;
        if (cmd === "gcloud" && args[0] === "compute" && args[2] === "list") return "";
        if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
          macBuildCalls++;
          throw new Error("Mac must be reused, not rebuilt");
        }
        if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
          winBuildCalls++;
          const stageDir = args[args.indexOf("--out-dir") + 1];
          const winBytes = Buffer.from("fresh-win-zip");
          const winSnip = makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", sha256Of(winBytes), TREE_WIN);
          winSnip.size = winBytes.length;
          r2Objects.set(`https://engine.zan.bz/${winSnip.url}`, winBytes);
          fs.writeFileSync(path.join(stageDir, "win32-x64.manifest.json"), JSON.stringify(winSnip));
          return "";
        }
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      });

      const resResume = await runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: outDirResume }, {
        run: runResume,
        getFreeBytes: plentyDisk,
        env: validEnv,
        fetchImpl: countingFetch,
        nowSec: () => 1700000600,
      });
      assert.equal(macBuildCalls, 0);
      assert.equal(winBuildCalls, 1);
      assert.equal(resResume.artifacts["darwin-arm64"].reused, true);
      assert.equal(resResume.artifacts["win32-x64"].reused, false);
      assert.equal(getCounts.get(`https://engine.zan.bz/${macSnip.url}`), 1, "verified SHA-256 cache must avoid duplicate GET downloads");
    } finally {
      fx.cleanup();
    }
  });

  it("defers Mac R2 upload until Win succeeds under --platform all, allows same-version retry after Win failure, and preserves Win if Mac upload fails", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const outDir = path.join(fx.tmp, "out-atomic");
      const order = [];
      const uploaded = new Map();
      let winShouldFail = true;

      const makeRunner = ({ failMacUpload = false, uploadedMap = uploaded } = {}) =>
        makeGitRunner(fx, (cmd, args) => {
          if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
          if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
          if (cmd === "gh" && args[0] === "variable") return "";
          const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
          if (auth !== null) return auth;
          if (cmd === "gcloud" && args[0] === "compute" && args[2] === "list") return "";
          if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
            order.push("mac-build");
            const manifestOut = args[args.indexOf("--manifest-out") + 1];
            fs.writeFileSync(manifestOut, JSON.stringify(makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC)));
            return "";
          }
          if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
            order.push("mac-upload");
            if (failMacUpload) throw new Error("r2 upload 500");
            for (let i = 0; i < args.length; i++) {
              if (args[i] === "--file" && args[i + 1]) {
                const r2Key = args[i + 1].slice(args[i + 1].lastIndexOf(":") + 1);
                uploadedMap.set(`https://engine.zan.bz/${r2Key}`, 123456);
              }
            }
            return "[]";
          }
          if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
            if (args.includes("--cleanup")) return "";
            order.push("win-build");
            if (winShouldFail) throw new Error("win build failed");
            const stageDir = args[args.indexOf("--out-dir") + 1];
            const snip = makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN);
            uploadedMap.set(`https://engine.zan.bz/${snip.url}`, snip.size);
            fs.writeFileSync(path.join(stageDir, "win32-x64.manifest.json"), JSON.stringify(snip));
            return "";
          }
          throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
        });

      // 1) First attempt: Win fails -> Mac built & staged locally, 0 R2 writes.
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir }, {
          run: makeRunner(), getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(uploaded), env: validEnv, nowSec: () => 1700000700,
        }),
        /darwin-arm64: built and staged locally.*R2 upload skipped/,
      );
      assert.equal(uploaded.size, 0);
      assert.equal(order.includes("mac-upload"), false);

      // 2) Retry SAME version 0.5.14: no R2 conflict; Mac upload happens strictly AFTER Win build succeeds.
      order.length = 0;
      winShouldFail = false;
      const res = await runCutHosts({ repo: fx.repo, version: "0.5.14", outDir }, {
        run: makeRunner(), getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(uploaded), env: validEnv, nowSec: () => 1700000701,
      });
      assert.ok(order.indexOf("mac-upload") > order.indexOf("win-build"), `expected mac-upload after win-build, got ${order.join(" -> ")}`);
      assert.ok(fs.existsSync(path.join(outDir, "0.5.14-darwin-arm64.manifest.json")));
      assert.ok(fs.existsSync(path.join(outDir, "0.5.14-win32-x64.manifest.json")));
      assert.equal(res.artifacts["darwin-arm64"].reused, false);

      // 3) If deferred Mac upload fails after Win succeeds, Win promoted manifest is preserved.
      const outDirUploadFail = path.join(fx.tmp, "out-atomic-mac-upload-fail");
      const uploaded2 = new Map();
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: outDirUploadFail }, {
          run: makeRunner({ failMacUpload: true, uploadedMap: uploaded2 }), getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(uploaded2), env: validEnv, nowSec: () => 1700000702,
        }),
        /darwin-arm64: upload failed after build; win32-x64: succeeded and preserved[\s\S]*r2 upload 500/,
      );
      assert.ok(fs.existsSync(path.join(outDirUploadFail, "0.5.14-win32-x64.manifest.json")));
      assert.equal(fs.existsSync(path.join(outDirUploadFail, "0.5.14-darwin-arm64.manifest.json")), false);
    } finally {
      fx.cleanup();
    }
  });

  it("passes --expect-commit to build-mac-host and rejects mismatched build.zanCommit on Mac or Win snippets before R2 upload/promote", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const staleCommit = git(fx.repo, ["rev-parse", "HEAD~1"]);

      // 1) Mac snippet has stale zanCommit -> --expect-commit was passed, and release-cut refuses R2 upload & manifest promote.
      const macArgsSeen = [];
      let macUploadCalls = 0;
      const outDirMacBad = path.join(fx.tmp, "out-mac-bad-commit");
      const runMacBad = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
        if (cmd === "gh" && args[0] === "variable") return "";
        if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
          macArgsSeen.push(args);
          const manifestOut = args[args.indexOf("--manifest-out") + 1];
          fs.writeFileSync(manifestOut, JSON.stringify(makeSnippet(fx.repo, staleCommit, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC)));
          return "";
        }
        if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
          macUploadCalls++;
          return "[]";
        }
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      });
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: outDirMacBad }, {
          run: runMacBad, getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv, nowSec: () => 1700000800,
        }),
        /Refusing darwin-arm64 R2 upload\/promote: manifest snippet build\.zanCommit/,
      );
      assert.equal(macArgsSeen.length, 1);
      const ecIdx = macArgsSeen[0].indexOf("--expect-commit");
      assert.ok(ecIdx >= 0 && macArgsSeen[0][ecIdx + 1] === fx.headSha, "cut-hosts must pass --expect-commit <headSha>");
      assert.equal(macUploadCalls, 0);
      assert.equal(fs.existsSync(path.join(outDirMacBad, "0.5.14-darwin-arm64.manifest.json")), false);

      // 2) Win snippet has stale zanCommit under --platform all -> --ref <headSha> was passed, refuses Win promote, runs cleanup, and skips Mac R2 upload.
      let winCleanupCalls = 0;
      let macUploadOnWinBad = 0;
      const winArgsSeen = [];
      const outDirWinBad = path.join(fx.tmp, "out-win-bad-commit");
      const runWinBad = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
        if (cmd === "gh" && args[0] === "variable") return "";
        const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
        if (auth !== null) return auth;
        if (cmd === "gcloud" && args[0] === "compute" && args[2] === "list") return "";
        if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
          const manifestOut = args[args.indexOf("--manifest-out") + 1];
          fs.writeFileSync(manifestOut, JSON.stringify(makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC)));
          return "";
        }
        if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
          macUploadOnWinBad++;
          return "[]";
        }
        if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
          if (args.includes("--cleanup")) {
            winCleanupCalls++;
            return "";
          }
          winArgsSeen.push(args);
          const stageDir = args[args.indexOf("--out-dir") + 1];
          fs.writeFileSync(path.join(stageDir, "win32-x64.manifest.json"), JSON.stringify(makeSnippet(fx.repo, staleCommit, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN)));
          return "";
        }
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      });
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir: outDirWinBad }, {
          run: runWinBad, getFreeBytes: plentyDisk, fetchImpl: head404, env: validEnv, nowSec: () => 1700000801,
        }),
        /Refusing win32-x64 R2 upload\/promote: manifest snippet build\.zanCommit/,
      );
      assert.equal(winArgsSeen.length, 1);
      const refIdx = winArgsSeen[0].indexOf("--ref");
      assert.ok(refIdx >= 0 && winArgsSeen[0][refIdx + 1] === fx.headSha, "cut-hosts must pass --ref <headSha> to gcp-win-release.mjs");
      assert.equal(winCleanupCalls, 1);
      assert.equal(macUploadOnWinBad, 0);
      assert.equal(fs.existsSync(path.join(outDirWinBad, "0.5.14-win32-x64.manifest.json")), false);
      assert.equal(fs.existsSync(path.join(outDirWinBad, "0.5.14-darwin-arm64.manifest.json")), false);
    } finally {
      fx.cleanup();
    }
  });

  it("--keep-win-disk passes --keep-disk, allows only this run's boot disk in the audit, and skips the automatic cleanup", async () => {
    const fx = createFixtureRepo({ driftMode: "win-only" });
    try {
      const cut = async ({ opts, now, disks }) => {
        const seen = { winArgs: [], cleanup: 0 };
        // Only Windows has drifted: the current macOS host stays live on R2.
        const mac = JSON.parse(fs.readFileSync(path.join(fx.repo, "engine-manifest.json"), "utf8")).artifacts["darwin-arm64"];
        const uploaded = new Map([[`https://engine.zan.bz/${mac.url}`, mac.size], ...(mac.deltas || []).map((d) => [`https://engine.zan.bz/${d.url}`, d.size])]);
        const run = makeGitRunner(fx, (cmd, args) => {
          if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
          if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
          if (cmd === "gh" && args[0] === "variable") return "";
          const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
          if (auth !== null) return auth;
          if (cmd === "gcloud" && args[0] === "compute" && args[2] === "list") return args[1] === "disks" ? disks.join("\n") : "";
          if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
            if (args.includes("--cleanup")) {
              seen.cleanup++;
              return "";
            }
            seen.winArgs.push(args);
            const snip = makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN);
            uploaded.set(`https://engine.zan.bz/${snip.url}`, snip.size);
            fs.writeFileSync(path.join(args[args.indexOf("--out-dir") + 1], "win32-x64.manifest.json"), JSON.stringify(snip));
            return "";
          }
          throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
        });
        const outDir = path.join(fx.tmp, `out-keep-${now}`);
        let result, error;
        try {
          result = await runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "win32-x64", outDir, ...opts }, {
            run, getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(uploaded), env: validEnv, nowSec: () => now,
          });
        } catch (err) { error = err; }
        return { result, error, seen, outDir };
      };

      // Kept: the run's own boot disk is expected, and the result says how to delete it.
      const kept = await cut({ opts: { keepWinDisk: true }, now: 1700000901, disks: ["zan-win-rel-0-5-14-1700000901-boot"] });
      assert.equal(kept.error, undefined);
      assert.ok(kept.seen.winArgs[0].includes("--keep-disk"));
      assert.equal(kept.seen.winArgs[0].includes("--reuse-disk"), false);
      const win = kept.result.artifacts["win32-x64"];
      assert.deepEqual(win.audit.keptDisks, ["zan-win-rel-0-5-14-1700000901-boot"]);
      assert.equal(win.audit.clean, true);
      assert.equal(win.keptDisk.name, "zan-win-rel-0-5-14-1700000901-boot");
      assert.match(win.keptDisk.destroy, /gcp-win-release\.mjs --cleanup --run-id rel-0-5-14-1700000901 --out-dir /);

      // Any other disk is still a leftover; the automatic cleanup (which would delete the kept disk) does not run.
      const stray = await cut({ opts: { keepWinDisk: true }, now: 1700000902, disks: ["zan-win-rel-0-5-14-1700000902-boot", "zan-win-old-boot"] });
      assert.match(stray.error.message, /cleanup=skipped\(--keep-win-disk\)[\s\S]*leftover resources: \{"instances":\[\],"disks":\["zan-win-old-boot"\],"routers":\[\]\}/);
      assert.equal(stray.seen.cleanup, 0);
      assert.equal(fs.existsSync(path.join(stray.outDir, "0.5.14-win32-x64.manifest.json")), false);

      // Without the flag nothing changes: no --keep-disk, the same disk is a leftover, cleanup runs.
      const plain = await cut({ opts: {}, now: 1700000903, disks: ["zan-win-rel-0-5-14-1700000903-boot"] });
      assert.equal(plain.seen.winArgs[0].includes("--keep-disk"), false);
      assert.match(plain.error.message, /leftover resources: \{"instances":\[\],"disks":\["zan-win-rel-0-5-14-1700000903-boot"\]/);
      assert.equal(plain.seen.cleanup, 1);

      // Rebuilding on a kept disk: it is passed as --reuse-disk and is the one disk the audit expects.
      const reuse = await cut({ opts: { keepWinDisk: true, reuseWinDisk: "zan-win-rel-0-5-14-1700000901-boot" }, now: 1700000904, disks: ["zan-win-rel-0-5-14-1700000901-boot"] });
      assert.equal(reuse.error, undefined);
      const a = reuse.seen.winArgs[0];
      assert.equal(a[a.indexOf("--reuse-disk") + 1], "zan-win-rel-0-5-14-1700000901-boot");
      assert.match(reuse.result.artifacts["win32-x64"].keptDisk.destroy, / --reuse-disk zan-win-rel-0-5-14-1700000901-boot$/);

      // Custom --win-config with --keep-win-disk also propagates --config into keptDisk.destroy.
      const customWinCfgPath = path.join(fx.tmp, "custom-keep-win.json");
      fs.copyFileSync(path.join(fx.repo, "engine", "gcp", "win-release.json"), customWinCfgPath);
      const keptWithCfg = await cut({ opts: { keepWinDisk: true, winConfig: customWinCfgPath }, now: 1700000906, disks: ["zan-win-rel-0-5-14-1700000906-boot"] });
      assert.equal(keptWithCfg.error, undefined);
      assert.ok(keptWithCfg.result.artifacts["win32-x64"].keptDisk.destroy.includes(` --config ${path.resolve(customWinCfgPath)}`));

      const alone = await cut({ opts: { reuseWinDisk: "zan-win-x-boot" }, now: 1700000905, disks: [] });
      assert.match(alone.error.message, /Refusing --reuse-win-disk without --keep-win-disk/);
      assert.equal(alone.seen.winArgs.length, 0);

      const parsed = parseCliArgs(["cut-hosts", "--version", "0.5.14", "--keep-win-disk", "--reuse-win-disk", "zan-win-x-boot"]);
      assert.equal(parsed.opts.keepWinDisk, true);
      assert.equal(parsed.opts.reuseWinDisk, "zan-win-x-boot");
      assert.throws(() => parseCliArgs(["prepare", "--version", "0.5.14", "--keep-win-disk"]), /not allowed/);
    } finally {
      fx.cleanup();
    }
  });

  it("enforces #1155 preflight follow-ups: staged order alignment (P2-a), cross-platform drift probe (P2-b), mutation guards (P3-c), and network error key + dry-run sha256Verified (P3-d)", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const macKey = `0.5.14-m${CHROMIUM_VERSION}/zan-engine-0.5.14-m${CHROMIUM_VERSION}-darwin-arm64.tar.gz`;
      const winKey = `0.5.14-m${CHROMIUM_VERSION}/zan-engine-0.5.14-m${CHROMIUM_VERSION}-win32-x64.zip`;
      const macDeltaKey = `0.5.14-m${CHROMIUM_VERSION}/deltas/darwin-arm64-from-0.5.13-m${CHROMIUM_VERSION}.zdelta`;

      const runNoBuilds = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
        if (auth !== null) return auth;
        throw new Error(`Must fail before lock/freeze/build: ${cmd} ${args.join(" ")}`);
      });

      // P2-a: Newer staged manifest has mismatched size while older staged manifest matches R2 -> dry-run and real run both report conflict (aligned with tryReuseVerifiedSnippet).
      const outDirOrder = path.join(fx.tmp, "out-staged-order");
      const oldStage = path.join(outDirOrder, ".staging", "mac-0.5.14-100");
      const newStage = path.join(outDirOrder, ".staging", "mac-0.5.14-200");
      fs.mkdirSync(oldStage, { recursive: true });
      fs.mkdirSync(newStage, { recursive: true });
      const r2MacBytes = Buffer.from("older-matching-mac-bytes");
      const oldSnip = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", sha256Of(r2MacBytes), TREE_MAC);
      oldSnip.size = r2MacBytes.length;
      const newSnip = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", sha256Of(r2MacBytes), TREE_MAC);
      newSnip.size = r2MacBytes.length + 10;
      const oldPath = path.join(oldStage, "darwin-arm64.manifest.json");
      const newPath = path.join(newStage, "darwin-arm64.manifest.json");
      fs.writeFileSync(oldPath, JSON.stringify(oldSnip));
      fs.writeFileSync(newPath, JSON.stringify(newSnip));
      fs.utimesSync(oldPath, 1700000100, 1700000100);
      fs.utimesSync(newPath, 1700000200, 1700000200);
      const orderR2 = new Map([[`https://engine.zan.bz/${macKey}`, r2MacBytes]]);

      const dryOrder = await runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: outDirOrder, dryRun: true }, {
        run: runNoBuilds, getFreeBytes: plentyDisk, env: validEnv, fetchImpl: mockR2Fetch(orderR2),
      });
      assert.equal(dryOrder.wouldConflict, true);
      assert.equal(dryOrder.sha256Verified, false);
      assert.deepEqual(dryOrder.conflictingRemoteKeys, [macKey]);
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: outDirOrder }, {
          run: runNoBuilds, getFreeBytes: plentyDisk, env: validEnv, fetchImpl: mockR2Fetch(orderR2),
        }),
        /Refusing cut-hosts for 0\.5\.14/,
      );

      // P2-b: --platform darwin-arm64 also probes win32-x64 when Win has drift -> blocks before Mac build if Win R2 key conflicts.
      const winConflictFetch = async (url) => (
        url === `https://engine.zan.bz/${winKey}`
          ? { status: 200, headers: { get: (k) => (k.toLowerCase() === "content-length" ? "4096" : null) }, body: { cancel: async () => {} } }
          : { status: 404, body: { cancel: async () => {} } }
      );
      const dryCross = await runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: path.join(fx.tmp, "out-p2b"), dryRun: true }, {
        run: runNoBuilds, getFreeBytes: plentyDisk, env: validEnv, fetchImpl: winConflictFetch,
      });
      assert.equal(dryCross.wouldConflict, true);
      assert.deepEqual(dryCross.conflictingRemoteKeys, [winKey]);
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: path.join(fx.tmp, "out-p2b") }, {
          run: runNoBuilds, getFreeBytes: plentyDisk, env: validEnv, fetchImpl: winConflictFetch,
        }),
        (err) => {
          assert.match(err.message, /Refusing cut-hosts for 0\.5\.14/);
          assert.ok(err.message.includes(winKey));
          return true;
        },
      );

      // P3-c(1): Non-200/404 status (500 / 403) is treated as an error, never as absent.
      for (const status of [500, 403]) {
        await assert.rejects(
          () => runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: path.join(fx.tmp, `out-http-${status}`) }, {
            run: runNoBuilds, getFreeBytes: plentyDisk, env: validEnv,
            fetchImpl: async () => ({ status, body: { cancel: async () => {} } }),
          }),
          new RegExp(`unexpected HTTP ${status}`),
        );
      }

      // P3-c(2): Promoted manifest with partial R2 presence (main 200, delta 404) is NOT resumable.
      const outDirPartialPromoted = path.join(fx.tmp, "out-partial-promoted");
      fs.mkdirSync(outDirPartialPromoted, { recursive: true });
      const partialSnip = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", sha256Of(r2MacBytes), TREE_MAC);
      partialSnip.size = r2MacBytes.length;
      partialSnip.deltas = [{ url: macDeltaKey, sha256: SHA_MAC_1, size: 128 }];
      fs.writeFileSync(path.join(outDirPartialPromoted, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(partialSnip));
      const partialR2 = new Map([[`https://engine.zan.bz/${macKey}`, r2MacBytes]]);
      const dryPartialPromoted = await runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: outDirPartialPromoted, dryRun: true }, {
        run: runNoBuilds, getFreeBytes: plentyDisk, env: validEnv, fetchImpl: mockR2Fetch(partialR2),
      });
      assert.equal(dryPartialPromoted.wouldConflict, true);
      assert.deepEqual(dryPartialPromoted.conflictingRemoteKeys, [macKey]);

      // P3-c(3): Existing R2 key not in local promoted manifest (orphan delta on R2) -> conflict.
      const baselineDir = path.join(fx.tmp, "baselines-orphan");
      fs.mkdirSync(baselineDir, { recursive: true });
      fs.writeFileSync(path.join(baselineDir, `zan-engine-0.5.13-m${CHROMIUM_VERSION}-darwin-arm64.tar.gz`), "prev");
      const outDirOrphan = path.join(fx.tmp, "out-orphan-r2-key");
      fs.mkdirSync(outDirOrphan, { recursive: true });
      const noDeltaSnip = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", sha256Of(r2MacBytes), TREE_MAC);
      noDeltaSnip.size = r2MacBytes.length;
      fs.writeFileSync(path.join(outDirOrphan, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(noDeltaSnip));
      const orphanR2 = new Map([
        [`https://engine.zan.bz/${macKey}`, r2MacBytes],
        [`https://engine.zan.bz/${macDeltaKey}`, Buffer.from("orphan-delta")],
      ]);
      const dryOrphan = await runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: outDirOrphan, baselineDir, dryRun: true }, {
        run: runNoBuilds, getFreeBytes: plentyDisk, env: validEnv, fetchImpl: mockR2Fetch(orphanR2),
      });
      assert.equal(dryOrphan.wouldConflict, true);
      assert.ok(dryOrphan.conflictingRemoteKeys.includes(macDeltaKey));

      // P3-c(4): verifiedSha256Cache checks SHA match rather than mere key presence.
      const objBytes = Buffer.from("cache-guard-bytes");
      const objSha = sha256Of(objBytes);
      const objUrl = "0.5.14-m159/test.tar.gz";
      const fullObjUrl = `https://engine.zan.bz/${objUrl}`;
      const cacheR2 = new Map([[fullObjUrl, objBytes]]);
      let getCalls = 0;
      const cacheFetch = async (url, init = {}) => {
        if ((init.method || "GET") === "GET") getCalls++;
        return mockR2Fetch(cacheR2)(url, init);
      };
      const cache = new Map([[fullObjUrl, "0".repeat(64)]]);
      await verifyRemoteObjectIntegrity("https://engine.zan.bz", { url: objUrl, size: objBytes.length, sha256: objSha }, cacheFetch, cache);
      assert.equal(getCalls, 1, "mismatched cached sha256 must force a real GET verification");
      assert.equal(cache.get(fullObjUrl), objSha);
      await verifyRemoteObjectIntegrity("https://engine.zan.bz", { url: objUrl, size: objBytes.length, sha256: objSha }, cacheFetch, cache);
      assert.equal(getCalls, 1, "matching cached sha256 should skip duplicate GET");

      // P3-d: Network error during pre-build R2 HEAD probe includes the specific R2 key.
      await assert.rejects(
        () => runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: path.join(fx.tmp, "out-net-err") }, {
          run: runNoBuilds, getFreeBytes: plentyDisk, env: validEnv,
          fetchImpl: async () => { throw new TypeError("fetch failed: ECONNRESET"); },
        }),
        (err) => {
          assert.ok(err.message.includes(macKey), `expected R2 key in network error: ${err.message}`);
          assert.match(err.message, /ECONNRESET/);
          return true;
        },
      );
    } finally {
      fx.cleanup();
    }
  });

  it("defers partial Mac staged backfill until Win succeeds under --platform all (main-only and delta-only staged cases) and aligns promoted+staged selection", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const macDeltaRel = `0.5.14-m${CHROMIUM_VERSION}/deltas/darwin-arm64-from-0.5.13-m${CHROMIUM_VERSION}.zdelta`;
      const macBytes = Buffer.from("mac-staged-main-bytes");
      const deltaBytes = Buffer.from("mac-staged-delta-bytes");

      // 1) P1-2: Partial Mac staged backfill (both main-only-on-R2 and delta-only-on-R2) must NOT PUT or promote when Win fails, and succeeds on same-version retry.
      for (const presentPart of ["main", "delta"]) {
        const outDir = path.join(fx.tmp, `out-staged-backfill-${presentPart}`);
        const macStage = path.join(outDir, ".staging", `mac-0.5.14-100`);
        fs.mkdirSync(macStage, { recursive: true });
        const macSnip = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", sha256Of(macBytes), TREE_MAC);
        macSnip.size = macBytes.length;
        macSnip.deltas = [{ url: macDeltaRel, sha256: sha256Of(deltaBytes), size: deltaBytes.length }];
        fs.writeFileSync(path.join(macStage, "darwin-arm64.manifest.json"), JSON.stringify(macSnip));
        fs.writeFileSync(path.join(macStage, path.basename(macSnip.url)), macBytes);
        fs.writeFileSync(path.join(macStage, path.basename(macDeltaRel)), deltaBytes);

        const r2Objects = new Map(
          presentPart === "main"
            ? [[`https://engine.zan.bz/${macSnip.url}`, macBytes]]
            : [[`https://engine.zan.bz/${macDeltaRel}`, deltaBytes]],
        );
        const order = [];
        let uploadCalls = 0;
        let winShouldFail = true;
        const runBackfill = makeGitRunner(fx, (cmd, args) => {
          if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
          if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
          if (cmd === "gh" && args[0] === "variable") return "";
          const auth = gcloudAuthHandler("operator@example.com")(cmd, args);
          if (auth !== null) return auth;
          if (cmd === "gcloud" && args[0] === "compute" && args[2] === "list") return "";
          if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
            throw new Error("Must recover staged Mac, not rebuild");
          }
          if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
            uploadCalls++;
            order.push("mac-backfill-put");
            for (let i = 0; i < args.length; i++) {
              if (args[i] === "--file" && args[i + 1]) {
                const sep = args[i + 1].lastIndexOf(":");
                const localFile = args[i + 1].slice(0, sep);
                const r2Key = args[i + 1].slice(sep + 1);
                r2Objects.set(`https://engine.zan.bz/${r2Key}`, fs.readFileSync(localFile));
              }
            }
            return "[]";
          }
          if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
            if (args.includes("--cleanup")) return "";
            order.push("win-build");
            if (winShouldFail) throw new Error("win gcp failed");
            const stageDir = args[args.indexOf("--out-dir") + 1];
            const winBytes = Buffer.from("win-fresh-bytes");
            const winSnip = makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", sha256Of(winBytes), TREE_WIN);
            winSnip.size = winBytes.length;
            r2Objects.set(`https://engine.zan.bz/${winSnip.url}`, winBytes);
            fs.writeFileSync(path.join(stageDir, "win32-x64.manifest.json"), JSON.stringify(winSnip));
            return "";
          }
          throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
        });

        await assert.rejects(
          () => runCutHosts({ repo: fx.repo, version: "0.5.14", outDir }, {
            run: runBackfill, getFreeBytes: plentyDisk, fetchImpl: mockR2Fetch(r2Objects), env: validEnv, nowSec: () => 1700000900,
          }),
          /darwin-arm64: built and staged locally.*R2 upload skipped/,
          `${presentPart}: must defer backfill when Win fails`,
        );
        assert.equal(uploadCalls, 0, `${presentPart}: 0 Mac PUT calls when Win fails`);
        assert.equal(fs.existsSync(path.join(outDir, "0.5.14-darwin-arm64.manifest.json")), false, `${presentPart}: must not promote Mac manifest when Win fails`);

        // Retry same version once Win succeeds -> Mac backfill runs strictly AFTER Win build and promotes both.
        order.length = 0;
        winShouldFail = false;
        const res = await runCutHosts({ repo: fx.repo, version: "0.5.14", outDir }, {
          run: runBackfill, getFreeBytes: plentyDisk, fetchImpl: mockR2Fetch(r2Objects), env: validEnv, nowSec: () => 1700000901,
        });
        assert.equal(uploadCalls, 1);
        assert.ok(order.indexOf("mac-backfill-put") > order.indexOf("win-build"), `${presentPart}: backfill must run after Win succeeds`);
        assert.equal(res.artifacts["darwin-arm64"].recoveredFromStaging, true);
        assert.deepEqual(res.artifacts["darwin-arm64"].backfilled, [presentPart === "main" ? macDeltaRel : macSnip.url]);
        assert.ok(fs.existsSync(path.join(outDir, "0.5.14-darwin-arm64.manifest.json")));
        assert.ok(fs.existsSync(path.join(outDir, "0.5.14-win32-x64.manifest.json")));
      }

      // 2) P2: Stale promoted manifest (wrong main size + missing delta) coexisting with valid staged manifest -> preflight and execution both select staged manifest consistently.
      const outDirCoexist = path.join(fx.tmp, "out-promoted-staged-coexist");
      const stagedDir = path.join(outDirCoexist, ".staging", "mac-0.5.14-200");
      fs.mkdirSync(stagedDir, { recursive: true });
      const liveBytes = Buffer.from("abcd"); // 4 bytes
      const badPromoted = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", sha256Of(liveBytes), TREE_MAC);
      badPromoted.size = 999; // wrong size
      badPromoted.deltas = [{ url: macDeltaRel, sha256: SHA_MAC_1, size: 50 }]; // 404 on R2
      const goodStaged = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", sha256Of(liveBytes), TREE_MAC);
      goodStaged.size = liveBytes.length; // 4 bytes, matches R2
      fs.writeFileSync(path.join(outDirCoexist, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(badPromoted));
      fs.writeFileSync(path.join(stagedDir, "darwin-arm64.manifest.json"), JSON.stringify(goodStaged));
      const coexistR2 = new Map([[`https://engine.zan.bz/${goodStaged.url}`, liveBytes]]);

      const runCoexist = makeGitRunner(fx, (cmd, args) => {
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
        if (cmd === "gh" && args[0] === "variable") return "";
        throw new Error(`Must reuse valid staged candidate without rebuilding: ${cmd} ${args.join(" ")}`);
      });

      const dryCoexist = await runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: outDirCoexist, dryRun: true }, {
        run: runCoexist, getFreeBytes: plentyDisk, fetchImpl: mockR2Fetch(coexistR2), env: validEnv,
      });
      assert.equal(dryCoexist.wouldConflict, false);

      const resCoexist = await runCutHosts({ repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: outDirCoexist }, {
        run: runCoexist, getFreeBytes: plentyDisk, fetchImpl: mockR2Fetch(coexistR2), env: validEnv,
      });
      assert.equal(resCoexist.artifacts["darwin-arm64"].reused, true);
      assert.equal(resCoexist.artifacts["darwin-arm64"].recoveredFromStaging, true);
      assert.equal(JSON.parse(fs.readFileSync(path.join(outDirCoexist, "0.5.14-darwin-arm64.manifest.json"), "utf8")).size, 4);
    } finally {
      fx.cleanup();
    }
  });

  it("fails PIONC preflight before triggering any Mac/Win build in both --dry-run and real cut-hosts", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    const emptyHome = path.join(fx.tmp, "empty-home");
    fs.mkdirSync(emptyHome, { recursive: true });
    let macBuildCalls = 0;
    let winBuildCalls = 0;
    let freezeOrLockCalls = 0;
    try {
      const gcloud = gcloudAuthHandler();
      const run = makeGitRunner(fx, (cmd, args) => {
        const gc = gcloud(cmd, args);
        if (gc !== null) return gc;
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) {
          freezeOrLockCalls++;
          return "";
        }
        throw new Error(`Unexpected sync command: ${cmd} ${args.join(" ")}`);
      });
      const runAsync = async (cmd, args) => {
        if (cmd === process.execPath && args[0]?.endsWith("build-mac-host.mjs")) {
          macBuildCalls++;
          throw new Error("build-mac-host.mjs must not be invoked when PIONC is missing");
        }
        if (cmd === process.execPath && args[0]?.endsWith("gcp-win-release.mjs")) {
          winBuildCalls++;
          throw new Error("gcp-win-release.mjs must not be invoked when PIONC is missing");
        }
        throw new Error(`Unexpected async command: ${cmd} ${args.join(" ")}`);
      };
      const noPionEnv = { CLOUDFLARE_ACCOUNT_ID: "acct-test", ZAN_ENGINE_CF_API_TOKEN: "tok-test", PATH: "" };

      for (const dryRun of [true, false]) {
        await assert.rejects(
          () =>
            runCutHosts(
              { repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out"), dryRun },
              { run, runAsync, getFreeBytes: plentyDisk, fetchImpl: head404, env: noPionEnv, homeDir: emptyHome },
            ),
          (err) => {
            assert.match(err.message, /Missing usable pionc toolchain/);
            assert.match(err.message, /322fddc5850d04ce386855af109b3a73e475ea32/);
            assert.match(err.message, /fetch-prebuilt-pion\.sh/);
            return true;
          },
        );
      }
      assert.equal(macBuildCalls, 0, "Mac build stub must be called 0 times when PIONC is missing");
      assert.equal(winBuildCalls, 0, "Win build stub must be called 0 times when PIONC is missing");
      assert.equal(freezeOrLockCalls, 0, "Must not acquire lock or set freeze when PIONC preflight fails");
    } finally {
      fx.cleanup();
    }
  });

  it("discovers shelf prebuilt/local pionc cache by pinned PION_REV and passes it to Mac/Win builders", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    const fakeHome = path.join(fx.tmp, "home-with-shelf");
    const shortSha = TEST_PION_REV.slice(0, 10);
    const prebuiltOut = path.join(fakeHome, ".cache", "shelf", `pion-${shortSha}-prebuilt`, "out");
    const localOut = path.join(fakeHome, ".cache", "shelf", `pion-${shortSha}`, "out");
    fs.mkdirSync(prebuiltOut, { recursive: true });
    fs.mkdirSync(localOut, { recursive: true });

    const prebuiltBin = path.join(prebuiltOut, process.platform === "win32" ? "pionc_win_s3.exe" : "pionc2");
    const prebuiltQbe = path.join(prebuiltOut, process.platform === "win32" ? "qbe.exe" : "qbe");
    const prebuiltRt = path.join(prebuiltOut, "libpionrt.a");
    const localBin = path.join(localOut, process.platform === "win32" ? "pionc_win_s3.exe" : "pionc2");
    fs.writeFileSync(prebuiltBin, "#!/bin/sh\nexit 0\n", { mode: 0o755 });
    fs.writeFileSync(prebuiltQbe, "#!/bin/sh\nexit 0\n", { mode: 0o755 });
    fs.writeFileSync(prebuiltRt, "rtlib");
    fs.writeFileSync(localBin, "#!/bin/sh\nexit 0\n", { mode: 0o755 });
    // Shelf prebuilt has no std/; repo ui/deps/pion/std/os/pion.toml provides fallback PION_SRC.
    const repoPionDir = path.join(fx.repo, "ui", "deps", "pion");
    fs.mkdirSync(path.join(repoPionDir, "std", "os"), { recursive: true });
    fs.writeFileSync(path.join(repoPionDir, "std", "os", "pion.toml"), 'name = "os"\n');
    fs.appendFileSync(path.join(fx.repo, ".git", "info", "exclude"), "\nui/deps/\n");

    const noPathEnv = { CLOUDFLARE_ACCOUNT_ID: "acct-test", ZAN_ENGINE_CF_API_TOKEN: "tok-test", PATH: "" };
    try {
      const gcloud = gcloudAuthHandler();
      const observedEnvs = {};
      const uploaded = new Map();
      const run = makeGitRunner(fx, (cmd, args) => {
        const gc = gcloud(cmd, args);
        if (gc !== null) return gc;
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
        if (cmd === "gh" && args[0] === "variable") return "";
        throw new Error(`Unexpected sync command: ${cmd} ${args.join(" ")}`);
      });
      const runAsync = async (cmd, args, opts) => {
        if (cmd === process.execPath && args[0]?.endsWith("build-mac-host.mjs")) {
          observedEnvs.mac = opts?.env;
          const mOut = args[args.indexOf("--manifest-out") + 1];
          const snip = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC);
          fs.writeFileSync(mOut, JSON.stringify(snip));
          fs.writeFileSync(path.join(path.dirname(mOut), path.basename(snip.url)), "mac");
          return "";
        }
        if (cmd === process.execPath && args[0]?.endsWith("upload-engine-r2.mjs")) {
          for (let i = 0; i < args.length; i++) {
            if (args[i] === "--file") {
              const r2Key = args[i + 1].split(":").slice(1).join(":");
              uploaded.set(`https://engine.zan.bz/${r2Key}`, 123456);
            }
          }
          return "";
        }
        if (cmd === process.execPath && args[0]?.endsWith("gcp-win-release.mjs")) {
          observedEnvs.win = opts?.env;
          const outDirArg = args[args.indexOf("--out-dir") + 1];
          const snip = makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN);
          fs.writeFileSync(path.join(outDirArg, "win32-x64.manifest.json"), JSON.stringify(snip));
          uploaded.set(`https://engine.zan.bz/${snip.url}`, snip.size);
          return "";
        }
        if (cmd === "gcloud" && args[0] === "compute") return "";
        throw new Error(`Unexpected async command: ${cmd} ${args.join(" ")}`);
      };

      const dry = await runCutHosts(
        { repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out"), dryRun: true },
        { run, runAsync, getFreeBytes: plentyDisk, fetchImpl: head404, env: noPathEnv, homeDir: fakeHome },
      );
      assert.equal(dry.pionc, prebuiltBin);
      assert.equal(dry.pioncSource, "shelf:prebuilt");

      await runCutHosts(
        { repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out") },
        { run, runAsync, getFreeBytes: plentyDisk, fetchImpl: makeStatefulHead(uploaded), env: noPathEnv, homeDir: fakeHome },
      );
      assert.equal(observedEnvs.mac?.PIONC, prebuiltBin);
      assert.equal(observedEnvs.mac?.PION_QBE, prebuiltQbe);
      assert.equal(observedEnvs.mac?.PION_SRC, repoPionDir);
      assert.equal(observedEnvs.win?.PIONC, prebuiltBin);
      assert.equal(observedEnvs.win?.PION_QBE, prebuiltQbe);
      assert.equal(observedEnvs.win?.PION_SRC, repoPionDir);
      if (process.platform !== "win32") {
        assert.equal(observedEnvs.mac?.PION_RT_LIB, prebuiltRt);
        assert.equal(observedEnvs.win?.PION_RT_LIB, prebuiltRt);
      }

      // Removing prebuilt cache falls back to ~/.cache/shelf/pion-<short-sha>/out/pionc2
      fs.rmSync(prebuiltBin, { force: true });
      const dryLocal = await runCutHosts(
        { repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out-local"), dryRun: true },
        { run, runAsync, getFreeBytes: plentyDisk, fetchImpl: head404, env: noPathEnv, homeDir: fakeHome },
      );
      assert.equal(dryLocal.pionc, localBin);
      assert.equal(dryLocal.pioncSource, "shelf:local");
    } finally {
      fx.cleanup();
    }
  });
});

describe("release-cut prepare", () => {
  it("--update-manifest --dry-run validates temp candidate manifest via --manifest without mutating engine-manifest.json", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      // Reference #961 (the drifted engine commit) in non-Engine section: fails against old manifest, passes against candidate!
      writeFile(
        fx.repo,
        "CHANGELOG.md",
        "# Changelog\n\n## [0.5.14] - 2026-12-21\n\n### UI\n- Overlay fix (#961)\n\n### Engine\n- Rebuilt hosts.\n",
      );
      const before = fs.readFileSync(path.join(fx.repo, "engine-manifest.json"), "utf8");
      const manifestDir = path.join(fx.tmp, "manifests");
      fs.mkdirSync(manifestDir, { recursive: true });
      fs.writeFileSync(path.join(manifestDir, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC)));
      fs.writeFileSync(path.join(manifestDir, "0.5.14-win32-x64.manifest.json"), JSON.stringify(makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN)));

      const res = await runPrepare(
        { repo: fx.repo, version: "0.5.14", manifestDir, updateManifest: true, dryRun: true },
        {
          run: (cmd, args, opts) => {
            if (cmd === "git" && args.includes("ls-remote")) return `${fx.headSha}\trefs/heads/main\n`;
            return execFileSync(cmd, args, { encoding: "utf8", ...opts });
          },
        },
      );
      assert.equal(res.mode, "Full-Host");
      assert.equal(res.manifestUpdated, false);
      assert.equal(fs.readFileSync(path.join(fx.repo, "engine-manifest.json"), "utf8"), before);
    } finally {
      fx.cleanup();
    }
  });

  it("rejects --dispatch-dry-run when remote main appVersion mismatches or active release.yml run exists, preserving ZAN_ENGINE_FREEZE", async () => {
    const fx = createFixtureRepo({ driftMode: "none" });
    try {
      const ghCalls = [];
      const runMismatch = (cmd, args, opts) => {
        if (cmd === process.execPath) return execFileSync(cmd, args, { encoding: "utf8", ...opts });
        ghCalls.push(args);
        if (args[0] === "api" && args[1].includes("contents/engine-manifest.json")) {
          return encodeContentsManifest({ appVersion: "0.5.13" });
        }
        return "";
      };
      await assert.rejects(
        () => runPrepare({ repo: fx.repo, version: "0.5.14", dispatchDryRun: true }, { run: runMismatch }),
        /remote.*appVersion is "0\.5\.13", expected "0\.5\.14"/,
      );
      assert.equal(ghCalls.some((a) => a[0] === "variable" && a[1] === "delete"), false);

      const ghCalls2 = [];
      const runActive = (cmd, args, opts) => {
        if (cmd === process.execPath) return execFileSync(cmd, args, { encoding: "utf8", ...opts });
        ghCalls2.push(args);
        if (args[0] === "api" && args[1].includes("contents/engine-manifest.json")) {
          return encodeContentsManifest({ appVersion: "0.5.14" });
        }
        if (args[0] === "api" && args[1].includes("/workflows/release.yml/runs?status=in_progress")) {
          return JSON.stringify({ workflow_runs: [{ id: 50666, status: "in_progress", event: "workflow_dispatch", display_title: "Release Zan" }] });
        }
        if (args[0] === "api" && args[1].includes("/workflows/release.yml/runs?status=")) {
          return JSON.stringify({ workflow_runs: [] });
        }
        return "";
      };
      await assert.rejects(
        () => runPrepare({ repo: fx.repo, version: "0.5.14", dispatchDryRun: true }, { run: runActive }),
        /active release\.yml run\(s\) detected.*#50666/,
      );
      assert.equal(ghCalls2.some((a) => a[0] === "run" && a[1] === "cancel"), false);
      assert.equal(ghCalls2.some((a) => a[0] === "variable" && a[1] === "delete"), false);
    } finally {
      fx.cleanup();
    }
  });

  it("--dispatch-dry-run clears only matching version freeze, preserves other version freeze, and queries active runs by status", async () => {
    const fx = createFixtureRepo({ driftMode: "none" });
    try {
      const makeRun = (freezeVal, ghCalls) => (cmd, args, opts) => {
        if (cmd === process.execPath) return execFileSync(cmd, args, { encoding: "utf8", ...opts });
        ghCalls.push(args);
        if (args[0] === "api" && args[1].includes("contents/engine-manifest.json")) return encodeContentsManifest({ appVersion: "0.5.14" });
        if (args[0] === "api" && args[1].includes("/workflows/release.yml/runs?status=")) return JSON.stringify({ workflow_runs: [] });
        if (args[0] === "variable" && args[1] === "get") return `${freezeVal}\n`;
        return "";
      };

      // Case 1: freeze belongs to another version (0.5.15) -> preserve it!
      const ghCallsOther = [];
      const resOther = await runPrepare(
        { repo: fx.repo, version: "0.5.14", dispatchDryRun: true },
        { run: makeRun("Cutting Zan 0.5.15 hosts", ghCallsOther) },
      );
      assert.equal(resOther.freezeCleared, false);
      assert.equal(resOther.freezePreserved, "Cutting Zan 0.5.15 hosts");
      assert.equal(ghCallsOther.some((a) => a[0] === "variable" && a[1] === "delete" && a[2] === "ZAN_ENGINE_FREEZE"), false);
      assert.ok(ghCallsOther.some((a) => a[0] === "variable" && a[1] === "delete" && a[2] === "ZAN_RELEASE_CUT_LOCK"));
      assert.ok(ghCallsOther.some((a) => a[0] === "api" && a[1].includes("status=waiting&per_page=100")));
      assert.ok(ghCallsOther.some((a) => a[0] === "api" && a[1].includes("status=requested&per_page=100")));

      // Case 2: freeze matches current version (0.5.14) -> delete it and forward --allow-channel-mismatch!
      const ghCallsOwn = [];
      const resOwn = await runPrepare(
        { repo: fx.repo, version: "0.5.14", dispatchDryRun: true, allowChannelMismatch: "Dash outage" },
        { run: makeRun("Cutting Zan 0.5.14 hosts", ghCallsOwn) },
      );
      assert.equal(resOwn.freezeCleared, true);
      assert.equal(resOwn.freezePreserved, null);
      assert.equal(resOwn.dryRunDispatched, true);
      assert.ok(ghCallsOwn.some((a) => a[0] === "variable" && a[1] === "delete" && a[2] === "ZAN_ENGINE_FREEZE"));
      const dispatch = ghCallsOwn.find((a) => a[0] === "workflow" && a[1] === "run");
      assert.deepEqual(dispatch, [
        "workflow", "run", "release.yml", "--ref", "main",
        "-f", "publish_release=false", "-f", "require_win_signing=true", "-f", "allow_channel_mismatch=Dash outage",
      ]);

      // Case 3: lock delete failure + subsequent workflow dispatch failure preserves dispatch error and surfaces lockReleaseError
      const runDoubleFail = (cmd, args, opts) => {
        if (cmd === process.execPath) return execFileSync(cmd, args, { encoding: "utf8", ...opts });
        if (args[0] === "api" && args[1].includes("contents/engine-manifest.json")) return encodeContentsManifest({ appVersion: "0.5.14" });
        if (args[0] === "api" && args[1].includes("/workflows/release.yml/runs?status=")) return JSON.stringify({ workflow_runs: [] });
        if (args[0] === "variable" && args[1] === "get") return "Cutting Zan 0.5.14 hosts\n";
        if (args[0] === "variable" && args[1] === "delete" && args[2] === "ZAN_RELEASE_CUT_LOCK") throw new Error("lock delete 500");
        if (args[0] === "workflow" && args[1] === "run") throw new Error("dispatch 502");
        return "";
      };
      let doubleErr = null;
      try {
        await runPrepare({ repo: fx.repo, version: "0.5.14", dispatchDryRun: true }, { run: runDoubleFail });
      } catch (err) {
        doubleErr = err;
      }
      assert.ok(doubleErr);
      assert.equal(doubleErr.lockReleaseError, "lock delete 500");
      assert.match(doubleErr.message, /dispatch 502.*WARNING: failed to release ZAN_RELEASE_CUT_LOCK: lock delete 500/);
    } finally {
      fx.cleanup();
    }
  });

  it("auto-reruns only failed PR Red-Line runs after unfreezing, skips green/unrelated/stale runs, continues on single rerun error, and supports --dry-run / --no-rerun-blocked / 0-failure", async () => {
    const fx = createFixtureRepo({ driftMode: "none" });
    try {
      const makePrNode = ({ number, title = `PR #${number}`, oid, commitOid = oid, isDraft = false, suites = [] }) => ({
        number,
        title,
        headRefName: `feat/pr-${number}`,
        headRefOid: oid,
        isDraft,
        commits: {
          nodes: [
            {
              commit: {
                oid: commitOid,
                checkSuites: { nodes: suites },
              },
            },
          ],
        },
      });
      const makeSuite = (name, runId, status, conclusion, event = "pull_request") => ({
        status,
        conclusion,
        workflowRun: runId === null ? null : { databaseId: runId, event, workflow: { name } },
      });

      const page1Nodes = [
        // #101: failed redline (5001) + failed unrelated CI (5002) -> ONLY rerun 5001
        makePrNode({
          number: 101,
          oid: "a".repeat(40),
          suites: [
            makeSuite(PR_REDLINE_WORKFLOW_NAME, 5001, "COMPLETED", "FAILURE"),
            makeSuite("CI (Native UI & Updater)", 5002, "COMPLETED", "FAILURE"),
          ],
        }),
        // #102 (draft): older cancelled redline (5010), latest failed redline (5011) -> rerun 5011
        makePrNode({
          number: 102,
          oid: "b".repeat(40),
          isDraft: true,
          suites: [
            makeSuite(PR_REDLINE_WORKFLOW_NAME, 5010, "COMPLETED", "CANCELLED"),
            makeSuite(PR_REDLINE_WORKFLOW_NAME, 5011, "COMPLETED", "FAILURE"),
          ],
        }),
        // #103: older failed redline (5020), newer green redline (5021) -> IGNORE
        makePrNode({
          number: 103,
          oid: "c".repeat(40),
          suites: [
            makeSuite(PR_REDLINE_WORKFLOW_NAME, 5020, "COMPLETED", "FAILURE"),
            makeSuite(PR_REDLINE_WORKFLOW_NAME, 5021, "COMPLETED", "SUCCESS"),
          ],
        }),
        // #104: redline already in progress (idempotent rerun check) -> IGNORE
        makePrNode({
          number: 104,
          oid: "d".repeat(40),
          suites: [
            makeSuite(PR_REDLINE_WORKFLOW_NAME, 5030, "IN_PROGRESS", null),
          ],
        }),
      ];
      const page2Nodes = [
        // #105: unrelated CI failed (5040), redline succeeded (5041) -> IGNORE
        makePrNode({
          number: 105,
          oid: "e".repeat(40),
          suites: [
            makeSuite("CI (Native UI & Updater)", 5040, "COMPLETED", "FAILURE"),
            makeSuite(PR_REDLINE_WORKFLOW_NAME, 5041, "COMPLETED", "SUCCESS"),
          ],
        }),
        // #106: merge_group failure (5050), not pull_request -> IGNORE
        makePrNode({
          number: 106,
          oid: "f".repeat(40),
          suites: [
            makeSuite(PR_REDLINE_WORKFLOW_NAME, 5050, "COMPLETED", "FAILURE", "merge_group"),
          ],
        }),
        // #107: null workflowRun + mismatched commit oid -> IGNORE cleanly
        makePrNode({
          number: 107,
          oid: "1".repeat(40),
          commitOid: "2".repeat(40),
          suites: [
            makeSuite(PR_REDLINE_WORKFLOW_NAME, null, "QUEUED", null),
            makeSuite(PR_REDLINE_WORKFLOW_NAME, 5060, "COMPLETED", "FAILURE"),
          ],
        }),
        // #108: duplicate runId 5001 -> deduplicated
        makePrNode({
          number: 108,
          oid: "a".repeat(40),
          suites: [
            makeSuite(PR_REDLINE_WORKFLOW_NAME, 5001, "COMPLETED", "FAILURE"),
          ],
        }),
      ];

      // Pure selector check
      const selected = selectFailedRedlineRuns([...page1Nodes, ...page2Nodes]);
      assert.deepEqual(
        selected.map((c) => ({ prNumber: c.prNumber, runId: c.runId, isDraft: c.isDraft })),
        [
          { prNumber: 101, runId: 5001, isDraft: false },
          { prNumber: 102, runId: 5011, isDraft: true },
        ],
      );

      // CLI flag validation
      assert.equal(parseCliArgs(["prepare", "--version", "0.5.14", "--dispatch-dry-run", "--no-rerun-blocked"]).opts.noRerunBlocked, true);
      assert.throws(() => parseCliArgs(["plan", "--no-rerun-blocked"]), /not allowed for subcommand "plan"/);

      const makePrepareRunner = ({
        freezeVal = "Cutting Zan 0.5.14 hosts",
        pages = [page1Nodes, page2Nodes],
        failRunIds = new Set(),
        ghCalls = [],
      } = {}) => (cmd, args, opts) => {
        if (cmd === process.execPath) return execFileSync(cmd, args, { encoding: "utf8", ...opts });
        ghCalls.push(args);
        if (args[0] === "api" && args[1].includes("contents/engine-manifest.json")) {
          return encodeContentsManifest({ appVersion: "0.5.14" });
        }
        if (args[0] === "api" && args[1].includes("/workflows/release.yml/runs?status=")) {
          return JSON.stringify({ workflow_runs: [] });
        }
        if (args[0] === "variable" && args[1] === "get") return `${freezeVal}\n`;
        if (args[0] === "api" && args[1] === "graphql") {
          const cursorArg = args.find((a) => a.startsWith("cursor="));
          const pageIdx = cursorArg ? Number(cursorArg.slice("cursor=p".length)) : 0;
          const hasNextPage = pageIdx + 1 < pages.length;
          return JSON.stringify({
            data: {
              repository: {
                pullRequests: {
                  pageInfo: { hasNextPage, endCursor: hasNextPage ? `p${pageIdx + 1}` : null },
                  nodes: pages[pageIdx] || [],
                },
              },
            },
          });
        }
        if (args[0] === "run" && args[1] === "rerun") {
          const id = Number(args[2]);
          if (failRunIds.has(id)) throw new Error(`HTTP 500 rerunning ${id}`);
          return "";
        }
        return "";
      };

      // Case 1: unfreeze succeeds + 5001 rerun fails -> 5011 STILL reruns, warning printed, release.yml dispatched
      const callsPartial = [];
      const logsPartial = [];
      await main(
        ["prepare", "--repo", fx.repo, "--version", "0.5.14", "--dispatch-dry-run"],
        {
          run: makePrepareRunner({ failRunIds: new Set([5001]), ghCalls: callsPartial }),
          log: (s) => logsPartial.push(s),
        },
      );
      const rerunCallsPartial = callsPartial.filter((a) => a[0] === "run" && a[1] === "rerun");
      assert.deepEqual(rerunCallsPartial, [
        ["run", "rerun", "5001", "--repo", "AFK-surf/zan"],
        ["run", "rerun", "5011", "--repo", "AFK-surf/zan"],
      ]);
      const outPartial = logsPartial.join("\n");
      assert.match(outPartial, /Unfreeze redline rerun: triggered 1\/2 "PR Red-Line & Patch Budget Gate" run\(s\): PR #102 \(run 5011\)/);
      assert.match(outPartial, /WARNING: failed to rerun "PR Red-Line & Patch Budget Gate" for PR #101 \(run 5001\): HTTP 500 rerunning 5001/);
      assert.ok(callsPartial.some((a) => a[0] === "workflow" && a[1] === "run"));

      // Case 2: --dry-run discovers candidates but makes 0 write calls (no delete, no rerun, no dispatch)
      const callsDry = [];
      const logsDry = [];
      await main(
        ["prepare", "--repo", fx.repo, "--version", "0.5.14", "--dispatch-dry-run", "--dry-run"],
        {
          run: makePrepareRunner({ ghCalls: callsDry }),
          log: (s) => logsDry.push(s),
        },
      );
      assert.equal(callsDry.some((a) => a[0] === "run" && a[1] === "rerun"), false);
      assert.equal(callsDry.some((a) => a[0] === "variable" && a[1] === "delete"), false);
      assert.equal(callsDry.some((a) => a[0] === "workflow" && a[1] === "run"), false);
      assert.match(logsDry.join("\n"), /Unfreeze redline rerun \(dry-run\): would rerun 2 "PR Red-Line & Patch Budget Gate" run\(s\): PR #101 \(run 5001\), PR #102 \(run 5011\)/);

      // Case 3: --no-rerun-blocked skips GraphQL discovery and rerun calls completely
      const callsSkip = [];
      const resSkip = await runPrepare(
        { repo: fx.repo, version: "0.5.14", dispatchDryRun: true, noRerunBlocked: true },
        { run: makePrepareRunner({ ghCalls: callsSkip }) },
      );
      assert.equal(resSkip.freezeCleared, true);
      assert.equal(resSkip.dryRunDispatched, true);
      assert.equal(resSkip.rerunBlocked.skipped, true);
      assert.equal(callsSkip.some((a) => a[0] === "api" && a[1] === "graphql"), false);
      assert.equal(callsSkip.some((a) => a[0] === "run" && a[1] === "rerun"), false);

      // Case 4: no failed redline PRs -> 0 write calls (gh run rerun never called)
      const callsZero = [];
      const resZero = rerunFreezeBlockedRedlines(
        { repo: fx.repo, repoSlug: "AFK-surf/zan", dryRun: false },
        { run: makePrepareRunner({ pages: [[page1Nodes[2], page1Nodes[3], page2Nodes[0]]], ghCalls: callsZero }) },
      );
      assert.deepEqual(resZero.candidates, []);
      assert.deepEqual(resZero.triggered, []);
      assert.deepEqual(resZero.failed, []);
      assert.equal(callsZero.filter((a) => a[0] === "api" && a[1] === "graphql").length, 1);
      assert.equal(callsZero.some((a) => a[0] === "run" && a[1] === "rerun"), false);
    } finally {
      fx.cleanup();
    }
  });
});

describe("release-cut publish", () => {
  function makePublishRunner({
    workflowPath = ".github/workflows/release.yml",
    headRepo = "AFK-surf/zan",
    attempt = 2,
    artifactAttempt = 2,
    includeUpdaterJob = true,
    includePublishJob = true,
    publishConclusion = "skipped",
    macNotarized = true,
    signed = true,
    tagExists = false,
    revokeFails = false,
    ghCalls = [],
    gcloudCalls = [],
  } = {}) {
    const macSteps = [
      "Import AFK Developer ID signing keychain",
      "Build and sign Zan.app",
      "Notarize Zan.app",
      "Staple Zan.app and build Zan.dmg",
      "Notarize Zan.dmg",
      "Staple and verify Zan.dmg",
    ].map((name) => ({ name, conclusion: "success" }));
    return (cmd, args) => {
      if (cmd === "gh") {
        ghCalls.push(args);
        if (args[0] === "api" && args[1].endsWith("/runs/999001")) {
          return JSON.stringify({
            id: 999001, path: workflowPath,
            ...(attempt !== null ? { run_attempt: attempt } : {}),
            ...(headRepo ? { head_repository: { full_name: headRepo } } : {}),
            head_branch: "main", head_sha: "abcdef1234567890abcdef1234567890abcdef12",
            event: "workflow_dispatch", status: "completed", conclusion: "success",
          });
        }
        if (args[0] === "api" && args[1].includes(`/runs/999001/attempts/${attempt}/jobs`)) {
          return JSON.stringify({
            jobs: [
              ...(includeUpdaterJob ? [{ name: "Test Pion Updater & R2 Proxy", conclusion: "success", steps: [] }] : []),
              {
                name: "macOS arm64 (Native GPU UI + DMG + AFK Signing)",
                conclusion: "success",
                steps: macNotarized ? macSteps : macSteps.slice(4),
              },
              {
                name: "Windows x64 (Native GPU UI + Installer + Portable Zip)",
                conclusion: "success",
                steps: signed ? [{ name: "Verify Authenticode signatures of Setup.exe and the installed files", conclusion: "success" }] : [],
              },
              ...(includePublishJob ? [{ name: "Tag & Publish R2 Incremental Feed", conclusion: publishConclusion, steps: [] }] : []),
            ],
          });
        }
        if (args[0] === "api" && args[1].includes("/runs/999001/artifacts")) {
          return JSON.stringify({
            artifacts: [
              { name: `zan-release-darwin-arm64-attempt-${artifactAttempt}`, size_in_bytes: 150000000, digest: `sha256:${SHA_MAC_2}`, expired: false },
              { name: `zan-release-win32-x64-attempt-${artifactAttempt}`, size_in_bytes: 200000000, digest: `sha256:${SHA_WIN_2}`, expired: false },
            ],
          });
        }
        if (args[0] === "api" && args[1].includes("contents/engine-manifest.json")) {
          return encodeContentsManifest({ appVersion: "0.5.14" });
        }
        if (args[0] === "api" && args[1].includes("/git/ref/tags/v0.5.14")) {
          if (tagExists) {
            return JSON.stringify({
              ref: "refs/tags/v0.5.14",
              object: { sha: tagExists === "same" ? "abcdef1234567890abcdef1234567890abcdef12" : "9999999999999999999999999999999999999999" },
            });
          }
          const err = new Error("HTTP 404: Not Found");
          err.stderr = "Not Found";
          throw err;
        }
        return "";
      }
      if (cmd === "gcloud") {
        gcloudCalls.push(args);
        if (args[0] === "config" && args[1] === "list") return JSON.stringify({ core: { account: "operator@example.com" }, auth: {} });
        if (args[0] === "auth" && args[1] === "list") return JSON.stringify([{ account: "operator@example.com", status: "ACTIVE" }]);
        if (args[0] === "auth" && args[1] === "print-access-token") return "ya29.mock-access-token\n";
        if (args[0] === "auth" && args[1] === "revoke" && revokeFails) throw new Error("revoke network error");
        return "";
      }
      throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
    };
  }

  it("rejects --dry-run --confirm-publish with zero external runner calls", async () => {
    let calls = 0;
    const run = () => { calls++; return ""; };
    await assert.rejects(
      () => main(["publish", "--run-id", "999001", "--dry-run", "--confirm-publish"], { run }),
      /not allowed for subcommand "publish"/,
    );
    await assert.rejects(
      () => runPublish({ runId: "999001", dryRun: true, confirmPublish: true }, { run }),
      /does not accept --dry-run/,
    );
    assert.equal(calls, 0);
  });

  it("rejects wrong workflow path, missing head_repository/run_attempt, missing updater/Mac steps/publish job, and existing tag", async () => {
    await assert.rejects(
      () => runPublish({ runId: "999001", githubRepo: "AFK-surf/zan" }, { run: makePublishRunner({ workflowPath: ".github/workflows/ci.yml" }) }),
      /workflow path/,
    );
    await assert.rejects(
      () => runPublish({ runId: "999001", githubRepo: "AFK-surf/zan" }, { run: makePublishRunner({ headRepo: "" }) }),
      /head_repository/,
    );
    await assert.rejects(
      () => runPublish({ runId: "999001", githubRepo: "AFK-surf/zan" }, { run: makePublishRunner({ attempt: null }) }),
      /invalid run_attempt/,
    );
    await assert.rejects(
      () => runPublish({ runId: "999001", githubRepo: "AFK-surf/zan" }, { run: makePublishRunner({ includeUpdaterJob: false }) }),
      /Test Pion Updater & R2 Proxy/,
    );
    await assert.rejects(
      () => runPublish({ runId: "999001", githubRepo: "AFK-surf/zan" }, { run: makePublishRunner({ macNotarized: false }) }),
      /Import AFK Developer ID signing keychain/,
    );
    await assert.rejects(
      () => runPublish({ runId: "999001", githubRepo: "AFK-surf/zan" }, { run: makePublishRunner({ attempt: 2, artifactAttempt: 1 }) }),
      /zan-release-darwin-arm64-attempt-2/,
    );
    await assert.rejects(
      () => runPublish({ runId: "999001", githubRepo: "AFK-surf/zan" }, { run: makePublishRunner({ includePublishJob: false }) }),
      /Tag & Publish R2 Incremental Feed/,
    );
    await assert.rejects(
      () => runPublish({ runId: "999001", githubRepo: "AFK-surf/zan" }, { run: makePublishRunner({ tagExists: true }) }),
      /tag v0\.5\.14 already exists.*conflicts/,
    );
    await assert.rejects(
      () => runPublish({ runId: "999001", githubRepo: "AFK-surf/zan" }, { run: makePublishRunner({ tagExists: "same" }) }),
      /same commit.*recover/,
    );
  });

  it("returns verificationScope:metadata_only, dispatched:true, published:false, revokes single account, and preserves dispatched on revoke error", async () => {
    const ghCalls = [];
    const gcloudCalls = [];
    const res = await runPublish(
      { runId: "999001", githubRepo: "AFK-surf/zan", confirmPublish: true, revokeGcloud: true },
      { run: makePublishRunner({ ghCalls, gcloudCalls }) },
    );
    assert.equal(res.verificationScope, "metadata_only");
    assert.equal(res.dispatched, true);
    assert.equal(res.published, false);
    assert.equal(res.gcloudRevoked, true);
    assert.equal(res.revokedAccount, "operator@example.com");
    assert.ok(gcloudCalls.some((a) => a[0] === "auth" && a[1] === "revoke" && a[2] === "operator@example.com"));
    assert.equal(gcloudCalls.some((a) => a.includes("--all")), false);

    // Revoke failure after dispatch must preserve dispatched: true and surface revokeError
    const resRevokeErr = await runPublish(
      { runId: "999001", githubRepo: "AFK-surf/zan", confirmPublish: true, revokeGcloud: true },
      { run: makePublishRunner({ revokeFails: true }) },
    );
    assert.equal(resRevokeErr.dispatched, true);
    assert.equal(resRevokeErr.published, false);
    assert.equal(resRevokeErr.gcloudRevoked, false);
    assert.equal(resRevokeErr.revokeError, "revoke network error");
  });

  it("--rollout-percent reaches the publishing dispatch only when it is not the default 100, and rejects values outside 1-100", async () => {
    const dispatchOf = async (extra) => {
      const ghCalls = [];
      const res = await runPublish({ runId: "999001", githubRepo: "AFK-surf/zan", confirmPublish: true, ...extra }, { run: makePublishRunner({ ghCalls }) });
      return { res, dispatch: ghCalls.find((a) => a[0] === "workflow" && a[1] === "run") };
    };
    const staged = await dispatchOf({ rolloutPercent: "10" });
    assert.equal(staged.res.rolloutPercent, 10);
    assert.ok(staged.dispatch.join(" ").includes("-f rollout_percent=10"));
    for (const extra of [{}, { rolloutPercent: "100" }]) {
      const full = await dispatchOf(extra);
      assert.equal(full.res.rolloutPercent, 100);
      assert.equal(full.dispatch.some((a) => a.startsWith("rollout_percent=")), false);
    }
    assert.equal(parseCliArgs(["publish", "--run-id", "999001", "--rollout-percent", "25"]).opts.rolloutPercent, "25");
    for (const bad of ["0", "101", "-5", "1.5", "abc", ""]) {
      let calls = 0;
      await assert.rejects(
        () => runPublish({ runId: "999001", githubRepo: "AFK-surf/zan", confirmPublish: true, rolloutPercent: bad }, { run: () => { calls++; return ""; } }),
        /Invalid rolloutPercent/,
      );
      assert.equal(calls, 0, "nothing is read or dispatched for a bad value");
    }
  });
});

describe("release-cut --gn-profile and --deadline-minutes", () => {
  const testPioncTmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-release-cut-profile-pionc-"));
  const testPioncBin = path.join(testPioncTmp, process.platform === "win32" ? "pionc.exe" : "pionc2");
  fs.writeFileSync(testPioncBin, "#!/bin/sh\nexit 0\n", { mode: 0o755 });
  after(() => fs.rmSync(testPioncTmp, { recursive: true, force: true }));
  const validEnv = { CLOUDFLARE_ACCOUNT_ID: "acct-test", ZAN_ENGINE_CF_API_TOKEN: "tok-test", PIONC: testPioncBin };
  const plentyDisk = () => 80 * 1024 ** 3;

  it("plan --gn-profile release detects profile drift and rejects unsupported profile", async () => {
    const fx = createFixtureRepo({ driftMode: "none" });
    try {
      const run = (cmd, args) => {
        if (cmd === "gh" && args[0] === "api" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "issue" && args[1] === "list") return "[]";
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      };

      const res = await runPlan({ repo: fx.repo, gnProfile: "release" }, { run });
      assert.equal(res.channel, "Full-Host");
      assert.deepEqual(res.driftedPlatforms, ["darwin-arm64", "win32-x64"]);
      for (const p of ["darwin-arm64", "win32-x64"]) {
        assert.equal(res.platforms[p].status, "drift");
        assert.equal(res.platforms[p].drift[0], "gnProfile default -> release");
      }

      assert.throws(() => parseCliArgs(["plan", "--gn-profile", "bogus"]), /Unsupported --gn-profile/);
      assert.throws(() => parseCliArgs(["cut-hosts", "--version", "0.5.14", "--gn-profile="]), /Unsupported --gn-profile/);
      assert.throws(() => parseCliArgs(["cut-hosts", "--version", "0.5.14", "--deadline-minutes", "0"]), /Invalid --deadline-minutes/);
      assert.throws(() => parseCliArgs(["cut-hosts", "--version", "0.5.14", "--deadline-minutes", "-3"]), /Invalid --deadline-minutes/);
      const parsed = parseCliArgs(["cut-hosts", "--version", "0.5.14", "--gn-profile", "release", "--deadline-minutes", "58"]);
      assert.equal(parsed.opts.gnProfile, "release");
      assert.equal(parsed.opts.deadlineMinutes, 58);
    } finally {
      fx.cleanup();
    }
  });

  it("cut-hosts forwards --gn-profile release and --deadline-minutes, and never reuses a default snippet under release", async () => {
    const fx = createFixtureRepo({ driftMode: "none" });
    try {
      writeFile(fx.repo, "engine/gn/profiles/release.gn", "is_official_build = true\nsymbol_level = 1\n");
      const winCfgPath = path.join(fx.repo, "engine", "gcp", "win-release.json");
      const winCfg = JSON.parse(fs.readFileSync(winCfgPath, "utf8"));
      winCfg.releaseSnapshot = "zan-linux-win-m159-release-warm-test";
      fs.writeFileSync(winCfgPath, JSON.stringify(winCfg, null, 2));
      git(fx.repo, ["add", "engine/gn/profiles/release.gn", "engine/gcp/win-release.json"]);
      git(fx.repo, ["commit", "-q", "-m", "feat(engine): add release profile"]);
      fx.headSha = git(fx.repo, ["rev-parse", "HEAD"]);
      git(fx.repo, ["update-ref", "refs/remotes/origin/main", fx.headSha]);

      const outDir = path.join(fx.tmp, "out-release-profile");
      fs.mkdirSync(outDir, { recursive: true });

      // Seed a promoted `default` Mac snippet for 0.5.14; requesting `--gn-profile release` must NOT reuse it.
      const staleDefaultMac = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC);
      fs.writeFileSync(path.join(outDir, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(staleDefaultMac, null, 2));

      const macArgsSeen = [];
      const winArgsSeen = [];
      const uploaded = new Map();

      const run = (cmd, args, opts) => {
        if (cmd === "git") {
          if (args.includes("ls-remote")) return `${fx.headSha}\trefs/heads/main\n`;
          return execFileSync(cmd, args, { encoding: "utf8", ...opts, env: { ...process.env, ...opts?.env, PATH: process.env.PATH } });
        }
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
        if (cmd === "gh" && args[0] === "variable") return "";
        if (cmd === "gcloud" && args[0] === "config" && args[1] === "list") {
          return JSON.stringify({ core: { account: "operator@example.com" }, auth: {} });
        }
        if (cmd === "gcloud" && args[0] === "auth" && args[1] === "list") {
          return JSON.stringify([{ account: "operator@example.com", status: "ACTIVE" }]);
        }
        if (cmd === "gcloud" && args[0] === "auth" && args[1] === "print-access-token") {
          return "ya29.mock-access-token\n";
        }
        if (cmd === "gcloud" && args[0] === "compute" && args[2] === "list") return "";
        if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
          macArgsSeen.push(args);
          const manifestOut = args[args.indexOf("--manifest-out") + 1];
          const snip = {
            ...makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC),
            build: recordFor(fx.repo, fx.headSha, "darwin-arm64", SHA_MAC_2, "receipt", "release"),
          };
          fs.writeFileSync(manifestOut, JSON.stringify(snip));
          return "";
        }
        if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
          for (let i = 0; i < args.length; i++) {
            if (args[i] === "--file" && args[i + 1]) {
              const r2Key = args[i + 1].slice(args[i + 1].lastIndexOf(":") + 1);
              uploaded.set(`https://engine.zan.bz/${r2Key}`, 123456);
            }
          }
          return "[]";
        }
        if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
          winArgsSeen.push(args);
          const stageDir = args[args.indexOf("--out-dir") + 1];
          const snip = {
            ...makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN),
            build: recordFor(fx.repo, fx.headSha, "win32-x64", SHA_WIN_2, "receipt", "release"),
          };
          uploaded.set(`https://engine.zan.bz/${snip.url}`, snip.size);
          fs.writeFileSync(path.join(stageDir, "win32-x64.manifest.json"), JSON.stringify(snip));
          return "";
        }
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      };

      const fetchImpl = async (url) => {
        if (!uploaded.has(url)) return { status: 404, body: { cancel: async () => {} } };
        return {
          status: 200,
          headers: { get: (k) => (k.toLowerCase() === "content-length" ? String(uploaded.get(url)) : null) },
          body: { cancel: async () => {} },
        };
      };

      const res = await runCutHosts(
        { repo: fx.repo, version: "0.5.14", outDir, gnProfile: "release", deadlineMinutes: 58 },
        { run, getFreeBytes: plentyDisk, fetchImpl, env: validEnv, nowSec: () => 1700000900 },
      );

      assert.equal(macArgsSeen.length, 1, "must rebuild darwin-arm64 instead of reusing default snippet");
      assert.equal(winArgsSeen.length, 1);
      assert.ok(macArgsSeen[0].includes("--gn-profile") && macArgsSeen[0][macArgsSeen[0].indexOf("--gn-profile") + 1] === "release");
      assert.ok(winArgsSeen[0].includes("--gn-profile") && winArgsSeen[0][winArgsSeen[0].indexOf("--gn-profile") + 1] === "release");
      assert.ok(winArgsSeen[0].includes("--deadline-minutes") && winArgsSeen[0][winArgsSeen[0].indexOf("--deadline-minutes") + 1] === "58");
      assert.equal(res.artifacts["darwin-arm64"].reused, false);
      assert.equal(res.artifacts["darwin-arm64"].snippet.build.gnProfile, "release");
      assert.equal(res.artifacts["win32-x64"].snippet.build.gnProfile, "release");
    } finally {
      fx.cleanup();
    }
  });

  it("preserves per-platform recorded gnProfile when --gn-profile is omitted, allows explicit downgrade, rejects unset releaseSnapshot before gcloud, and guards prepare against silent downgrade", async () => {
    const fx = createFixtureRepo({ driftMode: "none" });
    try {
      // Create a mixed manifest: darwin-arm64=release, win32-x64=default, then add an engine drift commit.
      writeFile(fx.repo, "engine/gn/profiles/release.gn", "is_official_build = true\nsymbol_level = 1\n");
      git(fx.repo, ["add", "engine/gn/profiles/release.gn"]);
      git(fx.repo, ["commit", "-q", "-m", "feat(engine): add release profile"]);
      const pinSha = git(fx.repo, ["rev-parse", "HEAD"]);

      const mPath = path.join(fx.repo, "engine-manifest.json");
      const m = JSON.parse(fs.readFileSync(mPath, "utf8"));
      m.artifacts["darwin-arm64"].build = recordFor(fx.repo, pinSha, "darwin-arm64", SHA_MAC_1, "receipt", "release");
      m.artifacts["win32-x64"].build = recordFor(fx.repo, pinSha, "win32-x64", SHA_WIN_1, "receipt", "default");
      fs.writeFileSync(mPath, JSON.stringify(m, null, 2));
      git(fx.repo, ["add", "engine-manifest.json"]);
      git(fx.repo, ["commit", "-q", "-m", "chore(release): pin mixed mac=release win=default"]);

      writeFile(fx.repo, "engine/overlay/chrome/browser/ui/zan/stub.cc", "// v3 engine drift\n");
      git(fx.repo, ["add", "engine/overlay/chrome/browser/ui/zan/stub.cc"]);
      git(fx.repo, ["commit", "-q", "-m", "fix(engine): overlay drift"]);
      fx.headSha = git(fx.repo, ["rev-parse", "HEAD"]);
      git(fx.repo, ["update-ref", "refs/remotes/origin/main", fx.headSha]);

      // 1) plan without --gn-profile reports each platform's recorded profile with no gnProfile drift entry.
      const planRes = await runPlan(
        { repo: fx.repo },
        { run: (cmd, args) => (cmd === "gh" && args[1] === "graphql" ? graphqlPrsResponse([]) : cmd === "gh" && args[0] === "issue" ? "[]" : "") },
      );
      assert.equal(planRes.platforms["darwin-arm64"].gnProfile, "release");
      assert.equal(planRes.platforms["win32-x64"].gnProfile, "default");
      assert.equal(planRes.platforms["darwin-arm64"].drift.some((d) => d.startsWith("gnProfile ")), false);
      assert.equal(planRes.platforms["win32-x64"].drift.some((d) => d.startsWith("gnProfile ")), false);

      // 2) plan with explicit --gn-profile default surfaces gnProfile release -> default drift on darwin-arm64.
      const downgradePlan = await runPlan(
        { repo: fx.repo, gnProfile: "default" },
        { run: (cmd, args) => (cmd === "gh" && args[1] === "graphql" ? graphqlPrsResponse([]) : cmd === "gh" && args[0] === "issue" ? "[]" : "") },
      );
      assert.equal(downgradePlan.platforms["darwin-arm64"].drift[0], "gnProfile release -> default");
      assert.equal(downgradePlan.platforms["darwin-arm64"].gnProfile, "default");
      assert.equal(downgradePlan.platforms["win32-x64"].drift.some((d) => d.startsWith("gnProfile ")), false);

      // 3) cut-hosts rejects --win-save-snapshot / --win-cold-from-default-snapshot and fails before gcloud when win releaseSnapshot is unset.
      assert.equal(parseCliArgs(["cut-hosts", "--version", "0.5.14"]).opts.gnProfile, undefined);
      assert.throws(() => parseCliArgs(["cut-hosts", "--version", "0.5.14", "--win-save-snapshot", "x"]), /not allowed/);
      assert.throws(() => parseCliArgs(["cut-hosts", "--version", "0.5.14", "--win-cold-from-default-snapshot"]), /not allowed/);

      let gcloudCallsOnMissingSnap = 0;
      await assert.rejects(
        () =>
          runCutHosts(
            { repo: fx.repo, version: "0.5.14", platform: "win32-x64", gnProfile: "release", outDir: path.join(fx.tmp, "out-no-snap") },
            {
              run: (cmd, args, opts) => {
                if (cmd === "git") {
                  if (args.includes("ls-remote")) return `${fx.headSha}\trefs/heads/main\n`;
                  return execFileSync(cmd, args, { encoding: "utf8", ...opts, env: { ...process.env, ...opts?.env, PATH: process.env.PATH } });
                }
                if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
                if (cmd === "gcloud") {
                  gcloudCallsOnMissingSnap++;
                  throw new Error("gcloud must not be called when releaseSnapshot is unset");
                }
                return "";
              },
              getFreeBytes: plentyDisk,
              env: validEnv,
            },
          ),
        /releaseSnapshot.*unset/,
      );
      assert.equal(gcloudCallsOnMissingSnap, 0);

      // 4) cut-hosts without --gn-profile on mixed manifest keeps mac=release and win=default.
      const macArgs = [];
      const winArgs = [];
      const uploaded = new Map();
      const makeRunner = (macProfileExpected, winProfileExpected) => (cmd, args, opts) => {
        if (cmd === "git") {
          if (args.includes("ls-remote")) return `${fx.headSha}\trefs/heads/main\n`;
          return execFileSync(cmd, args, { encoding: "utf8", ...opts, env: { ...process.env, ...opts?.env, PATH: process.env.PATH } });
        }
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) return "";
        if (cmd === "gh" && args[0] === "variable") return "";
        if (cmd === "gcloud" && args[0] === "config" && args[1] === "list") return JSON.stringify({ core: { account: "operator@example.com" }, auth: {} });
        if (cmd === "gcloud" && args[0] === "auth" && args[1] === "list") return JSON.stringify([{ account: "operator@example.com", status: "ACTIVE" }]);
        if (cmd === "gcloud" && args[0] === "auth" && args[1] === "print-access-token") return "ya29.mock-access-token\n";
        if (cmd === "gcloud" && args[0] === "compute" && args[2] === "list") return "";
        if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
          macArgs.push(args);
          const manifestOut = args[args.indexOf("--manifest-out") + 1];
          const snip = {
            ...makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC),
            build: recordFor(fx.repo, fx.headSha, "darwin-arm64", SHA_MAC_2, "receipt", macProfileExpected),
          };
          fs.writeFileSync(manifestOut, JSON.stringify(snip));
          return "";
        }
        if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
          for (let i = 0; i < args.length; i++) {
            if (args[i] === "--file" && args[i + 1]) {
              const r2Key = args[i + 1].slice(args[i + 1].lastIndexOf(":") + 1);
              uploaded.set(`https://engine.zan.bz/${r2Key}`, 123456);
            }
          }
          return "[]";
        }
        if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
          winArgs.push(args);
          const stageDir = args[args.indexOf("--out-dir") + 1];
          const snip = {
            ...makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN),
            build: recordFor(fx.repo, fx.headSha, "win32-x64", SHA_WIN_2, "receipt", winProfileExpected),
          };
          uploaded.set(`https://engine.zan.bz/${snip.url}`, snip.size);
          fs.writeFileSync(path.join(stageDir, "win32-x64.manifest.json"), JSON.stringify(snip));
          return "";
        }
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      };
      const fetchImpl = async (url) => {
        if (!uploaded.has(url)) return { status: 404, body: { cancel: async () => {} } };
        return { status: 200, headers: { get: (k) => (k.toLowerCase() === "content-length" ? String(uploaded.get(url)) : null) }, body: { cancel: async () => {} } };
      };

      await runCutHosts(
        { repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out-mixed") },
        { run: makeRunner("release", "default"), getFreeBytes: plentyDisk, fetchImpl, env: validEnv, nowSec: () => 1700000950 },
      );
      assert.equal(macArgs.length, 1);
      assert.equal(winArgs.length, 1);
      assert.ok(macArgs[0].includes("--gn-profile") && macArgs[0][macArgs[0].indexOf("--gn-profile") + 1] === "release");
      assert.equal(winArgs[0].includes("--gn-profile"), false, "win recorded as default must not pass --gn-profile");

      // 5) Explicit downgrade --gn-profile default --platform darwin-arm64 runs Mac without --gn-profile.
      macArgs.length = 0;
      uploaded.clear();
      await runCutHosts(
        { repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", gnProfile: "default", outDir: path.join(fx.tmp, "out-downgrade") },
        { run: makeRunner("default", "default"), getFreeBytes: plentyDisk, fetchImpl, env: validEnv, nowSec: () => 1700000951 },
      );
      assert.equal(macArgs.length, 1);
      assert.equal(macArgs[0].includes("--gn-profile"), false);

      // 6) prepare --update-manifest rejects release -> default downgrade snippet, and accepts default -> release upgrade snippet.
      const prepDirDown = path.join(fx.tmp, "prep-down");
      fs.mkdirSync(prepDirDown, { recursive: true });
      const macDefaultSnip = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC);
      fs.writeFileSync(path.join(prepDirDown, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(macDefaultSnip, null, 2));
      await assert.rejects(
        () => runPrepare({ repo: fx.repo, version: "0.5.14", manifestDir: prepDirDown, updateManifest: true, dryRun: true }, { run: () => "" }),
        /Refusing to downgrade darwin-arm64 gnProfile \(release -> default\)/,
      );

      const prepDirUp = path.join(fx.tmp, "prep-up");
      fs.mkdirSync(prepDirUp, { recursive: true });
      const macReleaseSnip = {
        ...makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC),
        build: recordFor(fx.repo, fx.headSha, "darwin-arm64", SHA_MAC_2, "receipt", "release"),
      };
      const winReleaseSnip = {
        ...makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN),
        build: recordFor(fx.repo, fx.headSha, "win32-x64", SHA_WIN_2, "receipt", "release"),
      };
      fs.writeFileSync(path.join(prepDirUp, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(macReleaseSnip, null, 2));
      fs.writeFileSync(path.join(prepDirUp, "0.5.14-win32-x64.manifest.json"), JSON.stringify(winReleaseSnip, null, 2));
      const prepUpRes = await runPrepare(
        { repo: fx.repo, version: "0.5.14", manifestDir: prepDirUp, updateManifest: true, dryRun: true },
        { run: prepareStubRun(fx.headSha) },
      );
      assert.equal(prepUpRes.mode, "Full-Host");
      assert.deepEqual(prepUpRes.updatedPlatforms, ["darwin-arm64", "win32-x64"]);
    } finally {
      fx.cleanup();
    }
  });
});

describe("release-cut prepare --defer-host", () => {
  it("allows staggered single-platform host release when --defer-host is passed and passes check-changelog-drift --manifest", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const prevWinArtifact = JSON.parse(fs.readFileSync(path.join(fx.repo, "engine-manifest.json"), "utf8")).artifacts["win32-x64"];
      const manifestDir = path.join(fx.tmp, "staggered-manifests");
      fs.mkdirSync(manifestDir, { recursive: true });
      const macSnip = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC);
      fs.writeFileSync(path.join(manifestDir, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(macSnip, null, 2));

      // 1) Without --defer-host, Win drift is still rejected.
      await assert.rejects(
        () => runPrepare({ repo: fx.repo, version: "0.5.14", manifestDir, updateManifest: true, dryRun: true }, { run: prepareStubRun(fx.headSha) }),
        /win32-x64\.engineDrift/,
      );

      // 2) With --defer-host win32-x64, prepare succeeds, bumps engineVersion, and preserves Win artifact/build untouched.
      const res = await runPrepare(
        { repo: fx.repo, version: "0.5.14", manifestDir, updateManifest: true, deferHost: "win32-x64" },
        { run: prepareStubRun(fx.headSha) },
      );
      assert.equal(res.mode, "Full-Host");
      assert.equal(res.manifestUpdated, true);
      assert.deepEqual(res.updatedPlatforms, ["darwin-arm64"]);
      assert.equal(res.deferredHosts.length, 1);
      assert.equal(res.deferredHosts[0].platform, "win32-x64");
      assert.equal(res.deferredHosts[0].zanCommit, prevWinArtifact.build.zanCommit);
      assert.equal(res.deferredHosts[0].gnProfile, "default");
      assert.ok(res.deferredHosts[0].driftFiles.includes("engine/overlay/chrome/browser/ui/zan/stub.cc"));

      const updatedManifest = JSON.parse(fs.readFileSync(path.join(fx.repo, "engine-manifest.json"), "utf8"));
      assert.equal(updatedManifest.engineVersion, `0.5.14-m${CHROMIUM_VERSION}`);
      assert.deepEqual(updatedManifest.artifacts["win32-x64"], prevWinArtifact);
      assert.equal(updatedManifest.artifacts["darwin-arm64"].sha256, SHA_MAC_2);

      // 3) Mixed manifest (top-level engineVersion 0.5.14-m..., win32-x64 url still 0.5.13-m...) passes real check-changelog-drift.mjs --manifest when CHANGELOG lists Win post-cut commit.
      writeFile(
        fx.repo,
        "CHANGELOG.md",
        "# Changelog\n\n## [0.5.14] - 2026-12-21\n\n### UI\n- Polish sidebar spacing (#960)\n\n### Engine\n- Rebuilt macOS host (#961)\n\n#### Post-cut engine commits (`win32-x64` only)\n- fix(engine): update overlay (#961)\n",
      );
      const clScript = path.join(path.dirname(new URL(import.meta.url).pathname), "check-changelog-drift.mjs");
      const out = execFileSync(
        process.execPath,
        [clScript, "--repo", fx.repo, "--version", "0.5.14", "--manifest", path.join(fx.repo, "engine-manifest.json")],
        { encoding: "utf8" },
      );
      assert.match(out, /Changelog drift gate PASS:.*unbuilt_engine_commits=1, violations=0/);
    } finally {
      fx.cleanup();
    }
  });

  it("enforces fail-closed guards for --defer-host (contradictory snippet, empty updates, missing --update-manifest, invalid record)", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      // Invalid platform & missing --update-manifest
      assert.throws(() => parseCliArgs(["prepare", "--version", "0.5.14", "--defer-host", "linux-x64"]), /Invalid --defer-host/);
      await assert.rejects(
        () => runPrepare({ repo: fx.repo, version: "0.5.14", deferHost: "win32-x64" }, { run: () => "" }),
        /--defer-host requires --update-manifest/,
      );

      // Empty manifestDir (no other platform updated) -> rejected.
      const emptyDir = path.join(fx.tmp, "empty-manifests");
      fs.mkdirSync(emptyDir, { recursive: true });
      await assert.rejects(
        () => runPrepare({ repo: fx.repo, version: "0.5.14", manifestDir: emptyDir, updateManifest: true, deferHost: "win32-x64", dryRun: true }, { run: () => "" }),
        /at least one other platform must have a new host snippet/,
      );

      // Deferred platform has a snippet -> contradictory -> rejected.
      const bothDir = path.join(fx.tmp, "both-manifests");
      fs.mkdirSync(bothDir, { recursive: true });
      fs.writeFileSync(path.join(bothDir, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC)));
      fs.writeFileSync(path.join(bothDir, "0.5.14-win32-x64.manifest.json"), JSON.stringify(makeSnippet(fx.repo, fx.headSha, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN)));
      await assert.rejects(
        () => runPrepare({ repo: fx.repo, version: "0.5.14", manifestDir: bothDir, updateManifest: true, deferHost: "win32-x64", dryRun: true }, { run: () => "" }),
        /cannot both update and defer win32-x64/,
      );

      // Deferred platform has corrupted/invalid build record -> rejected (checkRecord still enforced).
      const macOnlyDir = path.join(fx.tmp, "mac-only");
      fs.mkdirSync(macOnlyDir, { recursive: true });
      fs.writeFileSync(path.join(macOnlyDir, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC)));

      // 1) Updated platform snippet has identical sha256 as HEAD -> rejected.
      const sameShaDir = path.join(fx.tmp, "same-sha");
      fs.mkdirSync(sameShaDir, { recursive: true });
      fs.writeFileSync(path.join(sameShaDir, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_1, TREE_MAC)));
      await assert.rejects(
        () => runPrepare({ repo: fx.repo, version: "0.5.14", manifestDir: sameShaDir, updateManifest: true, deferHost: "win32-x64", dryRun: true }, { run: () => "" }),
        /updated platform darwin-arm64 has the same sha256 as HEAD/,
      );

      // 2) Updated platform snippet url does not start with target version prefix -> rejected.
      const badUrlDir = path.join(fx.tmp, "bad-url");
      fs.mkdirSync(badUrlDir, { recursive: true });
      const badUrlSnip = { ...makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC), url: `0.5.13-m${CHROMIUM_VERSION}/old.tar.gz` };
      fs.writeFileSync(path.join(badUrlDir, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(badUrlSnip));
      await assert.rejects(
        () => runPrepare({ repo: fx.repo, version: "0.5.14", manifestDir: badUrlDir, updateManifest: true, deferHost: "win32-x64", dryRun: true }, { run: () => "" }),
        /url.*must start with "0\.5\.14-m/,
      );

      // 3) Working tree engine-manifest.json already modified deferred platform vs HEAD -> rejected.
      const mPath = path.join(fx.repo, "engine-manifest.json");
      const origManifestText = fs.readFileSync(mPath, "utf8");
      const mDiff = JSON.parse(origManifestText);
      mDiff.artifacts["win32-x64"].sha256 = SHA_WIN_2;
      fs.writeFileSync(mPath, JSON.stringify(mDiff, null, 2));
      await assert.rejects(
        () => runPrepare({ repo: fx.repo, version: "0.5.14", manifestDir: macOnlyDir, updateManifest: true, deferHost: "win32-x64", dryRun: true }, { run: () => "" }),
        /working tree engine-manifest\.json already differs from HEAD for win32-x64/,
      );

      // 4) Deferred platform has corrupted/invalid build record at HEAD -> rejected (checkRecord still enforced).
      const mBad = JSON.parse(origManifestText);
      mBad.artifacts["win32-x64"].build.artifactSha256 = "f".repeat(64);
      fs.writeFileSync(mPath, JSON.stringify(mBad, null, 2));
      git(fx.repo, ["add", "engine-manifest.json"]);
      git(fx.repo, ["commit", "-q", "-m", "corrupt win record"]);
      const corruptHead = git(fx.repo, ["rev-parse", "HEAD"]);
      await assert.rejects(
        () => runPrepare({ repo: fx.repo, version: "0.5.14", manifestDir: macOnlyDir, updateManifest: true, deferHost: "win32-x64", dryRun: true }, { run: prepareStubRun(corruptHead) }),
        /win32-x64\.artifactSha256/,
      );
    } finally {
      fx.cleanup();
    }
  });

  it("supports --allow-profile-downgrade for intentional release -> default downgrade and rejects mismatched platform or missing --update-manifest", async () => {
    const fx = createFixtureRepo({ driftMode: "none" });
    try {
      writeFile(fx.repo, "engine/gn/profiles/release.gn", "is_official_build = true\nsymbol_level = 1\n");
      git(fx.repo, ["add", "engine/gn/profiles/release.gn"]);
      git(fx.repo, ["commit", "-q", "-m", "feat(engine): add release profile"]);
      const pinSha = git(fx.repo, ["rev-parse", "HEAD"]);

      const mPath = path.join(fx.repo, "engine-manifest.json");
      const m = JSON.parse(fs.readFileSync(mPath, "utf8"));
      m.artifacts["darwin-arm64"].build = recordFor(fx.repo, pinSha, "darwin-arm64", SHA_MAC_1, "receipt", "release");
      m.artifacts["win32-x64"].build = recordFor(fx.repo, pinSha, "win32-x64", SHA_WIN_1, "receipt", "default");
      fs.writeFileSync(mPath, JSON.stringify(m, null, 2));
      git(fx.repo, ["add", "engine-manifest.json"]);
      git(fx.repo, ["commit", "-q", "-m", "chore(release): pin mac=release"]);
      fx.headSha = git(fx.repo, ["rev-parse", "HEAD"]);

      assert.throws(() => parseCliArgs(["prepare", "--version", "0.5.14", "--allow-profile-downgrade", "linux-x64"]), /Invalid --allow-profile-downgrade/);
      await assert.rejects(
        () => runPrepare({ repo: fx.repo, version: "0.5.14", allowProfileDowngrade: "darwin-arm64" }, { run: () => "" }),
        /--allow-profile-downgrade requires --update-manifest/,
      );

      const prepDir = path.join(fx.tmp, "prep-downgrade");
      fs.mkdirSync(prepDir, { recursive: true });
      const macDefaultSnip = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC);
      fs.writeFileSync(path.join(prepDir, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(macDefaultSnip, null, 2));

      // Wrong platform passed to --allow-profile-downgrade -> still rejected with hint pointing to --allow-profile-downgrade darwin-arm64.
      await assert.rejects(
        () => runPrepare({ repo: fx.repo, version: "0.5.14", manifestDir: prepDir, updateManifest: true, allowProfileDowngrade: "win32-x64", dryRun: true }, { run: () => "" }),
        /Refusing to downgrade darwin-arm64 gnProfile \(release -> default\).*--allow-profile-downgrade darwin-arm64/,
      );

      // Matching platform passed -> succeeds and records profileDowngrades: ["darwin-arm64"].
      const okRes = await runPrepare(
        { repo: fx.repo, version: "0.5.14", manifestDir: prepDir, updateManifest: true, allowProfileDowngrade: "darwin-arm64", dryRun: true },
        { run: prepareStubRun(fx.headSha) },
      );
      assert.deepEqual(okRes.profileDowngrades, ["darwin-arm64"]);
      assert.deepEqual(okRes.updatedPlatforms, ["darwin-arm64"]);
    } finally {
      fx.cleanup();
    }
  });
});

describe("release-cut guardrails (origin/main drift, gcloud token probe, prefixed streaming, local lock)", () => {
  const validEnv = {
    PATH: process.env.PATH,
    CLOUDFLARE_ACCOUNT_ID: "acc-test",
    ZAN_ENGINE_CF_API_TOKEN: "cf-tok-test",
    PIONC: process.execPath,
  };
  const plentyDisk = () => 120 * 1024 ** 3;

  it("runPrepare rejects when origin/main has advanced past HEAD with unbuilt engine drift and refuses to write engine-manifest.json", async () => {
    const fx = createFixtureRepo({ driftMode: "none" });
    try {
      const manifestBefore = fs.readFileSync(path.join(fx.repo, "engine-manifest.json"), "utf8");
      // Advance a temporary branch with 1 unbuilt engine file and point refs/remotes/origin/main to it,
      // while keeping local HEAD at the older commit matching host zanCommit.
      git(fx.repo, ["checkout", "-q", "-b", "remote-advance"]);
      writeFile(fx.repo, "engine/overlay/chrome/browser/ui/zan/stub.cc", "// v2 on origin/main\n");
      git(fx.repo, ["add", "engine/overlay/chrome/browser/ui/zan/stub.cc"]);
      git(fx.repo, ["commit", "-q", "-m", "feat(engine): landed on origin/main"]);
      const remoteAdvanceSha = git(fx.repo, ["rev-parse", "HEAD"]);
      git(fx.repo, ["update-ref", "refs/remotes/origin/main", remoteAdvanceSha]);
      git(fx.repo, ["checkout", "-q", "main"]);

      await assert.rejects(
        () => runPrepare({ repo: fx.repo, version: "0.5.14", updateManifest: true }, { run: prepareStubRun(remoteAdvanceSha) }),
        (err) => {
          assert.match(err.message, /origin\/main/i);
          assert.match(err.message, /engine\/overlay\/chrome\/browser\/ui\/zan\/stub\.cc/);
          return true;
        },
      );
      assert.equal(
        fs.readFileSync(path.join(fx.repo, "engine-manifest.json"), "utf8"),
        manifestBefore,
        "engine-manifest.json must not be modified when origin/main has unbuilt engine drift",
      );
    } finally {
      fx.cleanup();
    }
  });

  it("T1: checkHumanGcloudAuth runs gcloud auth print-access-token and rejects expired OAuth token without leaking token", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const seenGcloud = [];
      const run = (cmd, args, opts) => {
        if (cmd === "git") {
          if (args.includes("ls-remote")) return `${fx.headSha}\trefs/heads/main\n`;
          return execFileSync(cmd, args, { encoding: "utf8", ...opts, env: { ...process.env, ...opts?.env, PATH: process.env.PATH } });
        }
        if (cmd === "gh" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gcloud") {
          seenGcloud.push(args.join(" "));
          if (args[0] === "config" && args[1] === "list") return JSON.stringify({ core: { account: "operator@example.com" }, auth: {} });
          if (args[0] === "auth" && args[1] === "list") return JSON.stringify([{ account: "operator@example.com", status: "ACTIVE" }]);
          if (args[0] === "auth" && args[1] === "print-access-token") {
            const err = new Error("ERROR: (gcloud.auth.print-access-token) Reauthentication failed. secret-token-SHOULD-NOT-LEAK");
            err.stdout = "ya29.secret-token-SHOULD-NOT-LEAK";
            throw err;
          }
        }
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      };

      await assert.rejects(
        () => runCutHosts(
          { repo: fx.repo, version: "0.5.14", outDir: path.join(fx.tmp, "out"), dryRun: true },
          { run, getFreeBytes: plentyDisk, env: validEnv },
        ),
        (err) => {
          assert.match(err.message, /gcloud auth login/i);
          assert.doesNotMatch(err.message, /SHOULD-NOT-LEAK|ya29\./);
          return true;
        },
      );
      assert.ok(seenGcloud.includes("auth print-access-token"), "must invoke gcloud auth print-access-token");
    } finally {
      fx.cleanup();
    }
  });

  it("T2: defaultRunAsync streams lines with prefix in real time and parallel cut-hosts reports failed leg immediately", async () => {
    // 1. Direct defaultRunAsync real-time line streaming with logPrefix while preserving buffer capture.
    const streamed = [];
    const logStream = { write: (s) => streamed.push(s) };
    const fakeSpawn = () => {
      const child = new EventEmitter();
      child.stdout = new EventEmitter();
      child.stderr = new EventEmitter();
      child.kill = () => true;
      setImmediate(() => {
        child.stdout.emit("data", Buffer.from("step 1\nstep "));
        assert.deepEqual(streamed, ["[mac] step 1\n"], "complete stdout line must stream immediately before child close");
        child.stderr.emit("data", Buffer.from("warn A\n"));
        assert.deepEqual(streamed, ["[mac] step 1\n", "[mac] warn A\n"], "complete stderr line must stream immediately");
        child.stdout.emit("data", Buffer.from("2 tail"));
        child.emit("close", 0, null);
      });
      return child;
    };
    const out = await defaultRunAsync("fake-mac", [], {
      logPrefix: "[mac]",
      logStream,
      spawnImpl: fakeSpawn,
    });
    assert.equal(out, "step 1\nstep 2 tail");
    assert.deepEqual(streamed, ["[mac] step 1\n", "[mac] warn A\n", "[mac] step 2 tail\n"]);

    // 2. Parallel cut-hosts: when Win fails fast while Mac is still running, [win] FAILED is logged BEFORE Mac finishes.
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const outDir = path.join(fx.tmp, "out");
      const events = [];
      let releaseMac;
      const macGate = new Promise((r) => { releaseMac = r; });
      const liveLog = {
        write: (line) => {
          events.push({ kind: "log", line });
        },
      };
      const run = (cmd, args, opts) => {
        if (cmd === "git") {
          if (args.includes("ls-remote")) return `${fx.headSha}\trefs/heads/main\n`;
          return execFileSync(cmd, args, { encoding: "utf8", ...opts, env: { ...process.env, ...opts?.env, PATH: process.env.PATH } });
        }
        if (cmd === "gcloud" && args[0] === "config" && args[1] === "list") return JSON.stringify({ core: { account: "operator@example.com" }, auth: {} });
        if (cmd === "gcloud" && args[0] === "auth" && args[1] === "list") return JSON.stringify([{ account: "operator@example.com", status: "ACTIVE" }]);
        if (cmd === "gcloud" && args[0] === "auth" && args[1] === "print-access-token") return "ya29.test-token\n";
        throw new Error(`Unexpected sync: ${cmd} ${args.join(" ")}`);
      };
      const runAsync = async (cmd, args, opts) => {
        if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
          assert.equal(opts?.logPrefix, "[mac]", "Mac build subprocess must pass logPrefix [mac]");
          await macGate;
          events.push({ kind: "mac-finished" });
          const manifestOut = args[args.indexOf("--manifest-out") + 1];
          const snip = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC);
          fs.writeFileSync(manifestOut, JSON.stringify(snip));
          return "";
        }
        if (cmd === process.execPath && args[0].endsWith("gcp-win-release.mjs")) {
          if (args.includes("--cleanup")) return "";
          assert.equal(opts?.logPrefix, "[win]", "Win build subprocess must pass logPrefix [win]");
          throw new Error("simulated win gcp failure");
        }
        if (cmd === "gcloud" && args[0] === "compute" && args[2] === "list") return "";
        throw new Error(`Unexpected async: ${cmd} ${args.join(" ")}`);
      };

      const cutPromise = runCutHosts(
        {
          repo: fx.repo,
          version: "0.5.14",
          outDir,
          externalGithubCoordination: true,
          skipFreeze: true,
          allowOpenEnginePrs: "triaged",
        },
        {
          run,
          runAsync,
          logStream: liveLog,
          getFreeBytes: plentyDisk,
          env: validEnv,
          nowSec: () => 1700000400,
          fetchImpl: async () => ({ status: 404, body: { cancel: async () => {} } }),
        },
      );

      // Wait until the win failure log line appears while Mac is still blocked on macGate.
      const deadline = Date.now() + 3000;
      while (!events.some((e) => e.kind === "log" && /\[win\].*FAILED/i.test(e.line))) {
        if (Date.now() > deadline) break;
        await new Promise((r) => setTimeout(r, 10));
      }
      const failLogIdx = events.findIndex((e) => e.kind === "log" && /\[win\].*FAILED/i.test(e.line));
      assert.ok(failLogIdx >= 0, `expected [win] FAILED line before Mac finished; events=${JSON.stringify(events)}`);
      assert.equal(events.some((e) => e.kind === "mac-finished"), false, "Mac must still be running when [win] FAILED is emitted");

      releaseMac();
      await assert.rejects(() => cutPromise, /simulated win gcp failure/);
    } finally {
      fx.cleanup();
    }
  });

  it("T7: --external-github-coordination acquires a local lockfile, blocks concurrent local run, reclaims stale PID, and releases on error", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    const lockDir = path.join(fx.tmp, "locks");
    fs.mkdirSync(lockDir, { recursive: true });
    try {
      const outDir = path.join(fx.tmp, "out");
      let releaseFirst;
      const firstEntered = new Promise((r) => { releaseFirst = r; });
      let unblockFirst;
      const firstHold = new Promise((r) => { unblockFirst = r; });

      const baseRun = (cmd, args, opts) => {
        if (cmd === "git") {
          if (args.includes("ls-remote")) return `${fx.headSha}\trefs/heads/main\n`;
          return execFileSync(cmd, args, { encoding: "utf8", ...opts, env: { ...process.env, ...opts?.env, PATH: process.env.PATH } });
        }
        if (cmd === "gcloud" && args[0] === "config" && args[1] === "list") return JSON.stringify({ core: { account: "operator@example.com" }, auth: {} });
        if (cmd === "gcloud" && args[0] === "auth" && args[1] === "list") return JSON.stringify([{ account: "operator@example.com", status: "ACTIVE" }]);
        if (cmd === "gcloud" && args[0] === "auth" && args[1] === "print-access-token") return "ya29.test-token\n";
        throw new Error(`Unexpected sync: ${cmd} ${args.join(" ")}`);
      };

      const runOpts = {
        repo: fx.repo,
        version: "0.5.14",
        outDir,
        platform: "darwin-arm64",
        externalGithubCoordination: true,
        skipFreeze: true,
        allowOpenEnginePrs: "triaged",
      };

      // 1. Start first cut-hosts and pause inside build-mac-host; second concurrent cut-hosts must fail on local lock.
      const firstPromise = runCutHosts(runOpts, {
        run: baseRun,
        runAsync: async () => {
          releaseFirst();
          await firstHold;
          throw new Error("intentional first failure to test finally unlock");
        },
        localLockDir: lockDir,
        getFreeBytes: plentyDisk,
        env: validEnv,
        nowSec: () => 1700000500,
        fetchImpl: async () => ({ status: 404, body: { cancel: async () => {} } }),
      });

      await firstEntered;
      assert.equal(fs.readdirSync(lockDir).length, 1, "local lockfile must exist while external-coordination cut-hosts is running");

      await assert.rejects(
        () => runCutHosts(runOpts, {
          run: baseRun,
          runAsync: async () => "",
          localLockDir: lockDir,
          getFreeBytes: plentyDisk,
          env: validEnv,
          nowSec: () => 1700000501,
          fetchImpl: async () => ({ status: 404, body: { cancel: async () => {} } }),
        }),
        /local lock.*already held/i,
      );

      // 2. Let first run fail; lockfile must be released in finally.
      unblockFirst();
      await assert.rejects(() => firstPromise, /intentional first failure/);
      assert.deepEqual(fs.readdirSync(lockDir), [], "local lockfile must be removed after exception");

      // 3. Plant a stale lockfile with a dead PID; next run must reclaim it and run.
      const staleLockName = fs.readdirSync(lockDir)[0];
      assert.equal(staleLockName, undefined);
      const canonicalRepo = fs.realpathSync(fx.repo);
      const repoHash = crypto.createHash("sha256").update(canonicalRepo).digest("hex").slice(0, 16);
      const lockPath = path.join(lockDir, `zan-release-cut-${repoHash}.lock`);
      fs.writeFileSync(lockPath, JSON.stringify({ pid: 99999999, lockValue: "stale-run" }), "utf8");

      let reclaimedRan = false;
      await assert.rejects(
        () => runCutHosts(runOpts, {
          run: baseRun,
          runAsync: async () => {
            reclaimedRan = true;
            throw new Error("ran after stale reclaim");
          },
          localLockDir: lockDir,
          isPidAlive: () => false,
          getFreeBytes: plentyDisk,
          env: validEnv,
          nowSec: () => 1700000502,
          fetchImpl: async () => ({ status: 404, body: { cancel: async () => {} } }),
        }),
        /ran after stale reclaim/,
      );
      assert.equal(reclaimedRan, true, "stale dead-PID lock must be reclaimed");
      assert.deepEqual(fs.readdirSync(lockDir), [], "lockfile must be cleaned up after reclaimed run");
    } finally {
      fx.cleanup();
    }
  });
});

describe("release-cut 0.5.30 guardrails (freeze allow suffix, remote origin/main ancestry, publish revoke tolerance)", () => {
  const validEnv = {
    PATH: process.env.PATH,
    CLOUDFLARE_ACCOUNT_ID: "acc-test",
    ZAN_ENGINE_CF_API_TOKEN: "cf-tok-test",
    PIONC: process.execPath,
  };
  const plentyDisk = () => 120 * 1024 ** 3;

  it("cut-hosts resumes when ZAN_ENGINE_FREEZE has matching version with '; allow=...' suffix, and rejects other versions or unrelated freezes", async () => {
    const fx = createFixtureRepo({ driftMode: "both" });
    try {
      const macBytes = Buffer.from("mac-allow-resume");
      const macSha = crypto.createHash("sha256").update(macBytes).digest("hex");
      const macSnip = makeSnippet(fx.repo, fx.headSha, "darwin-arm64", "0.5.14", macSha, TREE_MAC);
      macSnip.size = macBytes.length;

      const makeCutRunner = (holderValue) => (cmd, args, opts) => {
        if (cmd === "git") {
          if (args.includes("ls-remote")) return `${fx.headSha}\trefs/heads/main\n`;
          return execFileSync(cmd, args, { encoding: "utf8", ...opts, env: { ...process.env, ...opts?.env, PATH: process.env.PATH } });
        }
        if (cmd === "gh" && args[1] === "graphql") return JSON.stringify({ data: { repository: { pullRequests: { pageInfo: { hasNextPage: false, endCursor: null }, nodes: [] } } } });
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) {
          if (args.some((a) => a.includes("ZAN_ENGINE_FREEZE"))) {
            const err = new Error("HTTP 409: Variable already exists");
            err.stderr = "already exists";
            throw err;
          }
          return "";
        }
        if (cmd === "gh" && args[0] === "variable" && args[1] === "get" && args[2] === "ZAN_ENGINE_FREEZE") {
          return `${holderValue}\n`;
        }
        if (cmd === "gh" && args[0] === "variable" && args[1] === "delete") return "";
        if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
          const manifestOut = args[args.indexOf("--manifest-out") + 1];
          fs.writeFileSync(manifestOut, JSON.stringify(macSnip));
          return "";
        }
        if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) return "[]";
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      };

      const uploaded = new Map();
      const statefulFetch = async (url, init = {}) => {
        if ((init.method || "GET") === "HEAD") {
          if (uploaded.has(url)) {
            return { status: 200, headers: { get: (k) => (k.toLowerCase() === "content-length" ? String(uploaded.get(url)) : null) }, body: { cancel: async () => {} } };
          }
          return { status: 404, body: { cancel: async () => {} } };
        }
        return { status: 404, body: { cancel: async () => {} } };
      };

      // 1) Same version with '; allow=1406,1407' suffix -> allowed to resume!
      const outOk = path.join(fx.tmp, "out-allow-ok");
      const runOk = (cmd, args, opts) => {
        if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
          uploaded.set(`https://engine.zan.bz/${macSnip.url}`, macSnip.size);
          return "[]";
        }
        return makeCutRunner("Cutting Zan 0.5.14 hosts; allow=1406,1407")(cmd, args, opts);
      };
      const res = await runCutHosts(
        { repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: outOk },
        { run: runOk, getFreeBytes: plentyDisk, env: validEnv, fetchImpl: statefulFetch, nowSec: () => 1700001001 },
      );
      assert.equal(res.freezeSet, true);

      // 2) Different version with '; allow=1406' -> must refuse!
      await assert.rejects(
        () => runCutHosts(
          { repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: path.join(fx.tmp, "out-allow-other-ver") },
          { run: makeCutRunner("Cutting Zan 0.5.13 hosts; allow=1406"), getFreeBytes: plentyDisk, env: validEnv, fetchImpl: async () => ({ status: 404, body: { cancel: async () => {} } }), nowSec: () => 1700001002 },
        ),
        /already held by "Cutting Zan 0\.5\.13 hosts; allow=1406"/,
      );

      // 3) Same version prefix without ';' delimiter -> must refuse!
      await assert.rejects(
        () => runCutHosts(
          { repo: fx.repo, version: "0.5.14", platform: "darwin-arm64", outDir: path.join(fx.tmp, "out-allow-nosemi") },
          { run: makeCutRunner("Cutting Zan 0.5.14 hosts manual override"), getFreeBytes: plentyDisk, env: validEnv, fetchImpl: async () => ({ status: 404, body: { cancel: async () => {} } }), nowSec: () => 1700001003 },
        ),
        /already held by "Cutting Zan 0\.5\.14 hosts manual override"/,
      );
    } finally {
      fx.cleanup();
    }
  });

  it("prepare --dispatch-dry-run clears matching freeze with '; allow=...' suffix (and previews in --dry-run), while preserving other freezes", async () => {
    const fx = createFixtureRepo({ driftMode: "none" });
    try {
      const encodeManifest = (obj) => JSON.stringify({ content: Buffer.from(JSON.stringify(obj)).toString("base64"), encoding: "base64" });

      const makePrepareRunner = (freezeVal, deletedVars) => (cmd, args, opts) => {
        if (cmd === process.execPath) return execFileSync(cmd, args, { encoding: "utf8", ...opts });
        if (cmd === "gh" && args[0] === "api" && args[1].includes("contents/engine-manifest.json")) {
          return encodeManifest({ appVersion: "0.5.14" });
        }
        if (cmd === "gh" && args[0] === "api" && args[1].includes("/actions/workflows/release.yml/runs")) {
          return JSON.stringify({ workflow_runs: [] });
        }
        if (cmd === "gh" && args[0] === "api" && args.includes("POST") && args.some((a) => a.includes("/actions/variables"))) {
          return "";
        }
        if (cmd === "gh" && args[0] === "variable" && args[1] === "get" && args[2] === "ZAN_ENGINE_FREEZE") {
          return `${freezeVal}\n`;
        }
        if (cmd === "gh" && args[0] === "variable" && args[1] === "delete") {
          deletedVars.push(args[2]);
          return "";
        }
        if (cmd === "gh" && args[0] === "workflow" && args[1] === "run") return "";
        if (cmd === "gh" && args[0] === "api" && args[1].includes("/pulls?")) return "[]";
        return "";
      };

      // 1) Real dispatch with '; allow=1406' -> clears ZAN_ENGINE_FREEZE and dispatches.
      const deleted1 = [];
      const res1 = await runPrepare(
        { repo: fx.repo, version: "0.5.14", dispatchDryRun: true },
        { run: makePrepareRunner("Cutting Zan 0.5.14 hosts; allow=1406", deleted1) },
      );
      assert.equal(res1.freezeCleared, true);
      assert.equal(res1.freezePreserved, null);
      assert.ok(deleted1.includes("ZAN_ENGINE_FREEZE"));

      // 2) Dry-run with '; allow=1406' -> recognizes own freeze (does not set freezePreserved) and previews rerunBlocked.
      const deleted2 = [];
      const res2 = await runPrepare(
        { repo: fx.repo, version: "0.5.14", dispatchDryRun: true, dryRun: true },
        { run: makePrepareRunner("Cutting Zan 0.5.14 hosts; allow=1406", deleted2) },
      );
      assert.equal(res2.freezePreserved, null);
      assert.ok(res2.rerunBlocked && res2.rerunBlocked.dryRun === true);

      // 3) Other version with '; allow=1406' -> preserved, NOT deleted!
      const deleted3 = [];
      const res3 = await runPrepare(
        { repo: fx.repo, version: "0.5.14", dispatchDryRun: true },
        { run: makePrepareRunner("Cutting Zan 0.5.13 hosts; allow=1406", deleted3) },
      );
      assert.equal(res3.freezeCleared, false);
      assert.equal(res3.freezePreserved, "Cutting Zan 0.5.13 hosts; allow=1406");
      assert.equal(deleted3.includes("ZAN_ENGINE_FREEZE"), false);
    } finally {
      fx.cleanup();
    }
  });

  it("runPrepare does not false-positive when local refs/remotes/origin/main is behind HEAD, and rejects when remote origin/main is not an ancestor of HEAD", async () => {
    const fx = createFixtureRepo({ driftMode: "none" });
    try {
      const oldOriginMain = fx.headSha;
      // Advance local HEAD with an engine change + matching host snippets while leaving refs/remotes/origin/main behind at oldOriginMain.
      writeFile(fx.repo, "engine/overlay/chrome/browser/ui/zan/stub.cc", "// v2 local ahead of stale origin/main\n");
      git(fx.repo, ["add", "engine/overlay/chrome/browser/ui/zan/stub.cc"]);
      git(fx.repo, ["commit", "-q", "-m", "feat(engine): local ahead commit"]);
      const newHead = git(fx.repo, ["rev-parse", "HEAD"]);
      git(fx.repo, ["update-ref", "refs/remotes/origin/main", oldOriginMain]);

      const manifestDir = path.join(fx.tmp, "manifests-ahead");
      fs.mkdirSync(manifestDir, { recursive: true });
      fs.writeFileSync(path.join(manifestDir, "0.5.14-darwin-arm64.manifest.json"), JSON.stringify(makeSnippet(fx.repo, newHead, "darwin-arm64", "0.5.14", SHA_MAC_2, TREE_MAC)));
      fs.writeFileSync(path.join(manifestDir, "0.5.14-win32-x64.manifest.json"), JSON.stringify(makeSnippet(fx.repo, newHead, "win32-x64", "0.5.14", SHA_WIN_2, TREE_WIN)));

      // 1) Local refs/remotes/origin/main is an ancestor of HEAD (and ls-remote also returns that ancestor) -> MUST PASS without false positive!
      const okRes = await runPrepare(
        { repo: fx.repo, version: "0.5.14", manifestDir, updateManifest: true, dryRun: true },
        {
          run: (cmd, args) => {
            if (cmd === "git" && args.includes("ls-remote")) return `${oldOriginMain}\trefs/heads/main\n`;
            return "";
          },
        },
      );
      assert.equal(okRes.mode, "Full-Host");
      assert.deepEqual(okRes.updatedPlatforms, ["darwin-arm64", "win32-x64"]);

      // 2) Live remote origin/main (via git ls-remote) has advanced to an unfetched commit -> MUST REJECT even when local refs/remotes/origin/main is behind/equal!
      const manifestBefore = fs.readFileSync(path.join(fx.repo, "engine-manifest.json"), "utf8");
      const unfetchedRemoteSha = "deadbeef".repeat(5);
      await assert.rejects(
        () => runPrepare(
          { repo: fx.repo, version: "0.5.14", manifestDir, updateManifest: true },
          {
            run: (cmd, args) => {
              if (cmd === "git" && args.includes("ls-remote")) return `${unfetchedRemoteSha}\trefs/heads/main\n`;
              return "";
            },
          },
        ),
        (err) => {
          assert.match(err.message, /origin\/main/i);
          assert.match(err.message, /deadbeef/);
          return true;
        },
      );
      assert.equal(fs.readFileSync(path.join(fx.repo, "engine-manifest.json"), "utf8"), manifestBefore);
    } finally {
      fx.cleanup();
    }
  });

  it("publish --confirm-publish --revoke-gcloud still dispatches and revokes when gcloud OAuth token is already expired", async () => {
    const dispatched = [];
    const revoked = [];
    const run = (cmd, args) => {
      if (cmd === "gh" && args[0] === "api") {
        if (args[1] === "repos/AFK-surf/zan/actions/runs/999002") {
          return JSON.stringify({
            id: 999002,
            path: ".github/workflows/release.yml",
            head_branch: "main",
            head_sha: "b".repeat(40),
            head_repository: { full_name: "AFK-surf/zan" },
            event: "workflow_dispatch",
            status: "completed",
            conclusion: "success",
            run_attempt: 1,
          });
        }
        if (args[1].includes("/jobs?")) {
          const macSteps = [
            "Import AFK Developer ID signing keychain",
            "Build and sign Zan.app",
            "Notarize Zan.app",
            "Staple Zan.app and build Zan.dmg",
            "Notarize Zan.dmg",
            "Staple and verify Zan.dmg",
          ].map((name) => ({ name, conclusion: "success" }));
          return JSON.stringify({
            jobs: [
              { name: "Test Pion Updater & R2 Proxy", conclusion: "success", steps: [] },
              { name: "macOS arm64 (Native GPU UI + DMG + AFK Signing)", conclusion: "success", steps: macSteps },
              { name: "Windows x64 (Native GPU UI + Installer + Portable Zip)", conclusion: "success", steps: [{ name: "Verify Authenticode signatures of Setup.exe and the installed files", conclusion: "success" }] },
              { name: "Tag & Publish R2 Incremental Feed", conclusion: "skipped", steps: [] },
            ],
          });
        }
        if (args[1].includes("/artifacts?")) {
          return JSON.stringify({
            artifacts: [
              { name: "zan-release-darwin-arm64-attempt-1", expired: false, size_in_bytes: 100, digest: `sha256:${"c".repeat(64)}` },
              { name: "zan-release-win32-x64-attempt-1", expired: false, size_in_bytes: 200, digest: `sha256:${"d".repeat(64)}` },
            ],
          });
        }
        if (args[1].includes("contents/engine-manifest.json")) {
          return JSON.stringify({ content: Buffer.from(JSON.stringify({ appVersion: "0.5.30" })).toString("base64"), encoding: "base64" });
        }
        if (args[1].includes("git/ref/tags/v0.5.30")) {
          const err = new Error("HTTP 404: Not Found");
          err.stderr = "Not Found";
          throw err;
        }
      }
      if (cmd === "gh" && args[0] === "workflow" && args[1] === "run") {
        dispatched.push(args);
        return "";
      }
      if (cmd === "gcloud" && args[0] === "config" && args[1] === "list") {
        return JSON.stringify({ core: { account: "operator@example.com" }, auth: {} });
      }
      if (cmd === "gcloud" && args[0] === "auth" && args[1] === "list") {
        return JSON.stringify([{ account: "operator@example.com", status: "ACTIVE" }]);
      }
      if (cmd === "gcloud" && args[0] === "auth" && args[1] === "print-access-token") {
        throw new Error("Reauthentication failed (token expired)");
      }
      if (cmd === "gcloud" && args[0] === "auth" && args[1] === "revoke") {
        revoked.push(args[2]);
        return "";
      }
      throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
    };

    const res = await runPublish(
      { runId: "999002", githubRepo: "AFK-surf/zan", confirmPublish: true, revokeGcloud: true },
      { run, env: { PATH: process.env.PATH } },
    );
    assert.equal(res.dispatched, true);
    assert.equal(res.gcloudRevoked, true);
    assert.equal(res.revokedAccount, "operator@example.com");
    assert.equal(dispatched.length, 1);
    assert.deepEqual(revoked, ["operator@example.com"]);
  });

  it("cut-hosts parses and forwards --no-spot, --machine-types, and --win-config to gcp-win-release.mjs (including cleanup)", async () => {
    const parsed = parseCliArgs([
      "cut-hosts", "--version", "0.5.30", "--platform", "win32-x64",
      "--no-spot", "--machine-types", "c2d-highcpu-56,c2d-highcpu-32", "--win-config", "/tmp/custom-win.json",
    ]);
    assert.equal(parsed.opts.noSpot, true);
    assert.equal(parsed.opts.machineTypes, "c2d-highcpu-56,c2d-highcpu-32");
    assert.equal(parsed.opts.winConfig, "/tmp/custom-win.json");

    const fx = createFixtureRepo({ driftMode: "win-only" });
    try {
      const customCfgPath = path.join(fx.tmp, "custom-win-release.json");
      const baseCfg = JSON.parse(fs.readFileSync(path.join(fx.repo, "engine", "gcp", "win-release.json"), "utf8"));
      baseCfg.zone = "us-central1-a";
      fs.writeFileSync(customCfgPath, JSON.stringify(baseCfg, null, 2));

      const seenWinCalls = [];
      const mockRun = (cmd, args, opts) => {
        if (cmd === "git") {
          if (args.includes("ls-remote")) return `${fx.headSha}\trefs/heads/main\n`;
          return execFileSync(cmd, args, { encoding: "utf8", ...opts, env: { ...process.env, ...opts?.env, PATH: process.env.PATH } });
        }
        if (cmd === "gcloud" && args[0] === "config" && args[1] === "list") {
          return JSON.stringify({ core: { account: "dev@example.com" }, auth: {} });
        }
        if (cmd === "gcloud" && args[0] === "auth" && args[1] === "list") {
          return JSON.stringify([{ account: "dev@example.com", status: "ACTIVE" }]);
        }
        if (cmd === "gcloud" && args[0] === "auth" && args[1] === "print-access-token") {
          return "ya29.test-access-token\n";
        }
        if (cmd === "gh") return JSON.stringify({ data: { repository: { pullRequests: { pageInfo: { hasNextPage: false }, nodes: [] } } } });
        return "";
      };
      const mockRunAsync = async (cmd, args) => {
        if (String(args[0] || "").endsWith("gcp-win-release.mjs")) {
          seenWinCalls.push(args);
          if (!args.includes("--cleanup")) throw new Error("simulated gcp failure");
          return "";
        }
        return "";
      };

      await assert.rejects(
        () =>
          runCutHosts(
            {
              repo: fx.repo,
              version: "0.5.30",
              platform: "win32-x64",
              outDir: path.join(fx.tmp, "out"),
              noSpot: true,
              machineTypes: "c2d-highcpu-56,c2d-highcpu-32",
              winConfig: customCfgPath,
              skipFreeze: true,
              allowOpenEnginePrs: "unit-test",
              externalGithubCoordination: true,
            },
            {
              run: mockRun,
              runAsync: mockRunAsync,
              getFreeBytes: () => 200 * 1024 ** 3,
              env: { ...process.env, CLOUDFLARE_ACCOUNT_ID: "acct", ZAN_ENGINE_CF_API_TOKEN: "tok", PIONC: "/bin/sh" },
              isExecutable: () => true,
              fetchImpl: async (url) =>
                String(url).includes("darwin-arm64")
                  ? { status: 200, ok: true, headers: new Map([["content-length", "1000"]]) }
                  : { status: 404, ok: false, headers: new Map() },
            },
          ),
        /simulated gcp failure/,
      );

      assert.equal(seenWinCalls.length, 2, "expected build call + cleanup call");
      const [buildArgs, cleanupArgs] = seenWinCalls;
      assert.ok(buildArgs.includes("--no-spot"));
      assert.equal(buildArgs[buildArgs.indexOf("--machine-types") + 1], "c2d-highcpu-56,c2d-highcpu-32");
      assert.equal(buildArgs[buildArgs.indexOf("--config") + 1], path.resolve(customCfgPath));
      assert.ok(cleanupArgs.includes("--cleanup"));
      assert.equal(cleanupArgs[cleanupArgs.indexOf("--config") + 1], path.resolve(customCfgPath));
    } finally {
      fx.cleanup();
    }
  });

  it("parseEngineFreeze / updateEngineFreezeAllowlist unify trailing '; allow=<nums>' syntax and preserve manual freeze reasons", () => {
    assert.deepEqual(parseEngineFreeze(""), { raw: "", reason: "", allow: [] });
    assert.deepEqual(parseEngineFreeze("Cutting Zan 0.5.30 hosts"), {
      raw: "Cutting Zan 0.5.30 hosts",
      reason: "Cutting Zan 0.5.30 hosts",
      allow: [],
    });
    assert.deepEqual(parseEngineFreeze("Cutting Zan 0.5.30 hosts; ALLOW=1407, 1406, 1406"), {
      raw: "Cutting Zan 0.5.30 hosts; ALLOW=1407, 1406, 1406",
      reason: "Cutting Zan 0.5.30 hosts",
      allow: ["1406", "1407"],
    });
    // Non-trailing prose containing allow= must NOT be parsed as allowlist.
    assert.deepEqual(parseEngineFreeze("Manual freeze: do not allow=1406 yet"), {
      raw: "Manual freeze: do not allow=1406 yet",
      reason: "Manual freeze: do not allow=1406 yet",
      allow: [],
    });

    // Adding/removing allow= PRs never clobbers a manual freeze reason.
    const manual = "Manual hold: investigating Windows crash";
    const withOne = updateEngineFreezeAllowlist(manual, { add: [1410] });
    assert.equal(withOne, "Manual hold: investigating Windows crash; allow=1410");
    const withTwo = updateEngineFreezeAllowlist(withOne, { add: ["1406", 1410] });
    assert.equal(withTwo, "Manual hold: investigating Windows crash; allow=1406,1410");
    const withOneLeft = updateEngineFreezeAllowlist(withTwo, { remove: [1410] });
    assert.equal(withOneLeft, "Manual hold: investigating Windows crash; allow=1406");
    const withNoneLeft = updateEngineFreezeAllowlist(withOneLeft, { remove: ["1406"] });
    assert.equal(withNoneLeft, manual);

    assert.equal(formatEngineFreeze("Cutting Zan 0.5.30 hosts", [1409, "1406"]), "Cutting Zan 0.5.30 hosts; allow=1406,1409");
    assert.throws(() => formatEngineFreeze("", [1406]), /empty freeze reason/);
    assert.throws(() => formatEngineFreeze("   ", [1406]), /empty freeze reason/);
    assert.throws(() => updateEngineFreezeAllowlist("", { add: [1406] }), /without a base freeze reason/);
    assert.throws(() => updateEngineFreezeAllowlist("   ", { add: [1406] }), /without a base freeze reason/);
    assert.throws(() => updateEngineFreezeAllowlist("allow=1406", { remove: [1406] }), /without a base freeze reason/);
    assert.throws(() => updateEngineFreezeAllowlist(manual, { add: ["not-a-pr"] }), /Invalid PR number/);
    assert.throws(() => updateEngineFreezeAllowlist(manual, { remove: [0] }), /Invalid PR number/);

    // isVersionCutFreeze matches exact version with optional trailing '; allow=...' and rejects manual notes.
    assert.equal(isVersionCutFreeze("Cutting Zan 0.5.30 hosts", "0.5.30"), true);
    assert.equal(isVersionCutFreeze("Cutting Zan 0.5.30 hosts; allow=1406,1407", "0.5.30"), true);
    assert.equal(isVersionCutFreeze("Cutting Zan 0.5.30 hosts; manual hold", "0.5.30"), false);
    assert.equal(isVersionCutFreeze("Cutting Zan 0.5.29 hosts; allow=1406", "0.5.30"), false);
  });

  it("runPlan scans open [P0]/[P1] issues via read-only gh issue list and surfaces them in JSON and human output", async () => {
    const fx = createFixtureRepo({ driftMode: "none" });
    try {
      const seenIssueCmds = [];
      const mockIssues = [
        { number: 205, title: "[P1] Sidebar scroll jitter", labels: [], url: "https://github.com/AFK-surf/zan/issues/205" },
        { number: 201, title: "[P0] Startup crash on Win11", labels: [{ name: "bug" }], url: "https://github.com/AFK-surf/zan/issues/201" },
        { number: 203, title: "Updater retry fails", labels: [{ name: "P0" }], url: "https://github.com/AFK-surf/zan/issues/203" },
        { number: 204, title: "Theme polish", labels: [{ name: "priority:P1" }], url: "https://github.com/AFK-surf/zan/issues/204" },
        { number: 202, title: "[P2] Minor typo in docs", labels: [{ name: "docs" }], url: "https://github.com/AFK-surf/zan/issues/202" },
      ];
      const run = (cmd, args) => {
        if (cmd === "gh" && args[0] === "api" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "issue" && args[1] === "list") {
          seenIssueCmds.push(args);
          return JSON.stringify(mockIssues);
        }
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      };

      const res = await runPlan({ repo: fx.repo }, { run });
      assert.equal(seenIssueCmds.length, 1);
      assert.ok(seenIssueCmds[0].includes("--state") && seenIssueCmds[0].includes("open"));
      assert.equal(res.openPriorityIssues.total, 4);
      assert.deepEqual(res.openPriorityIssues.p0.map((i) => i.number), [201, 203]);
      assert.deepEqual(res.openPriorityIssues.p1.map((i) => i.number), [204, 205]);

      const lines = [];
      await main(["plan", "--repo", fx.repo], { run, log: (s) => lines.push(s) });
      const text = lines.join("\n");
      assert.match(text, /Open P0\/P1 issues: P0=2, P1=2/);
      assert.match(text, /\[P0\] #201: \[P0\] Startup crash on Win11/);
      assert.match(text, /\[P1\] #205: \[P1\] Sidebar scroll jitter/);
      assert.doesNotMatch(text, /#202/);

      // Direct unit check on classifyPriorityIssues
      const classified = classifyPriorityIssues([
        { number: 10, title: "[p0] lowercase tag", labels: [] },
        { number: 11, title: "label wins", labels: ["P1"] },
        { number: 12, title: "normal issue", labels: ["enhancement"] },
      ]);
      assert.deepEqual(classified.p0.map((i) => i.number), [10]);
      assert.deepEqual(classified.p1.map((i) => i.number), [11]);
      assert.equal(classified.total, 2);

      // Truncation at --limit 200 fails closed (consistent with open PR pagination)
      const fullPage = Array.from({ length: 200 }, (_, idx) => ({ number: idx + 1, title: `issue ${idx + 1}`, labels: [] }));
      const runTruncIssues = (cmd, args) => {
        if (cmd === "gh" && args[0] === "api" && args[1] === "graphql") return graphqlPrsResponse([]);
        if (cmd === "gh" && args[0] === "issue" && args[1] === "list") return JSON.stringify(fullPage);
        throw new Error(`Unexpected: ${cmd} ${args.join(" ")}`);
      };
      await assert.rejects(() => runPlan({ repo: fx.repo }, { run: runTruncIssues }), /truncated/);
    } finally {
      fx.cleanup();
    }
  });
});
