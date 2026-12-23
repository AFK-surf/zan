import assert from "node:assert/strict";
import crypto from "node:crypto";
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { Readable } from "node:stream";
import test from "node:test";
import {
  LOCK_BUSY_EXIT_CODE,
  buildLockedReenterArgs,
  ensureMacHost,
  findInPath,
  materializeHostFromTarball,
  parseEnsureArgs,
  probeRemoteBuildJson,
  pruneLocalHosts,
} from "./ensure-mac-host.mjs";
import { DEFAULT_CACHE_CONTROL, NO_CACHE_CONTROL } from "./upload-engine-r2.mjs";
import { fileURLToPath } from "node:url";

const FAKE_KEY_INFO = {
  key: "0123456789abcdef",
  schemaVersion: 2,
  zanCommit: "1".repeat(40),
  zanTree: "2".repeat(40),
  chromiumVersion: "160.0.8195.45",
  chromiumCommit: "3".repeat(40),
  overlayDigest: `git-tree:${"4".repeat(40)}`,
  patchDigest: `sha256:${"5".repeat(64)}`,
  gnProfile: "default",
  gnArgsSha256: "6".repeat(64),
  platform: "darwin-arm64",
};

function makeFakeTarball(tmpDir, content = "zan-mac-host-binary") {
  const src = path.join(tmpDir, "src");
  const bin = path.join(src, "Chromium.app", "Contents", "MacOS", "Chromium");
  fs.mkdirSync(path.dirname(bin), { recursive: true });
  fs.writeFileSync(bin, content);
  const tarPath = path.join(tmpDir, "host.tar.gz");
  execFileSync("tar", ["-C", src, "-czf", tarPath, "Chromium.app"]);
  const buf = fs.readFileSync(tarPath);
  const sha256 = crypto.createHash("sha256").update(buf).digest("hex");
  return { tarPath, buf, sha256, size: buf.length };
}

test("parseEnsureArgs resolves defaults, auto-detects zan-chromium-lock, and honors --no-lock", () => {
  const detected = parseEnsureArgs([], {
    repoDir: "/repo",
    env: { PATH: "/usr/local/bin:/opt/bin" },
    homeDir: "/Users/alice",
    existsSync: (p) => p === "/opt/bin/zan-chromium-lock",
  });
  assert.equal(detected.lockCmd, "/opt/bin/zan-chromium-lock");
  assert.equal(detected.hostsDir, "/Users/alice/zan-hosts");
  assert.equal(detected.chromiumSrc, "/Users/alice/zan-chromium/src");
  assert.equal(detected.maxLocalHosts, 10);

  const disabled = parseEnsureArgs(["--no-lock", "--nonblock", "--max-local-hosts=5", "--upload-r2", "--update-main-pointer"], {
    repoDir: "/repo",
    env: { PATH: "/opt/bin" },
    homeDir: "/Users/alice",
    existsSync: () => true,
  });
  assert.equal(disabled.lockCmd, "");
  assert.equal(disabled.nonblock, true);
  assert.equal(disabled.maxLocalHosts, 5);
  assert.equal(disabled.uploadR2, true);
  assert.equal(disabled.updateMainPointer, true);

  // Fallback to ~/.local/bin/zan-chromium-lock when PATH lacks it, ~ expansion for --lock-cmd,
  // and --update-main-pointer implying --upload-r2
  const fallback = parseEnsureArgs(["--update-main-pointer"], {
    repoDir: "/repo",
    env: { PATH: "/usr/bin" },
    homeDir: "/Users/alice",
    existsSync: (p) => p === "/Users/alice/.local/bin/zan-chromium-lock",
  });
  assert.equal(fallback.lockCmd, "/Users/alice/.local/bin/zan-chromium-lock");
  assert.equal(fallback.uploadR2, true);
  assert.equal(fallback.updateMainPointer, true);

  const expanded = parseEnsureArgs(["--lock-cmd", "~/custom/zan-chromium-lock"], {
    repoDir: "/repo",
    env: { PATH: "" },
    homeDir: "/Users/alice",
    existsSync: () => false,
  });
  assert.equal(expanded.lockCmd, "/Users/alice/custom/zan-chromium-lock");
});

test("ensureMacHost local cache hit skips lock, network, and compile when --upload-r2 is off", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ensure-local-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));

  const hostsDir = path.join(tmp, "hosts");
  const hostDir = path.join(hostsDir, FAKE_KEY_INFO.key);
  fs.mkdirSync(path.join(hostDir, "Chromium.app", "Contents", "MacOS"), { recursive: true });
  const expectedBuild = { engineKey: FAKE_KEY_INFO.key, sha256: "a".repeat(64), url: `dev/${FAKE_KEY_INFO.key}/zan-engine-darwin-arm64.tar.gz` };
  fs.writeFileSync(path.join(hostDir, "build.json"), JSON.stringify(expectedBuild));
  fs.writeFileSync(path.join(hostDir, ".ready"), `${FAKE_KEY_INFO.key}\n`);

  let ran = 0;
  let fetched = 0;
  const opts = parseEnsureArgs(["--hosts-dir", hostsDir, "--lock-cmd", "zan-chromium-lock"], {
    repoDir: tmp,
    env: {},
    homeDir: tmp,
    existsSync: () => false,
  });
  const res = await ensureMacHost(opts, {
    computeKey: () => FAKE_KEY_INFO,
    run: () => { ran++; return ""; },
    fetchImpl: async () => { fetched++; throw new Error("should not fetch"); },
    existsSync: fs.existsSync,
  });

  assert.equal(res.status, "ready");
  assert.equal(res.cacheHit, "local");
  assert.equal(res.engineKey, FAKE_KEY_INFO.key);
  assert.deepEqual(res.buildJson, expectedBuild);
  assert.equal(ran, 0);
  assert.equal(fetched, 0);
});

