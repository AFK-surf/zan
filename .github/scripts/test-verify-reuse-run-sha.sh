#!/usr/bin/env bash
# Unit tests for .github/scripts/verify-reuse-run-sha.sh and .github/workflows/release.yml reuse invariants.
set -euo pipefail

HERE="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
ROOT="$(CDPATH= cd -- "${HERE}/../.." && pwd)"
SCRIPT="${HERE}/verify-reuse-run-sha.sh"
RELEASE_YML="${ROOT}/.github/workflows/release.yml"
PR_REDLINES_YML="${ROOT}/.github/workflows/pr-redlines.yml"

MERGE_WINDOW_ONLY=0
if [[ "${1:-}" == "--merge-window-only" ]]; then
  MERGE_WINDOW_ONLY=1
elif [[ "$#" -gt 0 ]]; then
  echo "test-verify-reuse-run-sha: FAIL: unknown argument '$1'" >&2
  exit 1
fi

WORK="$(mktemp -d "${TMPDIR:-/tmp}/test-verify-reuse-run-sha.XXXXXX")"
trap 'rm -rf "${WORK}"' EXIT

PASS_COUNT=0
fail() {
  echo "test-verify-reuse-run-sha: FAIL: $*" >&2
  exit 1
}

run_merge_window_tests() {
  local mw_repo="${WORK}/mw-repo"
  mkdir -p "${mw_repo}/engine/overlay/chrome/browser/ui/zan" "${mw_repo}/ui/packages/zan_shell/src" "${mw_repo}/ui/scripts" "${mw_repo}/docs"
  git -C "${mw_repo}" init -q -b main
  git -C "${mw_repo}" config user.name "Test"
  git -C "${mw_repo}" config user.email "test@example.com"
  printf '#pragma once\n' > "${mw_repo}/engine/overlay/chrome/browser/ui/zan/zan_invar_abi.h"
  printf 'fn view() {}\n' > "${mw_repo}/ui/packages/zan_shell/src/foo.pion"
  printf 'PION_REV=1111111111111111111111111111111111111111\nINVAR_REV=2222222222222222222222222222222222222222\n' > "${mw_repo}/ui/deps.env"
  printf '{"appVersion":"0.6.5","engineVersion":"159.0.1"}\n' > "${mw_repo}/engine-manifest.json"
  printf '# docs\n' > "${mw_repo}/docs/foo.md"
  git -C "${mw_repo}" add .
  git -C "${mw_repo}" commit -q -m "candidate base"
  local mw_base
  mw_base="$(git -C "${mw_repo}" rev-parse HEAD)"

  mw_commit() {
    local branch="$1" rel="$2" content="$3"
    git -C "${mw_repo}" checkout -q -B "${branch}" "${mw_base}"
    mkdir -p "$(dirname "${mw_repo}/${rel}")"
    printf '%s' "${content}" > "${mw_repo}/${rel}"
    git -C "${mw_repo}" add "${rel}"
    git -C "${mw_repo}" commit -q -m "touch ${rel}"
    git -C "${mw_repo}" rev-parse HEAD
  }

  mw_expect_pass() {
    local name="$1" lock_spec="$2" target="$3" repo_dir="${4:-${mw_repo}}"
    local err_file="${WORK}/mw-${name}.err"
    if ! REPO_DIR="${repo_dir}" bash "${SCRIPT}" --check-merge-window "${lock_spec}" "${target}" 2>"${err_file}"; then
      cat "${err_file}" >&2
      fail "merge-window (${name}): expected PASS, got non-zero exit"
    fi
    PASS_COUNT=$((PASS_COUNT + 1))
  }

  mw_expect_fail() {
    local name="$1" lock_spec="$2" target="$3" want1="$4" want2="${5:-}" want3="${6:-}" repo_dir="${7:-${mw_repo}}"
    local err_file="${WORK}/mw-${name}.err"
    if REPO_DIR="${repo_dir}" bash "${SCRIPT}" --check-merge-window "${lock_spec}" "${target}" 2>"${err_file}"; then
      fail "merge-window (${name}): expected FAIL, but succeeded"
    fi
    local want
    for want in "${want1}" "${want2}" "${want3}"; do
      [[ -n "${want}" ]] || continue
      if ! grep -qF -- "${want}" "${err_file}"; then
        cat "${err_file}" >&2
        fail "merge-window (${name}): stderr missing '${want}'"
      fi
    done
    PASS_COUNT=$((PASS_COUNT + 1))
  }

  # 1. Empty or whitespace-only lock passes
  mw_expect_pass "empty-lock" "" "${mw_base}"
  mw_expect_pass "whitespace-lock" "   	  " "${mw_base}"

  # 2. Same SHA passes (including leading/trailing whitespace around lock spec)
  mw_expect_pass "same-sha" "v0.6.5@${mw_base}" "${mw_base}"
  mw_expect_pass "same-sha-trimmed" "  v0.6.5@${mw_base}  " "${mw_base}"

  # 3. Docs + test-only commit after candidate passes
  git -C "${mw_repo}" checkout -q -B "mw-docs-tests" "${mw_base}"
  printf '# updated docs\n' > "${mw_repo}/docs/foo.md"
  printf 'int main() { return 0; }\n' > "${mw_repo}/ui/scripts/foo_test.cc"
  git -C "${mw_repo}" add docs/foo.md ui/scripts/foo_test.cc
  git -C "${mw_repo}" commit -q -m "docs and test only"
  local sha_docs_tests
  sha_docs_tests="$(git -C "${mw_repo}" rev-parse HEAD)"
  mw_expect_pass "docs-and-tests-only" "v0.6.5@${mw_base}" "${sha_docs_tests}"

  # 4. Simulated historical incident: modifying zan_invar_abi.h after candidate MUST fail
  local sha_abi
  sha_abi="$(mw_commit "mw-abi" "engine/overlay/chrome/browser/ui/zan/zan_invar_abi.h" $'#pragma once\n// abi bump\n')"
  mw_expect_fail "simulated-v064-abi" "v0.6.4@${mw_base}" "${sha_abi}" "v0.6.4" "${mw_base}" "engine/overlay/chrome/browser/ui/zan/zan_invar_abi.h"

  # 4b. Real repository historical incident regression (v0.6.4 dry-run 8d7fc0cb -> #1285 11c9f701)
  local real_c1="8d7fc0cbe6beb154df5873a0a8663f39a5d93719"
  local real_c2="11c9f70143266ef116ebee442c7ba460722227e0"
  if git -C "${ROOT}" cat-file -e "${real_c1}^{commit}" 2>/dev/null \
    && git -C "${ROOT}" cat-file -e "${real_c2}^{commit}" 2>/dev/null; then
    mw_expect_fail "real-v064-incident" "v0.6.4@${real_c1}" "${real_c2}" "v0.6.4" "${real_c1}" "engine/overlay/chrome/browser/ui/zan/zan_invar_abi.h" "${ROOT}"
  fi

  # 5. Blocking UI package change & ui/deps.env INVAR_REV / PION_REV changes MUST fail; comment-only deps.env passes
  local sha_ui_pkg sha_invar sha_pion sha_deps_comment
  sha_ui_pkg="$(mw_commit "mw-ui-pkg" "ui/packages/zan_shell/src/foo.pion" $'fn view() { 1 }\n')"
  mw_expect_fail "ui-package-change" "v0.6.5@${mw_base}" "${sha_ui_pkg}" "v0.6.5" "${mw_base}" "ui/packages/zan_shell/src/foo.pion"

  sha_invar="$(mw_commit "mw-invar" "ui/deps.env" $'PION_REV=1111111111111111111111111111111111111111\nINVAR_REV=3333333333333333333333333333333333333333\n')"
  mw_expect_fail "deps-invar-rev" "v0.6.5@${mw_base}" "${sha_invar}" "v0.6.5" "${mw_base}" "ui/deps.env:INVAR_REV"

  sha_pion="$(mw_commit "mw-pion" "ui/deps.env" $'PION_REV=4444444444444444444444444444444444444444\nINVAR_REV=2222222222222222222222222222222222222222\n')"
  mw_expect_fail "deps-pion-rev" "v0.6.5@${mw_base}" "${sha_pion}" "v0.6.5" "${mw_base}" "ui/deps.env:PION_REV"

  sha_deps_comment="$(mw_commit "mw-deps-comment" "ui/deps.env" $'# comment only\nPION_REV=1111111111111111111111111111111111111111\nINVAR_REV=2222222222222222222222222222222222222222\n')"
  mw_expect_pass "deps-comment-only" "v0.6.5@${mw_base}" "${sha_deps_comment}"

  # 5a. HEAD-executed reuse validation scripts from release.yml MUST also be blocked in merge-window mode
  local sha_engine_drift sha_changelog_drift sha_chromium_channel
  sha_engine_drift="$(mw_commit "mw-engine-drift" "engine/scripts/engine-drift.mjs" $'export const drift = 1;\n')"
  mw_expect_fail "engine-drift-mjs" "v0.6.5@${mw_base}" "${sha_engine_drift}" "v0.6.5" "${mw_base}" "engine/scripts/engine-drift.mjs"

  sha_changelog_drift="$(mw_commit "mw-changelog-drift" "scripts/release/check-changelog-drift.mjs" $'export const d = 1;\n')"
  mw_expect_fail "check-changelog-drift-mjs" "v0.6.5@${mw_base}" "${sha_changelog_drift}" "v0.6.5" "${mw_base}" "scripts/release/check-changelog-drift.mjs"

  sha_chromium_channel="$(mw_commit "mw-chromium-channel" "scripts/release/check-chromium-channel.mjs" $'export const c = 1;\n')"
  mw_expect_fail "check-chromium-channel-mjs" "v0.6.5@${mw_base}" "${sha_chromium_channel}" "v0.6.5" "${mw_base}" "scripts/release/check-chromium-channel.mjs"

  # 5a2. Any .github/workflows/* change MUST be blocked in merge-window mode (GITHUB_TOKEN lacks workflows:write for tag creation across workflow diffs)
  local sha_ci_yml sha_browser_desktops_yml
  sha_ci_yml="$(mw_commit "mw-ci-yml" ".github/workflows/ci.yml" $'name: CI\n# changed\n')"
  mw_expect_fail "workflow-ci-yml" "v0.6.5@${mw_base}" "${sha_ci_yml}" "v0.6.5" "${mw_base}" ".github/workflows/ci.yml"

  sha_browser_desktops_yml="$(mw_commit "mw-browser-desktops-yml" ".github/workflows/browser-desktops.yml" $'name: Browser Desktops\n# changed\n')"
  mw_expect_fail "workflow-browser-desktops-yml" "v0.6.5@${mw_base}" "${sha_browser_desktops_yml}" "v0.6.5" "${mw_base}" ".github/workflows/browser-desktops.yml"

  local sha_wf_test_sh sha_wf_test_mjs
  sha_wf_test_sh="$(mw_commit "mw-wf-test-sh" ".github/workflows/foo_test.sh" $'#!/usr/bin/env bash\nexit 0\n')"
  mw_expect_fail "workflow-test-sh" "v0.6.5@${mw_base}" "${sha_wf_test_sh}" "v0.6.5" "${mw_base}" ".github/workflows/foo_test.sh"

  sha_wf_test_mjs="$(mw_commit "mw-wf-test-mjs" ".github/workflows/x.test.mjs" $'export const x = 1;\n')"
  mw_expect_fail "workflow-test-mjs" "v0.6.5@${mw_base}" "${sha_wf_test_mjs}" "v0.6.5" "${mw_base}" ".github/workflows/x.test.mjs"

  # 5b. Fail-closed when awk fails inside extract_env_var (both --check-merge-window and default reuse mode)
  local bad_awk_bin="${WORK}/bad-awk-bin"
  mkdir -p "${bad_awk_bin}"
  printf '#!/bin/sh\nexit 42\n' > "${bad_awk_bin}/awk"
  chmod +x "${bad_awk_bin}/awk"
  if PATH="${bad_awk_bin}:${PATH}" REPO_DIR="${mw_repo}" \
      bash "${SCRIPT}" --check-merge-window "v0.6.5@${mw_base}" "${sha_deps_comment}" 2>"${WORK}/mw-awk-fail-window.err"; then
    fail "merge-window (awk-fail-check-merge-window): expected FAIL when awk exits 42, but succeeded"
  fi
  if ! grep -qF "failed to parse" "${WORK}/mw-awk-fail-window.err"; then
    cat "${WORK}/mw-awk-fail-window.err" >&2
    fail "merge-window (awk-fail-check-merge-window): stderr missing 'failed to parse'"
  fi
  PASS_COUNT=$((PASS_COUNT + 1))

  git -C "${mw_repo}" update-ref refs/remotes/origin/main "${sha_deps_comment}"
  if PATH="${bad_awk_bin}:${PATH}" RUN_SHA="${mw_base}" TARGET_SHA="${sha_deps_comment}" TAG="v0.6.5" \
      WORKFLOW_REF="refs/heads/main" TRUSTED_MAIN_REF="refs/remotes/origin/main" \
      REUSE_RUN_ID="999" REPO_DIR="${mw_repo}" \
      bash "${SCRIPT}" >/dev/null 2>"${WORK}/mw-awk-fail-reuse.err"; then
    fail "merge-window (awk-fail-default-reuse): expected FAIL when awk exits 42, but succeeded"
  fi
  if ! grep -qF "failed to parse" "${WORK}/mw-awk-fail-reuse.err"; then
    cat "${WORK}/mw-awk-fail-reuse.err" >&2
    fail "merge-window (awk-fail-default-reuse): stderr missing 'failed to parse'"
  fi
  PASS_COUNT=$((PASS_COUNT + 1))

  # 5c. Fail-closed when `git show <rev>:ui/deps.env` fails (both --check-merge-window and default reuse mode)
  local bad_git_bin="${WORK}/bad-git-bin"
  local real_git
  real_git="$(command -v git)"
  mkdir -p "${bad_git_bin}"
  cat > "${bad_git_bin}/git" <<GITSTUB
#!/bin/sh
prev=""
for arg in "\$@"; do
  if [ "\${prev}" = "show" ]; then
    case "\${arg}" in
      *:ui/deps.env) exit 42 ;;
    esac
  fi
  prev="\${arg}"
