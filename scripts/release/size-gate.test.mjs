import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { MAX_GROWTH_BYTES, artifactRoles, evaluateSizes, formatRow, loadLiveManifest, parseAllowance, runGate } from "./size-gate.mjs";

// Sizes of the published 0.3.8 and 0.4.0 artifacts (bytes).
const LIVE_038 = {
  version: "0.3.8",
  platforms: {
    "darwin-arm64": { installer: { size: 215534402 }, archive: { size: 211800000 } },
    "win32-x64": { installer: { size: 160617824 }, archive: { size: 219740000 } },
  },
};
const SIZES_040 = {
  "darwin-arm64/installer": 219006011,
  "darwin-arm64/archive": 215360000,
  "win32-x64/installer": 240323678,
  "win32-x64/archive": 331912680,
};
const blockedIds = (rows) => rows.filter((r) => r.blocked).map((r) => r.id);

test("the 0.3.8 -> 0.4.0 Windows growth is blocked and the macOS growth passes", () => {
  const rows = evaluateSizes({ version: "0.4.0", previous: LIVE_038, sizes: SIZES_040 });
  assert.deepEqual(blockedIds(rows), ["win32-x64/installer", "win32-x64/archive"]);
  assert.match(formatRow(rows[2], "0.3.8"), /^win32-x64\/installer: 153\.2 MiB -> 229\.2 MiB \(\+76\.0 MiB, \+49\.6%\) BLOCKED$/);
  assert.match(formatRow(rows[0], "0.3.8"), / ok$/);
});

test("growth must exceed both limits: large-but-small-share and small-but-large-share pass", () => {
  const prev = (size) => ({ version: "1.0.0", platforms: { "darwin-arm64": { installer: { size }, archive: { size } }, "win32-x64": { installer: { size }, archive: { size } } } });
  const all = (size) => ({ "darwin-arm64/installer": size, "darwin-arm64/archive": size, "win32-x64/installer": size, "win32-x64/archive": size });
  // +11 MiB on 400 MiB is under 10%.
  assert.deepEqual(blockedIds(evaluateSizes({ version: "1.0.1", previous: prev(400 << 20), sizes: all((400 << 20) + (11 << 20)) })), []);
  // +50% on 4 MiB is under 10 MiB.
  assert.deepEqual(blockedIds(evaluateSizes({ version: "1.0.1", previous: prev(4 << 20), sizes: all(6 << 20) })), []);
  // Exactly at the byte limit passes; one byte over (and over 10%) is blocked.
  assert.deepEqual(blockedIds(evaluateSizes({ version: "1.0.1", previous: prev(50 << 20), sizes: all((50 << 20) + MAX_GROWTH_BYTES) })), []);
  assert.equal(blockedIds(evaluateSizes({ version: "1.0.1", previous: prev(50 << 20), sizes: all((50 << 20) + MAX_GROWTH_BYTES + 1) })).length, 4);
  // Shrinking never blocks.
  assert.deepEqual(blockedIds(evaluateSizes({ version: "1.0.1", previous: prev(400 << 20), sizes: all(200 << 20) })), []);
});

test("an allowance lets through only the artifacts it names", () => {
  const allowance = parseAllowance("win32-x64/installer: Chromium 160 ships a second renderer DLL");
  const rows = evaluateSizes({ version: "0.4.0", previous: LIVE_038, sizes: SIZES_040, allowance });
  assert.deepEqual(blockedIds(rows), ["win32-x64/archive"]);
  assert.equal(rows[2].allowed, true);
  assert.match(formatRow(rows[2], "0.3.8"), / allowed$/);
});

test("allowance syntax: needs ids and a real reason, and rejects unknown artifacts", () => {
  assert.deepEqual([...parseAllowance("").ids], []);
  assert.throws(() => parseAllowance("just let it through"), /Size allowance must be/);
  assert.throws(() => parseAllowance("win32-x64/installer: ok"), /Size allowance must be/);
  assert.throws(() => parseAllowance(": no artifact named here"), /Size allowance must be/);
  assert.throws(() => parseAllowance("win32-x64/installer: a reason\n  win32-x64/archive: ok"), /one line/);
  assert.throws(
    () => evaluateSizes({ version: "0.4.0", previous: LIVE_038, sizes: SIZES_040, allowance: parseAllowance("linux/installer: no such artifact at all") }),
    /unknown artifact/,
  );
});

test("a first release, or a manifest without a size for a role, compares nothing for it", () => {
  assert.deepEqual(blockedIds(evaluateSizes({ version: "0.4.0", previous: null, sizes: SIZES_040 })), []);
  const partial = { version: "0.3.8", platforms: { "win32-x64": { installer: { size: 160617824 } } } };
  assert.deepEqual(blockedIds(evaluateSizes({ version: "0.4.0", previous: partial, sizes: SIZES_040 })), ["win32-x64/installer"]);
  assert.throws(() => evaluateSizes({ version: "0.4.0", previous: LIVE_038, sizes: { ...SIZES_040, "win32-x64/archive": 0 } }), /Missing size/);
});

