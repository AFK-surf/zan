import { useCallback, useEffect, useRef, useState } from "react";
import type { ZanShellStore } from "../core/store";
import type { ZanSettingsTab } from "../core/types";
import {
  DEFAULT_SHORTCUTS,
  findShortcutConflict,
  formatShortcutBinding,
  getReservedShortcutReason,
  shortcutBindingFromKeyEvent,
  shortcutChordKey,
  ZAN_GLOBAL_SHORTCUT_CATALOG,
  ZAN_SHORTCUT_CATALOG,
  type ZanShortcutBinding,
  type ZanShortcutId,
} from "../core/shortcuts";
import { AUTO_ARCHIVE_OPTIONS } from "../core/autoArchive";
import { parseArcSidebarJson, type ArcImportPreview, type ArcMergeResult } from "../core/arcImport";
import { ShellIcon } from "./Icons";
import { describeUpdateStatus } from "../core/updateStatus";

const FOCUSABLE_SELECTOR =
  'button:not([disabled]), [href], input:not([disabled]), select:not([disabled]), textarea:not([disabled]), [tabindex]:not([tabindex="-1"])';

const ARC_COPY_CMD_MAC = 'pbcopy < ~/Library/Application\\ Support/Arc/StorableSidebar.json';
const ARC_COPY_CMD_WIN = 'Get-Content (Get-ChildItem "$env:LOCALAPPDATA\\Packages\\TheBrowserCompany.Arc_*\\LocalCache\\Local\\Arc\\StorableSidebar.json" | Select-Object -First 1) -Raw | Set-Clipboard';
const ARC_PATH_WIN = "%LOCALAPPDATA%\\Packages\\TheBrowserCompany.Arc_*\\LocalCache\\Local\\Arc\\StorableSidebar.json";

const SETTINGS_TABS: ReadonlyArray<{ id: ZanSettingsTab; label: string }> = [
  { id: "general", label: "General" },
  { id: "shortcuts", label: "Shortcuts" },
  { id: "import", label: "Import" },
];