done
exec "${real_git}" "\$@"
GITSTUB
  chmod +x "${bad_git_bin}/git"

  if PATH="${bad_git_bin}:${PATH}" REPO_DIR="${mw_repo}" \
      bash "${SCRIPT}" --check-merge-window "v0.6.5@${mw_base}" "${sha_deps_comment}" 2>"${WORK}/mw-git-show-fail-window.err"; then
    fail "merge-window (git-show-fail-check-merge-window): expected FAIL when git show exits 42, but succeeded"
  fi
  if ! grep -qF "failed to read" "${WORK}/mw-git-show-fail-window.err"; then
    cat "${WORK}/mw-git-show-fail-window.err" >&2
    fail "merge-window (git-show-fail-check-merge-window): stderr missing 'failed to read'"
  fi
  PASS_COUNT=$((PASS_COUNT + 1))

  if PATH="${bad_git_bin}:${PATH}" RUN_SHA="${mw_base}" TARGET_SHA="${sha_deps_comment}" TAG="v0.6.5" \
      WORKFLOW_REF="refs/heads/main" TRUSTED_MAIN_REF="refs/remotes/origin/main" \
      REUSE_RUN_ID="999" REPO_DIR="${mw_repo}" \
      bash "${SCRIPT}" >/dev/null 2>"${WORK}/mw-git-show-fail-reuse.err"; then
    fail "merge-window (git-show-fail-default-reuse): expected FAIL when git show exits 42, but succeeded"
  fi
  if ! grep -qF "failed to read" "${WORK}/mw-git-show-fail-reuse.err"; then
    cat "${WORK}/mw-git-show-fail-reuse.err" >&2
    fail "merge-window (git-show-fail-default-reuse): stderr missing 'failed to read'"
  fi
  PASS_COUNT=$((PASS_COUNT + 1))

  # 6. Malformed lock specs, unreachable SHAs, and non-ancestor SHAs MUST fail-closed
  local upper_sha
  upper_sha="$(printf '%s' "${mw_base}" | tr 'a-f' 'A-F')"
  mw_expect_fail "malformed-no-at" "v0.6.5" "${sha_docs_tests}" "malformed value"
  mw_expect_fail "malformed-bad-sha" "bad@notasha" "${sha_docs_tests}" "malformed value"
  mw_expect_fail "malformed-empty-ver" "@${mw_base}" "${sha_docs_tests}" "malformed value"
  mw_expect_fail "malformed-bad-ver" "bad@${mw_base}" "${sha_docs_tests}" "malformed value"
  mw_expect_fail "malformed-upper-sha" "v0.6.5@${upper_sha}" "${sha_docs_tests}" "malformed value"
  mw_expect_fail "malformed-newline" $'v0.6.5@'"${mw_base}"$'\nextra' "${sha_docs_tests}" "malformed value"
  mw_expect_fail "unreachable-candidate" "v0.6.5@deadbeefdeadbeefdeadbeefdeadbeefdeadbeef" "${sha_docs_tests}" "not reachable"
  mw_expect_fail "unreachable-target" "v0.6.5@${mw_base}" "deadbeefdeadbeefdeadbeefdeadbeefdeadbeef" "not reachable"
  # Non-ancestor: sha_abi is a sibling branch (not an ancestor of sha_docs_tests) and sha_docs_tests is a descendant of mw_base
  mw_expect_fail "non-ancestor-diverged" "v0.6.5@${sha_abi}" "${sha_docs_tests}" "not an ancestor"
  mw_expect_fail "non-ancestor-descendant" "v0.6.5@${sha_docs_tests}" "${mw_base}" "not an ancestor"

  # 7. End-to-end pr-redlines.yml step verification (tamper resistance + pull_request bypass + bootstrap fallback + clean TMPDIR)
  local redlines_step="${WORK}/pr-redlines-step.sh"
  python3 - "${PR_REDLINES_YML}" "${redlines_step}" <<'PY'
import re, sys
text = open(sys.argv[1], encoding="utf-8").read()
m = re.search(r"(?m)^      - name: Enforce zero-React[^\n]*\n        env:\n(?:          [^\n]*\n)+        run: \|\n(?P<body>(?:          .*\n|\n)+)(?=      - )", text)
if not m:
    sys.exit("Enforce zero-React step not found in pr-redlines.yml")
