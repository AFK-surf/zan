#!/usr/bin/env node
// Ensures the pinned Chromium PGO profile (.profdata) for the target platform is present
// under <chromiumSrc>/chrome/build/pgo_profiles/ before `gn gen` runs with `is_official_build = true`.
// Idempotent: when the target file already exists and meets minBytes, returns without modifying mtime.
import crypto from "node:crypto";
import fs from "node:fs";
import path from "node:path";
import { Readable } from "node:stream";
import { pipeline } from "node:stream/promises";
import { fileURLToPath } from "node:url";

export const PGO_TARGET_BY_PLATFORM = Object.freeze({ "darwin-arm64": "mac-arm", "win32-x64": "win64" });
export const PGO_BASE_URL = "https://storage.googleapis.com/chromium-optimization-profiles/pgo_profiles";
// Mirrors v8/tools/builtins-pgo/download_profiles.py @ Chromium 159.
export const V8_PGO_BASE_URL = "https://storage.googleapis.com/chromium-v8-builtins-pgo/by-version";

const SAFE_PGO_NAME_RE = /^chrome-[A-Za-z0-9._-]+\.profdata$/;
const SAFE_V8_PROFILE_RE = /^[A-Za-z0-9-]+$/;
const SAFE_V8_VERSION_RE = /^\d+\.\d+\.\d+\.\d+$/;
const V8_VERSION_HEADER_RE =
  /#define V8_MAJOR_VERSION (\d+)\r?\n#define V8_MINOR_VERSION (\d+)\r?\n#define V8_BUILD_NUMBER (\d+)\r?\n#define V8_PATCH_LEVEL (\d+)/;
const DEFAULT_MIN_BYTES = 1024 * 1024;
const DEFAULT_V8_MIN_BYTES = 1024;
const DEFAULT_MAX_ATTEMPTS = 3;

export function readPgoProfileName(chromiumSrc, platform) {
  if (!chromiumSrc || typeof chromiumSrc !== "string") {
    throw new Error("chromiumSrc must be a non-empty path");
  }
  const target = PGO_TARGET_BY_PLATFORM[platform];
  if (!target) {
    throw new Error(
      `Unsupported platform ${JSON.stringify(platform)} (expected ${Object.keys(PGO_TARGET_BY_PLATFORM).join(" or ")})`,
    );
  }
  const txtPath = path.join(chromiumSrc, "chrome", "build", `${target}.pgo.txt`);
  if (!fs.existsSync(txtPath)) {
    throw new Error(`Missing Chromium PGO pointer file: ${txtPath}`);
  }
  const name = fs.readFileSync(txtPath, "utf8").trim();
  if (!name || !SAFE_PGO_NAME_RE.test(name) || name.includes("..")) {
    throw new Error(`Invalid PGO profile filename in ${txtPath}: ${JSON.stringify(name)}`);
  }
  return name;
}

async function writeResponseToFile(res, destPath) {
  const out = fs.createWriteStream(destPath);
  if (res.body && typeof res.body.getReader === "function") {
    await pipeline(Readable.fromWeb(res.body), out);
    return;
  }
  if (res.body && typeof res.body[Symbol.asyncIterator] === "function") {
    await pipeline(Readable.from(res.body), out);
    return;
  }
  if (typeof res.arrayBuffer === "function") {
    const buf = Buffer.from(await res.arrayBuffer());
    await pipeline(Readable.from([buf]), out);
    return;
  }
  out.destroy();
  throw new Error("HTTP response has no readable body");
}

export function readV8Version(chromiumSrc) {
  if (!chromiumSrc || typeof chromiumSrc !== "string") {
    throw new Error("chromiumSrc must be a non-empty path");
  }
  const headerPath = path.join(chromiumSrc, "v8", "include", "v8-version.h");
  if (!fs.existsSync(headerPath)) {
    throw new Error(`Missing V8 version header: ${headerPath}`);
  }
  const match = fs.readFileSync(headerPath, "utf8").match(V8_VERSION_HEADER_RE);
  if (!match) {
    throw new Error(`Could not parse V8 version macros from ${headerPath}`);
  }
  const [, major, minor, build, patch] = match;
  const version = `${major}.${minor}.${build}.${patch}`;
  if (!SAFE_V8_VERSION_RE.test(version)) {
    throw new Error(`Invalid V8 version parsed from ${headerPath}: ${JSON.stringify(version)}`);
  }
  return { version, hasProfiles: !(build === "0" && patch === "0") };
}

