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
    await execFileAsync(process.execPath, [
      syncScript,
      "--manifest",
      manifestPath,
      "--engine-dir",
      engineDir,
      "--platform",
      platform,
    ]);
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
    await execFileAsync(process.execPath, [
      syncScript,
      "--manifest",
      manifestPath,
      "--engine-dir",
      engineDir,
      "--platform",
      platform,
    ]);
    assert.deepEqual(serverHits, ["/0.3.1-test/deltas/v0-to-v1.zdelta", "/0.3.1-test/host.tar.gz"]);
  } finally {
    if (server) {
      server.closeAllConnections?.();
      await new Promise((r) => server.close(r));
    }
    fs.rmSync(tmp, { recursive: true, force: true });
  }
});
