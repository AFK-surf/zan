#!/usr/bin/env node
// Judges that a real Zan build samples no call stacks.
//
// Chromium's stack sampling profiler interrupts every profiled thread ten times a second to walk its stack, in
// windows of 30 s (the first at startup), for a metrics upload Zan does not have. The browser decides once at
// startup; a child process samples only when the browser hands it --start-stack-profiler. So the judge starts a real
// browser on a profile of its own and reads the command lines of its processes, again and again:
//   - no process it ever saw carries --start-stack-profiler (seen once is a failure, whatever happens later)
//   - in the last look the browser is alive with a readable command line, and it has a GPU process, the network
//     service, a renderer and the Crashpad handler on that profile's database (crash reporting is not what was
//     turned off). Without that evidence the run is not judged.
// The browser gets no argument but the judge's own, and its command line must carry no switch that decides sampling.
//
// One file, no dependency on the repository: Node 22+ on macOS or Windows.
//
//   node stack-profiler-judge.mjs --app <Zan.app | Chromium.app | chrome.exe>
//   --expect-sampling   pass only on the behaviour before the fix (some process carries the switch)
//   --json FILE         write the report there
//
// Exit 0: as expected. 1: the browser did otherwise. 2: not judged (launch failed, the browser died, a kind of
// process missing, a deciding switch on the browser's command line).
// Whether a crash still reaches the upload endpoint is ui/scripts/real_browser/test_crash_upload.py --binary.
import { execFileSync, spawn } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

class Unjudged extends Error {}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const NEEDED = ["gpu-process", "renderer", "utility:network.mojom.NetworkService", "crashpad-handler"];

function parseArgs(argv) {
  const opts = { app: "", expectSampling: false, json: "" };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a === "--app") opts.app = argv[++i] || "";
    else if (a === "--expect-sampling") opts.expectSampling = true;
    else if (a === "--json") opts.json = argv[++i] || "";
    else throw new Unjudged(`unknown argument ${a} (the browser takes no argument from here: one could decide the verdict)`);
  }
  if (!opts.app) throw new Unjudged("usage: stack-profiler-judge.mjs --app <Zan.app | chrome.exe> [--expect-sampling] [--json FILE]");
  return opts;
}

function executableOf(app) {
  const full = path.resolve(app);
  if (!full.endsWith(".app")) return full;
  const name = execFileSync("/usr/bin/plutil", ["-extract", "CFBundleExecutable", "raw", path.join(full, "Contents/Info.plist")], { encoding: "utf8" }).trim();
  return path.join(full, "Contents/MacOS", name);
}

// Whether a command line carries a switch, in every spelling base::CommandLine takes: -- or -, on Windows also / and
// any case (base/command_line.cc).
export function hasSwitch(args, name, platform = process.platform) {
  const win = platform === "win32";
  return new RegExp(`(?:^|[\\s"'])(?:--|-${win ? "|/" : ""})${name}(?:[=\\s"']|$)`, win ? "i" : "").test(args);
}

export const kindOf = (args) => {
  if (/crashpad[-_]handler/.test(args)) return "crashpad-handler";
  const type = /--type=([\w-]+)/.exec(args)?.[1] || "other";
  if (type !== "utility") return type;
  return `utility:${/--utility-sub-type=([\w.]+)/.exec(args)?.[1] || "?"}`;
};

// Every process of this machine as {pid, ppid, args}.
function processes() {
  if (process.platform === "win32") {
    const out = execFileSync("powershell.exe", ["-NoProfile", "-NonInteractive", "-Command",
      "Get-CimInstance Win32_Process | Select-Object ProcessId,ParentProcessId,CommandLine | ConvertTo-Json -Compress"],
      { encoding: "utf8", maxBuffer: 256 << 20 });
    return [JSON.parse(out)].flat().map((p) => ({ pid: p.ProcessId, ppid: p.ParentProcessId, args: p.CommandLine || "" }));
  }
  return execFileSync("/bin/ps", ["-axww", "-o", "pid=,ppid=,args="], { encoding: "utf8", maxBuffer: 256 << 20 }).split("\n")
    .map((line) => /^\s*(\d+)\s+(\d+)\s+(.*)$/.exec(line)).filter(Boolean).map((m) => ({ pid: +m[1], ppid: +m[2], args: m[3] }));
}

// One look: the browser itself (null once it is gone) and its own, which are its descendants and whatever else names
// its profile (macOS lets the crash handler detach).
export function look(all, root, profile) {
  const owned = new Map();
  for (let grew = true; grew; ) {
    grew = false;
    for (const p of all) {
      if (owned.has(p.pid) || p.pid === root) continue;
      if (p.ppid === root || owned.has(p.ppid) || p.args.includes(profile)) {
        owned.set(p.pid, p);
        grew = true;
      }
    }
  }
  return { root: all.find((p) => p.pid === root) || null, owned: [...owned.values()] };
}

