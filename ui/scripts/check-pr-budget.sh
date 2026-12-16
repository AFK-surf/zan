#!/usr/bin/env bash
# Mechanical red-line & PR-budget verifier (runs locally and unconditionally on every PR in CI):
#   1. Checks the declared upstream patch surface (engine/patches/manifest.json via
#      engine/scripts/patch-manifest.mjs): nothing may write an upstream Chromium path the manifest does
#      not declare (patches, overlay overwrites/deletions, retired names). The file count is a trend, not a cap.
#   2. Blocks ANY new or modified React/WebUI code in `shell/`, new `*.tsx`/`*.jsx`, or new JS added
#      to `zan_shell_data_source.cc` (pure deletions are allowed for Stage 3C cleanup).
#   3. Checks pure C++20 offline modules compile cleanly under `-Wunsafe-buffer-usage -Werror`
#      when clang++ is available.
#   4. Enforces the AGENTS.md §4 1,200-line non-test cap (patch-manifest.mjs budget, run from the base ref's copy).
#      Lines of declared `.patch` files count as the diff they render on pinned Chromium; a change of carrier
#      (apply.kind) must render byte-identical on the same pin and target set, whatever its size.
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

BASE_OK=0
if git -C "$ROOT" rev-parse -q --verify "${BASE_REF}^{commit}" >/dev/null 2>&1; then
  BASE_OK=1
elif [ "$REQUIRE_BASE" -eq 1 ]; then
  echo "ERROR: required base ref '${BASE_REF}' is not present in git history (refusing to silently skip PR red-line diff checks)." >&2
  exit 1
fi

# 2. Fast fail-early checks first: zero-React/WebUI red-line diff checks, diff budget, and local dep pins.
#    Running these before the heavier Node/clang++ stages lets negative cases fail immediately without burning CPU.
STAGE_DIR="$(mktemp -d)"
trap 'rm -rf "$STAGE_DIR"' EXIT

BUDGET_OUT="$STAGE_DIR/budget.out"
: > "$BUDGET_OUT"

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

  # 4. Diff budget and carrier equivalence, measured by the base ref's own patch-manifest.mjs when it has one (a PR
  # never measures itself with a ruler it changed). Every path falls in exactly one class of one numstat; a carrier
  # switch must render byte-identical on the same pin, merge group or not.
  RULER="$ROOT/engine/scripts/patch-manifest.mjs"
  RULER_DIR="$STAGE_DIR/ruler"
  mkdir -p "$RULER_DIR"
  if git -C "$ROOT" show "${BASE_REF}:engine/scripts/patch-manifest.mjs" > "$RULER_DIR/patch-manifest.mjs" 2>/dev/null; then
    RULER="$RULER_DIR/patch-manifest.mjs"
  fi
  BUDGET_ARGS=(budget --repo "$ROOT" --base "$BASE_REF")
  if [ "$MERGE_GROUP" -eq 1 ]; then
    BUDGET_ARGS+=(--merge-group)
  fi
  if ! node "$RULER" "${BUDGET_ARGS[@]}" > "$BUDGET_OUT"; then
    cat "$BUDGET_OUT"
    exit 1
  fi
fi

# 2b. If ui/deps/invar or ui/deps/pion (fetch-deps.sh's pinned std/) exists locally, verify its git metadata and
# that its HEAD is exactly the full 40-char ui/deps.env INVAR_REV / PION_REV.
for DEP in invar pion; do
  [ -d "$ROOT/ui/deps/$DEP" ] || continue
  KEY="$(printf '%s' "$DEP" | tr '[:lower:]' '[:upper:]')_REV"
  if [ ! -e "$ROOT/ui/deps/$DEP/.git" ]; then
    echo "ERROR: local ui/deps/$DEP exists without git metadata (.git missing); cannot prove $KEY provenance." >&2
    exit 1
  fi
  PIN="$(grep -E "^${KEY}=" "$ROOT/ui/deps.env" | cut -d= -f2 | tr -d '[:space:]')"
  if ! printf '%s\n' "$PIN" | grep -qE '^[0-9a-f]{40}$'; then
    echo "ERROR: ui/deps.env $KEY (${PIN:-missing}) must be a full 40-char commit SHA (required by fetch-deps.sh)." >&2
    exit 1
  fi
  ACTUAL="$(git -C "$ROOT/ui/deps/$DEP" rev-parse HEAD 2>/dev/null || true)"
  if [ "$ACTUAL" != "$PIN" ]; then
    echo "ERROR: local ui/deps/$DEP HEAD (${ACTUAL:-missing}) does not match ui/deps.env $KEY (${PIN}). Update ui/deps/$DEP cleanly to ${PIN} (or run bash ui/scripts/fetch-deps.sh on a clean checkout)." >&2
    exit 1
  fi
  echo "$(printf '%s' "$DEP" | tr '[:lower:]' '[:upper:]')_PIN_CHECK_OK: ${ACTUAL:0:12}" >> "$BUDGET_OUT"
done

