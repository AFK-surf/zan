import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { parseIncludes, verifyUpstreamHeaders } from "./verify-m159-headers.mjs";

const COMMIT = "d5259508ce2741a8a95a777bc5322901f84ffbf2";

function makeFixtureRepo({ overlay = {}, patches = {} } = {}) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-hdr-test-"));
  fs.writeFileSync(
    path.join(dir, "engine-manifest.json"),
    JSON.stringify({ chromiumVersion: "159.0.8154.113", chromiumCommit: COMMIT }, null, 2),
  );
  fs.mkdirSync(path.join(dir, "engine/overlay/chrome/browser/ui/zan"), { recursive: true });
  fs.mkdirSync(path.join(dir, "engine/patches"), { recursive: true });
  for (const [rel, content] of Object.entries(overlay)) {
    const full = path.join(dir, "engine/overlay", rel);
    fs.mkdirSync(path.dirname(full), { recursive: true });
    fs.writeFileSync(full, content);
  }
  for (const [name, content] of Object.entries(patches)) {
    fs.writeFileSync(path.join(dir, "engine/patches", name), content);
  }
  return dir;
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

test("passes valid upstream, local overlay, system, generated, and DEPS headers", async () => {
  const repoDir = makeFixtureRepo({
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
  });
  const cacheDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-hdr-cache-"));
  try {
    const { fetchImpl } = mockFetch({
      "base/logging.h": 200,
      "ui/gfx/native_ui_types.h": 200,
    });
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
  } finally {
    fs.rmSync(repoDir, { recursive: true, force: true });
    fs.rmSync(cacheDir, { recursive: true, force: true });
  }
});

test("replays #1142: zan_compact_topbar_controller.h including ui/gfx/native_widget_types.h fails", async () => {
  const repoDir = makeFixtureRepo({
    overlay: {
      "chrome/browser/ui/zan/zan_compact_topbar_controller.h": [
        "#pragma once",
        '#include "base/memory/raw_ptr.h"',
        '#include "ui/gfx/native_widget_types.h"',
      ].join("\n"),
    },
  });
  try {
    const { fetchImpl } = mockFetch({
      "base/memory/raw_ptr.h": 200,
      "ui/gfx/native_widget_types.h": 404,
    });
    const res = await verifyUpstreamHeaders({ repoDir, useCache: false, fetchImpl });
    assert.equal(res.ok, false);
    assert.deepEqual(res.missing, [
      `engine/overlay/chrome/browser/ui/zan/zan_compact_topbar_controller.h:3 -> missing upstream header ui/gfx/native_widget_types.h at ${COMMIT}`,
    ]);
  } finally {
    fs.rmSync(repoDir, { recursive: true, force: true });
  }
});

test("catches angle-bracket, multi-space, Tab, # include, #import, and patch + line missing headers", async () => {
  const repoDir = makeFixtureRepo({
    overlay: {
      "chrome/browser/ui/zan/variants.mm": [
        "#include <ui/gfx/native_widget_types.h>",
        '#   include\t\t"ui/gfx/deleted_a.h"',
        '#\timport   "ui/gfx/deleted_b.h"',
      ].join("\n"),
    },
    patches: {
      "0005-windows-compact-header.patch": [
        "diff --git a/chrome/browser/ui/views/frame/browser_frame_view_win.cc b/chrome/browser/ui/views/frame/browser_frame_view_win.cc",
        "+++ b/chrome/browser/ui/views/frame/browser_frame_view_win.cc",
        '+#include "ui/gfx/deleted_in_patch.h"',
      ].join("\n"),
    },
  });
  try {
    const { fetchImpl } = mockFetch({});
    const res = await verifyUpstreamHeaders({ repoDir, useCache: false, fetchImpl });
    assert.equal(res.ok, false);
    assert.deepEqual(res.missing, [
      `engine/overlay/chrome/browser/ui/zan/variants.mm:1 -> missing upstream header ui/gfx/native_widget_types.h at ${COMMIT}`,
      `engine/overlay/chrome/browser/ui/zan/variants.mm:2 -> missing upstream header ui/gfx/deleted_a.h at ${COMMIT}`,
      `engine/overlay/chrome/browser/ui/zan/variants.mm:3 -> missing upstream header ui/gfx/deleted_b.h at ${COMMIT}`,
      `engine/patches/0005-windows-compact-header.patch:3 -> missing upstream header ui/gfx/deleted_in_patch.h at ${COMMIT}`,
    ]);
  } finally {
    fs.rmSync(repoDir, { recursive: true, force: true });
  }
});

