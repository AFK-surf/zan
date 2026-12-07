import { useState } from "react";
import { ShellIcon } from "./Icons";
import { formatUpdateNotice, type UpdateStatusPayload } from "../core/updateStatus";

export { describeUpdateStatus, fetchUpdateStatus, formatUpdateNotice, type UpdateStatusPayload } from "../core/updateStatus";

export function UpdateBanner({ status }: { status: UpdateStatusPayload | null }) {
  const [dismissedKey, setDismissedKey] = useState("");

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
