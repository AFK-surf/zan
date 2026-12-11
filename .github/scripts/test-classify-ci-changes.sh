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
# leak_long is answered by the classified repository's own ui/scripts/verify-native-ui.sh, so the fixture carries it.
mkdir -p "${REPO}/ui/scripts"
cp "${ROOT}/ui/scripts/verify-native-ui.sh" "${REPO}/ui/scripts/verify-native-ui.sh"
git -C "${REPO}" add README.md ui/scripts/verify-native-ui.sh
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
    # appended, so a file of the base commit changed here keeps what it had (verify-native-ui.sh still answers)
    printf 'change %s\n' "${rel}" >> "${REPO}/${rel}"
    git -C "${REPO}" add -- "${rel}"
  done
  git -C "${REPO}" commit -q -m "change fixture"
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
  local want_ui="$8"
  local want_browser="$9"
  local want_leak_long="${10:-false}"

  local out_file="${WORK}/out.txt"
  : > "${out_file}"
  EVENT_NAME="${event}" \
  PR_BASE_SHA="${pr_base}" \
  PUSH_BEFORE_SHA="${push_before}" \
  HEAD_SHA="${head_sha}" \
  REPO_DIR="${REPO}" \
  GITHUB_OUTPUT="${out_file}" \
    bash "${SCRIPT}" 2>/dev/null

  local got want
  got="$(cat "${out_file}")"
  want="$(printf 'updater=%s\ninstaller=%s\nui=%s\nbrowser=%s\nleak_long=%s' \
    "${want_updater}" "${want_installer}" "${want_ui}" "${want_browser}" "${want_leak_long}")"
  if [[ "${got}" != "${want}" ]]; then
    fail "${name}: got:
${got}
want:
${want}"
  fi
  PASS_COUNT=$((PASS_COUNT + 1))
}

# 1. Docs / site / unrelated metadata -> all false
HEAD="$(commit_paths docs/architecture.md site/index.html scripts/site/build.mjs CHANGELOG.md LICENSE .gitignore .github/workflows/pages.yml .github/workflows/pr-redlines.yml)"
assert_case "pr-docs-and-site-only" pull_request "${BASE_SHA}" "" "${HEAD}" false false false false
assert_case "push-main-docs-and-site-only" push "" "${BASE_SHA}" "${HEAD}" false false false false

# 2. updater / installer -> updater + installer only (must NOT occupy macos-15 ui)
HEAD="$(commit_paths updater/cmd/zan-updater/main.go)"
assert_case "pr-updater-no-ui" pull_request "${BASE_SHA}" "" "${HEAD}" true true false false
assert_case "push-main-updater-no-ui" push "" "${BASE_SHA}" "${HEAD}" true true false false

HEAD="$(commit_paths updater/internal/client/client.go)"
assert_case "push-main-updater-client-no-ui" push "" "${BASE_SHA}" "${HEAD}" true true false false

HEAD="$(commit_paths updater/internal/winres/winres.go)"
assert_case "push-main-winres" push "" "${BASE_SHA}" "${HEAD}" true true false false

HEAD="$(commit_paths installer/ui/src/main.pion)"
assert_case "pr-installer-no-ui" pull_request "${BASE_SHA}" "" "${HEAD}" true true false false

# 2b. scripts/release/native-host-check.mjs -> updater + ui + browser; other scripts/release/* -> updater + installer
HEAD="$(commit_paths scripts/release/native-host-check.mjs)"
assert_case "pr-release-native-host-check" pull_request "${BASE_SHA}" "" "${HEAD}" true false true true
assert_case "push-main-release-native-host-check" push "" "${BASE_SHA}" "${HEAD}" true false true true

HEAD="$(commit_paths scripts/release/win-go-build.mjs)"
assert_case "push-main-win-go-build" push "" "${BASE_SHA}" "${HEAD}" true true false false

HEAD="$(commit_paths scripts/release/zan.ico)"
assert_case "push-main-zan-ico" push "" "${BASE_SHA}" "${HEAD}" true true false false

# 3. ui/deps.env and installer/deps.env -> installer + ui + browser
HEAD="$(commit_paths ui/deps.env)"
assert_case "pr-ui-deps-env" pull_request "${BASE_SHA}" "" "${HEAD}" false true true true true
assert_case "push-main-ui-deps-env" push "" "${BASE_SHA}" "${HEAD}" false true true true true

