import React, { useCallback, useEffect, useMemo, useRef, useState } from "react";
import type { FolderItem, SavedPinItem, ShellTab } from "../core/types";
import { canonicalUrlKey } from "../core/arcImport";
import type { ZanShellStore } from "../core/store";
import { isPeekableUrl } from "../core/peek";
import { formatShortcutBinding } from "../core/shortcuts";
import { isBlankOrNewTabUrl, shellUrlParts } from "../core/theme";
import { spaceCarouselWidth, spaceDotMetrics } from "../core/spaceDots";
import { clampDragGhostX, computeTabDropTarget, type TabDropTarget } from "../core/tabDrag";
import { computeTopRowCaptionPadding } from "../core/updateStatus";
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

type DropTarget = TabDropTarget;

interface PointerDragState {
  tab: ShellTab;
  pointerId: number;
  startX: number;
  startY: number;
  curX: number;
  curY: number;
  originLeft: number;
  originTop: number;
  originWidth: number;
  active: boolean;
  returning: boolean;
  tearOff?: boolean;
}

const TAB_DRAG_SLOP = 4;
const TAB_TEAR_OFF_MARGIN = 56;
const SPACE_SWIPE_IDLE_MS = 160;

function parseTabUnreadTitle(raw: string): { displayTitle: string; unreadCount: string | null } {
  const m = raw.match(/^\((\d{1,3}\+?)\)\s+(.+)$/);
  if (!m) return { displayTitle: raw, unreadCount: null };
  return { displayTitle: m[2], unreadCount: m[1] };
}

