#!/usr/bin/env node
// Judges that a real Zan build sends the packaged googleApiKey from zan-version.json on Google API requests
// (and sends the compile-time default when zan-version.json has no valid googleApiKey).
//
// Starts a real browser on an isolated profile with --log-net-log and a live CDP connection, navigates to a
// test page, keeps CDP heartbeats alive during the observation window, cleanly closes the browser so NetLog
// flushes completely, and inspects every Google API request URL recorded in NetLog.
//
// Any missing evidence (premature browser exit, CDP disconnect, timeout, truncated/unreadable NetLog, zero
// Google API requests, or none carrying key=, in either mode) is NOT JUDGED (exit 2), never PASS.
// The expected key is read from the package under test, which is never written to. Full keys are never taken on the
// command line, printed or written to reports: only the first 4 characters and length are logged.
//
// One file, no dependency on the repository: Node 22+ on macOS or Windows.
//
//   node engine/scripts/google-api-key-judge.mjs --app <Zan.app | Chromium.app | chrome.exe> \
//     (--expect-packaged | --expect-baseline) [--wait-ms 360000] [--timeout-ms 420000] [--json FILE]
//
// Exit 0: PASS. 1: FAIL (wrong key observed). 2: NOT JUDGED.
import { execFileSync, spawn } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

class Unjudged extends Error {}
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
const GOOGLE_API_KEY_RE = /^AIza[0-9A-Za-z_-]{35}$/;
const DEFAULT_UNSET_TOKEN = "dummytoken";

export function redactKey(key) {
  if (key === null || key === undefined || key === "") return "<absent>";
  if (key === DEFAULT_UNSET_TOKEN) return `${DEFAULT_UNSET_TOKEN} (len=${key.length})`;
  const prefix = key.slice(0, 4);
  return `${prefix}*** (len=${key.length})`;
}

export function isGoogleApiHost(hostname) {
  const host = String(hostname || "").toLowerCase();
  return host === "googleapis.com" || host.endsWith(".googleapis.com") || host.endsWith(".google.com");
}

function parseArgs(argv) {
  const opts = {
    app: "",
    expectPackaged: false,
    expectBaseline: false,
    // The first keyed request is Safe Browsing's first list update, at a random moment of the first minutes after
    // startup (206, 239 and 297 s seen on Chromium 159.0.8154.113, macOS). A shorter wait ends NOT JUDGED.
    waitMs: 360000,
    timeoutMs: 420000,
    url: "https://example.com/",
    json: "",
  };
  for (let i = 0; i < argv.length; i++) {
    const a = argv[i];
    if (a === "--app") opts.app = argv[++i] || "";
    else if (a === "--expect-packaged") opts.expectPackaged = true;
    else if (a === "--expect-baseline") opts.expectBaseline = true;
    else if (a === "--wait-ms") opts.waitMs = Number(argv[++i]);
    else if (a === "--timeout-ms") opts.timeoutMs = Number(argv[++i]);
    else if (a === "--url") opts.url = argv[++i] || "";
    else if (a === "--json") opts.json = argv[++i] || "";
    else throw new Unjudged(`unknown argument ${a}`);
  }
  if (!opts.app) {
    throw new Unjudged(
      "usage: google-api-key-judge.mjs --app <Zan.app | chrome.exe> (--expect-packaged | --expect-baseline) [--wait-ms MS] [--timeout-ms MS] [--json FILE]",
    );
  }
  if (opts.expectPackaged === opts.expectBaseline) {
    throw new Unjudged("specify exactly one of --expect-packaged or --expect-baseline");
  }
  if (!Number.isFinite(opts.waitMs) || opts.waitMs <= 0 || !Number.isFinite(opts.timeoutMs) || opts.timeoutMs <= 0) {
    throw new Unjudged("--wait-ms and --timeout-ms must be positive numbers");
  }
  return opts;
}

function executableOf(app) {
  const full = path.resolve(app);
  if (!full.endsWith(".app")) return full;
  const name = execFileSync("/usr/bin/plutil", ["-extract", "CFBundleExecutable", "raw", path.join(full, "Contents/Info.plist")], { encoding: "utf8" }).trim();
  return path.join(full, "Contents/MacOS", name);
}

