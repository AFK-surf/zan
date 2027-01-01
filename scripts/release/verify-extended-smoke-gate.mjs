/**
 * Pre-publish gate enforcing that any host-cut release (where candidate
 * `engineVersion` differs from live `https://zan.bz/r/latest.json`) is backed
 * by a full `CI` / `CI (Native UI & Updater)` run on the exact 40-char head SHA
 * (or a `merge_group` run whose commit has the exact same 40-char Git tree SHA)
 * that completed with `conclusion === "success"`, all required desktop browser
 * jobs (including Windows `desktop-layout`) plus `Integration Required`
 * succeeded, both desktop platforms completed the `"Extended desktop smoke"`
 * step (or legacy standalone `extended_smoke` job for historical runs) with
 * `completed`/`success`, and 0 jobs ended outside `success` / `skipped`.
 */
import { execFileSync } from "node:child_process";
import path from "node:path";
import { fileURLToPath } from "node:url";

export const DEFAULT_LIVE_LATEST_URL = "https://zan.bz/r/latest.json";
export const ALLOWED_CI_WORKFLOW_NAMES = new Set(["CI", "CI (Native UI & Updater)"]);
export const ALLOWED_CI_WORKFLOW_PATH = ".github/workflows/ci.yml";
export const EXTENDED_SMOKE_STEP_NAME = "Extended desktop smoke";
export const REQUIRED_EXTENDED_SMOKE_JOBS = [
  "Browser darwin-arm64 / desktop",
  "Browser win32-x64 / desktop",
  "Browser win32-x64 / desktop-layout",
  "Integration Required",
];
export const EXTENDED_SMOKE_PLATFORM_SPECS = [
  {
    platform: "darwin-arm64",
    desktopJob: "Browser darwin-arm64 / desktop",
    legacyJob: "Browser darwin-arm64 / extended_smoke",
  },
  {
    platform: "win32-x64",
    desktopJob: "Browser win32-x64 / desktop",
    legacyJob: "Browser win32-x64 / extended_smoke",
  },
];
const ALLOWED_JOB_CONCLUSIONS = new Set(["success", "skipped"]);
const SHA40_RE = /^[0-9a-f]{40}$/i;
const STRICT_BASE64_RE = /^(?:[A-Za-z0-9+/]{4})*(?:[A-Za-z0-9+/]{2}==|[A-Za-z0-9+/]{3}=)?$/;
const ED25519_SIG_BYTES = 64;
const MAX_JOB_PAGES = 20;

function decodeStrictBase64(raw, fieldName) {
  if (typeof raw !== "string" || raw.length === 0 || raw.length % 4 !== 0 || !STRICT_BASE64_RE.test(raw)) {
    throw new Error(`Invalid live latest.json: '${fieldName}' must be valid canonical base64`);
  }
  const buf = Buffer.from(raw, "base64");
  if (buf.length === 0 || buf.toString("base64") !== raw) {
    throw new Error(`Invalid live latest.json: '${fieldName}' failed canonical base64 round-trip`);
  }
  return buf;
}

function defaultRun(cmd, args, { cwd, env } = {}) {
  return execFileSync(cmd, args, {
    cwd,
    env,
    encoding: "utf8",
    stdio: ["ignore", "pipe", "pipe"],
    maxBuffer: 32 * 1024 * 1024,
  }).trim();
}

