import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import fs from "node:fs";
import http from "node:http";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";
import {
  buildDashUrl,
  buildMilestoneScheduleUrl,
  compareChromiumVersions,
  escapeActionsCommand,
  evaluateChannel,
  fetchMilestoneSchedule,
  fetchStableRelease,
  parseChromiumVersion,
  parseCliArgs,
  parseDashDateUtc,
  parseDashStableResponse,
  parseMilestoneScheduleResponse,
  runCheck,
  verifyPinnedVersion,
} from "./check-chromium-channel.mjs";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const rootDir = path.resolve(scriptDir, "..", "..");
const scriptPath = path.join(scriptDir, "check-chromium-channel.mjs");

function makeFixture({
  version = "159.0.8154.113",
  manifest = { appVersion: "0.5.10", engineVersion: "0.5.10-m159.0.8154.113", chromiumVersion: "159.0.8154.113" },
} = {}) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-chromium-channel-"));
  const versionFile = path.join(dir, "VERSION");
  const manifestFile = path.join(dir, "engine-manifest.json");
  fs.writeFileSync(versionFile, `${version}\n`, "utf8");
  fs.writeFileSync(manifestFile, JSON.stringify(manifest, null, 2), "utf8");
  return { dir, versionFile, manifestFile };
}

function mockDashFetch({
  mac = "159.0.8154.113",
  win = "159.0.8154.113",
  schedules = { 159: "2026-12-08T00:00:00", 160: "2027-01-05T00:00:00" },
  failReleases = false,
  failSchedule = false,
} = {}) {
  return async (url) => {
    const u = new URL(url);
    if (u.pathname.endsWith("/fetch_milestone_schedule")) {
      if (failSchedule) throw new Error("ECONNRESET schedule");
      const mstone = Number.parseInt(u.searchParams.get("mstone") || "", 10);
      const stableDate = schedules[mstone];
      if (!stableDate) return new Response(JSON.stringify({ mstones: [] }), { status: 200 });
      return new Response(JSON.stringify({ mstones: [{ mstone, stable_date: stableDate }] }), {
        status: 200,
        headers: { "content-type": "application/json" },
      });
    }
    if (u.pathname.endsWith("/fetch_releases")) {
      if (failReleases) throw new Error("ECONNRESET releases");
      const platform = u.searchParams.get("platform");
      const version = platform === "Mac" ? mac : win;
      const milestone = Number.parseInt(version.split(".")[0], 10);
      return new Response(JSON.stringify([{ channel: "Stable", platform, milestone, version }]), {
        status: 200,
        headers: { "content-type": "application/json" },
      });
    }
    return new Response("not found", { status: 404 });
  };
}

test("parseChromiumVersion, compareChromiumVersions, parseDashDateUtc, and escapeActionsCommand", () => {
  const v1 = parseChromiumVersion("159.0.8154.113\n");
  assert.equal(v1.raw, "159.0.8154.113");
  assert.equal(v1.milestone, 159);
  assert.deepEqual(v1.parts, [159, 0, 8154, 113]);

  assert.equal(compareChromiumVersions([159, 0, 8154, 113], [159, 0, 8154, 113]), 0);
  assert.equal(compareChromiumVersions([159, 0, 8154, 112], [159, 0, 8154, 113]), -1);
  assert.equal(compareChromiumVersions([160, 0, 0, 0], [159, 9, 9999, 999]), 1);

  for (const bad of ["", "159.0.8154", "v159.0.8154.113", "0.0.0.1", "159.0.8154.113-beta", null]) {
    assert.throws(() => parseChromiumVersion(bad), /Invalid/);
  }

  // Naive Dash timestamp without TZ suffix is parsed as UTC.
  const utc = parseDashDateUtc("2026-12-08T00:00:00");
  assert.equal(utc.ms, Date.parse("2026-12-08T00:00:00Z"));
  assert.equal(parseDashDateUtc("2026-12-08T00:00:00Z").ms, Date.parse("2026-12-08T00:00:00Z"));
  assert.throws(() => parseDashDateUtc("not-a-date"), /invalid/);

  // Actions workflow command escaping prevents multi-line command injection.
  const escaped = escapeActionsCommand("100% ok\r\n::error::injected");
  assert.equal(escaped, "100%25 ok%0D%0A::error::injected");
  assert.ok(!escaped.includes("\n") && !escaped.includes("\r"));
});

