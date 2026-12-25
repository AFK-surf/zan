import test from "node:test";
import assert from "node:assert/strict";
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

const BASE_SHA = "1111111111111111111111111111111111111111";
const HEAD_SHA = "2222222222222222222222222222222222222222";
const PR_HEAD_A = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
const PR_HEAD_B = "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
const OLD_SHA = "cccccccccccccccccccccccccccccccccccccccc";
const COMMIT_1 = "3333333333333333333333333333333333333333";
const COMMIT_2 = "4444444444444444444444444444444444444444";

const NOOP_SLEEP = async () => {};

function withMeta(verdictBody, { seat = "Neon (High)", utc = "2026-12-24T02:05:11Z" } = {}) {
  return `- **Review seat**: ${seat}\n- **Verdict UTC**: ${utc}\n\n${verdictBody}`;
}

function makeResponse(body, { status = 200, headers = {} } = {}) {
  const headerMap = new Map(Object.entries(headers).map(([k, v]) => [k.toLowerCase(), v]));
  return {
    ok: status >= 200 && status < 300,
    status,
    headers: {
      get(name) {
        return headerMap.get(String(name).toLowerCase()) ?? null;
      },
    },
    async json() {
      if (typeof body === "string") return JSON.parse(body);
      return body;
    },
    async text() {
      return typeof body === "string" ? body : JSON.stringify(body);
    },
  };
}

function createFakeGit({ diffFiles = [], commits = [], subjects = {} } = {}) {
  return (_repo, args) => {
    if (args[0] === "diff") {
      return diffFiles.length ? `${diffFiles.join("\0")}\0` : "";
    }
    if (args[0] === "rev-list") {
      return commits.length ? `${commits.join("\n")}\n` : "";
    }
    if (args[0] === "show" && args[1] === "-s") {
      const sha = args[3];
      return `${subjects[sha] || ""}\n`;
    }
    throw new Error(`unexpected git args: ${args.join(" ")}`);
  };
}

function createRouterFetch(routes) {
  const calls = [];
  const fetchImpl = async (url, init) => {
    calls.push({ url, init });
    const handler = routes[url];
    if (!handler) {
      throw new Error(`unexpected fetch URL: ${url}`);
    }
    return typeof handler === "function" ? handler(url, init) : makeResponse(handler);
  };
  return { fetchImpl, calls };
}

test("SENSITIVE_PATHS imports ENGINE_INPUTS SSOT plus expanded EXTRA_SENSITIVE_PATHS without touching ENGINE_INPUTS", () => {
  for (const input of ENGINE_INPUTS) {
    assert.ok(SENSITIVE_PATHS.includes(input), `missing ENGINE_INPUTS entry ${input}`);
  }
  const expectedExtra = [
    "ui/deps.env",
    "installer/deps.env",
    ".github/workflows",
    "scripts/release",
    "ui/scripts/real_browser",
    "updater",
    "installer",
    "ui/native",
    "engine/scripts/verify-engine-pr-approval.mjs",
  ];
  assert.deepEqual(EXTRA_SENSITIVE_PATHS, expectedExtra);
  for (const p of expectedExtra) {
    assert.ok(SENSITIVE_PATHS.includes(p), `missing EXTRA_SENSITIVE_PATHS entry ${p}`);
    assert.equal(ENGINE_INPUTS.includes(p), false, `ENGINE_INPUTS must NOT include ${p}`);
  }
  assert.equal(isSensitivePath("engine/overlay/chrome/browser/ui/zan/foo.cc"), true);
  assert.equal(isSensitivePath("ui/deps.env"), true);
  assert.equal(isSensitivePath("installer/deps.env"), true);
  assert.equal(isSensitivePath(".github/workflows/pr-redlines.yml"), true);
  assert.equal(isSensitivePath("scripts/release/package-mac.mjs"), true);
  assert.equal(isSensitivePath("ui/scripts/real_browser/run.py"), true);
  assert.equal(isSensitivePath("updater/pion/src/machine_service.pion"), true);
  assert.equal(isSensitivePath("installer/pion/src/main.pion"), true);
  assert.equal(isSensitivePath("ui/native/zan_remote.m"), true);
  assert.equal(isSensitivePath("ui/native/zan_remote_win.cpp"), true);
  assert.equal(isSensitivePath("engine/scripts/verify-engine-pr-approval.mjs"), true);
  assert.equal(isSensitivePath("updater_notes.md"), false);
  assert.equal(isSensitivePath("installer-docs/foo.md"), false);
  assert.equal(isSensitivePath("ui/native_extra/foo.c"), false);
  assert.equal(isSensitivePath("ui/packages/zan_shell/src/sidebar.pion"), false);
  assert.equal(isSensitivePath("ui/packages/zan_shell/src/foo.pion"), false);
  assert.equal(isSensitivePath("docs/foo.md"), false);
});

test("1. non-sensitive changes pass with zero network calls", async () => {
  let fetchCount = 0;
  const result = await verifyEnginePrApproval({
    repo: "/fake/repo",
    base: BASE_SHA,
    head: HEAD_SHA,
    ref: "refs/heads/gh-readonly-queue/main/pr-100-abcdef12",
    githubRepo: "AFK-surf/zan",
    token: "",
    gitImpl: createFakeGit({
      diffFiles: ["ui/packages/zan_shell/src/sidebar.pion", "docs/README.md"],
    }),
    fetchImpl: async () => {
      fetchCount += 1;
      throw new Error("should not call fetch");
    },
    sleepImpl: NOOP_SLEEP,
  });

  assert.equal(result.ok, true);
  assert.equal(result.skipped, true);
  assert.equal(fetchCount, 0);
});

test("2. engine/overlay and ui/deps.env PRs pass with line-anchored APPROVE <40-hex> comment (upper/lowercase/backticks)", async () => {
  const api = "https://api.github.com/repos/AFK-surf/zan";
  for (const [label, filePath, approveLine] of [
    ["engine/overlay uppercase", "engine/overlay/chrome/browser/ui/zan/test.cc", withMeta(`APPROVE ${PR_HEAD_A.toUpperCase()}`)],
    ["ui/deps.env lowercase", "ui/deps.env", withMeta(`Looks great!\n  approve ${PR_HEAD_A.toLowerCase()}  `)],
    ["whole-line backticks", "ui/deps.env", withMeta(`Review complete.\n\`APPROVE ${PR_HEAD_A}\``)],
  ]) {
    const { fetchImpl } = createRouterFetch({
      [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: 501, state: "open" }],
      [`${api}/pulls/501`]: { number: 501, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${api}/pulls/501/files?per_page=100`]: [{ filename: filePath }],
      [`${api}/issues/501/comments?per_page=100`]: [
        { id: 10, user: { login: "reviewer" }, created_at: "2026-12-23T10:00:00Z", body: approveLine },
      ],
      [`${api}/pulls/501/reviews?per_page=100`]: [],
    });

    const result = await verifyEnginePrApproval({
      repo: "/fake/repo",
      base: BASE_SHA,
      head: HEAD_SHA,
      ref: "refs/heads/gh-readonly-queue/main/pr-501-deadbeef",
      githubRepo: "AFK-surf/zan",
      token: "test-token",
      gitImpl: createFakeGit({
        diffFiles: [filePath],
        commits: [COMMIT_1],
      }),
      fetchImpl,
      sleepImpl: NOOP_SLEEP,
    });

    assert.equal(result.ok, true, label);
    assert.equal(result.checkedPrs.length, 1, label);
    assert.equal(result.checkedPrs[0].prNumber, 501, label);
    assert.equal(result.checkedPrs[0].match.source, "issue_comment", label);
  }
});

test("3. PR review body APPROVE <40-hex> and GitHub native APPROVED review both pass", async () => {
  const api = "https://api.github.com/repos/AFK-surf/zan";
  for (const [label, reviews, expectedSource] of [
    [
      "review body verdict",
      [
        {
          id: 22,
          user: { login: "fable-reviewer" },
          state: "COMMENTED",
          submitted_at: "2026-12-23T10:05:00Z",
          body: withMeta(`Checked diff.\nAPPROVE ${PR_HEAD_A}`),
        },
      ],
      "pull_request_review",
    ],
    [
      "native GitHub APPROVED review on head.sha",
      [
        {
          id: 23,
          user: { login: "human-maintainer" },
          state: "APPROVED",
          commit_id: PR_HEAD_A,
          submitted_at: "2026-12-23T10:05:00Z",
          body: "LGTM",
        },
      ],
      "github_review_approved",
    ],
  ]) {
    const { fetchImpl } = createRouterFetch({
      [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: 502, state: "open" }],
      [`${api}/pulls/502`]: { number: 502, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${api}/pulls/502/files?per_page=100`]: [{ filename: "engine/patches/manifest.json" }],
      [`${api}/issues/502/comments?per_page=100`]: [],
      [`${api}/pulls/502/reviews?per_page=100`]: reviews,
    });

    const result = await verifyEnginePrApproval({
      repo: "/fake/repo",
      base: BASE_SHA,
      head: HEAD_SHA,
      ref: "refs/heads/gh-readonly-queue/main/pr-502-deadbeef",
      githubRepo: "AFK-surf/zan",
      token: "test-token",
      gitImpl: createFakeGit({
        diffFiles: ["engine/patches/manifest.json"],
        commits: [COMMIT_1],
      }),
      fetchImpl,
      sleepImpl: NOOP_SLEEP,
    });

    assert.equal(result.ok, true, label);
    assert.equal(result.checkedPrs[0].match.source, expectedSource, label);
  }
});

