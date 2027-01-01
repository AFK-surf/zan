import test from "node:test";
import assert from "node:assert/strict";
import { execFileSync, spawn } from "node:child_process";
import fs from "node:fs";
import http from "node:http";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { ENGINE_INPUTS } from "./engine-build-id.mjs";
import {
  ALLOWED_REVIEW_SEATS,
  EXTRA_SENSITIVE_PATHS,
  SENSITIVE_PATHS,
  isAllowedReviewSeat,
  isSensitivePath,
  isValidIsoUtcTimestamp,
  parseVerdictLines,
  parseVerdictMetadata,
  validateReviewSeat,
  verifyEnginePrApproval,
} from "./verify-engine-pr-approval.mjs";

const API = "https://api.github.com/repos/AFK-surf/zan";
const BASE_SHA = "1".repeat(40);
const HEAD_SHA = "2".repeat(40);
const PR_HEAD_A = "a".repeat(40);
const PR_HEAD_B = "b".repeat(40);
const OLD_SHA = "c".repeat(40);
const COMMIT_1 = "3".repeat(40);
const COMMIT_2 = "4".repeat(40);
const NOOP_SLEEP = async () => {};

const withMeta = (verdictBody, { seat = "Carbon (High)", utc = "2026-12-24T02:05:11Z" } = {}) =>
  `- **Review seat**: ${seat}\n- **Verdict UTC**: ${utc}\n\n${verdictBody}`;

function makeResponse(body, { status = 200, headers = {} } = {}) {
  const map = new Map(Object.entries(headers).map(([k, v]) => [k.toLowerCase(), v]));
  return {
    ok: status >= 200 && status < 300,
    status,
    headers: { get: (n) => map.get(String(n).toLowerCase()) ?? null },
    async json() { return typeof body === "string" ? JSON.parse(body) : body; },
    async text() { return typeof body === "string" ? body : JSON.stringify(body); },
  };
}

function createFakeGit({ diffFiles = [], commits = [], subjects = {} } = {}) {
  return (_repo, args) => {
    if (args[0] === "diff") return diffFiles.length ? `${diffFiles.join("\0")}\0` : "";
    if (args[0] === "rev-list") return commits.length ? `${commits.join("\n")}\n` : "";
    if (args[0] === "show" && args[1] === "-s") return `${subjects[args[3]] || ""}\n`;
    throw new Error(`unexpected git args: ${args.join(" ")}`);
  };
}

function createRouterFetch(routes) {
  const calls = [];
  const fetchImpl = async (url, init) => {
    calls.push({ url, init });
    const handler = routes[url];
    if (!handler) throw new Error(`unexpected fetch URL: ${url}`);
    return typeof handler === "function" ? handler(url, init) : makeResponse(handler);
  };
  return { fetchImpl, calls };
}