test("fails closed on HTTP 500 and network exceptions", async () => {
  const repoDir = makeFixtureRepo({
    overlay: {
      "chrome/browser/ui/zan/net_fail.cc": [
        '#include "base/server_500.h"',
        '#include "base/net_throw.h"',
      ].join("\n"),
    },
  });
  try {
    const { fetchImpl } = mockFetch({
      "base/server_500.h": 500,
      "base/net_throw.h": new Error("ECONNRESET"),
    });
    const res = await verifyUpstreamHeaders({ repoDir, useCache: false, fetchImpl });
    assert.equal(res.ok, false);
    assert.equal(res.missing.length, 0);
    assert.equal(res.errors.length, 2);
    assert.match(res.errors[0], /base\/server_500\.h.*500/);
    assert.match(res.errors[1], /base\/net_throw\.h.*ECONNRESET/);
  } finally {
    fs.rmSync(repoDir, { recursive: true, force: true });
  }
});

test("caches HTTP 200 hits only and never caches 404 results", async () => {
  const repoDir = makeFixtureRepo({
    overlay: {
      "chrome/browser/ui/zan/cache_test.cc": [
        '#include "base/good.h"',
        '#include "ui/gfx/missing.h"',
      ].join("\n"),
    },
  });
  const cacheDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-hdr-cache-"));
  try {
    const first = mockFetch({ "base/good.h": 200, "ui/gfx/missing.h": 404 });
    const res1 = await verifyUpstreamHeaders({ repoDir, cacheDir, fetchImpl: first.fetchImpl });
    assert.equal(res1.ok, false);
    assert.equal(res1.fetchedCount, 2);

    const second = mockFetch({ "base/good.h": 500, "ui/gfx/missing.h": 404 });
    const res2 = await verifyUpstreamHeaders({ repoDir, cacheDir, fetchImpl: second.fetchImpl });
    assert.equal(res2.ok, false);
    assert.equal(res2.cachedCount, 1);
    assert.equal(res2.fetchedCount, 1);
    assert.equal(second.calls.length, 1);
    assert.match(second.calls[0].url, /ui\/gfx\/missing\.h/);
  } finally {
    fs.rmSync(repoDir, { recursive: true, force: true });
    fs.rmSync(cacheDir, { recursive: true, force: true });
  }
});

test("supports --chromium-src local tree verification with zero network calls", async () => {
  const repoDir = makeFixtureRepo({
    overlay: {
      "chrome/browser/ui/zan/local_tree.cc": [
        '#include "base/logging.h"',
        '#include "third_party/skia/include/core/SkColor.h"',
        '#include "ui/gfx/native_widget_types.h"',
      ].join("\n"),
    },
  });
  const chromiumSrc = fs.mkdtempSync(path.join(os.tmpdir(), "zan-chr-src-"));
  try {
    fs.mkdirSync(path.join(chromiumSrc, "base"), { recursive: true });
    fs.writeFileSync(path.join(chromiumSrc, "base/logging.h"), "");
    fs.mkdirSync(path.join(chromiumSrc, "third_party/skia/include/core"), { recursive: true });
    fs.writeFileSync(path.join(chromiumSrc, "third_party/skia/include/core/SkColor.h"), "");
    const res = await verifyUpstreamHeaders({
      repoDir,
      chromiumSrc,
      fetchImpl: () => {
        throw new Error("should not call fetch");
      },
    });
    assert.equal(res.ok, false);
    assert.deepEqual(res.missing, [
      `engine/overlay/chrome/browser/ui/zan/local_tree.cc:3 -> missing upstream header ui/gfx/native_widget_types.h at ${COMMIT}`,
    ]);
  } finally {
    fs.rmSync(repoDir, { recursive: true, force: true });
    fs.rmSync(chromiumSrc, { recursive: true, force: true });
  }
});

test("falls back to GitHub mirror on gitiles 429 rate limit and probes DEPS once", async () => {
  const repoDir = makeFixtureRepo({
    overlay: {
      "chrome/browser/ui/zan/rate_limit.cc": [
        '#include "base/logging.h"',
        '#include "base/check.h"',
        '#include "base/strings/string_util.h"',
      ].join("\n"),
    },
  });
  try {
    const calls = [];
    const fetchImpl = async (url) => {
      calls.push(url);
      if (url.includes("chromium.googlesource.com")) return { status: 429 };
      if (url.includes("raw.githubusercontent.com")) return { status: 200 };
      return { status: 500 };
    };
    const res = await verifyUpstreamHeaders({ repoDir, useCache: false, concurrency: 3, fetchImpl });
    assert.equal(res.ok, true);
    const depsCalls = calls.filter((u) => u.endsWith(`/${COMMIT}/DEPS`));
    assert.equal(depsCalls.length, 1);
  } finally {
    fs.rmSync(repoDir, { recursive: true, force: true });
  }
});