test("4. zero comments, plain LGTM, and non-line-anchored APPROVE mentions are rejected", async () => {
  const api = "https://api.github.com/repos/AFK-surf/zan";
  const cases = [
    ["no comments", []],
    ["plain LGTM", [{ id: 1, user: { login: "someone" }, created_at: "2026-12-23T10:00:00Z", body: "LGTM! Ship it." }]],
    ["Cannot APPROVE", [{ id: 2, user: { login: "reviewer" }, created_at: "2026-12-23T10:00:00Z", body: `Cannot APPROVE ${PR_HEAD_A}` }]],
    [
      "prose template mention",
      [
        {
          id: 3,
          user: { login: "bot" },
          created_at: "2026-12-23T10:00:00Z",
          body: `请回复 APPROVE ${PR_HEAD_A} 或 REQUEST_CHANGES ${PR_HEAD_A}`,
        },
      ],
    ],
    [
      "quoted markdown line",
      [{ id: 4, user: { login: "reviewer" }, created_at: "2026-12-23T10:00:00Z", body: `> APPROVE ${PR_HEAD_A}` }],
    ],
  ];

  assert.deepEqual(parseVerdictLines(`Cannot APPROVE ${PR_HEAD_A}`), []);
  assert.deepEqual(parseVerdictLines(`请回复 APPROVE ${PR_HEAD_A} 或 REQUEST_CHANGES ${PR_HEAD_A}`), []);

  for (const [label, comments] of cases) {
    const { fetchImpl } = createRouterFetch({
      [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: 503, state: "open" }],
      [`${api}/pulls/503`]: { number: 503, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${api}/pulls/503/files?per_page=100`]: [{ filename: "engine/VERSION" }],
      [`${api}/issues/503/comments?per_page=100`]: comments,
      [`${api}/pulls/503/reviews?per_page=100`]: [],
    });

    const result = await verifyEnginePrApproval({
      repo: "/fake/repo",
      base: BASE_SHA,
      head: HEAD_SHA,
      ref: "refs/heads/gh-readonly-queue/main/pr-503-deadbeef",
      githubRepo: "AFK-surf/zan",
      token: "test-token",
      gitImpl: createFakeGit({
        diffFiles: ["engine/VERSION"],
        commits: [COMMIT_1],
      }),
      fetchImpl,
      sleepImpl: NOOP_SLEEP,
    });

    assert.equal(result.ok, false, label);
    assert.equal(result.failures.length, 1, label);
    assert.equal(result.failures[0].prNumber, 503, label);
    assert.equal(result.failures[0].headSha, PR_HEAD_A, label);
    assert.deepEqual(result.failures[0].staleApproveShas, [], label);
  }
});

test("5. stale APPROVE <old_sha> (comment or native APPROVED) after force-push is rejected", async () => {
  const api = "https://api.github.com/repos/AFK-surf/zan";
  for (const [label, comments, reviews] of [
    [
      "stale comment APPROVE",
      [{ id: 3, user: { login: "reviewer" }, created_at: "2026-12-23T10:00:00Z", body: withMeta(`APPROVE ${OLD_SHA}`) }],
      [],
    ],
    [
      "stale native APPROVED review",
      [],
      [{ id: 4, user: { login: "maintainer" }, state: "APPROVED", commit_id: OLD_SHA, submitted_at: "2026-12-23T10:00:00Z", body: "" }],
    ],
  ]) {
    const { fetchImpl } = createRouterFetch({
      [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: 504, state: "open" }],
      [`${api}/pulls/504`]: { number: 504, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${api}/pulls/504/files?per_page=100`]: [{ filename: "engine/overlay/chrome/browser/ui/zan/a.cc" }],
      [`${api}/issues/504/comments?per_page=100`]: comments,
      [`${api}/pulls/504/reviews?per_page=100`]: reviews,
    });

    const result = await verifyEnginePrApproval({
      repo: "/fake/repo",
      base: BASE_SHA,
      head: HEAD_SHA,
      ref: "refs/heads/gh-readonly-queue/main/pr-504-deadbeef",
      githubRepo: "AFK-surf/zan",
      token: "test-token",
      gitImpl: createFakeGit({
        diffFiles: ["engine/overlay/chrome/browser/ui/zan/a.cc"],
        commits: [COMMIT_1],
      }),
      fetchImpl,
      sleepImpl: NOOP_SLEEP,
    });

    assert.equal(result.ok, false, label);
    assert.equal(result.failures.length, 1, label);
    assert.equal(result.failures[0].prNumber, 504, label);
    assert.equal(result.failures[0].headSha, PR_HEAD_A, label);
    assert.deepEqual(result.failures[0].staleApproveShas, [OLD_SHA], label);
  }
});

