#!/usr/bin/env node
// Print, as a JSON array, every pinned Chromium source file the Zan tree at <root> reads when patching: the
// upstreamPatches and upstreamReadOnly of engine/patches/manifest.json, or for trees older than the manifest the
// patchFile targets of engine/scripts/apply-patches.mjs and the read-only sources its imported checks name.
// review.py's cold() materializes exactly this list, so a new read-only input is picked up where the
// applier declares it instead of in a copy kept here.
import fs from "node:fs";
import path from "node:path";
import { pathToFileURL } from "node:url";

export async function coldInputs(root) {
  // the declared surface (engine/patches/manifest.json) when the tree has one
  const manifestPath = path.join(root, "engine/patches/manifest.json");
  if (fs.existsSync(manifestPath)) {
    const { upstreamPatches, upstreamReadOnly } = JSON.parse(fs.readFileSync(manifestPath, "utf8"));
    if (!Array.isArray(upstreamPatches) || upstreamPatches.length === 0 || !Array.isArray(upstreamReadOnly))
      throw new Error("engine/patches/manifest.json lists no upstreamPatches/upstreamReadOnly");
    return [...new Set([...upstreamPatches, ...upstreamReadOnly])].sort();
  }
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
