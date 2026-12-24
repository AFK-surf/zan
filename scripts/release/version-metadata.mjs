/**
 * Build and validate `zan-version.json` metadata embedded in macOS & Windows packages.
 *
 * Crashpad / Sentry minidump upload fields (`crashUploadUrl`, `crashEnvironment`) are
 * strictly opt-in: when `crashUploadUrl` is empty (local builds or unconfigured releases),
 * both fields are omitted completely so the packaged app performs zero external crash
 * upload connections.
 *
 * `googleApiKey` is the Google API key the engine reads at startup (Safe Browsing and the other keyed Google
 * services). It is opt-in the same way, and is never printed: messages give its length only.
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

// The engine's own rule: it treats a value that does not match as no key at all, silently.
const GOOGLE_API_KEY_RE = /^AIza[0-9A-Za-z_-]{35}$/;

export function validateGoogleApiKey(rawKey) {
  const trimmed = String(rawKey || "").trim();
  if (!trimmed) return "";
  if (!GOOGLE_API_KEY_RE.test(trimmed)) {
    throw new Error(`Invalid Google API key: expected AIza and 35 more of A-Z a-z 0-9 _ - (39 characters), got ${trimmed.length} characters`);
  }
  return trimmed;
}

/**
 * What a release candidate's packaged `zan-version.json` must carry: the Google API key, exactly as the engine
 * accepts it (a string matching its rule, nothing around it) and, where the caller knows what it packaged
 * (`expected`), that very value. Takes the file's text. Returns a line safe to log; no message carries the value
 * or any of the text.
 */
export function assertReleaseVersionMetadata(jsonText, { googleApiKey: expected } = {}) {
  let meta;
  try {
    meta = JSON.parse(jsonText);
  } catch {
    throw new Error("zan-version.json of a release candidate is not valid JSON");
  }
  const key = meta?.googleApiKey;
  if (key === undefined) throw new Error("zan-version.json of a release candidate lacks googleApiKey (secret ZAN_GOOGLE_API_KEY)");
  if (typeof key !== "string" || !GOOGLE_API_KEY_RE.test(key)) {
    throw new Error("zan-version.json of a release candidate has a googleApiKey the engine would ignore");
  }
  if (expected !== undefined && key !== expected) {
    throw new Error("zan-version.json of a release candidate has a googleApiKey other than the one packaged");
  }
  return `zan-version.json carries googleApiKey (${key.length} characters)`;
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
}) {
  const validatedUrl = validateCrashUploadUrl(crashUploadUrl);
  const validatedKey = validateGoogleApiKey(googleApiKey);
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
