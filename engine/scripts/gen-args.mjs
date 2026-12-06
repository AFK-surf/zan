#!/usr/bin/env node
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const platform = process.argv[2];
const outPath = process.argv[3];
if (!platform || !["mac", "win"].includes(platform) || !outPath) {
  console.error("Usage: node engine/scripts/gen-args.mjs <mac|win> <path/to/args.gn>");
  process.exit(1);
}

const gnDir = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", "gn");
const common = fs.readFileSync(path.join(gnDir, "common.gn"), "utf8").trimEnd();
const plat = fs.readFileSync(path.join(gnDir, `${platform}.gn`), "utf8").trimEnd();

fs.mkdirSync(path.dirname(path.resolve(outPath)), { recursive: true });
fs.writeFileSync(outPath, `${common}\n${plat}\n`, "utf8");
console.log(`Wrote ${outPath} (${platform})`);
