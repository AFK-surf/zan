import { useEffect, useMemo, useRef, useState } from "react";
import type { ZanCmdKIntent, ZanCmdKScope } from "../core/types";
import type { ZanShellStore } from "../core/store";
import { buildCommandPaletteRows, looksLikeUrl, type CommandPaletteRow } from "../core/commandRank";
import { isPeekableUrl } from "../core/peek";
import { shellPaletteSelectedFill } from "../core/theme";
import { ShellIcon, SiteTile } from "./Icons";

interface CommandPaletteProps {
  shell: ZanShellStore;
  intent: ZanCmdKIntent;
  initialScope?: ZanCmdKScope;
  initialQuery?: string;
  isMac: boolean;
  compact: boolean;
  onClose: () => void;
}

export function CommandPalette({
  shell,
  intent,
  initialScope = "all",
  initialQuery = "",
  isMac,
  compact,
  onClose,
}: CommandPaletteProps) {
  const [query, setQuery] = useState(initialQuery);
  const [scope, setScope] = useState<ZanCmdKScope>(initialScope);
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

  // Refresh real Chromium Bookmarks & query HistoryService in Cmd+K (2C browserData)
  useEffect(() => {
    if (!shell.hasBrowserDataHost) return;
    void shell.refreshNativeBookmarks();
  }, [shell.hasBrowserDataHost, shell.refreshNativeBookmarks]);

  useEffect(() => {
    if (!shell.hasBrowserDataHost) return;
    const tid = window.setTimeout(() => {
      void shell.searchHostHistory(query);
    }, query.trim() ? 100 : 0);
    return () => window.clearTimeout(tid);
  }, [shell.hasBrowserDataHost, shell.searchHostHistory, query]);

  const rows = useMemo(
    () =>
      buildCommandPaletteRows(
        intent,
        scope,
        query,
        {
          activeTab: shell.activeTab,
          spaces: shell.data.spaces,
          activeSpaceId: shell.activeSpace?.id || "work",
          tabs: shell.tabs,
          bookmarks: shell.effectiveBookmarks,
          history: shell.effectiveHistory,
          closedCount: shell.effectiveArchivedTabs.length,
          isMac,
          sidebarCollapsed: shell.snapshot?.sidebar.collapsed ?? false,
          bookmarksBarVisible: shell.data.bookmarksBarVisible,
          dark: shell.dark,
          isNativeHost: shell.isNativeHost,
          canPeek: shell.hasPeekHost,
          canTabMeta: shell.hasTabMetaHost,
          canPagePrimitives: shell.hasPagePrimitivesHost || !shell.isNativeHost,
          canBoosts: shell.hasScopedBoostHost || !shell.isNativeHost,
          canWindowControls: shell.hasWindowControlsHost,
          canNativePages: shell.hasNativePagesHost,
          canSplitControls: shell.hasSplitControlsHost,
          pwaInstallable: shell.pwaInstallable,
          canPipControls: shell.hasPipControlsHost,
          topToolbarVisible: shell.topToolbarVisible,
          shortcuts: shell.shortcuts,
        },
        8,
      ),
    [
      intent,
      scope,
      query,
      shell.activeTab,
      shell.data.spaces,
      shell.activeSpace?.id,
      shell.tabs,
      shell.effectiveBookmarks,
      shell.effectiveHistory,
      shell.effectiveArchivedTabs.length,
      isMac,
      shell.snapshot?.sidebar.collapsed,
      shell.data.bookmarksBarVisible,
      shell.dark,
      shell.isNativeHost,
      shell.hasPeekHost,
      shell.hasTabMetaHost,
      shell.hasPagePrimitivesHost,
      shell.hasScopedBoostHost,
      shell.hasWindowControlsHost,
      shell.hasNativePagesHost,
      shell.hasSplitControlsHost,
      shell.pwaInstallable,
      shell.hasPipControlsHost,
      shell.topToolbarVisible,
      shell.shortcuts,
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

  // Arc: Shift+Enter / Shift+Click previews a page result in Peek instead of opening it.
  const canPeekRow = (row: CommandPaletteRow | undefined): row is CommandPaletteRow & { url: string } =>
    Boolean(
      shell.hasPeekHost &&
        row?.url &&
        (row.kind === "switchTab" ||
          row.kind === "bookmark" ||
          row.kind === "history" ||
          row.kind === "navigateUrl" ||
          row.kind === "searchWeb") &&
        isPeekableUrl(row.url),
    );

  const peekRow = async (row: CommandPaletteRow & { url: string }) => {
    onClose();
    await shell.openPeek(row.url);
  };

  const executeRow = async (row: CommandPaletteRow, opts?: { peek?: boolean }) => {
    if (opts?.peek && canPeekRow(row)) {
      await peekRow(row);
      return;
    }
    const transitionsInOverlay =
      row.kind === "action" && (row.id === "open_zan_settings" || row.id === "import_from_arc");
    if (!transitionsInOverlay) {
      onClose();
    }
    switch (row.kind) {
      case "switchTab":
        if (row.tabId !== undefined) await shell.activateTab(row.tabId);
        break;
      case "switchSpace":
        if (row.spaceId) shell.selectSpace(row.spaceId);
        break;
      case "bookmark":
      case "history":
        if (row.url) {
          await shell.openExactUrl(row.url, intent === "newTab");
        }
        break;
      case "navigateUrl":
      case "searchWeb":
        if (row.url) {
          if (intent === "newTab") await shell.createTab(row.url);
          else await shell.navigate(row.url);
        }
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
    scope === "tabs"
      ? "Search open tabs…"
      : intent === "newTab"
        ? "Search, enter URL, or run command in new tab…"
        : "Search, enter URL, or type a command…";

  const trimmedQuery = query.trim();
  const leadingUrl = scope === "all" && trimmedQuery && looksLikeUrl(trimmedQuery) ? trimmedQuery : "";

  const submitPalette = (peek = false) => {
    if (scope === "tabs") {
      // Tab-only search must never send unmatched queries out to a web search engine.
      const chosenTab = rows[safeIdx];
      if (chosenTab) void executeRow(chosenTab, { peek });
      return;
    }
    if (!trimmedQuery && !userNavigated && intent === "navigate") {
      onClose();
      return;
    }
    const chosen = rows[safeIdx];
    if (chosen) {
      void executeRow(chosen, { peek });
    } else if (trimmedQuery) {
      onClose();
      if (intent === "newTab") void shell.createTab(trimmedQuery);
      else void shell.navigate(trimmedQuery);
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
        aria-label={scope === "tabs" ? "Search Tabs" : intent === "newTab" ? "New Tab Command Bar" : "Command Bar"}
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
            <span
              style={{
                width: 22,
                height: 22,
                display: "inline-flex",
                alignItems: "center",
                justifyContent: "center",
                color: "var(--ink-secondary)",
                flexShrink: 0,
              }}
            >
              {leadingUrl ? (
                <SiteTile url={leadingUrl} size={18} isNativeHost={shell.isNativeHost} />
              ) : intent === "newTab" && !trimmedQuery && scope === "all" ? (
                <ShellIcon name="plus" size={compact ? 16 : 18} />
              ) : (
                <ShellIcon name="search" size={compact ? 16 : 18} />
              )}
            </span>

            {scope === "tabs" && (
              <button
                type="button"
                className="zan-palette-scope-chip"
                title="Clear Tabs filter (Backspace)"
                onClick={() => {
                  setScope("all");
                  setSelectedIndex(0);
                  inputRef.current?.focus();
                }}
              >
                <span>Tabs</span>
                <ShellIcon name="close" size={11} />
              </button>
            )}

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
                if (e.key === "Backspace" && !query && scope === "tabs") {
                  e.preventDefault();
                  setScope("all");
                  setSelectedIndex(0);
                } else if (e.key === "Enter") {
                  e.preventDefault();
                  submitPalette(e.shiftKey);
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

            {!compact && intent === "newTab" && (
              <span className="zan-palette-intent-pill">New Tab</span>
            )}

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

          {rows.length > 0 ? (
            <>
              <div className="zan-palette-rule" />
              <div className="zan-palette-rows" role="listbox">
                {rows.map((row, idx) => {
                  const isSel = idx === safeIdx;
                  const showsSite =
                    (row.kind === "switchTab" ||
                      row.kind === "bookmark" ||
                      row.kind === "history" ||
                      row.kind === "navigateUrl") &&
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
                      onClick={(e) => void executeRow(row, { peek: e.shiftKey })}
                    >
                      {showsSite ? (
                        <SiteTile url={row.url || ""} size={18} isNativeHost={shell.isNativeHost} />
                      ) : row.kind === "switchSpace" ? (
                        <span
                          style={{
                            width: 18,
                            height: 18,
                            display: "inline-flex",
                            alignItems: "center",
                            justifyContent: "center",
                            flexShrink: 0,
                          }}
                        >
                          <span
                            style={{
                              width: 10,
                              height: 10,
                              borderRadius: 999,
                              background: isSel ? "#FFFFFF" : row.spaceColor || "var(--accent)",
                            }}
                          />
                        </span>
                      ) : (
                        <span
                          style={{
                            width: 18,
                            height: 18,
                            display: "inline-flex",
                            alignItems: "center",
                            justifyContent: "center",
                            flexShrink: 0,
                          }}
                        >
                          <ShellIcon name={row.iconName} size={16} />
                        </span>
                      )}

                      <span className="zan-palette-row-main">
                        <span className="zan-palette-row-title">{row.title}</span>
                        {!compact && row.detail && <span className="zan-palette-row-detail">{row.detail}</span>}
                      </span>

                      <span className="zan-palette-row-trail">
                        {!compact && row.actionLabel && <span>{row.actionLabel}</span>}
                        {!compact && row.shortcut && <span className="zan-kbd">{row.shortcut}</span>}
                        {(row.kind === "switchTab" ||
                          row.kind === "navigateUrl" ||
                          row.kind === "bookmark" ||
                          row.kind === "history" ||
                          row.kind === "searchWeb" ||
                          row.kind === "switchSpace") && (
                          <span className="zan-palette-arrow-pill">
                            <ShellIcon name="arrow-right" size={13} />
                          </span>
                        )}
                      </span>
                    </button>
                  );
                })}
              </div>
            </>
          ) : (
            scope === "tabs" && (
              <>
                <div className="zan-palette-rule" />
                <div className="zan-palette-empty" role="status">
                  <span>No matching open tabs</span>
                  {!compact && (
                    <button
                      type="button"
                      className="zan-palette-empty-btn"
                      onClick={() => {
                        setScope("all");
                        setSelectedIndex(0);
                        inputRef.current?.focus();
                      }}
                    >
                      Search everywhere
                    </button>
                  )}
                </div>
              </>
            )
          )}

          {hintsOpen && !compact && (
            <div className="zan-palette-hints">
              <span>↑↓ Navigate</span>
              <span>↵ Open / Run</span>
              <span>⌘K Unified Bar</span>
              <span>⌘L Edit URL</span>
              <span>⌘T New Tab</span>
              <span>⇧⌘A Tabs</span>
              {shell.hasPeekHost && <span>⇧↵ Peek</span>}
              <span>Esc Close</span>
            </div>
          )}
        </div>
      </div>
    </>
  );
}