test("verifyPinnedVersion requires chromiumVersion and checks case-insensitive -m<ver> suffix", () => {
  const ok = verifyPinnedVersion({
    versionText: "159.0.8154.113\n",
    manifest: { engineVersion: "0.5.10-M159.0.8154.113", chromiumVersion: "159.0.8154.113" },
  });
  assert.equal(ok.milestone, 159);

  // Missing chromiumVersion -> rejected
  assert.throws(
    () => verifyPinnedVersion({ versionText: "159.0.8154.113", manifest: { engineVersion: "0.5.10-m159.0.8154.113" } }),
    /Missing required engine-manifest\.json chromiumVersion/,
  );

  // engineVersion -m / -M suffix mismatch -> rejected
  for (const ev of ["0.5.10-m160.0.8195.45", "0.5.10-M160.0.8195.45"]) {
    assert.throws(
      () =>
        verifyPinnedVersion({
          versionText: "159.0.8154.113",
          manifest: { engineVersion: ev, chromiumVersion: "159.0.8154.113" },
        }),
      /Version mismatch.*engineVersion/,
    );
  }

  // chromiumVersion mismatch -> rejected
  assert.throws(
    () =>
      verifyPinnedVersion({
        versionText: "159.0.8154.113",
        manifest: { engineVersion: "0.5.10-m159.0.8154.113", chromiumVersion: "160.0.8195.45" },
      }),
    /Version mismatch.*chromiumVersion/,
  );
});

test("evaluateChannel: early-stable M160 on 2026-12-10 is blocked even when fetch_releases returns M160", () => {
  const pinned = parseChromiumVersion("160.0.8195.45");
  const milestoneSchedule = { milestone: 160, stableDateRaw: "2027-01-05T00:00:00", stableDateMs: Date.parse("2027-01-05T00:00:00Z") };
  const dec10 = Date.parse("2026-12-10T12:00:00Z");

  // Even when both Mac and Windows fetch_releases already list M160 (early-stable), stable_date blocks it.
  const blocked = evaluateChannel({
    pinned,
    milestoneSchedule,
    macStable: parseChromiumVersion("160.0.8195.45"),
    winStable: parseChromiumVersion("160.0.8195.45"),
    nowMs: dec10,
  });
  assert.equal(blocked.status, "mismatch_blocked");
  assert.equal(blocked.exitCode, 1);
  assert.match(blocked.error, /2027-01-05T00:00:00 UTC/);

  // Empty / whitespace / multiline override must NOT bypass.
  for (const badReason of ["", "   ", "\t\n", "line1\nline2"]) {
    const stillBlocked = evaluateChannel({
      pinned,
      milestoneSchedule,
      macStable: parseChromiumVersion("160.0.8195.45"),
      winStable: parseChromiumVersion("160.0.8195.45"),
      allowChannelMismatch: badReason,
      nowMs: dec10,
    });
    assert.equal(stillBlocked.status, "mismatch_blocked");
    assert.equal(stillBlocked.exitCode, 1);
  }

  // Non-empty single-line reason overrides with warning and exit 0.
  const allowed = evaluateChannel({
    pinned,
    milestoneSchedule,
    macStable: parseChromiumVersion("160.0.8195.45"),
    winStable: parseChromiumVersion("160.0.8195.45"),
    allowChannelMismatch: "Emergency M160 security backport",
    nowMs: dec10,
  });
  assert.equal(allowed.status, "allowed_mismatch");
  assert.equal(allowed.exitCode, 0);
  assert.match(allowed.warning, /Emergency M160 security backport/);

  // Once now >= stable_date, M160 passes cleanly.
  const promoted = evaluateChannel({
    pinned,
    milestoneSchedule,
    macStable: parseChromiumVersion("160.0.8195.45"),
    winStable: parseChromiumVersion("160.0.8195.45"),
    nowMs: Date.parse("2027-01-05T00:00:00Z"),
  });
  assert.equal(promoted.status, "ok");
  assert.equal(promoted.exitCode, 0);
});

