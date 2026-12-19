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
  ensureMacHost,
  parseEnsureArgs,
  pruneLocalHosts,
} from "./ensure-mac-host.mjs";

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
  const localBuild = { engineKey: FAKE_KEY_INFO.key, sha256: "a".repeat(64), url: `dev/${FAKE_KEY_INFO.key}/zan-engine-darwin-arm64.tar.gz` };
  fs.writeFileSync(path.join(hostDir, "build.json"), JSON.stringify(localBuild));
  fs.writeFileSync(path.join(hostDir, ".ready"), `${FAKE_KEY_INFO.key}\n`);

  const opts = parseEnsureArgs(
    ["--hosts-dir", hostsDir, "--r2-base-url", "https://r2.test", "--lock-cmd", "zan-chromium-lock", "--upload-r2", "--update-main-pointer"],
    { repoDir: tmp, env: {}, homeDir: tmp, existsSync: () => false },
  );

  // Case A: R2 does not have dev/<key>/build.json yet -> tar local Chromium.app (0 compile, 0 lock) + upload all 3 objects
  const uploadedMiss = [];
  const resMiss = await ensureMacHost(opts, {
    computeKey: () => FAKE_KEY_INFO,
    fetchImpl: async () => ({ ok: false, status: 404 }),
    env: { CLOUDFLARE_ACCOUNT_ID: "acct", ZAN_ENGINE_CF_API_TOKEN: "tok" },
    existsSync: fs.existsSync,
    run: (cmd, args, runOpts) => {
      assert.notEqual(cmd, "zan-chromium-lock");
      if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
        for (let i = 0; i < args.length; i++) if (args[i] === "--file") uploadedMiss.push(args[i + 1].slice(args[i + 1].indexOf(":") + 1));
        return "";
      }
      return execFileSync(cmd, args, runOpts);
    },
  });
  assert.equal(resMiss.cacheHit, "local");
  assert.equal(resMiss.uploadMethod, "api");
  assert.deepEqual(uploadedMiss, [
    `dev/${FAKE_KEY_INFO.key}/zan-engine-darwin-arm64.tar.gz`,
    `dev/${FAKE_KEY_INFO.key}/build.json`,
    "dev/main.json",
  ]);

  // Case B: R2 already has valid dev/<key>/build.json -> skip tarball/build.json upload, only update dev/main.json
  const uploadedHit = [];
  const resHit = await ensureMacHost(opts, {
    computeKey: () => FAKE_KEY_INFO,
    fetchImpl: async () => ({ ok: true, status: 200, json: async () => localBuild }),
    env: { CLOUDFLARE_ACCOUNT_ID: "acct", ZAN_ENGINE_CF_API_TOKEN: "tok" },
    existsSync: fs.existsSync,
    run: (cmd, args) => {
      assert.notEqual(cmd, "zan-chromium-lock");
      assert.notEqual(cmd, "tar");
      if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
        for (let i = 0; i < args.length; i++) if (args[i] === "--file") uploadedHit.push(args[i + 1].slice(args[i + 1].indexOf(":") + 1));
        return "";
      }
      throw new Error(`unexpected command: ${cmd}`);
    },
  });
  assert.equal(resHit.cacheHit, "local");
  assert.equal(resHit.uploadMethod, "api");
  assert.deepEqual(uploadedHit, ["dev/main.json"]);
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
      if (url.endsWith("/build.json")) {
        return { ok: true, status: 200, json: async () => remoteBuild };
      }
      if (url.endsWith("/zan-engine-darwin-arm64.tar.gz")) {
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
  assert.deepEqual(fetchUrls, [
    `https://r2.test/dev/${FAKE_KEY_INFO.key}/build.json`,
    `https://r2.test/dev/${FAKE_KEY_INFO.key}/zan-engine-darwin-arm64.tar.gz`,
  ]);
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

  const uploadedSpecs = [];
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
            build: { schemaVersion: 2, source: "receipt", artifactSha256: sha256 },
            deltas: [],
          }),
        );
        return "";
      }
      if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
        assert.ok(args.includes("--allow-overwrite"));
        for (let i = 0; i < args.length; i++) {
          if (args[i] === "--file") uploadedSpecs.push(args[i + 1]);
        }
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
  assert.equal(res.buildJson.url, `dev/${FAKE_KEY_INFO.key}/zan-engine-darwin-arm64.tar.gz`);
  assert.equal(
    fs.readFileSync(path.join(hostsDir, FAKE_KEY_INFO.key, "Chromium.app", "Contents", "MacOS", "Chromium"), "utf8"),
    "freshly-built-binary",
  );
  assert.equal(fs.existsSync(path.join(hostsDir, FAKE_KEY_INFO.key, ".ready")), true);
  assert.deepEqual(
    uploadedSpecs.map((s) => s.slice(s.indexOf(":") + 1)),
    [
      `dev/${FAKE_KEY_INFO.key}/zan-engine-darwin-arm64.tar.gz`,
      `dev/${FAKE_KEY_INFO.key}/build.json`,
      "dev/main.json",
    ],
  );
});
