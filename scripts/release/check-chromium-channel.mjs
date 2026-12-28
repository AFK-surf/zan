#!/usr/bin/env node
/**
 * Release Chromium Stable channel gate: prevents accidentally shipping a Beta/Canary/Dev
 * or early-stable Chromium milestone before its official Stable promotion date.
 *
 * Reads `engine/VERSION` and `engine-manifest.json`, verifies their pinned Chromium version
 * agrees (`chromiumVersion` is required; `-m<ver>` suffix of `engineVersion` is also checked),
 * then queries Chromium Dash:
 *   - `fetch_milestone_schedule?mstone=<pinnedMilestone>`: authoritative `stable_date` (UTC).
 *     If `now < stable_date`, fails closed (exit 1) unless a non-empty single-line
 *     --allow-channel-mismatch "<reason>" (or INPUT_ALLOW_CHANNEL_MISMATCH) is supplied.
 *   - `fetch_releases?channel=Stable&platform=<Mac|Windows>&num=1`: used to emit a non-blocking
 *     `::warning::` when the pinned version lags behind current Mac/Windows Stable.
 *   - If Chromium Dash milestone schedule is unreachable / invalid:
 *     with `--strict-network` and no valid override reason -> exit 1;
 *     with `--strict-network` and a valid single-line override reason -> `::warning::` and exit 0;
 *     without `--strict-network` -> `::warning::` and exit 0.
 */
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

export const DEFAULT_DASH_BASE_URL = "https://chromiumdash.appspot.com";
export const DEFAULT_TIMEOUT_MS = 10_000;
export const DEFAULT_RETRY_DELAYS_MS = [500, 1500];
export const PLATFORMS = ["Mac", "Windows"];

const VERSION_RE = /^(\d+)\.(\d+)\.(\d+)\.(\d+)$/;
const TZ_SUFFIX_RE = /(?:Z|[+-]\d{2}:?\d{2})$/i;

export function escapeActionsCommand(text) {
  return String(text).replace(/%/g, "%25").replace(/\r/g, "%0D").replace(/\n/g, "%0A");
}

export function normalizeAllowReason(raw) {
  if (typeof raw !== "string") return { valid: false, reason: "", multiline: false };
  const trimmed = raw.trim();
  if (!trimmed) return { valid: false, reason: "", multiline: false };
  if (/[\r\n]/.test(trimmed)) return { valid: false, reason: "", multiline: true };
  return { valid: true, reason: trimmed, multiline: false };
}

export function parseChromiumVersion(raw, label = "Chromium version") {
  if (typeof raw !== "string") {
    throw new Error(`Invalid ${label}: expected string, got ${typeof raw}`);
  }
  const trimmed = raw.trim();
  const match = VERSION_RE.exec(trimmed);
  if (!match) {
    throw new Error(`Invalid ${label} ${JSON.stringify(trimmed)} (expected <major>.<minor>.<build>.<patch>)`);
  }
  const parts = match.slice(1).map((n) => Number.parseInt(n, 10));
  if (parts[0] <= 0 || parts.some((n) => !Number.isSafeInteger(n) || n < 0)) {
    throw new Error(`Invalid ${label} ${JSON.stringify(trimmed)}`);
  }
  return { raw: trimmed, parts, milestone: parts[0] };
}

export function compareChromiumVersions(aParts, bParts) {
  for (let i = 0; i < 4; i += 1) {
    if (aParts[i] !== bParts[i]) return aParts[i] < bParts[i] ? -1 : 1;
  }
  return 0;
}

/**
 * Validates `engine/VERSION` against `engine-manifest.json`.
 * Requires `manifest.chromiumVersion` to be present and equal to `engine/VERSION`, and checks
 * the `-m<ver>` suffix of `manifest.engineVersion` (case-insensitive) when present.
 */
export function verifyPinnedVersion({ versionText, manifest }) {
  const pinned = parseChromiumVersion(versionText, "engine/VERSION");
  if (!manifest || typeof manifest !== "object" || Array.isArray(manifest)) {
    throw new Error("Invalid engine-manifest.json: expected JSON object");
  }

  if (typeof manifest.chromiumVersion !== "string" || !manifest.chromiumVersion.trim()) {
    throw new Error("Missing required engine-manifest.json chromiumVersion");
  }
  const manifestChromium = parseChromiumVersion(manifest.chromiumVersion, "engine-manifest.json chromiumVersion");
  if (manifestChromium.raw !== pinned.raw) {
    throw new Error(
      `Version mismatch: engine/VERSION is ${pinned.raw}, but engine-manifest.json chromiumVersion is ${manifestChromium.raw}`,
    );
  }

  if (typeof manifest.engineVersion === "string" && manifest.engineVersion.trim()) {
    const engineVer = manifest.engineVersion.trim();
    const m = /-m(.+)$/i.exec(engineVer);
    if (m) {
      const embedded = m[1].trim();
      if (embedded !== pinned.raw) {
        throw new Error(
          `Version mismatch: engine/VERSION is ${pinned.raw}, but engine-manifest.json engineVersion is ${engineVer} (embedded ${embedded})`,
        );
      }
    }
  }

  return pinned;
}

