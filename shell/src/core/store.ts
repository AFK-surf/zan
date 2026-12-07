import { useCallback, useEffect, useMemo, useRef, useState } from "react";
import type {
  ActiveOverlay,
  ArchivedTabItem,
  BookmarkItem,
  CaptureSheetState,
  FavoriteItem,
  FolderItem,
  HistoryItem,
  LibraryFile,
  LibrarySection,
  MiniPlayerState,
  PageLayout,
  PaneSurface,
  PersistedShellData,
  SavedPinItem,
  ShellTab,
  SidebarMode,
  SiteBoost,
  SpaceItem,
  SpaceTheme,
  TabSpaceSlot,
  ToastState,
  ZanAllowedCommand,
  ZanAutoPipMode,
  ZanBlockedPopup,
  ZanCmdKIntent,
  ZanCmdKScope,
  ZanExtensionAction,
  ZanGlobalShortcutId,
  ZanHostInfo,
  ZanNavHistoryResult,
  ZanOverlayRequest,
  ZanProfileInfo,
  ZanSettingsTab,
  ZanShortcutBinding,
  ZanShortcutId,
  ZanShortcutMap,
  ZanSiteSecurityInfo,
  ZanSnapshot,
  ZanTab,
  ZanWindowInfo,
} from "./types";
import { describeUpdateStatus, fetchUpdateStatus, type UpdateStatusPayload } from "./updateStatus";
import {
  compactTabActivityMap,
  DEFAULT_AUTO_ARCHIVE_HOURS,
  isTabProtectedFromArchive,
  mergeArchivedTabLists,
  normalizeAutoArchiveHours,
  pruneArchivedTabs,
  reconcileTabActivity,
  selectAutoArchiveCandidates,
  type AutoArchiveHours,
} from "./autoArchive";
import {
  canonicalUrlKey,
  MAX_FAVORITES,
  mergeArcImportIntoShellData,
  type ArcImportPreview,
  type ArcMergeResult,
} from "./arcImport";
import { getZanBridge, type ZanBridge } from "./bridge";
import { describePeekError, isPeekableUrl } from "./peek";
import {
  applyPinned,
  hostSupportsExtensions,
  loadExtensions,
  normalizeExtensionList,
  openExtensionsManager,
} from "./extensions";
import {
  exactWebHostname,
  formatByteSize,
  hostSupportsBrowserData,
  hostSupportsDownloadControls,
  hostSupportsNativePages,
  hostSupportsNavHistory,
  hostSupportsPagePrimitives,
  hostSupportsPopupBlocker,
  hostSupportsScopedBoost,
  hostSupportsTabMeta,
  hostSupportsWindowControls,
  mapDownloadEntryToLibraryFile,
  mapNativeBookmark,
  mapNativeClosedTab,
  mapNativeHistory,
  NATIVE_READER_CSS,
  openDirectSavedUrl,
  READER_STYLE_KEY,
} from "./primitives";
import {
  cleanTrackingUrl,
  createSpaceDefaultTheme,
  isNavigableUrlLike,
  resolveNavigationInput,
  shellUrlParts,
  spaceThemeFromAccent,
  SPACE_THEME_PRESETS,
} from "./theme";
import { normalizeShortcutMap } from "./shortcuts";

const STORAGE_KEY = "zan.shell.v1";
const TAB_SLOTS_STORAGE_KEY = "zan.shell.tabSlots.v1";
const TAB_ACTIVITY_STORAGE_KEY = "zan.shell.tabActivity.v1";
const SESSION_TAB_ACTIVITY_KEY = "zan.shell.tabActivityById.v1";
const TAB_SLOTS_PRESENCE_CHANNEL = "zan-shell-slots-presence";
const TAB_SLOTS_LOCK_PREFIX = "zan-tab-slot-win:";
const TAB_SPACE_SESSION_KEY = "zan.shell.tabSpaces.v1";
const TAB_FOLDER_SESSION_KEY = "zan.shell.tabFolders.v1";
const ACTIVE_SPACE_SESSION_KEY = "zan.shell.activeSpace.v1";
const ACTIVE_WINDOW_KEY = "zan.shell.activeWindowId.v1";
const CMD_BUS_CHANNEL = "zan-shell-cmd";
const CMD_BUS_STORAGE_KEY = "zan.shell.cmd.v1";
const CURRENT_SCHEMA_VERSION = 2;

const LEGACY_DEMO_BOOKMARK_IDS = new Set(["bm-1", "bm-2", "bm-3"]);
const LEGACY_DEMO_HISTORY_FINGERPRINTS = new Set([
  "https://gridbyexample.com/examples/|Grid by Example|14",
  "https://developer.mozilla.org/en-US/docs/Web/CSS/grid|grid - CSS | MDN|6",
  "https://wpt.fyi/results/css|WPT Dashboard: css|9",
]);
const LEGACY_DEMO_ARCHIVED_IDS = new Set(["arch-1", "arch-2"]);
const LEGACY_DEMO_DOWNLOAD_IDS = new Set(["dl-1", "dl-2", "dl-3"]);
const LEGACY_DEMO_FAVORITE_IDS = new Set(["fav-github", "fav-linear", "fav-figma", "fav-wiki"]);
const LEGACY_DEMO_FOLDER_IDS = new Set(["research"]);
const LEGACY_DEMO_BOOST_HOSTS = new Set(["notes.example.com", "drafts.csswg.org"]);

export type ShellSurfaceCommandInput =
  | { type: "runAction"; actionId: string; targetWindowId?: string }
  | { type: "selectSpace"; spaceId: string; targetWindowId?: string };

export type ShellSurfaceCommand = ShellSurfaceCommandInput & { id: string; targetWindowId: string };

const OVERLAY_FORWARDED_ACTIONS = new Set([
  "library",
  "new_space",
  "space_theme",
  "new_folder",
  "today_clear",
  "toggle_boosts",
  "toggle_reader_mode",
  "toggle_bookmark",
  "toggle_bookmarks_bar",
  "toggle_dark_chrome",
  "toggle_top_toolbar",
  "open_little_arc",
  "new_window",
  "duplicate_tab",
  "discard_tab",
  "reopen_tab",
  "shortcuts",
  "check_for_updates",
  "capture_screenshot",
  "copy_url",
  "favorite_tab",
]);

export function computeMoveTabIndex(fromIndex: number, beforeIndex: number): number {
  return fromIndex < beforeIndex ? beforeIndex - 1 : beforeIndex;
}

export function computeMoveTabIndexAfter(fromIndex: number, afterIndex: number): number {
  return fromIndex < afterIndex ? afterIndex : afterIndex + 1;
}

export function reconcileTabSpaceMap(
  rawTabs: ReadonlyArray<{ id: number; url: string }>,
  prevMap: Record<number, string>,
  tabMetaByUrl: Record<string, { spaceId: string }>,
  activeSpaceId: string,
  validSpaceIds: Set<string>,
  fallbackSpaceId: string,
): Record<number, string> {
  const next: Record<number, string> = {};
  for (const t of rawTabs) {
    const existing = prevMap[t.id];
    if (existing && validSpaceIds.has(existing)) {
      next[t.id] = existing;
      continue;
    }
    const fromUrl = tabMetaByUrl[t.url]?.spaceId;
    if (fromUrl && validSpaceIds.has(fromUrl)) {
      next[t.id] = fromUrl;
      continue;
    }
    next[t.id] = validSpaceIds.has(activeSpaceId) ? activeSpaceId : fallbackSpaceId;
  }
  return next;
}

export function buildLiveWindowTabSlots(
  tabs: ReadonlyArray<{ url: string; spaceId: string; folderId: string }>,
): Record<string, TabSpaceSlot[]> {
  const out: Record<string, TabSpaceSlot[]> = {};
  for (const t of tabs) {
    if (!t.url || t.url === "about:blank" || t.url === "chrome://newtab/") continue;
    const list = out[t.url] || (out[t.url] = []);
    list.push(t.folderId ? { spaceId: t.spaceId, folderId: t.folderId } : { spaceId: t.spaceId });
  }
  return out;
}

interface WindowTabSlotsRecord {
  updatedAt: number;
  closed?: boolean;
  slots: Record<string, TabSpaceSlot[]>;
}

interface PersistedTabSlotsStore {
  windows: Record<string, WindowTabSlotsRecord>;
}

function readTabSlotsStore(): PersistedTabSlotsStore {
  if (typeof window === "undefined") return { windows: {} };
  try {
    const raw = window.localStorage.getItem(TAB_SLOTS_STORAGE_KEY);
    if (!raw) return { windows: {} };
    const parsed = JSON.parse(raw) as Partial<PersistedTabSlotsStore>;
    if (!parsed || typeof parsed.windows !== "object" || !parsed.windows) {
      return { windows: {} };
    }
    return { windows: { ...parsed.windows } };
  } catch {
    return { windows: {} };
  }
}

function writeTabSlotsStore(store: PersistedTabSlotsStore, liveWindowIds?: ReadonlySet<string>): void {
  if (typeof window === "undefined") return;
  try {
    // Prune oldest non-live (closed or dead) window records beyond 12 so SIGTERM/crash records never accumulate.
    const entries = Object.entries(store.windows);
    if (entries.length > 12) {
      const prunable = entries
        .filter(([k, rec]) => rec?.closed || (liveWindowIds ? !liveWindowIds.has(k) : true))
        .sort((a, b) => (a[1]?.updatedAt || 0) - (b[1]?.updatedAt || 0));
      for (const [key] of prunable) {
        if (Object.keys(store.windows).length <= 12) break;
        delete store.windows[key];
      }
    }
    window.localStorage.setItem(TAB_SLOTS_STORAGE_KEY, JSON.stringify(store));
  } catch {
    // ignore storage errors
  }
}

function cloneSlotsToPool(slots: Record<string, TabSpaceSlot[]>): Map<string, TabSpaceSlot[]> {
  const pool = new Map<string, TabSpaceSlot[]>();
  for (const [url, list] of Object.entries(slots)) {
    if (!Array.isArray(list) || list.length === 0) continue;
    const valid = list
      .filter((s) => s && typeof s.spaceId === "string" && s.spaceId.length > 0)
      .map((s) => (s.folderId ? { spaceId: s.spaceId, folderId: s.folderId } : { spaceId: s.spaceId }));
    if (valid.length > 0) pool.set(url, valid);
  }
  return pool;
}

function countUrlMultisetOverlap(
  snapshotUrls: ReadonlyArray<string>,
  savedSlots: Record<string, TabSpaceSlot[]>,
): number {
  const counts = new Map<string, number>();
  for (const url of snapshotUrls) {
    if (!url || url === "about:blank" || url === "chrome://newtab/") continue;
    counts.set(url, (counts.get(url) || 0) + 1);
  }
  let overlap = 0;
  for (const [url, snapCount] of counts.entries()) {
    const saved = savedSlots[url];
    if (Array.isArray(saved) && saved.length > 0) {
      overlap += Math.min(snapCount, saved.length);
    }
  }
  return overlap;
}

async function discoverLiveWindowIds(
  selfWindowId: string,
  info: ZanHostInfo,
  bridge: ZanBridge,
): Promise<Set<string>> {
  const live = new Set<string>();
  let usedNativeWindows = false;
  if (info.capabilities.includes("windowControls") && typeof bridge.listWindows === "function") {
    try {
      const list = await bridge.listWindows();
      if (Array.isArray(list) && list.length > 0) {
        usedNativeWindows = true;
        for (const w of list) {
          if (w && typeof w.id === "string" && w.id && w.id !== selfWindowId) {
            live.add(w.id);
          }
        }
      }
    } catch {
      // fall through to browser lock / channel presence
    }
  }
  let usedLocks = false;
  if (typeof navigator !== "undefined" && navigator.locks && typeof navigator.locks.query === "function") {
    try {
      const state = await navigator.locks.query();
      usedLocks = true;
      for (const held of state.held || []) {
        if (held.name && held.name.startsWith(TAB_SLOTS_LOCK_PREFIX)) {
          const id = held.name.slice(TAB_SLOTS_LOCK_PREFIX.length);
          if (id && id !== selfWindowId) live.add(id);
        }
      }
    } catch {
      // ignore
    }
  }
  // Fallback for non-secure test origins (e.g. plain HTTP) where navigator.locks is unavailable
  // and mock listWindows() returns [].
  if (!usedNativeWindows && !usedLocks && typeof BroadcastChannel === "function") {
    await new Promise<void>((resolve) => {
      let ch: BroadcastChannel | null = null;
      try {
        ch = new BroadcastChannel(TAB_SLOTS_PRESENCE_CHANNEL);
        ch.onmessage = (ev) => {
          const msg = ev.data as { type?: string; windowId?: string } | null;
          if (msg?.type === "alive" && typeof msg.windowId === "string" && msg.windowId && msg.windowId !== selfWindowId) {
            live.add(msg.windowId);
          }
        };
        ch.postMessage({ type: "who", from: selfWindowId });
      } catch {
        resolve();
        return;
      }
      window.setTimeout(() => {
        try {
          ch?.close();
        } catch {
          // ignore
        }
        resolve();
      }, 30);
    });
  }
  return live;
}

function startWindowSlotPresence(selfWindowId: string): () => void {
  let released = false;
  let releaseLock: (() => void) | null = null;
  if (typeof navigator !== "undefined" && navigator.locks && typeof navigator.locks.request === "function") {
    try {
      void navigator.locks
        .request(TAB_SLOTS_LOCK_PREFIX + selfWindowId, () => {
          if (released) return Promise.resolve();
          return new Promise<void>((res) => {
            releaseLock = res;
          });
        })
        .catch(() => {});
    } catch {
      // ignore
    }
  }
  let ch: BroadcastChannel | null = null;
  if (typeof BroadcastChannel === "function") {
    try {
      ch = new BroadcastChannel(TAB_SLOTS_PRESENCE_CHANNEL);
      ch.onmessage = (ev) => {
        const msg = ev.data as { type?: string; from?: string } | null;
        if (msg?.type === "who" && msg.from !== selfWindowId) {
          ch?.postMessage({ type: "alive", windowId: selfWindowId });
        }
      };
    } catch {
      ch = null;
    }
  }
  return () => {
    released = true;
    releaseLock?.();
    releaseLock = null;
    try {
      ch?.close();
    } catch {
      // ignore
    }
    ch = null;
  };
}

export function claimColdStartSlotPool(
  windowId: string,
  snapshotUrls: ReadonlyArray<string>,
  liveWindowIds: ReadonlySet<string> = new Set(),
): Map<string, TabSpaceSlot[]> {
  const store = readTabSlotsStore();
  let bestKey: string | null = null;
  let bestOverlap = 0;
  let bestExact = false;
  let bestUpdatedAt = -1;

  for (const [key, rec] of Object.entries(store.windows)) {
    if (!rec || !rec.slots || Object.keys(rec.slots).length === 0) continue;
    // Never steal slots belonging to another currently live window.
    if (key !== windowId && liveWindowIds.has(key)) continue;
    const overlap = countUrlMultisetOverlap(snapshotUrls, rec.slots);
    if (overlap <= 0) continue;
    const isExact = key === windowId;
    const updatedAt = rec.updatedAt || 0;
    if (
      overlap > bestOverlap ||
      (overlap === bestOverlap && isExact && !bestExact) ||
      (overlap === bestOverlap && isExact === bestExact && updatedAt > bestUpdatedAt)
    ) {
      bestKey = key;
      bestOverlap = overlap;
      bestExact = isExact;
      bestUpdatedAt = updatedAt;
    }
  }

  if (!bestKey) return new Map();
  const claimedSlots = store.windows[bestKey].slots;
  if (bestKey !== windowId) {
    delete store.windows[bestKey];
  } else {
    store.windows[bestKey].closed = false;
    store.windows[bestKey].updatedAt = Date.now();
  }
  const keepLive = new Set(liveWindowIds);
  keepLive.add(windowId);
  writeTabSlotsStore(store, keepLive);
  return cloneSlotsToPool(claimedSlots);
}

export function saveWindowTabSlots(
  windowId: string,
  slots: Record<string, TabSpaceSlot[]>,
  closed = false,
  liveWindowIds?: ReadonlySet<string>,
): void {
  if (!windowId) return;
  const store = readTabSlotsStore();
  const prev = store.windows[windowId];
  if (prev && Boolean(prev.closed) === closed && JSON.stringify(prev.slots) === JSON.stringify(slots)) {
    return;
  }
  store.windows[windowId] = { updatedAt: Date.now(), closed, slots };
  const keepLive = new Set(liveWindowIds || []);
  if (!closed) keepLive.add(windowId);
  writeTabSlotsStore(store, keepLive);
}

export function markWindowTabSlotsClosed(windowId: string): void {
  if (!windowId) return;
  const store = readTabSlotsStore();
  const prev = store.windows[windowId];
  if (!prev || prev.closed) return;
  prev.closed = true;
  prev.updatedAt = Date.now();
  writeTabSlotsStore(store);
}

export function reconcileTabsWithRestorePool(
  rawTabs: ReadonlyArray<{ id: number; url: string }>,
  prevSpaces: Record<number, string>,
  prevFolders: Record<number, string>,
  restorePool: Map<string, TabSpaceSlot[]> | null,
  legacyTabMetaByUrl: Record<string, { spaceId: string; folderId?: string }>,
  activeSpaceId: string,
  validSpaceIds: Set<string>,
  validFolderIds: Set<string>,
  fallbackSpaceId: string,
): { spaces: Record<number, string>; folders: Record<number, string> } {
  const nextSpaces: Record<number, string> = {};
  const nextFolders: Record<number, string> = {};
  const defaultSpace = validSpaceIds.has(activeSpaceId) ? activeSpaceId : fallbackSpaceId;

  // Pass 1: preserve existing tab.id assignments verbatim.
  for (const t of rawTabs) {
    const existing = prevSpaces[t.id];
    if (existing && validSpaceIds.has(existing)) {
      nextSpaces[t.id] = existing;
      const existingFolder = prevFolders[t.id];
      if (existingFolder !== undefined) {
        nextFolders[t.id] = existingFolder && validFolderIds.has(existingFolder) ? existingFolder : "";
      }
    }
  }

  // Pass 2: assign unseen tabs. Cold-start restore consumes from restorePool once
  // (bringing both spaceId and folderId per slot); live runtime tabs always land in activeSpaceId.
  for (const t of rawTabs) {
    if (nextSpaces[t.id]) continue;
    if (restorePool) {
      const queue = restorePool.get(t.url);
      if (queue && queue.length > 0) {
        let matched: TabSpaceSlot | undefined;
        while (queue.length > 0 && !matched) {
          const cand = queue.shift()!;
          if (validSpaceIds.has(cand.spaceId)) matched = cand;
        }
        if (queue.length === 0) restorePool.delete(t.url);
        if (matched) {
          nextSpaces[t.id] = matched.spaceId;
          nextFolders[t.id] =
            matched.folderId && validFolderIds.has(matched.folderId) ? matched.folderId : "";
          continue;
        }
      }
      // One-time upgrade fallback for users upgrading from v0.3.1 who only had tabMetaByUrl.
      const legacy = legacyTabMetaByUrl[t.url];
      if (legacy && validSpaceIds.has(legacy.spaceId)) {
        nextSpaces[t.id] = legacy.spaceId;
        nextFolders[t.id] =
          legacy.folderId && validFolderIds.has(legacy.folderId) ? legacy.folderId : "";
        continue;
      }
    }
    nextSpaces[t.id] = defaultSpace;
    nextFolders[t.id] = "";
  }
  return { spaces: nextSpaces, folders: nextFolders };
}

