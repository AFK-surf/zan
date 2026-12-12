#!/usr/bin/env node
/**
 * Wave 9 Unit 0 / Stage 3C-1b dual-platform (macOS + Windows) Native GPU Route D probe.
 *
 * Self-verifies against a REAL Chromium M159 Zan binary with ZERO legacy React/WebUI flags
 * and ZERO external dependencies:
 *   0. Pre-spawn native GPU host marker check (`ZAN_DEFAULT_NATIVE_GPU_V1`) + optional `--invar-lib` check
 *   1. Single-Profile 0-overhead baseline (`zanShellTargets === 0`, engine version matches `engine/VERSION`,
 *      native AX sidebar ready — waiting only for inactive `Space ProbeMember` per `shell_frame.pion`,
 *      unambiguous single Host OS window + Host client rect + independent Host `AXWebArea`/`Document` rect,
 *      Win32 Per-Monitor V2 DPI awareness + `GetDpiForWindow`, strict process-tree telemetry with POSIX `rootPgid`)
 *   2. Lazy member creation via real window-scoped OS AX/UIA press (`Space ProbeMember`) observed through
 *      PR #71's `observeExactNewTabAction` (`Target.setDiscoverTargets` + settle: exact `+1` page target,
 *      `0` transient extras, `memberWindowId !== hostWindowId`) + direct target->Profile binding via
 *      `chrome://version/` `#profile_path` === `<userDataDir>/Profile 1` + pre-write read-only `/probe-check`
 *      empty storage check + unique new OS Member window bound to `(hostId, memberId)` + real web viewport
 *      equality (`<= 2px`) + CDP-targeted member edit check (`hasFocus === true`)
 *   3. Cross-Profile Cookie & localStorage isolation + host `document.visibilityState === 'hidden'`
 *   4. >=20x cross-Profile hot-switch via persistent two-phase (`PREP` outside timer -> `FIRE` inside timer)
 *      window-scoped AX/UIA driver that dynamically resolves the mounted inactive Space button on the bound
 *      host window (skipping web areas), asserting raw unrounded nearest-rank latency (`median <= 16ms`,
 *      `p95 <= 33ms`) + bound OS parenting
 *   5. 4-step continuous host drag checked on the SAME LAYER (independent Host `AXWebArea`/`Document` vs
 *      Member `AXWebArea`/`Document`, `<= 2px` all 4 edges, plus Member outer window envelope check) +
 *      window resize (asserting bidirectional visibility transitions) + tight 0-DIP `Toggle Sidebar` collapse
 *      (Member outer window === Host client width `± 2 DIP`, Member web area left/right inset === baseline
 *      symmetric right web inset `± 2 DIP`, CSS `innerWidth` === `hostClientWidth - 2*inset ± 2 DIP`)
 *   6. Real 0-tab auto-teardown via CDP `Target.closeTarget(memberTab.id)` -> exact `memberTab.id` removed,
 *      surviving page set === `[hostTab.id]`, OS window destruction verified on exact `memberId` across ALL
 *      windows of PID with ZERO layer/size filtering (Win32 `IsWindow`+PID / macOS full `kCGWindowListOptionAll`),
 *      Host A returns visible at matching 0-DIP collapsed viewport, clean `exitCode === 0`, honest OS residual
 *      check, and `Profile 1/Preferences` exists with sentinel preserved & `vertical_tabs.collapsed_state !== true`.
 *
 * Honest capability boundaries (exported in report):
 *   - `osParentingVerificationScope`: `KERNEL_WS_CHILD_AND_GA_PARENT` (Win32) vs
 *     `CGWINDOW_GEOMETRY_AND_ZORDER_NOT_PARENTWINDOW` (macOS).
 *   - `hotSwitchTimingScope`: `CDP_VISIBILITY_TRANSITION` (Press/Invoke dispatch -> DOM visibilityState, not scanout).
 *   - `memberInputScope`: `CDP_TARGETED_DISPATCH_NOT_OS_KEYBOARD`.
 *   - Residual process verification inherits PR #71's honest OS boundaries from `e2e-real-engine.mjs`.
 */
import assert from "node:assert/strict";
import { execFileSync, spawn } from "node:child_process";
import fs from "node:fs";
import http from "node:http";
import os from "node:os";
import path from "node:path";
import readline from "node:readline";
import { fileURLToPath } from "node:url";
import { assertNativeGpuHost, assertNativeInvarLib } from "../../scripts/release/native-host-check.mjs";
import { CdpClient, closeBrowserGracefully } from "./e2e-cdp-client.mjs";
import { pressNativeAxLabel, waitForNativeAxLabel } from "./e2e-ax-helper.mjs";
import {
  assertValidBrowserVersion,
  assertZeroZanUiSwitches,
  measureProcessTree,
  observeExactNewTabAction,
  readExpectedEngineVersion,
  waitForNoResidualProcesses,
} from "./e2e-real-engine.mjs";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const repoDir = path.resolve(scriptDir, "..", "..");
const GLOBAL_DEADLINE_MS = 180_000;
const MIN_HOT_SWITCH_SAMPLES = 20;

const HOST_SPACE_NAME = "ProbeHost";
const MEMBER_SPACE_NAME = "ProbeMember";
const HOST_SPACE_AX_LABEL = `Space ${HOST_SPACE_NAME}`;
const MEMBER_SPACE_AX_LABEL = `Space ${MEMBER_SPACE_NAME}`;
const TOGGLE_SIDEBAR_AX_LABEL = "Toggle Sidebar";
const MEMBER_PREFS_SENTINEL = "zan-wave9-keep-profile-1";

function parseArgs(argv) {
  const out = { binary: "", invarLib: "", keepProfile: false, switches: MIN_HOT_SWITCH_SAMPLES };
  for (let i = 2; i < argv.length; i++) {
    const a = argv[i];
    if ((a === "--binary" || a === "--chromium-bin") && argv[i + 1]) out.binary = path.resolve(argv[++i]);
    else if (a === "--invar-lib" && argv[i + 1]) out.invarLib = path.resolve(argv[++i]);
    else if (a === "--switches" && argv[i + 1]) out.switches = Number(argv[++i]);
    else if (a === "--keep-profile") out.keepProfile = true;
  }
  assert.ok(
    Number.isInteger(out.switches) && out.switches >= MIN_HOT_SWITCH_SAMPLES,
    `--switches must be an integer >= ${MIN_HOT_SWITCH_SAMPLES}, got ${out.switches}`,
  );
  return out;
}

function defaultBinary() {
  const manifest = JSON.parse(fs.readFileSync(path.join(repoDir, "engine-manifest.json"), "utf8"));
  const v = manifest.engineVersion;
  if (process.platform === "darwin") {
    return path.join(repoDir, ".engine", v, "darwin-arm64/Chromium.app/Contents/MacOS/Chromium");
  }
  if (process.platform === "win32") {
    return path.join(repoDir, ".engine", v, "win32-x64/chrome.exe");
  }
  throw new Error(`Unsupported platform ${process.platform}; pass --binary explicitly.`);
}

export function readProfileNamesFromLocalState(userDataDir) {
  const localStatePath = path.join(userDataDir, "Local State");
  if (!fs.existsSync(localStatePath)) return {};
  try {
    const parsed = JSON.parse(fs.readFileSync(localStatePath, "utf8"));
    const infoCache = parsed?.profile?.info_cache;
    if (!infoCache || typeof infoCache !== "object") return {};
    const names = {};
    for (const [profileId, entry] of Object.entries(infoCache)) {
      if (entry && typeof entry === "object" && typeof entry.name === "string" && entry.name.trim()) {
        names[profileId] = entry.name.trim();
      }
    }
    return names;
  } catch {
    return {};
  }
}

function assertValidRect(rect, label) {
  assert.ok(rect && typeof rect === "object", `${label}: missing rect`);
  for (const key of ["x", "y", "width", "height"]) {
    assert.ok(Number.isFinite(rect[key]), `${label}: non-finite ${key}: ${JSON.stringify(rect)}`);
  }
  assert.ok(rect.width > 0 && rect.height > 0, `${label}: empty rect: ${JSON.stringify(rect)}`);
}

function canonicalizePath(p, platform = process.platform) {
  const resolved = path.resolve(p);
  let real = resolved;
  try {
    real = fs.realpathSync(resolved);
  } catch {}
  return platform === "win32" || platform === "darwin" ? real.toLowerCase() : real;
}

/**
 * Directly binds the lazily created member page target itself to `<userDataDir>/Profile 1`
 * using Chromium's own `chrome://version/` `#profile_path` DOM readout (eliminating any
 * ambiguity where a misrouted clean Profile could pass while `Profile 1` has background files).
 */
export function assertMemberProfilePathMatches(
  reportedProfilePath,
  userDataDir,
  expectedProfileDir = "Profile 1",
  platform = process.platform,
) {
  assert.ok(
    typeof reportedProfilePath === "string" && reportedProfilePath.trim().length > 0,
    `PROFILE_PATH_MISSING: empty profile_path reported by member target`,
  );
  const expectedPath = path.join(userDataDir, expectedProfileDir);
  const actualNorm = canonicalizePath(reportedProfilePath.trim(), platform);
  const expectedNorm = canonicalizePath(expectedPath, platform);
  assert.equal(
    actualNorm,
    expectedNorm,
    `PROFILE_PATH_MISMATCH: member target belongs to "${reportedProfilePath.trim()}" instead of expected "${expectedPath}"`,
  );
  return { reportedProfilePath: reportedProfilePath.trim(), expectedPath };
}

/**
 * Verifies post-cold-restart persistence in normal `Profile 1` (rejecting accidental
 * Off-The-Record / Incognito routing where `chrome://version/` still reports `Profile 1`
 * per `OffTheRecordProfileImpl::GetPath()` but writes vanish on shutdown).
 */
export function assertMemberPersistenceRoundtrip(observedStorage, expectedNonce) {
  assert.ok(
    typeof expectedNonce === "string" && expectedNonce.length >= 8,
    `Invalid expected persistence nonce: ${JSON.stringify(expectedNonce)}`,
  );
  assert.ok(
    observedStorage && typeof observedStorage === "object",
    `Missing post-restart Profile 1 storage readout: ${JSON.stringify(observedStorage)}`,
  );
  assert.equal(
    observedStorage.nonceLs,
    expectedNonce,
    `PERSISTENCE_MISMATCH: normal Profile 1 cold restart did not preserve localStorage nonce (got ${JSON.stringify(observedStorage.nonceLs)}, expected ${JSON.stringify(expectedNonce)} — possible Off-The-Record/Incognito routing)`,
  );
  const cookiePairs =
    typeof observedStorage.cookie === "string"
      ? observedStorage.cookie
          .split(";")
          .map((part) => part.trim())
          .filter(Boolean)
          .map((part) => {
            const eq = part.indexOf("=");
            return eq >= 0 ? [part.slice(0, eq).trim(), part.slice(eq + 1).trim()] : [part, ""];
          })
      : [];
  const exactCookieMatch = cookiePairs.some(([name, val]) => {
    if (name !== "zan_run_nonce") return false;
    try {
      return decodeURIComponent(val) === expectedNonce;
    } catch {
      return val === expectedNonce;
    }
  });
  assert.equal(
    exactCookieMatch,
    true,
    `PERSISTENCE_MISMATCH: normal Profile 1 cold restart did not preserve exact persistent cookie zan_run_nonce=${expectedNonce} (got ${JSON.stringify(observedStorage.cookie)})`,
  );
  return { persistedNonce: expectedNonce, localStoragePersisted: true, cookiePersisted: true };
}

/**
 * Verifies post-shutdown `Profile 1/Preferences` still exists (never silently skipped),
 * preserves our seeded sentinel, and was NOT polluted with `vertical_tabs.collapsed_state=true`.
 */
export function assertMemberProfilePreferencesIntact(userDataDir, { sentinel = MEMBER_PREFS_SENTINEL } = {}) {
  const memberPrefsPath = path.join(userDataDir, "Profile 1", "Preferences");
  assert.equal(fs.existsSync(memberPrefsPath), true, `Member Preferences file was deleted: ${memberPrefsPath}`);
  const prefs = JSON.parse(fs.readFileSync(memberPrefsPath, "utf8"));
  assert.equal(
    prefs?.zan_probe_sentinel,
    sentinel,
    `Member Preferences sentinel lost/corrupted: ${JSON.stringify(prefs?.zan_probe_sentinel)}`,
  );
  const verticalTabsCollapsed = prefs?.vertical_tabs?.collapsed_state ?? null;
  assert.notEqual(
    verticalTabsCollapsed,
    true,
    "Member Profile Preferences was polluted with vertical_tabs.collapsed_state=true",
  );
  return { exists: true, sentinelPreserved: true, verticalTabsCollapsed };
}

/**
 * Computes the independent Host web-area offset relative to the Host outer OS window bounds
 * using ONLY the Host's own OS `AXWebArea` / UIA `ControlType.Document` bounding rect
 * (never derived from the Member window, so constant member misalignment is always caught).
 */
export function computeIndependentHostContentOffset(hostWindowBounds, hostWebAreaBounds) {
  assertValidRect(hostWindowBounds, "hostWindowBounds");
  assertValidRect(hostWebAreaBounds, "hostWebAreaBounds");
  const dx = hostWebAreaBounds.x - hostWindowBounds.x;
  const dy = hostWebAreaBounds.y - hostWindowBounds.y;
  assert.ok(
    dx >= -4 &&
      dy >= -4 &&
      hostWebAreaBounds.x + hostWebAreaBounds.width <= hostWindowBounds.x + hostWindowBounds.width + 4 &&
      hostWebAreaBounds.y + hostWebAreaBounds.height <= hostWindowBounds.y + hostWindowBounds.height + 4,
    `Host web area rect outside host window bounds: host=${JSON.stringify(hostWindowBounds)} webArea=${JSON.stringify(hostWebAreaBounds)}`,
  );
  return { dx, dy, width: hostWebAreaBounds.width, height: hostWebAreaBounds.height };
}

/**
 * Measures the Host's symmetric right-side web inset (e.g. 6 DIP in Zan's normal non-fullscreen
 * `MultiContentsView` per `engine/patches/0004-sidebar-and-frame.patch`) directly from Host's own baseline client area
 * and web area—completely independent of the left sidebar width.
 */
export function computeBaselineRightWebInsetDip(hostClientBounds, hostWebAreaBounds, osCoordScale = 1) {
  assertValidRect(hostClientBounds, "hostClientBounds");
  assertValidRect(hostWebAreaBounds, "hostWebAreaBounds");
  assert.ok(Number.isFinite(osCoordScale) && osCoordScale > 0, `Invalid osCoordScale: ${osCoordScale}`);
  const rightInsetDip =
    (hostClientBounds.x + hostClientBounds.width - (hostWebAreaBounds.x + hostWebAreaBounds.width)) / osCoordScale;
  assert.ok(
    rightInsetDip >= -2 && rightInsetDip <= 10,
    `Unexpected baseline Host right web inset ${rightInsetDip.toFixed(2)} DIP (expected [0, 10] DIP): client=${JSON.stringify(hostClientBounds)} webArea=${JSON.stringify(hostWebAreaBounds)}`,
  );
  return Math.max(0, rightInsetDip);
}

/**
 * Same-layer drag alignment gate: compares independent Host `AXWebArea`/`Document` bounds against
 * Member's own `AXWebArea`/`Document` bounds (NOT Member outer window, which sits 6 DIP wider
 * around `MultiContentsView` per `zan_window_group.cc:264` & `engine/patches/0004-sidebar-and-frame.patch`).
 * Also verifies Member's outer OS window cleanly encloses its web area within the expected inset envelope.
 */
