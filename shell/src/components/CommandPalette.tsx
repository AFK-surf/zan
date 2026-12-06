import { useEffect, useMemo, useRef, useState } from "react";
import type { PaletteMode } from "../core/types";
import type { ZanShellStore } from "../core/store";
import { buildCommandPaletteRows, looksLikeUrl, type CommandPaletteRow } from "../core/commandRank";
import { shellPaletteSelectedFill } from "../core/theme";
import { ShellIcon, SiteTile } from "./Icons";

interface CommandPaletteProps {
  shell: ZanShellStore;
  mode: PaletteMode;
  initialQuery?: string;
  isMac: boolean;
  compact: boolean;
  onClose: () => void;
}

export function CommandPalette({ shell, mode, initialQuery = "", isMac, compact, onClose }: CommandPaletteProps) {
  const [query, setQuery] = useState(initialQuery);
  const [selectedIndex, setSelectedIndex] = useState(0);
  const [userNavigated, setUserNavigated] = useState(false);
  const [hintsOpen, setHintsOpen] = useState(false);
  const inputRef = useRef<HTMLInputElement>(null);
  const rowRefs = useRef<Array<HTMLButtonElement | null>>([]);

  useEffect(() => {
    const el = inputRef.current;
    if (!el) return;
    el.focus();
    if (initialQuery) el.select();
  }, [initialQuery]);

  const rows = useMemo(
    () =>
      buildCommandPaletteRows(
        mode,
        query,
        {
          activeTab: shell.activeTab,
          spaces: shell.data.spaces,
          activeSpaceId: shell.activeSpace?.id || "work",
          tabs: shell.tabs,
          bookmarks: shell.data.bookmarks,
          history: shell.data.history,
          closedCount: shell.data.archivedTabs.length,
          isMac,
          sidebarCollapsed: shell.snapshot?.sidebar.collapsed ?? false,
          bookmarksBarVisible: shell.data.bookmarksBarVisible,
          dark: shell.dark,
          isNativeHost: shell.isNativeHost,
        },
        8,
      ),
    [
      mode,
      query,
      shell.activeTab,
      shell.data.spaces,
      shell.activeSpace?.id,
      shell.tabs,
      shell.data.bookmarks,
      shell.data.history,
      shell.data.archivedTabs.length,
      isMac,
      shell.snapshot?.sidebar.collapsed,
      shell.data.bookmarksBarVisible,
      shell.dark,
      shell.isNativeHost,
    ],
  );

  const safeIdx = Math.min(selectedIndex, Math.max(0, rows.length - 1));
  const selectedFill = useMemo(
    () => shellPaletteSelectedFill(shell.effectiveTheme.points[0]?.hex || "#007AFF"),
    [shell.effectiveTheme],
  );

  // Scroll highlighted row into view during keyboard navigation
  useEffect(() => {
    const el = rowRefs.current[safeIdx];
    if (el && typeof el.scrollIntoView === "function") {
      el.scrollIntoView({ block: "nearest" });
    }
  }, [safeIdx]);

  const executeRow = async (row: CommandPaletteRow) => {
    onClose();
    switch (row.kind) {
      case "switchTab":
        if (row.tabId !== undefined) await shell.activateTab(row.tabId);
        break;
      case "switchSpace":
        if (row.spaceId) shell.selectSpace(row.spaceId);
        break;
      case "bookmark":
      case "history":
      case "navigateUrl":
      case "searchWeb":
        if (row.url) await shell.navigate(row.url);
        break;
      case "calc":
        if (row.calcResult) {
          try {
            await navigator.clipboard?.writeText(row.calcResult);
          } catch {
            // ignore
          }
          shell.showToast({ kind: "success", title: `Copied ${row.calcResult}` });
        }
        break;
      case "action":
        await shell.runAction(row.id);
        break;
    }
  };

  const placeholder =
    mode === "tabSearch"
      ? "Search open tabs…"
      : mode === "commandBar"
        ? "Type a command or search…"
        : "Search or Enter URL…";

  const trimmedQuery = query.trim();
  const leadingUrl = mode === "omnibox" && trimmedQuery && looksLikeUrl(trimmedQuery) ? trimmedQuery : "";

  const submitPalette = () => {
    if (mode === "omnibox" && !trimmedQuery && !userNavigated) {
      onClose();
      return;
    }
    const chosen = rows[safeIdx];
    if (chosen) {
      void executeRow(chosen);
    } else if (trimmedQuery) {
      onClose();
      void shell.navigate(trimmedQuery);
    } else {
      onClose();
    }
  };

  return (
    <>
      <div className="zan-overlay-backdrop" onMouseDown={onClose} />
      <div
        className={`zan-glass-panel zan-palette-wrap${compact ? " is-compact" : ""}`}
        role="dialog"
        aria-label={mode === "commandBar" ? "Command Bar" : mode === "tabSearch" ? "Search Tabs" : "Address Bar"}
        onKeyDown={(e) => {
          if (e.nativeEvent.isComposing) return;
          if (e.key === "Escape") {
            e.preventDefault();
            e.stopPropagation();
            onClose();
          }
        }}
      >
        <div className="zan-glass-card">
          <form
            className="zan-palette-field-row"
            onSubmit={(e) => {
              e.preventDefault();
              submitPalette();
            }}
          >
            <span style={{ width: 22, height: 22, display: "inline-flex", alignItems: "center", justifyContent: "center", color: "var(--ink-secondary)", flexShrink: 0 }}>
              {leadingUrl ? (
                <SiteTile url={leadingUrl} size={18} isNativeHost={shell.isNativeHost} />
              ) : (
                <ShellIcon name="search" size={compact ? 16 : 18} />
              )}
            </span>
            <input
              ref={inputRef}
              className="zan-palette-input"
              value={query}
              placeholder={placeholder}
              spellCheck={false}
              autoComplete="off"
              onChange={(e) => {
                setQuery(e.target.value);
                setSelectedIndex(0);
                setUserNavigated(false);
              }}
              onKeyDown={(e) => {
                if (e.nativeEvent.isComposing) return;
                if (e.key === "Enter") {
                  e.preventDefault();
                  submitPalette();
                } else if (e.key === "ArrowDown") {
                  e.preventDefault();
                  setUserNavigated(true);
                  setSelectedIndex((i) => (rows.length ? (i + 1) % rows.length : 0));
                } else if (e.key === "ArrowUp") {
                  e.preventDefault();
                  setUserNavigated(true);
                  setSelectedIndex((i) => (rows.length ? (i - 1 + rows.length) % rows.length : 0));
                } else if (e.key === "Tab") {
                  // Keep Tab inside the palette (cycles rows instead of leaking focus behind backdrop)
                  e.preventDefault();
                  if (rows.length > 0) {
                    setUserNavigated(true);
                    setSelectedIndex((i) => (e.shiftKey ? (i - 1 + rows.length) % rows.length : (i + 1) % rows.length));
                  }
                }
              }}
            />
            {!compact && (
              <button
                type="button"
                title="Keyboard hints"
                aria-label="Keyboard hints"
                onClick={() => {
                  setHintsOpen((v) => !v);
                  inputRef.current?.focus();
                }}
                style={{
                  width: 30,
                  height: 30,
                  borderRadius: 999,
                  border: "0.5px solid var(--separator)",
                  background: hintsOpen ? "var(--card-secondary)" : "var(--card)",
                  color: "var(--ink-secondary)",
                  display: "inline-flex",
                  alignItems: "center",
                  justifyContent: "center",
                  flexShrink: 0,
                }}
              >
                <ShellIcon name="info" size={14} />
              </button>
            )}
          </form>

          {rows.length > 0 && (
            <>
              <div className="zan-palette-rule" />
              <div className="zan-palette-rows" role="listbox">
                {rows.map((row, idx) => {
                  const isSel = idx === safeIdx;
                  const showsSite =
                    (row.kind === "switchTab" || row.kind === "bookmark" || row.kind === "history" || row.kind === "navigateUrl") &&
                    Boolean(row.url);
                  return (
                    <button
                      key={row.key}
                      ref={(el) => {
                        rowRefs.current[idx] = el;
                      }}
                      type="button"
                      role="option"
                      aria-selected={isSel}
                      className={`zan-palette-row${isSel ? " is-selected" : ""}`}
                      style={{ background: isSel ? selectedFill : "transparent" }}
                      onMouseMove={() => {
                        if (selectedIndex !== idx) {
                          setSelectedIndex(idx);
                          setUserNavigated(true);
                        }
                      }}
                      onClick={() => void executeRow(row)}
                    >
                      {showsSite ? (
                        <SiteTile url={row.url!} size={compact ? 18 : 22} isNativeHost={shell.isNativeHost} />
                      ) : row.kind === "switchSpace" && row.spaceColor ? (
                        <span
                          className="zan-mono-tile"
                          style={{
                            width: compact ? 20 : 24,
                            height: compact ? 20 : 24,
                            background: isSel ? "rgba(255,255,255,0.22)" : shellPaletteSelectedFill(row.spaceColor),
                            color: "#ffffff",
                          }}
                        >
                          <ShellIcon name="layers" size={13} />
                        </span>
                      ) : (
                        <span
                          className="zan-mono-tile"
                          style={{
                            width: compact ? 20 : 24,
                            height: compact ? 20 : 24,
                            ...(isSel ? { background: "rgba(255,255,255,0.22)", color: "#ffffff" } : {}),
                          }}
                        >
                          <ShellIcon name={row.iconName} size={13} />
                        </span>
                      )}

                      <span className="zan-palette-row-main">
                        <span className="zan-palette-row-title">{row.title}</span>
                        {!compact && row.detail && <span className="zan-palette-row-detail">{row.detail}</span>}
                      </span>

                      <span className="zan-palette-row-trail">
                        {row.shortcut ? (
                          <span>{row.shortcut}</span>
                        ) : (row.kind === "switchTab" || isSel) && row.actionLabel ? (
                          <>
                            {!compact && <span>{row.actionLabel}</span>}
                            <span className="zan-palette-arrow-pill">
                              <ShellIcon name="arrow-right" size={12} />
                            </span>
                          </>
                        ) : null}
                      </span>
                    </button>
                  );
                })}
              </div>
            </>
          )}

          {hintsOpen && !compact && (
            <div className="zan-palette-hints">
              <span><span className="zan-kbd">↑</span> <span className="zan-kbd">↓</span> Move</span>
              <span><span className="zan-kbd">↩</span> Open</span>
              <span><span className="zan-kbd">Esc</span> Close</span>
            </div>
          )}
        </div>
      </div>
    </>
  );
}
