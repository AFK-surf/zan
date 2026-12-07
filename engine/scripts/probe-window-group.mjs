#!/usr/bin/env node
// Wave 9 Unit 0 dual-platform (macOS + Windows) Route D behavioral & performance probe.
// Self-verifies against a real Chromium M159 Zan binary with zero external dependencies:
//   1. Single-Profile 0-overhead baseline (0 members, 1 zan-shell target, baseline RSS > 0)
//   2. Lazy member creation + 0 duplicate sidebar + REAL web viewport equality (inner & outer-inner) + OS parenting + keyboard input
//   3. Cross-Profile Cookie & localStorage isolation + host document.visibilityState === 'hidden'
//   4. 20x cross-Profile hot-switch IPC latency (median <= 16ms, p95 <= 33ms) + every switch returns true + post-hide/show re-attach
//   5. Host window move/resize + sidebar width resize real web viewport tracking (proving host width actually changed, <= 2px error)
//   6. Real 0-tab auto-teardown via Target.closeTarget -> member target disappears + RSS > 0 + clean exitCode 0 + member Profile Preferences untouched
import assert from "node:assert/strict";
import { execFileSync, spawn } from "node:child_process";
import fs from "node:fs";
import http from "node:http";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const repoDir = path.resolve(scriptDir, "..", "..");
const GLOBAL_DEADLINE_MS = 180_000;

function parseArgs(argv) {
  const out = { binary: "", shellDist: "", keepProfile: false, switches: 20 };
  for (let i = 2; i < argv.length; i++) {
    const a = argv[i];
    if (a === "--binary" && argv[i + 1]) out.binary = path.resolve(argv[++i]);
    else if (a === "--shell-dist" && argv[i + 1]) out.shellDist = path.resolve(argv[++i]);
    else if (a === "--switches" && argv[i + 1]) out.switches = Number(argv[++i]) || 20;
    else if (a === "--keep-profile") out.keepProfile = true;
  }
  return out;
}

function defaultBinary() {
  const manifest = JSON.parse(fs.readFileSync(path.join(repoDir, "engine-manifest.json"), "utf8"));
  const v = manifest.engineVersion;
  if (process.platform === "darwin") {
    return path.join(repoDir, ".engine", v, "darwin-arm64/Chromium.app/Contents/MacOS/Chromium");
  }
  if (process.platform === "win32") {
    return path.join(repoDir, ".engine", v, "win32-x64/chrome.exe");
  }
  throw new Error(`Unsupported platform ${process.platform}; pass --binary explicitly.`);
}

export function assertDragSamplesAligned(samples, initialHostBounds, tolerancePx = 2) {
  assert.ok(Array.isArray(samples) && samples.length > 0, "Expected non-empty dragSamples");
  let prevHost = initialHostBounds || null;
  for (const s of samples) {
    assert.ok(s && s.hostContentBounds && s.memberBounds, `Step ${s?.step}: missing hostContentBounds or memberBounds: ${JSON.stringify(s)}`);
    const h = s.hostContentBounds;
    const m = s.memberBounds;
    for (const key of ["x", "y", "width", "height"]) {
      assert.ok(Number.isFinite(h[key]) && Number.isFinite(m[key]), `Step ${s.step}: non-finite ${key}: ${JSON.stringify(s)}`);
    }
    assert.ok(h.width > 0 && h.height > 0 && m.width > 0 && m.height > 0, `Step ${s.step}: empty bounds: ${JSON.stringify(s)}`);
    if (prevHost && Number.isFinite(prevHost.x) && Number.isFinite(prevHost.y)) {
      const moved = h.x !== prevHost.x || h.y !== prevHost.y;
      assert.ok(moved, `Step ${s.step}: host did not move from (${prevHost.x},${prevHost.y}) -> (${h.x},${h.y})`);
    }
    const dLeft = Math.abs(h.x - m.x);
    const dTop = Math.abs(h.y - m.y);
    const dRight = Math.abs((h.x + h.width) - (m.x + m.width));
    const dBottom = Math.abs((h.y + h.height) - (m.y + m.height));
    assert.ok(
      dLeft <= tolerancePx && dTop <= tolerancePx && dRight <= tolerancePx && dBottom <= tolerancePx,
      `Step ${s.step}: member drifted from host beyond ${tolerancePx}px (dLeft=${dLeft}, dTop=${dTop}, dRight=${dRight}, dBottom=${dBottom}) host=${JSON.stringify(h)} member=${JSON.stringify(m)}`
    );
    prevHost = h;
  }
}

