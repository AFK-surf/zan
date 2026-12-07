import { createSpaceDefaultTheme, shellUrlParts } from "./theme";
import type {
  BookmarkItem,
  FavoriteItem,
  FolderItem,
  PersistedShellData,
  SavedPinItem,
  SpaceItem,
  SpaceTheme,
} from "./types";

export const MAX_FAVORITES = 12;

export interface ArcParsedTab {
  id?: string;
  title: string;
  url: string;
  folderName?: string;
}

export interface ArcParsedFolder {
  arcId?: string;
  name: string;
  tabs: ArcParsedTab[];
}

export interface ArcParsedSpace {
  arcId?: string;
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
  skippedNonHttp: number;
}

export interface ArcMergeResult {
  nextData: PersistedShellData;
  spacesAdded: number;
  foldersAdded: number;
  favoritesAdded: number;
  savedPinsAdded: number;
  bookmarksAdded: number;
  skippedDuplicates: number;
  skippedNonHttp: number;
}

interface RawArcColor {
  red?: unknown;
  green?: unknown;
  blue?: unknown;
  _0?: { red?: unknown; green?: unknown; blue?: unknown };
}

interface RawArcItem {
  id?: unknown;
  parentID?: unknown;
  title?: unknown;
  childrenIds?: unknown;
  data?: {
    tab?: {
      savedURL?: unknown;
      savedTitle?: unknown;
      url?: unknown;
      title?: unknown;
    };
    list?: Record<string, unknown>;
    splitView?: Record<string, unknown>;
    itemContainer?: Record<string, unknown>;
  };
}

