import assert from "node:assert/strict";
import crypto from "node:crypto";
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { Readable } from "node:stream";
import test from "node:test";
import { fileURLToPath } from "node:url";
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
const API_ENV = { CLOUDFLARE_ACCOUNT_ID: "acct", ZAN_ENGINE_CF_API_TOKEN: "tok" };

function makeFakeTarball(tmpDir, content = "zan-mac-host-binary") {
  const src = path.join(tmpDir, "src");
  const bin = path.join(src, "Chromium.app", "Contents", "MacOS", "Chromium");
  fs.mkdirSync(path.dirname(bin), { recursive: true });
  fs.writeFileSync(bin, content);
  const tarPath = path.join(tmpDir, "host.tar.gz");
  execFileSync("tar", ["-C", src, "-czf", tarPath, "Chromium.app"]);
  const buf = fs.readFileSync(tarPath);
  return { tarPath, buf, sha256: crypto.createHash("sha256").update(buf).digest("hex"), size: buf.length };
}

function seedLocalHost(hostsDir, key = FAKE_KEY_INFO.key, { binary = "local-built-host", buildJson } = {}) {
  const hostDir = path.join(hostsDir, key);
  fs.mkdirSync(path.join(hostDir, "Chromium.app", "Contents", "MacOS"), { recursive: true });
  fs.writeFileSync(path.join(hostDir, "Chromium.app", "Contents", "MacOS", "Chromium"), binary);
  const meta = buildJson ?? {
    engineKey: key, sha256: "a".repeat(64), url: `dev/${key}/zan-engine-darwin-arm64.tar.gz`,
    build: { schemaVersion: 2, source: "receipt", artifactSha256: "a".repeat(64), zanCommit: FAKE_KEY_INFO.zanCommit },
  };
  fs.writeFileSync(path.join(hostDir, "build.json"), JSON.stringify(meta));
  fs.writeFileSync(path.join(hostDir, ".ready"), `${key}\n`);
  return { hostDir, meta };
}

function extractUploadSpecs(args) {
  const specs = [];
  for (let i = 0; i < args.length; i++) if (args[i] === "--file") specs.push(args[i + 1]);
  return specs;
}

const mkOpts = (tmp, extra = []) => parseEnsureArgs(extra, { repoDir: tmp, env: {}, homeDir: tmp, existsSync: () => false });

test("parseEnsureArgs resolves defaults, lock detection, --no-lock, --update-main-pointer, and --allow-args-change", () => {
  const detected = parseEnsureArgs([], { repoDir: "/repo", env: { PATH: "/usr/local/bin:/opt/bin" }, homeDir: "/Users/alice", existsSync: (p) => p === "/opt/bin/zan-chromium-lock" });
  assert.equal(detected.lockCmd, "/opt/bin/zan-chromium-lock");
  assert.equal(detected.hostsDir, "/Users/alice/zan-hosts");
  assert.equal(detected.maxLocalHosts, 10);
  assert.equal(detected.allowArgsChange, false);
  assert.equal(buildLockedReenterArgs(detected, "k1", "/tmp/r.json").includes("--allow-args-change"), false);

  const disabled = parseEnsureArgs(["--no-lock", "--nonblock", "--max-local-hosts=5", "--update-main-pointer", "--allow-args-change"], { repoDir: "/repo", env: { PATH: "/opt/bin" }, homeDir: "/Users/alice", existsSync: () => true });
  assert.equal(disabled.lockCmd, "");
  assert.equal(disabled.nonblock, true);
  assert.equal(disabled.maxLocalHosts, 5);
  assert.equal(disabled.uploadR2, true);
  assert.equal(disabled.updateMainPointer, true);
  assert.equal(disabled.allowArgsChange, true);
  assert.ok(buildLockedReenterArgs(disabled, "k1", "/tmp/r.json").includes("--allow-args-change"));

  assert.equal(parseEnsureArgs([], { repoDir: "/repo", env: { PATH: "/usr/bin" }, homeDir: "/Users/alice", existsSync: (p) => p === "/Users/alice/.local/bin/zan-chromium-lock" }).lockCmd, "/Users/alice/.local/bin/zan-chromium-lock");
  assert.equal(parseEnsureArgs(["--lock-cmd", "~/custom/lock"], { repoDir: "/repo", env: { PATH: "" }, homeDir: "/Users/alice", existsSync: () => false }).lockCmd, "/Users/alice/custom/lock");
});

