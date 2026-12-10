import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { execFileSync } from "node:child_process";
import { fileURLToPath } from "node:url";
import { notarize, notarizer, notaryBudgetSec, NOTARY_BUDGET_MAX_SEC, staple } from "./notary-mac.mjs";

const ID = "2efe2717-52ef-43a5-96dc-0797e4ca1041";
// What notarytool 1.1.3 prints with --output-format json: after an upload, when a wait's --timeout is reached
// (exit 124, no "status"), and at a verdict.
const UPLOADED = JSON.stringify({ message: "Successfully uploaded file", path: "/stage/Zan-notarize.zip", id: ID });
const TIMED_OUT = JSON.stringify({ id: ID, message: "Timeout of 120 second(s) was reached before processing completed." });
const ACCEPTED = JSON.stringify({ message: "Processing complete", id: ID, status: "Accepted" });

// A fake `xcrun` on a fake clock: `submit` and `wait` answer from the given queues (the last answer repeats), each
// answer being the stdout, the exit code (0 unless given), the stderr, and the seconds the call takes: "timeout" = what
// `--timeout` asked for, "hang" = until the hard limit kills it (reported as 124, as the real wrapper does).
function harness({ submits = [{ out: UPLOADED, took: 20 }], waits }) {
  const calls = [];
  const lines = [];
  let clock = 1_000_000;
  const next = (q) => (q.length > 1 ? q.shift() : q[0]);
  const exec = (args, hardSec) => {
    calls.push({ verb: args[1], args, hardSec });
    if (calls.length > 50) throw new Error("fake xcrun: more than 50 calls");
    if (args[1] === "log") {
      clock += hardSec * 1000;
      return { stdout: '{"issues":[{"message":"The signature of the binary is invalid."}]}', stderr: "", code: 0 };
    }
    const a = next(args[1] === "submit" ? submits : waits);
    const asked = args.includes("--timeout") ? parseInt(args[args.indexOf("--timeout") + 1], 10) : 0;
    clock += (a.took === "timeout" ? asked : a.took === "hang" ? hardSec : a.took) * 1000;
    return { stdout: a.out, stderr: a.err || "", code: a.took === "hang" ? 124 : a.code || 0 };
  };
  const run = (opts = {}) =>
    notarize({
      targetPath: "/stage/Zan-notarize.zip",
      profile: "AFK-Profile",
      keychain: "/tmp/afk.keychain-db",
      exec,
      sleep: (s) => { clock += s * 1000; },
      now: () => clock,
      log: (l) => lines.push(String(l)),
      ...opts,
    });
  const of = (verb) => calls.filter((c) => c.verb === verb);
  return { run, of, calls, lines, elapsed: () => (clock - 1_000_000) / 1000 };
}

const timedOut = { out: TIMED_OUT, code: 124, took: "timeout" };
const unknownId = { out: "", code: 69, err: "Error: Submission does not exist or does not belong to your team.\n  id: x\n", took: 2 };
const accepted = { out: ACCEPTED, took: 40 };
const timeouts = (h) => h.of("wait").map((c) => c.args[c.args.indexOf("--timeout") + 1]);

test("accepted in the first segment: one upload without --wait, its id printed, one bounded wait on that id", () => {
  const h = harness({ waits: [accepted] });
  assert.equal(h.run(), ID);
  assert.equal(h.of("submit").length, 1);
  assert.ok(!h.of("submit")[0].args.includes("--wait"), "the upload must not wait for the verdict");
  assert.equal(h.of("submit")[0].hardSec, 300);
  assert.ok(h.lines.some((l) => l.includes(`submission id ${ID}`)), "the submission id is printed before any wait");
  assert.equal(h.of("wait").length, 1);
  const w = h.of("wait")[0];
  assert.deepEqual(w.args.slice(0, 3), ["notarytool", "wait", ID]);
  assert.equal(w.args[w.args.indexOf("--timeout") + 1], "120s");
  assert.equal(w.hardSec, 150);
  assert.deepEqual(w.args.slice(3, 7), ["--keychain-profile", "AFK-Profile", "--keychain", "/tmp/afk.keychain-db"]);
});

