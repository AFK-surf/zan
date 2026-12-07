import type {
  BookmarkItem,
  HistoryItem,
  ShellTab,
  SpaceItem,
  ZanCmdKIntent,
  ZanCmdKScope,
} from "./types";
import { cleanTrackingUrl, isNavigableUrlLike, shellUrlParts } from "./theme";
import {
  DEFAULT_SHORTCUTS,
  formatShortcutBinding,
  GLOBAL_BROWSER_SHORTCUTS,
  type ZanShortcutMap,
} from "./shortcuts";

export type CommandRowKind =
  | "switchTab"
  | "switchSpace"
  | "bookmark"
  | "history"
  | "action"
  | "calc"
  | "navigateUrl"
  | "searchWeb";

export interface CommandPaletteRow {
  key: string;
  kind: CommandRowKind;
  id: string;
  title: string;
  detail: string;
  actionLabel: string;
  shortcut: string;
  iconName: string;
  url?: string;
  tabId?: number;
  spaceId?: string;
  spaceColor?: string;
  calcResult?: string;
}

export interface CommandActionContext {
  activeTab: ShellTab | null;
  spaces: SpaceItem[];
  activeSpaceId: string;
  tabs: ShellTab[];
  bookmarks: BookmarkItem[];
  history: HistoryItem[];
  closedCount: number;
  isMac: boolean;
  sidebarCollapsed: boolean;
  bookmarksBarVisible: boolean;
  dark: boolean;
  isNativeHost: boolean;
  /** Host advertises the "peek" capability (native ZanPeekWidget or MockZanBridge). */
  canPeek?: boolean;
  canTabMeta?: boolean;
  canPagePrimitives?: boolean;
  canBoosts?: boolean;
  canWindowControls?: boolean;
  canNativePages?: boolean;
  canSplitControls?: boolean;
  pwaInstallable?: boolean;
  canPipControls?: boolean;
  topToolbarVisible?: boolean;
  shortcuts?: ZanShortcutMap;
}

function mod(isMac: boolean, key: string): string {
  return isMac ? `⌘${key}` : `Ctrl+${key}`;
}

function altMod(isMac: boolean, key: string): string {
  return isMac ? `⌥⌘${key}` : `Alt+${key}`;
}

export function looksLikeUrl(trimmed: string): boolean {
  return isNavigableUrlLike(trimmed);
}

// Safe arithmetic expression evaluator (no eval/Function, CSP-compliant)
export function evaluateSafeCalc(input: string): string | null {
  const s = input.trim();
  if (!s || !/^[0-9+\-*/().\s%]+$/.test(s) || !/[+\-*/%]/.test(s) || !/\d/.test(s)) {
    return null;
  }
  const tokens: string[] = [];
  let i = 0;
  while (i < s.length) {
    const ch = s[i];
    if (/\s/.test(ch)) {
      i++;
      continue;
    }
    if (/[0-9.]/.test(ch)) {
      let num = "";
      while (i < s.length && /[0-9.]/.test(s[i])) {
        num += s[i++];
      }
      if ((num.match(/\./g) || []).length > 1) return null;
      tokens.push(num);
      continue;
    }
    tokens.push(ch);
    i++;
  }
  let pos = 0;
  const parseExpr = (): number => {
    let left = parseTerm();
    while (pos < tokens.length && (tokens[pos] === "+" || tokens[pos] === "-")) {
      const op = tokens[pos++];
      const right = parseTerm();
      left = op === "+" ? left + right : left - right;
    }
    return left;
  };
  const parseTerm = (): number => {
    let left = parseUnary();
    while (pos < tokens.length && (tokens[pos] === "*" || tokens[pos] === "/" || tokens[pos] === "%")) {
      const op = tokens[pos++];
      const right = parseUnary();
      if (op === "*") left *= right;
      else if (op === "/") left = right === 0 ? NaN : left / right;
      else left = right === 0 ? NaN : left % right;
    }
    return left;
  };
  const parseUnary = (): number => {
    if (tokens[pos] === "-") {
      pos++;
      return -parseUnary();
    }
    if (tokens[pos] === "+") {
      pos++;
      return parseUnary();
    }
    return parsePrimary();
  };
  const parsePrimary = (): number => {
    if (tokens[pos] === "(") {
      pos++;
      const val = parseExpr();
      if (tokens[pos] !== ")") return NaN;
      pos++;
      return val;
    }
    const tok = tokens[pos++];
    if (!tok) return NaN;
    return Number(tok);
  };
  const result = parseExpr();
  if (pos !== tokens.length || !Number.isFinite(result)) return null;
  return Number.isInteger(result) ? String(result) : String(Number(result.toFixed(6)));
}