async function downloadFileAtomic({ url, destPath, minBytes, fetchImpl, log, maxAttempts, label, allow404 = false }) {
  const destDir = path.dirname(destPath);
  const baseName = path.basename(destPath);
  fs.mkdirSync(destDir, { recursive: true });
  const attempts = Math.max(1, Number(maxAttempts) || DEFAULT_MAX_ATTEMPTS);
  let lastErr = null;
  for (let attempt = 1; attempt <= attempts; attempt++) {
    const tmpPath = path.join(destDir, `${baseName}.tmp.${process.pid}.${crypto.randomBytes(6).toString("hex")}`);
    try {
      log(`Downloading ${label} (attempt ${attempt}/${attempts}): ${url}`);
      const res = await fetchImpl(url);
      if (allow404 && res?.status === 404) {
        await res?.body?.cancel?.().catch(() => {});
        return { skipped: true, status: 404, size: 0 };
      }
      if (!res || !res.ok) {
        await res?.body?.cancel?.().catch(() => {});
        throw new Error(`HTTP ${res?.status ?? "unknown"} downloading ${url}`);
      }
      await writeResponseToFile(res, tmpPath);
      const st = fs.statSync(tmpPath);
      if (!st.isFile() || st.size === 0 || st.size < minBytes) {
        throw new Error(`Downloaded ${label} is smaller than minBytes (${st.size} < ${minBytes} bytes): ${url}`);
      }
      fs.renameSync(tmpPath, destPath);
      log(`Downloaded ${label} (${st.size} bytes): ${destPath}`);
      return { skipped: false, status: 200, size: st.size };
    } catch (err) {
      fs.rmSync(tmpPath, { force: true });
      lastErr = err instanceof Error ? err : new Error(String(err));
      if (attempt < attempts) {
        log(`WARNING: ${label} download attempt ${attempt}/${attempts} failed: ${lastErr.message}`);
      }
    }
  }
  throw new Error(`Failed to ensure ${label} after ${attempts} attempt(s): ${lastErr?.message || "unknown error"}`);
}

// Mirrors v8/tools/builtins-pgo/download_profiles.py @ Chromium 159.
export async function ensureV8BuiltinsPgoProfiles({
  chromiumSrc,
  v8BaseUrl = V8_PGO_BASE_URL,
  v8MinBytes = DEFAULT_V8_MIN_BYTES,
  fetchImpl = fetch,
  log = console.log,
  maxAttempts = DEFAULT_MAX_ATTEMPTS,
} = {}) {
  const { version, hasProfiles } = readV8Version(chromiumSrc);
  if (!hasProfiles) {
    log(`V8 version ${version} has build=0 and patch=0; skipping V8 builtins PGO profiles`);
    return { version, skipped: true, downloaded: false, files: [] };
  }
  const destDir = path.join(chromiumSrc, "v8", "tools", "builtins-pgo", "profiles");
  const metaPath = path.join(destDir, "meta.json");
  const parseMetaProfiles = (meta) => {
    const raw = Array.isArray(meta?.profile) && meta.profile.length > 0 ? meta.profile : ["x64", "x86"];
    for (const p of raw) {
      if (typeof p !== "string" || !SAFE_V8_PROFILE_RE.test(p)) {
        throw new Error(`Invalid V8 profile name in meta.json: ${JSON.stringify(p)}`);
      }
    }
    return raw.map((p) => `${p}.profile`);
  };

  if (fs.existsSync(metaPath)) {
    try {
      const existingMeta = JSON.parse(fs.readFileSync(metaPath, "utf8"));
      if (existingMeta?.version === version) {
        const expectedFiles = parseMetaProfiles(existingMeta);
        const allPresent = expectedFiles.every((f) => {
          const p = path.join(destDir, f);
          return fs.existsSync(p) && fs.statSync(p).isFile() && fs.statSync(p).size >= v8MinBytes;
        });
        if (allPresent) {
          log(`V8 builtins PGO profiles for ${version} already present (mtime preserved): ${destDir}`);
          return { version, skipped: false, downloaded: false, files: expectedFiles };
        }
      }
    } catch {
      // Corrupt meta.json -> fall through and re-download.
    }
  }

  const base = `${String(v8BaseUrl).replace(/\/+$/, "")}/${version}`;
  fs.mkdirSync(destDir, { recursive: true });
  const metaTmpPath = path.join(destDir, `meta.json.tmp.${process.pid}.${crypto.randomBytes(6).toString("hex")}`);
  let metaObj;
  try {
    await downloadFileAtomic({
      url: `${base}/meta.json`, destPath: metaTmpPath, minBytes: 2, fetchImpl, log, maxAttempts, label: `V8 PGO meta.json (${version})`,
    });
    metaObj = JSON.parse(fs.readFileSync(metaTmpPath, "utf8"));
    if (metaObj?.version !== version) {
      throw new Error(`V8 PGO meta.json version mismatch: got ${JSON.stringify(metaObj?.version)}, expected ${version}`);
    }
    const profileFiles = parseMetaProfiles(metaObj);
    const downloadedFiles = [];
    for (const fileName of profileFiles) {
      const dl = await downloadFileAtomic({
        url: `${base}/${fileName}`, destPath: path.join(destDir, fileName), minBytes: v8MinBytes,
        fetchImpl, log, maxAttempts, label: `V8 PGO ${fileName}`, allow404: fileName !== "x64.profile",
      });
      if (dl.skipped) log(`Optional V8 PGO profile not found (404), skipping: ${fileName}`);
      else downloadedFiles.push(fileName);
    }
    fs.renameSync(metaTmpPath, metaPath);
    return { version, skipped: false, downloaded: true, files: downloadedFiles };
  } catch (err) {
    fs.rmSync(metaTmpPath, { force: true });
    throw err;
  }
}

