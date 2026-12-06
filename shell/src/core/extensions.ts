import type { ZanAPI, ZanExtensionAction, ZanHostInfo } from "../../host-api";

export const EXTENSIONS_CAPABILITY = "extensions";

/** Strip slot: 32px button + 2px gap (see .zan-ext-strip / .zan-ext-btn). */
export const EXTENSION_STRIP_SLOT = 34;
/** Default sidebar 240px minus 8px+8px padding. */
export const DEFAULT_EXTENSION_STRIP_WIDTH = 224;

/**
 * How many pinned icons fit inline next to the always-visible Extensions (puzzle) button.
 * Overflowing pinned actions stay reachable in the Extensions popover.
 */
export function maxInlinePinnedExtensions(usableWidth: number): number {
  if (!Number.isFinite(usableWidth) || usableWidth <= 0) return 0;
  return Math.max(0, Math.floor((usableWidth - EXTENSION_STRIP_SLOT) / EXTENSION_STRIP_SLOT));
}

type ExtensionsBridge = Pick<
  ZanAPI,
  "executeCommand" | "listExtensions" | "triggerExtensionAction" | "setExtensionPinned" | "openExtensionsPage"
>;

/**
 * True only when the host advertises "extensions" AND exposes the methods. Older hosts
 * (engine v0.2.2) get no list at all: the shell never fabricates installed extensions.
 */
export function hostSupportsExtensions(info: ZanHostInfo | null, bridge: ExtensionsBridge): boolean {
  return (
    Boolean(info?.capabilities.includes(EXTENSIONS_CAPABILITY)) &&
    typeof bridge.listExtensions === "function" &&
    typeof bridge.triggerExtensionAction === "function" &&
    typeof bridge.setExtensionPinned === "function"
  );
}

const EXTENSION_ID_RE = /^[a-p]{32}$/;
const HEX_COLOR_RE = /^#[0-9a-fA-F]{6}$/;

/** Validates host payloads; malformed entries are dropped rather than rendered. */
export function normalizeExtensionList(raw: unknown): ZanExtensionAction[] {
  if (!Array.isArray(raw)) return [];
  const out: ZanExtensionAction[] = [];
  const seen = new Set<string>();
  for (const item of raw) {
    if (!item || typeof item !== "object") continue;
    const r = item as Record<string, unknown>;
    if (typeof r.id !== "string" || !EXTENSION_ID_RE.test(r.id) || seen.has(r.id)) continue;
    seen.add(r.id);
    const entry: ZanExtensionAction = {
      id: r.id,
      name: typeof r.name === "string" && r.name.trim() ? r.name : r.id,
      pinned: r.pinned === true,
      enabled: r.enabled !== false,
      hasPopup: r.hasPopup === true,
    };
    if (typeof r.iconDataUrl === "string" && r.iconDataUrl.startsWith("data:image/")) {
      entry.iconDataUrl = r.iconDataUrl;
    }
    if (typeof r.badgeText === "string" && r.badgeText.length > 0) entry.badgeText = r.badgeText;
    if (typeof r.badgeColor === "string" && HEX_COLOR_RE.test(r.badgeColor)) entry.badgeColor = r.badgeColor;
    out.push(entry);
  }
  return out;
}

/** Chrome draws at most 4 badge characters; match it so the pill never overflows the icon. */
export function extensionBadgeLabel(text: string | undefined): string {
  if (!text) return "";
  return Array.from(text).slice(0, 4).join("");
}

export function pinnedExtensions(list: ZanExtensionAction[]): ZanExtensionAction[] {
  return list.filter((e) => e.pinned);
}

export function extensionMonogram(name: string): string {
  const ch = Array.from(name.trim())[0] || "?";
  return ch.toUpperCase();
}

export async function loadExtensions(
  bridge: ExtensionsBridge,
  info: ZanHostInfo | null,
): Promise<ZanExtensionAction[]> {
  if (!hostSupportsExtensions(info, bridge) || !bridge.listExtensions) return [];
  return normalizeExtensionList(await bridge.listExtensions());
}

/** Optimistic local pin update; the host's "extensions" event reconciles the real order. */
export function applyPinned(list: ZanExtensionAction[], id: string, pinned: boolean): ZanExtensionAction[] {
  const next = list.map((e) => (e.id === id ? { ...e, pinned } : e));
  const target = next.find((e) => e.id === id);
  if (!target || !pinned) return next;
  // Newly pinned actions join the end of the pinned run, like Chromium's toolbar.
  const rest = next.filter((e) => e.id !== id);
  const lastPinned = rest.reduce((acc, e, i) => (e.pinned ? i : acc), -1);
  rest.splice(lastPinned + 1, 0, target);
  return rest;
}

/**
 * Opens chrome://extensions. Uses openExtensionsPage on capable hosts and falls back to the
 * long-standing executeCommand("openExtensions") (IDC_MANAGE_EXTENSIONS) on v0.2.2 hosts.
 */
export function openExtensionsManager(bridge: ExtensionsBridge, info: ZanHostInfo | null): Promise<boolean> {
  if (hostSupportsExtensions(info, bridge) && typeof bridge.openExtensionsPage === "function") {
    return bridge.openExtensionsPage();
  }
  return bridge.executeCommand("openExtensions");
}