export function SettingsModal({
  shell,
  isMac,
  initialTab = "general",
  onClose,
}: {
  shell: ZanShellStore;
  isMac: boolean;
  initialTab?: ZanSettingsTab;
  onClose: () => void;
}) {
  const [tab, setTab] = useState<ZanSettingsTab>(initialTab);
  const [recordingId, setRecordingId] = useState<ZanShortcutId | null>(null);
  const [notice, setNotice] = useState<string>("");

  // Arc Migration Importer state
  const [arcText, setArcText] = useState<string>("");
  const [arcPreview, setArcPreview] = useState<ArcImportPreview | null>(null);
  const [arcError, setArcError] = useState<string>("");
  const [arcIncludeUnpinned, setArcIncludeUnpinned] = useState<boolean>(false);
  const [arcImporting, setArcImporting] = useState<boolean>(false);
  const [arcResult, setArcResult] = useState<ArcMergeResult | null>(null);
  const [arcDragging, setArcDragging] = useState<boolean>(false);
  const arcTextareaRef = useRef<HTMLTextAreaElement | null>(null);

  const dialogRef = useRef<HTMLDivElement | null>(null);
  const closeBtnRef = useRef<HTMLButtonElement | null>(null);
  const tabRefs = useRef<Record<ZanSettingsTab, HTMLButtonElement | null>>({
    general: null,
    shortcuts: null,
    import: null,
  });
  const fileInputRef = useRef<HTMLInputElement | null>(null);

  useEffect(() => {
    setTab(initialTab);
    setRecordingId(null);
  }, [initialTab]);

  // Move focus into the dialog on mount and restore focus to the opener on unmount.
  useEffect(() => {
    const opener = document.activeElement instanceof HTMLElement ? document.activeElement : null;
    closeBtnRef.current?.focus();
    return () => {
      if (opener && opener.isConnected) {
        opener.focus();
      }
    };
  }, []);

  // Keep Tab / Shift+Tab focus trapped inside the modal dialog and close on Escape when not recording.
  useEffect(() => {
    const onKeyDown = (e: KeyboardEvent) => {
      if (e.isComposing || recordingId) return;
      if (e.key === "Escape") {
        e.preventDefault();
        onClose();
        return;
      }
      if (e.key !== "Tab") return;
      const root = dialogRef.current;
      if (!root) return;
      const focusables = Array.from(root.querySelectorAll<HTMLElement>(FOCUSABLE_SELECTOR)).filter(
        (el) => el.offsetParent !== null,
      );
      if (focusables.length === 0) return;
      const first = focusables[0];
      const last = focusables[focusables.length - 1];
      const active = document.activeElement as HTMLElement | null;
      if (e.shiftKey) {
        if (!active || active === first || !root.contains(active)) {
          e.preventDefault();
          last.focus();
        }
      } else if (!active || active === last || !root.contains(active)) {
        e.preventDefault();
        first.focus();
      }
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [onClose, recordingId]);

  const applyShortcutBinding = useCallback(
    (targetId: ZanShortcutId, next: ZanShortcutBinding, customSuccessNotice?: string) => {
      const reservedReason = getReservedShortcutReason(next, isMac);
      if (reservedReason) {
        setNotice(reservedReason);
        return false;
      }
      const conflictId = findShortcutConflict(shell.shortcuts, targetId, next);
      let reassignedLabel = "";
      if (conflictId) {
        const conflictMeta = ZAN_SHORTCUT_CATALOG.find((c) => c.id === conflictId);
        reassignedLabel = conflictMeta?.label || conflictId;
        shell.setShortcutBinding(conflictId, { key: "", shift: false, alt: false });
      }
      shell.setShortcutBinding(targetId, next);
      if (customSuccessNotice) {
        setNotice(reassignedLabel ? `${customSuccessNotice} (Unassigned "${reassignedLabel}".)` : customSuccessNotice);
      } else if (reassignedLabel) {
        setNotice(`Reassigned from "${reassignedLabel}".`);
      } else {
        setNotice(`Bound to ${formatShortcutBinding(next, isMac)}.`);
      }
      return true;
    },
    [isMac, shell],
  );

  useEffect(() => {
    if (!recordingId) return;
    const onKeyDown = (e: KeyboardEvent) => {
      if (e.isComposing) return;
      e.preventDefault();
      e.stopPropagation();
      e.stopImmediatePropagation();
      if (e.key === "Escape") {
        setRecordingId(null);
        setNotice("Cancelled shortcut recording.");
        return;
      }
      if (e.key === "Backspace" || e.key === "Delete") {
        shell.setShortcutBinding(recordingId, { key: "", shift: false, alt: false });
        setRecordingId(null);
        setNotice("Shortcut disabled.");
        return;
      }
      const next = shortcutBindingFromKeyEvent(e, isMac);
      if (!next) {
        setNotice(isMac ? "Press ⌘ + key (or Esc to cancel)" : "Press Ctrl + key (or Esc to cancel)");
        return;
      }
      if (applyShortcutBinding(recordingId, next)) {
        setRecordingId(null);
      }
    };
    window.addEventListener("keydown", onKeyDown, true);
    return () => window.removeEventListener("keydown", onKeyDown, true);
  }, [applyShortcutBinding, recordingId, isMac, shell]);

  const handleTabKeyDown = (e: React.KeyboardEvent<HTMLButtonElement>) => {
    if (e.key === "ArrowRight" || e.key === "ArrowLeft") {
      e.preventDefault();
      const idx = SETTINGS_TABS.findIndex((t) => t.id === tab);
      const nextIdx = (idx + (e.key === "ArrowRight" ? 1 : SETTINGS_TABS.length - 1)) % SETTINGS_TABS.length;
      const nextTab = SETTINGS_TABS[nextIdx].id;
      setRecordingId(null);
      setNotice("");
      setTab(nextTab);
      tabRefs.current[nextTab]?.focus();
    }
  };

  const parseArcText = useCallback((raw: string) => {
    setArcText(raw);
    setArcResult(null);
    const trimmed = raw.trim();
    if (!trimmed) {
      setArcPreview(null);
      setArcError("");
      return;
    }
    try {
      const parsed = parseArcSidebarJson(trimmed);
      setArcPreview(parsed);
      setArcError("");
    } catch (err) {
      setArcPreview(null);
      setArcError(err instanceof Error ? err.message : "Could not parse Arc StorableSidebar.json.");
    }
  }, []);

  const handleArcFile = useCallback(
    async (file: File | undefined) => {
      if (!file) return;
      try {
        const text = await file.text();
        parseArcText(text);
      } catch (err) {
        setArcPreview(null);
        setArcError(err instanceof Error ? err.message : "Failed to read file.");
      }
    },
    [parseArcText],
  );

  const openChromiumPage = (action: () => void) => {
    onClose();
    action();
  };

  const sidebarBinding = shell.shortcuts.toggle_sidebar;
  const sidebarUsesSaveChord = shortcutChordKey(sidebarBinding) === "s";
  const recordingMeta = recordingId ? ZAN_SHORTCUT_CATALOG.find((c) => c.id === recordingId) : null;

  return (
    <>
      <div className="zan-overlay-backdrop" onMouseDown={onClose} />
      <div
        ref={dialogRef}
        className="zan-glass-panel zan-settings-modal"
        role="dialog"
        aria-modal="true"
        aria-labelledby="zan-settings-title"
      >
        <div className="zan-glass-card zan-settings-card">
          <div className="zan-settings-header">
            <div style={{ display: "flex", alignItems: "center", gap: 8 }}>
              <ShellIcon name="settings" size={16} />
              <span id="zan-settings-title" style={{ fontSize: 14, fontWeight: 600 }}>
                Zan Settings
              </span>
            </div>
            <button
              ref={closeBtnRef}
              type="button"
              className="zan-capsule-btn"
              aria-label="Close settings"
              onClick={onClose}
            >
              <span className="zan-capsule-btn-face">
                <ShellIcon name="close" size={14} />
              </span>
            </button>
          </div>

          <div className="zan-settings-tabs" role="tablist" aria-label="Settings sections">
            {SETTINGS_TABS.map((t) => (
              <button
                key={t.id}
                ref={(el) => {
                  tabRefs.current[t.id] = el;
                }}
                id={`zan-settings-tab-${t.id}`}
                type="button"
                role="tab"
                aria-selected={tab === t.id}
                aria-controls={`zan-settings-panel-${t.id}`}
                tabIndex={tab === t.id ? 0 : -1}
                className={`zan-settings-tab${tab === t.id ? " is-active" : ""}`}
                onClick={() => {
                  setRecordingId(null);
                  setNotice("");
                  setTab(t.id);
                }}
                onKeyDown={handleTabKeyDown}
              >
                {t.label}
              </button>
            ))}
          </div>

          {tab === "shortcuts" && (
            <div
              id="zan-settings-panel-shortcuts"
              role="tabpanel"
              aria-labelledby="zan-settings-tab-shortcuts"
              className="zan-settings-body"
            >
              {sidebarUsesSaveChord && (
                <div className="zan-settings-tip">
                  <div style={{ flex: 1, minWidth: 0 }}>
                    In the sidebar, <strong>{isMac ? "⌘S" : "Ctrl+S"}</strong> toggles collapse instead of saving pages.
                  </div>
                  <button
                    type="button"
                    className="zan-settings-chip-btn"
                    onClick={() => {
                      setRecordingId(null);
                      applyShortcutBinding(
                        "toggle_sidebar",
                        { key: "\\", shift: false, alt: false },
                        `Toggle sidebar moved to ${isMac ? "⌘\\" : "Ctrl+\\"}.`,
                      );
                    }}
                  >
                    Use {isMac ? "⌘\\" : "Ctrl+\\"}
                  </button>
                </div>
              )}

              <div className="zan-settings-notice" role="status" aria-live="polite">
                {notice ||
                  (recordingMeta
                    ? `Recording "${recordingMeta.label}": press ${isMac ? "⌘" : "Ctrl"}+key, Backspace to disable, or Esc to cancel.`
                    : "")}
              </div>

              <div className="zan-settings-list">
                <div className="zan-settings-section-label">Sidebar shortcuts (when sidebar focused)</div>
                {ZAN_SHORTCUT_CATALOG.filter(
                  (item) => !(shell.isNativeHost && item.id === "toggle_bookmarks_bar"),
                ).map((item) => {
                  const binding = shell.shortcuts[item.id];
                  const isRecording = recordingId === item.id;
                  const formatted = formatShortcutBinding(binding, isMac);
                  return (
                    <div key={item.id} className="zan-settings-row">
                      <div className="zan-settings-row-info">
                        <span className="zan-settings-row-title">{item.label}</span>
                        <span className="zan-settings-row-desc">{item.description}</span>
                      </div>
                      <div className="zan-settings-row-actions">
                        <button
                          type="button"
                          className={`zan-shortcut-record-btn${isRecording ? " is-recording" : ""}${!formatted ? " is-off" : ""}`}
                          aria-label={`Change shortcut for ${item.label}`}
                          aria-pressed={isRecording}
                          onClick={() => {
                            setNotice("");
                            setRecordingId(isRecording ? null : item.id);
                          }}
                        >
                          {isRecording ? "Press keys…" : formatted || "Off"}
                        </button>
                        {formatted && (
                          <button
                            type="button"
                            className="zan-capsule-btn"
                            title={`Disable ${item.label} shortcut`}
                            aria-label={`Disable ${item.label} shortcut`}
                            onClick={() => {
                              setRecordingId(null);
                              shell.setShortcutBinding(item.id, { key: "", shift: false, alt: false });
                              setNotice(`Disabled "${item.label}".`);
                            }}
                          >
                            <span className="zan-capsule-btn-face">
                              <ShellIcon name="close" size={12} />
                            </span>
                          </button>
                        )}
                      </div>
                    </div>
                  );
                })}

                <div className="zan-settings-section-label">Global shortcuts (Chromium-wide)</div>
                {ZAN_GLOBAL_SHORTCUT_CATALOG.map((item) => {
                  const isDisabled = shell.disabledGlobalShortcuts.includes(item.id);
                  return (
                    <div key={item.id} className={`zan-settings-row${shell.hasGlobalShortcutsHost ? "" : " is-readonly"}`}>
                      <div className="zan-settings-row-info">
                        <span className="zan-settings-row-title">{item.label}</span>
                        <span className="zan-settings-row-desc">{item.description}</span>
                      </div>
                      <div className="zan-settings-row-actions">
                        <span className="zan-shortcut-fixed-badge" title="Global browser accelerator">
                          {formatShortcutBinding(item.binding, isMac)}
                        </span>
                        {shell.hasGlobalShortcutsHost && (
                          <button
                            type="button"
                            role="switch"
                            aria-checked={!isDisabled}
                            aria-label={`Enable Zan override for ${item.label}`}
                            className={`zan-switch${!isDisabled ? " is-on" : ""}`}
                            onClick={() => {
                              shell.setGlobalShortcutEnabled(item.id, isDisabled);
                              setNotice(
                                isDisabled
                                  ? `Enabled Zan ${item.label} (${formatShortcutBinding(item.binding, isMac)}).`
                                  : `Yielded ${formatShortcutBinding(item.binding, isMac)} to native Chromium / webpages.`,
                              );
                            }}
                          >
                            <span className="zan-switch-knob" />
                          </button>
                        )}
                      </div>
                    </div>
                  );
                })}
              </div>

              <div className="zan-settings-footer">
                <button
                  type="button"
                  className="zan-settings-link-btn"
                  onClick={() => {
                    setRecordingId(null);
                    shell.resetShortcuts();
                    setNotice("Sidebar shortcuts reset to defaults.");
                  }}
                >
                  Reset defaults
                </button>
                <button
                  type="button"
                  className="zan-settings-link-btn"
                  onClick={() => openChromiumPage(() => void shell.executeCommand("openSettings"))}
                >
                  <ShellIcon name="external-link" size={12} />
                  <span>Chromium Settings</span>
                </button>
              </div>
            </div>
          )}

          {tab === "general" && (
            <div
              id="zan-settings-panel-general"
              role="tabpanel"
              aria-labelledby="zan-settings-tab-general"
              className="zan-settings-body"
            >
              <div className="zan-settings-list">
                <div className="zan-settings-row">
                  <div className="zan-settings-row-info">
                    <span className="zan-settings-row-title">Appearance</span>
                    <span className="zan-settings-row-desc">Choose Zan sidebar theme mode</span>
                  </div>
                  <div className="zan-settings-row-actions">
                    {(["system", "light", "dark"] as const).map((mode) => (
                      <button
                        key={mode}
                        type="button"
                        className={`zan-settings-chip-btn${shell.data.appearanceOverride === mode ? " is-selected" : ""}`}
                        onClick={() => shell.setData((prev) => ({ ...prev, appearanceOverride: mode }))}
                      >
                        {mode[0].toUpperCase() + mode.slice(1)}
                      </button>
                    ))}
                  </div>
                </div>

                <div className="zan-settings-row">
                  <div className="zan-settings-row-info">
                    <span className="zan-settings-row-title">Auto-archive Today tabs</span>
                    <span className="zan-settings-row-desc">
                      Clean idle Today tabs (skips audio, PiP, pinned &amp; split); kept 30d in Library
                    </span>
                  </div>
                  <div className="zan-settings-row-actions">
                    {AUTO_ARCHIVE_OPTIONS.map((opt) => (
                      <button
                        key={opt.value}
                        type="button"
                        aria-pressed={shell.autoArchiveHours === opt.value}
                        className={`zan-settings-chip-btn${shell.autoArchiveHours === opt.value ? " is-selected" : ""}`}
                        onClick={() => shell.setAutoArchiveHours(opt.value)}
                      >
                        {opt.label}
                      </button>
                    ))}
                  </div>
                </div>

                {shell.hasSidebarControlsHost && (
                  <>
                    <div className="zan-settings-row">
                      <div className="zan-settings-row-info">
                        <span className="zan-settings-row-title">Expand sidebar on hover</span>
                        <span className="zan-settings-row-desc">Reveal collapsed sidebar on left-edge hover</span>
                      </div>
                      <div className="zan-settings-row-actions">
                        <button
                          type="button"
                          role="switch"
                          aria-checked={shell.sidebarExpandOnHover}
                          aria-label="Expand sidebar on hover"
                          className={`zan-switch${shell.sidebarExpandOnHover ? " is-on" : ""}`}
                          onClick={() => void shell.setSidebarExpandOnHover(!shell.sidebarExpandOnHover)}
                        >
                          <span className="zan-switch-knob" />
                        </button>
                      </div>
                    </div>

                    <div className="zan-settings-row">
                      <div className="zan-settings-row-info">
                        <span className="zan-settings-row-title">Sidebar width</span>
                        <span className="zan-settings-row-desc">Drag right edge or pick a preset</span>
                      </div>
                      <div className="zan-settings-row-actions">
                        {[220, 240, 280, 320].map((w) => (
                          <button
                            key={w}
                            type="button"
                            className={`zan-settings-chip-btn${Math.abs((shell.snapshot?.sidebar.width ?? shell.data.sidebarWidth) - w) < 10 ? " is-selected" : ""}`}
                            onClick={() => void shell.setSidebarWidth(w)}
                          >
                            {w}
                          </button>
                        ))}
                      </div>
                    </div>
                  </>
                )}

                {shell.hasPipControlsHost && (
                  <div className="zan-settings-row">
                    <div className="zan-settings-row-info">
                      <span className="zan-settings-row-title">Auto Picture-in-Picture</span>
                      <span className="zan-settings-row-desc">Pop out playing videos when switching tabs</span>
                    </div>
                    <div className="zan-settings-row-actions">
                      {(
                        [
                          { value: "ask", label: "Ask" },
                          { value: "allow", label: "Always" },
                          { value: "block", label: "Off" },
                        ] as const
                      ).map((opt) => (
                        <button
                          key={opt.value}
                          type="button"
                          aria-pressed={shell.autoPipMode === opt.value}
                          className={`zan-settings-chip-btn${shell.autoPipMode === opt.value ? " is-selected" : ""}`}
                          onClick={() => void shell.setAutoPipMode(opt.value)}
                        >
                          {opt.label}
                        </button>
                      ))}
                    </div>
                  </div>
                )}

                {shell.hasWindowControlsHost && (
                  <div className="zan-settings-row">
                    <div className="zan-settings-row-info">
                      <span className="zan-settings-row-title">Native top toolbar</span>
                      <span className="zan-settings-row-desc">Show Chromium address bar above pages</span>
                    </div>
                    <div className="zan-settings-row-actions">
                      <button
                        type="button"
                        role="switch"
                        aria-checked={shell.topToolbarVisible}
                        aria-label="Native top toolbar"
                        className={`zan-switch${shell.topToolbarVisible ? " is-on" : ""}`}
                        onClick={() => void shell.toggleTopToolbar()}
                      >
                        <span className="zan-switch-knob" />
                      </button>
                    </div>
                  </div>
                )}

                {(() => {
                  const upd = describeUpdateStatus(shell.updateStatus, shell.hostInfo?.chromiumVersion);
                  return (
                    <div className="zan-settings-row">
                      <div className="zan-settings-row-info">
                        <span className="zan-settings-row-title">Updates</span>
                        <span className="zan-settings-row-desc">
                          {upd.detail ? `${upd.title} · ${upd.detail}` : upd.title}
                        </span>
                      </div>
                      <div className="zan-settings-row-actions">
                        <button
                          type="button"
                          className="zan-settings-chip-btn"
                          disabled={shell.checkingUpdates}
                          onClick={() => void shell.checkForUpdates()}
                        >
                          {shell.checkingUpdates ? "Refreshing…" : "Refresh"}
                        </button>
                      </div>
                    </div>
                  );
                })()}

                <div className="zan-settings-section-label">Chromium &amp; Extensions</div>
                <div className="zan-settings-quick-links">
                  <button
                    type="button"
                    className="zan-settings-link-btn"
                    onClick={() => openChromiumPage(() => void shell.executeCommand("openSettings"))}
                  >
                    <ShellIcon name="sliders" size={12} />
                    <span>Chromium Settings</span>
                  </button>
                  <button
                    type="button"
                    className="zan-settings-link-btn"
                    onClick={() => openChromiumPage(() => void shell.openExtensionsPage())}
                  >
                    <ShellIcon name="puzzle" size={12} />
                    <span>Extensions</span>
                  </button>
                  <button
                    type="button"
                    className="zan-settings-link-btn"
                    onClick={() => openChromiumPage(() => void shell.bridge.createTab("chrome://password-manager/passwords"))}
                  >
                    <ShellIcon name="lock" size={12} />
                    <span>Passwords</span>
                  </button>
                  <button
                    type="button"
                    className="zan-settings-link-btn"
                    onClick={() => openChromiumPage(() => void shell.executeCommand("openDownloads"))}
                  >
                    <ShellIcon name="download" size={12} />
                    <span>Downloads</span>
                  </button>
                  <button
                    type="button"
                    className="zan-settings-link-btn"
                    onClick={() => openChromiumPage(() => void shell.executeCommand("openBookmarks"))}
                  >
                    <ShellIcon name="bookmark" size={12} />
                    <span>Bookmarks</span>
                  </button>
                  <button
                    type="button"
                    className="zan-settings-link-btn"
                    onClick={() => openChromiumPage(() => void shell.executeCommand("openHistory"))}
                  >
                    <ShellIcon name="clock" size={12} />
                    <span>History</span>
                  </button>
                </div>
              </div>

              <div className="zan-settings-footer">
                <span style={{ fontSize: 11, color: "var(--ink-secondary)" }}>
                  Default sidebar toggle: {formatShortcutBinding(DEFAULT_SHORTCUTS.toggle_sidebar, isMac)}
                </span>
                <button
                  type="button"
                  className="zan-settings-link-btn"
                  onClick={() => setTab("import")}
                >
                  <ShellIcon name="layers" size={12} />
                  <span>Import from Arc</span>
                </button>
              </div>
            </div>
          )}

          {tab === "import" && (
            <div
              id="zan-settings-panel-import"
              role="tabpanel"
              aria-labelledby="zan-settings-tab-import"
              className="zan-settings-body"
            >
              <div className="zan-settings-list">
                <div className="zan-settings-section-label">Migrate from Arc Browser</div>
                <div
                  className={`zan-arc-dropzone${arcDragging ? " is-dragging" : ""}`}
                  onDragOver={(e) => {
                    e.preventDefault();
                    setArcDragging(true);
                  }}
                  onDragLeave={() => setArcDragging(false)}
                  onDrop={(e) => {
                    e.preventDefault();
                    setArcDragging(false);
                    const f = e.dataTransfer?.files?.[0];
                    void handleArcFile(f);
                  }}
                >
                  <div className="zan-arc-dropzone-title">Drop Arc StorableSidebar.json here</div>
                  <div className="zan-arc-dropzone-hint">
                    {isMac
                      ? "~/Library/Application Support/Arc/StorableSidebar.json"
                      : ARC_PATH_WIN}
                  </div>
                  <div className="zan-arc-dropzone-actions">
                    {!(shell.isNativeHost && shell.surface === "overlay") && (
                      <button
                        type="button"
                        className="zan-settings-chip-btn"
                        onClick={() => fileInputRef.current?.click()}
                      >
                        Choose file…
                      </button>
                    )}
                    {isMac ? (
                      <button
                        type="button"
                        className="zan-settings-chip-btn"
                        onClick={() => {
                          void navigator.clipboard?.writeText(ARC_COPY_CMD_MAC).catch(() => {});
                          setNotice("Copied macOS command — run in Terminal, then press ⌘V in the box below.");
                          arcTextareaRef.current?.focus();
                        }}
                      >
                        Copy macOS command
                      </button>
                    ) : (
                      <button
                        type="button"
                        className="zan-settings-chip-btn"
                        onClick={() => {
                          void navigator.clipboard?.writeText(ARC_COPY_CMD_WIN).catch(() => {});
                          setNotice("Copied PowerShell command — run in PowerShell, then press Ctrl+V below.");
                          arcTextareaRef.current?.focus();
                        }}
                      >
                        Copy PowerShell command
                      </button>
                    )}
                    <button
                      type="button"
                      className="zan-settings-chip-btn"
                      onClick={() => {
                        void navigator.clipboard
                          ?.readText()
                          .then((txt) => parseArcText(txt))
                          .catch(() => {
                            setArcError("Press ⌘V / Ctrl+V directly into the box below to paste.");
                            arcTextareaRef.current?.focus();
                          });
                      }}
                    >
                      Paste JSON
                    </button>
                    {!(shell.isNativeHost && shell.surface === "overlay") && (
                      <input
                        ref={fileInputRef}
                        type="file"
                        accept=".json,application/json"
                        style={{ display: "none" }}
                        onChange={(e) => {
                          void handleArcFile(e.target.files?.[0]);
                          e.target.value = "";
                        }}
                      />
                    )}
                  </div>
                </div>

                <textarea
                  ref={arcTextareaRef}
                  className="zan-arc-textarea"
                  aria-label="Arc StorableSidebar.json content"
                  placeholder="Or paste StorableSidebar.json here…"
                  rows={3}
                  value={arcText}
                  onChange={(e) => parseArcText(e.target.value)}
                />

                {notice && (
                  <div className="zan-settings-notice" role="status" aria-live="polite">
                    {notice}
                  </div>
                )}

                {arcError && (
                  <div className="zan-arc-error" role="alert">
                    {arcError}
                  </div>
                )}

                {arcPreview && (
                  <div className="zan-arc-preview">
                    <div className="zan-arc-preview-summary">
                      Found <strong>{arcPreview.spaces.length}</strong>{" "}
                      {arcPreview.spaces.length === 1 ? "Space" : "Spaces"} ·{" "}
                      <strong>{arcPreview.favorites.length}</strong> Favorites ·{" "}
                      <strong>{arcPreview.totalFolders}</strong> Folders ·{" "}
                      <strong>{arcPreview.totalPinnedTabs}</strong> Pinned &amp; folder tabs
                      {arcPreview.skippedNonHttp > 0
                        ? ` (${arcPreview.skippedNonHttp} non-web items such as Arc Notes / local files skipped)`
                        : ""}
                    </div>
                    <div className="zan-arc-space-pills">
                      {arcPreview.spaces.slice(0, 8).map((sp, i) => (
                        <span key={`${sp.name}-${i}`} className="zan-arc-space-pill">
                          <span
                            className="zan-swatch-dot"
                            style={{ background: sp.accentHex || "var(--accent)" }}
                          />
                          <span>{sp.name}</span>
                        </span>
                      ))}
                    </div>
                    {arcPreview.totalUnpinnedTabs > 0 && (
                      <label className="zan-arc-checkbox">
                        <input
                          type="checkbox"
                          checked={arcIncludeUnpinned}
                          onChange={(e) => setArcIncludeUnpinned(e.target.checked)}
                        />
                        <span>
                          Also import {arcPreview.totalUnpinnedTabs} unpinned Today tabs as saved pins
                        </span>
                      </label>
                    )}
                    <div style={{ display: "flex", justifyContent: "flex-end", gap: 6 }}>
                      <button
                        type="button"
                        className="zan-settings-chip-btn is-selected"
                        disabled={arcImporting}
                        onClick={() => {
                          setArcImporting(true);
                          setNotice("");
                          void shell
                            .importArcSidebar(arcPreview, {
                              includeUnpinned: arcIncludeUnpinned,
                            })
                            .then((res) => {
                              setArcResult(res);
                            })
                            .catch((err) => {
                              setArcError(err instanceof Error ? err.message : "Arc import failed.");
                            })
                            .finally(() => {
                              setArcImporting(false);
                            });
                        }}
                      >
                        {arcImporting ? "Importing…" : "Import into Zan"}
                      </button>
                    </div>
                  </div>
                )}

                {arcResult && (
                  <div className="zan-arc-success" role="status">
                    Imported <strong>{arcResult.spacesAdded}</strong> spaces,{" "}
                    <strong>{arcResult.favoritesAdded}</strong> favorites,{" "}
                    <strong>{arcResult.foldersAdded}</strong> folders,{" "}
                    <strong>{arcResult.savedPinsAdded}</strong> pinned &amp; folder tabs
                    {arcResult.skippedNonHttp > 0
                      ? ` · ${arcResult.skippedNonHttp} non-web items skipped`
                      : ""}
                    {arcResult.skippedDuplicates > 0
                      ? ` · ${arcResult.skippedDuplicates} duplicates skipped.`
                      : "."}
                  </div>
                )}
              </div>

              <div className="zan-settings-footer">
                <span style={{ fontSize: 11, color: "var(--ink-secondary)" }}>
                  Safe &amp; idempotent — re-importing skips existing items
                </span>
                <button
                  type="button"
                  className="zan-settings-link-btn"
                  onClick={() => openChromiumPage(() => void shell.executeCommand("openBookmarks"))}
                >
                  <ShellIcon name="bookmark" size={12} />
                  <span>Open Bookmarks</span>
                </button>
              </div>
            </div>
          )}
        </div>
      </div>
    </>
  );
}