export function decodeLatestJsonEngineVersion(payload) {
  let obj = payload;
  if (typeof payload === "string") {
    try {
      obj = JSON.parse(payload);
    } catch (err) {
      throw new Error(`Invalid live latest.json: malformed JSON (${err.message})`);
    }
  }
  if (!obj || typeof obj !== "object" || Array.isArray(obj)) {
    throw new Error("Invalid live latest.json: expected a JSON object");
  }
  if (obj.schemaVersion !== 1) {
    throw new Error(`Invalid live latest.json: envelope schemaVersion must be 1 (got ${JSON.stringify(obj.schemaVersion)})`);
  }
  if (!Array.isArray(obj.sigs) || obj.sigs.length === 0) {
    throw new Error("Invalid live latest.json: envelope must include a non-empty 'sigs' array");
  }
  for (let i = 0; i < obj.sigs.length; i++) {
    const entry = obj.sigs[i];
    if (!entry || typeof entry !== "object" || Array.isArray(entry)) {
      throw new Error(`Invalid live latest.json: sigs[${i}] must be an object`);
    }
    if (typeof entry.keyId !== "string" || !entry.keyId.trim()) {
      throw new Error(`Invalid live latest.json: sigs[${i}].keyId must be a non-empty string`);
    }
    const sigBuf = decodeStrictBase64(entry.sig, `sigs[${i}].sig`);
    if (sigBuf.length !== ED25519_SIG_BYTES) {
      throw new Error(`Invalid live latest.json: sigs[${i}].sig must decode to ${ED25519_SIG_BYTES} bytes (got ${sigBuf.length})`);
    }
  }
  const signedBuf = decodeStrictBase64(obj.signed, "signed");
  let manifest;
  try {
    manifest = JSON.parse(signedBuf.toString("utf8"));
  } catch (err) {
    throw new Error(`Invalid live latest.json: failed to parse decoded 'signed' JSON (${err.message})`);
  }
  if (!manifest || typeof manifest !== "object" || Array.isArray(manifest)) {
    throw new Error("Invalid live latest.json: decoded manifest must be a JSON object");
  }
  if (manifest.schemaVersion !== 1) {
    throw new Error(`Invalid live latest.json: decoded manifest schemaVersion must be 1 (got ${JSON.stringify(manifest.schemaVersion)})`);
  }
  const engineVersion = typeof manifest.engineVersion === "string" ? manifest.engineVersion.trim() : "";
  if (!engineVersion) {
    throw new Error("Invalid live latest.json: missing non-empty engineVersion");
  }
  return engineVersion;
}

export async function fetchLiveEngineVersion({
  latestUrl = DEFAULT_LIVE_LATEST_URL,
  fetchImpl = globalThis.fetch,
} = {}) {
  if (typeof fetchImpl !== "function") {
    throw new Error("Cannot fetch live latest.json: fetch implementation is unavailable");
  }
  const res = await fetchImpl(latestUrl, {
    method: "GET",
    headers: { "Cache-Control": "no-cache" },
  });
  if (!res || !res.ok) {
    throw new Error(`Failed to fetch live latest.json from ${latestUrl}: HTTP ${res?.status ?? "unknown"}`);
  }
  const text = await res.text();
  return decodeLatestJsonEngineVersion(text);
}

export function fetchRunJobsPaginated({ repoSlug, runId, attempt, run, repo, env }) {
  const hasAttempt = Number.isSafeInteger(attempt) && attempt >= 1;
  const basePath = hasAttempt
    ? `repos/${repoSlug}/actions/runs/${runId}/attempts/${attempt}/jobs`
    : `repos/${repoSlug}/actions/runs/${runId}/jobs`;
  const jobs = [];
  let totalCount = null;
  for (let page = 1; page <= MAX_JOB_PAGES; page++) {
    const raw = run("gh", ["api", `${basePath}?per_page=100&page=${page}`], { cwd: repo, env });
    const data = JSON.parse(raw);
    const batch = Array.isArray(data?.jobs) ? data.jobs : null;
    if (!batch) {
      throw new Error(`Invalid jobs response for CI run ${runId} (page ${page}): missing jobs array`);
    }
    if (Number.isSafeInteger(data.total_count) && data.total_count >= 0) {
      totalCount = data.total_count;
    }
    jobs.push(...batch);
    if (batch.length === 0 || batch.length < 100 || (totalCount !== null && jobs.length >= totalCount)) {
      break;
    }
  }
  if (totalCount !== null && jobs.length < totalCount) {
    throw new Error(`Refusing CI run ${runId}: job list truncated (${jobs.length}/${totalCount} jobs fetched)`);
  }
  return jobs;
}

