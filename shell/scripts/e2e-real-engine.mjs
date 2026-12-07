#!/usr/bin/env node
/**
 * Real Chromium M159 engine E2E verifier for Zan Shell.
 * Boots the real Zan Chromium.app binary with --zan-shell-dir pointing at a temporary copy
 * of shell/public (+ synthetic update-status.json), connects over CDP, drives BOTH the
 * sidebar WebContents and the real ZanOverlayWidget WebContents, captures distinct screenshots
 * (verifying unique SHA-256 hashes), and cleans up its own PID + temp dirs.
 */
import crypto from "node:crypto";
import fs from "node:fs";
import http from "node:http";
import os from "node:os";
import path from "node:path";
import { spawn } from "node:child_process";

const args = process.argv.slice(2);
function flag(name, fallback = "") {
  const idx = args.indexOf(name);
  if (idx >= 0 && idx + 1 < args.length) return args[idx + 1];
  const pref = args.find((a) => a.startsWith(`${name}=`));
  return pref ? pref.slice(name.length + 1) : fallback;
}

const shellPublicDir = path.resolve(flag("--shell-dir"));
const chromiumBin = path.resolve(flag("--chromium-bin"));
const shotsDir = flag("--shots-dir") ? path.resolve(flag("--shots-dir")) : "";
const mode = flag("--mode", "settings"); // "settings" | "archive"

if (!fs.existsSync(path.join(shellPublicDir, "index.html"))) {
  console.error(`Missing shell/public/index.html at ${shellPublicDir}`);
  process.exit(1);
}
if (!fs.existsSync(chromiumBin)) {
  console.error(`Missing real Chromium binary at ${chromiumBin}`);
  process.exit(1);
}
if (shotsDir) fs.mkdirSync(shotsDir, { recursive: true });

const tmpRoot = fs.mkdtempSync(path.join(os.tmpdir(), "zan-real-e2e-"));
const tmpShellDir = path.join(tmpRoot, "shell-public");
const tmpProfileDir = path.join(tmpRoot, "profile");
fs.cpSync(shellPublicDir, tmpShellDir, { recursive: true });
fs.mkdirSync(tmpProfileDir, { recursive: true });

// Write a realistic update-status.json into the runtime shell dir to verify chrome:// XHR loading.
fs.writeFileSync(
  path.join(tmpShellDir, "update-status.json"),
  JSON.stringify(
    {
      state: "up_to_date",
      currentVersion: "0.3.3",
      bundleVersion: "0.3.3",
      checkedAt: "2026-12-07T13:25:00Z",
    },
    null,
    2,
  ),
);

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

class CdpClient {
  constructor(wsUrl) {
    this.wsUrl = wsUrl;
    this.nextId = 1;
    this.pending = new Map();
    this.consoleErrors = [];
  }
  async connect() {
    this.ws = new WebSocket(this.wsUrl);
    await new Promise((resolve, reject) => {
      this.ws.addEventListener("open", resolve, { once: true });
      this.ws.addEventListener("error", (e) => reject(new Error(`WS error: ${e.message || e}`)), { once: true });
    });
    this.ws.addEventListener("message", (ev) => {
      const msg = JSON.parse(String(ev.data));
      if (msg.id && this.pending.has(msg.id)) {
        const { resolve, reject } = this.pending.get(msg.id);
        this.pending.delete(msg.id);
        if (msg.error) reject(new Error(msg.error.message || JSON.stringify(msg.error)));
        else resolve(msg.result);
      } else if (msg.method === "Runtime.exceptionThrown") {
        this.consoleErrors.push(msg.params?.exceptionDetails?.text || "exception");
      } else if (msg.method === "Runtime.consoleAPICalled" && msg.params?.type === "error") {
        this.consoleErrors.push((msg.params.args || []).map((a) => a.value || a.description || "").join(" "));
      }
    });
    await this.send("Runtime.enable");
    await this.send("Page.enable");
  }
  send(method, params = {}) {
    const id = this.nextId++;
    return new Promise((resolve, reject) => {
      this.pending.set(id, { resolve, reject });
      this.ws.send(JSON.stringify({ id, method, params }));
    });
  }
  async eval(expr) {
    const res = await this.send("Runtime.evaluate", {
      expression: expr,
      awaitPromise: true,
      returnByValue: true,
    });
    if (res.exceptionDetails) {
      throw new Error(`Eval error: ${res.exceptionDetails.exception?.description || res.exceptionDetails.text}`);
    }
    return res.result?.value;
  }
  async screenshot(outPath) {
    const res = await this.send("Page.captureScreenshot", { format: "png" });
    const buf = Buffer.from(res.data, "base64");
    fs.writeFileSync(outPath, buf);
    const sha = crypto.createHash("sha256").update(buf).digest("hex");
    return { path: outPath, bytes: buf.length, sha256: sha };
  }
  close() {
    try {
      this.ws?.close();
    } catch {}
  }
}

