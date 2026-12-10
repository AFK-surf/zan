#!/usr/bin/env node
/**
 * Release size gate: stops a release whose download grew sharply against the live one.
 *
 * 0.4.0 shipped a Windows installer 76 MiB (+50%) larger than 0.3.8 because nothing compared them.
 * Each of the four artifacts is compared with the same platform and role in the live manifest;
 * growth above BOTH limits fails unless the release names the artifact and gives a reason.
 */
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { fetchR2JsonObject } from "./r2-state.mjs";

export const MAX_GROWTH_BYTES = 10 * 1024 * 1024;
export const MAX_GROWTH_RATIO = 0.1;

export function artifactRoles(version) {
  return [
    { id: "darwin-arm64/installer", platform: "darwin-arm64", role: "installer", file: `Zan-${version}-darwin-arm64.dmg` },
    { id: "darwin-arm64/archive", platform: "darwin-arm64", role: "archive", file: `Zan-${version}-darwin-arm64.tar.gz` },
    { id: "win32-x64/installer", platform: "win32-x64", role: "installer", file: `Zan-Setup-${version}-win32-x64.exe` },
    { id: "win32-x64/archive", platform: "win32-x64", role: "archive", file: `Zan-${version}-win32-x64.zip` },
  ];
}

/** `--allow "win32-x64/installer,win32-x64/archive: Chromium 161 adds X"` -> { ids:Set, reason } */
export function parseAllowance(text) {
  const raw = (text || "").trim();
  if (!raw) return { ids: new Set(), reason: "" };
  const i = raw.indexOf(":");
  const ids = (i < 0 ? "" : raw.slice(0, i)).split(",").map((s) => s.trim()).filter(Boolean);
  const reason = i < 0 ? "" : raw.slice(i + 1).trim();
  if (ids.length === 0 || reason.length < 10 || /[\r\n]/.test(raw)) {
    throw new Error(`Size allowance must be one line, "<platform>/<role>[,...]: <reason of at least 10 characters>", got ${JSON.stringify(raw)}`);
  }
  return { ids: new Set(ids), reason };
}

/**
 * previous: the live manifest payload (or null on a first release); sizes: { id: bytes } of this release.
 * Returns one row per artifact; `blocked` rows fail the gate.
 */
export function evaluateSizes({ version, previous, sizes, allowance = { ids: new Set(), reason: "" } }) {
  const known = new Set(artifactRoles(version).map((a) => a.id));
  for (const id of allowance.ids) {
    if (!known.has(id)) throw new Error(`Size allowance names an unknown artifact: ${id}`);
  }
  return artifactRoles(version).map((a) => {
    const size = sizes[a.id];
    if (!Number.isInteger(size) || size <= 0) throw new Error(`Missing size for ${a.id}`);
    const prev = previous?.platforms?.[a.platform]?.[a.role]?.size;
    if (!Number.isInteger(prev) || prev <= 0) return { ...a, size, prev: null, growth: null, over: false, allowed: false, blocked: false };
    const growth = size - prev;
    const over = growth > MAX_GROWTH_BYTES && growth > prev * MAX_GROWTH_RATIO;
    const allowed = over && allowance.ids.has(a.id);
    return { ...a, size, prev, growth, over, allowed, blocked: over && !allowed };
  });
}

const mib = (n) => `${(n / 1048576).toFixed(1)} MiB`;

export function formatRow(r, prevVersion) {
  if (r.prev === null) return `${r.id}: ${mib(r.size)} (no ${prevVersion || "previous"} size to compare)`;
  const pct = ((r.growth / r.prev) * 100).toFixed(1);
  const verdict = r.blocked ? "BLOCKED" : r.allowed ? "allowed" : "ok";
  return `${r.id}: ${mib(r.prev)} -> ${mib(r.size)} (${r.growth >= 0 ? "+" : ""}${mib(r.growth)}, ${r.growth >= 0 ? "+" : ""}${pct}%) ${verdict}`;
}