interface ActionSpec {
  id: string;
  title: string;
  subtitle: string;
  shortcut: string;
  icon: string;
  keywords: string;
}

export function buildActionCatalog(ctx: CommandActionContext): ActionSpec[] {
  const { isMac, activeTab, spaces, activeSpaceId, tabs, closedCount, sidebarCollapsed, bookmarksBarVisible, dark, isNativeHost } = ctx;
  const canPeek = ctx.canPeek ?? !isNativeHost;
  const canTabMeta = ctx.canTabMeta ?? !isNativeHost;
  const canPagePrimitives = ctx.canPagePrimitives ?? !isNativeHost;
  const canBoosts = ctx.canBoosts ?? !isNativeHost;
  const canWindowControls = ctx.canWindowControls ?? false;
  const canNativePages = ctx.canNativePages ?? !isNativeHost;
  const canSplitControls = ctx.canSplitControls ?? !isNativeHost;
  const pwaInstallable = ctx.pwaInstallable ?? false;
  const canPipControls = ctx.canPipControls ?? false;
  const topToolbarVisible = ctx.topToolbarVisible ?? true;
  const sc = ctx.shortcuts ?? DEFAULT_SHORTCUTS;
  const activeSpace = spaces.find((s) => s.id === activeSpaceId);
  const spaceName = activeSpace?.name || "Space";
  const todayClearable = tabs.filter(
    (t) =>
      t.spaceId === activeSpaceId &&
      !t.pinned &&
      !t.favoriteId &&
      !t.folderId &&
      !t.active &&
      !t.playingAudio &&
      !t.inPip &&
      !t.splitId,
  ).length;

  const list: ActionSpec[] = [
    { id: "new_tab", title: "New tab", subtitle: `Open a blank tab in ${spaceName}`, shortcut: formatShortcutBinding(GLOBAL_BROWSER_SHORTCUTS.new_tab, isMac), icon: "plus", keywords: "new tab open blank" },
    { id: "toggle_split_view", title: activeTab?.splitId ? "Close split view" : "Open split view", subtitle: "Show two pages side by side", shortcut: formatShortcutBinding(sc.toggle_split, isMac), icon: "panel-right", keywords: "split view dual pane side by side" },
    ...(canSplitControls && activeTab?.splitId
      ? [
          { id: "swap_split_panes", title: "Swap split panes", subtitle: "Reverse left and right split view tabs", shortcut: "", icon: "arrow-right", keywords: "swap reverse split panes flip" },
          { id: "reset_split_ratio", title: "Reset split view 50/50", subtitle: "Restore equal split pane widths", shortcut: "", icon: "sliders", keywords: "reset equal split ratio 50" },
        ]
      : []),
    ...(pwaInstallable
      ? [
          { id: "install_pwa", title: "Install app (PWA)", subtitle: "Install this site as a standalone app", shortcut: "", icon: "download", keywords: "install pwa web app desktop" },
        ]
      : []),
    ...(canPipControls && activeTab && (activeTab.playingAudio || activeTab.inPip)
      ? [
          {
            id: "toggle_pip",
            title: activeTab.inPip ? "Exit Picture-in-Picture" : "Picture-in-Picture",
            subtitle: activeTab.inPip ? "Return floating video back to this tab" : "Pop out playing video into a floating window",
            shortcut: "",
            icon: "pip",
            keywords: "pip picture in picture video float mini player",
          },
        ]
      : []),
    ...(canPeek
      ? [
          { id: "toggle_peek", title: "Open Peek preview", subtitle: "Preview a link without leaving this page", shortcut: formatShortcutBinding(sc.toggle_peek, isMac), icon: "external-link", keywords: "peek preview floating modal" },
        ]
      : []),
    { id: "pin_tab", title: activeTab?.pinned ? "Unpin active tab" : "Pin active tab", subtitle: activeTab?.pinned ? "Move back to Today" : "Keep at top of sidebar", shortcut: formatShortcutBinding(sc.pin_tab, isMac), icon: "pin", keywords: "pin unpin tab" },
    { id: "favorite_tab", title: activeTab?.favoriteId ? "Remove from Favorites" : "Add to Favorites", subtitle: "Pin to top Favorites grid", shortcut: altMod(isMac, "D"), icon: "star", keywords: "favorite star top grid" },
    { id: "copy_url", title: "Copy clean URL", subtitle: activeTab ? shellUrlParts(cleanTrackingUrl(activeTab.url)).host : "", shortcut: formatShortcutBinding(sc.copy_url, isMac), icon: "copy", keywords: "copy clean url link utm" },
    { id: "space_theme", title: "Customize Space theme", subtitle: `Recolor or rename ${spaceName}`, shortcut: "", icon: "palette", keywords: "space theme color gradient grain rename" },
    { id: "new_space", title: "New Space", subtitle: "Create a new Space workspace", shortcut: "", icon: "layers", keywords: "new space workspace create" },
    { id: "new_folder", title: "New tab folder", subtitle: `Create folder in ${spaceName}`, shortcut: "", icon: "folder", keywords: "new folder group organize" },
    { id: "library", title: "Library", subtitle: "Media, Downloads, Spaces, Boosts and Archived Tabs", shortcut: "", icon: "layout-grid", keywords: "library downloads media boosts archived closed" },
    { id: "today_clear", title: "Sweep Today tabs", subtitle: todayClearable > 0 ? `Close ${todayClearable} inactive tabs in ${spaceName}` : `Close Today tabs in ${spaceName}`, shortcut: "", icon: "archive", keywords: "sweep clear archive today tabs" },
    ...(canBoosts
      ? [
          { id: "toggle_boosts", title: "Customize site style (Boost)", subtitle: "Change colors, fonts and CSS for this site", shortcut: formatShortcutBinding(sc.toggle_boosts, isMac), icon: "sparkles", keywords: "boost style theme font css customize" },
        ]
      : []),
    ...(canPagePrimitives
      ? [
          { id: "toggle_reader_mode", title: "Reader mode", subtitle: "Read this article without clutter", shortcut: altMod(isMac, "R"), icon: "file-text", keywords: "reader mode article reading" },
          { id: "capture_screenshot", title: "Capture screenshot", subtitle: "Save a PNG of the visible page", shortcut: "", icon: "camera", keywords: "capture screenshot png snap image" },
        ]
      : []),
    ...(canTabMeta
      ? [
          { id: "duplicate_tab", title: "Duplicate tab", subtitle: "Open a copy of the active tab", shortcut: "", icon: "plus", keywords: "duplicate clone copy tab" },
          { id: "discard_tab", title: "Sleep active tab", subtitle: "Unload tab from memory to save RAM", shortcut: "", icon: "moon", keywords: "sleep discard unload memory ram tab" },
        ]
      : []),
    ...(canWindowControls
      ? [
          { id: "toggle_top_toolbar", title: topToolbarVisible ? "Hide top toolbar" : "Show top toolbar", subtitle: "Toggle native top toolbar", shortcut: "", icon: "sliders", keywords: "toolbar top bar hide show chrome minimal" },
          { id: "open_little_arc", title: "Open in Little Arc", subtitle: "Open current page in a quick popup window", shortcut: "", icon: "external-link", keywords: "little arc popup quick window" },
          { id: "new_window", title: "New window", subtitle: "Open a new browser window", shortcut: mod(isMac, "N"), icon: "layers", keywords: "new window browser" },
        ]
      : []),
    { id: "toggle_bookmark", title: "Bookmark this page", subtitle: "Save or remove this page in Bookmarks", shortcut: formatShortcutBinding(sc.toggle_bookmark, isMac), icon: "bookmark", keywords: "bookmark star save" },
    ...(!isNativeHost
      ? [
          { id: "toggle_bookmarks_bar", title: bookmarksBarVisible ? "Hide bookmarks bar" : "Show bookmarks bar", subtitle: "Show or hide bookmarks strip", shortcut: formatShortcutBinding(sc.toggle_bookmarks_bar, isMac), icon: "bookmark", keywords: "bookmarks bar strip" },
        ]
      : []),
    { id: "reopen_tab", title: "Reopen closed tab", subtitle: closedCount > 0 ? `${closedCount} recently closed` : "Restore last closed tab", shortcut: formatShortcutBinding(sc.reopen_tab, isMac), icon: "undo", keywords: "reopen restore undo closed tab" },
    { id: "search_all_tabs", title: "Search all tabs", subtitle: "Find any open tab across Spaces", shortcut: formatShortcutBinding(GLOBAL_BROWSER_SHORTCUTS.search_tabs, isMac), icon: "search", keywords: "search all tabs switch find" },
    { id: "toggle_sidebar", title: sidebarCollapsed ? "Show sidebar" : "Hide sidebar", subtitle: "Show or hide the sidebar", shortcut: formatShortcutBinding(sc.toggle_sidebar, isMac), icon: "panel-left", keywords: "sidebar toggle hide show" },
    { id: "find", title: "Find in page", subtitle: "Search text on the current page", shortcut: mod(isMac, "F"), icon: "search", keywords: "find search text page" },
    { id: "toggle_devtools", title: "Developer tools", subtitle: "Elements, Console and Network", shortcut: isMac ? "⌥⌘I" : "Ctrl+Shift+I", icon: "terminal", keywords: "devtools inspector console network f12" },
    { id: "open_extensions", title: "Extensions", subtitle: "Manage Chrome extensions", shortcut: "", icon: "puzzle", keywords: "extensions addons plugins chrome" },
    ...(canNativePages
      ? [
          { id: "open_downloads", title: "Open Downloads", subtitle: "Manage downloads and security warnings", shortcut: isMac ? "⇧⌘J" : "Ctrl+J", icon: "download", keywords: "downloads files manager dangerous" },
          { id: "open_bookmarks", title: "Open Bookmarks Manager", subtitle: "Organize all bookmarks in Chromium", shortcut: isMac ? "⌥⌘B" : "Ctrl+Shift+O", icon: "bookmark", keywords: "bookmarks manager organize folders" },
          { id: "open_history", title: "Open Full History", subtitle: "Browse full Chromium browsing history", shortcut: isMac ? "⌘Y" : "Ctrl+H", icon: "clock", keywords: "history browsing recent pages" },
        ]
      : []),
    { id: "open_zan_settings", title: "Zan settings & shortcuts", subtitle: "Configure keyboard shortcuts & Zan preferences", shortcut: formatShortcutBinding(sc.open_settings, isMac), icon: "settings", keywords: "zan settings shortcuts keybindings preferences" },
    { id: "import_from_arc", title: "Import from Arc", subtitle: "Migrate Spaces, Favorites & Folders from Arc StorableSidebar.json", shortcut: "", icon: "layers", keywords: "arc import migrate spaces favorites folders sidebar json" },
    { id: "check_for_updates", title: "Refresh update status", subtitle: "Show Zan version & latest automatic update check", shortcut: "", icon: "download", keywords: "update upgrade version release check autoupdate status" },
    { id: "open_settings", title: "Chromium settings", subtitle: "Open chrome://settings browser preferences", shortcut: "", icon: "settings", keywords: "chromium browser settings preferences options" },
    { id: "toggle_dark_chrome", title: dark ? "Light appearance" : "Dark appearance", subtitle: "Switch light and dark appearance", shortcut: formatShortcutBinding(sc.toggle_appearance, isMac), icon: dark ? "sun" : "moon", keywords: "dark light mode theme appearance" },
    { id: "reload", title: "Reload page", subtitle: "Load this page again", shortcut: mod(isMac, "R"), icon: "refresh", keywords: "reload refresh page" },
    { id: "back", title: "Back", subtitle: "Previous page", shortcut: isMac ? "⌘[" : "Alt+Left", icon: "chevron-left", keywords: "back previous history" },
    { id: "forward", title: "Forward", subtitle: "Next page", shortcut: isMac ? "⌘]" : "Alt+Right", icon: "chevron-right", keywords: "forward next history" },
    { id: "close_tab", title: "Close tab", subtitle: "Close active tab", shortcut: mod(isMac, "W"), icon: "close", keywords: "close tab" },
    { id: "shortcuts", title: "Keyboard shortcuts", subtitle: "Show all keyboard shortcuts", shortcut: formatShortcutBinding(sc.show_shortcuts, isMac), icon: "command", keywords: "keyboard shortcuts hotkeys help" },
  ];

  if (isNativeHost) {
    list.push({
      id: "reload_shell",
      title: "Hot reload Zan shell",
      subtitle: "Reload chrome://zan-shell/ from disk",
      shortcut: "",
      icon: "zap",
      keywords: "hot reload shell refresh dev",
    });
  }
  return list;
}