// What the looks of one run say, oldest first. `sampled` keeps every process ever seen with the switch; the kinds
// of process and the browser itself are read from the last look alone.
export function judge(looks, { database, expectSampling = false, platform = process.platform }) {
  const sampled = new Map();
  for (const l of looks) {
    for (const p of l.owned) if (hasSwitch(p.args, "start-stack-profiler", platform)) sampled.set(p.pid, kindOf(p.args));
  }
  const last = looks.at(-1) || { root: null, owned: [] };
  const kinds = last.owned.filter((p) => kindOf(p.args) !== "crashpad-handler" || p.args.includes(database)).map((p) => kindOf(p.args));
  const absent = NEEDED.filter((k) => !kinds.includes(k));
  const unjudged = [];
  if (!last.root) unjudged.push("the browser was gone at the last look");
  else if (!last.root.args) unjudged.push("the browser's command line could not be read");
  for (const name of ["disable-stack-profiler", "start-stack-profiler"]) {
    if (looks.some((l) => l.root && hasSwitch(l.root.args, name, platform))) unjudged.push(`the browser's own command line carries ${name}: that is not the default`);
  }
  if (absent.length) unjudged.push(`absent at the last look: ${absent.join(", ")}`);
  const seen = [...sampled.values()];
  const result = { sampled: seen, kinds: kinds.sort(), absent, passed: [], failed: [], unjudged: [] };
  if (expectSampling) {
    // the behaviour before the fix shows the moment one process carries the switch
    if (seen.length) result.passed.push(`${seen.length} processes carried --start-stack-profiler (${seen.join(", ")}): the behaviour before the fix`);
    else if (unjudged.length) result.unjudged = unjudged;
    else result.failed.push("no process carried --start-stack-profiler: this build does not sample");
  } else if (seen.length) {
    result.failed.push(`${seen.length} processes carried --start-stack-profiler: ${seen.join(", ")}`);
  } else if (unjudged.length) {
    result.unjudged = unjudged;
  } else {
    result.passed.push(`none of ${last.owned.length} processes carried --start-stack-profiler at any look (${looks.length} looks)`);
    result.passed.push("the Crashpad handler runs on this profile's database");
  }
  result.exit = result.failed.length ? 1 : result.unjudged.length ? 2 : 0;
  return result;
}

async function main() {
  const opts = parseArgs(process.argv.slice(2));
  if (process.platform !== "darwin" && process.platform !== "win32") throw new Unjudged("macOS and Windows only");
  const exe = executableOf(opts.app);
  if (!fs.existsSync(exe)) throw new Unjudged(`no executable at ${exe}`);
  const work = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), "zan-stack-profiler-judge-")));
  const profile = path.join(work, "profile");
  const database = path.join(profile, "Crashpad");
  fs.mkdirSync(database, { recursive: true });
  const report = { app: path.resolve(opts.app), expecting: opts.expectSampling ? "sampling (before the fix)" : "no sampling" };
  let child = null;
  let result;
  try {
    // Nothing of this run may reach the real crash endpoint; the handler still starts, on a database of its own.
    const env = { ...process.env, BREAKPAD_DUMP_LOCATION: database, ZAN_DISABLE_CRASH_UPLOAD: "1" };
    child = spawn(exe, [`--user-data-dir=${profile}`, "--remote-debugging-port=0", "--no-first-run", "--no-default-browser-check",
      "--zan-no-onboarding", "--use-mock-keychain", "--lang=en-US", "data:text/html,<title>Zan stack profiler judge</title>"],
      { env, stdio: "ignore" });
    child.on("error", () => {});
    const portFile = path.join(profile, "DevToolsActivePort");
    for (const until = Date.now() + 60000; !fs.existsSync(portFile); await sleep(200)) {
      if (Date.now() > until || child.exitCode !== null) throw new Unjudged("the browser never wrote DevToolsActivePort");
    }
    const port = fs.readFileSync(portFile, "utf8").split("\n")[0];
    report.browser = (await (await fetch(`http://127.0.0.1:${port}/json/version`)).json()).Browser;

    // look until every kind of process the switch is handed to is there, then for 2 s more (a renderer started late)
    const looks = [];
    const complete = () => !judge(looks, { database }).absent.length;
    for (const until = Date.now() + 45000; Date.now() < until && !(looks.length && complete()); await sleep(500)) looks.push(look(processes(), child.pid, profile));
    for (const until = Date.now() + 2000; Date.now() < until; await sleep(500)) looks.push(look(processes(), child.pid, profile));
    looks.push(look(processes(), child.pid, profile));
    result = judge(looks, { database, expectSampling: opts.expectSampling });
    Object.assign(report, result, { looks: looks.length });
  } finally {
    if (child && child.exitCode === null && child.signalCode === null) {
      child.kill("SIGTERM");
      for (const until = Date.now() + 5000; child.exitCode === null && child.signalCode === null && Date.now() < until; ) await sleep(100);
      if (child.exitCode === null && child.signalCode === null) child.kill("SIGKILL");
    }
    await sleep(500);
    fs.rmSync(work, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 });
  }
  // what this judge has no way to see, so that a pass is not read as more than it is
  report.untested = ["the browser process's own threads (no command line says whether they are sampled)", "whether a crash is uploaded (test_crash_upload.py --binary)"];
  report.verdict = result.exit === 1 ? "FAIL" : result.exit === 2 ? "NOT JUDGED" : "PASS";
  if (opts.json) fs.writeFileSync(opts.json, `${JSON.stringify(report, null, 2)}\n`);
  console.log(`${report.browser}, ${report.looks} looks; at the last: ${result.kinds.join(", ") || "no process"}`);
  for (const [label, lines] of [["passed", result.passed], ["failed", result.failed], ["not judged", result.unjudged], ["absent", result.absent], ["untested", report.untested]]) {
    for (const line of lines) console.log(`${label}: ${line}`);
  }
  console.log(`${report.verdict}${opts.expectSampling ? " (expecting the behaviour before the fix)" : ""}`);
  return result.exit;
}

if (process.argv[1] && fs.realpathSync(process.argv[1]) === fileURLToPath(import.meta.url)) {
  main().then((code) => process.exit(code), (err) => {
    console.error(err instanceof Unjudged ? `NOT JUDGED: ${err.message}` : err);
    process.exit(2);
  });
}
