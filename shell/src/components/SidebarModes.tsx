import { useMemo, useState } from "react";
import type { LibraryFile, LibrarySection } from "../core/types";
import type { ZanShellStore } from "../core/store";
import { ShellIcon, SiteTile } from "./Icons";
import { SpaceThemeEditor } from "./SpaceThemeEditor";
import { formatAutoArchiveLabel } from "../core/autoArchive";

const LIBRARY_SECTIONS: Array<{ key: LibrarySection; label: string; icon: string; placeholder: string; emptyLine: string }> = [
  { key: "media", label: "Media", icon: "image", placeholder: "Search Media", emptyLine: "Pictures, video and sound you download show up here." },
  { key: "downloads", label: "Downloads", icon: "download", placeholder: "Search Downloads", emptyLine: "Files you download show up here." },
  { key: "spaces", label: "Spaces", icon: "layers", placeholder: "Search Spaces", emptyLine: "Spaces you make show up here." },
  { key: "boosts", label: "Boosts", icon: "sparkles", placeholder: "Search Boosts", emptyLine: "Change a site's colors or fonts with Boost and it shows up here." },
  { key: "archived", label: "Archived", icon: "archive", placeholder: "Search Archived Tabs", emptyLine: "Tabs you close or clear show up here, ready to reopen." },
];

function isMediaFile(f: LibraryFile): boolean {
  return ["PNG", "JPG", "JPEG", "GIF", "WEBP", "SVG", "MP4", "MOV", "WEBM", "MP3", "WAV"].includes(f.ext.toUpperCase());
}

function fileIcon(ext: string): string {
  const e = ext.toUpperCase();
  if (["PNG", "JPG", "JPEG", "GIF", "WEBP", "SVG"].includes(e)) return "image";
  if (["MP4", "MOV", "WEBM"].includes(e)) return "video";
  if (["ZIP", "DMG", "TAR", "GZ", "ZST"].includes(e)) return "archive";
  if (["JS", "TS", "JSON", "HTML", "CSS", "MD"].includes(e)) return "file-code";
  if (["PDF", "TXT"].includes(e)) return "file-text";
  return "file";
}

export function CreateSpaceView({ shell }: { shell: ZanShellStore }) {
  const [name, setName] = useState("");
  const [themeOpen, setThemeOpen] = useState(false);
  const draft = shell.draftSpaceTheme || shell.effectiveTheme;
  const frontAccent = draft.points[0]?.hex || "#007AFF";

  return (
    <div className="zan-mode-layer">
      <form
        className="zan-create-space"
        onSubmit={(e) => {
          e.preventDefault();
          if (name.trim()) shell.finishCreateSpace(name, draft);
        }}
      >
        {/* 3 fanned tab cards previewing the new Space color */}
        <div className="zan-cards-art" aria-hidden="true">
          <div className="zan-art-card left">
            <div className="zan-art-band" />
            <div className="zan-art-line" style={{ width: 20 }} />
            <div className="zan-art-line" style={{ width: 16 }} />
          </div>
          <div className="zan-art-card right">
            <div className="zan-art-band" />
            <div className="zan-art-line" style={{ width: 18 }} />
            <div className="zan-art-line" style={{ width: 12 }} />
          </div>
          <div className="zan-art-card front">
            <div className="zan-art-band" style={{ background: frontAccent }} />
            <div className="zan-art-line" style={{ width: 20 }} />
            <div className="zan-art-line" style={{ width: 16 }} />
            <div className="zan-art-line" style={{ width: 12 }} />
          </div>
        </div>

        <h2 className="zan-create-title">New Space</h2>
        <p className="zan-create-sub">Keep tabs, folders and theme together for a project.</p>

        <input
          className="zan-field"
          autoFocus
          value={name}
          onChange={(e) => setName(e.target.value)}
          placeholder="Name this Space"
          aria-label="Space name"
        />

        <button
          type="button"
          className="zan-theme-pick-row"
          onClick={() => setThemeOpen((v) => !v)}
        >
          <span>Choose a theme</span>
          <span className="zan-swatch-dots">
            {draft.points.map((pt, idx) => (
              <span key={idx} className="zan-swatch-dot" style={{ background: pt.hex }} />
            ))}
          </span>
        </button>

        {themeOpen && (
          <div style={{ width: "100%" }}>
            <SpaceThemeEditor
              embedded
              theme={draft}
              onPreview={(t) => shell.setDraftSpaceTheme(t)}
              onCommit={(t) => shell.setDraftSpaceTheme(t)}
            />
          </div>
        )}

        <div className="zan-create-actions">
          <button type="submit" className="zan-btn-primary" disabled={!name.trim()}>
            Create Space
          </button>
          <button type="button" className="zan-btn-secondary" onClick={shell.cancelCreateSpace}>
            Cancel
          </button>
        </div>
      </form>
    </div>
  );
}