const R2 = { dryRun: false, accountId: "0123456789abcdef0123456789abcdef", apiToken: "t", bucket: "zan-releases", networkRetry: { delaysMs: [0], sleep: async () => {} } };
const envelope = (payload) => new Response(JSON.stringify({ schemaVersion: 1, signed: Buffer.from(JSON.stringify(payload)).toString("base64"), sigs: [] }), { status: 200 });
const cfMissing = () => new Response(JSON.stringify({ success: false, errors: [{ code: 10007, message: "The specified key does not exist." }] }), { status: 404 });

function assetsWith(version, bytes) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-size-gate-"));
  for (const a of artifactRoles(version)) fs.writeFileSync(path.join(dir, a.file), Buffer.alloc(bytes[a.id]));
  return dir;
}
const MIB = 1 << 20;
const live = (version, zipMiB) => ({
  version,
  platforms: {
    "darwin-arm64": { installer: { size: 1 * MIB }, archive: { size: 1 * MIB } },
    "win32-x64": { installer: { size: 1 * MIB }, archive: { size: zipMiB * MIB } },
  },
});
const local = (zipMiB) => ({ "darwin-arm64/installer": 1 * MIB, "darwin-arm64/archive": 1 * MIB, "win32-x64/installer": 1 * MIB, "win32-x64/archive": zipMiB * MIB });

test("republishing the live version is still compared: identical files pass, a larger file under the same version is blocked", async () => {
  const quiet = { log: () => {}, err: () => {} };
  for (const [zip, code] of [[20, 0], [32, 1]]) {
    const dir = assetsWith("1.2.3", local(zip));
    try {
      assert.equal(await runGate({ version: "1.2.3", assetsDir: dir, r2Opts: R2, fetchImpl: async () => envelope(live("1.2.3", 20)), ...quiet }), code);
    } finally {
      fs.rmSync(dir, { recursive: true, force: true });
    }
  }
});

test("a new version over the limits exits 1 and names the artifact; with an allowance it exits 0 and logs the reason", async () => {
  const dir = assetsWith("1.2.4", local(32));
  try {
    const errs = [];
    assert.equal(await runGate({ version: "1.2.4", assetsDir: dir, r2Opts: R2, fetchImpl: async () => envelope(live("1.2.3", 20)), log: () => {}, err: (l) => errs.push(l) }), 1);
    assert.match(errs.join("\n"), /win32-x64\/archive grew/);
    const logs = [];
    const allow = "win32-x64/archive: bundles the new offline dictionary";
    assert.equal(await runGate({ version: "1.2.4", assetsDir: dir, allow, r2Opts: R2, fetchImpl: async () => envelope(live("1.2.3", 20)), log: (l) => logs.push(l), err: () => {} }), 0);
    assert.match(logs.join("\n"), /allowance \(win32-x64\/archive\): bundles the new offline dictionary/);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("only an explicit object-not-found from the bucket counts as a first release", async () => {
  assert.equal(await loadLiveManifest(R2, async () => cfMissing()), null);
  // A route-level 404, a 5xx, an empty object and a payload without version/platforms all stop the gate.
  await assert.rejects(() => loadLiveManifest(R2, async () => new Response("not found", { status: 404 })), /ambiguous HTTP 404/);
  await assert.rejects(() => loadLiveManifest(R2, async () => new Response("busy", { status: 503 })), /HTTP 503/);
  await assert.rejects(() => loadLiveManifest(R2, async () => new Response("{}", { status: 200 })), /not a signed envelope/);
  await assert.rejects(() => loadLiveManifest(R2, async () => envelope({})), /no version or platforms/);
  await assert.rejects(() => loadLiveManifest(R2, async () => envelope({ version: "1.0.0" })), /no version or platforms/);
  assert.equal((await loadLiveManifest(R2, async () => envelope(live("1.2.3", 20)))).version, "1.2.3");
});

test("a live manifest with no comparable size at all stops the gate; one missing role does not", async () => {
  const dir = assetsWith("1.2.4", local(20));
  const quiet = { log: () => {}, err: () => {} };
  try {
    for (const platforms of [{}, [], { "win32-x64": { installer: {} } }]) {
      await assert.rejects(
        () => runGate({ version: "1.2.4", assetsDir: dir, r2Opts: R2, fetchImpl: async () => envelope({ version: "1.2.3", platforms }), ...quiet }),
        /no size for any of the four artifacts/,
      );
    }
    const oneMissing = live("1.2.3", 20);
    delete oneMissing.platforms["darwin-arm64"].archive;
    assert.equal(await runGate({ version: "1.2.4", assetsDir: dir, r2Opts: R2, fetchImpl: async () => envelope(oneMissing), ...quiet }), 0);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});
