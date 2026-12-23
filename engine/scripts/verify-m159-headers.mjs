#!/usr/bin/env node
// Verifies that every upstream Chromium #include/#import in engine/overlay/ and
// engine/patches/*.patch (added lines) exists at the pinned chromiumCommit.
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

const SOURCE_EXTS = new Set([".h", ".hh", ".hpp", ".cc", ".cpp", ".mm", ".c"]);
const INCLUDE_RE = /^\s*#\s*(?:include|import)\s*(?:"([^"]+)"|<([^>]+)>)/;

export const CHROMIUM_TOP_DIRS = new Set([
  "base", "build", "cc", "chrome", "components", "content", "crypto", "device",
  "extensions", "gin", "google_apis", "gpu", "headless", "infra", "ipc", "media",
  "mojo", "net", "pdf", "printing", "remoting", "sandbox", "services", "skia",
  "sql", "storage", "testing", "third_party", "tools", "ui", "url", "v8",
]);

// Explicit, auditable rules for build-generated Chromium headers (never ordinary source headers).
const GENERATED_PATTERNS = [
  /\.mojom(?:-[a-z0-9-]+)?\.h$/,
  /\.pb\.h$/,
  /(?:^|\/)(?:[a-z0-9_]+_)?buildflags\.h$/,
  /^(?:chrome\/app|components)\/vector_icons\/vector_icons\.h$/,
  /^(?:chrome\/grit|components\/strings|ui\/strings|ui\/resources)\//,
  /^chrome\/common\/chrome_version\.h$/,
];

// External git subrepositories fetched by gclient DEPS (absent from chromium/src gitiles tree).
const DEPS_SUBREPO_PREFIXES = [
  "third_party/skia/",
  "third_party/boringssl/src/",
  "third_party/leveldatabase/src/",
];

const DEFAULT_GITILES = "https://chromium.googlesource.com/chromium/src/+";
const DEFAULT_GITHUB_RAW = "https://raw.githubusercontent.com/chromium/chromium";

function walkFiles(dir, out = []) {
  if (!fs.existsSync(dir)) return out;
  for (const entry of fs.readdirSync(dir, { withFileTypes: true })) {
    const full = path.join(dir, entry.name);
    if (entry.isDirectory()) walkFiles(full, out);
    else if (entry.isFile()) out.push(full);
  }
  return out;
}

export function parseIncludes(text, { isPatch = false } = {}) {
  const results = [];
  const lines = text.split(/\r?\n/);
  for (let i = 0; i < lines.length; i++) {
    let line = lines[i];
    if (isPatch) {
      if (!line.startsWith("+") || line.startsWith("+++")) continue;
      line = line.slice(1);
    }
    const m = line.match(INCLUDE_RE);
    if (!m) continue;
    const isAngled = m[2] !== undefined;
    const header = (isAngled ? m[2] : m[1]).trim();
    if (header) results.push({ header, isAngled, line: i + 1 });
  }
  return results;
}

function isFileInside(rootAbs, candidate) {
  const rel = path.relative(rootAbs, candidate);
  if (!rel || rel.startsWith("..") || path.isAbsolute(rel)) return false;
  try { return fs.statSync(candidate).isFile(); } catch { return false; }
}

export function classifyInclude(header, { isAngled, fileAbs, overlayRootAbs, isPatch = false }) {
  if (!isPatch && fileAbs && isFileInside(overlayRootAbs, path.resolve(path.dirname(fileAbs), header))) return "local";
  if (isFileInside(overlayRootAbs, path.resolve(overlayRootAbs, header))) return "local";
  const slashIdx = header.indexOf("/");
  const topDir = slashIdx >= 0 ? header.slice(0, slashIdx) : "";
  if (isAngled && (slashIdx < 0 || !CHROMIUM_TOP_DIRS.has(topDir))) return "system";
  if (GENERATED_PATTERNS.some((re) => re.test(header))) return "generated";
  if (DEPS_SUBREPO_PREFIXES.some((prefix) => header.startsWith(prefix))) return "deps";
  return "upstream";
}