export function defaultResolveCommitTreeSha(sha, { repoSlug = "AFK-surf/zan", run = defaultRun, repo, env } = {}) {
  const cleanSha = String(sha || "").trim();
  if (!SHA40_RE.test(cleanSha)) {
    throw new Error(`invalid commit SHA ${JSON.stringify(sha)} (expected 40-char hex)`);
  }
  const raw = run("gh", ["api", `repos/${repoSlug}/git/commits/${cleanSha}`, "--jq", ".tree.sha"], { cwd: repo, env });
  const treeSha = String(raw || "").trim();
  if (!SHA40_RE.test(treeSha)) {
    throw new Error(`invalid Git tree SHA ${JSON.stringify(raw)} for commit ${cleanSha}`);
  }
  return treeSha.toLowerCase();
}

export function evaluateExtendedSmokeRun({
  runData,
  jobs,
  expectedHeadSha,
  repoSlug = "",
  runTreeSha = "",
  expectedTreeSha = "",
  treeResolutionError = "",
}) {
  const errors = [];
  const wantSha = String(expectedHeadSha || "").trim();
  if (!SHA40_RE.test(wantSha)) {
    errors.push(`expectedHeadSha must be a 40-char hex SHA (got ${JSON.stringify(expectedHeadSha)})`);
  }
  if (!runData || typeof runData !== "object") {
    return {
      ok: false,
      errors: [...errors, "missing workflow run payload"],
      runId: null,
      attempt: null,
      workflowName: "",
      headSha: "",
      matchedBy: null,
      treeSha: null,
      status: "",
      conclusion: "",
      totalJobs: 0,
      requiredJobs: {},
      extendedSmokeChecks: {},
      nonPassingJobs: [],
    };
  }

  const runId = runData.id !== undefined && runData.id !== null ? String(runData.id) : "";
  const attempt = Number.isSafeInteger(runData.run_attempt) ? runData.run_attempt : null;
  const workflowName = String(runData.name || "").trim();
  const workflowPath = String(runData.path || "").trim();
  const headSha = String(runData.head_sha || "").trim();
  const runEvent = String(runData.event || "").trim();
  const status = String(runData.status || "").trim();
  const conclusion = String(runData.conclusion ?? "").trim();

  let matchedBy = null;
  let treeSha = null;
  if (!SHA40_RE.test(headSha)) {
    errors.push(`head_sha mismatch: CI run has ${JSON.stringify(headSha || null)}, expected ${wantSha}`);
  } else if (SHA40_RE.test(wantSha) && headSha.toLowerCase() === wantSha.toLowerCase()) {
    matchedBy = "head_sha";
  } else if (SHA40_RE.test(wantSha)) {
    if (runEvent !== "merge_group") {
      errors.push(
        `head_sha mismatch: CI run has ${JSON.stringify(headSha)}, expected ${wantSha} (event=${JSON.stringify(runEvent || null)}; tree-SHA match is only allowed for merge_group)`,
      );
    } else if (treeResolutionError) {
      errors.push(
        `head_sha mismatch: CI run has ${headSha}, expected ${wantSha} (merge_group tree SHA resolution failed: ${treeResolutionError})`,
      );
    } else {
      const cleanRunTree = String(runTreeSha || "").trim();
      const cleanExpectedTree = String(expectedTreeSha || "").trim();
      if (!SHA40_RE.test(cleanRunTree) || !SHA40_RE.test(cleanExpectedTree)) {
        errors.push(
          `head_sha mismatch: CI run has ${headSha} (tree=${JSON.stringify(cleanRunTree || null)}), expected ${wantSha} (tree=${JSON.stringify(cleanExpectedTree || null)}); both must resolve to valid 40-char hex Git tree SHAs`,
        );
      } else if (cleanRunTree.toLowerCase() !== cleanExpectedTree.toLowerCase()) {
        errors.push(
          `head_sha mismatch: CI run has ${headSha} (tree=${cleanRunTree.toLowerCase()}), expected ${wantSha} (tree=${cleanExpectedTree.toLowerCase()}); merge_group Git tree SHAs differ`,
        );
      } else {
        matchedBy = "merge_group_tree";
        treeSha = cleanRunTree.toLowerCase();
      }
    }
  }
  if (repoSlug && runData.head_repository?.full_name && runData.head_repository.full_name !== repoSlug) {
    errors.push(`head_repository mismatch: "${runData.head_repository.full_name}" != "${repoSlug}"`);
  }
  if (!ALLOWED_CI_WORKFLOW_NAMES.has(workflowName)) {
    errors.push(
      `workflow name ${JSON.stringify(workflowName || null)} is not allowed (expected one of: ${[...ALLOWED_CI_WORKFLOW_NAMES].join(", ")})`,
    );
  }
  if (workflowPath && workflowPath !== ALLOWED_CI_WORKFLOW_PATH) {
    errors.push(`workflow path ${JSON.stringify(workflowPath)} != "${ALLOWED_CI_WORKFLOW_PATH}"`);
  }
  if (status !== "completed" || conclusion !== "success") {
    errors.push(`CI run status=${JSON.stringify(status || null)}, conclusion=${JSON.stringify(conclusion || null)} (must be completed/success)`);
  }

  const jobList = Array.isArray(jobs) ? jobs : [];
  if (jobList.length === 0) {
    errors.push("CI run has 0 jobs");
  }

  const requiredJobs = {};
  for (const reqName of REQUIRED_EXTENDED_SMOKE_JOBS) {
    const matches = jobList.filter((j) => j && j.name === reqName);
    if (matches.length !== 1) {
      requiredJobs[reqName] = { status: "missing", conclusion: "missing", count: matches.length };
      errors.push(
        matches.length === 0
          ? `required job "${reqName}" is missing`
          : `required job "${reqName}" appeared ${matches.length} times (expected 1)`,
      );
      continue;
    }
    const job = matches[0];
    const jobStatus = String(job.status || "completed");
    const jobConclusion = String(job.conclusion ?? "");
    requiredJobs[reqName] = { status: jobStatus, conclusion: jobConclusion };
    if (jobStatus !== "completed" || jobConclusion !== "success") {
      errors.push(`required job "${reqName}" must be completed/success (got status=${jobStatus}, conclusion=${jobConclusion || "null"})`);
    }
  }

  const extendedSmokeChecks = {};
  for (const spec of EXTENDED_SMOKE_PLATFORM_SPECS) {
    const desktopMatches = jobList.filter((j) => j && j.name === spec.desktopJob);
    const desktopJob = desktopMatches.length === 1 ? desktopMatches[0] : null;
    const steps = Array.isArray(desktopJob?.steps) ? desktopJob.steps : [];
    const stepMatches = steps.filter((s) => s && s.name === EXTENDED_SMOKE_STEP_NAME);
    const legacyMatches = jobList.filter((j) => j && j.name === spec.legacyJob);

    if (stepMatches.length > 0 && legacyMatches.length > 0) {
      extendedSmokeChecks[spec.platform] = {
        mode: "ambiguous",
        source: `${spec.desktopJob} :: ${EXTENDED_SMOKE_STEP_NAME} + ${spec.legacyJob}`,
        status: "invalid",
        conclusion: "invalid",
      };
      errors.push(
        `ambiguous extended smoke evidence for ${spec.platform}: found both step "${EXTENDED_SMOKE_STEP_NAME}" in "${spec.desktopJob}" and legacy job "${spec.legacyJob}"`,
      );
      continue;
    }

    if (stepMatches.length > 0) {
      if (stepMatches.length !== 1) {
        extendedSmokeChecks[spec.platform] = {
          mode: "step",
          source: `${spec.desktopJob} :: ${EXTENDED_SMOKE_STEP_NAME}`,
          status: "duplicate",
          conclusion: "duplicate",
          count: stepMatches.length,
        };
        errors.push(
          `required step "${EXTENDED_SMOKE_STEP_NAME}" in "${spec.desktopJob}" appeared ${stepMatches.length} times (expected 1)`,
        );
        continue;
      }
      const step = stepMatches[0];
      const stepStatus = String(step.status ?? "").trim();
      const stepConclusion = String(step.conclusion ?? "").trim();
      extendedSmokeChecks[spec.platform] = {
        mode: "step",
        source: `${spec.desktopJob} :: ${EXTENDED_SMOKE_STEP_NAME}`,
        status: stepStatus,
        conclusion: stepConclusion,
      };
      if (stepStatus !== "completed" || stepConclusion !== "success") {
        errors.push(
          `required step "${EXTENDED_SMOKE_STEP_NAME}" in "${spec.desktopJob}" must be completed/success (got status=${stepStatus || "null"}, conclusion=${stepConclusion || "null"})`,
        );
      }
      continue;
    }

    if (legacyMatches.length > 0) {
      if (legacyMatches.length !== 1) {
        extendedSmokeChecks[spec.platform] = {
          mode: "legacy_job",
          source: spec.legacyJob,
          status: "duplicate",
          conclusion: "duplicate",
          count: legacyMatches.length,
        };
        errors.push(
          `required legacy job "${spec.legacyJob}" appeared ${legacyMatches.length} times (expected 1)`,
        );
        continue;
      }
      const legacyJob = legacyMatches[0];
      const legacyStatus = String(legacyJob.status || "completed");
      const legacyConclusion = String(legacyJob.conclusion ?? "");
      extendedSmokeChecks[spec.platform] = {
        mode: "legacy_job",
        source: spec.legacyJob,
        status: legacyStatus,
        conclusion: legacyConclusion,
      };
      if (legacyStatus !== "completed" || legacyConclusion !== "success") {
        errors.push(
          `required job "${spec.legacyJob}" must be completed/success (got status=${legacyStatus}, conclusion=${legacyConclusion || "null"})`,
        );
      }
      continue;
    }

    extendedSmokeChecks[spec.platform] = {
      mode: "missing",
      source: `${spec.desktopJob} :: ${EXTENDED_SMOKE_STEP_NAME}`,
      status: "missing",
      conclusion: "missing",
    };
    errors.push(
      `required step "${EXTENDED_SMOKE_STEP_NAME}" in "${spec.desktopJob}" is missing (and no legacy job "${spec.legacyJob}" succeeded)`,
    );
  }

  const nonPassingJobs = [];
  for (const job of jobList) {
    const jobName = String(job?.name || "<unnamed>");
    const jobStatus = String(job?.status || "completed");
    const jobConclusion = String(job?.conclusion ?? "");
    if (jobStatus !== "completed" || !ALLOWED_JOB_CONCLUSIONS.has(jobConclusion)) {
      nonPassingJobs.push({ name: jobName, status: jobStatus, conclusion: jobConclusion || null });
    }
  }
  if (nonPassingJobs.length > 0) {
    const summary = nonPassingJobs.map((j) => `${j.name} (${j.status}/${j.conclusion ?? "null"})`).join(", ");
    errors.push(`found ${nonPassingJobs.length} non-success/skipped job(s): ${summary}`);
  }

  return {
    ok: errors.length === 0,
    errors,
    runId,
    attempt,
    workflowName,
    headSha,
    matchedBy,
    treeSha,
    status,
    conclusion,
    totalJobs: jobList.length,
    requiredJobs,
    extendedSmokeChecks,
    nonPassingJobs,
  };
}