test("ensureMacHost local cache hit: skips lock/network when --upload-r2 off; uploads missing R2 objects or only dev/main.json; fails closed on 5xx", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ensure-local-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const hostsDir = path.join(tmp, "hosts");
  const { hostDir, meta } = seedLocalHost(hostsDir);

  // Offline local hit (no --upload-r2)
  let ran = 0, fetched = 0;
  const offline = await ensureMacHost(mkOpts(tmp, ["--hosts-dir", hostsDir, "--lock-cmd", "zan-chromium-lock"]), {
    computeKey: () => FAKE_KEY_INFO, run: () => { ran++; return ""; },
    fetchImpl: async () => { fetched++; throw new Error("should not fetch"); }, existsSync: fs.existsSync,
  });
  assert.equal(offline.status, "ready");
  assert.equal(offline.cacheHit, "local");
  assert.deepEqual(offline.buildJson, meta);
  assert.equal(ran, 0);
  assert.equal(fetched, 0);

  const uploadOpts = mkOpts(tmp, ["--hosts-dir", hostsDir, "--r2-base-url", "https://r2.test", "--lock-cmd", "zan-chromium-lock", "--upload-r2", "--update-main-pointer"]);

  // Case A: R2 miss -> tar local Chromium.app + upload tarball, build.json, dev/main.json
  const missCalls = [];
  let tarEnv = null;
  const resMiss = await ensureMacHost(uploadOpts, {
    computeKey: () => FAKE_KEY_INFO, fetchImpl: async () => ({ ok: false, status: 404 }),
    env: API_ENV, existsSync: fs.existsSync,
    run: (cmd, args, runOpts) => {
      assert.notEqual(cmd, "zan-chromium-lock");
      if (cmd === "tar") tarEnv = runOpts?.env || null;
      if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
        missCalls.push({ args, keys: extractUploadSpecs(args).map((s) => s.slice(s.indexOf(":") + 1)) });
        return "";
      }
      return execFileSync(cmd, args, runOpts);
    },
  });
  assert.equal(resMiss.cacheHit, "local");
  assert.equal(tarEnv?.COPYFILE_DISABLE, "1");
  const expectedTarKey = `dev/${FAKE_KEY_INFO.key}/zan-engine-darwin-arm64-${resMiss.buildJson.sha256.slice(0, 16)}.tar.gz`;
  assert.equal(resMiss.buildJson.url, expectedTarKey);
  assert.equal(JSON.parse(fs.readFileSync(path.join(hostDir, "build.json"), "utf8")).build.artifactSha256, resMiss.buildJson.sha256);
  assert.equal(missCalls.length, 3);
  assert.ok(missCalls[0].args.includes("--allow-overwrite") && !missCalls[0].args.includes("--cache-control"));
  assert.deepEqual(missCalls[0].keys, [expectedTarKey]);
  assert.ok(!missCalls[1].args.includes("--allow-overwrite") && !missCalls[1].args.includes("--cache-control"));
  assert.deepEqual(missCalls[1].keys, [`dev/${FAKE_KEY_INFO.key}/build.json`]);
  assert.ok(missCalls[2].args.includes("--allow-overwrite") && missCalls[2].args.includes(NO_CACHE_CONTROL));
  assert.deepEqual(missCalls[2].keys, ["dev/main.json"]);

  // Case B: R2 hit -> only update dev/main.json with remote url
  const uploadedHit = [];
  let mainPtr = null;
  const remoteAlt = { ...meta, url: `alt/dev/${FAKE_KEY_INFO.key}/host.tar.gz` };
  await ensureMacHost(uploadOpts, {
    computeKey: () => FAKE_KEY_INFO, fetchImpl: async () => ({ ok: true, status: 200, json: async () => remoteAlt }),
    env: API_ENV, existsSync: fs.existsSync,
    run: (cmd, args) => {
      assert.ok(cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs"), `unexpected ${cmd}`);
      for (const spec of extractUploadSpecs(args)) {
        const sep = spec.indexOf(":"), key = spec.slice(sep + 1);
        uploadedHit.push(key);
        if (key === "dev/main.json") mainPtr = JSON.parse(fs.readFileSync(spec.slice(0, sep), "utf8"));
      }
      return "";
    },
  });
  assert.deepEqual(uploadedHit, ["dev/main.json"]);
  assert.equal(mainPtr.url, remoteAlt.url);

  // Case C: R2 503 -> fail-closed
  await assert.rejects(ensureMacHost(uploadOpts, {
    computeKey: () => FAKE_KEY_INFO, fetchImpl: async () => ({ ok: false, status: 503, statusText: "Service Unavailable" }),
    env: API_ENV, existsSync: fs.existsSync, run: () => { throw new Error("should not run"); },
  }), /refusing to re-upload immutable/);
});