export function assertDragSamplesAligned(
  samples,
  initialHostWebBounds,
  tolerancePx = 2,
  { osCoordScale = 1, expectedDpi = null, initialHostClientBounds = null } = {},
) {
  assert.ok(Array.isArray(samples) && samples.length > 0, "Expected non-empty dragSamples");
  assert.ok(Number.isFinite(osCoordScale) && osCoordScale > 0, `Invalid osCoordScale: ${osCoordScale}`);
  const maxOuterInsetPx = Math.ceil(16 * osCoordScale);
  let prevHost = initialHostWebBounds || null;
  let prevHostClient = initialHostClientBounds || null;
  for (const s of samples) {
    assert.ok(
      s && s.hostWebAreaBounds && s.memberWebAreaBounds,
      `Step ${s?.step}: missing hostWebAreaBounds or memberWebAreaBounds: ${JSON.stringify(s)}`,
    );
    if (expectedDpi !== null && expectedDpi !== undefined) {
      assert.equal(
        s.hostDpi,
        expectedDpi,
        `DRAG_DPI_CHANGED: Step ${s.step} hostDpi changed from ${expectedDpi} to ${s.hostDpi} (single-DPI drag precondition violated)`,
      );
      if (s.memberDpi !== undefined && s.memberDpi !== null) {
        assert.equal(
          s.memberDpi,
          expectedDpi,
          `DRAG_DPI_CHANGED: Step ${s.step} memberDpi changed from ${expectedDpi} to ${s.memberDpi}`,
        );
      }
    }
    if (s.hostClientBounds) {
      assertValidRect(s.hostClientBounds, `Step ${s.step} hostClientBounds`);
      if (prevHostClient) {
        assert.equal(
          s.hostClientBounds.width,
          prevHostClient.width,
          `Step ${s.step}: host client width changed during drag (${prevHostClient.width} -> ${s.hostClientBounds.width})`,
        );
        assert.equal(
          s.hostClientBounds.height,
          prevHostClient.height,
          `Step ${s.step}: host client height changed during drag (${prevHostClient.height} -> ${s.hostClientBounds.height})`,
        );
      }
      prevHostClient = s.hostClientBounds;
    } else if (prevHostClient) {
      throw new Error(`Step ${s.step}: missing measured hostClientBounds for drag size-stability check`);
    }
    const h = s.hostWebAreaBounds;
    const m = s.memberWebAreaBounds;
    assertValidRect(h, `Step ${s.step} hostWebAreaBounds`);
    assertValidRect(m, `Step ${s.step} memberWebAreaBounds`);
    if (prevHost && Number.isFinite(prevHost.x) && Number.isFinite(prevHost.y)) {
      const moved = h.x !== prevHost.x || h.y !== prevHost.y;
      assert.ok(moved, `Step ${s.step}: host did not move from (${prevHost.x},${prevHost.y}) -> (${h.x},${h.y})`);
      assert.equal(
        h.width,
        prevHost.width,
        `Step ${s.step}: host web area width changed during drag (${prevHost.width} -> ${h.width})`,
      );
      assert.equal(
        h.height,
        prevHost.height,
        `Step ${s.step}: host web area height changed during drag (${prevHost.height} -> ${h.height})`,
      );
    }
    const dLeft = Math.abs(h.x - m.x);
    const dTop = Math.abs(h.y - m.y);
    const dRight = Math.abs(h.x + h.width - (m.x + m.width));
    const dBottom = Math.abs(h.y + h.height - (m.y + m.height));
    assert.ok(
      dLeft <= tolerancePx && dTop <= tolerancePx && dRight <= tolerancePx && dBottom <= tolerancePx,
      `Step ${s.step}: member web area drifted from independent host web area beyond ${tolerancePx}px (dLeft=${dLeft}, dTop=${dTop}, dRight=${dRight}, dBottom=${dBottom}) hostWeb=${JSON.stringify(h)} memberWeb=${JSON.stringify(m)}`,
    );
    if (s.memberOuterBounds) {
      const o = s.memberOuterBounds;
      assertValidRect(o, `Step ${s.step} memberOuterBounds`);
      const inL = m.x - o.x;
      const inT = m.y - o.y;
      const inR = o.x + o.width - (m.x + m.width);
      const inB = o.y + o.height - (m.y + m.height);
      assert.ok(
        inL >= -tolerancePx &&
          inT >= -tolerancePx &&
          inR >= -tolerancePx &&
          inB >= -tolerancePx &&
          inL <= maxOuterInsetPx &&
          inT <= maxOuterInsetPx &&
          inR <= maxOuterInsetPx &&
          inB <= maxOuterInsetPx,
        `Step ${s.step}: member outer window does not cleanly enclose member web area (insets L=${inL}, T=${inT}, R=${inR}, B=${inB}, max=${maxOuterInsetPx}px)`,
      );
    }
    prevHost = h;
  }
}

/**
 * Shared 3-phase OS visible-window identity invariant:
 *   - Phase 1 (baseline):       visibleWindowIds === { hostId }
 *   - Phase 2 (member active):  visibleWindowIds === { hostId, memberId }
 *   - Phase 3 (after teardown): visibleWindowIds === { hostId }
 * Rejects any missing expected window OR any stray visible window (newly created,
 * previously hidden turned visible, or narrow >1x1).
 */
export function assertExpectedVisibleWindowIds(visibleWindowIds, expectedWindowIds, phaseLabel = "os-window-audit") {
  assert.ok(
    Array.isArray(visibleWindowIds),
    `MISSING_VISIBLE_WINDOW_IDS (${phaseLabel}): expected visibleWindowIds array, got ${JSON.stringify(visibleWindowIds)}`,
  );
  assert.ok(
    Array.isArray(expectedWindowIds) && expectedWindowIds.length > 0,
    `Invalid expectedWindowIds (${phaseLabel}): ${JSON.stringify(expectedWindowIds)}`,
  );
  const actualSet = new Set(visibleWindowIds);
  const expectedSet = new Set(expectedWindowIds);
  const extra = [...actualSet].filter((id) => !expectedSet.has(id));
  const missing = [...expectedSet].filter((id) => !actualSet.has(id));
  assert.equal(
    extra.length === 0 && missing.length === 0 && visibleWindowIds.length === expectedSet.size,
    true,
    `UNEXPECTED_VISIBLE_WINDOWS (${phaseLabel}): expected exact visible window set ${JSON.stringify([...expectedSet])}, got ${JSON.stringify(visibleWindowIds)} (extra=${JSON.stringify(extra)}, missing=${JSON.stringify(missing)})`,
  );
}

export function assertOsParentingResult(
  inspection,
  platform = process.platform,
  { expectedHostId = null, expectedMemberId = null } = {},
) {
  if (!inspection || inspection.found !== true) {
    const reason = inspection?.reason || "window_not_found";
    throw new Error(`window_not_found: ${reason} (${JSON.stringify(inspection)})`);
  }
  assertValidRect(inspection.hostBounds, "hostBounds");
  assertValidRect(inspection.hostClientBounds, "hostClientBounds");
  assertValidRect(inspection.memberBounds, "memberBounds");
  assertValidRect(inspection.memberWebAreaBounds, "memberWebAreaBounds");
  if (platform === "win32") {
    assert.equal(
      inspection.dpiAwarenessVerified,
      true,
      `win32: sampler thread is not Per-Monitor DPI aware (GetWindowRect/UIA coordinate mismatch risk): ${JSON.stringify(inspection)}`,
    );
    assert.ok(
      Number.isFinite(inspection.hostDpi) && inspection.hostDpi >= 96,
      `win32: invalid hostDpi: ${JSON.stringify(inspection)}`,
    );
    assert.ok(inspection.hostHwnd && inspection.memberHwnd, `win32: missing HWND handles: ${JSON.stringify(inspection)}`);
    assert.notEqual(inspection.memberHwnd, inspection.hostHwnd, "win32: memberHwnd must differ from hostHwnd");
    if (expectedHostId !== null) {
      assert.equal(
        inspection.hostHwnd,
        expectedHostId,
        `win32: hostHwnd changed (${inspection.hostHwnd} !== ${expectedHostId})`,
      );
    }
    if (expectedMemberId !== null) {
      assert.equal(
        inspection.memberHwnd,
        expectedMemberId,
        `win32: memberHwnd changed (${inspection.memberHwnd} !== ${expectedMemberId})`,
      );
    }
    assert.equal(inspection.hasWsChild, true, `win32: member HWND missing WS_CHILD style: ${JSON.stringify(inspection)}`);
    assert.equal(
      inspection.gaParentHwnd,
      inspection.hostHwnd,
      `win32: GetAncestor(GA_PARENT) mismatch (${inspection.gaParentHwnd} !== ${inspection.hostHwnd})`,
    );
    assertExpectedVisibleWindowIds(
      inspection.visibleWindowIds,
      [inspection.hostHwnd, inspection.memberHwnd],
      "win32-member-active",
    );
  } else if (platform === "darwin") {
    assert.ok(
      Number.isFinite(inspection.hostWindowId) && Number.isFinite(inspection.memberWindowId),
      `darwin: missing window IDs: ${JSON.stringify(inspection)}`,
    );
    assert.notEqual(
      inspection.memberWindowId,
      inspection.hostWindowId,
      "darwin: memberWindowId must differ from hostWindowId",
    );
    if (expectedHostId !== null) {
      assert.equal(
        inspection.hostWindowId,
        expectedHostId,
        `darwin: hostWindowId changed (${inspection.hostWindowId} !== ${expectedHostId})`,
      );
    }
    if (expectedMemberId !== null) {
      assert.equal(
        inspection.memberWindowId,
        expectedMemberId,
        `darwin: memberWindowId changed (${inspection.memberWindowId} !== ${expectedMemberId})`,
      );
    }
    assert.equal(
      inspection.attachedToHost,
      true,
      `darwin: member window not ordered above/inside host window: ${JSON.stringify(inspection)}`,
    );
    assertExpectedVisibleWindowIds(
      inspection.visibleWindowIds,
      [inspection.hostWindowId, inspection.memberWindowId],
      "darwin-member-active",
    );
  } else {
    throw new Error(`Unsupported platform for OS parenting check: ${platform}`);
  }
}

/**
 * Verifies exact OS-level destruction of the previously bound member window across ALL
 * windows of the PID with ZERO layer/size/visibility filtering, AND enforces the shared
 * visible-window identity invariant (`visibleWindowIds === { expectedHostId }`).
 */
export function assertOsMemberWindowDestroyed(
  check,
  { expectedHostId, expectedMemberId, baselineWindowCount },
) {
  assert.ok(check && typeof check === "object", `Missing destruction check result: ${JSON.stringify(check)}`);
  assert.notEqual(
    check.enumFailed,
    true,
    `OS window enumeration failed during destruction check: ${JSON.stringify(check)}`,
  );
  assert.equal(
    check.hostExists,
    true,
    `Host window ${expectedHostId} disappeared during member 0-tab teardown: ${JSON.stringify(check)}`,
  );
  assert.equal(
    check.memberStillExists,
    false,
    `Member OS window ${expectedMemberId} still exists after 0-tab teardown (hidden/offscreen/resized/re-layered leak): ${JSON.stringify(check)}`,
  );
  assertExpectedVisibleWindowIds(check.visibleWindowIds, [expectedHostId], "after-teardown");
  if (Number.isInteger(baselineWindowCount)) {
    assert.equal(
      Number.isInteger(check.survivingWindowCount),
      true,
      `Missing survivingWindowCount for baseline resource-reclaim check: ${JSON.stringify(check)}`,
    );
    assert.equal(
      check.survivingWindowCount,
      baselineWindowCount,
      `Surviving OS window count ${check.survivingWindowCount} !== baseline ${baselineWindowCount} (hidden browser window leak): ${JSON.stringify(check)}`,
    );
  }
}

/**
 * Raw unrounded latency statistics using standard nearest-rank p95 (`ceil(0.95 * n) - 1`) so
 * >5% slow samples (e.g., 2/22 = 9.1%) can NEVER slip past the p95 gate.
 */
export function statsRaw(arr) {
  assert.ok(Array.isArray(arr) && arr.length > 0, "Expected non-empty numeric array");
  const s = [...arr].sort((a, b) => a - b);
  const nearestRank = (q) => s[Math.min(s.length - 1, Math.max(0, Math.ceil(q * s.length) - 1))];
  const mid = Math.floor(s.length / 2);
  const median = s.length % 2 === 1 ? s[mid] : (s[mid - 1] + s[mid]) / 2;
  return {
    n: s.length,
    min: s[0],
    median,
    p95: nearestRank(0.95),
    max: s[s.length - 1],
  };
}

export function assertHotSwitchLatencyBudget(
  samples,
  { minSamples = MIN_HOT_SWITCH_SAMPLES, medianLimitMs = 16, p95LimitMs = 33 } = {},
) {
  assert.ok(
    Array.isArray(samples) && samples.length >= minSamples,
    `Expected at least ${minSamples} hot-switch samples, got ${Array.isArray(samples) ? samples.length : 0}`,
  );
  const durations = [];
  for (let i = 0; i < samples.length; i++) {
    const s = samples[i];
    assert.equal(
      s?.confirmedVisible,
      true,
      `Hot-switch #${i} did not confirm target document.visibilityState==='visible': ${JSON.stringify(s)}`,
    );
    assert.equal(
      s?.confirmedPreviousHidden,
      true,
      `Hot-switch #${i} did not confirm outgoing document.visibilityState==='hidden': ${JSON.stringify(s)}`,
    );
    assert.ok(
      Number.isFinite(s?.ms) && s.ms >= 0,
      `Hot-switch #${i} invalid completion duration: ${JSON.stringify(s)}`,
    );
    durations.push(s.ms);
  }
  // Compare RAW unrounded numbers BEFORE formatting for JSON so 16.0004ms cannot sneak past <= 16ms.
  const raw = statsRaw(durations);
  assert.ok(
    raw.median <= medianLimitMs,
    `Hot-switch completion raw median ${raw.median.toFixed(4)}ms > ${medianLimitMs}ms budget`,
  );
  assert.ok(
    raw.p95 <= p95LimitMs,
    `Hot-switch completion raw p95 ${raw.p95.toFixed(4)}ms > ${p95LimitMs}ms budget`,
  );
  return {
    n: raw.n,
    min: Number(raw.min.toFixed(2)),
    median: Number(raw.median.toFixed(2)),
    p95: Number(raw.p95.toFixed(2)),
    max: Number(raw.max.toFixed(2)),
  };
}

/**
 * Tight 0-DIP hidden sidebar collapse gate anchored to Host's independent client bounds
 * (`osHostClientBoundsCollapsed`) and baseline symmetric right web inset (`baselineRightWebInsetDip`):
 *   - Member outer window (`MultiContentsView`) MUST span 100% of Host client width (`left=0±2`, `right=0±2` DIP)
 *   - Member web area (`AXWebArea`/`Document`) MUST sit at `baselineRightWebInsetDip ± 2` DIP on BOTH sides
 *   - Both Host & Member CSS `innerWidth` MUST equal `hostClientWidthDip - 2*baselineRightWebInsetDip ± 2` DIP
 * Rejects even a 3–14 DIP residual sidebar rail!
 */
