#!/usr/bin/env bash
# Mechanical red-line & PR-budget verifier (runs locally and unconditionally on every PR in CI):
#   1. Enforces upstream Chromium patch surface <= 24 (and prints delta vs base ref).
#   2. Blocks ANY new or modified React/WebUI code in `shell/`, new `*.tsx`/`*.jsx`, or new JS added
#      to `zan_shell_data_source.cc` (pure deletions are allowed for Stage 3C cleanup).
#   3. Checks pure C++20 offline modules compile cleanly under `-Wunsafe-buffer-usage -Werror`
#      when clang++ is available.
#   4. Reports non-test production diff size vs base ref (warns above AGENTS.md §4 1,200-line cap).
#
# Usage:
#   bash ui/scripts/check-pr-budget.sh [--require-base] [base-ref]
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
REQUIRE_BASE=0
BASE_REF=""
for arg in "$@"; do
  if [ "$arg" = "--require-base" ]; then
    REQUIRE_BASE=1
  elif [ -z "$BASE_REF" ]; then
    BASE_REF="$arg"
  fi
done
if [ -z "$BASE_REF" ]; then
  BASE_REF="origin/main"
fi
MAX_PATCHED_FILES="${ZAN_MAX_PATCHED_FILES:-24}"

BASE_OK=0
if git -C "$ROOT" rev-parse -q --verify "${BASE_REF}^{commit}" >/dev/null 2>&1; then
  BASE_OK=1
elif [ "$REQUIRE_BASE" -eq 1 ]; then
  echo "ERROR: required base ref '${BASE_REF}' is not present in git history (refusing to silently skip PR red-line diff checks)." >&2
  exit 1
fi

# 1. Patch surface budget check (zero-network static count + delta vs BASE_REF).
node - "$ROOT" "$BASE_REF" "$MAX_PATCHED_FILES" "$BASE_OK" <<'NODE'
const fs = require("node:fs");
const path = require("node:path");
const { execFileSync } = require("node:child_process");

