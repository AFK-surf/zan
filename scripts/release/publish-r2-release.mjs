#!/usr/bin/env node
/**
 * Publish a signed Zan release (full installers, full archives, Layer A shell delta,
 * Layer B .zdelta binary patches against recent prior releases, and atomic signed latest.json)
 * to the public Cloudflare R2 bucket `zan-releases`.
 *
 * Security invariants enforced:
 * - P1-1: Single-file Ed25519 signed envelope `latest.json` uploaded LAST in one atomic PUT.
 * - P1-2: Immutable `releases/<ver>/*` objects refuse overwrite (checked via public HEAD first);
 *         strictly enforces `newVersion > live latest.version`.
 * - P1-7 & P2: `fromTreeSha256` for prior base versions is verified against prior signed manifests.
 * - P1-3: Runs ONLY inside the isolated `publish-release` job (never in build/npm-ci jobs).
 *
 * Usage:
 *   node scripts/release/publish-r2-release.mjs \
 *     --version 0.3.1 \
 *     --assets-dir release-assets \
 *     --shell-dir shell/public \
 *     [--min-binary-version 0.3.1] \
 *     [--key-id zan-rel-2026-01] \
 *     [--priv-key-file /path/to/key] \
 *     [--max-delta-bases 3] \
 *     [--dry-run]
 */
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { execFileSync } from "node:child_process";
import { fileURLToPath } from "node:url";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const rootDir = path.resolve(scriptDir, "..", "..");
const updaterDir = path.join(rootDir, "updater");
const engineManifest = JSON.parse(fs.readFileSync(path.join(rootDir, "engine-manifest.json"), "utf8"));

const R2_BUCKET = process.env.ZAN_RELEASES_BUCKET || "zan-releases";
const PUBLIC_BASE_URL = (process.env.ZAN_PUBLIC_RELEASE_BASE_URL || "https://zan-browser.pages.dev/r").replace(/\/$/, "");
const DELTA_FALLBACK_RATIO = 0.8;

const args = process.argv.slice(2);
function readFlag(name, fallback = "") {
  const idx = args.indexOf(name);
  if (idx >= 0 && idx + 1 < args.length) return args[idx + 1];
  const pref = args.find((a) => a.startsWith(`${name}=`));
  return pref ? pref.slice(name.length + 1) : fallback;
}

const version = readFlag("--version", "").replace(/^v/, "");
const assetsDir = path.resolve(rootDir, readFlag("--assets-dir", "release-assets"));
const shellDir = path.resolve(rootDir, readFlag("--shell-dir", "shell/public"));
const explicitMinBinaryVersion = readFlag("--min-binary-version", "").replace(/^v/, "");
const keyId = readFlag("--key-id", process.env.ZAN_UPDATE_KEY_ID || "zan-rel-2026-01");
const privKeyFile = readFlag("--priv-key-file", "");
const maxDeltaBases = Number(readFlag("--max-delta-bases", "3")) || 3;
const dryRun = args.includes("--dry-run");
const allowSameVersion = args.includes("--allow-same-version");
const allowOverwriteDev = args.includes("--allow-overwrite-dev");
const renewLatestOnly = args.includes("--renew-latest-only");
const shellOnly = args.includes("--shell-only");

if (!renewLatestOnly && !/^[0-9]+\.[0-9]+\.[0-9]+(-[0-9A-Za-z.-]+)?$/.test(version)) {
  console.error(`Invalid --version "${version}"`);
  process.exit(1);
}

function run(cmd, cmdArgs, opts = {}) {
  return execFileSync(cmd, cmdArgs, { stdio: "inherit", ...opts });
}