test("mirror DEPS 200 + header 404 reports authoritative missing", async () => {
  const repoDir = makeFixtureRepo({
    overlay: {
      "chrome/browser/ui/zan/mirror_missing.cc": '#include "ui/gfx/native_widget_types.h"\n',
    },
  });
  try {
    const fetchImpl = async (url) => {
      if (url.includes("chromium.googlesource.com")) return { status: 429 };
      if (url.endsWith(`/${COMMIT}/DEPS`)) return { status: 200 };
      return { status: 404 };
    };
    const res = await verifyUpstreamHeaders({ repoDir, useCache: false, fetchImpl });
    assert.equal(res.ok, false);
    assert.equal(res.errors.length, 0);
    assert.deepEqual(res.missing, [
      `engine/overlay/chrome/browser/ui/zan/mirror_missing.cc:1 -> missing upstream header ui/gfx/native_widget_types.h at ${COMMIT}`,
    ]);
  } finally {
    fs.rmSync(repoDir, { recursive: true, force: true });
  }
});

test("mirror DEPS 404 (lagging mirror) + header 404 reports error, never missing", async () => {
  const repoDir = makeFixtureRepo({
    overlay: {
      "chrome/browser/ui/zan/mirror_lag.cc": '#include "ui/gfx/native_widget_types.h"\n',
    },
  });
  try {
    const calls = [];
    const fetchImpl = async (url) => {
      calls.push(url);
      if (url.includes("chromium.googlesource.com")) return { status: 429 };
      return { status: 404 };
    };
    const res = await verifyUpstreamHeaders({ repoDir, useCache: false, fetchImpl });
    assert.equal(res.ok, false);
    assert.equal(res.missing.length, 0);
    assert.equal(res.errors.length, 1);
    assert.match(res.errors[0], new RegExp(`mirror missing commit ${COMMIT.slice(0, 12)}`));
    assert.equal(calls.filter((u) => u.endsWith(`/${COMMIT}/DEPS`)).length, 1);
    assert.equal(calls.filter((u) => u.endsWith(`/${COMMIT}/ui/gfx/native_widget_types.h`)).length, 0);
  } finally {
    fs.rmSync(repoDir, { recursive: true, force: true });
  }
});

test("gitiles 500 falls back to mirror: 200 passes and DEPS 200 + 404 reports missing", async () => {
  const repoDir = makeFixtureRepo({
    overlay: {
      "chrome/browser/ui/zan/gitiles_500.cc": [
        '#include "base/logging.h"',
        '#include "ui/gfx/deleted_header.h"',
      ].join("\n"),
    },
  });
  try {
    const fetchImpl = async (url) => {
      if (url.includes("chromium.googlesource.com")) return { status: 500 };
      if (url.endsWith(`/${COMMIT}/DEPS`)) return { status: 200 };
      if (url.endsWith(`/${COMMIT}/base/logging.h`)) return { status: 200 };
      if (url.endsWith(`/${COMMIT}/ui/gfx/deleted_header.h`)) return { status: 404 };
      return { status: 500 };
    };
    const res = await verifyUpstreamHeaders({ repoDir, useCache: false, fetchImpl });
    assert.equal(res.ok, false);
    assert.equal(res.errors.length, 0);
    assert.deepEqual(res.missing, [
      `engine/overlay/chrome/browser/ui/zan/gitiles_500.cc:2 -> missing upstream header ui/gfx/deleted_header.h at ${COMMIT}`,
    ]);

    const okRepo = makeFixtureRepo({
      overlay: { "chrome/browser/ui/zan/gitiles_500_ok.cc": '#include "base/logging.h"\n' },
    });
    try {
      const okRes = await verifyUpstreamHeaders({ repoDir: okRepo, useCache: false, fetchImpl });
      assert.equal(okRes.ok, true);
      assert.equal(okRes.missing.length, 0);
      assert.equal(okRes.errors.length, 0);
    } finally {
      fs.rmSync(okRepo, { recursive: true, force: true });
    }
  } finally {
    fs.rmSync(repoDir, { recursive: true, force: true });
  }
});

