/**
 * Arc Peek URL policy shared by the shell and MockZanBridge.
 * Mirrors ZanPeekWidget::IsAllowedUrl in the Chromium host: only http(s) pages
 * may be previewed (never javascript:, file:, chrome:, data:, blob: …).
 */
export function isPeekableUrl(raw: string | null | undefined): boolean {
  if (!raw) return false;
  try {
    const parsed = new URL(raw);
    return (parsed.protocol === "http:" || parsed.protocol === "https:") && Boolean(parsed.hostname);
  } catch {
    return false;
  }
}

export const PEEK_ERROR_MESSAGES: Record<string, string> = {
  peek_url_not_allowed: "Peek only previews http:// and https:// pages",
  peek_not_open: "No Peek is open",
  active_tab_already_split: "The current tab is already in Split View",
  peek_unavailable: "Peek is not available in this window",
};

export function describePeekError(err: unknown): string {
  const code = err instanceof Error ? err.message : String(err);
  return PEEK_ERROR_MESSAGES[code] || code;
}