const port = await pickFreePort();
const child = spawn(
  chromiumBin,
  [
    `--user-data-dir=${tmpProfileDir}`,
    `--zan-shell-dir=${tmpShellDir}`,
    `--remote-debugging-port=${port}`,
    "--no-first-run",
    "--no-default-browser-check",
    "--disable-default-apps",
    "--no-proxy-server",
    "--use-mock-keychain",
    "--window-size=1280,820",
    "about:blank",
  ],
  { stdio: ["ignore", "pipe", "pipe"] },
);

let stderrTail = "";
child.stderr.on("data", (d) => {
  stderrTail = (stderrTail + d.toString()).slice(-2000);
});

let sidebarCdp = null;
let overlayCdp = null;

try {
  const targetsUrl = `http://127.0.0.1:${port}/json/list`;
  const sidebarTarget = await waitFor(async () => {
    const list = await fetchJson(targetsUrl);
    return list.find(
      (t) =>
        typeof t.url === "string" &&
        t.url.startsWith("chrome://zan-shell.top-chrome") &&
        !t.url.includes("surface=overlay"),
    );
  }, 20000, "sidebar chrome://zan-shell.top-chrome target");

  sidebarCdp = new CdpClient(sidebarTarget.webSocketDebuggerUrl);
  await sidebarCdp.connect();

  const hostSummary = await waitFor(
    () =>
      sidebarCdp.eval(`(async () => {
        if (!window.zan) return null;
        const info = await window.zan.connect();
        const snap = await window.zan.getSnapshot();
        return {
          protocol: info.hostProtocol,
          chromiumVersion: info.chromiumVersion,
          capabilities: info.capabilities,
          tabCount: snap.tabs.length,
        };
      })()`),
    10000,
    "window.zan.connect",
  );
  console.log("HOST:", JSON.stringify(hostSummary));
  if (!hostSummary.capabilities.includes("overlay")) {
    throw new Error("Expected real Chromium host with overlay capability");
  }

  if (mode === "settings") {
    // 1. Trigger Settings via the sidebar More Menu -> Zan Settings (or openOverlay directly via UI keyboard shortcut Cmd+,)
    // First test that XHR works directly on chrome://zan-shell.top-chrome/
    const xhrCheck = await sidebarCdp.eval(`new Promise((resolve) => {
      const xhr = new XMLHttpRequest();
      xhr.open("GET", "/update-status.json", true);
      xhr.onload = () => resolve({ status: xhr.status, text: xhr.responseText });
      xhr.onerror = () => resolve({ status: -1, text: "" });
      xhr.send();
    })`);
    console.log("SIDEBAR_XHR:", JSON.stringify(xhrCheck));
    const parsedStatus = JSON.parse(xhrCheck.text || "{}");
    if (parsedStatus.state !== "up_to_date" || parsedStatus.currentVersion !== "0.3.3") {
      throw new Error(`Expected update-status.json via XHR in real Chromium, got: ${JSON.stringify(xhrCheck)}`);
    }

    // Wait until React's useZanShell has completed bridge.connect() & applied native hostInfo
    await waitFor(
      () =>
        sidebarCdp.eval(`(() => {
          const root = document.querySelector(".zan-root");
          return Boolean(root && root.classList.contains("mode-sidebar-only"));
        })()`),
      8000,
      "React sidebar native hostInfo hydration",
    );
    await new Promise((r) => setTimeout(r, 400));

    // Open Settings via real user click path: More Menu button -> "Zan settings"
    await sidebarCdp.eval(`(() => {
      const moreBtn = Array.from(document.querySelectorAll("button")).find(
        (b) => (b.getAttribute("aria-label") || b.title || "").toLowerCase().includes("more")
      );
      if (!moreBtn) throw new Error("More button not found in sidebar");
      moreBtn.click();
    })()`);
    // Wait for host-gated items ("Downloads") to prove hostInfo is ready, then click "Zan settings"
    const clickedText = await waitFor(
      () =>
        sidebarCdp.eval(`(() => {
          const items = Array.from(document.querySelectorAll(".zan-menu-item"));
          if (!items.some((b) => (b.textContent || "").includes("Downloads"))) return null;
          const item = items.find((b) => (b.textContent || "").includes("Zan settings"));
          if (!item) return null;
          item.click();
          return item.textContent.trim();
        })()`),
      5000,
      "Zan settings menu item click",
    );
    console.log("CLICKED_MENU_ITEM:", clickedText);

    const overlayTarget = await waitFor(async () => {
      const list = await fetchJson(targetsUrl);
      return list.find(
        (t) =>
          typeof t.url === "string" &&
          t.url.startsWith("chrome://zan-shell.top-chrome") &&
          t.url.includes("surface=overlay"),
      );
    }, 10000, "real ZanOverlayWidget WebContents");
    console.log("OVERLAY_URL:", overlayTarget.url);

    overlayCdp = new CdpClient(overlayTarget.webSocketDebuggerUrl);
    await overlayCdp.connect();

    // Wait for Settings dialog + real update status text inside the overlay!
    const modalMetrics = await waitFor(
      () =>
        overlayCdp.eval(`(() => {
          const modal = document.querySelector(".zan-settings-modal");
          const card = document.querySelector(".zan-settings-card");
          if (!modal || !card) return null;
          const text = modal.innerText || "";
          if (!text.includes("Zan 0.3.3 is up to date")) return null;
          const mRect = modal.getBoundingClientRect();
          const mStyle = getComputedStyle(modal);
          const cStyle = getComputedStyle(card);
          const rootStyle = getComputedStyle(document.querySelector(".zan-root"));
          const buttons = Array.from(modal.querySelectorAll(".zan-settings-tab, .zan-settings-chip-btn, .zan-settings-link-btn"));
          const vCenters = buttons.map((btn) => {
            const bRect = btn.getBoundingClientRect();
            const range = document.createRange();
            const textNodes = [];
            const walker = document.createTreeWalker(btn, NodeFilter.SHOW_TEXT);
            let n;
            while ((n = walker.nextNode())) {
              if (n.textContent && n.textContent.trim()) textNodes.push(n);
            }
            if (textNodes.length === 0) return { label: btn.innerText.trim(), deltaY: 0 };
            range.selectNodeContents(textNodes[0]);
            const tRect = range.getBoundingClientRect();
            const bMid = bRect.top + bRect.height / 2;
            const tMid = tRect.top + tRect.height / 2;
            return { label: btn.innerText.trim(), deltaY: Number((tMid - bMid).toFixed(2)) };
          });
          return {
            modalWidth: Math.round(mRect.width),
            modalBorderRadius: mStyle.borderRadius,
            cardBorderRadius: cStyle.borderRadius,
            vars: {
              separatorStrong: rootStyle.getPropertyValue("--separator-strong").trim(),
              rowHover: rootStyle.getPropertyValue("--row-hover").trim(),
              tabActiveBg: rootStyle.getPropertyValue("--tab-active-bg").trim(),
            },
            hasUpdateStatus: text.includes("Zan 0.3.3 is up to date"),
            quickLinkCount: modal.querySelectorAll(".zan-settings-quick-links button").length,
            maxAbsDeltaY: Math.max(...vCenters.map((v) => Math.abs(v.deltaY))),
            vCenters,
          };
        })()`),
      10000,
      "Settings modal with real XHR update status",
    );
    console.log("MODAL_GENERAL_METRICS:", JSON.stringify(modalMetrics));

    if (modalMetrics.modalWidth < 500) {
      throw new Error(`Expected wide overlay settings modal (>=500px), got ${modalMetrics.modalWidth}px`);
    }
    if (modalMetrics.modalBorderRadius === "0px") {
      throw new Error(`Outer .zan-settings-modal still has square corners (borderRadius=${modalMetrics.modalBorderRadius})`);
    }
    if (!modalMetrics.vars.separatorStrong || !modalMetrics.vars.rowHover || !modalMetrics.vars.tabActiveBg) {
      throw new Error(`Missing CSS vars: ${JSON.stringify(modalMetrics.vars)}`);
    }
    if (modalMetrics.maxAbsDeltaY > 1.0) {
      throw new Error(`Button vertical centering exceeded 1px: ${JSON.stringify(modalMetrics.vCenters)}`);
    }

    const shotHashes = new Set();
    if (shotsDir) {
      const s1 = await overlayCdp.screenshot(path.join(shotsDir, "01-real-overlay-settings-general.png"));
      console.log("SHOT_1:", JSON.stringify(s1));
      shotHashes.add(s1.sha256);
    }

    // Switch to Shortcuts tab & verify centering + capture distinct screenshot
    await overlayCdp.eval(`document.querySelector("#zan-settings-tab-shortcuts")?.click()`);
    await waitFor(
      () => overlayCdp.eval(`Boolean(document.querySelector("#zan-settings-panel-shortcuts"))`),
      5000,
      "Shortcuts tab panel",
    );
    if (shotsDir) {
      const s2 = await overlayCdp.screenshot(path.join(shotsDir, "02-real-overlay-settings-shortcuts.png"));
      console.log("SHOT_2:", JSON.stringify(s2));
      if (shotHashes.has(s2.sha256)) {
        throw new Error("Duplicate SHA-256 hash detected between General and Shortcuts screenshots!");
      }
      shotHashes.add(s2.sha256);
    }

    // Switch back to General and click "Passwords" quick link -> verify real Chromium opens chrome://password-manager/passwords!
    await overlayCdp.eval(`document.querySelector("#zan-settings-tab-general")?.click()`);
    await waitFor(
      () => overlayCdp.eval(`Boolean(document.querySelector("#zan-settings-panel-general"))`),
      5000,
      "General tab panel",
    );
    await overlayCdp.eval(`(() => {
      const btns = Array.from(document.querySelectorAll(".zan-settings-quick-links button"));
      const pw = btns.find((b) => b.innerText.includes("Passwords"));
      if (!pw) throw new Error("Passwords button not found");
      pw.click();
    })()`);

    const pwTab = await waitFor(
      () =>
        sidebarCdp.eval(`(async () => {
          const snap = await window.zan.getSnapshot();
          return snap.tabs.find((t) => String(t.url || "").startsWith("chrome://password-manager")) || null;
        })()`),
      8000,
      "real chrome://password-manager tab",
    );
    console.log("PASSWORDS_TAB:", JSON.stringify(pwTab));

    const errors = [...sidebarCdp.consoleErrors, ...overlayCdp.consoleErrors];
    console.log("CONSOLE_ERRORS:", JSON.stringify(errors));
    if (errors.some((e) => e.includes('URL scheme "chrome" is not supported'))) {
      throw new Error(`chrome:// fetch error still occurred: ${JSON.stringify(errors)}`);
    }
    console.log("ALL REAL CHROMIUM 0.3.3 SETTINGS CHECKS PASSED!");
  } else if (mode === "archive") {
    // Serve two tiny local pages so real Chromium commits real http://127.0.0.1 URLs.
    const testServer = http.createServer((req, res) => {
      console.log("TEST_SRV_HIT:", req.url);
      res.writeHead(200, { "Content-Type": "text/html; charset=utf-8" });
      res.end(`<!doctype html><title>Zan Test ${req.url}</title><h1>${req.url}</h1>`);
    });
    await new Promise((r) => testServer.listen(0, "127.0.0.1", r));
    const srvPort = testServer.address().port;
    const idleUrl = `http://127.0.0.1:${srvPort}/idle-page`;
    const activeUrl = `http://127.0.0.1:${srvPort}/active-page`;

    try {
      await waitFor(
        () =>
          sidebarCdp.eval(`Boolean(document.querySelector(".zan-root.mode-sidebar-only"))`),
        8000,
        "React sidebar hydration",
      );
      await new Promise((r) => setTimeout(r, 400));

      // Switch to Space "life" by clicking the Life space dot, then create /idle-page
      await sidebarCdp.eval(`(() => {
        const dot = Array.from(document.querySelectorAll("button")).find(
          (b) => (b.getAttribute("aria-label") || b.title || "").includes("Life")
        );
        if (!dot) throw new Error("Life space dot not found");
        dot.click();
      })()`);
      await waitFor(
        () =>
          sidebarCdp.eval(`(() => {
            const pill = document.querySelector(".zan-space-name-pill");
            return pill && (pill.textContent || "").includes("Life");
          })()`),
        5000,
        "Space switched to Life",
      );
      const createIdleRes = await sidebarCdp.eval(`window.zan.createTab(${JSON.stringify(idleUrl)})`);
      console.log("CREATE_IDLE_RES:", JSON.stringify(createIdleRes));
      await new Promise((r) => setTimeout(r, 800));
      const snapAfterIdle = await sidebarCdp.eval(`window.zan.getSnapshot()`);
      console.log("SNAP_AFTER_IDLE:", JSON.stringify(snapAfterIdle.tabs.map((t) => ({ id: t.id, url: t.url, active: t.active }))));
      await waitFor(
        () =>
          sidebarCdp.eval(`(async () => {
            const snap = await window.zan.getSnapshot();
            return snap.tabs.some((t) => String(t.url || "").includes("/idle-page"));
          })()`),
        8000,
        "idle-page tab created in Life",
      );

      // Switch back to Space "work" by clicking Work space dot, then create /active-page
      await sidebarCdp.eval(`(() => {
        const dot = Array.from(document.querySelectorAll("button")).find(
          (b) => (b.getAttribute("aria-label") || b.title || "").includes("Work")
        );
        if (!dot) throw new Error("Work space dot not found");
        dot.click();
      })()`);
      await sidebarCdp.eval(`window.zan.createTab(${JSON.stringify(activeUrl)})`);
      await waitFor(
        () =>
          sidebarCdp.eval(`(async () => {
            const snap = await window.zan.getSnapshot();
            return snap.tabs.some((t) => String(t.url || "").includes("/active-page") && t.active);
          })()`),
        8000,
        "active-page tab created and active",
      );

      // Simulate overnight cold start: stamp idleUrl as 14h ago in zan.shell.tabActivity.v1,
      // preserve tab-to-space mapping (idleUrl in "life", activeUrl in "work"), clear session activity, and reloadShell()!
      await sidebarCdp.eval(`(async () => {
        const snap = await window.zan.getSnapshot();
        const idleTab = snap.tabs.find((t) => t.url === ${JSON.stringify(idleUrl)});
        const activeTab = snap.tabs.find((t) => t.url === ${JSON.stringify(activeUrl)});
        const spacesMap = {};
        if (idleTab) spacesMap[idleTab.id] = "life";
        if (activeTab) spacesMap[activeTab.id] = "work";
        window.sessionStorage.setItem("zan.shell.tabSpaces.v1", JSON.stringify(spacesMap));
        window.sessionStorage.removeItem("zan.shell.tabActivityById.v1");
        const staleTs = Date.now() - 14 * 3600 * 1000;
        window.localStorage.setItem("zan.shell.tabActivity.v1", JSON.stringify({ [${JSON.stringify(idleUrl)}]: staleTs }));
        await window.zan.reloadShell();
      })()`);

      // Wait for real 10s initial auto-archive sweep to fire and close idle-page!
      const toastText = await waitFor(
        () =>
          sidebarCdp.eval(`(() => {
            const toast = document.querySelector(".zan-toast-wrap");
            if (!toast) return null;
            const txt = toast.innerText || "";
            return txt.includes("Auto-archived") ? txt : null;
          })()`),
        16000,
        "Auto-archive toast after 10s sweep",
      );
      console.log("ARCHIVE_TOAST:", JSON.stringify(toastText));

      const afterSweep = await sidebarCdp.eval(`(async () => {
        const snap = await window.zan.getSnapshot();
        const persisted = JSON.parse(window.localStorage.getItem("zan.shell.v1") || "{}");
        return {
          hasIdleOpen: snap.tabs.some((t) => t.url === ${JSON.stringify(idleUrl)}),
          hasActiveOpen: snap.tabs.some((t) => t.url === ${JSON.stringify(activeUrl)}),
          archivedCount: (persisted.archivedTabs || []).filter((a) => a.url === ${JSON.stringify(idleUrl)}).length,
        };
      })()`);
      console.log("AFTER_SWEEP:", JSON.stringify(afterSweep));
      if (afterSweep.hasIdleOpen || !afterSweep.hasActiveOpen || afterSweep.archivedCount < 1) {
        throw new Error(`Auto-archive sweep invariant failed: ${JSON.stringify(afterSweep)}`);
      }

      // Click Undo while still in Space "work" -> verify real Chromium two-frame createTab restores idle-page BACK into Space "life"!
      await sidebarCdp.eval(`(() => {
        const undoBtn = document.querySelector(".zan-toast-action");
        if (!undoBtn) throw new Error("Undo button not found in toast");
        undoBtn.click();
      })()`);

      const afterUndo = await waitFor(
        () =>
          sidebarCdp.eval(`(async () => {
            const snap = await window.zan.getSnapshot();
            const restored = snap.tabs.find((t) => t.url === ${JSON.stringify(idleUrl)});
            if (!restored) return null;
            const spaces = JSON.parse(window.sessionStorage.getItem("zan.shell.tabSpaces.v1") || "{}");
            const persisted = JSON.parse(window.localStorage.getItem("zan.shell.v1") || "{}");
            const remainingArchived = (persisted.archivedTabs || []).filter((a) => a.url === ${JSON.stringify(idleUrl)}).length;
            if (!spaces[restored.id]) return null;
            return {
              restoredTabId: restored.id,
              restoredSpace: spaces[restored.id],
              remainingArchived,
            };
          })()`),
        10000,
        "Undo restored tab placed in original Space",
      );
      console.log("AFTER_UNDO:", JSON.stringify(afterUndo));
      if (afterUndo.restoredSpace !== "life") {
        throw new Error(`Two-frame createTab P1 NOT fixed! Expected restoredSpace="life", got ${JSON.stringify(afterUndo)}`);
      }
      if (afterUndo.remainingArchived !== 0) {
        throw new Error(`Undo did not remove archived entry: ${JSON.stringify(afterUndo)}`);
      }
      console.log("ALL REAL CHROMIUM 0.3.3 AUTO-ARCHIVE + TWO-FRAME UNDO CHECKS PASSED!");
    } finally {
      testServer.close();
    }
  }
} finally {
  overlayCdp?.close();
  sidebarCdp?.close();
  try {
    child.kill("SIGTERM");
  } catch {}
  await new Promise((r) => setTimeout(r, 400));
  try {
    child.kill("SIGKILL");
  } catch {}
  fs.rmSync(tmpRoot, { recursive: true, force: true });
}
