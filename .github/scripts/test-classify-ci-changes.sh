#!/usr/bin/env bash
# Unit tests for .github/scripts/classify-ci-changes.sh and .github/workflows/ci.yml gating.
set -euo pipefail

HERE="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
ROOT="$(CDPATH= cd -- "${HERE}/../.." && pwd)"
SCRIPT="${HERE}/classify-ci-changes.sh"
CI_YML="${ROOT}/.github/workflows/ci.yml"

WORK="$(mktemp -d "${TMPDIR:-/tmp}/test-classify-ci-changes.XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT

REPO="${WORK}/repo"
mkdir -p "${REPO}"
git -C "${REPO}" init -q
git -C "${REPO}" config user.name "Test"
git -C "${REPO}" config user.email "test@example.com"
printf 'init\n' > "${REPO}/README.md"
git -C "${REPO}" add README.md
git -C "${REPO}" commit -q -m "base"
BASE_SHA="$(git -C "${REPO}" rev-parse HEAD)"

PASS_COUNT=0
fail() {
  echo "test-classify-ci-changes: FAIL: $*" >&2
  exit 1
}

commit_paths() {
  git -C "${REPO}" checkout -q -f "${BASE_SHA}"
  git -C "${REPO}" clean -fdq
  for rel in "$@"; do
    mkdir -p "${REPO}/$(dirname -- "${rel}")"
    printf 'change %s\n' "${rel}" > "${REPO}/${rel}"
    git -C "${REPO}" add "${rel}"
  done
  git -C "${REPO}" commit -q -m "change $*"
  git -C "${REPO}" rev-parse HEAD
}

assert_case() {
  local name="$1"
  local event="$2"
  local pr_base="$3"
  local push_before="$4"
  local head_sha="$5"
  local want_updater="$6"
  local want_installer="$7"
  local want_ui_mac="$8"
  local want_ui_win="$9"
  local want_browser="${10}"

  local out_file="${WORK}/out.txt"
  : > "${out_file}"
  EVENT_NAME="${event}" \
  PR_BASE_SHA="${pr_base}" \
  PUSH_BEFORE_SHA="${push_before}" \
  HEAD_SHA="${head_sha}" \
  REPO_DIR="${REPO}" \
  GITHUB_OUTPUT="${out_file}" \
    bash "${SCRIPT}" 2>/dev/null

  local got
  got="$(cat "${out_file}")"
  local want
  want="$(printf 'updater=%s\ninstaller=%s\nui_mac=%s\nui_win=%s\nbrowser=%s' \
    "${want_updater}" "${want_installer}" "${want_ui_mac}" "${want_ui_win}" "${want_browser}")"
  if [[ "${got}" != "${want}" ]]; then
    fail "${name}: got:
${got}
want:
${want}"
  fi
  PASS_COUNT=$((PASS_COUNT + 1))
}

# 1. Docs-only PR
HEAD="$(commit_paths docs/architecture.md)"
assert_case "pr-docs-only" pull_request "${BASE_SHA}" "" "${HEAD}" false false false false false

# 2. Pure *_win.cc PR -> native-ui-win only, NOT native-ui (macos-15)
HEAD="$(commit_paths engine/overlay/chrome/browser/ui/zan/zan_invar_view_win.cc)"
assert_case "pr-win-cc-only" pull_request "${BASE_SHA}" "" "${HEAD}" true false false true false

# 3. Pure *_win.h PR -> native-ui-win only, NOT native-ui (macos-15)
HEAD="$(commit_paths engine/overlay/chrome/browser/ui/zan/zan_window_group_win.h)"
assert_case "pr-win-h-only" pull_request "${BASE_SHA}" "" "${HEAD}" true false false true false

# 4. Pure Windows installer / updater / packaging PRs -> never wake macos-15
HEAD="$(commit_paths installer/ui/src/main.pion)"
assert_case "pr-installer-only" pull_request "${BASE_SHA}" "" "${HEAD}" true true false false false

HEAD="$(commit_paths updater/internal/platform/apply_windows.go)"
assert_case "pr-apply-windows-only" pull_request "${BASE_SHA}" "" "${HEAD}" true true false false false

