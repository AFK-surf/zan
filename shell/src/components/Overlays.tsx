import { useEffect, useRef, useState } from "react";
import type { SiteBoost, ShellTab, ZanBlockedPopup, ZanNavHistoryEntry } from "../core/types";
import type { ZanShellStore } from "../core/store";
import { isPeekableUrl } from "../core/peek";
import { FOLDER_COLOR_PALETTE, shellUrlParts } from "../core/theme";
import { ShellIcon, SiteTile } from "./Icons";
import { SpaceThemeEditor } from "./SpaceThemeEditor";
import { ExtensionsPopover } from "./Extensions";
import { SettingsModal } from "./SettingsModal";
import { formatShortcutBinding, GLOBAL_BROWSER_SHORTCUTS } from "../core/shortcuts";

function clampPosition(x: number, y: number, w: number, h: number) {
  const vw = typeof window !== "undefined" ? window.innerWidth : 1280;
  const vh = typeof window !== "undefined" ? window.innerHeight : 800;
  return {
    left: Math.max(8, Math.min(x, vw - w - 8)),
    top: Math.max(8, Math.min(y, vh - h - 8)),
  };
}

export function ShellOverlays({
  shell,
  sidebarOnly,
  isMac,
  hoveredTab,
}: {
  shell: ZanShellStore;
  sidebarOnly: boolean;
  isMac: boolean;
  hoveredTab: { tab: ShellTab; y: number } | null;
}) {
  const close = () => {
    shell.setThemePreview(null);
    shell.setOverlay({ kind: "none" });
  };

  return (
    <>
      {/* Tab Hover Preview Card (only in full-window mode when no exclusive overlay is up) */}
      {!sidebarOnly && shell.overlay.kind === "none" && hoveredTab && (
        <div
          className="zan-glass-panel zan-tab-preview"
          style={{
            left: shell.data.sidebarWidth + 12,
            top: Math.max(12, Math.min(hoveredTab.y, (typeof window !== "undefined" ? window.innerHeight : 800) - 110)),
          }}
        >
          <div className="zan-glass-card" style={{ padding: 12, display: "flex", flexDirection: "column", gap: 6 }}>
            <div style={{ display: "flex", alignItems: "flex-start", gap: 10 }}>
              <SiteTile url={hoveredTab.tab.url} size={20} isNativeHost={shell.isNativeHost} />
              <div style={{ flex: 1, minWidth: 0 }}>
                <div style={{ fontSize: 13, fontWeight: 500, color: "var(--ink)", lineHeight: 1.3, display: "-webkit-box", WebkitLineClamp: 2, WebkitBoxOrient: "vertical", overflow: "hidden" }}>
                  {hoveredTab.tab.title || shellUrlParts(hoveredTab.tab.url).host}
                </div>
                <div style={{ fontSize: 12, color: "var(--ink-secondary)", whiteSpace: "nowrap", overflow: "hidden", textOverflow: "ellipsis" }}>
                  {shellUrlParts(hoveredTab.tab.url).host}
                </div>
              </div>
            </div>
            {(hoveredTab.tab.playingAudio || hoveredTab.tab.splitId || hoveredTab.tab.readerMode) && (
              <div style={{ display: "flex", gap: 10, paddingLeft: 30, fontSize: 12, color: "var(--ink-secondary)" }}>
                {hoveredTab.tab.playingAudio && (
                  <span style={{ display: "inline-flex", alignItems: "center", gap: 4 }}>
                    <ShellIcon name={hoveredTab.tab.muted ? "volume-mute" : "volume"} size={12} />
                    {hoveredTab.tab.muted ? "Muted" : "Playing"}
                  </span>
                )}
                {hoveredTab.tab.splitId && (
                  <span style={{ display: "inline-flex", alignItems: "center", gap: 4 }}>
                    <ShellIcon name="panel-right" size={12} />
                    Split view
                  </span>
                )}
                {hoveredTab.tab.readerMode && (
                  <span style={{ display: "inline-flex", alignItems: "center", gap: 4 }}>
                    <ShellIcon name="file-text" size={12} />
                    Reader
                  </span>
                )}
              </div>
            )}
          </div>
        </div>
      )}

      {/* Space Theme Editor Popover */}
      {shell.overlay.kind === "spaceTheme" && (() => {
        const targetSpaceId = shell.overlay.spaceId;
        const sp = shell.data.spaces.find((s) => s.id === targetSpaceId) || shell.activeSpace;
        if (!sp) return null;
        const pos = sidebarOnly
          ? { left: 8, bottom: 52 }
          : { left: Math.min(shell.data.sidebarWidth + 12, (typeof window !== "undefined" ? window.innerWidth : 1280) - 336), bottom: 16 };
        return (
          <>
            <div className="zan-overlay-backdrop" onMouseDown={close} />
            <div className="zan-glass-panel zan-popover-panel" style={pos} role="dialog" aria-label="Customize Space theme">
              <SpaceThemeEditor
                theme={shell.themePreview?.spaceId === sp.id ? shell.themePreview.theme : sp.theme}
                spaceName={sp.name}
                profiles={shell.profiles}
                activeProfileId={shell.activeProfile.id}
                hasProfileHost={shell.hasProfileHost}
                onSwitchProfile={(profileId) => {
                  if (!shell.hasProfileHost || profileId === shell.activeProfile.id) return;
                  void shell.switchProfile(profileId).then((ok) => {
                    if (ok) close();
                  });
                }}
                onCreateProfile={shell.createProfile}
                onRename={(name) => shell.updateSpace(sp.id, { name })}
                onPreview={(theme) => shell.setThemePreview({ spaceId: sp.id, theme })}
                onCommit={(theme) => shell.updateSpace(sp.id, { theme })}
                onClose={close}
              />
            </div>
          </>
        );
      })()}

      {/* Site Controls Popover */}
      {shell.overlay.kind === "siteControls" && (
        <>
          <div className="zan-overlay-backdrop" onMouseDown={close} />
          <div
            className="zan-glass-panel zan-popover-panel"
            style={{ left: 8, top: 84 }}
            role="dialog"
            aria-label="Site controls"
          >
            <div className="zan-glass-card" style={{ padding: 12, display: "flex", flexDirection: "column", gap: 10 }}>
              <div style={{ display: "flex", alignItems: "center", gap: 8 }}>
                <SiteTile url={shell.activeTab?.url || ""} size={24} isNativeHost={shell.isNativeHost} />
                <div style={{ flex: 1, minWidth: 0 }}>
                  <div style={{ fontSize: 14, fontWeight: 600, color: "var(--ink)", whiteSpace: "nowrap", overflow: "hidden", textOverflow: "ellipsis" }}>
                    {shell.activeHost || "New Tab"}
                  </div>
                  <div style={{ fontSize: 12, color: "var(--ink-secondary)" }}>
                    {(() => {
                      if (shell.hasWindowControlsHost) {
                        if (!shell.siteSecurity) return "Checking connection…";
                        const lvl = shell.siteSecurity.securityLevel;
                        if (lvl === "secure") {
                          return shell.siteSecurity.certIssuer
                            ? `Connection is secure · ${shell.siteSecurity.certIssuer}`
                            : "Connection is secure";
                        }
                        if (lvl === "dangerous") return "Dangerous site";
                        if (lvl === "warning") return "Connection is not secure";
                        if (lvl === "internal") return "Internal page";
                        return "Page";
                      }
                      const sec = shellUrlParts(shell.activeTab?.url || "").security;
                      if (shell.isNativeHost) {
                        return sec === "https" ? "HTTPS" : sec === "http" ? "HTTP" : "Internal page";
                      }
                      return sec === "https"
                        ? "Connection is secure"
                        : sec === "http"
                          ? "Connection is not secure"
                          : "Internal page";
                    })()}
                  </div>
                </div>
                <button type="button" className="zan-capsule-btn" aria-label="Close" onClick={close}>
                  <span className="zan-capsule-btn-face"><ShellIcon name="close" size={14} /></span>
                </button>
              </div>

              <div className="zan-menu-sep" style={{ margin: 0 }} />

              {(!shell.isNativeHost || shell.hasTabMetaHost) && (
                <div style={{ display: "flex", alignItems: "center", justifyContent: "space-between", height: 34 }}>
                  <span style={{ fontSize: 13, whiteSpace: "nowrap" }}>Zoom</span>
                  <div style={{ display: "flex", alignItems: "center", gap: 4 }}>
                    <button type="button" className="zan-capsule-btn" aria-label="Zoom out" onClick={() => shell.adjustZoom(-10)}>
                      <span className="zan-capsule-btn-face"><ShellIcon name="minus" size={13} /></span>
                    </button>
                    <button
                      type="button"
                      onClick={() => shell.adjustZoom("reset")}
                      style={{ fontSize: 12, fontWeight: 500, minWidth: 42, textAlign: "center", fontVariantNumeric: "tabular-nums" }}
                    >
                      {shell.activeZoom}%
                    </button>
                    <button type="button" className="zan-capsule-btn" aria-label="Zoom in" onClick={() => shell.adjustZoom(10)}>
                      <span className="zan-capsule-btn-face"><ShellIcon name="plus" size={13} /></span>
                    </button>
                  </div>
                </div>
              )}

              <div style={{ display: "flex", flexDirection: "column", gap: 2 }}>
                {shell.hasWindowControlsHost && (
                  <button type="button" className="zan-menu-item" onClick={() => void shell.openPageInfo()}>
                    <ShellIcon name="lock" size={15} />
                    <span className="zan-menu-item-label">Cookies, site data & permissions…</span>
                  </button>
                )}
                {shell.pwaInstallable && (
                  <button type="button" className="zan-menu-item" onClick={() => void shell.installPwa()}>
                    <ShellIcon name="download" size={15} />
                    <span className="zan-menu-item-label">Install app (PWA)…</span>
                  </button>
                )}
                <button type="button" className="zan-menu-item" onClick={() => { close(); void shell.copyCleanUrl(); }}>
                  <ShellIcon name="copy" size={15} />
                  <span className="zan-menu-item-label">Copy clean URL</span>
                </button>
                <button type="button" className="zan-menu-item" onClick={() => { void shell.toggleBookmarkActive(); close(); }}>
                  <ShellIcon name="star" size={15} filled={shell.isBookmarked} />
                  <span className="zan-menu-item-label">{shell.isBookmarked ? "Remove bookmark" : "Bookmark this page"}</span>
                </button>
                {(!shell.isNativeHost || shell.hasScopedBoostHost) && (
                  <button type="button" className="zan-menu-item" onClick={() => shell.runAction("toggle_boosts")}>
                    <ShellIcon name="sparkles" size={15} />
                    <span className="zan-menu-item-label">Customize site style (Boost)</span>
                  </button>
                )}
                {(!shell.isNativeHost || shell.hasPagePrimitivesHost) && (
                  <button type="button" className="zan-menu-item" onClick={() => shell.runAction("toggle_reader_mode")}>
                    <ShellIcon name="file-text" size={15} />
                    <span className="zan-menu-item-label">Reader mode</span>
                  </button>
                )}
                <button type="button" className="zan-menu-item" onClick={() => shell.runAction("toggle_devtools")}>
                  <ShellIcon name="terminal" size={15} />
                  <span className="zan-menu-item-label">Developer tools</span>
                </button>
              </div>
            </div>
          </div>
        </>
      )}

      {/* Extensions Popover */}
      {shell.overlay.kind === "extensions" && (
        <ExtensionsPopover
          shell={shell}
          pos={clampPosition(shell.overlay.anchor.x, shell.overlay.anchor.y, 300, 120 + 40 * Math.max(1, shell.extensions.length))}
          onClose={close}
        />
      )}

      {/* Blocked Pop-ups Popover */}
      {shell.overlay.kind === "blockedPopups" && (
        <BlockedPopupsPopover shell={shell} onClose={close} />
      )}

      {/* Back / Forward Navigation History Menu */}
      {shell.overlay.kind === "navHistory" && (
        <NavHistoryPopover
          shell={shell}
          direction={shell.overlay.direction}
          anchor={shell.overlay.anchor}
          onClose={close}
        />
      )}

      {/* More Menu */}
      {shell.overlay.kind === "moreMenu" && (
        <>
          <div className="zan-overlay-backdrop" onMouseDown={close} />
          <div
            className="zan-glass-panel zan-menu-panel"
            style={{ left: sidebarOnly ? 8 : Math.max(8, shell.data.sidebarWidth - 208), top: 84 }}
            role="menu"
            aria-label="More menu"
          >
            <div className="zan-glass-card">
              <div className="zan-menu-list">
                <button type="button" className="zan-menu-item" onClick={() => shell.openCmdK({ intent: "command", scope: "all", initialQuery: "" })}>
                  <ShellIcon name="command" size={15} />
                  <span className="zan-menu-item-label">Command Bar</span>
                  <span className="zan-menu-item-shortcut">{isMac ? "⌘K" : "Ctrl+K"}</span>
                </button>
                <button type="button" className="zan-menu-item" onClick={() => shell.runAction("new_folder")}>
                  <ShellIcon name="folder" size={15} />
                  <span className="zan-menu-item-label">New tab folder</span>
                </button>
                <button type="button" className="zan-menu-item" onClick={() => shell.runAction("toggle_split_view")}>
                  <ShellIcon name="panel-right" size={15} />
                  <span className="zan-menu-item-label">{shell.activeTab?.splitId ? "Close split view" : "Open split view"}</span>
                  <span className="zan-menu-item-shortcut">{isMac ? "⇧⌘\\" : "Ctrl+Shift+\\"}</span>
                </button>
                {shell.hasPeekHost && (
                  <button type="button" className="zan-menu-item" onClick={() => shell.runAction("toggle_peek")}>
                    <ShellIcon name="external-link" size={15} />
                    <span className="zan-menu-item-label">{shell.peekUrl ? "Close Peek" : "Open Peek preview"}</span>
                    <span className="zan-menu-item-shortcut">{isMac ? "⇧⌘P" : "Ctrl+Shift+P"}</span>
                  </button>
                )}
                {(!shell.isNativeHost || shell.hasPagePrimitivesHost) && (
                  <button type="button" className="zan-menu-item" onClick={() => shell.runAction("capture_screenshot")}>
                    <ShellIcon name="camera" size={15} />
                    <span className="zan-menu-item-label">Capture screenshot</span>
                  </button>
                )}
                {shell.hasWindowControlsHost && (
                  <>
                    <button type="button" className="zan-menu-item" onClick={() => shell.runAction("open_little_arc")}>
                      <ShellIcon name="external-link" size={15} />
                      <span className="zan-menu-item-label">Open in Little Arc</span>
                    </button>
                    <button type="button" className="zan-menu-item" onClick={() => shell.runAction("new_window")}>
                      <ShellIcon name="layers" size={15} />
                      <span className="zan-menu-item-label">New window</span>
                      <span className="zan-menu-item-shortcut">{isMac ? "⌘N" : "Ctrl+N"}</span>
                    </button>
                    <button type="button" className="zan-menu-item" onClick={() => shell.runAction("toggle_top_toolbar")}>
                      <ShellIcon name="sliders" size={15} />
                      <span className="zan-menu-item-label">{shell.topToolbarVisible ? "Hide top toolbar" : "Show top toolbar"}</span>
                    </button>
                  </>
                )}
                <div className="zan-menu-sep" />
                <button type="button" className="zan-menu-item" onClick={() => shell.runAction("find")}>
                  <ShellIcon name="search" size={15} />
                  <span className="zan-menu-item-label">Find in page</span>
                  <span className="zan-menu-item-shortcut">{isMac ? "⌘F" : "Ctrl+F"}</span>
                </button>
                <button
                  type="button"
                  className="zan-menu-item"
                  onClick={() =>
                    shell.hasExtensionsHost
                      ? shell.openExtensionsPanel({ x: sidebarOnly ? 8 : Math.max(8, shell.data.sidebarWidth - 300), y: 84 })
                      : shell.runAction("open_extensions")
                  }
                >
                  <ShellIcon name="puzzle" size={15} />
                  <span className="zan-menu-item-label">Extensions</span>
                </button>
                <button type="button" className="zan-menu-item" onClick={() => shell.runAction("toggle_devtools")}>
                  <ShellIcon name="terminal" size={15} />
                  <span className="zan-menu-item-label">Developer tools</span>
                </button>
                {shell.hasNativePagesHost && (
                  <>
                    <button type="button" className="zan-menu-item" onClick={() => shell.runAction("open_downloads")}>
                      <ShellIcon name="download" size={15} />
                      <span className="zan-menu-item-label">Downloads</span>
                      <span className="zan-menu-item-shortcut">{isMac ? "⇧⌘J" : "Ctrl+J"}</span>
                    </button>
                    <button type="button" className="zan-menu-item" onClick={() => shell.runAction("open_bookmarks")}>
                      <ShellIcon name="bookmark" size={15} />
                      <span className="zan-menu-item-label">Bookmarks manager</span>
                      <span className="zan-menu-item-shortcut">{isMac ? "⌥⌘B" : "Ctrl+Shift+O"}</span>
                    </button>
                    <button type="button" className="zan-menu-item" onClick={() => shell.runAction("open_history")}>
                      <ShellIcon name="clock" size={15} />
                      <span className="zan-menu-item-label">Full history</span>
                      <span className="zan-menu-item-shortcut">{isMac ? "⌘Y" : "Ctrl+H"}</span>
                    </button>
                    <div className="zan-menu-sep" />
                  </>
                )}
                <button type="button" className="zan-menu-item" onClick={() => shell.runAction("open_zan_settings")}>
                  <ShellIcon name="settings" size={15} />
                  <span className="zan-menu-item-label">Zan settings</span>
                  <span className="zan-menu-item-shortcut">
                    {formatShortcutBinding(shell.shortcuts.open_settings, isMac)}
                  </span>
                </button>
                <button type="button" className="zan-menu-item" onClick={() => shell.runAction("import_from_arc")}>
                  <ShellIcon name="layers" size={15} />
                  <span className="zan-menu-item-label">Import from Arc…</span>
                </button>
                <button type="button" className="zan-menu-item" onClick={() => shell.runAction("open_settings")}>
                  <ShellIcon name="sliders" size={15} />
                  <span className="zan-menu-item-label">Chromium settings</span>
                </button>
                <div className="zan-menu-sep" />
                <button type="button" className="zan-menu-item" onClick={() => shell.runAction("toggle_dark_chrome")}>
                  <ShellIcon name={shell.dark ? "sun" : "moon"} size={15} />
                  <span className="zan-menu-item-label">{shell.dark ? "Light appearance" : "Dark appearance"}</span>
                </button>
                <button type="button" className="zan-menu-item" onClick={() => shell.runAction("shortcuts")}>
                  <ShellIcon name="info" size={15} />
                  <span className="zan-menu-item-label">Keyboard shortcuts</span>
                  <span className="zan-menu-item-shortcut">{isMac ? "⌘/" : "Ctrl+/"}</span>
                </button>
              </div>
            </div>
          </div>
        </>
      )}

      {/* Tab / Favorite Context Menu */}
      {shell.overlay.kind === "tabContext" && (() => {
        const { anchor } = shell.overlay;
        const tab = anchor.tabId !== undefined ? shell.tabs.find((t) => t.id === anchor.tabId) : undefined;
        const fav = anchor.favoriteId ? shell.data.favorites.find((f) => f.id === anchor.favoriteId) : undefined;
        const pos = clampPosition(anchor.x, anchor.y, 212, 320);
        const otherSpaces = shell.data.spaces.filter((s) => s.id !== (tab?.spaceId || shell.activeSpace?.id));
        const folders = shell.data.folders.filter((f) => f.spaceId === (tab?.spaceId || shell.activeSpace?.id));

        return (
          <>
            <div className="zan-overlay-backdrop" onMouseDown={close} />
            <div className="zan-glass-panel zan-menu-panel" style={pos} role="menu" aria-label="Tab menu">
              <div className="zan-glass-card">
                <div className="zan-menu-list">
                  {tab && (
                    <>
                      <button type="button" className="zan-menu-item" onClick={() => { close(); void shell.toggleSplit(tab.id); }}>
                        <ShellIcon name="panel-right" size={15} />
                        <span className="zan-menu-item-label">{tab.splitId ? "Close Split View" : "Open in Split View"}</span>
                      </button>
                      {shell.hasPeekHost && isPeekableUrl(tab.url) && (
                        <button type="button" className="zan-menu-item" onClick={() => { close(); void shell.openPeek(tab.url); }}>
                          <ShellIcon name="external-link" size={15} />
                          <span className="zan-menu-item-label">Open in Peek</span>
                        </button>
                      )}
                      <button type="button" className="zan-menu-item" onClick={() => { close(); void shell.setTabPinned(tab.id, !tab.pinned); }}>
                        <ShellIcon name="pin" size={15} />
                        <span className="zan-menu-item-label">{tab.pinned ? "Unpin Tab" : "Pin Tab"}</span>
                      </button>
                      <button type="button" className="zan-menu-item" onClick={() => { close(); void shell.toggleFavoriteTab(tab); }}>
                        <ShellIcon name="star" size={15} filled={Boolean(tab.favoriteId)} />
                        <span className="zan-menu-item-label">{tab.favoriteId ? "Remove from Favorites" : "Add to Favorites"}</span>
                      </button>
                      <div className="zan-menu-sep" />
                      {folders.map((f) => (
                        <button
                          key={f.id}
                          type="button"
                          className="zan-menu-item"
                          onClick={() => { close(); void shell.moveTabToContainer(tab.id, { kind: "folder", folderId: f.id }); }}
                        >
                          <ShellIcon name="folder" size={15} />
                          <span className="zan-menu-item-label">Move to {f.name}</span>
                        </button>
                      ))}
                      {otherSpaces.slice(0, 3).map((sp) => (
                        <button
                          key={sp.id}
                          type="button"
                          className="zan-menu-item"
                          onClick={() => { close(); shell.moveTabToSpace(tab.id, sp.id); }}
                        >
                          <ShellIcon name="arrow-right" size={15} />
                          <span className="zan-menu-item-label">Move to {sp.name}</span>
                        </button>
                      ))}
                      <div className="zan-menu-sep" />
                      <button type="button" className="zan-menu-item" onClick={() => { close(); void shell.copyCleanUrl(tab.url); }}>
                        <ShellIcon name="copy" size={15} />
                        <span className="zan-menu-item-label">Copy Clean URL</span>
                      </button>
                      <button type="button" className="zan-menu-item" onClick={() => { close(); void shell.duplicateTab(tab.id); }}>
                        <ShellIcon name="plus" size={15} />
                        <span className="zan-menu-item-label">Duplicate Tab</span>
                      </button>
                      {shell.hasTabMetaHost && (
                        <>
                          <button type="button" className="zan-menu-item" onClick={() => { close(); shell.toggleTabMute(tab.id); }}>
                            <ShellIcon name={tab.muted ? "volume" : "volume-mute"} size={15} />
                            <span className="zan-menu-item-label">{tab.muted ? "Unmute Tab" : "Mute Tab"}</span>
                          </button>
                          <button type="button" className="zan-menu-item" onClick={() => { close(); void shell.discardTab(tab.id); }}>
                            <ShellIcon name="moon" size={15} />
                            <span className="zan-menu-item-label">Sleep Tab</span>
                          </button>
                        </>
                      )}
                      {shell.hasPipControlsHost && (tab.playingAudio || tab.inPip) && (
                        <button type="button" className="zan-menu-item" onClick={() => { close(); void shell.toggleTabPictureInPicture(tab.id); }}>
                          <ShellIcon name="pip" size={15} />
                          <span className="zan-menu-item-label">{tab.inPip ? "Exit Picture-in-Picture" : "Picture-in-Picture"}</span>
                        </button>
                      )}
                      {shell.hasWindowControlsHost && isPeekableUrl(tab.url) && (
                        <button type="button" className="zan-menu-item" onClick={() => { close(); void shell.openLittleArc(tab.url); }}>
                          <ShellIcon name="external-link" size={15} />
                          <span className="zan-menu-item-label">Open in Little Arc</span>
                        </button>
                      )}
                      {shell.hasSplitControlsHost && tab.splitId && (
                        <button type="button" className="zan-menu-item" onClick={() => { close(); void shell.swapSplitPanes(tab.id); }}>
                          <ShellIcon name="arrow-right" size={15} />
                          <span className="zan-menu-item-label">Swap Split Panes</span>
                        </button>
                      )}
                      {shell.hasTabTearOffHost && shell.tabs.length > (tab.splitId ? 2 : 1) && (
                        <button type="button" className="zan-menu-item" onClick={() => { close(); void shell.detachTabToNewWindow(tab.id); }}>
                          <ShellIcon name="external-link" size={15} />
                          <span className="zan-menu-item-label">Move to New Window</span>
                        </button>
                      )}
                      {shell.hasWindowControlsHost && shell.otherWindows.slice(0, 3).map((win) => (
                        <button
                          key={win.id}
                          type="button"
                          className="zan-menu-item"
                          onClick={() => { close(); void shell.moveTabToWindow(tab.id, win.id); }}
                        >
                          <ShellIcon name="arrow-right" size={15} />
                          <span className="zan-menu-item-label">Move to {win.activeTabTitle || `Window ${win.id}`}</span>
                        </button>
                      ))}
                      <button type="button" className="zan-menu-item is-danger" onClick={() => { close(); void shell.closeTab(tab.id); }}>
                        <ShellIcon name="close" size={15} />
                        <span className="zan-menu-item-label">Close Tab</span>
                      </button>
                    </>
                  )}
                  {!tab && fav && (
                    <>
                      <button type="button" className="zan-menu-item" onClick={() => { close(); void shell.selectFavorite(fav); }}>
                        <ShellIcon name="external-link" size={15} />
                        <span className="zan-menu-item-label">Open {fav.title}</span>
                      </button>
                      {shell.hasPeekHost && isPeekableUrl(fav.url) && (
                        <button type="button" className="zan-menu-item" onClick={() => { close(); void shell.openPeek(fav.url); }}>
                          <ShellIcon name="external-link" size={15} />
                          <span className="zan-menu-item-label">Open in Peek</span>
                        </button>
                      )}
                      <button type="button" className="zan-menu-item" onClick={() => { close(); void shell.copyCleanUrl(fav.url); }}>
                        <ShellIcon name="copy" size={15} />
                        <span className="zan-menu-item-label">Copy URL</span>
                      </button>
                      <button type="button" className="zan-menu-item is-danger" onClick={() => { close(); shell.removeFavorite(fav.id); }}>
                        <ShellIcon name="trash" size={15} />
                        <span className="zan-menu-item-label">Remove from Favorites</span>
                      </button>
                    </>
                  )}
                </div>
              </div>
            </div>
          </>
        );
      })()}

      {/* Folder Settings Popover */}
      {shell.overlay.kind === "folderSettings" && (
        <FolderSettingsPopover shell={shell} folderId={shell.overlay.folderId} anchor={shell.overlay.anchor} onClose={close} />
      )}

      {/* Boosts Editor Popover */}
      {shell.overlay.kind === "boosts" && (
        <BoostsPopover shell={shell} host={shell.overlay.host} onClose={close} />
      )}

      {/* Keyboard Shortcuts Cheat Sheet */}
      {shell.overlay.kind === "shortcuts" && (
        <>
          <div className="zan-overlay-backdrop" onMouseDown={close} />
          <div
            className="zan-glass-panel zan-popover-panel zan-shortcuts-modal"
            role="dialog"
            aria-label="Keyboard shortcuts"
          >
            <div className="zan-glass-card" style={{ padding: 14, display: "flex", flexDirection: "column", gap: 8 }}>
              <div style={{ display: "flex", alignItems: "center", justifyContent: "space-between" }}>
                <span style={{ fontSize: 16, fontWeight: 600 }}>Keyboard shortcuts</span>
                <button type="button" className="zan-capsule-btn" aria-label="Close" onClick={close}>
                  <span className="zan-capsule-btn-face"><ShellIcon name="close" size={14} /></span>
                </button>
              </div>
              <div className="zan-menu-sep" style={{ margin: 0 }} />
              {[
                ["Address Bar", formatShortcutBinding(GLOBAL_BROWSER_SHORTCUTS.focus_location, isMac)],
                ["Command Bar", formatShortcutBinding(GLOBAL_BROWSER_SHORTCUTS.command_palette, isMac)],
                ["New tab", formatShortcutBinding(GLOBAL_BROWSER_SHORTCUTS.new_tab, isMac)],
                ["Close tab", isMac ? "⌘W" : "Ctrl+W"],
                ["Reopen closed tab", formatShortcutBinding(shell.shortcuts.reopen_tab, isMac) || "Off"],
                ["Toggle sidebar", formatShortcutBinding(shell.shortcuts.toggle_sidebar, isMac) || "Off"],
                ["Split view", formatShortcutBinding(shell.shortcuts.toggle_split, isMac) || "Off"],
                ...(shell.hasPeekHost ? [["Peek preview", formatShortcutBinding(shell.shortcuts.toggle_peek, isMac) || "Off"]] : []),
                ...(shell.hasPeekHost ? [["Peek a link or result", isMac ? "⇧ Click / ⇧↵" : "Shift+Click / Shift+Enter"]] : []),
                ["Search all tabs", formatShortcutBinding(GLOBAL_BROWSER_SHORTCUTS.search_tabs, isMac)],
                ["Copy clean URL", formatShortcutBinding(shell.shortcuts.copy_url, isMac) || "Off"],
                ["Boosts editor", formatShortcutBinding(shell.shortcuts.toggle_boosts, isMac) || "Off"],
                ["Dark / Light mode", formatShortcutBinding(shell.shortcuts.toggle_appearance, isMac) || "Off"],
                ["Zan settings", formatShortcutBinding(shell.shortcuts.open_settings, isMac) || "Off"],
                ["Shortcuts help", formatShortcutBinding(shell.shortcuts.show_shortcuts, isMac) || "Off"],
              ].map(([label, keys]) => (
                <div key={label} style={{ display: "flex", alignItems: "center", justifyContent: "space-between", height: 26 }}>
                  <span style={{ fontSize: 13, color: "var(--ink)" }}>{label}</span>
                  <span className="zan-kbd">{keys}</span>
                </div>
              ))}
              <div className="zan-menu-sep" style={{ margin: "2px 0" }} />
              <button
                type="button"
                className="zan-menu-item"
                onClick={() => {
                  close();
                  shell.openSettings("shortcuts");
                }}
              >
                <ShellIcon name="settings" size={14} />
                <span className="zan-menu-item-label">Customize shortcuts…</span>
              </button>
            </div>
          </div>
        </>
      )}

      {/* Zan Settings Modal */}
      {shell.overlay.kind === "settings" && (
        <SettingsModal
          shell={shell}
          isMac={isMac}
          initialTab={shell.overlay.initialTab}
          onClose={close}
        />
      )}

      {/* Capture Sheet (bottom-right) */}
      {shell.captureSheet.open && (
        <div className="zan-glass-panel zan-capture-sheet" role="region" aria-label="Capture completed">
          <div className="zan-glass-card" style={{ padding: 12, display: "flex", flexDirection: "column", gap: 8 }}>
            <div style={{ display: "flex", alignItems: "flex-start", gap: 10 }}>
              <span className="zan-mono-tile" style={{ width: 32, height: 32, borderRadius: 8 }}>
                <ShellIcon name="camera" size={16} />
              </span>
              <div style={{ flex: 1, minWidth: 0 }}>
                <div style={{ fontSize: 13, fontWeight: 600 }}>Screenshot saved</div>
                <div style={{ fontSize: 12, color: "var(--ink-secondary)", wordBreak: "break-all" }}>{shell.captureSheet.filename}</div>
                <div style={{ fontSize: 11, color: "var(--ink-tertiary)" }}>
                  {shell.captureSheet.format}, {shell.captureSheet.width}×{shell.captureSheet.height}, {shell.captureSheet.sizeLabel}
                </div>
              </div>
              <button
                type="button"
                className="zan-capsule-btn"
                aria-label="Dismiss"
                onClick={() => shell.setCaptureSheet((s) => ({ ...s, open: false }))}
              >
                <span className="zan-capsule-btn-face"><ShellIcon name="close" size={14} /></span>
              </button>
            </div>
            <div style={{ display: "flex", gap: 8, paddingLeft: 42 }}>
              <button
                type="button"
                className="zan-btn-primary"
                style={{ width: "auto", padding: "0 12px" }}
                onClick={() => {
                  try {
                    void navigator.clipboard?.writeText(shell.captureSheet.path);
                  } catch {
                    // ignore
                  }
                  shell.setCaptureSheet((s) => ({ ...s, open: false }));
                  shell.showToast({ kind: "success", title: "Copied screenshot path" });
                }}
              >
                Copy path
              </button>
              {!shell.hasPagePrimitivesHost && (
                <button
                  type="button"
                  className="zan-btn-secondary"
                  style={{ width: "auto", padding: "0 12px" }}
                  onClick={() => {
                    shell.setCaptureSheet((s) => ({ ...s, open: false }));
                    shell.setSidebarMode("library");
                    shell.setLibrarySection("media");
                  }}
                >
                  Reveal
                </button>
              )}
            </div>
          </div>
        </div>
      )}

      {/* Toast Pill (top center, pauses auto-dismiss on hover) */}
      {shell.toast && (
        <div
          className="zan-glass-panel zan-toast-wrap"
          role="status"
          onMouseEnter={() => shell.setToastHovered(true)}
          onMouseLeave={() => shell.setToastHovered(false)}
        >
          <div className="zan-toast-pill">
            <ShellIcon
              name={
                shell.toast.kind === "success"
                  ? "check-circle"
                  : shell.toast.kind === "warning"
                    ? "alert-triangle"
                    : shell.toast.kind === "error"
                      ? "alert-circle"
                      : "info"
              }
              size={15}
            />
            <div style={{ display: "flex", flexDirection: "column" }}>
              <span style={{ fontSize: 13, fontWeight: 500 }}>{shell.toast.title}</span>
              {shell.toast.subtitle && (
                <span style={{ fontSize: 12, color: "var(--ink-secondary)" }}>{shell.toast.subtitle}</span>
              )}
            </div>
            {shell.toast.actionLabel && shell.toast.onAction && (
              <button type="button" className="zan-toast-action" onClick={shell.toast.onAction}>
                {shell.toast.actionLabel}
              </button>
            )}
          </div>
        </div>
      )}
    </>
  );
}

