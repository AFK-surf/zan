import { useCallback, useEffect, useRef, useState, type KeyboardEvent as ReactKeyboardEvent, type ReactNode } from "react";
import { AUTO_ARCHIVE_OPTIONS } from "../core/autoArchive";
import { normalizeProfileName, profileMonogram, profileNameError, sortProfilesForSettings } from "../core/profiles";
import type { ZanShellStore } from "../core/store";
import {
  findShortcutConflict,
  formatShortcutBinding,
  getReservedShortcutReason,
  shortcutBindingFromKeyEvent,
  shortcutChordKey,
  shortcutKeycaps,
  ZAN_GLOBAL_SHORTCUT_CATALOG,
  ZAN_SHORTCUT_CATALOG,
  type ZanShortcutBinding,
  type ZanShortcutId,
} from "../core/shortcuts";
import { ShellIcon } from "./Icons";
import { describeUpdateStatus, summarizeUpdateMeta } from "../core/updateStatus";

const FOCUSABLE_SELECTOR =
  'button:not([disabled]), [href], input:not([disabled]), select:not([disabled]), textarea:not([disabled]), [tabindex]:not([tabindex="-1"])';

type SettingsSection = "general" | "profiles" | "shortcuts" | "browser";

const SECTIONS: readonly { id: SettingsSection; label: string; shortLabel: string; icon: string; title: string; subtitle: string }[] = [
  {
    id: "general",
    label: "General",
    shortLabel: "General",
    icon: "sliders",
    title: "General",
    subtitle: "Appearance, sidebar behavior and the browser window.",
  },
  {
    id: "profiles",
    label: "Profiles",
    shortLabel: "Profiles",
    icon: "users",
    title: "Profiles",
    subtitle: "Each profile keeps its own Spaces, history, cookies, passwords and extensions.",
  },
  {
    id: "shortcuts",
    label: "Shortcuts",
    shortLabel: "Shortcuts",
    icon: "command",
    title: "Keyboard Shortcuts",
    subtitle: "Sidebar shortcuts apply while the sidebar has focus. Global shortcuts work anywhere in Zan.",
  },
  {
    id: "browser",
    label: "Browser & Updates",
    shortLabel: "Browser",
    icon: "globe",
    title: "Browser & Updates",
    subtitle: "Version status, playback behavior and built-in Chromium pages.",
  },
];

const OFF_BINDING: ZanShortcutBinding = { key: "", shift: false, alt: false };

/* ---------------------------------------------------------------------------
 * Small presentational primitives (grouped card, row, segmented control, keycaps)
 * ------------------------------------------------------------------------- */

function SettingsGroup({ label, children, className }: { label?: string; children: ReactNode; className?: string }) {
  return (
    <section className="zan-settings-section">
      {label && <h3 className="zan-settings-group-label">{label}</h3>}
      <div className={`zan-settings-group${className ? ` ${className}` : ""}`}>{children}</div>
    </section>
  );
}

function SettingsRow({
  title,
  desc,
  children,
  className,
}: {
  title: string;
  desc?: string;
  children?: ReactNode;
  className?: string;
}) {
  return (
    <div className={`zan-settings-row${className ? ` ${className}` : ""}`}>
      <div className="zan-settings-row-info">
        <span className="zan-settings-row-title">{title}</span>
        {desc && <span className="zan-settings-row-desc">{desc}</span>}
      </div>
      {children && <div className="zan-settings-row-control">{children}</div>}
    </div>
  );
}

function Segmented<T extends string | number>({
  label,
  options,
  value,
  onChange,
}: {
  label: string;
  options: readonly { value: T; label: string }[];
  value: T | null;
  onChange: (next: T) => void;
}) {
  const refs = useRef<(HTMLButtonElement | null)[]>([]);
  const selectedIdx = options.findIndex((o) => o.value === value);
  const onKeyDown = (e: ReactKeyboardEvent<HTMLButtonElement>, idx: number) => {
    const delta = e.key === "ArrowRight" || e.key === "ArrowDown" ? 1 : e.key === "ArrowLeft" || e.key === "ArrowUp" ? -1 : 0;
    if (!delta) return;
    e.preventDefault();
    const next = (idx + delta + options.length) % options.length;
    onChange(options[next].value);
    refs.current[next]?.focus();
  };
  return (
    <div className="zan-settings-segmented" role="radiogroup" aria-label={label}>
      {options.map((opt, idx) => {
        const selected = idx === selectedIdx;
        return (
          <button
            key={String(opt.value)}
            ref={(el) => {
              refs.current[idx] = el;
            }}
            type="button"
            role="radio"
            aria-checked={selected}
            tabIndex={selected || (selectedIdx < 0 && idx === 0) ? 0 : -1}
            className={`zan-settings-segment${selected ? " is-selected" : ""}`}
            onClick={() => onChange(opt.value)}
            onKeyDown={(e) => onKeyDown(e, idx)}
          >
            {opt.label}
          </button>
        );
      })}
    </div>
  );
}

