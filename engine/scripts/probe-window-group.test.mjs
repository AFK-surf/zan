import assert from "node:assert/strict";
import { execFileSync, spawn } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import test from "node:test";
import { fileURLToPath } from "node:url";
import {
  MAC_PROBE_HELPER_SRC,
  assertCollapsedSidebarViewportChange,
  assertDragSamplesAligned,
  assertExpectedVisibleWindowIds,
  assertHotSwitchLatencyBudget,
  assertMemberPersistenceRoundtrip,
  assertMemberProfilePathMatches,
  assertMemberProfilePreferencesIntact,
  assertOsMemberWindowDestroyed,
  assertOsParentingResult,
  computeBaselineRightWebInsetDip,
  computeIndependentHostContentOffset,
  createSwitchDriverClient,
  ensureMacProbeHelper,
  observeLazyMemberCreation,
  readProfileNamesFromLocalState,
} from "./probe-window-group.mjs";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));

test("P1-1 / P2-2 / P3-1 real production createSwitchDriverClient handles dynamic A->B->A mount/unmount lifecycle via PREP -> FIRE", async () => {
  // Spawn a real child process simulating shell_frame.pion: only the INACTIVE Space button is mounted at any instant.
  const simScript = `
    const readline = require("node:readline");
    let active = "A";
    let prepared = null;
    process.stdout.write("READY\\n");
    const rl = readline.createInterface({ input: process.stdin });
    rl.on("line", (line) => {
      if (line === "Q") { rl.close(); process.exit(0); }
      if (line.startsWith("PREP ")) {
        const slot = line.slice(5);
        // Active Space button is unmounted (shell_frame.pion:2331,2419)
        if (slot === active) { prepared = null; process.stdout.write("ERR:missing_button\\n"); return; }
        if (slot !== "A" && slot !== "B") { process.stdout.write("ERR:bad_cmd\\n"); return; }
        prepared = slot;
        process.stdout.write("PREPARED\\n");
        return;
      }
      if (line === "FIRE") {
        if (!prepared) { process.stdout.write("ERR:not_prepared\\n"); return; }
        active = prepared;
        prepared = null;
        process.stdout.write("OK\\n");
        return;
      }
      process.stdout.write("ERR:bad_cmd\\n");
    });
  `;
  const child = spawn(process.execPath, ["-e", simScript], { stdio: ["pipe", "pipe", "pipe"] });
  const driver = await createSwitchDriverClient(child);
  try {
    // When A is active, PREP A must fail (button unmounted), FIRE without PREP must fail, PREP B -> FIRE succeeds
    await assert.rejects(() => driver.prepare("A"), /missing_button/);
    await assert.rejects(() => driver.fire(), /not_prepared/);
    await driver.prepare("B");
    await driver.fire();
    // Now B is active: PREP B must fail, PREP A -> FIRE switches back to A
    await assert.rejects(() => driver.prepare("B"), /missing_button/);
    await driver.prepare("A");
    await driver.fire();
    // Back on A: PREP B works again
    await driver.prepare("B");
    await driver.fire();
  } finally {
    driver.close();
  }
});

test("P3-1 createSwitchDriverClient kills hung child on READY timeout and wakes immediately on early exit", async () => {
  // 1. Hung child that never prints READY -> times out and MUST be terminated (not leaked)
  const hungChild = spawn(process.execPath, ["-e", "setInterval(() => {}, 1000)"], { stdio: ["pipe", "pipe", "pipe"] });
  const hungExit = new Promise((resolve) => hungChild.once("exit", (code, signal) => resolve({ code, signal })));
  await assert.rejects(() => createSwitchDriverClient(hungChild, { readyTimeoutMs: 120 }), /timed out/);
  const exited = await Promise.race([
    hungExit,
    new Promise((_, rej) => setTimeout(() => rej(new Error("Hung switch driver child leaked alive!")), 2000)),
  ]);
  assert.ok(exited.signal === "SIGKILL" || exited.code !== null, `Expected hung child terminated, got ${JSON.stringify(exited)}`);

  // 2. Early-exiting child -> rejects immediately without waiting for readyTimeoutMs=15000
  const crashChild = spawn(process.execPath, ["-e", "process.stderr.write('BOOM\\n'); process.exit(5);"], {
    stdio: ["pipe", "pipe", "pipe"],
  });
  const t0 = Date.now();
  await assert.rejects(() => createSwitchDriverClient(crashChild, { readyTimeoutMs: 15000 }), /exited unexpectedly/);
  assert.ok(Date.now() - t0 < 2000, "Early-exiting child should fail immediately instead of waiting for timeout");

  // 3. P2-2 post-READY closed stdin fd 0 (EPIPE) -> rejects cleanly, outer finally runs, child terminated (no uncaught exception)
  const epipeChild = spawn(
    process.execPath,
    ["-e", "const fs=require('node:fs'); fs.closeSync(0); process.stdout.write('READY\\n'); setTimeout(()=>{}, 3000);"],
    { stdio: ["pipe", "pipe", "pipe"] },
  );
  const epipeExit = new Promise((resolve) => epipeChild.once("exit", (code, signal) => resolve({ code, signal })));
  const epipeDriver = await createSwitchDriverClient(epipeChild);
  let finallyRan = false;
  try {
    await assert.rejects(() => epipeDriver.prepare("A"), /stdin|EPIPE|exited/);
  } finally {
    finallyRan = true;
    epipeDriver.close();
  }
  assert.equal(finallyRan, true, "Outer finally cleanup must execute after post-READY EPIPE");
  await Promise.race([
    epipeExit,
    new Promise((_, rej) => setTimeout(() => rej(new Error("EPIPE driver child leaked alive!")), 2000)),
  ]);
});

