import assert from "node:assert/strict";
import crypto from "node:crypto";
import test from "node:test";
import {
  CF_R2_OBJECT_NOT_FOUND_CODE,
  buildR2ObjectRequest,
  ensureR2BucketIdempotent,
  fetchR2JsonObject,
  isExplicitObjectNotFound,
  probeR2Object,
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
