import assert from "node:assert/strict";
import { execFileSync } from "node:child_process";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";
import { buildBazelRemoteConfig, probeR2BucketAccess, signR2HeadRequest } from "./r2-bazel-remote.mjs";

const ACCOUNT = "0123456789abcdef0123456789abcdef";
const TOKEN_ID = "fedcba9876543210fedcba9876543210";
const SCRIPT_PATH = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "r2-bazel-remote.mjs");

test("buildBazelRemoteConfig omits S3 flags without credentials and keeps secrets strictly in env when configured", () => {
  const localOnly = buildBazelRemoteConfig({ dir: "/var/cache/bazel-remote" });
  assert.deepEqual(localOnly, {
    args: [
      "--dir",
      "/var/cache/bazel-remote",
      "--max_size",
      "25",
      "--grpc_address",
      "127.0.0.1:9092",
      "--http_address",
      "127.0.0.1:9090",
    ],
    env: {},
  });

  const accessKeyId = "AKIA_TEST_CACHE_KEY_ID";
  const secretAccessKey = "SUPER_SECRET_R2_CACHE_KEY_VALUE";
  const withR2 = buildBazelRemoteConfig({
    dir: "/var/cache/bazel-remote",
    maxSizeGiB: 40,
    grpcAddress: "127.0.0.1:19092",
    httpAddress: "127.0.0.1:19090",
    accountId: ACCOUNT,
    bucket: "zan-build-cache",
    s3Credentials: { accessKeyId, secretAccessKey },
  });

  assert.deepEqual(withR2.args, [
    "--dir",
    "/var/cache/bazel-remote",
    "--max_size",
    "40",
    "--grpc_address",
    "127.0.0.1:19092",
    "--http_address",
    "127.0.0.1:19090",
    "--s3.endpoint",
    `${ACCOUNT}.r2.cloudflarestorage.com`,
    "--s3.bucket",
    "zan-build-cache",
    "--s3.auth_method",
    "access_key",
    "--s3.region",
    "auto",
  ]);
  assert.equal(withR2.env.BAZEL_REMOTE_S3_ACCESS_KEY_ID, accessKeyId);
  assert.equal(withR2.env.BAZEL_REMOTE_S3_SECRET_ACCESS_KEY, secretAccessKey);

  // Hard security invariant: credentials must never appear anywhere in argv.
  const joinedArgs = withR2.args.join(" ");
  assert.equal(joinedArgs.includes(accessKeyId), false);
  assert.equal(joinedArgs.includes(secretAccessKey), false);
  assert.equal(joinedArgs.includes("access_key_id"), false);
  assert.equal(joinedArgs.includes("secret_access_key"), false);
});

test("signR2HeadRequest produces a deterministic AWS SigV4 HEAD request for R2", () => {
  const req = signR2HeadRequest({
    accountId: ACCOUNT,
    bucket: "zan-build-cache",
    accessKeyId: "ak_example",
    secretAccessKey: "sk_example",
    now: new Date("2026-12-19T08:00:00.000Z"),
  });
  assert.equal(req.method, "HEAD");
  assert.equal(req.url, `https://${ACCOUNT}.r2.cloudflarestorage.com/zan-build-cache`);
  assert.equal(req.headers["x-amz-date"], "20261219T080000Z");
  assert.equal(
    req.headers["x-amz-content-sha256"],
    "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
  );
  assert.match(
    req.headers.Authorization,
    /^AWS4-HMAC-SHA256 Credential=ak_example\/20261219\/auto\/s3\/aws4_request, SignedHeaders=host;x-amz-content-sha256;x-amz-date, Signature=[0-9a-f]{64}$/,
  );
});

