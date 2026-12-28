import assert from "node:assert/strict";
import test from "node:test";
import { probePinUrl, verifyPins } from "./verify-host-pins.mjs";

function makeManifest(r2BaseUrl = "https://old.example.com") {
  return {
    r2BaseUrl,
    artifacts: {
      "darwin-arm64": {
        url: "0.5.8/zan-engine-0.5.8-darwin-arm64.tar.gz",
        sha256: "a".repeat(64),
        size: 171764503,
        build: { gnProfile: "default" },
        deltas: [
          {
            fromEngineVersion: "0.5.6",
            url: "0.5.8/deltas/darwin-arm64-from-0.5.6.zdelta",
            sha256: "b".repeat(64),
            size: 149237892,
          },
        ],
      },
      "win32-x64": {
        url: "0.5.8/zan-engine-0.5.8-win32-x64.zip",
        sha256: "c".repeat(64),
        size: 222338916,
        build: { gnProfile: "default" },
        deltas: [],
      },
    },
  };
}

function fakeResponse(status, headers = {}) {
  const map = new Map(Object.entries(headers).map(([k, v]) => [k.toLowerCase(), String(v)]));
  return {
    status,
    headers: { get: (k) => map.get(k.toLowerCase()) ?? null },
    body: { cancel: async () => {} },
  };
}

test("same sha and same URLs make zero network requests", async () => {
  const prev = makeManifest("https://engine.zan.bz");
  const next = structuredClone(prev);
  let reads = 0;
  let probes = 0;
  const reports = await verifyPins(
    prev,
    next,
    async () => { reads++; return null; },
    async () => { probes++; },
  );
  assert.deepEqual(reports, []);
  assert.equal(reads, 0);
  assert.equal(probes, 0);
});

test("same sha with changed r2BaseUrl probes all main artifacts and deltas via HEAD", async () => {
  const prev = makeManifest("https://pub-old.r2.dev");
  const next = makeManifest("https://engine.zan.bz");
  const calls = [];
  const sizes = new Map([
    ["https://engine.zan.bz/0.5.8/zan-engine-0.5.8-darwin-arm64.tar.gz", 171764503],
    ["https://engine.zan.bz/0.5.8/deltas/darwin-arm64-from-0.5.6.zdelta", 149237892],
    ["https://engine.zan.bz/0.5.8/zan-engine-0.5.8-win32-x64.zip", 222338916],
  ]);
  const fakeFetch = async (url, init) => {
    calls.push({ url, method: init.method });
    return fakeResponse(200, { "content-length": sizes.get(url) });
  };
  let reads = 0;
  const reports = await verifyPins(
    prev,
    next,
    async () => { reads++; return null; },
    (url, size, label) => probePinUrl(url, size, label, fakeFetch),
  );
  assert.deepEqual(reports, []);
  assert.equal(reads, 0);
  assert.deepEqual(calls, [
    { url: "https://engine.zan.bz/0.5.8/zan-engine-0.5.8-darwin-arm64.tar.gz", method: "HEAD" },
    { url: "https://engine.zan.bz/0.5.8/deltas/darwin-arm64-from-0.5.6.zdelta", method: "HEAD" },
    { url: "https://engine.zan.bz/0.5.8/zan-engine-0.5.8-win32-x64.zip", method: "HEAD" },
  ]);
});

test("HEAD 405 falls back to GET Range: bytes=0-0 and validates Content-Range total size", async () => {
  const seen = [];
  const fakeFetch = async (url, init) => {
    seen.push({ url, method: init.method, range: init.headers?.Range });
    if (init.method === "HEAD") return fakeResponse(405);
    return fakeResponse(206, { "content-range": "bytes 0-0/12345" });
  };
  const res = await probePinUrl("https://engine.zan.bz/0.5.8/host.tar.gz", 12345, "mac host", fakeFetch);
  assert.equal(res.method, "GET");
  assert.equal(res.status, 206);
  assert.equal(res.size, 12345);
  assert.deepEqual(seen, [
    { url: "https://engine.zan.bz/0.5.8/host.tar.gz", method: "HEAD", range: undefined },
    { url: "https://engine.zan.bz/0.5.8/host.tar.gz", method: "GET", range: "bytes=0-0" },
  ]);
});

test("404 or byte-length mismatch on main artifact or delta fails verification", async () => {
  const prev = makeManifest("https://pub-old.r2.dev");
  const next = makeManifest("https://engine.zan.bz");

  const notFoundOnDelta = async (url) => {
    if (url.includes(".zdelta")) return fakeResponse(404);
    return fakeResponse(200, { "content-length": 171764503 });
  };
  await assert.rejects(
    verifyPins(prev, next, async () => null, (u, s, l) => probePinUrl(u, s, l, notFoundOnDelta)),
    /HTTP 404.*delta/,
  );

  const wrongLengthOnMain = async () => fakeResponse(200, { "content-length": 999 });
  await assert.rejects(
    verifyPins(prev, next, async () => null, (u, s, l) => probePinUrl(u, s, l, wrongLengthOnMain)),
    /size mismatch/,
  );

  const wrongRangeLength = async (_u, init) => {
    if (init.method === "HEAD") return fakeResponse(405);
    return fakeResponse(206, { "content-range": "bytes 0-0/999" });
  };
  await assert.rejects(
    probePinUrl("https://engine.zan.bz/0.5.8/host.tar.gz", 12345, "mac host", wrongRangeLength),
    /Range GET size mismatch/,
  );
});

