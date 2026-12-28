import assert from "node:assert/strict";
import crypto from "node:crypto";
import test from "node:test";
import { S3_UPLOAD_THRESHOLD_BYTES, buildAwsS3CpInvocation, buildAwsS3RmInvocation, resolveApiTokenId, resolveS3Credentials, s3SecretFromApiToken, shouldUploadViaS3 } from "./r2-s3.mjs";

const ACCOUNT = "0123456789abcdef0123456789abcdef";
const TOKEN_ID = "fedcba9876543210fedcba9876543210";

function verifyOk(id = TOKEN_ID, status = "active") {
  return new Response(JSON.stringify({ success: true, errors: [], result: { id, status } }), { status: 200 });
}

test("shouldUploadViaS3 keeps small objects on wrangler and stays under wrangler's 300 MiB ceiling", () => {
  assert.equal(shouldUploadViaS3(1024), false);
  assert.equal(shouldUploadViaS3(S3_UPLOAD_THRESHOLD_BYTES - 1), false);
  assert.equal(shouldUploadViaS3(S3_UPLOAD_THRESHOLD_BYTES), true);
  assert.equal(shouldUploadViaS3(317 * 1024 * 1024), true);
  assert.ok(S3_UPLOAD_THRESHOLD_BYTES < 300 * 1024 * 1024);
  assert.equal(shouldUploadViaS3(Number.NaN), false);
});

test("s3SecretFromApiToken is the hex SHA-256 of the token and refuses an empty token", () => {
  assert.equal(s3SecretFromApiToken("example-token"), crypto.createHash("sha256").update("example-token").digest("hex"));
  assert.throws(() => s3SecretFromApiToken(""));
});

test("resolveApiTokenId reads the id from the user endpoint", async () => {
  const urls = [];
  const id = await resolveApiTokenId({ apiToken: "t", accountId: ACCOUNT }, async (url, init) => {
    urls.push(url);
    assert.equal(init.headers.Authorization, "Bearer t");
    return verifyOk();
  });
  assert.equal(id, TOKEN_ID);
  assert.deepEqual(urls, ["https://api.cloudflare.com/client/v4/user/tokens/verify"]);
});

test("resolveApiTokenId falls back to the account endpoint for account-owned tokens", async () => {
  const urls = [];
  const id = await resolveApiTokenId({ apiToken: "t", accountId: ACCOUNT }, async (url) => {
    urls.push(url);
    return urls.length === 1 ? new Response(JSON.stringify({ success: false, errors: [{ code: 1000 }] }), { status: 401 }) : verifyOk();
  });
  assert.equal(id, TOKEN_ID);
  assert.equal(urls[1], `https://api.cloudflare.com/client/v4/accounts/${ACCOUNT}/tokens/verify`);
});

test("resolveApiTokenId fails closed on inactive tokens, malformed ids and non-JSON bodies", async () => {
  await assert.rejects(() => resolveApiTokenId({ apiToken: "t", accountId: ACCOUNT }, async () => verifyOk(TOKEN_ID, "disabled")), /Could not resolve/);
  await assert.rejects(() => resolveApiTokenId({ apiToken: "t", accountId: ACCOUNT }, async () => verifyOk("not-an-id")), /Could not resolve/);
  await assert.rejects(() => resolveApiTokenId({ apiToken: "t", accountId: ACCOUNT }, async () => new Response("<html>", { status: 200 })), /Could not resolve/);
  await assert.rejects(() => resolveApiTokenId({ apiToken: "", accountId: ACCOUNT }, async () => verifyOk()), /required/);
});

test("buildAwsS3CpInvocation targets the account's R2 endpoint, carries headers, and keeps the secret out of argv", () => {
  const inv = buildAwsS3CpInvocation({
    accountId: ACCOUNT,
    bucket: "zan-releases",
    relKey: "releases/0.4.1/Zan-0.4.1-win32-x64.zip",
    localPath: "/tmp/x.zip",
    contentType: "application/zip",
    cacheControl: "public, max-age=31536000, immutable",
    accessKeyId: TOKEN_ID,
    secretAccessKey: "s3cr3t",
    baseEnv: { PATH: "/usr/bin" },
  });
  assert.equal(inv.cmd, "aws");
  assert.deepEqual(inv.args.slice(0, 6), ["s3", "cp", "/tmp/x.zip", "s3://zan-releases/releases/0.4.1/Zan-0.4.1-win32-x64.zip", "--endpoint-url", `https://${ACCOUNT}.r2.cloudflarestorage.com`]);
  assert.equal(inv.args[inv.args.indexOf("--content-type") + 1], "application/zip");
  assert.equal(inv.args[inv.args.indexOf("--cache-control") + 1], "public, max-age=31536000, immutable");
  assert.ok(!inv.args.join(" ").includes("s3cr3t"));
  assert.equal(inv.env.AWS_SECRET_ACCESS_KEY, "s3cr3t");
  assert.equal(inv.env.AWS_ACCESS_KEY_ID, TOKEN_ID);
  assert.equal(inv.env.AWS_REQUEST_CHECKSUM_CALCULATION, "when_required");
  assert.equal(inv.env.AWS_RESPONSE_CHECKSUM_VALIDATION, "when_required");
  assert.equal(inv.env.PATH, "/usr/bin");
});

test("buildAwsS3CpInvocation refuses malformed keys and account ids", () => {
  const base = { accountId: ACCOUNT, bucket: "b", localPath: "/tmp/x", contentType: "a/b", cacheControl: "no-cache", accessKeyId: TOKEN_ID, secretAccessKey: "s" };
  for (const relKey of ["", "/abs", "a//b", "a/../b", "./a"]) {
    assert.throws(() => buildAwsS3CpInvocation({ ...base, relKey }), /malformed R2 key/);
  }
  assert.throws(() => buildAwsS3CpInvocation({ ...base, relKey: "ok", accountId: "nope" }), /32-hex/);
});

test("resolveS3Credentials prefers an explicit R2 key pair, refuses half a pair, and otherwise derives from the API token", async () => {
  const never = async () => {
    throw new Error("must not call the API when a key pair is configured");
  };
  assert.deepEqual(await resolveS3Credentials({ env: { R2_ACCESS_KEY_ID: "ak", R2_SECRET_ACCESS_KEY: "sk" }, apiToken: "t", accountId: ACCOUNT }, never), {
    accessKeyId: "ak",
    secretAccessKey: "sk",
    source: "r2-key-pair",
  });
  await assert.rejects(() => resolveS3Credentials({ env: { R2_ACCESS_KEY_ID: "ak" }, apiToken: "t", accountId: ACCOUNT }, never), /set together/);
  const derived = await resolveS3Credentials({ env: {}, apiToken: "t", accountId: ACCOUNT }, async () => verifyOk());
  assert.deepEqual(derived, { accessKeyId: TOKEN_ID, secretAccessKey: s3SecretFromApiToken("t"), source: "api-token" });
});

test("buildAwsS3RmInvocation removes exactly the given key on the account's endpoint", () => {
  const inv = buildAwsS3RmInvocation({ accountId: ACCOUNT, bucket: "zan-releases", relKey: "_probe/a.txt", accessKeyId: TOKEN_ID, secretAccessKey: "s3cr3t" });
  assert.deepEqual(inv.args, ["s3", "rm", "s3://zan-releases/_probe/a.txt", "--endpoint-url", `https://${ACCOUNT}.r2.cloudflarestorage.com`, "--only-show-errors"]);
  assert.equal(inv.env.AWS_SECRET_ACCESS_KEY, "s3cr3t");
});