HEAD="$(commit_paths installer/deps.env)"
assert_case "pr-installer-deps-env" pull_request "${BASE_SHA}" "" "${HEAD}" false true true true
assert_case "push-main-installer-deps-env" push "" "${BASE_SHA}" "${HEAD}" false true true true

# 4. ui/* -> ui + browser (all packages & scripts, including non-ASCII UTF-8 and newline paths);
#    verify-native-ui.sh -> updater too (it answers leak_long, which the checks of section 11 run by updater hold)
HEAD="$(commit_paths ui/packages/zan_shell/src/sidebar.pion)"
assert_case "pr-ui-zan-shell" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true

HEAD="$(commit_paths ui/packages/frame_log/desktop_mac.mm)"
assert_case "pr-ui-frame-log" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true true

HEAD="$(commit_paths ui/packages/proto/ui_contracts.pion)"
assert_case "pr-ui-proto" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true

HEAD="$(commit_paths ui/scripts/verify-native-ui.sh)"
assert_case "pr-ui-verify-script" pull_request "${BASE_SHA}" "" "${HEAD}" true false true true true

HEAD="$(commit_paths "ui/packages/zan_shell/src/侧栏.pion")"
assert_case "pr-ui-non-ascii-path" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true
assert_case "push-main-ui-non-ascii-path" push "" "${BASE_SHA}" "${HEAD}" false false true true

NL_PATH=$'ui/packages/zan_shell/src/line1\nline2.pion'
HEAD="$(commit_paths "${NL_PATH}")"
assert_case "pr-ui-newline-path" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true
assert_case "push-main-ui-newline-path" push "" "${BASE_SHA}" "${HEAD}" false false true true

# 5. engine/* & engine-manifest.json -> updater + ui + browser
HEAD="$(commit_paths engine/overlay/chrome/browser/ui/zan/zan_invar_abi.h)"
assert_case "pr-engine-invar-abi" pull_request "${BASE_SHA}" "" "${HEAD}" true false true true true
assert_case "push-main-engine-invar-abi" push "" "${BASE_SHA}" "${HEAD}" true false true true true

HEAD="$(commit_paths engine/overlay/chrome/browser/ui/zan/zan_session_placement.cc)"
assert_case "pr-engine-session-placement" pull_request "${BASE_SHA}" "" "${HEAD}" true false true true

HEAD="$(commit_paths engine/overlay/chrome/browser/ui/zan/zan_crash_recovery.cc)"
assert_case "push-main-engine-crash-recovery" push "" "${BASE_SHA}" "${HEAD}" true false true true

HEAD="$(commit_paths engine/scripts/sync-engine.mjs)"
assert_case "pr-engine-sync-engine" pull_request "${BASE_SHA}" "" "${HEAD}" true false true true
assert_case "push-main-engine-sync-engine" push "" "${BASE_SHA}" "${HEAD}" true false true true

HEAD="$(commit_paths engine-manifest.json)"
assert_case "pr-engine-manifest" pull_request "${BASE_SHA}" "" "${HEAD}" true false true true

HEAD="$(commit_paths engine/VERSION)"
assert_case "pr-engine-version" pull_request "${BASE_SHA}" "" "${HEAD}" true false true true
assert_case "push-main-engine-version" push "" "${BASE_SHA}" "${HEAD}" true false true true

# 6. Classifier script & its test -> updater only (runs test-classify-ci-changes.sh)
HEAD="$(commit_paths .github/scripts/classify-ci-changes.sh .github/scripts/test-classify-ci-changes.sh)"
assert_case "pr-classifier-self" pull_request "${BASE_SHA}" "" "${HEAD}" true false false false

# 7. Fail-closed negative controls: unknown root file, new action, ci.yml, release.yml -> all jobs true
#    (leak_long is no job: the diff is known here, and only ci.yml of these is one of the long leak gate's paths)
HEAD="$(commit_paths unknown-root-config.toml)"
assert_case "fail-closed-unknown-root-file" pull_request "${BASE_SHA}" "" "${HEAD}" true true true true false

HEAD="$(commit_paths .github/actions/new-browser-action/action.yml)"
assert_case "fail-closed-new-action" push "" "${BASE_SHA}" "${HEAD}" true true true true false

HEAD="$(commit_paths .github/workflows/release.yml)"
assert_case "fail-closed-release-yml" pull_request "${BASE_SHA}" "" "${HEAD}" true true true true false

