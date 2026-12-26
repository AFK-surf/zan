import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { parseIncludes, verifyUpstreamHeaders } from "./verify-m159-headers.mjs";

const COMMIT = "d5259508ce2741a8a95a777bc5322901f84ffbf2";

async function withFixture({ overlay = {}, patches = {}, withCache = false } = {}, fn) {
  const repoDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-hdr-test-"));
  const cacheDir = withCache ? fs.mkdtempSync(path.join(os.tmpdir(), "zan-hdr-cache-")) : undefined;
  fs.writeFileSync(
    path.join(repoDir, "engine-manifest.json"),
    JSON.stringify({ chromiumVersion: "159.0.8154.113", chromiumCommit: COMMIT }, null, 2),
  );
  fs.mkdirSync(path.join(repoDir, "engine/overlay/chrome/browser/ui/zan"), { recursive: true });
  fs.mkdirSync(path.join(repoDir, "engine/patches"), { recursive: true });
  for (const [rel, content] of Object.entries(overlay)) {
    const full = path.join(repoDir, "engine/overlay", rel);
    fs.mkdirSync(path.dirname(full), { recursive: true });
    fs.writeFileSync(full, content);
  }
  for (const [name, content] of Object.entries(patches)) {
    fs.writeFileSync(path.join(repoDir, "engine/patches", name), content);
  }
  try {
    return await fn({ repoDir, cacheDir });
  } finally {
    fs.rmSync(repoDir, { recursive: true, force: true });
    if (cacheDir) fs.rmSync(cacheDir, { recursive: true, force: true });
  }
}

function mockFetch(statusByHeader) {
  const calls = [];
  const fetchImpl = async (url, opts) => {
    calls.push({ url, method: opts?.method });
    for (const [header, result] of Object.entries(statusByHeader)) {
      if (url.includes(`/${header}?format=TEXT`) || url.endsWith(`/${header}`)) {
        if (typeof result === "function") return result(url, opts);
        if (result instanceof Error) throw result;
        return { status: result };
      }
    }
    return { status: 404 };
  };
  return { fetchImpl, calls };
}

test("parseIncludes covers #include, #import, whitespace variants, angle brackets, and patch + lines", () => {
  const cpp = [
    '#include "base/logging.h"',
    '#  include\t  <ui/gfx/native_widget_types.h>',
    '  #\timport   "chrome/browser/ui/zan/zan_mac.h"',
    '#import <Cocoa/Cocoa.h>',
    '// #include "base/commented_out.h"',
  ].join("\n");
  assert.deepEqual(parseIncludes(cpp), [
    { header: "base/logging.h", isAngled: false, line: 1 },
    { header: "ui/gfx/native_widget_types.h", isAngled: true, line: 2 },
    { header: "chrome/browser/ui/zan/zan_mac.h", isAngled: false, line: 3 },
    { header: "Cocoa/Cocoa.h", isAngled: true, line: 4 },
  ]);

  const patch = [
    "+++ b/chrome/browser/ui/views/frame/browser_view.cc",
    ' #include "base/context_line.h"',
    '-#include "ui/gfx/removed_in_old.h"',
    '+#include "ui/gfx/added_in_patch.h"',
    "+#  include\t<ui/gfx/native_widget_types.h>",
  ].join("\n");
  assert.deepEqual(parseIncludes(patch, { isPatch: true }), [
    { header: "ui/gfx/added_in_patch.h", isAngled: false, line: 4 },
    { header: "ui/gfx/native_widget_types.h", isAngled: true, line: 5 },
  ]);
});

