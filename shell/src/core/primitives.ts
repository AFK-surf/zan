import type {
  ZanBookmarkEntry,
  ZanClosedTabEntry,
  ZanDownloadEntry,
  ZanHostInfo,
  ZanHistoryEntry,
} from "../../host-api";
import type { ZanBridge } from "./bridge";
import { shellUrlParts } from "./theme";
import type { ArchivedTabItem, BookmarkItem, HistoryItem, LibraryFile, SiteBoost } from "./types";

export const BOOST_STYLE_KEY = "zan-boost";
export const READER_STYLE_KEY = "zan-reader";

export const NATIVE_READER_CSS = `
html, body {
  background: #f9f8f4 !important;
  color: #1c1c1e !important;
}
article, main, [role="main"] {
  max-width: 68ch !important;
  margin: 0 auto !important;
  padding: 28px 24px 64px !important;
  font-family: Charter, Georgia, "Times New Roman", serif !important;
  font-size: 19px !important;
  line-height: 1.72 !important;
}
nav, aside, footer, [role="banner"], [role="navigation"], [role="complementary"] {
  display: none !important;
}
`.trim();

export function exactWebHostname(rawUrl: string): string {
  try {
    const parsed = new URL(rawUrl);
    if (parsed.protocol !== "http:" && parsed.protocol !== "https:") return "";
    return parsed.hostname.toLowerCase();
  } catch {
    return "";
  }
}

export function isDirectOpenableBookmarkUrl(rawUrl: string): boolean {
  try {
    const parsed = new URL(rawUrl);
    return parsed.protocol === "http:" || parsed.protocol === "https:";
  } catch {
    return false;
  }
}

export async function openDirectSavedUrl(
  rawUrl: string,
  openFn: (url: string) => Promise<boolean>,
): Promise<{ opened: boolean; reason?: "unsupported_scheme" | "host_rejected" | "host_error" }> {
  if (!isDirectOpenableBookmarkUrl(rawUrl)) {
    return { opened: false, reason: "unsupported_scheme" };
  }
  try {
    const ok = await openFn(rawUrl);
    return ok ? { opened: true } : { opened: false, reason: "host_rejected" };
  } catch {
    return { opened: false, reason: "host_error" };
  }
}

export function hostSupportsTabMeta(info: ZanHostInfo | null): boolean {
  return Boolean(info?.capabilities.includes("tabMeta"));
}

export function hostSupportsBrowserData(info: ZanHostInfo | null, bridge: ZanBridge): boolean {
  return Boolean(
    info?.capabilities.includes("browserData") &&
      typeof bridge.queryHistory === "function" &&
      typeof bridge.listBookmarks === "function" &&
      typeof bridge.listDownloads === "function",
  );
}

export function hostSupportsPagePrimitives(info: ZanHostInfo | null, bridge: ZanBridge): boolean {
  return Boolean(
    info?.capabilities.includes("pagePrimitives") &&
      typeof bridge.injectStyle === "function" &&
      typeof bridge.captureVisibleTab === "function",
  );
}

export function hostSupportsScopedBoost(info: ZanHostInfo | null, bridge: ZanBridge): boolean {
  return Boolean(
    info?.capabilities.includes("scopedStyle") &&
      typeof bridge.injectStyle === "function" &&
      typeof bridge.removeStyle === "function",
  );
}

export function hostSupportsWindowControls(info: ZanHostInfo | null, bridge: ZanBridge): boolean {
  return Boolean(
    info?.capabilities.includes("windowControls") &&
      typeof bridge.setTopToolbarVisible === "function" &&
      typeof bridge.getSiteSecurityInfo === "function",
  );
}

export function hostSupportsDownloadControls(info: ZanHostInfo | null, bridge: ZanBridge): boolean {
  return Boolean(
    info?.capabilities.includes("downloadControls") &&
      typeof bridge.pauseDownload === "function" &&
      typeof bridge.resumeDownload === "function",
  );
}

export function hostSupportsPopupBlocker(info: ZanHostInfo | null, bridge: ZanBridge): boolean {
  return Boolean(
    info?.capabilities.includes("popupBlocker") &&
      typeof bridge.listBlockedPopups === "function" &&
      typeof bridge.allowBlockedPopup === "function",
  );
}

export function hostSupportsNavHistory(info: ZanHostInfo | null, bridge: ZanBridge): boolean {
  return Boolean(
    info?.capabilities.includes("navHistory") &&
      typeof bridge.listNavHistory === "function" &&
      typeof bridge.goToNavIndex === "function",
  );
}

export function hostSupportsNativePages(info: ZanHostInfo | null): boolean {
  return Boolean(info?.capabilities.includes("nativePages"));
}

export function formatByteSize(bytes: number): string {
  if (!Number.isFinite(bytes) || bytes <= 0) return "0 B";
  const units = ["B", "KB", "MB", "GB"];
  let val = bytes;
  let idx = 0;
  while (val >= 1024 && idx < units.length - 1) {
    val /= 1024;
    idx += 1;
  }
  return idx === 0 ? `${Math.round(val)} B` : `${val.toFixed(val >= 10 ? 1 : 2)} ${units[idx]}`;
}

