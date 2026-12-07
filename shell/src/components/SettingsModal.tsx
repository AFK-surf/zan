import { useEffect, useState } from "react";
import type { ZanShellStore } from "../core/store";
import {
  DEFAULT_SHORTCUTS,
  findShortcutConflict,
  formatShortcutBinding,
  shortcutBindingFromKeyEvent,
  shortcutChordKey,
  ZAN_SHORTCUT_CATALOG,
  type ZanShortcutId,
} from "../core/shortcuts";
import { ShellIcon } from "./Icons";

export function SettingsModal({
  shell,
  isMac,
  onClose,
}: {
  shell: ZanShellStore;
  isMac: boolean;
  onClose: () => void;
}) {
  const [tab, setTab] = useState<"shortcuts" | "general">("shortcuts");
  const [recordingId, setRecordingId] = useState<ZanShortcutId | null>(null);
  const [notice, setNotice] = useState<string>("");

  useEffect(() => {
    if (!recordingId) return;
    const onKeyDown = (e: KeyboardEvent) => {
      if (e.isComposing) return;
      e.preventDefault();
      e.stopPropagation();
      if (e.key === "Escape") {
        setRecordingId(null);
        setNotice("");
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
      const conflictId = findShortcutConflict(shell.shortcuts, recordingId, next);
      if (conflictId) {
        const conflictMeta = ZAN_SHORTCUT_CATALOG.find((c) => c.id === conflictId);
        shell.setShortcutBinding(conflictId, { key: "", shift: false, alt: false });
        setNotice(`Reassigned from "${conflictMeta?.label || conflictId}".`);
      } else {
        setNotice("");
      }
      shell.setShortcutBinding(recordingId, next);
      setRecordingId(null);
    };
    window.addEventListener("keydown", onKeyDown, true);
    return () => window.removeEventListener("keydown", onKeyDown, true);
  }, [recordingId, isMac, shell]);

  const sidebarBinding = shell.shortcuts.toggle_sidebar;
  const sidebarUsesSaveChord = shortcutChordKey(sidebarBinding) === "s";

  return (
    <>
      <div className="zan-overlay-backdrop" onMouseDown={onClose} />
      <div
        className="zan-glass-panel zan-settings-modal"
        role="dialog"
        aria-modal="true"
        aria-label="Zan Settings"
      >
        <div className="zan-glass-card zan-settings-card">
          <div className="zan-settings-header">
            <div style={{ display: "flex", alignItems: "center", gap: 8 }}>
              <ShellIcon name="settings" size={16} />
              <span style={{ fontSize: 14, fontWeight: 600 }}>Zan Settings</span>
            </div>
            <button type="button" className="zan-capsule-btn" aria-label="Close settings" onClick={onClose}>
              <span className="zan-capsule-btn-face">
                <ShellIcon name="close" size={14} />
              </span>
            </button>
          </div>

          <div className="zan-settings-tabs" role="tablist" aria-label="Settings sections">
            <button
              type="button"
              role="tab"
              aria-selected={tab === "shortcuts"}
              className={`zan-settings-tab${tab === "shortcuts" ? " is-active" : ""}`}
              onClick={() => setTab("shortcuts")}
            >
              Shortcuts
            </button>
            <button
              type="button"
              role="tab"
              aria-selected={tab === "general"}
              className={`zan-settings-tab${tab === "general" ? " is-active" : ""}`}
              onClick={() => setTab("general")}
            >
              General
            </button>
          </div>

          {tab === "shortcuts" ? (
            <div className="zan-settings-body">
              {sidebarUsesSaveChord && (
                <div className="zan-settings-tip">
                  <div style={{ flex: 1, minWidth: 0 }}>
                    <strong>{isMac ? "⌘S" : "Ctrl+S"}</strong> currently toggles the sidebar instead of saving pages.
                  </div>
                  <button
                    type="button"
                    className="zan-settings-chip-btn"
                    onClick={() => {
                      shell.setShortcutBinding("toggle_sidebar", { key: "\\", shift: false, alt: false });
                      setNotice(`Toggle sidebar moved to ${isMac ? "⌘\\" : "Ctrl+\\"}. ${isMac ? "⌘S" : "Ctrl+S"} now saves pages.`);
                    }}
                  >
                    Use {isMac ? "⌘\\" : "Ctrl+\\"}
                  </button>
                </div>
              )}

              {notice && (
                <div className="zan-settings-notice" role="status">
                  {notice}
                </div>
              )}

              <div className="zan-settings-list">
                {ZAN_SHORTCUT_CATALOG.map((item) => {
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
              </div>

              <div className="zan-settings-footer">
                <button
                  type="button"
                  className="zan-settings-link-btn"
                  onClick={() => {
                    setRecordingId(null);
                    shell.resetShortcuts();
                    setNotice("Shortcuts reset to defaults.");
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
            <div className="zan-settings-body">
              <div className="zan-settings-row">
                <div className="zan-settings-row-info">
                  <span className="zan-settings-row-title">Appearance</span>
                  <span className="zan-settings-row-desc">Choose Zan sidebar theme mode</span>
                </div>
                <div style={{ display: "flex", gap: 4 }}>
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

              {shell.hasWindowControlsHost && (
                <div className="zan-settings-row">
                  <div className="zan-settings-row-info">
                    <span className="zan-settings-row-title">Native top toolbar</span>
                    <span className="zan-settings-row-desc">Show Chromium address bar above pages</span>
                  </div>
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
              )}

              <div className="zan-settings-footer" style={{ marginTop: "auto" }}>
                <span style={{ fontSize: 11, color: "var(--ink-secondary)" }}>
                  Default sidebar toggle: {formatShortcutBinding(DEFAULT_SHORTCUTS.toggle_sidebar, isMac)}
                </span>
                <button
                  type="button"
                  className="zan-settings-link-btn"
                  onClick={() => {
                    onClose();
                    void shell.executeCommand("openSettings");
                  }}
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
