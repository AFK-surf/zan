import { createSpaceDefaultTheme, shellUrlParts } from "./theme";
import type {
  BookmarkItem,
  FavoriteItem,
  FolderItem,
  PersistedShellData,
  SpaceItem,
  SpaceTheme,
} from "./types";

export interface ArcParsedTab {
  title: string;
  url: string;
  folderName?: string;
}

export interface ArcParsedFolder {
  name: string;
  tabs: ArcParsedTab[];
}

export interface ArcParsedSpace {
  name: string;
  accentHex?: string;
  folders: ArcParsedFolder[];
  pinnedTabs: ArcParsedTab[];
  unpinnedTabs: ArcParsedTab[];
}

export interface ArcImportPreview {
  spaces: ArcParsedSpace[];
  favorites: ArcParsedTab[];
  totalFolders: number;
  totalPinnedTabs: number;
  totalUnpinnedTabs: number;
}

export interface ArcMergeResult {
  nextData: PersistedShellData;
  addedBookmarks: BookmarkItem[];
  spacesAdded: number;
  foldersAdded: number;
  favoritesAdded: number;
  bookmarksAdded: number;
  skippedDuplicates: number;
}

interface RawArcItem {
  id?: string;
  parentID?: string | null;
  title?: string | null;
  childrenIds?: string[];
  data?: {
    tab?: {
      savedURL?: string;
      savedTitle?: string;
      url?: string;
      title?: string;
    };
    list?: Record<string, unknown>;
  };
}

interface RawArcSpace {
  id?: string;
  title?: string;
  containerIDs?: unknown[];
  newContainerIDs?: unknown[];
  customInfo?: {
    windowTheme?: {
      background?: {
        single?: {
          _0?: {
            style?: {
              color?: {
                _0?: {
                  blendedSingleColor?: { red?: number; green?: number; blue?: number };
                };
              };
            };
          };
        };
      };
    };
  };
}

function isRecord(v: unknown): v is Record<string, unknown> {
  return Boolean(v) && typeof v === "object" && !Array.isArray(v);
}

/**
 * Arc serializes `spaces` and `items` as alternating `[id, object, id, object, ...]`
 * arrays (or occasionally plain maps). Normalize both into a map of id -> entry.
 */
function parseAlternatingPairs<T>(raw: unknown): Array<[string, T]> {
  const out: Array<[string, T]> = [];
  if (Array.isArray(raw)) {
    for (let i = 0; i + 1 < raw.length; i += 2) {
      const id = raw[i];
      const val = raw[i + 1];
      if (typeof id === "string" && isRecord(val)) {
        out.push([id, val as T]);
      }
    }
    return out;
  }
  if (isRecord(raw)) {
    for (const [id, val] of Object.entries(raw)) {
      if (isRecord(val)) {
        out.push([id, val as T]);
      }
    }
  }
  return out;
}

function isImportableUrl(url: string): boolean {
  return /^https?:\/\//i.test(url.trim());
}

function normalizeUrlKey(url: string): string {
  return url.trim().replace(/\/+$/, "").toLowerCase();
}

function rgbFloatToHex(r?: number, g?: number, b?: number): string | undefined {
  if (
    typeof r !== "number" ||
    typeof g !== "number" ||
    typeof b !== "number" ||
    !Number.isFinite(r) ||
    !Number.isFinite(g) ||
    !Number.isFinite(b)
  ) {
    return undefined;
  }
  const toByte = (v: number) => Math.max(0, Math.min(255, Math.round(v <= 1 ? v * 255 : v)));
  const hex = (n: number) => n.toString(16).padStart(2, "0").toUpperCase();
  return `#${hex(toByte(r))}${hex(toByte(g))}${hex(toByte(b))}`;
}

function extractSpaceContainers(space: RawArcSpace): { pinnedId?: string; unpinnedId?: string } {
  let pinnedId: string | undefined;
  let unpinnedId: string | undefined;

  const scan = (arr: unknown[] | undefined) => {
    if (!Array.isArray(arr)) return;
    for (let i = 0; i + 1 < arr.length; i += 2) {
      const tag = arr[i];
      const cid = arr[i + 1];
      if (typeof cid !== "string" || !cid) continue;
      if (tag === "pinned" || (isRecord(tag) && "pinned" in tag)) {
        if (!pinnedId) pinnedId = cid;
      } else if (tag === "unpinned" || (isRecord(tag) && "unpinned" in tag)) {
        if (!unpinnedId) unpinnedId = cid;
      }
    }
  };

  // Prefer newer `newContainerIDs`, fall back to legacy `containerIDs`.
  scan(space.newContainerIDs);
  scan(space.containerIDs);
  return { pinnedId, unpinnedId };
}

