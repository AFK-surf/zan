export interface ZanCaptionInset {
  top: number;
  left: number;
}

export interface ZanSidebarState {
  collapsed: boolean;
  width: number;
  expandOnHover?: boolean;
  captionInset: ZanCaptionInset;
}

export type ZanAutoPipMode = "ask" | "allow" | "block";

export interface ZanWindowState {
  id: string;
  topToolbarVisible: boolean;
  incognito?: boolean;
  guest?: boolean;
  pwaInstallable?: boolean;
  autoPipMode?: ZanAutoPipMode;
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
  canGoBack?: boolean;
  canGoForward?: boolean;
  audible?: boolean;
  muted?: boolean;
  inPip?: boolean;
  favIconUrl?: string;
  zoomPercent?: number;
  discarded?: boolean;
  blockedPopupCount?: number;
}

export interface ZanProfileInfo {
  id: string;
  name: string;
  active: boolean;
  isDefault: boolean;
  isOffTheRecord?: boolean;
  isIncognito?: boolean;
  isGuest?: boolean;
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
  window?: ZanWindowState;
  sidebar: ZanSidebarState;
  tabs: ZanTab[];
  peek?: ZanPeekState;
}

/**
 * A Chrome extension toolbar action (advertised via connect().capabilities.includes("extensions")).
 * Backed by Chromium M159 ToolbarActionsModel + extensions::ExtensionAction for the active tab.
 */
