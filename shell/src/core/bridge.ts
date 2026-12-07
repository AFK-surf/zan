import type {
  ZanAPI,
  ZanAllowedCommand,
  ZanAutoPipMode,
  ZanBlockedPopup,
  ZanBookmarkEntry,
  ZanCaptureResult,
  ZanClosedTabEntry,
  ZanDownloadEntry,
  ZanExtensionAction,
  ZanHistoryEntry,
  ZanHostInfo,
  ZanNavHistoryResult,
  ZanOverlayRequest,
  ZanPeekState,
  ZanProfileInfo,
  ZanReadableTextResult,
  ZanShortcutEvent,
  ZanSiteSecurityInfo,
  ZanSnapshot,
  ZanTab,
  ZanToggleBookmarkResult,
  ZanWindowInfo,
} from "../../host-api";
import { isPeekableUrl } from "./peek";
import { resolveNavigationInput, shellUrlParts } from "./theme";

const CLOSED_PEEK: ZanPeekState = { open: false, url: "", title: "", loading: false };

export interface ZanBridge extends ZanAPI {
  readonly isNativeHost: boolean;
}

const DEMO_TABS: ZanTab[] = [
  {
    id: 101,
    index: 0,
    title: "GitHub — AFK-surf/zan",
    url: "https://github.com/AFK-surf/zan",
    pinned: true,
    active: false,
    loading: false,
    splitId: null,
  },
  {
    id: 102,
    index: 1,
    title: "Linear — Cycle 14",
    url: "https://linear.app",
    pinned: true,
    active: false,
    loading: false,
    splitId: null,
  },
  {
    id: 103,
    index: 2,
    title: "Designing for Reading",
    url: "https://notes.example.com/designing-for-reading",
    pinned: true,
    active: true,
    loading: false,
    splitId: null,
  },
  {
    id: 104,
    index: 3,
    title: "CSS Grid Layout Module Level 3",
    url: "https://drafts.csswg.org/css-grid-3/",
    pinned: true,
    active: false,
    loading: false,
    splitId: null,
  },
  {
    id: 105,
    index: 4,
    title: "Groove Salad — SomaFM",
    url: "https://soma.fm/groovesalad",
    pinned: false,
    active: false,
    loading: false,
    splitId: null,
  },
  {
    id: 106,
    index: 5,
    title: "WPT Dashboard: css",
    url: "https://wpt.fyi/results/css",
    pinned: false,
    active: false,
    loading: false,
    splitId: null,
  },
  {
    id: 107,
    index: 6,
    title: "Chromium M159 Release Notes",
    url: "https://chromium.googlesource.com/chromium/src",
    pinned: false,
    active: false,
    loading: false,
    splitId: null,
  },
];

const PERSONAL_DEMO_TABS: ZanTab[] = [
  {
    id: 301,
    index: 0,
    title: "Personal Calendar",
    url: "https://calendar.example.com",
    pinned: true,
    active: true,
    loading: false,
    splitId: null,
  },
  {
    id: 302,
    index: 1,
    title: "Weekend Reading List",
    url: "https://books.example.com/reading",
    pinned: false,
    active: false,
    loading: false,
    splitId: null,
  },
];

export interface MockZanBridgeOptions {
  /** Simulate an engine v0.2.2 host: no "profiles"/"extensions" capabilities and no extension methods. */
  legacyHost?: boolean;
  /** Preview-only stress fixture (?ext=many): 8 extensions, all pinned, to check strip overflow. */
  manyExtensions?: boolean;
}

function mockExtensionIcon(bg: string, glyph: string): string {
  const svg =
    `<svg xmlns="http://www.w3.org/2000/svg" width="32" height="32" viewBox="0 0 32 32">` +
    `<rect x="2" y="2" width="28" height="28" rx="8" fill="${bg}"/>` +
    `<path d="${glyph}" fill="none" stroke="#fff" stroke-width="2.6" stroke-linecap="round" stroke-linejoin="round"/>` +
    `</svg>`;
  return `data:image/svg+xml;base64,${btoa(svg)}`;
}

/** Demo extensions for standalone preview only; never shown when a native host is attached. */
export function createDemoExtensions(): ZanExtensionAction[] {
  return [
    {
      id: "cjpalhdlnbpafiamejdnhcphjbkeiagm",
      name: "Ad Shield",
      iconDataUrl: mockExtensionIcon("#D93025", "M16 7l7 3v5c0 5-3 8-7 10-4-2-7-5-7-10v-5z"),
      badgeText: "12",
      badgeColor: "#D93025",
      pinned: true,
      enabled: true,
      hasPopup: true,
    },
    {
      id: "aeblfdkhhhdcdjpifhhbdiojplfjncoa",
      name: "Vault Passwords",
      iconDataUrl: mockExtensionIcon("#1A73E8", "M11 15v-3a5 5 0 0110 0v3M10 15h12v8H10z"),
      pinned: true,
      enabled: true,
      hasPopup: true,
    },
    {
      id: "eimadpbcbfnmbkopoojfekhnkhdbieeh",
      name: "Night Reader",
      iconDataUrl: mockExtensionIcon("#3C4043", "M21 19a7 7 0 01-8-10 7 7 0 108 10z"),
      pinned: false,
      enabled: true,
      hasPopup: false,
    },
  ];
}

