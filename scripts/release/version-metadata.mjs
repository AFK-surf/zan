/**
 * Build and validate `zan-version.json` metadata embedded in macOS & Windows packages.
 *
 * Crashpad / Sentry minidump upload fields (`crashUploadUrl`, `crashEnvironment`) are
 * strictly opt-in: when `crashUploadUrl` is empty (local builds or unconfigured releases),
 * both fields are omitted completely so the packaged app performs zero external crash
 * upload connections.
 */

const MINIDUMP_PATH_RE = /\/minidump\/?$/;

export function validateCrashUploadUrl(rawUrl) {
  const trimmed = String(rawUrl || "").trim();
  if (!trimmed) return "";

  let parsed;
  try {
    parsed = new URL(trimmed);
  } catch {
    throw new Error("Invalid --crash-upload-url: must be a valid URL ending with /minidump/");
  }

  const isHttps = parsed.protocol === "https:";
  const isLocalHttp =
    parsed.protocol === "http:" &&
    (parsed.hostname === "127.0.0.1" || parsed.hostname === "localhost");
  if (!isHttps && !isLocalHttp) {
    throw new Error(
      `Invalid --crash-upload-url protocol "${parsed.protocol}" (expected https: or local http://127.0.0.1 / http://localhost)`,
    );
  }
  if (parsed.username || parsed.password) {
    throw new Error("Invalid --crash-upload-url: URL must not contain userinfo (username/password)");
  }
  if (parsed.hash || trimmed.includes("#")) {
    throw new Error("Invalid --crash-upload-url: URL must not contain a fragment (#...)");
  }
  if (!MINIDUMP_PATH_RE.test(parsed.pathname)) {
    throw new Error("Invalid --crash-upload-url: URL path must end with /minidump/ or /minidump");
  }
  return parsed.toString();
}

export function buildZanVersionMetadata({
  version,
  engineVersion,
  hostSource,
  platform,
  engineBuild = null,
  crashUploadUrl = "",
  crashEnvironment = "",
}) {
  const validatedUrl = validateCrashUploadUrl(crashUploadUrl);
  const meta = {
    version,
    engineVersion,
    hostSource,
    platform,
    engineBuild,
  };
  if (validatedUrl) {
    meta.crashUploadUrl = validatedUrl;
    meta.crashEnvironment = String(crashEnvironment || "").trim() || "release";
  }
  return meta;
}