const [root, baseRef, maxStr, baseOk] = process.argv.slice(2);
const maxFiles = Number(maxStr) || 24;
const src = fs.readFileSync(path.join(root, "engine/scripts/apply-patches.mjs"), "utf8");
const files = [...src.matchAll(/patchFile\(\s*"([^"]+)"/g)].map((m) => m[1]);
if (files.length === 0 || files.length > maxFiles) {
  console.error(`ERROR: upstream patch count ${files.length} exceeds budget ${maxFiles}`);
  process.exit(1);
}
if (baseOk === "1") {
  const baseSrc = execFileSync("git", ["-C", root, "show", `${baseRef}:engine/scripts/apply-patches.mjs`], {
    encoding: "utf8",
    stdio: ["ignore", "pipe", "ignore"],
  });
  const baseFiles = [...baseSrc.matchAll(/patchFile\(\s*"([^"]+)"/g)].map((m) => m[1]);
  const added = files.filter((f) => !baseFiles.includes(f));
  const removed = baseFiles.filter((f) => !files.includes(f));
  console.log(
    `PATCH_BUDGET_OK: ${files.length}/${maxFiles} (vs ${baseRef}: ${baseFiles.length} -> ${files.length}, +${added.length} -${removed.length})`,
  );
} else {
  console.log(`PATCH_BUDGET_OK: ${files.length}/${maxFiles}`);
}
NODE

# 2. Zero new React / WebUI red-line check (allows pure deletions in shell/ or zan_shell_data_source.cc).
if [ "$BASE_OK" -eq 1 ]; then
  SHELL_ADDED="$(git -C "$ROOT" diff --numstat "$BASE_REF" -- shell/ | awk '$1 ~ /^[0-9]+$/ && $1 > 0 { print $3 " (+" $1 ")" }')"
  if [ -n "$SHELL_ADDED" ]; then
    echo "ERROR: zero-React red line violated — lines added under shell/:" >&2
    echo "$SHELL_ADDED" >&2
    exit 1
  fi
  TSX_ADDED="$(git -C "$ROOT" diff --name-status --diff-filter=AM "$BASE_REF" -- '*.tsx' '*.jsx')"
  if [ -n "$TSX_ADDED" ]; then
    echo "ERROR: zero-React red line violated — added/modified JSX/TSX files:" >&2
    echo "$TSX_ADDED" >&2
    exit 1
  fi
  if [ -f "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_shell_data_source.cc" ]; then
    DS_ADDED="$(git -C "$ROOT" diff --numstat "$BASE_REF" -- engine/overlay/chrome/browser/ui/zan/zan_shell_data_source.cc | awk '$1 ~ /^[0-9]+$/ && $1 > 0 { print $1 }')"
    if [ -n "$DS_ADDED" ]; then
      echo "ERROR: zero-WebUI red line violated — added +${DS_ADDED} lines to zan_shell_data_source.cc" >&2
      exit 1
    fi
  fi

  # 4. Non-test production line delta & separate executable verifier line delta report.
  PROD_ADDED="$(git -C "$ROOT" diff --numstat "$BASE_REF" -- . \
    ':!*test*' ':!*smoke*' ':!*probe*' ':!*e2e*' ':!*.lock' ':!package-lock.json' \
    | awk '$1 ~ /^[0-9]+$/ { s += $1 } END { print s + 0 }')"
  VERIFIER_ADDED="$(git -C "$ROOT" diff --numstat "$BASE_REF" -- \
    'engine/scripts/e2e-*.mjs' 'engine/scripts/probe-*.mjs' \
    ':!*test*' \
    | awk '$1 ~ /^[0-9]+$/ { s += $1 } END { print s + 0 }')"
  echo "PR_BUDGET_STATS: non_test_added=${PROD_ADDED} (target <= 1200) verifier_added=${VERIFIER_ADDED}"
  if [ "$PROD_ADDED" -gt 1200 ]; then
    echo "WARNING: non-test diff (+${PROD_ADDED} lines) exceeds AGENTS.md §4 1,200-line single-domain target." >&2
  fi
fi

# 2b. If ui/deps/invar exists locally, verify its git metadata and exact 40-char HEAD match ui/deps.env INVAR_REV.
if [ -d "$ROOT/ui/deps/invar" ]; then
  if [ ! -e "$ROOT/ui/deps/invar/.git" ]; then
    echo "ERROR: local ui/deps/invar exists without git metadata (.git missing); cannot prove INVAR_REV provenance." >&2
    exit 1
  fi
  PIN_INVAR="$(grep -E '^INVAR_REV=' "$ROOT/ui/deps.env" | cut -d= -f2 | tr -d '[:space:]')"
  if ! printf '%s\n' "$PIN_INVAR" | grep -qE '^[0-9a-f]{40}$'; then
    echo "ERROR: ui/deps.env INVAR_REV (${PIN_INVAR:-missing}) must be a full 40-char commit SHA (required by fetch-deps.sh)." >&2
    exit 1
  fi
  ACTUAL_INVAR="$(git -C "$ROOT/ui/deps/invar" rev-parse HEAD 2>/dev/null || true)"
  if [ "$ACTUAL_INVAR" != "$PIN_INVAR" ]; then
    echo "ERROR: local ui/deps/invar HEAD (${ACTUAL_INVAR:-missing}) does not match ui/deps.env INVAR_REV (${PIN_INVAR}). Update ui/deps/invar cleanly to ${PIN_INVAR} (or run bash ui/scripts/fetch-deps.sh on a clean checkout)." >&2
    exit 1
  fi
  echo "INVAR_PIN_CHECK_OK: ${ACTUAL_INVAR:0:12}"
fi

# 3. Pure C++20 offline modules must stay clean under -Wunsafe-buffer-usage -Werror.
CXX_BIN="${CXX:-clang++}"
if command -v "$CXX_BIN" >/dev/null 2>&1 && "$CXX_BIN" --version 2>/dev/null | grep -qi clang; then
  for src in \
    "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_profile_gate.cc" \
    "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_atc_matcher.cc"; do
    if [ -f "$src" ]; then
      "$CXX_BIN" -std=c++20 -Wunsafe-buffer-usage -Werror -fsyntax-only -I"$ROOT/engine/overlay" "$src"
    fi
  done
  echo "UNSAFE_BUFFER_CHECK_OK"
fi