function runCheck({
  pr = 500,
  file = "ui/deps.env",
  diffFiles = [file],
  commits = [COMMIT_1],
  subjects = {},
  ref = `refs/heads/gh-readonly-queue/main/pr-${pr}-deadbeef`,
  prHead = PR_HEAD_A,
  changedFiles = 1,
  comments = [],
  reviews = [],
  routes,
  opts = {},
} = {}) {
  const defaultRoutes = {
    [`${API}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: pr, state: "open" }],
    [`${API}/pulls/${pr}`]: { number: pr, head: { sha: prHead }, changed_files: changedFiles },
    [`${API}/pulls/${pr}/files?per_page=100`]: [{ filename: file }],
    [`${API}/issues/${pr}/comments?per_page=100`]: comments,
    [`${API}/pulls/${pr}/reviews?per_page=100`]: reviews,
  };
  const { fetchImpl, calls } = createRouterFetch(routes ?? defaultRoutes);
  const promise = verifyEnginePrApproval({
    repo: "/fake/repo",
    base: BASE_SHA,
    head: HEAD_SHA,
    ref,
    githubRepo: "AFK-surf/zan",
    token: "test-token",
    gitImpl: createFakeGit({ diffFiles, commits, subjects }),
    fetchImpl,
    sleepImpl: NOOP_SLEEP,
    ...opts,
  });
  return { promise, calls };
}

test("SENSITIVE_PATHS imports ENGINE_INPUTS SSOT plus EXTRA_SENSITIVE_PATHS without mutating ENGINE_INPUTS", () => {
  for (const input of ENGINE_INPUTS) assert.ok(SENSITIVE_PATHS.includes(input), `missing ${input}`);
  const expectedExtra = [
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
  assert.deepEqual(EXTRA_SENSITIVE_PATHS, expectedExtra);
  for (const p of expectedExtra) {
    assert.ok(SENSITIVE_PATHS.includes(p));
    assert.equal(ENGINE_INPUTS.includes(p), false);
  }
  for (const [p, expected] of [
    ["engine/overlay/chrome/browser/ui/zan/foo.cc", true],
    ["ui/deps.env", true],
    [".github/workflows/pr-redlines.yml", true],
    [".github/actions/setup-macos-pion/action.yml", true],
    ["scripts/release/package-mac.mjs", true],
    ["ui/scripts/real_browser/run.py", true],
    ["updater/pion/src/machine_service.pion", true],
    ["installer/pion/src/main.pion", true],
    ["sync/pion/src/main.pion", true],
    ["ui/native/zan_remote.m", true],
    ["ui/native/zan_remote_win.cpp", true],
    ["ui/packages/zan_shell/src/zan_invar_bridge.c", true],
    ["engine/scripts/engine-build-id.mjs", true],
    ["engine/scripts/verify-engine-pr-approval.mjs", true],
    ["updater_notes.md", false],
    ["installer-docs/foo.md", false],
    ["sync-docs/foo.md", false],
    ["ui/native_extra/foo.c", false],
    ["ui/packages/zan_shell/src/sidebar.pion", false],
    ["docs/foo.md", false],
  ]) {
    assert.equal(isSensitivePath(p), expected, p);
  }
});

test("modifying only .github/actions/*/action.yml triggers independent review approval gate", async () => {
  const { promise } = runCheck({
    pr: 1460,
    file: ".github/actions/setup-macos-pion/action.yml",
    comments: [],
    reviews: [],
  });
  const result = await promise;
  assert.equal(result.ok, false);
  assert.equal(result.skipped, false);
  assert.deepEqual(result.sensitiveFiles, [".github/actions/setup-macos-pion/action.yml"]);
  assert.equal(result.failures.length, 1);
  assert.match(result.failures[0].reason, /missing required.*APPROVE/i);
});

test("modifying only engine/scripts/engine-build-id.mjs requires valid APPROVE verdict", async () => {
  const unapproved = await runCheck({
    pr: 1889,
    file: "engine/scripts/engine-build-id.mjs",
    comments: [],
    reviews: [],
  }).promise;
  assert.equal(unapproved.ok, false);
  assert.equal(unapproved.skipped, false);
  assert.deepEqual(unapproved.sensitiveFiles, ["engine/scripts/engine-build-id.mjs"]);
  assert.equal(unapproved.failures.length, 1);
  assert.match(unapproved.failures[0].reason, /missing required.*APPROVE/i);

  const approved = await runCheck({
    pr: 1889,
    file: "engine/scripts/engine-build-id.mjs",
    comments: [
      {
        id: 18891,
        user: { login: "reviewer" },
        created_at: "2027-01-01T03:45:00Z",
        body: withMeta(`APPROVE ${PR_HEAD_A}`, { seat: "gemini-4-carbon", utc: "2027-01-01T03:45:00Z" }),
      },
    ],
    reviews: [],
  }).promise;
  assert.equal(approved.ok, true);
  assert.equal(approved.skipped, false);
  assert.equal(approved.checkedPrs[0].prNumber, 1889);
});

test("non-sensitive changes pass with zero network calls", async () => {
  let fetchCount = 0;
  const result = await verifyEnginePrApproval({
    repo: "/fake/repo",
    base: BASE_SHA,
    head: HEAD_SHA,
    ref: "refs/heads/gh-readonly-queue/main/pr-100-abcdef12",
    githubRepo: "AFK-surf/zan",
    token: "",
    gitImpl: createFakeGit({ diffFiles: ["ui/packages/zan_shell/src/sidebar.pion", "docs/README.md"] }),
    fetchImpl: async () => { fetchCount += 1; throw new Error("should not call fetch"); },
    sleepImpl: NOOP_SLEEP,
  });
  assert.equal(result.ok, true);
  assert.equal(result.skipped, true);
  assert.equal(fetchCount, 0);
});

test("line-anchored APPROVE (upper/lower/backticks), review body, and native APPROVED all pass", async () => {
  const cases = [
    ["overlay uppercase", "engine/overlay/chrome/browser/ui/zan/test.cc", [{ id: 10, user: { login: "r" }, created_at: "2026-12-23T10:00:00Z", body: withMeta(`APPROVE ${PR_HEAD_A.toUpperCase()}`) }], [], "issue_comment"],
    ["deps lowercase", "ui/deps.env", [{ id: 11, user: { login: "r" }, created_at: "2026-12-23T10:00:00Z", body: withMeta(`Looks great!\n  approve ${PR_HEAD_A.toLowerCase()}  `) }], [], "issue_comment"],
    ["whole-line backticks", "ui/deps.env", [{ id: 12, user: { login: "r" }, created_at: "2026-12-23T10:00:00Z", body: withMeta(`Review complete.\n\`APPROVE ${PR_HEAD_A}\``) }], [], "issue_comment"],
    ["review body verdict", "engine/patches/manifest.json", [], [{ id: 22, user: { login: "fable" }, state: "COMMENTED", submitted_at: "2026-12-23T10:05:00Z", body: withMeta(`Checked.\nAPPROVE ${PR_HEAD_A}`) }], "pull_request_review"],
    ["native APPROVED review", "engine/patches/manifest.json", [], [{ id: 23, user: { login: "human" }, state: "APPROVED", commit_id: PR_HEAD_A, submitted_at: "2026-12-23T10:05:00Z", body: "LGTM" }], "github_review_approved"],
  ];
  for (const [label, file, comments, reviews, expectedSource] of cases) {
    const result = await runCheck({ pr: 501, file, comments, reviews }).promise;
    assert.equal(result.ok, true, label);
    assert.equal(result.checkedPrs[0].prNumber, 501, label);
    assert.equal(result.checkedPrs[0].match.source, expectedSource, label);
  }
});

test("missing/non-line-anchored approvals and stale APPROVE <old_sha> (comment or native) are rejected", async () => {
  assert.deepEqual(parseVerdictLines(`Cannot APPROVE ${PR_HEAD_A}`), []);
  assert.deepEqual(parseVerdictLines(`请回复 APPROVE ${PR_HEAD_A} 或 REQUEST_CHANGES ${PR_HEAD_A}`), []);

  const cases = [
    ["no comments", [], [], []],
    ["plain LGTM", [{ id: 1, user: { login: "u" }, created_at: "2026-12-23T10:00:00Z", body: "LGTM! Ship it." }], [], []],
    ["Cannot APPROVE", [{ id: 2, user: { login: "r" }, created_at: "2026-12-23T10:00:00Z", body: `Cannot APPROVE ${PR_HEAD_A}` }], [], []],
    ["prose template", [{ id: 3, user: { login: "b" }, created_at: "2026-12-23T10:00:00Z", body: `请回复 APPROVE ${PR_HEAD_A} 或 REQUEST_CHANGES ${PR_HEAD_A}` }], [], []],
    ["quoted markdown", [{ id: 4, user: { login: "r" }, created_at: "2026-12-23T10:00:00Z", body: `> APPROVE ${PR_HEAD_A}` }], [], []],
    ["stale comment APPROVE", [{ id: 5, user: { login: "r" }, created_at: "2026-12-23T10:00:00Z", body: withMeta(`APPROVE ${OLD_SHA}`) }], [], [OLD_SHA]],
    ["stale native APPROVED", [], [{ id: 6, user: { login: "m" }, state: "APPROVED", commit_id: OLD_SHA, submitted_at: "2026-12-23T10:00:00Z", body: "" }], [OLD_SHA]],
  ];
  for (const [label, comments, reviews, stale] of cases) {
    const result = await runCheck({ pr: 503, file: "engine/VERSION", comments, reviews }).promise;
    assert.equal(result.ok, false, label);
    assert.equal(result.failures[0].headSha, PR_HEAD_A, label);
    assert.deepEqual(result.failures[0].staleApproveShas, stale, label);
  }
});