open(sys.argv[2], "w", encoding="utf-8").write("".join(line[10:] if line.strip() else "\n" for line in m.group("body").splitlines(True)))
PY

  local rl="${WORK}/mw-redlines"
  mkdir -p "${rl}/.github/scripts" "${rl}/ui/scripts" "${rl}/ui/packages/zan_shell/src"
  printf '#!/usr/bin/env bash\nexit 0\n' > "${rl}/.github/scripts/test-classify-ci-changes.sh"
  printf '#!/usr/bin/env bash\nexit 0\n' > "${rl}/ui/scripts/check-pr-budget.sh"
  cp "${SCRIPT}" "${rl}/.github/scripts/verify-reuse-run-sha.sh"
  printf 'fn view() {}\n' > "${rl}/ui/packages/zan_shell/src/foo.pion"
  git -C "${rl}" init -q -b main
  git -C "${rl}" config user.name "Test"
  git -C "${rl}" config user.email "test@example.com"
  git -C "${rl}" add .
  git -C "${rl}" commit -q -m "trusted base with lock check"
  local rl_base
  rl_base="$(git -C "${rl}" rev-parse HEAD)"

  # Malicious queued PR tampers with verify-reuse-run-sha.sh to `exit 0` AND modifies ui/packages/zan_shell/src/foo.pion
  printf '#!/usr/bin/env bash\nexit 0\n' > "${rl}/.github/scripts/verify-reuse-run-sha.sh"
  printf 'fn view() { 999 }\n' > "${rl}/ui/packages/zan_shell/src/foo.pion"
  git -C "${rl}" add .
  git -C "${rl}" commit -q -m "tampered PR"
  local rl_head
  rl_head="$(git -C "${rl}" rev-parse HEAD)"

  local rl_tmp="${WORK}/mw-rl-tmp"
  mkdir -p "${rl_tmp}"
  # 7a. merge_group MUST fail despite HEAD tampering with verify-reuse-run-sha.sh
  if (cd "${rl}" && env -i PATH="${PATH}" HOME="${HOME}" TMPDIR="${rl_tmp}" \
      EVENT_NAME=merge_group MERGE_GROUP_BASE_SHA="${rl_base}" MERGE_GROUP_HEAD_SHA="${rl_head}" \
      ZAN_RELEASE_PUBLISH_LOCK="v0.6.5@${rl_base}" RUN_PREBUILT_PION_TEST=0 \
      bash -e "${redlines_step}") >"${WORK}/mw-rl-mg.out" 2>"${WORK}/mw-rl-mg.err"; then
    fail "merge-window (pr-redlines tamper-resistance): merge_group unexpectedly passed"
  fi
  if ! grep -qF "ui/packages/zan_shell/src/foo.pion" "${WORK}/mw-rl-mg.err"; then
    cat "${WORK}/mw-rl-mg.err" >&2
    fail "merge-window (pr-redlines tamper-resistance): stderr missing blocked path"
  fi
  if [[ -n "$(ls -A "${rl_tmp}")" ]]; then
    fail "merge-window (pr-redlines tamper-resistance): leaked temp files in TMPDIR"
  fi
  PASS_COUNT=$((PASS_COUNT + 1))

  # 7b. pull_request MUST NOT be blocked by ZAN_RELEASE_PUBLISH_LOCK
  if ! (cd "${rl}" && env -i PATH="${PATH}" HOME="${HOME}" TMPDIR="${rl_tmp}" \
      EVENT_NAME=pull_request PR_BASE_SHA="${rl_base}" \
      ZAN_RELEASE_PUBLISH_LOCK="v0.6.5@${rl_base}" RUN_PREBUILT_PION_TEST=0 \
      bash -e "${redlines_step}") >"${WORK}/mw-rl-pr.out" 2>"${WORK}/mw-rl-pr.err"; then
    cat "${WORK}/mw-rl-pr.err" >&2
    fail "merge-window (pr-redlines pull_request bypass): pull_request unexpectedly failed"
  fi
  PASS_COUNT=$((PASS_COUNT + 1))

  # 7c. Fail-closed: when ZAN_RELEASE_PUBLISH_LOCK is active and BASE_REF lacks --check-merge-window,
  # MUST fail-closed and NEVER fall back to executing the queued PR's HEAD copy of the script.
  local rl_old="${WORK}/mw-redlines-old-base"
  mkdir -p "${rl_old}/.github/scripts" "${rl_old}/ui/scripts" "${rl_old}/docs"
  printf '#!/usr/bin/env bash\nexit 0\n' > "${rl_old}/.github/scripts/test-classify-ci-changes.sh"
  printf '#!/usr/bin/env bash\nexit 0\n' > "${rl_old}/ui/scripts/check-pr-budget.sh"
  printf '#!/usr/bin/env bash\n# old script without lock check\nexit 0\n' > "${rl_old}/.github/scripts/verify-reuse-run-sha.sh"
  printf '# docs\n' > "${rl_old}/docs/a.md"
  git -C "${rl_old}" init -q -b main
  git -C "${rl_old}" config user.name "Test"
  git -C "${rl_old}" config user.email "test@example.com"
  git -C "${rl_old}" add .
  git -C "${rl_old}" commit -q -m "old base without --check-merge-window"
  local old_base
  old_base="$(git -C "${rl_old}" rev-parse HEAD)"

  # Queued PR provides a permissive HEAD copy with --check-merge-window; merge_group must still refuse.
  printf '#!/usr/bin/env bash\n# --check-merge-window fake\nexit 0\n' > "${rl_old}/.github/scripts/verify-reuse-run-sha.sh"
  printf '# docs updated\n' > "${rl_old}/docs/a.md"
  git -C "${rl_old}" add .
  git -C "${rl_old}" commit -q -m "head tries to supply lock checker"
  local old_head
  old_head="$(git -C "${rl_old}" rev-parse HEAD)"

  if (cd "${rl_old}" && env -i PATH="${PATH}" HOME="${HOME}" TMPDIR="${rl_tmp}" \
      EVENT_NAME=merge_group MERGE_GROUP_BASE_SHA="${old_base}" MERGE_GROUP_HEAD_SHA="${old_head}" \
      ZAN_RELEASE_PUBLISH_LOCK="v0.6.5@${old_base}" RUN_PREBUILT_PION_TEST=0 \
      bash -e "${redlines_step}") >"${WORK}/mw-rl-old.out" 2>"${WORK}/mw-rl-old.err"; then
    fail "merge-window (pr-redlines base-lacks-flag): expected FAIL, but succeeded"
  fi
  if ! grep -qF "lacks --check-merge-window support" "${WORK}/mw-rl-old.err"; then
    cat "${WORK}/mw-rl-old.err" >&2
    fail "merge-window (pr-redlines base-lacks-flag): stderr missing expected message"
  fi
  if [[ -n "$(ls -A "${rl_tmp}")" ]]; then
    fail "merge-window (pr-redlines base-lacks-flag): leaked temp files in TMPDIR"
  fi
  PASS_COUNT=$((PASS_COUNT + 1))

  # 7d. Fail-closed: when ZAN_RELEASE_PUBLISH_LOCK is active and BASE_REF is missing verify-reuse-run-sha.sh
  local rl_missing="${WORK}/mw-redlines-missing-base"
  mkdir -p "${rl_missing}/.github/scripts" "${rl_missing}/ui/scripts" "${rl_missing}/docs"
  printf '#!/usr/bin/env bash\nexit 0\n' > "${rl_missing}/.github/scripts/test-classify-ci-changes.sh"
  printf '#!/usr/bin/env bash\nexit 0\n' > "${rl_missing}/ui/scripts/check-pr-budget.sh"
  printf '# docs\n' > "${rl_missing}/docs/a.md"
  git -C "${rl_missing}" init -q -b main
  git -C "${rl_missing}" config user.name "Test"
  git -C "${rl_missing}" config user.email "test@example.com"
  git -C "${rl_missing}" add .
  git -C "${rl_missing}" commit -q -m "base missing verify-reuse-run-sha.sh"
  local missing_base
  missing_base="$(git -C "${rl_missing}" rev-parse HEAD)"

  printf '#!/usr/bin/env bash\n# --check-merge-window fake\nexit 0\n' > "${rl_missing}/.github/scripts/verify-reuse-run-sha.sh"
  git -C "${rl_missing}" add .
  git -C "${rl_missing}" commit -q -m "head adds fake verify script"
  local missing_head
  missing_head="$(git -C "${rl_missing}" rev-parse HEAD)"

  if (cd "${rl_missing}" && env -i PATH="${PATH}" HOME="${HOME}" TMPDIR="${rl_tmp}" \
      EVENT_NAME=merge_group MERGE_GROUP_BASE_SHA="${missing_base}" MERGE_GROUP_HEAD_SHA="${missing_head}" \
      ZAN_RELEASE_PUBLISH_LOCK="v0.6.5@${missing_base}" RUN_PREBUILT_PION_TEST=0 \
      bash -e "${redlines_step}") >"${WORK}/mw-rl-missing.out" 2>"${WORK}/mw-rl-missing.err"; then
    fail "merge-window (pr-redlines base-missing-script): expected FAIL, but succeeded"
  fi
  if ! grep -qF "failed to extract .github/scripts/verify-reuse-run-sha.sh" "${WORK}/mw-rl-missing.err"; then
    cat "${WORK}/mw-rl-missing.err" >&2
    fail "merge-window (pr-redlines base-missing-script): stderr missing expected message"
  fi
  if [[ -n "$(ls -A "${rl_tmp}")" ]]; then
    fail "merge-window (pr-redlines base-missing-script): leaked temp files in TMPDIR"
  fi
  PASS_COUNT=$((PASS_COUNT + 1))
}

if [[ "${MERGE_WINDOW_ONLY}" -eq 1 ]]; then
  run_merge_window_tests
  echo "test-verify-reuse-run-sha: PASS (${PASS_COUNT} merge-window checks)"
  exit 0
fi

REPO="${WORK}/repo"
mkdir -p "${REPO}"
git -C "${REPO}" init -q -b main
git -C "${REPO}" config user.name "Test"
git -C "${REPO}" config user.email "test@example.com"

# Commit C1: release 0.4.7 with engine 159.0.1
cat > "${REPO}/engine-manifest.json" <<'JSON'
{"appVersion":"0.4.7","engineVersion":"159.0.1"}
JSON
git -C "${REPO}" add engine-manifest.json
git -C "${REPO}" commit -q -m "release 0.4.7"
C1="$(git -C "${REPO}" rev-parse HEAD)"

# Commit C2 (on main, child of C1): next version 0.4.8 with bumped engine 159.0.2
cat > "${REPO}/engine-manifest.json" <<'JSON'
{"appVersion":"0.4.8","engineVersion":"159.0.2"}
JSON
git -C "${REPO}" add engine-manifest.json
git -C "${REPO}" commit -q -m "advance main to 0.4.8"
C2="$(git -C "${REPO}" rev-parse HEAD)"

# Trusted origin/main points to C2
git -C "${REPO}" update-ref refs/remotes/origin/main "${C2}"

# Commit D1 -> D2 (diverged side branch from C1, NOT on origin/main)
git -C "${REPO}" checkout -q -b feat/side "${C1}"
cat > "${REPO}/engine-manifest.json" <<'JSON'
{"appVersion":"0.4.7","engineVersion":"159.0.1-side"}
JSON
git -C "${REPO}" add engine-manifest.json
git -C "${REPO}" commit -q -m "diverged branch commit 1"
D1="$(git -C "${REPO}" rev-parse HEAD)"

printf 'side 2\n' > "${REPO}/side.txt"
git -C "${REPO}" add side.txt
git -C "${REPO}" commit -q -m "diverged branch commit 2"
D2="$(git -C "${REPO}" rev-parse HEAD)"

git -C "${REPO}" checkout -q main

run_expect_pass() {
  local name="$1"
  local run_sha="$2"
  local target_sha="$3"
  local tag="$4"
  local wf_ref="$5"
  local want_app="$6"
  local want_eng="$7"
  local out_file="${WORK}/${name}.out"
  local man_file="${WORK}/${name}.manifest.json"
  : > "${out_file}"
  rm -f "${man_file}"
  if ! RUN_SHA="${run_sha}" TARGET_SHA="${target_sha}" TAG="${tag}" \
       WORKFLOW_REF="${wf_ref}" TRUSTED_MAIN_REF="refs/remotes/origin/main" \
       REUSE_RUN_ID="999" REPO_DIR="${REPO}" MANIFEST_OUT="${man_file}" GITHUB_OUTPUT="${out_file}" \
       bash "${SCRIPT}" 2>"${WORK}/${name}.err"; then
    cat "${WORK}/${name}.err" >&2
    fail "${name}: expected PASS, got non-zero exit"
  fi
  local got want
  got="$(cat "${out_file}")"
  want="$(printf 'artifact_sha=%s\napp_version=%s\nengine_version=%s' "${run_sha}" "${want_app}" "${want_eng}")"
  if [[ "${got}" != "${want}" ]]; then
    fail "${name}: outputs mismatch:\ngot:\n${got}\nwant:\n${want}"
  fi
  local file_eng
  file_eng="$(node -e "const fs=require('fs'); console.log(JSON.parse(fs.readFileSync(process.argv[1],'utf8')).engineVersion)" "${man_file}")"
  if [[ "${file_eng}" != "${want_eng}" ]]; then
    fail "${name}: manifest file engineVersion='${file_eng}', want '${want_eng}'"
  fi
  PASS_COUNT=$((PASS_COUNT + 1))
}

run_expect_fail() {
  local name="$1"
  local run_sha="$2"
  local target_sha="$3"
  local tag="$4"
  local wf_ref="$5"
  local want_err="$6"
  local out_file="${WORK}/${name}.out"
  local err_file="${WORK}/${name}.err"
  : > "${out_file}"
  if RUN_SHA="${run_sha}" TARGET_SHA="${target_sha}" TAG="${tag}" \
       WORKFLOW_REF="${wf_ref}" TRUSTED_MAIN_REF="refs/remotes/origin/main" \
       REUSE_RUN_ID="999" REPO_DIR="${REPO}" GITHUB_OUTPUT="${out_file}" \
       bash "${SCRIPT}" 2>"${err_file}"; then
    fail "${name}: expected FAIL, but succeeded"
  fi
  if ! grep -qF "${want_err}" "${err_file}"; then
    cat "${err_file}" >&2
    fail "${name}: stderr missing '${want_err}'"
  fi
  PASS_COUNT=$((PASS_COUNT + 1))
}