export function buildDashUrl(platform, baseUrl = DEFAULT_DASH_BASE_URL) {
  const trimmedBase = (baseUrl || DEFAULT_DASH_BASE_URL).replace(/\/+$/, "");
  return `${trimmedBase}/fetch_releases?channel=Stable&platform=${encodeURIComponent(platform)}&num=1`;
}

export function buildMilestoneScheduleUrl(milestone, baseUrl = DEFAULT_DASH_BASE_URL) {
  const trimmedBase = (baseUrl || DEFAULT_DASH_BASE_URL).replace(/\/+$/, "");
  return `${trimmedBase}/fetch_milestone_schedule?mstone=${encodeURIComponent(String(milestone))}`;
}

export function parseDashDateUtc(raw, label = "stable_date") {
  if (typeof raw !== "string" || !raw.trim()) {
    throw new Error(`Chromium Dash missing ${label}`);
  }
  const trimmed = raw.trim();
  const normalized = TZ_SUFFIX_RE.test(trimmed) ? trimmed : `${trimmed}Z`;
  const ms = Date.parse(normalized);
  if (!Number.isFinite(ms)) {
    throw new Error(`Chromium Dash returned invalid ${label} ${JSON.stringify(trimmed)}`);
  }
  return { raw: trimmed, ms };
}

export function parseMilestoneScheduleResponse(payload, milestone) {
  const list = payload?.mstones;
  if (!Array.isArray(list) || list.length === 0) {
    throw new Error(`Chromium Dash returned no milestone schedule for M${milestone}`);
  }
  const entry = list.find((m) => Number(m?.mstone) === milestone) ?? list[0];
  if (!entry || typeof entry !== "object") {
    throw new Error(`Chromium Dash returned malformed milestone schedule for M${milestone}`);
  }
  if (entry.mstone !== undefined && entry.mstone !== null && Number(entry.mstone) !== milestone) {
    throw new Error(
      `Chromium Dash milestone schedule returned mstone ${entry.mstone}, expected M${milestone}`,
    );
  }
  const { raw: stableDateRaw, ms: stableDateMs } = parseDashDateUtc(
    entry.stable_date,
    `M${milestone} stable_date`,
  );
  return { milestone, stableDateRaw, stableDateMs };
}

export function parseDashStableResponse(payload, platform) {
  if (!Array.isArray(payload) || payload.length === 0) {
    throw new Error(`Chromium Dash returned no Stable releases for ${platform}`);
  }
  const entry = payload[0];
  if (!entry || typeof entry !== "object" || typeof entry.version !== "string") {
    throw new Error(`Chromium Dash returned malformed release entry for ${platform}`);
  }
  const parsed = parseChromiumVersion(entry.version, `Chromium Dash ${platform} Stable version`);
  if (entry.milestone !== undefined && entry.milestone !== null && Number(entry.milestone) !== parsed.milestone) {
    throw new Error(
      `Chromium Dash ${platform} Stable payload milestone (${entry.milestone}) disagrees with version (${parsed.raw})`,
    );
  }
  return parsed;
}

const defaultSleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));

async function fetchJsonWithRetry(
  url,
  label,
  {
    fetchImpl = fetch,
    timeoutMs = DEFAULT_TIMEOUT_MS,
    retryDelaysMs = DEFAULT_RETRY_DELAYS_MS,
    sleep = defaultSleep,
  } = {},
) {
  const maxAttempts = retryDelaysMs.length + 1;
  let lastError;
  for (let attempt = 1; attempt <= maxAttempts; attempt += 1) {
    try {
      const signal = typeof AbortSignal?.timeout === "function" ? AbortSignal.timeout(timeoutMs) : undefined;
      const res = await fetchImpl(url, {
        headers: { accept: "application/json" },
        ...(signal ? { signal } : {}),
      });
      if (!res.ok) {
        throw new Error(`HTTP ${res.status} from ${url}`);
      }
      return await res.json();
    } catch (error) {
      lastError = error;
      if (attempt < maxAttempts) {
        await sleep(retryDelaysMs[attempt - 1]);
      }
    }
  }
  throw new Error(`Failed to fetch ${label} after ${maxAttempts} attempts: ${lastError?.message || lastError}`);
}

