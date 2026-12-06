export interface ZanCaptionInset {
  top: number;
  left: number;
}

export interface ZanSidebarState {
  collapsed: boolean;
  width: number;
  captionInset: ZanCaptionInset;
}

export interface ZanTab {
  id: number;
  index: number;
  title: string;
  url: string;
  pinned: boolean;
  active: boolean;
  loading: boolean;
  splitId: string | null;
}

export interface ZanSnapshot {
  revision: number;
  activeTabId: number;
  sidebar: ZanSidebarState;
  tabs: ZanTab[];
}

export interface ZanHostInfo {
  hostProtocol: number;
  chromiumVersion: string;
  shellDir: string;
  capabilities: string[];
}

export type ZanAllowedCommand =
  | "back"
  | "forward"
  | "reload"
  | "newTab"
  | "closeTab"
  | "toggleDevTools"
  | "openExtensions"
  | "openSettings"
  | "find";

export interface ZanAPI {
  readonly protocol: number;
  connect(): Promise<ZanHostInfo>;
  getSnapshot(): Promise<ZanSnapshot>;
  invoke<T = unknown>(method: string, params?: Record<string, unknown>): Promise<T>;
  on(event: "snapshot", listener: (snap: ZanSnapshot) => void): () => void;
  on(event: "*", listener: (ev: { type: string; payload: unknown }) => void): () => void;
  activateTab(id: number): Promise<boolean>;
  createTab(url?: string): Promise<boolean>;
  closeTab(id: number): Promise<boolean>;
  moveTab(id: number, toIndex: number): Promise<boolean>;
  setTabPinned(id: number, pinned: boolean): Promise<boolean>;
  toggleSplit(id: number): Promise<boolean>;
  navigate(url: string, id?: number): Promise<boolean>;
  executeCommand(command: ZanAllowedCommand): Promise<boolean>;
  setSidebarCollapsed(collapsed: boolean): Promise<boolean>;
  reloadShell(): Promise<boolean>;
}

declare global {
  interface Window {
    readonly zan: ZanAPI;
  }
}
