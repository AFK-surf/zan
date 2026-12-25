import assert from "node:assert/strict";
import crypto from "node:crypto";
import test from "node:test";
import {
  CF_R2_OBJECT_NOT_FOUND_CODE,
  DEFAULT_MAX_CROSS_ENGINE_BASES,
  WIN_INSTALL_LAYOUT,
  buildR2ObjectRequest,
  drillFullSize,
  ensureR2BucketIdempotent,
  fetchR2JsonObject,
  fetchWithNetworkRetry,
  isExplicitObjectNotFound,
  parseMaxCrossEngineBases,
  probeR2Object,
  selectDeltaBaseVersions,
  shouldGenerateDeltaForBase,
  updaterTakesDelta,
} from "./r2-state.mjs";

const CF_OPTS = {
  dryRun: false,
  accountId: "0367b0648b476f564267fd6f4c2d515e",
  apiToken: "test-token",
  bucket: "zan-releases",
};

function cf404(code, message) {
  return new Response(
    JSON.stringify({ success: false, errors: [{ code, message }], messages: [], result: null }),
    { status: 404, headers: { "Content-Type": "application/json" } },
  );
}

test("buildR2ObjectRequest always uses documented GET and encodes path segments without escaping slashes", () => {
  const req = buildR2ObjectRequest("releases/0.3.5/Zan-0.3.5-darwin-arm64.dmg", CF_OPTS);
  assert.equal(req.init.method, "GET");
  assert.equal(req.isCfApi, true);
  assert.equal(
    req.url,
    "https://api.cloudflare.com/client/v4/accounts/0367b0648b476f564267fd6f4c2d515e/r2/buckets/zan-releases/objects/releases/0.3.5/Zan-0.3.5-darwin-arm64.dmg",
  );
});

test("buildR2ObjectRequest dry runs read the public feed on zan.bz by default", () => {
  const req = buildR2ObjectRequest("latest.json", { dryRun: true });
  assert.equal(req.url, "https://zan.bz/r/latest.json");
  assert.equal(req.isCfApi, false);
});

test("isExplicitObjectNotFound accepts CF code 10007 and rejects route-level 404 (code 7003) or HTML", () => {
  assert.equal(
    isExplicitObjectNotFound(404, JSON.stringify({ success: false, errors: [{ code: CF_R2_OBJECT_NOT_FOUND_CODE }] }), true),
    true,
  );
  assert.equal(
    isExplicitObjectNotFound(404, JSON.stringify({ success: false, errors: [{ code: 7003, message: "Could not route" }] }), true),
    false,
  );
  // Reject coerced non-number codes, empty arrays, and mixed error lists containing non-10007 errors.
  assert.equal(
    isExplicitObjectNotFound(404, JSON.stringify({ success: false, errors: [{ code: "10007" }] }), true),
    false,
  );
  assert.equal(
    isExplicitObjectNotFound(404, JSON.stringify({ success: false, errors: [{ code: [10007] }] }), true),
    false,
  );
  assert.equal(
    isExplicitObjectNotFound(404, JSON.stringify({ success: false, errors: [] }), true),
    false,
  );
  assert.equal(
    isExplicitObjectNotFound(404, JSON.stringify({ success: false, errors: [{ code: 10007 }, { code: 7003 }] }), true),
    false,
  );
  assert.equal(isExplicitObjectNotFound(404, "<html>Not Found</html>", true), false);
  assert.equal(isExplicitObjectNotFound(404, "", true), false);
  assert.equal(isExplicitObjectNotFound(404, "Not Found", false), true);
});

test("fetchR2JsonObject returns {found:false} ONLY on CF 10007 and rejects 200 null/false/0/array/bad-json and 403/405/503/route-404", async () => {
  const missing = await fetchR2JsonObject(
    "latest.json",
    CF_OPTS,
    async () => cf404(10007, "The specified key does not exist."),
  );
  assert.deepEqual(missing, { found: false });

  const valid = await fetchR2JsonObject(
    "latest.json",
    CF_OPTS,
    async () => new Response(JSON.stringify({ schemaVersion: 1, signed: "abc" }), { status: 200 }),
  );
  assert.equal(valid.found, true);
  assert.equal(valid.value.schemaVersion, 1);

  for (const badBody of ["null", "false", "0", '""', "[]", "{bad"]) {
    await assert.rejects(
      () => fetchR2JsonObject("latest.json", CF_OPTS, async () => new Response(badBody, { status: 200 })),
      /non-object JSON|invalid JSON/,
      `HTTP 200 with ${badBody} must throw rather than look empty`,
    );
  }

  for (const status of [204, 206, 403, 405, 500, 503]) {
    await assert.rejects(
      () => fetchR2JsonObject("latest.json", CF_OPTS, async () => new Response(status === 204 ? null : '{"schemaVersion":1}', { status })),
      new RegExp(`HTTP ${status}`),
    );
  }

  await assert.rejects(
    () => fetchR2JsonObject("latest.json", CF_OPTS, async () => cf404(7003, "Could not route")),
    /ambiguous HTTP 404/,
  );
});