export async function fetchMilestoneSchedule(
  milestone,
  {
    baseUrl = DEFAULT_DASH_BASE_URL,
    fetchImpl = fetch,
    timeoutMs = DEFAULT_TIMEOUT_MS,
    retryDelaysMs = DEFAULT_RETRY_DELAYS_MS,
    sleep = defaultSleep,
  } = {},
) {
  const url = buildMilestoneScheduleUrl(milestone, baseUrl);
  const data = await fetchJsonWithRetry(url, `Chromium Dash milestone schedule for M${milestone}`, {
    fetchImpl,
    timeoutMs,
    retryDelaysMs,
    sleep,
  });
  return parseMilestoneScheduleResponse(data, milestone);
}

export async function fetchStableRelease(
  platform,
  {
    baseUrl = DEFAULT_DASH_BASE_URL,
    fetchImpl = fetch,
    timeoutMs = DEFAULT_TIMEOUT_MS,
    retryDelaysMs = DEFAULT_RETRY_DELAYS_MS,
    sleep = defaultSleep,
  } = {},
) {
  const url = buildDashUrl(platform, baseUrl);
  const data = await fetchJsonWithRetry(url, `Chromium Dash Stable release for ${platform}`, {
    fetchImpl,
    timeoutMs,
    retryDelaysMs,
    sleep,
  });
  return parseDashStableResponse(data, platform);
}

/**
 * Pure decision function:
 * 1. Authoritative Stable promotion check via `milestoneSchedule.stableDateMs` vs `nowMs`.
 *    (Catches early-stable milestones like M160 appearing in `fetch_releases` before `stable_date`.)
 * 2. Non-blocking lag warning via `macStable` / `winStable` (when available).
 */
export function evaluateChannel({
  pinned,
  milestoneSchedule,
  macStable = null,
  winStable = null,
  allowChannelMismatch = "",
  nowMs = Date.now(),
}) {
  const allow = normalizeAllowReason(allowChannelMismatch);

  if (nowMs < milestoneSchedule.stableDateMs) {
    const nowIso = new Date(nowMs).toISOString();
    if (allow.valid) {
      return {
        status: "allowed_mismatch",
        exitCode: 0,
        allowReason: allow.reason,
        warning:
          `Pinned Chromium ${pinned.raw} (M${pinned.milestone}) has not reached official Stable date ` +
          `(${milestoneSchedule.stableDateRaw} UTC; now=${nowIso}), ` +
          `but allowed via allow_channel_mismatch: ${allow.reason}`,
      };
    }
    const reasonHint = allow.multiline
      ? "allow_channel_mismatch must be a single non-empty line."
      : 'Pass --allow-channel-mismatch "<reason>" (or workflow input allow_channel_mismatch) to override intentionally.';
    return {
      status: "mismatch_blocked",
      exitCode: 1,
      allowReason: "",
      error:
        `Pinned Chromium ${pinned.raw} (M${pinned.milestone}) has not reached its official Stable promotion date ` +
        `(${milestoneSchedule.stableDateRaw} UTC; now=${nowIso}). ` +
        `Refusing to ship a Beta/Canary/Dev or early-stable milestone as Stable. ${reasonHint}`,
    };
  }

  const releases = [macStable, winStable].filter(Boolean);
  const behind = releases.some(
    (rel) =>
      pinned.milestone < rel.milestone ||
      (pinned.milestone === rel.milestone && compareChromiumVersions(pinned.parts, rel.parts) < 0),
  );

  if (behind) {
    const macDesc = macStable ? macStable.raw : "unavailable";
    const winDesc = winStable ? winStable.raw : "unavailable";
    return {
      status: "behind_warn",
      exitCode: 0,
      allowReason: "",
      warning:
        `Pinned Chromium ${pinned.raw} (M${pinned.milestone}) is behind current Chromium Dash Stable ` +
        `(Mac ${macDesc}, Windows ${winDesc}).`,
    };
  }

  return {
    status: "ok",
    exitCode: 0,
    allowReason: "",
  };
}