test("evaluateChannel: lagging major or minor behind Stable warns and exits 0", () => {
  const m158Schedule = { milestone: 158, stableDateRaw: "2026-11-10T00:00:00", stableDateMs: Date.parse("2026-11-10T00:00:00Z") };
  const m159Schedule = { milestone: 159, stableDateRaw: "2026-12-08T00:00:00", stableDateMs: Date.parse("2026-12-08T00:00:00Z") };
  const dec20 = Date.parse("2026-12-20T00:00:00Z");

  const behindMajor = evaluateChannel({
    pinned: parseChromiumVersion("158.0.7999.10"),
    milestoneSchedule: m158Schedule,
    macStable: parseChromiumVersion("159.0.8154.113"),
    winStable: parseChromiumVersion("159.0.8154.113"),
    nowMs: dec20,
  });
  assert.equal(behindMajor.status, "behind_warn");
  assert.equal(behindMajor.exitCode, 0);
  assert.match(behindMajor.warning, /behind current Chromium Dash Stable/);

  const behindMinor = evaluateChannel({
    pinned: parseChromiumVersion("159.0.8154.100"),
    milestoneSchedule: m159Schedule,
    macStable: parseChromiumVersion("159.0.8154.100"),
    winStable: parseChromiumVersion("159.0.8154.113"),
    nowMs: dec20,
  });
  assert.equal(behindMinor.status, "behind_warn");
  assert.equal(behindMinor.exitCode, 0);
  assert.match(behindMinor.warning, /behind current Chromium Dash Stable/);
});

test("fetchMilestoneSchedule and fetchStableRelease retry transient failures up to 3 attempts and validate payloads", async () => {
  let attempts = 0;
  const fetchImpl = async () => {
    attempts += 1;
    if (attempts < 3) return new Response("upstream error", { status: 503 });
    return new Response(JSON.stringify({ mstones: [{ mstone: 159, stable_date: "2026-12-08T00:00:00" }] }), { status: 200 });
  };
  const sched = await fetchMilestoneSchedule(159, {
    fetchImpl,
    retryDelaysMs: [0, 0],
    sleep: async () => {},
  });
  assert.equal(attempts, 3);
  assert.equal(sched.stableDateMs, Date.parse("2026-12-08T00:00:00Z"));

  assert.equal(
    buildMilestoneScheduleUrl(160, "https://dash.example.test/"),
    "https://dash.example.test/fetch_milestone_schedule?mstone=160",
  );
  assert.equal(
    buildDashUrl("Windows", "https://dash.example.test/"),
    "https://dash.example.test/fetch_releases?channel=Stable&platform=Windows&num=1",
  );
  assert.throws(() => parseMilestoneScheduleResponse({ mstones: [] }, 159), /no milestone schedule/);
  assert.throws(() => parseMilestoneScheduleResponse({ mstones: [{ mstone: 160, stable_date: "2027-01-05T00:00:00" }] }, 159), /expected M159/);
  assert.throws(() => parseDashStableResponse([], "Mac"), /no Stable releases/);
  assert.throws(() => parseDashStableResponse([{ milestone: 160, version: "159.0.8154.113" }], "Mac"), /disagrees/);

  const rel = await fetchStableRelease("Mac", {
    fetchImpl: mockDashFetch({ mac: "159.0.8154.113" }),
    retryDelaysMs: [0, 0],
    sleep: async () => {},
  });
  assert.equal(rel.raw, "159.0.8154.113");
});

