#!/usr/bin/env node
/**
 * Mirror the primary release feed to the legacy feed, byte for byte.
 *
 * Installs built before the feed moved (<= 0.3.4) only know the legacy base URLs, so they never see
 * a release published to the primary feed. This copies what the primary feed serves (the signed
 * `latest.json` and every object its manifest names) into the legacy account's R2 bucket. Nothing is
 * re-signed: the envelope is copied as published and verified against the pinned keys on both sides.
 *
 * Invariants:
 * - Both envelopes (primary and legacy) must verify with `zan-release-tool verify-envelope`.
 * - The legacy feed never goes back: primary.version must be >= legacy.version.
 * - Every artifact is downloaded from the primary feed and checked against the sha256 and size in
 *   the signed manifest before it is uploaded; an object already on the legacy feed must be identical.
 * - `latest.json` is put last, in one PUT, after every object it names is on the legacy feed.
 * - `--ttl-only` refuses a version change: it only refreshes a re-signed `latest.json` of the version
 *   the legacy feed already serves (the weekly TTL renewal).
 *
 * Usage (CLOUDFLARE_ACCOUNT_ID is the LEGACY account):
 *   node scripts/release/mirror-legacy-feed.mjs [--dry-run] [--ttl-only]
 *     [--source-base-url https://zan-surf.pages.dev/r] [--legacy-base-url https://zan-browser.pages.dev/r]
 */
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { execFileSync } from "node:child_process";
import { fileURLToPath } from "node:url";
import { probeR2Object } from "./r2-state.mjs";

const IMMUTABLE_CACHE = "public, max-age=31536000, immutable";

function contentTypeOf(key) {
  if (key.endsWith(".dmg")) return "application/x-apple-diskimage";
  if (key.endsWith(".tar.gz")) return "application/gzip";
  if (key.endsWith(".exe")) return "application/vnd.microsoft.portable-executable";
  if (key.endsWith(".zip")) return "application/zip";
  if (key.endsWith(".json")) return "application/json; charset=utf-8";
  if (key.endsWith(".txt")) return "text/plain; charset=utf-8";
  return "application/octet-stream";
}

/** Numeric semver compare of `a.b.c[-pre]`; a release sorts after its own prereleases. */
export function compareVersions(a, b) {
  const parse = (v) => {
    const m = /^(\d+)\.(\d+)\.(\d+)(?:-([0-9A-Za-z.-]+))?$/.exec(v);
    if (!m) throw new Error(`Invalid version "${v}"`);
    return { nums: [Number(m[1]), Number(m[2]), Number(m[3])], pre: m[4] ?? "" };
  };
  const pa = parse(a);
  const pb = parse(b);
  for (let i = 0; i < 3; i++) {
    if (pa.nums[i] !== pb.nums[i]) return pa.nums[i] < pb.nums[i] ? -1 : 1;
  }
  if (pa.pre === pb.pre) return 0;
  if (pa.pre === "") return 1;
  if (pb.pre === "") return -1;
  return pa.pre < pb.pre ? -1 : 1;
}

/**
 * Every object the signed manifest names, with the hash and size it promises. Keys must stay inside
 * `releases/<version>/`, so a manifest can never make the mirror write anywhere else in the bucket.
 */
export function manifestObjects(manifest) {
  const prefix = `releases/${manifest.version}/`;
  const out = [];
  const add = (art) => {
    if (!art) return;
    if (typeof art.url !== "string" || !art.url.startsWith(prefix) || art.url.includes("..")) {
      throw new Error(`Manifest object outside ${prefix}: ${art.url}`);
    }
    if (!/^[0-9a-f]{64}$/.test(art.sha256 ?? "") || !(art.size > 0)) {
      throw new Error(`Manifest object without sha256/size: ${art.url}`);
    }
    if (!out.some((o) => o.key === art.url)) out.push({ key: art.url, sha256: art.sha256, size: art.size });
  };
  add(manifest.shell);
  for (const plat of Object.values(manifest.platforms ?? {})) {
    add(plat.installer);
    add(plat.archive);
    for (const d of plat.deltas ?? []) add(d);
  }
  if (out.length === 0) throw new Error("Manifest names no objects");
  return out;
}

