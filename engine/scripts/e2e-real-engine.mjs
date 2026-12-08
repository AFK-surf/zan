#!/usr/bin/env node
/**
 * Real Chromium M159 Native GPU E2E Verifier for Zan (Stage 3C).
 *
 * Boots the REAL Chromium M159 binary with ZERO `--zan-invar-ui` or `--zan-shell-dir` flags
 * (proving Pion + Invar native GPU UI is default-ON), verifies:
 *   1. Binary carries `ZAN_DEFAULT_NATIVE_GPU_V1` (rejects plain upstream Chromium / pre-3C hosts).
 *   2. `zanShellTargets === 0` (ZERO legacy React `chrome://zan-shell.top-chrome` WebUI targets).
 *   3. Live native GPU sidebar exists in OS Accessibility / UIA (`Address Bar`, `New tab`, tab title)
 *      and executing a real AX/UIA press on `New tab` creates a new Chromium page target.
 *   4. Real web page loads and navigates cleanly over local HTTP (0 uncaught runtime exceptions).
 *   5. Optional `--persisted-store-fixture`: seeds `Zan/global.json` + `Zan/profiles/Default.json`
 *      and verifies seeded Space + Favorite render in live native GPU UI across boot #1 and clean restart #2.
 *   6. Clean shutdown (`exitCode === 0`, no orphan processes).
 *
 * Usage:
 *   node engine/scripts/e2e-real-engine.mjs \
 *     --chromium-bin /path/to/Chromium \
 *     [--invar-lib /path/to/libzan_invar_shell.dylib] \
 *     [--shots-dir /tmp/zan-shots] \
 *     [--persisted-store-fixture]
 */
import fs from "node:fs";
import http from "node:http";
import os from "node:os";
import path from "node:path";
import { execFileSync, spawn } from "node:child_process";
import { assertNativeGpuHost, assertNativeInvarLib } from "../../scripts/release/native-host-check.mjs";
import { CdpClient, closeBrowserGracefully } from "./e2e-cdp-client.mjs";
import { hasNativeAxLabel, pressNativeAxLabel, waitForNativeAxLabel } from "./e2e-ax-helper.mjs";

const args = process.argv.slice(2);
function flag(name, fallback = "") {
  const idx = args.indexOf(name);
  if (idx >= 0 && idx + 1 < args.length) return args[idx + 1];
  const pref = args.find((a) => a.startsWith(`${name}=`));
  return pref ? pref.slice(name.length + 1) : fallback;
}

const chromiumBin = flag("--chromium-bin") ? path.resolve(flag("--chromium-bin")) : "";
const invarLib = flag("--invar-lib") ? path.resolve(flag("--invar-lib")) : "";
const shotsDir = flag("--shots-dir") ? path.resolve(flag("--shots-dir")) : "";
const persistedFixture = args.includes("--persisted-store-fixture");

if (!chromiumBin || !fs.existsSync(chromiumBin)) {
  console.error(`Missing real Chromium binary at ${chromiumBin || "(unset --chromium-bin)"}`);
  process.exit(1);
}
assertNativeGpuHost(chromiumBin, process.platform);
if (invarLib) {
  assertNativeInvarLib(invarLib, process.platform);
}
if (shotsDir) fs.mkdirSync(shotsDir, { recursive: true });

const FIXTURE_SPACE_NAME = "Stage3CFixtureSpace";
const FIXTURE_FAV_TITLE = "Stage3CFixtureFav";

function startFixtureServer() {
  return new Promise((resolve, reject) => {
    const server = http.createServer((req, res) => {
      const url = new URL(req.url || "/", "http://127.0.0.1");
      const page = url.searchParams.get("page") || "home";
      res.writeHead(200, { "content-type": "text/html; charset=utf-8" });
      res.end(
        `<!doctype html><html><head><title>Zan Native E2E - ${page}</title></head>` +
          `<body style="font-family:system-ui;padding:24px"><h1 id="heading">Zan Native GPU ${page}</h1>` +
          `<p id="marker">${page}</p></body></html>`,
      );
    });
    server.listen(0, "127.0.0.1", () => {
      const addr = server.address();
      resolve({ server, port: addr.port });
    });
    server.on("error", reject);
  });
}

function pickFreePort() {
  return new Promise((resolve, reject) => {
    const srv = http.createServer();
    srv.listen(0, "127.0.0.1", () => {
      const addr = srv.address();
      srv.close(() => resolve(addr.port));
    });
    srv.on("error", reject);
  });
}

