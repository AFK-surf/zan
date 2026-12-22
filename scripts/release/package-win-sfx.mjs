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
//     [--ui <zan-setup-ui.exe>] [--scope machine] [--packer <zan-release-tool.exe>] [--stub <zan-setup.exe>]
//     [--require-signing | --skip-signing]
//
// --scope machine builds the per-machine installer (updater/pion/setup/machine:
// %ProgramFiles%\Zan); without it the per-user one.
//
// --packer and --stub hand in binaries the caller already built, so a run that packs several installers
// builds them once: the packer is the release tool (updater/pion, buildPionTool), the stub what
// buildWinPionExe makes of setup (or setup/machine) at this --version. Either must exist; neither skips the
// signing or the --verify read-back below. Without them both are built here, as for a release.
import { spawn } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { createWinSigner, CREDENTIAL_ENV_KEYS } from "./sign-win.mjs";
import { buildPionTool, buildWinPionExe } from "./win-pion-build.mjs";

const UNSIGNED = { enabled: false, async signFiles() {} };

function runAsync(cmd, args, opts = {}) {
  return new Promise((resolve, reject) => {
    const child = spawn(cmd, args, { stdio: "inherit", ...opts });
    child.on("error", reject);
    child.on("close", (code, signal) => {
      if (code === 0 && !signal) resolve();
      else reject(new Error(`${cmd} ${args.join(" ")} exited with code ${code ?? "null"} (signal ${signal ?? "none"})`));
    });
  });
}

/**
 * Packs `src` into the installer `outPath`, which exists afterwards only if it could be read back the way
 * its own stub reads it. `signer` is a createWinSigner() result; `tools` replaces the Pion builds and the
 * packer in tests. `packerExe` and `stubExe` are prebuilt binaries to use instead of building them.
 */
export async function packWinSfx({ src, version, outPath, uiExe = "", scope = "user", signer = UNSIGNED, tools = {}, packerExe = undefined, stubExe: givenStubExe = undefined }) {
  // An installer of an earlier run must not pass for this one's if anything below fails.
  fs.rmSync(outPath, { force: true });
  // A prebuilt binary that is not there (or given as nothing) is an error, never a reason to build one or to
  // pack without it.
  for (const [flag, file] of [["--packer", packerExe], ["--stub", givenStubExe]]) {
    if (file !== undefined && (typeof file !== "string" || !file || !fs.statSync(file, { throwIfNoEntry: false })?.isFile())) {
      throw new Error(`packWinSfx: ${flag} ${typeof file === "string" && file ? file : JSON.stringify(file)} is not a file`);
    }
  }
  if (scope !== "user" && scope !== "machine") {
    throw new Error(`packWinSfx: unknown installer scope ${JSON.stringify(scope)} (expected "user" or "machine")`);
  }
  // pionc and the packer inherit this environment; only the signer may hold the credentials.
  const exposed = CREDENTIAL_ENV_KEYS.filter((key) => process.env[key] !== undefined);
  if (exposed.length > 0) {
    throw new Error(`packWinSfx starts pionc and the packer from this environment: take ${exposed.join(", ")} out of it first.`);
  }
  const run = { buildPionTool, buildWinPionExe, ...tools };
  const runPacker = tools.execFileSync
    ? (cmd, args, opts) => Promise.resolve(tools.execFileSync(cmd, args, opts))
    : runAsync;
  const tmpDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-sfx-pack-"));
  try {
    const stubExe = givenStubExe || path.join(tmpDir, "zan-setup.exe");
    // The release tool is updater/pion under this name; `setup-pack` is its packer. It ships nothing of its
    // own and links no resources, so it is built in place, without a version.
    const packBin = packerExe || path.join(tmpDir, process.platform === "win32" ? "zan-release-tool.exe" : "zan-release-tool");

    if (!givenStubExe) run.buildWinPionExe({ pkg: scope === "machine" ? "setup/machine" : "setup", out: stubExe, version });
    if (!packerExe) run.buildPionTool({ pkg: ".", out: packBin });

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
    await runPacker(packBin, ["setup-pack", ...packArgs], { stdio: "inherit" });
    await signer.signFiles([outPath]);
    // The signature sits behind the trailer the stub looks for: read the finished file back as the stub will.
    await runPacker(packBin, ["setup-pack", "--verify", outPath, "--version", version, ...(signer.enabled ? ["--require-signature"] : [])], {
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
  const out = { src: "", version: "", outPath: "", uiExe: "", scope: "user", packerExe: undefined, stubExe: undefined, argError: "" };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a === "--packer" || a === "--stub") {
      // Given, these name a file: a missing or empty value, or the next option in its place, is an error (after
      // the rest is read, so --out is still known and cleared), never the same as leaving the option out.
      const next = argv[i + 1];
      if (next === undefined || next === "" || next.startsWith("--")) {
        out.argError ||= `${a} needs a file`;
        if (next === "") i++;
      } else {
        out[a === "--packer" ? "packerExe" : "stubExe"] = path.resolve(argv[++i]);
      }
      continue;
    }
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
    if (opts.argError) throw new Error(opts.argError);
    if (!opts.src || !opts.version || !opts.outPath) {
      throw new Error(
        "Usage: node scripts/release/package-win-sfx.mjs --src <stagedDir> --version <ver> --out <out.exe> [--ui <zan-setup-ui.exe>] [--scope machine] [--packer <zan-release-tool.exe>] [--stub <zan-setup.exe>] [--require-signing | --skip-signing]",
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
    const { argError: _, ...packOpts } = opts;
    await packWinSfx({ ...packOpts, signer });
  } catch (err) {
    console.error(`ERROR: ${err.message}`);
    process.exit(1);
  }
}
