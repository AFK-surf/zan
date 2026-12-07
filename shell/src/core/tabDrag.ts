export type TabDropTarget =
  | { kind: "favorites" }
  | { kind: "folder"; folderId: string }
  | {
      kind: "pinned";
      beforeTabId?: number;
      afterTabId?: number;
      indicatorTabId?: number;
      indicatorEdge?: "before" | "after";
    }
  | {
      kind: "today";
      beforeTabId?: number;
      afterTabId?: number;
      indicatorTabId?: number;
      indicatorEdge?: "before" | "after";
    }
  | null;

export interface DropRect {
  top: number;
  bottom: number;
}

export interface FolderDropZone extends DropRect {
  folderId: string;
}

export interface TabDropRow extends DropRect {
  tabId: number;
  container: "folder" | "pinned" | "today";
  folderId?: string;
}

export interface ComputeTabDropInput {
  clientX: number;
  clientY: number;
  heldTabId: number;
  sidebarRect: { left: number; right: number };
  favoritesRect: DropRect | null;
  folders: ReadonlyArray<FolderDropZone>;
  rows: ReadonlyArray<TabDropRow>;
  dividerRect: DropRect | null;
}

const SIDEBAR_HORIZONTAL_SLOP = 48;
const ROW_VERTICAL_SLOP = 2;

export function computeTabDropTarget(input: ComputeTabDropInput): TabDropTarget {
  const { clientX, clientY, heldTabId, sidebarRect, favoritesRect, folders, rows, dividerRect } = input;
  if (clientX < sidebarRect.left - SIDEBAR_HORIZONTAL_SLOP || clientX > sidebarRect.right + SIDEBAR_HORIZONTAL_SLOP) {
    return null;
  }

  if (favoritesRect && clientY >= favoritesRect.top - 4 && clientY <= favoritesRect.bottom + 4) {
    return { kind: "favorites" };
  }

  for (const folder of folders) {
    if (clientY >= folder.top && clientY <= folder.bottom) {
      return { kind: "folder", folderId: folder.folderId };
    }
  }

  const pinnedNonHeld = rows.filter((r) => r.container === "pinned" && r.tabId !== heldTabId);
  const todayNonHeld = rows.filter((r) => r.container === "today" && r.tabId !== heldTabId);

  for (const row of rows) {
    if (clientY < row.top - ROW_VERTICAL_SLOP || clientY > row.bottom + ROW_VERTICAL_SLOP) {
      continue;
    }
    if (row.tabId === heldTabId) {
      return null;
    }
    if (row.container === "folder" && row.folderId) {
      return { kind: "folder", folderId: row.folderId };
    }
    const list = row.container === "pinned" ? pinnedNonHeld : todayNonHeld;
    const idx = list.findIndex((item) => item.tabId === row.tabId);
    const midpoint = row.top + (row.bottom - row.top) / 2;
    const isAfter = clientY >= midpoint;

    if (!isAfter) {
      return {
        kind: row.container === "pinned" ? "pinned" : "today",
        beforeTabId: row.tabId,
        indicatorTabId: row.tabId,
        indicatorEdge: "before",
      };
    }

    const nextRow = idx >= 0 && idx + 1 < list.length ? list[idx + 1] : null;
    if (nextRow) {
      return {
        kind: row.container === "pinned" ? "pinned" : "today",
        beforeTabId: nextRow.tabId,
        indicatorTabId: row.tabId,
        indicatorEdge: "after",
      };
    }

    return {
      kind: row.container === "pinned" ? "pinned" : "today",
      afterTabId: row.tabId,
      indicatorTabId: row.tabId,
      indicatorEdge: "after",
    };
  }

  if (dividerRect) {
    if (clientY >= dividerRect.top - 4 && clientY <= dividerRect.bottom + 4) {
      if (clientY < dividerRect.top + (dividerRect.bottom - dividerRect.top) / 2) {
        const lastPinned = pinnedNonHeld[pinnedNonHeld.length - 1];
        return lastPinned
          ? { kind: "pinned", afterTabId: lastPinned.tabId, indicatorTabId: lastPinned.tabId, indicatorEdge: "after" }
          : { kind: "pinned" };
      }
      const firstToday = todayNonHeld[0];
      return firstToday
        ? { kind: "today", beforeTabId: firstToday.tabId, indicatorTabId: firstToday.tabId, indicatorEdge: "before" }
        : { kind: "today" };
    }

    if (clientY > dividerRect.bottom) {
      const lastToday = todayNonHeld[todayNonHeld.length - 1];
      return lastToday
        ? { kind: "today", afterTabId: lastToday.tabId, indicatorTabId: lastToday.tabId, indicatorEdge: "after" }
        : { kind: "today" };
    }
  }

  return null;
}

export function clampDragGhostX(deltaX: number): number {
  return Math.max(-18, Math.min(18, deltaX * 0.25));
}