async function fetchJson(url) {
  const res = await fetch(url);
  if (!res.ok) throw new Error(`HTTP ${res.status} for ${url}`);
  return res.json();
}

async function waitFor(fn, timeoutMs = 15000, label = "condition") {
  const start = Date.now();
  let lastErr;
  while (Date.now() - start < timeoutMs) {
    try {
      const val = await fn();
      if (val) return val;
    } catch (err) {
      lastErr = err;
    }
    await new Promise((r) => setTimeout(r, 150));
  }
  throw new Error(`Timed out waiting for ${label}${lastErr ? `: ${lastErr.message}` : ""}`);
}

function measureProcessTreeRssMB(rootPid) {
  if (process.platform === "win32") {
    try {
      const out = execFileSync(
        "powershell",
        [
          "-NoProfile",
          "-Command",
          `$all = Get-CimInstance Win32_Process; $seen = New-Object System.Collections.Generic.HashSet[int]; $q = New-Object System.Collections.Generic.Queue[int]; $q.Enqueue(${rootPid}); $rss = 0L; while ($q.Count -gt 0) { $p = $q.Dequeue(); if (-not $seen.Add($p)) { continue }; $proc = $all | Where-Object { $_.ProcessId -eq $p }; if ($proc) { $rss += [int64]$proc.WorkingSetSize }; foreach ($c in ($all | Where-Object { $_.ParentProcessId -eq $p })) { $q.Enqueue([int]$c.ProcessId) } }; Write-Output "$($seen.Count),$([math]::Round($rss / 1MB, 1))"`,
        ],
        { encoding: "utf8" },
      ).trim();
      const [cnt, mb] = out.split(",").map(Number);
      return { procCount: cnt || 0, rssMB: mb || 0 };
    } catch {
      return { procCount: 0, rssMB: 0 };
    }
  }
  try {
    const out = execFileSync("ps", ["-axo", "pid=,ppid=,rss="], { encoding: "utf8" });
    const rows = out
      .split("\n")
      .map((l) => l.trim().split(/\s+/).map(Number))
      .filter((r) => r.length === 3 && !Number.isNaN(r[0]));
    const children = new Map();
    const rssByPid = new Map();
    for (const [pid, ppid, rss] of rows) {
      rssByPid.set(pid, rss);
      if (!children.has(ppid)) children.set(ppid, []);
      children.get(ppid).push(pid);
    }
    const seen = new Set();
    const q = [rootPid];
    let totalKb = 0;
    while (q.length > 0) {
      const p = q.shift();
      if (seen.has(p)) continue;
      seen.add(p);
      totalKb += rssByPid.get(p) || 0;
      for (const c of children.get(p) || []) q.push(c);
    }
    return { procCount: seen.size, rssMB: Number((totalKb / 1024).toFixed(1)) };
  } catch {
    return { procCount: 0, rssMB: 0 };
  }
}

function buildLaunchArgs(profileDir, cdpPort, url) {
  // CRITICAL (Stage 3C): Do NOT pass --zan-invar-ui or --zan-shell-dir.
  // Native GPU UI must activate by default with zero React WebUI targets.
  return [
    `--user-data-dir=${profileDir}`,
    `--remote-debugging-port=${cdpPort}`,
    "--no-first-run",
    "--no-default-browser-check",
    "--disable-default-apps",
    "--no-proxy-server",
    "--window-size=1280,820",
    ...(process.platform === "darwin" ? ["--use-mock-keychain"] : []),
    ...(invarLib ? [`--zan-invar-lib=${invarLib}`] : []),
    url,
  ];
}

function spawnChromium(launchArgs) {
  const child = spawn(chromiumBin, launchArgs, { stdio: ["ignore", "pipe", "pipe"] });
  let stderrTail = "";
  child.stderr.on("data", (d) => {
    stderrTail = (stderrTail + d.toString()).slice(-2000);
  });
  const exitPromise = new Promise((resolve) => {
    child.once("exit", (code, signal) => resolve({ code: code ?? -1, signal: signal || null }));
  });
  return { child, exitPromise, getStderr: () => stderrTail };
}

const tmpRoot = fs.mkdtempSync(path.join(os.tmpdir(), "zan-native-e2e-"));
const tmpProfileDir = path.join(tmpRoot, "user-data");
fs.mkdirSync(tmpProfileDir, { recursive: true });