/**
 * The live manifest payload from the bucket itself (the source the publisher trusts), or null only when
 * `latest.json` explicitly does not exist there (a first release). Anything else that is not a manifest
 * with a version and platforms throws: an unreadable baseline must not wave every artifact through.
 */
export async function loadLiveManifest(r2Opts, fetchImpl = fetch) {
  const res = await fetchR2JsonObject("latest.json", r2Opts, fetchImpl);
  if (!res.found) return null;
  let payload;
  try {
    payload = JSON.parse(Buffer.from(res.value.signed, "base64").toString("utf8"));
  } catch {
    throw new Error("Live latest.json is not a signed envelope with a JSON payload; cannot compare sizes");
  }
  if (!payload || typeof payload.version !== "string" || !payload.version || !payload.platforms || typeof payload.platforms !== "object") {
    throw new Error("Live latest.json payload has no version or platforms; cannot compare sizes");
  }
  return payload;
}

/** Runs the gate; returns the process exit code. `log`/`err` receive the report lines. */
export async function runGate({ version, assetsDir, allow = "", r2Opts, fetchImpl = fetch, log = console.log, err = console.error }) {
  const allowance = parseAllowance(allow);
  const sizes = Object.fromEntries(artifactRoles(version).map((a) => [a.id, fs.statSync(path.join(assetsDir, a.file)).size]));
  const previous = await loadLiveManifest(r2Opts, fetchImpl);
  // No shortcut when the live version equals this one: identical files pass with zero growth, and
  // different files under the same version are compared like any other release.
  const rows = evaluateSizes({ version, previous, sizes, allowance });
  if (previous && rows.every((r) => r.prev === null)) {
    throw new Error(`Live manifest ${previous.version} has no size for any of the four artifacts; cannot compare sizes`);
  }
  log(`Size gate: ${previous?.version || "(first release)"} -> ${version}`);
  for (const r of rows) log(`  ${formatRow(r, previous?.version)}`);
  if (allowance.ids.size) log(`  allowance (${[...allowance.ids].join(", ")}): ${allowance.reason}`);
  const blocked = rows.filter((r) => r.blocked);
  if (blocked.length === 0) return 0;
  const ids = blocked.map((r) => r.id).join(",");
  err(
    `Size gate failed: ${ids} grew by more than ${mib(MAX_GROWTH_BYTES)} and ${MAX_GROWTH_RATIO * 100}%. ` +
      `Find what was added (compare the archives' file lists); if the growth is intended, rerun with allow_size_growth="${ids}: <reason>".`,
  );
  return 1;
}

async function main() {
  const args = process.argv.slice(2);
  const flag = (name, fallback = "") => {
    const i = args.indexOf(name);
    return i >= 0 && i + 1 < args.length ? args[i + 1] : fallback;
  };
  const version = flag("--version");
  const assetsDir = flag("--assets-dir");
  if (!version || !assetsDir) {
    console.error('Usage: node scripts/release/size-gate.mjs --version <v> --assets-dir <dir> [--allow "<id>[,<id>]: <reason>"] [--public-feed]');
    process.exit(2);
  }
  // Releases read the bucket through the Cloudflare API (CLOUDFLARE_ACCOUNT_ID / CLOUDFLARE_API_TOKEN).
  // --public-feed is for a look by hand: it reads the public proxy, where a 404 only means "not served".
  const r2Opts = {
    dryRun: args.includes("--public-feed"),
    accountId: process.env.CLOUDFLARE_ACCOUNT_ID || "",
    apiToken: process.env.CLOUDFLARE_API_TOKEN || "",
    bucket: process.env.ZAN_RELEASES_BUCKET || "zan-releases",
  };
  process.exit(await runGate({ version, assetsDir, allow: flag("--allow"), r2Opts }));
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  await main();
}