# 1. Same SHA on refs/heads/main passes (no tag yet)
run_expect_pass "same-sha-on-main" "${C2}" "${C2}" "v0.4.8" "refs/heads/main" "0.4.8" "159.0.2"

# 2. Ancestor SHA on refs/heads/main passes even though HEAD (C2) changed engine-manifest.json;
#    manifest metadata MUST come from C1 (0.4.7 / 159.0.1), NOT HEAD!
run_expect_pass "ancestor-sha-with-head-manifest-drift" "${C1}" "${C2}" "v0.4.7" "refs/heads/main" "0.4.7" "159.0.1"

# 3. Diverged non-ancestor branch SHA is rejected
run_expect_fail "diverged-non-ancestor" "${D1}" "${C2}" "v0.4.7" "refs/heads/main" "is not an ancestor"

# 4. Non-main workflow_dispatch ref is rejected even when RUN_SHA is an ancestor of TARGET_SHA
run_expect_fail "non-main-dispatch-rejected" "${D1}" "${D2}" "v0.4.7" "refs/heads/feat/side" "non-main ref"

# 5. Side-branch commit that is an ancestor of TARGET_SHA (D2) but NOT an ancestor of trusted origin/main is rejected
run_expect_fail "not-ancestor-of-trusted-main" "${D1}" "${D2}" "v0.4.7" "refs/heads/main" "trusted main"

# 6. Descendant SHA (C2 is child of C1, not ancestor of C1) is rejected
run_expect_fail "descendant-rejected" "${C2}" "${C1}" "v0.4.8" "refs/heads/main" "is not an ancestor"

# 7. Unreachable commit SHA is rejected
run_expect_fail "unreachable-sha" "deadbeefdeadbeefdeadbeefdeadbeefdeadbeef" "${C2}" "v0.4.7" "refs/heads/main" "not a reachable commit"

# 8. Existing tag pointing to matching RUN_SHA passes
git -C "${REPO}" tag v0.4.7 "${C1}"
run_expect_pass "existing-tag-match" "${C1}" "${C2}" "v0.4.7" "refs/heads/main" "0.4.7" "159.0.1"

# 9. Existing tag pointing to a DIFFERENT commit rejects even if RUN_SHA is an ancestor of main
git -C "${REPO}" tag v0.4.8 "${C2}"
run_expect_fail "existing-tag-mismatch" "${C1}" "${C2}" "v0.4.8" "refs/heads/main" "does not match existing tag"

# 9b. Release execution surface diff guardrail between RUN_SHA and TARGET_SHA (HEAD)
# Seed baseline files on a clean branch rooted at C2 so each red/green case is tested in isolation.
git -C "${REPO}" checkout -q -b surf-base "${C2}"
mkdir -p "${REPO}/.github/workflows" "${REPO}/.github/scripts" \
  "${REPO}/.github/actions/setup-linux-pion" "${REPO}/.github/actions/setup-macos-pion" \
  "${REPO}/.github/actions/setup-win-pion" "${REPO}/.github/actions/setup-invar-deps" \
  "${REPO}/scripts/release" "${REPO}/updater/src" "${REPO}/ui/packages/zan_shell/src" \
  "${REPO}/installer/ui/src" "${REPO}/site/public/changelog" "${REPO}/docs"
printf 'name: Release Zan\n' > "${REPO}/.github/workflows/release.yml"
printf 'console.log("publish");\n' > "${REPO}/scripts/release/publish-r2-release.mjs"
printf 'console.log("test");\n' > "${REPO}/scripts/release/publish-r2-release.test.mjs"
printf 'export const state = 1;\n' > "${REPO}/scripts/release/r2-state.mjs"
printf 'export const s3 = 1;\n' > "${REPO}/scripts/release/r2-s3.mjs"
printf 'export const winPion = 1;\n' > "${REPO}/scripts/release/win-pion-build.mjs"
printf 'fn main() {}\n' > "${REPO}/updater/src/main.pion"
printf 'fn main() {}\n' > "${REPO}/ui/packages/zan_shell/src/main.pion"
printf 'fn main() {}\n' > "${REPO}/installer/ui/src/main.pion"
printf '# Changelog\n' > "${REPO}/CHANGELOG.md"
printf '<html></html>\n' > "${REPO}/site/public/changelog/index.html"
printf '#!/usr/bin/env bash\n' > "${REPO}/.github/scripts/verify-reuse-run-sha.sh"
printf '#!/usr/bin/env bash\n' > "${REPO}/.github/scripts/fetch-prebuilt-pion.sh"
printf '#!/usr/bin/env bash\n' > "${REPO}/.github/scripts/classify-ci-changes.sh"
printf 'name: setup-linux-pion\n' > "${REPO}/.github/actions/setup-linux-pion/action.yml"
printf 'name: setup-macos-pion\n' > "${REPO}/.github/actions/setup-macos-pion/action.yml"
printf 'name: setup-win-pion\n' > "${REPO}/.github/actions/setup-win-pion/action.yml"
printf 'name: setup-invar-deps\n' > "${REPO}/.github/actions/setup-invar-deps/action.yml"
printf 'PION_REV=1111111111111111111111111111111111111111\nINVAR_REV=2222222222222222222222222222222222222222\n' > "${REPO}/ui/deps.env"
git -C "${REPO}" add .
git -C "${REPO}" commit -q -m "seed release execution surfaces"
S0="$(git -C "${REPO}" rev-parse HEAD)"

test_surface_case() {
  local expect="$1"
  local cname="$2"
  local rel_path="$3"
  local new_content="$4"
  git -C "${REPO}" checkout -q -B "surf-${cname}" "${S0}"
  mkdir -p "$(dirname "${REPO}/${rel_path}")"
  printf '%s' "${new_content}" > "${REPO}/${rel_path}"
  git -C "${REPO}" add "${rel_path}"
  git -C "${REPO}" commit -q -m "mutate ${rel_path}"
  local head_sha
  head_sha="$(git -C "${REPO}" rev-parse HEAD)"
  git -C "${REPO}" update-ref refs/remotes/origin/main "${head_sha}"
  if [[ "${expect}" == "fail" ]]; then
    run_expect_fail "surface-red-${cname}" "${S0}" "${head_sha}" "v0.4.9" "refs/heads/main" "release execution surface changed"
    if ! grep -qF "${rel_path}" "${WORK}/surface-red-${cname}.err"; then
      cat "${WORK}/surface-red-${cname}.err" >&2
      fail "surface-red-${cname}: stderr missing changed path '${rel_path}'"
    fi
  else
    run_expect_pass "surface-green-${cname}" "${S0}" "${head_sha}" "v0.4.9" "refs/heads/main" "0.4.8" "159.0.2"
  fi
}

