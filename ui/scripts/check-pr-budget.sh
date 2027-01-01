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
#   bash ui/scripts/check-pr-budget.sh [--require-base] [--merge-group] [--base <ref> | base-ref]
#
# --merge-group: base-ref..HEAD is a merge queue group (merge_group.base_sha..head_sha), possibly several PRs on top
# of each other. Every red line holds for the combined result; the single-domain diff cap is a per-PR rule that each
# PR already passed on its own, so here it is reported and does not fail.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
REQUIRE_BASE=0
MERGE_GROUP=0
BASE_REF=""
set_base_ref() {
  local val="$1"
  if [ -z "$val" ] || [ "${val#-}" != "$val" ]; then
    echo "ERROR: invalid base ref '${val}' (must be non-empty and must not start with '-')" >&2
    exit 1
  fi
  if [ -n "$BASE_REF" ]; then
    echo "ERROR: base ref specified more than once ('${BASE_REF}' and '${val}')" >&2
    exit 1
  fi
  BASE_REF="$val"
}

while [ "$#" -gt 0 ]; do
  case "$1" in
    --require-base)
      REQUIRE_BASE=1
      ;;
    --merge-group)
      MERGE_GROUP=1
      ;;
    --base)
      if [ "$#" -lt 2 ]; then
        echo "ERROR: --base requires a git ref argument" >&2
        exit 1
      fi
      set_base_ref "$2"
      shift
      ;;
    --base=*)
      set_base_ref "${1#--base=}"
      ;;
    -*)
      echo "ERROR: unknown option '$1'" >&2
      exit 1
      ;;
    *)
      set_base_ref "$1"
      ;;
  esac
  shift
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

  # 2a. Stub test ratchet (shrink-only): direct children ui/scripts/*_test.py, *_test.cc.in,
  #     *_test.inc, and chromium_test_stubs.py may never net-grow lines or add new files.
  #     Exemptions:
  #       - ui/scripts/drm_*_test.py (transitional allowlist for in-flight DRM PRs)
  #       - ui/scripts/check_pr_budget_test.py (this gate's own self-test)
  #       - ui/scripts/updater_wire_parity_test.py (cross-language ABI contract test)
  RATCHET_VIOLATIONS="$(
    python3 - "$ROOT" "$BASE_REF" <<'PYTHON'
import re
import subprocess
import sys

root, base_ref = sys.argv[1], sys.argv[2]
pattern = re.compile(r"^ui/scripts/(?:[^/]+_test\.(?:py|cc\.in|inc)|chromium_test_stubs\.py)$")
exempt = re.compile(r"^ui/scripts/(?:drm_[^/]+_test\.py|check_pr_budget_test\.py|updater_wire_parity_test\.py)$")

def run_git_z(*args: str) -> list[str]:
    raw = subprocess.check_output(["git", "-C", root, *args])
    return [tok.decode("utf-8", "surrogateescape") for tok in raw.split(b"\0") if tok]

violations: list[str] = []
added_files = set()
name_status_tokens = run_git_z("diff", "-z", "--name-status", "--no-renames", "--diff-filter=A", base_ref, "--", "ui/scripts")
for idx in range(0, len(name_status_tokens) - 1, 2):
    if name_status_tokens[idx] == "A":
        added_files.add(name_status_tokens[idx + 1])

for rec in run_git_z("diff", "-z", "--numstat", "--no-renames", base_ref, "--", "ui/scripts"):
    parts = rec.split("\t", 2)
    if len(parts) != 3:
        continue
    add_s, del_s, path = parts
    if not pattern.match(path) or exempt.match(path):
        continue
    if path in added_files:
        violations.append(f"  {path}: new stub/script test file is forbidden (extract pure policy header + *_policy_test.cc)")
        continue
    if add_s == "-" or del_s == "-":
        continue
    added, deleted = int(add_s), int(del_s)
    net = added - deleted
    if net > 0:
        violations.append(f"  {path}: net +{net} lines (+{added}/-{deleted}); shrink-only ratchet forbids net growth")

if violations:
    print("\n".join(violations))
