/**
 * Documented GET-only Cloudflare R2 object state & parity helpers for Zan release publishing.
 *
 * Security invariants:
 * - Uses ONLY Cloudflare's documented R2 Account API GET endpoint (never HEAD).
 * - Distinguishes explicit object-not-found ({ found: false }) from every other HTTP/network/parse
 *   failure (403, 405, 500, 503, route-level 404 with non-10007 code, malformed JSON, non-object JSON).
 * - Rejects HTTP 200 non-object JSON (null, false, 0, arrays, strings) instead of falling into first-publish.
 */
import crypto from "node:crypto";

export const CF_R2_OBJECT_NOT_FOUND_CODE = 10007;

export function buildR2ObjectRequest(relKey, { dryRun = false, accountId = "", apiToken = "", bucket = "zan-releases", publicBaseUrl = "https://zan.bz/r", apiBaseUrl = "https://api.cloudflare.com/client/v4" } = {}) {
  const encodedKey = relKey.split("/").map(encodeURIComponent).join("/");
  if (!dryRun) {
    if (!accountId || !apiToken) {
      throw new Error("CLOUDFLARE_ACCOUNT_ID and CLOUDFLARE_API_TOKEN are required to query R2 bucket state");
    }
    const base = apiBaseUrl.replace(/\/$/, "");
    return {
      url: `${base}/accounts/${encodeURIComponent(accountId)}/r2/buckets/${encodeURIComponent(bucket)}/objects/${encodedKey}`,
      init: {
        method: "GET",
        headers: {
          Authorization: `Bearer ${apiToken}`,
          "Cache-Control": "no-cache",
        },
      },
      isCfApi: true,
    };
  }
  return {
    url: `${publicBaseUrl.replace(/\/$/, "")}/${relKey}`,
    init: { method: "GET", headers: { "Cache-Control": "no-cache" } },
    isCfApi: false,
  };
}

/**
 * Classifies an HTTP 404 response body.
 * - Against the Cloudflare R2 Account API: ONLY an explicit Cloudflare error envelope containing
 *   code 10007 ("The specified key does not exist") is treated as object-absent; route-level 404s
 *   (e.g. code 7003 "Could not route to ...") or unexpected HTML/plain bodies fail closed.
 * - Against the public Pages proxy (--dry-run): HTTP 404 is treated as object-absent.
 */
export function isExplicitObjectNotFound(status, bodyText, isCfApi) {
  if (status !== 404) return false;
  if (!isCfApi) return true;
  if (!bodyText || !bodyText.trim()) return false;
  let parsed;
  try {
    parsed = JSON.parse(bodyText);
  } catch {
    return false;
  }
  if (!parsed || typeof parsed !== "object" || parsed.success !== false || !Array.isArray(parsed.errors) || parsed.errors.length === 0) {
    return false;
  }
  return parsed.errors.every((e) => e && typeof e === "object" && typeof e.code === "number" && e.code === CF_R2_OBJECT_NOT_FOUND_CODE);
}

/**
 * Issues one GET and retries ONLY when the request throws before any HTTP response exists
 * (e.g. `fetch failed` / EPIPE on a pooled connection the server closed while the publisher
 * spent minutes building deltas). Every HTTP response, whatever its status, is returned to the
 * caller unchanged, so the fail-closed status handling below is not weakened. GET is idempotent.
 */
export async function fetchWithNetworkRetry(fetchImpl, url, init, { delaysMs = [0, 1000, 3000, 9000], sleep = (ms) => new Promise((r) => setTimeout(r, ms)) } = {}) {
  let lastErr;
  for (const delayMs of delaysMs) {
    if (delayMs > 0) await sleep(delayMs);
    try {
      return await fetchImpl(url, init);
    } catch (err) {
      lastErr = err;
      console.warn(`R2 GET network error (${err?.cause?.code || err?.message || err}); retrying...`);
    }
  }
  throw lastErr;
}

/**
 * Fetches a JSON object from R2 using GET only.
 * Returns { found: false } ONLY on explicit object-not-found;
 * returns { found: true, value, rawText } ONLY on HTTP 200 with a valid JSON object (non-null, non-array).
 * Throws on every other status, network error, JSON syntax error, or non-object JSON value (null/false/0).
 */
export async function fetchR2JsonObject(relKey, opts = {}, fetchImpl = fetch) {
  const { url, init, isCfApi } = buildR2ObjectRequest(relKey, opts);
  const res = await fetchWithNetworkRetry(fetchImpl, url, init, opts.networkRetry);
  if (res.status === 404) {
    const errText = await res.text();
    if (isExplicitObjectNotFound(res.status, errText, isCfApi)) {
      return { found: false };
    }
    throw new Error(`R2 GET ${relKey} returned ambiguous HTTP 404 (not object-not-found 10007): ${errText.slice(0, 200)}`);
  }
  if (res.status !== 200) {
    throw new Error(`R2 GET ${relKey} failed with HTTP ${res.status} (expected 200; refusing to treat response as valid object)`);
  }
  const rawText = await res.text();
  let value;
  try {
    value = JSON.parse(rawText);
  } catch (err) {
    throw new Error(`R2 GET ${relKey} returned invalid JSON: ${err.message}`);
  }
  if (value === null || typeof value !== "object" || Array.isArray(value)) {
    throw new Error(`R2 GET ${relKey} returned non-object JSON (${value === null ? "null" : typeof value})`);
  }
  return { found: true, value, rawText };
}