# Red cases: critical release execution surfaces MUST fail-closed
test_surface_case fail "release-yml" ".github/workflows/release.yml" $'name: Release Zan\n# changed\n'
test_surface_case fail "ci-yml" ".github/workflows/ci.yml" $'name: CI\n# changed\n'
test_surface_case fail "browser-desktops-yml" ".github/workflows/browser-desktops.yml" $'name: Browser Desktops\n# changed\n'
test_surface_case fail "workflow-test-sh" ".github/workflows/foo_test.sh" $'#!/usr/bin/env bash\nexit 0\n'
test_surface_case fail "workflow-test-mjs" ".github/workflows/x.test.mjs" $'export const x = 1;\n'
test_surface_case fail "publish-r2" "scripts/release/publish-r2-release.mjs" $'console.log("publish2");\n'
test_surface_case fail "r2-state" "scripts/release/r2-state.mjs" $'export const state = 2;\n'
test_surface_case fail "r2-s3" "scripts/release/r2-s3.mjs" $'export const s3 = 2;\n'
test_surface_case fail "win-pion-build" "scripts/release/win-pion-build.mjs" $'export const winPion = 2;\n'
test_surface_case fail "package-mac" "scripts/release/package-mac.mjs" $'export const pkgMac = 1;\n'
test_surface_case fail "package-win" "scripts/release/package-win.mjs" $'export const pkgWin = 1;\n'
test_surface_case fail "package-win-sfx" "scripts/release/package-win-sfx.mjs" $'export const pkgSfx = 1;\n'
test_surface_case fail "sign-win" "scripts/release/sign-win.mjs" $'export const signWin = 1;\n'
test_surface_case fail "win-signing-gate" "scripts/release/win-signing-gate.mjs" $'export const gate = 1;\n'
test_surface_case fail "notary-mac" "scripts/release/notary-mac.mjs" $'export const notary = 1;\n'
test_surface_case fail "provision-profile-mac" "scripts/release/provision-profile-mac.mjs" $'export const prof = 1;\n'
test_surface_case fail "configure-afk-signing" "scripts/release/configure-afk-signing.sh" $'#!/usr/bin/env bash\n'
test_surface_case fail "native-host-check" "scripts/release/native-host-check.mjs" $'export const host = 1;\n'
test_surface_case fail "version-metadata" "scripts/release/version-metadata.mjs" $'export const meta = 1;\n'
test_surface_case fail "mac-symbols" "scripts/release/mac-symbols.mjs" $'export const sym = 1;\n'
test_surface_case fail "upload-symbols" "scripts/release/upload-symbols.mjs" $'export const up = 1;\n'
test_surface_case fail "size-gate" "scripts/release/size-gate.mjs" $'export const size = 1;\n'
test_surface_case fail "win-pion-env" "scripts/release/win-pion-env.ps1" $'# env\n'
test_surface_case fail "pionc-resolve" "scripts/release/pionc-resolve.mjs" $'export const p = 1;\n'
test_surface_case fail "zan-launcher-mac" "scripts/release/zan-launcher-mac.c" $'int main(void) { return 0; }\n'
test_surface_case fail "entitlements-mac" "scripts/release/entitlements-mac.plist" $'<plist></plist>\n'
test_surface_case fail "entitlements-mac-browser" "scripts/release/entitlements-mac-browser.plist" $'<plist></plist>\n'
test_surface_case fail "entitlements-mac-test-plist" "scripts/release/entitlements-mac_test.plist" $'<plist></plist>\n'
test_surface_case fail "assets-car" "scripts/release/Assets.car" $'BOMStore\n'
test_surface_case fail "zan-icns" "scripts/release/zan.icns" $'icns\n'
test_surface_case fail "zan-ico" "scripts/release/zan.ico" $'ico\n'
test_surface_case fail "zan-icon-bundle" "scripts/release/Zan.icon/Assets/Cat.png" $'png\n'
test_surface_case fail "zan-icon-test-png" "scripts/release/Zan.icon/foo_test.png" $'png\n'
test_surface_case fail "win-icon-asset" "scripts/release/win-icon/CatHead.png" $'png\n'
test_surface_case fail "generate-mac-icon" "scripts/release/generate-mac-icon.swift" $'// swift\n'
test_surface_case fail "generate-win-icon" "scripts/release/generate-win-icon.py" $'# py\n'
test_surface_case fail "engine-zan-gpu-api-h" "engine/overlay/gpu/ipc/service/zan/zan_gpu_api.h" $'#pragma once\n'
test_surface_case fail "engine-zan-remote-api-h" "engine/overlay/chrome/browser/ui/zan/zan_remote_api.h" $'#pragma once\n'
test_surface_case fail "engine-zan-remote-win-api-h" "engine/overlay/chrome/browser/ui/zan/zan_remote_win_api.h" $'#pragma once\n'
test_surface_case fail "engine-zan-diag-abi-h" "engine/overlay/chrome/browser/ui/zan/zan_diag_abi.h" $'#pragma once\n'
test_surface_case fail "engine-zan-invar-abi-h" "engine/overlay/chrome/browser/ui/zan/zan_invar_abi.h" $'#pragma once\n'
test_surface_case fail "engine-zan-drm-webview-api-h" "engine/overlay/chrome/browser/ui/zan/zan_drm_webview_api.h" $'#pragma once\n'
test_surface_case fail "engine-sync-engine-mjs" "engine/scripts/sync-engine.mjs" $'export const sync = 1;\n'
test_surface_case fail "engine-build-id-mjs" "engine/scripts/engine-build-id.mjs" $'export const id = 1;\n'
test_surface_case fail "engine-gen-args-mjs" "engine/scripts/gen-args.mjs" $'export const args = 1;\n'
test_surface_case fail "engine-drift-mjs" "engine/scripts/engine-drift.mjs" $'export const drift = 1;\n'
test_surface_case fail "check-changelog-drift" "scripts/release/check-changelog-drift.mjs" $'export const d = 1;\n'
test_surface_case fail "check-chromium-channel" "scripts/release/check-chromium-channel.mjs" $'export const c = 1;\n'
test_surface_case fail "verify-extended-smoke-gate" "scripts/release/verify-extended-smoke-gate.mjs" $'export const g = 1;\n'
test_surface_case fail "updater" "updater/src/main.pion" $'fn main() { 1 }\n'
test_surface_case fail "ui-packages" "ui/packages/zan_shell/src/main.pion" $'fn main() { 1 }\n'
test_surface_case fail "ui-native-c" "ui/native/foo.c" $'int foo(void) { return 1; }\n'
test_surface_case fail "ui-native-nested" "ui/native/nested/bar.h" $'#pragma once\n'
test_surface_case fail "ui-native-test-dir-prod" "ui/native/foo_test.d/prod.c" $'int prod(void) { return 1; }\n'
test_surface_case fail "build-mac-gpu" "ui/scripts/build-mac-gpu.sh" $'#!/usr/bin/env bash\n'
test_surface_case fail "build-mac-remote" "ui/scripts/build-mac-remote.sh" $'#!/usr/bin/env bash\n'
test_surface_case fail "build-win-gpu" "ui/scripts/build-win-gpu.py" $'# py\n'
test_surface_case fail "build-win-remote" "ui/scripts/build-win-remote.py" $'# py\n'
test_surface_case fail "remote-cc" "ui/scripts/remote-cc" $'#!/usr/bin/env sh\n'
test_surface_case fail "cpp-host-harness" "ui/scripts/cpp_host_harness.py" $'# py\n'
test_surface_case fail "win-subprocess" "ui/scripts/win_subprocess.py" $'# py\n'
test_surface_case fail "fetch-deps" "ui/scripts/fetch-deps.sh" $'#!/usr/bin/env bash\n'
test_surface_case fail "deps-icons" "ui/scripts/deps-icons.sh" $'#!/usr/bin/env bash\n'
test_surface_case fail "gen-icon-pack" "ui/scripts/gen_icon_pack.py" $'# py\n'
test_surface_case fail "icon-map" "ui/scripts/icon_map.txt" $'home\n'
test_surface_case fail "icon-pack-invar-icons" "ui/scripts/icon_pack_invar_icons/pack.pion.in" $'// pack\n'
test_surface_case fail "icon-pack-invar-icons-test-svg" "ui/scripts/icon_pack_invar_icons/foo_test.svg" $'<svg></svg>\n'
test_surface_case fail "icon-pack-empty" "ui/scripts/icon_pack_empty/pack.pion.in" $'// pack\n'
test_surface_case fail "verify-native-ui" "ui/scripts/verify-native-ui.sh" $'#!/usr/bin/env bash\n'
test_surface_case fail "installer" "installer/ui/src/main.pion" $'fn main() { 1 }\n'
test_surface_case fail "changelog" "CHANGELOG.md" $'# Changelog\n- v0.4.9\n'
test_surface_case fail "site-changelog" "site/public/changelog/index.html" $'<html>v0.4.9</html>\n'
test_surface_case fail "verify-script" ".github/scripts/verify-reuse-run-sha.sh" $'#!/usr/bin/env bash\n# changed\n'
test_surface_case fail "fetch-prebuilt-pion" ".github/scripts/fetch-prebuilt-pion.sh" $'#!/usr/bin/env bash\n# changed\n'
test_surface_case fail "browser-desktops" ".github/scripts/browser_desktops.py" $'# py\n'
test_surface_case fail "ensure-win-unzip" ".github/scripts/ensure-win-unzip.sh" $'#!/usr/bin/env bash\n'
test_surface_case fail "setup-linux-pion" ".github/actions/setup-linux-pion/action.yml" $'name: setup-linux-pion\n# changed\n'
test_surface_case fail "setup-macos-pion" ".github/actions/setup-macos-pion/action.yml" $'name: setup-macos-pion\n# changed\n'
test_surface_case fail "setup-win-pion" ".github/actions/setup-win-pion/action.yml" $'name: setup-win-pion\n# changed\n'
test_surface_case fail "setup-invar-deps" ".github/actions/setup-invar-deps/action.yml" $'name: setup-invar-deps\n# changed\n'
test_surface_case fail "ui-pion-rev" "ui/deps.env" $'PION_REV=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\nINVAR_REV=2222222222222222222222222222222222222222\n'
test_surface_case fail "ui-pion-rev-override-last-line" "ui/deps.env" $'PION_REV=1111111111111111111111111111111111111111\nINVAR_REV=2222222222222222222222222222222222222222\nPION_REV=eeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeeee\n'
test_surface_case fail "ui-invar-rev" "ui/deps.env" $'PION_REV=1111111111111111111111111111111111111111\nINVAR_REV=cccccccccccccccccccccccccccccccccccccccc\n'
test_surface_case fail "ui-invar-rev-override-last-line" "ui/deps.env" $'PION_REV=1111111111111111111111111111111111111111\nINVAR_REV=2222222222222222222222222222222222222222\nINVAR_REV=dddddddddddddddddddddddddddddddddddddddd\n'

# Red case: pure rename moving a file out of updater/ must be caught (--no-renames)
git -C "${REPO}" checkout -q -B "surf-updater-rename" "${S0}"
git -C "${REPO}" mv "updater/src/main.pion" "docs/moved-main.pion"
git -C "${REPO}" commit -q -m "rename file out of updater/"
RENAME_SHA="$(git -C "${REPO}" rev-parse HEAD)"
git -C "${REPO}" update-ref refs/remotes/origin/main "${RENAME_SHA}"
run_expect_fail "surface-red-updater-rename" "${S0}" "${RENAME_SHA}" "v0.4.9" "refs/heads/main" "release execution surface changed"

# Green cases: non-release-execution changes MUST NOT be falsely blocked
test_surface_case pass "classify-ci" ".github/scripts/classify-ci-changes.sh" $'#!/usr/bin/env bash\n# unrelated ci change\n'
test_surface_case pass "ui-deps-comment-only" "ui/deps.env" $'# comment only\nPION_REV=1111111111111111111111111111111111111111\nINVAR_REV=2222222222222222222222222222222222222222\n'
test_surface_case pass "test-mjs" "scripts/release/publish-r2-release.test.mjs" $'console.log("test2");\n'
test_surface_case pass "docs-policy" "docs/release-policy.md" $'# Release Policy\n'
test_surface_case pass "release-cut" "scripts/release/release-cut.mjs" $'export const cut = 1;\n'
test_surface_case pass "release-cut-test" "scripts/release/release-cut.test.mjs" $'export const t = 1;\n'
test_surface_case pass "package-win-sfx-test" "scripts/release/package-win-sfx.test.mjs" $'export const t = 1;\n'
test_surface_case pass "mac-upgrade-drill" "scripts/release/mac_real_upgrade_drill.py" $'# drill\n'
test_surface_case pass "test-mac-upgrade-drill" "scripts/release/test_mac_real_upgrade_drill.py" $'# test\n'
test_surface_case pass "engine-freeze" "scripts/release/engine-freeze.mjs" $'export const f = 1;\n'
test_surface_case pass "ui-policy-test-cc" "ui/scripts/foo_policy_test.cc" $'int main() { return 0; }\n'
test_surface_case pass "ui-real-browser-profiles" "ui/scripts/real_browser/profiles.py" $'# profiles\n'
test_surface_case pass "ui-pkg-unit-test" "ui/packages/zan_shell/src/foo_test.pion" $'fn test_foo() {}\n'

git -C "${REPO}" checkout -q main
git -C "${REPO}" update-ref refs/remotes/origin/main "${C2}"

# 10. Fail-closed artifact zip digest verification
ZIP_FIXTURE="${WORK}/artifact.zip"
printf 'fake-zip-bytes-for-digest-check\n' > "${ZIP_FIXTURE}"
if command -v sha256sum >/dev/null 2>&1; then
  GOOD_HEX="$(sha256sum "${ZIP_FIXTURE}" | awk '{print $1}')"
else
  GOOD_HEX="$(shasum -a 256 "${ZIP_FIXTURE}" | awk '{print $1}')"
fi
BAD_HEX="0000000000000000000000000000000000000000000000000000000000000000"

bash "${SCRIPT}" --verify-zip-digest "zan-release-darwin-arm64" "123" "sha256:${GOOD_HEX}" "${ZIP_FIXTURE}"
PASS_COUNT=$((PASS_COUNT + 1))