function versionJsonPathOf(app) {
  const full = path.resolve(app);
  if (full.endsWith(".app")) return path.join(full, "Contents/Resources/zan-version.json");
  return path.join(path.dirname(full), "zan-version.json");
}

// The valid googleApiKey in the package's zan-version.json, "" when the file, the field or its format is missing.
export function packagedKeyOf(file) {
  if (!fs.existsSync(file)) return "";
  let doc;
  try {
    doc = JSON.parse(fs.readFileSync(file, "utf8"));
  } catch {
    throw new Unjudged(`${file} is not readable JSON`); // the parser's message may quote the key
  }
  const key = doc?.googleApiKey;
  return typeof key === "string" && GOOGLE_API_KEY_RE.test(key) ? key : "";
}

// Extract Google API requests from a Chromium NetLog JSON document.
// Throws Unjudged if the NetLog is missing, truncated, or structurally invalid.
export function extractGoogleApiRequests(netlogText) {
  let doc;
  try {
    doc = JSON.parse(netlogText);
  } catch {
    throw new Unjudged("NetLog JSON is unreadable or truncated"); // the parser's message may quote the key
  }
  if (!doc || typeof doc !== "object" || !Array.isArray(doc.events)) {
    throw new Unjudged("NetLog JSON lacks an events array");
  }
  const seen = new Set();
  const requests = [];
  for (const ev of doc.events) {
    const rawUrl = ev?.params?.url;
    if (typeof rawUrl !== "string" || !rawUrl.startsWith("http")) continue;
    let parsed;
    try {
      parsed = new URL(rawUrl);
    } catch {
      continue;
    }
    if (!isGoogleApiHost(parsed.hostname)) continue;
    const hasKey = parsed.searchParams.has("key");
    const key = hasKey ? parsed.searchParams.get("key") : null;
    // Only record requests to googleapis.com, or google.com endpoints that carry a key= param.
    const isApisDomain = parsed.hostname === "googleapis.com" || parsed.hostname.endsWith(".googleapis.com");
    if (!isApisDomain && !hasKey) continue;
    const dedupe = `${parsed.hostname}|${parsed.pathname}|${hasKey ? key : "<no-key>"}`;
    if (seen.has(dedupe)) continue;
    seen.add(dedupe);
    requests.push({ host: parsed.hostname, pathname: parsed.pathname, hasKey, key });
  }
  return requests;
}

// Pure verdict function (unit-tested in patch-contracts.test.mjs).
export function judgeGoogleApiKey({
  requests = [],
  expectKey = "",
  expectBaseline = false,
  browserExitedEarly = false,
  cdpDisconnected = false,
  timedOut = false,
  netlogError = "",
}) {
  const unjudged = [];
  const failed = [];
  const passed = [];
  if (browserExitedEarly) unjudged.push("the browser exited prematurely before NetLog flush");
  if (cdpDisconnected) unjudged.push("CDP connection dropped before verdict");
  if (timedOut) unjudged.push("observation timed out");
  if (netlogError) unjudged.push(netlogError);

  const observedSummary = requests.map((r) => ({
    host: r.host,
    pathname: r.pathname,
    hasKey: r.hasKey,
    keyRedacted: redactKey(r.key),
  }));

  if (!unjudged.length && requests.length === 0) {
    unjudged.push("no Google API requests were observed in NetLog");
  }

  const keyed = requests.filter((r) => r.hasKey);
  if (!unjudged.length && keyed.length === 0) {
    unjudged.push(`observed ${requests.length} Google API request(s), but none carried a key= parameter`);
  }
  if (!unjudged.length) {
    const want = expectBaseline ? DEFAULT_UNSET_TOKEN : expectKey;
    const label = `${expectBaseline ? "compile-time default" : "packaged"} key=${redactKey(want)}`;
    const mismatched = keyed.filter((r) => r.key !== want);
    if (mismatched.length) {
      const samples = mismatched.map((r) => `${r.host}${r.pathname} key=${redactKey(r.key)}`).join("; ");
      failed.push(`expected ${label}, but observed: ${samples}`);
    } else {
      passed.push(`all ${keyed.length} keyed Google API request(s) carried the ${label}`);
    }
  }

  const exit = failed.length ? 1 : unjudged.length ? 2 : 0;
  return { exit, passed, failed, unjudged, observedCount: requests.length, keyedCount: keyed.length, observed: observedSummary };
}