export function collectHeaderReferences(repoDir) {
  const overlayRootAbs = path.resolve(repoDir, "engine/overlay");
  const patchesRootAbs = path.resolve(repoDir, "engine/patches");
  const buckets = { local: new Set(), system: new Set(), generated: new Set(), deps: new Map(), upstream: new Map() };
  const record = (fileAbs, isPatch) => {
    const fileRel = path.relative(repoDir, fileAbs).split(path.sep).join("/");
    for (const inc of parseIncludes(fs.readFileSync(fileAbs, "utf8"), { isPatch })) {
      const kind = classifyInclude(inc.header, { isAngled: inc.isAngled, fileAbs, overlayRootAbs, isPatch });
      if (kind === "upstream" || kind === "deps") {
        let refs = buckets[kind].get(inc.header);
        if (!refs) buckets[kind].set(inc.header, (refs = []));
        refs.push(`${fileRel}:${inc.line}`);
      } else {
        buckets[kind].add(inc.header);
      }
    }
  };
  for (const full of walkFiles(overlayRootAbs).sort()) if (SOURCE_EXTS.has(path.extname(full))) record(full, false);
  for (const full of walkFiles(patchesRootAbs).sort()) if (full.endsWith(".patch")) record(full, true);
  return buckets;
}

function resolveCommit(repoDir, explicitCommit) {
  const commit = explicitCommit || JSON.parse(fs.readFileSync(path.join(repoDir, "engine-manifest.json"), "utf8")).chromiumCommit;
  if (typeof commit !== "string" || !/^[0-9a-f]{40}$/.test(commit)) {
    throw new Error(`Invalid chromiumCommit: ${JSON.stringify(commit)}`);
  }
  return commit;
}

function defaultCacheFile(commit, cacheDir) {
  const base = cacheDir || (process.env.ZAN_UPSTREAM_CACHE
    ? path.join(process.env.ZAN_UPSTREAM_CACHE, "headers")
    : path.join(os.tmpdir(), "zan-upstream-headers"));
  return path.join(base, `${commit}.json`);
}

function loadCache(cacheFile, commit) {
  if (!cacheFile || !fs.existsSync(cacheFile)) return new Set();
  try {
    const data = JSON.parse(fs.readFileSync(cacheFile, "utf8"));
    if (data?.commit === commit && Array.isArray(data.verified)) {
      return new Set(data.verified.filter((x) => typeof x === "string"));
    }
  } catch {}
  return new Set();
}

function saveCache(cacheFile, commit, verifiedSet) {
  if (!cacheFile) return;
  fs.mkdirSync(path.dirname(cacheFile), { recursive: true });
  const tmp = `${cacheFile}.tmp-${process.pid}-${crypto.randomBytes(6).toString("hex")}`;
  fs.writeFileSync(tmp, JSON.stringify({ commit, verified: [...verifiedSet].sort() }, null, 2) + "\n");
  fs.renameSync(tmp, cacheFile);
}

function formatFetchError(err) {
  const msg = err?.message || String(err);
  const cause = err?.cause?.code || err?.cause?.message;
  if (cause && !msg.includes(cause)) return `${msg} (${cause})`;
  return msg;
}

function checkMirrorHasCommit(commit, state, { fetchImpl, githubRawBase, timeoutMs }) {
  if (!state.mirrorCommitCheckPromise) {
    state.mirrorCommitCheckPromise = (async () => {
      let lastDetail = "";
      for (let attempt = 0; attempt < 2; attempt++) {
        if (attempt > 0 && state.aborted) break;
        try {
          const res = await fetchImpl(`${githubRawBase}/${commit}/DEPS`, {
            method: "HEAD",
            signal: AbortSignal.timeout(timeoutMs),
          });
          if (res.status === 200) return { ok: true, detail: "" };
          if (res.status === 404) {
            return {
              ok: false,
              detail: `mirror missing commit ${commit.slice(0, 12)} (DEPS HTTP 404)`,
            };
          }
          lastDetail = `mirror missing commit ${commit.slice(0, 12)} (DEPS HTTP ${res.status})`;
        } catch (err) {
          lastDetail = `mirror DEPS ${formatFetchError(err)}`;
        }
      }
      return {
        ok: false,
        detail: lastDetail || `mirror missing commit ${commit.slice(0, 12)} (DEPS failed)`,
      };
    })();
  }
  return state.mirrorCommitCheckPromise;
}

