import React, { useMemo, useRef, useState } from "react";
import type { FolderItem, ShellTab } from "../core/types";
import type { ZanShellStore } from "../core/store";
import { shellUrlParts } from "../core/theme";
import { spaceCarouselWidth, spaceDotMetrics } from "../core/spaceDots";
import { ShellIcon, SiteTile } from "./Icons";
import { CreateSpaceView, LibraryView } from "./SidebarModes";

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

export function Sidebar({ shell, sidebarOnly, showTrafficLights, onHoverTab }: SidebarProps) {
  const [addressHovered, setAddressHovered] = useState(false);
  const [dividerHovered, setDividerHovered] = useState(false);
  const [miniHovered, setMiniHovered] = useState(false);
  const [draggingTabId, setDraggingTabId] = useState<number | null>(null);
  const [dropTarget, setDropTarget] = useState<DropTarget>(null);
  const hoverTimerRef = useRef<number | null>(null);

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

  const scheduleHoverPreview = (tab: ShellTab | null, y: number) => {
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
      onHoverTab(tab, y);
    }, 480);
  };

  const handleDragStart = (tabId: number) => (e: React.DragEvent) => {
    setDraggingTabId(tabId);
    e.dataTransfer.effectAllowed = "move";
    e.dataTransfer.setData("text/plain", String(tabId));
    scheduleHoverPreview(null, 0);
  };

  const handleDragEnd = () => {
    setDraggingTabId(null);
    setDropTarget(null);
  };

  const commitDrop = async (target: DropTarget) => {
    if (draggingTabId !== null && target) {
      await shell.moveTabToContainer(draggingTabId, target);
    }
    setDraggingTabId(null);
    setDropTarget(null);
  };

  const dotsWidth = spaceCarouselWidth(shell.data.spaces, activeSpaceId);

  return (
    <aside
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
            title="Hide sidebar (⌘S)"
            aria-label="Hide sidebar"
            onClick={() => void shell.setSidebarCollapsed(true)}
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
          {/* 2a. Address Capsule (shows host only; press opens Command Palette) */}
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
                style={{ color: urlInfo.security === "http" ? "var(--warning)" : undefined }}
              >
                <ShellIcon
                  name={urlInfo.security === "https" ? "lock" : urlInfo.security === "http" ? "shield" : "globe"}
                  size={12}
                />
              </span>
            </button>

            <button
              type="button"
              className="zan-address-trigger"
              aria-label="Address bar"
              onClick={() =>
                shell.setOverlay({
                  kind: "palette",
                  mode: "omnibox",
                  initialQuery: activeTab?.url === "chrome://newtab/" ? "" : activeTab?.url || "",
                })
              }
            >
              <span className="zan-address-host">{urlInfo.host || "Search or enter URL"}</span>
              {shell.activeZoom !== 100 && (
                <span className="zan-address-zoom-pill">{shell.activeZoom}%</span>
              )}
            </button>

            {addressHovered && (
              <div className="zan-address-hover-actions">
                <button
                  type="button"
                  className="zan-capsule-btn"
                  title="Copy clean URL (⇧⌘C)"
                  aria-label="Copy clean URL"
                  onClick={() => void shell.copyCleanUrl()}
                >
                  <span className="zan-capsule-btn-face">
                    <ShellIcon name="copy" size={13} />
                  </span>
                </button>
                <button
                  type="button"
                  className={`zan-capsule-btn${shell.isBookmarked ? " is-starred" : ""}`}
                  title={shell.isBookmarked ? "Remove bookmark" : "Bookmark this page (⌘D)"}
                  aria-label="Bookmark this page"
                  onClick={shell.toggleBookmarkActive}
                >
                  <span className="zan-capsule-btn-face">
                    <ShellIcon name="star" size={13} filled={shell.isBookmarked} />
                  </span>
                </button>
                <button
                  type="button"
                  className={`zan-capsule-btn${shell.activeBoost ? " is-boosted" : ""}`}
                  title="Customize site style (Boost)"
                  aria-label="Boost"
                  onClick={() =>
                    shell.setOverlay({
                      kind: "boosts",
                      host: shell.activeHost || "notes.example.com",
                    })
                  }
                >
                  <span className="zan-capsule-btn-face">
                    <ShellIcon name="sparkles" size={13} />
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

          {/* 2b. Favorites Grid (up to 4 per row) */}
          {shell.data.favorites.length > 0 && (
            <div
              className={`zan-favorites-grid${dropTarget?.kind === "favorites" ? " is-drop-target" : ""}`}
              onDragOver={(e) => {
                e.preventDefault();
                setDropTarget({ kind: "favorites" });
              }}
              onDragLeave={() => setDropTarget((cur) => (cur?.kind === "favorites" ? null : cur))}
              onDrop={(e) => {
                e.preventDefault();
                void commitDrop({ kind: "favorites" });
              }}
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
                    onClick={() => void shell.selectFavorite(fav)}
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
                    role="button"
                    tabIndex={0}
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
                    onDragOver={(e) => {
                      e.preventDefault();
                      setDropTarget({ kind: "folder", folderId: folder.id });
                    }}
                    onDragLeave={() => setDropTarget((cur) => (cur?.kind === "folder" && cur.folderId === folder.id ? null : cur))}
                    onDrop={(e) => {
                      e.preventDefault();
                      void commitDrop({ kind: "folder", folderId: folder.id });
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

                  {!folder.collapsed &&
                    children.map((tab) => (
                      <TabRow
                        key={tab.id}
                        tab={tab}
                        shell={shell}
                        indented
                        isDragging={draggingTabId === tab.id}
                        isDropBefore={dropTarget?.kind === "folder" && dropTarget.folderId === folder.id && false}
                        onDragStart={handleDragStart(tab.id)}
                        onDragEnd={handleDragEnd}
                        onDragOver={(e) => {
                          e.preventDefault();
                          setDropTarget({ kind: "folder", folderId: folder.id });
                        }}
                        onDrop={(e) => {
                          e.preventDefault();
                          void commitDrop({ kind: "folder", folderId: folder.id });
                        }}
                        onHover={(y) => scheduleHoverPreview(tab, y)}
                        onLeave={() => scheduleHoverPreview(null, 0)}
                      />
                    ))}
                </div>
              );
            })}

            {/* Top-level Pinned Tabs */}
            {pinnedTabs.map((tab) => (
              <TabRow
                key={tab.id}
                tab={tab}
                shell={shell}
                isDragging={draggingTabId === tab.id}
                isDropBefore={dropTarget?.kind === "pinned" && dropTarget.beforeTabId === tab.id}
                onDragStart={handleDragStart(tab.id)}
                onDragEnd={handleDragEnd}
                onDragOver={(e) => {
                  e.preventDefault();
                  setDropTarget({ kind: "pinned", beforeTabId: tab.id });
                }}
                onDrop={(e) => {
                  e.preventDefault();
                  void commitDrop({ kind: "pinned", beforeTabId: tab.id });
                }}
                onHover={(y) => scheduleHoverPreview(tab, y)}
                onLeave={() => scheduleHoverPreview(null, 0)}
              />
            ))}

            {/* Today Divider (hover reveals Clear button; drop above pins tab) */}
            <div
              className={`zan-today-divider${dividerHovered && todayClearable > 0 ? " has-clear" : ""}`}
              onMouseEnter={() => setDividerHovered(true)}
              onMouseLeave={() => setDividerHovered(false)}
              onDragOver={(e) => {
                e.preventDefault();
                const rect = e.currentTarget.getBoundingClientRect();
                setDropTarget(e.clientY < rect.top + rect.height / 2 ? { kind: "pinned" } : { kind: "today" });
              }}
              onDrop={(e) => {
                e.preventDefault();
                void commitDrop(dropTarget);
              }}
            >
              {dropTarget?.kind === "pinned" && dropTarget.beforeTabId === undefined && (
                <span className="zan-drop-line is-top" />
              )}
              <span className="zan-today-label">Today</span>
              <span className="zan-today-rule" />
              {dividerHovered && todayClearable > 0 && (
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

            {/* + New tab row */}
            <button
              type="button"
              className="zan-row"
              onClick={() => void shell.createTab()}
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
                isDragging={draggingTabId === tab.id}
                isDropBefore={dropTarget?.kind === "today" && dropTarget.beforeTabId === tab.id}
                onDragStart={handleDragStart(tab.id)}
                onDragEnd={handleDragEnd}
                onDragOver={(e) => {
                  e.preventDefault();
                  setDropTarget({ kind: "today", beforeTabId: tab.id });
                }}
                onDrop={(e) => {
                  e.preventDefault();
                  void commitDrop({ kind: "today", beforeTabId: tab.id });
                }}
                onHover={(y) => scheduleHoverPreview(tab, y)}
                onLeave={() => scheduleHoverPreview(null, 0)}
              />
            ))}
          </div>

          {/* 2d. Mini Media Player (Arc Now Playing card) */}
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
                title="Customize Space theme"
                onClick={() =>
                  shell.activeSpace && shell.setOverlay({ kind: "spaceTheme", spaceId: shell.activeSpace.id })
                }
              >
                <span className="zan-space-name-text">{shell.activeSpace?.name || "Work"}</span>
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
                onClick={() => shell.setOverlay({ kind: "palette", mode: "tabSearch" })}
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
    </aside>
  );
}

