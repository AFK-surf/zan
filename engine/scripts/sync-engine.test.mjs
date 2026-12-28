import assert from "node:assert/strict";
import crypto from "node:crypto";
import fs from "node:fs";
import http from "node:http";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { execFile, execFileSync } from "node:child_process";
import { promisify } from "node:util";
import { fileURLToPath } from "node:url";
import { computeEngineKey } from "./engine-build-id.mjs";

const execFileAsync = promisify(execFile);

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const syncScript = path.join(scriptDir, "sync-engine.mjs");
const buildDeltaScript = path.join(scriptDir, "build-engine-delta.mjs");

function sha256File(p) {
  return crypto.createHash("sha256").update(fs.readFileSync(p)).digest("hex");
}

test("sync-engine.mjs upgrades cached base engine incrementally via .zdelta and falls back cleanly on mismatch", async () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-sync-engine-test-"));
  const serverHits = [];
  let server;
  try {
    const platform = "darwin-arm64";
    const engineDir = path.join(tmp, ".engine");
    const v0Dir = path.join(engineDir, "0.3.0-test", platform);
    const v1SrcDir = path.join(tmp, "v1-src");
    fs.mkdirSync(path.join(v0Dir, "Chromium.app", "Contents", "MacOS"), { recursive: true });
    fs.mkdirSync(path.join(v1SrcDir, "Chromium.app", "Contents", "MacOS"), { recursive: true });

    // Shared 256 KB unchanged blob + 4 KB modified binary
    const unchanged = crypto.randomBytes(256 * 1024);
    fs.writeFileSync(path.join(v0Dir, "Chromium.app", "Contents", "icudtl.dat"), unchanged);
    fs.writeFileSync(path.join(v1SrcDir, "Chromium.app", "Contents", "icudtl.dat"), unchanged);
    fs.writeFileSync(path.join(v0Dir, "Chromium.app", "Contents", "MacOS", "Chromium"), "zan-host-v0.3.0-binary-body");
    fs.writeFileSync(path.join(v1SrcDir, "Chromium.app", "Contents", "MacOS", "Chromium"), "zan-host-v0.3.1-binary-body-patched");
    fs.writeFileSync(path.join(v0Dir, ".sha256"), "base-archive-sha\n");

    // Build real full .tar.gz for v1 AND real .zdelta from clean v0 (without .sha256) -> v1,
    // matching how the M159 build machine generates deltas while local .engine/ caches contain .sha256.
    const v0CleanDir = path.join(tmp, "v0-clean");
    fs.cpSync(v0Dir, v0CleanDir, { recursive: true });
    fs.rmSync(path.join(v0CleanDir, ".sha256"), { force: true });

    const fullTar = path.join(tmp, "v1.tar.gz");
    execFileSync("tar", ["-C", v1SrcDir, "-czf", fullTar, "Chromium.app"]);
    const fullSha = sha256File(fullTar);

    const deltaPath = path.join(tmp, "v0-to-v1.zdelta");
    const deltaJson = execFileSync(
      process.execPath,
      [
        buildDeltaScript,
        "--from-dir",
        v0CleanDir,
        "--to-dir",
        v1SrcDir,
        "--platform",
        platform,
        "--from-version",
        "0.3.0-test",
        "--to-version",
        "0.3.1-test",
        "--out",
        deltaPath,
        "--url",
        "0.3.1-test/deltas/v0-to-v1.zdelta",
      ],
      { encoding: "utf8" },
    );
    const deltaMeta = JSON.parse(deltaJson);
    assert.match(deltaMeta.fromTreeSha256, /^[0-9a-f]{64}$/, "fromTreeSha256 must be a valid 64-hex SHA-256");
    assert.match(deltaMeta.toTreeSha256, /^[0-9a-f]{64}$/, "toTreeSha256 must be a valid 64-hex SHA-256");
    assert.match(deltaMeta.sha256, /^[0-9a-f]{64}$/, "delta sha256 must be a valid 64-hex SHA-256");
    assert.ok(deltaMeta.size > 0 && deltaMeta.size < fs.statSync(fullTar).size, "delta must be smaller than full tar.gz");
    assert.throws(
      () =>
        execFileSync(
          process.execPath,
          [
            buildDeltaScript,
            "--from-dir",
            v0Dir,
            "--to-dir",
            v1SrcDir,
            "--platform",
            platform,
            "--from-version",
            "0.3.0-test",
            "--to-version",
            "0.3.1-test",
            "--out",
            path.join(tmp, "should-fail.zdelta"),
          ],
          { stdio: "pipe" },
        ),
      "build-engine-delta.mjs must refuse directories containing .sha256 cache markers",
    );

    const files = {
      "/0.3.1-test/host.tar.gz": fullTar,
      "/0.3.1-test/deltas/v0-to-v1.zdelta": deltaPath,
    };
    server = http.createServer((req, res) => {
      serverHits.push(req.url);
      const file = files[req.url];
      if (!file) {
        res.statusCode = 404;
        res.end("not found");
        return;
      }
      fs.createReadStream(file).pipe(res);
    });
    await new Promise((r) => server.listen(0, "127.0.0.1", r));
    const port = server.address().port;

    const manifestPath = path.join(tmp, "engine-manifest.json");
    const manifestObj = {
      engineVersion: "0.3.1-test",
      chromiumVersion: "159.0.8154.59",
      r2BaseUrl: `http://127.0.0.1:${port}`,
      artifacts: {
        [platform]: {
          url: "0.3.1-test/host.tar.gz",
          sha256: fullSha,
          treeSha256: deltaMeta.toTreeSha256,
          deltas: [deltaMeta],
        },
      },
    };
    fs.writeFileSync(manifestPath, JSON.stringify(manifestObj, null, 2));

    // 1. Incremental delta hit: downloads ONLY .zdelta, never hits full host.tar.gz
    const deltaRes = await execFileAsync(process.execPath, [
      syncScript,
      "--manifest",
      manifestPath,
      "--engine-dir",
      engineDir,
      "--platform",
      platform,
    ]);
    assert.match(
      deltaRes.stdout,
      /\[timing\] sync-engine platform=darwin-arm64 mode=delta download_ms=\d+ unpack_ms=\d+ swap_ms=\d+ icacls_ms=\d+ total_ms=\d+/,
    );
    assert.deepEqual(serverHits, ["/0.3.1-test/deltas/v0-to-v1.zdelta"]);
    const syncedBin = fs.readFileSync(
      path.join(engineDir, "0.3.1-test", platform, "Chromium.app", "Contents", "MacOS", "Chromium"),
      "utf8",
    );
    assert.equal(syncedBin, "zan-host-v0.3.1-binary-body-patched");
    assert.equal(fs.readFileSync(path.join(engineDir, "0.3.1-test", platform, ".sha256"), "utf8").trim(), fullSha);

    // 2. Corrupt delta SHA triggers transparent fallback to full host.tar.gz
    fs.rmSync(path.join(engineDir, "0.3.1-test"), { recursive: true, force: true });
    serverHits.length = 0;
    manifestObj.artifacts[platform].deltas[0].sha256 = "0".repeat(64);
    fs.writeFileSync(manifestPath, JSON.stringify(manifestObj, null, 2));
    const fullRes = await execFileAsync(process.execPath, [
      syncScript,
      "--manifest",
      manifestPath,
      "--engine-dir",
      engineDir,
      "--platform",
      platform,
    ]);
    assert.match(
      fullRes.stdout,
      /\[timing\] sync-engine platform=darwin-arm64 mode=stream download_unpack_ms=\d+ swap_ms=\d+ icacls_ms=\d+ total_ms=\d+/,
    );
    assert.deepEqual(serverHits, ["/0.3.1-test/deltas/v0-to-v1.zdelta", "/0.3.1-test/host.tar.gz"]);
  } finally {
    if (server) {
      server.closeAllConnections?.();
      await new Promise((r) => server.close(r));
    }
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("sync-engine.mjs --dev supports local hosts fast path, R2 download + SHA-256 check, SHA mismatch, and 404 hint", async () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-sync-dev-test-"));
  const rootDir = path.resolve(scriptDir, "..", "..");
  const platform = "darwin-arm64";
  const keyInfo = computeEngineKey(rootDir, "HEAD", platform);
  const engineKey = keyInfo.key;
  const serverHits = [];
  let server;
  const assertNoStageDirs = (devRoot, label) => {
    const leftovers = fs.existsSync(devRoot)
      ? fs.readdirSync(devRoot).filter((n) => n.startsWith(".stage-"))
      : [];
    assert.deepEqual(leftovers, [], `expected zero .stage-* leftovers after ${label}`);
  };
  try {
    // 1. Local hosts fast path (0 network calls)
    const hostsDir = path.join(tmp, "hosts");
    const localHostDir = path.join(hostsDir, engineKey);
    fs.mkdirSync(path.join(localHostDir, "Chromium.app", "Contents", "MacOS"), { recursive: true });
    fs.writeFileSync(path.join(localHostDir, "Chromium.app", "Contents", "MacOS", "Chromium"), "local-dev-host");
    const localSha = "a".repeat(64);
    fs.writeFileSync(
      path.join(localHostDir, "build.json"),
      JSON.stringify({ sha256: localSha, url: `dev/${engineKey}/zan-engine-${platform}.tar.gz` }),
    );
    fs.writeFileSync(path.join(localHostDir, ".ready"), `${engineKey}\n`);

    const engineDirLocal = path.join(tmp, "engine-local");
    await execFileAsync(process.execPath, [
      syncScript,
      "--dev",
      "--platform",
      platform,
      "--engine-dir",
      engineDirLocal,
      "--hosts-dir",
      hostsDir,
      "--r2-base-url",
      "http://127.0.0.1:1",
    ]);
    assert.equal(
      fs.readFileSync(
        path.join(engineDirLocal, `dev-${engineKey}`, platform, "Chromium.app", "Contents", "MacOS", "Chromium"),
        "utf8",
      ),
      "local-dev-host",
    );
    assert.equal(
      fs.readFileSync(path.join(engineDirLocal, `dev-${engineKey}`, platform, ".sha256"), "utf8").trim(),
      localSha,
    );
    assertNoStageDirs(path.join(engineDirLocal, `dev-${engineKey}`), "local hit");

    // 2. R2 fetch + SHA-256 verification
    const r2Src = path.join(tmp, "r2-src");
    fs.mkdirSync(path.join(r2Src, "Chromium.app", "Contents", "MacOS"), { recursive: true });
    fs.writeFileSync(path.join(r2Src, "Chromium.app", "Contents", "MacOS", "Chromium"), "r2-dev-host");
    const r2Tar = path.join(tmp, "r2-dev.tar.gz");
    execFileSync("tar", ["-C", r2Src, "-czf", r2Tar, "Chromium.app"]);
    const r2Sha = sha256File(r2Tar);

    let mode = "ok";
    server = http.createServer((req, res) => {
      const parsed = new URL(req.url, "http://127.0.0.1");
      serverHits.push({ pathname: parsed.pathname, cb: parsed.searchParams.get("cb") });
      if (mode === "404") {
        res.statusCode = 404;
        res.end("not found");
        return;
      }
      if (parsed.pathname === `/dev/${engineKey}/build.json`) {
        res.setHeader("Content-Type", "application/json");
        res.end(
          JSON.stringify({
            engineKey,
            url: `dev/${engineKey}/zan-engine-${platform}.tar.gz`,
            sha256: mode === "bad-sha" ? "0".repeat(64) : r2Sha,
          }),
        );
        return;
      }
      if (parsed.pathname === `/dev/${engineKey}/zan-engine-${platform}.tar.gz`) {
        if (mode === "corrupt-tar") {
          res.end(Buffer.from("not-a-valid-gzip-stream"));
          return;
        }
        fs.createReadStream(r2Tar).pipe(res);
        return;
      }
      res.statusCode = 404;
      res.end("not found");
    });
    await new Promise((r) => server.listen(0, "127.0.0.1", r));
    const baseUrl = `http://127.0.0.1:${server.address().port}`;
    const emptyHostsDir = path.join(tmp, "empty-hosts");

    const engineDirR2 = path.join(tmp, "engine-r2");
    await execFileAsync(process.execPath, [
      syncScript,
      "--dev",
      "--platform",
      platform,
      "--engine-dir",
      engineDirR2,
      "--hosts-dir",
      emptyHostsDir,
      "--r2-base-url",
      baseUrl,
    ]);
    assert.equal(serverHits.length, 2);
    assert.equal(serverHits[0].pathname, `/dev/${engineKey}/build.json`);
    assert.ok(serverHits[0].cb && serverHits[0].cb.length > 0, "build.json fetch must carry non-empty cb cache-buster");
    assert.equal(serverHits[1].pathname, `/dev/${engineKey}/zan-engine-${platform}.tar.gz`);
    assert.equal(serverHits[1].cb, null, "immutable tarball fetch must not carry cb cache-buster");
    assert.equal(
      fs.readFileSync(
        path.join(engineDirR2, `dev-${engineKey}`, platform, "Chromium.app", "Contents", "MacOS", "Chromium"),
        "utf8",
      ),
      "r2-dev-host",
    );
    assertNoStageDirs(path.join(engineDirR2, `dev-${engineKey}`), "R2 download");

    // 3. SHA mismatch fails loudly
    mode = "bad-sha";
    const engineDirBad = path.join(tmp, "engine-bad");
    await assert.rejects(
      () =>
        execFileAsync(process.execPath, [
          syncScript,
          "--dev",
          "--platform",
          platform,
          "--engine-dir",
          engineDirBad,
          "--hosts-dir",
          emptyHostsDir,
          "--r2-base-url",
          baseUrl,
        ]),
      (err) => /SHA-256 mismatch/.test(err.stderr || err.message),
    );
    assert.equal(fs.existsSync(path.join(engineDirBad, `dev-${engineKey}`, platform)), false);
    assertNoStageDirs(path.join(engineDirBad, `dev-${engineKey}`), "SHA mismatch");

    // 3b. Corrupt gzip stream fails closed and leaves zero unpacked output or stage dirs
    mode = "corrupt-tar";
    const engineDirCorrupt = path.join(tmp, "engine-corrupt");
    await assert.rejects(
      () =>
        execFileAsync(process.execPath, [
          syncScript,
          "--dev",
          "--platform",
          platform,
          "--engine-dir",
          engineDirCorrupt,
          "--hosts-dir",
          emptyHostsDir,
          "--r2-base-url",
          baseUrl,
        ]),
      (err) => /tar exited with code/.test(err.stderr || err.message),
    );
    assert.equal(fs.existsSync(path.join(engineDirCorrupt, `dev-${engineKey}`, platform)), false);
    assertNoStageDirs(path.join(engineDirCorrupt, `dev-${engineKey}`), "corrupt tar.gz stream");

    // 4. 404 gives actionable error with engineKey and ensure-mac-host command
    mode = "404";
    const engineDir404 = path.join(tmp, "engine-404");
    await assert.rejects(
      () =>
        execFileAsync(process.execPath, [
          syncScript,
          "--dev",
          "--dev-ref",
          "HEAD",
          "--platform",
          platform,
          "--engine-dir",
          engineDir404,
          "--hosts-dir",
          emptyHostsDir,
          "--r2-base-url",
          baseUrl,
        ]),
      (err) =>
        (err.stderr || "").includes(engineKey) &&
        (err.stderr || "").includes("node engine/scripts/ensure-mac-host.mjs --ref HEAD --upload-r2"),
    );
    assertNoStageDirs(path.join(engineDir404, `dev-${engineKey}`), "404 miss");
  } finally {
    if (server) {
      server.closeAllConnections?.();
      await new Promise((r) => server.close(r));
    }
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});

test("sync-engine.mjs --dev retries archive download once with ?cb= on 404 to bypass stale edge 404 cache", async () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-sync-404-retry-test-"));
  const rootDir = path.resolve(scriptDir, "..", "..");
  const platform = "darwin-arm64";
  const engineKey = computeEngineKey(rootDir, "HEAD", platform).key;
  let server;
  try {
    const r2Src = path.join(tmp, "r2-src");
    fs.mkdirSync(path.join(r2Src, "Chromium.app", "Contents", "MacOS"), { recursive: true });
    fs.writeFileSync(path.join(r2Src, "Chromium.app", "Contents", "MacOS", "Chromium"), "r2-recovered-after-404");
    const r2Tar = path.join(tmp, "r2-dev.tar.gz");
    execFileSync("tar", ["-C", r2Src, "-czf", r2Tar, "Chromium.app"]);
    const r2Sha = sha256File(r2Tar);

    const archiveHits = [];
    let archiveMode = "404-then-cb-200";
    let archiveQuerySuffix = "";
    server = http.createServer((req, res) => {
      const parsed = new URL(req.url, "http://127.0.0.1");
      if (parsed.pathname === `/dev/${engineKey}/build.json`) {
        res.setHeader("Content-Type", "application/json");
        res.end(
          JSON.stringify({
            engineKey,
            url: `dev/${engineKey}/zan-engine-${platform}.tar.gz${archiveQuerySuffix}`,
            sha256: r2Sha,
          }),
        );
        return;
      }
      if (parsed.pathname === `/dev/${engineKey}/zan-engine-${platform}.tar.gz`) {
        const cb = parsed.searchParams.get("cb");
        archiveHits.push({ pathname: parsed.pathname, v: parsed.searchParams.get("v"), cb });
        if (archiveMode === "404-then-cb-200" && !cb) {
          res.statusCode = 404;
          res.end("stale edge 404");
          return;
        }
        if (archiveMode === "always-404") {
          res.statusCode = 404;
          res.end("missing");
          return;
        }
        fs.createReadStream(r2Tar).pipe(res);
        return;
      }
      res.statusCode = 404;
      res.end("not found");
    });
    await new Promise((r) => server.listen(0, "127.0.0.1", r));
    const baseUrl = `http://127.0.0.1:${server.address().port}`;
    const emptyHostsDir = path.join(tmp, "empty-hosts");

    // 1. Stale 404 on bare GET -> automatic single retry with ?cb= -> 200 succeeds.
    const engineDirRetry = path.join(tmp, "engine-retry");
    await execFileAsync(process.execPath, [
      syncScript,
      "--dev",
      "--platform",
      platform,
      "--engine-dir",
      engineDirRetry,
      "--hosts-dir",
      emptyHostsDir,
      "--r2-base-url",
      baseUrl,
    ]);
    assert.equal(archiveHits.length, 2, "must try bare URL first then retry once with ?cb=");
    assert.equal(archiveHits[0].cb, null);
    assert.ok(archiveHits[1].cb && archiveHits[1].cb.length > 0, "retry request must carry ?cb= cache-buster");
    assert.equal(
      fs.readFileSync(
        path.join(engineDirRetry, `dev-${engineKey}`, platform, "Chromium.app", "Contents", "MacOS", "Chromium"),
        "utf8",
      ),
      "r2-recovered-after-404",
    );

    // 1b. Query + fragment (?v=1#abc): cb= must be added as a real query parameter (not swallowed by #abc) and ext resolved from pathname.
    archiveHits.length = 0;
    archiveQuerySuffix = "?v=1#abc";
    const engineDirFragment = path.join(tmp, "engine-fragment");
    await execFileAsync(process.execPath, [
      syncScript,
      "--dev",
      "--platform",
      platform,
      "--engine-dir",
      engineDirFragment,
      "--hosts-dir",
      emptyHostsDir,
      "--r2-base-url",
      baseUrl,
    ]);
    assert.equal(archiveHits.length, 2);
    assert.equal(archiveHits[0].v, "1");
    assert.equal(archiveHits[0].cb, null);
    assert.equal(archiveHits[1].v, "1");
    assert.ok(archiveHits[1].cb && archiveHits[1].cb.length > 0, "retry must send cb as a real query param before #abc");
    assert.equal(
      fs.readFileSync(
        path.join(engineDirFragment, `dev-${engineKey}`, platform, "Chromium.app", "Contents", "MacOS", "Chromium"),
        "utf8",
      ),
      "r2-recovered-after-404",
    );
    archiveQuerySuffix = "";

    // 2. Real 404 (both bare GET and ?cb= return 404) fails after exactly 2 requests.
    archiveHits.length = 0;
    archiveMode = "always-404";
    const engineDirAlways404 = path.join(tmp, "engine-always-404");
    await assert.rejects(
      () =>
        execFileAsync(process.execPath, [
          syncScript,
          "--dev",
          "--platform",
          platform,
          "--engine-dir",
          engineDirAlways404,
          "--hosts-dir",
          emptyHostsDir,
          "--r2-base-url",
          baseUrl,
        ]),
      (err) => /HTTP 404/.test(err.stderr || err.message),
    );
    assert.equal(archiveHits.length, 2, "must not retry more than once on persistent 404");
    assert.equal(archiveHits[0].cb, null);
    assert.ok(archiveHits[1].cb && archiveHits[1].cb.length > 0);
  } finally {
    if (server) {
      server.closeAllConnections?.();
      await new Promise((r) => server.close(r));
    }
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});
