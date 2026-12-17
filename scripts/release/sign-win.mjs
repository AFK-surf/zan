#!/usr/bin/env node
/**
 * Authenticode-signs Windows PE files with the Certum "Code Signing in the Cloud" (SimplySign) certificate
 * through Jsign's CERTUMCLOUD keystore (Jsign 8.0 or newer; no SimplySign Desktop session), SHA-256 with an
 * RFC 3161 timestamp, then verifies every file with Get-AuthenticodeSignature: a valid, timestamped signature
 * of the Zan publisher, or of its own vendor for the few files that ship already signed.
 *
 * Usage (package-win.mjs imports this; zan-installer.nsi runs it on the uninstaller, release.yml on an install):
 *   node scripts/release/sign-win.mjs [--require-signing] <file>...
 *   node scripts/release/sign-win.mjs --verify <file or directory>...
 *
 * Environment:
 *   ZAN_WIN_SIGN_PUBLISHER         common name the Zan certificate must carry (default: PUBLISHER below)
 *   CERTUM_SIMPLYSIGN_USER         email of the Certum account
 *   CERTUM_SIMPLYSIGN_TOTP_SECRET  base32 seed of its one-time passwords, or the whole otpauth:// link
 *   CERTUM_SIMPLYSIGN_CARD         virtual card number (only for an account with several cards)
 *   CERTUM_SIMPLYSIGN_ALIAS        certificate common name or SHA-1 fingerprint (only for a card with several)
 *   ZAN_WIN_TIMESTAMP_URL          RFC 3161 servers, comma-separated, tried in order
 *   ZAN_JSIGN_JAR                  Jsign all-in-one jar, run with java (JAVA_HOME or PATH); else `jsign` on PATH
 */
import fs from "node:fs";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { fileURLToPath } from "node:url";

export const DEFAULT_TIMESTAMP_URL = "http://time.certum.pl,http://timestamp.digicert.com";
export const STOREPASS_ENV = "ZAN_JSIGN_STOREPASS";
export const CREDENTIAL_ENV_KEYS = [
  "CERTUM_SIMPLYSIGN_USER",
  "CERTUM_SIMPLYSIGN_TOTP_SECRET",
  "CERTUM_SIMPLYSIGN_CARD",
  "CERTUM_SIMPLYSIGN_ALIAS",
  STOREPASS_ENV,
];
// Common name of the certificate every Zan-built file must be signed with. A renewed or replaced certificate
// with another name is a change of this line (or ZAN_WIN_SIGN_PUBLISHER for one run).
export const PUBLISHER = "Open Source Developer Peng Xiao";
// Files that ship signed by their own vendor keep that signature, and must carry that vendor's name. Any other
// file that arrives already signed is refused.
const VENDOR_SIGNED = new Map([["d3dcompiler_47.dll", "Microsoft Corporation"]]);
// Certum accepts a one-time password once, and a retry inside the same 30 s step would send it again.
export const SIGN_ATTEMPT_WAITS_MS = [0, 35_000, 70_000];
const JSIGN_TIMEOUT_MS = 10 * 60_000;
const SECURITY_DIRECTORY = 4;

export function hasAuthenticodeSignature(filePath) {
  const fd = fs.openSync(filePath, "r");
  try {
    const dos = Buffer.alloc(64);
    if (fs.readSync(fd, dos, 0, 64, 0) < 64 || dos.readUInt16LE(0) !== 0x5a4d) {
      throw new Error(`${filePath} is not a Windows PE file`);
    }
    const peOffset = dos.readUInt32LE(0x3c);
    const head = Buffer.alloc(24 + 240);
    const n = fs.readSync(fd, head, 0, head.length, peOffset);
    if (n < 24 + 96 || head.readUInt32LE(0) !== 0x4550) {
      throw new Error(`${filePath} is not a Windows PE file`);
    }
    const magic = head.readUInt16LE(24);
    if (magic !== 0x10b && magic !== 0x20b) {
      throw new Error(`${filePath} has an unknown PE optional header (0x${magic.toString(16)})`);
    }
    const directories = 24 + (magic === 0x20b ? 112 : 96);
    const entry = directories + SECURITY_DIRECTORY * 8;
    if (head.readUInt32LE(directories - 4) <= SECURITY_DIRECTORY || n < entry + 8) return false;
    return head.readUInt32LE(entry) !== 0 && head.readUInt32LE(entry + 4) !== 0;
  } finally {
    fs.closeSync(fd);
  }
}

