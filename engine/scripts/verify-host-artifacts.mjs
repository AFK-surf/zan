#!/usr/bin/env node
// Compare a host directory, .zip or .tar.gz with the previous artifact or saved inventory.
// node engine/scripts/verify-host-artifacts.mjs --platform win32-x64 --candidate NEW.zip --baseline OLD.zip
//   [--profile default|release] [--role host|full] [--gn-args args.gn] [--top 20]
//   [--write-inventory inventory.json] [--markdown report.md]   (JSON to stdout, Markdown to stderr)
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { execFileSync } from "node:child_process";
import { parseArgs } from "node:util";
import { fileURLToPath } from "node:url";
import { MAX_GROWTH_BYTES, MAX_GROWTH_RATIO } from "../../scripts/release/size-gate.mjs";
import { GN_PROFILES, PLATFORMS } from "./engine-build-id.mjs";

const MiB = 1024 ** 2;
const FRAMEWORK = "Contents/Frameworks/Chromium Framework.framework/Versions/";
const helpers = ["Chromium Helper", ...["GPU", "Renderer", "Alerts"].map(kind => `Chromium Helper (${kind})`)];
const versionPath = /^(.*\/Chromium Framework\.framework\/Versions\/)\d+(?:\.\d+){3}\/(.*)$/;
const byName = (a, b) => a.path < b.path ? -1 : a.path > b.path ? 1 : 0;

function checkIdentity({ platform, profile, role }) {
  if (!PLATFORMS.includes(platform) || !GN_PROFILES.includes(profile) || !["host", "full"].includes(role)) {
    throw new Error(`Unsupported platform/profile/role: ${platform}/${profile}/${role}`);
  }
}

function walk(dir, prefix, files) {
  for (const e of fs.readdirSync(dir, { withFileTypes: true })) {
    const rel = prefix + e.name;
    const full = path.join(dir, e.name);
    if (e.isDirectory()) {
      walk(full, rel + "/", files);
    } else if (e.isSymbolicLink()) {
      files.push({ path: rel, bytes: 0, link: fs.readlinkSync(full) });
    } else if (e.isFile()) {
      const { size, mode } = fs.statSync(full);
      files.push({ path: rel, bytes: size, executable: Boolean(mode & 0o111) });
    } else {
      throw new Error(`Unexpected file type at ${rel}`);
    }
  }
}

export function inventory(input, identity) {
  checkIdentity(identity);
  const src = path.resolve(input);
  const stat = fs.statSync(src);
  let tmp;
  try {
    let dir = src;
    if (!stat.isDirectory()) {
      if (!stat.isFile() || !/\.(tar\.gz|zip)$/i.test(src)) throw new Error(`Expected directory, .tar.gz or .zip: ${src}`);
      tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-inventory-"));
      if (/\.zip$/i.test(src) && process.platform === "linux") {
        execFileSync("unzip", ["-q", src, "-d", tmp]);
      } else {
        const tar = process.platform === "win32" ? path.join(process.env.SystemRoot, "System32", "tar.exe") : "tar";
        execFileSync(tar, ["-xf", src, "-C", tmp]);
      }
      dir = tmp;
    }
    const files = [];
    walk(dir, "", files);
    // Keep every file, including unexpected siblings. Only remove a known packaging wrapper if it owns the whole tree.
    const wrappers = identity.platform === "win32-x64"
      ? (identity.role === "host" ? ["zan-host-win32-x64/"] : ["Zan/", "Application/"])
      : [identity.role === "host" ? "Chromium.app/" : "Zan.app/"];
    const wrapper = wrappers.find(w => files.length && files.every(f => f.path.startsWith(w)));
    if (wrapper) for (const f of files) f.path = f.path.slice(wrapper.length);
    return { schema: 1, ...identity, compressedBytes: stat.isDirectory() ? null : stat.size, files: files.sort(byName) };
  } finally {
    if (tmp) fs.rmSync(tmp, { recursive: true, force: true });
  }
}