test("runCheck end-to-end: promoted match, early-stable replay, strict-network failure + override escape hatch, and workflow command escaping", async () => {
  const fx = makeFixture();
  const fastNet = { retryDelaysMs: [0, 0], sleep: async () => {} };
  const dec20 = Date.parse("2026-12-20T00:00:00Z");
  try {
    // 1. Promoted M159 passes cleanly
    {
      const logs = [];
      const errs = [];
      const rc = await runCheck({
        versionFile: fx.versionFile,
        manifestFile: fx.manifestFile,
        nowMs: dec20,
        fetchImpl: mockDashFetch(),
        ...fastNet,
        log: (m) => logs.push(m),
        err: (m) => errs.push(m),
      });
      assert.equal(rc, 0);
      assert.equal(errs.length, 0);
      assert.match(logs.join("\n"), /-> ok/);
    }

    // 2. 2026-12-10 replay: M160 early-stable in fetch_releases is still blocked by stable_date=2027-01-05
    {
      const fxM160 = makeFixture({
        version: "160.0.8195.45",
        manifest: { appVersion: "0.5.9", engineVersion: "0.5.9-m160.0.8195.45", chromiumVersion: "160.0.8195.45" },
      });
      try {
        const errs = [];
        const rc = await runCheck({
          versionFile: fxM160.versionFile,
          manifestFile: fxM160.manifestFile,
          nowMs: Date.parse("2026-12-10T00:00:00Z"),
          fetchImpl: mockDashFetch({ mac: "160.0.8195.45", win: "160.0.8195.45" }),
          ...fastNet,
          log: () => {},
          err: (m) => errs.push(m),
        });
        assert.equal(rc, 1);
        assert.equal(errs.length, 1);
        assert.ok(!errs[0].includes("\n"), "verdict error output must be single-line escaped");
        assert.match(errs[0], /early-stable/);
      } finally {
        fs.rmSync(fxM160.dir, { recursive: true, force: true });
      }
    }

    // 2b. verdict.error with injected newline in schedule date is escaped via escapeActionsCommand
    {
      const fxM160 = makeFixture({
        version: "160.0.8195.45",
        manifest: { appVersion: "0.5.9", engineVersion: "0.5.9-m160.0.8195.45", chromiumVersion: "160.0.8195.45" },
      });
      try {
        const errs = [];
        const rc = await runCheck({
          versionFile: fxM160.versionFile,
          manifestFile: fxM160.manifestFile,
          nowMs: Date.parse("2026-12-10T00:00:00Z"),
          fetchImpl: mockDashFetch({
            mac: "160.0.8195.45",
            win: "160.0.8195.45",
            schedules: { 160: "2027-01-05T00:00:00Z" },
          }),
          allowChannelMismatch: "line1\n::error::pwned",
          ...fastNet,
          log: () => {},
          err: (m) => errs.push(m),
        });
        assert.equal(rc, 1);
        assert.equal(errs.length, 1);
        assert.ok(!errs[0].includes("\n"), "verdict.error must remain single-line");
        assert.match(errs[0], /must be a single non-empty line/);
      } finally {
        fs.rmSync(fxM160.dir, { recursive: true, force: true });
      }
    }

    // 3. Schedule network failure: non-strict warns & exits 0; strict exits 1; strict + valid reason warns & exits 0;
    //    injected newlines in error message are escaped so no second workflow command line is emitted.
    {
      const injectFetch = async () => {
        throw new Error("boom\n::error::pwned");
      };
      const softLogs = [];
      assert.equal(
        await runCheck({
          versionFile: fx.versionFile,
          manifestFile: fx.manifestFile,
          strictNetwork: false,
          fetchImpl: injectFetch,
          ...fastNet,
          log: (m) => softLogs.push(m),
          err: () => {},
        }),
        0,
      );
      assert.equal(softLogs.length, 1);
      assert.ok(!softLogs[0].includes("\n"), "workflow command warning must be single-line");
      assert.match(softLogs[0], /boom%0A::error::pwned/);

      const strictErrs = [];
      assert.equal(
        await runCheck({
          versionFile: fx.versionFile,
          manifestFile: fx.manifestFile,
          strictNetwork: true,
          fetchImpl: injectFetch,
          ...fastNet,
          log: () => {},
          err: (m) => strictErrs.push(m),
        }),
        1,
      );
      assert.equal(strictErrs.length, 1);
      assert.ok(!strictErrs[0].includes("\n"), "strict error output must be single-line");
      assert.match(strictErrs[0], /boom%0A::error::pwned/);
      assert.match(strictErrs[0], /--strict-network enabled/);

      const overrideLogs = [];
      assert.equal(
        await runCheck({
          versionFile: fx.versionFile,
          manifestFile: fx.manifestFile,
          strictNetwork: true,
          allowChannelMismatch: "Dash outage verified manually against omahaproxy",
          fetchImpl: injectFetch,
          ...fastNet,
          log: (m) => overrideLogs.push(m),
          err: () => {},
        }),
        0,
      );
      assert.match(overrideLogs.join("\n"), /--strict-network bypassed via allow_channel_mismatch: Dash outage verified manually/);
    }

    // 4. fetch_releases failure does not block when milestone schedule succeeds
    {
      const logs = [];
      const rc = await runCheck({
        versionFile: fx.versionFile,
        manifestFile: fx.manifestFile,
        nowMs: dec20,
        strictNetwork: true,
        fetchImpl: mockDashFetch({ failReleases: true }),
        ...fastNet,
        log: (m) => logs.push(m),
        err: () => {},
      });
      assert.equal(rc, 0);
      assert.match(logs.join("\n"), /Chromium Dash releases unreachable/);
      assert.match(logs.join("\n"), /-> ok/);
    }
  } finally {
    fs.rmSync(fx.dir, { recursive: true, force: true });
  }
});