test("ensureMacHost local cache hit with --upload-r2 --update-main-pointer uploads missing R2 objects or only updates dev/main.json when R2 already has key", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ensure-local-upload-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));

  const hostsDir = path.join(tmp, "hosts");
  const hostDir = path.join(hostsDir, FAKE_KEY_INFO.key);
  fs.mkdirSync(path.join(hostDir, "Chromium.app", "Contents", "MacOS"), { recursive: true });
  fs.writeFileSync(path.join(hostDir, "Chromium.app", "Contents", "MacOS", "Chromium"), "local-built-host");
  const localBuild = {
    engineKey: FAKE_KEY_INFO.key,
    sha256: "a".repeat(64),
    url: `dev/${FAKE_KEY_INFO.key}/zan-engine-darwin-arm64.tar.gz`,
    build: { schemaVersion: 2, source: "receipt", artifactSha256: "a".repeat(64), zanCommit: FAKE_KEY_INFO.zanCommit },
  };
  fs.writeFileSync(path.join(hostDir, "build.json"), JSON.stringify(localBuild));
  fs.writeFileSync(path.join(hostDir, ".ready"), `${FAKE_KEY_INFO.key}\n`);

  const opts = parseEnsureArgs(
    ["--hosts-dir", hostsDir, "--r2-base-url", "https://r2.test", "--lock-cmd", "zan-chromium-lock", "--upload-r2", "--update-main-pointer"],
    { repoDir: tmp, env: {}, homeDir: tmp, existsSync: () => false },
  );

  // Case A: R2 does not have dev/<key>/build.json yet -> tar local Chromium.app (0 compile, 0 lock) + upload immutable & mutable separately
  const uploadCallsMiss = [];
  let tarEnv = null;
  const resMiss = await ensureMacHost(opts, {
    computeKey: () => FAKE_KEY_INFO,
    fetchImpl: async () => ({ ok: false, status: 404 }),
    env: { CLOUDFLARE_ACCOUNT_ID: "acct", ZAN_ENGINE_CF_API_TOKEN: "tok" },
    existsSync: fs.existsSync,
    run: (cmd, args, runOpts) => {
      assert.notEqual(cmd, "zan-chromium-lock");
      if (cmd === "tar") {
        tarEnv = runOpts?.env || null;
      }
      if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
        const keys = [];
        for (let i = 0; i < args.length; i++) if (args[i] === "--file") keys.push(args[i + 1].slice(args[i + 1].indexOf(":") + 1));
        uploadCallsMiss.push({ args, keys });
        return "";
      }
      return execFileSync(cmd, args, runOpts);
    },
  });
  assert.equal(resMiss.cacheHit, "local");
  assert.equal(resMiss.uploadMethod, "api");
  assert.equal(tarEnv?.COPYFILE_DISABLE, "1");
  assert.equal(resMiss.buildJson.build.artifactSha256, resMiss.buildJson.sha256);
  const persistedLocal = JSON.parse(fs.readFileSync(path.join(hostDir, "build.json"), "utf8"));
  assert.equal(persistedLocal.sha256, resMiss.buildJson.sha256);
  assert.equal(persistedLocal.build.artifactSha256, resMiss.buildJson.sha256);
  const expectedTarKey = `dev/${FAKE_KEY_INFO.key}/zan-engine-darwin-arm64-${resMiss.buildJson.sha256.slice(0, 16)}.tar.gz`;
  assert.equal(resMiss.buildJson.url, expectedTarKey);
  assert.equal(uploadCallsMiss.length, 3);
  assert.ok(uploadCallsMiss[0].args.includes("--allow-overwrite"));
  assert.ok(!uploadCallsMiss[0].args.includes("--cache-control"));
  assert.deepEqual(uploadCallsMiss[0].keys, [expectedTarKey]);
  assert.ok(!uploadCallsMiss[1].args.includes("--allow-overwrite"));
  assert.ok(!uploadCallsMiss[1].args.includes("--cache-control"));
  assert.deepEqual(uploadCallsMiss[1].keys, [`dev/${FAKE_KEY_INFO.key}/build.json`]);
  assert.ok(uploadCallsMiss[2].args.includes("--allow-overwrite"));
  assert.ok(uploadCallsMiss[2].args.includes(NO_CACHE_CONTROL));
  assert.deepEqual(uploadCallsMiss[2].keys, ["dev/main.json"]);

  // Case B: R2 already has valid dev/<key>/build.json -> skip tarball/build.json upload, only update dev/main.json
  const uploadedHit = [];
  let mainPtrWritten = null;
  const remoteAltUrl = { ...localBuild, url: `alt/dev/${FAKE_KEY_INFO.key}/host.tar.gz` };
  const resHit = await ensureMacHost(opts, {
    computeKey: () => FAKE_KEY_INFO,
    fetchImpl: async () => ({ ok: true, status: 200, json: async () => remoteAltUrl }),
    env: { CLOUDFLARE_ACCOUNT_ID: "acct", ZAN_ENGINE_CF_API_TOKEN: "tok" },
    existsSync: fs.existsSync,
    run: (cmd, args) => {
      assert.notEqual(cmd, "zan-chromium-lock");
      assert.notEqual(cmd, "tar");
      if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
        for (let i = 0; i < args.length; i++) {
          if (args[i] === "--file") {
            const spec = args[i + 1];
            const sep = spec.indexOf(":");
            const key = spec.slice(sep + 1);
            uploadedHit.push(key);
            if (key === "dev/main.json") mainPtrWritten = JSON.parse(fs.readFileSync(spec.slice(0, sep), "utf8"));
          }
        }
        return "";
      }
      throw new Error(`unexpected command: ${cmd}`);
    },
  });
  assert.equal(resHit.cacheHit, "local");
  assert.equal(resHit.uploadMethod, "api");
  assert.deepEqual(uploadedHit, ["dev/main.json"]);
  assert.equal(mainPtrWritten.url, remoteAltUrl.url);

  // Case C: R2 probe returns 500 or network error -> fail-closed, never tar or upload
  await assert.rejects(
    ensureMacHost(opts, {
      computeKey: () => FAKE_KEY_INFO,
      fetchImpl: async () => ({ ok: false, status: 503, statusText: "Service Unavailable" }),
      env: { CLOUDFLARE_ACCOUNT_ID: "acct", ZAN_ENGINE_CF_API_TOKEN: "tok" },
      existsSync: fs.existsSync,
      run: () => {
        throw new Error("should not run tar or upload on 5xx probe error");
      },
    }),
    /refusing to re-upload immutable/,
  );
});