/** What the mirror is allowed to do, from the two verified manifests. */
export function planMirror(source, legacy, { ttlOnly = false } = {}) {
  const cmp = compareVersions(source.version, legacy.version);
  if (cmp < 0) {
    throw new Error(`Refusing to move the legacy feed back: primary ${source.version} < legacy ${legacy.version}`);
  }
  if (ttlOnly && cmp !== 0) {
    return { action: "skip", reason: `ttl-only: legacy serves ${legacy.version}, primary ${source.version}; a version change needs a manual run` };
  }
  return { action: cmp === 0 ? "refresh" : "advance", from: legacy.version, to: source.version };
}

function sha256AndSize(filePath) {
  const h = crypto.createHash("sha256");
  const fd = fs.openSync(filePath, "r");
  const buf = Buffer.alloc(1024 * 1024);
  let size = 0;
  try {
    let n;
    while ((n = fs.readSync(fd, buf, 0, buf.length, null)) > 0) {
      h.update(buf.subarray(0, n));
      size += n;
    }
  } finally {
    fs.closeSync(fd);
  }
  return { sha256: h.digest("hex"), size };
}

async function main() {
  const args = process.argv.slice(2);
  const readFlag = (name, fallback) => {
    const idx = args.indexOf(name);
    return idx >= 0 && idx + 1 < args.length ? args[idx + 1] : fallback;
  };
  const dryRun = args.includes("--dry-run");
  const ttlOnly = args.includes("--ttl-only");
  const sourceBase = readFlag("--source-base-url", "https://zan-surf.pages.dev/r").replace(/\/$/, "");
  const legacyBase = readFlag("--legacy-base-url", "https://zan-browser.pages.dev/r").replace(/\/$/, "");
  const bucket = process.env.ZAN_RELEASES_BUCKET || "zan-releases";
  const accountId = process.env.CLOUDFLARE_ACCOUNT_ID || "";
  const apiToken = process.env.CLOUDFLARE_API_TOKEN || "";
  if (!accountId || !apiToken) {
    throw new Error("CLOUDFLARE_ACCOUNT_ID (the legacy account) and CLOUDFLARE_API_TOKEN are required");
  }
  // Reads of the legacy bucket always go through the account API, dry run included: a dry run that
  // cannot reach the legacy account must fail, not pass.
  const legacyOpts = { dryRun: false, accountId, apiToken, bucket };

  const rootDir = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", "..");
  const run = (cmd, cmdArgs, opts = {}) => execFileSync(cmd, cmdArgs, { stdio: "inherit", ...opts });
  const workDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-legacy-mirror-"));
  try {
    const toolBin = path.join(workDir, "zan-release-tool");
    run("go", ["build", "-trimpath", "-o", toolBin, "./cmd/zan-release-tool"], { cwd: path.join(rootDir, "updater") });
    const verify = (envPath) =>
      JSON.parse(execFileSync(toolBin, ["verify-envelope", "--in", envPath], { encoding: "utf8", stdio: ["ignore", "pipe", "inherit"] }));
    const download = (url, dst) =>
      run("curl", ["-fSL", "--retry", "5", "--retry-delay", "2", "--retry-all-errors", "--connect-timeout", "20", "--max-time", "900", "-o", dst, url]);
    const put = (key, file, cacheControl) => {
      if (dryRun) {
        console.log(`[dry-run] R2 PUT ${bucket}/${key}`);
        return;
      }
      run("npx", ["--yes", "wrangler@4", "r2", "object", "put", `${bucket}/${key}`, "--file", file, "--content-type", contentTypeOf(key), "--cache-control", cacheControl, "--remote"]);
    };

    // 1. Both feeds as they are served now, verified against the pinned keys.
    const sourceLatest = path.join(workDir, "source-latest.json");
    download(`${sourceBase}/latest.json`, sourceLatest);
    const source = verify(sourceLatest);
    const legacyProbe = await probeR2Object("latest.json", { ...legacyOpts, wantText: true });
    if (!legacyProbe.found) throw new Error("Legacy bucket has no latest.json: wrong account or bucket");
    const legacyLatest = path.join(workDir, "legacy-latest.json");
    fs.writeFileSync(legacyLatest, legacyProbe.rawText);
    const legacy = verify(legacyLatest);

    const plan = planMirror(source, legacy, { ttlOnly });
    console.log(`Primary ${source.version} (${source.publishedAt}), legacy ${legacy.version} (${legacy.publishedAt}): ${plan.action}${plan.reason ? ` (${plan.reason})` : ""}`);
    if (plan.action === "skip") return;
    if (legacyProbe.sha256 === sha256AndSize(sourceLatest).sha256) {
      console.log("Legacy latest.json is already identical to the primary feed's.");
      return;
    }

    // 2. The immutable version manifest must carry the same payload as latest.json.
    const versionManifestKey = `releases/${source.version}/manifest.json`;
    const versionManifest = path.join(workDir, "version-manifest.json");
    download(`${sourceBase}/${versionManifestKey}`, versionManifest);
    const strip = (m) => {
      const c = structuredClone(m);
      delete c.publishedAt;
      delete c.expiresAt;
      return JSON.stringify(c);
    };
    if (strip(verify(versionManifest)) !== strip(source)) {
      throw new Error(`Primary latest.json diverges from its immutable ${versionManifestKey}`);
    }

    // 3. Each object: fetch from the primary feed, check against the signed manifest, then make the
    //    legacy bucket hold exactly those bytes.
    const objects = manifestObjects(source);
    const sumsKey = `releases/${source.version}/SHA256SUMS.txt`;
    let uploaded = 0;
    let bytes = 0;
    for (const obj of objects) {
      const existing = await probeR2Object(obj.key, legacyOpts);
      if (existing.found) {
        if (existing.sha256 !== obj.sha256 || existing.size !== obj.size) {
          throw new Error(`Legacy object differs from the signed manifest, refusing to overwrite: ${obj.key}`);
        }
        console.log(`Already mirrored: ${obj.key}`);
        continue;
      }
      const local = path.join(workDir, path.basename(obj.key));
      download(`${sourceBase}/${obj.key}`, local);
      const got = sha256AndSize(local);
      if (got.sha256 !== obj.sha256 || got.size !== obj.size) {
        throw new Error(`Primary object does not match the signed manifest: ${obj.key} (${got.sha256}/${got.size})`);
      }
      put(obj.key, local, IMMUTABLE_CACHE);
      if (!dryRun) {
        const after = await probeR2Object(obj.key, legacyOpts);
        if (!after.found || after.sha256 !== obj.sha256 || after.size !== obj.size) {
          throw new Error(`Legacy object wrong after upload: ${obj.key}`);
        }
      }
      fs.rmSync(local);
      uploaded += 1;
      bytes += obj.size;
    }
    for (const [key, file] of [[sumsKey, path.join(workDir, "SHA256SUMS.txt")], [versionManifestKey, versionManifest]]) {
      if (key === sumsKey) download(`${sourceBase}/${key}`, file);
      const existing = await probeR2Object(key, legacyOpts);
      if (existing.found && existing.sha256 === sha256AndSize(file).sha256) continue;
      if (existing.found && key === versionManifestKey) {
        throw new Error(`Legacy ${key} exists with different bytes, refusing to overwrite`);
      }
      put(key, file, IMMUTABLE_CACHE);
    }

    // 4. Flip the legacy feed last, then read it back.
    put("latest.json", sourceLatest, "no-cache");
    if (!dryRun) {
      const after = await probeR2Object("latest.json", legacyOpts);
      if (after.sha256 !== sha256AndSize(sourceLatest).sha256) throw new Error("Legacy latest.json differs after upload");
      const publicCheck = path.join(workDir, "legacy-public-latest.json");
      download(`${legacyBase}/latest.json`, publicCheck);
      const served = verify(publicCheck);
      console.log(`Legacy public feed now serves ${served.version} (${legacyBase}/latest.json)`);
    }
    console.log(`${dryRun ? "[dry-run] would mirror" : "Mirrored"} Zan ${source.version} to the legacy feed: ${uploaded} objects, ${(bytes / 1048576).toFixed(1)} MB uploaded, ${objects.length - uploaded} already there.`);
  } finally {
    fs.rmSync(workDir, { recursive: true, force: true });
  }
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  main().catch((err) => {
    console.error(err.message || err);
    process.exit(1);
  });
}
