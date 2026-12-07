import { isBlankOrNewTabUrl } from "./theme";
import type { ArchivedTabItem, ShellTab } from "./types";

export type AutoArchiveHours = 0 | 12 | 24 | 168 | 720;

export const DEFAULT_AUTO_ARCHIVE_HOURS: AutoArchiveHours = 12;
export const ARCHIVED_RETENTION_DAYS = 30;
export const ARCHIVED_RETENTION_MS = ARCHIVED_RETENTION_DAYS * 24 * 60 * 60 * 1000;
export const MAX_ARCHIVED_TABS = 200;
export const MAX_TRACKED_TAB_ACTIVITY = 500;

export const AUTO_ARCHIVE_OPTIONS: ReadonlyArray<{ value: AutoArchiveHours; label: string }> = [
  { value: 0, label: "Off" },
  { value: 12, label: "12h" },
  { value: 24, label: "24h" },
  { value: 168, label: "7d" },
  { value: 720, label: "30d" },
];

export function normalizeAutoArchiveHours(raw: unknown): AutoArchiveHours {
  if (raw === 0 || raw === 12 || raw === 24 || raw === 168 || raw === 720) {
    return raw;
  }
  return DEFAULT_AUTO_ARCHIVE_HOURS;
}

export function formatAutoArchiveLabel(hours: AutoArchiveHours): string {
  switch (hours) {
    case 0:
      return "Off";
    case 12:
      return "12 hours";
    case 24:
      return "24 hours";
    case 168:
      return "7 days";
    case 720:
      return "30 days";
  }
}

export function isTabProtectedFromArchive(tab: ShellTab): boolean {
  if (tab.active || tab.pinned || tab.favoriteId || tab.folderId) return true;
  if (tab.playingAudio || tab.inPip || tab.splitId) return true;
  if (isBlankOrNewTabUrl(tab.url)) return true;
  if (/^(chrome|chrome-extension|devtools|about):/i.test(tab.url)) return true;
  return false;
}

/**
 * Selects idle Today tabs eligible for automatic archiving while guaranteeing:
 * - active, pinned, favorite, folder, audible, PiP, split-view, and internal tabs are never archived;
 * - tabs without a recorded last-active timestamp are not archived prematurely;
 * - at least 1 tab always remains open in the window.
 */
export function selectAutoArchiveCandidates(
  tabs: ReadonlyArray<ShellTab>,
  lastActiveByTabId: Readonly<Record<number, number>>,
  lastActiveByUrl: Readonly<Record<string, number>>,
  nowMs: number,
  thresholdHours: AutoArchiveHours,
): ShellTab[] {
  if (thresholdHours <= 0 || tabs.length <= 1) return [];
  const thresholdMs = thresholdHours * 60 * 60 * 1000;
  const candidates: ShellTab[] = [];
  for (const tab of tabs) {
    if (isTabProtectedFromArchive(tab)) continue;
    const lastSeen = lastActiveByTabId[tab.id] ?? lastActiveByUrl[tab.url];
    if (typeof lastSeen !== "number" || !Number.isFinite(lastSeen)) continue;
    if (nowMs - lastSeen >= thresholdMs) {
      candidates.push(tab);
    }
  }
  // Never close every tab in the window.
  const maxClosable = Math.max(0, tabs.length - 1);
  return candidates.slice(0, maxClosable);
}

/** Prunes archived tabs older than 30 days and enforces MAX_ARCHIVED_TABS. */
export function pruneArchivedTabs(
  items: ReadonlyArray<ArchivedTabItem>,
  nowMs: number,
): ArchivedTabItem[] {
  const cutoff = nowMs - ARCHIVED_RETENTION_MS;
  const out: ArchivedTabItem[] = [];
  for (const item of items) {
    if (!item || typeof item.url !== "string" || !item.url) continue;
    const ts = typeof item.archivedAt === "number" && Number.isFinite(item.archivedAt) ? item.archivedAt : nowMs;
    if (ts >= cutoff) {
      out.push(ts === item.archivedAt ? item : { ...item, archivedAt: ts });
      if (out.length >= MAX_ARCHIVED_TABS) break;
    }
  }
  return out;
}