if (persistedFixture) {
  const zanDir = path.join(tmpProfileDir, "Zan");
  const profDir = path.join(zanDir, "profiles");
  fs.mkdirSync(profDir, { recursive: true });
  fs.writeFileSync(
    path.join(zanDir, "global.json"),
    JSON.stringify({
      spaces: [
        { id: "sp-home", name: "Home", profileId: "Default" },
        { id: "sp-fixture", name: FIXTURE_SPACE_NAME, profileId: "Default" },
      ],
    }),
  );
  fs.writeFileSync(
    path.join(profDir, "Default.json"),
    JSON.stringify({
      favorites: [{ id: "fav-1", title: FIXTURE_FAV_TITLE, url: "https://example.com/" }],
      folders: [],
      archivedTabs: [],
    }),
  );
}

const { server, port: httpPort } = await startFixtureServer();
const startUrl = `http://127.0.0.1:${httpPort}/?page=home`;
const nextUrl = `http://127.0.0.1:${httpPort}/?page=docs`;

let activeRun = null;
let pageCdp = null;
try {
  // --- Boot #1: Zero-flag default native GPU verification ---
  const cdpPort1 = await pickFreePort();
  activeRun = spawnChromium(buildLaunchArgs(tmpProfileDir, cdpPort1, startUrl));

  const versionInfo = await waitFor(
    () => fetchJson(`http://127.0.0.1:${cdpPort1}/json/version`),
    20000,
    "CDP /json/version",
  );
  const targetsUrl1 = `http://127.0.0.1:${cdpPort1}/json/list`;
  const pageTarget = await waitFor(async () => {
    const list = await fetchJson(targetsUrl1);
    return list.find((t) => t.type === "page" && typeof t.url === "string" && t.url.includes("page=home"));
  }, 20000, "initial native web page target");

  const allTargets = await fetchJson(targetsUrl1);
  const zanShellTargets = allTargets.filter(
    (t) => typeof t.url === "string" && t.url.startsWith("chrome://zan-shell.top-chrome"),
  ).length;
  if (zanShellTargets !== 0) {
    throw new Error(`Expected 0 legacy React zan-shell WebUI targets, got ${zanShellTargets}`);
  }

  pageCdp = new CdpClient(pageTarget.webSocketDebuggerUrl);
  await pageCdp.connect({ enablePageDomains: true });
  const initialMarker = await waitFor(
    () => pageCdp.eval("document.getElementById('marker')?.textContent || ''"),
    10000,
    "initial fixture DOM",
  );
  if (initialMarker !== "home") {
    throw new Error(`Unexpected initial marker: ${initialMarker}`);
  }

  // Positive proof that Pion + Invar native GPU sidebar actually mounted and is live in OS AX/UIA.
  const axNodesBoot1 = await waitForNativeAxLabel(activeRun.child.pid, "Address Bar", 15000);
  if (!hasNativeAxLabel(axNodesBoot1, "New tab")) {
    await waitForNativeAxLabel(activeRun.child.pid, "New tab", 10000);
  }
  await waitForNativeAxLabel(activeRun.child.pid, "Zan Native E2E - home", 10000);

  let persistedUiVerifiedBoot1 = false;
  if (persistedFixture) {
    await waitForNativeAxLabel(activeRun.child.pid, FIXTURE_FAV_TITLE, 10000);
    await waitForNativeAxLabel(activeRun.child.pid, `Space ${FIXTURE_SPACE_NAME}`, 10000);
    persistedUiVerifiedBoot1 = true;
  }

  const shots = [];
  if (shotsDir) {
    shots.push(await pageCdp.screenshot(path.join(shotsDir, "01_home.png")));
  }

  await pageCdp.send("Page.navigate", { url: nextUrl });
  const nextMarker = await waitFor(
    async () => {
      const m = await pageCdp.eval("document.getElementById('marker')?.textContent || ''");
      return m === "docs" ? m : null;
    },
    10000,
    "navigated fixture DOM",
  );
  if (nextMarker !== "docs") {
    throw new Error(`Unexpected navigated marker: ${nextMarker}`);
  }
  if (shotsDir) {
    shots.push(await pageCdp.screenshot(path.join(shotsDir, "02_docs.png")));
    if (shots.length === 2 && shots[0].sha256 === shots[1].sha256) {
      throw new Error("Expected distinct screenshot SHA-256 hashes between home and docs");
    }
  }
  if (pageCdp.errors.length > 0) {
    throw new Error(`Uncaught runtime exceptions on fixture page: ${JSON.stringify(pageCdp.errors)}`);
  }

  // Real native GPU UI interaction: press `New tab` via OS AX/UIA and verify a new page target spawns.
  const pageCountBefore = (await fetchJson(targetsUrl1)).filter((t) => t.type === "page").length;
  pressNativeAxLabel(activeRun.child.pid, "New tab");
  const pageCountAfter = await waitFor(async () => {
    const cnt = (await fetchJson(targetsUrl1)).filter((t) => t.type === "page").length;
    return cnt > pageCountBefore ? cnt : null;
  }, 10000, "New tab target after native GPU AX press");

  const targetsAfter = await fetchJson(targetsUrl1);
  const zanShellTargetsAfter = targetsAfter.filter(
    (t) => typeof t.url === "string" && t.url.startsWith("chrome://zan-shell.top-chrome"),
  ).length;
  if (zanShellTargetsAfter !== 0) {
    throw new Error(`Expected 0 legacy WebUI targets after navigation/action, got ${zanShellTargetsAfter}`);
  }

  const mem = measureProcessTreeRssMB(activeRun.child.pid);
  pageCdp.close();
  pageCdp = null;

  const exit1 = await closeBrowserGracefully(
    versionInfo.webSocketDebuggerUrl,
    activeRun.child,
    activeRun.exitPromise,
  );
  if (exit1.code !== 0) {
    throw new Error(`Expected clean Chromium boot #1 exit code 0, got ${JSON.stringify(exit1)}`);
  }
  activeRun = null;

  // --- Boot #2 (when --persisted-store-fixture): verify store survives restart in live native UI ---
  let persistedUiVerifiedRestart = false;
  let restartExitCode = null;
  if (persistedFixture) {
    const cdpPort2 = await pickFreePort();
    activeRun = spawnChromium(buildLaunchArgs(tmpProfileDir, cdpPort2, startUrl));
    const versionInfo2 = await waitFor(
      () => fetchJson(`http://127.0.0.1:${cdpPort2}/json/version`),
      20000,
      "CDP /json/version (restart)",
    );
    await waitForNativeAxLabel(activeRun.child.pid, "Address Bar", 15000);
    await waitForNativeAxLabel(activeRun.child.pid, FIXTURE_FAV_TITLE, 10000);
    await waitForNativeAxLabel(activeRun.child.pid, `Space ${FIXTURE_SPACE_NAME}`, 10000);
    persistedUiVerifiedRestart = true;

    const exit2 = await closeBrowserGracefully(
      versionInfo2.webSocketDebuggerUrl,
      activeRun.child,
      activeRun.exitPromise,
    );
    restartExitCode = exit2.code;
    if (exit2.code !== 0) {
      throw new Error(`Expected clean Chromium boot #2 exit code 0, got ${JSON.stringify(exit2)}`);
    }
    activeRun = null;

    const globalJson = JSON.parse(fs.readFileSync(path.join(tmpProfileDir, "Zan", "global.json"), "utf8"));
    const profJson = JSON.parse(
      fs.readFileSync(path.join(tmpProfileDir, "Zan", "profiles", "Default.json"), "utf8"),
    );
    if (!Array.isArray(globalJson.spaces) || !globalJson.spaces.some((s) => s.name === FIXTURE_SPACE_NAME)) {
      throw new Error("Persisted store fixture space was unexpectedly modified or lost after restart");
    }
    if (!Array.isArray(profJson.favorites) || profJson.favorites[0]?.id !== "fav-1") {
      throw new Error("Persisted store fixture favorite was unexpectedly modified or lost after restart");
    }
  }

  console.log(
    JSON.stringify({
      ok: true,
      host: `Real Chromium (${versionInfo.Browser || "M159"})`,
      platform: process.platform,
      defaultNativeGpu: true,
      nativeAxVerified: true,
      nativeNewTabAction: { before: pageCountBefore, after: pageCountAfter },
      zanShellTargets,
      zanShellTargetsAfter,
      rssMB: mem.rssMB,
      procCount: mem.procCount,
      persistedStoreFixture: persistedFixture
        ? { boot1UiVerified: persistedUiVerifiedBoot1, restartUiVerified: persistedUiVerifiedRestart, restartExitCode }
        : false,
      exitCode: exit1.code,
      shots,
    }),
  );
} catch (err) {
  console.error("E2E_REAL_ENGINE_FAILED:", err?.stack || err);
  const stderr = activeRun?.getStderr?.() || "";
  if (stderr) console.error("STDERR_TAIL:\n" + stderr);
  process.exitCode = 1;
} finally {
  pageCdp?.close();
  if (activeRun?.child && activeRun.child.exitCode === null) {
    try {
      activeRun.child.kill("SIGKILL");
    } catch {}
  }
  server.close();
  fs.rmSync(tmpRoot, { recursive: true, force: true });
}