function loadSessionTabFolders(): Record<number, string> {
  if (typeof window === "undefined") return {};
  try {
    const raw = window.sessionStorage.getItem(TAB_FOLDER_SESSION_KEY);
    if (!raw) return {};
    const parsed = JSON.parse(raw) as Record<string, unknown>;
    const out: Record<number, string> = {};
    for (const [k, v] of Object.entries(parsed)) {
      const id = Number(k);
      if (Number.isFinite(id) && typeof v === "string") {
        out[id] = v;
      }
    }
    return out;
  } catch {
    return {};
  }
}

function saveSessionTabFolders(map: Record<number, string>): void {
  if (typeof window === "undefined") return;
  try {
    window.sessionStorage.setItem(TAB_FOLDER_SESSION_KEY, JSON.stringify(map));
  } catch {
    // ignore storage errors
  }
}

export function loadSessionTabSpaces(): Record<number, string> {
  if (typeof window === "undefined") return {};
  try {
    const raw = window.sessionStorage.getItem(TAB_SPACE_SESSION_KEY);
    if (!raw) return {};
    const parsed = JSON.parse(raw) as Record<string, unknown>;
    const out: Record<number, string> = {};
    for (const [k, v] of Object.entries(parsed)) {
      const id = Number(k);
      if (Number.isFinite(id) && typeof v === "string" && v) {
        out[id] = v;
      }
    }
    return out;
  } catch {
    return {};
  }
}

export function saveSessionTabSpaces(map: Record<number, string>): void {
  if (typeof window === "undefined") return;
  try {
    window.sessionStorage.setItem(TAB_SPACE_SESSION_KEY, JSON.stringify(map));
  } catch {
    // ignore storage errors
  }
}

function loadSessionActiveSpaceId(): string | null {
  if (typeof window === "undefined") return null;
  try {
    return window.sessionStorage.getItem(ACTIVE_SPACE_SESSION_KEY);
  } catch {
    return null;
  }
}

function saveSessionActiveSpaceId(spaceId: string): void {
  if (typeof window === "undefined") return;
  try {
    window.sessionStorage.setItem(ACTIVE_SPACE_SESSION_KEY, spaceId);
  } catch {
    // ignore storage errors
  }
}

export function migrateLegacyNativeData(parsed: Partial<PersistedShellData>, base: PersistedShellData): PersistedShellData {
  const needsSeedStrip = (parsed.schemaVersion ?? 1) < CURRENT_SCHEMA_VERSION;
  const folders = Array.isArray(parsed.folders)
    ? needsSeedStrip
      ? parsed.folders.filter((f) => !LEGACY_DEMO_FOLDER_IDS.has(f.id))
      : parsed.folders
    : base.folders;
  const favorites = Array.isArray(parsed.favorites)
    ? needsSeedStrip
      ? parsed.favorites.filter((f) => !LEGACY_DEMO_FAVORITE_IDS.has(f.id))
      : parsed.favorites
    : base.favorites;
  const boosts = Array.isArray(parsed.boosts)
    ? needsSeedStrip
      ? parsed.boosts.filter((b) => !LEGACY_DEMO_BOOST_HOSTS.has(b.host))
      : parsed.boosts
    : base.boosts;
  const bookmarks = Array.isArray(parsed.bookmarks)
    ? needsSeedStrip
      ? parsed.bookmarks.filter((b) => !LEGACY_DEMO_BOOKMARK_IDS.has(b.id))
      : parsed.bookmarks
    : base.bookmarks;
  const history = Array.isArray(parsed.history)
    ? needsSeedStrip
      ? parsed.history.filter(
          (h) => !LEGACY_DEMO_HISTORY_FINGERPRINTS.has(`${h.url}|${h.title}|${h.visitCount}`),
        )
      : parsed.history
    : base.history;
  const archivedTabs = pruneArchivedTabs(
    Array.isArray(parsed.archivedTabs)
      ? needsSeedStrip
        ? parsed.archivedTabs.filter((a) => !LEGACY_DEMO_ARCHIVED_IDS.has(a.id))
        : parsed.archivedTabs
      : base.archivedTabs,
    Date.now(),
  );
  const downloads = Array.isArray(parsed.downloads)
    ? needsSeedStrip
      ? parsed.downloads.filter((d) => !LEGACY_DEMO_DOWNLOAD_IDS.has(d.id))
      : parsed.downloads
    : base.downloads;
  const tabMetaByUrl =
    parsed.tabMetaByUrl && typeof parsed.tabMetaByUrl === "object"
      ? needsSeedStrip
        ? Object.fromEntries(
            Object.entries(parsed.tabMetaByUrl).filter(
              ([url]) =>
                url !== "https://notes.example.com/designing-for-reading" &&
                url !== "https://drafts.csswg.org/css-grid-3/" &&
                url !== "https://soma.fm/groovesalad",
            ),
          )
        : parsed.tabMetaByUrl
      : base.tabMetaByUrl;

  return {
    ...base,
    ...parsed,
    schemaVersion: CURRENT_SCHEMA_VERSION,
    spaces: Array.isArray(parsed.spaces) && parsed.spaces.length > 0 ? parsed.spaces : base.spaces,
    folders,
    favorites,
    savedPins: Array.isArray(parsed.savedPins) ? parsed.savedPins : base.savedPins || [],
    boosts,
    bookmarks,
    history,
    archivedTabs,
    downloads,
    tabMetaByUrl,
    pageZoomByHost:
      parsed.pageZoomByHost && typeof parsed.pageZoomByHost === "object" ? parsed.pageZoomByHost : base.pageZoomByHost,
    autoArchiveHours: normalizeAutoArchiveHours(parsed.autoArchiveHours),
  };
}

/**
 * The window ID a shell surface matches overlay commands against. A host-
 * authoritative `connect().windowId` (one per Chromium browser window, shared
 * by its sidebar and overlay surfaces) always wins over the locally generated
 * fallback, so routing never depends on the last-focused-window hint in
 * localStorage.
 */
export function resolveShellWindowId(hostWindowId: string | null | undefined, localWindowId: string): string {
  return hostWindowId && hostWindowId.trim() ? hostWindowId : localWindowId;
}

export function dispatchShellSurfaceCommand(cmd: ShellSurfaceCommandInput): ShellSurfaceCommand {
  let targetWindowId = cmd.targetWindowId || "";
  if (!targetWindowId && typeof window !== "undefined") {
    try {
      targetWindowId = window.localStorage.getItem(ACTIVE_WINDOW_KEY) || "";
    } catch {
      targetWindowId = "";
    }
  }
  const payload = {
    ...cmd,
    targetWindowId,
    id: `${Date.now()}-${Math.random().toString(36).slice(2, 8)}`,
  } as ShellSurfaceCommand;
  if (typeof window === "undefined") return payload;
  try {
    if (typeof BroadcastChannel === "function") {
      const ch = new BroadcastChannel(CMD_BUS_CHANNEL);
      ch.postMessage(payload);
      window.setTimeout(() => ch.close(), 250);
    }
  } catch {
    // fallback to storage event
  }
  try {
    window.localStorage.setItem(CMD_BUS_STORAGE_KEY, JSON.stringify(payload));
  } catch {
    // ignore quota errors
  }
  return payload;
}

function initialUrlParam(key: string): string | null {
  if (typeof window === "undefined") return null;
  return new URLSearchParams(window.location.search).get(key);
}

export function defaultPersistedData(isNativeHost = false): PersistedShellData {
  const sunset = SPACE_THEME_PRESETS.find((p) => p.key === "sky")?.theme || spaceThemeFromAccent("#007AFF");
  const mint = SPACE_THEME_PRESETS.find((p) => p.key === "mint")?.theme || spaceThemeFromAccent("#34C759");
  const aurora = SPACE_THEME_PRESETS.find((p) => p.key === "aurora")?.theme || spaceThemeFromAccent("#AF52DE");

  const spaces: SpaceItem[] = [
    { id: "work", name: "Work", theme: { ...sunset, intensity: 0.32 } },
    { id: "life", name: "Life", theme: { ...mint, intensity: 0.34 } },
    { id: "lab", name: "Lab", theme: { ...aurora, intensity: 0.38 } },
  ];

  // Real Chromium profiles start clean without fake demo history, downloads, or archived tabs.
  if (isNativeHost) {
    return {
      schemaVersion: CURRENT_SCHEMA_VERSION,
      spaces,
      activeSpaceId: "work",
      folders: [],
      favorites: [],
      savedPins: [],
      tabMetaByUrl: {},
      boosts: [],
      bookmarks: [],
      history: [],
      archivedTabs: [],
      downloads: [],
      bookmarksBarVisible: false,
      appearanceOverride: "system",
      sidebarWidth: 240,
      pageZoomByHost: {},
      autoArchiveHours: DEFAULT_AUTO_ARCHIVE_HOURS,
    };
  }

  return {
    schemaVersion: CURRENT_SCHEMA_VERSION,
    spaces,
    activeSpaceId: "work",
    folders: [
      { id: "research", spaceId: "work", name: "Research", color: "#007AFF", collapsed: false },
    ],
    favorites: [
      { id: "fav-github", title: "GitHub", url: "https://github.com/AFK-surf/zan" },
      { id: "fav-linear", title: "Linear", url: "https://linear.app" },
      { id: "fav-figma", title: "Figma", url: "https://figma.com" },
      { id: "fav-wiki", title: "Wikipedia", url: "https://en.wikipedia.org" },
    ],
    tabMetaByUrl: {
      "https://notes.example.com/designing-for-reading": {
        spaceId: "work",
        folderId: "research",
      },
      "https://drafts.csswg.org/css-grid-3/": {
        spaceId: "work",
        folderId: "research",
      },
      "https://soma.fm/groovesalad": {
        spaceId: "work",
        folderId: "",
        playingAudio: true,
        muted: false,
      },
    },
    boosts: [
      {
        host: "notes.example.com",
        enabled: false,
        bgTint: "#FBF9F4",
        textTint: "#23211E",
        fontFamily: "serif",
        fontScale: 1.05,
        invertDark: false,
        zappedSelectors: [],
        customCss: "",
      },
      {
        host: "drafts.csswg.org",
        enabled: false,
        bgTint: "#F5F7FB",
        textTint: "#1C1E26",
        fontFamily: "sans",
        fontScale: 1.0,
        invertDark: false,
        zappedSelectors: [],
        customCss: "",
      },
    ],
    bookmarks: [
      {
        id: "bm-1",
        title: "CSS Grid Layout Module Level 3",
        url: "https://drafts.csswg.org/css-grid-3/",
        folder: "Research",
        createdAt: Date.now() - 86400_000,
      },
      {
        id: "bm-2",
        title: "MDN Web Docs — CSS Grid",
        url: "https://developer.mozilla.org/en-US/docs/Web/CSS/grid",
        folder: "Research",
        createdAt: Date.now() - 43200_000,
      },
      {
        id: "bm-3",
        title: "Chromium Source Search",
        url: "https://source.chromium.org",
        folder: "Tools",
        createdAt: Date.now() - 21600_000,
      },
    ],
    history: [
      {
        url: "https://gridbyexample.com/examples/",
        title: "Grid by Example",
        host: "gridbyexample.com",
        visitCount: 14,
        lastVisit: Date.now() - 1800_000,
      },
      {
        url: "https://developer.mozilla.org/en-US/docs/Web/CSS/grid",
        title: "grid - CSS | MDN",
        host: "developer.mozilla.org",
        visitCount: 6,
        lastVisit: Date.now() - 3600_000,
      },
      {
        url: "https://wpt.fyi/results/css",
        title: "WPT Dashboard: css",
        host: "wpt.fyi",
        visitCount: 9,
        lastVisit: Date.now() - 7200_000,
      },
    ],
    archivedTabs: [
      {
        id: "arch-1",
        title: "WebGPU Specification",
        url: "https://www.w3.org/TR/webgpu/",
        spaceId: "work",
        archivedAt: Date.now() - 5400_000,
        kind: "archived",
      },
      {
        id: "arch-2",
        title: "Arc Design Language Notes",
        url: "https://notes.example.com/arc-motion",
        spaceId: "work",
        archivedAt: Date.now() - 9600_000,
        kind: "closed",
      },
    ],
    downloads: [
      {
        id: "dl-1",
        name: "zan-shell-spec-v2.pdf",
        ext: "PDF",
        sizeLabel: "2.4 MB",
        state: "completed",
        stateLabel: "Completed",
        progress: 1,
        sourceHost: "notes.example.com",
      },
      {
        id: "dl-2",
        name: "space-palette-preview.png",
        ext: "PNG",
        sizeLabel: "1.4 MB",
        state: "completed",
        stateLabel: "Completed",
        progress: 1,
        sourceHost: "figma.com",
        previewColor: "#4F7CAC",
      },
      {
        id: "dl-3",
        name: "chromium-m159-symbols.tar.zst",
        ext: "ZST",
        sizeLabel: "184 MB",
        state: "in_progress",
        stateLabel: "68% · 125 MB",
        progress: 0.68,
        sourceHost: "pub.r2.dev",
      },
    ],
    bookmarksBarVisible: false,
    appearanceOverride: "system",
    sidebarWidth: 240,
    pageZoomByHost: {},
  };
}

function loadPersistedData(isNativeHost: boolean): PersistedShellData {
  const themeParam = initialUrlParam("theme");
  const forcedAppearance = themeParam === "dark" || themeParam === "light" ? themeParam : null;
  if (typeof window === "undefined") return defaultPersistedData(isNativeHost);
  try {
    const raw = window.localStorage.getItem(STORAGE_KEY);
    const base = defaultPersistedData(isNativeHost);
    if (!raw) {
      return forcedAppearance ? { ...base, appearanceOverride: forcedAppearance } : base;
    }
    const parsed = JSON.parse(raw) as Partial<PersistedShellData>;
    if (isNativeHost) {
      const migrated = migrateLegacyNativeData(parsed, base);
      return forcedAppearance ? { ...migrated, appearanceOverride: forcedAppearance } : migrated;
    }
    return {
      ...base,
      ...parsed,
      schemaVersion: CURRENT_SCHEMA_VERSION,
      appearanceOverride: forcedAppearance || parsed.appearanceOverride || base.appearanceOverride,
      spaces: Array.isArray(parsed.spaces) && parsed.spaces.length > 0 ? parsed.spaces : base.spaces,
      folders: Array.isArray(parsed.folders) ? parsed.folders : base.folders,
      favorites: Array.isArray(parsed.favorites) ? parsed.favorites : base.favorites,
      savedPins: Array.isArray(parsed.savedPins) ? parsed.savedPins : base.savedPins || [],
      boosts: Array.isArray(parsed.boosts) ? parsed.boosts : base.boosts,
      bookmarks: Array.isArray(parsed.bookmarks) ? parsed.bookmarks : base.bookmarks,
      history: Array.isArray(parsed.history) ? parsed.history : base.history,
      archivedTabs: pruneArchivedTabs(
        Array.isArray(parsed.archivedTabs) ? parsed.archivedTabs : base.archivedTabs,
        Date.now(),
      ),
      downloads: Array.isArray(parsed.downloads) ? parsed.downloads : base.downloads,
      tabMetaByUrl: parsed.tabMetaByUrl && typeof parsed.tabMetaByUrl === "object" ? parsed.tabMetaByUrl : base.tabMetaByUrl,
      pageZoomByHost: parsed.pageZoomByHost && typeof parsed.pageZoomByHost === "object" ? parsed.pageZoomByHost : base.pageZoomByHost,
      autoArchiveHours: normalizeAutoArchiveHours(parsed.autoArchiveHours),
    };
  } catch {
    const base = defaultPersistedData(isNativeHost);
    return forcedAppearance ? { ...base, appearanceOverride: forcedAppearance } : base;
  }
}

function savePersistedData(data: PersistedShellData) {
  if (typeof window === "undefined") return;
  try {
    window.localStorage.setItem(STORAGE_KEY, JSON.stringify(data));
  } catch {
    // ignore quota errors
  }
}

function loadTabActivityMap(): Record<string, number> {
  if (typeof window === "undefined") return {};
  try {
    const raw = window.localStorage.getItem(TAB_ACTIVITY_STORAGE_KEY);
    if (!raw) return {};
    const parsed = JSON.parse(raw) as unknown;
    if (!parsed || typeof parsed !== "object" || Array.isArray(parsed)) return {};
    return compactTabActivityMap(parsed as Record<string, number>);
  } catch {
    return {};
  }
}

function saveTabActivityMap(updates: Record<string, number>) {
  if (typeof window === "undefined") return;
  try {
    // Merge with latest on-disk entries (keeping max timestamp per URL) so multi-window writes never clobber.
    const existing = loadTabActivityMap();
    for (const [url, ts] of Object.entries(updates)) {
      if (typeof ts === "number" && Number.isFinite(ts) && (existing[url] === undefined || ts > existing[url])) {
        existing[url] = ts;
      }
    }
    window.localStorage.setItem(TAB_ACTIVITY_STORAGE_KEY, JSON.stringify(compactTabActivityMap(existing)));
  } catch {
    // ignore quota errors
  }
}

