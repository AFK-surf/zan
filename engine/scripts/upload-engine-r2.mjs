#!/usr/bin/env node
// Upload engine host artifacts (.tar.gz / .zip / .zdelta) to Cloudflare R2 via the
// company Cloudflare Account REST API and immediately verify public reachability & exact
// byte length on https://engine.zan.bz (replacing personal `wrangler`).
//
// Usage:
//   CLOUDFLARE_ACCOUNT_ID=... ZAN_ENGINE_CF_API_TOKEN=... \
//     node engine/scripts/upload-engine-r2.mjs \
//       --file dist/engine-host/zan-engine-0.5.9-m160.0.8195.45-darwin-arm64.tar.gz:0.5.9-m160.0.8195.45/zan-engine-0.5.9-m160.0.8195.45-darwin-arm64.tar.gz \
//       [--file dist/engine-host/darwin-arm64-from-0.5.8.zdelta:0.5.9-m160.0.8195.45/deltas/darwin-arm64-from-0.5.8.zdelta] \
//       [--dry-run]
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { Readable } from "node:stream";
import { fileURLToPath } from "node:url";
import { probePinUrl } from "./verify-host-pins.mjs";

const DEFAULT_BUCKET = "zan-engine";
const DEFAULT_R2_BASE_URL = "https://engine.zan.bz";
const DEFAULT_API_BASE_URL = "https://api.cloudflare.com/client/v4";
export const DEFAULT_CACHE_CONTROL = "public, max-age=31536000, immutable";
export const NO_CACHE_CONTROL = "no-cache, max-age=0";
export const WRANGLER_MAX_OBJECT_BYTES = 300 * 1024 * 1024;

function isExecutableFile(p, existsSync = fs.existsSync) {
  if (!p) return false;
  if (existsSync !== fs.existsSync) return Boolean(existsSync(p));
  try {
    const st = fs.statSync(p);
    if (!st.isFile()) return false;
    fs.accessSync(p, fs.constants.X_OK);
    return true;
  } catch {
    return false;
  }
}

export function findWranglerInPath({ env = process.env, existsSync = fs.existsSync } = {}) {
  for (const dir of (env.PATH || "").split(path.delimiter)) {
    if (!dir) continue;
    const full = path.join(dir, "wrangler");
    if (isExecutableFile(full, existsSync)) return path.resolve(full);
  }
  return "";
}

export function resolveR2UploadAuth({ env = process.env, existsSync = fs.existsSync } = {}) {
  const accountId = (env.CLOUDFLARE_ACCOUNT_ID || "").trim();
  const apiToken = (env.ZAN_ENGINE_CF_API_TOKEN || env.CLOUDFLARE_API_TOKEN || "").trim();
  const bucket = (env.ZAN_ENGINE_R2_BUCKET || DEFAULT_BUCKET).trim();
  if (accountId && apiToken) {
    return { method: "api", accountId, apiToken, bucket };
  }
  const wranglerBin = findWranglerInPath({ env, existsSync });
  if (wranglerBin) {
    return { method: "wrangler", wranglerBin, bucket };
  }
  return null;
}

export function assertWranglerFileSizes(files, { statSync = fs.statSync } = {}) {
  const sized = [];
  for (const spec of files) {
    const localPath = path.resolve(spec.localPath);
    const st = statSync(localPath);
    if (!st.isFile()) throw new Error(`Not a regular file: ${localPath}`);
    if (st.size <= 0) throw new Error(`Refusing to upload empty file: ${localPath}`);
    if (st.size >= WRANGLER_MAX_OBJECT_BYTES) {
      throw new Error(
        `File ${localPath} (${st.size} bytes) meets or exceeds wrangler's 300 MiB (${WRANGLER_MAX_OBJECT_BYTES} bytes) upload limit; set CLOUDFLARE_ACCOUNT_ID and ZAN_ENGINE_CF_API_TOKEN to upload via CF API Token instead`,
      );
    }
    sized.push({ ...spec, localPath, size: st.size });
  }
  return sized;
}

