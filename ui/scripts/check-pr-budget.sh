#!/usr/bin/env bash
# Mechanical red-line & PR-budget verifier (runs locally and unconditionally on every PR in CI):
#   1. Enforces upstream Chromium patch surface <= 33 (and prints delta vs base ref).
#   2. Blocks ANY new or modified React/WebUI code in `shell/`, new `*.tsx`/`*.jsx`, or new JS added
#      to `zan_shell_data_source.cc` (pure deletions are allowed for Stage 3C cleanup).
#   3. Checks pure C++20 offline modules compile cleanly under `-Wunsafe-buffer-usage -Werror`
#      when clang++ is available.
#   4. Reports non-test production diff size vs base ref (warns above AGENTS.md §4 1,200-line cap).
#
# Usage:
#   bash ui/scripts/check-pr-budget.sh [--require-base] [--merge-group] [base-ref]
#
# --merge-group: base-ref..HEAD is a merge queue group (merge_group.base_sha..head_sha), possibly several PRs on top
# of each other. Every red line holds for the combined result; the single-domain diff cap is a per-PR rule that each
# PR already passed on its own, so here it is reported and does not fail.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
REQUIRE_BASE=0
MERGE_GROUP=0
BASE_REF=""
for arg in "$@"; do
  if [ "$arg" = "--require-base" ]; then
    REQUIRE_BASE=1
  elif [ "$arg" = "--merge-group" ]; then
    MERGE_GROUP=1
  elif [ -z "$BASE_REF" ]; then
    BASE_REF="$arg"
  fi
done
if [ -z "$BASE_REF" ]; then
  BASE_REF="origin/main"
fi
MAX_PATCHED_FILES="${ZAN_MAX_PATCHED_FILES:-33}"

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
const maxFiles = Number(maxStr) || 33;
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
  if [ "$PROD_ADDED" -gt 1200 ] && [ "$MERGE_GROUP" -eq 1 ]; then
    echo "NOTE: merge group diff (+${PROD_ADDED} lines) spans more than the 1,200-line per-PR cap; each PR is held to it on its own."
  elif [ "$PROD_ADDED" -gt 1200 ]; then
    echo "ERROR: non-test diff (+${PROD_ADDED} lines) exceeds AGENTS.md §4 1,200-line single-domain hard limit." >&2
    exit 1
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

# 3. Pure C++20 offline modules & policy headers must stay clean under -Wunsafe-buffer-usage -Werror.
CXX_BIN="${CXX:-clang++}"
if command -v "$CXX_BIN" >/dev/null 2>&1 && "$CXX_BIN" --version 2>/dev/null | grep -qi clang; then
  for src in \
    "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_profile_gate.cc" \
    "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_atc_matcher.cc"; do
    if [ -f "$src" ]; then
      "$CXX_BIN" -std=c++20 -Wunsafe-buffer-usage -Werror -fsyntax-only -I"$ROOT/engine/overlay" "$src"
    fi
  done
  for hdr in \
    "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_win_layout_policy.h" \
    "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_compact_header_policy.h" \
    "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_inset_corner_policy.h" \
    "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_sidebar_resize_policy.h" \
    "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_vsync_pump_policy.h" \
    "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_favicon_policy.h" \
    "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_extensions_policy.h" \
    "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_omnibox_policy.h" \
    "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_updater_policy.h" \
    "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_download_policy.h"; do
    if [ -f "$hdr" ]; then
      "$CXX_BIN" -std=c++20 -Wunsafe-buffer-usage -Werror -x c++ -fsyntax-only -I"$ROOT/engine/overlay" "$hdr"
    fi
  done
  echo "UNSAFE_BUFFER_CHECK_OK"
fi

# 4. Mechanically enforced product, security, and doc-hygiene invariants (replacing prose rules).
# 4a. No Widevine DRM flags or downloaders anywhere in engine/, scripts/, or ui/.
if git -C "$ROOT" grep -niE 'enable_widevine|widevine' -- engine/ scripts/ ui/ ':!ui/scripts/check-pr-budget.sh' >/dev/null 2>&1; then
  echo "ERROR: Widevine DRM reference detected (permanently excluded):" >&2
  git -C "$ROOT" grep -niE 'enable_widevine|widevine' -- engine/ scripts/ ui/ ':!ui/scripts/check-pr-budget.sh' >&2
  exit 1
fi

# 4b. Windows NSIS installer must stay on LZMA (never switch to zlib).
NSI="$ROOT/scripts/release/zan-installer.nsi"
if [ -f "$NSI" ]; then
  if ! grep -qE '^SetCompressor.*lzma$' "$NSI" || grep -qE '^SetCompressor.*zlib' "$NSI"; then
    echo "ERROR: scripts/release/zan-installer.nsi must keep LZMA compression (zlib forbidden)." >&2
    exit 1
  fi
fi