test("ensureMacHost R2 cache hit materializes host, busts cache on probe, and updates dev/main.json", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ensure-r2-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const { buf, sha256, size } = makeFakeTarball(tmp, "r2-prebuilt-binary");
  const hostsDir = path.join(tmp, "hosts");
  const remoteBuild = { platform: "darwin-arm64", engineKey: FAKE_KEY_INFO.key, url: `dev/${FAKE_KEY_INFO.key}/zan-engine-darwin-arm64.tar.gz`, sha256, size };
  const fetchUrls = [], uploadedKeys = [];
  const opts = mkOpts(tmp, ["--hosts-dir", hostsDir, "--r2-base-url", "https://r2.test", "--lock-cmd", "zan-chromium-lock", "--upload-r2", "--update-main-pointer"]);

  const res = await ensureMacHost(opts, {
    computeKey: () => FAKE_KEY_INFO, env: API_ENV, existsSync: fs.existsSync,
    run: (cmd, args, runOpts) => {
      assert.notEqual(cmd, "zan-chromium-lock");
      if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
        uploadedKeys.push(...extractUploadSpecs(args).map((s) => s.slice(s.indexOf(":") + 1)));
        return "";
      }
      return execFileSync(cmd, args, runOpts);
    },
    fetchImpl: async (url) => {
      fetchUrls.push(url);
      const p = new URL(url).pathname;
      if (p.endsWith("/build.json")) return { ok: true, status: 200, json: async () => remoteBuild };
      if (p.endsWith("/zan-engine-darwin-arm64.tar.gz")) return { ok: true, status: 200, body: Readable.from([buf]) };
      return { ok: false, status: 404 };
    },
  });

  assert.equal(res.cacheHit, "r2");
  assert.deepEqual(uploadedKeys, ["dev/main.json"]);
  assert.ok(new URL(fetchUrls[0]).searchParams.get("cb"));
  assert.equal(fs.readFileSync(path.join(hostsDir, FAKE_KEY_INFO.key, "Chromium.app", "Contents", "MacOS", "Chromium"), "utf8"), "r2-prebuilt-binary");
  assert.equal(fs.existsSync(path.join(hostsDir, FAKE_KEY_INFO.key, ".ready")), true);
});