/**
 * Merges native Chromium TabRestoreService closed tabs with persisted 30-day archived tabs,
 * deduplicating entries closed within the same 10-second window for the same URL while
 * preserving the native `nativeSessionId` onto the merged persisted row so non-http(s) tabs
 * (e.g., `file://`) and full back/forward history can still be restored natively.
 */
export function mergeArchivedTabLists(
  nativeClosed: ReadonlyArray<ArchivedTabItem>,
  persistedArchived: ReadonlyArray<ArchivedTabItem>,
): ArchivedTabItem[] {
  if (nativeClosed.length === 0) return [...persistedArchived];
  if (persistedArchived.length === 0) return [...nativeClosed];

  const usedNativeIndices = new Set<number>();
  const out: ArchivedTabItem[] = persistedArchived.map((p) => {
    const matchIdx = nativeClosed.findIndex(
      (n, idx) =>
        !usedNativeIndices.has(idx) &&
        n.url === p.url &&
        Math.abs(p.archivedAt - n.archivedAt) <= 10_000,
    );
    if (matchIdx >= 0) {
      usedNativeIndices.add(matchIdx);
      const nativeTwin = nativeClosed[matchIdx];
      if (nativeTwin.nativeSessionId && !p.nativeSessionId) {
        return { ...p, nativeSessionId: nativeTwin.nativeSessionId };
      }
    }
    return p;
  });

  for (let i = 0; i < nativeClosed.length; i++) {
    if (!usedNativeIndices.has(i)) {
      out.push(nativeClosed[i]);
    }
  }
  out.sort((a, b) => b.archivedAt - a.archivedAt);
  return out;
}

/** Keeps tabLastActiveByUrl bounded by dropping oldest entries beyond MAX_TRACKED_TAB_ACTIVITY. */
export function compactTabActivityMap(
  map: Readonly<Record<string, number>>,
  maxEntries = MAX_TRACKED_TAB_ACTIVITY,
): Record<string, number> {
  const entries = Object.entries(map).filter(
    ([url, ts]) => Boolean(url) && typeof ts === "number" && Number.isFinite(ts),
  );
  if (entries.length <= maxEntries) {
    return Object.fromEntries(entries);
  }
  entries.sort((a, b) => b[1] - a[1]);
  return Object.fromEntries(entries.slice(0, maxEntries));
}

export interface TabActivityReconcileResult {
  nextById: Record<number, number>;
  nextActiveTabId: number | null;
  urlUpdates: Record<string, number>;
  hasUrlUpdate: boolean;
}

/**
 * Pure per-tab activity tracker fixing two subtle auto-archive hazards:
 * 1. Switching away from an overnight-active tab stamps `nowMs` on the tab being left,
 *    so leaving a tab that was open all night never causes it to be archived 5 minutes later.
 * 2. Persisted URL timestamps are ONLY inherited during cold-start session restore
 *    (`isColdStartRestore = true`); newly opened background tabs and Undo-restored tabs
 *    always start fresh at `nowMs`.
 */
