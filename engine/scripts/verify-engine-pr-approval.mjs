#!/usr/bin/env node
// Merge-queue mechanical gate: every PR in a merge_group batch that touches
// ENGINE_INPUTS (SSOT from engine-build-id.mjs) or EXTRA_SENSITIVE_PATHS
// (deps pins, workflows, local actions, release scripts, real_browser harness, updater,
// installer, sync, ui/native host code, or this gate)
// must carry an explicit line-anchored `APPROVE <40-hex-head-sha>` comment
// with auditable allowlisted `Review seat` (astra / carbon / fable) + ISO-8601 UTC
// `Verdict UTC` metadata (or a GitHub native APPROVED review on head.sha), with no later
// `REQUEST_CHANGES <head-sha>` or native CHANGES_REQUESTED review on head.sha.
// Pure UI/docs batches exit 0 with zero network calls.
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { ENGINE_INPUTS } from "./engine-build-id.mjs";

export const EXTRA_SENSITIVE_PATHS = [
  "ui/deps.env",
  ".github/workflows",
  ".github/actions",
  "scripts/release",
  "ui/scripts/real_browser",
  "updater",
  "installer",
  "sync",
  "ui/native",
  "ui/packages/zan_shell/src/zan_invar_bridge.c",
  "engine/scripts/engine-build-id.mjs",
  "engine/scripts/verify-engine-pr-approval.mjs",
];
export const SENSITIVE_PATHS = [...new Set([...ENGINE_INPUTS, ...EXTRA_SENSITIVE_PATHS])];

const SHA40_RE = /^[0-9a-f]{40}$/i;
const VERDICT_LINE_RE = /^(APPROVE|REQUEST_CHANGES)\s+([0-9a-f]{40})$/i;
const ISO_UTC_RE = /^(\d{4})-(\d{2})-(\d{2})T(\d{2}):(\d{2})(?::(\d{2}))?Z$/;
export const ALLOWED_REVIEW_SEATS = ["astra", "carbon", "fable"];
const ALLOWED_REVIEW_SEAT_RE = /(?:^|[^a-z0-9])(astra|carbon|fable)(?:$|[^a-z0-9])/i;
const DISALLOWED_REVIEW_SEAT_RE =
  /(?:^|[^a-z0-9])(deepseek|dsh|ds|dsv\d+|opus|hydrogen|sonnet|haiku|flash|neon|helium)(?:$|[^a-z0-9])|deepseek/i;
const MAX_PAGES = 50;
const DEFAULT_TIMEOUT_MS = 15000;
const DEFAULT_MAX_RETRIES = 2;
const DEFAULT_RETRY_DELAY_MS = 500;

export function isSensitivePath(filePath, sensitivePaths = SENSITIVE_PATHS) {
  const normalized = String(filePath || "").replace(/\\/g, "/").replace(/^\/+/, "");
  if (!normalized) return false;
  for (const entry of sensitivePaths) {
    const clean = String(entry).replace(/\\/g, "/").replace(/\/+$/, "");
    if (!clean) continue;
    if (normalized === clean || normalized.startsWith(`${clean}/`)) {
      return true;
    }
  }
  return false;
}