export function LibraryView({ shell }: { shell: ZanShellStore }) {
  const [query, setQuery] = useState("");
  const q = query.trim().toLowerCase();
  const canBoosts = !shell.isNativeHost || shell.hasScopedBoostHost;
  const visibleSections = useMemo(
    () => (canBoosts ? LIBRARY_SECTIONS : LIBRARY_SECTIONS.filter((s) => s.key !== "boosts")),
    [canBoosts],
  );
  const effectiveSection =
    !canBoosts && shell.librarySection === "boosts" ? "downloads" : shell.librarySection;
  const activeSec = visibleSections.find((s) => s.key === effectiveSection) || visibleSections[1] || visibleSections[0];

  const files = useMemo(() => {
    return shell.effectiveDownloads.filter((f) => {
      if (shell.librarySection === "media" && !isMediaFile(f)) return false;
      if (!q) return true;
      return [f.name, f.sourceHost, f.ext].some((v) => v.toLowerCase().includes(q));
    });
  }, [shell.effectiveDownloads, shell.librarySection, q]);

  const spaces = useMemo(() => {
    return shell.data.spaces.filter((sp) => !q || sp.name.toLowerCase().includes(q));
  }, [shell.data.spaces, q]);

  const boosts = useMemo(() => {
    return shell.data.boosts.filter((b) => !q || b.host.toLowerCase().includes(q));
  }, [shell.data.boosts, q]);

  const archived = useMemo(() => {
    return shell.effectiveArchivedTabs.filter((a) => !q || a.title.toLowerCase().includes(q) || a.url.toLowerCase().includes(q));
  }, [shell.effectiveArchivedTabs, q]);

  return (
    <div className="zan-mode-layer">
      <div className="zan-library">
        {/* Left section rail */}
        <div className="zan-library-rail" role="tablist" aria-label="Library sections">
          {visibleSections.map((sec) => {
            const active = effectiveSection === sec.key;
            return (
              <button
                key={sec.key}
                type="button"
                role="tab"
                aria-selected={active}
                className={`zan-library-rail-btn${active ? " is-active" : ""}`}
                onClick={() => {
                  shell.setLibrarySection(sec.key);
                  setQuery("");
                }}
              >
                <ShellIcon name={sec.icon} size={16} />
                <span>{sec.label}</span>
              </button>
            );
          })}

          <div style={{ marginTop: "auto" }}>
            <button
              type="button"
              className="zan-library-rail-btn"
              style={{ width: "100%" }}
              onClick={() => shell.setSidebarMode("tabs")}
              title="Back to tabs"
              aria-label="Back to tabs"
            >
              <ShellIcon name="chevron-left" size={16} />
              <span>Back</span>
            </button>
          </div>
        </div>

        {/* Right content */}
        <div className="zan-library-content">
          <input
            className="zan-field"
            value={query}
            onChange={(e) => setQuery(e.target.value)}
            placeholder={activeSec.placeholder}
            aria-label={activeSec.placeholder}
          />

          <div className="zan-library-list">
            {(shell.librarySection === "media" || shell.librarySection === "downloads") && (
              files.length === 0 ? (
                <EmptySection icon={activeSec.icon} line={activeSec.emptyLine} />
              ) : (
                files.map((f) => (
                  <div key={f.id} className={`zan-library-card${f.isDangerous ? " is-dangerous" : ""}`}>
                    {f.previewColor && (
                      <div
                        style={{
                          height: 60,
                          borderRadius: 6,
                          background: `linear-gradient(135deg, ${f.previewColor}, color-mix(in srgb, ${f.previewColor} 45%, #ffffff))`,
                          display: "flex",
                          alignItems: "flex-end",
                          padding: 6,
                          fontSize: 10,
                          fontWeight: 600,
                          color: "#fff",
                        }}
                      >
                        {f.ext}
                      </div>
                    )}
                    <div className="zan-library-card-row">
                      <span
                        className="zan-mono-tile"
                        style={f.isDangerous ? { color: "var(--danger)", background: "var(--danger-bg)" } : undefined}
                      >
                        <ShellIcon name={f.isDangerous ? "alert-triangle" : fileIcon(f.ext)} size={14} />
                      </span>
                      <div className="zan-library-meta">
                        <span className="zan-library-name" title={f.name}>{f.name}</span>
                        <span
                          className="zan-library-sub"
                          style={f.isDangerous ? { color: "var(--danger)", fontWeight: 500 } : undefined}
                        >
                          {f.isDangerous || f.state === "in_progress" ? f.stateLabel : f.sizeLabel}
                        </span>
                      </div>
                      {f.nativeDownloadId !== undefined && (
                        <div style={{ display: "flex", alignItems: "center", gap: 2 }}>
                          {f.isDangerous ? (
                            shell.hasNativePagesHost && (
                              <button
                                type="button"
                                className="zan-danger-review-btn"
                                title="Review blocked download in Chromium Downloads"
                                onClick={() => void shell.executeCommand("openDownloads")}
                              >
                                Review
                              </button>
                            )
                          ) : f.state === "in_progress" ? (
                            <>
                              {shell.hasDownloadControlsHost && (
                                <button
                                  type="button"
                                  className="zan-capsule-btn"
                                  title={f.paused ? "Resume download" : "Pause download"}
                                  aria-label={f.paused ? `Resume ${f.name}` : `Pause ${f.name}`}
                                  onClick={() =>
                                    void (f.paused
                                      ? shell.resumeDownload(f.nativeDownloadId!)
                                      : shell.pauseDownload(f.nativeDownloadId!))
                                  }
                                >
                                  <span className="zan-capsule-btn-face">
                                    <ShellIcon name={f.paused ? "play" : "pause"} size={12} />
                                  </span>
                                </button>
                              )}
                              <button
                                type="button"
                                className="zan-capsule-btn"
                                title="Cancel download"
                                aria-label={`Cancel ${f.name}`}
                                onClick={() => void shell.cancelDownload(f.nativeDownloadId!)}
                              >
                                <span className="zan-capsule-btn-face"><ShellIcon name="close" size={13} /></span>
                              </button>
                            </>
                          ) : (
                            <>
                              {f.state === "failed" && f.canResume && shell.hasDownloadControlsHost && (
                                <button
                                  type="button"
                                  className="zan-capsule-btn"
                                  title="Resume download"
                                  aria-label={`Resume ${f.name}`}
                                  onClick={() => void shell.resumeDownload(f.nativeDownloadId!)}
                                >
                                  <span className="zan-capsule-btn-face"><ShellIcon name="play" size={12} /></span>
                                </button>
                              )}
                              {f.canOpen && (
                                <button
                                  type="button"
                                  className="zan-capsule-btn"
                                  title="Open file"
                                  aria-label={`Open ${f.name}`}
                                  onClick={() => void shell.openDownload(f.nativeDownloadId!)}
                                >
                                  <span className="zan-capsule-btn-face"><ShellIcon name="external-link" size={13} /></span>
                                </button>
                              )}
                              <button
                                type="button"
                                className="zan-capsule-btn"
                                title="Show in folder"
                                aria-label={`Show ${f.name} in folder`}
                                onClick={() => void shell.showDownloadInFolder(f.nativeDownloadId!)}
                              >
                                <span className="zan-capsule-btn-face"><ShellIcon name="folder" size={13} /></span>
                              </button>
                            </>
                          )}
                        </div>
                      )}
                    </div>
                    {f.state === "in_progress" && !f.isDangerous && (
                      <div className="zan-mini-player-track" style={{ margin: 0 }}>
                        <div className="zan-mini-player-fill" style={{ width: `${Math.round(f.progress * 100)}%`, background: "var(--accent)", opacity: 1 }} />
                      </div>
                    )}
                  </div>
                ))
              )
            )}

            {shell.librarySection === "spaces" && (
              spaces.map((sp) => {
                const count = shell.tabs.filter((t) => t.spaceId === sp.id).length;
                const isActive = sp.id === shell.activeSpace?.id;
                return (
                  <div key={sp.id} className="zan-library-card">
                    <div className="zan-library-card-row">
                      <span className="zan-swatch-dots">
                        {sp.theme.points.map((pt, idx) => (
                          <span key={idx} className="zan-swatch-dot" style={{ background: pt.hex }} />
                        ))}
                      </span>
                      <button
                        type="button"
                        className="zan-library-meta"
                        style={{ textAlign: "left" }}
                        onClick={() => shell.selectSpace(sp.id)}
                      >
                        <span className="zan-library-name">{sp.name}{isActive ? " (Active)" : ""}</span>
                        <span className="zan-library-sub">
                          {count} {count === 1 ? "tab" : "tabs"}
                          {` · ${shell.activeProfile.name}`}
                        </span>
                      </button>
                      <button
                        type="button"
                        title="Customize theme"
                        aria-label={`Customize ${sp.name} theme`}
                        className="zan-capsule-btn"
                        onClick={() => shell.setOverlay({ kind: "spaceTheme", spaceId: sp.id })}
                      >
                        <span className="zan-capsule-btn-face">
                          <ShellIcon name="palette" size={14} />
                        </span>
                      </button>
                    </div>
                  </div>
                );
              })
            )}

            {canBoosts && effectiveSection === "boosts" && (
              boosts.length === 0 ? (
                <EmptySection icon={activeSec.icon} line={activeSec.emptyLine} />
              ) : (
                boosts.map((b) => (
                  <div key={b.host} className="zan-library-card">
                    <div className="zan-library-card-row">
                      <SiteTile url={`https://${b.host}`} size={20} isNativeHost={shell.isNativeHost} />
                      <button
                        type="button"
                        className="zan-library-meta"
                        style={{ textAlign: "left" }}
                        onClick={() => shell.setOverlay({ kind: "boosts", host: b.host })}
                      >
                        <span className="zan-library-name">{b.host}</span>
                        <span className="zan-library-sub">{b.fontFamily} · {Math.round(b.fontScale * 100)}%</span>
                      </button>
                      <button
                        type="button"
                        role="switch"
                        aria-checked={b.enabled}
                        aria-label={`Boost for ${b.host}`}
                        className={`zan-switch${b.enabled ? " is-on" : ""}`}
                        onClick={() => shell.saveBoost({ ...b, enabled: !b.enabled })}
                      >
                        <span className="zan-switch-knob" />
                      </button>
                    </div>
                  </div>
                ))
              )
            )}

            {shell.librarySection === "archived" && (
              <>
                <div style={{ display: "flex", alignItems: "center", justifyContent: "space-between", gap: 6, padding: "0 2px" }}>
                  <span style={{ fontSize: 11, color: "var(--ink-secondary)" }}>
                    Auto-archive: {formatAutoArchiveLabel(shell.autoArchiveHours)} · Kept 30d
                  </span>
                  {shell.data.archivedTabs.length > 0 && (
                    <button
                      type="button"
                      onClick={shell.clearArchivedTabs}
                      style={{ fontSize: 11, fontWeight: 500, color: "var(--ink-secondary)", padding: "2px 6px" }}
                    >
                      {shell.hasBrowserDataHost ? "Clear 30d archive" : "Clear archived"}
                    </button>
                  )}
                </div>
                {archived.length === 0 ? (
                  <EmptySection icon={activeSec.icon} line={activeSec.emptyLine} />
                ) : (
                  archived.map((item) => (
                    <button
                      key={item.id}
                      type="button"
                      className="zan-library-card"
                      style={{ textAlign: "left" }}
                      onClick={() => void shell.reopenClosedTab(item)}
                    >
                      <div className="zan-library-card-row">
                        <SiteTile url={item.url} size={18} isNativeHost={shell.isNativeHost} />
                        <div className="zan-library-meta">
                          <span className="zan-library-name">{item.title}</span>
                          <span className="zan-library-sub">
                            {item.kind === "archived" ? "Archived · Restore" : "Closed · Restore"}
                          </span>
                        </div>
                        <ShellIcon name="undo" size={14} />
                      </div>
                    </button>
                  ))
                )}
              </>
            )}
          </div>

          {shell.hasNativePagesHost && (effectiveSection === "downloads" || effectiveSection === "archived") && (
            <button
              type="button"
              className="zan-library-footer-link"
              onClick={() =>
                void shell.executeCommand(effectiveSection === "downloads" ? "openDownloads" : "openHistory")
              }
            >
              <ShellIcon name="external-link" size={13} />
              <span>{effectiveSection === "downloads" ? "Open Downloads Manager" : "Open Full History"}</span>
            </button>
          )}
        </div>
      </div>
    </div>
  );
}

function EmptySection({ icon, line }: { icon: string; line: string }) {
  return (
    <div className="zan-empty-state">
      <span className="zan-mono-tile" style={{ width: 36, height: 36, borderRadius: 10 }}>
        <ShellIcon name={icon} size={18} />
      </span>
      <span style={{ fontSize: 13, fontWeight: 500, color: "var(--ink)" }}>Nothing here yet</span>
      <span style={{ fontSize: 12 }}>{line}</span>
    </div>
  );
}