// Every .exe/.dll under dir, split by whether it already carries a signature: files signed by their own
// vendor (Microsoft's d3dcompiler_47.dll in the Chromium host) keep that signature and are left alone.
export function scanPeTree(dir) {
  const unsigned = [];
  const alreadySigned = [];
  const walk = (current) => {
    for (const entry of fs.readdirSync(current, { withFileTypes: true })) {
      const full = path.join(current, entry.name);
      if (entry.isDirectory()) walk(full);
      else if (entry.isFile() && /\.(exe|dll)$/i.test(entry.name)) {
        (hasAuthenticodeSignature(full) ? alreadySigned : unsigned).push(full);
      }
    }
  };
  walk(dir);
  return { unsigned: unsigned.sort(), alreadySigned: alreadySigned.sort() };
}

export function expectedPublisher(filePath, publisher) {
  return VENDOR_SIGNED.get(path.basename(filePath).toLowerCase()) ?? publisher;
}

export function zanPublisher(env = process.env) {
  return (env.ZAN_WIN_SIGN_PUBLISHER || "").trim() || PUBLISHER;
}

export function withoutSigningCredentials(env) {
  return Object.fromEntries(Object.entries(env).filter(([key]) => !CREDENTIAL_ENV_KEYS.includes(key.toUpperCase())));
}

export function withoutPsModulePath(env) {
  return Object.fromEntries(Object.entries(env).filter(([key]) => !/^psmodulepath$/i.test(key)));
}

function totpSeed(raw) {
  let seed = raw;
  if (/^otpauth:/i.test(seed)) {
    try {
      seed = new URL(seed).searchParams.get("secret") || "";
    } catch {
      // The URL parser's own error carries its input, which is the secret.
      seed = "";
    }
  }
  seed = seed.replace(/[\s-]/g, "");
  if (!/^[A-Za-z2-7]+=*$/.test(seed)) {
    throw new Error(
      "CERTUM_SIMPLYSIGN_TOTP_SECRET is neither a base32 seed nor an otpauth:// link with a secret (value not shown).",
    );
  }
  return seed;
}

export function resolveWinSigning({ env = process.env, requireSigning = false, skipSigning = false } = {}) {
  if (requireSigning && skipSigning) {
    throw new Error("--require-signing and --skip-signing cannot be combined.");
  }
  if (skipSigning) return { enabled: false, reason: "--skip-signing" };
  const user = (env.CERTUM_SIMPLYSIGN_USER || "").trim();
  const rawSecret = (env.CERTUM_SIMPLYSIGN_TOTP_SECRET || "").trim();
  if (!user && !rawSecret) {
    if (requireSigning) {
      throw new Error(
        "--require-signing set, but CERTUM_SIMPLYSIGN_USER and CERTUM_SIMPLYSIGN_TOTP_SECRET are not configured (refusing an unsigned build).",
      );
    }
    return { enabled: false, reason: "CERTUM_SIMPLYSIGN_USER and CERTUM_SIMPLYSIGN_TOTP_SECRET are not configured" };
  }
  if (!user || !rawSecret) {
    throw new Error(
      `${user ? "CERTUM_SIMPLYSIGN_TOTP_SECRET" : "CERTUM_SIMPLYSIGN_USER"} is not configured while the other half of the Certum credentials is (refusing a half-configured signing setup).`,
    );
  }
  // Jsign splits the storepass on "|" into exactly <email>|<seed>.
  if (user.includes("|")) {
    throw new Error("CERTUM_SIMPLYSIGN_USER must be the email of the Certum account (value not shown).");
  }
  const seed = totpSeed(rawSecret);
  return {
    enabled: true,
    user,
    seed,
    secrets: [`${user}|${seed}`, rawSecret, seed, user],
    rawSecret,
    card: (env.CERTUM_SIMPLYSIGN_CARD || "").trim(),
    alias: (env.CERTUM_SIMPLYSIGN_ALIAS || "").trim(),
    publisher: zanPublisher(env),
    timestampUrl: (env.ZAN_WIN_TIMESTAMP_URL || "").trim() || DEFAULT_TIMESTAMP_URL,
    jsignJar: (env.ZAN_JSIGN_JAR || "").trim(),
    javaHome: (env.JAVA_HOME || "").trim(),
  };
}