function FolderSettingsPopover({
  shell,
  folderId,
  anchor,
  onClose,
}: {
  shell: ZanShellStore;
  folderId: string;
  anchor: { x: number; y: number };
  onClose: () => void;
}) {
  const folder = shell.data.folders.find((f) => f.id === folderId);
  const [name, setName] = useState(folder?.name || "");
  if (!folder) return null;
  const pos = clampPosition(anchor.x, anchor.y, 260, 210);

  return (
    <>
      <div className="zan-overlay-backdrop" onMouseDown={onClose} />
      <div className="zan-glass-panel zan-popover-panel" style={{ ...pos, width: "min(260px, calc(100vw - 16px))" }} role="dialog" aria-label="Folder settings">
        <div className="zan-glass-card" style={{ padding: 12, display: "flex", flexDirection: "column", gap: 10 }}>
          <div style={{ display: "flex", alignItems: "center", justifyContent: "space-between" }}>
            <span style={{ fontSize: 14, fontWeight: 600 }}>Folder settings</span>
            <button type="button" className="zan-capsule-btn" aria-label="Close" onClick={onClose}>
              <span className="zan-capsule-btn-face"><ShellIcon name="close" size={14} /></span>
            </button>
          </div>
          <form
            onSubmit={(e) => {
              e.preventDefault();
              if (name.trim()) shell.updateFolder(folder.id, { name: name.trim() });
              onClose();
            }}
            style={{ display: "flex", gap: 6 }}
          >
            <input className="zan-field" value={name} onChange={(e) => setName(e.target.value)} aria-label="Folder name" />
            <button type="submit" style={{ padding: "0 10px", height: 32, borderRadius: 8, background: "var(--row-hover)", color: "var(--accent-text)", fontWeight: 500, fontSize: 12 }}>
              Save
            </button>
          </form>
          <div style={{ display: "flex", flexWrap: "wrap", gap: 6 }}>
            {FOLDER_COLOR_PALETTE.map((hex) => (
              <button
                key={hex}
                type="button"
                aria-label={`Color ${hex}`}
                onClick={() => shell.updateFolder(folder.id, { color: hex })}
                style={{
                  width: 24,
                  height: 24,
                  borderRadius: 999,
                  background: hex,
                  boxShadow: folder.color === hex ? `0 0 0 2px var(--card), 0 0 0 4px ${hex}` : "none",
                }}
              />
            ))}
          </div>
          <button
            type="button"
            className="zan-menu-item is-danger"
            onClick={() => {
              shell.deleteFolder(folder.id);
              onClose();
            }}
          >
            <ShellIcon name="trash" size={15} />
            <span className="zan-menu-item-label">Delete folder</span>
          </button>
        </div>
      </div>
    </>
  );
}