interface TabRowProps {
  tab: ShellTab;
  shell: ZanShellStore;
  indented?: boolean;
  isDragging: boolean;
  isDropBefore: boolean;
  onDragStart: (e: React.DragEvent) => void;
  onDragEnd: () => void;
  onDragOver: (e: React.DragEvent) => void;
  onDrop: (e: React.DragEvent) => void;
  onHover: (y: number) => void;
  onLeave: () => void;
}

function TabRow({
  tab,
  shell,
  indented = false,
  isDragging,
  isDropBefore,
  onDragStart,
  onDragEnd,
  onDragOver,
  onDrop,
  onHover,
  onLeave,
}: TabRowProps) {
  const [hovered, setHovered] = useState(false);
  const title = tab.title || shellUrlParts(tab.url).host || "New Tab";

  return (
    <div
      role="listitem"
      draggable
      tabIndex={0}
      aria-current={tab.active ? "page" : undefined}
      className={[
        "zan-row",
        tab.active ? "is-active" : "",
        indented ? "is-indented" : "",
        hovered ? "has-hover-close" : "",
        tab.playingAudio ? "has-audio" : "",
        isDragging ? "is-dragging" : "",
      ]
        .filter(Boolean)
        .join(" ")}
      onMouseEnter={(e) => {
        setHovered(true);
        onHover(e.currentTarget.getBoundingClientRect().top);
      }}
      onMouseLeave={() => {
        setHovered(false);
        onLeave();
      }}
      onMouseDown={(e) => {
        if (e.button === 1) {
          e.preventDefault();
          void shell.closeTab(tab.id);
        }
      }}
      onClick={() => {
        onLeave();
        void shell.activateTab(tab.id);
      }}
      onKeyDown={(e) => {
        if (e.key === "Enter" || e.key === " ") {
          e.preventDefault();
          void shell.activateTab(tab.id);
        }
      }}
      onContextMenu={(e) => {
        e.preventDefault();
        onLeave();
        shell.setOverlay({
          kind: "tabContext",
          anchor: { x: e.clientX, y: e.clientY, tabId: tab.id },
        });
      }}
      onDragStart={onDragStart}
      onDragEnd={onDragEnd}
      onDragOver={onDragOver}
      onDrop={onDrop}
    >
      {isDropBefore && <span className="zan-drop-line is-top" />}

      {tab.splitId && <span className="zan-split-pill" title="In split view" />}

      <SiteTile url={tab.url} size={16} loading={tab.loading} isNativeHost={shell.isNativeHost} />

      <span className="zan-row-title-wrap">
        <span className="zan-row-title">{title}</span>
      </span>

      {tab.playingAudio && (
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
      {hovered && (
        <button
          type="button"
          className="zan-row-action-btn is-close"
          title={`Close ${title}`}
          aria-label={`Close ${title}`}
          onClick={(e) => {
            e.stopPropagation();
            onLeave();
            void shell.closeTab(tab.id);
          }}
        >
          <span className="zan-row-action-face">
            <ShellIcon name="close" size={12} />
          </span>
        </button>
      )}
    </div>
  );
}