# 8. Moving/renaming a native file to docs/ must still classify the deleted source path (--no-renames)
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
assert_case "pr-rename-native-to-docs" pull_request "${PRE_RENAME_SHA}" "" "${POST_RENAME_SHA}" false false true true
assert_case "push-main-rename-native-to-docs" push "" "${PRE_RENAME_SHA}" "${POST_RENAME_SHA}" false false true true

# 9. Large batch (>80 KB path list): single ci.yml vs ci.yml + 1,600 docs must match identically (zero SIGPIPE)
HEAD_SINGLE="$(commit_paths .github/workflows/ci.yml)"
assert_case "pr-ci-yml-single" pull_request "${BASE_SHA}" "" "${HEAD_SINGLE}" true true true true true
assert_case "push-ci-yml-single" push "" "${BASE_SHA}" "${HEAD_SINGLE}" true true true true true

git -C "${REPO}" checkout -q -f "${BASE_SHA}"
git -C "${REPO}" clean -fdq
python3 - "${REPO}" <<'PY'
import pathlib, sys
repo = pathlib.Path(sys.argv[1])
wf = repo / ".github/workflows/ci.yml"
wf.parent.mkdir(parents=True, exist_ok=True)
wf.write_text("name: ci\n", encoding="utf-8")
docs = repo / "docs/bulk-generated-documentation-directory-name"
docs.mkdir(parents=True, exist_ok=True)
for i in range(1600):
    (docs / f"doc-entry-{i:04d}-padding-for-pipe-buffer.md").write_text(f"doc {i}\n", encoding="utf-8")
PY
git -C "${REPO}" add .github/workflows/ci.yml docs/bulk-generated-documentation-directory-name
git -C "${REPO}" commit -q -m "ci.yml plus 1600 docs"
HEAD_BULK="$(git -C "${REPO}" rev-parse HEAD)"
BULK_BYTES="$(git -C "${REPO}" diff --no-renames --name-only "${BASE_SHA}" "${HEAD_BULK}" | wc -c | tr -d '[:space:]')"
if [[ "${BULK_BYTES}" -lt 80000 ]]; then
  fail "bulk diff fixture too small (${BULK_BYTES} bytes, expected >= 80000)"
fi
assert_case "pr-ci-yml-plus-1600-docs" pull_request "${BASE_SHA}" "" "${HEAD_BULK}" true true true true true
assert_case "push-ci-yml-plus-1600-docs" push "" "${BASE_SHA}" "${HEAD_BULK}" true true true true true

# 10. push: main WITHOUT reachable before SHA falls back to all true (leak_long too: what changed cannot be told)
HEAD="$(commit_paths docs/only.md)"
assert_case "push-main-empty-before" push "" "" "${HEAD}" true true true true true
assert_case "push-main-zero-before" push "" "0000000000000000000000000000000000000000" "${HEAD}" true true true true true
assert_case "push-main-unreachable-before" push "" "deadbeefdeadbeefdeadbeefdeadbeefdeadbeef" "${HEAD}" true true true true true
assert_case "other-event-fallback" workflow_dispatch "" "" "${HEAD}" true true true true true

# 11. leak_long: true for each of verify-native-ui.sh's LEAK_LONG_PATHS (ui/deps.env, frame_log, the script itself,
#     zan_invar_abi.h and ci.yml are in the cases above), false for their neighbours
for LISTED in ui/packages/zan_shell/pion.toml ui/packages/zan_shell/pion.lock ui/packages/shell_ui/pion.toml \
  ui/packages/shell_ui/pion.lock ui/packages/zan_shell/src/entry.pion ui/packages/zan_shell/src/diagnostics.pion \
  ui/packages/zan_shell/src/zan_invar_bridge.c ui/packages/frame_log/pion.toml ui/scripts/appkit_leak_gate.m; do
  HEAD="$(commit_paths "${LISTED}")"
  assert_case "pr-leak-long-${LISTED}" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true true
  assert_case "push-main-leak-long-${LISTED}" push "" "${BASE_SHA}" "${HEAD}" false false true true true
done
for NEIGHBOUR in ui/packages/proto/pion.toml ui/packages/zan_shell/src/entry_test.pion ui/packages/zan_shell/src/view.pion \
  ui/packages/frame_log.md.pion ui/scripts/appkit_smoke.m ui/deps.env.bak; do
  HEAD="$(commit_paths "${NEIGHBOUR}")"
  assert_case "pr-leak-short-${NEIGHBOUR}" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true false
