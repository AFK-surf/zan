import assert from "node:assert/strict";
import test from "node:test";
import { onRequest } from "../functions/r/[[path]].js";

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
    request: new Request("https://zan-browser.pages.dev/r/latest.json"),
    env: { ZAN_RELEASES: bucket },
    params: { path: ["latest.json"] },
  });
  assert.equal(res1.status, 200);
  assert.equal(res1.headers.get("Cache-Control"), "no-cache");
  assert.equal(res1.headers.get("Content-Disposition"), null);
  assert.equal(await res1.text(), '{"schemaVersion":1}');

  const res2 = await onRequest({
    request: new Request("https://zan-browser.pages.dev/r/releases/0.3.0/Zan-0.3.0-darwin-arm64.dmg"),
    env: { ZAN_RELEASES: bucket },
    params: { path: ["releases", "0.3.0", "Zan-0.3.0-darwin-arm64.dmg"] },
  });
  assert.equal(res2.status, 200);
  assert.equal(res2.headers.get("Cache-Control"), "public, max-age=31536000, immutable");
  assert.equal(res2.headers.get("Content-Disposition"), 'attachment; filename="Zan-0.3.0-darwin-arm64.dmg"');
  assert.equal(await res2.text(), "0123456789abcdef");
});

test("supports single byte Range (206), invalid Range (416), and If-None-Match (304)", async () => {
  const r206 = await onRequest({
    request: new Request("https://zan-browser.pages.dev/r/releases/0.3.0/Zan-0.3.0-darwin-arm64.dmg", {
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
    request: new Request("https://zan-browser.pages.dev/r/releases/0.3.0/Zan-0.3.0-darwin-arm64.dmg", {
      headers: { Range: "bytes=99-120" },
    }),
    env: { ZAN_RELEASES: bucket },
    params: { path: ["releases", "0.3.0", "Zan-0.3.0-darwin-arm64.dmg"] },
  });
  assert.equal(r416.status, 416);

  const r304 = await onRequest({
    request: new Request("https://zan-browser.pages.dev/r/latest.json", {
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
      request: new Request("https://zan-browser.pages.dev/r/bad"),
      env: { ZAN_RELEASES: bucket },
      params: { path: badPath },
    });
    assert.equal(res.status, 404);
  }
  const res405 = await onRequest({
    request: new Request("https://zan-browser.pages.dev/r/latest.json", { method: "POST" }),
    env: { ZAN_RELEASES: bucket },
    params: { path: ["latest.json"] },
  });
  assert.equal(res405.status, 405);
});
