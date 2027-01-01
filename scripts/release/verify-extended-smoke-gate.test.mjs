import assert from "node:assert/strict";
import { describe, it } from "node:test";
import {
  ALLOWED_CI_WORKFLOW_PATH,
  EXTENDED_SMOKE_STEP_NAME,
  REQUIRED_EXTENDED_SMOKE_JOBS,
  decodeLatestJsonEngineVersion,
  evaluateExtendedSmokeRun,
  main,
  verifyExtendedSmokeGate,
} from "./verify-extended-smoke-gate.mjs";

const HEAD_SHA = "a".repeat(40);
const OTHER_SHA = "b".repeat(40);
const TREE_SHA_A = "c".repeat(40);
const TREE_SHA_B = "d".repeat(40);
const LIVE_ENGINE = "0.6.4-m159.0.8154.113";
const NEXT_ENGINE = "0.6.5-m159.0.8154.113";
const VALID_ED25519_SIG_B64 = Buffer.alloc(64, 0x42).toString("base64");

function encodeSignedLatest(manifestObj, overrides = {}) {
  const payload = { schemaVersion: 1, ...manifestObj };
  return JSON.stringify({
    schemaVersion: 1,
    signed: Buffer.from(JSON.stringify(payload), "utf8").toString("base64"),
    sigs: [{ keyId: "zan-rel-2026-01", sig: VALID_ED25519_SIG_B64 }],
    ...overrides,
  });
}

function makeExtendedSmokeStep(overrides = {}) {
  return {
    name: EXTENDED_SMOKE_STEP_NAME,
    status: "completed",
    conclusion: "success",
    ...overrides,
  };
}

function makeAllGreenJobs(extraJobs = []) {
  return [
    ...REQUIRED_EXTENDED_SMOKE_JOBS.map((name) => {
      if (name === "Browser darwin-arm64 / desktop" || name === "Browser win32-x64 / desktop") {
        return {
          name,
          status: "completed",
          conclusion: "success",
          steps: [
            { name: "Run browser suites", status: "completed", conclusion: "success" },
            makeExtendedSmokeStep(),
          ],
        };
      }
      return { name, status: "completed", conclusion: "success" };
    }),
    { name: "Mobile iOS (Simulator)", status: "completed", conclusion: "skipped" },
    ...extraJobs,
  ];
}

function makeLegacyAllGreenJobs(extraJobs = []) {
  return [
    { name: "Browser darwin-arm64 / desktop", status: "completed", conclusion: "success" },
    { name: "Browser darwin-arm64 / extended_smoke", status: "completed", conclusion: "success" },
    { name: "Browser win32-x64 / desktop", status: "completed", conclusion: "success" },
    { name: "Browser win32-x64 / desktop-layout", status: "completed", conclusion: "success" },
    { name: "Browser win32-x64 / extended_smoke", status: "completed", conclusion: "success" },
    { name: "Integration Required", status: "completed", conclusion: "success" },
    { name: "Mobile iOS (Simulator)", status: "completed", conclusion: "skipped" },
    ...extraJobs,
  ];
}

function makeGhRunner({
  runId = "888001",
  workflowName = "CI (Native UI & Updater)",
  workflowPath = ALLOWED_CI_WORKFLOW_PATH,
  headSha = HEAD_SHA,
  headRepo = "AFK-surf/zan",
  event = "workflow_dispatch",
  status = "completed",
  conclusion = "success",
  attempt = 1,
  jobs = makeAllGreenJobs(),
  commitTrees = null,
} = {}) {
  return (cmd, args) => {
    assert.equal(cmd, "gh");
    assert.equal(args[0], "api");
    if (args[1] === `repos/AFK-surf/zan/actions/runs/${runId}`) {
      return JSON.stringify({
        id: Number(runId),
        name: workflowName,
        path: workflowPath,
        head_sha: headSha,
        head_repository: { full_name: headRepo },
        event,
        status,
        conclusion,
        run_attempt: attempt,
      });
    }
    if (args[1].startsWith(`repos/AFK-surf/zan/actions/runs/${runId}/attempts/${attempt}/jobs`)) {
      return JSON.stringify({ total_count: jobs.length, jobs });
    }
    const commitMatch = /^repos\/AFK-surf\/zan\/git\/commits\/([0-9a-f]{40})$/i.exec(args[1]);
    if (commitMatch && args[2] === "--jq" && args[3] === ".tree.sha" && commitTrees) {
      const sha = commitMatch[1].toLowerCase();
      if (Object.prototype.hasOwnProperty.call(commitTrees, sha)) {
        const val = commitTrees[sha];
        if (val instanceof Error) throw val;
        return String(val);
      }
      throw new Error(`Unexpected commit SHA lookup: ${sha}`);
    }
    throw new Error(`Unexpected gh call: ${args.join(" ")}`);
  };
}

