import React, { useRef } from "react";
import type { ShellTab, SiteBoost } from "../core/types";
import type { ZanShellStore } from "../core/store";
import { isBlankOrNewTabUrl, shellUrlParts } from "../core/theme";
import { ShellIcon, SiteTile } from "./Icons";

export function PageStage({ shell }: { shell: ZanShellStore }) {
  const stageRef = useRef<HTMLDivElement>(null);
  const collapsed = shell.snapshot?.sidebar.collapsed ?? false;
  const isCreatingSpace = shell.sidebarMode === "createSpace";

  const primaryTab = shell.activeTab;
  const secondaryTab =
    shell.splitTabs.length >= 2
      ? shell.splitTabs.find((t) => t.id !== primaryTab?.id) || shell.splitTabs[1]
      : null;

  const leftTab = shell.panesSwapped && secondaryTab ? secondaryTab : primaryTab;
  const rightTab = shell.panesSwapped && secondaryTab ? primaryTab : secondaryTab;

  const handleSplitDrag = (e: React.PointerEvent) => {
    const el = stageRef.current;
    if (!el) return;
    (e.currentTarget as HTMLElement).setPointerCapture(e.pointerId);
    const rect = el.getBoundingClientRect();
    const move = (ev: PointerEvent) => {
      let r = (ev.clientX - rect.left) / rect.width;
      r = Math.max(0.25, Math.min(0.75, r));
      if (Math.abs(r - 0.5) < 0.015) r = 0.5;
      shell.setSplitRatio(r);
    };
    const up = () => {
      window.removeEventListener("pointermove", move);
      window.removeEventListener("pointerup", up);
    };
    window.addEventListener("pointermove", move);
    window.addEventListener("pointerup", up);
  };

  return (
    <main className={`zan-stage-column${collapsed ? " is-sidebar-collapsed" : ""}`}>
      {/* Compact toolbar shown when sidebar is hidden */}
      {collapsed && (
        <div className="zan-compact-toolbar">
          <button
            type="button"
            className="zan-frame-icon-btn"
            title="Show sidebar (⌘S)"
            aria-label="Show sidebar"
            onClick={() => void shell.setSidebarCollapsed(false)}
          >
            <span className="zan-frame-icon-face"><ShellIcon name="panel-left" size={16} /></span>
          </button>
          <button type="button" className="zan-frame-icon-btn" title="Back" onClick={() => void shell.executeCommand("back")}>
            <span className="zan-frame-icon-face"><ShellIcon name="chevron-left" size={16} /></span>
          </button>
          <button type="button" className="zan-frame-icon-btn" title="Forward" onClick={() => void shell.executeCommand("forward")}>
            <span className="zan-frame-icon-face"><ShellIcon name="chevron-right" size={16} /></span>
          </button>
          <button type="button" className="zan-frame-icon-btn" title="Reload" onClick={() => void shell.executeCommand("reload")}>
            <span className="zan-frame-icon-face"><ShellIcon name="refresh" size={15} /></span>
          </button>
          <div style={{ flex: 1, display: "flex", justifyContent: "center" }}>
            <button
              type="button"
              className="zan-address-capsule"
              style={{ width: "min(520px, 100%)", padding: "0 12px", justifyContent: "center", gap: 6 }}
              onClick={() =>
                shell.openCmdK({
                  intent: "navigate",
                  scope: "all",
                  initialQuery: isBlankOrNewTabUrl(primaryTab?.url) ? "" : primaryTab?.url || "",
                })
              }
            >
              <ShellIcon
                name={shellUrlParts(primaryTab?.url || "").security === "https" ? "lock" : "globe"}
                size={12}
              />
              <span className="zan-address-host" style={{ flex: "0 1 auto", textAlign: "center" }}>
                {shellUrlParts(primaryTab?.url || "").host || "Search or enter URL"}
              </span>
            </button>
          </div>
        </div>
      )}

      {/* Optional Bookmarks Bar */}
      {shell.data.bookmarksBarVisible && (
        <div className="zan-bookmarks-bar" aria-label="Bookmarks bar">
          {shell.data.bookmarks.map((bm) => (
            <button
              key={bm.id}
              type="button"
              className="zan-bookmark-chip"
              onClick={(e) => {
                // Arc: Shift+Click previews the bookmark in Peek.
                if (e.shiftKey && shell.hasPeekHost) {
                  void shell.openPeek(bm.url);
                  return;
                }
                void shell.navigate(bm.url);
              }}
            >
              <SiteTile url={bm.url} size={14} isNativeHost={shell.isNativeHost} />
              <span>{bm.title.length > 24 ? `${bm.title.slice(0, 23)}…` : bm.title}</span>
            </button>
          ))}
        </div>
      )}

      {/* Main Stage (Single Card / Split View / Peek) */}
      <div ref={stageRef} className={`zan-stage-host${isCreatingSpace ? " is-blurred" : ""}`}>
        {isCreatingSpace && <div className="zan-create-scrim" />}

        {/* Primary Card */}
        <div
          className={[
            "zan-page-card",
            shell.pageLayout === "peek" ? "is-receded" : "",
            shell.pageLayout === "split" && leftTab?.id === primaryTab?.id ? "is-split-active" : "",
          ]
            .filter(Boolean)
            .join(" ")}
          style={shell.pageLayout === "split" ? { flex: "none", width: `calc(${shell.splitRatio * 100}% - 4px)` } : undefined}
          onClick={() => {
            if (shell.pageLayout === "split" && leftTab && !leftTab.active) {
              void shell.activateTab(leftTab.id);
            }
          }}
        >
          {leftTab?.loading && <div className="zan-load-line" />}
          <PreviewDocument
            tab={leftTab}
            shell={shell}
            boost={leftTab ? shell.data.boosts.find((b) => b.host === shellUrlParts(leftTab.url).host && b.enabled) || null : null}
          />
        </div>

        {/* Split View Divider + Secondary Card */}
        {shell.pageLayout === "split" && rightTab && (
          <>
            <div
              className="zan-split-divider"
              role="separator"
              aria-orientation="vertical"
              title="Drag to resize split panes (double-click to reset)"
              onPointerDown={handleSplitDrag}
              onDoubleClick={() => shell.setSplitRatio(0.5)}
            />
            <div
              className={`zan-page-card${rightTab.id === primaryTab?.id ? " is-split-active" : ""}`}
              style={{ flex: 1 }}
              onClick={() => {
                if (!rightTab.active) void shell.activateTab(rightTab.id);
              }}
            >
              {rightTab.loading && <div className="zan-load-line" />}
              <PreviewDocument
                tab={rightTab}
                shell={shell}
                boost={shell.data.boosts.find((b) => b.host === shellUrlParts(rightTab.url).host && b.enabled) || null}
              />
            </div>
          </>
        )}

        {/* Arc Peek Overlay */}
        {shell.pageLayout === "peek" && shell.peekUrl && (
          <div className="zan-peek-veil" onClick={() => void shell.closePeek()}>
            <div className="zan-peek-frame" onClick={(e) => e.stopPropagation()}>
              <div className="zan-peek-card">
                <PreviewDocument
                  tab={{
                    id: -1,
                    index: 0,
                    title: shell.peekState?.title || shellUrlParts(shell.peekUrl).host,
                    url: shell.peekUrl,
                    pinned: false,
                    active: true,
                    loading: Boolean(shell.peekState?.loading),
                    splitId: null,
                    spaceId: shell.activeSpace?.id || "work",
                    folderId: "",
                    favoriteId: "",
                    playingAudio: false,
                    muted: false,
                    inPip: false,
                    unloaded: false,
                    readerMode: false,
                  }}
                  shell={shell}
                  boost={null}
                  isPeek
                />
              </div>
              <div className="zan-peek-rail">
                <button
                  type="button"
                  className="zan-peek-rail-btn is-close"
                  title="Close Peek (Esc)"
                  aria-label="Close Peek"
                  onClick={() => void shell.closePeek()}
                >
                  <ShellIcon name="close" size={16} />
                </button>
                <button
                  type="button"
                  className="zan-peek-rail-btn"
                  title="Expand to full tab"
                  aria-label="Expand to full tab"
                  onClick={() => void shell.promotePeekToTab()}
                >
                  <ShellIcon name="external-link" size={15} />
                </button>
                <button
                  type="button"
                  className="zan-peek-rail-btn"
                  title="Open in Split View"
                  aria-label="Open in Split View"
                  onClick={() => void shell.openPeekInSplit()}
                >
                  <ShellIcon name="panel-right" size={15} />
                </button>
              </div>
            </div>
          </div>
        )}
      </div>
    </main>
  );
}