test("ensureMacHost lock re-entry: --nonblock busy, blocking exit 75 throws, missing resultOut fails closed, double-check succeeds, CLI quiet with --result-out", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ensure-lock-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const hostsDir = path.join(tmp, "hosts");
  const busyErr = () => Object.assign(new Error("lock busy"), { status: LOCK_BUSY_EXIT_CODE });

  const lockCalls = [];
  const busyRes = await ensureMacHost(mkOpts(tmp, ["--hosts-dir", hostsDir, "--builder-repo", path.join(tmp, "builder"), "--lock-cmd", "/usr/local/bin/zan-chromium-lock", "--nonblock"]), {
    computeKey: () => FAKE_KEY_INFO, fetchImpl: async () => ({ ok: false, status: 404 }), existsSync: fs.existsSync,
    run: (cmd, args) => { lockCalls.push({ cmd, args }); throw busyErr(); },
  });
  assert.equal(busyRes.status, "busy");
  assert.deepEqual(lockCalls[0].args.slice(0, 4), ["--nonblock", "--label", `ensure-${FAKE_KEY_INFO.key}`, "--"]);
  assert.equal(lockCalls[0].args[lockCalls[0].args.indexOf("--ref") + 1], FAKE_KEY_INFO.zanCommit);

  const blockingOpts = mkOpts(tmp, ["--hosts-dir", hostsDir, "--lock-cmd", "/usr/local/bin/zan-chromium-lock"]);
  await assert.rejects(ensureMacHost(blockingOpts, { computeKey: () => FAKE_KEY_INFO, fetchImpl: async () => ({ ok: false, status: 404 }), existsSync: fs.existsSync, run: () => "" }), /without writing result file/);
  await assert.rejects(ensureMacHost(blockingOpts, { computeKey: () => FAKE_KEY_INFO, fetchImpl: async () => ({ ok: false, status: 404 }), existsSync: fs.existsSync, run: () => { throw busyErr(); } }), /lock busy/);

  const doubleCheck = await ensureMacHost(blockingOpts, {
    computeKey: () => FAKE_KEY_INFO, fetchImpl: async () => ({ ok: false, status: 404 }), existsSync: fs.existsSync,
    run: (_cmd, args) => {
      fs.writeFileSync(args[args.indexOf("--result-out") + 1], JSON.stringify({ status: "ready", cacheHit: "local", engineKey: FAKE_KEY_INFO.key, hostDir: path.join(hostsDir, FAKE_KEY_INFO.key), buildJson: { sha256: "b".repeat(64) } }));
      return "";
    },
  });
  assert.equal(doubleCheck.cacheHit, "local");

  const scriptPath = path.join(path.dirname(fileURLToPath(import.meta.url)), "ensure-mac-host.mjs");
  const dryOut = path.join(tmp, "dry.json");
  execFileSync(process.execPath, [scriptPath, "--dry-run", "--hosts-dir", hostsDir, "--result-out", dryOut], { encoding: "utf8" });
  const dryPlan = JSON.parse(fs.readFileSync(dryOut, "utf8"));
  seedLocalHost(hostsDir, dryPlan.engineKey);
  const resOut = path.join(tmp, "res.json");
  assert.equal(execFileSync(process.execPath, [scriptPath, "--no-lock", "--hosts-dir", hostsDir, "--result-out", resOut], { encoding: "utf8" }), "");
  assert.equal(JSON.parse(fs.readFileSync(resOut, "utf8")).status, "ready");
});

