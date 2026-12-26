#!/usr/bin/env node
/**
 * Release changelog drift gate: prevents CHANGELOG.md from presenting unbuilt
 * `engine/` commits (missing from `darwin-arm64` and/or `win32-x64` prebuilt
 * hosts pinned in `engine-manifest.json`) as already shipped features.
 *
 * Reuses `PLATFORMS`, `engineInputs`, `engineDrift`, and `ensureCommit` from
 * `engine/scripts/engine-build-id.mjs` as the single source of truth.
 *
 * Rules:
 *   - Rule A (pure engineInputs unbuilt commit): if its PR number (`#NNN`,
 *     PR range `#A–#B`, `owner/repo#NNN`, or GitHub PR URL) or short SHA
 *     (7+ hex prefix) appears in any non-`### Engine` subsection of
 *     `## [<version>]`, fail closed (exit 1).
 *   - Rule B (mixed commit touching both engineInputs and runtime `ui/` /
 *     `updater/` / `installer/`): if mentioned in a non-`### Engine` subsection,
 *     it must also be disclosed in `### Engine` of the same version, else fail
 *     closed (exit 1).
 *
 * Usage:
 *   node scripts/release/check-changelog-drift.mjs
 *     [--manifest PATH] [--head REV] [--changelog PATH] [--version VER]
 *     [--repo PATH] [--fetch] [--emit-post-cut] [--json]
 *     [--pr-map PATH_OR_JSON] [--github-repo OWNER/NAME] [--strict-github]
 */
import { execFileSync } from "node:child_process";
import fs from "node:fs";
import path from "node:path";
import { fileURLToPath } from "node:url";
import { PLATFORMS, engineDrift, engineInputs, ensureCommit, hasCommit } from "../../engine/scripts/engine-build-id.mjs";

