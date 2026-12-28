// Required PR/merge-group check on engine-manifest.json: fetch only when a pinned host changes.
// Each downloaded file is checked against its own manifest before the archive reader sees it.
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { pipeline } from "node:stream/promises";
import { fileURLToPath } from "node:url";
import { PLATFORMS, showAt } from "./engine-build-id.mjs";
import { compare, inventory, markdown } from "./verify-host-artifacts.mjs";

async function readPin(manifest, id) {
  const a = manifest.artifacts[id.platform];
  const url = new URL(a.url, manifest.r2BaseUrl.replace(/\/?$/, "/"));
  if (url.protocol !== "https:" || !/^[a-f0-9]{64}$/.test(a.sha256) ||
      !Number.isSafeInteger(a.size) || a.size <= 0) throw new Error("Invalid host pin: " + id.platform);
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-pin-"));
  try {
    const response = await fetch(url);
    if (!response.ok) throw new Error(`HTTP ${response.status} for ${url}`);
    const dest = path.join(tmp, path.basename(url.pathname));
    const hash = crypto.createHash("sha256");
    let bytes = 0;
    await pipeline(response.body, async function* (source) {
      for await (const chunk of source) {
        bytes += chunk.length;
        if (bytes > a.size) throw new Error("Host exceeds pinned download size");
        hash.update(chunk);
        yield chunk;
      }
    }, fs.createWriteStream(dest, { flags: "wx" }));
    if (bytes !== a.size || hash.digest("hex") !== a.sha256) throw new Error("Host size or SHA-256 mismatch: " + id.platform);
    return inventory(dest, id);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
}

function resolvePinUrl(baseUrl, relOrAbs) {
  if (!relOrAbs) return "";
  if (/^https?:\/\//i.test(relOrAbs)) return new URL(relOrAbs).href;
  if (!baseUrl) return relOrAbs;
  return new URL(relOrAbs, baseUrl.replace(/\/?$/, "/")).href;
}

function parseExactLength(header, pattern) {
  const m = typeof header === "string" ? header.trim().match(pattern) : null;
  if (!m) return null;
  const n = Number(m[1]);
  return Number.isSafeInteger(n) && n >= 0 ? n : null;
}

export async function probePinUrl(urlString, expectedSize, label = "host artifact", fetchImpl = fetch) {
  const url = new URL(urlString);
  if (url.protocol !== "https:") throw new Error(`Invalid non-HTTPS URL for ${label}: ${url.href}`);
  if (!Number.isSafeInteger(expectedSize) || expectedSize <= 0) {
    throw new Error(`Invalid expected size for ${label}: ${expectedSize}`);
  }
  const head = await fetchImpl(url.href, { method: "HEAD", headers: { "Cache-Control": "no-cache" } });
  try {
    if (head.status === 200) {
      const actual = parseExactLength(head.headers?.get?.("content-length"), /^(\d+)$/);
      if (actual !== expectedSize) {
        throw new Error(`HEAD size mismatch for ${label} (${url.href}): expected ${expectedSize}, got ${actual ?? "missing"}`);
      }
      return { url: url.href, method: "HEAD", status: 200, size: actual };
    }
    if (head.status !== 405) {
      throw new Error(`HEAD HTTP ${head.status} for ${label} (${url.href})`);
    }
  } finally {
    await head.body?.cancel?.().catch(() => {});
  }
  const get = await fetchImpl(url.href, {
    method: "GET",
    headers: { Range: "bytes=0-0", "Cache-Control": "no-cache" },
  });
  try {
    if (get.status === 206) {
      const actual = parseExactLength(get.headers?.get?.("content-range"), /^bytes\s+\d+-\d+\/(\d+)$/i);
      if (actual !== expectedSize) {
        throw new Error(`Range GET size mismatch for ${label} (${url.href}): expected ${expectedSize}, got ${actual ?? "missing"}`);
      }
      return { url: url.href, method: "GET", status: 206, size: actual };
    }
    if (get.status === 200) {
      const actual = parseExactLength(get.headers?.get?.("content-length"), /^(\d+)$/);
      if (actual !== expectedSize) {
        throw new Error(`GET size mismatch for ${label} (${url.href}): expected ${expectedSize}, got ${actual ?? "missing"}`);
      }
      return { url: url.href, method: "GET", status: 200, size: actual };
    }
    throw new Error(`Range GET HTTP ${get.status} for ${label} (${url.href})`);
  } finally {
    await get.body?.cancel?.().catch(() => {});
  }
}

export async function verifyPins(previous, next, read = readPin, probe = probePinUrl) {
  const reports = [];
  const baseChanged = (previous.r2BaseUrl ?? "") !== (next.r2BaseUrl ?? "");
  for (const platform of PLATFORMS) {
    const old = previous.artifacts[platform], pin = next.artifacts[platform];
    if (!old?.sha256 || !pin?.sha256) throw new Error("Missing host pin: " + platform);
    if (old.sha256 === pin.sha256) {
      const oldMainUrl = resolvePinUrl(previous.r2BaseUrl, old.url);
      const nextMainUrl = resolvePinUrl(next.r2BaseUrl, pin.url);
      if (baseChanged || oldMainUrl !== nextMainUrl) {
        if (!nextMainUrl) throw new Error(`Missing host URL for ${platform}`);
        await probe(nextMainUrl, pin.size, `${platform} main artifact`);
      }
      const oldDeltasByUrl = new Map(
        (old.deltas ?? [])
          .map((d) => [resolvePinUrl(previous.r2BaseUrl, d?.url), d])
          .filter(([u]) => Boolean(u)),
      );
      for (const delta of pin.deltas ?? []) {
        const nextDeltaUrl = resolvePinUrl(next.r2BaseUrl, delta?.url);
        const prevDelta = oldDeltasByUrl.get(nextDeltaUrl);
        if (baseChanged || !prevDelta || prevDelta.sha256 !== delta.sha256 || prevDelta.size !== delta.size) {
          if (!nextDeltaUrl) throw new Error(`Missing delta URL for ${platform}`);
          await probe(nextDeltaUrl, delta.size, `${platform} delta ${delta.fromEngineVersion ?? delta.url}`);
        }
      }
      continue;
    }
    if (!pin.build?.gnProfile) throw new Error("Missing host gnProfile: " + platform);
    if (!old.build?.gnProfile) throw new Error("Missing baseline host gnProfile: " + platform);
    const baseId = { platform, role: "host", profile: old.build.gnProfile };
    const nextId = { platform, role: "host", profile: pin.build.gnProfile };
    const base = await read(previous, baseId);
    reports.push(
      compare(await read(next, nextId), base, {
        allowProfileChange: old.build.gnProfile !== pin.build.gnProfile,
      }),
    );
    for (const delta of pin.deltas ?? []) {
      const nextDeltaUrl = resolvePinUrl(next.r2BaseUrl, delta?.url);
      if (!nextDeltaUrl) throw new Error(`Missing delta URL for ${platform}`);
      await probe(nextDeltaUrl, delta.size, `${platform} delta ${delta.fromEngineVersion ?? delta.url}`);
    }
  }
  return reports;
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const repo = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "../..");
  const base = process.argv[2];
  if (!/^[a-f0-9]{40}$/.test(base ?? "")) throw new Error("Expected the PR or merge group's base SHA");
  const previous = JSON.parse(showAt(repo, base, "engine-manifest.json"));
  const next = JSON.parse(fs.readFileSync(path.join(repo, "engine-manifest.json"), "utf8"));
  for (const report of await verifyPins(previous, next)) {
    console.log(JSON.stringify(report));
    const table = markdown(report);
    console.log(table);
    if (process.env.GITHUB_STEP_SUMMARY) fs.appendFileSync(process.env.GITHUB_STEP_SUMMARY, table);
    if (!report.passed) process.exitCode = 1;
  }
}
