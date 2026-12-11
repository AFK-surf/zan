#!/usr/bin/env node
// Fetches pinned Chromium M159 upstream files touched by apply-patches.mjs (cached locally
// in os.tmpdir()) and verifies cold-apply + 2x idempotency + patch-surface budget before push.
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import { childProbeSources } from "./verify-child-probe-binding.mjs";
import os from "node:os";
import path from "node:path";
import { fileURLToPath } from "node:url";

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
const MAX_PATCHED_FILES = Number(process.env.ZAN_MAX_PATCHED_FILES || 33);

const applyScript = path.join(repoDir, "engine/scripts/apply-patches.mjs");
const manifest = JSON.parse(fs.readFileSync(path.join(repoDir, "engine-manifest.json"), "utf8"));
const tag = manifest.chromiumVersion || "159.0.8154.59";
const src = fs.readFileSync(applyScript, "utf8");
const files = [...src.matchAll(/patchFile\(\s*"([^"]+)"/g)].map((m) => m[1]);

if (baseRef) {
  try {
    const baseSrc = execFileSync("git", ["-C", repoDir, "show", `${baseRef}:engine/scripts/apply-patches.mjs`], {
      encoding: "utf8",
      stdio: ["ignore", "pipe", "ignore"],
    });
    const baseFiles = [...baseSrc.matchAll(/patchFile\(\s*"([^"]+)"/g)].map((m) => m[1]);
    const baseSet = new Set(baseFiles);
    const curSet = new Set(files);
    const added = files.filter((f) => !baseSet.has(f));
    const removed = baseFiles.filter((f) => !curSet.has(f));
    console.log(
      `Patch delta vs ${baseRef}: ${baseFiles.length} -> ${files.length}/${MAX_PATCHED_FILES} ` +
        `(+${added.length}${added.length ? ` [${added.join(", ")}]` : ""}, ` +
        `-${removed.length}${removed.length ? ` [${removed.join(", ")}]` : ""})`,
    );
  } catch {
    // Base ref unavailable in shallow clones; skip delta printout cleanly.
  }
}

if (files.length === 0) {
  console.error("No patchFile(...) targets found in engine/scripts/apply-patches.mjs");
  process.exit(1);
}
if (files.length > MAX_PATCHED_FILES) {
  console.error(
    `Patch surface budget exceeded: ${files.length} upstream files > max ${MAX_PATCHED_FILES}. Move new behavior into engine/overlay/.`,
  );
  process.exit(1);
}

const sourceInputs = new Set([...files, ...childProbeSources]);
const cacheDir = path.join(os.tmpdir(), `zan-m159-upstream-${tag}`);
fs.mkdirSync(cacheDir, { recursive: true });

for (const rel of sourceInputs) {
  const cached = path.join(cacheDir, rel);
  if (fs.existsSync(cached) && fs.statSync(cached).size > 0) continue;
  fs.mkdirSync(path.dirname(cached), { recursive: true });
  const url = `https://chromium.googlesource.com/chromium/src/+/refs/tags/${tag}/${rel}?format=TEXT`;
  const b64 = execFileSync("curl", ["-fsSL", url], { encoding: "utf8" });
  fs.writeFileSync(cached, Buffer.from(b64, "base64"));
}

const work = fs.mkdtempSync(path.join(os.tmpdir(), "zan-m159-verify-"));
try {
  fs.mkdirSync(path.join(work, "chrome"), { recursive: true });
  fs.writeFileSync(path.join(work, "chrome/VERSION"), `MAJOR=${tag.split(".")[0]}\n`);
  for (const rel of sourceInputs) {
    const dst = path.join(work, rel);
    fs.mkdirSync(path.dirname(dst), { recursive: true });
    fs.copyFileSync(path.join(cacheDir, rel), dst);
  }
  execFileSync(process.execPath, [applyScript, work], { stdio: "pipe" });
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
    execFileSync(process.env.CXX || "c++", ["-std=c++20", src, "-o", exe]);
    return execFileSync(exe, { encoding: "utf8" });
  });
  if (traces[0] !== traces[1]) throw new Error("Docked resize diverged from pinned Chromium");
  console.log("Docked resize matched pinned Chromium on every event (260 to 224, release at 340).");
  const geometry = ["ui/scripts/tests/legacy-045/include", "engine/overlay"].map((include, i) => {
    const exe = path.join(work, `geometry-${i}`);
    execFileSync(process.env.CXX || "c++", ["-std=c++20", "-I", path.join(repoDir, include),
        path.join(scriptDir, "docked-geometry-probe.cc"), "-o", exe]);
    return execFileSync(exe, { encoding: "utf8" });
  });
  if (geometry[0] !== geometry[1]) throw new Error("Fixed child geometry diverged from 0.4.5");
  console.log("12,044 fixed child samples matched the 0.4.5 policy.");
  const pass2 = execFileSync(process.execPath, [applyScript, work], { encoding: "utf8" });
  const nonIdempotent = pass2
    .split("\n")
    .filter((l) => l.startsWith("patched:"));
  if (nonIdempotent.length > 0) {
    throw new Error(`Non-idempotent on pass 2: ${nonIdempotent.join(", ")}`);
  }
  console.log(`OK: ${files.length}/${MAX_PATCHED_FILES} pinned Chromium (${tag}) files cold-patched + 2x idempotent.`);
} finally {
  fs.rmSync(work, { recursive: true, force: true });
}

// Verify every IDC_* symbol referenced in Zan overlay C++ and mock harnesses
// exists in pinned Chromium chrome/app/chrome_command_ids.h.
const cmdIdsRel = "chrome/app/chrome_command_ids.h";
const cmdIdsCached = path.join(cacheDir, cmdIdsRel);
if (!fs.existsSync(cmdIdsCached) || fs.statSync(cmdIdsCached).size === 0) {
  fs.mkdirSync(path.dirname(cmdIdsCached), { recursive: true });
  const url = `https://chromium.googlesource.com/chromium/src/+/refs/tags/${tag}/${cmdIdsRel}?format=TEXT`;
  const b64 = execFileSync("curl", ["-fsSL", url], { encoding: "utf8" });
  fs.writeFileSync(cmdIdsCached, Buffer.from(b64, "base64"));
}
const cmdIdsSrc = fs.readFileSync(cmdIdsCached, "utf8");
const definedIdcs = new Set(
  [...cmdIdsSrc.matchAll(/^\s*#define\s+(IDC_[A-Z0-9_]+)\b/gm)].map((m) => m[1]),
);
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