export async function verifyExtendedSmokeGate(opts = {}, deps = {}) {
  const run = deps.run || defaultRun;
  const fetchImpl = deps.fetchImpl || globalThis.fetch;
  const env = deps.env || process.env;
  const repo = opts.repo ? path.resolve(opts.repo) : process.cwd();
  const repoSlug = String(opts.repoSlug || "AFK-surf/zan").trim();
  const latestUrl = String(opts.latestUrl || DEFAULT_LIVE_LATEST_URL).trim();

  const candidateEngineVersion = String(opts.candidateEngineVersion || "").trim();
  if (!candidateEngineVersion) {
    throw new Error("Refusing extended_smoke gate: missing candidate engineVersion");
  }

  const explicitLive = String(opts.liveEngineVersion || "").trim();
  const liveEngineVersion = explicitLive || (await fetchLiveEngineVersion({ latestUrl, fetchImpl }));
  if (!liveEngineVersion) {
    throw new Error("Refusing extended_smoke gate: missing live engineVersion");
  }

  if (liveEngineVersion === candidateEngineVersion) {
    return {
      required: false,
      passed: true,
      skipped: true,
      liveEngineVersion,
      candidateEngineVersion,
      runId: null,
      reason: `engineVersion unchanged (${candidateEngineVersion}); dual-platform extended_smoke gate skipped`,
    };
  }

  const runId = String(opts.extendedSmokeRunId || "").trim();
  if (!runId) {
    throw new Error(
      `Refusing publish: engineVersion changed (${liveEngineVersion} -> ${candidateEngineVersion}), which requires a full green dual-platform extended_smoke CI run. Re-run with --extended-smoke-run-id <RUN_ID>.`,
    );
  }
  if (!/^\d+$/.test(runId)) {
    throw new Error(`Invalid --extended-smoke-run-id ${JSON.stringify(opts.extendedSmokeRunId)} (expected numeric run ID)`);
  }

  const expectedHeadSha = String(opts.expectedHeadSha || "").trim();
  if (!SHA40_RE.test(expectedHeadSha)) {
    throw new Error(`Refusing extended_smoke gate: expectedHeadSha must be a 40-char hex SHA (got ${JSON.stringify(opts.expectedHeadSha)})`);
  }

  const runData = JSON.parse(run("gh", ["api", `repos/${repoSlug}/actions/runs/${runId}`], { cwd: repo, env }));
  const attempt = Number.isSafeInteger(runData?.run_attempt) ? runData.run_attempt : null;
  const jobs = fetchRunJobsPaginated({ repoSlug, runId, attempt, run, repo, env });

  const runHeadSha = String(runData?.head_sha || "").trim();
  const runEvent = String(runData?.event || "").trim();
  const exactHeadMatch =
    SHA40_RE.test(runHeadSha) &&
    SHA40_RE.test(expectedHeadSha) &&
    runHeadSha.toLowerCase() === expectedHeadSha.toLowerCase();

  let runTreeSha = "";
  let expectedTreeSha = "";
  let treeResolutionError = "";
  if (!exactHeadMatch && runEvent === "merge_group" && SHA40_RE.test(runHeadSha) && SHA40_RE.test(expectedHeadSha)) {
    const resolveCommitTreeSha =
      deps.resolveCommitTreeSha ||
      ((sha) => defaultResolveCommitTreeSha(sha, { repoSlug, run, repo, env }));
    try {
      runTreeSha = String((await resolveCommitTreeSha(runHeadSha, { repoSlug, repo, env, run })) ?? "").trim();
      expectedTreeSha = String((await resolveCommitTreeSha(expectedHeadSha, { repoSlug, repo, env, run })) ?? "").trim();
    } catch (err) {
      treeResolutionError = err instanceof Error ? err.message : String(err);
    }
  }

  const evaluation = evaluateExtendedSmokeRun({
    runData,
    jobs,
    expectedHeadSha,
    repoSlug,
    runTreeSha,
    expectedTreeSha,
    treeResolutionError,
  });
  if (!evaluation.ok) {
    throw new Error(
      `Refusing publish: extended_smoke CI run ${runId} failed host-change gate (${liveEngineVersion} -> ${candidateEngineVersion}):\n  - ${evaluation.errors.join("\n  - ")}`,
    );
  }

  const modes = Object.entries(evaluation.extendedSmokeChecks)
    .map(([plat, check]) => `${plat}:${check.mode}`)
    .join(", ");
  const matchDetail =
    evaluation.matchedBy === "merge_group_tree" ? ` [matched via merge_group tree ${evaluation.treeSha}]` : "";
  return {
    required: true,
    passed: true,
    skipped: false,
    liveEngineVersion,
    candidateEngineVersion,
    runId,
    attempt: evaluation.attempt,
    workflowName: evaluation.workflowName,
    headSha: evaluation.headSha,
    matchedBy: evaluation.matchedBy,
    treeSha: evaluation.treeSha,
    totalJobs: evaluation.totalJobs,
    requiredJobs: evaluation.requiredJobs,
    extendedSmokeChecks: evaluation.extendedSmokeChecks,
    reason: `engineVersion changed (${liveEngineVersion} -> ${candidateEngineVersion}); verified CI run ${runId} (${evaluation.workflowName}) completed/success${matchDetail} (${evaluation.totalJobs} jobs, all ${REQUIRED_EXTENDED_SMOKE_JOBS.length} required jobs + dual-platform extended_smoke green [${modes}], 0 non-success/skipped)`,
  };
}

