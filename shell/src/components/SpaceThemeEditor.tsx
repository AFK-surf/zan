import React, { useMemo, useRef, useState } from "react";
import type { SpaceTheme, SpaceThemeMode, ZanProfileInfo } from "../core/types";
import {
  clamp01,
  SPACE_THEME_MAX_POINTS,
  SPACE_THEME_PRESETS,
  spaceThemeAddPoint,
  spaceThemeMovePoint,
  spaceThemeRemovePoint,
} from "../core/theme";
import { ShellIcon } from "./Icons";

interface SpaceThemeEditorProps {
  theme: SpaceTheme;
  spaceName?: string;
  onRename?: (name: string) => void;
  profiles?: ZanProfileInfo[];
  activeProfileId?: string;
  hasProfileHost?: boolean;
  onSwitchProfile?: (profileId: string) => void;
  onCreateProfile?: (name: string) => Promise<ZanProfileInfo | null>;
  onPreview: (theme: SpaceTheme) => void;
  onCommit: (theme: SpaceTheme) => void;
  onClose?: () => void;
  embedded?: boolean;
}

const PRESETS_PER_PAGE = 7;

export function SpaceThemeEditor({
  theme,
  spaceName,
  onRename,
  profiles,
  activeProfileId,
  hasProfileHost,
  onSwitchProfile,
  onCreateProfile,
  onPreview,
  onCommit,
  onClose,
  embedded = false,
}: SpaceThemeEditorProps) {
  const [selectedIdx, setSelectedIdx] = useState(0);
  const [page, setPage] = useState(0);
  const [nameDraft, setNameDraft] = useState(spaceName || "");
  const [addingProfile, setAddingProfile] = useState(false);
  const [newProfileName, setNewProfileName] = useState("");
  const canvasRef = useRef<HTMLDivElement>(null);
  const dialRef = useRef<HTMLDivElement>(null);

  const safeIdx = Math.min(selectedIdx, Math.max(0, theme.points.length - 1));
  const totalPages = Math.ceil(SPACE_THEME_PRESETS.length / PRESETS_PER_PAGE);
  const visiblePresets = SPACE_THEME_PRESETS.slice(page * PRESETS_PER_PAGE, (page + 1) * PRESETS_PER_PAGE);

  // Sine wave path for Grain slider (1:1 port of Farview st_wave_points)
  const wavePath = useMemo(() => {
    const w = 180;
    const h = 44;
    const amp = 5.5;
    const periods = 6;
    const pts: string[] = [];
    for (let i = 0; i <= 72; i++) {
      const f = i / 72;
      const x = 8 + (w - 16) * f;
      const y = h / 2 - amp * Math.sin(f * periods * Math.PI * 2);
      pts.push(`${i === 0 ? "M" : "L"}${x.toFixed(1)},${y.toFixed(1)}`);
    }
    return pts.join(" ");
  }, []);

  const updatePointFromPointer = (idx: number, clientX: number, clientY: number, commitNow: boolean) => {
    const el = canvasRef.current;
    if (!el) return;
    const rect = el.getBoundingClientRect();
    const x = clamp01((clientX - rect.left) / rect.width);
    const y = clamp01((clientY - rect.top) / rect.height);
    const next = spaceThemeMovePoint(theme, idx, x, y);
    onPreview(next);
    if (commitNow) onCommit(next);
  };

  const handleCanvasPointerDown = (e: React.PointerEvent, idx: number) => {
    e.stopPropagation();
    setSelectedIdx(idx);
    (e.currentTarget as HTMLElement).setPointerCapture(e.pointerId);
    updatePointFromPointer(idx, e.clientX, e.clientY, false);
  };

  const handleCanvasPointerMove = (e: React.PointerEvent, idx: number) => {
    if (e.buttons !== 1) return;
    updatePointFromPointer(idx, e.clientX, e.clientY, false);
  };

  const handleCanvasPointerUp = (e: React.PointerEvent, idx: number) => {
    updatePointFromPointer(idx, e.clientX, e.clientY, true);
  };

  const updateDialFromPointer = (clientX: number, clientY: number, commitNow: boolean) => {
    const el = dialRef.current;
    if (!el) return;
    const rect = el.getBoundingClientRect();
    const dx = clientX - (rect.left + rect.width / 2);
    const dy = clientY - (rect.top + rect.height / 2);
    if (dx * dx + dy * dy < 4) return;
    const sweep = (300 * Math.PI) / 180;
    const angle = Math.atan2(dx, -dy);
    const intensity = clamp01((angle + sweep / 2) / sweep);
    const next = { ...theme, intensity };
    onPreview(next);
    if (commitNow) onCommit(next);
  };

  const setMode = (mode: SpaceThemeMode) => {
    const next = { ...theme, mode };
    onPreview(next);
    onCommit(next);
  };

  const applyPreset = (presetTheme: SpaceTheme) => {
    const next: SpaceTheme = {
      ...theme,
      points: presetTheme.points,
    };
    setSelectedIdx(0);
    onPreview(next);
    onCommit(next);
  };

  const dialTicks = useMemo(() => {
    const count = 21;
    const sweep = (300 * Math.PI) / 180;
    const r = 24;
    const cx = 28;
    const cy = 28;
    return Array.from({ length: count }, (_, i) => {
      const f = i / (count - 1);
      const a = -sweep / 2 + sweep * f;
      return {
        f,
        x: cx + r * Math.sin(a),
        y: cy - r * Math.cos(a),
      };
    });
  }, []);

  const knobAngleDeg = -150 + 300 * theme.intensity;

  const content = (
    <div style={{ display: "flex", flexDirection: "column", gap: 10, padding: embedded ? 8 : 12 }}>
      {/* Header & Appearance Mode */}
      <div style={{ display: "flex", alignItems: "center", justifyContent: "space-between", gap: 8 }}>
        <div style={{ display: "flex", alignItems: "center", gap: 4 }}>
          {(
            [
              ["auto", "Auto", "sliders"],
              ["light", "Light", "sun"],
              ["dark", "Dark", "moon"],
            ] as const
          ).map(([m, label, icon]) => {
            const active = theme.mode === m;
            return (
              <button
                key={m}
                type="button"
                title={`Appearance: ${label}`}
                aria-label={`Appearance: ${label}`}
                aria-pressed={active}
                onClick={() => setMode(m)}
                style={{
                  width: 32,
                  height: 32,
                  borderRadius: 8,
                  display: "inline-flex",
                  alignItems: "center",
                  justifyContent: "center",
                  background: active ? "var(--separator-strong)" : "transparent",
                  color: active ? "var(--ink)" : "var(--ink-secondary)",
                }}
              >
                <ShellIcon name={icon} size={16} />
              </button>
            );
          })}
        </div>

        <div style={{ display: "flex", alignItems: "center", gap: 2 }}>
          <button
            type="button"
            title="Remove color point"
            aria-label="Remove color point"
            disabled={theme.points.length <= 1}
            onClick={() => {
              const next = spaceThemeRemovePoint(theme, safeIdx);
              setSelectedIdx(Math.max(0, safeIdx - 1));
              onPreview(next);
              onCommit(next);
            }}
            style={{
              width: 28,
              height: 28,
              borderRadius: 8,
              display: "inline-flex",
              alignItems: "center",
              justifyContent: "center",
              opacity: theme.points.length <= 1 ? 0.35 : 1,
              color: "var(--ink-secondary)",
            }}
          >
            <ShellIcon name="minus" size={14} />
          </button>
          <button
            type="button"
            title="Add color point (up to 3)"
            aria-label="Add color point"
            disabled={theme.points.length >= SPACE_THEME_MAX_POINTS}
            onClick={() => {
              const next = spaceThemeAddPoint(theme);
              setSelectedIdx(next.points.length - 1);
              onPreview(next);
              onCommit(next);
            }}
            style={{
              width: 28,
              height: 28,
              borderRadius: 8,
              display: "inline-flex",
              alignItems: "center",
              justifyContent: "center",
              opacity: theme.points.length >= SPACE_THEME_MAX_POINTS ? 0.35 : 1,
              color: "var(--ink-secondary)",
            }}
          >
            <ShellIcon name="plus" size={14} />
          </button>
          {onClose && (
            <button
              type="button"
              title="Close theme editor"
              aria-label="Close"
              onClick={onClose}
              style={{
                width: 28,
                height: 28,
                borderRadius: 8,
                display: "inline-flex",
                alignItems: "center",
                justifyContent: "center",
                color: "var(--ink-secondary)",
              }}
            >
              <ShellIcon name="close" size={14} />
            </button>
          )}
        </div>
      </div>

      {/* Optional Space Rename Row */}
      {onRename && (
        <form
          onSubmit={(e) => {
            e.preventDefault();
            if (nameDraft.trim()) onRename(nameDraft.trim());
          }}
          style={{ display: "flex", gap: 6 }}
        >
          <input
            className="zan-field"
            value={nameDraft}
            onChange={(e) => setNameDraft(e.target.value)}
            placeholder="Space name"
            aria-label="Space name"
          />
          <button
            type="submit"
            style={{
              padding: "0 10px",
              height: 32,
              borderRadius: 8,
              fontSize: 12,
              fontWeight: 500,
              color: "var(--accent-text)",
              background: "var(--row-hover)",
              flexShrink: 0,
            }}
          >
            Save
          </button>
        </form>
      )}

      {/* 2D Color Canvas (1-3 draggable handles) */}
      <div
        ref={canvasRef}
        className="zan-theme-canvas"
        onPointerDown={(e) => updatePointFromPointer(safeIdx, e.clientX, e.clientY, true)}
      >
        {theme.points.map((pt, idx) => (
          <button
            key={idx}
            type="button"
            aria-label={`Color point ${idx + 1}`}
            className={`zan-theme-handle${idx === safeIdx ? " is-selected" : ""}`}
            style={{
              left: `${pt.x * 100}%`,
              top: `${pt.y * 100}%`,
              background: pt.hex,
            }}
            onPointerDown={(e) => handleCanvasPointerDown(e, idx)}
            onPointerMove={(e) => handleCanvasPointerMove(e, idx)}
            onPointerUp={(e) => handleCanvasPointerUp(e, idx)}
          />
        ))}
      </div>

      {/* Presets Swatch Row with Paging */}
      <div className="zan-preset-row">
        <button
          type="button"
          aria-label="Previous presets"
          onClick={() => setPage((p) => (p - 1 + totalPages) % totalPages)}
          style={{ width: 24, height: 24, borderRadius: 6, color: "var(--ink-secondary)", display: "inline-flex", alignItems: "center", justifyContent: "center" }}
        >
          <ShellIcon name="chevron-left" size={14} />
        </button>
        <div style={{ display: "flex", alignItems: "center", gap: 6, flex: 1, justifyContent: "center" }}>
          {visiblePresets.map((preset) => {
            const pts = preset.theme.points;
            const bg =
              pts.length === 1
                ? pts[0].hex
                : `linear-gradient(135deg, ${pts.map((p) => p.hex).join(", ")})`;
            return (
              <button
                key={preset.key}
                type="button"
                title={preset.label}
                aria-label={preset.label}
                className="zan-preset-swatch"
                style={{ background: bg }}
                onClick={() => applyPreset(preset.theme)}
              />
            );
          })}
        </div>
        <button
          type="button"
          aria-label="Next presets"
          onClick={() => setPage((p) => (p + 1) % totalPages)}
          style={{ width: 24, height: 24, borderRadius: 6, color: "var(--ink-secondary)", display: "inline-flex", alignItems: "center", justifyContent: "center" }}
        >
          <ShellIcon name="chevron-right" size={14} />
        </button>
      </div>

      {/* Grain Wavy Slider + Intensity Circular Dial */}
      <div style={{ display: "flex", alignItems: "center", gap: 10 }}>
        <div style={{ flex: 1, display: "flex", flexDirection: "column", gap: 2 }}>
          <div style={{ display: "flex", justifyContent: "space-between", fontSize: 11, color: "var(--ink-secondary)" }}>
            <span>Grain</span>
            <span style={{ fontVariantNumeric: "tabular-nums" }}>{Math.round(theme.grain * 100)}%</span>
          </div>
          <div style={{ position: "relative", height: 44, display: "flex", alignItems: "center" }}>
            <svg width="100%" height="44" viewBox="0 0 180 44" preserveAspectRatio="none" style={{ pointerEvents: "none" }}>
              <path d={wavePath} fill="none" stroke="var(--separator-strong)" strokeWidth="2.5" strokeLinecap="round" />
            </svg>
            <input
              type="range"
              min={0}
              max={1}
              step={0.01}
              value={theme.grain}
              aria-label="Grain"
              onChange={(e) => {
                const next = { ...theme, grain: Number(e.target.value) };
                onPreview(next);
                onCommit(next);
              }}
              style={{
                position: "absolute",
                inset: 0,
                width: "100%",
                height: "100%",
                margin: 0,
                opacity: 0,
                cursor: "ew-resize",
              }}
            />
            <span
              style={{
                position: "absolute",
                left: `calc(${theme.grain * 100}% - ${theme.grain * 16}px)`,
                width: 16,
                height: 36,
                borderRadius: 8,
                background: "#ffffff",
                boxShadow: "0 2px 6px rgba(0,0,0,0.24)",
                pointerEvents: "none",
              }}
            />
          </div>
        </div>

        {/* Circular Intensity Dial */}
        <div style={{ display: "flex", flexDirection: "column", alignItems: "center", gap: 2 }}>
          <span style={{ fontSize: 11, color: "var(--ink-secondary)", fontVariantNumeric: "tabular-nums" }}>
            {Math.round(theme.intensity * 100)}%
          </span>
          <div
            ref={dialRef}
            role="slider"
            tabIndex={0}
            aria-label="Theme intensity"
            aria-valuemin={0}
            aria-valuemax={100}
            aria-valuenow={Math.round(theme.intensity * 100)}
            onPointerDown={(e) => {
              (e.currentTarget as HTMLElement).setPointerCapture(e.pointerId);
              updateDialFromPointer(e.clientX, e.clientY, false);
            }}
            onPointerMove={(e) => {
              if (e.buttons === 1) updateDialFromPointer(e.clientX, e.clientY, false);
            }}
            onPointerUp={(e) => updateDialFromPointer(e.clientX, e.clientY, true)}
            style={{ position: "relative", width: 56, height: 56, cursor: "pointer", flexShrink: 0 }}
          >
            <svg width="56" height="56" viewBox="0 0 56 56">
              {dialTicks.map((tk, i) => (
                <circle
                  key={i}
                  cx={tk.x}
                  cy={tk.y}
                  r={1.4}
                  fill={tk.f <= theme.intensity + 0.01 ? "var(--ink-secondary)" : "var(--separator-strong)"}
                />
              ))}
              <circle cx="28" cy="28" r="16" fill="none" stroke="var(--separator-strong)" strokeWidth="1" />
              <g transform={`rotate(${knobAngleDeg} 28 28)`}>
                <rect x="26" y="4" width="4" height="10" rx="2" fill="var(--ink)" />
              </g>
            </svg>
          </div>
        </div>
      </div>

      {!embedded && profiles && profiles.length > 0 && onSwitchProfile && (
        <div className="zan-profile-section">
          <div className="zan-profile-section-head">
            <span className="zan-profile-section-label">Window Profile</span>
            {hasProfileHost && onCreateProfile && !addingProfile && (
              <button
                type="button"
                className="zan-profile-add-btn"
                onClick={() => setAddingProfile(true)}
              >
                + New
              </button>
            )}
          </div>
          {hasProfileHost && addingProfile && onCreateProfile ? (
            <div className="zan-profile-create-row">
              <input
                className="zan-field"
                autoFocus
                value={newProfileName}
                placeholder="Profile name (e.g. Work)"
                aria-label="New profile name"
                onChange={(e) => setNewProfileName(e.target.value)}
                onKeyDown={(e) => {
                  if (e.nativeEvent.isComposing || e.keyCode === 229) return;
                  if (e.key === "Enter" && newProfileName.trim()) {
                    e.preventDefault();
                    void onCreateProfile(newProfileName.trim()).then((created) => {
                      if (created) onSwitchProfile(created.id);
                      setNewProfileName("");
                      setAddingProfile(false);
                    });
                  } else if (e.key === "Escape") {
                    setAddingProfile(false);
                    setNewProfileName("");
                  }
                }}
              />
              <button
                type="button"
                className="zan-btn-primary"
                style={{ width: "auto", height: 32, padding: "0 10px" }}
                disabled={!newProfileName.trim()}
                onClick={() => {
                  if (!newProfileName.trim()) return;
                  void onCreateProfile(newProfileName.trim()).then((created) => {
                    if (created) onSwitchProfile(created.id);
                    setNewProfileName("");
                    setAddingProfile(false);
                  });
                }}
              >
                Add
              </button>
            </div>
          ) : (
            <select
              className="zan-profile-select"
              aria-label="Switch window profile"
              disabled={!hasProfileHost}
              value={hasProfileHost ? activeProfileId || "Default" : profiles[0]?.id || "Default"}
              onChange={(e) => onSwitchProfile(e.target.value)}
            >
              {profiles.map((p) => (
                <option key={p.id} value={p.id}>
                  {p.name}
                  {p.isDefault ? " (Default)" : ""}
                </option>
              ))}
            </select>
          )}
          <span className="zan-profile-hint">
            {hasProfileHost
              ? "Each Profile runs in its own window with isolated cookies, logins, Spaces, and extensions."
              : "Multi-profile requires engine v0.3+ (current host runs a single Profile)."}
          </span>
        </div>
      )}
    </div>
  );

  if (embedded) {
    return <div className="zan-glass-card">{content}</div>;
  }

  return (
    <div className="zan-glass-card">
      {content}
    </div>
  );
}