export async function uploadEngineFilesWithWrangler(
  {
    files,
    wranglerBin,
    allowOverwrite = false,
    bucket = DEFAULT_BUCKET,
    r2BaseUrl = DEFAULT_R2_BASE_URL,
    cacheControl = DEFAULT_CACHE_CONTROL,
  },
  { run, fetchImpl = fetch, log = console.log, env = process.env, statSync = fs.statSync, verify = true, cwd, stdio } = {},
) {
  if (!Array.isArray(files) || files.length === 0) {
    throw new Error("At least one file is required for wrangler R2 upload");
  }
  if (!bucket) throw new Error("R2 bucket name is required");
  if (!wranglerBin) throw new Error("wrangler executable is required");
  const resolvedWranglerBin =
    wranglerBin.includes("/") || wranglerBin.includes("\\") ? path.resolve(wranglerBin) : wranglerBin;
  const sizedFiles = assertWranglerFileSizes(files, { statSync });
  const baseUrl = r2BaseUrl.trim().replace(/\/+$/, "");
  const childEnv = { ...env };
  delete childEnv.SENTRY_AUTH_TOKEN;
  const ownTmpCwd = cwd ? "" : fs.mkdtempSync(path.join(path.resolve(os.tmpdir()), "zan-wrangler-"));
  const runOpts = { env: childEnv, cwd: cwd || ownTmpCwd, ...(stdio ? { stdio } : {}) };
  const results = [];
  try {
    for (const { localPath, r2Key, size } of sizedFiles) {
      const publicUrl = new URL(r2Key, `${baseUrl}/`).href;
      if (!allowOverwrite) {
        await assertObjectAbsent(publicUrl, r2Key, fetchImpl);
      }
      const contentType = contentTypeFor(r2Key);
      log(`Uploading ${localPath} (${size} bytes) via wrangler -> r2://${bucket}/${r2Key} ...`);
      run(
        resolvedWranglerBin,
        [
          "r2",
          "object",
          "put",
          `${bucket}/${r2Key}`,
          "--file",
          localPath,
          "--remote",
          "--content-type",
          contentType,
          "--cache-control",
          cacheControl,
        ],
        runOpts,
      );
      let verified = null;
      if (verify) {
        verified = await probePinUrl(publicUrl, size, r2Key, fetchImpl);
        log(`Verified ${publicUrl} (${verified.method} HTTP ${verified.status}, ${verified.size} bytes)`);
      }
      results.push({ localPath, r2Key, size, publicUrl, verified, method: "wrangler", dryRun: false });
    }
    return results;
  } finally {
    if (ownTmpCwd) {
      fs.rmSync(ownTmpCwd, { recursive: true, force: true });
    }
  }
}

export function parseFileSpec(spec) {
  if (typeof spec !== "string" || !spec) {
    throw new Error("Invalid --file value: expected <localPath>:<r2Key>");
  }
  const searchFrom = /^[A-Za-z]:[\\/]/.test(spec) ? 2 : 0;
  const sep = spec.indexOf(":", searchFrom);
  if (sep <= 0 || sep === spec.length - 1) {
    throw new Error(`Invalid --file "${spec}": expected <localPath>:<r2Key>`);
  }
  const localPath = path.resolve(spec.slice(0, sep));
  const r2Key = spec.slice(sep + 1);
  if (r2Key.startsWith("/") || r2Key.split("/").some((s) => !s || s === "." || s === "..")) {
    throw new Error(`Invalid R2 key "${r2Key}": must be a clean relative object key`);
  }
  return { localPath, r2Key };
}

export function parseUploadArgs(argv, env = process.env) {
  const files = [];
  let dryRun = false;
  let allowOverwrite = false;
  let cacheControl = DEFAULT_CACHE_CONTROL;
  let accountId = env.CLOUDFLARE_ACCOUNT_ID || "";
  let apiToken = env.ZAN_ENGINE_CF_API_TOKEN || env.CLOUDFLARE_API_TOKEN || "";
  let bucket = env.ZAN_ENGINE_R2_BUCKET || DEFAULT_BUCKET;
  let r2BaseUrl = env.ZAN_ENGINE_R2_BASE_URL || DEFAULT_R2_BASE_URL;

  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a === "--dry-run") {
      dryRun = true;
    } else if (a === "--allow-overwrite") {
      allowOverwrite = true;
    } else if (a === "--no-cache") {
      cacheControl = NO_CACHE_CONTROL;
    } else if (a === "--cache-control") {
      if (i + 1 >= argv.length) throw new Error("--cache-control requires a value");
      cacheControl = argv[++i];
    } else if (a.startsWith("--cache-control=")) {
      cacheControl = a.slice("--cache-control=".length);
    } else if (a === "--file") {
      if (i + 1 >= argv.length) throw new Error("--file requires <localPath>:<r2Key>");
      files.push(parseFileSpec(argv[++i]));
    } else if (a.startsWith("--file=")) {
      files.push(parseFileSpec(a.slice("--file=".length)));
    } else if (a === "--bucket" && i + 1 < argv.length) {
      bucket = argv[++i];
    } else if (a.startsWith("--bucket=")) {
      bucket = a.slice("--bucket=".length);
    } else if (a === "--r2-base-url" && i + 1 < argv.length) {
      r2BaseUrl = argv[++i];
    } else if (a.startsWith("--r2-base-url=")) {
      r2BaseUrl = a.slice("--r2-base-url=".length);
    } else if (a === "--account-id" && i + 1 < argv.length) {
      accountId = argv[++i];
    } else if (a.startsWith("--account-id=")) {
      accountId = a.slice("--account-id=".length);
    } else {
      throw new Error(`Unknown argument: ${a}`);
    }
  }

  const trimmedCacheControl = cacheControl.trim();
  if (!trimmedCacheControl) {
    throw new Error("--cache-control must not be empty");
  }

  return {
    files,
    dryRun,
    allowOverwrite,
    cacheControl: trimmedCacheControl,
    accountId: accountId.trim(),
    apiToken: apiToken.trim(),
    bucket: bucket.trim(),
    r2BaseUrl: r2BaseUrl.trim().replace(/\/+$/, ""),
  };
}