test("probeR2Object uses single GET, streams sha256+size on 200, returns {found:false} on 10007, fails closed on 405/route-404", async () => {
  let calls = 0;
  const payload = Buffer.from("signed-dmg-bytes-v035");
  const expectedSha = crypto.createHash("sha256").update(payload).digest("hex");

  const hit = await probeR2Object("releases/0.3.5/Zan-0.3.5-darwin-arm64.dmg", CF_OPTS, async (_url, init) => {
    calls += 1;
    assert.equal(init.method, "GET");
    return new Response(payload, { status: 200 });
  });
  assert.equal(calls, 1);
  assert.deepEqual(hit, { found: true, sha256: expectedSha, size: payload.length });

  const miss = await probeR2Object("releases/0.3.5/Zan-0.3.5-darwin-arm64.dmg", CF_OPTS, async () =>
    cf404(10007, "The specified key does not exist."),
  );
  assert.deepEqual(miss, { found: false });

  for (const status of [204, 206, 405]) {
    await assert.rejects(
      () => probeR2Object("releases/0.3.5/Zan-0.3.5-darwin-arm64.dmg", CF_OPTS, async () => new Response(status === 204 ? null : "part", { status })),
      new RegExp(`HTTP ${status}`),
    );
  }
  await assert.rejects(
    () => probeR2Object("releases/0.3.5/Zan-0.3.5-darwin-arm64.dmg", CF_OPTS, async () => cf404(7003, "Could not route")),
    /ambiguous HTTP 404/,
  );
});

test("ensureR2BucketIdempotent tolerates concurrent bucket creation race and fails if second info check still fails", () => {
  let infoCalls = 0;
  const resRace = ensureR2BucketIdempotent("zan-releases", {
    dryRun: false,
    bucketExists: () => ++infoCalls >= 2,
    createBucket: () => {
      throw new Error("409 Bucket already exists");
    },
  });
  assert.equal(resRace, "created-concurrently");

  assert.throws(
    () =>
      ensureR2BucketIdempotent("zan-releases", {
        dryRun: false,
        bucketExists: () => false,
        createBucket: () => {
          throw new Error("403 Forbidden");
        },
      }),
    /403 Forbidden/,
  );
});

const NO_WAIT = { delaysMs: [0, 1, 1, 1], sleep: async () => {} };

function epipe() {
  return new TypeError("fetch failed", { cause: Object.assign(new Error("write EPIPE"), { code: "EPIPE" }) });
}

test("probeR2Object retries a request that throws before a response (stale pooled connection) and then reads the object", async () => {
  let calls = 0;
  const body = Buffer.from("zdelta-bytes");
  const fetchImpl = async () => {
    calls += 1;
    if (calls === 1) throw epipe();
    return new Response(body, { status: 200 });
  };
  const probe = await probeR2Object("releases/0.4.0/a.zdelta", { ...CF_OPTS, networkRetry: NO_WAIT }, fetchImpl);
  assert.equal(calls, 2);
  assert.deepEqual(probe, { found: true, sha256: crypto.createHash("sha256").update(body).digest("hex"), size: body.length });
});

test("network retry gives up after its attempts and rethrows the last error", async () => {
  let calls = 0;
  const fetchImpl = async () => {
    calls += 1;
    throw epipe();
  };
  await assert.rejects(() => fetchR2JsonObject("latest.json", { ...CF_OPTS, networkRetry: NO_WAIT }, fetchImpl), /fetch failed/);
  assert.equal(calls, 4);
});

test("network retry never retries an HTTP response: 503 and ambiguous 404 still fail closed on the first response", async () => {
  for (const mk of [() => new Response("busy", { status: 503 }), () => cf404(7003, "Could not route")]) {
    let calls = 0;
    const fetchImpl = async () => {
      calls += 1;
      return mk();
    };
    await assert.rejects(() => probeR2Object("releases/0.4.0/a.zdelta", { ...CF_OPTS, networkRetry: NO_WAIT }, fetchImpl));
    assert.equal(calls, 1);
  }
});

test("fetchWithNetworkRetry waits the given delays between attempts", async () => {
  const slept = [];
  let calls = 0;
  const res = await fetchWithNetworkRetry(
    async () => {
      calls += 1;
      if (calls < 3) throw epipe();
      return new Response("ok", { status: 200 });
    },
    "https://example.invalid/x",
    { method: "GET" },
    { delaysMs: [0, 10, 30, 90], sleep: async (ms) => slept.push(ms) },
  );
  assert.equal(res.status, 200);
  assert.deepEqual(slept, [10, 30]);
});

test("parseMaxCrossEngineBases defaults to 3, accepts non-negative integers, and rejects invalid values", () => {
  assert.equal(DEFAULT_MAX_CROSS_ENGINE_BASES, 3);
  assert.equal(parseMaxCrossEngineBases(undefined), 3);
  assert.equal(parseMaxCrossEngineBases(null), 3);
  assert.equal(parseMaxCrossEngineBases("0"), 0);
  assert.equal(parseMaxCrossEngineBases(0), 0);
  assert.equal(parseMaxCrossEngineBases(" 2 "), 2);
  for (const bad of ["", "  ", "-1", "1.5", "abc", "NaN", "Infinity", "1e2"]) {
    assert.throws(() => parseMaxCrossEngineBases(bad), /Invalid maxCrossEngineBases/);
  }
});