class CdpSession {
  constructor(wsUrl) {
    this.ws = new WebSocket(wsUrl);
    this.nextId = 1;
    this.pending = new Map();
    this.closed = false;
    this.openPromise = new Promise((resolve, reject) => {
      this.ws.addEventListener("open", () => resolve());
      this.ws.addEventListener("error", (e) => reject(new Error(e.message || "CDP WebSocket error")));
    });
    this.ws.addEventListener("message", (ev) => {
      let msg;
      try {
        msg = JSON.parse(String(ev.data));
      } catch {
        return;
      }
      if (msg.id && this.pending.has(msg.id)) {
        const { resolve, reject } = this.pending.get(msg.id);
        this.pending.delete(msg.id);
        if (msg.error) reject(new Error(msg.error.message || "CDP command error"));
        else resolve(msg.result);
      }
    });
    this.ws.addEventListener("close", () => {
      this.closed = true;
      for (const { reject } of this.pending.values()) reject(new Error("CDP WebSocket closed"));
      this.pending.clear();
    });
  }

  async send(method, params = {}, timeoutMs = 10000) {
    await this.openPromise;
    if (this.closed) throw new Error("CDP WebSocket closed");
    const id = this.nextId++;
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this.pending.delete(id);
        reject(new Error(`CDP ${method} timed out`));
      }, timeoutMs);
      this.pending.set(id, {
        resolve: (v) => { clearTimeout(timer); resolve(v); },
        reject: (e) => { clearTimeout(timer); reject(e); },
      });
      this.ws.send(JSON.stringify({ id, method, params }));
    });
  }

  close() {
    try { this.ws.close(); } catch {}
  }
}