export function parseGateCliArgs(argv) {
  const opts = {
    expectedHeadSha: "",
    extendedSmokeRunId: "",
    liveEngineVersion: "",
    candidateEngineVersion: "",
    repoSlug: "AFK-surf/zan",
    latestUrl: DEFAULT_LIVE_LATEST_URL,
    json: false,
    help: false,
  };
  const valueFlags = new Map([
    ["--expected-head-sha", "expectedHeadSha"],
    ["--extended-smoke-run-id", "extendedSmokeRunId"],
    ["--live-engine-version", "liveEngineVersion"],
    ["--candidate-engine-version", "candidateEngineVersion"],
    ["--repo-slug", "repoSlug"],
    ["--latest-url", "latestUrl"],
  ]);
  for (let i = 0; i < argv.length; i++) {
    const arg = argv[i];
    if (arg === "-h" || arg === "--help") {
      opts.help = true;
      return opts;
    }
    if (arg === "--json") {
      opts.json = true;
      continue;
    }
    const eq = arg.indexOf("=");
    const flag = eq > 0 ? arg.slice(0, eq) : arg;
    if (!valueFlags.has(flag)) {
      throw new Error(`Unknown argument: ${arg}`);
    }
    const key = valueFlags.get(flag);
    if (eq > 0) {
      opts[key] = arg.slice(eq + 1);
    } else {
      if (i + 1 >= argv.length || argv[i + 1].startsWith("--")) {
        throw new Error(`${flag} requires a value`);
      }
      opts[key] = argv[++i];
    }
  }
  return opts;
}

