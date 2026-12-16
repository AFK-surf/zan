// Shared by the Pages Function and the static page's client-side retry.
function safeReleaseUrl(raw, version, extension) {
  if (typeof raw !== "string" || raw.includes("..")) return null;
  const path = raw.startsWith("/r/") ? raw.slice(3) : raw;
  const prefix = `releases/${version}/`;
  if (!path.startsWith(prefix)) return null;
  const file = path.slice(prefix.length);
  if (!/^[A-Za-z0-9_-][A-Za-z0-9._-]*$/.test(file) || !file.endsWith(extension)) return null;
  return "/r/" + path;
}

// Accept all four fields together so the buttons never advertise different releases.
export function downloads({ version, macos, windows, checksums } = {}) {
  if (typeof version !== "string" || !/^\d+\.\d+\.\d+(?:-[A-Za-z0-9-]+(?:\.[A-Za-z0-9-]+)*)?$/.test(version)) return null;
  const mac = safeReleaseUrl(macos?.url, version, ".dmg");
  const win = safeReleaseUrl(windows?.url, version, ".exe");
  const sums = `/r/releases/${version}/SHA256SUMS.txt`;
  if (!mac || !win || checksums !== sums) return null;
  return {
    version,
    macos: { url: mac, label: macos.label },
    windows: { url: win, label: windows.label },
    checksums: sums,
  };
}

export function fromLatestEnvelope(envelope) {
  if (typeof envelope?.signed !== "string") return null;
  const bytes = Uint8Array.from(atob(envelope.signed), (c) => c.charCodeAt(0));
  const { version, platforms } = JSON.parse(new TextDecoder("utf-8", { fatal: true }).decode(bytes));
  return downloads({
    version,
    macos: platforms?.["darwin-arm64"]?.installer,
    windows: platforms?.["win32-x64"]?.installer,
    checksums: `/r/releases/${version}/SHA256SUMS.txt`,
  });
}
