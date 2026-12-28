/**
 * Large-object upload to Cloudflare R2 through its S3-compatible endpoint.
 *
 * `wrangler r2 object put` refuses files above 300 MiB; the Windows portable zip of a
 * Chromium 160 build is larger. R2 accepts a Cloudflare API token as S3 credentials:
 * access key id = the token's id, secret access key = SHA-256 (hex) of the token value.
 * The upload itself is done by the AWS CLI (multipart), which GitHub's Ubuntu runners ship.
 */
import crypto from "node:crypto";

/** Files at or above this size go through S3; wrangler's own ceiling is 300 MiB. */
export const S3_UPLOAD_THRESHOLD_BYTES = 250 * 1024 * 1024;

export function shouldUploadViaS3(sizeBytes, thresholdBytes = S3_UPLOAD_THRESHOLD_BYTES) {
  return Number.isFinite(sizeBytes) && sizeBytes >= thresholdBytes;
}

export function s3SecretFromApiToken(apiToken) {
  if (!apiToken) throw new Error("CLOUDFLARE_API_TOKEN is required to derive R2 S3 credentials");
  return crypto.createHash("sha256").update(apiToken, "utf8").digest("hex");
}

/**
 * Resolves the token id from Cloudflare's token-verify endpoint: user-owned tokens verify at
 * /user/tokens/verify, account-owned tokens at /accounts/{id}/tokens/verify. Fails closed.
 */
export async function resolveApiTokenId({ apiToken, accountId, apiBaseUrl = "https://api.cloudflare.com/client/v4" }, fetchImpl = fetch) {
  if (!apiToken || !accountId) throw new Error("CLOUDFLARE_ACCOUNT_ID and CLOUDFLARE_API_TOKEN are required to derive R2 S3 credentials");
  const base = apiBaseUrl.replace(/\/$/, "");
  const urls = [`${base}/user/tokens/verify`, `${base}/accounts/${encodeURIComponent(accountId)}/tokens/verify`];
  const seen = [];
  for (const url of urls) {
    const res = await fetchImpl(url, { method: "GET", headers: { Authorization: `Bearer ${apiToken}` } });
    let body = null;
    try {
      body = await res.json();
    } catch {
      body = null;
    }
    const id = body && body.success === true && body.result && body.result.status === "active" ? body.result.id : "";
    if (res.status === 200 && typeof id === "string" && /^[0-9a-f]{32}$/.test(id)) return id;
    seen.push(`${url.slice(base.length)} -> HTTP ${res.status}`);
  }
  throw new Error(`Could not resolve the Cloudflare API token id for R2 S3 credentials (${seen.join("; ")})`);
}

/**
 * S3 credentials for R2: an explicit R2 key pair (R2_ACCESS_KEY_ID / R2_SECRET_ACCESS_KEY) when the
 * environment has one, otherwise the pair derived from the Cloudflare API token.
 */
export async function resolveS3Credentials({ env = {}, apiToken, accountId }, fetchImpl = fetch) {
  const accessKeyId = env.R2_ACCESS_KEY_ID || "";
  const secretAccessKey = env.R2_SECRET_ACCESS_KEY || "";
  if (accessKeyId || secretAccessKey) {
    if (!accessKeyId || !secretAccessKey) throw new Error("R2_ACCESS_KEY_ID and R2_SECRET_ACCESS_KEY must be set together");
    return { accessKeyId, secretAccessKey, source: "r2-key-pair" };
  }
  return {
    accessKeyId: await resolveApiTokenId({ apiToken, accountId }, fetchImpl),
    secretAccessKey: s3SecretFromApiToken(apiToken),
    source: "api-token",
  };
}

function awsEnv(baseEnv, accessKeyId, secretAccessKey) {
  return {
    ...baseEnv,
    AWS_ACCESS_KEY_ID: accessKeyId,
    AWS_SECRET_ACCESS_KEY: secretAccessKey,
    AWS_DEFAULT_REGION: "auto",
    AWS_EC2_METADATA_DISABLED: "true",
    // R2 does not implement the CRC checksums newer AWS CLIs add by default.
    AWS_REQUEST_CHECKSUM_CALCULATION: "when_required",
    AWS_RESPONSE_CHECKSUM_VALIDATION: "when_required",
  };
}

/** `aws s3 rm` of one key, used to remove the preflight probe object. */
export function buildAwsS3RmInvocation({ accountId, bucket, relKey, accessKeyId, secretAccessKey, baseEnv = {} }) {
  const cp = buildAwsS3CpInvocation({ accountId, bucket, relKey, localPath: "-", contentType: "x", cacheControl: "x", accessKeyId, secretAccessKey, baseEnv });
  return { cmd: "aws", args: ["s3", "rm", cp.args[3], "--endpoint-url", cp.args[5], "--only-show-errors"], env: cp.env };
}

/** argv and environment for `aws s3 cp`; the secret travels only in the child's environment. */
export function buildAwsS3CpInvocation({ accountId, bucket, relKey, localPath, contentType, cacheControl, accessKeyId, secretAccessKey, baseEnv = {} }) {
  if (!/^[0-9a-f]{32}$/.test(accountId || "")) throw new Error("CLOUDFLARE_ACCOUNT_ID must be a 32-hex account id for the R2 S3 endpoint");
  if (!relKey || relKey.startsWith("/") || relKey.split("/").some((seg) => seg === "" || seg === "." || seg === "..")) {
    throw new Error(`Refusing to upload to a malformed R2 key: ${JSON.stringify(relKey)}`);
  }
  return {
    cmd: "aws",
    args: [
      "s3",
      "cp",
      localPath,
      `s3://${bucket}/${relKey}`,
      "--endpoint-url",
      `https://${accountId}.r2.cloudflarestorage.com`,
      "--content-type",
      contentType,
      "--cache-control",
      cacheControl,
      "--only-show-errors",
    ],
    env: awsEnv(baseEnv, accessKeyId, secretAccessKey),
  };
}