export interface ZanExtensionAction {
  /** Extension id (32 chars a-p). */
  id: string;
  name: string;
  /** PNG data URL of the action icon at 2x, without the native badge overlay. */
  iconDataUrl?: string;
  /** Badge text for the active tab (chrome.action.setBadgeText or DNR match count). */
  badgeText?: string;
  /** Badge background as #RRGGBB; absent means the shell's default badge color. */
  badgeColor?: string;
  /** Pinned to the toolbar (shared with Chromium's native pin state). */
  pinned: boolean;
  /** Whether the action is enabled on the active tab. */
  enabled: boolean;
  /** Whether triggering opens a popup (otherwise it fires action.onClicked). */
  hasPopup: boolean;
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
  | "restoreTab"
  | "toggleDevTools"
  | "openExtensions"
  | "openSettings"
  | "openDownloads"
  | "openBookmarks"
  | "openHistory"
  | "find";

export type ZanCmdKIntent = "command" | "navigate" | "newTab";
export type ZanCmdKScope = "all" | "tabs";
export type ZanSettingsTab = "general" | "shortcuts";

export type ZanOverlayRequest =
  | {
      kind: "cmdk";
      intent: ZanCmdKIntent;
      scope?: ZanCmdKScope;
      initialQuery?: string;
      targetWindowId?: string;
    }
  | {
      kind: "cmdk";
      intent: "settings";
      scope?: ZanSettingsTab;
      initialQuery?: string;
      targetWindowId?: string;
    };

export type ZanShortcutAction =
  | "focus_location"
  | "command_palette"
  | "new_tab"
  | "search_tabs"
  | "toggle_sidebar";

export interface ZanShortcutEvent {
  action: ZanShortcutAction;
}

export interface ZanHistoryEntry {
  url: string;
  title: string;
  visitCount: number;
  lastVisitMs: number;
}

export interface ZanBookmarkEntry {
  id: string;
  title: string;
  url: string;
  folder: string;
  dateAddedMs: number;
}

export interface ZanToggleBookmarkResult {
  bookmarked: boolean;
  id?: string;
}

export interface ZanDownloadEntry {
  id: number;
  url: string;
  filename: string;
  path: string;
  state: "in_progress" | "complete" | "cancelled" | "interrupted" | "unknown";
  receivedBytes: number;
  totalBytes: number;
  paused: boolean;
  canResume?: boolean;
  isDangerous?: boolean;
  isInsecure?: boolean;
  dangerType?: string;
  canOpen: boolean;
  startTimeMs: number;
}

export interface ZanBlockedPopup {
  id: number;
  url: string;
}

export interface ZanNavHistoryEntry {
  index: number;
  title: string;
  url: string;
}

export interface ZanNavHistoryResult {
  currentIndex: number;
  entries: ZanNavHistoryEntry[];
}

export interface ZanClosedTabEntry {
  sessionId: number;
  url: string;
  title: string;
  timestampMs: number;
}

export interface ZanReadableTextResult {
  title: string;
  url: string;
  byline: string;
  excerpt: string;
  text: string;
  wordCount: number;
}

export interface ZanCaptureResult {
  path: string;
  filename: string;
  width: number;
  height: number;
  sizeBytes: number;
}

export interface ZanSiteSecurityInfo {
  url: string;
  host: string;
  scheme: string;
  secure: boolean;
  securityLevel: "secure" | "warning" | "dangerous" | "internal" | "none";
  certSubject?: string;
  certIssuer?: string;
  validExpiryMs?: number;
}

export interface ZanWindowInfo {
  id: string;
  type: "normal" | "popup" | "app" | "app_popup" | "devtools" | "pip" | "other";
  current: boolean;
  focused: boolean;
  tabCount: number;
  activeTabTitle: string;
  profileId?: string;
}

export interface ZanAPI {
  readonly protocol: number;
  connect(): Promise<ZanHostInfo>;
  getSnapshot(): Promise<ZanSnapshot>;
  invoke<T = unknown>(method: string, params?: Record<string, unknown>): Promise<T>;
  on(event: "snapshot", listener: (snap: ZanSnapshot) => void): () => void;
  on(event: "overlay", listener: (req: ZanOverlayRequest | null) => void): () => void;
  /** Fired by hosts with the "extensions" capability whenever actions, pins, icons or badges change. */
  on(event: "extensions", listener: (actions: ZanExtensionAction[]) => void): () => void;
  on(event: "shortcut", listener: (ev: ZanShortcutEvent) => void): () => void;
  on(event: "downloads", listener: (list: ZanDownloadEntry[]) => void): () => void;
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
  setSidebarWidth?(width: number): Promise<number>;
  setSidebarExpandOnHover?(enabled: boolean): Promise<boolean>;
  swapSplitPanes?(id?: number): Promise<boolean>;
  setSplitRatio?(ratio: number, id?: number): Promise<number>;
  setDisabledGlobalShortcuts?(actions: string[]): Promise<boolean>;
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
  /**
   * Optional Chrome extension methods (advertised via connect().capabilities.includes("extensions")).
   * Hosts without the capability (e.g. engine v0.2.2) only support executeCommand("openExtensions").
   */
  listExtensions?(): Promise<ZanExtensionAction[]>;
  /** Runs the native action: opens the real MV3 popup anchored in the browser toolbar, or fires onClicked. */
  triggerExtensionAction?(id: string): Promise<boolean>;
  /** Persists the pin state through ToolbarActionsModel::SetActionVisibility. */
  setExtensionPinned?(id: string, pinned: boolean): Promise<boolean>;
  /** Opens chrome://extensions (IDC_MANAGE_EXTENSIONS). */
  openExtensionsPage?(): Promise<boolean>;
  setTabMuted?(id: number, muted: boolean): Promise<boolean>;
  setTabZoom?(id: number, percent: number): Promise<boolean>;
  duplicateTab?(id?: number): Promise<boolean>;
  discardTab?(id?: number): Promise<boolean>;
  queryHistory?(query?: string, limit?: number): Promise<ZanHistoryEntry[]>;
  listBookmarks?(): Promise<ZanBookmarkEntry[]>;
  toggleBookmark?(url: string, title?: string, folder?: string): Promise<ZanToggleBookmarkResult>;
  removeBookmark?(id: string): Promise<boolean>;
  listDownloads?(): Promise<ZanDownloadEntry[]>;
  openDownload?(id: number): Promise<boolean>;
  showDownloadInFolder?(id: number): Promise<boolean>;
  cancelDownload?(id: number): Promise<boolean>;
  pauseDownload?(id: number): Promise<boolean>;
  resumeDownload?(id: number): Promise<boolean>;
  listBlockedPopups?(tabId?: number): Promise<ZanBlockedPopup[]>;
  allowBlockedPopup?(popupId: number, tabId?: number): Promise<boolean>;
  listNavHistory?(tabId?: number): Promise<ZanNavHistoryResult>;
  goToNavIndex?(index: number, tabId?: number): Promise<boolean>;
  listRecentlyClosed?(limit?: number): Promise<ZanClosedTabEntry[]>;
  restoreClosedTab?(sessionId: number): Promise<boolean>;
  injectStyle?(tabId: number, css: string, key: string): Promise<boolean>;
  removeStyle?(tabId: number, key: string): Promise<boolean>;
  extractReadableText?(tabId?: number): Promise<ZanReadableTextResult>;
  captureVisibleTab?(tabId?: number): Promise<ZanCaptureResult>;
  setTopToolbarVisible?(visible: boolean): Promise<boolean>;
  setWindowThemeColor?(rgbHex: string): Promise<boolean>;
  getSiteSecurityInfo?(tabId?: number): Promise<ZanSiteSecurityInfo>;
  openPageInfo?(tabId?: number): Promise<boolean>;
  openLittleArc?(url?: string): Promise<string>;
  promoteWindowToMain?(sourceWindowId?: string): Promise<boolean>;
  newWindow?(profileId?: string): Promise<boolean>;
  listWindows?(): Promise<ZanWindowInfo[]>;
  moveTabToWindow?(tabId: number, targetWindowId: string): Promise<boolean>;
  detachTabToNewWindow?(tabId: number): Promise<string>;
  installPwa?(): Promise<boolean>;
  toggleTabPictureInPicture?(tabId?: number): Promise<boolean>;
  setAutoPipMode?(mode: ZanAutoPipMode): Promise<boolean>;
}

declare global {
  interface Window {
    readonly zan: ZanAPI;
  }
}
