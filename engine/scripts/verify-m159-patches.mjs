#!/usr/bin/env node
// Fetches the pinned Chromium files declared in engine/patches/manifest.json (cached locally in
// os.tmpdir()) and verifies the declared surface, cold-apply, declared-only writes and 2x idempotency.
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { applyToTree, checkManifest, chromiumPin, coldApply, readManifest, surfaceTrend, upstreamSource } from "./patch-manifest.mjs";
import { verifyUpstreamHeaders } from "./verify-m159-headers.mjs";

const scriptDir = path.dirname(fileURLToPath(import.meta.url));
const defaultRepoDir = path.resolve(scriptDir, "..", "..");
const cliArgs = process.argv.slice(2);
let baseRef = "";
let positionalRepo = "";
for (let i = 0; i < cliArgs.length; i++) {
  if (cliArgs[i] === "--base" && cliArgs[i + 1]) {
    baseRef = cliArgs[++i];
  } else if (cliArgs[i].startsWith("--base=")) {
    baseRef = cliArgs[i].slice("--base=".length);
  } else if (!cliArgs[i].startsWith("-") && !positionalRepo) {
    positionalRepo = cliArgs[i];
  }
}
const repoDir = path.resolve(positionalRepo || defaultRepoDir);

const manifestErrors = await checkManifest(repoDir);
if (manifestErrors.length > 0) {
  console.error(`Declared patch surface violations:\n  ${manifestErrors.join("\n  ")}`);
  process.exit(1);
}
const manifest = readManifest(repoDir);
const pin = chromiumPin(repoDir);
const tag = pin.version;
const files = manifest.upstreamPatches;

if (baseRef) {
  try {
    const t = surfaceTrend(repoDir, baseRef);
    console.log(
      `Patch surface vs ${baseRef}: ${t.base} -> ${t.head} files ` +
        `(+${t.added.length}${t.added.length ? ` [${t.added.join(", ")}]` : ""}, ` +
        `-${t.removed.length}${t.removed.length ? ` [${t.removed.join(", ")}]` : ""}), patch source +${t.plus} -${t.minus}`,
    );
  } catch {
    // Base ref unavailable in shallow clones; skip the trend cleanly.
  }
}

const upstream = upstreamSource(pin);
const cacheDir = upstream.dir;