PYTHON
  )"
  if [ -n "$RATCHET_VIOLATIONS" ]; then
    echo "ERROR: stub test ratchet violated (ui/scripts/*_test.py, *_test.cc.in, *_test.inc, chromium_test_stubs.py are shrink-only):" >&2
    echo "$RATCHET_VIOLATIONS" >&2
    exit 1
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
      ALLOWED_PR="$(
        FREEZE_REASON="$FREEZE_REASON" ENGINE_FREEZE_PATH="$ROOT/scripts/release/engine-freeze.mjs" node --input-type=module -e '
          import { pathToFileURL } from "node:url";
          const { parseEngineFreeze } = await import(pathToFileURL(process.env.ENGINE_FREEZE_PATH).href);
          const reason = process.env.FREEZE_REASON || "";
          const eventName = process.env.EVENT_NAME || "";
          const allowSet = new Set(parseEngineFreeze(reason).allow);
          const resolvePr = () => {
            const explicit = (process.env.ZAN_PR_NUMBER || "").trim();
            if (/^[0-9]+$/.test(explicit)) return explicit;
            const ghRef = (process.env.GITHUB_REF || "").trim();
            let m = ghRef.match(/^refs\/pull\/([0-9]+)(?:\/|$)/);
            if (m) return m[1];
            m = ghRef.match(/^refs\/heads\/gh-readonly-queue\/.+\/pr-([0-9]+)-/);
            if (m) return m[1];
            const ghRefName = (process.env.GITHUB_REF_NAME || "").trim();
            m = ghRefName.match(/^gh-readonly-queue\/.+\/pr-([0-9]+)-/);
            if (m) return m[1];
            if (eventName !== "pull_request") {
              const ghHeadRef = (process.env.GITHUB_HEAD_REF || "").trim();
              m = ghHeadRef.match(/^gh-readonly-queue\/.+\/pr-([0-9]+)-/);
              if (m) return m[1];
            }
            return "";
          };
          const prNum = resolvePr();
          if (prNum && allowSet.has(prNum)) {
            process.stdout.write(prNum);
          }
        '
      )"
      if [ -n "$ALLOWED_PR" ]; then
        echo "ZAN_ENGINE_FREEZE_ALLOWLIST_OK: PR #${ALLOWED_PR} is explicitly allowed by ZAN_ENGINE_FREEZE (${FREEZE_REASON}) — permitting ${#FREEZE_HITS[@]} ENGINE_INPUTS file(s)" >&2
      else
        echo "ERROR: ZAN_ENGINE_FREEZE is active (${FREEZE_REASON}) — refusing ENGINE_INPUTS changes:" >&2
        printf '  %s\n' "${FREEZE_HITS[@]}" >&2
        echo "Hint: Retry after the release freeze lifts. See docs/release-policy.md for the host cut procedure." >&2
        exit 1
      fi
    fi
  fi

  # 2d. Mixed engine/(overlay|patches) + ui/scripts/real_browser/* harness guard (per-PR only):
  #     Real-browser harness runs against the published host pinned in engine-manifest.json, not
  #     unreleased engine/(overlay|patches) source edits. Mixing both without switching at least one
  #     desktop host artifact (darwin-arm64 / win32-x64 url or sha256) in engine-manifest.json risks
  #     breaking or hiding regressions against the pinned host.
  #     Exemptions: *.md docs, top-level ui/scripts/real_browser/*_test.py, and ui/scripts/real_browser/tests/*.
  #     Skipped under --merge-group because the merge queue can batch independent PRs that already
  #     passed this check individually.
  if [ "$MERGE_GROUP" -eq 0 ]; then
    MIXED_HARNESS_ERR="$(
      python3 - "$ROOT" "$BASE_REF" <<'PYTHON'
import json
import os
import subprocess
import sys

root, base_ref = sys.argv[1], sys.argv[2]
mb = subprocess.run(
    ["git", "-C", root, "merge-base", base_ref, "HEAD"],
    capture_output=True,
    text=True,
)
diff_base = mb.stdout.strip() if mb.returncode == 0 and mb.stdout.strip() else base_ref
raw = subprocess.check_output(
    ["git", "-C", root, "diff", "-z", "--no-renames", "--name-only", diff_base]
)
changed = [tok.decode("utf-8", "surrogateescape") for tok in raw.split(b"\0") if tok]

engine_hits = [
    p for p in changed
    if p.startswith("engine/overlay/") or p.startswith("engine/patches/")
]

def is_real_browser_harness(p: str) -> bool:
    prefix = "ui/scripts/real_browser/"
    if not p.startswith(prefix):
        return False
    if p.endswith(".md"):
        return False
    rel = p[len(prefix):]
    if rel.endswith("_test.py") and "/" not in rel:
        return False
    if rel.startswith("tests/"):
        return False
    return True

harness_hits = [p for p in changed if is_real_browser_harness(p)]

def extract_desktop_artifacts(raw_text: str):
    data = json.loads(raw_text)
    if not isinstance(data, dict):
        return None
    artifacts = data.get("artifacts")
    if not isinstance(artifacts, dict):
        return None
    out = {}
    for plat in ("darwin-arm64", "win32-x64"):
        entry = artifacts.get(plat)
        if not isinstance(entry, dict):
            return None
        url = entry.get("url")
        sha = entry.get("sha256")
        if not isinstance(url, str) or not url.strip() or not isinstance(sha, str) or not sha.strip():
            return None
        out[plat] = (url, sha)
    return out

