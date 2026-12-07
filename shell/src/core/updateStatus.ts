export interface UpdateStatusPayload {
  state?: string;
  currentVersion?: string;
  bundleVersion?: string;
  availableVersion?: string;
  layer?: string;
  downloadedBytes?: number;
  fullArchiveBytes?: number;
  checkedAt?: string;
  message?: string;
}

const VERSION_RE = /^[0-9]+\.[0-9]+\.[0-9]+(?:-[0-9A-Za-z.-]+)?$/;

function safeVersion(v: unknown): string {
  return typeof v === "string" && VERSION_RE.test(v) ? v : "";
}

function truncateMessage(msg: unknown, maxLen = 72): string {
  if (typeof msg !== "string") return "";
  const cleaned = msg.replace(/\s+/g, " ").trim();
  if (!cleaned) return "";
  return cleaned.length > maxLen ? `${cleaned.slice(0, maxLen - 1)}…` : cleaned;
}

export function computeTopRowCaptionPadding(opts: {
  showTrafficLights: boolean;
  captionInset?: { top: number; left: number } | null;
}): { hasCaptionInset: boolean; paddingLeft: number } {
  if (opts.showTrafficLights || !opts.captionInset) {
    return { hasCaptionInset: false, paddingLeft: 0 };
  }
  const top = Math.max(0, Math.round(opts.captionInset.top || 0));
  const left = Math.max(0, Math.round(opts.captionInset.left || 0));
  // When top > 0 (native top toolbar visible), the sidebar already sits below the
  // macOS traffic lights so no horizontal clearance is needed.
  if (top > 0 || left <= 0) {
    return { hasCaptionInset: false, paddingLeft: 0 };
  }
  return { hasCaptionInset: true, paddingLeft: Math.max(0, left - 8) };
}

export async function fetchUpdateStatus(): Promise<UpdateStatusPayload | null> {
  if (typeof fetch !== "function") return null;
  try {
    const res = await fetch("/update-status.json", { cache: "no-store" });
    if (!res.ok) return null;
    const parsed = (await res.json()) as UpdateStatusPayload;
    return parsed && typeof parsed === "object" ? parsed : null;
  } catch {
    return null;
  }
}

export function describeUpdateStatus(
  payload: UpdateStatusPayload | null,
  chromiumVersion?: string,
): {
  title: string;
  detail: string;
  tone: "ready" | "info" | "warn";
} {
  const curVer = safeVersion(payload?.currentVersion) || safeVersion(payload?.bundleVersion);
  const versionLabel = curVer ? `Zan ${curVer}` : "Zan";
  const engineSuffix = chromiumVersion ? ` · Chromium ${chromiumVersion}` : "";

  if (!payload || typeof payload.state !== "string") {
    return {
      title: `${versionLabel} — checks on launch`,
      detail: `Automatic updates run in the background${engineSuffix}`,
      tone: "info",
    };
  }

  const availVer = safeVersion(payload.availableVersion);
  if (payload.state === "staged_shell" || payload.state === "staged_app") {
    return {
      title: availVer ? `Update ${availVer} ready` : "Update ready",
      detail: "Quit & reopen Zan to apply",
      tone: "ready",
    };
  }
  if (payload.state === "manifest_expired") {
    return {
      title: "Update check expired",
      detail: "Unable to verify latest release signature",
      tone: "warn",
    };
  }
  if (payload.state === "readonly_install") {
    return {
      title: "Move Zan to Applications",
      detail: "Auto-update cannot run from a read-only volume",
      tone: "warn",
    };
  }
  if (payload.state === "permission_required") {
    return {
      title: "Update needs folder permission",
      detail: "Move Zan to a writable Applications folder",
      tone: "warn",
    };
  }
  if (payload.state === "up_to_date") {
    return {
      title: `${versionLabel} is up to date`,
      detail: payload.checkedAt
        ? `Last checked ${payload.checkedAt.replace("T", " ").replace("Z", " UTC")} · auto-checks on launch`
        : `Auto-checks on launch${engineSuffix}`,
      tone: "info",
    };
  }
  if (payload.state === "error") {
    return {
      title: "Last update check failed",
      detail: truncateMessage(payload.message) || "Could not reach update feed",
      tone: "warn",
    };
  }
  return {
    title: `${versionLabel}${availVer ? ` → ${availVer}` : ""}`,
    detail: truncateMessage(payload.message) || `Status: ${payload.state}${engineSuffix}`,
    tone: "info",
  };
}

export function formatUpdateNotice(payload: UpdateStatusPayload | null): {
  key: string;
  title: string;
  detail: string;
  tone: "ready" | "warn";
} | null {
  if (!payload || typeof payload.state !== "string") return null;
  if (payload.state === "staged_shell" || payload.state === "staged_app") {
    const ver = safeVersion(payload.availableVersion);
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
  if (payload.state === "readonly_install") {
    return {
      key: "readonly_install",
      title: "Move Zan to Applications",
      detail: "Cannot update from read-only disk image",
      tone: "warn",
    };
  }
  return null;
}
