// Preloaded only in the publisher test child. External programs and R2 terminate here.
import assert from "node:assert/strict";
import cp from "node:child_process";
import { createHash } from "node:crypto";
import fs from "node:fs";
import { syncBuiltinESMExports } from "node:module";
import path from "node:path";
import { Readable } from "node:stream";
import { mock } from "node:test";

const { SCENARIO, TMPDIR } = process.env;
const assets = process.argv[process.argv.indexOf("--assets-dir") + 1];
const version = process.argv[process.argv.indexOf("--version") + 1];
const wranglerLimit = 300 * 1024 * 1024;
// Cross two 1 MiB reads plus a final partial block. Only routing sees the
// logical size. The manifest, hashing and GET stream all see the real bytes.
const payloadSize = 2 * 1024 * 1024 + 1;
function routingSize(size) {
  if (size !== payloadSize) return size;
  record(`map ${size} to ${wranglerLimit + 1}`);
  return wranglerLimit + 1;
}
const exceedsWranglerLimit = (size) => routingSize(size) > wranglerLimit;
const readbackFault = SCENARIO === "exhaust-get" || SCENARIO === "bad-readback";
const zipSize = readbackFault ? 16 * 1024 : payloadSize;
const zip = `Zan-${version}-win32-x64.zip`;
const files = [
  zip,
  `Zan-${version}-darwin-arm64.dmg`,
  `Zan-${version}-darwin-arm64.tar.gz`,
  `Zan-Setup-${version}-win32-x64.exe`,
  "SHA256SUMS.txt",
];
const digest = (data) => createHash("sha256").update(data).digest("hex");
const record = (event) => fs.appendFileSync(path.join(TMPDIR, "events"), event + "\n");
const published = new Map();
fs.mkdirSync(assets);
for (const name of files) fs.writeFileSync(path.join(assets, name), "fixture");
if (["preflight", "wrong-channel", "ok"].includes(SCENARIO) || readbackFault) {
  fs.truncateSync(path.join(assets, zip), zipSize);
}
// A Windows delta under 4/5 of the zip (per-user installs take it) yet over 4/5 of the 7-byte Setup.exe (machine
// installs do not).
const winDeltaOverSetup = SCENARIO === "win-delta-over-setup";
if (winDeltaOverSetup) fs.truncateSync(path.join(assets, zip), 1000);

if (readbackFault || ["wrong-channel", "ok", "preflight", "large-delta"].includes(SCENARIO)) {
  // Inject the old route only for the wrong-channel case.
  const s3 = await import("../r2-s3.mjs");
  function shouldUploadViaS3(size) {
    if (SCENARIO === "wrong-channel") return false;
    if (readbackFault) return s3.shouldUploadViaS3(size, zipSize);
    return s3.shouldUploadViaS3(routingSize(size));
  }
  assert.equal(exceedsWranglerLimit(wranglerLimit - 1), false);
  assert.equal(exceedsWranglerLimit(wranglerLimit), false);
  assert.equal(exceedsWranglerLimit(wranglerLimit + 1), true);
  mock.module("../r2-s3.mjs", { exports: { ...s3, shouldUploadViaS3 } });
}
if (SCENARIO === "exhaust-get" || SCENARIO === "exhaust-probe") {
  // Exercise the production retry loop without spending 13 seconds in backoff.
  mock.method(globalThis, "setTimeout", (callback) => setImmediate(callback));
}