test("ensureMacHost R2 cache hit materializes host, skips lock/compile, and updates dev/main.json when requested", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ensure-r2-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));

  const { buf, sha256, size } = makeFakeTarball(tmp, "r2-prebuilt-binary");
  const hostsDir = path.join(tmp, "hosts");
  const remoteBuild = {
    platform: "darwin-arm64",
    engineKey: FAKE_KEY_INFO.key,
    url: `dev/${FAKE_KEY_INFO.key}/zan-engine-darwin-arm64.tar.gz`,
    sha256,
    size,
  };

  const lockCalls = [];
  const fetchUrls = [];
  const uploadedKeys = [];
  const opts = parseEnsureArgs(
    ["--hosts-dir", hostsDir, "--r2-base-url", "https://r2.test", "--lock-cmd", "zan-chromium-lock", "--upload-r2", "--update-main-pointer"],
    { repoDir: tmp, env: {}, homeDir: tmp, existsSync: () => false },
  );

  const res = await ensureMacHost(opts, {
    computeKey: () => FAKE_KEY_INFO,
    env: { CLOUDFLARE_ACCOUNT_ID: "acct", ZAN_ENGINE_CF_API_TOKEN: "tok" },
    run: (cmd, args, runOpts) => {
      if (cmd === "zan-chromium-lock") lockCalls.push(args);
      if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
        for (let i = 0; i < args.length; i++) if (args[i] === "--file") uploadedKeys.push(args[i + 1].slice(args[i + 1].indexOf(":") + 1));
        return "";
      }
      return execFileSync(cmd, args, runOpts);
    },
    fetchImpl: async (url) => {
      fetchUrls.push(url);
      const parsed = new URL(url);
      if (parsed.pathname.endsWith("/build.json")) {
        return { ok: true, status: 200, json: async () => remoteBuild };
      }
      if (parsed.pathname.endsWith("/zan-engine-darwin-arm64.tar.gz")) {
        return { ok: true, status: 200, body: Readable.from([buf]) };
      }
      return { ok: false, status: 404, statusText: "Not Found" };
    },
    existsSync: fs.existsSync,
  });

  assert.equal(res.status, "ready");
  assert.equal(res.cacheHit, "r2");
  assert.equal(res.uploadMethod, "api");
  assert.equal(lockCalls.length, 0);
  assert.deepEqual(uploadedKeys, ["dev/main.json"]);
  assert.equal(fetchUrls.length, 2);
  const probeUrl = new URL(fetchUrls[0]);
  assert.equal(probeUrl.origin + probeUrl.pathname, `https://r2.test/dev/${FAKE_KEY_INFO.key}/build.json`);
  assert.ok(probeUrl.searchParams.get("cb"), "probeRemoteBuildJson must append cb cache-buster");
  assert.equal(fetchUrls[1], `https://r2.test/dev/${FAKE_KEY_INFO.key}/zan-engine-darwin-arm64.tar.gz`);
  assert.equal(
    fs.readFileSync(path.join(hostsDir, FAKE_KEY_INFO.key, "Chromium.app", "Contents", "MacOS", "Chromium"), "utf8"),
    "r2-prebuilt-binary",
  );
  assert.equal(fs.existsSync(path.join(hostsDir, FAKE_KEY_INFO.key, ".ready")), true);
  assert.deepEqual(JSON.parse(fs.readFileSync(path.join(hostsDir, FAKE_KEY_INFO.key, "build.json"), "utf8")), remoteBuild);
});

test("ensureMacHost miss acquires single lock with --label and -- separator, and --nonblock returns busy on exit 75", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ensure-lock-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));

  const hostsDir = path.join(tmp, "hosts");
  const busyOpts = parseEnsureArgs(
    ["--hosts-dir", hostsDir, "--builder-repo", path.join(tmp, "builder"), "--lock-cmd", "/usr/local/bin/zan-chromium-lock", "--nonblock"],
    { repoDir: tmp, env: {}, homeDir: tmp, existsSync: () => false },
  );

  const lockInvocations = [];
  const busyRes = await ensureMacHost(busyOpts, {
    computeKey: () => FAKE_KEY_INFO,
    fetchImpl: async () => ({ ok: false, status: 404 }),
    run: (cmd, args) => {
      lockInvocations.push({ cmd, args });
      const err = new Error("lock busy");
      err.status = LOCK_BUSY_EXIT_CODE;
      throw err;
    },
    existsSync: fs.existsSync,
  });

  assert.equal(busyRes.status, "busy");
  assert.equal(busyRes.engineKey, FAKE_KEY_INFO.key);
  assert.equal(lockInvocations.length, 1);
  assert.equal(lockInvocations[0].cmd, "/usr/local/bin/zan-chromium-lock");
  const args = lockInvocations[0].args;
  assert.deepEqual(args.slice(0, 4), ["--nonblock", "--label", `ensure-${FAKE_KEY_INFO.key}`, "--"]);
  assert.equal(args[4], process.execPath);
  assert.ok(args[5].endsWith("ensure-mac-host.mjs"));
  assert.ok(args.includes("--no-lock"));
  assert.ok(args.includes("--builder-repo"));
  const refIdx = args.indexOf("--ref");
  assert.equal(args[refIdx + 1], FAKE_KEY_INFO.zanCommit, "locked re-entry must pin --ref to 40-char zanCommit");

  // Single-lock re-entry double-check: simulate another waiter materializing hostDir before inner runs
  const normalOpts = parseEnsureArgs(
    ["--hosts-dir", hostsDir, "--lock-cmd", "/usr/local/bin/zan-chromium-lock"],
    { repoDir: tmp, env: {}, homeDir: tmp, existsSync: () => false },
  );
  let innerCalled = 0;
  const doubleCheckRes = await ensureMacHost(normalOpts, {
    computeKey: () => FAKE_KEY_INFO,
    fetchImpl: async () => ({ ok: false, status: 404 }),
    existsSync: fs.existsSync,
    run: (cmd, lockArgs) => {
      innerCalled++;
      assert.equal(cmd, "/usr/local/bin/zan-chromium-lock");
      assert.deepEqual(lockArgs.slice(0, 3), ["--label", `ensure-${FAKE_KEY_INFO.key}`, "--"]);
      const resIdx = lockArgs.indexOf("--result-out");
      assert.ok(resIdx > 0);
      const resultFile = lockArgs[resIdx + 1];
      fs.writeFileSync(
        resultFile,
        JSON.stringify({ status: "ready", cacheHit: "local", engineKey: FAKE_KEY_INFO.key, hostDir: path.join(hostsDir, FAKE_KEY_INFO.key), buildJson: { sha256: "b".repeat(64) } }),
      );
      return "";
    },
  });
  assert.equal(innerCalled, 1);
  assert.equal(doubleCheckRes.status, "ready");
  assert.equal(doubleCheckRes.cacheHit, "local");
});

