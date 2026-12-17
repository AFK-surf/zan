#!/usr/bin/env node
// Builds a single-file self-extracting ZANSFX02 Windows installer
// (`Zan-Setup-<version>-win32-x64.exe`) containing:
//   - Pion stub (`zan-setup.exe`, GUI subsystem, updater/pion/setup or setup/machine)
//   - Optional embedded Pion + Invar native GPU UI (`zan-setup-ui.exe`)
//   - Solid tar.zst Zan application payload + SHA-256 verified ZANSFX02 trailer
//
// Without signing the installer is, byte for byte, what this script always built. With a
// signer of sign-win.mjs the payload also carries the stub once more as a complete,
// signed `Uninstall.exe`, the UI is signed before it is packed, and the installer after;
// package-win.mjs passes its own signer. Run directly, the Certum SimplySign credentials
// of sign-win.mjs in the environment turn signing on:
//   node scripts/release/package-win-sfx.mjs --src <stagedDir> --version <ver> --out <out.exe>
//     [--ui <zan-setup-ui.exe>] [--scope machine] [--require-signing | --skip-signing]
//
// --scope machine builds the per-machine installer (updater/pion/setup/machine:
// %ProgramFiles%\Zan, the layout of zan-installer.nsi); without it the per-user one.
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { createWinSigner, CREDENTIAL_ENV_KEYS } from "./sign-win.mjs";
import { buildWinPionExe } from "./win-pion-build.mjs";

const UNSIGNED = { enabled: false, async signFiles() {} };

/**
 * Packs `src` into the installer `outPath`, which exists afterwards only if it could be read back the way
 * its own stub reads it. `signer` is a createWinSigner() result; `tools` replaces the Pion builds and the
 * packer in tests.
 */
export async function packWinSfx({ src, version, outPath, uiExe = "", scope = "user", signer = UNSIGNED, tools = {} }) {
  // An installer of an earlier run must not pass for this one's if anything below fails.
  fs.rmSync(outPath, { force: true });
  if (scope !== "user" && scope !== "machine") {
    throw new Error(`packWinSfx: unknown installer scope ${JSON.stringify(scope)} (expected "user" or "machine")`);
  }
  // pionc and the packer inherit this environment; only the signer may hold the credentials.
  const exposed = CREDENTIAL_ENV_KEYS.filter((key) => process.env[key] !== undefined);
  if (exposed.length > 0) {
    throw new Error(`packWinSfx starts pionc and the packer from this environment: take ${exposed.join(", ")} out of it first.`);
  }
  const run = { buildWinPionExe, execFileSync, ...tools };
  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-sfx-pack-"));
  try {
    const stubExe = path.join(tmpDir, "zan-setup.exe");
    // The release tool is updater/pion under this name; `setup-pack` is its packer.
    const packBin = path.join(tmpDir, process.platform === "win32" ? "zan-release-tool.exe" : "zan-release-tool");

    run.buildWinPionExe({ pkg: scope === "machine" ? "setup/machine" : "setup", out: stubExe, version });
    run.buildWinPionExe({ pkg: ".", out: packBin, version });

    const packArgs = ["--stub", stubExe, "--src", src, "--version", version, "--out", outPath];
    if (!signer.enabled) {
      // The stub is both Zan-Setup-<ver>.exe and, cut out of it at install time, the installed Uninstall.exe.
      if (uiExe) packArgs.push("--ui", uiExe);
    } else {
      // The stub stays unsigned inside the installer, which is signed as a whole. Its signature rewrites header
      // fields in the stub, so the stub can no longer be cut out as the uninstaller: Uninstall.exe is this
      // separate copy, signed on its own and shipped in the payload. The UI is extracted and run at install
      // time, so it is signed too; the caller's file is left as it was.
      const uninstallerExe = path.join(tmpDir, "Uninstall.exe");
      const packedUi = uiExe ? path.join(tmpDir, "zan-setup-ui.exe") : "";
      fs.copyFileSync(stubExe, uninstallerExe);
      if (packedUi) fs.copyFileSync(uiExe, packedUi);
      await signer.signFiles([uninstallerExe, ...(packedUi ? [packedUi] : [])]);
      if (packedUi) packArgs.push("--ui", packedUi);
      packArgs.push("--uninstaller", uninstallerExe);
    }
    run.execFileSync(packBin, ["setup-pack", ...packArgs], { stdio: "inherit" });
    await signer.signFiles([outPath]);
    // The signature sits behind the trailer the stub looks for: read the finished file back as the stub will.
    run.execFileSync(packBin, ["setup-pack", "--verify", outPath, "--version", version, ...(signer.enabled ? ["--require-signature"] : [])], {
      stdio: "inherit",
    });
  } catch (err) {
    // An unsigned or unreadable installer is not left where a finished one was asked for.
    try {
      fs.rmSync(outPath, { force: true });
    } catch (rmErr) {
      err.message += `\n${outPath} could not be removed and is NOT a finished installer: ${rmErr.message}`;
    }
    throw err;
  } finally {
    fs.rmSync(tmpDir, { recursive: true, force: true });
  }
}

function parseArgs(argv) {
  const out = { src: "", version: "", outPath: "", uiExe: "", scope: "user" };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a === "--src" && argv[i + 1]) out.src = path.resolve(argv[++i]);
    else if (a === "--version" && argv[i + 1]) out.version = argv[++i];
    else if (a === "--out" && argv[i + 1]) out.outPath = path.resolve(argv[++i]);
    else if (a === "--ui" && argv[i + 1]) out.uiExe = path.resolve(argv[++i]);
    else if (a === "--scope" && argv[i + 1]) out.scope = argv[++i];
  }
  return out;
}

if (process.argv[1] && fs.realpathSync(path.resolve(process.argv[1])) === fileURLToPath(import.meta.url)) {
  const cliArgs = process.argv.slice(2);
  const opts = parseArgs(cliArgs);
  try {
    // Whatever stops this run, also before packWinSfx is reached (arguments, credentials, Jsign), an installer
    // of an earlier run is not left at --out to pass for this one's.
    if (opts.outPath) fs.rmSync(opts.outPath, { force: true });
    if (!opts.src || !opts.version || !opts.outPath) {
      throw new Error(
        "Usage: node scripts/release/package-win-sfx.mjs --src <stagedDir> --version <ver> --out <out.exe> [--ui <zan-setup-ui.exe>] [--scope machine] [--require-signing | --skip-signing]",
      );
    }
    const signer = createWinSigner({
      requireSigning: cliArgs.includes("--require-signing"),
      skipSigning: cliArgs.includes("--skip-signing"),
    });
    for (const key of CREDENTIAL_ENV_KEYS) {
      delete process.env[key];
    }
    console.log(
      signer.enabled
        ? "Authenticode signing: enabled (Certum SimplySign through Jsign)."
        : `Authenticode signing: skipped (${signer.reason}); the installer will be unsigned.`,
    );
    await packWinSfx({ ...opts, signer });
  } catch (err) {
    console.error(`ERROR: ${err.message}`);
    process.exit(1);
  }
}