function sleep(ms) {
  return new Promise((r) => setTimeout(r, ms));
}

async function fetchJson(url, timeoutMs = 8000) {
  const res = await fetch(url, { signal: AbortSignal.timeout(timeoutMs) });
  if (!res.ok) throw new Error(`HTTP ${res.status} for ${url}`);
  return res.json();
}

function measureProcessTreeRssMB(rootPid) {
  try {
    if (process.platform === "win32") {
      const ps = `
        $all = Get-CimInstance Win32_Process | Select-Object ProcessId,ParentProcessId,WorkingSetSize;
        $byP = @{};
        foreach ($p in $all) {
          $pp = [int]$p.ParentProcessId;
          $cp = [int]$p.ProcessId;
          if (-not $byP.ContainsKey($pp)) { $byP[$pp] = New-Object System.Collections.ArrayList };
          [void]$byP[$pp].Add($cp);
        }
        $seen = New-Object System.Collections.Generic.HashSet[int];
        $q = New-Object System.Collections.Generic.Queue[int];
        $q.Enqueue([int]${rootPid}); [void]$seen.Add([int]${rootPid});
        while ($q.Count -gt 0) {
          $cur = $q.Dequeue();
          if ($byP.ContainsKey($cur)) { foreach ($c in $byP[$cur]) { if ($seen.Add([int]$c)) { $q.Enqueue([int]$c) } } }
        }
        $sum = ($all | Where-Object { $seen.Contains([int]$_.ProcessId) } | Measure-Object -Property WorkingSetSize -Sum).Sum;
        Write-Output "$($seen.Count) $sum"
      `;
      const out = execFileSync("powershell", ["-NoProfile", "-Command", ps], {
        encoding: "utf8",
        timeout: 15000,
      }).trim();
      const [countStr, bytesStr] = out.split(/\s+/);
      return { procCount: Number(countStr) || 0, rssMB: Number(((Number(bytesStr) || 0) / (1024 * 1024)).toFixed(1)) };
    }
    const out = execFileSync("ps", ["-axo", "pid=,ppid=,rss="], { encoding: "utf8", timeout: 10000 });
    const rows = out
      .split("\n")
      .map((l) => l.trim().split(/\s+/).map(Number))
      .filter((r) => r.length === 3 && !Number.isNaN(r[0]));
    const children = new Map();
    const rssByPid = new Map();
    for (const [pid, ppid, rssKb] of rows) {
      rssByPid.set(pid, rssKb);
      if (!children.has(ppid)) children.set(ppid, []);
      children.get(ppid).push(pid);
    }
    const seen = new Set([rootPid]);
    const queue = [rootPid];
    while (queue.length > 0) {
      const cur = queue.shift();
      for (const ch of children.get(cur) || []) {
        if (!seen.has(ch)) {
          seen.add(ch);
          queue.push(ch);
        }
      }
    }
    let totalKb = 0;
    for (const pid of seen) totalKb += rssByPid.get(pid) || 0;
    return { procCount: seen.size, rssMB: Number((totalKb / 1024).toFixed(1)) };
  } catch {
    return { procCount: 0, rssMB: -1 };
  }
}

