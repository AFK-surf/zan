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

// A version as semver writes it: no number has a leading zero, so that one version has one spelling and one place in
// the order (the page, the function and the deploy gate all take this and nothing wider).
const NUM = "(?:0|[1-9]\\d*)";
const PRE = `(?:${NUM}|\\d*[A-Za-z-][0-9A-Za-z-]*)`;
export const VERSION_RE = new RegExp(`^(${NUM})\\.(${NUM})\\.(${NUM})(?:-(${PRE}(?:\\.${PRE})*))?$`);

// The version the repository's page carries in place of a release (scripts/site/render-downloads.mjs): never a release.
export const RESERVED_VERSION = "0.0.0";

// Semver order of two versions VERSION_RE takes: below, at or above zero. Numbers are compared as their digits (the
// longer is the larger), so none is too large to compare.
export function compareVersions(a, b) {
  const parts = (v) => [v.split("-", 1)[0].split("."), v.includes("-") ? v.slice(v.indexOf("-") + 1).split(".") : []];
  const digits = (x, y) => x.length - y.length || (x < y ? -1 : x > y ? 1 : 0);
  const [coreA, preA] = parts(a);
  const [coreB, preB] = parts(b);
  for (let i = 0; i < 3; i++) {
    const d = digits(coreA[i], coreB[i]);
    if (d) return d;
  }
  // (a release is after its own pre-releases)
  if (!preA.length || !preB.length) return preB.length - preA.length;
  for (let i = 0; i < Math.min(preA.length, preB.length); i++) {
    const [x, y] = [preA[i], preB[i]];
    const [numX, numY] = [/^\d+$/.test(x), /^\d+$/.test(y)];
    const d = numX && numY ? digits(x, y) : numX !== numY ? (numX ? -1 : 1) : x < y ? -1 : x > y ? 1 : 0;
    if (d) return d;
  }
  return preA.length - preB.length;
}

// The newest of the releases found (the feed's, the fallback's; any may be missing) that is strictly newer than the
// version the page already shows, or null: the page is only ever moved forward, never back to a stale answer.
export function newerThan(shown, ...found) {
  let best = null;
  for (const release of found) {
    if (release && compareVersions(release.version, best ? best.version : shown) > 0) best = release;
  }
  return best;
}

// Accept all four fields together so the buttons never advertise different releases.
export function downloads({ version, macos, windows, checksums } = {}) {
  if (typeof version !== "string" || !VERSION_RE.test(version)) return null;
  if (version === RESERVED_VERSION) return null;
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