async function probeRemoteHeader(header, commit, state, { fetchImpl, gitilesBase, githubRawBase, timeoutMs }) {
  let lastDetail = "";
  if (!state.gitilesRateLimited) {
    try {
      const res = await fetchImpl(`${gitilesBase}/${commit}/${header}?format=TEXT`, {
        method: "HEAD",
        signal: AbortSignal.timeout(timeoutMs),
      });
      if (res.status === 200) return { status: "ok" };
      if (res.status === 404) return { status: "missing" };
      if (res.status === 429) state.gitilesRateLimited = true;
      lastDetail = `gitiles HTTP ${res.status}`;
    } catch (err) {
      lastDetail = `gitiles ${formatFetchError(err)}`;
    }
  }
  if (!githubRawBase) return { status: "error", detail: lastDetail || "gitiles failed" };
  const mirrorCommit = await checkMirrorHasCommit(commit, state, { fetchImpl, githubRawBase, timeoutMs });
  if (!mirrorCommit.ok) {
    return { status: "error", detail: `${lastDetail ? `${lastDetail}; ` : ""}${mirrorCommit.detail}` };
  }
  for (let attempt = 0; attempt < 2; attempt++) {
    if (attempt > 0 && state.aborted) break;
    try {
      const res = await fetchImpl(`${githubRawBase}/${commit}/${header}`, {
        method: "HEAD",
        signal: AbortSignal.timeout(timeoutMs),
      });
      if (res.status === 200) return { status: "ok" };
      if (res.status === 404) return { status: "missing" };
      lastDetail = `${lastDetail ? `${lastDetail}; ` : ""}mirror HTTP ${res.status}`;
    } catch (err) {
      lastDetail = `${lastDetail ? `${lastDetail}; ` : ""}mirror ${formatFetchError(err)}`;
    }
  }
  return { status: "error", detail: lastDetail };
}