test("P1-1 same-layer drag alignment accepts real M159 6 DIP Arc inset layout and catches constant +27px member misalignment", () => {
  // Real M159 Zan normal non-fullscreen layout (zan_window_group.cc:264 + engine/patches/0004-sidebar-and-frame.patch):
  // Host outer: (80, 80, 1280, 820), MultiContentsView (= Member outer): (320, 80, 1040, 820),
  // BOTH Host web area & Member web area inset TLBR(6, 6, 6, 6): (326, 86, 1028, 808).
  const hostWin = { x: 80, y: 80, width: 1280, height: 820 };
  const hostWebArea = { x: 326, y: 86, width: 1028, height: 808 };
  const rel = computeIndependentHostContentOffset(hostWin, hostWebArea);
  assert.deepEqual(rel, { dx: 246, dy: 6, width: 1028, height: 808 });

  const initialExpectedWeb = { x: 326, y: 86, width: 1028, height: 808 };
  // Real M159 Zan layout across 4 drag steps: Member outer is 6 DIP wider than web area, web areas match 0px -> PASSES
  const alignedM159 = [1, 2, 3, 4].map((step) => ({
    step,
    hostWebAreaBounds: { x: 326 + step * 10, y: 86 + step * 8, width: 1028, height: 808 },
    memberWebAreaBounds: { x: 326 + step * 10, y: 86 + step * 8, width: 1028, height: 808 },
    memberOuterBounds: { x: 320 + step * 10, y: 80 + step * 8, width: 1040, height: 820 },
  }));
  assert.doesNotThrow(() => assertDragSamplesAligned(alignedM159, initialExpectedWeb, 2));

  // Astra negative control: member constantly shifted +27px right MUST fail at Step 1
  const shifted27 = [1, 2, 3, 4].map((step) => ({
    step,
    hostWebAreaBounds: { x: 326 + step * 10, y: 86 + step * 8, width: 1028, height: 808 },
    memberWebAreaBounds: { x: 326 + step * 10 + 27, y: 86 + step * 8, width: 1028, height: 808 },
    memberOuterBounds: { x: 320 + step * 10 + 27, y: 80 + step * 8, width: 1040, height: 820 },
  }));
  assert.throws(() => assertDragSamplesAligned(shifted27, initialExpectedWeb, 2), /Step 1: member web area drifted.*dLeft=27/);

  // Broken outer framing (outer window 40px wider than web area) MUST fail envelope check
  assert.throws(
    () =>
      assertDragSamplesAligned(
        [
          {
            step: 1,
            hostWebAreaBounds: { x: 336, y: 94, width: 1028, height: 808 },
            memberWebAreaBounds: { x: 336, y: 94, width: 1028, height: 808 },
            memberOuterBounds: { x: 296, y: 88, width: 1080, height: 820 },
          },
        ],
        initialExpectedWeb,
        2,
      ),
    /does not cleanly enclose member web area/,
  );

  // P2-1 single-DPI drag precondition: mid-drag DPI switch (96 -> 144) fails explicitly instead of silent drift
  assert.throws(
    () =>
      assertDragSamplesAligned(
        [
          {
            step: 1,
            hostDpi: 144,
            memberDpi: 144,
            hostWebAreaBounds: { x: 336, y: 94, width: 1028, height: 808 },
            memberWebAreaBounds: { x: 336, y: 94, width: 1028, height: 808 },
          },
        ],
        initialExpectedWeb,
        2,
        { expectedDpi: 96 },
      ),
    /DRAG_DPI_CHANGED/,
  );

  // P2-1 measured host client size stability: host widths [1280, 1400, 1280, 1280] while member stays old width MUST fail at Step 2
  const hostWidthSpike = [1280, 1400, 1280, 1280].map((w, idx) => {
    const step = idx + 1;
    return {
      step,
      hostDpi: 96,
      memberDpi: 96,
      hostClientBounds: { x: 80 + step * 10, y: 80 + step * 8, width: w, height: 820 },
      hostWebAreaBounds: { x: 326 + step * 10, y: 86 + step * 8, width: 1028 + (w - 1280), height: 808 },
      memberWebAreaBounds: { x: 326 + step * 10, y: 86 + step * 8, width: 1028, height: 808 },
    };
  });
  assert.throws(
    () =>
      assertDragSamplesAligned(hostWidthSpike, initialExpectedWeb, 2, {
        expectedDpi: 96,
        initialHostClientBounds: { x: 80, y: 80, width: 1280, height: 820 },
      }),
    /Step 2: host client width changed during drag \(1280 -> 1400\)/,
  );

  // Zero host movement fails
  assert.throws(
    () =>
      assertDragSamplesAligned(
        [
          {
            step: 1,
            hostWebAreaBounds: { x: 326, y: 86, width: 1028, height: 808 },
            memberWebAreaBounds: { x: 326, y: 86, width: 1028, height: 808 },
            memberOuterBounds: { x: 320, y: 80, width: 1040, height: 820 },
          },
        ],
        initialExpectedWeb,
        2,
      ),
    /host did not move/,
  );
});