function BoostsPopover({ shell, host, onClose }: { shell: ZanShellStore; host: string; onClose: () => void }) {
  const existing = shell.data.boosts.find((b) => b.host === host);
  const [draft, setDraft] = useState<SiteBoost>(
    existing || {
      host,
      enabled: true,
      bgTint: "#FBF9F4",
      textTint: "#1C1C1E",
      fontFamily: "default",
      fontScale: 1,
      invertDark: false,
      zappedSelectors: [],
      customCss: "",
    },
  );

  const commit = (next: SiteBoost) => {
    setDraft(next);
    shell.saveBoost(next);
  };

  return (
    <>
      <div className="zan-overlay-backdrop" onMouseDown={onClose} />
      <div
        className="zan-glass-panel zan-popover-panel"
        style={{ left: 8, top: 84, width: "min(300px, calc(100vw - 16px))" }}
        role="dialog"
        aria-label="Boost editor"
      >
        <div className="zan-glass-card" style={{ padding: 12, display: "flex", flexDirection: "column", gap: 10 }}>
          <div style={{ display: "flex", alignItems: "center", gap: 8 }}>
            <span className="zan-mono-tile" style={{ background: "var(--boost-mark)", color: "#fff" }}>
              <ShellIcon name="sparkles" size={14} />
            </span>
            <div style={{ flex: 1, minWidth: 0 }}>
              <div style={{ fontSize: 14, fontWeight: 600 }}>Boost</div>
              <div style={{ fontSize: 12, color: "var(--ink-secondary)", whiteSpace: "nowrap", overflow: "hidden", textOverflow: "ellipsis" }}>{host}</div>
            </div>
            <button
              type="button"
              role="switch"
              aria-checked={draft.enabled}
              className={`zan-switch${draft.enabled ? " is-on" : ""}`}
              onClick={() => commit({ ...draft, enabled: !draft.enabled })}
            >
              <span className="zan-switch-knob" />
            </button>
            <button type="button" className="zan-capsule-btn" aria-label="Close" onClick={onClose}>
              <span className="zan-capsule-btn-face"><ShellIcon name="close" size={14} /></span>
            </button>
          </div>

          <div style={{ display: "flex", alignItems: "center", justifyContent: "space-between" }}>
            <span style={{ fontSize: 12, color: "var(--ink-secondary)" }}>Paper tint</span>
            <div style={{ display: "flex", gap: 6 }}>
              {["#FFFFFF", "#FBF9F4", "#F2F7F4", "#F3F4FA", "#1C1D22"].map((hex) => (
                <button
                  key={hex}
                  type="button"
                  onClick={() => commit({ ...draft, bgTint: hex, textTint: hex === "#1C1D22" ? "#F5F5F7" : "#1C1C1E", enabled: true })}
                  style={{
                    width: 22,
                    height: 22,
                    borderRadius: 999,
                    background: hex,
                    border: "1px solid var(--separator-strong)",
                    boxShadow: draft.bgTint === hex ? "0 0 0 2px var(--boost-mark)" : "none",
                  }}
                />
              ))}
            </div>
          </div>

          <div style={{ display: "flex", alignItems: "center", justifyContent: "space-between" }}>
            <span style={{ fontSize: 12, color: "var(--ink-secondary)" }}>Typography</span>
            <div style={{ display: "flex", gap: 4 }}>
              {(["default", "sans", "serif", "mono"] as const).map((ff) => (
                <button
                  key={ff}
                  type="button"
                  onClick={() => commit({ ...draft, fontFamily: ff, enabled: true })}
                  style={{
                    height: 26,
                    padding: "0 8px",
                    borderRadius: 6,
                    fontSize: 11,
                    fontWeight: 500,
                    background: draft.fontFamily === ff ? "var(--separator-strong)" : "var(--row-hover)",
                  }}
                >
                  {ff === "default" ? "Auto" : ff[0].toUpperCase() + ff.slice(1)}
                </button>
              ))}
            </div>
          </div>

          <div style={{ display: "flex", alignItems: "center", justifyContent: "space-between" }}>
            <span style={{ fontSize: 12, color: "var(--ink-secondary)" }}>Text size</span>
            <span style={{ fontSize: 12, fontVariantNumeric: "tabular-nums" }}>{Math.round(draft.fontScale * 100)}%</span>
          </div>
          <input
            type="range"
            min={0.85}
            max={1.35}
            step={0.05}
            value={draft.fontScale}
            onChange={(e) => commit({ ...draft, fontScale: Number(e.target.value), enabled: true })}
          />
        </div>
      </div>
    </>
  );
}