export function mapDownloadEntryToLibraryFile(entry: ZanDownloadEntry): LibraryFile {
  const filename = entry.filename || entry.path.split(/[\\/]/).pop() || "download";
  const dot = filename.lastIndexOf(".");
  const ext = dot > 0 && dot < filename.length - 1 ? filename.slice(dot + 1).toUpperCase() : "FILE";
  const total = Math.max(0, entry.totalBytes || 0);
  const received = Math.max(0, entry.receivedBytes || 0);
  const progress = total > 0 ? Math.min(1, received / total) : entry.state === "complete" ? 1 : 0;
  const state: LibraryFile["state"] =
    entry.state === "complete"
      ? "completed"
      : entry.state === "in_progress"
        ? "in_progress"
        : entry.state === "cancelled"
          ? "cancelled"
          : "failed";
  const isDangerous = Boolean(entry.isDangerous || entry.isInsecure);
  const stateLabel = isDangerous
    ? "Blocked · Review in Downloads"
    : state === "in_progress"
      ? entry.paused
        ? "Paused"
        : total > 0
          ? `${Math.round(progress * 100)}% · ${formatByteSize(received)} / ${formatByteSize(total)}`
          : `Downloading · ${formatByteSize(received)}`
      : state === "completed"
        ? formatByteSize(total || received)
        : state === "cancelled"
          ? "Cancelled"
          : "Interrupted";

  return {
    id: `dl-${entry.id}`,
    nativeDownloadId: entry.id,
    canOpen: Boolean(entry.canOpen) && !isDangerous,
    paused: Boolean(entry.paused),
    canResume: Boolean(entry.canResume),
    isDangerous,
    dangerType: entry.dangerType,
    filePath: entry.path,
    name: filename,
    ext,
    sizeLabel: formatByteSize(total || received),
    state,
    stateLabel,
    progress,
    sourceHost: shellUrlParts(entry.url).host || "local",
  };
}

export function mapNativeBookmark(entry: ZanBookmarkEntry): BookmarkItem {
  return {
    id: entry.id,
    title: entry.title || shellUrlParts(entry.url).host || entry.url,
    url: entry.url,
    folder: entry.folder || "Bookmarks",
    createdAt: entry.dateAddedMs || Date.now(),
  };
}

export function mapNativeHistory(entry: ZanHistoryEntry): HistoryItem {
  return {
    url: entry.url,
    title: entry.title || shellUrlParts(entry.url).host || entry.url,
    host: shellUrlParts(entry.url).host,
    visitCount: entry.visitCount || 1,
    lastVisit: entry.lastVisitMs || Date.now(),
  };
}

export function mapNativeClosedTab(entry: ZanClosedTabEntry, spaceId: string): ArchivedTabItem {
  return {
    id: `native-closed-${entry.sessionId}`,
    nativeSessionId: entry.sessionId,
    title: entry.title || shellUrlParts(entry.url).host || "Untitled",
    url: entry.url,
    spaceId,
    archivedAt: entry.timestampMs || Date.now(),
    kind: "closed",
  };
}

const FONT_STACK: Record<SiteBoost["fontFamily"], string> = {
  default: "",
  sans: '-apple-system, BlinkMacSystemFont, "SF Pro Text", "Segoe UI", system-ui, sans-serif',
  serif: 'Charter, Georgia, "Times New Roman", serif',
  mono: '"SF Mono", ui-monospace, Menlo, Consolas, monospace',
};

function sanitizeHexColor(raw: string): string {
  const trimmed = raw.trim();
  return /^#[0-9a-fA-F]{3,8}$/.test(trimmed) ? trimmed : "";
}

export function buildBoostCss(boost: SiteBoost): string {
  const rules: string[] = [];
  const bg = sanitizeHexColor(boost.bgTint);
  const fg = sanitizeHexColor(boost.textTint);
  const font = FONT_STACK[boost.fontFamily] || "";
  const scale = Number.isFinite(boost.fontScale) ? Math.max(0.75, Math.min(1.6, boost.fontScale)) : 1;

  if (boost.invertDark) {
    rules.push("html { filter: invert(0.92) hue-rotate(180deg) !important; background: #111 !important; }");
    rules.push("img, video, picture, canvas, iframe { filter: invert(1) hue-rotate(180deg) !important; }");
  }
  const bodyDecls: string[] = [];
  if (bg) bodyDecls.push(`background-color: ${bg} !important;`);
  if (fg) bodyDecls.push(`color: ${fg} !important;`);
  if (font) bodyDecls.push(`font-family: ${font} !important;`);
  if (Math.abs(scale - 1) > 0.005) bodyDecls.push(`font-size: ${Math.round(scale * 100)}% !important;`);
  if (bodyDecls.length > 0) {
    rules.push(`html, body { ${bodyDecls.join(" ")} }`);
  }
  const zapped = (boost.zappedSelectors || [])
    .map((s) => s.trim())
    .filter((s) => s.length > 0 && !/[{}]/.test(s));
  if (zapped.length > 0) {
    rules.push(`${zapped.join(", ")} { display: none !important; }`);
  }
  if (boost.customCss.trim()) {
    rules.push(boost.customCss.trim());
  }
  return rules.join("\n");
}
