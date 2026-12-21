import assert from "node:assert/strict";
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import {
  DEFAULT_CACHE_CONTROL,
  NO_CACHE_CONTROL,
  contentTypeFor,
  findWranglerInPath,
  parseUploadArgs,
  uploadEngineFiles,
  uploadEngineFilesWithWrangler,
} from "./upload-engine-r2.mjs";

function fakeResponse(status, headers = {}, text = "") {
  const map = new Map(Object.entries(headers).map(([k, v]) => [k.toLowerCase(), String(v)]));
  return {
    ok: status >= 200 && status < 300,
    status,
    headers: { get: (k) => map.get(k.toLowerCase()) ?? null },
    text: async () => text,
    body: { cancel: async () => {} },
  };
}

test("parseUploadArgs honors env defaults, token fallback, and --allow-overwrite", () => {
  const opts = parseUploadArgs(
    ["--file", "/tmp/a.tar.gz:0.5.9/a.tar.gz", "--file=/tmp/b.zdelta:0.5.9/deltas/b.zdelta"],
    { CLOUDFLARE_ACCOUNT_ID: "acct-1", CLOUDFLARE_API_TOKEN: "fallback-tok" },
  );
  assert.equal(opts.accountId, "acct-1");
  assert.equal(opts.apiToken, "fallback-tok");
  assert.equal(opts.bucket, "zan-engine");
  assert.equal(opts.r2BaseUrl, "https://engine.zan.bz");
  assert.equal(opts.allowOverwrite, false);
  assert.equal(opts.files.length, 2);

  const preferred = parseUploadArgs(["--allow-overwrite", "--file", "/tmp/a.tar.gz:0.5.9/a.tar.gz"], {
    CLOUDFLARE_ACCOUNT_ID: "acct-1",
    ZAN_ENGINE_CF_API_TOKEN: "engine-tok",
    CLOUDFLARE_API_TOKEN: "fallback-tok",
    ZAN_ENGINE_R2_BUCKET: "custom-bucket",
    ZAN_ENGINE_R2_BASE_URL: "https://cdn.example.com/",
  });
  assert.equal(preferred.apiToken, "engine-tok");
  assert.equal(preferred.bucket, "custom-bucket");
  assert.equal(preferred.r2BaseUrl, "https://cdn.example.com");
  assert.equal(preferred.allowOverwrite, true);
});

test("dry-run requires no token and makes zero network requests", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-upload-dry-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const file = path.join(tmp, "host.tar.gz");
  fs.writeFileSync(file, "hello-engine-host");
  const expectedSha = crypto.createHash("sha256").update("hello-engine-host").digest("hex");

  let calls = 0;
  const opts = parseUploadArgs(["--dry-run", "--file", `${file}:0.5.9/host.tar.gz`], {});
  const res = await uploadEngineFiles(opts, {
    fetchImpl: async () => { calls++; return fakeResponse(200); },
    log: () => {},
  });
  assert.equal(calls, 0);
  assert.equal(res.length, 1);
  assert.equal(res[0].dryRun, true);
  assert.equal(res[0].sha256, expectedSha);
  assert.equal(res[0].size, 17);
  assert.equal(res[0].publicUrl, "https://engine.zan.bz/0.5.9/host.tar.gz");
});