export function redactor(secrets) {
  const ordered = [...new Set(secrets.filter(Boolean))].sort((a, b) => b.length - a.length);
  return (text) => ordered.reduce((out, secret) => out.split(secret).join("***"), String(text));
}

export function jsignSignArgs(config, files) {
  return [
    "--storetype",
    "CERTUMCLOUD",
    "--storepass",
    `env:${STOREPASS_ENV}`,
    ...(config.card ? ["--keystore", config.card] : []),
    ...(config.alias ? ["--alias", config.alias] : []),
    "--alg",
    "SHA-256",
    "--tsaurl",
    config.timestampUrl,
    "--tsmode",
    "RFC3161",
    "--tsretries",
    "3",
    "--tsretrywait",
    "10",
    ...files,
  ];
}

function runCommand(cmd, cmdArgs, { env = process.env, timeoutMs = 60_000 } = {}) {
  const res = spawnSync(cmd, cmdArgs, {
    env,
    encoding: "utf8",
    timeout: timeoutMs,
    maxBuffer: 64 * 1024 * 1024,
    windowsHide: true,
  });
  return {
    status: res.status,
    stdout: res.stdout || "",
    output: `${res.stdout || ""}${res.stderr || ""}`,
    failure: res.error ? res.error.code || res.error.message : "",
  };
}

const VERIFY_SCRIPT = [
  "$ErrorActionPreference = 'Stop'",
  "$ProgressPreference = 'SilentlyContinue'",
  "[Console]::OutputEncoding = [Text.Encoding]::UTF8",
  "$rows = foreach ($f in ($env:ZAN_VERIFY_FILES | ConvertFrom-Json)) {",
  "  $s = Get-AuthenticodeSignature -LiteralPath $f",
  "  $publisher = $null",
  "  if ($s.SignerCertificate) { $publisher = $s.SignerCertificate.GetNameInfo('SimpleName', $false) }",
  "  [pscustomobject]@{",
  "    status = [string]$s.Status",
  "    message = $s.StatusMessage",
  "    publisher = $publisher",
  "    signer = $s.SignerCertificate.Subject",
  "    thumbprint = $s.SignerCertificate.Thumbprint",
  "    timestamper = $s.TimeStamperCertificate.Subject",
  "  }",
  "}",
  "ConvertTo-Json -Compress -InputObject @($rows)",
].join("\n");

export function verifyAuthenticode(
  files,
  { publisher = zanPublisher(), run = runCommand, env = withoutSigningCredentials(process.env), log = console.log } = {},
) {
  if (files.length === 0) return;
  const res = run(
    "powershell.exe",
    [
      "-NoProfile",
      "-NonInteractive",
      "-ExecutionPolicy",
      "Bypass",
      "-EncodedCommand",
      Buffer.from(VERIFY_SCRIPT, "utf16le").toString("base64"),
    ],
    // pwsh 7 exports PSModulePath with its own module dirs; Windows PowerShell 5.1 then fails to load Microsoft.PowerShell.Security.
    { env: { ...withoutPsModulePath(env), ZAN_VERIFY_FILES: JSON.stringify(files) } },
  );
  let rows = null;
  try {
    rows = JSON.parse(res.stdout);
  } catch {
    rows = null;
  }
  if (res.status !== 0 || !Array.isArray(rows) || rows.length !== files.length) {
    throw new Error(
      `Get-AuthenticodeSignature did not report on ${files.length} file(s) (exit ${res.status}${res.failure ? `, ${res.failure}` : ""}):\n${res.output.trim()}`,
    );
  }
  const faults = [];
  files.forEach((file, i) => {
    const row = rows[i];
    if (row.status !== "Valid") {
      faults.push(`${file}: signature status ${row.status || "(none)"} (${(row.message || "no message").split(". ")[0]})`);
    } else if (!row.timestamper) {
      faults.push(`${file}: signature has no timestamp (it would stop being valid when the certificate expires)`);
    } else if (row.publisher !== expectedPublisher(file, publisher)) {
      faults.push(
        `${file}: signed by "${row.publisher ?? ""}" [${row.thumbprint}], expected "${expectedPublisher(file, publisher)}"`,
      );
    } else {
      log(`Verified ${path.basename(file)}: ${row.signer} [${row.thumbprint}], timestamped by ${row.timestamper}`);
    }
  });
  if (faults.length > 0) {
    throw new Error(`Authenticode verification failed:\n${faults.join("\n")}`);
  }
}