test("pruneLocalHosts keeps newest N entries plus protected key", (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ensure-lru-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));

  const keys = ["k1", "k2", "k3", "k4", "k5"];
  keys.forEach((k, idx) => {
    const dir = path.join(tmp, k);
    fs.mkdirSync(dir, { recursive: true });
    const ready = path.join(dir, ".ready");
    fs.writeFileSync(ready, k);
    const ts = new Date(1_700_000_000_000 + idx * 10_000);
    fs.utimesSync(ready, ts, ts);
    fs.utimesSync(dir, ts, ts);
  });

  const removed = pruneLocalHosts(tmp, 3, "k1");
  assert.deepEqual(removed.sort(), ["k2", "k3"]);
  assert.deepEqual(fs.readdirSync(tmp).sort(), ["k1", "k4", "k5"]);
});

test("ensureMacHost locked inner miss builds, materializes immutable host, writes build.json, and uploads R2", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ensure-miss-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));

  const { tarPath: templateTar, sha256, size } = makeFakeTarball(tmp, "freshly-built-binary");
  const hostsDir = path.join(tmp, "hosts");
  const opts = parseEnsureArgs(
    [
      "--no-lock",
      "--hosts-dir",
      hostsDir,
      "--chromium-src",
      path.join(tmp, "chromium", "src"),
      "--upload-r2",
      "--update-main-pointer",
    ],
    { repoDir: tmp, env: {}, homeDir: tmp, existsSync: () => false },
  );

  const uploadInvocations = [];
  const expectedUploadScript = path.join(path.dirname(fileURLToPath(import.meta.url)), "upload-engine-r2.mjs");
  const res = await ensureMacHost(opts, {
    computeKey: () => FAKE_KEY_INFO,
    fetchImpl: async () => {
      throw new Error("offline");
    },
    env: {
      CLOUDFLARE_ACCOUNT_ID: "acct-1",
      ZAN_ENGINE_CF_API_TOKEN: "tok-1",
    },
    existsSync: fs.existsSync,
    run: (cmd, args, runOpts) => {
      if (cmd === "git" && args.includes("rev-parse") && args.includes("HEAD")) {
        return `${FAKE_KEY_INFO.zanCommit}\n`;
      }
      if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
        const outIdx = args.indexOf("--out-dir");
        const manIdx = args.indexOf("--manifest-out");
        const verIdx = args.indexOf("--engine-version");
        const outDir = args[outIdx + 1];
        const manOut = args[manIdx + 1];
        const engVer = args[verIdx + 1];
        fs.mkdirSync(outDir, { recursive: true });
        const dstTar = path.join(outDir, `zan-engine-${engVer}-darwin-arm64.tar.gz`);
        fs.copyFileSync(templateTar, dstTar);
        fs.writeFileSync(
          manOut,
          JSON.stringify({
            platform: "darwin-arm64",
            url: `${engVer}/zan-engine-${engVer}-darwin-arm64.tar.gz`,
            sha256,
            size,
            treeSha256: "b".repeat(64),
            symbolsUrl: "",
            build: {
              schemaVersion: 2,
              source: "receipt",
              artifactSha256: sha256,
              zanCommit: FAKE_KEY_INFO.zanCommit,
            },
            deltas: [],
          }),
        );
        return "";
      }
      if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
        assert.equal(args[0], expectedUploadScript, "must invoke current script repo upload-engine-r2.mjs");
        const specs = [];
        for (let i = 0; i < args.length; i++) {
          if (args[i] === "--file") specs.push(args[i + 1]);
        }
        uploadInvocations.push({ args, specs });
        return "";
      }
      return execFileSync(cmd, args, runOpts);
    },
  });

  assert.equal(res.status, "ready");
  assert.equal(res.cacheHit, "miss");
  assert.equal(res.uploadMethod, "api");
  assert.equal(res.buildJson.engineKey, FAKE_KEY_INFO.key);
  assert.equal(res.buildJson.sha256, sha256);
  const expectedMissTarKey = `dev/${FAKE_KEY_INFO.key}/zan-engine-darwin-arm64-${sha256.slice(0, 16)}.tar.gz`;
  assert.equal(res.buildJson.url, expectedMissTarKey);
  assert.equal(
    fs.readFileSync(path.join(hostsDir, FAKE_KEY_INFO.key, "Chromium.app", "Contents", "MacOS", "Chromium"), "utf8"),
    "freshly-built-binary",
  );
  assert.equal(fs.existsSync(path.join(hostsDir, FAKE_KEY_INFO.key, ".ready")), true);
  assert.equal(uploadInvocations.length, 3);
  assert.ok(uploadInvocations[0].args.includes("--allow-overwrite"));
  assert.ok(!uploadInvocations[0].args.includes("--cache-control"));
  assert.deepEqual(
    uploadInvocations[0].specs.map((s) => s.slice(s.indexOf(":") + 1)),
    [expectedMissTarKey],
  );
  assert.ok(!uploadInvocations[1].args.includes("--allow-overwrite"));
  assert.ok(!uploadInvocations[1].args.includes("--cache-control"));
  const uploadedBuildJsonLocalPath = uploadInvocations[1].specs[0].slice(0, uploadInvocations[1].specs[0].indexOf(":"));
  assert.notEqual(
    path.resolve(uploadedBuildJsonLocalPath),
    path.resolve(path.join(hostsDir, FAKE_KEY_INFO.key, "build.json")),
    "miss path must upload buildStage/build.json, never hostDir/build.json",
  );
  assert.deepEqual(
    uploadInvocations[1].specs.map((s) => s.slice(s.indexOf(":") + 1)),
    [`dev/${FAKE_KEY_INFO.key}/build.json`],
  );
  assert.ok(uploadInvocations[2].args.includes("--allow-overwrite"));
  assert.ok(uploadInvocations[2].args.includes(NO_CACHE_CONTROL));
  assert.deepEqual(
    uploadInvocations[2].specs.map((s) => s.slice(s.indexOf(":") + 1)),
    ["dev/main.json"],
  );
});