function runCapture(cmd, cmdArgs, opts = {}) {
  return execFileSync(cmd, cmdArgs, { encoding: "utf8", stdio: ["ignore", "pipe", "inherit"], ...opts }).trim();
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

function verifyEnvelopeWithTool(toolBin, envPath, { allowExpired = false } = {}) {
  const verifyArgs = ["verify-envelope", "--in", envPath];
  if (allowExpired) verifyArgs.push("--allow-expired");
  return JSON.parse(runCapture(toolBin, verifyArgs));
}

function stripTimestamps(manifestObj) {
  const clone = structuredClone(manifestObj);
  delete clone.publishedAt;
  delete clone.expiresAt;
  return JSON.stringify(clone);
}

async function fetchJsonOptional(url) {
  try {
    const res = await fetch(url, { headers: { "Cache-Control": "no-cache" } });
    if (!res.ok) return null;
    return await res.json();
  } catch {
    return null;
  }
}

async function remoteObjectExists(relKey) {
  try {
    const res = await fetch(`${PUBLIC_BASE_URL}/${relKey}`, { method: "HEAD" });
    return res.status === 200;
  } catch {
    return false;
  }
}

async function downloadFile(url, dstPath, expectedSha) {
  const res = await fetch(url);
  if (!res.ok || !res.body) {
    throw new Error(`GET ${url} failed: HTTP ${res.status}`);
  }
  const h = crypto.createHash("sha256");
  const out = fs.createWriteStream(dstPath);
  for await (const chunk of res.body) {
    const b = Buffer.from(chunk);
    h.update(b);
    out.write(b);
  }
  await new Promise((resolve, reject) => {
    out.on("finish", resolve);
    out.on("error", reject);
    out.end();
  });
  const got = h.digest("hex");
  if (expectedSha && got !== expectedSha) {
    throw new Error(`SHA-256 mismatch downloading ${url}: got ${got} want ${expectedSha}`);
  }
}

function r2Put(relKey, localPath, contentType, cacheControl) {
  if (dryRun) {
    console.log(`[dry-run] R2 PUT ${R2_BUCKET}/${relKey} (${contentType}, ${cacheControl})`);
    return;
  }
  run("npx", [
    "--yes",
    "wrangler@4",
    "r2",
    "object",
    "put",
    `${R2_BUCKET}/${relKey}`,
    "--file",
    localPath,
    "--content-type",
    contentType,
    "--cache-control",
    cacheControl,
    "--remote",
  ]);
}

function extractArchive(toolBin, archivePath, outDir) {
  fs.mkdirSync(outDir, { recursive: true });
  run(toolBin, ["extract-archive", "--archive", archivePath, "--out-dir", outDir]);
  return outDir;
}

const workDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-r2-publish-"));
try {
  // 1. Build zan-release-tool
  const toolBin = path.join(workDir, process.platform === "win32" ? "zan-release-tool.exe" : "zan-release-tool");
  console.log("Building zan-release-tool ...");
  run("go", ["build", "-trimpath", "-o", toolBin, "./cmd/zan-release-tool"], { cwd: updaterDir });

  // P1-2 + Review P1: Renewal mode — cryptographically verifies live latest.json AND cross-checks
  // against immutable releases/<ver>/manifest.json BEFORE re-signing a fresh TTL (prevents R2 signing oracle).
  if (renewLatestOnly) {
    const liveEnv = await fetchJsonOptional(`${PUBLIC_BASE_URL}/latest.json`);
    if (!liveEnv) {
      throw new Error(`Could not fetch live latest.json from ${PUBLIC_BASE_URL}/latest.json`);
    }
    const prevEnvPath = path.join(workDir, "prev-latest.json");
    fs.writeFileSync(prevEnvPath, JSON.stringify(liveEnv));

    // 1. Verify Ed25519 signature against pinned keys (allows expired TTL only, rejects any tamper).
    const liveManifest = verifyEnvelopeWithTool(toolBin, prevEnvPath, { allowExpired: true });
    if (Array.isArray(liveManifest.revokedKeyIds) && liveManifest.revokedKeyIds.length > 0) {
      throw new Error(
        "Refusing automated release-key renewal for manifest with revokedKeyIds; renew manually with offline root key.",
      );
    }

    // 2. Cross-check against immutable signed releases/<ver>/manifest.json (non-timestamp fields must match).
    const immEnv = await fetchJsonOptional(`${PUBLIC_BASE_URL}/releases/${liveManifest.version}/manifest.json`);
    if (!immEnv) {
      throw new Error(`Missing immutable releases/${liveManifest.version}/manifest.json for renewal verification`);
    }
    const immEnvPath = path.join(workDir, "immutable-manifest.json");
    fs.writeFileSync(immEnvPath, JSON.stringify(immEnv));
    const immManifest = verifyEnvelopeWithTool(toolBin, immEnvPath, { allowExpired: true });
    if (stripTimestamps(liveManifest) !== stripTimestamps(immManifest)) {
      throw new Error(
        `Refusing renewal: latest.json payload diverges from signed immutable releases/${liveManifest.version}/manifest.json`,
      );
    }

    delete liveManifest.publishedAt;
    delete liveManifest.expiresAt;
    const unsignedPath = path.join(workDir, "renew-unsigned.json");
    const signedPath = path.join(workDir, "latest.json");
    fs.writeFileSync(unsignedPath, JSON.stringify(liveManifest, null, 2));
    const signArgs = [
      "build-manifest",
      "--in",
      unsignedPath,
      "--prev-envelope",
      prevEnvPath,
      "--allow-same-version",
      "--key-id",
      keyId,
      "--out",
      signedPath,
    ];
    if (privKeyFile) signArgs.push("--priv-key-file", privKeyFile);
    run(toolBin, signArgs);
    r2Put("latest.json", signedPath, "application/json; charset=utf-8", "no-cache");
    console.log(`Renewed latest.json TTL for Zan ${liveManifest.version} successfully.`);
    process.exit(0);
  }

  // Layer A fast path: publish a shell-only hotfix (~125 KB) without re-packaging 400 MB binaries,
  // preserving the cryptographically verified platforms/minBinaryVersion from live latest.json.
  if (shellOnly) {
    const liveEnv = await fetchJsonOptional(`${PUBLIC_BASE_URL}/latest.json`);
    if (!liveEnv) {
      throw new Error(`--shell-only requires an existing live latest.json at ${PUBLIC_BASE_URL}/latest.json`);
    }
    const prevEnvPath = path.join(workDir, "prev-latest.json");
    fs.writeFileSync(prevEnvPath, JSON.stringify(liveEnv));
    const prevManifest = verifyEnvelopeWithTool(toolBin, prevEnvPath, { allowExpired: true });
    if (prevManifest.engineVersion !== engineManifest.engineVersion) {
      throw new Error(
        `Refusing --shell-only publish: live engineVersion (${prevManifest.engineVersion}) != repo engine-manifest.json (${engineManifest.engineVersion}); run full Release Zan instead.`,
      );
    }

    const shellTarName = `zan-shell-${version}.tar.gz`;
    const shellTarPath = path.join(workDir, shellTarName);
    const shellPack = JSON.parse(
      runCapture(toolBin, ["shell-pack", "--shell-dir", shellDir, "--out", shellTarPath]),
    );
    console.log(`Layer A shell-only archive: ${shellPack.size} bytes (${shellPack.sha256})`);

    const unsignedManifest = {
      schemaVersion: 1,
      channel: prevManifest.channel || "stable",
      version,
      engineVersion: prevManifest.engineVersion,
      minBinaryVersion: prevManifest.minBinaryVersion || prevManifest.version,
      rolloutPercent: 100,
      shell: {
        url: `releases/${version}/${shellTarName}`,
        sha256: shellPack.sha256,
        size: shellPack.size,
        engineVersion: prevManifest.engineVersion,
      },
      platforms: prevManifest.platforms,
    };

    const unsignedPath = path.join(workDir, "unsigned-shell-manifest.json");
    const signedPath = path.join(workDir, "latest.json");
    fs.writeFileSync(unsignedPath, JSON.stringify(unsignedManifest, null, 2));

    const signArgs = [
      "build-manifest",
      "--in",
      unsignedPath,
      "--prev-envelope",
      prevEnvPath,
      "--key-id",
      keyId,
      "--out",
      signedPath,
    ];
    if (privKeyFile) signArgs.push("--priv-key-file", privKeyFile);
    if (allowSameVersion) signArgs.push("--allow-same-version");
    run(toolBin, signArgs);

    const immutableObjects = [
      { key: `releases/${version}/${shellTarName}`, file: shellTarPath, ct: "application/gzip" },
      { key: `releases/${version}/manifest.json`, file: signedPath, ct: "application/json; charset=utf-8" },
    ];
    if (!dryRun && !allowOverwriteDev) {
      for (const obj of immutableObjects) {
        if (await remoteObjectExists(obj.key)) {
          throw new Error(`Refusing to overwrite existing immutable R2 object: ${obj.key}`);
        }
      }
    }
    for (const obj of immutableObjects) {
      r2Put(obj.key, obj.file, obj.ct, "public, max-age=31536000, immutable");
    }
    r2Put("latest.json", signedPath, "application/json; charset=utf-8", "no-cache");
    console.log(`Published Layer A shell-only Zan ${version} to R2 (${R2_BUCKET}) successfully.`);
    process.exit(0);
  }

  // 2. Locate release assets
  const macDmg = path.join(assetsDir, `Zan-${version}-darwin-arm64.dmg`);
  const macTar = path.join(assetsDir, `Zan-${version}-darwin-arm64.tar.gz`);
  const winExe = path.join(assetsDir, `Zan-Setup-${version}-win32-x64.exe`);
  const winZip = path.join(assetsDir, `Zan-${version}-win32-x64.zip`);
  const sumsTxt = path.join(assetsDir, "SHA256SUMS.txt");

  for (const required of [macDmg, macTar, winExe, winZip, sumsTxt]) {
    if (!fs.existsSync(required)) {
      throw new Error(`Missing required release asset: ${required}`);
    }
  }

  // 3. Build Layer A shell-only archive (~125 KB)
  const shellTarName = `zan-shell-${version}.tar.gz`;
  const shellTarPath = path.join(workDir, shellTarName);
  const shellPack = JSON.parse(
    runCapture(toolBin, ["shell-pack", "--shell-dir", shellDir, "--out", shellTarPath]),
  );
  console.log(`Layer A shell archive: ${shellPack.size} bytes (${shellPack.sha256})`);

  // 4. Unpack current release bundles & compute platform-aware canonical treeSha256 (P0-2)
  const curMacDir = extractArchive(toolBin, macTar, path.join(workDir, "cur-mac"));
  const curWinDir = extractArchive(toolBin, winZip, path.join(workDir, "cur-win"));
  const curMacTree = runCapture(toolBin, ["tree-hash", "--platform", "darwin-arm64", "--dir", curMacDir]);
  const curWinTree = runCapture(toolBin, ["tree-hash", "--platform", "win32-x64", "--dir", curWinDir]);
  console.log(`Current treeSha256 darwin-arm64: ${curMacTree}`);
  console.log(`Current treeSha256 win32-x64:    ${curWinTree}`);

  // 5. Fetch & cryptographically verify live latest.json before trusting minBinaryVersion or base versions.
  const prevEnv = await fetchJsonOptional(`${PUBLIC_BASE_URL}/latest.json`);
  const prevEnvPath = path.join(workDir, "prev-latest.json");
  const baseVersions = [];
  let prevManifest = null;
  if (prevEnv) {
    fs.writeFileSync(prevEnvPath, JSON.stringify(prevEnv));
    prevManifest = verifyEnvelopeWithTool(toolBin, prevEnvPath, { allowExpired: true });
    if (prevManifest && prevManifest.version && prevManifest.version !== version) {
      baseVersions.push(prevManifest);
      // Also collect recent ancestors from prior signed manifests (up to maxDeltaBases)
      const macDeltas = prevManifest.platforms?.["darwin-arm64"]?.deltas || [];
      for (const d of macDeltas) {
        if (baseVersions.length >= maxDeltaBases) break;
        if (d.fromVersion && d.fromVersion !== version && !baseVersions.some((b) => b.version === d.fromVersion)) {
          const oldEnv = await fetchJsonOptional(`${PUBLIC_BASE_URL}/releases/${d.fromVersion}/manifest.json`);
          if (oldEnv) {
            const oldPath = path.join(workDir, `old-manifest-${d.fromVersion}.json`);
            fs.writeFileSync(oldPath, JSON.stringify(oldEnv));
            const oldM = verifyEnvelopeWithTool(toolBin, oldPath, { allowExpired: true });
            if (oldM && oldM.version === d.fromVersion) baseVersions.push(oldM);
          }
        }
      }
    }
  }

  // P1-1: Auto-resolve minBinaryVersion so shell-only releases activate Layer A (~126 KB) automatically.
  let minBinaryVersion = explicitMinBinaryVersion;
  if (!minBinaryVersion) {
    minBinaryVersion = version;
    if (prevManifest && prevManifest.engineVersion === engineManifest.engineVersion && prevManifest.minBinaryVersion) {
      const prevTag = `v${prevManifest.version}`;
      try {
        // Verify tag exists and no native binary/packaging/engine files changed since prevTag.
        runCapture("git", ["rev-parse", "-q", "--verify", `refs/tags/${prevTag}`], { cwd: rootDir });
        const nativeDiff = runCapture(
          "git",
          ["diff", "--name-only", `${prevTag}..HEAD`, "--", "updater/", "scripts/release/", "engine-manifest.json"],
          { cwd: rootDir },
        );
        if (nativeDiff === "") {
          minBinaryVersion = prevManifest.minBinaryVersion;
          console.log(`Shell-only release detected since ${prevTag}: inheriting minBinaryVersion=${minBinaryVersion} (Layer A enabled)`);
        }
      } catch {
        // Previous tag not in local git history; conservatively require Layer B (minBinaryVersion = version).
      }
    }
  }

  // 6. Generate Layer B .zdelta patches against recent prior releases
  const macDeltas = [];
  const winDeltas = [];
  const deltaUploads = [];
  const macTarInfo = sha256AndSize(macTar);
  const winZipInfo = sha256AndSize(winZip);

  for (const baseM of baseVersions) {
    const baseVer = baseM.version;
    for (const [platKey, isMac, curDir, curArchiveInfo, targetList] of [
      ["darwin-arm64", true, curMacDir, macTarInfo, macDeltas],
      ["win32-x64", false, curWinDir, winZipInfo, winDeltas],
    ]) {
      const basePlat = baseM.platforms?.[platKey];
      if (!basePlat?.archive?.url || !basePlat?.archive?.sha256) continue;
      console.log(`Building Layer B .zdelta (${platKey}): ${baseVer} -> ${version} ...`);
      try {
        const baseArchPath = path.join(workDir, `base-${platKey}-${baseVer}${isMac ? ".tar.gz" : ".zip"}`);
        await downloadFile(`${PUBLIC_BASE_URL}/${basePlat.archive.url}`, baseArchPath, basePlat.archive.sha256);
        const baseExtract = extractArchive(toolBin, baseArchPath, path.join(workDir, `base-dir-${platKey}-${baseVer}`));
        const baseTree = runCapture(toolBin, ["tree-hash", "--platform", platKey, "--dir", baseExtract]);
        if (basePlat.treeSha256 && baseTree !== basePlat.treeSha256) {
          console.warn(`Skipping delta for ${platKey} ${baseVer}: extracted treeSha256 mismatch`);
          continue;
        }
        const deltaFileName = `${platKey}-from-${baseVer}.zdelta`;
        const deltaOut = path.join(workDir, deltaFileName);
        const stats = JSON.parse(
          runCapture(toolBin, [
            "delta",
            "--old-dir",
            baseExtract,
            "--new-dir",
            curDir,
            "--platform",
            platKey,
            "--from-version",
            baseVer,
            "--to-version",
            version,
            "--out",
            deltaOut,
          ]),
        );
        if (stats.DeltaSize < curArchiveInfo.size * DELTA_FALLBACK_RATIO) {
          const relKey = `releases/${version}/deltas/${deltaFileName}`;
          targetList.push({
            fromVersion: baseVer,
            fromTreeSha256: baseTree,
            url: relKey,
            sha256: stats.DeltaSHA256,
            size: stats.DeltaSize,
            format: "zdelta-v1",
          });
          deltaUploads.push({ relKey, localPath: deltaOut });
          const pct = ((1 - stats.DeltaSize / curArchiveInfo.size) * 100).toFixed(1);
          console.log(`  -> ${deltaFileName}: ${stats.DeltaSize} B (${pct}% smaller than full archive)`);
        } else {
          console.log(`  -> skipping ${deltaFileName} (${stats.DeltaSize} B >= 80% of full archive)`);
        }
      } catch (err) {
        console.warn(`Delta generation skipped for ${platKey} from ${baseVer}: ${err.message}`);
      }
    }
  }

  // 7. Build & Ed25519-sign single-file manifest envelope (enforces monotonic version > live)
  const macDmgInfo = sha256AndSize(macDmg);
  const winExeInfo = sha256AndSize(winExe);
  const unsignedManifest = {
    schemaVersion: 1,
    channel: "stable",
    version,
    engineVersion: engineManifest.engineVersion,
    minBinaryVersion,
    rolloutPercent: 100,
    shell: {
      url: `releases/${version}/${shellTarName}`,
      sha256: shellPack.sha256,
      size: shellPack.size,
      engineVersion: engineManifest.engineVersion,
    },
    platforms: {
      "darwin-arm64": {
        installer: {
          url: `releases/${version}/Zan-${version}-darwin-arm64.dmg`,
          sha256: macDmgInfo.sha256,
          size: macDmgInfo.size,
          label: "Apple Silicon, DMG",
        },
        archive: {
          url: `releases/${version}/Zan-${version}-darwin-arm64.tar.gz`,
          sha256: macTarInfo.sha256,
          size: macTarInfo.size,
        },
        treeSha256: curMacTree,
        deltas: macDeltas,
      },
      "win32-x64": {
        installer: {
          url: `releases/${version}/Zan-Setup-${version}-win32-x64.exe`,
          sha256: winExeInfo.sha256,
          size: winExeInfo.size,
          label: "x64, Installer",
        },
        archive: {
          url: `releases/${version}/Zan-${version}-win32-x64.zip`,
          sha256: winZipInfo.sha256,
          size: winZipInfo.size,
        },
        treeSha256: curWinTree,
        deltas: winDeltas,
      },
    },
  };

  const unsignedPath = path.join(workDir, "unsigned-manifest.json");
  const signedPath = path.join(workDir, "latest.json");
  fs.writeFileSync(unsignedPath, JSON.stringify(unsignedManifest, null, 2));

  const signArgs = [
    "build-manifest",
    "--in",
    unsignedPath,
    "--key-id",
    keyId,
    "--out",
    signedPath,
  ];
  if (privKeyFile) signArgs.push("--priv-key-file", privKeyFile);
  if (fs.existsSync(prevEnvPath)) signArgs.push("--prev-envelope", prevEnvPath);
  if (allowSameVersion) signArgs.push("--allow-same-version");
  run(toolBin, signArgs);

  // 8. P1-2: Refuse overwriting immutable objects under releases/<version>/
  const immutableObjects = [
    { key: `releases/${version}/Zan-${version}-darwin-arm64.dmg`, file: macDmg, ct: "application/x-apple-diskimage" },
    { key: `releases/${version}/Zan-${version}-darwin-arm64.tar.gz`, file: macTar, ct: "application/gzip" },
    { key: `releases/${version}/Zan-Setup-${version}-win32-x64.exe`, file: winExe, ct: "application/vnd.microsoft.portable-executable" },
    { key: `releases/${version}/Zan-${version}-win32-x64.zip`, file: winZip, ct: "application/zip" },
    { key: `releases/${version}/SHA256SUMS.txt`, file: sumsTxt, ct: "text/plain; charset=utf-8" },
    { key: `releases/${version}/${shellTarName}`, file: shellTarPath, ct: "application/gzip" },
    ...deltaUploads.map((d) => ({ key: d.relKey, file: d.localPath, ct: "application/octet-stream" })),
    { key: `releases/${version}/manifest.json`, file: signedPath, ct: "application/json; charset=utf-8" },
  ];

  if (!dryRun && !allowOverwriteDev) {
    for (const obj of immutableObjects) {
      if (await remoteObjectExists(obj.key)) {
        throw new Error(`Refusing to overwrite existing immutable R2 object: ${obj.key}`);
      }
    }
  }

  for (const obj of immutableObjects) {
    r2Put(obj.key, obj.file, obj.ct, "public, max-age=31536000, immutable");
  }

  // 9. P1-1: Single atomic PUT flipping live latest.json LAST after all immutable assets exist.
  r2Put("latest.json", signedPath, "application/json; charset=utf-8", "no-cache");
  console.log(`Published Zan ${version} to R2 (${R2_BUCKET}) successfully.`);
} finally {
  fs.rmSync(workDir, { recursive: true, force: true });
}
