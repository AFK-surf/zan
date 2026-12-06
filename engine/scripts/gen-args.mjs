#!/usr/bin/env node
import crypto from "node:crypto";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const args = process.argv.slice(2);
const force = args.includes("--force");
const positional = args.filter((a) => !a.startsWith("--"));
const platform = positional[0];
const outPath = positional[1];

if (!platform || !["mac", "win"].includes(platform) || !outPath) {
  console.error("Usage: node engine/scripts/gen-args.mjs <mac|win> <path/to/args.gn> [--force]");
  process.exit(1);
}

const gnDir = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", "gn");
const common = fs.readFileSync(path.join(gnDir, "common.gn"), "utf8").trimEnd();
const plat = fs.readFileSync(path.join(gnDir, `${platform}.gn`), "utf8").trimEnd();
const content = `${common}\n${plat}\n`;
const nextHash = crypto.createHash("sha256").update(content).digest("hex").slice(0, 16);

if (fs.existsSync(outPath) && !force) {
  const existing = fs.readFileSync(outPath, "utf8");
  const curHash = crypto.createHash("sha256").update(existing).digest("hex").slice(0, 16);
  if (curHash !== nextHash) {
    console.error(
      `Refusing to overwrite ${outPath}: args.gn hash changed (${curHash} -> ${nextHash}), which may trigger a full rebuild. Pass --force to override.`
    );
    process.exit(1);
  }
  console.log(`args.gn unchanged (${curHash}): ${outPath}`);
  process.exit(0);
}

fs.mkdirSync(path.dirname(path.resolve(outPath)), { recursive: true });
fs.writeFileSync(outPath, content, "utf8");
console.log(`Wrote ${outPath} (${platform}, sha256:${nextHash})`);
