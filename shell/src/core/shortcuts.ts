export type ZanShortcutId =
  | "toggle_sidebar"
  | "command_palette"
  | "focus_location"
  | "new_tab"
  | "reopen_tab"
  | "search_tabs"
  | "toggle_split"
  | "copy_url"
  | "toggle_bookmark"
  | "pin_tab"
  | "toggle_appearance"
  | "open_settings";

export interface ZanShortcutBinding {
  /** Lowercase key name (e.g. "s", "\\", "k", ","), or "" when disabled. */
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

export const ZAN_SHORTCUT_CATALOG: readonly ZanShortcutMeta[] = [
  { id: "toggle_sidebar", label: "Toggle sidebar", description: "Show or hide the sidebar (rebind to yield Save Page)" },
  { id: "command_palette", label: "Command Bar", description: "Open commands, tabs, bookmarks & history" },
  { id: "focus_location", label: "Edit URL", description: "Focus address bar" },
  { id: "new_tab", label: "New tab", description: "Open a new tab" },
  { id: "reopen_tab", label: "Reopen closed tab", description: "Restore last closed tab or window" },
  { id: "search_tabs", label: "Search all tabs", description: "Filter open tabs across Spaces" },
  { id: "toggle_split", label: "Toggle split view", description: "Pair or unpair split panes" },
  { id: "copy_url", label: "Copy clean URL", description: "Copy URL without tracking params" },
  { id: "toggle_bookmark", label: "Bookmark page", description: "Save or remove current page bookmark" },
  { id: "pin_tab", label: "Pin / unpin tab", description: "Pin or unpin active tab" },
  { id: "toggle_appearance", label: "Light / dark appearance", description: "Toggle Zan light and dark chrome" },
  { id: "open_settings", label: "Zan settings", description: "Open Zan settings & shortcut preferences" },
];

export const DEFAULT_SHORTCUTS: ZanShortcutMap = {
  toggle_sidebar: { key: "s", shift: false, alt: false },
  command_palette: { key: "k", shift: false, alt: false },
  focus_location: { key: "l", shift: false, alt: false },
  new_tab: { key: "t", shift: false, alt: false },
  reopen_tab: { key: "t", shift: true, alt: false },
  search_tabs: { key: "a", shift: true, alt: false },
  toggle_split: { key: "\\", shift: true, alt: false },
  copy_url: { key: "c", shift: true, alt: false },
  toggle_bookmark: { key: "d", shift: false, alt: false },
  pin_tab: { key: "d", shift: true, alt: false },
  toggle_appearance: { key: "l", shift: true, alt: false },
  open_settings: { key: ",", shift: false, alt: false },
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

function normalizeEventKey(ev: Pick<KeyboardEvent, "key" | "code">): string {
  if (ev.code && CODE_TO_BASE_KEY[ev.code]) {
    return CODE_TO_BASE_KEY[ev.code];
  }
  if (ev.code && /^Key[A-Z]$/.test(ev.code)) {
    return ev.code.slice(3).toLowerCase();
  }
  if (ev.code && /^Digit[0-9]$/.test(ev.code)) {
    return ev.code.slice(5);
  }
  return (ev.key || "").toLowerCase();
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
      out[item.id] = key
        ? { key: key.slice(0, 12), shift: Boolean(b.shift), alt: Boolean(b.alt) }
        : { key: "", shift: false, alt: false };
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

export function shortcutChordKey(binding: ZanShortcutBinding | undefined): string {
  if (!binding || !binding.key) return "";
  return `${binding.alt ? "A+" : ""}${binding.shift ? "S+" : ""}${binding.key.toLowerCase()}`;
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
