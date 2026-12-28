#!/usr/bin/env node
/**
 * Real Chromium M159 Native GPU E2E Verifier for Zan (Stage 3C / R02 Hardened).
 *
 * Boots the REAL Chromium M159 binary with ZERO `--zan-invar-ui` or `--zan-shell-dir` flags
 * (proving Pion + Invar native GPU UI is default-ON), verifies:
 *   1. Binary carries `ZAN_DEFAULT_NATIVE_GPU_V1` (rejects plain upstream Chromium / pre-3C hosts).
 *   2. `Browser` matches real Chromium/Zan product and `engine/VERSION`.
 *   3. `zanShellTargets === 0` (ZERO legacy React `chrome://zan-shell.top-chrome` WebUI targets).
 *   4. Live native GPU sidebar exists in OS Accessibility / UIA (`Address Bar`, `New tab`, tab title)
 *      and executing a window-scoped AX/UIA press on `New tab` creates strictly +1 page target
 *      across the entire observation timeline in the expected Chromium window.
 *   5. Real web page loads and navigates cleanly over local HTTP (0 uncaught runtime exceptions).
 *      Page CDP screenshots are explicitly scoped as web-page-only (`pageShotsCoverShell: false`);
 *      shell visual proof requires OS desktop shell-ROI pixel verification (`assertShellRoiChanged`).
 *   6. Optional `--persisted-store-fixture`: seeds `Zan/global.json` + `Zan/profiles/Default.json`
 *      and verifies seeded Space + Favorite render in live native GPU UI across boot #1 and clean restart #2.
 *   7. Clean shutdown (`exitCode === 0`), strict non-zero complete process-tree telemetry,
 *      and 0 lingering browser/renderer/GPU processes tracked across the full run and shutdown window.
 *
 * Usage:
 *   node engine/scripts/e2e-real-engine.mjs \
 *     --chromium-bin /path/to/Chromium \
 *     [--invar-lib /path/to/libzan_invar_shell.dylib] \
 *     [--shots-dir /tmp/zan-shots] \
 *     [--persisted-store-fixture]
 */
import crypto from "node:crypto";
import fs from "node:fs";
import http from "node:http";
import os from "node:os";
import path from "node:path";
import { execFileSync, spawn } from "node:child_process";
import { fileURLToPath } from "node:url";
import { assertNativeGpuHost, assertNativeInvarLib } from "../../scripts/release/native-host-check.mjs";
import { CdpClient, closeBrowserGracefully } from "./e2e-cdp-client.mjs";
import { hasNativeAxLabel, pressNativeAxLabel, waitForNativeAxLabel } from "./e2e-ax-helper.mjs";

const FIXTURE_SPACE_NAME = "Stage3CFixtureSpace";
const FIXTURE_FAV_TITLE = "Stage3CFixtureFav";
const NEW_TAB_SETTLE_MS = 350;
const RESIDUAL_POLL_TIMEOUT_MS = 4000;
const RESIDUAL_POLL_INTERVAL_MS = 200;

const SCRIPT_DIR = path.dirname(fileURLToPath(import.meta.url));
const ENGINE_VERSION_PATH = path.resolve(SCRIPT_DIR, "..", "VERSION");

export function readExpectedEngineVersion() {
  const ver = fs.readFileSync(ENGINE_VERSION_PATH, "utf8").trim();
  if (!/^\d+\.\d+\.\d+\.\d+$/.test(ver)) {
    throw new Error(`INVALID_ENGINE_VERSION_FILE: unexpected engine/VERSION ${JSON.stringify(ver)}`);
  }
  return ver;
}

export function assertZeroZanUiSwitches(launchArgs) {
  if (!Array.isArray(launchArgs)) {
    throw new Error("INVALID_LAUNCH_ARGS: launchArgs must be an array");
  }
  for (const arg of launchArgs) {
    if (typeof arg === "string" && /^--zan-(invar-ui|shell-dir)(=|$)/.test(arg)) {
      throw new Error(`FORBIDDEN_ZAN_UI_SWITCH: default native GPU E2E must not pass ${arg}`);
    }
  }
}

export function assertValidBrowserVersion(versionInfo, expectedVersion = readExpectedEngineVersion()) {
  const browser = versionInfo && typeof versionInfo.Browser === "string" ? versionInfo.Browser.trim() : "";
  const match = browser.match(/^(?:Chrome|Chromium|HeadlessChrome|Zan)\/(\d+\.\d+\.\d+\.\d+)$/i);
  if (!match) {
    throw new Error(
      `INVALID_BROWSER_VERSION: expected Chrome/Chromium/Zan version string, got ${JSON.stringify(versionInfo?.Browser ?? null)}`,
    );
  }
  if (expectedVersion && match[1] !== expectedVersion) {
    throw new Error(
      `INVALID_BROWSER_VERSION: expected engine version ${expectedVersion}, got ${browser}`,
    );
  }
  return browser;
}

function collectPageTargetMap(targets, label) {
  if (!Array.isArray(targets)) {
    throw new Error(`INVALID_TARGETS: ${label} targets must be an array`);
  }
  const map = new Map();
  for (const t of targets) {
    if (!t || t.type !== "page") continue;
    if (typeof t.id !== "string" || t.id.trim().length === 0) {
      throw new Error(`INVALID_TARGETS: ${label} page target missing non-empty id`);
    }
    if (map.has(t.id)) {
      throw new Error(`INVALID_TARGETS: duplicate page target id ${t.id} in ${label}`);
    }
    map.set(t.id, t);
  }
  return map;
}

function resolveTargetWindow(targetId, targetObj, windowIdByTargetId) {
  if (windowIdByTargetId instanceof Map && windowIdByTargetId.has(targetId)) {
    return windowIdByTargetId.get(targetId);
  }
  if (windowIdByTargetId && typeof windowIdByTargetId === "object" && Object.hasOwn(windowIdByTargetId, targetId)) {
    return windowIdByTargetId[targetId];
  }
  if (targetObj && targetObj.windowId !== undefined && targetObj.windowId !== null) {
    return targetObj.windowId;
  }
  return undefined;
}