const work = fs.mkdtempSync(path.join(os.tmpdir(), "zan-m159-verify-"));
try {
  const cold = await coldApply(repoDir, manifest, work, upstream, pin);
  if (cold.length > 0) throw new Error(`Cold apply wrote outside the manifest:\n  ${cold.join("\n  ")}`);
  // The parent at b91ae1f uses the pinned Chromium OnResize verbatim.
  const vts = "chrome/browser/ui/views/frame/vertical_tab_strip_region_view.cc";
  const patchedVts = fs.readFileSync(path.join(work, vts), "utf8");
  const layoutStart = patchedVts.indexOf("void VerticalTabStripRegionView::Layout(PassKey)");
  const layout = patchedVts.slice(layoutStart, patchedVts.indexOf("\n}", layoutStart));
  if (!layout.includes("shadow_frame_->SetBoundsRect(zan_shell->bounds());"))
    throw new Error("A subsequent Views layout can overwrite the floating card shadow");
  const fixture = fs.readFileSync(path.join(scriptDir, "docked-resize-probe.cc.in"), "utf8");
  const traces = [cacheDir, work].map((root, index) => {
    const code = fs.readFileSync(path.join(root, vts), "utf8");
    const start = code.indexOf("void VerticalTabStripRegionView::OnResize(");
    if (start < 0) throw new Error("Missing pinned OnResize");
    const method = code.slice(start, code.indexOf("\n}", start) + 2);
    const src = path.join(work, `docked-${index}.cc`);
    const exe = path.join(work, `docked-${index}`);
    const cls = code.match(/class ZanSidebarResizeArea : public views::ResizeArea \{[\s\S]*?BEGIN_METADATA\(ZanSidebarResizeArea\)\nEND_METADATA/);
    if (index === 1 && !cls) throw new Error("Missing floating handle or metadata");
    const shell = fs.readFileSync(path.join(repoDir, "engine/overlay/chrome/browser/ui/zan/zan_shell_view.cc"), "utf8");
    const setter = shell.match(/std::optional<int> ZanShellView::ResizeSidebarToWidth\(int width\) \{[\s\S]*?\n\}/);
    const callback = patchedVts.match(/\[\]\(VerticalTabStripRegionView\* vts, int width\) \{([\s\S]*?)\n        \},/);
    if (!callback || !setter) throw new Error("Missing absolute RPC setter");
    const area = cls ? "#define ZAN_FLOATING_HANDLE\n" + cls[0] : "";
    fs.writeFileSync(src, fixture.replace("RESIZE_AREA_DEFINITION", () => area)
      .replace("ON_RESIZE_DEFINITION", () => method)
      .replace("WIDTH_RPC_METHOD", () => setter[0])
      .replace("WIDTH_RPC_CALLBACK", () => callback[1]));
    execFileSync(process.env.CXX || "c++", ["-std=c++20", "-I", path.join(repoDir, "engine/overlay"), src, "-o", exe]);
    return execFileSync(exe, { encoding: "utf8" });
  });
  if (traces[0] !== traces[1]) throw new Error("Docked resize diverged from pinned Chromium");
  console.log("Docked resize matched pinned Chromium on every event (260 to 224, release at 340).");
  // In the whole patched file, the screen reader mode has one caller, VoiceOver's (NSWorkspace), and nothing names
  // its selector to call it later: setting AXEnhancedUserInterface cannot reach it.
  const crApp = fs.readFileSync(path.join(work, "chrome/browser/chrome_browser_application_mac.mm"), "utf8");
  const complete = [...crApp.matchAll(/\[self enableScreenReaderCompleteMode[^\]]*\]/g)].map((m) => m[0]);
  if (complete.join() !== "[self enableScreenReaderCompleteMode:voiceOverEnabled]" || /(@selector\s*\(\s*|")enableScreenReaderCompleteMode/.test(crApp) ||
      crApp.split("ui::AXMode::kScreenReader").length !== 2)
    throw new Error(`The screen reader mode is reachable outside VoiceOver: ${complete.join(", ") || "no caller"}`);
  const shimHost = fs.readFileSync(path.join(work, "chrome/browser/apps/app_shim/app_shim_host_mac.cc"), "utf8");
  if (/kAXModeComplete|kScreenReader/.test(shimHost)) throw new Error("An installed web app's shell can still ask for the screen reader mode");
  console.log("The screen reader mode is VoiceOver's alone on macOS (AXEnhancedUserInterface turns on the native APIs).");
  // a second apply finds every patch applied and writes nothing
  const pass2 = [];
  await applyToTree(repoDir, work, (line) => pass2.push(line));
  const rewritten = pass2.filter((l) => !l.startsWith("already applied:"));
  if (rewritten.length > 0) throw new Error(`Not idempotent on pass 2: ${rewritten.join(", ")}`);
  console.log(`OK: ${files.length} declared pinned Chromium (${tag}) files cold-patched, write set held to the manifest, 2x idempotent.`);
} finally {
  fs.rmSync(work, { recursive: true, force: true });
}

// Verify every IDC_* symbol referenced in Zan overlay C++ and mock harnesses
// exists in pinned Chromium chrome/app/chrome_command_ids.h.
const cmdIdsRel = "chrome/app/chrome_command_ids.h";
upstream.fetch([cmdIdsRel]);
const cmdIdsCached = path.join(cacheDir, cmdIdsRel);
const cmdIdsSrc = fs.readFileSync(cmdIdsCached, "utf8");
const definedIdcs = new Set([
  ...[...cmdIdsSrc.matchAll(/^\s*#define\s+(IDC_[A-Z0-9_]+)\b/gm)].map((m) => m[1]),
  // Standard Win32 cursor resource macros (winuser.h), not Chromium command IDs.
  "IDC_ARROW",
]);
const scanFiles = [
  ...fs.readdirSync(path.join(repoDir, "engine/overlay/chrome/browser/ui/zan"))
    .filter((f) => f.endsWith(".cc") || f.endsWith(".h") || f.endsWith(".mm"))
    .map((f) => path.join(repoDir, "engine/overlay/chrome/browser/ui/zan", f)),
  path.join(repoDir, "ui/scripts/multiprofile_ux_test.py"),
];
const missingIdcs = [];
for (const filePath of scanFiles) {
  if (!fs.existsSync(filePath)) continue;
  const text = fs.readFileSync(filePath, "utf8");
  for (const m of text.matchAll(/\b(IDC_[A-Z0-9_]+)\b/g)) {
    if (!definedIdcs.has(m[1])) {
      missingIdcs.push(`${path.relative(repoDir, filePath)}: ${m[1]}`);
    }
  }
}
if (missingIdcs.length > 0) {
  const unique = [...new Set(missingIdcs)];
  console.error(`ERROR: undefined IDC_* symbols missing from pinned ${tag} ${cmdIdsRel}:\n  ${unique.join("\n  ")}`);
  process.exit(1);
}
console.log(`OK: all IDC_* references verified against pinned ${tag} ${cmdIdsRel}.`);

const headerResult = await verifyUpstreamHeaders({ repoDir, commit: pin.commit });
if (!headerResult.ok) {
  for (const line of [...headerResult.missing, ...headerResult.errors]) {
    console.error(`ERROR: ${line}`);
  }
  process.exit(1);
}
console.log(
  `OK: verified ${headerResult.checkedCount} upstream Chromium headers at ${pin.commit.slice(0, 12)} ` +
    `(${headerResult.cachedCount} cached, ${headerResult.fetchedCount} checked; skipped ${headerResult.skippedGenerated.length} generated, ${headerResult.skippedDeps.length} DEPS).`,
);