interface RawArcSpace {
  id?: unknown;
  title?: unknown;
  containerIDs?: unknown;
  newContainerIDs?: unknown;
  customInfo?: {
    windowTheme?: {
      background?: {
        single?: {
          _0?: {
            style?: {
              color?: {
                _0?: {
                  blendedSingleColor?: RawArcColor;
                  primaryColors?: RawArcColor[];
                  baseColors?: RawArcColor[];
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

function asNonEmptyString(v: unknown): string {
  return typeof v === "string" ? v.trim() : "";
}

/**
 * Canonicalizes an HTTP(S) URL using `new URL()` (adding canonical trailing slash on bare origins
 * and lowercasing protocol + hostname only, preserving exact case of path, query, and hash).
 */
export function canonicalizeHttpUrl(raw: unknown): string | null {
  if (typeof raw !== "string") return null;
  const trimmed = raw.trim();
  if (!/^https?:\/\//i.test(trimmed)) return null;
  try {
    const parsed = new URL(trimmed);
    if (parsed.protocol !== "http:" && parsed.protocol !== "https:") return null;
    return parsed.href;
  } catch {
    return null;
  }
}

/**
 * Case-preserving URL dedupe key: lowercases only protocol + host (via URL),
 * strips trailing slash ONLY on bare root path normalization already handled by URL.href,
 * and preserves exact case of path/query/hash (e.g. YouTube IDs & Google Docs IDs).
 */
export function canonicalUrlKey(raw: string): string {
  const canonical = canonicalizeHttpUrl(raw);
  if (canonical) return canonical;
  return raw.trim();
}

/**
 * Arc serializes `spaces` and `items` as alternating `[id, object, id, object, ...]`
 * arrays (or occasionally plain maps). Normalize both into a list of `[id, entry]`.
 */
function parseAlternatingPairs<T>(raw: unknown): Array<[string, T]> {
  const out: Array<[string, T]> = [];
  if (Array.isArray(raw)) {
    for (let i = 0; i + 1 < raw.length; i += 2) {
      const id = raw[i];
      const val = raw[i + 1];
      if (typeof id === "string" && id && isRecord(val)) {
        out.push([id, val as T]);
      }
    }
    return out;
  }
  if (isRecord(raw)) {
    for (const [id, val] of Object.entries(raw)) {
      if (id && isRecord(val)) {
        out.push([id, val as T]);
      }
    }
  }
  return out;
}

function extractColorChannels(raw: RawArcColor | undefined): { r: number; g: number; b: number } | null {
  if (!isRecord(raw)) return null;
  const src = isRecord(raw._0) ? raw._0 : raw;
  const r = src.red;
  const g = src.green;
  const b = src.blue;
  if (
    typeof r !== "number" ||
    typeof g !== "number" ||
    typeof b !== "number" ||
    !Number.isFinite(r) ||
    !Number.isFinite(g) ||
    !Number.isFinite(b)
  ) {
    return null;
  }
  return { r, g, b };
}

function rgbFloatToHex(raw: RawArcColor | undefined): string | undefined {
  const ch = extractColorChannels(raw);
  if (!ch) return undefined;
  // macOS Display P3 extended-sRGB colors can exceed [0, 1] slightly (e.g. red=1.042, blue=-0.02).
  // Treat all 3 channels within [-0.5, 2.0] as normalized float channels; otherwise 0..255 bytes.
  const isFloatSpace =
    ch.r >= -0.5 && ch.r <= 2.0 && ch.g >= -0.5 && ch.g <= 2.0 && ch.b >= -0.5 && ch.b <= 2.0;
  const toByte = (v: number) => {
    if (isFloatSpace) {
      const clamped = Math.max(0, Math.min(1, v));
      return Math.round(clamped * 255);
    }
    return Math.max(0, Math.min(255, Math.round(v)));
  };
  const hex = (n: number) => n.toString(16).padStart(2, "0").toUpperCase();
  return `#${hex(toByte(ch.r))}${hex(toByte(ch.g))}${hex(toByte(ch.b))}`;
}

function extractSpaceAccentHex(space: RawArcSpace): string | undefined {
  const colorObj = space.customInfo?.windowTheme?.background?.single?._0?.style?.color?._0;
  if (!isRecord(colorObj)) return undefined;
  const fromBlended = rgbFloatToHex(colorObj.blendedSingleColor);
  if (fromBlended) return fromBlended;
  if (Array.isArray(colorObj.primaryColors)) {
    for (const c of colorObj.primaryColors) {
      const hex = rgbFloatToHex(c);
      if (hex) return hex;
    }
  }
  if (Array.isArray(colorObj.baseColors)) {
    for (const c of colorObj.baseColors) {
      const hex = rgbFloatToHex(c);
      if (hex) return hex;
    }
  }
  return undefined;
}

function extractSpaceContainers(space: RawArcSpace): { pinnedId?: string; unpinnedId?: string } {
  let pinnedId: string | undefined;
  let unpinnedId: string | undefined;

  const scan = (arr: unknown) => {
    if (!Array.isArray(arr)) return;
    // Step by 1 so leading sentinels like "global" never misalign tag/id pairs.
    for (let i = 0; i + 1 < arr.length; i++) {
      const tag = arr[i];
      const cid = arr[i + 1];
      if (typeof cid !== "string" || !cid) continue;
      if (tag === "pinned" || (isRecord(tag) && "pinned" in tag)) {
        if (!pinnedId) pinnedId = cid;
        i++;
      } else if (tag === "unpinned" || (isRecord(tag) && "unpinned" in tag)) {
        if (!unpinnedId) unpinnedId = cid;
        i++;
      }
    }
  };

  // Prefer newer `newContainerIDs`, fall back to legacy `containerIDs`.
  scan(space.newContainerIDs);
  scan(space.containerIDs);
  return { pinnedId, unpinnedId };
}

function extractTopAppsContainerIds(raw: unknown, itemById: Map<string, RawArcItem>): Set<string> {
  const ids = new Set<string>();
  if (!Array.isArray(raw)) return ids;
  for (let i = 0; i < raw.length; i++) {
    const entry = raw[i];
    // Tag/ID pairs: ["default", "<id>"] or [{ custom: ... }, "<id>"]
    if (entry === "default" || isRecord(entry)) {
      const next = raw[i + 1];
      if (typeof next === "string" && next && next !== "default") {
        ids.add(next);
        i++;
      }
      continue;
    }
    if (typeof entry === "string" && entry && entry !== "default" && itemById.has(entry)) {
      ids.add(entry);
    }
  }
  return ids;
}

function extractTabFromItem(
  itemId: string,
  item: RawArcItem,
  folderName?: string,
): { tab: ArcParsedTab | null; skippedNonHttp: boolean } {
  const tab = item.data?.tab;
  if (!isRecord(tab)) {
    // Arc Note / Easel / unsupported leaf without children or list/splitView
    const hasChildren = Array.isArray(item.childrenIds) && item.childrenIds.length > 0;
    const isContainer = Boolean(item.data?.list || item.data?.splitView || item.data?.itemContainer || hasChildren);
    return { tab: null, skippedNonHttp: !isContainer && isRecord(item.data) && Object.keys(item.data).length > 0 };
  }
  const rawUrl = asNonEmptyString(tab.savedURL) || asNonEmptyString(tab.url);
  if (!rawUrl) return { tab: null, skippedNonHttp: true };
  const canonical = canonicalizeHttpUrl(rawUrl);
  if (!canonical) return { tab: null, skippedNonHttp: true };
  const title =
    asNonEmptyString(item.title) ||
    asNonEmptyString(tab.savedTitle) ||
    asNonEmptyString(tab.title) ||
    shellUrlParts(canonical).host ||
    canonical;
  const parsed: ArcParsedTab = folderName
    ? { id: itemId, title, url: canonical, folderName }
    : { id: itemId, title, url: canonical };
  return { tab: parsed, skippedNonHttp: false };
}

/**
 * Parses an Arc `StorableSidebar.json` string into a clean, inspectable preview
 * of Spaces, Favorites, Folders, and Pinned/Unpinned tabs.
 * Uses strictly iterative traversal (safe against arbitrarily deep/cyclic graphs).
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
    const parentId = asNonEmptyString(item.parentID);
    if (parentId) {
      const list = childrenByParent.get(parentId) || [];
      list.push(id);
      childrenByParent.set(parentId, list);
    }
  }

  const getChildIds = (parentId: string): string[] => {
    const parent = itemById.get(parentId);
    // Respect explicit `childrenIds: []` (emptied folder) instead of resurrecting orphan parentID children.
    if (parent && Array.isArray(parent.childrenIds)) {
      return parent.childrenIds.filter((c): c is string => typeof c === "string" && c.length > 0);
    }
    return childrenByParent.get(parentId) || [];
  };

  let skippedNonHttp = 0;

  // Iterative flat tab collector (dedupes visited item IDs, immune to deep nesting / cycles).
  const collectFlatTabsIterative = (rootId: string): ArcParsedTab[] => {
    const out: ArcParsedTab[] = [];
    const visited = new Set<string>([rootId]);
    const stack: string[] = [...getChildIds(rootId)].reverse();
    while (stack.length > 0) {
      const cid = stack.pop()!;
      if (visited.has(cid)) continue;
      visited.add(cid);
      const item = itemById.get(cid);
      if (!item) continue;
      const { tab, skippedNonHttp: skipped } = extractTabFromItem(cid, item);
      if (tab) {
        out.push(tab);
      } else {
        if (skipped) skippedNonHttp++;
        const kids = getChildIds(cid);
        for (let i = kids.length - 1; i >= 0; i--) {
          if (!visited.has(kids[i])) stack.push(kids[i]);
        }
      }
    }
    return out;
  };

  // Iterative folder collector preserving nested subfolder names as separate ArcParsedFolder entries
  // when a subfolder contains tabs or is an explicit list, while flattening splitView children directly.
  const collectFoldersIterative = (
    rootFolderId: string,
    rootName: string,
    visited: Set<string>,
  ): ArcParsedFolder[] => {
    const result: ArcParsedFolder[] = [];
    const queue: Array<{ id: string; name: string; explicitList: boolean }> = [
      { id: rootFolderId, name: rootName, explicitList: true },
    ];
    while (queue.length > 0) {
      const current = queue.shift()!;
      if (visited.has(current.id)) continue;
      visited.add(current.id);
      const directTabs: ArcParsedTab[] = [];
      const kids = getChildIds(current.id);
      for (const cid of kids) {
        if (visited.has(cid)) continue;
        const child = itemById.get(cid);
        if (!child) continue;
        const { tab, skippedNonHttp: skipped } = extractTabFromItem(cid, child, current.name);
        if (tab) {
          visited.add(cid);
          directTabs.push(tab);
          continue;
        }
        if (skipped) {
          visited.add(cid);
          skippedNonHttp++;
          continue;
        }
        if (child.data?.splitView) {
          // Flatten splitView children into the enclosing folder rather than creating a fake subfolder.
          const splitTabs = collectFlatTabsIterative(cid).map((t) => ({ ...t, folderName: current.name }));
          visited.add(cid);
          directTabs.push(...splitTabs);
          continue;
        }
        const subTitle = asNonEmptyString(child.title);
        const subName = subTitle ? `${current.name} / ${subTitle}` : current.name;
        queue.push({ id: cid, name: subName, explicitList: child.data?.list !== undefined });
      }
      if (directTabs.length > 0 || current.explicitList) {
        result.push({ arcId: current.id, name: current.name, tabs: directTabs });
      }
    }
    return result;
  };

  // 1. Top Apps -> Favorites
  const topAppsIds = extractTopAppsContainerIds(container.topAppsContainerIDs, itemById);
  const favorites: ArcParsedTab[] = [];
  const favSeen = new Set<string>();
  for (const topId of topAppsIds) {
    for (const tab of collectFlatTabsIterative(topId)) {
      const key = canonicalUrlKey(tab.url);
      if (!favSeen.has(key)) {
        favSeen.add(key);
        favorites.push(tab);
      }
    }
  }

  // 2. Spaces -> Folders + Pinned Tabs + Unpinned Tabs
  const spacePairs = parseAlternatingPairs<RawArcSpace>(container.spaces);
  const spaces: ArcParsedSpace[] = [];
  let totalFolders = 0;
  let totalPinnedTabs = 0;
  let totalUnpinnedTabs = 0;

  spacePairs.forEach(([spaceKeyId, rawSpace], idx) => {
    const arcSpaceId = asNonEmptyString(rawSpace.id) || spaceKeyId;
    const name = asNonEmptyString(rawSpace.title) || `Arc Space ${idx + 1}`;
    const accentHex = extractSpaceAccentHex(rawSpace);
    const { pinnedId, unpinnedId } = extractSpaceContainers(rawSpace);

    const folders: ArcParsedFolder[] = [];
    const pinnedTabs: ArcParsedTab[] = [];
    if (pinnedId) {
      const visited = new Set<string>([pinnedId]);
      for (const cid of getChildIds(pinnedId)) {
        if (visited.has(cid)) continue;
        const item = itemById.get(cid);
        if (!item) continue;
        const { tab, skippedNonHttp: skipped } = extractTabFromItem(cid, item);
        if (tab) {
          visited.add(cid);
          pinnedTabs.push(tab);
          continue;
        }
        if (skipped) {
          visited.add(cid);
          skippedNonHttp++;
          continue;
        }
        // Arc Split View inside pinned section: flatten its child tabs into pinnedTabs (do NOT create a fake "Folder").
        if (item.data?.splitView) {
          visited.add(cid);
          pinnedTabs.push(...collectFlatTabsIterative(cid));
          continue;
        }
        const folderName = asNonEmptyString(item.title) || "Folder";
        const collected = collectFoldersIterative(cid, folderName, visited);
        folders.push(...collected);
      }
    }

    const unpinnedTabs = unpinnedId ? collectFlatTabsIterative(unpinnedId) : [];
    totalFolders += folders.length;
    totalPinnedTabs += pinnedTabs.length + folders.reduce((sum, f) => sum + f.tabs.length, 0);
    totalUnpinnedTabs += unpinnedTabs.length;

    spaces.push({
      arcId: arcSpaceId,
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
    skippedNonHttp,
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
 * - Matches Spaces & Folders by `sourceArcId` first (surviving user renames and multi-profile same-name Spaces),
 *   falling back to case-insensitive name only when no `sourceArcId` exists.
 * - Persists every pinned & folder tab as a first-class clickable `SavedPinItem` right inside Zan's sidebar
 *   (so imported Folders & Pinned sections are immediately populated on BOTH native Chromium and mock hosts).
 * - Preserves case-sensitive URL paths/queries (e.g. YouTube & Google Docs IDs) and avoids polluting `tabMetaByUrl`.
 */
export function mergeArcImportIntoShellData(
  prev: PersistedShellData,
  preview: ArcImportPreview,
  options?: { includeUnpinned?: boolean; skipBookmarks?: boolean; nowMs?: number },
): ArcMergeResult {
  const nowMs = options?.nowMs ?? Date.now();
  const includeUnpinned = Boolean(options?.includeUnpinned);
  const skipBookmarks = Boolean(options?.skipBookmarks);

  const spaces: SpaceItem[] = [...prev.spaces];
  const folders: FolderItem[] = [...prev.folders];
  const favorites: FavoriteItem[] = [...prev.favorites];
  const savedPins: SavedPinItem[] = [...(prev.savedPins || [])];
  const bookmarks: BookmarkItem[] = [...prev.bookmarks];

  const spaceByArcId = new Map<string, SpaceItem>();
  const spaceByName = new Map<string, SpaceItem>();
  for (const sp of spaces) {
    if (sp.sourceArcId) spaceByArcId.set(sp.sourceArcId, sp);
    spaceByName.set(sp.name.trim().toLowerCase(), sp);
  }

  const folderByArcId = new Map<string, FolderItem>();
  const folderByKey = new Map<string, FolderItem>();
  for (const fl of folders) {
    if (fl.sourceArcId) folderByArcId.set(`${fl.spaceId}::${fl.sourceArcId}`, fl);
    folderByKey.set(`${fl.spaceId}::${fl.name.trim().toLowerCase()}`, fl);
  }

  const favUrlSet = new Set<string>(favorites.map((f) => canonicalUrlKey(f.url)));
  const savedPinSet = new Set<string>(
    savedPins.map((p) => `${p.spaceId}::${p.folderId}::${canonicalUrlKey(p.url)}`),
  );
  const bookmarkUrlSet = new Set<string>(bookmarks.map((b) => canonicalUrlKey(b.url)));

  let spacesAdded = 0;
  let foldersAdded = 0;
  let favoritesAdded = 0;
  let savedPinsAdded = 0;
  let bookmarksAdded = 0;
  let skippedDuplicates = 0;

  const addSavedPin = (title: string, url: string, spaceId: string, folderId: string, folderLabel: string) => {
    const uKey = canonicalUrlKey(url);
    const pinKey = `${spaceId}::${folderId}::${uKey}`;
    if (savedPinSet.has(pinKey)) {
      skippedDuplicates++;
    } else {
      savedPinSet.add(pinKey);
      savedPins.push({
        id: `arc-pin-${nowMs}-${savedPinsAdded}`,
        title,
        url,
        spaceId,
        folderId,
      });
      savedPinsAdded++;
    }

    if (!skipBookmarks && !bookmarkUrlSet.has(uKey)) {
      bookmarkUrlSet.add(uKey);
      bookmarks.push({
        id: `arc-bm-${nowMs}-${bookmarksAdded}`,
        title,
        url,
        folder: folderLabel,
        createdAt: nowMs,
      });
      bookmarksAdded++;
    }
  };

  // 1. Merge Spaces first so overflow Favorites (>12) have a real destination Space.
  const importedSpaces: SpaceItem[] = [];
  preview.spaces.forEach((arcSpace, idx) => {
    let targetSpace = arcSpace.arcId ? spaceByArcId.get(arcSpace.arcId) : undefined;
    if (!targetSpace && !arcSpace.arcId) {
      targetSpace = spaceByName.get(arcSpace.name.trim().toLowerCase());
    }
    if (!targetSpace) {
      // Only reuse an existing un-tagged default Space if its name matches AND no other Arc Space claimed it.
      const existingByName = spaceByName.get(arcSpace.name.trim().toLowerCase());
      if (existingByName && !existingByName.sourceArcId) {
        targetSpace = arcSpace.arcId
          ? { ...existingByName, sourceArcId: arcSpace.arcId }
          : existingByName;
        const pos = spaces.findIndex((s) => s.id === existingByName.id);
        if (pos >= 0) spaces[pos] = targetSpace;
        if (arcSpace.arcId) spaceByArcId.set(arcSpace.arcId, targetSpace);
        spaceByName.set(arcSpace.name.trim().toLowerCase(), targetSpace);
        skippedDuplicates++;
      } else {
        const id = `arc-sp-${nowMs}-${idx}`;
        targetSpace = {
          id,
          name: arcSpace.name,
          theme: buildSpaceThemeFromAccent(arcSpace.accentHex, spaces.length),
          ...(arcSpace.arcId ? { sourceArcId: arcSpace.arcId } : {}),
        };
        spaces.push(targetSpace);
        if (arcSpace.arcId) spaceByArcId.set(arcSpace.arcId, targetSpace);
        spaceByName.set(arcSpace.name.trim().toLowerCase(), targetSpace);
        spacesAdded++;
      }
    } else {
      skippedDuplicates++;
    }
    importedSpaces.push(targetSpace);

    const spaceAccent = targetSpace.theme.points[0]?.hex || "#007AFF";

    for (const arcFolder of arcSpace.folders) {
      const arcFKey = arcFolder.arcId ? `${targetSpace.id}::${arcFolder.arcId}` : "";
      const nameFKey = `${targetSpace.id}::${arcFolder.name.trim().toLowerCase()}`;
      let targetFolder = (arcFKey ? folderByArcId.get(arcFKey) : undefined) || folderByKey.get(nameFKey);
      if (!targetFolder) {
        targetFolder = {
          id: `arc-fl-${nowMs}-${foldersAdded}`,
          spaceId: targetSpace.id,
          name: arcFolder.name,
          color: spaceAccent,
          collapsed: false,
          ...(arcFolder.arcId ? { sourceArcId: arcFolder.arcId } : {}),
        };
        folders.push(targetFolder);
        if (arcFKey) folderByArcId.set(arcFKey, targetFolder);
        folderByKey.set(nameFKey, targetFolder);
        foldersAdded++;
      } else {
        skippedDuplicates++;
      }

      for (const tab of arcFolder.tabs) {
        const folderPath = tab.folderName || targetFolder.name;
        addSavedPin(tab.title, tab.url, targetSpace.id, targetFolder.id, `${targetSpace.name} / ${folderPath}`);
      }
    }

    const directTabs = includeUnpinned
      ? [...arcSpace.pinnedTabs, ...arcSpace.unpinnedTabs]
      : arcSpace.pinnedTabs;
    for (const tab of directTabs) {
      addSavedPin(tab.title, tab.url, targetSpace.id, "", targetSpace.name);
    }
  });

  // 2. Merge Favorites (up to MAX_FAVORITES = 12; overflow spills into Saved Pins in first Space so nothing is lost)
  const overflowSpace = importedSpaces[0] || spaces[0];
  let overflowFolder: FolderItem | undefined;
  const ensureOverflowFolder = (): string => {
    if (!overflowSpace) return "";
    if (overflowFolder) return overflowFolder.id;
    const fKey = `${overflowSpace.id}::arc favorites`;
    let existing = folderByKey.get(fKey);
    if (!existing) {
      existing = {
        id: `arc-fl-${nowMs}-fav-overflow`,
        spaceId: overflowSpace.id,
        name: "Arc Favorites",
        color: overflowSpace.theme.points[0]?.hex || "#007AFF",
        collapsed: false,
      };
      folders.push(existing);
      folderByKey.set(fKey, existing);
      foldersAdded++;
    }
    overflowFolder = existing;
    return existing.id;
  };

  for (const fav of preview.favorites) {
    const key = canonicalUrlKey(fav.url);
    if (favUrlSet.has(key)) {
      skippedDuplicates++;
      continue;
    }
    if (favorites.length >= MAX_FAVORITES) {
      if (overflowSpace) {
        const fid = ensureOverflowFolder();
        addSavedPin(fav.title, fav.url, overflowSpace.id, fid, `${overflowSpace.name} / Arc Favorites`);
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

  return {
    nextData: {
      ...prev,
      spaces,
      folders,
      favorites,
      savedPins,
      bookmarks,
    },
    spacesAdded,
    foldersAdded,
    favoritesAdded,
    savedPinsAdded,
    bookmarksAdded,
    skippedDuplicates,
    skippedNonHttp: preview.skippedNonHttp,
  };
}
