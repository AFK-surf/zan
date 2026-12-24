import assert from "node:assert/strict";
import test from "node:test";
import { readFileSync } from "node:fs";
import { onRequest as home } from "../functions/index.js";
import { downloads } from "../public/release.js";
import { onRequest } from "../functions/r/[[path]].js";
import { PLACEHOLDER as fallback } from "../../scripts/site/render-downloads.mjs";

function makeBucket(files) {
  return {
    async head(key) {
      const f = files[key];
      if (!f) return null;
      return {
        size: f.body.length,
        httpEtag: f.etag,
        writeHttpMetadata(h) {
          if (f.contentType) h.set("Content-Type", f.contentType);
        },
      };
    },
    async get(key, opts) {
      const f = files[key];
      if (!f) return null;
      let slice = f.body;
      if (opts && opts.range) {
        slice = f.body.subarray(opts.range.offset, opts.range.offset + opts.range.length);
      }
      return {
        size: slice.length,
        httpEtag: f.etag,
        body: slice,
        writeHttpMetadata(h) {
          if (f.contentType) h.set("Content-Type", f.contentType);
        },
      };
    },
  };
}

const bucket = makeBucket({
  "latest.json": {
    body: Buffer.from('{"schemaVersion":1}'),
    etag: '"etag-latest"',
    contentType: "application/json",
  },
  "releases/0.3.0/Zan-0.3.0-darwin-arm64.dmg": {
    body: Buffer.from("0123456789abcdef"),
    etag: '"etag-dmg"',
    contentType: "application/x-apple-diskimage",
  },
  "secret.txt": {
    body: Buffer.from("should-never-serve"),
    etag: '"etag-secret"',
    contentType: "text/plain",
  },
});

test("serves latest.json with no-cache and immutable releases with attachment header", async () => {
  const res1 = await onRequest({
    request: new Request("https://zan-surf.pages.dev/r/latest.json"),
    env: { ZAN_RELEASES: bucket },
    params: { path: ["latest.json"] },
  });
  assert.equal(res1.status, 200);
  assert.equal(res1.headers.get("Cache-Control"), "no-cache");
  assert.equal(res1.headers.get("Content-Disposition"), null);
  assert.equal(await res1.text(), '{"schemaVersion":1}');

  const res2 = await onRequest({
    request: new Request("https://zan-surf.pages.dev/r/releases/0.3.0/Zan-0.3.0-darwin-arm64.dmg"),
    env: { ZAN_RELEASES: bucket },
    params: { path: ["releases", "0.3.0", "Zan-0.3.0-darwin-arm64.dmg"] },
  });
  assert.equal(res2.status, 200);
  assert.equal(res2.headers.get("Cache-Control"), "public, max-age=31536000, immutable");
  assert.equal(res2.headers.get("Content-Disposition"), 'attachment; filename="Zan-0.3.0-darwin-arm64.dmg"');
  assert.equal(await res2.text(), "0123456789abcdef");
});

test("serves the same feed on zan.bz and the zan-surf.pages.dev fallback", async () => {
  for (const origin of ["https://zan.bz", "https://zan-surf.pages.dev"]) {
    const res = await onRequest({
      request: new Request(`${origin}/r/latest.json`),
      env: { ZAN_RELEASES: bucket },
      params: { path: ["latest.json"] },
    });
    assert.equal(res.status, 200, origin);
    assert.equal(await res.text(), '{"schemaVersion":1}', origin);
  }
});

