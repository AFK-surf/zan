import type {
  ZanAPI,
  ZanAllowedCommand,
  ZanHostInfo,
  ZanOverlayRequest,
  ZanPeekState,
  ZanProfileInfo,
  ZanSnapshot,
  ZanTab,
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

function createMockZanBridge(): ZanBridge {
  let revision = 1;
  let nextTabId = 400;
  let nextProfileSeq = 2;
  let collapsed = false;
  let width = 240;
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
      sidebar: {
        collapsed,
        width,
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

  const api: ZanBridge = {
    isNativeHost: false,
    protocol: 1,
    async connect(): Promise<ZanHostInfo> {
      return {
        hostProtocol: 1,
        chromiumVersion: "159.0.8154.59",
        shellDir: "preview-mock",
        windowId: mockWindowId,
        capabilities: ["tabs", "split", "pin", "navigate", "commands", "sidebar", "reload", "profiles", "peek"],
      };
    },
    async getSnapshot(): Promise<ZanSnapshot> {
      return getSnapshotNow();
    },
    async invoke<T = unknown>(): Promise<T> {
      return true as T;
    },
    on(
      event: "snapshot" | "overlay" | "*",
      listener:
        | ((snap: ZanSnapshot) => void)
        | ((req: ZanOverlayRequest | null) => void)
        | ((ev: { type: string; payload: unknown }) => void),
    ): () => void {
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
      let partner = target.id === active.id ? tabs.find((t) => t.id !== active.id) : target;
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
      const sid = `split-${Date.now()}`;
      const partnerId = partner.id;
      setActiveTabs(
        tabs.map((t) => ({
          ...t,
          splitId: t.id === active.id || t.id === partnerId ? sid : null,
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
  };

  return api;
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
      event: "snapshot" | "overlay" | "*",
      listener:
        | ((snap: ZanSnapshot) => void)
        | ((req: ZanOverlayRequest | null) => void)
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
  };
}

export function getZanBridge(): ZanBridge {
  if (typeof window !== "undefined" && window.zan && typeof window.zan.connect === "function") {
    return wrapNativeZanBridge(window.zan);
  }
  return createMockZanBridge();
}