export async function main(argv = process.argv.slice(2), deps = {}) {
  const log = deps.log || console.log;
  const opts = parseGateCliArgs(argv);
  if (opts.help) {
    log(
      "Usage: node scripts/release/verify-extended-smoke-gate.mjs --expected-head-sha <40-hex> --candidate-engine-version <VER> [options]\n" +
        "  --extended-smoke-run-id ID     GitHub Actions CI run ID (required when engineVersion changes)\n" +
        "  --live-engine-version VER      Override live engineVersion (offline testing)\n" +
        "  --candidate-engine-version VER Candidate engineVersion from engine-manifest.json\n" +
        "  --repo-slug OWNER/REPO         GitHub repository slug (default: AFK-surf/zan)\n" +
        "  --latest-url URL               Live latest.json URL (default: https://zan.bz/r/latest.json)\n" +
        "  --json                         Print JSON result",
    );
    return 0;
  }
  const result = await verifyExtendedSmokeGate(opts, deps);
  log(opts.json ? JSON.stringify(result, null, 2) : `EXTENDED_SMOKE_GATE_OK: ${result.reason}`);
  return 0;
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  try {
    process.exitCode = await main(process.argv.slice(2));
  } catch (err) {
    console.error(err instanceof Error ? err.message : String(err));
    process.exitCode = 1;
  }
}