export function hashFile(filePath) {
  const st = fs.statSync(filePath);
  if (!st.isFile()) throw new Error(`Not a regular file: ${filePath}`);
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

export function buildPutUrl({ accountId, bucket, r2Key, apiBaseUrl = DEFAULT_API_BASE_URL }) {
  const encodedKey = r2Key.split("/").map(encodeURIComponent).join("/");
  return `${apiBaseUrl.replace(/\/+$/, "")}/accounts/${encodeURIComponent(accountId)}/r2/buckets/${encodeURIComponent(bucket)}/objects/${encodedKey}`;
}

export function contentTypeFor(r2Key) {
  if (r2Key.endsWith(".json")) return "application/json";
  if (r2Key.endsWith(".tar.gz") || r2Key.endsWith(".tgz")) return "application/gzip";
  if (r2Key.endsWith(".zip")) return "application/zip";
  return "application/octet-stream";
}

async function assertObjectAbsent(publicUrl, r2Key, fetchImpl) {
  let res = await fetchImpl(publicUrl, { method: "HEAD", headers: { "Cache-Control": "no-cache" } });
  try {
    if (res.status === 405) {
      await res.body?.cancel?.().catch(() => {});
      res = await fetchImpl(publicUrl, {
        method: "GET",
        headers: { Range: "bytes=0-0", "Cache-Control": "no-cache" },
      });
    }
    if (res.status === 404) return;
    if (res.status === 200 || res.status === 206) {
      throw new Error(`Refusing to overwrite existing immutable R2 object: ${r2Key}`);
    }
    throw new Error(`Pre-upload probe for ${r2Key} returned unexpected HTTP ${res.status}`);
  } finally {
    await res.body?.cancel?.().catch(() => {});
  }
}

export async function uploadEngineFiles(opts, { fetchImpl = fetch, log = console.log } = {}) {
  const {
    files,
    dryRun,
    allowOverwrite = false,
    cacheControl = DEFAULT_CACHE_CONTROL,
    accountId,
    apiToken,
    bucket,
    r2BaseUrl,
  } = opts;
  if (!Array.isArray(files) || files.length === 0) {
    throw new Error("At least one --file <localPath>:<r2Key> is required");
  }
  if (!bucket) throw new Error("R2 bucket name is required");
  if (!dryRun && (!accountId || !apiToken)) {
    throw new Error("CLOUDFLARE_ACCOUNT_ID and ZAN_ENGINE_CF_API_TOKEN (or CLOUDFLARE_API_TOKEN) are required");
  }

  const results = [];
  for (const { localPath, r2Key } of files) {
    const { sha256, size } = hashFile(localPath);
    if (size <= 0) throw new Error(`Refusing to upload empty file: ${localPath}`);
    const publicUrl = new URL(r2Key, `${r2BaseUrl}/`).href;
    const putUrl = buildPutUrl({
      accountId: accountId || "<CLOUDFLARE_ACCOUNT_ID>",
      bucket,
      r2Key,
    });

    if (dryRun) {
      log(`[dry-run] PUT ${localPath} (${size} bytes, sha256=${sha256}) -> ${putUrl}`);
      log(`[dry-run] VERIFY ${publicUrl} (expected size=${size})`);
      results.push({ localPath, r2Key, sha256, size, putUrl, publicUrl, dryRun: true });
      continue;
    }

    if (!allowOverwrite) {
      await assertObjectAbsent(publicUrl, r2Key, fetchImpl);
    }

    log(`Uploading ${localPath} (${size} bytes, sha256=${sha256}) -> r2://${bucket}/${r2Key} ...`);
    const body = Readable.toWeb(fs.createReadStream(localPath));
    const putRes = await fetchImpl(putUrl, {
      method: "PUT",
      duplex: "half",
      headers: {
        Authorization: `Bearer ${apiToken}`,
        "Content-Type": contentTypeFor(r2Key),
        "Content-Length": String(size),
        "Cache-Control": cacheControl,
      },
      body,
    });
    if (!putRes.ok) {
      const errText = await putRes.text?.().catch(() => "") ?? "";
      throw new Error(`R2 PUT ${r2Key} failed with HTTP ${putRes.status}: ${errText.slice(0, 200)}`);
    }
    await putRes.body?.cancel?.().catch(() => {});

    const verified = await probePinUrl(publicUrl, size, r2Key, fetchImpl);
    log(`Verified ${publicUrl} (${verified.method} HTTP ${verified.status}, ${verified.size} bytes)`);
    results.push({ localPath, r2Key, sha256, size, putUrl, publicUrl, verified, dryRun: false });
  }
  return results;
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  try {
    const opts = parseUploadArgs(process.argv.slice(2));
    const results = await uploadEngineFiles(opts);
    console.log(JSON.stringify(results, null, 2));
  } catch (err) {
    console.error(err instanceof Error ? err.message : String(err));
    process.exitCode = 1;
  }
}
