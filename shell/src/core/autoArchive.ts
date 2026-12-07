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
      out.push(item);
      if (out.length >= MAX_ARCHIVED_TABS) break;
    }
  }
  return out;
}

/**
 * Merges native Chromium TabRestoreService closed tabs with persisted 30-day archived tabs,
 * deduplicating entries closed within the same 10-second window for the same URL.
 */
export function mergeArchivedTabLists(
  nativeClosed: ReadonlyArray<ArchivedTabItem>,
  persistedArchived: ReadonlyArray<ArchivedTabItem>,
): ArchivedTabItem[] {
  if (nativeClosed.length === 0) return [...persistedArchived];
  if (persistedArchived.length === 0) return [...nativeClosed];

  const out: ArchivedTabItem[] = [...persistedArchived];
  for (const nativeItem of nativeClosed) {
    const dup = persistedArchived.some(
      (p) => p.url === nativeItem.url && Math.abs(p.archivedAt - nativeItem.archivedAt) <= 10_000,
    );
    if (!dup) {
      out.push(nativeItem);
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