done
HEAD="$(commit_paths engine/overlay/chrome/browser/ui/zan/zan_invar_abi.hh)"
assert_case "pr-leak-short-engine-neighbour" pull_request "${BASE_SHA}" "" "${HEAD}" true false true true false

# one listed path among others, and names git would quote without -z (not ASCII, a newline) under frame_log/
HEAD="$(commit_paths docs/notes.md updater/go.mod ui/packages/zan_shell/src/entry.pion)"
assert_case "pr-leak-long-among-others" pull_request "${BASE_SHA}" "" "${HEAD}" true true true true true
HEAD="$(commit_paths "ui/packages/frame_log/帧记录.hpp")"
assert_case "pr-leak-long-non-ascii-path" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true true
HEAD="$(commit_paths $'ui/packages/frame_log/line1\nline2.hpp')"
assert_case "pr-leak-long-newline-path" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true true
# a newline cannot make a listed path out of two that are not
HEAD="$(commit_paths $'ui/packages/proto/a\nui/deps.env')"
assert_case "pr-leak-short-newline-not-listed" pull_request "${BASE_SHA}" "" "${HEAD}" false false true true false

# a listed file moved out of the list and changed still counts under the name it had (--no-renames)
git -C "${REPO}" checkout -q -f "${BASE_SHA}"
git -C "${REPO}" clean -fdq
mkdir -p "${REPO}/ui/packages/zan_shell/src"
printf 'fn attach() {}\nfn detach() {}\nfn frame() {}\nfn resize() {}\nfn insets() {}\n' > "${REPO}/ui/packages/zan_shell/src/entry.pion"
git -C "${REPO}" add ui/packages/zan_shell/src/entry.pion
git -C "${REPO}" commit -q -m "add entry.pion before rename"
PRE_RENAME_SHA="$(git -C "${REPO}" rev-parse HEAD)"
git -C "${REPO}" mv ui/packages/zan_shell/src/entry.pion ui/packages/zan_shell/src/embed_entry.pion
printf 'fn snapshot() {}\n' >> "${REPO}/ui/packages/zan_shell/src/embed_entry.pion"
git -C "${REPO}" commit -q -a -m "rename entry.pion and change it"
POST_RENAME_SHA="$(git -C "${REPO}" rev-parse HEAD)"
if [[ "$(git -C "${REPO}" diff --name-status -M "${PRE_RENAME_SHA}" "${POST_RENAME_SHA}" | cut -c1)" != "R" ]]; then
  fail "rename fixture: git does not see entry.pion -> embed_entry.pion as a rename"
fi
assert_case "pr-leak-long-renamed-and-changed" pull_request "${PRE_RENAME_SHA}" "" "${POST_RENAME_SHA}" false false true true true
assert_case "push-main-leak-long-renamed-and-changed" push "" "${PRE_RENAME_SHA}" "${POST_RENAME_SHA}" false false true true true

# verify-native-ui.sh missing from the repository, or failing: the long form stays due
for BROKEN in missing failing; do
  git -C "${REPO}" checkout -q -f "${BASE_SHA}"
  git -C "${REPO}" clean -fdq
  if [[ "${BROKEN}" == "missing" ]]; then
    git -C "${REPO}" rm -q ui/scripts/verify-native-ui.sh
  else
    printf 'exit 1\n' > "${REPO}/ui/scripts/verify-native-ui.sh"
  fi
  git -C "${REPO}" commit -q -a -m "verify-native-ui.sh ${BROKEN}"
  BROKEN_SHA="$(git -C "${REPO}" rev-parse HEAD)"
  mkdir -p "${REPO}/docs"
  printf 'docs only\n' > "${REPO}/docs/after.md"
  git -C "${REPO}" add docs/after.md
  git -C "${REPO}" commit -q -m "docs on top"
  assert_case "pr-leak-long-script-${BROKEN}" pull_request "${BROKEN_SHA}" "" "$(git -C "${REPO}" rev-parse HEAD)" false false false false true
done

# 12. Verify ci.yml draft vs ready gating & ready_for_review trigger, and that leak_long reaches the leak gate
python3 - "${CI_YML}" <<'PY'
import re, sys

text = open(sys.argv[1], encoding="utf-8").read()

m_pr = re.search(r"(?m)^  pull_request:\n(?P<body>(?:    .*\n)+)", text)
if not m_pr:
    sys.exit("ci.yml missing on.pull_request block")