for bad_case in \
  "missing-digest::missing or unsupported zip digest" \
  "unrecognized-algo:sha512:${GOOD_HEX}${GOOD_HEX}:missing or unsupported zip digest" \
  "malformed-hex:sha256:not-a-valid-hex:missing or unsupported zip digest" \
  "digest-mismatch:sha256:${BAD_HEX}:zip digest mismatch"; do
  cname="${bad_case%%:*}"
  rest="${bad_case#*:}"
  cdigest="${rest%:*}"
  cwant="${bad_case##*:}"
  if bash "${SCRIPT}" --verify-zip-digest "zan-release-darwin-arm64" "123" "${cdigest}" "${ZIP_FIXTURE}" 2>"${WORK}/${cname}.err"; then
    fail "zip-digest (${cname}): expected FAIL, but succeeded"
  fi
  if ! grep -qF "${cwant}" "${WORK}/${cname}.err"; then
    cat "${WORK}/${cname}.err" >&2
    fail "zip-digest (${cname}): stderr missing '${cwant}'"
  fi
  PASS_COUNT=$((PASS_COUNT + 1))
done

# 11. Verify release.yml retains all security invariants and uses fail-closed helpers
python3 - "${RELEASE_YML}" <<'PY'
import json, os, re, subprocess, sys, tempfile, textwrap
text = open(sys.argv[1], encoding="utf-8").read()
publish_block = text.split("\n  publish-release:\n", 1)[1]
for required in ("Notarize Zan.app", "Notarize Zan.dmg", "Staple and verify Zan.dmg",
                 "Import AFK Developer ID signing keychain", "verify-reuse-run-sha.sh",
                 'git show "${ARTIFACT_SHA}:engine-manifest.json"', '--engine-manifest "${MANIFEST_PATH}"',
                 'browser_desktops.py stage "$SOURCE_RUN" "$SOURCE_ATTEMPT"', 'TRUSTED_MAIN_REF="refs/remotes/origin/main"',
                 'select(.status == "completed" and .conclusion == "success") | .run_attempt'):
    if required not in text:
        sys.exit(f"release.yml missing {required}")
publish_header, steps = publish_block.split("\n    steps:\n", 1)
required_jobs = ("test-updater", "native-ui-offline", "macos-arm64", "windows-x64", "browser-mac", "browser-win")
dependencies = re.search(r"(?m)^    needs: \[(.*)\]$", publish_header).group(1).split(", ")
condition = " ".join(publish_header.split("\n    if:", 1)[1].split("\n    concurrency:", 1)[0].split())
success = " && ".join(f"needs.{job}.result == 'success'" for job in required_jobs)
publish_input = re.split(r"\n      \w+:", text.split("\n      publish_release:", 1)[1], 1)[0]
for gate, actual, expected in (
    ("publish dependencies", set(dependencies), {"resolve-version", *required_jobs}),
    ("fresh build", condition.endswith(f"({success})) " + "}}"), True),
    ("publish opt-in", re.findall(r"(?m)^        default: (.+)$", publish_input), ["false"]),
    ("dispatch ref", re.findall(r'(?m)^ +WORKFLOW_REF="([^"]+)"', steps), ["${GITHUB_REF}"]),
    ("release provenance", re.findall(r"(?m)^ +ARTIFACT_SHA: (.+)$", steps), ["${{ steps.reuse.outputs.artifact_sha || github.sha }}"] * 4),
):
    if actual != expected:
        sys.exit(f"release.yml {gate}: expected {expected}, got {actual}")
if "actions: write" not in publish_header:
    sys.exit("upgrade drill dispatch needs actions: write")
drill_step_block = steps.split("Trigger N-1 -> N dual-platform real upgrade drills\n", 1)[1].split("\n      - name: ", 1)[0]
if "continue-on-error: true" not in drill_step_block or "timeout-minutes: 2" not in drill_step_block:
    sys.exit("upgrade drills must be bounded and non-blocking")
# Run the whole step against publish summaries with gh stubbed: what each drill is dispatched with, and the step's exit.
drill_script = textwrap.dedent(drill_step_block.split("        run: |\n", 1)[1])
ok = {"darwin-arm64": {"0.5.23": "published", "0.5.22": "too-large"}, "win32-x64": {"0.5.23": "published"}}
def outcomes(mac="published", win="published"):
    return {"deltaOutcomes": {"darwin-arm64": {**ok["darwin-arm64"], "0.5.23": mac}, "win32-x64": {"0.5.23": win}}}
for summary, want_mac, want_win, want_rc in (
    (outcomes(), "false", "false", 0),
    # Left out on purpose for the install the drill runs: that platform's drill alone accepts the full package.
    (outcomes(win="too-large"), "false", "true", 0),
    (outcomes(win="published-not-for-drill"), "false", "true", 0),
    (outcomes(win="layout-change"), "false", "true", 0),
    (outcomes(mac="too-large"), "true", "false", 0),
    (outcomes(mac="too-large", win="too-large"), "true", "true", 0),
    # Could not be built, or an outcome this step does not know: the delta is still demanded and the step fails.
    (outcomes(win="failed"), "false", "false", 1),
    (outcomes(mac="failed", win="too-large"), "false", "true", 1),
    (outcomes(win="skipped"), "false", "false", 1),
    # A summary that does not say.
    ({"deltaBases": ["0.5.23"]}, "false", "false", 1),
    ({"deltaOutcomes": None}, "false", "false", 1),
    ({"deltaOutcomes": {"darwin-arm64": {"0.5.23": "too-large"}}}, "true", "false", 1),
    ({"deltaOutcomes": {"darwin-arm64": {"0.5.22": "too-large"}, "win32-x64": {"0.5.23": None}}}, "false", "false", 1),
):
    with tempfile.TemporaryDirectory() as stub:
        calls = os.path.join(stub, "calls")
        for name, body in (("gh", f'printf \'%s\\n\' "$*" >> "{calls}"'), ("timeout", 'shift; exec "$@"')):
            with open(os.path.join(stub, name), "w") as f:
                f.write(f"#!/bin/sh\n{body}\n")
            os.chmod(os.path.join(stub, name), 0o755)
        summary_path = os.path.join(stub, "summary.json")
        with open(summary_path, "w") as f:
            json.dump({"previousVersion": "0.5.23", **summary}, f)
        chk = subprocess.run(
            ["bash", "-c", drill_script],
            capture_output=True,
            text=True,
            env={**os.environ, "PATH": stub + os.pathsep + os.environ["PATH"], "VER": "0.5.24", "SUMMARY_FILE": summary_path},
        )
        got = open(calls).read().splitlines() if os.path.exists(calls) else []
    common = "--ref main -f base_version=0.5.23 -f target_version=0.5.24 -f feed_base_url=https://zan.bz/r -f allow_full_fallback="
    want = [
        f"workflow run mac-real-upgrade-drill.yml {common}{want_mac}",
        f"workflow run win-adr010-upgrade-drill.yml {common}{want_win}",
    ]
    if got != want or chk.returncode != want_rc:
        sys.exit(f"release.yml drill dispatch for {summary!r}: got {got!r} rc={chk.returncode} {chk.stderr.strip()}, want {want!r} rc={want_rc}")
semver_m = re.search(r"(?m)^\s*SEMVER_RE='([^']+)'$", drill_step_block)
if not semver_m:
    sys.exit("release.yml upgrade drill step missing SEMVER_RE")
semver_re = semver_m.group(1)
for ver, want_ok in (("0.5.17", True), ("0.5.18-rc.1", True), ("0.5.18-0a", True),
                     ("01.2.3", False), ("0.5.17-rc..1", False), ("0.5.17-01", False)):
    got_ok = subprocess.run(["bash", "-c", '[[ "$1" =~ $2 ]]', "_", ver, semver_re]).returncode == 0
    if got_ok != want_ok:
        sys.exit(f"release.yml SEMVER_RE mismatch for {ver!r}: got {got_ok}, want {want_ok}")
if 'diff -u <(git show "${RUN_SHA}:engine-manifest.json") engine-manifest.json' in text:
    sys.exit("release.yml must not require HEAD engine-manifest.json to equal RUN_SHA")
if 'if [[ "${art_digest}" == sha256:* ]]; then' in text:
    sys.exit("release.yml must not silently skip missing/non-sha256 artifact digests")
for job in ("macos-arm64", "windows-x64"):
    marker = f"\n  {job}:\n"
    if marker not in text:
        sys.exit(f"release.yml missing job {job}")
    block = text.split(marker, 1)[1].split("\n    steps:\n", 1)[0]
    if "\n    needs: [resolve-version]\n" not in block:
        sys.exit(f"release.yml {job} must start directly after resolve-version (4-way parallel dry-run)")

# Verify reuse_run_id REQ_JOB loop matches actual job names in release.yml verbatim and rejects bad conclusions.

def extract_job_name(job_id):
    marker = f"\n  {job_id}:\n"
    if marker not in text:
        sys.exit(f"release.yml missing job {job_id}")
    block = text.split(marker, 1)[1].split("\n    steps:\n", 1)[0]
    m = re.search(r"(?m)^    name: (.+)$", block)
    if not m:
        sys.exit(f"release.yml job {job_id} missing name")
    return m.group(1).strip()

expected_req_jobs = [extract_job_name(job) for job in ("test-updater", "native-ui-offline", "macos-arm64", "windows-x64")]
loop_m = re.search(r"(?ms)(          for REQ_JOB in \\\n.*?          done\n)", text)
if not loop_m:
    sys.exit("release.yml missing REQ_JOB loop in Verify prior release run")
loop_block = textwrap.dedent(loop_m.group(1))
header = loop_block.split("; do", 1)[0]
listed_req_jobs = re.findall(r'"([^"]+)"', header)
if listed_req_jobs != expected_req_jobs:
    sys.exit(f"release.yml REQ_JOB list mismatch: {listed_req_jobs!r} != {expected_req_jobs!r}")

def run_req_job_loop(jobs_payload):
    script = "set -euo pipefail\n" + loop_block
    env = {"PATH": os.environ.get("PATH", "/usr/bin:/bin"), "JOBS_JSON": json.dumps({"jobs": jobs_payload}), "REUSE_RUN_ID": "999", "RUN_ATTEMPT": "1"}
    return subprocess.run(["bash", "-c", script], env=env, capture_output=True, text=True)

base_jobs = [{"name": n, "conclusion": "success"} for n in expected_req_jobs]
ok_res = run_req_job_loop(base_jobs)
if ok_res.returncode != 0:
    sys.exit(f"REQ_JOB loop rejected all-success jobs: {ok_res.stderr}")

offline_name = expected_req_jobs[1]
negative_cases = [("missing", base_jobs[:1] + base_jobs[2:]), ("duplicate", base_jobs + [base_jobs[1]])]
for status in ("failure", "cancelled", "skipped"):
    negative_cases.append((status, [base_jobs[0], {**base_jobs[1], "conclusion": status}, *base_jobs[2:]]))
for label, payload in negative_cases:
    res = run_req_job_loop(payload)
    if res.returncode == 0:
        sys.exit(f"REQ_JOB loop unexpectedly accepted negative case '{label}'")
    if offline_name not in res.stderr:
        sys.exit(f"REQ_JOB loop negative case '{label}' missing job name in stderr: {res.stderr!r}")