function extractTopAppsContainerIds(raw: unknown): Set<string> {
  const ids = new Set<string>();
  if (!Array.isArray(raw)) return ids;
  for (let i = 0; i < raw.length; i++) {
    const entry = raw[i];
    if (typeof entry === "string" && entry.length >= 8 && entry !== "default") {
      // Arc encodes either ["default", "<uuid>"] or [{ custom: ... }, "<uuid>"]
      ids.add(entry);
    }
  }
  return ids;
}

function extractTabFromItem(item: RawArcItem, folderName?: string): ArcParsedTab | null {
  const tab = item.data?.tab;
  if (!tab) return null;
  const rawUrl = (tab.savedURL || tab.url || "").trim();
  if (!isImportableUrl(rawUrl)) return null;
  const title = (item.title || tab.savedTitle || tab.title || shellUrlParts(rawUrl).host || rawUrl).trim();
  return folderName ? { title, url: rawUrl, folderName } : { title, url: rawUrl };
}

/**
 * Parses an Arc `StorableSidebar.json` string into a clean, inspectable preview
 * of Spaces, Favorites, Folders, and Pinned/Unpinned tabs.
 */
export function parseArcSidebarJson(rawText: string): ArcImportPreview {
  let root: unknown;
  try {
    root = JSON.parse(rawText);
  } catch {
    throw new Error("Invalid JSON. Please provide Arc's StorableSidebar.json file.");
  }
  if (!isRecord(root)) {
    throw new Error("Unexpected JSON structure: expected an Arc StorableSidebar object.");
  }

  const sidebar = isRecord(root.sidebar) ? root.sidebar : root;
  const containers = Array.isArray(sidebar.containers) ? sidebar.containers : [sidebar];

  // Pick the primary sidebar container that holds spaces / items.
  let container: Record<string, unknown> | null = null;
  for (const c of containers) {
    if (isRecord(c) && (c.spaces !== undefined || c.items !== undefined)) {
      container = c;
      if (Array.isArray(c.spaces) && c.spaces.length > 0) break;
    }
  }
  if (!container) {
    throw new Error("No Arc Spaces or items found in this file.");
  }

  const itemPairs = parseAlternatingPairs<RawArcItem>(container.items);
  const itemById = new Map<string, RawArcItem>();
  const childrenByParent = new Map<string, string[]>();
  for (const [id, item] of itemPairs) {
    itemById.set(id, item);
    if (typeof item.parentID === "string" && item.parentID) {
      const list = childrenByParent.get(item.parentID) || [];
      list.push(id);
      childrenByParent.set(item.parentID, list);
    }
  }

  const getChildIds = (parentId: string): string[] => {
    const parent = itemById.get(parentId);
    if (parent && Array.isArray(parent.childrenIds) && parent.childrenIds.length > 0) {
      return parent.childrenIds;
    }
    return childrenByParent.get(parentId) || [];
  };

  // 1. Top Apps -> Favorites
  const topAppsIds = extractTopAppsContainerIds(container.topAppsContainerIDs);
  const favorites: ArcParsedTab[] = [];
  const favSeen = new Set<string>();
  const collectFavorites = (containerId: string, visited: Set<string>) => {
    if (visited.has(containerId)) return;
    visited.add(containerId);
    for (const childId of getChildIds(containerId)) {
      const item = itemById.get(childId);
      if (!item) continue;
      const tab = extractTabFromItem(item);
      if (tab) {
        const key = normalizeUrlKey(tab.url);
        if (!favSeen.has(key)) {
          favSeen.add(key);
          favorites.push(tab);
        }
      } else {
        collectFavorites(childId, visited);
      }
    }
  };
  for (const topId of topAppsIds) {
    collectFavorites(topId, new Set());
  }

  // 2. Spaces -> Folders + Pinned Tabs + Unpinned Tabs
  const spacePairs = parseAlternatingPairs<RawArcSpace>(container.spaces);
  const spaces: ArcParsedSpace[] = [];
  let totalFolders = 0;
  let totalPinnedTabs = 0;
  let totalUnpinnedTabs = 0;

  const collectFolderTabs = (folderId: string, folderName: string, visited: Set<string>): ArcParsedTab[] => {
    if (visited.has(folderId)) return [];
    visited.add(folderId);
    const out: ArcParsedTab[] = [];
    for (const cid of getChildIds(folderId)) {
      const child = itemById.get(cid);
      if (!child) continue;
      const tab = extractTabFromItem(child, folderName);
      if (tab) {
        out.push(tab);
      } else {
        const subName = (child.title || "").trim() ? `${folderName} / ${(child.title || "").trim()}` : folderName;
        out.push(...collectFolderTabs(cid, subName, visited));
      }
    }
    return out;
  };

  const collectFlatTabs = (containerId: string, visited: Set<string>): ArcParsedTab[] => {
    if (visited.has(containerId)) return [];
    visited.add(containerId);
    const out: ArcParsedTab[] = [];
    for (const cid of getChildIds(containerId)) {
      const child = itemById.get(cid);
      if (!child) continue;
      const tab = extractTabFromItem(child);
      if (tab) {
        out.push(tab);
      } else {
        out.push(...collectFlatTabs(cid, visited));
      }
    }
    return out;
  };

  spacePairs.forEach(([, rawSpace], idx) => {
    const name = (rawSpace.title || "").trim() || `Arc Space ${idx + 1}`;
    const blended = rawSpace.customInfo?.windowTheme?.background?.single?._0?.style?.color?._0?.blendedSingleColor;
    const accentHex = rgbFloatToHex(blended?.red, blended?.green, blended?.blue);
    const { pinnedId, unpinnedId } = extractSpaceContainers(rawSpace);

    const folders: ArcParsedFolder[] = [];
    const pinnedTabs: ArcParsedTab[] = [];
    if (pinnedId) {
      const visited = new Set<string>([pinnedId]);
      for (const cid of getChildIds(pinnedId)) {
        if (visited.has(cid)) continue;
        const item = itemById.get(cid);
        if (!item) continue;
        const tab = extractTabFromItem(item);
        if (tab) {
          visited.add(cid);
          pinnedTabs.push(tab);
          continue;
        }
        const folderName = (item.title || "").trim() || "Folder";
        const fTabs = collectFolderTabs(cid, folderName, visited);
        if (fTabs.length > 0 || item.data?.list !== undefined) {
          folders.push({ name: folderName, tabs: fTabs });
        }
      }
    }

    const unpinnedTabs = unpinnedId ? collectFlatTabs(unpinnedId, new Set()) : [];
    totalFolders += folders.length;
    totalPinnedTabs += pinnedTabs.length + folders.reduce((sum, f) => sum + f.tabs.length, 0);
    totalUnpinnedTabs += unpinnedTabs.length;

    spaces.push({
      name,
      accentHex,
      folders,
      pinnedTabs,
      unpinnedTabs,
    });
  });

  if (spaces.length === 0 && favorites.length === 0) {
    throw new Error("No Arc Spaces or Favorites were found in this JSON file.");
  }

  return {
    spaces,
    favorites,
    totalFolders,
    totalPinnedTabs,
    totalUnpinnedTabs,
  };
}