test("supports single byte Range (206), invalid Range (416), and If-None-Match (304)", async () => {
  const r206 = await onRequest({
    request: new Request("https://zan-surf.pages.dev/r/releases/0.3.0/Zan-0.3.0-darwin-arm64.dmg", {
      headers: { Range: "bytes=2-5" },
    }),
    env: { ZAN_RELEASES: bucket },
    params: { path: ["releases", "0.3.0", "Zan-0.3.0-darwin-arm64.dmg"] },
  });
  assert.equal(r206.status, 206);
  assert.equal(r206.headers.get("Content-Range"), "bytes 2-5/16");
  assert.equal(r206.headers.get("Content-Length"), "4");
  assert.equal(await r206.text(), "2345");

  const r416 = await onRequest({
    request: new Request("https://zan-surf.pages.dev/r/releases/0.3.0/Zan-0.3.0-darwin-arm64.dmg", {
      headers: { Range: "bytes=99-120" },
    }),
    env: { ZAN_RELEASES: bucket },
    params: { path: ["releases", "0.3.0", "Zan-0.3.0-darwin-arm64.dmg"] },
  });
  assert.equal(r416.status, 416);

  const r304 = await onRequest({
    request: new Request("https://zan-surf.pages.dev/r/latest.json", {
      headers: { "If-None-Match": 'W/"etag-latest"' },
    }),
    env: { ZAN_RELEASES: bucket },
    params: { path: ["latest.json"] },
  });
  assert.equal(r304.status, 304);
});

test("blocks path traversal, non-allowlisted keys, and non-GET/HEAD methods", async () => {
  for (const badPath of [["secret.txt"], ["releases", "..", "secret.txt"], ["releases", "a\\b"]]) {
    const res = await onRequest({
      request: new Request("https://zan-surf.pages.dev/r/bad"),
      env: { ZAN_RELEASES: bucket },
      params: { path: badPath },
    });
    assert.equal(res.status, 404);
  }
  const res405 = await onRequest({
    request: new Request("https://zan-surf.pages.dev/r/latest.json", { method: "POST" }),
    env: { ZAN_RELEASES: bucket },
    params: { path: ["latest.json"] },
  });
  assert.equal(res405.status, 405);
});

// The Pages and release workflows both run this file. Exercise the actual homepage
// and the same R2 object interface as the public release proxy above.
const read = (file) => readFileSync(new URL("../public/" + file, import.meta.url), "utf8");
const index = read("index.html");
const csp = read("_headers").match(/Content-Security-Policy: (.+)/)[1];
const mac = "releases/1.2.3/new-arm64.dmg";
const win = "/r/releases/1.2.3/new-x64.exe";
const cacheControl = "public, max-age=60, stale-while-revalidate=300";

function feed({ version = "1.2.3", macUrl = mac, winUrl = win, label } = {}) {
  const manifest = {
    version,
    platforms: {
      "darwin-arm64": { installer: { url: macUrl, label } },
      "win32-x64": { installer: { url: winUrl } },
    },
  };
  return JSON.stringify({ signed: Buffer.from(JSON.stringify(manifest)).toString("base64") });
}

function homepage(body, { method = "GET", html = index, storage, waitUntil, status = 200 } = {}) {
  const request = new Request("https://zan-surf.pages.dev/?ref=home", {
    method, headers: { "If-None-Match": '"static"', Range: "bytes=0-10" },
  });
  const env = { ZAN_RELEASES: storage ?? makeBucket(body ? { "latest.json": { body: Buffer.from(body) } } : {}) };
  return home({
    request, env, waitUntil,
    next(asset = request) {
      if (method === "GET" || method === "HEAD") {
        assert.equal(asset.method, method);
        assert.equal(asset.headers.has("If-None-Match"), false);
        assert.equal(asset.headers.has("Range"), false);
      }
      return new Response(method === "HEAD" ? null : html, {
        status,
        headers: {
          "Content-Type": "text/html; charset=utf-8", "Content-Security-Policy": csp,
          "Content-Length": String(Buffer.byteLength(html)), ETag: '"static"', "Cache-Control": "no-cache",
        },
      });
    },
  });
}