test("passes valid upstream, local overlay, system, generated, and DEPS headers", () =>
  withFixture(
    {
      withCache: true,
      overlay: {
        "chrome/browser/ui/zan/zan_helper.h": "#pragma once\n",
        "chrome/browser/ui/zan/zan_feature.cc": [
          "#include <windows.h>",
          "#include <vector>",
          "#include <AppKit/AppKit.h>",
          '#include "zan_helper.h"',
          '#include "chrome/browser/ui/zan/zan_helper.h"',
          '#include "base/logging.h"',
          '#include "ui/gfx/native_ui_types.h"',
          '#include "ui/accessibility/ax_enums.mojom.h"',
          '#include "extensions/buildflags/buildflags.h"',
          '#include "chrome/app/vector_icons/vector_icons.h"',
          '#include "chrome/common/chrome_version.h"',
          '#include "third_party/skia/include/core/SkColor.h"',
        ].join("\n"),
      },
    },
    async ({ repoDir, cacheDir }) => {
      const { fetchImpl } = mockFetch({ "base/logging.h": 200, "ui/gfx/native_ui_types.h": 200 });
      const res = await verifyUpstreamHeaders({ repoDir, cacheDir, fetchImpl });
      assert.equal(res.ok, true);
      assert.equal(res.checkedCount, 2);
      assert.equal(res.localCount, 2);
      assert.equal(res.systemCount, 3);
      assert.deepEqual(res.skippedGenerated, [
        "chrome/app/vector_icons/vector_icons.h",
        "chrome/common/chrome_version.h",
        "extensions/buildflags/buildflags.h",
        "ui/accessibility/ax_enums.mojom.h",
      ]);
      assert.deepEqual(res.skippedDeps, ["third_party/skia/include/core/SkColor.h"]);
    },
  ));

test("replays #1142 and catches angle-bracket, whitespace, #import, and patch + line missing headers", () =>
  withFixture(
    {
      overlay: {
        "chrome/browser/ui/zan/zan_compact_topbar_controller.h":
          '#pragma once\n#include "base/memory/raw_ptr.h"\n#include "ui/gfx/native_widget_types.h"\n',
        "chrome/browser/ui/zan/variants.mm":
          '#include <ui/gfx/native_widget_types.h>\n#   include\t\t"ui/gfx/deleted_a.h"\n#\timport   "ui/gfx/deleted_b.h"\n',
      },
      patches: {
        "0005-windows-compact-header.patch":
          'diff --git a/chrome/browser/ui/views/frame/browser_frame_view_win.cc b/chrome/browser/ui/views/frame/browser_frame_view_win.cc\n+++ b/chrome/browser/ui/views/frame/browser_frame_view_win.cc\n+#include "ui/gfx/deleted_in_patch.h"\n',
      },
    },
    async ({ repoDir }) => {
      const { fetchImpl } = mockFetch({ "base/memory/raw_ptr.h": 200 });
      const res = await verifyUpstreamHeaders({ repoDir, useCache: false, fetchImpl });
      assert.equal(res.ok, false);
      assert.deepEqual(res.missing, [
        `engine/overlay/chrome/browser/ui/zan/variants.mm:1 -> missing upstream header ui/gfx/native_widget_types.h at ${COMMIT}`,
        `engine/overlay/chrome/browser/ui/zan/variants.mm:2 -> missing upstream header ui/gfx/deleted_a.h at ${COMMIT}`,
        `engine/overlay/chrome/browser/ui/zan/variants.mm:3 -> missing upstream header ui/gfx/deleted_b.h at ${COMMIT}`,
        `engine/overlay/chrome/browser/ui/zan/zan_compact_topbar_controller.h:3 -> missing upstream header ui/gfx/native_widget_types.h at ${COMMIT}`,
        `engine/patches/0005-windows-compact-header.patch:3 -> missing upstream header ui/gfx/deleted_in_patch.h at ${COMMIT}`,
      ]);
    },
  ));