export async function ensurePgoProfile({
  chromiumSrc, platform, baseUrl = PGO_BASE_URL, minBytes = DEFAULT_MIN_BYTES,
  v8BaseUrl = V8_PGO_BASE_URL, v8MinBytes = DEFAULT_V8_MIN_BYTES,
  fetchImpl = fetch, log = console.log, maxAttempts = DEFAULT_MAX_ATTEMPTS,
} = {}) {
  const name = readPgoProfileName(chromiumSrc, platform);
  const destDir = path.join(chromiumSrc, "chrome", "build", "pgo_profiles");
  const destPath = path.join(destDir, name);

  let chromeRes;
  if (fs.existsSync(destPath)) {
    const st = fs.statSync(destPath);
    if (st.isFile() && st.size >= minBytes) {
      log(`PGO profile already present (${st.size} bytes, mtime preserved): ${destPath}`);
      chromeRes = { path: destPath, name, downloaded: false, size: st.size };
    }
  }
  if (!chromeRes) {
    const dl = await downloadFileAtomic({
      url: `${String(baseUrl).replace(/\/+$/, "")}/${name}`, destPath, minBytes, fetchImpl, log, maxAttempts, label: `PGO profile ${name}`,
    });
    chromeRes = { path: destPath, name, downloaded: true, size: dl.size };
  }

  let v8 = null;
  if (fs.existsSync(path.join(chromiumSrc, "v8", "include", "v8-version.h"))) {
    v8 = await ensureV8BuiltinsPgoProfiles({ chromiumSrc, v8BaseUrl, v8MinBytes, fetchImpl, log, maxAttempts });
  }
  return { ...chromeRes, v8 };
}

function parseCliArgs(argv) {
  const opts = { chromiumSrc: "", platform: "", baseUrl: PGO_BASE_URL, minBytes: DEFAULT_MIN_BYTES };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    const eq = a.indexOf("=");
    const flag = eq > 0 ? a.slice(0, eq) : a;
    const val = eq > 0 ? a.slice(eq + 1) : argv[i + 1];
    if (flag === "--src" || flag === "--platform" || flag === "--base-url" || flag === "--min-bytes") {
      if (eq < 0) {
        if (i + 1 >= argv.length) throw new Error(`${flag} requires a value`);
        i++;
      }
      if (flag === "--src") opts.chromiumSrc = val;
      else if (flag === "--platform") opts.platform = val;
      else if (flag === "--base-url") opts.baseUrl = val;
      else if (flag === "--min-bytes") {
        const n = Number(val);
        if (!Number.isSafeInteger(n) || n < 1) throw new Error(`Invalid --min-bytes: ${val}`);
        opts.minBytes = n;
      }
    } else {
      throw new Error(`Unknown argument: ${a}`);
    }
  }
  if (!opts.chromiumSrc || !opts.platform) {
    throw new Error(
      "Usage: node engine/scripts/ensure-pgo-profile.mjs --src <chromiumSrc> --platform <darwin-arm64|win32-x64>",
    );
  }
  return opts;
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  try {
    const opts = parseCliArgs(process.argv.slice(2));
    const res = await ensurePgoProfile(opts);
    console.log(JSON.stringify(res));
  } catch (err) {
    console.error(err instanceof Error ? err.message : String(err));
    process.exitCode = 1;
  }
}
