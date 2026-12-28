#!/usr/bin/env node
// Which engine sources the published hosts were NOT built from.
//
// For each artifact in engine-manifest.json, check its `build` record (engine-build-id.mjs checkRecord: shape,
// artifact, platform, Chromium pin, profile, digest version, every git-derived field), and with --baseline that the
// change since that commit did not rebind a published artifact's record (checkRebinding). Then list the engine input
// files of that platform (engineInputs) that changed between the recorded build commit and --head, and a change of
// the Chromium pin. Those changes are in the repository but not in the sources the host was built from. A record is
// evidence of what a build was given, not a measurement of the binary.
//
//   node engine/scripts/engine-drift.mjs [--head REV] [--platform P] [--manifest PATH] [--baseline REV] [--fetch]
//                                        [--json] [--fail-on-drift] [--fail-on-unrecorded]
//
// Exit codes: 0 report only; 1 a record is unsound, rebound, or its commit cannot be read; 2 bad arguments;
// 3 --fail-on-drift and a host was built from other sources; 4 --fail-on-unrecorded and a host has no record.
// With GITHUB_STEP_SUMMARY set, the report is appended there as Markdown; under GitHub Actions without --json,
// warnings and errors are annotated.
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { PLATFORMS, checkArtifact, checkRebinding, checkRecord, engineDrift, ensureCommit, showAt } from "./engine-build-id.mjs";

const args = process.argv.slice(2);
const VALUED = ["--head", "--platform", "--manifest", "--baseline"];
for (const [i, a] of args.entries()) {
  if (VALUED.includes(a) && (i + 1 >= args.length || args[i + 1].startsWith("--"))) {
    console.error(`${a} needs a value`);
    process.exit(2);
  }
}
function flag(name, fallback) {
  const i = args.indexOf(name);
  return i >= 0 ? args[i + 1] : fallback;
}
const repo = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", "..");
const manifestPath = path.resolve(repo, flag("--manifest", "engine-manifest.json"));
const head = flag("--head", "HEAD");
const baselineRev = flag("--baseline", "");
const fetch = args.includes("--fetch");
const json = args.includes("--json");
const onlyPlatform = flag("--platform", "");
if (onlyPlatform && !PLATFORMS.includes(onlyPlatform)) {
  console.error(`unknown --platform ${onlyPlatform} (expected ${PLATFORMS.join(" or ")})`);
  process.exit(2);
}
const manifest = JSON.parse(fs.readFileSync(manifestPath, "utf8"));
const headPin = JSON.parse(showAt(repo, head, "engine-manifest.json")).chromiumCommit;
// An explicit baseline must be read: a typo or an unreadable manifest is an error, never "nothing to compare".
let baseline = null;
if (baselineRev) {
  try {
    ensureCommit(repo, baselineRev, { fetch });
    baseline = JSON.parse(showAt(repo, baselineRev, "engine-manifest.json"));
  } catch (err) {
    console.error(`cannot read the baseline manifest at ${baselineRev}: ${err.message.split("\n")[0]}`);
    process.exit(1);
  }
}

const reports = [];
for (const platform of PLATFORMS) {
  if (onlyPlatform && platform !== onlyPlatform) continue;
  const artifact = manifest.artifacts?.[platform];
  const report = { platform, engineVersion: manifest.engineVersion, status: "", build: artifact?.build ?? null, drift: [], problems: [] };
  report.problems.push(...checkRebinding(baseline, manifest, platform));
  if (!artifact) {
    if (!onlyPlatform && !report.problems.length) continue;
    if (!report.problems.length) report.problems.push({ field: "artifact", detail: `no ${platform} artifact in the manifest` });
    report.status = "invalid";
  } else if (!artifact.build) {
    report.problems.push(...checkArtifact(manifest, platform));
    report.status = report.problems.length ? "invalid" : "unrecorded";
  } else {
    try {
      ensureCommit(repo, artifact.build.zanCommit, { fetch });
      report.problems.push(...checkRecord(repo, manifest, platform));
    } catch (err) {
      report.problems.push({ field: "zanCommit", detail: err.message });
    }
    if (report.problems.length) {
      report.status = "invalid";
    } else {
      report.drift = engineDrift(repo, artifact.build.zanCommit, head, platform, artifact.build.gnProfile);
      if (headPin !== artifact.build.chromiumCommit) report.drift.unshift(`Chromium pin ${artifact.build.chromiumCommit} -> ${headPin}`);
      report.status = report.drift.length ? "drift" : "current";
    }
  }
  reports.push(report);
}

const short = (sha) => (sha ? sha.slice(0, 12) : "");
function builtFrom(r) {
  return `${r.build.source} record matches git: built from \`${short(r.build.zanCommit)}\` (tree \`${short(r.build.zanTree)}\`)`;
}
function lines(r, md) {
  const code = (s) => (md ? `\`${s}\`` : s);
  const bold = (s) => (md ? `**${s}**` : s);
  const what = `${code(r.platform)} host ${code(r.engineVersion)}`;
  const item = (s) => (md ? `  - ${s}` : `  ${s}`);
  const from = r.build ? (md ? builtFrom(r) : builtFrom(r).replaceAll("`", "")) : "";
  switch (r.status) {
    case "unrecorded":
      return [`${what}: ${bold("build provenance unrecorded")}; which engine sources it was built from is unverified.`];
    case "invalid":
      return [`${what}: ${bold("build record rejected")}:`, ...r.problems.map((p) => item(`${p.field}: ${p.detail}`))];
    case "current":
      return [`${what}: ${from}; no engine input of ${r.platform} changed up to ${code(head)}.`];
    default:
      return [
        `${what}: ${from}; ${bold(`${r.drift.length} engine input(s) changed since and are not in the sources it was built from`)}:`,
        ...r.drift.map((f) => item(code(f))),
      ];
  }
}

if (json) {
  process.stdout.write(`${JSON.stringify({ head, baseline: baselineRev || null, reports }, null, 2)}\n`);
} else {
  for (const r of reports) console.log(lines(r, false).join("\n"));
}
if (process.env.GITHUB_STEP_SUMMARY) {
  const body = reports.map((r) => lines(r, true).map((l, i) => (i ? l : `- ${l}`)).join("\n")).join("\n");
  fs.appendFileSync(process.env.GITHUB_STEP_SUMMARY, `### Engine host provenance\n\n${body}\n\n`);
}
if (process.env.GITHUB_ACTIONS && !json) {
  for (const r of reports) {
    if (r.status === "drift") {
      console.log(`::warning title=Engine drift (${r.platform})::${r.drift.length} engine input(s) are not in the sources the published ${r.platform} host was built from`);
    } else if (r.status === "unrecorded") {
      console.log(`::warning title=Engine provenance (${r.platform})::${r.platform} host has no build record; its sources are unverified`);
    } else if (r.status === "invalid") {
      console.log(`::error title=Engine provenance (${r.platform})::${r.problems.map((p) => `${p.field}: ${p.detail}`).join("; ")}`);
    }
  }
}

if (reports.some((r) => r.status === "invalid")) process.exit(1);
if (args.includes("--fail-on-drift") && reports.some((r) => r.status === "drift")) process.exit(3);
if (args.includes("--fail-on-unrecorded") && reports.some((r) => r.status === "unrecorded")) process.exit(4);
