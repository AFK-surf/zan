#!/usr/bin/env bash
# Mechanical red-line & PR-budget verifier (runs locally and unconditionally on every PR in CI):
#   1. Checks the declared upstream patch surface (engine/patches/manifest.json via
#      engine/scripts/patch-manifest.mjs): nothing may write an upstream Chromium path the manifest does
#      not declare (patches, overlay overwrites/deletions, retired names). The file count is a trend, not a cap.
#   2. Blocks ANY new or modified React/WebUI code in `shell/`, new `*.tsx`/`*.jsx`, or new JS added
#      to `zan_shell_data_source.cc` (pure deletions are allowed for Stage 3C cleanup).
#   3. Checks pure C++20 offline modules compile cleanly under `-Wunsafe-buffer-usage -Werror`
#      when clang++ is available.
#   4. Enforces the 1,200-line non-test cap (patch-manifest.mjs budget, run from the base ref's copy).
#      Lines of declared `.patch` files count as the diff they render on pinned Chromium; a change of carrier
#      (apply.kind) must render byte-identical on the same pin and target set, whatever its size.
#   5. When ZAN_ENGINE_FREEZE is non-empty (on non-push events with a base ref), blocks any change to
#      ENGINE_INPUTS (SSOT from engine/scripts/engine-build-id.mjs).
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

  # 2c. Engine freeze gate during release cut windows: when ZAN_ENGINE_FREEZE is non-empty (repo var),
  #     block any PR or merge-group batch touching ENGINE_INPUTS (from engine/scripts/engine-build-id.mjs)
  #     on non-push events. After the release PR merges, prepare --dispatch-dry-run clears its matching freeze.
  FREEZE_REASON="$(printf '%s' "${ZAN_ENGINE_FREEZE:-}" | sed 's/^[[:space:]]*//;s/[[:space:]]*$//')"
  if [ -n "$FREEZE_REASON" ] && [ "${EVENT_NAME:-}" != "push" ]; then
    FREEZE_PATHS_FILE="$STAGE_DIR/freeze-paths.z"
    ENGINE_BUILD_ID_PATH="$ROOT/engine/scripts/engine-build-id.mjs" node --input-type=module -e '
      import { pathToFileURL } from "node:url";
      const { ENGINE_INPUTS } = await import(pathToFileURL(process.env.ENGINE_BUILD_ID_PATH).href);
      for (const p of ENGINE_INPUTS) process.stdout.write(p + "\0");
    ' > "$FREEZE_PATHS_FILE"
    FREEZE_PATHS=()
    while IFS= read -r -d '' p; do
      FREEZE_PATHS+=("$p")
    done < "$FREEZE_PATHS_FILE"
    if [ "${#FREEZE_PATHS[@]}" -eq 0 ]; then
      echo "ERROR: failed to load ENGINE_INPUTS from engine/scripts/engine-build-id.mjs" >&2
      exit 1
    fi
    FREEZE_HITS_FILE="$STAGE_DIR/freeze-hits.z"
    git -C "$ROOT" diff -z --no-renames --name-only "${BASE_REF}" HEAD -- "${FREEZE_PATHS[@]}" > "$FREEZE_HITS_FILE"
    FREEZE_HITS=()
    while IFS= read -r -d '' changed_path; do
      FREEZE_HITS+=("$changed_path")
    done < "$FREEZE_HITS_FILE"
    if [ "${#FREEZE_HITS[@]}" -gt 0 ]; then
      echo "ERROR: ZAN_ENGINE_FREEZE is active (${FREEZE_REASON}) — refusing ENGINE_INPUTS changes:" >&2
      printf '  %s\n' "${FREEZE_HITS[@]}" >&2
      echo "Hint: Retry after the release freeze lifts. See docs/release-policy.md for the host cut procedure." >&2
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
    # Every zan_*_policy.h is discovered by glob, so a new policy header can never be left unchecked;
    # only the few pure modules outside that naming pattern are listed. A listed file that disappears fails loud.
    ZAN_DIR="$ROOT/engine/overlay/chrome/browser/ui/zan"
    inputs=("$ZAN_DIR"/zan_*_policy.h)
    for extra in zan_profile_gate.cc zan_peek_motion_policy.cc zan_peek_rail_lease.h zan_invar_mount.h; do
      if [ ! -f "$ZAN_DIR/$extra" ]; then
        echo "ERROR: unsafe-buffer check input $ZAN_DIR/$extra is missing; update check-pr-budget.sh." >&2
        exit 1
      fi
      inputs+=("$ZAN_DIR/$extra")
    done
    # Each header needs a fresh translation unit: an earlier include must not hide a missing one.
    jobs="$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 1)"
    python3 - "$CXX_BIN" "$jobs" "$ROOT/engine/overlay" "$ROOT/ui/scripts" "${inputs[@]}" <<'PYTHON'