function buildSpaceThemeFromAccent(accentHex: string | undefined, index: number): SpaceTheme {
  const base = createSpaceDefaultTheme(index);
  if (!accentHex) return base;
  return {
    ...base,
    points: [
      { x: 0.24, y: 0.26, hex: accentHex },
      ...base.points.slice(1),
    ],
  };
}

/**
 * Idempotently merges a parsed Arc sidebar preview into Zan's PersistedShellData.
 * Re-importing the same file skips already-existing Spaces, Folders, Favorites, and Bookmarks.
 */
export function mergeArcImportIntoShellData(
  prev: PersistedShellData,
  preview: ArcImportPreview,
  options?: { includeUnpinned?: boolean; nowMs?: number },
): ArcMergeResult {
  const nowMs = options?.nowMs ?? Date.now();
  const includeUnpinned = Boolean(options?.includeUnpinned);

  const spaces: SpaceItem[] = [...prev.spaces];
  const folders: FolderItem[] = [...prev.folders];
  const favorites: FavoriteItem[] = [...prev.favorites];
  const bookmarks: BookmarkItem[] = [...prev.bookmarks];
  const tabMetaByUrl = { ...prev.tabMetaByUrl };

  const spaceByName = new Map<string, SpaceItem>();
  for (const sp of spaces) {
    spaceByName.set(sp.name.trim().toLowerCase(), sp);
  }
  const folderByKey = new Map<string, FolderItem>();
  for (const fl of folders) {
    folderByKey.set(`${fl.spaceId}::${fl.name.trim().toLowerCase()}`, fl);
  }
  const favUrlSet = new Set<string>(favorites.map((f) => normalizeUrlKey(f.url)));
  const bookmarkUrlSet = new Set<string>(bookmarks.map((b) => normalizeUrlKey(b.url)));

  let spacesAdded = 0;
  let foldersAdded = 0;
  let favoritesAdded = 0;
  let bookmarksAdded = 0;
  let skippedDuplicates = 0;
  const addedBookmarks: BookmarkItem[] = [];

  // 1. Merge Favorites (capped at 12 slots for the top grid)
  for (const fav of preview.favorites) {
    const key = normalizeUrlKey(fav.url);
    if (favUrlSet.has(key)) {
      skippedDuplicates++;
      continue;
    }
    if (favorites.length >= 12) {
      // Spill overflow favorites into Bookmarks so nothing is lost.
      if (!bookmarkUrlSet.has(key)) {
        bookmarkUrlSet.add(key);
        const bm: BookmarkItem = {
          id: `arc-bm-${nowMs}-${bookmarksAdded}`,
          title: fav.title,
          url: fav.url,
          folder: "Arc Favorites",
          createdAt: nowMs,
        };
        bookmarks.push(bm);
        addedBookmarks.push(bm);
        bookmarksAdded++;
      }
      continue;
    }
    favUrlSet.add(key);
    favorites.push({
      id: `arc-fav-${nowMs}-${favoritesAdded}`,
      title: fav.title,
      url: fav.url,
    });
    favoritesAdded++;
  }

  // 2. Merge Spaces, Folders, and Pinned (+ optional Unpinned) tabs
  preview.spaces.forEach((arcSpace, idx) => {
    const nameKey = arcSpace.name.trim().toLowerCase();
    let targetSpace = spaceByName.get(nameKey);
    if (!targetSpace) {
      const id = `arc-sp-${nowMs}-${idx}`;
      targetSpace = {
        id,
        name: arcSpace.name,
        theme: buildSpaceThemeFromAccent(arcSpace.accentHex, spaces.length),
      };
      spaces.push(targetSpace);
      spaceByName.set(nameKey, targetSpace);
      spacesAdded++;
    } else {
      skippedDuplicates++;
    }

    const spaceAccent = targetSpace.theme.points[0]?.hex || "#007AFF";

    for (const arcFolder of arcSpace.folders) {
      const fKey = `${targetSpace.id}::${arcFolder.name.trim().toLowerCase()}`;
      let targetFolder = folderByKey.get(fKey);
      if (!targetFolder) {
        targetFolder = {
          id: `arc-fl-${nowMs}-${foldersAdded}`,
          spaceId: targetSpace.id,
          name: arcFolder.name,
          color: spaceAccent,
          collapsed: false,
        };
        folders.push(targetFolder);
        folderByKey.set(fKey, targetFolder);
        foldersAdded++;
      } else {
        skippedDuplicates++;
      }

      for (const tab of arcFolder.tabs) {
        if (!tabMetaByUrl[tab.url]) {
          tabMetaByUrl[tab.url] = { spaceId: targetSpace.id, folderId: targetFolder.id };
        }
        const bKey = normalizeUrlKey(tab.url);
        if (!bookmarkUrlSet.has(bKey)) {
          bookmarkUrlSet.add(bKey);
          const bm: BookmarkItem = {
            id: `arc-bm-${nowMs}-${bookmarksAdded}`,
            title: tab.title,
            url: tab.url,
            folder: `${targetSpace.name} / ${arcFolder.name}`,
            createdAt: nowMs,
          };
          bookmarks.push(bm);
          addedBookmarks.push(bm);
          bookmarksAdded++;
        } else {
          skippedDuplicates++;
        }
      }
    }

    const directTabs = includeUnpinned
      ? [...arcSpace.pinnedTabs, ...arcSpace.unpinnedTabs]
      : arcSpace.pinnedTabs;
    for (const tab of directTabs) {
      if (!tabMetaByUrl[tab.url]) {
        tabMetaByUrl[tab.url] = { spaceId: targetSpace.id, folderId: "" };
      }
      const bKey = normalizeUrlKey(tab.url);
      if (!bookmarkUrlSet.has(bKey)) {
        bookmarkUrlSet.add(bKey);
        const bm: BookmarkItem = {
          id: `arc-bm-${nowMs}-${bookmarksAdded}`,
          title: tab.title,
          url: tab.url,
          folder: targetSpace.name,
          createdAt: nowMs,
        };
        bookmarks.push(bm);
        addedBookmarks.push(bm);
        bookmarksAdded++;
      } else {
        skippedDuplicates++;
      }
    }
  });

  return {
    nextData: {
      ...prev,
      spaces,
      folders,
      favorites,
      bookmarks,
      tabMetaByUrl,
    },
    addedBookmarks,
    spacesAdded,
    foldersAdded,
    favoritesAdded,
    bookmarksAdded,
    skippedDuplicates,
  };
}