export async function verifyUpstreamHeaders({
  repoDir,
  commit: explicitCommit,
  chromiumSrc = "",
  concurrency = 12,
  cacheDir = "",
  useCache = true,
  fetchImpl = globalThis.fetch,
  gitilesBase = (process.env.ZAN_GITILES_BASE || DEFAULT_GITILES).replace(/\/+$/, ""),
  githubRawBase = (process.env.ZAN_GITHUB_RAW_BASE ?? DEFAULT_GITHUB_RAW).replace(/\/+$/, ""),
  timeoutMs = 15000,
  maxConsecutiveErrors = 8,
} = {}) {
  const t0 = Date.now();
  const commit = resolveCommit(repoDir, explicitCommit);
  const buckets = collectHeaderReferences(repoDir);
  const missing = [];
  const errors = [];
  let cachedCount = 0;
  let fetchedCount = 0;

  if (chromiumSrc) {
    const srcAbs = path.resolve(chromiumSrc);
    const toCheck = new Map([...buckets.upstream, ...buckets.deps]);
    for (const [header, refs] of [...toCheck.entries()].sort((a, b) => a[0].localeCompare(b[0]))) {
      if (!fs.existsSync(path.join(srcAbs, header))) {
        for (const ref of refs) missing.push(`${ref} -> missing upstream header ${header} at ${commit}`);
      }
    }
    return {
      ok: missing.length === 0, commit, checkedCount: toCheck.size, cachedCount: 0, fetchedCount: toCheck.size,
      skippedGenerated: [...buckets.generated].sort(), skippedDeps: [],
      localCount: buckets.local.size, systemCount: buckets.system.size, missing, errors, elapsedMs: Date.now() - t0,
    };
  }

  const cacheFile = useCache ? defaultCacheFile(commit, cacheDir) : "";
  const verified = loadCache(cacheFile, commit);
  const initialSize = verified.size;
  const headers = [...buckets.upstream.keys()].sort();
  const pending = headers.filter((h) => (verified.has(h) ? (cachedCount++, false) : true));
  const state = {
    gitilesRateLimited: false,
    mirrorCommitCheckPromise: null,
    consecutiveErrors: 0,
    aborted: false,
  };
  let cursor = 0;
  await Promise.all(Array.from({ length: Math.max(1, Math.min(concurrency, pending.length || 1)) }, async () => {
    while (!state.aborted && cursor < pending.length) {
      const header = pending[cursor++];
      fetchedCount++;
      const res = await probeRemoteHeader(header, commit, state, { fetchImpl, gitilesBase, githubRawBase, timeoutMs });
      if (res.status === "ok") {
        state.consecutiveErrors = 0;
        verified.add(header);
      } else if (res.status === "missing") {
        state.consecutiveErrors = 0;
        for (const ref of buckets.upstream.get(header)) missing.push(`${ref} -> missing upstream header ${header} at ${commit}`);
      } else {
        for (const ref of buckets.upstream.get(header)) errors.push(`${ref} -> failed to verify upstream header ${header} at ${commit} (${res.detail})`);
        if (maxConsecutiveErrors > 0) {
          state.consecutiveErrors++;
          if (state.consecutiveErrors >= maxConsecutiveErrors) state.aborted = true;
        }
      }
    }
  }));

  if (state.aborted && cursor < pending.length) {
    errors.push(`aborted remaining ${pending.length - cursor} headers after consecutive transport errors`);
  }

  if (useCache && verified.size > initialSize) saveCache(cacheFile, commit, verified);
  missing.sort();
  errors.sort();
  return {
    ok: missing.length === 0 && errors.length === 0, commit, checkedCount: headers.length, cachedCount, fetchedCount,
    skippedGenerated: [...buckets.generated].sort(), skippedDeps: [...buckets.deps.keys()].sort(),
    localCount: buckets.local.size, systemCount: buckets.system.size, missing, errors, elapsedMs: Date.now() - t0,
  };
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const args = process.argv.slice(2);
  const flag = (name, fallback = "") => {
    const i = args.indexOf(name);
    if (i >= 0 && i + 1 < args.length) return args[i + 1];
    const eq = args.find((a) => a.startsWith(`${name}=`));
    return eq ? eq.slice(name.length + 1) : fallback;
  };
  const repoDir = path.resolve(flag("--repo", path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", "..")));
  const result = await verifyUpstreamHeaders({
    repoDir,
    commit: flag("--commit", ""),
    chromiumSrc: flag("--chromium-src", ""),
    concurrency: Number(flag("--concurrency", "12")) || 12,
    useCache: !args.includes("--no-cache"),
  });
  if (!result.ok) {
    for (const line of [...result.missing, ...result.errors]) console.error(`ERROR: ${line}`);
    process.exit(1);
  }
  console.log(
    `OK: verified ${result.checkedCount} upstream Chromium headers at ${result.commit.slice(0, 12)} ` +
      `(${result.cachedCount} cached, ${result.fetchedCount} checked; skipped ${result.skippedGenerated.length} generated, ` +
      `${result.skippedDeps.length} DEPS, ${result.localCount} local, ${result.systemCount} system) in ${(result.elapsedMs / 1000).toFixed(2)}s.`,
  );
  if (args.includes("--list-skipped")) {
    console.log(`Skipped generated (${result.skippedGenerated.length}):\n  ${result.skippedGenerated.join("\n  ")}`);
    if (result.skippedDeps.length) console.log(`Skipped DEPS (${result.skippedDeps.length}):\n  ${result.skippedDeps.join("\n  ")}`);
  }
}