function jsignCommand(config) {
  if (!config.jsignJar) return { cmd: "jsign", prefix: [] };
  if (!fs.existsSync(config.jsignJar)) {
    throw new Error(`ZAN_JSIGN_JAR points at a missing file: ${config.jsignJar}`);
  }
  return {
    cmd: config.javaHome ? path.join(config.javaHome, "bin", "java") : "java",
    prefix: ["-jar", config.jsignJar],
  };
}

function withoutStackFrames(text) {
  return text
    .split(/\r?\n/)
    .filter((line) => !/^\s+(at |\.\.\. \d+ more)/.test(line))
    .join("\n")
    .trim();
}

/**
 * Returns `{ enabled, reason, credentialEnv, signFiles(files), signTree(dir) }`. Building it already fails when
 * signing is asked for but cannot be done here (credentials, platform, Jsign without CERTUMCLOUD), before
 * anything is packaged. Only Jsign is handed the credentials; `credentialEnv` is for the one other process that
 * must pass them on, makensis running this script on the uninstaller.
 */
export function createWinSigner({
  env = process.env,
  requireSigning = false,
  skipSigning = false,
  platform = process.platform,
  run = runCommand,
  sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms)),
  log = console.log,
  attemptWaitsMs = SIGN_ATTEMPT_WAITS_MS,
} = {}) {
  const config = resolveWinSigning({ env, requireSigning, skipSigning });
  if (!config.enabled) {
    return {
      enabled: false,
      reason: config.reason,
      credentialEnv: {},
      async signFiles() {},
      async signTree() {},
    };
  }
  if (platform !== "win32") {
    throw new Error(
      `Authenticode signing is verified with Get-AuthenticodeSignature and needs Windows (running on ${platform}); pass --skip-signing for an unsigned package.`,
    );
  }
  const redact = redactor(config.secrets);
  const toolEnv = withoutSigningCredentials(env);
  const verify = (files) => verifyAuthenticode(files, { publisher: config.publisher, run, env: toolEnv, log });
  const jsign = jsignCommand(config);
  const help = run(jsign.cmd, [...jsign.prefix, "--help"], { env: toolEnv });
  if (help.status !== 0) {
    throw new Error(
      `Cannot run Jsign (${jsign.cmd} ${jsign.prefix.join(" ")}): ${help.failure || `exit ${help.status}`}. ` +
        "Set ZAN_JSIGN_JAR to a Jsign 8.0+ all-in-one jar or put `jsign` on PATH.",
    );
  }
  if (!/\bCERTUMCLOUD\b/.test(help.output)) {
    throw new Error(
      "This Jsign has no CERTUMCLOUD keystore: Certum SimplySign signing needs Jsign 8.0 or newer (7.x only reads the physical CryptoCertum card).",
    );
  }

  async function signFiles(files) {
    if (files.length === 0) return;
    const jsignEnv = { ...toolEnv, [STOREPASS_ENV]: `${config.user}|${config.seed}` };
    for (const [attempt, waitMs] of attemptWaitsMs.entries()) {
      // A run that failed part-way leaves its first files signed; signing those again would add a second signature.
      const pending = files.filter((file) => !hasAuthenticodeSignature(file));
      if (pending.length === 0) break;
      if (waitMs > 0) {
        log(`Retrying Authenticode signing in ${Math.round(waitMs / 1000)} s ...`);
        await sleep(waitMs);
      }
      log(`Signing ${pending.length} file(s) with Certum SimplySign (attempt ${attempt + 1}/${attemptWaitsMs.length}) ...`);
      const res = run(jsign.cmd, [...jsign.prefix, ...jsignSignArgs(config, pending)], {
        env: jsignEnv,
        timeoutMs: JSIGN_TIMEOUT_MS,
      });
      const output = withoutStackFrames(redact(res.output));
      if (res.status === 0) {
        if (output) log(output);
        break;
      }
      const failure = `Jsign failed (${res.failure || `exit ${res.status}`}):\n${output}`;
      const misconfigured = /IllegalArgumentException|Unrecognized option/.test(res.output);
      if (misconfigured || attempt === attemptWaitsMs.length - 1) {
        throw new Error(
          misconfigured ? failure : `${failure}\nAuthenticode signing still failing after ${attemptWaitsMs.length} attempts.`,
        );
      }
      log(failure);
    }
    verify(files);
  }

  async function signTree(dir) {
    const { unsigned, alreadySigned } = scanPeTree(dir);
    for (const file of alreadySigned) {
      if (expectedPublisher(file, null) === null) {
        throw new Error(
          `${path.relative(dir, file)} arrived already signed and is not one of the vendor-signed files Zan ships; refusing to pass on a signature that is not Zan's.`,
        );
      }
      log(`Keeping the vendor signature of ${path.relative(dir, file)}`);
    }
    await signFiles(unsigned);
    verify(alreadySigned);
  }

  const credentialEnv = {
    CERTUM_SIMPLYSIGN_USER: config.user,
    CERTUM_SIMPLYSIGN_TOTP_SECRET: config.rawSecret,
    ...(config.card ? { CERTUM_SIMPLYSIGN_CARD: config.card } : {}),
    ...(config.alias ? { CERTUM_SIMPLYSIGN_ALIAS: config.alias } : {}),
  };
  return { enabled: true, reason: "", credentialEnv, signFiles, signTree };
}