/**
 * Probes an immutable object using a single documented GET request.
 * - If explicitly absent (10007 on CF API, 404 on dry-run): returns { found: false }.
 * - If present (HTTP 200): streams the response body to compute exact { sha256, size } (and rawText if wantText)
 *   without issuing a second request.
 * - Throws on any 403/405/500/503/ambiguous-404/network failure.
 */
export async function probeR2Object(relKey, opts = {}, fetchImpl = fetch) {
  const { url, init, isCfApi } = buildR2ObjectRequest(relKey, opts);
  const res = await fetchWithNetworkRetry(fetchImpl, url, init, opts.networkRetry);
  if (res.status === 404) {
    const errText = await res.text();
    if (isExplicitObjectNotFound(res.status, errText, isCfApi)) {
      return { found: false };
    }
    throw new Error(`R2 GET ${relKey} returned ambiguous HTTP 404 (not object-not-found 10007): ${errText.slice(0, 200)}`);
  }
  if (res.status !== 200) {
    throw new Error(`R2 GET ${relKey} failed with HTTP ${res.status} (expected 200; refusing to assume object state)`);
  }
  const h = crypto.createHash("sha256");
  const chunks = opts.wantText ? [] : null;
  let size = 0;
  if (res.body && typeof res.body[Symbol.asyncIterator] === "function") {
    for await (const chunk of res.body) {
      const b = Buffer.from(chunk);
      h.update(b);
      size += b.length;
      if (chunks) chunks.push(b);
    }
  } else {
    const ab = await res.arrayBuffer();
    const b = Buffer.from(ab);
    h.update(b);
    size = b.length;
    if (chunks) chunks.push(b);
  }
  const out = { found: true, sha256: h.digest("hex"), size };
  if (chunks) out.rawText = Buffer.concat(chunks).toString("utf8");
  return out;
}

export const WIN_INSTALL_LAYOUT = "machine-application-v1";
export const DEFAULT_MAX_CROSS_ENGINE_BASES = 3;

export function parseMaxCrossEngineBases(rawValue) {
  if (rawValue === undefined || rawValue === null) return DEFAULT_MAX_CROSS_ENGINE_BASES;
  const text = String(rawValue).trim();
  const parsed = /^\d+$/.test(text) ? Number(text) : NaN;
  if (!Number.isSafeInteger(parsed)) {
    throw new Error(`Invalid maxCrossEngineBases "${rawValue}": expected a non-negative integer`);
  }
  return parsed;
}

// The share of installs a release is offered to: updaters put each install in a bucket 0-99 and take the update when
// bucket < rolloutPercent. 0 would offer it to nobody (that is what `paused` is for), so a release starts at 1 or more.
export function parseRolloutPercent(rawValue) {
  if (rawValue === undefined || rawValue === null) return 100;
  const text = String(rawValue).trim();
  const parsed = /^\d+$/.test(text) ? Number(text) : NaN;
  if (!Number.isSafeInteger(parsed) || parsed < 1 || parsed > 100) {
    throw new Error(`Invalid rolloutPercent "${rawValue}": expected an integer from 1 to 100`);
  }
  return parsed;
}

export function selectDeltaBaseVersions(baseVersions, targetEngineVersion, maxCrossEngineBases = DEFAULT_MAX_CROSS_ENGINE_BASES) {
  const limit = parseMaxCrossEngineBases(maxCrossEngineBases);
  const selected = [];
  const skipped = [];
  let crossEngineBases = 0;
  for (const baseM of baseVersions) {
    if (baseM.engineVersion !== targetEngineVersion && ++crossEngineBases > limit) skipped.push(baseM);
    else selected.push(baseM);
  }
  return { selected, skipped };
}

/**
 * ADR-011: Block cross-layout win32-x64 .zdelta generation from pre-ADR-011 bases
 * (such as v0.5.14 with app-<ver>\) so legacy updaters fall back to the full Setup
 * installer and migrate to Application\. darwin-arm64 deltas are unaffected, and
 * win32-x64 deltas resume automatically once baseM.winInstallLayout matches.
 */
export function shouldGenerateDeltaForBase(baseM, platKey) {
  if (platKey !== "win32-x64") return true;
  return baseM?.winInstallLayout === WIN_INSTALL_LAYOUT;
}

/**
 * Whether an updater takes a .zdelta over a full download of fullSize: under 4/5 of it, by the same integer rule
 * as eligible_delta in updater/pion/src/update_workflow.pion. A delta is published when some updater takes it,
 * and every updater but the Windows machine one weighs it against the archive (select_release_plan there).
 */
export function updaterTakesDelta(deltaSize, fullSize) {
  const cutoff = Math.floor(fullSize / 5) * 4 + Math.floor(((fullSize % 5) * 4) / 5);
  return deltaSize > 0 && deltaSize < cutoff;
}

/**
 * The full download the install the upgrade drill runs weighs a .zdelta against: on Windows a machine install,
 * which uses Setup.exe (machine_delta_for in updater/pion/src/machine_client.pion); on macOS the archive.
 */
export function drillFullSize(platKey, { archiveSize, installerSize }) {
  return platKey === "win32-x64" && installerSize > 0 ? installerSize : archiveSize;
}

/**
 * Concurrent-safe R2 bucket creation: checks info -> creates -> on conflict re-checks info.
 */
export function ensureR2BucketIdempotent(bucket, { dryRun = false, bucketExists, createBucket }) {
  if (dryRun) return "dry-run";
  if (bucketExists(bucket)) return "existing";
  try {
    createBucket(bucket);
    return "created";
  } catch (err) {
    if (bucketExists(bucket)) return "created-concurrently";
    throw err;
  }
}
