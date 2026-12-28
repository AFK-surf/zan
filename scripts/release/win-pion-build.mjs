// Builds one of Zan's Pion Windows executables with the release version in the
// VERSIONINFO that updater/pion/res links in next to the Zan icon.
//
// pionc compiles the package's .rc with the files beside it, so the version
// is a file there (zan_version.rci). Each build writes it in a throwaway copy
// of updater/pion: the checkout is never written to, and two builds of
// different versions from one checkout cannot see each other's version.
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const pionDir = path.resolve(scriptDir, "..", "..", "updater", "pion");

// zan_version.rci for a Zan version, as Go's winres reads one: the numeric
// core becomes FILEVERSION a,b,c,0 and the whole version the string values.
export function versionRci(version) {
  const match = /^(\d+)\.(\d+)\.(\d+)(-[0-9A-Za-z.-]+)?$/.exec(version);
  if (!match || match.slice(1, 4).some((part) => Number(part) > 0xffff)) {
    throw new Error(`version ${JSON.stringify(version)} is not semver`);
  }
  const [major, minor, patch] = match.slice(1, 4).map(Number);
  return `#define ZAN_VERSION_BIN ${major},${minor},${patch},0\n#define ZAN_VERSION_STR "${version}"\n`;
}

// pkg is a package directory under updater/pion, such as "launcher".
export function buildWinPionExe({ pkg, out, version, pionc = process.env.PIONC || "pionc", run = execFileSync }) {
  const rci = versionRci(version);
  const target = path.resolve(out);
  const work = fs.mkdtempSync(path.join(os.tmpdir(), "zan-win-pion-"));
  try {
    const copy = path.join(work, "updater", "pion");
    fs.cpSync(pionDir, copy, { recursive: true });
    fs.mkdirSync(path.join(work, "scripts", "release"), { recursive: true });
    fs.copyFileSync(path.join(scriptDir, "zan.ico"), path.join(work, "scripts", "release", "zan.ico"));
    fs.writeFileSync(path.join(copy, "res", "zan_version.rci"), rci);
    // pionc creates the output exclusively when a package links resources.
    fs.rmSync(target, { force: true });
    fs.mkdirSync(path.dirname(target), { recursive: true });
    run(pionc, ["build", "--locked", path.join(copy, pkg), "-o", target], { stdio: "inherit" });
  } finally {
    fs.rmSync(work, { recursive: true, force: true });
  }
}

// Builds a Pion package for this host, in place: by default a package under
// updater/pion (the release tool ".", or the macOS updater "updater"), or any
// explicit package directory via `pkgDir` (such as sync/pion for zan-sync).
// Windows VERSIONINFO resources only matter to buildWinPionExe.
export function buildPionTool({
  pkg = ".",
  pkgDir,
  out,
  debug = false,
  pionc,
  run = execFileSync,
  stdio = "inherit",
  env,
}) {
  const target = path.resolve(out);
  fs.rmSync(target, { force: true });
  fs.mkdirSync(path.dirname(target), { recursive: true });
  const resolvedPionc = pionc || env?.PIONC || process.env.PIONC || "pionc";
  const runOpts = env ? { stdio, env } : { stdio };
  const resolvedPkgDir = pkgDir ? path.resolve(pkgDir) : path.join(pionDir, pkg);
  // Optimize the compression tool only. Helper programs (updater, sync) ship in the app bundle.
  const profile = !pkgDir && pkg === "." && !debug ? ["--release"] : [];
  run(resolvedPionc, ["build", "--locked", ...profile, resolvedPkgDir, "-o", target], runOpts);
  return target;
}

const USAGE = "usage: node scripts/release/win-pion-build.mjs <package> <version> <out.exe>\n" +
  "       node scripts/release/win-pion-build.mjs --tool <package> <out> [--debug]   (buildPionTool: in place, no version)";

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const argv = process.argv.slice(2);
  if (argv[0] === "--tool") {
    const [, pkg, out] = argv;
    const debug = argv.length === 4 && argv[3] === "--debug";
    if (!pkg || !out || (argv.length !== 3 && !debug)) {
      console.error(USAGE);
      process.exit(2);
    }
    buildPionTool({ pkg, out, debug });
  } else {
    const [pkg, version, out] = argv;
    if (!pkg || !version || !out) {
      console.error(USAGE);
      process.exit(2);
    }
    buildWinPionExe({ pkg, out, version });
  }
}
