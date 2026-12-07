export type ZanShortcutId =
  | "toggle_sidebar"
  | "reopen_tab"
  | "toggle_split"
  | "copy_url"
  | "toggle_bookmark"
  | "pin_tab"
  | "toggle_appearance"
  | "toggle_boosts"
  | "toggle_bookmarks_bar"
  | "toggle_peek"
  | "open_settings"
  | "show_shortcuts";

export type ZanGlobalShortcutId =
  | "command_palette"
  | "focus_location"
  | "new_tab"
  | "search_tabs";

export interface ZanShortcutBinding {
  /** Lowercase key name (e.g. "s", "\\", "d", ","), or "" when disabled. */
  key: string;
  shift?: boolean;
  alt?: boolean;
}

export type ZanShortcutMap = Record<ZanShortcutId, ZanShortcutBinding>;

export interface ZanShortcutMeta {
  id: ZanShortcutId;
  label: string;
  description: string;
}

export interface ZanGlobalShortcutMeta {
  id: ZanGlobalShortcutId;
  label: string;
  description: string;
  binding: ZanShortcutBinding;
}

/**
 * Browser-wide accelerators intercepted natively by Chromium (`zan_hooks.cc` /
 * `BrowserCommandController` / `ZanShellView::PreHandleKeyboardEvent`).
 * Shown as read-only in Zan Settings and reserved from sidebar rebinding.
 */
export const ZAN_GLOBAL_SHORTCUT_CATALOG: readonly ZanGlobalShortcutMeta[] = [
  {
    id: "command_palette",
    label: "Command Bar",
    description: "Open commands, tabs, bookmarks & history",
    binding: { key: "k", shift: false, alt: false },
  },
  {
    id: "focus_location",
    label: "Edit URL",
    description: "Focus address bar",
    binding: { key: "l", shift: false, alt: false },
  },
  {
    id: "new_tab",
    label: "New tab",
    description: "Open a new tab",
    binding: { key: "t", shift: false, alt: false },
  },
  {
    id: "search_tabs",
    label: "Search all tabs",
    description: "Filter open tabs across Spaces",
    binding: { key: "a", shift: true, alt: false },
  },
];

export const GLOBAL_BROWSER_SHORTCUTS: Record<ZanGlobalShortcutId, ZanShortcutBinding> = {
  command_palette: { key: "k", shift: false, alt: false },
  focus_location: { key: "l", shift: false, alt: false },
  new_tab: { key: "t", shift: false, alt: false },
  search_tabs: { key: "a", shift: true, alt: false },
};

/**
 * Sidebar-scoped shortcuts handled by the Zan Shell UI.
 * Every entry here is configurable, disableable, and conflict-checked.
 */
export const ZAN_SHORTCUT_CATALOG: readonly ZanShortcutMeta[] = [
  { id: "toggle_sidebar", label: "Toggle sidebar", description: "Collapse or expand sidebar (rebind to yield Save Page)" },
  { id: "reopen_tab", label: "Reopen closed tab", description: "Restore last closed tab or window" },
  { id: "toggle_split", label: "Toggle split view", description: "Pair or unpair split panes" },
  { id: "copy_url", label: "Copy clean URL", description: "Copy URL without tracking params" },
  { id: "toggle_bookmark", label: "Bookmark page", description: "Save or remove current page bookmark" },
  { id: "pin_tab", label: "Pin / unpin tab", description: "Pin or unpin active tab" },
  { id: "toggle_appearance", label: "Light / dark appearance", description: "Switch Zan light and dark chrome" },
  { id: "toggle_boosts", label: "Site Boosts", description: "Customize colors, fonts & CSS for this site" },
  { id: "toggle_bookmarks_bar", label: "Bookmarks bar", description: "Show or hide bookmarks strip (preview)" },
  { id: "toggle_peek", label: "Peek preview", description: "Open or close floating Peek modal" },
  { id: "open_settings", label: "Zan settings", description: "Open Zan settings when sidebar is focused" },
  { id: "show_shortcuts", label: "Shortcuts cheatsheet", description: "Show quick keyboard shortcuts reference" },
];