function verifyPaths(paths) {
  if (process.platform !== "win32") {
    throw new Error(`Get-AuthenticodeSignature needs Windows (running on ${process.platform}).`);
  }
  const files = new Set();
  for (const target of paths) {
    if (fs.statSync(target).isDirectory()) {
      const { unsigned, alreadySigned } = scanPeTree(target);
      [...unsigned, ...alreadySigned].forEach((file) => files.add(file));
    } else {
      files.add(target);
    }
  }
  verifyAuthenticode([...files].sort());
  console.log(`All ${files.size} file(s) carry a valid, timestamped signature of their expected publisher.`);
}

// Node loads the entry script by its real path, so a checkout reached through a link still counts as the entry
// here: a missed match would let the uninstaller hook exit 0 without signing anything.
if (process.argv[1] && fs.realpathSync(path.resolve(process.argv[1])) === fileURLToPath(import.meta.url)) {
  const cliArgs = process.argv.slice(2);
  const files = cliArgs.filter((a) => !a.startsWith("--")).map((f) => path.resolve(f));
  try {
    if (files.length === 0) {
      throw new Error("Usage: node scripts/release/sign-win.mjs [--require-signing | --verify] <file or directory>...");
    }
    const signer = cliArgs.includes("--verify")
      ? null
      : createWinSigner({ requireSigning: cliArgs.includes("--require-signing") });
    if (!signer) {
      verifyPaths(files);
    } else if (signer.enabled) {
      await signer.signFiles(files);
    } else {
      console.log(`Authenticode signing skipped: ${signer.reason}.`);
    }
  } catch (err) {
    console.error(`ERROR: ${err.message}`);
    process.exit(1);
  }
}