test("ensureMacHost locked miss builds, materializes immutable host, uploads stage build.json, enforces P0 guards, and forwards --allow-args-change", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ensure-miss-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const { tarPath: templateTar, sha256, size } = makeFakeTarball(tmp, "freshly-built-binary");
  const hostsDir = path.join(tmp, "hosts");
  const expectedUploadScript = path.join(path.dirname(fileURLToPath(import.meta.url)), "upload-engine-r2.mjs");

  const uploadInvocations = [];
  const res = await ensureMacHost(mkOpts(tmp, ["--no-lock", "--hosts-dir", hostsDir, "--chromium-src", path.join(tmp, "chromium", "src"), "--upload-r2", "--update-main-pointer"]), {
    computeKey: () => FAKE_KEY_INFO, fetchImpl: async () => { throw new Error("offline"); }, env: API_ENV, existsSync: fs.existsSync,
    run: (cmd, args, runOpts) => {
      if (cmd === "git" && args.includes("rev-parse")) return `${FAKE_KEY_INFO.zanCommit}\n`;
      if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
        const outDir = args[args.indexOf("--out-dir") + 1], manOut = args[args.indexOf("--manifest-out") + 1], engVer = args[args.indexOf("--engine-version") + 1];
        fs.mkdirSync(outDir, { recursive: true });
        fs.copyFileSync(templateTar, path.join(outDir, `zan-engine-${engVer}-darwin-arm64.tar.gz`));
        fs.writeFileSync(manOut, JSON.stringify({ platform: "darwin-arm64", url: `${engVer}/x.tar.gz`, sha256, size, treeSha256: "b".repeat(64), symbolsUrl: "", build: { schemaVersion: 2, source: "receipt", artifactSha256: sha256, zanCommit: FAKE_KEY_INFO.zanCommit }, deltas: [] }));
        return "";
      }
      if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
        assert.equal(args[0], expectedUploadScript);
        uploadInvocations.push({ args, specs: extractUploadSpecs(args) });
        return "";
      }
      return execFileSync(cmd, args, runOpts);
    },
  });
  assert.equal(res.cacheHit, "miss");
  assert.equal(res.buildJson.url, `dev/${FAKE_KEY_INFO.key}/zan-engine-darwin-arm64-${sha256.slice(0, 16)}.tar.gz`);
  assert.equal(fs.readFileSync(path.join(hostsDir, FAKE_KEY_INFO.key, "Chromium.app", "Contents", "MacOS", "Chromium"), "utf8"), "freshly-built-binary");
  assert.equal(uploadInvocations.length, 3);
  const uploadedBuildJsonLocal = uploadInvocations[1].specs[0].slice(0, uploadInvocations[1].specs[0].indexOf(":"));
  assert.notEqual(path.resolve(uploadedBuildJsonLocal), path.resolve(path.join(hostsDir, FAKE_KEY_INFO.key, "build.json")));

  // P0 guards: HEAD mismatch without --builder-repo, and snippet.build.zanCommit mismatch
  const hostsDir2 = path.join(tmp, "hosts2");
  await assert.rejects(ensureMacHost(mkOpts(tmp, ["--no-lock", "--ref", "origin/main", "--hosts-dir", hostsDir2]), {
    computeKey: () => FAKE_KEY_INFO, fetchImpl: async () => ({ ok: false, status: 404 }), existsSync: fs.existsSync,
    run: (cmd, args) => { if (cmd === "git" && args.includes("rev-parse")) return `${"9".repeat(40)}\n`; throw new Error(`unexpected ${cmd}`); },
  }), /git checkout .* or pass --builder-repo/);

  await assert.rejects(ensureMacHost(mkOpts(tmp, ["--no-lock", "--hosts-dir", hostsDir2, "--upload-r2"]), {
    computeKey: () => FAKE_KEY_INFO, fetchImpl: async () => ({ ok: false, status: 404 }), env: API_ENV, existsSync: fs.existsSync,
    run: (cmd, args) => {
      if (cmd === "git" && args.includes("rev-parse")) return `${FAKE_KEY_INFO.zanCommit}\n`;
      if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) {
        const outDir = args[args.indexOf("--out-dir") + 1], manOut = args[args.indexOf("--manifest-out") + 1], engVer = args[args.indexOf("--engine-version") + 1];
        fs.mkdirSync(outDir, { recursive: true });
        fs.copyFileSync(templateTar, path.join(outDir, `zan-engine-${engVer}-darwin-arm64.tar.gz`));
        fs.writeFileSync(manOut, JSON.stringify({ platform: "darwin-arm64", sha256, size, build: { schemaVersion: 2, source: "receipt", artifactSha256: sha256, zanCommit: "9".repeat(40) } }));
        return "";
      }
      throw new Error(`unexpected ${cmd}`);
    },
  }), /does not match expected/);
  assert.equal(fs.existsSync(path.join(hostsDir2, FAKE_KEY_INFO.key)), false);

  // --allow-args-change forwarding to build-mac-host.mjs
  for (const allow of [false, true]) {
    let seenArgs = null;
    await assert.rejects(ensureMacHost(mkOpts(tmp, ["--no-lock", "--hosts-dir", hostsDir2, ...(allow ? ["--allow-args-change"] : [])]), {
      computeKey: () => FAKE_KEY_INFO, fetchImpl: async () => ({ ok: false, status: 404 }), existsSync: fs.existsSync,
      run: (cmd, args) => {
        if (cmd === "git" && args.includes("rev-parse")) return `${FAKE_KEY_INFO.zanCommit}\n`;
        if (cmd === process.execPath && args[0].endsWith("build-mac-host.mjs")) { seenArgs = args; throw new Error("STOP"); }
        return "";
      },
    }), /STOP/);
    assert.equal(seenArgs.includes("--allow-args-change"), allow);
  }
});

