import type {
  ZanAPI,
  ZanAllowedCommand,
  ZanHostInfo,
  ZanOverlayRequest,
  ZanSnapshot,
  ZanTab,
} from "../../host-api";
import { resolveNavigationInput, shellUrlParts } from "./theme";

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

function createMockZanBridge(): ZanBridge {
  let revision = 1;
  let nextTabId = 200;
  let collapsed = false;
  let width = 240;
  let tabs: ZanTab[] = DEMO_TABS.map((t) => ({ ...t }));
  const listeners = new Set<(snap: ZanSnapshot) => void>();
  const overlayListeners = new Set<(req: ZanOverlayRequest | null) => void>();
  const anyListeners = new Set<(ev: { type: string; payload: unknown }) => void>();

  const getSnapshotNow = (): ZanSnapshot => {
    const active = tabs.find((t) => t.active) || tabs[0];
    return {
      revision,
      activeTabId: active ? active.id : -1,
      sidebar: {
        collapsed,
        width,
        captionInset: { top: 0, left: 80 },
      },
      tabs: tabs.map((t, idx) => ({ ...t, index: idx })),
    };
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
        capabilities: ["tabs", "split", "pin", "navigate", "commands", "sidebar", "reload"],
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
      if (!tabs.some((t) => t.id === id)) return false;
      tabs = tabs.map((t) => ({ ...t, active: t.id === id }));
      emit();
      return true;
    },
    async createTab(url?: string): Promise<boolean> {
      const resolved = url ? resolveNavigationInput(url) : "chrome://newtab/";
      const { host } = shellUrlParts(resolved);
      const id = nextTabId++;
      tabs = tabs.map((t) => ({ ...t, active: false }));
      tabs.push({
        id,
        index: tabs.length,
        title: resolved === "chrome://newtab/" ? "New Tab" : host || resolved,
        url: resolved,
        pinned: false,
        active: true,
        loading: false,
        splitId: null,
      });
      emit();
      return true;
    },
    async closeTab(id: number): Promise<boolean> {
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
      emit();
      return true;
    },
    async moveTab(id: number, toIndex: number): Promise<boolean> {
      const from = tabs.findIndex((t) => t.id === id);
      if (from < 0) return false;
      const clamped = Math.max(0, Math.min(tabs.length - 1, toIndex));
      const [item] = tabs.splice(from, 1);
      tabs.splice(clamped, 0, item);
      emit();
      return true;
    },
    async setTabPinned(id: number, pinned: boolean): Promise<boolean> {
      tabs = tabs.map((t) => (t.id === id ? { ...t, pinned } : t));
      emit();
      return true;
    },
    async toggleSplit(id: number): Promise<boolean> {
      const target = tabs.find((t) => t.id === id);
      if (!target) return false;
      if (target.splitId) {
        const sid = target.splitId;
        tabs = tabs.map((t) => (t.splitId === sid ? { ...t, splitId: null } : t));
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
      tabs = tabs.map((t) => ({
        ...t,
        splitId: t.id === active.id || t.id === partnerId ? sid : null,
      }));
      emit();
      return true;
    },
    async navigate(url: string, id?: number): Promise<boolean> {
      const resolved = resolveNavigationInput(url);
      const { host } = shellUrlParts(resolved);
      const targetId = id ?? tabs.find((t) => t.active)?.id;
      if (targetId === undefined) return false;
      tabs = tabs.map((t) =>
        t.id === targetId
          ? { ...t, url: resolved, title: host || resolved, loading: false }
          : t,
      );
      emit();
      return true;
    },
    async executeCommand(command: ZanAllowedCommand): Promise<boolean> {
      if (command === "newTab") return api.createTab();
      if (command === "closeTab") {
        const active = tabs.find((t) => t.active);
        return active ? api.closeTab(active.id) : false;
      }
      if (command === "reload") {
        const active = tabs.find((t) => t.active);
        if (active) {
          tabs = tabs.map((t) => (t.id === active.id ? { ...t, loading: true } : t));
          emit();
          setTimeout(() => {
            tabs = tabs.map((t) => (t.id === active.id ? { ...t, loading: false } : t));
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
  };
}

export function getZanBridge(): ZanBridge {
  if (typeof window !== "undefined" && window.zan && typeof window.zan.connect === "function") {
    return wrapNativeZanBridge(window.zan);
  }
  return createMockZanBridge();
}