test("CLI subprocess returns real exit codes 0 (pass), 1 (blocked), and 2 (bad usage)", async () => {
  const fxOk = makeFixture();
  const fxFuture = makeFixture({
    version: "999.0.0.1",
    manifest: { appVersion: "9.9.9", engineVersion: "9.9.9-m999.0.0.1", chromiumVersion: "999.0.0.1" },
  });
  const server = http.createServer((req, res) => {
    const u = new URL(req.url, "http://127.0.0.1");
    res.setHeader("content-type", "application/json");
    if (u.pathname === "/fetch_milestone_schedule") {
      const mstone = Number.parseInt(u.searchParams.get("mstone") || "", 10);
      const stable_date = mstone === 999 ? "2099-01-01T00:00:00" : "2020-01-01T00:00:00";
      res.end(JSON.stringify({ mstones: [{ mstone, stable_date }] }));
      return;
    }
    res.end(JSON.stringify([{ channel: "Stable", milestone: 159, version: "159.0.8154.113" }]));
  });
  await new Promise((resolve) => server.listen(0, "127.0.0.1", resolve));
  const { port } = server.address();
  const baseUrl = `http://127.0.0.1:${port}`;
  const runCli = (args) =>
    new Promise((resolve, reject) => {
      const child = spawn(process.execPath, [scriptPath, ...args], { stdio: ["ignore", "pipe", "pipe"] });
      let stdout = "";
      let stderr = "";
      child.stdout.on("data", (d) => { stdout += d; });
      child.stderr.on("data", (d) => { stderr += d; });
      child.on("error", reject);
      child.on("close", (status) => resolve({ status, stdout, stderr }));
    });
  try {
    const r0 = await runCli(["--version-file", fxOk.versionFile, "--manifest", fxOk.manifestFile, "--dash-base-url", baseUrl]);
    assert.equal(r0.status, 0, `${r0.stdout}\n${r0.stderr}`);

    const r1 = await runCli(["--version-file", fxFuture.versionFile, "--manifest", fxFuture.manifestFile, "--dash-base-url", baseUrl]);
    assert.equal(r1.status, 1, `${r1.stdout}\n${r1.stderr}`);

    const r2 = await runCli(["--unknown-flag"]);
    assert.equal(r2.status, 2, `${r2.stdout}\n${r2.stderr}`);
  } finally {
    server.close();
    fs.rmSync(fxOk.dir, { recursive: true, force: true });
    fs.rmSync(fxFuture.dir, { recursive: true, force: true });
  }
});

