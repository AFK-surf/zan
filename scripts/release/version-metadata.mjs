/**
 * Build and validate `zan-version.json` metadata embedded in macOS & Windows packages.
 *
 * Crashpad / Sentry minidump upload fields (`crashUploadUrl`, `crashEnvironment`) are
 * strictly opt-in: when `crashUploadUrl` is empty (local builds or unconfigured releases),
 * both fields are omitted completely so the packaged app performs zero external crash
 * upload connections.
 *
 * `googleApiKey` is the Google API key the engine reads at startup (Safe Browsing and the other keyed Google
 * services). `googleOAuthClientId` and `googleOAuthClientSecret` are the Google Cloud Desktop app OAuth
 * credentials for optional Google Drive sync (`drive.appdata`, PDR-012). All are opt-in the same way, and
 * are never printed: messages give their lengths only.
 */

import { execFileSync } from "node:child_process";
import path from "node:path";
import { fileURLToPath } from "node:url";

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

/**
 * The stricter rule for what a release candidate ships. `validateCrashUploadUrl` also takes http://127.0.0.1 and
 * http://localhost, which is how tests point a build at a local collector; a shipped browser must not send its
 * crashes to the user's own machine. And an address at Sentry itself is only good with the project in its path
 * and a `sentry_key`, without which Sentry drops every report. No message carries the URL.
 */
export function validateReleaseCrashUploadUrl(rawUrl) {
  const url = validateCrashUploadUrl(rawUrl);
  if (!url) return "";
  const parsed = new URL(url);
  // "sentry.io." and "localhost." name the same hosts as without the dot.
  const host = parsed.hostname.toLowerCase().replace(/^\[|\]$/g, "").replace(/\.+$/, "");
  const loopback = host === "localhost" || host.endsWith(".localhost") || /^127\./.test(host) || host === "0.0.0.0" || /^[0:]*:(0*1)?$/.test(host) || /^::ffff:/.test(host);
  if (parsed.protocol !== "https:" || loopback) {
    throw new Error("Invalid crash upload URL for a release candidate: must be https and not this machine");
  }
  if (host === "sentry.io" || host.endsWith(".sentry.io")) {
    if (!/^\/api\/\d+\/minidump\/?$/.test(parsed.pathname) || !(parsed.searchParams.get("sentry_key") || "").trim()) {
      throw new Error("Invalid crash upload URL for a release candidate: a Sentry address must be /api/<project>/minidump/ with a sentry_key");
    }
  }
  return url;
}

// The engine's own rule: it treats a value that does not match as no key at all, silently.
const GOOGLE_API_KEY_RE = /^AIza[0-9A-Za-z_-]{35}$/;
const GOOGLE_OAUTH_CLIENT_ID_RE = /^[0-9A-Za-z._-]+\.apps\.googleusercontent\.com$/;
const GOOGLE_OAUTH_CLIENT_SECRET_RE = /^[0-9A-Za-z._-]{16,256}$/;

export function validateGoogleApiKey(rawKey) {
  const trimmed = String(rawKey || "").trim();
  if (!trimmed) return "";
  if (!GOOGLE_API_KEY_RE.test(trimmed)) {
    throw new Error(`Invalid Google API key: expected AIza and 35 more of A-Z a-z 0-9 _ - (39 characters), got ${trimmed.length} characters`);
  }
  return trimmed;
}

export function validateGoogleOAuthClientId(rawId) {
  const trimmed = String(rawId || "").trim();
  if (!trimmed) return "";
  if (!GOOGLE_OAUTH_CLIENT_ID_RE.test(trimmed)) {
    throw new Error(`Invalid Google OAuth client ID: expected <id>.apps.googleusercontent.com, got ${trimmed.length} characters`);
  }
  return trimmed;
}

export function validateGoogleOAuthClientSecret(rawSecret) {
  const trimmed = String(rawSecret || "").trim();
  if (!trimmed) return "";
  if (!GOOGLE_OAUTH_CLIENT_SECRET_RE.test(trimmed)) {
    throw new Error(`Invalid Google OAuth client secret: expected 16-256 of A-Z a-z 0-9 . _ -, got ${trimmed.length} characters`);
  }
  return trimmed;
}

/**
 * What a release candidate's packaged `zan-version.json` must carry: where crashes are uploaded, the Google
 * API key, and the Desktop Google OAuth client credentials, each a string in the one form the packager writes
 * (nothing around it) and, where the caller knows what it packaged (`expected`), that very value. Takes the
 * file's text. Returns a line safe to log; no message carries a value or any of the text.
 */