test("5b. later REQUEST_CHANGES / native CHANGES_REQUESTED vetoes earlier approval; later APPROVE supersedes earlier veto", async () => {
  const api = "https://api.github.com/repos/AFK-surf/zan";

  // 1) Comment APPROVE at 10:00, later comment REQUEST_CHANGES at 10:05 -> vetoed
  {
    const { fetchImpl } = createRouterFetch({
      [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: 510, state: "open" }],
      [`${api}/pulls/510`]: { number: 510, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${api}/pulls/510/files?per_page=100`]: [{ filename: "ui/deps.env" }],
      [`${api}/issues/510/comments?per_page=100`]: [
        { id: 1, user: { login: "r1" }, created_at: "2026-12-23T10:00:00Z", body: withMeta(`APPROVE ${PR_HEAD_A}`) },
        { id: 2, user: { login: "r2" }, created_at: "2026-12-23T10:05:00Z", body: `REQUEST_CHANGES ${PR_HEAD_A}` },
      ],
      [`${api}/pulls/510/reviews?per_page=100`]: [],
    });

    const result = await verifyEnginePrApproval({
      repo: "/fake/repo",
      base: BASE_SHA,
      head: HEAD_SHA,
      ref: "refs/heads/gh-readonly-queue/main/pr-510-deadbeef",
      githubRepo: "AFK-surf/zan",
      token: "test-token",
      gitImpl: createFakeGit({ diffFiles: ["ui/deps.env"], commits: [COMMIT_1] }),
      fetchImpl,
      sleepImpl: NOOP_SLEEP,
    });

    assert.equal(result.ok, false);
    assert.equal(result.failures[0].vetoedBy?.source, "issue_comment");
    assert.equal(result.failures[0].vetoedBy?.user, "r2");
  }

  // 2) Native APPROVED at 10:00, later native CHANGES_REQUESTED on same commit_id at 10:05 -> vetoed
  {
    const { fetchImpl } = createRouterFetch({
      [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: 511, state: "open" }],
      [`${api}/pulls/511`]: { number: 511, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${api}/pulls/511/files?per_page=100`]: [{ filename: "ui/deps.env" }],
      [`${api}/issues/511/comments?per_page=100`]: [],
      [`${api}/pulls/511/reviews?per_page=100`]: [
        { id: 1, user: { login: "m1" }, state: "APPROVED", commit_id: PR_HEAD_A, submitted_at: "2026-12-23T10:00:00Z", body: "" },
        { id: 2, user: { login: "m2" }, state: "CHANGES_REQUESTED", commit_id: PR_HEAD_A, submitted_at: "2026-12-23T10:05:00Z", body: "Needs fix" },
      ],
    });

    const result = await verifyEnginePrApproval({
      repo: "/fake/repo",
      base: BASE_SHA,
      head: HEAD_SHA,
      ref: "refs/heads/gh-readonly-queue/main/pr-511-deadbeef",
      githubRepo: "AFK-surf/zan",
      token: "test-token",
      gitImpl: createFakeGit({ diffFiles: ["ui/deps.env"], commits: [COMMIT_1] }),
      fetchImpl,
      sleepImpl: NOOP_SLEEP,
    });

    assert.equal(result.ok, false);
    assert.equal(result.failures[0].vetoedBy?.source, "github_review_changes_requested");
    assert.equal(result.failures[0].vetoedBy?.user, "m2");
  }

  // 3) REQUEST_CHANGES at 10:00, later APPROVE at 10:10 -> passes
  {
    const { fetchImpl } = createRouterFetch({
      [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: 512, state: "open" }],
      [`${api}/pulls/512`]: { number: 512, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${api}/pulls/512/files?per_page=100`]: [{ filename: "ui/deps.env" }],
      [`${api}/issues/512/comments?per_page=100`]: [
        { id: 1, user: { login: "r1" }, created_at: "2026-12-23T10:00:00Z", body: `\`REQUEST_CHANGES ${PR_HEAD_A}\`` },
        { id: 2, user: { login: "r1" }, created_at: "2026-12-23T10:10:00Z", body: withMeta(`APPROVE ${PR_HEAD_A}`) },
      ],
      [`${api}/pulls/512/reviews?per_page=100`]: [],
    });

    const result = await verifyEnginePrApproval({
      repo: "/fake/repo",
      base: BASE_SHA,
      head: HEAD_SHA,
      ref: "refs/heads/gh-readonly-queue/main/pr-512-deadbeef",
      githubRepo: "AFK-surf/zan",
      token: "test-token",
      gitImpl: createFakeGit({ diffFiles: ["ui/deps.env"], commits: [COMMIT_1] }),
      fetchImpl,
      sleepImpl: NOOP_SLEEP,
    });

    assert.equal(result.ok, true);
    assert.equal(result.checkedPrs[0].match.id, 2);
  }
});

test("6. multi-PR merge_group batch (pure UI PR + unapproved engine PR) only blocks engine PR", async () => {
  const api = "https://api.github.com/repos/AFK-surf/zan";
  const { fetchImpl, calls } = createRouterFetch({
    [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: 601, state: "open" }],
    [`${api}/commits/${COMMIT_2}/pulls?per_page=100`]: [{ number: 602, state: "open" }],
    [`${api}/pulls/601`]: { number: 601, head: { sha: PR_HEAD_A }, changed_files: 1 },
    [`${api}/pulls/601/files?per_page=100`]: [{ filename: "ui/packages/zan_shell/src/tab.pion" }],
    [`${api}/pulls/602`]: { number: 602, head: { sha: PR_HEAD_B }, changed_files: 1 },
    [`${api}/pulls/602/files?per_page=100`]: [{ filename: "engine/overlay/chrome/browser/ui/zan/b.cc" }],
    [`${api}/issues/602/comments?per_page=100`]: [],
    [`${api}/pulls/602/reviews?per_page=100`]: [],
  });

  const result = await verifyEnginePrApproval({
    repo: "/fake/repo",
    base: BASE_SHA,
    head: HEAD_SHA,
    ref: "refs/heads/gh-readonly-queue/main/pr-602-deadbeef",
    githubRepo: "AFK-surf/zan",
    token: "test-token",
    gitImpl: createFakeGit({
      diffFiles: [
        "ui/packages/zan_shell/src/tab.pion",
        "engine/overlay/chrome/browser/ui/zan/b.cc",
      ],
      commits: [COMMIT_1, COMMIT_2],
    }),
    fetchImpl,
    sleepImpl: NOOP_SLEEP,
  });

  assert.equal(result.ok, false);
  assert.deepEqual(result.skippedPrs, [601]);
  assert.equal(result.failures.length, 1);
  assert.equal(result.failures[0].prNumber, 602);
  assert.equal(calls.some((c) => c.url.includes("/issues/601/comments")), false);
  assert.equal(calls.some((c) => c.url.includes("/pulls/601/reviews")), false);
});