HEAD="$(commit_paths scripts/release/package-win-sfx.mjs)"
assert_case "pr-package-win-sfx-only" pull_request "${BASE_SHA}" "" "${HEAD}" true true false false false

HEAD="$(commit_paths scripts/release/package-win.mjs)"
assert_case "pr-package-win-only" pull_request "${BASE_SHA}" "" "${HEAD}" true false false false false

HEAD="$(commit_paths .github/scripts/ensure-win-unzip.sh)"
assert_case "pr-ensure-win-unzip" pull_request "${BASE_SHA}" "" "${HEAD}" true true false true false

# 5. Cross-platform overlay sources (including non-prefixed files like zan_session_placement.cc & zan_crash_recovery.cc) -> triggers both ui_mac and ui_win
HEAD="$(commit_paths engine/overlay/chrome/browser/ui/zan/zan_shell_view.cc)"
assert_case "pr-cross-platform-shell-view" pull_request "${BASE_SHA}" "" "${HEAD}" true false true true false

HEAD="$(commit_paths engine/overlay/chrome/browser/ui/zan/zan_session_placement.cc)"
assert_case "push-main-session-placement" push "" "${BASE_SHA}" "${HEAD}" true false true true false

HEAD="$(commit_paths engine/overlay/chrome/browser/ui/zan/zan_crash_recovery.cc)"
assert_case "push-main-crash-recovery" push "" "${BASE_SHA}" "${HEAD}" true false true true false

# 5b. Moving/renaming a native file to docs/ must still classify the deleted source path (--no-renames)
git -C "${REPO}" checkout -q -f "${BASE_SHA}"
git -C "${REPO}" clean -fdq
mkdir -p "${REPO}/ui/packages/zan_shell/src" "${REPO}/docs"
printf 'pub fn panel() -> Int { 42 }\n' > "${REPO}/ui/packages/zan_shell/src/movable.pion"
git -C "${REPO}" add ui/packages/zan_shell/src/movable.pion
git -C "${REPO}" commit -q -m "add native source before rename"
PRE_RENAME_SHA="$(git -C "${REPO}" rev-parse HEAD)"
git -C "${REPO}" mv ui/packages/zan_shell/src/movable.pion docs/moved.txt
git -C "${REPO}" commit -q -m "move native source to docs"
POST_RENAME_SHA="$(git -C "${REPO}" rev-parse HEAD)"
assert_case "pr-rename-native-to-docs" pull_request "${PRE_RENAME_SHA}" "" "${POST_RENAME_SHA}" false false true true true
assert_case "push-main-rename-native-to-docs" push "" "${PRE_RENAME_SHA}" "${POST_RENAME_SHA}" false false true true true

# 6. Mixed *_win.cc + cross-platform zan_shell_view.cc -> MUST still trigger ui_mac
HEAD="$(commit_paths engine/overlay/chrome/browser/ui/zan/zan_invar_view_win.cc engine/overlay/chrome/browser/ui/zan/zan_shell_view.cc)"
assert_case "pr-mixed-win-and-cross-platform" pull_request "${BASE_SHA}" "" "${HEAD}" true false true true false

# 7. ui/** changes -> triggers both ui_mac and ui_win (and browser for zan_shell)
HEAD="$(commit_paths ui/packages/zan_shell/src/sidebar.pion)"
assert_case "pr-ui-zan-shell" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true true

HEAD="$(commit_paths ui/scripts/win_embed_smoke.c)"
assert_case "pr-ui-scripts" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true false

# 8. engine-manifest.json -> triggers ui_mac, ui_win, browser
HEAD="$(commit_paths engine-manifest.json)"
assert_case "pr-engine-manifest" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true true

# 9. push: main WITH valid before SHA classifies real diff
HEAD="$(commit_paths docs/release-notes.md)"
assert_case "push-main-docs-only" push "" "${BASE_SHA}" "${HEAD}" false false false false false

HEAD="$(commit_paths engine/overlay/chrome/browser/ui/zan/zan_invar_view_win.cc)"
assert_case "push-main-win-cc-only" push "" "${BASE_SHA}" "${HEAD}" true false false true false