export function assertCollapsedSidebarViewportChange({
  hostDocked,
  memberDocked,
  memberCollapsed,
  hostCollapsed,
  osHostClientBoundsCollapsed,
  osMemberOuterBoundsDocked,
  osMemberOuterBoundsCollapsed,
  osMemberWebAreaBoundsCollapsed,
  baselineRightWebInsetDip,
  osCoordScale = 1,
  minWidthGainDip = 150,
  toleranceDip = 2,
}) {
  for (const [name, vp] of [
    ["hostDocked", hostDocked],
    ["memberDocked", memberDocked],
    ["memberCollapsed", memberCollapsed],
    ["hostCollapsed", hostCollapsed],
  ]) {
    assert.ok(
      vp &&
        Number.isFinite(vp.innerWidth) &&
        Number.isFinite(vp.innerHeight) &&
        vp.innerWidth > 0 &&
        vp.innerHeight > 0,
      `Invalid viewport for ${name}: ${JSON.stringify(vp)}`,
    );
  }
  assertValidRect(osHostClientBoundsCollapsed, "osHostClientBoundsCollapsed");
  assertValidRect(osMemberOuterBoundsDocked, "osMemberOuterBoundsDocked");
  assertValidRect(osMemberOuterBoundsCollapsed, "osMemberOuterBoundsCollapsed");
  assertValidRect(osMemberWebAreaBoundsCollapsed, "osMemberWebAreaBoundsCollapsed");
  assert.ok(Number.isFinite(osCoordScale) && osCoordScale > 0, `Invalid osCoordScale: ${osCoordScale}`);
  assert.ok(
    Number.isFinite(baselineRightWebInsetDip) && baselineRightWebInsetDip >= 0 && baselineRightWebInsetDip <= 10,
    `Invalid baselineRightWebInsetDip: ${baselineRightWebInsetDip}`,
  );

  // 1. Width gains must exceed minWidthGainDip across Host CSS, Member CSS, and OS Member outer window
  const memberGainDip = memberCollapsed.innerWidth - memberDocked.innerWidth;
  const hostGainDip = hostCollapsed.innerWidth - hostDocked.innerWidth;
  const osMemberOuterWidthGainDip =
    (osMemberOuterBoundsCollapsed.width - osMemberOuterBoundsDocked.width) / osCoordScale;
  assert.ok(
    memberGainDip > minWidthGainDip,
    `0-DIP collapse member innerWidth gain ${memberGainDip} <= ${minWidthGainDip} DIP`,
  );
  assert.ok(
    hostGainDip > minWidthGainDip,
    `0-DIP collapse host innerWidth gain ${hostGainDip} <= ${minWidthGainDip} DIP`,
  );
  assert.ok(
    osMemberOuterWidthGainDip > minWidthGainDip,
    `OS member outer window width gain ${osMemberOuterWidthGainDip.toFixed(1)} <= ${minWidthGainDip} DIP`,
  );

  // 2. Member OUTER window (MultiContentsView) must reclaim 100% of Host client area horizontally (0 ± toleranceDip)
  const hostClientWidthDip = osHostClientBoundsCollapsed.width / osCoordScale;
  const osOuterLeftInsetDip = (osMemberOuterBoundsCollapsed.x - osHostClientBoundsCollapsed.x) / osCoordScale;
  const osOuterRightInsetDip =
    (osHostClientBoundsCollapsed.x +
      osHostClientBoundsCollapsed.width -
      (osMemberOuterBoundsCollapsed.x + osMemberOuterBoundsCollapsed.width)) /
    osCoordScale;
  const osOuterHorizontalGapDip =
    (osHostClientBoundsCollapsed.width - osMemberOuterBoundsCollapsed.width) / osCoordScale;
  assert.ok(
    Math.abs(osOuterLeftInsetDip) <= toleranceDip,
    `0-DIP collapse left residual sidebar rail on member outer left edge (${osOuterLeftInsetDip.toFixed(1)} DIP, expected 0 ± ${toleranceDip} DIP)`,
  );
  assert.ok(
    Math.abs(osOuterRightInsetDip) <= toleranceDip,
    `0-DIP collapse member outer right edge mismatch (${osOuterRightInsetDip.toFixed(1)} DIP, expected 0 ± ${toleranceDip} DIP)`,
  );
  assert.ok(
    Math.abs(osOuterHorizontalGapDip) <= toleranceDip,
    `0-DIP collapse member outer width left horizontal gap (${osOuterHorizontalGapDip.toFixed(1)} DIP, expected 0 ± ${toleranceDip} DIP)`,
  );

  // 3. Member WEB AREA (AXWebArea / UIA Document) must sit at exact symmetric baselineRightWebInsetDip ± toleranceDip
  const osWebLeftInsetDip = (osMemberWebAreaBoundsCollapsed.x - osHostClientBoundsCollapsed.x) / osCoordScale;
  const osWebRightInsetDip =
    (osHostClientBoundsCollapsed.x +
      osHostClientBoundsCollapsed.width -
      (osMemberWebAreaBoundsCollapsed.x + osMemberWebAreaBoundsCollapsed.width)) /
    osCoordScale;
  assert.ok(
    Math.abs(osWebLeftInsetDip - baselineRightWebInsetDip) <= toleranceDip,
    `0-DIP collapse member web left inset ${osWebLeftInsetDip.toFixed(1)} DIP !== expected symmetric inset ${baselineRightWebInsetDip.toFixed(1)} ± ${toleranceDip} DIP`,
  );
  assert.ok(
    Math.abs(osWebRightInsetDip - baselineRightWebInsetDip) <= toleranceDip,
    `0-DIP collapse member web right inset ${osWebRightInsetDip.toFixed(1)} DIP !== expected symmetric inset ${baselineRightWebInsetDip.toFixed(1)} ± ${toleranceDip} DIP`,
  );

  // 4. Both CSS innerWidths must match hostClientWidthDip - 2 * baselineRightWebInsetDip ± toleranceDip and each other
  const expectedInnerWidthDip = hostClientWidthDip - 2 * baselineRightWebInsetDip;
  const memberCssDeltaDip = Math.abs(memberCollapsed.innerWidth - expectedInnerWidthDip);
  const hostCssDeltaDip = Math.abs(hostCollapsed.innerWidth - expectedInnerWidthDip);
  assert.ok(
    memberCssDeltaDip <= toleranceDip,
    `0-DIP collapse member innerWidth ${memberCollapsed.innerWidth} !== expected ${expectedInnerWidthDip.toFixed(1)} ± ${toleranceDip} DIP (hostClient=${hostClientWidthDip.toFixed(1)}, inset=${baselineRightWebInsetDip.toFixed(1)})`,
  );
  assert.ok(
    hostCssDeltaDip <= toleranceDip,
    `0-DIP collapse host innerWidth ${hostCollapsed.innerWidth} !== expected ${expectedInnerWidthDip.toFixed(1)} ± ${toleranceDip} DIP (hostClient=${hostClientWidthDip.toFixed(1)}, inset=${baselineRightWebInsetDip.toFixed(1)})`,
  );
  const collapsedDeltaW = Math.abs(hostCollapsed.innerWidth - memberCollapsed.innerWidth);
  const collapsedDeltaH = Math.abs(hostCollapsed.innerHeight - memberCollapsed.innerHeight);
  assert.ok(
    collapsedDeltaW <= toleranceDip && collapsedDeltaH <= toleranceDip,
    `Collapsed 0-DIP sidebar viewport mismatch (dW=${collapsedDeltaW}, dH=${collapsedDeltaH}): host=${JSON.stringify(hostCollapsed)} member=${JSON.stringify(memberCollapsed)}`,
  );

  return {
    memberGainDip,
    hostGainDip,
    baselineRightWebInsetDip: Number(baselineRightWebInsetDip.toFixed(2)),
    osMemberOuterWidthGainDip: Number(osMemberOuterWidthGainDip.toFixed(1)),
    osOuterLeftInsetDip: Number(osOuterLeftInsetDip.toFixed(1)),
    osOuterRightInsetDip: Number(osOuterRightInsetDip.toFixed(1)),
    osWebLeftInsetDip: Number(osWebLeftInsetDip.toFixed(1)),
    osWebRightInsetDip: Number(osWebRightInsetDip.toFixed(1)),
    collapsedDelta: { widthDeltaPx: collapsedDeltaW, heightDeltaPx: collapsedDeltaH },
  };
}

function sleep(ms) {
  return new Promise((r) => setTimeout(r, ms));
}

async function fetchJson(url, timeoutMs = 8000) {
  const res = await fetch(url, { signal: AbortSignal.timeout(timeoutMs) });
  if (!res.ok) throw new Error(`HTTP ${res.status} for ${url}`);
  return res.json();
}

// --- Native OS window inspection & persistent two-phase (PREP -> FIRE) AX/UIA switch driver ---