# Structured YAML extraction + behavioral tests for release.yml expected_sha guard and Clear ZAN_RELEASE_PUBLISH_LOCK step.
import yaml
wf = yaml.safe_load(text)
on_cfg = wf.get("on") if "on" in wf else wf.get(True)
if not isinstance(on_cfg, dict) or "workflow_dispatch" not in on_cfg or "push" in on_cfg:
    sys.exit(f"release.yml must trigger only via workflow_dispatch (no push.tags trigger that re-runs on manual tag backfill): {list((on_cfg or {}).keys())!r}")
wd_inputs = (on_cfg or {}).get("workflow_dispatch", {}).get("inputs", {})
if "expected_sha" not in wd_inputs or wd_inputs["expected_sha"].get("default") != "":
    sys.exit(f"release.yml workflow_dispatch.inputs.expected_sha missing or non-empty default: {wd_inputs.get('expected_sha')!r}")

def find_step(job_id, step_name):
    for s in wf["jobs"][job_id]["steps"]:
        if isinstance(s, dict) and s.get("name") == step_name:
            return s
    sys.exit(f"release.yml job '{job_id}' missing step '{step_name}'")

# Behavioral test: run publish-release's actual tag-precheck, R2-publish, and tag-ensure steps in YAML order
# with mock git/node/gh, and verify post-publish win-release-verify failure does not block pages.yml dispatch.
pub_steps = [s for s in wf["jobs"]["publish-release"]["steps"] if isinstance(s, dict)]
tag_pipeline_names = {
    "Verify existing Git tag (if any)",
    "Publish R2 release artifacts, .zdelta patches & signed latest.json",
    "Ensure Git tag v<version>",
}
tag_pipeline = [s for s in pub_steps if s.get("name") in tag_pipeline_names]
if len(tag_pipeline) != 3:
    sys.exit(f"release.yml publish-release missing tag/R2 pipeline steps: {[s.get('name') for s in tag_pipeline]!r}")

def run_tag_pipeline(*, remote_tag_sha="", local_tag_sha="", r2_rc=0):
    with tempfile.TemporaryDirectory() as td:
        calls_file = os.path.join(td, "calls.log")
        bin_dir = os.path.join(td, "bin")
        os.makedirs(bin_dir)
        with open(os.path.join(bin_dir, "git"), "w") as f:
            f.write(
                "#!/bin/sh\n"
                f'printf \'git %s\\n\' "$*" >> "{calls_file}"\n'
                'if [ "$1" = "ls-remote" ]; then\n'
                + (f'  printf \'%s\\trefs/tags/v0.6.8\\n\' "{remote_tag_sha}"\n' if remote_tag_sha else "")
                + '  exit 0\nfi\n'
                'if [ "$1" = "rev-parse" ]; then\n'
                + (
                    f'  if [ "$2" = "-q" ]; then printf \'%s\\n\' "{local_tag_sha}"; exit 0; fi\n'
                    f'  printf \'%s\\n\' "{local_tag_sha}"; exit 0\n'
                    if local_tag_sha
                    else "  exit 1\n"
                )
                + 'fi\n'
                'if [ "$1" = "show" ]; then printf \'{}\'; exit 0; fi\n'
                'exit 1\n'
            )
        with open(os.path.join(bin_dir, "node"), "w") as f:
            f.write(f"#!/bin/sh\nprintf 'node %s\\n' \"$*\" >> \"{calls_file}\"\nexit {r2_rc}\n")
        with open(os.path.join(bin_dir, "gh"), "w") as f:
            f.write(f"#!/bin/sh\nprintf 'gh %s\\n' \"$*\" >> \"{calls_file}\"\nexit 0\n")
        for tool in ("git", "node", "gh"):
            os.chmod(os.path.join(bin_dir, tool), 0o755)
        env = {
            **os.environ,
            "PATH": bin_dir + os.pathsep + os.environ["PATH"],
            "RUNNER_TEMP": td,
            "GITHUB_REPOSITORY": "AFK-surf/zan",
            "TAG": "v0.6.8",
            "VER": "0.6.8",
            "ARTIFACT_SHA": "a" * 40,
            "ROLLOUT_PERCENT": "100",
        }
        last_rc = 0
        for step in tag_pipeline:
            res = subprocess.run(["bash", "-c", step["run"]], cwd=td, capture_output=True, text=True, env=env)
            last_rc = res.returncode
            if last_rc != 0:
                break
        calls = open(calls_file).read().splitlines() if os.path.exists(calls_file) else []
        return last_rc, calls

# 1) Conflicting remote tag aborts before R2 publish is ever called.
rc, calls = run_tag_pipeline(remote_tag_sha="b" * 40, r2_rc=0)
if rc == 0 or any(c.startswith("node ") or c.startswith("gh ") for c in calls):
    sys.exit(f"conflicting remote tag must abort before R2 publish: rc={rc} calls={calls!r}")

# 2) Remote tag matches A, but local tag points to B -> precheck still aborts before R2 publish.
rc, calls = run_tag_pipeline(remote_tag_sha="a" * 40, local_tag_sha="b" * 40, r2_rc=0)
if rc == 0 or any(c.startswith("node ") or c.startswith("gh ") for c in calls):
    sys.exit(f"conflicting local tag must abort before R2 publish even when remote matches: rc={rc} calls={calls!r}")

# 3) R2 publish failure does not create a remote tag.
rc, calls = run_tag_pipeline(remote_tag_sha="", r2_rc=1)
if rc == 0 or not any("publish-r2-release.mjs" in c for c in calls) or any(c.startswith("gh ") for c in calls):
    sys.exit(f"failed R2 publish must not create Git tag: rc={rc} calls={calls!r}")

# 4) R2 publish success creates the Git tag for the exact ARTIFACT_SHA.
rc, calls = run_tag_pipeline(remote_tag_sha="", r2_rc=0)
want_tag_call = f"gh api -X POST repos/AFK-surf/zan/git/refs -f ref=refs/tags/v0.6.8 -f sha={'a' * 40}"
if rc != 0 or want_tag_call not in calls:
    sys.exit(f"successful R2 publish must create exact Git tag: rc={rc} calls={calls!r}")

# 5) Remote tag absent while local tag already points to A -> Ensure still creates remote tag via gh.
rc, calls = run_tag_pipeline(remote_tag_sha="", local_tag_sha="a" * 40, r2_rc=0)
if rc != 0 or want_tag_call not in calls:
    sys.exit(f"local-only matching tag must not skip remote tag creation: rc={rc} calls={calls!r}")

# 6) Ensure step: git ls-remote failing (128) on first query fails closed with 0 gh calls,
#    and failing (128) on post-POST race re-check fails closed without printing a blind POST recovery command.
ensure_tag_step = find_step("publish-release", "Ensure Git tag v<version>")
def run_ensure_tag_step(*, ls_remote_rcs, gh_rc=0):
    with tempfile.TemporaryDirectory() as td:
        calls_file = os.path.join(td, "calls.log")
        counter_file = os.path.join(td, "ls_count")
        bin_dir = os.path.join(td, "bin")
        os.makedirs(bin_dir)
        rc_cases = "\n".join(f'  {idx}) exit {rc} ;;' for idx, rc in enumerate(ls_remote_rcs, start=1))
        with open(os.path.join(bin_dir, "git"), "w") as f:
            f.write(
                "#!/bin/sh\n"
                f'printf \'git %s\\n\' "$*" >> "{calls_file}"\n'
                'if [ "$1" = "ls-remote" ]; then\n'
                f'  n=$(cat "{counter_file}" 2>/dev/null || echo 0)\n'
                '  n=$((n + 1))\n'
                f'  printf \'%s\' "$n" > "{counter_file}"\n'
                '  case "$n" in\n'
                f'{rc_cases}\n'
                '  esac\n'
                '  exit 0\n'
                'fi\n'
                'exit 1\n'
            )
        with open(os.path.join(bin_dir, "gh"), "w") as f:
            f.write(f'#!/bin/sh\nprintf \'gh %s\\n\' "$*" >> "{calls_file}"\necho "HTTP 502" >&2\nexit {gh_rc}\n')
        for tool in ("git", "gh"):
            os.chmod(os.path.join(bin_dir, tool), 0o755)
        env = {
            **os.environ,
            "PATH": bin_dir + os.pathsep + os.environ["PATH"],
            "GITHUB_REPOSITORY": "AFK-surf/zan",
            "TAG": "v0.6.8",
            "ARTIFACT_SHA": "a" * 40,
        }
        res = subprocess.run(["bash", "-c", ensure_tag_step["run"]], cwd=td, capture_output=True, text=True, env=env)
        calls = open(calls_file).read().splitlines() if os.path.exists(calls_file) else []
        return res.returncode, res.stderr, calls

rc, err, calls = run_ensure_tag_step(ls_remote_rcs=[128], gh_rc=0)
if rc == 0 or any(c.startswith("gh ") for c in calls) or "verify remote state" not in err:
    sys.exit(f"Ensure step must fail closed with 0 gh calls when initial ls-remote exits 128: rc={rc} calls={calls!r} err={err!r}")

rc, err, calls = run_ensure_tag_step(ls_remote_rcs=[0, 128], gh_rc=1)
if rc == 0 or "verify remote state" not in err or "Recovery (R2 already published" in err:
    sys.exit(f"Ensure step must fail closed without blind POST recovery when race re-check ls-remote exits 128: rc={rc} calls={calls!r} err={err!r}")

rc, err, calls = run_ensure_tag_step(ls_remote_rcs=[0, 0], gh_rc=1)
if rc == 0 or "do NOT re-dispatch release.yml" not in err:
    sys.exit(f"Ensure step must exit non-zero and warn not to re-dispatch release.yml on POST failure: rc={rc} err={err!r}")
if ensure_tag_step.get("continue-on-error") is True:
    sys.exit("Ensure Git tag v<version> must not set continue-on-error: true (run must turn red when tag creation fails)")

r2_publish_step = find_step("publish-release", "Publish R2 release artifacts, .zdelta patches & signed latest.json")
if r2_publish_step.get("id") != "r2_publish":
    sys.exit(f"Publish R2 step must have id: r2_publish, got {r2_publish_step.get('id')!r}")

want_post_r2_if = "${{ always() && !cancelled() && steps.r2_publish.outcome == 'success' && inputs.publish_release == true }}"
for post_name in (
    "Clear ZAN_RELEASE_PUBLISH_LOCK after publish",
    "Trigger N-1 -> N dual-platform real upgrade drills",
    "Trigger Windows signed release package verify",
    "Trigger website deploy",
):
    post_step = find_step("publish-release", post_name)
    if post_step.get("if") != want_post_r2_if:
        sys.exit(f"post-R2 step '{post_name}' if: mismatch:\n  got:  {post_step.get('if')!r}\n  want: {want_post_r2_if!r}")

# 4) Post-publish win-release-verify dispatch failure still allows pages.yml dispatch to run.
dispatch_names = {"Trigger Windows signed release package verify", "Trigger website deploy"}
dispatch_steps = [s for s in pub_steps if s.get("name") in dispatch_names]
if len(dispatch_steps) != 2:
    sys.exit(f"release.yml publish-release missing post-publish dispatch steps: {[s.get('name') for s in dispatch_steps]!r}")