test("ensureMacHost retries cleanly after tarball upload succeeds and build.json upload fails (no engineKey deadlock)", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ensure-retry-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const hostsDir = path.join(tmp, "hosts");
  const hostDir = path.join(hostsDir, FAKE_KEY_INFO.key);
  fs.mkdirSync(path.join(hostDir, "Chromium.app", "Contents", "MacOS"), { recursive: true });
  fs.writeFileSync(path.join(hostDir, "Chromium.app", "Contents", "MacOS", "Chromium"), "retry-binary");
  fs.writeFileSync(
    path.join(hostDir, "build.json"),
    JSON.stringify({ engineKey: FAKE_KEY_INFO.key, sha256: "a".repeat(64), url: `dev/${FAKE_KEY_INFO.key}/old.tar.gz` }),
  );
  fs.writeFileSync(path.join(hostDir, ".ready"), `${FAKE_KEY_INFO.key}\n`);

  const opts = parseEnsureArgs(
    ["--no-lock", "--hosts-dir", hostsDir, "--r2-base-url", "https://r2.test", "--upload-r2", "--update-main-pointer"],
    { repoDir: tmp, env: {}, homeDir: tmp, existsSync: () => false },
  );

  // Simulated R2 store: rejects non---allow-overwrite PUT if key already exists.
  const r2Store = new Set();
  let failBuildJsonOnce = true;
  const runUpload = (cmd, args, runOpts) => {
    if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
      const allowOverwrite = args.includes("--allow-overwrite");
      const cacheIdx = args.indexOf("--cache-control");
      const cacheControl = cacheIdx >= 0 ? args[cacheIdx + 1] : DEFAULT_CACHE_CONTROL;
      for (let i = 0; i < args.length; i++) {
        if (args[i] !== "--file") continue;
        const spec = args[i + 1];
        const key = spec.slice(spec.indexOf(":") + 1);
        if (key.endsWith("/build.json")) {
          assert.equal(allowOverwrite, false, "build.json must never pass --allow-overwrite");
          assert.equal(cacheControl, DEFAULT_CACHE_CONTROL);
          if (failBuildJsonOnce) {
            failBuildJsonOnce = false;
            throw new Error("simulated transient R2 503 on build.json");
          }
        } else if (key === "dev/main.json") {
          assert.equal(allowOverwrite, true);
          assert.equal(cacheControl, NO_CACHE_CONTROL);
        } else {
          assert.match(key, new RegExp(`^dev/${FAKE_KEY_INFO.key}/zan-engine-darwin-arm64-[0-9a-f]{16}\\.tar\\.gz$`));
          assert.equal(allowOverwrite, true, "content-addressed tarball must allow idempotent retry");
          assert.equal(cacheControl, DEFAULT_CACHE_CONTROL);
        }
        if (!allowOverwrite && r2Store.has(key)) {
          throw new Error(`Refusing to overwrite existing immutable R2 object: ${key}`);
        }
        r2Store.add(key);
      }
      return "";
    }
    return execFileSync(cmd, args, runOpts);
  };

  // Attempt 1: tarball uploaded to R2, then build.json fails transiently.
  await assert.rejects(
    ensureMacHost(opts, {
      computeKey: () => FAKE_KEY_INFO,
      fetchImpl: async () => ({ ok: false, status: 404 }),
      env: { CLOUDFLARE_ACCOUNT_ID: "acct", ZAN_ENGINE_CF_API_TOKEN: "tok" },
      existsSync: fs.existsSync,
      run: runUpload,
    }),
    /simulated transient R2 503/,
  );
  assert.equal(r2Store.size, 1, "tarball was uploaded before build.json failed");

  // Attempt 2: retry must succeed cleanly without deadlocking on the already-uploaded tarball.
  const retryRes = await ensureMacHost(opts, {
    computeKey: () => FAKE_KEY_INFO,
    fetchImpl: async () => ({ ok: false, status: 404 }),
    env: { CLOUDFLARE_ACCOUNT_ID: "acct", ZAN_ENGINE_CF_API_TOKEN: "tok" },
    existsSync: fs.existsSync,
    run: runUpload,
  });
  assert.equal(retryRes.status, "ready");
  assert.equal(retryRes.uploadMethod, "api");
  assert.ok(r2Store.has(`dev/${FAKE_KEY_INFO.key}/build.json`));
  assert.ok(r2Store.has("dev/main.json"));
});

test("ensureMacHost P0 guards reject HEAD mismatch without --builder-repo and snippet.build.zanCommit mismatch", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ensure-p0-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const hostsDir = path.join(tmp, "hosts");
  const { tarPath: templateTar, sha256, size } = makeFakeTarball(tmp, "p0-test");

  // 1. HEAD !== keyInfo.zanCommit without --builder-repo -> throws before calling build-mac-host.mjs
  const optsHead = parseEnsureArgs(["--no-lock", "--ref", "origin/main", "--hosts-dir", hostsDir], {
    repoDir: tmp,
    env: {},
    homeDir: tmp,
    existsSync: () => false,
  });
  await assert.rejects(
    ensureMacHost(optsHead, {
      computeKey: () => FAKE_KEY_INFO,
      fetchImpl: async () => ({ ok: false, status: 404 }),
      existsSync: fs.existsSync,
      run: (cmd, args) => {
        if (cmd === "git" && args.includes("rev-parse")) return `${"9".repeat(40)}\n`;
        throw new Error(`should not invoke ${cmd}`);
      },
    }),
    /git checkout .* or pass --builder-repo/,
  );

  // 2. snippet.build.zanCommit !== keyInfo.zanCommit -> throws before materialize or upload
  const optsSnippet = parseEnsureArgs(["--no-lock", "--hosts-dir", hostsDir, "--upload-r2"], {
    repoDir: tmp,
    env: {},
    homeDir: tmp,
    existsSync: () => false,
  });
  await assert.rejects(
    ensureMacHost(optsSnippet, {
      computeKey: () => FAKE_KEY_INFO,
      fetchImpl: async () => ({ ok: false, status: 404 }),
      env: { CLOUDFLARE_ACCOUNT_ID: "acct", ZAN_ENGINE_CF_API_TOKEN: "tok" },
      existsSync: fs.existsSync,
      run: (cmd, args) => {
        if (cmd === "git" && args.includes("rev-parse")) return `${FAKE_KEY_INFO.zanCommit}\n`;
        if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
          const outDir = args[args.indexOf("--out-dir") + 1];
          const manOut = args[args.indexOf("--manifest-out") + 1];
          const engVer = args[args.indexOf("--engine-version") + 1];
          fs.mkdirSync(outDir, { recursive: true });
          fs.copyFileSync(templateTar, path.join(outDir, `zan-engine-${engVer}-darwin-arm64.tar.gz`));
          fs.writeFileSync(
            manOut,
            JSON.stringify({
              platform: "darwin-arm64",
              sha256,
              size,
              build: { schemaVersion: 2, source: "receipt", artifactSha256: sha256, zanCommit: "9".repeat(40) },
            }),
          );
          return "";
        }
        throw new Error(`should not materialize or upload: ${cmd}`);
      },
    }),
    /does not match expected/,
  );
  assert.equal(fs.existsSync(path.join(hostsDir, FAKE_KEY_INFO.key)), false);
});

