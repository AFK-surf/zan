import { useLayoutEffect, useRef, useState, type MouseEvent } from "react";
import type { ZanExtensionAction } from "../core/types";
import type { ZanShellStore } from "../core/store";
import {
  extensionBadgeLabel,
  extensionMonogram,
  DEFAULT_EXTENSION_STRIP_WIDTH,
  maxInlinePinnedExtensions,
  pinnedExtensions,
} from "../core/extensions";
import { ShellIcon } from "./Icons";

const DEFAULT_BADGE_COLOR = "#5F6368";

export function ExtensionIcon({ ext, size }: { ext: ZanExtensionAction; size: number }) {
  return (
    <span
      className={`zan-ext-icon${ext.enabled ? "" : " is-disabled"}`}
      style={{ width: size, height: size }}
      aria-hidden="true"
    >
      {ext.iconDataUrl ? (
        <img src={ext.iconDataUrl} width={size} height={size} alt="" draggable={false} />
      ) : (
        <span className="zan-ext-monogram" style={{ fontSize: Math.round(size * 0.55) }}>
          {extensionMonogram(ext.name)}
        </span>
      )}
    </span>
  );
}

export function ExtensionBadge({ ext, inline = false }: { ext: ZanExtensionAction; inline?: boolean }) {
  const label = extensionBadgeLabel(ext.badgeText);
  if (!label) return null;
  return (
    <span
      className={`zan-ext-badge${inline ? " is-inline" : ""}`}
      style={{ background: ext.badgeColor || DEFAULT_BADGE_COLOR }}
    >
      {label}
    </span>
  );
}

function extensionTitle(ext: ZanExtensionAction): string {
  const parts = [ext.name];
  if (ext.badgeText) parts.push(`(${ext.badgeText})`);
  if (!ext.enabled) parts.push("— not available on this page");
  return parts.join(" ");
}

/**
 * Sidebar strip under the address capsule: pinned extension actions (click = native action /
 * MV3 popup) plus the Extensions popover entry. Only rendered on hosts with the "extensions"
 * capability; v0.2.2 hosts keep just the More menu → chrome://extensions entry.
 */
export function ExtensionsStrip({ shell }: { shell: ZanShellStore }) {
  if (!shell.hasExtensionsHost || shell.extensions.length === 0) return null;
  return <ExtensionsStripInner shell={shell} />;
}

function ExtensionsStripInner({ shell }: { shell: ZanShellStore }) {
  const stripRef = useRef<HTMLDivElement>(null);
  const [stripWidth, setStripWidth] = useState<number>(DEFAULT_EXTENSION_STRIP_WIDTH);

  // Fit pinned icons to the real strip width (sidebar resize / sidebar-only mode) and always
  // keep one slot for the Extensions button; overflow stays reachable in the popover.
  useLayoutEffect(() => {
    const el = stripRef.current;
    if (!el) return;
    const measure = () => setStripWidth(el.clientWidth);
    measure();
    if (typeof ResizeObserver !== "function") return;
    const ro = new ResizeObserver(measure);
    ro.observe(el);
    return () => ro.disconnect();
  }, []);

  const pinned = pinnedExtensions(shell.extensions).slice(0, maxInlinePinnedExtensions(stripWidth));
  const isOpen = shell.overlay.kind === "extensions";

  const openPanel = (e: MouseEvent<HTMLButtonElement>) => {
    const strip = (e.currentTarget.closest(".zan-ext-strip") as HTMLElement | null) || e.currentTarget;
    const rect = strip.getBoundingClientRect();
    shell.openExtensionsPanel({ x: rect.left, y: rect.bottom + 6 });
  };

  return (
    <div ref={stripRef} className="zan-ext-strip" role="toolbar" aria-label="Pinned extensions">
      {pinned.map((ext) => (
        <button
          key={ext.id}
          type="button"
          className="zan-ext-btn"
          title={extensionTitle(ext)}
          aria-label={extensionTitle(ext)}
          onClick={() => void shell.triggerExtension(ext.id)}
        >
          <span className="zan-ext-btn-face">
            <ExtensionIcon ext={ext} size={16} />
            <ExtensionBadge ext={ext} />
          </span>
        </button>
      ))}
      {pinned.length === 0 && (
        <button type="button" className="zan-ext-summary" onClick={openPanel} tabIndex={-1} aria-hidden="true">
          {shell.extensions.length === 1 ? "1 extension" : `${shell.extensions.length} extensions`}
        </button>
      )}
      <button
        type="button"
        className={`zan-ext-btn zan-ext-menu-btn${isOpen ? " is-active" : ""}`}
        title="Extensions"
        aria-label="Extensions"
        aria-haspopup="dialog"
        aria-expanded={isOpen}
        onClick={openPanel}
      >
        <span className="zan-ext-btn-face">
          <ShellIcon name="puzzle" size={15} />
        </span>
      </button>
    </div>
  );
}

export function ExtensionsPopover({
  shell,
  pos,
  onClose,
}: {
  shell: ZanShellStore;
  pos: { left: number; top: number };
  onClose: () => void;
}) {
  const list = shell.extensions;
  return (
    <>
      <div className="zan-overlay-backdrop" onMouseDown={onClose} />
      <div className="zan-glass-panel zan-popover-panel zan-ext-panel" style={pos} role="dialog" aria-label="Extensions">
        <div className="zan-glass-card">
          <div className="zan-ext-panel-header">
            <span className="zan-ext-panel-title">Extensions</span>
            <button type="button" className="zan-capsule-btn" aria-label="Close extensions" onClick={onClose}>
              <span className="zan-capsule-btn-face">
                <ShellIcon name="close" size={14} />
              </span>
            </button>
          </div>
          {list.length === 0 ? (
            <div className="zan-ext-empty">No extensions installed.</div>
          ) : (
            <div className="zan-ext-list" role="list">
              {list.map((ext) => (
                <div key={ext.id} className="zan-ext-row" role="listitem">
                  <button
                    type="button"
                    className="zan-ext-row-main"
                    title={ext.hasPopup ? `Open ${ext.name}` : `Run ${ext.name}`}
                    onClick={() => void shell.triggerExtension(ext.id)}
                  >
                    <ExtensionIcon ext={ext} size={18} />
                    <span className={`zan-ext-row-name${ext.enabled ? "" : " is-disabled"}`}>{ext.name}</span>
                    <ExtensionBadge ext={ext} inline />
                  </button>
                  <button
                    type="button"
                    className={`zan-capsule-btn zan-ext-pin${ext.pinned ? " is-pinned" : ""}`}
                    aria-label={ext.pinned ? `Unpin ${ext.name}` : `Pin ${ext.name}`}
                    aria-pressed={ext.pinned}
                    title={ext.pinned ? "Unpin from sidebar" : "Pin to sidebar"}
                    onClick={() => void shell.setExtensionPinned(ext.id, !ext.pinned)}
                  >
                    <span className="zan-capsule-btn-face">
                      <ShellIcon name="pin" size={14} filled={ext.pinned} />
                    </span>
                  </button>
                </div>
              ))}
            </div>
          )}
          <div className="zan-menu-sep" style={{ margin: 0 }} />
          <div className="zan-menu-list">
            <button type="button" className="zan-menu-item" onClick={() => void shell.openExtensionsPage()}>
              <ShellIcon name="settings" size={15} />
              <span className="zan-menu-item-label">Manage extensions</span>
            </button>
          </div>
        </div>
      </div>
    </>
  );
}