export const MAC_PROBE_HELPER_SRC = String.raw`
#import <ApplicationServices/ApplicationServices.h>
#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <math.h>
#import <unistd.h>

// Always box booleans as CFBoolean (@YES/@NO), never @(C_int_expr) which serializes as JSON 1/0.
static inline NSNumber *jsonBool(BOOL b) {
  return b ? @YES : @NO;
}

static NSString *copyAttrStr(AXUIElementRef el, CFStringRef attr) {
  CFTypeRef val = NULL;
  if (AXUIElementCopyAttributeValue(el, attr, &val) != kAXErrorSuccess || !val) return @"";
  NSString *out = @"";
  if (CFGetTypeID(val) == CFStringGetTypeID()) {
    out = [NSString stringWithString:(__bridge NSString *)val];
  }
  CFRelease(val);
  return out;
}

static BOOL copyAxRect(AXUIElementRef el, CGRect *outRect) {
  CFTypeRef posVal = NULL, sizeVal = NULL;
  CGPoint pt = CGPointZero;
  CGSize sz = CGSizeZero;
  BOOL ok = NO;
  if (AXUIElementCopyAttributeValue(el, kAXPositionAttribute, &posVal) == kAXErrorSuccess && posVal &&
      AXUIElementCopyAttributeValue(el, kAXSizeAttribute, &sizeVal) == kAXErrorSuccess && sizeVal) {
    if (CFGetTypeID(posVal) == AXValueGetTypeID() && CFGetTypeID(sizeVal) == AXValueGetTypeID()) {
      if (AXValueGetValue((AXValueRef)posVal, kAXValueTypeCGPoint, &pt) &&
          AXValueGetValue((AXValueRef)sizeVal, kAXValueTypeCGSize, &sz)) {
        *outRect = CGRectMake(pt.x, pt.y, sz.width, sz.height);
        ok = YES;
      }
    }
  }
  if (posVal) CFRelease(posVal);
  if (sizeVal) CFRelease(sizeVal);
  return ok;
}

static AXUIElementRef findByLabel(AXUIElementRef el, int depth, int *count, NSString *want) {
  if (!el || depth > 22 || *count > 5000) return NULL;
  (*count)++;
  NSString *role = copyAttrStr(el, kAXRoleAttribute);
  // Never allow web page DOM controls inside AXWebArea to hijack native GPU sidebar presses.
  if ([role isEqualToString:@"AXWebArea"]) return NULL;
  NSString *title = copyAttrStr(el, kAXTitleAttribute);
  NSString *desc = copyAttrStr(el, kAXDescriptionAttribute);
  if ([desc isEqualToString:want] || [title isEqualToString:want]) {
    CFRetain(el);
    return el;
  }
  CFTypeRef kids = NULL;
  if (AXUIElementCopyAttributeValue(el, kAXChildrenAttribute, &kids) == kAXErrorSuccess && kids) {
    if (CFGetTypeID(kids) == CFArrayGetTypeID()) {
      for (id item in (__bridge NSArray *)kids) {
        AXUIElementRef hit = findByLabel((__bridge AXUIElementRef)item, depth + 1, count, want);
        if (hit) {
          CFRelease(kids);
          return hit;
        }
      }
    }
    CFRelease(kids);
  }
  return NULL;
}

static AXUIElementRef findWebArea(AXUIElementRef el, int depth, int *count) {
  if (!el || depth > 22 || *count > 5000) return NULL;
  (*count)++;
  NSString *role = copyAttrStr(el, kAXRoleAttribute);
  if ([role isEqualToString:@"AXWebArea"]) {
    CGRect r = CGRectZero;
    if (copyAxRect(el, &r) && r.size.width > 100 && r.size.height > 100) {
      CFRetain(el);
      return el;
    }
  }
  CFTypeRef kids = NULL;
  if (AXUIElementCopyAttributeValue(el, kAXChildrenAttribute, &kids) == kAXErrorSuccess && kids) {
    if (CFGetTypeID(kids) == CFArrayGetTypeID()) {
      for (id item in (__bridge NSArray *)kids) {
        AXUIElementRef hit = findWebArea((__bridge AXUIElementRef)item, depth + 1, count);
        if (hit) {
          CFRelease(kids);
          return hit;
        }
      }
    }
    CFRelease(kids);
  }
  return NULL;
}

// Finds the UNIQUE AXWindow matching a specific CGWindow bounds rect (within 4pt).
// When 0-DIP sidebar collapse makes Host outer rect === Member outer rect, disambiguates via
// unique document title substring (e.g. "PROBE_MEMBER_B" vs "PROBE_HOST_A") on AXWindow or AXWebArea.
static BOOL axWindowMatchesTitle(AXUIElementRef win, AXUIElementRef webArea, NSString *wantTitleSub) {
  if (!wantTitleSub || wantTitleSub.length == 0) return YES;
  NSString *wt = copyAttrStr(win, kAXTitleAttribute);
  if ([wt containsString:wantTitleSub]) return YES;
  if (webArea) {
    NSString *wat = copyAttrStr(webArea, kAXTitleAttribute);
    if ([wat containsString:wantTitleSub]) return YES;
    NSString *wad = copyAttrStr(webArea, kAXDescriptionAttribute);
    if ([wad containsString:wantTitleSub]) return YES;
  }
  return NO;
}

static BOOL copyWebAreaForWindowRect(pid_t pid, CGRect targetWinRect, NSString *wantTitleSub, CGRect *outWebRect, int *outMatchCount) {
  AXUIElementRef app = AXUIElementCreateApplication(pid);
  AXUIElementSetAttributeValue(app, CFSTR("AXEnhancedUserInterface"), kCFBooleanTrue);
  int matches = 0;
  CGRect matchedWebRect = CGRectZero;
  BOOL matchedHasWeb = NO;
  CFTypeRef axWins = NULL;
  if (AXUIElementCopyAttributeValue(app, kAXWindowsAttribute, &axWins) == kAXErrorSuccess && axWins) {
    if (CFGetTypeID(axWins) == CFArrayGetTypeID()) {
      for (id w in (__bridge NSArray *)axWins) {
        AXUIElementRef axWin = (__bridge AXUIElementRef)w;
        CGRect wr = CGRectZero;
        if (!copyAxRect(axWin, &wr)) continue;
        if (fabs(wr.origin.x - targetWinRect.origin.x) > 4.0 ||
            fabs(wr.origin.y - targetWinRect.origin.y) > 4.0 ||
            fabs(wr.size.width - targetWinRect.size.width) > 4.0 ||
            fabs(wr.size.height - targetWinRect.size.height) > 4.0) {
          continue;
        }
        int c = 0;
        AXUIElementRef wa = findWebArea(axWin, 0, &c);
        BOOL titleOk = axWindowMatchesTitle(axWin, wa, wantTitleSub);
        if (titleOk) {
          matches++;
          if (matches == 1 && wa) {
            matchedHasWeb = copyAxRect(wa, &matchedWebRect);
          }
        }
        if (wa) CFRelease(wa);
      }
    }
    CFRelease(axWins);
  }
  CFRelease(app);
  if (outMatchCount) *outMatchCount = matches;
  if (matches == 1 && matchedHasWeb) {
    *outWebRect = matchedWebRect;
    return YES;
  }
  return NO;
}

static NSArray<NSDictionary *> *collectLayer0Windows(pid_t pid, CGWindowListOption opt, double minDim, BOOL *outEnumFailed) {
  CFArrayRef list = CGWindowListCopyWindowInfo(opt, kCGNullWindowID);
  if (!list) {
    if (outEnumFailed) *outEnumFailed = YES;
    return nil;
  }
  if (outEnumFailed) *outEnumFailed = NO;
  NSMutableArray<NSDictionary *> *wins = [NSMutableArray array];
  NSArray *arr = (__bridge_transfer NSArray *)list;
  for (NSUInteger idx = 0; idx < arr.count; idx++) {
    NSDictionary *info = arr[idx];
    if ([info[(id)kCGWindowOwnerPID] intValue] != pid) continue;
    if ([info[(id)kCGWindowLayer] intValue] != 0) continue;
    NSDictionary *b = info[(id)kCGWindowBounds];
    if (!b) continue;
    double w = [b[@"Width"] doubleValue];
    double h = [b[@"Height"] doubleValue];
    if (w < minDim || h < minDim) continue;
    [wins addObject:@{
      @"zIndex": @(idx),
      @"id": info[(id)kCGWindowNumber] ?: @(0),
      @"x": b[@"X"] ?: @(0),
      @"y": b[@"Y"] ?: @(0),
      @"width": @(w),
      @"height": @(h),
      @"area": @(w * h),
    }];
  }
  return wins;
}

// Pure destruction evaluator:
//   1. Checks host/member existence across ALL CGWindows of pid with ZERO layer/size/visibility filter
//      (shrinking to 99px, hiding, or moving to layer 1 still counts as alive).
//   2. Reports visibleWindowIds (all on-screen layer-0 windows > 1pt) using the EXACT SAME visible-window
//      predicate as baseline and member-active phases so stray visible windows after teardown are always caught.
static NSDictionary *evaluateDestroyedWindowList(NSArray *rawList, pid_t pid, long long wantHostId, long long wantMemberId) {
  if (!rawList) {
    return @{ @"enumFailed": @YES, @"reason": @"cgwindow_list_null" };
  }
  BOOL hostExists = NO;
  BOOL memberStillExists = NO;
  NSUInteger survivingLayer0Count = 0;
  NSMutableArray *allIds = [NSMutableArray array];
  NSMutableArray *visibleIds = [NSMutableArray array];
  for (NSDictionary *info in rawList) {
    if ([info[(id)kCGWindowOwnerPID] intValue] != pid) continue;
    long long wid = [info[(id)kCGWindowNumber] longLongValue];
    [allIds addObject:@(wid)];
    if (wid == wantHostId) hostExists = YES;
    if (wid == wantMemberId) memberStillExists = YES;
    if ([info[(id)kCGWindowLayer] intValue] == 0) {
      NSDictionary *b = info[(id)kCGWindowBounds];
      if (b) {
        double w = [b[@"Width"] doubleValue];
        double h = [b[@"Height"] doubleValue];
        if (w >= 100.0 && h >= 100.0) {
          survivingLayer0Count++;
        }
        if ([info[(id)kCGWindowIsOnscreen] boolValue] && w >= 2.0 && h >= 2.0) {
          [visibleIds addObject:@(wid)];
        }
      }
    }
  }
  return @{
    @"enumFailed": @NO,
    @"hostExists": jsonBool(hostExists),
    @"memberStillExists": jsonBool(memberStillExists),
    @"survivingWindowCount": @(survivingLayer0Count),
    @"visibleWindowIds": visibleIds,
    @"totalPidWindowCount": @(allIds.count),
    @"allWindowIds": allIds,
  };
}

static void emitJson(NSDictionary *dict) {
  NSData *json = [NSJSONSerialization dataWithJSONObject:dict options:0 error:nil];
  fwrite(json.bytes, 1, json.length, stdout);
  fputc('\n', stdout);
  fflush(stdout);
}

static int inspectBaseline(pid_t pid, NSString *wantHostTitle) {
  if (!AXIsProcessTrusted()) {
    fprintf(stderr, "AX_UNTRUSTED\n");
    return 4;
  }
  BOOL enumFailed = NO;
  // Require strictly 1 visible on-screen layer-0 window (>1pt) at baseline (no hidden-window exemption).
  NSArray<NSDictionary *> *onScreen = collectLayer0Windows(pid, kCGWindowListOptionOnScreenOnly, 2.0, &enumFailed);
  if (enumFailed || !onScreen || onScreen.count == 0) {
    emitJson(@{ @"found": @NO, @"reason": enumFailed ? @"cgwindow_list_null" : @"host_window_not_found" });
    return 0;
  }
  if (onScreen.count != 1) {
    emitJson(@{ @"found": @NO, @"reason": @"ambiguous_baseline_windows", @"onScreenWindowCount": @(onScreen.count) });
    return 0;
  }
  NSArray<NSDictionary *> *allWins = collectLayer0Windows(pid, kCGWindowListOptionAll, 100.0, &enumFailed);
  if (enumFailed || !allWins) {
    emitJson(@{ @"found": @NO, @"reason": @"cgwindow_list_null" });
    return 0;
  }
  NSDictionary *host = onScreen[0];
  CGRect hostRect = CGRectMake(
    [host[@"x"] doubleValue], [host[@"y"] doubleValue],
    [host[@"width"] doubleValue], [host[@"height"] doubleValue]
  );
  CGRect webRect = CGRectZero;
  int axMatches = 0;
  BOOL hasWebRect = copyWebAreaForWindowRect(pid, hostRect, wantHostTitle, &webRect, &axMatches);
  if (axMatches != 1) {
    emitJson(@{ @"found": @NO, @"reason": @"host_ax_window_mismatch", @"axMatchCount": @(axMatches) });
    return 0;
  }
  NSMutableArray *allIds = [NSMutableArray array];
  for (NSDictionary *w in allWins) [allIds addObject:w[@"id"]];
  NSMutableArray *visibleIds = [NSMutableArray array];
  for (NSDictionary *w in onScreen) [visibleIds addObject:w[@"id"]];
  NSDictionary *hb = @{ @"x": host[@"x"], @"y": host[@"y"], @"width": host[@"width"], @"height": host[@"height"] };
  NSMutableDictionary *out = [NSMutableDictionary dictionaryWithDictionary:@{
    @"found": @YES,
    @"hostWindowId": host[@"id"],
    @"hostBounds": hb,
    // Zan macOS window uses full-size-content-view borderless titlebar: outer frame == client frame.
    @"hostClientBounds": hb,
    @"visibleWindowIds": visibleIds,
    @"onScreenWindowCount": @(onScreen.count),
    @"allWindowCount": @(allWins.count),
    @"allWindowIds": allIds,
  }];
  if (hasWebRect) {
    out[@"hostWebAreaBounds"] = @{
      @"x": @(webRect.origin.x),
      @"y": @(webRect.origin.y),
      @"width": @(webRect.size.width),
      @"height": @(webRect.size.height),
    };
  }
  emitJson(out);
  return 0;
}

static int inspectWindows(pid_t pid, long long wantHostId, long long wantMemberId, NSSet<NSNumber *> *baselineIds, NSString *wantMemberTitle) {
  BOOL enumFailed = NO;
  // Audit ALL on-screen layer-0 windows (>1pt, no 100pt blind spot!) so narrow 99x820 stray windows are caught.
  NSArray<NSDictionary *> *wins = collectLayer0Windows(pid, kCGWindowListOptionOnScreenOnly, 2.0, &enumFailed);
  if (enumFailed) {
    emitJson(@{ @"found": @NO, @"reason": @"cgwindow_list_null" });
    return 0;
  }
  NSDictionary *host = nil;
  if (wantHostId > 0) {
    for (NSDictionary *w in wins) {
      if ([w[@"id"] longLongValue] == wantHostId) { host = w; break; }
    }
    if (!host) {
      emitJson(@{ @"found": @NO, @"reason": @"expected_host_window_not_found", @"expectedHostWindowId": @(wantHostId) });
      return 0;
    }
  } else {
    if (!wins || wins.count == 0) {
      emitJson(@{ @"found": @NO, @"reason": @"host_window_not_found" });
      return 0;
    }
    host = wins[0];
    for (NSDictionary *w in wins) {
      if ([w[@"area"] doubleValue] > [host[@"area"] doubleValue]) host = w;
    }
  }
  double hx = [host[@"x"] doubleValue];
  double hy = [host[@"y"] doubleValue];
  double hw = [host[@"width"] doubleValue];
  double hh = [host[@"height"] doubleValue];
  NSUInteger hostZ = [host[@"zIndex"] unsignedIntegerValue];
  long long hostId = [host[@"id"] longLongValue];

  NSDictionary *member = nil;
  if (wantMemberId > 0) {
    for (NSDictionary *w in wins) {
      if ([w[@"id"] longLongValue] == wantMemberId) { member = w; break; }
    }
  } else {
    NSMutableArray<NSDictionary *> *candidates = [NSMutableArray array];
    for (NSDictionary *w in wins) {
      long long wid = [w[@"id"] longLongValue];
      if (wid == hostId) continue;
      if (baselineIds && [baselineIds containsObject:@(wid)]) continue;
      double mx = [w[@"x"] doubleValue];
      double my = [w[@"y"] doubleValue];
      double mw = [w[@"width"] doubleValue];
      double mh = [w[@"height"] doubleValue];
      BOOL inside = (mx >= hx - 4.0) && (my >= hy - 4.0) &&
                    (mx + mw <= hx + hw + 4.0) && (my + mh <= hy + hh + 4.0);
      if (inside) [candidates addObject:w];
    }
    if (candidates.count > 1) {
      emitJson(@{ @"found": @NO, @"reason": @"ambiguous_member_window", @"candidateCount": @(candidates.count) });
      return 0;
    }
    if (candidates.count == 1) member = candidates[0];
  }
  if (!member) {
    emitJson(@{
      @"found": @NO,
      @"reason": @"member_window_not_found",
      @"hostWindowId": @(hostId),
      @"hostBounds": @{ @"x": @(hx), @"y": @(hy), @"width": @(hw), @"height": @(hh) },
      @"windowCount": @(wins.count),
    });
    return 0;
  }
  long long memberId = [member[@"id"] longLongValue];
  // Strict visible-window audit: report EVERY visible on-screen layer-0 window (>1pt) for shared set comparison.
  NSMutableArray *visibleIds = [NSMutableArray array];
  NSMutableArray *extraIds = [NSMutableArray array];
  for (NSDictionary *w in wins) {
    long long wid = [w[@"id"] longLongValue];
    [visibleIds addObject:@(wid)];
    if (wid == hostId || wid == memberId) continue;
    [extraIds addObject:@(wid)];
  }
  double mx = [member[@"x"] doubleValue];
  double my = [member[@"y"] doubleValue];
  double mw = [member[@"width"] doubleValue];
  double mh = [member[@"height"] doubleValue];
  BOOL insideHost = (mx >= hx - 4.0) && (my >= hy - 4.0) &&
                    (mx + mw <= hx + hw + 4.0) && (my + mh <= hy + hh + 4.0);
  BOOL orderedAbove = ([member[@"zIndex"] unsignedIntegerValue] < hostZ);
  CGRect memberWebRect = CGRectZero;
  int memberAxMatches = 0;
  BOOL hasMemberWeb = copyWebAreaForWindowRect(pid, CGRectMake(mx, my, mw, mh), wantMemberTitle, &memberWebRect, &memberAxMatches);
  NSDictionary *hb = @{ @"x": @(hx), @"y": @(hy), @"width": @(hw), @"height": @(hh) };
  NSMutableDictionary *out = [NSMutableDictionary dictionaryWithDictionary:@{
    @"found": @YES,
    @"hostWindowId": @(hostId),
    @"memberWindowId": @(memberId),
    @"insideHost": jsonBool(insideHost),
    @"orderedAboveHost": jsonBool(orderedAbove),
    @"attachedToHost": jsonBool(insideHost && orderedAbove),
    @"visibleWindowIds": visibleIds,
    @"unexpectedExtraWindowCount": @(extraIds.count),
    @"extraWindowIds": extraIds,
    @"hostBounds": hb,
    @"hostClientBounds": hb,
    @"memberBounds": @{ @"x": @(mx), @"y": @(my), @"width": @(mw), @"height": @(mh) },
    @"windowCount": @(wins.count),
  }];
  if (hasMemberWeb) {
    out[@"memberWebAreaBounds"] = @{
      @"x": @(memberWebRect.origin.x),
      @"y": @(memberWebRect.origin.y),
      @"width": @(memberWebRect.size.width),
      @"height": @(memberWebRect.size.height),
    };
  }
  emitJson(out);
  return 0;
}

static int checkDestroyed(pid_t pid, long long wantHostId, long long wantMemberId) {
  CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionAll, kCGNullWindowID);
  NSArray *arr = list ? (__bridge_transfer NSArray *)list : nil;
  emitJson(evaluateDestroyedWindowList(arr, pid, wantHostId, wantMemberId));
  return list ? 0 : 1;
}

static int runInteractive(pid_t pid, NSString *anchorLabel, NSString *labelA, NSString *labelB) {
  if (!AXIsProcessTrusted()) {
    fprintf(stderr, "AX_UNTRUSTED\n");
    return 4;
  }
  AXUIElementRef app = AXUIElementCreateApplication(pid);
  AXUIElementSetAttributeValue(app, CFSTR("AXEnhancedUserInterface"), kCFBooleanTrue);

  // Bind strictly to the SINGLE host window containing the always-mounted native sidebar anchor ("Address Bar").
  AXUIElementRef hostWin = NULL;
  int matchedWindows = 0;
  CFTypeRef wins = NULL;
  if (AXUIElementCopyAttributeValue(app, kAXWindowsAttribute, &wins) == kAXErrorSuccess && wins) {
    if (CFGetTypeID(wins) == CFArrayGetTypeID()) {
      for (id w in (__bridge NSArray *)wins) {
        int c = 0;
        AXUIElementRef anc = findByLabel((__bridge AXUIElementRef)w, 0, &c, anchorLabel);
        if (anc) {
          CFRelease(anc);
          matchedWindows++;
          if (matchedWindows == 1) {
            hostWin = (__bridge AXUIElementRef)w;
            CFRetain(hostWin);
          }
        }
      }
    }
    CFRelease(wins);
  }
  if (matchedWindows != 1 || !hostWin) {
    fprintf(stderr, "HOST_WINDOW_MISMATCH:%d\n", matchedWindows);
    if (hostWin) CFRelease(hostWin);
    CFRelease(app);
    return matchedWindows > 1 ? 6 : 5;
  }
  printf("READY\n");
  fflush(stdout);
  AXUIElementRef prepared = NULL;
  char buf[64];
  while (fgets(buf, sizeof(buf), stdin)) {
    if (buf[0] == 'Q') break;
    if (strncmp(buf, "PREP ", 5) == 0) {
      if (prepared) { CFRelease(prepared); prepared = NULL; }
      NSString *want = (buf[5] == 'A') ? labelA : (buf[5] == 'B' ? labelB : nil);
      if (!want) { printf("ERR:bad_cmd\n"); fflush(stdout); continue; }
      // Poll outside the switch timer until the target inactive Space button mounts.
      for (int attempt = 0; attempt < 100 && !prepared; attempt++) {
        int count = 0;
        prepared = findByLabel(hostWin, 0, &count, want);
        if (!prepared) usleep(20000);
      }
      if (!prepared) printf("ERR:missing_button\n");
      else printf("PREPARED\n");
      fflush(stdout);
      continue;
    }
    if (strncmp(buf, "FIRE", 4) == 0) {
      if (!prepared) { printf("ERR:not_prepared\n"); fflush(stdout); continue; }
      AXError err = AXUIElementPerformAction(prepared, kAXPressAction);
      CFRelease(prepared);
      prepared = NULL;
      if (err == kAXErrorSuccess) printf("OK\n");
      else printf("ERR:%d\n", (int)err);
      fflush(stdout);
      continue;
    }
    printf("ERR:bad_cmd\n");
    fflush(stdout);
  }
  if (prepared) CFRelease(prepared);
  CFRelease(hostWin);
  CFRelease(app);
  return 0;
}

#ifndef ZAN_MAC_HELPER_NO_MAIN
int main(int argc, const char **argv) {
  @autoreleasepool {
    if (argc < 3) return 2;
    NSString *mode = [NSString stringWithUTF8String:argv[1]];
    pid_t pid = (pid_t)atoi(argv[2]);
    if ([mode isEqualToString:@"baseline"]) {
      NSString *wantTitle = argc >= 4 ? [NSString stringWithUTF8String:argv[3]] : @"";
      return inspectBaseline(pid, wantTitle);
    }
    if ([mode isEqualToString:@"inspect"]) {
      long long wh = argc >= 4 ? atoll(argv[3]) : 0;
      long long wm = argc >= 5 ? atoll(argv[4]) : 0;
      NSMutableSet<NSNumber *> *baseIds = nil;
      if (argc >= 6 && argv[5][0] != '\0') {
        baseIds = [NSMutableSet set];
        NSString *csv = [NSString stringWithUTF8String:argv[5]];
        for (NSString *part in [csv componentsSeparatedByString:@","]) {
          long long v = [part longLongValue];
          if (v > 0) [baseIds addObject:@(v)];
        }
      }
      NSString *wantTitle = argc >= 7 ? [NSString stringWithUTF8String:argv[6]] : @"";
      return inspectWindows(pid, wh, wm, baseIds, wantTitle);
    }
    if ([mode isEqualToString:@"destroyed"] && argc >= 5) {
      return checkDestroyed(pid, atoll(argv[3]), atoll(argv[4]));
    }
    if ([mode isEqualToString:@"interactive"] && argc >= 6) {
      return runInteractive(
        pid,
        [NSString stringWithUTF8String:argv[3]],
        [NSString stringWithUTF8String:argv[4]],
        [NSString stringWithUTF8String:argv[5]]
      );
    }
    return 2;
  }
}
#endif
`;

let cachedMacProbeHelper = "";
let cachedMacProbeTmpDir = "";