function Switch({ checked, label, onChange }: { checked: boolean; label: string; onChange: (next: boolean) => void }) {
  return (
    <button
      type="button"
      role="switch"
      aria-checked={checked}
      aria-label={label}
      className={`zan-switch${checked ? " is-on" : ""}`}
      onClick={() => onChange(!checked)}
    >
      <span className="zan-switch-knob" />
    </button>
  );
}

function Keycaps({ keys, muted }: { keys: string[]; muted?: boolean }) {
  return (
    <span className={`zan-settings-keycaps${muted ? " is-muted" : ""}`} aria-hidden="true">
      {keys.map((k, i) => (
        <kbd key={`${k}:${i}`} className={`zan-keycap${k.length > 1 ? " is-wide" : ""}`}>
          {k}
        </kbd>
      ))}
    </span>
  );
}

function AppearanceThumb({ mode }: { mode: "system" | "light" | "dark" }) {
  const scene = (tone: "light" | "dark") => (
    <span className={`zan-settings-thumb-scene is-${tone}`}>
      <span className="zan-settings-thumb-rail">
        <i />
        <i />
        <i />
      </span>
      <span className="zan-settings-thumb-page">
        <i />
        <i />
        <i />
      </span>
    </span>
  );
  return (
    <span className={`zan-settings-thumb is-${mode}`} aria-hidden="true">
      {mode === "dark" ? scene("dark") : scene("light")}
      {mode === "system" && <span className="zan-settings-thumb-half">{scene("dark")}</span>}
    </span>
  );
}