test("selectDeltaBaseVersions caps cross-engine bases at limit while leaving same-engine bases uncapped", () => {
  const bases = [
    { version: "0.5.23", engineVersion: "eng-old-3" },
    { version: "0.5.22", engineVersion: "eng-old-2" },
    { version: "0.5.21", engineVersion: "eng-old-1" },
    { version: "0.5.20", engineVersion: "eng-old-0" },
  ];
  const def = selectDeltaBaseVersions(bases, "eng-new");
  assert.deepEqual(def.selected.map((b) => b.version), ["0.5.23", "0.5.22", "0.5.21"]);
  assert.deepEqual(def.skipped.map((b) => b.version), ["0.5.20"]);

  const mixed = [
    { version: "0.5.24", engineVersion: "eng-old-2" },
    { version: "0.5.23", engineVersion: "eng-new" },
    { version: "0.5.22", engineVersion: "eng-old-1" },
    { version: "0.5.21", engineVersion: "eng-new" },
  ];
  const cap1 = selectDeltaBaseVersions(mixed, "eng-new", 1);
  assert.deepEqual(cap1.selected.map((b) => b.version), ["0.5.24", "0.5.23", "0.5.21"]);
  assert.deepEqual(cap1.skipped.map((b) => b.version), ["0.5.22"]);

  const cap0 = selectDeltaBaseVersions(mixed, "eng-new", 0);
  assert.deepEqual(cap0.selected.map((b) => b.version), ["0.5.23", "0.5.21"]);
  assert.deepEqual(cap0.skipped.map((b) => b.version), ["0.5.24", "0.5.22"]);
});

test("a delta is published by the archive's 4/5 rule and counts for the drill by the drill install's", () => {
  // Zan 0.5.24 sizes: zip 237,484,603 B, Setup.exe 175,975,592 B, tar.gz 187,999,249 B.
  const zip = 237484603;
  const setup = drillFullSize("win32-x64", { archiveSize: zip, installerSize: 175975592 });
  assert.equal(setup, 175975592);
  assert.equal(drillFullSize("win32-x64", { archiveSize: zip, installerSize: 0 }), zip);
  assert.equal(drillFullSize("darwin-arm64", { archiveSize: 187999249, installerSize: 191000674 }), 187999249);
  // Between 4/5 of Setup.exe (140,780,473 B) and 4/5 of the zip (189,987,682 B): per-user installs take it,
  // machine installs do not.
  assert.equal(updaterTakesDelta(150000000, zip), true);
  assert.equal(updaterTakesDelta(150000000, setup), false);
  assert.equal(updaterTakesDelta(140780472, setup), true);
  assert.equal(updaterTakesDelta(140780473, setup), false);
  assert.equal(updaterTakesDelta(189987681, zip), true);
  assert.equal(updaterTakesDelta(189987682, zip), false);
  // 0.5.24's own Windows delta, 208,496,641 B: no updater takes it.
  assert.equal(updaterTakesDelta(208496641, zip), false);
  // eligible_delta (update_workflow.pion): cutoff = full / 5 * 4 + full % 5 * 4 / 5 in integers, delta < cutoff.
  for (const full of [0, 1, 4, 5, 6, 7, 9, 10, 175975592]) {
    const cutoff = Math.floor(full / 5) * 4 + Math.floor(((full % 5) * 4) / 5);
    for (const delta of [0, cutoff - 1, cutoff, cutoff + 1]) {
      assert.equal(updaterTakesDelta(delta, full), delta > 0 && delta < cutoff, `delta ${delta} of ${full}`);
    }
  }
});

test("ADR-011: shouldGenerateDeltaForBase skips win32-x64 for legacy and v2 bases while keeping darwin-arm64 and v1 bases", () => {
  const legacyBase = { version: "0.5.14", platforms: { "darwin-arm64": {}, "win32-x64": {} } };
  const v2Base = { version: "0.5.14", winInstallLayout: "machine-versioned-v2" };
  const fixedBase = { version: "0.5.15", winInstallLayout: WIN_INSTALL_LAYOUT };

  assert.equal(shouldGenerateDeltaForBase(legacyBase, "win32-x64"), false);
  assert.equal(shouldGenerateDeltaForBase(legacyBase, "darwin-arm64"), true);
  assert.equal(shouldGenerateDeltaForBase(v2Base, "win32-x64"), false);
  assert.equal(shouldGenerateDeltaForBase(v2Base, "darwin-arm64"), true);
  assert.equal(shouldGenerateDeltaForBase(fixedBase, "win32-x64"), true);
  assert.equal(shouldGenerateDeltaForBase(fixedBase, "darwin-arm64"), true);
});