function PreviewDocument({
  tab,
  shell,
  boost,
  isPeek = false,
}: {
  tab: ShellTab | null;
  shell: ZanShellStore;
  boost: SiteBoost | null;
  isPeek?: boolean;
}) {
  if (!tab || tab.url === "chrome://newtab/" || tab.url === "about:blank") {
    return (
      <div style={{ flex: 1, display: "flex", flexDirection: "column", alignItems: "center", justifyContent: "center", padding: 40, gap: 20 }}>
        <div style={{ fontSize: 28, fontWeight: 600, letterSpacing: "-0.02em", color: "var(--ink)" }}>
          {shell.activeSpace?.name || "Zan"}
        </div>
        <button
          type="button"
          className="zan-address-capsule"
          style={{ width: "min(460px, 100%)", height: 42, padding: "0 14px", gap: 10 }}
          onClick={() => shell.openCmdK({ intent: "navigate", scope: "all", initialQuery: "" })}
        >
          <ShellIcon name="search" size={16} />
          <span style={{ color: "var(--ink-secondary)", fontSize: 14 }}>Search or enter URL…</span>
        </button>
        <div style={{ display: "grid", gridTemplateColumns: "repeat(4, 92px)", gap: 12 }}>
          {shell.data.favorites.slice(0, 4).map((fav) => (
            <button
              key={fav.id}
              type="button"
              onClick={() => void shell.selectFavorite(fav)}
              style={{
                display: "flex",
                flexDirection: "column",
                alignItems: "center",
                gap: 8,
                padding: 12,
                borderRadius: 12,
                background: "var(--card-secondary)",
              }}
            >
              <SiteTile url={fav.url} size={28} isNativeHost={shell.isNativeHost} />
              <span style={{ fontSize: 12, color: "var(--ink)", whiteSpace: "nowrap", overflow: "hidden", textOverflow: "ellipsis", maxWidth: "100%" }}>
                {fav.title}
              </span>
            </button>
          ))}
        </div>
      </div>
    );
  }

  const { host, rest } = shellUrlParts(tab.url);
  const fontMap: Record<SiteBoost["fontFamily"], string> = {
    default: "inherit",
    sans: "-apple-system, BlinkMacSystemFont, sans-serif",
    serif: "Georgia, 'Iowan Old Style', serif",
    mono: "ui-monospace, SFMono-Regular, Menlo, monospace",
  };

  const docStyle: React.CSSProperties = {
    flex: 1,
    overflowY: "auto",
    padding: tab.readerMode ? "48px 18%" : "36px 48px",
    background: boost ? boost.bgTint : "var(--card)",
    color: boost ? boost.textTint : "var(--ink)",
    fontFamily: tab.readerMode
      ? "Georgia, 'Iowan Old Style', serif"
      : boost
        ? fontMap[boost.fontFamily]
        : undefined,
    fontSize: `${Math.round((boost ? boost.fontScale : 1) * (shell.activeZoom / 100) * 15)}px`,
    lineHeight: 1.65,
  };

  return (
    <div style={docStyle}>
      <div style={{ maxWidth: 680, margin: "0 auto", display: "flex", flexDirection: "column", gap: 18 }}>
        <div style={{ display: "flex", alignItems: "center", gap: 10, fontSize: 12, opacity: 0.66 }}>
          <SiteTile url={tab.url} size={18} isNativeHost={shell.isNativeHost} />
          <span>{host}{rest}</span>
          {tab.readerMode && (
            <span style={{ padding: "2px 8px", borderRadius: 99, background: "var(--row-hover)", fontWeight: 500 }}>
              Reader mode
            </span>
          )}
          {boost && (
            <span style={{ padding: "2px 8px", borderRadius: 99, background: "rgba(175,82,222,0.14)", color: "var(--boost-mark)", fontWeight: 500 }}>
              Boost active
            </span>
          )}
          {isPeek && (
            <span style={{ padding: "2px 8px", borderRadius: 99, background: "var(--row-hover)", fontWeight: 500 }}>
              Peek
            </span>
          )}
        </div>

        <h1 style={{ margin: 0, fontSize: 28, fontWeight: 700, letterSpacing: "-0.02em", lineHeight: 1.2 }}>
          {tab.title || host}
        </h1>

        <p style={{ margin: 0, opacity: 0.86 }}>
          Zan runs on a prebuilt Chromium M159 (<code>//chrome</code>) host with a hot-reloadable Arc-inspired shell ported from Farview Shell 3.
          In the native Chromium app, this area is Chromium&apos;s real multi-process WebContents, native Split View, extensions, and autofill;
          the sidebar on the left runs this exact WebUI at <code>chrome://zan-shell/</code> over <code>window.zan</code>.
        </p>

        <div style={{ display: "flex", flexWrap: "wrap", gap: 8 }}>
          {shell.hasPeekHost && (
            <button
              type="button"
              className="zan-btn-secondary"
              style={{ width: "auto", padding: "0 12px" }}
              onClick={() => void shell.openPeek("https://drafts.csswg.org/css-grid-3/")}
            >
              Preview link in Peek
            </button>
          )}
          <button
            type="button"
            className="zan-btn-secondary"
            style={{ width: "auto", padding: "0 12px" }}
            onClick={() => void shell.toggleSplit()}
          >
            {tab.splitId ? "Close Split View" : "Open Split View"}
          </button>
          <button
            type="button"
            className="zan-btn-secondary"
            style={{ width: "auto", padding: "0 12px" }}
            onClick={() => shell.setOverlay({ kind: "boosts", host: host || "notes.example.com" })}
          >
            Customize with Boost
          </button>
          <button
            type="button"
            className="zan-btn-secondary"
            style={{ width: "auto", padding: "0 12px" }}
            onClick={() => shell.toggleReaderMode(tab.id)}
          >
            {tab.readerMode ? "Exit Reader mode" : "Reader mode"}
          </button>
        </div>

        <div
          style={{
            padding: 20,
            borderRadius: 12,
            border: boost ? "0.5px solid rgba(128,128,128,0.22)" : "0.5px solid var(--separator)",
            background: boost ? "rgba(128,128,128,0.08)" : "var(--card-secondary)",
            display: "flex",
            flexDirection: "column",
            gap: 8,
            fontSize: 13,
          }}
        >
          <div style={{ fontWeight: 600 }}>Host Inversion Architecture</div>
          <div style={{ opacity: 0.82 }}>
            Spaces, themes (multi-point gradients + grain + intensity), Favorites, Folders, Today Clear with Undo, Library,
            Mini Media Player, and the unified Command Palette (⌘K / ⌘L) live in <code>shell/</code> and sync live tabs,
            pinning, reordering, navigation, and native Split View directly with Chromium M159 via <code>window.zan</code>.
          </div>
        </div>
      </div>
    </div>
  );
}