test("probeR2BucketAccess returns ok on HTTP 200 and prioritizes R2_CACHE_* credentials", async () => {
  const calls = [];
  const res = await probeR2BucketAccess({
    env: {
      CLOUDFLARE_ACCOUNT_ID: ACCOUNT,
      R2_CACHE_ACCESS_KEY_ID: "cache_ak",
      R2_CACHE_SECRET_ACCESS_KEY: "cache_sk",
      R2_ACCESS_KEY_ID: "fallback_ak",
      R2_SECRET_ACCESS_KEY: "fallback_sk",
      CLOUDFLARE_API_TOKEN: "ignored_token",
    },
    bucket: "zan-build-cache",
    fetchImpl: async (url, init) => {
      calls.push({ url, init });
      return new Response(null, { status: 200 });
    },
  });
  assert.deepEqual(res, {
    status: "ok",
    httpStatus: 200,
    source: "r2-cache-key-pair",
    detail: "bucket accessible",
  });
  assert.equal(calls.length, 1);
  assert.equal(calls[0].url, `https://${ACCOUNT}.r2.cloudflarestorage.com/zan-build-cache`);
  assert.equal(calls[0].init.method, "HEAD");
  assert.ok(calls[0].init.headers.Authorization.includes("Credential=cache_ak/"));
});

test("probeR2BucketAccess returns denied on HTTP 403 and supports API token derivation via resolveS3Credentials", async () => {
  const urls = [];
  const res = await probeR2BucketAccess({
    env: {
      CLOUDFLARE_ACCOUNT_ID: ACCOUNT,
      ZAN_ENGINE_CF_API_TOKEN: "cf-api-token-secret",
    },
    bucket: "zan-build-cache",
    fetchImpl: async (url, init) => {
      urls.push({ url, method: init.method });
      if (url.includes("/user/tokens/verify")) {
        return new Response(JSON.stringify({ success: true, result: { id: TOKEN_ID, status: "active" } }), {
          status: 200,
        });
      }
      return new Response(null, { status: 403 });
    },
  });
  assert.deepEqual(res, {
    status: "denied",
    httpStatus: 403,
    source: "api-token",
    detail: "HTTP 403",
  });
  assert.equal(urls.length, 2);
  assert.equal(urls[1].method, "HEAD");
});

test("probeR2BucketAccess returns unconfigured when account or credentials are absent", async () => {
  const never = async () => {
    throw new Error("must not fetch when unconfigured");
  };
  assert.deepEqual(await probeR2BucketAccess({ env: {}, fetchImpl: never }), {
    status: "unconfigured",
    httpStatus: 0,
    source: "none",
    detail: "missing CLOUDFLARE_ACCOUNT_ID",
  });
  assert.deepEqual(await probeR2BucketAccess({ env: { CLOUDFLARE_ACCOUNT_ID: ACCOUNT }, fetchImpl: never }), {
    status: "unconfigured",
    httpStatus: 0,
    source: "none",
    detail: "missing R2 credentials",
  });
});

test("probeR2BucketAccess redacts any secrets from error details", async () => {
  const secretKey = "TOP_SECRET_VALUE_12345";
  const res = await probeR2BucketAccess({
    env: {
      CLOUDFLARE_ACCOUNT_ID: ACCOUNT,
      R2_CACHE_ACCESS_KEY_ID: "CACHE_AK_999",
      R2_CACHE_SECRET_ACCESS_KEY: secretKey,
    },
    fetchImpl: async () => {
      throw new Error(`network failure with CACHE_AK_999 and ${secretKey}`);
    },
  });
  assert.equal(res.status, "error");
  assert.equal(res.httpStatus, 0);
  assert.equal(res.source, "r2-cache-key-pair");
  assert.equal(res.detail.includes(secretKey), false);
  assert.equal(res.detail.includes("CACHE_AK_999"), false);
  assert.ok(res.detail.includes("[REDACTED]"));
});

test("CLI --probe prints a single redacted summary line", () => {
  const out = execFileSync(process.execPath, [SCRIPT_PATH, "--probe", "--bucket", "zan-build-cache"], {
    env: { PATH: process.env.PATH || "" },
    encoding: "utf8",
  }).trim();
  assert.equal(out, "R2_CACHE_ACCESS=unconfigured source=none http=0");
});
