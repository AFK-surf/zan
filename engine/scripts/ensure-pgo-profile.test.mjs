import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import {
  PGO_BASE_URL,
  PGO_TARGET_BY_PLATFORM,
  V8_PGO_BASE_URL,
  ensurePgoProfile,
  ensureV8BuiltinsPgoProfiles,
  readPgoProfileName,
  readV8Version,
} from "./ensure-pgo-profile.mjs";

const SAMPLE_MAC_PGO = "chrome-mac-arm-main-1760000000-0123456789abcdef0123456789abcdef01234567.profdata";
const SAMPLE_WIN_PGO = "chrome-win64-main-1760000000-fedcba9876543210fedcba9876543210fedcba98.profdata";

function makeChromiumSrc(t, target, content) {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-pgo-test-"));
  t.after(() => fs.rmSync(tmp, { recursive: true, force: true }));
  const pgoTxt = path.join(tmp, "chrome", "build", `${target}.pgo.txt`);
  fs.mkdirSync(path.dirname(pgoTxt), { recursive: true });
  if (content !== null) fs.writeFileSync(pgoTxt, content, "utf8");
  return tmp;
}

test("readPgoProfileName resolves mac-arm and win64 and rejects invalid filenames or platforms", (t) => {
  assert.equal(PGO_TARGET_BY_PLATFORM["darwin-arm64"], "mac-arm");
  assert.equal(PGO_TARGET_BY_PLATFORM["win32-x64"], "win64");
  assert.equal(PGO_BASE_URL, "https://storage.googleapis.com/chromium-optimization-profiles/pgo_profiles");

  const macSrc = makeChromiumSrc(t, "mac-arm", `${SAMPLE_MAC_PGO}\n`);
  assert.equal(readPgoProfileName(macSrc, "darwin-arm64"), SAMPLE_MAC_PGO);

  const winSrc = makeChromiumSrc(t, "win64", `  ${SAMPLE_WIN_PGO}  \n`);
  assert.equal(readPgoProfileName(winSrc, "win32-x64"), SAMPLE_WIN_PGO);

  assert.throws(() => readPgoProfileName(macSrc, "linux-x64"), /Unsupported platform/);

  const missingSrc = makeChromiumSrc(t, "mac-arm", null);
  assert.throws(() => readPgoProfileName(missingSrc, "darwin-arm64"), /Missing Chromium PGO pointer file/);

  for (const bad of [
    "",
    "   \n",
    "../chrome-escape.profdata",
    "sub/chrome-escape.profdata",
    "chrome-bad..name.profdata",
    "not-chrome.profdata",
    "chrome-noext.bin",
    "chrome-space name.profdata",
  ]) {
    const badSrc = makeChromiumSrc(t, "mac-arm", bad);
    assert.throws(() => readPgoProfileName(badSrc, "darwin-arm64"), /Invalid PGO profile filename/);
  }
});

test("ensurePgoProfile downloads via streaming fetch, retries transient errors, and preserves mtime on subsequent calls", async (t) => {
  const src = makeChromiumSrc(t, "mac-arm", `${SAMPLE_MAC_PGO}\n`);
  const payload = Buffer.alloc(2048, 0x42);
  let attempts = 0;
  let seenUrl = "";

  const fetchImpl = async (url) => {
    seenUrl = url;
    attempts++;
    if (attempts === 1) {
      return { ok: false, status: 503, body: { cancel: async () => {} } };
    }
    const stream = new ReadableStream({
      start(controller) {
        controller.enqueue(payload.subarray(0, 1024));
        controller.enqueue(payload.subarray(1024));
        controller.close();
      },
    });
    return { ok: true, status: 200, body: stream };
  };

  const first = await ensurePgoProfile({
    chromiumSrc: src,
    platform: "darwin-arm64",
    minBytes: 1024,
    fetchImpl,
    log: () => {},
  });
  assert.equal(attempts, 2);
  assert.equal(seenUrl, `${PGO_BASE_URL}/${SAMPLE_MAC_PGO}`);
  assert.equal(first.downloaded, true);
  assert.equal(first.name, SAMPLE_MAC_PGO);
  assert.equal(first.size, 2048);
  assert.equal(first.path, path.join(src, "chrome", "build", "pgo_profiles", SAMPLE_MAC_PGO));
  assert.equal(fs.readFileSync(first.path).equals(payload), true);

  // Set a known old mtime and verify a second call does not fetch or modify mtime.
  const oldTime = new Date("2025-02-03T04:05:06.000Z");
  fs.utimesSync(first.path, oldTime, oldTime);
  const beforeMtime = fs.statSync(first.path).mtimeMs;

  const second = await ensurePgoProfile({
    chromiumSrc: src,
    platform: "darwin-arm64",
    minBytes: 1024,
    fetchImpl: async () => {
      throw new Error("fetch must not be called when valid PGO profile already exists");
    },
    log: () => {},
  });
  assert.equal(second.downloaded, false);
  assert.equal(second.size, 2048);
  assert.equal(fs.statSync(first.path).mtimeMs, beforeMtime);
});

test("ensurePgoProfile cleans up temporary files when download fails or payload is below minBytes", async (t) => {
  const src = makeChromiumSrc(t, "win64", `${SAMPLE_WIN_PGO}\n`);
  const pgoDir = path.join(src, "chrome", "build", "pgo_profiles");

  await assert.rejects(
    () =>
      ensurePgoProfile({
        chromiumSrc: src,
        platform: "win32-x64",
        minBytes: 4096,
        maxAttempts: 2,
        fetchImpl: async () => ({
          ok: true,
          status: 200,
          arrayBuffer: async () => Buffer.alloc(128, 0x11),
        }),
        log: () => {},
      }),
    /smaller than minBytes/,
  );

  assert.equal(fs.existsSync(path.join(pgoDir, SAMPLE_WIN_PGO)), false);
  assert.deepEqual(fs.readdirSync(pgoDir), [], "temporary .tmp files must be removed on failure");
});