test("P1-2 observeLazyMemberCreation enforces exact +1 page in distinct Member window and rejects transient extras", async () => {
  const hostTarget = { id: "host-1", type: "page", url: "http://127.0.0.1/probe?tag=HOST_A", webSocketDebuggerUrl: "ws://host" };
  const memberTarget = { id: "mem-1", type: "page", url: "about:blank", webSocketDebuggerUrl: "ws://mem" };

  {
    let list = [hostTarget];
    let emitCreated = null;
    const res = await observeLazyMemberCreation({
      hostWindowId: 101,
      settleMs: 30,
      pollIntervalMs: 10,
      pollTargets: async () => [...list],
      resolveTargetWindowId: async (id) => (id === "host-1" ? 101 : 202),
      subscribeTargetEvents: async ({ onCreated }) => {
        emitCreated = onCreated;
        onCreated({ targetId: "host-1", type: "page", url: hostTarget.url });
        return async () => {};
      },
      triggerAction: () => {
        list = [hostTarget, memberTarget];
        emitCreated({ targetId: "mem-1", type: "page", url: "about:blank" });
      },
    });
    assert.equal(res.target.id, "mem-1");
    assert.equal(res.memberWindowId, 202);
  }

  await assert.rejects(
    async () => {
      let list = [hostTarget];
      let emitCreated = null;
      await observeLazyMemberCreation({
        hostWindowId: 101,
        settleMs: 30,
        pollIntervalMs: 10,
        pollTargets: async () => [...list],
        resolveTargetWindowId: async () => 101,
        subscribeTargetEvents: async ({ onCreated }) => {
          emitCreated = onCreated;
          onCreated({ targetId: "host-1", type: "page", url: hostTarget.url });
          return async () => {};
        },
        triggerAction: () => {
          list = [hostTarget, memberTarget];
          emitCreated({ targetId: "mem-1", type: "page", url: "about:blank" });
        },
      });
    },
    /opened inside Host window 101/,
  );

  await assert.rejects(
    async () => {
      let list = [hostTarget];
      let emitCreated = null;
      let emitDestroyed = null;
      await observeLazyMemberCreation({
        hostWindowId: 101,
        settleMs: 30,
        pollIntervalMs: 10,
        pollTargets: async () => [...list],
        resolveTargetWindowId: async (id) => (id === "host-1" ? 101 : 202),
        subscribeTargetEvents: async ({ onCreated, onDestroyed }) => {
          emitCreated = onCreated;
          emitDestroyed = onDestroyed;
          onCreated({ targetId: "host-1", type: "page", url: hostTarget.url });
          return async () => {};
        },
        triggerAction: () => {
          list = [hostTarget, memberTarget];
          emitCreated({ targetId: "mem-1", type: "page", url: "about:blank" });
          emitCreated({ targetId: "stray-2", type: "page", url: "about:blank" });
          emitDestroyed("stray-2");
        },
      });
    },
    /DUPLICATE_NEW_TAB/,
  );
});