test("ensureMacHost retries cleanly after half-upload (tarball uploaded, build.json fails transiently)", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ensure-retry-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const hostsDir = path.join(tmp, "hosts");
  seedLocalHost(hostsDir, FAKE_KEY_INFO.key, { binary: "retry-binary" });
  const opts = mkOpts(tmp, ["--no-lock", "--hosts-dir", hostsDir, "--r2-base-url", "https://r2.test", "--upload-r2", "--update-main-pointer"]);

  const r2Store = new Set();
  let failBuildJsonOnce = true;
  const runUpload = (cmd, args, runOpts) => {
    if (cmd === process.execPath && args[0].endsWith("upload-engine-r2.mjs")) {
      const allowOverwrite = args.includes("--allow-overwrite");
      const cacheIdx = args.indexOf("--cache-control");
      const cacheControl = cacheIdx >= 0 ? args[cacheIdx + 1] : DEFAULT_CACHE_CONTROL;
      for (const spec of extractUploadSpecs(args)) {
        const key = spec.slice(spec.indexOf(":") + 1);
        if (key.endsWith("/build.json")) {
          assert.equal(allowOverwrite, false);
          assert.equal(cacheControl, DEFAULT_CACHE_CONTROL);
          if (failBuildJsonOnce) { failBuildJsonOnce = false; throw new Error("simulated transient R2 503"); }
        } else if (key === "dev/main.json") {
          assert.equal(allowOverwrite, true);
          assert.equal(cacheControl, NO_CACHE_CONTROL);
        } else {
          assert.match(key, new RegExp(`^dev/${FAKE_KEY_INFO.key}/zan-engine-darwin-arm64-[0-9a-f]{16}\\.tar\\.gz$`));
          assert.equal(allowOverwrite, true);
        }
        if (!allowOverwrite && r2Store.has(key)) throw new Error(`Refusing to overwrite: ${key}`);
        r2Store.add(key);
      }
      return "";
    }
    return execFileSync(cmd, args, runOpts);
  };

  await assert.rejects(ensureMacHost(opts, { computeKey: () => FAKE_KEY_INFO, fetchImpl: async () => ({ ok: false, status: 404 }), env: API_ENV, existsSync: fs.existsSync, run: runUpload }), /simulated transient R2 503/);
  assert.equal(r2Store.size, 1);
  const retryRes = await ensureMacHost(opts, { computeKey: () => FAKE_KEY_INFO, fetchImpl: async () => ({ ok: false, status: 404 }), env: API_ENV, existsSync: fs.existsSync, run: runUpload });
  assert.equal(retryRes.status, "ready");
  assert.ok(r2Store.has(`dev/${FAKE_KEY_INFO.key}/build.json`) && r2Store.has("dev/main.json"));
});