function writeV8VersionHeader(chromiumSrc, [major, minor, build, patch]) {
  const header = path.join(chromiumSrc, "v8", "include", "v8-version.h");
  fs.mkdirSync(path.dirname(header), { recursive: true });
  fs.writeFileSync(
    header,
    `#define V8_MAJOR_VERSION ${major}\n#define V8_MINOR_VERSION ${minor}\n#define V8_BUILD_NUMBER ${build}\n#define V8_PATCH_LEVEL ${patch}\n`,
    "utf8",
  );
}

test("readV8Version parses v8-version.h and skips build=0 patch=0", (t) => {
  const src = makeChromiumSrc(t, "mac-arm", `${SAMPLE_MAC_PGO}\n`);
  writeV8VersionHeader(src, [15, 9, 128, 73]);
  assert.deepEqual(readV8Version(src), { version: "15.9.128.73", hasProfiles: true });

  writeV8VersionHeader(src, [15, 9, 0, 0]);
  assert.deepEqual(readV8Version(src), { version: "15.9.0.0", hasProfiles: false });
});

test("ensureV8BuiltinsPgoProfiles downloads profiles + meta.json, skips optional 404, fails on required x64 404, rejects path traversal, and preserves mtime", async (t) => {
  const src = makeChromiumSrc(t, "mac-arm", `${SAMPLE_MAC_PGO}\n`);
  writeV8VersionHeader(src, [15, 9, 128, 73]);
  const v8Dir = path.join(src, "v8", "tools", "builtins-pgo", "profiles");
  const ver = "15.9.128.73";

  // 1) Download meta.json + x64.profile + x86.profile, skipping optional 404 (x86-rl.profile).
  const metaPayload = JSON.stringify({ version: ver, revision: "a".repeat(40), profile: ["x64", "x86", "x86-rl"] });
  const profBytes = Buffer.alloc(2048, 0x33);
  const res1 = await ensureV8BuiltinsPgoProfiles({
    chromiumSrc: src,
    v8MinBytes: 1024,
    fetchImpl: async (url) => {
      if (url === `${V8_PGO_BASE_URL}/${ver}/meta.json`) {
        return { ok: true, status: 200, arrayBuffer: async () => Buffer.from(metaPayload) };
      }
      if (url.endsWith("/x64.profile") || url.endsWith("/x86.profile")) {
        return { ok: true, status: 200, arrayBuffer: async () => profBytes };
      }
      return { ok: false, status: 404, body: { cancel: async () => {} } };
    },
    log: () => {},
  });
  assert.equal(res1.downloaded, true);
  assert.equal(res1.version, ver);
  assert.deepEqual(res1.files, ["x64.profile", "x86.profile"]);
  assert.equal(fs.existsSync(path.join(v8Dir, "meta.json")), true);

  // 2) Existing matching meta.json + files -> idempotent, preserves mtime.
  const x64Path = path.join(v8Dir, "x64.profile");
  const oldTime = new Date("2025-03-04T05:06:07.000Z");
  fs.utimesSync(x64Path, oldTime, oldTime);
  const beforeMtime = fs.statSync(x64Path).mtimeMs;
  // Remove x86-rl from meta.json to simulate complete local set
  fs.writeFileSync(path.join(v8Dir, "meta.json"), JSON.stringify({ version: ver, profile: ["x64", "x86"] }));
  const res2 = await ensureV8BuiltinsPgoProfiles({
    chromiumSrc: src,
    v8MinBytes: 1024,
    fetchImpl: async () => {
      throw new Error("must not fetch when V8 profiles already present");
    },
    log: () => {},
  });
  assert.equal(res2.downloaded, false);
  assert.equal(fs.statSync(x64Path).mtimeMs, beforeMtime);

  // 3) Required x64.profile 404 -> rejects.
  const srcFail = makeChromiumSrc(t, "mac-arm", `${SAMPLE_MAC_PGO}\n`);
  writeV8VersionHeader(srcFail, [15, 9, 128, 73]);
  await assert.rejects(
    () =>
      ensureV8BuiltinsPgoProfiles({
        chromiumSrc: srcFail,
        v8MinBytes: 1024,
        maxAttempts: 1,
        fetchImpl: async (url) => {
          if (url.endsWith("/meta.json")) {
            return { ok: true, status: 200, arrayBuffer: async () => Buffer.from(JSON.stringify({ version: ver, profile: ["x64"] })) };
          }
          return { ok: false, status: 404, body: { cancel: async () => {} } };
        },
        log: () => {},
      }),
    /HTTP 404/,
  );

  // 4) Malicious profile name in meta.json -> rejects path traversal.
  const srcBad = makeChromiumSrc(t, "mac-arm", `${SAMPLE_MAC_PGO}\n`);
  writeV8VersionHeader(srcBad, [15, 9, 128, 73]);
  await assert.rejects(
    () =>
      ensureV8BuiltinsPgoProfiles({
        chromiumSrc: srcBad,
        maxAttempts: 1,
        fetchImpl: async () => ({
          ok: true,
          status: 200,
          arrayBuffer: async () => Buffer.from(JSON.stringify({ version: ver, profile: ["../escape"] })),
        }),
        log: () => {},
      }),
    /Invalid V8 profile name/,
  );
});