test("aborts remaining headers on consecutive transport errors and preserves err.cause", async () => {
  const includes = Array.from({ length: 40 }, (_, i) => `#include "base/h_${String(i).padStart(2, "0")}.h"`).join("\n");
  const repoDir = makeFixtureRepo({
    overlay: { "chrome/browser/ui/zan/offline.cc": `${includes}\n` },
  });
  try {
    let calls = 0;
    const fetchImpl = async () => {
      calls++;
      const err = new TypeError("fetch failed", {
        cause: Object.assign(new Error("getaddrinfo ENOTFOUND"), { code: "ENOTFOUND" }),
      });
      throw err;
    };
    const res = await verifyUpstreamHeaders({ repoDir, useCache: false, concurrency: 4, fetchImpl });
    assert.equal(res.ok, false);
    assert.equal(res.missing.length, 0);
    assert.ok(res.fetchedCount < 20, `expected early abort, fetched ${res.fetchedCount} of 40`);
    assert.ok(calls < 30, `expected far fewer fetch calls, got ${calls}`);
    assert.ok(res.errors.some((e) => e.includes("ENOTFOUND")), `expected err.cause in errors: ${res.errors[0]}`);
    assert.ok(
      res.errors.some((e) => /aborted remaining \d+ headers after consecutive transport errors/.test(e)),
      `expected abort summary in errors: ${res.errors.join("\n")}`,
    );
  } finally {
    fs.rmSync(repoDir, { recursive: true, force: true });
  }
});

test("mirror DEPS probe retries once on transient failure and passes when second attempt returns 200", async () => {
  const repoDir = makeFixtureRepo({
    overlay: {
      "chrome/browser/ui/zan/mirror_deps_retry_ok.cc": '#include "base/logging.h"\n',
    },
  });
  const cacheDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-hdr-cache-"));
  try {
    let depsAttempts = 0;
    const fetchImpl = async (url) => {
      if (url.includes("chromium.googlesource.com")) return { status: 429 };
      if (url.endsWith(`/${COMMIT}/DEPS`)) {
        depsAttempts++;
        if (depsAttempts === 1) return { status: 502 };
        return { status: 200 };
      }
      if (url.endsWith(`/${COMMIT}/base/logging.h`)) return { status: 200 };
      return { status: 404 };
    };
    const res = await verifyUpstreamHeaders({ repoDir, cacheDir, fetchImpl });
    assert.equal(res.ok, true);
    assert.equal(res.missing.length, 0);
    assert.equal(res.errors.length, 0);
    assert.equal(depsAttempts, 2);

    // Network exception on first DEPS attempt, 200 on second attempt
    let netDepsAttempts = 0;
    const netFetchImpl = async (url) => {
      if (url.includes("chromium.googlesource.com")) return { status: 429 };
      if (url.endsWith(`/${COMMIT}/DEPS`)) {
        netDepsAttempts++;
        if (netDepsAttempts === 1) throw new Error("ECONNRESET");
        return { status: 200 };
      }
      if (url.endsWith(`/${COMMIT}/base/logging.h`)) return { status: 200 };
      return { status: 404 };
    };
    const netRes = await verifyUpstreamHeaders({ repoDir, useCache: false, fetchImpl: netFetchImpl });
    assert.equal(netRes.ok, true);
    assert.equal(netDepsAttempts, 2);
  } finally {
    fs.rmSync(repoDir, { recursive: true, force: true });
    fs.rmSync(cacheDir, { recursive: true, force: true });
  }
});

test("mirror DEPS probe stays fail-closed when both attempts fail transiently and writes no cache", async () => {
  const repoDir = makeFixtureRepo({
    overlay: {
      "chrome/browser/ui/zan/mirror_deps_retry_fail.cc": '#include "base/logging.h"\n',
    },
  });
  const cacheDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-hdr-cache-"));
  try {
    let depsAttempts = 0;
    let headerMirrorAttempts = 0;
    const fetchImpl = async (url) => {
      if (url.includes("chromium.googlesource.com")) return { status: 429 };
      if (url.endsWith(`/${COMMIT}/DEPS`)) {
        depsAttempts++;
        return { status: 503 };
      }
      if (url.endsWith(`/${COMMIT}/base/logging.h`)) {
        headerMirrorAttempts++;
        return { status: 200 };
      }
      return { status: 404 };
    };
    const res = await verifyUpstreamHeaders({ repoDir, cacheDir, fetchImpl });
    assert.equal(res.ok, false);
    assert.equal(res.missing.length, 0);
    assert.equal(res.errors.length, 1);
    assert.match(res.errors[0], /DEPS HTTP 503/);
    assert.equal(depsAttempts, 2);
    assert.equal(headerMirrorAttempts, 0);
    assert.equal(fs.existsSync(path.join(cacheDir, `${COMMIT}.json`)), false);
  } finally {
    fs.rmSync(repoDir, { recursive: true, force: true });
    fs.rmSync(cacheDir, { recursive: true, force: true });
  }
});
