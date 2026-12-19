#!/usr/bin/env node
// Pure Node ESM helper for configuring bazel-remote with a Cloudflare R2 S3 backend
// and probing R2 bucket access via AWS SigV4 without leaking credentials in argv or logs.
import crypto from "node:crypto";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { resolveS3Credentials } from "../../scripts/release/r2-s3.mjs";

const DEFAULT_BUCKET = "zan-build-cache";
const ACCOUNT_ID_RE = /^[0-9a-f]{32}$/i;
const EMPTY_SHA256 = crypto.createHash("sha256").update("").digest("hex");

function hmac(key, data) {
  return crypto.createHmac("sha256", key).update(data, "utf8").digest();
}

function sha256Hex(data) {
  return crypto.createHash("sha256").update(data, "utf8").digest("hex");
}

function formatAmzDate(date) {
  return date.toISOString().replace(/[:-]|\.\d{3}/g, "");
}

function redactSecrets(text, secrets) {
  let out = String(text || "");
  for (const s of secrets) {
    if (s) out = out.split(s).join("[REDACTED]");
  }
  return out;
}

export function buildBazelRemoteConfig({
  dir,
  maxSizeGiB = 25,
  grpcAddress = "127.0.0.1:9092",
  httpAddress = "127.0.0.1:9090",
  accountId = "",
  bucket = DEFAULT_BUCKET,
  s3Credentials = null,
} = {}) {
  if (!dir || typeof dir !== "string") {
    throw new Error("dir is required for bazel-remote");
  }
  if (!Number.isSafeInteger(maxSizeGiB) || maxSizeGiB < 1) {
    throw new Error(`Invalid maxSizeGiB: ${maxSizeGiB}`);
  }

  const args = [
    "--dir",
    dir,
    "--max_size",
    String(maxSizeGiB),
    "--grpc_address",
    grpcAddress,
    "--http_address",
    httpAddress,
  ];
  const env = {};

  if (accountId && s3Credentials) {
    if (!ACCOUNT_ID_RE.test(accountId)) {
      throw new Error("accountId must be a 32-hex Cloudflare account id");
    }
    if (!s3Credentials.accessKeyId || !s3Credentials.secretAccessKey) {
      throw new Error("s3Credentials must include accessKeyId and secretAccessKey");
    }
    if (!bucket) {
      throw new Error("bucket is required when configuring R2 S3 backend");
    }
    args.push(
      "--s3.endpoint",
      `${accountId}.r2.cloudflarestorage.com`,
      "--s3.bucket",
      bucket,
      "--s3.auth_method",
      "access_key",
      "--s3.region",
      "auto",
    );
    // Keep credentials strictly in child environment variables so `ps` never exposes them.
    env.BAZEL_REMOTE_S3_ACCESS_KEY_ID = s3Credentials.accessKeyId;
    env.BAZEL_REMOTE_S3_SECRET_ACCESS_KEY = s3Credentials.secretAccessKey;
  }

  return { args, env };
}

export function signR2HeadRequest({ accountId, bucket, accessKeyId, secretAccessKey, now = new Date() }) {
  if (!ACCOUNT_ID_RE.test(accountId || "")) {
    throw new Error("accountId must be a 32-hex Cloudflare account id");
  }
  if (!bucket || typeof bucket !== "string") {
    throw new Error("bucket is required");
  }
  if (!accessKeyId || !secretAccessKey) {
    throw new Error("accessKeyId and secretAccessKey are required");
  }

  const host = `${accountId}.r2.cloudflarestorage.com`;
  const canonicalUri = `/${encodeURIComponent(bucket)}`;
  const region = "auto";
  const service = "s3";
  const amzDate = formatAmzDate(now);
  const dateStamp = amzDate.slice(0, 8);
  const signedHeaders = "host;x-amz-content-sha256;x-amz-date";
  const canonicalHeaders = `host:${host}\nx-amz-content-sha256:${EMPTY_SHA256}\nx-amz-date:${amzDate}\n`;
  const canonicalRequest = ["HEAD", canonicalUri, "", canonicalHeaders, signedHeaders, EMPTY_SHA256].join("\n");
  const credentialScope = `${dateStamp}/${region}/${service}/aws4_request`;
  const stringToSign = ["AWS4-HMAC-SHA256", amzDate, credentialScope, sha256Hex(canonicalRequest)].join("\n");

  const kDate = hmac(`AWS4${secretAccessKey}`, dateStamp);
  const kRegion = hmac(kDate, region);
  const kService = hmac(kRegion, service);
  const kSigning = hmac(kService, "aws4_request");
  const signature = crypto.createHmac("sha256", kSigning).update(stringToSign, "utf8").digest("hex");

  return {
    url: `https://${host}${canonicalUri}`,
    method: "HEAD",
    headers: {
      "x-amz-date": amzDate,
      "x-amz-content-sha256": EMPTY_SHA256,
      Authorization: `AWS4-HMAC-SHA256 Credential=${accessKeyId}/${credentialScope}, SignedHeaders=${signedHeaders}, Signature=${signature}`,
    },
  };
}