test("parseCliArgs reads env defaults and CLI flags", () => {
  const opts = parseCliArgs(["--strict-network"], {
    INPUT_ALLOW_CHANNEL_MISMATCH: "from-env",
    CHROMIUM_DASH_BASE_URL: "https://dash.local",
  });
  assert.equal(opts.strictNetwork, true);
  assert.equal(opts.allowChannelMismatch, "from-env");
  assert.equal(opts.dashBaseUrl, "https://dash.local");

  const override = parseCliArgs(["--allow-channel-mismatch", "from-flag", "--version-file", "a/VERSION", "--manifest", "a/m.json"], {});
  assert.equal(override.allowChannelMismatch, "from-flag");
  assert.equal(override.versionFile, "a/VERSION");
  assert.equal(override.manifestFile, "a/m.json");
  assert.equal(override.strictNetwork, false);
});

test("release.yml and ci.yml wire check-chromium-channel.mjs across resolve-version, publish-release reuse path, and updater CI", () => {
  const releaseYml = fs.readFileSync(path.join(rootDir, ".github/workflows/release.yml"), "utf8");
  const ciYml = fs.readFileSync(path.join(rootDir, ".github/workflows/ci.yml"), "utf8");

  assert.ok(releaseYml.includes("allow_channel_mismatch:"), "release.yml must declare allow_channel_mismatch input");

  const resolveJob = releaseYml.slice(releaseYml.indexOf("\n  resolve-version:\n"), releaseYml.indexOf("\n  test-updater:\n"));
  assert.ok(resolveJob.includes("scripts/release/check-chromium-channel.test.mjs"), "resolve-version must run check-chromium-channel.test.mjs");
  assert.ok(resolveJob.includes("node scripts/release/check-chromium-channel.mjs"), "resolve-version must run check-chromium-channel.mjs");
  assert.ok(resolveJob.includes("--strict-network"), "resolve-version must pass --strict-network on publish/tag");
  assert.ok(resolveJob.includes("INPUT_ALLOW_CHANNEL_MISMATCH: ${{ inputs.allow_channel_mismatch }}"), "resolve-version must pass INPUT_ALLOW_CHANNEL_MISMATCH");

  const publishJob = releaseYml.slice(releaseYml.indexOf("\n  publish-release:\n"));
  const verifyPriorStep = publishJob.slice(
    publishJob.indexOf("      - name: Verify prior release run\n"),
    publishJob.indexOf("      - name: Stage the exact artifacts verified on both desktops\n"),
  );
  assert.ok(verifyPriorStep.includes("INPUT_ALLOW_CHANNEL_MISMATCH: ${{ inputs.allow_channel_mismatch }}"), "publish-release reuse path must pass INPUT_ALLOW_CHANNEL_MISMATCH");
  assert.ok(verifyPriorStep.includes('git show "${RUN_SHA}:engine/VERSION" > "${RUNNER_TEMP}/reused-engine-VERSION"'), "publish-release reuse path must extract reused engine/VERSION");
  assert.ok(verifyPriorStep.includes("node scripts/release/check-chromium-channel.mjs --strict-network"), "publish-release reuse path must enforce --strict-network channel check");

  assert.ok(ciYml.includes("scripts/release/check-chromium-channel.mjs"), "ci.yml must syntax-check check-chromium-channel.mjs");
  assert.ok(ciYml.includes("scripts/release/check-chromium-channel.test.mjs"), "ci.yml must run check-chromium-channel.test.mjs");
});