export function ensureMacProbeHelper() {
  if (cachedMacProbeHelper && fs.existsSync(cachedMacProbeHelper)) return cachedMacProbeHelper;
  cachedMacProbeTmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-wg-probe-helper-"));
  const srcPath = path.join(cachedMacProbeTmpDir, "wg_helper.m");
  const binPath = path.join(cachedMacProbeTmpDir, "wg_helper");
  fs.writeFileSync(srcPath, MAC_PROBE_HELPER_SRC);
  execFileSync(
    "clang",
    [
      "-O2",
      "-Wall",
      "-Wextra",
      "-Werror",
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
  cachedMacProbeHelper = binPath;
  process.once("exit", () => {
    try {
      fs.rmSync(cachedMacProbeTmpDir, { recursive: true, force: true });
    } catch {}
  });
  return cachedMacProbeHelper;
}

const WIN_INSPECT_CS = `
using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Text;
public static class ZanWinInspect {
  public delegate bool EnumWindowsProc(IntPtr hwnd, IntPtr lParam);
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
  [DllImport("user32.dll")] public static extern bool EnumWindows(EnumWindowsProc cb, IntPtr lParam);
  [DllImport("user32.dll")] public static extern bool EnumChildWindows(IntPtr parent, EnumWindowsProc cb, IntPtr lParam);
  [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
  [DllImport("user32.dll")] public static extern bool IsWindow(IntPtr hwnd);
  [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr hwnd);
  [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr hwnd, out RECT rect);
  [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr hwnd, out RECT rect);
  [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr hwnd, ref POINT pt);
  [DllImport("user32.dll")] public static extern bool SetProcessDpiAwarenessContext(IntPtr dpiContext);
  [DllImport("user32.dll")] public static extern IntPtr SetThreadDpiAwarenessContext(IntPtr dpiContext);
  [DllImport("user32.dll")] public static extern IntPtr GetThreadDpiAwarenessContext();
  [DllImport("user32.dll")] public static extern int GetAwarenessFromDpiAwarenessContext(IntPtr dpiContext);
  [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr hwnd);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern int GetClassName(IntPtr hwnd, StringBuilder sb, int cap);
  [DllImport("user32.dll")] public static extern IntPtr GetAncestor(IntPtr hwnd, uint flags);
  [DllImport("user32.dll", EntryPoint="GetWindowLongPtrW")] public static extern IntPtr GetWindowLongPtr64(IntPtr hwnd, int idx);
  [DllImport("user32.dll", EntryPoint="GetWindowLongW")] public static extern IntPtr GetWindowLong32(IntPtr hwnd, int idx);

  public static bool EnsurePerMonitorDpi() {
    // Call BOTH process and thread APIs: powershell.exe's manifest may lock process awareness to System-Aware,
    // while SetThreadDpiAwarenessContext(PER_MONITOR_AWARE_V2 = -4) still switches this sampler thread to physical coords.
    try { SetProcessDpiAwarenessContext(new IntPtr(-4)); } catch {}
    try { SetThreadDpiAwarenessContext(new IntPtr(-4)); } catch {}
    try { return GetAwarenessFromDpiAwarenessContext(GetThreadDpiAwarenessContext()) == 2; } catch { return false; }
  }
  public static bool GetClientScreenRect(IntPtr hwnd, out RECT outRect) {
    outRect = new RECT();
    RECT cr;
    if (!GetClientRect(hwnd, out cr)) return false;
    POINT tl = new POINT { X = cr.Left, Y = cr.Top };
    POINT br = new POINT { X = cr.Right, Y = cr.Bottom };
    if (!ClientToScreen(hwnd, ref tl) || !ClientToScreen(hwnd, ref br)) return false;
    outRect = new RECT { Left = tl.X, Top = tl.Y, Right = br.X, Bottom = br.Y };
    return true;
  }
  public static long GetStyle(IntPtr hwnd) {
    return IntPtr.Size == 8 ? GetWindowLongPtr64(hwnd, -16).ToInt64() : GetWindowLong32(hwnd, -16).ToInt64();
  }
  public static string ClassOf(IntPtr hwnd) {
    var sb = new StringBuilder(256);
    GetClassName(hwnd, sb, sb.Capacity);
    return sb.ToString();
  }
  static List<IntPtr> AllTopChrome(uint targetPid, bool visibleOnly) {
    var list = new List<IntPtr>();
    EnumWindows((h, _) => {
      uint p; GetWindowThreadProcessId(h, out p);
      if (p == targetPid && ClassOf(h) == "Chrome_WidgetWin_1") {
        if (!visibleOnly || IsWindowVisible(h)) {
          RECT r;
          // No 200px blind spot: audit every visible Chrome_WidgetWin_1 > 1x1 physical px.
          if (!visibleOnly || (GetWindowRect(h, out r) && (r.Right - r.Left) > 1 && (r.Bottom - r.Top) > 1)) {
            list.Add(h);
          }
        }
      }
      return true;
    }, IntPtr.Zero);
    return list;
  }
  static string RectJson(RECT r) {
    return string.Format("{{\\"x\\":{0},\\"y\\":{1},\\"width\\":{2},\\"height\\":{3}}}", r.Left, r.Top, r.Right - r.Left, r.Bottom - r.Top);
  }
  static string HwndListJson(List<IntPtr> list) {
    var parts = new List<string>();
    foreach (var h in list) parts.Add(string.Format("\\"0x{0:x}\\"", h.ToInt64()));
    return "[" + string.Join(",", parts) + "]";
  }
  static List<IntPtr> CollectVisibleBrowserHwnds(uint targetPid, IntPtr host) {
    var seen = new HashSet<long>();
    var res = new List<IntPtr>();
    foreach (var h in AllTopChrome(targetPid, true)) {
      if (seen.Add(h.ToInt64())) res.Add(h);
    }
    if (host != IntPtr.Zero && IsWindow(host)) {
      EnumChildWindows(host, (c, _) => {
        uint p; GetWindowThreadProcessId(c, out p);
        if (p == targetPid && IsWindowVisible(c) && ClassOf(c) == "Chrome_WidgetWin_1") {
          RECT cr;
          if (GetWindowRect(c, out cr) && (cr.Right - cr.Left) > 1 && (cr.Bottom - cr.Top) > 1) {
            if (seen.Add(c.ToInt64())) res.Add(c);
          }
        }
        return true;
      }, IntPtr.Zero);
    }
    return res;
  }
  public static string Baseline(uint targetPid) {
    bool dpiOk = EnsurePerMonitorDpi();
    var topWins = AllTopChrome(targetPid, true);
    if (topWins.Count == 0) return "{\\"found\\":false,\\"reason\\":\\"host_window_not_found\\"}";
    if (topWins.Count != 1) return string.Format("{{\\"found\\":false,\\"reason\\":\\"ambiguous_baseline_windows\\",\\"visibleTopWindowCount\\":{0}}}", topWins.Count);
    IntPtr host = topWins[0];
    RECT hr, hcr;
    if (!GetWindowRect(host, out hr) || !GetClientScreenRect(host, out hcr)) {
      return "{\\"found\\":false,\\"reason\\":\\"host_rect_failed\\"}";
    }
    uint hostDpi = GetDpiForWindow(host);
    int childChromeCount = 0;
    EnumChildWindows(host, (c, _) => {
      uint p; GetWindowThreadProcessId(c, out p);
      if (p == targetPid && ClassOf(c) == "Chrome_WidgetWin_1") childChromeCount++;
      return true;
    }, IntPtr.Zero);
    var allTop = AllTopChrome(targetPid, false);
    var visibleIds = CollectVisibleBrowserHwnds(targetPid, host);
    return string.Format(
      "{{\\"found\\":true,\\"dpiAwarenessVerified\\":{0},\\"hostDpi\\":{1},\\"hostHwnd\\":\\"0x{2:x}\\",\\"hostHwndDec\\":{2},\\"hostBounds\\":{3},\\"hostClientBounds\\":{4},\\"visibleWindowIds\\":{5},\\"visibleTopWindowCount\\":{6},\\"allTopWindowCount\\":{7},\\"childChromeCount\\":{8},\\"allWindowCount\\":{9}}}",
      dpiOk ? "true" : "false", hostDpi, host.ToInt64(), RectJson(hr), RectJson(hcr), HwndListJson(visibleIds), topWins.Count, allTop.Count, childChromeCount, allTop.Count + childChromeCount
    );
  }
  public static string Inspect(uint targetPid, long wantHostDec, long wantMemberDec) {
    bool dpiOk = EnsurePerMonitorDpi();
    IntPtr host = wantHostDec > 0 ? new IntPtr(wantHostDec) : IntPtr.Zero;
    RECT hr = new RECT(), hcr = new RECT();
    if (host != IntPtr.Zero) {
      uint hp = 0;
      if (!IsWindow(host) || GetWindowThreadProcessId(host, out hp) == 0 || hp != targetPid || !IsWindowVisible(host) || !GetWindowRect(host, out hr) || !GetClientScreenRect(host, out hcr)) {
        return "{\\"found\\":false,\\"reason\\":\\"expected_host_window_not_found\\"}";
      }
    } else {
      var topWins = AllTopChrome(targetPid, true);
      if (topWins.Count != 1) return "{\\"found\\":false,\\"reason\\":\\"ambiguous_host_window\\"}";
      host = topWins[0];
      if (!GetWindowRect(host, out hr) || !GetClientScreenRect(host, out hcr)) return "{\\"found\\":false,\\"reason\\":\\"host_rect_failed\\"}";
    }
    IntPtr member = IntPtr.Zero;
    RECT mr = new RECT();
    long memberStyle = 0;
    IntPtr gaParent = IntPtr.Zero;
    const long WS_CHILD = 0x40000000L;
    if (wantMemberDec > 0) {
      IntPtr cand = new IntPtr(wantMemberDec);
      uint mp = 0;
      if (IsWindow(cand) && GetWindowThreadProcessId(cand, out mp) != 0 && mp == targetPid && IsWindowVisible(cand) && GetWindowRect(cand, out mr)) {
        member = cand;
        memberStyle = GetStyle(cand);
        gaParent = GetAncestor(cand, 1);
      }
    } else {
      var cands = new List<IntPtr>();
      EnumChildWindows(host, (c, _) => {
        uint p; GetWindowThreadProcessId(c, out p);
        if (p != targetPid || !IsWindowVisible(c)) return true;
        if (ClassOf(c) != "Chrome_WidgetWin_1") return true;
        long st = GetStyle(c);
        IntPtr par = GetAncestor(c, 1);
        RECT cr;
        if (!GetWindowRect(c, out cr)) return true;
        if ((cr.Right - cr.Left) < 200 || (cr.Bottom - cr.Top) < 200) return true;
        if ((st & WS_CHILD) != 0 && par == host) cands.Add(c);
        return true;
      }, IntPtr.Zero);
      if (cands.Count > 1) {
        return string.Format("{{\\"found\\":false,\\"reason\\":\\"ambiguous_member_window\\",\\"candidateCount\\":{0}}}", cands.Count);
      }
      if (cands.Count == 1) {
        member = cands[0];
        GetWindowRect(member, out mr);
        memberStyle = GetStyle(member);
        gaParent = GetAncestor(member, 1);
      }
    }
    if (member == IntPtr.Zero) {
      return string.Format("{{\\"found\\":false,\\"reason\\":\\"member_window_not_found\\",\\"hostHwnd\\":\\"0x{0:x}\\",\\"hostHwndDec\\":{0},\\"hostBounds\\":{1}}}", host.ToInt64(), RectJson(hr));
    }
    uint hostDpi = GetDpiForWindow(host);
    uint memberDpi = GetDpiForWindow(member);
    var visibleIds = CollectVisibleBrowserHwnds(targetPid, host);
    return string.Format(
      "{{\\"found\\":true,\\"dpiAwarenessVerified\\":{0},\\"hostDpi\\":{1},\\"memberDpi\\":{2},\\"hostHwnd\\":\\"0x{3:x}\\",\\"hostHwndDec\\":{3},\\"memberHwnd\\":\\"0x{4:x}\\",\\"memberHwndDec\\":{4},\\"gaParentHwnd\\":\\"0x{5:x}\\",\\"hasWsChild\\":{6},\\"visibleWindowIds\\":{7},\\"hostBounds\\":{8},\\"hostClientBounds\\":{9},\\"memberBounds\\":{10}}}",
      dpiOk ? "true" : "false", hostDpi, memberDpi, host.ToInt64(), member.ToInt64(), gaParent.ToInt64(), ((memberStyle & WS_CHILD) != 0) ? "true" : "false", HwndListJson(visibleIds), RectJson(hr), RectJson(hcr), RectJson(mr)
    );
  }
  public static string CheckDestroyed(uint targetPid, long wantHostDec, long wantMemberDec) {
    EnsurePerMonitorDpi();
    IntPtr host = new IntPtr(wantHostDec);
    IntPtr member = new IntPtr(wantMemberDec);
    uint hp = 0;
    bool hostExists = IsWindow(host) && GetWindowThreadProcessId(host, out hp) != 0 && hp == targetPid;
    // IsWindow + PID check detects HWND survival regardless of visibility, size, position, or reparenting.
    uint mp = 0;
    bool memberStillExists = IsWindow(member) && GetWindowThreadProcessId(member, out mp) != 0 && mp == targetPid;
    int childChromeCount = 0;
    if (hostExists) {
      EnumChildWindows(host, (c, _) => {
        uint p; GetWindowThreadProcessId(c, out p);
        if (p == targetPid && ClassOf(c) == "Chrome_WidgetWin_1") childChromeCount++;
        return true;
      }, IntPtr.Zero);
    }
    var allTop = AllTopChrome(targetPid, false);
    var visibleIds = CollectVisibleBrowserHwnds(targetPid, hostExists ? host : IntPtr.Zero);
    return string.Format(
      "{{\\"enumFailed\\":false,\\"hostExists\\":{0},\\"memberStillExists\\":{1},\\"survivingWindowCount\\":{2},\\"childChromeCount\\":{3},\\"visibleWindowIds\\":{4}}}",
      hostExists ? "true" : "false", memberStillExists ? "true" : "false", allTop.Count + childChromeCount, childChromeCount, HwndListJson(visibleIds)
    );
  }
}
`;

function inspectBaselineOsWindows(pid, { hostTitleSub = "PROBE_HOST_A" } = {}) {
  if (process.platform === "darwin") {
    const bin = ensureMacProbeHelper();
    const out = execFileSync(bin, ["baseline", String(pid), hostTitleSub || ""], { encoding: "utf8", timeout: 15000 }).trim();
    return JSON.parse(out);
  }
  if (process.platform === "win32") {
    const ps = `
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
Add-Type @"
${WIN_INSPECT_CS}
"@
$baseJson = [ZanWinInspect]::Baseline([uint32]${Number(pid)})
$obj = $baseJson | ConvertFrom-Json
if ($obj.found) {
  $win = [System.Windows.Automation.AutomationElement]::FromHandle([IntPtr][int64]$obj.hostHwndDec)
  $docCond = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Document)
  $doc = $win.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $docCond)
  if ($null -ne $doc) {
    $r = $doc.Current.BoundingRectangle
    if (-not $r.IsEmpty -and $r.Width -gt 100 -and $r.Height -gt 100) {
      $obj | Add-Member -NotePropertyName hostWebAreaBounds -NotePropertyValue @{ x = [int][Math]::Round($r.X); y = [int][Math]::Round($r.Y); width = [int][Math]::Round($r.Width); height = [int][Math]::Round($r.Height) }
    }
  }
}
$obj | ConvertTo-Json -Compress -Depth 4
`;
    const out = execFileSync("powershell", ["-NoProfile", "-Command", ps], { encoding: "utf8", timeout: 15000 }).trim();
    return JSON.parse(out);
  }
  throw new Error(`Unsupported OS for baseline window inspection: ${process.platform}`);
}

function inspectOsWindows(
  pid,
  { expectedHostId = 0, expectedMemberId = 0, baselineWindowIds = [], memberTitleSub = "PROBE_MEMBER_B" } = {},
) {
  if (process.platform === "darwin") {
    const bin = ensureMacProbeHelper();
    const baseCsv = Array.isArray(baselineWindowIds) && baselineWindowIds.length > 0 ? baselineWindowIds.join(",") : "";
    const args = [
      "inspect",
      String(pid),
      String(expectedHostId || 0),
      String(expectedMemberId || 0),
      baseCsv,
      memberTitleSub || "",
    ];
    const out = execFileSync(bin, args, { encoding: "utf8", timeout: 15000 }).trim();
    return JSON.parse(out);
  }
  if (process.platform === "win32") {
    const ps = `
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
Add-Type @"
${WIN_INSPECT_CS}
"@
$inspJson = [ZanWinInspect]::Inspect([uint32]${Number(pid)}, [int64]${Number(expectedHostId || 0)}, [int64]${Number(expectedMemberId || 0)})
$obj = $inspJson | ConvertFrom-Json
if ($obj.found) {
  $mwin = [System.Windows.Automation.AutomationElement]::FromHandle([IntPtr][int64]$obj.memberHwndDec)
  $docCond = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ControlTypeProperty, [System.Windows.Automation.ControlType]::Document)
  $mdoc = $mwin.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $docCond)
  if ($null -ne $mdoc) {
    $r = $mdoc.Current.BoundingRectangle
    if (-not $r.IsEmpty -and $r.Width -gt 100 -and $r.Height -gt 100) {
      $obj | Add-Member -NotePropertyName memberWebAreaBounds -NotePropertyValue @{ x = [int][Math]::Round($r.X); y = [int][Math]::Round($r.Y); width = [int][Math]::Round($r.Width); height = [int][Math]::Round($r.Height) }
    }
  }
}
$obj | ConvertTo-Json -Compress -Depth 4
`;
    const out = execFileSync("powershell", ["-NoProfile", "-Command", ps], { encoding: "utf8", timeout: 15000 }).trim();
    return JSON.parse(out);
  }
  throw new Error(`Unsupported OS for window inspection: ${process.platform}`);
}

function inspectOsWindowDestroyed(pid, { expectedHostId, expectedMemberId }) {
  if (process.platform === "darwin") {
    const bin = ensureMacProbeHelper();
    const out = execFileSync(
      bin,
      ["destroyed", String(pid), String(expectedHostId), String(expectedMemberId)],
      { encoding: "utf8", timeout: 15000 },
    ).trim();
    return JSON.parse(out);
  }
  if (process.platform === "win32") {
    const ps = `
Add-Type @"
${WIN_INSPECT_CS}
"@
[ZanWinInspect]::CheckDestroyed([uint32]${Number(pid)}, [int64]${Number(expectedHostId)}, [int64]${Number(expectedMemberId)})
`;
    const out = execFileSync("powershell", ["-NoProfile", "-Command", ps], { encoding: "utf8", timeout: 15000 }).trim();
    return JSON.parse(out);
  }
  throw new Error(`Unsupported OS for window destruction check: ${process.platform}`);
}

/**
 * Production IPC client for the persistent two-phase (`PREP <slot>` outside timer -> `FIRE` inside timer)
 * window-scoped AX/UIA switch driver.
 */
export async function createSwitchDriverClient(child, { readyTimeoutMs = 15000 } = {}) {
  let stderrTail = "";
  let closed = false;
  let exitErr = null;
  child.stderr?.on("data", (d) => {
    stderrTail = (stderrTail + d.toString()).slice(-2000);
  });
  const rl = readline.createInterface({ input: child.stdout });
  const pendingLines = [];
  const waiters = [];

  const cleanupChild = () => {
    if (closed) return;
    closed = true;
    try {
      child.stdin?.end();
    } catch {}
    try {
      rl.close();
    } catch {}
    if (child.exitCode === null && !child.killed) {
      try {
        child.kill("SIGKILL");
      } catch {}
    }
  };

  const failWaiters = (err) => {
    if (!exitErr) exitErr = err;
    while (waiters.length > 0) {
      const w = waiters.shift();
      clearTimeout(w.timer);
      w.reject(err);
    }
  };

  child.once("error", (err) => {
    failWaiters(new Error(`Switch driver process error: ${err.message} (stderr=${stderrTail})`));
    cleanupChild();
  });
  child.once("exit", (code, signal) => {
    failWaiters(
      new Error(`Switch driver exited unexpectedly (code=${code}, signal=${signal}, stderr=${stderrTail})`),
    );
  });
  // Handle async EPIPE / pipe errors on child.stdin so broken pipes never surface as uncaught Socket exceptions
  // that would bypass outer finally cleanup.
  child.stdin?.on("error", (err) => {
    failWaiters(new Error(`Switch driver stdin error: ${err.message} (stderr=${stderrTail})`));
    cleanupChild();
  });

  rl.on("line", (line) => {
    if (waiters.length > 0) {
      const w = waiters.shift();
      clearTimeout(w.timer);
      w.resolve(line);
    } else {
      pendingLines.push(line);
    }
  });

  function writeLine(text) {
    if (exitErr) return Promise.reject(exitErr);
    if (closed || !child.stdin || child.stdin.destroyed || !child.stdin.writable) {
      const err = new Error(`Switch driver stdin is closed (stderr=${stderrTail})`);
      failWaiters(err);
      cleanupChild();
      return Promise.reject(err);
    }
    return new Promise((resolve, reject) => {
      try {
        child.stdin.write(text, (err) => {
          if (err) {
            const wrapped = new Error(`Switch driver stdin write failed: ${err.message} (stderr=${stderrTail})`);
            failWaiters(wrapped);
            cleanupChild();
            reject(wrapped);
          } else {
            resolve();
          }
        });
      } catch (err) {
        const wrapped = new Error(`Switch driver stdin write threw: ${err.message} (stderr=${stderrTail})`);
        failWaiters(wrapped);
        cleanupChild();
        reject(wrapped);
      }
    });
  }

  function nextLine(timeoutMs = 15000) {
    if (pendingLines.length > 0) return Promise.resolve(pendingLines.shift());
    if (exitErr) return Promise.reject(exitErr);
    return new Promise((resolve, reject) => {
      const waiter = { resolve, reject, timer: null };
      waiter.timer = setTimeout(() => {
        const idx = waiters.indexOf(waiter);
        if (idx >= 0) waiters.splice(idx, 1);
        reject(new Error(`Switch driver timed out after ${timeoutMs}ms (stderr=${stderrTail})`));
      }, timeoutMs);
      waiters.push(waiter);
    });
  }

  let ready;
  try {
    ready = await nextLine(readyTimeoutMs);
  } catch (err) {
    cleanupChild();
    throw err;
  }
  if (ready !== "READY") {
    cleanupChild();
    throw new Error(`Switch driver failed to initialize: ${ready} (stderr=${stderrTail})`);
  }
  return {
    async prepare(slot) {
      const [, reply] = await Promise.all([writeLine(`PREP ${slot}\n`), nextLine(10000)]);
      if (reply !== "PREPARED") {
        throw new Error(`Switch driver prepare(${slot}) failed: ${reply}`);
      }
    },
    async fire() {
      const [, reply] = await Promise.all([writeLine("FIRE\n"), nextLine(10000)]);
      if (reply !== "OK") {
        throw new Error(`Switch driver fire() failed: ${reply}`);
      }
    },
    close() {
      if (!closed && child.stdin && !child.stdin.destroyed && child.stdin.writable) {
        try {
          child.stdin.write("Q\n", () => {});
        } catch {}
      }
      cleanupChild();
    },
  };
}

async function startPersistentSwitchDriver(pid, labelA, labelB, { hostHwndDec = 0 } = {}) {
  let child;
  if (process.platform === "darwin") {
    const bin = ensureMacProbeHelper();
    child = spawn(bin, ["interactive", String(pid), "Address Bar", labelA, labelB], { stdio: ["pipe", "pipe", "pipe"] });
  } else if (process.platform === "win32") {
    const ps = `
Add-Type -AssemblyName UIAutomationClient
Add-Type -AssemblyName UIAutomationTypes
$root = [System.Windows.Automation.AutomationElement]::RootElement
$pidCond = New-Object System.Windows.Automation.PropertyCondition([System.Windows.Automation.AutomationElement]::ProcessIdProperty, [int]${Number(pid)})
$rawWins = @($root.FindAll([System.Windows.Automation.TreeScope]::Children, $pidCond))
$wantHwnd = if ($env:ZAN_HOST_HWND) { [int64]$env:ZAN_HOST_HWND } else { 0 }
$wins = if ($wantHwnd -gt 0) {
  @($rawWins | Where-Object { [int64]$_.Current.NativeWindowHandle -eq $wantHwnd })
} else {
  $rawWins
}
if ($wins.Count -ne 1) { [Console]::Error.WriteLine("HOST_WINDOW_MISMATCH:" + $wins.Count); exit 5 }
$targetWin = $wins[0]
function Find-NativeInvoke($node, $targetName, $depth) {
  if ($null -eq $node -or $depth -gt 22) { return $null }
  if ($node.Current.ControlType -eq [System.Windows.Automation.ControlType]::Document) { return $null }
  if ($node.Current.Name -eq $targetName) {
    $pat = $null
    if ($node.TryGetCurrentPattern([System.Windows.Automation.InvokePattern]::Pattern, [ref]$pat)) { return $pat }
  }
  $walker = [System.Windows.Automation.TreeWalker]::ControlViewWalker
  $child = $walker.GetFirstChild($node)
  while ($null -ne $child) {
    $hit = Find-NativeInvoke $child $targetName ($depth + 1)
    if ($null -ne $hit) { return $hit }
    $child = $walker.GetNextSibling($child)
  }
  return $null
}
$anchor = Find-NativeInvoke $targetWin "Address Bar" 0
if ($null -eq $anchor) { [Console]::Error.WriteLine("MISSING_ANCHOR_ADDRESS_BAR"); exit 3 }
[Console]::Out.WriteLine("READY")
[Console]::Out.Flush()
$prepared = $null
while ($true) {
  $line = [Console]::In.ReadLine()
  if ($null -eq $line -or $line -eq "Q") { break }
  try {
    if ($line.StartsWith("PREP ")) {
      $prepared = $null
      $slot = $line.Substring(5)
      $want = if ($slot -eq "A") { $env:ZAN_LABEL_A } elseif ($slot -eq "B") { $env:ZAN_LABEL_B } else { $null }
      if ($null -eq $want) { [Console]::Out.WriteLine("ERR:bad_cmd") }
      else {
        for ($attempt = 0; $attempt -lt 100 -and $null -eq $prepared; $attempt++) {
          $prepared = Find-NativeInvoke $targetWin $want 0
          if ($null -eq $prepared) { Start-Sleep -Milliseconds 20 }
        }
        if ($null -eq $prepared) { [Console]::Out.WriteLine("ERR:missing_button") }
        else { [Console]::Out.WriteLine("PREPARED") }
      }
    } elseif ($line -eq "FIRE") {
      if ($null -eq $prepared) { [Console]::Out.WriteLine("ERR:not_prepared") }
      else {
        $pat = $prepared
        $prepared = $null
        $pat.Invoke()
        [Console]::Out.WriteLine("OK")
      }
    } else {
      [Console]::Out.WriteLine("ERR:bad_cmd")
    }
  } catch {
    $prepared = $null
    [Console]::Out.WriteLine("ERR:" + $_.Exception.Message)
  }
  [Console]::Out.Flush()
}
`;
    child = spawn("powershell", ["-NoProfile", "-Command", ps], {
      stdio: ["pipe", "pipe", "pipe"],
      env: {
        ...process.env,
        ZAN_LABEL_A: labelA,
        ZAN_LABEL_B: labelB,
        ZAN_HOST_HWND: hostHwndDec ? String(hostHwndDec) : "",
      },
    });
  } else {
    throw new Error(`Unsupported OS for switch driver: ${process.platform}`);
  }
  return createSwitchDriverClient(child);
}

function startProbeServer() {
  return new Promise((resolve) => {
    const server = http.createServer((req, res) => {
      const u = new URL(req.url, "http://127.0.0.1");
      if (u.pathname === "/probe-check") {
        // Read-only origin check (no Set-Cookie, no localStorage mutation) used to prove a newly
        // created member tab does NOT inherit Host A's Default profile storage before any writes.
        res.writeHead(200, { "Content-Type": "text/html; charset=utf-8" });
        res.end("<!doctype html><html><head><title>PROBE_CHECK</title></head><body>check</body></html>");
        return;
      }
      if (u.pathname !== "/probe") {
        res.writeHead(204);
        res.end();
        return;
      }
      const tag = u.searchParams.get("tag") || "UNKNOWN";
      const nonce = u.searchParams.get("nonce") || "";
      const cookies = [`zan_profile_probe=${encodeURIComponent(tag)}; Path=/`];
      if (nonce) {
        cookies.push(`zan_run_nonce=${encodeURIComponent(nonce)}; Path=/; Max-Age=3600`);
      }
      res.writeHead(200, {
        "Content-Type": "text/html; charset=utf-8",
        "Set-Cookie": cookies,
      });
      res.end(`<!doctype html>
<html><head><title>PROBE_${tag}</title></head>
<body style="margin:0;padding:24px;font-family:sans-serif;background:${tag === "HOST_A" ? "#e8f0fe" : "#fce8e6"}">
  <h1 id="tag">${tag}</h1>
  <input id="ime" value="" />
  <script>
    localStorage.setItem('zan_tag', ${JSON.stringify(tag)});
    if (${JSON.stringify(nonce)}) localStorage.setItem('zan_run_nonce', ${JSON.stringify(nonce)});
  </script>
</body></html>`);
    });
    server.listen(0, "127.0.0.1", () => {
      const { port } = server.address();
      resolve({ server, baseUrl: `http://127.0.0.1:${port}` });
    });
  });
}

async function waitForDevToolsPort(userDataDir, timeoutMs = 20000) {
  const portFile = path.join(userDataDir, "DevToolsActivePort");
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    if (fs.existsSync(portFile)) {
      const lines = fs.readFileSync(portFile, "utf8").trim().split(/\r?\n/);
      const port = Number(lines[0]);
      if (port > 0 && lines[1]) return { port, browserWsPath: lines[1] };
    }
    await sleep(100);
  }
  throw new Error(`Timed out waiting for ${portFile}`);
}

async function waitForTarget(port, predicate, timeoutMs = 15000) {
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    try {
      const list = await fetchJson(`http://127.0.0.1:${port}/json/list`);
      const found = list.find(predicate);
      if (found) return { target: found, all: list };
    } catch {}
    await sleep(100);
  }
  throw new Error("Timed out waiting for CDP target");
}