test("ensureMacHost locked re-entry fails closed when resultOut is missing and only maps exit 75 to busy in --nonblock mode", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ensure-lock-guard-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const hostsDir = path.join(tmp, "hosts");

  const blockingOpts = parseEnsureArgs(["--hosts-dir", hostsDir, "--lock-cmd", "/usr/local/bin/zan-chromium-lock"], {
    repoDir: tmp,
    env: {},
    homeDir: tmp,
    existsSync: () => false,
  });

  // Missing resultOutPath -> throws (never fakes status: ready)
  await assert.rejects(
    ensureMacHost(blockingOpts, {
      computeKey: () => FAKE_KEY_INFO,
      fetchImpl: async () => ({ ok: false, status: 404 }),
      existsSync: fs.existsSync,
      run: () => "",
    }),
    /without writing result file/,
  );

  // Blocking mode receiving exit 75 -> throws original error (not busy)
  await assert.rejects(
    ensureMacHost(blockingOpts, {
      computeKey: () => FAKE_KEY_INFO,
      fetchImpl: async () => ({ ok: false, status: 404 }),
      existsSync: fs.existsSync,
      run: () => {
        const err = new Error("child exited 75");
        err.status = LOCK_BUSY_EXIT_CODE;
        throw err;
      },
    }),
    /child exited 75/,
  );
});

test("ensureMacHost CLI suppresses stdout JSON when --result-out is set", (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ensure-cli-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const resultOut = path.join(tmp, "result.json");
  const scriptPath = path.join(path.dirname(fileURLToPath(import.meta.url)), "ensure-mac-host.mjs");
  const hostsDir = path.join(tmp, "hosts");
  const stdout = execFileSync(
    process.execPath,
    [scriptPath, "--dry-run", "--hosts-dir", hostsDir, "--result-out", resultOut],
    { encoding: "utf8" },
  );
  // In --dry-run ensureMacHost logs plan; verify with local hit (--no-lock) that stdout is empty when --result-out is set
  const dryPlan = JSON.parse(fs.readFileSync(resultOut, "utf8"));
  assert.equal(dryPlan.status, "dry-run");
  assert.ok(stdout.length > 0);

  const hostDir = path.join(hostsDir, dryPlan.engineKey);
  fs.mkdirSync(path.join(hostDir, "Chromium.app", "Contents", "MacOS"), { recursive: true });
  fs.writeFileSync(path.join(hostDir, "build.json"), JSON.stringify({ sha256: "a".repeat(64), url: "dev/x/host.tar.gz" }));
  fs.writeFileSync(path.join(hostDir, ".ready"), `${dryPlan.engineKey}\n`);

  const resultOut2 = path.join(tmp, "result2.json");
  const quietOut = execFileSync(
    process.execPath,
    [scriptPath, "--no-lock", "--hosts-dir", hostsDir, "--result-out", resultOut2],
    { encoding: "utf8" },
  );
  assert.equal(quietOut, "");
  assert.equal(JSON.parse(fs.readFileSync(resultOut2, "utf8")).status, "ready");
});

test("materializeHostFromTarball verifies Chromium.app, preserves concurrent winner, and recovers stale dir", (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ensure-mat-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const hostsDir = path.join(tmp, "hosts");
  const buildJson = { sha256: "a".repeat(64), url: "dev/k/host.tar.gz" };

  // 1. Missing Chromium.app -> throws and cleans up stageDir
  const badSrc = path.join(tmp, "bad-src");
  fs.mkdirSync(badSrc, { recursive: true });
  fs.writeFileSync(path.join(badSrc, "not-chromium.txt"), "oops");
  const badTar = path.join(tmp, "bad.tar.gz");
  execFileSync("tar", ["-C", badSrc, "-czf", badTar, "not-chromium.txt"]);
  assert.throws(
    () => materializeHostFromTarball(badTar, hostsDir, "badkey", buildJson, execFileSync),
    /did not extract Chromium\.app/,
  );
  assert.equal(fs.existsSync(path.join(hostsDir, "badkey")), false);

  // 2. Concurrent winner: renameSync throws ENOTEMPTY while hostDir is already ready -> keeps winner intact
  const { tarPath } = makeFakeTarball(tmp, "loser-bytes");
  const winnerDir = path.join(hostsDir, "racekey");
  const fsWithRace = {
    ...fs,
    renameSync: (src, dst) => {
      if (dst === winnerDir) {
        fs.mkdirSync(path.join(winnerDir, "Chromium.app", "Contents", "MacOS"), { recursive: true });
        fs.writeFileSync(path.join(winnerDir, "Chromium.app", "Contents", "MacOS", "Chromium"), "winner-bytes");
        fs.writeFileSync(path.join(winnerDir, "build.json"), JSON.stringify(buildJson));
        fs.writeFileSync(path.join(winnerDir, ".ready"), "racekey\n");
        const err = new Error("directory not empty");
        err.code = "ENOTEMPTY";
        throw err;
      }
      return fs.renameSync(src, dst);
    },
  };
  const ret = materializeHostFromTarball(tarPath, hostsDir, "racekey", buildJson, execFileSync, { fsImpl: fsWithRace });
  assert.equal(ret, winnerDir);
  assert.equal(fs.readFileSync(path.join(winnerDir, "Chromium.app", "Contents", "MacOS", "Chromium"), "utf8"), "winner-bytes");

  // 3. Stale non-ready hostDir -> moved aside and replaced cleanly
  const staleKey = "stalekey";
  const staleTarget = path.join(hostsDir, staleKey);
  fs.mkdirSync(staleTarget, { recursive: true });
  fs.writeFileSync(path.join(staleTarget, "partial.tmp"), "incomplete");
  materializeHostFromTarball(tarPath, hostsDir, staleKey, buildJson, execFileSync);
  assert.equal(fs.readFileSync(path.join(staleTarget, "Chromium.app", "Contents", "MacOS", "Chromium"), "utf8"), "loser-bytes");
  assert.equal(fs.existsSync(path.join(staleTarget, ".ready")), true);
});