class CdpClient {
  constructor(wsUrl) {
    this.wsUrl = wsUrl;
    this.nextId = 1;
    this.pending = new Map();
    this.closed = false;
  }
  rejectAll(err) {
    for (const { reject, timer } of this.pending.values()) {
      clearTimeout(timer);
      reject(err);
    }
    this.pending.clear();
  }
  async connect(timeoutMs = 10000) {
    this.ws = new WebSocket(this.wsUrl);
    await new Promise((resolve, reject) => {
      const timer = setTimeout(() => reject(new Error(`CDP connect timed out: ${this.wsUrl}`)), timeoutMs);
      this.ws.addEventListener(
        "open",
        () => {
          clearTimeout(timer);
          resolve();
        },
        { once: true }
      );
      this.ws.addEventListener(
        "error",
        (ev) => {
          clearTimeout(timer);
          reject(new Error(`CDP connect error: ${ev?.message || this.wsUrl}`));
        },
        { once: true }
      );
    });
    this.ws.addEventListener("close", () => {
      this.closed = true;
      this.rejectAll(new Error(`CDP socket closed: ${this.wsUrl}`));
    });
    this.ws.addEventListener("error", (ev) => {
      this.closed = true;
      this.rejectAll(new Error(`CDP socket error: ${ev?.message || this.wsUrl}`));
    });
    this.ws.addEventListener("message", (ev) => {
      const msg = JSON.parse(String(ev.data));
      if (msg.id && this.pending.has(msg.id)) {
        const { resolve, reject, timer } = this.pending.get(msg.id);
        clearTimeout(timer);
        this.pending.delete(msg.id);
        if (msg.error) reject(new Error(msg.error.message || JSON.stringify(msg.error)));
        else resolve(msg.result);
      }
    });
  }
  send(method, params = {}, timeoutMs = 15000) {
    if (this.closed || !this.ws || this.ws.readyState !== WebSocket.OPEN) {
      return Promise.reject(new Error(`CDP socket not open for ${method}`));
    }
    const id = this.nextId++;
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => {
        this.pending.delete(id);
        reject(new Error(`CDP ${method} timed out after ${timeoutMs}ms`));
      }, timeoutMs);
      this.pending.set(id, { resolve, reject, timer });
      try {
        this.ws.send(JSON.stringify({ id, method, params }));
      } catch (err) {
        clearTimeout(timer);
        this.pending.delete(id);
        reject(err);
      }
    });
  }
  async evalAsync(expression, timeoutMs = 15000) {
    const res = await this.send(
      "Runtime.evaluate",
      {
        expression,
        awaitPromise: true,
        returnByValue: true,
      },
      timeoutMs
    );
    if (res.exceptionDetails) {
      throw new Error(`Runtime exception: ${JSON.stringify(res.exceptionDetails)}`);
    }
    return res.result?.value;
  }
  close() {
    this.closed = true;
    this.rejectAll(new Error("CDP client closed"));
    try {
      this.ws?.close();
    } catch {}
  }
}

function startProbeServer() {
  return new Promise((resolve) => {
    const server = http.createServer((req, res) => {
      const u = new URL(req.url, "http://127.0.0.1");
      if (u.pathname !== "/probe") {
        res.writeHead(204);
        res.end();
        return;
      }
      const tag = u.searchParams.get("tag") || "UNKNOWN";
      res.writeHead(200, {
        "Content-Type": "text/html; charset=utf-8",
        "Set-Cookie": `zan_profile_probe=${encodeURIComponent(tag)}; Path=/`,
      });
      res.end(`<!doctype html>
<html><head><title>PROBE_${tag}</title></head>
<body style="margin:0;padding:24px;font-family:sans-serif;background:${tag === "HOST_A" ? "#e8f0fe" : "#fce8e6"}">
  <h1 id="tag">${tag}</h1>
  <input id="ime" value="" />
  <script>localStorage.setItem('zan_tag', ${JSON.stringify(tag)});</script>
</body></html>`);
    });
    server.listen(0, "127.0.0.1", () => {
      const { port } = server.address();
      resolve({ server, baseUrl: `http://127.0.0.1:${port}` });
    });
  });
}

function stats(arr) {
  const s = [...arr].sort((a, b) => a - b);
  const p = (q) => s[Math.min(s.length - 1, Math.floor(q * (s.length - 1)))];
  return {
    n: s.length,
    min: Number(s[0].toFixed(2)),
    median: Number(p(0.5).toFixed(2)),
    p95: Number(p(0.95).toFixed(2)),
    max: Number(s[s.length - 1].toFixed(2)),
  };
}

async function waitForDevToolsPort(userDataDir, timeoutMs = 20000) {
  const portFile = path.join(userDataDir, "DevToolsActivePort");
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    if (fs.existsSync(portFile)) {
      const lines = fs.readFileSync(portFile, "utf8").trim().split(/\r?\n/);
      const port = Number(lines[0]);
      if (port > 0 && lines[1]) return { port, browserWsPath: lines[1] };
    }
    await sleep(100);
  }
  throw new Error(`Timed out waiting for ${portFile}`);
}