test("first segment times out (no status in the output), second is accepted: the same id again, one upload", () => {
  const h = harness({ waits: [timedOut, accepted] });
  assert.equal(h.run(), ID);
  assert.deepEqual(h.calls.map((c) => c.verb), ["submit", "wait", "wait"]);
  assert.deepEqual(h.of("wait").map((c) => c.args[2]), [ID, ID]);
  assert.ok(h.lines.some((l) => l.includes("no verdict yet") && l.includes("s left")), "what a timed-out segment ended with is printed");
});

test("a segment that ends with no output at all is waited on again, not treated as a verdict", () => {
  const h = harness({ waits: [{ out: "", code: 124, took: "timeout" }, accepted] });
  assert.equal(h.run(), ID);
  assert.deepEqual(h.calls.map((c) => c.verb), ["submit", "wait", "wait"]);
});

test("budget used up: fails with the submission id, at the deadline and not after it, after one upload", () => {
  const h = harness({ waits: [{ out: JSON.stringify({ id: ID, status: "In Progress" }), took: "timeout" }] });
  assert.throws(() => h.run({ budgetSec: 300 }), (err) => {
    assert.match(err.message, /no verdict before the deadline/);
    assert.ok(err.message.includes(`submission ${ID}`), "the error names the submission");
    assert.ok(err.message.includes(`notarytool info ${ID}`), "the error says how to look the submission up");
    assert.match(err.message, /In Progress/);
    return true;
  });
  assert.equal(h.of("submit").length, 1);
  assert.equal(h.elapsed(), 300);
  // 20 s upload, then 120 s + 5 s pause twice: 30 s are left, all of them for the third wait
  assert.deepEqual(timeouts(h), ["120s", "120s", "30s"]);
  assert.deepEqual(h.of("wait").map((c) => c.hardSec), [150, 150, 30]);
});

test("waits whose process hangs are killed inside the budget, hard limits included", () => {
  const h = harness({ waits: [{ out: "", took: "hang" }] });
  assert.throws(() => h.run({ budgetSec: 800 }), new RegExp(`no verdict before the deadline: submission ${ID}`));
  assert.equal(h.of("submit").length, 1);
  assert.equal(h.elapsed(), 800);
  // 20 + 5 x (150 + 5) = 795: the sixth wait has the 5 s that are left; being killed is not counted as a failure
  assert.deepEqual(h.of("wait").map((c) => c.hardSec), [150, 150, 150, 150, 150, 5]);
});

test("the deadline can be shared: a second notarization only has what the first left", () => {
  const first = harness({ waits: [timedOut, accepted] }); // 20 + 120 + 5 + 40 = 185 s
  const deadline = 1_000_000 + 400_000;
  assert.equal(first.run({ deadline }), ID);
  assert.equal(first.elapsed(), 185);
  const second = harness({ waits: [timedOut] });
  assert.throws(() => second.run({ deadline: deadline - 185_000 }), /no verdict before the deadline/);
  assert.equal(second.elapsed(), 215);
});

test("Invalid: fails at once with the status and id, and fetches the log of that id", () => {
  const h = harness({ waits: [{ out: JSON.stringify({ id: ID, status: "Invalid" }), took: 30 }] });
  assert.throws(() => h.run(), new RegExp(`Zan-notarize\\.zip: Invalid \\(submission ${ID}; xcrun notarytool log ${ID}\\)`));
  assert.equal(h.of("wait").length, 1);
  assert.deepEqual(h.of("log").map((c) => [c.args[2], c.hardSec]), [[ID, 60]]);
  assert.ok(h.lines.some((l) => l.includes("The signature of the binary is invalid.")), "the log is printed");
});

