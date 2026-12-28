// Resolves a usable pionc toolchain for release and delta scripts, checking
// explicit PIONC, pinned ~/.cache/shelf/pion-<rev> caches, and PATH.
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const rootDir = path.resolve(scriptDir, "..", "..");
const PION_REV_RE = /^[0-9a-f]{40}$/i;

export function readPinnedPionRev(repoDir = rootDir) {
  const depsEnvPath = path.join(path.resolve(repoDir), "ui", "deps.env");
  if (!fs.existsSync(depsEnvPath)) return "";
  const content = fs.readFileSync(depsEnvPath, "utf8");
  const match = content.match(/^PION_REV=([0-9a-f]{40})\r?$/m);
  return match ? match[1].toLowerCase() : "";
}

function defaultIsExecutable(filePath, platform = process.platform) {
  try {
    const st = fs.statSync(filePath);
    if (!st.isFile()) return false;
    if (platform === "win32") return true;
    fs.accessSync(filePath, fs.constants.X_OK);
    return true;
  } catch {
    return false;
  }
}

function hasFile(filePath) {
  try {
    return fs.statSync(filePath).isFile();
  } catch {
    return false;
  }
}

function findInPath(cmd, env = process.env, platform = process.platform, isExecutable = defaultIsExecutable) {
  const pathEnv = String(env.PATH || env.Path || "");
  if (!pathEnv) return "";
  const sep = platform === "win32" ? ";" : ":";
  const dirs = pathEnv.split(sep).filter(Boolean);
  const candidates =
    platform === "win32" && !path.extname(cmd)
      ? [cmd, `${cmd}.exe`, `${cmd}.cmd`, `${cmd}.bat`]
      : [cmd];
  for (const dir of dirs) {
    for (const name of candidates) {
      const full = path.resolve(dir, name);
      if (isExecutable(full, platform)) return full;
    }
  }
  return "";
}

function collectShelfEnvOverrides(pioncPath, repoDir, env, platform, isExecutable) {
  const overrides = {};
  const outDir = path.dirname(pioncPath);
  const shelfRoot = path.dirname(outDir);
  if (!String(env.PION_QBE || "").trim()) {
    const qbe = path.join(outDir, platform === "win32" ? "qbe.exe" : "qbe");
    if (isExecutable(qbe, platform)) overrides.PION_QBE = qbe;
  }
  if (!String(env.PION_RT_LIB || "").trim() && platform !== "win32") {
    const rtLib = path.join(outDir, "libpionrt.a");
    if (hasFile(rtLib)) overrides.PION_RT_LIB = rtLib;
  }
  if (!String(env.PION_STD_DIR || "").trim() && !String(env.PION_SRC || "").trim()) {
    const shelfStd = path.join(shelfRoot, "std", "os", "pion.toml");
    const repoPionDir = path.join(path.resolve(repoDir), "ui", "deps", "pion");
    const repoStd = path.join(repoPionDir, "std", "os", "pion.toml");
    if (hasFile(shelfStd)) overrides.PION_SRC = shelfRoot;
    else if (hasFile(repoStd)) overrides.PION_SRC = repoPionDir;
  }
  return overrides;
}

export function resolvePionc({
  repoDir = rootDir,
  pionRev = "",
  env = process.env,
  homeDir = os.homedir(),
  platform = process.platform,
  isExecutable = defaultIsExecutable,
} = {}) {
  const rev = String(pionRev || readPinnedPionRev(repoDir) || "").trim().toLowerCase();
  const shortSha = PION_REV_RE.test(rev) ? rev.slice(0, 10) : "";
  const explicit = String(env.PIONC || "").trim();
  if (explicit) {
    const hasSep = explicit.includes("/") || explicit.includes("\\");
    if (hasSep) {
      const resolved = path.resolve(explicit);
      if (isExecutable(resolved, platform)) {
        return {
          pionc: resolved,
          source: "env:PIONC",
          pionRev: rev,
          envOverrides: collectShelfEnvOverrides(resolved, repoDir, env, platform, isExecutable),
        };
      }
      return {
        pionc: null,
        source: null,
        pionRev: rev,
        envOverrides: {},
        error: `PIONC=${JSON.stringify(explicit)} does not point to an executable file`,
      };
    }
    const found = findInPath(explicit, env, platform, isExecutable);
    if (found) {
      return { pionc: found, source: "env:PIONC", pionRev: rev, envOverrides: {} };
    }
    return {
      pionc: null,
      source: null,
      pionRev: rev,
      envOverrides: {},
      error: `PIONC=${JSON.stringify(explicit)} was not found in PATH`,
    };
  }

  if (shortSha && homeDir) {
    const shelfBase = path.join(homeDir, ".cache", "shelf");
    const binNames = platform === "win32" ? ["pionc_win_s3.exe", "pionc.exe", "pionc2"] : ["pionc2", "pionc"];
    const prefixes = [...new Set([rev.slice(0, 10), rev.slice(0, 8), rev])];
    for (const suffix of ["-prebuilt", ""]) {
      for (const prefix of prefixes) {
        for (const bin of binNames) {
          const candidate = path.join(shelfBase, `pion-${prefix}${suffix}`, "out", bin);
          if (isExecutable(candidate, platform)) {
            return {
              pionc: candidate,
              source: suffix === "-prebuilt" ? "shelf:prebuilt" : "shelf:local",
              pionRev: rev,
              envOverrides: collectShelfEnvOverrides(candidate, repoDir, env, platform, isExecutable),
            };
          }
        }
      }
    }
  }

  const fromPath = findInPath("pionc", env, platform, isExecutable);
  if (fromPath) {
    return { pionc: fromPath, source: "PATH", pionRev: rev, envOverrides: {} };
  }

  return { pionc: null, source: null, pionRev: rev, envOverrides: {} };
}

export function requirePionc(opts = {}) {
  const res = resolvePionc(opts);
  if (res.pionc) return res;
  const rev = res.pionRev || "<PION_REV>";
  const shortSha = PION_REV_RE.test(res.pionRev || "") ? res.pionRev.slice(0, 10) : "<short-sha>";
  const platform = opts.platform || process.platform;
  const target =
    platform === "darwin" ? "darwin-arm64" : platform === "win32" ? "windows-x86_64" : "linux-x86_64";
  const binName = platform === "win32" ? "pionc_win_s3.exe" : "pionc2";
  const fetchScript = path.join(path.resolve(opts.repoDir || rootDir), ".github", "scripts", "fetch-prebuilt-pion.sh");
  const shelfDir = `$HOME/.cache/shelf/pion-${shortSha}-prebuilt`;
  const detail = res.error
    ? res.error
    : `no executable pionc found in PIONC, ~/.cache/shelf/pion-${shortSha}-prebuilt/out/${binName}, ~/.cache/shelf/pion-${shortSha}/out/${binName}, or PATH`;
  throw new Error(
    `Missing usable pionc toolchain for pinned PION_REV=${rev}: ${detail}. ` +
      `Recover outside the repo checkout: \`tmp=$(mktemp -d) && (cd "$tmp" && PION_REV=${rev} bash "${fetchScript}" ${target}) && mkdir -p "$HOME/.cache/shelf" && mv "$tmp/.pion" "${shelfDir}" && rmdir "$tmp"\` ` +
      `or export \`PIONC="<abs-path>/out/${binName}"\`.`,
  );
}