/* ---------------------------------------------------------------------------
 * Settings dialog
 * ------------------------------------------------------------------------- */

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
  const [section, setSection] = useState<SettingsSection>(initialTab ?? "general");
  const [recordingId, setRecordingId] = useState<ZanShortcutId | null>(null);
  const [notice, setNotice] = useState<string>("");
  const [scrolled, setScrolled] = useState(false);
  // Inline profile editor: id "" = creating a new profile, otherwise renaming that profile.
  const [profileDraft, setProfileDraft] = useState<{ id: string; value: string; touched: boolean } | null>(null);
  const [profileBusy, setProfileBusy] = useState(false);
  const profileInputRef = useRef<HTMLInputElement | null>(null);

  const dialogRef = useRef<HTMLDivElement | null>(null);
  const scrollRef = useRef<HTMLDivElement | null>(null);
  const navRefs = useRef<Partial<Record<SettingsSection, HTMLButtonElement | null>>>({});

  const openChromiumPage = useCallback(
    (action: () => void | Promise<void>) => {
      onClose();
      void action();
    },
    [onClose],
  );

  // Focus the dialog surface itself (no visible ring) so keyboard users land inside the modal
  // without the close button lighting up on open; restore focus to the opener on unmount.
  useEffect(() => {
    const opener = document.activeElement instanceof HTMLElement ? document.activeElement : null;
    dialogRef.current?.focus({ preventScroll: true });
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
        (el) => el.offsetParent !== null && getComputedStyle(el).visibility !== "hidden",
      );
      if (focusables.length === 0) return;
      const first = focusables[0];
      const last = focusables[focusables.length - 1];
      const active = document.activeElement as HTMLElement | null;
      if (e.shiftKey) {
        if (!active || active === first || active === root || !root.contains(active)) {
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
        shell.setShortcutBinding(conflictId, OFF_BINDING);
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
        shell.setShortcutBinding(recordingId, OFF_BINDING);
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

  useEffect(() => {
    if (!profileDraft) return;
    const input = profileInputRef.current;
    if (input && document.activeElement !== input) {
      input.focus();
      input.select();
    }
  }, [profileDraft?.id, profileDraft === null]); // eslint-disable-line react-hooks/exhaustive-deps

  const submitProfileDraft = useCallback(async () => {
    if (!profileDraft || profileBusy) return;
    const name = normalizeProfileName(profileDraft.value);
    const existing = shell.profiles.some((p) => p.id === shell.activeProfile.id)
      ? shell.profiles
      : [shell.activeProfile, ...shell.profiles];
    if (profileNameError(profileDraft.value, existing, profileDraft.id || undefined)) {
      setProfileDraft({ ...profileDraft, touched: true });
      return;
    }
    const current = existing.find((p) => p.id === profileDraft.id);
    if (current && current.name === name) {
      setProfileDraft(null);
      return;
    }
    setProfileBusy(true);
    try {
      const ok = profileDraft.id ? await shell.renameProfile(profileDraft.id, name) : Boolean(await shell.createProfile(name));
      if (ok) setProfileDraft(null);
    } finally {
      setProfileBusy(false);
    }
  }, [profileBusy, profileDraft, shell]);

  const switchToProfile = useCallback(
    async (profileId: string) => {
      setProfileBusy(true);
      try {
        if (await shell.switchProfile(profileId)) onClose();
      } finally {
        setProfileBusy(false);
      }
    },
    [onClose, shell],
  );

  const goToSection = useCallback((next: SettingsSection, focus = false) => {
    setProfileDraft(null);
    setRecordingId(null);
    setNotice("");
    setSection(next);
    setScrolled(false);
    if (scrollRef.current) scrollRef.current.scrollTop = 0;
    if (focus) navRefs.current[next]?.focus();
  }, []);

  const handleNavKeyDown = (e: ReactKeyboardEvent<HTMLButtonElement>) => {
    const idx = SECTIONS.findIndex((s) => s.id === section);
    let nextIdx = -1;
    if (e.key === "ArrowDown" || e.key === "ArrowRight") nextIdx = (idx + 1) % SECTIONS.length;
    else if (e.key === "ArrowUp" || e.key === "ArrowLeft") nextIdx = (idx - 1 + SECTIONS.length) % SECTIONS.length;
    else if (e.key === "Home") nextIdx = 0;
    else if (e.key === "End") nextIdx = SECTIONS.length - 1;
    if (nextIdx < 0) return;
    e.preventDefault();
    goToSection(SECTIONS[nextIdx].id, true);
  };

  const meta = SECTIONS.find((s) => s.id === section) ?? SECTIONS[0];
  const mod = isMac ? "⌘" : "Ctrl+";

  /* ------------------------------ General ------------------------------ */
  const renderGeneral = () => {
    return (
      <>
        <SettingsGroup label="Appearance">
          <div className="zan-settings-appearance" role="radiogroup" aria-label="Appearance">
            {(["system", "light", "dark"] as const).map((mode) => {
              const selected = shell.data.appearanceOverride === mode;
              return (
                <button
                  key={mode}
                  type="button"
                  role="radio"
                  aria-checked={selected}
                  className={`zan-settings-appearance-option${selected ? " is-selected" : ""}`}
                  onClick={() => shell.setData((prev) => ({ ...prev, appearanceOverride: mode }))}
                >
                  <AppearanceThumb mode={mode} />
                  <span className="zan-settings-appearance-label">{mode === "system" ? "System" : mode === "light" ? "Light" : "Dark"}</span>
                </button>
              );
            })}
          </div>
        </SettingsGroup>

        {(shell.hasSidebarControlsHost || shell.hasWindowControlsHost) && (
          <SettingsGroup label="Sidebar & Window">
            {shell.hasSidebarControlsHost && (
              <SettingsRow title="Expand sidebar on hover" desc="Reveal the collapsed sidebar when the pointer reaches the left edge">
                <Switch
                  checked={shell.sidebarExpandOnHover}
                  label="Expand sidebar on hover"
                  onChange={(next) => void shell.setSidebarExpandOnHover(next)}
                />
              </SettingsRow>
            )}
            {shell.hasWindowControlsHost && (
              <SettingsRow title="Native top toolbar" desc="Show the Chromium address bar above pages">
                <Switch checked={shell.topToolbarVisible} label="Native top toolbar" onChange={() => void shell.toggleTopToolbar()} />
              </SettingsRow>
            )}
          </SettingsGroup>
        )}

        <SettingsGroup label="Tabs">
          <SettingsRow title="Auto-archive Today tabs" desc="Move idle unpinned Today tabs to Library, kept there for 30 days">
            <Segmented
              label="Auto-archive Today tabs"
              value={shell.autoArchiveHours}
              options={AUTO_ARCHIVE_OPTIONS}
              onChange={(hours) => shell.setAutoArchiveHours(hours)}
            />
          </SettingsRow>
        </SettingsGroup>
      </>
    );
  };

  /* ------------------------------ Profiles ------------------------------ */
  const renderProfiles = () => {
    const activeId = shell.activeProfile.id;
    const list = sortProfilesForSettings(
      shell.profiles.some((p) => p.id === activeId) ? shell.profiles : [shell.activeProfile, ...shell.profiles],
      activeId,
    );
    const spaceNames = shell.data.spaces.map((sp) => sp.name).filter(Boolean);
    const canManage = shell.hasProfileHost;
    const draftError = profileDraft ? profileNameError(profileDraft.value, list, profileDraft.id || undefined) : "";
    const showDraftError = Boolean(profileDraft && profileDraft.touched && draftError);
    const editor = (placeholder: string, submitLabel: string) => (
      <div className="zan-settings-profile-editor">
        <input
          ref={profileInputRef}
          className={`zan-settings-input${showDraftError ? " is-invalid" : ""}`}
          value={profileDraft?.value ?? ""}
          placeholder={placeholder}
          maxLength={50}
          aria-label={placeholder}
          aria-invalid={showDraftError}
          disabled={profileBusy}
          onChange={(e) => setProfileDraft((d) => (d ? { ...d, value: e.target.value, touched: true } : d))}
          onKeyDown={(e) => {
            if (e.nativeEvent.isComposing) return;
            if (e.key === "Enter") {
              e.preventDefault();
              void submitProfileDraft();
            } else if (e.key === "Escape") {
              e.preventDefault();
              e.stopPropagation();
              setProfileDraft(null);
            }
          }}
        />
        <button type="button" className="zan-settings-btn is-tinted" disabled={profileBusy || Boolean(draftError)} onClick={() => void submitProfileDraft()}>
          {submitLabel}
        </button>
        <button type="button" className="zan-settings-btn is-ghost" disabled={profileBusy} onClick={() => setProfileDraft(null)}>
          Cancel
        </button>
      </div>
    );
    return (
      <>
        <SettingsGroup label="Your profiles" className="zan-settings-profiles">
          {list.map((p) => {
            const isActive = p.id === activeId;
            const isEditing = profileDraft?.id === p.id;
            return (
              <div key={p.id} className={`zan-settings-row zan-settings-profile${isActive ? " is-active" : ""}`}>
                <span className="zan-settings-avatar" aria-hidden="true">
                  {profileMonogram(p.name)}
                </span>
                {isEditing ? (
                  <div className="zan-settings-row-info">
                    {editor("Profile name", "Save")}
                    {showDraftError && <span className="zan-settings-field-error">{draftError}</span>}
                  </div>
                ) : (
                  <>
                    <div className="zan-settings-row-info">
                      <span className="zan-settings-profile-name">
                        <span className="zan-settings-row-title">{p.name}</span>
                        {isActive && (
                          <span className="zan-settings-badge">
                            <ShellIcon name="check" size={11} />
                            Active
                          </span>
                        )}
                      </span>
                      {isActive && spaceNames.length > 0 ? (
                        <span className="zan-settings-row-desc">Spaces: {spaceNames.join(", ")}</span>
                      ) : p.isDefault ? (
                        <span className="zan-settings-row-desc">Default profile</span>
                      ) : null}
                    </div>
                    {canManage && (
                      <div className="zan-settings-row-control">
                        {!isActive && (
                          <button
                            type="button"
                            className="zan-settings-btn"
                            aria-label={`Switch to profile ${p.name}`}
                            disabled={profileBusy}
                            onClick={() => void switchToProfile(p.id)}
                          >
                            Switch
                          </button>
                        )}
                        <button
                          type="button"
                          className="zan-settings-btn is-ghost"
                          aria-label={`Rename profile ${p.name}`}
                          disabled={profileBusy}
                          onClick={() => setProfileDraft({ id: p.id, value: p.name, touched: false })}
                        >
                          Rename
                        </button>
                      </div>
                    )}
                  </>
                )}
              </div>
            );
          })}
          {canManage &&
            (profileDraft && !profileDraft.id ? (
              <div className="zan-settings-row zan-settings-profile">
                <span className="zan-settings-avatar is-new" aria-hidden="true">
                  <ShellIcon name="plus" size={14} />
                </span>
                <div className="zan-settings-row-info">
                  {editor("New profile name", "Create")}
                  {showDraftError && <span className="zan-settings-field-error">{draftError}</span>}
                </div>
              </div>
            ) : (
              <button
                type="button"
                className="zan-settings-row zan-settings-profile zan-settings-add-row"
                disabled={profileBusy}
                onClick={() => setProfileDraft({ id: "", value: "", touched: false })}
              >
                <span className="zan-settings-avatar is-new" aria-hidden="true">
                  <ShellIcon name="plus" size={14} />
                </span>
                <span className="zan-settings-row-title">New profile</span>
              </button>
            ))}
        </SettingsGroup>
        <p className="zan-settings-footnote">
          {canManage
            ? "Switching opens that profile in its own window."
            : "This host runs a single profile. Multiple profiles need the Zan Chromium engine."}
        </p>
      </>
    );
  };

  /* ----------------------------- Shortcuts ----------------------------- */
  const sidebarUsesSaveChord = shortcutChordKey(shell.shortcuts.toggle_sidebar) === "s";
  const recordingMeta = recordingId ? ZAN_SHORTCUT_CATALOG.find((c) => c.id === recordingId) : null;
  const shortcutStatus =
    notice ||
    (recordingMeta
      ? `Recording "${recordingMeta.label}": press ${isMac ? "⌘" : "Ctrl"}+key, Backspace to disable, or Esc to cancel.`
      : "");

  const renderShortcuts = () => (
    <>
      {sidebarUsesSaveChord && (
        <div className="zan-settings-callout">
          <ShellIcon name="info" size={15} className="zan-settings-callout-icon" />
          <div className="zan-settings-callout-text">
            <span className="zan-settings-callout-title">{mod}S collapses the sidebar</span>
            <span className="zan-settings-callout-desc">While the sidebar has focus it replaces Save Page. Move it to keep saving pages.</span>
          </div>
          <button
            type="button"
            className="zan-settings-btn is-tinted"
            onClick={() => {
              setRecordingId(null);
              applyShortcutBinding("toggle_sidebar", { key: "\\", shift: false, alt: false }, `Toggle sidebar moved to ${mod}\\.`);
            }}
          >
            Use {mod}\
          </button>
        </div>
      )}

      <SettingsGroup label="Sidebar" className="is-shortcuts">
        {ZAN_SHORTCUT_CATALOG.filter((item) => !(shell.isNativeHost && item.id === "toggle_bookmarks_bar")).map((item) => {
          const binding = shell.shortcuts[item.id];
          const isRecording = recordingId === item.id;
          const keys = shortcutKeycaps(binding, isMac);
          return (
            <SettingsRow key={item.id} title={item.label} desc={item.description} className={isRecording ? "is-recording" : ""}>
              {keys.length > 0 && !isRecording && (
                <button
                  type="button"
                  className="zan-settings-clear-btn"
                  title={`Disable ${item.label} shortcut`}
                  aria-label={`Disable ${item.label} shortcut`}
                  onClick={() => {
                    setRecordingId(null);
                    shell.setShortcutBinding(item.id, OFF_BINDING);
                    setNotice(`Disabled "${item.label}".`);
                  }}
                >
                  <ShellIcon name="close" size={12} />
                </button>
              )}
              <button
                type="button"
                className={`zan-settings-keycap-btn${isRecording ? " is-recording" : ""}${keys.length === 0 ? " is-off" : ""}`}
                aria-label={`Change shortcut for ${item.label}${keys.length ? ` (currently ${formatShortcutBinding(binding, isMac)})` : " (off)"}`}
                aria-pressed={isRecording}
                onClick={() => {
                  setNotice("");
                  setRecordingId(isRecording ? null : item.id);
                }}
              >
                {isRecording ? (
                  <span className="zan-settings-keycap-prompt">Type shortcut…</span>
                ) : keys.length ? (
                  <Keycaps keys={keys} />
                ) : (
                  <span className="zan-settings-keycap-prompt">Off</span>
                )}
              </button>
            </SettingsRow>
          );
        })}
      </SettingsGroup>

      <SettingsGroup label="Global" className="is-shortcuts">
        {ZAN_GLOBAL_SHORTCUT_CATALOG.map((item) => {
          const isDisabled = shell.disabledGlobalShortcuts.includes(item.id);
          const formatted = formatShortcutBinding(item.binding, isMac);
          return (
            <SettingsRow key={item.id} title={item.label} desc={item.description}>
              <Keycaps keys={shortcutKeycaps(item.binding, isMac)} muted={isDisabled} />
              {shell.hasGlobalShortcutsHost && (
                <Switch
                  checked={!isDisabled}
                  label={`Enable Zan override for ${item.label}`}
                  onChange={() => {
                    shell.setGlobalShortcutEnabled(item.id, isDisabled);
                    setNotice(
                      isDisabled ? `Enabled Zan ${item.label} (${formatted}).` : `Yielded ${formatted} to native Chromium / webpages.`,
                    );
                  }}
                />
              )}
            </SettingsRow>
          );
        })}
      </SettingsGroup>
    </>
  );

  /* -------------------------- Browser & Updates -------------------------- */
  const renderBrowser = () => {
    const upd = describeUpdateStatus(shell.updateStatus, shell.hostInfo?.chromiumVersion);
    const updMeta = summarizeUpdateMeta(shell.updateStatus, shell.hostInfo?.chromiumVersion);
    const updSubtitle = upd.tone === "info" ? "Updates install automatically in the background." : upd.detail;
    const facts = [
      { label: "Version", value: updMeta.version ? `Zan ${updMeta.version}` : "" },
      { label: "Engine", value: updMeta.engine ? `Chromium ${updMeta.engine}` : "" },
      { label: "Last checked", value: updMeta.checkedAt },
    ].filter((f) => f.value);
    const links = [
      { label: "Settings", icon: "sliders", run: () => shell.executeCommand("openSettings") },
      { label: "Extensions", icon: "puzzle", run: () => shell.openExtensionsPage() },
      { label: "Passwords", icon: "lock", run: () => shell.bridge.createTab("chrome://password-manager/passwords") },
      { label: "Downloads", icon: "download", run: () => shell.executeCommand("openDownloads") },
      { label: "Bookmarks", icon: "bookmark", run: () => shell.executeCommand("openBookmarks") },
      { label: "History", icon: "clock", run: () => shell.executeCommand("openHistory") },
    ];
    return (
      <>
        <SettingsGroup label="Updates" className="zan-settings-update">
          <div className="zan-settings-update-main">
            <span className={`zan-settings-update-badge tone-${upd.tone}`}>
              <ShellIcon name={upd.tone === "warn" ? "alert-triangle" : upd.tone === "ready" ? "download" : "check-circle"} size={18} />
            </span>
            <div className="zan-settings-row-info">
              <span className="zan-settings-update-title">{upd.title}</span>
              <span className="zan-settings-row-desc">{updSubtitle}</span>
            </div>
            <button
              type="button"
              className="zan-settings-btn"
              disabled={shell.checkingUpdates}
              onClick={() => void shell.checkForUpdates()}
            >
              <ShellIcon name="refresh" size={13} className={shell.checkingUpdates ? "zan-settings-spin" : undefined} />
              <span>{shell.checkingUpdates ? "Refreshing…" : "Refresh"}</span>
            </button>
          </div>
          {facts.length > 0 && (
            <dl className="zan-settings-update-facts">
              {facts.map((f) => (
                <div key={f.label} className="zan-settings-update-fact">
                  <dt>{f.label}</dt>
                  <dd>{f.value}</dd>
                </div>
              ))}
            </dl>
          )}
        </SettingsGroup>

        {shell.hasPipControlsHost && (
          <SettingsGroup label="Playback">
            <SettingsRow title="Auto Picture-in-Picture" desc="Pop playing videos out when you switch tabs">
              <Segmented
                label="Auto Picture-in-Picture"
                value={shell.autoPipMode}
                options={[
                  { value: "ask", label: "Ask" },
                  { value: "allow", label: "Always" },
                  { value: "block", label: "Off" },
                ]}
                onChange={(mode) => void shell.setAutoPipMode(mode)}
              />
            </SettingsRow>
          </SettingsGroup>
        )}

        <SettingsGroup label="Chromium pages" className="zan-settings-quick-links">
          {links.map((link) => (
            <button
              key={link.label}
              type="button"
              className="zan-settings-link"
              title={link.label === "Settings" ? "Open Chromium settings" : `Open Chromium ${link.label.toLowerCase()}`}
              onClick={() => openChromiumPage(() => void link.run())}
            >
              <span className="zan-settings-link-icon">
                <ShellIcon name={link.icon} size={15} />
              </span>
              <span className="zan-settings-row-info">
                <span className="zan-settings-row-title">{link.label}</span>
              </span>
              <ShellIcon name="arrow-right" size={13} className="zan-settings-link-arrow" />
            </button>
          ))}
        </SettingsGroup>
      </>
    );
  };

  return (
    <>
      <div className="zan-overlay-backdrop zan-settings-backdrop" onMouseDown={onClose} />
      <div
        ref={dialogRef}
        className="zan-settings-modal"
        role="dialog"
        aria-modal="true"
        aria-labelledby="zan-settings-title"
        tabIndex={-1}
      >
        <nav className="zan-settings-nav" aria-label="Settings sections">
          <div id="zan-settings-title" className="zan-settings-nav-title">
            Zan Settings
          </div>
          <div className="zan-settings-nav-list" role="tablist" aria-orientation="vertical" aria-label="Settings sections">
            {SECTIONS.map((s) => {
              const active = s.id === section;
              return (
                <button
                  key={s.id}
                  ref={(el) => {
                    navRefs.current[s.id] = el;
                  }}
                  id={`zan-settings-tab-${s.id}`}
                  type="button"
                  role="tab"
                  aria-selected={active}
                  aria-controls={`zan-settings-panel-${s.id}`}
                  aria-label={s.label}
                  tabIndex={active ? 0 : -1}
                  className={`zan-settings-nav-item${active ? " is-active" : ""}`}
                  onClick={() => goToSection(s.id)}
                  onKeyDown={handleNavKeyDown}
                >
                  <ShellIcon name={s.icon} size={15} className="zan-settings-nav-icon" />
                  <span className="zan-settings-nav-label">
                    <span className="zan-settings-nav-label-long">{s.label}</span>
                    <span className="zan-settings-nav-label-short">{s.shortLabel}</span>
                  </span>
                </button>
              );
            })}
          </div>
        </nav>

        <div
          id={`zan-settings-panel-${section}`}
          role="tabpanel"
          aria-labelledby={`zan-settings-tab-${section}`}
          className="zan-settings-pane"
        >
          <header className={`zan-settings-pane-header${scrolled ? " is-scrolled" : ""}`}>
            <div className="zan-settings-pane-heading">
              <h2 className="zan-settings-pane-title">{meta.title}</h2>
              <p className="zan-settings-pane-subtitle">{meta.subtitle}</p>
            </div>
            <button type="button" className="zan-settings-close" aria-label="Close settings" onClick={onClose}>
              <ShellIcon name="close" size={14} />
            </button>
          </header>

          <div
            ref={scrollRef}
            className="zan-settings-scroll"
            onScroll={(e) => setScrolled(e.currentTarget.scrollTop > 2)}
          >
            {section === "general"
              ? renderGeneral()
              : section === "profiles"
                ? renderProfiles()
                : section === "shortcuts"
                  ? renderShortcuts()
                  : renderBrowser()}
          </div>

          {section === "shortcuts" && (
            <footer className="zan-settings-pane-footer">
              <span className={`zan-settings-status${shortcutStatus ? " is-active" : ""}`} role="status" aria-live="polite">
                {shortcutStatus || "Click a shortcut to record a new one."}
              </span>
              <button
                type="button"
                className="zan-settings-btn"
                onClick={() => {
                  setRecordingId(null);
                  shell.resetShortcuts();
                  setNotice("Sidebar shortcuts reset to defaults.");
                }}
              >
                Reset defaults
              </button>
            </footer>
          )}
        </div>
      </div>
    </>
  );
}