function BlockedPopupsPopover({ shell, onClose }: { shell: ZanShellStore; onClose: () => void }) {
  const [popups, setPopups] = useState<ZanBlockedPopup[] | null>(null);
  const { listBlockedPopups } = shell;
  const tabId = shell.activeTab?.id;

  useEffect(() => {
    let alive = true;
    void listBlockedPopups(tabId).then((list) => {
      if (alive) setPopups(list);
    });
    return () => {
      alive = false;
    };
  }, [listBlockedPopups, tabId]);

  return (
    <>
      <div className="zan-overlay-backdrop" onMouseDown={onClose} />
      <div
        className="zan-glass-panel zan-popover-panel"
        style={{ left: 8, top: 84, width: "min(292px, calc(100vw - 16px))" }}
        role="dialog"
        aria-label="Blocked pop-ups"
      >
        <div className="zan-glass-card" style={{ padding: 12, display: "flex", flexDirection: "column", gap: 8 }}>
          <div style={{ display: "flex", alignItems: "center", justifyContent: "space-between", gap: 8 }}>
            <span style={{ display: "inline-flex", alignItems: "center", gap: 6, fontSize: 13, fontWeight: 600 }}>
              <ShellIcon name="alert-triangle" size={14} />
              Pop-ups blocked
            </span>
            <button type="button" className="zan-capsule-btn" aria-label="Close" onClick={onClose}>
              <span className="zan-capsule-btn-face"><ShellIcon name="close" size={14} /></span>
            </button>
          </div>
          {popups === null ? (
            <div style={{ fontSize: 12, color: "var(--ink-secondary)" }}>Loading…</div>
          ) : popups.length === 0 ? (
            <div style={{ fontSize: 12, color: "var(--ink-secondary)" }}>No blocked pop-ups on this page.</div>
          ) : (
            <div style={{ display: "flex", flexDirection: "column", gap: 4, maxHeight: 220, overflowY: "auto" }}>
              {popups.map((p) => (
                <button
                  key={p.id}
                  type="button"
                  className="zan-menu-item"
                  title={p.url}
                  onClick={() => {
                    void shell.allowBlockedPopup(p.id, tabId).then(() => onClose());
                  }}
                >
                  <ShellIcon name="external-link" size={14} />
                  <span className="zan-menu-item-label" style={{ overflow: "hidden", textOverflow: "ellipsis", whiteSpace: "nowrap" }}>
                    {shellUrlParts(p.url).host || p.url}
                  </span>
                  <span style={{ fontSize: 11, color: "var(--accent-text)", fontWeight: 500, flexShrink: 0 }}>Allow</span>
                </button>
              ))}
            </div>
          )}
        </div>
      </div>
    </>
  );
}