export function assertExactNewTabTimeline({
  beforeTargets,
  snapshots = [],
  createdTargetIds = [],
  destroyedTargetIds = [],
  expectedWindowId,
  windowIdByTargetId,
} = {}) {
  const beforeMap = collectPageTargetMap(beforeTargets, "before");
  if (!Array.isArray(snapshots) || snapshots.length === 0) {
    throw new Error("INVALID_TARGETS: snapshots must be a non-empty array");
  }

  const allNewIds = new Set();
  const seenTargetsById = new Map();
  const lostBeforeIds = new Set();

  for (const id of createdTargetIds || []) {
    if (typeof id === "string" && id.trim().length > 0 && !beforeMap.has(id)) {
      allNewIds.add(id);
    }
  }
  for (const id of destroyedTargetIds || []) {
    if (beforeMap.has(id)) lostBeforeIds.add(id);
  }

  let finalMap = null;
  for (let i = 0; i < snapshots.length; i++) {
    const snapMap = collectPageTargetMap(snapshots[i], `snapshot[${i}]`);
    for (const [id, target] of snapMap) {
      if (!beforeMap.has(id)) {
        allNewIds.add(id);
        seenTargetsById.set(id, target);
      }
    }
    for (const id of beforeMap.keys()) {
      if (!snapMap.has(id)) lostBeforeIds.add(id);
    }
    finalMap = snapMap;
  }

  if (lostBeforeIds.size > 0) {
    throw new Error(
      `TAB_LOST_DURING_NEW_TAB: expected 0 removed page targets during New tab action, lost ${lostBeforeIds.size} (${[...lostBeforeIds].join(", ")})`,
    );
  }
  if (allNewIds.size === 0) {
    throw new Error(
      `NO_NEW_TAB: expected exact +1 page target (${beforeMap.size} -> ${beforeMap.size + 1}), observed 0 new page targets`,
    );
  }
  if (allNewIds.size > 1) {
    throw new Error(
      `DUPLICATE_NEW_TAB: expected exact +1 page target across observation timeline, observed ${allNewIds.size} (${[...allNewIds].join(", ")})`,
    );
  }

  const [addedId] = [...allNewIds];
  if (!finalMap.has(addedId)) {
    throw new Error(
      `NEW_TAB_CLOSED_DURING_SETTLE: observed new page target ${addedId}, but it disappeared before settle completed`,
    );
  }
  const addedTarget = finalMap.get(addedId) || seenTargetsById.get(addedId);
  const actualWindowId = resolveTargetWindow(addedId, addedTarget, windowIdByTargetId);

  const beforeWindowIds = new Set();
  for (const [id, t] of beforeMap) {
    const wid = resolveTargetWindow(id, t, windowIdByTargetId);
    if (wid !== undefined && wid !== null) beforeWindowIds.add(wid);
  }
  if (expectedWindowId === undefined || expectedWindowId === null) {
    if (beforeWindowIds.size > 1) {
      throw new Error(
        `AMBIGUOUS_TARGET_WINDOW: multiple browser windows exist (${[...beforeWindowIds].join(", ")}); expectedWindowId is required`,
      );
    }
  } else {
    if (actualWindowId === undefined || actualWindowId === null) {
      throw new Error(
        `WRONG_TARGET_WINDOW: expected new page target ${addedId} in window ${expectedWindowId}, but its windowId is missing`,
      );
    }
    if (actualWindowId !== expectedWindowId) {
      throw new Error(
        `WRONG_TARGET_WINDOW: expected new page target ${addedId} in window ${expectedWindowId}, got window ${actualWindowId}`,
      );
    }
  }

  return {
    before: beforeMap.size,
    after: finalMap.size,
    delta: 1,
    addedTargetId: addedId,
    ...(actualWindowId !== undefined ? { windowId: actualWindowId } : {}),
  };
}

export function assertExactNewTabTransition(beforeTargets, afterTargets, opts = {}) {
  return assertExactNewTabTimeline({
    beforeTargets,
    snapshots: [afterTargets],
    expectedWindowId: opts.expectedWindowId,
    windowIdByTargetId: opts.windowIdByTargetId,
  });
}

export async function observeExactNewTabAction({
  beforeTargets = null,
  trigger,
  pollTargets,
  subscribeTargetEvents = null,
  settleMs = NEW_TAB_SETTLE_MS,
  timeoutMs = 10000,
  pollIntervalMs = 100,
  expectedWindowId,
  resolveTargetWindowId = null,
} = {}) {
  const snapshots = [];
  const createdTargetIds = [];
  const destroyedTargetIds = [];
  const windowIdByTargetId = new Map();
  const initialReplayPages = new Map();
  let discoveryComplete = false;

  const recordTargetWindow = async (id, targetObj) => {
    if (windowIdByTargetId.has(id)) return;
    if (targetObj && targetObj.windowId !== undefined && targetObj.windowId !== null) {
      windowIdByTargetId.set(id, targetObj.windowId);
      return;
    }
    if (typeof resolveTargetWindowId === "function") {
      try {
        const wid = await resolveTargetWindowId(id);
        if (wid !== undefined && wid !== null) windowIdByTargetId.set(id, wid);
      } catch {}
    }
  };

  let unsubscribe = null;
  if (typeof subscribeTargetEvents === "function") {
    unsubscribe = await subscribeTargetEvents({
      onCreated: (info) => {
        if (info?.type !== "page" || typeof info.targetId !== "string" || info.targetId.length === 0) return;
        if (!discoveryComplete) {
          // Initial Target.setDiscoverTargets replay reports already-existing pages; record in baseline, not post-trigger.
          initialReplayPages.set(info.targetId, {
            id: info.targetId,
            type: "page",
            url: typeof info.url === "string" ? info.url : "",
          });
          return;
        }
        createdTargetIds.push(info.targetId);
      },
      onDestroyed: (targetId) => {
        if (typeof targetId !== "string" || targetId.length === 0) return;
        if (!discoveryComplete) {
          initialReplayPages.delete(targetId);
          return;
        }
        destroyedTargetIds.push(targetId);
      },
    });
  }

  try {
    // Establish post-discovery baseline BEFORE triggering the action so pre-existing tabs are never attributed to trigger().
    const baselineList = Array.isArray(beforeTargets) ? [...beforeTargets] : [...(await pollTargets())];
    const baselineMap = collectPageTargetMap(baselineList, "before");
    for (const [id, t] of initialReplayPages) {
      if (!baselineMap.has(id)) {
        baselineMap.set(id, t);
        baselineList.push(t);
      }
    }
    for (const [id, t] of baselineMap) {
      if (t.windowId !== undefined && t.windowId !== null) {
        windowIdByTargetId.set(id, t.windowId);
      }
    }

    // Mark discovery complete right before trigger(); clear any stray pre-trigger events.
    createdTargetIds.length = 0;
    destroyedTargetIds.length = 0;
    discoveryComplete = true;

    await trigger();

    const deadline = Date.now() + timeoutMs;
    let firstNewSeenAt = null;
    while (true) {
      const snap = await pollTargets();
      snapshots.push(snap);
      const snapMap = collectPageTargetMap(snap, "poll");
      let sawNew = createdTargetIds.some((id) => !baselineMap.has(id));
      for (const [id, target] of snapMap) {
        if (!baselineMap.has(id)) {
          sawNew = true;
          await recordTargetWindow(id, target);
        }
      }
      if (sawNew && firstNewSeenAt === null) {
        firstNewSeenAt = Date.now();
      }
      if (firstNewSeenAt !== null) {
        const elapsedSettle = Date.now() - firstNewSeenAt;
        if (elapsedSettle >= settleMs) break;
        await new Promise((r) => setTimeout(r, Math.min(pollIntervalMs, Math.max(10, settleMs - elapsedSettle))));
        continue;
      }
      if (Date.now() >= deadline) {
        break;
      }
      await new Promise((r) => setTimeout(r, pollIntervalMs));
    }

    for (const id of createdTargetIds) {
      if (!baselineMap.has(id)) await recordTargetWindow(id, null);
    }

    return assertExactNewTabTimeline({
      beforeTargets: baselineList,
      snapshots,
      createdTargetIds,
      destroyedTargetIds,
      expectedWindowId,
      windowIdByTargetId,
    });
  } finally {
    if (typeof unsubscribe === "function") {
      try {
        await unsubscribe();
      } catch {}
    }
  }
}