function loadSessionTabActivityById(): Record<number, number> {
  if (typeof window === "undefined") return {};
  try {
    const raw = window.sessionStorage.getItem(SESSION_TAB_ACTIVITY_KEY);
    if (!raw) return {};
    const parsed = JSON.parse(raw) as unknown;
    if (!parsed || typeof parsed !== "object" || Array.isArray(parsed)) return {};
    const out: Record<number, number> = {};
    for (const [k, v] of Object.entries(parsed as Record<string, unknown>)) {
      const id = Number(k);
      if (Number.isInteger(id) && typeof v === "number" && Number.isFinite(v)) {
        out[id] = v;
      }
    }
    return out;
  } catch {
    return {};
  }
}

function saveSessionTabActivityById(map: Record<number, number>) {
  if (typeof window === "undefined") return;
  try {
    window.sessionStorage.setItem(SESSION_TAB_ACTIVITY_KEY, JSON.stringify(map));
  } catch {
    // ignore
  }
}

export function useZanShell() {
  const bridgeRef = useRef<ZanBridge | null>(null);
  if (!bridgeRef.current) {
    bridgeRef.current = getZanBridge();
  }
  const bridge = bridgeRef.current;

  const [hostInfo, setHostInfo] = useState<ZanHostInfo | null>(null);
  const [hostError, setHostError] = useState<string | null>(null);
  const [snapshot, setSnapshot] = useState<ZanSnapshot | null>(null);
  const [profiles, setProfiles] = useState<ZanProfileInfo[]>([
    { id: "Default", name: "Default", active: true, isDefault: true },
  ]);
  const [rawData, setRawData] = useState<PersistedShellData>(() => loadPersistedData(bridge.isNativeHost));
  // Per-window activeSpaceId lives strictly in sessionStorage (never written to shared localStorage)
  // so two windows switching Spaces never overwrite each other or trigger a storage ping-pong loop.
  const [windowSpaceId, setWindowSpaceId] = useState<string>(() => {
    const sessionSpace = loadSessionActiveSpaceId();
    if (sessionSpace && rawData.spaces.some((s) => s.id === sessionSpace)) {
      return sessionSpace;
    }
    return rawData.activeSpaceId || rawData.spaces[0]?.id || "work";
  });
  const skipNextSaveRef = useRef<boolean>(false);

  const effectiveActiveSpaceId = useMemo(
    () => (rawData.spaces.some((s) => s.id === windowSpaceId) ? windowSpaceId : rawData.spaces[0]?.id || "work"),
    [rawData.spaces, windowSpaceId],
  );

  const data: PersistedShellData = useMemo(
    () => (rawData.activeSpaceId === effectiveActiveSpaceId ? rawData : { ...rawData, activeSpaceId: effectiveActiveSpaceId }),
    [rawData, effectiveActiveSpaceId],
  );

  const setData = useCallback(
    (updater: PersistedShellData | ((prev: PersistedShellData) => PersistedShellData)) => {
      setRawData((prevRaw) => {
        const prevEffective =
          prevRaw.activeSpaceId === activeSpaceIdRef.current
            ? prevRaw
            : { ...prevRaw, activeSpaceId: activeSpaceIdRef.current };
        const next = typeof updater === "function" ? updater(prevEffective) : updater;
        if (next === prevEffective) return prevRaw;
        if (next.activeSpaceId && next.activeSpaceId !== activeSpaceIdRef.current) {
          saveSessionActiveSpaceId(next.activeSpaceId);
          setWindowSpaceId(next.activeSpaceId);
        }
        // Keep shared localStorage activeSpaceId stable so per-window Space switches never echo across windows.
        return { ...next, activeSpaceId: prevRaw.activeSpaceId };
      });
    },
    [],
  );

  // Unique per-window ID so cross-WebView overlay commands target ONLY the owning shell window
  const windowIdRef = useRef<string>("");
  if (!windowIdRef.current) {
    windowIdRef.current = `win-${Date.now().toString(36)}-${Math.random().toString(36).slice(2, 8)}`;
  }
  const windowId = resolveShellWindowId(hostInfo?.windowId, windowIdRef.current);
  const hostWindowIdRef = useRef<string>("");
  hostWindowIdRef.current = hostInfo?.windowId || "";
  const overlayTargetWindowIdRef = useRef<string>(initialUrlParam("targetWindowId") || "");

  // Runtime per-tab metadata keyed by Chromium tab.id (persisted in sessionStorage across reloadShell())
  const initialSessionSpaces = useRef<Record<number, string> | null>(null);
  if (initialSessionSpaces.current === null) {
    initialSessionSpaces.current = loadSessionTabSpaces();
  }
  const initialSessionFolders = useRef<Record<number, string> | null>(null);
  if (initialSessionFolders.current === null) {
    initialSessionFolders.current = loadSessionTabFolders();
  }
  const hasInitialSessionTabsRef = useRef<boolean>(Object.keys(initialSessionSpaces.current || {}).length > 0);
  const [tabSpaceById, setTabSpaceById] = useState<Record<number, string>>(() => initialSessionSpaces.current || {});
  const tabSpaceMemoryRef = useRef<Record<number, string>>(initialSessionSpaces.current || {});
  const activeSpaceIdRef = useRef<string>(data.activeSpaceId);
  activeSpaceIdRef.current = data.activeSpaceId;
  const [tabFolderById, setTabFolderById] = useState<Record<number, string>>(() => initialSessionFolders.current || {});
  const tabFolderMemoryRef = useRef<Record<number, string>>(initialSessionFolders.current || {});
  const pendingTabPlacementRef = useRef<
    Map<string, Array<{ spaceId: string; folderId: string; pinned?: boolean }>>
  >(new Map());
  const restorePoolRef = useRef<Map<string, TabSpaceSlot[]> | null>(null);
  const restoreClaimedRef = useRef<boolean>(false);
  const restoreActiveRef = useRef<boolean>(!hasInitialSessionTabsRef.current);
  const restoreSettleTimerRef = useRef<number | null>(null);
  const liveWindowIdsRef = useRef<Set<string>>(new Set());
  const liveDiscoveryDoneRef = useRef<boolean>(false);
  const [liveDiscoveryReady, setLiveDiscoveryReady] = useState<boolean>(false);
  const [restoreSettledSeq, setRestoreSettledSeq] = useState<number>(0);
  const [tabAudioById, setTabAudioById] = useState<Record<number, { playing: boolean; muted: boolean }>>({});
  const [tabReaderUrlById, setTabReaderUrlById] = useState<Record<number, string>>({});

  // UI transient state (honoring URL view / surface params synchronously on mount — 0 first-frame flash)
  const initialView = initialUrlParam("view");
  const rawSurface = initialUrlParam("surface");
  const surface: "shell" | "overlay" =
    rawSurface === "overlay" || rawSurface === "cmdk" ? "overlay" : "shell";
  const [sidebarMode, setSidebarMode] = useState<SidebarMode>(() =>
    initialView === "create" ? "createSpace" : initialView === "library" ? "library" : "tabs",
  );
  const [librarySection, setLibrarySection] = useState<LibrarySection>("downloads");
  const [overlay, setOverlay] = useState<ActiveOverlay>(() => {
    if (surface === "overlay") {
      const intentParam = initialUrlParam("intent");
      const scopeParam = initialUrlParam("scope");
      if (intentParam === "settings") {
        const initialTab: ZanSettingsTab =
          scopeParam === "shortcuts" || scopeParam === "import" ? scopeParam : "general";
        return { kind: "settings", initialTab };
      }
      const intent: ZanCmdKIntent =
        intentParam === "navigate" || intentParam === "newTab" ? intentParam : "command";
      const scope: ZanCmdKScope = scopeParam === "tabs" ? "tabs" : "all";
      const q = initialUrlParam("q") || "";
      return { kind: "cmdk", intent, scope, initialQuery: q, seq: 1 };
    }
    if (initialView === "palette") {
      return { kind: "cmdk", intent: "command", scope: "all", initialQuery: "", seq: 1 };
    }
    if (initialView === "settings") {
      return { kind: "settings", initialTab: "general" };
    }
    if (initialView === "spaceTheme") return { kind: "spaceTheme", spaceId: data.activeSpaceId };
    return { kind: "none" };
  });
  const [themePreview, setThemePreview] = useState<{ spaceId: string; theme: SpaceTheme } | null>(null);
  const [draftSpaceTheme, setDraftSpaceTheme] = useState<SpaceTheme | null>(() =>
    initialView === "create" ? createSpaceDefaultTheme(data.spaces.length) : null,
  );
  const [toast, setToast] = useState<ToastState | null>(null);
  const [toastHovered, setToastHovered] = useState(false);
  const [captureSheet, setCaptureSheet] = useState<CaptureSheetState>({
    open: false,
    filename: "",
    path: "",
    width: 2560,
    height: 1600,
    format: "PNG",
    sizeLabel: "1.4 MB",
  });
  const [splitRatio, setSplitRatio] = useState<number>(0.5);
  const [panesSwapped, setPanesSwapped] = useState<boolean>(false);
  const [miniPlayerDismissed, setMiniPlayerDismissed] = useState<boolean>(false);
  const [miniPlayerPlaying, setMiniPlayerPlaying] = useState<boolean>(true);
  const [systemDark, setSystemDark] = useState<boolean>(() =>
    typeof window !== "undefined" && window.matchMedia ? window.matchMedia("(prefers-color-scheme: dark)").matches : false,
  );

  // Sync system dark mode
  useEffect(() => {
    if (typeof window === "undefined" || !window.matchMedia) return;
    const mq = window.matchMedia("(prefers-color-scheme: dark)");
    const listener = (e: MediaQueryListEvent) => setSystemDark(e.matches);
    mq.addEventListener("change", listener);
    return () => mq.removeEventListener("change", listener);
  }, []);

  // Persist shared data changes (skip echoing back external storage events!)
  useEffect(() => {
    if (skipNextSaveRef.current) {
      skipNextSaveRef.current = false;
      return;
    }
    savePersistedData(rawData);
  }, [rawData]);

  useEffect(() => {
    if (typeof window === "undefined") return;
    const onStorage = (e: StorageEvent) => {
      if (e.key !== STORAGE_KEY) return;
      skipNextSaveRef.current = true;
      setRawData(loadPersistedData(bridge.isNativeHost));
    };
    window.addEventListener("storage", onStorage);
    return () => window.removeEventListener("storage", onStorage);
  }, [bridge.isNativeHost]);

  // Track most recently focused shell window so unaddressed overlays target strictly one window
  useEffect(() => {
    if (surface !== "shell" || typeof window === "undefined") return;
    const markActive = () => {
      try {
        window.localStorage.setItem(ACTIVE_WINDOW_KEY, windowId);
      } catch {
        // ignore
      }
    };
    markActive();
    window.addEventListener("focus", markActive);
    window.addEventListener("pointerdown", markActive, true);
    const onVis = () => {
      if (document.visibilityState === "visible") markActive();
    };
    document.addEventListener("visibilitychange", onVis);
    return () => {
      window.removeEventListener("focus", markActive);
      window.removeEventListener("pointerdown", markActive, true);
      document.removeEventListener("visibilitychange", onVis);
    };
  }, [surface, windowId]);

  // Track pending sidebar collapse transition so stale pre-animation host snapshots
  // cannot overwrite the requested target before Chromium finishes animating (~300-500ms).
  const pendingCollapseRef = useRef<{ target: boolean; seq: number } | null>(null);
  const collapseTimersRef = useRef<number[]>([]);

  const applyHostSnapshot = useCallback((incoming: ZanSnapshot) => {
    const pending = pendingCollapseRef.current;
    if (pending) {
      if (incoming.sidebar.collapsed === pending.target) {
        pendingCollapseRef.current = null;
        for (const tid of collapseTimersRef.current) window.clearTimeout(tid);
        collapseTimersRef.current = [];
        setSnapshot(incoming);
        return;
      }
      setSnapshot({
        ...incoming,
        sidebar: { ...incoming.sidebar, collapsed: pending.target },
      });
      return;
    }
    setSnapshot(incoming);
  }, []);

  // Connect to Zan host (real Chromium or Mock)
  useEffect(() => {
    let alive = true;
    const unsubSnap = bridge.on("snapshot", (snap) => {
      if (!alive) return;
      applyHostSnapshot(snap);
    });
    const unsubOverlay = bridge.on("overlay", (req) => {
      if (!alive) return;
      if (!req) {
        setOverlay({ kind: "none" });
        return;
      }
      if (req.kind === "cmdk") {
        if (req.targetWindowId) {
          overlayTargetWindowIdRef.current = req.targetWindowId;
        }
        if (req.intent === "settings") {
          const initialTab: ZanSettingsTab =
            req.scope === "shortcuts" || req.scope === "import" ? req.scope : "general";
          setOverlay({ kind: "settings", initialTab });
          return;
        }
        const scope: ZanCmdKScope = req.scope === "tabs" ? "tabs" : "all";
        setOverlay({
          kind: "cmdk",
          intent: req.intent || "command",
          scope,
          initialQuery: req.initialQuery || "",
          seq: Date.now(),
        });
      }
    });
    let stopPresence: (() => void) | null = null;
    bridge
      .connect()
      .then(async (info) => {
        if (!alive) return null;
        if (surface === "shell") {
          const resolvedWinId = resolveShellWindowId(info.windowId, windowIdRef.current);
          liveWindowIdsRef.current = await discoverLiveWindowIds(resolvedWinId, info, bridge);
          if (!alive) return null;
          stopPresence = startWindowSlotPresence(resolvedWinId);
          liveDiscoveryDoneRef.current = true;
          setLiveDiscoveryReady(true);
        } else {
          liveDiscoveryDoneRef.current = true;
          setLiveDiscoveryReady(true);
        }
        setHostInfo(info);
        if (info.capabilities.includes("profiles") && typeof bridge.listProfiles === "function") {
          void bridge
            .listProfiles()
            .then((list) => {
              if (alive && Array.isArray(list) && list.length > 0) setProfiles(list);
            })
            .catch(() => {});
        }
        return bridge.getSnapshot();
      })
      .then((snap) => {
        if (!alive || !snap) return;
        applyHostSnapshot(snap);
      })
      .catch((err) => {
        if (!alive) return;
        setHostError(err instanceof Error ? err.message : String(err));
      });
    return () => {
      alive = false;
      stopPresence?.();
      unsubSnap();
      unsubOverlay();
      for (const tid of collapseTimersRef.current) window.clearTimeout(tid);
      collapseTimersRef.current = [];
    };
  }, [bridge, applyHostSnapshot, surface]);

  const showToast = useCallback((next: Omit<ToastState, "id">) => {
    setToast({ ...next, id: Date.now() });
  }, []);

  const hasOverlayHost = Boolean(hostInfo?.capabilities.includes("overlay"));
  const hasProfileHost = Boolean(hostInfo?.capabilities.includes("profiles"));
  const hasOmniboxHost = Boolean(hostInfo?.capabilities.includes("omnibox"));
  const hasTabMetaHost = hostSupportsTabMeta(hostInfo);
  const hasBrowserDataHost = hostSupportsBrowserData(hostInfo, bridge);
  const hasDownloadControlsHost = hostSupportsDownloadControls(hostInfo, bridge);
  const hasPopupBlockerHost = hostSupportsPopupBlocker(hostInfo, bridge);
  const hasNavHistoryHost = hostSupportsNavHistory(hostInfo, bridge);
  const hasNativePagesHost = hostSupportsNativePages(hostInfo);
  const hasPagePrimitivesHost = hostSupportsPagePrimitives(hostInfo, bridge);
  const hasScopedBoostHost = hostSupportsScopedBoost(hostInfo, bridge);
  const hasWindowControlsHost = hostSupportsWindowControls(hostInfo, bridge);
  const hasSplitControlsHost = Boolean(hostInfo?.capabilities.includes("splitControls")) && typeof bridge.swapSplitPanes === "function";
  const hasSidebarControlsHost = Boolean(hostInfo?.capabilities.includes("sidebarControls")) && typeof bridge.setSidebarWidth === "function";
  const hasGlobalShortcutsHost = Boolean(hostInfo?.capabilities.includes("globalShortcuts")) && typeof bridge.setDisabledGlobalShortcuts === "function";
  const hasTabTearOffHost = Boolean(hostInfo?.capabilities.includes("tabTearOff")) && typeof bridge.detachTabToNewWindow === "function";
  const hasPwaInstallHost = Boolean(hostInfo?.capabilities.includes("pwaInstall")) && typeof bridge.installPwa === "function";
  const hasPipControlsHost =
    Boolean(hostInfo?.capabilities.includes("pipControls")) &&
    typeof bridge.toggleTabPictureInPicture === "function";
  const pwaInstallable = Boolean(hasPwaInstallHost && snapshot?.window?.pwaInstallable);
  const autoPipMode: ZanAutoPipMode = snapshot?.window?.autoPipMode ?? "ask";
  const sidebarExpandOnHover = snapshot?.sidebar.expandOnHover ?? true;
  // Arc Peek is host-backed everywhere (native ZanPeekWidget or MockZanBridge).
  // Hosts without "peek" (e.g. engine v0.2.2) keep every Peek entry point hidden.
  const hasPeekHost = Boolean(hostInfo?.capabilities.includes("peek")) && typeof bridge.openPeek === "function";
  const peekUrl: string | null = hasPeekHost && snapshot?.peek?.open ? snapshot.peek.url || null : null;

  // 2C native browserData state (real Chromium Bookmarks / History / Downloads / TabRestore)
  const [nativeBookmarks, setNativeBookmarks] = useState<BookmarkItem[]>([]);
  const [nativeHistory, setNativeHistory] = useState<HistoryItem[]>([]);
  const [nativeDownloads, setNativeDownloads] = useState<LibraryFile[]>([]);
  const [nativeClosedTabs, setNativeClosedTabs] = useState<ArchivedTabItem[]>([]);
  const historyQuerySeqRef = useRef(0);

  // 2E native windowControls state (TLS site security bound to tabId+url, same-profile windows)
  const [siteSecurityEntry, setSiteSecurityEntry] = useState<{
    tabId: number;
    url: string;
    info: ZanSiteSecurityInfo;
  } | null>(null);
  const [windowsList, setWindowsList] = useState<ZanWindowInfo[]>([]);
  const [updateStatus, setUpdateStatus] = useState<UpdateStatusPayload | null>(null);
  const updateStatusRef = useRef<UpdateStatusPayload | null>(null);
  updateStatusRef.current = updateStatus;
  const [checkingUpdates, setCheckingUpdates] = useState(false);
  const securitySeqRef = useRef(0);

  const refreshNativeBookmarks = useCallback(async () => {
    if (!hasBrowserDataHost || typeof bridge.listBookmarks !== "function") return;
    try {
      const list = await bridge.listBookmarks();
      if (Array.isArray(list)) setNativeBookmarks(list.map(mapNativeBookmark));
    } catch {
      // keep last known list
    }
  }, [hasBrowserDataHost, bridge]);

  const searchHostHistory = useCallback(
    async (query = "") => {
      if (!hasBrowserDataHost || typeof bridge.queryHistory !== "function") return;
      const seq = ++historyQuerySeqRef.current;
      try {
        const rows = await bridge.queryHistory(query, query.trim() ? 30 : 60);
        if (historyQuerySeqRef.current === seq && Array.isArray(rows)) {
          setNativeHistory(rows.map(mapNativeHistory));
        }
      } catch {
        // ignore transient query errors
      }
    },
    [hasBrowserDataHost, bridge],
  );

  const refreshNativeClosedTabs = useCallback(async () => {
    if (!hasBrowserDataHost || typeof bridge.listRecentlyClosed !== "function") return;
    try {
      const rows = await bridge.listRecentlyClosed(30);
      if (Array.isArray(rows)) {
        const spaceId = activeSpaceIdRef.current || "work";
        setNativeClosedTabs(rows.map((r) => mapNativeClosedTab(r, spaceId)));
      }
    } catch {
      // ignore
    }
  }, [hasBrowserDataHost, bridge]);

  const refreshNativeDownloads = useCallback(async () => {
    if (!hasBrowserDataHost || typeof bridge.listDownloads !== "function") return;
    try {
      const rows = await bridge.listDownloads();
      if (Array.isArray(rows)) setNativeDownloads(rows.map(mapDownloadEntryToLibraryFile));
    } catch {
      // ignore
    }
  }, [hasBrowserDataHost, bridge]);

  const refreshWindows = useCallback(async () => {
    if (!hasWindowControlsHost || typeof bridge.listWindows !== "function") return;
    try {
      const list = await bridge.listWindows();
      if (Array.isArray(list)) setWindowsList(list);
    } catch {
      // ignore
    }
  }, [hasWindowControlsHost, bridge]);

  useEffect(() => {
    if (!hasBrowserDataHost) return;
    let alive = true;
    const unsubDownloads = bridge.on("downloads", (list) => {
      if (alive && Array.isArray(list)) {
        setNativeDownloads(list.map(mapDownloadEntryToLibraryFile));
      }
    });
    void refreshNativeBookmarks();
    void searchHostHistory("");
    void refreshNativeDownloads();
    void refreshNativeClosedTabs();
    return () => {
      alive = false;
      unsubDownloads();
    };
  }, [
    hasBrowserDataHost,
    bridge,
    refreshNativeBookmarks,
    searchHostHistory,
    refreshNativeDownloads,
    refreshNativeClosedTabs,
  ]);

  const openPeek = useCallback(
    async (rawUrl: string): Promise<boolean> => {
      if (!hasPeekHost || typeof bridge.openPeek !== "function") return false;
      if (!isPeekableUrl(rawUrl)) {
        showToast({ kind: "info", title: "Can't preview this page", subtitle: describePeekError("peek_url_not_allowed") });
        return false;
      }
      try {
        return await bridge.openPeek(rawUrl);
      } catch (err) {
        showToast({ kind: "error", title: "Could not open Peek", subtitle: describePeekError(err) });
        return false;
      }
    },
    [hasPeekHost, bridge, showToast],
  );

  const closePeek = useCallback(async (): Promise<boolean> => {
    if (!hasPeekHost || typeof bridge.closePeek !== "function") return false;
    try {
      return await bridge.closePeek();
    } catch {
      return false;
    }
  }, [hasPeekHost, bridge]);

  const promotePeekToTab = useCallback(async (): Promise<boolean> => {
    if (!hasPeekHost || typeof bridge.promotePeekToTab !== "function") return false;
    try {
      return await bridge.promotePeekToTab();
    } catch (err) {
      showToast({ kind: "error", title: "Could not open Peek as a tab", subtitle: describePeekError(err) });
      return false;
    }
  }, [hasPeekHost, bridge, showToast]);

  const openPeekInSplit = useCallback(async (): Promise<boolean> => {
    if (!hasPeekHost || typeof bridge.openPeekInSplit !== "function") return false;
    try {
      return await bridge.openPeekInSplit();
    } catch (err) {
      showToast({ kind: "info", title: "Could not open Peek in Split View", subtitle: describePeekError(err) });
      return false;
    }
  }, [hasPeekHost, bridge, showToast]);

  // Back-compat setter used by preview components: a URL opens Peek, null closes it.
  const setPeekUrl = useCallback(
    (url: string | null) => {
      if (url) void openPeek(url);
      else void closePeek();
    },
    [openPeek, closePeek],
  );

  // Honor ?view=peek once the host reports Peek support (preview deep link).
  const initialPeekRequestedRef = useRef(false);
  useEffect(() => {
    if (initialView !== "peek" || initialPeekRequestedRef.current || !hasPeekHost || !snapshot) return;
    initialPeekRequestedRef.current = true;
    void openPeek("https://drafts.csswg.org/css-grid-3/");
  }, [initialView, hasPeekHost, snapshot, openPeek]);

  const activeProfile: ZanProfileInfo = useMemo(() => {
    if (snapshot?.profile) return snapshot.profile;
    return profiles.find((p) => p.active) || profiles[0] || { id: "Default", name: "Default", active: true, isDefault: true };
  }, [snapshot?.profile, profiles]);

  const refreshProfiles = useCallback(async () => {
    if (!hasProfileHost || typeof bridge.listProfiles !== "function") return;
    try {
      const list = await bridge.listProfiles();
      if (Array.isArray(list) && list.length > 0) setProfiles(list);
    } catch {
      // ignore
    }
  }, [hasProfileHost, bridge]);

  const createProfile = useCallback(
    async (name: string): Promise<ZanProfileInfo | null> => {
      const trimmed = name.trim();
      if (!trimmed) return null;
      if (!hasProfileHost || typeof bridge.createProfile !== "function") {
        showToast({
          kind: "info",
          title: "Multi-profile requires engine v0.3+",
          subtitle: "Current host supports a single Profile.",
        });
        return null;
      }
      try {
        const created = await bridge.createProfile(trimmed);
        await refreshProfiles();
        showToast({ kind: "success", title: `Created profile "${created.name}"` });
        return created;
      } catch (err) {
        showToast({ kind: "error", title: "Could not create profile", subtitle: String(err) });
        return null;
      }
    },
    [hasProfileHost, bridge, refreshProfiles, showToast],
  );

  const switchProfile = useCallback(
    async (profileId: string): Promise<boolean> => {
      if (!profileId || profileId === activeProfile.id) return true;
      if (!hasProfileHost || typeof bridge.switchProfile !== "function") return false;
      try {
        const ok = await bridge.switchProfile(profileId);
        if (ok) {
          await refreshProfiles();
          return true;
        }
        showToast({ kind: "error", title: "Could not switch profile" });
        return false;
      } catch (err) {
        showToast({ kind: "error", title: "Could not switch profile", subtitle: String(err) });
        return false;
      }
    },
    [activeProfile.id, hasProfileHost, bridge, refreshProfiles, showToast],
  );

  // Chrome extensions (host capability "extensions"; v0.2.2 hosts get an empty list, never fakes).
  const hasExtensionsHost = hostSupportsExtensions(hostInfo, bridge);
  const [extensions, setExtensions] = useState<ZanExtensionAction[]>([]);

  const refreshExtensions = useCallback(async () => {
    try {
      setExtensions(await loadExtensions(bridge, hostInfo));
    } catch {
      // keep the last known list
    }
  }, [bridge, hostInfo]);

  useEffect(() => {
    if (!hasExtensionsHost) {
      setExtensions([]);
      return;
    }
    let alive = true;
    const unsub = bridge.on("extensions", (list) => {
      if (alive) setExtensions(normalizeExtensionList(list));
    });
    void loadExtensions(bridge, hostInfo)
      .then((list) => {
        if (alive) setExtensions(list);
      })
      .catch(() => {});
    return () => {
      alive = false;
      unsub();
    };
  }, [hasExtensionsHost, bridge, hostInfo]);

  const openExtensionsPage = useCallback(async () => {
    setOverlay({ kind: "none" });
    try {
      await openExtensionsManager(bridge, hostInfo);
    } catch (err) {
      showToast({ kind: "error", title: "Could not open Extensions", subtitle: String(err) });
    }
  }, [bridge, hostInfo, showToast]);

  const openExtensionsPanel = useCallback(
    (anchor: { x: number; y: number }) => {
      if (!hasExtensionsHost) {
        void openExtensionsPage();
        return;
      }
      void refreshExtensions();
      setOverlay((prev) => (prev.kind === "extensions" ? { kind: "none" } : { kind: "extensions", anchor }));
    },
    [hasExtensionsHost, openExtensionsPage, refreshExtensions],
  );

  const triggerExtension = useCallback(
    async (id: string): Promise<boolean> => {
      if (!hasExtensionsHost || typeof bridge.triggerExtensionAction !== "function") return false;
      const ext = extensions.find((e) => e.id === id);
      // Close our popover first so the native popup (anchored in the toolbar) gets focus.
      setOverlay({ kind: "none" });
      try {
        const ok = await bridge.triggerExtensionAction(id);
        if (ok && !bridge.isNativeHost && ext?.hasPopup) {
          showToast({
            kind: "info",
            title: `${ext.name} popup`,
            subtitle: "Opens as the real MV3 popup in the Zan host.",
          });
        }
        return ok;
      } catch (err) {
        showToast({ kind: "error", title: `Could not run ${ext?.name || "extension"}`, subtitle: String(err) });
        return false;
      }
    },
    [hasExtensionsHost, bridge, extensions, showToast],
  );

  const setExtensionPinned = useCallback(
    async (id: string, pinned: boolean): Promise<boolean> => {
      if (!hasExtensionsHost || typeof bridge.setExtensionPinned !== "function") return false;
      setExtensions((prev) => applyPinned(prev, id, pinned));
      try {
        const ok = await bridge.setExtensionPinned(id, pinned);
        if (!ok) await refreshExtensions();
        return ok;
      } catch (err) {
        await refreshExtensions();
        const reason = err instanceof Error ? err.message : String(err);
        showToast({
          kind: "error",
          title: pinned ? "Could not pin extension" : "Could not unpin extension",
          subtitle: reason === "pin_forced_by_policy" ? "Pinned by your administrator." : reason,
        });
        return false;
      }
    },
    [hasExtensionsHost, bridge, refreshExtensions, showToast],
  );

  const openCmdK = useCallback(
    (req?: Partial<Omit<ZanOverlayRequest, "kind">>) => {
      const intent: ZanCmdKIntent =
        req?.intent === "navigate" || req?.intent === "newTab" ? req.intent : "command";
      const scope: ZanCmdKScope = req?.scope === "tabs" ? "tabs" : "all";
      const initialQuery = req?.initialQuery ?? "";
      // When the Chromium host provides a window-level floating overlay Widget, delegate to it
      // so Cmd+K floats centered across BrowserView instead of clipping inside the sidebar WebView.
      if (surface === "shell" && hasOverlayHost && typeof bridge.openOverlay === "function") {
        void bridge.openOverlay({ kind: "cmdk", intent, scope, initialQuery, targetWindowId: windowId }).catch(() => {
          setOverlay({ kind: "cmdk", intent, scope, initialQuery, seq: Date.now() });
        });
        return;
      }
      setOverlay({ kind: "cmdk", intent, scope, initialQuery, seq: Date.now() });
    },
    [surface, hasOverlayHost, bridge, windowId],
  );

  const openSettings = useCallback(
    (initialTab: ZanSettingsTab = "general") => {
      // Reuse the window-level floating ZanOverlayWidget so Settings renders full-width (580px)
      // centered over BrowserView instead of cramping into the 240px sidebar WebView.
      if (surface === "shell" && hasOverlayHost && typeof bridge.openOverlay === "function") {
        void bridge
          .openOverlay({ kind: "cmdk", intent: "settings", scope: initialTab, initialQuery: "", targetWindowId: windowId })
          .catch(() => {
            setOverlay({ kind: "settings", initialTab });
          });
        return;
      }
      setOverlay({ kind: "settings", initialTab });
    },
    [surface, hasOverlayHost, bridge, windowId],
  );

  const closeCmdK = useCallback(() => {
    if (surface === "overlay" && hasOverlayHost && typeof bridge.closeOverlay === "function") {
      void bridge.closeOverlay();
    }
    setOverlay({ kind: "none" });
  }, [surface, hasOverlayHost, bridge]);

  // Toast auto-dismiss (5s, pauses while hovered)
  useEffect(() => {
    if (!toast || toastHovered) return;
    const timer = window.setTimeout(() => setToast(null), 5000);
    return () => window.clearTimeout(timer);
  }, [toast, toastHovered]);

  const finishColdStartRestore = useCallback(() => {
    if (restoreSettleTimerRef.current !== null) {
      window.clearTimeout(restoreSettleTimerRef.current);
      restoreSettleTimerRef.current = null;
    }
    if (restoreActiveRef.current) {
      restoreActiveRef.current = false;
      restorePoolRef.current = null;
      setRestoreSettledSeq((n) => n + 1);
    }
  }, []);

  useEffect(() => () => {
    if (restoreSettleTimerRef.current !== null) {
      window.clearTimeout(restoreSettleTimerRef.current);
      restoreSettleTimerRef.current = null;
    }
  }, []);

  // Reconcile Chromium snapshot tabs with Farview metadata.
  // Cold-start restore consumes per-window saved URL slots once (matched by URL overlap against
  // dead/closed prior windows, surviving Browser.close empty snapshots, SIGTERM, and incremental batches),
  // after which every newly opened tab lands cleanly in the active Space.
  const rawTabs: ZanTab[] = snapshot?.tabs ?? [];
  useEffect(() => {
    if (rawTabs.length === 0) return;
    if (surface === "shell" && (!hostInfo || !liveDiscoveryDoneRef.current)) return;
    if (surface === "shell" && hostInfo && !restoreClaimedRef.current) {
      restoreClaimedRef.current = true;
      if (restoreActiveRef.current) {
        restorePoolRef.current = claimColdStartSlotPool(
          windowId,
          rawTabs.map((t) => t.url),
          liveWindowIdsRef.current,
        );
      }
    }
    const validSpaceIds = new Set(data.spaces.map((s) => s.id));
    const validFolderIds = new Set(data.folders.map((f) => f.id));
    const fallbackSpaceId = data.spaces[0]?.id || "work";
    const activePool = restoreActiveRef.current ? restorePoolRef.current : null;
    const prevTabIds = new Set(Object.keys(tabSpaceMemoryRef.current).map(Number));
    const { spaces: nextSpaces, folders: nextFolders } = reconcileTabsWithRestorePool(
      rawTabs,
      tabSpaceMemoryRef.current,
      tabFolderMemoryRef.current,
      activePool,
      data.tabMetaByUrl,
      activeSpaceIdRef.current,
      validSpaceIds,
      validFolderIds,
      fallbackSpaceId,
    );
    // Apply explicit placement for newly created tabs triggered by Undo or Saved Pins.
    if (pendingTabPlacementRef.current.size > 0) {
      for (const t of rawTabs) {
        if (prevTabIds.has(t.id)) continue;
        const key = canonicalUrlKey(t.url);
        const queue = pendingTabPlacementRef.current.get(key);
        if (queue && queue.length > 0) {
          const placed = queue.shift()!;
          if (queue.length === 0) pendingTabPlacementRef.current.delete(key);
          if (validSpaceIds.has(placed.spaceId)) nextSpaces[t.id] = placed.spaceId;
          if (placed.folderId && validFolderIds.has(placed.folderId)) {
            nextFolders[t.id] = placed.folderId;
          } else {
            nextFolders[t.id] = "";
          }
          if (placed.pinned && !t.pinned) {
            void bridge.setTabPinned(t.id, true);
          }
        }
      }
    }
    tabSpaceMemoryRef.current = nextSpaces;
    tabFolderMemoryRef.current = nextFolders;
    saveSessionTabSpaces(nextSpaces);
    saveSessionTabFolders(nextFolders);
    setTabSpaceById((prev) => {
      const prevKeys = Object.keys(prev);
      const nextKeys = Object.keys(nextSpaces);
      if (prevKeys.length === nextKeys.length && nextKeys.every((k) => prev[Number(k)] === nextSpaces[Number(k)])) {
        return prev;
      }
      return nextSpaces;
    });
    setTabFolderById((prev) => {
      const prevKeys = Object.keys(prev);
      const nextKeys = Object.keys(nextFolders);
      if (prevKeys.length === nextKeys.length && nextKeys.every((k) => prev[Number(k)] === nextFolders[Number(k)])) {
        return prev;
      }
      return nextFolders;
    });
    if (restoreActiveRef.current && restoreClaimedRef.current) {
      if (!restorePoolRef.current || restorePoolRef.current.size === 0) {
        finishColdStartRestore();
      } else if (restoreSettleTimerRef.current === null && typeof window !== "undefined") {
        restoreSettleTimerRef.current = window.setTimeout(() => {
          finishColdStartRestore();
        }, 2500);
      }
    }
  }, [rawTabs, surface, hostInfo, liveDiscoveryReady, windowId, data.spaces, data.folders, data.tabMetaByUrl, finishColdStartRestore]);

  const tabs: ShellTab[] = useMemo(() => {
    const validSpaceIds = new Set(data.spaces.map((s) => s.id));
    const validFolderIds = new Set(data.folders.map((f) => f.id));
    const fallbackSpaceId = data.spaces[0]?.id || "work";
    return rawTabs.map((t) => {
      const urlMeta = data.tabMetaByUrl[t.url];
      const tabKey = canonicalUrlKey(t.url);
      const matchedFav = data.favorites.find(
        (f) => f.tabId === t.id || (f.url && canonicalUrlKey(f.url) === tabKey),
      );
      const rawSpace = tabSpaceById[t.id] || tabSpaceMemoryRef.current[t.id] || data.activeSpaceId;
      const spaceId = validSpaceIds.has(rawSpace) ? rawSpace : fallbackSpaceId;
      const rawFolder =
        tabFolderById[t.id] !== undefined
          ? tabFolderById[t.id]
          : tabFolderMemoryRef.current[t.id] !== undefined
            ? tabFolderMemoryRef.current[t.id]
            : "";
      const folderId = rawFolder && validFolderIds.has(rawFolder) ? rawFolder : "";
      const audio = hasTabMetaHost
        ? {
            playing: Boolean(t.audible),
            muted: Boolean(t.muted),
          }
        : tabAudioById[t.id] ?? {
            playing: Boolean(urlMeta?.playingAudio),
            muted: Boolean(urlMeta?.muted),
          };
      return {
        ...t,
        spaceId,
        folderId,
        favoriteId: matchedFav ? matchedFav.id : "",
        playingAudio: audio.playing,
        muted: audio.muted,
        inPip: Boolean(t.inPip),
        unloaded: hasTabMetaHost ? Boolean(t.discarded) : false,
        readerMode: tabReaderUrlById[t.id] === t.url,
      };
    });
  }, [rawTabs, hasTabMetaHost, data.spaces, data.folders, data.favorites, data.tabMetaByUrl, data.activeSpaceId, tabSpaceById, tabFolderById, tabAudioById, tabReaderUrlById]);

  const liveTabsRef = useRef<ShellTab[]>(tabs);
  liveTabsRef.current = tabs;

  // Persist ONLY this window's live open-tab Space/Folder slots into a dedicated per-window key
  // (never inside shared STORAGE_KEY, and never overwriting with an empty teardown snapshot on Browser.close).
  useEffect(() => {
    if (surface !== "shell" || !hostInfo || restoreActiveRef.current || tabs.length === 0) return;
    saveWindowTabSlots(windowId, buildLiveWindowTabSlots(tabs), false, liveWindowIdsRef.current);
  }, [surface, hostInfo, windowId, tabs, restoreSettledSeq]);

  // Mark this window's slot record as closed on unload without overwriting slots during teardown or mid-restore.
  useEffect(() => {
    if (surface !== "shell" || !hostInfo || typeof window === "undefined") return;
    const markClosed = () => {
      if (restoreActiveRef.current || liveTabsRef.current.length === 0) {
        markWindowTabSlotsClosed(windowId);
        return;
      }
      saveWindowTabSlots(windowId, buildLiveWindowTabSlots(liveTabsRef.current), true, liveWindowIdsRef.current);
    };
    window.addEventListener("pagehide", markClosed);
    window.addEventListener("beforeunload", markClosed);
    return () => {
      window.removeEventListener("pagehide", markClosed);
      window.removeEventListener("beforeunload", markClosed);
    };
  }, [surface, hostInfo, windowId]);

  const activeTab = useMemo(() => tabs.find((t) => t.active) || tabs[0] || null, [tabs]);

  const activeSpace = useMemo(() => {
    return data.spaces.find((s) => s.id === data.activeSpaceId) || data.spaces[0];
  }, [data.spaces, data.activeSpaceId]);

  // Effective theme shown on frame (live preview > create-space draft > active Space theme)
  const effectiveTheme: SpaceTheme = useMemo(() => {
    if (themePreview && themePreview.spaceId === activeSpace?.id) {
      return themePreview.theme;
    }
    if (sidebarMode === "createSpace" && draftSpaceTheme) {
      return draftSpaceTheme;
    }
    return activeSpace?.theme || spaceThemeFromAccent("#007AFF");
  }, [themePreview, sidebarMode, draftSpaceTheme, activeSpace]);

  // Effective dark mode: Space theme mode overrides system/app appearance
  const baseDark = data.appearanceOverride === "dark" ? true : data.appearanceOverride === "light" ? false : systemDark;
  const dark =
    effectiveTheme.mode === "dark" ? true : effectiveTheme.mode === "light" ? false : baseDark;

  // Mini Media Player derived from active PiP or playing audio tab
  const miniPlayer: MiniPlayerState = useMemo(() => {
    const playingTab = tabs.find((t) => t.inPip) || tabs.find((t) => t.playingAudio);
    if (!playingTab || miniPlayerDismissed) {
      return {
        visible: false,
        dismissed: miniPlayerDismissed,
        tabId: -1,
        title: "",
        domain: "",
        url: "",
        playing: false,
        muted: false,
        inPip: false,
        progress: 0,
      };
    }
    return {
      visible: true,
      dismissed: false,
      tabId: playingTab.id,
      title: playingTab.title || "Playing Audio",
      domain: shellUrlParts(playingTab.url).host,
      url: playingTab.url,
      playing: miniPlayerPlaying,
      muted: playingTab.muted,
      inPip: playingTab.inPip,
      progress: 0.42,
    };
  }, [tabs, miniPlayerDismissed, miniPlayerPlaying]);

  // Split & Peek page layout (for full-window preview mode)
  const splitTabs = useMemo(() => {
    if (!activeTab?.splitId) return [];
    return tabs.filter((t) => t.splitId === activeTab.splitId);
  }, [tabs, activeTab]);

  const pageLayout: PageLayout = peekUrl ? "peek" : splitTabs.length >= 2 ? "split" : "single";
  const primarySurface: PaneSurface = activeTab
    ? activeTab.url === "chrome://newtab/" || activeTab.url === "about:blank"
      ? "start"
      : activeTab.readerMode
        ? "reader"
        : "web"
    : "start";

  // Helper: record history when navigating
  const recordHistory = useCallback((url: string, title?: string) => {
    const { host } = shellUrlParts(url);
    if (!host || url.startsWith("chrome://") || url.startsWith("about:")) return;
    setData((prev) => {
      const existing = prev.history.find((h) => h.url === url);
      const nextItem = {
        url,
        title: title || existing?.title || host,
        host,
        visitCount: (existing?.visitCount || 0) + 1,
        lastVisit: Date.now(),
      };
      return {
        ...prev,
        history: [nextItem, ...prev.history.filter((h) => h.url !== url)].slice(0, 100),
      };
    });
  }, []);

  // === Tab & Navigation Actions ===
  const activateTab = useCallback(
    async (id: number) => {
      const target = tabs.find((t) => t.id === id);
      if (target && target.spaceId !== data.activeSpaceId) {
        setData((prev) => ({ ...prev, activeSpaceId: target.spaceId }));
      }
      await bridge.activateTab(id);
    },
    [bridge, tabs, data.activeSpaceId],
  );

  const createTab = useCallback(
    async (url?: string) => {
      finishColdStartRestore();
      const trimmed = url?.trim();
      if (!trimmed) {
        await bridge.createTab(undefined);
        return;
      }
      const payload = hasOmniboxHost ? trimmed : resolveNavigationInput(trimmed);
      if (!hasOmniboxHost || isNavigableUrlLike(trimmed)) {
        recordHistory(resolveNavigationInput(trimmed));
      }
      await bridge.createTab(payload);
    },
    [bridge, hasOmniboxHost, recordHistory, finishColdStartRestore],
  );

  const closeTab = useCallback(
    async (id: number, kind: "closed" | "archived" = "closed"): Promise<string | null> => {
      const target = tabs.find((t) => t.id === id);
      const closed = await bridge.closeTab(id);
      if (closed === false) {
        return null;
      }
      let archivedId: string | null = null;
      if (
        (kind === "archived" || !hasBrowserDataHost) &&
        target &&
        target.url &&
        target.url !== "chrome://newtab/"
      ) {
        const now = Date.now();
        archivedId = `${kind}-${now}-${target.id}`;
        const entry: ArchivedTabItem = {
          id: archivedId,
          title: target.title || shellUrlParts(target.url).host || "Untitled",
          url: target.url,
          spaceId: target.spaceId,
          archivedAt: now,
          kind,
        };
        setData((prev) => ({
          ...prev,
          archivedTabs: pruneArchivedTabs([entry, ...prev.archivedTabs], now),
        }));
      }
      if (hasBrowserDataHost) {
        window.setTimeout(() => void refreshNativeClosedTabs(), 120);
      }
      return archivedId;
    },
    [bridge, tabs, hasBrowserDataHost, refreshNativeClosedTabs],
  );

  const navigate = useCallback(
    async (raw: string, id?: number) => {
      const trimmed = raw.trim();
      const payload = hasOmniboxHost ? trimmed : resolveNavigationInput(trimmed);
      if (!hasOmniboxHost || isNavigableUrlLike(trimmed)) {
        recordHistory(resolveNavigationInput(trimmed));
      }
      await bridge.navigate(payload, id);
    },
    [bridge, hasOmniboxHost, recordHistory],
  );

  // Open an existing bookmark/history/archived URL directly without sending non-HTTP schemes to web search.
  const openExactUrl = useCallback(
    async (rawUrl: string, inNewTab = false): Promise<boolean> => {
      const outcome = await openDirectSavedUrl(rawUrl, (u) =>
        inNewTab ? bridge.createTab(u) : bridge.navigate(u),
      );
      if (!outcome.opened) {
        if (outcome.reason === "unsupported_scheme") {
          showToast({
            kind: "info",
            title: "Unsupported link scheme",
            subtitle: "Only http(s) links can be opened directly.",
          });
        } else {
          showToast({ kind: "error", title: "Could not open link" });
        }
        return false;
      }
      recordHistory(rawUrl);
      return true;
    },
    [bridge, recordHistory, showToast],
  );

  const setTabPinned = useCallback(
    async (id: number, pinned: boolean) => {
      if (!pinned) {
        setTabFolderById((prev) => {
          const next = { ...prev };
          delete next[id];
          return next;
        });
      }
      await bridge.setTabPinned(id, pinned);
    },
    [bridge],
  );

  const toggleSplit = useCallback(
    async (id?: number) => {
      const targetId = id ?? activeTab?.id;
      if (targetId === undefined) return;
      if (peekUrl) await closePeek();
      try {
        await bridge.toggleSplit(targetId);
      } catch (err) {
        const msg = err instanceof Error ? err.message : String(err);
        showToast({
          kind: "info",
          title: msg.includes("active_tab_already_split")
            ? "Current tab is already in Split View"
            : "Could not split tab",
          subtitle: msg.includes("active_tab_already_split")
            ? "Exit the current Split View before pairing another tab."
            : undefined,
        });
      }
    },
    [bridge, activeTab, peekUrl, closePeek, showToast],
  );

  const executeCommand = useCallback(
    async (cmd: ZanAllowedCommand): Promise<boolean> => {
      try {
        return await bridge.executeCommand(cmd);
      } catch {
        return false;
      }
    },
    [bridge],
  );

  const setSidebarCollapsed = useCallback(
    async (collapsed: boolean) => {
      const seq = (pendingCollapseRef.current?.seq ?? 0) + 1;
      for (const tid of collapseTimersRef.current) window.clearTimeout(tid);
      collapseTimersRef.current = [];
      pendingCollapseRef.current = { target: collapsed, seq };
      setSnapshot((prev) => (prev ? { ...prev, sidebar: { ...prev.sidebar, collapsed } } : prev));

      const ok = await bridge.setSidebarCollapsed(collapsed);
      if (pendingCollapseRef.current?.seq !== seq) return;
      if (ok === false) {
        pendingCollapseRef.current = null;
        void bridge
          .getSnapshot()
          .then((fresh) => setSnapshot(fresh))
          .catch(() => {});
        return;
      }

      // v0.2.2 host animates RequestCollapse asynchronously (~300-500ms) without pushing a snapshot;
      // poll briefly until the host reaches the requested target, keeping the latest click authoritative.
      if (typeof window !== "undefined") {
        const scheduleCheck = (delayMs: number, isFinal: boolean) => {
          const tid = window.setTimeout(() => {
            if (pendingCollapseRef.current?.seq !== seq) return;
            void bridge
              .getSnapshot()
              .then((fresh) => {
                if (pendingCollapseRef.current?.seq !== seq) return;
                if (fresh.sidebar.collapsed === collapsed) {
                  pendingCollapseRef.current = null;
                  for (const t of collapseTimersRef.current) window.clearTimeout(t);
                  collapseTimersRef.current = [];
                  setSnapshot(fresh);
                } else if (isFinal) {
                  pendingCollapseRef.current = null;
                  setSnapshot(fresh);
                }
              })
              .catch(() => {});
          }, delayMs);
          collapseTimersRef.current.push(tid);
        };
        scheduleCheck(150, false);
        scheduleCheck(350, false);
        scheduleCheck(650, false);
        scheduleCheck(1050, true);
      }
    },
    [bridge],
  );

  const reloadShell = useCallback(async () => {
    await bridge.reloadShell();
  }, [bridge]);

  // === Favorites ===
  const selectFavorite = useCallback(
    async (fav: FavoriteItem) => {
      const favKey = canonicalUrlKey(fav.url);
      const openMatch = tabs.find((t) => t.id === fav.tabId || canonicalUrlKey(t.url) === favKey);
      if (openMatch) {
        await bridge.activateTab(openMatch.id);
      } else {
        await bridge.createTab(fav.url);
      }
    },
    [bridge, tabs],
  );

  const toggleFavoriteTab = useCallback(
    async (tab: ShellTab) => {
      const tabKey = canonicalUrlKey(tab.url);
      const existing = data.favorites.find((f) => f.tabId === tab.id || canonicalUrlKey(f.url) === tabKey);
      if (existing) {
        setData((prev) => ({
          ...prev,
          favorites: prev.favorites.filter((f) => f.id !== existing.id),
        }));
        return;
      }
      if (data.favorites.length >= MAX_FAVORITES) {
        showToast({
          kind: "info",
          title: "Favorites is full",
          subtitle: `Keep up to ${MAX_FAVORITES} Favorites in the top grid.`,
        });
        return;
      }
      const nextFav: FavoriteItem = {
        id: `fav-${Date.now()}`,
        title: tab.title || shellUrlParts(tab.url).host || "Favorite",
        url: tab.url,
        tabId: tab.id,
      };
      setData((prev) => ({ ...prev, favorites: [...prev.favorites, nextFav] }));
      if (!tab.pinned) {
        await bridge.setTabPinned(tab.id, true);
      }
    },
    [data.favorites, bridge, showToast],
  );

  const removeFavorite = useCallback((favId: string) => {
    setData((prev) => ({ ...prev, favorites: prev.favorites.filter((f) => f.id !== favId) }));
  }, []);

  // === Saved Pins (persisted Pinned & Folder entries, including Arc imports) ===
  const queueTabPlacement = useCallback(
    (url: string, placement: { spaceId: string; folderId: string; pinned?: boolean }) => {
      const key = canonicalUrlKey(url);
      const existing = pendingTabPlacementRef.current.get(key) || [];
      existing.push(placement);
      pendingTabPlacementRef.current.set(key, existing);
    },
    [],
  );

  const openSavedPin = useCallback(
    async (pin: SavedPinItem) => {
      const pinKey = canonicalUrlKey(pin.url);
      const openMatch = tabs.find(
        (t) =>
          t.spaceId === pin.spaceId &&
          t.folderId === pin.folderId &&
          canonicalUrlKey(t.url) === pinKey,
      );
      if (openMatch) {
        await bridge.activateTab(openMatch.id);
        return;
      }
      queueTabPlacement(pin.url, {
        spaceId: pin.spaceId,
        folderId: pin.folderId,
        pinned: !pin.folderId,
      });
      await bridge.createTab(pin.url);
    },
    [tabs, bridge, queueTabPlacement],
  );

  const removeSavedPin = useCallback((pinId: string) => {
    setData((prev) => ({
      ...prev,
      savedPins: (prev.savedPins || []).filter((p) => p.id !== pinId),
    }));
  }, []);

  // === Folders ===
  const createFolder = useCallback(
    (name?: string, color = "#007AFF") => {
      const idx = data.folders.filter((f) => f.spaceId === data.activeSpaceId).length + 1;
      const folder: FolderItem = {
        id: `folder-${Date.now()}`,
        spaceId: data.activeSpaceId,
        name: (name || "").trim() || `Folder ${idx}`,
        color,
        collapsed: false,
      };
      setData((prev) => ({ ...prev, folders: [...prev.folders, folder] }));
      return folder;
    },
    [data.folders, data.activeSpaceId],
  );

  const toggleFolder = useCallback((folderId: string) => {
    setData((prev) => ({
      ...prev,
      folders: prev.folders.map((f) => (f.id === folderId ? { ...f, collapsed: !f.collapsed } : f)),
    }));
  }, []);

  const updateFolder = useCallback((folderId: string, patch: Partial<Pick<FolderItem, "name" | "color">>) => {
    setData((prev) => ({
      ...prev,
      folders: prev.folders.map((f) => (f.id === folderId ? { ...f, ...patch } : f)),
    }));
  }, []);

  const deleteFolder = useCallback((folderId: string) => {
    setTabFolderById((prev) => {
      const next: Record<number, string> = {};
      for (const [k, v] of Object.entries(prev)) {
        if (v !== folderId) next[Number(k)] = v;
      }
      return next;
    });
    setData((prev) => ({
      ...prev,
      folders: prev.folders.filter((f) => f.id !== folderId),
    }));
  }, []);

  // === Drag & Drop Tab Organization ===
  const moveTabToContainer = useCallback(
    async (
      tabId: number,
      target: {
        kind: "favorites" | "folder" | "pinned" | "today";
        folderId?: string;
        beforeTabId?: number;
        afterTabId?: number;
      },
    ) => {
      const tab = tabs.find((t) => t.id === tabId);
      if (!tab) return;

      if (target.kind === "favorites") {
        await toggleFavoriteTab(tab);
        return;
      }

      // Remove from favorites if moving out
      if (tab.favoriteId) {
        removeFavorite(tab.favoriteId);
      }

      finishColdStartRestore();
      if (target.kind === "folder" && target.folderId) {
        tabFolderMemoryRef.current = { ...tabFolderMemoryRef.current, [tabId]: target.folderId! };
        saveSessionTabFolders(tabFolderMemoryRef.current);
        setTabFolderById((prev) => ({ ...prev, [tabId]: target.folderId! }));
        setData((prev) => ({
          ...prev,
          folders: prev.folders.map((f) => (f.id === target.folderId ? { ...f, collapsed: false } : f)),
          tabMetaByUrl: {
            ...prev.tabMetaByUrl,
            [tab.url]: { spaceId: tab.spaceId, folderId: target.folderId! },
          },
        }));
        if (!tab.pinned) await bridge.setTabPinned(tabId, true);
      } else if (target.kind === "pinned") {
        tabFolderMemoryRef.current = { ...tabFolderMemoryRef.current, [tabId]: "" };
        saveSessionTabFolders(tabFolderMemoryRef.current);
        setTabFolderById((prev) => ({ ...prev, [tabId]: "" }));
        setData((prev) => ({
          ...prev,
          tabMetaByUrl: { ...prev.tabMetaByUrl, [tab.url]: { spaceId: tab.spaceId, folderId: "" } },
        }));
        if (!tab.pinned) await bridge.setTabPinned(tabId, true);
      } else {
        tabFolderMemoryRef.current = { ...tabFolderMemoryRef.current, [tabId]: "" };
        saveSessionTabFolders(tabFolderMemoryRef.current);
        setTabFolderById((prev) => ({ ...prev, [tabId]: "" }));
        setData((prev) => ({
          ...prev,
          tabMetaByUrl: { ...prev.tabMetaByUrl, [tab.url]: { spaceId: tab.spaceId, folderId: "" } },
        }));
        if (tab.pinned) await bridge.setTabPinned(tabId, false);
      }

      if (target.beforeTabId !== undefined && target.beforeTabId !== tabId) {
        const destTab = tabs.find((t) => t.id === target.beforeTabId);
        if (destTab) {
          const toIndex = computeMoveTabIndex(tab.index, destTab.index);
          if (toIndex !== tab.index) {
            await bridge.moveTab(tabId, toIndex);
          }
        }
      } else if (target.afterTabId !== undefined && target.afterTabId !== tabId) {
        const destTab = tabs.find((t) => t.id === target.afterTabId);
        if (destTab) {
          const toIndex = computeMoveTabIndexAfter(tab.index, destTab.index);
          if (toIndex !== tab.index) {
            await bridge.moveTab(tabId, toIndex);
          }
        }
      }
    },
    [tabs, bridge, toggleFavoriteTab, removeFavorite, finishColdStartRestore],
  );

  const moveTabToSpace = useCallback(
    (tabId: number, spaceId: string) => {
      finishColdStartRestore();
      const tab = tabs.find((t) => t.id === tabId);
      tabSpaceMemoryRef.current = { ...tabSpaceMemoryRef.current, [tabId]: spaceId };
      tabFolderMemoryRef.current = { ...tabFolderMemoryRef.current, [tabId]: "" };
      saveSessionTabSpaces(tabSpaceMemoryRef.current);
      saveSessionTabFolders(tabFolderMemoryRef.current);
      setTabSpaceById((prev) => ({ ...prev, [tabId]: spaceId }));
      setTabFolderById((prev) => ({ ...prev, [tabId]: "" }));
      if (tab) {
        setData((prev) => ({
          ...prev,
          tabMetaByUrl: { ...prev.tabMetaByUrl, [tab.url]: { spaceId, folderId: "" } },
        }));
      }
    },
    [tabs, finishColdStartRestore],
  );

  // === Clear Today Tabs + Undo Toast ===
  const clearTodayTabs = useCallback(async () => {
    const toClose = tabs.filter(
      (t) =>
        t.spaceId === data.activeSpaceId &&
        !t.pinned &&
        !t.favoriteId &&
        !t.folderId &&
        !t.active &&
        !t.playingAudio &&
        !t.inPip &&
        !t.splitId,
    );
    if (toClose.length === 0) return;
    const saved: Array<{ archivedId: string | null; title: string; url: string; spaceId: string }> = [];
    for (const t of toClose) {
      try {
        const archivedId = await closeTab(t.id, "archived");
        saved.push({ archivedId, title: t.title, url: t.url, spaceId: t.spaceId });
      } catch {
        // continue clearing remaining tabs
      }
    }
    if (saved.length === 0) return;
    showToast({
      kind: "info",
      title: `Cleared ${saved.length} Today ${saved.length === 1 ? "tab" : "tabs"}`,
      subtitle: "Saved in Library → Archived for 30 days",
      actionLabel: "Undo",
      onAction: () => {
        const restoreNow = Date.now();
        const restoredIds = new Set(saved.map((s) => s.archivedId).filter((x): x is string => Boolean(x)));
        const updates: Record<string, number> = {};
        for (const item of saved) {
          updates[item.url] = restoreNow;
          queueTabPlacement(item.url, { spaceId: item.spaceId, folderId: "" });
          void bridge.createTab(item.url);
        }
        tabLastActiveByUrlRef.current = compactTabActivityMap({
          ...(tabLastActiveByUrlRef.current || {}),
          ...updates,
        });
        saveTabActivityMap(updates);
        if (restoredIds.size > 0) {
          setData((prev) => ({
            ...prev,
            archivedTabs: prev.archivedTabs.filter((a) => !restoredIds.has(a.id)),
          }));
        }
        setToast(null);
      },
    });
  }, [tabs, data.activeSpaceId, closeTab, showToast, bridge, queueTabPlacement]);

  // === Spaces ===
  const selectSpace = useCallback(
    (spaceId: string) => {
      if (surface === "overlay") {
        dispatchShellSurfaceCommand({
          type: "selectSpace",
          spaceId,
          targetWindowId: overlayTargetWindowIdRef.current || hostWindowIdRef.current || undefined,
        });
        return;
      }
      finishColdStartRestore();
      saveSessionActiveSpaceId(spaceId);
      setWindowSpaceId(spaceId);
      setSidebarMode("tabs");
    },
    [surface, finishColdStartRestore],
  );

  const startCreateSpace = useCallback(() => {
    const nextTheme = createSpaceDefaultTheme(data.spaces.length);
    setDraftSpaceTheme(nextTheme);
    setOverlay({ kind: "none" });
    setSidebarMode("createSpace");
  }, [data.spaces.length]);

  const finishCreateSpace = useCallback(
    (name: string, theme: SpaceTheme) => {
      const trimmed = name.trim();
      if (!trimmed) return;
      const newSpace: SpaceItem = {
        id: `space-${Date.now()}`,
        name: trimmed,
        theme,
      };
      saveSessionActiveSpaceId(newSpace.id);
      setData((prev) => ({
        ...prev,
        spaces: [...prev.spaces, newSpace],
        activeSpaceId: newSpace.id,
      }));
      setWindowSpaceId(newSpace.id);
      setDraftSpaceTheme(null);
      setThemePreview(null);
      setSidebarMode("tabs");
    },
    [setData],
  );

  const cancelCreateSpace = useCallback(() => {
    setDraftSpaceTheme(null);
    setThemePreview(null);
    setSidebarMode("tabs");
  }, []);

  const updateSpace = useCallback((spaceId: string, patch: Partial<Pick<SpaceItem, "name" | "theme">>) => {
    setData((prev) => ({
      ...prev,
      spaces: prev.spaces.map((s) => (s.id === spaceId ? { ...s, ...patch } : s)),
    }));
  }, []);

  const deleteSpace = useCallback((spaceId: string) => {
    setData((prev) => {
      if (prev.spaces.length <= 1) return prev;
      const remaining = prev.spaces.filter((s) => s.id !== spaceId);
      return {
        ...prev,
        spaces: remaining,
        activeSpaceId: prev.activeSpaceId === spaceId ? remaining[0].id : prev.activeSpaceId,
      };
    });
  }, []);

  // === Boosts, Bookmarks, Audio, Reader, Zoom, Downloads, Window Controls ===
  const saveBoost = useCallback((boost: SiteBoost) => {
    const normalizedHost = boost.host.trim().toLowerCase();
    const nextBoost = { ...boost, host: normalizedHost };
    setData((prev) => {
      const exists = prev.boosts.some((b) => b.host === normalizedHost);
      return {
        ...prev,
        boosts: exists ? prev.boosts.map((b) => (b.host === normalizedHost ? nextBoost : b)) : [nextBoost, ...prev.boosts],
      };
    });
  }, []);

  const toggleBookmarkActive = useCallback(async () => {
    if (!activeTab || !activeTab.url || activeTab.url.startsWith("chrome://")) return;
    if (hasBrowserDataHost && typeof bridge.toggleBookmark === "function") {
      try {
        const res = await bridge.toggleBookmark(
          activeTab.url,
          activeTab.title || shellUrlParts(activeTab.url).host,
          "",
        );
        await refreshNativeBookmarks();
        showToast({
          kind: res.bookmarked ? "success" : "info",
          title: res.bookmarked ? "Saved to Bookmarks" : "Bookmarks updated",
          subtitle: shellUrlParts(activeTab.url).host,
        });
      } catch (err) {
        showToast({ kind: "error", title: "Could not update bookmark", subtitle: String(err) });
      }
      return;
    }
    setData((prev) => {
      const existing = prev.bookmarks.find((b) => b.url === activeTab.url);
      if (existing) {
        return { ...prev, bookmarks: prev.bookmarks.filter((b) => b.id !== existing.id) };
      }
      const next: BookmarkItem = {
        id: `bm-${Date.now()}`,
        title: activeTab.title || shellUrlParts(activeTab.url).host,
        url: activeTab.url,
        folder: activeSpace?.name || "Bookmarks",
        createdAt: Date.now(),
      };
      return { ...prev, bookmarks: [next, ...prev.bookmarks] };
    });
  }, [activeTab, activeSpace, hasBrowserDataHost, bridge, refreshNativeBookmarks, showToast]);

  const toggleTabMute = useCallback(
    (tabId: number) => {
      if (hasTabMetaHost && typeof bridge.setTabMuted === "function") {
        const cur = tabs.find((t) => t.id === tabId);
        void bridge.setTabMuted(tabId, !cur?.muted).catch(() => {});
        return;
      }
      setTabAudioById((prev) => {
        const cur = prev[tabId] || { playing: true, muted: false };
        return { ...prev, [tabId]: { ...cur, muted: !cur.muted } };
      });
    },
    [hasTabMetaHost, bridge, tabs],
  );

  const duplicateTab = useCallback(
    async (tabId?: number) => {
      const targetId = tabId ?? activeTab?.id;
      if (targetId === undefined) return;
      if (hasTabMetaHost && typeof bridge.duplicateTab === "function") {
        await bridge.duplicateTab(targetId).catch(() => {});
        return;
      }
      const target = tabs.find((t) => t.id === targetId);
      if (target?.url) await createTab(target.url);
    },
    [activeTab?.id, hasTabMetaHost, bridge, tabs, createTab],
  );

  const discardTab = useCallback(
    async (tabId: number) => {
      if (!hasTabMetaHost || typeof bridge.discardTab !== "function") return;
      try {
        const ok = await bridge.discardTab(tabId);
        if (ok) showToast({ kind: "info", title: "Tab put to sleep" });
      } catch (err) {
        showToast({ kind: "error", title: "Could not sleep tab", subtitle: String(err) });
      }
    },
    [hasTabMetaHost, bridge, showToast],
  );

  const toggleReaderMode = useCallback(
    async (tabId?: number) => {
      const target = tabId !== undefined ? tabs.find((t) => t.id === tabId) : activeTab;
      if (!target) return;
      const id = target.id;
      const enabling = tabReaderUrlById[id] !== target.url;
      if (hasPagePrimitivesHost && typeof bridge.injectStyle === "function" && typeof bridge.removeStyle === "function") {
        try {
          if (enabling) {
            await bridge.injectStyle(id, NATIVE_READER_CSS, READER_STYLE_KEY);
            setTabReaderUrlById((prev) => ({ ...prev, [id]: target.url }));
            if (typeof bridge.extractReadableText === "function") {
              const extracted = await bridge.extractReadableText(id).catch(() => null);
              if (extracted && extracted.wordCount > 0) {
                showToast({
                  kind: "info",
                  title: "Reader mode enabled",
                  subtitle: `${extracted.wordCount} words`,
                });
              }
            }
          } else {
            await bridge.removeStyle(id, READER_STYLE_KEY);
            setTabReaderUrlById((prev) => {
              const next = { ...prev };
              delete next[id];
              return next;
            });
          }
        } catch (err) {
          showToast({
            kind: "info",
            title: "Reader mode unavailable",
            subtitle: String(err).includes("restricted_url") ? "Only available on http(s) pages." : String(err),
          });
        }
        return;
      }
      setTabReaderUrlById((prev) => {
        if (enabling) return { ...prev, [id]: target.url };
        const next = { ...prev };
        delete next[id];
        return next;
      });
    },
    [tabs, activeTab, tabReaderUrlById, hasPagePrimitivesHost, bridge, showToast],
  );

  const copyCleanUrl = useCallback(
    async (rawUrl?: string) => {
      const u = cleanTrackingUrl(rawUrl || activeTab?.url || "");
      if (!u) return;
      try {
        await navigator.clipboard?.writeText(u);
      } catch {
        // clipboard may be blocked in headless
      }
      showToast({ kind: "success", title: "Copied clean URL", subtitle: shellUrlParts(u).host });
    },
    [activeTab, showToast],
  );

  const openDownload = useCallback(
    async (id: number) => {
      if (!hasBrowserDataHost || typeof bridge.openDownload !== "function") return;
      try {
        const ok = await bridge.openDownload(id);
        if (!ok) showToast({ kind: "info", title: "Download cannot be opened yet" });
      } catch (err) {
        showToast({ kind: "error", title: "Could not open download", subtitle: String(err) });
      }
    },
    [hasBrowserDataHost, bridge, showToast],
  );

  const showDownloadInFolder = useCallback(
    async (id: number) => {
      if (!hasBrowserDataHost || typeof bridge.showDownloadInFolder !== "function") return;
      try {
        const ok = await bridge.showDownloadInFolder(id);
        if (!ok) showToast({ kind: "info", title: "File is no longer available in folder" });
      } catch (err) {
        showToast({ kind: "error", title: "Could not show file", subtitle: String(err) });
      }
    },
    [hasBrowserDataHost, bridge, showToast],
  );

  const cancelDownload = useCallback(
    async (id: number) => {
      if (!hasBrowserDataHost || typeof bridge.cancelDownload !== "function") return;
      try {
        await bridge.cancelDownload(id);
        await refreshNativeDownloads();
      } catch {
        // ignore
      }
    },
    [hasBrowserDataHost, bridge, refreshNativeDownloads],
  );

  const pauseDownload = useCallback(
    async (id: number) => {
      if (!hasDownloadControlsHost || typeof bridge.pauseDownload !== "function") return;
      try {
        await bridge.pauseDownload(id);
        await refreshNativeDownloads();
      } catch {
        // ignore
      }
    },
    [hasDownloadControlsHost, bridge, refreshNativeDownloads],
  );

  const resumeDownload = useCallback(
    async (id: number) => {
      if (!hasDownloadControlsHost || typeof bridge.resumeDownload !== "function") return;
      try {
        await bridge.resumeDownload(id);
        await refreshNativeDownloads();
      } catch {
        // ignore
      }
    },
    [hasDownloadControlsHost, bridge, refreshNativeDownloads],
  );

  const listBlockedPopups = useCallback(
    async (tabId?: number): Promise<ZanBlockedPopup[]> => {
      if (!hasPopupBlockerHost || typeof bridge.listBlockedPopups !== "function") return [];
      try {
        const list = await bridge.listBlockedPopups(tabId);
        return Array.isArray(list) ? list : [];
      } catch {
        return [];
      }
    },
    [hasPopupBlockerHost, bridge],
  );

  const allowBlockedPopup = useCallback(
    async (popupId: number, tabId?: number): Promise<boolean> => {
      if (!hasPopupBlockerHost || typeof bridge.allowBlockedPopup !== "function") return false;
      try {
        return await bridge.allowBlockedPopup(popupId, tabId);
      } catch (err) {
        showToast({ kind: "error", title: "Could not open blocked popup", subtitle: String(err) });
        return false;
      }
    },
    [hasPopupBlockerHost, bridge, showToast],
  );

  const listNavHistory = useCallback(
    async (tabId?: number): Promise<ZanNavHistoryResult | null> => {
      if (!hasNavHistoryHost || typeof bridge.listNavHistory !== "function") return null;
      try {
        const res = await bridge.listNavHistory(tabId);
        if (res && Array.isArray(res.entries)) return res;
        return null;
      } catch {
        return null;
      }
    },
    [hasNavHistoryHost, bridge],
  );

  const goToNavIndex = useCallback(
    async (index: number, tabId?: number): Promise<boolean> => {
      if (!hasNavHistoryHost || typeof bridge.goToNavIndex !== "function") return false;
      try {
        return await bridge.goToNavIndex(index, tabId);
      } catch {
        return false;
      }
    },
    [hasNavHistoryHost, bridge],
  );

  const reopenClosedTab = useCallback(
    async (item?: ArchivedTabItem) => {
      // Unspecified restore (Cmd/Ctrl+Shift+T, Command Palette): prefer native
      // IDC_RESTORE_TAB so closed windows and tab groups restore faithfully.
      if (!item && bridge.isNativeHost) {
        try {
          const topNative = nativeClosedTabs[0];
          const ok = await bridge.executeCommand("restoreTab");
          if (ok) {
            if (topNative) {
              setData((prev) => {
                const idx = prev.archivedTabs.findIndex(
                  (a) => a.url === topNative.url && Math.abs(a.archivedAt - topNative.archivedAt) <= 10_000,
                );
                if (idx < 0) return prev;
                const next = [...prev.archivedTabs];
                next.splice(idx, 1);
                return { ...prev, archivedTabs: next };
              });
            }
            if (hasBrowserDataHost) await refreshNativeClosedTabs();
            return;
          }
        } catch {
          // Older hosts without "restoreTab" fall back to restoreClosedTab below.
        }
      }
      const effectiveList = hasBrowserDataHost ? [...nativeClosedTabs, ...data.archivedTabs] : data.archivedTabs;
      const target = item || effectiveList[0];
      if (!target) return;
      if (target.nativeSessionId && hasBrowserDataHost && typeof bridge.restoreClosedTab === "function") {
        const ok = await bridge.restoreClosedTab(target.nativeSessionId).catch(() => false);
        if (ok) {
          setData((prev) => {
            const idx = prev.archivedTabs.findIndex(
              (a) => a.url === target.url && Math.abs(a.archivedAt - target.archivedAt) <= 10_000,
            );
            if (idx < 0) return prev;
            const next = [...prev.archivedTabs];
            next.splice(idx, 1);
            return { ...prev, archivedTabs: next };
          });
          await refreshNativeClosedTabs();
          return;
        }
        showToast({ kind: "info", title: "Could not restore closed tab" });
        return;
      }
      // If a matching TabRestore entry exists on native host, consume it so restoring a local archived row
      // does not reveal a duplicate native "Closed · Restore" ghost row.
      let opened = false;
      if (hasBrowserDataHost && typeof bridge.restoreClosedTab === "function") {
        const matchingNative = nativeClosedTabs.find(
          (n) => n.nativeSessionId && n.url === target.url && Math.abs(n.archivedAt - target.archivedAt) <= 10_000,
        );
        if (matchingNative?.nativeSessionId) {
          opened = await bridge.restoreClosedTab(matchingNative.nativeSessionId).catch(() => false);
          if (opened) {
            await refreshNativeClosedTabs();
          }
        }
      }
      if (!opened) {
        opened = await openExactUrl(target.url, true);
      }
      if (opened) {
        const now = Date.now();
        tabLastActiveByUrlRef.current = compactTabActivityMap({
          ...tabLastActiveByUrlRef.current,
          [target.url]: now,
        });
        saveTabActivityMap(tabLastActiveByUrlRef.current);
        setData((prev) => ({
          ...prev,
          archivedTabs: prev.archivedTabs.filter((a) => a.id !== target.id),
        }));
      }
    },
    [hasBrowserDataHost, nativeClosedTabs, data.archivedTabs, bridge, refreshNativeClosedTabs, showToast, openExactUrl],
  );

  const clearArchivedTabs = useCallback(() => {
    const backup = data.archivedTabs;
    if (backup.length === 0) return;
    setData((prev) => ({ ...prev, archivedTabs: [] }));
    showToast({
      kind: "info",
      title: `Cleared ${backup.length} archived ${backup.length === 1 ? "tab" : "tabs"}`,
      actionLabel: "Undo",
      onAction: () => {
        setData((prev) => ({ ...prev, archivedTabs: backup }));
        setToast(null);
      },
    });
  }, [data.archivedTabs, showToast]);

  const shortcuts: ZanShortcutMap = useMemo(
    () => normalizeShortcutMap(data.shortcuts),
    [data.shortcuts],
  );

  const disabledGlobalShortcuts: ZanGlobalShortcutId[] = useMemo(
    () => (Array.isArray(data.disabledGlobalShortcuts) ? data.disabledGlobalShortcuts : []),
    [data.disabledGlobalShortcuts],
  );

  const setGlobalShortcutEnabled = useCallback(
    (id: ZanGlobalShortcutId, enabled: boolean) => {
      setData((prev) => {
        const cur = new Set<ZanGlobalShortcutId>(
          Array.isArray(prev.disabledGlobalShortcuts) ? prev.disabledGlobalShortcuts : [],
        );
        if (enabled) cur.delete(id);
        else cur.add(id);
        return { ...prev, disabledGlobalShortcuts: Array.from(cur) };
      });
    },
    [setData],
  );

  useEffect(() => {
    if (!hasGlobalShortcutsHost || typeof bridge.setDisabledGlobalShortcuts !== "function") return;
    void bridge.setDisabledGlobalShortcuts(disabledGlobalShortcuts).catch(() => {});
  }, [hasGlobalShortcutsHost, bridge, disabledGlobalShortcuts]);

  const setShortcutBinding = useCallback(
    (id: ZanShortcutId, binding: ZanShortcutBinding) => {
      setData((prev) => ({
        ...prev,
        shortcuts: { ...(prev.shortcuts || {}), [id]: binding },
      }));
    },
    [setData],
  );

  const resetShortcuts = useCallback(() => {
    setData((prev) => {
      const next = { ...prev };
      delete next.shortcuts;
      delete next.disabledGlobalShortcuts;
      return next;
    });
  }, [setData]);

  const activeHost = activeTab ? shellUrlParts(activeTab.url).host : "";
  const activeZoom =
    hasTabMetaHost && typeof activeTab?.zoomPercent === "number"
      ? activeTab.zoomPercent
      : activeHost
        ? data.pageZoomByHost[activeHost] ?? 100
        : 100;

  const adjustZoom = useCallback(
    (delta: number | "reset") => {
      if (hasTabMetaHost && activeTab && typeof bridge.setTabZoom === "function") {
        const next = delta === "reset" ? 100 : Math.max(50, Math.min(200, activeZoom + delta));
        void bridge.setTabZoom(activeTab.id, next).catch(() => {});
        return;
      }
      const host = activeTab ? shellUrlParts(activeTab.url).host : "";
      if (!host) return;
      setData((prev) => {
        const cur = prev.pageZoomByHost[host] ?? 100;
        const next = delta === "reset" ? 100 : Math.max(50, Math.min(200, cur + delta));
        return { ...prev, pageZoomByHost: { ...prev.pageZoomByHost, [host]: next } };
      });
    },
    [hasTabMetaHost, activeTab, activeZoom, bridge],
  );

  const toggleAppearance = useCallback(() => {
    setData((prev) => {
      const next = dark ? "light" : "dark";
      return { ...prev, appearanceOverride: next };
    });
  }, [dark]);

  const triggerCapture = useCallback(async () => {
    if (hasPagePrimitivesHost && activeTab && typeof bridge.captureVisibleTab === "function") {
      try {
        const res = await bridge.captureVisibleTab(activeTab.id);
        setCaptureSheet({
          open: true,
          filename: res.filename,
          path: res.path,
          width: res.width,
          height: res.height,
          format: "PNG",
          sizeLabel: formatByteSize(res.sizeBytes),
        });
      } catch (err) {
        showToast({
          kind: "info",
          title: "Could not capture page",
          subtitle: String(err).includes("restricted_url") ? "Only http(s) pages can be captured." : String(err),
        });
      }
      return;
    }
    const host = activeTab ? shellUrlParts(activeTab.url).host || "page" : "page";
    const stamp = new Date().toISOString().slice(0, 16).replace("T", "-at-").replace(":", ".");
    const filename = `${host}-${stamp}.png`;
    setCaptureSheet({
      open: true,
      filename,
      path: `~/Downloads/${filename}`,
      width: 2560,
      height: 1600,
      format: "PNG",
      sizeLabel: "1.4 MB",
    });
  }, [hasPagePrimitivesHost, activeTab, bridge, showToast]);

  const topToolbarVisible = snapshot?.window?.topToolbarVisible ?? true;

  const toggleTopToolbar = useCallback(async () => {
    if (!hasWindowControlsHost || typeof bridge.setTopToolbarVisible !== "function") return;
    try {
      await bridge.setTopToolbarVisible(!topToolbarVisible);
    } catch (err) {
      showToast({ kind: "error", title: "Could not toggle toolbar", subtitle: String(err) });
    }
  }, [hasWindowControlsHost, bridge, topToolbarVisible, showToast]);

  const openPageInfo = useCallback(async () => {
    if (!hasWindowControlsHost || !activeTab || typeof bridge.openPageInfo !== "function") return;
    setOverlay({ kind: "none" });
    try {
      const ok = await bridge.openPageInfo(activeTab.id);
      if (!ok) {
        showToast({ kind: "info", title: "Site info unavailable for this page" });
      }
    } catch (err) {
      showToast({ kind: "error", title: "Could not open site info", subtitle: String(err) });
    }
  }, [hasWindowControlsHost, activeTab, bridge, showToast]);

  const openLittleArc = useCallback(
    async (rawUrl?: string) => {
      if (!hasWindowControlsHost || typeof bridge.openLittleArc !== "function") return "";
      try {
        const target = rawUrl || (activeTab && isPeekableUrl(activeTab.url) ? activeTab.url : "");
        const winId = await bridge.openLittleArc(target);
        if (winId) {
          showToast({
            kind: "info",
            title: "Opened in Little Arc",
            actionLabel: "Move to Main",
            onAction: () => {
              if (typeof bridge.promoteWindowToMain === "function") {
                void bridge.promoteWindowToMain(winId);
              }
              setToast(null);
            },
          });
        }
        return winId;
      } catch (err) {
        showToast({ kind: "error", title: "Could not open Little Arc", subtitle: String(err) });
        return "";
      }
    },
    [hasWindowControlsHost, bridge, activeTab, showToast],
  );

  const newWindow = useCallback(
    async (profileId?: string) => {
      if (!hasWindowControlsHost || typeof bridge.newWindow !== "function") return false;
      try {
        // Pass empty string for plain New Window so the host preserves the
        // current Profile (including Incognito and Guest windows). Only pass a
        // profileId when explicitly opening a specific profile.
        return await bridge.newWindow(profileId ?? "");
      } catch (err) {
        showToast({ kind: "error", title: "Could not open new window", subtitle: String(err) });
        return false;
      }
    },
    [hasWindowControlsHost, bridge, showToast],
  );

  const moveTabToWindow = useCallback(
    async (tabId: number, targetWindowId: string) => {
      if (!hasWindowControlsHost || typeof bridge.moveTabToWindow !== "function") return false;
      try {
        const ok = await bridge.moveTabToWindow(tabId, targetWindowId);
        if (ok) await refreshWindows();
        return ok;
      } catch (err) {
        showToast({ kind: "error", title: "Could not move tab", subtitle: String(err) });
        return false;
      }
    },
    [hasWindowControlsHost, bridge, refreshWindows, showToast],
  );

  const detachTabToNewWindow = useCallback(
    async (tabId: number) => {
      if (!hasTabTearOffHost || typeof bridge.detachTabToNewWindow !== "function") return "";
      try {
        const winId = await bridge.detachTabToNewWindow(tabId);
        if (winId) {
          await refreshWindows();
          showToast({ kind: "info", title: "Moved to new window" });
        } else {
          showToast({ kind: "info", title: "Can't detach the only tab in this window" });
        }
        return winId;
      } catch (err) {
        showToast({ kind: "error", title: "Could not open tab in new window", subtitle: String(err) });
        return "";
      }
    },
    [hasTabTearOffHost, bridge, refreshWindows, showToast],
  );

  const setSidebarWidth = useCallback(
    async (nextWidth: number) => {
      const clamped = Math.max(180, Math.min(420, Math.round(nextWidth)));
      setData((prev) => ({ ...prev, sidebarWidth: clamped }));
      if (!hasSidebarControlsHost || typeof bridge.setSidebarWidth !== "function") return clamped;
      try {
        return await bridge.setSidebarWidth(clamped);
      } catch {
        return clamped;
      }
    },
    [hasSidebarControlsHost, bridge, setData],
  );

  const setSidebarExpandOnHover = useCallback(
    async (enabled: boolean) => {
      if (!hasSidebarControlsHost || typeof bridge.setSidebarExpandOnHover !== "function") return enabled;
      try {
        return await bridge.setSidebarExpandOnHover(enabled);
      } catch {
        return enabled;
      }
    },
    [hasSidebarControlsHost, bridge],
  );

  const swapSplitPanes = useCallback(
    async (id?: number) => {
      if (!hasSplitControlsHost || typeof bridge.swapSplitPanes !== "function") {
        setPanesSwapped((v) => !v);
        return true;
      }
      try {
        return await bridge.swapSplitPanes(id);
      } catch (err) {
        showToast({ kind: "error", title: "Could not swap split panes", subtitle: String(err) });
        return false;
      }
    },
    [hasSplitControlsHost, bridge, showToast],
  );

  const setHostSplitRatio = useCallback(
    async (ratio: number, id?: number) => {
      const clamped = Math.max(0.2, Math.min(0.8, ratio));
      setSplitRatio(clamped);
      if (!hasSplitControlsHost || typeof bridge.setSplitRatio !== "function") return clamped;
      try {
        return await bridge.setSplitRatio(clamped, id);
      } catch {
        return clamped;
      }
    },
    [hasSplitControlsHost, bridge],
  );

  const installPwa = useCallback(async () => {
    if (!hasPwaInstallHost || typeof bridge.installPwa !== "function") return false;
    setOverlay({ kind: "none" });
    try {
      return await bridge.installPwa();
    } catch (err) {
      showToast({ kind: "error", title: "Could not install app", subtitle: String(err) });
      return false;
    }
  }, [hasPwaInstallHost, bridge, showToast]);

  const setAutoPipMode = useCallback(
    async (mode: ZanAutoPipMode) => {
      if (!hasPipControlsHost || typeof bridge.setAutoPipMode !== "function") return false;
      try {
        return await bridge.setAutoPipMode(mode);
      } catch (err) {
        showToast({ kind: "error", title: "Could not update Auto Picture-in-Picture", subtitle: String(err) });
        return false;
      }
    },
    [hasPipControlsHost, bridge, showToast],
  );

  // Single source of truth for /update-status.json (shared by UpdateBanner, Settings, Cmd+K).
  useEffect(() => {
    if (surface !== "shell" && overlay.kind !== "settings") return;
    let cancelled = false;
    const poll = async () => {
      const next = await fetchUpdateStatus();
      if (!cancelled && next) setUpdateStatus(next);
    };
    void poll();
    if (surface !== "shell") {
      return () => {
        cancelled = true;
      };
    }
    const id = window.setInterval(poll, 60_000);
    return () => {
      cancelled = true;
      window.clearInterval(id);
    };
  }, [surface, overlay.kind]);

  // === Today Auto-Archive (default 12h idle) + 30-day Recently Cleaned ===
  const autoArchiveHours = normalizeAutoArchiveHours(data.autoArchiveHours);
  const tabLastActiveByIdRef = useRef<Record<number, number> | null>(null);
  if (tabLastActiveByIdRef.current === null) {
    tabLastActiveByIdRef.current = loadSessionTabActivityById();
  }
  const hasHydratedTabActivityRef = useRef<boolean>(false);
  const lastActiveTabIdRef = useRef<number | null>(null);
  const tabsRef = useRef<ShellTab[]>(tabs);
  tabsRef.current = tabs;
  const dataRef = useRef<PersistedShellData>(data);
  dataRef.current = data;
  const tabLastActiveByUrlRef = useRef<Record<string, number> | null>(null);
  if (tabLastActiveByUrlRef.current === null) {
    tabLastActiveByUrlRef.current = loadTabActivityMap();
  }
  const closeTabRef = useRef(closeTab);
  closeTabRef.current = closeTab;

  const setAutoArchiveHours = useCallback(
    (hours: AutoArchiveHours) => {
      setData((prev) => ({ ...prev, autoArchiveHours: normalizeAutoArchiveHours(hours) }));
    },
    [setData],
  );

  // Track last-active timestamp for open tabs (stored in dedicated TAB_ACTIVITY_STORAGE_KEY
  // + per-tab sessionStorage so cold-start restarts & reloadShell() both preserve idle timestamps).
  useEffect(() => {
    if (surface !== "shell" || tabs.length === 0) return;
    const now = Date.now();
    // P0-1 fix: Even when a single-batch cold start finishes restore synchronously in the earlier
    // useEffect, the very first non-empty tabs hydration MUST inherit persisted URL timestamps.
    const isColdStartHydration = !hasHydratedTabActivityRef.current || restoreActiveRef.current;
    const res = reconcileTabActivity(
      tabs,
      lastActiveTabIdRef.current,
      tabLastActiveByIdRef.current || {},
      tabLastActiveByUrlRef.current || {},
      now,
      isColdStartHydration,
    );
    hasHydratedTabActivityRef.current = true;
    tabLastActiveByIdRef.current = res.nextById;
    lastActiveTabIdRef.current = res.nextActiveTabId;
    saveSessionTabActivityById(res.nextById);
    if (res.hasUrlUpdate) {
      const merged = compactTabActivityMap({
        ...(tabLastActiveByUrlRef.current || {}),
        ...res.urlUpdates,
      });
      tabLastActiveByUrlRef.current = merged;
      saveTabActivityMap(res.urlUpdates);
    }
  }, [surface, tabs]);

  // Periodically sweep idle Today tabs older than autoArchiveHours (skips audio, PiP, pinned, favorite, folder, split, active).
  useEffect(() => {
    if (surface !== "shell" || autoArchiveHours <= 0) return;
    let cancelled = false;
    const sweepIdle = async () => {
      if (cancelled || restoreActiveRef.current) return;
      const now = Date.now();
      // Keep the currently active tab's timestamp fresh right before evaluating idle candidates.
      const currentActive = tabsRef.current.find((t) => t.active);
      if (currentActive && tabLastActiveByIdRef.current) {
        tabLastActiveByIdRef.current[currentActive.id] = now;
      }
      const candidates = selectAutoArchiveCandidates(
        tabsRef.current,
        tabLastActiveByIdRef.current || {},
        tabLastActiveByUrlRef.current || {},
        now,
        autoArchiveHours,
      );
      if (candidates.length === 0) return;
      const saved: Array<{ id: number; archivedId: string | null; title: string; url: string; spaceId: string }> = [];
      for (const tab of candidates) {
        if (cancelled) return;
        // Re-verify live tab state before each async close in case the user activated it or started media/PiP mid-sweep.
        const live = tabsRef.current.find((t) => t.id === tab.id);
        if (!live || isTabProtectedFromArchive(live) || tabsRef.current.length <= 1) continue;
        try {
          const archivedId = await closeTabRef.current(live.id, "archived");
          saved.push({ id: live.id, archivedId, title: live.title, url: live.url, spaceId: live.spaceId });
        } catch {
          // continue sweeping remaining idle tabs
        }
      }
      if (!cancelled && saved.length > 0) {
        showToast({
          kind: "info",
          title: `Auto-archived ${saved.length} idle Today ${saved.length === 1 ? "tab" : "tabs"}`,
          subtitle: "Kept in Library → Archived for 30 days",
          actionLabel: "Undo",
          onAction: () => {
            const restoreNow = Date.now();
            const restoredIds = new Set(saved.map((s) => s.archivedId).filter((x): x is string => Boolean(x)));
            const updates: Record<string, number> = {};
            for (const item of saved) {
              updates[item.url] = restoreNow;
              queueTabPlacement(item.url, { spaceId: item.spaceId, folderId: "" });
              void bridge.createTab(item.url);
            }
            tabLastActiveByUrlRef.current = compactTabActivityMap({
              ...(tabLastActiveByUrlRef.current || {}),
              ...updates,
            });
            saveTabActivityMap(updates);
            if (restoredIds.size > 0) {
              setData((prev) => ({
                ...prev,
                archivedTabs: prev.archivedTabs.filter((a) => !restoredIds.has(a.id)),
              }));
            }
            setToast(null);
          },
        });
      }
    };
    const initialTimer = window.setTimeout(() => void sweepIdle(), 10_000);
    const intervalId = window.setInterval(() => void sweepIdle(), 5 * 60_000);
    return () => {
      cancelled = true;
      window.clearTimeout(initialTimer);
      window.clearInterval(intervalId);
    };
  }, [surface, autoArchiveHours, restoreSettledSeq, bridge, showToast, queueTabPlacement]);

  // === Arc Migration Importer ===
  const importArcSidebar = useCallback(
    async (preview: ArcImportPreview, options?: { includeUnpinned?: boolean }): Promise<ArcMergeResult> => {
      // Every Space, Folder, Favorite, and Pinned/Folder tab is persisted directly into Zan's sidebar
      // (`savedPins` + `folders` + `spaces` + `favorites`) on both native Chromium and mock hosts.
      // Native Chromium bookmarks are never mutated via `toggleBookmark()` (which deletes existing URLs).
      const merged = mergeArcImportIntoShellData(dataRef.current, preview, {
        ...options,
        skipBookmarks: hasBrowserDataHost,
      });
      setData(merged.nextData);

      showToast({
        kind: "success",
        title: `Imported from Arc: ${merged.spacesAdded} spaces, ${merged.favoritesAdded} favorites`,
        subtitle: `${merged.foldersAdded} folders · ${merged.savedPinsAdded} pinned & folder tabs`,
      });
      return merged;
    },
    [setData, hasBrowserDataHost, showToast],
  );

  const checkForUpdates = useCallback(async () => {
    setCheckingUpdates(true);
    try {
      const next = await fetchUpdateStatus();
      const effective = next ?? updateStatusRef.current;
      if (next) setUpdateStatus(next);
      const summary = describeUpdateStatus(effective, hostInfo?.chromiumVersion);
      showToast({
        kind: summary.tone === "ready" ? "success" : summary.tone === "warn" ? "warning" : "info",
        title: summary.title,
        subtitle: summary.detail,
      });
      return effective;
    } finally {
      setCheckingUpdates(false);
    }
  }, [hostInfo?.chromiumVersion, showToast]);

  const toggleTabPictureInPicture = useCallback(
    async (tabId?: number) => {
      if (!hasPipControlsHost || typeof bridge.toggleTabPictureInPicture !== "function") return false;
      try {
        return await bridge.toggleTabPictureInPicture(tabId);
      } catch (err) {
        showToast({ kind: "error", title: "Could not toggle Picture-in-Picture", subtitle: String(err) });
        return false;
      }
    },
    [hasPipControlsHost, bridge, showToast],
  );

  // Sync active tab's real Chromium TLS security state (2E); clear immediately on tab/URL switch.
  useEffect(() => {
    setSiteSecurityEntry(null);
    if (!hasWindowControlsHost || !activeTab || typeof bridge.getSiteSecurityInfo !== "function") {
      return;
    }
    const targetTabId = activeTab.id;
    const targetUrl = activeTab.url;
    const seq = ++securitySeqRef.current;
    void bridge
      .getSiteSecurityInfo(targetTabId)
      .then((info) => {
        if (securitySeqRef.current === seq && info && info.url === targetUrl) {
          setSiteSecurityEntry({ tabId: targetTabId, url: targetUrl, info });
        }
      })
      .catch(() => {
        if (securitySeqRef.current === seq) setSiteSecurityEntry(null);
      });
  }, [hasWindowControlsHost, activeTab?.id, activeTab?.url, activeTab?.loading, bridge]);

  // Unified Action Dispatcher (used by Command Palette, Menus, Keyboard Shortcuts)
  const runAction = useCallback(
    async (actionId: string) => {
      // When running inside a dedicated floating Cmd+K overlay WebView (?surface=overlay),
      // forward sidebar/shell-state commands to the main sidebar WebView over the cross-surface bus.
      if (surface === "overlay" && OVERLAY_FORWARDED_ACTIONS.has(actionId)) {
        dispatchShellSurfaceCommand({
          type: "runAction",
          actionId,
          targetWindowId: overlayTargetWindowIdRef.current || hostWindowIdRef.current || undefined,
        });
        setOverlay({ kind: "none" });
        return;
      }
      // Guard preview-only features that have no Chromium host backing yet.
      // Peek is gated by the host "peek" capability instead of the host kind.
      if (actionId === "toggle_peek" && !hasPeekHost) {
        setOverlay({ kind: "none" });
        return;
      }
      if (
        bridge.isNativeHost &&
        !hasPagePrimitivesHost &&
        (actionId === "capture_screenshot" || actionId === "toggle_reader_mode")
      ) {
        setOverlay({ kind: "none" });
        return;
      }
      if (bridge.isNativeHost && actionId === "toggle_boosts" && !hasScopedBoostHost) {
        setOverlay({ kind: "none" });
        return;
      }
      if (bridge.isNativeHost && actionId === "toggle_bookmarks_bar") {
        setOverlay({ kind: "none" });
        return;
      }
      if (
        !hasWindowControlsHost &&
        (actionId === "toggle_top_toolbar" || actionId === "open_little_arc" || actionId === "new_window")
      ) {
        setOverlay({ kind: "none" });
        return;
      }
      if (
        !hasNativePagesHost &&
        (actionId === "open_downloads" || actionId === "open_bookmarks" || actionId === "open_history")
      ) {
        setOverlay({ kind: "none" });
        return;
      }
      setOverlay({ kind: "none" });
      switch (actionId) {
        case "new_tab":
          await createTab();
          break;
        case "close_tab":
          if (activeTab) await closeTab(activeTab.id);
          break;
        case "toggle_split_view":
          await toggleSplit();
          break;
        case "swap_split_panes":
          await swapSplitPanes();
          break;
        case "reset_split_ratio":
          await setHostSplitRatio(0.5);
          break;
        case "install_pwa":
          await installPwa();
          break;
        case "check_for_updates":
          await checkForUpdates();
          break;
        case "toggle_pip":
          if (activeTab) await toggleTabPictureInPicture(activeTab.id);
          break;
        case "toggle_peek":
          if (peekUrl) {
            await closePeek();
          } else if (activeTab && isPeekableUrl(activeTab.url)) {
            await openPeek(activeTab.url);
          } else if (!bridge.isNativeHost) {
            // Standalone preview on a blank tab: show the demo article in Peek.
            await openPeek("https://drafts.csswg.org/css-grid-3/");
          } else {
            showToast({ kind: "info", title: "Nothing to preview", subtitle: describePeekError("peek_url_not_allowed") });
          }
          break;
        case "pin_tab":
          if (activeTab) await setTabPinned(activeTab.id, !activeTab.pinned);
          break;
        case "favorite_tab":
          if (activeTab) await toggleFavoriteTab(activeTab);
          break;
        case "copy_url":
          await copyCleanUrl();
          break;
        case "space_theme":
          if (activeSpace) setOverlay({ kind: "spaceTheme", spaceId: activeSpace.id });
          break;
        case "new_space":
          startCreateSpace();
          break;
        case "new_folder": {
          const folder = createFolder();
          showToast({ kind: "info", title: `Created folder "${folder.name}"` });
          break;
        }
        case "library":
          setSidebarMode("library");
          break;
        case "today_clear":
          await clearTodayTabs();
          break;
        case "toggle_boosts": {
          const exactHost = activeTab ? exactWebHostname(activeTab.url) : "";
          if (bridge.isNativeHost && !exactHost) {
            showToast({ kind: "info", title: "Boosts unavailable on this page", subtitle: "Only http(s) pages can be boosted." });
            break;
          }
          setOverlay({ kind: "boosts", host: exactHost || "notes.example.com" });
          break;
        }
        case "toggle_reader_mode":
          await toggleReaderMode();
          break;
        case "toggle_bookmark":
          await toggleBookmarkActive();
          break;
        case "toggle_top_toolbar":
          await toggleTopToolbar();
          break;
        case "open_little_arc":
          await openLittleArc();
          break;
        case "new_window":
          await newWindow();
          break;
        case "duplicate_tab":
          await duplicateTab();
          break;
        case "discard_tab":
          if (activeTab) await discardTab(activeTab.id);
          break;
        case "toggle_bookmarks_bar":
          setData((prev) => ({ ...prev, bookmarksBarVisible: !prev.bookmarksBarVisible }));
          break;
        case "reopen_tab":
          await reopenClosedTab();
          break;
        case "search_all_tabs":
          openCmdK({ intent: "command", scope: "tabs", initialQuery: "" });
          break;
        case "toggle_sidebar":
          await setSidebarCollapsed(!(snapshot?.sidebar.collapsed ?? false));
          break;
        case "find":
          await executeCommand("find");
          break;
        case "toggle_devtools":
          await executeCommand("toggleDevTools");
          break;
        case "open_extensions":
          await openExtensionsPage();
          break;
        case "open_settings":
          await executeCommand("openSettings");
          break;
        case "open_zan_settings":
          openSettings("general");
          break;
        case "import_from_arc":
          openSettings("import");
          break;
        case "open_downloads":
          await executeCommand("openDownloads");
          break;
        case "open_bookmarks":
          await executeCommand("openBookmarks");
          break;
        case "open_history":
          await executeCommand("openHistory");
          break;
        case "toggle_dark_chrome":
          toggleAppearance();
          break;
        case "reload":
          await executeCommand("reload");
          break;
        case "back":
          await executeCommand("back");
          break;
        case "forward":
          await executeCommand("forward");
          break;
        case "shortcuts":
          setOverlay({ kind: "shortcuts" });
          break;
        case "capture_screenshot":
          await triggerCapture();
          break;
        case "reload_shell":
          await reloadShell();
          break;
      }
    },
    [
      activeTab,
      activeSpace,
      peekUrl,
      snapshot?.sidebar.collapsed,
      createTab,
      closeTab,
      toggleSplit,
      setTabPinned,
      toggleFavoriteTab,
      copyCleanUrl,
      startCreateSpace,
      createFolder,
      showToast,
      clearTodayTabs,
      toggleReaderMode,
      toggleBookmarkActive,
      reopenClosedTab,
      setSidebarCollapsed,
      executeCommand,
      toggleAppearance,
      triggerCapture,
      reloadShell,
      openCmdK,
      openSettings,
      openExtensionsPage,
      surface,
      bridge.isNativeHost,
      hasPeekHost,
      hasPagePrimitivesHost,
      hasScopedBoostHost,
      hasWindowControlsHost,
    hasSplitControlsHost,
    hasSidebarControlsHost,
    hasGlobalShortcutsHost,
    hasTabTearOffHost,
    hasPwaInstallHost,
    hasPipControlsHost,
    pwaInstallable,
    autoPipMode,
    sidebarExpandOnHover,
    disabledGlobalShortcuts,
    setGlobalShortcutEnabled,
    detachTabToNewWindow,
    setSidebarWidth,
    setSidebarExpandOnHover,
    swapSplitPanes,
    setHostSplitRatio,
    installPwa,
    updateStatus,
    checkingUpdates,
    checkForUpdates,
    autoArchiveHours,
    setAutoArchiveHours,
    importArcSidebar,
    setAutoPipMode,
    toggleTabPictureInPicture,
      hasNativePagesHost,
      openPeek,
      closePeek,
      toggleTopToolbar,
      openLittleArc,
      newWindow,
      duplicateTab,
      discardTab,
      swapSplitPanes,
      setHostSplitRatio,
      installPwa,
      checkForUpdates,
      toggleTabPictureInPicture,
    ],
  );

  // Receive forwarded commands from a dedicated floating Cmd+K overlay WebView (?surface=overlay)
  const runActionRef = useRef(runAction);
  runActionRef.current = runAction;
  const selectSpaceRef = useRef(selectSpace);
  selectSpaceRef.current = selectSpace;
  const handledCmdIdsRef = useRef<Set<string>>(new Set());

  useEffect(() => {
    if (surface !== "shell" || typeof window === "undefined") return;
    const handleCommand = (cmd: ShellSurfaceCommand | null) => {
      if (!cmd || !cmd.id || handledCmdIdsRef.current.has(cmd.id)) return;
      // Execute strictly in the targeted window so multi-window shells never duplicate destructive commands.
      if (!cmd.targetWindowId || cmd.targetWindowId !== windowId) return;
      handledCmdIdsRef.current.add(cmd.id);
      if (handledCmdIdsRef.current.size > 64) {
        handledCmdIdsRef.current = new Set([...handledCmdIdsRef.current].slice(-32));
      }
      if (cmd.type === "selectSpace") {
        selectSpaceRef.current(cmd.spaceId);
      } else if (cmd.type === "runAction") {
        void runActionRef.current(cmd.actionId);
      }
    };

    let ch: BroadcastChannel | null = null;
    try {
      if (typeof BroadcastChannel === "function") {
        ch = new BroadcastChannel(CMD_BUS_CHANNEL);
        ch.onmessage = (ev) => handleCommand(ev.data as ShellSurfaceCommand);
      }
    } catch {
      ch = null;
    }

    const onStorage = (e: StorageEvent) => {
      if (e.key !== CMD_BUS_STORAGE_KEY || !e.newValue) return;
      try {
        handleCommand(JSON.parse(e.newValue) as ShellSurfaceCommand);
      } catch {
        // ignore malformed payload
      }
    };
    window.addEventListener("storage", onStorage);
    return () => {
      window.removeEventListener("storage", onStorage);
      ch?.close();
    };
  }, [surface, windowId]);

  const effectiveBookmarks = hasBrowserDataHost ? nativeBookmarks : data.bookmarks;
  const effectiveHistory = hasBrowserDataHost ? nativeHistory : data.history;
  const effectiveDownloads = hasBrowserDataHost ? nativeDownloads : data.downloads;
  // Merge native TabRestore closed rows with persisted 30-day auto-archived Today tabs (deduped).
  const effectiveArchivedTabs = useMemo(
    () =>
      hasBrowserDataHost
        ? mergeArchivedTabLists(nativeClosedTabs, pruneArchivedTabs(data.archivedTabs, Date.now()))
        : pruneArchivedTabs(data.archivedTabs, Date.now()),
    [hasBrowserDataHost, nativeClosedTabs, data.archivedTabs],
  );

  const siteSecurity: ZanSiteSecurityInfo | null =
    siteSecurityEntry &&
    activeTab &&
    siteSecurityEntry.tabId === activeTab.id &&
    siteSecurityEntry.url === activeTab.url &&
    siteSecurityEntry.info.url === activeTab.url
      ? siteSecurityEntry.info
      : null;

  const isBookmarked = Boolean(activeTab && effectiveBookmarks.some((b) => b.url === activeTab.url));
  const activeBoostHost = activeTab ? exactWebHostname(activeTab.url) : "";
  const activeBoost = data.boosts.find((b) => b.host.toLowerCase() === activeBoostHost && b.enabled) || null;
  const otherWindows = useMemo(
    () => windowsList.filter((w) => !w.current && w.type === "normal"),
    [windowsList],
  );

  return {
    bridge,
    isNativeHost: bridge.isNativeHost,
    surface,
    hasOverlayHost,
    hasProfileHost,
    hasPeekHost,
    hasExtensionsHost,
    hasTabMetaHost,
    hasBrowserDataHost,
    hasDownloadControlsHost,
    hasPopupBlockerHost,
    hasNavHistoryHost,
    hasNativePagesHost,
    hasPagePrimitivesHost,
    hasScopedBoostHost,
    hasWindowControlsHost,
    hasSplitControlsHost,
    hasSidebarControlsHost,
    hasGlobalShortcutsHost,
    hasTabTearOffHost,
    hasPwaInstallHost,
    hasPipControlsHost,
    pwaInstallable,
    autoPipMode,
    sidebarExpandOnHover,
    disabledGlobalShortcuts,
    setGlobalShortcutEnabled,
    detachTabToNewWindow,
    setSidebarWidth,
    setSidebarExpandOnHover,
    swapSplitPanes,
    setHostSplitRatio,
    installPwa,
    updateStatus,
    checkingUpdates,
    checkForUpdates,
    autoArchiveHours,
    setAutoArchiveHours,
    importArcSidebar,
    setAutoPipMode,
    toggleTabPictureInPicture,
    extensions,
    refreshExtensions,
    openExtensionsPanel,
    openExtensionsPage,
    triggerExtension,
    setExtensionPinned,
    profiles,
    activeProfile,
    createProfile,
    switchProfile,
    refreshProfiles,
    effectiveBookmarks,
    effectiveHistory,
    effectiveDownloads,
    effectiveArchivedTabs,
    searchHostHistory,
    refreshNativeBookmarks,
    refreshNativeDownloads,
    refreshNativeClosedTabs,
    openDownload,
    showDownloadInFolder,
    cancelDownload,
    pauseDownload,
    resumeDownload,
    listBlockedPopups,
    allowBlockedPopup,
    listNavHistory,
    goToNavIndex,
    siteSecurity,
    topToolbarVisible,
    toggleTopToolbar,
    openPageInfo,
    openLittleArc,
    newWindow,
    otherWindows,
    refreshWindows,
    moveTabToWindow,
    duplicateTab,
    discardTab,
    hostInfo,
    hostError,
    snapshot,
    data,
    setData,
    shortcuts,
    setShortcutBinding,
    resetShortcuts,
    tabs,
    activeTab,
    activeSpace,
    effectiveTheme,
    dark,
    miniPlayer,
    splitTabs,
    pageLayout,
    primarySurface,
    sidebarMode,
    setSidebarMode,
    librarySection,
    setLibrarySection,
    overlay,
    setOverlay,
    openCmdK,
    openSettings,
    closeCmdK,
    themePreview,
    setThemePreview,
    draftSpaceTheme,
    setDraftSpaceTheme,
    toast,
    setToast,
    toastHovered,
    setToastHovered,
    showToast,
    captureSheet,
    setCaptureSheet,
    peekUrl,
    setPeekUrl,
    peekState: snapshot?.peek ?? null,
    openPeek,
    closePeek,
    promotePeekToTab,
    openPeekInSplit,
    splitRatio,
    setSplitRatio,
    panesSwapped,
    setPanesSwapped,
    setMiniPlayerDismissed,
    setMiniPlayerPlaying,
    isBookmarked,
    activeHost,
    activeBoost,
    activeZoom,
    // Actions
    activateTab,
    createTab,
    closeTab,
    navigate,
    openExactUrl,
    setTabPinned,
    toggleSplit,
    executeCommand,
    setSidebarCollapsed,
    reloadShell,
    selectFavorite,
    toggleFavoriteTab,
    removeFavorite,
    openSavedPin,
    removeSavedPin,
    createFolder,
    toggleFolder,
    updateFolder,
    deleteFolder,
    moveTabToContainer,
    moveTabToSpace,
    clearTodayTabs,
    selectSpace,
    startCreateSpace,
    finishCreateSpace,
    cancelCreateSpace,
    updateSpace,
    deleteSpace,
    saveBoost,
    toggleBookmarkActive,
    toggleTabMute,
    toggleReaderMode,
    copyCleanUrl,
    reopenClosedTab,
    clearArchivedTabs,
    adjustZoom,
    toggleAppearance,
    triggerCapture,
    runAction,
  };
}

export type ZanShellStore = ReturnType<typeof useZanShell>;