export type MockZanBridge = ZanBridge & { readonly triggeredExtensionIds: readonly string[] };

function createMockZanBridge(options: MockZanBridgeOptions = {}): MockZanBridge {
  let revision = 1;
  let nextTabId = 400;
  let nextProfileSeq = 2;
  let collapsed = false;
  let width = 240;
  let expandOnHover = true;
  let autoPipMode: ZanAutoPipMode = "ask";
  let splitRatio = 0.5;
  let disabledGlobalShortcuts: string[] = [];
  let activeProfileId = "Default";
  let peek: ZanPeekState = { ...CLOSED_PEEK };
  const mockWindowId = `mock-win-${Math.random().toString(36).slice(2, 8)}`;
  let profiles: ZanProfileInfo[] = [
    { id: "Default", name: "Work", active: true, isDefault: true },
    { id: "Profile 1", name: "Personal", active: false, isDefault: false },
  ];
  const tabsByProfile: Record<string, ZanTab[]> = {
    Default: DEMO_TABS.map((t) => ({ ...t })),
    "Profile 1": PERSONAL_DEMO_TABS.map((t) => ({ ...t })),
  };
  const getActiveTabs = (): ZanTab[] => {
    if (!tabsByProfile[activeProfileId]) {
      tabsByProfile[activeProfileId] = [
        {
          id: nextTabId++,
          index: 0,
          title: "New Tab",
          url: "chrome://newtab/",
          pinned: false,
          active: true,
          loading: false,
          splitId: null,
        },
      ];
    }
    return tabsByProfile[activeProfileId];
  };
  const setActiveTabs = (next: ZanTab[]) => {
    tabsByProfile[activeProfileId] = next;
  };
  let extensions: ZanExtensionAction[] = createDemoExtensions();
  if (options.manyExtensions) {
    const extra = ["Tab Notes", "Color Picker", "Translate Lens", "Page Ruler", "Cookie Jar"].map((name, i) => ({
      id: String.fromCharCode(97 + i).repeat(32),
      name,
      iconDataUrl: mockExtensionIcon(["#E37400", "#9334E6", "#12B5CB", "#188038", "#B06000"][i], "M10 16h12M16 10v12"),
      pinned: true,
      enabled: true,
      hasPopup: true,
    }));
    extensions = [...extensions.map((e) => ({ ...e, pinned: true })), ...extra];
  }
  const triggeredExtensionIds: string[] = [];
  const extensionListeners = new Set<(list: ZanExtensionAction[]) => void>();
  const shortcutListeners = new Set<(ev: ZanShortcutEvent) => void>();
  const downloadListeners = new Set<(list: ZanDownloadEntry[]) => void>();
  const listeners = new Set<(snap: ZanSnapshot) => void>();
  const overlayListeners = new Set<(req: ZanOverlayRequest | null) => void>();
  const anyListeners = new Set<(ev: { type: string; payload: unknown }) => void>();

  const getCurrentProfile = (): ZanProfileInfo => {
    const found = profiles.find((p) => p.id === activeProfileId) || profiles[0];
    return { ...found, active: true };
  };

  const getSnapshotNow = (): ZanSnapshot => {
    const tabs = getActiveTabs();
    const active = tabs.find((t) => t.active) || tabs[0];
    return {
      revision,
      activeTabId: active ? active.id : -1,
      profile: getCurrentProfile(),
      window: {
        id: mockWindowId,
        topToolbarVisible: false,
        pwaInstallable: false,
        autoPipMode,
      },
      sidebar: {
        collapsed,
        width,
        expandOnHover,
        captionInset: { top: 0, left: 80 },
      },
      tabs: tabs.map((t, idx) => ({ ...t, index: idx })),
      peek: { ...peek },
    };
  };

  // Inserts a promoted Peek page right after the active tab (mirrors ZanPeekWidget).
  const insertAfterActive = (url: string, title: string, activate: boolean): ZanTab => {
    const tabs = getActiveTabs();
    const activeIdx = Math.max(0, tabs.findIndex((t) => t.active));
    const created: ZanTab = {
      id: nextTabId++,
      index: activeIdx + 1,
      title,
      url,
      pinned: false,
      active: activate,
      loading: false,
      splitId: null,
    };
    const next = tabs.map((t) => (activate ? { ...t, active: false } : { ...t }));
    next.splice(activeIdx + 1, 0, created);
    setActiveTabs(next);
    return created;
  };

  const emit = () => {
    revision += 1;
    const snap = getSnapshotNow();
    for (const fn of listeners) fn(snap);
    for (const fn of anyListeners) fn({ type: "snapshot", payload: snap });
  };

  const extensionsSnapshot = (): ZanExtensionAction[] => {
    // Native order: pinned (in pin order) first, then the rest by name.
    const pinned = extensions.filter((e) => e.pinned);
    const rest = extensions
      .filter((e) => !e.pinned)
      .sort((a, b) => a.name.localeCompare(b.name));
    return [...pinned, ...rest].map((e) => ({ ...e }));
  };

  const emitExtensions = () => {
    const list = extensionsSnapshot();
    for (const fn of extensionListeners) fn(list);
    for (const fn of anyListeners) fn({ type: "extensions", payload: list });
  };

  const api: ZanBridge = {
    isNativeHost: false,
    protocol: 1,
    async connect(): Promise<ZanHostInfo> {
      return {
        hostProtocol: 1,
        chromiumVersion: "159.0.8154.59",
        shellDir: "preview-mock",
        windowId: mockWindowId,
        // Real engine v0.2.2 advertises exactly these 7 (no "profiles", no "extensions", no "peek").
        capabilities: options.legacyHost
          ? ["tabs", "split", "pin", "navigate", "commands", "sidebar", "reload"]
          : [
              "tabs",
              "split",
              "splitControls",
              "pin",
              "navigate",
              "commands",
              "sidebar",
              "sidebarControls",
              "reload",
              "profiles",
              "extensions",
              "peek",
              "nativePages",
              "globalShortcuts",
              "tabTearOff",
              "pwaInstall",
              "pipControls",
            ],
      };
    },
    async getSnapshot(): Promise<ZanSnapshot> {
      return getSnapshotNow();
    },
    async invoke<T = unknown>(): Promise<T> {
      return true as T;
    },
    on(
      event: "snapshot" | "overlay" | "extensions" | "shortcut" | "downloads" | "*",
      listener:
        | ((snap: ZanSnapshot) => void)
        | ((req: ZanOverlayRequest | null) => void)
        | ((list: ZanExtensionAction[]) => void)
        | ((ev: ZanShortcutEvent) => void)
        | ((list: ZanDownloadEntry[]) => void)
        | ((ev: { type: string; payload: unknown }) => void),
    ): () => void {
      if (event === "extensions") {
        const fn = listener as (list: ZanExtensionAction[]) => void;
        extensionListeners.add(fn);
        return () => extensionListeners.delete(fn);
      }
      if (event === "shortcut") {
        const fn = listener as (ev: ZanShortcutEvent) => void;
        shortcutListeners.add(fn);
        return () => shortcutListeners.delete(fn);
      }
      if (event === "downloads") {
        const fn = listener as (list: ZanDownloadEntry[]) => void;
        downloadListeners.add(fn);
        return () => downloadListeners.delete(fn);
      }
      if (event === "snapshot") {
        const fn = listener as (snap: ZanSnapshot) => void;
        listeners.add(fn);
        return () => listeners.delete(fn);
      }
      if (event === "overlay") {
        const fn = listener as (req: ZanOverlayRequest | null) => void;
        overlayListeners.add(fn);
        return () => overlayListeners.delete(fn);
      }
      const fn = listener as (ev: { type: string; payload: unknown }) => void;
      anyListeners.add(fn);
      return () => anyListeners.delete(fn);
    },
    async activateTab(id: number): Promise<boolean> {
      const tabs = getActiveTabs();
      if (!tabs.some((t) => t.id === id)) return false;
      setActiveTabs(tabs.map((t) => ({ ...t, active: t.id === id })));
      emit();
      return true;
    },
    async createTab(url?: string): Promise<boolean> {
      const resolved = url ? resolveNavigationInput(url) : "chrome://newtab/";
      const { host } = shellUrlParts(resolved);
      const id = nextTabId++;
      const next = getActiveTabs().map((t) => ({ ...t, active: false }));
      next.push({
        id,
        index: next.length,
        title: resolved === "chrome://newtab/" ? "New Tab" : host || resolved,
        url: resolved,
        pinned: false,
        active: true,
        loading: false,
        splitId: null,
      });
      setActiveTabs(next);
      emit();
      return true;
    },
    async closeTab(id: number): Promise<boolean> {
      let tabs = [...getActiveTabs()];
      const idx = tabs.findIndex((t) => t.id === id);
      if (idx < 0) return false;
      const wasActive = tabs[idx].active;
      const closingSplit = tabs[idx].splitId;
      tabs = tabs.filter((t) => t.id !== id);
      if (closingSplit) {
        tabs = tabs.map((t) => (t.splitId === closingSplit ? { ...t, splitId: null } : t));
      }
      if (tabs.length === 0) {
        tabs.push({
          id: nextTabId++,
          index: 0,
          title: "New Tab",
          url: "chrome://newtab/",
          pinned: false,
          active: true,
          loading: false,
          splitId: null,
        });
      } else if (wasActive) {
        const nextIdx = Math.min(idx, tabs.length - 1);
        tabs[nextIdx] = { ...tabs[nextIdx], active: true };
      }
      setActiveTabs(tabs);
      emit();
      return true;
    },
    async moveTab(id: number, toIndex: number): Promise<boolean> {
      const tabs = [...getActiveTabs()];
      const from = tabs.findIndex((t) => t.id === id);
      if (from < 0) return false;
      const clamped = Math.max(0, Math.min(tabs.length - 1, toIndex));
      const [item] = tabs.splice(from, 1);
      tabs.splice(clamped, 0, item);
      setActiveTabs(tabs);
      emit();
      return true;
    },
    async setTabPinned(id: number, pinned: boolean): Promise<boolean> {
      setActiveTabs(getActiveTabs().map((t) => (t.id === id ? { ...t, pinned } : t)));
      emit();
      return true;
    },
    async toggleSplit(id: number): Promise<boolean> {
      const tabs = [...getActiveTabs()];
      const target = tabs.find((t) => t.id === id);
      if (!target) return false;
      if (target.splitId) {
        const sid = target.splitId;
        setActiveTabs(tabs.map((t) => (t.splitId === sid ? { ...t, splitId: null } : t)));
        emit();
        return true;
      }
      const active = tabs.find((t) => t.active) || tabs[0];
      if (active.splitId) {
        throw new Error("active_tab_already_split");
      }
      let partner = target.id === active.id ? tabs.find((t) => t.id !== active.id && !t.splitId) : target;
      if (!partner) {
        const createdId = nextTabId++;
        partner = {
          id: createdId,
          index: tabs.length,
          title: "CSS Grid Layout Module Level 3",
          url: "https://drafts.csswg.org/css-grid-3/",
          pinned: false,
          active: false,
          loading: false,
          splitId: null,
        };
        tabs.push(partner);
      }
      if (partner.splitId) {
        throw new Error("cannot_split");
      }
      const sid = `split-${Date.now()}`;
      const partnerId = partner.id;
      setActiveTabs(
        tabs.map((t) => ({
          ...t,
          splitId: t.id === active.id || t.id === partnerId ? sid : t.splitId,
        })),
      );
      emit();
      return true;
    },
    async navigate(url: string, id?: number): Promise<boolean> {
      const resolved = resolveNavigationInput(url);
      const { host } = shellUrlParts(resolved);
      const tabs = getActiveTabs();
      const targetId = id ?? tabs.find((t) => t.active)?.id;
      if (targetId === undefined) return false;
      setActiveTabs(
        tabs.map((t) =>
          t.id === targetId
            ? { ...t, url: resolved, title: host || resolved, loading: false }
            : t,
        ),
      );
      emit();
      return true;
    },
    async executeCommand(command: ZanAllowedCommand): Promise<boolean> {
      if (command === "newTab") return api.createTab();
      if (command === "openExtensions") return api.createTab("chrome://extensions/");
      if (command === "openDownloads") return api.createTab("chrome://downloads/");
      if (command === "openBookmarks") return api.createTab("chrome://bookmarks/");
      if (command === "openHistory") return api.createTab("chrome://history/");
      if (command === "closeTab") {
        const active = getActiveTabs().find((t) => t.active);
        return active ? api.closeTab(active.id) : false;
      }
      if (command === "reload") {
        const active = getActiveTabs().find((t) => t.active);
        if (active) {
          setActiveTabs(getActiveTabs().map((t) => (t.id === active.id ? { ...t, loading: true } : t)));
          emit();
          setTimeout(() => {
            setActiveTabs(getActiveTabs().map((t) => (t.id === active.id ? { ...t, loading: false } : t)));
            emit();
          }, 450);
        }
        return true;
      }
      return true;
    },
    async setSidebarCollapsed(nextCollapsed: boolean): Promise<boolean> {
      collapsed = nextCollapsed;
      emit();
      return true;
    },
    async setSidebarWidth(nextWidth: number): Promise<number> {
      width = Math.max(180, Math.min(420, Math.round(nextWidth)));
      emit();
      return width;
    },
    async setSidebarExpandOnHover(enabled: boolean): Promise<boolean> {
      expandOnHover = Boolean(enabled);
      emit();
      return expandOnHover;
    },
    async swapSplitPanes(id?: number): Promise<boolean> {
      const tabs = getActiveTabs();
      const target = id !== undefined ? tabs.find((t) => t.id === id) : tabs.find((t) => t.active);
      if (!target?.splitId) return false;
      const indices = tabs
        .map((t, i) => (t.splitId === target.splitId ? i : -1))
        .filter((i) => i >= 0);
      if (indices.length < 2) return false;
      const next = [...tabs];
      const [a, b] = indices;
      [next[a], next[b]] = [next[b], next[a]];
      setActiveTabs(next);
      emit();
      return true;
    },
    async setSplitRatio(ratio: number): Promise<number> {
      splitRatio = Math.max(0.2, Math.min(0.8, ratio));
      return splitRatio;
    },
    async setDisabledGlobalShortcuts(actions: string[]): Promise<boolean> {
      disabledGlobalShortcuts = [...actions];
      void disabledGlobalShortcuts;
      return true;
    },
    async detachTabToNewWindow(tabId: number): Promise<string> {
      const tabs = getActiveTabs();
      if (tabs.length <= 1) return "";
      const target = tabs.find((t) => t.id === tabId);
      if (!target) return "";
      const removeIds = target.splitId
        ? new Set(tabs.filter((t) => t.splitId === target.splitId).map((t) => t.id))
        : new Set([target.id]);
      if (removeIds.size >= tabs.length) return "";
      const remaining = tabs.filter((t) => !removeIds.has(t.id));
      if (!remaining.some((t) => t.active) && remaining.length > 0) {
        remaining[0] = { ...remaining[0], active: true };
      }
      setActiveTabs(remaining);
      emit();
      return `mock-win-${Date.now()}`;
    },
    async installPwa(): Promise<boolean> {
      return true;
    },
    async toggleTabPictureInPicture(tabId?: number): Promise<boolean> {
      const tabs = getActiveTabs();
      const target = tabId !== undefined ? tabs.find((t) => t.id === tabId) : tabs.find((t) => t.active);
      if (!target) return false;
      const nextPip = !target.inPip;
      setActiveTabs(
        tabs.map((t) =>
          t.id === target.id ? { ...t, inPip: nextPip } : nextPip ? { ...t, inPip: false } : t,
        ),
      );
      emit();
      return true;
    },
    async setAutoPipMode(mode: ZanAutoPipMode): Promise<boolean> {
      if (mode !== "ask" && mode !== "allow" && mode !== "block") return false;
      autoPipMode = mode;
      emit();
      return true;
    },
    async reloadShell(): Promise<boolean> {
      if (typeof window !== "undefined") window.location.reload();
      return true;
    },
    async listProfiles(): Promise<ZanProfileInfo[]> {
      return profiles.map((p) => ({ ...p, active: p.id === activeProfileId }));
    },
    async createProfile(name: string): Promise<ZanProfileInfo> {
      const trimmed = name.trim() || `Profile ${nextProfileSeq}`;
      const id = `Profile ${nextProfileSeq++}`;
      const created: ZanProfileInfo = { id, name: trimmed, active: false, isDefault: false };
      profiles = [...profiles, created];
      tabsByProfile[id] = [
        {
          id: nextTabId++,
          index: 0,
          title: `${trimmed} — New Tab`,
          url: "chrome://newtab/",
          pinned: false,
          active: true,
          loading: false,
          splitId: null,
        },
      ];
      return created;
    },
    async renameProfile(id: string, name: string): Promise<boolean> {
      const trimmed = name.trim();
      if (!trimmed || !profiles.some((p) => p.id === id)) return false;
      profiles = profiles.map((p) => (p.id === id ? { ...p, name: trimmed } : p));
      emit();
      return true;
    },
    async openPeek(url: string): Promise<boolean> {
      if (!isPeekableUrl(url)) throw new Error("peek_url_not_allowed");
      const { host } = shellUrlParts(url);
      peek = { open: true, url, title: host || url, loading: false };
      emit();
      return true;
    },
    async closePeek(): Promise<boolean> {
      if (!peek.open) return false;
      peek = { ...CLOSED_PEEK };
      emit();
      return true;
    },
    async promotePeekToTab(): Promise<boolean> {
      if (!peek.open) throw new Error("peek_not_open");
      insertAfterActive(peek.url, peek.title, true);
      peek = { ...CLOSED_PEEK };
      emit();
      return true;
    },
    async openPeekInSplit(): Promise<boolean> {
      if (!peek.open) throw new Error("peek_not_open");
      const active = getActiveTabs().find((t) => t.active);
      if (!active) throw new Error("tab_not_found");
      if (active.splitId) throw new Error("active_tab_already_split");
      const created = insertAfterActive(peek.url, peek.title, false);
      const sid = `split-${Date.now()}-${created.id}`;
      setActiveTabs(
        getActiveTabs().map((t) => (t.id === active.id || t.id === created.id ? { ...t, splitId: sid } : t)),
      );
      peek = { ...CLOSED_PEEK };
      emit();
      return true;
    },
    async switchProfile(id: string): Promise<boolean> {
      if (!profiles.some((p) => p.id === id)) return false;
      activeProfileId = id;
      // Peek belongs to the window's Profile; switching Profiles discards it.
      peek = { ...CLOSED_PEEK };
      profiles = profiles.map((p) => ({ ...p, active: p.id === id }));
      emit();
      return true;
    },
    async listExtensions(): Promise<ZanExtensionAction[]> {
      return extensionsSnapshot();
    },
    async triggerExtensionAction(id: string): Promise<boolean> {
      const target = extensions.find((e) => e.id === id);
      if (!target) throw new Error("extension_not_found");
      triggeredExtensionIds.push(id);
      if (!target.hasPopup) {
        // Popup-less actions fire action.onClicked; the demo toggles its badge like a real toggle extension.
        extensions = extensions.map((e) =>
          e.id === id ? { ...e, badgeText: e.badgeText ? undefined : "ON", badgeColor: e.badgeText ? undefined : "#188038" } : e,
        );
        emitExtensions();
      }
      return true;
    },
    async setExtensionPinned(id: string, pinned: boolean): Promise<boolean> {
      const target = extensions.find((e) => e.id === id);
      if (!target) throw new Error("extension_not_found");
      if (target.pinned === pinned) return true;
      // Re-append so a newly pinned action lands at the end of the pinned run.
      extensions = [...extensions.filter((e) => e.id !== id), { ...target, pinned }];
      emitExtensions();
      return true;
    },
    async openExtensionsPage(): Promise<boolean> {
      return api.createTab("chrome://extensions/");
    },
  };

  if (options.legacyHost) {
    delete api.listExtensions;
    delete api.triggerExtensionAction;
    delete api.setExtensionPinned;
    delete api.openExtensionsPage;
  }

  return Object.assign(api, { triggeredExtensionIds });
}