test("the initial HTML contains exactly the live download fragment, before any script runs", async () => {
  const res = await homepage(feed({ label: '下载 & <img src=x> $&' }));
  assert.equal(res.status, 200);
  assert.equal(res.headers.get("Cache-Control"), cacheControl);
  assert.equal(res.headers.get("Content-Security-Policy"), csp);
  assert.equal(res.headers.get("ETag"), null);
  assert.equal(res.headers.get("Content-Length"), null);
  assert.deepEqual(downloads(fallback), fallback);
  const expected = index
    .replace(fallback.macos.url, "/r/" + mac)
    .replace(fallback.windows.url, win)
    .replace(fallback.checksums, "/r/releases/1.2.3/SHA256SUMS.txt")
    .replace(fallback.macos.label, () => "下载 &amp; &lt;img src=x&gt; $&amp;")
    .replace(`class="version">Version ${fallback.version}`, 'class="version" data-live-release>Version 1.2.3');
  assert.equal(await res.text(), expected);
});

async function assertStatic(res, expected = index) {
  assert.equal(res.status, 200);
  assert.equal(res.headers.get("Cache-Control"), "no-cache");
  assert.equal(res.headers.get("Content-Security-Policy"), csp);
  assert.equal(await res.text(), expected);
}

test("unsafe or mismatched fields keep the entire static download set", async () => {
  for (const macUrl of [
    "https://other.example/file.dmg", "//other.example/file.dmg", "javascript:alert(1)",
    "releases/1.2.3/../file.dmg", "releases/1.2.3/%2e%2e/file.dmg", "releases/1.2.3/..\\file.dmg",
    "releases/0.1.0/file.dmg", 'releases/1.2.3/a" onclick="x.dmg', [mac], null,
  ]) await assertStatic(await homepage(feed({ macUrl })));
  await assertStatic(await homepage(feed({ winUrl: mac })));
  await assertStatic(await homepage(feed({ version: '</span><script>alert(1)</script>' })));
  const changed = index.replace("data-checksums", "data-changed");
  await assertStatic(await homepage(feed(), { html: changed }), changed);
});

test("missing, malformed, oversized or unavailable R2 data leaves the page usable", async () => {
  for (const body of [null, "{", "null", "{}", '{"signed":"***"}', '{"signed":"ew=="}']) {
    await assertStatic(await homepage(body));
  }
  for (const storage of [
    false,
    { get() { throw new Error("R2 unavailable"); } },
    { get: () => ({ size: 2 ** 21, body: feed() }) },
    { get: () => new Promise(() => {}) },
  ]) await assertStatic(await homepage(null, { storage }));
});

test("HEAD has no body or static validator, and non-pages pass through without R2 reads", async () => {
  let reads = 0;
  const storage = { get() { reads++; } };
  const res = await homepage(null, { method: "HEAD", storage });
  assert.equal(res.status, 200);
  assert.equal(res.body, null);
  assert.equal(res.headers.get("Cache-Control"), cacheControl);
  assert.equal(res.headers.get("Content-Length"), null);
  assert.equal(res.headers.get("ETag"), null);
  assert.equal((await homepage(null, { storage, status: 404 })).status, 404);
  assert.equal((await homepage(null, { storage, method: "POST", status: 405 })).status, 405);
  assert.equal(reads, 0);
});

test("the edge cache reuses only valid releases, without caching the page", async (t) => {
  let cached;
  let write;
  let reads = 0;
  const cache = {
    async match(key) { return cached?.key === key ? cached.response : undefined; },
    async put(key, response) { cached = { key, response }; },
  };
  Object.defineProperty(globalThis, "caches", { configurable: true, value: { open: async () => cache } });
  t.after(() => { delete globalThis.caches; });
  const storage = { get: () => ({ body: ++reads === 1 ? "{}" : feed() }) };
  const opts = { storage, waitUntil(promise) { write = promise; } };
  await assertStatic(await homepage(null, opts));
  assert.equal(cached, undefined);
  const first = await (await homepage(null, opts)).text();
  await write;
  assert.match(first, /data-live-release/);
  assert.equal(cached.response.headers.get("Cache-Control"), "public, max-age=30");
  const second = await homepage(null, { ...opts, html: index + "<!-- new -->" });
  assert.equal(await second.text(), first + "<!-- new -->");
  assert.equal(reads, 2);
});
