import { useEffect, useState } from "react";
import { ShellIcon } from "./Icons";

interface UpdateStatusPayload {
  state?: string;
  availableVersion?: string;
  layer?: string;
  downloadedBytes?: number;
  message?: string;
}

const POLL_INTERVAL_MS = 60_000;
const VERSION_RE = /^[0-9]+\.[0-9]+\.[0-9]+(?:-[0-9A-Za-z.-]+)?$/;

export function formatUpdateNotice(payload: UpdateStatusPayload | null): {
  key: string;
  title: string;
  detail: string;
  tone: "ready" | "warn";
} | null {
  if (!payload || typeof payload.state !== "string") return null;
  if (payload.state === "staged_shell" || payload.state === "staged_app") {
    const ver =
      typeof payload.availableVersion === "string" && VERSION_RE.test(payload.availableVersion)
        ? payload.availableVersion
        : "";
    const kb =
      typeof payload.downloadedBytes === "number" && payload.downloadedBytes > 0
        ? payload.downloadedBytes < 1024 * 1024
          ? `${Math.max(1, Math.round(payload.downloadedBytes / 1024))} KB`
          : `${(payload.downloadedBytes / (1024 * 1024)).toFixed(1)} MB`
        : "";
    const layerTag =
      payload.layer === "shell"
        ? kb ? `Shell delta · ${kb}` : "Shell delta"
        : payload.layer === "delta"
          ? kb ? `Incremental · ${kb}` : "Incremental"
          : "";
    return {
      key: `${payload.state}:${ver}`,
      title: ver ? `Update ${ver} ready` : "Update ready",
      detail: layerTag ? `${layerTag} · Quit & reopen` : "Quit & reopen Zan",
      tone: "ready",
    };
  }
  if (payload.state === "manifest_expired") {
    return {
      key: "manifest_expired",
      title: "Update check expired",
      detail: "Unable to verify latest release",
      tone: "warn",
    };
  }
  return null;
}

export function UpdateBanner() {
  const [status, setStatus] = useState<UpdateStatusPayload | null>(null);
  const [dismissedKey, setDismissedKey] = useState("");

  useEffect(() => {
    let cancelled = false;
    const poll = async () => {
      try {
        const res = await fetch("/update-status.json", { cache: "no-store" });
        if (!res.ok) return;
        const parsed = (await res.json()) as UpdateStatusPayload;
        if (!cancelled) setStatus(parsed);
      } catch {
        // Standalone dev preview or first launch before updater writes update-status.json.
      }
    };
    void poll();
    const id = window.setInterval(poll, POLL_INTERVAL_MS);
    return () => {
      cancelled = true;
      window.clearInterval(id);
    };
  }, []);

  const notice = formatUpdateNotice(status);
  if (!notice || notice.key === dismissedKey) return null;

  return (
    <div
      className={`zan-update-banner${notice.tone === "warn" ? " is-warn" : ""}`}
      role="status"
      aria-live="polite"
    >
      <span className="zan-update-dot" aria-hidden="true" />
      <span className="zan-update-copy">
        <span className="zan-update-title">{notice.title}</span>
        <span className="zan-update-detail">{notice.detail}</span>
      </span>
      <button
        type="button"
        className="zan-update-dismiss"
        title="Dismiss"
        aria-label="Dismiss update notice"
        onClick={() => setDismissedKey(notice.key)}
      >
        <ShellIcon name="close" size={12} />
      </button>
    </div>
  );
}