export const DEFAULT_SHORTCUTS: ZanShortcutMap = {
  toggle_sidebar: { key: "s", shift: false, alt: false },
  reopen_tab: { key: "t", shift: true, alt: false },
  toggle_split: { key: "\\", shift: true, alt: false },
  copy_url: { key: "c", shift: true, alt: false },
  toggle_bookmark: { key: "d", shift: false, alt: false },
  pin_tab: { key: "d", shift: true, alt: false },
  toggle_appearance: { key: "l", shift: true, alt: false },
  toggle_boosts: { key: "e", shift: true, alt: false },
  toggle_bookmarks_bar: { key: "b", shift: true, alt: false },
  toggle_peek: { key: "p", shift: true, alt: false },
  open_settings: { key: ",", shift: false, alt: false },
  show_shortcuts: { key: "/", shift: false, alt: false },
};

const CODE_TO_BASE_KEY: Record<string, string> = {
  Backslash: "\\",
  Slash: "/",
  Comma: ",",
  Period: ".",
  BracketLeft: "[",
  BracketRight: "]",
  Minus: "-",
  Equal: "=",
  Semicolon: ";",
  Quote: "'",
  Backquote: "`",
};

const BASE_SYMBOL_RE = /^[0-9\\/,.\[\]\-=;'`]$/;

/**
 * Resolves the logical key for a keyboard event while respecting non-QWERTY
 * layouts (Dvorak, AZERTY, Colemak):
 * - Prefer `ev.key` when it is an ASCII letter, digit, or unshifted punctuation.
 * - Fall back to physical `ev.code` only when Shift/Alt transformed `ev.key`
 *   (e.g. macOS Shift+\ -> "|", Option+S -> "ß", or non-Latin IME layouts).
 */
function normalizeEventKey(ev: Pick<KeyboardEvent, "key" | "code">): string {
  const raw = ev.key || "";
  if (/^[a-zA-Z]$/.test(raw)) {
    return raw.toLowerCase();
  }
  if (BASE_SYMBOL_RE.test(raw)) {
    return raw;
  }
  if (ev.code && CODE_TO_BASE_KEY[ev.code]) {
    return CODE_TO_BASE_KEY[ev.code];
  }
  if (ev.code && /^Key[A-Z]$/.test(ev.code)) {
    return ev.code.slice(3).toLowerCase();
  }
  if (ev.code && /^Digit[0-9]$/.test(ev.code)) {
    return ev.code.slice(5);
  }
  return raw.toLowerCase();
}

export function shortcutChordKey(binding: ZanShortcutBinding | undefined): string {
  if (!binding || !binding.key) return "";
  return `${binding.alt ? "A+" : ""}${binding.shift ? "S+" : ""}${binding.key.toLowerCase()}`;
}

const RESERVED_CHORD_LABELS: Record<string, string> = {
  // Global Chromium-managed accelerators
  k: "Command Bar (browser-managed)",
  l: "Edit URL (browser-managed)",
  t: "New tab (browser-managed)",
  "S+a": "Search all tabs (browser-managed)",
  // Standard OS / text editing / browser navigation shortcuts
  c: "Copy",
  v: "Paste",
  x: "Cut",
  a: "Select all",
  z: "Undo",
  "S+z": "Redo",
  w: "Close tab",
  q: "Quit",
  r: "Reload",
  f: "Find in page",
  p: "Print",
  h: "Hide window",
  m: "Minimize window",
  n: "New window",
  "1": "Switch to tab 1",
  "2": "Switch to tab 2",
  "3": "Switch to tab 3",
  "4": "Switch to tab 4",
  "5": "Switch to tab 5",
  "6": "Switch to tab 6",
  "7": "Switch to tab 7",
  "8": "Switch to tab 8",
  "9": "Switch to last tab",
};

export function getReservedShortcutReason(
  candidate: ZanShortcutBinding | undefined,
  isMac: boolean,
): string | null {
  const chord = shortcutChordKey(candidate);
  if (!chord) return null;
  const label = RESERVED_CHORD_LABELS[chord];
  if (!label) return null;
  return `${formatShortcutBinding(candidate, isMac)} is reserved for ${label}.`;
}

export function normalizeShortcutMap(raw?: Partial<Record<string, unknown>> | null): ZanShortcutMap {
  const out: ZanShortcutMap = {} as ZanShortcutMap;
  for (const item of ZAN_SHORTCUT_CATALOG) {
    const def = DEFAULT_SHORTCUTS[item.id];
    const candidate = raw && typeof raw === "object" ? raw[item.id] : undefined;
    if (
      candidate &&
      typeof candidate === "object" &&
      typeof (candidate as ZanShortcutBinding).key === "string"
    ) {
      const b = candidate as ZanShortcutBinding;
      const key = b.key.trim().toLowerCase();
      if (!key) {
        out[item.id] = { key: "", shift: false, alt: false };
      } else {
        const next: ZanShortcutBinding = {
          key: key.slice(0, 12),
          shift: Boolean(b.shift),
          alt: Boolean(b.alt),
        };
        out[item.id] = RESERVED_CHORD_LABELS[shortcutChordKey(next)] ? { ...def } : next;
      }
    } else {
      out[item.id] = { ...def };
    }
  }
  return out;
}

export function matchesShortcutEvent(
  ev: Pick<KeyboardEvent, "key" | "code" | "metaKey" | "ctrlKey" | "shiftKey" | "altKey">,
  binding: ZanShortcutBinding | undefined,
  isMac: boolean,
): boolean {
  if (!binding || !binding.key) return false;
  const primary = isMac ? ev.metaKey && !ev.ctrlKey : ev.ctrlKey && !ev.metaKey;
  if (!primary) return false;
  if (Boolean(ev.shiftKey) !== Boolean(binding.shift)) return false;
  if (Boolean(ev.altKey) !== Boolean(binding.alt)) return false;
  return normalizeEventKey(ev) === binding.key.toLowerCase();
}

const MODIFIER_ONLY_KEYS = new Set(["meta", "control", "shift", "alt", "os", "capslock", "dead", "process"]);

/**
 * Extracts a configurable shortcut binding from a keydown event during recording.
 * Requires the primary modifier (Cmd on macOS, Ctrl on Windows/Linux) and a non-modifier key.
 */
export function shortcutBindingFromKeyEvent(
  ev: Pick<KeyboardEvent, "key" | "code" | "metaKey" | "ctrlKey" | "shiftKey" | "altKey">,
  isMac: boolean,
): ZanShortcutBinding | null {
  const primary = isMac ? ev.metaKey && !ev.ctrlKey : ev.ctrlKey && !ev.metaKey;
  if (!primary) return null;
  const rawKey = (ev.key || "").toLowerCase();
  if (!rawKey || MODIFIER_ONLY_KEYS.has(rawKey) || rawKey === "escape") return null;
  const normalized = normalizeEventKey(ev);
  if (!normalized || normalized.length > 12) return null;
  return {
    key: normalized,
    shift: Boolean(ev.shiftKey),
    alt: Boolean(ev.altKey),
  };
}

export function findShortcutConflict(
  map: ZanShortcutMap,
  targetId: ZanShortcutId,
  candidate: ZanShortcutBinding,
): ZanShortcutId | null {
  const chord = shortcutChordKey(candidate);
  if (!chord) return null;
  for (const item of ZAN_SHORTCUT_CATALOG) {
    if (item.id === targetId) continue;
    if (shortcutChordKey(map[item.id]) === chord) return item.id;
  }
  return null;
}

export function formatShortcutBinding(binding: ZanShortcutBinding | undefined, isMac: boolean): string {
  if (!binding || !binding.key) return "";
  const displayKey = binding.key.length === 1 ? binding.key.toUpperCase() : binding.key;
  if (isMac) {
    return `${binding.alt ? "⌥" : ""}${binding.shift ? "⇧" : ""}⌘${displayKey}`;
  }
  const parts = ["Ctrl"];
  if (binding.alt) parts.push("Alt");
  if (binding.shift) parts.push("Shift");
  parts.push(displayKey);
  return parts.join("+");
}

/**
 * Splits a binding into individual keycap labels for rendering (e.g. macOS `["⇧", "⌘", "D"]`,
 * Windows/Linux `["Ctrl", "Shift", "D"]`). Returns `[]` for disabled bindings.
 */
export function shortcutKeycaps(binding: ZanShortcutBinding | undefined, isMac: boolean): string[] {
  if (!binding || !binding.key) return [];
  const displayKey = binding.key.length === 1 ? binding.key.toUpperCase() : binding.key;
  if (isMac) {
    return [...(binding.alt ? ["⌥"] : []), ...(binding.shift ? ["⇧"] : []), "⌘", displayKey];
  }
  return ["Ctrl", ...(binding.alt ? ["Alt"] : []), ...(binding.shift ? ["Shift"] : []), displayKey];
}