test("materializeHostFromTarball preserves concurrent winner and recovers stale dir; pruneLocalHosts handles LRU and ENOENT races", (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ensure-mat-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const hostsDir = path.join(tmp, "hosts");
  const buildJson = { sha256: "a".repeat(64), url: "dev/k/host.tar.gz" };

  // Missing Chromium.app -> throws and cleans up
  const badSrc = path.join(tmp, "bad-src"), badTar = path.join(tmp, "bad.tar.gz");
  fs.mkdirSync(badSrc, { recursive: true });
  fs.writeFileSync(path.join(badSrc, "not-chromium.txt"), "oops");
  execFileSync("tar", ["-C", badSrc, "-czf", badTar, "not-chromium.txt"]);
  assert.throws(() => materializeHostFromTarball(badTar, hostsDir, "badkey", buildJson, execFileSync), /did not extract Chromium\.app/);
  assert.equal(fs.existsSync(path.join(hostsDir, "badkey")), false);

  // Concurrent winner on ENOTEMPTY -> keeps winner intact
  const { tarPath } = makeFakeTarball(tmp, "loser-bytes");
  const winnerDir = path.join(hostsDir, "racekey");
  const ret = materializeHostFromTarball(tarPath, hostsDir, "racekey", buildJson, execFileSync, {
    fsImpl: {
      ...fs,
      renameSync: (src, dst) => {
        if (dst === winnerDir) {
          seedLocalHost(hostsDir, "racekey", { binary: "winner-bytes", buildJson });
          throw Object.assign(new Error("directory not empty"), { code: "ENOTEMPTY" });
        }
        return fs.renameSync(src, dst);
      },
    },
  });
  assert.equal(ret, winnerDir);
  assert.equal(fs.readFileSync(path.join(winnerDir, "Chromium.app", "Contents", "MacOS", "Chromium"), "utf8"), "winner-bytes");

  // Stale non-ready dir -> replaced cleanly
  const staleTarget = path.join(hostsDir, "stalekey");
  fs.mkdirSync(staleTarget, { recursive: true });
  fs.writeFileSync(path.join(staleTarget, "partial.tmp"), "incomplete");
  materializeHostFromTarball(tarPath, hostsDir, "stalekey", buildJson, execFileSync);
  assert.equal(fs.readFileSync(path.join(staleTarget, "Chromium.app", "Contents", "MacOS", "Chromium"), "utf8"), "loser-bytes");

  // LRU prune keeps newest N + protected key, and skips ENOENT races
  const lruDir = path.join(tmp, "lru");
  ["k1", "k2", "k3", "k4", "k5"].forEach((k, idx) => {
    const dir = path.join(lruDir, k), ready = path.join(dir, ".ready");
    fs.mkdirSync(dir, { recursive: true });
    fs.writeFileSync(ready, k);
    const ts = new Date(1_700_000_000_000 + idx * 10_000);
    fs.utimesSync(ready, ts, ts);
    fs.utimesSync(dir, ts, ts);
  });
  assert.deepEqual(pruneLocalHosts(lruDir, 3, "k1").sort(), ["k2", "k3"]);
  assert.deepEqual(fs.readdirSync(lruDir).sort(), ["k1", "k4", "k5"]);

  const enoent = () => Object.assign(new Error("gone"), { code: "ENOENT" });
  assert.deepEqual(pruneLocalHosts(lruDir, 1, "k5", {
    fsImpl: { ...fs, statSync: (p) => { if (p.includes(`${path.sep}k1`)) throw enoent(); return fs.statSync(p); }, rmSync: (p, o) => { if (p.endsWith(`${path.sep}k4`)) throw enoent(); return fs.rmSync(p, o); } },
  }), []);
});