export function assertDistinctShots(shots) {
  if (!Array.isArray(shots)) {
    throw new Error("INVALID_SHOTS: shots must be an array");
  }
  const seen = new Set();
  for (const shot of shots) {
    const shotPath =
      typeof shot?.path === "string" && shot.path.trim().length > 0
        ? shot.path.trim()
        : typeof shot?.file === "string" && shot.file.trim().length > 0
          ? shot.file.trim()
          : "";
    if (!shotPath) {
      throw new Error("INVALID_SHOTS: screenshot entry missing path");
    }
    if (!Number.isFinite(shot.bytes) || shot.bytes <= 0) {
      throw new Error(`INVALID_SHOTS: screenshot ${shotPath} has non-positive bytes (${shot.bytes})`);
    }
    if (typeof shot.sha256 !== "string" || !/^[0-9a-f]{64}$/i.test(shot.sha256)) {
      throw new Error(`INVALID_SHOTS: screenshot ${shotPath} missing valid SHA-256`);
    }
    const key = shot.sha256.toLowerCase();
    if (seen.has(key)) {
      throw new Error(`DUPLICATE_SCREENSHOT_HASH: expected distinct screenshot SHA-256 hashes, duplicate ${key} at ${shotPath}`);
    }
    seen.add(key);
  }
}

export function parseUnixPsSnapshot(stdout, commStdout = "") {
  if (typeof stdout !== "string") {
    throw new Error("INVALID_TELEMETRY: ps stdout must be a string");
  }
  const commByPid = new Map();
  if (typeof commStdout === "string" && commStdout.trim().length > 0) {
    for (const rawLine of commStdout.split(/\r?\n/)) {
      const m = rawLine.trim().match(/^(\d+)\s+(.+)$/);
      if (!m) continue;
      const pid = Number(m[1]);
      if (!Number.isInteger(pid) || pid <= 0) continue;
      const comm = m[2].trim();
      const base = comm.split(/[\\/]/).pop() || comm;
      commByPid.set(pid, base);
    }
  }
  const rows = [];
  for (const rawLine of stdout.split(/\r?\n/)) {
    const line = rawLine.trim();
    if (!line) continue;
    const tokens = line.split(/\s+/);
    if (tokens.length < 3) continue;
    const pid = Number(tokens[0]);
    const ppid = Number(tokens[1]);
    if (!Number.isInteger(pid) || pid <= 0 || !Number.isInteger(ppid) || ppid < 0) {
      continue;
    }
    // Strict 4-column header schema: pid ppid pgid rss lstart[5] args...
    // Never fall back to reading pgid as rssKb when the rss column is blank/missing.
    let lstartIdx = -1;
    for (let i = 2; i <= Math.min(4, tokens.length - 5); i++) {
      if (/^\d{2}:\d{2}:\d{2}$/.test(tokens[i + 3]) && /^\d{4}$/.test(tokens[i + 4])) {
        lstartIdx = i;
        break;
      }
    }
    if (lstartIdx === 4) {
      const parsedPgid = Number(tokens[2]);
      const parsedRss = Number(tokens[3]);
      const pgid = Number.isInteger(parsedPgid) && parsedPgid >= 0 ? parsedPgid : null;
      const rssKb = Number.isInteger(parsedRss) && parsedRss >= 0 ? parsedRss : null;
      const startKey = tokens.slice(4, 9).join(" ");
      const args = tokens.slice(9).join(" ");
      rows.push({ pid, ppid, pgid, rssKb, startKey, name: commByPid.get(pid) || "", args });
    } else if (lstartIdx === 3) {
      // Blank rss column (tokens[2] is pgid, not rss): preserve row with rssKb=null so browser-tree checks fail loud.
      const parsedPgid = Number(tokens[2]);
      const pgid = Number.isInteger(parsedPgid) && parsedPgid >= 0 ? parsedPgid : null;
      const startKey = tokens.slice(3, 8).join(" ");
      const args = tokens.slice(8).join(" ");
      rows.push({ pid, ppid, pgid, rssKb: null, startKey, name: commByPid.get(pid) || "", args });
    } else {
      rows.push({
        pid,
        ppid,
        pgid: null,
        rssKb: null,
        startKey: "",
        name: commByPid.get(pid) || "",
        args: tokens.slice(2).join(" "),
      });
    }
  }
  if (rows.length === 0) {
    throw new Error("INVALID_TELEMETRY: ps snapshot parsed 0 valid process rows");
  }
  return rows;
}

export function parseWinProcessSnapshot(stdout) {
  if (typeof stdout !== "string" || stdout.trim().length === 0) {
    throw new Error("INVALID_TELEMETRY: empty Windows process snapshot");
  }
  let parsed;
  try {
    parsed = JSON.parse(stdout);
  } catch (err) {
    throw new Error(`INVALID_TELEMETRY: failed to parse Windows process snapshot JSON: ${err.message}`);
  }
  const list = Array.isArray(parsed) ? parsed : [parsed];
  const rows = [];
  for (const item of list) {
    if (!item || typeof item !== "object") continue;
    const pid = Number(item.pid);
    const ppid = Number(item.ppid);
    if (!Number.isInteger(pid) || pid <= 0 || !Number.isInteger(ppid) || ppid < 0) {
      continue;
    }
    const hasRss = item.rssBytes !== undefined && item.rssBytes !== null && item.rssBytes !== "";
    const rssBytes = hasRss ? Number(item.rssBytes) : Number.NaN;
    const rssKb = Number.isFinite(rssBytes) && rssBytes >= 0 ? Math.round(rssBytes / 1024) : null;
    const startKey = typeof item.startKey === "string" ? item.startKey.trim() : "";
    rows.push({
      pid,
      ppid,
      pgid: null,
      rssKb,
      startKey,
      name: typeof item.name === "string" ? item.name.trim() : "",
      args: typeof item.args === "string" ? item.args : "",
    });
  }
  if (rows.length === 0) {
    throw new Error("INVALID_TELEMETRY: Windows process snapshot parsed 0 valid process rows");
  }
  return rows;
}

export function collectProcessTree(snapshot, rootPid, { rootPgid = null, runnerPgid = null } = {}) {
  if (!Array.isArray(snapshot) || snapshot.length === 0) {
    throw new Error("INVALID_TELEMETRY: process snapshot is empty");
  }
  if (!Number.isInteger(rootPid) || rootPid <= 0) {
    throw new Error(`INVALID_TELEMETRY: invalid rootPid ${rootPid}`);
  }
  const byPid = new Map();
  const children = new Map();
  for (const row of snapshot) {
    byPid.set(row.pid, row);
    if (!children.has(row.ppid)) children.set(row.ppid, []);
    children.get(row.ppid).push(row.pid);
  }
  if (!byPid.has(rootPid)) {
    throw new Error(`INVALID_TELEMETRY: root PID ${rootPid} not found in live process snapshot`);
  }
  const seen = new Set();
  const queue = [rootPid];
  const members = [];
  let totalKb = 0;
  let missingTelemetry = false;
  while (queue.length > 0) {
    const pid = queue.shift();
    if (seen.has(pid)) continue;
    seen.add(pid);
    const row = byPid.get(pid);
    if (!row) continue;
    members.push(row);
    if (typeof row.rssKb === "number" && Number.isFinite(row.rssKb) && row.rssKb >= 0) {
      totalKb += row.rssKb;
    } else {
      missingTelemetry = true;
    }
    const parentMs = parseStartKeyMs(row.startKey);
    for (const childPid of children.get(pid) || []) {
      const childRow = byPid.get(childPid);
      if (!childRow || childPid === pid) continue;
      // On Windows, a stale creating PPID can collide with a younger root/parent PID; exclude older unrelated processes.
      const childMs = parseStartKeyMs(childRow.startKey);
      if (parentMs !== null && childMs !== null && childMs < parentMs) continue;
      queue.push(childPid);
    }
  }
  // On POSIX with dedicated process group, also include any live members in rootPgid (e.g. reparented children).
  if (Number.isInteger(rootPgid) && rootPgid > 0 && rootPgid !== runnerPgid) {
    for (const row of snapshot) {
      if (row.pgid === rootPgid && !seen.has(row.pid)) {
        seen.add(row.pid);
        members.push(row);
        if (typeof row.rssKb === "number" && Number.isFinite(row.rssKb) && row.rssKb >= 0) {
          totalKb += row.rssKb;
        } else {
          missingTelemetry = true;
        }
      }
    }
  }
  return {
    rootPid,
    rootPgid: byPid.get(rootPid)?.pgid ?? rootPgid ?? null,
    procCount: members.length,
    rssMB: missingTelemetry ? Number.NaN : Number((totalKb / 1024).toFixed(1)),
    members,
  };
}

