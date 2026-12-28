#!/usr/bin/env node
/**
 * Build a directory-level .zdelta patch between two extracted Chromium host trees
 * so `engine/scripts/sync-engine.mjs` can incrementally upgrade cached `.engine/`
 * directories instead of re-downloading 186-211 MB full host archives.
 *
 * Usage:
 *   node engine/scripts/build-engine-delta.mjs \
 *     --from-dir .engine/0.3.0-m159.0.8154.59/darwin-arm64 \
 *     --to-dir   .engine/0.3.1-m159.0.8154.59/darwin-arm64 \
 *     --platform darwin-arm64 \
 *     --from-version 0.3.0-m159.0.8154.59 \
 *     --to-version   0.3.1-m159.0.8154.59 \
 *     --out dist/darwin-arm64-from-0.3.0-m159.0.8154.59.zdelta \
 *     [--url 0.3.1-m159.0.8154.59/deltas/darwin-arm64-from-0.3.0-m159.0.8154.59.zdelta]
 */
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { execFileSync } from "node:child_process";
import { fileURLToPath } from "node:url";
import { buildPionTool } from "../../scripts/release/win-pion-build.mjs";
import { requirePionc } from "../../scripts/release/pionc-resolve.mjs";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const rootDir = path.resolve(scriptDir, "..", "..");
const args = process.argv.slice(2);

function readFlag(name, fallback = "") {
  const idx = args.indexOf(name);
  if (idx >= 0 && idx + 1 < args.length) return args[idx + 1];
  const pref = args.find((a) => a.startsWith(`${name}=`));
  return pref ? pref.slice(name.length + 1) : fallback;
}

const fromDir = path.resolve(readFlag("--from-dir"));
const toDir = path.resolve(readFlag("--to-dir"));
const platform = readFlag("--platform");
const fromVersion = readFlag("--from-version");
const toVersion = readFlag("--to-version");
const outPath = path.resolve(readFlag("--out"));
const r2Url = readFlag("--url", `${toVersion}/deltas/${path.basename(outPath)}`);

if (!fromDir || !toDir || !platform || !fromVersion || !toVersion || !outPath) {
  console.error("Required flags: --from-dir --to-dir --platform --from-version --to-version --out");
  process.exit(2);
}

for (const [label, dir] of [
  ["--from-dir", fromDir],
  ["--to-dir", toDir],
]) {
  for (const marker of [".sha256", ".tree-sha256"]) {
    if (fs.existsSync(path.join(dir, marker))) {
      console.error(`Refusing ${label} (${dir}): contains cache marker ${marker}; pass a clean extracted host tree.`);
      process.exit(1);
    }
  }
}

const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-engine-delta-"));
try {
  const { pionc, envOverrides } = requirePionc({ repoDir: rootDir });
  const toolEnv = { ...process.env, PIONC: pionc, ...envOverrides };
  const toolBin = path.join(tmpDir, process.platform === "win32" ? "zan-release-tool.exe" : "zan-release-tool");
  buildPionTool({ out: toolBin, pionc, env: toolEnv });
  fs.mkdirSync(path.dirname(outPath), { recursive: true });
  const raw = execFileSync(
    toolBin,
    [
      "delta",
      "--old-dir",
      fromDir,
      "--new-dir",
      toDir,
      "--platform",
      platform,
      "--from-version",
      fromVersion,
      "--to-version",
      toVersion,
      "--out",
      outPath,
    ],
    { encoding: "utf8" },
  );
  const stats = JSON.parse(raw);
  const fromTreeSha256 = stats.FromTreeSHA || stats.FromTreeSHA256 || "";
  const toTreeSha256 = stats.ToTreeSHA || stats.ToTreeSHA256 || "";
  if (!/^[0-9a-f]{64}$/.test(fromTreeSha256) || !/^[0-9a-f]{64}$/.test(toTreeSha256)) {
    throw new Error(`Unexpected tree SHA output from zan-release-tool delta: ${raw}`);
  }
  const manifestEntry = {
    fromEngineVersion: fromVersion,
    fromTreeSha256,
    toTreeSha256,
    url: r2Url,
    sha256: stats.DeltaSHA256,
    size: stats.DeltaSize,
    format: "zdelta-v1",
  };
  console.log(JSON.stringify(manifestEntry, null, 2));
} finally {
  fs.rmSync(tmpDir, { recursive: true, force: true });
}