with tempfile.TemporaryDirectory() as td:
    calls_file = os.path.join(td, "dispatch.log")
    bin_dir = os.path.join(td, "bin")
    os.makedirs(bin_dir)
    with open(os.path.join(bin_dir, "timeout"), "w") as f:
        f.write("#!/bin/sh\nshift\nexec \"$@\"\n")
    with open(os.path.join(bin_dir, "gh"), "w") as f:
        f.write(
            "#!/bin/sh\n"
            f'printf \'%s\\n\' "$*" >> "{calls_file}"\n'
            'if [ "$3" = "win-release-verify.yml" ]; then exit 1; fi\n'
            'exit 0\n'
        )
    for tool in ("timeout", "gh"):
        os.chmod(os.path.join(bin_dir, tool), 0o755)
    env = {**os.environ, "PATH": bin_dir + os.pathsep + os.environ["PATH"], "VER": "0.6.8"}
    for step in dispatch_steps:
        res = subprocess.run(["bash", "-c", step["run"]], cwd=td, capture_output=True, text=True, env=env)
        if res.returncode != 0 and step.get("continue-on-error") is not True:
            sys.exit(f"post-publish dispatch step '{step.get('name')}' unexpectedly aborted pipeline: rc={res.returncode}")
    dcalls = open(calls_file).read().splitlines() if os.path.exists(calls_file) else []
    if not any("win-release-verify.yml" in c and "run_crash_probe=false" in c for c in dcalls) or not any("pages.yml" in c and "expected_version=0.6.8" in c for c in dcalls):
        sys.exit(f"post-publish dispatch behavioral test failed: calls={dcalls!r}")

ver_step = find_step("resolve-version", "Resolve & validate version")
ver_env = ver_step.get("env") or {}
if ver_env.get("INPUT_EXPECTED_SHA") != "${{ inputs.expected_sha }}" or ver_env.get("CURRENT_SHA") != "${{ github.sha }}":
    sys.exit(f"release.yml resolve-version env missing expected_sha/github.sha wiring: {ver_env!r}")
ver_script = ver_step["run"]
sha_a = "a" * 40
sha_b = "b" * 40
for label, expected_sha, cur_sha, reuse_id, want_rc, want_err in (
    ("match", sha_a, sha_a, "", 0, ""),
    ("drift-a-to-b", sha_a, sha_b, "", 1, f"expected_sha is {sha_a}"),
    ("malformed-sha", "A" * 40, sha_a, "", 1, "invalid expected_sha"),
    ("empty-manual-compat", "", sha_b, "", 0, ""),
    ("reuse-ignores-expected-sha", sha_a, sha_b, "99999", 0, ""),
):
    with tempfile.TemporaryDirectory() as td:
        gh_out = os.path.join(td, "gh_out")
        stub_dir = os.path.join(td, "bin")
        os.makedirs(stub_dir)
        with open(os.path.join(td, "engine-manifest.json"), "w") as f:
            json.dump({"appVersion": "0.6.5"}, f)
        gh_stub = os.path.join(stub_dir, "gh")
        with open(gh_stub, "w") as f:
            f.write(f"#!/bin/sh\necho '{sha_a}'\n")
        os.chmod(gh_stub, 0o755)
        chk = subprocess.run(
            ["bash", "-c", ver_script],
            cwd=td,
            capture_output=True,
            text=True,
            env={
                **os.environ,
                "PATH": stub_dir + os.pathsep + os.environ["PATH"],
                "GITHUB_EVENT_NAME": "workflow_dispatch",
                "GITHUB_REF_TYPE": "branch",
                "GITHUB_REF_NAME": "main",
                "GITHUB_REPOSITORY": "AFK-surf/zan",
                "GITHUB_OUTPUT": gh_out,
                "INPUT_VERSION": "0.6.5",
                "INPUT_PUBLISH": "true" if reuse_id else "false",
                "INPUT_REUSE_RUN_ID": reuse_id,
                "INPUT_EXPECTED_SHA": expected_sha,
                "INPUT_ROLLOUT_PERCENT": "100",
                "CURRENT_SHA": cur_sha,
            },
        )
        if chk.returncode != want_rc or (want_err and want_err not in chk.stderr):
            sys.exit(
                f"release.yml expected_sha case '{label}': rc={chk.returncode} want_rc={want_rc} "
                f"stderr={chk.stderr!r} stdout={chk.stdout!r}"
            )

clear_step = find_step("publish-release", "Clear ZAN_RELEASE_PUBLISH_LOCK after publish")
if clear_step.get("continue-on-error") is not True or clear_step.get("timeout-minutes") != 1:
    sys.exit("release.yml clear publish lock step must be bounded (timeout-minutes: 1) and non-blocking (continue-on-error: true)")
clear_env = clear_step.get("env") or {}
if clear_env.get("PUBLISHED_SHA") != "${{ steps.reuse.outputs.artifact_sha || github.sha }}":
    sys.exit(f"release.yml clear publish lock step must bind PUBLISHED_SHA to artifact_sha || github.sha: {clear_env!r}")
if clear_env.get("VARIABLES_TOKEN") != "${{ secrets.ZAN_VARIABLES_TOKEN }}":
    sys.exit(f"release.yml clear publish lock step must bind VARIABLES_TOKEN to secrets.ZAN_VARIABLES_TOKEN: {clear_env!r}")
if any("GITHUB_TOKEN" in str(v) or "github.token" in str(v) for v in clear_env.values()):
    sys.exit("release.yml clear publish lock step must not pass GITHUB_TOKEN to gh variable delete (HTTP 403)")
clear_lock_script = clear_step["run"]
pub_sha = "a" * 40
other_sha = "b" * 40
cut_post = "api --method POST repos/AFK-surf/zan/actions/variables -f name=ZAN_RELEASE_CUT_LOCK -f value=publish-clear:0.5.24:777:1"
cut_del = "variable delete ZAN_RELEASE_CUT_LOCK -R AFK-surf/zan"
pub_get = "variable get ZAN_RELEASE_PUBLISH_LOCK -R AFK-surf/zan"
pub_del = "variable delete ZAN_RELEASE_PUBLISH_LOCK -R AFK-surf/zan"
clear_cases = [
    # (label, snapshot, token, cut_post_rc, cut_post_err, live_lock, del_rc, want_calls, want_out_sub)
    ("unset", "", "tok", 0, "", "", 0, [], "nothing to clear"),
    ("mismatch-ver", f"v0.5.25@{pub_sha}", "tok", 0, "", f"v0.5.25@{pub_sha}", 0, [], "preserving lock"),
    ("mismatch-sha", f"v0.5.24@{other_sha}", "tok", 0, "", f"v0.5.24@{other_sha}", 0, [], "preserving lock"),
    ("no-token-degrade", f"v0.5.24@{pub_sha}", "", 0, "", "", 0, [], "ZAN_VARIABLES_TOKEN is not configured"),
    ("cut-lock-409-preserves-both", f"v0.5.24@{pub_sha}", "tok", 1, "gh: Already exists (HTTP 409)", f"v0.5.24@{pub_sha}", 0,
     [cut_post], "leaving ZAN_RELEASE_CUT_LOCK untouched"),
    ("exact-match-clears-both", f"  v0.5.24@{pub_sha}  ", "tok", 0, "", f"v0.5.24@{pub_sha}", 0,
     [cut_post, pub_get, pub_del, cut_del], f"Cleared ZAN_RELEASE_PUBLISH_LOCK (v0.5.24@{pub_sha})"),
    ("toctou-changed-preserves-pub-releases-cut", f"v0.5.24@{pub_sha}", "tok", 0, "", f"v0.5.25@{other_sha}", 0,
     [cut_post, pub_get, cut_del], "preserving lock"),
    ("delete-failed-degrades-and-releases-cut", f"v0.5.24@{pub_sha}", "tok", 0, "", f"v0.5.24@{pub_sha}", 1,
     [cut_post, pub_get, pub_del, cut_del], "::warning::Failed to delete ZAN_RELEASE_PUBLISH_LOCK"),
]
for label, snapshot, token, cut_post_rc, cut_post_err, live_lock, del_rc, want_calls, want_out_sub in clear_cases:
    with tempfile.TemporaryDirectory() as stub:
        calls = os.path.join(stub, "calls")
        gh_stub = os.path.join(stub, "gh")
        with open(gh_stub, "w") as f:
            f.write(
                f"#!/bin/sh\n"
                f'printf \'%s\\n\' "$*" >> "{calls}"\n'
                f'if [ "$1" = "api" ] && [ "$2" = "--method" ] && [ "$3" = "POST" ]; then\n'
                f'  if [ {cut_post_rc} -ne 0 ]; then printf \'%s\\n\' "{cut_post_err}" >&2; fi\n'
                f'  exit {cut_post_rc}\n'
                f'fi\n'
                f'if [ "$1" = "variable" ] && [ "$2" = "get" ]; then printf \'%s\\n\' "{live_lock}"; exit 0; fi\n'
                f'if [ "$1" = "variable" ] && [ "$2" = "delete" ] && [ "$3" = "ZAN_RELEASE_PUBLISH_LOCK" ]; then exit {del_rc}; fi\n'
                f'if [ "$1" = "variable" ] && [ "$2" = "delete" ] && [ "$3" = "ZAN_RELEASE_CUT_LOCK" ]; then exit 0; fi\n'
                f"exit 1\n"
            )
        os.chmod(gh_stub, 0o755)
        chk = subprocess.run(
            ["bash", "-c", clear_lock_script],
            capture_output=True,
            text=True,
            env={
                **os.environ,
                "PATH": stub + os.pathsep + os.environ["PATH"],
                "GITHUB_REPOSITORY": "AFK-surf/zan",
                "VER": "0.5.24",
                "PUBLISHED_SHA": pub_sha,
                "CURRENT_LOCK_SNAPSHOT": snapshot,
                "VARIABLES_TOKEN": token,
                "RUN_ID": "777",
                "RUN_ATTEMPT": "1",
            },
        )
        got = open(calls).read().splitlines() if os.path.exists(calls) else []
        if chk.returncode != 0 or got != want_calls or want_out_sub not in chk.stdout:
            sys.exit(
                f"release.yml clear publish lock case '{label}': rc={chk.returncode} got_calls={got!r} "
                f"want_calls={want_calls!r} stdout={chk.stdout!r} stderr={chk.stderr!r}"
            )
PY
PASS_COUNT=$((PASS_COUNT + 1))

run_merge_window_tests

python3 -B "${HERE}/test_browser_desktops.py"
python3 -B "${HERE}/test_mq_reach_snapshots.py"
python3 -B "${HERE}/test_updater_win_schedule.py"

echo "test-verify-reuse-run-sha: PASS (${PASS_COUNT} checks)"