export function assertReleaseVersionMetadata(jsonText, expected = {}) {
  let meta;
  try {
    meta = JSON.parse(jsonText);
  } catch {
    throw new Error("zan-version.json of a release candidate is not valid JSON");
  }
  const fields = [
    ["crashUploadUrl", "ZAN_SENTRY_MINIDUMP_URL", (v) => validateReleaseCrashUploadUrl(v) === v, "that is not a release's minidump upload URL"],
    ["googleApiKey", "ZAN_GOOGLE_API_KEY", (v) => GOOGLE_API_KEY_RE.test(v), "the engine would ignore"],
    ["googleOAuthClientId", "ZAN_GOOGLE_OAUTH_CLIENT_ID", (v) => GOOGLE_OAUTH_CLIENT_ID_RE.test(v), "that is not a Google OAuth client ID"],
    ["googleOAuthClientSecret", "ZAN_GOOGLE_OAUTH_CLIENT_SECRET", (v) => GOOGLE_OAUTH_CLIENT_SECRET_RE.test(v), "that is not a valid Google OAuth client secret"],
  ];
  for (const [name, secret, accepted, fault] of fields) {
    const value = meta?.[name];
    if (value === undefined) throw new Error(`zan-version.json of a release candidate lacks ${name} (secret ${secret})`);
    let ok = false;
    try {
      ok = typeof value === "string" && value !== "" && accepted(value);
    } catch {
      ok = false;
    }
    if (!ok) throw new Error(`zan-version.json of a release candidate has a ${name} ${fault}`);
    if (expected[name] !== undefined && value !== expected[name]) {
      throw new Error(`zan-version.json of a release candidate has a ${name} other than the one packaged`);
    }
  }
  return `zan-version.json carries crashUploadUrl (${meta.crashUploadUrl.length} characters), googleApiKey (${meta.googleApiKey.length} characters), googleOAuthClientId (${meta.googleOAuthClientId.length} characters), and googleOAuthClientSecret (${meta.googleOAuthClientSecret.length} characters)`;
}

const VERSION_JSON_IN_ARCHIVE = [
  [/\.tar\.gz$/, "tar", (file) => ["-xzOf", file, "Zan.app/Contents/Resources/zan-version.json"]],
  [/\.zip$/, "unzip", (file) => ["-p", file, "Zan/zan-version.json"]],
];

/**
 * The same check on a built archive (the macOS tar.gz or the Windows zip): a release may publish packages an
 * earlier run built, so what counts is what is inside them.
 */
export function assertReleaseArchive(archivePath, run = execFileSync) {
  const kind = VERSION_JSON_IN_ARCHIVE.find(([re]) => re.test(archivePath));
  if (!kind) throw new Error(`Not a Zan tar.gz or zip: ${archivePath}`);
  let text;
  try {
    text = run(kind[1], kind[2](archivePath), { encoding: "utf8", stdio: ["ignore", "pipe", "ignore"], maxBuffer: 1 << 20 });
  } catch {
    throw new Error(`Could not read zan-version.json from ${archivePath}`);
  }
  return assertReleaseVersionMetadata(text);
}

export function buildZanVersionMetadata({
  version,
  engineVersion,
  hostSource,
  platform,
  engineBuild = null,
  crashUploadUrl = "",
  crashEnvironment = "",
  googleApiKey = "",
  googleOAuthClientId = "",
  googleOAuthClientSecret = "",
}) {
  const validatedUrl = validateCrashUploadUrl(crashUploadUrl);
  const validatedKey = validateGoogleApiKey(googleApiKey);
  const validatedOAuthClientId = validateGoogleOAuthClientId(googleOAuthClientId);
  const validatedOAuthClientSecret = validateGoogleOAuthClientSecret(googleOAuthClientSecret);
  if (Boolean(validatedOAuthClientId) !== Boolean(validatedOAuthClientSecret)) {
    throw new Error("Google OAuth config requires both googleOAuthClientId and googleOAuthClientSecret");
  }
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
  if (validatedKey) meta.googleApiKey = validatedKey;
  if (validatedOAuthClientId && validatedOAuthClientSecret) {
    meta.googleOAuthClientId = validatedOAuthClientId;
    meta.googleOAuthClientSecret = validatedOAuthClientSecret;
  }
  return meta;
}

// node scripts/release/version-metadata.mjs --check-archives <tar.gz|zip>...
if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const [mode, ...archives] = process.argv.slice(2);
  if (mode !== "--check-archives" || archives.length === 0) {
    console.error("usage: node scripts/release/version-metadata.mjs --check-archives <Zan tar.gz or zip>...");
    process.exit(2);
  }
  for (const archive of archives) {
    try {
      console.log(`${path.basename(archive)}: ${assertReleaseArchive(archive)}`);
    } catch (err) {
      console.error(`::error::${path.basename(archive)}: ${err.message}`);
      process.exitCode = 1;
    }
  }
}