test("fails closed on HTTP 500/network exceptions, caches 200 only, and supports --chromium-src offline", async () => {
  await withFixture(
    { overlay: { "chrome/browser/ui/zan/net_fail.cc": '#include "base/server_500.h"\n#include "base/net_throw.h"\n' } },
    async ({ repoDir }) => {
      const { fetchImpl } = mockFetch({ "base/server_500.h": 500, "base/net_throw.h": new Error("ECONNRESET") });
      const res = await verifyUpstreamHeaders({ repoDir, useCache: false, fetchImpl });
      assert.equal(res.ok, false);
      assert.equal(res.missing.length, 0);
      assert.equal(res.errors.length, 2);
      assert.match(res.errors[0], /base\/server_500\.h.*500/);
      assert.match(res.errors[1], /base\/net_throw\.h.*ECONNRESET/);
    },
  );

  await withFixture(
    { withCache: true, overlay: { "chrome/browser/ui/zan/cache_test.cc": '#include "base/good.h"\n#include "ui/gfx/missing.h"\n' } },
    async ({ repoDir, cacheDir }) => {
      const r1 = await verifyUpstreamHeaders({ repoDir, cacheDir, fetchImpl: mockFetch({ "base/good.h": 200, "ui/gfx/missing.h": 404 }).fetchImpl });
      assert.equal(r1.ok, false);
      assert.equal(r1.fetchedCount, 2);
      const second = mockFetch({ "base/good.h": 500, "ui/gfx/missing.h": 404 });
      const r2 = await verifyUpstreamHeaders({ repoDir, cacheDir, fetchImpl: second.fetchImpl });
      assert.equal(r2.ok, false);
      assert.equal(r2.cachedCount, 1);
      assert.equal(r2.fetchedCount, 1);
      assert.equal(second.calls.length, 1);
      assert.match(second.calls[0].url, /ui\/gfx\/missing\.h/);
    },
  );

  await withFixture(
    { overlay: { "chrome/browser/ui/zan/local_tree.cc": '#include "base/logging.h"\n#include "third_party/skia/include/core/SkColor.h"\n#include "ui/gfx/native_widget_types.h"\n' } },
    async ({ repoDir }) => {
      const chromiumSrc = fs.mkdtempSync(path.join(os.tmpdir(), "zan-chr-src-"));
      try {
        fs.mkdirSync(path.join(chromiumSrc, "base"), { recursive: true });
        fs.writeFileSync(path.join(chromiumSrc, "base/logging.h"), "");
        fs.mkdirSync(path.join(chromiumSrc, "third_party/skia/include/core"), { recursive: true });
        fs.writeFileSync(path.join(chromiumSrc, "third_party/skia/include/core/SkColor.h"), "");
        const res = await verifyUpstreamHeaders({ repoDir, chromiumSrc, fetchImpl: () => { throw new Error("should not call fetch"); } });
        assert.equal(res.ok, false);
        assert.deepEqual(res.missing, [
          `engine/overlay/chrome/browser/ui/zan/local_tree.cc:3 -> missing upstream header ui/gfx/native_widget_types.h at ${COMMIT}`,
        ]);
      } finally {
        fs.rmSync(chromiumSrc, { recursive: true, force: true });
      }
    },
  );
});

