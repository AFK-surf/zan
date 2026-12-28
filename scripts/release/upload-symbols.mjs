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
import { fileURLToPath } from "node:url";

// macOS symbols are required. Zan's own Windows binaries are built without debug info so far: a Windows directory
// with nothing in it is a warning, and whatever it does hold is held to the same result.
const PLATFORMS = {
  "darwin-arm64": { types: ["dsym"], required: true },
  "win32-x64": { types: ["pdb", "pe"], required: false },
};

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
  const wanted = scan.json.files.map((f) => f?.debugId);
  if (wanted.some((id) => typeof id !== "string" || id === "")) {
    throw new Error(`The scan of ${platform} symbols in ${dir} named a file without a debug id`);
  }
  if (wanted.length === 0) {
    if (kind.required) throw new Error(`No ${platform} debug symbols recognised in ${dir}: crashes of this release could not be read`);
    log(`::warning::no ${platform} debug symbols recognised in ${dir}`);
    return { platform, debugIds: [] };
  }

  const up = cliJson(cli, ["debug-files", "upload", ...typeArgs, "--wait", "--json", dir], run);
  // Every state reported for a debug id counts: one file of it assembled and another rejected is not "ok".
  const states = new Map();
  for (const f of Array.isArray(up.json?.files) ? up.json.files : []) {
    states.set(f?.debugId, [...(states.get(f?.debugId) || []), String(f?.state)]);
  }
  const notOk = [...new Set(wanted)].filter((id) => !states.has(id) || states.get(id).some((s) => s !== "ok"));
  if (up.status !== 0 || up.json?.uploaded !== true || notOk.length > 0) {
    const detail = notOk.map((id) => `${id}: ${states.has(id) ? [...new Set(states.get(id))].join("/") : "not reported"}`).join(", ");
    throw new Error(
      `Sentry did not take the ${platform} debug symbols (${up.failure || `exit ${up.status}`}${detail ? `; ${detail}` : ""})`,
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