test("Invalid arriving at the end of the budget: its log fetch gets only the time left, none when there is none", () => {
  const late = (took, budgetSec) => {
    const h = harness({ waits: [{ out: JSON.stringify({ id: ID, status: "Invalid" }), took }] });
    assert.throws(() => h.run({ budgetSec }), /Invalid \(submission/);
    return h;
  };
  const some = late(100, 140); // 20 + 100: 20 s left
  assert.deepEqual(some.of("log").map((c) => c.hardSec), [20]);
  assert.equal(some.elapsed(), 140);
  const none = late("hang", 140); // 20 + 120: nothing left
  assert.equal(none.of("log").length, 0);
  assert.equal(none.elapsed(), 140);
});

test("a wait that fails outright (not a timeout) four times in a row ends the run with what the tool said", () => {
  const h = harness({ waits: [unknownId] });
  assert.throws(() => h.run(), new RegExp(`wait failed 4 times in a row on submission ${ID}: Error: Submission does not exist`));
  assert.equal(h.of("submit").length, 1);
  assert.equal(h.of("wait").length, 4);
  assert.equal(h.elapsed(), 20 + 4 * 2 + 3 * 15); // long before the 1800 s budget
  assert.ok(h.lines.some((l) => l.includes("error, Error: Submission does not exist")), "each failure is printed");
});

test("three failures in a row are ridden out, and a timed-out segment between failures starts the count again", () => {
  const h = harness({ waits: [unknownId, unknownId, unknownId, timedOut, unknownId, unknownId, unknownId, accepted] });
  assert.equal(h.run(), ID);
  assert.equal(h.of("submit").length, 1);
  assert.equal(h.of("wait").length, 8);
});

test("an upload that yields no id is retried; three such uploads fail before any wait, with what the tool said", () => {
  const refused = { out: "", code: 1, err: "Error: HTTP status code: 401. Invalid credentials.\n", took: 5 };
  const h = harness({ submits: [refused, { out: UPLOADED, took: 20 }], waits: [accepted] });
  assert.equal(h.run(), ID);
  assert.equal(h.of("submit").length, 2);

  const dead = harness({ submits: [refused], waits: [accepted] });
  assert.throws(() => dead.run(), /no submission id \(Error: HTTP status code: 401\. Invalid credentials\.\)/);
  assert.equal(dead.of("submit").length, 3);
  assert.equal(dead.of("wait").length, 0);
});

// The four cases of this change's first review, as written there, with the fake `exec` answering in the shape the
// module now asks for ({ stdout, stderr, code }; a call that ran out of time is code 124).
const answer = (stdout, code = 0) => ({ stdout, stderr: "", code });
const review = { targetPath: "Zan.zip", profile: "review", keychain: "unused", log() {} };
const RID = "00000000-0000-0000-0000-000000000001";

test("review: a submit never receives a zero Node timeout across a clock tick", () => {
  // budget 10 s; the clock reads 0, 0, 9.000 s, 9.001 s, then 10 s: one second is left at the first upload
  const reads = [0, 0, 9000, 9001];
  const hardLimits = [];
  assert.throws(() => notarize({
    ...review, budgetSec: 10,
    now: () => reads.shift() ?? 10000,
    sleep() {},
    exec(_args, hardSec) {
      hardLimits.push(hardSec);
      return answer("", 1);
    },
  }), /no submission id/);
  assert.deepEqual(hardLimits, [1]);
});

function lateResponse(finalStatus) {
  let seconds = 0;
  const budgetSec = 480;
  const calls = [];
  assert.throws(() => notarize({
    ...review, budgetSec,
    now: () => seconds * 1000,
    sleep: (s) => { seconds += s; },
    exec(args, hardSec) {
      const verb = args[1];
      calls.push([verb, hardSec]);
      if (calls.length > 50) throw new Error("more than 50 calls");
      if (verb === "submit") {
        seconds += 10;
        return answer(JSON.stringify({ id: RID }));
      }
      seconds += hardSec;
      if (verb === "wait" && finalStatus && seconds >= budgetSec) {
        return answer(JSON.stringify({ id: RID, status: finalStatus }));
      }
      return answer("", 124);
    },
  }), finalStatus ? /Invalid \(submission/ : /no verdict before the deadline/);
  return { seconds, calls };
}

test("review: a wait whose process hangs fits the remaining 480s budget", () => {
  const result = lateResponse();
  assert.equal(result.seconds, 480, JSON.stringify(result));
});

test("review: a late Invalid response and its diagnostic log fit the same budget", () => {
  const result = lateResponse("Invalid");
  assert.equal(result.seconds, 480, JSON.stringify(result));
  assert.ok(!result.calls.some(([verb]) => verb === "log"), "no time is left for the log");
});

test("review: a wait timeout envelope without a status continues on the original id", () => {
  const verbs = [];
  let seconds = 0;
  const result = notarize({
    ...review, budgetSec: 480,
    now: () => seconds * 1000,
    sleep: (s) => { seconds += s; },
    exec(args) {
      verbs.push(args[1]);
      if (args[1] === "submit") return answer(JSON.stringify({ id: RID, message: "Successfully uploaded file", path: "Zan.zip" }));
      assert.equal(args[2], RID);
      if (verbs.length === 2) {
        seconds += 120;
        return answer(JSON.stringify({ id: RID, message: "Timeout of 120 second(s) was reached before processing completed." }), 124);
      }
      return answer(JSON.stringify({ id: RID, message: "Processing complete", status: "Accepted" }));
    },
  });
  assert.equal(result, RID);
  assert.deepEqual(verbs, ["submit", "wait", "wait"]);
});

// The real wrapper around spawnSync, with a stand-in `xcrun` first on PATH. It answers the way notarytool 1.1.3
// does, and only when asked for JSON; each call is appended to $FAKE_XCRUN_DIR/calls.
function withFakeXcrun(fn) {
  const dir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-notary-test-"));
  fs.writeFileSync(
    path.join(dir, "xcrun"),
    `#!/bin/sh
echo "$*" >> "$FAKE_XCRUN_DIR/calls"
if [ "$1" = stapler ]; then
  if [ "$FAKE_XCRUN_MODE" = hang ]; then exec sleep 20; fi
  echo "The staple and validate action worked!"; exit 0
fi
case " $* " in *" --output-format json "*) ;; *) echo "id: ${ID}"; echo "status: Accepted"; exit 0 ;; esac
case "$2" in
  submit) echo '${UPLOADED}' ;;
  wait)
    n=$(grep -c ' wait ' "$FAKE_XCRUN_DIR/calls")
    if [ "$FAKE_XCRUN_MODE" = hang ]; then exec sleep 20; fi
    if [ "$FAKE_XCRUN_MODE" = gone ]; then echo "Error: Submission does not exist or does not belong to your team." >&2; exit 69; fi
    if [ "$FAKE_XCRUN_MODE" = verdict-and-error ]; then echo '${ACCEPTED}'; exit 1; fi
    if [ "$n" = 1 ]; then echo '${TIMED_OUT}'; exit 124; fi
    echo '${ACCEPTED}' ;;
esac
`,
    { mode: 0o755 },
  );
  const saved = { PATH: process.env.PATH, FAKE_XCRUN_DIR: process.env.FAKE_XCRUN_DIR, FAKE_XCRUN_MODE: process.env.FAKE_XCRUN_MODE };
  process.env.PATH = `${dir}${path.delimiter}${saved.PATH}`;
  process.env.FAKE_XCRUN_DIR = dir;
  try {
    return fn(() => fs.readFileSync(path.join(dir, "calls"), "utf8").trim().split("\n").map((l) => l.split(" ")[1]));
  } finally {
    for (const [k, v] of Object.entries(saved)) {
      if (v === undefined) delete process.env[k];
      else process.env[k] = v;
    }
    fs.rmSync(dir, { recursive: true, force: true });
  }
}

const unix = { skip: process.platform === "win32" };
// (a pause that fails the test after 20 rounds, so that a loop that never ends is a failure and not a hung job)
const pauses = () => {
  let n = 0;
  return () => { if (++n > 20) throw new Error("more than 20 rounds"); };
};

test("through the real wrapper: a wait that exits 124 with no status is followed by a wait on the same id", unix, () => {
  withFakeXcrun((verbs) => {
    const lines = [];
    const got = notarize({ targetPath: "/stage/Zan-notarize.zip", profile: "p", keychain: "k", budgetSec: 30, sleep: pauses(), log: (l) => lines.push(String(l)) });
    assert.equal(got, ID);
    assert.deepEqual(verbs(), ["submit", "wait", "wait"]);
    assert.ok(lines.some((l) => l.includes("no verdict yet")));
  });
});

test("through the real wrapper: a wait that hangs is killed, and the budget ends the run with the id", unix, () => {
  withFakeXcrun(() => {
    process.env.FAKE_XCRUN_MODE = "hang";
    // (counted here, from what notarize() prints: a child killed after 1 s may not have got as far as its record)
    const lines = [];
    const t0 = Date.now();
    assert.throws(
      () => notarize({ targetPath: "/stage/Zan-notarize.zip", profile: "p", keychain: "k", budgetSec: 6, segmentSec: 1, graceSec: 0, sleep: pauses(), log: (l) => lines.push(String(l)) }),
      new RegExp(`no verdict before the deadline: submission ${ID}`),
    );
    const took = (Date.now() - t0) / 1000;
    assert.ok(took < 20, `took ${took}s of a 6s budget`);
    assert.equal(lines.filter((l) => l.includes("submission id")).length, 1, "one upload");
    assert.equal(lines.filter((l) => l.includes("submit gave no submission id")).length, 0, "the upload was not retried");
    assert.ok(lines.filter((l) => l.includes("no verdict yet")).length >= 4, "killed waits are waited on again, however many");
  });
});

test("through the real wrapper: the exit code and stderr of a wait that fails outright reach the error", unix, () => {
  withFakeXcrun((verbs) => {
    process.env.FAKE_XCRUN_MODE = "gone";
    assert.throws(
      () => notarize({ targetPath: "/stage/Zan-notarize.zip", profile: "p", keychain: "k", budgetSec: 30, sleep: pauses(), log() {} }),
      new RegExp(`wait failed 4 times in a row on submission ${ID}: Error: Submission does not exist`),
    );
    assert.deepEqual(verbs(), ["submit", "wait", "wait", "wait", "wait"]);
  });
});

test("through the real wrapper: a verdict printed by a wait that then exits non-zero is still the verdict", unix, () => {
  withFakeXcrun((verbs) => {
    process.env.FAKE_XCRUN_MODE = "verdict-and-error";
    assert.equal(notarize({ targetPath: "/stage/Zan-notarize.zip", profile: "p", keychain: "k", budgetSec: 30, sleep: pauses(), log() {} }), ID);
    assert.deepEqual(verbs(), ["submit", "wait"]);
  });
});

test("the budget is a whole number of seconds up to the release job's room for it, or an error: never unbounded, never a silent default", () => {
  assert.equal(notaryBudgetSec(undefined), 1800);
  assert.equal(notaryBudgetSec(""), 1800);
  assert.equal(notaryBudgetSec("600"), 600);
  assert.equal(NOTARY_BUDGET_MAX_SEC, 1920);
  assert.equal(notaryBudgetSec("1920"), 1920);
  for (const bad of ["Infinity", "1e309", "1e3", "1921", "999999999999999999999", "0", "-5", "12.5", "0x10", " 600", "600s", "abc", "NaN"]) {
    assert.throws(() => notaryBudgetSec(bad), /ZAN_MACOS_NOTARY_BUDGET_SEC must be a whole number of seconds from 1 to 1920, got "/, `accepted ${JSON.stringify(bad)}`);
  }
});

test("a deadline that is not a time is refused before anything is uploaded", () => {
  for (const deadline of [Infinity, NaN]) {
    const h = harness({ waits: [timedOut] });
    assert.throws(() => h.run({ deadline }), /the deadline must be a time/);
    assert.equal(h.calls.length, 0);
  }
  const h = harness({ waits: [timedOut] });
  assert.throws(() => h.run({ budgetSec: Infinity }), /the deadline must be a time/);
  assert.equal(h.calls.length, 0);
});

test("package-mac.mjs exits at once on a budget it cannot use, before it builds or signs anything", { skip: process.platform !== "darwin" }, () => {
  const script = fileURLToPath(new URL("./package-mac.mjs", import.meta.url));
  for (const bad of ["Infinity", "1e309", "9000"]) {
    assert.throws(
      () => execFileSync(process.execPath, [script, "--skip-build", "--skip-dmg"], { env: { ...process.env, ZAN_MACOS_NOTARY_BUDGET_SEC: bad }, encoding: "utf8", stdio: "pipe", timeout: 20000 }),
      (err) => err.status === 1 && /ERROR: ZAN_MACOS_NOTARY_BUDGET_SEC must be a whole number of seconds from 1 to 1920/.test(err.stderr),
      `ran with ${bad}`,
    );
  }
});

// The two notarizations of a run, as package-mac.mjs makes them: one `notarizer`, called for the app and then the DMG.
function run2({ budgetSec, app, between = 0, dmg = [] }) {
  let clock = 5_000_000;
  const calls = [];
  let answers = app;
  const file = notarizer({
    profile: "p", keychain: "k", budgetSec, log() {},
    now: () => clock,
    sleep: (s) => { clock += s * 1000; },
    exec(args, hardSec) {
      calls.push({ file: path.basename(args[1] === "submit" ? args[2] : "") || calls.at(-1).file, verb: args[1], hardSec });
      if (calls.length > 50) throw new Error("more than 50 calls");
      const a = answers.length > 1 ? answers.shift() : answers[0];
      clock += (a.took === "hang" ? hardSec : a.took) * 1000;
      return { stdout: a.out, stderr: "", code: a.took === "hang" ? 124 : 0 };
    },
  });
  const elapsed = () => (clock - 5_000_000) / 1000;
  const of = (name) => calls.filter((c) => c.file === name);
  return {
    calls, elapsed, of,
    app: () => file("/stage/Zan-notarize.zip"),
    dmg: () => { clock += between * 1000; answers = dmg; return file("/out/Zan.dmg"); },
  };
}
const up = { out: UPLOADED, took: 20 };
const ok = { out: ACCEPTED, took: 40 };
const hang = { out: "", took: "hang" };

test("shared budget: the app's notarization alone can use it up, and fails at the deadline", () => {
  const r = run2({ budgetSec: 600, app: [up, hang] });
  assert.throws(() => r.app(), /Zan-notarize\.zip gave no verdict before the deadline/);
  assert.equal(r.elapsed(), 600);
});

test("shared budget: used up between the two, the DMG's notarization starts nothing", () => {
  const r = run2({ budgetSec: 600, app: [up, ok], between: 540, dmg: [up, ok] });
  assert.equal(r.app(), ID); // 60 s
  assert.throws(() => r.dmg(), /Zan\.dmg: no submission id \(no time left before the deadline\)/);
  assert.equal(r.of("Zan.dmg").length, 0);
  assert.equal(r.calls.length, 2);
});

test("shared budget: with 2 s left the DMG's upload is given 2 s, not a budget of its own", () => {
  const r = run2({ budgetSec: 600, app: [up, ok], between: 538, dmg: [hang] });
  assert.equal(r.app(), ID);
  assert.throws(() => r.dmg(), /Zan\.dmg: no submission id/);
  assert.deepEqual(r.of("Zan.dmg").map((c) => [c.verb, c.hardSec]), [["submit", 2]]);
  assert.equal(r.elapsed(), 600);
});

test("shared budget: it is counted from the first notarization, not from when package-mac.mjs starts", () => {
  let clock = 0;
  const hard = [];
  const file = notarizer({
    profile: "p", keychain: "k", budgetSec: 100, log() {}, sleep() {},
    now: () => clock,
    exec: (_a, hardSec) => { hard.push(hardSec); clock += hardSec * 1000; return { stdout: "", stderr: "", code: 1 }; },
  });
  clock = 3_600_000; // an hour of building and signing first
  assert.throws(() => file("Zan.zip"), /no submission id/);
  assert.deepEqual(hard, [100]);
});

test("package-mac.mjs notarizes through the one shared-deadline function, twice, and staples through the bounded one", () => {
  // (the shape only: comments out, and no word of it depends on spacing or on what the variables are called)
  const src = fs.readFileSync(fileURLToPath(new URL("./package-mac.mjs", import.meta.url)), "utf8")
    .replace(/\/\*[\s\S]*?\*\//g, "")
    .replace(/(^|\s)\/\/.*$/gm, "$1");
  const count = (re) => (src.match(re) || []).length;
  assert.equal(count(/\bnotarizer\s*\(/g), 1, "one notarizer for the run");
  const made = /([A-Za-z_$][\w$]*)\s*=\s*notarizer\s*\(/.exec(src);
  assert.ok(made, "what notarizer() returns is kept in a variable");
  assert.equal(count(new RegExp(`(?<![\\w$.])${made[1].replace(/\$/g, "\\$")}\\s*\\(`, "g")), 2, `${made[1]}() is called for the app and for the DMG`);
  assert.equal(count(/(?<![\w$.])notarize\s*\(/g), 0, "no notarization with a deadline of its own");
  assert.equal(count(/(?<![\w$.])staple\s*\(/g), 2, "the app and the DMG are stapled through staple()");
  assert.equal(count(/["'`]stapler["'`]\s*,\s*["'`]staple["'`]/g), 0, "no stapler staple call without a time limit");
  // every other stapler call (validate) carries a hard limit in the same statement
  const others = src.match(/["'`]stapler["'`]\s*,[^;]*;/g) || [];
  assert.ok(others.length >= 1, "stapler validate is still run");
  for (const call of others) assert.match(call, /\btimeout\s*:\s*[1-9]/, `no time limit on: ${call.slice(0, 60)}`);
});

test("stapler: each try has a hard limit; four tries, paused as before, then an error", () => {
  const tries = [];
  const pauses = [];
  const opts = (codes) => ({
    exec: (args, hardSec) => { tries.push([args.join(" "), hardSec]); return { stdout: "", stderr: "", code: codes.shift() ?? 1 }; },
    sleep: (s) => pauses.push(s),
    log() {},
  });
  staple("/out/Zan.dmg", opts([65, 0]));
  assert.deepEqual(tries, [["stapler staple /out/Zan.dmg", 30], ["stapler staple /out/Zan.dmg", 30]]);
  tries.length = 0;
  pauses.length = 0;
  assert.throws(() => staple("/out/Zan.dmg", opts([])), /Could not staple notarization ticket to Zan\.dmg/);
  assert.equal(tries.length, 4);
  assert.deepEqual(pauses, [0, 10, 30, 60]);
});

test("through the real wrapper: a stapler that hangs is killed on every try", unix, () => {
  withFakeXcrun(() => {
    process.env.FAKE_XCRUN_MODE = "hang";
    // (counted here, from what staple() prints for each try that was killed, not from the children's own records)
    const lines = [];
    const t0 = Date.now();
    assert.throws(() => staple("/out/Zan.dmg", { trySec: 1, sleep() {}, log: (l) => lines.push(String(l)) }), /Could not staple/);
    const took = (Date.now() - t0) / 1000;
    assert.ok(took >= 4 && took < 20, `four tries of 1 s took ${took}s`);
    assert.deepEqual(lines, Array(4).fill("stapler staple failed for Zan.dmg (exit 124); retrying..."));
    process.env.FAKE_XCRUN_MODE = "";
    lines.length = 0;
    staple("/out/Zan.dmg", { trySec: 30, sleep() {}, log: (l) => lines.push(String(l)) });
    assert.deepEqual(lines, ["The staple and validate action worked!"]);
  });
});