test("refuses to overwrite existing immutable R2 object by default (0 PUTs) and allows with --allow-overwrite", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-upload-imm-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const file = path.join(tmp, "host.tar.gz");
  fs.writeFileSync(file, "payload-immutable");

  const methods = [];
  const existingFetch = async (_u, init) => {
    methods.push(init.method);
    if (init.method === "HEAD") return fakeResponse(200, { "content-length": 17 });
    return fakeResponse(200);
  };

  const baseOpts = parseUploadArgs(["--file", `${file}:0.5.8/host.tar.gz`], {
    CLOUDFLARE_ACCOUNT_ID: "acct-xyz",
    ZAN_ENGINE_CF_API_TOKEN: "tok-secret",
  });
  await assert.rejects(
    uploadEngineFiles(baseOpts, { fetchImpl: existingFetch, log: () => {} }),
    /Refusing to overwrite existing immutable R2 object: 0\.5\.8\/host\.tar\.gz/,
  );
  assert.deepEqual(methods, ["HEAD"]);

  methods.length = 0;
  const overwriteOpts = parseUploadArgs(["--allow-overwrite", "--file", `${file}:0.5.8/host.tar.gz`], {
    CLOUDFLARE_ACCOUNT_ID: "acct-xyz",
    ZAN_ENGINE_CF_API_TOKEN: "tok-secret",
  });
  const res = await uploadEngineFiles(overwriteOpts, { fetchImpl: existingFetch, log: () => {} });
  assert.equal(res.length, 1);
  assert.deepEqual(methods, ["PUT", "HEAD"]);
});

test("checks absence (404), PUTs with immutable Cache-Control, and verifies HEAD 200 or 405->Range GET 206", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-upload-real-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const f1 = path.join(tmp, "host.tar.gz");
  const f2 = path.join(tmp, "delta.zdelta");
  fs.writeFileSync(f1, "payload-one-123456");
  fs.writeFileSync(f2, "payload-two-987654321");

  const uploaded = new Set();
  const calls = [];
  const fakeFetch = async (url, init) => {
    calls.push({
      url,
      method: init.method,
      auth: init.headers?.Authorization,
      cacheControl: init.headers?.["Cache-Control"],
      range: init.headers?.Range,
    });
    if (init.method === "PUT") {
      uploaded.add(path.posix.basename(new URL(url).pathname));
      return fakeResponse(200, {}, '{"success":true}');
    }
    const name = path.posix.basename(new URL(url).pathname);
    if (!uploaded.has(name)) {
      if (name === "delta.zdelta" && init.method === "HEAD") return fakeResponse(405);
      return fakeResponse(404);
    }
    if (name === "host.tar.gz" && init.method === "HEAD") {
      return fakeResponse(200, { "content-length": 18 });
    }
    if (name === "delta.zdelta" && init.method === "HEAD") {
      return fakeResponse(405);
    }
    if (name === "delta.zdelta" && init.method === "GET") {
      return fakeResponse(206, { "content-range": "bytes 0-0/21" });
    }
    return fakeResponse(404);
  };

  const opts = parseUploadArgs(
    ["--file", `${f1}:0.5.9/host.tar.gz`, "--file", `${f2}:0.5.9/deltas/delta.zdelta`],
    { CLOUDFLARE_ACCOUNT_ID: "acct-xyz", ZAN_ENGINE_CF_API_TOKEN: "tok-secret" },
  );
  const res = await uploadEngineFiles(opts, { fetchImpl: fakeFetch, log: () => {} });
  assert.equal(res.length, 2);
  assert.equal(res[0].verified.method, "HEAD");
  assert.equal(res[1].verified.method, "GET");
  assert.equal(res[1].verified.status, 206);
  const puts = calls.filter((c) => c.method === "PUT");
  assert.equal(puts.length, 2);
  for (const p of puts) {
    assert.equal(p.auth, "Bearer tok-secret");
    assert.equal(p.cacheControl, "public, max-age=31536000, immutable");
  }
});

test("fails loudly when PUT returns error or public verification returns wrong length", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-upload-err-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const file = path.join(tmp, "host.tar.gz");
  fs.writeFileSync(file, "1234567890");

  const opts = parseUploadArgs(["--allow-overwrite", "--file", `${file}:0.5.9/host.tar.gz`], {
    CLOUDFLARE_ACCOUNT_ID: "acct",
    ZAN_ENGINE_CF_API_TOKEN: "tok",
  });

  await assert.rejects(
    uploadEngineFiles(opts, { fetchImpl: async () => fakeResponse(403, {}, "Forbidden"), log: () => {} }),
    /HTTP 403/,
  );

  await assert.rejects(
    uploadEngineFiles(opts, {
      fetchImpl: async (_u, init) => (init.method === "PUT" ? fakeResponse(200) : fakeResponse(200, { "content-length": 999 })),
      log: () => {},
    }),
    /size mismatch/,
  );
});