async function waitForTargetIdGone(port, targetId, timeoutMs = 10000) {
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    try {
      const list = await fetchJson(`http://127.0.0.1:${port}/json/list`);
      if (!list.some((t) => t.id === targetId)) return list;
    } catch {}
    await sleep(100);
  }
  throw new Error(`Timed out waiting for targetId=${targetId} to disappear from /json/list`);
}

async function waitForProbeDocument(cdp, expectedTag, timeoutMs = 10000) {
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    try {
      const ok = await cdp.eval(
        `location.pathname === '/probe' && document.readyState === 'complete' && localStorage.getItem('zan_tag') === ${JSON.stringify(expectedTag)}`,
      );
      if (ok) return;
    } catch {}
    await sleep(100);
  }
  throw new Error(`Timed out waiting for /probe?tag=${expectedTag} document commit`);
}

async function waitForPathCommit(cdp, expectedPath, timeoutMs = 10000) {
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    try {
      const ok = await cdp.eval(
        `location.pathname === ${JSON.stringify(expectedPath)} && document.readyState === 'complete'`,
      );
      if (ok) return;
    } catch {}
    await sleep(50);
  }
  throw new Error(`Timed out waiting for ${expectedPath} document commit`);
}

async function readTargetProfilePath(cdp, timeoutMs = 8000) {
  await cdp.send("Page.navigate", { url: "chrome://version/" });
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    try {
      const p = await cdp.eval(
        "location.protocol === 'chrome:' && document.getElementById('profile_path')?.textContent?.trim() || ''",
      );
      if (typeof p === "string" && p.length > 0) return p;
    } catch {}
    await sleep(80);
  }
  throw new Error("Timed out reading chrome://version/ #profile_path from target");
}

async function waitForBaselineOsWindows(pid, timeoutMs = 10000) {
  const deadline = Date.now() + timeoutMs;
  let last = null;
  while (Date.now() < deadline) {
    last = inspectBaselineOsWindows(pid);
    if (last?.found && last.hostBounds && last.hostClientBounds && last.hostWebAreaBounds) return last;
    await sleep(150);
  }
  return last;
}

async function readViewport(cdp) {
  return cdp.eval(
    "({ innerWidth: window.innerWidth, innerHeight: window.innerHeight, outerWidth: window.outerWidth, outerHeight: window.outerHeight, screenX: window.screenX, screenY: window.screenY, dpr: window.devicePixelRatio || 1, visibilityState: document.visibilityState })",
  );
}

async function requireVisibilityTransition(incomingCdp, outgoingCdp, label, timeoutMs = 5000) {
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    const [inVis, outVis] = await Promise.all([
      incomingCdp.eval("document.visibilityState"),
      outgoingCdp.eval("document.visibilityState"),
    ]);
    if (inVis === "visible" && outVis === "hidden") {
      return { confirmedVisible: true, confirmedPreviousHidden: true };
    }
    await sleep(1);
  }
  const [inVis, outVis] = await Promise.all([
    incomingCdp.eval("document.visibilityState").catch(() => "err"),
    outgoingCdp.eval("document.visibilityState").catch(() => "err"),
  ]);
  throw new Error(
    `Visibility transition failed (${label}): incoming=${inVis} (expected visible), outgoing=${outVis} (expected hidden)`,
  );
}

/**
 * Observes lazy member creation via PR #71's `observeExactNewTabAction` (`Target.setDiscoverTargets`
 * event stream + settled `/json/list` snapshots) so pre-existing background pages, transient +2 pages,
 * or same-window pages cannot pass.
 */