async function main() {
  const opts = parseArgs(process.argv.slice(2));
  if (process.platform !== "darwin" && process.platform !== "win32") throw new Unjudged("macOS and Windows only");
  const exe = executableOf(opts.app);
  if (!fs.existsSync(exe)) throw new Unjudged(`no executable at ${exe}`);

  const packagedKey = packagedKeyOf(versionJsonPathOf(opts.app));
  if (opts.expectPackaged && !packagedKey) throw new Unjudged("the package has no valid googleApiKey to expect");
  if (opts.expectBaseline && packagedKey) {
    throw new Unjudged(`--expect-baseline needs a package without a valid googleApiKey (has ${redactKey(packagedKey)})`);
  }
  const expectKey = opts.expectPackaged ? packagedKey : "";

  const work = fs.realpathSync(fs.mkdtempSync(path.join(os.tmpdir(), "zan-google-api-key-judge-")));
  const profile = path.join(work, "profile");
  const netlogPath = path.join(work, "netlog.json");
  fs.mkdirSync(profile, { recursive: true });

  const report = {
    app: path.resolve(opts.app),
    mode: opts.expectBaseline ? "baseline" : "packaged-key",
    expectedKey: opts.expectBaseline ? redactKey(DEFAULT_UNSET_TOKEN) : redactKey(expectKey),
  };

  let child = null;
  let cdp = null;
  let browserExitedEarly = false;
  let cdpDisconnected = false;
  let timedOut = false;
  let netlogError = "";
  let requests = [];

  try {
    // Strip GOOGLE_API_KEY so an inherited environment variable can never produce a false pass.
    const env = { ...process.env, ZAN_DISABLE_CRASH_UPLOAD: "1" };
    delete env.GOOGLE_API_KEY;
    delete env.GOOGLE_DEFAULT_CLIENT_ID;
    delete env.GOOGLE_DEFAULT_CLIENT_SECRET;

    child = spawn(
      exe,
      [
        `--user-data-dir=${profile}`,
        "--remote-debugging-port=0",
        `--log-net-log=${netlogPath}`,
        "--no-first-run",
        "--no-default-browser-check",
        "--zan-no-onboarding",
        "--use-mock-keychain",
        "--lang=en-US",
        opts.url,
      ],
      { env, stdio: "ignore" },
    );
    child.on("error", () => {});

    const deadline = Date.now() + opts.timeoutMs;
    const portFile = path.join(profile, "DevToolsActivePort");
    while (!fs.existsSync(portFile)) {
      if (child.exitCode !== null || child.signalCode !== null) {
        browserExitedEarly = true;
        break;
      }
      if (Date.now() > deadline) {
        timedOut = true;
        break;
      }
      await sleep(200);
    }

    if (!browserExitedEarly && !timedOut) {
      const lines = fs.readFileSync(portFile, "utf8").trim().split(/\r?\n/);
      const port = lines[0];
      const versionResp = await fetch(`http://127.0.0.1:${port}/json/version`);
      const versionInfo = await versionResp.json();
      report.browser = versionInfo.Browser;
      if (!versionInfo.webSocketDebuggerUrl) {
        cdpDisconnected = true;
      } else {
        cdp = new CdpSession(versionInfo.webSocketDebuggerUrl);
        await cdp.openPromise;

        // Keep the browser open for waitMs while asserting both process and CDP stay alive.
        const waitUntil = Math.min(Date.now() + opts.waitMs, deadline);
        while (Date.now() < waitUntil) {
          if (child.exitCode !== null || child.signalCode !== null) {
            browserExitedEarly = true;
            break;
          }
          if (cdp.closed) {
            cdpDisconnected = true;
            break;
          }
          try {
            await cdp.send("Browser.getVersion", {}, 5000);
          } catch {
            cdpDisconnected = true;
            break;
          }
          await sleep(1000);
        }

        // Clean shutdown via CDP Browser.close so NetLog flushes its closing "]}" cleanly.
        if (!browserExitedEarly && !cdpDisconnected) {
          try {
            await cdp.send("Browser.close", {}, 5000);
          } catch {
            // Browser may close the socket as soon as it accepts Browser.close.
          }
        }
      }
    }

    // Wait for clean exit so NetLog finishes flushing before reading.
    if (child && child.exitCode === null && child.signalCode === null) {
      for (const until = Date.now() + 10000; child.exitCode === null && child.signalCode === null && Date.now() < until; ) {
        await sleep(100);
      }
      if (child.exitCode === null && child.signalCode === null) {
        child.kill("SIGTERM");
        for (const until = Date.now() + 5000; child.exitCode === null && child.signalCode === null && Date.now() < until; ) {
          await sleep(100);
        }
        if (child.exitCode === null && child.signalCode === null) child.kill("SIGKILL");
      }
    }

    if (!browserExitedEarly && !cdpDisconnected && !timedOut) {
      if (!fs.existsSync(netlogPath)) {
        netlogError = "NetLog file was not created";
      } else {
        try {
          requests = extractGoogleApiRequests(fs.readFileSync(netlogPath, "utf8"));
        } catch (err) {
          netlogError = err.message;
        }
      }
    }
  } finally {
    if (cdp) cdp.close();
    if (child && child.exitCode === null && child.signalCode === null) {
      child.kill("SIGKILL");
    }
    await sleep(300);
    fs.rmSync(work, { recursive: true, force: true, maxRetries: 5, retryDelay: 200 });
  }

  const result = judgeGoogleApiKey({
    requests,
    expectKey,
    expectBaseline: opts.expectBaseline,
    browserExitedEarly,
    cdpDisconnected,
    timedOut,
    netlogError,
  });
  Object.assign(report, result);
  report.verdict = result.exit === 1 ? "FAIL" : result.exit === 2 ? "NOT JUDGED" : "PASS";
  if (opts.json) fs.writeFileSync(opts.json, `${JSON.stringify(report, null, 2)}\n`);

  console.log(`${report.browser || "unknown browser"}, mode=${report.mode}, observed=${result.observedCount} Google API request(s) (${result.keyedCount} keyed)`);
  for (const r of result.observed) {
    console.log(`  request: ${r.host}${r.pathname} key=${r.keyRedacted}`);
  }
  for (const [label, lines] of [["passed", result.passed], ["failed", result.failed], ["not judged", result.unjudged]]) {
    for (const line of lines) console.log(`${label}: ${line}`);
  }
  console.log(report.verdict);
  return result.exit;
}

if (process.argv[1] && fs.realpathSync(process.argv[1]) === fileURLToPath(import.meta.url)) {
  main().then((code) => process.exit(code), (err) => {
    console.error(err instanceof Unjudged ? `NOT JUDGED: ${err.message}` : err);
    process.exit(2);
  });
}
