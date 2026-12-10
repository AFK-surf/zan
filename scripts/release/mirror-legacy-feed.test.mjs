import assert from "node:assert/strict";
import test from "node:test";
import { compareVersions, manifestObjects, planMirror } from "./mirror-legacy-feed.mjs";

const sha = (c) => c.repeat(64);
const manifest = (version, extra = {}) => ({
  version,
  platforms: {
    "darwin-arm64": {
      installer: { url: `releases/${version}/Zan-${version}-darwin-arm64.dmg`, sha256: sha("a"), size: 10 },
      archive: { url: `releases/${version}/Zan-${version}-darwin-arm64.tar.gz`, sha256: sha("b"), size: 20 },
      deltas: [{ url: `releases/${version}/deltas/darwin-arm64-from-0.3.0.zdelta`, sha256: sha("c"), size: 5 }],
    },
    "win32-x64": {
      installer: { url: `releases/${version}/Zan-Setup-${version}-win32-x64.exe`, sha256: sha("d"), size: 30 },
      archive: { url: `releases/${version}/Zan-${version}-win32-x64.zip`, sha256: sha("e"), size: 40 },
    },
  },
  ...extra,
});

test("compareVersions orders releases and prereleases", () => {
  assert.equal(compareVersions("0.3.5", "0.3.3"), 1);
  assert.equal(compareVersions("0.3.3", "0.3.5"), -1);
  assert.equal(compareVersions("0.3.10", "0.3.9"), 1);
  assert.equal(compareVersions("0.3.5", "0.3.5"), 0);
  assert.equal(compareVersions("0.3.4", "0.3.4-preview.6"), 1);
  assert.equal(compareVersions("0.3.4-preview.6", "0.3.4"), -1);
  assert.throws(() => compareVersions("0.3", "0.3.5"));
});

test("manifestObjects lists every named object once, shell and deltas included", () => {
  const m = manifest("0.3.5", { shell: { url: "releases/0.3.5/zan-shell-0.3.5.tar.gz", sha256: sha("f"), size: 7 } });
  const keys = manifestObjects(m).map((o) => o.key);
  assert.deepEqual(keys, [
    "releases/0.3.5/zan-shell-0.3.5.tar.gz",
    "releases/0.3.5/Zan-0.3.5-darwin-arm64.dmg",
    "releases/0.3.5/Zan-0.3.5-darwin-arm64.tar.gz",
    "releases/0.3.5/deltas/darwin-arm64-from-0.3.0.zdelta",
    "releases/0.3.5/Zan-Setup-0.3.5-win32-x64.exe",
    "releases/0.3.5/Zan-0.3.5-win32-x64.zip",
  ]);
});

test("manifestObjects refuses keys outside the version's own prefix and objects without a hash", () => {
  for (const url of ["latest.json", "releases/0.3.3/Zan-0.3.3-win32-x64.zip", "releases/0.3.5/../latest.json", "https://evil.example/x"]) {
    const m = manifest("0.3.5");
    m.platforms["win32-x64"].archive.url = url;
    assert.throws(() => manifestObjects(m), /outside/);
  }
  const noHash = manifest("0.3.5");
  noHash.platforms["win32-x64"].archive.sha256 = "";
  assert.throws(() => manifestObjects(noHash), /sha256/);
  assert.throws(() => manifestObjects({ version: "0.3.5", platforms: {} }), /no objects/);
});

test("planMirror advances, refreshes, never goes back, and ttl-only never changes version", () => {
  assert.deepEqual(planMirror({ version: "0.3.5" }, { version: "0.3.3" }), { action: "advance", from: "0.3.3", to: "0.3.5" });
  assert.deepEqual(planMirror({ version: "0.3.5" }, { version: "0.3.5" }), { action: "refresh", from: "0.3.5", to: "0.3.5" });
  assert.throws(() => planMirror({ version: "0.3.3" }, { version: "0.3.5" }), /back/);
  assert.equal(planMirror({ version: "0.3.5" }, { version: "0.3.3" }, { ttlOnly: true }).action, "skip");
  assert.equal(planMirror({ version: "0.3.5" }, { version: "0.3.5" }, { ttlOnly: true }).action, "refresh");
});
