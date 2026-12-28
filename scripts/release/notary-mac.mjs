// Apple notarization of one file before a deadline: upload once, then wait on that submission id in segments.
// `notarytool submit --wait` has no time limit of its own; when Apple's side is slow or the connection hangs it sits
// until the CI job is cancelled, having printed no submission id.
import { execFileSync, spawnSync } from "node:child_process";
import path from "node:path";

// Runs `xcrun <args>`, killed after hardSec; its stderr is passed on and kept. code is the exit code, 124 when it
// was killed for running out of time: what `notarytool wait` itself exits with when its --timeout is reached, having
// printed a JSON of `id` and `message` with no `status`.
function xcrun(args, hardSec) {
  const r = spawnSync("xcrun", args, {
    encoding: "utf8",
    stdio: ["ignore", "pipe", "pipe"],
    timeout: hardSec * 1000,
    killSignal: "SIGKILL",
  });
  if (r.stderr) process.stderr.write(r.stderr);
  const killed = Boolean(r.error) && r.error.code === "ETIMEDOUT";
  return { stdout: r.stdout || "", stderr: r.stderr || (r.error ? r.error.message : ""), code: killed ? 124 : (r.status ?? 1) };
}

function sleepSync(seconds) {
  if (seconds > 0) execFileSync("/bin/sleep", [String(seconds)], { stdio: "ignore" });
}

function field(json, key) {
  try {
    const v = JSON.parse(json)[key];
    return typeof v === "string" ? v : "";
  } catch {
    return "";
  }
}

// The seconds a run's notarizations may take together: ZAN_MACOS_NOTARY_BUDGET_SEC, 1800 when it is not set. A whole
// number from 1 to 1920 or an error: `Infinity` or `1e309` would take the deadline away, and a typo must not fall back
// to the default unseen. 1920 (32 minutes) is the release job's 45 less the 11 it may need beside the notarizations
// (release.yml), and 2 to spare.
export const NOTARY_BUDGET_MAX_SEC = 1920;
export function notaryBudgetSec(raw) {
  if (raw === undefined || raw === "") return 1800;
  if (!/^[1-9][0-9]*$/.test(raw) || Number(raw) > NOTARY_BUDGET_MAX_SEC) {
    throw new Error(`ZAN_MACOS_NOTARY_BUDGET_SEC must be a whole number of seconds from 1 to ${NOTARY_BUDGET_MAX_SEC}, got "${raw}"`);
  }
  return Number(raw);
}

/**
 * Notarizes targetPath; returns the submission id once Apple accepts it, throws otherwise.
 * Nothing it starts outlives `deadline` (ms on the clock of `now`; by default budgetSec from the call): every xcrun
 * call (`exec(args, hardSec)` giving `{ stdout, stderr, code }`) has a hard limit cut to the time left, and so has
 * every pause. Each wait is
 * `notarytool wait --timeout <segmentSec>` on the same id (killed graceSec later if it hangs), so a slow verdict is
 * never answered by a second upload. Only an upload that yields no id is retried.
 * A wait that ends with no verdict is waited on again when it ran out of time (exit 124, or killed) or exited 0. Any
 * other exit is an error of the tool, not Apple still working: bad credentials, an id Apple does not know, no network.
 * The fourth such exit in a row, 15 s apart, fails with what the tool wrote: about a minute of lost network is ridden
 * out, and an error that will not go away does not hold the job until the deadline.
 */
export function notarize({
  targetPath,
  profile,
  keychain,
  budgetSec = 1800,
  now = Date.now,
  deadline = now() + budgetSec * 1000,
  segmentSec = 120,
  graceSec = 30,
  submitSec = 300,
  exec = xcrun,
  sleep = sleepSync,
  log = console.log,
}) {
  if (!Number.isFinite(deadline)) throw new Error(`Apple notarization: the deadline must be a time, got ${deadline}`);
  const name = path.basename(targetPath);
  const auth = ["--keychain-profile", profile, "--keychain", keychain];
  // Whole seconds left, at most cap: 0 when there is none. Read once for each use, so what is checked is what is used.
  const within = (cap) => Math.max(0, Math.min(cap, Math.floor((deadline - now()) / 1000)));
  const said = (r) => (r.stderr.split("\n").find((l) => l.trim()) || `exit ${r.code}`).trim().slice(0, 300);

  let id = "";
  let why = "";
  for (const pause of [0, 10, 30]) {
    sleep(within(pause));
    const hard = within(submitSec);
    if (!hard) break;
    const r = exec(["notarytool", "submit", targetPath, ...auth, "--output-format", "json"], hard);
    id = field(r.stdout, "id");
    if (id) break;
    why = said(r);
    log(`notarytool submit gave no submission id for ${name} (${why}); retrying...`);
  }
  if (!id) throw new Error(`Apple notarization failed for ${name}: no submission id (${why || "no time left before the deadline"})`);
  log(`notarytool (${name}): submission id ${id}`);

  let status = "";
  let errors = 0;
  for (;;) {
    const hard = within(segmentSec + graceSec);
    if (!hard) {
      throw new Error(
        `Apple notarization of ${name} gave no verdict before the deadline: submission ${id}, last status ` +
          `"${status || "unknown"}" (xcrun notarytool info ${id})`,
      );
    }
    const seg = hard > graceSec ? hard - graceSec : hard;
    const r = exec(["notarytool", "wait", id, ...auth, "--timeout", `${seg}s`, "--output-format", "json"], hard);
    const verdict = field(r.stdout, "status");
    status = verdict || status;
    const failed = !verdict && r.code !== 0 && r.code !== 124;
    log(`notarytool (${name}) ${id}: ${verdict || (failed ? `error, ${said(r)}` : "no verdict yet")}, ${within(Infinity)}s left`);
    if (verdict === "Accepted") return id;
    if (verdict === "Invalid" || verdict === "Rejected") {
      const logSec = within(60);
      if (logSec) log(exec(["notarytool", "log", id, ...auth], logSec).stdout);
      throw new Error(`Apple notarization failed for ${name}: ${verdict} (submission ${id}; xcrun notarytool log ${id})`);
    }
    errors = failed ? errors + 1 : 0;
    if (errors === 4) {
      throw new Error(`Apple notarization of ${name}: notarytool wait failed 4 times in a row on submission ${id}: ${said(r)}`);
    }
    sleep(within(failed ? 15 : 5));
  }
}

// The run's notarizations share one deadline, budgetSec from the first of them: what the app's takes, the DMG's has
// no more. Returns the function that notarizes one file within it.
export function notarizer({ budgetSec, now = Date.now, ...rest }) {
  let deadline;
  return (targetPath) => {
    deadline ??= now() + budgetSec * 1000;
    return notarize({ ...rest, targetPath, now, deadline });
  };
}

// `xcrun stapler staple`, retried as it always was (the ticket can trail the verdict), each try killed after trySec:
// stapler has no time limit of its own either.
export function staple(targetPath, { trySec = 30, exec = xcrun, sleep = sleepSync, log = console.log } = {}) {
  const name = path.basename(targetPath);
  for (const pause of [0, 10, 30, 60]) {
    sleep(pause);
    const r = exec(["stapler", "staple", targetPath], trySec);
    if (r.stdout.trim()) log(r.stdout.trim());
    if (r.code === 0) return;
    log(`stapler staple failed for ${name} (exit ${r.code}); retrying...`);
  }
  throw new Error(`Could not staple notarization ticket to ${name}`);
}