test("6b. real MQ topology: commits/{sha}/pulls=[] and no (#N) in subject maps solely via gh-readonly-queue ref", async () => {
  const api = "https://api.github.com/repos/AFK-surf/zan";
  const { fetchImpl } = createRouterFetch({
    [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [],
    [`${api}/pulls/1175`]: { number: 1175, head: { sha: PR_HEAD_A }, changed_files: 1 },
    [`${api}/pulls/1175/files?per_page=100`]: [{ filename: "engine/overlay/chrome/browser/ui/zan/window.cc" }],
    [`${api}/issues/1175/comments?per_page=100`]: [
      { id: 99, user: { login: "fable" }, created_at: "2026-12-23T12:00:00Z", body: withMeta(`APPROVE ${PR_HEAD_A}`) },
    ],
    [`${api}/pulls/1175/reviews?per_page=100`]: [],
  });

  const result = await verifyEnginePrApproval({
    repo: "/fake/repo",
    base: BASE_SHA,
    head: HEAD_SHA,
    ref: "refs/heads/gh-readonly-queue/main/pr-1175-9f8e7d6c5b4a",
    githubRepo: "AFK-surf/zan",
    token: "test-token",
    gitImpl: createFakeGit({
      diffFiles: ["engine/overlay/chrome/browser/ui/zan/window.cc"],
      commits: [COMMIT_1],
      subjects: { [COMMIT_1]: "fix(engine): tighten window lifecycle without pr number" },
    }),
    fetchImpl,
    sleepImpl: NOOP_SLEEP,
  });

  assert.equal(result.ok, true);
  assert.equal(result.checkedPrs.length, 1);
  assert.equal(result.checkedPrs[0].prNumber, 1175);
});

test("7a. unmappable commits with sensitive diff fail-closed", async () => {
  const api = "https://api.github.com/repos/AFK-surf/zan";
  const { fetchImpl } = createRouterFetch({
    [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [],
  });

  const result = await verifyEnginePrApproval({
    repo: "/fake/repo",
    base: BASE_SHA,
    head: HEAD_SHA,
    ref: "refs/heads/some-other-ref",
    githubRepo: "AFK-surf/zan",
    token: "test-token",
    gitImpl: createFakeGit({
      diffFiles: ["ui/deps.env"],
      commits: [COMMIT_1],
      subjects: { [COMMIT_1]: "chore: bump deps without pr suffix" },
    }),
    fetchImpl,
    sleepImpl: NOOP_SLEEP,
  });

  assert.equal(result.ok, false);
  assert.equal(result.failures.length, 1);
  assert.equal(result.failures[0].prNumber, null);
});

test("7b. transient 502 retries and succeeds; exhausted 502/500 fails closed", async () => {
  const api = "https://api.github.com/repos/AFK-surf/zan";

  // Transient 502 on attempt 1, succeeds on attempt 2
  {
    let commitPullsAttempts = 0;
    const sleeps = [];
    const { fetchImpl, calls } = createRouterFetch({
      [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: () => {
        commitPullsAttempts += 1;
        if (commitPullsAttempts === 1) {
          return makeResponse({ message: "Bad Gateway" }, { status: 502 });
        }
        return makeResponse([{ number: 701, state: "open" }]);
      },
      [`${api}/pulls/701`]: { number: 701, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${api}/pulls/701/files?per_page=100`]: [{ filename: "engine/VERSION" }],
      [`${api}/issues/701/comments?per_page=100`]: [
        { id: 1, user: { login: "reviewer" }, created_at: "2026-12-23T12:00:00Z", body: withMeta(`APPROVE ${PR_HEAD_A}`) },
      ],
      [`${api}/pulls/701/reviews?per_page=100`]: [],
    });

    const result = await verifyEnginePrApproval({
      repo: "/fake/repo",
      base: BASE_SHA,
      head: HEAD_SHA,
      ref: "refs/heads/gh-readonly-queue/main/pr-701-deadbeef",
      githubRepo: "AFK-surf/zan",
      token: "test-token",
      gitImpl: createFakeGit({ diffFiles: ["engine/VERSION"], commits: [COMMIT_1] }),
      fetchImpl,
      maxRetries: 2,
      retryDelayMs: 25,
      sleepImpl: async (ms) => {
        sleeps.push(ms);
      },
    });

    assert.equal(result.ok, true);
    assert.equal(commitPullsAttempts, 2);
    assert.deepEqual(sleeps, [25]);
    assert.ok(calls[0].init?.signal, "fetch should receive AbortSignal timeout");
  }

  // Exhausted 502 retries -> fails closed
  {
    let attempts = 0;
    const sleeps = [];
    const { fetchImpl } = createRouterFetch({
      [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: () => {
        attempts += 1;
        return makeResponse({ message: "Bad Gateway" }, { status: 502 });
      },
    });

    await assert.rejects(
      () =>
        verifyEnginePrApproval({
          repo: "/fake/repo",
          base: BASE_SHA,
          head: HEAD_SHA,
          ref: "refs/heads/gh-readonly-queue/main/pr-702-deadbeef",
          githubRepo: "AFK-surf/zan",
          token: "test-token",
          gitImpl: createFakeGit({ diffFiles: ["engine/VERSION"], commits: [COMMIT_1] }),
          fetchImpl,
          maxRetries: 2,
          retryDelayMs: 25,
          sleepImpl: async (ms) => {
            sleeps.push(ms);
          },
        }),
      /HTTP 502/,
    );
    assert.equal(attempts, 3);
    assert.deepEqual(sleeps, [25, 50]);
  }
});

test("8. paginated comments and subject/ref fallback work end-to-end", async () => {
  const api = "https://api.github.com/repos/AFK-surf/zan";
  const page2Url = `${api}/issues/801/comments?per_page=100&page=2`;
  const { fetchImpl } = createRouterFetch({
    [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [],
    [`${api}/pulls/801`]: { number: 801, head: { sha: PR_HEAD_A }, changed_files: 1 },
    [`${api}/pulls/801/files?per_page=100`]: [{ filename: "ui/deps.env" }],
    [`${api}/issues/801/comments?per_page=100`]: () =>
      makeResponse([{ id: 1, user: { login: "bot" }, created_at: "2026-12-23T10:00:00Z", body: "CI green" }], {
        headers: { Link: `<${page2Url}>; rel="next"` },
      }),
    [page2Url]: [{ id: 2, user: { login: "astra" }, created_at: "2026-12-23T10:01:00Z", body: withMeta(`APPROVE ${PR_HEAD_A}`) }],
    [`${api}/pulls/801/reviews?per_page=100`]: [],
  });

  const result = await verifyEnginePrApproval({
    repo: "/fake/repo",
    base: BASE_SHA,
    head: HEAD_SHA,
    ref: "refs/heads/main",
    githubRepo: "AFK-surf/zan",
    token: "test-token",
    gitImpl: createFakeGit({
      diffFiles: ["ui/deps.env"],
      commits: [COMMIT_1],
      subjects: { [COMMIT_1]: "chore(deps): bump invar (#801)" },
    }),
    fetchImpl,
    sleepImpl: NOOP_SLEEP,
  });

  assert.equal(result.ok, true);
  assert.equal(result.checkedPrs[0].prNumber, 801);
  assert.equal(result.checkedPrs[0].match.id, 2);
});

test("9. API 403 (no retry) and truncated PR file list fail closed", async () => {
  const api = "https://api.github.com/repos/AFK-surf/zan";
  let calls403 = 0;
  const { fetchImpl: fetch403 } = createRouterFetch({
    [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: () => {
      calls403 += 1;
      return makeResponse({ message: "Forbidden" }, { status: 403 });
    },
  });
  await assert.rejects(
    () =>
      verifyEnginePrApproval({
        repo: "/fake/repo",
        base: BASE_SHA,
        head: HEAD_SHA,
        ref: "refs/heads/gh-readonly-queue/main/pr-901-deadbeef",
        githubRepo: "AFK-surf/zan",
        token: "test-token",
        gitImpl: createFakeGit({ diffFiles: ["ui/deps.env"], commits: [COMMIT_1] }),
        fetchImpl: fetch403,
        sleepImpl: NOOP_SLEEP,
      }),
    /HTTP 403/,
  );
  assert.equal(calls403, 1);

  const { fetchImpl: fetchTrunc } = createRouterFetch({
    [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: 902, state: "open" }],
    [`${api}/pulls/902`]: { number: 902, head: { sha: PR_HEAD_A }, changed_files: 5 },
    [`${api}/pulls/902/files?per_page=100`]: [{ filename: "ui/deps.env" }],
  });
  await assert.rejects(
    () =>
      verifyEnginePrApproval({
        repo: "/fake/repo",
        base: BASE_SHA,
        head: HEAD_SHA,
        ref: "refs/heads/gh-readonly-queue/main/pr-902-deadbeef",
        githubRepo: "AFK-surf/zan",
        token: "test-token",
        gitImpl: createFakeGit({ diffFiles: ["ui/deps.env"], commits: [COMMIT_1] }),
        fetchImpl: fetchTrunc,
        sleepImpl: NOOP_SLEEP,
      }),
    /truncated/i,
  );
});

test("10. partial PR mapping leaving sensitive file uncovered fails closed", async () => {
  const api = "https://api.github.com/repos/AFK-surf/zan";
  const { fetchImpl } = createRouterFetch({
    [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: 903, state: "open" }],
    [`${api}/commits/${COMMIT_2}/pulls?per_page=100`]: [],
    [`${api}/pulls/903`]: { number: 903, head: { sha: PR_HEAD_A }, changed_files: 1 },
    [`${api}/pulls/903/files?per_page=100`]: [{ filename: "ui/packages/zan_shell/src/tab.pion" }],
  });

  const result = await verifyEnginePrApproval({
    repo: "/fake/repo",
    base: BASE_SHA,
    head: HEAD_SHA,
    ref: "refs/heads/main",
    githubRepo: "AFK-surf/zan",
    token: "test-token",
    gitImpl: createFakeGit({
      diffFiles: [
        "ui/packages/zan_shell/src/tab.pion",
        "engine/overlay/chrome/browser/ui/zan/unmapped.cc",
      ],
      commits: [COMMIT_1, COMMIT_2],
      subjects: { [COMMIT_2]: "unmapped engine commit" },
    }),
    fetchImpl,
    sleepImpl: NOOP_SLEEP,
  });

  assert.equal(result.ok, false);
  assert.deepEqual(result.uncoveredSensitiveFiles, [
    "engine/overlay/chrome/browser/ui/zan/unmapped.cc",
  ]);
});

test("11. out-of-order comments and reviews decide verdict strictly by created_at/submitted_at timestamps", async () => {
  const api = "https://api.github.com/repos/AFK-surf/zan";

  // 1) Later REQUEST_CHANGES returned BEFORE earlier APPROVE -> vetoed
  {
    const { fetchImpl } = createRouterFetch({
      [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: 1101, state: "open" }],
      [`${api}/pulls/1101`]: { number: 1101, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${api}/pulls/1101/files?per_page=100`]: [{ filename: "ui/deps.env" }],
      [`${api}/issues/1101/comments?per_page=100`]: [
        { id: 2, user: { login: "r2" }, created_at: "2026-12-23T10:05:00Z", body: `REQUEST_CHANGES ${PR_HEAD_A}` },
        { id: 1, user: { login: "r1" }, created_at: "2026-12-23T10:00:00Z", body: withMeta(`APPROVE ${PR_HEAD_A}`) },
      ],
      [`${api}/pulls/1101/reviews?per_page=100`]: [],
    });

    const result = await verifyEnginePrApproval({
      repo: "/fake/repo",
      base: BASE_SHA,
      head: HEAD_SHA,
      ref: "refs/heads/gh-readonly-queue/main/pr-1101-deadbeef",
      githubRepo: "AFK-surf/zan",
      token: "test-token",
      gitImpl: createFakeGit({ diffFiles: ["ui/deps.env"], commits: [COMMIT_1] }),
      fetchImpl,
      sleepImpl: NOOP_SLEEP,
    });

    assert.equal(result.ok, false);
    assert.equal(result.failures[0].vetoedBy?.source, "issue_comment");
    assert.equal(result.failures[0].vetoedBy?.user, "r2");
  }

  // 2) Cross-source out-of-order: earlier comment APPROVE + later native CHANGES_REQUESTED -> vetoed
  {
    const { fetchImpl } = createRouterFetch({
      [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: 1102, state: "open" }],
      [`${api}/pulls/1102`]: { number: 1102, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${api}/pulls/1102/files?per_page=100`]: [{ filename: "ui/deps.env" }],
      [`${api}/issues/1102/comments?per_page=100`]: [
        { id: 10, user: { login: "r1" }, created_at: "2026-12-23T10:00:00Z", body: withMeta(`APPROVE ${PR_HEAD_A}`) },
      ],
      [`${api}/pulls/1102/reviews?per_page=100`]: [
        { id: 20, user: { login: "m1" }, state: "CHANGES_REQUESTED", commit_id: PR_HEAD_A, submitted_at: "2026-12-23T10:02:00Z", body: "Hold" },
      ],
    });

    const result = await verifyEnginePrApproval({
      repo: "/fake/repo",
      base: BASE_SHA,
      head: HEAD_SHA,
      ref: "refs/heads/gh-readonly-queue/main/pr-1102-deadbeef",
      githubRepo: "AFK-surf/zan",
      token: "test-token",
      gitImpl: createFakeGit({ diffFiles: ["ui/deps.env"], commits: [COMMIT_1] }),
      fetchImpl,
      sleepImpl: NOOP_SLEEP,
    });

    assert.equal(result.ok, false);
    assert.equal(result.failures[0].vetoedBy?.source, "github_review_changes_requested");
    assert.equal(result.failures[0].vetoedBy?.user, "m1");
  }

  // 3) Later APPROVE returned BEFORE earlier REQUEST_CHANGES -> passes
  {
    const { fetchImpl } = createRouterFetch({
      [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: 1103, state: "open" }],
      [`${api}/pulls/1103`]: { number: 1103, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${api}/pulls/1103/files?per_page=100`]: [{ filename: "ui/deps.env" }],
      [`${api}/issues/1103/comments?per_page=100`]: [
        { id: 30, user: { login: "r2" }, created_at: "2026-12-23T10:10:00Z", body: withMeta(`APPROVE ${PR_HEAD_A}`) },
      ],
      [`${api}/pulls/1103/reviews?per_page=100`]: [
        { id: 29, user: { login: "m1" }, state: "CHANGES_REQUESTED", commit_id: PR_HEAD_A, submitted_at: "2026-12-23T10:00:00Z", body: "Earlier block" },
      ],
    });

    const result = await verifyEnginePrApproval({
      repo: "/fake/repo",
      base: BASE_SHA,
      head: HEAD_SHA,
      ref: "refs/heads/gh-readonly-queue/main/pr-1103-deadbeef",
      githubRepo: "AFK-surf/zan",
      token: "test-token",
      gitImpl: createFakeGit({ diffFiles: ["ui/deps.env"], commits: [COMMIT_1] }),
      fetchImpl,
      sleepImpl: NOOP_SLEEP,
    });

    assert.equal(result.ok, true);
    assert.equal(result.checkedPrs[0].match.source, "issue_comment");
    assert.equal(result.checkedPrs[0].match.id, 30);
  }
});

test("12. identical-timestamp APPROVE and REQUEST_CHANGES/CHANGES_REQUESTED tie fails closed regardless of order", async () => {
  const api = "https://api.github.com/repos/AFK-surf/zan";
  const sameTs = "2026-12-23T10:00:00Z";

  const cases = [
    [
      "comment APPROVE before comment REQUEST_CHANGES",
      [
        { id: 1, user: { login: "r1" }, created_at: sameTs, body: withMeta(`APPROVE ${PR_HEAD_A}`) },
        { id: 2, user: { login: "r2" }, created_at: sameTs, body: `REQUEST_CHANGES ${PR_HEAD_A}` },
      ],
      [],
      "issue_comment",
    ],
    [
      "comment REQUEST_CHANGES before comment APPROVE",
      [
        { id: 1, user: { login: "r2" }, created_at: sameTs, body: `REQUEST_CHANGES ${PR_HEAD_A}` },
        { id: 2, user: { login: "r1" }, created_at: sameTs, body: withMeta(`APPROVE ${PR_HEAD_A}`) },
      ],
      [],
      "issue_comment",
    ],
    [
      "comment APPROVE vs native CHANGES_REQUESTED at identical timestamp",
      [{ id: 1, user: { login: "r1" }, created_at: sameTs, body: withMeta(`APPROVE ${PR_HEAD_A}`) }],
      [{ id: 2, user: { login: "m1" }, state: "CHANGES_REQUESTED", commit_id: PR_HEAD_A, submitted_at: sameTs, body: "" }],
      "github_review_changes_requested",
    ],
    [
      "native APPROVED vs comment REQUEST_CHANGES at identical timestamp",
      [{ id: 1, user: { login: "r2" }, created_at: sameTs, body: `REQUEST_CHANGES ${PR_HEAD_A}` }],
      [{ id: 2, user: { login: "m1" }, state: "APPROVED", commit_id: PR_HEAD_A, submitted_at: sameTs, body: "" }],
      "issue_comment",
    ],
  ];

  for (const [label, comments, reviews, expectedSource] of cases) {
    const { fetchImpl } = createRouterFetch({
      [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: 1201, state: "open" }],
      [`${api}/pulls/1201`]: { number: 1201, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${api}/pulls/1201/files?per_page=100`]: [{ filename: "ui/deps.env" }],
      [`${api}/issues/1201/comments?per_page=100`]: comments,
      [`${api}/pulls/1201/reviews?per_page=100`]: reviews,
    });

    const result = await verifyEnginePrApproval({
      repo: "/fake/repo",
      base: BASE_SHA,
      head: HEAD_SHA,
      ref: "refs/heads/gh-readonly-queue/main/pr-1201-deadbeef",
      githubRepo: "AFK-surf/zan",
      token: "test-token",
      gitImpl: createFakeGit({ diffFiles: ["ui/deps.env"], commits: [COMMIT_1] }),
      fetchImpl,
      sleepImpl: NOOP_SLEEP,
    });

    assert.equal(result.ok, false, label);
    assert.equal(result.failures[0].vetoedBy?.source, expectedSource, label);
  }
});

test("13. comment APPROVE requires auditable Review seat and ISO-8601 UTC Verdict UTC metadata; native APPROVED is exempt", async () => {
  const api = "https://api.github.com/repos/AFK-surf/zan";

  assert.equal(isValidIsoUtcTimestamp("2026-12-24T02:05:11Z"), true);
  assert.equal(isValidIsoUtcTimestamp("2026-12-24T02:05Z"), true);
  assert.equal(isValidIsoUtcTimestamp("2026-12-24T02:05:11+08:00"), false);
  assert.equal(isValidIsoUtcTimestamp("2026-02-30T12:00:00Z"), false);
  assert.equal(isValidIsoUtcTimestamp("2026-13-01T00:00:00Z"), false);
  assert.equal(isValidIsoUtcTimestamp("not-a-timestamp"), false);

  assert.deepEqual(parseVerdictMetadata("- **Review seat**: claude-fable-5-2\n- **Verdict UTC**: `2026-12-24T02:05Z`"), {
    valid: true,
    reviewSeat: "claude-fable-5-2",
    verdictUtc: "2026-12-24T02:05Z",
    missing: [],
  });
  for (const [label, body] of [
    ["plain label + **bold** value", "Review seat: **gpt-6.3-astra**\nVerdict UTC: **2026-12-24T02:05Z**"],
    ["plain label + __bold__ value", "Review seat: __gpt-6.3-astra__\nVerdict UTC: __2026-12-24T02:05Z__"],
    ["bold label + **bold** value", "**Review seat:** **gpt-6.3-astra**\n**Verdict UTC:** **2026-12-24T02:05Z**"],
  ]) {
    assert.deepEqual(
      parseVerdictMetadata(body),
      { valid: true, reviewSeat: "gpt-6.3-astra", verdictUtc: "2026-12-24T02:05Z", missing: [] },
      label,
    );
  }

  // Negative cases: missing Review seat, empty Review seat, missing Verdict UTC, invalid Verdict UTC.
  const invalidCases = [
    ["bare APPROVE with no metadata", `APPROVE ${PR_HEAD_A}`, /Review seat/],
    ["missing Review seat", `- **Verdict UTC**: 2026-12-24T02:05:11Z\nAPPROVE ${PR_HEAD_A}`, /Review seat/],
    ["empty Review seat", `- **Review seat**:   \n- **Verdict UTC**: 2026-12-24T02:05:11Z\nAPPROVE ${PR_HEAD_A}`, /Review seat/],
    ["missing Verdict UTC", `- **Review seat**: Neon\nAPPROVE ${PR_HEAD_A}`, /Verdict UTC/],
    ["non-UTC Verdict UTC", `- **Review seat**: Neon\n- **Verdict UTC**: 2026-12-24T10:05:11+08:00\nAPPROVE ${PR_HEAD_A}`, /Verdict UTC/],
    ["invalid calendar Verdict UTC", `- **Review seat**: Neon\n- **Verdict UTC**: 2026-02-30T12:00:00Z\nAPPROVE ${PR_HEAD_A}`, /Verdict UTC/],
  ];

  for (const [label, body, expectedErr] of invalidCases) {
    const { fetchImpl } = createRouterFetch({
      [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: 1301, state: "open" }],
      [`${api}/pulls/1301`]: { number: 1301, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${api}/pulls/1301/files?per_page=100`]: [{ filename: "scripts/release/package-mac.mjs" }],
      [`${api}/issues/1301/comments?per_page=100`]: [
        { id: 1, user: { login: "bot-reviewer" }, created_at: "2026-12-24T02:06:00Z", body },
      ],
      [`${api}/pulls/1301/reviews?per_page=100`]: [],
    });

    const result = await verifyEnginePrApproval({
      repo: "/fake/repo",
      base: BASE_SHA,
      head: HEAD_SHA,
      ref: "refs/heads/gh-readonly-queue/main/pr-1301-deadbeef",
      githubRepo: "AFK-surf/zan",
      token: "test-token",
      gitImpl: createFakeGit({ diffFiles: ["scripts/release/package-mac.mjs"], commits: [COMMIT_1] }),
      fetchImpl,
      sleepImpl: NOOP_SLEEP,
    });

    assert.equal(result.ok, false, label);
    assert.match(result.failures[0].reason, expectedErr, label);
    assert.equal(result.failures[0].invalidMetadataApprovals?.length, 1, label);
  }

  // Positive cases: Markdown bold, list, plain key-value, HH:MMZ and HH:MM:SSZ, plus review body.
  const validFormats = [
    ["markdown bold list + HH:MM:SSZ", `- **Review seat**: Neon (High)\n- **Verdict UTC**: 2026-12-24T02:05:11Z\n\nAPPROVE ${PR_HEAD_A}`],
    ["plain list + HH:MMZ", `- Review seat: codex/gpt-6.3-astra\n- Verdict UTC: 2026-12-24T02:05Z\nAPPROVE ${PR_HEAD_A}`],
    ["plain lines + backticks", `Review seat: \`claude-fable-5-2\`\nVerdict UTC: \`2026-12-24T02:05:11Z\`\nAPPROVE ${PR_HEAD_A}`],
    ["colon inside bold", `* **Review seat:** gemini-4-neon\n* **Verdict UTC:** 2026-12-24T02:05Z\nAPPROVE ${PR_HEAD_A}`],
    ["plain label + bold value", `Review seat: **agy/gemini-4-neon (high)**\nVerdict UTC: **2026-12-24T02:05Z**\nAPPROVE ${PR_HEAD_A}`],
  ];

  for (const [label, body] of validFormats) {
    const { fetchImpl } = createRouterFetch({
      [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: 1302, state: "open" }],
      [`${api}/pulls/1302`]: { number: 1302, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${api}/pulls/1302/files?per_page=100`]: [{ filename: ".github/workflows/release.yml" }],
      [`${api}/issues/1302/comments?per_page=100`]: [
        { id: 2, user: { login: "bot-reviewer" }, created_at: "2026-12-24T02:06:00Z", body },
      ],
      [`${api}/pulls/1302/reviews?per_page=100`]: [],
    });

    const result = await verifyEnginePrApproval({
      repo: "/fake/repo",
      base: BASE_SHA,
      head: HEAD_SHA,
      ref: "refs/heads/gh-readonly-queue/main/pr-1302-deadbeef",
      githubRepo: "AFK-surf/zan",
      token: "test-token",
      gitImpl: createFakeGit({ diffFiles: [".github/workflows/release.yml"], commits: [COMMIT_1] }),
      fetchImpl,
      sleepImpl: NOOP_SLEEP,
    });

    assert.equal(result.ok, true, label);
    assert.ok(result.checkedPrs[0].match.metadata?.reviewSeat, label);
    assert.ok(result.checkedPrs[0].match.metadata?.verdictUtc, label);
  }

  // Native GitHub APPROVED review passes without metadata.
  {
    const { fetchImpl } = createRouterFetch({
      [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: 1303, state: "open" }],
      [`${api}/pulls/1303`]: { number: 1303, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${api}/pulls/1303/files?per_page=100`]: [{ filename: "engine/scripts/verify-engine-pr-approval.mjs" }],
      [`${api}/issues/1303/comments?per_page=100`]: [],
      [`${api}/pulls/1303/reviews?per_page=100`]: [
        { id: 3, user: { login: "human-owner" }, state: "APPROVED", commit_id: PR_HEAD_A, submitted_at: "2026-12-24T02:06:00Z", body: "" },
      ],
    });

    const result = await verifyEnginePrApproval({
      repo: "/fake/repo",
      base: BASE_SHA,
      head: HEAD_SHA,
      ref: "refs/heads/gh-readonly-queue/main/pr-1303-deadbeef",
      githubRepo: "AFK-surf/zan",
      token: "test-token",
      gitImpl: createFakeGit({ diffFiles: ["engine/scripts/verify-engine-pr-approval.mjs"], commits: [COMMIT_1] }),
      fetchImpl,
      sleepImpl: NOOP_SLEEP,
    });

    assert.equal(result.ok, true);
    assert.equal(result.checkedPrs[0].match.source, "github_review_approved");
  }

  // requireVerdictMetadata: false opt-out allows bare APPROVE <headSha> for tests.
  {
    const { fetchImpl } = createRouterFetch({
      [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: 1304, state: "open" }],
      [`${api}/pulls/1304`]: { number: 1304, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${api}/pulls/1304/files?per_page=100`]: [{ filename: "installer/deps.env" }],
      [`${api}/issues/1304/comments?per_page=100`]: [
        { id: 4, user: { login: "reviewer" }, created_at: "2026-12-24T02:06:00Z", body: `APPROVE ${PR_HEAD_A}` },
      ],
      [`${api}/pulls/1304/reviews?per_page=100`]: [],
    });

    const result = await verifyEnginePrApproval({
      repo: "/fake/repo",
      base: BASE_SHA,
      head: HEAD_SHA,
      ref: "refs/heads/gh-readonly-queue/main/pr-1304-deadbeef",
      githubRepo: "AFK-surf/zan",
      token: "test-token",
      requireVerdictMetadata: false,
      gitImpl: createFakeGit({ diffFiles: ["installer/deps.env"], commits: [COMMIT_1] }),
      fetchImpl,
      sleepImpl: NOOP_SLEEP,
    });

    assert.equal(result.ok, true);
  }
});

test("14. Review seat allowlist only accepts astra/neon/fable and rejects deepseek/ds/opus/hydrogen and hybrid bypasses", async () => {
  const api = "https://api.github.com/repos/AFK-surf/zan";
  assert.deepEqual(ALLOWED_REVIEW_SEATS, ["astra", "neon", "fable"]);

  const validSeats = [
    "claude-fable-5-2",
    "gpt-6.3-astra",
    "gemini-4-neon",
    "agy/gemini-4-neon (high)",
    "codex/gpt-6.3-astra",
    "Neon (High)",
    "FABLE",
  ];
  for (const seat of validSeats) {
    assert.equal(isAllowedReviewSeat(seat), true, `expected allowed: ${seat}`);
    assert.equal(validateReviewSeat(seat).valid, true, `expected valid: ${seat}`);

    const { fetchImpl } = createRouterFetch({
      [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: 1401, state: "open" }],
      [`${api}/pulls/1401`]: { number: 1401, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${api}/pulls/1401/files?per_page=100`]: [{ filename: "engine/scripts/verify-engine-pr-approval.mjs" }],
      [`${api}/issues/1401/comments?per_page=100`]: [
        {
          id: 1,
          user: { login: "bot-reviewer" },
          created_at: "2026-12-25T12:00:00Z",
          body: withMeta(`APPROVE ${PR_HEAD_A}`, { seat }),
        },
      ],
      [`${api}/pulls/1401/reviews?per_page=100`]: [],
    });

    const result = await verifyEnginePrApproval({
      repo: "/fake/repo",
      base: BASE_SHA,
      head: HEAD_SHA,
      ref: "refs/heads/gh-readonly-queue/main/pr-1401-deadbeef",
      githubRepo: "AFK-surf/zan",
      token: "test-token",
      gitImpl: createFakeGit({ diffFiles: ["engine/scripts/verify-engine-pr-approval.mjs"], commits: [COMMIT_1] }),
      fetchImpl,
      sleepImpl: NOOP_SLEEP,
    });

    assert.equal(result.ok, true, `expected end-to-end approval for seat: ${seat}`);
    assert.equal(result.checkedPrs[0].match.metadata?.reviewSeat, seat);
  }

  const invalidSeats = [
    ["dsh/deepseek-v4-pro", /only astra \/ neon \/ fable are allowed/],
    ["deepseek-v4", /only astra \/ neon \/ fable are allowed/],
    ["claude-opus-5-6", /only astra \/ neon \/ fable are allowed/],
    ["gemini-4-hydrogen", /only astra \/ neon \/ fable are allowed/],
    ["deepseek-fable", /banned model/],
    ["dsh/fable", /banned model/],
    ["ds/neon", /banned model/],
    ["dsv4-astra", /banned model/],
    ["claude-opus-5-6 + claude-fable-5-2", /banned model/],
    ["gemini-4-hydrogen / gemini-4-neon", /banned model/],
    ["claude-sonnet-4", /banned model/],
    ["claude-haiku-4", /banned model/],
    ["gemini-2.5-flash", /banned model/],
    ["", /empty/],
    ["   ", /empty/],
    ["fabled-reviewer", /only astra \/ neon \/ fable are allowed/],
    ["unknown-model", /only astra \/ neon \/ fable are allowed/],
  ];

  for (const [seat, expectedPattern] of invalidSeats) {
    const check = validateReviewSeat(seat);
    assert.equal(check.valid, false, `expected rejected: ${JSON.stringify(seat)}`);
    assert.match(check.reason, expectedPattern, `unexpected reason for ${JSON.stringify(seat)}: ${check.reason}`);

    const { fetchImpl } = createRouterFetch({
      [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: 1402, state: "open" }],
      [`${api}/pulls/1402`]: { number: 1402, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${api}/pulls/1402/files?per_page=100`]: [{ filename: "engine/scripts/verify-engine-pr-approval.mjs" }],
      [`${api}/issues/1402/comments?per_page=100`]: [
        {
          id: 2,
          user: { login: "bot-reviewer" },
          created_at: "2026-12-25T12:00:00Z",
          body: withMeta(`APPROVE ${PR_HEAD_A}`, { seat }),
        },
      ],
      [`${api}/pulls/1402/reviews?per_page=100`]: [],
    });

    const result = await verifyEnginePrApproval({
      repo: "/fake/repo",
      base: BASE_SHA,
      head: HEAD_SHA,
      ref: "refs/heads/gh-readonly-queue/main/pr-1402-deadbeef",
      githubRepo: "AFK-surf/zan",
      token: "test-token",
      gitImpl: createFakeGit({ diffFiles: ["engine/scripts/verify-engine-pr-approval.mjs"], commits: [COMMIT_1] }),
      fetchImpl,
      sleepImpl: NOOP_SLEEP,
    });

    assert.equal(result.ok, false, `expected end-to-end rejection for seat: ${JSON.stringify(seat)}`);
    assert.match(result.failures[0].reason, /Review seat/, `failure reason should mention Review seat for ${JSON.stringify(seat)}`);
    if (seat.trim()) {
      assert.match(
        result.failures[0].reason,
        /only astra \/ neon \/ fable are allowed/,
        `failure reason should state allowlist for ${JSON.stringify(seat)}`,
      );
    }
  }
});

test("15. updater/, installer/, and ui/native/ require allowlisted approval while pure UI/docs skip with zero network", async () => {
  const api = "https://api.github.com/repos/AFK-surf/zan";
  const highRiskFiles = [
    "updater/pion/src/machine_service.pion",
    "installer/pion/src/main.pion",
    "ui/native/zan_remote.m",
    "ui/native/zan_remote_win.cpp",
  ];

  for (const [idx, filePath] of highRiskFiles.entries()) {
    const prNum = 1500 + idx;

    // 0-review must be blocked (fail-closed).
    {
      const { fetchImpl } = createRouterFetch({
        [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: prNum, state: "open" }],
        [`${api}/pulls/${prNum}`]: { number: prNum, head: { sha: PR_HEAD_A }, changed_files: 1 },
        [`${api}/pulls/${prNum}/files?per_page=100`]: [{ filename: filePath }],
        [`${api}/issues/${prNum}/comments?per_page=100`]: [],
        [`${api}/pulls/${prNum}/reviews?per_page=100`]: [],
      });

      const result = await verifyEnginePrApproval({
        repo: "/fake/repo",
        base: BASE_SHA,
        head: HEAD_SHA,
        ref: `refs/heads/gh-readonly-queue/main/pr-${prNum}-deadbeef`,
        githubRepo: "AFK-surf/zan",
        token: "test-token",
        gitImpl: createFakeGit({ diffFiles: [filePath], commits: [COMMIT_1] }),
        fetchImpl,
        sleepImpl: NOOP_SLEEP,
      });

      assert.equal(result.ok, false, `0-review must fail for ${filePath}`);
      assert.equal(result.skipped, false, `must not skip ${filePath}`);
      assert.deepEqual(result.sensitiveFiles, [filePath]);
      assert.match(result.failures[0].reason, /missing required line-anchored 'APPROVE/);
    }

    // Disallowed review seat (deepseek) must be rejected.
    {
      const { fetchImpl } = createRouterFetch({
        [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: prNum, state: "open" }],
        [`${api}/pulls/${prNum}`]: { number: prNum, head: { sha: PR_HEAD_A }, changed_files: 1 },
        [`${api}/pulls/${prNum}/files?per_page=100`]: [{ filename: filePath }],
        [`${api}/issues/${prNum}/comments?per_page=100`]: [
          {
            id: 10 + idx,
            user: { login: "bot-reviewer" },
            created_at: "2026-12-25T13:00:00Z",
            body: withMeta(`APPROVE ${PR_HEAD_A}`, { seat: "dsh/deepseek-v4-pro" }),
          },
        ],
        [`${api}/pulls/${prNum}/reviews?per_page=100`]: [],
      });

      const result = await verifyEnginePrApproval({
        repo: "/fake/repo",
        base: BASE_SHA,
        head: HEAD_SHA,
        ref: `refs/heads/gh-readonly-queue/main/pr-${prNum}-deadbeef`,
        githubRepo: "AFK-surf/zan",
        token: "test-token",
        gitImpl: createFakeGit({ diffFiles: [filePath], commits: [COMMIT_1] }),
        fetchImpl,
        sleepImpl: NOOP_SLEEP,
      });

      assert.equal(result.ok, false, `deepseek review must fail for ${filePath}`);
      assert.equal(result.skipped, false, `must not skip ${filePath}`);
      assert.match(result.failures[0].reason, /Review seat/);
      assert.match(result.failures[0].reason, /only astra \/ neon \/ fable are allowed/);
    }

    // Allowlisted review seat (fable) must pass.
    {
      const { fetchImpl } = createRouterFetch({
        [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [{ number: prNum, state: "open" }],
        [`${api}/pulls/${prNum}`]: { number: prNum, head: { sha: PR_HEAD_A }, changed_files: 1 },
        [`${api}/pulls/${prNum}/files?per_page=100`]: [{ filename: filePath }],
        [`${api}/issues/${prNum}/comments?per_page=100`]: [
          {
            id: 20 + idx,
            user: { login: "bot-reviewer" },
            created_at: "2026-12-25T13:05:00Z",
            body: withMeta(`APPROVE ${PR_HEAD_A}`, { seat: "claude-fable-5-2" }),
          },
        ],
        [`${api}/pulls/${prNum}/reviews?per_page=100`]: [],
      });

      const result = await verifyEnginePrApproval({
        repo: "/fake/repo",
        base: BASE_SHA,
        head: HEAD_SHA,
        ref: `refs/heads/gh-readonly-queue/main/pr-${prNum}-deadbeef`,
        githubRepo: "AFK-surf/zan",
        token: "test-token",
        gitImpl: createFakeGit({ diffFiles: [filePath], commits: [COMMIT_1] }),
        fetchImpl,
        sleepImpl: NOOP_SLEEP,
      });

      assert.equal(result.ok, true, `allowlisted fable review must pass for ${filePath}`);
      assert.equal(result.skipped, false);
      assert.equal(result.checkedPrs[0].match.metadata?.reviewSeat, "claude-fable-5-2");
    }
  }

  // Counterexample: pure UI/docs changes must still skip with zero network calls.
  {
    let fetchCount = 0;
    const result = await verifyEnginePrApproval({
      repo: "/fake/repo",
      base: BASE_SHA,
      head: HEAD_SHA,
      ref: "refs/heads/gh-readonly-queue/main/pr-1599-deadbeef",
      githubRepo: "AFK-surf/zan",
      token: "",
      gitImpl: createFakeGit({
        diffFiles: ["ui/packages/zan_shell/src/foo.pion", "docs/foo.md"],
      }),
      fetchImpl: async () => {
        fetchCount += 1;
        throw new Error("should not call fetch for non-sensitive UI/docs");
      },
      sleepImpl: NOOP_SLEEP,
    });

    assert.equal(result.ok, true);
    assert.equal(result.skipped, true);
    assert.equal(fetchCount, 0);
  }
});

test("16. heuristic subject issue number (#N) returning 404 is ignored while authoritative PR 404 and uncovered sensitive files stay fail-closed", async () => {
  const api = "https://api.github.com/repos/AFK-surf/zan";

  // 1) Repro #1385/#1383: synthetic merge_group commit ends with issue ref (#1370),
  // commits/{sha}/pulls=[], ref maps authoritative pr-1385, /pulls/1370 -> 404, /pulls/1385 approved.
  {
    const { fetchImpl } = createRouterFetch({
      [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [],
      [`${api}/pulls/1370`]: () => makeResponse({ message: "Not Found" }, { status: 404 }),
      [`${api}/pulls/1385`]: { number: 1385, head: { sha: PR_HEAD_A }, changed_files: 1 },
      [`${api}/pulls/1385/files?per_page=100`]: [
        { filename: "engine/overlay/chrome/browser/ui/zan/focus.cc" },
      ],
      [`${api}/issues/1385/comments?per_page=100`]: [
        {
          id: 13851,
          user: { login: "bot-reviewer" },
          created_at: "2026-12-25T15:00:00Z",
          body: withMeta(`APPROVE ${PR_HEAD_A}`, { seat: "claude-fable-5-2" }),
        },
      ],
      [`${api}/pulls/1385/reviews?per_page=100`]: [],
    });

    const result = await verifyEnginePrApproval({
      repo: "/fake/repo",
      base: BASE_SHA,
      head: HEAD_SHA,
      ref: "refs/heads/gh-readonly-queue/main/pr-1385-deadbeef",
      githubRepo: "AFK-surf/zan",
      token: "test-token",
      gitImpl: createFakeGit({
        diffFiles: ["engine/overlay/chrome/browser/ui/zan/focus.cc"],
        commits: [COMMIT_1],
        subjects: {
          [COMMIT_1]: "fix(mac): eliminate rapid Cmd+L address bar reopen focus stall (#1370)",
        },
      }),
      fetchImpl,
      sleepImpl: NOOP_SLEEP,
    });

    assert.equal(result.ok, true);
    assert.equal(result.skipped, false);
    assert.equal(result.checkedPrs.length, 1);
    assert.equal(result.checkedPrs[0].prNumber, 1385);
    assert.deepEqual(result.skippedPrs, []);
    assert.deepEqual(result.uncoveredSensitiveFiles, []);
  }

  // 2) Fail-closed 1: authoritative PR from merge_group ref returning 404 must still throw.
  {
    const { fetchImpl } = createRouterFetch({
      [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [],
      [`${api}/pulls/1385`]: () => makeResponse({ message: "Not Found" }, { status: 404 }),
    });

    await assert.rejects(
      () =>
        verifyEnginePrApproval({
          repo: "/fake/repo",
          base: BASE_SHA,
          head: HEAD_SHA,
          ref: "refs/heads/gh-readonly-queue/main/pr-1385-deadbeef",
          githubRepo: "AFK-surf/zan",
          token: "test-token",
          gitImpl: createFakeGit({
            diffFiles: ["engine/overlay/chrome/browser/ui/zan/focus.cc"],
            commits: [COMMIT_1],
            subjects: { [COMMIT_1]: "fix(mac): no issue suffix" },
          }),
          fetchImpl,
          sleepImpl: NOOP_SLEEP,
        }),
      /HTTP 404/,
    );
  }

  // 3) Fail-closed 2: heuristic (#1370) returns 404 and no other real PR covers sensitive files -> ok: false.
  {
    const { fetchImpl } = createRouterFetch({
      [`${api}/commits/${COMMIT_1}/pulls?per_page=100`]: [],
      [`${api}/pulls/1370`]: () => makeResponse({ message: "Not Found" }, { status: 404 }),
    });

    const result = await verifyEnginePrApproval({
      repo: "/fake/repo",
      base: BASE_SHA,
      head: HEAD_SHA,
      ref: "refs/heads/main",
      githubRepo: "AFK-surf/zan",
      token: "test-token",
      gitImpl: createFakeGit({
        diffFiles: ["engine/overlay/chrome/browser/ui/zan/focus.cc"],
        commits: [COMMIT_1],
        subjects: {
          [COMMIT_1]: "fix(mac): eliminate rapid Cmd+L address bar reopen focus stall (#1370)",
        },
      }),
      fetchImpl,
      sleepImpl: NOOP_SLEEP,
    });

    assert.equal(result.ok, false);
    assert.deepEqual(result.uncoveredSensitiveFiles, [
      "engine/overlay/chrome/browser/ui/zan/focus.cc",
    ]);
    assert.equal(result.failures.length, 1);
    assert.equal(result.failures[0].prNumber, null);
  }
});
