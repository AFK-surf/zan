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

test("parseUploadArgs honors env defaults, token fallback, --allow-overwrite, and cache-control flags", () => {
  const opts = parseUploadArgs(["--file", "/tmp/a.tar.gz:0.5.9/a.tar.gz", "--file=/tmp/b.zdelta:0.5.9/deltas/b.zdelta"], {
    CLOUDFLARE_ACCOUNT_ID: "acct-1", CLOUDFLARE_API_TOKEN: "fallback-tok",
  });
  assert.equal(opts.accountId, "acct-1");
  assert.equal(opts.apiToken, "fallback-tok");
  assert.equal(opts.bucket, "zan-engine");
  assert.equal(opts.r2BaseUrl, "https://engine.zan.bz");
  assert.equal(opts.allowOverwrite, false);
  assert.equal(opts.cacheControl, DEFAULT_CACHE_CONTROL);
  assert.equal(opts.files.length, 2);

  const preferred = parseUploadArgs(["--allow-overwrite", "--no-cache", "--file", "/tmp/a.tar.gz:0.5.9/a.tar.gz"], {
    CLOUDFLARE_ACCOUNT_ID: "acct-1", ZAN_ENGINE_CF_API_TOKEN: "engine-tok", CLOUDFLARE_API_TOKEN: "fallback-tok",
    ZAN_ENGINE_R2_BUCKET: "custom-bucket", ZAN_ENGINE_R2_BASE_URL: "https://cdn.example.com/",
  });
  assert.equal(preferred.apiToken, "engine-tok");
  assert.equal(preferred.bucket, "custom-bucket");
  assert.equal(preferred.r2BaseUrl, "https://cdn.example.com");
  assert.equal(preferred.allowOverwrite, true);
  assert.equal(preferred.cacheControl, NO_CACHE_CONTROL);

  assert.equal(parseUploadArgs(["--cache-control", "public, max-age=60", "--file", "/tmp/a.json:dev/main.json"], {}).cacheControl, "public, max-age=60");
  assert.equal(parseUploadArgs(["--cache-control=private, no-store", "--file", "/tmp/a.json:dev/main.json"], {}).cacheControl, "private, no-store");
  assert.throws(() => parseUploadArgs(["--cache-control", "   ", "--file", "/tmp/a.json:dev/main.json"], {}), /must not be empty/);
  assert.equal(contentTypeFor("dev/main.json"), "application/json");
  assert.equal(contentTypeFor("dev/abc/host.tar.gz"), "application/gzip");
  assert.equal(contentTypeFor("dev/abc/host.zip"), "application/zip");
  assert.equal(contentTypeFor("dev/abc/delta.zdelta"), "application/octet-stream");
});

test("dry-run makes zero network requests and computes sha256/size", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-upload-dry-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const file = path.join(tmp, "host.tar.gz");
  fs.writeFileSync(file, "hello-engine-host");
  let calls = 0;
  const res = await uploadEngineFiles(parseUploadArgs(["--dry-run", "--file", `${file}:0.5.9/host.tar.gz`], {}), {
    fetchImpl: async () => { calls++; return fakeResponse(200); }, log: () => {},
  });
  assert.equal(calls, 0);
  assert.equal(res[0].dryRun, true);
  assert.equal(res[0].sha256, crypto.createHash("sha256").update("hello-engine-host").digest("hex"));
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
    return init.method === "HEAD" ? fakeResponse(200, { "content-length": 17 }) : fakeResponse(200);
  };
  const env = { CLOUDFLARE_ACCOUNT_ID: "acct-xyz", ZAN_ENGINE_CF_API_TOKEN: "tok-secret" };
  await assert.rejects(uploadEngineFiles(parseUploadArgs(["--file", `${file}:0.5.8/host.tar.gz`], env), { fetchImpl: existingFetch, log: () => {} }), /Refusing to overwrite existing immutable R2 object: 0\.5\.8\/host\.tar\.gz/);
  assert.deepEqual(methods, ["HEAD"]);

  methods.length = 0;
  await uploadEngineFiles(parseUploadArgs(["--allow-overwrite", "--file", `${file}:0.5.8/host.tar.gz`], env), { fetchImpl: existingFetch, log: () => {} });
  assert.deepEqual(methods, ["PUT", "HEAD"]);
});