export function Sidebar({ shell, sidebarOnly, showTrafficLights, onHoverTab }: SidebarProps) {
  const [addressHovered, setAddressHovered] = useState(false);
  const [dividerHovered, setDividerHovered] = useState(false);
  const [miniHovered, setMiniHovered] = useState(false);
  const [drag, setDrag] = useState<PointerDragState | null>(null);
  const [dropTarget, setDropTarget] = useState<DropTarget>(null);
  const [closingStage, setClosingStage] = useState<Record<number, "fade" | "collapse">>({});

  const dragRef = useRef<PointerDragState | null>(null);
  const dragCaptureElRef = useRef<HTMLElement | null>(null);
  const dropRef = useRef<DropTarget>(null);
  const sidebarRef = useRef<HTMLElement>(null);
  const scrollAreaRef = useRef<HTMLDivElement>(null);
  const autoScrollRafRef = useRef<number | null>(null);
  const hoverTimerRef = useRef<number | null>(null);
  const suppressClickRef = useRef<boolean>(false);
  const pointerDownRef = useRef<boolean>(false);
  const navHoldTimerRef = useRef<number | null>(null);
  const suppressNavClickRef = useRef<boolean>(false);
  const spaceSwipeLockedRef = useRef<boolean>(false);
  const lastHorizontalWheelTsRef = useRef<number>(0);

  const clearNavHoldTimer = useCallback(() => {
    if (navHoldTimerRef.current !== null) {
      window.clearTimeout(navHoldTimerRef.current);
      navHoldTimerRef.current = null;
    }
  }, []);

  const endNavHold = useCallback(() => {
    clearNavHoldTimer();
    if (suppressNavClickRef.current) {
      window.setTimeout(() => {
        suppressNavClickRef.current = false;
      }, 0);
    }
  }, [clearNavHoldTimer]);

  useEffect(() => () => clearNavHoldTimer(), [clearNavHoldTimer]);

  const openNavHistoryAt = useCallback(
    (direction: "back" | "forward", anchor: { x: number; y: number }) => {
      if (!shell.hasNavHistoryHost) return;
      shell.setOverlay({ kind: "navHistory", direction, anchor });
    },
    [shell],
  );

  const startNavHold = useCallback(
    (direction: "back" | "forward") => (e: React.PointerEvent<HTMLButtonElement>) => {
      if (e.button !== 0 || !shell.hasNavHistoryHost) return;
      clearNavHoldTimer();
      suppressNavClickRef.current = false;
      const rect = e.currentTarget.getBoundingClientRect();
      navHoldTimerRef.current = window.setTimeout(() => {
        navHoldTimerRef.current = null;
        suppressNavClickRef.current = true;
        window.addEventListener(
          "pointerup",
          () => {
            window.setTimeout(() => {
              suppressNavClickRef.current = false;
            }, 0);
          },
          { once: true },
        );
        openNavHistoryAt(direction, { x: rect.left, y: rect.bottom + 4 });
      }, 420);
    },
    [shell.hasNavHistoryHost, clearNavHoldTimer, openNavHistoryAt],
  );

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

  const spaceSavedPins = useMemo(
    () => (shell.data.savedPins || []).filter((p) => p.spaceId === activeSpaceId),
    [shell.data.savedPins, activeSpaceId],
  );

  const todayClearable = useMemo(
    () => todayTabs.filter((t) => !t.active && !t.playingAudio && !t.inPip && !t.splitId).length,
    [todayTabs],
  );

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

  const releaseDragCapture = useCallback((pointerId?: number) => {
    const el = dragCaptureElRef.current;
    dragCaptureElRef.current = null;
    if (el && pointerId !== undefined) {
      try {
        if (typeof el.hasPointerCapture !== "function" || el.hasPointerCapture(pointerId)) {
          el.releasePointerCapture(pointerId);
        }
      } catch {
        // Element may already be detached or capture already released.
      }
    }
    if (autoScrollRafRef.current !== null) {
      window.cancelAnimationFrame(autoScrollRafRef.current);
      autoScrollRafRef.current = null;
    }
    if (typeof document !== "undefined") {
      document.body.style.cursor = "";
    }
  }, []);

  // Hit-test pointer position against sidebar drop zones
  const computeDropTarget = useCallback((clientX: number, clientY: number, heldTabId: number): DropTarget => {
    const sb = sidebarRef.current;
    if (!sb) return null;
    const sbRect = sb.getBoundingClientRect();
    const favEl = sb.querySelector<HTMLElement>("[data-drop-favorites]");
    const favRect = favEl ? favEl.getBoundingClientRect() : null;
    const folders = Array.from(sb.querySelectorAll<HTMLElement>("[data-drop-folder]")).map((el) => {
      const r = el.getBoundingClientRect();
      return { folderId: el.dataset.dropFolder || "", top: r.top, bottom: r.bottom };
    });
    const rows = Array.from(sb.querySelectorAll<HTMLElement>("[data-drop-tab]")).map((el) => {
      const r = el.getBoundingClientRect();
      const rawContainer = el.dataset.dropContainer;
      const container: "folder" | "pinned" | "today" =
        rawContainer === "folder" || rawContainer === "pinned" ? rawContainer : "today";
      return {
        tabId: Number(el.dataset.dropTab),
        container,
        folderId: el.dataset.dropFolderId || undefined,
        top: r.top,
        bottom: r.bottom,
      };
    });
    const divEl = sb.querySelector<HTMLElement>("[data-drop-divider]");
    const dividerRect = divEl ? divEl.getBoundingClientRect() : null;

    return computeTabDropTarget({
      clientX,
      clientY,
      heldTabId,
      sidebarRect: { left: sbRect.left, right: sbRect.right },
      favoritesRect: favRect ? { top: favRect.top, bottom: favRect.bottom } : null,
      folders,
      rows,
      dividerRect: dividerRect ? { top: dividerRect.top, bottom: dividerRect.bottom } : null,
    });
  }, []);

  // Cancel drag with smooth 100ms ease-home
  const cancelDragHome = useCallback(() => {
    const cur = dragRef.current;
    releaseDragCapture(cur?.pointerId);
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
  }, [releaseDragCapture]);

  // Global pointer listeners while dragging a tab
  useEffect(() => {
    const stepAutoScroll = () => {
      autoScrollRafRef.current = null;
      const cur = dragRef.current;
      const scrollEl = scrollAreaRef.current;
      if (!cur || !cur.active || cur.returning || !scrollEl) return;
      const r = scrollEl.getBoundingClientRect();
      const edge = 28;
      let delta = 0;
      if (cur.curY < r.top + edge && scrollEl.scrollTop > 0) {
        delta = -Math.max(2, Math.round(((r.top + edge - cur.curY) / edge) * 9));
      } else if (
        cur.curY > r.bottom - edge &&
        scrollEl.scrollTop + scrollEl.clientHeight < scrollEl.scrollHeight
      ) {
        delta = Math.max(2, Math.round(((cur.curY - (r.bottom - edge)) / edge) * 9));
      }
      if (delta !== 0) {
        scrollEl.scrollTop += delta;
        const target = computeDropTarget(cur.curX, cur.curY, cur.tab.id);
        dropRef.current = target;
        setDropTarget(target);
        autoScrollRafRef.current = window.requestAnimationFrame(stepAutoScroll);
      }
    };

    const onMove = (e: PointerEvent) => {
      const cur = dragRef.current;
      if (!cur || cur.returning || e.pointerId !== cur.pointerId) return;
      const dx = e.clientX - cur.startX;
      const dy = e.clientY - cur.startY;
      let active = cur.active;
      if (!active && Math.hypot(dx, dy) >= TAB_DRAG_SLOP) {
        active = true;
        suppressClickRef.current = true;
        scheduleHoverPreview(null, 0);
        const cap = dragCaptureElRef.current;
        if (cap) {
          try {
            cap.setPointerCapture(cur.pointerId);
          } catch {
            // ignore if pointer capture is unavailable
          }
        }
        if (typeof document !== "undefined") {
          document.body.style.cursor = "grabbing";
        }
      }
      const sbRect = sidebarRef.current?.getBoundingClientRect();
      const canTearOff =
        shell.hasTabTearOffHost &&
        (shell.snapshot?.tabs.length ?? 0) > 1 &&
        Boolean(
          sbRect && (e.clientX > sbRect.right + TAB_TEAR_OFF_MARGIN || e.clientX < sbRect.left - TAB_TEAR_OFF_MARGIN),
        );
      const next: PointerDragState = { ...cur, curX: e.clientX, curY: e.clientY, active, tearOff: active && canTearOff };
      dragRef.current = next;
      if (active) {
        setDrag(next);
        const target = canTearOff ? null : computeDropTarget(e.clientX, e.clientY, cur.tab.id);
        dropRef.current = target;
        setDropTarget(target);
        if (!canTearOff && autoScrollRafRef.current === null && scrollAreaRef.current) {
          const r = scrollAreaRef.current.getBoundingClientRect();
          if (e.clientY < r.top + 28 || e.clientY > r.bottom - 28) {
            autoScrollRafRef.current = window.requestAnimationFrame(stepAutoScroll);
          }
        }
      }
    };

    const onUp = (e: PointerEvent) => {
      const cur = dragRef.current;
      if (cur && e.pointerId !== cur.pointerId) return;
      pointerDownRef.current = false;
      releaseDragCapture(cur?.pointerId);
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
      if (cur.tearOff) {
        dragRef.current = null;
        dropRef.current = null;
        setDrag(null);
        setDropTarget(null);
        void shell.detachTabToNewWindow(cur.tab.id);
      } else if (target) {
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
      releaseDragCapture(dragRef.current?.pointerId);
      window.removeEventListener("pointermove", onMove);
      window.removeEventListener("pointerup", onUp);
      window.removeEventListener("pointercancel", onUp);
      window.removeEventListener("keydown", onKeyDown, true);
    };
  }, [computeDropTarget, cancelDragHome, releaseDragCapture, scheduleHoverPreview, shell]);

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
    dragCaptureElRef.current = e.currentTarget;
    const rect = e.currentTarget.getBoundingClientRect();
    dragRef.current = {
      tab,
      pointerId: e.pointerId,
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
      onWheel={(e) => {
        if (shell.sidebarMode !== "tabs" || shell.data.spaces.length < 2) return;
        const absX = Math.abs(e.deltaX);
        const absY = Math.abs(e.deltaY);
        if (absX < 8 || absX <= absY * 1.5) return;
        // Compare native event timestamps (immune to main-thread re-render jank):
        // unlock only after a genuine pause > SPACE_SWIPE_IDLE_MS between horizontal events.
        const ts = e.timeStamp;
        if (lastHorizontalWheelTsRef.current === 0 || ts - lastHorizontalWheelTsRef.current > SPACE_SWIPE_IDLE_MS) {
          spaceSwipeLockedRef.current = false;
        }
        lastHorizontalWheelTsRef.current = ts;
        if (spaceSwipeLockedRef.current || absX < 32) return;
        const curIdx = shell.data.spaces.findIndex((s) => s.id === activeSpaceId);
        if (curIdx < 0) return;
        const nextIdx = e.deltaX > 0 ? curIdx + 1 : curIdx - 1;
        if (nextIdx >= 0 && nextIdx < shell.data.spaces.length) {
          spaceSwipeLockedRef.current = true;
          shell.selectSpace(shell.data.spaces[nextIdx].id);
        }
      }}
    >
      {/* 1. Top Navigation Row (40pt) */}
      {(() => {
        const { hasCaptionInset, paddingLeft } = computeTopRowCaptionPadding({
          showTrafficLights,
          captionInset: shell.snapshot?.sidebar.captionInset,
        });
        return (
          <div
            className={`zan-top-row${hasCaptionInset ? " has-caption-inset" : ""}`}
            style={paddingLeft > 0 ? { paddingLeft } : undefined}
          >
            {showTrafficLights && (
              <div className="zan-traffic-lights" aria-hidden="true">
                <span className="zan-tl red" />
                <span className="zan-tl yellow" />
                <span className="zan-tl green" />
              </div>
            )}

        <div className="zan-nav-group">
          {(() => {
            const isMac = typeof navigator !== "undefined" && /Mac|iPhone|iPad/i.test(navigator.platform || navigator.userAgent);
            const sbHint = formatShortcutBinding(shell.shortcuts.toggle_sidebar, isMac);
            const sbTitle = shell.snapshot?.sidebar.collapsed
              ? sbHint ? `Show sidebar (${sbHint})` : "Show sidebar"
              : sbHint ? `Hide sidebar (${sbHint})` : "Hide sidebar";
            return (
              <button
                type="button"
                className="zan-frame-icon-btn"
                title={sbTitle}
                aria-label={shell.snapshot?.sidebar.collapsed ? "Show sidebar" : "Hide sidebar"}
                onClick={() => void shell.setSidebarCollapsed(!(shell.snapshot?.sidebar.collapsed ?? false))}
              >
                <span className="zan-frame-icon-face">
                  <ShellIcon name="panel-left" size={16} />
                </span>
              </button>
            );
          })()}
          <button
            type="button"
            className="zan-frame-icon-btn"
            title={shell.hasNavHistoryHost ? "Back (⌘[, hold or right-click for history)" : "Back (⌘[)"}
            aria-label="Back"
            disabled={shell.hasTabMetaHost && activeTab?.canGoBack === false}
            onPointerDown={startNavHold("back")}
            onPointerUp={endNavHold}
            onPointerLeave={clearNavHoldTimer}
            onPointerCancel={endNavHold}
            onContextMenu={(e) => {
              if (!shell.hasNavHistoryHost) return;
              e.preventDefault();
              clearNavHoldTimer();
              const rect = e.currentTarget.getBoundingClientRect();
              openNavHistoryAt("back", { x: rect.left, y: rect.bottom + 4 });
            }}
            onClick={(e) => {
              if (e.detail > 0 && suppressNavClickRef.current) {
                suppressNavClickRef.current = false;
                return;
              }
              suppressNavClickRef.current = false;
              void shell.executeCommand("back");
            }}
          >
            <span className="zan-frame-icon-face">
              <ShellIcon name="chevron-left" size={16} />
            </span>
          </button>
          <button
            type="button"
            className="zan-frame-icon-btn zan-top-row-forward"
            title={shell.hasNavHistoryHost ? "Forward (⌘], hold or right-click for history)" : "Forward (⌘])"}
            aria-label="Forward"
            disabled={shell.hasTabMetaHost && activeTab?.canGoForward === false}
            onPointerDown={startNavHold("forward")}
            onPointerUp={endNavHold}
            onPointerLeave={clearNavHoldTimer}
            onPointerCancel={endNavHold}
            onContextMenu={(e) => {
              if (!shell.hasNavHistoryHost) return;
              e.preventDefault();
              clearNavHoldTimer();
              const rect = e.currentTarget.getBoundingClientRect();
              openNavHistoryAt("forward", { x: rect.left, y: rect.bottom + 4 });
            }}
            onClick={(e) => {
              if (e.detail > 0 && suppressNavClickRef.current) {
                suppressNavClickRef.current = false;
                return;
              }
              suppressNavClickRef.current = false;
              void shell.executeCommand("forward");
            }}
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
              className={`zan-frame-icon-btn zan-top-row-split${activeTab?.splitId ? " is-active" : ""}`}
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
                className="zan-frame-icon-btn zan-top-row-hot-reload"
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
        );
      })()}

      {/* 1b. Persistent Incognito / Guest session indicator */}
      {(shell.snapshot?.window?.incognito ||
        shell.snapshot?.profile?.isIncognito ||
        shell.snapshot?.window?.guest ||
        shell.snapshot?.profile?.isGuest) && (
        <div
          className="zan-session-badge"
          role="status"
          aria-label={
            shell.snapshot?.window?.guest || shell.snapshot?.profile?.isGuest
              ? "Guest window"
              : "Incognito window"
          }
        >
          <ShellIcon name="lock" size={12} />
          <span>
            {shell.snapshot?.window?.guest || shell.snapshot?.profile?.isGuest
              ? "Guest"
              : "Incognito"}
          </span>
        </div>
      )}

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

            {shell.pwaInstallable && (
              <button
                type="button"
                className="zan-address-pwa-pill"
                title="Install app (PWA)"
                aria-label="Install app"
                onClick={(e) => {
                  e.stopPropagation();
                  void shell.installPwa();
                }}
              >
                <ShellIcon name="download" size={11} />
              </button>
            )}

            {shell.hasPopupBlockerHost && (activeTab?.blockedPopupCount ?? 0) > 0 && (
              <button
                type="button"
                className="zan-address-popup-pill"
                title={`${activeTab?.blockedPopupCount} blocked ${activeTab?.blockedPopupCount === 1 ? "pop-up" : "pop-ups"}`}
                aria-label={`${activeTab?.blockedPopupCount} blocked pop-ups`}
                onClick={(e) => {
                  e.stopPropagation();
                  shell.setOverlay(
                    shell.overlay.kind === "blockedPopups" ? { kind: "none" } : { kind: "blockedPopups" },
                  );
                }}
              >
                <ShellIcon name="alert-triangle" size={11} />
                <span>{activeTab?.blockedPopupCount}</span>
              </button>
            )}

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
                const favKey = canonicalUrlKey(fav.url);
                const matchedTab = shell.tabs.find(
                  (t) => t.id === fav.tabId || canonicalUrlKey(t.url) === favKey,
                );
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
          <div ref={scrollAreaRef} className="zan-tab-scroll" role="list" aria-label="Tabs">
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

                  {/* Smooth Grid Accordion for folder children (live tabs + persisted saved pins) */}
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
                          isDropAfter={false}
                          suppressClickRef={suppressClickRef}
                          onPointerDown={startTabPointerDown(tab)}
                          onClosePointer={() => closeTabAnimated(tab.id)}
                          onHover={(y) => scheduleHoverPreview(tab, y)}
                          onLeave={() => scheduleHoverPreview(null, 0)}
                        />
                      ))}
                      {spaceSavedPins
                        .filter(
                          (pin: SavedPinItem) =>
                            pin.folderId === folder.id &&
                            !children.some((t) => canonicalUrlKey(t.url) === canonicalUrlKey(pin.url)),
                        )
                        .map((pin: SavedPinItem) => (
                          <div
                            key={pin.id}
                            role="button"
                            tabIndex={0}
                            className="zan-row is-indented is-saved-pin"
                            title={`${pin.title}\n${pin.url}`}
                            onClick={() => void shell.openSavedPin(pin)}
                            onKeyDown={(e) => {
                              if (e.key === "Enter" || e.key === " ") {
                                e.preventDefault();
                                void shell.openSavedPin(pin);
                              }
                            }}
                          >
                            <SiteTile url={pin.url} size={16} isNativeHost={shell.isNativeHost} />
                            <span className="zan-row-title-wrap">
                              <span className="zan-row-title">{pin.title}</span>
                            </span>
                            <button
                              type="button"
                              className="zan-row-close"
                              title="Remove saved pin"
                              aria-label={`Remove ${pin.title}`}
                              onClick={(e) => {
                                e.stopPropagation();
                                shell.removeSavedPin(pin.id);
                              }}
                            >
                              <ShellIcon name="close" size={12} />
                            </button>
                          </div>
                        ))}
                    </div>
                  </div>
                </div>
              );
            })}

            {/* Top-level Pinned Tabs (live + persisted saved pins) */}
            {pinnedTabs.map((tab) => (
              <TabRow
                key={tab.id}
                tab={tab}
                shell={shell}
                container="pinned"
                closingPhase={closingStage[tab.id]}
                isHeld={Boolean(drag?.active && drag.tab.id === tab.id)}
                isDropBefore={
                  dropTarget?.kind === "pinned" &&
                  dropTarget.indicatorTabId === tab.id &&
                  dropTarget.indicatorEdge === "before"
                }
                isDropAfter={
                  dropTarget?.kind === "pinned" &&
                  dropTarget.indicatorTabId === tab.id &&
                  dropTarget.indicatorEdge === "after"
                }
                suppressClickRef={suppressClickRef}
                onPointerDown={startTabPointerDown(tab)}
                onClosePointer={() => closeTabAnimated(tab.id)}
                onHover={(y) => scheduleHoverPreview(tab, y)}
                onLeave={() => scheduleHoverPreview(null, 0)}
              />
            ))}
            {spaceSavedPins
              .filter(
                (pin: SavedPinItem) =>
                  (!pin.folderId || !folderIds.has(pin.folderId)) &&
                  !pinnedTabs.some((t) => canonicalUrlKey(t.url) === canonicalUrlKey(pin.url)) &&
                  !shell.data.favorites.some((f) => canonicalUrlKey(f.url) === canonicalUrlKey(pin.url)),
              )
              .map((pin: SavedPinItem) => (
                <div
                  key={pin.id}
                  role="button"
                  tabIndex={0}
                  className="zan-row is-saved-pin"
                  title={`${pin.title}\n${pin.url}`}
                  onClick={() => void shell.openSavedPin(pin)}
                  onKeyDown={(e) => {
                    if (e.key === "Enter" || e.key === " ") {
                      e.preventDefault();
                      void shell.openSavedPin(pin);
                    }
                  }}
                >
                  <SiteTile url={pin.url} size={16} isNativeHost={shell.isNativeHost} />
                  <span className="zan-row-title-wrap">
                    <span className="zan-row-title">{pin.title}</span>
                  </span>
                  <button
                    type="button"
                    className="zan-row-close"
                    title="Remove saved pin"
                    aria-label={`Remove ${pin.title}`}
                    onClick={(e) => {
                      e.stopPropagation();
                      shell.removeSavedPin(pin.id);
                    }}
                  >
                    <ShellIcon name="close" size={12} />
                  </button>
                </div>
              ))}

            {/* Today Divider (hover reveals Clear button; drop above pins tab) */}
            <div
              data-drop-divider="true"
              className={`zan-today-divider${dividerHovered && todayClearable > 0 && !drag?.active ? " has-clear" : ""}`}
              onMouseEnter={() => setDividerHovered(true)}
              onMouseLeave={() => setDividerHovered(false)}
            >
              {dropTarget?.kind === "pinned" && dropTarget.indicatorTabId === undefined && (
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
                isDropBefore={
                  dropTarget?.kind === "today" &&
                  dropTarget.indicatorTabId === tab.id &&
                  dropTarget.indicatorEdge === "before"
                }
                isDropAfter={
                  dropTarget?.kind === "today" &&
                  dropTarget.indicatorTabId === tab.id &&
                  dropTarget.indicatorEdge === "after"
                }
                suppressClickRef={suppressClickRef}
                onPointerDown={startTabPointerDown(tab)}
                onClosePointer={() => closeTabAnimated(tab.id)}
                onHover={(y) => scheduleHoverPreview(tab, y)}
                onLeave={() => scheduleHoverPreview(null, 0)}
              />
            ))}

            {/* Blank area below Today tabs acts as native OS window drag handle */}
            <div className="zan-sidebar-drag-spacer" aria-hidden="true" />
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
                  {shell.hasPipControlsHost && (
                    <button
                      type="button"
                      className={`zan-capsule-btn${shell.miniPlayer.inPip ? " is-active" : ""}`}
                      title={shell.miniPlayer.inPip ? "Exit Picture-in-Picture" : "Picture-in-Picture"}
                      aria-label={shell.miniPlayer.inPip ? "Exit Picture-in-Picture" : "Picture-in-Picture"}
                      aria-pressed={shell.miniPlayer.inPip}
                      onClick={() => void shell.toggleTabPictureInPicture(shell.miniPlayer.tabId)}
                    >
                      <span className="zan-capsule-btn-face">
                        <ShellIcon name="pip" size={14} />
                      </span>
                    </button>
                  )}
                </div>
                <div className="zan-mini-player-track">
                  <div className="zan-mini-player-fill" style={{ width: `${Math.round(shell.miniPlayer.progress * 100)}%` }} />
                </div>
              </div>
            </div>
          )}

          <UpdateBanner status={shell.updateStatus} />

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
          className={`zan-tab-drag-ghost${drag.returning ? " is-returning" : ""}${drag.tearOff ? " is-tear-off" : ""}`}
          style={{
            left: drag.originLeft,
            top: drag.originTop,
            width: drag.originWidth,
            transform: `translate3d(${drag.returning ? 0 : clampDragGhostX(drag.curX - drag.startX)}px, ${drag.curY - drag.startY}px, 0)`,
          }}
        >
          <SiteTile url={drag.tab.url} size={16} isNativeHost={shell.isNativeHost} />
          <span className="zan-row-title-wrap">
            <span className="zan-row-title">{drag.tab.title || shellUrlParts(drag.tab.url).host || "New Tab"}</span>
          </span>
          {drag.tearOff && <span className="zan-tearoff-badge">New window</span>}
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
  isDropAfter: boolean;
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
  isDropAfter,
  suppressClickRef,
  onPointerDown,
  onClosePointer,
  onHover,
  onLeave,
}: TabRowProps) {
  const [hovered, setHovered] = useState(false);
  const rawTitle = tab.title || shellUrlParts(tab.url).host || "New Tab";
  const { displayTitle: title, unreadCount } = parseTabUnreadTitle(rawTitle);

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
          draggable={false}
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
          {isDropAfter && <span className="zan-drop-line is-bottom" />}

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

          {unreadCount && !hovered && !isHeld && (
            <span className="zan-tab-unread-badge" aria-label={`${unreadCount} unread`}>
              {unreadCount}
            </span>
          )}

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