test("pruneLocalHosts skips concurrent ENOENT on statSync and rmSync", (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ensure-prune-race-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  for (const k of ["a", "b", "c"]) {
    fs.mkdirSync(path.join(tmp, k), { recursive: true });
    fs.writeFileSync(path.join(tmp, k, ".ready"), k);
  }
  const enoent = () => Object.assign(new Error("gone"), { code: "ENOENT" });
  const racingFs = {
    ...fs,
    statSync: (p) => {
      if (p.includes(`${path.sep}a`)) throw enoent();
      return fs.statSync(p);
    },
    rmSync: (p, opts) => {
      if (p.endsWith(`${path.sep}b`)) throw enoent();
      return fs.rmSync(p, opts);
    },
  };
  const removed = pruneLocalHosts(tmp, 1, "c", { fsImpl: racingFs });
  assert.deepEqual(removed, []);
});

test("wrangler fallback passes --content-type and --cache-control for immutable and mutable objects", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ensure-wrangler-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const hostsDir = path.join(tmp, "hosts");
  const hostDir = path.join(hostsDir, FAKE_KEY_INFO.key);
  fs.mkdirSync(path.join(hostDir, "Chromium.app", "Contents", "MacOS"), { recursive: true });
  fs.writeFileSync(path.join(hostDir, "Chromium.app", "Contents", "MacOS", "Chromium"), "wrangler-test");
  fs.writeFileSync(path.join(hostDir, "build.json"), JSON.stringify({ sha256: "a".repeat(64), url: `dev/${FAKE_KEY_INFO.key}/zan-engine-darwin-arm64.tar.gz` }));
  fs.writeFileSync(path.join(hostDir, ".ready"), `${FAKE_KEY_INFO.key}\n`);

  const opts = parseEnsureArgs(["--hosts-dir", hostsDir, "--no-lock", "--update-main-pointer"], {
    repoDir: tmp,
    env: {},
    homeDir: tmp,
    existsSync: () => false,
  });
  const wranglerCalls = [];
  const wranglerRunOpts = [];
  const res = await ensureMacHost(opts, {
    computeKey: () => FAKE_KEY_INFO,
    fetchImpl: async () => ({ ok: false, status: 404 }),
    env: {
      PATH: `/opt/wrangler${path.delimiter}${process.env.PATH || "/usr/bin:/bin"}`,
      HOME: "/tmp/test-home",
      SENTRY_AUTH_TOKEN: "dummy-sentry-token",
    },
    existsSync: (p) => p === "/opt/wrangler/wrangler" || fs.existsSync(p),
    run: (cmd, args, runOpts) => {
      if (cmd === "/opt/wrangler/wrangler") {
        wranglerCalls.push(args);
        wranglerRunOpts.push({
          cwd: runOpts?.cwd,
          cwdExisted: Boolean(runOpts?.cwd && fs.existsSync(runOpts.cwd)),
          env: runOpts?.env,
        });
        return "";
      }
      return execFileSync(cmd, args, runOpts);
    },
  });
  assert.equal(res.uploadMethod, "wrangler");
  assert.equal(wranglerCalls.length, 3);
  assert.equal(wranglerCalls[0][wranglerCalls[0].indexOf("--content-type") + 1], "application/gzip");
  assert.equal(wranglerCalls[0][wranglerCalls[0].indexOf("--cache-control") + 1], DEFAULT_CACHE_CONTROL);
  assert.equal(wranglerCalls[1][wranglerCalls[1].indexOf("--content-type") + 1], "application/json");
  assert.equal(wranglerCalls[1][wranglerCalls[1].indexOf("--cache-control") + 1], DEFAULT_CACHE_CONTROL);
  assert.equal(wranglerCalls[2][wranglerCalls[2].indexOf("--content-type") + 1], "application/json");
  assert.equal(wranglerCalls[2][wranglerCalls[2].indexOf("--cache-control") + 1], NO_CACHE_CONTROL);
  assert.equal(wranglerRunOpts.length, 3);
  for (const rec of wranglerRunOpts) {
    assert.ok(rec.cwd && path.basename(rec.cwd).startsWith("zan-wrangler-"));
    assert.notEqual(path.resolve(rec.cwd), path.resolve(opts.repoDir), "wrangler cwd must not be the repo dir");
    assert.equal(rec.cwdExisted, true);
    assert.equal(fs.existsSync(rec.cwd), false, "wrangler temp cwd must be cleaned up after upload");
    assert.equal("SENTRY_AUTH_TOKEN" in rec.env, false, "SENTRY_AUTH_TOKEN must be stripped from wrangler env");
    assert.equal(rec.env.HOME, "/tmp/test-home");
  }

  // Verify temp cwd is also cleaned up when wrangler throws
  let failedCwd = "";
  await assert.rejects(
    ensureMacHost(opts, {
      computeKey: () => FAKE_KEY_INFO,
      fetchImpl: async () => ({ ok: false, status: 404 }),
      env: {
        PATH: `/opt/wrangler${path.delimiter}${process.env.PATH || "/usr/bin:/bin"}`,
        SENTRY_AUTH_TOKEN: "dummy-sentry-token",
      },
      existsSync: (p) => p === "/opt/wrangler/wrangler" || fs.existsSync(p),
      run: (cmd, args, runOpts) => {
        if (cmd === "/opt/wrangler/wrangler") {
          failedCwd = runOpts?.cwd || "";
          assert.equal(fs.existsSync(failedCwd), true);
          throw new Error("wrangler put failed");
        }
        return execFileSync(cmd, args, runOpts);
      },
    }),
    /wrangler put failed/,
  );
  assert.ok(failedCwd && path.basename(failedCwd).startsWith("zan-wrangler-"));
  assert.equal(fs.existsSync(failedCwd), false, "wrangler temp cwd must be cleaned up on error");

  // Verify relative PATH (./bin) and relative TMPDIR resolve wranglerBin and --file to absolute paths readable from tmpCwd
  const relRoot = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ensure-rel-"));
  const origCwd = process.cwd();
  const origTmpdir = process.env.TMPDIR;
  try {
    const relBinDir = path.join(relRoot, "bin");
    fs.mkdirSync(relBinDir, { recursive: true });
    const relWrangler = path.join(relBinDir, "wrangler");
    fs.writeFileSync(relWrangler, "#!/bin/sh\nexit 0\n");
    fs.chmodSync(relWrangler, 0o755);

    process.chdir(relRoot);
    const realRelRoot = fs.realpathSync(relRoot);
    const foundWrangler = findInPath("wrangler", { env: { PATH: `./bin${path.delimiter}/usr/bin` } });
    assert.equal(path.isAbsolute(foundWrangler), true);
    assert.equal(foundWrangler, path.join(realRelRoot, "bin", "wrangler"));

    process.env.TMPDIR = ".";
    const relCalls = [];
    const relRes = await ensureMacHost(opts, {
      computeKey: () => FAKE_KEY_INFO,
      fetchImpl: async () => ({ ok: false, status: 404 }),
      env: {
        PATH: `./bin${path.delimiter}${process.env.PATH || "/usr/bin:/bin"}`,
        SENTRY_AUTH_TOKEN: "dummy-sentry-token",
      },
      existsSync: fs.existsSync,
      run: (cmd, args, runOpts) => {
        if (cmd === foundWrangler) {
          const fileArg = args[args.indexOf("--file") + 1];
          relCalls.push({
            cmd,
            fileArg,
            cwd: runOpts?.cwd,
            readableFromChildCwd: fs.existsSync(path.resolve(runOpts.cwd, fileArg)),
          });
          return "";
        }
        return execFileSync(cmd, args, runOpts);
      },
    });
    assert.equal(relRes.uploadMethod, "wrangler");
    assert.equal(relCalls.length, 3);
    for (const c of relCalls) {
      assert.equal(path.isAbsolute(c.cmd), true);
      assert.equal(c.cmd, path.join(realRelRoot, "bin", "wrangler"));
      assert.equal(path.isAbsolute(c.fileArg), true);
      assert.equal(path.isAbsolute(c.cwd), true);
      assert.equal(c.readableFromChildCwd, true);
      assert.equal(fs.existsSync(c.cwd), false);
    }
  } finally {
    process.chdir(origCwd);
    if (origTmpdir === undefined) delete process.env.TMPDIR;
    else process.env.TMPDIR = origTmpdir;
    fs.rmSync(relRoot, { recursive: true, force: true });
  }

  // Also verify probeRemoteBuildJson state discrimination and cb= cache-busting directly
  let probedUrl = "";
  assert.deepEqual(
    await probeRemoteBuildJson("https://r2.test/dev/k/build.json", async (u) => {
      probedUrl = u;
      return { ok: false, status: 404 };
    }),
    { state: "missing" },
  );
  assert.ok(new URL(probedUrl).searchParams.get("cb"), "probeRemoteBuildJson must include cb= query param");
  assert.equal((await probeRemoteBuildJson("https://r2.test/dev/k/build.json", async () => ({ ok: false, status: 500 }))).state, "error");
  assert.equal((await probeRemoteBuildJson("https://r2.test/dev/k/build.json", async () => ({ ok: true, status: 200, json: async () => ({ bad: true }) }))).state, "error");
});