export async function observeLazyMemberCreation({
  hostWindowId,
  triggerAction,
  pollTargets,
  subscribeTargetEvents,
  resolveTargetWindowId,
  settleMs = 500,
  timeoutMs = 15000,
  pollIntervalMs = 100,
}) {
  const timeline = await observeExactNewTabAction({
    trigger: triggerAction,
    pollTargets,
    subscribeTargetEvents,
    resolveTargetWindowId,
    settleMs,
    timeoutMs,
    pollIntervalMs,
  });
  const addedId = timeline.addedTargetId;
  const memberWindowId =
    timeline.windowId !== undefined && timeline.windowId !== null
      ? timeline.windowId
      : await resolveTargetWindowId(addedId);
  assert.ok(
    Number.isFinite(memberWindowId),
    `Missing CDP windowId for lazily created member target ${addedId}`,
  );
  assert.notEqual(
    memberWindowId,
    hostWindowId,
    `Member tab ${addedId} opened inside Host window ${hostWindowId} instead of a dedicated Member Browser`,
  );
  const afterList = await pollTargets();
  const fullTarget = afterList.find((t) => t.id === addedId);
  assert.ok(fullTarget?.webSocketDebuggerUrl, `Missing webSocketDebuggerUrl for member target ${addedId}`);
  return { target: fullTarget, memberWindowId, timeline, all: afterList };
}

function seedMultiProfileUserDataDir(userDataDir) {
  fs.mkdirSync(path.join(userDataDir, "Default"), { recursive: true });
  fs.mkdirSync(path.join(userDataDir, "Profile 1"), { recursive: true });
  fs.writeFileSync(
    path.join(userDataDir, "Profile 1", "Preferences"),
    JSON.stringify({ zan_probe_sentinel: MEMBER_PREFS_SENTINEL }),
  );
  fs.writeFileSync(
    path.join(userDataDir, "Local State"),
    JSON.stringify(
      {
        profile: {
          info_cache: {
            Default: { name: "Wave9 Host Profile", active_time: 1700000002 },
            "Profile 1": { name: "Wave9 Member Profile", active_time: 1700000001 },
          },
          last_used: "Default",
          last_active_profiles: ["Default"],
        },
      },
      null,
      2,
    ),
  );
  const zanDir = path.join(userDataDir, "Zan");
  fs.mkdirSync(path.join(zanDir, "profiles"), { recursive: true });
  fs.writeFileSync(
    path.join(zanDir, "global.json"),
    JSON.stringify(
      {
        spaces: [
          { id: "sp-probe-host", name: HOST_SPACE_NAME, profileId: "Default" },
          { id: "sp-probe-member", name: MEMBER_SPACE_NAME, profileId: "Profile 1" },
        ],
      },
      null,
      2,
    ),
  );
}

