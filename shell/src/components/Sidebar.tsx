import React, { useCallback, useEffect, useMemo, useRef, useState } from "react";
import type { FolderItem, ShellTab } from "../core/types";
import type { ZanShellStore } from "../core/store";
import { isPeekableUrl } from "../core/peek";
import { isBlankOrNewTabUrl, shellUrlParts } from "../core/theme";
import { spaceCarouselWidth, spaceDotMetrics } from "../core/spaceDots";
import { ShellIcon, SiteTile } from "./Icons";
import { CreateSpaceView, LibraryView } from "./SidebarModes";
import { ExtensionsStrip } from "./Extensions";
import { UpdateBanner } from "./UpdateBanner";

interface SidebarProps {
  shell: ZanShellStore;
  sidebarOnly: boolean;
  showTrafficLights: boolean;
  onHoverTab?: (tab: ShellTab | null, anchorY: number) => void;
}

type DropTarget =
  | { kind: "favorites" }
  | { kind: "folder"; folderId: string }
  | { kind: "pinned"; beforeTabId?: number }
  | { kind: "today"; beforeTabId?: number }
  | null;

interface PointerDragState {
  tab: ShellTab;
  startX: number;
  startY: number;
  curX: number;
  curY: number;
  originLeft: number;
  originTop: number;
  originWidth: number;
  active: boolean;
  returning: boolean;
}

const TAB_DRAG_SLOP = 4;