# 4c. Zero secrets or internal PII in tracked files.
if git -C "$ROOT" grep -nE '(@cue\.surf|pengx17|ghp_[A-Za-z0-9]{20,}|github_pat_[A-Za-z0-9_]{20,}|AKIA[0-9A-Z]{16}|BEGIN (RSA|EC|OPENSSH) PRIVATE KEY)' -- . ':!ui/scripts/check-pr-budget.sh' >/dev/null 2>&1; then
  echo "ERROR: secret or internal PII pattern detected in tracked files:" >&2
  git -C "$ROOT" grep -nE '(@cue\.surf|pengx17|ghp_[A-Za-z0-9]{20,}|github_pat_[A-Za-z0-9_]{20,}|AKIA[0-9A-Z]{16}|BEGIN (RSA|EC|OPENSSH) PRIVATE KEY)' -- . ':!ui/scripts/check-pr-budget.sh' >&2
  exit 1
fi

# 4d. Zero dead Farview/retired path references in Markdown docs.
if git -C "$ROOT" grep -nE '(FV_SHOTS_ONLY|pion/cmd/shell_shots|sidebar_modes\.pion|library_panel\.pion|ui/packages/shell_ui/DESIGN\.md|\bpatches/ —)' -- '*.md' >/dev/null 2>&1; then
  echo "ERROR: stale or dead doc reference detected in Markdown:" >&2
  git -C "$ROOT" grep -nE '(FV_SHOTS_ONLY|pion/cmd/shell_shots|sidebar_modes\.pion|library_panel\.pion|ui/packages/shell_ui/DESIGN\.md|\bpatches/ —)' -- '*.md' >&2
  exit 1
fi

# 4e. UI test suite must retain lg::assert_apple_ui and contrast_faults craft gates.
if [ -f "$ROOT/ui/packages/zan_shell/src/sidebar_test.pion" ]; then
  if ! grep -q 'lg::assert_apple_ui' "$ROOT/ui/packages/zan_shell/src/sidebar_test.pion"; then
    echo "ERROR: ui/packages/zan_shell/src/sidebar_test.pion must call lg::assert_apple_ui." >&2
    exit 1
  fi
  if ! grep -q 'contrast_faults' "$ROOT/ui/packages/zan_shell/src/sidebar_test.pion"; then
    echo "ERROR: ui/packages/zan_shell/src/sidebar_test.pion must check contrast_faults." >&2
    exit 1
  fi
fi

# 4f. Win32 SDK header ordering: any C/C++/ObjC++ file under engine/overlay/ including a
# <windows.h>-dependent Win32 SDK header must include <windows.h> first.
python3 "$ROOT/ui/scripts/check_win_sdk_headers.py" "$ROOT"

# 4g. PR commits must not be authored by a bot identity (skip GitHub synthetic merge commits).
if [ "$BASE_OK" -eq 1 ]; then
  BOT_AUTHORS="$(git -C "$ROOT" log --no-merges --format='%h %an <%ae>' "${BASE_REF}..HEAD" | grep -iE '(CommaBot|noreply@anthropic\.com|\[bot\])' || true)"
  if [ -n "$BOT_AUTHORS" ]; then
    echo "ERROR: bot commit author detected on PR branch (use requester identity):" >&2
    echo "$BOT_AUTHORS" >&2
    exit 1
  fi
fi
# 4h. No file under engine/overlay/chrome/browser/ui/zan/ may reuse a retired Stage 3C-2 overlay filename.
python3 - "$ROOT" <<'PY'
import pathlib, re, sys
root = pathlib.Path(sys.argv[1])
src = (root / "engine/scripts/apply-patches.mjs").read_text(encoding="utf-8")
m = re.search(r"RETIRED_ZAN_OVERLAY_FILES\s*=\s*\[([\s\S]*?)\]", src)
retired = re.findall(r"['\"]([^'\"]+)['\"]", m.group(1)) if m else []
if not retired:
    print("ERROR: failed to parse RETIRED_ZAN_OVERLAY_FILES from engine/scripts/apply-patches.mjs", file=sys.stderr)
    sys.exit(1)
zan_dir = root / "engine/overlay/chrome/browser/ui/zan"
hits = [name for name in retired if (zan_dir / name).exists()]
if hits:
    print(f"ERROR: engine/overlay/chrome/browser/ui/zan collides with RETIRED_ZAN_OVERLAY_FILES: {', '.join(hits)}", file=sys.stderr)
    sys.exit(1)
PY

# 4i. Pure Pion unit test names must not claim "Real Chromium".
if git -C "$ROOT" grep -nE '^[[:space:]]*test[[:space:]]+"[^"]*Real Chromium' -- 'ui/packages/**/*_test.pion' >/dev/null 2>&1; then
  echo "ERROR: Pure Pion *_test.pion test name must not claim 'Real Chromium' (keep Mock host vs Real Chromium honest):" >&2
  git -C "$ROOT" grep -nE '^[[:space:]]*test[[:space:]]+"[^"]*Real Chromium' -- 'ui/packages/**/*_test.pion' >&2
  exit 1
fi
echo "REDLINE_LINT_GATES_OK"
