import React, { useEffect, useMemo, useState } from "react";
import { useZanShell } from "./core/store";
import {
  buildSpaceFrameBackground,
  getGrainTileDataUrl,
  isBlankOrNewTabUrl,
  shellFavoriteActiveRing,
  shellSpaceFrameStops,
} from "./core/theme";
import type { ShellTab } from "./core/types";
import { Sidebar } from "./components/Sidebar";
import { CommandPalette } from "./components/CommandPalette";
import { SettingsModal } from "./components/SettingsModal";
import { ShellOverlays } from "./components/Overlays";
import { PageStage } from "./components/PageStage";
import { ShellIcon } from "./components/Icons";
import { GLOBAL_BROWSER_SHORTCUTS, matchesShortcutEvent } from "./core/shortcuts";

export function App() {
  const shell = useZanShell();
  const [built, setBuilt] = useState(false);
  const [viewportW, setViewportW] = useState<number>(() =>
    typeof window !== "undefined" ? window.innerWidth : 1280,
  );
  const [previewSidebarOnly, setPreviewSidebarOnly] = useState<boolean>(() => {
    if (typeof window === "undefined") return false;
    const params = new URLSearchParams(window.location.search);
    return params.get("mode") === "sidebar";
  });
  const [hoveredTab, setHoveredTab] = useState<{ tab: ShellTab; y: number } | null>(null);

  const isMac = useMemo(
    () => typeof navigator !== "undefined" && /Mac|iPhone|iPad/i.test(navigator.platform || navigator.userAgent),
    [],
  );

  // Mark frame as built after first paint so initial mount is 0ms instant (epistemic silence)
  // while every subsequent user interaction plays calibrated Farview motion.
  useEffect(() => {
    const id = window.requestAnimationFrame(() => setBuilt(true));
    return () => window.cancelAnimationFrame(id);
  }, []);

  // Only split needs async host toggle when requested via ?view=split
  useEffect(() => {
    if (typeof window === "undefined") return;
    const viewParam = new URLSearchParams(window.location.search).get("view");
    if (viewParam === "split" && shell.snapshot && !shell.activeTab?.splitId) {
      void shell.toggleSplit();
    }
    // eslint-disable-next-line react-hooks/exhaustive-deps
  }, [shell.snapshot !== null]);

  useEffect(() => {
    if (typeof window === "undefined") return;
    const onResize = () => setViewportW(window.innerWidth);
    window.addEventListener("resize", onResize);
    return () => window.removeEventListener("resize", onResize);
  }, []);

  // Global keyboard shortcuts matching Farview Shell 3
  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      if (e.isComposing) return;
      if (shell.overlay.kind === "settings") return;
      const meta = isMac ? e.metaKey : e.ctrlKey;

      if (e.key === "Escape") {
        if (shell.overlay.kind === "cmdk") {
          e.preventDefault();
          shell.closeCmdK();
          return;
        }
        if (shell.overlay.kind !== "none") {
          e.preventDefault();
          shell.setThemePreview(null);
          shell.setOverlay({ kind: "none" });
          return;
        }
        if (shell.peekUrl) {
          e.preventDefault();
          void shell.closePeek();
          return;
        }
        if (shell.sidebarMode !== "tabs") {
          e.preventDefault();
          if (shell.sidebarMode === "createSpace") shell.cancelCreateSpace();
          else shell.setSidebarMode("tabs");
        }
        return;
      }

      if (!meta) return;

      const sc = shell.shortcuts;
      if (matchesShortcutEvent(e, GLOBAL_BROWSER_SHORTCUTS.focus_location, isMac)) {
        e.preventDefault();
        shell.openCmdK({
          intent: "navigate",
          scope: "all",
          initialQuery: isBlankOrNewTabUrl(shell.activeTab?.url) ? "" : shell.activeTab?.url || "",
        });
      } else if (matchesShortcutEvent(e, GLOBAL_BROWSER_SHORTCUTS.command_palette, isMac)) {
        e.preventDefault();
        shell.openCmdK({ intent: "command", scope: "all", initialQuery: "" });
      } else if (matchesShortcutEvent(e, GLOBAL_BROWSER_SHORTCUTS.search_tabs, isMac)) {
        e.preventDefault();
        shell.openCmdK({ intent: "command", scope: "tabs", initialQuery: "" });
      } else if (matchesShortcutEvent(e, GLOBAL_BROWSER_SHORTCUTS.new_tab, isMac)) {
        e.preventDefault();
        shell.openCmdK({ intent: "newTab", scope: "all", initialQuery: "" });
      } else if (matchesShortcutEvent(e, sc.reopen_tab, isMac)) {
        e.preventDefault();
        void shell.reopenClosedTab();
      } else if (matchesShortcutEvent(e, sc.toggle_sidebar, isMac)) {
        e.preventDefault();
        void shell.setSidebarCollapsed(!(shell.snapshot?.sidebar.collapsed ?? false));
      } else if (matchesShortcutEvent(e, sc.copy_url, isMac)) {
        e.preventDefault();
        void shell.copyCleanUrl();
      } else if (matchesShortcutEvent(e, sc.toggle_bookmark, isMac)) {
        e.preventDefault();
        shell.toggleBookmarkActive();
      } else if (matchesShortcutEvent(e, sc.pin_tab, isMac)) {
        e.preventDefault();
        if (shell.activeTab) void shell.setTabPinned(shell.activeTab.id, !shell.activeTab.pinned);
      } else if (matchesShortcutEvent(e, sc.toggle_boosts, isMac)) {
        e.preventDefault();
        void shell.runAction("toggle_boosts");
      } else if (matchesShortcutEvent(e, sc.toggle_bookmarks_bar, isMac)) {
        e.preventDefault();
        void shell.runAction("toggle_bookmarks_bar");
      } else if (matchesShortcutEvent(e, sc.toggle_split, isMac)) {
        e.preventDefault();
        void shell.toggleSplit();
      } else if (matchesShortcutEvent(e, sc.toggle_peek, isMac)) {
        e.preventDefault();
        void shell.runAction("toggle_peek");
      } else if (matchesShortcutEvent(e, sc.toggle_appearance, isMac)) {
        e.preventDefault();
        shell.toggleAppearance();
      } else if (matchesShortcutEvent(e, sc.open_settings, isMac)) {
        e.preventDefault();
        shell.openSettings("general");
      } else if (matchesShortcutEvent(e, sc.show_shortcuts, isMac)) {
        e.preventDefault();
        shell.setOverlay({ kind: "shortcuts" });
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [isMac, shell]);

  // Inside native Chromium ZanShellView (width ~240-360px) or narrow viewport, render sidebar-only mode
  const sidebarOnly = shell.isNativeHost || previewSidebarOnly || viewportW < 640;
  const sidebarCollapsed = !sidebarOnly && (shell.snapshot?.sidebar.collapsed ?? false);

  const frameBg = useMemo(
    () => buildSpaceFrameBackground(shell.effectiveTheme, shell.dark),
    [shell.effectiveTheme, shell.dark],
  );
  const frameBase = useMemo(
    () => shellSpaceFrameStops(shell.effectiveTheme, shell.dark)[0],
    [shell.effectiveTheme, shell.dark],
  );
  const spaceAccent = shell.effectiveTheme.points[0]?.hex || "#007AFF";
  const favRing = useMemo(
    () => shellFavoriteActiveRing(spaceAccent, shell.dark),
    [spaceAccent, shell.dark],
  );
  const grainUrl = useMemo(() => getGrainTileDataUrl(), []);

  const handleSidebarResize = (e: React.PointerEvent) => {
    (e.currentTarget as HTMLElement).setPointerCapture(e.pointerId);
    const move = (ev: PointerEvent) => {
      const next = Math.max(216, Math.min(360, ev.clientX));
      shell.setData((prev) => ({ ...prev, sidebarWidth: next }));
    };
    const up = () => {
      window.removeEventListener("pointermove", move);
      window.removeEventListener("pointerup", up);
    };
    window.addEventListener("pointermove", move);
    window.addEventListener("pointerup", up);
  };

  const rootStyle = {
    background: shell.surface === "overlay" ? "transparent" : frameBg,
    "--frame-base": frameBase,
    "--space-accent": spaceAccent,
    "--fav-active-ring": favRing,
  } as React.CSSProperties;

  // Dedicated window-level floating Cmd+K surface (?surface=overlay or ?surface=cmdk)
  // Mounted by Chromium over BrowserView so Cmd+K / Cmd+L / Cmd+T float full-width above web contents.
  if (shell.surface === "overlay") {
    return (
      <div
        className={[
          "zan-root",
          "is-surface-overlay",
          built ? "is-built" : "",
          shell.dark ? "theme-dark" : "theme-light",
        ]
          .filter(Boolean)
          .join(" ")}
        style={rootStyle}
      >
        {shell.overlay.kind === "cmdk" && (
          <CommandPalette
            key={`${shell.overlay.intent}:${shell.overlay.scope}:${shell.overlay.seq}`}
            shell={shell}
            intent={shell.overlay.intent}
            initialScope={shell.overlay.scope}
            initialQuery={shell.overlay.initialQuery}
            isMac={isMac}
            compact={viewportW < 520}
            onClose={shell.closeCmdK}
          />
        )}
        {shell.overlay.kind === "settings" && (
          <SettingsModal
            key={`settings:${shell.overlay.initialTab ?? "general"}`}
            shell={shell}
            isMac={isMac}
            initialTab={shell.overlay.initialTab}
            onClose={shell.closeCmdK}
          />
        )}
      </div>
    );
  }

  return (
    <div
      className={[
        "zan-root",
        built ? "is-built" : "",
        shell.themePreview ? "is-theme-editing" : "",
        shell.dark ? "theme-dark" : "theme-light",
        sidebarOnly ? "mode-sidebar-only" : "mode-full-window",
      ]
        .filter(Boolean)
        .join(" ")}
      style={rootStyle}
    >
      {/* Procedural noise grain overlay */}
      {shell.effectiveTheme.grain > 0.005 && grainUrl && (
        <div
          className="zan-grain-layer"
          style={{
            backgroundImage: `url(${grainUrl})`,
            opacity: shell.effectiveTheme.grain * 0.5,
          }}
        />
      )}

      {/* Docked Sidebar */}
      {!sidebarCollapsed && (
        <Sidebar
          shell={shell}
          sidebarOnly={sidebarOnly}
          showTrafficLights={!shell.isNativeHost && !sidebarOnly}
          onHoverTab={(tab, y) => setHoveredTab(tab ? { tab, y } : null)}
        />
      )}

      {/* Draggable Sidebar Edge Handle & Full-Window Page Stage (standalone preview mode) */}
      {!sidebarOnly && (
        <>
          {!sidebarCollapsed && (
            <div
              className="zan-resize-handle"
              role="separator"
              aria-orientation="vertical"
              title="Resize sidebar"
              onPointerDown={handleSidebarResize}
            />
          )}
          <PageStage shell={shell} />
        </>
      )}

      {/* Unified Cmd+K Command Bar (⌘K / ⌘L / Address Bar / ⌘T / ⇧⌘A) */}
      {shell.overlay.kind === "cmdk" && (
        <CommandPalette
          key={`${shell.overlay.intent}:${shell.overlay.scope}:${shell.overlay.seq}`}
          shell={shell}
          intent={shell.overlay.intent}
          initialScope={shell.overlay.scope}
          initialQuery={shell.overlay.initialQuery}
          isMac={isMac}
          compact={sidebarOnly || viewportW < 640}
          onClose={shell.closeCmdK}
        />
      )}

      {/* Popovers, Menus, Tab Preview, Capture Sheet & Toast */}
      <ShellOverlays shell={shell} sidebarOnly={sidebarOnly} isMac={isMac} hoveredTab={hoveredTab} />

      {/* Preview-only mode switcher dock (hidden when running inside real Chromium Zan host) */}
      {!shell.isNativeHost && viewportW >= 640 && (
        <div className="zan-preview-dock" aria-label="Preview controls">
          <button
            type="button"
            className={`zan-preview-pill${!previewSidebarOnly ? " is-active" : ""}`}
            onClick={() => setPreviewSidebarOnly(false)}
          >
            Full Window
          </button>
          <button
            type="button"
            className={`zan-preview-pill${previewSidebarOnly ? " is-active" : ""}`}
            onClick={() => setPreviewSidebarOnly(true)}
          >
            Chromium Sidebar
          </button>
          <button
            type="button"
            className="zan-preview-pill"
            title="Switch light / dark"
            onClick={shell.toggleAppearance}
          >
            <ShellIcon name={shell.dark ? "sun" : "moon"} size={13} />
          </button>
        </div>
      )}
    </div>
  );
}