export function buildCommandPaletteRows(
  intent: ZanCmdKIntent,
  scope: ZanCmdKScope,
  rawQuery: string,
  ctx: CommandActionContext,
  limit = 8,
): CommandPaletteRow[] {
  const trimmed = rawQuery.trim();
  const q = trimmed.toLowerCase();
  const rows: CommandPaletteRow[] = [];
  const openActionLabel = intent === "newTab" ? "Open in New Tab" : "Open";
  const searchActionLabel = intent === "newTab" ? "Search in New Tab" : "Search";

  const matches = (fields: string[]) => !q || fields.some((f) => f.toLowerCase().includes(q));

  // Scope: Tabs only (⇧⌘A / Search Tabs filter chip inside unified Cmd+K)
  if (scope === "tabs") {
    const tabMatches = ctx.tabs.filter((t) => {
      const sp = ctx.spaces.find((s) => s.id === t.spaceId)?.name || "";
      return matches([t.title, t.url, sp]);
    });
    // Put non-active tabs first so switching is one Enter away
    const ordered = [...tabMatches].sort((a, b) => Number(a.active) - Number(b.active));
    for (const t of ordered.slice(0, limit)) {
      const sp = ctx.spaces.find((s) => s.id === t.spaceId);
      rows.push({
        key: `tab:${t.id}`,
        kind: "switchTab",
        id: String(t.id),
        title: t.title || shellUrlParts(t.url).host || "New Tab",
        detail: sp ? sp.name : shellUrlParts(t.url).host,
        actionLabel: t.active ? "Current Tab" : "Switch to Tab",
        shortcut: "",
        iconName: "globe",
        url: t.url,
        tabId: t.id,
      });
    }
    return rows;
  }

  // Unified Cmd+K (serves ⌘K, ⌘L / Address Bar, and ⌘T / + New tab through one entry)

  // 1. Inline calculator (when query is an arithmetic expression)
  const calc = evaluateSafeCalc(trimmed);
  if (calc !== null) {
    rows.push({
      key: `calc:${trimmed}`,
      kind: "calc",
      id: "calc",
      title: `= ${calc}`,
      detail: trimmed,
      actionLabel: "Copy",
      shortcut: "",
      iconName: "sparkles",
      calcResult: calc,
    });
  }

  // 2. Direct URL row first whenever input looks like a navigable URL (works in ALL intents)
  const isUrlQuery = Boolean(trimmed && looksLikeUrl(trimmed));
  if (isUrlQuery) {
    rows.push({
      key: `url:${trimmed}`,
      kind: "navigateUrl",
      id: trimmed,
      title: trimmed,
      detail: intent === "newTab" ? "Open in new tab" : "",
      actionLabel: openActionLabel,
      shortcut: "",
      iconName: "globe",
      url: trimmed,
    });
  }

  // 2b. When opened via ⌘T / + New tab with an empty query, lead with "New tab" so Enter is 100% WYSIWYG
  if (intent === "newTab" && !trimmed) {
    const newTabAction = buildActionCatalog(ctx).find((a) => a.id === "new_tab");
    if (newTabAction) {
      rows.push({
        key: `act:${newTabAction.id}`,
        kind: "action",
        id: newTabAction.id,
        title: newTabAction.title,
        detail: newTabAction.subtitle,
        actionLabel: "",
        shortcut: newTabAction.shortcut,
        iconName: newTabAction.icon,
      });
    }
  }

  // 3. Matching Open Tabs (never suggest "Switch to Tab" for the already-active tab when editing its URL)
  const tabMatches = ctx.tabs.filter((t) => {
    if (ctx.activeTab && t.id === ctx.activeTab.id) return false;
    const sp = ctx.spaces.find((s) => s.id === t.spaceId)?.name || "";
    return matches([t.title, t.url, sp]);
  });
  const maxTabs = q ? 3 : 2;
  for (const t of tabMatches.slice(0, maxTabs)) {
    const sp = ctx.spaces.find((s) => s.id === t.spaceId);
    rows.push({
      key: `tab:${t.id}`,
      kind: "switchTab",
      id: String(t.id),
      title: t.title || shellUrlParts(t.url).host || "New Tab",
      detail: sp ? sp.name : shellUrlParts(t.url).host,
      actionLabel: "Switch to Tab",
      shortcut: "",
      iconName: "globe",
      url: t.url,
      tabId: t.id,
    });
  }

  // 4. Matching Actions / Commands (unified across ⌘K, ⌘L, and ⌘T)
  const actions = buildActionCatalog(ctx);
  const matchingActions = actions.filter(
    (a) => matches([a.title, a.subtitle, a.keywords]) && !rows.some((r) => r.kind === "action" && r.id === a.id),
  );
  const maxActions = isUrlQuery ? 0 : q ? 4 : intent === "command" ? 4 : 3;
  for (const a of matchingActions.slice(0, maxActions)) {
    if (rows.length >= limit - (trimmed && !isUrlQuery ? 1 : 0)) break;
    rows.push({
      key: `act:${a.id}`,
      kind: "action",
      id: a.id,
      title: a.title,
      detail: a.subtitle,
      actionLabel: "",
      shortcut: a.shortcut,
      iconName: a.icon,
    });
  }

  // 5. Matching Spaces (unified across all intents)
  if (!isUrlQuery) {
    for (const sp of ctx.spaces) {
      if (rows.length >= limit - (trimmed ? 1 : 0)) break;
      if (sp.id === ctx.activeSpaceId && !q) continue;
      if (!matches([sp.name, "space"])) continue;
      rows.push({
        key: `space:${sp.id}`,
        kind: "switchSpace",
        id: sp.id,
        title: sp.name,
        detail: sp.id === ctx.activeSpaceId ? "Active Space" : "Switch Space",
        actionLabel: "Switch",
        shortcut: "",
        iconName: "layers",
        spaceId: sp.id,
        spaceColor: sp.theme.points[0]?.hex || "#007AFF",
      });
    }
  }

  // 6. Matching Bookmarks & History (unified across all intents — ⌘K, ⌘L, ⌘T all find bookmarks & history)
  for (const bm of ctx.bookmarks) {
    if (rows.length >= limit - (trimmed && !isUrlQuery ? 1 : 0)) break;
    if (!matches([bm.title, bm.url, bm.folder])) continue;
    if (rows.some((r) => r.url === bm.url)) continue;
    rows.push({
      key: `bm:${bm.id}`,
      kind: "bookmark",
      id: bm.id,
      title: bm.title,
      detail: shellUrlParts(bm.url).host,
      actionLabel: openActionLabel,
      shortcut: "",
      iconName: "bookmark",
      url: bm.url,
    });
  }
  for (const h of ctx.history) {
    if (rows.length >= limit - (trimmed && !isUrlQuery ? 1 : 0)) break;
    if (!matches([h.title, h.url, h.host])) continue;
    if (rows.some((r) => r.url === h.url)) continue;
    rows.push({
      key: `hist:${h.url}`,
      kind: "history",
      id: h.url,
      title: h.title,
      detail: h.host,
      actionLabel: openActionLabel,
      shortcut: "",
      iconName: "clock",
      url: h.url,
    });
  }

  // 7. Web Search fallback when query is non-empty and not a URL
  if (trimmed && !isUrlQuery) {
    rows.push({
      key: `search:${trimmed}`,
      kind: "searchWeb",
      id: trimmed,
      title: `Search Google for "${trimmed}"`,
      detail: intent === "newTab" ? "Open in new tab" : "",
      actionLabel: searchActionLabel,
      shortcut: "",
      iconName: "search",
      url: trimmed,
    });
  }

  return rows.slice(0, limit);
}