test("verifies absence, PUT headers, HEAD 200 / 405->Range GET 206, and fails loudly on HTTP error or size mismatch", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-upload-real-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const f1 = path.join(tmp, "host.tar.gz"), f2 = path.join(tmp, "delta.zdelta"), ptr = path.join(tmp, "main.json");
  fs.writeFileSync(f1, "payload-one-123456");
  fs.writeFileSync(f2, "payload-two-987654321");
  const body = JSON.stringify({ engineKey: "0123456789abcdef" });
  fs.writeFileSync(ptr, body);
  const env = { CLOUDFLARE_ACCOUNT_ID: "acct-xyz", ZAN_ENGINE_CF_API_TOKEN: "tok-secret" };

  const uploaded = new Set(), puts = [];
  const res = await uploadEngineFiles(parseUploadArgs(["--file", `${f1}:0.5.9/host.tar.gz`, "--file", `${f2}:0.5.9/deltas/delta.zdelta`], env), {
    fetchImpl: async (url, init) => {
      const name = path.posix.basename(new URL(url).pathname);
      if (init.method === "PUT") { uploaded.add(name); puts.push(init.headers); return fakeResponse(200, {}, '{"success":true}'); }
      if (!uploaded.has(name)) return name === "delta.zdelta" && init.method === "HEAD" ? fakeResponse(405) : fakeResponse(404);
      if (name === "host.tar.gz") return fakeResponse(200, { "content-length": 18 });
      return init.method === "HEAD" ? fakeResponse(405) : fakeResponse(206, { "content-range": "bytes 0-0/21" });
    },
    log: () => {},
  });
  assert.equal(res[0].verified.method, "HEAD");
  assert.equal(res[1].verified.method, "GET");
  assert.equal(res[1].verified.status, 206);
  for (const h of puts) {
    assert.equal(h.Authorization, "Bearer tok-secret");
    assert.equal(h["Cache-Control"], DEFAULT_CACHE_CONTROL);
  }

  let jsonHeaders = null;
  await uploadEngineFiles(parseUploadArgs(["--allow-overwrite", "--no-cache", "--file", `${ptr}:dev/main.json`], env), {
    fetchImpl: async (_u, init) => init.method === "PUT" ? (jsonHeaders = init.headers, fakeResponse(200)) : fakeResponse(200, { "content-length": Buffer.byteLength(body) }),
    log: () => {},
  });
  assert.equal(jsonHeaders["Content-Type"], "application/json");
  assert.equal(jsonHeaders["Cache-Control"], NO_CACHE_CONTROL);

  const errOpts = parseUploadArgs(["--allow-overwrite", "--file", `${f1}:0.5.9/host.tar.gz`], env);
  await assert.rejects(uploadEngineFiles(errOpts, { fetchImpl: async () => fakeResponse(403, {}, "Forbidden"), log: () => {} }), /HTTP 403/);
  await assert.rejects(uploadEngineFiles(errOpts, { fetchImpl: async (_u, init) => (init.method === "PUT" ? fakeResponse(200) : fakeResponse(200, { "content-length": 999 })), log: () => {} }), /size mismatch/);
});

test("uploadEngineFilesWithWrangler strips secrets, manages temp/explicit cwd, and resolves relative PATH/bin/files", async (t) => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-upload-wrangler-"));
  const origCwd = process.cwd();
  t.after(() => { process.chdir(origCwd); fs.rmSync(tmp, { recursive: true, force: true }); });

  const binDir = path.join(tmp, "bin"), artifactsDir = path.join(tmp, "artifacts"), explicitCwd = path.join(tmp, "caller-cwd");
  fs.mkdirSync(binDir, { recursive: true }); fs.mkdirSync(artifactsDir, { recursive: true }); fs.mkdirSync(explicitCwd, { recursive: true });
  const fakeWrangler = path.join(binDir, "wrangler");
  fs.writeFileSync(fakeWrangler, "#!/bin/sh\nexit 0\n"); fs.chmodSync(fakeWrangler, 0o755);
  const relPayload = path.join("artifacts", "host.tar.gz"), payload = "wrangler-payload";
  fs.writeFileSync(path.join(tmp, relPayload), payload);

  process.chdir(tmp);
  const realTmp = fs.realpathSync(tmp);
  assert.equal(findWranglerInPath({ env: { PATH: `./bin${path.delimiter}/usr/bin` } }), path.join(realTmp, "bin", "wrangler"));

  const runWrangler = async ({ wranglerBin, r2Key, cwd, fail = false }) => {
    let seen = null, uploaded = false;
    const p = uploadEngineFilesWithWrangler(
      { files: [{ localPath: relPayload, r2Key }], wranglerBin, bucket: "zan-engine", r2BaseUrl: "https://engine.zan.bz" },
      {
        env: { PATH: `./bin${path.delimiter}/usr/bin`, HOME: "/tmp/test-home", SENTRY_AUTH_TOKEN: "secret" },
        cwd,
        run: (cmd, args, opts) => {
          const fileArg = args[args.indexOf("--file") + 1];
          seen = { cmd, fileArg, cwd: opts.cwd, cwdExisted: fs.existsSync(opts.cwd), readable: fs.existsSync(path.resolve(opts.cwd, fileArg)), env: opts.env };
          if (fail) throw new Error("wrangler network error");
          uploaded = true;
          return "";
        },
        fetchImpl: async () => (uploaded ? fakeResponse(200, { "content-length": payload.length }) : fakeResponse(404)),
        log: () => {},
      },
    );
    if (fail) await assert.rejects(p, /wrangler network error/); else await p;
    return seen;
  };

  // Relative bin & file + auto temp cwd cleaned up + SENTRY_AUTH_TOKEN stripped
  const rel = await runWrangler({ wranglerBin: "./bin/wrangler", r2Key: "0.5.15/host-rel.tar.gz" });
  assert.equal(rel.cmd, path.join(realTmp, "bin", "wrangler"));
  assert.equal(rel.fileArg, path.join(realTmp, "artifacts", "host.tar.gz"));
  assert.equal(rel.readable, true);
  assert.equal(rel.cwdExisted, true);
  assert.equal(fs.existsSync(rel.cwd), false);
  assert.equal("SENTRY_AUTH_TOKEN" in rel.env, false);
  assert.equal(rel.env.HOME, "/tmp/test-home");

  // Error path still cleans temp cwd
  const err = await runWrangler({ wranglerBin: "/fake/bin/wrangler", r2Key: "0.5.15/host-err.tar.gz", fail: true });
  assert.equal(err.cwdExisted, true);
  assert.equal(fs.existsSync(err.cwd), false);

  // Explicit caller cwd preserved; bare command name preserved
  const exp = await runWrangler({ wranglerBin: "wrangler", r2Key: "0.5.15/host-bare.tar.gz", cwd: explicitCwd });
  assert.equal(exp.cmd, "wrangler");
  assert.equal(exp.cwd, explicitCwd);
  assert.equal(fs.existsSync(explicitCwd), true);
});