export async function probeR2BucketAccess({ env = process.env, bucket = DEFAULT_BUCKET, fetchImpl = fetch } = {}) {
  const accountId = (env.CLOUDFLARE_ACCOUNT_ID || env.ZAN_ENGINE_CF_ACCOUNT_ID || "").trim();
  const cacheKeyId = (env.R2_CACHE_ACCESS_KEY_ID || "").trim();
  const cacheSecret = (env.R2_CACHE_SECRET_ACCESS_KEY || "").trim();
  const apiToken = (env.CLOUDFLARE_API_TOKEN || env.ZAN_ENGINE_CF_API_TOKEN || "").trim();
  const secretsToRedact = [
    cacheKeyId,
    cacheSecret,
    env.R2_ACCESS_KEY_ID || "",
    env.R2_SECRET_ACCESS_KEY || "",
    apiToken,
  ];

  if (!accountId) {
    return { status: "unconfigured", httpStatus: 0, source: "none", detail: "missing CLOUDFLARE_ACCOUNT_ID" };
  }

  let creds;
  if (cacheKeyId || cacheSecret) {
    if (!cacheKeyId || !cacheSecret) {
      return {
        status: "error",
        httpStatus: 0,
        source: "r2-cache-key-pair",
        detail: "R2_CACHE_ACCESS_KEY_ID and R2_CACHE_SECRET_ACCESS_KEY must be set together",
      };
    }
    creds = { accessKeyId: cacheKeyId, secretAccessKey: cacheSecret, source: "r2-cache-key-pair" };
  } else {
    const hasR2Pair = Boolean(env.R2_ACCESS_KEY_ID || env.R2_SECRET_ACCESS_KEY);
    if (!hasR2Pair && !apiToken) {
      return { status: "unconfigured", httpStatus: 0, source: "none", detail: "missing R2 credentials" };
    }
    try {
      creds = await resolveS3Credentials({ env, apiToken, accountId }, fetchImpl);
      secretsToRedact.push(creds.accessKeyId, creds.secretAccessKey);
    } catch (err) {
      const msg = err instanceof Error ? err.message : String(err);
      return {
        status: "error",
        httpStatus: 0,
        source: hasR2Pair ? "r2-key-pair" : "api-token",
        detail: redactSecrets(msg, secretsToRedact),
      };
    }
  }

  if (!ACCOUNT_ID_RE.test(accountId)) {
    return {
      status: "error",
      httpStatus: 0,
      source: creds.source,
      detail: "CLOUDFLARE_ACCOUNT_ID must be a 32-hex account id",
    };
  }

  try {
    const req = signR2HeadRequest({
      accountId,
      bucket,
      accessKeyId: creds.accessKeyId,
      secretAccessKey: creds.secretAccessKey,
    });
    const res = await fetchImpl(req.url, { method: req.method, headers: req.headers });
    if (res.status === 200) {
      return { status: "ok", httpStatus: 200, source: creds.source, detail: "bucket accessible" };
    }
    if (res.status === 401 || res.status === 403) {
      return { status: "denied", httpStatus: res.status, source: creds.source, detail: `HTTP ${res.status}` };
    }
    return { status: "error", httpStatus: res.status, source: creds.source, detail: `HTTP ${res.status}` };
  } catch (err) {
    const msg = err instanceof Error ? err.message : String(err);
    return {
      status: "error",
      httpStatus: 0,
      source: creds.source,
      detail: redactSecrets(msg, secretsToRedact),
    };
  }
}

function parseCliArgs(argv) {
  let probe = false;
  let bucket = DEFAULT_BUCKET;
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a === "--probe") {
      probe = true;
    } else if (a === "--bucket") {
      if (i + 1 >= argv.length) throw new Error("--bucket requires a value");
      bucket = argv[++i];
    } else if (a.startsWith("--bucket=")) {
      bucket = a.slice("--bucket=".length);
    } else {
      throw new Error(`Unknown argument: ${a}`);
    }
  }
  return { probe, bucket };
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  try {
    const { probe, bucket } = parseCliArgs(process.argv.slice(2));
    if (!probe) {
      throw new Error("Usage: node engine/scripts/r2-bazel-remote.mjs --probe [--bucket zan-build-cache]");
    }
    const res = await probeR2BucketAccess({ env: process.env, bucket });
    console.log(`R2_CACHE_ACCESS=${res.status} source=${res.source} http=${res.httpStatus}`);
  } catch (err) {
    console.error(err instanceof Error ? err.message : String(err));
    process.exitCode = 1;
  }
}