test("ensureMacHost --allow-args-change defaults false and forwards through lock re-entry and build-mac-host.mjs", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ensure-allow-args-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const hostsDir = path.join(tmp, "hosts");

  const defOpts = parseEnsureArgs(["--no-lock", "--hosts-dir", hostsDir], { repoDir: tmp, env: {}, homeDir: tmp, existsSync: () => false });
  assert.equal(defOpts.allowArgsChange, false);
  assert.equal(buildLockedReenterArgs(defOpts, "k1", path.join(tmp, "r.json")).includes("--allow-args-change"), false);

  const allowOpts = parseEnsureArgs(["--no-lock", "--hosts-dir", hostsDir, "--allow-args-change"], {
    repoDir: tmp,
    env: {},
    homeDir: tmp,
    existsSync: () => false,
  });
  assert.equal(allowOpts.allowArgsChange, true);
  assert.ok(buildLockedReenterArgs(allowOpts, "k1", path.join(tmp, "r.json")).includes("--allow-args-change"));

  for (const allowArgsChange of [false, true]) {
    const buildMacArgs = [];
    const opts = parseEnsureArgs(
      ["--no-lock", "--hosts-dir", hostsDir, "--r2-base-url", "https://r2.test", ...(allowArgsChange ? ["--allow-args-change"] : [])],
      { repoDir: tmp, env: {}, homeDir: tmp, existsSync: () => false },
    );
    await assert.rejects(
      ensureMacHost(opts, {
        computeKey: () => FAKE_KEY_INFO,
        fetchImpl: async () => ({ ok: false, status: 404 }),
        existsSync: fs.existsSync,
        run: (cmd, args) => {
          if (cmd === "git" && args.includes("rev-parse")) return `${FAKE_KEY_INFO.zanCommit}\n`;
          if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
            buildMacArgs.push(args);
            throw new Error("STOP_AFTER_BUILD_MAC_HOST");
          }
          return "";
        },
        log: () => {},
        env: {},
      }),
      /STOP_AFTER_BUILD_MAC_HOST/,
    );
    assert.equal(buildMacArgs.length, 1);
    assert.equal(buildMacArgs[0].includes("--allow-args-change"), allowArgsChange);
  }
});