test("same r2BaseUrl with changed artifact or delta URL/sha256/size probes only changed items", async () => {
  const prev = makeManifest("https://engine.zan.bz");
  const next = makeManifest("https://engine.zan.bz");
  next.artifacts["darwin-arm64"].deltas[0].url = "0.5.8/deltas/darwin-arm64-from-0.5.6-v2.zdelta";
  const probed = [];
  await verifyPins(prev, next, async () => null, async (url, size) => {
    probed.push({ url, size });
  });
  assert.deepEqual(probed, [
    { url: "https://engine.zan.bz/0.5.8/deltas/darwin-arm64-from-0.5.6-v2.zdelta", size: 149237892 },
  ]);

  const nextSameUrlNewSize = makeManifest("https://engine.zan.bz");
  nextSameUrlNewSize.artifacts["darwin-arm64"].deltas[0].size = 150000000;
  probed.length = 0;
  await verifyPins(prev, nextSameUrlNewSize, async () => null, async (url, size) => {
    probed.push({ url, size });
  });
  assert.deepEqual(probed, [
    { url: "https://engine.zan.bz/0.5.8/deltas/darwin-arm64-from-0.5.6.zdelta", size: 150000000 },
  ]);

  const nextSameUrlNewSha = makeManifest("https://engine.zan.bz");
  nextSameUrlNewSha.artifacts["darwin-arm64"].deltas[0].sha256 = "f".repeat(64);
  probed.length = 0;
  await verifyPins(prev, nextSameUrlNewSha, async () => null, async (url, size) => {
    probed.push({ url, size });
  });
  assert.deepEqual(probed, [
    { url: "https://engine.zan.bz/0.5.8/deltas/darwin-arm64-from-0.5.6.zdelta", size: 149237892 },
  ]);
});

test("changed host sha256 compares inventories and also probes all new deltas", async () => {
  const prev = makeManifest("https://engine.zan.bz");
  const next = makeManifest("https://engine.zan.bz");
  next.artifacts["win32-x64"].sha256 = "d".repeat(64);
  next.artifacts["win32-x64"].deltas = [
    {
      fromEngineVersion: "0.5.8",
      url: "0.5.9/deltas/win32-x64-from-0.5.8.zdelta",
      sha256: "e".repeat(64),
      size: 54321,
    },
  ];
  const core = ["chrome.exe", "chrome.dll", "chrome_elf.dll"].map((p) => ({ path: p, bytes: 8192, executable: true }));
  const inv = { schema: 1, platform: "win32-x64", profile: "default", role: "host", compressedBytes: 100, files: core };
  const probed = [];
  const reports = await verifyPins(
    prev,
    next,
    async () => inv,
    async (url, size) => { probed.push({ url, size }); },
  );
  assert.equal(reports.length, 1);
  assert.equal(reports[0].passed, true);
  assert.deepEqual(probed, [
    { url: "https://engine.zan.bz/0.5.9/deltas/win32-x64-from-0.5.8.zdelta", size: 54321 },
  ]);
});

test("changed host sha256 across gnProfile (default -> release and release -> default) compares with old/new profiles and reports profileChange", async () => {
  const core = ["chrome.exe", "chrome.dll", "chrome_elf.dll"].map((p) => ({ path: p, bytes: 8192, executable: true }));

  for (const [fromProfile, toProfile] of [
    ["default", "release"],
    ["release", "default"],
  ]) {
    const prev = makeManifest("https://engine.zan.bz");
    const next = makeManifest("https://engine.zan.bz");
    prev.artifacts["win32-x64"].build.gnProfile = fromProfile;
    next.artifacts["win32-x64"].build.gnProfile = toProfile;
    next.artifacts["win32-x64"].sha256 = "d".repeat(64);
    const seenIds = [];
    const reports = await verifyPins(
      prev,
      next,
      async (_m, id) => {
        seenIds.push(id);
        return { schema: 1, ...id, compressedBytes: 100, files: core };
      },
      async () => {},
    );
    assert.equal(reports.length, 1);
    assert.equal(reports[0].passed, true);
    assert.deepEqual(reports[0].profileChange, { from: fromProfile, to: toProfile });
    assert.deepEqual(
      seenIds.map((x) => x.profile),
      [fromProfile, toProfile],
    );
  }
});