from concurrent.futures import ThreadPoolExecutor
import os
import subprocess
import sys

compiler, jobs, overlay, scripts_dir, *inputs = sys.argv[1:]
cas_syntax_check = None
if (os.environ.get("ZAN_CPP_CAS_DIR") or os.environ.get("ZAN_CPP_PCH_DIR")) and os.path.isfile(os.path.join(scripts_dir, "cpp_host_harness.py")):
    sys.path.insert(0, scripts_dir)
    from cpp_host_harness import cas_syntax_check

def run_stderr(cmd):
    proc = subprocess.run(cmd, stderr=subprocess.PIPE)
    return proc.returncode, proc.stderr.decode("utf-8", "replace")

def check(path):
    flags = ["-std=c++20", "-Wunsafe-buffer-usage", "-Werror"]
    if path.endswith(".h"):
        flags.extend(["-x", "c++"])
    cmd = [compiler, *flags, "-fsyntax-only", "-I" + overlay, path]
    if cas_syntax_check is not None:
        rc, err, _ = cas_syntax_check(cmd, run=run_stderr)
        return rc, err
    return run_stderr(cmd)

failed = False
with ThreadPoolExecutor(max_workers=max(1, min(4, int(jobs)))) as pool:
    # map yields results in input order even when compilers finish out of order.
    for rc, err in pool.map(check, inputs):
        if err:
            sys.stderr.write(err)
        failed |= rc != 0
sys.exit(failed)
PYTHON
    echo "UNSAFE_BUFFER_CHECK_OK"
  fi
) > "$STAGE_DIR/cxx.out" 2> "$STAGE_DIR/cxx.err" &
PID_CXX=$!