async function waitForTarget(port, predicate, timeoutMs = 15000) {
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    try {
      const list = await fetchJson(`http://127.0.0.1:${port}/json/list`);
      const found = list.find(predicate);
      if (found) return { target: found, all: list };
    } catch {}
    await sleep(100);
  }
  throw new Error("Timed out waiting for CDP target");
}

async function waitForTargetGone(port, predicate, timeoutMs = 10000) {
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    try {
      const list = await fetchJson(`http://127.0.0.1:${port}/json/list`);
      if (!list.some(predicate)) return true;
    } catch {}
    await sleep(100);
  }
  return false;
}

async function waitForProbeDocument(cdp, timeoutMs = 10000) {
  const deadline = Date.now() + timeoutMs;
  while (Date.now() < deadline) {
    try {
      const ok = await cdp.evalAsync(
        "location.pathname === '/probe' && document.readyState === 'complete' && Boolean(localStorage.getItem('zan_tag'))"
      );
      if (ok) return;
    } catch {}
    await sleep(100);
  }
  throw new Error("Timed out waiting for /probe document commit");
}

async function readViewport(cdp) {
  return cdp.evalAsync(
    "({ innerWidth: window.innerWidth, innerHeight: window.innerHeight, outerWidth: window.outerWidth, outerHeight: window.outerHeight, screenX: window.screenX, screenY: window.screenY, visibilityState: document.visibilityState })"
  );
}