test("sets application/json Content-Type for .json and supports --no-cache / --cache-control", async (t) => {
  assert.equal(contentTypeFor("dev/main.json"), "application/json");
  assert.equal(contentTypeFor("dev/abc/host.tar.gz"), "application/gzip");
  assert.equal(contentTypeFor("dev/abc/host.zip"), "application/zip");
  assert.equal(contentTypeFor("dev/abc/delta.zdelta"), "application/octet-stream");

  const defaultOpts = parseUploadArgs(["--file", "/tmp/a.json:dev/a/build.json"], {});
  assert.equal(defaultOpts.cacheControl, DEFAULT_CACHE_CONTROL);

  const noCacheOpts = parseUploadArgs(["--no-cache", "--file", "/tmp/main.json:dev/main.json"], {});
  assert.equal(noCacheOpts.cacheControl, NO_CACHE_CONTROL);

  const customOpts = parseUploadArgs(["--cache-control", "public, max-age=60", "--file", "/tmp/a.json:dev/main.json"], {});
  assert.equal(customOpts.cacheControl, "public, max-age=60");
  assert.equal(
    parseUploadArgs(["--cache-control=private, no-store", "--file", "/tmp/a.json:dev/main.json"], {}).cacheControl,
    "private, no-store",
  );
  assert.throws(() => parseUploadArgs(["--cache-control", "   ", "--file", "/tmp/a.json:dev/main.json"], {}), /must not be empty/);

  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-upload-json-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const ptr = path.join(tmp, "main.json");
  const body = JSON.stringify({ engineKey: "0123456789abcdef" });
  fs.writeFileSync(ptr, body);

  let putHeaders = null;
  const opts = parseUploadArgs(["--allow-overwrite", "--no-cache", "--file", `${ptr}:dev/main.json`], {
    CLOUDFLARE_ACCOUNT_ID: "acct",
    ZAN_ENGINE_CF_API_TOKEN: "tok",
  });
  await uploadEngineFiles(opts, {
    fetchImpl: async (_u, init) => {
      if (init.method === "PUT") {
        putHeaders = init.headers;
        return fakeResponse(200);
      }
      return fakeResponse(200, { "content-length": Buffer.byteLength(body) });
    },
    log: () => {},
  });
  assert.equal(putHeaders["Content-Type"], "application/json");
  assert.equal(putHeaders["Cache-Control"], NO_CACHE_CONTROL);
});

test("uploadEngineFilesWithWrangler strips SENTRY_AUTH_TOKEN from child env while preserving PATH and HOME", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-upload-wrangler-env-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const file = path.join(tmp, "host.tar.gz");
  const payload = "wrangler-payload";
  fs.writeFileSync(file, payload);

  const receivedEnvs = [];
  let uploaded = false;
  await uploadEngineFilesWithWrangler(
    {
      files: [{ localPath: file, r2Key: "0.5.15/host.tar.gz" }],
      wranglerBin: "/fake/bin/wrangler",
      bucket: "zan-engine",
      r2BaseUrl: "https://engine.zan.bz",
    },
    {
      env: {
        PATH: "/fake/bin:/usr/bin",
        HOME: "/tmp/test-home",
        SENTRY_AUTH_TOKEN: "dummy-sentry-token",
      },
      run: (_cmd, _args, opts) => {
        receivedEnvs.push(opts.env);
        uploaded = true;
        return "";
      },
      fetchImpl: async () => (uploaded ? fakeResponse(200, { "content-length": payload.length }) : fakeResponse(404)),
      log: () => {},
    },
  );

  assert.equal(receivedEnvs.length, 1);
  assert.equal("SENTRY_AUTH_TOKEN" in receivedEnvs[0], false);
  assert.equal(receivedEnvs[0].PATH, "/fake/bin:/usr/bin");
  assert.equal(receivedEnvs[0].HOME, "/tmp/test-home");
});