# Run independent stages (1: patch-manifest suite, 3: clang++ -Wunsafe-buffer-usage, 4: lints) concurrently.
# Outputs are buffered per stage and replayed in original order so logs stay deterministic and readable.
(
  node --test "$ROOT/engine/scripts/patch-manifest.test.mjs" >/dev/null
  if [ "$BASE_OK" -eq 1 ]; then
    node "$ROOT/engine/scripts/patch-manifest.mjs" check --repo "$ROOT" --base "$BASE_REF"
  else
    node "$ROOT/engine/scripts/patch-manifest.mjs" check --repo "$ROOT"
  fi
) > "$STAGE_DIR/manifest.out" 2> "$STAGE_DIR/manifest.err" &
PID_MANIFEST=$!

(
  # 3. Pure C++20 offline modules & policy headers must stay clean under -Wunsafe-buffer-usage -Werror.
  CXX_BIN="${CXX:-clang++}"
  if command -v "$CXX_BIN" >/dev/null 2>&1 && "$CXX_BIN" --version 2>/dev/null | grep -qi clang; then
    inputs=()
    for src in \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_profile_gate.cc" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_atc_matcher.cc"; do
      if [ -f "$src" ]; then
        inputs+=("$src")
      fi
    done
    source_count="${#inputs[@]}"
    for hdr in \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_win_layout_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_compact_header_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_frame_drag_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_frame_theme_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_inset_corner_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_sidebar_resize_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_sidebar_mode_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_vsync_pump_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_favicon_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_extensions_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_omnibox_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_address_anchor_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_arc_import_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_arc_import_extra_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_arc_import_passwords_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_arc_import_proprietary_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_boost_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_updater_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_webview_drag_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_download_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_split_drag_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_tab_batch_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_tab_tearoff_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_peek_motion_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_peek_motion_policy.cc" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_peek_rail_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_peek_rail_lease.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_essentials_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_pinned_tab_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_site_controls_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_space_theme_policy.h" \
      "$ROOT/engine/overlay/chrome/browser/ui/zan/zan_invar_mount.h"; do
      if [ -f "$hdr" ]; then
        inputs+=("$hdr")
      fi
    done
    # Each header needs a fresh translation unit: an earlier include must not hide a missing one.
    jobs="$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 1)"
    python3 - "$CXX_BIN" "$jobs" "$source_count" "$ROOT/engine/overlay" "${inputs[@]}" <<'PYTHON'
from concurrent.futures import ThreadPoolExecutor
import subprocess
import sys

compiler, jobs, source_count, overlay, *inputs = sys.argv[1:]

def check(item):
    index, path = item
    flags = ["-std=c++20", "-Wunsafe-buffer-usage", "-Werror"]
    if index >= int(source_count):
        flags.extend(["-x", "c++"])
    return subprocess.run([compiler, *flags, "-fsyntax-only", "-I" + overlay, path], stderr=subprocess.PIPE)

failed = False
with ThreadPoolExecutor(max_workers=max(1, min(4, int(jobs)))) as pool:
    # map yields results in input order even when compilers finish out of order.
    for result in pool.map(check, enumerate(inputs)):
        sys.stderr.buffer.write(result.stderr)
        failed |= result.returncode != 0
sys.exit(failed)
PYTHON
    echo "UNSAFE_BUFFER_CHECK_OK"
  fi
) > "$STAGE_DIR/cxx.out" 2> "$STAGE_DIR/cxx.err" &
PID_CXX=$!

(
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
  # 4h. Retired Stage 3C-2 overlay file names are checked by patch-manifest.mjs (step 1).
  # 4i. Pure Pion unit test names must not claim "Real Chromium".
  if git -C "$ROOT" grep -nE '^[[:space:]]*test[[:space:]]+"[^"]*Real Chromium' -- 'ui/packages/**/*_test.pion' >/dev/null 2>&1; then
    echo "ERROR: Pure Pion *_test.pion test name must not claim 'Real Chromium' (keep Mock host vs Real Chromium honest):" >&2
    git -C "$ROOT" grep -nE '^[[:space:]]*test[[:space:]]+"[^"]*Real Chromium' -- 'ui/packages/**/*_test.pion' >&2
    exit 1
  fi
  # 4j. The retired UI framework's old name only where ui/scripts/retired-name-allowlist.json says why.
  python3 "$ROOT/ui/scripts/check_retired_name.py" "$ROOT"
  echo "REDLINE_LINT_GATES_OK"
) > "$STAGE_DIR/lint.out" 2> "$STAGE_DIR/lint.err" &
PID_LINT=$!

RC_MANIFEST=0; wait "$PID_MANIFEST" || RC_MANIFEST=$?
RC_CXX=0; wait "$PID_CXX" || RC_CXX=$?
RC_LINT=0; wait "$PID_LINT" || RC_LINT=$?

cat "$STAGE_DIR/manifest.out"
cat "$STAGE_DIR/manifest.err" >&2
cat "$BUDGET_OUT"
cat "$STAGE_DIR/cxx.out"
cat "$STAGE_DIR/cxx.err" >&2
cat "$STAGE_DIR/lint.out"
cat "$STAGE_DIR/lint.err" >&2

if [ "$RC_MANIFEST" -ne 0 ] || [ "$RC_CXX" -ne 0 ] || [ "$RC_LINT" -ne 0 ]; then
  exit 1
fi
