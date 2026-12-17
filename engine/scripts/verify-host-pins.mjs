// Required PR/merge-group check on engine-manifest.json: fetch only when a pinned host changes.
// Each downloaded file is checked against its own manifest before the archive reader sees it.
import crypto from "node:crypto";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { pipeline } from "node:stream/promises";
import { fileURLToPath } from "node:url";
import { PLATFORMS, showAt } from "./engine-build-id.mjs";
import { compare, inventory, markdown } from "./verify-host-artifacts.mjs";

async function readPin(manifest, id) {
  const a = manifest.artifacts[id.platform];
  const url = new URL(a.url, manifest.r2BaseUrl.replace(/\/?$/, "/"));
  if (url.protocol !== "https:" || !/^[a-f0-9]{64}$/.test(a.sha256) ||
      !Number.isSafeInteger(a.size) || a.size <= 0) throw new Error("Invalid host pin: " + id.platform);
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "zan-pin-"));
  try {
    const response = await fetch(url);
    if (!response.ok) throw new Error(`HTTP ${response.status} for ${url}`);
    const dest = path.join(tmp, path.basename(url.pathname));
    const hash = crypto.createHash("sha256");
    let bytes = 0;
    await pipeline(response.body, async function* (source) {
      for await (const chunk of source) {
        bytes += chunk.length;
        if (bytes > a.size) throw new Error("Host exceeds pinned download size");
        hash.update(chunk);
        yield chunk;
      }
    }, fs.createWriteStream(dest, { flags: "wx" }));
    if (bytes !== a.size || hash.digest("hex") !== a.sha256) throw new Error("Host size or SHA-256 mismatch: " + id.platform);
    return inventory(dest, id);
  } finally {
    fs.rmSync(tmp, { recursive: true, force: true });
  }
}

export async function verifyPins(previous, next, read = readPin) {
  const reports = [];
  for (const platform of PLATFORMS) {
    const old = previous.artifacts[platform], pin = next.artifacts[platform];
    if (!old?.sha256 || !pin?.sha256) throw new Error("Missing host pin: " + platform);
    if (old.sha256 === pin.sha256) continue;
    if (!pin.build?.gnProfile || pin.build.gnProfile !== old.build?.gnProfile) throw new Error("No same-profile host baseline: " + platform);
    const id = { platform, role: "host", profile: pin.build.gnProfile };
    const base = await read(previous, id);
    reports.push(compare(await read(next, id), base));
  }
  return reports;
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const repo = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "../..");
  const base = process.argv[2];
  if (!/^[a-f0-9]{40}$/.test(base ?? "")) throw new Error("Expected the PR or merge group's base SHA");
  const previous = JSON.parse(showAt(repo, base, "engine-manifest.json"));
  const next = JSON.parse(fs.readFileSync(path.join(repo, "engine-manifest.json"), "utf8"));
  for (const report of await verifyPins(previous, next)) {
    console.log(JSON.stringify(report));
    const table = markdown(report);
    console.log(table);
    if (process.env.GITHUB_STEP_SUMMARY) fs.appendFileSync(process.env.GITHUB_STEP_SUMMARY, table);
    if (!report.passed) process.exitCode = 1;
  }
}