test("wrangler fallback sets headers, cleans temp cwd on success/error, strips secrets, resolves relative PATH/TMPDIR, and probeRemoteBuildJson discriminates states", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-ensure-wrangler-"));
  const origCwd = process.cwd(), origTmpdir = process.env.TMPDIR;
  t.after(() => {
    process.chdir(origCwd);
    if (origTmpdir === undefined) delete process.env.TMPDIR; else process.env.TMPDIR = origTmpdir;
    fs.rmSync(tmp, { recursive: true, force: true });
  });
  const hostsDir = path.join(tmp, "hosts");
  seedLocalHost(hostsDir, FAKE_KEY_INFO.key, { binary: "wrangler-test" });
  const opts = mkOpts(tmp, ["--hosts-dir", hostsDir, "--no-lock", "--update-main-pointer"]);

  const binDir = path.join(tmp, "bin");
  fs.mkdirSync(binDir, { recursive: true });
  const relWrangler = path.join(binDir, "wrangler");
  fs.writeFileSync(relWrangler, "#!/bin/sh\nexit 0\n");
  fs.chmodSync(relWrangler, 0o755);

  process.chdir(tmp);
  const realTmp = fs.realpathSync(tmp);
  const foundWrangler = findInPath("wrangler", { env: { PATH: `./bin${path.delimiter}/usr/bin` } });
  assert.equal(foundWrangler, path.join(realTmp, "bin", "wrangler"));
  process.env.TMPDIR = ".";

  const calls = [];
  const res = await ensureMacHost(opts, {
    computeKey: () => FAKE_KEY_INFO, fetchImpl: async () => ({ ok: false, status: 404 }),
    env: { PATH: `./bin${path.delimiter}${process.env.PATH || "/usr/bin:/bin"}`, HOME: "/tmp/test-home", SENTRY_AUTH_TOKEN: "secret" },
    existsSync: fs.existsSync,
    run: (cmd, args, runOpts) => {
      if (cmd === foundWrangler) {
        calls.push({ cmd, args, cwd: runOpts?.cwd, env: runOpts?.env, readable: fs.existsSync(path.resolve(runOpts.cwd, args[args.indexOf("--file") + 1])) });
        return "";
      }
      return execFileSync(cmd, args, runOpts);
    },
  });
  assert.equal(res.uploadMethod, "wrangler");
  assert.equal(calls.length, 3);
  assert.deepEqual(calls.map((c) => [c.args[c.args.indexOf("--content-type") + 1], c.args[c.args.indexOf("--cache-control") + 1]]), [
    ["application/gzip", DEFAULT_CACHE_CONTROL],
    ["application/json", DEFAULT_CACHE_CONTROL],
    ["application/json", NO_CACHE_CONTROL],
  ]);
  for (const c of calls) {
    assert.ok(path.isAbsolute(c.cmd) && path.isAbsolute(c.cwd) && c.readable);
    assert.equal(fs.existsSync(c.cwd), false);
    assert.equal("SENTRY_AUTH_TOKEN" in c.env, false);
    assert.equal(c.env.HOME, "/tmp/test-home");
  }

  let failedCwd = "";
  await assert.rejects(ensureMacHost(opts, {
    computeKey: () => FAKE_KEY_INFO, fetchImpl: async () => ({ ok: false, status: 404 }),
    env: { PATH: `./bin${path.delimiter}${process.env.PATH || "/usr/bin:/bin"}` }, existsSync: fs.existsSync,
    run: (cmd, args, runOpts) => { if (cmd === foundWrangler) { failedCwd = runOpts.cwd; throw new Error("wrangler put failed"); } return execFileSync(cmd, args, runOpts); },
  }), /wrangler put failed/);
  assert.equal(fs.existsSync(failedCwd), false);

  let probedUrl = "";
  assert.deepEqual(await probeRemoteBuildJson("https://r2.test/dev/k/build.json", async (u) => { probedUrl = u; return { ok: false, status: 404 }; }), { state: "missing" });
  assert.ok(new URL(probedUrl).searchParams.get("cb"));
  assert.equal((await probeRemoteBuildJson("https://r2.test/dev/k/build.json", async () => ({ ok: false, status: 500 }))).state, "error");
  assert.equal((await probeRemoteBuildJson("https://r2.test/dev/k/build.json", async () => ({ ok: true, status: 200, json: async () => ({ bad: true }) }))).state, "error");
});
