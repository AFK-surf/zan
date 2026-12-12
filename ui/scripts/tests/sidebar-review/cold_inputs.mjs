#!/usr/bin/env node
// Print, as a JSON array, every pinned Chromium source file engine/scripts/apply-patches.mjs of the Zan tree at
// <root> reads: the files it patches and the read-only sources its imported checks name (childProbeSources since
// 2d4a07c). review.py's cold() materializes exactly this list, so a new read-only input is picked up where the
// applier declares it instead of in a copy kept here.
import fs from "node:fs";
import path from "node:path";
import { pathToFileURL } from "node:url";

export async function coldInputs(root) {
  const script = fs.readFileSync(path.join(root, "engine/scripts/apply-patches.mjs"), "utf8");
  // the same rule check-pr-budget.sh and verify-m159-patches.mjs count the patch surface by
  const patched = [...script.matchAll(/patchFile\(\s*"([^"]+)"/g)].map((m) => m[1]);
  if (patched.length === 0) throw new Error("no patchFile(...) targets in engine/scripts/apply-patches.mjs");
  const readOnly = [];
  const probe = path.join(root, "engine/scripts/verify-child-probe-binding.mjs");
  const importsProbe = /from\s+["']\.\/verify-child-probe-binding\.mjs["']/.test(script);
  if (importsProbe) {
    const { childProbeSources } = await import(pathToFileURL(probe).href);
    if (!Array.isArray(childProbeSources) || childProbeSources.length === 0)
      throw new Error("verify-child-probe-binding.mjs exports no childProbeSources");
    readOnly.push(...childProbeSources);
  }
  return [...new Set([...patched, ...readOnly])].sort();
}

if (import.meta.url === pathToFileURL(process.argv[1] ?? "").href) {
  const root = process.argv[2];
  if (!root) {
    console.error("Usage: node cold_inputs.mjs <zan-root>");
    process.exit(2);
  }
  process.stdout.write(JSON.stringify(await coldInputs(path.resolve(root))) + "\n");
}