test("P1-3 direct Profile 1 target binding rejects misrouted Profile 2 even if Profile 1 has files, and Preferences check catches deletion/pollution", () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-profile-bind-test-"));
  try {
    const p1 = path.join(dir, "Profile 1");
    const p2 = path.join(dir, "Profile 2");
    fs.mkdirSync(p1, { recursive: true });
    fs.mkdirSync(p2, { recursive: true });
    // Even if Profile 1 has a 0-byte History file, a target reporting Profile 2 MUST fail!
    fs.writeFileSync(path.join(p1, "History"), "");
    assert.throws(() => assertMemberProfilePathMatches(p2, dir, "Profile 1"), /PROFILE_PATH_MISMATCH/);
    assert.throws(() => assertMemberProfilePathMatches(path.join(dir, "Default"), dir, "Profile 1"), /PROFILE_PATH_MISMATCH/);
    assert.throws(() => assertMemberProfilePathMatches("", dir, "Profile 1"), /PROFILE_PATH_MISSING/);
    // Exact Profile 1 path passes (including canonical realpath equivalence)
    assert.doesNotThrow(() => assertMemberProfilePathMatches(p1, dir, "Profile 1"));

    // P1-3 cold-restart persistence roundtrip rejects Off-The-Record / Incognito lost writes
    assert.doesNotThrow(() =>
      assertMemberPersistenceRoundtrip(
        { nonceLs: "nonce-12345678", cookie: "zan_run_nonce=nonce-12345678; zan_profile_probe=MEMBER_B" },
        "nonce-12345678",
      ),
    );
    assert.throws(
      () => assertMemberPersistenceRoundtrip({ nonceLs: null, cookie: "" }, "nonce-12345678"),
      /PERSISTENCE_MISMATCH.*Incognito/,
    );
    assert.throws(
      () => assertMemberPersistenceRoundtrip({ nonceLs: "nonce-12345678", cookie: "" }, "nonce-12345678"),
      /exact persistent cookie/,
    );
    // P2-3 exact key=value cookie matching rejects prefixed cookie names and suffixed nonce values
    assert.throws(
      () =>
        assertMemberPersistenceRoundtrip(
          { nonceLs: "nonce-12345678", cookie: "other_zan_run_nonce=nonce-12345678" },
          "nonce-12345678",
        ),
      /PERSISTENCE_MISMATCH.*exact persistent cookie/,
    );
    assert.throws(
      () =>
        assertMemberPersistenceRoundtrip(
          { nonceLs: "nonce-12345678", cookie: "zan_run_nonce=nonce-12345678-bad" },
          "nonce-12345678",
        ),
      /PERSISTENCE_MISMATCH.*exact persistent cookie/,
    );

    // Preferences check
    assert.throws(() => assertMemberProfilePreferencesIntact(dir), /Preferences file was deleted/);
    fs.writeFileSync(path.join(p1, "Preferences"), JSON.stringify({ zan_probe_sentinel: "zan-wave9-keep-profile-1" }));
    assert.equal(assertMemberProfilePreferencesIntact(dir).sentinelPreserved, true);
    fs.writeFileSync(
      path.join(p1, "Preferences"),
      JSON.stringify({ zan_probe_sentinel: "zan-wave9-keep-profile-1", vertical_tabs: { collapsed_state: true } }),
    );
    assert.throws(() => assertMemberProfilePreferencesIntact(dir), /vertical_tabs\.collapsed_state=true/);
    fs.writeFileSync(path.join(p1, "Preferences"), JSON.stringify({ zan_probe_sentinel: "wrong" }));
    assert.throws(() => assertMemberProfilePreferencesIntact(dir), /sentinel lost\/corrupted/);
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("P1-4 / P1-2 assertOsParentingResult enforces Win32 DPI awareness & bound IDs and assertOsMemberWindowDestroyed rejects leaks/enum failures", () => {
  const validWin = {
    found: true,
    dpiAwarenessVerified: true,
    hostDpi: 144,
    memberDpi: 144,
    hostHwnd: "0x1001",
    memberHwnd: "0x2002",
    gaParentHwnd: "0x1001",
    hasWsChild: true,
    visibleWindowIds: ["0x1001", "0x2002"],
    hostBounds: { x: 120, y: 120, width: 1920, height: 1230 },
    hostClientBounds: { x: 132, y: 120, width: 1896, height: 1218 },
    memberBounds: { x: 480, y: 120, width: 1548, height: 1218 },
    memberWebAreaBounds: { x: 489, y: 129, width: 1530, height: 1200 },
  };
  assert.doesNotThrow(() =>
    assertOsParentingResult(validWin, "win32", { expectedHostId: "0x1001", expectedMemberId: "0x2002" }),
  );
  // Unverified Win32 DPI awareness MUST fail (prevents virtualized GetWindowRect vs physical UIA mismatch)
  assert.throws(
    () => assertOsParentingResult({ ...validWin, dpiAwarenessVerified: false }, "win32"),
    /not Per-Monitor DPI aware/,
  );
  assert.throws(
    () => assertOsParentingResult(validWin, "win32", { expectedHostId: "0x1001", expectedMemberId: "0x3003" }),
    /memberHwnd changed/,
  );
  assert.throws(() => assertOsParentingResult({ ...validWin, hasWsChild: false }, "win32"), /WS_CHILD/);
  assert.throws(() => assertOsParentingResult({ ...validWin, gaParentHwnd: "0x9999" }, "win32"), /GA_PARENT/);
  assert.throws(
    () => assertOsParentingResult({ ...validWin, visibleWindowIds: ["0x1001", "0x2002", "0x3003"] }, "win32"),
    /UNEXPECTED_VISIBLE_WINDOWS/,
  );

  // Shared 3-phase visible-window identity invariant: baseline {A}, active {A,B}, teardown {A}
  assert.doesNotThrow(() => assertExpectedVisibleWindowIds([101], [101], "baseline"));
  assert.doesNotThrow(() => assertExpectedVisibleWindowIds([202, 101], [101, 202], "active"));
  assert.throws(() => assertExpectedVisibleWindowIds([101, 303], [101], "after-teardown"), /UNEXPECTED_VISIBLE_WINDOWS/);
  assert.throws(() => assertExpectedVisibleWindowIds(undefined, [101], "after-teardown"), /MISSING_VISIBLE_WINDOW_IDS/);

  // Enumeration failure fails loud
  assert.throws(
    () =>
      assertOsMemberWindowDestroyed(
        { enumFailed: true, reason: "cgwindow_list_null" },
        { expectedHostId: 101, expectedMemberId: 202 },
      ),
    /enumeration failed/,
  );
  assert.throws(
    () =>
      assertOsMemberWindowDestroyed(
        { enumFailed: false, hostExists: true, memberStillExists: true, visibleWindowIds: [101] },
        { expectedHostId: 101, expectedMemberId: 202 },
      ),
    /still exists/,
  );
  assert.throws(
    () =>
      assertOsMemberWindowDestroyed(
        { enumFailed: false, hostExists: true, memberStillExists: false, visibleWindowIds: [101, 303] },
        { expectedHostId: 101, expectedMemberId: 202 },
      ),
    /UNEXPECTED_VISIBLE_WINDOWS/,
  );
});

test("P2-3 assertHotSwitchLatencyBudget enforces nearest-rank p95 (rejecting 2/22=9.1% slow) and unrounded 16.0004ms median", () => {
  const good20 = Array.from({ length: 20 }, (_, i) => ({
    step: i,
    confirmedVisible: true,
    confirmedPreviousHidden: true,
    ms: i === 19 ? 80 : 10, // exact 1/20 = 5.0% slow -> p95 is index 18 (10ms) -> passes
  }));
  assert.equal(assertHotSwitchLatencyBudget(good20).n, 20);

  // Astra negative control 1: 20x 10ms + 2x 80ms (n=22, 9.1% > 33ms) MUST fail nearest-rank p95!
  const slow2of22 = [
    ...Array.from({ length: 20 }, (_, i) => ({ step: i, confirmedVisible: true, confirmedPreviousHidden: true, ms: 10 })),
    { step: 20, confirmedVisible: true, confirmedPreviousHidden: true, ms: 80 },
    { step: 21, confirmedVisible: true, confirmedPreviousHidden: true, ms: 80 },
  ];
  assert.throws(() => assertHotSwitchLatencyBudget(slow2of22), /raw p95 80\.0000ms > 33ms/);

  // Astra negative control 2: 20x 16.0004ms (raw unrounded) MUST fail <= 16ms!
  const borderline = Array.from({ length: 20 }, (_, i) => ({
    step: i,
    confirmedVisible: true,
    confirmedPreviousHidden: true,
    ms: 16.0004,
  }));
  assert.throws(() => assertHotSwitchLatencyBudget(borderline), /raw median 16\.0004ms > 16ms/);

  // Single sample rejected
  assert.throws(
    () => assertHotSwitchLatencyBudget([{ step: 0, confirmedVisible: true, confirmedPreviousHidden: true, ms: 2 }]),
    /at least 20/,
  );
});

test("P1-5 tight 0-DIP collapse gate validates exact 6 DIP Arc inset at 1x & 1.5x DPI and rejects 14 DIP residual rail", () => {
  // Derive baselineRightWebInsetDip independently from Host's docked baseline right edge (6 DIP)
  const baselineInset = computeBaselineRightWebInsetDip(
    { x: 80, y: 80, width: 1280, height: 820 },
    { x: 326, y: 86, width: 1028, height: 808 },
    1,
  );
  assert.equal(baselineInset, 6);

  // True 0-DIP collapse on macOS (1x): client 1240, outer 1240 (0 DIP gap), web area 1228 (6 DIP L & 6 DIP R)
  const ok = assertCollapsedSidebarViewportChange({
    hostDocked: { innerWidth: 1000, innerHeight: 760 },
    memberDocked: { innerWidth: 1000, innerHeight: 760 },
    memberCollapsed: { innerWidth: 1228, innerHeight: 760 },
    hostCollapsed: { innerWidth: 1228, innerHeight: 760 },
    osHostClientBoundsCollapsed: { x: 80, y: 80, width: 1240, height: 820 },
    osMemberOuterBoundsDocked: { x: 320, y: 80, width: 1000, height: 820 },
    osMemberOuterBoundsCollapsed: { x: 80, y: 80, width: 1240, height: 820 },
    osMemberWebAreaBoundsCollapsed: { x: 86, y: 86, width: 1228, height: 808 },
    baselineRightWebInsetDip: baselineInset,
    osCoordScale: 1,
  });
  assert.equal(ok.osOuterLeftInsetDip, 0);
  assert.equal(ok.osWebLeftInsetDip, 6);
  assert.equal(ok.osWebRightInsetDip, 6);

  // Windows 150% DPI (144 DPI -> osCoordScale = 1.5) true 0-DIP collapse passes
  const okWin150 = assertCollapsedSidebarViewportChange({
    hostDocked: { innerWidth: 1000, innerHeight: 760 },
    memberDocked: { innerWidth: 1000, innerHeight: 760 },
    memberCollapsed: { innerWidth: 1228, innerHeight: 760 },
    hostCollapsed: { innerWidth: 1228, innerHeight: 760 },
    osHostClientBoundsCollapsed: { x: 120, y: 120, width: 1860, height: 1230 },
    osMemberOuterBoundsDocked: { x: 480, y: 120, width: 1500, height: 1230 },
    osMemberOuterBoundsCollapsed: { x: 120, y: 120, width: 1860, height: 1230 },
    osMemberWebAreaBoundsCollapsed: { x: 129, y: 129, width: 1842, height: 1212 },
    baselineRightWebInsetDip: 6,
    osCoordScale: 1.5,
  });
  assert.equal(okWin150.osOuterLeftInsetDip, 0);
  assert.equal(okWin150.osWebLeftInsetDip, 6);

  // Astra negative control: legitimate 6 DIP margin + 14 DIP residual sidebar rail (total left 20 DIP) MUST FAIL!
  assert.throws(
    () =>
      assertCollapsedSidebarViewportChange({
        hostDocked: { innerWidth: 1000, innerHeight: 760 },
        memberDocked: { innerWidth: 1000, innerHeight: 760 },
        memberCollapsed: { innerWidth: 1214, innerHeight: 760 },
        hostCollapsed: { innerWidth: 1214, innerHeight: 760 },
        osHostClientBoundsCollapsed: { x: 80, y: 80, width: 1240, height: 820 },
        osMemberOuterBoundsDocked: { x: 320, y: 80, width: 1000, height: 820 },
        osMemberOuterBoundsCollapsed: { x: 94, y: 80, width: 1226, height: 820 },
        osMemberWebAreaBoundsCollapsed: { x: 100, y: 86, width: 1214, height: 808 },
        baselineRightWebInsetDip: 6,
        osCoordScale: 1,
      }),
    /residual sidebar rail on member outer left edge \(14\.0 DIP/,
  );

  // Even if outer window spans 100% but web area still has 14 DIP residual left rail (left=20 DIP), MUST FAIL!
  assert.throws(
    () =>
      assertCollapsedSidebarViewportChange({
        hostDocked: { innerWidth: 1000, innerHeight: 760 },
        memberDocked: { innerWidth: 1000, innerHeight: 760 },
        memberCollapsed: { innerWidth: 1214, innerHeight: 760 },
        hostCollapsed: { innerWidth: 1214, innerHeight: 760 },
        osHostClientBoundsCollapsed: { x: 80, y: 80, width: 1240, height: 820 },
        osMemberOuterBoundsDocked: { x: 320, y: 80, width: 1000, height: 820 },
        osMemberOuterBoundsCollapsed: { x: 80, y: 80, width: 1240, height: 820 },
        osMemberWebAreaBoundsCollapsed: { x: 100, y: 86, width: 1214, height: 808 },
        baselineRightWebInsetDip: 6,
        osCoordScale: 1,
      }),
    /member web left inset 20\.0 DIP !== expected symmetric inset 6\.0/,
  );
});

test("readProfileNamesFromLocalState reads profile display names dynamically and handles missing/corrupt files", () => {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-local-state-test-"));
  try {
    assert.deepEqual(readProfileNamesFromLocalState(dir), {});
    fs.writeFileSync(path.join(dir, "Local State"), "{not-json");
    assert.deepEqual(readProfileNamesFromLocalState(dir), {});
    fs.writeFileSync(
      path.join(dir, "Local State"),
      JSON.stringify({
        profile: {
          info_cache: {
            Default: { name: "  Personal  " },
            "Profile 1": { name: "Work" },
            "Profile 2": { name: "" },
          },
        },
      }),
    );
    assert.deepEqual(readProfileNamesFromLocalState(dir), { Default: "Personal", "Profile 1": "Work" });
  } finally {
    fs.rmSync(dir, { recursive: true, force: true });
  }
});

test("probe-window-group.mjs enforces zero legacy WebUI, PREP->FIRE driver, chrome://version Profile binding, DPI awareness, and rootPgid", () => {
  const src = fs.readFileSync(path.join(scriptDir, "probe-window-group.mjs"), "utf8");
  assert.doesNotMatch(src, /--zan-invar-ui/);
  assert.doesNotMatch(src, /--zan-shell-dir/);
  assert.doesNotMatch(src, /window\.zan/);
  assert.match(src, /Target\.setDiscoverTargets/);
  assert.match(src, /observeExactNewTabAction/);
  assert.match(src, /chrome:\/\/version\//);
  assert.match(src, /SetProcessDpiAwarenessContext/);
  assert.match(src, /SetThreadDpiAwarenessContext/);
  assert.match(src, /GetDpiForWindow/);
  assert.match(src, /kCGWindowListOptionAll/);
  assert.match(src, /IsWindow\(member\)/);
  assert.match(src, /measureProcessTree\(proc\.pid, \{ rootPgid \}\)/);
  assert.match(src, /waitForNoResidualProcesses/);
  assert.match(src, /CGWINDOW_GEOMETRY_AND_ZORDER_NOT_PARENTWINDOW/);
  assert.match(src, /CDP_TARGETED_DISPATCH_NOT_OS_KEYBOARD/);
});

test(
  "P1-1 / P1-2 / P1-4 macOS ObjC probe helper end-to-end JSON->JS wire contract (docked, 0-DIP identical-frame collapsed, stray extra window 303, and shrunk/re-layered destroyed)",
  { skip: process.platform !== "darwin" },
  () => {
    const bin = ensureMacProbeHelper();
    assert.ok(fs.existsSync(bin), "compiled macOS probe helper binary must exist");

    // 1. Live execution against nonexistent window IDs
    const inspectOut = JSON.parse(
      execFileSync(bin, ["inspect", String(process.pid), "999999991", "999999992"], { encoding: "utf8" }).trim(),
    );
    assert.equal(inspectOut.found, false);
    assert.equal(inspectOut.reason, "expected_host_window_not_found");
    assert.throws(() => assertOsParentingResult(inspectOut, "darwin"), /expected_host_window_not_found/);

    const destroyedOut = JSON.parse(
      execFileSync(bin, ["destroyed", String(process.pid), "999999991", "999999992"], { encoding: "utf8" }).trim(),
    );
    assert.equal(destroyedOut.enumFailed, false);
    assert.equal(destroyedOut.hostExists, false);
    assert.equal(destroyedOut.memberStillExists, false);
    assert.throws(
      () =>
        assertOsMemberWindowDestroyed(destroyedOut, {
          expectedHostId: 999999991,
          expectedMemberId: 999999992,
        }),
      /Host window 999999991 disappeared/,
    );

    // 2. Compile & execute the EXACT production ObjC inspectWindows + evaluateDestroyedWindowList
    //    fed directly into production JS assertions (unmodified JSON!) across docked, collapsed, extra 303, and destroyed.
    const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-objc-wire-test-"));
    try {
      const stubFixture = `
static NSArray *mockInventory(void) {
  NSMutableArray *windows = [NSMutableArray array];
  for (NSNumber *wid in @[@202, @101, @303]) {
    int n = wid.intValue;
    if (n == 303 && !getenv("TEST_EXTRA")) continue;
    BOOL docked = (n == 202) && !getenv("TEST_COLLAPSED");
    int x = (n == 303) ? 2000 : (docked ? 320 : 80);
    int width = (n == 303) ? (getenv("TEST_NARROW") ? 99 : 400) : (docked ? 1000 : 1240);
    NSString *title = (n == 101) ? @"PROBE_HOST_A - Chromium" : ((n == 202) ? @"PROBE_MEMBER_B - Chromium" : @"STRAY");
    [windows addObject:@{
      (id)kCGWindowOwnerPID: @123,
      (id)kCGWindowLayer: @0,
      (id)kCGWindowNumber: wid,
      (id)kCGWindowBounds: @{ @"X": @(x), @"Y": @80, @"Width": @(width), @"Height": @820 },
      @"mockTitle": title,
    }];
  }
  return windows;
}
static AXError stubCopyAttr(AXUIElementRef el, CFStringRef attr, CFTypeRef *val) {
  id obj = (__bridge id)el;
  if ([(__bridge NSString *)attr isEqualToString:(NSString *)kAXWindowsAttribute]) {
    *val = CFBridgingRetain(mockInventory());
    return kAXErrorSuccess;
  }
  if ([obj isKindOfClass:[NSDictionary class]]) {
    NSDictionary *d = (NSDictionary *)obj;
    if ([(__bridge NSString *)attr isEqualToString:(NSString *)kAXTitleAttribute] && d[@"mockTitle"]) {
      *val = CFBridgingRetain(d[@"mockTitle"]);
      return kAXErrorSuccess;
    }
  }
  *val = NULL;
  return kAXErrorAttributeUnsupported;
}
static BOOL stubCopyAxRect(AXUIElementRef el, CGRect *r) {
  NSDictionary *node = (__bridge NSDictionary *)el;
  NSDictionary *b = node[(id)kCGWindowBounds];
  int inset = [node[@"web"] boolValue] ? 6 : 0;
  *r = CGRectMake([b[@"X"] doubleValue] + inset, 80 + inset,
                  [b[@"Width"] doubleValue] - 2 * inset, 820 - 2 * inset);
  return YES;
}
static AXUIElementRef stubFindWebArea(AXUIElementRef el, int d, int *count) {
  (void)d; (void)count;
  NSMutableDictionary *node = [(__bridge NSDictionary *)el mutableCopy];
  node[@"web"] = @YES;
  return (AXUIElementRef)CFBridgingRetain(node);
}
#define AXUIElementCreateApplication(pid) ((void)(pid), (AXUIElementRef)CFBridgingRetain(@123))
#define AXUIElementSetAttributeValue(a,b,c) ((void)0)
#define AXUIElementCopyAttributeValue stubCopyAttr
static NSString *stubCopyAttrStr(AXUIElementRef el, CFStringRef attr) {
  CFTypeRef val = NULL;
  if (stubCopyAttr(el, attr, &val) != kAXErrorSuccess || !val) return @"";
  NSString *out = @"";
  if (CFGetTypeID(val) == CFStringGetTypeID()) out = [NSString stringWithString:(__bridge NSString *)val];
  CFRelease(val);
  return out;
}
#define copyAttrStr stubCopyAttrStr
#define copyAxRect stubCopyAxRect
#define findWebArea stubFindWebArea
`;
      const endUndefs = `
#undef AXUIElementCreateApplication
#undef AXUIElementSetAttributeValue
#undef AXUIElementCopyAttributeValue
#undef copyAttrStr
#undef copyAxRect
#undef findWebArea
`;
      let patchedProd = MAC_PROBE_HELPER_SRC.replace(
        "static BOOL axWindowMatchesTitle",
        `${stubFixture}\nstatic BOOL axWindowMatchesTitle`,
      );
      patchedProd = patchedProd.replace(
        "static NSArray<NSDictionary *> *collectLayer0Windows",
        `${endUndefs}\nstatic NSArray<NSDictionary *> *collectLayer0Windows`,
      );
      patchedProd = patchedProd.replace(
        "CGWindowListCopyWindowInfo(opt, kCGNullWindowID)",
        "((void)opt, (__bridge_retained CFArrayRef)mockInventory())",
      );

      const harnessSrc = `
${patchedProd}
static NSDictionary *mkWin(int pid, long long wid, int layer, double w, double h, BOOL onscreen) {
  return @{
    (id)kCGWindowOwnerPID: @(pid),
    (id)kCGWindowNumber: @(wid),
    (id)kCGWindowLayer: @(layer),
    (id)kCGWindowIsOnscreen: onscreen ? @YES : @NO,
    (id)kCGWindowBounds: @{ @"X": @(wid == 303 ? 2000 : 80), @"Y": @(80), @"Width": @(w), @"Height": @(h) },
  };
}
int main(int argc, const char **argv) {
  @autoreleasepool {
    if (argc >= 2 && strcmp(argv[1], "inspect-mock") == 0) {
      NSSet<NSNumber *> *baseIds = getenv("TEST_BASE_HIDDEN")
        ? [NSSet setWithObjects:@101, @303, nil]
        : [NSSet setWithObject:@101];
      return inspectWindows(123, 101, 0, baseIds, @"PROBE_MEMBER_B");
    }
    NSDictionary *host = mkWin(42, 101, 0, 1240, 820, YES);
    NSArray *shrunk99Hidden  = @[ host, mkWin(42, 202, 0, 99, 820, NO) ];
    NSArray *layer1Alive     = @[ host, mkWin(42, 202, 1, 1000, 820, YES) ];
    NSArray *extraNarrow99   = @[ host, mkWin(42, 303, 0, 99, 820, YES) ];
    NSArray *extraVisible400 = @[ host, mkWin(42, 303, 0, 400, 820, YES) ];
    NSArray *extraHidden400  = @[ host, mkWin(42, 303, 0, 400, 820, NO) ];
    NSArray *cleaned         = @[ host ];
    NSDictionary *res = @{
      @"shrunk99Hidden":  evaluateDestroyedWindowList(shrunk99Hidden,  42, 101, 202),
      @"layer1Alive":     evaluateDestroyedWindowList(layer1Alive,     42, 101, 202),
      @"extraNarrow99":   evaluateDestroyedWindowList(extraNarrow99,   42, 101, 202),
      @"extraVisible400": evaluateDestroyedWindowList(extraVisible400, 42, 101, 202),
      @"extraHidden400":  evaluateDestroyedWindowList(extraHidden400,  42, 101, 202),
      @"cleaned":         evaluateDestroyedWindowList(cleaned,         42, 101, 202),
      @"nullList":        evaluateDestroyedWindowList(nil,             42, 101, 202),
    };
    emitJson(res);
  }
  return 0;
}
`;
      const srcPath = path.join(tmpDir, "harness.m");
      const binPath = path.join(tmpDir, "harness");
      fs.writeFileSync(srcPath, harnessSrc);
      execFileSync(
        "clang",
        [
          "-O2",
          "-Wall",
          "-Wextra",
          "-Werror",
          "-Wno-unused-function",
          "-DZAN_MAC_HELPER_NO_MAIN",
          "-fobjc-arc",
          "-framework",
          "ApplicationServices",
          "-framework",
          "CoreGraphics",
          "-framework",
          "Foundation",
          srcPath,
          "-o",
          binPath,
        ],
        { stdio: "pipe" },
      );

      // Case A: Docked Member 202 -> raw JSON wire booleans MUST be true (not 1!) and pass production JS assertion!
      const dockedObj = JSON.parse(execFileSync(binPath, ["inspect-mock"], { encoding: "utf8" }).trim());
      assert.strictEqual(dockedObj.attachedToHost, true);
      assert.strictEqual(dockedObj.insideHost, true);
      assert.strictEqual(dockedObj.orderedAboveHost, true);
      assert.strictEqual(dockedObj.unexpectedExtraWindowCount, 0);
      assert.doesNotThrow(() =>
        assertOsParentingResult(dockedObj, "darwin", { expectedHostId: 101, expectedMemberId: 202 }),
      );

      // Case B: 0-DIP collapsed where Host 101 & Member 202 have IDENTICAL outer frame (80,80,1240,820)
      // MUST disambiguate via PROBE_MEMBER_B, emit memberWebAreaBounds, and pass BOTH parenting & collapse gates!
      const collapsedObj = JSON.parse(
        execFileSync(binPath, ["inspect-mock"], { encoding: "utf8", env: { ...process.env, TEST_COLLAPSED: "1" } }).trim(),
      );
      assert.strictEqual(collapsedObj.attachedToHost, true);
      assert.deepEqual(collapsedObj.memberWebAreaBounds, { x: 86, y: 86, width: 1228, height: 808 });
      assert.doesNotThrow(() =>
        assertOsParentingResult(collapsedObj, "darwin", { expectedHostId: 101, expectedMemberId: 202 }),
      );
      assert.doesNotThrow(() =>
        assertCollapsedSidebarViewportChange({
          hostDocked: { innerWidth: 988, innerHeight: 808 },
          memberDocked: { innerWidth: 988, innerHeight: 808 },
          memberCollapsed: { innerWidth: 1228, innerHeight: 808 },
          hostCollapsed: { innerWidth: 1228, innerHeight: 808 },
          osHostClientBoundsCollapsed: collapsedObj.hostClientBounds,
          osMemberOuterBoundsDocked: dockedObj.memberBounds,
          osMemberOuterBoundsCollapsed: collapsedObj.memberBounds,
          osMemberWebAreaBoundsCollapsed: collapsedObj.memberWebAreaBounds,
          baselineRightWebInsetDip: 6,
          osCoordScale: 1,
        }),
      );

      // Case C (3-state matrix): stray extra visible window 303 (1: newly created 400pt, 2: previously hidden at
      // baseline then shown, 3: narrow 99x820pt) MUST ALL report extraWindowIds=[303] and FAIL JS gate!
      for (const [label, extraEnv] of [
        ["new 400pt", { TEST_EXTRA: "1" }],
        ["previously hidden -> visible", { TEST_EXTRA: "1", TEST_BASE_HIDDEN: "1" }],
        ["narrow 99x820pt", { TEST_EXTRA: "1", TEST_NARROW: "1" }],
      ]) {
        const extraObj = JSON.parse(
          execFileSync(binPath, ["inspect-mock"], { encoding: "utf8", env: { ...process.env, ...extraEnv } }).trim(),
        );
        assert.strictEqual(extraObj.unexpectedExtraWindowCount, 1, `Case ${label}: expected 1 extra window`);
        assert.deepEqual(extraObj.extraWindowIds, [303], `Case ${label}: expected extraWindowIds=[303]`);
        assert.throws(() => assertOsParentingResult(extraObj, "darwin"), /UNEXPECTED_VISIBLE_WINDOWS/);
      }

      // Case D (post-teardown 4-row matrix + layer1 + nullList):
      const out = JSON.parse(execFileSync(binPath, { encoding: "utf8" }).trim());
      assert.strictEqual(out.shrunk99Hidden.memberStillExists, true);
      assert.throws(
        () => assertOsMemberWindowDestroyed(out.shrunk99Hidden, { expectedHostId: 101, expectedMemberId: 202 }),
        /still exists/,
      );
      assert.strictEqual(out.layer1Alive.memberStillExists, true);
      assert.throws(
        () => assertOsMemberWindowDestroyed(out.layer1Alive, { expectedHostId: 101, expectedMemberId: 202 }),
        /still exists/,
      );
      assert.strictEqual(out.extraNarrow99.memberStillExists, false);
      assert.deepEqual(out.extraNarrow99.visibleWindowIds, [101, 303]);
      assert.throws(
        () => assertOsMemberWindowDestroyed(out.extraNarrow99, { expectedHostId: 101, expectedMemberId: 202 }),
        /UNEXPECTED_VISIBLE_WINDOWS/,
      );
      assert.strictEqual(out.extraVisible400.memberStillExists, false);
      assert.deepEqual(out.extraVisible400.visibleWindowIds, [101, 303]);
      assert.throws(
        () => assertOsMemberWindowDestroyed(out.extraVisible400, { expectedHostId: 101, expectedMemberId: 202, baselineWindowCount: 2 }),
        /UNEXPECTED_VISIBLE_WINDOWS/,
      );
      // Newly leaked hidden 400pt browser window 303 (baseline=1 -> surviving=2) MUST FAIL,
      // while pre-existing hidden 303 (baseline=2 -> surviving=2, visible=[101]) PASSES.
      assert.strictEqual(out.extraHidden400.memberStillExists, false);
      assert.deepEqual(out.extraHidden400.visibleWindowIds, [101]);
      assert.strictEqual(out.extraHidden400.survivingWindowCount, 2);
      assert.throws(
        () => assertOsMemberWindowDestroyed(out.extraHidden400, { expectedHostId: 101, expectedMemberId: 202, baselineWindowCount: 1 }),
        /Surviving OS window count 2 !== baseline 1/,
      );
      assert.doesNotThrow(() =>
        assertOsMemberWindowDestroyed(out.extraHidden400, { expectedHostId: 101, expectedMemberId: 202, baselineWindowCount: 2 }),
      );
      assert.strictEqual(out.nullList.enumFailed, true);
      assert.throws(
        () => assertOsMemberWindowDestroyed(out.nullList, { expectedHostId: 101, expectedMemberId: 202, baselineWindowCount: 1 }),
        /enumeration failed/,
      );
      assert.strictEqual(out.cleaned.hostExists, true);
      assert.strictEqual(out.cleaned.memberStillExists, false);
      assert.deepEqual(out.cleaned.visibleWindowIds, [101]);
      assert.strictEqual(out.cleaned.survivingWindowCount, 1);
      assert.doesNotThrow(() =>
        assertOsMemberWindowDestroyed(out.cleaned, { expectedHostId: 101, expectedMemberId: 202, baselineWindowCount: 1 }),
      );
    } finally {
      fs.rmSync(tmpDir, { recursive: true, force: true });
    }
  },
);