async function main() {
  const opts = parseArgs(process.argv);
  const binary = opts.binary || defaultBinary();
  assert.ok(fs.existsSync(binary), `Binary not found: ${binary}`);

  const { server, baseUrl } = await startProbeServer();
  const userDataDir = fs.mkdtempSync(path.join(os.tmpdir(), "zan-wave9-u0-"));
  const args = [
    "--enable-zan-shell",
    `--user-data-dir=${userDataDir}`,
    "--remote-debugging-port=0",
    "--no-first-run",
    "--no-default-browser-check",
    "--disable-background-networking",
    "--window-size=1280,820",
    "--window-position=80,80",
  ];
  if (process.platform === "darwin") {
    args.push("--use-mock-keychain");
  }
  if (opts.shellDist) {
    args.push(`--zan-shell-dir=${opts.shellDist}`);
  }

  let proc;
  let browserCdp;
  let shellCdp;
  let hostTabCdp;
  let memberTabCdp;

  const hardTimer = setTimeout(() => {
    console.error(`PROBE_FAILED: global hard deadline (${GLOBAL_DEADLINE_MS}ms) exceeded`);
    try {
      proc?.kill("SIGKILL");
    } catch {}
    try {
      server.close();
    } catch {}
    process.exit(1);
  }, GLOBAL_DEADLINE_MS);
  hardTimer.unref?.();

  try {
    proc = spawn(binary, args, { stdio: ["ignore", "pipe", "pipe"] });
    const exitPromise = new Promise((resolve) => proc.once("exit", (code, signal) => resolve({ code, signal })));

    const { port, browserWsPath } = await waitForDevToolsPort(userDataDir);
    browserCdp = new CdpClient(`ws://127.0.0.1:${port}${browserWsPath}`);
    await browserCdp.connect();

    const { target: shellTarget } = await waitForTarget(
      port,
      (t) => t.url && t.url.startsWith("chrome://zan-shell.top-chrome")
    );
    shellCdp = new CdpClient(shellTarget.webSocketDebuggerUrl);
    await shellCdp.connect();

    for (let i = 0; i < 60; i++) {
      const ready = await shellCdp.evalAsync("Boolean(window.zan && window.zan.windowGroupState)");
      if (ready) break;
      await sleep(100);
    }

    // Gate 1: Single-Profile baseline
    const state0 = await shellCdp.evalAsync("window.zan.windowGroupState()");
    assert.equal(state0.members.length, 0, "Expected 0 member browsers in single-Profile mode");
    assert.equal(state0.activeProfileId, state0.hostProfileId);
    const list0 = await fetchJson(`http://127.0.0.1:${port}/json/list`);
    const shellTargets0 = list0.filter((t) => (t.url || "").startsWith("chrome://zan-shell.top-chrome")).length;
    assert.equal(shellTargets0, 1, `Expected 1 zan-shell target, got ${shellTargets0}`);
    const baselineMem = measureProcessTreeRssMB(proc.pid);
    assert.ok(baselineMem.rssMB > 0 && baselineMem.procCount > 0, `Invalid baseline RSS: ${JSON.stringify(baselineMem)}`);

    // Open Host Profile A probe page & capture REAL web viewport while host is active
    await shellCdp.evalAsync(`window.zan.createTab(${JSON.stringify(`${baseUrl}/probe?tag=HOST_A`)})`);
    const { target: hostTab } = await waitForTarget(port, (t) => (t.url || "").includes("tag=HOST_A"));
    hostTabCdp = new CdpClient(hostTab.webSocketDebuggerUrl);
    await hostTabCdp.connect();
    await waitForProbeDocument(hostTabCdp);
    const hostViewportInitial = await readViewport(hostTabCdp);
    assert.equal(hostViewportInitial.visibilityState, "visible", "Host tab must start visible");

    // Gate 2: Create Profile B and show member in the SAME window
    const profileB = await shellCdp.evalAsync('window.zan.createProfile("Wave9 Probe B")');
    assert.ok(profileB && profileB.id, `createProfile failed: ${JSON.stringify(profileB)}`);

    const shownB = await shellCdp.evalAsync(
      `window.zan.showProfileInWindow(${JSON.stringify(profileB.id)}, ${JSON.stringify(`${baseUrl}/probe?tag=MEMBER_B`)})`
    );
    assert.equal(shownB, true, "showProfileInWindow(profileB) returned false");

    const { target: memberTab } = await waitForTarget(port, (t) => (t.url || "").includes("tag=MEMBER_B"));
    memberTabCdp = new CdpClient(memberTab.webSocketDebuggerUrl);
    await memberTabCdp.connect();
    await waitForProbeDocument(memberTabCdp);
    await sleep(250);

    const state1 = await shellCdp.evalAsync("window.zan.windowGroupState()");
    assert.equal(state1.activeProfileId, profileB.id);
    assert.equal(state1.members.length, 1);
    const m1 = state1.members[0];
    assert.equal(m1.visible, true);
    assert.equal(m1.attachedToHost, true, "Member window must be attached to host window at OS level");

    // Non-tautological REAL web viewport comparison (catches macOS 32px/86px & Windows frame insets!)
    const memberViewportInitial = await readViewport(memberTabCdp);
    const viewportDeltaInitial = {
      widthDeltaPx: Math.abs(hostViewportInitial.innerWidth - memberViewportInitial.innerWidth),
      heightDeltaPx: Math.abs(hostViewportInitial.innerHeight - memberViewportInitial.innerHeight),
      memberOuterMinusInnerW: memberViewportInitial.outerWidth - memberViewportInitial.innerWidth,
      memberOuterMinusInnerH: memberViewportInitial.outerHeight - memberViewportInitial.innerHeight,
    };
    assert.ok(
      viewportDeltaInitial.widthDeltaPx <= 2 && viewportDeltaInitial.heightDeltaPx <= 2,
      `Member web viewport mismatch vs host: host=${JSON.stringify(hostViewportInitial)} member=${JSON.stringify(memberViewportInitial)}`
    );

    // Real keyboard input into member <input id="ime">
    await memberTabCdp.evalAsync("document.getElementById('ime').focus()");
    for (const ch of "zan") {
      await memberTabCdp.send("Input.dispatchKeyEvent", { type: "keyDown", text: ch, unmodifiedText: ch, key: ch });
      await memberTabCdp.send("Input.dispatchKeyEvent", { type: "keyUp", key: ch });
    }
    const memberInput = await memberTabCdp.evalAsync(
      "({ activeId: document.activeElement?.id || null, hasFocus: document.hasFocus(), value: document.getElementById('ime')?.value || '' })"
    );
    assert.equal(memberInput.activeId, "ime", `Member input did not receive focus: ${JSON.stringify(memberInput)}`);
    assert.equal(memberInput.value, "zan", `Member keyboard input failed: ${JSON.stringify(memberInput)}`);

    const list1 = await fetchJson(`http://127.0.0.1:${port}/json/list`);
    const shellTargets1 = list1.filter((t) => (t.url || "").startsWith("chrome://zan-shell.top-chrome")).length;
    assert.equal(shellTargets1, 1, `Member Browser must NOT create a second zan-shell target (got ${shellTargets1})`);
    const withMemberMem = measureProcessTreeRssMB(proc.pid);
    assert.ok(withMemberMem.rssMB > 0 && withMemberMem.procCount > 0, `Invalid withMember RSS: ${JSON.stringify(withMemberMem)}`);

    // Gate 3: Real Cookie + localStorage isolation + host document.visibilityState === 'hidden'
    const hostStorage = await hostTabCdp.evalAsync(
      "({ cookie: document.cookie, ls: localStorage.getItem('zan_tag'), vis: document.visibilityState })"
    );
    const memberStorage = await memberTabCdp.evalAsync(
      "({ cookie: document.cookie, ls: localStorage.getItem('zan_tag'), vis: document.visibilityState })"
    );
    assert.ok(hostStorage.cookie.includes("zan_profile_probe=HOST_A"), `Host cookie mismatch: ${hostStorage.cookie}`);
    assert.equal(hostStorage.ls, "HOST_A");
    assert.equal(hostStorage.vis, "hidden", "Host web contents MUST be document.visibilityState==='hidden' while member is active");
    assert.ok(memberStorage.cookie.includes("zan_profile_probe=MEMBER_B"), `Member cookie mismatch: ${memberStorage.cookie}`);
    assert.equal(memberStorage.ls, "MEMBER_B");
    assert.equal(memberStorage.vis, "visible", "Active member web contents must be visible");

    // Gate 4: 20x cross-Profile hot-switch IPC latency + every switch returns true + re-attach invariant
    const switchSamples = [];
    for (let i = 0; i < opts.switches; i++) {
      const targetId = i % 2 === 0 ? state0.hostProfileId : profileB.id;
      const res = await shellCdp.evalAsync(`(async () => {
        const t0 = performance.now();
        const ok = await window.zan.showProfileInWindow(${JSON.stringify(targetId)});
        return { ok, ms: performance.now() - t0 };
      })()`);
      assert.equal(res.ok, true, `Hot-switch #${i} to ${targetId} returned ${res.ok}`);
      switchSamples.push(res.ms);
    }
    const latencyStats = stats(switchSamples);
    assert.ok(latencyStats.median <= 16, `Hot-switch IPC median ${latencyStats.median}ms > 16ms budget`);
    assert.ok(latencyStats.p95 <= 33, `Hot-switch IPC p95 ${latencyStats.p95}ms > 33ms budget`);

    // Verify Host returns to visibilityState === 'visible' when switched back
    const backHostOk = await shellCdp.evalAsync(`window.zan.showProfileInWindow(${JSON.stringify(state0.hostProfileId)})`);
    assert.equal(backHostOk, true, "showProfileInWindow(host) returned false");
    await sleep(100);
    const hostVisBack = await hostTabCdp.evalAsync("document.visibilityState");
    assert.equal(hostVisBack, "visible", "Host tab must return to visibilityState==='visible'");

    // Switch back to Profile B and verify OS parent attachment survived repeated Hide/Show cycles
    const backMemberOk = await shellCdp.evalAsync(`window.zan.showProfileInWindow(${JSON.stringify(profileB.id)})`);
    assert.equal(backMemberOk, true, "showProfileInWindow(profileB) after cycles returned false");
    await sleep(100);
    const stateAfterCycles = await shellCdp.evalAsync("window.zan.windowGroupState()");
    assert.equal(stateAfterCycles.members[0].attachedToHost, true, "Member lost OS parent attachment after Hide/Show cycles");

    // Gate 5: Host window continuous drag/move/resize + sidebar width resize real web viewport & screen-position tracking
    const winInfo = await browserCdp.send("Browser.getWindowForTarget", { targetId: hostTab.id });
    const prevWinBounds = winInfo.bounds;
    const baseLeft = prevWinBounds.left ?? 80;
    const baseTop = prevWinBounds.top ?? 80;
    const baseW = prevWinBounds.width ?? 1280;
    const baseH = prevWinBounds.height ?? 820;
    const dragSamples = [];
    for (let step = 1; step <= 4; step++) {
      const targetLeft = baseLeft + step * 10;
      const targetTop = baseTop + step * 8;
      await browserCdp.send("Browser.setWindowBounds", {
        windowId: winInfo.windowId,
        bounds: { left: targetLeft, top: targetTop, width: baseW, height: baseH },
      });
      await sleep(30);
      const vpNow = await readViewport(memberTabCdp);
      const groupNow = await shellCdp.evalAsync("window.zan.windowGroupState()");
      dragSamples.push({
        step,
        targetLeft,
        targetTop,
        memberScreenX: vpNow.screenX,
        memberScreenY: vpNow.screenY,
        memberBounds: groupNow.members[0]?.bounds || null,
        hostContentBounds: groupNow.hostContentBounds || null,
      });
    }
    assertDragSamplesAligned(dragSamples, state1.hostContentBounds, 2);
    await browserCdp.send("Browser.setWindowBounds", {
      windowId: winInfo.windowId,
      bounds: {
        left: baseLeft + 40,
        top: baseTop + 30,
        width: baseW + 120,
        height: baseH + 60,
      },
    });
    await sleep(250);
    const memberVpAfterWin = await readViewport(memberTabCdp);
    const groupAfterWin = await shellCdp.evalAsync("window.zan.windowGroupState()");
    assert.equal(await shellCdp.evalAsync(`window.zan.showProfileInWindow(${JSON.stringify(state0.hostProfileId)})`), true);
    await sleep(150);
    const hostVpAfterWin = await readViewport(hostTabCdp);
    assert.ok(
      hostVpAfterWin.innerWidth > hostViewportInitial.innerWidth,
      `Host window resize did not grow innerWidth: before=${hostViewportInitial.innerWidth} after=${hostVpAfterWin.innerWidth}`
    );
    const vpDeltaWin = {
      widthDeltaPx: Math.abs(hostVpAfterWin.innerWidth - memberVpAfterWin.innerWidth),
      heightDeltaPx: Math.abs(hostVpAfterWin.innerHeight - memberVpAfterWin.innerHeight),
      memberScreenDeltaX: memberVpAfterWin.screenX - memberViewportInitial.screenX,
      memberScreenDeltaY: memberVpAfterWin.screenY - memberViewportInitial.screenY,
      hostContentBounds: groupAfterWin.hostContentBounds || null,
      memberBounds: groupAfterWin.members[0]?.bounds || null,
    };
    assert.ok(
      vpDeltaWin.widthDeltaPx <= 2 && vpDeltaWin.heightDeltaPx <= 2,
      `Post-window-resize viewport mismatch: host=${JSON.stringify(hostVpAfterWin)} member=${JSON.stringify(memberVpAfterWin)}`
    );
    if (vpDeltaWin.hostContentBounds && vpDeltaWin.memberBounds) {
      assert.ok(
        Math.abs(vpDeltaWin.hostContentBounds.x - vpDeltaWin.memberBounds.x) <= 2 &&
          Math.abs(vpDeltaWin.hostContentBounds.y - vpDeltaWin.memberBounds.y) <= 2,
        `Member screen origin did not follow host content origin: ${JSON.stringify(vpDeltaWin)}`
      );
    }

    assert.equal(await shellCdp.evalAsync(`window.zan.showProfileInWindow(${JSON.stringify(profileB.id)})`), true);
    await shellCdp.evalAsync("window.zan.setSidebarWidth(290)");
    await sleep(250);
    const memberVpAfterSidebar = await readViewport(memberTabCdp);
    assert.equal(await shellCdp.evalAsync(`window.zan.showProfileInWindow(${JSON.stringify(state0.hostProfileId)})`), true);
    await sleep(150);
    const hostVpAfterSidebar = await readViewport(hostTabCdp);
    assert.notEqual(
      hostVpAfterSidebar.innerWidth,
      hostVpAfterWin.innerWidth,
      `setSidebarWidth(290) did not change host innerWidth (remained ${hostVpAfterSidebar.innerWidth})`
    );
    const vpDeltaSidebar = {
      widthDeltaPx: Math.abs(hostVpAfterSidebar.innerWidth - memberVpAfterSidebar.innerWidth),
      heightDeltaPx: Math.abs(hostVpAfterSidebar.innerHeight - memberVpAfterSidebar.innerHeight),
    };
    assert.ok(
      vpDeltaSidebar.widthDeltaPx <= 2 && vpDeltaSidebar.heightDeltaPx <= 2,
      `Post-sidebar-resize viewport mismatch: host=${JSON.stringify(hostVpAfterSidebar)} member=${JSON.stringify(memberVpAfterSidebar)}`
    );

    // Gate 6: Real 0-tab auto-teardown (close last tab in Profile B directly via CDP -> native Browser::TabStripEmpty)
    assert.equal(await shellCdp.evalAsync(`window.zan.showProfileInWindow(${JSON.stringify(profileB.id)})`), true);
    await sleep(100);
    memberTabCdp.close();
    memberTabCdp = null;
    await browserCdp.send("Target.closeTarget", { targetId: memberTab.id });
    const memberTargetGone = await waitForTargetGone(port, (t) => (t.url || "").includes("tag=MEMBER_B"), 10000);
    assert.equal(memberTargetGone, true, "MEMBER_B target failed to disappear from /json/list after closing its last tab");
    await sleep(300);
    const stateAfterZeroTabs = await shellCdp.evalAsync("window.zan.windowGroupState()");
    assert.equal(stateAfterZeroTabs.members.length, 0, "Member browser leaked after its last tab closed");
    assert.equal(stateAfterZeroTabs.activeProfileId, state0.hostProfileId);
    const hostVisAfterZeroTabs = await hostTabCdp.evalAsync("document.visibilityState");
    assert.equal(hostVisAfterZeroTabs, "visible", "Host tab must become visible again after member 0-tab teardown");
    const afterCloseMem = measureProcessTreeRssMB(proc.pid);
    assert.ok(afterCloseMem.rssMB > 0 && afterCloseMem.procCount > 0, `Invalid afterClose RSS: ${JSON.stringify(afterCloseMem)}`);

    await Promise.race([browserCdp.send("Browser.close").catch(() => {}), sleep(5000)]);
    const exit = await Promise.race([
      exitPromise,
      sleep(10000).then(() => ({ code: -1, signal: "TIMEOUT" })),
    ]);
    assert.equal(exit.code, 0, `Expected clean exitCode=0, got ${JSON.stringify(exit)}`);

    // Verify member Profile's Preferences were NOT mutated with collapsed vertical_tabs
    let memberVerticalTabsCollapsed = null;
    const memberPrefsPath = path.join(userDataDir, profileB.id, "Preferences");
    if (fs.existsSync(memberPrefsPath)) {
      const prefs = JSON.parse(fs.readFileSync(memberPrefsPath, "utf8"));
      memberVerticalTabsCollapsed = prefs?.vertical_tabs?.collapsed_state ?? null;
      assert.notEqual(
        memberVerticalTabsCollapsed,
        true,
        `Member Profile Preferences was polluted with vertical_tabs.collapsed_state=true`
      );
    }

    const report = {
      platform: `${process.platform}-${process.arch}`,
      ok: true,
      shellTargetsBaseline: shellTargets0,
      shellTargetsWithMember: shellTargets1,
      cookieAndStorageIsolated: true,
      hostHiddenWhileMemberActive: true,
      attachedToHostAfterCycles: true,
      zeroTabAutoTeardownVerified: true,
      memberInput,
      memberVerticalTabsCollapsed,
      viewportInitial: { host: hostViewportInitial, member: memberViewportInitial, delta: viewportDeltaInitial },
      dragSamples,
      viewportDeltaAfterWinResize: vpDeltaWin,
      viewportDeltaAfterSidebarResize: vpDeltaSidebar,
      hostInnerWidthProgression: {
        initial: hostViewportInitial.innerWidth,
        afterWinResize: hostVpAfterWin.innerWidth,
        afterSidebarResize: hostVpAfterSidebar.innerWidth,
      },
      switchIpcLatencyMs: latencyStats,
      memory: {
        baseline: baselineMem,
        withMember: withMemberMem,
        afterClose: afterCloseMem,
      },
      exitCode: exit.code,
    };
    console.log(JSON.stringify(report, null, 2));
  } finally {
    clearTimeout(hardTimer);
    memberTabCdp?.close();
    hostTabCdp?.close();
    shellCdp?.close();
    browserCdp?.close();
    if (proc && proc.exitCode === null) {
      try {
        proc.kill("SIGKILL");
      } catch {}
    }
    server.close();
    if (!opts.keepProfile) {
      try {
        fs.rmSync(userDataDir, { recursive: true, force: true, maxRetries: 6, retryDelay: 250 });
      } catch {}
    }
  }
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  main().catch((err) => {
    console.error("PROBE_FAILED:", err);
    process.exit(1);
  });
}
