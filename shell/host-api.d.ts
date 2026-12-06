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

export interface ZanProfileInfo {
  id: string;
  name: string;
  active: boolean;
  isDefault: boolean;
}

/**
 * Native Arc Peek state (present when connect().capabilities.includes("peek")).
 * The previewed page is a real Chromium WebContents in the current Profile,
 * shown in a floating card above BrowserView (not an <iframe>).
 */
export interface ZanPeekState {
  open: boolean;
  url: string;
  title: string;
  loading: boolean;
}

export interface ZanSnapshot {
  revision: number;
  activeTabId: number;
  profile?: ZanProfileInfo;
  sidebar: ZanSidebarState;
  tabs: ZanTab[];
  peek?: ZanPeekState;
}

export interface ZanHostInfo {
  hostProtocol: number;
  chromiumVersion: string;
  shellDir: string;
  capabilities: string[];
  /**
   * Host-authoritative ID of the Chromium browser window this surface belongs to
   * (shared by its sidebar and floating overlay). Used as `targetWindowId`.
   */
  windowId?: string;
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

export type ZanCmdKIntent = "command" | "navigate" | "newTab";
export type ZanCmdKScope = "all" | "tabs";

export interface ZanOverlayRequest {
  kind: "cmdk";
  intent: ZanCmdKIntent;
  scope?: ZanCmdKScope;
  initialQuery?: string;
  targetWindowId?: string;
}

export interface ZanAPI {
  readonly protocol: number;
  connect(): Promise<ZanHostInfo>;
  getSnapshot(): Promise<ZanSnapshot>;
  invoke<T = unknown>(method: string, params?: Record<string, unknown>): Promise<T>;
  on(event: "snapshot", listener: (snap: ZanSnapshot) => void): () => void;
  on(event: "overlay", listener: (req: ZanOverlayRequest | null) => void): () => void;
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
  /**
   * Optional window-level overlay host methods (advertised via connect().capabilities.includes("overlay")).
   * When present, the Chromium host opens a centered floating WebView (?surface=overlay) above BrowserView
   * instead of rendering Cmd+K inside the sidebar WebView bounds.
   */
  openOverlay?(req: ZanOverlayRequest): Promise<boolean>;
  closeOverlay?(): Promise<boolean>;
  /**
   * Optional native Arc Peek host methods (advertised via connect().capabilities.includes("peek")).
   * Only http:// and https:// URLs are accepted (rejects with "peek_url_not_allowed").
   */
  openPeek?(url: string): Promise<boolean>;
  /** Resolves whether a Peek was open. */
  closePeek?(): Promise<boolean>;
  /** Moves the Peek page (same WebContents and history) into a new active tab next to the current one. */
  promotePeekToTab?(): Promise<boolean>;
  /**
   * Moves the Peek page into a native M159 Split View next to the active tab.
   * Rejects with "active_tab_already_split" when the active tab is already in a split (Peek stays open).
   */
  openPeekInSplit?(): Promise<boolean>;
  /**
   * Optional multi-profile host methods (advertised via connect().capabilities.includes("profiles")).
   * Backed by Chromium ProfileManager + ProfileAttributesStorage for full Cookie/Storage/Extension isolation.
   */
  listProfiles?(): Promise<ZanProfileInfo[]>;
  createProfile?(name: string): Promise<ZanProfileInfo>;
  renameProfile?(id: string, name: string): Promise<boolean>;
  switchProfile?(id: string): Promise<boolean>;
}

declare global {
  interface Window {
    readonly zan: ZanAPI;
  }
}
