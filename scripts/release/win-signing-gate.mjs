#!/usr/bin/env node
/**
 * The one rule for when release.yml must have Authenticode-signed Windows artifacts, used by the Windows
 * build job (also for whether it enters the `release` environment, where the credentials are) and by the
 * reuse_run_id path of the publish job:
 *   node scripts/release/win-signing-gate.mjs required           writes required=true|false
 *   node scripts/release/win-signing-gate.mjs build              decides sign / unsigned smoke for this build
 *   node scripts/release/win-signing-gate.mjs reuse <jobs.json>  checks the jobs of the run being reused
 *
 * Environment: GITHUB_EVENT_NAME, INPUT_PUBLISH_RELEASE, INPUT_REQUIRE_WIN_SIGNING, and for `build`
 * CERTUM_SIMPLYSIGN_USER and CERTUM_SIMPLYSIGN_TOTP_SECRET; `required` and `build` write to GITHUB_OUTPUT.
 */
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

export const WINDOWS_JOB = "Windows x64 (Native GPU UI + Installer + Portable Zip)";
export const SIGNATURE_CHECK_STEP = "Verify Authenticode signatures of Setup.exe and the installed files";

// release.yml starts from a v* tag push or by hand; a tag has no inputs and always publishes.
export function winSigningRequired(env = process.env) {
  return (
    env.GITHUB_EVENT_NAME === "push" ||
    env.INPUT_PUBLISH_RELEASE === "true" ||
    env.INPUT_REQUIRE_WIN_SIGNING === "true"
  );
}

export function buildSigning(env = process.env) {
  const user = Boolean((env.CERTUM_SIMPLYSIGN_USER || "").trim());
  const secret = Boolean((env.CERTUM_SIMPLYSIGN_TOTP_SECRET || "").trim());
  if (user && secret) return { sign: true };
  if (user || secret) {
    throw new Error("only one of CERTUM_SIMPLYSIGN_USER / CERTUM_SIMPLYSIGN_TOTP_SECRET is set in the 'release' environment.");
  }
  if (winSigningRequired(env)) {
    throw new Error(
      "this run publishes (or sets require_win_signing), but the 'release' environment secrets CERTUM_SIMPLYSIGN_USER and CERTUM_SIMPLYSIGN_TOTP_SECRET are not set: refusing unsigned Windows artifacts.",
    );
  }
  return { sign: false };
}

export function assertReusedRunSigned(jobs, env = process.env) {
  if (!winSigningRequired(env)) return;
  const job = (jobs?.jobs || []).find((j) => j.name === WINDOWS_JOB);
  const step = (job?.steps || []).find((s) => s.name === SIGNATURE_CHECK_STEP);
  if (step?.conclusion !== "success") {
    throw new Error(
      `the reused run's Windows step '${SIGNATURE_CHECK_STEP}' concluded '${step?.conclusion ?? "missing"}', not 'success': refusing unsigned Windows artifacts.`,
    );
  }
}

if (process.argv[1] && fs.realpathSync(path.resolve(process.argv[1])) === fileURLToPath(import.meta.url)) {
  const [mode, file] = process.argv.slice(2);
  try {
    if (mode === "required") {
      const required = winSigningRequired();
      if (process.env.GITHUB_OUTPUT) fs.appendFileSync(process.env.GITHUB_OUTPUT, `required=${required}\n`);
      console.log(`Signed Windows artifacts required: ${required}.`);
    } else if (mode === "build") {
      const { sign } = buildSigning();
      if (process.env.GITHUB_OUTPUT) fs.appendFileSync(process.env.GITHUB_OUTPUT, `enabled=${sign ? "1" : "0"}\n`);
      console.log(
        sign
          ? "Windows Authenticode signing: enabled (Certum SimplySign)."
          : "::warning title=Unsigned Windows build::The Certum SimplySign secrets are not set: the Windows binaries and Setup.exe are not Authenticode-signed.",
      );
    } else if (mode === "reuse" && file) {
      assertReusedRunSigned(JSON.parse(fs.readFileSync(file, "utf8")));
      console.log(winSigningRequired() ? "The reused run verified its Windows signatures." : "Windows signing is not required for this run.");
    } else {
      throw new Error("Usage: node scripts/release/win-signing-gate.mjs required | build | reuse <jobs.json>");
    }
  } catch (err) {
    console.error(`ERROR: ${err.message}`);
    process.exit(1);
  }
}