describe("verify-extended-smoke-gate", () => {
  it("decodes formal signed latest.json envelope (schemaVersion/signed/sigs) and rejects bare, unsigned, or malformed base64 payloads", async () => {
    const raw = encodeSignedLatest({ version: "0.6.4", engineVersion: LIVE_ENGINE });
    assert.equal(decodeLatestJsonEngineVersion(raw), LIVE_ENGINE);

    assert.throws(() => decodeLatestJsonEngineVersion("{not-json"), /malformed JSON/);
    // Bare unsigned object without envelope
    assert.throws(() => decodeLatestJsonEngineVersion(JSON.stringify({ engineVersion: LIVE_ENGINE })), /schemaVersion must be 1/);
    // Missing sigs (or legacy fake 'signature' field)
    assert.throws(
      () =>
        decodeLatestJsonEngineVersion(
          JSON.stringify({
            schemaVersion: 1,
            signed: Buffer.from(JSON.stringify({ schemaVersion: 1, engineVersion: LIVE_ENGINE }), "utf8").toString("base64"),
            signature: "fake-sig",
          }),
        ),
      /non-empty 'sigs' array/,
    );
    assert.throws(() => decodeLatestJsonEngineVersion(encodeSignedLatest({ engineVersion: LIVE_ENGINE }, { sigs: [] })), /non-empty 'sigs' array/);
    // Illegal base64 '!' prefix in signed payload or sigs[0].sig
    const validSigned = Buffer.from(JSON.stringify({ schemaVersion: 1, engineVersion: LIVE_ENGINE }), "utf8").toString("base64");
    assert.throws(
      () => decodeLatestJsonEngineVersion(encodeSignedLatest({ engineVersion: LIVE_ENGINE }, { signed: `!${validSigned}` })),
      /'signed' must be valid canonical base64/,
    );
    assert.throws(
      () =>
        decodeLatestJsonEngineVersion(
          encodeSignedLatest({ engineVersion: LIVE_ENGINE }, { sigs: [{ keyId: "zan-rel-2026-01", sig: `!${VALID_ED25519_SIG_B64}` }] }),
        ),
      /'sigs\[0\]\.sig' must be valid canonical base64/,
    );
    // Missing engineVersion inside signed manifest
    assert.throws(() => decodeLatestJsonEngineVersion(encodeSignedLatest({ version: "0.6.4" })), /missing non-empty engineVersion/);

    // Verify verifyExtendedSmokeGate fails closed on all malformed envelopes via fetchImpl
    for (const [label, body, errRe] of [
      ["bare unsigned object", JSON.stringify({ engineVersion: LIVE_ENGINE }), /schemaVersion must be 1/],
      ["missing sigs", encodeSignedLatest({ engineVersion: LIVE_ENGINE }, { sigs: undefined }), /non-empty 'sigs' array/],
      ["illegal base64 ! prefix", encodeSignedLatest({ engineVersion: LIVE_ENGINE }, { signed: `!${validSigned}` }), /valid canonical base64/],
    ]) {
      await assert.rejects(
        () =>
          verifyExtendedSmokeGate(
            { candidateEngineVersion: LIVE_ENGINE, expectedHeadSha: HEAD_SHA },
            {
              run: () => { throw new Error("should not call gh"); },
              fetchImpl: async () => new Response(body, { status: 200 }),
            },
          ),
        errRe,
        label,
      );
    }
  });

  it("skips gate cleanly when live and candidate engineVersion match (both injected and via live latest.json fetch)", async () => {
    let ghCalled = false;
    const resInjected = await verifyExtendedSmokeGate(
      {
        liveEngineVersion: LIVE_ENGINE,
        candidateEngineVersion: LIVE_ENGINE,
        expectedHeadSha: HEAD_SHA,
      },
      { run: () => { ghCalled = true; return ""; } },
    );
    assert.equal(resInjected.required, false);
    assert.equal(resInjected.passed, true);
    assert.equal(resInjected.skipped, true);
    assert.match(resInjected.reason, /engineVersion unchanged/);
    assert.equal(ghCalled, false);

    const resFetched = await verifyExtendedSmokeGate(
      {
        candidateEngineVersion: LIVE_ENGINE,
        expectedHeadSha: HEAD_SHA,
      },
      {
        run: () => { ghCalled = true; return ""; },
        fetchImpl: async () => new Response(encodeSignedLatest({ version: "0.6.4", engineVersion: LIVE_ENGINE }), { status: 200 }),
      },
    );
    assert.equal(resFetched.skipped, true);
    assert.equal(resFetched.liveEngineVersion, LIVE_ENGINE);
    assert.equal(ghCalled, false);
  });

  it("passes when engineVersion changed and full CI run (CI or CI (Native UI & Updater)) succeeded with all 4 required jobs, dual-platform Extended desktop smoke steps, and 0 non-success/skipped jobs", async () => {
    for (const workflowName of ["CI", "CI (Native UI & Updater)"]) {
      const res = await verifyExtendedSmokeGate(
        {
          liveEngineVersion: LIVE_ENGINE,
          candidateEngineVersion: NEXT_ENGINE,
          extendedSmokeRunId: "888001",
          expectedHeadSha: HEAD_SHA,
        },
        { run: makeGhRunner({ workflowName }) },
      );
      assert.equal(res.required, true);
      assert.equal(res.passed, true);
      assert.equal(res.skipped, false);
      assert.equal(res.workflowName, workflowName);
      assert.equal(res.headSha, HEAD_SHA);
      assert.equal(res.totalJobs, REQUIRED_EXTENDED_SMOKE_JOBS.length + 1);
      assert.equal(res.extendedSmokeChecks["darwin-arm64"].mode, "step");
      assert.equal(res.extendedSmokeChecks["win32-x64"].mode, "step");
    }

    const legacyRes = await verifyExtendedSmokeGate(
      {
        liveEngineVersion: LIVE_ENGINE,
        candidateEngineVersion: NEXT_ENGINE,
        extendedSmokeRunId: "888001",
        expectedHeadSha: HEAD_SHA,
      },
      { run: makeGhRunner({ jobs: makeLegacyAllGreenJobs() }) },
    );
    assert.equal(legacyRes.passed, true);
    assert.equal(legacyRes.extendedSmokeChecks["darwin-arm64"].mode, "legacy_job");
    assert.equal(legacyRes.extendedSmokeChecks["win32-x64"].mode, "legacy_job");

    const logs = [];
    const code = await main(
      [
        "--expected-head-sha", HEAD_SHA,
        "--live-engine-version", LIVE_ENGINE,
        "--candidate-engine-version", NEXT_ENGINE,
        "--extended-smoke-run-id", "888001",
      ],
      { run: makeGhRunner(), log: (line) => logs.push(line) },
    );
    assert.equal(code, 0);
    assert.match(logs[0], /EXTENDED_SMOKE_GATE_OK/);
  });

  it("rejects desktop=success when Extended desktop smoke step is missing, skipped, failed, cancelled, incomplete, duplicated, or ambiguous with legacy job", async () => {
    for (const platformJob of ["Browser darwin-arm64 / desktop", "Browser win32-x64 / desktop"]) {
      // Missing step (ordinary run_extended_smoke=false run)
      const missingStep = makeAllGreenJobs().map((j) =>
        j.name === platformJob
          ? { ...j, steps: [{ name: "Run browser suites", status: "completed", conclusion: "success" }] }
          : j,
      );
      await assert.rejects(
        () =>
          verifyExtendedSmokeGate(
            {
              liveEngineVersion: LIVE_ENGINE,
              candidateEngineVersion: NEXT_ENGINE,
              extendedSmokeRunId: "888001",
              expectedHeadSha: HEAD_SHA,
            },
            { run: makeGhRunner({ jobs: missingStep }) },
          ),
        new RegExp(`required step "${EXTENDED_SMOKE_STEP_NAME}" in "${platformJob}" is missing`),
      );

      // No steps array at all
      const noSteps = makeAllGreenJobs().map((j) =>
        j.name === platformJob ? { name: j.name, status: j.status, conclusion: j.conclusion } : j,
      );
      await assert.rejects(
        () =>
          verifyExtendedSmokeGate(
            {
              liveEngineVersion: LIVE_ENGINE,
              candidateEngineVersion: NEXT_ENGINE,
              extendedSmokeRunId: "888001",
              expectedHeadSha: HEAD_SHA,
            },
            { run: makeGhRunner({ jobs: noSteps }) },
          ),
        new RegExp(`required step "${EXTENDED_SMOKE_STEP_NAME}" in "${platformJob}" is missing`),
      );

      // Bad step conclusion/status
      for (const [label, stepOverride, errRe] of [
        ["skipped", { conclusion: "skipped" }, /conclusion=skipped/],
        ["failure", { conclusion: "failure" }, /conclusion=failure/],
        ["cancelled", { conclusion: "cancelled" }, /conclusion=cancelled/],
        ["in_progress", { status: "in_progress", conclusion: null }, /status=in_progress/],
        ["missing status", { status: undefined, conclusion: "success" }, /status=null/],
      ]) {
        const badStepJobs = makeAllGreenJobs().map((j) =>
          j.name === platformJob
            ? { ...j, steps: [{ name: "Run browser suites", status: "completed", conclusion: "success" }, makeExtendedSmokeStep(stepOverride)] }
            : j,
        );
        await assert.rejects(
          () =>
            verifyExtendedSmokeGate(
              {
                liveEngineVersion: LIVE_ENGINE,
                candidateEngineVersion: NEXT_ENGINE,
                extendedSmokeRunId: "888001",
                expectedHeadSha: HEAD_SHA,
              },
              { run: makeGhRunner({ jobs: badStepJobs }) },
            ),
          errRe,
          `${platformJob} ${label}`,
        );
      }

      // Duplicate step
      const dupStepJobs = makeAllGreenJobs().map((j) =>
        j.name === platformJob ? { ...j, steps: [...j.steps, makeExtendedSmokeStep()] } : j,
      );
      await assert.rejects(
        () =>
          verifyExtendedSmokeGate(
            {
              liveEngineVersion: LIVE_ENGINE,
              candidateEngineVersion: NEXT_ENGINE,
              extendedSmokeRunId: "888001",
              expectedHeadSha: HEAD_SHA,
            },
            { run: makeGhRunner({ jobs: dupStepJobs }) },
          ),
        /appeared 2 times/,
      );
    }

    // Ambiguous: both in-job step and legacy standalone job
    const ambiguousJobs = makeAllGreenJobs([
      { name: "Browser win32-x64 / extended_smoke", status: "completed", conclusion: "success" },
    ]);
    await assert.rejects(
      () =>
        verifyExtendedSmokeGate(
          {
            liveEngineVersion: LIVE_ENGINE,
            candidateEngineVersion: NEXT_ENGINE,
            extendedSmokeRunId: "888001",
            expectedHeadSha: HEAD_SHA,
          },
          { run: makeGhRunner({ jobs: ambiguousJobs }) },
        ),
      /ambiguous extended smoke evidence for win32-x64/,
    );
  });

  it("rejects counterexample 1: cancelled overall run where 4/4 browser jobs are green but Mobile is cancelled and Integration Required failed", async () => {
    const jobs = [
      { name: "Browser darwin-arm64 / desktop", status: "completed", conclusion: "success" },
      { name: "Browser darwin-arm64 / extended_smoke", status: "completed", conclusion: "success" },
      { name: "Browser win32-x64 / desktop", status: "completed", conclusion: "success" },
      { name: "Browser win32-x64 / extended_smoke", status: "completed", conclusion: "success" },
      { name: "Mobile Android", status: "completed", conclusion: "cancelled" },
      { name: "Integration Required", status: "completed", conclusion: "failure" },
    ];
    await assert.rejects(
      () =>
        verifyExtendedSmokeGate(
          {
            liveEngineVersion: LIVE_ENGINE,
            candidateEngineVersion: NEXT_ENGINE,
            extendedSmokeRunId: "888001",
            expectedHeadSha: HEAD_SHA,
          },
          { run: makeGhRunner({ conclusion: "cancelled", jobs }) },
        ),
      /conclusion="cancelled"[\s\S]*Integration Required[\s\S]*Mobile Android/,
    );
  });

  it("rejects counterexample 2: legacy win32-x64 / extended_smoke skipped even if overall run succeeded", async () => {
    const jobs = makeLegacyAllGreenJobs().map((j) =>
      j.name === "Browser win32-x64 / extended_smoke" ? { ...j, conclusion: "skipped" } : j,
    );
    await assert.rejects(
      () =>
        verifyExtendedSmokeGate(
          {
            liveEngineVersion: LIVE_ENGINE,
            candidateEngineVersion: NEXT_ENGINE,
            extendedSmokeRunId: "888001",
            expectedHeadSha: HEAD_SHA,
          },
          { run: makeGhRunner({ jobs }) },
        ),
      /Browser win32-x64 \/ extended_smoke.*conclusion=skipped/,
    );
  });

  it("rejects win32-x64 / desktop-layout when missing, skipped, failed, or cancelled", async () => {
    const runData = {
      id: 888002,
      name: "CI (Native UI & Updater)",
      path: ALLOWED_CI_WORKFLOW_PATH,
      head_sha: HEAD_SHA,
      head_repository: { full_name: "AFK-surf/zan" },
      status: "completed",
      conclusion: "success",
      run_attempt: 1,
    };
    const missingJobs = makeAllGreenJobs().filter((j) => j.name !== "Browser win32-x64 / desktop-layout");
    const missingEval = evaluateExtendedSmokeRun({ runData, jobs: missingJobs, expectedHeadSha: HEAD_SHA });
    assert.equal(missingEval.ok, false);
    assert.ok(missingEval.errors.some((e) => /Browser win32-x64 \/ desktop-layout.*missing/.test(e)));
    await assert.rejects(
      () =>
        verifyExtendedSmokeGate(
          {
            liveEngineVersion: LIVE_ENGINE,
            candidateEngineVersion: NEXT_ENGINE,
            extendedSmokeRunId: "888002",
            expectedHeadSha: HEAD_SHA,
          },
          { run: makeGhRunner({ runId: "888002", jobs: missingJobs }) },
        ),
      /Browser win32-x64 \/ desktop-layout.*missing/,
    );

    for (const badConclusion of ["skipped", "failure", "cancelled"]) {
      const badJobs = makeAllGreenJobs().map((j) =>
        j.name === "Browser win32-x64 / desktop-layout" ? { ...j, conclusion: badConclusion } : j,
      );
      const ev = evaluateExtendedSmokeRun({ runData, jobs: badJobs, expectedHeadSha: HEAD_SHA });
      assert.equal(ev.ok, false, `expected desktop-layout=${badConclusion} to fail`);
      assert.ok(
        ev.errors.some((e) => new RegExp(`Browser win32-x64 / desktop-layout.*conclusion=${badConclusion}`).test(e)),
        `expected error mentioning desktop-layout conclusion=${badConclusion}, got ${JSON.stringify(ev.errors)}`,
      );
      await assert.rejects(
        () =>
          verifyExtendedSmokeGate(
            {
              liveEngineVersion: LIVE_ENGINE,
              candidateEngineVersion: NEXT_ENGINE,
              extendedSmokeRunId: "888002",
              expectedHeadSha: HEAD_SHA,
            },
            { run: makeGhRunner({ runId: "888002", jobs: badJobs }) },
          ),
        new RegExp(`Browser win32-x64 / desktop-layout.*conclusion=${badConclusion}`),
      );
    }
  });

  it("rejects counterexample 3: headSha mismatch", async () => {
    await assert.rejects(
      () =>
        verifyExtendedSmokeGate(
          {
            liveEngineVersion: LIVE_ENGINE,
            candidateEngineVersion: NEXT_ENGINE,
            extendedSmokeRunId: "888001",
            expectedHeadSha: HEAD_SHA,
          },
          { run: makeGhRunner({ headSha: OTHER_SHA }) },
        ),
      /head_sha mismatch/,
    );
  });

  it("rejects counterexample 4: engineVersion changed without --extended-smoke-run-id", async () => {
    await assert.rejects(
      () =>
        verifyExtendedSmokeGate(
          {
            liveEngineVersion: LIVE_ENGINE,
            candidateEngineVersion: NEXT_ENGINE,
            expectedHeadSha: HEAD_SHA,
          },
          { run: () => { throw new Error("should not call gh"); } },
        ),
      /engineVersion changed.*--extended-smoke-run-id/,
    );
  });

  it("rejects wrong workflow name/path and any non-success/skipped job", () => {
    const wrongWorkflow = evaluateExtendedSmokeRun({
      runData: {
        id: 1,
        name: "Nightly",
        path: ".github/workflows/nightly.yml",
        head_sha: HEAD_SHA,
        status: "completed",
        conclusion: "success",
      },
      jobs: makeAllGreenJobs(),
      expectedHeadSha: HEAD_SHA,
    });
    assert.equal(wrongWorkflow.ok, false);
    assert.ok(wrongWorkflow.errors.some((e) => /workflow name/.test(e)));
    assert.ok(wrongWorkflow.errors.some((e) => /workflow path/.test(e)));

    const failedAuxiliary = evaluateExtendedSmokeRun({
      runData: {
        id: 2,
        name: "CI",
        path: ALLOWED_CI_WORKFLOW_PATH,
        head_sha: HEAD_SHA,
        status: "completed",
        conclusion: "success",
      },
      jobs: makeAllGreenJobs([{ name: "Extra Lint", status: "completed", conclusion: "failure" }]),
      expectedHeadSha: HEAD_SHA,
    });
    assert.equal(failedAuxiliary.ok, false);
    assert.ok(failedAuxiliary.errors.some((e) => /Extra Lint/.test(e)));
  });

  it("accepts merge_group run with different head_sha when Git tree SHA matches (and still enforces all job/step gates)", async () => {
    // 1a. Injected resolveCommitTreeSha path
    const resolvedShas = [];
    const res = await verifyExtendedSmokeGate(
      {
        liveEngineVersion: LIVE_ENGINE,
        candidateEngineVersion: NEXT_ENGINE,
        extendedSmokeRunId: "888010",
        expectedHeadSha: HEAD_SHA,
      },
      {
        run: makeGhRunner({ runId: "888010", headSha: OTHER_SHA, event: "merge_group" }),
        resolveCommitTreeSha: (sha) => {
          resolvedShas.push(sha);
          return TREE_SHA_A;
        },
      },
    );
    assert.equal(res.passed, true);
    assert.equal(res.matchedBy, "merge_group_tree");
    assert.equal(res.treeSha, TREE_SHA_A);
    assert.deepEqual(resolvedShas, [OTHER_SHA, HEAD_SHA]);
    assert.match(res.reason, new RegExp(`merge_group tree ${TREE_SHA_A}`));

    // 1b. Default gh api repos/.../git/commits/<sha> --jq .tree.sha path
    const defaultRes = await verifyExtendedSmokeGate(
      {
        liveEngineVersion: LIVE_ENGINE,
        candidateEngineVersion: NEXT_ENGINE,
        extendedSmokeRunId: "888011",
        expectedHeadSha: HEAD_SHA,
      },
      {
        run: makeGhRunner({
          runId: "888011",
          headSha: OTHER_SHA,
          event: "merge_group",
          commitTrees: { [OTHER_SHA]: TREE_SHA_A.toUpperCase(), [HEAD_SHA]: TREE_SHA_A },
        }),
      },
    );
    assert.equal(defaultRes.passed, true);
    assert.equal(defaultRes.matchedBy, "merge_group_tree");
    assert.equal(defaultRes.treeSha, TREE_SHA_A);

    // 1c. Same tree SHA must still enforce required jobs, dual-platform Extended desktop smoke, and 0 non-passing jobs
    const missingSmokeStep = makeAllGreenJobs().map((j) =>
      j.name === "Browser win32-x64 / desktop"
        ? { ...j, steps: [{ name: "Run browser suites", status: "completed", conclusion: "success" }] }
        : j,
    );
    await assert.rejects(
      () =>
        verifyExtendedSmokeGate(
          {
            liveEngineVersion: LIVE_ENGINE,
            candidateEngineVersion: NEXT_ENGINE,
            extendedSmokeRunId: "888012",
            expectedHeadSha: HEAD_SHA,
          },
          {
            run: makeGhRunner({ runId: "888012", headSha: OTHER_SHA, event: "merge_group", jobs: missingSmokeStep }),
            resolveCommitTreeSha: () => TREE_SHA_A,
          },
        ),
      new RegExp(`required step "${EXTENDED_SMOKE_STEP_NAME}" in "Browser win32-x64 / desktop" is missing`),
    );

    const failedAuxJob = makeAllGreenJobs([{ name: "Extra Lint", status: "completed", conclusion: "failure" }]);
    await assert.rejects(
      () =>
        verifyExtendedSmokeGate(
          {
            liveEngineVersion: LIVE_ENGINE,
            candidateEngineVersion: NEXT_ENGINE,
            extendedSmokeRunId: "888013",
            expectedHeadSha: HEAD_SHA,
          },
          {
            run: makeGhRunner({ runId: "888013", headSha: OTHER_SHA, event: "merge_group", jobs: failedAuxJob }),
            resolveCommitTreeSha: () => TREE_SHA_A,
          },
        ),
      /Extra Lint/,
    );
  });

  it("rejects merge_group run with different head_sha when Git tree SHAs differ", async () => {
    await assert.rejects(
      () =>
        verifyExtendedSmokeGate(
          {
            liveEngineVersion: LIVE_ENGINE,
            candidateEngineVersion: NEXT_ENGINE,
            extendedSmokeRunId: "888020",
            expectedHeadSha: HEAD_SHA,
          },
          {
            run: makeGhRunner({ runId: "888020", headSha: OTHER_SHA, event: "merge_group" }),
            resolveCommitTreeSha: (sha) => (sha === OTHER_SHA ? TREE_SHA_A : TREE_SHA_B),
          },
        ),
      new RegExp(`${OTHER_SHA}.*${TREE_SHA_A}.*${HEAD_SHA}.*${TREE_SHA_B}`),
    );
  });

  it("rejects merge_group run when tree SHA resolution fails or returns an invalid SHA", async () => {
    await assert.rejects(
      () =>
        verifyExtendedSmokeGate(
          {
            liveEngineVersion: LIVE_ENGINE,
            candidateEngineVersion: NEXT_ENGINE,
            extendedSmokeRunId: "888030",
            expectedHeadSha: HEAD_SHA,
          },
          {
            run: makeGhRunner({ runId: "888030", headSha: OTHER_SHA, event: "merge_group" }),
            resolveCommitTreeSha: () => {
              throw new Error("gh api 404 Not Found");
            },
          },
        ),
      new RegExp(`${OTHER_SHA}.*${HEAD_SHA}.*gh api 404 Not Found`),
    );

    for (const badTree of ["", "not-a-sha", "g".repeat(40), "abc123", null]) {
      await assert.rejects(
        () =>
          verifyExtendedSmokeGate(
            {
              liveEngineVersion: LIVE_ENGINE,
              candidateEngineVersion: NEXT_ENGINE,
              extendedSmokeRunId: "888031",
              expectedHeadSha: HEAD_SHA,
            },
            {
              run: makeGhRunner({ runId: "888031", headSha: OTHER_SHA, event: "merge_group" }),
              resolveCommitTreeSha: () => badTree,
            },
          ),
        /valid 40-char hex Git tree SHAs/,
        `badTree=${JSON.stringify(badTree)}`,
      );
    }

    // Default gh api returning malformed tree SHA also fails closed
    await assert.rejects(
      () =>
        verifyExtendedSmokeGate(
          {
            liveEngineVersion: LIVE_ENGINE,
            candidateEngineVersion: NEXT_ENGINE,
            extendedSmokeRunId: "888032",
            expectedHeadSha: HEAD_SHA,
          },
          {
            run: makeGhRunner({
              runId: "888032",
              headSha: OTHER_SHA,
              event: "merge_group",
              commitTrees: { [OTHER_SHA]: "null", [HEAD_SHA]: TREE_SHA_A },
            }),
          },
        ),
      /invalid Git tree SHA/,
    );
  });

  it("rejects non-merge_group events (workflow_dispatch, push, pull_request, empty) on head_sha mismatch even if tree SHAs match", async () => {
    for (const ev of ["workflow_dispatch", "push", "pull_request", ""]) {
      let resolverCalls = 0;
      await assert.rejects(
        () =>
          verifyExtendedSmokeGate(
            {
              liveEngineVersion: LIVE_ENGINE,
              candidateEngineVersion: NEXT_ENGINE,
              extendedSmokeRunId: "888040",
              expectedHeadSha: HEAD_SHA,
            },
            {
              run: makeGhRunner({ runId: "888040", headSha: OTHER_SHA, event: ev }),
              resolveCommitTreeSha: () => {
                resolverCalls++;
                return TREE_SHA_A;
              },
            },
          ),
        /head_sha mismatch/,
        `event=${JSON.stringify(ev)}`,
      );
      assert.equal(resolverCalls, 0, `resolveCommitTreeSha must not be called for event=${JSON.stringify(ev)}`);
    }
  });

  it("does not invoke resolveCommitTreeSha on exact head_sha match (including case-insensitive match)", async () => {
    let resolverCalls = 0;
    const res = await verifyExtendedSmokeGate(
      {
        liveEngineVersion: LIVE_ENGINE,
        candidateEngineVersion: NEXT_ENGINE,
        extendedSmokeRunId: "888050",
        expectedHeadSha: HEAD_SHA.toUpperCase(),
      },
      {
        run: makeGhRunner({ runId: "888050", headSha: HEAD_SHA, event: "merge_group" }),
        resolveCommitTreeSha: () => {
          resolverCalls++;
          throw new Error("must not resolve tree SHA on exact head_sha match");
        },
      },
    );
    assert.equal(res.passed, true);
    assert.equal(res.matchedBy, "head_sha");
    assert.equal(res.treeSha, null);
    assert.equal(resolverCalls, 0);
  });

  it("CLI main() enforces all 5 host-change red/green gate scenarios (--repo-slug, --json)", async () => {
    // 1. Host change missing --extended-smoke-run-id -> red
    await assert.rejects(
      () =>
        main(
          [
            "--expected-head-sha", HEAD_SHA,
            "--live-engine-version", LIVE_ENGINE,
            "--candidate-engine-version", NEXT_ENGINE,
            "--repo-slug", "AFK-surf/zan",
          ],
          { run: () => { throw new Error("should not call gh"); }, log: () => {} },
        ),
      /engineVersion changed.*--extended-smoke-run-id/,
    );

    // 2. Wrong Git tree SHA on merge_group -> red
    await assert.rejects(
      () =>
        main(
          [
            "--expected-head-sha", HEAD_SHA,
            "--live-engine-version", LIVE_ENGINE,
            "--candidate-engine-version", NEXT_ENGINE,
            "--repo-slug", "AFK-surf/zan",
            "--extended-smoke-run-id", "888060",
          ],
          {
            run: makeGhRunner({
              runId: "888060",
              headSha: OTHER_SHA,
              event: "merge_group",
              commitTrees: { [OTHER_SHA]: TREE_SHA_A, [HEAD_SHA]: TREE_SHA_B },
            }),
            log: () => {},
          },
        ),
      /merge_group Git tree SHAs differ/,
    );

    // 3. Non-merge_group run with mismatched head_sha -> red
    await assert.rejects(
      () =>
        main(
          [
            "--expected-head-sha", HEAD_SHA,
            "--live-engine-version", LIVE_ENGINE,
            "--candidate-engine-version", NEXT_ENGINE,
            "--repo-slug", "AFK-surf/zan",
            "--extended-smoke-run-id", "888061",
          ],
          {
            run: makeGhRunner({
              runId: "888061",
              headSha: OTHER_SHA,
              event: "workflow_dispatch",
              commitTrees: { [OTHER_SHA]: TREE_SHA_A, [HEAD_SHA]: TREE_SHA_A },
            }),
            log: () => {},
          },
        ),
      /tree-SHA match is only allowed for merge_group/,
    );

    // 4. Missing Extended desktop smoke step on either platform -> red
    for (const platformJob of ["Browser darwin-arm64 / desktop", "Browser win32-x64 / desktop"]) {
      const missingSmoke = makeAllGreenJobs().map((j) =>
        j.name === platformJob
          ? { ...j, steps: [{ name: "Run browser suites", status: "completed", conclusion: "success" }] }
          : j,
      );
      await assert.rejects(
        () =>
          main(
            [
              "--expected-head-sha", HEAD_SHA,
              "--live-engine-version", LIVE_ENGINE,
              "--candidate-engine-version", NEXT_ENGINE,
              "--repo-slug", "AFK-surf/zan",
              "--extended-smoke-run-id", "888062",
            ],
            {
              run: makeGhRunner({
                runId: "888062",
                headSha: OTHER_SHA,
                event: "merge_group",
                jobs: missingSmoke,
                commitTrees: { [OTHER_SHA]: TREE_SHA_A, [HEAD_SHA]: TREE_SHA_A },
              }),
              log: () => {},
            },
          ),
        new RegExp(`required step "${EXTENDED_SMOKE_STEP_NAME}" in "${platformJob}" is missing`),
      );
    }

    // 5. Same Git tree SHA qualified merge_group run -> green
    const logs = [];
    const code = await main(
      [
        "--expected-head-sha", HEAD_SHA,
        "--live-engine-version", LIVE_ENGINE,
        "--candidate-engine-version", NEXT_ENGINE,
        "--repo-slug", "AFK-surf/zan",
        "--extended-smoke-run-id", "888063",
        "--json",
      ],
      {
        run: makeGhRunner({
          runId: "888063",
          headSha: OTHER_SHA,
          event: "merge_group",
          commitTrees: { [OTHER_SHA]: TREE_SHA_A, [HEAD_SHA]: TREE_SHA_A },
        }),
        log: (line) => logs.push(line),
      },
    );
    assert.equal(code, 0);
    const parsed = JSON.parse(logs.join("\n"));
    assert.equal(parsed.passed, true);
    assert.equal(parsed.matchedBy, "merge_group_tree");
    assert.equal(parsed.treeSha, TREE_SHA_A);
  });
});