export function assertValidProcessTreeMetrics(metrics) {
  if (!metrics || typeof metrics !== "object") {
    throw new Error("INVALID_TELEMETRY: missing process tree metrics");
  }
  if (!Number.isInteger(metrics.procCount) || metrics.procCount <= 0) {
    throw new Error(`INVALID_TELEMETRY: procCount must be > 0, got ${metrics.procCount}`);
  }
  if (!Array.isArray(metrics.members) || metrics.members.length !== metrics.procCount) {
    throw new Error("INVALID_TELEMETRY: process tree members mismatch procCount");
  }
  for (const member of metrics.members) {
    if (!Number.isInteger(member?.pid) || member.pid <= 0) {
      throw new Error(`INVALID_TELEMETRY: process tree member missing valid pid: ${JSON.stringify(member)}`);
    }
    if (typeof member?.startKey !== "string" || member.startKey.trim().length === 0) {
      throw new Error(`INVALID_TELEMETRY: process tree member PID ${member.pid} missing startKey`);
    }
    if (typeof member?.rssKb !== "number" || !Number.isFinite(member.rssKb) || member.rssKb < 0) {
      throw new Error(`INVALID_TELEMETRY: process tree member PID ${member.pid} missing valid rssKb/WorkingSetSize`);
    }
  }
  const root = metrics.members.find((m) => m.pid === metrics.rootPid);
  if (!root) {
    throw new Error(`INVALID_TELEMETRY: root PID ${metrics.rootPid} missing from members`);
  }
  if (!Number.isFinite(metrics.rssMB) || metrics.rssMB <= 0) {
    throw new Error(`INVALID_TELEMETRY: rssMB must be > 0, got ${metrics.rssMB}`);
  }
  return metrics;
}

