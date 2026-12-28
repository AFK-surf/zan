import assert from "node:assert/strict";
import { spawnSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";
import { shouldUploadViaS3 } from "./r2-s3.mjs";
import { parseRolloutPercent } from "./r2-state.mjs";

const version = "0.4.0";
const zip = `releases/${version}/Zan-${version}-win32-x64.zip`;
const largeDelta = `releases/${version}/deltas/darwin-arm64-from-0.3.8.zdelta`;
const entry = fileURLToPath(new URL("./publish-r2-release.mjs", import.meta.url));
const preload = new URL("./fixtures/publisher-host.mjs", import.meta.url).href;

function publish(t, scenario, extraArgs = [], extraEnv = {}) {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-publisher-test-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const journal = path.join(tmp, "events");
  fs.writeFileSync(journal, "");
  const assets = path.join(tmp, "assets");
  const args = [
    "--unhandled-rejections=strict",
    "--experimental-test-module-mocks",
    "--import",
    preload,
    entry,
    "--version",
    version,
    "--assets-dir",
    assets,
  ];
  if (scenario === "dry") args.push("--dry-run");
  if (scenario === "overwrite") args.push("--allow-overwrite-dev");
  if (scenario.startsWith("renew")) args.push("--renew-latest-only");
  if (scenario === "set-live") args.splice(args.indexOf("--version"), 2);
  args.push(...extraArgs);
  const result = spawnSync(process.execPath, args, {
    env: {
      PATH: tmp, TMPDIR: tmp, TEMP: tmp, TMP: tmp, SCENARIO: scenario,
      CLOUDFLARE_ACCOUNT_ID: "a".repeat(32), CLOUDFLARE_API_TOKEN: "fixture-token",
      ZAN_RELEASES_BUCKET: "publisher-test-bucket",
      R2_ACCESS_KEY_ID: "fixture-id", R2_SECRET_ACCESS_KEY: "fixture-secret",
      ZAN_UPDATE_SIGNING_KEY: "fixture-signing-key",
      SENTRY_AUTH_TOKEN: "fixture-sentry-token",
      GH_TOKEN: "fixture-gh-token",
      ...extraEnv,
    },
    encoding: "utf8", timeout: 15000,
  });
  assert.ifError(result.error);
  assert.equal(result.signal, null);
  return { ...result, tmp, events: fs.readFileSync(journal, "utf8").trim().split("\n") };
}

function failedBeforeLatest(result, reason) {
  assert.deepEqual(result.events.filter((event) => /^(s3|wrangler) latest\.json$/.test(event)), []);
  assert.equal(result.status, 1, result.stderr);
  assert.match(result.stderr, reason);
}

function publishedLatestLast(result) {
  assert.equal(result.status, 0, result.stderr);
  assert.deepEqual(result.events.filter((event) => /^(s3|wrangler) latest\.json$/.test(event)), ["wrangler latest.json"]);
  assert.equal(result.events.at(-1), "wrangler latest.json");
}

function assertPublishedDeltas(result, baseVersions) {
  const platforms = ["darwin-arm64", "win32-x64"];
  const deltas = (platform) => baseVersions.map((fromVersion) => ({
    fromVersion, url: `releases/${version}/deltas/${platform}-from-${fromVersion}.zdelta`,
  }));
  const writes = result.events.filter((event) => /^(wrangler|s3) .*\/deltas\//.test(event));
  const expectedWrites = platforms.flatMap((platform) => deltas(platform).map(({ url }) => `wrangler ${url}`));
  assert.deepEqual(writes.sort(), expectedWrites.sort(), "delta PUTs");
  for (const filename of ["manifest.json", "latest.json"]) {
    const manifest = JSON.parse(fs.readFileSync(path.join(result.tmp, filename), "utf8"));
    for (const platform of platforms) {
      const references = manifest.platforms[platform].deltas.map(({ fromVersion, url }) => ({ fromVersion, url }));
      assert.deepEqual(references, deltas(platform), `${filename} ${platform}`);
    }
  }
}

test("the default S3 route starts at 250 MiB and covers both sides of 300 MiB", () => {
  const threshold = 250 * 1024 * 1024;
  const limit = 300 * 1024 * 1024;
  assert.equal(shouldUploadViaS3(threshold - 1), false);
  for (const size of [threshold, threshold + 1, limit - 1, limit, limit + 1]) {
    assert.equal(shouldUploadViaS3(size), true, `S3 for ${size} bytes`);
  }
});

const mapped = `map ${2 * 1024 * 1024 + 1} to ${300 * 1024 * 1024 + 1}`;

test("preflight rejection stops before delta work or a latest PUT", (t) => {
  const result = publish(t, "preflight");
  assert.equal(result.events.filter((event) => event === mapped).length, 1);
  failedBeforeLatest(result, /fixture: preflight upload denied/);
  assert.ok(result.events.some((event) => event.startsWith("s3 _probe/")));
  assert.ok(!result.events.some((event) => event.startsWith("delta ")));
});

test("exhausted immutable GETs stop publication before the first upload", (t) => {
  const result = publish(t, "exhaust-probe");
  failedBeforeLatest(result, /fixture: immutable probe connection reset/);
  const firstAsset = `releases/${version}/Zan-${version}-darwin-arm64.dmg`;
  assert.equal(result.events.filter((event) => event === `get ${firstAsset}`).length, 4);
  assert.deepEqual(result.events.filter((event) => /^(s3|wrangler) /.test(event)), []);
});

test("exhausted readback GETs stop publication after four attempts", (t) => {
  const result = publish(t, "exhaust-get");
  failedBeforeLatest(result, /fixture: readback connection reset/);
  const upload = result.events.indexOf(`s3 ${zip}`);
  assert.ok(upload >= 0);
  assert.equal(result.events.slice(upload + 1).filter((event) => event === `get ${zip}`).length, 4);
});

test("Wrangler refusing a misrouted oversized zip stops the publisher", (t) => {
  const result = publish(t, "wrong-channel");
  assert.equal(result.events.filter((event) => event === mapped).length, 1);
  failedBeforeLatest(result, /fixture: Wrangler upload exceeds 300 MiB/);
  assert.ok(result.events.includes(`wrangler ${zip}`));
});

test("mismatched S3 readback bytes stop publication", (t) => {
  failedBeforeLatest(publish(t, "bad-readback"), /does not match the local file after S3 upload/);
});

test("an oversized zip uses S3 and up to 3 cross-engine bases get deltas by default", (t) => {
  const result = publish(t, "ok");
  assert.equal(result.events.filter((event) => event === mapped).length, 2);
  publishedLatestLast(result);
  const upload = result.events.indexOf(`s3 ${zip}`);
  assert.ok(upload >= 0 && result.events.slice(upload + 1).includes(`get ${zip}`));
  assert.deepEqual(result.events.filter((event) => event.startsWith("delta ")).sort(), [
    "delta darwin-arm64 0.3.6",
    "delta darwin-arm64 0.3.7",
    "delta darwin-arm64 0.3.8",
    "delta win32-x64 0.3.6",
    "delta win32-x64 0.3.7",
    "delta win32-x64 0.3.8",
  ]);
  assertPublishedDeltas(result, ["0.3.8", "0.3.7", "0.3.6"]);
});

test("default maxCrossEngineBases=3 skips the 4th cross-engine base and respects CLI/env overrides", (t) => {
  const def = publish(t, "four-cross-engine", ["--max-delta-bases", "4"]);
  publishedLatestLast(def);
  assertPublishedDeltas(def, ["0.3.8", "0.3.7", "0.3.6"]);
  assert.match(def.stdout, /Skipping \.zdelta from 0\.3\.5: older base across an engine change/);

  const cap1 = publish(t, "four-cross-engine", ["--max-delta-bases", "4", "--max-cross-engine-bases", "1"]);
  publishedLatestLast(cap1);
  assertPublishedDeltas(cap1, ["0.3.8"]);

  const cap0 = publish(t, "four-cross-engine", ["--max-delta-bases", "4", "--max-cross-engine-bases", "0"]);
  publishedLatestLast(cap0);
  assertPublishedDeltas(cap0, []);

  const envCap2 = publish(t, "four-cross-engine", ["--max-delta-bases", "4"], { ZAN_MAX_CROSS_ENGINE_BASES: "2" });
  publishedLatestLast(envCap2);
  assertPublishedDeltas(envCap2, ["0.3.8", "0.3.7"]);

  const cliBeatsEnv = publish(
    t,
    "four-cross-engine",
    ["--max-delta-bases", "4", "--max-cross-engine-bases=1"],
    { ZAN_MAX_CROSS_ENGINE_BASES: "2" },
  );
  publishedLatestLast(cliBeatsEnv);
  assertPublishedDeltas(cliBeatsEnv, ["0.3.8"]);

  for (const badArgs of [
    ["--max-cross-engine-bases", "-1"],
    ["--max-cross-engine-bases", "1.5"],
    ["--max-cross-engine-bases", "abc"],
    ["--max-cross-engine-bases="],
    ["--max-cross-engine-bases"],
  ]) {
    const invalid = publish(t, "ok", badArgs);
    failedBeforeLatest(invalid, /Invalid maxCrossEngineBases/);
  }
  const invalidEnv = publish(t, "ok", [], { ZAN_MAX_CROSS_ENGINE_BASES: "-2" });
  failedBeforeLatest(invalidEnv, /Invalid maxCrossEngineBases/);
});

test("--rollout-percent sets rolloutPercent in both signed manifests, defaults to 100, and rejects values outside 1-100", (t) => {
  const manifests = (result) => ["manifest.json", "latest.json"].map((f) => JSON.parse(fs.readFileSync(path.join(result.tmp, f), "utf8")).rolloutPercent);
  for (const [flags, expected] of [[[], 100], [["--rollout-percent", "10"], 10], [["--rollout-percent=1"], 1], [["--rollout-percent", "100"], 100]]) {
    const staged = publish(t, "ok", flags);
    publishedLatestLast(staged);
    assert.deepEqual(manifests(staged), [expected, expected]);
  }
  for (const badArgs of [...["0", "101", "-1", "1.5", "abc"].map(n => ["--rollout-percent", n]),
                         ["--rollout-percent="], ["--rollout-percent"]]) {
    failedBeforeLatest(publish(t, "ok", badArgs), /Invalid rolloutPercent/);
  }
});

// The fixture's live release is 0.3.8; its immutable manifest carries neither rolloutPercent nor paused.
const live = (fields) => ({ FIXTURE_LIVE: JSON.stringify(fields) });
const setLive = (t, flags, env = {}) => publish(t, "set-live", ["--set-live-rollout", ...flags], env);
function resigned(result) {
  publishedLatestLast(result);
  assert.deepEqual(result.events.filter((event) => /^(wrangler|s3) /.test(event)), ["wrangler latest.json"], "latest.json is the only object written");
  const out = JSON.parse(fs.readFileSync(path.join(result.tmp, "latest.json"), "utf8"));
  assert.equal("publishedAt" in out || "expiresAt" in out, false, "the timestamps are left for the signer to set afresh");
  return out;
}

test("--set-live-rollout changes only rolloutPercent and paused on the live release, and writes only latest.json", (t) => {
  const untouched = { version: "0.3.8", engineVersion: "old", winInstallLayout: "machine-application-v1" };
  const staged = resigned(setLive(t, ["--version", "0.3.8", "--rollout-percent", "25"]));
  assert.equal(staged.rolloutPercent, 25);
  assert.equal("paused" in staged, false);
  const paused = resigned(setLive(t, ["--version", "0.3.8", "--paused", "true"], live({ rolloutPercent: 25 })));
  assert.deepEqual([paused.rolloutPercent, paused.paused], [25, true], "pausing keeps the share");
  const resumed = resigned(setLive(t, ["--version", "0.3.8", "--paused=false", "--rollout-percent=100"], live({ rolloutPercent: 25, paused: true })));
  assert.equal(resumed.rolloutPercent, 100);
  assert.equal("paused" in resumed, false);
  for (const out of [staged, paused, resumed]) {
    const { rolloutPercent, paused: _paused, platforms, ...rest } = out;
    assert.deepEqual(rest, untouched);
    assert.deepEqual(Object.keys(platforms), ["darwin-arm64", "win32-x64"]);
  }
});

test("--set-live-rollout refuses bad input, another version, and a live manifest that is not its signed release, before any write", (t) => {
  const noWrite = (result, reason) => {
    failedBeforeLatest(result, reason);
    assert.deepEqual(result.events.filter((event) => /^(wrangler|s3) /.test(event)), []);
  };
  for (const bad of ["0", "101", "-1", "1.5", "abc"]) {
    noWrite(setLive(t, ["--version", "0.3.8", "--rollout-percent", bad]), /Invalid rolloutPercent/);
  }
  for (const bad of [["--paused", "yes"], ["--paused"], ["--paused="]]) {
    noWrite(setLive(t, ["--version", "0.3.8", ...bad]), /Invalid --paused/);
  }
  noWrite(setLive(t, ["--version", "0.3.8"]), /needs --rollout-percent, --paused, or both/);
  noWrite(setLive(t, ["--version", "latest", "--rollout-percent", "50"]), /Invalid --version/);
  noWrite(setLive(t, ["--version", "0.3.7", "--rollout-percent", "50"]), /the live release is 0\.3\.8, not 0\.3\.7/);
  noWrite(setLive(t, ["--version", "0.3.8", "--rollout-percent", "50", "--dry-run"]), /does not take --dry-run/);
  noWrite(setLive(t, ["--version", "0.3.8", "--rollout-percent", "50"], live({ minBinaryVersion: "0.1.0" })), /diverges from signed immutable/);
  noWrite(setLive(t, ["--version", "0.3.8", "--paused", "true"], live({ revokedKeyIds: ["k1"] })), /revokedKeyIds/);
  // --paused belongs to --set-live-rollout only; renewal takes neither flag.
  noWrite(publish(t, "ok", ["--paused", "true"]), /Invalid --paused/);
  noWrite(publish(t, "renew", ["--rollout-percent", "50"]), /--renew-latest-only re-signs the live manifest as it is/);
  noWrite(publish(t, "renew", ["--set-live-rollout", "--paused", "true"]), /--renew-latest-only re-signs the live manifest as it is/);
});

test("renewal keeps a changed rollout and pause, and still refuses any other difference from the signed release", (t) => {
  const renewal = publish(t, "renew", [], live({ rolloutPercent: 10, paused: true }));
  const renewed = resigned(renewal);
  assert.deepEqual([renewed.rolloutPercent, renewed.paused], [10, true]);
  assert.match(renewal.stdout, /Renewing Zan 0\.3\.8 as it is: rolloutPercent=10 paused=true/, "the run's log says what it kept");
  assert.match(publish(t, "renew").stdout, /Renewing Zan 0\.3\.8 as it is: rolloutPercent=100 paused=false/);
  for (const other of [{ minBinaryVersion: "0.1.0" }, { engineVersion: "new" }, { shellUpdatesPaused: true }, { platforms: {} }]) {
    const refused = publish(t, "renew", [], live({ rolloutPercent: 10, ...other }));
    failedBeforeLatest(refused, /diverges from signed immutable/);
  }
});

test("release.yml refuses a bad rollout_percent in resolve-version, by the rule the publisher applies last", () => {
  const yml = fs.readFileSync(path.join(path.dirname(fileURLToPath(import.meta.url)), "../../.github/workflows/release.yml"), "utf8");
  const check = yml.match(/if \[\[ ! "\$\{INPUT_ROLLOUT_PERCENT\}" =~ (\S+) \]\]; then/);
  assert.ok(check, "resolve-version checks INPUT_ROLLOUT_PERCENT");
  // Before the job has resolved, built, signed, uploaded or tagged anything.
  assert.ok(check.index < yml.indexOf('REUSE_ID=""'), "the check is the first thing resolve-version does");
  assert.match(yml, /INPUT_ROLLOUT_PERCENT: \$\{\{ inputs\.rollout_percent \|\| '100' \}\}/);
  const workflow = new RegExp(check[1]);
  for (let n = 1; n <= 100; n++) {
    assert.ok(workflow.test(String(n)), String(n));
    assert.equal(parseRolloutPercent(String(n)), n);
  }
  for (const bad of ["-1", "0", "101", "", " ", "abc", "1.5", "1e1", "+5", "0x10", "50%", "5 0", "1000"]) {
    assert.equal(workflow.test(bad), false, JSON.stringify(bad));
    assert.throws(() => parseRolloutPercent(bad), /Invalid rolloutPercent/);
  }
  // Stricter than the publisher on spelling only: it never lets through what the publisher would refuse.
  for (const spelled of ["050", " 50", "50 "]) assert.equal(workflow.test(spelled), false, JSON.stringify(spelled));
});

test("same-engine ancestors are not counted against maxCrossEngineBases", (t) => {
  const cap1 = publish(t, "mixed-bases", ["--max-cross-engine-bases", "1"]);
  publishedLatestLast(cap1);
  assertPublishedDeltas(cap1, ["0.3.8", "0.3.7"]);

  const cap0 = publish(t, "mixed-bases", ["--max-cross-engine-bases", "0"]);
  publishedLatestLast(cap0);
  assertPublishedDeltas(cap0, ["0.3.7"]);
});

test("a large delta alone resolves S3 credentials and verifies the upload", (t) => {
  const result = publish(t, "large-delta");
  assert.equal(result.events.filter((event) => event === mapped).length, 1);
  publishedLatestLast(result);
  const upload = result.events.indexOf(`s3 ${largeDelta}`);
  assert.ok(upload >= 0 && result.events.slice(upload + 1).includes(`get ${largeDelta}`));
});

function assertNoLeakedWorkDirs(tmp) {
  const leaked = fs.readdirSync(tmp).filter((name) => name.startsWith("zan-r2-publish-"));
  assert.deepEqual(leaked, [], `leaked temporary publish directories: ${leaked.join(", ")}`);
}

test("manifest renewal waits for its latest PUT and cleans up its work directory", (t) => {
  const renewed = publish(t, "renew");
  publishedLatestLast(renewed);
  assertNoLeakedWorkDirs(renewed.tmp);
  const failure = publish(t, "renew-failure");
  assert.equal(failure.status, 1, failure.stderr);
  assert.match(failure.stderr, /fixture: renewal PUT denied/);
  assert.equal(failure.events.at(-1), "wrangler latest.json");
  assertNoLeakedWorkDirs(failure.tmp);
});

test("async tool build failure paths preserve the original error and clean up only after build exits", (t) => {
  for (const [scenario, reason] of [
    ["bucket-fail-slow-build", /fixture: bucket create denied/],
    ["renew-get-fail-slow-build", /HTTP 503/],
  ]) {
    const result = publish(t, scenario);
    failedBeforeLatest(result, reason);
    assert.ok(result.events.includes("pionc finished"), `${scenario}: must wait for async tool build before cleanup`);
    assertNoLeakedWorkDirs(result.tmp);
  }
  for (const scenario of ["tool-build-fail", "renew-tool-build-fail"]) {
    const result = publish(t, scenario);
    failedBeforeLatest(result, /fixture: pionc build failed/);
    assertNoLeakedWorkDirs(result.tmp);
  }
});

test("a failed immutable PUT never advances latest", (t) => {
  const result = publish(t, "upload-failure");
  failedBeforeLatest(result, /fixture: immutable PUT denied/);
  assert.ok(result.events.some((event) => event.endsWith(".tar.gz") && event.startsWith("wrangler ")));
});

for (const scenario of ["conflict", "manifest-conflict", "changed"]) {
  test(`${scenario} refuses publication before any immutable PUT`, (t) => {
    const result = publish(t, scenario);
    failedBeforeLatest(result, /Refusing to overwrite existing immutable R2/);
    assert.deepEqual(result.events.filter((event) => /^(s3|wrangler) /.test(event)), []);
  });
}

test("reuse verified manifest bytes and skip identical assets", (t) => {
  const result = publish(t, "identical");
  publishedLatestLast(result);
  assert.ok(!result.events.some((event) => /^wrangler .*([.]dmg|manifest[.]json)$/.test(event)));
  assert.equal(JSON.parse(fs.readFileSync(path.join(result.tmp, "latest.json"))).publishedAt, "previous");
});

test("out-of-order workers preserve manifest bytes and resolve Wrangler once", (t) => {
  const reference = publish(t, "mixed-bases", ["--max-cross-engine-bases", "1"]);
  const result = publish(t, "reordered", ["--max-cross-engine-bases", "1"]);
  publishedLatestLast(reference);
  publishedLatestLast(result);
  assertPublishedDeltas(result, ["0.3.8", "0.3.7"]);
  const completed = result.events.filter((event) => event.startsWith("delta "));
  assert.equal(completed[0], "delta win32-x64 0.3.8");
  assert.ok(completed.indexOf("delta darwin-arm64 0.3.7") < completed.indexOf("delta darwin-arm64 0.3.8"));
  assert.ok(result.events.includes("active deltas 2"));
  assert.ok(!result.events.includes("active deltas 3"));
  if (process.platform !== "win32") {
    assert.equal(result.events.filter((event) => event === "resolve wrangler@4.176.2").length, 1);
  }
  for (const name of ["unsigned.json", "manifest.json", "latest.json"]) {
    assert.deepEqual(fs.readFileSync(path.join(result.tmp, name)), fs.readFileSync(path.join(reference.tmp, name)));
  }
});

test("probes and uploads have separate concurrency limits", (t) => {
  const result = publish(t, "limits");
  assert.match(result.stdout, /  extracted  \n/);
  assert.doesNotMatch(result.stdout, /"DeltaSHA256"|^tree$/m);
  publishedLatestLast(result);
  const peak = (kind) => Math.max(...result.events.filter((event) => event.startsWith(`active ${kind} `))
    .map((event) => Number(event.split(" ").at(-1))));
  assert.equal(peak("probes"), 4);
  if (process.platform !== "win32") assert.equal(peak("uploads"), 4);
  assert.ok(result.events.findLastIndex((event) => event.startsWith("get ")) <
    result.events.findIndex((event) => event.startsWith("wrangler ")));
});

test("dry runs avoid writes and development overwrite bypasses immutable probes", (t) => {
  const dry = publish(t, "dry");
  assert.equal(dry.status, 0, dry.stderr);
  assert.match(dry.stdout, /\[dry-run\] R2 PUT .*\/latest.json/);
  assert.ok(!dry.events.some((event) => /^(s3|wrangler|resolve) /.test(event)));
  const overwrite = publish(t, "overwrite");
  publishedLatestLast(overwrite);
  assert.ok(!overwrite.events.some((event) => event.startsWith(`get releases/${version}/`)));
});

test("ADR-011: legacy base without winInstallLayout skips win32-x64 delta while keeping darwin-arm64 delta and stamping winInstallLayout", (t) => {
  const result = publish(t, "legacy-win-layout");
  publishedLatestLast(result);
  assert.deepEqual(result.events.filter((event) => event.startsWith("delta ")), [
    "delta darwin-arm64 0.3.8",
    "delta darwin-arm64 0.3.7",
    "delta darwin-arm64 0.3.6",
  ]);
  for (const filename of ["manifest.json", "latest.json"]) {
    const manifest = JSON.parse(fs.readFileSync(path.join(result.tmp, filename), "utf8"));
    assert.equal(manifest.winInstallLayout, "machine-application-v1", `${filename} winInstallLayout`);
    assert.equal(manifest.platforms["darwin-arm64"].deltas.length, 3, `${filename} darwin-arm64 deltas`);
    assert.deepEqual(manifest.platforms["win32-x64"].deltas, [], `${filename} win32-x64 deltas skipped`);
  }
});

const allBases = (outcome) => ({ "0.3.8": outcome, "0.3.7": outcome, "0.3.6": outcome });

function publishWithSummary(t, scenario) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-summary-test-"));
  t.after(() => fs.rmSync(dir, { recursive: true, force: true }));
  const result = publish(t, scenario, ["--summary-file", path.join(dir, "summary.json")]);
  publishedLatestLast(result);
  return { result, summary: JSON.parse(fs.readFileSync(path.join(dir, "summary.json"), "utf8")) };
}

function winDeltaBases(result) {
  return ["manifest.json", "latest.json"].map((filename) =>
    JSON.parse(fs.readFileSync(path.join(result.tmp, filename), "utf8")).platforms["win32-x64"].deltas.map((d) => d.fromVersion));
}

for (const [scenario, outcome] of [
  ["win-delta-over-setup", "published-not-for-drill"], ["win-delta-too-large", "too-large"],
  ["legacy-win-layout", "layout-change"],
]) {
  test(scenario + " reports " + outcome, (t) => {
    const { result, summary } = publishWithSummary(t, scenario);
    if (outcome === "published-not-for-drill") assertPublishedDeltas(result, ["0.3.8", "0.3.7", "0.3.6"]);
    else assert.deepEqual(winDeltaBases(result), [[], []]);
    assert.deepEqual(summary.deltaOutcomes, { "darwin-arm64": allBases("published"), "win32-x64": allBases(outcome) });
  });
}

for (const [scenario, reported] of [["win-delta-fail"], ["win-delta-size-missing", "undefined"],
                                    ["win-delta-size-zero", "0"], ["win-delta-size-text", '"1"']]) {
  test(scenario + " reports a failed delta and keeps the other bases", (t) => {
    const { result, summary } = publishWithSummary(t, scenario);
    if (reported) assert.ok(result.stderr.includes(`::warning::Delta generation failed for win32-x64 from 0.3.8: the delta tool reported DeltaSize ${reported}`), result.stderr);
    else assert.match(result.stderr, /::warning::Delta generation failed for win32-x64 from 0\.3\.8: .*fixture: delta tool crashed/);
    assert.deepEqual(winDeltaBases(result), [["0.3.7", "0.3.6"], ["0.3.7", "0.3.6"]]);
    assert.deepEqual(summary.deltaOutcomes, { "darwin-arm64": allBases("published"),
      "win32-x64": { "0.3.8": "failed", "0.3.7": "published", "0.3.6": "published" } });
  });
}

test("delta self-replay verifies every generated .zdelta before upload and fails closed on apply-delta error or tree-hash mismatch", (t) => {
  const ok = publish(t, "ok");
  publishedLatestLast(ok);
  const firstUploadIdx = ok.events.findIndex((event) => /^(s3|wrangler) releases\//.test(event));
  assert.ok(firstUploadIdx >= 0);
  const replayApplies = ok.events.filter((event) => event.startsWith("apply-delta "));
  const replayHashes = ok.events.filter((event) => event.startsWith("replay-tree-hash "));
  assert.deepEqual(replayApplies.sort(), [
    "apply-delta darwin-arm64-from-0.3.6.zdelta",
    "apply-delta darwin-arm64-from-0.3.7.zdelta",
    "apply-delta darwin-arm64-from-0.3.8.zdelta",
    "apply-delta win32-x64-from-0.3.6.zdelta",
    "apply-delta win32-x64-from-0.3.7.zdelta",
    "apply-delta win32-x64-from-0.3.8.zdelta",
  ]);
  assert.deepEqual(replayHashes.sort(), [
    "replay-tree-hash darwin-arm64 replay-darwin-arm64-0.3.6",
    "replay-tree-hash darwin-arm64 replay-darwin-arm64-0.3.7",
    "replay-tree-hash darwin-arm64 replay-darwin-arm64-0.3.8",
    "replay-tree-hash win32-x64 replay-win32-x64-0.3.6",
    "replay-tree-hash win32-x64 replay-win32-x64-0.3.7",
    "replay-tree-hash win32-x64 replay-win32-x64-0.3.8",
  ]);
  assert.ok(
    ok.events.findLastIndex((event) => event.startsWith("replay-tree-hash ")) < firstUploadIdx,
    "every delta self-replay must finish before any release object upload",
  );
  assertNoLeakedWorkDirs(ok.tmp);

  const applyFail = publish(t, "delta-replay-apply-fail");
  failedBeforeLatest(applyFail, /Delta replay verification failed for win32-x64 \(0\.3\.8 -> 0\.4\.0\):.*fixture: apply-delta failed/);
  assert.deepEqual(
    applyFail.events.filter((event) => /^(s3|wrangler) releases\//.test(event)),
    [],
    "apply-delta failure must abort before uploading any release object",
  );
  assertNoLeakedWorkDirs(applyFail.tmp);

  const hashMismatch = publish(t, "delta-replay-hash-mismatch");
  failedBeforeLatest(hashMismatch, /Delta replay verification failed for win32-x64 \(0\.3\.8 -> 0\.4\.0\): tree-hash mismatch .*got corrupted-tree-hash, expected tree/);
  assert.deepEqual(
    hashMismatch.events.filter((event) => /^(s3|wrangler) releases\//.test(event)),
    [],
    "tree-hash mismatch must abort before uploading any release object",
  );
  assertNoLeakedWorkDirs(hashMismatch.tmp);
});

test("wrangler is pinned to an exact version and never receives ZAN_UPDATE_SIGNING_KEY", (t) => {
  const pubSrc = fs.readFileSync(entry, "utf8");
  assert.doesNotMatch(pubSrc, /wrangler@4(?![0-9.])/, "publish-r2-release.mjs must not use unpinned wrangler@4");
  assert.match(pubSrc, /wrangler@4\.\d+\.\d+/, "publish-r2-release.mjs must pin an exact wrangler 4.x.y version");
  const pagesYml = fs.readFileSync(new URL("../../.github/workflows/pages.yml", import.meta.url), "utf8");
  assert.doesNotMatch(pagesYml, /wrangler@4(?![0-9.])/, "pages.yml must not use unpinned wrangler@4");
  const result = publish(t, "ok");
  publishedLatestLast(result);
  if (process.platform !== "win32") {
    assert.ok(result.events.includes("resolve wrangler@4.176.2"), "resolved pinned wrangler version");
  }
  const renew = publish(t, "renew");
  publishedLatestLast(renew);
});

test("--summary-file atomically records published version, verified previousVersion, and deltaBases", (t) => {
  const outDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-summary-test-"));
  t.after(() => fs.rmSync(outDir, { recursive: true, force: true }));

  const withPrevPath = path.join(outDir, "with-prev.json");
  const withPrev = publish(t, "ok", ["--summary-file", withPrevPath]);
  publishedLatestLast(withPrev);
  assert.deepEqual(JSON.parse(fs.readFileSync(withPrevPath, "utf8")), {
    version,
    previousVersion: "0.3.8",
    deltaBases: ["0.3.8", "0.3.7", "0.3.6"],
    deltaOutcomes: { "darwin-arm64": allBases("published"), "win32-x64": allBases("published") },
  });

  const noPrevPath = path.join(outDir, "no-prev.json");
  const noPrev = publish(t, "no-prev", ["--summary-file", noPrevPath]);
  publishedLatestLast(noPrev);
  assert.deepEqual(JSON.parse(fs.readFileSync(noPrevPath, "utf8")), {
    version,
    previousVersion: "",
    deltaBases: [],
    deltaOutcomes: { "darwin-arm64": {}, "win32-x64": {} },
  });

  const samePrevPath = path.join(outDir, "same-prev.json");
  const samePrev = publish(t, "same-prev", ["--allow-same-version", "--summary-file", samePrevPath]);
  publishedLatestLast(samePrev);
  assert.deepEqual(JSON.parse(fs.readFileSync(samePrevPath, "utf8")), {
    version,
    previousVersion: "",
    deltaBases: [],
    deltaOutcomes: { "darwin-arm64": {}, "win32-x64": {} },
  });

  const drySummaryPath = path.join(outDir, "dry.json");
  const dry = publish(t, "dry", ["--summary-file", drySummaryPath]);
  assert.equal(dry.status, 0, dry.stderr);
  assert.equal(fs.existsSync(drySummaryPath), false, "dry-run must not write --summary-file");

  const dirTarget = path.join(outDir, "existing-dir");
  fs.mkdirSync(dirTarget);
  const failedSummary = publish(t, "ok", ["--summary-file", dirTarget]);
  publishedLatestLast(failedSummary);
  assert.match(
    `${failedSummary.stdout}\n${failedSummary.stderr}`,
    /::warning::Published Zan 0\.4\.0 to R2, but failed to write summary file .*:/,
  );
  assert.ok(fs.statSync(dirTarget).isDirectory(), "existing directory target must remain intact");

  const leftovers = fs.readdirSync(outDir).filter((name) => name.includes(".tmp."));
  assert.deepEqual(leftovers, [], `leftover temp summary files: ${leftovers.join(", ")}`);
});