export function wrapNativeZanBridge(raw: ZanAPI): ZanBridge {
  return {
    isNativeHost: true,
    get protocol() {
      return raw.protocol;
    },
    connect: () => raw.connect(),
    getSnapshot: () => raw.getSnapshot(),
    invoke: <T = unknown>(method: string, params?: Record<string, unknown>) => raw.invoke<T>(method, params),
    on: ((
      event: "snapshot" | "overlay" | "extensions" | "shortcut" | "downloads" | "*",
      listener:
        | ((snap: ZanSnapshot) => void)
        | ((req: ZanOverlayRequest | null) => void)
        | ((list: ZanExtensionAction[]) => void)
        | ((ev: ZanShortcutEvent) => void)
        | ((list: ZanDownloadEntry[]) => void)
        | ((ev: { type: string; payload: unknown }) => void),
    ) => raw.on(event as "*", listener as (ev: { type: string; payload: unknown }) => void)) as ZanAPI["on"],
    activateTab: (id: number) => raw.activateTab(id),
    createTab: (url?: string) => raw.createTab(url),
    closeTab: (id: number) => raw.closeTab(id),
    moveTab: (id: number, toIndex: number) => raw.moveTab(id, toIndex),
    setTabPinned: (id: number, pinned: boolean) => raw.setTabPinned(id, pinned),
    toggleSplit: (id: number) => raw.toggleSplit(id),
    navigate: (url: string, id?: number) => raw.navigate(url, id),
    executeCommand: (command: ZanAllowedCommand) => raw.executeCommand(command),
    setSidebarCollapsed: (collapsed: boolean) => raw.setSidebarCollapsed(collapsed),
    setSidebarWidth: (width: number) =>
      typeof raw.setSidebarWidth === "function"
        ? raw.setSidebarWidth(width)
        : raw.invoke<number>("setSidebarWidth", { width }),
    setSidebarExpandOnHover: (enabled: boolean) =>
      typeof raw.setSidebarExpandOnHover === "function"
        ? raw.setSidebarExpandOnHover(enabled)
        : raw.invoke<boolean>("setSidebarExpandOnHover", { enabled }),
    swapSplitPanes: (id?: number) =>
      typeof raw.swapSplitPanes === "function"
        ? raw.swapSplitPanes(id)
        : raw.invoke<boolean>("swapSplitPanes", id !== undefined ? { id } : {}),
    setSplitRatio: (ratio: number, id?: number) =>
      typeof raw.setSplitRatio === "function"
        ? raw.setSplitRatio(ratio, id)
        : raw.invoke<number>("setSplitRatio", id !== undefined ? { ratio, id } : { ratio }),
    setDisabledGlobalShortcuts: (actions: string[]) =>
      typeof raw.setDisabledGlobalShortcuts === "function"
        ? raw.setDisabledGlobalShortcuts(actions)
        : raw.invoke<boolean>("setDisabledGlobalShortcuts", { actions }),
    reloadShell: () => raw.reloadShell(),
    openOverlay: (req: ZanOverlayRequest) =>
      typeof raw.openOverlay === "function"
        ? raw.openOverlay(req)
        : raw.invoke<boolean>("openOverlay", req as unknown as Record<string, unknown>),
    closeOverlay: () =>
      typeof raw.closeOverlay === "function" ? raw.closeOverlay() : raw.invoke<boolean>("closeOverlay"),
    openPeek: (url: string) =>
      typeof raw.openPeek === "function" ? raw.openPeek(url) : raw.invoke<boolean>("openPeek", { url }),
    closePeek: () => (typeof raw.closePeek === "function" ? raw.closePeek() : raw.invoke<boolean>("closePeek")),
    promotePeekToTab: () =>
      typeof raw.promotePeekToTab === "function"
        ? raw.promotePeekToTab()
        : raw.invoke<boolean>("promotePeekToTab"),
    openPeekInSplit: () =>
      typeof raw.openPeekInSplit === "function"
        ? raw.openPeekInSplit()
        : raw.invoke<boolean>("openPeekInSplit"),
    listProfiles: () =>
      typeof raw.listProfiles === "function"
        ? raw.listProfiles()
        : raw.invoke<ZanProfileInfo[]>("listProfiles"),
    createProfile: (name: string) =>
      typeof raw.createProfile === "function"
        ? raw.createProfile(name)
        : raw.invoke<ZanProfileInfo>("createProfile", { name }),
    renameProfile: (id: string, name: string) =>
      typeof raw.renameProfile === "function"
        ? raw.renameProfile(id, name)
        : raw.invoke<boolean>("renameProfile", { id, name }),
    switchProfile: (id: string) =>
      typeof raw.switchProfile === "function"
        ? raw.switchProfile(id)
        : raw.invoke<boolean>("switchProfile", { id }),
    // Extension methods are only called after connect() advertises "extensions" (see core/extensions.ts).
    listExtensions: () =>
      typeof raw.listExtensions === "function"
        ? raw.listExtensions()
        : raw.invoke<ZanExtensionAction[]>("listExtensions"),
    triggerExtensionAction: (id: string) =>
      typeof raw.triggerExtensionAction === "function"
        ? raw.triggerExtensionAction(id)
        : raw.invoke<boolean>("triggerExtensionAction", { id }),
    setExtensionPinned: (id: string, pinned: boolean) =>
      typeof raw.setExtensionPinned === "function"
        ? raw.setExtensionPinned(id, pinned)
        : raw.invoke<boolean>("setExtensionPinned", { id, pinned }),
    openExtensionsPage: () =>
      typeof raw.openExtensionsPage === "function"
        ? raw.openExtensionsPage()
        : raw.invoke<boolean>("openExtensionsPage"),
    setTabMuted: (id: number, muted: boolean) =>
      typeof raw.setTabMuted === "function"
        ? raw.setTabMuted(id, muted)
        : raw.invoke<boolean>("setTabMuted", { id, muted }),
    setTabZoom: (id: number, percent: number) =>
      typeof raw.setTabZoom === "function"
        ? raw.setTabZoom(id, percent)
        : raw.invoke<boolean>("setTabZoom", { id, percent }),
    duplicateTab: (id?: number) =>
      typeof raw.duplicateTab === "function"
        ? raw.duplicateTab(id)
        : raw.invoke<boolean>("duplicateTab", id !== undefined ? { id } : {}),
    discardTab: (id?: number) =>
      typeof raw.discardTab === "function"
        ? raw.discardTab(id)
        : raw.invoke<boolean>("discardTab", id !== undefined ? { id } : {}),
    queryHistory: (query?: string, limit?: number) =>
      typeof raw.queryHistory === "function"
        ? raw.queryHistory(query, limit)
        : raw.invoke<ZanHistoryEntry[]>("queryHistory", { query: query ?? "", limit: limit ?? 50 }),
    listBookmarks: () =>
      typeof raw.listBookmarks === "function"
        ? raw.listBookmarks()
        : raw.invoke<ZanBookmarkEntry[]>("listBookmarks"),
    toggleBookmark: (url: string, title?: string, folder?: string) =>
      typeof raw.toggleBookmark === "function"
        ? raw.toggleBookmark(url, title, folder)
        : raw.invoke<ZanToggleBookmarkResult>("toggleBookmark", {
            url,
            title: title ?? "",
            folder: folder ?? "",
          }),
    removeBookmark: (id: string) =>
      typeof raw.removeBookmark === "function"
        ? raw.removeBookmark(id)
        : raw.invoke<boolean>("removeBookmark", { id }),
    listDownloads: () =>
      typeof raw.listDownloads === "function"
        ? raw.listDownloads()
        : raw.invoke<ZanDownloadEntry[]>("listDownloads"),
    openDownload: (id: number) =>
      typeof raw.openDownload === "function"
        ? raw.openDownload(id)
        : raw.invoke<boolean>("openDownload", { id }),
    showDownloadInFolder: (id: number) =>
      typeof raw.showDownloadInFolder === "function"
        ? raw.showDownloadInFolder(id)
        : raw.invoke<boolean>("showDownloadInFolder", { id }),
    cancelDownload: (id: number) =>
      typeof raw.cancelDownload === "function"
        ? raw.cancelDownload(id)
        : raw.invoke<boolean>("cancelDownload", { id }),
    pauseDownload: (id: number) =>
      typeof raw.pauseDownload === "function"
        ? raw.pauseDownload(id)
        : raw.invoke<boolean>("pauseDownload", { id }),
    resumeDownload: (id: number) =>
      typeof raw.resumeDownload === "function"
        ? raw.resumeDownload(id)
        : raw.invoke<boolean>("resumeDownload", { id }),
    listBlockedPopups: (tabId?: number) =>
      typeof raw.listBlockedPopups === "function"
        ? raw.listBlockedPopups(tabId)
        : raw.invoke<ZanBlockedPopup[]>("listBlockedPopups", tabId !== undefined ? { tabId } : {}),
    allowBlockedPopup: (popupId: number, tabId?: number) =>
      typeof raw.allowBlockedPopup === "function"
        ? raw.allowBlockedPopup(popupId, tabId)
        : raw.invoke<boolean>("allowBlockedPopup", tabId !== undefined ? { popupId, tabId } : { popupId }),
    listNavHistory: (tabId?: number) =>
      typeof raw.listNavHistory === "function"
        ? raw.listNavHistory(tabId)
        : raw.invoke<ZanNavHistoryResult>("listNavHistory", tabId !== undefined ? { tabId } : {}),
    goToNavIndex: (index: number, tabId?: number) =>
      typeof raw.goToNavIndex === "function"
        ? raw.goToNavIndex(index, tabId)
        : raw.invoke<boolean>("goToNavIndex", tabId !== undefined ? { index, tabId } : { index }),
    listRecentlyClosed: (limit?: number) =>
      typeof raw.listRecentlyClosed === "function"
        ? raw.listRecentlyClosed(limit)
        : raw.invoke<ZanClosedTabEntry[]>("listRecentlyClosed", { limit: limit ?? 25 }),
    restoreClosedTab: (sessionId: number) =>
      typeof raw.restoreClosedTab === "function"
        ? raw.restoreClosedTab(sessionId)
        : raw.invoke<boolean>("restoreClosedTab", { sessionId }),
    injectStyle: (tabId: number, css: string, key: string) =>
      typeof raw.injectStyle === "function"
        ? raw.injectStyle(tabId, css, key)
        : raw.invoke<boolean>("injectStyle", { tabId, css, key }),
    removeStyle: (tabId: number, key: string) =>
      typeof raw.removeStyle === "function"
        ? raw.removeStyle(tabId, key)
        : raw.invoke<boolean>("removeStyle", { tabId, key }),
    extractReadableText: (tabId?: number) =>
      typeof raw.extractReadableText === "function"
        ? raw.extractReadableText(tabId)
        : raw.invoke<ZanReadableTextResult>("extractReadableText", tabId !== undefined ? { tabId } : {}),
    captureVisibleTab: (tabId?: number) =>
      typeof raw.captureVisibleTab === "function"
        ? raw.captureVisibleTab(tabId)
        : raw.invoke<ZanCaptureResult>("captureVisibleTab", tabId !== undefined ? { tabId } : {}),
    setTopToolbarVisible: (visible: boolean) =>
      typeof raw.setTopToolbarVisible === "function"
        ? raw.setTopToolbarVisible(visible)
        : raw.invoke<boolean>("setTopToolbarVisible", { visible }),
    setWindowThemeColor: (rgbHex: string) =>
      typeof raw.setWindowThemeColor === "function"
        ? raw.setWindowThemeColor(rgbHex)
        : raw.invoke<boolean>("setWindowThemeColor", { rgbHex }),
    getSiteSecurityInfo: (tabId?: number) =>
      typeof raw.getSiteSecurityInfo === "function"
        ? raw.getSiteSecurityInfo(tabId)
        : raw.invoke<ZanSiteSecurityInfo>("getSiteSecurityInfo", tabId !== undefined ? { tabId } : {}),
    openPageInfo: (tabId?: number) =>
      typeof raw.openPageInfo === "function"
        ? raw.openPageInfo(tabId)
        : raw.invoke<boolean>("openPageInfo", tabId !== undefined ? { tabId } : {}),
    openLittleArc: (url?: string) =>
      typeof raw.openLittleArc === "function"
        ? raw.openLittleArc(url)
        : raw.invoke<string>("openLittleArc", url ? { url } : {}),
    promoteWindowToMain: (sourceWindowId?: string) =>
      typeof raw.promoteWindowToMain === "function"
        ? raw.promoteWindowToMain(sourceWindowId)
        : raw.invoke<boolean>("promoteWindowToMain", sourceWindowId ? { sourceWindowId } : {}),
    newWindow: (profileId?: string) =>
      typeof raw.newWindow === "function"
        ? raw.newWindow(profileId)
        : raw.invoke<boolean>("newWindow", profileId ? { profileId } : {}),
    listWindows: () =>
      typeof raw.listWindows === "function"
        ? raw.listWindows()
        : raw.invoke<ZanWindowInfo[]>("listWindows"),
    moveTabToWindow: (tabId: number, targetWindowId: string) =>
      typeof raw.moveTabToWindow === "function"
        ? raw.moveTabToWindow(tabId, targetWindowId)
        : raw.invoke<boolean>("moveTabToWindow", { tabId, targetWindowId }),
    detachTabToNewWindow: (tabId: number) =>
      typeof raw.detachTabToNewWindow === "function"
        ? raw.detachTabToNewWindow(tabId)
        : raw.invoke<string>("detachTabToNewWindow", { tabId }),
    installPwa: () =>
      typeof raw.installPwa === "function"
        ? raw.installPwa()
        : raw.invoke<boolean>("installPwa"),
    toggleTabPictureInPicture: (tabId?: number) =>
      typeof raw.toggleTabPictureInPicture === "function"
        ? raw.toggleTabPictureInPicture(tabId)
        : raw.invoke<boolean>("toggleTabPictureInPicture", tabId !== undefined ? { tabId } : {}),
    setAutoPipMode: (mode: ZanAutoPipMode) =>
      typeof raw.setAutoPipMode === "function"
        ? raw.setAutoPipMode(mode)
        : raw.invoke<boolean>("setAutoPipMode", { mode }),
  };
}

export function getZanBridge(): ZanBridge {
  if (typeof window !== "undefined" && window.zan && typeof window.zan.connect === "function") {
    return wrapNativeZanBridge(window.zan);
  }
  // Standalone preview: ?host=v0.2.2 previews the legacy host contract (no "extensions" capability).
  const legacyHost =
    typeof window !== "undefined" && new URLSearchParams(window.location.search).get("host") === "v0.2.2";
  const manyExtensions =
    typeof window !== "undefined" && new URLSearchParams(window.location.search).get("ext") === "many";
  return createMockZanBridge({ legacyHost, manyExtensions });
}

export { createMockZanBridge };