if re.search(r"(?m)^    paths(?:-ignore)?:", m_pr.group("body")):
    sys.exit("ci.yml on.pull_request must not define paths/paths-ignore (changes job is the sole SSOT)")
m_types = re.search(r"(?m)^    types:\s*\[([^\]]+)\]", m_pr.group("body"))
if not m_types:
    sys.exit("ci.yml on.pull_request missing types: [...]")
types = {t.strip() for t in m_types.group(1).split(",") if t.strip()}
required_types = {"opened", "synchronize", "reopened", "ready_for_review"}
if not required_types.issubset(types):
    sys.exit(f"ci.yml on.pull_request.types missing {required_types - types}")

m_push = re.search(r"(?m)^  push:\n(?P<body>(?:    .*\n)+)", text)
if not m_push:
    sys.exit("ci.yml missing on.push block")
if re.search(r"(?m)^    paths(?:-ignore)?:", m_push.group("body")):
    sys.exit("ci.yml on.push must not define paths/paths-ignore (changes job is the sole SSOT)")
if not re.search(r"(?m)^    branches:\s*\[main\]", m_push.group("body")):
    sys.exit("ci.yml on.push must target branches: [main]")

m_mac = re.search(r"(?m)^  native-ui:\n(?P<body>(?:(?:    .*|)\n)+?)(?=^  [a-zA-Z0-9_-]+:|\Z)", text)
if not m_mac:
    sys.exit("ci.yml missing native-ui job")
m_if = re.search(r"(?m)^    if:\s*(.+)$", m_mac.group("body"))
if not m_if:
    sys.exit("ci.yml native-ui missing if: expression")
expr = m_if.group(1).strip()

def eval_gh_if(expr_str, ui, event_name, draft):
    py = expr_str
    py = py.replace("needs.changes.outputs.ui == 'true'", str(ui))
    py = py.replace("github.event_name != 'pull_request'", str(event_name != "pull_request"))
    py = py.replace("github.event.pull_request.draft == false", str(draft is False))
    py = py.replace("&&", " and ").replace("||", " or ")
    if any(tok in py for tok in ("needs.", "github.")):
        sys.exit(f"unexpected unparsed token in native-ui if: {expr_str!r}")
    return bool(eval(py, {"__builtins__": {}}, {}))

cases = [
    ("draft PR with ui=true skips macOS", True, "pull_request", True, False),
    ("ready PR with ui=true runs macOS", True, "pull_request", False, True),
    ("ready PR with ui=false skips macOS", False, "pull_request", False, False),
    ("push main with ui=true runs macOS", True, "push", None, True),
    ("push main with ui=false skips macOS", False, "push", None, False),
]
for label, ui, ev, draft, want in cases:
    got = eval_gh_if(expr, ui, ev, draft)
    if got != want:
        sys.exit(f"native-ui if check failed ({label}): got={got}, want={want}, expr={expr!r}")

m_win = re.search(r"(?m)^  native-ui-win:\n(?P<body>(?:(?:    .*|)\n)+?)(?=^  [a-zA-Z0-9_-]+:|\Z)", text)
if not m_win or "if: needs.changes.outputs.ui == 'true'" not in m_win.group("body"):
    sys.exit("ci.yml native-ui-win must keep if: needs.changes.outputs.ui == 'true'")

if "      leak_long: ${{ steps.filter.outputs.leak_long }}\n" not in text:
    sys.exit("ci.yml changes job must output leak_long from the classifier step")
if "          ZAN_LEAK_LONG: ${{ needs.changes.outputs.leak_long == 'true' && '1' || '0' }}\n" not in m_mac.group("body"):
    sys.exit("ci.yml native-ui must pass ZAN_LEAK_LONG from needs.changes.outputs.leak_long to verify-native-ui.sh")

m_upd = re.search(r"(?m)^  updater:\n(?P<body>(?:(?:    .*|)\n)+?)(?=^  [a-zA-Z0-9_-]+:|\Z)", text)
if not m_upd or "ui/scripts/updater_wire_parity_test.py" not in m_upd.group("body"):
    sys.exit("ci.yml updater job must run ui/scripts/updater_wire_parity_test.py")
PY
PASS_COUNT=$((PASS_COUNT + 1))

echo "test-classify-ci-changes: PASS (${PASS_COUNT} checks, bulk_bytes=${BULK_BYTES})"