def manifest_switched_desktop_host() -> tuple[bool, str]:
    if "engine-manifest.json" not in changed:
        return False, "without updating engine-manifest.json"
    base_res = subprocess.run(
        ["git", "-C", root, "show", f"{diff_base}:engine-manifest.json"],
        capture_output=True,
        text=True,
    )
    if base_res.returncode != 0:
        return False, "and base engine-manifest.json could not be read"
    cur_path = os.path.join(root, "engine-manifest.json")
    if not os.path.isfile(cur_path):
        return False, "and engine-manifest.json was removed (no desktop host artifact url/sha256 switch)"
    try:
        with open(cur_path, encoding="utf-8") as f:
            cur_text = f.read()
        base_arts = extract_desktop_artifacts(base_res.stdout)
        cur_arts = extract_desktop_artifacts(cur_text)
    except (OSError, json.JSONDecodeError):
        return False, "and engine-manifest.json is not valid JSON"
    if base_arts is None or cur_arts is None:
        return False, "and engine-manifest.json is missing valid darwin-arm64/win32-x64 url/sha256 entries"
    if all(base_arts[plat] == cur_arts[plat] for plat in ("darwin-arm64", "win32-x64")):
        return (
            False,
            "and engine-manifest.json did not switch any desktop host artifact url/sha256 (darwin-arm64/win32-x64 unchanged)",
        )
    return True, ""

if engine_hits and harness_hits:
    switched, reason = manifest_switched_desktop_host()
    if not switched:
        print(
            "ERROR: PR mixes engine/(overlay|patches) changes with ui/scripts/real_browser/* "
            f"harness changes {reason}:"
        )
        print("  engine:")
        for p in engine_hits:
            print(f"    {p}")
        print("  real_browser:")
        for p in harness_hits:
            print(f"    {p}")
        print(
            "Hint: Split the engine/(overlay|patches) and ui/scripts/real_browser/* harness "
            "changes into separate PRs, or land them together with the host-cut prepare PR "
            "that switches darwin-arm64/win32-x64 artifact url/sha256 in engine-manifest.json."
        )
PYTHON
    )"
    if [ -n "$MIXED_HARNESS_ERR" ]; then
      printf '%s\n' "$MIXED_HARNESS_ERR" >&2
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
    for extra in zan_profile_gate.cc zan_peek_motion_policy.cc zan_invar_mount.h; do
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
  # 4a. Widevine DRM boundary (PDR-009): implemented in ui/scripts/check_drm_boundary.py.
  python3 "$ROOT/ui/scripts/check_drm_boundary.py" "$ROOT"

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
  # 4m. Bidirectional file coverage between engine/overlay/chrome/browser/ui/zan/ and its BUILD.gn.
  python3 "$ROOT/ui/scripts/check_zan_build_gn.py" "$ROOT"
  # 4n. Report remaining LEGACY-HOST markers (informational per AGENTS.md rule 3 so host-cut release prep PRs can
  #     retire them without blocking future temporary markers) and block already-retired legacy-host fallback helpers.
  if git -C "$ROOT" grep -nE '^[[:space:]]*(pub[[:space:]]+)?fn[[:space:]]+arc_legacy_folder_name[[:space:]]*\(' -- 'ui/*.pion' >/dev/null 2>&1; then
    echo "ERROR: retired legacy-host fallback helper 'arc_legacy_folder_name' re-introduced under ui/:" >&2
    git -C "$ROOT" grep -nE '^[[:space:]]*(pub[[:space:]]+)?fn[[:space:]]+arc_legacy_folder_name[[:space:]]*\(' -- 'ui/*.pion' >&2
    exit 1
  fi
  # 4o. Zero unapproved English-to-Chinese translation conflicts in ui/packages/**/*.pion.
  python3 "$ROOT/ui/scripts/check_i18n_glossary.py" --root "$ROOT"
  # 4p. Engine module line ratchets (zan_invar_sidebar*, zan_sync_*) and zan_invar_abi.h uint32_t capability bit cap.
  python3 "$ROOT/ui/scripts/check_engine_ratchet.py" --root "$ROOT"
  LEGACY_HOST_HITS="$(git -C "$ROOT" grep -n 'LEGACY-HOST:' -- . ':!ui/scripts/check-pr-budget.sh' ':!ui/scripts/check_pr_budget_test.py' || true)"
  if [ -n "$LEGACY_HOST_HITS" ]; then
    LEGACY_HOST_COUNT="$(printf '%s\n' "$LEGACY_HOST_HITS" | wc -l | tr -d '[:space:]')"
    echo "LEGACY_HOST_MARKERS=${LEGACY_HOST_COUNT}"
    printf '%s\n' "$LEGACY_HOST_HITS" | sed 's/^/  /'
  else
    echo "LEGACY_HOST_MARKERS=0"
  fi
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