const platform = {
  archive: { url: "releases/base", sha256: digest("fixture") },
  treeSha256: "tree",
  deltas: SCENARIO === "four-cross-engine"
    ? [{ fromVersion: "0.3.7" }, { fromVersion: "0.3.6" }, { fromVersion: "0.3.5" }]
    : [{ fromVersion: "0.3.7" }, { fromVersion: "0.3.6" }],
};
globalThis.fetch = async (url, init) => {
  assert.equal(init.method, "GET");
  const pathname = new URL(url).pathname;
  const key = SCENARIO === "dry" ? pathname.slice("/r/".length) : pathname.split("/objects/")[1];
  assert.ok(key);
  record(`get ${key}`);
  const base = key === "latest.json"
    ? (SCENARIO === "no-prev" ? null : SCENARIO === "same-prev" ? version : "0.3.8")
    : /^releases\/(0\.3\.[5678])\/manifest\.json$/.exec(key)?.[1];
  if (SCENARIO === "renew-get-fail-slow-build" && key === "latest.json") {
    return new Response("fixture: latest GET failed", { status: 503 });
  }
  if (SCENARIO === "renew-tool-build-fail" && key === "latest.json") {
    await new Promise((resolve) => setTimeout(resolve, 30));
  }
  if (base) {
    const engineVersion = ["mixed-bases", "reordered"].includes(SCENARIO) && base === "0.3.7"
      ? JSON.parse(fs.readFileSync(new URL("../../../engine-manifest.json", import.meta.url))).engineVersion
      : "old";
    const baseObj = { version: base, engineVersion, platforms: { "darwin-arm64": platform, "win32-x64": platform } };
    if (SCENARIO !== "legacy-win-layout") baseObj.winInstallLayout = "machine-application-v1";
    // FIXTURE_LIVE: fields the live latest.json has on top of (or instead of) its version's immutable manifest.
    if (key === "latest.json" && process.env.FIXTURE_LIVE) Object.assign(baseObj, JSON.parse(process.env.FIXTURE_LIVE));
    return Response.json(baseObj);
  }
  if (SCENARIO === "limits") {
    record(`active probes ${++probes}`);
    await new Promise((resolve) => setImmediate(resolve));
    probes--;
  }
  if (SCENARIO === "exhaust-probe" && key === `releases/${version}/Zan-${version}-darwin-arm64.dmg`) {
    throw new Error("fixture: immutable probe connection reset");
  }
  if (SCENARIO === "conflict" && key.endsWith("/SHA256SUMS.txt")) return new Response("different");
  if (SCENARIO === "manifest-conflict" && key.endsWith("/manifest.json")) return Response.json({ version });
  if (SCENARIO === "identical") {
    if (key.endsWith("/manifest.json")) return new Response(JSON.stringify({ ...unsigned, publishedAt: "previous" }));
    if (key.endsWith(".dmg")) return new Response("fixture");
  }
  if (SCENARIO === "changed" && key.endsWith(".dmg")) {
    const file = path.join(assets, path.basename(key));
    const { atime, mtime } = fs.statSync(file);
    fs.writeFileSync(file, "changed");
    fs.utimesSync(file, atime, mtime);
    return new Response("fixture");
  }
  if (!published.has(key)) return Response.json({ success: false, errors: [{ code: 10007 }] }, { status: 404 });
  if (key.endsWith("/" + zip)) {
    if (SCENARIO === "exhaust-get") throw new Error("fixture: readback connection reset");
    if (SCENARIO === "bad-readback") return new Response(Buffer.alloc(zipSize, 0x5a));
  }
  return new Response(Readable.toWeb(fs.createReadStream(published.get(key), { highWaterMark: 1024 * 1024 })));
};