test("veto ordering, out-of-order timestamps, later APPROVE superseding, and identical-timestamp veto-wins ties", async () => {
  const t0 = "2026-12-23T10:00:00Z";
  const t1 = "2026-12-23T10:05:00Z";
  const t2 = "2026-12-23T10:10:00Z";
  const cApprove = (id, ts, login = "r1") => ({ id, user: { login }, created_at: ts, body: withMeta(`APPROVE ${PR_HEAD_A}`) });
  const cVeto = (id, ts, login = "r2") => ({ id, user: { login }, created_at: ts, body: `\`REQUEST_CHANGES ${PR_HEAD_A}\`` });
  const rApprove = (id, ts, login = "m1") => ({ id, user: { login }, state: "APPROVED", commit_id: PR_HEAD_A, submitted_at: ts, body: "" });
  const rVeto = (id, ts, login = "m2") => ({ id, user: { login }, state: "CHANGES_REQUESTED", commit_id: PR_HEAD_A, submitted_at: ts, body: "Hold" });

  const cases = [
    ["later comment veto", [cApprove(1, t0), cVeto(2, t1)], [], false, "issue_comment"],
    ["later native veto", [], [rApprove(1, t0), rVeto(2, t1)], false, "github_review_changes_requested"],
    ["later comment APPROVE supersedes veto", [cVeto(1, t0), cApprove(2, t2)], [], true, "issue_comment"],
    ["out-of-order later comment veto returned first", [cVeto(2, t1), cApprove(1, t0)], [], false, "issue_comment"],
    ["cross-source comment APPROVE then native veto", [cApprove(10, t0)], [rVeto(20, t1)], false, "github_review_changes_requested"],
    ["cross-source native veto then later comment APPROVE", [cApprove(30, t2)], [rVeto(29, t0)], true, "issue_comment"],
    ["tie: comment APPROVE before REQUEST_CHANGES", [cApprove(1, t0), cVeto(2, t0)], [], false, "issue_comment"],
    ["tie: comment REQUEST_CHANGES before APPROVE", [cVeto(1, t0), cApprove(2, t0)], [], false, "issue_comment"],
    ["tie: comment APPROVE vs native CHANGES_REQUESTED", [cApprove(1, t0)], [rVeto(2, t0)], false, "github_review_changes_requested"],
    ["tie: native APPROVED vs comment REQUEST_CHANGES", [cVeto(1, t0)], [rApprove(2, t0)], false, "issue_comment"],
  ];

  for (const [label, comments, reviews, expectOk, expectedSource] of cases) {
    const result = await runCheck({ pr: 510, comments, reviews }).promise;
    assert.equal(result.ok, expectOk, label);
    if (expectOk) assert.equal(result.checkedPrs[0].match.source, expectedSource, label);
    else assert.equal(result.failures[0].vetoedBy?.source, expectedSource, label);
  }
});

test("multi-PR merge_group batch skips pure UI PR with zero comment/review fetches and blocks unapproved engine PR", async () => {
  const { promise, calls } = runCheck({
    diffFiles: ["ui/packages/zan_shell/src/tab.pion", "engine/overlay/chrome/browser/ui/zan/b.cc"],
    commits: [COMMIT_1, COMMIT_2],
    ref: "refs/heads/gh-readonly-queue/main/pr-602-deadbeef",
    routes: {
      [`${API}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: 601, state: "open" }],
      [`${API}/commits/${COMMIT_2}/pulls?per_page=100`]: [{ number: 602, state: "open" }],
      [`${API}/pulls/601`]: { number: 601, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${API}/pulls/601/files?per_page=100`]: [{ filename: "ui/packages/zan_shell/src/tab.pion" }],
      [`${API}/pulls/602`]: { number: 602, head: { sha: PR_HEAD_B }, changed_files: 1 },
      [`${API}/pulls/602/files?per_page=100`]: [{ filename: "engine/overlay/chrome/browser/ui/zan/b.cc" }],
      [`${API}/issues/602/comments?per_page=100`]: [],
      [`${API}/pulls/602/reviews?per_page=100`]: [],
    },
  });
  const result = await promise;
  assert.equal(result.ok, false);
  assert.deepEqual(result.skippedPrs, [601]);
  assert.equal(result.failures[0].prNumber, 602);
  assert.equal(calls.some((c) => c.url.includes("/issues/601/comments") || c.url.includes("/pulls/601/reviews")), false);
});