export function extractPrNumbersFromSubject(subject) {
  const text = String(subject || "").trim();
  if (!text) return [];
  const nums = new Set();
  const suffix = text.match(/\(#(\d+)\)\s*$/);
  if (suffix) nums.add(Number.parseInt(suffix[1], 10));
  const merge = text.match(/^Merge pull request #(\d+)\b/i);
  if (merge) nums.add(Number.parseInt(merge[1], 10));
  return [...nums].filter((n) => Number.isInteger(n) && n > 0);
}

export function extractPrNumberFromRef(ref) {
  const text = String(ref || "").trim();
  if (!text) return null;
  const match = text.match(/(?:^|\/)gh-readonly-queue\/.+\/pr-(\d+)(?:-[0-9a-f]+)?$/i);
  if (!match) return null;
  const n = Number.parseInt(match[1], 10);
  return Number.isInteger(n) && n > 0 ? n : null;
}

// Parse line-anchored verdict lines (`APPROVE <40-hex>` or `REQUEST_CHANGES <40-hex>`).
// Allows leading/trailing whitespace and optional whole-line backtick wrapping,
// while rejecting mid-line substrings such as `Cannot APPROVE <sha>` or prose templates.
export function parseVerdictLines(body) {
  const verdicts = [];
  for (const rawLine of String(body || "").split(/\r?\n/)) {
    let line = rawLine.trim();
    if (!line) continue;
    if (line.length >= 2 && line.startsWith("`") && line.endsWith("`")) {
      line = line.slice(1, -1).trim();
    }
    const match = line.match(VERDICT_LINE_RE);
    if (!match) continue;
    verdicts.push({
      kind: match[1].toUpperCase() === "APPROVE" ? "approve" : "request_changes",
      sha: match[2].toLowerCase(),
    });
  }
  return verdicts;
}

export function findApproveShas(body) {
  return parseVerdictLines(body)
    .filter((v) => v.kind === "approve")
    .map((v) => v.sha);
}

export function hasExactApproval(body, headSha) {
  if (!SHA40_RE.test(String(headSha || ""))) return false;
  const target = String(headSha).toLowerCase();
  return parseVerdictLines(body).some((v) => v.kind === "approve" && v.sha === target);
}

export function isValidIsoUtcTimestamp(value) {
  const match = String(value || "").trim().match(ISO_UTC_RE);
  if (!match) return false;
  const year = Number.parseInt(match[1], 10);
  const month = Number.parseInt(match[2], 10);
  const day = Number.parseInt(match[3], 10);
  const hour = Number.parseInt(match[4], 10);
  const minute = Number.parseInt(match[5], 10);
  const second = match[6] ? Number.parseInt(match[6], 10) : 0;
  if (month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 59) {
    return false;
  }
  const d = new Date(Date.UTC(year, month - 1, day, hour, minute, second));
  return (
    d.getUTCFullYear() === year &&
    d.getUTCMonth() === month - 1 &&
    d.getUTCDate() === day &&
    d.getUTCHours() === hour &&
    d.getUTCMinutes() === minute &&
    d.getUTCSeconds() === second
  );
}

function stripInlineMarkdown(value) {
  let s = String(value || "").trim();
  for (;;) {
    if (s.length >= 2 && s.startsWith("`") && s.endsWith("`")) {
      s = s.slice(1, -1).trim();
    } else if (
      s.length >= 4 &&
      ((s.startsWith("**") && s.endsWith("**")) || (s.startsWith("__") && s.endsWith("__")))
    ) {
      s = s.slice(2, -2).trim();
    } else {
      break;
    }
  }
  return s;
}

export function validateReviewSeat(value) {
  const seat = String(value || "").trim();
  if (!seat) {
    return {
      valid: false,
      reason: "Review seat is empty (only astra / carbon / fable are allowed)",
    };
  }
  const disallowedMatch = seat.match(DISALLOWED_REVIEW_SEAT_RE);
  if (disallowedMatch) {
    const banned = (disallowedMatch[1] || disallowedMatch[0]).toLowerCase();
    return {
      valid: false,
      reason: `disallowed Review seat ${JSON.stringify(seat)} (contains banned model '${banned}'; only astra / carbon / fable are allowed)`,
    };
  }
  if (!ALLOWED_REVIEW_SEAT_RE.test(seat)) {
    return {
      valid: false,
      reason: `disallowed Review seat ${JSON.stringify(seat)} (only astra / carbon / fable are allowed)`,
    };
  }
  return { valid: true, reason: null };
}

export function isAllowedReviewSeat(value) {
  return validateReviewSeat(value).valid;
}

export function parseVerdictMetadata(body) {
  let reviewSeat = null;
  let reviewSeatError = null;
  let verdictUtc = null;
  let rawVerdictUtc = null;
  for (const rawLine of String(body || "").split(/\r?\n/)) {
    let line = rawLine.trim();
    if (!line) continue;
    line = line.replace(/^[-*]\s+/, "");
    const match = line.match(
      /^(?:(\*\*|__)(Review\s+seat|Verdict\s+UTC)(?:\s*:\s*\1|\1\s*:)|(Review\s+seat|Verdict\s+UTC)\s*:)\s*(.*)$/i,
    );
    if (!match) continue;
    const key = (match[2] || match[3]).toLowerCase().replace(/\s+/g, " ");
    const val = stripInlineMarkdown(match[4]);
    if (key === "review seat") {
      if (val) {
        const seatCheck = validateReviewSeat(val);
        if (seatCheck.valid && !reviewSeatError) {
          reviewSeat = val;
        } else if (!seatCheck.valid) {
          reviewSeat = null;
          reviewSeatError = seatCheck.reason;
        }
      }
    } else if (key === "verdict utc") {
      rawVerdictUtc = val;
      if (isValidIsoUtcTimestamp(val)) {
        verdictUtc = val;
      } else {
        verdictUtc = null;
      }
    }
  }
  const missing = [];
  if (!reviewSeat) {
    missing.push(reviewSeatError || "Review seat");
  }
  if (!verdictUtc) {
    missing.push(rawVerdictUtc ? `valid Verdict UTC (got ${JSON.stringify(rawVerdictUtc)})` : "Verdict UTC");
  }
  return {
    valid: missing.length === 0,
    reviewSeat,
    verdictUtc,
    missing,
  };
}

function parseTimestamp(value) {
  if (!value) return null;
  const ms = Date.parse(String(value));
  return Number.isFinite(ms) ? ms : null;
}

function evaluatePrVerdicts({ headSha, comments, reviews, requireVerdictMetadata = true }) {
  const headShaLower = headSha.toLowerCase();
  const events = [];
  const invalidMetadataApprovals = [];
  let order = 0;

  for (const comment of comments) {
    const ts = parseTimestamp(comment?.created_at);
    const id = comment?.id ?? null;
    const user = comment?.user?.login ?? null;
    const body = comment?.body || "";
    const meta = requireVerdictMetadata ? parseVerdictMetadata(body) : null;
    for (const v of parseVerdictLines(body)) {
      if (v.kind === "approve" && requireVerdictMetadata && !meta.valid) {
        if (v.sha === headShaLower) {
          invalidMetadataApprovals.push({ source: "issue_comment", id, user, missing: meta.missing });
        }
        continue;
      }
      events.push({
        kind: v.kind,
        sha: v.sha,
        source: "issue_comment",
        id,
        user,
        ts,
        rawTs: comment?.created_at ?? null,
        metadata: v.kind === "approve" && meta ? { reviewSeat: meta.reviewSeat, verdictUtc: meta.verdictUtc } : null,
        order: order++,
      });
    }
  }

  for (const review of reviews) {
    const ts = parseTimestamp(review?.submitted_at || review?.created_at);
    const rawTs = review?.submitted_at ?? review?.created_at ?? null;
    const id = review?.id ?? null;
    const user = review?.user?.login ?? null;
    const state = String(review?.state || "").toUpperCase();
    const commitId = typeof review?.commit_id === "string" && SHA40_RE.test(review.commit_id)
      ? review.commit_id.toLowerCase()
      : null;

    if (commitId && state === "APPROVED") {
      events.push({
        kind: "approve",
        sha: commitId,
        source: "github_review_approved",
        id,
        user,
        ts,
        rawTs,
        metadata: null,
        order: order++,
      });
    } else if (commitId && state === "CHANGES_REQUESTED") {
      events.push({
        kind: "request_changes",
        sha: commitId,
        source: "github_review_changes_requested",
        id,
        user,
        ts,
        rawTs,
        metadata: null,
        order: order++,
      });
    }

    const body = review?.body || "";
    const meta = requireVerdictMetadata ? parseVerdictMetadata(body) : null;
    for (const v of parseVerdictLines(body)) {
      if (v.kind === "approve" && requireVerdictMetadata && !meta.valid) {
        if (v.sha === headShaLower) {
          invalidMetadataApprovals.push({ source: "pull_request_review", id, user, missing: meta.missing });
        }
        continue;
      }
      events.push({
        kind: v.kind,
        sha: v.sha,
        source: "pull_request_review",
        id,
        user,
        ts,
        rawTs,
        metadata: v.kind === "approve" && meta ? { reviewSeat: meta.reviewSeat, verdictUtc: meta.verdictUtc } : null,
        order: order++,
      });
    }
  }

  const staleShas = new Set();
  const currentEvents = [];
  for (const ev of events) {
    if (ev.sha === headShaLower) {
      currentEvents.push(ev);
    } else if (ev.kind === "approve") {
      staleShas.add(ev.sha);
    }
  }

  currentEvents.sort((a, b) => {
    if (a.ts !== null && b.ts !== null && a.ts !== b.ts) {
      return a.ts - b.ts;
    }
    if (a.ts !== null && b.ts !== null && a.ts === b.ts && a.kind !== b.kind) {
      // Fail-closed on identical timestamps: request_changes sorts after approve.
      return a.kind === "approve" ? -1 : 1;
    }
    return a.order - b.order;
  });

  const lastEvent = currentEvents.length > 0 ? currentEvents[currentEvents.length - 1] : null;
  if (lastEvent && lastEvent.kind === "approve") {
    return {
      approved: true,
      match: {
        source: lastEvent.source,
        id: lastEvent.id,
        user: lastEvent.user,
        ...(lastEvent.metadata ? { metadata: lastEvent.metadata } : {}),
      },
      vetoedBy: null,
      staleApproveShas: [...staleShas].sort(),
      invalidMetadataApprovals,
    };
  }

  return {
    approved: false,
    match: null,
    vetoedBy: lastEvent && lastEvent.kind === "request_changes"
      ? {
          source: lastEvent.source,
          id: lastEvent.id,
          user: lastEvent.user,
          timestamp: lastEvent.rawTs,
        }
      : null,
    staleApproveShas: [...staleShas].sort(),
    invalidMetadataApprovals,
  };
}

function defaultGit(repo, args) {
  return execFileSync("git", ["-C", repo, ...args], {
    encoding: "utf8",
    stdio: ["ignore", "pipe", "pipe"],
    maxBuffer: 64 * 1024 * 1024,
  });
}

function defaultSleep(ms) {
  return new Promise((resolve) => setTimeout(resolve, ms));
}

function parseNextLink(linkHeader) {
  if (!linkHeader) return null;
  for (const part of String(linkHeader).split(",")) {
    const match = part.match(/<([^>]+)>\s*;\s*rel="next"/i);
    if (match) return match[1];
  }
  return null;
}

function makeHeaders(token) {
  const headers = {
    Accept: "application/vnd.github+json",
    "X-GitHub-Api-Version": "2022-11-28",
    "User-Agent": "zan-verify-engine-pr-approval",
  };
  if (token) {
    headers.Authorization = `Bearer ${token}`;
  }
  return headers;
}

async function readErrorSnippet(res) {
  try {
    const text = await res.text();
    return text.slice(0, 300).replace(/\s+/g, " ").trim();
  } catch {
    return "";
  }
}

function isRetryableStatus(status) {
  return status === 429 || (status >= 500 && status <= 599);
}

async function fetchJson(
  fetchImpl,
  url,
  token,
  {
    allowStatuses = [],
    timeoutMs = DEFAULT_TIMEOUT_MS,
    maxRetries = DEFAULT_MAX_RETRIES,
    retryDelayMs = DEFAULT_RETRY_DELAY_MS,
    sleepImpl = defaultSleep,
  } = {},
) {
  const attempts = Math.max(0, maxRetries) + 1;
  for (let attempt = 1; attempt <= attempts; attempt += 1) {
    let res;
    try {
      const init = { headers: makeHeaders(token) };
      if (timeoutMs > 0 && typeof AbortSignal !== "undefined" && typeof AbortSignal.timeout === "function") {
        init.signal = AbortSignal.timeout(timeoutMs);
      }
      res = await fetchImpl(url, init);
    } catch (err) {
      if (attempt < attempts) {
        await sleepImpl(retryDelayMs * attempt);
        continue;
      }
      throw new Error(
        `GitHub API request failed for ${url} after ${attempts} attempt(s): ${err instanceof Error ? err.message : String(err)}`,
      );
    }

    if (!res.ok) {
      if (allowStatuses.includes(res.status)) {
        return { status: res.status, data: null, headers: res.headers };
      }
      if (isRetryableStatus(res.status) && attempt < attempts) {
        await sleepImpl(retryDelayMs * attempt);
        continue;
      }
      const snippet = await readErrorSnippet(res);
      throw new Error(`GitHub API HTTP ${res.status} for ${url}${snippet ? `: ${snippet}` : ""}`);
    }

    let data;
    try {
      data = await res.json();
    } catch (err) {
      throw new Error(`GitHub API invalid JSON for ${url}: ${err instanceof Error ? err.message : String(err)}`);
    }
    return { status: res.status, data, headers: res.headers };
  }
  throw new Error(`GitHub API request exhausted retries for ${url}`);
}

async function fetchAllPages(fetchImpl, firstUrl, token, opts = {}) {
  const { allowStatuses = [] } = opts;
  const items = [];
  let url = firstUrl;
  let pages = 0;
  while (url) {
    pages += 1;
    if (pages > MAX_PAGES) {
      throw new Error(`GitHub API pagination exceeded ${MAX_PAGES} pages (truncated) at ${url}`);
    }
    const { status, data, headers } = await fetchJson(fetchImpl, url, token, opts);
    if (data === null && allowStatuses.includes(status)) {
      return [];
    }
    if (!Array.isArray(data)) {
      throw new Error(`GitHub API expected array response for ${url}`);
    }
    items.push(...data);
    url = parseNextLink(headers?.get?.("link") ?? headers?.get?.("Link") ?? null);
  }
  return items;
}

function parseRepoSlug(githubRepo) {
  const m = String(githubRepo || "").trim().match(/^([^/\s]+)\/([^/\s]+)$/);
  if (!m) {
    throw new Error(`invalid --github-repo '${githubRepo || ""}' (expected owner/repo)`);
  }
  return { owner: m[1], repoName: m[2] };
}

export async function verifyEnginePrApproval({
  repo,
  base,
  head,
  ref = "",
  githubRepo = "",
  token = "",
  apiBase = "https://api.github.com",
  sensitivePaths = SENSITIVE_PATHS,
  requireVerdictMetadata = true,
  gitImpl = defaultGit,
  fetchImpl = globalThis.fetch,
  timeoutMs = DEFAULT_TIMEOUT_MS,
  maxRetries = DEFAULT_MAX_RETRIES,
  retryDelayMs = DEFAULT_RETRY_DELAY_MS,
  sleepImpl = defaultSleep,
} = {}) {
  if (!repo) throw new Error("missing required --repo");
  if (!base) throw new Error("missing required --base");
  if (!head) throw new Error("missing required --head");

  const diffOut = gitImpl(repo, ["diff", "--no-renames", "--name-only", "-z", `${base}..${head}`]);
  const changedFiles = diffOut.split("\0").filter(Boolean);
  const sensitiveFiles = [...new Set(changedFiles.filter((f) => isSensitivePath(f, sensitivePaths)))].sort();

  if (sensitiveFiles.length === 0) {
    return {
      ok: true,
      skipped: true,
      reason: "no sensitive paths changed",
      sensitiveFiles: [],
      checkedPrs: [],
      skippedPrs: [],
      failures: [],
      uncoveredSensitiveFiles: [],
    };
  }

  if (typeof fetchImpl !== "function") {
    throw new Error("fetch implementation is unavailable");
  }
  if (!token) {
    throw new Error("missing GITHUB_TOKEN / GH_TOKEN for sensitive merge_group verification (fail-closed)");
  }
  const { owner, repoName } = parseRepoSlug(githubRepo);
  const apiRoot = String(apiBase || "https://api.github.com").replace(/\/+$/, "");
  const netOpts = { timeoutMs, maxRetries, retryDelayMs, sleepImpl };

  const revListOut = gitImpl(repo, ["rev-list", "--reverse", `${base}..${head}`]);
  const commits = revListOut
    .split(/\r?\n/)
    .map((line) => line.trim())
    .filter(Boolean);
  if (commits.length === 0) {
    throw new Error(`sensitive files changed in ${base}..${head} but git rev-list returned no commits (fail-closed)`);
  }

  const authoritativePrs = new Set();
  const heuristicSubjectPrs = new Set();
  for (const sha of commits) {
    const pullsUrl = `${apiRoot}/repos/${owner}/${repoName}/commits/${sha}/pulls?per_page=100`;
    const pulls = await fetchAllPages(fetchImpl, pullsUrl, token, { ...netOpts, allowStatuses: [404, 422] });
    const validPulls = pulls.filter((p) => p && Number.isInteger(p.number) && p.number > 0);
    const activePulls = validPulls.filter((p) => p.state !== "closed");
    const chosenPulls = activePulls.length > 0 ? activePulls : validPulls;
    if (chosenPulls.length > 0) {
      for (const pr of chosenPulls) {
        authoritativePrs.add(pr.number);
      }
      continue;
    }
    const subject = gitImpl(repo, ["show", "-s", "--format=%s", sha]).trim();
    for (const n of extractPrNumbersFromSubject(subject)) {
      heuristicSubjectPrs.add(n);
    }
  }

  const refPr = extractPrNumberFromRef(ref);
  if (refPr !== null) {
    authoritativePrs.add(refPr);
  }

  const candidatePrs = new Set([...authoritativePrs, ...heuristicSubjectPrs]);

  if (candidatePrs.size === 0) {
    return {
      ok: false,
      skipped: false,
      reason: "no pull requests could be mapped from merge_group commits or ref",
      sensitiveFiles,
      checkedPrs: [],
      skippedPrs: [],
      failures: [
        {
          prNumber: null,
          headSha: null,
          sensitiveFiles,
          staleApproveShas: [],
          vetoedBy: null,
          reason: `Could not map any PR for commits [${commits.map((c) => c.slice(0, 12)).join(", ")}] (ref=${ref || "<empty>"})`,
        },
      ],
      uncoveredSensitiveFiles: sensitiveFiles,
    };
  }

  const sortedPrs = [...candidatePrs].sort((a, b) => a - b);
  const checkedPrs = [];
  const skippedPrs = [];
  const failures = [];
  const coveredSensitiveFiles = new Set();

  for (const prNumber of sortedPrs) {
    const prUrl = `${apiRoot}/repos/${owner}/${repoName}/pulls/${prNumber}`;
    const isAuthoritative = authoritativePrs.has(prNumber);
    const { status: prStatus, data: pr } = await fetchJson(
      fetchImpl,
      prUrl,
      token,
      isAuthoritative ? netOpts : { ...netOpts, allowStatuses: [404] },
    );
    if (!isAuthoritative && prStatus === 404) {
      continue;
    }
    const headSha = pr?.head?.sha;
    if (typeof headSha !== "string" || !SHA40_RE.test(headSha)) {
      throw new Error(`PR #${prNumber} returned invalid head.sha '${String(headSha ?? "")}' (fail-closed)`);
    }

    const filesUrl = `${apiRoot}/repos/${owner}/${repoName}/pulls/${prNumber}/files?per_page=100`;
    const prFiles = await fetchAllPages(fetchImpl, filesUrl, token, netOpts);
    if (typeof pr.changed_files === "number" && prFiles.length < pr.changed_files) {
      throw new Error(
        `PR #${prNumber} file list appears truncated (${prFiles.length} fetched < ${pr.changed_files} changed_files; fail-closed)`,
      );
    }

    const prSensitiveFiles = new Set();
    for (const file of prFiles) {
      if (file?.filename && isSensitivePath(file.filename, sensitivePaths)) {
        prSensitiveFiles.add(file.filename);
      }
      if (file?.previous_filename && isSensitivePath(file.previous_filename, sensitivePaths)) {
        prSensitiveFiles.add(file.previous_filename);
      }
    }

    if (prSensitiveFiles.size === 0) {
      skippedPrs.push(prNumber);
      continue;
    }

    const prSensitiveList = [...prSensitiveFiles].sort();
    for (const f of prSensitiveList) {
      coveredSensitiveFiles.add(f);
    }

    const commentsUrl = `${apiRoot}/repos/${owner}/${repoName}/issues/${prNumber}/comments?per_page=100`;
    const reviewsUrl = `${apiRoot}/repos/${owner}/${repoName}/pulls/${prNumber}/reviews?per_page=100`;
    const [comments, reviews] = await Promise.all([
      fetchAllPages(fetchImpl, commentsUrl, token, netOpts),
      fetchAllPages(fetchImpl, reviewsUrl, token, netOpts),
    ]);

    const verdict = evaluatePrVerdicts({ headSha, comments, reviews, requireVerdictMetadata });
    if (verdict.approved) {
      checkedPrs.push({
        prNumber,
        headSha,
        sensitiveFiles: prSensitiveList,
        approved: true,
        match: verdict.match,
      });
    } else {
      checkedPrs.push({
        prNumber,
        headSha,
        sensitiveFiles: prSensitiveList,
        approved: false,
        staleApproveShas: verdict.staleApproveShas,
        vetoedBy: verdict.vetoedBy,
        invalidMetadataApprovals: verdict.invalidMetadataApprovals,
      });
      let reason;
      if (verdict.vetoedBy) {
        const who = verdict.vetoedBy.user ? ` by ${verdict.vetoedBy.user}` : "";
        reason = `PR #${prNumber} approval on ${headSha} was vetoed by later ${verdict.vetoedBy.source}${who}`;
      } else if (verdict.invalidMetadataApprovals.length > 0) {
        const detail = verdict.invalidMetadataApprovals
          .map((item) => `${item.source}#${item.id ?? "?"} missing ${item.missing.join(", ")}`)
          .join("; ");
        reason = `PR #${prNumber} APPROVE ${headSha} comment is missing required auditable metadata (${detail})`;
      } else if (verdict.staleApproveShas.length > 0) {
        reason = `PR #${prNumber} has only stale APPROVE SHA(s) [${verdict.staleApproveShas.join(", ")}], expected current head.sha ${headSha}`;
      } else {
        reason = `PR #${prNumber} is missing required line-anchored 'APPROVE ${headSha}' comment (with Review seat and Verdict UTC) or GitHub Approved review on ${headSha}`;
      }
      failures.push({
        prNumber,
        headSha,
        sensitiveFiles: prSensitiveList,
        staleApproveShas: verdict.staleApproveShas,
        vetoedBy: verdict.vetoedBy,
        invalidMetadataApprovals: verdict.invalidMetadataApprovals,
        reason,
      });
    }
  }

  const uncoveredSensitiveFiles = sensitiveFiles.filter((f) => !coveredSensitiveFiles.has(f));
  if (uncoveredSensitiveFiles.length > 0) {
    failures.push({
      prNumber: null,
      headSha: null,
      sensitiveFiles: uncoveredSensitiveFiles,
      staleApproveShas: [],
      vetoedBy: null,
      reason: `Sensitive file(s) in merge_group diff were not accounted for by any mapped PR [${sortedPrs.map((n) => `#${n}`).join(", ")}]`,
    });
  }

  return {
    ok: failures.length === 0,
    skipped: false,
    sensitiveFiles,
    checkedPrs,
    skippedPrs,
    failures,
    uncoveredSensitiveFiles,
  };
}

function formatFailureDiagnostics(result) {
  const lines = [
    "ERROR: merge_group sensitive PR approval gate failed (fail-closed).",
    "Every PR touching sensitive paths (ENGINE_INPUTS or EXTRA_SENSITIVE_PATHS) must have a line-anchored `APPROVE <40-char-head-sha>` comment with an allowlisted `Review seat` (astra / carbon / fable) and ISO-8601 UTC `Verdict UTC` metadata, or a GitHub Approved review on its current head.sha (with no later REQUEST_CHANGES / CHANGES_REQUESTED on that SHA).",
  ];
  for (const f of result.failures) {
    lines.push("");
    if (f.prNumber !== null) {
      lines.push(`- PR #${f.prNumber} (head.sha: ${f.headSha})`);
    } else {
      lines.push("- Unmapped merge_group sensitive change");
    }
    lines.push(`  Reason: ${f.reason}`);
    lines.push(`  Sensitive files (${f.sensitiveFiles.length}): ${f.sensitiveFiles.join(", ")}`);
    if (f.staleApproveShas.length > 0) {
      lines.push(`  Stale APPROVE SHA(s) found: ${f.staleApproveShas.join(", ")}`);
    }
    if (f.vetoedBy) {
      lines.push(
        `  Vetoed by: ${f.vetoedBy.source}${f.vetoedBy.user ? ` (${f.vetoedBy.user})` : ""}${f.vetoedBy.timestamp ? ` at ${f.vetoedBy.timestamp}` : ""}`,
      );
    }
  }
  return lines.join("\n");
}

function parseCliArgs(argv) {
  const flag = (name, fallback = "") => {
    const idx = argv.indexOf(name);
    if (idx >= 0 && idx + 1 < argv.length) return argv[idx + 1];
    const eq = argv.find((a) => a.startsWith(`${name}=`));
    return eq ? eq.slice(name.length + 1) : fallback;
  };
  const defaultRepo = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", "..");
  return {
    repo: path.resolve(flag("--repo", defaultRepo)),
    base: flag("--base", process.env.MERGE_GROUP_BASE_SHA || ""),
    head: flag("--head", process.env.MERGE_GROUP_HEAD_SHA || ""),
    ref: flag("--ref", process.env.GITHUB_REF || ""),
    githubRepo: flag("--github-repo", process.env.GITHUB_REPOSITORY || ""),
    token: flag("--token", process.env.GITHUB_TOKEN || process.env.GH_TOKEN || ""),
    apiBase: flag("--api-base", process.env.GITHUB_API_URL || "https://api.github.com"),
  };
}

function isMainModule() {
  if (!process.argv[1]) return false;
  try {
    return fs.realpathSync(process.argv[1]) === fs.realpathSync(fileURLToPath(import.meta.url));
  } catch {
    return path.resolve(process.argv[1]) === fileURLToPath(import.meta.url);
  }
}

if (isMainModule()) {
  const opts = parseCliArgs(process.argv.slice(2));
  try {
    const result = await verifyEnginePrApproval(opts);
    if (result.skipped) {
      process.stdout.write("ENGINE_PR_APPROVAL_SKIPPED: no sensitive path changes\n");
      process.exit(0);
    }
    if (!result.ok) {
      process.stderr.write(`${formatFailureDiagnostics(result)}\n`);
      process.exit(1);
    }
    for (const pr of result.checkedPrs) {
      process.stdout.write(
        `ENGINE_PR_APPROVAL_OK: PR #${pr.prNumber} head=${pr.headSha} matched=${pr.match.source}${pr.match.user ? ` by=${pr.match.user}` : ""}\n`,
      );
    }
    if (result.skippedPrs.length > 0) {
      process.stdout.write(
        `ENGINE_PR_APPROVAL_NON_SENSITIVE_PRS: ${result.skippedPrs.map((n) => `#${n}`).join(", ")}\n`,
      );
    }
    process.exit(0);
  } catch (err) {
    process.stderr.write(
      `ERROR: merge_group engine/deps PR approval gate failed (fail-closed): ${err instanceof Error ? err.message : String(err)}\n`,
    );
    process.exit(1);
  }
}