export function Sidebar({ shell, sidebarOnly, showTrafficLights, onHoverTab }: SidebarProps) {
  const [addressHovered, setAddressHovered] = useState(false);
  const [dividerHovered, setDividerHovered] = useState(false);
  const [miniHovered, setMiniHovered] = useState(false);
  const [drag, setDrag] = useState<PointerDragState | null>(null);
  const [dropTarget, setDropTarget] = useState<DropTarget>(null);
  const [closingStage, setClosingStage] = useState<Record<number, "fade" | "collapse">>({});

  const dragRef = useRef<PointerDragState | null>(null);
  const dropRef = useRef<DropTarget>(null);
  const sidebarRef = useRef<HTMLElement>(null);
  const hoverTimerRef = useRef<number | null>(null);
  const suppressClickRef = useRef<boolean>(false);
  const pointerDownRef = useRef<boolean>(false);

  const activeSpaceId = shell.activeSpace?.id || "work";
  const activeTab = shell.activeTab;
  const urlInfo = shellUrlParts(activeTab?.url || "");

  const spaceFolders = useMemo(
    () => shell.data.folders.filter((f) => f.spaceId === activeSpaceId),
    [shell.data.folders, activeSpaceId],
  );
  const folderIds = useMemo(() => new Set(spaceFolders.map((f) => f.id)), [spaceFolders]);

  const spaceTabs = useMemo(
    () => shell.tabs.filter((t) => t.spaceId === activeSpaceId || !t.spaceId),
    [shell.tabs, activeSpaceId],
  );

  const pinnedTabs = useMemo(
    () => spaceTabs.filter((t) => t.pinned && !t.favoriteId && (!t.folderId || !folderIds.has(t.folderId))),
    [spaceTabs, folderIds],
  );

  const todayTabs = useMemo(
    () => spaceTabs.filter((t) => !t.pinned && !t.favoriteId && (!t.folderId || !folderIds.has(t.folderId))),
    [spaceTabs, folderIds],
  );

  const todayClearable = useMemo(() => todayTabs.filter((t) => !t.active).length, [todayTabs]);

  const scheduleHoverPreview = useCallback(
    (tab: ShellTab | null, y: number) => {
      if (!onHoverTab || sidebarOnly) return;
      if (hoverTimerRef.current) {
        window.clearTimeout(hoverTimerRef.current);
        hoverTimerRef.current = null;
      }
      if (!tab) {
        onHoverTab(null, 0);
        return;
      }
      hoverTimerRef.current = window.setTimeout(() => {
        if (!dragRef.current?.active) onHoverTab(tab, y);
      }, 480);
    },
    [onHoverTab, sidebarOnly],
  );

  // 2-phase pointer close matching Farview: 80ms fade-out -> 140ms height collapse -> closeTab
  const closeTabAnimated = useCallback(
    (tabId: number) => {
      if (closingStage[tabId]) return;
      const reduced =
        typeof window !== "undefined" && window.matchMedia?.("(prefers-reduced-motion: reduce)").matches;
      if (reduced) {
        void shell.closeTab(tabId);
        return;
      }
      setClosingStage((prev) => ({ ...prev, [tabId]: "fade" }));
      window.setTimeout(() => {
        setClosingStage((prev) => ({ ...prev, [tabId]: "collapse" }));
      }, 80);
      window.setTimeout(() => {
        void shell.closeTab(tabId);
        setClosingStage((prev) => {
          const next = { ...prev };
          delete next[tabId];
          return next;
        });
      }, 220);
    },
    [closingStage, shell],
  );

  // Hit-test pointer position against sidebar drop zones
  const computeDropTarget = useCallback((clientX: number, clientY: number, heldTabId: number): DropTarget => {
    const sb = sidebarRef.current;
    if (!sb) return null;
    const sbRect = sb.getBoundingClientRect();
    if (clientX < sbRect.left - 40 || clientX > sbRect.right + 40) return null;

    const favEl = sb.querySelector<HTMLElement>("[data-drop-favorites]");
    if (favEl) {
      const r = favEl.getBoundingClientRect();
      if (clientY >= r.top - 4 && clientY <= r.bottom + 4) {
        return { kind: "favorites" };
      }
    }

    const folderEls = sb.querySelectorAll<HTMLElement>("[data-drop-folder]");
    for (const el of folderEls) {
      const r = el.getBoundingClientRect();
      if (clientY >= r.top && clientY <= r.bottom) {
        return { kind: "folder", folderId: el.dataset.dropFolder || "" };
      }
    }

    const rowEls = sb.querySelectorAll<HTMLElement>("[data-drop-tab]");
    for (const el of rowEls) {
      const tid = Number(el.dataset.dropTab);
      if (tid === heldTabId) continue;
      const r = el.getBoundingClientRect();
      if (clientY >= r.top - 2 && clientY <= r.bottom + 2) {
        const container = el.dataset.dropContainer;
        const folderId = el.dataset.dropFolderId || "";
        if (container === "folder" && folderId) {
          return { kind: "folder", folderId };
        }
        if (container === "pinned") {
          return { kind: "pinned", beforeTabId: tid };
        }
        return { kind: "today", beforeTabId: tid };
      }
    }

    const divEl = sb.querySelector<HTMLElement>("[data-drop-divider]");
    if (divEl) {
      const r = divEl.getBoundingClientRect();
      if (clientY >= r.top - 4 && clientY <= r.bottom + 4) {
        return clientY < r.top + r.height / 2 ? { kind: "pinned" } : { kind: "today" };
      }
      if (clientY > r.bottom) {
        return { kind: "today" };
      }
    }
    return null;
  }, []);

  // Cancel drag with smooth 100ms ease-home
  const cancelDragHome = useCallback(() => {
    const cur = dragRef.current;
    if (!cur || !cur.active) {
      dragRef.current = null;
      dropRef.current = null;
      if (!pointerDownRef.current) suppressClickRef.current = false;
      setDrag(null);
      setDropTarget(null);
      return;
    }
    const returningState: PointerDragState = {
      ...cur,
      curX: cur.startX,
      curY: cur.startY,
      returning: true,
    };
    dragRef.current = returningState;
    dropRef.current = null;
    setDrag(returningState);
    setDropTarget(null);
    // Keep suppressClickRef=true while the pointer is still held down (e.g. Escape mid-drag)
    // so the subsequent pointerup/click of THIS cancelled gesture is swallowed, and clear it in onUp.
    if (!pointerDownRef.current) {
      window.setTimeout(() => {
        suppressClickRef.current = false;
      }, 40);
    }
    window.setTimeout(() => {
      dragRef.current = null;
      setDrag(null);
    }, 110);
  }, []);

  // Global pointer listeners while dragging a tab
  useEffect(() => {
    const onMove = (e: PointerEvent) => {
      const cur = dragRef.current;
      if (!cur || cur.returning) return;
      const dx = e.clientX - cur.startX;
      const dy = e.clientY - cur.startY;
      let active = cur.active;
      if (!active && Math.hypot(dx, dy) >= TAB_DRAG_SLOP) {
        active = true;
        suppressClickRef.current = true;
        scheduleHoverPreview(null, 0);
      }
      const next: PointerDragState = { ...cur, curX: e.clientX, curY: e.clientY, active };
      dragRef.current = next;
      if (active) {
        setDrag(next);
        const target = computeDropTarget(e.clientX, e.clientY, cur.tab.id);
        dropRef.current = target;
        setDropTarget(target);
      }
    };

    const onUp = () => {
      pointerDownRef.current = false;
      const cur = dragRef.current;
      if (!cur || cur.returning) {
        if (suppressClickRef.current) {
          window.setTimeout(() => {
            suppressClickRef.current = false;
          }, 40);
        }
        return;
      }
      if (!cur.active) {
        dragRef.current = null;
        return;
      }
      const target = dropRef.current;
      if (target) {
        dragRef.current = null;
        dropRef.current = null;
        setDrag(null);
        setDropTarget(null);
        void shell.moveTabToContainer(cur.tab.id, target);
      } else {
        cancelDragHome();
      }
      window.setTimeout(() => {
        suppressClickRef.current = false;
      }, 40);
    };

    const onKeyDown = (e: KeyboardEvent) => {
      if (e.key === "Escape" && dragRef.current?.active) {
        e.preventDefault();
        e.stopPropagation();
        cancelDragHome();
      }
    };

    window.addEventListener("pointermove", onMove);
    window.addEventListener("pointerup", onUp);
    window.addEventListener("pointercancel", onUp);
    window.addEventListener("keydown", onKeyDown, true);
    return () => {
      window.removeEventListener("pointermove", onMove);
      window.removeEventListener("pointerup", onUp);
      window.removeEventListener("pointercancel", onUp);
      window.removeEventListener("keydown", onKeyDown, true);
    };
  }, [computeDropTarget, cancelDragHome, scheduleHoverPreview, shell]);

  const startTabPointerDown = (tab: ShellTab) => (e: React.PointerEvent<HTMLDivElement>) => {
    if (e.button === 1) {
      e.preventDefault();
      scheduleHoverPreview(null, 0);
      closeTabAnimated(tab.id);
      return;
    }
    if (e.button !== 0) return;
    if ((e.target as HTMLElement).closest("button")) return;
    pointerDownRef.current = true;
    const rect = e.currentTarget.getBoundingClientRect();
    dragRef.current = {
      tab,
      startX: e.clientX,
      startY: e.clientY,
      curX: e.clientX,
      curY: e.clientY,
      originLeft: rect.left,
      originTop: rect.top,
      originWidth: rect.width,
      active: false,
      returning: false,
    };
  };

  const dotsWidth = spaceCarouselWidth(shell.data.spaces, activeSpaceId);

  return (
    <aside
      ref={sidebarRef}
      className="zan-sidebar"
      style={{ width: sidebarOnly ? undefined : shell.data.sidebarWidth }}
      aria-label="Sidebar"
    >
      {/* 1. Top Navigation Row (40pt) */}
      <div className="zan-top-row">
        {showTrafficLights && (
          <div className="zan-traffic-lights" aria-hidden="true">
            <span className="zan-tl red" />
            <span className="zan-tl yellow" />
            <span className="zan-tl green" />
          </div>
        )}

        <div className="zan-nav-group">
          <button
            type="button"
            className="zan-frame-icon-btn"
            title={shell.snapshot?.sidebar.collapsed ? "Show sidebar (⌘S)" : "Hide sidebar (⌘S)"}
            aria-label={shell.snapshot?.sidebar.collapsed ? "Show sidebar" : "Hide sidebar"}
            onClick={() => void shell.setSidebarCollapsed(!(shell.snapshot?.sidebar.collapsed ?? false))}
          >
            <span className="zan-frame-icon-face">
              <ShellIcon name="panel-left" size={16} />
            </span>
          </button>
          <button
            type="button"
            className="zan-frame-icon-btn"
            title="Back (⌘[)"
            aria-label="Back"
            disabled={shell.hasTabMetaHost && activeTab?.canGoBack === false}
            onClick={() => void shell.executeCommand("back")}
          >
            <span className="zan-frame-icon-face">
              <ShellIcon name="chevron-left" size={16} />
            </span>
          </button>
          <button
            type="button"
            className="zan-frame-icon-btn"
            title="Forward (⌘])"
            aria-label="Forward"
            disabled={shell.hasTabMetaHost && activeTab?.canGoForward === false}
            onClick={() => void shell.executeCommand("forward")}
          >
            <span className="zan-frame-icon-face">
              <ShellIcon name="chevron-right" size={16} />
            </span>
          </button>
          <button
            type="button"
            className="zan-frame-icon-btn"
            title="Reload page (⌘R)"
            aria-label="Reload page"
            onClick={() => void shell.executeCommand("reload")}
          >
            <span className="zan-frame-icon-face">
              <ShellIcon name="refresh" size={15} />
            </span>
          </button>
        </div>

        {!showTrafficLights && (
          <div className="zan-nav-group">
            <button
              type="button"
              className={`zan-frame-icon-btn${activeTab?.splitId ? " is-active" : ""}`}
              title="Split view (⇧⌘\)"
              aria-label="Split view"
              onClick={() => void shell.toggleSplit()}
            >
              <span className="zan-frame-icon-face">
                <ShellIcon name="panel-right" size={16} />
              </span>
            </button>
            {shell.isNativeHost && (
              <button
                type="button"
                className="zan-frame-icon-btn"
                title="Hot reload Zan shell"
                aria-label="Hot reload shell"
                onClick={() => void shell.reloadShell()}
              >
                <span className="zan-frame-icon-face">
                  <ShellIcon name="zap" size={15} />
                </span>
              </button>
            )}
          </div>
        )}
      </div>

      {/* 2. Sidebar Mode Host: Tabs vs Create Space vs Library */}
      {shell.sidebarMode === "createSpace" ? (
        <CreateSpaceView shell={shell} />
      ) : shell.sidebarMode === "library" ? (
        <LibraryView shell={shell} />
      ) : (
        <>
          {/* 2a. Address Capsule */}
          <div
            className="zan-address-capsule"
            onMouseEnter={() => setAddressHovered(true)}
            onMouseLeave={() => setAddressHovered(false)}
          >
            <button
              type="button"
              className="zan-capsule-btn"
              title="Site controls"
              aria-label="Site controls"
              onClick={() =>
                shell.setOverlay(
                  shell.overlay.kind === "siteControls" ? { kind: "none" } : { kind: "siteControls" },
                )
              }
            >
              <span
                className="zan-capsule-btn-face"
                style={{
                  color:
                    shell.siteSecurity?.securityLevel === "dangerous"
                      ? "var(--danger, #e5484d)"
                      : shell.siteSecurity?.securityLevel === "warning" ||
                          (!shell.hasWindowControlsHost && urlInfo.security === "http")
                        ? "var(--warning)"
                        : undefined,
                }}
              >
                <ShellIcon
                  name={
                    shell.hasWindowControlsHost
                      ? shell.siteSecurity?.securityLevel === "secure"
                        ? "lock"
                        : shell.siteSecurity?.securityLevel === "dangerous" ||
                            shell.siteSecurity?.securityLevel === "warning"
                          ? "shield"
                          : "globe"
                      : urlInfo.security === "https"
                        ? "lock"
                        : urlInfo.security === "http"
                          ? "shield"
                          : "globe"
                  }
                  size={12}
                />
              </span>
            </button>

            <button
              type="button"
              className={`zan-address-trigger${addressHovered ? " is-hovered" : ""}`}
              aria-label="Address bar"
              title="Edit URL or open Command Bar (⌘L / ⌘K)"
              onClick={() =>
                shell.openCmdK({
                  intent: "navigate",
                  scope: "all",
                  initialQuery: isBlankOrNewTabUrl(activeTab?.url) ? "" : activeTab?.url || "",
                })
              }
            >
              <span className="zan-address-host">{urlInfo.host || "Search or enter URL"}</span>
              {(!shell.isNativeHost || shell.hasTabMetaHost) && shell.activeZoom !== 100 && (
                <span className="zan-address-zoom-pill">{shell.activeZoom}%</span>
              )}
            </button>

            {addressHovered && !isBlankOrNewTabUrl(activeTab?.url) && (
              <div className="zan-address-hover-actions">
                <button
                  type="button"
                  className="zan-capsule-btn"
                  title="Copy clean URL (⇧⌘C)"
                  aria-label="Copy clean URL"
                  onClick={(e) => {
                    e.stopPropagation();
                    void shell.copyCleanUrl();
                  }}
                >
                  <span className="zan-capsule-btn-face">
                    <ShellIcon name="copy" size={13} />
                  </span>
                </button>
              </div>
            )}

            <button
              type="button"
              className="zan-capsule-btn"
              title="More"
              aria-label="More options"
              onClick={() =>
                shell.setOverlay(shell.overlay.kind === "moreMenu" ? { kind: "none" } : { kind: "moreMenu" })
              }
            >
              <span className="zan-capsule-btn-face">
                <ShellIcon name="more-horizontal" size={15} />
              </span>
            </button>
          </div>

          {/* 2a'. Pinned Chrome extensions + Extensions popover entry (host capability "extensions") */}
          <ExtensionsStrip shell={shell} />

          {/* 2b. Favorites Grid (up to 4 per row) */}
          {shell.data.favorites.length > 0 && (
            <div
              data-drop-favorites="true"
              className={`zan-favorites-grid${dropTarget?.kind === "favorites" ? " is-drop-target" : ""}`}
            >
              {shell.data.favorites.map((fav) => {
                const matchedTab = shell.tabs.find((t) => t.id === fav.tabId || t.url === fav.url);
                const isActive = Boolean(matchedTab?.active);
                return (
                  <button
                    key={fav.id}
                    type="button"
                    className={`zan-fav-tile${isActive ? " is-active" : ""}`}
                    title={fav.title}
                    aria-label={fav.title}
                    onClick={(e) => {
                      // Arc: Shift+Click previews the Favorite in Peek.
                      if (e.shiftKey && shell.hasPeekHost && isPeekableUrl(fav.url)) {
                        void shell.openPeek(fav.url);
                        return;
                      }
                      void shell.selectFavorite(fav);
                    }}
                    onContextMenu={(e) => {
                      e.preventDefault();
                      shell.setOverlay({
                        kind: "tabContext",
                        anchor: {
                          x: e.clientX,
                          y: e.clientY,
                          tabId: matchedTab?.id,
                          favoriteId: fav.id,
                        },
                      });
                    }}
                  >
                    <SiteTile url={fav.url} size={20} isNativeHost={shell.isNativeHost} />
                    {isActive && shell.pageLayout === "peek" && (
                      <span className="zan-fav-peek-badge" aria-hidden="true">
                        <span />
                      </span>
                    )}
                  </button>
                );
              })}
            </div>
          )}

          {/* 2c. Scrollable Folders, Pinned Tabs, Today Divider & Today Tabs */}
          <div className="zan-tab-scroll" role="list" aria-label="Tabs">
            {/* Folders */}
            {spaceFolders.map((folder: FolderItem) => {
              const children = spaceTabs.filter((t) => !t.favoriteId && t.folderId === folder.id);
              const isDropFolder = dropTarget?.kind === "folder" && dropTarget.folderId === folder.id;
              return (
                <div key={folder.id} style={{ display: "flex", flexDirection: "column", gap: 2 }}>
                  <div
                    data-drop-folder={folder.id}
                    role="button"
                    tabIndex={0}
                    aria-expanded={!folder.collapsed}
                    className={`zan-row${isDropFolder ? " is-drop-target" : ""}`}
                    onClick={() => shell.toggleFolder(folder.id)}
                    onKeyDown={(e) => {
                      if (e.key === "Enter" || e.key === " ") {
                        e.preventDefault();
                        shell.toggleFolder(folder.id);
                      }
                    }}
                    onContextMenu={(e) => {
                      e.preventDefault();
                      shell.setOverlay({
                        kind: "folderSettings",
                        folderId: folder.id,
                        anchor: { x: e.clientX, y: e.clientY },
                      });
                    }}
                  >
                    <span className={`zan-folder-chevron${!folder.collapsed ? " is-open" : ""}`}>
                      <ShellIcon name="chevron-right" size={12} />
                    </span>
                    <span className="zan-folder-dot" style={{ background: folder.color }} />
                    <span className="zan-row-title-wrap">
                      <span className="zan-row-title is-folder">{folder.name}</span>
                    </span>
                  </div>

                  {/* Smooth Grid Accordion for folder children */}
                  <div className={`zan-folder-accordion${folder.collapsed ? " is-collapsed" : ""}`}>
                    <div className="zan-folder-accordion-inner">
                      {children.map((tab) => (
                        <TabRow
                          key={tab.id}
                          tab={tab}
                          shell={shell}
                          container="folder"
                          folderId={folder.id}
                          indented
                          closingPhase={closingStage[tab.id]}
                          isHeld={Boolean(drag?.active && drag.tab.id === tab.id)}
                          isDropBefore={false}
                          suppressClickRef={suppressClickRef}
                          onPointerDown={startTabPointerDown(tab)}
                          onClosePointer={() => closeTabAnimated(tab.id)}
                          onHover={(y) => scheduleHoverPreview(tab, y)}
                          onLeave={() => scheduleHoverPreview(null, 0)}
                        />
                      ))}
                    </div>
                  </div>
                </div>
              );
            })}

            {/* Top-level Pinned Tabs */}
            {pinnedTabs.map((tab) => (
              <TabRow
                key={tab.id}
                tab={tab}
                shell={shell}
                container="pinned"
                closingPhase={closingStage[tab.id]}
                isHeld={Boolean(drag?.active && drag.tab.id === tab.id)}
                isDropBefore={dropTarget?.kind === "pinned" && dropTarget.beforeTabId === tab.id}
                suppressClickRef={suppressClickRef}
                onPointerDown={startTabPointerDown(tab)}
                onClosePointer={() => closeTabAnimated(tab.id)}
                onHover={(y) => scheduleHoverPreview(tab, y)}
                onLeave={() => scheduleHoverPreview(null, 0)}
              />
            ))}

            {/* Today Divider (hover reveals Clear button; drop above pins tab) */}
            <div
              data-drop-divider="true"
              className={`zan-today-divider${dividerHovered && todayClearable > 0 && !drag?.active ? " has-clear" : ""}`}
              onMouseEnter={() => setDividerHovered(true)}
              onMouseLeave={() => setDividerHovered(false)}
            >
              {dropTarget?.kind === "pinned" && dropTarget.beforeTabId === undefined && (
                <span className="zan-drop-line is-top" />
              )}
              <span className="zan-today-label">Today</span>
              <span className="zan-today-rule" />
              {dividerHovered && todayClearable > 0 && !drag?.active && (
                <button
                  type="button"
                  className="zan-today-clear-btn"
                  aria-label="Clear Today tabs"
                  onClick={() => void shell.clearTodayTabs()}
                >
                  Clear
                </button>
              )}
            </div>

            {/* + New tab row (routes through unified Cmd+K with newTab intent) */}
            <button
              type="button"
              className="zan-row"
              title="New tab (⌘T)"
              onClick={() => shell.openCmdK({ intent: "newTab", scope: "all", initialQuery: "" })}
            >
              <span style={{ width: 16, height: 16, display: "inline-flex", alignItems: "center", justifyContent: "center" }}>
                <ShellIcon name="plus" size={15} />
              </span>
              <span className="zan-row-title-wrap">
                <span className="zan-row-title">New tab</span>
              </span>
            </button>

            {/* Today Tabs */}
            {todayTabs.map((tab) => (
              <TabRow
                key={tab.id}
                tab={tab}
                shell={shell}
                container="today"
                closingPhase={closingStage[tab.id]}
                isHeld={Boolean(drag?.active && drag.tab.id === tab.id)}
                isDropBefore={dropTarget?.kind === "today" && dropTarget.beforeTabId === tab.id}
                suppressClickRef={suppressClickRef}
                onPointerDown={startTabPointerDown(tab)}
                onClosePointer={() => closeTabAnimated(tab.id)}
                onHover={(y) => scheduleHoverPreview(tab, y)}
                onLeave={() => scheduleHoverPreview(null, 0)}
              />
            ))}
          </div>

          {/* 2d. Mini Media Player */}
          {shell.miniPlayer.visible && (
            <div
              className="zan-mini-player-wrap"
              aria-label="Mini media player"
              onMouseEnter={() => setMiniHovered(true)}
              onMouseLeave={() => setMiniHovered(false)}
            >
              {miniHovered && (
                <div className="zan-mini-player-strip">
                  <button
                    type="button"
                    className="zan-mini-player-title"
                    onClick={() => void shell.activateTab(shell.miniPlayer.tabId)}
                  >
                    {shell.miniPlayer.title}
                  </button>
                  <button
                    type="button"
                    className="zan-capsule-btn"
                    title="Dismiss player"
                    aria-label="Dismiss player"
                    onClick={() => shell.setMiniPlayerDismissed(true)}
                  >
                    <span className="zan-capsule-btn-face">
                      <ShellIcon name="close" size={12} />
                    </span>
                  </button>
                </div>
              )}

              <div className="zan-mini-player-card">
                <div className="zan-mini-player-controls">
                  <button
                    type="button"
                    className="zan-capsule-btn"
                    title={`Go to ${shell.miniPlayer.title}`}
                    aria-label={`Go to ${shell.miniPlayer.title}`}
                    onClick={() => void shell.activateTab(shell.miniPlayer.tabId)}
                  >
                    <span className="zan-capsule-btn-face">
                      <SiteTile url={shell.miniPlayer.url} size={16} isNativeHost={shell.isNativeHost} />
                    </span>
                  </button>
                  <button
                    type="button"
                    className="zan-capsule-btn"
                    title={shell.miniPlayer.playing ? "Pause media" : "Play media"}
                    aria-label={shell.miniPlayer.playing ? "Pause media" : "Play media"}
                    onClick={() => shell.setMiniPlayerPlaying((v) => !v)}
                  >
                    <span className="zan-capsule-btn-face" style={{ color: "var(--ink)" }}>
                      <ShellIcon name={shell.miniPlayer.playing ? "pause" : "play"} size={14} filled />
                    </span>
                  </button>
                  <button
                    type="button"
                    className="zan-capsule-btn"
                    title={shell.miniPlayer.muted ? "Unmute" : "Mute"}
                    aria-label={shell.miniPlayer.muted ? "Unmute" : "Mute"}
                    onClick={() => shell.toggleTabMute(shell.miniPlayer.tabId)}
                  >
                    <span className="zan-capsule-btn-face">
                      <ShellIcon name={shell.miniPlayer.muted ? "volume-mute" : "volume"} size={14} />
                    </span>
                  </button>
                </div>
                <div className="zan-mini-player-track">
                  <div className="zan-mini-player-fill" style={{ width: `${Math.round(shell.miniPlayer.progress * 100)}%` }} />
                </div>
              </div>
            </div>
          )}

          <UpdateBanner />

          {/* 2e. Bottom Arc Space Carousel Bar */}
          <footer className="zan-space-bar" aria-label="Spaces">
            <button
              type="button"
              className="zan-frame-icon-btn"
              title="Library"
              aria-label="Library"
              onClick={() => shell.setSidebarMode("library")}
            >
              <span className="zan-frame-icon-face">
                <ShellIcon name="layout-grid" size={16} />
              </span>
            </button>

            <div className="zan-space-center">
              <button
                type="button"
                className="zan-space-name-pill"
                title={`Customize ${shell.activeSpace?.name || "Space"} (Profile: ${shell.activeProfile.name})`}
                onClick={() =>
                  shell.activeSpace && shell.setOverlay({ kind: "spaceTheme", spaceId: shell.activeSpace.id })
                }
              >
                <span className="zan-space-name-text">{shell.activeSpace?.name || "Work"}</span>
                {!shell.activeProfile.isDefault && (
                  <span className="zan-space-profile-tag" title={`Profile: ${shell.activeProfile.name}`}>
                    {shell.activeProfile.name}
                  </span>
                )}
              </button>

              {dotsWidth > 0 && (
                <div className="zan-space-dots-vp" style={{ width: dotsWidth }}>
                  {shell.data.spaces.map((sp) => {
                    const m = spaceDotMetrics(shell.data.spaces, activeSpaceId, sp.id);
                    return (
                      <button
                        key={sp.id}
                        type="button"
                        title={`Switch to ${sp.name}`}
                        aria-label={`Space ${sp.name}`}
                        disabled={!m.interactive}
                        className="zan-space-dot-btn"
                        style={{
                          transform: `translateX(${m.centerX - 12}px)`,
                          opacity: m.alpha,
                          pointerEvents: m.interactive ? "auto" : "none",
                        }}
                        onClick={() => shell.selectSpace(sp.id)}
                      >
                        <span
                          className="zan-space-dot"
                          style={{ transform: `scale(${m.scale})` }}
                        />
                      </button>
                    );
                  })}
                </div>
              )}
            </div>

            <div className="zan-nav-group">
              <button
                type="button"
                className="zan-frame-icon-btn"
                title="Search tabs (⇧⌘A)"
                aria-label="Search tabs"
                onClick={() => shell.openCmdK({ intent: "command", scope: "tabs", initialQuery: "" })}
              >
                <span className="zan-frame-icon-face">
                  <ShellIcon name="search" size={15} />
                </span>
              </button>
              <button
                type="button"
                className="zan-frame-icon-btn"
                title="New Space"
                aria-label="New Space"
                onClick={shell.startCreateSpace}
              >
                <span className="zan-frame-icon-face">
                  <ShellIcon name="plus" size={16} />
                </span>
              </button>
            </div>
          </footer>
        </>
      )}

      {/* Lifted 1:1 Pointer Drag Ghost Card (outside scroll clip) */}
      {drag && drag.active && (
        <div
          className={`zan-tab-drag-ghost${drag.returning ? " is-returning" : ""}`}
          style={{
            left: drag.originLeft,
            top: drag.originTop,
            width: drag.originWidth,
            transform: `translate3d(0, ${drag.curY - drag.startY}px, 0) scale(${drag.returning ? 1 : 1.02})`,
          }}
        >
          <SiteTile url={drag.tab.url} size={16} isNativeHost={shell.isNativeHost} />
          <span className="zan-row-title-wrap">
            <span className="zan-row-title">{drag.tab.title || shellUrlParts(drag.tab.url).host || "New Tab"}</span>
          </span>
        </div>
      )}
    </aside>
  );
}