test("uploadEngineFilesWithWrangler uses a clean temp cwd by default and removes it on success and error", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-upload-wrangler-cwd-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const file = path.join(tmp, "host.tar.gz");
  const payload = "wrangler-cwd-payload";
  fs.writeFileSync(file, payload);

  // 1) Normal completion: auto-created temp cwd exists during run and is removed afterward.
  let okCwd = "";
  let okCwdExistedDuringRun = false;
  let uploaded = false;
  await uploadEngineFilesWithWrangler(
    {
      files: [{ localPath: file, r2Key: "0.5.15/host.tar.gz" }],
      wranglerBin: "/fake/bin/wrangler",
      bucket: "zan-engine",
      r2BaseUrl: "https://engine.zan.bz",
    },
    {
      env: { PATH: "/fake/bin:/usr/bin" },
      run: (_cmd, _args, opts) => {
        okCwd = opts.cwd;
        okCwdExistedDuringRun = Boolean(okCwd && fs.existsSync(okCwd));
        uploaded = true;
        return "";
      },
      fetchImpl: async () => (uploaded ? fakeResponse(200, { "content-length": payload.length }) : fakeResponse(404)),
      log: () => {},
    },
  );
  assert.ok(okCwd && path.basename(okCwd).startsWith("zan-wrangler-"));
  assert.equal(okCwdExistedDuringRun, true);
  assert.equal(fs.existsSync(okCwd), false, "default temp cwd must be cleaned up after success");

  // 2) Failure in run: auto-created temp cwd is still cleaned up in finally.
  let errCwd = "";
  let errCwdExistedDuringRun = false;
  await assert.rejects(
    uploadEngineFilesWithWrangler(
      {
        files: [{ localPath: file, r2Key: "0.5.15/host.tar.gz" }],
        wranglerBin: "/fake/bin/wrangler",
        bucket: "zan-engine",
        r2BaseUrl: "https://engine.zan.bz",
      },
      {
        env: { PATH: "/fake/bin:/usr/bin" },
        run: (_cmd, _args, opts) => {
          errCwd = opts.cwd;
          errCwdExistedDuringRun = Boolean(errCwd && fs.existsSync(errCwd));
          throw new Error("wrangler network error");
        },
        fetchImpl: async () => fakeResponse(404),
        log: () => {},
      },
    ),
    /wrangler network error/,
  );
  assert.ok(errCwd && path.basename(errCwd).startsWith("zan-wrangler-"));
  assert.equal(errCwdExistedDuringRun, true);
  assert.equal(fs.existsSync(errCwd), false, "default temp cwd must be cleaned up when run throws");

  // 3) Explicit caller cwd is preserved and not deleted.
  const explicitCwd = path.join(tmp, "caller-cwd");
  fs.mkdirSync(explicitCwd, { recursive: true });
  let seenExplicitCwd = "";
  let uploadedExplicit = false;
  await uploadEngineFilesWithWrangler(
    {
      files: [{ localPath: file, r2Key: "0.5.15/host-explicit.tar.gz" }],
      wranglerBin: "/fake/bin/wrangler",
      bucket: "zan-engine",
      r2BaseUrl: "https://engine.zan.bz",
    },
    {
      env: { PATH: "/fake/bin:/usr/bin" },
      cwd: explicitCwd,
      run: (_cmd, _args, opts) => {
        seenExplicitCwd = opts.cwd;
        uploadedExplicit = true;
        return "";
      },
      fetchImpl: async () => (uploadedExplicit ? fakeResponse(200, { "content-length": payload.length }) : fakeResponse(404)),
      log: () => {},
    },
  );
  assert.equal(seenExplicitCwd, explicitCwd);
  assert.equal(fs.existsSync(explicitCwd), true, "explicit caller cwd must not be deleted");
});

