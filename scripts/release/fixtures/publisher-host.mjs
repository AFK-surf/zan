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
if (SCENARIO === "large-shell") {
  fs.writeFileSync(path.join(assets, "index.html"), "shell");
} else if (["preflight", "wrong-channel", "ok"].includes(SCENARIO) || readbackFault) {
  fs.truncateSync(path.join(assets, zip), zipSize);
}

if (readbackFault || ["wrong-channel", "ok", "preflight", "large-shell"].includes(SCENARIO)) {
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
  deltas: [{ fromVersion: "0.3.7" }, { fromVersion: "0.3.6" }],
};
globalThis.fetch = async (url, init) => {
  assert.equal(init.method, "GET");
  const key = new URL(url).pathname.split("/objects/")[1];
  assert.ok(key);
  record(`get ${key}`);
  const base = key === "latest.json" ? "0.3.8" : /^releases\/(0\.3\.[678])\/manifest\.json$/.exec(key)?.[1];
  if (base) {
    const engineVersion = SCENARIO === "mixed-bases" && base === "0.3.7"
      ? JSON.parse(fs.readFileSync(new URL("../../../engine-manifest.json", import.meta.url))).engineVersion
      : "old";
    return Response.json({ version: base, engineVersion, platforms: { "darwin-arm64": platform, "win32-x64": platform } });
  }
  if (SCENARIO === "exhaust-probe" && key === `releases/${version}/Zan-${version}-darwin-arm64.dmg`) {
    throw new Error("fixture: immutable probe connection reset");
  }
  if (!published.has(key)) return Response.json({ success: false, errors: [{ code: 10007 }] }, { status: 404 });
  if (key.endsWith("/" + zip)) {
    if (SCENARIO === "exhaust-get") throw new Error("fixture: readback connection reset");
    if (SCENARIO === "bad-readback") return new Response(Buffer.alloc(zipSize, 0x5a));
  }
  return new Response(Readable.toWeb(fs.createReadStream(published.get(key), { highWaterMark: 1024 * 1024 })));
};

cp.execFileSync = (cmd, args, options) => {
  const arg = (flag) => args[args.indexOf(flag) + 1];
  if (cmd === "pionc" && args[0] === "build") return "";
  if (cmd === "curl") return fs.writeFileSync(arg("-o"), "fixture");
  if (cmd === "aws") {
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
  if (cmd === "npx") {
    if (args.includes("info")) return "";
    assert.ok(args.includes("put"));
    const [bucket, ...parts] = arg("put").split("/");
    assert.equal(bucket, process.env.ZAN_RELEASES_BUCKET);
    assert.ok(args.includes("--remote") && !args.includes("--local"), "expected a remote Wrangler PUT");
    const key = parts.join("/");
    record(`wrangler ${key}`);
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
    case "extract-archive": return "";
    case "tree-hash": return "tree";
    case "verify-envelope": return fs.readFileSync(arg("--in"), "utf8");
    case "build-manifest": return fs.copyFileSync(arg("--in"), arg("--out"));
    case "shell-pack":
      fs.writeFileSync(arg("--out"), "");
      fs.truncateSync(arg("--out"), payloadSize);
      return JSON.stringify({ size: payloadSize, sha256: digest(fs.readFileSync(arg("--out"))) });
    case "delta":
      record(`delta ${arg("--platform")} ${arg("--from-version")}`);
      fs.writeFileSync(arg("--out"), "x");
      return JSON.stringify({ DeltaSize: 1, DeltaSHA256: digest("x") });
    default: throw new Error(`unexpected release tool operation: ${args[0]}`);
  }
};
syncBuiltinESMExports();