const bytes = n => Number.isSafeInteger(n) && n >= 0;

function index(inv) {
  checkIdentity(inv);
  if (inv.schema !== 1 || !Array.isArray(inv.files) || !inv.files.length ||
      !(inv.compressedBytes === null || bytes(inv.compressedBytes) && inv.compressedBytes > 0)) throw new Error("Invalid host inventory");
  const map = new Map();
  for (const f of inv.files) {
    if (!f || typeof f.path !== "string" || /[\\\x00-\x1f]/.test(f.path) ||
        f.path.split("/").some(s => !s || s === "." || s === "..") || !bytes(f.bytes) ||
        !(typeof f.executable === "boolean" && f.link === undefined ||
          typeof f.link === "string" && f.bytes === 0 && f.executable === undefined)) throw new Error("Invalid inventory file");
    // Across a Chromium roll the version directory changes for the same Mach-O and every Helper.
    const key = inv.platform === "win32-x64" ? f.path.toLowerCase() : f.path.replace(versionPath, "$1{version}/$2");
    if (map.has(key)) throw new Error(`Ambiguous inventory path: ${f.path}`);
    map.set(key, f);
  }
  return map;
}

function metric(before, after) {
  const delta = before === null || after === null ? null : after - before;
  return { before, after, delta, percent: delta === null || before === 0 ? null : delta * 100 / before };
}

const overBudget = m => m.delta > MAX_GROWTH_BYTES && m.delta > m.before * MAX_GROWTH_RATIO;
const sum = inv => inv.files.reduce((n, f) => n + f.bytes, 0);

export function compare(candidate, baseline, { top = 20, gnArgs, allowProfileChange = false } = {}) {
  const current = index(candidate);
  const previous = index(baseline);
  for (const key of ["platform", "profile", "role"]) {
    if (key === "profile" && allowProfileChange) continue;
    if (candidate[key] !== baseline[key]) throw new Error(`Baseline ${key} mismatch`);
  }
  if (!Number.isSafeInteger(top) || top < 1) throw new Error("--top must be a positive integer");
  const errors = [];
  const windows = candidate.platform === "win32-x64";
  const fw = FRAMEWORK + "{version}/";
  const framework = fw + "Chromium Framework";
  const required = windows ? ["chrome.exe", "chrome.dll", "chrome_elf.dll"] :
    ["Contents/MacOS/Chromium", framework, ...helpers.map(h => fw + "Helpers/" + h + ".app/Contents/MacOS/" + h)];
  if (windows && candidate.role === "full") required.push("zan_remote.dll", "zan_invar_gpu.dll");
  for (const key of required) {
    const file = current.get(key);
    if (!file?.bytes || (!windows && !file.executable)) errors.push(`Missing or invalid core binary: ${key}`);
  }

  const totals = { compressed: metric(baseline.compressedBytes, candidate.compressedBytes), unpacked: metric(sum(baseline), sum(candidate)) };
  for (const [role, m] of Object.entries(totals)) if (overBudget(m)) errors.push(`${role} size exceeds growth budget`);
  const added = [], removed = [], growth = [];
  for (const [key, f] of current) {
    const old = previous.get(key);
    const m = metric(old?.bytes ?? 0, f.bytes);
    if (m.delta > 0) growth.push({ path: f.path, ...m });
    if (!old) added.push(f.path);
    if (windows && path.posix.basename(key) === "chrome_renderer.dll") errors.push(`Separate renderer: ${f.path}`);
    const binary = windows ? /\.(dll|exe)$/i.test(key) :
      f.executable || /\.dylib$/i.test(key) || /\/([^/]+)\.framework\/(?:Versions\/[^/]+\/)?\1$/.test(key);
    if ((!old || old.link !== undefined) && binary && f.bytes > 5 * MiB) errors.push(`New large binary: ${f.path}`);
    if (key === framework) {
      // 2860914d: 274.5 MB stripped vs 450.6 MB with local symbols. Check both even on an already bloated baseline.
      if (f.bytes > 350 * MiB) errors.push(`Chromium Framework exceeds 350 MiB: ${f.path}`);
      if (overBudget(m)) errors.push(`Chromium Framework exceeds file growth budget: ${f.path}`);
    }
  }
  for (const [key, f] of previous) if (!current.has(key)) removed.push(f.path);
  if (gnArgs !== undefined) {
    const [name, value] = windows ? ["enable_separate_renderer_binary", "false"] : ["enable_stripping", "true"];
    const assignments = gnArgs.split(/\r?\n/).map(s => s.split("#")[0].trim()).filter(s => s.match(new RegExp("^" + name + "\\s*=")));
    if (assignments.length !== 1 || assignments[0].split("=")[1]?.trim() !== value) errors.push(`Expected ${name} = ${value} in effective GN args`);
  }
  growth.sort((a, b) => b.delta - a.delta || byName(a, b));
  const profileChange =
    candidate.profile !== baseline.profile ? { from: baseline.profile, to: candidate.profile } : undefined;
  return {
    platform: candidate.platform,
    profile: candidate.profile,
    ...(profileChange ? { profileChange } : {}),
    role: candidate.role,
    passed: !errors.length,
    errors,
    totals,
    added,
    removed,
    growth: growth.slice(0, top),
  };
}

