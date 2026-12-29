/**
 * Upload one platform's debug symbols to Sentry and hold the release to the result.
 *
 * The CLI's exit code is not enough: it is 0 for a directory in which it recognised nothing. So the directory is
 * scanned first (no network), and after the upload every debug id the scan found must be reported by the server
 * as assembled (`state: "ok"`). That is also what a second run over symbols the server already has reports, so a
 * release dispatched again passes without uploading anything new.
 *
 *   node scripts/release/upload-symbols.mjs --cli <sentry-cli> --platform darwin-arm64|win32-x64 --dir <dir>
 */

import { spawnSync } from "node:child_process";
import path from "node:path";
import { fileURLToPath } from "node:url";

// Both platforms are required: macOS supplies dSYMs, and Windows always supplies PE unwind info (.pdata/.xdata)
// extracted from chrome.dll, chrome.exe, and chrome_elf.dll (plus any optional .pdb files).
const PLATFORMS = {
  "darwin-arm64": { types: ["dsym"], required: true, requiredFiles: [] },
  "win32-x64": { types: ["pdb", "pe"], required: true, requiredFiles: ["chrome.dll", "chrome.exe", "chrome_elf.dll"] },
};

function fileBaseName(entry) {
  if (typeof entry?.name !== "string" || entry.name.trim() === "") return "";
  return path.win32.basename(entry.name.trim()).toLowerCase();
}

function formatState(value) {
  return typeof value === "string" ? value : JSON.stringify(value);
}

function isStateOk(value) {
  return typeof value === "string" && value === "ok";
}

function cliJson(cli, args, run) {
  const res = run(cli, args, { encoding: "utf8", stdio: ["ignore", "pipe", "inherit"], maxBuffer: 16 << 20 });
  let json = null;
  try {
    json = JSON.parse(res.stdout);
  } catch {
    json = null;
  }
  return { status: res.status, json, failure: res.error ? res.error.message : "" };
}

export function uploadSymbols({ cli, platform, dir, run = spawnSync, log = console.log }) {
  const kind = PLATFORMS[platform];
  if (!kind) throw new Error(`Unknown symbol platform ${platform} (expected ${Object.keys(PLATFORMS).join(" or ")})`);
  const typeArgs = kind.types.flatMap((t) => ["--type", t]);

  const scan = cliJson(cli, ["debug-files", "upload", "--no-upload", ...typeArgs, "--json", dir], run);
  if (scan.status !== 0 || !Array.isArray(scan.json?.files)) {
    throw new Error(`Could not scan ${platform} symbols in ${dir}: ${scan.failure || `exit ${scan.status}`}`);
  }
  const scannedFiles = scan.json.files;
  const wanted = scannedFiles.map((f) => f?.debugId);
  if (wanted.some((id) => typeof id !== "string" || id === "")) {
    throw new Error(`The scan of ${platform} symbols in ${dir} named a file without a debug id`);
  }
  if (wanted.length === 0) {
    if (kind.required) throw new Error(`No ${platform} debug symbols recognised in ${dir}: crashes of this release could not be read`);
    log(`::warning::no ${platform} debug symbols recognised in ${dir}`);
    return { platform, debugIds: [] };
  }

  // Enforce required per-file basenames (e.g. chrome.dll, chrome.exe, chrome_elf.dll on win32-x64) and require
  // every scanned (basename, debugId) pair (including optional .pdb files) to report state === "ok" so neither
  // a partial scan nor a same-debugId sibling file can mask a missing or failed upload receipt.
  const requiredNames = kind.requiredFiles.map((n) => n.toLowerCase());
  const scannedPairs = [];
  const seenPairs = new Set();
  const scannedNames = new Set();
  for (const f of scannedFiles) {
    const base = fileBaseName(f);
    if (!base) {
      throw new Error(`The scan of ${platform} symbols in ${dir} named a file without a valid name`);
    }
    scannedNames.add(base);
    const key = `${base}\0${f.debugId}`;
    if (!seenPairs.has(key)) {
      seenPairs.add(key);
      scannedPairs.push({ name: base, debugId: f.debugId });
    }
  }
  if (requiredNames.length > 0) {
    const missingReq = requiredNames.filter((req) => !scannedNames.has(req));
    if (missingReq.length > 0) {
      throw new Error(
        `Missing required ${platform} debug symbol file(s) in ${dir}: ${missingReq.join(", ")}`,
      );
    }
  }

  const up = cliJson(cli, ["debug-files", "upload", ...typeArgs, "--wait", "--json", dir], run);
  // Every state reported for a debug id or (basename, debugId) counts: one file assembled and another missing/rejected is not "ok".
  const states = new Map();
  const namedStates = new Map();
  for (const f of Array.isArray(up.json?.files) ? up.json.files : []) {
    states.set(f?.debugId, [...(states.get(f?.debugId) || []), f?.state]);
    const base = fileBaseName(f);
    if (base && typeof f?.debugId === "string" && f.debugId !== "") {
      const key = `${base}\0${f.debugId}`;
      namedStates.set(key, [...(namedStates.get(key) || []), f?.state]);
    }
  }
  const notOk = [...new Set(wanted)].filter((id) => !states.has(id) || states.get(id).some((s) => !isStateOk(s)));
  const notOkSet = new Set(notOk);
  const pairsNotOk = scannedPairs.filter(({ name, debugId }) => {
    const key = `${name}\0${debugId}`;
    return !namedStates.has(key) || namedStates.get(key).some((s) => !isStateOk(s));
  });
  if (up.status !== 0 || up.json?.uploaded !== true || notOk.length > 0 || pairsNotOk.length > 0) {
    const pairDetails = pairsNotOk
      .filter(({ debugId }) => requiredNames.length > 0 || !notOkSet.has(debugId))
      .map(({ name, debugId }) => {
        const key = `${name}\0${debugId}`;
        return `${name} (${debugId}): ${namedStates.has(key) ? [...new Set(namedStates.get(key).map(formatState))].join("/") : "not reported"}`;
      });
    const details = [
      ...notOk.map((id) => `${id}: ${states.has(id) ? [...new Set(states.get(id).map(formatState))].join("/") : "not reported"}`),
      ...pairDetails,
    ].join(", ");
    throw new Error(
      `Sentry did not take the ${platform} debug symbols (${up.failure || `exit ${up.status}`}${details ? `; ${details}` : ""})`,
    );
  }
  log(`${platform}: Sentry holds ${new Set(wanted).size} debug file(s): ${[...new Set(wanted)].join(", ")}`);
  return { platform, debugIds: [...new Set(wanted)] };
}

if (process.argv[1] && fileURLToPath(import.meta.url) === process.argv[1]) {
  const flag = (name) => {
    const i = process.argv.indexOf(name);
    return i >= 0 ? process.argv[i + 1] || "" : "";
  };
  try {
    const opts = { cli: flag("--cli"), platform: flag("--platform"), dir: flag("--dir") };
    for (const [name, value] of Object.entries(opts)) if (!value) throw new Error(`Missing --${name}`);
    uploadSymbols(opts);
  } catch (err) {
    console.error(`::error::${err.message}`);
    process.exit(1);
  }
}