test("HTTP response & GitHub mirror fallback matrix (429/500, lagging mirror DEPS 404, DEPS retry/fail-closed)", async () => {
  // 1) Gitiles 429 -> mirror 200, probes DEPS once across concurrent headers
  await withFixture(
    { overlay: { "chrome/browser/ui/zan/rl.cc": '#include "base/logging.h"\n#include "base/check.h"\n#include "base/strings/string_util.h"\n' } },
    async ({ repoDir }) => {
      const calls = [];
      const res = await verifyUpstreamHeaders({
        repoDir,
        useCache: false,
        concurrency: 3,
        fetchImpl: async (url) => {
          calls.push(url);
          if (url.includes("chromium.googlesource.com")) return { status: 429 };
          return { status: url.includes("raw.githubusercontent.com") ? 200 : 500 };
        },
      });
      assert.equal(res.ok, true);
      assert.equal(calls.filter((u) => u.endsWith(`/${COMMIT}/DEPS`)).length, 1);
    },
  );

  // 2) Matrix: gitiles 429/500 + mirror DEPS 200/404 + header 200/404
  const matrix = [
    ["429 + DEPS 200 + header 404 -> authoritative missing", 429, 200, 404, false, 1, 0, null],
    ["429 + DEPS 404 (lagging mirror) -> error, never missing", 429, 404, 404, false, 0, 1, new RegExp(`mirror missing commit ${COMMIT.slice(0, 12)}`)],
    ["500 + DEPS 200 + header 200 -> pass", 500, 200, 200, true, 0, 0, null],
    ["500 + DEPS 200 + header 404 -> authoritative missing", 500, 200, 404, false, 1, 0, null],
  ];
  for (const [label, gitilesStatus, depsStatus, headerStatus, expectOk, missingLen, errLen, errPat] of matrix) {
    await withFixture(
      { overlay: { "chrome/browser/ui/zan/m.cc": '#include "ui/gfx/native_widget_types.h"\n' } },
      async ({ repoDir }) => {
        const calls = [];
        const res = await verifyUpstreamHeaders({
          repoDir,
          useCache: false,
          fetchImpl: async (url) => {
            calls.push(url);
            if (url.includes("chromium.googlesource.com")) return { status: gitilesStatus };
            if (url.endsWith(`/${COMMIT}/DEPS`)) return { status: depsStatus };
            return { status: headerStatus };
          },
        });
        assert.equal(res.ok, expectOk, label);
        assert.equal(res.missing.length, missingLen, label);
        assert.equal(res.errors.length, errLen, label);
        if (errPat) assert.match(res.errors[0], errPat, label);
        if (depsStatus === 404) {
          assert.equal(calls.filter((u) => u.endsWith(`/${COMMIT}/ui/gfx/native_widget_types.h`)).length, 0, label);
        }
      },
    );
  }

  // 3) DEPS probe retries once on 502 or network error; stays fail-closed with no cache when both attempts return 503
  for (const [label, firstDeps, secondDeps, expectOk] of [
    ["DEPS 502 then 200", () => ({ status: 502 }), () => ({ status: 200 }), true],
    ["DEPS ECONNRESET then 200", () => { throw new Error("ECONNRESET"); }, () => ({ status: 200 }), true],
    ["DEPS 503 then 503 -> fail-closed, no cache", () => ({ status: 503 }), () => ({ status: 503 }), false],
  ]) {
    await withFixture(
      { withCache: true, overlay: { "chrome/browser/ui/zan/retry.cc": '#include "base/logging.h"\n' } },
      async ({ repoDir, cacheDir }) => {
        let depsAttempts = 0;
        let headerAttempts = 0;
        const res = await verifyUpstreamHeaders({
          repoDir,
          cacheDir,
          fetchImpl: async (url) => {
            if (url.includes("chromium.googlesource.com")) return { status: 429 };
            if (url.endsWith(`/${COMMIT}/DEPS`)) return ++depsAttempts === 1 ? firstDeps() : secondDeps();
            if (url.endsWith(`/${COMMIT}/base/logging.h`)) { headerAttempts++; return { status: 200 }; }
            return { status: 404 };
          },
        });
        assert.equal(res.ok, expectOk, label);
        assert.equal(depsAttempts, 2, label);
        if (!expectOk) {
          assert.equal(res.missing.length, 0, label);
          assert.match(res.errors[0], /DEPS HTTP 503/, label);
          assert.equal(headerAttempts, 0, label);
          assert.equal(fs.existsSync(path.join(cacheDir, `${COMMIT}.json`)), false, label);
        }
      },
    );
  }
});

test("aborts remaining headers on consecutive transport errors and preserves err.cause", () =>
  withFixture(
    {
      overlay: {
        "chrome/browser/ui/zan/offline.cc": `${Array.from({ length: 40 }, (_, i) => `#include "base/h_${String(i).padStart(2, "0")}.h"`).join("\n")}\n`,
      },
    },
    async ({ repoDir }) => {
      let calls = 0;
      const res = await verifyUpstreamHeaders({
        repoDir,
        useCache: false,
        concurrency: 4,
        fetchImpl: async () => {
          calls++;
          throw new TypeError("fetch failed", { cause: Object.assign(new Error("getaddrinfo ENOTFOUND"), { code: "ENOTFOUND" }) });
        },
      });
      assert.equal(res.ok, false);
      assert.equal(res.missing.length, 0);
      assert.ok(res.fetchedCount < 20, `expected early abort, fetched ${res.fetchedCount}`);
      assert.ok(calls < 30, `expected fewer fetch calls, got ${calls}`);
      assert.ok(res.errors.some((e) => e.includes("ENOTFOUND")));
      assert.ok(res.errors.some((e) => /aborted remaining \d+ headers after consecutive transport errors/.test(e)));
    },
  ));
