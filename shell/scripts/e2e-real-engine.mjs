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

    // Wait for the two-column Settings dialog to mount inside the real overlay WebContents.
    await waitFor(
      () => overlayCdp.eval(`Boolean(document.querySelector(".zan-settings-modal .zan-settings-nav") && document.querySelector("#zan-settings-panel-general"))`),
      10000,
      "Settings dialog (General) in overlay",
    );
    // Let the open animation settle before measuring/capturing.
    await new Promise((r) => setTimeout(r, 450));

    // Layout + a11y invariants measured in the live engine for the currently visible section.
    const measureSection = (label) =>
      overlayCdp.eval(`(() => {
        const modal = document.querySelector(".zan-settings-modal");
        if (!modal) return null;
        const mRect = modal.getBoundingClientRect();
        const active = document.activeElement;
        const focusVisible = Array.from(modal.querySelectorAll(":focus-visible")).map((el) => el.className || el.tagName);
        const modalStyle = getComputedStyle(modal);
        if (modalStyle.outlineStyle !== "none" && parseFloat(modalStyle.outlineWidth) > 0) {
          focusVisible.push("dialog-outline:" + modalStyle.outlineStyle + " " + modalStyle.outlineWidth);
        }
        const scroll = modal.querySelector(".zan-settings-scroll");
        const issues = [];
        // Rows: title/description block must not overlap the trailing control.
        for (const row of modal.querySelectorAll(".zan-settings-row")) {
          const info = row.querySelector(".zan-settings-row-info");
          const ctrl = row.querySelector(".zan-settings-row-control");
          if (!info || !ctrl) continue;
          const a = info.getBoundingClientRect();
          const b = ctrl.getBoundingClientRect();
          const overlapX = Math.min(a.right, b.right) - Math.max(a.left, b.left);
          const overlapY = Math.min(a.bottom, b.bottom) - Math.max(a.top, b.top);
          if (overlapX > 0.5 && overlapY > 0.5) issues.push("overlap:" + info.innerText.split("\\n")[0]);
        }
        // Text must never be clipped horizontally inside the dialog.
        for (const el of modal.querySelectorAll(".zan-settings-row-title, .zan-settings-row-desc, .zan-settings-pane-title, .zan-settings-nav-label, .zan-settings-segment, .zan-settings-btn, .zan-keycap, .zan-settings-update-fact dd, .zan-settings-appearance-label")) {
          if (el.scrollWidth > el.clientWidth + 1) issues.push("clipped:" + el.innerText);
          const r = el.getBoundingClientRect();
          if (r.width > 0 && (r.left < mRect.left - 0.5 || r.right > mRect.right + 0.5)) issues.push("outside:" + el.innerText);
        }
        if (scroll && scroll.scrollWidth > scroll.clientWidth + 1) issues.push("horizontal-scroll");
        const centers = Array.from(modal.querySelectorAll(".zan-settings-nav-item, .zan-settings-segment, .zan-settings-btn")).map((btn) => {
          const bRect = btn.getBoundingClientRect();
          const walker = document.createTreeWalker(btn, NodeFilter.SHOW_TEXT);
          let n;
          while ((n = walker.nextNode())) {
            if (n.textContent && n.textContent.trim() && n.parentElement && n.parentElement.getClientRects().length) break;
          }
          if (!n) return { label: btn.innerText.trim(), deltaY: 0 };
          const range = document.createRange();
          range.selectNodeContents(n);
          const tRect = range.getBoundingClientRect();
          return { label: btn.innerText.trim(), deltaY: Number((tRect.top + tRect.height / 2 - (bRect.top + bRect.height / 2)).toFixed(2)) };
        });
        return {
          section: ${JSON.stringify(label)},
          modalWidth: Math.round(mRect.width),
          modalHeight: Math.round(mRect.height),
          modalBorderRadius: getComputedStyle(modal).borderRadius,
          activeIsDialog: active === modal,
          focusVisible,
          theme: document.querySelector(".zan-root").classList.contains("theme-dark") ? "dark" : "light",
          issues,
          maxAbsDeltaY: Math.max(0, ...centers.map((c) => Math.abs(c.deltaY))),
          centers,
        };
      })()`);

    const assertSection = (m) => {
      console.log("SECTION_METRICS:", JSON.stringify(m));
      if (m.issues.length) throw new Error(`Layout issues in ${m.section}: ${JSON.stringify(m.issues)}`);
      if (m.maxAbsDeltaY > 1.0) throw new Error(`Text vertical centering exceeded 1px in ${m.section}: ${JSON.stringify(m.centers)}`);
    };

    const shotHashes = new Set();
    const shoot = async (name) => {
      if (!shotsDir) return;
      const s = await overlayCdp.screenshot(path.join(shotsDir, name));
      console.log("SHOT:", JSON.stringify(s));
      if (shotHashes.has(s.sha256)) throw new Error(`Duplicate SHA-256 screenshot: ${name}`);
      shotHashes.add(s.sha256);
    };
    const openSection = async (id) => {
      await overlayCdp.eval(`document.querySelector("#zan-settings-tab-${id}")?.click()`);
      await waitFor(
        () => overlayCdp.eval(`Boolean(document.querySelector("#zan-settings-panel-${id}"))`),
        5000,
        `${id} settings section`,
      );
      await new Promise((r) => setTimeout(r, 120));
    };

    const general = await measureSection("light-general");
    assertSection(general);
    if (general.modalWidth < 700) throw new Error(`Expected two-column settings (>=700px), got ${general.modalWidth}px`);
    if (general.modalBorderRadius === "0px") throw new Error("Settings dialog lost its rounded corners");
    if (!general.activeIsDialog || general.focusVisible.length) {
      throw new Error(`Opening Settings must not paint a focus ring: ${JSON.stringify(general)}`);
    }
    if (await overlayCdp.eval(`document.querySelector(".zan-settings-modal").innerText.includes("Sidebar width")`)) {
      throw new Error("Sidebar width must not be a Settings option (resize by dragging the sidebar edge)");
    }
    const archiveRow = await overlayCdp.eval(`(() => {
      const row = Array.from(document.querySelectorAll(".zan-settings-row")).find((r) => r.innerText.includes("Auto-archive Today tabs"));
      if (!row) return null;
      return Array.from(row.querySelectorAll(".zan-settings-segment")).map((b) => b.innerText + (b.getAttribute("aria-checked") === "true" ? "*" : ""));
    })()`);
    console.log("AUTO_ARCHIVE_ROW:", JSON.stringify(archiveRow));
    if (!archiveRow || archiveRow.length !== 5 || !archiveRow.some((l) => l.endsWith("*"))) {
      throw new Error(`Auto-archive Today tabs row missing or has no selection: ${JSON.stringify(archiveRow)}`);
    }
    await shoot("01-real-settings-light-general.png");

    // ---- Profiles: real create / rename / Escape / empty-name guard against Chromium ProfileManager ----
    const pressKey = async (key, code, vk) => {
      await overlayCdp.send("Input.dispatchKeyEvent", { type: "keyDown", key, code, windowsVirtualKeyCode: vk });
      await overlayCdp.send("Input.dispatchKeyEvent", { type: "keyUp", key, code, windowsVirtualKeyCode: vk });
    };
    const nativeProfileNames = async () =>
      (await sidebarCdp.eval(`window.zan.listProfiles()`)).filter((p) => !p.isGuest).map((p) => p.name);
    const waitForProfileInput = () =>
      waitFor(() => overlayCdp.eval(`document.activeElement?.classList.contains("zan-settings-input")`), 4000, "focused profile name input");

    await openSection("profiles");
    const initialProfiles = await nativeProfileNames();
    console.log("NATIVE_PROFILES_INITIAL:", JSON.stringify(initialProfiles));
    await waitFor(
      () => overlayCdp.eval(`Boolean(document.querySelector(".zan-settings-profile.is-active .zan-settings-badge"))`),
      5000,
      "Active profile badge",
    );

    // Empty name must not submit.
    await overlayCdp.eval(`document.querySelector(".zan-settings-add-row").click()`);
    await waitForProfileInput();
    await pressKey("Enter", "Enter", 13);
    const emptyErr = await waitFor(
      () => overlayCdp.eval(`document.querySelector(".zan-settings-field-error")?.innerText || null`),
      3000,
      "empty profile name error",
    );
    if (emptyErr !== "Enter a name") throw new Error(`Unexpected empty-name error: ${emptyErr}`);
    if ((await nativeProfileNames()).length !== initialProfiles.length) throw new Error("Empty profile name was submitted");

    // Create "Client A" through the inline editor.
    await overlayCdp.send("Input.insertText", { text: "Client A" });
    await pressKey("Enter", "Enter", 13);
    await waitFor(async () => (await nativeProfileNames()).includes("Client A"), 15000, "native profile Client A created");
    await waitFor(
      () => overlayCdp.eval(`!document.querySelector(".zan-settings-input") && document.querySelector(".zan-settings-profiles").innerText.includes("Client A")`),
      8000,
      "Client A row rendered",
    );

    // Rename it to "Research" (input preselects the old name).
    await overlayCdp.eval(`document.querySelector('[aria-label="Rename profile Client A"]').click()`);
    await waitForProfileInput();
    await overlayCdp.send("Input.insertText", { text: "Research" });
    await pressKey("Enter", "Enter", 13);
    await waitFor(async () => {
      const names = await nativeProfileNames();
      return names.includes("Research") && !names.includes("Client A");
    }, 8000, "native profile renamed to Research");
    await waitFor(
      () => overlayCdp.eval(`!document.querySelector(".zan-settings-input") && document.querySelector(".zan-settings-profiles").innerText.includes("Research")`),
      8000,
      "Research row rendered",
    );

    // Escape cancels inline rename without closing Settings.
    await overlayCdp.eval(`document.querySelector('[aria-label="Rename profile Research"]').click()`);
    await waitForProfileInput();
    assertSection(await measureSection("light-profiles-renaming"));
    await shoot("02b-real-settings-light-profiles-renaming.png");
    await pressKey("Escape", "Escape", 27);
    await new Promise((r) => setTimeout(r, 150));
    const afterEsc = await overlayCdp.eval(`({ modal: Boolean(document.querySelector(".zan-settings-modal")), editing: Boolean(document.querySelector(".zan-settings-input")) })`);
    if (!afterEsc.modal || afterEsc.editing) throw new Error(`Escape in rename should only cancel editing: ${JSON.stringify(afterEsc)}`);
    const switchButtons = await overlayCdp.eval(`Array.from(document.querySelectorAll('[aria-label^="Switch to profile"]')).map((b) => b.getAttribute("aria-label"))`);
    console.log("PROFILE_SWITCH_BUTTONS:", JSON.stringify(switchButtons));
    if (!switchButtons.includes("Switch to profile Research")) throw new Error("Expected a Switch button for the inactive profile");
    if (await overlayCdp.eval(`/delete/i.test(document.querySelector(".zan-settings-profiles").innerText)`)) {
      throw new Error("Profiles must not show a Delete action (no native deleteProfile)");
    }
    await overlayCdp.eval(`document.activeElement?.blur()`);
    assertSection(await measureSection("light-profiles"));
    await shoot("02-real-settings-light-profiles.png");

    await openSection("shortcuts");
    assertSection(await measureSection("light-shortcuts"));
    await shoot("03-real-settings-light-shortcuts.png");

    await openSection("browser");
    const updText = await waitFor(
      () =>
        overlayCdp.eval(`(() => {
          const t = document.querySelector(".zan-settings-update-title");
          return t && t.innerText.includes("Zan 0.3.3 is up to date") ? document.querySelector(".zan-settings-update").innerText : null;
        })()`),
      8000,
      "real chrome:// XHR update status in Browser & Updates",
    );
    console.log("UPDATE_CARD:", JSON.stringify(updText));
    const linkLabels = await overlayCdp.eval(
      `Array.from(document.querySelectorAll(".zan-settings-quick-links .zan-settings-link .zan-settings-row-title")).map((n) => n.innerText)`,
    );
    console.log("CHROMIUM_LINKS:", JSON.stringify(linkLabels));
    if (linkLabels.length !== 6 || new Set(linkLabels).size !== 6) throw new Error(`Expected 6 unique Chromium links, got ${JSON.stringify(linkLabels)}`);
    if (await overlayCdp.eval(`document.querySelector(".zan-settings-modal").innerText.includes("Open Chromium Settings")`)) {
      throw new Error("Duplicate 'Open Chromium Settings' entry is back");
    }
    assertSection(await measureSection("light-browser"));
    await shoot("04-real-settings-light-browser.png");

    // Dark appearance through the real Appearance picker.
    await openSection("general");
    await overlayCdp.eval(`(() => {
      const opt = Array.from(document.querySelectorAll(".zan-settings-appearance-option")).find((b) => b.innerText.includes("Dark"));
      if (!opt) throw new Error("Dark appearance option not found");
      opt.click();
      opt.blur();
    })()`);
    await waitFor(() => overlayCdp.eval(`document.querySelector(".zan-root").classList.contains("theme-dark")`), 5000, "dark theme");
    await new Promise((r) => setTimeout(r, 200));
    assertSection(await measureSection("dark-general"));
    await shoot("05-real-settings-dark-general.png");

    await openSection("profiles");
    assertSection(await measureSection("dark-profiles"));
    await shoot("06-real-settings-dark-profiles.png");

    await openSection("shortcuts");
    // Show the recording state on "Reopen closed tab".
    await overlayCdp.eval(`(() => {
      const btn = Array.from(document.querySelectorAll(".zan-settings-keycap-btn")).find((b) => (b.getAttribute("aria-label") || "").includes("Reopen closed tab"));
      btn.click();
      btn.blur();
    })()`);
    await new Promise((r) => setTimeout(r, 120));
    assertSection(await measureSection("dark-shortcuts-recording"));
    await shoot("07-real-settings-dark-shortcuts-recording.png");
    await overlayCdp.eval(`(() => {
      const rec = document.querySelector(".zan-settings-keycap-btn.is-recording");
      rec?.click();
      rec?.blur();
      const sc = document.querySelector(".zan-settings-scroll");
      sc.scrollTop = sc.scrollHeight;
    })()`);
    await new Promise((r) => setTimeout(r, 150));
    assertSection(await measureSection("dark-shortcuts-global"));
    await shoot("08-real-settings-dark-shortcuts-global.png");

    await openSection("browser");
    assertSection(await measureSection("dark-browser"));
    await shoot("09-real-settings-dark-browser.png");

    // Narrow window fallback (single column + top tab strip).
    await overlayCdp.send("Emulation.setDeviceMetricsOverride", { width: 420, height: 640, deviceScaleFactor: 1, mobile: false });
    await new Promise((r) => setTimeout(r, 200));
    assertSection(await measureSection("dark-browser-narrow"));
    await shoot("10-real-settings-dark-browser-narrow-420.png");
    // 240px sidebar-width fallback: Shortcuts must still stack cleanly without clipping.
    await overlayCdp.send("Emulation.setDeviceMetricsOverride", { width: 240, height: 640, deviceScaleFactor: 1, mobile: false });
    await openSection("shortcuts");
    assertSection(await measureSection("dark-shortcuts-240"));
    await shoot("11-real-settings-dark-shortcuts-narrow-240.png");
    await openSection("profiles");
    assertSection(await measureSection("dark-profiles-240"));
    await shoot("12-real-settings-dark-profiles-narrow-240.png");
    await openSection("browser");
    await overlayCdp.send("Emulation.clearDeviceMetricsOverride");
    await new Promise((r) => setTimeout(r, 150));

    // Click "Passwords" -> verify real Chromium opens chrome://password-manager/passwords!
    await overlayCdp.eval(`(() => {
      const btns = Array.from(document.querySelectorAll(".zan-settings-quick-links .zan-settings-link"));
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
    if (errors.length) {
      throw new Error(`Console errors in sidebar/overlay WebContents: ${JSON.stringify(errors)}`);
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
