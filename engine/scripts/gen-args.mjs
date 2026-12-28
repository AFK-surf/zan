#!/usr/bin/env node
// Writes args.gn: common.gn + <platform>.gn, then the overrides of a profile (gn/profiles/<profile>.gn and
// gn/profiles/<profile>.<platform>.gn, both optional per platform). The default profile writes common + platform
// byte for byte as before. A profile line `key = value` replaces the line that sets `key`, or is appended when no line
// does; comments and blank lines in a profile are dropped. Changing the profile changes args.gn, which rebuilds every
// object of a warm tree: hence the refusal below without --force.
import crypto from "node:crypto";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";

const ASSIGN = /^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=/;

export function mergeArgs(common, plat, profiles = []) {
  const lines = `${common.trimEnd()}\n${plat.trimEnd()}`.split("\n");
  for (const text of profiles) {
    for (const line of text.split("\n")) {
      const key = line.match(ASSIGN)?.[1];
      if (!key) continue;
      const at = lines.findIndex((l) => l.match(ASSIGN)?.[1] === key);
      if (at >= 0) lines[at] = line.trim();
      else lines.push(line.trim());
    }
  }
  return `${lines.join("\n")}\n`;
}

export function profileFiles(profile, platform) {
  if (profile === "default") return [];
  return [`profiles/${profile}.gn`, `profiles/${profile}.${platform}.gn`];
}

const isMain = process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url);
if (isMain) {
  const args = process.argv.slice(2);
  const force = args.includes("--force");
  const profileAt = args.indexOf("--profile");
  const profile = profileAt >= 0 ? args[profileAt + 1] : "default";
  const positional = args.filter((a, i) => !a.startsWith("--") && (profileAt < 0 || i !== profileAt + 1));
  const platform = positional[0];
  const outPath = positional[1];

  if (!platform || !["mac", "win"].includes(platform) || !outPath || !/^[a-z0-9-]+$/.test(profile || "")) {
    console.error("Usage: node engine/scripts/gen-args.mjs <mac|win> <path/to/args.gn> [--profile <name>] [--force]");
    process.exit(1);
  }

  const gnDir = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", "gn");
  const files = profileFiles(profile, platform);
  if (files.length && !fs.existsSync(path.join(gnDir, files[0]))) {
    console.error(`Unknown GN profile ${profile}: ${path.join(gnDir, files[0])} does not exist`);
    process.exit(1);
  }
  const content = mergeArgs(
    fs.readFileSync(path.join(gnDir, "common.gn"), "utf8"),
    fs.readFileSync(path.join(gnDir, `${platform}.gn`), "utf8"),
    files.filter((f) => fs.existsSync(path.join(gnDir, f))).map((f) => fs.readFileSync(path.join(gnDir, f), "utf8")),
  );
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
  console.log(`Wrote ${outPath} (${platform}, profile ${profile}, sha256:${nextHash})`);
}