export function isIgnorableBackgroundHelper(proc) {
  if (!proc || typeof proc !== "object") return false;
  const args = typeof proc.args === "string" ? proc.args.trim() : "";
  if (/(^|\s)--type=|(^|\s)--remote-debugging-port=/.test(args)) {
    return false;
  }
  const helperRe = /^(chrome_)?crashpad_handler(\.exe)?$|^zan-updater(\.exe)?$/i;
  const name = typeof proc.name === "string" ? proc.name.trim() : "";
  if (name.length > 0) {
    if (helperRe.test(name)) return true;
    // Linux comm truncates to 15 bytes ("chrome_crashpad" / "crashpad_handle"); confirm via executable path in args.
    if (!/^(chrome_crashpad|crashpad_handle)$/i.test(name)) return false;
  }
  if (!args) return false;
  const execPart = args.split(/\s+-/)[0].trim();
  if (!execPart || execPart.includes(" /") || execPart.includes(" ./")) return false;
  const base = execPart.replace(/^["']|["']$/g, "").split(/[\\/]/).pop() || "";
  return helperRe.test(base);
}

function normalizePathForCompare(p, caseInsensitive = false) {
  if (typeof p !== "string") return "";
  let s = p.trim();
  if (!s) return "";
  s = s.replace(/[\\/]+/g, "/");
  if (s.length > 1 && !/^[a-z]:\/$/i.test(s)) {
    s = s.replace(/\/+$/, "");
  }
  return caseInsensitive ? s.toLowerCase() : s;
}

export function extractUserDataDirValues(args) {
  if (typeof args !== "string" || !args.includes("--user-data-dir")) return [];
  const results = [];
  // Matches whole-argument quoting ("--user-data-dir=C:\QA User\data"), value quoting (--user-data-dir="..."),
  // and unquoted or space-separated forms (--user-data-dir=/tmp/qa, --user-data-dir /tmp/qa).
  const re =
    /(?:^|\s)(?:"--user-data-dir=([^"]+)"|'--user-data-dir=([^']+)'|--user-data-dir(?:=|\s+)(?:"([^"]+)"|'([^']+)'|(\S+)))/g;
  let m;
  while ((m = re.exec(args)) !== null) {
    const val = m[1] ?? m[2] ?? m[3] ?? m[4] ?? m[5] ?? "";
    if (val) results.push(val);
  }
  return results;
}

function parseStartKeyMs(startKey) {
  if (typeof startKey !== "string" || startKey.trim().length === 0) return null;
  const ms = Date.parse(startKey);
  return Number.isFinite(ms) ? ms : null;
}

function memberKey(m) {
  return `${m.pid}:${m.startKey}`;
}

export function findResidualProcesses(
  beforeMembers,
  afterSnapshot,
  { profileDir = "", runnerPid = -1, rootPgid = null, runnerPgid = null, platform = process.platform } = {},
) {
  if (!Array.isArray(beforeMembers) || beforeMembers.length === 0) {
    throw new Error("INVALID_TELEMETRY: beforeMembers must be a non-empty array");
  }
  if (!Array.isArray(afterSnapshot)) {
    throw new Error("INVALID_TELEMETRY: afterSnapshot must be an array");
  }
  const beforeKeys = new Set();
  const beforePids = new Set();
  for (const m of beforeMembers) {
    if (!Number.isInteger(m?.pid) || typeof m?.startKey !== "string" || m.startKey.trim().length === 0) {
      throw new Error(`INVALID_TELEMETRY: captured process member missing pid/startKey: ${JSON.stringify(m)}`);
    }
    beforeKeys.add(memberKey(m));
    beforePids.add(m.pid);
  }
  const winLike = platform === "win32" || /^[a-z]:[\\/]/i.test(profileDir);
  const normProfile = normalizePathForCompare(profileDir, winLike);
  const hasKernelProcessGroup = Number.isInteger(rootPgid) && rootPgid > 0 && rootPgid !== runnerPgid;

  const residualBrowser = [];
  const residualHelpers = [];
  const seenPids = new Set();

  for (const p of afterSnapshot) {
    if (!p || !Number.isInteger(p.pid) || seenPids.has(p.pid)) continue;
    const hasStartKey = typeof p.startKey === "string" && p.startKey.trim().length > 0;
    if (!hasStartKey && (beforePids.has(p.pid) || beforePids.has(p.ppid))) {
      throw new Error(
        `INVALID_TELEMETRY: cannot verify residual status for PID ${p.pid} (ppid=${p.ppid}) without startKey`,
      );
    }
    const identityMatch = hasStartKey && beforeKeys.has(memberKey(p));
    const pgidMatch = hasKernelProcessGroup && p.pid !== runnerPid && Number.isInteger(p.pgid) && p.pgid === rootPgid;
    const profileMatch =
      Boolean(normProfile) &&
      p.pid !== runnerPid &&
      extractUserDataDirValues(p.args).some((v) => normalizePathForCompare(v, winLike) === normProfile);
    if (!identityMatch && !pgidMatch && !profileMatch) continue;
    seenPids.add(p.pid);
    const entry = {
      pid: p.pid,
      pgid: p.pgid ?? null,
      startKey: p.startKey || "",
      name: p.name || "",
      args: p.args || "",
    };
    if (isIgnorableBackgroundHelper(entry)) {
      residualHelpers.push(entry);
    } else {
      residualBrowser.push(entry);
    }
  }
  return { hasKernelProcessGroup, residualBrowser, residualHelpers };
}

export function assertNoResidualProcessTree(beforeMembers, afterSnapshot, opts = {}) {
  const { hasKernelProcessGroup, residualBrowser, residualHelpers } = findResidualProcesses(
    beforeMembers,
    afterSnapshot,
    opts,
  );
  if (residualBrowser.length > 0) {
    const summary = residualBrowser.map((p) => `${p.pid}(${p.name || p.args.slice(0, 60)})`).join(", ");
    throw new Error(`RESIDUAL_PROCESS_TREE: ${residualBrowser.length} browser process(es) still alive after clean shutdown: ${summary}`);
  }
  const helperInOriginalPgid =
    hasKernelProcessGroup &&
    residualHelpers.some((h) => Number.isInteger(h.pgid) && h.pgid === opts.rootPgid);
  const originalProcessGroupCleared = hasKernelProcessGroup && !helperInOriginalPgid;
  const status = !hasKernelProcessGroup
    ? "UNVERIFIED_NO_JOB_OBJECT"
    : originalProcessGroupCleared
      ? "ORIGINAL_PGID_CLEARED"
      : "ORIGINAL_PGID_HELPERS_ONLY";
  // Clearing the spawned POSIX PGID proves no member remains in the original process group,
  // but cannot rule out a late child that detached into a new session/PGID via setsid().
  // Keep full-tree absolute count null and absoluteResidualVerified false on both OSes.
  return {
    hasKernelProcessGroup,
    originalProcessGroupCleared,
    absoluteResidualVerified: false,
    status,
    mechanism: hasKernelProcessGroup ? "posix_pgid_and_identity" : "known_identity_and_profile_only",
    residualCount: null,
    knownResidualCount: 0,
    residualHelpers,
  };
}

const WIN_PS_SNAPSHOT_CMD =
  "$rows = @(Get-CimInstance Win32_Process | ForEach-Object { " +
  "$c = if ($_.CreationDate) { $_.CreationDate.ToUniversalTime().ToString('o') } else { '' }; " +
  "$rss = if ($null -ne $_.WorkingSetSize) { [int64]$_.WorkingSetSize } else { $null }; " +
  "[pscustomobject]@{ pid = [int]$_.ProcessId; ppid = [int]$_.ParentProcessId; rssBytes = $rss; startKey = $c; name = [string]$_.Name; args = [string]$_.CommandLine } " +
  "}); ConvertTo-Json -Compress -Depth 3 $rows";

const WIN32_SNAPSHOT_SCRIPT = path.join(SCRIPT_DIR, "win32_process_snapshot.py");
const PROCESS_SNAPSHOT_EXEC_OPTS = { encoding: "utf8", timeout: 15000, maxBuffer: 16 * 1024 * 1024 };

// Windows process snapshot straight from the Win32 kernel APIs (win32_process_snapshot.py) instead of a cold
// PowerShell 5.1 + WMI round trip per sample, which stalls past the timeout while Chromium spawns its process tree.
// `python` (runCli's --input-python) is used as given; otherwise python, then python3. Only a missing interpreter
// (ENOENT) falls back to the PowerShell/CIM query; a snapshot script that ran and failed or timed out throws.
export function captureWinProcessSnapshot({ python = "", execFile = execFileSync } = {}) {
  for (const exe of python ? [python] : ["python", "python3"]) {
    let out;
    try {
      out = execFile(exe, ["-I", "-B", WIN32_SNAPSHOT_SCRIPT], PROCESS_SNAPSHOT_EXEC_OPTS);
    } catch (err) {
      if (err?.code === "ENOENT") continue;
      throw new Error(`INVALID_TELEMETRY: Win32 process snapshot via ${exe} failed: ${err?.message || err}`);
    }
    return parseWinProcessSnapshot(out);
  }
  const out = execFile("powershell", ["-NoProfile", "-Command", WIN_PS_SNAPSHOT_CMD], PROCESS_SNAPSHOT_EXEC_OPTS);
  return parseWinProcessSnapshot(out);
}

function captureSystemProcessSnapshot({ python = "" } = {}) {
  if (process.platform === "win32") {
    return captureWinProcessSnapshot({ python });
  }
  const unixOpts = { ...PROCESS_SNAPSHOT_EXEC_OPTS, env: { ...process.env, LC_ALL: "C" } };
  const out = execFileSync("ps", ["-axo", "pid=,ppid=,pgid=,rss=,lstart=,args="], unixOpts);
  const commOut = execFileSync("ps", ["-axo", "pid=,comm="], unixOpts);
  return parseUnixPsSnapshot(out, commOut);
}

function hasValidStartKey(row) {
  return typeof row?.startKey === "string" && row.startKey.trim().length > 0;
}

function hasValidRssKb(row) {
  return typeof row?.rssKb === "number" && Number.isFinite(row.rssKb) && row.rssKb >= 0;
}

// A short-lived child that exits between the Toolhelp snapshot and OpenProcess leaves a row with no
// startKey/rssKb (kept on purpose to preserve parent links). Only that tear is retryable: the root must be
// present and complete, and only non-root members may be missing telemetry.
function isTransientChildTear(metrics, rootPid) {
  const members = Array.isArray(metrics?.members) ? metrics.members : [];
  const root = members.find((m) => m?.pid === rootPid);
  if (!root || !hasValidStartKey(root) || !hasValidRssKb(root)) return false;
  return members.some((m) => m?.pid !== rootPid && (!hasValidStartKey(m) || !hasValidRssKb(m)));
}

export function measureProcessTree(
  rootPid,
  { python = "", captureSnapshot = null, maxAttempts = 3, retryDelayMs = 25, ...opts } = {},
) {
  const capture = typeof captureSnapshot === "function" ? captureSnapshot : () => captureSystemProcessSnapshot({ python });
  const attempts = Math.max(1, Math.trunc(Number(maxAttempts)) || 1);
  for (let attempt = 1; ; attempt += 1) {
    // Collector failures and a missing root throw here and are never retried.
    const metrics = collectProcessTree(capture(), rootPid, opts);
    try {
      return assertValidProcessTreeMetrics(metrics);
    } catch (err) {
      if (attempt >= attempts || !isTransientChildTear(metrics, rootPid)) throw err;
    }
    if (retryDelayMs > 0) {
      Atomics.wait(new Int32Array(new SharedArrayBuffer(4)), 0, 0, retryDelayMs);
    }
  }
}

export async function waitForNoResidualProcesses(
  beforeMembers,
  {
    profileDir = "",
    runnerPid = process.pid,
    rootPgid = null,
    runnerPgid = null,
    platform = process.platform,
    python = "",
    captureSnapshot = () => captureSystemProcessSnapshot({ python }),
    timeoutMs = RESIDUAL_POLL_TIMEOUT_MS,
    intervalMs = RESIDUAL_POLL_INTERVAL_MS,
  } = {},
) {
  let effectiveRunnerPgid = runnerPgid;
  const deadline = Date.now() + timeoutMs;
  while (true) {
    // Never swallow collector failures: any snapshot error immediately fails as INVALID_TELEMETRY.
    let snap;
    try {
      snap = captureSnapshot();
    } catch (err) {
      throw new Error(`INVALID_TELEMETRY: residual process snapshot failed: ${err?.message || err}`);
    }
    if (effectiveRunnerPgid === null) {
      const runnerRow = snap.find((r) => r.pid === runnerPid);
      if (runnerRow && Number.isInteger(runnerRow.pgid)) effectiveRunnerPgid = runnerRow.pgid;
    }
    const opts = { profileDir, runnerPid, rootPgid, runnerPgid: effectiveRunnerPgid, platform };
    const { residualBrowser } = findResidualProcesses(beforeMembers, snap, opts);
    if (residualBrowser.length === 0) {
      return assertNoResidualProcessTree(beforeMembers, snap, opts);
    }
    if (Date.now() >= deadline) {
      return assertNoResidualProcessTree(beforeMembers, snap, opts);
    }
    await new Promise((r) => setTimeout(r, intervalMs));
  }
}

function startFixtureServer() {
  return new Promise((resolve, reject) => {
    const server = http.createServer((req, res) => {
      const url = new URL(req.url || "/", "http://127.0.0.1");
      const page = url.searchParams.get("page") || "home";
      res.writeHead(200, { "content-type": "text/html; charset=utf-8" });
      res.end(
        `<!doctype html><html><head><title>Zan Native E2E - ${page}</title></head>` +
          `<body style="font-family:system-ui;padding:24px"><h1 id="heading">Zan Native GPU ${page}</h1>` +
          `<p id="marker">${page}</p></body></html>`,
      );
    });
    server.listen(0, "127.0.0.1", () => {
      const addr = server.address();
      resolve({ server, port: addr.port });
    });
    server.on("error", reject);
  });
}

function pickFreePort() {
  return new Promise((resolve, reject) => {
    const srv = http.createServer();
    srv.listen(0, "127.0.0.1", () => {
      const addr = srv.address();
      srv.close(() => resolve(addr.port));
    });
    srv.on("error", reject);
  });
}

async function fetchJson(url) {
  const res = await fetch(url);
  if (!res.ok) throw new Error(`HTTP ${res.status} for ${url}`);
  return res.json();
}

async function waitFor(fn, timeoutMs = 15000, label = "condition") {
  const start = Date.now();
  let lastErr;
  while (Date.now() - start < timeoutMs) {
    try {
      const val = await fn();
      if (val) return val;
    } catch (err) {
      lastErr = err;
    }
    await new Promise((r) => setTimeout(r, 150));
  }
  throw new Error(`Timed out waiting for ${label}${lastErr ? `: ${lastErr.message}` : ""}`);
}

export function buildLaunchArgs(profileDir, cdpPort, url, { invarLib = "", platform = process.platform } = {}) {
  // CRITICAL (Stage 3C): Do NOT pass --zan-invar-ui or --zan-shell-dir.
  // Native GPU UI must activate by default with zero React WebUI targets.
  const launchArgs = [
    `--user-data-dir=${profileDir}`,
    `--remote-debugging-port=${cdpPort}`,
    "--no-first-run",
    "--zan-no-onboarding",
    "--no-default-browser-check",
    "--disable-default-apps",
    "--no-proxy-server",
    "--window-size=1280,820",
    ...(platform === "win32" ? ["--use-angle=d3d11-warp", "--ignore-gpu-blocklist"] : []),
    ...(platform === "darwin" ? ["--use-mock-keychain"] : []),
    ...(invarLib ? [`--zan-invar-lib=${invarLib}`] : []),
    url,
  ];
  assertZeroZanUiSwitches(launchArgs);
  return launchArgs;
}

export function buildChromiumSpawnEnv(runId, profileDir, { baseEnv = process.env, disableCrashUpload = "1" } = {}) {
  const database = path.join(profileDir, "Crashpad");
  const env = { ...baseEnv, ZAN_E2E_RUN_ID: runId, BREAKPAD_DUMP_LOCATION: database };
  if (disableCrashUpload === null || disableCrashUpload === undefined || disableCrashUpload === false) {
    delete env.ZAN_DISABLE_CRASH_UPLOAD;
  } else {
    env.ZAN_DISABLE_CRASH_UPLOAD = String(disableCrashUpload === true ? "1" : disableCrashUpload);
  }
  return env;
}

function spawnChromium(chromiumBin, launchArgs, runId, profileDir, { disableCrashUpload = "1" } = {}) {
  const database = path.join(profileDir, "Crashpad");
  fs.mkdirSync(database, { recursive: true });
  assertZeroZanUiSwitches(launchArgs);
  const detached = process.platform !== "win32";
  const child = spawn(chromiumBin, launchArgs, {
    stdio: ["ignore", "pipe", "pipe"],
    detached,
    env: buildChromiumSpawnEnv(runId, profileDir, { disableCrashUpload }),
  });
  let stderrTail = "";
  child.stderr.on("data", (d) => {
    stderrTail = (stderrTail + d.toString()).slice(-2000);
  });
  const exitPromise = new Promise((resolve) => {
    child.once("exit", (code, signal) => resolve({ code: code ?? -1, signal: signal || null }));
  });
  return { child, detached, rootPgid: detached ? child.pid : null, exitPromise, getStderr: () => stderrTail };
}

function writeManifestPair(shotsDir, runDir, payload) {
  if (!shotsDir) return null;
  const serialized = `${JSON.stringify(payload, null, 2)}\n`;
  if (runDir) {
    fs.mkdirSync(runDir, { recursive: true });
    fs.writeFileSync(path.join(runDir, "evidence-manifest.json"), serialized);
  }
  const latestPath = path.join(shotsDir, "evidence-manifest.json");
  fs.mkdirSync(shotsDir, { recursive: true });
  fs.writeFileSync(latestPath, serialized);
  return runDir ? path.join(runDir, "evidence-manifest.json") : latestPath;
}

async function runCli(argv = process.argv.slice(2)) {
  function flag(name, fallback = "") {
    const idx = argv.indexOf(name);
    if (idx >= 0 && idx + 1 < argv.length) return argv[idx + 1];
    const pref = argv.find((a) => a.startsWith(`${name}=`));
    return pref ? pref.slice(name.length + 1) : fallback;
  }

  const runId = `run-${new Date().toISOString().replace(/[:.]/g, "-")}-${crypto.randomBytes(4).toString("hex")}`;
  const startedAt = new Date().toISOString();
  const chromiumBin = flag("--chromium-bin") ? path.resolve(flag("--chromium-bin")) : "";
  const invarLib = flag("--invar-lib") ? path.resolve(flag("--invar-lib")) : "";
  const shotsDir = flag("--shots-dir") ? path.resolve(flag("--shots-dir")) : "";
  const persistedFixture = argv.includes("--persisted-store-fixture");
  const runDir = shotsDir ? path.join(shotsDir, runId) : "";

  if (shotsDir) {
    writeManifestPair(shotsDir, runDir, {
      ok: false,
      runId,
      status: "RUNNING",
      startedAt,
      chromiumBin: chromiumBin || null,
    });
  }

  let tmpRoot = "";
  let server = null;
  let activeRun = null;
  let pageCdp = null;
  let browserCdp = null;

  try {
    if (!chromiumBin || !fs.existsSync(chromiumBin)) {
      throw new Error(`Missing real Chromium binary at ${chromiumBin || "(unset --chromium-bin)"}`);
    }
    assertNativeGpuHost(chromiumBin, process.platform);
    if (invarLib) {
      assertNativeInvarLib(invarLib, process.platform);
    }

    tmpRoot = fs.mkdtempSync(path.join(os.tmpdir(), "zan-native-e2e-"));
    const tmpProfileDir = path.join(tmpRoot, "user-data");
    const checkCrashpad = (pid) => execFileSync(flag("--input-python", "python3"), [
      path.resolve(SCRIPT_DIR, "../../ui/scripts/real_browser/crashpad.py"), tmpProfileDir,
      ...(pid ? [String(pid)] : []),
    ], { stdio: "inherit", timeout: 20000 });
    fs.mkdirSync(tmpProfileDir, { recursive: true });

    if (persistedFixture) {
      const zanDir = path.join(tmpProfileDir, "Zan");
      const profDir = path.join(zanDir, "profiles");
      fs.mkdirSync(profDir, { recursive: true });
      fs.writeFileSync(
        path.join(zanDir, "global.json"),
        JSON.stringify({
          spaces: [
            { id: "sp-home", name: "Home", profileId: "Default" },
            { id: "sp-fixture", name: FIXTURE_SPACE_NAME, profileId: "Default" },
          ],
        }),
      );
      fs.writeFileSync(
        path.join(profDir, "Default.json"),
        JSON.stringify({
          favorites: [{ id: "fav-1", title: FIXTURE_FAV_TITLE, url: "https://example.com/" }],
          folders: [],
          archivedTabs: [],
        }),
      );
    }

    const fixture = await startFixtureServer();
    server = fixture.server;
    const httpPort = fixture.port;
    const startUrl = `http://127.0.0.1:${httpPort}/?page=home`;
    const nextUrl = `http://127.0.0.1:${httpPort}/?page=docs`;

    // --- Boot #1: Zero-flag default native GPU verification ---
    const cdpPort1 = await pickFreePort();
    activeRun = spawnChromium(chromiumBin, buildLaunchArgs(tmpProfileDir, cdpPort1, startUrl, { invarLib }), runId, tmpProfileDir);

    const versionInfo = await waitFor(
      () => fetchJson(`http://127.0.0.1:${cdpPort1}/json/version`),
      20000,
      "CDP /json/version",
    );
    const browserVersion = assertValidBrowserVersion(versionInfo);
    const targetsUrl1 = `http://127.0.0.1:${cdpPort1}/json/list`;
    const pageTarget = await waitFor(async () => {
      const list = await fetchJson(targetsUrl1);
      return list.find((t) => t.type === "page" && typeof t.url === "string" && t.url.includes("page=home"));
    }, 20000, "initial native web page target");

    const allTargets = await fetchJson(targetsUrl1);
    const zanShellTargets = allTargets.filter(
      (t) => typeof t.url === "string" && t.url.startsWith("chrome://zan-shell.top-chrome"),
    ).length;
    if (zanShellTargets !== 0) {
      throw new Error(`Expected 0 legacy React zan-shell WebUI targets, got ${zanShellTargets}`);
    }

    browserCdp = new CdpClient(versionInfo.webSocketDebuggerUrl);
    await browserCdp.connect({ enablePageDomains: false });
    const winInfo = await browserCdp.send("Browser.getWindowForTarget", { targetId: pageTarget.id });
    const expectedWindowId = winInfo?.windowId;
    if (!Number.isInteger(expectedWindowId)) {
      throw new Error(`INVALID_WINDOW_BINDING: Browser.getWindowForTarget returned ${JSON.stringify(winInfo)}`);
    }

    pageCdp = new CdpClient(pageTarget.webSocketDebuggerUrl);
    await pageCdp.connect({ enablePageDomains: true });
    const initialMarker = await waitFor(
      () => pageCdp.eval("document.getElementById('marker')?.textContent || ''"),
      10000,
      "initial fixture DOM",
    );
    if (initialMarker !== "home") {
      throw new Error(`Unexpected initial marker: ${initialMarker}`);
    }

    // Positive proof that Pion + Invar native GPU sidebar actually mounted and is live in OS AX/UIA.
    const nativeInput = { python: flag("--input-python") };
    const axOptsHome = { ...nativeInput, windowTitle: "Zan Native E2E - home" };
    checkCrashpad(activeRun.child.pid);
    const axNodesBoot1 = await waitForNativeAxLabel(activeRun.child.pid, "Address Bar", 15000, axOptsHome);
    if (!hasNativeAxLabel(axNodesBoot1, "New Tab")) {
      await waitForNativeAxLabel(activeRun.child.pid, "New Tab", 10000, axOptsHome);
    }
    await waitForNativeAxLabel(activeRun.child.pid, "Zan Native E2E - home", 10000, axOptsHome);

    let persistedUiVerifiedBoot1 = false;
    if (persistedFixture) {
      await waitForNativeAxLabel(activeRun.child.pid, FIXTURE_FAV_TITLE, 10000, axOptsHome);
      await waitForNativeAxLabel(activeRun.child.pid, `Space ${FIXTURE_SPACE_NAME}`, 10000, axOptsHome);
      persistedUiVerifiedBoot1 = true;
    }

    const pageShots = [];
    if (runDir) {
      pageShots.push(await pageCdp.screenshot(path.join(runDir, "01_home_page.png")));
    }

    await pageCdp.send("Page.navigate", { url: nextUrl });
    const nextMarker = await waitFor(
      async () => {
        const m = await pageCdp.eval("document.getElementById('marker')?.textContent || ''");
        return m === "docs" ? m : null;
      },
      10000,
      "navigated fixture DOM",
    );
    if (nextMarker !== "docs") {
      throw new Error(`Unexpected navigated marker: ${nextMarker}`);
    }
    if (runDir) {
      pageShots.push(await pageCdp.screenshot(path.join(runDir, "02_docs_page.png")));
      assertDistinctShots(pageShots);
    }
    if (pageCdp.errors.length > 0) {
      throw new Error(`Uncaught runtime exceptions on fixture page: ${JSON.stringify(pageCdp.errors)}`);
    }

    // Real window-scoped native GPU UI interaction: wait for window AX title sync,
    // enable CDP discovery FIRST so pre-existing tabs are in the post-discovery baseline,
    // then trigger press and verify exact +1 page target in expectedWindowId.
    const axOptsDocs = { ...nativeInput, windowTitle: "Zan Native E2E - docs" };
    await waitForNativeAxLabel(activeRun.child.pid, "Zan Native E2E - docs", 10000, axOptsDocs);
    const nativeNewTabAction = await observeExactNewTabAction({
      expectedWindowId,
      settleMs: NEW_TAB_SETTLE_MS,
      timeoutMs: 10000,
      pollTargets: () => fetchJson(targetsUrl1),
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
      trigger: async () => {
        pressNativeAxLabel(activeRun.child.pid, "New Tab", axOptsDocs);
        if (argv.includes("--address-panel")) {
          await waitForNativeAxLabel(activeRun.child.pid, "Omnibox Suggestions", 10000, nativeInput);
          execFileSync(flag("--input-python", "python3"), [
            path.resolve(SCRIPT_DIR, "../../ui/scripts/real_browser/submit_address.py"),
            String(activeRun.child.pid), startUrl,
          ], { timeout: 10000, stdio: "inherit" });
        }
      },
    });

    if (argv.includes("--address-panel")) {
      await waitFor(async () => (await fetchJson(targetsUrl1)).some(
        t => t.id === nativeNewTabAction.addedTargetId && t.url === startUrl),
        10000, "address submitted to newly created tab");
    }
    const targetsAfter = await fetchJson(targetsUrl1);
    const zanShellTargetsAfter = targetsAfter.filter(
      (t) => typeof t.url === "string" && t.url.startsWith("chrome://zan-shell.top-chrome"),
    ).length;
    if (zanShellTargetsAfter !== 0) {
      throw new Error(`Expected 0 legacy WebUI targets after navigation/action, got ${zanShellTargetsAfter}`);
    }

    const mem = measureProcessTree(activeRun.child.pid, { ...nativeInput, rootPgid: activeRun.rootPgid });
    const boot1RootPgid = activeRun.rootPgid;
    pageCdp.close();
    pageCdp = null;
    browserCdp.close();
    browserCdp = null;

    const exit1 = await closeBrowserGracefully(
      versionInfo.webSocketDebuggerUrl,
      activeRun.child,
      activeRun.exitPromise,
    );
    if (exit1.code !== 0) {
      throw new Error(`Expected clean Chromium boot #1 exit code 0, got ${JSON.stringify(exit1)}`);
    }
    activeRun = null;
    checkCrashpad();
    const boot1Residual = await waitForNoResidualProcesses(mem.members, {
      profileDir: tmpProfileDir,
      runnerPid: process.pid,
      rootPgid: boot1RootPgid,
      ...nativeInput,
    });

    // --- Boot #2 (when --persisted-store-fixture): verify store survives restart in live native UI ---
    let persistedUiVerifiedRestart = false;
    let restartExitCode = null;
    let boot2Residual = null;
    if (persistedFixture) {
      const cdpPort2 = await pickFreePort();
      activeRun = spawnChromium(chromiumBin, buildLaunchArgs(tmpProfileDir, cdpPort2, startUrl, { invarLib }), runId, tmpProfileDir);
      const versionInfo2 = await waitFor(
        () => fetchJson(`http://127.0.0.1:${cdpPort2}/json/version`),
        20000,
        "CDP /json/version (restart)",
      );
      assertValidBrowserVersion(versionInfo2);
      checkCrashpad(activeRun.child.pid);
      await waitForNativeAxLabel(activeRun.child.pid, "Address Bar", 15000, axOptsHome);
      await waitForNativeAxLabel(activeRun.child.pid, FIXTURE_FAV_TITLE, 10000, axOptsHome);
      await waitForNativeAxLabel(activeRun.child.pid, `Space ${FIXTURE_SPACE_NAME}`, 10000, axOptsHome);
      persistedUiVerifiedRestart = true;

      const boot2Mem = measureProcessTree(activeRun.child.pid, { ...nativeInput, rootPgid: activeRun.rootPgid });
      const boot2RootPgid = activeRun.rootPgid;
      const exit2 = await closeBrowserGracefully(
        versionInfo2.webSocketDebuggerUrl,
        activeRun.child,
        activeRun.exitPromise,
      );
      restartExitCode = exit2.code;
      if (exit2.code !== 0) {
        throw new Error(`Expected clean Chromium boot #2 exit code 0, got ${JSON.stringify(exit2)}`);
      }
      activeRun = null;
      checkCrashpad();
      boot2Residual = await waitForNoResidualProcesses(boot2Mem.members, {
        profileDir: tmpProfileDir,
        runnerPid: process.pid,
        rootPgid: boot2RootPgid,
        ...nativeInput,
      });

      const globalJson = JSON.parse(fs.readFileSync(path.join(tmpProfileDir, "Zan", "global.json"), "utf8"));
      const profJson = JSON.parse(
        fs.readFileSync(path.join(tmpProfileDir, "Zan", "profiles", "Default.json"), "utf8"),
      );
      if (!Array.isArray(globalJson.spaces) || !globalJson.spaces.some((s) => s.name === FIXTURE_SPACE_NAME)) {
        throw new Error("Persisted store fixture space was unexpectedly modified or lost after restart");
      }
      if (!Array.isArray(profJson.favorites) || profJson.favorites[0]?.id !== "fav-1") {
        throw new Error("Persisted store fixture favorite was unexpectedly modified or lost after restart");
      }
    }

    const residualHelpers = [
      ...boot1Residual.residualHelpers,
      ...(boot2Residual ? boot2Residual.residualHelpers : []),
    ];
    const hasKernelProcessGroup =
      boot1Residual.hasKernelProcessGroup && (boot2Residual ? boot2Residual.hasKernelProcessGroup : true);
    const originalProcessGroupCleared =
      boot1Residual.originalProcessGroupCleared && (boot2Residual ? boot2Residual.originalProcessGroupCleared : true);
    const residualStatus = !hasKernelProcessGroup
      ? "UNVERIFIED_NO_JOB_OBJECT"
      : originalProcessGroupCleared
        ? "ORIGINAL_PGID_CLEARED"
        : "ORIGINAL_PGID_HELPERS_ONLY";
    const receipt = {
      ok: true,
      runId,
      status: "PASSED",
      startedAt,
      finishedAt: new Date().toISOString(),
      host: `Real Chromium (${browserVersion})`,
      browserVersion,
      chromiumBin,
      invarLib: invarLib || null,
      usesExternalInvarLib: Boolean(invarLib),
      zeroZanSwitches: true,
      platform: process.platform,
      defaultNativeGpu: true,
      nativeAxVerified: true,
      nativeNewTabAction,
      zanShellTargets,
      zanShellTargetsAfter,
      rssMB: mem.rssMB,
      procCount: mem.procCount,
      residualProcessCount: null,
      residualCheck: {
        originalProcessGroupCleared,
        absoluteResidualVerified: false,
        status: residualStatus,
        mechanism: boot1Residual.mechanism,
        knownResidualCount: 0,
        residualHelpers,
      },
      residualHelpers,
      evidenceScope: {
        pageShotsCoverShell: false,
        shellVisualVerified: false,
        originalProcessGroupCleared,
        absoluteResidualVerified: false,
      },
      persistedStoreFixture: persistedFixture
        ? { boot1UiVerified: persistedUiVerifiedBoot1, restartUiVerified: persistedUiVerifiedRestart, restartExitCode }
        : false,
      exitCode: exit1.code,
      shots: pageShots,
      pageShots,
      evidenceManifest: runDir ? path.join(runDir, "evidence-manifest.json") : null,
    };
    if (shotsDir) {
      writeManifestPair(shotsDir, runDir, receipt);
    }
    console.log(JSON.stringify(receipt));
  } catch (err) {
    const errMsg = err?.message || String(err);
    if (shotsDir) {
      try {
        writeManifestPair(shotsDir, runDir, {
          ok: false,
          runId,
          status: "FAILED",
          startedAt,
          finishedAt: new Date().toISOString(),
          chromiumBin: chromiumBin || null,
          error: errMsg,
        });
      } catch {}
    }
    console.error("E2E_REAL_ENGINE_FAILED:", err?.stack || err);
    const stderr = activeRun?.getStderr?.() || "";
    if (stderr) console.error("STDERR_TAIL:\n" + stderr);
    process.exitCode = 1;
  } finally {
    pageCdp?.close();
    browserCdp?.close();
    if (activeRun?.child && activeRun.child.exitCode === null) {
      try {
        if (activeRun.detached && process.platform !== "win32") {
          process.kill(-activeRun.child.pid, "SIGKILL");
        } else {
          activeRun.child.kill("SIGKILL");
        }
      } catch {}
    }
    server?.close();
    if (tmpRoot) fs.rmSync(tmpRoot, { recursive: true, force: true });
  }
}

function isDirectCliInvocation() {
  if (!process.argv[1]) return false;
  try {
    return fs.realpathSync(path.resolve(process.argv[1])) === fs.realpathSync(fileURLToPath(import.meta.url));
  } catch {
    return path.resolve(process.argv[1]) === fileURLToPath(import.meta.url);
  }
}

if (isDirectCliInvocation()) {
  await runCli();
}