interface TabRowProps {
  tab: ShellTab;
  shell: ZanShellStore;
  container: "folder" | "pinned" | "today";
  folderId?: string;
  indented?: boolean;
  closingPhase?: "fade" | "collapse";
  isHeld: boolean;
  isDropBefore: boolean;
  suppressClickRef: React.MutableRefObject<boolean>;
  onPointerDown: (e: React.PointerEvent<HTMLDivElement>) => void;
  onClosePointer: () => void;
  onHover: (y: number) => void;
  onLeave: () => void;
}

function TabRow({
  tab,
  shell,
  container,
  folderId,
  indented = false,
  closingPhase,
  isHeld,
  isDropBefore,
  suppressClickRef,
  onPointerDown,
  onClosePointer,
  onHover,
  onLeave,
}: TabRowProps) {
  const [hovered, setHovered] = useState(false);
  const title = tab.title || shellUrlParts(tab.url).host || "New Tab";

  const slotClass = [
    "zan-tab-slot",
    closingPhase === "fade" ? "is-closing-fade" : "",
    closingPhase === "collapse" ? "is-closing-collapse" : "",
  ]
    .filter(Boolean)
    .join(" ");

  return (
    <div className={slotClass}>
      <div className="zan-tab-slot-inner">
        <div
          role="listitem"
          tabIndex={0}
          data-drop-tab={tab.id}
          data-drop-container={container}
          data-drop-folder-id={folderId || ""}
          aria-current={tab.active ? "page" : undefined}
          className={[
            "zan-row",
            tab.active ? "is-active" : "",
            indented ? "is-indented" : "",
            hovered && !isHeld ? "has-hover-close" : "",
            tab.playingAudio || tab.muted ? "has-audio" : "",
          ]
            .filter(Boolean)
            .join(" ")}
          style={isHeld ? { opacity: 0, cursor: "grabbing" } : undefined}
          onMouseEnter={(e) => {
            setHovered(true);
            onHover(e.currentTarget.getBoundingClientRect().top);
          }}
          onMouseLeave={() => {
            setHovered(false);
            onLeave();
          }}
          onPointerDown={onPointerDown}
          onClick={(e) => {
            if (suppressClickRef.current) return;
            onLeave();
            // Arc: Shift+Click previews the tab's page in Peek without switching tabs.
            if (e.shiftKey && shell.hasPeekHost && isPeekableUrl(tab.url)) {
              void shell.openPeek(tab.url);
              return;
            }
            void shell.activateTab(tab.id);
          }}
          onKeyDown={(e) => {
            if (e.key === "Enter" || e.key === " ") {
              e.preventDefault();
              if (e.key === "Enter" && e.shiftKey && shell.hasPeekHost && isPeekableUrl(tab.url)) {
                void shell.openPeek(tab.url);
                return;
              }
              void shell.activateTab(tab.id);
            }
          }}
          onContextMenu={(e) => {
            e.preventDefault();
            onLeave();
            void shell.refreshWindows();
            shell.setOverlay({
              kind: "tabContext",
              anchor: { x: e.clientX, y: e.clientY, tabId: tab.id },
            });
          }}
        >
          {isDropBefore && <span className="zan-drop-line is-top" />}

          {tab.splitId && <span className="zan-split-pill" title="In split view" />}

          <SiteTile
            url={tab.url}
            size={16}
            loading={tab.loading}
            isNativeHost={shell.isNativeHost}
            favIconUrl={tab.favIconUrl}
          />

          <span className="zan-row-title-wrap">
            <span className="zan-row-title">{title}</span>
          </span>

          {(tab.playingAudio || tab.muted) && !isHeld && (
            <button
              type="button"
              className="zan-row-action-btn is-audio"
              title={tab.muted ? `Unmute ${title}` : `Mute ${title}`}
              aria-label={tab.muted ? `Unmute ${title}` : `Mute ${title}`}
              onClick={(e) => {
                e.stopPropagation();
                shell.toggleTabMute(tab.id);
              }}
            >
              <span className="zan-row-action-face">
                <ShellIcon name={tab.muted ? "volume-mute" : "volume"} size={12} />
              </span>
            </button>
          )}

          {/* Hover-revealed close button: conditionally mounted (NEVER opacity: 0 clickable) */}
          {hovered && !isHeld && (
            <button
              type="button"
              className="zan-row-action-btn is-close"
              title={`Close ${title}`}
              aria-label={`Close ${title}`}
              onClick={(e) => {
                e.stopPropagation();
                onLeave();
                onClosePointer();
              }}
            >
              <span className="zan-row-action-face">
                <ShellIcon name="close" size={12} />
              </span>
            </button>
          )}
        </div>
      </div>
    </div>
  );
}