test("findWranglerInPath and uploadEngineFilesWithWrangler resolve relative PATH, relative wranglerBin, and relative localPath before switching cwd", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-upload-rel-"));
  const origCwd = process.cwd();
  t.after(() => {
    process.chdir(origCwd);
    fs.rmSync(tmp, { recursive: true, force: true });
  });

  const binDir = path.join(tmp, "bin");
  const artifactsDir = path.join(tmp, "artifacts");
  fs.mkdirSync(binDir, { recursive: true });
  fs.mkdirSync(artifactsDir, { recursive: true });
  const fakeWrangler = path.join(binDir, "wrangler");
  fs.writeFileSync(fakeWrangler, "#!/bin/sh\nexit 0\n");
  fs.chmodSync(fakeWrangler, 0o755);
  const relPayloadPath = path.join("artifacts", "host.tar.gz");
  const absPayloadPath = path.join(tmp, relPayloadPath);
  const payload = "relative-path-payload";
  fs.writeFileSync(absPayloadPath, payload);

  process.chdir(tmp);
  const realTmp = fs.realpathSync(tmp);

  // 1) Relative PATH entry -> findWranglerInPath returns absolute path
  const found = findWranglerInPath({ env: { PATH: `./bin${path.delimiter}/usr/bin` } });
  assert.equal(path.isAbsolute(found), true);
  assert.equal(found, path.join(realTmp, "bin", "wrangler"));

  // 2) Relative wranglerBin (with path separator) + relative localPath -> both resolved before switching to tmpCwd
  let seenCmd = "";
  let seenFileArg = "";
  let readableFromChildCwd = false;
  let uploaded = false;
  await uploadEngineFilesWithWrangler(
    {
      files: [{ localPath: relPayloadPath, r2Key: "0.5.15/host-rel.tar.gz" }],
      wranglerBin: "./bin/wrangler",
      bucket: "zan-engine",
      r2BaseUrl: "https://engine.zan.bz",
    },
    {
      env: { PATH: `./bin${path.delimiter}/usr/bin` },
      run: (cmd, args, opts) => {
        seenCmd = cmd;
        seenFileArg = args[args.indexOf("--file") + 1];
        readableFromChildCwd = fs.existsSync(path.resolve(opts.cwd, seenFileArg));
        uploaded = true;
        return "";
      },
      fetchImpl: async () => (uploaded ? fakeResponse(200, { "content-length": payload.length }) : fakeResponse(404)),
      log: () => {},
    },
  );
  assert.equal(path.isAbsolute(seenCmd), true);
  assert.equal(seenCmd, path.join(realTmp, "bin", "wrangler"));
  assert.equal(path.isAbsolute(seenFileArg), true);
  assert.equal(seenFileArg, path.join(realTmp, "artifacts", "host.tar.gz"));
  assert.equal(readableFromChildCwd, true);

  // 3) Bare command name ("wrangler") is preserved for PATH lookup
  let bareCmd = "";
  let uploadedBare = false;
  await uploadEngineFilesWithWrangler(
    {
      files: [{ localPath: relPayloadPath, r2Key: "0.5.15/host-bare.tar.gz" }],
      wranglerBin: "wrangler",
      bucket: "zan-engine",
      r2BaseUrl: "https://engine.zan.bz",
    },
    {
      env: { PATH: `/usr/bin` },
      run: (cmd) => {
        bareCmd = cmd;
        uploadedBare = true;
        return "";
      },
      fetchImpl: async () => (uploadedBare ? fakeResponse(200, { "content-length": payload.length }) : fakeResponse(404)),
      log: () => {},
    },
  );
  assert.equal(bareCmd, "wrangler");
});