export function markdown(r) {
  const cell = s => s.replaceAll("|", "\\|").replace(/[\r\n]/g, " ");
  const mib = n => n === null ? "n/a" : (n / MiB).toFixed(2);
  const profileLabel = r.profileChange ? `${r.profileChange.from} -> ${r.profileChange.to}` : r.profile;
  const lines = [`## ${r.platform} / ${profileLabel} / ${r.role} — ${r.passed ? "PASS" : "FAIL"}`,
    "", "| Item | Baseline MiB | Candidate MiB | Change MiB | Change % |", "|---|---:|---:|---:|---:|"];
  for (const [label, m] of [...Object.entries(r.totals), ...r.growth.map(f => [f.path, f])]) {
    lines.push(`| ${cell(label)} | ${mib(m.before)} | ${mib(m.after)} | ${mib(m.delta)} | ${m.percent?.toFixed(2) ?? "n/a"} |`);
  }
  lines.push("", "| File change | Path |", "|---|---|");
  for (const action of ["added", "removed"]) for (const p of r[action]) lines.push(`| ${action} | ${cell(p)} |`);
  return lines.concat("", r.errors.map(s => "- " + cell(s))).join("\n") + "\n";
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  try {
    const names = ["platform", "profile", "role", "candidate", "baseline", "gn-args", "write-inventory", "markdown", "top"];
    const { values: v } = parseArgs({ options: Object.fromEntries(names.map(n => [n, { type: "string" }])) });
    if (!v.candidate || !v.baseline) throw new Error("--candidate and --baseline are required");
    const id = { platform: v.platform, profile: v.profile ?? "default", role: v.role ?? "host" };
    const c = inventory(v.candidate, id);
    const b = v.baseline.endsWith(".json") ? JSON.parse(fs.readFileSync(v.baseline, "utf8")) : inventory(v.baseline, id);
    const r = compare(c, b, { top: Number(v.top ?? 20), gnArgs: v["gn-args"] && fs.readFileSync(v["gn-args"], "utf8") });
    console.log(JSON.stringify(r, null, 2));
    const md = markdown(r);
    if (v.markdown) fs.writeFileSync(v.markdown, md);
    else process.stderr.write(md);
    if (!r.passed) process.exitCode = 1;
    else if (v["write-inventory"]) fs.writeFileSync(v["write-inventory"], JSON.stringify(c, null, 2) + "\n");
  } catch (e) {
    console.error(e.message);
    process.exitCode = 1;
  }
}