HEAD="$(commit_paths ui/deps.env)"
assert_case "push-main-ui-deps" push "" "${BASE_SHA}" "${HEAD}" false true true true false

# 10. push: main WITHOUT reachable before SHA falls back to all true
HEAD="$(commit_paths docs/only.md)"
assert_case "push-main-empty-before" push "" "" "${HEAD}" true true true true true
assert_case "push-main-zero-before" push "" "0000000000000000000000000000000000000000" "${HEAD}" true true true true true
assert_case "push-main-unreachable-before" push "" "deadbeefdeadbeefdeadbeefdeadbeefdeadbeef" "${HEAD}" true true true true true

# 11. Other event types fall back to all true
assert_case "other-event-fallback" workflow_dispatch "" "" "${HEAD}" true true true true true

# 12. Verify ci.yml draft vs ready gating & ready_for_review trigger
python3 - "${CI_YML}" <<'PY'
import re, sys

text = open(sys.argv[1], encoding="utf-8").read()

# Check on.pull_request.types includes opened, synchronize, reopened, ready_for_review
m_pr = re.search(r"(?m)^  pull_request:\n(?P<body>(?:    .*\n)+)", text)
if not m_pr:
    sys.exit("ci.yml missing on.pull_request block")
m_types = re.search(r"(?m)^    types:\s*\[([^\]]+)\]", m_pr.group("body"))
if not m_types:
    sys.exit("ci.yml on.pull_request missing types: [...]")
types = {t.strip() for t in m_types.group(1).split(",") if t.strip()}
required_types = {"opened", "synchronize", "reopened", "ready_for_review"}
if not required_types.issubset(types):
    sys.exit(f"ci.yml on.pull_request.types missing {required_types - types}")

# Check native-ui if expression for draft vs ready and push: main
m_mac = re.search(r"(?m)^  native-ui:\n(?P<body>(?:(?:    .*|)\n)+?)(?=^  [a-zA-Z0-9_-]+:|\Z)", text)
if not m_mac:
    sys.exit("ci.yml missing native-ui job")
m_if = re.search(r"(?m)^    if:\s*(.+)$", m_mac.group("body"))
if not m_if:
    sys.exit("ci.yml native-ui missing if: expression")
expr = m_if.group(1).strip()

def eval_gh_if(expr_str, ui_mac, event_name, draft):
    py = expr_str
    py = py.replace("needs.changes.outputs.ui_mac == 'true'", str(ui_mac))
    py = py.replace("github.event_name != 'pull_request'", str(event_name != "pull_request"))
    py = py.replace("github.event.pull_request.draft == false", str(draft is False))
    py = py.replace("&&", " and ").replace("||", " or ")
    if any(tok in py for tok in ("needs.", "github.")):
        sys.exit(f"unexpected unparsed token in native-ui if: {expr_str!r}")
    return bool(eval(py, {"__builtins__": {}}, {}))

cases = [
    ("draft PR with ui_mac=true skips macOS", True, "pull_request", True, False),
    ("ready PR with ui_mac=true runs macOS", True, "pull_request", False, True),
    ("ready PR with ui_mac=false skips macOS", False, "pull_request", False, False),
    ("push main with ui_mac=true runs macOS", True, "push", None, True),
    ("push main with ui_mac=false skips macOS", False, "push", None, False),
]
for label, ui_mac, ev, draft, want in cases:
    got = eval_gh_if(expr, ui_mac, ev, draft)
    if got != want:
        sys.exit(f"native-ui if check failed ({label}): got={got}, want={want}, expr={expr!r}")

# Check native-ui-win uses ui_win
m_win = re.search(r"(?m)^  native-ui-win:\n(?P<body>(?:(?:    .*|)\n)+?)(?=^  [a-zA-Z0-9_-]+:|\Z)", text)
if not m_win or "if: needs.changes.outputs.ui_win == 'true'" not in m_win.group("body"):
    sys.exit("ci.yml native-ui-win must gate on needs.changes.outputs.ui_win == 'true'")
PY
PASS_COUNT=$((PASS_COUNT + 1))

echo "test-classify-ci-changes: PASS (${PASS_COUNT} checks)"