async function main() {
  const opts = parseArgs(process.argv);
  const binary = opts.binary || defaultBinary();
  assert.ok(fs.existsSync(binary), `Binary not found: ${binary}`);
  assertNativeGpuHost(binary, process.platform);
  if (opts.invarLib) {
    assertNativeInvarLib(opts.invarLib, process.platform);
  }

  const expectedEngineVersion = readExpectedEngineVersion();
  const { server, baseUrl } = await startProbeServer();
  const userDataDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-wave9-native-"));
  seedMultiProfileUserDataDir(userDataDir);

  const launchArgs = [
    `--user-data-dir=${userDataDir}`,
    "--remote-debugging-port=0",
    "--no-first-run",
    "--no-default-browser-check",
    "--disable-background-networking",
    "--window-size=1280,820",
    "--window-position=80,80",
    `${baseUrl}/probe?tag=HOST_A`,
  ];
  if (process.platform === "darwin") {
    launchArgs.push("--use-mock-keychain");
  }
  if (opts.invarLib) {
    launchArgs.push(`--zan-invar-lib=${opts.invarLib}`);
  }
  assertZeroZanUiSwitches(launchArgs);

  const runNonce = `nonce-${Date.now()}-${Math.random().toString(36).slice(2, 10)}`;
  let proc;
  let verifyProc;
  let browserCdp;
  let hostTabCdp;
  let memberTabCdp;
  let verifyTabCdp;
  let switchDriver;
  let stdoutTail = "";
  let stderrTail = "";
  let hardTimer;
  const deadlinePromise = new Promise((_, reject) => {
    hardTimer = setTimeout(() => {
      reject(new Error(`Global hard deadline (${GLOBAL_DEADLINE_MS}ms) exceeded`));
    }, GLOBAL_DEADLINE_MS);
    hardTimer.unref?.();
  });

  const runProbe = async () => {
    proc = spawn(binary, launchArgs, {
      stdio: ["ignore", "pipe", "pipe"],
      detached: process.platform !== "win32",
    });
    proc.stdout.on("data", (d) => {
      stdoutTail = (stdoutTail + d.toString()).slice(-8192);
    });
    proc.stderr.on("data", (d) => {
      stderrTail = (stderrTail + d.toString()).slice(-8192);
    });
    const rootPgid = process.platform !== "win32" ? proc.pid : null;
    const exitPromise = new Promise((resolve) => proc.once("exit", (code, signal) => resolve({ code, signal })));

    const { port, browserWsPath } = await waitForDevToolsPort(userDataDir);
    const versionInfo = await fetchJson(`http://127.0.0.1:${port}/json/version`);
    assertValidBrowserVersion(versionInfo, expectedEngineVersion);

    browserCdp = new CdpClient(`ws://127.0.0.1:${port}${browserWsPath}`);
    await browserCdp.connect({ enablePageDomains: false });

    // Gate 1: Zero legacy WebUI + single-Profile baseline + native GPU AX ready.
    // Per shell_frame.pion:2331,2419,2440, ONLY the inactive Space button ("Space ProbeMember")
    // is mounted while Host A ("ProbeHost") is active.
    await waitForNativeAxLabel(proc.pid, "Address Bar", 15000);
    await waitForNativeAxLabel(proc.pid, MEMBER_SPACE_AX_LABEL, 10000);
    await waitForNativeAxLabel(proc.pid, TOGGLE_SIDEBAR_AX_LABEL, 10000);

    const { target: hostTab, all: list0 } = await waitForTarget(port, (t) => (t.url || "").includes("tag=HOST_A"));
    const shellTargets0 = list0.filter((t) => (t.url || "").startsWith("chrome://zan-shell.top-chrome")).length;
    assert.equal(shellTargets0, 0, `Expected 0 legacy zan-shell WebUI targets, got ${shellTargets0}`);
    const pageTargets0 = list0.filter((t) => t.type === "page");
    assert.equal(pageTargets0.length, 1, `Expected 1 page target in single-Profile baseline, got ${pageTargets0.length}`);
    const baselineMem = measureProcessTree(proc.pid, { rootPgid });

    hostTabCdp = new CdpClient(hostTab.webSocketDebuggerUrl);
    await hostTabCdp.connect({ enablePageDomains: true });
    await waitForProbeDocument(hostTabCdp, "HOST_A");
    const hostViewportInitial = await readViewport(hostTabCdp);
    assert.equal(hostViewportInitial.visibilityState, "visible", "Host tab must start visible");
    const hostWinInfo = await browserCdp.send("Browser.getWindowForTarget", { targetId: hostTab.id });

    // Record unambiguous single Host OS window, Host client bounds & INDEPENDENT Host web area rect.
    const osBaseline = await waitForBaselineOsWindows(proc.pid);
    assert.equal(osBaseline?.found, true, `Baseline host OS window not found: ${JSON.stringify(osBaseline)}`);
    if (process.platform === "win32") {
      assert.equal(osBaseline.dpiAwarenessVerified, true, `win32 baseline DPI awareness failed: ${JSON.stringify(osBaseline)}`);
      assert.equal(osBaseline.childChromeCount, 0, `Unexpected pre-existing member child HWND at baseline: ${JSON.stringify(osBaseline)}`);
    }
    const baselineOsCoordScale = process.platform === "win32" ? osBaseline.hostDpi / 96 : 1;
    // Cross-check OS Host window size against CDP Host window bounds to prove OS/AX/CDP identity consistency.
    const osHostW = osBaseline.hostBounds.width / baselineOsCoordScale;
    const osHostH = osBaseline.hostBounds.height / baselineOsCoordScale;
    assert.ok(
      Math.abs(osHostW - (hostWinInfo.bounds.width ?? 0)) <= 24 &&
        Math.abs(osHostH - (hostWinInfo.bounds.height ?? 0)) <= 24,
      `Host OS bounds (${osHostW}x${osHostH} DIP) mismatch CDP hostWinInfo (${JSON.stringify(hostWinInfo.bounds)})`,
    );

    const hostOsId = process.platform === "win32" ? osBaseline.hostHwnd : osBaseline.hostWindowId;
    const hostOsIdNum = process.platform === "win32" ? osBaseline.hostHwndDec : osBaseline.hostWindowId;
    const baselineWindowCount = osBaseline.allWindowCount;
    assertExpectedVisibleWindowIds(osBaseline.visibleWindowIds, [hostOsId], "baseline");
    const baselineWindowIds = Array.isArray(osBaseline.allWindowIds) ? osBaseline.allWindowIds : [];
    const independentHostWebRel = computeIndependentHostContentOffset(
      osBaseline.hostClientBounds,
      osBaseline.hostWebAreaBounds,
    );
    const baselineRightWebInsetDip = computeBaselineRightWebInsetDip(
      osBaseline.hostClientBounds,
      osBaseline.hostWebAreaBounds,
      baselineOsCoordScale,
    );
    const hostAxOpts = { hwnd: osBaseline.hostHwndDec || 0, windowTitle: "Address Bar" };

    // Gate 2: Lazy member creation observed via PR #71's CDP Target.setDiscoverTargets event timeline
    const targetsUrl = `http://127.0.0.1:${port}/json/list`;
    const { target: memberTab, memberWindowId: memberCdpWindowId } = await observeLazyMemberCreation({
      hostWindowId: hostWinInfo.windowId,
      pollTargets: () => fetchJson(targetsUrl),
      resolveTargetWindowId: async (targetId) => {
        const res = await browserCdp.send("Browser.getWindowForTarget", { targetId });
        return res?.windowId;
      },
      subscribeTargetEvents: async ({ onCreated, onDestroyed }) => {
        const offCreate = browserCdp.onEvent("Target.targetCreated", (p) => onCreated(p?.targetInfo));
        const offDestroy = browserCdp.onEvent("Target.targetDestroyed", (p) => onDestroyed(p?.targetId));
        await browserCdp.send("Target.setDiscoverTargets", { discover: true });
        return async () => {
          offCreate();
          offDestroy();
          await browserCdp.send("Target.setDiscoverTargets", { discover: false }).catch(() => {});
        };
      },
      triggerAction: () => pressNativeAxLabel(proc.pid, MEMBER_SPACE_AX_LABEL, hostAxOpts),
    });
    assert.notEqual(memberTab.id, hostTab.id, "Member targetId must differ from host targetId");

    // Verify native sidebar flipped its mounted inactive Space button from ProbeMember -> ProbeHost.
    await waitForNativeAxLabel(proc.pid, HOST_SPACE_AX_LABEL, 5000, hostAxOpts);

    memberTabCdp = new CdpClient(memberTab.webSocketDebuggerUrl);
    await memberTabCdp.connect({ enablePageDomains: true });

    // Direct target->Profile 1 binding via Chromium's own chrome://version/ #profile_path readout.
    const reportedMemberProfilePath = await readTargetProfilePath(memberTabCdp);
    const memberProfileBinding = assertMemberProfilePathMatches(reportedMemberProfilePath, userDataDir, "Profile 1");

    // Pre-write read-only /probe-check proves member tab does NOT inherit Host A's Default profile storage.
    await memberTabCdp.send("Page.navigate", { url: `${baseUrl}/probe-check` });
    await waitForPathCommit(memberTabCdp, "/probe-check");
    const preWriteStorage = await memberTabCdp.eval(
      "({ cookie: document.cookie, ls: localStorage.getItem('zan_tag') })",
    );
    assert.equal(preWriteStorage.cookie, "", `Member tab leaked Host A cookies before write: ${JSON.stringify(preWriteStorage)}`);
    assert.equal(preWriteStorage.ls, null, `Member tab leaked Host A localStorage before write: ${JSON.stringify(preWriteStorage)}`);

    await memberTabCdp.send("Page.navigate", { url: `${baseUrl}/probe?tag=MEMBER_B&nonce=${encodeURIComponent(runNonce)}` });
    await waitForProbeDocument(memberTabCdp, "MEMBER_B");
    await sleep(250);

    const profileNamesAfterBoot = readProfileNamesFromLocalState(userDataDir);
    assert.ok(
      profileNamesAfterBoot.Default && profileNamesAfterBoot["Profile 1"],
      `Missing expected profile names in Local State after boot: ${JSON.stringify(profileNamesAfterBoot)}`,
    );

    const list1 = await fetchJson(targetsUrl);
    const shellTargets1 = list1.filter((t) => (t.url || "").startsWith("chrome://zan-shell.top-chrome")).length;
    assert.equal(shellTargets1, 0, `Member Browser must NOT create any legacy zan-shell target (got ${shellTargets1})`);

    const osInspect1 = inspectOsWindows(proc.pid, { expectedHostId: hostOsIdNum, baselineWindowIds });
    assertOsParentingResult(osInspect1, process.platform, { expectedHostId: hostOsId });
    const memberOsId = process.platform === "win32" ? osInspect1.memberHwnd : osInspect1.memberWindowId;
    const memberOsIdNum = process.platform === "win32" ? osInspect1.memberHwndDec : osInspect1.memberWindowId;

    const memberViewportInitial = await readViewport(memberTabCdp);
    const viewportDeltaInitial = {
      widthDeltaPx: Math.abs(hostViewportInitial.innerWidth - memberViewportInitial.innerWidth),
      heightDeltaPx: Math.abs(hostViewportInitial.innerHeight - memberViewportInitial.innerHeight),
    };
    assert.ok(
      viewportDeltaInitial.widthDeltaPx <= 2 && viewportDeltaInitial.heightDeltaPx <= 2,
      `Member web viewport mismatch vs host: host=${JSON.stringify(hostViewportInitial)} member=${JSON.stringify(memberViewportInitial)}`,
    );

    // CDP-targeted edit verification inside member <input id="ime"> (explicitly scoped, not OS keyboard routing)
    await memberTabCdp.eval("document.getElementById('ime').focus()");
    for (const ch of "zan") {
      await memberTabCdp.send("Input.dispatchKeyEvent", { type: "keyDown", text: ch, unmodifiedText: ch, key: ch });
      await memberTabCdp.send("Input.dispatchKeyEvent", { type: "keyUp", key: ch });
    }
    const cdpTargetedMemberEdit = await memberTabCdp.eval(
      "({ activeId: document.activeElement?.id || null, hasFocus: document.hasFocus(), value: document.getElementById('ime')?.value || '' })",
    );
    assert.equal(cdpTargetedMemberEdit.activeId, "ime", `Member input activeId mismatch: ${JSON.stringify(cdpTargetedMemberEdit)}`);
    assert.equal(cdpTargetedMemberEdit.hasFocus, true, `Member document.hasFocus() must be true: ${JSON.stringify(cdpTargetedMemberEdit)}`);
    assert.equal(cdpTargetedMemberEdit.value, "zan", `Member CDP edit failed: ${JSON.stringify(cdpTargetedMemberEdit)}`);

    const withMemberMem = measureProcessTree(proc.pid, { rootPgid });

    // Gate 3: Real Cookie + localStorage isolation + host document.visibilityState === 'hidden'
    const hostStorage = await hostTabCdp.eval(
      "({ cookie: document.cookie, ls: localStorage.getItem('zan_tag'), vis: document.visibilityState })",
    );
    const memberStorage = await memberTabCdp.eval(
      "({ cookie: document.cookie, ls: localStorage.getItem('zan_tag'), vis: document.visibilityState })",
    );
    assert.ok(hostStorage.cookie.includes("zan_profile_probe=HOST_A"), `Host cookie mismatch: ${hostStorage.cookie}`);
    assert.equal(hostStorage.ls, "HOST_A");
    assert.equal(hostStorage.vis, "hidden", "Host web contents MUST be document.visibilityState==='hidden' while member is active");
    assert.ok(memberStorage.cookie.includes("zan_profile_probe=MEMBER_B"), `Member cookie mismatch: ${memberStorage.cookie}`);
    assert.equal(memberStorage.ls, "MEMBER_B");
    assert.equal(memberStorage.vis, "visible", "Active member web contents must be visible");

    // Gate 4: >=20x cross-Profile hot-switch via two-phase PREP (outside timer) -> FIRE (timed Press/Invoke only)
    switchDriver = await startPersistentSwitchDriver(proc.pid, HOST_SPACE_AX_LABEL, MEMBER_SPACE_AX_LABEL, {
      hostHwndDec: osBaseline.hostHwndDec || 0,
    });
    const rawSwitchSamples = [];
    for (let i = 0; i < opts.switches; i++) {
      const toHost = i % 2 === 0;
      const incoming = toHost ? hostTabCdp : memberTabCdp;
      const outgoing = toHost ? memberTabCdp : hostTabCdp;
      await switchDriver.prepare(toHost ? "A" : "B");
      const t0 = performance.now();
      await switchDriver.fire();
      const vis = await requireVisibilityTransition(incoming, outgoing, `hot-switch#${i}`);
      const ms = performance.now() - t0;
      rawSwitchSamples.push({ step: i, to: toHost ? "host" : "member", ms, ...vis });
    }
    const latencyStats = assertHotSwitchLatencyBudget(rawSwitchSamples, {
      minSamples: MIN_HOT_SWITCH_SAMPLES,
      medianLimitMs: 16,
      p95LimitMs: 33,
    });
    const switchSamples = rawSwitchSamples.map((s) => ({ ...s, ms: Number(s.ms.toFixed(3)) }));

    if (opts.switches % 2 === 1) {
      await switchDriver.prepare("B");
      await switchDriver.fire();
      await requireVisibilityTransition(memberTabCdp, hostTabCdp, "return-to-member-after-cycles");
    }
    const osInspectAfterCycles = inspectOsWindows(proc.pid, {
      expectedHostId: hostOsIdNum,
      expectedMemberId: memberOsIdNum,
      baselineWindowIds,
    });
    assertOsParentingResult(osInspectAfterCycles, process.platform, {
      expectedHostId: hostOsId,
      expectedMemberId: memberOsId,
    });

    // Gate 5: 4-step continuous host drag checked on SAME LAYER (independent Host web area vs Member web area)
    // Explicitly enforces single-DPI precondition across all drag steps.
    const initialHostWebBounds = {
      x: osInspectAfterCycles.hostClientBounds.x + independentHostWebRel.dx,
      y: osInspectAfterCycles.hostClientBounds.y + independentHostWebRel.dy,
      width: independentHostWebRel.width,
      height: independentHostWebRel.height,
    };
    const prevWinBounds = hostWinInfo.bounds;
    const baseLeft = prevWinBounds.left ?? 80;
    const baseTop = prevWinBounds.top ?? 80;
    const baseW = prevWinBounds.width ?? 1280;
    const baseH = prevWinBounds.height ?? 820;

    const dragSamples = [];
    for (let step = 1; step <= 4; step++) {
      const targetLeft = baseLeft + step * 10;
      const targetTop = baseTop + step * 8;
      await browserCdp.send("Browser.setWindowBounds", {
        windowId: hostWinInfo.windowId,
        bounds: { left: targetLeft, top: targetTop, width: baseW, height: baseH },
      });
      await sleep(30);
      const osNow = inspectOsWindows(proc.pid, {
        expectedHostId: hostOsIdNum,
        expectedMemberId: memberOsIdNum,
        baselineWindowIds,
      });
      assertOsParentingResult(osNow, process.platform, {
        expectedHostId: hostOsId,
        expectedMemberId: memberOsId,
      });
      const clientDw = osNow.hostClientBounds.width - osBaseline.hostClientBounds.width;
      const clientDh = osNow.hostClientBounds.height - osBaseline.hostClientBounds.height;
      dragSamples.push({
        step,
        targetLeft,
        targetTop,
        hostDpi: osNow.hostDpi ?? null,
        memberDpi: osNow.memberDpi ?? null,
        hostClientBounds: osNow.hostClientBounds,
        hostWebAreaBounds: {
          x: osNow.hostClientBounds.x + independentHostWebRel.dx,
          y: osNow.hostClientBounds.y + independentHostWebRel.dy,
          width: independentHostWebRel.width + clientDw,
          height: independentHostWebRel.height + clientDh,
        },
        memberWebAreaBounds: osNow.memberWebAreaBounds,
        memberOuterBounds: osNow.memberBounds,
      });
    }
    assertDragSamplesAligned(dragSamples, initialHostWebBounds, 2, {
      osCoordScale: baselineOsCoordScale,
      expectedDpi: process.platform === "win32" ? osBaseline.hostDpi : null,
      initialHostClientBounds: osInspectAfterCycles.hostClientBounds,
    });

    // Window resize (+120w, +60h) with sidebar still docked (asserting every visibility transition)
    await browserCdp.send("Browser.setWindowBounds", {
      windowId: hostWinInfo.windowId,
      bounds: { left: baseLeft + 40, top: baseTop + 30, width: baseW + 120, height: baseH + 60 },
    });
    await sleep(250);
    const osInspectDockedAfterResize = inspectOsWindows(proc.pid, {
      expectedHostId: hostOsIdNum,
      expectedMemberId: memberOsIdNum,
      baselineWindowIds,
    });
    assertOsParentingResult(osInspectDockedAfterResize, process.platform, {
      expectedHostId: hostOsId,
      expectedMemberId: memberOsId,
    });
    const memberVpDockedAfterWin = await readViewport(memberTabCdp);
    await switchDriver.prepare("A");
    await switchDriver.fire();
    await requireVisibilityTransition(hostTabCdp, memberTabCdp, "resize-switch-to-host");
    await sleep(100);
    const hostVpDockedAfterWin = await readViewport(hostTabCdp);
    assert.ok(
      hostVpDockedAfterWin.innerWidth > hostViewportInitial.innerWidth,
      `Host window resize did not grow innerWidth: before=${hostViewportInitial.innerWidth} after=${hostVpDockedAfterWin.innerWidth}`,
    );
    const vpDeltaWin = {
      widthDeltaPx: Math.abs(hostVpDockedAfterWin.innerWidth - memberVpDockedAfterWin.innerWidth),
      heightDeltaPx: Math.abs(hostVpDockedAfterWin.innerHeight - memberVpDockedAfterWin.innerHeight),
    };
    assert.ok(
      vpDeltaWin.widthDeltaPx <= 2 && vpDeltaWin.heightDeltaPx <= 2,
      `Post-window-resize viewport mismatch: host=${JSON.stringify(hostVpDockedAfterWin)} member=${JSON.stringify(memberVpDockedAfterWin)}`,
    );

    // Switch back to Member B while sidebar is docked, then collapse sidebar to 0 DIP via AX
    await switchDriver.prepare("B");
    await switchDriver.fire();
    await requireVisibilityTransition(memberTabCdp, hostTabCdp, "collapse-switch-to-member");
    switchDriver.close();
    switchDriver = null;

    pressNativeAxLabel(proc.pid, TOGGLE_SIDEBAR_AX_LABEL, hostAxOpts);
    await sleep(250);
    const osInspectCollapsed = inspectOsWindows(proc.pid, {
      expectedHostId: hostOsIdNum,
      expectedMemberId: memberOsIdNum,
      baselineWindowIds,
    });
    assertOsParentingResult(osInspectCollapsed, process.platform, {
      expectedHostId: hostOsId,
      expectedMemberId: memberOsId,
    });
    const memberCollapsed = await readViewport(memberTabCdp);

    // Gate 6: Real 0-tab auto-teardown by exact memberTab.id while sidebar is collapsed at 0 DIP
    memberTabCdp.close();
    memberTabCdp = null;
    await browserCdp.send("Target.closeTarget", { targetId: memberTab.id });
    const listAfterClose = await waitForTargetIdGone(port, memberTab.id, 10000);
    const survivingPages = listAfterClose.filter((t) => t.type === "page");
    assert.deepEqual(
      survivingPages.map((t) => t.id),
      [hostTab.id],
      `Expected surviving page target set to be exactly [${hostTab.id}], got ${JSON.stringify(survivingPages.map((t) => ({ id: t.id, url: t.url })))}`,
    );
    await sleep(300);

    const destroyedCheck = inspectOsWindowDestroyed(proc.pid, {
      expectedHostId: hostOsIdNum,
      expectedMemberId: memberOsIdNum,
    });
    assertOsMemberWindowDestroyed(destroyedCheck, {
      expectedHostId: hostOsId,
      expectedMemberId: memberOsId,
      baselineWindowCount,
    });

    const hostCollapsed = await readViewport(hostTabCdp);
    assert.equal(hostCollapsed.visibilityState, "visible", "Host tab must become visible again after member 0-tab teardown");

    // Use real Win32 GetDpiForWindow/96 (not webpage DPR) on Windows; points (1x DIP) on macOS.
    const collapsedOsCoordScale = process.platform === "win32" ? osInspectCollapsed.hostDpi / 96 : 1;
    const toggleSidebarDelta = assertCollapsedSidebarViewportChange({
      hostDocked: hostVpDockedAfterWin,
      memberDocked: memberVpDockedAfterWin,
      memberCollapsed,
      hostCollapsed,
      osHostClientBoundsCollapsed: osInspectCollapsed.hostClientBounds,
      osMemberOuterBoundsDocked: osInspectDockedAfterResize.memberBounds,
      osMemberOuterBoundsCollapsed: osInspectCollapsed.memberBounds,
      osMemberWebAreaBoundsCollapsed: osInspectCollapsed.memberWebAreaBounds,
      baselineRightWebInsetDip,
      osCoordScale: collapsedOsCoordScale,
      toleranceDip: 2,
    });

    const shellTargetsAfterClose = listAfterClose.filter((t) =>
      (t.url || "").startsWith("chrome://zan-shell.top-chrome"),
    ).length;
    assert.equal(shellTargetsAfterClose, 0, `Expected 0 zan-shell targets after close, got ${shellTargetsAfterClose}`);
    const afterCloseMem = measureProcessTree(proc.pid, { rootPgid });
    hostTabCdp.close();
    hostTabCdp = null;
    browserCdp.close();
    browserCdp = null;

    const exit = await closeBrowserGracefully(`ws://127.0.0.1:${port}${browserWsPath}`, proc, exitPromise);
    assert.equal(exit.code, 0, `Expected clean exitCode=0, got ${JSON.stringify(exit)}`);
    const residual = await waitForNoResidualProcesses(afterCloseMem.members, {
      profileDir: userDataDir,
      rootPgid: afterCloseMem.rootPgid,
    });

    const memberPrefsCheck = assertMemberProfilePreferencesIntact(userDataDir, { sentinel: MEMBER_PREFS_SENTINEL });
    const profileNamesAfterExit = readProfileNamesFromLocalState(userDataDir);

    // Boot #2 cold-restart persistence proof: launch normal (non-Incognito) Profile 1 on the same
    // userDataDir & origin (/probe-check, read-only) and verify runNonce survived in BOTH localStorage
    // and persistent cookie (proves Member B ran in persistent Profile 1, not OTR/Incognito Profile 1).
    try {
      fs.rmSync(path.join(userDataDir, "DevToolsActivePort"), { force: true });
    } catch {}
    const verifyArgs = [
      `--user-data-dir=${userDataDir}`,
      "--profile-directory=Profile 1",
      "--remote-debugging-port=0",
      "--no-first-run",
      "--no-default-browser-check",
      "--disable-background-networking",
      `${baseUrl}/probe-check`,
    ];
    if (process.platform === "darwin") verifyArgs.push("--use-mock-keychain");
    if (opts.invarLib) verifyArgs.push(`--zan-invar-lib=${opts.invarLib}`);
    assertZeroZanUiSwitches(verifyArgs);

    verifyProc = spawn(binary, verifyArgs, {
      stdio: ["ignore", "pipe", "pipe"],
      detached: process.platform !== "win32",
    });
    verifyProc.stdout.on("data", (d) => {
      stdoutTail = (stdoutTail + d.toString()).slice(-8192);
    });
    verifyProc.stderr.on("data", (d) => {
      stderrTail = (stderrTail + d.toString()).slice(-8192);
    });
    const verifyRootPgid = process.platform !== "win32" ? verifyProc.pid : null;
    const verifyExitPromise = new Promise((resolve) =>
      verifyProc.once("exit", (code, signal) => resolve({ code, signal })),
    );
    const { port: verifyPort, browserWsPath: verifyWsPath } = await waitForDevToolsPort(userDataDir);
    const { target: verifyTab } = await waitForTarget(verifyPort, (t) => (t.url || "").includes("/probe-check"));
    verifyTabCdp = new CdpClient(verifyTab.webSocketDebuggerUrl);
    await verifyTabCdp.connect({ enablePageDomains: true });
    await waitForPathCommit(verifyTabCdp, "/probe-check");
    const persistedStorage = await verifyTabCdp.eval(
      "({ cookie: document.cookie, nonceLs: localStorage.getItem('zan_run_nonce') })",
    );
    const memberPersistenceProof = assertMemberPersistenceRoundtrip(persistedStorage, runNonce);
    const verifyMem = measureProcessTree(verifyProc.pid, { rootPgid: verifyRootPgid });
    verifyTabCdp.close();
    verifyTabCdp = null;
    const verifyExit = await closeBrowserGracefully(
      `ws://127.0.0.1:${verifyPort}${verifyWsPath}`,
      verifyProc,
      verifyExitPromise,
    );
    assert.equal(verifyExit.code, 0, `Expected clean Boot #2 verify exitCode=0, got ${JSON.stringify(verifyExit)}`);
    await waitForNoResidualProcesses(verifyMem.members, {
      profileDir: userDataDir,
      rootPgid: verifyMem.rootPgid,
    });

    return {
      platform: `${process.platform}-${process.arch}`,
      ok: true,
      mode: "native-gpu-default",
      browserVersion: versionInfo.Browser,
      osParentingVerificationScope:
        process.platform === "win32"
          ? "KERNEL_WS_CHILD_AND_GA_PARENT"
          : "CGWINDOW_GEOMETRY_AND_ZORDER_NOT_PARENTWINDOW",
      hotSwitchTimingScope: "CDP_VISIBILITY_TRANSITION",
      memberInputScope: "CDP_TARGETED_DISPATCH_NOT_OS_KEYBOARD",
      profileNamesAfterBoot,
      profileNamesAfterExit,
      memberProfileBinding,
      memberPersistenceProof,
      hostCdpWindowId: hostWinInfo.windowId,
      memberCdpWindowId,
      zanShellTargets: {
        baseline: shellTargets0,
        withMember: shellTargets1,
        afterClose: shellTargetsAfterClose,
      },
      osBaseline,
      osParentingInitial: osInspect1,
      osParentingAfterCycles: osInspectAfterCycles,
      osMemberDestroyedCheck: destroyedCheck,
      preWriteMemberStorageEmpty: true,
      cookieAndStorageIsolated: true,
      hostHiddenWhileMemberActive: true,
      zeroTabAutoTeardownVerified: true,
      cdpTargetedMemberEdit,
      memberPrefsCheck,
      viewportInitial: { host: hostViewportInitial, member: memberViewportInitial, delta: viewportDeltaInitial },
      dragSamples,
      viewportDeltaAfterWinResize: vpDeltaWin,
      toggleSidebarDelta,
      switchCompletionLatencyMs: latencyStats,
      switchSamples,
      memory: {
        baseline: { procCount: baselineMem.procCount, rssMB: baselineMem.rssMB },
        withMember: { procCount: withMemberMem.procCount, rssMB: withMemberMem.rssMB },
        afterClose: { procCount: afterCloseMem.procCount, rssMB: afterCloseMem.rssMB },
      },
      residual,
      exitCode: exit.code,
    };
  };

  try {
    const report = await Promise.race([runProbe(), deadlinePromise]);
    console.log(JSON.stringify(report, null, 2));
  } catch (err) {
    if (stdoutTail || stderrTail) {
      console.error("--- browser stdout tail ---\n" + stdoutTail);
      console.error("--- browser stderr tail ---\n" + stderrTail);
    }
    throw err;
  } finally {
    clearTimeout(hardTimer);
    switchDriver?.close();
    verifyTabCdp?.close();
    memberTabCdp?.close();
    hostTabCdp?.close();
    browserCdp?.close();
    for (const p of [proc, verifyProc]) {
      if (p && p.exitCode === null) {
        try {
          p.kill("SIGKILL");
        } catch {}
      }
    }
    server.close();
    if (!opts.keepProfile) {
      try {
        fs.rmSync(userDataDir, { recursive: true, force: true, maxRetries: 6, retryDelay: 250 });
      } catch {}
    }
  }
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  main().catch((err) => {
    console.error("PROBE_FAILED:", err);
    process.exit(1);
  });
}