export function reconcileTabActivity(
  tabs: ReadonlyArray<ShellTab>,
  prevActiveTabId: number | null,
  prevById: Readonly<Record<number, number>>,
  persistedByUrl: Readonly<Record<string, number>>,
  nowMs: number,
  isColdStartRestore: boolean,
): TabActivityReconcileResult {
  const nextById: Record<number, number> = {};
  const urlUpdates: Record<string, number> = {};
  let hasUrlUpdate = false;
  let nextActiveTabId: number | null = null;

  const liveIds = new Set(tabs.map((t) => t.id));
  for (const [idStr, ts] of Object.entries(prevById)) {
    const id = Number(idStr);
    if (liveIds.has(id)) nextById[id] = ts;
  }

  for (const t of tabs) {
    if (t.active) {
      nextActiveTabId = t.id;
      break;
    }
  }

  const stampUrl = (url: string, force: boolean) => {
    if (!url || isBlankOrNewTabUrl(url)) return;
    const prevTs = persistedByUrl[url];
    if (force || prevTs === undefined || nowMs - prevTs >= 60_000) {
      urlUpdates[url] = nowMs;
      hasUrlUpdate = true;
    }
  };

  // 1. If the user just switched away from a previously active tab, record its departure time as nowMs.
  if (prevActiveTabId !== null && prevActiveTabId !== nextActiveTabId) {
    const departed = tabs.find((t) => t.id === prevActiveTabId);
    if (departed) {
      nextById[departed.id] = nowMs;
      stampUrl(departed.url, true);
    }
  }

  // 2. Update the active tab and initialize any newly discovered inactive tabs.
  for (const t of tabs) {
    if (t.active) {
      nextById[t.id] = nowMs;
      stampUrl(t.url, false);
    } else if (nextById[t.id] === undefined) {
      const inherited = isColdStartRestore && t.url ? persistedByUrl[t.url] : undefined;
      nextById[t.id] = inherited ?? nowMs;
      if (inherited === undefined) {
        stampUrl(t.url, true);
      }
    }
  }

  return { nextById, nextActiveTabId, urlUpdates, hasUrlUpdate };
}

export const PENDING_PLACEMENT_TTL_MS = 15_000;

export interface PendingTabPlacement {
  spaceId: string;
  folderId: string;
  pinned?: boolean;
  enqueuedAt: number;
}

export function normalizePlacementUrlKey(raw: string): string {
  const trimmed = raw.trim();
  if (!trimmed) return "";
  try {
    const parsed = new URL(trimmed);
    const protocol = parsed.protocol.toLowerCase();
    const host = parsed.hostname.toLowerCase();
    const port = parsed.port ? `:${parsed.port}` : "";
    const pathname = parsed.pathname.length > 1 ? parsed.pathname.replace(/\/+$/, "") : parsed.pathname;
    return `${protocol}//${host}${port}${pathname}${parsed.search}${parsed.hash}`;
  } catch {
    return trimmed;
  }
}

/**
 * Applies queued explicit tab placements (e.g., Undo auto-archive / Library restore Space placement)
 * across both single-frame (mock/restoreClosedTab) and real Chromium two-frame `createTab` lifecycles:
 * - If a brand-new tab arrives with a non-empty URL, exact URL match takes priority (falling back to
 *   no-op if unrelated).
 * - If a brand-new tab arrives on frame 1 with an empty URL (`""`) right after our `createTab`,
 *   we immediately claim and bind the earliest queued placement onto that tab ID on frame 1.
 *   This eliminates one-frame Space flicker, survives HTTP 302 redirects and >15s slow commits,
 *   and empties the queue immediately so unrelated tabs opened afterward are never hijacked.
 * - Queued entries older than `ttlMs` (default 15s) are pruned automatically.
 */