function NavHistoryPopover({
  shell,
  direction,
  anchor,
  onClose,
}: {
  shell: ZanShellStore;
  direction: "back" | "forward";
  anchor: { x: number; y: number };
  onClose: () => void;
}) {
  const [entries, setEntries] = useState<ZanNavHistoryEntry[] | null>(null);
  const menuListRef = useRef<HTMLDivElement>(null);
  const hasAutoFocusedRef = useRef(false);
  const { listNavHistory } = shell;
  const tabId = shell.activeTab?.id;

  useEffect(() => {
    let alive = true;
    hasAutoFocusedRef.current = false;
    void listNavHistory(tabId).then((res) => {
      if (!alive) return;
      if (!res) {
        setEntries([]);
        return;
      }
      const filtered =
        direction === "back"
          ? res.entries.filter((e) => e.index < res.currentIndex).reverse()
          : res.entries.filter((e) => e.index > res.currentIndex);
      setEntries(filtered);
    });
    return () => {
      alive = false;
    };
  }, [listNavHistory, tabId, direction]);

  useEffect(() => {
    if (hasAutoFocusedRef.current || !entries || entries.length === 0) return;
    hasAutoFocusedRef.current = true;
    const first = menuListRef.current?.querySelector<HTMLButtonElement>('[role="menuitem"]');
    first?.focus();
  }, [entries]);

  const onMenuKeyDown = (e: React.KeyboardEvent<HTMLDivElement>) => {
    const items = Array.from(menuListRef.current?.querySelectorAll<HTMLButtonElement>('[role="menuitem"]') || []);
    if (items.length === 0) return;
    const idx = items.indexOf(document.activeElement as HTMLButtonElement);
    if (e.key === "ArrowDown") {
      e.preventDefault();
      items[(idx + 1 + items.length) % items.length]?.focus();
    } else if (e.key === "ArrowUp") {
      e.preventDefault();
      items[(idx - 1 + items.length) % items.length]?.focus();
    } else if (e.key === "Home") {
      e.preventDefault();
      items[0]?.focus();
    } else if (e.key === "End") {
      e.preventDefault();
      items[items.length - 1]?.focus();
    }
  };

  const pos = clampPosition(anchor.x, anchor.y, 260, 260);
  return (
    <>
      <div className="zan-overlay-backdrop" onMouseDown={onClose} />
      <div
        className="zan-glass-panel zan-menu-panel"
        style={{ ...pos, width: "min(260px, calc(100vw - 16px))" }}
        role="menu"
        aria-label={direction === "back" ? "Back history" : "Forward history"}
        onKeyDown={onMenuKeyDown}
      >
        <div className="zan-glass-card">
          <div ref={menuListRef} className="zan-menu-list" style={{ maxHeight: 280, overflowY: "auto" }}>
            {entries === null ? (
              <div style={{ padding: "8px 10px", fontSize: 12, color: "var(--ink-secondary)" }}>Loading…</div>
            ) : entries.length === 0 ? (
              <div style={{ padding: "8px 10px", fontSize: 12, color: "var(--ink-secondary)" }}>
                {direction === "back" ? "No previous pages" : "No forward pages"}
              </div>
            ) : (
              entries.map((e) => (
                <button
                  key={e.index}
                  type="button"
                  role="menuitem"
                  className="zan-menu-item"
                  title={e.url}
                  onClick={() => {
                    onClose();
                    void shell.goToNavIndex(e.index, tabId);
                  }}
                >
                  <SiteTile url={e.url} size={15} isNativeHost={shell.isNativeHost} />
                  <span
                    className="zan-menu-item-label"
                    style={{ overflow: "hidden", textOverflow: "ellipsis", whiteSpace: "nowrap" }}
                  >
                    {e.title || shellUrlParts(e.url).host || e.url}
                  </span>
                </button>
              ))
            )}
          </div>
        </div>
      </div>
    </>
  );
}