export const DEFAULT_GITHUB_GRAPHQL_URL = "https://api.github.com/graphql";
const GRAPHQL_BATCH_SIZE = 50;
const RUNTIME_NON_ENGINE_RE = /^(?:ui|updater|installer)\//;
const TEST_FILE_RE = /(?:_test\.pion|_test\.py|_test\.cc|_test\.mjs|\.test\.mjs)$/;
const MAC_ONLY_OVERLAY_RE = /(?:_mac\.(?:mm|cc|h)|\.mm)$/;
const WIN_ONLY_OVERLAY_RE = /_win\.(?:cc|h|rc)$/;
const TRAILING_PR_PARENS_RE = /\(\s*(#\d+(?:\s*,\s*#\d+)*)\s*\)\s*$/;
const PR_RANGE_RE = /(?<![0-9A-Za-z_])#(\d+)\s*[–—-]\s*#(\d+)(?![0-9])/g;
const PR_URL_RE = /https?:\/\/github\.com\/[A-Za-z0-9._-]+\/[A-Za-z0-9._-]+\/pull\/(\d+)(?![0-9])/gi;
const PR_REPO_REF_RE = /(?<![0-9A-Za-z_.-])[A-Za-z0-9._-]+\/[A-Za-z0-9._-]+#(\d+)(?![0-9])/g;
const PR_BARE_REF_RE = /(?<![0-9A-Za-z_])#(\d+)(?![0-9])/g;
const HEX_TOKEN_RE = /(?<![0-9a-f])[0-9a-f]{7,40}(?![0-9a-f])/gi;
const FULL_SHA_RE = /^[0-9a-f]{40}$/i;
const REPO_SLUG_RE = /^([A-Za-z0-9._-]+)\/([A-Za-z0-9._-]+)$/;

export function escapeActionsCommand(text) {
  return String(text).replace(/%/g, "%25").replace(/\r/g, "%0D").replace(/\n/g, "%0A");
}

function escapeRegExp(text) {
  return String(text).replace(/[.*+?^${}()|[\]\\]/g, "\\$&");
}

function stripSentryToken(sourceEnv = process.env) {
  const clean = { ...sourceEnv };
  if (!clean.PATH && process.env.PATH) clean.PATH = process.env.PATH;
  delete clean.SENTRY_AUTH_TOKEN;
  return clean;
}

function git(repo, args, opts = {}) {
  const env = stripSentryToken(opts.env || process.env);
  return execFileSync("git", ["-C", repo, ...args], {
    encoding: "utf8",
    stdio: ["ignore", "pipe", "pipe"],
    maxBuffer: 64 * 1024 * 1024,
    ...opts,
    env,
  });
}

function tryGit(repo, args, opts = {}) {
  try {
    return git(repo, args, opts).trim();
  } catch {
    return null;
  }
}

export function isEngineInputPath(filePath, inputs) {
  const norm = filePath.replace(/\\/g, "/");
  for (const input of inputs) {
    if (norm === input || norm.startsWith(`${input}/`)) return true;
  }
  return false;
}

export function isFileApplicableToPlatform(filePath, platform) {
  const norm = String(filePath || "").replace(/\\/g, "/");
  if (!norm.startsWith("engine/overlay/")) return true;
  if (platform === "win32-x64" && MAC_ONLY_OVERLAY_RE.test(norm)) return false;
  if (platform === "darwin-arm64" && WIN_ONLY_OVERLAY_RE.test(norm)) return false;
  return true;
}

export function isRuntimeNonEnginePath(filePath, inputs) {
  const norm = filePath.replace(/\\/g, "/");
  if (isEngineInputPath(norm, inputs)) return false;
  // Host/CI test scripts under ui/scripts/ and unit test files are not shipped runtime code.
  if (norm.startsWith("ui/scripts/")) return false;
  if (TEST_FILE_RE.test(norm)) return false;
  return RUNTIME_NON_ENGINE_RE.test(norm);
}

/**
 * Extracts only trailing parenthesized PR numbers from a commit subject, e.g.
 * `fix(little-zan): open links (#829)` -> `["829"]`,
 * `feat: combo (#101, #202)` -> `["101", "202"]`.
 * Avoids misattributing historical PR mentions in the middle of a subject/body
 * (e.g. `close #906 review nits`) as the commit's own PR number.
 */
export function extractPrNumbers(subject) {
  const firstLine = String(subject || "").split(/\r?\n/, 1)[0];
  const m = TRAILING_PR_PARENS_RE.exec(firstLine);
  if (!m) return [];
  const nums = [];
  const seen = new Set();
  for (const part of m[1].matchAll(/#(\d+)/g)) {
    const num = part[1];
    if (!seen.has(num)) {
      seen.add(num);
      nums.push(num);
    }
  }
  return nums;
}

export function parseGitHubRepoSlug(remoteUrl) {
  const raw = String(remoteUrl || "").trim();
  if (!raw) return "";
  if (REPO_SLUG_RE.test(raw)) return raw;
  const sshScpMatch = /^git@github\.com:([A-Za-z0-9._-]+)\/([A-Za-z0-9._-]+?)(?:\.git)?\/?$/i.exec(raw);
  if (sshScpMatch) return `${sshScpMatch[1]}/${sshScpMatch[2]}`;
  const sshUrlMatch = /^ssh:\/\/(?:[^@/\s]+@)?github\.com\/([A-Za-z0-9._-]+)\/([A-Za-z0-9._-]+?)(?:\.git)?\/?$/i.exec(raw);
  if (sshUrlMatch) return `${sshUrlMatch[1]}/${sshUrlMatch[2]}`;
  const httpsMatch = /^https?:\/\/(?:[^@/\s]+@)?github\.com\/([A-Za-z0-9._-]+)\/([A-Za-z0-9._-]+?)(?:\.git)?\/?$/i.exec(raw);
  if (httpsMatch) return `${httpsMatch[1]}/${httpsMatch[2]}`;
  return "";
}

export function detectGitHubRepoSlug(repo, env = process.env) {
  const fromEnv = parseGitHubRepoSlug(env.GITHUB_REPOSITORY || "");
  if (fromEnv) return fromEnv;
  const originUrl = tryGit(repo, ["remote", "get-url", "origin"], { env });
  return parseGitHubRepoSlug(originUrl || "");
}

export async function resolveCommitPrNumbers({
  repoSlug,
  token,
  shas,
  strict = false,
  fetchImpl = fetch,
  apiUrl = DEFAULT_GITHUB_GRAPHQL_URL,
  timeoutMs = 15_000,
}) {
  const result = new Map();
  const uniqueShas = [...new Set((shas || []).map((s) => String(s || "").trim().toLowerCase()).filter(Boolean))];
  if (uniqueShas.length === 0) return result;

  const slugMatch = REPO_SLUG_RE.exec(String(repoSlug || "").trim());
  if (!slugMatch) {
    throw new Error(`Invalid GitHub repository slug ${JSON.stringify(repoSlug)} (expected owner/name)`);
  }
  if (!token || !String(token).trim()) {
    throw new Error("Missing GitHub token (set GH_TOKEN or GITHUB_TOKEN)");
  }
  for (const sha of uniqueShas) {
    if (!FULL_SHA_RE.test(sha)) {
      throw new Error(`Invalid commit SHA for GraphQL lookup: ${JSON.stringify(sha)}`);
    }
  }

  const [, owner, name] = slugMatch;

  for (let start = 0; start < uniqueShas.length; start += GRAPHQL_BATCH_SIZE) {
    const batch = uniqueShas.slice(start, start + GRAPHQL_BATCH_SIZE);
    const fields = batch
      .map(
        (sha, idx) =>
          `c${idx}: object(oid: "${sha}") { ... on Commit { associatedPullRequests(first: 10) { nodes { number } } } }`,
      )
      .join("\n    ");
    const query = `query($owner: String!, $name: String!) {\n  repository(owner: $owner, name: $name) {\n    ${fields}\n  }\n}`;

    const signal = typeof AbortSignal?.timeout === "function" ? AbortSignal.timeout(timeoutMs) : undefined;
    const res = await fetchImpl(apiUrl, {
      method: "POST",
      headers: {
        authorization: `Bearer ${String(token).trim()}`,
        "content-type": "application/json",
        accept: "application/json",
        "user-agent": "zan-check-changelog-drift",
      },
      body: JSON.stringify({ query, variables: { owner, name } }),
      ...(signal ? { signal } : {}),
    });

    if (!res.ok) {
      const bodyPreview = (await res.text().catch(() => "")).slice(0, 200);
      throw new Error(`GitHub GraphQL HTTP ${res.status}${bodyPreview ? `: ${bodyPreview}` : ""}`);
    }

    const payload = await res.json();
    if (Array.isArray(payload?.errors) && payload.errors.length > 0) {
      const msgs = payload.errors.map((e) => e?.message || JSON.stringify(e)).join("; ");
      throw new Error(`GitHub GraphQL error(s): ${msgs}`);
    }
    const repoNode = payload?.data?.repository;
    if (!repoNode || typeof repoNode !== "object") {
      throw new Error(`GitHub GraphQL returned no repository data for ${owner}/${name}`);
    }

    for (let idx = 0; idx < batch.length; idx += 1) {
      const sha = batch[idx];
      const alias = `c${idx}`;
      const commitObj = repoNode[alias];
      if (strict) {
        if (!commitObj || typeof commitObj !== "object") {
          throw new Error(`GitHub GraphQL returned missing/null commit object for ${sha} (${alias})`);
        }
        if (!commitObj.associatedPullRequests || typeof commitObj.associatedPullRequests !== "object") {
          throw new Error(`GitHub GraphQL returned missing/null associatedPullRequests for ${sha} (${alias})`);
        }
        if (!Array.isArray(commitObj.associatedPullRequests.nodes)) {
          throw new Error(`GitHub GraphQL returned non-array associatedPullRequests.nodes for ${sha} (${alias})`);
        }
      }
      const nodes = commitObj?.associatedPullRequests?.nodes;
      const nums = [];
      const seen = new Set();
      if (Array.isArray(nodes)) {
        for (const node of nodes) {
          const n = node?.number;
          if (Number.isInteger(n) && n > 0) {
            const s = String(n);
            if (!seen.has(s)) {
              seen.add(s);
              nums.push(s);
            }
          }
        }
      }
      result.set(sha, nums);
    }
  }

  return result;
}

export function loadPrMap(prMapArg) {
  if (!prMapArg) return null;
  let rawObj;
  if (typeof prMapArg === "object" && !Array.isArray(prMapArg)) {
    rawObj = prMapArg;
  } else {
    const str = String(prMapArg).trim();
    const text = str.startsWith("{") ? str : fs.readFileSync(path.resolve(str), "utf8");
    rawObj = JSON.parse(text);
  }
  if (!rawObj || typeof rawObj !== "object" || Array.isArray(rawObj)) {
    throw new Error("--pr-map must be a JSON object mapping commit SHA/prefix to PR number array");
  }
  return rawObj;
}

export function mergePrNumbers(existing, additions) {
  const out = [];
  const seen = new Set();
  for (const val of [...(existing || []), ...(additions || [])]) {
    const cleaned = String(val).replace(/^#/, "").trim();
    if (/^\d+$/.test(cleaned) && !seen.has(cleaned)) {
      seen.add(cleaned);
      out.push(cleaned);
    }
  }
  return out;
}

function applyPrMapToCommits(unbuiltCommits, prMap) {
  const entries = Object.entries(prMap).map(([k, v]) => [k.trim().toLowerCase(), Array.isArray(v) ? v : [v]]);
  for (const commit of unbuiltCommits) {
    const shaLower = commit.sha.toLowerCase();
    for (const [key, prs] of entries) {
      if (key.length >= 7 && shaLower.startsWith(key)) {
        commit.prNumbers = mergePrNumbers(commit.prNumbers, prs);
      }
    }
  }
}

export function parseChangelogVersionSection(changelogText, version) {
  const cleanVer = String(version || "").replace(/^v/, "").trim();
  if (!cleanVer) return null;

  const lines = String(changelogText || "").replace(/\r\n/g, "\n").split("\n");
  const versionHeadingRe = new RegExp(`^##\\s+\\[${escapeRegExp(cleanVer)}\\](?:\\s|$)`);

  let startIdx = -1;
  for (let i = 0; i < lines.length; i += 1) {
    if (versionHeadingRe.test(lines[i])) {
      startIdx = i;
      break;
    }
  }
  if (startIdx < 0) return null;

  let endIdx = lines.length;
  for (let i = startIdx + 1; i < lines.length; i += 1) {
    if (/^##\s+/.test(lines[i])) {
      endIdx = i;
      break;
    }
  }

  let currentSubsection = "(top)";
  const engineLines = [];
  const nonEngineLines = [];

  for (let i = startIdx + 1; i < endIdx; i += 1) {
    const line = lines[i];
    const subMatch = /^###\s+(.+?)\s*$/.exec(line);
    if (subMatch) {
      currentSubsection = subMatch[1];
      continue;
    }
    const entry = { lineNumber: i + 1, subsection: currentSubsection, text: line };
    if (/^engine$/i.test(currentSubsection)) {
      engineLines.push(entry);
    } else {
      nonEngineLines.push(entry);
    }
  }

  return {
    version: cleanVer,
    startLine: startIdx + 1,
    endLine: endIdx,
    engineLines,
    nonEngineLines,
  };
}

export function findCommitMentions(lines, commit) {
  const hits = [];
  const seen = new Set();
  const shaLower = commit.sha.toLowerCase();
  const prSet = new Set(commit.prNumbers.map((pr) => String(pr)));
  const prInts = commit.prNumbers.map((pr) => Number.parseInt(pr, 10)).filter((n) => Number.isSafeInteger(n) && n > 0);

  const recordHit = (entry, token) => {
    const key = `${entry.lineNumber}:${token.toLowerCase()}`;
    if (!seen.has(key)) {
      seen.add(key);
      hits.push({ lineNumber: entry.lineNumber, subsection: entry.subsection, token });
    }
  };

  for (const entry of lines) {
    if (prSet.size > 0) {
      // 1. PR ranges: #671–#694, #671—#694, #671-#694
      for (const match of entry.text.matchAll(PR_RANGE_RE)) {
        const start = Number.parseInt(match[1], 10);
        const end = Number.parseInt(match[2], 10);
        if (start <= end) {
          for (const prInt of prInts) {
            if (prInt >= start && prInt <= end) {
              recordHit(entry, match[0]);
            }
          }
        }
      }
      // 2. GitHub PR URLs: https://github.com/AFK-surf/zan/pull/829
      for (const match of entry.text.matchAll(PR_URL_RE)) {
        if (prSet.has(match[1])) {
          recordHit(entry, match[0]);
        }
      }
      // 3. Repo-qualified PR refs: AFK-surf/zan#829
      for (const match of entry.text.matchAll(PR_REPO_REF_RE)) {
        if (prSet.has(match[1])) {
          recordHit(entry, match[0]);
        }
      }
      // 4. Bare PR refs: #829 (boundary-checked so #82 never matches #829)
      for (const match of entry.text.matchAll(PR_BARE_REF_RE)) {
        if (prSet.has(match[1])) {
          recordHit(entry, `#${match[1]}`);
        }
      }
    }

    // 5. Short/full SHA prefix match (strict startsWith, never substring includes)
    for (const match of entry.text.matchAll(HEX_TOKEN_RE)) {
      const token = match[0];
      if (shaLower.startsWith(token.toLowerCase())) {
        recordHit(entry, token);
      }
    }
  }

  return hits;
}

function commitChangedFiles(repo, sha) {
  const out = git(repo, ["diff-tree", "--no-commit-id", "--name-only", "-r", "--root", "--no-renames", "-z", sha]);
  return out.split("\0").filter(Boolean);
}

function readShallowCommits(repo) {
  const shallowRel = tryGit(repo, ["rev-parse", "--git-path", "shallow"]);
  if (!shallowRel) return new Set();
  const shallowPath = path.isAbsolute(shallowRel) ? shallowRel : path.resolve(repo, shallowRel);
  if (!fs.existsSync(shallowPath)) return new Set();
  return new Set(
    fs
      .readFileSync(shallowPath, "utf8")
      .split(/\r?\n/)
      .map((s) => s.trim().toLowerCase())
      .filter(Boolean),
  );
}

function ensureFullCommitHistory(repo, rev, { fetch = false } = {}) {
  if (!hasCommit(repo, rev)) {
    if (fetch) {
      // Fetch without --depth=1 so commit parents and merge-base stay intact.
      tryGit(repo, ["fetch", "--no-tags", "origin", rev]);
      if (!hasCommit(repo, rev)) {
        tryGit(repo, ["fetch", "--tags", "origin"]);
      }
    }
    if (!hasCommit(repo, rev)) {
      // Fall back to engine-build-id's error wording when unavailable.
      ensureCommit(repo, rev, { fetch: false });
    }
  }
  return git(repo, ["rev-parse", "--verify", `${rev}^{commit}`]).trim();
}

function readManifestZanCommitAt(repo, rev, platform) {
  const raw = tryGit(repo, ["show", `${rev}:engine-manifest.json`]);
  if (!raw) return "";
  try {
    const obj = JSON.parse(raw);
    return String(obj?.artifacts?.[platform]?.build?.zanCommit || "").trim().toLowerCase();
  } catch {
    return "";
  }
}

export function collectUnbuiltCommits(repo, manifest, head = "HEAD", { fetch = false } = {}) {
  const headSha = ensureFullCommitHistory(repo, head, { fetch });
  const shallowCommits = readShallowCommits(repo);

  // Pass 1: resolve every platform's zanCommit, merge-base, and side-branch touched engine files.
  const platformContexts = [];
  for (const platform of PLATFORMS) {
    const artifact = manifest?.artifacts?.[platform];
    const build = artifact?.build;
    if (!build || typeof build.zanCommit !== "string" || !build.zanCommit.trim()) {
      throw new Error(`engine-manifest.json is missing artifacts.${platform}.build.zanCommit`);
    }
    const gnProfile = build.gnProfile || "default";
    const zanSha = ensureFullCommitHistory(repo, build.zanCommit, { fetch });

    let mergeBase = headSha;
    if (zanSha !== headSha) {
      if (shallowCommits.has(zanSha.toLowerCase())) {
        throw new Error(
          `host commit ${zanSha} (${platform}) is shallow-truncated (graft in .git/shallow); full git history is required`,
        );
      }
      mergeBase = tryGit(repo, ["merge-base", zanSha, headSha]);
      if (!mergeBase && fetch) {
        tryGit(repo, ["fetch", "--unshallow", "origin"]);
        tryGit(repo, ["fetch", "--no-tags", "origin", zanSha]);
        mergeBase = tryGit(repo, ["merge-base", zanSha, headSha]);
      }
      if (!mergeBase) {
        throw new Error(
          `cannot compute git merge-base between ${platform} host commit ${zanSha} and ${headSha}; full git history/tags are required`,
        );
      }
    }

    const inputs = engineInputs(platform, gnProfile);
    const driftedFiles = engineDrift(repo, zanSha, headSha, platform, gnProfile).filter((f) =>
      isFileApplicableToPlatform(f, platform),
    );
    const sideBranchEngineFiles = new Set();
    if (mergeBase !== zanSha) {
      const sideDiff = git(repo, ["diff", "--no-renames", "--name-only", "-z", mergeBase, zanSha, "--", ...inputs]);
      for (const f of sideDiff.split("\0").filter(Boolean)) {
        sideBranchEngineFiles.add(f);
      }
    }

    platformContexts.push({
      platform,
      zanSha,
      gnProfile,
      mergeBase,
      inputs,
      driftedFiles,
      sideBranchEngineFiles,
    });
  }

  const platformSummaries = [];
  const bySha = new Map();
  const filesCache = new Map();

  // Pass 2: walk mergeBase..headSha for each platform with drift, excluding clean side-branch host-landing commits.
  for (const ctx of platformContexts) {
    const { platform, zanSha, gnProfile, mergeBase, inputs, driftedFiles } = ctx;
    if (driftedFiles.length === 0) {
      platformSummaries.push({
        platform,
        zanCommit: zanSha,
        gnProfile,
        driftedFiles: [],
        unbuiltCount: 0,
      });
      continue;
    }

    const driftedSet = new Set(driftedFiles);
    const logOut = git(repo, [
      "log",
      "--no-merges",
      "--format=%H%x1f%s%x1e",
      `${mergeBase}..${headSha}`,
      "--",
      ...driftedFiles,
    ]);

    let unbuiltCount = 0;
    for (const rawRecord of logOut.split("\x1e")) {
      const record = rawRecord.trim();
      if (!record) continue;
      const sep = record.indexOf("\x1f");
      if (sep < 0) continue;
      const sha = record.slice(0, sep).trim();
      const subject = record.slice(sep + 1).trim();
      if (!sha) continue;

      let changedFiles = filesCache.get(sha);
      if (!changedFiles) {
        changedFiles = commitChangedFiles(repo, sha);
        filesCache.set(sha, changedFiles);
      }

      const touchedDrifted = changedFiles.filter((f) => driftedSet.has(f) && isFileApplicableToPlatform(f, platform));
      if (touchedDrifted.length === 0) continue;

      // Side-branch host-landing commit check (P1-1):
      // If `mergeBase !== zanSha` and `sha` is the commit that landed `zanSha` into engine-manifest.json,
      // exclude it for `platform` ONLY IF every platform-applicable engineInput file `sha` changed is
      // covered by the union of side-branch engine diffs of all platforms `sha` landed (prevents piggybacking).
      if (mergeBase !== zanSha && changedFiles.includes("engine-manifest.json")) {
        const atCommit = readManifestZanCommitAt(repo, sha, platform);
        const atParent = readManifestZanCommitAt(repo, `${sha}^`, platform);
        if (atCommit === zanSha.toLowerCase() && atParent !== zanSha.toLowerCase()) {
          const landedUnion = new Set();
          for (const other of platformContexts) {
            if (other.mergeBase === other.zanSha) continue;
            const otherAt = readManifestZanCommitAt(repo, sha, other.platform);
            const otherPrev = readManifestZanCommitAt(repo, `${sha}^`, other.platform);
            if (otherAt === other.zanSha.toLowerCase() && otherPrev !== other.zanSha.toLowerCase()) {
              for (const f of other.sideBranchEngineFiles) landedUnion.add(f);
            }
          }
          const commitPlatformEngineFiles = changedFiles.filter(
            (f) => isEngineInputPath(f, inputs) && isFileApplicableToPlatform(f, platform),
          );
          const allCovered = commitPlatformEngineFiles.every((f) => landedUnion.has(f));
          if (allCovered) continue;
        }
      }

      const touchedRuntime = changedFiles.filter((f) => isRuntimeNonEnginePath(f, inputs));
      unbuiltCount += 1;

      let entry = bySha.get(sha);
      if (!entry) {
        entry = {
          sha,
          shortSha: sha.slice(0, 8),
          subject,
          prNumbers: extractPrNumbers(subject),
          mixed: touchedRuntime.length > 0,
          missingPlatforms: [platform],
          touchedEngineFiles: [...touchedDrifted],
          touchedRuntimeFiles: [...touchedRuntime],
        };
        bySha.set(sha, entry);
      } else {
        if (!entry.missingPlatforms.includes(platform)) entry.missingPlatforms.push(platform);
        if (touchedRuntime.length > 0) entry.mixed = true;
        for (const f of touchedDrifted) {
          if (!entry.touchedEngineFiles.includes(f)) entry.touchedEngineFiles.push(f);
        }
        for (const f of touchedRuntime) {
          if (!entry.touchedRuntimeFiles.includes(f)) entry.touchedRuntimeFiles.push(f);
        }
      }
    }

    platformSummaries.push({
      platform,
      zanCommit: zanSha,
      gnProfile,
      driftedFiles,
      unbuiltCount,
    });
  }

  return {
    headSha,
    platforms: platformSummaries,
    unbuiltCommits: [...bySha.values()],
  };
}

export function evaluateChangelogDrift({ unbuiltCommits, section }) {
  const violations = [];
  for (const commit of unbuiltCommits) {
    const nonEngineHits = findCommitMentions(section.nonEngineLines, commit);
    if (nonEngineHits.length === 0) continue;

    if (!commit.mixed) {
      violations.push({
        rule: "A",
        sha: commit.sha,
        shortSha: commit.shortSha,
        prNumbers: commit.prNumbers,
        subject: commit.subject,
        missingPlatforms: commit.missingPlatforms,
        hits: nonEngineHits,
        reason: "pure engineInputs unbuilt commit listed in non-Engine changelog section",
      });
    } else {
      const engineHits = findCommitMentions(section.engineLines, commit);
      if (engineHits.length === 0) {
        violations.push({
          rule: "B",
          sha: commit.sha,
          shortSha: commit.shortSha,
          prNumbers: commit.prNumbers,
          subject: commit.subject,
          missingPlatforms: commit.missingPlatforms,
          hits: nonEngineHits,
          reason: "mixed (engine + runtime) unbuilt commit listed in non-Engine section without disclosure in ### Engine",
        });
      }
    }
  }
  return violations;
}

export function formatPostCutMarkdown(unbuiltCommits, { version = "", head = "HEAD" } = {}) {
  if (unbuiltCommits.length === 0) {
    return `- **Post-cut engine commits**: none (both \`darwin-arm64\` and \`win32-x64\` hosts are up to date with \`${head.slice(0, 8)}\`).\n`;
  }

  const both = [];
  const byPlatform = new Map(PLATFORMS.map((p) => [p, []]));

  for (const commit of unbuiltCommits) {
    if (commit.missingPlatforms.length === PLATFORMS.length) {
      both.push(commit);
    } else {
      for (const p of commit.missingPlatforms) {
        if (byPlatform.has(p)) byPlatform.get(p).push(commit);
      }
    }
  }

  const fmtCommit = (c) => {
    const prSuffix = c.prNumbers.length ? ` (${c.prNumbers.map((n) => `#${n}`).join(", ")})` : "";
    const mixedTag = c.mixed ? " [mixed: engine + runtime]" : "";
    return `  - \`${c.shortSha}\`${prSuffix} ${c.subject}${mixedTag}`;
  };

  const verLabel = version ? ` \`${version}\`` : "";
  const lines = [
    `- **Post-cut engine commits** (not included in the${verLabel} host binaries; will ship in the next host rebuild):`,
  ];

  if (both.length > 0) {
    lines.push("  - **Both (`darwin-arm64`, `win32-x64`)**:");
    for (const c of both) lines.push(`  ${fmtCommit(c)}`);
  }
  for (const p of PLATFORMS) {
    const list = byPlatform.get(p);
    if (list.length > 0) {
      lines.push(`  - **\`${p}\` only**:`);
      for (const c of list) lines.push(`  ${fmtCommit(c)}`);
    }
  }

  return `${lines.join("\n")}\n`;
}

export function parseCliArgs(argv, env = process.env) {
  const defaultRepo = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..", "..");
  let repo = defaultRepo;
  let manifestPath = "";
  let changelogPath = "";
  let head = "HEAD";
  let version = "";
  let fetchFlag = false;
  let emitPostCut = false;
  let json = false;
  let prMap = "";
  let githubRepo = "";
  let strictGithub = false;

  for (let i = 0; i < argv.length; i += 1) {
    const arg = argv[i];
    if (arg === "--fetch") {
      fetchFlag = true;
    } else if (arg === "--emit-post-cut") {
      emitPostCut = true;
    } else if (arg === "--json") {
      json = true;
    } else if (arg === "--strict-github") {
      strictGithub = true;
    } else if (arg === "--repo") {
      if (i + 1 >= argv.length) throw new Error("--repo requires a value");
      repo = path.resolve(argv[++i]);
    } else if (arg === "--manifest") {
      if (i + 1 >= argv.length) throw new Error("--manifest requires a value");
      manifestPath = argv[++i];
    } else if (arg === "--changelog") {
      if (i + 1 >= argv.length) throw new Error("--changelog requires a value");
      changelogPath = argv[++i];
    } else if (arg === "--head") {
      if (i + 1 >= argv.length) throw new Error("--head requires a value");
      head = argv[++i];
    } else if (arg === "--version") {
      if (i + 1 >= argv.length) throw new Error("--version requires a value");
      version = argv[++i];
    } else if (arg === "--pr-map") {
      if (i + 1 >= argv.length) throw new Error("--pr-map requires a value");
      prMap = argv[++i];
    } else if (arg === "--github-repo") {
      if (i + 1 >= argv.length) throw new Error("--github-repo requires a value");
      githubRepo = argv[++i];
    } else {
      throw new Error(`Unknown argument: ${arg}`);
    }
  }

  return {
    repo,
    manifestPath: manifestPath ? path.resolve(manifestPath) : path.join(repo, "engine-manifest.json"),
    changelogPath: changelogPath ? path.resolve(changelogPath) : path.join(repo, "CHANGELOG.md"),
    head,
    version: version.replace(/^v/, "").trim(),
    fetch: fetchFlag,
    emitPostCut,
    json,
    prMap,
    githubRepo: githubRepo.trim(),
    strictGithub,
    githubToken: env.GH_TOKEN || env.GITHUB_TOKEN || "",
  };
}

export async function runCheck(
  {
    repo,
    manifestPath,
    changelogPath,
    head = "HEAD",
    version = "",
    fetch: fetchCommits = false,
    emitPostCut = false,
    json = false,
    prMap = "",
    githubRepo = "",
    strictGithub = false,
    githubToken = process.env.GH_TOKEN || process.env.GITHUB_TOKEN || "",
  },
  {
    log = console.log,
    err = console.error,
    githubActions = Boolean(process.env.GITHUB_ACTIONS),
    fetchImpl = fetch,
    apiUrl = DEFAULT_GITHUB_GRAPHQL_URL,
    env = process.env,
  } = {},
) {
  let manifest;
  try {
    manifest = JSON.parse(fs.readFileSync(manifestPath, "utf8"));
  } catch (error) {
    err(`ERROR: ${escapeActionsCommand(`cannot read manifest ${manifestPath}: ${error.message}`)}`);
    return 1;
  }

  const targetVersion = (version || String(manifest.appVersion || "")).replace(/^v/, "").trim();
  if (!targetVersion) {
    err("ERROR: target version is missing (pass --version or set appVersion in engine-manifest.json)");
    return 1;
  }

  let collected;
  try {
    collected = collectUnbuiltCommits(repo, manifest, head, { fetch: fetchCommits });
  } catch (error) {
    err(`ERROR: ${escapeActionsCommand(error.message)}`);
    return 1;
  }

  if (collected.unbuiltCommits.length > 0) {
    if (prMap) {
      try {
        applyPrMapToCommits(collected.unbuiltCommits, loadPrMap(prMap));
      } catch (error) {
        err(`ERROR: ${escapeActionsCommand(error.message)}`);
        return 1;
      }
    } else {
      const repoSlug = githubRepo ? parseGitHubRepoSlug(githubRepo) : detectGitHubRepoSlug(repo, env);
      const token = String(githubToken || "").trim();
      if ((token && repoSlug) || strictGithub) {
        try {
          const prBySha = await resolveCommitPrNumbers({
            repoSlug,
            token,
            shas: collected.unbuiltCommits.map((c) => c.sha),
            strict: strictGithub,
            fetchImpl,
            apiUrl,
          });
          for (const commit of collected.unbuiltCommits) {
            const resolved = prBySha.get(commit.sha.toLowerCase());
            if (resolved?.length) {
              commit.prNumbers = mergePrNumbers(commit.prNumbers, resolved);
            }
          }
        } catch (error) {
          const msg = `Failed to resolve commit PR numbers via GitHub GraphQL: ${error.message}`;
          if (strictGithub) {
            if (json) {
              log(JSON.stringify({ version: targetVersion, head: collected.headSha, ok: false, error: msg }, null, 2));
            } else {
              if (githubActions) log(`::error title=Changelog drift::${escapeActionsCommand(msg)}`);
              err(`ERROR: ${escapeActionsCommand(msg)}`);
            }
            return 1;
          }
          if (!json) {
            if (githubActions) log(`::warning title=Changelog drift::${escapeActionsCommand(msg)}`);
            else err(`WARNING: ${escapeActionsCommand(msg)}`);
          }
        }
      }
    }
  }

  if (emitPostCut) {
    const md = formatPostCutMarkdown(collected.unbuiltCommits, {
      version: targetVersion,
      head: collected.headSha,
    });
    if (json) {
      log(
        JSON.stringify(
          {
            version: targetVersion,
            head: collected.headSha,
            platforms: collected.platforms,
            unbuiltCommits: collected.unbuiltCommits,
            markdown: md,
          },
          null,
          2,
        ),
      );
    } else {
      log(md.trimEnd());
    }
    return 0;
  }

  let changelogText;
  try {
    changelogText = fs.readFileSync(changelogPath, "utf8");
  } catch (error) {
    err(`ERROR: ${escapeActionsCommand(`cannot read changelog ${changelogPath}: ${error.message}`)}`);
    return 1;
  }

  const section = parseChangelogVersionSection(changelogText, targetVersion);
  if (!section) {
    const msg = `CHANGELOG section ## [${targetVersion}] not found in ${changelogPath}`;
    if (json) {
      log(JSON.stringify({ version: targetVersion, head: collected.headSha, ok: false, error: msg }, null, 2));
    } else {
      if (githubActions) log(`::error title=Changelog drift::${escapeActionsCommand(msg)}`);
      err(`ERROR: ${escapeActionsCommand(msg)}`);
    }
    return 1;
  }

  const violations = evaluateChangelogDrift({ unbuiltCommits: collected.unbuiltCommits, section });

  if (json) {
    log(
      JSON.stringify(
        {
          version: targetVersion,
          head: collected.headSha,
          platforms: collected.platforms,
          unbuiltCommits: collected.unbuiltCommits,
          violations,
          ok: violations.length === 0,
        },
        null,
        2,
      ),
    );
    return violations.length === 0 ? 0 : 1;
  }

  if (violations.length === 0) {
    log(
      `Changelog drift gate PASS: version=${targetVersion}, head=${collected.headSha.slice(0, 8)}, ` +
        `unbuilt_engine_commits=${collected.unbuiltCommits.length}, violations=0`,
    );
    return 0;
  }

  err(
    `ERROR: Changelog drift gate FAILED for Zan ${targetVersion} (${violations.length} violation(s)):`,
  );
  for (const v of violations) {
    const prDesc = v.prNumbers.length ? ` (${v.prNumbers.map((n) => `#${n}`).join(", ")})` : "";
    const hitDesc = v.hits.map((h) => `line ${h.lineNumber} [### ${h.subsection}] matched ${h.token}`).join("; ");
    const detail =
      `[Rule ${v.rule}] commit ${v.shortSha}${prDesc} missing from [${v.missingPlatforms.join(", ")}] ` +
      `— ${hitDesc} (${v.reason})`;
    if (githubActions) log(`::error title=Changelog drift::${escapeActionsCommand(detail)}`);
    err(`  - ${escapeActionsCommand(detail)}`);
  }
  return 1;
}

async function main() {
  let opts;
  try {
    opts = parseCliArgs(process.argv.slice(2), process.env);
  } catch (error) {
    console.error(
      `ERROR: ${escapeActionsCommand(error.message)}\n` +
        "Usage: node scripts/release/check-changelog-drift.mjs [--manifest PATH] [--head REV] " +
        "[--changelog PATH] [--version VER] [--repo PATH] [--fetch] [--emit-post-cut] [--json] " +
        "[--pr-map PATH_OR_JSON] [--github-repo OWNER/NAME] [--strict-github]",
    );
    process.exit(2);
  }
  process.exit(await runCheck(opts));
}

if (process.argv[1] && fs.realpathSync(path.resolve(process.argv[1])) === fs.realpathSync(fileURLToPath(import.meta.url))) {
  await main();
}