export function applyPendingTabPlacements(opts: {
  rawTabs: ReadonlyArray<{ id: number; url: string; pinned?: boolean }>;
  prevTabIds: ReadonlySet<number>;
  awaitingUrlTabIds: Set<number>;
  pendingByUrl: Map<string, PendingTabPlacement[]>;
  nextSpaces: Record<number, string>;
  nextFolders: Record<number, string>;
  validSpaceIds: ReadonlySet<string>;
  validFolderIds: ReadonlySet<string>;
  nowMs: number;
  ttlMs?: number;
}): { tabsToPin: number[] } {
  const ttlMs = opts.ttlMs ?? PENDING_PLACEMENT_TTL_MS;
  const liveIds = new Set(opts.rawTabs.map((t) => t.id));
  for (const id of Array.from(opts.awaitingUrlTabIds)) {
    if (!liveIds.has(id)) {
      opts.awaitingUrlTabIds.delete(id);
    }
  }

  for (const [key, queue] of Array.from(opts.pendingByUrl.entries())) {
    const fresh = queue.filter((item) => opts.nowMs - item.enqueuedAt <= ttlMs);
    if (fresh.length === 0) {
      opts.pendingByUrl.delete(key);
    } else if (fresh.length !== queue.length) {
      opts.pendingByUrl.set(key, fresh);
    }
  }

  if (opts.pendingByUrl.size === 0) {
    opts.awaitingUrlTabIds.clear();
    return { tabsToPin: [] };
  }

  const consumeExact = (urlKey: string): PendingTabPlacement | null => {
    const queue = opts.pendingByUrl.get(urlKey);
    if (!queue || queue.length === 0) return null;
    const placed = queue.shift()!;
    if (queue.length === 0) opts.pendingByUrl.delete(urlKey);
    return placed;
  };

  const consumeEarliest = (): PendingTabPlacement | null => {
    let bestKey: string | null = null;
    let bestTs = Infinity;
    for (const [k, q] of opts.pendingByUrl.entries()) {
      if (q.length > 0 && q[0].enqueuedAt < bestTs) {
        bestTs = q[0].enqueuedAt;
        bestKey = k;
      }
    }
    return bestKey !== null ? consumeExact(bestKey) : null;
  };

  const applyPlaced = (tabId: number, pinnedAlready: boolean | undefined, placed: PendingTabPlacement, tabsToPin: number[]) => {
    if (opts.validSpaceIds.has(placed.spaceId)) {
      opts.nextSpaces[tabId] = placed.spaceId;
    }
    if (placed.folderId && opts.validFolderIds.has(placed.folderId)) {
      opts.nextFolders[tabId] = placed.folderId;
    } else {
      opts.nextFolders[tabId] = "";
    }
    if (placed.pinned && !pinnedAlready) {
      tabsToPin.push(tabId);
    }
  };

  const tabsToPin: number[] = [];
  for (const t of opts.rawTabs) {
    const isNew = !opts.prevTabIds.has(t.id);
    const isAwaitingUrl = opts.awaitingUrlTabIds.has(t.id);
    if (!isNew && !isAwaitingUrl) continue;

    if (!t.url || isBlankOrNewTabUrl(t.url)) {
      // Frame 1 of real Chromium createTab emits url === "": bind earliest queued placement
      // immediately onto this tab ID so slow loads & 302 redirects land in the right Space
      // without flickering or hijacking unrelated tabs opened later.
      if (isNew && t.url === "") {
        const placed = consumeEarliest();
        if (placed) {
          applyPlaced(t.id, t.pinned, placed, tabsToPin);
          continue;
        }
      }
      opts.awaitingUrlTabIds.add(t.id);
      continue;
    }

    opts.awaitingUrlTabIds.delete(t.id);
    const key = normalizePlacementUrlKey(t.url);
    const placed = consumeExact(key);
    if (!placed) continue;
    applyPlaced(t.id, t.pinned, placed, tabsToPin);
  }

  return { tabsToPin };
}

/**
 * Progressive backoff delays (total 1600ms) for verifying that a native Chromium
 * CloseWebContentsAt() actually closed the tab. Fast tabs resolve on the first
 * 60ms poll; tabs with pagehide/non-blocking beforeunload handlers (180-1200ms)
 * still resolve as closed instead of dropping their Recently Cleaned record,
 * while tabs cancelled by a beforeunload prompt remain present after 1600ms.
 */
export const NATIVE_CLOSE_VERIFY_DELAYS_MS: readonly number[] = [60, 120, 220, 400, 800];

export async function waitForNativeTabGone(
  getSnapshot: () => Promise<{ tabs: readonly { id: number }[] } | null>,
  tabId: number,
  opts?: {
    delaysMs?: readonly number[];
    sleep?: (ms: number) => Promise<void>;
  },
): Promise<boolean> {
  const delays = opts?.delaysMs ?? NATIVE_CLOSE_VERIFY_DELAYS_MS;
  const sleep =
    opts?.sleep ?? ((ms: number) => new Promise<void>((resolve) => globalThis.setTimeout(resolve, ms)));
  for (const delay of delays) {
    await sleep(delay);
    const snap = await getSnapshot().catch(() => null);
    if (!snap) {
      // Snapshot unavailable (e.g. window tearing down): treat close as succeeded.
      return true;
    }
    if (!snap.tabs.some((t) => t.id === tabId)) {
      return true;
    }
  }
  return false;
}
