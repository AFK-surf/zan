import type {
  ZanAllowedCommand,
  ZanAutoPipMode,
  ZanBlockedPopup,
  ZanCmdKIntent,
  ZanCmdKScope,
  ZanDownloadEntry,
  ZanExtensionAction,
  ZanHostInfo,
  ZanNavHistoryEntry,
  ZanNavHistoryResult,
  ZanOverlayRequest,
  ZanPeekState,
  ZanProfileInfo,
  ZanReadableTextResult,
  ZanSettingsTab,
  ZanSidebarState,
  ZanSiteSecurityInfo,
  ZanSnapshot,
  ZanTab,
  ZanWindowInfo,
} from "../../host-api";

export type {
  ZanAllowedCommand,
  ZanAutoPipMode,
  ZanBlockedPopup,
  ZanCmdKIntent,
  ZanCmdKScope,
  ZanDownloadEntry,
  ZanExtensionAction,
  ZanHostInfo,
  ZanNavHistoryEntry,
  ZanNavHistoryResult,
  ZanOverlayRequest,
  ZanPeekState,
  ZanProfileInfo,
  ZanReadableTextResult,
  ZanSettingsTab,
  ZanSidebarState,
  ZanSiteSecurityInfo,
  ZanSnapshot,
  ZanTab,
  ZanWindowInfo,
};

import type { AutoArchiveHours } from "./autoArchive";
import type { ZanGlobalShortcutId, ZanShortcutBinding, ZanShortcutId, ZanShortcutMap } from "./shortcuts";

export type { AutoArchiveHours, ZanGlobalShortcutId, ZanShortcutBinding, ZanShortcutId, ZanShortcutMap };

export type SpaceThemeMode = "auto" | "light" | "dark";

export interface SpaceThemePoint {
  x: number;
  y: number;
  hex: string;
}

export interface SpaceTheme {
  points: SpaceThemePoint[];
  mode: SpaceThemeMode;
  grain: number;
  intensity: number;
}

export interface SpaceThemePreset {
  key: string;
  label: string;
  theme: SpaceTheme;
}

export interface SpaceItem {
  id: string;
  name: string;
  theme: SpaceTheme;
  sourceArcId?: string;
}

export interface FolderItem {
  id: string;
  spaceId: string;
  name: string;
  color: string;
  collapsed: boolean;
  sourceArcId?: string;
}

export interface FavoriteItem {
  id: string;
  title: string;
  url: string;
  tabId?: number;
}

export interface SavedPinItem {
  id: string;
  title: string;
  url: string;
  spaceId: string;
  folderId: string;
}

export interface TabMeta {
  spaceId: string;
  folderId: string;
  favoriteId: string;
  playingAudio?: boolean;
  muted?: boolean;
  unloaded?: boolean;
  readerMode?: boolean;
}

export interface ShellTab extends ZanTab {
  spaceId: string;
  folderId: string;
  favoriteId: string;
  playingAudio: boolean;
  muted: boolean;
  inPip: boolean;
  unloaded: boolean;
  readerMode: boolean;
}

export interface SiteBoost {
  host: string;
  enabled: boolean;
  bgTint: string;
  textTint: string;
  fontFamily: "default" | "sans" | "serif" | "mono";
  fontScale: number;
  invertDark: boolean;
  zappedSelectors: string[];
  customCss: string;
}

export interface LibraryFile {
  id: string;
  nativeDownloadId?: number;
  canOpen?: boolean;
  paused?: boolean;
  canResume?: boolean;
  isDangerous?: boolean;
  dangerType?: string;
  filePath?: string;
  name: string;
  ext: string;
  sizeLabel: string;
  state: "completed" | "in_progress" | "failed" | "cancelled";
  stateLabel: string;
  progress: number;
  sourceHost: string;
  previewColor?: string;
}

export interface ArchivedTabItem {
  id: string;
  nativeSessionId?: number;
  title: string;
  url: string;
  spaceId: string;
  archivedAt: number;
  kind: "archived" | "closed";
}

export interface BookmarkItem {
  id: string;
  title: string;
  url: string;
  folder: string;
  createdAt: number;
}

export interface HistoryItem {
  url: string;
  title: string;
  host: string;
  visitCount: number;
  lastVisit: number;
}

export interface MiniPlayerState {
  visible: boolean;
  dismissed: boolean;
  tabId: number;
  title: string;
  domain: string;
  url: string;
  playing: boolean;
  muted: boolean;
  inPip: boolean;
  progress: number;
}

export type SidebarMode = "tabs" | "createSpace" | "library";
export type LibrarySection = "media" | "downloads" | "spaces" | "boosts" | "archived";
export type PageLayout = "single" | "split" | "peek";
export type PaneSurface = "web" | "reader" | "start";

export interface ToastState {
  id: number;
  kind: "success" | "info" | "warning" | "error";
  title: string;
  subtitle?: string;
  actionLabel?: string;
  onAction?: () => void;
}

export interface CaptureSheetState {
  open: boolean;
  filename: string;
  path: string;
  width: number;
  height: number;
  format: string;
  sizeLabel: string;
}

export interface ContextMenuAnchor {
  x: number;
  y: number;
  tabId?: number;
  favoriteId?: string;
  folderId?: string;
}

export type ActiveOverlay =
  | { kind: "none" }
  | { kind: "cmdk"; intent: ZanCmdKIntent; scope: ZanCmdKScope; initialQuery?: string; seq: number }
  | { kind: "spaceTheme"; spaceId: string }
  | { kind: "siteControls" }
  | { kind: "moreMenu" }
  | { kind: "tabContext"; anchor: ContextMenuAnchor }
  | { kind: "folderSettings"; folderId: string; anchor: { x: number; y: number } }
  | { kind: "boosts"; host: string }
  | { kind: "shortcuts" }
  | { kind: "settings"; initialTab?: ZanSettingsTab }
  | { kind: "extensions"; anchor: { x: number; y: number } }
  | { kind: "blockedPopups" }
  | { kind: "navHistory"; direction: "back" | "forward"; anchor: { x: number; y: number } };

export interface TabSpaceSlot {
  spaceId: string;
  folderId?: string;
}

export interface PersistedShellData {
  schemaVersion?: number;
  spaces: SpaceItem[];
  activeSpaceId: string;
  folders: FolderItem[];
  favorites: FavoriteItem[];
  savedPins?: SavedPinItem[];
  tabMetaByUrl: Record<string, Omit<TabMeta, "favoriteId">>;
  boosts: SiteBoost[];
  bookmarks: BookmarkItem[];
  history: HistoryItem[];
  archivedTabs: ArchivedTabItem[];
  downloads: LibraryFile[];
  bookmarksBarVisible: boolean;
  appearanceOverride: "system" | "light" | "dark";
  sidebarWidth: number;
  pageZoomByHost: Record<string, number>;
  shortcuts?: Partial<ZanShortcutMap>;
  disabledGlobalShortcuts?: ZanGlobalShortcutId[];
  autoArchiveHours?: AutoArchiveHours;
}