const PINNED_WRANGLER = "wrangler@4.176.2";
let unsigned;
const wrangler = path.join(TMPDIR, "wrangler");
function assertCleanUploadEnv(cmd, options) {
  assert.ok(options && options.env, `${cmd} must receive an explicit sanitized env`);
  assert.equal("ZAN_UPDATE_SIGNING_KEY" in options.env, false, `${cmd} env must not contain ZAN_UPDATE_SIGNING_KEY`);
  assert.equal("SENTRY_AUTH_TOKEN" in options.env, false, `${cmd} env must not contain SENTRY_AUTH_TOKEN`);
  assert.equal("GH_TOKEN" in options.env, false, `${cmd} env must not contain GH_TOKEN`);
}
cp.execFileSync = (cmd, args, options) => {
  const arg = (flag) => args[args.indexOf(flag) + 1];
  if (cmd === "pionc" && args[0] === "build") {
    assert.equal("ZAN_UPDATE_SIGNING_KEY" in process.env, false, "process.env must strip ZAN_UPDATE_SIGNING_KEY");
    if (SCENARIO === "tool-build-fail" || SCENARIO === "renew-tool-build-fail") {
      throw new Error("fixture: pionc build failed");
    }
    if (SCENARIO === "bucket-fail-slow-build" || SCENARIO === "renew-get-fail-slow-build") {
      const outDir = path.dirname(arg("-o"));
      assert.ok(fs.existsSync(outDir), `workDir ${outDir} removed before pionc build finished`);
      record("pionc finished");
    }
    return "";
  }
  if (cmd === "curl") {
    assertCleanUploadEnv(cmd, options);
    return fs.writeFileSync(arg("-o"), "fixture");
  }
  if (cmd === "aws") {
    assertCleanUploadEnv(cmd, options);
    if (args[0] === "--version") return "";
    if (args[1] === "rm") return published.delete(new URL(args[2]).pathname.slice(1));
    assert.deepEqual(args.slice(0, 2), ["s3", "cp"]);
    const key = new URL(args[3]).pathname.slice(1);
    record(`s3 ${key}`);
    assert.equal(options.env.AWS_SECRET_ACCESS_KEY, "fixture-secret");
    if (SCENARIO === "preflight" && key.startsWith("_probe/")) throw new Error("fixture: preflight upload denied");
    published.set(key, args[2]);
    return "";
  }
  if (cmd === "npx" && args.includes("command -v wrangler")) {
    assertCleanUploadEnv(cmd, options);
    assert.deepEqual(args, ["--yes", `--package=${PINNED_WRANGLER}`, "-c", "command -v wrangler"]);
    record(`resolve ${PINNED_WRANGLER}`);
    return wrangler;
  }
  if (cmd === "npx" || cmd === wrangler) {
    assertCleanUploadEnv(cmd, options);
    if (cmd === "npx") {
      assert.equal(args[0], "--yes");
      assert.equal(args[1], PINNED_WRANGLER, "npx must use pinned wrangler version");
    }
    if (args.includes("info")) {
      if (SCENARIO === "bucket-fail-slow-build") throw new Error("fixture: bucket missing");
      return "";
    }
    if (args.includes("create")) {
      if (SCENARIO === "bucket-fail-slow-build") throw new Error("fixture: bucket create denied");
      return "";
    }
    assert.ok(args.includes("put"));
    const [bucket, ...parts] = arg("put").split("/");
    assert.equal(bucket, process.env.ZAN_RELEASES_BUCKET);
    assert.ok(args.includes("--remote") && !args.includes("--local"), "expected a remote Wrangler PUT");
    const key = parts.join("/");
    record(`wrangler ${key}`);
    if (SCENARIO === "upload-failure" && key.endsWith(".tar.gz")) throw new Error("fixture: immutable PUT denied");
    if (exceedsWranglerLimit(fs.statSync(arg("--file")).size)) throw new Error("fixture: Wrangler upload exceeds 300 MiB");
    if (SCENARIO === "renew-failure") throw new Error("fixture: renewal PUT denied");
    if (key === "latest.json" || key === `releases/${version}/manifest.json`) {
      // Snapshot the actual upload body before the publisher removes its work directory.
      fs.copyFileSync(arg("--file"), path.join(TMPDIR, path.basename(key)));
    }
    published.set(key, arg("--file"));
    return "";
  }
  assert.match(path.basename(cmd), /^zan-release-tool(?:\.exe)?$/);
  switch (args[0]) {
    case "extract-archive": return "  extracted  \n";
    case "tree-hash": {
      const dir = arg("--dir");
      const baseName = path.basename(dir);
      if (baseName.startsWith("replay-")) {
        const plat = arg("--platform");
        record(`replay-tree-hash ${plat} ${baseName.replace(/-[^-]+$/, "")}`);
        if (SCENARIO === "delta-replay-hash-mismatch" && plat === "win32-x64" && baseName.startsWith("replay-win32-x64-0.3.8-")) {
          return "corrupted-tree-hash";
        }
      }
      return "tree";
    }
    case "apply-delta": {
      const deltaPath = arg("--delta");
      const outDir = arg("--out-dir");
      assert.ok(arg("--old-dir"), "apply-delta requires --old-dir");
      assert.ok(fs.existsSync(deltaPath), `apply-delta delta file must exist: ${deltaPath}`);
      const deltaBase = path.basename(deltaPath);
      record(`apply-delta ${deltaBase}`);
      if (SCENARIO === "delta-replay-apply-fail" && deltaBase === "win32-x64-from-0.3.8.zdelta") {
        throw new Error("fixture: apply-delta failed");
      }
      fs.mkdirSync(outDir, { recursive: true });
      fs.writeFileSync(path.join(outDir, "replayed"), "ok");
      return JSON.stringify({ elapsedSec: 0.01, toTreeSha256: "tree" });
    }
    case "verify-envelope": return fs.readFileSync(arg("--in"), "utf8");
    case "build-manifest":
      assert.equal(options?.env?.ZAN_UPDATE_SIGNING_KEY, "fixture-signing-key", "build-manifest must receive ZAN_UPDATE_SIGNING_KEY");
      unsigned = JSON.parse(fs.readFileSync(arg("--in"), "utf8"));
      fs.copyFileSync(arg("--in"), path.join(TMPDIR, "unsigned.json"));
      return fs.copyFileSync(arg("--in"), arg("--out"));
    case "delta": {
      record(`delta ${arg("--platform")} ${arg("--from-version")}`);
      fs.writeFileSync(arg("--out"), "x");
      // One delta stands for an object above Wrangler's limit that no preflight covered.
      if (SCENARIO === "large-delta" && arg("--platform") === "darwin-arm64" && arg("--from-version") === "0.3.8") {
        fs.truncateSync(arg("--out"), payloadSize);
      }
      if (SCENARIO === "win-delta-fail" && arg("--platform") === "win32-x64" && arg("--from-version") === "0.3.8") {
        throw new Error("fixture: delta tool crashed");
      }
      const isWin = arg("--platform") === "win32-x64";
      if (SCENARIO.startsWith("win-delta-size-") && isWin && arg("--from-version") === "0.3.8") {
        return { "win-delta-size-missing": "{}", "win-delta-size-zero": '{"DeltaSize":0}', "win-delta-size-text": '{"DeltaSize":"1"}' }[SCENARIO];
      }
      // win-delta-too-large: the zip is 7 bytes, 4/5 of it 5.
      const DeltaSize = isWin && winDeltaOverSetup ? 6 : isWin && SCENARIO === "win-delta-too-large" ? 5 : 1;
      return JSON.stringify({ DeltaSize, DeltaSHA256: digest(fs.readFileSync(arg("--out"))) });
    }
    default: throw new Error(`unexpected release tool operation: ${args[0]}`);
  }
};
// Hold the newest Mac delta until both Windows and an older Mac delta have finished.
let releaseFirst;
let active = 0;
let probes = 0;
let uploads = 0;
cp.execFile = (cmd, args, options, done) => {
  assert.equal(options.maxBuffer, 16 * 1024 * 1024);
  assert.notEqual(cmd, "npx", "never install Wrangler concurrently");
  const delta = args[0] === "delta";
  const upload = cmd === wrangler;
  if (upload) record(`active uploads ${++uploads}`);
  const finish = () => {
    if (upload) uploads--;
    if (delta) active--;
    try {
      done(null, cp.execFileSync(cmd, args, options) || "", "");
    } catch (error) {
      done(error);
    }
  };
  if (delta) {
    record(`active deltas ${++active}`);
    if (SCENARIO === "reordered" && args.includes("darwin-arm64")) {
      if (args.includes("0.3.8")) {
        releaseFirst = finish;
        return;
      }
      setImmediate(() => {
        finish();
        releaseFirst();
      });
      return;
    }
  }
  if (cmd === "pionc" && (SCENARIO === "bucket-fail-slow-build" || SCENARIO === "renew-get-fail-slow-build")) {
    setTimeout(finish, 40);
    return;
  }
  setImmediate(finish);
};
syncBuiltinESMExports();
