import { useCallback, useEffect, useRef, useState } from "react";
import type { ZanShellStore } from "../core/store";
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
import { ShellIcon } from "./Icons";
import { AUTO_ARCHIVE_OPTIONS } from "../core/autoArchive";
import { describeUpdateStatus } from "../core/updateStatus";

const FOCUSABLE_SELECTOR =
  'button:not([disabled]), [href], input:not([disabled]), select:not([disabled]), textarea:not([disabled]), [tabindex]:not([tabindex="-1"])';

export function SettingsModal({
  shell,
  isMac,
  initialTab,
  onClose,
}: {
  shell: ZanShellStore;
  isMac: boolean;
  initialTab?: "general" | "shortcuts";
  onClose: () => void;
}) {
  const [tab, setTab] = useState<"general" | "shortcuts">(initialTab ?? "general");
  const [recordingId, setRecordingId] = useState<ZanShortcutId | null>(null);
  const [notice, setNotice] = useState<string>("");

  const dialogRef = useRef<HTMLDivElement | null>(null);
  const closeBtnRef = useRef<HTMLButtonElement | null>(null);
  const generalTabRef = useRef<HTMLButtonElement | null>(null);
  const shortcutsTabRef = useRef<HTMLButtonElement | null>(null);

  const openChromiumPage = useCallback(
    (action: () => void | Promise<void>) => {
      onClose();
      void action();
    },
    [onClose],
  );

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
      const nextTab = tab === "shortcuts" ? "general" : "shortcuts";
      setRecordingId(null);
      setTab(nextTab);
      (nextTab === "shortcuts" ? shortcutsTabRef.current : generalTabRef.current)?.focus();
    }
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
            <button
              ref={generalTabRef}
              id="zan-settings-tab-general"
              type="button"
              role="tab"
              aria-selected={tab === "general"}
              aria-controls="zan-settings-panel-general"
              tabIndex={tab === "general" ? 0 : -1}
              className={`zan-settings-tab${tab === "general" ? " is-active" : ""}`}
              onClick={() => {
                setRecordingId(null);
                setTab("general");
              }}
              onKeyDown={handleTabKeyDown}
            >
              General
            </button>
            <button
              ref={shortcutsTabRef}
              id="zan-settings-tab-shortcuts"
              type="button"
              role="tab"
              aria-selected={tab === "shortcuts"}
              aria-controls="zan-settings-panel-shortcuts"
              tabIndex={tab === "shortcuts" ? 0 : -1}
              className={`zan-settings-tab${tab === "shortcuts" ? " is-active" : ""}`}
              onClick={() => setTab("shortcuts")}
              onKeyDown={handleTabKeyDown}
            >
              Shortcuts
            </button>
          </div>

          {tab === "shortcuts" ? (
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
                  onClick={() => {
                    onClose();
                    void shell.executeCommand("openSettings");
                  }}
                >
                  <ShellIcon name="external-link" size={12} />
                  <span>Chromium Settings</span>
                </button>
              </div>
            </div>
          ) : (
            <div
              id="zan-settings-panel-general"
              role="tabpanel"
              aria-labelledby="zan-settings-tab-general"
              className="zan-settings-body"
            >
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

              <div className="zan-settings-row">
                <div className="zan-settings-row-info">
                  <span className="zan-settings-row-title">Auto-archive Today tabs</span>
                  <span className="zan-settings-row-desc">Clean idle unpinned tabs (kept 30d in Library)</span>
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

              {(() => {
                const upd = describeUpdateStatus(shell.updateStatus, shell.hostInfo?.chromiumVersion);
                return (
                  <div className="zan-settings-row">
                    <div className="zan-settings-row-info">
                      <span className="zan-settings-row-title">Updates</span>
                      <span className="zan-settings-row-desc">{upd.title}</span>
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

              <div className="zan-settings-footer" style={{ marginTop: "auto" }}>
                <span style={{ fontSize: 11, color: "var(--ink-secondary)" }}>
                  Default sidebar toggle: {formatShortcutBinding(DEFAULT_SHORTCUTS.toggle_sidebar, isMac)}
                </span>
                <button
                  type="button"
                  className="zan-settings-link-btn"
                  onClick={() => openChromiumPage(() => void shell.executeCommand("openSettings"))}
                >
                  <ShellIcon name="external-link" size={12} />
                  <span>Open Chromium Settings</span>
                </button>
              </div>
            </div>
          )}
        </div>
      </div>
    </>
  );
}