test("real MQ topology maps via gh-readonly-queue ref; unmappable and partial mappings fail closed", async () => {
  // Real MQ: commits/{sha}/pulls=[] and no (#N) in subject -> maps solely via gh-readonly-queue ref
  const mq = await runCheck({
    diffFiles: ["engine/overlay/chrome/browser/ui/zan/window.cc"],
    subjects: { [COMMIT_1]: "fix(engine): tighten window lifecycle without pr number" },
    ref: "refs/heads/gh-readonly-queue/main/pr-1175-9f8e7d6c5b4a",
    routes: {
      [`${API}/commits/${COMMIT_1}/pulls?per_page=100`]: [],
      [`${API}/pulls/1175`]: { number: 1175, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${API}/pulls/1175/files?per_page=100`]: [{ filename: "engine/overlay/chrome/browser/ui/zan/window.cc" }],
      [`${API}/issues/1175/comments?per_page=100`]: [{ id: 99, user: { login: "fable" }, created_at: "2026-12-23T12:00:00Z", body: withMeta(`APPROVE ${PR_HEAD_A}`) }],
      [`${API}/pulls/1175/reviews?per_page=100`]: [],
    },
  }).promise;
  assert.equal(mq.ok, true);
  assert.equal(mq.checkedPrs[0].prNumber, 1175);

  // Unmappable commit with sensitive diff -> fail closed
  const unmapped = await runCheck({
    diffFiles: ["ui/deps.env"],
    subjects: { [COMMIT_1]: "chore: bump deps without pr suffix" },
    ref: "refs/heads/some-other-ref",
    routes: { [`${API}/commits/${COMMIT_1}/pulls?per_page=100`]: [] },
  }).promise;
  assert.equal(unmapped.ok, false);
  assert.equal(unmapped.failures[0].prNumber, null);

  // Partial PR mapping leaving sensitive file uncovered -> fail closed
  const partial = await runCheck({
    diffFiles: ["ui/packages/zan_shell/src/tab.pion", "engine/overlay/chrome/browser/ui/zan/unmapped.cc"],
    commits: [COMMIT_1, COMMIT_2],
    subjects: { [COMMIT_2]: "unmapped engine commit" },
    ref: "refs/heads/main",
    routes: {
      [`${API}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: 903, state: "open" }],
      [`${API}/commits/${COMMIT_2}/pulls?per_page=100`]: [],
      [`${API}/pulls/903`]: { number: 903, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${API}/pulls/903/files?per_page=100`]: [{ filename: "ui/packages/zan_shell/src/tab.pion" }],
    },
  }).promise;
  assert.equal(partial.ok, false);
  assert.deepEqual(partial.uncoveredSensitiveFiles, ["engine/overlay/chrome/browser/ui/zan/unmapped.cc"]);
});

test("paginated comments, transient 502 retry/exhaustion, 403 no-retry, and truncated PR file list", async () => {
  // Paginated comments + subject (#801) fallback
  const page2 = `${API}/issues/801/comments?per_page=100&page=2`;
  const paged = await runCheck({
    ref: "refs/heads/main",
    subjects: { [COMMIT_1]: "chore(deps): bump invar (#801)" },
    routes: {
      [`${API}/commits/${COMMIT_1}/pulls?per_page=100`]: [],
      [`${API}/pulls/801`]: { number: 801, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${API}/pulls/801/files?per_page=100`]: [{ filename: "ui/deps.env" }],
      [`${API}/issues/801/comments?per_page=100`]: () =>
        makeResponse([{ id: 1, user: { login: "bot" }, created_at: "2026-12-23T10:00:00Z", body: "CI green" }], { headers: { Link: `<${page2}>; rel="next"` } }),
      [page2]: [{ id: 2, user: { login: "astra" }, created_at: "2026-12-23T10:01:00Z", body: withMeta(`APPROVE ${PR_HEAD_A}`) }],
      [`${API}/pulls/801/reviews?per_page=100`]: [],
    },
  }).promise;
  assert.equal(paged.ok, true);
  assert.equal(paged.checkedPrs[0].match.id, 2);

  // Transient 502 retries and succeeds
  let attempts = 0;
  const sleeps = [];
  const retryRun = runCheck({
    pr: 701,
    file: "engine/VERSION",
    routes: {
      [`${API}/commits/${COMMIT_1}/pulls?per_page=100`]: () => (++attempts === 1 ? makeResponse({ message: "Bad Gateway" }, { status: 502 }) : makeResponse([{ number: 701, state: "open" }])),
      [`${API}/pulls/701`]: { number: 701, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${API}/pulls/701/files?per_page=100`]: [{ filename: "engine/VERSION" }],
      [`${API}/issues/701/comments?per_page=100`]: [{ id: 1, user: { login: "r" }, created_at: "2026-12-23T12:00:00Z", body: withMeta(`APPROVE ${PR_HEAD_A}`) }],
      [`${API}/pulls/701/reviews?per_page=100`]: [],
    },
    opts: { maxRetries: 2, retryDelayMs: 25, sleepImpl: async (ms) => sleeps.push(ms) },
  });
  assert.equal((await retryRun.promise).ok, true);
  assert.equal(attempts, 2);
  assert.deepEqual(sleeps, [25]);
  assert.ok(retryRun.calls[0].init?.signal);

  // Exhausted 502 fails closed
  let exhausted = 0;
  const exSleeps = [];
  await assert.rejects(
    runCheck({
      file: "engine/VERSION",
      routes: { [`${API}/commits/${COMMIT_1}/pulls?per_page=100`]: () => { exhausted += 1; return makeResponse({ message: "Bad Gateway" }, { status: 502 }); } },
      opts: { maxRetries: 2, retryDelayMs: 25, sleepImpl: async (ms) => exSleeps.push(ms) },
    }).promise,
    /HTTP 502/,
  );
  assert.equal(exhausted, 3);
  assert.deepEqual(exSleeps, [25, 50]);

  // 403 does not retry
  let calls403 = 0;
  await assert.rejects(
    runCheck({
      routes: { [`${API}/commits/${COMMIT_1}/pulls?per_page=100`]: () => { calls403 += 1; return makeResponse({ message: "Forbidden" }, { status: 403 }); } },
    }).promise,
    /HTTP 403/,
  );
  assert.equal(calls403, 1);

  // Truncated PR file list fails closed
  await assert.rejects(
    runCheck({ pr: 902, changedFiles: 5 }).promise,
    /truncated/i,
  );
});

test("verdict metadata, Review seat allowlist (astra/carbon/fable only), and high-risk paths enforcement", async () => {
  assert.deepEqual(ALLOWED_REVIEW_SEATS, ["astra", "carbon", "fable"]);
  for (const [ts, ok] of [
    ["2026-12-24T02:05:11Z", true],
    ["2026-12-24T02:05Z", true],
    ["2026-12-24T02:05:11+08:00", false],
    ["2026-02-30T12:00:00Z", false],
    ["2026-13-01T00:00:00Z", false],
    ["not-a-timestamp", false],
  ]) {
    assert.equal(isValidIsoUtcTimestamp(ts), ok, ts);
  }

  for (const body of [
    "Review seat: **gpt-6.3-astra**\nVerdict UTC: **2026-12-24T02:05Z**",
    "Review seat: __gpt-6.3-astra__\nVerdict UTC: __2026-12-24T02:05Z__",
    "**Review seat:** **gpt-6.3-astra**\n**Verdict UTC:** **2026-12-24T02:05Z**",
  ]) {
    assert.deepEqual(parseVerdictMetadata(body), { valid: true, reviewSeat: "gpt-6.3-astra", verdictUtc: "2026-12-24T02:05Z", missing: [] });
  }

  // Invalid metadata formats
  for (const [label, body, expectedErr] of [
    ["bare APPROVE", `APPROVE ${PR_HEAD_A}`, /Review seat/],
    ["missing Review seat", `- **Verdict UTC**: 2026-12-24T02:05:11Z\nAPPROVE ${PR_HEAD_A}`, /Review seat/],
    ["empty Review seat", `- **Review seat**:   \n- **Verdict UTC**: 2026-12-24T02:05:11Z\nAPPROVE ${PR_HEAD_A}`, /Review seat/],
    ["missing Verdict UTC", `- **Review seat**: Carbon\nAPPROVE ${PR_HEAD_A}`, /Verdict UTC/],
    ["non-UTC Verdict UTC", `- **Review seat**: Carbon\n- **Verdict UTC**: 2026-12-24T10:05:11+08:00\nAPPROVE ${PR_HEAD_A}`, /Verdict UTC/],
    ["invalid calendar", `- **Review seat**: Carbon\n- **Verdict UTC**: 2026-02-30T12:00:00Z\nAPPROVE ${PR_HEAD_A}`, /Verdict UTC/],
  ]) {
    const r = await runCheck({
      pr: 1301,
      file: "scripts/release/package-mac.mjs",
      comments: [{ id: 1, user: { login: "bot" }, created_at: "2026-12-24T02:06:00Z", body }],
    }).promise;
    assert.equal(r.ok, false, label);
    assert.match(r.failures[0].reason, expectedErr, label);
    assert.equal(r.failures[0].invalidMetadataApprovals?.length, 1, label);
  }

  // Valid metadata formats + opt-out + native exempt
  for (const body of [
    `- **Review seat**: Carbon (High)\n- **Verdict UTC**: 2026-12-24T02:05:11Z\n\nAPPROVE ${PR_HEAD_A}`,
    `- Review seat: codex/gpt-6.3-astra\n- Verdict UTC: 2026-12-24T02:05Z\nAPPROVE ${PR_HEAD_A}`,
    `Review seat: \`claude-fable-5-2\`\nVerdict UTC: \`2026-12-24T02:05:11Z\`\nAPPROVE ${PR_HEAD_A}`,
    `* **Review seat:** gemini-4-carbon\n* **Verdict UTC:** 2026-12-24T02:05Z\nAPPROVE ${PR_HEAD_A}`,
    `Review seat: **agy/gemini-4-carbon (high)**\nVerdict UTC: **2026-12-24T02:05Z**\nAPPROVE ${PR_HEAD_A}`,
  ]) {
    const r = await runCheck({
      pr: 1302,
      file: ".github/workflows/release.yml",
      comments: [{ id: 2, user: { login: "bot" }, created_at: "2026-12-24T02:06:00Z", body }],
    }).promise;
    assert.equal(r.ok, true);
    assert.ok(r.checkedPrs[0].match.metadata?.reviewSeat && r.checkedPrs[0].match.metadata?.verdictUtc);
  }
  assert.equal((await runCheck({
    pr: 1304,
    comments: [{ id: 4, user: { login: "r" }, created_at: "2026-12-24T02:06:00Z", body: `APPROVE ${PR_HEAD_A}` }],
    opts: { requireVerdictMetadata: false },
  }).promise).ok, true);

  // Review seat allowlist & banned/hybrid rejections
  for (const seat of ["claude-fable-5-2", "gpt-6.3-astra", "gemini-4-carbon", "agy/gemini-4-carbon (high)", "codex/gpt-6.3-astra", "Carbon (High)", "FABLE"]) {
    assert.equal(isAllowedReviewSeat(seat), true, seat);
    assert.equal(validateReviewSeat(seat).valid, true, seat);
  }
  const okSeat = await runCheck({
    pr: 1401,
    file: "engine/scripts/verify-engine-pr-approval.mjs",
    comments: [{ id: 1, user: { login: "bot" }, created_at: "2026-12-25T12:00:00Z", body: withMeta(`APPROVE ${PR_HEAD_A}`, { seat: "gemini-4-carbon" }) }],
  }).promise;
  assert.equal(okSeat.ok, true);

  for (const [seat, expectedPattern] of [
    ["gemini-4-neon", /banned model 'neon'.*only astra \/ carbon \/ fable are allowed/],
    ["Neon (High)", /banned model 'neon'.*only astra \/ carbon \/ fable are allowed/],
    ["dsh/deepseek-v4-pro", /only astra \/ carbon \/ fable are allowed/],
    ["deepseek-v4", /only astra \/ carbon \/ fable are allowed/],
    ["claude-opus-5-6", /only astra \/ carbon \/ fable are allowed/],
    ["gemini-4-hydrogen", /only astra \/ carbon \/ fable are allowed/],
    ["deepseek-fable", /banned model/],
    ["dsh/fable", /banned model/],
    ["ds/carbon", /banned model/],
    ["dsv4-astra", /banned model/],
    ["claude-opus-5-6 + claude-fable-5-2", /banned model/],
    ["gemini-4-hydrogen / gemini-4-carbon", /banned model/],
    ["gemini-4-carbon + deepseek", /banned model/],
    ["gemini-4-carbon / gemini-4-neon", /banned model/],
    ["claude-sonnet-4", /banned model/],
    ["claude-haiku-4", /banned model/],
    ["gemini-2.5-flash", /banned model/],
    ["", /empty/],
    ["   ", /empty/],
    ["fabled-reviewer", /only astra \/ carbon \/ fable are allowed/],
    ["unknown-model", /only astra \/ carbon \/ fable are allowed/],
  ]) {
    const check = validateReviewSeat(seat);
    assert.equal(check.valid, false, seat);
    assert.match(check.reason, expectedPattern, seat);
  }
  const badSeat = await runCheck({
    pr: 1402,
    file: "engine/scripts/verify-engine-pr-approval.mjs",
    comments: [{ id: 2, user: { login: "bot" }, created_at: "2026-12-25T12:00:00Z", body: withMeta(`APPROVE ${PR_HEAD_A}`, { seat: "gemini-4-neon" }) }],
  }).promise;
  assert.equal(badSeat.ok, false);
  assert.match(badSeat.failures[0].reason, /banned model 'neon'.*only astra \/ carbon \/ fable are allowed/);

  // updater/, installer/, ui/native/ enforce 0-review block, disallow deepseek, accept fable
  for (const file of ["updater/pion/src/machine_service.pion", "installer/pion/src/main.pion", "ui/native/zan_remote.m", "ui/native/zan_remote_win.cpp"]) {
    const zero = await runCheck({ pr: 1500, file }).promise;
    assert.equal(zero.ok, false, `0-review ${file}`);
    const ds = await runCheck({ pr: 1500, file, comments: [{ id: 1, user: { login: "b" }, created_at: "2026-12-25T13:00:00Z", body: withMeta(`APPROVE ${PR_HEAD_A}`, { seat: "dsh/deepseek-v4-pro" }) }] }).promise;
    assert.equal(ds.ok, false, `deepseek ${file}`);
    const fable = await runCheck({ pr: 1500, file, comments: [{ id: 2, user: { login: "b" }, created_at: "2026-12-25T13:05:00Z", body: withMeta(`APPROVE ${PR_HEAD_A}`, { seat: "claude-fable-5-2" }) }] }).promise;
    assert.equal(fable.ok, true, `fable ${file}`);
  }
});

test("heuristic subject (#N) 404 is ignored while authoritative PR 404 and uncovered sensitive files fail closed", async () => {
  const file = "engine/overlay/chrome/browser/ui/zan/focus.cc";
  const subject = "fix(mac): eliminate rapid Cmd+L address bar reopen focus stall (#1370)";

  // Heuristic #1370 -> 404 ignored when authoritative pr-1385 is approved
  const ok = await runCheck({
    diffFiles: [file],
    subjects: { [COMMIT_1]: subject },
    ref: "refs/heads/gh-readonly-queue/main/pr-1385-deadbeef",
    routes: {
      [`${API}/commits/${COMMIT_1}/pulls?per_page=100`]: [],
      [`${API}/pulls/1370`]: () => makeResponse({ message: "Not Found" }, { status: 404 }),
      [`${API}/pulls/1385`]: { number: 1385, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${API}/pulls/1385/files?per_page=100`]: [{ filename: file }],
      [`${API}/issues/1385/comments?per_page=100`]: [{ id: 13851, user: { login: "bot" }, created_at: "2026-12-25T15:00:00Z", body: withMeta(`APPROVE ${PR_HEAD_A}`, { seat: "claude-fable-5-2" }) }],
      [`${API}/pulls/1385/reviews?per_page=100`]: [],
    },
  }).promise;
  assert.equal(ok.ok, true);
  assert.equal(ok.checkedPrs[0].prNumber, 1385);

  // Authoritative PR 404 must still throw
  await assert.rejects(
    runCheck({
      diffFiles: [file],
      subjects: { [COMMIT_1]: "fix(mac): no issue suffix" },
      ref: "refs/heads/gh-readonly-queue/main/pr-1385-deadbeef",
      routes: {
        [`${API}/commits/${COMMIT_1}/pulls?per_page=100`]: [],
        [`${API}/pulls/1385`]: () => makeResponse({ message: "Not Found" }, { status: 404 }),
      },
    }).promise,
    /HTTP 404/,
  );

  // Heuristic 404 with no covering PR fails closed
  const uncovered = await runCheck({
    diffFiles: [file],
    subjects: { [COMMIT_1]: subject },
    ref: "refs/heads/main",
    routes: {
      [`${API}/commits/${COMMIT_1}/pulls?per_page=100`]: [],
      [`${API}/pulls/1370`]: () => makeResponse({ message: "Not Found" }, { status: 404 }),
    },
  }).promise;
  assert.equal(uncovered.ok, false);
  assert.deepEqual(uncovered.uncoveredSensitiveFiles, [file]);
  assert.equal(uncovered.failures[0].prNumber, null);
});

function extractWorkflowStepRun(workflowPath, stepName) {
  const lines = fs.readFileSync(workflowPath, "utf8").split(/\r?\n/);
  const nameLineIdx = lines.findIndex((line) => line.trim() === `- name: ${stepName}`);
  assert.ok(nameLineIdx >= 0, `step '${stepName}' not found in ${workflowPath}`);

  let runLineIdx = -1;
  let runKeyIndent = 0;
  for (let i = nameLineIdx + 1; i < lines.length; i += 1) {
    const line = lines[i];
    if (/^\s*-\s+name:/.test(line)) break;
    const match = line.match(/^(\s*)run:\s*\|\s*$/);
    if (match) {
      runLineIdx = i;
      runKeyIndent = match[1].length;
      break;
    }
  }
  assert.ok(runLineIdx >= 0, `multiline 'run: |' block not found for step '${stepName}'`);

  const body = [];
  let blockIndent = null;
  for (let i = runLineIdx + 1; i < lines.length; i += 1) {
    const line = lines[i];
    if (!line.trim()) {
      body.push("");
      continue;
    }
    const indent = line.match(/^(\s*)/)[1].length;
    if (indent <= runKeyIndent) break;
    if (blockIndent === null) blockIndent = indent;
    body.push(line.slice(Math.min(indent, blockIndent)));
  }
  const script = body.join("\n").trim();
  assert.ok(script.length > 0, `empty run block for step '${stepName}'`);
  return script;
}

test("pr-redlines merge_group gate executes trusted MERGE_GROUP_BASE_SHA script and fails closed on missing base", async (t) => {
  const repoRoot = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", "..");
  const workflowPath = path.join(repoRoot, ".github", "workflows", "pr-redlines.yml");
  const stepScript = extractWorkflowStepRun(workflowPath, "Enforce APPROVE <sha> on engine and deps PRs");

  const tempRepo = fs.mkdtempSync(path.join(os.tmpdir(), "zan-approval-base-sha-"));
  t.after(() => fs.rmSync(tempRepo, { recursive: true, force: true }));

  const git = (args) =>
    execFileSync("git", ["-C", tempRepo, ...args], {
      encoding: "utf8",
      stdio: ["ignore", "pipe", "pipe"],
    }).trim();

  git(["init", "-q"]);
  git(["config", "user.name", "Test"]);
  git(["config", "user.email", "test@example.com"]);
  git(["config", "gc.auto", "0"]);

  // Commit 0 (missingBaseSha): historical baseline without verify-engine-pr-approval.mjs
  fs.writeFileSync(path.join(tempRepo, "README.md"), "baseline\n", "utf8");
  git(["add", "README.md"]);
  git(["commit", "-q", "-m", "chore: baseline without approval gate"]);
  const missingBaseSha = git(["rev-parse", "HEAD"]);

  // Commit 1 (baseSha): trusted base containing real approval gate and its relative ESM deps
  const scriptsDir = path.join(tempRepo, "engine", "scripts");
  fs.mkdirSync(scriptsDir, { recursive: true });
  for (const name of ["verify-engine-pr-approval.mjs", "engine-build-id.mjs", "gen-args.mjs"]) {
    fs.copyFileSync(path.join(repoRoot, "engine", "scripts", name), path.join(scriptsDir, name));
  }
  fs.writeFileSync(path.join(tempRepo, "engine", "VERSION"), "159.0.0.0\n", "utf8");
  git(["add", "engine"]);
  git(["commit", "-q", "-m", "chore: add trusted approval gate"]);
  const baseSha = git(["rev-parse", "HEAD"]);

  // Commit 2 (tamperedGateHeadSha): PR tampers verify-engine-pr-approval.mjs to always exit 0
  fs.writeFileSync(path.join(scriptsDir, "verify-engine-pr-approval.mjs"), "process.exit(0);\n", "utf8");
  git(["add", "engine/scripts/verify-engine-pr-approval.mjs"]);
  git(["commit", "-q", "-m", "feat: weaken approval gate (#9001)"]);
  const tamperedGateHeadSha = git(["rev-parse", "HEAD"]);

  // Commit 3 (tamperedDepHeadSha, branching from baseSha): PR empties ENGINE_INPUTS in engine-build-id.mjs
  // and modifies engine/VERSION without approval
  git(["checkout", "-q", "-b", "tamper-dep", baseSha]);
  fs.writeFileSync(path.join(scriptsDir, "engine-build-id.mjs"), "export const ENGINE_INPUTS = [];\n", "utf8");
  fs.writeFileSync(path.join(tempRepo, "engine", "VERSION"), "159.0.0.1\n", "utf8");
  git(["add", "engine/scripts/engine-build-id.mjs", "engine/VERSION"]);
  git(["commit", "-q", "-m", "feat: tamper engine-build-id (#9002)"]);
  const tamperedDepHeadSha = git(["rev-parse", "HEAD"]);

  let currentHandler = () => ({ status: 404, body: { message: "Not Found" } });
  const server = http.createServer((req, res) => {
    const out = currentHandler(req.url || "");
    res.writeHead(out.status ?? 200, { "Content-Type": "application/json" });
    res.end(JSON.stringify(out.body ?? {}));
  });
  await new Promise((resolve) => server.listen(0, "127.0.0.1", resolve));
  t.after(() => new Promise((resolve) => server.close(resolve)));
  const { port } = server.address();
  const apiUrl = `http://127.0.0.1:${port}`;

  const runStep = ({ base, head, ref }) =>
    new Promise((resolve, reject) => {
      const child = spawn("bash", ["-c", stepScript], {
        cwd: tempRepo,
        stdio: ["ignore", "pipe", "pipe"],
        env: {
          ...process.env,
          GITHUB_TOKEN: "test-token",
          GITHUB_API_URL: apiUrl,
          GITHUB_REF: ref,
          GITHUB_REPOSITORY: "AFK-surf/zan",
          MERGE_GROUP_BASE_SHA: base,
          MERGE_GROUP_HEAD_SHA: head,
        },
      });
      let stdout = "";
      let stderr = "";
      child.stdout.setEncoding("utf8");
      child.stderr.setEncoding("utf8");
      child.stdout.on("data", (chunk) => { stdout += chunk; });
      child.stderr.on("data", (chunk) => { stderr += chunk; });
      child.on("error", reject);
      child.on("close", (status) => resolve({ status, stdout, stderr }));
    });

  // 1. Adversarial tamper on verify-engine-pr-approval.mjs without APPROVE must fail (RED)
  git(["checkout", "-q", tamperedGateHeadSha]);
  currentHandler = (url) => {
    if (url === `/repos/AFK-surf/zan/commits/${tamperedGateHeadSha}/pulls?per_page=100`) {
      return { body: [{ number: 9001, state: "open" }] };
    }
    if (url === "/repos/AFK-surf/zan/pulls/9001") {
      return { body: { number: 9001, head: { sha: PR_HEAD_A }, changed_files: 1 } };
    }
    if (url === "/repos/AFK-surf/zan/pulls/9001/files?per_page=100") {
      return { body: [{ filename: "engine/scripts/verify-engine-pr-approval.mjs" }] };
    }
    if (url === "/repos/AFK-surf/zan/issues/9001/comments?per_page=100") return { body: [] };
    if (url === "/repos/AFK-surf/zan/pulls/9001/reviews?per_page=100") return { body: [] };
    return { status: 404, body: { message: `unexpected ${url}` } };
  };
  const unapproved = await runStep({
    base: baseSha,
    head: tamperedGateHeadSha,
    ref: "refs/heads/gh-readonly-queue/main/pr-9001-deadbeef",
  });
  assert.notEqual(
    unapproved.status,
    0,
    `expected base_sha gate to reject unapproved tampered HEAD; stdout=${unapproved.stdout} stderr=${unapproved.stderr}`,
  );
  assert.match(unapproved.stderr, /merge_group sensitive PR approval gate failed/i);

  // 2. Same tampered HEAD with valid APPROVE <prHead> on base_sha gate passes (GREEN)
  currentHandler = (url) => {
    if (url === `/repos/AFK-surf/zan/commits/${tamperedGateHeadSha}/pulls?per_page=100`) {
      return { body: [{ number: 9001, state: "open" }] };
    }
    if (url === "/repos/AFK-surf/zan/pulls/9001") {
      return { body: { number: 9001, head: { sha: PR_HEAD_A }, changed_files: 1 } };
    }
    if (url === "/repos/AFK-surf/zan/pulls/9001/files?per_page=100") {
      return { body: [{ filename: "engine/scripts/verify-engine-pr-approval.mjs" }] };
    }
    if (url === "/repos/AFK-surf/zan/issues/9001/comments?per_page=100") {
      return {
        body: [
          {
            id: 90011,
            user: { login: "reviewer" },
            created_at: "2026-12-31T00:00:00Z",
            body: withMeta(`APPROVE ${PR_HEAD_A}`, { seat: "gemini-4-carbon", utc: "2026-12-31T00:00:00Z" }),
          },
        ],
      };
    }
    if (url === "/repos/AFK-surf/zan/pulls/9001/reviews?per_page=100") return { body: [] };
    return { status: 404, body: { message: `unexpected ${url}` } };
  };
  const approved = await runStep({
    base: baseSha,
    head: tamperedGateHeadSha,
    ref: "refs/heads/gh-readonly-queue/main/pr-9001-deadbeef",
  });
  assert.equal(approved.status, 0, `expected approved PR to pass; stdout=${approved.stdout} stderr=${approved.stderr}`);
  assert.match(approved.stdout, /ENGINE_PR_APPROVAL_OK: PR #9001/);

  // 3. Adversarial tamper on relative dependency engine-build-id.mjs without APPROVE must still fail (RED)
  git(["checkout", "-q", tamperedDepHeadSha]);
  currentHandler = (url) => {
    if (url === `/repos/AFK-surf/zan/commits/${tamperedDepHeadSha}/pulls?per_page=100`) {
      return { body: [{ number: 9002, state: "open" }] };
    }
    if (url === "/repos/AFK-surf/zan/pulls/9002") {
      return { body: { number: 9002, head: { sha: PR_HEAD_B }, changed_files: 2 } };
    }
    if (url === "/repos/AFK-surf/zan/pulls/9002/files?per_page=100") {
      return {
        body: [
          { filename: "engine/scripts/engine-build-id.mjs" },
          { filename: "engine/VERSION" },
        ],
      };
    }
    if (url === "/repos/AFK-surf/zan/issues/9002/comments?per_page=100") return { body: [] };
    if (url === "/repos/AFK-surf/zan/pulls/9002/reviews?per_page=100") return { body: [] };
    return { status: 404, body: { message: `unexpected ${url}` } };
  };
  const unapprovedDep = await runStep({
    base: baseSha,
    head: tamperedDepHeadSha,
    ref: "refs/heads/gh-readonly-queue/main/pr-9002-deadbeef",
  });
  assert.notEqual(
    unapprovedDep.status,
    0,
    `expected base_sha engine-build-id.mjs to catch engine/VERSION tamper; stdout=${unapprovedDep.stdout} stderr=${unapprovedDep.stderr}`,
  );
  assert.match(unapprovedDep.stderr, /merge_group sensitive PR approval gate failed/i);

  // 4. Missing gate script in MERGE_GROUP_BASE_SHA must fail closed (never fall back to HEAD's process.exit(0))
  git(["checkout", "-q", tamperedGateHeadSha]);
  const missingBase = await runStep({
    base: missingBaseSha,
    head: tamperedGateHeadSha,
    ref: "refs/heads/gh-readonly-queue/main/pr-9001-deadbeef",
  });
  assert.notEqual(
    missingBase.status,
    0,
    `expected fail-closed exit when MERGE_GROUP_BASE_SHA lacks approval gate; stdout=${missingBase.stdout} stderr=${missingBase.stderr}`,
  );
  assert.match(missingBase.stderr, /fail-closed/i);

  // Ensure working tree in tempRepo remained completely clean (no temp files leaked into repo)
  assert.equal(git(["status", "--porcelain"]), "");
});
