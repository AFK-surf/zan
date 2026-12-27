/**
 * Hold a packaged Zan.app to its debug symbols: every Mach-O binary Zan builds itself must have, in the symbol
 * directory, a dSYM made from that very binary (same LC_UUID). A dSYM of another build symbolicates nothing, and
 * a release is published from the packages and symbols of one run, so this is checked where both are at hand.
 */

import fs from "node:fs";
import path from "node:path";
import { readMachOSectionSize, readMachOUuid } from "./native-host-check.mjs";

/**
 * Mach-O files in the app whose symbols are not expected in the packaging symbol directory, and why. Anything
 * else must have its dSYM: a binary added to the app later is held to the rule until it is listed here.
 */
export const MAC_SYMBOLS_NOT_FROM_PACKAGING = [
  // The engine. Its dSYMs (several GB) are made by the host build on the build machine and stay with it; the
  // packaging run only downloads the host's binaries.
  [/^Contents\/Frameworks\/Chromium Framework\.framework\//, "Chromium host binary: symbols come from the host build"],
  [/^Contents\/MacOS\/Chromium$/, "Chromium host binary: symbols come from the host build"],
  // Compiled by pionc, which writes no debug info, so there is nothing a dSYM could hold.
  [/^Contents\/MacOS\/zan-updater$/, "Pion program: built without debug info"],
  [/^Contents\/MacOS\/zan-sync$/, "Pion program: built without debug info"],
  [/^Contents\/MacOS\/zan-setup-ui$/, "Pion program: built without debug info"],
];

function walkFiles(dir, rel = "") {
  const out = [];
  for (const entry of fs.readdirSync(path.join(dir, rel), { withFileTypes: true })) {
    const child = rel ? `${rel}/${entry.name}` : entry.name;
    if (entry.isSymbolicLink()) continue;
    if (entry.isDirectory()) out.push(...walkFiles(dir, child));
    else if (entry.isFile()) out.push(child);
  }
  return out;
}

/**
 * UUID -> dSYM bundle name, for every DWARF file of every `*.dSYM` directly in `dsymDir`. A DWARF file without a
 * line table is no use to a crash report although its UUID matches (dsymutil writes one from a binary that was
 * stripped first); those are returned apart, in `withoutLines`.
 */
export function readDsymUuids(dsymDir) {
  const byUuid = new Map();
  const withoutLines = new Map();
  if (!dsymDir || !fs.existsSync(dsymDir)) return { byUuid, withoutLines };
  for (const bundle of fs.readdirSync(dsymDir).filter((name) => name.endsWith(".dSYM")).sort()) {
    const dwarfDir = path.join(dsymDir, bundle, "Contents", "Resources", "DWARF");
    if (!fs.existsSync(dwarfDir)) continue;
    for (const file of fs.readdirSync(dwarfDir).sort()) {
      const uuid = readMachOUuid(path.join(dwarfDir, file));
      if (!uuid) continue;
      const lines = readMachOSectionSize(path.join(dwarfDir, file), "__DWARF", "__debug_line");
      (lines > 0 ? byUuid : withoutLines).set(uuid, bundle);
    }
  }
  return { byUuid, withoutLines };
}

/**
 * Throws naming every own binary of `appPath` without a matching dSYM in `dsymDir`. Returns the pairs and the
 * binaries left out, for the log.
 */
export function assertMacSymbolsMatchApp({ appPath, dsymDir }) {
  const { byUuid: dsyms, withoutLines } = readDsymUuids(dsymDir);
  const matched = [];
  const exempt = [];
  const problems = [];
  for (const rel of walkFiles(appPath).sort()) {
    const uuid = readMachOUuid(path.join(appPath, rel));
    if (uuid === null) continue;
    const why = MAC_SYMBOLS_NOT_FROM_PACKAGING.find(([re]) => re.test(rel));
    if (why) {
      exempt.push({ file: rel, reason: why[1] });
    } else if (!uuid) {
      problems.push(`${rel}: no arm64 LC_UUID to pair a dSYM with`);
    } else if (!dsyms.has(uuid) && withoutLines.has(uuid)) {
      problems.push(`${rel}: ${withoutLines.get(uuid)} has its UUID ${uuid} but an empty line table (__DWARF,__debug_line)`);
    } else if (!dsyms.has(uuid)) {
      problems.push(`${rel}: no dSYM with its UUID ${uuid}`);
    } else {
      matched.push({ file: rel, uuid, dsym: dsyms.get(uuid) });
    }
  }
  if (problems.length > 0) {
    const have = [...dsyms].map(([uuid, bundle]) => `${bundle} ${uuid}`).join(", ") || "none";
    throw new Error(
      `Debug symbols in ${dsymDir} do not match the packaged app; crashes in these could not be read:\n  ${problems.join("\n  ")}\n  dSYMs present: ${have}`,
    );
  }
  if (matched.length === 0) throw new Error(`No binary of Zan's own found in ${appPath} to check debug symbols against`);
  return { matched, exempt };
}