export async function runCheck({
  versionFile = "engine/VERSION",
  manifestFile = "engine-manifest.json",
  allowChannelMismatch = "",
  strictNetwork = false,
  dashBaseUrl = DEFAULT_DASH_BASE_URL,
  nowMs = Date.now(),
  fetchImpl = fetch,
  timeoutMs = DEFAULT_TIMEOUT_MS,
  retryDelaysMs = DEFAULT_RETRY_DELAYS_MS,
  sleep = defaultSleep,
  log = console.log,
  err = console.error,
} = {}) {
  let pinned;
  try {
    const versionText = fs.readFileSync(versionFile, "utf8");
    const manifest = JSON.parse(fs.readFileSync(manifestFile, "utf8"));
    pinned = verifyPinnedVersion({ versionText, manifest });
  } catch (error) {
    err(`ERROR: ${escapeActionsCommand(error.message)}`);
    return 1;
  }

  const netOpts = { baseUrl: dashBaseUrl, fetchImpl, timeoutMs, retryDelaysMs, sleep };
  const [scheduleRes, macRes, winRes] = await Promise.allSettled([
    fetchMilestoneSchedule(pinned.milestone, netOpts),
    fetchStableRelease("Mac", netOpts),
    fetchStableRelease("Windows", netOpts),
  ]);

  const allow = normalizeAllowReason(allowChannelMismatch);

  if (scheduleRes.status === "rejected") {
    const msg = scheduleRes.reason?.message || String(scheduleRes.reason);
    if (strictNetwork) {
      if (allow.valid) {
        log(
          `::warning title=Chromium Dash unreachable (override)::${escapeActionsCommand(
            `${msg} (--strict-network bypassed via allow_channel_mismatch: ${allow.reason})`,
          )}`,
        );
        return 0;
      }
      err(`ERROR: ${escapeActionsCommand(`${msg} (--strict-network enabled; refusing to skip Stable channel check).`)}`);
      return 1;
    }
    log(`::warning title=Chromium Dash unreachable::${escapeActionsCommand(`${msg} (non-strict mode; continuing).`)}`);
    return 0;
  }

  const milestoneSchedule = scheduleRes.value;
  const macStable = macRes.status === "fulfilled" ? macRes.value : null;
  const winStable = winRes.status === "fulfilled" ? winRes.value : null;
  for (const [platform, res] of [
    ["Mac", macRes],
    ["Windows", winRes],
  ]) {
    if (res.status === "rejected") {
      const msg = res.reason?.message || String(res.reason);
      log(
        `::warning title=Chromium Dash releases unreachable::${escapeActionsCommand(
          `Could not fetch ${platform} Stable release for lag check: ${msg}`,
        )}`,
      );
    }
  }

  const verdict = evaluateChannel({
    pinned,
    milestoneSchedule,
    macStable,
    winStable,
    allowChannelMismatch,
    nowMs,
  });
  log(
    `Chromium channel gate: pinned=${pinned.raw} (M${pinned.milestone}, stable_date=${milestoneSchedule.stableDateRaw}Z), ` +
      `Stable Mac=${macStable ? `${macStable.raw} (M${macStable.milestone})` : "unavailable"}, ` +
      `Stable Windows=${winStable ? `${winStable.raw} (M${winStable.milestone})` : "unavailable"} -> ${verdict.status}`,
  );
  if (verdict.warning) {
    log(`::warning title=Chromium Stable channel::${escapeActionsCommand(verdict.warning)}`);
  }
  if (verdict.error) {
    err(`ERROR: ${escapeActionsCommand(verdict.error)}`);
  }
  return verdict.exitCode;
}

export function parseCliArgs(argv, env = process.env) {
  let versionFile = "engine/VERSION";
  let manifestFile = "engine-manifest.json";
  let allowChannelMismatch = env.INPUT_ALLOW_CHANNEL_MISMATCH || "";
  let strictNetwork = false;
  let dashBaseUrl = env.CHROMIUM_DASH_BASE_URL || DEFAULT_DASH_BASE_URL;

  for (let i = 0; i < argv.length; i += 1) {
    const arg = argv[i];
    if (arg === "--strict-network") {
      strictNetwork = true;
    } else if (arg === "--version-file") {
      if (i + 1 >= argv.length) throw new Error("--version-file requires a value");
      versionFile = argv[++i];
    } else if (arg === "--manifest") {
      if (i + 1 >= argv.length) throw new Error("--manifest requires a value");
      manifestFile = argv[++i];
    } else if (arg === "--allow-channel-mismatch") {
      if (i + 1 >= argv.length) throw new Error("--allow-channel-mismatch requires a value");
      allowChannelMismatch = argv[++i];
    } else if (arg === "--dash-base-url") {
      if (i + 1 >= argv.length) throw new Error("--dash-base-url requires a value");
      dashBaseUrl = argv[++i];
    } else {
      throw new Error(`Unknown argument: ${arg}`);
    }
  }

  return { versionFile, manifestFile, allowChannelMismatch, strictNetwork, dashBaseUrl };
}

async function main() {
  let opts;
  try {
    opts = parseCliArgs(process.argv.slice(2), process.env);
  } catch (error) {
    console.error(
      `ERROR: ${error.message}\n` +
        "Usage: node scripts/release/check-chromium-channel.mjs [--version-file <path>] [--manifest <path>] " +
        '[--allow-channel-mismatch "<reason>"] [--strict-network] [--dash-base-url <url>]',
    );
    process.exit(2);
  }
  process.exit(await runCheck(opts));
}

if (process.argv[1] && fs.realpathSync(path.resolve(process.argv[1])) === fs.realpathSync(fileURLToPath(import.meta.url))) {
  await main();
}