(
  # 4. Mechanically enforced product, security, and doc-hygiene invariants (replacing prose rules).
  # 4a. Widevine DRM boundary (PDR-009): allow only a single `enable_widevine = true` in engine/gn/common.gn
  #     for Chromium Component Updater dynamic L3 CDM; forbid bundled CDMs, VMP host verification
  #     (`enable_cdm_host_verification` / `enable_widevine_cdm_host_verification`), `is_chrome_branded`,
  #     custom downloaders/URLs, CDM binaries, and any widevine reference outside engine/gn/common.gn.
  python3 - "$ROOT" <<'PYTHON'
import pathlib
import re
import subprocess
import sys

root = pathlib.Path(sys.argv[1])

def git_ls_files(*paths):
    cmd = ["git", "-C", str(root), "-c", "core.quotePath=false", "ls-files", "-z"]
    if paths:
        cmd.extend(["--", *paths])
    out = subprocess.check_output(cmd)
    return [p.decode("utf-8", "surrogateescape") for p in out.split(b"\0") if p]

# 1. Tracked closed-source CDM or binary artifacts anywhere in repo.
bad_bins = [
    p for p in git_ls_files()
    if re.search(r"(widevinecdm|\.(dll|dylib|so)$|widevine[^/]*\.crx$)", p, re.I)
]
if bad_bins:
    sys.stderr.write("ERROR: rule 4a: closed-source CDM or binary artifact tracked in repository:\n")
    for p in bad_bins:
        sys.stderr.write(f"  {p}\n")
    sys.exit(1)

EXEMPT = {"ui/scripts/check-pr-budget.sh", "ui/scripts/check_pr_budget_test.py"}
HASH_COMMENT_EXTS = {".gn", ".gni", ".py", ".sh", ".yml", ".yaml", ".toml"}
RESTRICTED_ASSIGN_RE = re.compile(
    r"\b(bundle_widevine_cdm|enable_widevine_cdm_host_verification|enable_cdm_host_verification|is_chrome_branded|is_chrome_for_testing_branded)\s*=(?!=)\s*([^\n;]*)",
    re.I,
)
CONT_OP_RE = re.compile(r"^\s*(?:\|\||&&|==|!=|\?|\+|-|\*|/)")
CUSTOM_URL_RE = re.compile(r"https?://[^\s]*widevine|widevine[^\s]*https?://", re.I)
WIDEVINE_RE = re.compile(r"enable_widevine|widevine", re.I)
ALLOW_GN_LINE_RE = re.compile(r"^\s*enable_widevine\s*=\s*true\s*$")

def strip_comments(rel, text):
    ext = pathlib.PurePosixPath(rel).suffix.lower()
    if ext in HASH_COMMENT_EXTS:
        return "\n".join(re.sub(r"#.*", "", ln) for ln in text.splitlines())
    if ext == ".patch":
        out = []
        for ln in text.splitlines():
            if ln.startswith("+") and not ln.startswith("+++"):
                body = ln[1:]
                body = re.sub(r"(?:#|//).*", "", body)
                out.append(body)
        return "\n".join(out)
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
    return "\n".join(re.sub(r"//.*", "", ln) for ln in text.splitlines())

errors = []
for rel in git_ls_files("engine/", "scripts/", "ui/"):
    if rel in EXEMPT:
        continue
    full = root / rel
    if not full.is_file():
        continue
    text = full.read_text(encoding="utf-8", errors="replace")

    if CUSTOM_URL_RE.search(text):
        errors.append(f"ERROR: rule 4a: forbidden custom Widevine CDM URL detected in {rel}")

    if rel != "engine/gn/common.gn" and WIDEVINE_RE.search(text):
        errors.append(f"ERROR: rule 4a: Widevine reference outside engine/gn/common.gn is forbidden (PDR-009): {rel}")

    stripped = strip_comments(rel, text)
    seen_keys = {}
    for m in RESTRICTED_ASSIGN_RE.finditer(stripped):
        key = m.group(1)
        key_l = key.lower()
        rhs = m.group(2).strip()
        tail = stripped[m.end():].lstrip("\r\n")
        seen_keys[key_l] = seen_keys.get(key_l, 0) + 1
        if rhs != "false" or CONT_OP_RE.match(tail):
            errors.append(
                f"ERROR: rule 4a: forbidden GN assignment '{key} = {rhs or '<empty>'}' in {rel} (only literal 'false' is allowed)"
            )
    for key_l, cnt in seen_keys.items():
        if cnt > 1:
            errors.append(f"ERROR: rule 4a: duplicate assignment to '{key_l}' in {rel} ({cnt} occurrences)")

    if rel == "engine/gn/common.gn":
        enable_count = 0
        for idx, raw_ln in enumerate(text.splitlines(), 1):
            code = re.sub(r"#.*", "", raw_ln)
            if re.search(r"widevine", code, re.I):
                if ALLOW_GN_LINE_RE.match(code):
                    enable_count += 1
                else:
                    errors.append(
                        f"ERROR: rule 4a: engine/gn/common.gn may only set 'enable_widevine = true' (line {idx}: {raw_ln.strip()})"
                    )
        if enable_count > 1:
            errors.append(
                f"ERROR: rule 4a: duplicate 'enable_widevine = true' in engine/gn/common.gn ({enable_count} occurrences)"
            )

if errors:
    sys.stderr.write("\n".join(errors) + "\n")
    sys.exit(1)
PYTHON

  # 4b. Zero secrets or internal PII in tracked files.
  if git -C "$ROOT" grep -nE '(@cue\.surf|ghp_[A-Za-z0-9]{20,}|github_pat_[A-Za-z0-9_]{20,}|AKIA[0-9A-Z]{16}|BEGIN (RSA|EC|OPENSSH) PRIVATE KEY)' -- . ':!ui/scripts/check-pr-budget.sh' >/dev/null 2>&1; then
    echo "ERROR: secret or internal PII pattern detected in tracked files:" >&2
    git -C "$ROOT" grep -nE '(@cue\.surf|ghp_[A-Za-z0-9]{20,}|github_pat_[A-Za-z0-9_]{20,}|AKIA[0-9A-Z]{16}|BEGIN (RSA|EC|OPENSSH) PRIVATE KEY)' -- . ':!ui/scripts/check-pr-budget.sh' >&2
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

  # 4f. Win32 SDK header ordering & <windows.h> min/max macro guard under engine/overlay/:
  #     - Any C/C++/ObjC++ file including a <windows.h>-dependent Win32 SDK header must include <windows.h> first.
  #     - Headers including <windows.h> must define NOMINMAX before it and avoid bare std::min(/std::max(.
  #     - Added/modified lines in .h/.hpp (and non-NOMINMAX .cc/.cpp) must not introduce bare std::min(/std::max(.
  if [ "$BASE_OK" -eq 1 ]; then
    python3 "$ROOT/ui/scripts/check_win_sdk_headers.py" --base "$BASE_REF" "$ROOT"
  else
    python3 "$ROOT/ui/scripts/check_win_sdk_headers.py" "$ROOT"
  fi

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
  # 4k. Filtering contrast_faults() in ui/packages/**/*_test.pion requires // INFRA-WORKAROUND(invar):
  python3 "$ROOT/ui/scripts/check_contrast_workarounds.py" "$ROOT"
  # 4l. Disallow raw macOS ui::platform() == 0/1 or match ui::platform() in production Pion UI.
  python3 "$ROOT/ui/scripts/check_macos_platform.py" "$ROOT"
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
